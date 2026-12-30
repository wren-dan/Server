/*	EQEMu: Everquest Server Emulator
	Copyright (C) 2001-2013 EQEMu Development Team (http://eqemulator.net)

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
	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA
*/

// ---------------------------------------------------------------------------
// HEROIC_PHASE5A: tier-safe helpers for direct player-to-player trades.
//
// These functions operate purely on ItemInstance/InventoryProfile values
// (no Client, no database) so the unit-test harness can exercise the exact
// production logic:
//
//   - TradeStackMergeable(): the merge test used by every trade stacking
//     comparison (Trade::AddEntity, FindFreeSlotForTradeItem partial stacks,
//     FinishTrade/ResetTrade stack bias). Two stacks merge only when both the
//     base item ID and the raw stored tier match, consistent with the
//     TryStacking convention in zone/inventory.cpp.
//
//   - TradeOffersContainStoredTier(): the Phase 5A preflight gate. A trade
//     containing any non-zero stored tier (including inside bags) must be
//     fully receivable by both sides before anything moves.
//
//   - PlanTradeSideDelivery(): one side of the exchange plan. Mirrors the
//     placement rules of InventoryProfile::FindFreeSlotForTradeItem (the
//     finder used by Client::FinishTrade/Client::ResetTrade) with simulated
//     reservations, so a single free slot is never promised to two incoming
//     items and partial-stack capacity is consumed exactly once. Stackable
//     offers are pre-consolidated by ID + tier (FinishTrade step 2a/2b
//     merges trade stacks before placement). `cursor_blocked` models a
//     giver-side cursor refund that consumes the cursor before this side's
//     incoming items are placed (review finding F3).
// ---------------------------------------------------------------------------

#ifndef EQEMU_COMMON_TRADE_TIER_H
#define EQEMU_COMMON_TRADE_TIER_H

#include <string>
#include <vector>

namespace EQ {

class InventoryProfile;
class ItemInstance;

// True when two trade instances may merge as one stack: same base item ID
// and same raw stored tier. Mirrors the zone/inventory.cpp TryStacking
// convention (ID + tier) and the Phase 3/4 identity rule (ID + raw tier byte).
bool TradeStackMergeable(const ItemInstance* a, const ItemInstance* b);

// True when the instance itself OR any bag child carries a non-zero stored
// tier. Tier checks must use this, never GetItemTier() alone: a normal bag
// holding a tiered item is a tiered trade (F1/F4 review finding).
bool InstanceTierPresent(const ItemInstance* inst);

// True when any offered instance carries a non-zero stored tier (top level
// or inside bags; InstanceTierPresent per offer).
bool TradeOffersContainStoredTier(const std::vector<const ItemInstance*>& offers);

struct TradeDeliveryCheck {
	bool ok = true;
	std::string reason; // populated when ok == false (for server logs)
};

// Can `receiver` safely accept every instance in `offers`?
//
// `offers` must be one side's deliverable trade offers in Client::FinishTrade
// processing order (bags first -- their contents travel inside the container
// and consume no extra receiver capacity -- then stackables, then everything
// else). Bag children are deliberately not listed: they are moved inside the
// container itself, or refunded to the giver when excluded.
//
// Placement rules mirror InventoryProfile::FindFreeSlotForTradeItem:
//   bags            -> first free general slot, else the cursor when empty
//   stackables      -> merge into partial stacks of the same ID + tier
//                      (general slots first, then bag children), remainder
//                      needs a fresh slot
//   arrows          -> quiver child slots (BagSize >= item Size)
//   small throwing  -> any bag child slot (BagSize >= item Size)
//   everything else -> free general slot, then fitting bag child slot,
//                      then the cursor when empty
// Reserved slots/capacity are never reused by a second incoming item.
TradeDeliveryCheck PlanTradeSideDelivery(
	const InventoryProfile& receiver,
	const std::vector<const ItemInstance*>& offers,
	bool cursor_blocked = false);

}

#endif // EQEMU_COMMON_TRADE_TIER_H