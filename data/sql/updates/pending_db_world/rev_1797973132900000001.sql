-- MergedWorlds T1329, second part (Nathan, 2026-12-22): Warcraft quest weapons and armor whose quest has no minimum level (or 5 or lower).  The quest asks for
-- items that only creatures give: the lowest level of a creature that drops one of them, minus 5.  Quests that ask for anything else, or for nothing, leave
-- their rewards free.  Made by gen237.py (MWDevNotes, T1329); an item that needs a level already isn't touched, so the file can run again
UPDATE `item_template` SET `RequiredLevel` = 2 WHERE `RequiredLevel` <= 1 AND `entry` IN (23372, 23373, 24103, 24104);
UPDATE `item_template` SET `RequiredLevel` = 3 WHERE `RequiredLevel` <= 1 AND `entry` IN (983, 1359, 2571, 4939, 4947, 4948, 5419, 5605, 22964, 22965, 22966);
UPDATE `item_template` SET `RequiredLevel` = 4 WHERE `RequiredLevel` <= 1 AND `entry` IN (5458, 5589, 23395, 23396, 23397, 23398);
UPDATE `item_template` SET `RequiredLevel` = 5 WHERE `RequiredLevel` <= 1 AND `entry` IN (3444, 4940, 4946, 5941);
UPDATE `item_template` SET `RequiredLevel` = 6 WHERE `RequiredLevel` <= 1 AND `entry` IN (4909, 6084, 6085, 6215);
UPDATE `item_template` SET `RequiredLevel` = 7 WHERE `RequiredLevel` <= 1 AND `entry` IN (4942, 4964, 4974);

-- Clients drop their item cache, or they would show no level while the server refuses
UPDATE `version` SET `cache_id` = 21 WHERE `cache_id` < 21;
