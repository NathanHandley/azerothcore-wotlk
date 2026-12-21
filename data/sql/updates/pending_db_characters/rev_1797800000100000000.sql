--
-- MW-DEV 66j, the mod-transmog import (G10 PLAN section 2.4, PLAN-66j Rev 2): three tables, additive and idempotent (CREATE TABLE IF NOT
-- EXISTS; safe to run again, Updates.Redundancy).  No table is altered and no row is written here.
--
-- mw_release_marker: one-time release steps, realm-wide (golive 2.3; G10 SHARED section B).  A one-time data move checks NOT EXISTS (name)
-- and writes its row last, after all its writes have committed; a restored pre-release backup has no row, so the move runs again on purpose.
-- Names: 'g10-transmog-import' (66j); 'd606-full-reset' reserved (G-FLAG).
--
-- mw_g10_import_valid, mw_g10_import_set_entry: 66j's scratch tables (Rev 2, R1: no DDL at run time).  The step empties them with DELETE at its
-- start and its end; nothing else reads them.  66k drops both with mod-transmog's old tables.

CREATE TABLE IF NOT EXISTS `mw_release_marker` (
  `name` varchar(64) NOT NULL COMMENT 'The one-time step: g10-transmog-import (66j), d606-full-reset (reserved, G-FLAG)',
  `applied_at` int unsigned NOT NULL COMMENT 'Unix time the step finished',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW one-time release steps, realm-wide (66j, G10)';

CREATE TABLE IF NOT EXISTS `mw_g10_import_valid` (
  `old_entry` int unsigned NOT NULL COMMENT 'mod-transmog entry',
  `new_entry` int unsigned NOT NULL COMMENT 'item_template entry after the mod-everquest remaps',
  PRIMARY KEY (`old_entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66j scratch: the valid entries of one import run (empty outside it)';

CREATE TABLE IF NOT EXISTS `mw_g10_import_set_entry` (
  `account` int unsigned NOT NULL COMMENT 'The set owner''s account (deleteInfos_Account when soft-deleted)',
  `entry` int unsigned NOT NULL COMMENT 'mod-transmog entry in a set',
  PRIMARY KEY (`account`, `entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 66j scratch: the set entries of one import run (empty outside it)';
