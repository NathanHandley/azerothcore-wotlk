-- MergedWorlds Meta Progression, chunk 30-M2a-2 (Lane Two): the .mwmeta help rows of Meta Points, and the repro hook's.
-- Rule (Integrator, T694): an applied update file is never edited.  M1's rev_1797040000000000000.sql has been applied in every env since
-- round 12, so its rows stay as they are and this file is the only writer of the new text: the four new .mwmeta subcommands and
-- .mwdebug progressfail by DELETE then INSERT, and the existing 'mwmeta' and 'mwmeta state' rows by UPDATE.  Re-runnable.

DELETE FROM `command` WHERE `name` IN ('mwmeta grant', 'mwmeta revoke', 'mwmeta peak', 'mwmeta recompute', 'mwdebug progressfail');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta grant', 2, 'Syntax: .mwmeta grant <points> [note]\r\n\r\nTest realms only (MW.Meta.TestGrants 1): adds 1-1000 test points to the selected player (or you), counted in every class pair while MW.Meta.TestGrants is 1. The note goes to the server log.'),
('mwmeta revoke', 2, 'Syntax: .mwmeta revoke <points>\r\n\r\nTest realms only (MW.Meta.TestGrants 1): takes 1-1000 test points from the selected player (or you), never below 0.'),
('mwmeta peak', 2, 'Syntax: .mwmeta peak primary|secondary <level>\r\n\r\nTest realms only (MW.Meta.TestGrants 1): raises the Primary''s or the Secondary''s peak level (its highest level reached) to <level>, at most the class''s max level. The raise never comes down: no command lowers a peak, and the spells it unlocked stay unlocked. Meta Points follow at the next update.'),
('mwmeta recompute', 2, 'Syntax: .mwmeta recompute [announce]\r\n\r\nWorks out the live class pair''s Meta Points now for the selected player (or you): earned rises when the computed value passes it, never falls. The reply is yours only; with announce the player is told of a rise too.'),
('mwdebug progressfail', 3, 'Syntax: .mwdebug progressfail <level> [player]\r\n\r\nTest servers only (MW.SelfTest.Enable 1 at startup): a module''s failed commit of a class report, by hand, on a Secondary whose world owns its progress (Ragnarok, City of Heroes): the report is taken into a transaction that is never committed, then undone. The level must be above the record''s peak. Replies PASS when the record (its peak included) is as it was. From the console, name the player.');

UPDATE `command` SET `help` = 'Syntax: .mwmeta check|grid|tune|state|layout|grant|revoke|peak|recompute\r\n\r\nMeta Progression (research 30): the grid, its settings, a character''s state and Meta Points.' WHERE `name` = 'mwmeta';
UPDATE `command` SET `help` = 'Syntax: .mwmeta state\r\n\r\nThe selected player''s (or your) Meta state: roles, the live class pair and its start nodes, the live pair''s points (each class''s half and progress, computed, earned, astral, test, total, spent, free), and every copy with its earned and computed points and two layouts.' WHERE `name` = 'mwmeta state';
