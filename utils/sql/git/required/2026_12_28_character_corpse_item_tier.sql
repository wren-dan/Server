-- ---------------------------------------------------------------------------
-- HEROIC_PHASE2B: persistent item tiers for player corpses.
--
-- Adds the item_tier column to character_corpse_items and
-- character_corpse_items_backup. The server code uses these to persist the
-- tier of each item on a player corpse (0 = Normal, 1 = Heroic, 2 = Legendary;
-- see common/item_tier.h). Existing rows keep the column default (0 = Normal),
-- so no data backfill is required and all pre-existing corpses and their items
-- behave exactly as before.
--
-- This is a REQUIRED migration: the server code reads and writes these columns
-- on every player corpse save/load, including corpse backups and corpse
-- restoration. Apply it BEFORE starting a binary built with the Phase 2B
-- changes, otherwise corpse item saves/loads will fail.
--
-- Preflight (both tables must exist and must NOT yet have the column):
--   SELECT TABLE_NAME, COLUMN_NAME
--     FROM information_schema.COLUMNS
--    WHERE TABLE_SCHEMA = DATABASE()
--      AND TABLE_NAME IN ('character_corpse_items', 'character_corpse_items_backup')
--      AND COLUMN_NAME = 'item_tier';
--   -- Expected: 0 rows (column not present yet).
--
-- Apply manually (do not apply automatically to a live database):
--   mysql -u <user> -p <database> < utils/sql/git/required/2026_12_28_character_corpse_item_tier.sql
--
-- Verify (each table must show item_tier: tinyint unsigned, NOT NULL, default 0):
--   SHOW COLUMNS FROM `character_corpse_items` LIKE 'item_tier';
--   SHOW COLUMNS FROM `character_corpse_items_backup` LIKE 'item_tier';
--
-- Row counts must be unchanged by this migration (ADD COLUMN preserves rows
-- and the (corpse_id, equip_slot) primary keys):
--   SELECT COUNT(*) FROM `character_corpse_items`;
--   SELECT COUNT(*) FROM `character_corpse_items_backup`;
--
-- Rollback (requires reverting the server binary to a pre-Phase-2B build,
-- because the old code does not know about these columns and the new code
-- cannot run without them):
--   ALTER TABLE `character_corpse_items` DROP COLUMN `item_tier`;
--   ALTER TABLE `character_corpse_items_backup` DROP COLUMN `item_tier`;
--
-- Note: DROP COLUMN discards any stored tier values. Items whose tier column
-- is removed revert to Normal behavior on the next corpse load/loot.
-- ---------------------------------------------------------------------------

ALTER TABLE `character_corpse_items`
    ADD COLUMN `item_tier` tinyint unsigned NOT NULL DEFAULT 0 AFTER `serialnumber`;

ALTER TABLE `character_corpse_items_backup`
    ADD COLUMN `item_tier` tinyint unsigned NOT NULL DEFAULT 0 AFTER `serialnumber`;