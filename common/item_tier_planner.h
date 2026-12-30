// ---------------------------------------------------------------------------
// HEROIC_PHASE6: read-only equipment catalog analysis and enrollment planning.
//
// The planner reuses the production Phase 3 catalog machinery (EQ::ItemData,
// EQ::ItemTierCatalog::Build, EQ::EvaluateItemTier, EQ::ParseEnrollableItemId)
// as the single source of truth for classification limits, name generation,
// stat scaling and overflow validation. Nothing here reimplements stat math,
// tier naming or config validation, and nothing here touches a database: the
// CLI feeds loaded rows and the items mapping in, and gets classifications,
// simulations, CSV text and export SQL text out.
//
// Design rules (HEROIC_PHASE6.md):
//   - candidates are validated in batches through the production Build with
//     bisection error isolation, never one full rebuild per item;
//   - the complete proposed catalog is rebuilt once before export;
//   - new eligibility rows always carry allow_new_grants = 0;
//   - export is files-only and fails on missing, conflicting or invalid
//     candidates instead of silently ignoring them.
// ---------------------------------------------------------------------------

#ifndef ITEM_TIER_PLANNER_H
#define ITEM_TIER_PLANNER_H

#include "item_tier.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace EQ {

// ---------------------------------------------------------------------------
// Classification (6A-3). Buckets follow the spec: non-equipment, ammunition,
// charged, GM/status, placeholder/test, empty class/race masks and ambiguous
// items land in exclusion or review buckets. Hand-to-hand (ItemTypeMartial)
// passes the production type whitelist but is never auto-enrolled: it is
// reported as its own bucket.
// ---------------------------------------------------------------------------

enum class PlannerCategory : uint8 {
	Weapon = 0,
	Armor,
	Shield,
	Jewelry,
	Martial, // reported separately; never proposed
	Excluded,
};

const char* PlannerCategoryName(PlannerCategory category);

struct PlannerReviewFlags {
	bool lore = false;              // Lore[0] is '*', '#', '~' or '&'
	bool artifact = false;          // Lore[0] is '#'
	bool no_drop = false;           // NoDrop == 0
	bool gm_like_name = false;      // name carries a GM-like token even when flags are clear
	bool special_effects = false;   // click/proc/worn/focus/scroll/bard effect present
	bool haste = false;             // SkillModValue != 0
	bool special_acquisition = false; // quest flag, tradeskill, deity or faction restrictions
	bool unusual_ratio = false;     // weapon damage/delay ratio outside the review band
	std::vector<std::string> notes; // human-readable extras
};

struct PlannerClassification {
	PlannerCategory category = PlannerCategory::Excluded;
	bool eligible = false;          // passes every hard restriction -> candidate
	std::string exclusion_reason;   // set when category == Excluded
	std::string ineligible_reason;  // set when equipment-shaped but restricted
	PlannerReviewFlags review;
};

// Pure classification of one loaded base definition. Hard restrictions mirror
// the production Build eligibility rules (enrollable id range, common class,
// equipment type whitelist, slots, quantity semantics, GM/status, empty
// class/race masks, placeholder names, weapon damage/delay). Items that pass
// are marked eligible; the production Build remains the final authority.
PlannerClassification ClassifyPlannerItem(const ItemData& item);

// ---------------------------------------------------------------------------
// Profiles (6A-5). Seed maps candidates onto the existing live template
// groups with their existing scaling (never repurposed for different
// scaling). Simulation adds separate candidate groups for non-weapons so
// existing armor stays unchanged; it is simulation-only reporting.
// ---------------------------------------------------------------------------

enum class PlannerProfile : uint8 {
	Seed = 0,
	Simulation,
};

const char* PlannerProfileName(PlannerProfile profile);
bool ParsePlannerProfile(const std::string& text, PlannerProfile& out);

// Proposed template group for a category under a profile; "" when the
// category is never proposed (Martial, Excluded).
std::string PlannerGroupForCategory(PlannerCategory category, PlannerProfile profile);

// New group modifier rows a profile adds on top of the live configuration
// (empty for Seed; the simulation groups for Simulation).
std::vector<ItemTierModifierRow> PlannerProfileExtraModifiers(PlannerProfile profile);

// ---------------------------------------------------------------------------
// Batch validation with error isolation (6A-2).
// ---------------------------------------------------------------------------

struct PlannerCandidate {
	uint32 item_id = 0;
	std::string template_group;
};

struct PlannerBatchResult {
	std::vector<uint32> accepted;            // ids accepted by the production validator
	std::map<uint32, std::string> rejected;  // id -> production error reason
	std::unique_ptr<ItemTierCatalog> proposed; // live rows + every accepted candidate, built once
	std::string error;                       // fatal build error (empty on success)
};

// Validates candidates through EQ::ItemTierCatalog::Build in batches of
// batch_size. A failing batch is bisected down to individual items so each
// rejection carries the production error reason. On success *result.proposed
// holds the complete proposed catalog (live rows preserved as-is, new rows
// with allow_new_grants = 0, plus the profile's extra group modifiers).
PlannerBatchResult ValidatePlannerCandidates(
	const std::vector<ItemTierRow>& tiers,
	const std::vector<ItemTierEligibilityRow>& live_eligibility,
	const std::vector<ItemTierModifierRow>& live_modifiers,
	const std::vector<ItemTierOverrideRow>& live_overrides,
	const std::vector<ItemTierModifierRow>& extra_modifiers,
	const std::vector<PlannerCandidate>& candidates,
	const ItemTierItemLookup& lookup,
	size_t batch_size = 64);

// ---------------------------------------------------------------------------
// Tier simulation (6A-4). Normal/Heroic/Legendary are evaluated from fresh
// base definitions through EQ::EvaluateItemTier; effective numeric fields are
// compared excluding names. Delay, effects, graphics and restrictions are
// never scaled and are preserved by the production evaluator.
// ---------------------------------------------------------------------------

struct PlannerTierSimulation {
	bool ok = false;
	std::string error;
	std::map<ItemTierStat, int64> normal_stats;
	std::map<ItemTierStat, int64> heroic_stats;
	std::map<ItemTierStat, int64> legendary_stats;
	std::vector<ItemTierStat> changed_fields; // stats that differ across tiers
	bool no_improvement = false;  // heroic equals normal on every stat
	bool equal_adjacent = false;  // heroic equals legendary on every stat
	bool regression = false;      // any stat decreased
	bool negative_change = false; // a non-negative stat became negative
	bool zero_damage_weapon = false;
	bool overflow = false;        // production evaluator reported an out-of-range value
	double damage_delay_ratio = 0.0;      // weapons: base damage / delay (delay never scales)
	double damage_relative_change = 0.0;  // (heroic - normal) / normal damage
};

// The item must be enrolled in *catalog (the proposed catalog from
// ValidatePlannerCandidates, or the live catalog for enrolled items).
PlannerTierSimulation SimulatePlannerItem(const ItemTierCatalog& catalog, const ItemData& base, bool weapon);

// ---------------------------------------------------------------------------
// NPC loot association (6A-6): deduplication of raw (npc, item) pairs.
// ---------------------------------------------------------------------------

struct PlannerNpcSource {
	uint32 npc_type_id = 0;
	uint32 item_id = 0;
	double chance = 0.0;            // lootdrop_entries.chance is a float; keep the fraction
	int32 min_expansion = -1;
	int32 max_expansion = -1;
	std::string content_flags;
	std::string content_flags_disabled;
};

// Sorts by (npc_type_id, item_id) and keeps the first row of each duplicate
// pair, so source counts never double-count a loot table referenced twice.
std::vector<PlannerNpcSource> DeduplicateNpcSources(std::vector<PlannerNpcSource> sources);

// ---------------------------------------------------------------------------
// CSV escaping (6A-7): quote fields containing separators and guard
// spreadsheet formula prefixes.
// ---------------------------------------------------------------------------

std::string EscapeCsvField(const std::string& value);

// ---------------------------------------------------------------------------
// Reproducible base-data digest: CRC32 over a canonical per-item
// serialization (id order), so repeated scans of the same data agree.
// ---------------------------------------------------------------------------

struct PlannerDigestState {
	struct Writer {
		uint32 crc = 0xFFFFFFFF;
		void Raw(const void* data, size_t size);
		void Str(const char* value);
		void U8(uint8 value);
		void I8(int8 value);
		void U16(uint16 value);
		void I16(int16 value);
		void U32(uint32 value);
		void I32(int32 value);
	};
	Writer writer;
	void Add(const ItemData& item);
	std::string Finish() const; // hex CRC32
};

// ---------------------------------------------------------------------------
// Export (6B). Files only; never writes to the database. Requires an explicit
// reviewed list and profile, rejects stale or mismatched plans, reports
// already-enrolled rows as unchanged and fails on missing, conflicting or
// invalid candidates.
// ---------------------------------------------------------------------------

struct PlannerExportRequest {
	std::vector<uint32> reviewed_ids; // explicit, sorted, unique; never "all candidates"
	PlannerProfile profile = PlannerProfile::Seed;
	std::string plan_catalog_fingerprint; // recorded by the scan plan
	std::string plan_base_digest;
	std::map<uint32, std::string> plan_candidate_groups; // id -> group from the plan
	std::vector<ItemTierRow> tiers;                     // live configuration
	std::vector<ItemTierEligibilityRow> live_eligibility;
	std::vector<ItemTierModifierRow> live_modifiers;
	std::vector<ItemTierOverrideRow> live_overrides;
	std::string live_catalog_fingerprint;
	std::string live_base_digest;
	ItemTierItemLookup lookup;
};

struct PlannerExportResult {
	bool ok = false;
	std::string error;                 // fatal rejection reason (stale plan, invalid candidates)
	std::vector<uint32> unchanged;     // already enrolled: reported, not exported
	std::vector<std::string> failures; // missing / conflicting / invalid candidates
	std::string preflight_sql;
	std::string enrollment_sql;
	std::string postflight_sql;
	std::string manifest;
	std::string rollback_sql;
};

PlannerExportResult GeneratePlannerExportSql(const PlannerExportRequest& request);

} // namespace EQ

#endif // ITEM_TIER_PLANNER_H