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
// HEROIC_PHASE2A: automated tests for the persistent item tier system.
//
// These tests exercise the pure tier logic (common/item_tier.h) and the
// ItemInstance tier plumbing (constructors, copy constructor, Clone,
// container contents). They intentionally do not require a database; the
// database persistence round trip (character_inventory.item_tier through
// SharedDatabase::UpdateInventorySlot / GetInventory) is covered by the
// manual in-game acceptance tests, which need a live server and MySQL.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_H
#define __EQEMU_TESTS_ITEM_TIER_H

#include "cppunit/cpptest.h"

#include "../common/item_instance.h"
#include "../common/item_tier.h"

#include <cstdio>
#include <cstring>

class ItemTierTest : public Test::Suite {
	typedef void (ItemTierTest::*TestFunction)(void);
public:
	ItemTierTest() {
		TEST_ADD(ItemTierTest::NormalDefinitionTest);
		TEST_ADD(ItemTierTest::HeroicDefinitionTest);
		TEST_ADD(ItemTierTest::LegendaryDefinitionTest);
		TEST_ADD(ItemTierTest::UnknownTierTest);
		TEST_ADD(ItemTierTest::NameResolutionTest);
		TEST_ADD(ItemTierTest::ApplyTierTest);
		TEST_ADD(ItemTierTest::ApplyTierNormalIsNoopTest);
		TEST_ADD(ItemTierTest::InstanceDefaultTierTest);
		TEST_ADD(ItemTierTest::InstanceCopyTest);
		TEST_ADD(ItemTierTest::CloneTest);
		TEST_ADD(ItemTierTest::ReconstructionCycleTest);
		TEST_ADD(ItemTierTest::BaseDefinitionIntegrityTest);
		TEST_ADD(ItemTierTest::ContainerCloneTest);
	}

	~ItemTierTest() {
	}

private:
	// Stand-in for the live shared-memory definition of item 5500. Mirrors
	// the Phase 1/1.5 probe expectations: name "Short Sword of the Ykesha",
	// damage 8, delay 24.
	static EQ::ItemData MakeBaseItem()
	{
		EQ::ItemData item{};
		item.ID = 5500;
		std::snprintf(item.Name, sizeof(item.Name), "%s", "Short Sword of the Ykesha");
		item.Damage = 8;
		item.Delay = 24;
		item.ItemClass = EQ::item::ItemClassCommon;
		item.ItemType = EQ::item::ItemType1HSlash;
		item.MaxCharges = -1;
		return item;
	}

	void NormalDefinitionTest()
	{
		const EQ::ItemTierDefinition *def = EQ::FindItemTierDefinition(5500, EQ::ItemTier::Normal);
		TEST_ASSERT(def != nullptr);
		TEST_ASSERT(def->item_id == 5500);
		TEST_ASSERT(def->tier == EQ::ItemTier::Normal);
		TEST_ASSERT(std::strcmp(def->name, "Short Sword of the Ykesha") == 0);
		TEST_ASSERT(def->damage == 8);

		TEST_ASSERT_EQUALS(std::strcmp(EQ::ItemTierName(5500, EQ::ItemTier::Normal), "Short Sword of the Ykesha"), 0);
	}

	void HeroicDefinitionTest()
	{
		const EQ::ItemTierDefinition *def = EQ::FindItemTierDefinition(5500, EQ::ItemTier::Heroic);
		TEST_ASSERT(def != nullptr);
		TEST_ASSERT(std::strcmp(def->name, "Heroic Short Sword of the Ykesha") == 0);
		TEST_ASSERT(def->damage == 10);
	}

	void LegendaryDefinitionTest()
	{
		const EQ::ItemTierDefinition *def = EQ::FindItemTierDefinition(5500, EQ::ItemTier::Legendary);
		TEST_ASSERT(def != nullptr);
		TEST_ASSERT(std::strcmp(def->name, "Legendary Short Sword of the Ykesha") == 0);
		TEST_ASSERT(def->damage == 12);
	}

	void UnknownTierTest()
	{
		// Unsupported tier values must not resolve to any definition.
		TEST_ASSERT(EQ::FindItemTierDefinition(5500, static_cast<EQ::ItemTier>(3)) == nullptr);
		TEST_ASSERT(EQ::FindItemTierDefinition(5500, static_cast<EQ::ItemTier>(255)) == nullptr);

		// Items without tier definitions must not resolve.
		TEST_ASSERT(EQ::FindItemTierDefinition(5501, EQ::ItemTier::Heroic) == nullptr);
		TEST_ASSERT(EQ::ItemTierName(5501, EQ::ItemTier::Heroic) == nullptr);

		// Applying an unknown tier must fail and leave the variant untouched.
		EQ::ItemData variant = MakeBaseItem();
		TEST_ASSERT(!EQ::ApplyItemTier(variant, static_cast<EQ::ItemTier>(3)));
		TEST_ASSERT_EQUALS(std::strcmp(variant.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT(variant.Damage == 8);
	}

	void NameResolutionTest()
	{
		// Exact full-length match ("Heroic Short Sword of the Ykesha" = 32 chars).
		EQ::ItemTier resolved = EQ::ItemTier::Normal;
		const EQ::ItemTierDefinition *def = EQ::FindItemTierByName(5500, "Heroic Short Sword of the Ykesha", 32);
		TEST_ASSERT(def != nullptr);
		if (def) {
			resolved = def->tier;
		}
		TEST_ASSERT(resolved == EQ::ItemTier::Heroic);

		// A truncated or corrupted name must not match ("...YkesaXX" is 33 chars).
		def = EQ::FindItemTierByName(5500, "Legendary Short Sword of the YkesaXX", 33);
		TEST_ASSERT(def == nullptr);
		def = EQ::FindItemTierByName(5500, "Heroic Short Sword of the Ykes", 30);
		TEST_ASSERT(def == nullptr);

		// Bounded match without NUL termination: the explicit length decides.
		// "Legendary Short Sword of the Ykesha" is 35 chars; a buffer with
		// trailing garbage still matches when the length is exactly 35.
		char padded[64];
		std::snprintf(padded, sizeof(padded), "%sGARBAGE", "Legendary Short Sword of the Ykesha");
		def = EQ::FindItemTierByName(5500, padded, 35);
		TEST_ASSERT(def != nullptr);
		if (def) {
			resolved = def->tier;
		}
		TEST_ASSERT(resolved == EQ::ItemTier::Legendary);

		// Wrong item id never matches.
		TEST_ASSERT(EQ::FindItemTierByName(5501, "Heroic Short Sword of the Ykesha", 32) == nullptr);

		// Null / empty input is safe.
		TEST_ASSERT(EQ::FindItemTierByName(5500, nullptr, 0) == nullptr);
		TEST_ASSERT(EQ::FindItemTierByName(5500, "", 0) == nullptr);
	}

	void ApplyTierTest()
	{
		const EQ::ItemData base = MakeBaseItem();

		EQ::ItemData variant = base;
		TEST_ASSERT(EQ::ApplyItemTier(variant, EQ::ItemTier::Heroic));
		TEST_ASSERT_EQUALS(std::strcmp(variant.Name, "Heroic Short Sword of the Ykesha"), 0);
		TEST_ASSERT(variant.Damage == 10);
		// Delay and everything else are inherited from the base definition.
		TEST_ASSERT(variant.Delay == base.Delay);
		TEST_ASSERT(variant.ID == base.ID);
		TEST_ASSERT(variant.ItemClass == base.ItemClass);
		TEST_ASSERT(variant.MaxCharges == base.MaxCharges);

		// The base definition is never modified.
		TEST_ASSERT_EQUALS(std::strcmp(base.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT(base.Damage == 8);

		variant = base;
		TEST_ASSERT(EQ::ApplyItemTier(variant, EQ::ItemTier::Legendary));
		TEST_ASSERT_EQUALS(std::strcmp(variant.Name, "Legendary Short Sword of the Ykesha"), 0);
		TEST_ASSERT(variant.Damage == 12);
		TEST_ASSERT(variant.Delay == base.Delay);
	}

	void ApplyTierNormalIsNoopTest()
	{
		const EQ::ItemData base = MakeBaseItem();
		EQ::ItemData variant = base;
		TEST_ASSERT(EQ::ApplyItemTier(variant, EQ::ItemTier::Normal));
		TEST_ASSERT_EQUALS(std::strcmp(variant.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT(variant.Damage == 8);
	}

	void InstanceDefaultTierTest()
	{
		const EQ::ItemData base = MakeBaseItem();

		// Default-constructed instances are Normal.
		EQ::ItemInstance normal(&base);
		TEST_ASSERT(normal.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Normal));

		// Explicit tiers are stamped on the instance.
		EQ::ItemInstance heroic(&base, 1, static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(heroic.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));

		EQ::ItemInstance legendary(&base, 1, static_cast<uint8>(EQ::ItemTier::Legendary));
		TEST_ASSERT(legendary.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Legendary));

		// Unrecognized stored values round-trip verbatim (never normalized).
		EQ::ItemInstance weird(&base, 1, 7);
		TEST_ASSERT(weird.GetItemTier() == 7);
	}

	void InstanceCopyTest()
	{
		const EQ::ItemData base = MakeBaseItem();

		EQ::ItemData heroic_data = base;
		TEST_ASSERT(EQ::ApplyItemTier(heroic_data, EQ::ItemTier::Heroic));

		EQ::ItemInstance original(&heroic_data, 1, static_cast<uint8>(EQ::ItemTier::Heroic));
		EQ::ItemInstance copy(original);

		// Copy constructor preserves tier and effective definition.
		TEST_ASSERT(copy.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT_EQUALS(std::strcmp(copy.GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
		TEST_ASSERT(copy.GetItem()->Damage == 10);
		TEST_ASSERT(copy.GetItem()->Delay == 24);

		// Deep copy: the clone's ItemData is independent.
		TEST_ASSERT(copy.GetItem() != original.GetItem());
	}

	void CloneTest()
	{
		const EQ::ItemData base = MakeBaseItem();

		EQ::ItemData legendary_data = base;
		TEST_ASSERT(EQ::ApplyItemTier(legendary_data, EQ::ItemTier::Legendary));

		EQ::ItemInstance original(&legendary_data, 1, static_cast<uint8>(EQ::ItemTier::Legendary));
		EQ::ItemInstance *clone = original.Clone();
		TEST_ASSERT(clone != nullptr);

		// Clone operations preserve the tier (inventory movement/containers).
		TEST_ASSERT(clone->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Legendary));
		TEST_ASSERT_EQUALS(std::strcmp(clone->GetItem()->Name, "Legendary Short Sword of the Ykesha"), 0);
		TEST_ASSERT(clone->GetItem()->Damage == 12);
		TEST_ASSERT(clone->GetItem()->Delay == 24);

		delete clone;
	}

	void ReconstructionCycleTest()
	{
		// Simulate repeated load/reconstruction cycles: every cycle starts from
		// the pristine base definition and applies the tier override to a fresh
		// copy. The result must be identical every time (no accumulation).
		const EQ::ItemData base = MakeBaseItem();

		for (int cycle = 0; cycle < 5; ++cycle) {
			EQ::ItemData variant = base;
			TEST_ASSERT(EQ::ApplyItemTier(variant, EQ::ItemTier::Heroic));

			EQ::ItemInstance inst(&variant, 1, static_cast<uint8>(EQ::ItemTier::Heroic));

			// Heroic 5500 must always be damage 10 regardless of cycle count.
			TEST_ASSERT_EQUALS(std::strcmp(inst.GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
			TEST_ASSERT(inst.GetItem()->Damage == 10);
			TEST_ASSERT(inst.GetItem()->Delay == 24);
			TEST_ASSERT(inst.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		}

		// The base definition itself is untouched by all cycles.
		TEST_ASSERT_EQUALS(std::strcmp(base.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT(base.Damage == 8);
	}

	void BaseDefinitionIntegrityTest()
	{
		// Applying every tier to copies must never touch the base definition.
		const EQ::ItemData base = MakeBaseItem();
		char base_name[64];
		std::snprintf(base_name, sizeof(base_name), "%s", base.Name);
		const uint8 base_damage = base.Damage;
		const uint8 base_delay = base.Delay;

		for (uint8 tier = 0; tier <= 2; ++tier) {
			EQ::ItemData variant = base;
			EQ::ApplyItemTier(variant, static_cast<EQ::ItemTier>(tier));
		}

		TEST_ASSERT_EQUALS(std::strcmp(base.Name, base_name), 0);
		TEST_ASSERT(base.Damage == base_damage);
		TEST_ASSERT(base.Delay == base_delay);
	}

	void ContainerCloneTest()
	{
		// A bag holding a tiered item: copying the bag must deep-copy the
		// contents and preserve each child's tier (container operations).
		const EQ::ItemData bag_base{};
		EQ::ItemData bag_data = bag_base;
		bag_data.ID = 68296; // stand-in bag item id
		std::snprintf(bag_data.Name, sizeof(bag_data.Name), "%s", "test bag");
		bag_data.ItemClass = EQ::item::ItemClassBag;

		const EQ::ItemData sword_base = MakeBaseItem();
		EQ::ItemData heroic_data = sword_base;
		TEST_ASSERT(EQ::ApplyItemTier(heroic_data, EQ::ItemTier::Heroic));

		EQ::ItemInstance bag(&bag_data, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		bag.PutItem(0, EQ::ItemInstance(&heroic_data, 1, static_cast<uint8>(EQ::ItemTier::Heroic)));

		EQ::ItemInstance *bag_copy = bag.Clone();
		TEST_ASSERT(bag_copy != nullptr);

		EQ::ItemInstance *child = bag_copy->GetItem(0);
		TEST_ASSERT(child != nullptr);
		if (child) {
			TEST_ASSERT(child->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
			TEST_ASSERT_EQUALS(std::strcmp(child->GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
			TEST_ASSERT(child->GetItem()->Damage == 10);
		}

		// Original child unaffected by the copy.
		EQ::ItemInstance *original_child = bag.GetItem(0);
		TEST_ASSERT(original_child != nullptr);
		if (original_child) {
			TEST_ASSERT(original_child->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		}

		delete bag_copy;
	}
};

#endif // __EQEMU_TESTS_ITEM_TIER_H