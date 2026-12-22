-- MergedWorlds T1320: the help text of .mwdebug spellpower
DELETE FROM `command` WHERE `name` = 'mwdebug spellpower';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwdebug spellpower', 3, 'Syntax: .mwdebug spellpower $amount [$character]\r\n\r\nShow what $amount of spell power is worth to the character (default: your target or yourself), in percent of a spell''s own amount: damage and healing, at the level counted. Reads only.');
