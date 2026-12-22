--
-- MergedWorlds 29-L C1 (E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 2: 2.1, 2.9, 2.10, 2.11): the help text of .mwlink kinds (no 29-E1 gate, the
-- reason key, the utility rule, an optional partner) and of the new .mwlink utility census (cs_mwlink.cpp), GameMaster (2).  Keyed delete then
-- insert; safe to run again.
DELETE FROM `command` WHERE `name` IN ('mwlink', 'mwlink kinds', 'mwlink utility');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwlink', 2, 'Syntax: .mwlink info|set|clear|kinds|cooldown reset|arm|tune|preview|flares|utility\r\n\r\nThe Ability Link (research 29, 29-E1): a bar button holding a trigger spell carries a partner spell of a class of another world; pressing it casts both in one joint cast, with the Identity Apparition beside you.'),
('mwlink kinds', 2, 'Syntax: .mwlink kinds <spell> [partner spell]\r\n\r\nThe spell''s target kind, cast time, range, power, cooldowns and effects, whether it is linkable and why not (with the client''s reason key, e.g. [UTILITY]), the utility rule''s answer (decisive, plain, or by id from MWLinkExclusion.dbc), and for you its owner world and whether you can cast it now. With a partner spell (in game): whether the pair links at a set, as .mwlink set would judge it (29-L C1).'),
('mwlink utility', 2, 'Syntax: .mwlink utility <world>\r\n\r\nThe utility census of a world''s class spells (0 WoW, 5 EverQuest; 29-L C1): (a) the effect rule''s decisive and plain hits and the borderline spells it keeps, (b) every TRANS_DOOR spell with its gameobject''s type, (c) DUMMY or SCRIPT_EFFECT teleports, binds and tracking, (d) the proposed MWLinkExclusion.dbc rows, (e) the spells with no target mode, and the spells on MWLinkExclusion.dbc now. Console too.');
