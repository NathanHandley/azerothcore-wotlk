-- MergedWorlds: the EverQuest class abilities Live gives at every login are stored once, so the new release takes them over
--
-- Why: Live teaches Bash, Harm Touch, Lay on Hands, Feign Death, Mend, Forage, Tracking, Dual Wield, Pick Pocket, Pick Lock and Piercing Backstab by itself
--   (mod_everquest_playerautolearnspells), but what it teaches while a character is loading is never written to character_spell (Player::addSpell: UNCHANGED), so it
--   teaches it again at the next login.  In the new release a class's guildmaster teaches them (T237) and those rows are gone: without this file a character whose
--   ability was never stored would have lost it.  Nothing learned is to be lost (research 27, D1074, D1079b).
-- What: for every character that has been in the world, each ability Live's own next login would give: for its current EverQuest class and for its Warcraft class's
--   own EverQuest class, by race, Warcraft class and earned level (a mentor's or apprentice's own, not the borrowed one; Live's EverQuestMod::ApplyAutoLearnedClassSkillsAndSpells; the rows below are Live's 250 rows that the new
--   release no longer has), into character_spell.  The same for each EverQuest class set aside, at that class's own level, into Live's table for them.  The new release
--   takes both over at the first login or when the class comes back, exactly as it does with the rows Live did store.
-- Who runs it: DevOps's release path, once per realm, with the mysql client on the CHARACTERS database, before the first start, server down.  The order beside D606 and T1352
--   doesn't matter: it reads and writes nothing of theirs.
-- Nothing is changed or deleted, only missing rows are added; each is kept in mw_golive_stored_ability, so it can be taken back before the first start.  The marker row in
--   mw_sql_once is written in the same transaction; with it there nothing changes.

CREATE TABLE IF NOT EXISTS `mw_golive_stored_ability` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `eqclass` tinyint unsigned NOT NULL COMMENT '0: stored in character_spell, else the EverQuest class set aside (mod_everquest_character_class_spell)',
  `spell` int unsigned NOT NULL COMMENT 'The ability stored for it',
  PRIMARY KEY (`guid`, `eqclass`, `spell`)
) ENGINE=InnoDB COMMENT='MergedWorlds: the EverQuest class abilities the go-live stored, which Live gave at each login and never saved (T1363)';

CREATE TABLE IF NOT EXISTS `mw_sql_once` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time file',
  `done_at` int unsigned NOT NULL COMMENT 'Unix time',
  `rows_changed` int unsigned NOT NULL COMMENT 'What it changed',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB COMMENT='MW-DEV 18.27 1E: one-time SQL that has run (data/sql/mw_golive)';

DROP TEMPORARY TABLE IF EXISTS `mw_tmp_ability`;
CREATE TEMPORARY TABLE `mw_tmp_ability` (
  `eqclass` tinyint unsigned NOT NULL, `race` tinyint unsigned NOT NULL, `wowclass` tinyint unsigned NOT NULL, `spell` int unsigned NOT NULL, `level` tinyint unsigned NOT NULL,
  PRIMARY KEY (`eqclass`, `race`, `wowclass`, `spell`)
) ENGINE=InnoDB;
INSERT INTO `mw_tmp_ability` (`eqclass`, `race`, `wowclass`, `spell`, `level`) VALUES
  (1,1,0,674,13), (1,1,0,86908,1), (1,2,0,674,13), (1,2,0,86908,1), (1,3,0,674,13), (1,3,0,86908,1), (1,4,0,674,13), (1,4,0,86908,1),
  (1,5,0,674,13), (1,5,0,86908,1), (1,6,0,674,13), (1,6,0,86908,1), (1,7,0,674,13), (1,7,0,86908,1), (1,8,0,674,13), (1,8,0,86908,1),
  (1,10,0,674,13), (1,10,0,86908,1), (1,11,0,674,13), (1,11,0,86908,1), (3,1,0,633,1), (3,1,0,2800,30), (3,1,0,10310,50), (3,1,0,27154,69),
  (3,1,0,48788,78), (3,1,0,86908,1), (3,2,0,633,1), (3,2,0,2800,30), (3,2,0,10310,50), (3,2,0,27154,69), (3,2,0,48788,78), (3,2,0,86908,1),
  (3,3,0,633,1), (3,3,0,2800,30), (3,3,0,10310,50), (3,3,0,27154,69), (3,3,0,48788,78), (3,3,0,86908,1), (3,4,0,633,1), (3,4,0,2800,30),
  (3,4,0,10310,50), (3,4,0,27154,69), (3,4,0,48788,78), (3,4,0,86908,1), (3,5,0,633,1), (3,5,0,2800,30), (3,5,0,10310,50), (3,5,0,27154,69),
  (3,5,0,48788,78), (3,5,0,86908,1), (3,6,0,633,1), (3,6,0,2800,30), (3,6,0,10310,50), (3,6,0,27154,69), (3,6,0,48788,78), (3,6,0,86908,1),
  (3,7,0,633,1), (3,7,0,2800,30), (3,7,0,10310,50), (3,7,0,27154,69), (3,7,0,48788,78), (3,7,0,86908,1), (3,8,0,633,1), (3,8,0,2800,30),
  (3,8,0,10310,50), (3,8,0,27154,69), (3,8,0,48788,78), (3,8,0,86908,1), (3,10,0,633,1), (3,10,0,2800,30), (3,10,0,10310,50), (3,10,0,27154,69),
  (3,10,0,48788,78), (3,10,0,86908,1), (3,11,0,633,1), (3,11,0,2800,30), (3,11,0,10310,50), (3,11,0,27154,69), (3,11,0,48788,78), (3,11,0,86908,1),
  (4,1,0,674,17), (4,1,0,86904,1), (4,1,0,86918,1), (4,2,0,674,17), (4,2,0,86904,1), (4,2,0,86918,1), (4,3,0,674,17), (4,3,0,86904,1),
  (4,3,0,86918,1), (4,4,0,674,17), (4,4,0,86904,1), (4,4,0,86918,1), (4,5,0,674,17), (4,5,0,86904,1), (4,5,0,86918,1), (4,6,0,674,17),
  (4,6,0,86904,1), (4,6,0,86918,1), (4,7,0,674,17), (4,7,0,86904,1), (4,7,0,86918,1), (4,8,0,674,17), (4,8,0,86904,1), (4,8,0,86918,1),
  (4,10,0,674,17), (4,10,0,86904,1), (4,10,0,86918,1), (4,11,0,674,17), (4,11,0,86904,1), (4,11,0,86918,1), (5,1,0,86908,1), (5,1,0,86909,1),
  (5,2,0,86908,1), (5,2,0,86909,1), (5,3,0,86908,1), (5,3,0,86909,1), (5,4,0,86908,1), (5,4,0,86909,1), (5,5,0,86908,1), (5,5,0,86909,1),
  (5,6,0,86908,1), (5,6,0,86909,1), (5,7,0,86908,1), (5,7,0,86909,1), (5,8,0,86908,1), (5,8,0,86909,1), (5,10,0,86908,1), (5,10,0,86909,1),
  (5,11,0,86908,1), (5,11,0,86909,1), (6,1,0,86904,1), (6,1,0,86918,1), (6,2,0,86904,1), (6,2,0,86918,1), (6,3,0,86904,1), (6,3,0,86918,1),
  (6,4,0,86904,1), (6,4,0,86918,1), (6,5,0,86904,1), (6,5,0,86918,1), (6,6,0,86904,1), (6,6,0,86918,1), (6,7,0,86904,1), (6,7,0,86918,1),
  (6,8,0,86904,1), (6,8,0,86918,1), (6,10,0,86904,1), (6,10,0,86918,1), (6,11,0,86904,1), (6,11,0,86918,1), (7,1,0,674,1), (7,1,0,86912,1),
  (7,1,0,86946,1), (7,2,0,674,1), (7,2,0,86912,1), (7,2,0,86946,1), (7,3,0,674,1), (7,3,0,86912,1), (7,3,0,86946,1), (7,4,0,674,1),
  (7,4,0,86912,1), (7,4,0,86946,1), (7,5,0,674,1), (7,5,0,86912,1), (7,5,0,86946,1), (7,6,0,674,1), (7,6,0,86912,1), (7,6,0,86946,1),
  (7,7,0,674,1), (7,7,0,86912,1), (7,7,0,86946,1), (7,8,0,674,1), (7,8,0,86912,1), (7,8,0,86946,1), (7,10,0,674,1), (7,10,0,86912,1),
  (7,10,0,86946,1), (7,11,0,674,1), (7,11,0,86912,1), (7,11,0,86946,1), (8,1,0,674,17), (8,1,0,86904,1), (8,1,0,86918,1), (8,2,0,674,17),
  (8,2,0,86904,1), (8,2,0,86918,1), (8,3,0,674,17), (8,3,0,86904,1), (8,3,0,86918,1), (8,4,0,674,17), (8,4,0,86904,1), (8,4,0,86918,1),
  (8,5,0,674,17), (8,5,0,86904,1), (8,5,0,86918,1), (8,6,0,674,17), (8,6,0,86904,1), (8,6,0,86918,1), (8,7,0,674,17), (8,7,0,86904,1),
  (8,7,0,86918,1), (8,8,0,674,17), (8,8,0,86904,1), (8,8,0,86918,1), (8,10,0,674,17), (8,10,0,86904,1), (8,10,0,86918,1), (8,11,0,674,17),
  (8,11,0,86904,1), (8,11,0,86918,1), (9,1,0,674,13), (9,1,0,921,7), (9,1,0,1804,1), (9,1,0,86922,10), (9,2,0,674,13), (9,2,0,921,7),
  (9,2,0,1804,1), (9,2,0,86922,10), (9,3,0,674,13), (9,3,0,921,7), (9,3,0,1804,1), (9,3,0,86922,10), (9,4,0,674,13), (9,4,0,921,7),
  (9,4,0,1804,1), (9,4,0,86922,10), (9,5,0,674,13), (9,5,0,921,7), (9,5,0,1804,1), (9,5,0,86922,10), (9,6,0,674,13), (9,6,0,921,7),
  (9,6,0,1804,1), (9,6,0,86922,10), (9,7,0,674,13), (9,7,0,921,7), (9,7,0,1804,1), (9,7,0,86922,10), (9,8,0,674,13), (9,8,0,921,7),
  (9,8,0,1804,1), (9,8,0,86922,10), (9,10,0,674,13), (9,10,0,921,7), (9,10,0,1804,1), (9,10,0,86922,10), (9,11,0,674,13), (9,11,0,921,7),
  (9,11,0,1804,1), (9,11,0,86922,10);

DROP PROCEDURE IF EXISTS `mw_store_abilities`;

DELIMITER //
CREATE PROCEDURE `mw_store_abilities`()
store: BEGIN
  DECLARE v_due, v_had, v_new, v_who, v_there, v_adue, v_ahad, v_anew, v_athere INT DEFAULT 0;
  DECLARE v_text VARCHAR(128);
  DECLARE EXIT HANDLER FOR SQLEXCEPTION
  BEGIN
    ROLLBACK;
    RESIGNAL;
  END;

  IF EXISTS (SELECT 1 FROM `mw_sql_once` WHERE `name` = 'T1363_class_abilities') THEN
    SELECT 'done before, nothing changed' AS `T1363_class_abilities`, `rows_changed` FROM `mw_sql_once` WHERE `name` = 'T1363_class_abilities';
    LEAVE store;
  END IF;

  -- What Live's next login would give: the EverQuest class in use, and the Warcraft class's own one (mod_everquest_classmap)
  -- Without a settings row Live takes the class map's default second class; a stored 0 stays no class
  DROP TEMPORARY TABLE IF EXISTS `mw_tmp_due`;
  CREATE TEMPORARY TABLE `mw_tmp_due` (`guid` int unsigned NOT NULL, `spell` int unsigned NOT NULL, `had` tinyint unsigned NOT NULL DEFAULT 0, PRIMARY KEY (`guid`, `spell`)) ENGINE=InnoDB;
  DROP TEMPORARY TABLE IF EXISTS `mw_tmp_aside`;
  CREATE TEMPORARY TABLE `mw_tmp_aside` (`guid` int unsigned NOT NULL, `eqclass` tinyint unsigned NOT NULL, `spell` int unsigned NOT NULL, `class` tinyint unsigned NOT NULL,
    `had` tinyint unsigned NOT NULL DEFAULT 0, PRIMARY KEY (`guid`, `eqclass`, `spell`)) ENGINE=InnoDB;

  START TRANSACTION;

  INSERT IGNORE INTO `mw_tmp_due` (`guid`, `spell`)
  SELECT c.`guid`, a.`spell`
  FROM `characters` c
  LEFT JOIN `mod_everquest_character_settings` e ON e.`guid` = c.`guid`
  JOIN `mw_tmp_ability` a ON (a.`eqclass` = COALESCE(e.`currentSecondaryClass`, CASE c.`class` WHEN 1 THEN 8 WHEN 2 THEN 7 WHEN 3 THEN 9 WHEN 4 THEN 7 WHEN 5 THEN 14 WHEN 6 THEN 1 WHEN 7 THEN 6 WHEN 8 THEN 13 WHEN 9 THEN 13 WHEN 11 THEN 10 ELSE 0 END)
      OR a.`eqclass` = CASE c.`class` WHEN 1 THEN 1 WHEN 2 THEN 3 WHEN 3 THEN 4 WHEN 4 THEN 9 WHEN 5 THEN 2 WHEN 6 THEN 5 WHEN 7 THEN 10 WHEN 8 THEN 12 WHEN 9 THEN 11 WHEN 11 THEN 6 ELSE 0 END)
    AND a.`eqclass` <> 0 AND a.`race` IN (0, c.`race`) AND a.`wowclass` IN (0, c.`class`) AND a.`level` <= IF(COALESCE(e.`mentorshipRole`, 0) <> 0 AND e.`mentorshipRealLevel` <> 0, e.`mentorshipRealLevel`, c.`level`)
  WHERE c.`at_login` & 0x20 = 0;
  SET v_due = ROW_COUNT();

  UPDATE `mw_tmp_due` d JOIN `character_spell` s ON s.`guid` = d.`guid` AND s.`spell` = d.`spell` SET d.`had` = 1;
  SET v_had = ROW_COUNT();

  INSERT INTO `mw_golive_stored_ability` (`guid`, `eqclass`, `spell`) SELECT `guid`, 0, `spell` FROM `mw_tmp_due` WHERE `had` = 0;
  SET v_new = ROW_COUNT();
  -- 255 is every talent specialization, as Player::learnSpell stores an ability that costs no talent
  INSERT INTO `character_spell` (`guid`, `spell`, `specMask`) SELECT `guid`, `spell`, 255 FROM `mw_tmp_due` WHERE `had` = 0;

  -- The EverQuest classes set aside
  INSERT IGNORE INTO `mw_tmp_aside` (`guid`, `eqclass`, `spell`, `class`)
  SELECT c.`guid`, p.`eqclass`, a.`spell`, p.`class`
  FROM `characters` c
  LEFT JOIN `mod_everquest_character_settings` e ON e.`guid` = c.`guid`
  JOIN `mod_everquest_characters` p ON p.`guid` = c.`guid` AND p.`eqclass` <> 0 AND p.`eqclass` <> COALESCE(e.`currentSecondaryClass`, CASE c.`class` WHEN 1 THEN 8 WHEN 2 THEN 7 WHEN 3 THEN 9 WHEN 4 THEN 7 WHEN 5 THEN 14 WHEN 6 THEN 1 WHEN 7 THEN 6 WHEN 8 THEN 13 WHEN 9 THEN 13 WHEN 11 THEN 10 ELSE 0 END)
  JOIN `mw_tmp_ability` a ON a.`eqclass` = p.`eqclass` AND a.`race` IN (0, c.`race`) AND a.`wowclass` IN (0, p.`class`) AND a.`level` <= p.`level`
  WHERE c.`at_login` & 0x20 = 0;
  SET v_adue = ROW_COUNT();

  UPDATE `mw_tmp_aside` d JOIN `mod_everquest_character_class_spell` s ON s.`guid` = d.`guid` AND s.`eqclass` = d.`eqclass` AND s.`spell` = d.`spell` SET d.`had` = 1;
  SET v_ahad = ROW_COUNT();

  INSERT INTO `mw_golive_stored_ability` (`guid`, `eqclass`, `spell`) SELECT `guid`, `eqclass`, `spell` FROM `mw_tmp_aside` WHERE `had` = 0;
  SET v_anew = ROW_COUNT();
  INSERT INTO `mod_everquest_character_class_spell` (`guid`, `class`, `eqclass`, `spell`, `specMask`) SELECT `guid`, `class`, `eqclass`, `spell`, 255 FROM `mw_tmp_aside` WHERE `had` = 0;

  -- The check: everything due is stored now, and the numbers agree
  SELECT COUNT(*) INTO v_there FROM `mw_tmp_due` d JOIN `character_spell` s ON s.`guid` = d.`guid` AND s.`spell` = d.`spell`;
  SELECT COUNT(*) INTO v_athere FROM `mw_tmp_aside` d JOIN `mod_everquest_character_class_spell` s ON s.`guid` = d.`guid` AND s.`eqclass` = d.`eqclass` AND s.`spell` = d.`spell`;
  SELECT COUNT(DISTINCT `guid`) INTO v_who FROM `mw_golive_stored_ability`;
  IF v_there <> v_due OR v_had + v_new <> v_due OR v_athere <> v_adue OR v_ahad + v_anew <> v_adue THEN
    SET v_text = CONCAT('All taken back: due ', v_due, ' had ', v_had, ' added ', v_new, ' there ', v_there, '; aside ', v_adue, ' ', v_ahad, ' ', v_anew, ' ', v_athere);
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;

  INSERT INTO `mw_sql_once` (`name`, `done_at`, `rows_changed`) VALUES ('T1363_class_abilities', UNIX_TIMESTAMP(), v_new + v_anew);
  COMMIT;

  SELECT 'done' AS `T1363_class_abilities`, v_due AS `due`, v_had AS `stored_before`, v_new AS `added`, v_adue AS `aside_due`, v_ahad AS `aside_stored_before`, v_anew AS `aside_added`, v_who AS `characters`;
  SELECT `spell`, SUM(`eqclass` = 0) AS `added`, SUM(`eqclass` <> 0) AS `aside_added` FROM `mw_golive_stored_ability` GROUP BY `spell` ORDER BY `spell`;
END//
DELIMITER ;

CALL `mw_store_abilities`();
DROP PROCEDURE `mw_store_abilities`;
DROP TEMPORARY TABLE IF EXISTS `mw_tmp_due`;
DROP TEMPORARY TABLE IF EXISTS `mw_tmp_aside`;
DROP TEMPORARY TABLE IF EXISTS `mw_tmp_ability`;
