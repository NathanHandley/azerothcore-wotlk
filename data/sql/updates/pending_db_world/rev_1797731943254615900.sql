-- MergedWorlds MW-DEV 18.30c (Lane Two): the session play set's GM commands, .mwplay inject and .mwplay show (cs_debug.cpp; test servers only,
-- MW.TestTools.Enable 1 at startup).  Keyed DELETE then INSERT: re-runnable.

DELETE FROM `command` WHERE `name` IN ('mwplay', 'mwplay inject', 'mwplay show');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwplay', 3, 'Syntax: .mwplay inject|show\r\n\r\nTest servers only (MW.TestTools.Enable 1 at startup): a session''s play set, the worlds its client says it can play (research 18.30c).'),
('mwplay inject', 3, 'Syntax: .mwplay inject <account> [hex]\r\n\r\nTest servers only (MW.TestTools.Enable 1 at startup): gives the account''s session a play set block (u8 version, u8 N 1-32, N bytes: bit w = world w is played) as if its next character list request had carried it, through the same check. No hex: no block, the stored set is kept. Azeroth and Norrath are always played. Not taken while the account has a player loading or in the world. The next character list shows the result.'),
('mwplay show', 3, 'Syntax: .mwplay show <account>\r\n\r\nTest servers only (MW.TestTools.Enable 1 at startup): the account''s session play set (no set: the fallback, the account''s own answer) and the worlds it plays now, as a mask.');
