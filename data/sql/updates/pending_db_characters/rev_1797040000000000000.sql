-- MergedWorlds Meta Progression (MW-DEV research 30, Revision 2): the character's state.  Additive only: tables are made only when
-- missing, nothing is altered or dropped, no row is written, so the file is safe to run again (Updates.Redundancy = 1).  Rows are made
-- at first login and when a class combination is first made live (no backfill).

CREATE TABLE IF NOT EXISTS `mw_character_meta` (
  `guid`          INT UNSIGNED      NOT NULL COMMENT 'Character',
  `seen_a_world`  TINYINT UNSIGNED  NOT NULL DEFAULT 255 COMMENT 'Combination live last time: first record world (255 none)',
  `seen_a_key`    INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Combination live last time: first record key',
  `seen_b_world`  TINYINT UNSIGNED  NOT NULL DEFAULT 255 COMMENT 'Combination live last time: second record world (255 none)',
  `seen_b_key`    INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Combination live last time: second record key',
  `seen_role`     TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'Primary role last seen (0 none); a change resets every layout (D1884)',
  `seen_secondary_role` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Secondary role last seen (0 none); a change resets every layout',
  `astral_earned` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Astral points (5.8), high-water mark; counted in every copy',
  `test_points`   SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'GM grants, counted only while MW.Meta.TestGrants = 1 (D1770)',
  `grid_version`  INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'mw_meta_grid.version the layouts were last checked against',
  `state_seq`     INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Raised at every change of the live layout; the client sends the one it saw',
  `last_apply_at` INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Unix time of the last applied change',
  `flags`         INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Reserved',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: state';

-- One row per class combination copy (D1756): the two class records sorted, lower (world, key) first; no Secondary: b = (255, 0).
CREATE TABLE IF NOT EXISTS `mw_character_meta_combo` (
  `guid`        INT UNSIGNED      NOT NULL COMMENT 'Character',
  `a_world`     TINYINT UNSIGNED  NOT NULL COMMENT 'First class record: mw_character_class world',
  `a_key`       INT UNSIGNED      NOT NULL COMMENT 'First class record: mw_character_class key',
  `b_world`     TINYINT UNSIGNED  NOT NULL COMMENT 'Second class record world (255: no Secondary)',
  `b_key`       INT UNSIGNED      NOT NULL COMMENT 'Second class record key (0: no Secondary)',
  `earned`      SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'High-water mark of the levelling points (D1751); never lowered',
  `active_spec` TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT '1 or 2',
  `switched_at` INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Unix time of the last spec switch',
  PRIMARY KEY (`guid`, `a_world`, `a_key`, `b_world`, `b_key`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: one row per class combination';

-- Held nodes per combination and spec (D1756).  Start nodes are never stored; a role change deletes every row (D1884).
CREATE TABLE IF NOT EXISTS `mw_character_meta_node` (
  `guid`       INT UNSIGNED      NOT NULL COMMENT 'Character',
  `a_world`    TINYINT UNSIGNED  NOT NULL COMMENT 'Combination: as mw_character_meta_combo',
  `a_key`      INT UNSIGNED      NOT NULL,
  `b_world`    TINYINT UNSIGNED  NOT NULL,
  `b_key`      INT UNSIGNED      NOT NULL,
  `spec`       TINYINT UNSIGNED  NOT NULL COMMENT '1 or 2',
  `node`       SMALLINT UNSIGNED NOT NULL COMMENT 'mw_meta_node.id',
  `seq`        SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Order bought in this layout (display and audit only)',
  `taken_at`   INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Unix time',
  PRIMARY KEY (`guid`, `a_world`, `a_key`, `b_world`, `b_key`, `spec`, `node`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: held nodes per layout';

-- Astral sources done, once per character (D1772).  points_paid is what it added at the time (0 if its kind's cap was full).
CREATE TABLE IF NOT EXISTS `mw_character_meta_source` (
  `guid`        INT UNSIGNED      NOT NULL COMMENT 'Character',
  `source`      SMALLINT UNSIGNED NOT NULL COMMENT 'mw_meta_point_source.id',
  `points_paid` TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'Audit only; the total is worked out from the source rows (5.8)',
  `map`         SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Map the kill or reward happened on (an astral id)',
  `done_at`     INT UNSIGNED      NOT NULL DEFAULT 0 COMMENT 'Unix time',
  PRIMARY KEY (`guid`, `source`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: astral sources done';
