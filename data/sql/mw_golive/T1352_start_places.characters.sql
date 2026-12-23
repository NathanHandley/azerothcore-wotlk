-- MergedWorlds: every character that still has the Full reset ahead of it (characters.at_login 0x2000) is moved to a safe place of the world it stands in
--
-- Nathan, 2026-12-23: "Yes if the method is simple and reliable, and in the same world".
--
-- Why: after the Full reset a character logs in where it stood, and a class it never had starts at level 1.  In a dungeon, a high zone or a city that hates
--   the new class (a Warlock or Death Knight in Qeynos) it would die at once and again after each resurrection.
-- Who runs it: DevOps's release path, once per realm, with the mysql client on the CHARACTERS database: after the backup and after D606_full_reset.characters.sql,
--   before the first start.
-- One rule per world, by the number of the map a character stands on (the ranges of mw_world_map; a dungeon counts to its own world):
--   Norrath, 750 to 1028     just inside the entrance of the East Commonlands tunnel (map 774), Nathan's choice; one of eight places on its floor by guid, 7 to 8 yards
--                            apart, 10 to 30 yards inside the mouth, looking into the tunnel.  Bank, auctioneer, guild master and transmogrifier stand beside them
--   Midgard, 1541 to 2504    Izlude (map 2453), in the middle of the town
--   Azeroth, below 750       Stormwind or Orgrimmar by race, where the game itself puts a character after a faction change (CharacterHandler.cpp)
-- Who stays where it is, and is counted: characters that have never entered the world (at_login 0x20), those on map 609 (the Death Knights'
--   start, whose quests need the place), on any other map (the world isn't sure, or not on Live yet), and a race of no known faction.
-- Transport, flight and instance fields are cleared as Player::SavePositionInDB does.  The hearthstone's home, instance locks and everything else stay.
-- Running songs: a Bard's song that hits every enemy around (aura 226 with misc value 9, thirteen spells in the release's Spell.dbc) goes on after the login, hits any neutral
--   creature near the arrival, and the fight it starts holds the picked classes back.  So it is ended for everybody with the Full reset ahead, kept in mw_full_reset_ended_song.
-- The server must be down: the activation stops it before it runs this file.  Connections aren't counted here, because the activation's own update tool stays connected.
--   Online marks a stopped server left behind are cleared, as the server does at its start (Main.cpp).  One transaction: it checks its own counts and takes everything back when moved + left isn't everybody with the Full reset ahead,
--   or when somebody isn't at the place meant; an error stops the activation before the start.
-- The old places are kept in mw_full_reset_old_place; T1352_start_places_undo.sql puts them back.  The marker row 'T1352_start_places' in mw_sql_once is written in the same
--   transaction, only when the counts are right.  With the marker there nothing changes, so nobody is moved a second time.

CREATE TABLE IF NOT EXISTS `mw_full_reset_old_place` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `map` smallint unsigned NOT NULL,
  `zone` smallint unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL,
  `position_x` float NOT NULL,
  `position_y` float NOT NULL,
  `position_z` float NOT NULL,
  `orientation` float NOT NULL,
  `trans_x` float NOT NULL,
  `trans_y` float NOT NULL,
  `trans_z` float NOT NULL,
  `trans_o` float NOT NULL,
  `transguid` int DEFAULT NULL,
  `taxi_path` text,
  `cinematic` tinyint unsigned NOT NULL,
  `moved_at` int unsigned NOT NULL COMMENT 'Unix time',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB COMMENT='MergedWorlds: where a character stood before the go-live moved it to a safe place for its Full reset';

CREATE TABLE IF NOT EXISTS `mw_full_reset_ended_song` LIKE `character_aura`;

CREATE TABLE IF NOT EXISTS `mw_sql_once` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time file',
  `done_at` int unsigned NOT NULL COMMENT 'Unix time',
  `rows_changed` int unsigned NOT NULL COMMENT 'What it changed',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB COMMENT='MW-DEV 18.27 1E: one-time SQL that has run (data/sql/mw_golive)';

DROP PROCEDURE IF EXISTS `mw_full_reset_move`;

DELIMITER //
CREATE PROCEDURE `mw_full_reset_move`()
move: BEGIN
  DECLARE v_online, v_songs, v_ended, v_ahead, v_new, v_earlier, v_609, v_map, v_race, v_kept, v_norrath, v_midgard, v_azeroth INT DEFAULT 0;
  DECLARE v_text VARCHAR(128);
  DECLARE EXIT HANDLER FOR SQLEXCEPTION
  BEGIN
    ROLLBACK;
    RESIGNAL;
  END;

  IF EXISTS (SELECT 1 FROM `mw_sql_once` WHERE `name` = 'T1352_start_places') THEN
    SELECT 'done before, nothing changed' AS `T1352_start_places`, `rows_changed` FROM `mw_sql_once` WHERE `name` = 'T1352_start_places';
    LEAVE move;
  END IF;

  START TRANSACTION;

  -- What a stopped server left behind
  UPDATE `characters` SET `online` = 0 WHERE `online` <> 0;
  SET v_online = ROW_COUNT();

  -- The songs that hit every enemy around
  INSERT INTO `mw_full_reset_ended_song`
  SELECT a.* FROM `character_aura` a JOIN `characters` c ON c.`guid` = a.`guid`
  WHERE c.`at_login` & 0x2000 <> 0 AND a.`spell` IN (92697, 92699, 92700, 92724, 92740, 93696, 93698, 93704, 95190, 122697, 122724, 123696, 123704);
  SET v_songs = ROW_COUNT();
  DELETE a FROM `character_aura` a JOIN `characters` c ON c.`guid` = a.`guid`
  WHERE c.`at_login` & 0x2000 <> 0 AND a.`spell` IN (92697, 92699, 92700, 92724, 92740, 93696, 93698, 93704, 95190, 122697, 122724, 123696, 123704);
  SET v_ended = ROW_COUNT();

  -- Everybody with the Full reset ahead, and who of them stays: each character counts once, by the first rule that fits
  SELECT COUNT(*), COALESCE(SUM(w = 'new'), 0), COALESCE(SUM(w = 'earlier'), 0), COALESCE(SUM(w = '609'), 0), COALESCE(SUM(w = 'map'), 0),
      COALESCE(SUM(w = 'race'), 0)
    INTO v_ahead, v_new, v_earlier, v_609, v_map, v_race
  FROM (SELECT CASE WHEN c.`at_login` & 0x20 <> 0 THEN 'new' WHEN o.`guid` IS NOT NULL THEN 'earlier' WHEN c.`map` = 609 THEN '609'
      WHEN c.`map` BETWEEN 1029 AND 1540 OR c.`map` > 2504 THEN 'map' WHEN c.`race` NOT IN (1,2,3,4,5,6,7,8,10,11) THEN 'race' ELSE 'moves' END AS w
    FROM `characters` c LEFT JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` WHERE c.`at_login` & 0x2000 <> 0) AS who;

  -- The old places of those who move (moved_at 0: not moved yet)
  INSERT INTO `mw_full_reset_old_place`
  SELECT c.`guid`, c.`map`, c.`zone`, c.`instance_id`, c.`position_x`, c.`position_y`, c.`position_z`, c.`orientation`, c.`trans_x`, c.`trans_y`, c.`trans_z`, c.`trans_o`,
    c.`transguid`, c.`taxi_path`, c.`cinematic`, 0
  FROM `characters` c LEFT JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid`
  WHERE c.`at_login` & 0x2000 <> 0 AND c.`at_login` & 0x20 = 0 AND o.`guid` IS NULL AND c.`race` IN (1,2,3,4,5,6,7,8,10,11)
    AND (c.`map` < 750 OR c.`map` BETWEEN 750 AND 1028 OR c.`map` BETWEEN 1541 AND 2504) AND c.`map` <> 609;
  SET v_kept = ROW_COUNT();

  -- Norrath
  UPDATE `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` AND o.`moved_at` = 0
  SET c.`map` = 774, c.`zone` = 5124, c.`position_z` = 0.6,
    c.`position_x` = ELT(1 + c.`guid` MOD 8, -342, -342, -342, -350, -350, -350, -358, -358),
    c.`position_y` = ELT(1 + c.`guid` MOD 8, 240, 247, 254, 240, 247, 254, 240, 247), c.`orientation` = 3.46
  WHERE o.`map` BETWEEN 750 AND 1028;

  -- Midgard
  UPDATE `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` AND o.`moved_at` = 0
  SET c.`map` = 2453, c.`zone` = 10953, c.`position_x` = -941.85, c.`position_y` = -2447.56, c.`position_z` = 0.8, c.`orientation` = 0
  WHERE o.`map` BETWEEN 1541 AND 2504;

  -- Azeroth, Alliance and Horde
  UPDATE `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` AND o.`moved_at` = 0
  SET c.`map` = 0, c.`zone` = 1519, c.`position_x` = -8867.68, c.`position_y` = 673.373, c.`position_z` = 97.9034, c.`orientation` = 0
  WHERE o.`map` < 750 AND c.`race` IN (1,3,4,7,11);
  UPDATE `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` AND o.`moved_at` = 0
  SET c.`map` = 1, c.`zone` = 1637, c.`position_x` = 1633.33, c.`position_y` = -4439.11, c.`position_z` = 15.7588, c.`orientation` = 0
  WHERE o.`map` < 750 AND c.`race` IN (2,5,6,8,10);

  UPDATE `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` AND o.`moved_at` = 0
  SET c.`instance_id` = 0, c.`trans_x` = 0, c.`trans_y` = 0, c.`trans_z` = 0, c.`trans_o` = 0, c.`transguid` = 0, c.`taxi_path` = '', c.`cinematic` = 1;

  -- The check: read back who really stands at the place meant
  SELECT COALESCE(SUM(o.`map` BETWEEN 750 AND 1028 AND c.`map` = 774 AND c.`zone` = 5124 AND c.`position_x` BETWEEN -360 AND -340 AND c.`position_y` BETWEEN 238 AND 256), 0),
      COALESCE(SUM(o.`map` BETWEEN 1541 AND 2504 AND c.`map` = 2453 AND c.`position_x` < -940), 0),
      COALESCE(SUM(o.`map` < 750 AND (c.`map`, c.`zone`) IN ((0, 1519), (1, 1637))), 0)
    INTO v_norrath, v_midgard, v_azeroth
  FROM `characters` c JOIN `mw_full_reset_old_place` o ON o.`guid` = c.`guid` WHERE o.`moved_at` = 0 AND c.`instance_id` = 0 AND c.`transguid` = 0 AND c.`taxi_path` = '';
  IF v_norrath + v_midgard + v_azeroth <> v_kept OR v_kept + v_new + v_earlier + v_609 + v_map + v_race <> v_ahead OR v_songs <> v_ended THEN
    SET v_text = CONCAT('All taken back, the counts differ: ahead ', v_ahead, ', kept ', v_kept, ', moved ', v_norrath + v_midgard + v_azeroth, ', left ', v_new + v_earlier + v_609 + v_map + v_race, ', songs ', v_songs, ' ', v_ended);
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = v_text;
  END IF;

  UPDATE `mw_full_reset_old_place` SET `moved_at` = UNIX_TIMESTAMP() WHERE `moved_at` = 0;
  INSERT INTO `mw_sql_once` (`name`, `done_at`, `rows_changed`) VALUES ('T1352_start_places', UNIX_TIMESTAMP(), v_kept);
  COMMIT;

  SELECT 'done' AS `T1352_start_places`, v_ahead AS `reset_ahead`, v_kept AS `moved`, v_norrath AS `moved_norrath`, v_midgard AS `moved_midgard`, v_azeroth AS `moved_azeroth`, v_new AS `left_never_entered`,
    v_earlier AS `left_moved_earlier`, v_609 AS `left_map_609`, v_map AS `left_other_map`, v_race AS `left_unknown_race`,
    v_ended AS `songs_ended`, v_online AS `online_marks_cleared`;
END//
DELIMITER ;

CALL `mw_full_reset_move`();
DROP PROCEDURE `mw_full_reset_move`;
