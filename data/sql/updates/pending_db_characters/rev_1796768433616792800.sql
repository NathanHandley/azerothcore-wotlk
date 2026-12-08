--
-- MergedWorlds class system, W2b extra item O-161 with O-221 (MW-DEV): a one-time recompute of the statistic "Most gold ever owned"
-- (achievement 334, a counter (flags 0x1, statistics category 140), criteria 4224: the only criteria of type 86
-- ACHIEVEMENT_CRITERIA_TYPE_HIGHEST_GOLD_VALUE_OWNED in Achievement_Criteria.dbc; achievement_criteria_dbc has no type-86 rows).
--
-- O-221: the counter is the current gold or the counter, whichever is higher; a missing row counts as 0.  characters.money is saved in the own form
-- by both saves (Player::_ApplyGameFormOwnValues in the full save and in SaveGoldToDB), so it is the real own gold.
--
-- 1. A character with gold and no row gets one: counter = its gold.  2. A counter below the gold is raised to it.  A counter is never lowered.
-- Achievement 334 is a counter: it never completes (AchievementMgr::IsCompletedCriteria, CompletedCriteriaFor), so no row written here completes or
-- awards anything.  The rows load with the character's achievement progress at its next login, as any row; the next change of money updates them.
--
-- Additive only, safe to run again: the INSERT skips a character that has the row (NOT EXISTS, and IGNORE on the primary key guid, criteria) and the
-- UPDATE changes only a counter below the gold, so a second run changes nothing.  No table is made, altered or dropped.  Run by the updater at
-- startup, before any character logs in.

INSERT IGNORE INTO `character_achievement_progress` (`guid`, `criteria`, `counter`, `date`)
SELECT c.`guid`, 4224, c.`money`, UNIX_TIMESTAMP()
  FROM `characters` AS c
 WHERE c.`money` > 0
   AND NOT EXISTS (SELECT 1 FROM `character_achievement_progress` AS cap WHERE cap.`guid` = c.`guid` AND cap.`criteria` = 4224);

UPDATE `character_achievement_progress` AS cap
  JOIN `characters` AS c ON c.`guid` = cap.`guid`
   SET cap.`counter` = c.`money`, cap.`date` = UNIX_TIMESTAMP()
 WHERE cap.`criteria` IN (4224)
   AND c.`money` > cap.`counter`;
