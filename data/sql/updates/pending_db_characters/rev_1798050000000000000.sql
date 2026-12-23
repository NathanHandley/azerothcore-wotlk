-- MW-DEV T1369 (the owner, 2026-12-23: "10 years"): worn gear that had no place and no room in the bags is mailed to the character by itself.  Those
-- letters now last ten years (Player::_LoadClassEquipment).  This gives the ones already sent with 30 days (90 on a game master's account) the same
-- life, counted from the day they were sent.  Run by the updater before the server starts, so no letter is in memory and none is deleted first
--
-- Which letters: from the character to itself (players can't send those), the game master stationery (61), the "copied" mark (checked & 4), still
-- holding items, no COD, a life of exactly 30 or 90 days, the text these letters have.  Every other mail stays as it is: auctions, other players'
-- mail, returned mail, and the letters that last ten years already
--
-- Re-runnable: a lengthened letter has neither 30 nor 90 days, so a second run changes nothing
UPDATE `mail`
SET `expire_time` = `deliver_time` + 3650 * 86400
WHERE `messageType` = 0 AND `sender` = `receiver` AND `stationery` = 61 AND `checked` & 4 AND `has_items` = 1 AND `cod` = 0
  AND `body` = 'There were problems with equipping item(s).'
  AND `expire_time` IN (`deliver_time` + 30 * 86400, `deliver_time` + 90 * 86400);
