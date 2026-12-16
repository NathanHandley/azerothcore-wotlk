--
-- MergedWorlds class system, stage 3a-1 (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md 4.1 and appendix B.1): the tables the
-- class switch engine parks a character's rows in.  Nothing writes them yet (stage 3a-2 does); a server from before this never reads them.
--
-- Per class, keyed (guid, world, class_key) as mw_character_class, holding the rows of a class that is NOT active, with the value columns of
-- the live table each one parks: mw_character_class_spell (character_spell), _skill (character_skills), _talent (character_talent), _glyphs
-- (character_glyphs), and per Primary class _queststatus (character_queststatus) and _queststatus_rewarded (character_queststatus_rewarded).
-- Per combination, keyed (guid, p_world, p_key, s_world, s_key), a Secondary world of 255 with key 0 being none: mw_character_combo_action
-- (character_action), _aura (character_aura, with the extended effect columns) and _inventory (the worn items, slots 0-18 and 237, of a parked
-- combination: a row means the item is NOT live; the item is unique across the table).
-- mw_character_class gains `flags` (bit 0 native, bit 1 imported: DESIGN.md B.0's import marks) and character_pet gains `mw_world` and
-- `mw_class_key`, the class that owns the pet (255 and 0: none yet).  The legacy eq_owner / eq_eqclass / multi_class_* columns are untouched.
--
-- Additive only: new tables, and new columns with defaults added at the end of their tables.  Safe to run again: the tables are made only if
-- they are not there and each column only while it is missing.

CREATE TABLE IF NOT EXISTS `mw_character_class_spell` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `spell` int unsigned NOT NULL DEFAULT '0' COMMENT 'Spell Identifier',
  `specMask` tinyint unsigned NOT NULL DEFAULT '1',
  PRIMARY KEY (`guid`, `world`, `class_key`, `spell`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: spells of a class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_class_skill` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `skill` smallint unsigned NOT NULL,
  `value` smallint unsigned NOT NULL,
  `max` smallint unsigned NOT NULL,
  PRIMARY KEY (`guid`, `world`, `class_key`, `skill`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: skills of a class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_class_talent` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `spell` int unsigned NOT NULL,
  `specMask` tinyint unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `class_key`, `spell`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: talents of a class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_class_glyphs` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `talentGroup` tinyint unsigned NOT NULL DEFAULT '0',
  `glyph1` smallint unsigned DEFAULT '0',
  `glyph2` smallint unsigned DEFAULT '0',
  `glyph3` smallint unsigned DEFAULT '0',
  `glyph4` smallint unsigned DEFAULT '0',
  `glyph5` smallint unsigned DEFAULT '0',
  `glyph6` smallint unsigned DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `class_key`, `talentGroup`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: glyphs of a class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_class_queststatus` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'The Primary class the quest log belongs to',
  `class_key` int unsigned NOT NULL,
  `quest` int unsigned NOT NULL DEFAULT '0' COMMENT 'Quest Identifier',
  `status` tinyint unsigned NOT NULL DEFAULT '0',
  `explored` tinyint unsigned NOT NULL DEFAULT '0',
  `timer` int unsigned NOT NULL DEFAULT '0',
  `mobcount1` smallint unsigned NOT NULL DEFAULT '0',
  `mobcount2` smallint unsigned NOT NULL DEFAULT '0',
  `mobcount3` smallint unsigned NOT NULL DEFAULT '0',
  `mobcount4` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount1` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount2` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount3` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount4` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount5` smallint unsigned NOT NULL DEFAULT '0',
  `itemcount6` smallint unsigned NOT NULL DEFAULT '0',
  `playercount` smallint unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `class_key`, `quest`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: quest log of a Primary class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_class_queststatus_rewarded` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'The Primary class the quest history belongs to',
  `class_key` int unsigned NOT NULL,
  `quest` int unsigned NOT NULL DEFAULT '0' COMMENT 'Quest Identifier',
  `active` tinyint unsigned NOT NULL DEFAULT '1',
  PRIMARY KEY (`guid`, `world`, `class_key`, `quest`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: rewarded quests of a Primary class that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_combo_action` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `p_world` tinyint unsigned NOT NULL COMMENT 'Primary class',
  `p_key` int unsigned NOT NULL,
  `s_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'Secondary class, 255 for none',
  `s_key` int unsigned NOT NULL DEFAULT '0',
  `spec` tinyint unsigned NOT NULL DEFAULT '0',
  `button` tinyint unsigned NOT NULL DEFAULT '0',
  `action` int unsigned NOT NULL DEFAULT '0',
  `type` tinyint unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `p_world`, `p_key`, `s_world`, `s_key`, `spec`, `button`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: action bars of a class combination that is not active';

CREATE TABLE IF NOT EXISTS `mw_character_combo_aura` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `p_world` tinyint unsigned NOT NULL COMMENT 'Primary class',
  `p_key` int unsigned NOT NULL,
  `s_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'Secondary class, 255 for none',
  `s_key` int unsigned NOT NULL DEFAULT '0',
  `casterGuid` bigint unsigned NOT NULL DEFAULT '0' COMMENT 'Full Global Unique Identifier',
  `itemGuid` bigint unsigned NOT NULL DEFAULT '0',
  `spell` int unsigned NOT NULL DEFAULT '0',
  `effectMask` smallint unsigned NOT NULL DEFAULT '0',
  `recalculateMask` smallint unsigned NOT NULL DEFAULT '0',
  `stackCount` tinyint unsigned NOT NULL DEFAULT '1',
  `amount0` int NOT NULL DEFAULT '0',
  `amount1` int NOT NULL DEFAULT '0',
  `amount2` int NOT NULL DEFAULT '0',
  `base_amount0` int NOT NULL DEFAULT '0',
  `base_amount1` int NOT NULL DEFAULT '0',
  `base_amount2` int NOT NULL DEFAULT '0',
  `maxDuration` int NOT NULL DEFAULT '0',
  `remainTime` int NOT NULL DEFAULT '0',
  `remainCharges` tinyint unsigned NOT NULL DEFAULT '0',
  `amount3` int NOT NULL DEFAULT '0',
  `amount4` int NOT NULL DEFAULT '0',
  `amount5` int NOT NULL DEFAULT '0',
  `amount6` int NOT NULL DEFAULT '0',
  `amount7` int NOT NULL DEFAULT '0',
  `amount8` int NOT NULL DEFAULT '0',
  `amount9` int NOT NULL DEFAULT '0',
  `amount10` int NOT NULL DEFAULT '0',
  `amount11` int NOT NULL DEFAULT '0',
  `base_amount3` int NOT NULL DEFAULT '0',
  `base_amount4` int NOT NULL DEFAULT '0',
  `base_amount5` int NOT NULL DEFAULT '0',
  `base_amount6` int NOT NULL DEFAULT '0',
  `base_amount7` int NOT NULL DEFAULT '0',
  `base_amount8` int NOT NULL DEFAULT '0',
  `base_amount9` int NOT NULL DEFAULT '0',
  `base_amount10` int NOT NULL DEFAULT '0',
  `base_amount11` int NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `p_world`, `p_key`, `s_world`, `s_key`, `casterGuid`, `itemGuid`, `spell`, `effectMask`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: auras of a class combination that is not active, remaining time frozen';

CREATE TABLE IF NOT EXISTS `mw_character_combo_inventory` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `p_world` tinyint unsigned NOT NULL COMMENT 'Primary class',
  `p_key` int unsigned NOT NULL,
  `s_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'Secondary class, 255 for none',
  `s_key` int unsigned NOT NULL DEFAULT '0',
  `slot` tinyint unsigned NOT NULL COMMENT 'Equipment slot 0-18, or 237 the light source',
  `item` int unsigned NOT NULL COMMENT 'item_instance guid; a row means the item is not live',
  PRIMARY KEY (`guid`, `p_world`, `p_key`, `s_world`, `s_key`, `slot`),
  UNIQUE KEY `item` (`item`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: worn items of a class combination that is not active';

SET @mwClassFlagsColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_class' AND COLUMN_NAME = 'flags');
SET @mwClassFlagsStatement = IF(@mwClassFlagsColumnCount = 0,
    'ALTER TABLE `mw_character_class` ADD COLUMN `flags` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''Bit 0 native, bit 1 imported (DESIGN.md B.0)''',
    'SELECT 1');
PREPARE mwClassFlagsPrepared FROM @mwClassFlagsStatement;
EXECUTE mwClassFlagsPrepared;
DEALLOCATE PREPARE mwClassFlagsPrepared;

SET @mwPetWorldColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_pet' AND COLUMN_NAME = 'mw_world');
SET @mwPetWorldStatement = IF(@mwPetWorldColumnCount = 0,
    'ALTER TABLE `character_pet` ADD COLUMN `mw_world` tinyint unsigned NOT NULL DEFAULT ''255'' COMMENT ''MergedWorlds: world of the class that owns the pet, 255 for none''',
    'SELECT 1');
PREPARE mwPetWorldPrepared FROM @mwPetWorldStatement;
EXECUTE mwPetWorldPrepared;
DEALLOCATE PREPARE mwPetWorldPrepared;

SET @mwPetClassKeyColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_pet' AND COLUMN_NAME = 'mw_class_key');
SET @mwPetClassKeyStatement = IF(@mwPetClassKeyColumnCount = 0,
    'ALTER TABLE `character_pet` ADD COLUMN `mw_class_key` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: class key of the class that owns the pet''',
    'SELECT 1');
PREPARE mwPetClassKeyPrepared FROM @mwPetClassKeyStatement;
EXECUTE mwPetClassKeyPrepared;
DEALLOCATE PREPARE mwPetClassKeyPrepared;
