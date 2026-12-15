-- MW-DEV (Lane Core feed50): the 50% Secondary feed retires the cross-world baseline (37-E1, rev_1797120000000000000.sql).  Re-runnable.
-- The worldserver no longer reads mw_world_xp_baseline, and `.mwclass xp baseline` / `.mwclass xp reload` are gone (`.mwclass xp simulate` stays).
DROP TABLE IF EXISTS `mw_world_xp_baseline`;
DELETE FROM `command` WHERE `name` IN ('mwclass xp baseline', 'mwclass xp reload');
