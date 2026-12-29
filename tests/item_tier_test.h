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
// HEROIC_PHASE3: unit coverage for the database-driven item tier catalog
// (common/item_tier.h / common/item_tier.cpp).
//
// The suite exercises the production Build/EvaluateItemTier paths directly --
// the catalog is the single source of truth for names, scaling and overrides,
// so no mirror of the calculation is needed. Fixtures and seed rows live in
// item_tier_fixture.h (they mirror the live base definitions and the seed
// configuration of
// utils/sql/git/required/2026_12_28_item_tier_config.sql).
//
// cppunit pitfall (see the eqemu-server-development skill): TEST_ASSERT_
// EQUALS(expected, got) streams uint8 fields as characters (garbled failure
// messages); numeric fields use TEST_ASSERT(x == y), string fields use
// TEST_ASSERT_EQUALS(std::strcmp(...), 0), following the Phase 2A/2B
// convention in tests/item_tier_test.h and tests/corpse_tier_test.h.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_TEST_H
#define __EQEMU_TESTS_ITEM_TIER_TEST_H

#include "cppunit/cpptest.h"

#include "item_tier_fixture.h"

#include "../common/item_instance.h"
#include "../common/item_tier.h"
#include "../common/seperator.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

class ItemTierTest : public Test::Suite {
	typedef void (ItemTierTest::*TestFunction)(void);
public:
	ItemTierTest() {
		TEST_ADD(ItemTierTest::SeedResultsTest);
		TEST_ADD(ItemTierTest::PositiveHalfRoundingTest);
		TEST_ADD(ItemTierTest::ZeroAndNegativeInheritanceTest);
		TEST_ADD(ItemTierTest::ExplicitZeroOverrideTest);
		TEST_ADD(ItemTierTest::SignedUnsignedBoundsTest);
		TEST_ADD(ItemTierTest::UnknownStatTest);
		TEST_ADD(ItemTierTest::BadGroupAndTierTest);
		TEST_ADD(ItemTierTest::DuplicatePrefixTest);
		TEST_ADD(ItemTierTest::NameLengthBoundaryTest);
		TEST_ADD(ItemTierTest::AbsentEnrollmentTest);
		TEST_ADD(ItemTierTest::DisabledGrantTest);
		TEST_ADD(ItemTierTest::UnknownStoredTierTest);
		TEST_ADD(ItemTierTest::RepeatedReconstructionTest);
		TEST_ADD(ItemTierTest::BaseIntegrityTest);
		TEST_ADD(ItemTierTest::ConfigOnlyEnrollmentTest);
		TEST_ADD(ItemTierTest::FingerprintTest);
		TEST_ADD(ItemTierTest::LinkNameResolutionTest);
		TEST_ADD(ItemTierTest::NormalEvaluationIsNoopTest);
		TEST_ADD(ItemTierTest::InstancePlumbingTest);
		TEST_ADD(ItemTierTest::GroupDamageModifierWeaponOnlyTest);
		TEST_ADD(ItemTierTest::EnrollableItemIdParsingTest);
		TEST_ADD(ItemTierTest::TierprobeQuotedArgumentTest);
	}

	~ItemTierTest() {
	}

private:
	// The seeded fixture catalog (production Build over fixture rows). Built
	// once per binary; MakeSeedCatalogChecked aborts loudly if the fixture is
	// ever broken, so assertions here can never silently weaken.
	static const EQ::ItemTierCatalog& SeedCatalog()
	{
		static const std::unique_ptr<EQ::ItemTierCatalog> catalog = ItemTierFixture::MakeSeedCatalogChecked();
		return *catalog;
	}

	// Convenience: evaluate one tier of one fixture item against the seed
	// catalog. Returns false on rejection (callers assert which).

	void SeedResultsTest()
	{
		// The acceptance values pinned by HEROIC_PHASE3.md, reproduced exactly:
		// 5500 damage 8/10/12, delay 24 everywhere; 4309 AC 17/21/26, HP
		// 30/45/60; 3151 AC 20/25/30, AStr 4/5/7 (Legendary override raises
		// the scaled 6 to 7 -- precedence demonstrated).
		// 5500 Short Sword of the Ykesha.
		EQ::ItemData normal, heroic, legendary;
		std::string error;
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeSwordBase(), 0, normal, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeSwordBase(), 1, heroic, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeSwordBase(), 2, legendary, error));

		TEST_ASSERT(normal.Damage == 8);
		TEST_ASSERT(heroic.Damage == 10);
		TEST_ASSERT(legendary.Damage == 12);
		// Delay is inherited unchanged at every tier.
		TEST_ASSERT(normal.Delay == 24);
		TEST_ASSERT(heroic.Delay == 24);
		TEST_ASSERT(legendary.Delay == 24);
		// Generated names (prefix + base name, from item_tiers.name_prefix).
		TEST_ASSERT_EQUALS(std::strcmp(normal.Name, "Short Sword of the Ykesha"), 0);
		TEST_ASSERT_EQUALS(std::strcmp(heroic.Name, "Heroic Short Sword of the Ykesha"), 0);
		TEST_ASSERT_EQUALS(std::strcmp(legendary.Name, "Legendary Short Sword of the Ykesha"), 0);
		// Untouched fields carry over by value.
		TEST_ASSERT(heroic.ItemType == EQ::item::ItemType1HSlash);
		TEST_ASSERT(heroic.MaxCharges == -1);

		// 4309 Mithril Breastplate: AC 17 -> 21 -> 26, HP 30 -> 45 -> 60.
		EQ::ItemData mithril_normal, mithril_heroic, mithril_legendary;
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeMithrilBreastplateBase(), 0, mithril_normal, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeMithrilBreastplateBase(), 1, mithril_heroic, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeMithrilBreastplateBase(), 2, mithril_legendary, error));
		TEST_ASSERT(mithril_normal.AC == 17);
		TEST_ASSERT(mithril_heroic.AC == 21);
		TEST_ASSERT(mithril_legendary.AC == 26);
		TEST_ASSERT(mithril_normal.HP == 30);
		TEST_ASSERT(mithril_heroic.HP == 45);
		TEST_ASSERT(mithril_legendary.HP == 60);
		// Untouched inherited stat.
		TEST_ASSERT(mithril_heroic.AAgi == 15);
		TEST_ASSERT(mithril_legendary.AAgi == 15);
		TEST_ASSERT_EQUALS(std::strcmp(mithril_heroic.Name, "Heroic Mithril Breastplate"), 0);
		TEST_ASSERT_EQUALS(std::strcmp(mithril_legendary.Name, "Legendary Mithril Breastplate"), 0);

		// 3151 Breastplate of Ro: AC 20 -> 25 -> 30, AStr 4 -> 5 -> 7.
		EQ::ItemData ro_normal, ro_heroic, ro_legendary;
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeBreastplateOfRoBase(), 0, ro_normal, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeBreastplateOfRoBase(), 1, ro_heroic, error));
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeBreastplateOfRoBase(), 2, ro_legendary, error));
		TEST_ASSERT(ro_normal.AC == 20);
		TEST_ASSERT(ro_heroic.AC == 25);
		TEST_ASSERT(ro_legendary.AC == 30);
		TEST_ASSERT(ro_normal.AStr == 4);
		TEST_ASSERT(ro_heroic.AStr == 5);   // 4 * 12500 = 5 exactly
		TEST_ASSERT(ro_legendary.AStr == 7); // scaled 6 raised to 7 by the override
		TEST_ASSERT_EQUALS(std::strcmp(ro_heroic.Name, "Heroic Breastplate of Ro"), 0);
		TEST_ASSERT_EQUALS(std::strcmp(ro_legendary.Name, "Legendary Breastplate of Ro"), 0);
	}

	void PositiveHalfRoundingTest()
	{
		// Deterministic scaling: positive base * bp, round half away from
		// zero, computed in int64. Cases: 2.5 -> 3, 4.5 -> 5, 3.75 -> 4,
		// 1.25 -> 1, 1.5 -> 2.
		auto items = ItemTierFixture::MakeBaseItems();

		EQ::ItemData armor{};
		armor.ID = 7001;
		std::snprintf(armor.Name, sizeof(armor.Name), "%s", "Test Plate");
		armor.AC = 2;
		armor.HP = 3;
		armor.ItemClass = EQ::item::ItemClassCommon;
		armor.ItemType = EQ::item::ItemTypeArmor;
		armor.MaxCharges = 0;
		armor.Slots = 131072;
		items[7001] = armor;

		EQ::ItemData sword_a{};
		sword_a.ID = 7002;
		std::snprintf(sword_a.Name, sizeof(sword_a.Name), "%s", "Test Blade A");
		sword_a.Damage = 3;
		sword_a.ItemClass = EQ::item::ItemClassCommon;
		sword_a.ItemType = EQ::item::ItemType1HBlunt;
		sword_a.MaxCharges = -1;
		sword_a.Slots = 24576;
		items[7002] = sword_a;

		EQ::ItemData sword_b{};
		sword_b.ID = 7003;
		std::snprintf(sword_b.Name, sizeof(sword_b.Name), "%s", "Test Blade B");
		sword_b.Damage = 1;
		sword_b.ItemClass = EQ::item::ItemClassCommon;
		sword_b.ItemType = EQ::item::ItemType1HBlunt;
		sword_b.MaxCharges = -1;
		sword_b.Slots = 24576;
		items[7003] = sword_b;

		// The seed rows already cover armor/1/AC=12500, armor/1/HP=15000 and
		// weapon/1/Damage=12500, weapon/2/Damage=15000 -- no new modifier
		// rows needed, but the custom items must be enrolled.
		std::vector<EQ::ItemTierModifierRow> modifiers = ItemTierFixture::SeedModifiers();
		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7001, "armor", true });
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7002, "weapon", true });
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7003, "weapon", true });

		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			eligibility,
			modifiers,
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog != nullptr);
		if (!catalog) {
			return;
		}

		EQ::ItemData out;
		// AC 2 * 12500 = 2.5 -> 3 (half up).
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, armor, 1, out, error));
		TEST_ASSERT(out.AC == 3);
		// HP 3 * 15000 = 4.5 -> 5 (half up).
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, armor, 1, out, error));
		TEST_ASSERT(out.HP == 5);
		// Damage 3 * 12500 = 3.75 -> 4.
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, sword_a, 1, out, error));
		TEST_ASSERT(out.Damage == 4);
		// Damage 3 * 15000 = 4.5 -> 5.
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, sword_a, 2, out, error));
		TEST_ASSERT(out.Damage == 5);
		// Damage 1 * 12500 = 1.25 -> 1.
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, sword_b, 1, out, error));
		TEST_ASSERT(out.Damage == 1);
		// Damage 1 * 15000 = 1.5 -> 2.
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, sword_b, 2, out, error));
		TEST_ASSERT(out.Damage == 2);
	}

	void ZeroAndNegativeInheritanceTest()
	{
		// Zero and negative bases are inherited unchanged: only positive
		// values scale (spec: scaling never produces negative damage or
		// silently flips signs).
		auto items = ItemTierFixture::MakeBaseItems();

		EQ::ItemData armor{};
		armor.ID = 7004;
		std::snprintf(armor.Name, sizeof(armor.Name), "%s", "Test Null Plate");
		armor.AC = 0;
		armor.HP = 0;
		armor.Mana = 0;
		armor.AStr = -5;
		armor.ItemClass = EQ::item::ItemClassCommon;
		armor.ItemType = EQ::item::ItemTypeArmor;
		armor.MaxCharges = 0;
		armor.Slots = 131072;
		items[7004] = armor;

		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog != nullptr);
		if (!catalog) {
			return;
		}

		// Enroll it so the armor modifiers apply.
		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7004, "armor", true });
		std::string error2;
		auto catalog2 = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			eligibility,
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error2);
		TEST_ASSERT(catalog2 != nullptr);
		if (!catalog2) {
			return;
		}

		EQ::ItemData out;
		for (uint8 tier : { static_cast<uint8>(1), static_cast<uint8>(2) }) {
			TEST_ASSERT(EQ::EvaluateItemTier(*catalog2, armor, tier, out, error2));
			// Zero bases stay zero even with modifiers defined.
			TEST_ASSERT(out.AC == 0);
			TEST_ASSERT(out.HP == 0);
			// Mana has no modifier row at all: inherited as-is.
			TEST_ASSERT(out.Mana == 0);
			// Negative base inherited unchanged (not scaled toward zero,
			// not flipped positive).
			TEST_ASSERT(out.AStr == -5);
		}
	}

	void ExplicitZeroOverrideTest()
	{
		// Overrides are exact signed final values applied after scaling, and
		// an explicit zero must work: it clears a scaled stat and fills a
		// previously zero one.
		auto items = ItemTierFixture::MakeBaseItems();

		std::vector<EQ::ItemTierOverrideRow> overrides = ItemTierFixture::SeedOverrides();
		overrides.push_back(EQ::ItemTierOverrideRow{ 4309, 1, "HP", 0 });     // scaled 45 -> explicit 0
		overrides.push_back(EQ::ItemTierOverrideRow{ 4309, 1, "Mana", 25 });  // base 0, no modifier -> 25
		overrides.push_back(EQ::ItemTierOverrideRow{ 4309, 2, "AStr", -10 }); // signed negative override

		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			overrides,
			items,
			error);
		TEST_ASSERT(catalog != nullptr);
		if (!catalog) {
			return;
		}

		EQ::ItemData out;
		const EQ::ItemData mithril = ItemTierFixture::MakeMithrilBreastplateBase();

		// Heroic: HP scaled to 45, overridden to 0; Mana 0 -> 25.
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, mithril, 1, out, error));
		TEST_ASSERT(out.HP == 0);
		TEST_ASSERT(out.Mana == 25);
		// Untouched stat still scales.
		TEST_ASSERT(out.AC == 21);

		// Legendary: AStr override -10 (base 0, scaled 0).
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, mithril, 2, out, error));
		TEST_ASSERT(out.AStr == -10);
		TEST_ASSERT(out.AC == 26);

		// Heroic HP stays untouched at tier 2 (override is per tier).
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, mithril, 2, out, error));
		TEST_ASSERT(out.HP == 60);
	}

	void SignedUnsignedBoundsTest()
	{
		// Range checks apply to modified values only. The fixed stat map
		// bounds: Damage [1, 255] (uint8, positive), int8 stats [-128, 127],
		// int16 stats [-32768, 32767].
		auto items = ItemTierFixture::MakeBaseItems();
		EQ::ItemData weapon{};
		weapon.ID = 8001;
		std::snprintf(weapon.Name, sizeof(weapon.Name), "%s", "Test Bound Blade");
		weapon.Damage = 8;
		weapon.ItemClass = EQ::item::ItemClassCommon;
		weapon.ItemType = EQ::item::ItemType1HSlash;
		weapon.MaxCharges = -1;
		weapon.Slots = 24576;
		items[8001] = weapon;

		EQ::ItemData armor{};
		armor.ID = 8002;
		std::snprintf(armor.Name, sizeof(armor.Name), "%s", "Test Bound Plate");
		armor.AC = 10;
		armor.ItemClass = EQ::item::ItemClassCommon;
		armor.ItemType = EQ::item::ItemTypeArmor;
		armor.MaxCharges = 0;
		armor.Slots = 131072;
		items[8002] = armor;

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 8001, "weapon", true });
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 8002, "armor", true });

		// Accepted boundary values.
		const std::vector<EQ::ItemTierOverrideRow> accepted = {
			EQ::ItemTierOverrideRow{ 8001, 1, "Damage", 255 },
			EQ::ItemTierOverrideRow{ 8001, 2, "Damage", 1 },
			EQ::ItemTierOverrideRow{ 8002, 1, "AStr", 127 },
			EQ::ItemTierOverrideRow{ 8002, 1, "ASta", -128 },
			EQ::ItemTierOverrideRow{ 8002, 2, "AC", 32767 },
			EQ::ItemTierOverrideRow{ 8002, 2, "HP", -32768 },
			EQ::ItemTierOverrideRow{ 8002, 1, "Mana", 32767 },
		};
		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(), accepted, items, error);
		TEST_ASSERT(catalog != nullptr);

		// Rejected out-of-range values: one per case, each must fail Build.
		const std::vector<EQ::ItemTierOverrideRow> rejected = {
			EQ::ItemTierOverrideRow{ 8001, 1, "Damage", 256 },
			EQ::ItemTierOverrideRow{ 8001, 1, "Damage", 0 },   // weapons must stay positive
			EQ::ItemTierOverrideRow{ 8002, 1, "AStr", 128 },
			EQ::ItemTierOverrideRow{ 8002, 1, "ASta", -129 },
			EQ::ItemTierOverrideRow{ 8002, 2, "AC", 32768 },
			EQ::ItemTierOverrideRow{ 8002, 2, "HP", -32769 },
		};
		for (const auto& row : rejected) {
			std::string reject_error;
			auto bad = ItemTierFixture::MakeCatalog(
				ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
				std::vector<EQ::ItemTierOverrideRow>{ row }, items, reject_error);
			TEST_ASSERT(bad == nullptr);
			TEST_ASSERT(reject_error.find("out of range") != std::string::npos ||
					  reject_error.find("range") != std::string::npos);
		}
	}

	void UnknownStatTest()
	{
		// Stat names are case-sensitive and must be in the fixed map.
		auto items = ItemTierFixture::MakeBaseItems();

		// Unknown modifier stat.
		std::vector<EQ::ItemTierModifierRow> bad_modifiers = ItemTierFixture::SeedModifiers();
		bad_modifiers.push_back(EQ::ItemTierModifierRow{ "weapon", 1, "Strength", 12500 });
		std::string error;
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			bad_modifiers, ItemTierFixture::SeedOverrides(), items, error) == nullptr);

		// Lowercase "damage" is NOT Damage (case-sensitive).
		std::vector<EQ::ItemTierModifierRow> lower_modifiers = ItemTierFixture::SeedModifiers();
		lower_modifiers.push_back(EQ::ItemTierModifierRow{ "weapon", 2, "damage", 15000 });
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			lower_modifiers, ItemTierFixture::SeedOverrides(), items, error) == nullptr);

		// Unknown override stat (case-sensitive; "AC2" is not in the map).
		std::vector<EQ::ItemTierOverrideRow> bad_overrides = ItemTierFixture::SeedOverrides();
		bad_overrides.push_back(EQ::ItemTierOverrideRow{ 5500, 1, "AC2", 5 });
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), bad_overrides, items, error) == nullptr);

		// Empty override stat.
		std::vector<EQ::ItemTierOverrideRow> empty_overrides = ItemTierFixture::SeedOverrides();
		empty_overrides.push_back(EQ::ItemTierOverrideRow{ 5500, 1, "", 5 });
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), empty_overrides, items, error) == nullptr);

		// Damage override on an armor item: incompatible field/group.
		std::vector<EQ::ItemTierOverrideRow> wrong_group = ItemTierFixture::SeedOverrides();
		wrong_group.push_back(EQ::ItemTierOverrideRow{ 4309, 1, "Damage", 5 });
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), wrong_group, items, error) == nullptr);
	}

	void BadGroupAndTierTest()
	{
		// Group/tier/prefix validation at Build time (the DB columns cannot
		// express everything; the catalog rejects what SQL would accept).
		auto items = ItemTierFixture::MakeBaseItems();

		struct Case {
			const char* what;
			std::vector<EQ::ItemTierModifierRow> modifiers;
			std::vector<EQ::ItemTierOverrideRow> overrides;
			std::vector<EQ::ItemTierRow> tiers;
		};

		std::vector<Case> cases = {
			// Empty group.
			{ "empty group", { EQ::ItemTierModifierRow{ "", 1, "Damage", 12500 } }, {}, {} },
			// Trailing/leading space in group.
			{ "trailing space group", { EQ::ItemTierModifierRow{ "weapon ", 1, "Damage", 12500 } }, {}, {} },
			{ "leading space group", { EQ::ItemTierModifierRow{ " weapon", 1, "Damage", 12500 } }, {}, {} },
			// Control character in group.
			{ "control char group", { EQ::ItemTierModifierRow{ "we\tpon", 1, "Damage", 12500 } }, {}, {} },
			// Group longer than 32 characters.
			{ "long group", { EQ::ItemTierModifierRow{ "abcdefghijklmnopqrstuvwxyz0123456789", 1, "Damage", 12500 } }, {}, {} },
			// Modifier tier 0 / 3.
			{ "modifier tier 0", { EQ::ItemTierModifierRow{ "weapon", 0, "Damage", 12500 } }, {}, {} },
			{ "modifier tier 3", { EQ::ItemTierModifierRow{ "weapon", 3, "Damage", 12500 } }, {}, {} },
			// Negative multiplier.
			{ "negative bp", { EQ::ItemTierModifierRow{ "weapon", 1, "Damage", -100 } }, {}, {} },
			// Empty prefix / prefix with control char / trailing space.
			{ "empty prefix", {}, {}, { EQ::ItemTierRow{ 1, "", true }, EQ::ItemTierRow{ 2, "Legendary", true } } },
			{ "control prefix", {}, {}, { EQ::ItemTierRow{ 1, "He\nroic", true }, EQ::ItemTierRow{ 2, "Legendary", true } } },
			{ "space prefix", {}, {}, { EQ::ItemTierRow{ 1, "Heroic ", true }, EQ::ItemTierRow{ 2, "Legendary", true } } },
		};

		for (const auto& c : cases) {
			std::vector<EQ::ItemTierRow> tiers = c.tiers.empty() ? ItemTierFixture::SeedTiers() : c.tiers;
			std::vector<EQ::ItemTierModifierRow> modifiers = c.modifiers.empty() ? ItemTierFixture::SeedModifiers() : c.modifiers;
			std::vector<EQ::ItemTierOverrideRow> overrides = c.overrides.empty() ? ItemTierFixture::SeedOverrides() : c.overrides;
			std::string error;
			auto catalog = ItemTierFixture::MakeCatalog(tiers, ItemTierFixture::SeedEligibility(), modifiers, overrides, items, error);
			TEST_ASSERT(catalog == nullptr);
			TEST_ASSERT(!error.empty());
		}
	}

	void DuplicatePrefixTest()
	{
		// Two tiers sharing a prefix would generate identical names for every
		// enrolled item: rejected at Build (the SQL PK also prevents it).
		auto items = ItemTierFixture::MakeBaseItems();
		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			std::vector<EQ::ItemTierRow>{
				EQ::ItemTierRow{ 1, "Heroic", true },
				EQ::ItemTierRow{ 2, "Heroic", true },
			},
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog == nullptr);
		TEST_ASSERT(error.find("prefix") != std::string::npos);

		// Duplicate tier id is also rejected.
		std::string error2;
		auto catalog2 = ItemTierFixture::MakeCatalog(
			std::vector<EQ::ItemTierRow>{
				EQ::ItemTierRow{ 1, "Heroic", true },
				EQ::ItemTierRow{ 1, "Legendary", true },
			},
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error2);
		TEST_ASSERT(catalog2 == nullptr);
	}

	void NameLengthBoundaryTest()
	{
		// Generated name = "<prefix> <base name>", must fit the 63-byte
		// client limit. The longest seeded prefix is "Legendary " (10 chars
		// with its space): a 53-char base name generates exactly 63 bytes
		// (accepted), a 54-char base name generates 64 (rejected).
		auto items = ItemTierFixture::MakeBaseItems();

		EQ::ItemData long_item{};
		long_item.ID = 7100;
		const std::string name_53(53, 'x');
		std::snprintf(long_item.Name, sizeof(long_item.Name), "%s", name_53.c_str());
		long_item.Damage = 5;
		long_item.ItemClass = EQ::item::ItemClassCommon;
		long_item.ItemType = EQ::item::ItemType1HSlash;
		long_item.MaxCharges = -1;
		long_item.Slots = 24576;
		items[7100] = long_item;

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7100, "weapon", true });

		std::string error;
		auto ok = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), items, error);
		TEST_ASSERT(ok != nullptr);
		if (ok) {
			std::string heroic_name;
			TEST_ASSERT(ok->TryGetTierName(7100, 1, heroic_name));
			TEST_ASSERT(heroic_name.size() == 60); // "Heroic " (7) + 53
			std::string legendary_name;
			TEST_ASSERT(ok->TryGetTierName(7100, 2, legendary_name));
			TEST_ASSERT(legendary_name.size() == 63); // "Legendary " (10) + 53, exact limit
		}

		// 54-char base name: the Legendary generated name would be 64 bytes
		// -> rejected at Build.
		EQ::ItemData too_long = long_item;
		too_long.ID = 7101;
		const std::string name_54(54, 'y');
		std::snprintf(too_long.Name, sizeof(too_long.Name), "%s", name_54.c_str());
		items[7101] = too_long;
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7101, "weapon", true });

		std::string error2;
		auto bad = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), items, error2);
		TEST_ASSERT(bad == nullptr);
		TEST_ASSERT(error2.find("name") != std::string::npos || error2.find("length") != std::string::npos);
	}

	void AbsentEnrollmentTest()
	{
		// Eligibility for an item with no base definition is rejected at
		// Build; unenrolled items never resolve tiers at runtime.
		auto items = ItemTierFixture::MakeBaseItems();

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 9999, "weapon", true }); // no base definition
		std::string error;
		TEST_ASSERT(ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), items, error) == nullptr);

		// Runtime: unenrolled id has no definition and cannot resolve.
		const auto& catalog = SeedCatalog();
		TEST_ASSERT(!catalog.IsEnrolled(9999));
		TEST_ASSERT(!catalog.HasDefinition(9999, 1));
		TEST_ASSERT(!catalog.HasDefinition(9999, 2));
		TEST_ASSERT(!catalog.AllowsNewGrant(9999, 1));

		// Enrolled item, undefined tier: rejected.
		EQ::ItemData out;
		std::string eval_error;
		TEST_ASSERT(!EQ::EvaluateItemTier(catalog, ItemTierFixture::MakeSwordBase(), 3, out, eval_error));
		TEST_ASSERT(!EQ::EvaluateItemTier(catalog, ItemTierFixture::MakeSwordBase(), 255, out, eval_error));

		// Name resolution for an unenrolled id fails even for a valid name.
		uint8 resolved = 0;
		TEST_ASSERT(!catalog.ResolveTierByName(9999, "Heroic Short Sword of the Ykesha", 32, resolved));
	}

	void DisabledGrantTest()
	{
		// Grant flags gate NEW grants only: HasDefinition stays true and the
		// catalog still resolves names/stats for existing copies.
		auto items = ItemTierFixture::MakeBaseItems();

		// Tier-level grant off.
		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			std::vector<EQ::ItemTierRow>{
				EQ::ItemTierRow{ 1, "Heroic", false },
				EQ::ItemTierRow{ 2, "Legendary", true },
			},
			ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog != nullptr);
		if (catalog) {
			TEST_ASSERT(!catalog->AllowsNewGrant(5500, 1));
			TEST_ASSERT(catalog->AllowsNewGrant(5500, 2));
			// Definition still resolves (existing copies unaffected).
			TEST_ASSERT(catalog->HasDefinition(5500, 1));
			EQ::ItemData out;
			TEST_ASSERT(EQ::EvaluateItemTier(*catalog, ItemTierFixture::MakeSwordBase(), 1, out, error));
			TEST_ASSERT(out.Damage == 10);
		}

		// Item-level grant off (tier grants on).
		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		for (auto& row : eligibility) {
			if (row.item_id == 4309) {
				row.allow_new_grants = false;
			}
		}
		std::string error2;
		auto catalog2 = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), items, error2);
		TEST_ASSERT(catalog2 != nullptr);
		if (catalog2) {
			TEST_ASSERT(!catalog2->AllowsNewGrant(4309, 1));
			TEST_ASSERT(!catalog2->AllowsNewGrant(4309, 2));
			TEST_ASSERT(catalog2->AllowsNewGrant(5500, 1));
			// Reconstruction path still works for existing copies.
			TEST_ASSERT(catalog2->HasDefinition(4309, 1));
			EQ::ItemData out;
			TEST_ASSERT(EQ::EvaluateItemTier(*catalog2, ItemTierFixture::MakeMithrilBreastplateBase(), 1, out, error2));
			TEST_ASSERT(out.AC == 21);
		}
	}

	void UnknownStoredTierTest()
	{
		// Raw stored tiers outside the configured set never resolve: they keep
		// base stats and the byte is preserved verbatim (Phase 2A contract,
		// now catalog-driven). The instance-level preservation is covered by
		// tests/corpse_tier_test.h.
		const auto& catalog = SeedCatalog();
		for (uint8 unknown : { static_cast<uint8>(3), static_cast<uint8>(255) }) {
			TEST_ASSERT(!catalog.HasDefinition(5500, unknown));
			TEST_ASSERT(catalog.IsEnrolled(5500)); // enrolled, just not this tier

			EQ::ItemData out;
			std::string error;
			TEST_ASSERT(!EQ::EvaluateItemTier(catalog, ItemTierFixture::MakeSwordBase(), unknown, out, error));
			TEST_ASSERT(!error.empty());

			// Name resolution for unknown tiers fails.
			std::string name;
			TEST_ASSERT(!catalog.TryGetTierName(5500, unknown, name));
		}
	}

	void RepeatedReconstructionTest()
	{
		// Every evaluation starts from the pristine base definition and
		// produces the same result: stats never accumulate across cycles
		// (rezone, corpse recovery, restoration).
		const EQ::ItemData sword = ItemTierFixture::MakeSwordBase();
		const EQ::ItemData mithril = ItemTierFixture::MakeMithrilBreastplateBase();
		const EQ::ItemData ro = ItemTierFixture::MakeBreastplateOfRoBase();

		for (int cycle = 0; cycle < 5; ++cycle) {
			EQ::ItemData out;
			std::string error;
			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), sword, 1, out, error));
			TEST_ASSERT(out.Damage == 10);
			TEST_ASSERT(out.Delay == 24);
			TEST_ASSERT_EQUALS(std::strcmp(out.Name, "Heroic Short Sword of the Ykesha"), 0);

			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), mithril, 2, out, error));
			TEST_ASSERT(out.AC == 26);
			TEST_ASSERT(out.HP == 60);

			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ro, 2, out, error));
			TEST_ASSERT(out.AC == 30);
			TEST_ASSERT(out.AStr == 7);
		}

		// The base definitions themselves are untouched by every cycle.
		const EQ::ItemData sword2 = ItemTierFixture::MakeSwordBase();
		TEST_ASSERT(sword2.Damage == 8);
		TEST_ASSERT(sword2.Delay == 24);
		TEST_ASSERT_EQUALS(std::strcmp(sword2.Name, "Short Sword of the Ykesha"), 0);
	}

	void BaseIntegrityTest()
	{
		// The base ItemData is never modified by evaluation (by-value copy
		// only): snapshot the whole struct before and after.
		EQ::ItemData sword = ItemTierFixture::MakeSwordBase();
		EQ::ItemData mithril = ItemTierFixture::MakeMithrilBreastplateBase();
		EQ::ItemData ro = ItemTierFixture::MakeBreastplateOfRoBase();

		EQ::ItemData sword_snapshot = sword;
		EQ::ItemData mithril_snapshot = mithril;
		EQ::ItemData ro_snapshot = ro;

		EQ::ItemData out;
		std::string error;
		for (uint8 tier : { static_cast<uint8>(1), static_cast<uint8>(2) }) {
			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), sword, tier, out, error));
			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), mithril, tier, out, error));
			TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ro, tier, out, error));
		}

		TEST_ASSERT(std::memcmp(&sword, &sword_snapshot, sizeof(sword)) == 0);
		TEST_ASSERT(std::memcmp(&mithril, &mithril_snapshot, sizeof(mithril)) == 0);
		TEST_ASSERT(std::memcmp(&ro, &ro_snapshot, sizeof(ro)) == 0);
	}

	void ConfigOnlyEnrollmentTest()
	{
		// Enrollment of another eligible item is configuration-only: new rows
		// in item_tier_eligibility (+ existing tier/modifier rows) make an
		// item tier-capable with no code change. 9001: Damage 5 -> Heroic 6
		// (5 * 12500 = 6.25 -> 6), Legendary 8 (5 * 15000 = 7.5 -> 8).
		auto items = ItemTierFixture::MakeBaseItems();

		EQ::ItemData blade{};
		blade.ID = 9001;
		std::snprintf(blade.Name, sizeof(blade.Name), "%s", "Test Config Blade");
		blade.Damage = 5;
		blade.ItemClass = EQ::item::ItemClassCommon;
		blade.ItemType = EQ::item::ItemType1HSlash;
		blade.MaxCharges = -1;
		blade.Slots = 24576;
		items[9001] = blade;

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 9001, "weapon", true });

		std::string error;
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), eligibility, ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), items, error);
		TEST_ASSERT(catalog != nullptr);
		if (!catalog) {
			return;
		}

		TEST_ASSERT(catalog->IsEnrolled(9001));
		EQ::ItemData out;
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, blade, 1, out, error));
		TEST_ASSERT(out.Damage == 6);
		TEST_ASSERT_EQUALS(std::strcmp(out.Name, "Heroic Test Config Blade"), 0);
		TEST_ASSERT(EQ::EvaluateItemTier(*catalog, blade, 2, out, error));
		TEST_ASSERT(out.Damage == 8);
		TEST_ASSERT_EQUALS(std::strcmp(out.Name, "Legendary Test Config Blade"), 0);
	}

	void FingerprintTest()
	{
		// The fingerprint is a stable, config-derived digest (CRC32 over the
		// canonical row serialization): identical config -> identical
		// fingerprint; any change -> different fingerprint. Operators compare
		// world/zone fingerprints after a coordinated restart.
		const std::string seed_fingerprint = SeedCatalog().Fingerprint();
		TEST_ASSERT(!seed_fingerprint.empty());

		// Rebuilding from the same rows yields the same fingerprint.
		std::string error;
		auto rebuilt = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), ItemTierFixture::SeedOverrides(),
			ItemTierFixture::MakeBaseItems(), error);
		TEST_ASSERT(rebuilt != nullptr);
		if (rebuilt) {
			TEST_ASSERT_EQUALS(std::strcmp(rebuilt->Fingerprint().c_str(), seed_fingerprint.c_str()), 0);
		}

		// Changed override value -> different fingerprint.
		std::vector<EQ::ItemTierOverrideRow> changed_overrides = ItemTierFixture::SeedOverrides();
		changed_overrides[0].final_value = 8; // 3151 Legendary AStr 7 -> 8
		auto changed = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), changed_overrides,
			ItemTierFixture::MakeBaseItems(), error);
		TEST_ASSERT(changed != nullptr);
		if (changed) {
			TEST_ASSERT(std::strcmp(changed->Fingerprint().c_str(), seed_fingerprint.c_str()) != 0);
		}

		// Changed modifier bp -> different fingerprint.
		std::vector<EQ::ItemTierModifierRow> changed_modifiers = ItemTierFixture::SeedModifiers();
		changed_modifiers[0].multiplier_bp = 13000;
		auto changed2 = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(), ItemTierFixture::SeedEligibility(),
			changed_modifiers, ItemTierFixture::SeedOverrides(),
			ItemTierFixture::MakeBaseItems(), error);
		TEST_ASSERT(changed2 != nullptr);
		if (changed2) {
			TEST_ASSERT(std::strcmp(changed2->Fingerprint().c_str(), seed_fingerprint.c_str()) != 0);
		}

		// Changed grant flag -> different fingerprint.
		std::vector<EQ::ItemTierRow> changed_tiers = ItemTierFixture::SeedTiers();
		changed_tiers[0].allow_new_grants = false;
		auto changed3 = ItemTierFixture::MakeCatalog(
			changed_tiers, ItemTierFixture::SeedEligibility(),
			ItemTierFixture::SeedModifiers(), ItemTierFixture::SeedOverrides(),
			ItemTierFixture::MakeBaseItems(), error);
		TEST_ASSERT(changed3 != nullptr);
		if (changed3) {
			TEST_ASSERT(std::strcmp(changed3->Fingerprint().c_str(), seed_fingerprint.c_str()) != 0);
		}
	}

	void LinkNameResolutionTest()
	{
		// Tier name resolution for link inspection: exact, full-length match
		// against the configured names of one item id. Display-only: a match
		// never grants anything by itself.
		const auto& catalog = SeedCatalog();
		const std::string heroic = "Heroic Short Sword of the Ykesha";
		const std::string legendary = "Legendary Short Sword of the Ykesha";

		uint8 resolved = 0;
		TEST_ASSERT(catalog.ResolveTierByName(5500, heroic.c_str(), heroic.size(), resolved));
		TEST_ASSERT(resolved == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(catalog.ResolveTierByName(5500, legendary.c_str(), legendary.size(), resolved));
		TEST_ASSERT(resolved == static_cast<uint8>(EQ::ItemTier::Legendary));

		// Truncated prefix: no match (full-length comparison).
		const std::string truncated = "Heroic Short Sword";
		TEST_ASSERT(!catalog.ResolveTierByName(5500, truncated.c_str(), truncated.size(), resolved));

		// Trailing padding: no match.
		const std::string padded = heroic + "   ";
		TEST_ASSERT(!catalog.ResolveTierByName(5500, padded.c_str(), padded.size(), resolved));

		// Leading padding: no match.
		const std::string lead = " " + heroic;
		TEST_ASSERT(!catalog.ResolveTierByName(5500, lead.c_str(), lead.size(), resolved));

		// Wrong item id: the same name is not a tier of 4309.
		TEST_ASSERT(!catalog.ResolveTierByName(4309, heroic.c_str(), heroic.size(), resolved));

		// Base name is not a tier name.
		TEST_ASSERT(!catalog.ResolveTierByName(5500, "Short Sword of the Ykesha", 25, resolved));

		// Empty name: no match.
		TEST_ASSERT(!catalog.ResolveTierByName(5500, "", 0, resolved));

		// Null name pointer: no match, no crash.
		TEST_ASSERT(!catalog.ResolveTierByName(5500, nullptr, 0, resolved));
	}

	void NormalEvaluationIsNoopTest()
	{
		// Tier 0 (Normal) is the legacy path: an exact copy of the base.
		EQ::ItemData out;
		std::string error;
		const EQ::ItemData sword = ItemTierFixture::MakeSwordBase();
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), sword, 0, out, error));
		TEST_ASSERT(std::memcmp(&out, &sword, sizeof(out)) == 0);
		TEST_ASSERT(out.Damage == 8);
		TEST_ASSERT(out.Delay == 24);
		TEST_ASSERT_EQUALS(std::strcmp(out.Name, "Short Sword of the Ykesha"), 0);
	}

	void InstancePlumbingTest()
	{
		// ItemInstance plumbing (Phase 2A contract, now fed by the production
		// evaluator): tier is fixed at construction, copies/clones carry the
		// tiered data and the tier byte, and the default is Normal.
		EQ::ItemData heroic_data;
		std::string error;
		TEST_ASSERT(EQ::EvaluateItemTier(SeedCatalog(), ItemTierFixture::MakeSwordBase(), 1, heroic_data, error));

		// Default construction: Normal tier, base data.
		EQ::ItemInstance default_inst;
		TEST_ASSERT(default_inst.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Normal));

		// Tiered data copied by value: the instance owns the variant.
		EQ::ItemInstance heroic(&heroic_data, 1, static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(heroic.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(heroic.GetItem()->Damage == 10);
		TEST_ASSERT(heroic.GetItem()->Delay == 24);
		TEST_ASSERT_EQUALS(std::strcmp(heroic.GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);

		// Copy construction carries the tier and the tiered data.
		EQ::ItemInstance copied(heroic);
		TEST_ASSERT(copied.GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
		TEST_ASSERT(copied.GetItem()->Damage == 10);

		// Clone carries both (inventory/corpse duplication path).
		std::unique_ptr<EQ::ItemInstance> cloned(heroic.Clone());
		TEST_ASSERT(cloned != nullptr);
		if (cloned) {
			TEST_ASSERT(cloned->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
			TEST_ASSERT(cloned->GetItem()->Damage == 10);
			TEST_ASSERT_EQUALS(std::strcmp(cloned->GetItem()->Name, "Heroic Short Sword of the Ykesha"), 0);
		}

		// Container clone: bag children keep their tiers (Phase 2A/2B path).
		EQ::ItemData bag_data{};
		bag_data.ID = 68296;
		std::snprintf(bag_data.Name, sizeof(bag_data.Name), "%s", "test bag");
		bag_data.ItemClass = EQ::item::ItemClassBag;
		EQ::ItemInstance bag(&bag_data, 0, static_cast<uint8>(EQ::ItemTier::Normal));
		bag.PutItem(0, EQ::ItemInstance(&heroic_data, 1, static_cast<uint8>(EQ::ItemTier::Heroic)));
		std::unique_ptr<EQ::ItemInstance> bag_clone(bag.Clone());
		TEST_ASSERT(bag_clone != nullptr);
		if (bag_clone) {
			EQ::ItemInstance* child = bag_clone->GetItem(0);
			TEST_ASSERT(child != nullptr);
			if (child) {
				TEST_ASSERT(child->GetItemTier() == static_cast<uint8>(EQ::ItemTier::Heroic));
				TEST_ASSERT(child->GetItem()->Damage == 10);
			}
		}
	}

	// Review finding 2: a group's stat modifiers apply to every item
	// enrolled in that group, so the weapon-only Damage rule must be
	// enforced on the group path too -- not just on per-item overrides.
	// Without the check, armor enrolled under "weapon" would silently have
	// its (positive) base Damage scaled, or silently skip scaling when the
	// base Damage is zero.
	void GroupDamageModifierWeaponOnlyTest()
	{
		auto items = ItemTierFixture::MakeBaseItems();

		// Armor with a positive base Damage (the reviewer's exact case).
		EQ::ItemData plated{};
		plated.ID = 7101;
		std::snprintf(plated.Name, sizeof(plated.Name), "%s", "Test Plated Armor");
		plated.Damage = 10;
		plated.AC = 5;
		plated.ItemClass = EQ::item::ItemClassCommon;
		plated.ItemType = EQ::item::ItemTypeArmor;
		plated.MaxCharges = 0;
		plated.Slots = 131072;
		items[7101] = plated;

		// A weapon for the reverse (accepted) case.
		EQ::ItemData blade{};
		blade.ID = 7102;
		std::snprintf(blade.Name, sizeof(blade.Name), "%s", "Test Blade");
		blade.Damage = 4;
		blade.ItemClass = EQ::item::ItemClassCommon;
		blade.ItemType = EQ::item::ItemType1HBlunt;
		blade.MaxCharges = -1;
		blade.Slots = 24576;
		items[7102] = blade;

		std::string error;

		// Armor enrolled under the weapon group (which carries Damage
		// multipliers) must be rejected by Build.
		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 7101, "weapon", true });
		auto catalog = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			eligibility,
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog == nullptr);
		TEST_ASSERT(error.find("Damage") != std::string::npos);
		TEST_ASSERT(error.find("weapon") != std::string::npos);

		// A weapon under the armor group is fine: the armor group has no
		// Damage multiplier, and AC/HP/AStr apply to weapons harmlessly.
		std::vector<EQ::ItemTierEligibilityRow> eligibility2 = ItemTierFixture::SeedEligibility();
		eligibility2.push_back(EQ::ItemTierEligibilityRow{ 7102, "armor", true });
		auto catalog2 = ItemTierFixture::MakeCatalog(
			ItemTierFixture::SeedTiers(),
			eligibility2,
			ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(),
			items,
			error);
		TEST_ASSERT(catalog2 != nullptr);
		if (catalog2) {
			// The weapon still evaluates correctly under its own group
			// semantics; the armor-group enrollment simply adds no Damage
			// scaling. (Sanity: the seeded sword keeps its 10/12 values.)
			EQ::ItemData out;
			TEST_ASSERT(EQ::EvaluateItemTier(*catalog2, ItemTierFixture::MakeSwordBase(), 1, out, error));
			TEST_ASSERT(out.Damage == 10);
		}
	}

	// Review finding 3: the tierprobe item-id argument must be a complete
	// positive integer within the enrollable range before any narrowing.
	// Strings::ToUnsignedInt narrows std::stoul to uint32, so a token like
	// "4294971605" (== 2^32 + 4309) would wrap to 4309 -- a real enrolled
	// item -- and summon that instead of the intended (invalid) id.
	void EnrollableItemIdParsingTest()
	{
		uint32 id = 0;
		std::string error;

		// Accepted: complete positive integers within the enrollable range.
		TEST_ASSERT(EQ::ParseEnrollableItemId("1", id, error));
		TEST_ASSERT(id == 1);
		TEST_ASSERT(EQ::ParseEnrollableItemId("5500", id, error));
		TEST_ASSERT(id == 5500);
		TEST_ASSERT(EQ::ParseEnrollableItemId("32767", id, error));
		TEST_ASSERT(id == 32767);
		TEST_ASSERT(EQ::ParseEnrollableItemId("05500", id, error)); // leading zeros: value-based
		TEST_ASSERT(id == 5500);

		// Rejected: empty, sign, decimal point, zero, out of range.
		TEST_ASSERT(!EQ::ParseEnrollableItemId("", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("-5", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("+5", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("1.5", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("0", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("32768", id, error));
		TEST_ASSERT(!EQ::ParseEnrollableItemId("99999", id, error));

		// The exact wrap cases from the review: 4294971605 == 2^32 + 4309
		// and 4294967296 == 2^32 (wraps to 0). Both must be rejected as
		// out of range, never narrowed to a valid id.
		TEST_ASSERT(!EQ::ParseEnrollableItemId("4294971605", id, error));
		TEST_ASSERT(error.find("range") != std::string::npos);
		TEST_ASSERT(!EQ::ParseEnrollableItemId("4294967296", id, error));
		TEST_ASSERT(error.find("range") != std::string::npos);

		// Parser-level range check: leading zeros must not bypass the range
		// check -- 96 zeros + "43091" is 43091 > 32767 and must be rejected,
		// not narrowed. (The tierprobe command separately rejects any argument
		// that reached Seperator's 100-char truncation boundary, so it never
		// hands the parser a truncated view of a longer token.)
		TEST_ASSERT(!EQ::ParseEnrollableItemId(std::string(96, '0') + "43091", id, error));
		TEST_ASSERT(error.find("range") != std::string::npos);
	}

	void TierprobeQuotedArgumentTest()
	{
		// Regression for the unterminated-quoted-argument finding: Seperator
		// runs with quote handling, so a quoted argument is a SINGLE parsed
		// token that keeps any internal space. The command validates that whole
		// parsed argument (arg[3]), so it must be rejected -- not split at the
		// space into a valid id. Mirrors the reviewer's reproduction.
		std::string probe_msg;
		probe_msg += "#summonitem tierprobe heroic ";
		probe_msg += '"';
		probe_msg += "4309 999";
		Seperator sep(probe_msg.c_str(), ' ', 10, 100, true);
		TEST_ASSERT(sep.argnum == 3);
		TEST_ASSERT(strcmp(sep.arg[3], "4309 999") == 0);

		uint32 id = 0;
		std::string error;
		TEST_ASSERT(!EQ::ParseEnrollableItemId(sep.arg[3], id, error));
	}
};

#endif // __EQEMU_TESTS_ITEM_TIER_TEST_H