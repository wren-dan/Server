-- ============================================================================
-- HEROIC_PHASE3: database-driven equipment template configuration
--
-- REQUIRED -- apply before the Phase 3 binaries start. The server fails
-- startup visibly (with a specific error) if these tables are missing or the
-- configuration inside them is invalid.
--
-- Replaces the hard-coded item 5500 tier table in common/item_tier.h with
-- four configuration tables. Operators enroll eligible weapons/armor and tune
-- Heroic/Legendary bonuses purely through SQL plus a coordinated restart.
-- The base `items` table is NOT modified; item ID + raw tier byte remain the
-- persistent identity (character_inventory.item_tier from Phase 2A and
-- character_corpse_items(_backup).item_tier from Phase 2B are untouched).
--
-- Preflight (tables must not exist yet; if any row comes back, stop and
-- investigate a partial apply before continuing):
--
--   SELECT table_name FROM information_schema.tables
--    WHERE table_schema = DATABASE()
--      AND table_name IN ('item_tiers', 'item_tier_eligibility',
--                         'item_tier_modifiers', 'item_tier_overrides');
--
-- Apply:
--
--   mysql -u <user> -p <database> < utils/sql/git/required/2026_12_28_item_tier_config.sql
--
-- Verify (seeded counts must be 2 / 3 / 8 / 1 on a fresh database):
--
--   SELECT 'item_tiers'            AS tbl, COUNT(*) AS rows_ FROM item_tiers
--   UNION ALL SELECT 'item_tier_eligibility', COUNT(*) FROM item_tier_eligibility
--   UNION ALL SELECT 'item_tier_modifiers',   COUNT(*) FROM item_tier_modifiers
--   UNION ALL SELECT 'item_tier_overrides',   COUNT(*) FROM item_tier_overrides;
--
-- Reapplication is safe: CREATE TABLE IF NOT EXISTS plus INSERT IGNORE mean
-- existing rows (including operator-customized settings) are never overwritten.
--
-- Rollback -- only after auditing that no stored tiers depend on these rules.
-- Disabling a tier or item must NOT delete its definition while copies are
-- issued: set allow_new_grants = 0 instead (existing inventory, corpse
-- recovery and inspection links keep working; only new grants are refused).
-- Audit stored tiers first:
--
--   SELECT 'inventory' AS src, item_tier, COUNT(*) FROM character_inventory          GROUP BY item_tier
--   UNION ALL SELECT 'corpse',        item_tier, COUNT(*) FROM character_corpse_items        GROUP BY item_tier
--   UNION ALL SELECT 'corpse_backup', item_tier, COUNT(*) FROM character_corpse_items_backup GROUP BY item_tier;
--
-- Only when every count above shows item_tier = 0 (no issued tiers anywhere)
-- is deletion safe:
--
--   DROP TABLE IF EXISTS `item_tier_overrides`;
--   DROP TABLE IF EXISTS `item_tier_modifiers`;
--   DROP TABLE IF EXISTS `item_tier_eligibility`;
--   DROP TABLE IF EXISTS `item_tiers`;
-- ============================================================================

-- Tier definitions. tier_id 1 = Heroic and 2 = Legendary are the only values
-- the server supports (0 = unmodified base is implicit, not configurable).
-- name_prefix is used to generate display names "<prefix> <base name>"; it
-- must be unique and must keep every generated name <= 63 bytes and unique
-- per item across all tiers including Normal.
CREATE TABLE IF NOT EXISTS `item_tiers` (
    `tier_id` tinyint unsigned NOT NULL,
    `name_prefix` varchar(32) NOT NULL COLLATE 'latin1_swedish_ci',
    `allow_new_grants` tinyint unsigned NOT NULL DEFAULT 1,
    PRIMARY KEY (`tier_id`) USING BTREE,
    UNIQUE INDEX `uq_item_tiers_name_prefix` (`name_prefix`) USING BTREE
)
COLLATE='latin1_swedish_ci'
ENGINE=InnoDB;

-- Explicit enrollment. An item is only tierable when listed here; template
-- groups select which modifier rows apply. allow_new_grants gates NEW grants
-- only (it never degrades already-stored copies).
CREATE TABLE IF NOT EXISTS `item_tier_eligibility` (
    `item_id` int unsigned NOT NULL,
    `template_group` varchar(32) NOT NULL COLLATE 'latin1_swedish_ci',
    `allow_new_grants` tinyint unsigned NOT NULL DEFAULT 1,
    PRIMARY KEY (`item_id`) USING BTREE,
    INDEX `ix_item_tier_eligibility_template_group` (`template_group`) USING BTREE
)
COLLATE='latin1_swedish_ci'
ENGINE=InnoDB;

-- Group-level stat multipliers in integer basis points (10000 = unchanged).
-- Only positive base stat values are scaled; zero/negative stay unchanged.
-- Round-half-up: scaled = (base * bp + 5000) / 10000.
CREATE TABLE IF NOT EXISTS `item_tier_modifiers` (
    `template_group` varchar(32) NOT NULL COLLATE 'latin1_swedish_ci',
    `tier_id` tinyint unsigned NOT NULL,
    `stat` varchar(16) NOT NULL COLLATE 'latin1_swedish_ci',
    `multiplier_bp` int NOT NULL,
    PRIMARY KEY (`template_group`, `tier_id`, `stat`) USING BTREE,
    INDEX `ix_item_tier_modifiers_tier_id` (`tier_id`) USING BTREE
)
COLLATE='latin1_swedish_ci'
ENGINE=InnoDB;

-- Per-item exact signed final values, applied AFTER scaling. A missing row
-- inherits the scaled value; an explicit 0 is meaningful for signed fields.
-- Damage overrides must stay in [1, 255] (weapons keep positive damage).
CREATE TABLE IF NOT EXISTS `item_tier_overrides` (
    `item_id` int unsigned NOT NULL,
    `tier_id` tinyint unsigned NOT NULL,
    `stat` varchar(16) NOT NULL COLLATE 'latin1_swedish_ci',
    `final_value` int NOT NULL,
    PRIMARY KEY (`item_id`, `tier_id`, `stat`) USING BTREE,
    INDEX `ix_item_tier_overrides_tier_id` (`tier_id`) USING BTREE
)
COLLATE='latin1_swedish_ci'
ENGINE=InnoDB;

-- ----------------------------------------------------------------------------
-- Seed: the Phase 3 acceptance test configuration (spec HEROIC_PHASE3.md).
-- INSERT IGNORE keeps operator-customized settings on reapplication.
--
-- Expected results after restart (base values verified against the local
-- items dump):
--   5500 Short Sword of the Ykesha   damage 8 / delay 24
--        Heroic    10 / 24   (Damage x12500)
--        Legendary 12 / 24   (Damage x15000)
--   4309 Mithril Breastplate         AC 17, HP 30
--        Heroic    AC 21, HP 45   (AC x12500, HP x15000)
--        Legendary AC 26, HP 60   (AC x15000, HP x20000)
--   3151 Breastplate of Ro           AC 20, AStr 4
--        Heroic    AC 25, AStr 5   (AC x12500, AStr x12500)
--        Legendary AC 30, AStr 7   (AC x15000 -> scaled 6, override 7 wins)
-- ----------------------------------------------------------------------------

INSERT IGNORE INTO `item_tiers` (`tier_id`, `name_prefix`, `allow_new_grants`) VALUES
    (1, 'Heroic', 1),
    (2, 'Legendary', 1);

INSERT IGNORE INTO `item_tier_eligibility` (`item_id`, `template_group`, `allow_new_grants`) VALUES
    (5500, 'weapon', 1),
    (4309, 'armor', 1),
    (3151, 'armor', 1);

INSERT IGNORE INTO `item_tier_modifiers` (`template_group`, `tier_id`, `stat`, `multiplier_bp`) VALUES
    ('weapon', 1, 'Damage', 12500),
    ('weapon', 2, 'Damage', 15000),
    ('armor',  1, 'AC',     12500),
    ('armor',  2, 'AC',     15000),
    ('armor',  1, 'HP',     15000),
    ('armor',  2, 'HP',     20000),
    ('armor',  1, 'AStr',   12500),
    ('armor',  2, 'AStr',   15000);

INSERT IGNORE INTO `item_tier_overrides` (`item_id`, `tier_id`, `stat`, `final_value`) VALUES
    (3151, 2, 'AStr', 7);