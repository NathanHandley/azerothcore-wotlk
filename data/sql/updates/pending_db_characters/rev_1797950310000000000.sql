-- MW-DEV T1290: points_paid is what counts (Player::GetMetaPoints), no longer an audit value.  The comment only; the column stays as it is.  Re-runnable
ALTER TABLE `mw_character_meta_source`
  MODIFY COLUMN `points_paid` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Meta Points this source paid; the total counts these rows, not the world table';
