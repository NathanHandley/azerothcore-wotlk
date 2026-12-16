--
-- MergedWorlds class system, stage 6 chunk 6.1 (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\research\11-stage6-abilities-by-class-level-spec.md
-- sections 3.3 and 3.10, DESIGN.md section 9, D85 and the owner's answers W1, W5, W13): spells learned once for the character.
--
-- 1. mw_character_learned_spell: the gated spells a character has learned at all, one row per character and spell, whichever class's scroll, grant or
--    trainer taught it (a gated spell is one the class-spell registry's level rows decide: "class C has spell S from level L").  Read at login,
--    written in the character's save, deleted with the character, carried by the player dump.  Chunk 6.1 writes no row: the table stays empty until
--    chunk 6.2 turns the Norrath gate on.  No spec mask on purpose: a spell with one (a talent's) is never gated.
-- 2. mw_character_class.peak_level (W1: once a spell is unlocked for a class it stays unlocked for that class): the highest own level the class has
--    had on this character.  0 means none recorded beyond `level`; the gate reads a class's own level as the highest of level, peak_level and
--    talent_hold_level, so no row needs a backfill.  Read but not written by chunk 6.1; chunk 6.2 keeps it.
--
-- Additive only, safe to run again: the table is made only when it does not exist; the column is added only while it is missing (one ALTER, so it lands
-- whole or not at all).  No table is dropped, no row is rewritten.

CREATE TABLE IF NOT EXISTS `mw_character_learned_spell` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `spell` int unsigned NOT NULL COMMENT 'A gated spell (Spell.dbc id)',
  `learned_at` int unsigned NOT NULL DEFAULT '0' COMMENT 'Unix time it was learned; audit only',
  `source` tinyint unsigned NOT NULL DEFAULT '0' COMMENT '0 learned in play, 1 taken over from a live character_spell row, 2 from a parked mw_character_class_spell row, 3 from a pre-rewrite profile; audit only',
  PRIMARY KEY (`guid`, `spell`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: gated spells a character has learned';

SET @mwPeakLevelColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_class' AND COLUMN_NAME = 'peak_level');
SET @mwPeakLevelStatement = IF(@mwPeakLevelColumnCount = 0,
    'ALTER TABLE `mw_character_class` ADD COLUMN `peak_level` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the highest own level this class has had (0: none recorded beyond level); a class never loses a spell because its own level went down (W1)''',
    'SELECT 1');
PREPARE mwPeakLevelPrepared FROM @mwPeakLevelStatement;
EXECUTE mwPeakLevelPrepared;
DEALLOCATE PREPARE mwPeakLevelPrepared;
