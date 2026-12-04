--
-- MergedWorlds class system, stage 9 chunk 9.1 (MW-DEV, E:\MW\SHARED.md sections 10 and 11; design MWDevNotes\research\13-stage9-four-inventories-spec.md
-- sections 3.3 and 3.5, D300, D301, D316): the carried inventories of the classes.
--
-- A character has up to four carried inventories (a backpack of 16 places, four bag places and the bags in them): the Shared one, and one for the
-- class in each class slot (Primary, Secondary, Bonus).  The Shared inventory stays in character_inventory, at the places it has today: this file
-- changes no row of it, and every existing character's one inventory simply is its Shared inventory.  A class's inventory is rows of this table,
-- keyed by the CLASS (world, class_key: the key of its record and of its equipment rows in character_world_item kind 1), never by the class slot,
-- with each item's home place inside that inventory (bag 0 and slot 19 to 22 a bag place, 23 to 38 a backpack place, the stock slot numbers; or the
-- item guid of the bag it is in and the place in that bag).  A row never says which inventory is selected.  Read at login and at a class switch's
-- reload, written in the character's save (a plain INSERT after the item's rows are deleted from every item table), deleted with the character,
-- carried by the player dump (its columns are named as character_inventory's, so it is the same table type there).
--
-- The primary key on item alone is deliberate (as on character_inventory, character_world_item and mw_character_combo_inventory): a second row for one
-- item cannot exist.  The unique key is the home place.
--
-- Additive only, safe to run again: the table is made only when it does not exist.  No table is altered or dropped, no row is written.

CREATE TABLE IF NOT EXISTS `mw_character_inventory` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'The class''s world (MW_WORLD_*)',
  `class_key` int unsigned NOT NULL COMMENT 'The class key (mw_character_class.class_key; the class id for WoW and EverQuest)',
  `bag` int unsigned NOT NULL DEFAULT '0' COMMENT '0, or the item guid of the bag the item is in (a bag of the same inventory)',
  `slot` tinyint unsigned NOT NULL COMMENT 'bag 0: 19 to 22 a bag place, 23 to 38 a backpack place; else the place inside the bag',
  `item` int unsigned NOT NULL COMMENT 'item_instance guid',
  PRIMARY KEY (`item`),
  UNIQUE KEY `idx_place` (`guid`, `world`, `class_key`, `bag`, `slot`),
  KEY `idx_guid` (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: the carried inventories of the classes';
