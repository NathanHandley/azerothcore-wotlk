-- MergedWorlds devops (plan 15.2): which world server process is the realm.
-- A process started with MW.Standby.OwnerId reads this row before it writes anything: an ordinary start goes on only if the row is
-- absent or names it, and a standby process takes the realm over with a compare-and-set on `owner`.  Additive: a server without
-- MW.Standby.OwnerId never looks at the table.
CREATE TABLE IF NOT EXISTS `mw_release_owner` (
  `realm_id` INT UNSIGNED NOT NULL,
  `owner` VARCHAR(64) NOT NULL,
  `epoch` INT UNSIGNED NOT NULL DEFAULT 1,
  `since` BIGINT NOT NULL DEFAULT 0,
  PRIMARY KEY (`realm_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds devops: which world server process is the realm';
