--
-- Battlegrounds start with one player per side at every level bracket.
-- The core's low-level override (AC_BATTLEGROUND_OVERRIDE_LOW_LEVELS_MIN_PLAYERS) skips the max-level bracket, which falls back to this table.
UPDATE `battleground_template` SET `MinPlayersPerTeam` = 1 WHERE `ID` IN (1, 2, 3, 7, 9, 30, 32);
