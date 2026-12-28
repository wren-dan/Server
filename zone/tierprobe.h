#ifndef ZONE_TIERPROBE_H
#define ZONE_TIERPROBE_H

// ---------------------------------------------------------------------------
// HEROIC_PHASE2A: tierprobe diagnostic helpers (kept from Phase 1/1.5).
//
// The tier system itself now lives in the common library:
//   * common/item_tier.h  -- EQ::ItemTier, the tier definition table and
//                            lookup helpers (single source of truth).
//   * SharedDatabase::CreateTieredItem -- the single authoritative creation
//     path, also used by inventory reconstruction (common/shareddb.cpp).
//
// This header keeps the Phase 1/1.5 diagnostic API (tierprobe_item_id,
// ItemTier, TierprobeItemName, TierprobeResolveItemTier, CreateTierprobeItem)
// as a thin shim over the common implementation, so the GM tierprobe commands
// (zone/gm_commands/summonitem.cpp) and the tier-aware item link inspection
// (zone/client_packet.cpp) keep working unchanged and always use the same
// canonical tier creation helper as inventory reconstruction.
//
// Scope rules:
//   * The probe only concerns item 5500 (Short Sword of the Ykesha).
//   * Only Name and Damage vary per tier; everything else is copied from the
//     live database definition.
//   * The base ItemData is copied by value and never modified, so the shared
//     database definition and shared memory are untouched.
//   * Created instances are independently owned; the caller deletes them.
//   * Client-provided item names (item links) are display-only inputs and
//     must never authorize an inventory upgrade.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>

// Provides `extern ZoneDatabase database;` plus EQ::ItemData / EQ::ItemInstance
// (via ../common/shareddb.h -> ../common/item_instance.h -> ../common/item_tier.h).
#include "zonedb.h"

// The common tier system: EQ::ItemTier, item_tier_definitions, lookup helpers.
#include "../common/item_tier.h"

// The single item this experiment probes.
inline constexpr uint32 tierprobe_item_id = 5500;

// Keep the diagnostic code's unqualified ItemTier spelling working.
using EQ::ItemTier;

// Expected display name for a tier of the probe item. Falls back to
// "Unknown" when the common table has no definition, so callers can print
// it directly without a null check.
inline const char *TierprobeItemName(ItemTier tier)
{
	const char *name = EQ::ItemTierName(tierprobe_item_id, tier);
	return name ? name : "Unknown";
}

// Exact, full-length match of a bounded, possibly non-NUL-terminated name
// against the expected tier names of the probe item. Returns true and stores
// the tier on a match. The name is compared with an explicit length, so it is
// never read past name_len and NUL termination is not assumed.
//
// NOTE: display/inspection aid only (item links, diagnostics). Never use a
// client-provided name to grant or upgrade an inventory item.
inline bool TierprobeResolveItemTier(const char *name, size_t name_len, ItemTier &out)
{
	const EQ::ItemTierDefinition *def = EQ::FindItemTierByName(tierprobe_item_id, name, name_len);
	if (!def) {
		return false;
	}
	out = def->tier;
	return true;
}

// Build an independently owned ItemInstance from a live base definition and a
// tier. Delegates to the single authoritative implementation
// (SharedDatabase::CreateTieredItem): the base is copied by value and only
// Name and Damage are changed, so the database definition and shared memory
// are never modified. Returns nullptr on a null base, an unsupported tier, a
// name that does not fit, or a creation failure. The caller owns the returned
// pointer and must delete it. charges=1 matches the GM probe creation path.
inline EQ::ItemInstance *CreateTierprobeItem(const EQ::ItemData *base, ItemTier tier)
{
	return database.CreateTieredItem(base, tier, 1);
}

#endif // ZONE_TIERPROBE_H