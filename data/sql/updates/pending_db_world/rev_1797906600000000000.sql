-- 66k K3 (G10 step 3): mod-transmog leaves the release, so its Transmogrifier NPCs (creature_template 190010, 190011) lose their script
-- and their spawns.  Without this, every start logs "Script named 'npc_transmogrifier' is assigned in the database, but has no code!"
-- (an ERROR).  Lane Core's review M1 + A1: every row that points at the spawns' guids goes first (an orphan is its own start-up ERROR).
-- One guid subquery per table, so a second run finds nothing and changes nothing.  The templates stay, with an empty ScriptName (the
-- item, gossip and text leftovers are harmless, G10 step 9).  The release worlds (0522 Blue, 0553) key a spawn by one `id` column (no id1/id2/id3), so there is no random-pick
-- spawn to spare (A2).  MW-DEVOPS, Rev 3, 2026-12-21.
DELETE FROM `creature_addon`          WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `game_event_creature`     WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `game_event_model_equip`  WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `game_event_npcflag`      WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `game_event_npc_vendor`   WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `pool_creature`           WHERE `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `creature_formations`     WHERE `leaderGUID` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g)
                                      OR `memberGUID` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
-- linked_respawn: linkType 0 creature->creature, 1 creature->gameobject, 2 gameobject->gameobject, 3 gameobject->creature
DELETE FROM `linked_respawn`          WHERE (`linkType` IN (0, 1) AND `guid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g))
                                      OR (`linkType` IN (0, 3) AND `linkedGuid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g));
DELETE FROM `smart_scripts`           WHERE `source_type` = 0 AND -`entryorguid` IN (SELECT `guid` FROM (SELECT `guid` FROM `creature` WHERE `id` IN (190010, 190011)) g);
DELETE FROM `creature`                WHERE `id` IN (190010, 190011);
UPDATE `creature_template` SET `ScriptName` = '' WHERE `entry` IN (190010, 190011) AND `ScriptName` <> '';
