#ifndef ZONE_TIERPROBE_H
#define ZONE_TIERPROBE_H

// ---------------------------------------------------------------------------
// HEROIC_PHASE1.5 diagnostic (temporary): tierprobe shared helpers.
//
// A small, self-contained set of helpers for the item 5500 tier experiment.
// Shared between the GM tierprobe commands (zone/gm_commands/summonitem.cpp)
// and the tier-aware item link inspection (zone/client_packet.cpp).
//
// Header-only by design so both the zone executable and the gm_commands_zone
// library can use it without touching the build list. Delete this file and
// its two includes before any public deployment.
//
// Scope rules:
//   * Only item 5500 (Short Sword of the Ykesha) is probed.
//   * Only Name and Damage vary per tier; everything else is copied from the
//     live database definition.
//   * The base ItemData is copied by value and never modified, so the shared
//     database definition and shared memory are untouched.
//   * Created instances are independently owned; the caller deletes them.
//   * No persistence, no SQL migrations, no loot generation, no generalized
//     scaling rules.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

// Provides `extern ZoneDatabase database;` plus EQ::ItemData / EQ::ItemInstance
// (via ../common/shareddb.h -> ../common/item_instance.h -> ../common/item_data.h).
#include "zonedb.h"

// The single item this experiment probes.
inline constexpr uint32 tierprobe_item_id = 5500;

// Temporary tier selector. Fixed, small, diagnostic-only.
enum class ItemTier : uint8 {
	Normal    = 0,
	Heroic    = 1,
	Legendary = 2,
};

// Per-tier display name and weapon damage. Index order matches ItemTier.
struct TierprobeTierInfo {
	const char *name;
	uint8 damage;
};

inline constexpr TierprobeTierInfo tierprobe_tier_table[] = {
	{ "Short Sword of the Ykesha",           8 },  // ItemTier::Normal
	{ "Heroic Short Sword of the Ykesha",    10 }, // ItemTier::Heroic
	{ "Legendary Short Sword of the Ykesha", 12 }, // ItemTier::Legendary
};

inline constexpr size_t tierprobe_tier_count =
	sizeof(tierprobe_tier_table) / sizeof(tierprobe_tier_table[0]);

// Expected display name for a tier (shared source of truth for creation and
// for link-name comparison).
inline const char *TierprobeItemName(ItemTier tier)
{
	return tierprobe_tier_table[static_cast<size_t>(tier)].name;
}

// Raw weapon damage for a tier.
inline uint8 TierprobeItemDamage(ItemTier tier)
{
	return tierprobe_tier_table[static_cast<size_t>(tier)].damage;
}

// Exact, full-length match of a bounded, possibly non-NUL-terminated name
// against the expected tier names. Returns true and stores the tier on a
// match. The name is compared with an explicit length, so it is never read
// past name_len and NUL termination is not assumed.
inline bool TierprobeResolveItemTier(const char *name, size_t name_len, ItemTier &out)
{
	if (!name) {
		return false;
	}
	for (size_t t = 0; t < tierprobe_tier_count; ++t) {
		const char *expected = tierprobe_tier_table[t].name;
		const size_t expected_len = std::strlen(expected);
		if (name_len == expected_len && std::memcmp(name, expected, expected_len) == 0) {
			out = static_cast<ItemTier>(t);
			return true;
		}
	}
	return false;
}

// Build an independently owned ItemInstance from a live base definition and a
// tier. The base is copied by value and only Name and Damage are changed, so
// the database definition and shared memory are never modified. Returns
// nullptr on a null base, an out-of-range tier, a name that does not fit, or a
// creation failure. The caller owns the returned pointer and must delete it.
inline EQ::ItemInstance *CreateTierprobeItem(const EQ::ItemData *base, ItemTier tier)
{
	if (!base || static_cast<size_t>(tier) >= tierprobe_tier_count) {
		return nullptr;
	}

	EQ::ItemData variant = *base;
	const int n = std::snprintf(variant.Name, sizeof(variant.Name), "%s", TierprobeItemName(tier));
	if (n < 0 || static_cast<size_t>(n) >= sizeof(variant.Name)) {
		return nullptr;
	}
	variant.Damage = TierprobeItemDamage(tier);

	// charges=1 matches the GM probe creation path; CreateItem deep-copies the
	// definition into the instance (see EQ::ItemInstance constructor).
	return database.CreateItem(&variant, 1);
}

#endif // ZONE_TIERPROBE_H