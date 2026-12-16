--
-- MergedWorlds class system, stage 8 chunk 8.1 (MW-DEV, E:\MW\SHARED.md sections 10 and 11; design MWDevNotes\research\12-stage8-equipment-per-class-spec.md
-- section 3.2): equipment per class.
--
-- mw_character_combo_equip_choice: for each pair (Primary p_world, p_key; Secondary s_world, s_key, 255 and 0 for none) and each group (slot: a stock
-- equipment slot's number 0 to 18; 19 EverQuest Face and 20 EverQuest Arms later), which class slot's item is the active one (choice: 0 none,
-- 1 Primary, 2 Secondary, 3 Bonus).  The class whose slot a choice names owns the item in that stock slot.  A group with no row has a derived choice,
-- written at the next save.  Read at login, written in the character's save with the items and in the class switch engine's transaction 2 for the
-- pair it enters, deleted with the character, carried by the player dump.
--
-- Nothing else changes in the schema: a class's items that are not in a stock slot are character_world_item rows of kind 1 (class equipment), keyed by
-- the class (world, set_key = class key, slot = group); the table's keys already allow them (primary key item, unique key guid, kind, world, set_key,
-- slot).  mw_character_combo_inventory stays as it is and becomes an inbox.  No row is changed by this file: every character's changeover runs at its
-- next login, in the server (Player::_LoadClassEquipment, mw_character.flags bit 0x10).
--
-- Additive only, safe to run again: the table is made only when it does not exist.

CREATE TABLE IF NOT EXISTS `mw_character_combo_equip_choice` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `p_world` tinyint unsigned NOT NULL COMMENT 'The pair''s Primary: world',
  `p_key` int unsigned NOT NULL COMMENT 'The pair''s Primary: class key',
  `s_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'The pair''s Secondary: world (255 none)',
  `s_key` int unsigned NOT NULL DEFAULT '0' COMMENT 'The pair''s Secondary: class key (0 none)',
  `slot` tinyint unsigned NOT NULL COMMENT 'The group: a stock equipment slot 0-18, 19 Face, 20 Arms',
  `choice` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0 none, 1 Primary, 2 Secondary, 3 Bonus: the class slot whose item is the active one',
  PRIMARY KEY (`guid`, `p_world`, `p_key`, `s_world`, `s_key`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: the active class of each equipment group, per pair';
