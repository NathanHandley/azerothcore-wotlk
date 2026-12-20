-- MW-DEV 67a (research 22 section 5.4, D958; E:\MW\mw-dev2\scratch\lane\67a68a\PLAN-67a68a.md Rev 1 section 2.2): the equipment sets, four per character.
-- A set names which class slot's item is the active one per equipment group (never items).  choices: position i = equipment group id i (freeze M10:
-- keyed by group id, so a group added later appends a digit and older rows read it as not named; no migration), '0'-'3' a choice, '-' not named.
-- The pair is the one seated at the save (world and class id), for the client's tooltip.  Additive, safe to run again
CREATE TABLE IF NOT EXISTS `mw_character_equip_set` (
  `guid` INT UNSIGNED NOT NULL,
  `idx` TINYINT UNSIGNED NOT NULL,
  `name` VARCHAR(16) NOT NULL,
  `icon` VARCHAR(100) NOT NULL,
  `p_world` TINYINT UNSIGNED NOT NULL DEFAULT 255,
  `p_class` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
  `s_world` TINYINT UNSIGNED NOT NULL DEFAULT 255,
  `s_class` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
  `choices` VARCHAR(64) NOT NULL,
  PRIMARY KEY (`guid`, `idx`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MW-DEV 67a: the equipment sets (choices per equipment group id)';
