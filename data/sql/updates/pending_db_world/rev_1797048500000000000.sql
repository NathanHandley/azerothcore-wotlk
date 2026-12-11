-- MW-DEV R8a-5 (Lane Core, W6, Lane RO need A3): the help row of .mwequip consume (cs_debug.cpp).  Additive and re-runnable: DELETE then INSERT
-- of this one row only.

DELETE FROM `command` WHERE `name` = 'mwequip consume';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwequip consume', 3, 'Syntax: .mwequip consume <group> <count> [player]\r\n\r\nTest servers only (MW.SelfTest.Enable 1 at startup): takes up to <count> from the stack in effect at a group with no stock slot (19 Face, 20 Arms, 21 Ammunition) of the selected player (or you), as a shot uses its ammunition. A stack brought to 0 is destroyed; nothing refills it. Replies with what was taken and the equipment check. From the console, name the player.');
