--
-- MergedWorlds powers, step P7 (MW-DEV, E:\MW\SHARED.md section 11; TODO T49): a stock power's value kept while no active class uses it.
-- When a class switch takes a stock power (power index 0 to 6, never the runes) out of the character's classes' power mask, the value it had
-- is parked here; when a later switch brings that power back into the mask, the value comes back (not above the new maximum) and the row is
-- deleted.  At most one row per character and power; a row exists only while the power is outside the classes' mask.  Written only by the
-- class switch engine's transaction (Entities\Player\PlayerClassSwitch.cpp), read at login with the class set.  A game identity form
-- (Ragnarok, City of Heroes) parks nothing here: its module keeps the stock powers itself.
--
-- Additive only: a new table, made only if it is not there.  Safe to run again.

CREATE TABLE IF NOT EXISTS `mw_character_power` (
  `guid` int unsigned NOT NULL COMMENT 'Character',
  `power` tinyint unsigned NOT NULL COMMENT 'Power index (0 mana, 1 rage, 2 focus, 3 energy, 4 happiness, 6 runic power)',
  `value` int unsigned NOT NULL DEFAULT '0' COMMENT 'The value the power had when a class switch took it out of the classes'' power mask',
  PRIMARY KEY (`guid`, `power`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='MergedWorlds powers: a stock power value parked while no active class uses the power';
