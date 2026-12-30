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
#include <functional>
#include <string.h>
#ifndef _WINDOWS
#include <strings.h> // POSIX declaration of strcasecmp
#endif
#include <fmt/format.h>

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

} // namespace EQ