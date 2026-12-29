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
// HEROIC_PHASE2B: automated tests for the player corpse item tier system.
//
// These tests cover the corpse-side tier plumbing: the LootItem storage
// layout (common/loot.h), the raw uint8 tier round trip through the corpse
// buffer, and the reconstruction decision logic shared with
// SharedDatabase::ReconstructItem (base definition -> tiered variant,
// unknown-tier fallback, bag child handling). Like the Phase 2A tests, they
// intentionally do not require a database; the database persistence round
// trip (character_corpse_items[_backup].item_tier through
// SaveCharacterCorpse / SaveCharacterCorpseBackup / LoadCharacterCorpseData /
// CopyBackupCorpse) is covered by the manual in-game acceptance tests, which
// need a live server and MySQL. Numeric comparisons use TEST_ASSERT (uint8
// fields stream as characters under TEST_ASSERT_EQUALS); string comparisons
// use TEST_ASSERT_EQUALS(std::strcmp(...), 0), matching item_tier_test.h.
//
// The suite also models the finding-#3 stacking guard: the raw-tier equality
// now required by the stackable merge conditions in zone/inventory.cpp
// (TryStacking, GetStackSlot, tradeskill and item-return stacking), so a
// tiered stackable can never merge into a differently-tiered stack and lose
// its stored tier. Like the rest of the suite, the guard is modeled from the
// same primitives rather than calling the Client methods directly.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_CORPSE_TIER_H
#define __EQEMU_TESTS_CORPSE_TIER_H

#include "cppunit/cpptest.h"

#include "item_tier_fixture.h"

#include "../common/item_instance.h"
#include "../common/item_tier.h"
#include "../common/loot.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>

class CorpseTierTest : public Test::Suite {
	typedef void (CorpseTierTest::*TestFunction)(void);
public:
	CorpseTierTest() {
		TEST_ADD(CorpseTierTest::LootItemLayoutTest);
		TEST_ADD(CorpseTierTest::LootItemZeroInitTest);
		TEST_ADD(CorpseTierTest::LootItemTierRoundTripTest);
		TEST_ADD(CorpseTierTest::DuplicateItemIdsTest);
		TEST_ADD(CorpseTierTest::UnknownTierFallbackTest);
		TEST_ADD(CorpseTierTest::CorpseSaveLoadCycleTest);
		TEST_ADD(CorpseTierTest::NormalBagWithTieredChildrenTest);
		TEST_ADD(CorpseTierTest::BagChildrenDecisionTest);
		TEST_ADD(CorpseTierTest::StackableTierPreservationTest);
		TEST_ADD(CorpseTierTest::StackingMergeGuardTest);
	}

	~CorpseTierTest() {
	}

private:
	// Same stand-in as ItemTierTest::MakeBaseItem: the live shared-memory
	// definition of item 5500 (name "Short Sword of the Ykesha", damage 8,
	// delay 24). Shared fixture (tests/item_tier_fixture.h).
	static EQ::ItemData MakeBaseItem()
	{
		return ItemTierFixture::MakeSwordBase();
	}

	// The seeded fixture catalog, built through the production Build.
	// ReconstructMirror consults it exactly like the runtime catalog.
	static const EQ::ItemTierCatalog& FixtureCatalog()
	{
		static const std::unique_ptr<EQ::ItemTierCatalog> catalog = ItemTierFixture::MakeSeedCatalogChecked();
		return *catalog;
	}

	// Mirror of the SharedDatabase::ReconstructItem decision branches, built
	// from the same primitives as production: the catalog's HasDefinition
	// gate plus the production EvaluateItemTier (base-definition copy + tier
	// byte on the instance). Returns nullptr only when the item definition is
	// null, exactly like the shared helper — that is the "refuse a partial
	// bag" signal for PutLootInInventory. The DB-backed function itself is
	// covered by the manual acceptance tests.
	static EQ::ItemInstance* ReconstructMirror(const EQ::ItemData* item, int8 charges, uint8 stored_tier, const EQ::ItemTierCatalog& catalog)
	{
		if (!item) {
			return nullptr;
		}
		if (stored_tier == static_cast<uint8>(EQ::ItemTier::Normal)) {
			return new EQ::ItemInstance(item, charges, static_cast<uint8>(EQ::ItemTier::Normal));
		}
		if (catalog.HasDefinition(item->ID, stored_tier)) {
			// Same as CreateTieredItem: evaluate from the pristine base
			// definition into a fresh copy (production evaluator), so the
			// base is never modified and stats never accumulate.
			EQ::ItemData variant;
			std::string error;
			if (EQ::EvaluateItemTier(catalog, *item, stored_tier, variant, error)) {
				return new EQ::ItemInstance(&variant, charges, stored_tier);
			}
		}
		// Unknown or unappliable tier: base stats, tier byte preserved verbatim.
		return new EQ::ItemInstance(item, charges, stored_tier);
	}

	// Stand-in stackable definition: ItemClassCommon + MaxCharges > 0 +
	// ItemTypeArrow satisfies ItemData::IsStackable() (common/item_data.cpp).
	// The merge logic matches on ID equality, so the ID value is a stand-in.
	static EQ::ItemData MakeStackableBaseItem()
	{
		EQ::ItemData item{};
		item.ID = 1348;
		std::snprintf(item.Name, sizeof(item.Name), "%s", "test stackable");
		item.ItemClass = EQ::item::ItemClassCommon;
		item.ItemType = EQ::item::ItemTypeArrow;
		item.MaxCharges = 20; // any value > 0 makes the definition stackable
		return item;
	}

	// Mirror of the guarded stackable-merge condition in zone/inventory.cpp:
	// TryStacking (:782/:803/:818) and GetStackSlot (:858/:874/:885) merge
	// into a partial same-ID stack only when the destination is not full and
	// the raw tiers match; the tradeskill (:1296) and item-return (:2128 /
	// :2158) variants apply the same tier equality. The tier comparison is
	// the finding-#3 guard: without it a tiered stackable merges into a
	// differently-tiered stack, MoveItemCharges leaves the destination at its
	// own tier, and the looted item's stored tier is erased when
	// LootCorpseItem deletes the corpse rows.
	static bool StackingMergeAllowed(const EQ::ItemInstance* stack, const EQ::ItemInstance* incoming)
	{
		return stack && incoming &&
			stack->GetItem()->ID == incoming->GetItem()->ID &&
			stack->GetCharges() < EQMAC_STACKSIZE &&
			stack->GetItemTier() == incoming->GetItemTier();
	}

	void LootItemLayoutTest()
	{
		// The tier field must fit the struct's trailing padding: the corpse
		// buffer layout (CharacterCorpseEntry items[]) and every memcpy-based
		// save/load path depend on this size and on trivial copyability.
		static_assert(std::is_trivially_copyable<LootItem>::value, "LootItem must remain trivially copyable");
		static_assert(sizeof(LootItem) == 16, "LootItem must stay 16 bytes (item_tier fills trailing padding)");
		static_assert(offsetof(LootItem, item_tier) == 15, "item_tier must sit at the last byte of the struct");

		TEST_ASSERT(sizeof(LootItem) == 16);
		TEST_ASSERT(std::is_trivially_copyable<LootItem>::value);
	}

	void LootItemZeroInitTest()
	{
		// Ordinary producers must yield tier 0 (Normal) deterministically.
		// zone/loot.cpp uses `new LootItem{}`; Corpse::AddItem memsets first.
		LootItem aggregate{};
		TEST_ASSERT(aggregate.item_id == 0);
		TEST_ASSERT(aggregate.equip_slot == 0);
		TEST_ASSERT(aggregate.charges == 0);
		TEST_ASSERT(aggregate.item_tier == 0);

		LootItem memzeroed{};
		memset(&memzeroed, 0, sizeof(LootItem));
		TEST_ASSERT(memzeroed.item_tier == 0);

		// A raw (non-zero-initialized) LootItem must not accidentally carry a
		// tier: both producer patterns above are the only paths, and both
		// zero the field. Simulate the buffer the corpse code memcpys from.
		char buffer[sizeof(LootItem)];
		memset(buffer, 0, sizeof(buffer));
		LootItem* from_buffer = reinterpret_cast<LootItem*>(buffer);
		TEST_ASSERT(from_buffer->item_tier == 0);
	}

	void LootItemTierRoundTripTest()
	{
		// Mixed tiers (0/1/2 plus the raw unknown value 255) must survive the
		// memcpy round trip used by Corpse::Save and LoadCharacterCorpseEntity.
		const uint8 tiers[] = { 0, 1, 2, 255 };
		for (uint8 tier : tiers) {
			LootItem item{};
			item.item_id = 5500;
			item.equip_slot = 0;
			item.charges = 1;
			item.item_tier = tier;

			char buffer[sizeof(LootItem)];
			memcpy(buffer, &item, sizeof(LootItem));
			LootItem* restored = reinterpret_cast<LootItem*>(buffer);

			// Raw uint8 preserved verbatim, including unknown values.
			TEST_ASSERT(restored->item_tier == tier);
			TEST_ASSERT(restored->item_id == 5500);
		}
	}

	void DuplicateItemIdsTest()
	{
		// Acceptance-condition model: a character dies carrying multiple
		// copies of 5500. Each corpse entry keeps its own item_id, equip
		// slot and tier independently through the buffer round trip, so every
		// copy can be reconstructed with its own tier exactly once.
		LootItem entries[3]{};
		for (int i = 0; i < 3; i++) {
			entries[i].item_id = 5500;
			entries[i].equip_slot = static_cast<int16>(i);
			entries[i].charges = 1;
			entries[i].item_tier = static_cast<uint8>(i); // Normal, Heroic, Legendary
		}

		char buffer[sizeof(entries)];
		memcpy(buffer, entries, sizeof(entries));
		LootItem* restored = reinterpret_cast<LootItem*>(buffer);

		for (int i = 0; i < 3; i++) {
			TEST_ASSERT(restored[i].item_id == 5500);
			TEST_ASSERT(restored[i].equip_slot == i);
			TEST_ASSERT(restored[i].item_tier == static_cast<uint8>(i));
		}

		// Each copy reconstructs independently: same base definition, stored
		// tier decides the variant.
		const EQ::ItemData base = MakeBaseItem();
		const uint8 expected_damage[3] = { 8, 10, 12 };
		for (int i = 0; i < 3; i++) {
			EQ::ItemInstance* inst = ReconstructMirror(&base, 1, restored[i].item_tier, FixtureCatalog());
			TEST_ASSERT(inst != nullptr);
			if (inst) {
				TEST_ASSERT(inst->GetItem()->Damage == expected_damage[i]);
				TEST_ASSERT(inst->GetItemTier() == static_cast<uint8>(i));
				delete inst;
			}
		}
	}

	void UnknownTierFallbackTest()
	{
		// Unknown tier values must not resolve to a definition, must keep the
		// base stats, and must preserve the raw tier byte verbatim (Phase 2A
		// logging/behavior contract, extended to corpse entries).
		const EQ::ItemData base = MakeBaseItem();

		for (uint8 unknown : { static_cast<uint8>(3), static_cast<uint8>(255) }) {
			TEST_ASSERT(!FixtureCatalog().HasDefinition(5500, unknown));

			EQ::ItemInstance* inst = ReconstructMirror(&base, 1, unknown, FixtureCatalog());
			TEST_ASSERT(inst != nullptr);
			if (inst) {
				// Base stats, not tiered stats.
				TEST_ASSERT(inst->GetItem()->Damage == 8);
				TEST_ASSERT(inst->GetItem()->Delay == 24);
				// Raw tier byte preserved, never normalized to Normal.
				TEST_ASSERT(inst->GetItemTier() == unknown);
				delete inst;
			}
		}

		// Known tiers still resolve to tiered variants through the mirror.
		EQ::ItemInstance* heroic = ReconstructMirror(&base, 1, static_cast<uint8>(EQ::ItemTier::Heroic), FixtureCatalog());
		TEST_ASSERT(heroic != nullptr);
		if (heroic) {
			TEST_ASSERT(heroic->GetItem()->Damage == 10);
			TEST_ASSERT_EQUALS(std::strcmp(heroic->GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
			delete heroic;
		}
	}

	void CorpseSaveLoadCycleTest()
	{
		// Repeated corpse save/load cycles: each reconstruction starts from
		// the pristine base definition and applies the stored tier to a fresh
		// copy, so stats must never accumulate across cycles (rezone, backup
		// copy, restoration) and the base definition stays 8/24.
		const EQ::ItemData base = MakeBaseItem();

		for (int cycle = 0; cycle < 5; ++cycle) {
			// Simulate a corpse entry: tier stored as raw uint8.
			LootItem entry{};
			entry.item_id = 5500;
			entry.equip_slot = 0;
			entry.charges = 1;
			entry.item_tier = static_cast<uint8>(EQ::ItemTier::Heroic);

			// Buffer round trip (Corpse::Save -> LoadCharacterCorpseEntity).
			char buffer[sizeof(LootItem)];
			memcpy(buffer, &entry, sizeof(LootItem));
			LootItem* restored = reinterpret_cast<LootItem*>(buffer);

			EQ::ItemInstance* inst = ReconstructMirror(&base, restored->charges, restored->item_tier, FixtureCatalog());
			TEST_ASSERT(inst != nullptr);
			if (inst) {
				// Heroic 5500 must always be damage 10 regardless of cycle.
				TEST_ASSERT_EQUALS(std::strcmp(inst->GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
				TEST_ASSERT(inst->GetItem()->Damage == 10);
				TEST_ASSERT(inst->GetItem()->Delay == 24);
				TEST_ASSERT(inst->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
				delete inst;
			}
		}

		// The base definition itself is untouched by every cycle.
		TEST_ASSERT_EQUALS(std::strcmp(base.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT(base.Damage == 8);
		TEST_ASSERT(base.Delay == 24);
	}

	void NormalBagWithTieredChildrenTest()
	{
		// A normal corpse bag entry (tier 0) whose children carry their own
		// tiers: the bag itself stays on the legacy Normal path, while each
		// child reconstructs with its own stored tier and charges (the
		// PutLootInInventory child handling, modeled entry by entry).
		const EQ::ItemData bag_base{};
		EQ::ItemData bag_data = bag_base;
		bag_data.ID = 68296; // stand-in bag item id
		std::snprintf(bag_data.Name, sizeof(bag_data.Name), "%s", "test bag");
		bag_data.ItemClass = EQ::item::ItemClassBag;

		// Corpse entries: the bag (Normal) plus two tiered children.
		LootItem bag_entry{};
		bag_entry.item_id = bag_data.ID;
		bag_entry.equip_slot = 0;
		bag_entry.item_tier = static_cast<uint8>(EQ::ItemTier::Normal);

		LootItem child_a{}; // Legendary
		child_a.item_id = 5500;
		child_a.equip_slot = 1;
		child_a.charges = 1;
		child_a.item_tier = static_cast<uint8>(EQ::ItemTier::Legendary);

		LootItem child_b{}; // Heroic
		child_b.item_id = 5500;
		child_b.equip_slot = 2;
		child_b.charges = 1;
		child_b.item_tier = static_cast<uint8>(EQ::ItemTier::Heroic);

		// Buffer round trip preserves each entry's own tier.
		const LootItem entries[3] = { bag_entry, child_a, child_b };
		char buffer[sizeof(entries)];
		memcpy(buffer, entries, sizeof(entries));
		const LootItem* restored = reinterpret_cast<const LootItem*>(buffer);

		TEST_ASSERT(restored[0].item_tier == 0);
		TEST_ASSERT(restored[1].item_tier == static_cast<uint8>(EQ::ItemTier::Legendary));
		TEST_ASSERT(restored[2].item_tier == static_cast<uint8>(EQ::ItemTier::Heroic));

		// The bag reconstructs through the legacy Normal path; each child
		// reconstructs with its own tier (same item id, different tiers).
		EQ::ItemInstance* bag = ReconstructMirror(&bag_data, 0, restored[0].item_tier, FixtureCatalog());
		TEST_ASSERT(bag != nullptr);
		if (bag) {
			TEST_ASSERT(bag->GetItemTier() == 0);
			delete bag;
		}

		const EQ::ItemData sword_base = MakeBaseItem();
		EQ::ItemData legendary_data;
		std::string legendary_error;
		TEST_ASSERT(EQ::EvaluateItemTier(FixtureCatalog(), sword_base, static_cast<uint8>(EQ::ItemTier::Legendary), legendary_data, legendary_error));

		EQ::ItemInstance* child_a_inst = ReconstructMirror(&sword_base, restored[1].charges, restored[1].item_tier, FixtureCatalog());
		EQ::ItemInstance* child_b_inst = ReconstructMirror(&sword_base, restored[2].charges, restored[2].item_tier, FixtureCatalog());
		TEST_ASSERT(child_a_inst != nullptr && child_b_inst != nullptr);
		if (child_a_inst && child_b_inst) {
			TEST_ASSERT(child_a_inst->GetItem()->Damage == 12);
			TEST_ASSERT(child_a_inst->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Legendary));
			TEST_ASSERT(child_b_inst->GetItem()->Damage == 10);
			TEST_ASSERT(child_b_inst->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		}

		// The children live inside the bag instance with their tiers intact:
		// the child must carry the tiered variant definition (like the real
		// CreateTieredItem path), not the raw base with only a tier byte.
		EQ::ItemInstance bag_with_children(&bag_data, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		bag_with_children.PutItem(0, EQ::ItemInstance(&legendary_data, 1, static_cast<uint8>(EQ::ItemTier::Legendary)));
		EQ::ItemInstance* copied = bag_with_children.Clone();
		TEST_ASSERT(copied != nullptr);
		if (copied) {
			EQ::ItemInstance* copied_child = copied->GetItem(0);
			TEST_ASSERT(copied_child != nullptr);
			if (copied_child) {
				TEST_ASSERT(copied_child->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Legendary));
				TEST_ASSERT(copied_child->GetItem()->Damage == 12);
			}
			delete copied;
		}

		delete child_a_inst;
		delete child_b_inst;
	}

	void BagChildrenDecisionTest()
	{
		// PutLootInInventory reconstructs every bag child BEFORE inserting
		// the parent. The decision logic: a child with a definition always
		// reconstructs (known tier -> tiered stats, unknown tier -> base
		// stats + verbatim tier), so only a missing definition can abort the
		// whole placement (nothing inserted, corpse rows kept for retry).
		const EQ::ItemData base = MakeBaseItem();

		// Known-tier child: tiered stats.
		EQ::ItemInstance* known = ReconstructMirror(&base, 1, static_cast<uint8>(EQ::ItemTier::Legendary), FixtureCatalog());
		TEST_ASSERT(known != nullptr);
		if (known) {
			TEST_ASSERT(known->GetItem()->Damage == 12);
			delete known;
		}

		// Unknown-tier child: still reconstructs (base stats + verbatim tier),
		// so it must NOT trigger the partial-bag abort.
		EQ::ItemInstance* unknown = ReconstructMirror(&base, 1, static_cast<uint8>(255), FixtureCatalog());
		TEST_ASSERT(unknown != nullptr);
		if (unknown) {
			TEST_ASSERT(unknown->GetItem()->Damage == 8);
			TEST_ASSERT(unknown->GetItemTier() == 255);
			delete unknown;
		}

		// Missing child definition: the only abort condition. The mirror
		// returns nullptr, which PutLootInInventory turns into "refuse the
		// whole bag, insert nothing".
		TEST_ASSERT(ReconstructMirror(nullptr, 1, static_cast<uint8>(EQ::ItemTier::Heroic), FixtureCatalog()) == nullptr);
	}

	void StackableTierPreservationTest()
	{
		// The guard's precondition: a stackable corpse entry reconstructs
		// with its raw stored tier and charges intact, so the merge
		// conditions have a tier byte to compare. Unknown tiers (255) keep
		// base stats and the verbatim byte (Phase 2A contract) — exactly the
		// finding-#3 scenario: a tier-255 stackable on a corpse.
		const EQ::ItemData stackable_base = MakeStackableBaseItem();
		TEST_ASSERT(stackable_base.IsStackable());

		const int8 charges = 7;
		for (uint8 tier : { static_cast<uint8>(0), static_cast<uint8>(1),
				static_cast<uint8>(2), static_cast<uint8>(255) }) {
			EQ::ItemInstance* inst = ReconstructMirror(&stackable_base, charges, tier, FixtureCatalog());
			TEST_ASSERT(inst != nullptr);
			if (inst) {
				TEST_ASSERT(inst->IsStackable());
				TEST_ASSERT(inst->GetItemTier() == tier);
				TEST_ASSERT(inst->GetCharges() == charges);
				delete inst;
			}
		}

		// The base definition is untouched by reconstruction.
		TEST_ASSERT(stackable_base.IsStackable());
		TEST_ASSERT(stackable_base.MaxCharges == 20);
	}

	void StackingMergeGuardTest()
	{
		// Finding #3: auto-loot stacking merged by item ID alone, so a
		// tiered stackable (e.g. corpse tier 255) merged into a Normal stack
		// and the destination kept tier 0 — the looted item's raw tier was
		// erased when the corpse row was deleted. The guard requires raw
		// tier equality before merging.
		const EQ::ItemData stackable_base = MakeStackableBaseItem();

		// The finding's exact scenario: a Normal stack (tier 0, partial) plus
		// a tier-255 loot stackable. Before the guard this merged (same ID,
		// destination not full); with the guard it must not.
		EQ::ItemInstance normal_stack(&stackable_base, 10, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance loot_255(&stackable_base, 5, static_cast<uint8>(255));
		TEST_ASSERT(!StackingMergeAllowed(&normal_stack, &loot_255));
		// A rejected merge leaves the looted instance untouched: its raw
		// tier and charges survive, and it is placed on its own instead.
		TEST_ASSERT(loot_255.GetItemTier() == 255);
		TEST_ASSERT(loot_255.GetCharges() == 5);

		// Same-tier stacks still merge: behavior for equal raw tiers is
		// unchanged, and the destination keeps its own (equal) tier.
		EQ::ItemInstance heroic_stack(&stackable_base, 10, static_cast<uint8>(EQ::ItemTier::Heroic));
		EQ::ItemInstance heroic_loot(&stackable_base, 5, static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(StackingMergeAllowed(&heroic_stack, &heroic_loot));

		// Decision table: every cross-tier pair is rejected and every
		// same-tier pair is allowed (Normal/Heroic/Legendary plus 255).
		const uint8 tiers[] = { 0, 1, 2, 255 };
		for (uint8 a : tiers) {
			for (uint8 b : tiers) {
				EQ::ItemInstance stack_a(&stackable_base, 1, a);
				EQ::ItemInstance stack_b(&stackable_base, 1, b);
				TEST_ASSERT(StackingMergeAllowed(&stack_a, &stack_b) == (a == b));
			}
		}

		// The pre-existing capacity condition is unchanged: a full
		// destination stack (charges == EQMAC_STACKSIZE) is not a merge
		// target even when the tiers match.
		EQ::ItemInstance full_stack(&stackable_base, EQMAC_STACKSIZE, static_cast<uint8>(EQ::ItemTier::Normal));
		EQ::ItemInstance loot_normal(&stackable_base, 5, static_cast<uint8>(EQ::ItemTier::Normal));
		TEST_ASSERT(!StackingMergeAllowed(&full_stack, &loot_normal));
	}
};

#endif // __EQEMU_TESTS_CORPSE_TIER_H