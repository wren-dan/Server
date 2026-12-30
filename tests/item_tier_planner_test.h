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
// HEROIC_PHASE6: unit coverage for the read-only catalog planner
// (common/item_tier_planner.h / common/item_tier_planner.cpp).
//
// Everything runs offline against the Phase 3 fixtures plus synthetic items:
// classification buckets, batch validation with error isolation, rounding
// ties, no-op and regressive tiers, disabled grant flags, martial exclusion,
// long names, special-effect preservation, NPC-source deduplication, CSV
// formula-prefix escaping, stale-plan rejection, unchanged seed settings and
// export determinism. The production Build/EvaluateItemTier remain the only
// source of stat math and validation.
//
// cppunit pitfall (see tests/item_tier_test.h): numeric fields use
// TEST_ASSERT(x == y), never TEST_ASSERT_EQUALS, which streams uint8 as a
// character.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_PLANNER_TEST_H
#define __EQEMU_TESTS_ITEM_TIER_PLANNER_TEST_H

#include "cppunit/cpptest.h"

#include "item_tier_fixture.h"
#include "../common/item_tier_planner.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

// Synthetic equipment base with the masks the production Build requires
// (nonzero class/race masks, slots, normal quantity).
EQ::ItemData MakePlannerTestItem(uint32 id, const char* name, uint8 item_type, int16 ac = 0, int16 hp = 0, uint8 damage = 0, uint8 delay = 0)
{
	EQ::ItemData item{};
	item.ID = id;
	std::snprintf(item.Name, sizeof(item.Name), "%s", name);
	std::snprintf(item.Lore, sizeof(item.Lore), "%s", name);
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = item_type;
	item.MaxCharges = -1;
	item.Slots = 131072;
	item.AC = ac;
	item.HP = hp;
	item.Damage = damage;
	item.Delay = delay;
	item.Classes = 0xFFFFFFFF;
	item.Races = 0xFFFFFFFF;
	item.NoDrop = 255;
	return item;
}

struct PlannerTestContext {
	std::map<uint32, EQ::ItemData> items;
	EQ::ItemTierItemLookup lookup;

	PlannerTestContext()
	{
		items = ItemTierFixture::MakeBaseItems();
		lookup = [this](uint32 item_id) -> const EQ::ItemData* {
			auto it = items.find(item_id);
			return it != items.end() ? &it->second : nullptr;
		};
	}

	void Add(const EQ::ItemData& item) { items[item.ID] = item; }
};

} // anonymous namespace

class ItemTierPlannerTest : public Test::Suite {
	typedef void (ItemTierPlannerTest::*TestFunction)(void);
public:
	ItemTierPlannerTest() {
		TEST_ADD(ItemTierPlannerTest::ClassificationBucketsTest);
		TEST_ADD(ItemTierPlannerTest::RawStackableThreeTest);
		TEST_ADD(ItemTierPlannerTest::MartialExclusionTest);
		TEST_ADD(ItemTierPlannerTest::RoundingTieTest);
		TEST_ADD(ItemTierPlannerTest::NoopAndRegressiveTierTest);
		TEST_ADD(ItemTierPlannerTest::OverflowFieldLimitTest);
		TEST_ADD(ItemTierPlannerTest::BatchIsolationTest);
		TEST_ADD(ItemTierPlannerTest::DisabledGrantFlagTest);
		TEST_ADD(ItemTierPlannerTest::LongNameRejectionTest);
		TEST_ADD(ItemTierPlannerTest::SpecialEffectsPreservedTest);
		TEST_ADD(ItemTierPlannerTest::SourceDeduplicationTest);
		TEST_ADD(ItemTierPlannerTest::CsvFormulaEscapingTest);
		TEST_ADD(ItemTierPlannerTest::StalePlanRejectionTest);
		TEST_ADD(ItemTierPlannerTest::SeedSettingsUnchangedTest);
		TEST_ADD(ItemTierPlannerTest::SimulationExportRejectionTest);
		TEST_ADD(ItemTierPlannerTest::PlanGroupMismatchRejectionTest);
		TEST_ADD(ItemTierPlannerTest::EffectDigestChangeTest);
		TEST_ADD(ItemTierPlannerTest::ExportDeterminismTest);
		TEST_ADD(ItemTierPlannerTest::SimulationSeedValuesTest);
	}

	// --- classification -------------------------------------------------------

	void ClassificationBucketsTest() {
		PlannerTestContext ctx;
		// Fixture sword/armor are equipment-shaped; the fixture leaves the
		// class/race masks empty, so classification must flag them ambiguous.
		auto sword = ItemTierFixture::MakeSwordBase();
		TEST_ASSERT(EQ::ClassifyPlannerItem(sword).category == EQ::PlannerCategory::Excluded);
		sword.Classes = 0xFFFFFFFF;
		sword.Races = 0xFFFFFFFF;
		auto sword_cls = EQ::ClassifyPlannerItem(sword);
		TEST_ASSERT(sword_cls.category == EQ::PlannerCategory::Weapon);
		TEST_ASSERT(sword_cls.eligible == true);
		TEST_ASSERT(sword_cls.review.lore == false); // fixture sword has no lore marker

		auto armor = ItemTierFixture::MakeMithrilBreastplateBase();
		armor.Classes = 0xFFFFFFFF;
		armor.Races = 0xFFFFFFFF;
		auto armor_cls = EQ::ClassifyPlannerItem(armor);
		TEST_ASSERT(armor_cls.category == EQ::PlannerCategory::Armor);
		TEST_ASSERT(armor_cls.eligible == true);
		TEST_ASSERT(armor_cls.review.lore == true); // '*Mithril Breastplate'

		// GM/status restricted (name avoids GM-like tokens so GMFlag is the reason).
		auto gm = MakePlannerTestItem(20001, "Rest Blade", EQ::item::ItemType1HSlash, 0, 0, 8, 24);
		gm.GMFlag = 1;
		auto gm_cls = EQ::ClassifyPlannerItem(gm);
		TEST_ASSERT(gm_cls.category == EQ::PlannerCategory::Excluded);
		TEST_ASSERT(gm_cls.exclusion_reason.find("GM/status") != std::string::npos);

		// Empty class mask.
		auto ambiguous = MakePlannerTestItem(20002, "Blank Mask Armor", EQ::item::ItemTypeArmor, 5, 0);
		ambiguous.Classes = 0;
		auto ambiguous_cls = EQ::ClassifyPlannerItem(ambiguous);
		TEST_ASSERT(ambiguous_cls.category == EQ::PlannerCategory::Excluded);
		TEST_ASSERT(ambiguous_cls.exclusion_reason.find("class or race mask") != std::string::npos);

		// Weapon missing positive damage/delay.
		auto no_damage = MakePlannerTestItem(20003, "Harmless Blade", EQ::item::ItemType1HSlash, 0, 0, 0, 24);
		auto no_damage_cls = EQ::ClassifyPlannerItem(no_damage);
		TEST_ASSERT(no_damage_cls.category == EQ::PlannerCategory::Excluded);
		TEST_ASSERT(no_damage_cls.exclusion_reason.find("damage or delay") != std::string::npos);

		// Review flags: haste, special effects, no-drop, quest acquisition.
		auto flagged = MakePlannerTestItem(20004, "Flagged Ring", EQ::item::ItemTypeJewelry, 0, 0);
		flagged.SkillModValue = 15;
		flagged.Click.Effect = 1234;
		flagged.NoDrop = 0;
		flagged.QuestItemFlag = true;
		auto flagged_cls = EQ::ClassifyPlannerItem(flagged);
		TEST_ASSERT(flagged_cls.review.haste == true);
		TEST_ASSERT(flagged_cls.review.special_effects == true);
		TEST_ASSERT(flagged_cls.review.no_drop == true);
		TEST_ASSERT(flagged_cls.review.special_acquisition == true);

		// Non-equipment type (food) is excluded.
		auto food = MakePlannerTestItem(20005, "Bread Roll", EQ::item::ItemTypeFood);
		TEST_ASSERT(EQ::ClassifyPlannerItem(food).category == EQ::PlannerCategory::Excluded);
	}

	void RawStackableThreeTest() {
		// The live dump's raw Stackable_ 3 with MaxCharges -1 must NOT be
		// excluded as stackable (documented fixture warning).
		auto sword = ItemTierFixture::MakeSwordBase();
		sword.Classes = 0xFFFFFFFF;
		sword.Races = 0xFFFFFFFF;
		TEST_ASSERT(sword.Stackable_ == 3);
		auto cls = EQ::ClassifyPlannerItem(sword);
		TEST_ASSERT(cls.category == EQ::PlannerCategory::Weapon);
		TEST_ASSERT(cls.eligible == true);

		// A genuinely stackable item (MaxCharges > 0, stackable type) is excluded.
		auto stackable = MakePlannerTestItem(20006, "Stackable Plate", EQ::item::ItemTypeArmor, 5, 0);
		stackable.MaxCharges = 1;
		stackable.Stackable_ = 1;
		// IsStackable() requires a stackable item type; armor is not stackable,
		// so use a food-typed stackable to exercise the exclusion instead.
		auto food = MakePlannerTestItem(20007, "Stackable Food", EQ::item::ItemTypeFood);
		food.MaxCharges = 5;
		TEST_ASSERT(food.IsStackable() == true);
		TEST_ASSERT(EQ::ClassifyPlannerItem(food).category == EQ::PlannerCategory::Excluded);
	}

	void MartialExclusionTest() {
		auto martial = MakePlannerTestItem(20008, "Iron Fists", EQ::item::ItemTypeMartial, 0, 0, 6, 30);
		auto cls = EQ::ClassifyPlannerItem(martial);
		TEST_ASSERT(cls.category == EQ::PlannerCategory::Martial);
		TEST_ASSERT(cls.eligible == false);
		TEST_ASSERT(EQ::PlannerGroupForCategory(EQ::PlannerCategory::Martial, EQ::PlannerProfile::Seed).empty());
		TEST_ASSERT(EQ::PlannerGroupForCategory(EQ::PlannerCategory::Martial, EQ::PlannerProfile::Simulation).empty());
	}

	// --- simulation -----------------------------------------------------------

	void RoundingTieTest() {
		// AC 2 at 12500 bp: (2 * 12500 + 5000) / 10000 = 3 (round-half-up).
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21000, "Tie Plate", EQ::item::ItemTypeArmor, 2, 0);
		ctx.Add(plate);
		auto cls = EQ::ClassifyPlannerItem(plate);
		TEST_ASSERT(cls.eligible == true);

		std::vector<EQ::PlannerCandidate> candidates{ EQ::PlannerCandidate{ 21000, "armor" } };
		auto result = EQ::ValidatePlannerCandidates(ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(), ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), {}, candidates, ctx.lookup, 64);
		TEST_ASSERT(result.error.empty());
		TEST_ASSERT(result.accepted.size() == 1u);
		TEST_ASSERT(result.proposed != nullptr);

		auto sim = EQ::SimulatePlannerItem(*result.proposed, plate, false);
		TEST_ASSERT(sim.ok == true);
		TEST_ASSERT(sim.heroic_stats[EQ::ItemTierStat::AC] == 3);
		TEST_ASSERT(sim.legendary_stats[EQ::ItemTierStat::AC] == 3); // (2*15000+5000)/10000 = 3
	}

	void NoopAndRegressiveTierTest() {
		PlannerTestContext ctx;
		auto noop_plate = MakePlannerTestItem(21001, "Noop Plate", EQ::item::ItemTypeArmor, 10, 0);
		auto reg_plate = MakePlannerTestItem(21002, "Regressive Plate", EQ::item::ItemTypeArmor, 10, 0);
		ctx.Add(noop_plate);
		ctx.Add(reg_plate);

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 21001, "noop_group", false });
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 21002, "reg_group", false });
		std::vector<EQ::ItemTierModifierRow> modifiers = ItemTierFixture::SeedModifiers();
		modifiers.push_back(EQ::ItemTierModifierRow{ "noop_group", 1, "AC", 10000 });
		modifiers.push_back(EQ::ItemTierModifierRow{ "noop_group", 2, "AC", 10000 });
		modifiers.push_back(EQ::ItemTierModifierRow{ "reg_group", 1, "AC", 9000 });
		modifiers.push_back(EQ::ItemTierModifierRow{ "reg_group", 2, "AC", 8000 });

		std::unique_ptr<EQ::ItemTierCatalog> catalog;
		std::string error;
		bool built = EQ::ItemTierCatalog::Build(ItemTierFixture::SeedTiers(), eligibility, modifiers,
			ItemTierFixture::SeedOverrides(), ctx.lookup, catalog, error);
		TEST_ASSERT(built == true);
		if (!built) {
			return;
		}

		auto noop = EQ::SimulatePlannerItem(*catalog, noop_plate, false);
		TEST_ASSERT(noop.ok == true);
		TEST_ASSERT(noop.no_improvement == true);
		TEST_ASSERT(noop.changed_fields.empty() == true);

		auto reg = EQ::SimulatePlannerItem(*catalog, reg_plate, false);
		TEST_ASSERT(reg.ok == true);
		TEST_ASSERT(reg.regression == true);
		TEST_ASSERT(reg.heroic_stats[EQ::ItemTierStat::AC] == 9); // (10*9000+5000)/10000 = 9
	}

	void OverflowFieldLimitTest() {
		// Damage 250 at 12500 bp -> 313 > 255: production evaluator rejects.
		PlannerTestContext ctx;
		auto big_blade = MakePlannerTestItem(21003, "Overflow Blade", EQ::item::ItemType1HSlash, 0, 0, 250, 24);
		ctx.Add(big_blade);

		std::vector<EQ::ItemTierEligibilityRow> eligibility = ItemTierFixture::SeedEligibility();
		eligibility.push_back(EQ::ItemTierEligibilityRow{ 21003, "weapon", false });
		std::unique_ptr<EQ::ItemTierCatalog> catalog;
		std::string error;
		bool built = EQ::ItemTierCatalog::Build(ItemTierFixture::SeedTiers(), eligibility,
			ItemTierFixture::SeedModifiers(), ItemTierFixture::SeedOverrides(), ctx.lookup, catalog, error);
		// Build rejects the overflow at configuration time.
		TEST_ASSERT(built == false);
		TEST_ASSERT(error.find("out of range") != std::string::npos);
	}

	// --- batch validation -------------------------------------------------------

	void BatchIsolationTest() {
		PlannerTestContext ctx;
		auto good = MakePlannerTestItem(21004, "Good Blade", EQ::item::ItemType1HSlash, 0, 0, 8, 24);
		auto overflow = MakePlannerTestItem(21005, "Overflow Blade", EQ::item::ItemType1HSlash, 0, 0, 250, 24);
		auto good2 = MakePlannerTestItem(21006, "Good Blade Two", EQ::item::ItemType1HBlunt, 0, 0, 7, 20);
		ctx.Add(good);
		ctx.Add(overflow);
		ctx.Add(good2);

		std::vector<EQ::PlannerCandidate> candidates{
			EQ::PlannerCandidate{ 21004, "weapon" },
			EQ::PlannerCandidate{ 21005, "weapon" },
			EQ::PlannerCandidate{ 21006, "weapon" },
		};
		auto result = EQ::ValidatePlannerCandidates(ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(), ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), {}, candidates, ctx.lookup, 2);
		TEST_ASSERT(result.error.empty());
		TEST_ASSERT(result.accepted.size() == 2u);
		TEST_ASSERT(result.rejected.count(21005) == 1u);
		TEST_ASSERT(result.rejected[21005].find("out of range") != std::string::npos);
		TEST_ASSERT(result.rejected.count(21004) == 0u);
		TEST_ASSERT(result.rejected.count(21006) == 0u);

		// The proposed catalog preserves the seed rows and adds accepted rows.
		TEST_ASSERT(result.proposed != nullptr);
		TEST_ASSERT(result.proposed->IsEnrolled(5500) == true);
		TEST_ASSERT(result.proposed->IsEnrolled(21004) == true);
		TEST_ASSERT(result.proposed->IsEnrolled(21005) == false);
	}

	void DisabledGrantFlagTest() {
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21007, "Grant Plate", EQ::item::ItemTypeArmor, 10, 5);
		ctx.Add(plate);
		std::vector<EQ::PlannerCandidate> candidates{ EQ::PlannerCandidate{ 21007, "armor" } };
		auto result = EQ::ValidatePlannerCandidates(ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(), ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), {}, candidates, ctx.lookup, 64);
		TEST_ASSERT(result.accepted.size() == 1u);
		// New rows default to allow_new_grants = 0: definition exists, grants off.
		TEST_ASSERT(result.proposed->HasDefinition(21007, 1) == true);
		TEST_ASSERT(result.proposed->AllowsNewGrant(21007, 1) == false);
		// Seed rows keep their configured grant flag.
		TEST_ASSERT(result.proposed->AllowsNewGrant(5500, 1) == true);
	}

	void LongNameRejectionTest() {
		PlannerTestContext ctx;
		// A base name that cannot fit the generated "<prefix> <name>" form.
		auto long_name = MakePlannerTestItem(21008, "", EQ::item::ItemTypeArmor, 5, 0);
		std::string long_text(60, 'X');
		std::snprintf(long_name.Name, sizeof(long_name.Name), "%s", long_text.c_str());
		std::snprintf(long_name.Lore, sizeof(long_name.Lore), "%s", long_text.c_str());
		ctx.Add(long_name);

		std::vector<EQ::PlannerCandidate> candidates{ EQ::PlannerCandidate{ 21008, "armor" } };
		auto result = EQ::ValidatePlannerCandidates(ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(), ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), {}, candidates, ctx.lookup, 64);
		TEST_ASSERT(result.accepted.empty());
		TEST_ASSERT(result.rejected.count(21008) == 1u);
		TEST_ASSERT(!result.rejected[21008].empty());
	}

	void SpecialEffectsPreservedTest() {
		PlannerTestContext ctx;
		auto effect_plate = MakePlannerTestItem(21009, "Effect Plate", EQ::item::ItemTypeArmor, 10, 5);
		effect_plate.Click.Effect = 4321;
		effect_plate.Click.Type = 2;
		ctx.Add(effect_plate);
		std::vector<EQ::PlannerCandidate> candidates{ EQ::PlannerCandidate{ 21009, "armor" } };
		auto result = EQ::ValidatePlannerCandidates(ItemTierFixture::SeedTiers(),
			ItemTierFixture::SeedEligibility(), ItemTierFixture::SeedModifiers(),
			ItemTierFixture::SeedOverrides(), {}, candidates, ctx.lookup, 64);
		TEST_ASSERT(result.accepted.size() == 1u);

		auto sim = EQ::SimulatePlannerItem(*result.proposed, effect_plate, false);
		TEST_ASSERT(sim.ok == true);
		// The planner reports the effect as a review flag; the production
		// evaluator only writes stats and name, so effects survive untouched.
		auto cls = EQ::ClassifyPlannerItem(effect_plate);
		TEST_ASSERT(cls.review.special_effects == true);
		TEST_ASSERT(sim.heroic_stats[EQ::ItemTierStat::AC] == 13); // (10*12500+5000)/10000

		EQ::ItemData heroic{};
		std::string error;
		TEST_ASSERT(EQ::EvaluateItemTier(*result.proposed, effect_plate,
			static_cast<uint8>(EQ::ItemTier::Heroic), heroic, error) == true);
		TEST_ASSERT(heroic.Click.Effect == 4321);
		TEST_ASSERT(heroic.Click.Type == 2);
	}

	// --- NPC sources / CSV ------------------------------------------------------

	void SourceDeduplicationTest() {
		std::vector<EQ::PlannerNpcSource> sources{
			EQ::PlannerNpcSource{ 100, 5500, 50, -1, -1, "" },
			EQ::PlannerNpcSource{ 100, 5500, 50, -1, -1, "" }, // duplicate pair
			EQ::PlannerNpcSource{ 101, 5500, 25, -1, -1, "" },
			EQ::PlannerNpcSource{ 100, 4309, 10, -1, -1, "" },
		};
		auto deduped = EQ::DeduplicateNpcSources(std::move(sources));
		TEST_ASSERT(deduped.size() == 3u);
		uint32 sword_sources = 0;
		for (const auto& source : deduped) {
			if (source.item_id == 5500) {
				sword_sources++;
			}
		}
		TEST_ASSERT(sword_sources == 2u);
	}

	void CsvFormulaEscapingTest() {
		TEST_ASSERT(EQ::EscapeCsvField("=1+1") == "'=1+1");
		TEST_ASSERT(EQ::EscapeCsvField("+cmd|'/C calc'!A0") == "'+cmd|'/C calc'!A0");
		TEST_ASSERT(EQ::EscapeCsvField("@SUM(A1)") == "'@SUM(A1)");
		TEST_ASSERT(EQ::EscapeCsvField("-5") == "-5");           // numeric, not a formula
		TEST_ASSERT(EQ::EscapeCsvField("plain") == "plain");
		TEST_ASSERT(EQ::EscapeCsvField("a,b") == "\"a,b\"");
		TEST_ASSERT(EQ::EscapeCsvField("say \"hi\"") == "\"say \"\"hi\"\"\"");
	}

	// --- export ------------------------------------------------------------------

	void StalePlanRejectionTest() {
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21010, "Export Plate", EQ::item::ItemTypeArmor, 10, 5);
		ctx.Add(plate);

		EQ::PlannerExportRequest request;
		request.reviewed_ids = { 21010 };
		request.profile = EQ::PlannerProfile::Seed;
		request.plan_catalog_fingerprint = "DEADBEEF"; // wrong on purpose
		request.plan_base_digest = "12345678";
		request.plan_candidate_groups = { { 21010, "armor" } };
		request.tiers = ItemTierFixture::SeedTiers();
		request.live_eligibility = ItemTierFixture::SeedEligibility();
		request.live_modifiers = ItemTierFixture::SeedModifiers();
		request.live_overrides = ItemTierFixture::SeedOverrides();
		request.live_catalog_fingerprint = "AAAAAAAA";
		request.live_base_digest = "87654321";
		request.lookup = ctx.lookup;

		auto result = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("stale plan") != std::string::npos);

		// Empty reviewed list is refused (never export all candidates).
		request.plan_catalog_fingerprint = request.live_catalog_fingerprint;
		request.plan_base_digest = request.live_base_digest;
		request.reviewed_ids.clear();
		auto empty_result = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(empty_result.ok == false);
		TEST_ASSERT(empty_result.error.find("explicit reviewed list") != std::string::npos);
	}

	void SeedSettingsUnchangedTest() {
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21011, "Export Plate Two", EQ::item::ItemTypeArmor, 10, 5);
		ctx.Add(plate);

		EQ::PlannerExportRequest request;
		request.reviewed_ids = { 21011, 5500 }; // 5500 is already enrolled -> unchanged
		request.profile = EQ::PlannerProfile::Seed;
		request.plan_catalog_fingerprint = "AAAAAAAA";
		request.plan_base_digest = "87654321";
		request.plan_candidate_groups = { { 21011, "armor" }, { 5500, "weapon" } };
		request.tiers = ItemTierFixture::SeedTiers();
		request.live_eligibility = ItemTierFixture::SeedEligibility();
		request.live_modifiers = ItemTierFixture::SeedModifiers();
		request.live_overrides = ItemTierFixture::SeedOverrides();
		request.live_catalog_fingerprint = "AAAAAAAA";
		request.live_base_digest = "87654321";
		request.lookup = ctx.lookup;

		auto result = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(result.ok == true);
		TEST_ASSERT(result.unchanged.size() == 1u);
		TEST_ASSERT(result.unchanged[0] == 5500u);
		// Only the new row is inserted, and always with allow_new_grants = 0.
		TEST_ASSERT(result.enrollment_sql.find("(21011, 'armor', 0)") != std::string::npos);
		TEST_ASSERT(result.enrollment_sql.find("5500, 'weapon'") == std::string::npos);
		TEST_ASSERT(result.enrollment_sql.find("START TRANSACTION;") != std::string::npos);
		TEST_ASSERT(result.rollback_sql.find("allow_new_grants` = 0") != std::string::npos);
		// F1 regression: rollback, postflight and manifest scope to the inserted
		// rows only. 5500 was enrolled before the batch with grants possibly
		// enabled; the rollback must never touch it.
		TEST_ASSERT(result.rollback_sql.find("21011") != std::string::npos);
		TEST_ASSERT(result.rollback_sql.find("5500") == std::string::npos);
		TEST_ASSERT(result.postflight_sql.find("5500") == std::string::npos);
		TEST_ASSERT(result.preflight_sql.find("5500") == std::string::npos);
		// Every reviewed id appears in the manifest exactly once.
		size_t manifest_5500 = 0;
		size_t pos = result.manifest.find("5500");
		while (pos != std::string::npos) {
			manifest_5500++;
			pos = result.manifest.find("5500", pos + 1);
		}
		TEST_ASSERT(manifest_5500 == 1u);
		TEST_ASSERT(result.manifest.find("unchanged (already enrolled)") != std::string::npos);
	}

	void SimulationExportRejectionTest() {
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21014, "Sim Export Plate", EQ::item::ItemTypeArmor, 10, 5);
		ctx.Add(plate);

		EQ::PlannerExportRequest request;
		request.reviewed_ids = { 21014 };
		request.profile = EQ::PlannerProfile::Simulation; // simulation-only: must be refused
		request.plan_catalog_fingerprint = "AAAAAAAA";
		request.plan_base_digest = "87654321";
		request.plan_candidate_groups = { { 21014, "armor_sim" } };
		request.tiers = ItemTierFixture::SeedTiers();
		request.live_eligibility = ItemTierFixture::SeedEligibility();
		request.live_modifiers = ItemTierFixture::SeedModifiers();
		request.live_overrides = ItemTierFixture::SeedOverrides();
		request.live_catalog_fingerprint = "AAAAAAAA";
		request.live_base_digest = "87654321";
		request.lookup = ctx.lookup;

		auto result = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("simulation-only") != std::string::npos);
	}

	void PlanGroupMismatchRejectionTest() {
		PlannerTestContext ctx;
		auto plate = MakePlannerTestItem(21015, "Group Mismatch Plate", EQ::item::ItemTypeArmor, 10, 5);
		ctx.Add(plate);

		EQ::PlannerExportRequest request;
		request.reviewed_ids = { 21015 };
		request.profile = EQ::PlannerProfile::Seed;
		request.plan_catalog_fingerprint = "AAAAAAAA";
		request.plan_base_digest = "87654321";
		// Armor under the seed profile derives group "armor"; the plan lies.
		request.plan_candidate_groups = { { 21015, "armor_sim" } };
		request.tiers = ItemTierFixture::SeedTiers();
		request.live_eligibility = ItemTierFixture::SeedEligibility();
		request.live_modifiers = ItemTierFixture::SeedModifiers();
		request.live_overrides = ItemTierFixture::SeedOverrides();
		request.live_catalog_fingerprint = "AAAAAAAA";
		request.live_base_digest = "87654321";
		request.lookup = ctx.lookup;

		auto result = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("does not match category-derived group") != std::string::npos);
		TEST_ASSERT(result.enrollment_sql.empty());
	}

	void EffectDigestChangeTest() {
		// F5 regression: a changed proc must alter the base-data digest so old
		// plans are rejected as stale.
		EQ::PlannerDigestState before;
		EQ::PlannerDigestState after;
		auto plate = MakePlannerTestItem(21016, "Digest Plate", EQ::item::ItemTypeArmor, 10, 5);
		before.Add(plate);
		plate.Proc.Effect = 4321;
		plate.Proc.Type = 2;
		after.Add(plate);
		TEST_ASSERT(before.Finish() != after.Finish());
	}

	void ExportDeterminismTest() {
		PlannerTestContext ctx;
		auto plate_a = MakePlannerTestItem(21012, "Determinism A", EQ::item::ItemTypeArmor, 10, 5);
		auto plate_b = MakePlannerTestItem(21013, "Determinism B", EQ::item::ItemTypeArmor, 12, 6);
		ctx.Add(plate_a);
		ctx.Add(plate_b);

		EQ::PlannerExportRequest request;
		request.reviewed_ids = { 21013, 21012 }; // unsorted input, sorted output
		request.profile = EQ::PlannerProfile::Seed;
		request.plan_catalog_fingerprint = "AAAAAAAA";
		request.plan_base_digest = "87654321";
		request.plan_candidate_groups = { { 21012, "armor" }, { 21013, "armor" } };
		request.tiers = ItemTierFixture::SeedTiers();
		request.live_eligibility = ItemTierFixture::SeedEligibility();
		request.live_modifiers = ItemTierFixture::SeedModifiers();
		request.live_overrides = ItemTierFixture::SeedOverrides();
		request.live_catalog_fingerprint = "AAAAAAAA";
		request.live_base_digest = "87654321";
		request.lookup = ctx.lookup;

		auto first = EQ::GeneratePlannerExportSql(request);
		auto second = EQ::GeneratePlannerExportSql(request);
		TEST_ASSERT(first.ok == true);
		TEST_ASSERT(second.ok == true);
		TEST_ASSERT(first.enrollment_sql == second.enrollment_sql);
		TEST_ASSERT(first.preflight_sql == second.preflight_sql);
		TEST_ASSERT(first.postflight_sql == second.postflight_sql);
		TEST_ASSERT(first.manifest == second.manifest);
		TEST_ASSERT(first.rollback_sql == second.rollback_sql);
		// Sorted ids appear in insertion order regardless of input order.
		TEST_ASSERT(first.enrollment_sql.find("(21012, 'armor', 0),\n  (21013, 'armor', 0)") != std::string::npos);
	}

	void SimulationSeedValuesTest() {
		// Pin the documented Phase 3 seed results through the planner path:
		// sword 8/10/12 damage, Mithril AC 21/26 HP 45/60, Breastplate of Ro
		// AC 25/30 STR 5/7 (Legendary override).
		auto catalog = ItemTierFixture::MakeSeedCatalogChecked();
		auto sword = ItemTierFixture::MakeSwordBase();
		auto sword_sim = EQ::SimulatePlannerItem(*catalog, sword, true);
		TEST_ASSERT(sword_sim.ok == true);
		TEST_ASSERT(sword_sim.heroic_stats[EQ::ItemTierStat::Damage] == 10);
		TEST_ASSERT(sword_sim.legendary_stats[EQ::ItemTierStat::Damage] == 12);
		TEST_ASSERT(sword_sim.damage_delay_ratio == 8.0 / 24.0);

		auto mithril = ItemTierFixture::MakeMithrilBreastplateBase();
		auto mithril_sim = EQ::SimulatePlannerItem(*catalog, mithril, false);
		TEST_ASSERT(mithril_sim.ok == true);
		TEST_ASSERT(mithril_sim.heroic_stats[EQ::ItemTierStat::AC] == 21);
		TEST_ASSERT(mithril_sim.legendary_stats[EQ::ItemTierStat::AC] == 26);
		TEST_ASSERT(mithril_sim.heroic_stats[EQ::ItemTierStat::HP] == 45);
		TEST_ASSERT(mithril_sim.legendary_stats[EQ::ItemTierStat::HP] == 60);

		auto ro = ItemTierFixture::MakeBreastplateOfRoBase();
		auto ro_sim = EQ::SimulatePlannerItem(*catalog, ro, false);
		TEST_ASSERT(ro_sim.ok == true);
		TEST_ASSERT(ro_sim.heroic_stats[EQ::ItemTierStat::AC] == 25);
		TEST_ASSERT(ro_sim.legendary_stats[EQ::ItemTierStat::AC] == 30);
		TEST_ASSERT(ro_sim.heroic_stats[EQ::ItemTierStat::AStr] == 5);
		TEST_ASSERT(ro_sim.legendary_stats[EQ::ItemTierStat::AStr] == 7); // override
	}
};

#endif // __EQEMU_TESTS_ITEM_TIER_PLANNER_TEST_H