-- MergedWorlds devops (plan 22): the id blocks of the outgoing world process in a rollover window.  When a process goes into sunset
-- it writes down, for each counter two processes of one realm both count up (item, mail, equipment set, pet), the next id it will
-- give out and where its block ends; the process that becomes the realm beside it starts its counters above the blocks.
-- Additive: nothing reads the table outside a rollover window.
CREATE TABLE IF NOT EXISTS `mw_release_ids` (
  `name` VARCHAR(32) NOT NULL,
  `next` BIGINT UNSIGNED NOT NULL,
  `ceiling` BIGINT UNSIGNED NOT NULL,
  `owner` VARCHAR(64) NOT NULL,
  `epoch` INT UNSIGNED NOT NULL,
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds devops: the id blocks of the outgoing world process in a rollover window';
