--
-- MergedWorlds class system, stage 3b-1 (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md 4.4 and appendix B.5, TODO T29): a
-- class record's talent hold level.  `mw_character_class`.`talent_hold_level` is the highest level whose talent points the class still holds
-- after it lost levels (0: none); the core keeps it on the Primary's record and saves it with the record, and a world module reads and writes it
-- (mod-everquest's death-held talent level, which until now was kept by the secondary class active at the death).  A character's pre-rewrite
-- value is brought over once, at its first login with this build (mw_character.flags bit 2); the legacy table is only read.
--
-- Additive only: a new column with a default, added at the end of the table, only while it is missing.  Safe to run again.

SET @mwTalentHoldColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_class' AND COLUMN_NAME = 'talent_hold_level');
SET @mwTalentHoldStatement = IF(@mwTalentHoldColumnCount = 0,
    'ALTER TABLE `mw_character_class` ADD COLUMN `talent_hold_level` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the highest level whose talent points this class still holds after losing levels (0: none)''',
    'SELECT 1');
PREPARE mwTalentHoldPrepared FROM @mwTalentHoldStatement;
EXECUTE mwTalentHoldPrepared;
DEALLOCATE PREPARE mwTalentHoldPrepared;
