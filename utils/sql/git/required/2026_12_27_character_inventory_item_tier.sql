-- ---------------------------------------------------------------------------
-- HEROIC_PHASE2A: persistent item tiers for character inventory.
--
-- Adds the character_inventory.item_tier column used by the server to persist
-- each inventory item's tier (0 = Normal, 1 = Heroic, 2 = Legendary; see
-- common/item_tier.h). Existing rows keep the column default (0 = Normal), so
-- no data backfill is required and all pre-existing items behave exactly as
-- before.
--
-- This is a REQUIRED migration: the server code reads and writes this column
-- on every character inventory save/load. Apply it BEFORE starting a binary
-- built with the Phase 2A changes, otherwise inventory saves will fail.
--
-- Apply manually (do not apply automatically to a live database):
--   mysql -u <user> -p <database> < utils/sql/git/required/2026_12_27_character_inventory_item_tier.sql
--
-- Verify:
--   SHOW COLUMNS FROM `character_inventory` LIKE 'item_tier';
--
-- Rollback (requires reverting the server binary to a pre-Phase-2A build,
-- because the old code does not know about this column and the new code
-- cannot run without it):
--   ALTER TABLE `character_inventory` DROP COLUMN `item_tier`;
--
-- Note: DROP COLUMN discards any stored tier values. Items whose tier column
-- is removed revert to Normal behavior on the next load.
-- ---------------------------------------------------------------------------

ALTER TABLE `character_inventory`
    ADD COLUMN `item_tier` tinyint unsigned NOT NULL DEFAULT 0 AFTER `initialserial`;