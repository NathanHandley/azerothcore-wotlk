-- MergedWorlds (MW-DEV CORE-QUEUE 8m-B, review N3 of 8m-A): the help row of .mwb charmspells (cs_mwb.cpp, MWCharmSpells.h)
DELETE FROM `command` WHERE `name` = 'mwb charmspells';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwb charmspells', 3, 'Syntax: .mwb charmspells\nThe targeted charmed creature''s charm spell list: each entry''s source (authored, module or default), cooldown floor, autocast state, bar slot and running cooldown; then the bar, the counts, the world switch and whether its AI authors its charm.');
