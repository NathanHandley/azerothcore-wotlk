--
-- MW-DEV 66c, core transmog: the four tables (MWDevNotes research 20 Revision 1 section 5, D800; the 66e design
-- E:\MW\mw-dev4\scratch\lane\66e-DESIGN.md Rev 2 section 2.1, E1: all four in this one file).
--
-- Per character, keyed by guid (no account table). Worlds are the core's MWWorld numbers (0 Azeroth, 1 Midgard, 2 Primal Earth, 5 Norrath);
-- slots are EQUIPMENT_SLOT_* (0-18) in every world (E8). Item columns hold item_template entries, never item guids.
--   - mw_character_appearance_learned: the appearances a character has learned (66c), with when and how (MWAppearanceSource: 0 bound, 1 quest,
--     2 imported, 3 quest history, 4 owned at the go-live, 5 consumed, 6 GM; 7 reserved, never written).
--   - mw_character_appearance_applied: the look applied per world and slot (66e); item 0 with hidden 1 hides the slot (D804).
--   - mw_character_outfit, mw_character_outfit_slot: up to 20 outfits per world (66e-2); a name is unique per (guid, world) without case,
--     checked by the core, not a key.
--
-- Module files that depend on these tables are named after this file's stem (T693): rev_1797130000000000000_mod_<module>_....sql.
-- Additive only, safe to run again (Updates.Redundancy): every table is created only while missing. No table is dropped or rewritten, and a schema
-- change found later is a new file, never an edit of this one (T694). The first-login marker is a bit of mw_character.flags (0x80), no column.

CREATE TABLE IF NOT EXISTS `mw_character_appearance_learned` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `item` int unsigned NOT NULL COMMENT 'item_template entry',
  `learned_at` int unsigned NOT NULL DEFAULT '0' COMMENT 'Unix time; the list''s newest first',
  `source` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'MWAppearanceSource: 0 bound, 1 quest, 2 imported, 3 quest history, 4 owned at the go-live, 5 consumed, 6 GM',
  PRIMARY KEY (`guid`, `item`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66c transmog: the appearances a character has learned';

CREATE TABLE IF NOT EXISTS `mw_character_appearance_applied` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'MWWorld: 0, 1, 5 today',
  `slot` tinyint unsigned NOT NULL COMMENT 'EQUIPMENT_SLOT_* (0-18) in every world',
  `item` int unsigned NOT NULL DEFAULT '0' COMMENT 'item_template entry; 0 with hidden = 1',
  `hidden` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '1: draw nothing in this slot (D804)',
  PRIMARY KEY (`guid`, `world`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66c transmog (written by 66e): the applied look per world and slot';

CREATE TABLE IF NOT EXISTS `mw_character_outfit` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'MWWorld',
  `outfit` tinyint unsigned NOT NULL COMMENT '0-19',
  `name` varchar(31) NOT NULL COMMENT '31 letters; unique per (guid, world) without case, checked by the core',
  `icon` int unsigned NOT NULL DEFAULT '0' COMMENT 'An item_template entry; 0: the first set slot''s',
  PRIMARY KEY (`guid`, `world`, `outfit`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66c transmog (written by 66e-2): the outfits per world';

CREATE TABLE IF NOT EXISTS `mw_character_outfit_slot` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'MWWorld',
  `outfit` tinyint unsigned NOT NULL COMMENT '0-19',
  `slot` tinyint unsigned NOT NULL COMMENT 'EQUIPMENT_SLOT_*',
  `item` int unsigned NOT NULL DEFAULT '0' COMMENT 'item_template entry; 0 with hidden = 1',
  `hidden` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '1: the outfit hides this slot (D804)',
  PRIMARY KEY (`guid`, `world`, `outfit`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66c transmog (written by 66e-2): the slots of each outfit';
