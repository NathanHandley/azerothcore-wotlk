--
-- MergedWorlds research 18 chunks 18.3 and 18.14 (MW-DEV; research 18 R.6 as cut by R3.2, R.7.2 D554/D555, R2.6 D604; E:\MW\SHARED.md, the 18.3/18.14 row).
--
-- 18.3: mw_character_identity, the identity of each world of a character: its gender and flags (1 made at creation, 2 backfilled, 4 set up). No
-- names (D620). World ids are the core's (0 Azeroth, 1 Midgard, 2 Primal Earth, 5 Norrath), never mod_rowow_world_identity's.
-- 18.14: mw_character_world_position, the last position in each world (sub: Primal Earth's side, 0 elsewhere; map is the data id, plane the plane),
-- and mw_character.last_world (255: not written yet, the world of characters.map).
--
-- Additive only, safe to run again (Updates.Redundancy): the tables are created only while missing, the column added only while missing, and the
-- backfill is INSERT IGNORE (an existing row is never changed). No table is dropped or rewritten.
--
-- The backfill (eager, once: R.3.4; the rule of Lane Two's L4): every character gets world 0 and world 5, and every world it holds a class record of
-- or has in a slot; gender = characters.gender; flags = backfilled + set up. Core tables only. A character made after this file and before chunk
-- 18.4 gets the same rows at its first login (Player::_FillMissingIdentities). Count the rows on a copy of Live before go-live (K17).

CREATE TABLE IF NOT EXISTS `mw_character_identity` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'MergedWorlds world (MapWorlds numbering)',
  `gender` tinyint unsigned NOT NULL COMMENT 'The identity''s gender (0 male, 1 female); world 0 follows characters.gender',
  `flags` int unsigned NOT NULL DEFAULT '0' COMMENT 'MWIdentityFlags: 1 made at creation, 2 backfilled, 4 set up',
  PRIMARY KEY (`guid`, `world`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds research 18 chunk 18.3: the identity of each world of a character';

CREATE TABLE IF NOT EXISTS `mw_character_world_position` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'MergedWorlds world (MapWorlds numbering)',
  `sub` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'The world handler''s sub-key: Primal Earth''s side (0 Hero, 1 Villain), else 0',
  `map` smallint unsigned NOT NULL COMMENT 'The data (physical) map id; the true id is map + plane * 10000',
  `plane` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'MapPlane: 0 physical, 1 astral',
  `position_x` float NOT NULL DEFAULT '0',
  `position_y` float NOT NULL DEFAULT '0',
  `position_z` float NOT NULL DEFAULT '0',
  `orientation` float NOT NULL DEFAULT '0',
  `zone` smallint unsigned NOT NULL DEFAULT '0',
  `updated_at` int unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `sub`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds research 18 chunk 18.14: the last position in each world of a character';

SET @mwLastWorldColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character' AND COLUMN_NAME = 'last_world');
SET @mwLastWorldStatement = IF(@mwLastWorldColumnCount = 0,
    'ALTER TABLE `mw_character` ADD COLUMN `last_world` tinyint unsigned NOT NULL DEFAULT ''255'' COMMENT ''MergedWorlds research 18 chunk 18.14: the world played last (255: not written yet, the world of characters.map)''',
    'SELECT 1');
PREPARE mwLastWorldPrepared FROM @mwLastWorldStatement;
EXECUTE mwLastWorldPrepared;
DEALLOCATE PREPARE mwLastWorldPrepared;

-- The backfill: worlds 0 and 5 of every character
INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT c.`guid`, w.`world`, c.`gender`, 6
FROM `characters` c CROSS JOIN (SELECT 0 AS `world` UNION ALL SELECT 5) w;

-- ... every world it holds a class record of
INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT DISTINCT c.`guid`, mc.`world`, c.`gender`, 6
FROM `characters` c JOIN `mw_character_class` mc ON mc.`guid` = c.`guid`
WHERE mc.`world` < 16;

-- ... and the worlds of its Primary and Secondary
INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT c.`guid`, m.`primary_world`, c.`gender`, 6
FROM `characters` c JOIN `mw_character` m ON m.`guid` = c.`guid`
WHERE m.`primary_world` < 16;

INSERT IGNORE INTO `mw_character_identity` (`guid`, `world`, `gender`, `flags`)
SELECT c.`guid`, m.`secondary_world`, c.`gender`, 6
FROM `characters` c JOIN `mw_character` m ON m.`guid` = c.`guid`
WHERE m.`secondary_world` < 16;
