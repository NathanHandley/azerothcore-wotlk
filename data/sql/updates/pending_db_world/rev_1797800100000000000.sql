-- MW-DEV 18.27 1A (PLAN-1827-1 section 4.4; Lane Core's review of 1A, ask 2): the help of .character fullreset, GameMaster (2).  Keyed delete then
-- insert; safe to run again.
DELETE FROM `command` WHERE `name` = 'character fullreset';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('character fullreset', 2, 'Syntax: .character fullreset [$name] [clear]\r\n\r\nFlag the character (or the selected one) for a Full reset: the character list then offers it to remake its look, roles, alignment and classes, and its login is refused until the reset is applied. clear removes the flag.');
