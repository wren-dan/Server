#ifndef ZONE_TIERPROBE_H
#define ZONE_TIERPROBE_H

// ---------------------------------------------------------------------------
// HEROIC_PHASE3: tierprobe diagnostic helpers (kept from Phase 1/1.5/2A).
//
// The tier system is database-driven: the catalog built from item_tiers /
// item_tier_eligibility / item_tier_modifiers / item_tier_overrides
// (common/item_tier.h) is the single source of truth at runtime.
//   * SharedDatabase::LoadItemTierCatalog -- bulk load + validation.
//   * SharedDatabase::CreateTieredItem   -- single authoritative creation
//     path, also used by inventory reconstruction and corpse recovery
//     (common/shareddb.cpp).
//
// This header keeps the diagnostic API (tierprobe_item_id, ItemTier,
// TierprobeItemName, TierprobeResolveItemTier, CreateTierprobeItem) as a thin
// shim over the common implementation, so the GM tierprobe commands
// (zone/gm_commands/summonitem.cpp) and the tier-aware item link inspection
// (zone/client_packet.cpp) keep working and always use the same canonical
// tier creation helper as inventory reconstruction.
//
// Scope rules:
//   * Item 5500 (Short Sword of the Ykesha) remains the legacy default probe
//     item; any enrolled item can be probed by explicit id.
//   * Tiered stats come from the loaded catalog (generated name, deterministic
//     scaling, per-item overrides); the base ItemData is copied by value and
//     never modified, so the shared database definition and shared memory are
//     untouched.
//   * Created instances are independently owned; the caller deletes them.
//   * Client-provided item names (item links) are display-only inputs and
//     must never authorize an inventory upgrade.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>
#include <string>

// Provides `extern ZoneDatabase database;` plus EQ::ItemData / EQ::ItemInstance
// (via ../common/shareddb.h -> ../common/item_instance.h -> ../common/item_tier.h).
#include "zonedb.h"

// The common tier system: EQ::ItemTier, EQ::ItemTierCatalog, EvaluateItemTier.
#include "../common/item_tier.h"

// The legacy default probe item (used when no explicit item id is given).
inline constexpr uint32 tierprobe_item_id = 5500;

// Keep the diagnostic code's unqualified ItemTier spelling working.
using EQ::ItemTier;

// Display name for a tier of an item, from the loaded catalog. Normal returns
// the base item's own name. Falls back to "Unknown" when the catalog has no
// definition, so callers can print it directly without a null check.
inline std::string TierprobeItemName(uint32 item_id, ItemTier tier)
{
	if (tier == ItemTier::Normal) {
		const EQ::ItemData *base = database.GetItem(item_id);
		return base ? std::string(base->Name) : std::string("Unknown");
	}
	const auto catalog = database.GetItemTierCatalog();
	if (!catalog) {
		return "Unknown";
	}
	std::string name;
	if (catalog->TryGetTierName(item_id, static_cast<uint8>(tier), name)) {
		return name;
	}
	return "Unknown";
}

// Exact, full-length match of a bounded, possibly non-NUL-terminated name
// against the configured tier names of one item id. Returns true and stores
// the tier on a match. The name is compared with an explicit length, so it is
// never read past name_len and NUL termination is not assumed.
//
// NOTE: display/inspection aid only (item links, diagnostics). Never use a
// client-provided name to grant or upgrade an inventory item.
inline bool TierprobeResolveItemTier(uint32 item_id, const char *name, size_t name_len, ItemTier &out)
{
	const auto catalog = database.GetItemTierCatalog();
	if (!catalog) {
		return false;
	}
	uint8 resolved = 0;
	if (!catalog->ResolveTierByName(item_id, name, name_len, resolved)) {
		return false;
	}
	out = static_cast<ItemTier>(resolved);
	return true;
}

// Build an independently owned ItemInstance from a live base definition and a
// tier. Delegates to the single authoritative implementation
// (SharedDatabase::CreateTieredItem): the base is copied by value and the
// catalog configuration is applied to the copy, so the database definition and
// shared memory are never modified. Returns nullptr on a null base, a missing
// catalog/enrollment/definition or a creation failure. The caller owns the
// returned pointer and must delete it. charges=1 matches the GM probe
// creation path.
inline EQ::ItemInstance *CreateTierprobeItem(const EQ::ItemData *base, ItemTier tier)
{
	return database.CreateTieredItem(base, tier, 1);
}

#endif // ZONE_TIERPROBE_H