--
-- MergedWorlds class system (MW-DEV, E:\MW\SHARED.md section 11): every character's class record.  mw_character: one row per character, its
-- role (0 unset, 1 Heavy, 2 Light, 3 Caster, 4 Support), alignment (0 unset, 1 Good, 2 Neutral, 3 Evil), Primary and Secondary class
-- (world and class key; a Secondary world of 255 is none) and flags (bit 0: made at login from the character's pre-rewrite classes).
-- mw_character_class: one row per class the character has held, keyed (guid, world, class_key), with its level, experience and the
-- per-class values of `characters` (the active classes' rows are written from the live character at every save).  Additive: two new
-- tables, nothing else changes, and a server from before this never reads them.  Safe to run again.

CREATE TABLE IF NOT EXISTS `mw_character` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `role` tinyint unsigned NOT NULL DEFAULT '0',
  `alignment` tinyint unsigned NOT NULL DEFAULT '0',
  `primary_world` tinyint unsigned NOT NULL DEFAULT '0',
  `primary_key` int unsigned NOT NULL DEFAULT '0',
  `secondary_world` tinyint unsigned NOT NULL DEFAULT '255',
  `secondary_key` int unsigned NOT NULL DEFAULT '0',
  `active_inventory` tinyint unsigned NOT NULL DEFAULT '0',
  `flags` int unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: classes, role and alignment of a character';

CREATE TABLE IF NOT EXISTS `mw_character_class` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `world` tinyint unsigned NOT NULL,
  `class_key` int unsigned NOT NULL,
  `class_id` smallint unsigned NOT NULL DEFAULT '0',
  `level` tinyint unsigned NOT NULL DEFAULT '1',
  `xp` int unsigned NOT NULL DEFAULT '0',
  `rest_bonus` float NOT NULL DEFAULT '0',
  `leveltime` int unsigned NOT NULL DEFAULT '0',
  `health` int unsigned NOT NULL DEFAULT '0',
  `power1` int unsigned NOT NULL DEFAULT '0',
  `power2` int unsigned NOT NULL DEFAULT '0',
  `power3` int unsigned NOT NULL DEFAULT '0',
  `power4` int unsigned NOT NULL DEFAULT '0',
  `power5` int unsigned NOT NULL DEFAULT '0',
  `power6` int unsigned NOT NULL DEFAULT '0',
  `power7` int unsigned NOT NULL DEFAULT '0',
  `talentGroupsCount` tinyint unsigned NOT NULL DEFAULT '1',
  `activeTalentGroup` tinyint unsigned NOT NULL DEFAULT '0',
  `resettalents_cost` int unsigned NOT NULL DEFAULT '0',
  `resettalents_time` int unsigned NOT NULL DEFAULT '0',
  `created_at` int unsigned NOT NULL DEFAULT '0',
  PRIMARY KEY (`guid`, `world`, `class_key`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds class system: every class a character has held';
