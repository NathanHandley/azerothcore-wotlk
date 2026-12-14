-- MergedWorlds Meta Progression, MW-DEV chunk 30-M3b-core (Lane slots64 PROPOSAL C0d, Integrator T1176): the 128-slot Meta stat register.
-- The stat columns keep their type: TINYINT UNSIGNED already holds every id 0-255, so ids 32-77 (and later ids up to 127) need no type change.
-- Only the column comment of mw_meta_node_effect.stat changes to the new ranges (it named 1-31).  The server's validator is the judge of an id:
-- registered ids are 1-15, 17-20, 22, 25, 26, 28, 29, 31 (kept), 32-56 (stats) and 64-77 (keystones); 16 and 24 are retired, 21, 23, 27 and 30
-- free since T1192, 57-63 and 78-127 free.
--
-- Safe to run again (Updates.Redundancy): MODIFY COLUMN with the same type, NOT NULL and a new comment changes no row and no data; it runs only
-- while the table exists (information_schema, the house pattern).

SET @mw_has_effect := (SELECT COUNT(*) FROM `information_schema`.`TABLES` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'mw_meta_node_effect');
SET @mw_sql := IF(@mw_has_effect > 0,
    'ALTER TABLE `mw_meta_node_effect` MODIFY COLUMN `stat` TINYINT UNSIGNED NOT NULL COMMENT ''Meta stat id (30-M3b register: 1-15, 17-20, 22, 25, 26, 28, 29, 31, 32-56 stats, 64-77 keystones; 16, 24 retired; 21, 23, 27, 30, 57-63, 78-127 free)''',
    'SELECT 1');
PREPARE mw_stmt FROM @mw_sql;
EXECUTE mw_stmt;
DEALLOCATE PREPARE mw_stmt;
