#ifndef ITEM_TIER_H
#define ITEM_TIER_H

#include "item_data.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// HEROIC_PHASE3: the item tier system is database-driven. This header is the
// single source of tier definitions at runtime; the SQL tables
// (item_tiers, item_tier_eligibility, item_tier_modifiers, item_tier_overrides)
// are loaded in bulk into an immutable catalog after the base items are
// available. Item ID + raw tier byte remain the persistent identity; nothing
// calculated is ever persisted.

class Database;

namespace EQ {

enum class ItemTier : uint8 {
	Normal    = 0,
	Heroic    = 1,
	Legendary = 2,
};

// ---------------------------------------------------------------------------
// Fixed stat map. Names are matched case-sensitively against
// item_tier_modifiers.stat / item_tier_overrides.stat. The map is fixed by
// design: adding a stat is a code change plus a migration review, not just a
// new SQL row.
// ---------------------------------------------------------------------------

enum class ItemTierStat : uint8 {
	Damage = 0,
	AC,
	HP,
	Mana,
	AStr,
	ASta,
	AAgi,
	ADex,
	ACha,
	AInt,
	AWis,
	MR,
	FR,
	CR,
	DR,
	PR,
};

constexpr size_t ItemTierStatCount = 16;

// True when name is an exact (case-sensitive) configured stat name.
bool ParseItemTierStat(const std::string& name, ItemTierStat& out);

// Parses a GM-supplied item ID: must be a complete positive decimal integer
// within the enrollable range (1..32767). Rejects signs, decimal points,
// empty input and any value that would wrap when narrowed to uint32 (for
// example 4294971605 == 2^32 + 4309). Strings::ToUnsignedInt would silently
// narrow such a token to a different, valid item ID; callers must validate
// the full token before any narrowing.
bool ParseEnrollableItemId(const std::string& text, uint32& out, std::string& error);

// Canonical name of a stat (for diagnostics).
const char* ItemTierStatName(ItemTierStat stat);

struct ItemTierStatLimits {
	int64 minimum;
	int64 maximum;
};

// Typed range of the stat's ItemData field:
//   Damage (uint8): [1, 255] -- must stay positive on weapons
//   int8 stats (AStr..PR): [-128, 127]
//   int16 stats (AC, HP, Mana): [-32768, 32767]
ItemTierStatLimits ItemTierStatLimitsFor(ItemTierStat stat);

// Typed read of a stat's current value from an ItemData (diagnostics helper
// used by GM previews and tests).
int64 ReadItemTierStatValue(const ItemData& item, ItemTierStat stat);

// ---------------------------------------------------------------------------
// Raw configuration rows (mirror the SQL tables 1:1).
// ---------------------------------------------------------------------------

struct ItemTierRow {
	uint8 tier_id;            // only 1 (Heroic) and 2 (Legendary) supported
	std::string name_prefix;  // generated display name = "<prefix> <base name>"
	bool allow_new_grants;    // gates NEW grants when combined with item flag
};

struct ItemTierEligibilityRow {
	uint32 item_id;           // base item id (1..32767)
	std::string template_group;
	bool allow_new_grants;    // gates NEW grants when combined with tier flag
};

struct ItemTierModifierRow {
	std::string template_group;
	uint8 tier_id;
	std::string stat;         // validated against the fixed stat map
	int32 multiplier_bp;      // basis points; 10000 = unchanged; < 0 rejected
};

struct ItemTierOverrideRow {
	uint32 item_id;           // must be enrolled
	uint8 tier_id;
	std::string stat;         // validated against the fixed stat map
	int32 final_value;        // exact signed final value, applied after scaling
};

// Base definition lookup used during validation (the shared-memory items
// mapping). Must stay valid for the lifetime of the Build call.
using ItemTierItemLookup = std::function<const ItemData*(uint32 item_id)>;

// ---------------------------------------------------------------------------
// Resolved catalog. Immutable once built; all strings owned; never points
// into the items mapping. Indexed by item id (entries) and by tier/group
// (group modifiers), so lookups never scan and no SQL runs per item.
// ---------------------------------------------------------------------------

class ItemTierCatalog {
public:
	ItemTierCatalog() = default;

	// Build and fully validate a candidate catalog. On success *out owns the
	// catalog and true is returned. On any invalid configuration false is
	// returned, *error names the offending key, and *out is left untouched --
	// a partial or invalid catalog is never published.
	//
	// Rejected at build time (fail fast, no silent fallback):
	//   - unsupported tier ids (anything other than 1/2), duplicate tiers
	//   - overrides for unenrolled items, unknown stat names
	//   - negative multipliers, out-of-range values, incompatible field/group
	//     combinations (e.g. Damage on a non-weapon)
	//   - ineligible items (non-common, consumable/stackable/charge items,
	//     bad item type, no slots, missing base definition)
	//   - bad group names, duplicate or ambiguous generated names
	//   - values that overflow a field when scaled against actual base data
	static bool Build(
		const std::vector<ItemTierRow>& tiers,
		const std::vector<ItemTierEligibilityRow>& eligibility,
		const std::vector<ItemTierModifierRow>& modifiers,
		const std::vector<ItemTierOverrideRow>& overrides,
		const ItemTierItemLookup& lookup,
		std::unique_ptr<ItemTierCatalog>& out,
		std::string& error);

	// True if item_id is enrolled and tier is defined for it. This is the
	// reconstruction/inspection check -- grant flags are deliberately NOT
	// consulted, so disabling new grants never degrades stored copies.
	bool HasDefinition(uint32 item_id, uint8 tier) const;

	// True if a NEW grant of (item_id, tier) is allowed (item flag AND tier
	// flag both set). Never used for reconstruction or inspection.
	bool AllowsNewGrant(uint32 item_id, uint8 tier) const;

	bool IsEnrolled(uint32 item_id) const;

	// Exact match of a bounded name against the configured tier names of one
	// item id (display-only link inspection). Normal-tier names are the base
	// item's own name and are handled by the ordinary link path.
	bool ResolveTierByName(uint32 item_id, const char* name, size_t name_len, uint8& tier) const;

	// Generated display name for (item_id, tier); false if not defined.
	bool TryGetTierName(uint32 item_id, uint8 tier, std::string& name) const;

	// Stats overridden (exactly) for one item/tier, for GM reporting.
	bool GetOverrides(uint32 item_id, uint8 tier, std::map<ItemTierStat, int32>& out) const;

	// Multipliers (basis points) defined by the item's group for one tier,
	// for GM reporting.
	bool GetModifiers(uint32 item_id, uint8 tier, std::map<ItemTierStat, int32>& out) const;

	// Reproducible configuration fingerprint (hex CRC32 of a canonical
	// serialization). World and zone log the same value for the same config;
	// it changes when any rule changes.
	const std::string& Fingerprint() const { return m_fingerprint; }

private:
	struct TierInfo {
		std::string name_prefix;
		bool allow_new_grants = false;
	};

	struct ResolvedTier {
		std::string display_name;
		std::map<ItemTierStat, int32> overrides; // exact signed final values
	};

	struct Entry {
		uint32 item_id = 0;
		std::string template_group;
		bool allow_new_grants = false;
		std::map<uint8, ResolvedTier> tiers;     // only tiers defined in item_tiers
	};

	std::map<uint8, TierInfo> m_tiers;           // tier_id -> info
	std::map<uint32, Entry> m_entries;           // item_id -> resolved entry
	// tier_id -> group -> stat -> basis points
	std::map<uint8, std::map<std::string, std::map<ItemTierStat, int32>>> m_group_modifiers;
	std::string m_fingerprint;

friend bool EvaluateItemTier(const ItemTierCatalog& catalog, const ItemData& base, uint8 tier, ItemData& out, std::string& error);
};

// ---------------------------------------------------------------------------
// Name generation (single source).
// ---------------------------------------------------------------------------

// Generates a tiered display name: "<prefix> <base_name>". The result must be
// 1..63 bytes, printable ASCII 0x20..0x7E (control characters -- including
// the 0x12 saylink delimiter -- are rejected), with no leading/trailing
// space. Returns "" and fills error when invalid.
std::string GenerateItemTierName(const std::string& prefix, const std::string& base_name, std::string& error);

// ---------------------------------------------------------------------------
// Evaluation (single source of calculation).
// ---------------------------------------------------------------------------

// Evaluate base under tier into out (a fresh copy). out is only written on
// success; on failure false is returned, error explains why, and out is not
// modified. base is never modified -- tiered values are always computed from
// canonical base data, so repeated reconstruction never accumulates.
//
// Rules:
//   - tier 0 (Normal): out = base copy
//   - Name := the catalog-generated tier name (fits by construction)
//   - per stat, in fixed order: if the item's group defines a multiplier for
//     this tier and the base value is > 0, scale round-half-up in int64
//     ((base * bp + 5000) / 10000); zero and negative base values are left
//     unchanged by multiplication. Then an override, if present, replaces the
//     scaled value with the exact signed final value.
//   - every intermediate and final value must fit the stat's typed range;
//     overflow, or a positive value scaling to <= 0 for Damage, fails loudly.
bool EvaluateItemTier(const ItemTierCatalog& catalog, const ItemData& base, uint8 tier, ItemData& out, std::string& error);

// ---------------------------------------------------------------------------
// SQL loader (the four bulk queries). Used by SharedDatabase::LoadItemTierCatalog.
// ---------------------------------------------------------------------------

// Runs the four bulk SELECTs (explicit column lists, deterministic order) and
// fills the row vectors. On query failure returns false and fills error with
// the MySQL message (a missing migration surfaces here). All queries run
// outside the shared-memory mutex.
bool QueryItemTierConfig(
	Database& db,
	std::vector<ItemTierRow>& tiers,
	std::vector<ItemTierEligibilityRow>& eligibility,
	std::vector<ItemTierModifierRow>& modifiers,
	std::vector<ItemTierOverrideRow>& overrides,
	std::string& error);

} // namespace EQ

#endif // ITEM_TIER_H