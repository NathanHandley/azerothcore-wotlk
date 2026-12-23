-- MergedWorlds T1330: outside Norrath another class's item may stand in for one that is below its level there.  choice stays what is worn; own_choice is
-- the player's own choice of that group, taken back in Norrath or once the level is reached.  255: nothing stands in, choice is the player's.  Re-runnable
SET @has := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'mw_character_combo_equip_choice' AND `COLUMN_NAME` = 'own_choice');
SET @sql := IF(@has = 0, 'ALTER TABLE `mw_character_combo_equip_choice` ADD COLUMN `own_choice` TINYINT UNSIGNED NOT NULL DEFAULT 255 COMMENT ''The player''''s own choice while another class''''s item stands in for it (T1330), 255 none'' AFTER `choice`', 'SELECT 1');
PREPARE stmt FROM @sql;
EXECUTE stmt;
DEALLOCATE PREPARE stmt;
