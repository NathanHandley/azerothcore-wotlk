--
-- MergedWorlds 29-L T4 (E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 2: 2.12): the help text of .mwlink macro (0x561's macro source), and the
-- .mwlink list with macro in it (cs_mwlink.cpp), GameMaster (2).  Keyed delete then insert; safe to run again.
DELETE FROM `command` WHERE `name` IN ('mwlink', 'mwlink macro');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwlink', 2, 'Syntax: .mwlink info|set|clear|kinds|cooldown reset|arm|macro|tune|preview|flares|utility\r\n\r\nThe Ability Link (research 29, 29-E1): a bar button holding a trigger spell carries a partner spell of a class of another world; pressing it casts both in one joint cast, with the Identity Apparition beside you.'),
('mwlink macro', 2, 'Syntax: .mwlink macro <trigger spell> <partner spell>\r\n\r\nYour next cast of the trigger spell within 30 seconds is a linked press with the partner spell, as if a /castlink macro had sent the link intent (source 254, since 29-L T4). No button is needed. The pair is judged at the press, as for a button, with the pair''s default target mode, If no target: Ignore Triggered, and no Skip on crowd control. Any other cast drops it.');
