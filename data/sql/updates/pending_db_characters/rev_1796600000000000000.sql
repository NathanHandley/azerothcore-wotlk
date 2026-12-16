--
-- MergedWorlds class system, stage 6 chunk 6.4a (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\research\11a-talent-and-glyph-builds-addendum.md
-- section 1.2, DESIGN.md section 9 D112 to D133): talent builds.  A WoW class in the Secondary slot has two talent builds, its Primary version (the
-- build it has as a Primary, the class's "own" build) and a Secondary version per Primary it sits beside, and a toggle between them; the same for
-- glyph pages.  The live tables (character_talent, character_glyphs) do not change: they hold each active class's selected build only, and every
-- other build rests in the parked tables under its BUILD KEY: the class (world, class_key) and the Primary it is under (under_world, under_key; 255, 0
-- is the class's own build).
--
-- 1. mw_character_class_talent and mw_character_class_glyphs get the two key columns, with defaults that make every row parked before this its
--    class's own build, and the key in their primary key (a spell can be in two builds of one class).
-- 2. mw_character_class_build: the two toggles of a class beside a Primary (talent_version, glyph_version: 0 the Primary version, 1 the Secondary
--    version under this Primary).  A row is made when the class first sits beside that Primary.
-- 3. mw_character_class_pick: the pick order, one row per point spent, numbered within its build and spec (kind 1: a WoW talent point; 2 to 7 kept
--    for Ragnarok and City of Heroes).  Never moved; deleted with what a reset clears.
--
-- Additive only, safe to run again: each ALTER runs only while its column is missing (a single ALTER, so it lands whole or not at all); the new tables
-- are made only when they do not exist.  No table is dropped, no row is rewritten.

SET @mwBuildKeyTalentCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_class_talent' AND COLUMN_NAME = 'under_world');
SET @mwBuildKeyTalentStatement = IF(@mwBuildKeyTalentCount = 0,
    'ALTER TABLE `mw_character_class_talent` ADD COLUMN `under_world` tinyint unsigned NOT NULL DEFAULT ''255'' COMMENT ''MergedWorlds: the build key: the world of the Primary this build is under (255: the class''''s own build)'' AFTER `class_key`, ADD COLUMN `under_key` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the build key: the class key of the Primary this build is under (0 with under_world 255)'' AFTER `under_world`, DROP PRIMARY KEY, ADD PRIMARY KEY (`guid`, `world`, `class_key`, `under_world`, `under_key`, `spell`)',
    'SELECT 1');
PREPARE mwBuildKeyTalentPrepared FROM @mwBuildKeyTalentStatement;
EXECUTE mwBuildKeyTalentPrepared;
DEALLOCATE PREPARE mwBuildKeyTalentPrepared;

SET @mwBuildKeyGlyphCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_class_glyphs' AND COLUMN_NAME = 'under_world');
SET @mwBuildKeyGlyphStatement = IF(@mwBuildKeyGlyphCount = 0,
    'ALTER TABLE `mw_character_class_glyphs` ADD COLUMN `under_world` tinyint unsigned NOT NULL DEFAULT ''255'' COMMENT ''MergedWorlds: the page key: the world of the Primary this glyph page is under (255: the class''''s own page)'' AFTER `class_key`, ADD COLUMN `under_key` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the page key: the class key of the Primary this glyph page is under (0 with under_world 255)'' AFTER `under_world`, DROP PRIMARY KEY, ADD PRIMARY KEY (`guid`, `world`, `class_key`, `under_world`, `under_key`, `talentGroup`)',
    'SELECT 1');
PREPARE mwBuildKeyGlyphPrepared FROM @mwBuildKeyGlyphStatement;
EXECUTE mwBuildKeyGlyphPrepared;
DEALLOCATE PREPARE mwBuildKeyGlyphPrepared;

CREATE TABLE IF NOT EXISTS `mw_character_class_build` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL COMMENT 'The class in the Secondary slot',
  `class_key` int unsigned NOT NULL,
  `under_world` tinyint unsigned NOT NULL COMMENT 'The Primary it sits beside',
  `under_key` int unsigned NOT NULL,
  `talent_version` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0: the Primary version (the class''s own build) is selected; 1: the Secondary version under this Primary',
  `glyph_version` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'The same for the glyph page',
  PRIMARY KEY (`guid`, `world`, `class_key`, `under_world`, `under_key`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: talent and glyph version toggles';

CREATE TABLE IF NOT EXISTS `mw_character_class_pick` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `under_world` tinyint unsigned NOT NULL DEFAULT '255' COMMENT 'The build key (255, 0: the class''s own build)',
  `under_key` int unsigned NOT NULL DEFAULT '0',
  `spec` tinyint unsigned NOT NULL DEFAULT '0',
  `seq` int unsigned NOT NULL COMMENT 'Order within the build and spec, rising',
  `kind` tinyint unsigned NOT NULL COMMENT '1: a WoW talent point; 2 to 7 kept for Ragnarok and City of Heroes',
  `entry` int unsigned NOT NULL COMMENT 'Kind 1: the Talent.dbc id',
  `rank` smallint unsigned NOT NULL DEFAULT '1' COMMENT 'Kind 1: the talent''s rank after this point',
  `level_taken` tinyint unsigned NOT NULL DEFAULT '0' COMMENT 'The level that counted when picked; 0: not known (the order was made up)',
  `level2_taken` tinyint unsigned NOT NULL DEFAULT '0',
  `taken_at` int unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `class_key`, `under_world`, `under_key`, `spec`, `seq`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: picks in the order they were made';
