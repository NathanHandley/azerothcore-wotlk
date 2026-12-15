-- MergedWorlds class system, Lane Core classset31 step C (gate plan C2, 2026-12-15): the astral (plane 1) class rules take the physical masks.
-- rev_1796178041357046900.sql shipped the astral rows with secondary_world_mask 4294967295 (any world); a place's Secondary is now its own
-- world's on both planes, as on the physical plane: Azeroth and Norrath 33 (worlds 0 and 5), Midgard 2 (world 1), Primal Earth 4 (world 2).
-- The Primary masks are already the physical ones and are set again here.  Re-runnable: the same values every run.  The rows are set, never
-- deleted (with no row the loader derives an astral Secondary of any world).  The astral planes are closed (MapWorlds::IsPlaneOpen), so
-- nothing reads these rows today.
UPDATE `mw_world_rule` SET `primary_world_mask` = 33, `secondary_world_mask` = 33 WHERE `plane` = 1 AND `world` IN (0, 5);
UPDATE `mw_world_rule` SET `primary_world_mask` = 2, `secondary_world_mask` = 2 WHERE `plane` = 1 AND `world` = 1;
UPDATE `mw_world_rule` SET `primary_world_mask` = 4, `secondary_world_mask` = 4 WHERE `plane` = 1 AND `world` = 2;
