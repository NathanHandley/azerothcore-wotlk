--
-- Zul'Aman timed chests: the reward tier is set by the script on the chest (loot mode) when it appears, instead of a condition checked when it is opened
UPDATE `gameobject_loot_template` SET `LootMode` = 2 WHERE `Entry` IN (22699, 22790, 22797, 22968) AND `Reference` = 35100;
UPDATE `gameobject_loot_template` SET `LootMode` = 4 WHERE `Entry` IN (22699, 22790, 22797, 22968) AND `Reference` = 35101;
UPDATE `gameobject_loot_template` SET `LootMode` = 8 WHERE `Entry` IN (22699, 22790, 22797, 22968) AND `Reference` = 35102;
DELETE FROM `conditions` WHERE `SourceTypeOrReferenceId` = 10 AND `SourceGroup` IN (35100, 35101, 35102);
