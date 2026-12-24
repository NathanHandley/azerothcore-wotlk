-- MergedWorlds T1488: the Warcraft class of an old character takes the highest level it ever stood at beside any EverQuest class
--
-- Why: before 0563 every EverQuest class had its own level, and the character's level was that of the class played last.  In 0563 the Warcraft class is the Primary
--   and takes the character's level at the first login: whoever last played a low EverQuest class would come back with a low Warcraft class (Nathan, 2026-12-24).
-- What, for each such character:
--   1. a class record (mw_character_class) for the EverQuest class being played, at the level and experience the character has now.  The first login would otherwise
--      make it with the raised level; a record that is there keeps its level (Player::_GetOrAddClassRecord, CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER)
--   2. a record for each EverQuest class set aside, at its own old level and without the import mark, so its spells, skills and gear still come over when it is taken up
--      (the Full reset's pages show a world's classes from the records alone as soon as it has one)
--   3. characters.level and xp: those of the highest old row
--   4. the pages' preselection (mw_character_service_pick, no roles and no alignment): the Warcraft class as the Primary, the EverQuest class being played as the
--      Secondary, as the pages offer every other old character.  With class records and no mw_character row they would offer the Warcraft class's own EverQuest class
--      instead.  Only for characters still marked for the Full reset: they can't log in before it, and the reset deletes these rows and writes the player's choice
--   Talents, abilities, gear, bars, quests and money are not touched.
-- Who: characters without any class record who have not been in the world with 0563 (no mw_character row) and whose highest old row (mod_everquest_characters, the row of
--   "no EverQuest class" too) is above their level.  Nobody goes down.
-- Left alone and counted: characters that were in the world with 0563 already (a second step repairs them), those with a mentorship left on (their level is borrowed),
--   and those with an old level above 80 (only a game master's command gives one).
--
-- Who runs it: DevOps's release path, once per realm, with the mysql client on the CHARACTERS database: after the updates (it needs the class system's tables), server
--   stopped, before players get in.  T1363 (it reads the level) and D606 (it marks for the reset) go first; T1352 before or after.
-- Safe to run again: the marker row in mw_sql_once is written in the same transaction; with it there nothing changes.  If anything does not fit, everything is taken back.
-- The way back: T1488_class_level.undo.sql, before a character's first login.

CREATE TABLE IF NOT EXISTS `mw_sql_once` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time file',
  `done_at` int unsigned NOT NULL COMMENT 'Unix time',
  `rows_changed` int unsigned NOT NULL COMMENT 'What it changed',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB COMMENT='MW-DEV 18.27 1E: one-time SQL that has run (data/sql/mw_golive)';

CREATE TABLE IF NOT EXISTS `mw_golive_class_level` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `old_level` tinyint unsigned NOT NULL COMMENT 'characters.level before',
  `old_xp` int unsigned NOT NULL COMMENT 'characters.xp before',
  `new_level` tinyint unsigned NOT NULL COMMENT 'The highest old row''s level',
  `new_xp` int unsigned NOT NULL COMMENT 'and its experience',
  `played_eqclass` tinyint unsigned NOT NULL COMMENT 'The EverQuest class being played (0: none)',
  `from_eqclass` tinyint unsigned NOT NULL COMMENT 'The old row the level comes from (0: the row of no EverQuest class)',
  `records` tinyint unsigned NOT NULL DEFAULT 0 COMMENT 'Class records written for it',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB COMMENT='MergedWorlds: characters whose Warcraft class took its highest old level at the go-live (T1488)';

DROP PROCEDURE IF EXISTS `mw_class_level`;

DELIMITER //
CREATE PROCEDURE `mw_class_level`()
work: BEGIN
  DECLARE v_due, v_kept, v_played, v_playeddue, v_aside, v_asidedue, v_picks, v_pickdue, v_raised, v_good, v_bad, v_in, v_mentor, v_odd, v_online, v_tables INT DEFAULT 0;
  DECLARE v_text VARCHAR(128);
  DECLARE EXIT HANDLER FOR SQLEXCEPTION
  BEGIN
    ROLLBACK;
    RESIGNAL;
  END;

  IF EXISTS (SELECT 1 FROM `mw_sql_once` WHERE `name` = 'T1488_class_level') THEN
    SELECT 'done before, nothing changed' AS `T1488_class_level`, `rows_changed` FROM `mw_sql_once` WHERE `name` = 'T1488_class_level';
    LEAVE work;
  END IF;

  SELECT COUNT(*) INTO v_tables FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND ((TABLE_NAME = 'mw_character' AND COLUMN_NAME = 'primary_world')
    OR (TABLE_NAME = 'mw_character_class' AND COLUMN_NAME IN ('flags', 'peak_level')) OR (TABLE_NAME = 'mod_everquest_characters' AND COLUMN_NAME = 'eqclass')
    OR (TABLE_NAME = 'mw_character_service_pick' AND COLUMN_NAME = 'role2'));
  IF v_tables <> 5 THEN
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Nothing changed: the class system''s tables are not there yet. Start the new server once first';
  END IF;
  SELECT COUNT(*) INTO v_online FROM `characters` WHERE `online` <> 0;
  IF v_online <> 0 THEN
    SET v_text = CONCAT('Nothing changed: ', v_online, ' characters are marked online. Stop the server first');
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;
  IF EXISTS (SELECT 1 FROM `mw_golive_class_level`) THEN
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Nothing changed: mw_golive_class_level has rows but the marker is missing';
  END IF;

  START TRANSACTION;

  -- Each character's highest old row: the level first, then the experience in it, then the lower class id, so the pick is always the same one.
  -- Without a settings row the class map's second class is the one played, as Live and 0563 take it (the same list as in T1363); a stored 0 stays no class
  DROP TEMPORARY TABLE IF EXISTS `mw_tmp_level`;
  CREATE TEMPORARY TABLE `mw_tmp_level` (`guid` int unsigned NOT NULL, `level` tinyint unsigned NOT NULL, `xp` int unsigned NOT NULL, `top` tinyint unsigned NOT NULL, `topxp` int unsigned NOT NULL,
    `topclass` tinyint unsigned NOT NULL, `played` tinyint unsigned NOT NULL, `seen` tinyint unsigned NOT NULL, `mentor` tinyint unsigned NOT NULL, `odd` tinyint unsigned NOT NULL, PRIMARY KEY (`guid`)) ENGINE=InnoDB;
  INSERT INTO `mw_tmp_level` (`guid`, `level`, `xp`, `top`, `topxp`, `topclass`, `played`, `seen`, `mentor`, `odd`)
  SELECT c.`guid`, c.`level`, c.`xp`, t.`level`, t.`xp`, t.`eqclass`,
    COALESCE(e.`currentSecondaryClass`, CASE c.`class` WHEN 1 THEN 8 WHEN 2 THEN 7 WHEN 3 THEN 9 WHEN 4 THEN 7 WHEN 5 THEN 14 WHEN 6 THEN 1 WHEN 7 THEN 6 WHEN 8 THEN 13 WHEN 9 THEN 13 WHEN 11 THEN 10 ELSE 0 END),
    EXISTS (SELECT 1 FROM `mw_character` m WHERE m.`guid` = c.`guid`) OR EXISTS (SELECT 1 FROM `mw_character_class` k WHERE k.`guid` = c.`guid`),
    COALESCE(e.`mentorshipRole`, 0) <> 0, t.`level` > 80
  FROM `characters` c
  JOIN (SELECT `guid`, `eqclass`, `level`, `xp`, ROW_NUMBER() OVER (PARTITION BY `guid` ORDER BY `level` DESC, `xp` DESC, `eqclass`) AS `place` FROM `mod_everquest_characters`) t
    ON t.`guid` = c.`guid` AND t.`place` = 1
  LEFT JOIN `mod_everquest_character_settings` e ON e.`guid` = c.`guid`
  WHERE t.`level` > c.`level`;

  SELECT COALESCE(SUM(`seen`), 0), COALESCE(SUM(`seen` = 0 AND `mentor`), 0), COALESCE(SUM(`seen` = 0 AND `mentor` = 0 AND `odd`), 0),
    COALESCE(SUM(`seen` = 0 AND `mentor` = 0 AND `odd` = 0), 0), COALESCE(SUM(`seen` = 0 AND `mentor` = 0 AND `odd` = 0 AND `played` <> 0), 0)
    INTO v_in, v_mentor, v_odd, v_due, v_playeddue FROM `mw_tmp_level`;
  SELECT COUNT(*) INTO v_bad FROM `mw_tmp_level` WHERE `seen` = 0 AND `mentor` = 0 AND `odd` = 0 AND (`level` = 0 OR `played` > 16);
  IF v_bad <> 0 THEN
    SET v_text = CONCAT('All taken back: ', v_bad, ' characters with a level or class the game does not have');
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;

  INSERT INTO `mw_golive_class_level` (`guid`, `old_level`, `old_xp`, `new_level`, `new_xp`, `played_eqclass`, `from_eqclass`)
  SELECT `guid`, `level`, `xp`, `top`, `topxp`, `played`, `topclass` FROM `mw_tmp_level` WHERE `seen` = 0 AND `mentor` = 0 AND `odd` = 0;
  SET v_kept = ROW_COUNT();

  -- 1. The class being played: as the first login makes it (CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER), before the level goes up.  Flag 1 (native): its truth is the
  --    live tables, the copy an earlier change left in the old ones is never read
  INSERT INTO `mw_character_class` (`guid`, `world`, `class_key`, `class_id`, `level`, `xp`, `rest_bonus`, `leveltime`, `health`, `power1`, `power2`, `power3`, `power4`, `power5`, `power6`, `power7`,
    `talentGroupsCount`, `activeTalentGroup`, `resettalents_cost`, `resettalents_time`, `created_at`, `flags`)
  SELECT c.`guid`, 5, g.`played_eqclass`, g.`played_eqclass`, c.`level`, c.`xp`, c.`rest_bonus`, c.`leveltime`, c.`health`, c.`power1`, c.`power2`, c.`power3`, c.`power4`, c.`power5`, c.`power6`, c.`power7`,
    c.`talentGroupsCount`, c.`activeTalentGroup`, c.`resettalents_cost`, c.`resettalents_time`, UNIX_TIMESTAMP(), 1
  FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid` WHERE g.`played_eqclass` <> 0;
  SET v_played = ROW_COUNT();

  -- 2. The classes set aside: no mark, so each is brought over from the old tables when it is taken up (Player::QueryClassImport), as without this file
  SELECT COUNT(*) INTO v_asidedue FROM `mw_golive_class_level` g JOIN `mod_everquest_characters` p ON p.`guid` = g.`guid` AND p.`eqclass` <> 0 AND p.`eqclass` <> g.`played_eqclass`;
  INSERT INTO `mw_character_class` (`guid`, `world`, `class_key`, `class_id`, `level`, `xp`, `created_at`, `flags`)
  SELECT p.`guid`, 5, p.`eqclass`, p.`eqclass`, GREATEST(p.`level`, 1), p.`xp`, UNIX_TIMESTAMP(), 0
  FROM `mw_golive_class_level` g JOIN `mod_everquest_characters` p ON p.`guid` = g.`guid` AND p.`eqclass` <> 0 AND p.`eqclass` <> g.`played_eqclass`;
  SET v_aside = ROW_COUNT();

  UPDATE `mw_golive_class_level` g SET g.`records` = (SELECT COUNT(*) FROM `mw_character_class` k WHERE k.`guid` = g.`guid`);

  -- 3. The character's level, which the first login gives the Warcraft class
  UPDATE `characters` c JOIN `mw_golive_class_level` g ON g.`guid` = c.`guid` SET c.`level` = g.`new_level`, c.`xp` = g.`new_xp`;
  SET v_raised = ROW_COUNT();

  -- 4. The preselection: nobody who has picks already (a reset made and not yet logged in)
  SELECT COUNT(*) * 2 INTO v_pickdue FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid`
  WHERE g.`played_eqclass` <> 0 AND c.`at_login` & 0x2000 <> 0 AND NOT EXISTS (SELECT 1 FROM `mw_character_service_pick` s WHERE s.`guid` = g.`guid`);
  INSERT INTO `mw_character_service_pick` (`guid`, `world`, `class_id`, `slot`, `role`, `role2`, `alignment`, `made_at`)
  SELECT g.`guid`, w.`world`, IF(w.`world` = 0, c.`class`, g.`played_eqclass`), IF(w.`world` = 0, 1, 2), 0, 0, 0, UNIX_TIMESTAMP()
  FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid` JOIN (SELECT 0 AS `world` UNION ALL SELECT 5) w
  WHERE g.`played_eqclass` <> 0 AND c.`at_login` & 0x2000 <> 0 AND NOT EXISTS (SELECT 1 FROM `mw_character_service_pick` s WHERE s.`guid` = g.`guid`);
  SET v_picks = ROW_COUNT();

  -- The check: everybody meant is raised, never lowered, and the class being played still has the old level
  SELECT COUNT(*) INTO v_good FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid` AND c.`level` = g.`new_level` AND c.`xp` = g.`new_xp`
    LEFT JOIN `mw_character_class` k ON k.`guid` = g.`guid` AND k.`world` = 5 AND k.`class_key` = g.`played_eqclass`
  WHERE g.`new_level` > g.`old_level` AND (g.`played_eqclass` = 0 OR (k.`level` = g.`old_level` AND k.`xp` = g.`old_xp`));
  IF v_kept <> v_due OR v_raised <> v_due OR v_good <> v_due OR v_played <> v_playeddue OR v_aside <> v_asidedue OR v_picks <> v_pickdue THEN
    SET v_text = CONCAT('All taken back: due ', v_due, ' kept ', v_kept, ' raised ', v_raised, ' good ', v_good, '; played ', v_playeddue, ' ', v_played, '; aside ', v_asidedue, ' ', v_aside, '; picks ', v_pickdue, ' ', v_picks);
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;

  INSERT INTO `mw_sql_once` (`name`, `done_at`, `rows_changed`) VALUES ('T1488_class_level', UNIX_TIMESTAMP(), v_due);
  COMMIT;

  SELECT 'done' AS `T1488_class_level`, v_due AS `raised`, v_played AS `played_classes_kept`, v_aside AS `classes_set_aside`, v_picks DIV 2 AS `preselected`, v_in AS `left_alone_was_in_0563`, v_mentor AS `left_alone_mentorship`, v_odd AS `left_alone_over_80`,
    (SELECT COUNT(*) FROM `mw_golive_class_level` WHERE `new_level` >= 60) AS `now_60_or_more`, (SELECT COUNT(*) FROM `mw_golive_class_level` WHERE `from_eqclass` = 0) AS `from_no_eqclass`,
    (SELECT COUNT(*) FROM `mw_golive_class_level` WHERE `from_eqclass` <> 0 AND `from_eqclass` = `played_eqclass`) AS `from_the_played_class`,
    (SELECT COUNT(*) FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid` WHERE c.`deleteInfos_Account` IS NOT NULL) AS `deleted_ones`,
    (SELECT COUNT(*) FROM `mw_golive_class_level` g JOIN `characters` c ON c.`guid` = g.`guid` JOIN `mod_everquest_characters` p ON p.`guid` = g.`guid` AND p.`eqclass` = g.`from_eqclass`
      WHERE p.`class` <> c.`class`) AS `from_another_warcraft_class`;
END//
DELIMITER ;

CALL `mw_class_level`();
DROP PROCEDURE `mw_class_level`;
DROP TEMPORARY TABLE IF EXISTS `mw_tmp_level`;
