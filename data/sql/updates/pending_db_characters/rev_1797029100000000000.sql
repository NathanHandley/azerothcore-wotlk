--
-- MergedWorlds 29-E1 (MW-DEV, research 29 sections 3.3 and 6, D1200 and D1201; E:\MW\SHARED.md section 11, the 29-E1 row): an action button's
-- Ability Link partner spell.  character_action.link_spell is the partner the button's trigger spell carries (0 none); the core reads it as field 3
-- of CHAR_SEL_CHARACTER_ACTIONS / _SPEC and writes it in CHAR_INS_CHAR_ACTION / CHAR_UPD_CHAR_ACTION.  mw_character_combo_action.link_spell parks
-- and brings back the links with a class combination's bars (CHAR_INS_MW_COMBO_ACTIONS_FROM_LIVE / CHAR_INS_MW_LIVE_ACTIONS_FROM_COMBO).
--
-- Additive only, safe to run again (Updates.Redundancy): each column is added only while it is missing.  No table is dropped or rewritten, no row
-- is changed: every existing row reads "no link".  This file must run before a server with 29-E1 prepares its statements (the selects name the
-- column); the core's updater applies pending_db_characters first.

SET @mwLinkActionColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_action' AND COLUMN_NAME = 'link_spell');
SET @mwLinkActionStatement = IF(@mwLinkActionColumnCount = 0,
    'ALTER TABLE `character_action` ADD COLUMN `link_spell` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: the partner spell, 0 none''',
    'SELECT 1');
PREPARE mwLinkActionPrepared FROM @mwLinkActionStatement;
EXECUTE mwLinkActionPrepared;
DEALLOCATE PREPARE mwLinkActionPrepared;

SET @mwLinkComboColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_combo_action' AND COLUMN_NAME = 'link_spell');
SET @mwLinkComboStatement = IF(@mwLinkComboColumnCount = 0,
    'ALTER TABLE `mw_character_combo_action` ADD COLUMN `link_spell` int unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: the partner spell, 0 none''',
    'SELECT 1');
PREPARE mwLinkComboPrepared FROM @mwLinkComboStatement;
EXECUTE mwLinkComboPrepared;
DEALLOCATE PREPARE mwLinkComboPrepared;
