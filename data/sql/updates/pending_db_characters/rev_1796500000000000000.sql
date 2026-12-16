--
-- MergedWorlds class system, stage 2b (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md section 9, D39 to D43): every character has
-- two roles, a primary and a secondary, and one alignment.  `mw_character`.`role` stays and is the primary role; `secondary_role` is the
-- secondary role (0 unset, 1 Heavy, 2 Light, 3 Caster, 4 Support).  The two are both set or both unset, and two set roles always differ (the
-- core's Player::SetRoles refuses anything else; a row loaded with equal roles is treated as unset and logged).
--
-- Additive only: a new column with a default, added at the end of the table, only while it is missing.  Safe to run again.

SET @mwSecondaryRoleColumnCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_character' AND COLUMN_NAME = 'secondary_role');
SET @mwSecondaryRoleStatement = IF(@mwSecondaryRoleColumnCount = 0,
    'ALTER TABLE `mw_character` ADD COLUMN `secondary_role` tinyint unsigned NOT NULL DEFAULT ''0'' COMMENT ''MergedWorlds: the secondary role (0 unset, 1 Heavy, 2 Light, 3 Caster, 4 Support); role is the primary one''',
    'SELECT 1');
PREPARE mwSecondaryRolePrepared FROM @mwSecondaryRoleStatement;
EXECUTE mwSecondaryRolePrepared;
DEALLOCATE PREPARE mwSecondaryRolePrepared;
