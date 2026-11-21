-- MergedWorlds devops (DevOpsNotes/plan.md section 22): accounts with a character in the outgoing process of a rollover window.
-- The realm holds a login of such an account until that process has saved the character and deleted the row.
CREATE TABLE IF NOT EXISTS `mw_release_held` (
  `account` INT UNSIGNED NOT NULL,
  `ask` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`account`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='MergedWorlds devops: accounts with a character in the outgoing process of a rollover window';
