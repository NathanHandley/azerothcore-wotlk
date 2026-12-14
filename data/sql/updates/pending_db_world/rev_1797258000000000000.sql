-- MergedWorlds class matrix 2026-12-14b (T1258; MWDevNotes\rules\ClassMap-2026-12-14b.csv): WoW Priest and EverQuest Cleric are Support only
-- (role_mask 16 = Support 4; was 24 = Caster 3 + Support 4).  The class registry's seed rev_1796178041357046900.sql carries the same values for a
-- new database; this file sets them on a database that applied that seed before 2026-12-14, where the updater does not run a changed file
-- again (Updates.Redundancy off, or the file archived).  Safe to run again: it sets fixed values.
UPDATE `mw_class` SET `role_mask` = 16 WHERE `world` = 0 AND `class_id` = 5;
UPDATE `mw_class` SET `role_mask` = 16 WHERE `world` = 5 AND `class_id` = 2;
