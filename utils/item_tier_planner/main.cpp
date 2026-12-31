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
#include "../../common/json/json.hpp" // nlohmann::json for loot_plan.json / manifest.json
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
	// Phase 6C loot commands.
	std::string npc_profiles_file;   // loot-scan: npc_type_id,profile CSV
	std::string profile_rates_file;  // loot-scan: profile,heroic_bp,legendary_bp CSV
	std::string manifest_file;       // loot-verify: BATCH/manifest.json
	std::string expect;              // loot-verify: staged | active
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
		"  {0} loot-scan --config DIR --items-from db|sharedmem --out SCAN [options]\n"
		"  {0} loot-export --config DIR --items-from db|sharedmem --plan SCAN/loot_plan.json\n"
		"                 --reviewed reviewed_pairs.csv --out BATCH [options]\n"
		"  {0} loot-verify --config DIR --items-from db|sharedmem --manifest BATCH/manifest.json\n"
		"                 --expect staged|active\n"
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
		"loot-scan options:\n"
		"  --npc-profiles FILE     optional npc_type_id,profile CSV (exact keys only)\n"
		"  --profile-rates FILE    optional profile,heroic_bp,legendary_bp CSV\n"
		"  --out DIR               output directory (default .)\n"
		"loot-export options:\n"
		"  --reviewed FILE         reviewed pairs CSV (decision columns: approved,\n"
		"                          enable_item_grants; template from loot-scan)\n"
		"  --plan FILE             SCAN/loot_plan.json from loot-scan\n"
		"  --npc-profiles/--profile-rates  must match the scan that produced the plan\n"
		"  --out DIR               output directory for SQL/manifest files\n"
		"loot-verify options:\n"
		"  --manifest FILE         BATCH/manifest.json from loot-export\n"
		"  --expect staged|active  expected database state (checks rows, not reloads)\n"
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
		else if (arg == "--npc-profiles") opts.npc_profiles_file = next();
		else if (arg == "--profile-rates") opts.profile_rates_file = next();
		else if (arg == "--manifest") opts.manifest_file = next();
		else if (arg == "--expect") opts.expect = next();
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

// ---------------------------------------------------------------------------
// Phase 6C: loot pair discovery (bulk, read-only). One candidate per exact
// (npc_type_id, item_id) pair; every static path is retained until after
// classification. Mirrors zone/loot.cpp semantics: loot-table probability,
// multipliers, drop limits, fractional chances, expansion and content flags.
// ---------------------------------------------------------------------------

struct LootScanData {
	std::vector<EQ::PlannerNpcPair> pairs;
	std::vector<EQ::ItemTierLootRule> rules; // all rules, enabled and disabled
	std::vector<EQ::ItemTierRow> tiers;
	std::vector<EQ::ItemTierEligibilityRow> eligibility;
	std::vector<EQ::ItemTierModifierRow> modifiers;
	std::vector<EQ::ItemTierOverrideRow> overrides;
	std::map<uint32, bool> item_grants; // enrolled item_id -> allow_new_grants
	std::map<uint8, bool> tier_grants;  // tier_id -> allow_new_grants
	EQ::ItemTierItemLookup lookup;
	uint32 max_key = 0;
	std::string catalog_fingerprint;
	std::string base_digest;
	std::string content_fingerprint;
	std::string source_fingerprint;
	std::string rules_fingerprint;
	std::string profiles_fingerprint;
	std::string fingerprint; // combined plan fingerprint
	std::vector<std::string> warnings;
};

// Reads a file fully; false when it cannot be opened.
bool ReadWholeFile(const std::string& path, std::string& out)
{
	std::ifstream in(path);
	if (!in) {
		return false;
	}
	std::ostringstream buffer;
	buffer << in.rdbuf();
	out = buffer.str();
	return true;
}

std::string JoinIds(const std::vector<uint32>& ids)
{
	std::string out;
	for (uint32 id : ids) {
		if (!out.empty()) out += ",";
		out += std::to_string(id);
	}
	return out;
}

bool CollectLootScanData(const Options& opts, SharedDatabase& database, LootScanData& data, std::string& error)
{
	if (!LoadBaseItems(opts, database, data.lookup, data.max_key)) {
		error = "failed to load base items";
		return false;
	}

	// Live configuration through the production validator.
	if (!EQ::QueryItemTierConfig(database, data.tiers, data.eligibility, data.modifiers, data.overrides, error)) {
		return false;
	}
	std::unique_ptr<EQ::ItemTierCatalog> catalog;
	if (!EQ::ItemTierCatalog::Build(data.tiers, data.eligibility, data.modifiers, data.overrides,
			data.lookup, catalog, error)) {
		return false;
	}
	data.catalog_fingerprint = catalog->Fingerprint();
	for (const auto& row : data.tiers) {
		data.tier_grants[row.tier_id] = row.allow_new_grants;
	}
	for (const auto& row : data.eligibility) {
		data.item_grants[row.item_id] = row.allow_new_grants;
	}

	// All Phase 4 rules, including disabled rows (never assumed absent).
	if (!EQ::QueryItemTierLootRules(database, data.rules, error)) {
		error = fmt::format("loot rule query failed: {}", error);
		return false;
	}

	// Enrollment manifest: unique enrolled ids with their grant state.
	std::vector<uint32> enrolled_ids;
	for (const auto& row : data.eligibility) {
		enrolled_ids.push_back(row.item_id);
	}
	std::sort(enrolled_ids.begin(), enrolled_ids.end());
	enrolled_ids.erase(std::unique(enrolled_ids.begin(), enrolled_ids.end()), enrolled_ids.end());

	// Bulk pair-level path discovery for enrolled items. Keep lootdrop_entries
	// outermost (MariaDB 10.11 join-order quirk verified against the base
	// dump). All drop semantics columns are selected so classification can
	// mirror zone/loot.cpp exactly.
	std::vector<EQ::PlannerLootSourcePath> paths;
	std::map<uint32, std::string> npc_names;
	std::map<uint32, uint8> npc_levels;
	std::map<uint32, bool> npc_raid;
	std::map<uint32, bool> npc_rare;
	std::set<uint32> discovered_npcs;
	for (size_t i = 0; i < enrolled_ids.size(); i += 500) {
		const size_t end = std::min(enrolled_ids.size(), i + 500);
		std::string id_list;
		for (size_t j = i; j < end; ++j) {
			if (!id_list.empty()) id_list += ",";
			id_list += std::to_string(enrolled_ids[j]);
		}
		auto result = database.QueryDatabase(fmt::format(
			"SELECT n.id, n.name, n.level, n.raid_target, n.rare_spawn,"
			" de.item_id, de.lootdrop_id, de.chance,"
			" le.loottable_id, le.probability, le.droplimit, le.mindrop, le.multiplier_min,"
			" de.min_expansion, de.max_expansion, de.content_flags, de.content_flags_disabled,"
			" ld.min_expansion, ld.max_expansion, ld.content_flags, ld.content_flags_disabled,"
			" lt.min_expansion, lt.max_expansion, lt.content_flags, lt.content_flags_disabled"
			" FROM lootdrop_entries de"
			" JOIN loottable_entries le ON le.lootdrop_id = de.lootdrop_id"
			" JOIN lootdrop ld ON ld.id = de.lootdrop_id"
			" JOIN loottable lt ON lt.id = le.loottable_id"
			" JOIN npc_types n ON n.loottable_id = le.loottable_id"
			" WHERE de.item_id IN ({})"
			" ORDER BY n.id, de.item_id, de.lootdrop_id, le.loottable_id", id_list));
		if (!result.Success()) {
			error = fmt::format("loot source discovery failed: {}", result.ErrorMessage());
			return false;
		}
		for (auto row = result.begin(); row != result.end(); ++row) {
			auto num = [](const char* value) { return value ? strtoul(value, nullptr, 10) : 0u; };
			EQ::PlannerLootSourcePath path;
			path.npc_type_id = num(row[0]);
			path.item_id = num(row[5]);
			path.lootdrop_id = num(row[6]);
			path.chance = row[7] ? atof(row[7]) : 0.0;
			path.loottable_id = num(row[8]);
			path.probability = static_cast<uint8>(num(row[9]));
			path.droplimit = static_cast<uint8>(num(row[10]));
			path.mindrop = static_cast<uint8>(num(row[11]));
			path.multiplier_min = static_cast<uint8>(num(row[12]));

			// Production content filtering: zone loads lootdrop and
			// lootdrop_entries through ContentFilterCriteria and checks the
			// loottable flags in NPC::AddLootTable. All three must pass.
			auto passes = [&](int base) {
				ContentFlags flags;
				flags.min_expansion = static_cast<int16>(row[base] ? atoi(row[base]) : -1);
				flags.max_expansion = static_cast<int16>(row[base + 1] ? atoi(row[base + 1]) : -1);
				flags.content_flags = row[base + 2] ? row[base + 2] : "";
				flags.content_flags_disabled = row[base + 3] ? row[base + 3] : "";
				return WorldContentService::Instance()->DoesPassContentFiltering(flags);
			};
			path.content_ok = passes(13) && passes(17) && passes(21);

			paths.push_back(path);
			discovered_npcs.insert(path.npc_type_id);
			if (!npc_names.count(path.npc_type_id)) {
				npc_names[path.npc_type_id] = row[1] ? row[1] : "";
				npc_levels[path.npc_type_id] = static_cast<uint8>(num(row[2]));
				npc_raid[path.npc_type_id] = num(row[3]) != 0;
				npc_rare[path.npc_type_id] = num(row[4]) != 0;
			}
		}
	}

	// Known spawn zones for discovered NPC types (review context only: an NPC
	// type may be shared across zones, and the pair applies wherever that NPC
	// type uses the matching ordinary drop).
	std::vector<uint32> npc_list(discovered_npcs.begin(), discovered_npcs.end());
	std::map<uint32, std::vector<std::string>> npc_zones;
	for (size_t i = 0; i < npc_list.size(); i += 500) {
		const size_t end = std::min(npc_list.size(), i + 500);
		auto result = database.QueryDatabase(fmt::format(
			"SELECT DISTINCT se.npcID, s2.zone FROM spawnentry se"
			" JOIN spawn2 s2 ON s2.spawngroupID = se.spawngroupID AND s2.enabled = 1"
			" WHERE se.npcID IN ({})", JoinIds(std::vector<uint32>(npc_list.begin() + i, npc_list.begin() + end))));
		if (!result.Success()) {
			error = fmt::format("spawn zone query failed: {}", result.ErrorMessage());
			return false;
		}
		for (auto row = result.begin(); row != result.end(); ++row) {
			uint32 npc_id = row[0] ? strtoul(row[0], nullptr, 10) : 0;
			std::string zone = row[1] ? row[1] : "";
			auto& zones = npc_zones[npc_id];
			if (std::find(zones.begin(), zones.end(), zone) == zones.end()) {
				zones.push_back(zone);
			}
		}
	}
	for (auto& [npc_id, zones] : npc_zones) {
		std::sort(zones.begin(), zones.end());
	}

	// Optional operator profiles (exact npc keys; nothing auto-approved).
	EQ::PlannerPairContext context;
	context.npc_names = std::move(npc_names);
	context.npc_levels = std::move(npc_levels);
	context.npc_raid_targets = std::move(npc_raid);
	context.npc_rare_spawns = std::move(npc_rare);
	context.npc_spawn_zones = std::move(npc_zones);
	for (const auto& row : data.eligibility) {
		context.item_groups[row.item_id] = row.template_group;
		context.item_grants[row.item_id] = row.allow_new_grants;
		std::vector<uint8> tiers_for_item;
		for (uint8 tier = 1; tier <= 2; ++tier) {
			if (catalog->HasDefinition(row.item_id, tier)) {
				tiers_for_item.push_back(tier);
			}
		}
		context.item_tiers[row.item_id] = tiers_for_item;
		if (const auto* base = data.lookup(row.item_id)) {
			context.item_names[row.item_id] = base->Name;
			context.item_lore_markers[row.item_id] = base->Lore[0];
		}
	}
	context.tier_grants = data.tier_grants;
	for (const auto& rule : data.rules) {
		context.rules[{ rule.npc_type_id, rule.item_id }] = rule;
	}

	// Profiles fingerprint and expansion.
	{
		EQ::PlannerDigestState digest;
		if (!opts.npc_profiles_file.empty()) {
			std::string text;
			if (!ReadWholeFile(opts.npc_profiles_file, text)) {
				error = fmt::format("cannot open npc profiles file {}", opts.npc_profiles_file);
				return false;
			}
			std::vector<EQ::PlannerNpcProfileRow> rows;
			std::vector<std::string> errors;
			if (!EQ::ParsePlannerNpcProfilesCsv(text, rows, errors)) {
				error = fmt::format("invalid npc profiles file: {}", errors.empty() ? std::string("parse failed") : errors.front());
				return false;
			}
			for (const auto& row : rows) {
				context.npc_profiles[row.npc_type_id] = row.profile;
				digest.writer.U32(row.npc_type_id);
				digest.writer.Str(row.profile.c_str());
			}
		}
		if (!opts.profile_rates_file.empty()) {
			std::string text;
			if (!ReadWholeFile(opts.profile_rates_file, text)) {
				error = fmt::format("cannot open profile rates file {}", opts.profile_rates_file);
				return false;
			}
			std::vector<EQ::PlannerNpcProfileRateRow> rows;
			std::vector<std::string> errors;
			if (!EQ::ParsePlannerNpcProfileRatesCsv(text, rows, errors)) {
				error = fmt::format("invalid profile rates file: {}", errors.empty() ? std::string("parse failed") : errors.front());
				return false;
			}
			for (const auto& row : rows) {
				context.profile_rates[row.profile] = { row.heroic_bp, row.legendary_bp };
				digest.writer.Str(row.profile.c_str());
				digest.writer.U32(row.heroic_bp);
				digest.writer.U32(row.legendary_bp);
			}
			// A profile assigned to an NPC without rates is unsupported.
			for (const auto& [npc_id, profile] : context.npc_profiles) {
				if (!context.profile_rates.count(profile)) {
					error = fmt::format("npc {} uses profile '{}' which has no rate entry", npc_id, profile);
					return false;
				}
			}
		}
		data.profiles_fingerprint = digest.Finish();
	}

	data.pairs = EQ::AggregatePlannerLootPairs(std::move(paths), context);

	// Component fingerprints for the plan.
	{
		EQ::PlannerDigestState digest;
		ForEachItem(data.lookup, std::min(data.max_key, 32767u), [&](uint32 id, const EQ::ItemData& item) {
			digest.Add(item);
		});
		data.base_digest = digest.Finish();
	}
	{
		EQ::PlannerDigestState digest;
		digest.writer.I32(WorldContentService::Instance()->GetCurrentExpansion());
		for (const auto& flag : WorldContentService::Instance()->GetContentFlagsEnabled()) {
			digest.writer.Str(flag.c_str());
		}
		for (const auto& flag : WorldContentService::Instance()->GetContentFlagsDisabled()) {
			digest.writer.Str(flag.c_str());
		}
		data.content_fingerprint = digest.Finish();
	}
	{
		EQ::PlannerDigestState digest;
		for (const auto& pair : data.pairs) {
			for (const auto& path : pair.paths) {
				digest.writer.U32(path.npc_type_id);
				digest.writer.U32(path.item_id);
				digest.writer.U32(path.lootdrop_id);
				digest.writer.U32(path.loottable_id);
				digest.writer.I32(static_cast<int32>(path.chance * 1000.0));
				digest.writer.U8(path.probability);
				digest.writer.U8(path.droplimit);
				digest.writer.U8(path.mindrop);
				digest.writer.U8(path.multiplier_min);
				digest.writer.U8(path.content_ok ? 1 : 0);
			}
		}
		data.source_fingerprint = digest.Finish();
	}
	{
		// Rules fingerprint: the production ruleset fingerprint when the live
		// ruleset validates; otherwise a raw canonical digest plus a warning
		// (an invalid Phase 4 ruleset disables automatic rolls zone-wide).
		std::unique_ptr<EQ::ItemTierLootRules> built;
		std::string rules_error;
		if (EQ::ItemTierLootRules::Build(data.rules, *catalog, built, rules_error)) {
			data.rules_fingerprint = built->Fingerprint();
		} else {
			data.warnings.push_back(fmt::format("live item_tier_loot_rules is invalid: {}", rules_error));
			EQ::PlannerDigestState digest;
			for (const auto& rule : data.rules) {
				digest.writer.U32(rule.npc_type_id);
				digest.writer.U32(rule.item_id);
				digest.writer.U32(rule.heroic_bp);
				digest.writer.U32(rule.legendary_bp);
				digest.writer.U8(rule.enabled ? 1 : 0);
			}
			data.rules_fingerprint = digest.Finish();
		}
	}
	{
		EQ::PlannerDigestState digest;
		digest.writer.Str(data.catalog_fingerprint.c_str());
		digest.writer.Str(data.base_digest.c_str());
		digest.writer.Str(data.content_fingerprint.c_str());
		digest.writer.Str(data.source_fingerprint.c_str());
		digest.writer.Str(data.rules_fingerprint.c_str());
		digest.writer.Str(data.profiles_fingerprint.c_str());
		data.fingerprint = digest.Finish();
	}
	return true;
}

std::string SourceIdsForPair(const EQ::PlannerNpcPair& pair)
{
	std::string out;
	size_t shown = 0;
	for (const auto& path : pair.paths) {
		if (shown++ >= 20) {
			out += fmt::format(";+{} more", pair.paths.size() - shown);
			break;
		}
		if (!out.empty()) out += ";";
		out += fmt::format("{}:{}", path.lootdrop_id, path.loottable_id);
	}
	return out;
}

std::string PairCsvRow(const EQ::PlannerNpcPair& pair)
{
	std::string zones;
	for (size_t i = 0; i < pair.spawn_zones.size() && i < 8; ++i) {
		if (!zones.empty()) zones += ";";
		zones += pair.spawn_zones[i];
	}
	if (pair.spawn_zones.size() > 8) {
		zones += fmt::format(";+{} more", pair.spawn_zones.size() - 8);
	}
	std::string tiers;
	for (uint8 tier : pair.available_tiers) {
		if (!tiers.empty()) tiers += ";";
		tiers += std::to_string(static_cast<unsigned>(tier));
	}
	return fmt::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n",
		pair.npc_type_id,
		EQ::EscapeCsvField(pair.npc_name).c_str(),
		pair.npc_level,
		pair.raid_target ? 1 : 0,
		pair.rare_spawn ? 1 : 0,
		EQ::EscapeCsvField(zones).c_str(),
		pair.has_live_spawn ? 1 : 0,
		pair.item_id,
		EQ::EscapeCsvField(pair.item_name).c_str(),
		EQ::EscapeCsvField(pair.template_group).c_str(),
		pair.lore_marker ? pair.lore_marker : '-',
		EQ::EscapeCsvField(tiers).c_str(),
		pair.enrolled ? 1 : 0,
		pair.item_grants_enabled ? 1 : 0,
		pair.path_count,
		pair.verified_count,
		pair.conditional_count,
		pair.zero_chance_count,
		pair.content_restricted_count,
		EQ::PlannerLootPathStatusName(pair.status),
		EQ::EscapeCsvField(SourceIdsForPair(pair)).c_str(),
		pair.has_rule ? 1 : 0,
		pair.rule_enabled ? 1 : 0,
		pair.rule_heroic_bp,
		pair.rule_legendary_bp,
		pair.effective.normal,
		pair.effective.heroic,
		pair.effective.legendary,
		EQ::EscapeCsvField(pair.profile).c_str(),
		pair.proposed_heroic_bp,
		pair.proposed_legendary_bp);
}

int RunLootScan(const Options& opts)
{
	auto start = std::chrono::steady_clock::now();
	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}
	LootScanData data;
	std::string error;
	if (!CollectLootScanData(opts, database, data, error)) {
		fmt::print(stderr, "error: loot scan failed: {}\n", error);
		return 1;
	}
	for (const auto& warning : data.warnings) {
		fmt::print(stderr, "warning: {}\n", warning);
	}

	// --- pair CSV -------------------------------------------------------------
	{
		std::ofstream csv(opts.out_dir + "/loot_scan.csv");
		if (!csv) {
			fmt::print(stderr, "error: cannot write {}/loot_scan.csv\n", opts.out_dir);
			return 1;
		}
		csv << "npc_type_id,npc_name,npc_level,raid_target,rare_spawn,spawn_zones,has_live_spawn,"
		    << "item_id,item_name,template_group,lore,available_tiers,enrolled,item_grants_enabled,"
		    << "path_count,verified_paths,conditional_paths,zero_chance_paths,content_restricted_paths,status,"
		    << "source_ids,has_rule,rule_enabled,rule_heroic_bp,rule_legendary_bp,"
		    << "eff_normal,eff_heroic,eff_legendary,profile,proposed_heroic_bp,proposed_legendary_bp\n";
		for (const auto& pair : data.pairs) {
			csv << PairCsvRow(pair);
		}
	}

	// --- reviewed pairs template ------------------------------------------------
	// Every discovered pair gets a row; profile expansion pre-fills rates for
	// verified pairs only. approved and enable_item_grants always start at 0:
	// nothing is auto-approved.
	{
		std::ofstream template_csv(opts.out_dir + "/reviewed_pairs_template.csv");
		if (!template_csv) {
			fmt::print(stderr, "error: cannot write {}/reviewed_pairs_template.csv\n", opts.out_dir);
			return 1;
		}
		template_csv << "npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants,"
		             << "profile,npc_name,item_name,status\n";
		for (const auto& pair : data.pairs) {
			template_csv << fmt::format("{},{},{},{},0,0,{},{},{},{}\n",
				pair.npc_type_id, pair.item_id,
				pair.proposed_heroic_bp, pair.proposed_legendary_bp,
				EQ::EscapeCsvField(pair.profile).c_str(),
				EQ::EscapeCsvField(pair.item_name + " @" + pair.npc_name).c_str(),
				EQ::EscapeCsvField("pair #" + std::to_string(pair.item_id)).c_str(),
				EQ::PlannerLootPathStatusName(pair.status));
		}
	}

	// --- summary -----------------------------------------------------------------
	{
		std::set<uint32> unique_npcs;
		std::set<uint32> unique_items;
		std::map<std::string, uint32> status_counts;
		std::map<std::string, uint32> rule_state_counts;
		uint32 with_live_spawn = 0;
		uint32 effective_rule_pairs = 0;
		uint32 raid_pairs = 0;
		uint32 rare_pairs = 0;
		for (const auto& pair : data.pairs) {
			unique_npcs.insert(pair.npc_type_id);
			unique_items.insert(pair.item_id);
			status_counts[EQ::PlannerLootPathStatusName(pair.status)]++;
			rule_state_counts[pair.has_rule ? (pair.rule_enabled ? "enabled" : "disabled") : "none"]++;
			if (pair.has_live_spawn) with_live_spawn++;
			if (pair.has_rule && pair.rule_enabled &&
				(pair.effective.heroic > 0 || pair.effective.legendary > 0)) {
				effective_rule_pairs++;
			}
			if (pair.raid_target) raid_pairs++;
			if (pair.rare_spawn) rare_pairs++;
		}
		// Enrolled items with no static loot source at all (unlinked items).
		std::set<uint32> items_with_paths;
		for (const auto& pair : data.pairs) {
			items_with_paths.insert(pair.item_id);
		}
		std::vector<uint32> unlinked_items;
		for (const auto& row : data.eligibility) {
			if (!items_with_paths.count(row.item_id)) {
				unlinked_items.push_back(row.item_id);
			}
		}
		// Rules without any current static source (flagged, never deleted).
		std::set<std::pair<uint32, uint32>> pair_keys;
		for (const auto& pair : data.pairs) {
			pair_keys.insert({ pair.npc_type_id, pair.item_id });
		}
		std::vector<EQ::ItemTierLootRule> sourceless_rules;
		for (const auto& rule : data.rules) {
			if (!pair_keys.count({ rule.npc_type_id, rule.item_id })) {
				sourceless_rules.push_back(rule);
			}
		}
		uint32 enabled_rules = 0;
		for (const auto& rule : data.rules) {
			if (rule.enabled) enabled_rules++;
		}

		std::ofstream summary(opts.out_dir + "/loot_scan_summary.txt");
		if (!summary) {
			fmt::print(stderr, "error: cannot write {}/loot_scan_summary.txt\n", opts.out_dir);
			return 1;
		}
		summary << "HEROIC_PHASE6C loot scan summary\n";
		summary << fmt::format("catalog fingerprint: {}\n", data.catalog_fingerprint);
		summary << fmt::format("base digest: {}\n", data.base_digest);
		summary << fmt::format("content fingerprint: {}\n", data.content_fingerprint);
		summary << fmt::format("source fingerprint: {}\n", data.source_fingerprint);
		summary << fmt::format("rules fingerprint: {}\n", data.rules_fingerprint);
		summary << fmt::format("profiles fingerprint: {}\n", data.profiles_fingerprint);
		summary << fmt::format("plan fingerprint: {}\n", data.fingerprint);
		for (const auto& warning : data.warnings) {
			summary << fmt::format("warning: {}\n", warning);
		}
		summary << fmt::format("enrolled items: {}\n", data.eligibility.size());
		summary << fmt::format("items with static loot sources: {}\n", items_with_paths.size());
		summary << fmt::format("enrolled items without any static source (unlinked): {}\n", unlinked_items.size());
		for (size_t i = 0; i < unlinked_items.size() && i < 20; ++i) {
			summary << fmt::format("  unlinked item {}\n", unlinked_items[i]);
		}
		summary << fmt::format("unique NPC types with sources: {}\n", unique_npcs.size());
		summary << fmt::format("unique items with sources: {}\n", unique_items.size());
		summary << fmt::format("candidate pairs (one per exact npc/item): {}\n", data.pairs.size());
		summary << "pair status counts:\n";
		for (const auto& [status, count] : status_counts) {
			summary << fmt::format("  {:18} {}\n", status, count);
		}
		summary << "rule state counts:\n";
		for (const auto& [state, count] : rule_state_counts) {
			summary << fmt::format("  {:10} {}\n", state, count);
		}
		summary << fmt::format("live Phase 4 rules: {} (enabled {})\n", data.rules.size(), enabled_rules);
		summary << fmt::format("pairs whose enabled rule is effective (rates > 0 under current grants): {}\n",
			effective_rule_pairs);
		summary << fmt::format("rules without any current static source (flagged, not deleted): {}\n",
			sourceless_rules.size());
		for (const auto& rule : sourceless_rules) {
			summary << fmt::format("  sourceless rule ({}, {}) {}:{} bp enabled={}\n",
				rule.npc_type_id, rule.item_id, rule.heroic_bp, rule.legendary_bp, rule.enabled ? 1 : 0);
		}
		// Potential sources vs actual live spawns: static discovery counts NPC
		// types, not spawns; an NPC type may be shared across zones.
		summary << fmt::format("pairs with a known live spawn zone: {} (potential static sources, not spawn counts)\n",
			with_live_spawn);
		summary << fmt::format("pairs on raid_target NPCs: {} (unset flags are not read as 'regular')\n", raid_pairs);
		summary << fmt::format("pairs on rare_spawn NPCs: {}\n", rare_pairs);
		summary << "note: an NPC type may be shared across zones; a pair applies wherever that NPC type\n"
		         << "      uses the matching ordinary drop. Spawn zones shown are review context only.\n";
		summary << fmt::format("elapsed: {} ms\n",
			std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
	}

	// --- plan (machine-readable) --------------------------------------------------
	{
		nlohmann::json plan;
		plan["schema"] = "heroic_phase6c/1";
		plan["fingerprint"] = data.fingerprint;
		plan["components"] = {
			{ "catalog", data.catalog_fingerprint },
			{ "base_digest", data.base_digest },
			{ "content", data.content_fingerprint },
			{ "source", data.source_fingerprint },
			{ "rules", data.rules_fingerprint },
			{ "profiles", data.profiles_fingerprint },
		};
		nlohmann::json pairs = nlohmann::json::array();
		for (const auto& pair : data.pairs) {
			pairs.push_back({
				{ "npc_type_id", pair.npc_type_id },
				{ "item_id", pair.item_id },
				{ "npc_name", pair.npc_name },
				{ "item_name", pair.item_name },
				{ "status", EQ::PlannerLootPathStatusName(pair.status) },
				{ "path_count", pair.path_count },
				{ "verified_count", pair.verified_count },
				{ "conditional_count", pair.conditional_count },
				{ "zero_chance_count", pair.zero_chance_count },
				{ "content_restricted_count", pair.content_restricted_count },
				{ "auto_suggest", pair.auto_suggest },
				{ "has_live_spawn", pair.has_live_spawn },
				{ "has_rule", pair.has_rule },
				{ "rule_enabled", pair.rule_enabled },
				{ "rule_heroic_bp", pair.rule_heroic_bp },
				{ "rule_legendary_bp", pair.rule_legendary_bp },
				{ "profile", pair.profile },
				{ "proposed_heroic_bp", pair.proposed_heroic_bp },
				{ "proposed_legendary_bp", pair.proposed_legendary_bp },
			});
		}
		plan["pairs"] = pairs;
		std::ofstream out(opts.out_dir + "/loot_plan.json");
		if (!out) {
			fmt::print(stderr, "error: cannot write {}/loot_plan.json\n", opts.out_dir);
			return 1;
		}
		out << plan.dump(2) << "\n";
	}

	auto elapsed = std::chrono::steady_clock::now() - start;
	{
		std::set<uint32> unique_npcs;
		std::set<uint32> unique_items;
		for (const auto& pair : data.pairs) {
			unique_npcs.insert(pair.npc_type_id);
			unique_items.insert(pair.item_id);
		}
		fmt::print("loot scan complete: {} pairs ({} unique npcs, {} unique items)\n",
			data.pairs.size(), unique_npcs.size(), unique_items.size());
	}
	fmt::print("plan fingerprint: {}\n", data.fingerprint);
	fmt::print("outputs: {}/loot_scan.csv, {}/loot_scan_summary.txt, {}/loot_plan.json, {}/reviewed_pairs_template.csv\n",
		opts.out_dir, opts.out_dir, opts.out_dir, opts.out_dir);
	fmt::print("elapsed: {} ms\n", std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
	return 0;
}

// ---------------------------------------------------------------------------
// loot-export (6C): reviewed pairs -> guarded staged/activated SQL files.
// ---------------------------------------------------------------------------

int RunLootExport(const Options& opts)
{
	if (opts.plan_file.empty() || opts.reviewed_file.empty()) {
		fmt::print(stderr, "error: loot-export requires --plan FILE and --reviewed FILE\n");
		return 2;
	}

	// Parse the scan plan.
	nlohmann::json plan;
	{
		std::ifstream in(opts.plan_file);
		if (!in) {
			fmt::print(stderr, "error: cannot open plan file {}\n", opts.plan_file);
			return 1;
		}
		try {
			plan = nlohmann::json::parse(in);
		} catch (const std::exception& e) {
			fmt::print(stderr, "error: plan file {} is not valid JSON: {}\n", opts.plan_file, e.what());
			return 1;
		}
	}
	const std::string plan_schema = plan.value("schema", "");
	const std::string plan_fingerprint = plan.value("fingerprint", "");

	// Parse the reviewed pairs CSV (strict).
	std::vector<EQ::PlannerReviewedPairRow> reviewed;
	{
		std::string text;
		if (!ReadWholeFile(opts.reviewed_file, text)) {
			fmt::print(stderr, "error: cannot open reviewed file {}\n", opts.reviewed_file);
			return 1;
		}
		std::vector<std::string> errors;
		if (!EQ::ParsePlannerReviewedPairsCsv(text, reviewed, errors)) {
			fmt::print(stderr, "error: invalid reviewed file:\n");
			for (const auto& error : errors) {
				fmt::print(stderr, "  {}\n", error);
			}
			return 1;
		}
	}

	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}
	LootScanData data;
	std::string error;
	if (!CollectLootScanData(opts, database, data, error)) {
		fmt::print(stderr, "error: loot export re-scan failed: {}\n", error);
		return 1;
	}
	for (const auto& warning : data.warnings) {
		fmt::print(stderr, "warning: {}\n", warning);
	}

	// Reconstruct plan pairs (membership validation only; live data is
	// authoritative for everything else).
	std::vector<EQ::PlannerNpcPair> plan_pairs;
	if (plan.contains("pairs") && plan["pairs"].is_array()) {
		for (const auto& entry : plan["pairs"]) {
			EQ::PlannerNpcPair pair;
			pair.npc_type_id = entry.value("npc_type_id", 0u);
			pair.item_id = entry.value("item_id", 0u);
			plan_pairs.push_back(pair);
		}
	}

	EQ::PlannerLootExportRequest request;
	request.plan_schema = plan_schema;
	request.plan_fingerprint = plan_fingerprint;
	request.live_fingerprint = data.fingerprint;
	request.plan_pairs = plan_pairs;
	request.live_pairs = data.pairs;
	request.reviewed = reviewed;
	request.live_rules = data.rules;
	request.live_item_grants = data.item_grants;
	request.tier_grants = data.tier_grants;
	request.tiers = data.tiers;
	request.live_eligibility = data.eligibility;
	request.live_modifiers = data.modifiers;
	request.live_overrides = data.overrides;
	request.lookup = data.lookup;

	auto result = EQ::GeneratePlannerLootExportSql(request);
	if (!result.ok) {
		fmt::print(stderr, "loot export refused: {}\n", result.error);
		for (const auto& failure : result.failures) {
			fmt::print(stderr, "  {}\n", failure);
		}
		for (const auto& blocked : result.blocked_items) {
			fmt::print(stderr, "  {}\n", blocked);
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
	write("stage.sql", result.stage_sql);
	write("activate.sql", result.activate_sql);
	write("postflight.sql", result.postflight_sql);
	write("rollback.sql", result.rollback_sql);
	write("manifest.json", result.manifest_json);
	write("diff.txt", result.diff_text);

	// Report counts from the generated manifest (authoritative).
	size_t new_pairs = 0;
	try {
		new_pairs = nlohmann::json::parse(result.manifest_json)["counts"]["new_pairs"].get<size_t>();
	} catch (const std::exception&) {
		new_pairs = 0;
	}
	fmt::print("loot export generated: preflight.sql, stage.sql, activate.sql, postflight.sql, rollback.sql, manifest.json, diff.txt\n");
	fmt::print("new pairs: {} unchanged: {} skipped: {} not approved: {}\n",
		new_pairs, result.unchanged.size(), result.skipped.size(), result.not_approved.size());
	for (const auto& line : result.unchanged) {
		fmt::print("  = {}\n", line);
	}
	for (const auto& line : result.skipped) {
		fmt::print("  ! {}\n", line);
	}
	fmt::print("NOTE: files are generated only; nothing was applied to the database.\n");
	return 0;
}

// ---------------------------------------------------------------------------
// loot-verify: SELECT-only comparison of a manifest against live rows.
// ---------------------------------------------------------------------------

int RunLootVerify(const Options& opts)
{
	if (opts.manifest_file.empty()) {
		fmt::print(stderr, "error: loot-verify requires --manifest FILE\n");
		return 2;
	}
	if (opts.expect != "staged" && opts.expect != "active") {
		fmt::print(stderr, "error: loot-verify requires --expect staged|active\n");
		return 2;
	}

	nlohmann::json manifest;
	{
		std::ifstream in(opts.manifest_file);
		if (!in) {
			fmt::print(stderr, "error: cannot open manifest {}\n", opts.manifest_file);
			return 1;
		}
		try {
			manifest = nlohmann::json::parse(in);
		} catch (const std::exception& e) {
			fmt::print(stderr, "error: manifest {} is not valid JSON: {}\n", opts.manifest_file, e.what());
			return 1;
		}
	}
	if (manifest.value("schema", "") != "heroic_phase6c_manifest/1") {
		fmt::print(stderr, "error: unsupported manifest schema\n");
		return 1;
	}

	EQ::PlannerLootVerifyRequest request;
	request.expect = opts.expect;
	std::vector<std::pair<uint32, uint32>> pair_keys;
	std::vector<uint32> item_ids;
	// Refuse empty or malformed manifests before touching the database: a
	// vacuous verification (zero pairs checked) must never report success.
	if (!manifest.contains("pairs") || !manifest["pairs"].is_array()) {
		fmt::print(stderr, "error: manifest {} has no pairs array\n", opts.manifest_file);
		return 1;
	}
	if (manifest["pairs"].empty()) {
		fmt::print(stderr, "error: manifest {} contains zero pairs; refusing to verify nothing\n",
		          opts.manifest_file);
		return 1;
	}
	static const char* kPairFields[] = { "npc_type_id", "item_id", "heroic_bp", "legendary_bp",
	                                     "original_item_grant", "item_grant_flip" };
	for (size_t idx = 0; idx < manifest["pairs"].size(); ++idx) {
		const auto& entry = manifest["pairs"][idx];
		if (!entry.is_object()) {
			fmt::print(stderr, "error: manifest pair [{}] is not an object\n", idx);
			return 1;
		}
		for (const char* field : kPairFields) {
			if (!entry.contains(field)) {
				fmt::print(stderr, "error: manifest pair [{}] is missing field '{}'\n", idx, field);
				return 1;
			}
		}
		EQ::PlannerLootVerifyRequest::ManifestPair pair;
		for (const char* field : { "npc_type_id", "item_id", "heroic_bp", "legendary_bp" }) {
			if (!entry[field].is_number_integer() || entry[field].get<int64>() < 0) {
				fmt::print(stderr, "error: manifest pair [{}] field '{}' must be a non-negative integer\n", idx, field);
				return 1;
			}
		}
		pair.npc_type_id = entry["npc_type_id"].get<uint32>();
		pair.item_id = entry["item_id"].get<uint32>();
		pair.heroic_bp = entry["heroic_bp"].get<uint32>();
		pair.legendary_bp = entry["legendary_bp"].get<uint32>();
		if (!entry["original_item_grant"].is_number_integer() ||
		    entry["original_item_grant"].get<int64>() < 0 || entry["original_item_grant"].get<int64>() > 1) {
			fmt::print(stderr, "error: manifest pair [{}] field 'original_item_grant' must be 0 or 1\n", idx);
			return 1;
		}
		pair.original_item_grant = static_cast<uint8>(entry["original_item_grant"].get<int64>());
		if (!entry["item_grant_flip"].is_boolean()) {
			fmt::print(stderr, "error: manifest pair [{}] field 'item_grant_flip' must be a boolean\n", idx);
			return 1;
		}
		pair.item_grant_flip = entry["item_grant_flip"].get<bool>();
		if (pair.npc_type_id == 0 || pair.item_id == 0 || pair.item_id > 32767 ||
		    pair.heroic_bp + pair.legendary_bp > 10000) {
			fmt::print(stderr, "error: manifest pair [{}] has out-of-range values\n", idx);
			return 1;
		}
		request.pairs.push_back(pair);
		pair_keys.emplace_back(pair.npc_type_id, pair.item_id);
		item_ids.push_back(pair.item_id);
	}
	std::sort(item_ids.begin(), item_ids.end());
	item_ids.erase(std::unique(item_ids.begin(), item_ids.end()), item_ids.end());

	SharedDatabase database;
	if (!ConnectDatabase(opts, database)) {
		return 1;
	}

	// Live rules for the manifest pairs (chunked IN lists).
	for (size_t i = 0; i < pair_keys.size(); i += 200) {
		std::string tuples;
		for (size_t j = i; j < std::min(pair_keys.size(), i + 200); ++j) {
			if (!tuples.empty()) tuples += ",";
			tuples += fmt::format("({}, {})", pair_keys[j].first, pair_keys[j].second);
		}
		auto result = database.QueryDatabase(fmt::format(
			"SELECT npc_type_id, item_id, heroic_bp, legendary_bp, enabled"
			" FROM item_tier_loot_rules WHERE (npc_type_id, item_id) IN ({})", tuples));
		if (!result.Success()) {
			fmt::print(stderr, "error: rule query failed: {}\n", result.ErrorMessage());
			return 1;
		}
		for (auto row = result.begin(); row != result.end(); ++row) {
			EQ::ItemTierLootRule rule;
			rule.npc_type_id = row[0] ? strtoul(row[0], nullptr, 10) : 0;
			rule.item_id = row[1] ? strtoul(row[1], nullptr, 10) : 0;
			rule.heroic_bp = row[2] ? strtoul(row[2], nullptr, 10) : 0;
			rule.legendary_bp = row[3] ? strtoul(row[3], nullptr, 10) : 0;
			rule.enabled = row[4] ? atoi(row[4]) != 0 : false;
			request.live_rules[{ rule.npc_type_id, rule.item_id }] = rule;
		}
	}

	// Live item grant flags.
	if (!item_ids.empty()) {
		auto result = database.QueryDatabase(fmt::format(
			"SELECT item_id, allow_new_grants FROM item_tier_eligibility WHERE item_id IN ({})",
			JoinIds(item_ids)));
		if (!result.Success()) {
			fmt::print(stderr, "error: eligibility query failed: {}\n", result.ErrorMessage());
			return 1;
		}
		for (auto row = result.begin(); row != result.end(); ++row) {
			uint32 item_id = row[0] ? strtoul(row[0], nullptr, 10) : 0;
			request.live_item_grants[item_id] = row[1] ? atoi(row[1]) != 0 : false;
		}
	}

	auto verify = EQ::VerifyPlannerLootBatch(request);
	if (!verify.ok) {
		fmt::print(stderr, "loot verify FAILED ({} mismatch(es), expect={}):\n",
			verify.mismatches.size(), opts.expect);
		for (const auto& mismatch : verify.mismatches) {
			fmt::print(stderr, "  {}\n", mismatch);
		}
		return 1;
	}
	fmt::print("loot verify OK: {} pair(s) match expect={} (database state only; process reloads not checked)\n",
		request.pairs.size(), opts.expect);
	return 0;
}

} // anonymous namespace

int main(int argc, char** argv)
{
	RegisterExecutablePlatform(ExePlatformClientImport);
	LogSys.LoadLogSettingsDefaults();

	std::string command;
	Options opts;
	if (!ParseArgs(argc, argv, command, opts)) {
		PrintUsage(argv[0]);
		return 2;
	}

	// Load an explicit --config before PathManager::Init so the singleton is
	// seeded from it (Init's default load would otherwise win and the flag
	// would be silently ignored).
	if (!opts.config_path.empty() && !EQEmuConfig::LoadConfig(opts.config_path)) {
		fmt::print(stderr, "error: unable to load configuration file\n");
		return 1;
	}
	PathManager::Instance()->Init();

	if (command == "scan" || command == "export" || command == "loot-scan" || command == "loot-export") {
		std::error_code ec;
		std::filesystem::create_directories(opts.out_dir, ec);
	}

	if (command == "scan") return RunScan(opts);
	if (command == "export") return RunExport(opts);
	if (command == "loot-scan") return RunLootScan(opts);
	if (command == "loot-export") return RunLootExport(opts);
	if (command == "loot-verify") return RunLootVerify(opts);
	if (command == "validate-config") return RunValidateConfig(opts);

	fmt::print(stderr, "error: unknown command '{}'\n", command);
	PrintUsage(argv[0]);
	return 2;
}