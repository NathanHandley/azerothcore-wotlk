--
-- MergedWorlds class system (MW-DEV, E:\MW\SHARED.md section 11): the class registry the core loads at startup (MWClassMgr, MWClasses.h).
-- mw_world: one row per world of the map-world numbering, with the level a class of that world plays at most (0 Azeroth, 1 Midgard,
-- 2 Primal Earth, 5 Norrath) and, apart from it, play_max_level: the level a Primary of a higher level is held to on that world's maps
-- (0: nobody is held; Primal Earth's classes stop at 50, and no other class is held to 50 there).  The table holds only the rows seeded
-- here, so it is dropped and made again: that is how an existing table gets a new column.  mw_class: one row per playable class of a world, keyed (world, class_id), class_id the game's own id
-- (WoW 1-11, EverQuest 1-15, a Ragnarok line's last job, City of Heroes 1-15).  standin_wow_class is the class byte such a class would use as a Primary, stat_wow_class whose level stats it
-- uses; power_mask has a bit per Powers index (1 mana, 2 rage, 8 energy, 32 runes, 64 runic power, 256 RO SP, 512 City of Heroes endurance).
-- The CREATE below says int unsigned for it: on a new database this file runs before rev_1796184995784382200.sql widens the column, and
-- 256 and 512 must fit when the rows below are written.  alignment_mask and role_mask are the
-- class matrix (stage 2b, D40; MWDevNotes\rules\ClassMap-2026-12-14b.csv: the owner's revision of 2026-12-14 (T1258: WoW Priest and EQ Cleric Support only), in which each
-- EverQuest class that can be an Azeroth class's Bonus has that class's alignments and roles): bit N = alignment or role number N (Good 1 = 2,
-- Neutral 2 = 4, Evil 3 = 8; Heavy 1 = 2, Light 2 = 4, Caster 3 = 8, Support 4 = 16); a class is open to a character whose alignment bit and
-- one of whose two roles' bits it has (MWClassMgr::IsClassOpenTo).  A change of the matrix is a change of these values only.  Every game's
-- rows are seeded here, the Ragnarok and City of Heroes ones too (stage 10 chunk 10.1, D363: this file is the whole matrix; a stream changing a
-- class's roles, alignment or stand-in edits it).  mw_class.flags bit 1 (MW_CLASS_FLAG_NOT_OFFERED): the class is in the registry but never
-- listed or taken.  A class is offered only when its world has a class handler (MWClassMgr::IsClassOffered), so the Ragnarok and City of
-- Heroes rows change nothing until their modules register one.  mw_class_stage: a class's job line (a Ragnarok class's jobs in order).
-- Safe to run again: the tables are made if missing and the seeded rows are deleted and written again (the updater runs this file again
-- when it changes).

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
  `power_mask` int unsigned NOT NULL DEFAULT '0' COMMENT 'bit = Powers index (0..31)',
  `max_level` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0: the world max level',
  `standin_wow_class` tinyint unsigned NOT NULL DEFAULT '0',
  `stat_wow_class` tinyint unsigned NOT NULL DEFAULT '0',
  `list_order` smallint unsigned NOT NULL DEFAULT '0' COMMENT 'the class''s place in its world''s list (the owner''s matrix file order, 1 first; 0: after the others)',
  PRIMARY KEY (`world`, `class_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: classes of every world';

-- A database made by this file's first form holds power_mask as tinyint, and this file is applied again (it changed) before
-- rev_1796184995784382200.sql widens it: widen it here too, or 256 and 512 below would not fit.  Running it again changes nothing
ALTER TABLE `mw_class` MODIFY COLUMN `power_mask` int unsigned NOT NULL DEFAULT '0' COMMENT 'bit = Powers index (0..31)';

-- Stage 10 chunk 10.7 (research 15a D379, 15b section 6.1): list_order, the class's place in its world's list, read only by the class list
-- message (SMSG_MW_CLASS_LIST).  A database made before it has mw_class without the column: added here when missing (running it again changes
-- nothing; every other column and value is kept)
SET @mwListOrderColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_class' AND COLUMN_NAME = 'list_order');
SET @mwListOrderStatement = IF(@mwListOrderColumnCount = 0,
    'ALTER TABLE `mw_class` ADD COLUMN `list_order` smallint unsigned NOT NULL DEFAULT ''0'' COMMENT ''the class''''s place in its world''''s list (the owner''''s matrix file order, 1 first; 0: after the others)''',
    'SELECT 1');
PREPARE mwListOrderPrepared FROM @mwListOrderStatement;
EXECUTE mwListOrderPrepared;
DEALLOCATE PREPARE mwListOrderPrepared;

-- Stage 10 chunk 10.7 (research 15b section 1, D387): which worlds' classes may be the Primary and the Secondary on a world's maps, per plane
-- (0 physical, 1 astral).  Bit W of a mask: a class of world W; 4294967295: any world, a world added later included; a Secondary mask of 0: no
-- Secondary there.  Only Azeroth and Norrath are exceptions to the general rule (physical: the world's own bit for both; astral: its own bit,
-- any Secondary), which the core derives and logs for a world with a mw_world row and no row here: a stream adding a world adds no row unless
-- its world is an exception.  The four worlds' rows are written out all the same.  Read by the class list message only until chunk 10.11
-- enforces it.  The table holds only the rows seeded here, so it is dropped and made again, as mw_world is
DROP TABLE IF EXISTS `mw_world_rule`;
CREATE TABLE `mw_world_rule` (
  `world` tinyint unsigned NOT NULL,
  `plane` tinyint unsigned NOT NULL COMMENT '0 physical, 1 astral',
  `primary_world_mask` int unsigned NOT NULL COMMENT 'bit W: a class of world W may be the Primary here',
  `secondary_world_mask` int unsigned NOT NULL COMMENT 'bit W: a class of world W may be the Secondary here; 4294967295: any world; 0: no Secondary here',
  PRIMARY KEY (`world`, `plane`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: the class rule of a world and plane';

INSERT INTO `mw_world_rule` (`world`, `plane`, `primary_world_mask`, `secondary_world_mask`) VALUES
(0, 0, 33, 33),
(0, 1, 33, 4294967295),
(5, 0, 33, 33),
(5, 1, 33, 4294967295),
(1, 0, 2, 2),
(1, 1, 2, 4294967295),
(2, 0, 4, 4),
(2, 1, 4, 4294967295);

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
(0, 5, 'Priest', 'PRIEST', 1, 5, 5, 10, 16),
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
(5, 2, 'Cleric', 'EQ_CLERIC', 1, 5, 5, 10, 16),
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

-- Ragnarok Online (world 1; stage 10 chunk 10.1, D45, D362): one class per job line, its class_id the rAthena job id of the line's LAST job (its
-- record's class key is the same number); the job a character has reached inside the line stays mod-rowow's.  power_mask 256: RO SP (bit 8).
-- Clown / Gypsy is one class, the job by gender (mw_class_stage.stage_id_female).  The stand-ins are proposed by role (the owner's to decide, TODO T3)
DELETE FROM `mw_class` WHERE `world` = 1 AND `class_id` IN (23, 24, 25, 4008, 4009, 4010, 4011, 4012, 4013, 4015, 4016, 4017, 4018, 4019, 4020, 4047, 4049);
INSERT INTO `mw_class` (`world`, `class_id`, `name`, `token`, `power_mask`, `standin_wow_class`, `stat_wow_class`, `alignment_mask`, `role_mask`) VALUES
(1, 4008, 'Lord Knight', 'RO_LORD_KNIGHT', 256, 1, 1, 14, 2),
(1, 4015, 'Paladin', 'RO_PALADIN', 256, 2, 2, 2, 18),
(1, 4010, 'High Wizard', 'RO_HIGH_WIZARD', 256, 8, 8, 14, 8),
(1, 4017, 'Professor', 'RO_PROFESSOR', 256, 8, 8, 14, 16),
(1, 4012, 'Sniper', 'RO_SNIPER', 256, 3, 3, 14, 20),
(1, 4020, 'Clown / Gypsy', 'RO_CLOWN_GYPSY', 256, 4, 4, 14, 16),
(1, 4011, 'Whitesmith', 'RO_WHITESMITH', 256, 1, 1, 14, 18),
(1, 4019, 'Creator', 'RO_CREATOR', 256, 1, 1, 14, 18),
(1, 4013, 'Assassin Cross', 'RO_ASSASSIN_CROSS', 256, 4, 4, 8, 4),
(1, 4018, 'Stalker', 'RO_STALKER', 256, 4, 4, 8, 4),
(1, 4009, 'High Priest', 'RO_HIGH_PRIEST', 256, 5, 5, 2, 16),
(1, 4016, 'Champion', 'RO_CHAMPION', 256, 4, 4, 6, 20),
(1, 24, 'Gunslinger', 'RO_GUNSLINGER', 256, 3, 3, 14, 4),
(1, 25, 'Ninja', 'RO_NINJA', 256, 4, 4, 14, 4),
(1, 4047, 'Star Gladiator', 'RO_STAR_GLADIATOR', 256, 4, 4, 14, 20),
(1, 4049, 'Soul Linker', 'RO_SOUL_LINKER', 256, 8, 8, 14, 20),
(1, 23, 'Super Novice', 'RO_SUPER_NOVICE', 256, 1, 1, 14, 30);

-- City of Heroes (world 2; stage 10 chunk 10.1, D362): class_id 1 to 15 in the class matrix's order; the token is the module's archetype
-- ClassName, by which it finds the archetype.  power_mask 512: endurance (bit 9).  Sentinel has no archetype data: flags 1, not offered
DELETE FROM `mw_class` WHERE `world` = 2 AND `class_id` BETWEEN 1 AND 15;
INSERT INTO `mw_class` (`world`, `class_id`, `name`, `token`, `flags`, `power_mask`, `standin_wow_class`, `stat_wow_class`, `alignment_mask`, `role_mask`) VALUES
(2, 1, 'Blaster', 'Class_Blaster', 0, 512, 8, 8, 6, 8),
(2, 2, 'Brute', 'Class_Brute', 0, 512, 1, 1, 12, 2),
(2, 3, 'Controller', 'Class_Controller', 0, 512, 5, 5, 6, 16),
(2, 4, 'Corruptor', 'Class_Corruptor', 0, 512, 9, 9, 12, 24),
(2, 5, 'Defender', 'Class_Defender', 0, 512, 5, 5, 6, 24),
(2, 6, 'Dominator', 'Class_Dominator', 0, 512, 8, 8, 12, 8),
(2, 7, 'Mastermind', 'Class_Mastermind', 0, 512, 9, 9, 12, 16),
(2, 8, 'Scrapper', 'Class_Scrapper', 0, 512, 4, 4, 6, 4),
(2, 9, 'Sentinel', 'Class_Sentinel', 1, 512, 3, 3, 4, 4),
(2, 10, 'Stalker', 'Class_Stalker', 0, 512, 4, 4, 12, 4),
(2, 11, 'Tanker', 'Class_Tanker', 0, 512, 1, 1, 6, 2),
(2, 12, 'Peacebringer', 'Class_Peacebringer', 0, 512, 2, 2, 2, 26),
(2, 13, 'Warshade', 'Class_Warshade', 0, 512, 8, 8, 2, 10),
(2, 14, 'Arachnos Soldier', 'Class_Arachnos_Soldier', 0, 512, 1, 1, 8, 6),
(2, 15, 'Arachnos Widow', 'Class_Arachnos_Widow', 0, 512, 4, 4, 8, 12);

-- Stage 10 chunk 10.7 (D379): each world's list order, the owner's matrix file's order (rules\ClassMap-2026-12-14b.csv, the same order as 04b), 1 first
UPDATE `mw_class` SET `list_order` = CASE `class_id` WHEN 6 THEN 1 WHEN 11 THEN 2 WHEN 3 THEN 3 WHEN 8 THEN 4 WHEN 2 THEN 5 WHEN 5 THEN 6 WHEN 4 THEN 7
    WHEN 7 THEN 8 WHEN 9 THEN 9 WHEN 1 THEN 10 ELSE 0 END WHERE `world` = 0;
UPDATE `mw_class` SET `list_order` = CASE `class_id` WHEN 8 THEN 1 WHEN 15 THEN 2 WHEN 2 THEN 3 WHEN 6 THEN 4 WHEN 14 THEN 5 WHEN 13 THEN 6 WHEN 7 THEN 7
    WHEN 11 THEN 8 WHEN 3 THEN 9 WHEN 4 THEN 10 WHEN 9 THEN 11 WHEN 5 THEN 12 WHEN 10 THEN 13 WHEN 1 THEN 14 WHEN 12 THEN 15 ELSE 0 END WHERE `world` = 5;
UPDATE `mw_class` SET `list_order` = CASE `class_id` WHEN 4008 THEN 1 WHEN 4015 THEN 2 WHEN 4010 THEN 3 WHEN 4017 THEN 4 WHEN 4012 THEN 5 WHEN 4020 THEN 6
    WHEN 4011 THEN 7 WHEN 4019 THEN 8 WHEN 4013 THEN 9 WHEN 4018 THEN 10 WHEN 4009 THEN 11 WHEN 4016 THEN 12 WHEN 24 THEN 13 WHEN 25 THEN 14
    WHEN 4047 THEN 15 WHEN 4049 THEN 16 WHEN 23 THEN 17 ELSE 0 END WHERE `world` = 1;
UPDATE `mw_class` SET `list_order` = `class_id` WHERE `world` = 2 AND `class_id` BETWEEN 1 AND 15;

-- The job lines (stage 10 chunk 10.1, D45): each Ragnarok class's jobs in order, step 0 where the class starts; stage_id the rAthena job id,
-- stage_id_female the female job where it differs (0: the same); the names are the owner's matrix's.  The core reads it at startup
-- (MWClassInfo::Stages) and does not interpret it; mod-rowow enforces it.  The table holds only the rows seeded here, so it is dropped and made
-- again, as mw_world is
DROP TABLE IF EXISTS `mw_class_stage`;
CREATE TABLE `mw_class_stage` (
  `world` tinyint unsigned NOT NULL,
  `class_id` smallint unsigned NOT NULL,
  `step` tinyint unsigned NOT NULL COMMENT '0: where the class starts',
  `stage_id` smallint unsigned NOT NULL COMMENT 'the game''s own id of the stage (a Ragnarok job id)',
  `stage_id_female` smallint unsigned NOT NULL DEFAULT '0' COMMENT '0: the same as stage_id',
  `name` varchar(40) NOT NULL DEFAULT '',
  PRIMARY KEY (`world`, `class_id`, `step`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: the stages of a class''s line';

INSERT INTO `mw_class_stage` (`world`, `class_id`, `step`, `stage_id`, `stage_id_female`, `name`) VALUES
(1, 4008, 0, 0, 0, 'Novice'), (1, 4008, 1, 1, 0, 'Swordman'), (1, 4008, 2, 7, 0, 'Knight'), (1, 4008, 3, 4001, 0, 'High Novice'), (1, 4008, 4, 4002, 0, 'High Swordman'), (1, 4008, 5, 4008, 0, 'Lord Knight'),
(1, 4015, 0, 0, 0, 'Novice'), (1, 4015, 1, 1, 0, 'Swordman'), (1, 4015, 2, 14, 0, 'Crusader'), (1, 4015, 3, 4001, 0, 'High Novice'), (1, 4015, 4, 4002, 0, 'High Swordman'), (1, 4015, 5, 4015, 0, 'Paladin'),
(1, 4010, 0, 0, 0, 'Novice'), (1, 4010, 1, 2, 0, 'Mage'), (1, 4010, 2, 9, 0, 'Wizard'), (1, 4010, 3, 4001, 0, 'High Novice'), (1, 4010, 4, 4003, 0, 'High Mage'), (1, 4010, 5, 4010, 0, 'High Wizard'),
(1, 4017, 0, 0, 0, 'Novice'), (1, 4017, 1, 2, 0, 'Mage'), (1, 4017, 2, 16, 0, 'Sage'), (1, 4017, 3, 4001, 0, 'High Novice'), (1, 4017, 4, 4003, 0, 'High Mage'), (1, 4017, 5, 4017, 0, 'Professor'),
(1, 4012, 0, 0, 0, 'Novice'), (1, 4012, 1, 3, 0, 'Archer'), (1, 4012, 2, 11, 0, 'Hunter'), (1, 4012, 3, 4001, 0, 'High Novice'), (1, 4012, 4, 4004, 0, 'High Archer'), (1, 4012, 5, 4012, 0, 'Sniper'),
(1, 4020, 0, 0, 0, 'Novice'), (1, 4020, 1, 3, 0, 'Archer'), (1, 4020, 2, 19, 20, 'Bard / Dancer'), (1, 4020, 3, 4001, 0, 'High Novice'), (1, 4020, 4, 4004, 0, 'High Archer'), (1, 4020, 5, 4020, 4021, 'Clown / Gypsy'),
(1, 4011, 0, 0, 0, 'Novice'), (1, 4011, 1, 5, 0, 'Merchant'), (1, 4011, 2, 10, 0, 'Blacksmith'), (1, 4011, 3, 4001, 0, 'High Novice'), (1, 4011, 4, 4006, 0, 'High Merchant'), (1, 4011, 5, 4011, 0, 'Whitesmith'),
(1, 4019, 0, 0, 0, 'Novice'), (1, 4019, 1, 5, 0, 'Merchant'), (1, 4019, 2, 18, 0, 'Alchemist'), (1, 4019, 3, 4001, 0, 'High Novice'), (1, 4019, 4, 4006, 0, 'High Merchant'), (1, 4019, 5, 4019, 0, 'Creator'),
(1, 4013, 0, 0, 0, 'Novice'), (1, 4013, 1, 6, 0, 'Thief'), (1, 4013, 2, 12, 0, 'Assassin'), (1, 4013, 3, 4001, 0, 'High Novice'), (1, 4013, 4, 4007, 0, 'High Thief'), (1, 4013, 5, 4013, 0, 'Assassin Cross'),
(1, 4018, 0, 0, 0, 'Novice'), (1, 4018, 1, 6, 0, 'Thief'), (1, 4018, 2, 17, 0, 'Rogue'), (1, 4018, 3, 4001, 0, 'High Novice'), (1, 4018, 4, 4007, 0, 'High Thief'), (1, 4018, 5, 4018, 0, 'Stalker'),
(1, 4009, 0, 0, 0, 'Novice'), (1, 4009, 1, 4, 0, 'Acolyte'), (1, 4009, 2, 8, 0, 'Priest'), (1, 4009, 3, 4001, 0, 'High Novice'), (1, 4009, 4, 4005, 0, 'High Acolyte'), (1, 4009, 5, 4009, 0, 'High Priest'),
(1, 4016, 0, 0, 0, 'Novice'), (1, 4016, 1, 4, 0, 'Acolyte'), (1, 4016, 2, 15, 0, 'Monk'), (1, 4016, 3, 4001, 0, 'High Novice'), (1, 4016, 4, 4005, 0, 'High Acolyte'), (1, 4016, 5, 4016, 0, 'Champion'),
(1, 24, 0, 0, 0, 'Novice'), (1, 24, 1, 24, 0, 'Gunslinger'),
(1, 25, 0, 0, 0, 'Novice'), (1, 25, 1, 25, 0, 'Ninja'),
(1, 4047, 0, 0, 0, 'Novice'), (1, 4047, 1, 4046, 0, 'TaeKwon'), (1, 4047, 2, 4047, 0, 'Star Gladiator'),
(1, 4049, 0, 0, 0, 'Novice'), (1, 4049, 1, 4046, 0, 'TaeKwon'), (1, 4049, 2, 4049, 0, 'Soul Linker'),
(1, 23, 0, 0, 0, 'Novice'), (1, 23, 1, 23, 0, 'Super Novice');
