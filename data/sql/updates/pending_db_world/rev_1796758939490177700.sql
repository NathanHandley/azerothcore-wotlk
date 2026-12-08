--
-- MergedWorlds T334 (MW-DEV2, for MW-DEV): help text for .mwtime (cs_mwtime.cpp), GameMaster (2).  Delete then insert: safe to run again (Updates.Redundancy).
DELETE FROM `command` WHERE `name` = 'mwtime';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwtime', 2, 'Syntax: .mwtime <hh[:mm]> [run] | .mwtime real | .mwtime\r\n\r\nYour own client shows that time of day (today''s date), advancing at real time (the client cannot stop its clock); with run, at the world''s day speed. real (or actual): back to the actual clock. No argument: the shown and the actual time.\r\nLook only: server time, game events and other players are unchanged. It ends at logout; a reconnect while the character is still in the world keeps it. Maps with a fixed hour (some Ragnarok and EverQuest maps) ignore the clock.');
