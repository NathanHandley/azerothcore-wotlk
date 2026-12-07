--
-- MergedWorlds class system, stage 10 chunk 10.11 (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\research\15a-primary-of-the-world-spec.md
-- section 3.1 with research 15b section 2.3, D377 and D389): the remembered class set of each place (world and plane) a character has stood on.
--
-- A border (a far teleport to a map whose world and plane the character's Primary and Secondary do not fit, mw_world_rule) changes the set in one
-- switch of the class switch engine; the set left is written here for the PLACE left, in that switch's transaction 2, and the save keeps the row of the
-- place stood on when the set there changes.  Read by Player::ResolveBorderSet's step (b) (the way back) and its Fill.  Never written while the set does
-- not fit the place.  A character that never crossed a border has no row.  Loaded with the class set at login, deleted with the character, carried by
-- the player dump.  secondary_world 255 = no Secondary.
--
-- Additive only, safe to run again: the table is made only when it does not exist.  No table is altered or dropped, no row is written.

CREATE TABLE IF NOT EXISTS `mw_character_world_set` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'The place''s world (MW_WORLD_*)',
  `plane` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'The place''s plane (0 physical, 1 astral)',
  `primary_world` tinyint unsigned NOT NULL COMMENT 'The remembered Primary''s world',
  `primary_key` int unsigned NOT NULL COMMENT 'The remembered Primary''s class key (its class id)',
  `secondary_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'The remembered Secondary''s world, 255 none',
  `secondary_key` int unsigned NOT NULL DEFAULT '0' COMMENT 'The remembered Secondary''s class key (its class id), 0 none',
  `updated_at` int unsigned NOT NULL DEFAULT '0' COMMENT 'Unix time of the write',
  PRIMARY KEY (`guid`, `world`, `plane`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: the remembered class set of each place';
