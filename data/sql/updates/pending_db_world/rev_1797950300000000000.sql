-- MW-DEV T1290: the Meta Points of progress achievements.  The table the core reads at startup and at .reload config (MWMetaMgr::LoadPointSources);
-- made empty here, so a server without a convert starts (one error line, nothing new is paid).  The converter writes its rows
-- (Assets MetaPointSources.csv) with the same definition.  Kept if it is there: a converted table is never emptied by this file.
CREATE TABLE IF NOT EXISTS `mw_meta_point_source` (
  `id`          SMALLINT UNSIGNED NOT NULL COMMENT '1-255; mw_character_meta_source.source',
  `kind`        TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT '1 a class level milestone; 2 a quest and 3 a first kill are kept for Astral (refused)',
  `world`       TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT '0 Azeroth, 1 Midgard, 2 Primal Earth, 5 Norrath',
  `class_level` TINYINT UNSIGNED  NOT NULL DEFAULT 0 COMMENT 'The level any class of that world must have reached',
  `points`      TINYINT UNSIGNED  NOT NULL DEFAULT 1 COMMENT 'Meta Points it pays, once per character',
  `achievement` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Achievement.dbc, shown only; 0 none',
  `name`        VARCHAR(100)      NOT NULL DEFAULT '',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds Meta Progression: Meta Points from progress achievements';

-- The help text of .mwmeta source.  Re-runnable
DELETE FROM `command` WHERE `name` = 'mwmeta source';
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwmeta source', 2, 'Syntax: .mwmeta source [player]\r\n.mwmeta source <id> clear [player]\r\n\r\nThe Meta Points of progress achievements of the selected player (or you, or the player named): each source, paid or not. clear (a test tool) takes a paid one back; it is paid again at the next check while its level holds and MW.Meta.SourcePoints is 1.');
