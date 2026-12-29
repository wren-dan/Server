#include "item_tier.h"

#include "crc32.h"
#include "database.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fmt/format.h>
#include <string.h>

// HEROIC_PHASE3 implementation: fixed stat map, name generation, catalog
// build/validation, the single evaluation path and the bulk SQL loader.
// No logging here -- callers (SharedDatabase) log the returned errors.

namespace {

// Printable ASCII 0x20..0x7E only. Control characters (including the 0x12
// saylink delimiter) and high bytes are rejected in configured names.
bool IsPrintableAsciiNameText(const std::string& s)
{
	for (char ch : s) {
		if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) > 0x7E) {
			return false;
		}
	}
	return true;
}

bool HasNoEdgeSpaces(const std::string& s)
{
	return s.empty() || (s.front() != ' ' && s.back() != ' ');
}

// Validate a configured identifier-like string (name prefixes, template
// groups): 1..max_len printable ASCII chars, no leading/trailing space.
bool ValidateConfigString(const std::string& s, size_t max_len, const std::string& what, std::string& error)
{
	if (s.empty()) {
		error = fmt::format("{} is empty", what);
		return false;
	}
	if (s.size() > max_len) {
		error = fmt::format("{} '{}' exceeds {} characters", what, s, max_len);
		return false;
	}
	if (!IsPrintableAsciiNameText(s)) {
		error = fmt::format("{} '{}' contains non-printable or non-ASCII characters", what, s);
		return false;
	}
	if (!HasNoEdgeSpaces(s)) {
		error = fmt::format("{} '{}' has leading or trailing spaces", what, s);
		return false;
	}
	return true;
}

// Typed access to the fixed stat map (read side is public: EQ::
// ReadItemTierStatValue; the write side is only used by EvaluateItemTier).
void WriteItemTierStat(EQ::ItemData& item, EQ::ItemTierStat stat, int64 value)
{
	switch (stat) {
	case EQ::ItemTierStat::Damage: item.Damage = static_cast<uint8>(value); return;
	case EQ::ItemTierStat::AC:     item.AC     = static_cast<int16>(value); return;
	case EQ::ItemTierStat::HP:     item.HP     = static_cast<int16>(value); return;
	case EQ::ItemTierStat::Mana:   item.Mana   = static_cast<int16>(value); return;
	case EQ::ItemTierStat::AStr:   item.AStr   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::ASta:   item.ASta   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::AAgi:   item.AAgi   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::ADex:   item.ADex   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::ACha:   item.ACha   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::AInt:   item.AInt   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::AWis:   item.AWis   = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::MR:     item.MR     = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::FR:     item.FR     = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::CR:     item.CR     = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::DR:     item.DR     = static_cast<int8>(value);  return;
	case EQ::ItemTierStat::PR:     item.PR     = static_cast<int8>(value);  return;
	}
}

// Equipment item types eligible for tier enrollment. Everything else
// (consumables, containers, ammunition, books, keys, coins, instruments,
// misc/unknown types) is rejected at build time.
bool IsEligibleItemType(uint8 item_type)
{
	using namespace EQ::item;
	switch (item_type) {
	case ItemType1HSlash:
	case ItemType2HSlash:
	case ItemType1HPiercing:
	case ItemType1HBlunt:
	case ItemType2HBlunt:
	case ItemTypeBow:
	case ItemTypeShield:
	case ItemTypeArmor:
	case ItemTypeJewelry:
	case ItemType2HPiercing:
	case ItemTypeMartial:
		return true;
	default:
		return false;
	}
}

// Damage applies only to weapons: 1H/2H melee or bows.
bool IsDamageCompatibleItem(const EQ::ItemData& item)
{
	using namespace EQ::item;
	return item.IsType1HWeapon() || item.IsType2HWeapon() || item.ItemType == ItemTypeBow;
}

// Replicates ZoneDatabase::ItemQuantityType == Quantity_Normal from ItemData
// alone (the catalog is built in common, where zonedb is not available).
bool IsNormalQuantityItem(const EQ::ItemData& item)
{
	const bool stackable = item.IsStackable();
	const bool lore_named = (item.Lore[0] == '*' || item.Lore[0] == '#');
	return (item.MaxCharges < 1 && !stackable) ||
	       (item.MaxCharges == 1 && stackable && lore_named);
}

// Parse a SQL integer column value (char* from MySQL) into a range-checked
// int64. Returns false when the text is not a well-formed integer.
bool ParseSqlInt(const char* text, int64& out)
{
	if (!text || !*text) {
		return false;
	}
	char* end = nullptr;
	errno = 0;
	long long value = std::strtoll(text, &end, 10);
	if (errno != 0 || !end || *end != '\0') {
		return false;
	}
	out = static_cast<int64>(value);
	return true;
}

} // namespace

namespace EQ {

// ---------------------------------------------------------------------------
// Fixed stat map
// ---------------------------------------------------------------------------

bool ParseItemTierStat(const std::string& name, ItemTierStat& out)
{
	static const struct {
		const char* name;
		ItemTierStat stat;
	} kStats[] = {
		{"Damage", ItemTierStat::Damage},
		{"AC",     ItemTierStat::AC},
		{"HP",     ItemTierStat::HP},
		{"Mana",   ItemTierStat::Mana},
		{"AStr",   ItemTierStat::AStr},
		{"ASta",   ItemTierStat::ASta},
		{"AAgi",   ItemTierStat::AAgi},
		{"ADex",   ItemTierStat::ADex},
		{"ACha",   ItemTierStat::ACha},
		{"AInt",   ItemTierStat::AInt},
		{"AWis",   ItemTierStat::AWis},
		{"MR",     ItemTierStat::MR},
		{"FR",     ItemTierStat::FR},
		{"CR",     ItemTierStat::CR},
		{"DR",     ItemTierStat::DR},
		{"PR",     ItemTierStat::PR},
	};

	for (const auto& entry : kStats) {
		if (name == entry.name) {
			out = entry.stat;
			return true;
		}
	}
	return false;
}

bool ParseEnrollableItemId(const std::string& text, uint32& out, std::string& error)
{
	out = 0;

	if (text.empty()) {
		error = "item id is empty";
		return false;
	}

	// Digits only -- no sign, no decimal point, no whitespace. Accumulate
	// with an early range exit so the value can never overflow or wrap when
	// narrowed to uint32 (the Strings::ToUnsignedInt pitfall: stoul returns
	// a 64-bit value and the narrowing conversion silently wraps).
	uint64 value = 0;
	for (char ch : text) {
		if (ch < '0' || ch > '9') {
			error = fmt::format("item id '{}' is not a complete positive integer (digits only; no sign or decimal point)", text);
			return false;
		}
		value = value * 10 + static_cast<uint64>(ch - '0');
		if (value > 32767) {
			error = fmt::format("item id '{}' is out of range (must be 1..32767)", text);
			return false;
		}
	}

	if (value < 1) {
		error = "item id must be at least 1";
		return false;
	}

	out = static_cast<uint32>(value);
	return true;
}

const char* ItemTierStatName(ItemTierStat stat)
{
	switch (stat) {
	case ItemTierStat::Damage: return "Damage";
	case ItemTierStat::AC:     return "AC";
	case ItemTierStat::HP:     return "HP";
	case ItemTierStat::Mana:   return "Mana";
	case ItemTierStat::AStr:   return "AStr";
	case ItemTierStat::ASta:   return "ASta";
	case ItemTierStat::AAgi:   return "AAgi";
	case ItemTierStat::ADex:   return "ADex";
	case ItemTierStat::ACha:   return "ACha";
	case ItemTierStat::AInt:   return "AInt";
	case ItemTierStat::AWis:   return "AWis";
	case ItemTierStat::MR:     return "MR";
	case ItemTierStat::FR:     return "FR";
	case ItemTierStat::CR:     return "CR";
	case ItemTierStat::DR:     return "DR";
	case ItemTierStat::PR:     return "PR";
	}
	return "Unknown";
}

ItemTierStatLimits ItemTierStatLimitsFor(ItemTierStat stat)
{
	switch (stat) {
	case ItemTierStat::Damage:
		// uint8 field; weapons must keep positive damage.
		return {1, 255};
	case ItemTierStat::AC:
	case ItemTierStat::HP:
	case ItemTierStat::Mana:
		// int16 fields.
		return {-32768, 32767};
	default:
		// int8 attribute/save fields.
		return {-128, 127};
	}
}

int64 ReadItemTierStatValue(const ItemData& item, ItemTierStat stat)
{
	switch (stat) {
	case ItemTierStat::Damage: return item.Damage;
	case ItemTierStat::AC:     return item.AC;
	case ItemTierStat::HP:     return item.HP;
	case ItemTierStat::Mana:   return item.Mana;
	case ItemTierStat::AStr:   return item.AStr;
	case ItemTierStat::ASta:   return item.ASta;
	case ItemTierStat::AAgi:   return item.AAgi;
	case ItemTierStat::ADex:   return item.ADex;
	case ItemTierStat::ACha:   return item.ACha;
	case ItemTierStat::AInt:   return item.AInt;
	case ItemTierStat::AWis:   return item.AWis;
	case ItemTierStat::MR:     return item.MR;
	case ItemTierStat::FR:     return item.FR;
	case ItemTierStat::CR:     return item.CR;
	case ItemTierStat::DR:     return item.DR;
	case ItemTierStat::PR:     return item.PR;
	}
	return 0;
}

// ---------------------------------------------------------------------------
// Name generation
// ---------------------------------------------------------------------------

std::string GenerateItemTierName(const std::string& prefix, const std::string& base_name, std::string& error)
{
	std::string name = prefix + " " + base_name;

	if (name.empty() || name.size() > 63) {
		error = fmt::format("generated name '{}' is {} bytes (must be 1..63)", name, name.size());
		return std::string();
	}
	if (!IsPrintableAsciiNameText(name)) {
		error = fmt::format("generated name '{}' contains non-printable or non-ASCII characters", name);
		return std::string();
	}
	if (!HasNoEdgeSpaces(name)) {
		error = fmt::format("generated name '{}' has leading or trailing spaces", name);
		return std::string();
	}
	return name;
}

// ---------------------------------------------------------------------------
// Catalog accessors
// ---------------------------------------------------------------------------

bool ItemTierCatalog::HasDefinition(uint32 item_id, uint8 tier) const
{
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end()) {
		return false;
	}
	return entry_it->second.tiers.count(tier) > 0;
}

bool ItemTierCatalog::AllowsNewGrant(uint32 item_id, uint8 tier) const
{
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end() || entry_it->second.tiers.count(tier) == 0) {
		return false;
	}
	if (!entry_it->second.allow_new_grants) {
		return false;
	}
	auto tier_it = m_tiers.find(tier);
	return tier_it != m_tiers.end() && tier_it->second.allow_new_grants;
}

bool ItemTierCatalog::IsEnrolled(uint32 item_id) const
{
	return m_entries.count(item_id) > 0;
}

bool ItemTierCatalog::ResolveTierByName(uint32 item_id, const char* name, size_t name_len, uint8& tier) const
{
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end() || !name || name_len == 0) {
		return false;
	}
	for (const auto& resolved : entry_it->second.tiers) {
		if (resolved.second.display_name.size() == name_len &&
			memcmp(resolved.second.display_name.data(), name, name_len) == 0) {
			tier = resolved.first;
			return true;
		}
	}
	return false;
}

bool ItemTierCatalog::TryGetTierName(uint32 item_id, uint8 tier, std::string& name) const
{
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end()) {
		return false;
	}
	auto tier_it = entry_it->second.tiers.find(tier);
	if (tier_it == entry_it->second.tiers.end()) {
		return false;
	}
	name = tier_it->second.display_name;
	return true;
}

bool ItemTierCatalog::GetOverrides(uint32 item_id, uint8 tier, std::map<ItemTierStat, int32>& out) const
{
	out.clear();
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end()) {
		return false;
	}
	auto tier_it = entry_it->second.tiers.find(tier);
	if (tier_it == entry_it->second.tiers.end()) {
		return false;
	}
	out = tier_it->second.overrides;
	return true;
}

bool ItemTierCatalog::GetModifiers(uint32 item_id, uint8 tier, std::map<ItemTierStat, int32>& out) const
{
	out.clear();
	auto entry_it = m_entries.find(item_id);
	if (entry_it == m_entries.end()) {
		return false;
	}
	auto group_it = m_group_modifiers.find(tier);
	if (group_it == m_group_modifiers.end()) {
		return true; // enrolled, tier defined, group simply has no modifiers
	}
	auto mods_it = group_it->second.find(entry_it->second.template_group);
	if (mods_it == group_it->second.end()) {
		return true;
	}
	out = mods_it->second;
	return true;
}

// ---------------------------------------------------------------------------
// Build
// ---------------------------------------------------------------------------

bool ItemTierCatalog::Build(
	const std::vector<ItemTierRow>& tiers,
	const std::vector<ItemTierEligibilityRow>& eligibility,
	const std::vector<ItemTierModifierRow>& modifiers,
	const std::vector<ItemTierOverrideRow>& overrides,
	const ItemTierItemLookup& lookup,
	std::unique_ptr<ItemTierCatalog>& out,
	std::string& error)
{
	if (!lookup) {
		error = "item tier catalog: no base item lookup provided";
		return false;
	}

	ItemTierCatalog catalog;

	// --- item_tiers ---------------------------------------------------------
	for (const auto& row : tiers) {
		if (row.tier_id != static_cast<uint8>(ItemTier::Heroic) &&
			row.tier_id != static_cast<uint8>(ItemTier::Legendary)) {
			error = fmt::format("item_tiers: unsupported tier_id {} (only 1=Heroic and 2=Legendary are supported; 0 is the implicit unmodified base)", static_cast<unsigned>(row.tier_id));
			return false;
		}
		if (catalog.m_tiers.count(row.tier_id)) {
			error = fmt::format("item_tiers: duplicate tier_id {}", static_cast<unsigned>(row.tier_id));
			return false;
		}
		std::string prefix_error;
		if (!ValidateConfigString(row.name_prefix, 32, fmt::format("item_tiers tier {} name_prefix", static_cast<unsigned>(row.tier_id)), prefix_error)) {
			error = prefix_error;
			return false;
		}
		for (const auto& [other_id, other] : catalog.m_tiers) {
			if (other.name_prefix == row.name_prefix) {
				error = fmt::format("item_tiers: duplicate name_prefix '{}' (tiers {} and {})", row.name_prefix, static_cast<unsigned>(other_id), static_cast<unsigned>(row.tier_id));
				return false;
			}
		}
		catalog.m_tiers[row.tier_id] = ItemTierCatalog::TierInfo{row.name_prefix, row.allow_new_grants};
	}

	// --- item_tier_modifiers --------------------------------------------------
	for (const auto& row : modifiers) {
		std::string where = fmt::format("item_tier_modifiers (group '{}', tier {}, stat '{}')", row.template_group, static_cast<unsigned>(row.tier_id), row.stat);

		if (catalog.m_tiers.count(row.tier_id) == 0) {
			error = fmt::format("{}: tier_id {} is not defined in item_tiers", where, static_cast<unsigned>(row.tier_id));
			return false;
		}
		ItemTierStat stat;
		if (!ParseItemTierStat(row.stat, stat)) {
			error = fmt::format("{}: unknown stat name (case-sensitive; valid names are Damage, AC, HP, Mana, AStr, ASta, AAgi, ADex, ACha, AInt, AWis, MR, FR, CR, DR, PR)", where);
			return false;
		}
		if (row.multiplier_bp < 0) {
			error = fmt::format("{}: multiplier_bp {} must be >= 0 (basis points; 10000 = unchanged)", where, row.multiplier_bp);
			return false;
		}
		std::string group_error;
		if (!ValidateConfigString(row.template_group, 32, "item_tier_modifiers template_group", group_error)) {
			error = group_error;
			return false;
		}
		auto& tier_mods = catalog.m_group_modifiers[row.tier_id][row.template_group];
		if (tier_mods.count(stat)) {
			error = fmt::format("{}: duplicate modifier", where);
			return false;
		}
		tier_mods[stat] = row.multiplier_bp;
	}

	// --- item_tier_eligibility -----------------------------------------------
	for (const auto& row : eligibility) {
		std::string where = fmt::format("item_tier_eligibility item {}", row.item_id);

		if (row.item_id < 1 || row.item_id > 32767) {
			error = fmt::format("{}: item_id out of range (must be 1..32767)", where);
			return false;
		}
		if (catalog.m_entries.count(row.item_id)) {
			error = fmt::format("{}: duplicate enrollment", where);
			return false;
		}
		std::string group_error;
		if (!ValidateConfigString(row.template_group, 32, fmt::format("{} template_group", where), group_error)) {
			error = group_error;
			return false;
		}
		const EQ::ItemData* base = lookup(row.item_id);
		if (!base) {
			error = fmt::format("{}: base definition not found (base items must be loaded before the tier catalog)", where);
			return false;
		}
		if (base->Name[0] == '\0') {
			error = fmt::format("{}: base item has an empty name", where);
			return false;
		}
		if (base->ItemClass != static_cast<int16>(EQ::item::ItemClassCommon)) {
			error = fmt::format("{}: item class is not common (containers and books are not eligible)", where);
			return false;
		}
		if (!IsEligibleItemType(base->ItemType)) {
			error = fmt::format("{}: item type {} is not eligible equipment (consumables, containers, ammunition and misc types are excluded)", where, static_cast<unsigned>(base->ItemType));
			return false;
		}
		if (base->Slots == 0) {
			error = fmt::format("{}: item has no equipment slots", where);
			return false;
		}
		if (base->IsStackable()) {
			error = fmt::format("{}: item is stackable", where);
			return false;
		}
		if (!IsNormalQuantityItem(*base)) {
			error = fmt::format("{}: item quantity is not normal (charge or stacked items are not eligible)", where);
			return false;
		}

		// A group's stat modifiers apply to every item enrolled in that
		// group. Damage is weapon-only -- the same rule the per-item
		// override check enforces below. Reject a non-weapon enrolled in a
		// group that carries a Damage multiplier instead of silently
		// scaling (or silently skipping, when its base Damage is zero) its
		// Damage field.
		for (const auto& [modifier_tier_id, group_mods] : catalog.m_group_modifiers) {
			auto group_it = group_mods.find(row.template_group);
			if (group_it == group_mods.end() || group_it->second.count(ItemTierStat::Damage) == 0) {
				continue;
			}
			if (!IsDamageCompatibleItem(*base)) {
				error = fmt::format("{}: group '{}' has a Damage multiplier (tier {}) but item {} is not a weapon (1H/2H melee or bow), item type {}",
					where, row.template_group, static_cast<unsigned>(modifier_tier_id), row.item_id, static_cast<unsigned>(base->ItemType));
				return false;
			}
		}

		ItemTierCatalog::Entry entry;
		entry.item_id = row.item_id;
		entry.template_group = row.template_group;
		entry.allow_new_grants = row.allow_new_grants;

		// Resolve every defined tier for this item: generated display name.
		for (const auto& [tier_id, tier_info] : catalog.m_tiers) {
			std::string name_error;
			std::string display_name = GenerateItemTierName(tier_info.name_prefix, base->Name, name_error);
			if (display_name.empty()) {
				error = fmt::format("{} tier {}: {}", where, static_cast<unsigned>(tier_id), name_error);
				return false;
			}
			ItemTierCatalog::ResolvedTier resolved;
			resolved.display_name = std::move(display_name);
			entry.tiers[tier_id] = std::move(resolved);
		}

		// Names must be unique across all tiers for this item, including the
		// Normal tier (the base item's own name).
		std::map<std::string, unsigned> name_owner; // name -> tier (0 = Normal)
		name_owner[std::string(base->Name)] = 0;
		for (const auto& [tier_id, resolved] : entry.tiers) {
			auto owner_it = name_owner.find(resolved.display_name);
			if (owner_it != name_owner.end()) {
				error = fmt::format("{}: ambiguous name '{}' shared by tier {} and tier {}", where, resolved.display_name, owner_it->second == 0 ? 0u : owner_it->second, static_cast<unsigned>(tier_id));
				return false;
			}
			name_owner[resolved.display_name] = static_cast<unsigned>(tier_id);
		}

		catalog.m_entries[row.item_id] = std::move(entry);
	}

	// --- item_tier_overrides --------------------------------------------------
	for (const auto& row : overrides) {
		std::string where = fmt::format("item_tier_overrides (item {}, tier {}, stat '{}')", row.item_id, static_cast<unsigned>(row.tier_id), row.stat);

		auto entry_it = catalog.m_entries.find(row.item_id);
		if (entry_it == catalog.m_entries.end()) {
			error = fmt::format("{}: item {} is not enrolled in item_tier_eligibility", where, row.item_id);
			return false;
		}
		if (catalog.m_tiers.count(row.tier_id) == 0) {
			error = fmt::format("{}: tier_id {} is not defined in item_tiers", where, static_cast<unsigned>(row.tier_id));
			return false;
		}
		ItemTierStat stat;
		if (!ParseItemTierStat(row.stat, stat)) {
			error = fmt::format("{}: unknown stat name (case-sensitive; valid names are Damage, AC, HP, Mana, AStr, ASta, AAgi, ADex, ACha, AInt, AWis, MR, FR, CR, DR, PR)", where);
			return false;
		}
		const EQ::ItemData* base = lookup(row.item_id);
		if (!base) {
			error = fmt::format("{}: base definition not found", where);
			return false;
		}
		if (stat == ItemTierStat::Damage && !IsDamageCompatibleItem(*base)) {
			error = fmt::format("{}: incompatible field/group combination -- Damage applies only to weapons (1H/2H melee or bow), item {} is item type {}", where, row.item_id, static_cast<unsigned>(base->ItemType));
			return false;
		}
		auto limits = ItemTierStatLimitsFor(stat);
		if (row.final_value < limits.minimum || row.final_value > limits.maximum) {
			error = fmt::format("{}: final_value {} out of range [{}..{}]", where, row.final_value, limits.minimum, limits.maximum);
			return false;
		}
		auto& resolved_tiers = catalog.m_entries[row.item_id].tiers;
		auto tier_it = resolved_tiers.find(row.tier_id);
		if (tier_it == resolved_tiers.end()) {
			error = fmt::format("{}: tier {} is not defined for item {} (enroll the item and define the tier first)", where, static_cast<unsigned>(row.tier_id), row.item_id);
			return false;
		}
		if (tier_it->second.overrides.count(stat)) {
			error = fmt::format("{}: duplicate override", where);
			return false;
		}
		tier_it->second.overrides[stat] = row.final_value;
	}

	// --- validate scaling against actual base data ----------------------------
	// Every enrolled item/tier must evaluate cleanly; a value that overflows a
	// field (or scales a positive Damage to <= 0) rejects the configuration
	// here instead of failing later at grant/reconstruction time.
	for (const auto& [item_id, entry] : catalog.m_entries) {
		const EQ::ItemData* base = lookup(item_id);
		if (!base) {
			error = fmt::format("item_tier_eligibility item {}: base definition not found", item_id);
			return false;
		}
		for (const auto& [tier_id, resolved] : entry.tiers) {
			EQ::ItemData scratch;
			std::string eval_error;
			if (!EvaluateItemTier(catalog, *base, tier_id, scratch, eval_error)) {
				error = fmt::format("item_tier_eligibility item {} tier {}: {}", item_id, static_cast<unsigned>(tier_id), eval_error);
				return false;
			}
		}
	}

	// --- fingerprint -----------------------------------------------------------
	{
		std::string canonical;
		for (const auto& [tier_id, info] : catalog.m_tiers) {
			canonical += fmt::format("T|{}|{}|{}\n", static_cast<unsigned>(tier_id), info.name_prefix, info.allow_new_grants ? 1 : 0);
		}
		for (const auto& [item_id, entry] : catalog.m_entries) {
			canonical += fmt::format("E|{}|{}|{}\n", item_id, entry.template_group, entry.allow_new_grants ? 1 : 0);
		}
		for (const auto& [tier_id, groups] : catalog.m_group_modifiers) {
			for (const auto& [group, mods] : groups) {
				for (const auto& [stat, bp] : mods) {
					canonical += fmt::format("M|{}|{}|{}|{}\n", static_cast<unsigned>(tier_id), group, ItemTierStatName(stat), bp);
				}
			}
		}
		for (const auto& [item_id, entry] : catalog.m_entries) {
			for (const auto& [tier_id, resolved] : entry.tiers) {
				for (const auto& [stat, value] : resolved.overrides) {
					canonical += fmt::format("O|{}|{}|{}|{}\n", item_id, static_cast<unsigned>(tier_id), ItemTierStatName(stat), value);
				}
			}
		}
		uint32 crc = CRC32::Generate(reinterpret_cast<const uint8*>(canonical.data()), static_cast<uint32>(canonical.size()));
		catalog.m_fingerprint = fmt::format("{:08X}", crc);
	}

	out = std::move(std::unique_ptr<ItemTierCatalog>(new ItemTierCatalog(std::move(catalog))));
	return true;
}

// ---------------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------------

bool EvaluateItemTier(const ItemTierCatalog& catalog, const ItemData& base, uint8 tier, ItemData& out, std::string& error)
{
	out = base; // fresh copy; only written on success

	if (tier == static_cast<uint8>(ItemTier::Normal)) {
		return true;
	}

	auto entry_it = catalog.m_entries.find(base.ID);
	if (entry_it == catalog.m_entries.end()) {
		error = fmt::format("item {} is not enrolled in the tier configuration", base.ID);
		return false;
	}
	const auto& entry = entry_it->second;

	auto tier_it = entry.tiers.find(tier);
	if (tier_it == entry.tiers.end()) {
		error = fmt::format("tier {} is not defined for item {} (unsupported or missing tier)", static_cast<unsigned>(tier), base.ID);
		return false;
	}
	const auto& resolved = tier_it->second;

	// Name (generated and validated at build time; fits by construction).
	if (resolved.display_name.empty() || resolved.display_name.size() > 63) {
		error = fmt::format("item {} tier {}: generated name is invalid", base.ID, static_cast<unsigned>(tier));
		return false;
	}
	snprintf(out.Name, sizeof(out.Name), "%s", resolved.display_name.c_str());

	// Group multipliers for this tier (may be empty).
	std::map<ItemTierStat, int32> multipliers;
	auto group_it = catalog.m_group_modifiers.find(tier);
	if (group_it != catalog.m_group_modifiers.end()) {
		auto mods_it = group_it->second.find(entry.template_group);
		if (mods_it != group_it->second.end()) {
			multipliers = mods_it->second;
		}
	}

	for (size_t i = 0; i < ItemTierStatCount; ++i) {
		const auto stat = static_cast<ItemTierStat>(i);
		int64 value = ReadItemTierStatValue(base, stat);
		bool modified = false;

		// Deterministic scaling: only positive base values are multiplied;
		// zero and negative values are left unchanged. Round-half-up in int64.
		auto mod_it = multipliers.find(stat);
		if (mod_it != multipliers.end() && value > 0) {
			value = (value * static_cast<int64>(mod_it->second) + 5000) / 10000;
			modified = true;
		}

		// Individual override: exact signed final value, applied after scaling.
		auto override_it = resolved.overrides.find(stat);
		if (override_it != resolved.overrides.end()) {
			value = override_it->second;
			modified = true;
		}

		if (modified) {
			auto limits = ItemTierStatLimitsFor(stat);
			if (value < limits.minimum || value > limits.maximum) {
				error = fmt::format("item {} tier {}: stat {} value {} out of range [{}..{}]", base.ID, static_cast<unsigned>(tier), ItemTierStatName(stat), value, limits.minimum, limits.maximum);
				return false;
			}
			WriteItemTierStat(out, stat, value);
		}
	}

	return true;
}

// ---------------------------------------------------------------------------
// SQL loader (four bulk queries, explicit column lists)
// ---------------------------------------------------------------------------

bool QueryItemTierConfig(
	Database& db,
	std::vector<ItemTierRow>& tiers,
	std::vector<ItemTierEligibilityRow>& eligibility,
	std::vector<ItemTierModifierRow>& modifiers,
	std::vector<ItemTierOverrideRow>& overrides,
	std::string& error)
{
	{
		auto results = db.QueryDatabase(
			"SELECT `tier_id`, `name_prefix`, `allow_new_grants` FROM `item_tiers` ORDER BY `tier_id`");
		if (!results.Success()) {
			error = fmt::format("SELECT from item_tiers failed: {} (is the Phase 3 migration applied?)", results.ErrorMessage());
			return false;
		}
		for (auto row = results.begin(); row != results.end(); ++row) {
			ItemTierRow parsed;
			int64 tier_id = 0;
			if (!ParseSqlInt(row[0], tier_id)) {
				error = fmt::format("item_tiers: tier_id is not a valid integer");
				return false;
			}
			parsed.tier_id = static_cast<uint8>(tier_id);
			parsed.name_prefix = row[1] ? std::string(row[1]) : std::string();
			parsed.allow_new_grants = (atoi(row[2] ? row[2] : "0") != 0);
			tiers.push_back(std::move(parsed));
		}
	}

	{
		auto results = db.QueryDatabase(
			"SELECT `item_id`, `template_group`, `allow_new_grants` FROM `item_tier_eligibility` ORDER BY `item_id`");
		if (!results.Success()) {
			error = fmt::format("SELECT from item_tier_eligibility failed: {} (is the Phase 3 migration applied?)", results.ErrorMessage());
			return false;
		}
		for (auto row = results.begin(); row != results.end(); ++row) {
			ItemTierEligibilityRow parsed;
			int64 item_id = 0;
			if (!ParseSqlInt(row[0], item_id)) {
				error = fmt::format("item_tier_eligibility: item_id is not a valid integer");
				return false;
			}
			parsed.item_id = static_cast<uint32>(item_id);
			parsed.template_group = row[1] ? std::string(row[1]) : std::string();
			parsed.allow_new_grants = (atoi(row[2] ? row[2] : "0") != 0);
			eligibility.push_back(std::move(parsed));
		}
	}

	{
		auto results = db.QueryDatabase(
			"SELECT `template_group`, `tier_id`, `stat`, `multiplier_bp` FROM `item_tier_modifiers` ORDER BY `template_group`, `tier_id`, `stat`");
		if (!results.Success()) {
			error = fmt::format("SELECT from item_tier_modifiers failed: {} (is the Phase 3 migration applied?)", results.ErrorMessage());
			return false;
		}
		for (auto row = results.begin(); row != results.end(); ++row) {
			ItemTierModifierRow parsed;
			int64 tier_id = 0;
			int64 bp = 0;
			if (!ParseSqlInt(row[1], tier_id)) {
				error = fmt::format("item_tier_modifiers: tier_id is not a valid integer");
				return false;
			}
			if (!ParseSqlInt(row[3], bp)) {
				error = fmt::format("item_tier_modifiers (group '{}'): multiplier_bp is not a valid integer", row[0] ? row[0] : "");
				return false;
			}
			parsed.template_group = row[0] ? std::string(row[0]) : std::string();
			parsed.tier_id = static_cast<uint8>(tier_id);
			parsed.stat = row[2] ? std::string(row[2]) : std::string();
			parsed.multiplier_bp = static_cast<int32>(bp);
			modifiers.push_back(std::move(parsed));
		}
	}

	{
		auto results = db.QueryDatabase(
			"SELECT `item_id`, `tier_id`, `stat`, `final_value` FROM `item_tier_overrides` ORDER BY `item_id`, `tier_id`, `stat`");
		if (!results.Success()) {
			error = fmt::format("SELECT from item_tier_overrides failed: {} (is the Phase 3 migration applied?)", results.ErrorMessage());
			return false;
		}
		for (auto row = results.begin(); row != results.end(); ++row) {
			ItemTierOverrideRow parsed;
			int64 item_id = 0;
			int64 tier_id = 0;
			int64 value = 0;
			if (!ParseSqlInt(row[0], item_id)) {
				error = fmt::format("item_tier_overrides: item_id is not a valid integer");
				return false;
			}
			if (!ParseSqlInt(row[1], tier_id)) {
				error = fmt::format("item_tier_overrides: tier_id is not a valid integer");
				return false;
			}
			if (!ParseSqlInt(row[3], value)) {
				error = fmt::format("item_tier_overrides (item {}): final_value is not a valid integer", row[0] ? row[0] : "");
				return false;
			}
			parsed.item_id = static_cast<uint32>(item_id);
			parsed.tier_id = static_cast<uint8>(tier_id);
			parsed.stat = row[2] ? std::string(row[2]) : std::string();
			parsed.final_value = static_cast<int32>(value);
			overrides.push_back(std::move(parsed));
		}
	}

	return true;
}

} // namespace EQ