-- MW-DEV 37-E1 (Lane Core, CORE-QUEUE 8f; research 37 Revision 1, scratch\lane\e37\PLAN.md Rev 1): cross-world experience baseline tables (dark).
-- Re-runnable: CREATE TABLE IF NOT EXISTS (no seed rows) and DELETE then INSERT of the .mwclass xp help row only.  No existing row is changed.
--
-- mw_world_xp_baseline: overrides of the worldserver's built ordinary same-level kill per world and level (MWExperience.h).  A row replaces the
-- built value of its level only; tuning ships as update files, never hand-entered on a release world.  World 5 (Norrath) reads world 0's rows
-- (O-178): its rows are skipped with an error line.

CREATE TABLE IF NOT EXISTS `mw_world_xp_baseline` (
  `world` tinyint unsigned NOT NULL COMMENT 'mw_world.world (0 Azeroth, 1 Midgard, 2 Primal Earth; 5 Norrath reads 0)',
  `level` tinyint unsigned NOT NULL COMMENT '1-100',
  `base_xp` double NOT NULL DEFAULT '0' COMMENT 'the ordinary same-level kill of this level; 0 = no share at this level',
  `job_xp` double NOT NULL DEFAULT '0' COMMENT 'Ragnarok job experience of the same kill; 0 elsewhere',
  `note` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`world`,`level`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds research 37: overrides of the built ordinary-kill baseline; no rows by default';

-- One help row, on the parent node only: the three leaves are RBAC-gated (cs_debug.cpp), and a `command` row for a leaf would log a WARN at every
-- start and replace its RBAC permission with the row's security level (ChatCommand.cpp LoadCommandMap).  The DELETE still clears all four names.
DELETE FROM `command` WHERE `name` IN ('mwclass xp', 'mwclass xp baseline', 'mwclass xp simulate', 'mwclass xp reload');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwclass xp', 2, 'Syntax: .mwclass xp baseline <world> [level]\r\n        .mwclass xp simulate <world> <bodyLevel> <amount> [classWorld classLevel]\r\n        .mwclass xp reload\r\n\r\nCross-world experience (research 37): the per-world baseline tables, the ordinary same-level kill of each level (0 Azeroth, 1 Midgard, 2 Primal Earth; 5 Norrath reads 0). baseline: a world''s rows in lines of ten (* filled hole, ! override row), or one level with its base and job value and whether it was built, filled or overridden. simulate: the kill-equivalent of an amount the body earned in a world at a level, and the Secondary''s credit (one class, or one of each built world at the body''s level) with the current MW.Experience settings. reload: rebuilds the tables from the formulas, the modules and mw_world_xp_baseline, one line per world. This build awards no share; baseline and simulate give nothing.');
