-- MergedWorlds devops (plan 22): the rollover window.  For a while two world processes of one realm run: the realm, and the
-- OUTGOING process of the old release, which keeps the players it has.  `sunset` is set by the realm's owner once it is in sunset
-- mode (only then may another process claim the realm beside it); `outgoing` and `outgoing_epoch` name the process that stays.
-- Additive: a server that knows none of this never reads the columns.  Written so that it can run on a table that has them already
-- or on a database without the table (a world server that is the realm makes the table, and adds the columns, when it finds them missing).
SET @mw_has := (SELECT COUNT(*) FROM information_schema.columns WHERE table_schema = DATABASE() AND table_name = 'mw_release_owner' AND column_name = 'outgoing');
SET @mw_table := (SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'mw_release_owner');
SET @mw_sql := IF(@mw_table = 1 AND @mw_has = 0,
  'ALTER TABLE `mw_release_owner` ADD COLUMN `sunset` TINYINT UNSIGNED NOT NULL DEFAULT 0, ADD COLUMN `outgoing` VARCHAR(64) NOT NULL DEFAULT '''', ADD COLUMN `outgoing_epoch` INT UNSIGNED NOT NULL DEFAULT 0',
  'SET @mw_none := 0');
PREPARE mw_stmt FROM @mw_sql;
EXECUTE mw_stmt;
DEALLOCATE PREPARE mw_stmt;
