/*	EQMacEmu: Everquest Server Emulator
	Copyright (C) 2026 EQMacEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; version 2 of the License.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY except by those people which sell it, which
	are required to give you total support for your newly bought product;
	without even the implied warranty of MERCHANTABILITY or FITNESS FOR
	A PARTICULAR PURPOSE. See the GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, write to the Free Software
	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

// ---------------------------------------------------------------------------
// HEROIC_PHASE2A: persistent item tiers.
//
// Single authoritative tier table and lookup helpers shared by:
//   * inventory reconstruction (common/shareddb.cpp GetInventory paths),
//   * tiered item creation (SharedDatabase::CreateTieredItem),
//   * the tierprobe GM diagnostics (zone/tierprobe.h),
//   * tier-aware item link inspection (zone/client_packet.cpp).
//
// Scope rules (Phase 2A):
//   * Only item 5500 (Short Sword of the Ykesha) has tier definitions.
//   * Only Name and Damage are overridden per tier; every other field of the
//     base ItemData (including Delay) is copied from the live definition.
//   * The base ItemData is never modified: tier application always works on
//     a by-value copy, so repeated reconstruction can never accumulate
//     bonuses and shared memory / the items table stay untouched.
//   * No persistence here: the stored tier lives in
//     character_inventory.item_tier (see the Phase 2A SQL migration).
// ---------------------------------------------------------------------------

#ifndef COMMON_ITEM_TIER_H
#define COMMON_ITEM_TIER_H

#include "item_data.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace EQ {

	// Item tiers. Persisted as a small unsigned integer in
	// character_inventory.item_tier. Only the values below are supported;
	// unrecognized stored values are logged and preserved verbatim (never
	// silently normalized to Normal) by the inventory load path.
	enum class ItemTier : uint8 {
		Normal    = 0,
		Heroic    = 1,
		Legendary = 2,
	};

	// Per-tier overrides applied on top of the live base definition, keyed by
	// (item_id, tier). Damage values match the Phase 1/1.5 tierprobe
	// experiment: 8 / 10 / 12. Delay is intentionally not part of the table:
	// it is copied from the base definition (24 for item 5500 at every tier).
	struct ItemTierDefinition {
		uint32		item_id;
		ItemTier	tier;
		const char *name;
		uint8		damage;
	};

	// HEROIC_PHASE2A: the only tiered item. Extend this table (and the
	// character_inventory.item_tier handling) for additional items later;
	// generalized equipment scaling is deliberately not implemented yet.
	inline constexpr ItemTierDefinition item_tier_definitions[] = {
		{ 5500, ItemTier::Normal,    "Short Sword of the Ykesha",            8 },
		{ 5500, ItemTier::Heroic,    "Heroic Short Sword of the Ykesha",     10 },
		{ 5500, ItemTier::Legendary, "Legendary Short Sword of the Ykesha",  12 },
	};

	inline constexpr size_t item_tier_definition_count =
		sizeof(item_tier_definitions) / sizeof(item_tier_definitions[0]);

	// Exact lookup by item id and tier. Returns nullptr when the item/tier
	// combination has no definition.
	inline const ItemTierDefinition *FindItemTierDefinition(uint32 item_id, ItemTier tier)
	{
		for (size_t i = 0; i < item_tier_definition_count; ++i) {
			const ItemTierDefinition &def = item_tier_definitions[i];
			if (def.item_id == item_id && def.tier == tier) {
				return &def;
			}
		}
		return nullptr;
	}

	// Display name for an item/tier pair, or nullptr when no definition
	// exists. Callers that print this must handle the null case.
	inline const char *ItemTierName(uint32 item_id, ItemTier tier)
	{
		const ItemTierDefinition *def = FindItemTierDefinition(item_id, tier);
		return def ? def->name : nullptr;
	}

	// Exact, full-length match of a bounded, possibly non-NUL-terminated name
	// against the tier names defined for an item. The name is compared with an
	// explicit length, so it is never read past name_len and NUL termination
	// is not assumed. Returns the matching definition or nullptr.
	//
	// NOTE: this is a display/inspection aid only (item links, diagnostics).
	// A client-provided name must never authorize an inventory upgrade.
	inline const ItemTierDefinition *FindItemTierByName(uint32 item_id, const char *name, size_t name_len)
	{
		if (!name) {
			return nullptr;
		}
		for (size_t i = 0; i < item_tier_definition_count; ++i) {
			const ItemTierDefinition &def = item_tier_definitions[i];
			if (def.item_id != item_id) {
				continue;
			}
			const char *expected = def.name;
			const size_t expected_len = std::strlen(expected);
			if (name_len == expected_len && std::memcmp(name, expected, expected_len) == 0) {
				return &def;
			}
		}
		return nullptr;
	}

	// Apply the tier overrides to a copy of the base definition. `variant`
	// must already be a by-value copy of the base ItemData; the base itself
	// is never touched. Only Name and Damage change; Delay and everything
	// else are inherited from the base. Normal is a no-op (a Normal item is
	// exactly the base definition). Returns false when the item/tier has no
	// definition or the tier name does not fit in ItemData::Name.
	inline bool ApplyItemTier(EQ::ItemData &variant, ItemTier tier)
	{
		if (tier == ItemTier::Normal) {
			return true;
		}

		const ItemTierDefinition *def = FindItemTierDefinition(variant.ID, tier);
		if (!def) {
			return false;
		}

		const int n = std::snprintf(variant.Name, sizeof(variant.Name), "%s", def->name);
		if (n < 0 || static_cast<size_t>(n) >= sizeof(variant.Name)) {
			return false;
		}
		variant.Damage = def->damage;
		return true;
	}

} // namespace EQ

#endif /*COMMON_ITEM_TIER_H*/