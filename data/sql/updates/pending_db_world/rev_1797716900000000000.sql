--
-- MergedWorlds 29-L T3 (research 29 sections 3.8 and 3.11; E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 1a): the help text of the new
-- .mwlink flares and of .mwlink preview's new spell argument (cs_mwlink.cpp), GameMaster (2).  Keyed delete then insert; safe to run again.
DELETE FROM `command` WHERE `name` IN ('mwlink', 'mwlink preview', 'mwlink flares');
INSERT INTO `command` (`name`, `security`, `help`) VALUES
('mwlink', 2, 'Syntax: .mwlink info|set|clear|kinds|cooldown reset|arm|tune|preview|flares\r\n\r\nThe Ability Link (research 29, 29-E1): a bar button holding a trigger spell carries a partner spell of a class of another world; pressing it casts both in one joint cast, with the Identity Apparition beside you.'),
('mwlink preview', 2, 'Syntax: .mwlink preview [ms] [spell]\r\n\r\nShows the Identity Apparition for ms (default 3000, 500-60000) with your apparition settings, without a cast: entry flare, cast emote, exit flare. With a spell it stands where that spell''s partner would: beside the selected unit for a melee spell (29-L T3).'),
('mwlink flares', 2, 'Syntax: .mwlink flares\r\n\r\nThe five entry and five exit flares of the Identity Apparition with their spell visual kits, the world keys Apparition.EntryKit and Apparition.ExitKit that override them when not 0, and yours (29-L T3).');
