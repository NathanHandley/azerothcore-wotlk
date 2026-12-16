-- MW-DEV 30-M4-core (research 30 sections 8.1-8.4): the `command` help text of the two new .mwmeta commands (send, packet) and the .mwmeta
-- parent's list. Without it the server logs one "missing help text" WARN per command (sql.sql) and .help shows nothing. Re-runnable: DELETE then
-- INSERT; UPDATE. Applied files are not edited.

DELETE FROM `command` WHERE `name` IN ('mwmeta send', 'mwmeta packet');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta send', 2, 'Syntax: .mwmeta send state\r\n.mwmeta send grid <part> [page|all] [spec]\r\n\r\nBuilds a Meta Progression message for the selected player (or you), sends it to that client and replies its byte count, a digest (FNV-1a 32) of its body and its first bytes in hex. state: SMSG_MW_META_STATE (0x56A). grid: SMSG_MW_META_GRID (0x56B), part 0 nodes, 1 edges, 2 strings or 4 astral pins (one page, default 0, or all), or part 3, a view of the live class pair''s layout in a spec (default its active one).'),
('mwmeta packet', 2, 'Syntax: .mwmeta packet <request|apply> <hex>\r\n\r\nFeeds the bytes (the message body after the opcode, spaces allowed, at most 2048) to the selected player''s (or your) session as CMSG_MW_META_REQUEST (0x56C) or CMSG_MW_META_APPLY (0x56D), through the real handler: its rate windows, its checks and its answer to that client. Replies the last result and the states sent.');

UPDATE `command` SET `help` = 'Syntax: .mwmeta check|grid|tune|state|layout|grant|revoke|peak|recompute|learn|unlearn|reset|spec|specswitch|send|packet\r\n\r\nMeta Progression (research 30): the grid, its settings, a character''s state, Meta Points, the live layout and its messages.' WHERE `name` = 'mwmeta';
