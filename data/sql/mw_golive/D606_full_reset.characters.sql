-- MW-DEV 18.27 1E (D606): every character that exists now gets the Full reset once (characters.at_login 0x2000, MW_AT_LOGIN_FULL_RESET)
--
-- Who runs it: DevOps's release path, once per realm, on the CHARACTERS database: after the updates (it reads mw_character), before players get in.
--   Nobody may be in the world: an online character's save writes at_login from memory and would take the flag off again.
--   mysql <characters database> < D606_full_reset.characters.sql
-- The server's updater never reads this folder: it is in no updates_include row and in no module.
--
-- Safe to run again: the marker row 'D606_full_reset' in mw_sql_once is written in the same transaction as the flags.  With the marker there nothing
-- changes, so nobody who has done the reset gets the flag again.  The marker is only written when every character meant has the flag, so a run that
-- broke off leaves none, and the next run does the whole job.
--
-- Who gets it: every character, also:
--   deleted ones (deleteInfos_*): the flag does nothing while they are deleted, and a restored one would otherwise come back without the reset
--   the auction house bot's: it never logs in (mod-ah-bot-plus makes it in memory), so the flag means nothing to it
-- Who is left out: characters made by the five creation screens (mw_character.flags 0x40, MW_CHARACTER_FLAG_SET_AT_CREATE): they chose everything the
--   reset asks for.  Before players get in there are none
--
-- Output: one line before and one after.  After a FIRST run still_without must be 0; after a later run it counts the characters that have done the reset

-- Outside the transaction: a CREATE TABLE commits by itself
CREATE TABLE IF NOT EXISTS `mw_sql_once` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time file',
  `done_at` int unsigned NOT NULL COMMENT 'Unix time',
  `rows_changed` int unsigned NOT NULL COMMENT 'What it changed',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB COMMENT='MW-DEV 18.27 1E: one-time SQL that has run (data/sql/mw_golive)';

SELECT 'before' AS `D606`, COUNT(*) AS `characters`, COALESCE(SUM(m.`flags` & 0x40 <> 0), 0) AS `left_out`, COALESCE(SUM(c.`deleteInfos_Account` IS NOT NULL), 0) AS `deleted`,
  COALESCE(SUM(c.`at_login` & 0x2000 <> 0), 0) AS `flagged`, (SELECT COUNT(*) FROM `mw_sql_once` WHERE `name` = 'D606_full_reset') AS `done_before`
FROM `characters` c LEFT JOIN `mw_character` m ON m.`guid` = c.`guid`;

START TRANSACTION;

UPDATE `characters` c LEFT JOIN `mw_character` m ON m.`guid` = c.`guid`
SET c.`at_login` = c.`at_login` | 0x2000
WHERE COALESCE(m.`flags`, 0) & 0x40 = 0
  AND NOT EXISTS (SELECT 1 FROM `mw_sql_once` WHERE `name` = 'D606_full_reset');

SET @D606_changed = ROW_COUNT();

INSERT IGNORE INTO `mw_sql_once` (`name`, `done_at`, `rows_changed`)
SELECT 'D606_full_reset', UNIX_TIMESTAMP(), GREATEST(@D606_changed, 0) FROM DUAL
WHERE NOT EXISTS (SELECT 1 FROM `characters` c LEFT JOIN `mw_character` m ON m.`guid` = c.`guid`
  WHERE COALESCE(m.`flags`, 0) & 0x40 = 0 AND c.`at_login` & 0x2000 = 0);

COMMIT;

SELECT 'after' AS `D606`, COUNT(*) AS `characters`, COALESCE(SUM(c.`at_login` & 0x2000 <> 0), 0) AS `flagged`,
  COALESCE(SUM(COALESCE(m.`flags`, 0) & 0x40 = 0 AND c.`at_login` & 0x2000 = 0), 0) AS `still_without`,
  (SELECT `rows_changed` FROM `mw_sql_once` WHERE `name` = 'D606_full_reset') AS `changed_by_the_first_run`,
  (SELECT FROM_UNIXTIME(`done_at`) FROM `mw_sql_once` WHERE `name` = 'D606_full_reset') AS `first_run_at`
FROM `characters` c LEFT JOIN `mw_character` m ON m.`guid` = c.`guid`;
