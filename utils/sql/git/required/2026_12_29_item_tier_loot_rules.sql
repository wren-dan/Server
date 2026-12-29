-- ============================================================================
-- HEROIC_PHASE4: database-driven NPC equipment tier generation
--
-- REQUIRED -- apply before the Phase 4 binaries start. Unlike the Phase 3
-- catalog migration, a missing or invalid configuration here is NOT fatal:
-- the zone logs the offending key/reason and disables automatic tier rolls
-- for that process (all other loot behavior is unchanged).
--
-- One row per (npc_type_id, item_id) pair. When an ordinary, explicitly
-- eligible NPC loot-table entry for that exact pair survives drop selection,
-- its equipment tier is rolled ONCE at NPC corpse creation from the two
-- integer basis-point rates:
--
--   legendary_bp : probability of Legendary (tier 2), draws [0, legendary_bp)
--   heroic_bp    : probability of Heroic (tier 1), draws [legendary_bp,
--                  legendary_bp + heroic_bp)
--   everything else is Normal (tier 0) -- conditional on the item dropping.
--
-- Both rates are in [0, 10000] and their sum must be at most 10000.
-- `enabled` defaults to 0: the rollout ships dark. A rule only takes effect
-- when enabled = 1 AND the item is enrolled in the Phase 3 catalog
-- (item_tier_eligibility). Grant flags (item_tier_eligibility.
-- allow_new_grants, item_tiers.allow_new_grants) are rechecked at roll time;
-- a disabled tier's probability falls to Normal and is never redistributed.
--
-- No wildcard rows, no new tier ids, no Phase 3 table changes. Example
-- activation SQL lives in HEROIC_PHASE4_OPERATOR.md, NOT here: this required
-- migration only creates the (initially empty) table.
--
-- Preflight (must not exist yet; if a row comes back, investigate a partial
-- apply before continuing):
--
--   SELECT table_name FROM information_schema.tables
--    WHERE table_schema = DATABASE()
--      AND table_name = 'item_tier_loot_rules';
--
-- Apply:
--
--   mysql -u <user> -p <database> < utils/sql/git/required/2026_12_29_item_tier_loot_rules.sql
--
-- Verify (an empty table is the expected, correct state):
--
--   SELECT COUNT(*) FROM `item_tier_loot_rules`;   -- 0
--
-- Reapplication is safe: CREATE TABLE IF NOT EXISTS only.
--
-- Rollback -- the table holds no character data and no base item changes, so
-- rollback is just deletion of the rule rows (or the table):
--
--   DELETE FROM `item_tier_loot_rules`;            -- disable all rolls
--   -- or, after a coordinated restart with no rules in use:
--   DROP TABLE IF EXISTS `item_tier_loot_rules`;
--
-- Stored tiers on already-issued copies are never touched by this table:
-- removing or disabling a rule only stops NEW corpse rolls. Audit stored
-- copies the same way as Phase 3 if in doubt:
--
--   SELECT 'inventory' AS src, item_tier, COUNT(*) FROM character_inventory GROUP BY item_tier
--   UNION ALL SELECT 'corpse', item_tier, COUNT(*) FROM character_corpse_items GROUP BY item_tier
--   UNION ALL SELECT 'corpse_backup', item_tier, COUNT(*) FROM character_corpse_items_backup GROUP BY item_tier;
-- ============================================================================

CREATE TABLE IF NOT EXISTS `item_tier_loot_rules` (
    `npc_type_id` int unsigned NOT NULL,
    `item_id` int unsigned NOT NULL,
    `heroic_bp` int unsigned NOT NULL DEFAULT 0,
    `legendary_bp` int unsigned NOT NULL DEFAULT 0,
    `enabled` tinyint unsigned NOT NULL DEFAULT 0,
    PRIMARY KEY (`npc_type_id`, `item_id`) USING BTREE
)
COLLATE='latin1_swedish_ci'
ENGINE=InnoDB;