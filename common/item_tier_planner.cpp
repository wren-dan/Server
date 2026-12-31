// ---------------------------------------------------------------------------
// HEROIC_PHASE6: planner core. Classification, batch validation, simulation,
// CSV escaping, NPC-source deduplication and export SQL generation.
//
// Stat math, tier naming and configuration validation all stay in
// common/item_tier.* (EQ::ItemTierCatalog::Build, EQ::EvaluateItemTier,
// EQ::GenerateItemTierName, EQ::ParseEnrollableItemId). This file only
// orchestrates them: it never recomputes scaled values itself and never
// writes to a database.
// ---------------------------------------------------------------------------

#include "item_tier_planner.h"

#include "crc32.h"
#include "item_data.h"
#include "types.h" // strcasecmp mapping for Windows (repo portability path)

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string.h>
#ifndef _WINDOWS
#include <strings.h> // POSIX declaration of strcasecmp
#endif
#include <fmt/format.h>

#include "json/json.hpp" // nlohmann::json for the loot manifest (header-only)

namespace EQ {

namespace {

// Mirrors the production equipment-type whitelist in item_tier.cpp for
// classification reporting only; Build remains the authority on acceptance.
bool IsPlannerEquipmentType(uint8 item_type)
{
	switch (item_type) {
		case item::ItemType1HSlash:
		case item::ItemType2HSlash:
		case item::ItemType1HPiercing:
		case item::ItemType1HBlunt:
		case item::ItemType2HBlunt:
		case item::ItemType2HPiercing:
		case item::ItemTypeBow:
		case item::ItemTypeShield:
		case item::ItemTypeArmor:
		case item::ItemTypeJewelry:
		case item::ItemTypeMartial:
			return true;
		default:
			return false;
	}
}

bool IsPlannerWeaponType(uint8 item_type)
{
	switch (item_type) {
		case item::ItemType1HSlash:
		case item::ItemType2HSlash:
		case item::ItemType1HPiercing:
		case item::ItemType1HBlunt:
		case item::ItemType2HBlunt:
		case item::ItemType2HPiercing:
		case item::ItemTypeBow:
			return true;
		default:
			return false;
	}
}

// Quantity semantics mirror the production IsNormalQuantityItem rule:
// (MaxCharges < 1 && !stackable) || (MaxCharges == 1 && stackable && lore).
bool IsPlannerNormalQuantity(const ItemData& item)
{
	if (item.MaxCharges < 1 && !item.IsStackable()) {
		return true;
	}
	if (item.MaxCharges == 1 && item.IsStackable()) {
		const char lore = item.Lore[0];
		return lore == '*' || lore == '#';
	}
	return false;
}

// GM-like name detection for items whose flags are clear: tokens that mark
// admin/test gear regardless of GMFlag/MinStatus.
bool HasGmLikeNameToken(const char* name)
{
	if (!name || name[0] == '\0') {
		return false;
	}
	std::vector<std::string> tokens;
	const char* cursor = name;
	while (*cursor) {
		const char* start = cursor;
		while (*cursor && *cursor != ' ') {
			++cursor;
		}
		if (cursor > start) {
			tokens.emplace_back(start, cursor);
		}
		if (*cursor) {
			++cursor;
		}
	}
	for (const auto& token : tokens) {
		if (strcasecmp(token.c_str(), "GM") == 0 ||
			strcasecmp(token.c_str(), "TEST") == 0 ||
			strcasecmp(token.c_str(), "DEBUG") == 0) {
			return true;
		}
	}
	return false;
}

bool HasAnyEffect(const ItemData& item)
{
	return item.Click.Effect != 0 || item.Proc.Effect != 0 || item.Worn.Effect != 0 ||
		item.Focus.Effect != 0 || item.Scroll.Effect != 0 || item.Bard.Effect != 0;
}

} // anonymous namespace

// Canonical serialization for the reproducible base-data digest. Field order
// is fixed so the same loaded data always hashes identically.
void PlannerDigestState::Writer::Raw(const void* data, size_t size)
{
	crc = CRC32::Update(reinterpret_cast<const uint8*>(data), static_cast<uint32>(size), crc);
}
void PlannerDigestState::Writer::Str(const char* value) { Raw(value, strlen(value) + 1); }
void PlannerDigestState::Writer::U8(uint8 value) { Raw(&value, sizeof(value)); }
void PlannerDigestState::Writer::I8(int8 value) { Raw(&value, sizeof(value)); }
void PlannerDigestState::Writer::U16(uint16 value) { Raw(&value, sizeof(value)); }
void PlannerDigestState::Writer::I16(int16 value) { Raw(&value, sizeof(value)); }
void PlannerDigestState::Writer::U32(uint32 value) { Raw(&value, sizeof(value)); }
void PlannerDigestState::Writer::I32(int32 value) { Raw(&value, sizeof(value)); }

namespace {

void DigestUpdateItem(PlannerDigestState::Writer& writer, const ItemData& item)
{
	writer.U32(item.ID);
	writer.Str(item.Name);
	writer.Str(item.Lore);
	writer.Str(item.IDFile);
	writer.U8(item.MinStatus == 0 ? 0 : 1); // bucketed: status flag present or not
	writer.U8(item.NoDrop);
	writer.I16(item.ItemClass);
	writer.I32(item.Slots);
	writer.U16(item.Icon);
	writer.I16(item.HP);
	writer.I16(item.Mana);
	writer.I16(item.AC);
	writer.I8(item.MaxCharges);
	writer.I8(item.GMFlag);
	writer.U8(item.Delay);
	writer.U8(item.Damage);
	writer.U8(item.ItemType);
	writer.I32(item.Classes);
	writer.I32(item.Races);
	writer.I8(item.Stackable_);
	writer.I32(item.SkillModValue);
	writer.I8(item.AStr);
	writer.I8(item.ASta);
	writer.I8(item.AAgi);
	writer.I8(item.ADex);
	writer.I8(item.ACha);
	writer.I8(item.AInt);
	writer.I8(item.AWis);
	writer.I8(item.MR);
	writer.I8(item.FR);
	writer.I8(item.CR);
	writer.I8(item.DR);
	writer.I8(item.PR);
	writer.I32(item.FactionMod1);
	writer.I32(item.FactionMod2);
	writer.I32(item.FactionMod3);
	writer.I32(item.FactionMod4);
	writer.U32(item.Deity);
	writer.I8(item.QuestItemFlag ? 1 : 0);
	writer.I8(item.Tradeskills ? 1 : 0);
	// Special effects are part of the operator's review: a changed proc must
	// invalidate old plans through the base-data digest.
	auto effect = [&writer](const EQ::item::ItemEffect_Struct& e) {
		writer.I16(e.Effect);
		writer.I8(e.Type);
		writer.U8(e.Level);
		writer.U8(e.Level2);
	};
	effect(item.Click);
	effect(item.Proc);
	effect(item.Worn);
	effect(item.Focus);
	effect(item.Scroll);
	effect(item.Bard);
}

std::string JoinCsvIds(const std::vector<uint32>& ids)
{
	std::string joined;
	for (size_t i = 0; i < ids.size(); ++i) {
		if (i != 0) {
			joined += ", ";
		}
		joined += std::to_string(ids[i]);
	}
	return joined;
}

} // anonymous namespace

const char* PlannerCategoryName(PlannerCategory category)
{
	switch (category) {
		case PlannerCategory::Weapon: return "weapon";
		case PlannerCategory::Armor: return "armor";
		case PlannerCategory::Shield: return "shield";
		case PlannerCategory::Jewelry: return "jewelry";
		case PlannerCategory::Martial: return "martial";
		case PlannerCategory::Excluded: return "excluded";
	}
	return "excluded";
}

PlannerClassification ClassifyPlannerItem(const ItemData& item)
{
	PlannerClassification result;

	// Review flags first -- they apply to equipment-shaped items only.
	const char lore = item.Lore[0];
	result.review.lore = (lore == '*' || lore == '#' || lore == '~' || lore == '&');
	result.review.artifact = (lore == '#');
	result.review.no_drop = (item.NoDrop == 0);
	result.review.gm_like_name = HasGmLikeNameToken(item.Name);
	result.review.special_effects = HasAnyEffect(item);
	result.review.haste = (item.SkillModValue != 0);
	result.review.special_acquisition = item.QuestItemFlag || item.Tradeskills ||
		item.Deity != 0 || item.FactionMod1 != 0 || item.FactionMod2 != 0 ||
		item.FactionMod3 != 0 || item.FactionMod4 != 0;

	// Hard restrictions, in the same order the production Build enforces them.
	if (item.ID < 1 || item.ID > 32767) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = fmt::format("item_id {} out of enrollable range (must be 1..32767)", item.ID);
		return result;
	}
	if (item.Name[0] == '\0') {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "base item has an empty name";
		return result;
	}
	if (item.ItemClass != static_cast<int16>(item::ItemClassCommon)) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "item class is not common";
		return result;
	}
	if (!IsPlannerEquipmentType(item.ItemType)) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = fmt::format("item type {} is not eligible equipment", static_cast<unsigned>(item.ItemType));
		return result;
	}
	if (item.Slots == 0) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "item has no equipment slots";
		return result;
	}
	if (item.IsStackable()) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "item is stackable";
		return result;
	}
	if (!IsPlannerNormalQuantity(item)) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "item quantity is not normal (charge or stacked items are not eligible)";
		return result;
	}
	if (item.GMFlag != 0 || item.MinStatus > 0) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = fmt::format("GM/status restricted (GMFlag {}, MinStatus {})", static_cast<int>(item.GMFlag), static_cast<unsigned>(item.MinStatus));
		return result;
	}
	if (item.Classes == 0 || item.Races == 0) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "empty class or race mask (ambiguous equipment)";
		return result;
	}
	if (HasGmLikeNameToken(item.Name)) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = "GM-like name token despite clear flags";
		return result;
	}

	// Hand-to-hand weapons: the production type whitelist admits them but
	// IsDamageCompatibleItem omits ItemTypeMartial, so a Damage-group
	// enrollment would be rejected at Build. Report separately, never propose.
	if (item.ItemType == item::ItemTypeMartial) {
		result.category = PlannerCategory::Martial;
		result.ineligible_reason = "hand-to-hand weapon (ItemTypeMartial) is not damage-compatible; reported separately, not auto-enrolled";
		return result;
	}

	// Weapons without positive damage or delay cannot be meaningfully tiered.
	if (IsPlannerWeaponType(item.ItemType) && (item.Damage == 0 || item.Delay == 0)) {
		result.category = PlannerCategory::Excluded;
		result.exclusion_reason = fmt::format("weapon missing positive damage or delay (damage {}, delay {})", static_cast<unsigned>(item.Damage), static_cast<unsigned>(item.Delay));
		return result;
	}

	// Category assignment.
	switch (item.ItemType) {
		case item::ItemTypeShield:
			result.category = PlannerCategory::Shield;
			break;
		case item::ItemTypeArmor:
			result.category = PlannerCategory::Armor;
			break;
		case item::ItemTypeJewelry:
			result.category = PlannerCategory::Jewelry;
			break;
		default:
			if (IsPlannerWeaponType(item.ItemType)) {
				result.category = PlannerCategory::Weapon;
			} else {
				result.category = PlannerCategory::Excluded;
				result.exclusion_reason = fmt::format("item type {} has no planner category", static_cast<unsigned>(item.ItemType));
			}
			break;
	}

	// Unusual damage/delay ratio review flag (weapons only). Delay is never
	// scaled by tiers, so the ratio moves with damage alone.
	if (result.category == PlannerCategory::Weapon && item.Delay > 0) {
		const double ratio = static_cast<double>(item.Damage) / static_cast<double>(item.Delay);
		if (ratio < 0.25 || ratio > 1.5) {
			result.review.unusual_ratio = true;
			result.review.notes.push_back(fmt::format("unusual damage/delay ratio {:.2f}", ratio));
		}
	}

	result.eligible = true;
	return result;
}

const char* PlannerProfileName(PlannerProfile profile)
{
	return profile == PlannerProfile::Seed ? "seed" : "simulation";
}

bool ParsePlannerProfile(const std::string& text, PlannerProfile& out)
{
	if (text == "seed") {
		out = PlannerProfile::Seed;
		return true;
	}
	if (text == "simulation") {
		out = PlannerProfile::Simulation;
		return true;
	}
	return false;
}

std::string PlannerGroupForCategory(PlannerCategory category, PlannerProfile profile)
{
	switch (category) {
		case PlannerCategory::Weapon:
			return "weapon";
		case PlannerCategory::Armor:
			return profile == PlannerProfile::Seed ? "armor" : "armor_sim";
		case PlannerCategory::Shield:
			return profile == PlannerProfile::Seed ? "armor" : "shield_sim";
		case PlannerCategory::Jewelry:
			return profile == PlannerProfile::Seed ? "armor" : "jewelry_sim";
		case PlannerCategory::Martial:
		case PlannerCategory::Excluded:
			return "";
	}
	return "";
}

std::vector<ItemTierModifierRow> PlannerProfileExtraModifiers(PlannerProfile profile)
{
	std::vector<ItemTierModifierRow> rows;
	if (profile != PlannerProfile::Simulation) {
		return rows;
	}
	// Simulation-only groups for non-weapons: seed AC/HP/STR scaling plus
	// positive Mana scaled like HP and the remaining primary stats and
	// resists scaled like STR. Separate group names keep the existing armor
	// group (and its live multipliers) untouched.
	static const char* sim_groups[] = { "armor_sim", "shield_sim", "jewelry_sim" };
	static const char* scaled_stats[] = { "AC", "HP", "Mana", "AStr", "ASta", "AAgi", "ADex", "ACha", "AInt", "AWis", "MR", "FR", "CR", "DR", "PR" };
	static const int32 tier_bp[2][3] = {
		{ 12500, 15000, 15000 }, // tier 1: AC, HP, Mana
		{ 15000, 20000, 20000 }, // tier 2: AC, HP, Mana
	};
	static const int32 stat_bp[2] = { 12500, 15000 }; // remaining stats scale like STR
	for (const char* group : sim_groups) {
		for (uint8 tier = 1; tier <= 2; ++tier) {
			for (size_t i = 0; i < 3; ++i) {
				rows.push_back(ItemTierModifierRow{ group, tier, scaled_stats[i], tier_bp[tier - 1][i] });
			}
			for (size_t i = 3; i < 15; ++i) {
				rows.push_back(ItemTierModifierRow{ group, tier, scaled_stats[i], stat_bp[tier - 1] });
			}
		}
	}
	return rows;
}

PlannerBatchResult ValidatePlannerCandidates(
	const std::vector<ItemTierRow>& tiers,
	const std::vector<ItemTierEligibilityRow>& live_eligibility,
	const std::vector<ItemTierModifierRow>& live_modifiers,
	const std::vector<ItemTierOverrideRow>& live_overrides,
	const std::vector<ItemTierModifierRow>& extra_modifiers,
	const std::vector<PlannerCandidate>& candidates,
	const ItemTierItemLookup& lookup,
	size_t batch_size)
{
	PlannerBatchResult result;
	if (batch_size == 0) {
		batch_size = 64;
	}

	// Validate in batches through the production Build; bisect failures so
	// each rejected candidate carries its own production error reason.
	std::function<void(size_t, size_t)> validate_range =
		[&](size_t begin, size_t end) {
			if (begin >= end) {
				return;
			}
			std::vector<ItemTierEligibilityRow> rows = live_eligibility;
			for (size_t i = begin; i < end; ++i) {
				rows.push_back(ItemTierEligibilityRow{ candidates[i].item_id, candidates[i].template_group, false });
			}
			std::vector<ItemTierModifierRow> modifiers = live_modifiers;
			modifiers.insert(modifiers.end(), extra_modifiers.begin(), extra_modifiers.end());

			std::unique_ptr<ItemTierCatalog> catalog;
			std::string error;
			if (ItemTierCatalog::Build(tiers, rows, modifiers, live_overrides, lookup, catalog, error)) {
				for (size_t i = begin; i < end; ++i) {
					result.accepted.push_back(candidates[i].item_id);
				}
				return;
			}
			if (end - begin == 1) {
				result.rejected[candidates[begin].item_id] = error;
				return;
			}
			const size_t mid = begin + (end - begin) / 2;
			validate_range(begin, mid);
			validate_range(mid, end);
		};
	validate_range(0, candidates.size());

	// Rebuild the complete proposed catalog once (live rows preserved
	// as-is, accepted candidates added with allow_new_grants = 0).
	std::map<uint32, std::string> accepted_groups;
	for (const auto& candidate : candidates) {
		accepted_groups[candidate.item_id] = candidate.template_group;
	}
	std::vector<ItemTierEligibilityRow> proposed_rows = live_eligibility;
	for (uint32 item_id : result.accepted) {
		proposed_rows.push_back(ItemTierEligibilityRow{ item_id, accepted_groups[item_id], false });
	}
	std::vector<ItemTierModifierRow> proposed_modifiers = live_modifiers;
	proposed_modifiers.insert(proposed_modifiers.end(), extra_modifiers.begin(), extra_modifiers.end());

	std::string error;
	if (!ItemTierCatalog::Build(tiers, proposed_rows, proposed_modifiers, live_overrides, lookup, result.proposed, error)) {
		result.error = fmt::format("proposed catalog build failed: {}", error);
	}
	return result;
}

PlannerTierSimulation SimulatePlannerItem(const ItemTierCatalog& catalog, const ItemData& base, bool weapon)
{
	PlannerTierSimulation sim;

	ItemData normal{}, heroic{}, legendary{};
	std::string error;
	if (!EvaluateItemTier(catalog, base, static_cast<uint8>(ItemTier::Normal), normal, error)) {
		sim.error = error;
		return sim;
	}
	if (!EvaluateItemTier(catalog, base, static_cast<uint8>(ItemTier::Heroic), heroic, error)) {
		sim.overflow = (error.find("out of range") != std::string::npos);
		sim.error = error;
		return sim;
	}
	if (!EvaluateItemTier(catalog, base, static_cast<uint8>(ItemTier::Legendary), legendary, error)) {
		sim.overflow = (error.find("out of range") != std::string::npos);
		sim.error = error;
		return sim;
	}

	for (size_t i = 0; i < ItemTierStatCount; ++i) {
		const auto stat = static_cast<ItemTierStat>(i);
		sim.normal_stats[stat] = ReadItemTierStatValue(normal, stat);
		sim.heroic_stats[stat] = ReadItemTierStatValue(heroic, stat);
		sim.legendary_stats[stat] = ReadItemTierStatValue(legendary, stat);
		if (sim.heroic_stats[stat] != sim.normal_stats[stat] ||
			sim.legendary_stats[stat] != sim.normal_stats[stat]) {
			sim.changed_fields.push_back(stat);
		}
	}

	bool any_decrease = false;
	bool any_negative = false;
	bool heroic_equals_normal = true;
	bool heroic_equals_legendary = true;
	for (size_t i = 0; i < ItemTierStatCount; ++i) {
		const auto stat = static_cast<ItemTierStat>(i);
		if (sim.heroic_stats[stat] != sim.normal_stats[stat]) {
			heroic_equals_normal = false;
		}
		if (sim.legendary_stats[stat] != sim.heroic_stats[stat]) {
			heroic_equals_legendary = false;
		}
		if (sim.heroic_stats[stat] < sim.normal_stats[stat] ||
			sim.legendary_stats[stat] < sim.heroic_stats[stat]) {
			any_decrease = true;
		}
		if (sim.normal_stats[stat] >= 0 &&
			(sim.heroic_stats[stat] < 0 || sim.legendary_stats[stat] < 0)) {
			any_negative = true;
		}
	}
	sim.no_improvement = heroic_equals_normal;
	sim.equal_adjacent = heroic_equals_legendary;
	sim.regression = any_decrease;
	sim.negative_change = any_negative;

	if (weapon) {
		sim.damage_delay_ratio = base.Delay > 0
			? static_cast<double>(base.Damage) / static_cast<double>(base.Delay)
			: 0.0;
		const int64 normal_damage = sim.normal_stats[ItemTierStat::Damage];
		sim.damage_relative_change = normal_damage > 0
			? (static_cast<double>(sim.heroic_stats[ItemTierStat::Damage]) - static_cast<double>(normal_damage)) / static_cast<double>(normal_damage)
			: 0.0;
		sim.zero_damage_weapon = (sim.heroic_stats[ItemTierStat::Damage] <= 0);
	}

	sim.ok = true;
	return sim;
}

std::vector<PlannerNpcSource> DeduplicateNpcSources(std::vector<PlannerNpcSource> sources)
{
	std::sort(sources.begin(), sources.end(), [](const PlannerNpcSource& a, const PlannerNpcSource& b) {
		if (a.npc_type_id != b.npc_type_id) {
			return a.npc_type_id < b.npc_type_id;
		}
		return a.item_id < b.item_id;
	});
	sources.erase(std::unique(sources.begin(), sources.end(), [](const PlannerNpcSource& a, const PlannerNpcSource& b) {
		return a.npc_type_id == b.npc_type_id && a.item_id == b.item_id;
	}), sources.end());
	return sources;
}

std::string EscapeCsvField(const std::string& value)
{
	// Spreadsheet formula prefixes: a leading =, @, tab or CR turns the cell
	// into a formula in Excel/LibreOffice; + and - are guarded only when not
	// followed by a digit (so numeric values like "-5" stay intact). Prefix
	// guarded cells with a single quote so they render as inert text.
	std::string escaped = value;
	if (!escaped.empty()) {
		const char first = escaped[0];
		const bool sign = (first == '+' || first == '-');
		const bool sign_is_numeric = sign && escaped.size() > 1 && escaped[1] >= '0' && escaped[1] <= '9';
		if (first == '=' || first == '@' || first == '	' || first == '\r' || (sign && !sign_is_numeric)) {
			escaped = "'" + escaped;
		}
	}
	if (escaped.find_first_of(",\"\n\r") != std::string::npos) {
		std::string quoted = "\"";
		for (char c : escaped) {
			if (c == '"') {
				quoted += '"';
			}
			quoted += c;
		}
		quoted += '"';
		return quoted;
	}
	return escaped;
}

void PlannerDigestState::Add(const ItemData& item)
{
	DigestUpdateItem(writer, item);
}

std::string PlannerDigestState::Finish() const
{
	return fmt::format("{:08X}", CRC32::Finish(writer.crc));
}

PlannerExportResult GeneratePlannerExportSql(const PlannerExportRequest& request)
{
	PlannerExportResult result;

	// Simulation profiles are analysis-only: their candidate groups exist
	// purely for reporting and must never produce enrollment SQL.
	if (request.profile != PlannerProfile::Seed) {
		result.error = fmt::format(
			"export refused: profile {} is simulation-only; enrollment export requires the seed profile",
			PlannerProfileName(request.profile));
		return result;
	}
	if (request.reviewed_ids.empty()) {
		result.error = "export requires an explicit reviewed list of item ids (never export all candidates by default)";
		return result;
	}
	if (!request.lookup) {
		result.error = "export requires a base item lookup";
		return result;
	}
	if (request.plan_catalog_fingerprint != request.live_catalog_fingerprint) {
		result.error = fmt::format("stale plan: catalog fingerprint {} does not match live {}",
			request.plan_catalog_fingerprint, request.live_catalog_fingerprint);
		return result;
	}
	if (request.plan_base_digest != request.live_base_digest) {
		result.error = fmt::format("stale plan: base data digest {} does not match live {}",
			request.plan_base_digest, request.live_base_digest);
		return result;
	}

	// Sorted, unique reviewed ids.
	std::vector<uint32> ids = request.reviewed_ids;
	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

	// Revalidate every reviewed id against authoritative data.
	std::vector<ItemTierEligibilityRow> new_rows;
	for (uint32 item_id : ids) {
		const std::string where = fmt::format("reviewed item {}", item_id);
		const ItemData* base = request.lookup(item_id);
		if (!base) {
			result.failures.push_back(fmt::format("{}: base definition not found", where));
			continue;
		}
		// Already enrolled -> unchanged, reported not exported.
		bool already_enrolled = false;
		for (const auto& row : request.live_eligibility) {
			if (row.item_id == item_id) {
				already_enrolled = true;
				break;
			}
		}
		if (already_enrolled) {
			result.unchanged.push_back(item_id);
			continue;
		}
		auto group_it = request.plan_candidate_groups.find(item_id);
		if (group_it == request.plan_candidate_groups.end()) {
			result.failures.push_back(fmt::format("{}: not present in the scan plan (stale or unreviewed)", where));
			continue;
		}
		// Never trust the plan's group: reclassify from live base data and
		// require the plan to agree with the group derived from the item's
		// category under the export profile.
		auto cls = ClassifyPlannerItem(*base);
		std::string expected_group = PlannerGroupForCategory(cls.category, request.profile);
		if (expected_group.empty()) {
			result.failures.push_back(fmt::format(
				"{}: item is no longer proposed under profile {} ({})",
				where, PlannerProfileName(request.profile),
				cls.category == PlannerCategory::Excluded ? cls.exclusion_reason : cls.ineligible_reason));
			continue;
		}
		if (group_it->second != expected_group) {
			result.failures.push_back(fmt::format(
				"{}: plan group '{}' does not match category-derived group '{}' for profile {}",
				where, group_it->second, expected_group, PlannerProfileName(request.profile)));
			continue;
		}
		new_rows.push_back(ItemTierEligibilityRow{ item_id, expected_group, false });
	}

	if (!result.failures.empty()) {
		result.error = fmt::format("{} reviewed candidate(s) failed revalidation; first: {}",
			result.failures.size(), result.failures.front());
		return result;
	}
	if (new_rows.empty()) {
		result.error = "no new candidates in the reviewed list (all rows already enrolled)";
		return result;
	}

	// Only the rows actually inserted are the batch: preflight counts,
	// postflight counts, the manifest and the rollback all scope to these
	// ids, never to the full reviewed list (already-enrolled ids keep their
	// pre-existing grant state and must not be touched by rollback).
	std::vector<uint32> new_ids;
	new_ids.reserve(new_rows.size());
	for (const auto& row : new_rows) {
		new_ids.push_back(row.item_id);
	}

	// Validate the exact export set through the production Build one final
	// time, with the profile's extra group modifiers included in the plan.
	std::vector<ItemTierModifierRow> modifiers = request.live_modifiers;
	const auto extra = PlannerProfileExtraModifiers(request.profile);
	modifiers.insert(modifiers.end(), extra.begin(), extra.end());
	std::vector<ItemTierEligibilityRow> proposed = request.live_eligibility;
	proposed.insert(proposed.end(), new_rows.begin(), new_rows.end());

	std::unique_ptr<ItemTierCatalog> catalog;
	std::string error;
	if (!ItemTierCatalog::Build(request.tiers, proposed, modifiers, request.live_overrides, request.lookup, catalog, error)) {
		result.error = fmt::format("reviewed batch failed production validation: {}", error);
		return result;
	}

	// --- preflight checks ---------------------------------------------------
	result.preflight_sql = fmt::format(
		"-- HEROIC_PHASE6 export preflight (reviewed batch, profile {})\n"
		"-- Run against the target database before applying enrollment.sql.\n"
		"SELECT COUNT(*) AS existing_grant_rows FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({}) AND `allow_new_grants` = 1;\n"
		"SELECT COUNT(*) AS duplicate_rows FROM (\n"
		" SELECT `item_id` FROM `item_tier_eligibility` WHERE `item_id` IN ({})\n"
		" GROUP BY `item_id` HAVING COUNT(*) > 1) AS dupes;\n",
		PlannerProfileName(request.profile),
		JoinCsvIds(new_ids),
		JoinCsvIds(new_ids));

	// --- enrollment (transactional, explicit columns, grants = 0) -----------
	std::string values;
	for (const auto& row : new_rows) {
		if (!values.empty()) {
			values += ",\n";
		}
		values += fmt::format("  ({}, '{}', 0)", row.item_id, row.template_group);
	}
	std::string modifier_values;
	for (const auto& row : extra) {
		// Only include group definitions the live config does not already carry.
		bool live_has = false;
		for (const auto& live : request.live_modifiers) {
			if (live.template_group == row.template_group && live.tier_id == row.tier_id && live.stat == row.stat) {
				live_has = true;
				break;
			}
		}
		if (live_has) {
			continue;
		}
		if (!modifier_values.empty()) {
			modifier_values += ",\n";
		}
		modifier_values += fmt::format("  ('{}', {}, '{}', {})", row.template_group, static_cast<unsigned>(row.tier_id), row.stat, row.multiplier_bp);
	}

	result.enrollment_sql = fmt::format(
		"-- HEROIC_PHASE6 enrollment (reviewed batch, profile {})\n"
		"-- New eligibility rows default to allow_new_grants = 0: definitions exist,\n"
		"-- but no automatic grants or loot generation is enabled by this file.\n"
		"START TRANSACTION;\n"
		"INSERT INTO `item_tier_eligibility` (`item_id`, `template_group`, `allow_new_grants`)\n"
		"VALUES\n{};\n",
		PlannerProfileName(request.profile), values);
	if (!modifier_values.empty()) {
		result.enrollment_sql += fmt::format(
			"INSERT INTO `item_tier_modifiers` (`template_group`, `tier_id`, `stat`, `multiplier_bp`)\n"
			"VALUES\n{};\n", modifier_values);
	}
	result.enrollment_sql += "COMMIT;\n";

	// --- postflight counts ---------------------------------------------------
	result.postflight_sql = fmt::format(
		"-- HEROIC_PHASE6 postflight counts (run after enrollment.sql)\n"
		"SELECT COUNT(*) AS total_enrollments FROM `item_tier_eligibility`;\n"
		"SELECT COUNT(*) AS batch_enrollments FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({}) AND `allow_new_grants` = 0;\n"
		"SELECT COUNT(*) AS batch_grants_enabled FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({}) AND `allow_new_grants` = 1;\n",
		JoinCsvIds(new_ids), JoinCsvIds(new_ids));

	// --- batch manifest --------------------------------------------------------
	// Manifest entries cover exactly the inserted rows plus the unchanged
	// (already-enrolled) reviewed ids, so every reviewed id appears once.
	std::string manifest_rows;
	for (const auto& row : new_rows) {
		if (!manifest_rows.empty()) {
			manifest_rows += "\n";
		}
		const ItemData* base = request.lookup(row.item_id);
		manifest_rows += fmt::format("{}	{}	{} (group {})", row.item_id,
			base ? base->Name : "", "new (allow_new_grants=0)", row.template_group);
	}
	for (uint32 item_id : result.unchanged) {
		manifest_rows += fmt::format("\n{}		unchanged (already enrolled)", item_id);
	}
	result.manifest = fmt::format(
		"# HEROIC_PHASE6 export manifest\n"
		"# profile: {}\n"
		"# catalog fingerprint: {}\n"
		"# base digest: {}\n"
		"# new rows: {}, unchanged: {}\n"
		"# item_id\tname\tstatus\n{}",
		PlannerProfileName(request.profile),
		request.live_catalog_fingerprint,
		request.live_base_digest,
		new_rows.size(), result.unchanged.size(),
		manifest_rows);

	// --- rollback instructions ---------------------------------------------------
	// Rollback touches only the rows this batch inserted; already-enrolled
	// ids in the reviewed list keep whatever grant state they had before.
	result.rollback_sql = fmt::format(
		"-- HEROIC_PHASE6 rollback for the inserted batch rows only (ids: {})\n"
		"-- Rollback after issuance means DISABLING new grants while RETAINING\n"
		"-- definitions, so saved inventory and corpses still reconstruct:\n"
		"UPDATE `item_tier_eligibility` SET `allow_new_grants` = 0\n"
		" WHERE `item_id` IN ({});\n"
		"-- Remove staged definitions ONLY after verifying ownership, corpse and\n"
		"-- backup rows, rules, overrides and dependencies. Never bulk-delete:\n"
		"--   SELECT COUNT(*) FROM `item_tier_overrides` WHERE `item_id` IN ({});\n"
		"--   SELECT COUNT(*) FROM `item_tier_loot_rules` WHERE `item_id` IN ({});\n"
		"-- and audit character_inventory / corpse items per id before any DELETE.\n",
		JoinCsvIds(new_ids), JoinCsvIds(new_ids), JoinCsvIds(new_ids), JoinCsvIds(new_ids));

	result.ok = true;
	return result;
}

// ---------------------------------------------------------------------------
// Phase 6C: pair discovery classification, aggregation, profile/reviewed CSV
// parsing, staged loot export and verification. Pure functions; the CLI
// supplies all data.
// ---------------------------------------------------------------------------

const char* PlannerLootPathStatusName(PlannerLootPathStatus status)
{
	switch (status) {
		case PlannerLootPathStatus::Verified: return "verified";
		case PlannerLootPathStatus::Conditional: return "conditional";
		case PlannerLootPathStatus::ZeroChance: return "zero_chance";
		case PlannerLootPathStatus::ContentRestricted: return "content_restricted";
	}
	return "unknown";
}

PlannerLootPathStatus ClassifyPlannerLootPath(const PlannerLootSourcePath& path)
{
	// A content-filter failure dominates: production never loads the path.
	if (!path.content_ok) {
		return PlannerLootPathStatus::ContentRestricted;
	}
	// chance <= 0 never drops (first pass: Real(0,100) <= 0 is impossible;
	// second pass: roll < 0 is impossible).
	if (path.chance <= 0.0) {
		return PlannerLootPathStatus::ZeroChance;
	}
	// Fractional chances, table probability gates and drop limits are
	// conditional: reported, never asserted as guaranteed.
	if (path.chance < 100.0 || path.probability < 100 || path.droplimit > 0 ||
		path.mindrop > 0 || path.multiplier_min > 0) {
		return PlannerLootPathStatus::Conditional;
	}
	return PlannerLootPathStatus::Verified;
}

PlannerTierRateCounts ComputePlannerTierRates(
	uint32 heroic_bp, uint32 legendary_bp, bool heroic_grant, bool legendary_grant)
{
	// Exhaust all 10,000 draws through the Phase 4 resolver. Normal is the
	// remainder, including suppressed tier intervals.
	PlannerTierRateCounts counts;
	for (uint32 draw = 0; draw < 10000; ++draw) {
		switch (ResolveItemTierLootRoll(draw, heroic_bp, legendary_bp, heroic_grant, legendary_grant)) {
			case ItemTier::Legendary:
				++counts.legendary;
				break;
			case ItemTier::Heroic:
				++counts.heroic;
				break;
			default:
				++counts.normal;
				break;
		}
	}
	return counts;
}

namespace {

// Quote-aware CSV line splitter (reviewed/profile files may quote fields).
std::vector<std::string> SplitPlannerCsvLine(const std::string& line)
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

std::string TrimPlannerField(const std::string& value)
{
	size_t begin = value.find_first_not_of(" \t\r\n");
	if (begin == std::string::npos) {
		return "";
	}
	size_t end = value.find_last_not_of(" \t\r\n");
	return value.substr(begin, end - begin + 1);
}

// Full-token unsigned parse: no signs, no spaces inside, no narrowing.
bool ParseStrictU32(const std::string& text, uint32& out)
{
	const std::string trimmed = TrimPlannerField(text);
	if (trimmed.empty()) {
		return false;
	}
	uint64 value = 0;
	for (char c : trimmed) {
		if (c < '0' || c > '9') {
			return false;
		}
		value = value * 10 + static_cast<uint32>(c - '0');
		if (value > 0xFFFFFFFFull) {
			return false;
		}
	}
	out = static_cast<uint32>(value);
	return true;
}

// Locates required columns in a CSV header row; false when any is missing.
bool LocateCsvColumns(const std::vector<std::string>& header,
	const std::vector<std::string>& required, std::vector<size_t>& indices)
{
	indices.assign(required.size(), static_cast<size_t>(-1));
	for (size_t r = 0; r < required.size(); ++r) {
		for (size_t c = 0; c < header.size(); ++c) {
			if (TrimPlannerField(header[c]) == required[r]) {
				indices[r] = c;
				break;
			}
		}
		if (indices[r] == static_cast<size_t>(-1)) {
			return false;
		}
	}
	return true;
}

} // anonymous namespace

std::vector<PlannerNpcPair> AggregatePlannerLootPairs(
	std::vector<PlannerLootSourcePath> paths, const PlannerPairContext& context)
{
	// Canonical order: input order must not matter.
	std::sort(paths.begin(), paths.end(), [](const PlannerLootSourcePath& a, const PlannerLootSourcePath& b) {
		if (a.npc_type_id != b.npc_type_id) return a.npc_type_id < b.npc_type_id;
		if (a.item_id != b.item_id) return a.item_id < b.item_id;
		if (a.lootdrop_id != b.lootdrop_id) return a.lootdrop_id < b.lootdrop_id;
		return a.loottable_id < b.loottable_id;
	});

	std::vector<PlannerNpcPair> pairs;
	for (size_t i = 0; i < paths.size();) {
		PlannerNpcPair pair;
		pair.npc_type_id = paths[i].npc_type_id;
		pair.item_id = paths[i].item_id;
		// Best status across paths: Verified wins over everything, so a
		// content-restricted or zero-chance path can never hide a valid one.
		PlannerLootPathStatus best = PlannerLootPathStatus::ContentRestricted;
		size_t j = i;
		while (j < paths.size() && paths[j].npc_type_id == pair.npc_type_id && paths[j].item_id == pair.item_id) {
			const auto status = ClassifyPlannerLootPath(paths[j]);
			pair.paths.push_back(paths[j]);
			switch (status) {
				case PlannerLootPathStatus::Verified: ++pair.verified_count; break;
				case PlannerLootPathStatus::Conditional: ++pair.conditional_count; break;
				case PlannerLootPathStatus::ZeroChance: ++pair.zero_chance_count; break;
				case PlannerLootPathStatus::ContentRestricted: ++pair.content_restricted_count; break;
			}
			if (static_cast<uint8>(status) < static_cast<uint8>(best)) {
				best = status;
			}
			++j;
		}
		pair.status = best;
		pair.path_count = static_cast<uint32>(pair.paths.size());
		pair.auto_suggest = pair.verified_count > 0;

		// Context fill (review metadata only; never drives classification).
		auto npc_name = context.npc_names.find(pair.npc_type_id);
		if (npc_name != context.npc_names.end()) pair.npc_name = npc_name->second;
		auto npc_level = context.npc_levels.find(pair.npc_type_id);
		if (npc_level != context.npc_levels.end()) pair.npc_level = npc_level->second;
		auto raid = context.npc_raid_targets.find(pair.npc_type_id);
		if (raid != context.npc_raid_targets.end()) pair.raid_target = raid->second;
		auto rare = context.npc_rare_spawns.find(pair.npc_type_id);
		if (rare != context.npc_rare_spawns.end()) pair.rare_spawn = rare->second;
		auto zones = context.npc_spawn_zones.find(pair.npc_type_id);
		if (zones != context.npc_spawn_zones.end()) {
			pair.spawn_zones = zones->second;
			pair.has_live_spawn = !pair.spawn_zones.empty();
		}

		auto item_name = context.item_names.find(pair.item_id);
		if (item_name != context.item_names.end()) pair.item_name = item_name->second;
		auto group = context.item_groups.find(pair.item_id);
		if (group != context.item_groups.end()) {
			pair.template_group = group->second;
			pair.enrolled = true;
		}
		auto lore = context.item_lore_markers.find(pair.item_id);
		if (lore != context.item_lore_markers.end()) pair.lore_marker = lore->second;
		auto grants = context.item_grants.find(pair.item_id);
		if (grants != context.item_grants.end()) pair.item_grants_enabled = grants->second;
		auto tiers = context.item_tiers.find(pair.item_id);
		if (tiers != context.item_tiers.end()) pair.available_tiers = tiers->second;

		// Current rule state (enabled and disabled alike).
		auto rule = context.rules.find({ pair.npc_type_id, pair.item_id });
		if (rule != context.rules.end()) {
			pair.has_rule = true;
			pair.rule_enabled = rule->second.enabled;
			pair.rule_heroic_bp = rule->second.heroic_bp;
			pair.rule_legendary_bp = rule->second.legendary_bp;
		}

		// Effective rates per 10,000 selected copies under current flags.
		bool heroic_grant = pair.item_grants_enabled &&
			(context.tier_grants.count(1) != 0 && context.tier_grants.at(1));
		bool legendary_grant = pair.item_grants_enabled &&
			(context.tier_grants.count(2) != 0 && context.tier_grants.at(2));
		if (pair.has_rule) {
			pair.effective = ComputePlannerTierRates(pair.rule_heroic_bp, pair.rule_legendary_bp, heroic_grant, legendary_grant);
		} else {
			pair.effective.normal = 10000;
		}

		// Profile expansion: resolved rates for review only, never approved.
		// Suggestions require a verified ordinary local path.
		auto profile = context.npc_profiles.find(pair.npc_type_id);
		if (profile != context.npc_profiles.end()) {
			pair.profile = profile->second;
			auto rates = context.profile_rates.find(profile->second);
			if (rates != context.profile_rates.end() && pair.auto_suggest) {
				pair.proposed_heroic_bp = rates->second.first;
				pair.proposed_legendary_bp = rates->second.second;
			}
		}

		pairs.push_back(std::move(pair));
		i = j;
	}
	return pairs;
}

bool ParsePlannerNpcProfilesCsv(
	const std::string& text, std::vector<PlannerNpcProfileRow>& out, std::vector<std::string>& errors)
{
	std::vector<std::string> lines;
	{
		std::istringstream stream(text);
		std::string line;
		while (std::getline(stream, line)) {
			const std::string trimmed = TrimPlannerField(line);
			if (trimmed.empty() || trimmed[0] == '#') {
				continue;
			}
			lines.push_back(line);
		}
	}
	if (lines.empty()) {
		errors.push_back("profile file is empty");
		return false;
	}
	auto header = SplitPlannerCsvLine(lines[0]);
	std::vector<size_t> indices;
	if (!LocateCsvColumns(header, { "npc_type_id", "profile" }, indices)) {
		errors.push_back("profile file header must contain npc_type_id,profile");
		return false;
	}
	std::map<uint32, size_t> seen;
	bool ok = true;
	for (size_t i = 1; i < lines.size(); ++i) {
		auto fields = SplitPlannerCsvLine(lines[i]);
		const size_t line_number = static_cast<int>(i) + 1;
		if (fields.size() <= std::max(indices[0], indices[1])) {
			errors.push_back(fmt::format("line {}: expected npc_type_id,profile columns", line_number));
			ok = false;
			continue;
		}
		uint32 npc_type_id = 0;
		if (!ParseStrictU32(fields[indices[0]], npc_type_id) || npc_type_id == 0) {
			errors.push_back(fmt::format("line {}: npc_type_id '{}' is not an exact positive integer (no wildcards or ranges)",
				line_number, TrimPlannerField(fields[indices[0]])));
			ok = false;
			continue;
		}
		const std::string profile = TrimPlannerField(fields[indices[1]]);
		if (profile.empty()) {
			errors.push_back(fmt::format("line {}: empty profile name", line_number));
			ok = false;
			continue;
		}
		auto duplicate = seen.find(npc_type_id);
		if (duplicate != seen.end()) {
			errors.push_back(fmt::format("line {}: duplicate npc_type_id {} (first at line {})",
				line_number, npc_type_id, duplicate->second));
			ok = false;
			continue;
		}
		seen[npc_type_id] = line_number;
		out.push_back(PlannerNpcProfileRow{ npc_type_id, profile });
	}
	return ok;
}

bool ParsePlannerNpcProfileRatesCsv(
	const std::string& text, std::vector<PlannerNpcProfileRateRow>& out, std::vector<std::string>& errors)
{
	std::vector<std::string> lines;
	{
		std::istringstream stream(text);
		std::string line;
		while (std::getline(stream, line)) {
			const std::string trimmed = TrimPlannerField(line);
			if (trimmed.empty() || trimmed[0] == '#') {
				continue;
			}
			lines.push_back(line);
		}
	}
	if (lines.empty()) {
		errors.push_back("profile rates file is empty");
		return false;
	}
	auto header = SplitPlannerCsvLine(lines[0]);
	std::vector<size_t> indices;
	if (!LocateCsvColumns(header, { "profile", "heroic_bp", "legendary_bp" }, indices)) {
		errors.push_back("profile rates file header must contain profile,heroic_bp,legendary_bp");
		return false;
	}
	std::map<std::string, size_t> seen;
	bool ok = true;
	for (size_t i = 1; i < lines.size(); ++i) {
		auto fields = SplitPlannerCsvLine(lines[i]);
		const size_t line_number = static_cast<int>(i) + 1;
		if (fields.size() <= std::max(std::max(indices[0], indices[1]), indices[2])) {
			errors.push_back(fmt::format("line {}: expected profile,heroic_bp,legendary_bp columns", line_number));
			ok = false;
			continue;
		}
		const std::string profile = TrimPlannerField(fields[indices[0]]);
		if (profile.empty()) {
			errors.push_back(fmt::format("line {}: empty profile name", line_number));
			ok = false;
			continue;
		}
		uint32 heroic_bp = 0, legendary_bp = 0;
		if (!ParseStrictU32(fields[indices[1]], heroic_bp) || !ParseStrictU32(fields[indices[2]], legendary_bp)) {
			errors.push_back(fmt::format("line {}: rates must be plain integers", line_number));
			ok = false;
			continue;
		}
		// Phase 4 bounds, same reasons as ValidateItemTierLootRule.
		if (heroic_bp > 10000) {
			errors.push_back(fmt::format("profile '{}': heroic_bp [{}] must be in [0, 10000]", profile, heroic_bp));
			ok = false;
			continue;
		}
		if (legendary_bp > 10000) {
			errors.push_back(fmt::format("profile '{}': legendary_bp [{}] must be in [0, 10000]", profile, legendary_bp));
			ok = false;
			continue;
		}
		if (heroic_bp + legendary_bp > 10000) {
			errors.push_back(fmt::format("profile '{}': heroic_bp + legendary_bp [{}] exceeds 10000", profile, heroic_bp + legendary_bp));
			ok = false;
			continue;
		}
		auto duplicate = seen.find(profile);
		if (duplicate != seen.end()) {
			errors.push_back(fmt::format("line {}: duplicate profile '{}' (first at line {})", line_number, profile, duplicate->second));
			ok = false;
			continue;
		}
		seen[profile] = line_number;
		out.push_back(PlannerNpcProfileRateRow{ profile, heroic_bp, legendary_bp });
	}
	return ok;
}

bool ParsePlannerReviewedPairsCsv(
	const std::string& text, std::vector<PlannerReviewedPairRow>& out, std::vector<std::string>& errors)
{
	std::vector<std::string> lines;
	{
		std::istringstream stream(text);
		std::string line;
		while (std::getline(stream, line)) {
			const std::string trimmed = TrimPlannerField(line);
			if (trimmed.empty() || trimmed[0] == '#') {
				continue;
			}
			lines.push_back(line);
		}
	}
	if (lines.empty()) {
		errors.push_back("reviewed file is empty");
		return false;
	}
	auto header = SplitPlannerCsvLine(lines[0]);
	std::vector<size_t> indices;
	if (!LocateCsvColumns(header,
			{ "npc_type_id", "item_id", "heroic_bp", "legendary_bp", "approved", "enable_item_grants" },
			indices)) {
		errors.push_back("reviewed file header must contain npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants");
		return false;
	}
	std::map<std::pair<uint32, uint32>, size_t> seen;
	bool ok = true;
	for (size_t i = 1; i < lines.size(); ++i) {
		auto fields = SplitPlannerCsvLine(lines[i]);
		const size_t line_number = static_cast<int>(i) + 1;
		const size_t needed = *std::max_element(indices.begin(), indices.end());
		if (fields.size() <= needed) {
			errors.push_back(fmt::format("line {}: missing decision columns", line_number));
			ok = false;
			continue;
		}
		uint32 npc_type_id = 0, item_id = 0, heroic_bp = 0, legendary_bp = 0;
		std::string item_error;
		if (!ParseStrictU32(fields[indices[0]], npc_type_id) || npc_type_id == 0) {
			errors.push_back(fmt::format("line {}: npc_type_id '{}' is not a positive integer", line_number, TrimPlannerField(fields[indices[0]])));
			ok = false;
			continue;
		}
		if (!ParseEnrollableItemId(TrimPlannerField(fields[indices[1]]), item_id, item_error)) {
			errors.push_back(fmt::format("line {}: item_id '{}': {}", line_number, TrimPlannerField(fields[indices[1]]), item_error));
			ok = false;
			continue;
		}
		if (!ParseStrictU32(fields[indices[2]], heroic_bp) || !ParseStrictU32(fields[indices[3]], legendary_bp)) {
			errors.push_back(fmt::format("line {}: rates must be plain integers", line_number));
			ok = false;
			continue;
		}
		if (heroic_bp > 10000 || legendary_bp > 10000 || heroic_bp + legendary_bp > 10000) {
			errors.push_back(fmt::format("line {}: rates must satisfy heroic_bp,legendary_bp in [0,10000] with sum <= 10000 (got {}/{} )",
				line_number, heroic_bp, legendary_bp));
			ok = false;
			continue;
		}
		const std::string approved = TrimPlannerField(fields[indices[4]]);
		const std::string enable = TrimPlannerField(fields[indices[5]]);
		if ((approved != "0" && approved != "1") || (enable != "0" && enable != "1")) {
			errors.push_back(fmt::format("line {}: approved and enable_item_grants must be exactly 0 or 1 (got '{}','{}')",
				line_number, approved, enable));
			ok = false;
			continue;
		}
		const auto key = std::make_pair(npc_type_id, item_id);
		auto duplicate = seen.find(key);
		if (duplicate != seen.end()) {
			errors.push_back(fmt::format("line {}: duplicate reviewed pair ({}, {}) (first at line {})",
				line_number, npc_type_id, item_id, duplicate->second));
			ok = false;
			continue;
		}
		seen[key] = line_number;
		out.push_back(PlannerReviewedPairRow{ npc_type_id, item_id, heroic_bp, legendary_bp, approved == "1", enable == "1", static_cast<int>(line_number) });
	}
	return ok;
}

namespace {

// Bounded chunking for VALUES rows and IN lists.
constexpr size_t PlannerSqlChunkSize = 200;

std::string PlannerExpectedTableRows(
	const std::vector<std::array<uint32, 4>>& rows)
{
	// One complete INSERT statement per chunk, so batches above the chunk
	// size produce several valid statements instead of bare tuples after
	// the first INSERT ends.
	std::string out;
	for (size_t i = 0; i < rows.size(); i += PlannerSqlChunkSize) {
		const size_t end = std::min(rows.size(), i + PlannerSqlChunkSize);
		std::string chunk =
			"INSERT INTO `ph6c_expected` (`npc_type_id`, `item_id`, `heroic_bp`, `legendary_bp`) VALUES";
		for (size_t j = i; j < end; ++j) {
			chunk += fmt::format("\n  ({}, {}, {}, {}){}", rows[j][0], rows[j][1], rows[j][2],
			                     rows[j][3], j + 1 < end ? "," : "");
		}
		out += chunk + ";\n";
	}
	return out;
}

// Two-column (npc_type_id, item_id) rows for the ph6c_reviewed tables.
std::string PlannerReviewedTableRows(const std::vector<std::array<uint32, 2>>& rows)
{
	std::string out;
	for (size_t i = 0; i < rows.size(); i += PlannerSqlChunkSize) {
		const size_t end = std::min(rows.size(), i + PlannerSqlChunkSize);
		std::string chunk = "INSERT INTO `ph6c_reviewed` (`npc_type_id`, `item_id`) VALUES";
		for (size_t j = i; j < end; ++j) {
			chunk += fmt::format("\n  ({}, {}){}", rows[j][0], rows[j][1], j + 1 < end ? "," : "");
		}
		out += chunk + ";\n";
	}
	return out;
}

std::string PlannerChunkedPairList(const std::vector<std::array<uint32, 4>>& rows)
{
	// Complete row-tuple condition: (npc_type_id, item_id) IN ((..),(..)) [OR ...]
	std::string out;
	for (size_t i = 0; i < rows.size(); i += PlannerSqlChunkSize) {
		const size_t end = std::min(rows.size(), i + PlannerSqlChunkSize);
		if (!out.empty()) {
			out += " OR ";
		}
		std::string chunk;
		for (size_t j = i; j < end; ++j) {
			if (!chunk.empty()) {
				chunk += ",";
			}
			chunk += fmt::format("({}, {})", rows[j][0], rows[j][1]);
		}
		out += fmt::format("(`npc_type_id`, `item_id`) IN ({})", chunk);
	}
	return out.empty() ? "0" : out;
}

std::string PlannerTierFlagDriftChecks(const std::vector<ItemTierRow>& tiers)
{
	std::string out;
	for (const auto& tier : tiers) {
		out += fmt::format("    SET tier_drift = tier_drift + (SELECT COUNT(*) FROM `item_tiers` WHERE `tier_id` = {} AND `allow_new_grants` <> {});\n",
			static_cast<unsigned>(tier.tier_id), tier.allow_new_grants ? 1 : 0);
	}
	if (out.empty()) {
		out = "    SET tier_drift = 0;\n";
	}
	return out;
}

} // anonymous namespace

PlannerLootExportResult GeneratePlannerLootExportSql(const PlannerLootExportRequest& request)
{
	PlannerLootExportResult result;

	if (request.plan_schema != "heroic_phase6c/1") {
		result.error = fmt::format("unsupported plan schema '{}' (expected heroic_phase6c/1)", request.plan_schema);
		return result;
	}
	if (request.plan_fingerprint != request.live_fingerprint) {
		result.error = fmt::format("stale plan: fingerprint {} does not match live {} (re-run loot-scan)",
			request.plan_fingerprint, request.live_fingerprint);
		return result;
	}
	if (request.reviewed.empty()) {
		result.error = "reviewed list is empty";
		return result;
	}
	if (!request.lookup) {
		result.error = "export requires a base item lookup";
		return result;
	}

	// Index plan pairs, live pairs and live rules for exact lookups.
	std::map<std::pair<uint32, uint32>, const PlannerNpcPair*> plan_pairs;
	for (const auto& pair : request.plan_pairs) {
		plan_pairs[{ pair.npc_type_id, pair.item_id }] = &pair;
	}
	std::map<std::pair<uint32, uint32>, const PlannerNpcPair*> live_pairs;
	for (const auto& pair : request.live_pairs) {
		live_pairs[{ pair.npc_type_id, pair.item_id }] = &pair;
	}
	std::map<std::pair<uint32, uint32>, const ItemTierLootRule*> live_rules;
	for (const auto& rule : request.live_rules) {
		live_rules[{ rule.npc_type_id, rule.item_id }] = &rule;
	}

	// Per-row revalidation against authoritative live data.
	struct BatchPair {
		uint32 npc_type_id, item_id, heroic_bp, legendary_bp;
		std::array<uint32, 4> key;
	};
	std::vector<BatchPair> batch;
	std::map<uint32, std::set<bool>> item_approvals; // item -> enable_item_grants values seen
	std::map<uint32, size_t> batch_item_count;
	for (const auto& row : request.reviewed) {
		const auto key = std::make_pair(row.npc_type_id, row.item_id);
		const std::string where = fmt::format("reviewed pair ({}, {})", row.npc_type_id, row.item_id);
		if (!plan_pairs.count(key)) {
			result.failures.push_back(fmt::format("{}: not present in the scan plan (stale or unreviewed)", where));
			continue;
		}
		if (!live_pairs.count(key)) {
			result.failures.push_back(fmt::format("{}: not present in the current scan (sources changed; re-run loot-scan)", where));
			continue;
		}
		if (!request.live_item_grants.count(row.item_id)) {
			result.failures.push_back(fmt::format("{}: item {} is not enrolled (ineligible)", where, row.item_id));
			continue;
		}
		if (!row.approved) {
			result.not_approved.push_back(fmt::format("{}: not approved (approved = 0), no SQL generated", where));
			continue;
		}
		// Only approved rows decide the item's flip; an unapproved row's
		// enable_item_grants value is inert.
		item_approvals[row.item_id].insert(row.enable_item_grants);
		auto rule = live_rules.find(key);
		if (rule != live_rules.end()) {
			// Existing Phase 4 rules take precedence, even disabled/custom.
			if (rule->second->heroic_bp == row.heroic_bp && rule->second->legendary_bp == row.legendary_bp) {
				result.unchanged.push_back(fmt::format("{}: rule already present with identical rates ({}/{})",
					where, row.heroic_bp, row.legendary_bp));
			} else {
				result.skipped.push_back(fmt::format("{}: existing rule differs (live {}/{}, reviewed {}/{}); flagged and skipped, never overwritten",
					where, rule->second->heroic_bp, rule->second->legendary_bp, row.heroic_bp, row.legendary_bp));
			}
			continue;
		}
		batch.push_back(BatchPair{ row.npc_type_id, row.item_id, row.heroic_bp, row.legendary_bp,
			{ row.npc_type_id, row.item_id, row.heroic_bp, row.legendary_bp } });
		batch_item_count[row.item_id]++;
	}

	if (!result.failures.empty()) {
		result.error = fmt::format("{} reviewed pair(s) failed revalidation; first: {}",
			result.failures.size(), result.failures.front());
		return result;
	}

	// Consistent enable_item_grants approval per item; disabled items require
	// an explicit, consistent approval before anything activates.
	std::map<uint32, bool> item_flips; // item -> approved 0 -> 1 flip
	for (const auto& [item_id, values] : item_approvals) {
		if (values.size() > 1) {
			result.failures.push_back(fmt::format("item {}: conflicting enable_item_grants approvals across reviewed rows (must be consistent)", item_id));
			continue;
		}
		const bool wants_flip = values.count(true) != 0;
		const bool starts_disabled = !request.live_item_grants.at(item_id);
		if (starts_disabled && !wants_flip) {
			result.failures.push_back(fmt::format("item {}: starts with grants disabled; activation requires explicit enable_item_grants = 1 consistently across its reviewed rows", item_id));
			continue;
		}
		if (starts_disabled && wants_flip) {
			item_flips[item_id] = true;
		}
	}
	if (!result.failures.empty()) {
		result.error = fmt::format("{} item(s) failed approval consistency checks; first: {}",
			result.failures.size(), result.failures.front());
		return result;
	}

	// Cross-NPC analysis: before flipping any item flag, enumerate every
	// enabled rule for that item (including pairs outside this report). A
	// reviewed, approved pair counts as reviewed even when it stays unchanged
	// (an existing identical rule); an enabled rule that was never approved in
	// this batch would gain effective grants -> block activation.
	std::set<std::pair<uint32, uint32>> batch_keys;
	for (const auto& pair : batch) {
		batch_keys.insert({ pair.npc_type_id, pair.item_id });
	}
	std::set<std::pair<uint32, uint32>> reviewed_approved_keys;
	for (const auto& row : request.reviewed) {
		if (row.approved) {
			reviewed_approved_keys.insert({ row.npc_type_id, row.item_id });
		}
	}
	std::map<uint32, std::vector<std::string>> unreviewed_enabled;
	for (const auto& [item_id, flip] : item_flips) {
		for (const auto& rule : request.live_rules) {
			if (rule.item_id != item_id || !rule.enabled) {
				continue;
			}
			if (rule.heroic_bp == 0 && rule.legendary_bp == 0) {
				continue; // zero-rate rules gain nothing effective
			}
			if (reviewed_approved_keys.count({ rule.npc_type_id, rule.item_id })) {
				continue; // reviewed and approved in this batch
			}
			unreviewed_enabled[item_id].push_back(
				fmt::format("({}, {}) at {}/{} bp", rule.npc_type_id, rule.item_id, rule.heroic_bp, rule.legendary_bp));
		}
	}
	for (const auto& [item_id, pairs] : unreviewed_enabled) {
		result.blocked_items.push_back(fmt::format("item {}: activation blocked; unreviewed enabled rule(s) would gain effective grants: {}",
			item_id, fmt::join(pairs, ", ")));
	}
	if (!result.blocked_items.empty()) {
		result.error = "activation blocked by unreviewed enabled rules for shared items; revise the plan to review every enabled rule for affected items";
		return result;
	}

	if (batch.empty()) {
		result.error = "no new pairs in the reviewed list (all rows unchanged, skipped or not approved)";
		return result;
	}

	// Whole-ruleset validation: the current ruleset and the complete proposed
	// ruleset (staged and activated) must both build through production code.
	std::unique_ptr<ItemTierCatalog> catalog;
	std::string build_error;
	if (!ItemTierCatalog::Build(request.tiers, request.live_eligibility, request.live_modifiers,
			request.live_overrides, request.lookup, catalog, build_error)) {
		result.error = fmt::format("live tier configuration failed validation: {}", build_error);
		return result;
	}
	{
		std::unique_ptr<ItemTierLootRules> live_built;
		if (!ItemTierLootRules::Build(request.live_rules, *catalog, live_built, build_error)) {
			result.error = fmt::format("current item_tier_loot_rules is invalid (automatic rolls would be disabled zone-wide): {}", build_error);
			return result;
		}
	}
	{
		std::vector<ItemTierLootRule> staged = request.live_rules;
		for (const auto& pair : batch) {
			staged.push_back(ItemTierLootRule{ pair.npc_type_id, pair.item_id, pair.heroic_bp, pair.legendary_bp, false });
		}
		std::unique_ptr<ItemTierLootRules> staged_built;
		if (!ItemTierLootRules::Build(staged, *catalog, staged_built, build_error)) {
			result.error = fmt::format("proposed staged ruleset is invalid: {}", build_error);
			return result;
		}
		std::vector<ItemTierLootRule> activated = staged;
		for (auto& rule : activated) {
			if (batch_keys.count({ rule.npc_type_id, rule.item_id })) {
				rule.enabled = true;
			}
		}
		std::unique_ptr<ItemTierLootRules> activated_built;
		if (!ItemTierLootRules::Build(activated, *catalog, activated_built, build_error)) {
			result.error = fmt::format("proposed activated ruleset is invalid: {}", build_error);
			return result;
		}
	}

	// --- diff (human-readable) ---------------------------------------------
	std::vector<std::array<uint32, 4>> expected_rows;
	for (const auto& pair : batch) {
		expected_rows.push_back(pair.key);
	}
	std::vector<uint32> flip_items;
	for (const auto& [item_id, flip] : item_flips) {
		flip_items.push_back(item_id);
	}
	std::sort(flip_items.begin(), flip_items.end());

	result.diff_text += fmt::format("HEROIC_PHASE6C loot export diff\n");
	result.diff_text += fmt::format("new staged pairs: {}\n", batch.size());
	for (const auto& pair : batch) {
		const auto live_it = live_pairs.find({ pair.npc_type_id, pair.item_id });
		const auto* live_pair = live_it != live_pairs.end() ? live_it->second : nullptr;
		bool heroic_grant = live_pair && live_pair->item_grants_enabled;
		bool tier1 = request.tier_grants.count(1) != 0 && request.tier_grants.at(1);
		bool tier2 = request.tier_grants.count(2) != 0 && request.tier_grants.at(2);
		auto rates = ComputePlannerTierRates(pair.heroic_bp, pair.legendary_bp,
			(live_pair ? live_pair->item_grants_enabled : false) && tier1,
			(live_pair ? live_pair->item_grants_enabled : false) && tier2);
		result.diff_text += fmt::format("  + ({}, {}) {} {} {}:{} bp -> effective per 10k selected copies: N={} H={} L={}\n",
			pair.npc_type_id, pair.item_id,
			live_pair ? live_pair->npc_name.c_str() : "?",
			live_pair ? live_pair->item_name.c_str() : "?",
			pair.heroic_bp, pair.legendary_bp,
			rates.normal, rates.heroic, rates.legendary);
		if (live_pair && live_pair->status != PlannerLootPathStatus::Verified) {
			result.diff_text += fmt::format("      note: path status {} ({} path(s)); conditional, not guaranteed\n",
				PlannerLootPathStatusName(live_pair->status), live_pair->path_count);
		}
		if (!tier1 || !tier2) {
			result.diff_text += fmt::format("      note: suppressed tiers (tier grants off) fall to Normal and are never redistributed\n");
		}
	}
	for (const auto& line : result.unchanged) {
		result.diff_text += fmt::format("  = {}\n", line);
	}
	for (const auto& line : result.skipped) {
		result.diff_text += fmt::format("  ! {}\n", line);
	}
	for (const auto& line : result.not_approved) {
		result.diff_text += fmt::format("  . {}\n", line);
	}
	for (const auto& item_id : flip_items) {
		result.diff_text += fmt::format("  flag item {}: allow_new_grants 0 -> 1 (explicitly approved)\n", item_id);
		result.diff_text += fmt::format("      note: enabling an item also permits other existing grant paths (e.g. GM creation); rules alone are not the only source\n");
	}
	for (const auto& line : result.blocked_items) {
		result.diff_text += fmt::format("  blocked: {}\n", line);
	}

	// --- preflight (SELECT only) --------------------------------------------
	result.preflight_sql = fmt::format(
		"-- HEROIC_PHASE6C preflight (read-only). Run before stage.sql.\n"
		"-- Existing batch pairs (must be 0):\n"
		"SELECT COUNT(*) AS existing_batch_pairs FROM `item_tier_loot_rules`\n"
		" WHERE ({});\n"
		"-- Enrollment of batch items (must equal {}):\n"
		"SELECT COUNT(DISTINCT `item_id`) AS enrolled_batch_items FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({});\n"
		"-- Current grant flags for batch items:\n"
		"SELECT `item_id`, `allow_new_grants` FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({}) ORDER BY `item_id`;\n"
		"-- Tier grant flags (must match the plan):\n"
		"SELECT `tier_id`, `allow_new_grants` FROM `item_tiers` ORDER BY `tier_id`;\n"
		"-- Enabled rules for items whose flag this batch flips (cross-NPC check;\n"
		"-- every enabled rule must be reviewed in this batch):\n"
		"SELECT `npc_type_id`, `item_id`, `heroic_bp`, `legendary_bp`, `enabled`\n"
		" FROM `item_tier_loot_rules` WHERE `enabled` = 1 AND `item_id` IN ({}) ORDER BY `item_id`, `npc_type_id`;\n",
		PlannerChunkedPairList(expected_rows),
		batch_item_count.size(),
		[&] {
			std::string ids;
			for (const auto& pair : batch) {
				if (!ids.empty()) ids += ",";
				ids += std::to_string(pair.item_id);
			}
			std::sort(ids.begin(), ids.end());
			return ids;
		}(),
		[&] {
			std::string ids;
			for (const auto& [item_id, count] : batch_item_count) {
				if (!ids.empty()) ids += ",";
				ids += std::to_string(item_id);
			}
			return ids;
		}(),
		flip_items.empty() ? std::string("0") : fmt::format("{}", fmt::join(flip_items, ",")));

	// --- stage (guarded INSERT, staged disabled) ------------------------------
	result.stage_sql = fmt::format(
		"-- HEROIC_PHASE6C stage batch ({} new rule pairs, staged with enabled = 0).\n"
		"-- Generated by item_tier_planner loot-export; never applied by the tool.\n"
		"-- Apply with the mysql client (DELIMITER is handled client-side).\n"
		"-- The guard SIGNALs on any prior-state mismatch; the client stops before\n"
		"-- any write, so a mismatch never produces partial rows.\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n"
		"CREATE TEMPORARY TABLE `ph6c_expected` (\n"
		"  `npc_type_id` INT UNSIGNED NOT NULL,\n"
		"  `item_id` INT UNSIGNED NOT NULL,\n"
		"  `heroic_bp` INT UNSIGNED NOT NULL,\n"
		"  `legendary_bp` INT UNSIGNED NOT NULL,\n"
		"  PRIMARY KEY (`npc_type_id`, `item_id`)\n"
		") ENGINE=InnoDB;\n"
		"{}"
		"DROP PROCEDURE IF EXISTS `ph6c_stage_guard`;\n"
		"DELIMITER //\n"
		"CREATE PROCEDURE `ph6c_stage_guard`()\n"
		"BEGIN\n"
		"    DECLARE existing INT DEFAULT 0;\n"
		"    DECLARE enrolled INT DEFAULT 0;\n"
		"    DECLARE tier_drift INT DEFAULT 0;\n"
		"    SET existing = (SELECT COUNT(*) FROM `item_tier_loot_rules` r\n"
		"                     JOIN `ph6c_expected` e ON e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`);\n"
		"    IF existing > 0 THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C stage guard: batch pair already exists';\n"
		"    END IF;\n"
		"    SET enrolled = (SELECT COUNT(DISTINCT `item_id`) FROM `item_tier_eligibility`\n"
		"                     WHERE `item_id` IN (SELECT `item_id` FROM `ph6c_expected`));\n"
		"    IF enrolled <> (SELECT COUNT(DISTINCT `item_id`) FROM `ph6c_expected`) THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C stage guard: batch items not enrolled';\n"
		"    END IF;\n"
		"{}\n"
		"    IF tier_drift > 0 THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C stage guard: tier grant flags drifted';\n"
		"    END IF;\n"
		"END //\n"
		"DELIMITER ;\n"
		"CALL `ph6c_stage_guard`();\n"
		"DROP PROCEDURE `ph6c_stage_guard`;\n"
		"START TRANSACTION;\n"
		"INSERT INTO `item_tier_loot_rules` (`npc_type_id`, `item_id`, `heroic_bp`, `legendary_bp`, `enabled`)\n"
		"SELECT `npc_type_id`, `item_id`, `heroic_bp`, `legendary_bp`, 0 FROM `ph6c_expected`;\n"
		"COMMIT;\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n",
		batch.size(),
		PlannerExpectedTableRows(expected_rows),
		PlannerTierFlagDriftChecks(request.tiers));

	// --- activate (guarded enable + approved flag flips) -----------------------
	// ph6c_reviewed lists every approved reviewed pair: an unchanged existing
	// rule reviewed in this batch counts as reviewed for the cross-NPC check.
	std::string activate_reviewed_rows;
	{
		std::vector<std::array<uint32, 2>> reviewed_rows;
		for (const auto& row : request.reviewed) {
			if (row.approved) {
				reviewed_rows.push_back({ row.npc_type_id, row.item_id });
			}
		}
		std::sort(reviewed_rows.begin(), reviewed_rows.end());
		reviewed_rows.erase(std::unique(reviewed_rows.begin(), reviewed_rows.end()), reviewed_rows.end());
		activate_reviewed_rows = PlannerReviewedTableRows(reviewed_rows);
	}
	std::string activate_flip_updates;
	for (const auto& item_id : flip_items) {
		activate_flip_updates += fmt::format(
			"UPDATE `item_tier_eligibility` SET `allow_new_grants` = 1\n"
			" WHERE `item_id` = {} AND `allow_new_grants` = 0;\n", item_id);
	}
	std::string activate_cross_npc_checks;
	for (const auto& item_id : flip_items) {
		activate_cross_npc_checks += fmt::format(
			"    SET cross_npc = cross_npc + (SELECT COUNT(*) FROM `item_tier_loot_rules` r\n"
			"      WHERE r.`item_id` = {} AND r.`enabled` = 1\n"
			"        AND NOT EXISTS (SELECT 1 FROM `ph6c_reviewed` e\n"
			"          WHERE e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`));\n", item_id);
	}
	result.activate_sql = fmt::format(
		"-- HEROIC_PHASE6C activate batch (flip staged rules to enabled = 1).\n"
		"-- Re-checks prior state at apply time: staged rows intact, item flags at\n"
		"-- recorded originals, tier flags unchanged, and no enabled rule for a\n"
		"-- flipped item outside the approved reviewed set (unexpected rules ->\n"
		"-- loud failure, no partial writes).\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n"
		"CREATE TEMPORARY TABLE `ph6c_expected` (\n"
		"  `npc_type_id` INT UNSIGNED NOT NULL,\n"
		"  `item_id` INT UNSIGNED NOT NULL,\n"
		"  `heroic_bp` INT UNSIGNED NOT NULL,\n"
		"  `legendary_bp` INT UNSIGNED NOT NULL,\n"
		"  PRIMARY KEY (`npc_type_id`, `item_id`)\n"
		") ENGINE=InnoDB;\n"
		"{}"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_reviewed`;\n"
		"CREATE TEMPORARY TABLE `ph6c_reviewed` (\n"
		"  `npc_type_id` INT UNSIGNED NOT NULL,\n"
		"  `item_id` INT UNSIGNED NOT NULL,\n"
		"  PRIMARY KEY (`npc_type_id`, `item_id`)\n"
		") ENGINE=InnoDB;\n"
		"{}"
		"DROP PROCEDURE IF EXISTS `ph6c_activate_guard`;\n"
		"DELIMITER //\n"
		"CREATE PROCEDURE `ph6c_activate_guard`()\n"
		"BEGIN\n"
		"    DECLARE staged INT DEFAULT 0;\n"
		"    DECLARE flags_ok INT DEFAULT 0;\n"
		"    DECLARE tier_drift INT DEFAULT 0;\n"
		"    DECLARE cross_npc INT DEFAULT 0;\n"
		"    SET staged = (SELECT COUNT(*) FROM `item_tier_loot_rules` r\n"
		"                   JOIN `ph6c_expected` e ON e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`\n"
		"                   WHERE r.`enabled` = 0 AND r.`heroic_bp` = e.`heroic_bp` AND r.`legendary_bp` = e.`legendary_bp`);\n"
		"    IF staged <> (SELECT COUNT(*) FROM `ph6c_expected`) THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C activate guard: staged rows missing or drifted';\n"
		"    END IF;\n"
		"{}\n"
		"    IF flags_ok <> {} THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C activate guard: item grant flags drifted';\n"
		"    END IF;\n"
		"{}\n"
		"    IF cross_npc > 0 THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C activate guard: unreviewed enabled rule for flipped item';\n"
		"    END IF;\n"
		"END //\n"
		"DELIMITER ;\n"
		"CALL `ph6c_activate_guard`();\n"
		"DROP PROCEDURE `ph6c_activate_guard`;\n"
		"START TRANSACTION;\n"
		"UPDATE `item_tier_loot_rules` r JOIN `ph6c_expected` e\n"
		"  ON e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`\n"
		" SET r.`enabled` = 1;\n"
		"{}\n"
		"COMMIT;\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_reviewed`;\n",
		PlannerExpectedTableRows(expected_rows),
		activate_reviewed_rows,
		flip_items.empty() ? std::string("    SET flags_ok = 0;\n") : [&] {
			std::string checks;
			for (const auto& item_id : flip_items) {
				checks += fmt::format("    SET flags_ok = flags_ok + (SELECT COUNT(*) FROM `item_tier_eligibility` WHERE `item_id` = {} AND `allow_new_grants` = 0);\n", item_id);
			}
			return checks;
		}(),
		flip_items.size(),
		activate_cross_npc_checks.empty() ? std::string("    SET cross_npc = 0;\n") : activate_cross_npc_checks,
		activate_flip_updates);

	// --- postflight (SELECT only) ----------------------------------------------
	result.postflight_sql = fmt::format(
		"-- HEROIC_PHASE6C postflight counts (run after activate.sql).\n"
		"SELECT COUNT(*) AS total_rules FROM `item_tier_loot_rules`;\n"
		"SELECT COUNT(*) AS batch_rules_enabled FROM `item_tier_loot_rules`\n"
		" WHERE ({}) AND `enabled` = 1;\n"
		"SELECT COUNT(*) AS batch_rules_disabled FROM `item_tier_loot_rules`\n"
		" WHERE ({}) AND `enabled` = 0;\n"
		"SELECT `item_id`, `allow_new_grants` FROM `item_tier_eligibility`\n"
		" WHERE `item_id` IN ({}) ORDER BY `item_id`;\n",
		PlannerChunkedPairList(expected_rows),
		PlannerChunkedPairList(expected_rows),
		flip_items.empty() ? std::string("0") : fmt::format("{}", fmt::join(flip_items, ",")));

	// --- rollback ----------------------------------------------------------------
	// Disables only batch-created rules that still match recorded state; a
	// previously flipped item flag is restored only when no enabled rule
	// remains for the item (safe for unrelated grants and later rules).
	// Disabled batch rows remain (no DELETE): issued tiers and corpses keep
	// their recorded provenance.
	std::string rollback_flag_restores;
	std::string rollback_reviewed_rows;
	{
		std::vector<std::array<uint32, 2>> reviewed_rows;
		for (const auto& row : request.reviewed) {
			if (row.approved) {
				reviewed_rows.push_back({ row.npc_type_id, row.item_id });
			}
		}
		std::sort(reviewed_rows.begin(), reviewed_rows.end());
		reviewed_rows.erase(std::unique(reviewed_rows.begin(), reviewed_rows.end()), reviewed_rows.end());
		rollback_reviewed_rows = PlannerReviewedTableRows(reviewed_rows);
		for (const auto& item_id : flip_items) {
			rollback_flag_restores += fmt::format(
				"UPDATE `item_tier_eligibility` SET `allow_new_grants` = 0\n"
				" WHERE `item_id` = {} AND `allow_new_grants` = 1\n"
				"   AND NOT EXISTS (SELECT 1 FROM `item_tier_loot_rules` r\n"
				"     WHERE r.`item_id` = item_tier_eligibility.`item_id` AND r.`enabled` = 1\n"
				"       AND NOT EXISTS (SELECT 1 FROM `ph6c_reviewed` e\n"
				"         WHERE e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`));\n", item_id);
		}
	}
	result.rollback_sql = fmt::format(
		"-- HEROIC_PHASE6C rollback for this batch only.\n"
		"-- Guard: every batch row must still exist with recorded rates; any drift\n"
		"-- stops the script for review (no partial writes).\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n"
		"CREATE TEMPORARY TABLE `ph6c_expected` (\n"
		"  `npc_type_id` INT UNSIGNED NOT NULL,\n"
		"  `item_id` INT UNSIGNED NOT NULL,\n"
		"  `heroic_bp` INT UNSIGNED NOT NULL,\n"
		"  `legendary_bp` INT UNSIGNED NOT NULL,\n"
		"  PRIMARY KEY (`npc_type_id`, `item_id`)\n"
		") ENGINE=InnoDB;\n"
		"{}"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_reviewed`;\n"
		"CREATE TEMPORARY TABLE `ph6c_reviewed` (\n"
		"  `npc_type_id` INT UNSIGNED NOT NULL,\n"
		"  `item_id` INT UNSIGNED NOT NULL,\n"
		"  PRIMARY KEY (`npc_type_id`, `item_id`)\n"
		") ENGINE=InnoDB;\n"
		"{}"
		"DROP PROCEDURE IF EXISTS `ph6c_rollback_guard`;\n"
		"DELIMITER //\n"
		"CREATE PROCEDURE `ph6c_rollback_guard`()\n"
		"BEGIN\n"
		"    DECLARE drifted INT DEFAULT 0;\n"
		"    SET drifted = (SELECT COUNT(*) FROM `ph6c_expected` e\n"
		"                    LEFT JOIN `item_tier_loot_rules` r\n"
		"                      ON r.`npc_type_id` = e.`npc_type_id` AND r.`item_id` = e.`item_id`\n"
		"                    WHERE r.`npc_type_id` IS NULL OR r.`heroic_bp` <> e.`heroic_bp` OR r.`legendary_bp` <> e.`legendary_bp`);\n"
		"    IF drifted > 0 THEN\n"
		"        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'PHASE6C rollback guard: batch rows drifted; stop for review';\n"
		"    END IF;\n"
		"END //\n"
		"DELIMITER ;\n"
		"CALL `ph6c_rollback_guard`();\n"
		"DROP PROCEDURE `ph6c_rollback_guard`;\n"
		"START TRANSACTION;\n"
		"UPDATE `item_tier_loot_rules` r JOIN `ph6c_expected` e\n"
		"  ON e.`npc_type_id` = r.`npc_type_id` AND e.`item_id` = r.`item_id`\n"
		" SET r.`enabled` = 0;\n"
		"{}\n"
		"COMMIT;\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_expected`;\n"
		"DROP TEMPORARY TABLE IF EXISTS `ph6c_reviewed`;\n"
		"-- Disabled batch rows remain by design; audit before any DELETE.\n",
		PlannerExpectedTableRows(expected_rows),
		rollback_reviewed_rows,
		rollback_flag_restores.empty() ? std::string("-- no item flag flips in this batch\n") : rollback_flag_restores);

	// --- manifest (machine-readable) -----------------------------------------------
	{
		nlohmann::json manifest;
		manifest["schema"] = "heroic_phase6c_manifest/1";
		manifest["fingerprint"] = request.live_fingerprint;
		nlohmann::json pairs = nlohmann::json::array();
		for (const auto& pair : batch) {
			pairs.push_back({
				{ "npc_type_id", pair.npc_type_id },
				{ "item_id", pair.item_id },
				{ "heroic_bp", pair.heroic_bp },
				{ "legendary_bp", pair.legendary_bp },
				{ "original_item_grant", request.live_item_grants.at(pair.item_id) ? 1 : 0 },
				{ "item_grant_flip", item_flips.count(pair.item_id) != 0 },
			});
		}
		manifest["pairs"] = pairs;
		nlohmann::json flags = nlohmann::json::array();
		for (const auto& item_id : flip_items) {
			flags.push_back({ { "item_id", item_id }, { "from", 0 }, { "to", 1 } });
		}
		manifest["changed_flags"] = flags;
		manifest["counts"] = {
			{ "new_pairs", batch.size() },
			{ "unchanged", result.unchanged.size() },
			{ "skipped", result.skipped.size() },
			{ "not_approved", result.not_approved.size() },
		};
		result.manifest_json = manifest.dump(2) + "\n";
	}

	result.ok = true;
	return result;
}

PlannerLootVerifyResult VerifyPlannerLootBatch(const PlannerLootVerifyRequest& request)
{
	PlannerLootVerifyResult result;
	if (request.expect != "staged" && request.expect != "active") {
		result.error = "expect must be 'staged' or 'active'";
		return result;
	}
	const bool expect_enabled = request.expect == "active";
	for (const auto& pair : request.pairs) {
		const std::string where = fmt::format("pair ({}, {})", pair.npc_type_id, pair.item_id);
		auto rule = request.live_rules.find({ pair.npc_type_id, pair.item_id });
		if (rule == request.live_rules.end()) {
			result.mismatches.push_back(fmt::format("{}: rule row missing", where));
			continue;
		}
		if (rule->second.heroic_bp != pair.heroic_bp || rule->second.legendary_bp != pair.legendary_bp) {
			result.mismatches.push_back(fmt::format("{}: rates differ (live {}/{}, manifest {}/{})",
				where, rule->second.heroic_bp, rule->second.legendary_bp, pair.heroic_bp, pair.legendary_bp));
		}
		if (rule->second.enabled != expect_enabled) {
			result.mismatches.push_back(fmt::format("{}: enabled is {}, expected {} ({})",
				where, rule->second.enabled ? 1 : 0, expect_enabled ? 1 : 0, request.expect));
		}
		// Grant state: staged keeps original flags; active applies approved flips.
		const uint8 expected_grant = pair.item_grant_flip && expect_enabled ? 1 : pair.original_item_grant;
		auto grants = request.live_item_grants.find(pair.item_id);
		if (grants == request.live_item_grants.end()) {
			result.mismatches.push_back(fmt::format("{}: item {} not enrolled", where, pair.item_id));
		} else if ((grants->second ? 1 : 0) != expected_grant) {
			result.mismatches.push_back(fmt::format("{}: item grant is {}, expected {}",
				where, grants->second ? 1 : 0, expected_grant));
		}
	}
	result.ok = result.mismatches.empty();
	return result;
}

} // namespace EQ