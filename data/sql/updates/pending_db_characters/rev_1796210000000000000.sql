--
-- MergedWorlds class system, stage 3a-2 (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md appendix B.0 ruling 5): the character
-- a pet belongs to while its class is parked.  A parked pet keeps `owner` 0 as the pre-rewrite switch left it, and `mw_owner` names the
-- character; the pet save writes it (with `mw_world` and `mw_class_key`, the class that owns the pet) on every save, as the owner of a live pet.
-- The legacy eq_owner / eq_eqclass / multi_class_* columns are untouched.
--
-- Additive only: a new column with a default, added at the end of the table, only while it is missing.  Safe to run again.

SET @mwPetOwnerColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_pet' AND COLUMN_NAME = 'mw_owner');
SET @mwPetOwnerStatement = IF(@mwPetOwnerColumnCount = 0,
    'ALTER TABLE `character_pet` ADD COLUMN `mw_owner` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the character the pet belongs to, kept while its class is parked (owner 0)''',
    'SELECT 1');
PREPARE mwPetOwnerPrepared FROM @mwPetOwnerStatement;
EXECUTE mwPetOwnerPrepared;
DEALLOCATE PREPARE mwPetOwnerPrepared;
