-- MergedWorlds Meta Progression, MW-DEV chunk 30-M4b-core (plan E:\MW\mw-dev\scratch\lane\metagrid\PLAN.md sections 1.2 and 7, agreed with Lane UI
-- and the Integrator, T1187/T1188): what the in-game Meta window needs from the grid tables.
--   mw_meta_node: x, y become SMALLINT (signed) world units (origin the grid center, x right, y down); new role_mask (bit 1 << (role - 1): Heavy 1,
--                 Light 2, Caster 4, Support 8; 0 center) and band (0 center, 1 inner, 2 middle, 3 outer).  UNIQUE(x, y) is kept (exact overlap
--                 refused; the server's validator tests it too).
--   mw_meta_edge: new shape (0 straight, 1 arc about the grid origin, 2 arc about (cx, cy)) and cx, cy (0 unless shape 2).
--   mw_meta_node_text (new): a node's text lines per world group (keystone prose).  mw_meta_stat_text (new): a stat's display line per world group.
--   World mask (worlds): bit 1 << MW_WORLD_* (Azeroth 0x01, Midgard 0x02, Primal Earth 0x04, Norrath 0x20); 0 = every world.
-- All of it is opaque to the server's rules (content-free): stored, validated for shape, sent on the wire (SMSG_MW_META_GRID version 3, parts 0, 1, 5, 6).
--
-- Additive and safe to run again (Updates.Redundancy): each column change runs only while the column is missing or still has its old type
-- (information_schema, the house pattern); the tables are CREATE TABLE IF NOT EXISTS; no grid row is written or changed.  Every new column has a
-- default, so the rig fixtures (explicit column lists) still load.  Applied files are not edited.  Plus the .mwmeta link help row and the updated
-- .mwmeta send (parts 5 and 6, hex) and .mwmeta packet (version 3) rows, DELETE then INSERT.

-- mw_meta_node.x, y: TINYINT UNSIGNED -> SMALLINT (signed).  Every old value (0-255) fits.  Guarded on the old type only (review N4): a later file
-- that widens them further is never narrowed back by a re-run
SET @mwMetaNodeXCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_node' AND COLUMN_NAME = 'x' AND DATA_TYPE = 'tinyint');
SET @mwMetaNodeXStatement = IF(@mwMetaNodeXCount > 0,
    'ALTER TABLE `mw_meta_node` MODIFY COLUMN `x` SMALLINT NOT NULL DEFAULT 0 COMMENT ''World units from the grid center, x right (30-M4b)''',
    'SELECT 1');
PREPARE mwMetaNodeXPrepared FROM @mwMetaNodeXStatement;
EXECUTE mwMetaNodeXPrepared;
DEALLOCATE PREPARE mwMetaNodeXPrepared;

SET @mwMetaNodeYCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_node' AND COLUMN_NAME = 'y' AND DATA_TYPE = 'tinyint');
SET @mwMetaNodeYStatement = IF(@mwMetaNodeYCount > 0,
    'ALTER TABLE `mw_meta_node` MODIFY COLUMN `y` SMALLINT NOT NULL DEFAULT 0 COMMENT ''World units from the grid center, y down (30-M4b)''',
    'SELECT 1');
PREPARE mwMetaNodeYPrepared FROM @mwMetaNodeYStatement;
EXECUTE mwMetaNodeYPrepared;
DEALLOCATE PREPARE mwMetaNodeYPrepared;

-- mw_meta_node.role_mask, band
SET @mwMetaNodeRoleMaskCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_node' AND COLUMN_NAME = 'role_mask');
SET @mwMetaNodeRoleMaskStatement = IF(@mwMetaNodeRoleMaskCount = 0,
    'ALTER TABLE `mw_meta_node` ADD COLUMN `role_mask` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''Sector roles, bit 1 << (role - 1): Heavy 1, Light 2, Caster 4, Support 8; 0 center (display only)'' AFTER `cost`',
    'SELECT 1');
PREPARE mwMetaNodeRoleMaskPrepared FROM @mwMetaNodeRoleMaskStatement;
EXECUTE mwMetaNodeRoleMaskPrepared;
DEALLOCATE PREPARE mwMetaNodeRoleMaskPrepared;

SET @mwMetaNodeBandCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_node' AND COLUMN_NAME = 'band');
SET @mwMetaNodeBandStatement = IF(@mwMetaNodeBandCount = 0,
    'ALTER TABLE `mw_meta_node` ADD COLUMN `band` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''0 center, 1 inner, 2 middle, 3 outer (display only)'' AFTER `role_mask`',
    'SELECT 1');
PREPARE mwMetaNodeBandPrepared FROM @mwMetaNodeBandStatement;
EXECUTE mwMetaNodeBandPrepared;
DEALLOCATE PREPARE mwMetaNodeBandPrepared;

-- mw_meta_edge.shape, cx, cy
SET @mwMetaEdgeShapeCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_edge' AND COLUMN_NAME = 'shape');
SET @mwMetaEdgeShapeStatement = IF(@mwMetaEdgeShapeCount = 0,
    'ALTER TABLE `mw_meta_edge` ADD COLUMN `shape` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''0 straight, 1 arc about the grid origin, 2 arc about (cx, cy); always the minor arc (display only)''',
    'SELECT 1');
PREPARE mwMetaEdgeShapePrepared FROM @mwMetaEdgeShapeStatement;
EXECUTE mwMetaEdgeShapePrepared;
DEALLOCATE PREPARE mwMetaEdgeShapePrepared;

SET @mwMetaEdgeCxCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_edge' AND COLUMN_NAME = 'cx');
SET @mwMetaEdgeCxStatement = IF(@mwMetaEdgeCxCount = 0,
    'ALTER TABLE `mw_meta_edge` ADD COLUMN `cx` SMALLINT NOT NULL DEFAULT 0 COMMENT ''Arc center x (world units) for shape 2; 0 otherwise'' AFTER `shape`',
    'SELECT 1');
PREPARE mwMetaEdgeCxPrepared FROM @mwMetaEdgeCxStatement;
EXECUTE mwMetaEdgeCxPrepared;
DEALLOCATE PREPARE mwMetaEdgeCxPrepared;

SET @mwMetaEdgeCyCount = (SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_meta_edge' AND COLUMN_NAME = 'cy');
SET @mwMetaEdgeCyStatement = IF(@mwMetaEdgeCyCount = 0,
    'ALTER TABLE `mw_meta_edge` ADD COLUMN `cy` SMALLINT NOT NULL DEFAULT 0 COMMENT ''Arc center y (world units) for shape 2; 0 otherwise'' AFTER `cx`',
    'SELECT 1');
PREPARE mwMetaEdgeCyPrepared FROM @mwMetaEdgeCyStatement;
EXECUTE mwMetaEdgeCyPrepared;
DEALLOCATE PREPARE mwMetaEdgeCyPrepared;

CREATE TABLE IF NOT EXISTS `mw_meta_node_text` (
  `node`   SMALLINT UNSIGNED NOT NULL COMMENT 'mw_meta_node.id',
  `idx`    TINYINT UNSIGNED  NOT NULL COMMENT 'Line order on the node',
  `worlds` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Bit 1 << MW_WORLD_* (Azeroth 0x01, Midgard 0x02, Primal Earth 0x04, Norrath 0x20); 0 every world',
  `text`   VARCHAR(1024)     NOT NULL DEFAULT '',
  PRIMARY KEY (`node`, `idx`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: node text lines per world group (a node with any shows only them)';

CREATE TABLE IF NOT EXISTS `mw_meta_stat_text` (
  `stat`   TINYINT UNSIGNED  NOT NULL COMMENT 'Meta stat id',
  `worlds` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Bit 1 << MW_WORLD_*; 0 every world',
  `name`   VARCHAR(48)       NOT NULL DEFAULT '',
  `format` VARCHAR(128)      NOT NULL DEFAULT '' COMMENT '{v} the value (2 decimals, trailing zeros dropped, always signed), {s} "s" when |value| is not 1',
  PRIMARY KEY (`stat`, `worlds`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: a stat''s display line per world group';

DELETE FROM `command` WHERE `name` IN ('mwmeta send', 'mwmeta link', 'mwmeta packet');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta packet', 2, 'Syntax: .mwmeta packet <request|apply> <hex>\r\n\r\nFeeds the bytes (the message body after the opcode, spaces allowed, at most 2048) to the selected player''s (or your) session as CMSG_MW_META_REQUEST (0x56C) or CMSG_MW_META_APPLY (0x56D), through the real handler: its rate windows, its checks and its answer to that client. Both start with version 3: request 03 00 asks for the state, 03 01 for the grid; an apply ends with its u32 applyId. Replies the last result and the states sent.'),
('mwmeta send', 2, 'Syntax: .mwmeta send state [hex]\r\n.mwmeta send grid <part> [page|all] [spec] [hex]\r\n\r\nBuilds a Meta Progression message (wire version 3) for the selected player (or you), sends it to that client and replies its byte count, a digest (FNV-1a 32) of its body and its first bytes in hex. state: SMSG_MW_META_STATE (0x56A). grid: SMSG_MW_META_GRID (0x56B), part 0 nodes, 1 edges, 2 strings, 4 astral pins, 5 stat texts or 6 node texts (one page, default 0, or all), or part 3, a view of the live class pair''s layout in a spec (default its active one). With hex: every byte of each message in hex (96 bytes a line), also logged whole (server.mwmeta).'),
('mwmeta link', 2, 'Syntax: .mwmeta link <node>\r\n\r\nPrints the chat link of a node of the running grid (||Hmwmeta:<node>:<grid version>||h[<name>]||h), as a link and as raw text. The server passes such a link in chat only while the node exists, the grid version matches and the text is the node''s name; any other mwmeta link is sent as its plain [text], never a kick.');

UPDATE `command` SET `help` = 'Syntax: .mwmeta check|grid|tune|state|layout|grant|revoke|peak|recompute|learn|unlearn|reset|spec|specswitch|send|packet|link\r\n\r\nMeta Progression (research 30): the grid, its settings, a character''s state, Meta Points, the live layout, its messages and chat links.' WHERE `name` = 'mwmeta';
