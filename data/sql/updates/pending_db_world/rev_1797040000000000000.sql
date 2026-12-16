-- MergedWorlds Meta Progression (MW-DEV research 30 Revision 2, chunk 30-M1 core part; plan scratch\s30m\PLAN.md): the grid's six world tables
-- and the .mwmeta help text.  Tables only: this file writes no grid row, so running it again (Updates.Redundancy = 1) never touches a grid
-- that later files put in.  The grid itself comes from 30-M12's generated files (whole replace plus a version bump) once Nathan has given its
-- direction (T501).  With these tables empty the server reads "no grid" and Meta Progression stays off.

CREATE TABLE IF NOT EXISTS `mw_meta_grid` (
  `id`      TINYINT UNSIGNED NOT NULL COMMENT 'Always 1',
  `version` INT UNSIGNED     NOT NULL DEFAULT 0 COMMENT 'Bumped by every grid file; a character whose nodes were bought on an older version is refunded',
  `name`    VARCHAR(48)      NOT NULL DEFAULT '',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: the grid version';

CREATE TABLE IF NOT EXISTS `mw_meta_node` (
  `id`              SMALLINT UNSIGNED NOT NULL COMMENT 'Node id (not 0), never reused',
  `kind`            TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT '0 start node (the server reads only this one); every other value is the grid''s own',
  `x`               TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'Lattice column',
  `y`               TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'Lattice row',
  `start_role`      TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'A start node''s role (1-4); 0 on every other node',
  `world_tag`       TINYINT UNSIGNED  NOT NULL DEFAULT 255 COMMENT '255 none',
  `exclusive_group` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'mw_meta_group.id, 0 none',
  `cost`            TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT 'Meta Points to take it',
  `icon`            VARCHAR(96)       NOT NULL DEFAULT '' COMMENT 'An icon file of the client',
  `name`            VARCHAR(48)       NOT NULL DEFAULT '',
  `flavor`          VARCHAR(160)      NOT NULL DEFAULT '',
  PRIMARY KEY (`id`),
  UNIQUE KEY `cell` (`x`, `y`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: grid nodes';

CREATE TABLE IF NOT EXISTS `mw_meta_edge` (
  `a` SMALLINT UNSIGNED NOT NULL COMMENT 'The lower node id',
  `b` SMALLINT UNSIGNED NOT NULL COMMENT 'The higher node id',
  PRIMARY KEY (`a`, `b`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: grid edges (a < b)';

CREATE TABLE IF NOT EXISTS `mw_meta_node_effect` (
  `node`  SMALLINT UNSIGNED NOT NULL COMMENT 'mw_meta_node.id',
  `idx`   TINYINT UNSIGNED  NOT NULL COMMENT 'Effect order on the node',
  `stat`  TINYINT UNSIGNED  NOT NULL COMMENT 'Meta stat id (research 30 6.1: 1-19; research 36: 20-31; 16 and 24 retired)',
  `value` FLOAT             NOT NULL DEFAULT 0,
  `flags` TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '1 out of combat only',
  PRIMARY KEY (`node`, `idx`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: node effects';

CREATE TABLE IF NOT EXISTS `mw_meta_cap` (
  `stat`      TINYINT UNSIGNED NOT NULL COMMENT 'Meta stat id',
  `max_total` FLOAT            NULL DEFAULT NULL COMMENT 'Highest total; NULL no limit',
  `min_total` FLOAT            NULL DEFAULT NULL COMMENT 'Lowest total; NULL no limit',
  PRIMARY KEY (`stat`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: caps per stat';

CREATE TABLE IF NOT EXISTS `mw_meta_group` (
  `id`       SMALLINT UNSIGNED NOT NULL COMMENT 'Exclusive group id (not 0), named by mw_meta_node.exclusive_group',
  `max_held` TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT 'Nodes of the group a character may hold at once (a group with no row: 1)',
  `note`     VARCHAR(64)       NOT NULL DEFAULT '',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: exclusive group limits';

DELETE FROM `command` WHERE `name` IN ('mwmeta', 'mwmeta check', 'mwmeta grid', 'mwmeta tune', 'mwmeta state', 'mwmeta layout');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta', 2, 'Syntax: .mwmeta check|grid|tune|state|layout\r\n\r\nMeta Progression (research 30): the grid, its settings and a character''s state.'),
('mwmeta check', 2, 'Syntax: .mwmeta check\r\n\r\nReads the grid tables again, validates them and reports: the summary, every error, the notes, and per stat the sum over every node beside its cap. The running grid is not replaced; a restart loads the tables.'),
('mwmeta grid', 2, 'Syntax: .mwmeta grid [node]\r\n\r\nWhether Meta Progression is on, the running grid''s summary, its start nodes and each world''s top level; with a node id, that node''s fields, effects, neighbors and group.'),
('mwmeta tune', 2, 'Syntax: .mwmeta tune [key [value]]\r\n\r\nLists the running MW.Meta.* values as conf lines, or sets one live (lost at a restart or .reload config), e.g. .mwmeta tune TopLevel.5 60.'),
('mwmeta state', 2, 'Syntax: .mwmeta state\r\n\r\nThe selected player''s (or your) Meta state: roles, the live class pair and its start nodes, and every copy with its earned points and two layouts.'),
('mwmeta layout', 2, 'Syntax: .mwmeta layout [spec]\r\n\r\nThe live class pair''s held nodes in spec 1 or 2 (default the active one).');
