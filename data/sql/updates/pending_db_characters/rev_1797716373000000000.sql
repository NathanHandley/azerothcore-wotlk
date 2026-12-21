-- MergedWorlds 29-L T2 (research 29 sections 3.9 and 6; E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 1a): the Identity Apparition settings, one row per
-- character; no row reads as the world settings (MW.AbilityLink.Apparition.*).  Written only by CMSG_MW_APPARITION_SETTINGS (0x565) save.
-- Additive, safe to run again
CREATE TABLE IF NOT EXISTS `mw_character_apparition` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'Character',
  `mode` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 beside the player, 1 over the player',
  `entry_flare` TINYINT UNSIGNED NOT NULL DEFAULT 1 COMMENT '1-5',
  `exit_flare` TINYINT UNSIGNED NOT NULL DEFAULT 1 COMMENT '1-5',
  `scale_pct` TINYINT UNSIGNED NOT NULL DEFAULT 100 COMMENT '50-150, step 5',
  `opacity_pct` TINYINT UNSIGNED NOT NULL DEFAULT 80 COMMENT '0 invisible - 100 opaque',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds 29-L T2: Identity Apparition settings per character';
