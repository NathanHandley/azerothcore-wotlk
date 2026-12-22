--
-- MergedWorlds 29-L C3 (MW-DEV, PLAN-29L Rev 2 sections 2.2, 2.4 and 2.5; E:\MW\SHARED.md section 11, the 29-E1 Ability Link row): a button's
-- Ability Link target mode and its two settings.  character_action.link_mode is the link's target mode (MWAbilityLink::TargetMode: 0 the pair's
-- default, 1 Self, 2 Same Target, 3 Player Highest Max HP, 4 Player Lowest Current HP, 5 Focus, 6 Enemy Lowest Current HP, 7 Enemy Highest Max
-- HP, 8 Follow the Trigger); character_action.link_flags its settings (bit 0 Prevent Cast, bit 1 Skip on crowd control; 0 = Ignore Triggered, no
-- skip).  The core reads them as fields 4 and 5 of CHAR_SEL_CHARACTER_ACTIONS / _SPEC and writes them in CHAR_INS_CHAR_ACTION /
-- CHAR_UPD_CHAR_ACTION.  mw_character_combo_action.link_mode / link_flags park and bring back the two bytes with a class combination's bars
-- (CHAR_INS_MW_COMBO_ACTIONS_FROM_LIVE / CHAR_INS_MW_LIVE_ACTIONS_FROM_COMBO), as link_spell does.
--
-- Additive only, safe to run again (Updates.Redundancy): each column is added only while it is missing.  No table is dropped or rewritten, no row
-- is changed: every existing link reads "the pair's default mode, Ignore Triggered, no CC skip".  This file must run before a server with 29-L C3
-- prepares its statements (the selects name the columns); the core's updater applies pending_db_characters first.

SET @mwLinkModeColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_action' AND COLUMN_NAME = 'link_mode');
SET @mwLinkModeStatement = IF(@mwLinkModeColumnCount = 0,
    'ALTER TABLE `character_action` ADD COLUMN `link_mode` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: the target mode, 0 the pair default''',
    'SELECT 1');
PREPARE mwLinkModePrepared FROM @mwLinkModeStatement;
EXECUTE mwLinkModePrepared;
DEALLOCATE PREPARE mwLinkModePrepared;

SET @mwLinkFlagsColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'character_action' AND COLUMN_NAME = 'link_flags');
SET @mwLinkFlagsStatement = IF(@mwLinkFlagsColumnCount = 0,
    'ALTER TABLE `character_action` ADD COLUMN `link_flags` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: bit 0 Prevent Cast, bit 1 Skip on CC''',
    'SELECT 1');
PREPARE mwLinkFlagsPrepared FROM @mwLinkFlagsStatement;
EXECUTE mwLinkFlagsPrepared;
DEALLOCATE PREPARE mwLinkFlagsPrepared;

SET @mwLinkComboModeColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_combo_action' AND COLUMN_NAME = 'link_mode');
SET @mwLinkComboModeStatement = IF(@mwLinkComboModeColumnCount = 0,
    'ALTER TABLE `mw_character_combo_action` ADD COLUMN `link_mode` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: the target mode, 0 the pair default''',
    'SELECT 1');
PREPARE mwLinkComboModePrepared FROM @mwLinkComboModeStatement;
EXECUTE mwLinkComboModePrepared;
DEALLOCATE PREPARE mwLinkComboModePrepared;

SET @mwLinkComboFlagsColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character_combo_action' AND COLUMN_NAME = 'link_flags');
SET @mwLinkComboFlagsStatement = IF(@mwLinkComboFlagsColumnCount = 0,
    'ALTER TABLE `mw_character_combo_action` ADD COLUMN `link_flags` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds Ability Link: bit 0 Prevent Cast, bit 1 Skip on CC''',
    'SELECT 1');
PREPARE mwLinkComboFlagsPrepared FROM @mwLinkComboFlagsStatement;
EXECUTE mwLinkComboFlagsPrepared;
DEALLOCATE PREPARE mwLinkComboFlagsPrepared;
