--
-- MergedWorlds class system (MW-DEV, E:\MW\SHARED.md section 11): the class registry the core loads at startup (MWClassMgr, MWClasses.h).
-- mw_world: one row per world of the map-world numbering, with the level a class of that world plays at most (0 Azeroth, 1 Midgard,
-- 2 Primal Earth, 5 Norrath) and, apart from it, play_max_level: the level a Primary of a higher level is held to on that world's maps
-- (0: nobody is held; Primal Earth's classes stop at 50, and no other class is held to 50 there).  The table holds only the rows seeded
-- here, so it is dropped and made again: that is how an existing table gets a new column.  mw_class: one row per playable class of a world, keyed (world, class_id), class_id the game's own id
-- (WoW 1-11, EverQuest 1-15).  standin_wow_class is the class byte such a class would use as a Primary, stat_wow_class whose level stats it
-- uses; power_mask has a bit per Powers index (1 mana, 2 rage, 8 energy, 32 runes, 64 runic power).  alignment_mask and role_mask are the
-- class matrix (stage 2b, D40; MWDevNotes\rules\ClassMap-2026-12-04b.csv: the owner's revision of 2026-12-04, in which each
-- EverQuest class that can be an Azeroth class's Bonus has that class's alignments and roles): bit N = alignment or role number N (Good 1 = 2,
-- Neutral 2 = 4, Evil 3 = 8; Heavy 1 = 2, Light 2 = 4, Caster 3 = 8, Support 4 = 16); a class is open to a character whose alignment bit and
-- one of whose two roles' bits it has (MWClassMgr::IsClassOpenTo).  A change of the matrix is a change of these values only.  The WoW and
-- EverQuest rows are seeded here; Ragnarok and City of Heroes rows come later from their modules.  Safe to run again: the tables are made if
-- missing and the seeded rows are deleted and written again (the updater runs this file again when it changes).

DROP TABLE IF EXISTS `mw_world`;
CREATE TABLE `mw_world` (
  `world` tinyint unsigned NOT NULL,
  `name` varchar(32) NOT NULL DEFAULT '',
  `max_level` tinyint unsigned NOT NULL DEFAULT '80',
  `play_max_level` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0: no level clamp on the maps of this world',
  PRIMARY KEY (`world`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: worlds';

CREATE TABLE IF NOT EXISTS `mw_class` (
  `world` tinyint unsigned NOT NULL,
  `class_id` smallint unsigned NOT NULL,
  `name` varchar(40) NOT NULL DEFAULT '',
  `token` varchar(32) NOT NULL DEFAULT '',
  `flags` int unsigned NOT NULL DEFAULT '0',
  `gender_mask` tinyint unsigned NOT NULL DEFAULT '3' COMMENT '1 male, 2 female',
  `role_mask` int unsigned NOT NULL DEFAULT '4294967295',
  `alignment_mask` tinyint unsigned NOT NULL DEFAULT '255',
  `power_mask` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'bit = Powers index',
  `max_level` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0: the world max level',
  `standin_wow_class` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_wow_class` tinyint unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`world`, `class_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: classes of every world';

DELETE FROM `mw_world` WHERE `world` IN (0, 1, 2, 5);
INSERT INTO `mw_world` (`world`, `name`, `max_level`, `play_max_level`) VALUES
(0, 'Azeroth', 80, 80),
(1, 'Midgard', 99, 99),
(2, 'Primal Earth', 50, 0),
(5, 'Norrath', 80, 80);

-- WoW (world 0): stand-in and stat class are the class itself
DELETE FROM `mw_class` WHERE `world` = 0 AND `class_id` IN (1, 2, 3, 4, 5, 6, 7, 8, 9, 11);
INSERT INTO `mw_class` (`world`, `class_id`, `name`, `token`, `power_mask`, `standin_wow_class`, `stat_wow_class`, `alignment_mask`, `role_mask`) VALUES
(0, 1, 'Warrior', 'WARRIOR', 2, 1, 1, 14, 2),
(0, 2, 'Paladin', 'PALADIN', 1, 2, 2, 2, 18),
(0, 3, 'Hunter', 'HUNTER', 1, 3, 3, 6, 4),
(0, 4, 'Rogue', 'ROGUE', 8, 4, 4, 12, 4),
(0, 5, 'Priest', 'PRIEST', 1, 5, 5, 10, 24),
(0, 6, 'Death Knight', 'DEATHKNIGHT', 96, 6, 6, 8, 2),
(0, 7, 'Shaman', 'SHAMAN', 1, 7, 7, 14, 28),
(0, 8, 'Mage', 'MAGE', 1, 8, 8, 14, 8),
(0, 9, 'Warlock', 'WARLOCK', 1, 9, 9, 8, 8),
(0, 11, 'Druid', 'DRUID', 11, 11, 11, 2, 28);

-- EverQuest (world 5, ids as EverQuest.h EQ_EQCLASS_*): the stand-in is the WoW class mod_everquest_classmap maps to it, else Monk and Bard
-- Rogue, Magician and Enchanter Mage, Beastlord Hunter
DELETE FROM `mw_class` WHERE `world` = 5 AND `class_id` BETWEEN 1 AND 15;
INSERT INTO `mw_class` (`world`, `class_id`, `name`, `token`, `power_mask`, `standin_wow_class`, `stat_wow_class`, `alignment_mask`, `role_mask`) VALUES
(5, 1, 'Warrior', 'EQ_WARRIOR', 0, 1, 1, 14, 2),
(5, 2, 'Cleric', 'EQ_CLERIC', 1, 5, 5, 10, 24),
(5, 3, 'Paladin', 'EQ_PALADIN', 1, 2, 2, 2, 18),
(5, 4, 'Ranger', 'EQ_RANGER', 1, 3, 3, 6, 4),
(5, 5, 'Shadow Knight', 'EQ_SHADOWKNIGHT', 1, 6, 6, 8, 2),
(5, 6, 'Druid', 'EQ_DRUID', 1, 11, 11, 2, 28),
(5, 7, 'Monk', 'EQ_MONK', 0, 4, 4, 6, 4),
(5, 8, 'Bard', 'EQ_BARD', 1, 4, 4, 6, 18),
(5, 9, 'Rogue', 'EQ_ROGUE', 0, 4, 4, 12, 4),
(5, 10, 'Shaman', 'EQ_SHAMAN', 1, 7, 7, 14, 28),
(5, 11, 'Necromancer', 'EQ_NECROMANCER', 1, 9, 9, 8, 8),
(5, 12, 'Wizard', 'EQ_WIZARD', 1, 8, 8, 14, 8),
(5, 13, 'Magician', 'EQ_MAGICIAN', 1, 8, 8, 14, 8),
(5, 14, 'Enchanter', 'EQ_ENCHANTER', 1, 8, 8, 14, 16),
(5, 15, 'Beastlord', 'EQ_BEASTLORD', 1, 3, 3, 14, 4);
