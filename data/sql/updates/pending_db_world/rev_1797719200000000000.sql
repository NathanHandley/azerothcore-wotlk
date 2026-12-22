--
-- MergedWorlds T1192 (E:\MW\mw-dev6\scratch\lane\t1192\PLAN-T1192.md with Lane Core's review): the help text of .mwmeta resetall (cs_mwmeta.cpp),
-- Administrator (3): the row's security overrides the core's (ChatCommand.cpp), so it must say 3.  Keyed delete then insert, and the parent
-- 'mwmeta' row's syntax line by an UPDATE by name; safe to run again.
DELETE FROM `command` WHERE `name` = 'mwmeta resetall';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta resetall', 3, 'Syntax: .mwmeta resetall [confirm]\r\n\r\nResets the Meta Progression of every character: every Meta Skill held in every class pair and both specs is refunded (the starting skills stay; earned, test and astral points, sources and active specs are untouched). Alone: a dry run that prints the node rows in the database now and the online players'' nodes, and changes nothing. confirm: online players are reset in memory and told; every node row is deleted in one transaction after every save queued before it, and offline players are told at their next login. Refused while a character login is under way, in a rollover window and in cluster mode. Allowed while Meta Progression is off (players are told when it is on again).');

UPDATE `command` SET `help` = 'Syntax: .mwmeta check|grid|tune|state|layout|grant|revoke|peak|recompute|learn|unlearn|reset|spec|specswitch|send|packet|link|resetall\r\n\r\nMeta Progression (research 30): the grid, its settings, a character''s state, Meta Points, the live layout, its messages and chat links.' WHERE `name` = 'mwmeta';
