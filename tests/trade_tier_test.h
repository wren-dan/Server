/*	EQMacEmu: Everquest Server Emulator
	Copyright (C) 2026 EQMacEmu Development Team (http://eqemulator.net)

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
// HEROIC_PHASE5A: unit coverage for the tier-safe trade delivery helpers
// (common/trade_tier.h / common/trade_tier.cpp) and the tier-aware partial
// stack matching in InventoryProfile::FindFreeSlotForTradeItem.
//
// The suite exercises the production logic directly -- the planner mirrors
// FindFreeSlotForTradeItem (the single placement rule used by
// Client::FinishTrade/Client::ResetTrade), so capacity, bag and cursor
// behaviour is verified without a Client, a zone or a database.
//
// cppunit pitfall (see the eqemu-server-development skill): TEST_ASSERT_
// EQUALS(expected, got) streams uint8 fields as characters (garbled failure
// messages); numeric fields use TEST_ASSERT(x == y), following the Phase 2A/2B
// convention in tests/item_tier_test.h and tests/corpse_tier_test.h.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_TRADE_TIER_TEST_H
#define __EQEMU_TESTS_TRADE_TIER_TEST_H

#include "cppunit/cpptest.h"

#include "../common/inventory_profile.h"
#include "../common/item_instance.h"
#include "../common/trade_tier.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace TradeTierFixture {

// Stand-in stackable: ItemClassCommon + MaxCharges > 0 + ItemTypeFood makes
// the server's IsStackable() true (common/item_data.cpp).
inline EQ::ItemData MakeStackBase(uint32 id)
{
	EQ::ItemData item{};
	item.ID = id;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Trade Stack Item");
	std::snprintf(item.Lore, sizeof(item.Lore), "%s", "Trade Stack Item");
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemTypeFood;
	item.MaxCharges = EQMAC_STACKSIZE;
	item.Slots = 0;
	return item;
}

// Stand-in arrow: stackable via ItemTypeArrow (quiver-dedicated placement).
inline EQ::ItemData MakeArrowBase(uint32 id)
{
	EQ::ItemData item{};
	item.ID = id;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Trade Arrow");
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemTypeArrow;
	item.MaxCharges = EQMAC_STACKSIZE;
	item.Size = 1;
	return item;
}

// Stand-in non-stackable plain item.
inline EQ::ItemData MakePlainBase(uint32 id)
{
	EQ::ItemData item{};
	item.ID = id;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Trade Plain Item");
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemTypeArmor;
	item.MaxCharges = 0;
	item.Slots = 0;
	return item;
}

// Stand-in container (ItemClassBag is what IsClassBag() checks; the ItemType
// value is irrelevant to the delivery planner).
inline EQ::ItemData MakeBagBase(uint32 id, uint8 bag_slots, uint8 bag_size, uint8 bag_type)
{
	EQ::ItemData item{};
	item.ID = id;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Trade Container");
	item.ItemClass = EQ::item::ItemClassBag;
	item.ItemType = EQ::item::ItemTypeMisc;
	item.MaxCharges = 0;
	item.BagSlots = bag_slots;
	item.BagSize = bag_size;
	item.BagType = bag_type;
	return item;
}

inline EQ::ItemInstance* MakeInst(const EQ::ItemData& base, int8 charges, uint8 tier)
{
	return new EQ::ItemInstance(&base, charges, tier);
}

// Fill `count` general slots starting at `start` with plain items.
inline void FillGeneralFrom(EQ::InventoryProfile& profile, int16 start, int count, uint32 id_start)
{
	EQ::ItemData plain = MakePlainBase(id_start);
	for (int i = 0; i < count; ++i) {
		plain.ID = id_start + i;
		std::unique_ptr<EQ::ItemInstance> inst(MakeInst(plain, 0, static_cast<uint8>(EQ::ItemTier::Normal)));
		profile.PutItem(static_cast<int16>(start + i), *inst);
	}
}

inline void FillGeneral(EQ::InventoryProfile& profile, int count, uint32 id_start)
{
	FillGeneralFrom(profile, static_cast<int16>(EQ::invslot::GENERAL_BEGIN), count, id_start);
}

inline void PutCursorItem(EQ::InventoryProfile& profile, uint32 id)
{
	EQ::ItemData plain = MakePlainBase(id);
	std::unique_ptr<EQ::ItemInstance> inst(MakeInst(plain, 0, static_cast<uint8>(EQ::ItemTier::Normal)));
	profile.PutItem(EQ::invslot::slotCursor, *inst);
}

} // namespace TradeTierFixture

class TradeTierTest : public Test::Suite {
	typedef void (TradeTierTest::*TestFunction)(void);
public:
	TradeTierTest() {
		TEST_ADD(TradeTierTest::StackMergeRuleTest);
		TEST_ADD(TradeTierTest::StoredTierGateTest);
		TEST_ADD(TradeTierTest::FinderPartialStackTierTest);
		TEST_ADD(TradeTierTest::FinderFullStackTierTest);
		TEST_ADD(TradeTierTest::PlanCapacityTest);
		TEST_ADD(TradeTierTest::PlanNoDoublePromiseTest);
		TEST_ADD(TradeTierTest::PlanBagOneSlotTest);
		TEST_ADD(TradeTierTest::PlanStackCapacityTest);
		TEST_ADD(TradeTierTest::PlanArrowQuiverTest);
		TEST_ADD(TradeTierTest::PlanCursorBlockedTest);
		TEST_ADD(TradeTierTest::PlanConsolidationTest);
	}

private:
	// TradeStackMergeable: same ID + same raw tier merges; anything else stays
	// independent (Phase 3/4 identity rule; zone/inventory.cpp TryStacking).
	void StackMergeRuleTest()
	{
		EQ::ItemData sword = TradeTierFixture::MakePlainBase(5500);

		EQ::ItemInstance normal(&sword, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance heroic(&sword, 0, static_cast<uint8>(EQ::ItemTier::Heroic));
		EQ::ItemInstance legendary(&sword, 0, static_cast<uint8>(EQ::ItemTier::Legendary));
		EQ::ItemInstance heroic_copy(&sword, 0, static_cast<uint8>(EQ::ItemTier::Heroic));

		EQ::ItemData other = TradeTierFixture::MakePlainBase(5501);
		EQ::ItemInstance other_heroic(&other, 0, static_cast<uint8>(EQ::ItemTier::Heroic));

		TEST_ASSERT(EQ::TradeStackMergeable(&normal, &normal) == true);
		TEST_ASSERT(EQ::TradeStackMergeable(&normal, &heroic) == false);
		TEST_ASSERT(EQ::TradeStackMergeable(&heroic, &legendary) == false);
		TEST_ASSERT(EQ::TradeStackMergeable(&heroic, &heroic_copy) == true);
		TEST_ASSERT(EQ::TradeStackMergeable(&heroic, &other_heroic) == false);
		TEST_ASSERT(EQ::TradeStackMergeable(nullptr, &heroic) == false);
		TEST_ASSERT(EQ::TradeStackMergeable(&heroic, nullptr) == false);
	}

	// The Phase 5A preflight gate: any non-zero stored tier arms the planner.
	void StoredTierGateTest()
	{
		EQ::ItemData base = TradeTierFixture::MakePlainBase(5500);

		std::vector<const EQ::ItemInstance*> normal_only;
		EQ::ItemInstance a(&base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance b(&base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		normal_only.push_back(&a);
		normal_only.push_back(&b);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(normal_only) == false);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(std::vector<const EQ::ItemInstance*>()) == false);

		std::vector<const EQ::ItemInstance*> with_heroic = normal_only;
		EQ::ItemInstance heroic(&base, 0, static_cast<uint8>(EQ::ItemTier::Heroic));
		with_heroic.push_back(&heroic);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(with_heroic) == true);

		std::vector<const EQ::ItemInstance*> with_legendary;
		EQ::ItemInstance legendary(&base, 0, static_cast<uint8>(EQ::ItemTier::Legendary));
		with_legendary.push_back(&legendary);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(with_legendary) == true);

		// Review F1/F4: a NORMAL bag holding a tiered item is a tiered
		// trade -- the gate and the refund check must see the child tier.
		EQ::ItemData bag_base = TradeTierFixture::MakeBagBase(8300, 10, 8, static_cast<uint8>(EQ::item::BagTypeSmallBag));
		EQ::ItemInstance bag_with_heroic(&bag_base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance heroic_child(&base, 0, static_cast<uint8>(EQ::ItemTier::Heroic));
		bag_with_heroic.PutItem(0, heroic_child); // PutItem clones into the bag
		TEST_ASSERT(EQ::InstanceTierPresent(&bag_with_heroic) == true);
		std::vector<const EQ::ItemInstance*> with_bag_child = normal_only;
		with_bag_child.push_back(&bag_with_heroic);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(with_bag_child) == true);

		// A normal bag with normal children does not arm the gate.
		EQ::ItemInstance bag_plain(&bag_base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance normal_child(&base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		bag_plain.PutItem(0, normal_child);
		TEST_ASSERT(EQ::InstanceTierPresent(&bag_plain) == false);
		std::vector<const EQ::ItemInstance*> normal_bag_only;
		EQ::ItemInstance plain_item(&base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		normal_bag_only.push_back(&plain_item);
		normal_bag_only.push_back(&bag_plain);
		TEST_ASSERT(EQ::TradeOffersContainStoredTier(normal_bag_only) == false);
	}

	// FindFreeSlotForTradeItem must not merge a tiered incoming stack into a
	// partial stack of the same ID with a different stored tier.
	void FinderPartialStackTierTest()
	{
		EQ::InventoryProfile profile;
		EQ::ItemData stack_base = TradeTierFixture::MakeStackBase(7000);

		EQ::ItemInstance normal_partial(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		profile.PutItem(EQ::invslot::GENERAL_BEGIN, normal_partial);

		// Same ID + same tier -> the partial stack slot is returned.
		EQ::ItemInstance normal_in(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Normal));
		TEST_ASSERT(profile.FindFreeSlotForTradeItem(&normal_in) == EQ::invslot::GENERAL_BEGIN);

		// Same ID + different tier -> NOT the partial stack slot; a fresh slot.
		EQ::ItemInstance heroic_in(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		int16 heroic_slot = profile.FindFreeSlotForTradeItem(&heroic_in);
		TEST_ASSERT(heroic_slot != EQ::invslot::GENERAL_BEGIN);
		TEST_ASSERT(heroic_slot == static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 1));

		// A heroic partial stack now exists: heroic incoming merges into it.
		EQ::ItemInstance heroic_partial(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Heroic));
		profile.PutItem(static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 2), heroic_partial);
		EQ::ItemInstance heroic_in2(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(profile.FindFreeSlotForTradeItem(&heroic_in2) == static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 2));
	}

	// A full stack of the same ID but a different tier must never be offered
	// as a merge target (the finder returns a fresh slot instead).
	void FinderFullStackTierTest()
	{
		EQ::InventoryProfile profile;
		EQ::ItemData stack_base = TradeTierFixture::MakeStackBase(7001);

		EQ::ItemInstance normal_full(&stack_base, EQMAC_STACKSIZE, static_cast<uint8>(EQ::ItemTier::Normal));
		profile.PutItem(EQ::invslot::GENERAL_BEGIN, normal_full);

		EQ::ItemInstance heroic_in(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		int16 slot = profile.FindFreeSlotForTradeItem(&heroic_in);
		TEST_ASSERT(slot != EQ::invslot::GENERAL_BEGIN);
		TEST_ASSERT(slot == static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 1));
	}

	// Basic capacity: general slots first, then the cursor (only while empty).
	void PlanCapacityTest()
	{
		EQ::ItemData plain = TradeTierFixture::MakePlainBase(8000);
		EQ::InventoryProfile profile;

		// Two plain items into an empty profile: two general slots.
		std::vector<const EQ::ItemInstance*> two;
		EQ::ItemInstance a(&plain, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance b(&plain, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		two.push_back(&a);
		two.push_back(&b);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two).ok == true);

		// Eight items: 8 general slots + cursor -> all placed.
		std::vector<std::unique_ptr<EQ::ItemInstance>> owned;
		std::vector<const EQ::ItemInstance*> eight;
		for (int i = 0; i < 8; ++i) {
			EQ::ItemData p = plain;
			p.ID = 8000 + i;
			owned.push_back(std::unique_ptr<EQ::ItemInstance>(TradeTierFixture::MakeInst(p, 0, static_cast<uint8>(EQ::ItemTier::Normal))));
			eight.push_back(owned.back().get());
		}
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, eight).ok == true);

		// Ten items: 8 general + cursor + one too many -> refused.
		EQ::ItemData extra = plain;
		extra.ID = 8008;
		owned.push_back(std::unique_ptr<EQ::ItemInstance>(TradeTierFixture::MakeInst(extra, 0, static_cast<uint8>(EQ::ItemTier::Normal))));
		EQ::ItemData extra2 = plain;
		extra2.ID = 8009;
		owned.push_back(std::unique_ptr<EQ::ItemInstance>(TradeTierFixture::MakeInst(extra2, 0, static_cast<uint8>(EQ::ItemTier::Normal))));
		std::vector<const EQ::ItemInstance*> ten = eight;
		ten.push_back(owned[owned.size() - 2].get());
		ten.push_back(owned.back().get());
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, ten).ok == false);
	}

	// A single free slot must never be promised to two incoming items.
	void PlanNoDoublePromiseTest()
	{
		EQ::ItemData plain = TradeTierFixture::MakePlainBase(8100);
		EQ::InventoryProfile profile;
		TradeTierFixture::FillGeneral(profile, 7, 8500); // one general slot left

		// One plain item: fits the last general slot.
		std::vector<const EQ::ItemInstance*> one;
		EQ::ItemInstance a(&plain, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		one.push_back(&a);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one).ok == true);

		// Two plain items: second would need the cursor -- empty cursor -> ok.
		EQ::ItemInstance b(&plain, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> two = one;
		two.push_back(&b);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two).ok == true);

		// Same but cursor occupied -> the second item has nowhere to go.
		TradeTierFixture::PutCursorItem(profile, 8599);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two).ok == false);
	}

	// Bags consume one slot each; their contents travel inside (not planned).
	void PlanBagOneSlotTest()
	{
		EQ::ItemData bag_base = TradeTierFixture::MakeBagBase(8200, 10, 8, static_cast<uint8>(EQ::item::BagTypeSmallBag));
		EQ::InventoryProfile profile;

		std::vector<const EQ::ItemInstance*> one_bag;
		EQ::ItemInstance bag(&bag_base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		one_bag.push_back(&bag);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one_bag).ok == true);

		// Two bags, one free general slot + empty cursor -> both placed.
		TradeTierFixture::FillGeneral(profile, 7, 8600);
		EQ::ItemInstance bag2(&bag_base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> two_bags = one_bag;
		two_bags.push_back(&bag2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_bags).ok == true);

		// Two bags, one free general slot, cursor occupied -> refused.
		TradeTierFixture::PutCursorItem(profile, 8699);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_bags).ok == false);
	}

	// Partial-stack capacity is consumed exactly once across incoming offers.
	void PlanStackCapacityTest()
	{
		EQ::ItemData stack_base = TradeTierFixture::MakeStackBase(7100);
		EQ::InventoryProfile profile;

		// All 8 general slots occupied (7 plain + a normal partial stack
		// 10/20 overwriting slot 1) and the cursor occupied: no fresh slot.
		TradeTierFixture::FillGeneral(profile, 8, 7500);
		EQ::ItemInstance normal_partial(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		profile.PutItem(static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 1), normal_partial);
		TradeTierFixture::PutCursorItem(profile, 7599);

		// Same tier, fits the partial stack -> ok without any fresh slot.
		std::vector<const EQ::ItemInstance*> merge_fit;
		EQ::ItemInstance normal_in(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Normal));
		merge_fit.push_back(&normal_in);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, merge_fit).ok == true);

		// Same tier, exceeds the partial stack -> remainder needs a fresh slot.
		std::vector<const EQ::ItemInstance*> merge_overflow;
		EQ::ItemInstance normal_big(&stack_base, 15, static_cast<uint8>(EQ::ItemTier::Normal));
		merge_overflow.push_back(&normal_big);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, merge_overflow).ok == false);

		// Different tier -> no merge at all, needs a fresh slot -> refused.
		std::vector<const EQ::ItemInstance*> tier_mismatch;
		EQ::ItemInstance heroic_in(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		tier_mismatch.push_back(&heroic_in);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, tier_mismatch).ok == false);

		// Two same-tier offers of 15 charges: the first already needs a fresh
		// slot for its remainder -> refused (capacity is not double-counted).
		EQ::ItemInstance big1(&stack_base, 15, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance big2(&stack_base, 15, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> two_big;
		two_big.push_back(&big1);
		two_big.push_back(&big2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_big).ok == false);
	}

	// Arrows use quiver child slots first; a full quiver plus a full inventory
	// is refused (no merge targets: quiver children hold plain items).
	void PlanArrowQuiverTest()
	{
		EQ::ItemData arrow_base = TradeTierFixture::MakeArrowBase(7200);
		EQ::ItemData quiver_base = TradeTierFixture::MakeBagBase(7201, 10, 4, static_cast<uint8>(EQ::item::BagTypeQuiver));
		EQ::InventoryProfile profile;

		EQ::ItemInstance quiver(&quiver_base, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		profile.PutItem(EQ::invslot::GENERAL_BEGIN, quiver);

		// Arrows with an empty quiver -> ok (quiver child slot).
		std::vector<const EQ::ItemInstance*> arrows;
		EQ::ItemInstance arrow_stack(&arrow_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		arrows.push_back(&arrow_stack);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, arrows).ok == true);

		// Fill the quiver with plain items (no arrow merge targets), occupy
		// every other general slot and the cursor -> arrows refused.
		// (PutItem clones: fill the profile's own quiver instance.)
		EQ::ItemInstance* profile_quiver = profile.GetItem(EQ::invslot::GENERAL_BEGIN);
		TEST_ASSERT(profile_quiver != nullptr);
		EQ::ItemData plain_fill = TradeTierFixture::MakePlainBase(7210);
		for (uint8 i = 0; i < 10; ++i) {
			std::unique_ptr<EQ::ItemInstance> fill(TradeTierFixture::MakeInst(plain_fill, 0, static_cast<uint8>(EQ::ItemTier::Normal)));
			profile_quiver->PutItem(i, *fill);
		}
		TradeTierFixture::FillGeneralFrom(profile, static_cast<int16>(EQ::invslot::GENERAL_BEGIN + 1), 7, 7210);
		TradeTierFixture::PutCursorItem(profile, 7299);

		EQ::ItemInstance arrow_stack2(&arrow_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> arrows2;
		arrows2.push_back(&arrow_stack2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, arrows2).ok == false);
	}

	// Review F3: a giver-side refund can consume the cursor before this
	// side's incoming items are placed; cursor_blocked must model that.
	void PlanCursorBlockedTest()
	{
		EQ::ItemData plain = TradeTierFixture::MakePlainBase(8400);
		EQ::InventoryProfile profile; // empty: general slots + empty cursor

		std::vector<const EQ::ItemInstance*> one;
		EQ::ItemInstance a(&plain, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		one.push_back(&a);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one).ok == true);        // general slot
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one, true).ok == true);  // blocked cursor irrelevant

		// All general slots occupied: only the cursor remains.
		TradeTierFixture::FillGeneral(profile, 8, 8700);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one).ok == true);       // cursor while empty
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, one, true).ok == false); // cursor blocked
	}

	// Review F5: same ID + tier offers consolidate like FinishTrade step
	// 2a/2b before slots are reserved; different tiers never consolidate.
	void PlanConsolidationTest()
	{
		EQ::ItemData stack_base = TradeTierFixture::MakeStackBase(7300);
		EQ::InventoryProfile profile;
		TradeTierFixture::FillGeneral(profile, 7, 8800);   // one free general slot
		TradeTierFixture::PutCursorItem(profile, 8899);    // cursor occupied

		// Two 5-charge offers, same ID + tier: 10 charges fit the one slot.
		EQ::ItemInstance s1(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance s2(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> two_same;
		two_same.push_back(&s1);
		two_same.push_back(&s2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_same).ok == true);

		// Two 15-charge offers: 30 charges need two slots -> refused.
		EQ::ItemInstance b1(&stack_base, 15, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance b2(&stack_base, 15, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> two_big;
		two_big.push_back(&b1);
		two_big.push_back(&b2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_big).ok == false);

		// Same tier, three 10-charge offers: 30 charges -> refused with one slot.
		EQ::ItemInstance t1(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance t2(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance t3(&stack_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		std::vector<const EQ::ItemInstance*> three_ten;
		three_ten.push_back(&t1);
		three_ten.push_back(&t2);
		three_ten.push_back(&t3);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, three_ten).ok == false);

		// Different tiers never consolidate: two slots needed -> refused.
		EQ::ItemInstance h1(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		EQ::ItemInstance h2(&stack_base, 5, static_cast<uint8>(EQ::ItemTier::Legendary));
		std::vector<const EQ::ItemInstance*> two_tiers;
		two_tiers.push_back(&h1);
		two_tiers.push_back(&h2);
		TEST_ASSERT(EQ::PlanTradeSideDelivery(profile, two_tiers).ok == false);
	}
};

#endif // __EQEMU_TESTS_TRADE_TIER_TEST_H