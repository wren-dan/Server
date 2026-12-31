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
#include "item_tier_loot.h" // ItemTierLootRule / ItemTierLootRules for Phase 6C

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <array>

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

// ---------------------------------------------------------------------------
// Phase 6C: NPC loot pair discovery, profile expansion, reviewed-pair export
// and verification. Pure functions only -- the CLI feeds loaded rows and the
// items mapping in, and gets reports, plans and SQL text out. Nothing here
// touches a database.
// ---------------------------------------------------------------------------

// Per-path classification mirroring zone/loot.cpp drop semantics. The
// content filter result is computed by the caller (production
// WorldContentService); classification itself stays pure.
enum class PlannerLootPathStatus : uint8 {
	Verified = 0,        // ordinary local path; guaranteed within its drop rules
	Conditional,         // fractional chance, table probability or drop limits
	ZeroChance,          // chance <= 0: never drops
	ContentRestricted,   // fails production content filtering
};

const char* PlannerLootPathStatusName(PlannerLootPathStatus status);

// One static loot path for an (npc_type_id, item_id) pair. All path details
// are retained until after classification -- deduplication never happens
// here, so a disabled path cannot hide another valid path.
struct PlannerLootSourcePath {
	uint32 npc_type_id = 0;
	uint32 item_id = 0;
	uint32 lootdrop_id = 0;
	uint32 loottable_id = 0;
	double chance = 0.0;        // lootdrop_entries.chance (fractional is meaningful)
	uint8 probability = 0;      // loottable_entries.probability (100 = always selected)
	uint8 droplimit = 0;        // loottable_entries.droplimit
	uint8 mindrop = 0;          // loottable_entries.mindrop
	uint8 multiplier_min = 0;   // loottable_entries.multiplier_min
	bool content_ok = false;    // production content filter result for this path
};

// Classifies one path. Verified requires chance >= 100 with probability 100
// and no drop limits; anything fractional or limited is Conditional (flagged,
// never asserted as guaranteed); chance <= 0 never drops; a content-filter
// failure dominates everything else.
PlannerLootPathStatus ClassifyPlannerLootPath(const PlannerLootSourcePath& path);

// Effective tier counts per 10,000 selected copies through the Phase 4
// resolver. Normal is the remainder, including suppressed tier intervals.
// Conditional on the item dropping -- not per-kill odds.
struct PlannerTierRateCounts {
	uint32 normal = 0;
	uint32 heroic = 0;
	uint32 legendary = 0;
};

PlannerTierRateCounts ComputePlannerTierRates(
	uint32 heroic_bp, uint32 legendary_bp, bool heroic_grant, bool legendary_grant);

// Aggregated candidate: one per exact (npc_type_id, item_id) pair, with every
// source path retained and the best status across paths (a content-restricted
// or zero-chance path never hides a valid one).
struct PlannerNpcPair {
	uint32 npc_type_id = 0;
	uint32 item_id = 0;
	std::vector<PlannerLootSourcePath> paths;
	uint32 path_count = 0;
	uint32 verified_count = 0;
	uint32 conditional_count = 0;
	uint32 zero_chance_count = 0;
	uint32 content_restricted_count = 0;
	PlannerLootPathStatus status = PlannerLootPathStatus::ZeroChance;
	bool auto_suggest = false; // at least one verified ordinary local path

	// NPC context (review only; unset flags are never read as "regular mob").
	std::string npc_name;
	uint8 npc_level = 0;
	bool raid_target = false;
	bool rare_spawn = false;
	std::vector<std::string> spawn_zones; // known spawn zones (review context)
	bool has_live_spawn = false;

	// Item context.
	std::string item_name;
	std::string template_group;
	char lore_marker = 0;
	bool enrolled = false;
	bool item_grants_enabled = false;
	std::vector<uint8> available_tiers; // tiers defined for the item

	// Current Phase 4 rule state (enabled and disabled rows alike).
	bool has_rule = false;
	bool rule_enabled = false;
	uint32 rule_heroic_bp = 0;
	uint32 rule_legendary_bp = 0;

	// Effective rates per 10,000 selected copies for the current rule under
	// the current grant flags (all Normal when there is no rule or grants off).
	PlannerTierRateCounts effective;

	// Profile expansion (never approved automatically).
	std::string profile;
	uint32 proposed_heroic_bp = 0;
	uint32 proposed_legendary_bp = 0;
};

// Context for aggregation: metadata, live rules, tier/item grant flags and
// optional operator profiles. Everything is supplied by the CLI.
struct PlannerPairContext {
	std::map<uint32, std::string> npc_names;
	std::map<uint32, uint8> npc_levels;
	std::map<uint32, bool> npc_raid_targets;
	std::map<uint32, bool> npc_rare_spawns;
	std::map<uint32, std::vector<std::string>> npc_spawn_zones;
	std::map<uint32, std::string> item_names;
	std::map<uint32, std::string> item_groups;      // enrolled template group
	std::map<uint32, char> item_lore_markers;
	std::map<uint32, bool> item_grants;             // item_id -> allow_new_grants
	std::map<uint32, std::vector<uint8>> item_tiers; // tiers defined per item
	std::map<std::pair<uint32, uint32>, ItemTierLootRule> rules; // live rules
	std::map<uint8, bool> tier_grants;              // tier_id -> allow_new_grants

	// Optional operator profiles: exact npc_type_id -> profile name, and
	// profile -> (heroic_bp, legendary_bp). Empty means no expansion.
	std::map<uint32, std::string> npc_profiles;
	std::map<std::string, std::pair<uint32, uint32>> profile_rates;
};

// Groups raw paths into one deterministic candidate per exact pair. Input
// order does not matter: paths are sorted canonically inside each pair and
// pairs by (npc_type_id, item_id).
std::vector<PlannerNpcPair> AggregatePlannerLootPairs(
	std::vector<PlannerLootSourcePath> paths, const PlannerPairContext& context);

// ---------------------------------------------------------------------------
// Operator profile files (strict CSV; nothing is ever auto-approved).
// ---------------------------------------------------------------------------

struct PlannerNpcProfileRow {
	uint32 npc_type_id = 0;
	std::string profile;
};

struct PlannerNpcProfileRateRow {
	std::string profile;
	uint32 heroic_bp = 0;
	uint32 legendary_bp = 0;
};

// Parses "npc_type_id,profile" rows. Exact npc type keys only: wildcard or
// range tokens (*, all, any, -, 100-200) are rejected. Duplicate npc keys are
// rejected. Comments (#) and blank lines are skipped.
bool ParsePlannerNpcProfilesCsv(
	const std::string& text, std::vector<PlannerNpcProfileRow>& out, std::vector<std::string>& errors);

// Parses "profile,heroic_bp,legendary_bp" rows. Rates are validated with the
// Phase 4 bounds (0..10000 each, sum <= 10000). Duplicate profiles rejected.
bool ParsePlannerNpcProfileRatesCsv(
	const std::string& text, std::vector<PlannerNpcProfileRateRow>& out, std::vector<std::string>& errors);

// ---------------------------------------------------------------------------
// Reviewed pairs CSV (strict). Decision columns: approved and
// enable_item_grants, both exactly 0 or 1. Context columns are ignored.
// ---------------------------------------------------------------------------

struct PlannerReviewedPairRow {
	uint32 npc_type_id = 0;
	uint32 item_id = 0;
	uint32 heroic_bp = 0;
	uint32 legendary_bp = 0;
	bool approved = false;
	bool enable_item_grants = false;
	int line_number = 0;
};

bool ParsePlannerReviewedPairsCsv(
	const std::string& text, std::vector<PlannerReviewedPairRow>& out, std::vector<std::string>& errors);

// ---------------------------------------------------------------------------
// Loot export (6C): staged/activated rule batches with MariaDB transaction
// guards. Files only; never applies anything. Existing Phase 4 rules take
// precedence: identical rows are reported unchanged, differing values are
// flagged and skipped -- never overwritten.
// ---------------------------------------------------------------------------

struct PlannerLootExportRequest {
	// Plan recorded by loot-scan; live values recomputed by the CLI.
	std::string plan_schema;
	std::string plan_fingerprint;
	std::string live_fingerprint;
	std::vector<PlannerNpcPair> plan_pairs; // from the plan file
	std::vector<PlannerNpcPair> live_pairs; // fresh re-scan

	std::vector<PlannerReviewedPairRow> reviewed; // parsed reviewed CSV
	std::vector<ItemTierLootRule> live_rules;     // all rules, enabled and disabled
	std::map<uint32, bool> live_item_grants;      // enrolled item_id -> allow_new_grants
	std::map<uint8, bool> tier_grants;            // tier_id -> allow_new_grants

	// Live configuration for whole-ruleset validation through the
	// production Build and ItemTierLootRules::Build.
	std::vector<ItemTierRow> tiers;
	std::vector<ItemTierEligibilityRow> live_eligibility;
	std::vector<ItemTierModifierRow> live_modifiers;
	std::vector<ItemTierOverrideRow> live_overrides;
	ItemTierItemLookup lookup;
};

struct PlannerLootExportResult {
	bool ok = false;
	std::string error;                  // fatal rejection (stale plan, invalid batch)
	std::vector<std::string> failures;  // fatal per-pair rejections
	std::vector<std::string> unchanged; // identical existing rules: already present
	std::vector<std::string> skipped;   // conflicting existing values: flagged, skipped
	std::vector<std::string> not_approved; // reviewed rows left untouched (approved = 0)

	std::string preflight_sql;
	std::string stage_sql;
	std::string activate_sql;
	std::string postflight_sql;
	std::string rollback_sql;
	std::string manifest_json;
	std::string diff_text;

	std::vector<std::string> changed_flags;  // exact item flag changes (0 -> 1 only)
	std::vector<std::string> blocked_items;  // cross-NPC blocked activations
};

PlannerLootExportResult GeneratePlannerLootExportSql(const PlannerLootExportRequest& request);

// ---------------------------------------------------------------------------
// Loot verify: SELECT-only comparison of a manifest against live rows.
// Checks database state only, not whether processes reloaded.
// ---------------------------------------------------------------------------

struct PlannerLootVerifyRequest {
	std::string expect; // "staged" or "active"
	struct ManifestPair {
		uint32 npc_type_id = 0;
		uint32 item_id = 0;
		uint32 heroic_bp = 0;
		uint32 legendary_bp = 0;
		uint8 original_item_grant = 0;
		bool item_grant_flip = false;
	};
	std::vector<ManifestPair> pairs;
	std::map<std::pair<uint32, uint32>, ItemTierLootRule> live_rules;
	std::map<uint32, bool> live_item_grants;
};

struct PlannerLootVerifyResult {
	bool ok = false;
	std::string error;
	std::vector<std::string> mismatches;
};

PlannerLootVerifyResult VerifyPlannerLootBatch(const PlannerLootVerifyRequest& request);

} // namespace EQ

#endif // ITEM_TIER_PLANNER_H