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

// HEROIC_PHASE5A: see trade_tier.h for the contract. The delivery planner
// mirrors InventoryProfile::FindFreeSlotForTradeItem (common/
// inventory_profile.cpp), the single placement rule used by
// Client::FinishTrade/Client::ResetTrade for trade offers; keep both in sync
// when the finder changes. Tests: tests/trade_tier_test.h.

#include "trade_tier.h"

#include "inventory_profile.h"
#include "item_instance.h"

#include <map>
#include <set>

namespace EQ {

bool TradeStackMergeable(const ItemInstance* a, const ItemInstance* b)
{
	return a && b && a->GetItem() && b->GetItem() &&
		a->GetItem()->ID == b->GetItem()->ID &&
		a->GetItemTier() == b->GetItemTier();
}

bool InstanceTierPresent(const ItemInstance* inst)
{
	if (!inst || !inst->GetItem())
		return false;
	if (inst->GetItemTier() != static_cast<uint8>(ItemTier::Normal))
		return true;
	// HEROIC_PHASE5A review F1/F4: a tier hidden inside a bag counts too.
	if (inst->IsClassBag()) {
		const ItemData* bag_def = inst->GetItem();
		for (uint8 bagidx = invbag::SLOT_BEGIN; bagidx < bag_def->BagSlots && bagidx <= invbag::SLOT_END; ++bagidx) {
			const ItemInstance* child = inst->GetItem(bagidx);
			if (child && child->GetItem() && child->GetItemTier() != static_cast<uint8>(ItemTier::Normal))
				return true;
		}
	}
	return false;
}

bool TradeOffersContainStoredTier(const std::vector<const ItemInstance*>& offers)
{
	for (const ItemInstance* inst : offers) {
		if (InstanceTierPresent(inst))
			return true;
	}
	return false;
}

namespace {

// Simulated reservations for one side of a Phase 5A delivery plan. Mirrors
// the state that Client::FinishTrade builds up implicitly as it places each
// offer in turn (every successful placement occupies its slot before the next
// FindFreeSlotForTradeItem call), so the planner never promises the same free
// slot or the same partial-stack capacity to two incoming items.
struct TradeDeliveryReservation {
	std::set<int16> general;         // reserved general (inventory) slots
	std::set<int16> bag_child;       // reserved bag-child slot ids (CalcSlotId values)
	std::map<int16, int> stack_used; // charges reserved into existing partial stacks, by slot id
	bool cursor = false;             // cursor reserved by an earlier incoming item
	bool cursor_blocked = false;     // giver-side refund consumes the cursor (F3)
};

bool SlotTaken(const InventoryProfile& receiver, const TradeDeliveryReservation& res, int16 slot)
{
	return receiver.GetItem(slot) != nullptr || res.general.count(slot) != 0;
}

bool BagChildTaken(const InventoryProfile& receiver, const TradeDeliveryReservation& res, int16 parent_slot, uint8 bagidx)
{
	int16 child_slot = InventoryProfile::CalcSlotId(parent_slot, bagidx);
	if (res.bag_child.count(child_slot) != 0)
		return true;
	const ItemInstance* parent = receiver.GetItem(parent_slot);
	return parent && parent->GetItem(bagidx) != nullptr;
}

// Remaining capacity of an existing partial stack slot (same ID + tier as the
// incoming stack), accounting for capacity already reserved by earlier
// incoming offers in this plan.
int StackRoomLeft(const InventoryProfile& receiver, const TradeDeliveryReservation& res, int16 slot, const ItemInstance* incoming)
{
	const ItemInstance* existing = receiver.GetItem(slot);
	if (!existing || !TradeStackMergeable(existing, incoming))
		return 0;
	int room = EQMAC_STACKSIZE - existing->GetCharges();
	auto used = res.stack_used.find(slot);
	if (used != res.stack_used.end())
		room -= used->second;
	return room > 0 ? room : 0;
}

// Consume `want` charges from partial stacks matching `incoming` (general
// slots first, then bag children -- the finder's scan order). Returns the
// charges that still need a fresh slot.
int MergeIntoPartialStacks(const InventoryProfile& receiver, TradeDeliveryReservation& res, const ItemInstance* incoming, int want)
{
	for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END && want > 0; ++slot) {
		int room = StackRoomLeft(receiver, res, slot, incoming);
		if (room <= 0)
			continue;
		int take = want < room ? want : room;
		res.stack_used[slot] += take;
		want -= take;
	}

	for (int16 parent = invslot::GENERAL_BEGIN; parent <= invslot::GENERAL_END && want > 0; ++parent) {
		const ItemInstance* bag = receiver.GetItem(parent);
		if (!bag || !bag->IsClassBag())
			continue;
		for (uint8 bagidx = invbag::SLOT_BEGIN; bagidx < bag->GetItem()->BagSlots && bagidx <= invbag::SLOT_END && want > 0; ++bagidx) {
			int16 child_slot = InventoryProfile::CalcSlotId(parent, bagidx);
			int room = StackRoomLeft(receiver, res, child_slot, incoming);
			if (room <= 0)
				continue;
			int take = want < room ? want : room;
			res.stack_used[child_slot] += take;
			want -= take;
		}
	}

	return want;
}

// Fresh-slot search mirroring FindFreeSlotForTradeItem steps 3a/3b/4/5 and the
// cursor policy: arrows prefer quiver child slots, small throwing weapons any
// fitting bag, everything else a free general slot then a fitting (non-quiver)
// bag child slot; the cursor is used only while empty.
bool ReserveFreshSlot(const InventoryProfile& receiver, TradeDeliveryReservation& res, const ItemInstance* inst, std::string& reason)
{
	const ItemData* item_def = inst->GetItem();
	if (!item_def) {
		reason = "null item definition";
		return false;
	}

	// step 3a: container-specific room (ItemClassArrow -> quivers)
	if (item_def->ItemType == item::ItemTypeArrow) {
		for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END; ++slot) {
			const ItemInstance* bag = receiver.GetItem(slot);
			if (!bag || bag->GetItem()->BagType != item::BagTypeQuiver || !bag->IsClassBag() ||
				bag->GetItem()->BagSize < item_def->Size)
				continue;
			for (uint8 bagidx = invbag::SLOT_BEGIN; bagidx < bag->GetItem()->BagSlots && bagidx <= invbag::SLOT_END; ++bagidx) {
				if (!BagChildTaken(receiver, res, slot, bagidx)) {
					res.bag_child.insert(InventoryProfile::CalcSlotId(slot, bagidx));
					return true;
				}
			}
		}
	}

	// step 3b: container-specific room (ItemClassSmallThrowing -> any fitting bag)
	if (item_def->ItemType == item::ItemTypeSmallThrowing) {
		for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END; ++slot) {
			const ItemInstance* bag = receiver.GetItem(slot);
			if (!bag || !bag->IsClassBag() || bag->GetItem()->BagSize < item_def->Size)
				continue;
			for (uint8 bagidx = invbag::SLOT_BEGIN; bagidx < bag->GetItem()->BagSlots && bagidx <= invbag::SLOT_END; ++bagidx) {
				if (!BagChildTaken(receiver, res, slot, bagidx)) {
					res.bag_child.insert(InventoryProfile::CalcSlotId(slot, bagidx));
					return true;
				}
			}
		}
	}

	// step 4: any empty general slot
	for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END; ++slot) {
		if (!SlotTaken(receiver, res, slot)) {
			res.general.insert(slot);
			return true;
		}
	}

	// step 5: fitting bag child slot (quivers excluded, as in the finder)
	for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END; ++slot) {
		const ItemInstance* bag = receiver.GetItem(slot);
		if (!bag || !bag->IsClassBag())
			continue;
		if (bag->GetItem()->BagSize < item_def->Size || bag->GetItem()->BagType == item::BagTypeQuiver)
			continue;
		for (uint8 bagidx = invbag::SLOT_BEGIN; bagidx < bag->GetItem()->BagSlots && bagidx <= invbag::SLOT_END; ++bagidx) {
			if (!BagChildTaken(receiver, res, slot, bagidx)) {
				res.bag_child.insert(InventoryProfile::CalcSlotId(slot, bagidx));
				return true;
			}
		}
	}

	// cursor policy: only while empty (the finder never queues onto a used
	// cursor) and never when a giver-side refund already consumed it (F3)
	if (!res.cursor_blocked && !res.cursor && receiver.GetItem(invslot::slotCursor) == nullptr) {
		res.cursor = true;
		return true;
	}

	reason = "no free slot for item " + std::to_string(item_def->ID);
	return false;
}

} // namespace

TradeDeliveryCheck PlanTradeSideDelivery(
	const InventoryProfile& receiver,
	const std::vector<const ItemInstance*>& offers,
	bool cursor_blocked)
{
	TradeDeliveryCheck result;
	TradeDeliveryReservation res;
	res.cursor_blocked = cursor_blocked;

	// HEROIC_PHASE5A review F5: pre-consolidate stackable offers by ID +
	// tier. FinishTrade step 2a/2b merges same-ID+tier trade stacks before
	// placement, and a slot created by one offer becomes a merge target for
	// the next (the finder scans the receiver's inventory, which by then
	// holds the earlier placement). Plan each logical stack once, with its
	// combined charges -- otherwise compatible offers are falsely refused.
	std::map<std::pair<uint32_t, uint8_t>, size_t> stack_index;
	std::vector<std::pair<const ItemInstance*, int>> plan;
	for (const ItemInstance* inst : offers) {
		if (!inst || !inst->GetItem()) {
			result.ok = false;
			result.reason = "null offer instance";
			return result;
		}
		if (!inst->IsClassBag() && inst->IsStackable()) {
			auto key = std::make_pair(inst->GetItem()->ID, inst->GetItemTier());
			auto it = stack_index.find(key);
			if (it != stack_index.end()) {
				plan[it->second].second += inst->GetCharges();
				continue;
			}
			stack_index[key] = plan.size();
		}
		plan.emplace_back(inst, inst->GetCharges());
	}

	for (const auto& entry : plan) {
		const ItemInstance* inst = entry.first;
		const ItemData* item_def = inst->GetItem();

		// bags: one slot for the container; contents travel inside it
		if (inst->IsClassBag()) {
			bool placed = false;
			for (int16 slot = invslot::GENERAL_BEGIN; slot <= invslot::GENERAL_END; ++slot) {
				if (!SlotTaken(receiver, res, slot)) {
					res.general.insert(slot);
					placed = true;
					break;
				}
			}
			if (!placed && !res.cursor_blocked && !res.cursor && receiver.GetItem(invslot::slotCursor) == nullptr) {
				res.cursor = true;
				placed = true;
			}
			if (!placed) {
				result.ok = false;
				result.reason = "no free slot for container " + std::to_string(item_def->ID);
				return result;
			}
			continue;
		}

		// stackables: merge into same ID + tier partial stacks first, then
		// the combined charges need one fresh slot per EQMAC_STACKSIZE
		// (an empty stack needs nothing -- FinishTrade step 2a drops it
		// without placing).
		if (inst->IsStackable()) {
			int charges_left = entry.second;
			if (charges_left > 0) {
				charges_left = MergeIntoPartialStacks(receiver, res, inst, charges_left);
				while (charges_left > 0) {
					if (!ReserveFreshSlot(receiver, res, inst, result.reason)) {
						result.ok = false;
						return result;
					}
					charges_left -= EQMAC_STACKSIZE;
				}
			}
			continue;
		}

		// non-stackable: always needs one fresh slot
		if (!ReserveFreshSlot(receiver, res, inst, result.reason)) {
			result.ok = false;
			return result;
		}
	}

	return result;
}

} // namespace EQ