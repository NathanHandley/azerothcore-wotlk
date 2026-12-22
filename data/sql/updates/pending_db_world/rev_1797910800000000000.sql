-- MW-DEV 18.27 piece 2 (PLAN-1827-2): the help of .character racechange, GameMaster (2).  Keyed delete then insert; safe to run again.
DELETE FROM `command` WHERE `name` = 'character racechange';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('character racechange', 2, 'Syntax: .character racechange [$name] [clear]\r\n\r\nFlag the character (or the selected one) for a Race change: the character list then offers it a new World of Warcraft race of its faction and new looks in every world; its name, gender, classes, roles and alignment stay, and it can go on playing until then. A character without roles or an alignment needs .character fullreset first. clear removes the flag.');
