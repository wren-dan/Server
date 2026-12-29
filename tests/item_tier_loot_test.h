/*	EQMacEmu: Everquest Server Emulator
	Copyright (C) 2026 EQMacEmu Development Team (http://eqemulator.net)

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; version 2 of the License.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, write to the Free Software
	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

// ---------------------------------------------------------------------------
// HEROIC_PHASE4: unit coverage for the opt-in NPC loot tier generation
// (common/item_tier_loot.h / common/item_tier_loot.cpp).
//
// The suite exercises the production pure resolver (ResolveItemTierLootRoll)
// and the production roll loop (RollNpcLootItemTiers) directly: the exhaustive
// 10000-draw distribution, boundary draws, rule validation, exact-pair
// isolation, grant suppression (no redistribution), excluded sources, the
// single-assignment/no-redraw guarantees and the configuration fingerprint.
// The catalog is the Phase 3 fixture catalog (items 5500/4309/3151 enrolled),
// so the roll loop is exercised against real enrollment checks.
//
// cppunit pitfall (see tests/item_tier_test.h): numeric fields use
// TEST_ASSERT(x == y); string fields use TEST_ASSERT_EQUALS(strcmp, 0).
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_LOOT_TEST_H
#define __EQEMU_TESTS_ITEM_TIER_LOOT_TEST_H

#include "cppunit/cpptest.h"

#include "item_tier_fixture.h"

#include "../common/item_tier_loot.h"
#include "../common/loot.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

class ItemTierLootTest : public Test::Suite {
	typedef void (ItemTierLootTest::*TestFunction)(void);
public:
	ItemTierLootTest() {
		TEST_ADD(ItemTierLootTest::ExhaustiveDistributionTest);
		TEST_ADD(ItemTierLootTest::BoundaryDrawsTest);
		TEST_ADD(ItemTierLootTest::ZeroRatesNoDrawTest);
		TEST_ADD(ItemTierLootTest::GuaranteedAndExactSumTest);
		TEST_ADD(ItemTierLootTest::RuleValidationTest);
		TEST_ADD(ItemTierLootTest::BuildValidationTest);
		TEST_ADD(ItemTierLootTest::ExactPairIsolationTest);
		TEST_ADD(ItemTierLootTest::RollOnceAndNoRedrawTest);
		TEST_ADD(ItemTierLootTest::ExcludedSourcesTest);
		TEST_ADD(ItemTierLootTest::GrantSuppressionTest);
		TEST_ADD(ItemTierLootTest::FingerprintTest);
		TEST_ADD(ItemTierLootTest::EntryFieldsPreservedTest);
		TEST_ADD(ItemTierLootTest::PetGateTest);
	}

	~ItemTierLootTest() {
	}

private:
	static const EQ::ItemTierCatalog& SeedCatalog()
	{
		static const std::unique_ptr<const EQ::ItemTierCatalog> catalog = ItemTierFixture::MakeSeedCatalogChecked();
		return *catalog;
	}

	// Deterministic counting draw provider: returns successive draws and
	// counts every call through a reference to a test-local counter (the
	// provider is copied into the std::function parameter, so the counter
	// must live outside the callable).
	struct CountingDraw {
		int& draws;
		uint32 next;

		uint32 operator()()
		{
			++draws;
			return next++;
		}
	};

	// Owning LootItems helper: builds entries and deletes them on destruction.
	struct LootListGuard {
		LootItems items;
		std::vector<LootItem*> owned;

		LootItem* Add(uint32 item_id, uint8 flags = 0)
		{
			auto* item = new LootItem{};
			item->item_id = item_id;
			item->charges = 1;
			item->equip_slot = 22;
			// flags bit 0: quest, bit 1: pet, bit 2: from_loot_table
			item->quest = (flags & 1) ? 1 : 0;
			item->pet = (flags & 2) ? 1 : 0;
			item->from_loot_table = (flags & 4) ? 1 : 0;
			items.push_back(item);
			owned.push_back(item);
			return item;
		}

		~LootListGuard()
		{
			for (auto* item : owned) {
				delete item;
			}
		}
	};

	static EQ::ItemTierLootRule MakeRule(uint32 npc, uint32 item, uint32 heroic, uint32 legendary, bool enabled = true)
	{
		EQ::ItemTierLootRule rule;
		rule.npc_type_id = npc;
		rule.item_id = item;
		rule.heroic_bp = heroic;
		rule.legendary_bp = legendary;
		rule.enabled = enabled;
		return rule;
	}

	void ExhaustiveDistributionTest()
	{
		// HEROIC_PHASE4.md: rates 500 Heroic / 100 Legendary over all 10000
		// draws must give exactly 9400 Normal, 500 Heroic, 100 Legendary
		// (conditional on the item dropping).
		uint32 counts[3] = { 0, 0, 0 };
		for (uint32 draw = 0; draw < 10000; ++draw) {
			EQ::ItemTier tier = EQ::ResolveItemTierLootRoll(draw, 500, 100, true, true);
			counts[static_cast<unsigned>(tier)]++;
		}
		TEST_ASSERT(counts[0] == 9400);
		TEST_ASSERT(counts[1] == 500);
		TEST_ASSERT(counts[2] == 100);
	}

	void BoundaryDrawsTest()
	{
		// 500 Heroic / 100 Legendary: Legendary [0,100), Heroic [100,600),
		// Normal [600,10000).
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(0, 500, 100, true, true) == EQ::ItemTier::Legendary);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(99, 500, 100, true, true) == EQ::ItemTier::Legendary);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(100, 500, 100, true, true) == EQ::ItemTier::Heroic);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(599, 500, 100, true, true) == EQ::ItemTier::Heroic);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(600, 500, 100, true, true) == EQ::ItemTier::Normal);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(9999, 500, 100, true, true) == EQ::ItemTier::Normal);
	}

	void ZeroRatesNoDrawTest()
	{
		// Zero-chance rule: deterministically Normal and no gameplay RNG.
		for (uint32 draw = 0; draw < 10000; draw += 997) {
			TEST_ASSERT(EQ::ResolveItemTierLootRoll(draw, 0, 0, true, true) == EQ::ItemTier::Normal);
		}

		LootListGuard guard;
		LootItem* item = guard.Add(5500, 4);
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		std::string error;
		TEST_ASSERT(EQ::ItemTierLootRules::Build({ MakeRule(66005, 5500, 0, 0) }, SeedCatalog(), rules, error));

		int draws = 0;
		CountingDraw draw{draws, 0};
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(draws == 0);
		TEST_ASSERT(item->item_tier == static_cast<uint8>(EQ::ItemTier::Normal));
	}

	void GuaranteedAndExactSumTest()
	{
		// Guaranteed tier: 10000 Heroic / 0 Legendary -> every draw Heroic.
		for (uint32 draw = 0; draw < 10000; draw += 499) {
			TEST_ASSERT(EQ::ResolveItemTierLootRoll(draw, 10000, 0, true, true) == EQ::ItemTier::Heroic);
		}
		// Sum exactly 10000: 9000 Heroic / 1000 Legendary covers all draws.
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(0, 9000, 1000, true, true) == EQ::ItemTier::Legendary);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(999, 9000, 1000, true, true) == EQ::ItemTier::Legendary);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(1000, 9000, 1000, true, true) == EQ::ItemTier::Heroic);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(9999, 9000, 1000, true, true) == EQ::ItemTier::Heroic);
	}

	void RuleValidationTest()
	{
		std::string error;
		// Valid row.
		TEST_ASSERT(EQ::ValidateItemTierLootRule(66005, 5500, 500, 100, 1, error));
		// Negative / malformed / out-of-range.
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(0, 5500, 500, 100, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 0, 500, 100, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 32768, 500, 100, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, -1, 100, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, 10001, 0, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, 0, 10001, 1, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, 6000, 5000, 1, error)); // sum 11000
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, 500, 100, 2, error));
		TEST_ASSERT(!EQ::ValidateItemTierLootRule(66005, 5500, 500, 100, -1, error));
		// Boundaries that must pass.
		TEST_ASSERT(EQ::ValidateItemTierLootRule(66005, 5500, 10000, 0, 0, error));
		TEST_ASSERT(EQ::ValidateItemTierLootRule(66005, 5500, 0, 0, 0, error));
		TEST_ASSERT(EQ::ValidateItemTierLootRule(1, 1, 0, 0, 0, error));
	}

	void BuildValidationTest()
	{
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> rules;

		// Duplicate pair key is rejected.
		TEST_ASSERT(!EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 500, 0), MakeRule(66005, 5500, 100, 0) },
			SeedCatalog(), rules, error));

		// Enabled rule for an unenrolled item is rejected.
		TEST_ASSERT(!EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 9999, 500, 0) },
			SeedCatalog(), rules, error));

		// A disabled rule for an unenrolled item is valid (it can never roll).
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 9999, 500, 0, false) },
			SeedCatalog(), rules, error));
		TEST_ASSERT(rules && rules->Count() == 1 && rules->ActiveCount() == 0);

		// Out-of-range rate is rejected.
		TEST_ASSERT(!EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 10001, 0) },
			SeedCatalog(), rules, error));

		// A defined tier with grants disabled is valid configuration.
		std::vector<EQ::ItemTierRow> tiers_no_heroic_grant = {
			EQ::ItemTierRow{ 1, "Heroic", false },
			EQ::ItemTierRow{ 2, "Legendary", true },
		};
		std::unique_ptr<const EQ::ItemTierCatalog> no_grant_catalog = ItemTierFixture::MakeCatalog(
			tiers_no_heroic_grant,
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			ItemTierFixture::MakeBaseItems(),
			error);
		TEST_ASSERT(no_grant_catalog != nullptr);
		if (no_grant_catalog) {
			TEST_ASSERT(EQ::ItemTierLootRules::Build(
				{ MakeRule(66005, 5500, 500, 0) },
				*no_grant_catalog, rules, error));
			TEST_ASSERT(rules && rules->Count() == 1);
		}
	}

	void ExactPairIsolationTest()
	{
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 10000, 0), MakeRule(32059, 4309, 0, 10000) },
			SeedCatalog(), rules, error));
		TEST_ASSERT(rules != nullptr);
		if (!rules) {
			return;
		}

		// Exact pairs resolve; cross pairs never do (no wildcards).
		TEST_ASSERT(rules->Find(66005, 5500) != nullptr);
		TEST_ASSERT(rules->Find(32059, 4309) != nullptr);
		TEST_ASSERT(rules->Find(66005, 4309) == nullptr);
		TEST_ASSERT(rules->Find(32059, 5500) == nullptr);
		TEST_ASSERT(rules->Find(0, 5500) == nullptr);
		TEST_ASSERT(rules->Find(66005, 0) == nullptr);

		// Only the matching entry rolls.
		LootListGuard guard;
		LootItem* sword = guard.Add(5500, 4);
		LootItem* breastplate = guard.Add(4309, 4);
		LootItem* unmatched = guard.Add(3151, 4);

		int draws = 0;
		CountingDraw draw{draws, 0};
		draw.next = 0;
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(draws == 1);
		TEST_ASSERT(sword->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(breastplate->item_tier == static_cast<uint8>(EQ::ItemTier::Normal));
		TEST_ASSERT(unmatched->item_tier == static_cast<uint8>(EQ::ItemTier::Normal));

		// The other NPC rolls its own pair only.
		LootListGuard guard2;
		LootItem* priest_plate = guard2.Add(4309, 4);
		int draws2 = 0;
		CountingDraw draw2{draws2, 0};
		EQ::RollNpcLootItemTiers(guard2.items, 32059, rules.get(), &SeedCatalog(), draw2);
		TEST_ASSERT(draws2 == 1);
		TEST_ASSERT(priest_plate->item_tier == static_cast<uint8>(EQ::ItemTier::Legendary));
	}

	void RollOnceAndNoRedrawTest()
	{
		// Duplicate entries of the same pair roll independently (one draw each)
		// and keep their result: a second pass over the same list draws nothing
		// (production rolls once per corpse; tiered entries are skipped).
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 10000, 0) },
			SeedCatalog(), rules, error));
		if (!rules) {
			return;
		}

		LootListGuard guard;
		LootItem* first = guard.Add(5500, 4);
		LootItem* second = guard.Add(5500, 4);

		int draws = 0;
		CountingDraw draw{draws, 0};
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(draws == 2);
		TEST_ASSERT(first->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(second->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));

		// Retry / reopen: no redraw, tiers retained.
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(draws == 2);
		TEST_ASSERT(first->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(second->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));
	}

	void ExcludedSourcesTest()
	{
		// Quest, pet, non-table provenance and already-tiered entries never
		// draw; nulls are skipped. Direct/scripted additions (from_loot_table
		// = 0) are excluded even when the pair has an enabled rule.
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 10000, 0) },
			SeedCatalog(), rules, error));
		if (!rules) {
			return;
		}

		LootListGuard guard;
		guard.items.push_back(nullptr); // null entry
		LootItem* quest_item = guard.Add(5500, 4 | 1);  // quest
		LootItem* pet_item = guard.Add(5500, 4 | 2);    // pet
		LootItem* scripted = guard.Add(5500, 0);        // direct AddItem
		LootItem* tiered = guard.Add(5500, 4);
		tiered->item_tier = static_cast<uint8>(EQ::ItemTier::Legendary);

		int draws = 0;
		CountingDraw draw{draws, 0};
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(draws == 0);
		TEST_ASSERT(quest_item->item_tier == 0);
		TEST_ASSERT(pet_item->item_tier == 0);
		TEST_ASSERT(scripted->item_tier == 0);
		TEST_ASSERT(tiered->item_tier == static_cast<uint8>(EQ::ItemTier::Legendary));

		// No rules / no catalog: nothing happens at all.
		int draws2 = 0;
		CountingDraw draw2{draws2, 0};
		EQ::RollNpcLootItemTiers(guard.items, 66005, nullptr, &SeedCatalog(), draw2);
		TEST_ASSERT(draws2 == 0);
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), nullptr, draw2);
		TEST_ASSERT(draws2 == 0);
	}

	void GrantSuppressionTest()
	{
		// A disabled tier's probability falls to Normal and is never
		// redistributed to the other tier.
		std::string error;
		std::unique_ptr<const EQ::ItemTierCatalog> catalog = ItemTierFixture::MakeSeedCatalogChecked();
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 500, 100) },
			*catalog, rules, error));
		if (!rules || !catalog) {
			return;
		}

		// Heroic grants disabled: the whole heroic range [100,600) is Normal,
		// including draw 500 which must NOT fall back to the legendary range.
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(500, 500, 100, false, true) == EQ::ItemTier::Normal);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(599, 500, 100, false, true) == EQ::ItemTier::Normal);
		// Legendary still works and legendary range is unchanged.
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(50, 500, 100, false, true) == EQ::ItemTier::Legendary);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(600, 500, 100, false, true) == EQ::ItemTier::Normal);

		// Legendary grants disabled: draw 50 is Normal, not Heroic.
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(50, 500, 100, true, false) == EQ::ItemTier::Normal);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(99, 500, 100, true, false) == EQ::ItemTier::Normal);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(100, 500, 100, true, false) == EQ::ItemTier::Heroic);

		// Both disabled: every draw is Normal.
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(0, 500, 100, false, false) == EQ::ItemTier::Normal);
		TEST_ASSERT(EQ::ResolveItemTierLootRoll(9999, 500, 100, false, false) == EQ::ItemTier::Normal);

		// Roll-loop level: with a catalog whose Heroic grants are disabled, the
		// roll loop reports suppression and assigns Normal.
		std::vector<EQ::ItemTierRow> tiers_no_heroic = {
			EQ::ItemTierRow{ 1, "Heroic", false },
			EQ::ItemTierRow{ 2, "Legendary", true },
		};
		std::unique_ptr<const EQ::ItemTierCatalog> no_heroic = ItemTierFixture::MakeCatalog(
			tiers_no_heroic,
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			ItemTierFixture::MakeBaseItems(),
			error);
		TEST_ASSERT(no_heroic != nullptr);
		if (!no_heroic) {
			return;
		}

		LootListGuard guard;
		LootItem* item = guard.Add(5500, 4);
		int draws = 0;
		CountingDraw draw{draws, 0};
		draw.next = 500; // lands in the heroic range
		bool saw_suppressed = false;
		EQ::ItemTierLootRollReporter report = [&](const EQ::ItemTierLootRollLog& log) {
			TEST_ASSERT(log.heroic_grants_disabled);
			TEST_ASSERT(!log.legendary_grants_disabled);
			if (log.suppressed) {
				saw_suppressed = true;
			}
		};
		EQ::RollNpcLootItemTiers(
			guard.items,
			66005,
			rules.get(),
			no_heroic.get(),
			draw,
			&report);
		TEST_ASSERT(draws == 1);
		TEST_ASSERT(item->item_tier == static_cast<uint8>(EQ::ItemTier::Normal));
		TEST_ASSERT(saw_suppressed);
	}

	void FingerprintTest()
	{
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> a, b, c, empty;
		TEST_ASSERT(EQ::ItemTierLootRules::Build({ MakeRule(66005, 5500, 500, 100) }, SeedCatalog(), a, error));
		TEST_ASSERT(EQ::ItemTierLootRules::Build({ MakeRule(66005, 5500, 500, 100) }, SeedCatalog(), b, error));
		TEST_ASSERT(EQ::ItemTierLootRules::Build({ MakeRule(66005, 5500, 501, 100) }, SeedCatalog(), c, error));
		TEST_ASSERT(EQ::ItemTierLootRules::Build({}, SeedCatalog(), empty, error));

		// Deterministic for identical configuration.
		TEST_ASSERT_EQUALS(a->Fingerprint().compare(b->Fingerprint()), 0);
		// Changes when any rate changes.
		TEST_ASSERT(a->Fingerprint() != c->Fingerprint());
		// The empty (shipped default) configuration has its own fingerprint.
		TEST_ASSERT(!empty->Fingerprint().empty());
		TEST_ASSERT(empty->Fingerprint() != a->Fingerprint());
		TEST_ASSERT(empty->Empty());
		TEST_ASSERT_EQUALS(empty->Fingerprint().length(), 8);
	}

	void EntryFieldsPreservedTest()
	{
		// The roll touches only the raw item_tier byte: id, charges, slot and
		// flags are preserved, and base item definitions are never modified.
		std::string error;
		std::unique_ptr<EQ::ItemTierLootRules> rules;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(
			{ MakeRule(66005, 5500, 10000, 0) },
			SeedCatalog(), rules, error));
		if (!rules) {
			return;
		}

		LootListGuard guard;
		LootItem* item = guard.Add(5500, 4);
		item->charges = 3;
		item->min_level = 10;
		item->max_level = 60;

		int draws = 0;
		CountingDraw draw{draws, 0};
		EQ::RollNpcLootItemTiers(guard.items, 66005, rules.get(), &SeedCatalog(), draw);
		TEST_ASSERT(item->item_id == 5500);
		TEST_ASSERT(item->charges == 3);
		TEST_ASSERT(item->min_level == 10);
		TEST_ASSERT(item->max_level == 60);
		TEST_ASSERT(item->equip_slot == 22);
		TEST_ASSERT(item->quest == 0);
		TEST_ASSERT(item->pet == 0);
		TEST_ASSERT(item->forced == false);
		TEST_ASSERT(item->item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));

		// Base definitions unchanged (fixture copies are const-correct here by
		// construction: the roll loop never sees an ItemData).
		EQ::ItemData base = ItemTierFixture::MakeSwordBase();
		TEST_ASSERT(base.Damage == 8);
		TEST_ASSERT(base.Delay == 24);
	}

	void PetGateTest()
	{
		// HEROIC_PHASE4: pets are excluded from automatic tier generation even
		// when their loot came from an ordinary non-global loot table
		// (from_loot_table = 1): summoned pets load ordinary tables, charmed
		// NPCs can retain table-selected loot, and owner loss clears owner and
		// summonerid -- so the gate uses the spawn-time states that persist
		// (IsTempPet/IsZomm for swarm pets and Eye of Zomm, petOrphan for pets
		// orphaned by owner death). EQ::NpcLootTierRollAllowed is the pure
		// predicate NPC::RollItemTierLootTiers consults before any rule lookup
		// or draw.
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(false, false, false, false) == true);   // ordinary NPC
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(true, false, false, false) == false);   // owned/charmed pet
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(false, true, false, false) == false);   // client summon
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(false, false, true, false) == false);   // swarm/Zomm (owner lost)
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(false, false, false, true) == false);   // orphaned pet
		TEST_ASSERT(EQ::NpcLootTierRollAllowed(true, true, true, true) == false);      // all flags set
	}
};

#endif // __EQEMU_TESTS_ITEM_TIER_LOOT_TEST_H