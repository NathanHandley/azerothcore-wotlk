-- MW-DEV A1a (Lane Core, CORE-QUEUE 6a; research 17a 10.3, 17b 8.4, 17c 11.1): astral worlds, spawn safety.  Re-runnable: CREATE TABLE IF NOT
-- EXISTS (no seed rows) and DELETE then INSERT of the .mwastral help rows only.
--
-- mw_spawn_astral_exclude: a physical spawn its map's astral twin (map id + 10000) does not load; written by the worldserver's .npc/.gobject
-- add (a spawn added on a physical map is physical only) and .npc/.gobject delete on a twin, and by hand.  mw_world_map: the world of each
-- physical map that is not Azeroth's, rewritten by the worldserver at startup (after the modules registered their maps), read by tools only.

CREATE TABLE IF NOT EXISTS `mw_spawn_astral_exclude` (
  `type` tinyint unsigned NOT NULL COMMENT '0 creature, 1 gameobject',
  `guid` int unsigned NOT NULL COMMENT 'a spawn on a physical map that its astral twin does not load',
  `astral_guid` int unsigned NOT NULL DEFAULT '0' COMMENT '0, or the astral-only spawn that replaces it (a detached copy); for tools and the database site',
  `comment` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`type`,`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds planes: physical-only spawns';

CREATE TABLE IF NOT EXISTS `mw_world_map` (
  `map` smallint unsigned NOT NULL COMMENT 'a physical map id',
  `world` tinyint unsigned NOT NULL COMMENT 'mw_world.world',
  PRIMARY KEY (`map`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds: the world of each map that is not Azeroth''s; rewritten by the worldserver at startup from MapWorlds, read by tools and the database site only';

DELETE FROM `command` WHERE `name` IN ('mwastral', 'mwastral info', 'mwastral load', 'mwastral spawn');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwastral', 2, 'Syntax: .mwastral info|load|spawn\r\n\r\nAstral worlds (MergedWorlds planes): each physical map has an astral twin at its id + 10000 that loads the physical spawns minus the physical-only ones. Read only: these commands move no player and write no row.'),
('mwastral info', 2, 'Syntax: .mwastral info [map]\r\n\r\nA map id (yours if none; name one from the console): its data id, plane, world and whether that plane is open; the live astral maps; the physical-only spawns loaded at startup.'),
('mwastral load', 3, 'Syntax: .mwastral load <physical map> <x> <y>\r\n\r\nCreates the astral twin of a physical continent if it is not up and loads the grid at x y on it, then reports the creatures and game objects loaded there against the physical map''s spawn rows (and the physical-only and astral-only ones). Nobody is moved.'),
('mwastral spawn', 2, 'Syntax: .mwastral spawn creature|gameobject <guid>\r\n\r\nWhether a spawn is shared by a physical map and its astral twin, physical only (mw_spawn_astral_exclude, or added on a physical map) or astral only (its row is on an astral map).');
