-- MW-DEV 18.27 1A (PLAN-1827-1 Rev 1 sections 4.1 and 11 MF3; BUILD-PLAN-1A row 9): the character service's picks.  A Full reset applied at the
-- character list writes one row per world it picked a class for (section 5 of the create block: the class, its slot 1 Primary / 2 Secondary / 3 the
-- world's held Primary), with the new roles and alignment (section 1).  The class part lands at the next login by one class switch (1C), which deletes
-- the rows.  Keyed (guid, world): a new apply rewrites them.  Registered in MWSelfTest's RowSet, PlayerDump's DumpTables and Player::DeleteFromDB
-- (the round 37 rule).  Additive, safe to run again (Updates.Redundancy)
CREATE TABLE IF NOT EXISTS `mw_character_service_pick` (
  `guid` INT UNSIGNED NOT NULL,
  `world` TINYINT UNSIGNED NOT NULL,
  `class_id` SMALLINT UNSIGNED NOT NULL,
  `slot` TINYINT UNSIGNED NOT NULL,
  `role` TINYINT UNSIGNED NOT NULL,
  `role2` TINYINT UNSIGNED NOT NULL,
  `alignment` TINYINT UNSIGNED NOT NULL,
  `made_at` INT UNSIGNED NOT NULL,
  PRIMARY KEY (`guid`, `world`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 18.27: the character service picks, landed at the next login';
