-- MW-DEV 37-E1 (Lane Core, CORE-QUEUE 8f; research 37 Revision 1, scratch\lane\e37\PLAN.md Rev 1): cross-world experience baseline tables (dark).
-- Re-runnable: CREATE TABLE IF NOT EXISTS (no seed rows) and a DELETE of the .mwclass xp help names only.  No existing row is changed.
--
-- mw_world_xp_baseline: overrides of the worldserver's built ordinary same-level kill per world and level (MWExperience.h).  A row replaces the
-- fields it gives for its level only: a field of 0 is "not overridden" (base_xp 0 keeps the built or filled base, job_xp 0 the built or filled
-- job; a row with both 0 sets nothing).  Values are absolute, at current rates: an Azeroth row is NOT rescaled by Rate.XP.Kill, so retune it
-- when the rate changes.  Tuning ships as update files, never hand-entered on a release world.  World 5 (Norrath) reads world 0's rows (O-178):
-- its rows are skipped with an error line.  A world database without this table builds without overrides (one WARN line at each build).

CREATE TABLE IF NOT EXISTS `mw_world_xp_baseline` (
  `world` tinyint unsigned NOT NULL COMMENT 'mw_world.world (0 Azeroth, 1 Midgard, 2 Primal Earth; 5 Norrath reads 0)',
  `level` tinyint unsigned NOT NULL COMMENT '1-100',
  `base_xp` double NOT NULL DEFAULT '0' COMMENT 'the ordinary same-level kill of this level at current rates; 0 = not overridden',
  `job_xp` double NOT NULL DEFAULT '0' COMMENT 'Ragnarok job experience of the same kill; 0 = not overridden',
  `note` varchar(255) NOT NULL DEFAULT '',
  PRIMARY KEY (`world`,`level`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds research 37: overrides of the built ordinary-kill baseline; no rows by default';

-- No help rows (review N6): the three leaves are RBAC-gated (cs_debug.cpp), and a `command` row for a leaf would log a WARN at every start and
-- replace its RBAC permission with the row's security level (ChatCommand.cpp LoadCommandMap); a row on the parent `mwclass xp` is never shown
-- (SendCommandHelp prints help only for a node with a handler).  The DELETE clears any row an earlier copy of this file wrote.
DELETE FROM `command` WHERE `name` IN ('mwclass xp', 'mwclass xp baseline', 'mwclass xp simulate', 'mwclass xp reload');
