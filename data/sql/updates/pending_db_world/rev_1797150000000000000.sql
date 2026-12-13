-- MW-DEV help rows (round 26, Integrator T1145): the `command` help text of 30-M2b-core's five .mwmeta commands (and the .mwmeta parent's
-- list) and 66c's three .appearance commands (66c2's relabel in learn's). Without it the server logs one "missing help text" WARN per command
-- (sql.sql) and .help shows nothing. Re-runnable: DELETE then INSERT; UPDATE.

DELETE FROM `command` WHERE `name` IN ('appearance learn', 'appearance list', 'appearance reset');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('appearance learn', 2, 'Syntax: .appearance learn #item\r\n\r\nLearns the item''s appearance for the selected player (or you), as a GM learn: the chat line and the learned message. An appearance held only from the account import is relabeled as the player''s own, silently.'),
('appearance list', 2, 'Syntax: .appearance list [#count]\r\n\r\nThe learned count, whether the first-login pass ran, and the newest learned appearances with their sources (default 20, at most 100).'),
('appearance reset', 2, 'Syntax: .appearance reset [pass]\r\n\r\nForgets every learned appearance of the selected player (or you), at once. With pass, the first-login pass runs again at the next login. Refused while the character''s save is refused.');

DELETE FROM `command` WHERE `name` IN ('mwmeta learn', 'mwmeta unlearn', 'mwmeta reset', 'mwmeta spec', 'mwmeta specswitch');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta learn', 2, 'Syntax: .mwmeta learn <node> [node...] [-node...] [seq=<n>] [grid=<v>]\r\n\r\nOne change of the selected player''s (or your) live Meta layout, checked as the player''s own would be: the nodes named are bought and the ones named with a minus refunded, all as one set (it must stay joined to a start, within the points and within every group''s limit, or nothing changes). seq and grid name the state and grid the change is staged against (default: now). Honors MW.Meta.ApplyIntervalMs.'),
('mwmeta unlearn', 2, 'Syntax: .mwmeta unlearn <node> [node...] [seq=<n>] [grid=<v>]\r\n\r\nRefunds the nodes named from the selected player''s (or your) live Meta layout as one set, checked as the player''s own would be. A start node cannot be refunded.'),
('mwmeta reset', 2, 'Syntax: .mwmeta reset [seq=<n>] [grid=<v>]\r\n\r\nRefunds every node of the selected player''s (or your) live Meta layout; the start nodes stay. Free, under the same conditions as a change.'),
('mwmeta spec', 2, 'Syntax: .mwmeta spec <1|2>\r\n\r\nMakes spec 1 or 2 of the live class pair active at once, with no cast and no combat or place check (a proof tool). A spec switch under way is cancelled.'),
('mwmeta specswitch', 2, 'Syntax: .mwmeta specswitch <1|2|cancel> [seq=<n>] [grid=<v>]\r\n\r\nStarts the selected player''s (or your) Meta spec switch as the player''s own would (out of combat, alive, off battleground and arena maps, no class switch under way; a timer of MW.Meta.SpecSwitchMs or the spell MW.Meta.SpecSwitchSpell), or cancels the one under way. A move, combat, death, a class switch starting or a logout cancels it too.');

UPDATE `command` SET `help` = 'Syntax: .mwmeta check|grid|tune|state|layout|grant|revoke|peak|recompute|learn|unlearn|reset|spec|specswitch\r\n\r\nMeta Progression (research 30): the grid, its settings, a character''s state, Meta Points and the live layout.' WHERE `name` = 'mwmeta';
