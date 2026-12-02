--
-- MergedWorlds power step P5 (MW-DEV, MWDevNotes TODO T25; E:\MW\SHARED.md section 11): three stock spell_dbc rows energize a power index that was
-- invalid in 3.3.5 and is now a game's own resource.  They are later-expansion test spells nothing casts (no creature, item, script or link names
-- them; they are not in the client's Spell.dbc): 77482 "Hymn of Shardyness" (misc 7, the soul shards' index elsewhere; 7 is never assigned here)
-- and 77960 "Ron's Test Starfire" / 77961 "Ron's Test Wrath" (misc 8, an eclipse power elsewhere; here 8 is Ragnarok SP, which a GM .cast of
-- them would have restored or drained).  Their energize effect does nothing now (SPELL_EFFECT_NONE); the rest of each row is kept.  Safe to run again.

UPDATE `spell_dbc` SET `Effect_1` = 0, `EffectBasePoints_1` = 0, `EffectMiscValue_1` = 0, `ImplicitTargetA_1` = 0 WHERE `ID` = 77482 AND `Effect_1` IN (0, 30);
UPDATE `spell_dbc` SET `Effect_2` = 0, `EffectBasePoints_2` = 0, `EffectMiscValue_2` = 0, `ImplicitTargetA_2` = 0 WHERE `ID` IN (77960, 77961) AND `Effect_2` IN (0, 30);
