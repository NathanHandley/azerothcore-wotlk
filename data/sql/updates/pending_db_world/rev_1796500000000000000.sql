--
-- MergedWorlds class system, stage 2b (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md section 9, D40 and D41): the bit rule of
-- the class matrix written onto mw_class's two columns.  The values themselves are seeded with the rows they belong to (the WoW and EverQuest rows:
-- rev_1796178041357046900.sql; a game added later seeds its own rows' masks the same way).  Types and defaults are kept (all ones: open to
-- every alignment and role).  Safe to run again.

ALTER TABLE `mw_class`
  MODIFY COLUMN `role_mask` int unsigned NOT NULL DEFAULT '4294967295' COMMENT 'Class matrix: bit N = role N (Heavy 1 = 2, Light 2 = 4, Caster 3 = 8, Support 4 = 16); open to a character having either of its two roles',
  MODIFY COLUMN `alignment_mask` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'Class matrix: bit N = alignment N (Good 1 = 2, Neutral 2 = 4, Evil 3 = 8)';
