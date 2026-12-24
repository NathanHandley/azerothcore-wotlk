/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "CharacterDatabase.h"
#include "Log.h"
#include "MySQLPreparedStatement.h"
#include <atomic>
#include <deque>

// ------------------------------------------------------------------ MergedWorlds CORE-MODSTMT: the modules' statements (PLAN-MODSTMT Rev 1)

namespace
{
    struct MWModuleStatement
    {
        MWModuleStatement(std::string owner, std::string name, std::string sql, ConnectionFlags flags) : Owner(std::move(owner)), Name(std::move(name)),
            Sql(std::move(sql)), Flags(flags) { }

        std::string const Owner;
        std::string const Name;
        std::string const Sql;
        ConnectionFlags const Flags;
        std::atomic<bool> HasFailed{ false };       // at the start, on any connection of its kind: not ready for the whole run
    };

    // Written while the scripts are added (one thread, no connection open), fixed from the pool's first prepare on: a connection that is opened again
    // reads it on its own thread
    std::deque<MWModuleStatement> MWModuleStatements;
    std::atomic<bool> IsMWModuleStatementListClosed{ false };

    void CloseMWModuleStatementList()
    {
        if (IsMWModuleStatementListClosed.exchange(true) || MWModuleStatements.empty())
            return;

        std::string owners;
        for (MWModuleStatement const& statement : MWModuleStatements)
            owners += (owners.empty() ? "" : ", ") + statement.Owner + " " + statement.Name;
        LOG_INFO("sql.driver", "MergedWorlds: {} module statements on the character database: {}", MWModuleStatements.size(), owners);
    }
}

CharacterDatabaseStatements RegisterMWModuleStatement(char const* owner, char const* name, std::string sql, ConnectionFlags flags)
{
    if (IsMWModuleStatementListClosed || sql.empty() || !(flags & CONNECTION_BOTH))
    {
        LOG_ERROR("sql.driver", "MergedWorlds: the module statement {} of {} is refused: {}", name, owner,
            IsMWModuleStatementListClosed ? "the databases are open already" : "no SQL or no connection kind");
        return MW_MODULE_STATEMENT_NONE;
    }

    MWModuleStatements.emplace_back(owner, name, std::move(sql), flags);
    return CharacterDatabaseStatements(uint32(MAX_CHARACTERDATABASE_STATEMENTS) + uint32(MWModuleStatements.size()) - 1);
}

bool IsMWModuleStatementReady(CharacterDatabaseStatements index)
{
    if (!IsMWModuleStatementListClosed || uint32(index) < uint32(MAX_CHARACTERDATABASE_STATEMENTS))
        return false;
    std::size_t const position = uint32(index) - uint32(MAX_CHARACTERDATABASE_STATEMENTS);
    return position < MWModuleStatements.size() && !MWModuleStatements[position].HasFailed;
}

void CharacterDatabaseConnection::PrepareMWModuleStatements()
{
    for (std::size_t i = 0; i < MWModuleStatements.size(); ++i)
    {
        MWModuleStatement& statement = MWModuleStatements[i];
        uint32 const index = uint32(MAX_CHARACTERDATABASE_STATEMENTS) + uint32(i);
        // Not ready: nobody may use it, so it is not tried again (one error line in all)
        if (statement.HasFailed)
        {
            m_stmts[index].reset();
            continue;
        }

        // A lost connection opened again: the statement worked and its users count on it, so a failure is one of the core's own
        if (m_reconnecting)
        {
            PrepareStatement(index, statement.Sql, statement.Flags);
            continue;
        }

        char const* step = "";
        std::string error;
        if (TryPrepareStatement(index, statement.Sql, statement.Flags, step, error))
            continue;
        statement.HasFailed = true;
        LOG_ERROR("sql.sql", "MergedWorlds: the module statement {} of {} can't be used, in {}(): {}; sql: \"{}\"", statement.Name, statement.Owner, step,
            error, statement.Sql);
    }
}

void CharacterDatabaseConnection::DoPrepareStatements()
{
    if (!m_reconnecting)
    {
        CloseMWModuleStatementList();   // MergedWorlds CORE-MODSTMT
        m_stmts.resize(MAX_CHARACTERDATABASE_STATEMENTS + MWModuleStatements.size());
    }

    PrepareStatement(CHAR_DEL_QUEST_POOL_SAVE, "DELETE FROM pool_quest_save WHERE pool_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_QUEST_POOL_SAVE, "INSERT INTO pool_quest_save (pool_id, quest_id) VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_NONEXISTENT_GUILD_BANK_ITEM, "DELETE FROM guild_bank_item WHERE guildid = ? AND TabId = ? AND SlotId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_EXPIRED_BANS, "UPDATE character_banned SET active = 0 WHERE unbandate <= UNIX_TIMESTAMP() AND unbandate <> bandate", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_DATA_BY_NAME, "SELECT guid, account, name, gender, race, class, level FROM characters WHERE deleteDate IS NULL AND name = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_DATA_BY_GUID, "SELECT guid, account, name, gender, race, class, level FROM characters WHERE deleteDate IS NULL AND guid = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_CHECK_NAME, "SELECT 1 FROM characters WHERE name = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_CHECK_GUID, "SELECT 1 FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_SUM_CHARS, "SELECT COUNT(guid) FROM characters WHERE account = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_CHAR_CREATE_INFO, "SELECT level, race, class FROM characters WHERE account = ? LIMIT 0, ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_BAN, "INSERT INTO character_banned VALUES (?, UNIX_TIMESTAMP(), UNIX_TIMESTAMP()+?, ?, ?, 1)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHARACTER_BAN, "UPDATE character_banned SET active = 0 WHERE guid = ? AND active != 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHARACTER_BAN, "DELETE cb FROM character_banned cb INNER JOIN characters c ON c.guid = cb.guid WHERE c.account = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_BANINFO, "SELECT FROM_UNIXTIME(bandate, '%Y-%m-%d %H:%i:%s'), unbandate-bandate, active, unbandate, banreason, bannedby FROM character_banned WHERE guid = ? ORDER BY bandate ASC", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_GUID_BY_NAME_FILTER, "SELECT guid, name FROM characters WHERE name LIKE CONCAT('%%', ?, '%%')", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_BANINFO_LIST, "SELECT bandate, unbandate, bannedby, banreason FROM character_banned WHERE guid = ? ORDER BY unbandate", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_BANNED_NAME, "SELECT characters.name FROM characters, character_banned WHERE character_banned.guid = ? AND character_banned.guid = characters.guid", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_ENUM, "SELECT c.guid, c.name, c.race, c.class, c.gender, c.skin, c.face, c.hairStyle, c.hairColor, c.facialStyle, c.level, c.zone, c.map, c.position_x, c.position_y, c.position_z, "
                     "gm.guildid, c.playerFlags, c.at_login, cp.entry, cp.modelid, cp.level, c.equipmentCache, cb.guid, c.extra_flags "
                     "FROM characters AS c LEFT JOIN character_pet AS cp ON c.guid = cp.owner AND cp.slot = ? LEFT JOIN guild_member AS gm ON c.guid = gm.guid "
                     "LEFT JOIN character_banned AS cb ON c.guid = cb.guid AND cb.active = 1 WHERE c.account = ? AND c.deleteInfos_Name IS NULL ORDER BY COALESCE(c.order, c.guid)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_ENUM_DECLINED_NAME, "SELECT c.guid, c.name, c.race, c.class, c.gender, c.skin, c.face, c.hairStyle, c.hairColor, c.facialStyle, c.level, c.zone, c.map, "
                     "c.position_x, c.position_y, c.position_z, gm.guildid, c.playerFlags, c.at_login, cp.entry, cp.modelid, cp.level, c.equipmentCache, "
                     "cb.guid, c.extra_flags, cd.genitive FROM characters AS c LEFT JOIN character_pet AS cp ON c.guid = cp.owner AND cp.slot = ? "
                     "LEFT JOIN character_declinedname AS cd ON c.guid = cd.guid LEFT JOIN guild_member AS gm ON c.guid = gm.guid "
                     "LEFT JOIN character_banned AS cb ON c.guid = cb.guid AND cb.active = 1 WHERE c.account = ? AND c.deleteInfos_Name IS NULL ORDER BY COALESCE(c.order, c.guid)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_FREE_NAME, "SELECT guid, name, at_login FROM characters WHERE guid = ? AND account = ? AND NOT EXISTS (SELECT NULL FROM characters WHERE name = ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_ZONE, "SELECT zone FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHARACTER_NAME_DATA, "SELECT race, class, gender, level FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_POSITION_XYZ, "SELECT map, position_x, position_y, position_z FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_POSITION, "SELECT position_x, position_y, position_z, orientation, map, taxi_path FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_DAILY, "DELETE FROM character_queststatus_daily", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_WEEKLY, "DELETE FROM character_queststatus_weekly", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_MONTHLY, "DELETE FROM character_queststatus_monthly", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_SEASONAL, "DELETE FROM character_queststatus_seasonal WHERE event = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_DAILY_CHAR, "DELETE FROM character_queststatus_daily WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_WEEKLY_CHAR, "DELETE FROM character_queststatus_weekly WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_MONTHLY_CHAR, "DELETE FROM character_queststatus_monthly WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_QUEST_STATUS_SEASONAL_CHAR, "DELETE FROM character_queststatus_seasonal WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_BATTLEGROUND_RANDOM, "DELETE FROM character_battleground_random", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_BATTLEGROUND_RANDOM, "INSERT INTO character_battleground_random (guid) VALUES (?)", CONNECTION_ASYNC);

    // Start LoginQueryHolder content
    PrepareStatement(CHAR_SEL_CHARACTER, "SELECT guid, account, name, race, class, gender, level, xp, money, skin, face, hairStyle, hairColor, facialStyle, bankSlots, restState, playerFlags, "
                     "position_x, position_y, position_z, map, orientation, taximask, cinematic, totaltime, leveltime, rest_bonus, logout_time, is_logout_resting, resettalents_cost, "
                     "resettalents_time, trans_x, trans_y, trans_z, trans_o, transguid, extra_flags, stable_slots, at_login, zone, online, death_expire_time, taxi_path, instance_mode_mask, "
                     "arenaPoints, totalHonorPoints, todayHonorPoints, yesterdayHonorPoints, totalKills, todayKills, yesterdayKills, chosenTitle, knownCurrencies, watchedFaction, drunk, "
                     "health, power1, power2, power3, power4, power5, power6, power7, instance_id, talentGroupsCount, activeTalentGroup, exploredZones, equipmentCache, ammoId, "
                     "knownTitles, actionBars, grantableLevels, innTriggerId, extraBonusTalentCount, UNIX_TIMESTAMP(creation_date) FROM characters WHERE guid = ?", CONNECTION_ASYNC);

    PrepareStatement(CHAR_SEL_CHARACTER_AURAS, "SELECT casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, "
                     "base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, "
                     // MergedWorlds extended-effects: effects 3 and up
                     "amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11 FROM character_aura WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_SPELL, "SELECT spell, specMask FROM character_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_QUESTSTATUS, "SELECT quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, "
                     "itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount FROM character_queststatus WHERE guid = ? AND status <> 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_DAILYQUESTSTATUS, "SELECT quest, time FROM character_queststatus_daily WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_WEEKLYQUESTSTATUS, "SELECT quest FROM character_queststatus_weekly WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_MONTHLYQUESTSTATUS, "SELECT quest FROM character_queststatus_monthly WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_SEASONALQUESTSTATUS, "SELECT quest, event FROM character_queststatus_seasonal WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_DAILYQUESTSTATUS, "INSERT INTO character_queststatus_daily (guid, quest, time) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_WEEKLYQUESTSTATUS, "INSERT INTO character_queststatus_weekly (guid, quest) VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_MONTHLYQUESTSTATUS, "INSERT INTO character_queststatus_monthly (guid, quest) VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_SEASONALQUESTSTATUS, "INSERT IGNORE INTO character_queststatus_seasonal (guid, quest, event) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_REPUTATION, "SELECT faction, standing, flags FROM character_reputation WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_INVENTORY, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, bag, slot, "
                     "item, itemEntry FROM character_inventory ci JOIN item_instance ii ON ci.item = ii.guid WHERE ci.guid = ? ORDER BY bag, slot", CONNECTION_ASYNC);
    // MergedWorlds 29-E1 (research 29 section 3.3): link_spell, the button's Ability Link partner, is field 3 of both action selects.  29-L C3
    // (PLAN-29L 2.5): link_mode and link_flags are fields 4 and 5
    PrepareStatement(CHAR_SEL_CHARACTER_ACTIONS, "SELECT a.button, a.action, a.type, a.link_spell, a.link_mode, a.link_flags FROM character_action as a, characters as c WHERE a.guid = c.guid AND a.spec = c.activeTalentGroup AND a.guid = ? ORDER BY button", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_MAILCOUNT_UNREAD, "SELECT COUNT(id) FROM mail WHERE receiver = ? AND (checked & 1) = 0 AND deliver_time <= ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_MAILCOUNT_UNREAD_SYNCH, "SELECT COUNT(id) FROM mail WHERE receiver = ? AND (checked & 1) = 0 AND deliver_time <= ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MAIL_SERVER_CHARACTER, "SELECT mailId from mail_server_character WHERE guid = ? and mailId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MAIL_SERVER_CHARACTER, "REPLACE INTO mail_server_character (guid, mailId) values (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_SOCIALLIST, "SELECT friend, flags, note FROM character_social JOIN characters ON characters.guid = character_social.friend WHERE character_social.guid = ? AND deleteinfos_name IS NULL LIMIT 255", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_HOMEBIND, "SELECT mapId, zoneId, posX, posY, posZ FROM character_homebind WHERE guid = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_CHARACTER_SPELLCOOLDOWNS, "SELECT spell, category, item, time, needSend FROM character_spell_cooldown WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_DECLINEDNAMES, "SELECT genitive, dative, accusative, instrumental, prepositional FROM character_declinedname WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_ACHIEVEMENTS, "SELECT achievement, date FROM character_achievement WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_CRITERIAPROGRESS, "SELECT criteria, counter, date FROM character_achievement_progress WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_EQUIPMENTSETS, "SELECT setguid, setindex, name, iconname, ignore_mask, item0, item1, item2, item3, item4, item5, item6, item7, item8, "
                     "item9, item10, item11, item12, item13, item14, item15, item16, item17, item18 FROM character_equipmentsets WHERE guid = ? ORDER BY setindex", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_ENTRY_POINT, "SELECT joinX, joinY, joinZ, joinO, joinMapId, taxiPath0, taxiPath1, mountSpell FROM character_entry_point WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_GLYPHS, "SELECT talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 FROM character_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_TALENTS, "SELECT spell, specMask FROM character_talent WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_SKILLS, "SELECT skill, value, max FROM character_skills WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_RANDOMBG, "SELECT guid FROM character_battleground_random WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_BANNED, "SELECT guid FROM character_banned WHERE guid = ? AND active = 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_QUESTSTATUSREW, "SELECT quest FROM character_queststatus_rewarded WHERE guid = ? AND active = 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_ACCOUNT_INSTANCELOCKTIMES, "SELECT instanceId, releaseTime FROM account_instance_times WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_BREW_OF_THE_MONTH, "SELECT lastEventId FROM character_brew_of_the_month WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_BREW_OF_THE_MONTH, "REPLACE INTO character_brew_of_the_month (guid, lastEventId) VALUES (?, ?)", CONNECTION_ASYNC);
    // End LoginQueryHolder content

    PrepareStatement(CHAR_SEL_CHARACTER_ACTIONS_SPEC, "SELECT button, action, type, link_spell, link_mode, link_flags FROM character_action WHERE guid = ? AND spec = ? ORDER BY button", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MAILITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, item_guid, itemEntry, ii.owner_guid, m.id FROM mail_items mi INNER JOIN mail m ON mi.mail_id = m.id LEFT JOIN item_instance ii ON mi.item_guid = ii.guid WHERE m.receiver = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_AUCTION_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, itemguid, itemEntry FROM auctionhouse ah JOIN item_instance ii ON ah.itemguid = ii.guid", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_AUCTIONS, "SELECT id, houseid, itemguid, itemEntry, count, itemowner, buyoutprice, time, buyguid, lastbid, startbid, deposit FROM auctionhouse ah INNER JOIN item_instance ii ON ii.guid = ah.itemguid", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_AUCTION, "INSERT INTO auctionhouse (id, houseid, itemguid, itemowner, buyoutprice, time, buyguid, lastbid, startbid, deposit) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_AUCTION, "DELETE FROM auctionhouse WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_AUCTION_BID, "UPDATE auctionhouse SET buyguid = ?, lastbid = ? WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MAIL, "INSERT INTO mail(id, messageType, stationery, mailTemplateId, sender, receiver, subject, body, has_items, expire_time, deliver_time, money, cod, checked) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MAIL_BY_ID, "DELETE FROM mail WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MAIL_ITEM, "INSERT INTO mail_items(mail_id, item_guid, receiver) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MAIL_ITEM, "DELETE FROM mail_items WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_MAIL_ITEM, "DELETE FROM mail_items WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_EXPIRED_MAIL, "SELECT id, messageType, sender, receiver, has_items, expire_time, stationery, checked, mailTemplateId FROM mail WHERE expire_time < ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_EXPIRED_MAIL_ITEMS, "SELECT item_guid, itemEntry, mail_id FROM mail_items mi INNER JOIN item_instance ii ON ii.guid = mi.item_guid LEFT JOIN mail mm ON mi.mail_id = mm.id WHERE mm.id IS NOT NULL AND mm.expire_time < ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_UPD_MAIL_RETURNED, "UPDATE mail SET sender = ?, receiver = ?, expire_time = ?, deliver_time = ?, cod = 0, checked = ? WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MAIL_ITEM_RECEIVER, "UPDATE mail_items SET receiver = ? WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ITEM_OWNER, "UPDATE item_instance SET owner_guid = ? WHERE guid = ?", CONNECTION_ASYNC);

    PrepareStatement(CHAR_SEL_ITEM_REFUNDS, "SELECT player_guid, paidMoney, paidExtendedCost FROM item_refund_instance WHERE item_guid = ? AND player_guid = ? LIMIT 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_ITEM_BOP_TRADE, "SELECT allowedPlayers FROM item_soulbound_trade_data WHERE itemGuid = ? LIMIT 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_ITEM_BOP_TRADE, "DELETE FROM item_soulbound_trade_data WHERE itemGuid = ? LIMIT 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ITEM_BOP_TRADE, "INSERT INTO item_soulbound_trade_data VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_INVENTORY_ITEM, "REPLACE INTO character_inventory (guid, bag, slot, item) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_ITEM_INSTANCE, "REPLACE INTO item_instance (itemEntry, owner_guid, creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, guid) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ITEM_INSTANCE, "UPDATE item_instance SET itemEntry = ?, owner_guid = ?, creatorGuid = ?, giftCreatorGuid = ?, count = ?, duration = ?, charges = ?, flags = ?, enchantments = ?, randomPropertyId = ?, durability = ?, playedTime = ?, text = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ITEM_INSTANCE_ON_LOAD, "UPDATE item_instance SET duration = ?, flags = ?, durability = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ITEM_COUNT, "UPDATE item_instance SET count = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ITEM_INSTANCE, "DELETE FROM item_instance WHERE guid = ?", CONNECTION_ASYNC);
    // MergedWorlds account bank: items stored in the account bank belong to the account, not to the character being deleted
    PrepareStatement(CHAR_DEL_ITEM_INSTANCE_BY_OWNER, "DELETE ii FROM item_instance ii LEFT JOIN account_bank_item abi ON abi.item = ii.guid WHERE ii.owner_guid = ? AND abi.item IS NULL", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GIFT_OWNER, "UPDATE character_gifts SET guid = ? WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GIFT, "DELETE FROM character_gifts WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_GIFT_BY_ITEM, "SELECT entry, flags FROM character_gifts WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_ACCOUNT_BY_NAME, "SELECT account FROM characters WHERE name = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_ACCOUNT_INSTANCE_LOCK_TIMES, "DELETE FROM account_instance_times WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ACCOUNT_INSTANCE_LOCK_TIMES, "INSERT INTO account_instance_times (accountId, instanceId, releaseTime) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MATCH_MAKER_RATING, "SELECT matchMakerRating, maxMMR  FROM character_arena_stats WHERE guid = ? AND slot = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHARACTER_COUNT, "SELECT account, COUNT(guid) FROM characters WHERE account = ? GROUP BY account", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_NAME_BY_GUID, "UPDATE characters SET name = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_DECLINED_NAME, "DELETE FROM character_declinedname WHERE guid = ?", CONNECTION_ASYNC);

    // Guild handling
    // 0: uint32, 1: string, 2: uint32, 3: string, 4: string, 5: uint64, 6-10: uint32, 11: uint64
    PrepareStatement(CHAR_INS_GUILD, "INSERT INTO guild (guildid, name, leaderguid, info, motd, createdate, EmblemStyle, EmblemColor, BorderStyle, BorderColor, BackgroundColor, BankMoney) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD, "DELETE FROM guild WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    // 0: string, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_NAME, "UPDATE guild SET name = ? WHERE guildid = ?", CONNECTION_ASYNC);
    // 0: uint32, 1: uint32, 2: uint8, 4: string, 5: string
    PrepareStatement(CHAR_INS_GUILD_MEMBER, "INSERT INTO guild_member (guildid, guid, `rank`, pnote, offnote) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_MEMBER, "DELETE FROM guild_member WHERE guid = ?", CONNECTION_ASYNC); // 0: uint32
    PrepareStatement(CHAR_DEL_GUILD_MEMBERS, "DELETE FROM guild_member WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    PrepareStatement(CHAR_SEL_GUILD_MEMBER_EXTENDED, "SELECT g.guildid, g.name, gr.rname, gm.pnote, gm.offnote "
                     "FROM guild g JOIN guild_member gm ON g.guildid = gm.guildid "
                     "JOIN guild_rank gr ON g.guildid = gr.guildid AND gm.`rank` = gr.rid WHERE gm.guid = ?", CONNECTION_BOTH);
    // 0: uint32, 1: uint8, 3: string, 4: uint32, 5: uint32
    PrepareStatement(CHAR_INS_GUILD_RANK, "INSERT INTO guild_rank (guildid, rid, rname, rights, BankMoneyPerDay) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_RANKS, "DELETE FROM guild_rank WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    PrepareStatement(CHAR_DEL_GUILD_LOWEST_RANK, "DELETE FROM guild_rank WHERE guildid = ? AND rid >= ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8
    PrepareStatement(CHAR_INS_GUILD_BANK_TAB, "INSERT INTO guild_bank_tab (guildid, TabId) VALUES (?, ?)", CONNECTION_ASYNC); // 0: uint32, 1: uint8
    PrepareStatement(CHAR_DEL_GUILD_BANK_TAB, "DELETE FROM guild_bank_tab WHERE guildid = ? AND TabId = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8
    PrepareStatement(CHAR_DEL_GUILD_BANK_TABS, "DELETE FROM guild_bank_tab WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    // 0: uint32, 1: uint8, 2: uint8, 3: uint32, 4: uint32
    PrepareStatement(CHAR_INS_GUILD_BANK_ITEM, "INSERT INTO guild_bank_item (guildid, TabId, SlotId, item_guid) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_BANK_ITEM, "DELETE FROM guild_bank_item WHERE guildid = ? AND TabId = ? AND SlotId = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8, 2: uint8
    PrepareStatement(CHAR_DEL_GUILD_BANK_ITEMS, "DELETE FROM guild_bank_item WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    // 0: uint32, 1: uint8, 2: uint8, 3: uint8, 4: uint32
    PrepareStatement(CHAR_INS_GUILD_BANK_RIGHT, "INSERT INTO guild_bank_right (guildid, TabId, rid, gbright, SlotPerDay) VALUES (?, ?, ?, ?, ?) "
                     "ON DUPLICATE KEY UPDATE gbright = VALUES(gbright), SlotPerDay = VALUES(SlotPerDay)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_BANK_RIGHTS, "DELETE FROM guild_bank_right WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    PrepareStatement(CHAR_DEL_GUILD_BANK_RIGHTS_FOR_RANK, "DELETE FROM guild_bank_right WHERE guildid = ? AND rid = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8
    // 0-1: uint32, 2-3: uint8, 4-5: uint32, 6: uint16, 7: uint8, 8: uint64
    PrepareStatement(CHAR_INS_GUILD_BANK_EVENTLOG, "INSERT INTO guild_bank_eventlog (guildid, LogGuid, TabId, EventType, PlayerGuid, ItemOrMoney, ItemStackCount, DestTabId, TimeStamp) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_BANK_EVENTLOG, "DELETE FROM guild_bank_eventlog WHERE guildid = ? AND LogGuid = ? AND TabId = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint32, 2: uint8
    PrepareStatement(CHAR_DEL_GUILD_BANK_EVENTLOGS, "DELETE FROM guild_bank_eventlog WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    // 0-1: uint32, 2: uint8, 3-4: uint32, 5: uint8, 6: uint64
    PrepareStatement(CHAR_INS_GUILD_EVENTLOG, "INSERT INTO guild_eventlog (guildid, LogGuid, EventType, PlayerGuid1, PlayerGuid2, NewRank, TimeStamp) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_EVENTLOG, "DELETE FROM guild_eventlog WHERE guildid = ? AND LogGuid = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint32
    PrepareStatement(CHAR_DEL_GUILD_EVENTLOGS, "DELETE FROM guild_eventlog WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32
    PrepareStatement(CHAR_UPD_GUILD_MEMBER_PNOTE, "UPDATE guild_member SET pnote = ? WHERE guid = ?", CONNECTION_ASYNC); // 0: string, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_MEMBER_OFFNOTE, "UPDATE guild_member SET offnote = ? WHERE guid = ?", CONNECTION_ASYNC); // 0: string, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_MEMBER_RANK, "UPDATE guild_member SET `rank` = ? WHERE guid = ?", CONNECTION_ASYNC); // 0: uint8, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_MOTD, "UPDATE guild SET motd = ? WHERE guildid = ?", CONNECTION_ASYNC); // 0: string, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_INFO, "UPDATE guild SET info = ? WHERE guildid = ?", CONNECTION_ASYNC); // 0: string, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_LEADER, "UPDATE guild SET leaderguid = ? WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint32
    PrepareStatement(CHAR_UPD_GUILD_RANK_NAME, "UPDATE guild_rank SET rname = ? WHERE rid = ? AND guildid = ?", CONNECTION_ASYNC); // 0: string, 1: uint8, 2: uint32
    PrepareStatement(CHAR_UPD_GUILD_RANK_RIGHTS, "UPDATE guild_rank SET rights = ? WHERE rid = ? AND guildid = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8, 2: uint32
    // 0-5: uint32
    PrepareStatement(CHAR_UPD_GUILD_EMBLEM_INFO, "UPDATE guild SET EmblemStyle = ?, EmblemColor = ?, BorderStyle = ?, BorderColor = ?, BackgroundColor = ? WHERE guildid = ?", CONNECTION_ASYNC);
    // 0: string, 1: string, 2: uint32, 3: uint8
    PrepareStatement(CHAR_UPD_GUILD_BANK_TAB_INFO, "UPDATE guild_bank_tab SET TabName = ?, TabIcon = ? WHERE guildid = ? AND TabId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GUILD_BANK_MONEY, "UPDATE guild SET BankMoney = ? WHERE guildid = ?", CONNECTION_ASYNC); // 0: uint64, 1: uint32
    // 0: uint8, 1: uint32, 2: uint8, 3: uint32
    PrepareStatement(CHAR_UPD_GUILD_BANK_EVENTLOG_TAB, "UPDATE guild_bank_eventlog SET TabId = ? WHERE guildid = ? AND TabId = ? AND LogGuid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GUILD_RANK_BANK_MONEY, "UPDATE guild_rank SET BankMoneyPerDay = ? WHERE rid = ? AND guildid = ?", CONNECTION_ASYNC); // 0: uint32, 1: uint8, 2: uint32
    PrepareStatement(CHAR_UPD_GUILD_BANK_TAB_TEXT, "UPDATE guild_bank_tab SET TabText = ? WHERE guildid = ? AND TabId = ?", CONNECTION_ASYNC); // 0: string, 1: uint32, 2: uint8

    PrepareStatement(CHAR_INS_GUILD_MEMBER_WITHDRAW,
                     "INSERT INTO guild_member_withdraw (guid, tab0, tab1, tab2, tab3, tab4, tab5, money) VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
                     "ON DUPLICATE KEY UPDATE tab0 = VALUES (tab0), tab1 = VALUES (tab1), tab2 = VALUES (tab2), tab3 = VALUES (tab3), tab4 = VALUES (tab4), tab5 = VALUES (tab5)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_MEMBER_WITHDRAW, "TRUNCATE guild_member_withdraw", CONNECTION_ASYNC);

    // 0: uint32, 1: uint32, 2: uint32
    PrepareStatement(CHAR_SEL_CHAR_DATA_FOR_GUILD, "SELECT name, level, class, gender, zone, account FROM characters WHERE guid = ?", CONNECTION_SYNCH);

    // Chat channel handling
    PrepareStatement(CHAR_INS_CHANNEL, "INSERT INTO channels(channelId, name, team, announce, lastUsed) VALUES (?, ?, ?, ?, UNIX_TIMESTAMP())", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHANNEL, "UPDATE channels SET announce = ?, password = ?, lastUsed = UNIX_TIMESTAMP() WHERE channelId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHANNEL, "DELETE FROM channels WHERE name = ? AND team = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHANNEL_USAGE, "UPDATE channels SET lastUsed = UNIX_TIMESTAMP() WHERE channelId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_OLD_CHANNELS, "DELETE FROM channels WHERE lastUsed + ? < UNIX_TIMESTAMP()", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_OLD_CHANNELS_BANS, "DELETE cb.* FROM channels_bans cb LEFT JOIN channels cn ON cb.channelId=cn.channelId WHERE cn.channelId IS NULL OR cb.banTime <= UNIX_TIMESTAMP()", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHANNEL_BAN, "REPLACE INTO channels_bans VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHANNEL_BAN, "DELETE FROM channels_bans WHERE channelId = ? AND playerGUID = ?", CONNECTION_ASYNC);

    // Equipmentsets
    PrepareStatement(CHAR_UPD_EQUIP_SET, "UPDATE character_equipmentsets SET name=?, iconname=?, ignore_mask=?, item0=?, item1=?, item2=?, item3=?, "
                     "item4=?, item5=?, item6=?, item7=?, item8=?, item9=?, item10=?, item11=?, item12=?, item13=?, item14=?, item15=?, item16=?, "
                     "item17=?, item18=? WHERE guid=? AND setguid=? AND setindex=?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_EQUIP_SET, "INSERT INTO character_equipmentsets (guid, setguid, setindex, name, iconname, ignore_mask, item0, item1, item2, item3, "
                     "item4, item5, item6, item7, item8, item9, item10, item11, item12, item13, item14, item15, item16, item17, item18) "
                     "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_EQUIP_SET, "DELETE FROM character_equipmentsets WHERE setguid=?", CONNECTION_ASYNC);

    // Auras
    PrepareStatement(CHAR_INS_AURA, "INSERT INTO character_aura (guid, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackcount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, "
                     "amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11) " // MergedWorlds extended-effects: effects 3 and up
                     "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);

    // Account data
    PrepareStatement(CHAR_SEL_ACCOUNT_DATA, "SELECT type, time, data FROM account_data WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_ACCOUNT_DATA, "REPLACE INTO account_data (accountId, type, time, data) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ACCOUNT_DATA, "DELETE FROM account_data WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PLAYER_ACCOUNT_DATA, "SELECT type, time, data FROM character_account_data WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_PLAYER_ACCOUNT_DATA, "REPLACE INTO character_account_data(guid, type, time, data) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PLAYER_ACCOUNT_DATA, "DELETE FROM character_account_data WHERE guid = ?", CONNECTION_ASYNC);

    // Tutorials
    PrepareStatement(CHAR_SEL_TUTORIALS, "SELECT tut0, tut1, tut2, tut3, tut4, tut5, tut6, tut7 FROM account_tutorial WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_HAS_TUTORIALS, "SELECT 1 FROM account_tutorial WHERE accountId = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_TUTORIALS, "INSERT INTO account_tutorial(tut0, tut1, tut2, tut3, tut4, tut5, tut6, tut7, accountId) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_TUTORIALS, "UPDATE account_tutorial SET tut0 = ?, tut1 = ?, tut2 = ?, tut3 = ?, tut4 = ?, tut5 = ?, tut6 = ?, tut7 = ? WHERE accountId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_TUTORIALS, "DELETE FROM account_tutorial WHERE accountId = ?", CONNECTION_ASYNC);

    // Instance saves
    PrepareStatement(CHAR_INS_INSTANCE_SAVE, "INSERT INTO instance (id, map, resettime, difficulty, completedEncounters, data) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_INSTANCE_SAVE_DATA, "UPDATE instance SET data=? WHERE id=?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_INSTANCE_SAVE_ENCOUNTERMASK, "UPDATE instance SET completedEncounters=? WHERE id=?", CONNECTION_ASYNC);

    // Game event saves
    PrepareStatement(CHAR_DEL_GAME_EVENT_SAVE, "DELETE FROM game_event_save WHERE eventEntry = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_GAME_EVENT_SAVE, "INSERT INTO game_event_save (eventEntry, state, next_start) VALUES (?, ?, ?)", CONNECTION_ASYNC);

    // Game event condition saves
    PrepareStatement(CHAR_DEL_ALL_GAME_EVENT_CONDITION_SAVE, "DELETE FROM game_event_condition_save WHERE eventEntry = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GAME_EVENT_CONDITION_SAVE, "DELETE FROM game_event_condition_save WHERE eventEntry = ? AND condition_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_GAME_EVENT_CONDITION_SAVE, "INSERT INTO game_event_condition_save (eventEntry, condition_id, done) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_GAME_EVENT_CONDITION_SAVE_DATA, "SELECT eventEntry, condition_id, done FROM game_event_condition_save", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_GAME_EVENT_SAVE_DATA, "SELECT eventEntry, state, next_start FROM game_event_save", CONNECTION_SYNCH);

    // Petitions
    PrepareStatement(CHAR_DEL_ALL_PETITION_SIGNATURES, "DELETE FROM petition_sign WHERE playerguid = ?", CONNECTION_ASYNC);
    // petition_sign.type is not written by the sign insert (petition_id schema), join petition for the type filter
    PrepareStatement(CHAR_DEL_PETITION_SIGNATURE, "DELETE ps FROM petition_sign ps INNER JOIN petition p ON p.petition_id = ps.petition_id WHERE ps.playerguid = ? AND p.type = ?", CONNECTION_ASYNC);

    // Arena teams
    PrepareStatement(CHAR_INS_ARENA_TEAM, "INSERT INTO arena_team (arenaTeamId, name, captainGuid, type, rating, backgroundColor, emblemStyle, emblemColor, borderStyle, borderColor) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ARENA_TEAM_MEMBER, "INSERT INTO arena_team_member (arenaTeamId, guid, weekGames, weekWins, seasonGames, seasonWins, personalRating) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ARENA_TEAM, "DELETE FROM arena_team WHERE arenaTeamId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ARENA_TEAM_MEMBERS, "DELETE FROM arena_team_member WHERE arenaTeamId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ARENA_TEAM_CAPTAIN, "UPDATE arena_team SET captainGuid = ? WHERE arenaTeamId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ARENA_TEAM_MEMBER, "DELETE FROM arena_team_member WHERE arenaTeamId = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ARENA_TEAM_STATS, "UPDATE arena_team SET rating = ?, weekGames = ?, weekWins = ?, seasonGames = ?, seasonWins = ?, `rank` = ? WHERE arenaTeamId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ARENA_TEAM_MEMBER, "UPDATE arena_team_member SET personalRating = ?, weekGames = ?, weekWins = ?, seasonGames = ?, seasonWins = ? WHERE arenaTeamId = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_CHARACTER_ARENA_STATS, "REPLACE INTO character_arena_stats (guid, slot, matchMakerRating, maxMMR) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PLAYER_ARENA_TEAMS, "SELECT arena_team_member.arenaTeamId FROM arena_team_member JOIN arena_team ON arena_team_member.arenaTeamId = arena_team.arenaTeamId WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_UPD_ARENA_TEAM_NAME, "UPDATE arena_team SET name = ? WHERE arenaTeamId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ARENA_TEAM_EMBLEM, "UPDATE arena_team SET backgroundColor = ?, emblemStyle = ?, emblemColor = ?, borderStyle = ?, borderColor = ? WHERE arenaTeamId = ?", CONNECTION_ASYNC);

    // Character battleground data
    PrepareStatement(CHAR_INS_PLAYER_ENTRY_POINT, "INSERT INTO character_entry_point (guid, joinX, joinY, joinZ, joinO, joinMapId, taxiPath0, taxiPath1, mountSpell) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PLAYER_ENTRY_POINT, "DELETE FROM character_entry_point WHERE guid = ?", CONNECTION_ASYNC);

    // Character homebind
    PrepareStatement(CHAR_INS_PLAYER_HOMEBIND, "INSERT INTO character_homebind (guid, mapId, zoneId, posX, posY, posZ) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_PLAYER_HOMEBIND, "UPDATE character_homebind SET mapId = ?, zoneId = ?, posX = ?, posY = ?, posZ = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PLAYER_HOMEBIND, "DELETE FROM character_homebind WHERE guid = ?", CONNECTION_ASYNC);

    // Corpse
    PrepareStatement(CHAR_SEL_CORPSES, "SELECT posX, posY, posZ, orientation, mapId, displayId, itemCache, bytes1, bytes2, guildId, flags, dynFlags, time, corpseType, instanceId, phaseMask, guid FROM corpse WHERE mapId = ? AND instanceId = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_CORPSE, "INSERT INTO corpse (guid, posX, posY, posZ, orientation, mapId, displayId, itemCache, bytes1, bytes2, guildId, flags, dynFlags, time, corpseType, instanceId, phaseMask) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CORPSE, "DELETE FROM corpse WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CORPSES_FROM_MAP, "DELETE FROM corpse WHERE mapId = ? AND instanceId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CORPSE_LOCATION, "SELECT mapId, posX, posY, posZ, orientation FROM corpse WHERE guid = ?", CONNECTION_ASYNC);

    // Creature respawn
    PrepareStatement(CHAR_SEL_CREATURE_RESPAWNS, "SELECT guid, respawnTime FROM creature_respawn WHERE mapId = ? AND instanceId = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_REP_CREATURE_RESPAWN, "REPLACE INTO creature_respawn (guid, respawnTime, mapId, instanceId) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CREATURE_RESPAWN, "DELETE FROM creature_respawn WHERE guid = ? AND mapId = ? AND instanceId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CREATURE_RESPAWN_BY_INSTANCE, "DELETE FROM creature_respawn WHERE mapId = ? AND instanceId = ?", CONNECTION_ASYNC);

    // Gameobject respawn
    PrepareStatement(CHAR_SEL_GO_RESPAWNS, "SELECT guid, respawnTime FROM gameobject_respawn WHERE mapId = ? AND instanceId = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_REP_GO_RESPAWN, "REPLACE INTO gameobject_respawn (guid, respawnTime, mapId, instanceId) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GO_RESPAWN, "DELETE FROM gameobject_respawn WHERE guid = ? AND mapId = ? AND instanceId = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GO_RESPAWN_BY_INSTANCE, "DELETE FROM gameobject_respawn WHERE mapId = ? AND instanceId = ?", CONNECTION_ASYNC);

    // GM Tickets
    PrepareStatement(CHAR_SEL_GM_TICKETS, "SELECT id, type, playerGuid, name, description, createTime, mapId, posX, posY, posZ, lastModifiedTime, closedBy, assignedTo, comment, response, completed, escalated, viewed, needMoreHelp, resolvedBy FROM gm_ticket", CONNECTION_SYNCH);
    PrepareStatement(CHAR_REP_GM_TICKET, "REPLACE INTO gm_ticket (id, type, playerGuid, name, description, createTime, mapId, posX, posY, posZ, lastModifiedTime, closedBy, assignedTo, comment, response, completed, escalated, viewed, needMoreHelp, resolvedBy) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GM_TICKET, "DELETE FROM gm_ticket WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PLAYER_GM_TICKETS, "DELETE FROM gm_ticket WHERE playerGuid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_PLAYER_GM_TICKETS_ON_CHAR_DELETION, "UPDATE gm_ticket SET type = 2 WHERE playerGuid = ?", CONNECTION_ASYNC);

    // GM Survey/subsurvey/lag report
    PrepareStatement(CHAR_INS_GM_SURVEY, "INSERT INTO gm_survey (guid, surveyId, mainSurvey, comment, createTime) VALUES (?, ?, ?, ?, UNIX_TIMESTAMP(NOW()))", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_GM_SUBSURVEY, "INSERT INTO gm_subsurvey (surveyId, questionId, answer, answerComment) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_LAG_REPORT, "INSERT INTO lag_reports (guid, lagType, mapId, posX, posY, posZ, latency, createTime) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);

    // LFG Data
    PrepareStatement(CHAR_REP_LFG_DATA, "REPLACE INTO lfg_data (guid, dungeon, state) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_LFG_DATA, "DELETE FROM lfg_data WHERE guid = ?", CONNECTION_ASYNC);

    // Player saving
    PrepareStatement(CHAR_INS_CHARACTER, "INSERT INTO characters (guid, account, name, race, class, gender, level, xp, money, skin, face, hairStyle, hairColor, facialStyle, bankSlots, restState, playerFlags, "
                     "map, instance_id, instance_mode_mask, position_x, position_y, position_z, orientation, trans_x, trans_y, trans_z, trans_o, transguid, "
                     "taximask, cinematic, "
                     "totaltime, leveltime, rest_bonus, logout_time, is_logout_resting, resettalents_cost, resettalents_time, "
                     "extra_flags, stable_slots, at_login, zone, "
                     "death_expire_time, taxi_path, arenaPoints, totalHonorPoints, todayHonorPoints, yesterdayHonorPoints, totalKills, "
                     "todayKills, yesterdayKills, chosenTitle, knownCurrencies, watchedFaction, drunk, health, power1, power2, power3, "
                     "power4, power5, power6, power7, latency, talentGroupsCount, activeTalentGroup, exploredZones, equipmentCache, "
                     "ammoId, knownTitles, actionBars, grantableLevels, innTriggerId, extraBonusTalentCount) VALUES "
                     "(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHARACTER, "UPDATE characters SET name=?,race=?,class=?,gender=?,level=?,xp=?,money=?,skin=?,face=?,hairStyle=?,hairColor=?,facialStyle=?,bankSlots=?,restState=?,playerFlags=?,"
                     "map=?,instance_id=?,instance_mode_mask=?,position_x=?,position_y=?,position_z=?,orientation=?,trans_x=?,trans_y=?,trans_z=?,trans_o=?,transguid=?,taximask=?,cinematic=?,totaltime=?,leveltime=?,rest_bonus=?,"
                     "logout_time=?,is_logout_resting=?,resettalents_cost=?,resettalents_time=?,extra_flags=?,stable_slots=?,at_login=?,zone=?,death_expire_time=?,taxi_path=?,"
                     "arenaPoints=?,totalHonorPoints=?,todayHonorPoints=?,yesterdayHonorPoints=?,totalKills=?,todayKills=?,yesterdayKills=?,chosenTitle=?,knownCurrencies=?,"
                     "watchedFaction=?,drunk=?,health=?,power1=?,power2=?,power3=?,power4=?,power5=?,power6=?,power7=?,latency=?,talentGroupsCount=?,activeTalentGroup=?,exploredZones=?,"
                     "equipmentCache=?,ammoId=?,knownTitles=?,actionBars=?,grantableLevels=?,innTriggerId=?,extraBonusTalentCount=?,online=? WHERE guid=?", CONNECTION_ASYNC);

    PrepareStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG, "UPDATE characters SET at_login = at_login | ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_REM_AT_LOGIN_FLAG, "UPDATE characters set at_login = at_login & ~ ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ALL_AT_LOGIN_FLAGS, "UPDATE characters SET at_login = at_login | ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_BUG_REPORT, "INSERT INTO bugreport (type, content) VALUES(?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_SPAM_REPORT, "INSERT INTO spam_reports (SpamType, SpammerGuid, Unk1, MailIdOrMessageType, ChannelId, SecondsSinceMessage, Description, Time) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_PETITION_NAME, "UPDATE petition SET name = ? WHERE petition_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PETITION_SIGNATURE, "INSERT INTO petition_sign (ownerguid, petition_id, playerguid, player_account) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ACCOUNT_ONLINE, "UPDATE characters SET online = 0 WHERE account = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_GROUP, "INSERT INTO `groups` (guid, leaderGuid, lootMethod, looterGuid, lootThreshold, icon1, icon2, icon3, icon4, icon5, icon6, icon7, icon8, groupType, difficulty, raidDifficulty, masterLooterGuid) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_GROUP_MEMBER, "REPLACE INTO group_member (guid, memberGuid, memberFlags, subgroup, roles) VALUES(?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GROUP_MEMBER, "DELETE FROM group_member WHERE memberGuid = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_LEADER, "UPDATE `groups` SET leaderGuid = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_TYPE, "UPDATE `groups` SET groupType = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_MEMBER_SUBGROUP, "UPDATE group_member SET subgroup = ? WHERE memberGuid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_MEMBER_FLAG, "UPDATE group_member SET memberFlags = ? WHERE memberGuid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_DIFFICULTY, "UPDATE `groups` SET difficulty = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GROUP_RAID_DIFFICULTY, "UPDATE `groups` SET raidDifficulty = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ALL_GM_TICKETS, "TRUNCATE TABLE gm_ticket", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_SPELL_TALENTS, "DELETE FROM character_talent WHERE spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_SPELL_SPELLS, "DELETE FROM character_spell WHERE spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_DELETE_INFO, "UPDATE characters SET deleteInfos_Name = name, deleteInfos_Account = account, deleteDate = UNIX_TIMESTAMP(), name = '', account = 0 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_RESTORE_DELETE_INFO, "UPDATE characters SET name = ?, account = ?, deleteDate = NULL, deleteInfos_Name = NULL, deleteInfos_Account = NULL WHERE deleteDate IS NOT NULL AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ZONE, "UPDATE characters SET zone = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_LEVEL, "UPDATE characters SET level = ?, xp = 0 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_XP_ACCUMULATIVE, "UPDATE characters SET  xp = xp + ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_ACHIEV_PROGRESS_CRITERIA, "DELETE FROM character_achievement_progress WHERE criteria = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_ACHIEVMENT, "DELETE FROM character_achievement WHERE achievement = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ADDON, "INSERT INTO addons (name, crc) VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INVALID_PET_SPELL, "DELETE FROM pet_spell WHERE spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GLOBAL_INSTANCE_RESETTIME, "UPDATE instance_reset SET resettime = ? WHERE mapid = ? AND difficulty = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_ONLINE, "UPDATE characters SET online = 1 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_NAME_AT_LOGIN, "UPDATE characters set name = ?, at_login = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_WORLDSTATE, "UPDATE worldstates SET value = ? WHERE entry = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_WORLDSTATE, "INSERT INTO worldstates (entry, value) VALUES (?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INSTANCE_BY_INSTANCE, "DELETE FROM character_instance WHERE instance = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INSTANCE_BY_INSTANCE_NOT_EXTENDED, "DELETE FROM character_instance WHERE instance = ? AND extended = 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_INSTANCE_SET_NOT_EXTENDED, "UPDATE character_instance SET extended = 0 WHERE instance = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INSTANCE_BY_INSTANCE_GUID, "DELETE FROM character_instance WHERE guid = ? AND instance = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_INSTANCE, "UPDATE character_instance SET instance = ?, permanent = ?, extended = 0 WHERE guid = ? AND instance = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_INSTANCE_EXTENDED, "UPDATE character_instance SET extended = ? WHERE guid = ? AND instance = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_INSTANCE, "INSERT INTO character_instance (guid, instance, permanent, extended) VALUES (?, ?, ?, 0)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ARENA_LOG_FIGHT, "INSERT INTO log_arena_fights VALUES (?, NOW(), ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ARENA_LOG_MEMBERSTATS, "INSERT INTO log_arena_memberstats VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_GENDER_AND_APPEARANCE, "UPDATE characters SET gender = ?, skin = ?, face = ?, hairStyle = ?, hairColor = ?, facialStyle = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHARACTER_SKILL, "DELETE FROM character_skills WHERE guid = ? AND skill = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ADD_CHARACTER_SOCIAL_FLAGS, "UPDATE character_social SET flags = flags | ? WHERE guid = ? AND friend = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_REM_CHARACTER_SOCIAL_FLAGS, "UPDATE character_social SET flags = flags & ~ ? WHERE guid = ? AND friend = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHARACTER_SOCIAL, "REPLACE INTO character_social (guid, friend, flags) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHARACTER_SOCIAL, "DELETE FROM character_social WHERE guid = ? AND friend = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHARACTER_SOCIAL_NOTE, "UPDATE character_social SET note = ? WHERE guid = ? AND friend = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHARACTER_POSITION, "UPDATE characters SET position_x = ?, position_y = ?, position_z = ?, orientation = ?, map = ?, zone = ?, trans_x = 0, trans_y = 0, trans_z = 0, transguid = 0, taxi_path = '', cinematic = 1 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_AURA_FROZEN, "SELECT characters.name FROM characters LEFT JOIN character_aura ON (characters.guid = character_aura.guid) WHERE character_aura.spell = 9454", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHARACTER_ONLINE, "SELECT name, account, map, zone FROM characters WHERE online > 0", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_DEL_INFO_BY_GUID, "SELECT guid, deleteInfos_Name, deleteInfos_Account, deleteDate, level FROM characters WHERE deleteDate IS NOT NULL AND guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_DEL_INFO_BY_NAME, "SELECT guid, deleteInfos_Name, deleteInfos_Account, deleteDate, level FROM characters WHERE deleteDate IS NOT NULL AND deleteInfos_Name LIKE CONCAT('%%', ?, '%%') ORDER BY deleteDate DESC", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_DEL_INFO_BY_NAME_LIMIT, "SELECT guid, deleteInfos_Name, deleteInfos_Account, deleteDate, level FROM characters WHERE deleteDate IS NOT NULL AND deleteInfos_Name LIKE CONCAT('%%', ?, '%%') ORDER BY deleteDate DESC LIMIT 51", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_DEL_INFO, "SELECT guid, deleteInfos_Name, deleteInfos_Account, deleteDate, level FROM characters WHERE deleteDate IS NOT NULL ORDER BY deleteDate DESC LIMIT 51", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHARS_BY_ACCOUNT_ID, "SELECT guid FROM characters WHERE account = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_ACCOUNT_INFO_CHARS, "SELECT guid, name, level, race, class, online FROM characters WHERE account = ? AND deleteDate IS NULL ORDER BY level DESC, name ASC", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_PINFO, "SELECT totaltime, level, money, account, race, class, map, zone, gender, health, playerFlags FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_PINFO_BANS, "SELECT unbandate, bandate = unbandate, bannedby, banreason FROM character_banned WHERE guid = ? AND active ORDER BY bandate ASC LIMIT 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_PINFO_MAILS, "SELECT SUM(CASE WHEN (checked & 1) THEN 1 ELSE 0 END) AS 'readmail', COUNT(*) AS 'totalmail' FROM mail WHERE `receiver` = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_PINFO_XP, "SELECT a.xp, b.guid FROM characters a LEFT JOIN guild_member b ON a.guid = b.guid WHERE a.guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_HOMEBIND, "SELECT mapId, zoneId, posX, posY, posZ FROM character_homebind WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_GUID_NAME_BY_ACC, "SELECT guid, name FROM characters WHERE account = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_POOL_QUEST_SAVE, "SELECT quest_id FROM pool_quest_save WHERE pool_id = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHARACTER_AT_LOGIN, "SELECT at_login FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_CLASS_LVL_AT_LOGIN, "SELECT class, level, at_login, knownTitles FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_CUSTOMIZE_INFO, "SELECT name, race, class, gender, at_login FROM characters WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_RACE_OR_FACTION_CHANGE_INFOS, "SELECT at_login, knownTitles, money FROM characters WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_AT_LOGIN_TITLES_MONEY, "SELECT at_login, knownTitles, money FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_COD_ITEM_MAIL, "SELECT id, messageType, mailTemplateId, sender, subject, body, money, has_items FROM mail WHERE receiver = ? AND has_items <> 0 AND cod <> 0", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_SOCIAL, "SELECT DISTINCT guid FROM character_social WHERE friend = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_OLD_CHARS, "SELECT guid, deleteInfos_Account FROM characters WHERE deleteDate IS NOT NULL AND deleteDate < ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_ARENA_TEAM_ID_BY_PLAYER_GUID, "SELECT arena_team_member.arenateamid FROM arena_team_member JOIN arena_team ON arena_team_member.arenateamid = arena_team.arenateamid WHERE guid = ? AND type = ? LIMIT 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MAIL, "SELECT id, messageType, sender, receiver, subject, body, expire_time, deliver_time, money, cod, checked, stationery, mailTemplateId, has_items FROM mail WHERE receiver = ? ORDER BY id DESC", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_NEXT_MAIL_DELIVERYTIME, "SELECT MIN(deliver_time) FROM mail WHERE receiver = ? AND deliver_time > ? AND (checked & 1) = 0 LIMIT 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAR_AURA_FROZEN, "DELETE FROM character_aura WHERE spell = 9454 AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_INVENTORY_COUNT_ITEM, "SELECT COUNT(itemEntry) FROM character_inventory ci INNER JOIN item_instance ii ON ii.guid = ci.item WHERE itemEntry = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MAIL_COUNT_ITEM, "SELECT COUNT(itemEntry) FROM mail_items mi INNER JOIN item_instance ii ON ii.guid = mi.item_guid WHERE itemEntry = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_AUCTIONHOUSE_COUNT_ITEM, "SELECT COUNT(itemEntry) FROM auctionhouse ah INNER JOIN item_instance ii ON ii.guid = ah.itemguid WHERE itemEntry = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_GUILD_BANK_COUNT_ITEM, "SELECT COUNT(itemEntry) FROM guild_bank_item gbi INNER JOIN item_instance ii ON ii.guid = gbi.item_guid WHERE itemEntry = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_INVENTORY_ITEM_BY_ENTRY, "SELECT ci.item, cb.slot AS bag, ci.slot, ci.guid, c.account, c.name FROM characters c "
                     "INNER JOIN character_inventory ci ON ci.guid = c.guid "
                     "INNER JOIN item_instance ii ON ii.guid = ci.item "
                     "LEFT JOIN character_inventory cb ON cb.item = ci.bag WHERE ii.itemEntry = ? LIMIT ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_INVENTORY_ITEM_BY_ENTRY_AND_OWNER, "SELECT ci.item FROM character_inventory ci INNER JOIN item_instance ii ON ii.guid = ci.item WHERE ii.itemEntry = ? AND ii.owner_guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_INVENTORY_STACKS_BY_ENTRY_AND_OWNER, "SELECT ci.item, ii.count, EXISTS (SELECT 1 FROM character_inventory cb WHERE cb.guid = ci.guid AND cb.bag = ci.item) "
                     "FROM character_inventory ci INNER JOIN item_instance ii ON ii.guid = ci.item WHERE ii.itemEntry = ? AND ii.owner_guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MAIL_ITEMS_BY_ENTRY, "SELECT mi.item_guid, m.sender, m.receiver, cs.account, cs.name, cr.account, cr.name "
                     "FROM mail m INNER JOIN mail_items mi ON mi.mail_id = m.id INNER JOIN item_instance ii ON ii.guid = mi.item_guid "
                     "INNER JOIN characters cs ON cs.guid = m.sender INNER JOIN characters cr ON cr.guid = m.receiver WHERE ii.itemEntry = ? LIMIT ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_AUCTIONHOUSE_ITEM_BY_ENTRY, "SELECT  ah.itemguid, ah.itemowner, c.account, c.name FROM auctionhouse ah INNER JOIN characters c ON c.guid = ah.itemowner INNER JOIN item_instance ii ON ii.guid = ah.itemguid WHERE ii.itemEntry = ? LIMIT ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_GUILD_BANK_ITEM_BY_ENTRY, "SELECT gi.item_guid, gi.guildid, g.name FROM guild_bank_item gi INNER JOIN guild g ON g.guildid = gi.guildid INNER JOIN item_instance ii ON ii.guid = gi.item_guid WHERE ii.itemEntry = ? LIMIT ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENT, "DELETE FROM character_achievement WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENT_PROGRESS, "DELETE FROM character_achievement_progress WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_ACHIEVEMENT, "INSERT INTO character_achievement (guid, achievement, date) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENT_PROGRESS_BY_CRITERIA, "DELETE FROM character_achievement_progress WHERE guid = ? AND criteria = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_ACHIEVEMENT_PROGRESS, "INSERT INTO character_achievement_progress (guid, criteria, counter, date) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_ACHIEVEMENT_OFFLINE_UPDATES, "INSERT INTO character_achievement_offline_updates (guid, update_type, arg1, arg2, arg3) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_ACHIEVEMENT_OFFLINE_UPDATES, "SELECT update_type, arg1, arg2, arg3 FROM character_achievement_offline_updates WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENT_OFFLINE_UPDATES, "DELETE FROM character_achievement_offline_updates WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_REPUTATION_BY_FACTION, "DELETE FROM character_reputation WHERE guid = ? AND faction = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_REPUTATION_BY_FACTION, "INSERT INTO character_reputation (guid, faction, standing, flags) VALUES (?, ?, ? , ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_ARENA_POINTS, "UPDATE characters SET arenaPoints = (arenaPoints + ?) WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ITEM_REFUND_INSTANCE, "DELETE FROM item_refund_instance WHERE item_guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ITEM_REFUND_INSTANCE, "INSERT INTO item_refund_instance (item_guid, player_guid, paidMoney, paidExtendedCost) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GROUP, "DELETE FROM `groups` WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GROUP_MEMBER_ALL, "DELETE FROM group_member WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_GIFT, "INSERT INTO character_gifts (guid, item_guid, entry, flags) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_INSTANCE_BY_INSTANCE, "DELETE FROM instance WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MAIL_ITEM_BY_ID, "DELETE FROM mail_items WHERE mail_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PETITION, "INSERT INTO petition (petition_id, ownerguid, petitionguid, name, type) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PETITION_BY_ID, "DELETE FROM petition WHERE petition_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PETITION_SIGNATURE_BY_ID, "DELETE FROM petition_sign WHERE petition_id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_DECLINED_NAME, "DELETE FROM character_declinedname WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_DECLINED_NAME, "INSERT INTO character_declinedname (guid, genitive, dative, accusative, instrumental, prepositional) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_RACE, "UPDATE characters SET race = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SKILL_LANGUAGES, "DELETE FROM character_skills WHERE skill IN (98, 113, 759, 111, 313, 109, 115, 315, 673, 137) AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_SKILL_LANGUAGE, "INSERT INTO `character_skills` (guid, skill, value, max) VALUES (?, ?, 300, 300)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_TAXI_PATH, "UPDATE characters SET taxi_path = '' WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_TAXIMASK, "UPDATE characters SET taximask = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_QUESTSTATUS, "DELETE FROM character_queststatus WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SOCIAL_BY_GUID, "DELETE FROM character_social WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SOCIAL_BY_FRIEND, "DELETE FROM character_social WHERE friend = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENT_BY_ACHIEVEMENT, "DELETE FROM character_achievement WHERE achievement = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_ACHIEVEMENT, "UPDATE character_achievement SET achievement = ? WHERE achievement = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_INVENTORY_FACTION_CHANGE, "UPDATE item_instance ii, character_inventory ci SET ii.itemEntry = ? WHERE ii.itemEntry = ? AND ci.guid = ? AND ci.item = ii.guid", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SPELL_BY_SPELL, "DELETE FROM character_spell WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_SPELL_FACTION_CHANGE, "UPDATE character_spell SET spell = ? WHERE spell = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_REP_BY_FACTION, "SELECT standing FROM character_reputation WHERE faction = ? AND guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAR_REP_BY_FACTION, "DELETE FROM character_reputation WHERE faction = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_REP_FACTION_CHANGE, "UPDATE character_reputation SET faction = ?, standing = ? WHERE faction = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_TITLES_FACTION_CHANGE, "UPDATE characters SET knownTitles = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_RES_CHAR_TITLES_FACTION_CHANGE, "UPDATE characters SET chosenTitle = 0 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SPELL_COOLDOWN, "DELETE FROM character_spell_cooldown WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHARACTER, "DELETE FROM characters WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACTION, "DELETE FROM character_action WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_AURA, "DELETE FROM character_aura WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_GIFT, "DELETE FROM character_gifts WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INSTANCE, "DELETE FROM character_instance WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INVENTORY, "DELETE FROM character_inventory WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_QUESTSTATUS_REWARDED, "DELETE FROM character_queststatus_rewarded WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_REPUTATION, "DELETE FROM character_reputation WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SPELL, "DELETE FROM character_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MAIL, "DELETE FROM mail WHERE receiver = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MAIL_ITEMS, "DELETE FROM mail_items WHERE receiver = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACHIEVEMENTS, "DELETE FROM character_achievement WHERE guid = ? AND achievement NOT BETWEEN '456' AND '467' AND achievement NOT BETWEEN '1400' AND '1427' AND achievement NOT IN(1463, 3117, 3259)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_EQUIPMENTSETS, "DELETE FROM character_equipmentsets WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_EVENTLOG_BY_PLAYER, "DELETE FROM guild_eventlog WHERE PlayerGuid1 = ? OR PlayerGuid2 = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_GUILD_BANK_EVENTLOG_BY_PLAYER, "DELETE FROM guild_bank_eventlog WHERE PlayerGuid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_GLYPHS, "DELETE FROM character_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_TALENT, "DELETE FROM character_talent WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SKILLS, "DELETE FROM character_skills WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_HONOR_POINTS, "UPDATE characters SET totalHonorPoints = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_HONOR_POINTS_ACCUMULATIVE, "UPDATE characters SET totalHonorPoints = totalHonorPoints + ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_ARENA_POINTS, "UPDATE characters SET arenaPoints = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_ARENA_POINTS_ACCUMULATIVE, "UPDATE characters SET arenaPoints = arenaPoints + ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_ALL_HONOR_POINTS, "UPDATE characters SET totalHonorPoints = 0", CONNECTION_SYNCH);
    PrepareStatement(CHAR_UPD_ALL_ARENA_POINTS, "UPDATE characters SET arenaPoints = 0", CONNECTION_SYNCH);
    PrepareStatement(CHAR_UDP_CHAR_MONEY, "UPDATE characters SET money = ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_MONEY_ACCUMULATIVE, "UPDATE characters SET money = money + ? WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_REMOVE_GHOST, "UPDATE characters SET playerFlags = (playerFlags & (~16)) WHERE guid = ?", CONNECTION_ASYNC);
    // MergedWorlds 29-E1: link_spell is parameter 5 of the insert (also in its ON DUPLICATE KEY UPDATE, design check M1) and parameter 2 of the update.
    // 29-L C3 (PLAN-29L 2.5): link_mode and link_flags are parameters 6 and 7 of the insert (and in its update clause) and 3 and 4 of the update,
    // whose WHERE moves to 5-7
    PrepareStatement(CHAR_INS_CHAR_ACTION, "INSERT INTO character_action (guid, spec, button, action, type, link_spell, link_mode, link_flags) VALUES (?, ?, ?, ?, ?, ?, ?, ?)"
                     " ON DUPLICATE KEY UPDATE action = VALUES(action), type = VALUES(type), link_spell = VALUES(link_spell), link_mode = VALUES(link_mode), link_flags = VALUES(link_flags)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_ACTION, "UPDATE character_action SET action = ?, type = ?, link_spell = ?, link_mode = ?, link_flags = ? WHERE guid = ? AND button = ? AND spec = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACTION_BY_BUTTON_SPEC, "DELETE FROM character_action WHERE guid = ? AND button = ? AND spec = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM, "DELETE FROM character_inventory WHERE item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_INVENTORY_BY_BAG_SLOT, "DELETE FROM character_inventory WHERE bag = ? AND slot = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MAIL, "UPDATE mail SET has_items = ?, expire_time = ?, deliver_time = ?, money = ?, cod = ?, checked = ? WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_CHAR_QUESTSTATUS, "REPLACE INTO character_queststatus (guid, quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_QUESTSTATUS_BY_QUEST, "DELETE FROM character_queststatus WHERE guid = ? AND quest = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_QUESTSTATUS_REWARDED, "INSERT IGNORE INTO character_queststatus_rewarded (guid, quest, active) VALUES (?, ?, 1)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_QUESTSTATUS_REWARDED_BY_QUEST, "DELETE FROM character_queststatus_rewarded WHERE guid = ? AND quest = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_QUESTSTATUS_REWARDED_FACTION_CHANGE, "UPDATE character_queststatus_rewarded SET quest = ? WHERE quest = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_QUESTSTATUS_REWARDED_ACTIVE, "UPDATE character_queststatus_rewarded SET active = 1 WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_QUESTSTATUS_REWARDED_ACTIVE_BY_QUEST, "UPDATE character_queststatus_rewarded SET active = 0 WHERE quest = ? AND guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_QUESTSTATUS_BY_QUEST, "SELECT status FROM character_queststatus WHERE guid = ? AND quest = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_QUESTSTATUS_SEASONAL_BY_QUEST, "SELECT 1 FROM character_queststatus_seasonal WHERE guid = ? AND quest = ? AND event = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAR_QUESTSTATUS_REWARDED_BY_QUEST, "SELECT 1 FROM character_queststatus_rewarded WHERE guid = ? AND quest = ? AND active = 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAR_SKILL_BY_SKILL, "DELETE FROM character_skills WHERE guid = ? AND skill = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_SKILLS, "INSERT INTO character_skills (guid, skill, value, max) VALUES (?, ?, ?, ?)"
                     "ON DUPLICATE KEY UPDATE value = VALUES(value), max = VALUES(max)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UDP_CHAR_SKILLS, "UPDATE character_skills SET value = ?, max = ? WHERE guid = ? AND skill = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_SPELL, "INSERT INTO character_spell (guid, spell, specMask) VALUES (?, ?, ?)"
                     "ON DUPLICATE KEY UPDATE specMask = VALUES(specMask)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_STATS, "DELETE FROM character_stats WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_STATS, "INSERT INTO character_stats (guid, maxhealth, maxpower1, maxpower2, maxpower3, maxpower4, maxpower5, maxpower6, maxpower7, strength, agility, stamina, intellect, spirit, "
                     "armor, resHoly, resFire, resNature, resFrost, resShadow, resArcane, blockPct, dodgePct, parryPct, critPct, rangedCritPct, spellCritPct, attackPower, rangedAttackPower, "
                     "spellPower, resilience) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_CHAR_STATS, "SELECT maxhealth, strength, agility, stamina, intellect, spirit, armor, attackPower, spellPower, resilience FROM character_stats WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_PETITION_BY_OWNER, "DELETE FROM petition WHERE ownerguid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PETITION_SIGNATURE_BY_OWNER, "DELETE FROM petition_sign WHERE ownerguid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PETITION_BY_OWNER_AND_TYPE, "DELETE FROM petition WHERE ownerguid = ? AND type = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PETITION_SIGNATURE_BY_OWNER_AND_TYPE, "DELETE ps FROM petition_sign ps INNER JOIN petition p ON p.petition_id = ps.petition_id WHERE ps.ownerguid = ? AND p.type = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_GLYPHS, "INSERT INTO character_glyphs VALUES(?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_TALENT_BY_SPELL, "DELETE FROM character_talent WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_CHAR_TALENT, "INSERT INTO character_talent (guid, spell, specMask) VALUES (?, ?, ?)"
                     "ON DUPLICATE KEY UPDATE specMask = VALUES(specMask)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_ACTION_EXCEPT_SPEC, "DELETE FROM character_action WHERE spec<>? AND guid = ?", CONNECTION_ASYNC);

    // Items that hold loot or money
    PrepareStatement(CHAR_SEL_ITEMCONTAINER_ITEMS, "SELECT containerGUID, itemid, item_index, count, randomPropertyId, randomSuffix, follow_loot_rules, freeforall, is_blocked, is_counted, is_underthreshold, needs_quest, conditionLootId FROM item_loot_storage", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_ITEMCONTAINER_SINGLE_ITEM, "DELETE FROM item_loot_storage WHERE containerGUID = ? AND itemid = ? AND count = ? AND item_index = ? LIMIT 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_ITEMCONTAINER_SINGLE_ITEM, "INSERT INTO item_loot_storage (containerGUID, itemid, item_index, count, randomPropertyId, randomSuffix, follow_loot_rules, freeforall, is_blocked, is_counted, is_underthreshold, needs_quest, conditionLootId) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ITEMCONTAINER_CONTAINER, "DELETE FROM item_loot_storage WHERE containerGUID = ?", CONNECTION_ASYNC);

    // Calendar
    PrepareStatement(CHAR_REP_CALENDAR_EVENT, "REPLACE INTO calendar_events (id, creator, title, description, type, dungeon, eventtime, flags, time2) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CALENDAR_EVENT, "DELETE FROM calendar_events WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_CALENDAR_INVITE, "REPLACE INTO calendar_invites (id, event, invitee, sender, status, statustime, `rank`, text) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CALENDAR_INVITE, "DELETE FROM calendar_invites WHERE id = ?", CONNECTION_ASYNC);

    // Pet
    // MergedWorlds class system (chunk 4.5): a character's pets include those parked with a class it does not hold now (owner 0, mw_owner).  Binds: guid, guid
    PrepareStatement(CHAR_SEL_CHAR_PET_IDS, "SELECT id FROM character_pet WHERE owner = ? OR (owner = 0 AND mw_owner = ?)", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAR_PET_DECLINEDNAME_BY_OWNER, "DELETE FROM character_pet_declinedname WHERE owner = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_PET_DECLINEDNAME, "DELETE FROM character_pet_declinedname WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_ADD_CHAR_PET_DECLINEDNAME, "INSERT INTO character_pet_declinedname (id, owner, genitive, dative, accusative, instrumental, prepositional) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PET_DECLINED_NAME, "SELECT genitive, dative, accusative, instrumental, prepositional FROM character_pet_declinedname WHERE owner = ? AND id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PET_AURA, "SELECT casterGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, "
                     "amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11 FROM pet_aura WHERE guid = ?", CONNECTION_ASYNC); // MergedWorlds extended-effects: effects 3 and up
    PrepareStatement(CHAR_SEL_PET_SPELL, "SELECT spell, active FROM pet_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PET_SPELL_COOLDOWN, "SELECT spell, category, time FROM pet_spell_cooldown WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PET_AURAS, "DELETE FROM pet_aura WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PET_SPELLS, "DELETE FROM pet_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_PET_SPELL_COOLDOWNS, "DELETE FROM pet_spell_cooldown WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PET_SPELL_COOLDOWN, "INSERT INTO pet_spell_cooldown (guid, spell, category, time) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PET_SPELL, "INSERT INTO pet_spell (guid, spell, active) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PET_AURA, "INSERT INTO pet_aura (guid, casterGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, "
                     "base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11) " // MergedWorlds extended-effects: effects 3 and up
                     "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // MergedWorlds 24-P3 (Q-T): a stable read order (slot, then id), so _LoadPetStable's first of two slot-0 rows is always the same one
    PrepareStatement(CHAR_SEL_CHAR_PETS, "SELECT id, entry, modelid, level, exp, Reactstate, slot, name, renamed, curhealth, curmana, curhappiness, abdata, savetime, CreatedBySpell, PetType, mw_world, mw_class_key FROM character_pet WHERE owner = ? ORDER BY slot, id", CONNECTION_ASYNC);
    // MergedWorlds class system (chunk 4.5): with the pets parked with a class (owner 0, mw_owner).  Binds: guid, guid
    PrepareStatement(CHAR_DEL_CHAR_PET_BY_OWNER, "DELETE FROM character_pet WHERE owner = ? OR (owner = 0 AND mw_owner = ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_PET_NAME, "UPDATE character_pet SET name = ?, renamed = 1 WHERE owner = ? AND id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_CHAR_PET_SLOT_BY_ID, "UPDATE character_pet SET slot = ? WHERE owner = ? AND id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_PET_BY_ID, "DELETE FROM character_pet WHERE id = ?", CONNECTION_ASYNC);
    // MergedWorlds class system (chunk 4.5): only another hunter pet, which is what the save that runs it means to remove; a character can hold a
    // class's summoned pet (an EverQuest Beastlord's warder, a Warlock's demon) beside a Hunter's, current or not in a slot.  Binds: owner, PetType, slot, slot
    PrepareStatement(CHAR_DEL_CHAR_PET_BY_SLOT, "DELETE FROM character_pet WHERE owner = ? AND PetType = ? AND (slot = ? OR slot > ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_CHAR_PET, "REPLACE INTO character_pet (id, entry, owner, modelid, CreatedBySpell, PetType, level, exp, Reactstate, name, renamed, slot, curhealth, curmana, curhappiness, savetime, abdata, mw_world, mw_class_key, mw_owner) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);

    // PvPstats
    PrepareStatement(CHAR_SEL_PVPSTATS_MAXID, "SELECT MAX(id) FROM pvpstats_battlegrounds", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_PVPSTATS_BATTLEGROUND, "INSERT INTO pvpstats_battlegrounds (id, winner_faction, bracket_id, type, date) VALUES (?, ?, ?, ?, NOW())", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PVPSTATS_PLAYER, "INSERT INTO pvpstats_players (battleground_id, character_guid, winner, score_killing_blows, score_deaths, score_honorable_kills, score_bonus_honor, score_damage_done, score_healing_done, attr_1, attr_2, attr_3, attr_4, attr_5) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_PVPSTATS_FACTIONS_OVERALL, "SELECT winner_faction, COUNT(*) AS count FROM pvpstats_battlegrounds WHERE DATEDIFF(NOW(), date) < 7 GROUP BY winner_faction ORDER BY winner_faction ASC", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_PVPSTATS_BRACKET_MONTH, "SELECT character_guid, COUNT(character_guid) AS count, characters.name as character_name FROM pvpstats_players INNER JOIN pvpstats_battlegrounds ON pvpstats_players.battleground_id = pvpstats_battlegrounds.id AND bracket_id = ? AND MONTH(date) = MONTH(NOW()) AND YEAR(date) = YEAR(NOW()) INNER JOIN characters ON pvpstats_players.character_guid = characters.guid AND characters.deleteDate IS NULL WHERE pvpstats_players.winner = 1 GROUP BY character_guid ORDER BY count(character_guid) DESC LIMIT 0, ?", CONNECTION_SYNCH);

    // Deserter tracker
    PrepareStatement(CHAR_INS_DESERTER_TRACK, "INSERT INTO battleground_deserters (guid, type, datetime) VALUES (?, ?, NOW())", CONNECTION_ASYNC);

    // QuestTracker
    PrepareStatement(CHAR_INS_QUEST_TRACK, "INSERT INTO quest_tracker (id, character_guid, quest_accept_time, core_hash, core_revision) VALUES (?, ?, NOW(), ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_QUEST_TRACK_GM_COMPLETE, "UPDATE quest_tracker SET completed_by_gm = 1 WHERE id = ? AND character_guid = ? ORDER BY quest_accept_time DESC LIMIT 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_QUEST_TRACK_COMPLETE_TIME, "UPDATE quest_tracker SET quest_complete_time = NOW() WHERE id = ? AND character_guid = ? ORDER BY quest_accept_time DESC LIMIT 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_QUEST_TRACK_ABANDON_TIME, "UPDATE quest_tracker SET quest_abandon_time = NOW() WHERE id = ? AND character_guid = ? ORDER BY quest_accept_time DESC LIMIT 1", CONNECTION_ASYNC);

    // Recovery Item
    PrepareStatement(CHAR_INS_RECOVERY_ITEM, "INSERT INTO recovery_item (Guid, ItemEntry, Count, DeleteDate) VALUES (?, ?, ?, UNIX_TIMESTAMP())", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_RECOVERY_ITEM, "SELECT id, itemEntry, Count, Guid FROM recovery_item WHERE id = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_RECOVERY_ITEM_LIST, "SELECT id, itemEntry, Count FROM recovery_item WHERE Guid = ? ORDER BY id DESC", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_RECOVERY_ITEM, "DELETE FROM recovery_item WHERE Guid = ? AND ItemEntry = ? AND Count = ? ORDER BY Id DESC LIMIT 1", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_RECOVERY_ITEM_BY_RECOVERY_ID, "DELETE FROM recovery_item WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_RECOVERY_ITEM_OLD_ITEMS, "SELECT Guid, ItemEntry FROM recovery_item WHERE DeleteDate IS NOT NULL AND DeleteDate < ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_RECOVERY_ITEM_BY_GUID, "DELETE FROM recovery_item WHERE Guid = ?", CONNECTION_ASYNC);

    PrepareStatement(CHAR_SEL_HONORPOINTS, "SELECT totalHonorPoints FROM characters WHERE guid = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_ARENAPOINTS, "SELECT arenaPoints FROM characters WHERE guid = ?", CONNECTION_SYNCH);

    // Character names
    PrepareStatement(CHAR_INS_RESERVED_PLAYER_NAME, "INSERT IGNORE INTO reserved_name (name) VALUES (?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_PROFANITY_PLAYER_NAME, "INSERT IGNORE INTO profanity_name (name) VALUES (?)", CONNECTION_ASYNC);

    // Chat filter
    PrepareStatement(CHAR_SEL_CHAT_FILTER, "SELECT ID, Word FROM chat_filter ORDER BY ID", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_CHAT_FILTER_WORD, "SELECT ID FROM chat_filter WHERE Word = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_CHAT_FILTER_WORD, "INSERT INTO chat_filter (Word) VALUES (?)", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_CHAT_FILTER_WORD, "DELETE FROM chat_filter WHERE Word = ?", CONNECTION_SYNCH);

    // Character settings
    PrepareStatement(CHAR_SEL_CHAR_SETTINGS, "SELECT source, data FROM character_settings WHERE guid = ?", CONNECTION_BOTH);
    PrepareStatement(CHAR_REP_CHAR_SETTINGS, "REPLACE INTO character_settings (guid, source, data) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_SETTINGS, "DELETE FROM character_settings WHERE guid = ?", CONNECTION_ASYNC);

    // Instance saved data. Stores the states of gameobjects in instances to be loaded on server start
    PrepareStatement(CHAR_SELECT_INSTANCE_SAVED_DATA, "SELECT guid, state FROM instance_saved_go_state_data WHERE id = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INSERT_INSTANCE_SAVED_DATA, "INSERT INTO instance_saved_go_state_data (id, guid, state) VALUES (?, ?, ?)"
        "ON DUPLICATE KEY UPDATE state = VALUES(state)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DELETE_INSTANCE_SAVED_DATA, "DELETE FROM instance_saved_go_state_data WHERE id = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SANITIZE_INSTANCE_SAVED_DATA, "DELETE FROM instance_saved_go_state_data WHERE id NOT IN (SELECT instance.id FROM instance)", CONNECTION_ASYNC);

    // world_state
    PrepareStatement(CHAR_SEL_WORLD_STATE, "SELECT Id, Data FROM world_state", CONNECTION_SYNCH);
    PrepareStatement(CHAR_REP_WORLD_STATE, "REPLACE INTO world_state (Id, Data) VALUES(?, ?)", CONNECTION_ASYNC);

    // CHAR_NO_OP_PROVIDE_REALM_CONTEXT is a no-op query that accepts a single parameter: the realm ID.
    // This query is used specifically in cross-realm scenarios when the database transaction
    // lacks sufficient context to determine which realm's database the query should target.
    // By providing the realm ID explicitly, this ensures that mysql reverse proxy will use
    // correct realm database for the transaction.
    PrepareStatement(CHAR_NO_OP_PROVIDE_REALM_CONTEXT, "SELECT ? AS no_op", CONNECTION_ASYNC);

    // MergedWorlds account bank.  account_bank_item: world 0 is the account bank, any other world that world's tab, each the same: bag 0 = the tab
    // itself (slot 0-71 item slots, 72-95 bag slots), otherwise the item guid of the bag that holds it.  The item columns match
    // CHAR_SEL_CHARACTER_INVENTORY.  account_bank: the purchased bag slots of each tab, the row of a tab with none bought may not exist
    PrepareStatement(CHAR_SEL_ACCOUNT_BANK, "SELECT world, bagSlots FROM account_bank WHERE account = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_ACCOUNT_BANK, "REPLACE INTO account_bank (account, world, bagSlots) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_ACCOUNT_BANK_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, bag, slot, "
                     "item, itemEntry, world FROM account_bank_item abi JOIN item_instance ii ON abi.item = ii.guid WHERE abi.account = ? ORDER BY bag, slot", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_ACCOUNT_BANK_ITEM, "REPLACE INTO account_bank_item (account, world, bag, slot, item) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM, "DELETE FROM account_bank_item WHERE item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_INSTANCES_BY_ACCOUNT, "DELETE ii FROM item_instance ii JOIN account_bank_item abi ON abi.item = ii.guid WHERE abi.account = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ACCOUNT_BANK_ITEMS_BY_ACCOUNT, "DELETE FROM account_bank_item WHERE account = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_ACCOUNT_BANK, "DELETE FROM account_bank WHERE account = ?", CONNECTION_ASYNC);
    // MergedWorlds world containers (PlayerWorldEquipment.cpp).  The first 15 columns are CHAR_SEL_CHARACTER_INVENTORY's, for Player::_LoadItem
    PrepareStatement(CHAR_SEL_CHAR_WORLD_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "world, slot, item, itemEntry, kind, set_key FROM character_world_item cwi JOIN item_instance ii ON cwi.item = ii.guid "
        "WHERE cwi.guid = ? AND ii.owner_guid = cwi.guid ORDER BY kind, world, set_key, slot", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_CHAR_WORLD_ITEM, "REPLACE INTO character_world_item (guid, kind, world, set_key, slot, item) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM, "DELETE FROM character_world_item WHERE item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_CHAR_WORLD_ITEMS, "DELETE FROM character_world_item WHERE guid = ?", CONNECTION_ASYNC);
    // MergedWorlds class system (PlayerClassSet.cpp).  A class row's created_at is written once, when the row is made
    PrepareStatement(CHAR_SEL_MW_CHARACTER, "SELECT role, alignment, primary_world, primary_key, secondary_world, secondary_key, active_inventory, flags, secondary_role FROM mw_character WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 6 chunk 6.1: peak_level last (W1: the highest own level the class has had; read, not written, until chunk 6.2)
    PrepareStatement(CHAR_SEL_MW_CHARACTER_CLASSES, "SELECT world, class_key, class_id, level, xp, flags, talent_hold_level, peak_level FROM mw_character_class WHERE guid = ? ORDER BY world, class_key", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPS_MW_CHARACTER, "INSERT INTO mw_character (guid, role, alignment, primary_world, primary_key, secondary_world, secondary_key, active_inventory, flags, secondary_role) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE role = VALUES(role), alignment = VALUES(alignment), primary_world = VALUES(primary_world), primary_key = VALUES(primary_key), "
        "secondary_world = VALUES(secondary_world), secondary_key = VALUES(secondary_key), active_inventory = VALUES(active_inventory), flags = VALUES(flags), "
        "secondary_role = VALUES(secondary_role)", CONNECTION_ASYNC);
    // The Primary's row: every value mirrored from the live character, and the talent hold level (stage 3b-1) from memory
    PrepareStatement(CHAR_UPS_MW_CHARACTER_CLASS, "INSERT INTO mw_character_class (guid, world, class_key, class_id, level, xp, rest_bonus, leveltime, health, power1, power2, power3, power4, power5, power6, power7, talentGroupsCount, activeTalentGroup, resettalents_cost, resettalents_time, created_at, talent_hold_level, peak_level) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE class_id = VALUES(class_id), level = VALUES(level), xp = VALUES(xp), rest_bonus = VALUES(rest_bonus), leveltime = VALUES(leveltime), health = VALUES(health), "
        "power1 = VALUES(power1), power2 = VALUES(power2), power3 = VALUES(power3), power4 = VALUES(power4), power5 = VALUES(power5), power6 = VALUES(power6), power7 = VALUES(power7), "
        "talentGroupsCount = VALUES(talentGroupsCount), activeTalentGroup = VALUES(activeTalentGroup), resettalents_cost = VALUES(resettalents_cost), resettalents_time = VALUES(resettalents_time), "
        "talent_hold_level = VALUES(talent_hold_level), peak_level = GREATEST(peak_level, VALUES(peak_level))", CONNECTION_ASYNC);
    // The Secondary's row: its own level and experience as memory holds them (stage 3b-1: each class has its own; never the character's), the
    // rest only when the row is made
    // Stage 6 chunk 6.2 (W1): both upserts write peak_level last, as the highest of the stored and the given (a class's highest own level never falls)
    PrepareStatement(CHAR_UPS_MW_CHARACTER_CLASS_LEVEL, "INSERT INTO mw_character_class (guid, world, class_key, class_id, level, xp, rest_bonus, leveltime, health, power1, power2, power3, power4, power5, power6, power7, talentGroupsCount, activeTalentGroup, resettalents_cost, resettalents_time, created_at, peak_level) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE class_id = VALUES(class_id), level = VALUES(level), xp = VALUES(xp), peak_level = GREATEST(peak_level, VALUES(peak_level))", CONNECTION_ASYNC);
    // A class row made outside a save from the values `characters` holds, the row left as it is if there: the Primary's at the first login, and
    // the Secondary's only at the stage 2 bootstrap (a character with no mw_character row yet, whose active profile's level was the character's)
    PrepareStatement(CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER, "INSERT INTO mw_character_class (guid, world, class_key, class_id, level, xp, rest_bonus, leveltime, health, power1, power2, power3, power4, power5, power6, power7, talentGroupsCount, activeTalentGroup, resettalents_cost, resettalents_time, created_at) "
        "SELECT guid, ?, ?, ?, level, xp, rest_bonus, leveltime, health, power1, power2, power3, power4, power5, power6, power7, talentGroupsCount, activeTalentGroup, resettalents_cost, resettalents_time, ? "
        "FROM characters WHERE guid = ? ON DUPLICATE KEY UPDATE class_id = VALUES(class_id)", CONNECTION_ASYNC);
    // A class row for a class the character never had (stage 3b-1): the start level and no experience (guid, world, class_key, class_id, level,
    // created_at), the row left as it is if there
    PrepareStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW, "INSERT INTO mw_character_class (guid, world, class_key, class_id, level, xp, created_at) VALUES (?, ?, ?, ?, ?, 0, ?) "
        "ON DUPLICATE KEY UPDATE class_id = VALUES(class_id)", CONNECTION_ASYNC);
    // The Primary's talent hold level, written with mw_character when it was set while loading (stage 3b-1: the one-time carry-over)
    PrepareStatement(CHAR_UPD_MW_CHARACTER_CLASS_TALENT_HOLD, "UPDATE mw_character_class SET talent_hold_level = ? WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER, "DELETE FROM mw_character WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASSES, "DELETE FROM mw_character_class WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 3a-1: the rows a class or a class combination parks (the items of mw_character_combo_inventory go with CHAR_DEL_ITEM_INSTANCE_BY_OWNER)
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_SPELLS, "DELETE FROM mw_character_class_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_SKILLS, "DELETE FROM mw_character_class_skill WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_TALENTS, "DELETE FROM mw_character_class_talent WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_GLYPHS, "DELETE FROM mw_character_class_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 6 (chunk 6.4a): the talent build toggles and the pick order go with the character
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_BUILDS, "DELETE FROM mw_character_class_build WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_PICKS, "DELETE FROM mw_character_class_pick WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_QUESTSTATUS, "DELETE FROM mw_character_class_queststatus WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_CLASS_QUESTSTATUS_REWARDED, "DELETE FROM mw_character_class_queststatus_rewarded WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_COMBO_ACTIONS, "DELETE FROM mw_character_combo_action WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_COMBO_AURAS, "DELETE FROM mw_character_combo_aura WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_COMBO_INVENTORY, "DELETE FROM mw_character_combo_inventory WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 3a-2: the class switch engine (PlayerClassSwitch.cpp).  The reads are blocking reads on the player's map thread (or the world thread
    // for a command), made before anything changes.  A class is (world, class_key); a combination is (p_world, p_key, s_world, s_key)
    PrepareStatement(CHAR_SEL_MW_CLASS_RECORD_STATE, "SELECT "
        "CAST((SELECT COUNT(*) FROM mw_character_class WHERE guid = ? AND world = ? AND class_key = ?) AS UNSIGNED), "
        "CAST((SELECT IFNULL(MAX(flags), 0) FROM mw_character_class WHERE guid = ? AND world = ? AND class_key = ?) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_class_spell WHERE guid = ? AND world = ? AND class_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_class_skill WHERE guid = ? AND world = ? AND class_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_class_talent WHERE guid = ? AND world = ? AND class_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_class_glyphs WHERE guid = ? AND world = ? AND class_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_class_queststatus WHERE guid = ? AND world = ? AND class_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_class_queststatus_rewarded WHERE guid = ? AND world = ? AND class_key = ?) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_combo_action WHERE guid = ? AND ((p_world = ? AND p_key = ?) OR (s_world = ? AND s_key = ?))) + "
        "(SELECT COUNT(*) FROM mw_character_combo_aura WHERE guid = ? AND ((p_world = ? AND p_key = ?) OR (s_world = ? AND s_key = ?))) + "
        "(SELECT COUNT(*) FROM mw_character_combo_inventory WHERE guid = ? AND ((p_world = ? AND p_key = ?) OR (s_world = ? AND s_key = ?))) AS UNSIGNED)", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MW_SAVED_AURA_SPELLS, "SELECT DISTINCT spell FROM character_aura WHERE guid = ?", CONNECTION_SYNCH);
    // The switch's transactions start with this, so the character's row is locked for the length of each (the legacy switch's anchor)
    PrepareStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK, "UPDATE characters SET online = online WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_CHARACTER_CLASS_FLAGS, "UPDATE mw_character_class SET flags = flags | ? WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    // Spells and skills a class owns: parking copies the live row (what a relog would load, never an unsaved one) and takes it out of the live
    // table only when no class of the new set owns it; activating puts the parked rows back (a row that stayed live keeps its own value, a skill
    // the better of the two) and empties the class's parked rows
    PrepareStatement(CHAR_DEL_MW_CLASS_SPELLS_OF_CLASS, "DELETE FROM mw_character_class_spell WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_SPELL_FROM_LIVE, "INSERT INTO mw_character_class_spell (guid, world, class_key, spell, specMask) SELECT guid, ?, ?, spell, specMask FROM character_spell WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_SPELL, "DELETE FROM character_spell WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_SPELLS_FROM_CLASS, "INSERT INTO character_spell (guid, spell, specMask) SELECT guid, spell, specMask FROM mw_character_class_spell WHERE guid = ? AND world = ? AND class_key = ? "
        "ON DUPLICATE KEY UPDATE specMask = character_spell.specMask | VALUES(specMask)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_SKILLS_OF_CLASS, "DELETE FROM mw_character_class_skill WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_SKILL_FROM_LIVE, "INSERT INTO mw_character_class_skill (guid, world, class_key, skill, value, max) SELECT guid, ?, ?, skill, value, max FROM character_skills WHERE guid = ? AND skill = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_SKILL, "DELETE FROM character_skills WHERE guid = ? AND skill = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_SKILLS_FROM_CLASS, "INSERT INTO character_skills (guid, skill, value, max) SELECT guid, skill, value, max FROM mw_character_class_skill WHERE guid = ? AND world = ? AND class_key = ? "
        "ON DUPLICATE KEY UPDATE value = GREATEST(character_skills.value, VALUES(value)), max = GREATEST(character_skills.max, VALUES(max))", CONNECTION_ASYNC);
    // A combination's action bars and auras: moved out of the live tables and back.  The auras that stay through a switch are a comma list
    // (FIND_IN_SET), and an aura an item cast is not parked: it comes back with the item (the legacy rule).  Stage 6 chunk 6.5 (D105): the park's
    // list is the kept auras and the derived ones (a module's class auras), the live delete's the kept ones only, and the restore leaves out the
    // derived ones (its last parameter), so a row of one parked before 6.5 is dropped with its combination's rows
    PrepareStatement(CHAR_DEL_MW_COMBO_ACTIONS_OF_COMBO, "DELETE FROM mw_character_combo_action WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_ASYNC);
    // MergedWorlds 29-E1: a combination's bars park and come back with their links (link_spell in both column lists; no parameter change).  29-L C3:
    // with their target modes and settings (link_mode, link_flags; no parameter change)
    PrepareStatement(CHAR_INS_MW_COMBO_ACTIONS_FROM_LIVE, "INSERT INTO mw_character_combo_action (guid, p_world, p_key, s_world, s_key, spec, button, action, type, link_spell, link_mode, link_flags) "
        "SELECT guid, ?, ?, ?, ?, spec, button, action, type, link_spell, link_mode, link_flags FROM character_action WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_ACTIONS, "DELETE FROM character_action WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_ACTIONS_FROM_COMBO, "INSERT INTO character_action (guid, spec, button, action, type, link_spell, link_mode, link_flags) "
        "SELECT guid, spec, button, action, type, link_spell, link_mode, link_flags FROM mw_character_combo_action WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, "DELETE FROM mw_character_combo_aura WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_COMBO_AURAS_FROM_LIVE, "INSERT INTO mw_character_combo_aura (guid, p_world, p_key, s_world, s_key, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, "
        "amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, "
        "base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11) "
        "SELECT guid, ?, ?, ?, ?, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, "
        "remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, "
        "base_amount9, base_amount10, base_amount11 FROM character_aura WHERE guid = ? AND itemGuid = 0 AND FIND_IN_SET(spell, ?) = 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_AURAS_NOT_KEPT, "DELETE FROM character_aura WHERE guid = ? AND FIND_IN_SET(spell, ?) = 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_AURAS_FROM_COMBO, "INSERT INTO character_aura (guid, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, "
        "base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, "
        "base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11) "
        "SELECT guid, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, "
        "amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, "
        "base_amount10, base_amount11 FROM mw_character_combo_aura WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ? AND FIND_IN_SET(spell, ?) = 0 "
        "ON DUPLICATE KEY UPDATE remainTime = character_aura.remainTime", CONNECTION_ASYNC);
    // MergedWorlds equipment per class (stage 8 chunk 8.1; MWDevNotes research 12 sections 3.2, 5.1 to 5.4).  A class's items are character_world_item
    // kind 1 rows keyed by the class (world, set_key = class key, slot = group) while they are not in a stock slot; the stock slots hold the active
    // items as ever.  The choice of each group is per pair (mw_character_combo_equip_choice, p_* and s_* as the engine's combination; slot = group,
    // choice 0 none, 1 Primary, 2 Secondary, 3 Bonus).  mw_character_combo_inventory is the INBOX: rows the legacy import writes, emptied into class
    // sets.  Every write that moves an item is a plain INSERT and a DELETE (never REPLACE, never INSERT IGNORE), so a conflict fails the whole
    // transaction rather than losing or doubling an item
    PrepareStatement(CHAR_SEL_MW_EQUIP_CHOICES, "SELECT p_world, p_key, s_world, s_key, slot, choice, own_choice FROM mw_character_combo_equip_choice WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_EQUIP_CHOICES_OF_PAIR, "SELECT slot, IF(own_choice = 255, choice, own_choice) FROM mw_character_combo_equip_choice WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_SYNCH);
    PrepareStatement(CHAR_DEL_MW_EQUIP_CHOICES_OF_PAIR, "DELETE FROM mw_character_combo_equip_choice WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_EQUIP_CHOICE, "INSERT INTO mw_character_combo_equip_choice (guid, p_world, p_key, s_world, s_key, slot, choice, own_choice) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_EQUIP_CHOICES, "DELETE FROM mw_character_combo_equip_choice WHERE guid = ?", CONNECTION_ASYNC);
    // The first 15 columns are CHAR_SEL_CHARACTER_INVENTORY's, for Player::_LoadItem (11: the class's world, 12: the group, 15: the class key)
    PrepareStatement(CHAR_SEL_MW_CLASS_EQUIP_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "world, slot, item, itemEntry, set_key FROM character_world_item cwi JOIN item_instance ii ON cwi.item = ii.guid "
        "WHERE cwi.guid = ? AND cwi.kind = 1 AND ii.owner_guid = cwi.guid ORDER BY world, set_key, slot", CONNECTION_ASYNC);
    // The inbox with the item columns (11: p_world, 12: the slot, 15 to 17: p_key, s_world, s_key)
    PrepareStatement(CHAR_SEL_MW_EQUIP_INBOX_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "combo.p_world, combo.slot, combo.item, ii.itemEntry, combo.p_key, combo.s_world, combo.s_key FROM mw_character_combo_inventory combo JOIN item_instance ii ON ii.guid = combo.item "
        "WHERE combo.guid = ? AND ii.owner_guid = combo.guid ORDER BY combo.item", CONNECTION_BOTH);
    // A class's kind 1 rows, each with where else its item is (the switch's read before anything changes, TODO T63 point 4): its owner and entry
    // (null: no such item), then the character whose slots or bags hold it, a mail's receiver, an inbox row's character, the account bank, the
    // guild bank and an auction (each null where it is not; unsigned 64-bit)
    PrepareStatement(CHAR_SEL_MW_CLASS_EQUIP_CHECK, "SELECT cwi.slot, cwi.item, CAST(ii.owner_guid AS UNSIGNED), CAST(ii.itemEntry AS UNSIGNED), "
        "CAST((SELECT MIN(guid) FROM character_inventory WHERE item = cwi.item) AS UNSIGNED), CAST((SELECT MIN(receiver) FROM mail_items WHERE item_guid = cwi.item) AS UNSIGNED), "
        "CAST((SELECT MIN(guid) FROM mw_character_combo_inventory WHERE item = cwi.item) AS UNSIGNED), CAST((SELECT MIN(account) FROM account_bank_item WHERE item = cwi.item) AS UNSIGNED), "
        "CAST((SELECT MIN(guildid) FROM guild_bank_item WHERE item_guid = cwi.item) AS UNSIGNED), CAST((SELECT MIN(id) FROM auctionhouse WHERE itemguid = cwi.item) AS UNSIGNED), "
        // Stage 9 chunk 9.1: last, a class's carried inventory (mw_character_inventory) holding it
        "CAST((SELECT MIN(guid) FROM mw_character_inventory WHERE item = cwi.item) AS UNSIGNED) "
        "FROM character_world_item cwi LEFT JOIN item_instance ii ON ii.guid = cwi.item WHERE cwi.guid = ? AND cwi.kind = 1 AND cwi.world = ? AND cwi.set_key = ? ORDER BY cwi.slot", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MW_CLASS_EQUIP_KEYS, "SELECT world, set_key, slot, item FROM character_world_item WHERE guid = ? AND kind = 1", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MW_CLASS_EQUIP_COUNTS, "SELECT world, set_key, COUNT(*) FROM character_world_item WHERE guid = ? AND kind = 1 GROUP BY world, set_key ORDER BY world, set_key", CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MW_EQUIP_INBOX_COUNT, "SELECT COUNT(*) FROM mw_character_combo_inventory WHERE guid = ?", CONNECTION_SYNCH);
    // The switch's transaction 2: a live worn row parked to its owner (bound: world, class key, guid, slot), the live row deleted (guid, slot); a
    // class's row put live (guid, world, class key, slot) and its row deleted (the same)
    PrepareStatement(CHAR_INS_MW_CLASS_EQUIP_FROM_LIVE, "INSERT INTO character_world_item (guid, kind, world, set_key, slot, item) SELECT guid, 1, ?, ?, slot, item FROM character_inventory "
        "WHERE guid = ? AND bag = 0 AND slot = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_WORN_ITEM, "DELETE FROM character_inventory WHERE guid = ? AND bag = 0 AND slot = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_WORN_FROM_CLASS_EQUIP, "INSERT INTO character_inventory (guid, bag, slot, item) SELECT guid, 0, slot, item FROM character_world_item "
        "WHERE guid = ? AND kind = 1 AND world = ? AND set_key = ? AND slot = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_EQUIP_ROW, "DELETE FROM character_world_item WHERE guid = ? AND kind = 1 AND world = ? AND set_key = ? AND slot = ?", CONNECTION_ASYNC);
    // The placement (login, the switch's reload, .mwequip distribute): plain inserts
    PrepareStatement(CHAR_INS_MW_CLASS_EQUIP_ITEM, "INSERT INTO character_world_item (guid, kind, world, set_key, slot, item) VALUES (?, 1, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // Stage 8 chunk 8.6, the dormant mail (Player::MailClassEquipment).  One class's kind 1 rows with the item columns (the first 11 are Item::LoadFromDB's;
    // 11: the group, 12: the item, 13: its entry; bound: guid, world, class key).  Then, in the mail's transaction, per item: into the mail only from the
    // class's own row (an INSERT ... SELECT, so an item whose row is not there is not mailed: never doubled), and that one row out (bound: mail id, the
    // mail's receiver, then guid, world, class key, item; the delete: guid, world, class key, item); last the choice rows of every pair the class is in
    // (guid, world, key, world, key).  Stage 8 chunk 8.7 (the Adventurer restore mails some of a class's items to a game master): the receiver is bound,
    // and when it is another character the item's owner becomes it, only for an item now in that mail (bound: new owner, item, mail id, old owner)
    PrepareStatement(CHAR_SEL_MW_CLASS_EQUIP_ITEMS_OF_CLASS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "cwi.slot, cwi.item, ii.itemEntry FROM character_world_item cwi JOIN item_instance ii ON cwi.item = ii.guid "
        "WHERE cwi.guid = ? AND cwi.kind = 1 AND cwi.world = ? AND cwi.set_key = ? AND ii.owner_guid = cwi.guid ORDER BY cwi.slot", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_MW_MAIL_ITEM_FROM_CLASS_EQUIP, "INSERT INTO mail_items (mail_id, item_guid, receiver) SELECT ?, item, ? FROM character_world_item "
        "WHERE guid = ? AND kind = 1 AND world = ? AND set_key = ? AND item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_EQUIP_ITEM_OF_CLASS, "DELETE FROM character_world_item WHERE guid = ? AND kind = 1 AND world = ? AND set_key = ? AND item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_EQUIP_CHOICES_OF_CLASS, "DELETE FROM mw_character_combo_equip_choice WHERE guid = ? AND ((p_world = ? AND p_key = ?) OR (s_world = ? AND s_key = ?))",
        CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_MAILED_CLASS_ITEM_OWNER, "UPDATE item_instance ii JOIN mail_items mi ON mi.item_guid = ii.guid SET ii.owner_guid = ? "
        "WHERE ii.guid = ? AND mi.mail_id = ? AND ii.owner_guid = ?", CONNECTION_ASYNC);
    // Stage 8 chunk 8.7: a held class's own level set while it is in no class slot (Player::SetHeldClassLevel; the saves write only the active classes'
    // rows).  Its peak level keeps the highest it had (W1: a class never loses a spell because its own level went down); no experience in the new level.
    // MySQL evaluates SET left to right, so the peak takes the old level and the new one (bound: level, level, guid, world, class key)
    PrepareStatement(CHAR_UPD_MW_CHARACTER_CLASS_HELD_LEVEL, "UPDATE mw_character_class SET peak_level = GREATEST(peak_level, level, ?), level = ?, xp = 0 "
        "WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    // Stage 10 chunk 10.3: a record whose world's module owns its progress (Player::SetClassProgress, written by _SaveClassSet or into the module's
    // transaction): only the class, its level and experience, its marks and its peak level; a row made here has every other column at its default
    // (the character's health, powers and talent columns are never put on such a record).  Bound: guid, world, class key, class id, level, xp, flags,
    // created_at, peak level
    PrepareStatement(CHAR_UPS_MW_CHARACTER_CLASS_PROGRESS, "INSERT INTO mw_character_class (guid, world, class_key, class_id, level, xp, flags, created_at, peak_level) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE class_id = VALUES(class_id), level = VALUES(level), xp = VALUES(xp), flags = flags | VALUES(flags), "
        "peak_level = GREATEST(peak_level, VALUES(peak_level))", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_INVENTORY_ITEM, "INSERT INTO character_inventory (guid, bag, slot, item) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_EQUIP_INBOX_ITEM, "DELETE FROM mw_character_combo_inventory WHERE guid = ? AND item = ?", CONNECTION_ASYNC);
    // Stage 3a-3: the legacy import (a class's pre-rewrite profile, read by its world handler, written by the engine in its transaction 2).  The
    // rows a combination has in the combination tables (no Secondary's import mark stands in for a class's state there)
    PrepareStatement(CHAR_SEL_MW_COMBO_ROW_COUNT, "SELECT CAST("
        "(SELECT COUNT(*) FROM mw_character_combo_action WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_combo_aura WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?) + "
        "(SELECT COUNT(*) FROM mw_character_combo_inventory WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?) AS UNSIGNED)", CONNECTION_SYNCH);
    // MW-DEV 18.27 old profiles: the places of the combination's inbox that are taken (a row a load could not empty), so an import's item goes beside it
    PrepareStatement(CHAR_SEL_MW_COMBO_INVENTORY_SLOTS, "SELECT slot FROM mw_character_combo_inventory WHERE guid = ? AND p_world = ? AND p_key = ? AND s_world = ? AND s_key = ?", CONNECTION_SYNCH);
    // Where an item is, for an import's worn item row (the item bound nine times): its item_instance owner and entry (null: no such item), then
    // the character whose slots or bags hold it, the character whose world container holds it, the character a combination row of it belongs
    // to, the receiver of a mail holding it, the account bank, the guild bank and the auction holding it (each null where it is not; all
    // unsigned 64-bit)
    PrepareStatement(CHAR_SEL_MW_IMPORT_ITEM_CHECK, "SELECT "
        "CAST((SELECT owner_guid FROM item_instance WHERE guid = ?) AS UNSIGNED), CAST((SELECT itemEntry FROM item_instance WHERE guid = ?) AS UNSIGNED), "
        "CAST((SELECT MIN(guid) FROM character_inventory WHERE item = ?) AS UNSIGNED), CAST((SELECT MIN(guid) FROM character_world_item WHERE item = ?) AS UNSIGNED), "
        "CAST((SELECT MIN(guid) FROM mw_character_combo_inventory WHERE item = ?) AS UNSIGNED), CAST((SELECT MIN(receiver) FROM mail_items WHERE item_guid = ?) AS UNSIGNED), "
        "CAST((SELECT MIN(account) FROM account_bank_item WHERE item = ?) AS UNSIGNED), CAST((SELECT MIN(guildid) FROM guild_bank_item WHERE item_guid = ?) AS UNSIGNED), "
        "CAST((SELECT MIN(id) FROM auctionhouse WHERE itemguid = ?) AS UNSIGNED), "
        // Stage 9 chunk 9.1: last (the item bound a tenth time), the character a class's carried inventory (mw_character_inventory) holding it belongs to
        "CAST((SELECT MIN(guid) FROM mw_character_inventory WHERE item = ?) AS UNSIGNED)", CONNECTION_SYNCH);
    PrepareStatement(CHAR_UPD_MW_CHARACTER_CLASS_IMPORT_LEVEL, "UPDATE mw_character_class SET level = ?, xp = ? WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    // MW-DEV 18.27 old profiles: a class that was the Bonus has rows parked from that time (MWClassRecordState::CanStillImport), so a spell or skill both name is
    // joined, as the restore joins two copies.  The combination's are plain inserts: its bars and auras are brought over only when it has no row, and an item
    // goes to a free place, so a conflict fails the switch
    PrepareStatement(CHAR_INS_MW_CLASS_SPELL, "INSERT INTO mw_character_class_spell (guid, world, class_key, spell, specMask) VALUES (?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE specMask = mw_character_class_spell.specMask | VALUES(specMask)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_SKILL, "INSERT INTO mw_character_class_skill (guid, world, class_key, skill, value, max) VALUES (?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE value = GREATEST(mw_character_class_skill.value, VALUES(value)), max = GREATEST(mw_character_class_skill.max, VALUES(max))", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_COMBO_ACTION, "INSERT INTO mw_character_combo_action (guid, p_world, p_key, s_world, s_key, spec, button, action, type) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_COMBO_AURA, "INSERT INTO mw_character_combo_aura (guid, p_world, p_key, s_world, s_key, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, "
        "amount0, amount1, amount2, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, "
        "base_amount0, base_amount1, base_amount2, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11, "
        "maxDuration, remainTime, remainCharges) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_COMBO_INVENTORY_ITEM, "INSERT INTO mw_character_combo_inventory (guid, p_world, p_key, s_world, s_key, slot, item) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // MergedWorlds powers, step P7 (mw_character_power): a stock power's value parked while no active class uses the power.  Read at login with the
    // class set, written only in the class switch engine's transaction 2.  The restore writes one parked value back into its characters.powerN
    // column (bound: the power index and its value for each of the seven columns, then guid), so the switch's reload puts it back as a login would
    PrepareStatement(CHAR_SEL_MW_CHARACTER_POWERS, "SELECT power, value FROM mw_character_power WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_CHARACTER_POWER, "REPLACE INTO mw_character_power (guid, power, value) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_POWER, "DELETE FROM mw_character_power WHERE guid = ? AND power = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_POWERS, "DELETE FROM mw_character_power WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_CHARACTER_POWER_RESTORE, "UPDATE characters SET power1 = IF(? = 0, ?, power1), power2 = IF(? = 1, ?, power2), power3 = IF(? = 2, ?, power3), "
        "power4 = IF(? = 3, ?, power4), power5 = IF(? = 4, ?, power5), power6 = IF(? = 5, ?, power6), power7 = IF(? = 6, ?, power7) WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 4 (chunk 4.2): a Primary WoW class change.  With one WoW class active every row of these live tables is the Primary's, so the whole
    // table is parked under the outgoing Primary (its old parked rows deleted first) and the incoming Primary's parked rows put back with plain
    // inserts (the live table was emptied just before, so a conflict fails the switch).  Binds: _OF_CLASS and _FROM_CLASS (guid, world, key);
    // _FROM_LIVE (world, key, guid); _LIVE_ (guid).  The column lists are the live tables' (checked equal with SHOW CREATE TABLE, 2026-12-02).
    // Stage 5 (chunk 5.3, D53): talents are no longer moved whole: every WoW class leaving any slot parks its own talent rows one by one (the tab's
    // class, from memory, which transaction 1 has just saved) and every WoW class entering one puts its parked rows back, so a kept class's
    // talents never move.  Binds: CHAR_INS_MW_CLASS_TALENT_FROM_LIVE (world, key, guid, spell); CHAR_DEL_MW_LIVE_TALENT (guid, spell)
    // Stage 6 (chunk 6.4a, research 11a sections 1.2 to 1.5, risk 1): a class has more than one build (its own, and a Secondary version under each
    // Primary it sat beside), so every statement that parks, restores or deletes parked talent rows names the BUILD: (world, class_key) and
    // (under_world, under_key), 255, 0 for the class's own build.  A statement that named the class alone would put every build live (a key
    // conflict) or delete every parked build of the class.  Nothing deletes parked rows before parking: rows already parked under the key being
    // parked are refused by the engine and the flip before their transaction (a read), and a plain insert fails the transaction on a duplicate.
    // Binds: _OF_BUILD and _FROM_BUILD (guid, world, key, under world, under key); CHAR_INS_MW_BUILD_TALENT_FROM_LIVE (world, key, under world,
    // under key, guid, spell)
    PrepareStatement(CHAR_DEL_MW_CLASS_TALENTS_OF_BUILD, "DELETE FROM mw_character_class_talent WHERE guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_BUILD_TALENT_FROM_LIVE, "INSERT INTO mw_character_class_talent (guid, world, class_key, under_world, under_key, spell, specMask) "
        "SELECT guid, ?, ?, ?, ?, spell, specMask FROM character_talent WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_TALENT, "DELETE FROM character_talent WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_TALENTS_FROM_BUILD, "INSERT INTO character_talent (guid, spell, specMask) SELECT guid, spell, specMask FROM mw_character_class_talent "
        "WHERE guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ?", CONNECTION_ASYNC);
    // Stage 6 (chunk 6.4a, research 11a section 6.1): glyph pages carry the same key, and a Primary change moves the class's OWN page only (255, 0):
    // unfiltered, a class becoming the Primary would take or delete every Secondary page of it.  Chunk 6.4c reads and writes the other pages
    PrepareStatement(CHAR_DEL_MW_CLASS_GLYPHS_OF_CLASS, "DELETE FROM mw_character_class_glyphs WHERE guid = ? AND world = ? AND class_key = ? AND under_world = 255 AND under_key = 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_GLYPHS_FROM_LIVE, "INSERT INTO mw_character_class_glyphs (guid, world, class_key, under_world, under_key, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6) "
        "SELECT guid, ?, ?, 255, 0, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 FROM character_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_GLYPHS, "DELETE FROM character_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_GLYPHS_FROM_CLASS, "INSERT INTO character_glyphs (guid, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6) "
        "SELECT guid, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 FROM mw_character_class_glyphs WHERE guid = ? AND world = ? AND class_key = ? AND under_world = 255 AND under_key = 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_QUESTS_OF_CLASS, "DELETE FROM mw_character_class_queststatus WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_QUESTS_FROM_LIVE, "INSERT INTO mw_character_class_queststatus (guid, world, class_key, quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, "
        "itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount) SELECT guid, ?, ?, quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, "
        "itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount FROM character_queststatus WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_QUESTS, "DELETE FROM character_queststatus WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_QUESTS_FROM_CLASS, "INSERT INTO character_queststatus (guid, quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, "
        "itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount) SELECT guid, quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, "
        "itemcount1, itemcount2, itemcount3, itemcount4, itemcount5, itemcount6, playercount FROM mw_character_class_queststatus WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_QUESTS_REWARDED_OF_CLASS, "DELETE FROM mw_character_class_queststatus_rewarded WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_QUESTS_REWARDED_FROM_LIVE, "INSERT INTO mw_character_class_queststatus_rewarded (guid, world, class_key, quest, active) "
        "SELECT guid, ?, ?, quest, active FROM character_queststatus_rewarded WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_LIVE_QUESTS_REWARDED, "DELETE FROM character_queststatus_rewarded WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_LIVE_QUESTS_REWARDED_FROM_CLASS, "INSERT INTO character_queststatus_rewarded (guid, quest, active) "
        "SELECT guid, quest, active FROM mw_character_class_queststatus_rewarded WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    // The statement that changes the class: the class column and the new Primary's record's level, experience, rest, time at level, talent reset
    // cost and time and active spec (held to the character's spec count, which stays the character's, D19).  Health, powers and the spec count are
    // not written (D19, D20).  Binds: world, class_key, class, guid.  Last in transaction 2, with every row it goes with
    PrepareStatement(CHAR_UPD_MW_CHARACTER_PRIMARY_FROM_RECORD, "UPDATE characters c INNER JOIN mw_character_class r ON r.guid = c.guid AND r.world = ? AND r.class_key = ? "
        "SET c.class = ?, c.level = r.level, c.xp = r.xp, c.leveltime = r.leveltime, c.rest_bonus = r.rest_bonus, c.resettalents_cost = r.resettalents_cost, "
        "c.resettalents_time = r.resettalents_time, c.activeTalentGroup = IF(r.activeTalentGroup < c.talentGroupsCount, r.activeTalentGroup, 0) WHERE c.guid = ?", CONNECTION_ASYNC);

    // MergedWorlds class system (stage 4 chunk 4.5, DESIGN.md B.0 ruling 5): pets leave and return with the class that owns them.  A parked pet has
    // owner 0 and mw_owner the character, so every stock read by owner passes it by.  Rows are only ever updated, never deleted, by a switch
    // Every pet of the character, live or parked, as transaction 1 left them.  Binds: guid, guid
    PrepareStatement(CHAR_SEL_MW_SWITCH_PETS, "SELECT id, owner, slot, PetType, CreatedBySpell, mw_world, mw_class_key, entry FROM character_pet WHERE owner = ? OR (owner = 0 AND mw_owner = ?)", CONNECTION_SYNCH);
    // A live pet with no class yet takes the one the switch worked out.  Binds: world, class_key, id, guid
    PrepareStatement(CHAR_UPD_MW_PET_STAMP, "UPDATE character_pet SET mw_world = ?, mw_class_key = ?, mw_owner = owner WHERE id = ? AND owner = ? AND mw_world = 255", CONNECTION_ASYNC);
    // A class's live pets are parked.  Binds: guid, world, class_key
    PrepareStatement(CHAR_UPD_MW_PETS_PARK, "UPDATE character_pet SET mw_owner = owner, owner = 0 WHERE owner = ? AND mw_world = ? AND mw_class_key = ?", CONNECTION_ASYNC);
    // A parked pet takes another place before it comes back (one current pet, one pet per stable slot).  Binds: slot, id, guid
    PrepareStatement(CHAR_UPD_MW_PARKED_PET_SLOT, "UPDATE character_pet SET slot = ? WHERE id = ? AND owner = 0 AND mw_owner = ?", CONNECTION_ASYNC);
    // A class's parked pets come back.  Binds: guid, world, class_key
    PrepareStatement(CHAR_UPD_MW_PETS_RESTORE, "UPDATE character_pet SET owner = mw_owner WHERE mw_owner = ? AND owner = 0 AND mw_world = ? AND mw_class_key = ?", CONNECTION_ASYNC);

    // MergedWorlds class system, stage 6 (chunk 6.4a, MWDevNotes research 11a sections 1 and 2): talent builds.  Read at login and in the class switch's
    // reload (the login holder); the parked rows also as a blocking read by the class switch engine and the toggle flip, before their transaction (the
    // fail-safe: rows already under a key about to be parked into refuse the change).  Binds: guid
    PrepareStatement(CHAR_SEL_MW_CLASS_BUILDS, "SELECT world, class_key, under_world, under_key, talent_version, glyph_version FROM mw_character_class_build WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_CLASS_TALENTS_PARKED, "SELECT world, class_key, under_world, under_key, spell, specMask FROM mw_character_class_talent WHERE guid = ? "
        "ORDER BY world, class_key, under_world, under_key, spell", CONNECTION_BOTH);
    PrepareStatement(CHAR_SEL_MW_CLASS_PICKS, "SELECT world, class_key, under_world, under_key, spec, seq, kind, entry, `rank`, level_taken, level2_taken, taken_at FROM mw_character_class_pick "
        "WHERE guid = ? ORDER BY world, class_key, under_world, under_key, spec, seq", CONNECTION_ASYNC);
    // A class's own glyph page has a glyph (a new pair's first glyph state, research 11a 1.3; the class switch engine, before its transaction).
    // Binds: guid, world, key
    PrepareStatement(CHAR_SEL_MW_CLASS_OWN_GLYPHS_COUNT, "SELECT COUNT(*) FROM mw_character_class_glyphs WHERE guid = ? AND world = ? AND class_key = ? AND under_world = 255 AND under_key = 0 "
        "AND (glyph1 <> 0 OR glyph2 <> 0 OR glyph3 <> 0 OR glyph4 <> 0 OR glyph5 <> 0 OR glyph6 <> 0)", CONNECTION_SYNCH);
    // A pair's first state, made in the class switch's transaction 2 (a plain insert: the engine made sure there is none).  Binds: guid, world, key,
    // under world, under key, talent version, glyph version
    PrepareStatement(CHAR_INS_MW_CLASS_BUILD, "INSERT INTO mw_character_class_build (guid, world, class_key, under_world, under_key, talent_version, glyph_version) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // A talent toggle flip, last in the flip's transaction (a pair with no row yet, from before 6.4a, gets one).  Binds: guid, world, key, under
    // world, under key, talent version
    PrepareStatement(CHAR_UPS_MW_CLASS_BUILD_TALENT_VERSION, "INSERT INTO mw_character_class_build (guid, world, class_key, under_world, under_key, talent_version, glyph_version) VALUES (?, ?, ?, ?, ?, ?, 0) "
        "ON DUPLICATE KEY UPDATE talent_version = VALUES(talent_version)", CONNECTION_ASYNC);
    // Stage 6 chunk 6.4c (research 11a section 6.1): every glyph page at rest of a character, read at login and in the class switch's reload (the
    // login holder; the WoW Secondary's two pages are kept from it).  Binds: guid
    PrepareStatement(CHAR_SEL_MW_CLASS_GLYPH_PAGES, "SELECT world, class_key, under_world, under_key, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6 "
        "FROM mw_character_class_glyphs WHERE guid = ?", CONNECTION_ASYNC);
    // The WoW Secondary's Secondary page (never its own page) written to its own key, in the character's save transaction or the glyph flip's: its
    // rows deleted, then one row per spec (none when the page is empty).  Binds: guid, world, key, under world, under key; the insert also talent
    // group and the six glyphs
    PrepareStatement(CHAR_DEL_MW_CLASS_GLYPHS_OF_BUILD, "DELETE FROM mw_character_class_glyphs WHERE guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CLASS_GLYPHS_OF_BUILD, "INSERT INTO mw_character_class_glyphs (guid, world, class_key, under_world, under_key, talentGroup, glyph1, glyph2, glyph3, glyph4, glyph5, glyph6) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // A glyph toggle flip, last in the flip's transaction (a pair with no row yet, from before 6.4a, gets one, its talent toggle 0: what no row
    // means).  Binds: guid, world, key, under world, under key, glyph version
    PrepareStatement(CHAR_UPS_MW_CLASS_BUILD_GLYPH_VERSION, "INSERT INTO mw_character_class_build (guid, world, class_key, under_world, under_key, talent_version, glyph_version) VALUES (?, ?, ?, ?, ?, 0, ?) "
        "ON DUPLICATE KEY UPDATE glyph_version = VALUES(glyph_version)", CONNECTION_ASYNC);
    // Stage 6 chunk 6.1 (research 11 section 3.3): the learned record.  Read at login (binds: guid); a row added in the character's save, kept as it is
    // if there (the save must never fail on it; binds: guid, spell, learned at, source); one row or all of a character's deleted (an explicit unlearn
    // from chunk 6.2; character delete).  Nothing writes a row in chunk 6.1
    PrepareStatement(CHAR_SEL_MW_CHARACTER_LEARNED_SPELLS, "SELECT spell, learned_at, source FROM mw_character_learned_spell WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CHARACTER_LEARNED_SPELL, "INSERT IGNORE INTO mw_character_learned_spell (guid, spell, learned_at, source) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_LEARNED_SPELL, "DELETE FROM mw_character_learned_spell WHERE guid = ? AND spell = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_LEARNED_SPELLS, "DELETE FROM mw_character_learned_spell WHERE guid = ?", CONNECTION_ASYNC);
    // Stage 6 chunk 6.2 (research 11 section 3.7): the take-over at the first login with chunk 6.2.  Every parked spell row of the character, read with
    // the login (binds: guid), and one parked row deleted in the take-over's transaction (binds: guid, world, class key, spell)
    PrepareStatement(CHAR_SEL_MW_CLASS_SPELLS_PARKED, "SELECT world, class_key, spell FROM mw_character_class_spell WHERE guid = ? ORDER BY world, class_key, spell", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_SPELL, "DELETE FROM mw_character_class_spell WHERE guid = ? AND world = ? AND class_key = ? AND spell = ?", CONNECTION_ASYNC);
    // Stage 6 chunk 6.5b (D221): the greatest value each skill line has in any class's parked row (binds: guid; the login's holder and the switch's).  The
    // switch's raise (binds: guid, the trained lines as a comma list, guid): a live row of such a line below its greatest parked value takes that value
    // (only ever upwards; the maximum is the level's business and is set at the reload).  Never a delete, never a lower value
    PrepareStatement(CHAR_SEL_MW_CLASS_SKILLS_BEST, "SELECT skill, CAST(MAX(value) AS UNSIGNED) FROM mw_character_class_skill WHERE guid = ? GROUP BY skill", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_LIVE_SKILLS_TO_PARKED_BEST, "UPDATE character_skills cs JOIN (SELECT skill, MAX(value) AS best FROM mw_character_class_skill WHERE guid = ? AND FIND_IN_SET(skill, ?) <> 0 "
        "GROUP BY skill) parked ON parked.skill = cs.skill SET cs.value = parked.best WHERE cs.guid = ? AND cs.value < parked.best", CONNECTION_ASYNC);
    // Stage 6 chunk 6.5b (D222): the live auras of the Primary's penalties (MW.ClassSwitch.PrimaryKeptAuras) parked with the outgoing Primary alone (binds: p_world,
    // p_key, s_world 255, s_key MW_COMBO_PRIMARY_ALONE_KEY, guid, the list).  A row of the same aura already there (none is expected: the Primary's rows are
    // given back and deleted when it comes back) takes the live one's values, so the switch never fails on it and the newest state wins.  The restore is
    // CHAR_INS_MW_LIVE_AURAS_FROM_COMBO bound with the same key, then CHAR_DEL_MW_COMBO_AURAS_OF_COMBO
    PrepareStatement(CHAR_INS_MW_PRIMARY_AURAS_FROM_LIVE, "INSERT INTO mw_character_combo_aura (guid, p_world, p_key, s_world, s_key, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, "
        "amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, "
        "base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, base_amount9, base_amount10, base_amount11) "
        "SELECT guid, ?, ?, ?, ?, casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2, maxDuration, remainTime, "
        "remainCharges, amount3, amount4, amount5, amount6, amount7, amount8, amount9, amount10, amount11, base_amount3, base_amount4, base_amount5, base_amount6, base_amount7, base_amount8, "
        "base_amount9, base_amount10, base_amount11 FROM character_aura WHERE guid = ? AND itemGuid = 0 AND FIND_IN_SET(spell, ?) <> 0 "
        "ON DUPLICATE KEY UPDATE recalculateMask = VALUES(recalculateMask), stackCount = VALUES(stackCount), maxDuration = VALUES(maxDuration), remainTime = VALUES(remainTime), "
        "remainCharges = VALUES(remainCharges)", CONNECTION_ASYNC);
    // Pick rows: written with the talents, deleted per build and spec.  A build's sequence numbers only rise, so a row is new; it is still written
    // as an upsert, because it rides in the character's save transaction, which must never fail on a pick row (the talents and everything else
    // would not be saved).  Binds: guid, world, key, under world, under key, spec, seq, kind, entry, rank, level taken, level 2 taken, taken at; the
    // delete: guid, world, key, under world, under key, spec
    PrepareStatement(CHAR_INS_MW_CLASS_PICK, "INSERT INTO mw_character_class_pick (guid, world, class_key, under_world, under_key, spec, seq, kind, entry, `rank`, level_taken, level2_taken, taken_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE kind = VALUES(kind), entry = VALUES(entry), `rank` = VALUES(`rank`), level_taken = VALUES(level_taken), "
        "level2_taken = VALUES(level2_taken), taken_at = VALUES(taken_at)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_PICKS_OF_BUILD_SPEC, "DELETE FROM mw_character_class_pick WHERE guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ? AND spec = ?", CONNECTION_ASYNC);
    // A reset of a parked build (research 11a section 5.2: the Secondary version that is not in use is cleared where it rests): the spec bits asked
    // are taken out of each row of the build, a row left with no spec is deleted.  Binds: the spec bits, guid, world, key, under world, under key,
    // the spec bits (the delete: rows with no other bit; the update: the rows that have other bits)
    PrepareStatement(CHAR_DEL_MW_CLASS_TALENTS_OF_BUILD_SPEC, "DELETE FROM mw_character_class_talent WHERE (specMask & ~?) = 0 AND guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ? "
        "AND (specMask & ?) <> 0", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_CLASS_TALENTS_OF_BUILD_SPEC, "UPDATE mw_character_class_talent SET specMask = specMask & ~? WHERE guid = ? AND world = ? AND class_key = ? AND under_world = ? AND under_key = ? "
        "AND (specMask & ?) <> 0", CONNECTION_ASYNC);
    // Stage 9 chunk 9.1 (MWDevNotes research 13 sections 3.3 and 3.5): a class's carried inventory is mw_character_inventory rows keyed by the class
    // (world, class_key) with the item's home place inside that inventory (bag 0 and slot 19 to 38, or the bag's item guid and the place in it).  The
    // Shared inventory stays in character_inventory.  The first 15 columns are CHAR_SEL_CHARACTER_INVENTORY's, for Player::_LoadItem (11: bag, 12: slot,
    // 13: item, 14: entry; then 15: world, 16: class key), every class's rows (the loader takes the active classes' and leaves the rest), ordered so a
    // bag's own row comes before its contents.  The write is a plain INSERT after the save has deleted every queued item's rows by item (never REPLACE,
    // never INSERT IGNORE: a conflict fails the save's transaction and nothing moves)
    PrepareStatement(CHAR_SEL_MW_CARRIED_ITEMS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "mci.bag, mci.slot, mci.item, itemEntry, mci.world, mci.class_key FROM mw_character_inventory mci JOIN item_instance ii ON mci.item = ii.guid WHERE mci.guid = ? "
        "ORDER BY mci.world, mci.class_key, mci.bag, mci.slot", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_CARRIED_ITEM, "INSERT INTO mw_character_inventory (guid, world, class_key, bag, slot, item) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM, "DELETE FROM mw_character_inventory WHERE item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CARRIED_ITEMS, "DELETE FROM mw_character_inventory WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_CARRIED_FACTION_CHANGE, "UPDATE item_instance ii, mw_character_inventory mci SET ii.itemEntry = ? WHERE ii.itemEntry = ? AND mci.guid = ? AND mci.item = ii.guid", CONNECTION_ASYNC);
    // The .mwinv check's read (bound: the character twice; every column unsigned 64-bit): every carried row of the character in either table, with its item's entry and owner
    // (null: no item_instance), whether the item is also in the other table, and for a content row whether its bag is a bag place row of the same
    // inventory.  0 table = character_inventory (the Shared inventory and every other stock place), 1 = mw_character_inventory
    PrepareStatement(CHAR_SEL_MW_CARRIED_ROWS_CHECK, "SELECT CAST(1 AS UNSIGNED), CAST(mci.world AS UNSIGNED), CAST(mci.class_key AS UNSIGNED), CAST(mci.bag AS UNSIGNED), "
        "CAST(mci.slot AS UNSIGNED), CAST(mci.item AS UNSIGNED), CAST(ii.itemEntry AS UNSIGNED), CAST(ii.owner_guid AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM character_inventory ci WHERE ci.item = mci.item) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_inventory b WHERE b.guid = mci.guid AND b.world = mci.world AND b.class_key = mci.class_key AND b.bag = 0 AND b.slot BETWEEN 19 AND 22 AND b.item = mci.bag) AS UNSIGNED) "
        "FROM mw_character_inventory mci LEFT JOIN item_instance ii ON ii.guid = mci.item WHERE mci.guid = ? "
        "UNION ALL SELECT CAST(0 AS UNSIGNED), CAST(0 AS UNSIGNED), CAST(0 AS UNSIGNED), CAST(ci.bag AS UNSIGNED), CAST(ci.slot AS UNSIGNED), CAST(ci.item AS UNSIGNED), "
        "CAST(ii.itemEntry AS UNSIGNED), CAST(ii.owner_guid AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_inventory m WHERE m.item = ci.item) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM character_inventory b WHERE b.guid = ci.guid AND b.bag = 0 AND b.item = ci.bag) AS UNSIGNED) "
        "FROM character_inventory ci LEFT JOIN item_instance ii ON ii.guid = ci.item WHERE ci.guid = ?", CONNECTION_SYNCH);
    // Stage 9 chunk 9.6 (research 13 section 7.3), the dormant mail with the bags (Player::PrepareClassEquipmentMail with
    // MWClassEquipmentMailSpec::withInventory).  The classes with carried inventory rows (bound: guid).  One class's rows (bound: guid, world, class key),
    // each with where else its item is, every column unsigned 64-bit: 0 bag, 1 slot, 2 item, 3 its owner and 4 its entry (null: no item_instance), then
    // the character whose stock rows hold it (character_inventory), whose world item rows hold it (character_world_item, any kind), a mail's receiver,
    // an inbox row's character, the account bank, the guild bank, an auction (each null where it is not), 12 the rows of character_inventory, 13 of the
    // character's account's bank and 14 of another class's carried inventory of the character that name this item as their bag (a bag of this class may
    // hold only this class's rows; one account's and one character's rows are read, by their indexes, never the whole tables), 15 for a row in a bag: the bag place rows (bag 0, slots 19 to 22) of the same class that are that bag
    PrepareStatement(CHAR_SEL_MW_CLASS_INV_COUNTS, "SELECT world, class_key, COUNT(*) FROM mw_character_inventory WHERE guid = ? GROUP BY world, class_key ORDER BY world, class_key",
        CONNECTION_SYNCH);
    PrepareStatement(CHAR_SEL_MW_CLASS_INV_CHECK, "SELECT CAST(mci.bag AS UNSIGNED), CAST(mci.slot AS UNSIGNED), CAST(mci.item AS UNSIGNED), CAST(ii.owner_guid AS UNSIGNED), "
        "CAST(ii.itemEntry AS UNSIGNED), "
        "CAST((SELECT MIN(guid) FROM character_inventory WHERE item = mci.item) AS UNSIGNED), CAST((SELECT MIN(guid) FROM character_world_item WHERE item = mci.item) AS UNSIGNED), "
        "CAST((SELECT MIN(receiver) FROM mail_items WHERE item_guid = mci.item) AS UNSIGNED), CAST((SELECT MIN(guid) FROM mw_character_combo_inventory WHERE item = mci.item) AS UNSIGNED), "
        "CAST((SELECT MIN(account) FROM account_bank_item WHERE item = mci.item) AS UNSIGNED), CAST((SELECT MIN(guildid) FROM guild_bank_item WHERE item_guid = mci.item) AS UNSIGNED), "
        "CAST((SELECT MIN(id) FROM auctionhouse WHERE itemguid = mci.item) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM character_inventory c WHERE c.guid = mci.guid AND c.bag = mci.item) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM account_bank_item a WHERE a.account = (SELECT ch.account FROM characters ch WHERE ch.guid = mci.guid) AND a.bag = mci.item) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_inventory o WHERE o.guid = mci.guid AND o.bag = mci.item AND (o.world <> mci.world OR o.class_key <> mci.class_key)) AS UNSIGNED), "
        "CAST((SELECT COUNT(*) FROM mw_character_inventory b WHERE b.guid = mci.guid AND b.world = mci.world AND b.class_key = mci.class_key AND b.bag = 0 AND b.slot BETWEEN 19 AND 22 "
        "AND b.item = mci.bag) AS UNSIGNED) "
        "FROM mw_character_inventory mci LEFT JOIN item_instance ii ON ii.guid = mci.item WHERE mci.guid = ? AND mci.world = ? AND mci.class_key = ? ORDER BY mci.bag, mci.slot, mci.item",
        CONNECTION_SYNCH);
    // The same rows with the item columns (the first 11 are Item::LoadFromDB's; 11 bag, 12 slot, 13 item, 14 entry; bound: guid, world, class key).  Then,
    // in the mail's transaction, per item: into the mail only from the class's own row (an INSERT ... SELECT, so an item whose row is not there is not
    // mailed: never doubled; bound: mail id, the mail's receiver, guid, world, class key, item), and that one row out (bound: guid, world, class key, item)
    PrepareStatement(CHAR_SEL_MW_CLASS_INV_ITEMS_OF_CLASS, "SELECT creatorGuid, giftCreatorGuid, count, duration, charges, flags, enchantments, randomPropertyId, durability, playedTime, text, "
        "mci.bag, mci.slot, mci.item, ii.itemEntry FROM mw_character_inventory mci JOIN item_instance ii ON mci.item = ii.guid "
        "WHERE mci.guid = ? AND mci.world = ? AND mci.class_key = ? AND ii.owner_guid = mci.guid ORDER BY mci.bag, mci.slot, mci.item", CONNECTION_SYNCH);
    PrepareStatement(CHAR_INS_MW_MAIL_ITEM_FROM_CLASS_INV, "INSERT INTO mail_items (mail_id, item_guid, receiver) SELECT ?, item, ? FROM mw_character_inventory "
        "WHERE guid = ? AND world = ? AND class_key = ? AND item = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CLASS_INV_ITEM_OF_CLASS, "DELETE FROM mw_character_inventory WHERE guid = ? AND world = ? AND class_key = ? AND item = ?", CONNECTION_ASYNC);
    // Chunk W2b (W2.4, Player::PrepareAdoptClassInventoryItems; scratch\sW2 PLAN.md section 3.1 step 4 as DESIGN-CHECK.md S3 amends it): the listed
    // items in ONE integer-only read, not one read per item.  Bound: MW_ADOPT_ITEM_READ_BATCH item guids, the unused places 0 (no item has guid 0).  One
    // row per item_instance row found (an item with no row is simply absent: "does not exist"): 0-10 the columns of Item::LoadFromDB, 11 guid,
    // 12 itemEntry, 13 owner_guid, then where else it is, each null where it is not (all unsigned 64-bit): 14 the character whose slots or bags hold it
    // (character_inventory), 15 whose world item rows hold it (character_world_item), 16 whose inbox holds it (mw_character_combo_inventory), 17 the
    // receiver of a mail holding it, 18 the account bank, 19 the guild bank, 20 the auction, 21 the character a class's carried inventory holding it
    // belongs to (mw_character_inventory): the places of CHAR_SEL_MW_IMPORT_ITEM_CHECK.  FORCE INDEX: primary key lookups only, never a scan
    {
        std::string inList;
        for (uint32 i = 0; i < MW_ADOPT_ITEM_READ_BATCH; ++i)
            inList += i ? ", ?" : "?";
        PrepareStatement(CHAR_SEL_MW_ADOPT_ITEM, "SELECT ii.creatorGuid, ii.giftCreatorGuid, ii.count, ii.duration, ii.charges, ii.flags, ii.enchantments, ii.randomPropertyId, "
            "ii.durability, ii.playedTime, ii.text, ii.guid, ii.itemEntry, ii.owner_guid, "
            "CAST((SELECT MIN(guid) FROM character_inventory WHERE item = ii.guid) AS UNSIGNED), CAST((SELECT MIN(guid) FROM character_world_item WHERE item = ii.guid) AS UNSIGNED), "
            "CAST((SELECT MIN(guid) FROM mw_character_combo_inventory WHERE item = ii.guid) AS UNSIGNED), CAST((SELECT MIN(receiver) FROM mail_items WHERE item_guid = ii.guid) AS UNSIGNED), "
            "CAST((SELECT MIN(account) FROM account_bank_item WHERE item = ii.guid) AS UNSIGNED), CAST((SELECT MIN(guildid) FROM guild_bank_item WHERE item_guid = ii.guid) AS UNSIGNED), "
            "CAST((SELECT MIN(id) FROM auctionhouse WHERE itemguid = ii.guid) AS UNSIGNED), CAST((SELECT MIN(guid) FROM mw_character_inventory WHERE item = ii.guid) AS UNSIGNED) "
            "FROM item_instance ii FORCE INDEX (PRIMARY) WHERE ii.guid IN (" + inList + ")", CONNECTION_SYNCH);
    }

    // MergedWorlds class system, stage 10 chunk 10.11 (research 15a section 3.1, research 15b section 2.3): the remembered class set of each place
    PrepareStatement(CHAR_SEL_MW_CHARACTER_WORLD_SETS, "SELECT world, plane, primary_world, primary_key, secondary_world, secondary_key FROM mw_character_world_set WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_CHARACTER_WORLD_SET, "REPLACE INTO mw_character_world_set (guid, world, plane, primary_world, primary_key, secondary_world, secondary_key, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_WORLD_SETS, "DELETE FROM mw_character_world_set WHERE guid = ?", CONNECTION_ASYNC);

    // MergedWorlds Meta Progression (research 30 R2 section 7.1, chunk 30-M2a)
    PrepareStatement(CHAR_SEL_MW_META, "SELECT seen_a_world, seen_a_key, seen_b_world, seen_b_key, seen_role, seen_secondary_role, astral_earned, test_points, grid_version, "
        "state_seq, last_apply_at, flags FROM mw_character_meta WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_META_COMBOS, "SELECT a_world, a_key, b_world, b_key, earned, active_spec, switched_at FROM mw_character_meta_combo WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_META_NODES, "SELECT a_world, a_key, b_world, b_key, spec, node, seq, taken_at FROM mw_character_meta_node WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_META_SOURCES, "SELECT source, points_paid, map, done_at FROM mw_character_meta_source WHERE guid = ?", CONNECTION_ASYNC);
    // T1290: a source is paid once and its row is never changed; the single delete is .mwmeta source <id> clear's
    PrepareStatement(CHAR_INS_MW_META_SOURCE, "INSERT IGNORE INTO mw_character_meta_source (guid, source, points_paid, map, done_at) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META_SOURCE, "DELETE FROM mw_character_meta_source WHERE guid = ? AND source = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_META, "REPLACE INTO mw_character_meta (guid, seen_a_world, seen_a_key, seen_b_world, seen_b_key, seen_role, seen_secondary_role, astral_earned, "
        "test_points, grid_version, state_seq, last_apply_at, flags) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // 30-M2a-2 (D2): earned is a high-water mark in SQL too (as peak_level): a stale or reordered write never lowers it.  The name stays REP.
    // VALUES(col) on purpose (deprecated since MySQL 8.0.20, still valid): the house pattern, and MariaDB has no row alias form
    PrepareStatement(CHAR_REP_MW_META_COMBO, "INSERT INTO mw_character_meta_combo (guid, a_world, a_key, b_world, b_key, earned, active_spec, switched_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE earned = GREATEST(earned, VALUES(earned)), active_spec = VALUES(active_spec), switched_at = VALUES(switched_at)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META_LAYOUT, "DELETE FROM mw_character_meta_node WHERE guid = ? AND a_world = ? AND a_key = ? AND b_world = ? AND b_key = ? AND spec = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_META_NODE, "INSERT INTO mw_character_meta_node (guid, a_world, a_key, b_world, b_key, spec, node, seq, taken_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META_NODES, "DELETE FROM mw_character_meta_node WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META, "DELETE FROM mw_character_meta WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META_COMBOS, "DELETE FROM mw_character_meta_combo WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_META_SOURCES, "DELETE FROM mw_character_meta_source WHERE guid = ?", CONNECTION_ASYNC);
    // 30-M2a-2 (D10): the immediate Meta write raises the live pair's stored peak_level (never lowers it; no row yet: nothing, the next save makes it)
    PrepareStatement(CHAR_UPD_MW_CHARACTER_CLASS_PEAK, "UPDATE mw_character_class SET peak_level = GREATEST(peak_level, ?) WHERE guid = ? AND world = ? AND class_key = ?", CONNECTION_ASYNC);
    // Stage 10 chunk 10.11's fix batch (N9): a row written only where the place has none (an existing row is never overwritten)
    PrepareStatement(CHAR_INS_MW_CHARACTER_WORLD_SET_KEEP, "INSERT IGNORE INTO mw_character_world_set (guid, world, plane, primary_world, primary_key, secondary_world, secondary_key, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);

    // MergedWorlds research 18 chunk 18.3 (R.6, as cut by R3.2): the identity of each world, its gender and flags (MWIdentityFlags)
    PrepareStatement(CHAR_SEL_MW_CHARACTER_IDENTITIES, "SELECT world, gender, flags FROM mw_character_identity WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_CHARACTER_IDENTITY, "REPLACE INTO mw_character_identity (guid, world, gender, flags) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_IDENTITIES, "DELETE FROM mw_character_identity WHERE guid = ?", CONNECTION_ASYNC);
    // MergedWorlds research 18 chunk 18.14 (R.7.2 D554/D555, R2.6 D604): the last position in each world (sub: Primal Earth's side) and the last world played
    PrepareStatement(CHAR_SEL_MW_CHARACTER_WORLD_POSITIONS, "SELECT world, sub, map, plane, position_x, position_y, position_z, orientation, zone, updated_at FROM mw_character_world_position WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_CHARACTER_WORLD_POSITION, "REPLACE INTO mw_character_world_position (guid, world, sub, map, plane, position_x, position_y, position_z, orientation, zone, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_CHARACTER_WORLD_POSITIONS, "DELETE FROM mw_character_world_position WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_UPD_MW_CHARACTER_LAST_WORLD, "UPDATE mw_character SET last_world = ? WHERE guid = ?", CONNECTION_ASYNC);

    // MW-DEV 66c (research 20 Revision 1 section 5; 66e design Rev 2 section 2): the four transmog tables, by character
    PrepareStatement(CHAR_SEL_MW_APPEARANCE_LEARNED, "SELECT item, learned_at, source FROM mw_character_appearance_learned WHERE guid = ?", CONNECTION_ASYNC);
    // MW-DEV 66c2 (O-328): a row already there keeps its learned_at and its source, except a source 8 (the account import), which the own learn's replaces
    PrepareStatement(CHAR_INS_MW_APPEARANCE_LEARNED, "INSERT IGNORE INTO mw_character_appearance_learned (guid, item, learned_at, source) VALUES (?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE source = IF(source = 8, VALUES(source), source)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_APPEARANCES_LEARNED, "DELETE FROM mw_character_appearance_learned WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_APPEARANCE_APPLIED, "SELECT world, slot, item, hidden FROM mw_character_appearance_applied WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_APPEARANCES_APPLIED, "DELETE FROM mw_character_appearance_applied WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_APPEARANCE_APPLIED, "REPLACE INTO mw_character_appearance_applied (guid, world, slot, item, hidden) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_APPEARANCE_APPLIED_SLOT, "DELETE FROM mw_character_appearance_applied WHERE guid = ? AND world = ? AND slot = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_OUTFITS, "SELECT world, outfit, name, icon FROM mw_character_outfit WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_OUTFITS, "DELETE FROM mw_character_outfit WHERE guid = ?", CONNECTION_ASYNC);
    // MW-DEV 67a (PLAN-67a68a Rev 1 section 2.2): the equipment sets (choices: position i = equipment group id i)
    PrepareStatement(CHAR_SEL_MW_EQUIP_SETS, "SELECT idx, name, icon, p_world, p_class, s_world, s_class, choices FROM mw_character_equip_set WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_EQUIP_SETS, "DELETE FROM mw_character_equip_set WHERE guid = ?", CONNECTION_ASYNC);
    // MW-DEV 68a (PLAN-67a68a Rev 2 section 3.5): the saved class pairs (names classes, not records)
    PrepareStatement(CHAR_SEL_MW_SAVED_PAIRS, "SELECT idx, name, p_world, p_class, s_world, s_class FROM mw_character_saved_pair WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_SAVED_PAIRS, "DELETE FROM mw_character_saved_pair WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_SAVED_PAIR, "INSERT INTO mw_character_saved_pair (guid, idx, name, p_world, p_class, s_world, s_class) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_EQUIP_SET, "INSERT INTO mw_character_equip_set (guid, idx, name, icon, p_world, p_class, s_world, s_class, choices) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // MergedWorlds 29-L T2 (research 29 sections 3.9 and 6): the Identity Apparition settings, one row per character or none (the world settings)
    PrepareStatement(CHAR_SEL_MW_APPARITION, "SELECT mode, entry_flare, exit_flare, scale_pct, opacity_pct FROM mw_character_apparition WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_REP_MW_APPARITION, "REPLACE INTO mw_character_apparition (guid, mode, entry_flare, exit_flare, scale_pct, opacity_pct) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_APPARITION, "DELETE FROM mw_character_apparition WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_OUTFIT_SLOTS, "SELECT world, outfit, slot, item, hidden FROM mw_character_outfit_slot WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_OUTFIT_SLOTS, "DELETE FROM mw_character_outfit_slot WHERE guid = ?", CONNECTION_ASYNC);
    // MW-DEV 66e-2 (PLAN-66e2 D4): the save's per-outfit rewrite (a changed or deleted (world, outfit): its rows go, then come back when it still exists)
    PrepareStatement(CHAR_DEL_MW_OUTFIT_ONE, "DELETE FROM mw_character_outfit WHERE guid = ? AND world = ? AND outfit = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_DEL_MW_OUTFIT_SLOTS_ONE, "DELETE FROM mw_character_outfit_slot WHERE guid = ? AND world = ? AND outfit = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_OUTFIT, "INSERT INTO mw_character_outfit (guid, world, outfit, name, icon) VALUES (?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_OUTFIT_SLOT, "INSERT INTO mw_character_outfit_slot (guid, world, outfit, slot, item, hidden) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    // D803, the first-login pass (one query, kind 0 or 1 in the first column): 0, the entry of every soulbound item the character owns wherever it is
    // (item_instance by owner: equipped, bags, bank, class and world containers, carried inventories, parked worn rows), neither loot-tradeable
    // (ITEM_FIELD_FLAG_BOP_TRADEABLE 0x100) nor refundable (ITEM_FIELD_FLAG_REFUNDABLE 0x1000); 1, every quest its parked classes have rewarded (any active)
    PrepareStatement(CHAR_SEL_MW_APPEARANCE_FIRST_LOGIN, "SELECT CAST(0 AS UNSIGNED), CAST(itemEntry AS UNSIGNED) FROM item_instance WHERE owner_guid = ? AND (flags & 1) <> 0 AND (flags & 4352) = 0 "
        "UNION SELECT CAST(1 AS UNSIGNED), CAST(quest AS UNSIGNED) FROM mw_character_class_queststatus_rewarded WHERE guid = ?", CONNECTION_ASYNC);
    // flags = (flags & keep) | add: one bit set or cleared without writing the class set (the 66c first-login marker, 0x80)
    PrepareStatement(CHAR_UPD_MW_CHARACTER_FLAG_BITS, "UPDATE mw_character SET flags = (flags & ?) | ? WHERE guid = ?", CONNECTION_ASYNC);

    // MW-DEV 18.15a (research 18 chunk 18.15, PLAN Rev 1 C2/C6; Handlers\MWCharEnum.cpp): the framed character list, every statement by account
    // and for the same characters as CHAR_SEL_ENUM (deleteInfos_Name IS NULL).  CHARACTER: the inputs of the map a plain login enters (characters.map,
    // a battleground's entry point, the transport, the flight, the homebind), last_world, the live pair, the ghost flag and the at-login services.
    // T903: the homebind's coordinates too, for MSG_MW_LOGIN_IDENTITY's reason 7 (the login's own homebind, MWWorldStart::OfflineLoginHints)
    PrepareStatement(CHAR_SEL_MW_ENUM_CHARACTER, "SELECT c.guid, c.map, c.zone, c.level, c.gender, c.playerFlags, c.at_login, c.transguid, c.taxi_path, "
        "m.primary_world, m.primary_key, m.secondary_world, m.secondary_key, m.last_world, ep.joinMapId, hb.mapId, hb.posX, hb.posY, hb.posZ "
        "FROM characters AS c LEFT JOIN mw_character AS m ON m.guid = c.guid LEFT JOIN character_entry_point AS ep ON ep.guid = c.guid "
        "LEFT JOIN character_homebind AS hb ON hb.guid = c.guid WHERE c.account = ? AND c.deleteInfos_Name IS NULL", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_ENUM_IDENTITY, "SELECT c.guid, i.world, i.gender, i.flags "
        "FROM mw_character_identity AS i JOIN characters AS c ON c.guid = i.guid WHERE c.account = ? AND c.deleteInfos_Name IS NULL", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_ENUM_WORLD_POSITION, "SELECT c.guid, p.world, p.sub, p.map, p.plane, p.zone, p.updated_at "
        "FROM mw_character_world_position AS p JOIN characters AS c ON c.guid = p.guid WHERE c.account = ? AND c.deleteInfos_Name IS NULL "
        "ORDER BY p.guid, p.world, p.updated_at, p.sub", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_ENUM_WORLD_SET, "SELECT c.guid, s.world, s.plane, s.primary_world, s.primary_key, s.secondary_world, s.secondary_key "
        "FROM mw_character_world_set AS s JOIN characters AS c ON c.guid = s.guid WHERE c.account = ? AND c.deleteInfos_Name IS NULL", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_ENUM_CLASS, "SELECT c.guid, k.world, k.class_key, k.class_id, k.level "
        "FROM mw_character_class AS k JOIN characters AS c ON c.guid = k.guid WHERE c.account = ? AND c.deleteInfos_Name IS NULL", CONNECTION_ASYNC);

    // MW-DEV 18.27 1A (PLAN-1827-1 section 4.1): the character service's read of the character (money and knownTitles for 1B's faction checks)
    PrepareStatement(CHAR_SEL_MW_SERVICE_INFO, "SELECT at_login, race, gender, class, money, knownTitles, map FROM characters WHERE guid = ?", CONNECTION_ASYNC);
    // 18.27 1A (4.1 step 4): a section-4 world's identity takes the new gender and the set up bit (MW_IDENTITY_FLAG_SET_UP, 4); an existing row keeps
    // its other bits (1 made at creation, 2 backfilled), which CHAR_REP_MW_CHARACTER_IDENTITY's REPLACE would drop.  VALUES(col): the house pattern
    PrepareStatement(CHAR_UPS_MW_CHARACTER_IDENTITY_SETUP, "INSERT INTO mw_character_identity (guid, world, gender, flags) VALUES (?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE gender = VALUES(gender), flags = flags | VALUES(flags)", CONNECTION_ASYNC);
    // T1362: the same for "set up a world" of a world with no identity row, a plain INSERT on purpose: a row made meanwhile fails the whole transaction,
    // so a world is never set up twice
    PrepareStatement(CHAR_INS_MW_CHARACTER_IDENTITY_SETUP, "INSERT INTO mw_character_identity (guid, world, gender, flags) VALUES (?, ?, ?, ?)", CONNECTION_ASYNC);
    // 18.27 1A (Rev 1 MF3): the service picks, keyed (guid, world); the apply rewrites them, 1C's landing reads and deletes them
    PrepareStatement(CHAR_DEL_MW_SERVICE_PICKS, "DELETE FROM mw_character_service_pick WHERE guid = ?", CONNECTION_ASYNC);
    PrepareStatement(CHAR_INS_MW_SERVICE_PICK, "INSERT INTO mw_character_service_pick (guid, world, class_id, slot, role, role2, alignment, made_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(CHAR_SEL_MW_SERVICE_PICKS, "SELECT world, class_id, slot, role, role2, alignment, made_at FROM mw_character_service_pick WHERE guid = ?", CONNECTION_ASYNC);
    // MW-DEV 18.27 1B, T1312: a faction change by the character service converts the items in the character's mails with the bags' (FactionChangeItems pairs; the
    // stock statements reach no mail).  Not those of an unpaid cash on delivery: they are the sender's until they are paid (cod is 0 from then on)
    PrepareStatement(CHAR_UPD_MW_MAIL_FACTION_CHANGE, "UPDATE item_instance ii, mail_items mi, mail m SET ii.itemEntry = ? WHERE ii.itemEntry = ? AND mi.receiver = ? "
        "AND mi.item_guid = ii.guid AND m.id = mi.mail_id AND m.cod = 0", CONNECTION_ASYNC);
    // MW-DEV 18.27 1B (Q5): world 0's saved position (sub 0) becomes the capital; an existing row keeps its updated_at, so the newest world stays the newest
    PrepareStatement(CHAR_UPS_MW_WORLD_POSITION_AZEROTH_CAPITAL, "INSERT INTO mw_character_world_position (guid, world, sub, map, plane, position_x, position_y, position_z, "
        "orientation, zone, updated_at) VALUES (?, 0, 0, ?, 0, ?, ?, ?, ?, ?, 0) ON DUPLICATE KEY UPDATE map = VALUES(map), plane = 0, position_x = VALUES(position_x), "
        "position_y = VALUES(position_y), position_z = VALUES(position_z), orientation = VALUES(orientation), zone = VALUES(zone)", CONNECTION_ASYNC);

    PrepareMWModuleStatements();        // MergedWorlds CORE-MODSTMT
}

CharacterDatabaseConnection::CharacterDatabaseConnection(MySQLConnectionInfo& connInfo) : MySQLConnection(connInfo)
{
}

CharacterDatabaseConnection::CharacterDatabaseConnection(ProducerConsumerQueue<SQLOperation*>* q, MySQLConnectionInfo& connInfo) : MySQLConnection(q, connInfo)
{
}

CharacterDatabaseConnection::~CharacterDatabaseConnection()
{
}
