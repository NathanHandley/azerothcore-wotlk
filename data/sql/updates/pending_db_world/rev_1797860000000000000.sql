-- MergedWorlds 29-L 2.2b (T6c's parity sweep): the help row of .mwlink utility names its "kinds" list (cs_mwlink.cpp), GameMaster (2).  Keyed
-- delete then insert, safe to run again
DELETE FROM `command` WHERE `name` = 'mwlink utility';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwlink utility', 2, 'Syntax: .mwlink utility <world> [kinds]\r\n\r\nThe utility census of a world''s class spells (0 WoW, 5 EverQuest; 29-L C1): (a) the effect rule''s decisive and plain hits and the borderline spells it keeps, (b) every TRANS_DOOR spell with its gameobject''s type, (c) DUMMY or SCRIPT_EFFECT teleports, binds and tracking, (d) the proposed MWLinkExclusion.dbc rows, (e) the spells with no target mode by what they need, (f) how many class spells have each outcome, and the spells on MWLinkExclusion.dbc now. With "kinds": every class spell as <id>:<reason>.<side>.<kind>, in numbers, to compare with the client. Console too.');
