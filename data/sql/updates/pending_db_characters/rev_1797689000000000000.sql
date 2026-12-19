-- MW-DEV 68a (research 22 section 5.3; E:\MW\mw-dev2\scratch\lane\67a68a\PLAN-67a68a.md Rev 2 section 3.5): the saved class pairs, eight per character.
-- A pair names classes (world and class id), not records: it may name a class never held, or one closed now.  s_world 255: no Secondary.
-- Additive, safe to run again
CREATE TABLE IF NOT EXISTS `mw_character_saved_pair` (
  `guid` INT UNSIGNED NOT NULL,
  `idx` TINYINT UNSIGNED NOT NULL,
  `name` VARCHAR(16) NOT NULL,
  `p_world` TINYINT UNSIGNED NOT NULL,
  `p_class` SMALLINT UNSIGNED NOT NULL,
  `s_world` TINYINT UNSIGNED NOT NULL DEFAULT 255,
  `s_class` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`, `idx`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 68a: the saved class pairs';
