-- MergedWorlds T1548: the help of .fullreset, for every player (0).  It works only with MW.SelfFullReset.Enable = 1.  Keyed delete then insert; safe to run again.
DELETE FROM `command` WHERE `name` IN ('fullreset', 'fullreset confirm', 'fullreset cancel');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('fullreset', 0, 'Syntax: .fullreset\r\n\r\nOnly on test realms. Marks the character you are playing for a Full reset: you pick its alignment and roles again before it can enter the world. This only explains it; .fullreset confirm does it.'),
('fullreset confirm', 0, 'Syntax: .fullreset confirm\r\n\r\nMarks the character you are playing for a Full reset. Log out to do it at the character list.'),
('fullreset cancel', 0, 'Syntax: .fullreset cancel\r\n\r\nTakes your own mark back while the character is still in the world.');
