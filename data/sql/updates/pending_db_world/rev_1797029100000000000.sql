--
-- MergedWorlds 29-E1 (MW-DEV, research 29 sections 3.8 and 6; E:\MW\SHARED.md section 11, the 29-E1 row): the Identity Apparition, creature
-- 160000 (inside the reserved band 160000-160099; checked free 2026-12-09 in this env's world database, core and module SQL and the three
-- converter GeneratedIDs.csv), and the help text of the .mwlink GM table (cs_mwlink.cpp), GameMaster (2).
--
-- The creature's two rows: INSERT ... ON DUPLICATE KEY UPDATE of the listed columns (one statement per table, no window with the row missing,
-- columns not listed are left as they are).  The `command` help rows: keyed delete then insert.  Safe to run again (Updates.Redundancy).
-- No other row is touched.
--
-- The creature is summoned by the core (MWAbilityLink, MW.AbilityLink.ApparitionEntry) as a timed summon beside its player, dressed by the
-- player's mirror image aura (45204) and never targetable:
--   unit_flags  33686274 = NON_ATTACKABLE 0x2 | IMMUNE_TO_PC 0x100 | IMMUNE_TO_NPC 0x200 | PACIFIED 0x20000 | NOT_SELECTABLE 0x2000000 (the code
--               sets them again)
--   unit_flags2 16       = MIRROR_IMAGE 0x10
--   flags_extra 2        = CIVILIAN only: never TRIGGER 0x80, which would show players its invisible model
--   faction 35 (friendly to all), AIName NullCreatureAI, no loot, no gossip, CreatureImmunitiesId 0 (the mirror aura must apply)
-- This core has no creature_template.scale (scale lives in creature_template_model.DisplayScale; the code sets the object scale).  Display 11686
-- is the stock invisible stalker, shown only until the mirror data dresses it (a safe failure if the mirror is not answered).

INSERT INTO `creature_template` (`entry`, `name`, `subname`, `minlevel`, `maxlevel`, `faction`, `npcflag`, `speed_walk`, `speed_run`, `rank`,
    `unit_class`, `unit_flags`, `unit_flags2`, `type`, `lootid`, `AIName`, `MovementType`, `RegenHealth`, `CreatureImmunitiesId`, `flags_extra`,
    `ScriptName`, `VerifiedBuild`)
VALUES (160000, 'Identity Apparition', '', 1, 1, 35, 0, 1, 1.14286, 0,
    1, 33686274, 16, 7, 0, 'NullCreatureAI', 0, 1, 0, 2,
    '', 0)
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`), `subname` = VALUES(`subname`), `minlevel` = VALUES(`minlevel`), `maxlevel` = VALUES(`maxlevel`),
    `faction` = VALUES(`faction`), `npcflag` = VALUES(`npcflag`), `speed_walk` = VALUES(`speed_walk`), `speed_run` = VALUES(`speed_run`),
    `rank` = VALUES(`rank`), `unit_class` = VALUES(`unit_class`), `unit_flags` = VALUES(`unit_flags`), `unit_flags2` = VALUES(`unit_flags2`),
    `type` = VALUES(`type`), `lootid` = VALUES(`lootid`), `AIName` = VALUES(`AIName`), `MovementType` = VALUES(`MovementType`),
    `RegenHealth` = VALUES(`RegenHealth`), `CreatureImmunitiesId` = VALUES(`CreatureImmunitiesId`), `flags_extra` = VALUES(`flags_extra`),
    `ScriptName` = VALUES(`ScriptName`), `VerifiedBuild` = VALUES(`VerifiedBuild`);
INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`)
VALUES (160000, 0, 11686, 1, 1, 0)
ON DUPLICATE KEY UPDATE `CreatureDisplayID` = VALUES(`CreatureDisplayID`), `DisplayScale` = VALUES(`DisplayScale`),
    `Probability` = VALUES(`Probability`), `VerifiedBuild` = VALUES(`VerifiedBuild`);

DELETE FROM `command` WHERE `name` IN ('mwlink', 'mwlink info', 'mwlink set', 'mwlink clear', 'mwlink kinds', 'mwlink cooldown', 'mwlink cooldown reset',
    'mwlink arm', 'mwlink tune', 'mwlink preview');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwlink', 2, 'Syntax: .mwlink info|set|clear|kinds|cooldown reset|arm|tune|preview\r\n\r\nThe Ability Link (research 29, 29-E1): a bar button holding a trigger spell carries a partner spell of a class of another world; pressing it casts both in one joint cast, with the Identity Apparition beside you.'),
('mwlink info', 2, 'Syntax: .mwlink info\r\n\r\nYour (or the selected player''s) linked buttons, the link cooldown, the last press and its code, the pending intent, the apparition and the seated classes.'),
('mwlink set', 2, 'Syntax: .mwlink set <button> <partner spell>\r\n\r\nLinks the spell on stock action button <button> (0-119, the Lua action slot minus 1) with <partner spell>; 0 unlinks. The rules of 0x562: the button holds a spell, both spells are yours and of seated classes of different worlds, the same target kind, no game form; in 29-E1 both must have a cast time and take one enemy.'),
('mwlink clear', 2, 'Syntax: .mwlink clear [button]\r\n\r\nUnlinks that button, or every linked button.'),
('mwlink kinds', 2, 'Syntax: .mwlink kinds <spell>\r\n\r\nThe spell''s target kind, cast time, range, power, cooldowns and effects, whether it is linkable in 29-E1, and for you its owner world and whether you can cast it now.'),
('mwlink cooldown', 2, 'Syntax: .mwlink cooldown reset'),
('mwlink cooldown reset', 2, 'Syntax: .mwlink cooldown reset\r\n\r\nEnds your link cooldown.'),
('mwlink arm', 2, 'Syntax: .mwlink arm <button>\r\n\r\nYour next cast of that button''s spell within 30 seconds is a linked press, as if the client had sent the link intent (the stock client sends none). Any other cast drops it.'),
('mwlink tune', 2, 'Syntax: .mwlink tune [key [value]]\r\n\r\nNo value: lists the running MW.AbilityLink.* values as worldserver.conf lines. With a value: sets one now (e.g. .mwlink tune Apparition.Distance 3), for the next Link Trigger, and prints the conf line to keep it. A tuned value is lost at a restart or .reload config.'),
('mwlink preview', 2, 'Syntax: .mwlink preview [ms]\r\n\r\nShows the Identity Apparition beside you for ms (default 3000, 500-60000) with the running values, without a cast: entry kit, cast emote, exit.');
