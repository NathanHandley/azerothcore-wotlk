-- MW-DEV 18.26 (PLAN-1826): the per-world teleport spells.  Re-runnable: CREATE TABLE IF NOT EXISTS, then DELETE and INSERT of the five rows below by
-- their keys; any other row stays.  It reads no other table, so its place in the order does not matter.
--
-- mw_world_teleport: the spell that takes a character to a world, read once at startup (MWWorldTeleport::Load).  The core grants the spells itself, so
-- there are no spell_script_names and no playercreateinfo_spell_custom rows for them.  A row whose spell is not in Spell.dbc, or whose world has no
-- module on the server, is left out with one INFO line.  86800-86899 is the core's band; 200000 is mod-rowow's and 299900 mod-cityofheroes' spell.

CREATE TABLE IF NOT EXISTS `mw_world_teleport` (
  `world` tinyint unsigned NOT NULL COMMENT 'mw_world.world',
  `side` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0 a world with one side; Primal Earth: 1 Paragon City, 2 the Rogue Isles',
  `spell` int unsigned NOT NULL COMMENT 'the teleport spell of this world and side',
  PRIMARY KEY (`world`,`side`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds 18.26: the per-world teleport spells';

DELETE FROM `mw_world_teleport` WHERE (`world`, `side`) IN ((0, 0), (5, 0), (1, 0), (2, 1), (2, 2));
INSERT INTO `mw_world_teleport` (`world`, `side`, `spell`) VALUES
(0, 0, 86800),
(5, 0, 86801),
(1, 0, 200000),
(2, 1, 299900),
(2, 2, 86802);
