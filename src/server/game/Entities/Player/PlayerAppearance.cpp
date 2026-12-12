/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// MW-DEV 66c, core transmog: learning (MWDevNotes research 20 Revision 1 T.2, T.3, sections 4.2, 4.3 and 5; the 66e design
// E:\MW\mw-dev4\scratch\lane\66e-DESIGN.md Rev 2, sections 2, 3 and 5.3, M1 and M3).  66d (consume) and 66e (apply) build on these names.
//
// What is learned (D801): every reward and choice of a quest the character completes (RewardQuest); an item when it becomes untradable while the
// character holds it (LearnBoundAppearance beside each binding, at each store and equip, and where a loot-trade or refund window ends with the item
// kept); at the first login after the go-live, every bound item it owns and every reward of the quests it has completed (D803, behind the 0x80
// marker of mw_character.flags).  Stored by item entry (E3); the look index answers "already have this look" by world, slot and look key (E5).
//
// Writes (M1): each learn is written at once by its own async INSERT IGNORE, outside SaveToDB, so it first asks GetSaveBlockReason; a blocked learn
// stays in m_mwPendingAppearances and the next allowed save writes it (SaveToDB's _SaveLearnedAppearances).  Threads: the player's own state, on the
// thread that runs the player (its map thread; the world thread while it is in no map or the maps are idle: the login, a GM command); the handler
// registry it reads is frozen after startup

#include "Bag.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryCallback.h"
#include "QuestDef.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

namespace
{
    constexpr char const* MW_TRANSMOG_LOG = "server.mwtransmog";
    constexpr uint8 MW_TRANSMOG_LEARNED_VERSION = 1;            // SMSG_MW_TRANSMOG_LEARNED (0x556), 66e design 7.2

    // The look index entries of one template: for every world whose handler offers it, every slot it draws in, with that slot's look key
    void AddLooksOf(std::unordered_set<uint64>& looks, ItemTemplate const* proto)
    {
        if (!proto)
            return;
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        {
            MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
            if (!handler)
                continue;
            uint32 const slotMask = handler->GetItemSlotMask(proto);
            for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
                if (slotMask & (1u << slot))
                    looks.insert(MWAppearance::MakeLookIndexKey(world, slot, handler->GetLookKey(proto, slot)));
        }
    }
}

void Player::_LoadLearnedAppearances(PreparedQueryResult result)
{
    m_mwLearnedAppearances.clear();
    m_mwPendingAppearances.clear();
    m_mwLearnedLooks.clear();
    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const entry = fields[0].Get<uint32>();
            MWLearnedAppearance& row = m_mwLearnedAppearances[entry];
            row.learnedAt = fields[1].Get<uint32>();
            row.source = fields[2].Get<uint8>();
            // A row whose template is gone stays (it is the character's; the template may come back) and adds no look
            AddLooksOf(m_mwLearnedLooks, sObjectMgr->GetItemTemplate(entry));
        } while (result->NextRow());
    }
    m_mwAppearancesLoaded = true;
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LoadLearnedAppearances: player {} ({}) has {} learned appearances, {} looks", GetName(), GetGUID().ToString(),
        uint32(m_mwLearnedAppearances.size()), uint32(m_mwLearnedLooks.size()));
}

// In SaveToDB's transaction (and _WriteLearnedAppearancesNow's): every row not written yet, by INSERT IGNORE (a row the database has stays as it is)
void Player::_SaveLearnedAppearances(CharacterDatabaseTransaction trans)
{
    if (m_mwPendingAppearances.empty())
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (uint32 entry : m_mwPendingAppearances)
    {
        auto itr = m_mwLearnedAppearances.find(entry);
        if (itr == m_mwLearnedAppearances.end())
            continue;                                       // forgotten since (.appearance reset)
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_APPEARANCE_LEARNED);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, entry);
        stmt->SetData(2, itr->second.learnedAt);
        stmt->SetData(3, itr->second.source);
        trans->Append(stmt);
    }
    m_mwPendingAppearances.clear();
}

// M1: the rows not written yet, at once, in an async transaction of their own (not waited for: the single characters worker keeps it in order with
// the saves).  Refused while SaveToDB would be: the rows stay waiting, and the next allowed save writes them
void Player::_WriteLearnedAppearancesNow(char const* why)
{
    if (m_mwPendingAppearances.empty())
        return;
    if (char const* block = GetSaveBlockReason())
    {
        LOG_INFO(MW_TRANSMOG_LOG, "Player::_WriteLearnedAppearancesNow: player {} ({}): {} learned appearances not written ({}); kept for the next allowed save ({})",
            GetName(), GetGUID().ToString(), uint32(m_mwPendingAppearances.size()), block, why);
        return;
    }
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _SaveLearnedAppearances(trans);
    CharacterDatabase.CommitTransaction(trans);
}

bool Player::_LearnAppearance(uint32 itemEntry, uint8 source, std::vector<uint32>* learned)
{
    // A character being created has no learned set yet (its first login loads it and runs the pass)
    if (!m_mwAppearancesLoaded || itemEntry == 0)
        return false;
    if (m_mwLearnedAppearances.find(itemEntry) != m_mwLearnedAppearances.end())
        return false;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto || MWAppearance::GetLookWorldMask(proto) == 0)
        return false;

    MWLearnedAppearance& row = m_mwLearnedAppearances[itemEntry];
    row.learnedAt = uint32(GameTime::GetGameTime().count());
    row.source = source;
    AddLooksOf(m_mwLearnedLooks, proto);
    m_mwPendingAppearances.push_back(itemEntry);
    if (learned)
        learned->push_back(itemEntry);
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LearnAppearance: player {} ({}) learned item {} ({}), source {}", GetName(), GetGUID().ToString(), itemEntry, proto->Name1,
        uint32(source));
    return true;
}

bool Player::LearnAppearance(uint32 itemEntry, uint8 source, bool announce)
{
    std::vector<uint32> learned;
    if (!_LearnAppearance(itemEntry, source, &learned))
        return false;
    _WriteLearnedAppearancesNow("a learn");
    if (announce)
        _AnnounceLearnedAppearances(learned);
    return true;
}

// D710: one chat line per item, "You have learned a new appearance: [item] (slot, world)."; a look in several slots of a world names them all ("Main
// Hand / Off Hand, Azeroth", Q-C7), several worlds are joined by "; ".  Then one SMSG_MW_TRANSMOG_LEARNED for the lot.  Only for a character in the
// world and not loading or reloading (a load's learns are silent)
void Player::_AnnounceLearnedAppearances(std::vector<uint32> const& entries)
{
    if (entries.empty() || !IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || IsProfileSwapReloading())
        return;

    uint8 const count = uint8(std::min<std::size_t>(entries.size(), 255));
    WorldPacket data(SMSG_MW_TRANSMOG_LEARNED, 1 + 4 + 1 + count * (4 + 1 + 1 + 3 * (1 + 4)));
    data << uint8(MW_TRANSMOG_LEARNED_VERSION);
    data << uint32(GetLearnedAppearanceCount());
    data << uint8(count);

    ChatHandler chat(GetSession());
    for (uint8 i = 0; i < count; ++i)
    {
        uint32 const entry = entries[i];
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        auto itr = m_mwLearnedAppearances.find(entry);
        uint8 const source = itr != m_mwLearnedAppearances.end() ? itr->second.source : uint8(MW_APPEARANCE_SOURCE_BOUND);

        std::vector<std::pair<uint8, uint32>> worlds;
        std::string where;
        for (uint8 world = 0; world < MAX_MW_WORLDS && proto; ++world)
        {
            MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
            uint32 const slotMask = handler ? handler->GetItemSlotMask(proto) : 0;
            if (!slotMask)
                continue;
            worlds.emplace_back(world, slotMask);
            std::string slots;
            for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
                if (slotMask & (1u << slot))
                    slots += (slots.empty() ? "" : " / ") + MWAppearance::GetSlotName(world, slot);
            where += Acore::StringFormat("{}{}, {}", where.empty() ? "" : "; ", slots, MWWorlds::GetWorldName(world));
        }

        data << uint32(entry);
        data << uint8(source);
        data << uint8(worlds.size());
        for (std::pair<uint8, uint32> const& world : worlds)
        {
            data << uint8(world.first);
            data << uint32(world.second);
        }

        if (proto)
        {
            std::string const link = Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0:0|h[{}]|h|r",
                ItemQualityColors[proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0], proto->ItemId, proto->Name1);
            chat.SendSysMessage(Acore::StringFormat("You have learned a new appearance: {} ({}).", link, where));
        }
    }
    SendDirectMessage(&data);
}

void Player::_LearnQuestRewardAppearances(Quest const* quest, uint8 source, std::vector<uint32>* learned)
{
    if (!quest)
        return;
    // D709: every choice and every fixed reward, chosen or not
    for (uint8 i = 0; i < QUEST_REWARD_CHOICES_COUNT; ++i)
        if (uint32 const itemId = quest->RewardChoiceItemId[i])
            _LearnAppearance(itemId, source, learned);
    for (uint8 i = 0; i < QUEST_REWARDS_COUNT; ++i)
        if (uint32 const itemId = quest->RewardItemId[i])
            _LearnAppearance(itemId, source, learned);
}

// D801: untradable now (the caller tests the loot-trade and refund windows): soulbound, account-bound, or untradable by its own world's rules
bool Player::_IsUntradableForAppearance(Item const* item) const
{
    if (!item)
        return false;
    if (item->IsSoulBound() || item->IsBoundAccountWide())
        return true;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return false;
    MWAppearanceHandler const* handler = MWAppearance::GetHandler(proto->World);
    return handler && handler->IsUntradable(item);
}

void Player::LearnBoundAppearance(Item* item)
{
    if (!item || !m_mwAppearancesLoaded)
        return;
    // Under a hold, judged at the release (the flags set after the binding count then)
    if (m_mwBoundLearnHold)
    {
        if (std::find(m_mwHeldBoundLearns.begin(), m_mwHeldBoundLearns.end(), item) == m_mwHeldBoundLearns.end())
            m_mwHeldBoundLearns.push_back(item);
        return;
    }
    // The login load: the first-login pass learns what the character owned (source OWNED_AT_GOLIVE); after it, every such item is known already
    if (GetSession() && GetSession()->PlayerLoading())
        return;
    if (item->GetOwnerGUID() != GetGUID())
        return;
    // D801: not while it can still be traded to another looter or refunded; learned when that window ends (Item::CheckSoulboundTradeExpire,
    // Item::UpdatePlayedTime, RefundItem's expired branch), else by the first-login pass or 66d's in-place learn
    if (item->IsBOPTradable() || item->IsRefundable())
        return;
    if (HasLearnedAppearance(item->GetEntry()) || !_IsUntradableForAppearance(item))
        return;
    LearnAppearance(item->GetEntry(), MW_APPEARANCE_SOURCE_BOUND, true);
}

void Player::ReleaseBoundAppearanceLearns()
{
    if (!m_mwBoundLearnHold)
    {
        LOG_ERROR(MW_TRANSMOG_LOG, "Player::ReleaseBoundAppearanceLearns: player {} ({}) released a hold it did not have", GetName(), GetGUID().ToString());
        return;
    }
    if (--m_mwBoundLearnHold)
        return;
    std::vector<Item*> held;
    held.swap(m_mwHeldBoundLearns);
    for (Item* item : held)
        LearnBoundAppearance(item);
}

bool Player::HasLearnedAppearance(uint32 itemEntry) const
{
    return m_mwLearnedAppearances.find(itemEntry) != m_mwLearnedAppearances.end();
}

bool Player::HasLearnedLook(uint8 world, uint8 slot, uint32 lookKey) const
{
    return m_mwLearnedLooks.find(MWAppearance::MakeLookIndexKey(world, slot, lookKey)) != m_mwLearnedLooks.end();
}

bool Player::TeachesNewLook(ItemTemplate const* proto) const
{
    if (!proto)
        return false;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
        if (!handler)
            continue;
        uint32 const slotMask = handler->GetItemSlotMask(proto);
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
            if ((slotMask & (1u << slot)) && !HasLearnedLook(world, slot, handler->GetLookKey(proto, slot)))
                return true;
    }
    return false;
}

bool Player::ResetLearnedAppearances(bool withPass, std::string& refusal)
{
    if (!m_mwAppearancesLoaded)
    {
        refusal = "its learned appearances are not loaded";
        return false;
    }
    if (char const* block = GetSaveBlockReason())
    {
        refusal = Acore::StringFormat("nothing may be written now: {}", block);
        return false;
    }
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_APPEARANCES_LEARNED);
    stmt->SetData(0, lowGuid);
    trans->Append(stmt);
    if (withPass && m_mwClassSet.loaded)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_FLAG_BITS);
        stmt->SetData(0, ~uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT));
        stmt->SetData(1, uint32(0));
        stmt->SetData(2, lowGuid);
        trans->Append(stmt);
        m_mwClassSet.flags &= ~uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT);
    }
    CharacterDatabase.CommitTransaction(trans);

    uint32 const forgotten = uint32(m_mwLearnedAppearances.size());
    m_mwLearnedAppearances.clear();
    m_mwPendingAppearances.clear();
    m_mwLearnedLooks.clear();
    LOG_INFO(MW_TRANSMOG_LOG, "Player::ResetLearnedAppearances: player {} ({}) forgot {} learned appearances{}", GetName(), GetGUID().ToString(), forgotten,
        withPass ? "; the first-login pass runs again at its next login" : "");
    return true;
}

void Player::StartFirstLoginAppearancePass()
{
    if (!m_mwAppearancesLoaded || !m_mwClassSet.loaded || (m_mwClassSet.flags & MW_CHARACTER_FLAG_APPEARANCES_BUILT) || !GetSession())
        return;

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_APPEARANCE_FIRST_LOGIN);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, lowGuid);
    // The answer is processed by this session's own query processor (WorldSession::Update: the thread that runs the player), so the session outlives
    // the callback; the player is found again there (it may have logged out, or another character of the account logged in)
    WorldSession* session = GetSession();
    ObjectGuid const guid = GetGUID();
    session->GetQueryProcessor().AddCallback(CharacterDatabase.AsyncQuery(stmt).WithPreparedCallback([session, guid](PreparedQueryResult result)
    {
        Player* player = session->GetPlayer();
        if (!player || player->GetGUID() != guid)
        {
            LOG_INFO(MW_TRANSMOG_LOG, "Player::StartFirstLoginAppearancePass: {} left before the pass's answer came; its next login runs the pass", guid.ToString());
            return;
        }
        player->_RunFirstLoginAppearancePass(result);
    }));
}

// D803 (research 20 T.3, 9.2): silent learns of every bound item the character owns wherever it is (the query's kind 0 rows; source OWNED_AT_GOLIVE),
// of every loaded item that is untradable by its world's rules or account-bound (memory: the module's IsUntradable needs the item), and of every
// reward of the quests it has rewarded (the loaded set and its parked classes' rows, kind 1; source QUEST_HISTORY).  Tradeable unbound items wait to
// be consumed (66d).  Then ONE transaction: the learned rows and the 0x80 marker (M1: not while GetSaveBlockReason blocks; then the marker stays
// unset and the next login runs the pass again, the learns kept in memory meanwhile).  One summary line when anything was learned
void Player::_RunFirstLoginAppearancePass(PreparedQueryResult result)
{
    if (!m_mwAppearancesLoaded || !m_mwClassSet.loaded || (m_mwClassSet.flags & MW_CHARACTER_FLAG_APPEARANCES_BUILT))
        return;

    std::vector<uint32> fromItems;
    std::vector<uint32> fromQuests;
    uint32 parkedQuests = 0;
    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint64 const kind = fields[0].Get<uint64>();
            uint32 const id = uint32(fields[1].Get<uint64>());
            if (kind == 0)
                _LearnAppearance(id, MW_APPEARANCE_SOURCE_OWNED_AT_GOLIVE, &fromItems);
            else if (Quest const* quest = sObjectMgr->GetQuestTemplate(id))
            {
                ++parkedQuests;
                _LearnQuestRewardAppearances(quest, MW_APPEARANCE_SOURCE_QUEST_HISTORY, &fromQuests);
            }
        } while (result->NextRow());
    }
    for (uint32 questId : m_RewardedQuests)
        _LearnQuestRewardAppearances(sObjectMgr->GetQuestTemplate(questId), MW_APPEARANCE_SOURCE_QUEST_HISTORY, &fromQuests);

    // The loaded places, for what the query cannot judge: the stock places (equipment, bags, backpack, bank, bank bags), the carried inventories not
    // selected, and the world and class containers.  A module's own stores are not walked (Q-L5: learned when the item next enters a core place)
    auto visit = [this, &fromItems](Item* item)
    {
        if (item && item->GetOwnerGUID() == GetGUID() && !item->IsBOPTradable() && !item->IsRefundable() && _IsUntradableForAppearance(item))
            _LearnAppearance(item->GetEntry(), MW_APPEARANCE_SOURCE_OWNED_AT_GOLIVE, &fromItems);
    };
    for (uint8 i = EQUIPMENT_SLOT_START; i < BANK_SLOT_BAG_END; ++i)
    {
        Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (!item)
            continue;
        visit(item);
        if (Bag* bag = item->ToBag())
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                visit(bag->GetItemByPos(uint8(j)));
    }
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&visit](Item* item, uint8 /*inventory*/) { visit(item); });
    for (Bag* container : _GetWorldContainers())
        for (uint32 j = 0; j < container->GetBagSize(); ++j)
            visit(container->GetItemByPos(uint8(j)));

    uint32 const total = uint32(fromItems.size() + fromQuests.size());
    if (char const* block = GetSaveBlockReason())
    {
        LOG_INFO(MW_TRANSMOG_LOG, "Player::_RunFirstLoginAppearancePass: player {} ({}): {} appearances learned in memory ({} owned, {} from quests), not written "
            "({}); the marker stays unset and the next login runs the pass again", GetName(), GetGUID().ToString(), total, uint32(fromItems.size()),
            uint32(fromQuests.size()), block);
        return;
    }

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _SaveLearnedAppearances(trans);
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_FLAG_BITS);
    stmt->SetData(0, ~uint32(0));
    stmt->SetData(1, uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT));
    stmt->SetData(2, lowGuid);
    trans->Append(stmt);
    CharacterDatabase.CommitTransaction(trans);
    // In memory too, so the class set's own writes keep the bit; a character with no mw_character row yet gets it with the row its next write makes
    m_mwClassSet.flags |= MW_CHARACTER_FLAG_APPEARANCES_BUILT;
    if (!m_mwClassSet.rowLoaded)
        m_mwClassSet.dirty = true;

    LOG_INFO(MW_TRANSMOG_LOG, "Player::_RunFirstLoginAppearancePass: player {} ({}): {} appearances learned ({} owned bound items, {} from {} rewarded and {} parked "
        "quests); marker 0x{:X} set", GetName(), GetGUID().ToString(), total, uint32(fromItems.size()), uint32(fromQuests.size()), uint32(m_RewardedQuests.size()),
        parkedQuests, uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT));
    if (total && IsInWorld() && GetSession())
        ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("{} appearances learned from your quests and equipment.", total));
}
