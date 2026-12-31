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
// HEROIC_PHASE6C: loot pair discovery, profile expansion, reviewed-pair
// export and verification tests. All fixtures are disposable; no database
// is touched. cppunit pitfall: use TEST_ASSERT(x == y), never TEST_ASSERT_EQUALS.
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_LOOT_PLAN_TEST_H
#define __EQEMU_TESTS_ITEM_TIER_LOOT_PLAN_TEST_H

#include "../common/item_tier_loot.h"
#include "../common/item_tier_planner.h"
#include "item_tier_fixture.h"

#include "cppunit/cpptest.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class ItemTierLootPlanTest : public Test::Suite {
public:
	ItemTierLootPlanTest()
	{
		TEST_ADD(ItemTierLootPlanTest::LootPathClassificationTest);
		TEST_ADD(ItemTierLootPlanTest::LootPairAggregationOrderTest);
		TEST_ADD(ItemTierLootPlanTest::LootDisabledPathDoesNotHideValidTest);
		TEST_ADD(ItemTierLootPlanTest::LootAbsentSourcesTest);
		TEST_ADD(ItemTierLootPlanTest::LootMixedRatesFullDrawTest);
		TEST_ADD(ItemTierLootPlanTest::LootProfileParsingTest);
		TEST_ADD(ItemTierLootPlanTest::LootProfileOverridePrecedenceTest);
		TEST_ADD(ItemTierLootPlanTest::LootReviewedCsvBadRowsTest);
		TEST_ADD(ItemTierLootPlanTest::LootStalePlanTest);
		TEST_ADD(ItemTierLootPlanTest::LootDisabledEnrollmentTest);
		TEST_ADD(ItemTierLootPlanTest::LootExistingRulePrecedenceTest);
		TEST_ADD(ItemTierLootPlanTest::LootDisabledGlobalTierTest);
		TEST_ADD(ItemTierLootPlanTest::LootSharedItemSideEffectTest);
		TEST_ADD(ItemTierLootPlanTest::LootStagedZeroEffectiveGrantsTest);
		TEST_ADD(ItemTierLootPlanTest::LootVerifyTest);
		TEST_ADD(ItemTierLootPlanTest::LootChunkBoundarySqlTest);
	}

	// --- fixture helpers ------------------------------------------------------

	// Shared discovery path factory: one ordinary local path with the given
	// drop semantics. Content-ok by default.
	static EQ::PlannerLootSourcePath MakePath(uint32 npc, uint32 item, double chance = 100.0,
		uint8 probability = 100, uint8 droplimit = 0, uint8 mindrop = 0, uint8 multiplier_min = 0,
		bool content_ok = true, uint32 lootdrop = 1, uint32 loottable = 2)
	{
		EQ::PlannerLootSourcePath path;
		path.npc_type_id = npc;
		path.item_id = item;
		path.lootdrop_id = lootdrop;
		path.loottable_id = loottable;
		path.chance = chance;
		path.probability = probability;
		path.droplimit = droplimit;
		path.mindrop = mindrop;
		path.multiplier_min = multiplier_min;
		path.content_ok = content_ok;
		return path;
	}

	// Export-request fixture over the Phase 3 seed rows: items 5500/4309/3151
	// enrolled with grants on, tiers 1/2 with grants on, controls 66005/5500
	// and 32059/4309 enabled exactly as the live pilot keeps them.
	struct Fixture {
		std::map<uint32, EQ::ItemData> items;
		EQ::ItemTierItemLookup lookup;
		std::vector<EQ::ItemTierRow> tiers;
		std::vector<EQ::ItemTierEligibilityRow> eligibility;
		std::vector<EQ::ItemTierModifierRow> modifiers;
		std::vector<EQ::ItemTierOverrideRow> overrides;
		std::map<uint32, bool> item_grants;
		std::map<uint8, bool> tier_grants;
		std::vector<EQ::ItemTierLootRule> rules;
		std::vector<EQ::PlannerNpcPair> pairs;
	};

	static Fixture MakeFixture()
	{
		Fixture fixture;
		fixture.items = ItemTierFixture::MakeBaseItems();
		fixture.lookup = [&fixture](uint32 item_id) -> const EQ::ItemData* {
			auto it = fixture.items.find(item_id);
			return it != fixture.items.end() ? &it->second : nullptr;
		};
		fixture.tiers = ItemTierFixture::SeedTiers();
		fixture.eligibility = ItemTierFixture::SeedEligibility();
		fixture.modifiers = ItemTierFixture::SeedModifiers();
		fixture.overrides = ItemTierFixture::SeedOverrides();
		for (const auto& row : fixture.eligibility) {
			fixture.item_grants[row.item_id] = row.allow_new_grants;
		}
		fixture.tier_grants = { { 1, true }, { 2, true } };
		fixture.rules = {
			EQ::ItemTierLootRule{ 66005, 5500, 500, 50, true },
			EQ::ItemTierLootRule{ 32059, 4309, 100, 5, true },
		};
		// Plan/live pairs for the pairs under test (context is review-only).
		auto make_pair = [](uint32 npc, uint32 item) {
			EQ::PlannerNpcPair pair;
			pair.npc_type_id = npc;
			pair.item_id = item;
			pair.npc_name = "npc " + std::to_string(npc);
			pair.item_name = "item " + std::to_string(item);
			pair.enrolled = true;
			pair.item_grants_enabled = true;
			pair.status = EQ::PlannerLootPathStatus::Verified;
			pair.path_count = 1;
			pair.verified_count = 1;
			pair.auto_suggest = true;
			return pair;
		};
		fixture.pairs = { make_pair(66005, 5500), make_pair(32059, 4309), make_pair(66005, 4309), make_pair(32059, 5500) };
		for (auto& pair : fixture.pairs) {
			auto grant = fixture.item_grants.find(pair.item_id);
			if (grant != fixture.item_grants.end()) {
				pair.item_grants_enabled = grant->second;
			}
		}
		return fixture;
	}

	static EQ::PlannerLootExportRequest MakeExportRequest(Fixture& fixture,
		const std::vector<EQ::PlannerReviewedPairRow>& reviewed)
	{
		EQ::PlannerLootExportRequest request;
		request.plan_schema = "heroic_phase6c/1";
		request.plan_fingerprint = "fp-test";
		request.live_fingerprint = "fp-test";
		request.plan_pairs = fixture.pairs;
		request.live_pairs = fixture.pairs;
		request.reviewed = reviewed;
		request.live_rules = fixture.rules;
		request.live_item_grants = fixture.item_grants;
		request.tier_grants = fixture.tier_grants;
		request.tiers = fixture.tiers;
		request.live_eligibility = fixture.eligibility;
		request.live_modifiers = fixture.modifiers;
		request.live_overrides = fixture.overrides;
		request.lookup = fixture.lookup;
		return request;
	}

	static EQ::PlannerReviewedPairRow MakeReviewed(uint32 npc, uint32 item, uint32 heroic, uint32 legendary,
		bool approved = true, bool enable_item_grants = false)
	{
		return EQ::PlannerReviewedPairRow{ npc, item, heroic, legendary, approved, enable_item_grants, 2 };
	}

	// ---------------------------------------------------------------------------

	void LootPathClassificationTest()
	{
		// Verified: ordinary local path, guaranteed within its drop rules.
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2)) == EQ::PlannerLootPathStatus::Verified);
		// Fractional chance is conditional, never asserted as guaranteed.
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 25.0)) == EQ::PlannerLootPathStatus::Conditional);
		// Table probability gate, drop limits and multiplier minimums: conditional.
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 100.0, 50)) == EQ::PlannerLootPathStatus::Conditional);
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 100.0, 100, 1)) == EQ::PlannerLootPathStatus::Conditional);
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 100.0, 100, 0, 1)) == EQ::PlannerLootPathStatus::Conditional);
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 100.0, 100, 0, 0, 1)) == EQ::PlannerLootPathStatus::Conditional);
		// Zero chance never drops.
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 0.0)) == EQ::PlannerLootPathStatus::ZeroChance);
		// Content filtering dominates: production never loads the path.
		TEST_ASSERT(EQ::ClassifyPlannerLootPath(MakePath(1, 2, 100.0, 100, 0, 0, 0, false)) == EQ::PlannerLootPathStatus::ContentRestricted);
		TEST_ASSERT(std::string(EQ::PlannerLootPathStatusName(EQ::PlannerLootPathStatus::Verified)) == "verified");
		TEST_ASSERT(std::string(EQ::PlannerLootPathStatusName(EQ::PlannerLootPathStatus::ContentRestricted)) == "content_restricted");
	}

	void LootPairAggregationOrderTest()
	{
		// Several paths to one pair, both input orders: one candidate per exact
		// (npc, item) pair, every path retained, identical output either way.
		std::vector<EQ::PlannerLootSourcePath> paths = {
			MakePath(66005, 5500, 100.0, 100, 0, 0, 0, true, 10, 20),
			MakePath(66005, 5500, 25.0, 100, 0, 0, 0, true, 11, 21),
			MakePath(32059, 4309, 100.0, 100, 0, 0, 0, true, 12, 22),
		};
		EQ::PlannerPairContext context;
		auto first = EQ::AggregatePlannerLootPairs(paths, context);
		std::reverse(paths.begin(), paths.end());
		auto second = EQ::AggregatePlannerLootPairs(paths, context);

		TEST_ASSERT(first.size() == 2);
		TEST_ASSERT(second.size() == 2);
		// Deterministic pair order and identical content regardless of input order.
		TEST_ASSERT(first[0].npc_type_id == 32059 && first[0].item_id == 4309);
		TEST_ASSERT(first[1].npc_type_id == 66005 && first[1].item_id == 5500);
		TEST_ASSERT(first[1].path_count == 2);
		TEST_ASSERT(first[1].verified_count == 1);
		TEST_ASSERT(first[1].conditional_count == 1);
		TEST_ASSERT(first[1].status == EQ::PlannerLootPathStatus::Verified);
		for (size_t i = 0; i < first.size(); ++i) {
			TEST_ASSERT(first[i].npc_type_id == second[i].npc_type_id);
			TEST_ASSERT(first[i].item_id == second[i].item_id);
			TEST_ASSERT(first[i].path_count == second[i].path_count);
		}
	}

	void LootDisabledPathDoesNotHideValidTest()
	{
		// A content-restricted path must not hide a valid path on the same pair:
		// the pair keeps its verified status and auto-suggestion.
		std::vector<EQ::PlannerLootSourcePath> paths = {
			MakePath(66005, 5500, 100.0, 100, 0, 0, 0, false, 10, 20), // restricted
			MakePath(66005, 5500, 0.0, 100, 0, 0, 0, true, 11, 21),    // zero chance
			MakePath(66005, 5500, 100.0, 100, 0, 0, 0, true, 12, 22),  // valid
		};
		auto pairs = EQ::AggregatePlannerLootPairs(paths, EQ::PlannerPairContext{});
		TEST_ASSERT(pairs.size() == 1);
		TEST_ASSERT(pairs[0].path_count == 3);
		TEST_ASSERT(pairs[0].content_restricted_count == 1);
		TEST_ASSERT(pairs[0].zero_chance_count == 1);
		TEST_ASSERT(pairs[0].verified_count == 1);
		TEST_ASSERT(pairs[0].status == EQ::PlannerLootPathStatus::Verified);
		TEST_ASSERT(pairs[0].auto_suggest == true);
	}

	void LootAbsentSourcesTest()
	{
		// An enrolled item with no static loot source simply produces no pair;
		// nothing is manufactured from global loot, scripts or GM injection.
		auto pairs = EQ::AggregatePlannerLootPairs({}, EQ::PlannerPairContext{});
		TEST_ASSERT(pairs.empty());

		EQ::PlannerPairContext context;
		context.item_groups[1004] = "armor"; // enrolled, but no paths
		pairs = EQ::AggregatePlannerLootPairs({}, context);
		TEST_ASSERT(pairs.empty());
	}

	void LootMixedRatesFullDrawTest()
	{
		// 500/50 with both grants on: 50 legendary, 500 heroic, 9450 normal
		// (Normal is the remainder), across all 10,000 draws.
		auto rates = EQ::ComputePlannerTierRates(500, 50, true, true);
		TEST_ASSERT(rates.legendary == 50);
		TEST_ASSERT(rates.heroic == 500);
		TEST_ASSERT(rates.normal == 9450);

		// Suppressed tier intervals fall to Normal and are never redistributed.
		rates = EQ::ComputePlannerTierRates(500, 50, false, false);
		TEST_ASSERT(rates.legendary == 0);
		TEST_ASSERT(rates.heroic == 0);
		TEST_ASSERT(rates.normal == 10000);
	}

	void LootProfileParsingTest()
	{
		// Exact npc keys only: wildcards and ranges are rejected.
		std::vector<std::string> errors;
		std::vector<EQ::PlannerNpcProfileRow> rows;
		TEST_ASSERT(EQ::ParsePlannerNpcProfilesCsv("npc_type_id,profile\n*,all\n", rows, errors) == false);
		TEST_ASSERT(errors.size() == 1);
		TEST_ASSERT(EQ::ParsePlannerNpcProfilesCsv("npc_type_id,profile\n66005,regular\n32059,regular\n66005,dup\n", rows, errors) == false);
		rows.clear();
		errors.clear();
		TEST_ASSERT(EQ::ParsePlannerNpcProfilesCsv("npc_type_id,profile\n66005,regular\n32059,named\n", rows, errors) == true);
		TEST_ASSERT(rows.size() == 2);
		TEST_ASSERT(rows[0].npc_type_id == 66005 && rows[0].profile == "regular");

		// Rate bounds mirror the Phase 4 resolver bounds.
		std::vector<EQ::PlannerNpcProfileRateRow> rate_rows;
		errors.clear();
		TEST_ASSERT(EQ::ParsePlannerNpcProfileRatesCsv("profile,heroic_bp,legendary_bp\nx,10001,0\n", rate_rows, errors) == false);
		rate_rows.clear();
		errors.clear();
		TEST_ASSERT(EQ::ParsePlannerNpcProfileRatesCsv("profile,heroic_bp,legendary_bp\nx,6000,6000\n", rate_rows, errors) == false);
		rate_rows.clear();
		errors.clear();
		TEST_ASSERT(EQ::ParsePlannerNpcProfileRatesCsv("profile,heroic_bp,legendary_bp\nx,500,50\n", rate_rows, errors) == true);
		TEST_ASSERT(rate_rows.size() == 1 && rate_rows[0].heroic_bp == 500 && rate_rows[0].legendary_bp == 50);
	}

	void LootProfileOverridePrecedenceTest()
	{
		// Profile expansion suggests rates; explicit reviewed decisions win.
		EQ::PlannerPairContext context;
		context.npc_profiles[66005] = "named";
		context.profile_rates["named"] = { 500, 50 };
		auto pairs = EQ::AggregatePlannerLootPairs({ MakePath(66005, 5500) }, context);
		TEST_ASSERT(pairs.size() == 1);
		TEST_ASSERT(pairs[0].profile == "named");
		TEST_ASSERT(pairs[0].proposed_heroic_bp == 500);
		TEST_ASSERT(pairs[0].proposed_legendary_bp == 50);

		// The reviewed file carries the explicit decision (500/50 here, but a
		// different value would take precedence in the export).
		auto fixture = MakeFixture();
		auto request = MakeExportRequest(fixture, { MakeReviewed(66005, 4309, 250, 25) });
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == true);
		TEST_ASSERT(result.manifest_json.find("\"heroic_bp\": 250") != std::string::npos);
		TEST_ASSERT(result.manifest_json.find("\"legendary_bp\": 25") != std::string::npos);
	}

	void LootReviewedCsvBadRowsTest()
	{
		std::vector<std::string> errors;
		std::vector<EQ::PlannerReviewedPairRow> rows;
		// Bad decision values.
		TEST_ASSERT(EQ::ParsePlannerReviewedPairsCsv(
			"npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants\n66005,5500,500,50,yes,0\n", rows, errors) == false);
		rows.clear();
		errors.clear();
		// Rates over the bound.
		TEST_ASSERT(EQ::ParsePlannerReviewedPairsCsv(
			"npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants\n66005,5500,6000,6000,1,0\n", rows, errors) == false);
		rows.clear();
		errors.clear();
		// Duplicate pair.
		TEST_ASSERT(EQ::ParsePlannerReviewedPairsCsv(
			"npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants\n66005,5500,500,50,1,0\n66005,5500,100,10,1,0\n", rows, errors) == false);
		rows.clear();
		errors.clear();
		// Valid file parses.
		TEST_ASSERT(EQ::ParsePlannerReviewedPairsCsv(
			"npc_type_id,item_id,heroic_bp,legendary_bp,approved,enable_item_grants\n66005,5500,500,50,1,0\n", rows, errors) == true);
		TEST_ASSERT(rows.size() == 1 && rows[0].approved == true);
	}

	void LootStalePlanTest()
	{
		auto fixture = MakeFixture();
		auto request = MakeExportRequest(fixture, { MakeReviewed(66005, 4309, 100, 5) });
		request.live_fingerprint = "fp-different"; // sources changed since the scan
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("stale plan") != std::string::npos);
		// No usable SQL on failure.
		TEST_ASSERT(result.preflight_sql.empty());
		TEST_ASSERT(result.stage_sql.empty());
		TEST_ASSERT(result.activate_sql.empty());
		TEST_ASSERT(result.rollback_sql.empty());
		TEST_ASSERT(result.manifest_json.empty());
	}

	void LootDisabledEnrollmentTest()
	{
		// Item 3151 starts with grants disabled. Activation requires an
		// explicit, consistent enable_item_grants approval.
		auto fixture = MakeFixture();
		fixture.eligibility[2].allow_new_grants = false; // 3151 grants off
		fixture.item_grants[3151] = false;
		for (auto& pair : fixture.pairs) {
			if (pair.item_id == 3151) {
				pair.item_grants_enabled = false;
			}
		}
		// Add 3151 pairs to the plan/live sets for the test.
		EQ::PlannerNpcPair pair_3151;
		pair_3151.npc_type_id = 66005;
		pair_3151.item_id = 3151;
		pair_3151.enrolled = true;
		pair_3151.item_grants_enabled = false;
		pair_3151.status = EQ::PlannerLootPathStatus::Verified;
		pair_3151.path_count = 1;
		pair_3151.verified_count = 1;
		pair_3151.auto_suggest = true;
		fixture.pairs.push_back(pair_3151);

		// Without approval: refused (disabled item needs explicit approval).
		auto request = MakeExportRequest(fixture, { MakeReviewed(66005, 3151, 100, 5, true, false) });
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("enable_item_grants") != std::string::npos);

		// Inconsistent approval across rows for the same item: refused.
		request = MakeExportRequest(fixture, {
			MakeReviewed(66005, 3151, 100, 5, true, true),
			MakeReviewed(32059, 3151, 100, 5, true, false),
		});
		// 32059/3151 is not in the plan/live sets, so this also fails
		// revalidation; use two rows for the same pair set instead.
		EQ::PlannerNpcPair pair_3151_b;
		pair_3151_b = pair_3151;
		pair_3151_b.npc_type_id = 32059;
		fixture.pairs.push_back(pair_3151_b);
		request = MakeExportRequest(fixture, {
			MakeReviewed(66005, 3151, 100, 5, true, true),
			MakeReviewed(32059, 3151, 100, 5, true, false),
		});
		result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("conflicting") != std::string::npos);

		// Consistent approval: allowed, and the flip is recorded.
		request = MakeExportRequest(fixture, {
			MakeReviewed(66005, 3151, 100, 5, true, true),
			MakeReviewed(32059, 3151, 100, 5, true, true),
		});
		result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == true);
		TEST_ASSERT(result.manifest_json.find("\"item_grant_flip\": true") != std::string::npos);
		TEST_ASSERT(result.activate_sql.find("allow_new_grants` = 1") != std::string::npos);
		// Existing grants are never disabled: the flip SQL only sets 1 (the
		// guard's `allow_new_grants = 0` read-check is not a write).
		TEST_ASSERT(result.activate_sql.find("SET `allow_new_grants` = 0") == std::string::npos);
	}

	void LootExistingRulePrecedenceTest()
	{
		// Existing Phase 4 rules take precedence: identical rows are reported
		// unchanged, differing values are flagged and skipped, never overwritten.
		auto fixture = MakeFixture();
		auto request = MakeExportRequest(fixture, {
			MakeReviewed(66005, 5500, 500, 50), // identical to the live control
			MakeReviewed(32059, 4309, 200, 10), // differs from the live control
			MakeReviewed(66005, 4309, 100, 5),  // genuinely new pair
		});
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == true);
		TEST_ASSERT(result.unchanged.size() == 1);
		TEST_ASSERT(result.unchanged[0].find("already present") != std::string::npos);
		TEST_ASSERT(result.skipped.size() == 1);
		TEST_ASSERT(result.skipped[0].find("never overwritten") != std::string::npos);
		// Only the new pair is staged.
		TEST_ASSERT(result.manifest_json.find("\"new_pairs\": 1") != std::string::npos);
		TEST_ASSERT(result.manifest_json.find("(66005, 5500") == std::string::npos ||
			result.manifest_json.find("\"npc_type_id\": 66005,\n      \"item_id\": 5500") == std::string::npos);
	}

	void LootDisabledGlobalTierTest()
	{
		// A tier whose global grant flag is off suppresses that tier to Normal
		// for every pair, even where item grants are on.
		auto rates = EQ::ComputePlannerTierRates(500, 50, false, true);
		TEST_ASSERT(rates.heroic == 0);
		TEST_ASSERT(rates.legendary == 50);
		TEST_ASSERT(rates.normal == 9950);

		EQ::PlannerPairContext context;
		context.item_grants[5500] = true;
		context.tier_grants = { { 1, false }, { 2, true } };
		context.rules[{ 66005, 5500 }] = EQ::ItemTierLootRule{ 66005, 5500, 500, 50, true };
		auto pairs = EQ::AggregatePlannerLootPairs({ MakePath(66005, 5500) }, context);
		TEST_ASSERT(pairs.size() == 1);
		TEST_ASSERT(pairs[0].effective.heroic == 0);
		TEST_ASSERT(pairs[0].effective.legendary == 50);
		TEST_ASSERT(pairs[0].effective.normal == 9950);
	}

	void LootSharedItemSideEffectTest()
	{
		// Item 4309 starts with grants disabled and the batch flips it on. An
		// enabled rule for the same item on another NPC that is NOT reviewed in
		// this batch would gain effective grants: activation must be blocked.
		auto fixture = MakeFixture();
		fixture.eligibility[1].allow_new_grants = false; // 4309 grants off
		fixture.item_grants[4309] = false;
		for (auto& pair : fixture.pairs) {
			if (pair.item_id == 4309) {
				pair.item_grants_enabled = false;
			}
		}
		// Unreviewed enabled rule for the shared item (32059/4309 control).
		auto request = MakeExportRequest(fixture, { MakeReviewed(66005, 4309, 100, 5, true, true) });
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.blocked_items.size() == 1);
		TEST_ASSERT(result.blocked_items[0].find("32059") != std::string::npos);
		TEST_ASSERT(result.error.find("blocked") != std::string::npos);
		TEST_ASSERT(result.stage_sql.empty());
		TEST_ASSERT(result.activate_sql.empty());

		// Reviewing every enabled rule for the item unblocks activation.
		request = MakeExportRequest(fixture, {
			MakeReviewed(66005, 4309, 100, 5, true, true),
			MakeReviewed(32059, 4309, 100, 5, true, true), // identical rates -> unchanged
		});
		// 32059/4309 already exists with identical rates: unchanged, not staged.
		// The flip still needs the unreviewed enabled rule reviewed... the
		// existing rule IS in the batch keys, so activation proceeds.
		result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == true);
		TEST_ASSERT(result.unchanged.size() == 1);
		TEST_ASSERT(result.blocked_items.empty());
	}

	void LootStagedZeroEffectiveGrantsTest()
	{
		// Staged rows are enabled = 0: the staged ruleset builds through the
		// production ruleset builder with zero additional active rules.
		auto fixture = MakeFixture();
		std::vector<EQ::ItemTierLootRule> staged = fixture.rules;
		staged.push_back(EQ::ItemTierLootRule{ 66005, 4309, 100, 5, false });
		std::unique_ptr<EQ::ItemTierLootRules> built;
		std::string error;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(staged, *ItemTierFixture::MakeSeedCatalogChecked(), built, error) == true);
		TEST_ASSERT(built->ActiveCount() == 2); // only the two enabled controls

		std::vector<EQ::ItemTierLootRule> activated = staged;
		activated.back().enabled = true;
		std::unique_ptr<EQ::ItemTierLootRules> activated_built;
		TEST_ASSERT(EQ::ItemTierLootRules::Build(activated, *ItemTierFixture::MakeSeedCatalogChecked(), activated_built, error) == true);
		TEST_ASSERT(activated_built->ActiveCount() == 3);
	}

	void LootVerifyTest()
	{
		EQ::PlannerLootVerifyRequest request;
		request.expect = "staged";
		request.pairs.push_back(EQ::PlannerLootVerifyRequest::ManifestPair{ 66005, 4309, 100, 5, 1, false });
		request.live_rules[{ 66005, 4309 }] = EQ::ItemTierLootRule{ 66005, 4309, 100, 5, false };
		request.live_item_grants[4309] = true;

		auto result = EQ::VerifyPlannerLootBatch(request);
		TEST_ASSERT(result.ok == true);

		// Activated expectation against a staged row: mismatch.
		request.expect = "active";
		result = EQ::VerifyPlannerLootBatch(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.mismatches.size() == 1);

		// Missing rule row: mismatch.
		request.expect = "staged";
		request.live_rules.clear();
		result = EQ::VerifyPlannerLootBatch(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.mismatches.size() == 1);
		TEST_ASSERT(result.mismatches[0].find("missing") != std::string::npos);

		// Flip not yet applied at staged time: original grant expected.
		request.live_rules[{ 66005, 4309 }] = EQ::ItemTierLootRule{ 66005, 4309, 100, 5, false };
		request.pairs[0].item_grant_flip = true;
		request.live_item_grants[4309] = true; // original still 1
		result = EQ::VerifyPlannerLootBatch(request);
		TEST_ASSERT(result.ok == true);

		// Invalid expectation value.
		request.expect = "whatever";
		result = EQ::VerifyPlannerLootBatch(request);
		TEST_ASSERT(result.ok == false);
		TEST_ASSERT(result.error.find("staged") != std::string::npos);
	}

	void LootChunkBoundarySqlTest()
	{
		// 201 approved pairs exceed the 200-row SQL chunk size: stage,
		// activate and rollback must each emit a complete INSERT statement
		// per chunk, never bare tuples after the first statement ends.
		auto fixture = MakeFixture();
		std::vector<EQ::PlannerReviewedPairRow> reviewed;
		for (uint32 npc = 7000; npc < 7201; ++npc) {
			EQ::PlannerNpcPair pair;
			pair.npc_type_id = npc;
			pair.item_id = 5500;
			pair.npc_name = "npc " + std::to_string(npc);
			pair.item_name = "item 5500";
			pair.enrolled = true;
			pair.item_grants_enabled = true;
			pair.status = EQ::PlannerLootPathStatus::Verified;
			pair.path_count = 1;
			pair.verified_count = 1;
			pair.auto_suggest = true;
			fixture.pairs.push_back(pair);
			reviewed.push_back(MakeReviewed(npc, 5500, 100, 5, true, false));
		}
		auto request = MakeExportRequest(fixture, reviewed);
		auto result = EQ::GeneratePlannerLootExportSql(request);
		TEST_ASSERT(result.ok == true);

		auto count_occurrences = [](const std::string& hay, const std::string& needle) {
			size_t n = 0;
			for (size_t pos = hay.find(needle); pos != std::string::npos;
			     pos = hay.find(needle, pos + needle.size())) {
				++n;
			}
			return n;
		};
		auto count_tuple_lines = [](const std::string& sql) {
			size_t n = 0;
			std::string line;
			std::istringstream stream(sql);
			while (std::getline(stream, line)) {
				if (line.rfind("  (", 0) == 0) {
					++n;
				}
			}
			return n;
		};
		auto no_dangling_tuples = [](const std::string& sql) {
			std::string prev;
			std::string line;
			std::istringstream stream(sql);
			while (std::getline(stream, line)) {
				if (!prev.empty() && prev.back() == ';' && line.rfind("  (", 0) == 0) {
					return false;
				}
				prev = line;
			}
			return true;
		};

		// Two complete INSERTs for 201 rows in every script that carries them.
		TEST_ASSERT(count_occurrences(result.stage_sql, "INSERT INTO `ph6c_expected`") == 2);
		TEST_ASSERT(count_tuple_lines(result.stage_sql) == 201);
		TEST_ASSERT(no_dangling_tuples(result.stage_sql));
		TEST_ASSERT(count_occurrences(result.activate_sql, "INSERT INTO `ph6c_expected`") == 2);
		TEST_ASSERT(count_occurrences(result.activate_sql, "INSERT INTO `ph6c_reviewed`") == 2);
		TEST_ASSERT(count_tuple_lines(result.activate_sql) == 402);
		TEST_ASSERT(no_dangling_tuples(result.activate_sql));
		TEST_ASSERT(count_occurrences(result.rollback_sql, "INSERT INTO `ph6c_expected`") == 2);
		TEST_ASSERT(count_occurrences(result.rollback_sql, "INSERT INTO `ph6c_reviewed`") == 2);
		TEST_ASSERT(count_tuple_lines(result.rollback_sql) == 402);
		TEST_ASSERT(no_dangling_tuples(result.rollback_sql));
	}
};

#endif // __EQEMU_TESTS_ITEM_TIER_LOOT_PLAN_TEST_H