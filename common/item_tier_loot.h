#ifndef ITEM_TIER_LOOT_H
#define ITEM_TIER_LOOT_H

// HEROIC_PHASE4: opt-in, database-driven NPC equipment tier generation.
//
// One rule per exact (npc_type_id, item_id) pair in `item_tier_loot_rules`.
// When an ordinary, explicitly eligible NPC loot-table entry for that pair
// survives the existing drop selection, its equipment tier is rolled ONCE at
// NPC corpse creation (NPC::CreateCorpse) from two integer basis-point rates:
//
//   draw in [0, legendary_bp)                    -> Legendary (tier 2)
//   draw in [legendary_bp, legendary_bp + heroic_bp) -> Heroic (tier 1)
//   everything else                              -> Normal (tier 0)
//
// The roll is conditional on the item dropping: drop probabilities, quantities,
// charges, level filtering, loot rights and NPC combat behavior are untouched.
// The rollout defaults to dark: the table ships empty and `enabled` defaults
// to 0, so nothing changes until an operator explicitly enables rules.
//
// This header owns:
//   * the raw configuration row and its strict wide-type validation,
//   * the immutable, bulk-loaded ruleset (no SQL per death or item),
//   * the pure, explicit-draw tier resolver used by production and tests,
//   * the per-entry roll loop over LootItems (single assignment point).
//
// Grant flags are never bypassed: at roll time the caller rechecks the current
// Phase 3 catalog with ItemTierCatalog::AllowsNewGrant for each tier; a
// disabled tier's probability falls to Normal and is never redistributed to
// the other tier.

#include "item_tier.h"
#include "loot.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class Database;

namespace EQ {

// Raw configuration row (mirrors item_tier_loot_rules 1:1).
struct ItemTierLootRule {
	uint32 npc_type_id;
	uint32 item_id;
	uint32 heroic_bp;      // [0, 10000]
	uint32 legendary_bp;   // [0, 10000]; heroic_bp + legendary_bp <= 10000
	bool enabled;          // defaults to false; a rule only applies when true
};

// Largest item id the tier catalog can enroll (ParseEnrollableItemId range).
constexpr uint32 ItemTierLootMaxItemId = 32767;

// ---------------------------------------------------------------------------
// Pure tier resolution for one explicit draw. No RNG, no side effects; tests
// exhaust all 10000 draws through this function.
//
// Allocation order: Legendary first ([0, legendary_bp)), then Heroic
// ([legendary_bp, legendary_bp + heroic_bp)); the remainder is Normal.
// A tier whose new grants are disabled contributes Normal for its whole
// range -- its probability is never redistributed to the other tier.
// ---------------------------------------------------------------------------
inline ItemTier ResolveItemTierLootRoll(
	uint32 draw,
	uint32 heroic_bp,
	uint32 legendary_bp,
	bool heroic_grant_allowed,
	bool legendary_grant_allowed)
{
	if (draw < legendary_bp) {
		return legendary_grant_allowed ? ItemTier::Legendary : ItemTier::Normal;
	}
	if (draw < legendary_bp + heroic_bp) {
		return heroic_grant_allowed ? ItemTier::Heroic : ItemTier::Normal;
	}
	return ItemTier::Normal;
}

// Strict validation of one raw (wide-type) configuration row, as parsed from
// SQL before any narrowing. On failure returns false and fills error with the
// offending key/reason. Positive ids: npc_type_id in [1, UINT32_MAX],
// item_id in [1, 32767]; each rate in [0, 10000]; the sum at most 10000;
// enabled must be exactly 0 or 1.
bool ValidateItemTierLootRule(
	int64 npc_type_id,
	int64 item_id,
	int64 heroic_bp,
	int64 legendary_bp,
	int64 enabled,
	std::string& error);

// ---------------------------------------------------------------------------
// Immutable ruleset. Built once at zone process startup after the Phase 3
// catalog is ready; keyed by the exact (npc_type_id, item_id) pair so lookups
// never scan and no SQL runs per death or item. Configuration changes require
// a coordinated restart (no live reload by design).
// ---------------------------------------------------------------------------
class ItemTierLootRules {
public:
	ItemTierLootRules() = default;

	// Build and fully validate a candidate ruleset. On success *out owns the
	// ruleset and true is returned. On any invalid configuration false is
	// returned, *error names the offending key/reason and *out is left
	// untouched -- a partial or invalid ruleset is never published.
	//
	// Rejected at build time:
	//   - out-of-range ids/rates, rate sum over 10000, duplicate pair keys
	//   - enabled rules whose item_id is not enrolled in the Phase 3 catalog
	//     (a defined tier with grants disabled is valid configuration; only
	//     the enrollment itself is required here, and the grant flags are
	//     rechecked at roll time against the current catalog)
	static bool Build(
		const std::vector<ItemTierLootRule>& rules,
		const ItemTierCatalog& catalog,
		std::unique_ptr<ItemTierLootRules>& out,
		std::string& error);

	// Exact-pair lookup; nullptr when the pair has no rule.
	const ItemTierLootRule* Find(uint32 npc_type_id, uint32 item_id) const;

	size_t Count() const { return m_rules.size(); }
	size_t ActiveCount() const;
	bool Empty() const { return m_rules.empty(); }

	// Reproducible configuration fingerprint (hex CRC32 of a canonical
	// serialization); all processes log the same value for the same config.
	const std::string& Fingerprint() const { return m_fingerprint; }

private:
	std::map<std::pair<uint32, uint32>, ItemTierLootRule> m_rules;
	std::string m_fingerprint;
};

// ---------------------------------------------------------------------------
// SQL loader: one bulk SELECT (explicit column list, deterministic order).
// On query failure returns false and fills error with the MySQL message (a
// missing migration surfaces here). Every row is wide-validated before any
// narrowing; the first invalid row aborts the load with its key/reason.
// ---------------------------------------------------------------------------
bool QueryItemTierLootRules(
	Database& db,
	std::vector<ItemTierLootRule>& rules,
	std::string& error);

// ---------------------------------------------------------------------------
// Per-entry roll loop (the single production entry point, called once from
// NPC::CreateCorpse). Rolls every eligible entry exactly once; ineligible
// entries are skipped without drawing.
//
// Skipped (no rule lookup, no draw, no assignment): null entries, quest and
// pet entries, entries without ordinary loot-table provenance
// (LootItem::from_loot_table), entries that already carry a nonzero stored
// tier, and entries whose pair has no enabled rule. A zero-chance rule
// (heroic_bp == 0 && legendary_bp == 0) resolves to Normal without drawing.
//
// The tier result -- including Normal outcomes -- is assigned at exactly one
// point per entry: item_tier = result. `draw` is the project's uniform
// provider (production passes zone->random.Int(0, 9999)); tests pass a
// counting provider to prove no redraw on retry and no draw for excluded
// sources. `report`, when provided, is invoked once per rolled entry for the
// configurable loot-detail diagnostics.
// ---------------------------------------------------------------------------
struct ItemTierLootRollLog {
	uint32 npc_type_id;
	uint32 item_id;
	uint32 heroic_bp;
	uint32 legendary_bp;
	bool has_draw;
	uint32 draw;
	ItemTier result;
	bool heroic_grants_disabled;   // catalog flag for this roll
	bool legendary_grants_disabled; // catalog flag for this roll
	bool suppressed;               // a drawn tier was suppressed to Normal
};

using ItemTierLootDrawProvider = std::function<uint32()>;
using ItemTierLootRollReporter = std::function<void(const ItemTierLootRollLog&)>;

// ---------------------------------------------------------------------------
// Pet/summon gate: pets are outside automatic tier generation even when their
// loot came from an ordinary non-global loot table (summoned pets load one,
// charmed NPCs can retain table-selected loot from before the charm). The
// gate must survive owner loss, so it cannot rely on owner/summoner presence
// alone: when an owner dies, ClearSummonedPetID clears summonerid and the
// death paths clear the owner and set petOrphan. The states that persist are
// (production passes):
//   is_pet_or_charmed     -- NPC::IsPet() (HasOwner): currently owned/charmed.
//   is_summoned_client_pet-- NPC::IsSummonedClientPet(): client summons.
//   is_temp_pet           -- NPC::IsTempPet() || NPC::IsZomm(): swarm pets and
//                            Eye of Zomm; _IsTempPet/iszomm are set at spawn
//                            and never cleared, so they survive owner loss.
//   is_pet_orphan         -- NPC::GetPetType() == petOrphan: pets whose owner
//                            died/was charmed away; owner and summonerid are
//                            cleared but the type flag remains while the pet
//                            stays in combat.
// Pure predicate so the gate is unit-testable without a zone.
// ---------------------------------------------------------------------------
inline bool NpcLootTierRollAllowed(
	bool is_pet_or_charmed,
	bool is_summoned_client_pet,
	bool is_temp_pet,
	bool is_pet_orphan)
{
	return !is_pet_or_charmed && !is_summoned_client_pet && !is_temp_pet && !is_pet_orphan;
}

void RollNpcLootItemTiers(
	LootItems& items,
	uint32 npc_type_id,
	const ItemTierLootRules* rules,
	const ItemTierCatalog* catalog,
	const ItemTierLootDrawProvider& draw,
	const ItemTierLootRollReporter* report = nullptr);

} // namespace EQ

#endif // ITEM_TIER_LOOT_H