-- MW-DEV A1b (Lane Core, CORE-QUEUE 6a; research 17a, plan A1b, T874 Q-I1): astral travel.  Re-runnable: CREATE TABLE IF NOT EXISTS (no seed
-- rows: every astral plane stays closed) and DELETE then INSERT of the .mwastral help rows only.
--
-- mw_world_astral: a world's astral switch.  No row, or astral_open 0: the world's astral plane is closed (nobody is sent to an astral twin of
-- its maps).  Written by the worldserver's .mwastral open (a row with 1 to open, the row deleted to close) and by a world's module SQL once its
-- data resolves on twins (named rev_17971101..._mod_<x>_...); read at startup (MapWorlds::LoadAstralOpen).

CREATE TABLE IF NOT EXISTS `mw_world_astral` (
  `world` tinyint unsigned NOT NULL COMMENT 'mw_world.world',
  `astral_open` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '1: the world''s astral plane is open to play',
  `comment` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`world`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds planes: each world''s astral switch (no row: closed)';

DELETE FROM `command` WHERE `name` IN ('mwastral', 'mwastral go', 'mwastral open', 'mwastral access');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwastral', 2, 'Syntax: .mwastral info|load|spawn|go|open|access\r\n\r\nAstral worlds (MergedWorlds planes): each physical map has an astral twin at its id + 10000 that loads the physical spawns minus the physical-only ones. A character stands on a twin only while its world''s astral plane is open and the character has astral access (the access bit, or a GM account).'),
('mwastral go', 2, 'Syntax: .mwastral go astral|physical\r\n\r\nMoves you to the astral twin of the map you are on, or back to its physical map, at the same place. Refused while that world''s astral plane is closed or you have no astral access.'),
('mwastral open', 3, 'Syntax: .mwastral open <world> 0|1\r\n\r\nOpens (1) or closes (0) a world''s astral plane, at once and in mw_world_astral. Closing is refused while any character is on, or on its way to, an astral map of that world.'),
('mwastral access', 3, 'Syntax: .mwastral access <name> on|off\r\n\r\nGives or takes a character''s astral access (mw_character.flags 0x20). Online or offline; a character standing on an astral map keeps its place until its next teleport or login.');
