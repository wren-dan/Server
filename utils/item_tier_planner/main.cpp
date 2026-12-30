// ---------------------------------------------------------------------------
// HEROIC_PHASE6: read-only equipment catalog analysis and enrollment planning.
//
// Subcommands:
//   scan            classify every loaded base item, batch-validate candidate
//                   enrollments through the production catalog validator,
//                   simulate tiers, report NPC loot associations, write CSV +
//                   summary + plan files and compare against the preliminary
//                   HEROIC_PHASE6_REVIEW.csv baseline.
//   export          generate reviewed-batch SQL files (never applies them).
//   validate-config load and validate the live tier configuration standalone.
//
// Read-only: every database statement issued here is a SELECT. No grants,
// loot rules or catalog rows are modified, and no services are restarted.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "../../common/content/world_content_service.h"
#include "../../common/eqemu_config.h"
#include "../../common/eqemu_logsys.h"
#include "../../common/fixed_memory_hash_set.h"
#include "../../common/item_data.h"
#include "../../common/item_tier.h"
#include "../../common/item_tier_loot.h"
#include "../../common/item_tier_planner.h"
#include "../../common/path_manager.h"
#include "../../common/platform.h"
#include "../../common/rulesys.h"
#include "../../common/shareddb.h"

EQEmuLogSys LogSys;

namespace {

struct Options {
	std::string config_path;
	std::string profile_text = "seed";
	EQ::PlannerProfile profile = EQ::PlannerProfile::Seed;
	std::string out_dir = ".";
	std::string reviewed_file;
	std::string plan_file;
	std::string baseline_file = "HEROIC_PHASE6_REVIEW.csv";
	std::string items_from = "sharedmem"; // sharedmem | db
	std::string sharedmem_prefix;
	size_t batch_size = 64;
	bool include_enrolled = true;
};

struct NpcItemAgg {
	uint32 source_count = 0;
	uint32 zero_chance_count = 0;
	uint32 content_restricted_count = 0; // fails production content filtering
	uint32 enabled_rule_count = 0; // active Phase 4 rules for this item
};

void PrintUsage(const char* argv0)
{
	fmt::print(
		"Usage:\n"
		"  {0} scan [options]\n"
		"  {0} export --reviewed FILE --plan FILE [options]\n"
		"  {0} validate-config [options]\n"
		"\n"
		"scan options:\n"
		"  --config PATH           eqemu_config.json location\n"
		"  --profile seed|simulation\n"
		"  --out DIR               output directory (default .)\n"
		"  --batch N               validation batch size (default 64)\n"
		"  --items-from sharedmem|db  base items source (default sharedmem)\n"
		"  --sharedmem-prefix P    shared-memory file prefix (default empty)\n"
		"  --baseline FILE         preliminary review CSV to compare (default HEROIC_PHASE6_REVIEW.csv)\n"
		"  --no-enrolled           omit already-enrolled rows from the CSV\n"
		"\n"
		"export options:\n"
		"  --reviewed FILE         explicit reviewed item id list (one per line)\n"
		"  --plan FILE             scan plan file (fingerprint/digest/groups)\n"
		"  --out DIR               output directory for SQL/manifest files\n"
		"\n"
		"The tool is read-only: it never writes to the database and never\n"
		"enables grants or loot generation.\n",
		argv0);
}

bool ParseArgs(int argc, char** argv, std::string& command, Options& opts)
{
	if (argc < 2) {
		return false;
	}
	command = argv[1];
	for (int i = 2; i < argc; ++i) {
		std::string arg = argv[i];
		auto next = [&]() -> std::string {
			if (i + 1 >= argc) {
				fmt::print(stderr, "error: {} requires a value\n", arg);
				exit(2);
			}
			return argv[++i];
		};
		if (arg == "--config") opts.config_path = next();
		else if (arg == "--profile") opts.profile_text = next();
		else if (arg == "--out") opts.out_dir = next();
		else if (arg == "--reviewed") opts.reviewed_file = next();
		else if (arg == "--plan") opts.plan_file = next();
		else if (arg == "--baseline") opts.baseline_file = next();
		else if (arg == "--items-from") opts.items_from = next();
		else if (arg == "--sharedmem-prefix") opts.sharedmem_prefix = next();
		else if (arg == "--batch") opts.batch_size = static_cast<size_t>(strtoul(next().c_str(), nullptr, 10));
		else if (arg == "--no-enrolled") opts.include_enrolled = false;
		else {
			fmt::print(stderr, "error: unknown argument {}\n", arg);
			return false;
		}
	}
	if (!EQ::ParsePlannerProfile(opts.profile_text, opts.profile)) {
		fmt::print(stderr, "error: unknown profile '{}' (expected seed or simulation)\n", opts.profile_text);
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// Server-context startup shared by all subcommands (mirrors shared_memory).
// ---------------------------------------------------------------------------

bool ConnectDatabase(const Options& opts, SharedDatabase& database)
{
	if (!EQEmuConfig::LoadConfig(opts.config_path)) {
		fmt::print(stderr, "error: unable to load configuration file\n");
		return false;
	}
	auto Config = EQEmuConfig::get();
	if (!database.Connect(
			Config->DatabaseHost.c_str(),
			Config->DatabaseUsername.c_str(),
			Config->DatabasePassword.c_str(),
			Config->DatabaseDB.c_str(),
			Config->DatabasePort)) {
		fmt::print(stderr, "error: unable to connect to the database\n");
		return false;
	}
	database.LoadVariables();
	if (!RuleManager::Instance()->LoadRules(&database, "default")) {
		fmt::print(stderr, "warning: failed to load default rule set, using defaults\n");
	}
	WorldContentService::Instance()->SetCurrentExpansion(RuleI(Expansion, CurrentExpansion));
	WorldContentService::Instance()->SetDatabase(&database)
		->SetExpansionContext()
		->ReloadContentFlags();
	return true;
}

// Loads base items and produces the lookup used by every validator. The
// sharedmem source is exactly the mapping world/zone consume; the db source
// rebuilds the same FixedMemoryHashSet layout offline for disposable-DB tests.
// Use the same source for scan and export so digests are comparable.
bool LoadBaseItems(const Options& opts, SharedDatabase& database, EQ::ItemTierItemLookup& lookup, uint32& max_key)
{
	if (opts.items_from == "sharedmem") {
		if (!database.LoadItems(opts.sharedmem_prefix)) {
			fmt::print(stderr, "error: failed to load shared-memory items mapping\n");
			return false;
		}
		lookup = [&database](uint32 id) { return database.GetItem(id); };
		max_key = 32767;
		return true;
	}

	// db source: mirror shared_memory/items.cpp into a private buffer.
	int32 item_count = 0;
	uint32 db_max_id = 0;
	database.GetItemsCount(item_count, db_max_id);
	if (item_count < 0) {
		fmt::print(stderr, "error: GetItemsCount failed\n");
		return false;
	}
	auto buffer = std::make_shared<std::vector<uint8>>(
		EQ::FixedMemoryHashSet<EQ::ItemData>::estimated_size(static_cast<uint32>(item_count), db_max_id));
	database.LoadItems(buffer->data(), static_cast<uint32>(buffer->size()), item_count, db_max_id);
	auto hash = std::make_shared<EQ::FixedMemoryHashSet<EQ::ItemData>>(buffer->data(), buffer->size());
	max_key = hash->max_key();
	lookup = [hash, buffer](uint32 id) -> const EQ::ItemData* {
		if (id > hash->max_key() || !hash->exists(id)) {
			return nullptr;
		}
		return &hash->at(id);
	};
	return true;
}

// Iterates every loaded item in id order.
void ForEachItem(const EQ::ItemTierItemLookup& lookup, uint32 max_key, const std::function<void(uint32, const EQ::ItemData&)>& fn)
{
	for (uint32 id = 1; id <= max_key; ++id) {
		const auto* item = lookup(id);
		if (item) {
			fn(id, *item);
		}
	}
}

// ---------------------------------------------------------------------------
// CSV helpers
// ---------------------------------------------------------------------------

std::string FormatTierStats(const EQ::PlannerTierSimulation& sim)
{
	// "stat=normal/heroic/legendary" for every changed stat.
	std::string out;
	for (auto stat : sim.changed_fields) {
		if (!out.empty()) {
			out += ";";
		}
		out += fmt::format("{}={}/{}/{}", EQ::ItemTierStatName(stat),
			sim.normal_stats.at(stat), sim.heroic_stats.at(stat), sim.legendary_stats.at(stat));
	}
	return out;
}

std::string ScreenOf(const EQ::PlannerTierSimulation& sim, bool ok)
{
	if (!ok) {
		return sim.overflow ? "overflow" : "invalid";
	}
	if (sim.regression) return "regression";
	if (sim.no_improvement && sim.equal_adjacent) return "no_improvement";
	if (sim.equal_adjacent) return "heroic_equals_legendary";
	if (sim.no_improvement) return "base_equals_heroic";
	return "distinct";
}

std::string ReviewFlagsOf(const EQ::PlannerClassification& cls)
{
	std::vector<std::string> flags;
	if (cls.review.lore) flags.push_back("lore");
	if (cls.review.artifact) flags.push_back("artifact");
	if (cls.review.no_drop) flags.push_back("no_drop");
	if (cls.review.gm_like_name) flags.push_back("gm_like_name");
	if (cls.review.special_effects) flags.push_back("special_effects");
	if (cls.review.haste) flags.push_back("haste");
	if (cls.review.special_acquisition) flags.push_back("special_acquisition");
	if (cls.review.unusual_ratio) flags.push_back("unusual_ratio");
	std::string out;
	for (const auto& flag : flags) {
		if (!out.empty()) out += ";";
		out += flag;
	}
	return out;
}

// First equipment slot bit set in the item's Slots mask, named with the
// production inventory slot names (reporting only).
std::string SlotNameForItem(const EQ::ItemData& item)
{
	for (int16 slot = EQ::invslot::EQUIPMENT_BEGIN; slot <= EQ::invslot::EQUIPMENT_END; ++slot) {
		if (item.Slots & (static_cast<uint32>(1) << slot)) {
			return EQ::invslot::GetInvPossessionsSlotName(slot);
		}
	}
	return "none";
}

// Largest absolute stat change (heroic - normal) across changed fields.
int64 MaxAbsoluteStatDelta(const EQ::PlannerTierSimulation& sim)
{
	int64 best = 0;
	for (auto stat : sim.changed_fields) {
		int64 delta = sim.heroic_stats.at(stat) - sim.normal_stats.at(stat);
		if (std::llabs(delta) > std::llabs(best)) {
			best = delta;
		}
	}
	return best;
}

// Minimal quote-aware CSV line splitter (baseline names contain commas).
std::vector<std::string> SplitCsvLine(const std::string& line)
{
	std::vector<std::string> fields;
	std::string field;
	bool in_quotes = false;
	for (size_t i = 0; i < line.size(); ++i) {
		char c = line[i];
		if (in_quotes) {
			if (c == '"') {
				if (i + 1 < line.size() && line[i + 1] == '"') {
					field += '"';
					++i;
				} else {
					in_quotes = false;
				}
			} else {
				field += c;
			}
		} else if (c == '"') {
			in_quotes = true;
		} else if (c == ',') {
			fields.push_back(field);
			field.clear();
		} else {
			field += c;
		}
	}
	fields.push_back(field);
	return fields;
}

// ---------------------------------------------------------------------------
// NPC loot association (bulk, deduplicated).
// ---------------------------------------------------------------------------

std::map<uint32, NpcItemAgg> QueryNpcAssociations(SharedDatabase& database,
	const std::set<uint32>& item_ids,
	const std::vector<EQ::ItemTierLootRule>& loot_rules)
{
	std::map<uint32, NpcItemAgg> aggs;
	if (item_ids.empty()) {
		return aggs;
	}

	// Active Phase 4 rules per item (for intersection reporting).
	std::map<uint32, uint32> enabled_rules;
	for (const auto& rule : loot_rules) {
		if (rule.enabled) {
			enabled_rules[rule.item_id]++;
		}
	}

	// Bulk NPC/item pairs for the requested items, deduplicated downstream.
	std::string id_list;
	for (uint32 id : item_ids) {
		if (!id_list.empty()) id_list += ",";
		id_list += std::to_string(id);
	}
	// NOTE: keep lootdrop_entries as the outermost table. MariaDB 10.11 throws
	// "Unknown column le.lootable_id" when npc_types leads this three-way join;
	// the reversed order resolves correctly (verified against the base dump).
	// Content flags are selected so the production content filter can be
	// reused verbatim (zone loot filters lootdrop entries the same way).
	std::string query = fmt::format(
		"SELECT n.id, de.item_id, de.chance, de.min_expansion, de.max_expansion, "
		"de.content_flags, de.content_flags_disabled "
		"FROM lootdrop_entries de "
		"JOIN loottable_entries le ON le.lootdrop_id = de.lootdrop_id "
		"JOIN npc_types n ON n.loottable_id = le.loottable_id "
		"WHERE de.item_id IN ({}) ORDER BY n.id, de.item_id", id_list);

	auto result = database.QueryDatabase(query);
	if (!result.Success()) {
		fmt::print(stderr, "warning: NPC association query failed: {}\n", result.ErrorMessage());
		return aggs;
	}

	std::vector<EQ::PlannerNpcSource> sources;
	for (auto row = result.begin(); row != result.end(); ++row) {
		EQ::PlannerNpcSource source;
		source.npc_type_id = static_cast<uint32>(strtoul(row[0] ? row[0] : "0", nullptr, 10));
		source.item_id = static_cast<uint32>(strtoul(row[1] ? row[1] : "0", nullptr, 10));
		source.chance = atof(row[2] ? row[2] : "0"); // fractional chances are meaningful
		source.min_expansion = row[3] ? atoi(row[3]) : -1;
		source.max_expansion = row[4] ? atoi(row[4]) : -1;
		source.content_flags = row[5] ? row[5] : "";
		source.content_flags_disabled = row[6] ? row[6] : "";
		sources.push_back(source);
	}
	sources = EQ::DeduplicateNpcSources(std::move(sources));
	for (const auto& source : sources) {
		auto& agg = aggs[source.item_id];
		agg.source_count++;
		if (source.chance <= 0.0) {
			agg.zero_chance_count++;
		}
		// Reuse the production content filter (expansion bounds with the -1
		// "all expansions" semantics, plus enabled/disabled content flags).
		ContentFlags flags;
		flags.min_expansion = static_cast<int16>(source.min_expansion);
		flags.max_expansion = static_cast<int16>(source.max_expansion);
		flags.content_flags = source.content_flags;
		flags.content_flags_disabled = source.content_flags_disabled;
		if (!WorldContentService::Instance()->DoesPassContentFiltering(flags)) {
			agg.content_restricted_count++;
		}
	}
	for (const auto& [item_id, count] : enabled_rules) {
		aggs[item_id].enabled_rule_count = count;
	}
	return aggs;
}

// ---------------------------------------------------------------------------
// scan
// ---------------------------------------------------------------------------

struct SimRow {
	uint32 item_id;
	EQ::PlannerClassification cls;
	std::string group;
	bool enrolled;
	bool rejected;
	EQ::PlannerTierSimulation sim;
	bool simulated;
	std::string reason;
};

int RunScan(const Options& opts)
{
	auto start = std::chrono::steady_clock::now();
	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}

	EQ::ItemTierItemLookup lookup;
	uint32 max_key = 0;
	if (!LoadBaseItems(opts, database, lookup, max_key)) {
		return 1;
	}

	// Live configuration, validated standalone through the production Build.
	std::vector<EQ::ItemTierRow> tiers;
	std::vector<EQ::ItemTierEligibilityRow> eligibility;
	std::vector<EQ::ItemTierModifierRow> modifiers;
	std::vector<EQ::ItemTierOverrideRow> overrides;
	std::unique_ptr<EQ::ItemTierCatalog> live_catalog;
	std::string config_error;
	if (!EQ::QueryItemTierConfig(database, tiers, eligibility, modifiers, overrides, config_error) ||
		!EQ::ItemTierCatalog::Build(tiers, eligibility, modifiers, overrides, lookup, live_catalog, config_error)) {
		fmt::print(stderr, "error: live tier configuration failed validation: {}\n", config_error);
		return 1;
	}
	std::map<uint32, std::string> enrolled_groups;
	for (const auto& row : eligibility) {
		enrolled_groups[row.item_id] = row.template_group;
	}

	// Phase 4 loot rules (read-only, for intersection reporting).
	std::vector<EQ::ItemTierLootRule> loot_rules;
	std::string loot_error;
	if (!EQ::QueryItemTierLootRules(database, loot_rules, loot_error)) {
		fmt::print(stderr, "warning: loot rule query failed: {}\n", loot_error);
	}

	// Classify everything, compute the reproducible base digest.
	EQ::PlannerDigestState digest;
	std::map<uint32, EQ::PlannerClassification> classifications;
	std::vector<EQ::PlannerCandidate> candidates;
	std::map<uint32, std::string> candidate_groups;
	std::map<std::string, uint32> exclusion_reasons;
	uint32 total_items = 0;

	ForEachItem(lookup, std::min(max_key, 32767u), [&](uint32 id, const EQ::ItemData& item) {
		total_items++;
		digest.Add(item);
		auto cls = EQ::ClassifyPlannerItem(item);
		classifications[id] = cls;
		if (cls.category == EQ::PlannerCategory::Excluded) {
			if (!cls.exclusion_reason.empty()) {
				exclusion_reasons[cls.exclusion_reason]++;
			}
			return;
		}
		if (enrolled_groups.count(id)) {
			return; // enrolled rows are reported, not proposed
		}
		std::string group = EQ::PlannerGroupForCategory(cls.category, opts.profile);
		if (group.empty()) {
			return; // martial and other never-proposed buckets
		}
		candidates.push_back(EQ::PlannerCandidate{ id, group });
		candidate_groups[id] = group;
	});

	// Batch validation with error isolation through the production Build.
	auto batch_result = EQ::ValidatePlannerCandidates(tiers, eligibility, modifiers, overrides,
		EQ::PlannerProfileExtraModifiers(opts.profile), candidates, lookup, opts.batch_size);
	if (!batch_result.error.empty()) {
		fmt::print(stderr, "error: {}\n", batch_result.error);
		return 1;
	}

	// NPC associations for candidates plus enrolled items (reporting only).
	std::set<uint32> association_ids;
	for (const auto& candidate : candidates) {
		association_ids.insert(candidate.item_id);
	}
	if (opts.include_enrolled) {
		for (const auto& [id, group] : enrolled_groups) {
			association_ids.insert(id);
		}
	}
	auto aggs = QueryNpcAssociations(database, association_ids, loot_rules);

	// Simulate accepted candidates and enrolled items from fresh base data.
	std::vector<SimRow> rows;
	auto simulate = [&](uint32 id, const std::string& group, bool enrolled, bool rejected, const std::string& reason) {
		SimRow row;
		row.item_id = id;
		row.cls = classifications[id];
		row.group = group;
		row.enrolled = enrolled;
		row.rejected = rejected;
		row.reason = reason;
		row.simulated = false;
		const auto* base = lookup(id);
		if (base && batch_result.proposed && !rejected) {
			bool weapon = row.cls.category == EQ::PlannerCategory::Weapon;
			row.sim = EQ::SimulatePlannerItem(*batch_result.proposed, *base, weapon);
			row.simulated = row.sim.ok || row.sim.overflow;
			if (!row.sim.ok && row.reason.empty()) {
				row.reason = row.sim.error;
			}
		}
		rows.push_back(std::move(row));
	};
	for (uint32 id : batch_result.accepted) {
		simulate(id, candidate_groups[id], false, false, "");
	}
	for (const auto& [id, reason] : batch_result.rejected) {
		simulate(id, candidate_groups[id], false, true, reason);
	}
	if (opts.include_enrolled) {
		for (const auto& [id, group] : enrolled_groups) {
			simulate(id, group, true, false, "");
		}
	}
	// Martial items are reported separately (never proposed).
	for (const auto& [id, cls] : classifications) {
		if (cls.category == EQ::PlannerCategory::Martial && !enrolled_groups.count(id)) {
			SimRow row;
			row.item_id = id;
			row.cls = cls;
			row.group = "";
			row.enrolled = false;
			row.rejected = false;
			row.simulated = false;
			row.reason = cls.ineligible_reason;
			rows.push_back(std::move(row));
		}
	}
	std::sort(rows.begin(), rows.end(), [](const SimRow& a, const SimRow& b) { return a.item_id < b.item_id; });

	// --- CSV -----------------------------------------------------------------
	std::ofstream csv(opts.out_dir + "/catalog_scan.csv");
	if (!csv) {
		fmt::print(stderr, "error: cannot write {}/catalog_scan.csv\n", opts.out_dir);
		return 1;
	}
	csv << "item_id,name,category,proposed_group,enrolled,grants_enabled,source_count,zero_chance_sources,content_restricted_sources,enabled_phase4_rules,lore,review_flags,screen,reasons,damage_delay_ratio,damage_relative_change,tier_stats\n";
	for (const auto& row : rows) {
		const auto* base = lookup(row.item_id);
		bool grants = batch_result.proposed && batch_result.proposed->AllowsNewGrant(row.item_id, 1);
		NpcItemAgg agg;
		auto agg_it = aggs.find(row.item_id);
		if (agg_it != aggs.end()) {
			agg = agg_it->second;
		}
		std::string screen = row.simulated ? ScreenOf(row.sim, row.sim.ok) : (row.rejected ? "rejected" : "not_simulated");
		csv << EQ::EscapeCsvField(std::to_string(row.item_id)) << ","
			<< EQ::EscapeCsvField(base ? base->Name : "") << ","
			<< EQ::EscapeCsvField(EQ::PlannerCategoryName(row.cls.category)) << ","
			<< EQ::EscapeCsvField(row.group) << ","
			<< (row.enrolled ? 1 : 0) << ","
			<< (grants ? 1 : 0) << ","
			<< agg.source_count << "," << agg.zero_chance_count << "," << agg.content_restricted_count << ","
			<< agg.enabled_rule_count << ","
			<< (row.cls.review.lore ? 1 : 0) << ","
			<< EQ::EscapeCsvField(ReviewFlagsOf(row.cls)) << ","
			<< EQ::EscapeCsvField(screen) << ","
			<< EQ::EscapeCsvField(row.reason) << ","
			<< (row.simulated && row.cls.category == EQ::PlannerCategory::Weapon
				? fmt::format("{:.4f},{:.4f}", row.sim.damage_delay_ratio, row.sim.damage_relative_change)
				: ",") << ","
			<< EQ::EscapeCsvField(row.simulated ? FormatTierStats(row.sim) : "") << "\n";
	}
	csv.close();

	// --- summary ---------------------------------------------------------------
	std::map<std::string, uint32> category_counts;
	for (const auto& [id, cls] : classifications) {
		category_counts[EQ::PlannerCategoryName(cls.category)]++;
	}
	std::map<std::string, uint32> screen_counts;
	for (const auto& row : rows) {
		screen_counts[row.simulated ? ScreenOf(row.sim, row.sim.ok) : (row.rejected ? "rejected" : "not_simulated")]++;
	}
	uint32 items_with_sources = 0;
	for (const auto& [id, agg] : aggs) {
		if (agg.source_count > 0) {
			items_with_sources++;
		}
	}

	std::ofstream summary(opts.out_dir + "/catalog_scan_summary.txt");
	summary << "HEROIC_PHASE6 scan summary\n";
	summary << fmt::format("profile: {}\n", EQ::PlannerProfileName(opts.profile));
	summary << fmt::format("catalog fingerprint: {}\n", live_catalog->Fingerprint());
	summary << fmt::format("base digest: {}\n", digest.Finish());
	summary << fmt::format("items scanned (id <= 32767): {}\n", total_items);
	for (const auto& [name, count] : category_counts) {
		summary << fmt::format("category {}: {}\n", name, count);
	}
	summary << fmt::format("candidates proposed: {}\n", candidates.size());
	summary << fmt::format("accepted by production validator: {}\n", batch_result.accepted.size());
	summary << fmt::format("rejected (isolated): {}\n", batch_result.rejected.size());
	summary << fmt::format("enrolled rows reported: {}\n", enrolled_groups.size());
	summary << fmt::format("net new definitions: {}\n", batch_result.accepted.size());
	summary << fmt::format("items with NPC loot association: {}\n", items_with_sources);
	summary << "top exclusion reasons:\n";
	{
		std::vector<std::pair<uint32, std::string>> sorted;
		for (const auto& [reason, count] : exclusion_reasons) {
			sorted.emplace_back(count, reason);
		}
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		uint32 shown = 0;
		for (const auto& [count, reason] : sorted) {
			if (shown++ >= 10) break;
			summary << fmt::format("  {:6} {}\n", count, reason);
		}
	}
	summary << "screen counts:\n";
	for (const auto& [screen, count] : screen_counts) {
		summary << fmt::format("  {:24} {}\n", screen, count);
	}
	summary << "top rejected reasons:\n";
	{
		std::map<std::string, uint32> reject_counts;
		for (const auto& [id, reason] : batch_result.rejected) {
			reject_counts[reason]++;
		}
		std::vector<std::pair<uint32, std::string>> sorted;
		for (const auto& [reason, count] : reject_counts) {
			sorted.emplace_back(count, reason);
		}
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		uint32 shown = 0;
		for (const auto& [count, reason] : sorted) {
			if (shown++ >= 10) break;
			summary << fmt::format("  {:6} {}\n", count, reason);
		}
	}
	// Balance outliers (spec item 4): biggest increases by group and slot.
	summary << "balance outliers:\n";
	{
		struct Outlier {
			uint32 item_id;
			std::string name;
			std::string group;
			std::string slot;
			bool weapon;
			double relative_change; // weapons: (heroic-normal)/normal damage
			int64 stat_delta;       // non-weapons: largest absolute stat change
		};
		std::vector<Outlier> outliers;
		struct Maxima {
			double weapon_rel = 0.0;   // biggest weapon relative damage increase
			int64 stat_delta = 0;      // biggest non-weapon absolute stat change
			uint32 items = 0;
		};
		std::map<std::string, Maxima> group_max;
		std::map<std::string, Maxima> slot_max;
		for (const auto& row : rows) {
			if (!row.simulated || !row.sim.ok) {
				continue;
			}
			Outlier out;
			out.item_id = row.item_id;
			const auto* base = lookup(row.item_id);
			out.name = base ? base->Name : "";
			out.group = row.group.empty() ? EQ::PlannerCategoryName(row.cls.category) : row.group;
			out.slot = base ? SlotNameForItem(*base) : "none";
			out.weapon = row.cls.category == EQ::PlannerCategory::Weapon;
			out.relative_change = out.weapon ? row.sim.damage_relative_change : 0.0;
			out.stat_delta = out.weapon ? 0 : MaxAbsoluteStatDelta(row.sim);
			outliers.push_back(out);
			for (Maxima* maxima : {&group_max[out.group], &slot_max[out.slot]}) {
				maxima->items++;
				if (out.weapon) {
					maxima->weapon_rel = std::max(maxima->weapon_rel, out.relative_change);
				} else {
					maxima->stat_delta = std::max(maxima->stat_delta, out.stat_delta);
				}
			}
		}
		std::sort(outliers.begin(), outliers.end(), [](const Outlier& a, const Outlier& b) {
			if (a.weapon != b.weapon) return a.weapon; // weapons first: relative damage increases
			return a.weapon ? a.relative_change > b.relative_change : std::llabs(a.stat_delta) > std::llabs(b.stat_delta);
		});
		uint32 shown = 0;
		for (const auto& out : outliers) {
			if (shown++ >= 15) break;
			if (out.weapon) {
				summary << fmt::format("  weapon {:6} {:30.30} group={} slot={} rel_change={:+.2f}%\n",
					out.item_id, out.name, out.group, out.slot, out.relative_change * 100.0);
			} else {
				summary << fmt::format("  item   {:6} {:30.30} group={} slot={} max_stat_delta={:+d}\n",
					out.item_id, out.name, out.group, out.slot, out.stat_delta);
			}
		}
		summary << "  by group:\n";
		for (const auto& [group, maxima] : group_max) {
			summary << fmt::format("    {:16} items={} weapon_rel_change={:+.2f}% max_stat_delta={:+d}\n",
				group, maxima.items, maxima.weapon_rel * 100.0, maxima.stat_delta);
		}
		summary << "  by slot:\n";
		for (const auto& [slot, maxima] : slot_max) {
			summary << fmt::format("    {:16} items={} weapon_rel_change={:+.2f}% max_stat_delta={:+d}\n",
				slot, maxima.items, maxima.weapon_rel * 100.0, maxima.stat_delta);
		}
	}
	// Spec examples.
	summary << "examples:\n";
	for (uint32 example : {5500u, 4309u, 3151u, 1365u, 2660u, 2697u, 11000u}) {
		auto cls_it = classifications.find(example);
		auto row_it = std::find_if(rows.begin(), rows.end(), [&](const SimRow& r) { return r.item_id == example; });
		if (cls_it == classifications.end()) {
			summary << fmt::format("  {}: not loaded\n", example);
			continue;
		}
		summary << fmt::format("  {}: category={} screen={} reason={}\n",
			example,
			EQ::PlannerCategoryName(cls_it->second.category),
			row_it != rows.end() && row_it->simulated ? ScreenOf(row_it->sim, row_it->sim.ok) : "-",
			row_it != rows.end() && !row_it->reason.empty() ? row_it->reason : "-");
	}

	// --- baseline comparison ------------------------------------------------------
	{
		std::ifstream baseline(opts.baseline_file);
		if (baseline) {
			std::string line;
			std::getline(baseline, line); // header
			std::map<std::string, uint32> baseline_categories;
			std::map<std::string, uint32> baseline_screens;
			uint32 baseline_rows = 0;
			while (std::getline(baseline, line)) {
				if (line.empty()) continue;
				auto fields = SplitCsvLine(line);
				if (fields.size() < 5) continue;
				baseline_rows++;
				baseline_categories[fields[2]]++;
				baseline_screens[fields[3]]++;
			}
			summary << fmt::format("\nbaseline comparison ({}): {}\n", opts.baseline_file, baseline_rows);
			for (const auto& [category, count] : baseline_categories) {
				summary << fmt::format("  baseline category {}: {} (planner: {})\n",
					category, count, category_counts.count(category) ? category_counts[category] : 0);
			}
			for (const auto& [screen, count] : baseline_screens) {
				summary << fmt::format("  baseline screen {}: {} (planner: {})\n",
					screen, count, screen_counts.count(screen) ? screen_counts[screen] : 0);
			}
			summary << "  note: the baseline is a preliminary dump screen, not an enrollment list;\n"
				"        differences come from live-data recomputation, enrolled-row handling and\n"
				"        the martial bucket being reported separately here.\n";
		} else {
			summary << fmt::format("\nbaseline comparison: {} not found (skipped)\n", opts.baseline_file);
		}
	}

	auto elapsed = std::chrono::steady_clock::now() - start;
	summary << fmt::format("\nelapsed: {} ms\n",
		std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
	summary.close();

	// --- plan file ---------------------------------------------------------------
	std::ofstream plan(opts.out_dir + "/tier_planner_plan.txt");
	plan << "# HEROIC_PHASE6 scan plan\n";
	plan << fmt::format("profile {}\n", EQ::PlannerProfileName(opts.profile));
	plan << fmt::format("catalog_fingerprint {}\n", live_catalog->Fingerprint());
	plan << fmt::format("base_digest {}\n", digest.Finish());
	for (const auto& candidate : candidates) {
		plan << fmt::format("candidate {} {}\n", candidate.item_id, candidate.template_group);
	}
	plan.close();

	fmt::print("scan complete: {} candidates, {} accepted, {} rejected\n",
		candidates.size(), batch_result.accepted.size(), batch_result.rejected.size());
	fmt::print("outputs: {}/catalog_scan.csv, {}/catalog_scan_summary.txt, {}/tier_planner_plan.txt\n",
		opts.out_dir, opts.out_dir, opts.out_dir);
	return 0;
}

// ---------------------------------------------------------------------------
// export
// ---------------------------------------------------------------------------

int RunExport(const Options& opts)
{
	if (opts.reviewed_file.empty() || opts.plan_file.empty()) {
		fmt::print(stderr, "error: export requires --reviewed FILE and --plan FILE\n");
		return 2;
	}

	// Parse the plan.
	std::map<uint32, std::string> plan_groups;
	std::string plan_profile, plan_fingerprint, plan_digest;
	{
		std::ifstream plan(opts.plan_file);
		if (!plan) {
			fmt::print(stderr, "error: cannot open plan file {}\n", opts.plan_file);
			return 1;
		}
		std::string line;
		while (std::getline(plan, line)) {
			if (line.empty() || line[0] == '#') continue;
			std::istringstream iss(line);
			std::string key;
			iss >> key;
			if (key == "profile") iss >> plan_profile;
			else if (key == "catalog_fingerprint") iss >> plan_fingerprint;
			else if (key == "base_digest") iss >> plan_digest;
			else if (key == "candidate") {
				uint32 id = 0;
				std::string group;
				iss >> id >> group;
				plan_groups[id] = group;
			}
		}
	}
	EQ::PlannerProfile profile;
	if (!EQ::ParsePlannerProfile(plan_profile, profile)) {
		fmt::print(stderr, "error: plan profile '{}' is invalid\n", plan_profile);
		return 1;
	}

	// Parse the reviewed list with the production id parser (full token,
	// no silent narrowing).
	std::vector<uint32> reviewed_ids;
	{
		std::ifstream reviewed(opts.reviewed_file);
		if (!reviewed) {
			fmt::print(stderr, "error: cannot open reviewed file {}\n", opts.reviewed_file);
			return 1;
		}
		std::string line;
		while (std::getline(reviewed, line)) {
			size_t comment = line.find('#');
			if (comment != std::string::npos) line = line.substr(0, comment);
			size_t begin = line.find_first_not_of(" \t\r\n");
			if (begin == std::string::npos) continue;
			size_t end = line.find_last_not_of(" \t\r\n");
			line = line.substr(begin, end - begin + 1);
			uint32 id = 0;
			std::string error;
			if (!EQ::ParseEnrollableItemId(line, id, error)) {
				fmt::print(stderr, "error: invalid reviewed id '{}': {}\n", line, error);
				return 1;
			}
			reviewed_ids.push_back(id);
		}
	}
	if (reviewed_ids.empty()) {
		fmt::print(stderr, "error: reviewed list is empty\n");
		return 1;
	}

	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}
	EQ::ItemTierItemLookup lookup;
	uint32 max_key = 0;
	if (!LoadBaseItems(opts, database, lookup, max_key)) {
		return 1;
	}

	std::vector<EQ::ItemTierRow> tiers;
	std::vector<EQ::ItemTierEligibilityRow> eligibility;
	std::vector<EQ::ItemTierModifierRow> modifiers;
	std::vector<EQ::ItemTierOverrideRow> overrides;
	std::unique_ptr<EQ::ItemTierCatalog> live_catalog;
	std::string config_error;
	if (!EQ::QueryItemTierConfig(database, tiers, eligibility, modifiers, overrides, config_error) ||
		!EQ::ItemTierCatalog::Build(tiers, eligibility, modifiers, overrides, lookup, live_catalog, config_error)) {
		fmt::print(stderr, "error: live tier configuration failed validation: {}\n", config_error);
		return 1;
	}

	EQ::PlannerDigestState digest;
	ForEachItem(lookup, std::min(max_key, 32767u), [&](uint32 id, const EQ::ItemData& item) {
		digest.Add(item);
	});

	EQ::PlannerExportRequest request;
	request.reviewed_ids = reviewed_ids;
	request.profile = profile;
	request.plan_catalog_fingerprint = plan_fingerprint;
	request.plan_base_digest = plan_digest;
	request.plan_candidate_groups = plan_groups;
	request.tiers = tiers;
	request.live_eligibility = eligibility;
	request.live_modifiers = modifiers;
	request.live_overrides = overrides;
	request.live_catalog_fingerprint = live_catalog->Fingerprint();
	request.live_base_digest = digest.Finish();
	request.lookup = lookup;

	auto result = EQ::GeneratePlannerExportSql(request);
	if (!result.ok) {
		fmt::print(stderr, "export refused: {}\n", result.error);
		for (const auto& failure : result.failures) {
			fmt::print(stderr, "  {}\n", failure);
		}
		return 1;
	}

	// Write the file set. Nothing is applied to the database.
	auto write = [&](const char* name, const std::string& content) {
		std::ofstream out(opts.out_dir + "/" + name);
		if (!out) {
			fmt::print(stderr, "error: cannot write {}/{}\n", opts.out_dir, name);
			exit(1);
		}
		out << content;
	};
	write("preflight.sql", result.preflight_sql);
	write("enrollment.sql", result.enrollment_sql);
	write("postflight.sql", result.postflight_sql);
	write("manifest.txt", result.manifest);
	write("rollback.sql", result.rollback_sql);

	fmt::print("export generated: preflight.sql, enrollment.sql, postflight.sql, manifest.txt, rollback.sql\n");
	fmt::print("unchanged (already enrolled): {}\n", result.unchanged.size());
	fmt::print("NOTE: files are generated only; nothing was applied to the database.\n");
	return 0;
}

// ---------------------------------------------------------------------------
// validate-config
// ---------------------------------------------------------------------------

int RunValidateConfig(const Options& opts)
{
	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}
	EQ::ItemTierItemLookup lookup;
	uint32 max_key = 0;
	if (!LoadBaseItems(opts, database, lookup, max_key)) {
		return 1;
	}
	std::vector<EQ::ItemTierRow> tiers;
	std::vector<EQ::ItemTierEligibilityRow> eligibility;
	std::vector<EQ::ItemTierModifierRow> modifiers;
	std::vector<EQ::ItemTierOverrideRow> overrides;
	std::unique_ptr<EQ::ItemTierCatalog> catalog;
	std::string error;
	if (!EQ::QueryItemTierConfig(database, tiers, eligibility, modifiers, overrides, error) ||
		!EQ::ItemTierCatalog::Build(tiers, eligibility, modifiers, overrides, lookup, catalog, error)) {
		fmt::print(stderr, "configuration validation failed: {}\n", error);
		return 1;
	}
	fmt::print("configuration valid: tiers={} eligibility={} modifiers={} overrides={} fingerprint={}\n",
		tiers.size(), eligibility.size(), modifiers.size(), overrides.size(), catalog->Fingerprint());
	return 0;
}

} // anonymous namespace

int main(int argc, char** argv)
{
	RegisterExecutablePlatform(ExePlatformClientImport);
	LogSys.LoadLogSettingsDefaults();
	PathManager::Instance()->Init();

	std::string command;
	Options opts;
	if (!ParseArgs(argc, argv, command, opts)) {
		PrintUsage(argv[0]);
		return 2;
	}

	if (command == "scan" || command == "export") {
		std::error_code ec;
		std::filesystem::create_directories(opts.out_dir, ec);
	}

	if (command == "scan") return RunScan(opts);
	if (command == "export") return RunExport(opts);
	if (command == "validate-config") return RunValidateConfig(opts);

	fmt::print(stderr, "error: unknown command '{}'\n", command);
	PrintUsage(argv[0]);
	return 2;
}