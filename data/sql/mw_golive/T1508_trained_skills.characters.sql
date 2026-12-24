-- MergedWorlds T1508: an old character's trained weapon skills, Defense and Unarmed count for the character, not for the one EverQuest class it learned them with
--
-- Why: before 0563 these values were stored with each EverQuest class.  The rule (D221, 2026-12-03) is that they are the character's: a class starts from the greatest value the
--   character has for the line in any class.  The server keeps the rule for the rows it knows (character_skills, mw_character_class_skill); it reads the old table
--   (mod_everquest_character_class_skills) only for an EverQuest class that is taken up again.  A character that never takes that class up would keep the low value.
-- What: for each character and line, the greatest old value goes into mw_character_class_skill as one row that belongs to no class (world 255, class_key 0), if it is higher than
--   every value the server knows already.  No row is changed or taken away.  The server does the rest by itself: Player::_LoadParkedSkillBest reads the greatest row of any class at the
--   login, _LoadSkills and SetSkill raise the live line to it, and what is shown and used stays held at 5 x the level.  No class ever takes that row up or parks into it.
-- The 17 lines are those of the server's own list (MWClassOwnership.cpp, SkillLine.dbc's weapon category without Dual Wield).
-- Way back: T1508_trained_skills.undo.sql takes out exactly the rows added here.  A character that has logged in since keeps the raised value (the server saves it as its own); that is
--   accepted, because the value is the character's by the rule (Integrator, 2026-12-24).
-- Who runs it: DevOps's release path, with the mysql client on the CHARACTERS database, server STOPPED.  Safe to run again.  It doesn't need T1488's files, before or after it.
-- This file writes.  The count alone, without writing anything, is T1508_trained_skills_count.sql (the same text, called with 0).

DROP PROCEDURE IF EXISTS `mw_trained_skill`;

DELIMITER //
CREATE PROCEDURE `mw_trained_skill`(IN p_write TINYINT)
work: BEGIN
  DECLARE v_due, v_who, v_shown, v_shown_who, v_defense, v_weapon, v_half, v_raised, v_absent, v_done, v_online, v_tables, v_marker INT DEFAULT 0;
  DECLARE v_text VARCHAR(128);
  DECLARE EXIT HANDLER FOR SQLEXCEPTION
  BEGIN
    ROLLBACK;
    RESIGNAL;
  END;

  SELECT COUNT(*) INTO v_tables FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND ((TABLE_NAME = 'mw_character_class_skill' AND COLUMN_NAME IN ('guid', 'world', 'class_key', 'skill', 'value', 'max'))
    OR (TABLE_NAME = 'mod_everquest_character_class_skills' AND COLUMN_NAME IN ('guid', 'eqclass', 'skill', 'value', 'max')));
  IF v_tables <> 11 THEN
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Nothing changed: the skill tables do not look as expected';
  END IF;
  SELECT COUNT(*) INTO v_marker FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_sql_once';
  IF v_marker = 1 THEN
    IF EXISTS (SELECT 1 FROM `mw_sql_once` WHERE `name` = 'T1508_trained_skills') THEN
      SELECT 'done before, nothing changed' AS `T1508_trained_skills`, `rows_changed` FROM `mw_sql_once` WHERE `name` = 'T1508_trained_skills';
      LEAVE work;
    END IF;
  END IF;
  SELECT COUNT(*) INTO v_online FROM `characters` WHERE `online` <> 0;
  IF p_write <> 0 AND v_online <> 0 THEN
    SET v_text = CONCAT('Nothing changed: ', v_online, ' characters are marked online. Stop the server first');
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;

  START TRANSACTION;
  DROP TEMPORARY TABLE IF EXISTS `mw_tmp_skill`;
  CREATE TEMPORARY TABLE `mw_tmp_skill` (`guid` int unsigned NOT NULL, `skill` smallint unsigned NOT NULL, `best` smallint unsigned NOT NULL COMMENT 'the greatest old value',
    `max` smallint unsigned NOT NULL, `held` smallint unsigned NOT NULL DEFAULT 0 COMMENT 'the live value', `is_live` tinyint unsigned NOT NULL DEFAULT 0, `parked` smallint unsigned NOT NULL DEFAULT 0,
    `level_max` smallint unsigned NOT NULL, PRIMARY KEY (`guid`, `skill`)) ENGINE=InnoDB;
  INSERT INTO `mw_tmp_skill` (`guid`, `skill`, `best`, `max`, `level_max`)
  SELECT s.`guid`, s.`skill`, MAX(s.`value`), MAX(s.`max`), MAX(c.`level`) * 5 FROM `mod_everquest_character_class_skills` s JOIN `characters` c ON c.`guid` = s.`guid`
  WHERE s.`skill` IN (43, 44, 45, 46, 54, 55, 95, 136, 160, 162, 172, 173, 176, 226, 228, 229, 473) GROUP BY s.`guid`, s.`skill`;
  UPDATE `mw_tmp_skill` t JOIN `character_skills` l ON l.`guid` = t.`guid` AND l.`skill` = t.`skill` SET t.`held` = l.`value`, t.`is_live` = 1;
  UPDATE `mw_tmp_skill` t JOIN (SELECT `guid`, `skill`, MAX(`value`) AS `best` FROM `mw_character_class_skill` GROUP BY `guid`, `skill`) p ON p.`guid` = t.`guid` AND p.`skill` = t.`skill` SET t.`parked` = p.`best`;
  DELETE FROM `mw_tmp_skill` WHERE `best` <= GREATEST(`held`, `parked`, 1);

  -- What a player sees: a live line whose value, held at 5 x the level, goes up at the next login
  SELECT COUNT(*), COUNT(DISTINCT `guid`), COALESCE(SUM(`is_live` = 0), 0) INTO v_due, v_who, v_absent FROM `mw_tmp_skill`;
  SELECT COUNT(*), COUNT(DISTINCT `guid`), COALESCE(SUM(`skill` = 95), 0), COUNT(DISTINCT IF(`skill` <> 95, `guid`, NULL)),
    COUNT(DISTINCT IF(LEAST(GREATEST(`held`, `parked`), `level_max`) * 2 < `level_max`, `guid`, NULL))
    INTO v_shown, v_shown_who, v_defense, v_weapon, v_half FROM `mw_tmp_skill` WHERE `is_live` = 1 AND LEAST(`best`, `level_max`) > LEAST(GREATEST(`held`, `parked`), `level_max`);
  IF EXISTS (SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_golive_class_level') THEN
    SELECT COUNT(DISTINCT t.`guid`) INTO v_raised FROM `mw_tmp_skill` t JOIN `mw_golive_class_level` g ON g.`guid` = t.`guid`;
  END IF;

  IF p_write <> 0 THEN
    IF EXISTS (SELECT 1 FROM `mw_character_class_skill` WHERE `world` = 255 AND `class_key` = 0) THEN
      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Nothing changed: rows of world 255 are there but the marker is missing';
    END IF;
    INSERT INTO `mw_character_class_skill` (`guid`, `world`, `class_key`, `skill`, `value`, `max`) SELECT `guid`, 255, 0, `skill`, `best`, GREATEST(`max`, `best`) FROM `mw_tmp_skill`;
    SET v_done = ROW_COUNT();
    IF v_done <> v_due THEN
      SET v_text = CONCAT('All taken back: due ', v_due, ' written ', v_done);
      SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
    END IF;
    INSERT INTO `mw_sql_once` (`name`, `done_at`, `rows_changed`) VALUES ('T1508_trained_skills', UNIX_TIMESTAMP(), v_due);
  END IF;
  COMMIT;

  SELECT IF(p_write <> 0, 'done', 'COUNT ONLY, nothing written') AS `T1508_trained_skills`, v_who AS `characters`, v_due AS `values`, v_raised AS `of_the_raised_ones`,
    v_shown_who AS `characters_who_see_it`, v_shown AS `lines_that_go_up`, v_defense AS `defense_goes_up`, v_weapon AS `with_a_weapon_line`, v_half AS `with_a_line_below_half_before`, v_absent AS `lines_not_live_now`;
END//
DELIMITER ;

CREATE TABLE IF NOT EXISTS `mw_sql_once` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time file',
  `done_at` int unsigned NOT NULL COMMENT 'Unix time',
  `rows_changed` int unsigned NOT NULL COMMENT 'What it changed',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB COMMENT='MW-DEV 18.27 1E: one-time SQL that has run (data/sql/mw_golive)';

CALL `mw_trained_skill`(1);
DROP PROCEDURE `mw_trained_skill`;
DROP TEMPORARY TABLE IF EXISTS `mw_tmp_skill`;
