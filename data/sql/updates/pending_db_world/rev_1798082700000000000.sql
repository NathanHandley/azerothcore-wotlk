-- MergedWorlds T1451 (Nathan, 2026-12-23: "Have the description for battlemage note that cast time reductions have no effect on the cooldowns"): the Meta
-- Progression grid's text for Battlemage (node 313).  Only this row; the grid's version stays 3, so nobody's points move.  The same text is in
-- data/sql/mw/meta/node_text.csv, from which the next whole grid file is made.  The file can run again
UPDATE `mw_meta_node_text` SET `text` = 'Offensive spells and powers with a non-instant Cast Time become instant, their cooldown becomes (previous cooldown + (base Cast Time * 1.5)), and their max range becomes melee range. Cast time reductions have no effect on this cooldown' WHERE `node` = 313 AND `idx` = 0 AND `worlds` = 0;
