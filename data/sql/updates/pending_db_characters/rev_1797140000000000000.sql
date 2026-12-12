--
-- MW-DEV 66c2, core transmog (G10 PLAN section 2.3, O-328 "b"): mw_character_appearance_learned.source gains the value 8, the account import
-- (MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT, written only by 66j's one-time import). The schema is unchanged (tinyint unsigned): only the column comment
-- names 8. 66c's rev_1797130000000000000.sql is not edited (T694).
--
-- The definition is 66c's exactly (type, NOT NULL, DEFAULT '0'), so the MODIFY changes the comment and nothing else (a metadata change, no row is
-- rewritten). Guarded on the column existing, and safe to run again (Updates.Redundancy): a second run sets the same comment.
-- Review S4: ALGORITHM=INPLACE, LOCK=NONE: a comment-only change runs in place at any size; were the definition ever to differ (a copy),
-- the statement fails loudly instead of rebuilding a large table under a lock.

SET @dbname = DATABASE();
SET @mwAppearanceSourceExists = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = @dbname AND TABLE_NAME = 'mw_character_appearance_learned' AND COLUMN_NAME = 'source');
SET @mwAppearanceSourceAlter = IF(@mwAppearanceSourceExists = 1,
    'ALTER TABLE `mw_character_appearance_learned` MODIFY COLUMN `source` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MWAppearanceSource: 0 bound, 1 quest, 2 imported, 3 quest history, 4 owned at the go-live, 5 consumed, 6 GM, 7 reserved (never written), 8 account import'', ALGORITHM=INPLACE, LOCK=NONE',
    'SELECT 1');
PREPARE mwAppearanceSourceStatement FROM @mwAppearanceSourceAlter;
EXECUTE mwAppearanceSourceStatement;
DEALLOCATE PREPARE mwAppearanceSourceStatement;
