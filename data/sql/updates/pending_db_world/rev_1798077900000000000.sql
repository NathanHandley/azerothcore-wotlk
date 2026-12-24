-- MergedWorlds T1446 (Nathan, 2026-12-23: "Make the description reflect that it does cover consumables"): the Meta Progression grid's text for Restoration
-- Power.  Only this row; the grid's version stays 3, so nobody's points move.  The same text is in data/sql/mw/meta/stat_text.csv, from which the next
-- whole grid file is made.  The file can run again
UPDATE `mw_meta_stat_text` SET `format` = '{v}% Restoration Power, including consumables' WHERE `stat` = 40 AND `worlds` = 0;
