--
-- MergedWorlds power extension (MW-DEV, MWDevNotes research 08 sections 2.2 and 3.1; E:\MW\SHARED.md section 11): MAX_POWERS is 32, so a
-- class's power_mask has a bit for every power index 0..31 (Ragnarok SP 8, City of Heroes endurance 9) and is an INT UNSIGNED, as the
-- core's MWClassInfo::PowerMask and MWClassSet::activePowerMask are.  Values are kept.  Safe to run again.

ALTER TABLE `mw_class` MODIFY COLUMN `power_mask` int unsigned NOT NULL DEFAULT '0' COMMENT 'bit = Powers index (0..31)';
