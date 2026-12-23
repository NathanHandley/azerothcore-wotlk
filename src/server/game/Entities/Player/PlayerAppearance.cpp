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
// Writes (M1): each learn is written at once by its own async insert, outside SaveToDB, so it first asks GetSaveBlockReason; a blocked learn
// stays in m_mwPendingAppearances and the next allowed save writes it (SaveToDB's _SaveLearnedAppearances).
//
// Source 8 (66c2, G10, O-328 "b"): an entry held as MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT (66j's one-time account copy) is learned and every reader
// treats it so, but a character's own learn (MWAppearance::IsOwnSource: 0, 1, 3, 4, 5, 6) of it relabels it: the source becomes the own one,
// learned_at is kept, and the row waits in m_mwPendingAppearances like a learn (the insert's ON DUPLICATE KEY UPDATE replaces only a source 8).  A
// relabel is silent: it is never put in a learned list, so no chat line, no 0x556 entry and no count in the first-login summary.  66c code never
// writes 8.
//
// Threads: the player's own state, on the thread that runs the player (its map thread; the world thread while it is in no map or the maps are idle:
// the login, a GM command); the handler registry it reads is frozen after startup

#include "Bag.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Errors.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryCallback.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>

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

// In SaveToDB's transaction (and _WriteLearnedAppearancesNow's): every row not written yet, by INSERT IGNORE ... ON DUPLICATE KEY UPDATE (a row the
// database has stays as it is, learned_at included, except that its source 8 takes the waiting row's source: 66c2's relabel)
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
        LOG_INFO(MW_TRANSMOG_LOG, "Player::_WriteLearnedAppearancesNow: player {} ({}): {} learned appearances kept for the next allowed save ({}; {})",
            GetName(), GetGUID().ToString(), uint32(m_mwPendingAppearances.size()), block, why);
        return;
    }
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _SaveLearnedAppearances(trans);
    CharacterDatabase.CommitTransaction(trans);
}

bool Player::_HoldsOwnAppearance(uint32 itemEntry) const
{
    auto itr = m_mwLearnedAppearances.find(itemEntry);
    return itr != m_mwLearnedAppearances.end() && itr->second.source != MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT;
}

bool Player::_LearnAppearance(uint32 itemEntry, uint8 source, std::vector<uint32>* learned, bool* relabeled)
{
    if (relabeled)
        *relabeled = false;
    // A character being created has no learned set yet (its first login loads it and runs the pass)
    if (!m_mwAppearancesLoaded || itemEntry == 0)
        return false;
    // 66c2: 66c code learns only own sources (2 and 8 are 66j's import, 7 is reserved)
    if (!MWAppearance::IsOwnSource(source))
    {
        LOG_ERROR(MW_TRANSMOG_LOG, "Player::_LearnAppearance: player {} ({}): item {} refused, source {} ({}) is not a learn's", GetName(), GetGUID().ToString(),
            itemEntry, uint32(source), MWAppearance::GetSourceName(source));
        return false;
    }
    auto held = m_mwLearnedAppearances.find(itemEntry);
    if (held != m_mwLearnedAppearances.end())
    {
        // 66c2 (O-328): an own learn of an entry held as 8 takes the source over, silently (not in learned), learned_at and the look index kept
        if (held->second.source == MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT)
        {
            held->second.source = source;
            if (std::find(m_mwPendingAppearances.begin(), m_mwPendingAppearances.end(), itemEntry) == m_mwPendingAppearances.end())
                m_mwPendingAppearances.push_back(itemEntry);
            if (relabeled)
                *relabeled = true;
            LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LearnAppearance: player {} ({}) relabeled item {} from source {} ({}) to {} ({}), learned at {} kept", GetName(),
                GetGUID().ToString(), itemEntry, uint32(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT), MWAppearance::GetSourceName(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT),
                uint32(source), MWAppearance::GetSourceName(source), held->second.learnedAt);
        }
        return false;
    }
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
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LearnAppearance: player {} ({}) learned item {} ({}), source {} ({})", GetName(), GetGUID().ToString(), itemEntry,
        proto->Name1, uint32(source), MWAppearance::GetSourceName(source));
    return true;
}

bool Player::LearnAppearance(uint32 itemEntry, uint8 source, bool announce)
{
    std::vector<uint32> learned;
    bool relabeled = false;
    if (!_LearnAppearance(itemEntry, source, &learned, &relabeled))
    {
        if (relabeled)
            _WriteLearnedAppearancesNow("a relabel");       // 66c2: silent, and false (nothing new was learned)
        return false;
    }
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
            std::string const link = Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0|h[{}]|h|r",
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
    // Under a hold (MWBoundLearnHold), only the guid is noted: the item is found again and judged at the last release (the flags set after the binding
    // count then; an item destroyed or moved away meanwhile, by the core or by a script hook inside the scope, is simply not found)
    if (m_mwBoundLearnHold)
    {
        ObjectGuid const itemGuid = item->GetGUID();
        if (std::find(m_mwHeldBoundLearns.begin(), m_mwHeldBoundLearns.end(), itemGuid) == m_mwHeldBoundLearns.end())
            m_mwHeldBoundLearns.push_back(itemGuid);
        return;
    }
    // The login load, and the profile-swap and class-switch reloads (both run under the loading flag, SetPlayerLoadingForProfileSwap): skipped here.
    // At the end of every login the memory walk (StartFirstLoginAppearancePass, review S4) learns what a load left untradable and outside its windows
    if (GetSession() && GetSession()->PlayerLoading())
        return;
    if (item->GetOwnerGUID() != GetGUID())
        return;
    // D801: not while it can still be traded to another looter or refunded; learned when that window ends (Item::CheckSoulboundTradeExpire,
    // Item::UpdatePlayedTime, RefundItem's expired branch), else by the login walk or 66d's in-place learn
    if (item->IsBOPTradable() || item->IsRefundable())
        return;
    // 66c2: an entry held as 8 goes on, so LearnAppearance relabels it (silently)
    if (_HoldsOwnAppearance(item->GetEntry()) || !_IsUntradableForAppearance(item))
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
    std::vector<ObjectGuid> held;
    held.swap(m_mwHeldBoundLearns);
    for (ObjectGuid const& itemGuid : held)
        if (Item* item = _FindOwnItemForAppearance(itemGuid))
            LearnBoundAppearance(item);
}

Item* Player::_FindOwnItemForAppearance(ObjectGuid guid) const
{
    if (Item* item = GetItemByGuid(guid))
        return item;
    // GetItemByGuid sees neither the world nor the class containers (blocks 0-2 of _GetWorldContainers); the carried inventories not selected too
    for (Bag* container : _GetWorldContainers())
        for (uint32 j = 0; j < container->GetBagSize(); ++j)
            if (Item* item = container->GetItemByPos(uint8(j)))
                if (item->GetGUID() == guid)
                    return item;
    Item* found = nullptr;
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&found, guid](Item* item, uint8 /*inventory*/) -> bool
    {
        if (item && item->GetGUID() == guid)
            found = item;
        return found == nullptr;
    });
    return found;
}

MWBoundLearnHold::MWBoundLearnHold(Player* player) : _player(player)
{
    _player->HoldBoundAppearanceLearns();
}

MWBoundLearnHold::~MWBoundLearnHold()
{
    _player->ReleaseBoundAppearanceLearns();
}

// 66c2 review S1, a rule for every learn site (66d's consume, 66e, later chunks): this is true for an entry held as source 8 (the account
// import), so a learn site must NOT test it first and return: call _LearnAppearance / LearnAppearance, which relabels a held 8 silently
// (_HoldsOwnAppearance is the test for "already learned by this character itself").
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
    // Review N4: the marker is a bit of the class set; without a loaded set "the pass runs again" could not be promised
    if (withPass && !m_mwClassSet.loaded)
    {
        refusal = "its class set is not loaded, so the first-login marker cannot be cleared";
        return false;
    }
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_APPEARANCES_LEARNED);
    stmt->SetData(0, lowGuid);
    trans->Append(stmt);
    if (withPass)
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

// D803 at the first login (the 0x80 marker not set): one async query, whose answer runs the pass.  Review S4: at every later login, the pass's memory
// walk alone (no query), learning silently (source BOUND) what a load left untradable and outside its loot-trade and refund windows (_LoadInventory,
// the class inventory, world equipment and adoption loads end those windows under the loading flag, where LearnBoundAppearance learns nothing)
void Player::StartFirstLoginAppearancePass()
{
    if (!m_mwAppearancesLoaded || !m_mwClassSet.loaded || !GetSession())
        return;

    if (m_mwClassSet.flags & MW_CHARACTER_FLAG_APPEARANCES_BUILT)
    {
        std::vector<uint32> learned;
        _LearnLoadedUntradableItems(MW_APPEARANCE_SOURCE_BOUND, &learned);
        if (!learned.empty())
            LOG_DEBUG(MW_TRANSMOG_LOG, "Player::StartFirstLoginAppearancePass: player {} ({}): {} kept untradable items learned at the login", GetName(),
                GetGUID().ToString(), uint32(learned.size()));
        // 66c2: also the walk's silent relabels of entries held as 8 (not in learned); nothing when no row waits
        _WriteLearnedAppearancesNow("the login walk");
        return;
    }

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

// The loaded places, for what the database cannot judge (a module's IsUntradable needs the item) and what a load changed: the stock places (equipment,
// bags, backpack, bank, bank bags), the carried inventories not selected, and the world and class containers (blocks 0-2 of _GetWorldContainers).  A
// module's own stores are not walked (Q-L5: learned when the item next enters a core place)
void Player::_LearnLoadedUntradableItems(uint8 source, std::vector<uint32>* learned)
{
    auto visit = [this, source, learned](Item* item)
    {
        // 66c2: an entry held as 8 goes on to _LearnAppearance, which relabels it silently
        if (item && item->GetOwnerGUID() == GetGUID() && !item->IsBOPTradable() && !item->IsRefundable() && !_HoldsOwnAppearance(item->GetEntry())
            && _IsUntradableForAppearance(item))
            _LearnAppearance(item->GetEntry(), source, learned);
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
}

// D803 (research 20 T.3, 9.2): silent learns of every bound item the character owns wherever it is (the query's kind 0 rows; source OWNED_AT_GOLIVE),
// of every loaded item that is untradable by its world's rules or account-bound (the memory walk), and of every reward of the quests it has rewarded
// (the loaded set and its parked classes' rows, kind 1; source QUEST_HISTORY).  Tradeable unbound items wait to be consumed (66d).  Then ONE
// transaction: the learned rows and the 0x80 marker (M1: not while GetSaveBlockReason blocks; then the marker stays unset and the next login runs the
// pass again, the learns kept in memory meanwhile).  Review S2: the marker is set in memory only once that transaction committed; a failed commit puts
// the rows back to wait for the next save and leaves the marker unset, so the next login runs the pass again.  One summary line when anything was
// learned, after the commit
void Player::_RunFirstLoginAppearancePass(PreparedQueryResult result)
{
    if (!m_mwAppearancesLoaded || !m_mwClassSet.loaded || (m_mwClassSet.flags & MW_CHARACTER_FLAG_APPEARANCES_BUILT) || !GetSession())
        return;

    std::vector<uint32> fromItems;
    std::vector<uint32> fromQuests;
    uint32 parkedQuests = 0;
    std::size_t const pendingBefore = m_mwPendingAppearances.size();      // 66c2: each learn and each relabel adds one waiting row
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
    _LearnLoadedUntradableItems(MW_APPEARANCE_SOURCE_OWNED_AT_GOLIVE, &fromItems);

    // 66c2: total counts only new looks (the summary line); the relabels of entries held as 8 are written with them but logged apart, never counted
    uint32 const total = uint32(fromItems.size() + fromQuests.size());
    std::size_t const added = m_mwPendingAppearances.size() >= pendingBefore ? m_mwPendingAppearances.size() - pendingBefore : 0;
    uint32 const relabeled = added > total ? uint32(added - total) : 0;
    // 66h-Q2 (round 35): the pass runs after the login's 0x550 (its answer is async), whose learnedCount is then stale and the pass sends no 0x556;
    // one 0x550 through the resync window when it learned anything (in memory: also when the save block below holds the rows back)
    if (total && m_mwTransmogStateSentMS)
        m_mwTransmogResyncPending = true;
    if (char const* block = GetSaveBlockReason())
    {
        LOG_INFO(MW_TRANSMOG_LOG, "Player::_RunFirstLoginAppearancePass: player {} ({}): {} appearances learned in memory ({} owned, {} from quests) and {} "
            "relabeled from the account import, kept for the next allowed save ({}); the marker stays unset and the next login runs the pass again", GetName(),
            GetGUID().ToString(), total, uint32(fromItems.size()), uint32(fromQuests.size()), relabeled, block);
        return;
    }

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    std::vector<uint32> const written = m_mwPendingAppearances;     // put back if the commit fails
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _SaveLearnedAppearances(trans);
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_FLAG_BITS);
    stmt->SetData(0, ~uint32(0));
    stmt->SetData(1, uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT));
    stmt->SetData(2, lowGuid);
    trans->Append(stmt);

    // The row exists: LoadFromDB persisted a set made by this load before the pass was queued (review N5), so the UPDATE finds it.  The answer comes
    // through this session's own processor, on the thread that runs the player; the player is found again there
    WorldSession* session = GetSession();
    ObjectGuid const guid = GetGUID();
    uint32 const ownedCount = uint32(fromItems.size());
    uint32 const questCount = uint32(fromQuests.size());
    uint32 const rewardedCount = uint32(m_RewardedQuests.size());
    session->AddTransactionCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete(
        [session, guid, written, total, relabeled, ownedCount, questCount, rewardedCount, parkedQuests](bool success)
    {
        Player* player = session->GetPlayer();
        if (player && player->GetGUID() != guid)
            player = nullptr;
        if (!success)
        {
            LOG_ERROR(MW_TRANSMOG_LOG, "Player::_RunFirstLoginAppearancePass: {}: the pass's transaction ({} rows and the marker) did not commit; the marker stays "
                "unset{}", guid.ToString(), uint32(written.size()), player ? ", the rows wait for the next save and the next login runs the pass again"
                : " and the next login runs the pass again");
            if (player)
                for (uint32 entry : written)
                    if (player->HasLearnedAppearance(entry) && std::find(player->m_mwPendingAppearances.begin(), player->m_mwPendingAppearances.end(), entry)
                        == player->m_mwPendingAppearances.end())
                        player->m_mwPendingAppearances.push_back(entry);
            return;
        }
        LOG_INFO(MW_TRANSMOG_LOG, "Player::_RunFirstLoginAppearancePass: {}: {} appearances learned ({} owned bound items, {} from {} rewarded and {} parked "
            "quests), {} relabeled from the account import (not counted); marker 0x{:X} set", guid.ToString(), total, ownedCount, questCount, rewardedCount,
            parkedQuests, relabeled, uint32(MW_CHARACTER_FLAG_APPEARANCES_BUILT));
        if (!player)
            return;                                         // the database has the marker; the next login reads it
        // In memory too, so the class set's own writes keep the bit
        player->m_mwClassSet.flags |= MW_CHARACTER_FLAG_APPEARANCES_BUILT;
        if (total && player->IsInWorld())
            ChatHandler(session).SendSysMessage(Acore::StringFormat("{} appearances learned from your quests and equipment.", total));
    });
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// MW-DEV 66d: the consume (research 20 T.4 as amended by the 66e design E6, E10, E11; PLAN-66d D1-D9, Lane Core's review)

namespace
{
    std::atomic<bool> s_consumeCrashArmed{ false };
}

void MWAppearance::SetConsumeCrashArmed(bool armed)
{
    s_consumeCrashArmed = armed;
}

bool MWAppearance::IsConsumeCrashArmed()
{
    return s_consumeCrashArmed;
}

bool Player::ConsumeAppearanceItem(uint8 bag, uint8 slot, ObjectGuid itemGuid, std::string* refusal)
{
    // The first failing test: one chat line, the reason to the caller and the log; nothing has changed by then.  The log line puts the short, fixed
    // reason first and the variable detail after the player (errgate kinds, the Integrator's ruling B of 2026-12-15: one allow line per reason)
    auto refuse = [&](std::string const& line, char const* why, std::string const& detail = std::string())
    {
        if (refusal)
            *refusal = detail.empty() ? std::string(why) : Acore::StringFormat("{}: {}", why, detail);
        if (GetSession())
            ChatHandler(GetSession()).SendSysMessage(line);
        LOG_INFO(MW_TRANSMOG_LOG, "Player::ConsumeAppearanceItem refused ({}): player {} ({}) bag {} slot {} item {}{}{}", why, GetName(), GetGUID().ToString(),
            uint32(bag), uint32(slot), itemGuid.ToString(), detail.empty() ? "" : ": ", detail);
        return false;
    };
    if (refusal)
        refusal->clear();

    // 0 (Rev 2 M1): the save is blocked, so the transaction below would be one SaveToDB refuses; first, so nothing in memory changes
    if (char const* block = GetSaveBlockReason())
        return refuse("You cannot do that right now.", "the save is blocked", block);
    if (!m_mwAppearancesLoaded || !GetSession())
        return refuse("You cannot do that right now.", "not loaded");

    // 1a (E10): a held (not selected) carried inventory's place
    if (IsCarriedHolderAddress(bag))
    {
        uint8 inventory = 0;
        int8 bagPlace = 0;
        std::string const name = GetCarriedAddressInfo(bag, inventory, bagPlace) ? GetCarriedInventoryDisplayName(inventory) : std::string("other");
        return refuse(Acore::StringFormat("Select your {} inventory to collect from it.", name), "a held inventory's place", name);
    }
    // 1b (T.4 test 1, D6): the selected carried inventory only (the backpack and the bags in the stock bag places): not the keyring, the currency
    // slots, the light-source slot, an equipped bag's own slot, the bank or a world container
    bool const inBackpack = bag == INVENTORY_SLOT_BAG_0 && slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END;
    bool const inBag = bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END;
    Item* item = (inBackpack || inBag) ? GetItemByPos(bag, slot) : nullptr;
    if (!item || item->GetGUID() != itemGuid)
        return refuse("That item is not in your bags.", "not in your bags", Acore::StringFormat("{}",
            item ? Acore::StringFormat("item {} is there", item->GetGUID().ToString()) : std::string(inBackpack || inBag ? "empty" : "not a bag place")));
    // 1c (E11): not the player's own item (D4: the same line as a forged guid)
    if (item->GetOwnerGUID() != GetGUID())
        return refuse("That item is not in your bags.", "not your own", Acore::StringFormat("owner {}", item->GetOwnerGUID().ToString()));
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return refuse("That item is not in your bags.", "no template");
    // E11: a class switch waiting or running, or a profile swap reloading (items are in flight)
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("You cannot collect an appearance while your classes are being changed.", "classes changing");
    // Lane Core's review (D2 b): in use by a spell being cast from or at it, or being looted (DestroyItem on an item in use is the stock crash class)
    for (uint8 i = 0; i < CURRENT_MAX_SPELL; ++i)
        if (Spell* spell = GetCurrentSpell(CurrentSpellTypes(i)))
            if (spell->m_CastItem == item || spell->m_targets.GetItemTarget() == item || spell->m_targets.GetItemTargetGUID() == itemGuid)
                return refuse("That item is in use.", "in use", Acore::StringFormat("spell {}", spell->m_spellInfo ? spell->m_spellInfo->Id : 0));
    if (GetLootGUID() == itemGuid)
        return refuse("That item is in use.", "in use", "being looted");
    // 2: trading
    if (item->IsInTrade() || GetTradeData())
        return refuse("You cannot collect an appearance while trading.", "a trade is open");
    // 3: still tradeable to the other looters, or refundable
    if (item->IsBOPTradable() || item->IsRefundable())
        return refuse("That item can still be traded or refunded.", "tradeable or refundable", item->IsRefundable() ? "refundable" : "loot-tradeable");
    // 4: a gift, or a bag with items in it
    if (item->IsWrapped())
        return refuse("Unwrap it first.", "wrapped");
    if (item->IsNotEmptyBag())
        return refuse("That item holds other items.", "a bag with items");
    // 6 (before 5, D4): quest items bind and are learned at the bind
    if (proto->Bonding == BIND_QUEST_ITEM)
        return refuse("Quest items cannot be collected.", "a quest item");
    // 5: no look in any world, or (E6) every look it would teach is known; source-8 looks are in the look index from the load (T1124)
    if (MWAppearance::GetLookWorldMask(proto) == 0)
        return refuse("That item has no appearance.", "no look", Acore::StringFormat("entry {}", proto->ItemId));

    uint32 const entry = proto->ItemId;
    // T.4, D1: a bound item is learned in place and kept (source BOUND: nothing is consumed; a binding learn caught late).  One held as 8 is
    // relabeled silently by LearnAppearance (66c2) and gets the "already have" line (T1124)
    if (_IsUntradableForAppearance(item))
    {
        if (_HoldsOwnAppearance(entry) || !LearnAppearance(entry, MW_APPEARANCE_SOURCE_BOUND, true))
            return refuse("You already have this appearance.", "already learned", Acore::StringFormat("bound entry {} ({})", entry,
                _HoldsOwnAppearance(entry) ? "by this character" : "held from the account import: relabeled, silently"));
        LOG_INFO(MW_TRANSMOG_LOG, "Player::ConsumeAppearanceItem: player {} ({}) learned bound item {} ({}, guid {}) in place; the item is kept", GetName(),
            GetGUID().ToString(), entry, proto->Name1, itemGuid.ToString());
        return true;
    }
    if (!TeachesNewLook(proto))
        return refuse("You already have this appearance.", "already learned", Acore::StringFormat("entry {}: no new look", entry));

    // The consume (T.4, D2): the learn in memory, one of the item destroyed by the stock path, then ONE transaction with the inventory and the learned
    // row; the commit before any line.  A crash before the commit leaves the item and no look; after it, the look and no item
    std::vector<uint32> learned;
    bool relabeled = false;
    if (!_LearnAppearance(entry, MW_APPEARANCE_SOURCE_CONSUMED, &learned, &relabeled) || learned.empty())
        return refuse("You already have this appearance.", "already learned", Acore::StringFormat("entry {}: not learned (relabeled {})", entry, relabeled));
    uint32 const countBefore = item->GetCount();
    if (countBefore > 1)
    {
        uint32 one = 1;
        DestroyItemCount(item, one, true);                      // D3: the rest of the stack stays where it is
    }
    else
        DestroyItem(bag, slot, true);                           // clears a spell, trade or loot reference (Lane Core D2 a)
    item = nullptr;

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    SaveInventoryAndGoldToDB(trans);
    _SaveLearnedAppearances(trans);
    if (MWAppearance::IsConsumeCrashArmed())
    {
        LOG_FATAL(MW_TRANSMOG_LOG, "Player::ConsumeAppearanceItem: player {} ({}) item {} (guid {}): consumecrash is armed; aborting before the commit (66d D9)",
            GetName(), GetGUID().ToString(), entry, itemGuid.ToString());
        ABORT();
    }
    CharacterDatabase.CommitTransaction(trans);

    LOG_INFO(MW_TRANSMOG_LOG, "Player::ConsumeAppearanceItem: player {} ({}) consumed item {} ({}, guid {}, bag {} slot {}, {} of {}); learned, source {}", GetName(),
        GetGUID().ToString(), entry, proto->Name1, itemGuid.ToString(), uint32(bag), uint32(slot), 1, countBefore,
        MWAppearance::GetSourceName(MW_APPEARANCE_SOURCE_CONSUMED));
    _AnnounceLearnedAppearances(learned);
    return true;
}

// ======================================================================================================================================================
// MW-DEV 66e-1, core transmog: the applied looks, the visible fields and the shown identity (66e design Rev 2 + 2a sections 2.3, 2.4, 5.3-5.5, 6.1,
// 7.1-7.3; PLAN-66e1 D1-D6 with Lane Core's ADD 1-3).
//
// The visible fields (E13, E16) carry the field world's look: the shown identity's world when it has a handler, else Azeroth.  A viewer that must not
// see that world gets another world's look written into its own copy of the update (Rev 2a, PatchViewerLookFields).  Because a values update carries
// only the fields that changed (and a create only the non-zero ones), the core marks the fields whose look may have moved for some viewer without the
// stored value moving (D1.2 and ADD 1: MarkLookFieldsForViewers), and a create carries all 38 while the fields are patchable: not Azeroth, not none (D1.1, Unit.cpp).
// ======================================================================================================================================================

namespace
{
    constexpr uint8 MW_TRANSMOG_STATE_VERSION = 2;              // SMSG_MW_TRANSMOG_STATE (0x550), 66e design 7.2; 2: the worn rows (66i-Q1, round 36)

    // 66i-Q1: the look slots that have worn rows: every slot of a handler's mask, over the worlds other than Azeroth (Azeroth's body is the worn item)
    uint32 WornRowSlotMask()
    {
        uint32 mask = 0;
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
            if (world != MW_WORLD_AZEROTH)
                if (MWAppearanceHandler const* handler = MWAppearance::GetHandler(world))
                    mask |= handler->GetSlotMask();
        return mask & MW_APPEARANCE_ALL_SLOTS;
    }
    constexpr uint32 MW_TRANSMOG_PREVIEW_BODY_MAX = 32;         // E19

    char const* LookCauseName(uint8 cause)
    {
        switch (cause)
        {
            case MW_LOOK_CAUSE_APPLY:   return "apply";
            case MW_LOOK_CAUSE_OUTFIT:  return "outfit";
            case MW_LOOK_CAUSE_GM:      return "GM";
            default:                    return "unknown";
        }
    }
}

void Player::_LoadAppliedLooks(PreparedQueryResult result)
{
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
            m_mwApplied[world][slot] = MWAppliedLook();
        m_mwAppliedDirty[world] = 0;
        m_mwAppliedUnheld[world] = 0;
    }
    if (!result)
        return;
    uint32 rows = 0;
    do
    {
        Field* fields = result->Fetch();
        uint8 const world = fields[0].Get<uint8>();
        uint8 const slot = fields[1].Get<uint8>();
        uint32 const item = fields[2].Get<uint32>();
        bool const hidden = fields[3].Get<uint8>() != 0;
        // A row this server cannot draw stays in the database untouched (never dirty: the save leaves it) and is not held: a world or slot out of
        // range, or an item whose template is gone (it may come back).  A row of a world with no handler now (its module off) is held, not drawn
        if (world >= MAX_MW_WORLDS || slot >= MW_APPEARANCE_SLOTS || (!hidden && (item == 0 || !sObjectMgr->GetItemTemplate(item))))
        {
            LOG_INFO(MW_TRANSMOG_LOG, "Player::_LoadAppliedLooks: player {} ({}): row world {} slot {} item {} hidden {} not held (out of range or no template)",
                GetName(), GetGUID().ToString(), uint32(world), uint32(slot), item, uint32(hidden));
            // Lane Core N3: an in-range row is remembered, so a later change of that slot (a clear included) rewrites or deletes it; otherwise a template
            // that comes back would bring back a look the player cleared
            if (world < MAX_MW_WORLDS && slot < MW_APPEARANCE_SLOTS)
                m_mwAppliedUnheld[world] |= 1u << slot;
            continue;
        }
        m_mwApplied[world][slot].item = hidden ? 0 : item;
        m_mwApplied[world][slot].hidden = hidden;
        ++rows;
    } while (result->NextRow());
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LoadAppliedLooks: player {} ({}) has {} applied looks", GetName(), GetGUID().ToString(), rows);
}

// In SaveToDB's transaction: the (world, slot) rows changed since the last save; a set row by REPLACE, a cleared one by DELETE.  SaveToDB refuses
// before this while GetSaveBlockReason blocks, so the rows stay dirty for the next allowed save
void Player::_SaveAppliedLooks(CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        uint32 const dirty = m_mwAppliedDirty[world];
        if (!dirty)
            continue;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            if (!(dirty & (1u << slot)))
                continue;
            MWAppliedLook const& look = m_mwApplied[world][slot];
            CharacterDatabasePreparedStatement* stmt;
            if (look.IsSet())
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_APPEARANCE_APPLIED);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, world);
                stmt->SetData(2, slot);
                stmt->SetData(3, look.hidden ? 0u : look.item);
                stmt->SetData(4, uint8(look.hidden ? 1 : 0));
            }
            else
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_APPEARANCE_APPLIED_SLOT);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, world);
                stmt->SetData(2, slot);
            }
            trans->Append(stmt);
        }
        m_mwAppliedDirty[world] = 0;
    }
}

MWAppliedLook Player::GetAppliedLook(uint8 world, uint8 slot) const
{
    if (world >= MAX_MW_WORLDS || slot >= MW_APPEARANCE_SLOTS)
        return MWAppliedLook();
    return m_mwApplied[world][slot];
}

uint32 Player::GetAppearanceItem(uint8 world, uint8 slot) const
{
    MWAppliedLook const look = GetAppliedLook(world, slot);
    return look.hidden ? 0 : look.item;
}

ItemTemplate const* Player::GetShownLookTemplate(uint8 world, uint8 slot, bool* hidden) const
{
    if (hidden)
        *hidden = false;
    if (slot >= MW_APPEARANCE_SLOTS)
        return nullptr;
    Item const* worn = GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
    MWAppliedLook const look = handler && (handler->GetSlotMask() & (1u << slot)) ? GetAppliedLook(world, slot) : MWAppliedLook();
    if (look.hidden)
    {
        if (hidden)
            *hidden = true;
        return nullptr;
    }
    if (look.item && (worn || !(MW_LOOK_WEAPON_SLOTS & (1u << slot))))
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(look.item))
            return proto;
    return worn ? worn->GetTemplate() : nullptr;
}

uint32 Player::GetCoveredLookSlots(uint8 world) const
{
    MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
    if (!handler)
        return 0;
    uint32 covered = 0;
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        if (uint32 const item = GetAppearanceItem(world, slot))
            covered |= handler->GetCoveredSlotMask(sObjectMgr->GetItemTemplate(item), slot) & ~(1u << slot);
    return covered;
}

uint8 Player::GetLookFieldWorld() const
{
    uint8 const world = m_mwShownIdentityWorld;
    // D711 (Lane Core's ruling): Primal Earth has no transmog by design; its hero draws the worn items, never another world's applied look
    if (world == MW_WORLD_PRIMAL_EARTH)
        return MW_LOOK_FIELD_WORLD_NONE;
    // Rev 2 S2: R11's fallback switch
    if (world == MW_WORLD_MIDGARD && !MW_LOOK_FIELDS_FOLLOW_MIDGARD)
        return MW_WORLD_AZEROTH;
    return MWAppearance::GetHandler(world) ? world : MW_WORLD_AZEROTH;
}

// E16's steps for one world and slot: hidden -> nothing; an applied look over a worn item, or an armor look with nothing worn (D805) -> the look with
// the worn item's enchants (D714); a worn item -> it; else nothing.  A slot not in the world's slot mask (or a world with no handler) has no look
void Player::_GetLookEntryFor(uint8 world, uint8 slot, Item const* worn, uint32& entry, uint16& permEnchant, uint16& tempEnchant) const
{
    entry = 0;
    permEnchant = 0;
    tempEnchant = 0;
    if (slot >= MW_APPEARANCE_SLOTS)
        return;
    MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
    MWAppliedLook const look = handler && (handler->GetSlotMask() & (1u << slot)) ? GetAppliedLook(world, slot) : MWAppliedLook();
    if (look.hidden)
        return;
    if (worn && !worn->GivesNothing())                              // a broken item shows no enchant (as _ApplyItemMods(false) leaves the stored field)
    {
        permEnchant = uint16(worn->GetEnchantmentId(PERM_ENCHANTMENT_SLOT));
        tempEnchant = uint16(worn->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT));
    }
    if (look.item && (worn || !(MW_LOOK_WEAPON_SLOTS & (1u << slot))))
        entry = look.item;
    else if (worn)
        entry = worn->GetEntry();
}

bool Player::HasViewerPatchableLookFields() const
{
    uint8 const fieldWorld = GetLookFieldWorld();
    return fieldWorld != MW_WORLD_AZEROTH && fieldWorld != MW_LOOK_FIELD_WORLD_NONE;
}

void Player::GetWorldLookEntry(uint8 world, uint8 slot, uint32& entry, uint16& permEnchant, uint16& tempEnchant) const
{
    _GetLookEntryFor(world, slot, slot < MW_APPEARANCE_SLOTS ? GetItemByPos(INVENTORY_SLOT_BAG_0, slot) : nullptr, entry, permEnchant, tempEnchant);
}

void Player::RefreshVisibleLooks(uint32 slotMask)
{
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        if (slotMask & (1u << slot))
            SetVisibleItemSlot(slot, GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
}

void Player::MarkLookFieldsForViewers(uint32 slotMask)
{
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
    {
        if (!(slotMask & (1u << slot)))
            continue;
        ForceValuesUpdateAtIndex(PLAYER_VISIBLE_ITEM_1_ENTRYID + slot * 2);
        ForceValuesUpdateAtIndex(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + slot * 2);
    }
}

void Player::SetShownIdentityWorld(uint8 world)
{
    if (world >= MAX_MW_WORLDS)
    {
        LOG_ERROR(MW_TRANSMOG_LOG, "Player::SetShownIdentityWorld: player {} ({}): world {} is not a world; nothing set", GetName(), GetGUID().ToString(), uint32(world));
        return;
    }
    if (world == m_mwShownIdentityWorld)
        return;                                                 // the combat flip calls it often
    uint8 const oldFieldWorld = GetLookFieldWorld();
    m_mwShownIdentityWorld = world;
    // 66h-Q1 (round 35): 0x550 carries the shown world, so a change owes the client one; the resync window sends it at most once per 250 ms (the
    // combat flip can call this often).  Not before the login's 0x550, which carries the world as it is then
    if (m_mwTransmogStateSentMS)
        m_mwTransmogResyncPending = true;
    uint8 const fieldWorld = GetLookFieldWorld();
    if (fieldWorld == oldFieldWorld)
        return;
    // The 19 slots in the new world's look, every field marked for every viewer whatever its stored value did (ADD 1: a viewer patched to another
    // world may hold a value the stored field never had), and the cached update dropped: a create built earlier this tick lacks D1.1's zero fields
    RefreshVisibleLooks();
    MarkLookFieldsForViewers();
    InvalidateValuesUpdateCache();
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::SetShownIdentityWorld: player {} ({}) shows world {}: the visible fields carry world {} (were {})", GetName(),
        GetGUID().ToString(), uint32(world), uint32(fieldWorld), uint32(oldFieldWorld));
}

void Player::PatchViewerLookFields(ByteBuffer& valuesUpdateBuf, BuildValuesCachePosPointers const& posPointers, Player* viewer) const
{
    if (!viewer || viewer == this || posPointers.other.empty())
        return;
    if (!HasViewerPatchableLookFields())
        return;                                                 // Azeroth: 0 is the lowest answer, nothing can differ; NONE: no look to swap
    uint8 const fieldWorld = GetLookFieldWorld();
    // The positions this update carries (D2: the core tracks all 38 for every player)
    int32 positions[MW_APPEARANCE_SLOTS][2];
    bool any = false;
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
    {
        for (uint8 field = 0; field < 2; ++field)
        {
            auto const itr = posPointers.other.find(uint16(PLAYER_VISIBLE_ITEM_1_ENTRYID + slot * 2 + field));
            positions[slot][field] = itr != posPointers.other.end() ? int32(itr->second) : -1;
            any = any || positions[slot][field] >= 0;
        }
    }
    if (!any)
        return;
    uint8 answer = sScriptMgr->GetViewerLookWorld(viewer, this, fieldWorld);
    // PLAN-66e1 D5 (rig only): .appearance viewerworld's answer for this viewer takes part like a module's (lowest wins)
    if (viewer->GetSelfTestViewerLookWorld() < answer)
        answer = viewer->GetSelfTestViewerLookWorld();
    if (answer == fieldWorld || answer >= MAX_MW_WORLDS)
        return;
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
    {
        if (positions[slot][0] < 0 && positions[slot][1] < 0)
            continue;
        uint32 entry = 0;
        uint16 permEnchant = 0;
        uint16 tempEnchant = 0;
        GetWorldLookEntry(answer, slot, entry, permEnchant, tempEnchant);
        if (positions[slot][0] >= 0)
            valuesUpdateBuf.put<uint32>(uint32(positions[slot][0]), entry);
        if (positions[slot][1] >= 0)
            valuesUpdateBuf.put<uint32>(uint32(positions[slot][1]), uint32(permEnchant) | (uint32(tempEnchant) << 16));
    }
}

bool Player::ApplyLooks(uint8 world, std::vector<MWLookChange> const& changes, uint8 cause, std::string* refusal)
{
    // Every refusal: one chat line for the player, the fixed reason first in refusal and the log line (errgate kinds)
    auto refuse = [&](char const* line, char const* why, std::string const& detail = std::string()) -> bool
    {
        if (cause != MW_LOOK_CAUSE_GM)                          // Lane Core N-c: a GM's refused apply answers the GM (the command's line), not the target
            ChatHandler(GetSession()).SendSysMessage(line);
        if (refusal)
            *refusal = detail.empty() ? std::string(why) : Acore::StringFormat("{}: {}", why, detail);
        LOG_INFO(MW_TRANSMOG_LOG, "Player::ApplyLooks refused ({}): player {} ({}) world {} cause {} changes {}{}{}", why, GetName(), GetGUID().ToString(),
            uint32(world), LookCauseName(cause), uint32(changes.size()), detail.empty() ? "" : ": ", detail);
        return false;
    };

    if (!m_mwAppearancesLoaded || m_mwInLookChangeHook)
        return refuse("You cannot do that right now.", m_mwInLookChangeHook ? "inside the change hook" : "not loaded");
    if (world >= MAX_MW_WORLDS)
        return refuse("That world has no appearances.", "no transmog in that world", Acore::StringFormat("world {}", uint32(world)));
    MWAppearanceHandler* handler = MWAppearance::GetHandler(world);
    if (!handler)
        return refuse("That world has no appearances.", "no transmog in that world", MWWorlds::GetWorldName(world));
    if (changes.size() > MW_APPEARANCE_SLOTS)
        return refuse("Too many changes.", "too many changes", Acore::StringFormat("{}", uint32(changes.size())));

    // E18 (5.5): validate every change first (66e-2: _CheckLookChange, shared with SaveOutfit)
    uint32 seen = 0;
    for (MWLookChange const& change : changes)
    {
        char const* line = nullptr;
        std::string detail;
        if (char const* why = _CheckLookChange(handler, change, seen, line, detail))
            return refuse(line, why, detail);
    }

    // All valid: memory, then the rows' dirty bits.  changedSlots: the rows whose value changed, and the slots a covering look was added to or taken from
    uint32 const coveredBefore = GetCoveredLookSlots(world);
    uint32 changedSlots = 0;
    for (MWLookChange const& change : changes)
    {
        MWAppliedLook next;
        if (change.op == MW_LOOK_OP_SET)
            next.item = change.item;
        else if (change.op == MW_LOOK_OP_HIDE)
            next.hidden = true;
        MWAppliedLook& row = m_mwApplied[world][change.slot];
        if (m_mwAppliedUnheld[world] & (1u << change.slot))
        {
            m_mwAppliedUnheld[world] &= ~(1u << change.slot);   // N3: the save rewrites or deletes the row the load did not hold
            m_mwAppliedDirty[world] |= 1u << change.slot;
        }
        if (row.item == next.item && row.hidden == next.hidden)
            continue;
        row = next;
        m_mwAppliedDirty[world] |= 1u << change.slot;
        changedSlots |= 1u << change.slot;
    }
    uint32 const rowSlots = changedSlots;
    changedSlots |= coveredBefore ^ GetCoveredLookSlots(world);

    if (rowSlots)
    {
        uint8 const fieldWorld = GetLookFieldWorld();
        if (world == fieldWorld)
            RefreshVisibleLooks(rowSlots);                      // SetVisibleItemSlot marks for the viewers itself (D1.2)
        else if (HasViewerPatchableLookFields())
            MarkLookFieldsForViewers(rowSlots);                 // D1.2: a viewer whose answer is this world needs these slots again
    }

    // E17: once per request and world, never with changedSlots 0; memory only (no re-entry: m_mwInLookChangeHook refuses an ApplyLooks inside it)
    if (changedSlots)
    {
        m_mwInLookChangeHook = true;
        handler->OnAppliedLooksChanged(this, changedSlots, cause);
        m_mwInLookChangeHook = false;
    }

    LOG_INFO(MW_TRANSMOG_LOG, "Player::ApplyLooks: player {} ({}) world {} cause {}: {} changes, rows changed 0x{:05X}, hook {} (slots 0x{:05X})", GetName(),
        GetGUID().ToString(), uint32(world), LookCauseName(cause), uint32(changes.size()), rowSlots, changedSlots ? "called" : "not called", changedSlots);
    SendTransmogState(cause == MW_LOOK_CAUSE_OUTFIT ? "outfit use" : "apply"); // clears any resync owed (S3): this one carries the state
    return true;
}

// E18 for one change (ApplyLooks' rules, 66e-1; SaveOutfit's, 66e-2): nullptr when valid
char const* Player::_CheckLookChange(MWAppearanceHandler const* handler, MWLookChange const& change, uint32& seen, char const*& line, std::string& detail) const
{
    if (change.slot >= MW_APPEARANCE_SLOTS || !(handler->GetSlotMask() & (1u << change.slot)))
    {
        line = "That world has no such appearance slot.";
        detail = Acore::StringFormat("slot {}", uint32(change.slot));
        return "not a slot of that world";
    }
    if (seen & (1u << change.slot))
    {
        line = "Each slot can change only once.";
        detail = Acore::StringFormat("slot {}", uint32(change.slot));
        return "a slot twice";
    }
    seen |= 1u << change.slot;
    if (change.op == MW_LOOK_OP_HIDE || change.op == MW_LOOK_OP_CLEAR)
        return nullptr;                                         // D804, Q20: always allowed in a valid slot, weapons too
    if (change.op != MW_LOOK_OP_SET)
    {
        line = "You cannot do that right now.";
        detail = Acore::StringFormat("slot {} op {}", uint32(change.slot), uint32(change.op));
        return "an unknown change";
    }
    detail = Acore::StringFormat("slot {} item {}", uint32(change.slot), change.item);
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(change.item);
    if (!proto)
    {
        line = "You have not collected that appearance.";
        return "no such item";
    }
    if (!HasLearnedAppearance(change.item))
    {
        line = "You have not collected that appearance.";
        return "not learned";
    }
    if (!(handler->GetItemSlotMask(proto) & (1u << change.slot)))
    {
        line = "That appearance does not fit that slot.";
        return "does not fit the slot";
    }
    if (!handler->IsLookOfferedTo(this, proto, change.slot))
    {
        line = "That appearance is not offered to you.";
        return "not offered";
    }
    detail.clear();
    return nullptr;
}

// 0x550 (7.2): u8 version, u32 learnedCount, u8 shownWorld, u8 worldCount; per world with a handler: u8 world, u32 slotMask, u32 coveredMask, u8 bodyLength,
// body, u8 appliedCount, per row u8 slot, u32 item, u8 flags (1 hidden), u32 preview; then u16 outfitCount and the outfits (66e-2, PLAN-66e2 D1, NIT 6);
// version 2 (66i-Q1, round 36): then the worn rows (below).  Every byte before the worn rows is version 1's, so a version 1 reader that stops after the
// outfits reads version 2 unchanged
void Player::SendTransmogState(char const* why)
{
    // 66i-Q1: MW_TRANSMOG_PREVIEW_NONE belongs to worn rows only; an applied or outfit row with it is sent as 0 (Item.dbc) and logged
    auto offeredPreview = [this](MWAppearanceHandler const* handler, ItemTemplate const* proto, uint8 world, uint8 slot, char const* row) -> uint32
    {
        uint32 const value = proto ? handler->GetPreviewValue(this, proto, slot) : 0u;
        if (value != MW_TRANSMOG_PREVIEW_NONE)
            return value;
        LOG_ERROR(MW_TRANSMOG_LOG, "Player::SendTransmogState: player {} ({}): world {}'s handler answered MW_TRANSMOG_PREVIEW_NONE for an {} row (slot {}, item {}); sent 0",
            GetName(), GetGUID().ToString(), uint32(world), row, uint32(slot), proto->ItemId);
        return 0u;
    };

    WorldPacket data(SMSG_MW_TRANSMOG_STATE, 64);
    data << uint8(MW_TRANSMOG_STATE_VERSION);
    data << uint32(GetLearnedAppearanceCount());
    data << uint8(m_mwShownIdentityWorld);
    size_t const worldCountPos = data.wpos();
    data << uint8(0);
    uint8 worldCount = 0;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
        if (!handler)
            continue;
        ++worldCount;
        data << uint8(world);
        data << uint32(handler->GetSlotMask());
        data << uint32(GetCoveredLookSlots(world));
        ByteBuffer body;
        handler->BuildPreviewBody(this, body);
        if (body.size() > MW_TRANSMOG_PREVIEW_BODY_MAX)
        {
            LOG_ERROR(MW_TRANSMOG_LOG, "Player::SendTransmogState: player {} ({}): world {}'s preview body is {} bytes; cut to {}", GetName(), GetGUID().ToString(),
                uint32(world), uint32(body.size()), MW_TRANSMOG_PREVIEW_BODY_MAX);
        }
        uint8 const bodyLength = uint8(std::min<size_t>(body.size(), MW_TRANSMOG_PREVIEW_BODY_MAX));
        data << bodyLength;
        if (bodyLength)
            data.append(body.contents(), bodyLength);
        size_t const appliedCountPos = data.wpos();
        data << uint8(0);
        uint8 applied = 0;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            MWAppliedLook const& look = m_mwApplied[world][slot];
            if (!look.IsSet())
                continue;
            ItemTemplate const* proto = look.item ? sObjectMgr->GetItemTemplate(look.item) : nullptr;
            data << uint8(slot);
            data << uint32(look.hidden ? 0u : look.item);
            data << uint8(look.hidden ? 1 : 0);
            data << uint32(offeredPreview(handler, proto, world, slot, "applied"));
            ++applied;
        }
        data.put<uint8>(appliedCountPos, applied);
    }
    data.put<uint8>(worldCountPos, worldCount);
    // 66e-2 (PLAN-66e2 D1; Lane Core NIT 6: u16, since 16 worlds x 20 outfits would wrap a u8): u16 outfitCount; per outfit u8 world, u8 index, cstring name, u32 icon, u8 slotCount, per named slot u8 slot, u32 item,
    // u8 flags (1 hidden), u32 preview.  An outfit of a world with no handler now (its module off) is kept but not sent
    size_t const outfitCountPos = data.wpos();
    data << uint16(0);
    uint16 outfitCount = 0;
    for (MWOutfit const& outfit : m_mwOutfits)
    {
        MWAppearanceHandler const* handler = MWAppearance::GetHandler(outfit.world);
        if (!handler)
            continue;
        ++outfitCount;
        data << uint8(outfit.world);
        data << uint8(outfit.index);
        data << outfit.name;
        data << uint32(outfit.icon);
        size_t const slotCountPos = data.wpos();
        data << uint8(0);
        uint8 slotCount = 0;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            if (!(outfit.namedMask & (1u << slot)))
                continue;
            MWAppliedLook const& look = outfit.slots[slot];
            ItemTemplate const* proto = look.item ? sObjectMgr->GetItemTemplate(look.item) : nullptr;
            data << uint8(slot);
            data << uint32(look.hidden ? 0u : look.item);
            data << uint8(look.hidden ? 1 : 0);
            data << uint32(offeredPreview(handler, proto, outfit.world, slot, "outfit"));
            ++slotCount;
        }
        data.put<uint8>(slotCountPos, slotCount);
    }
    data.put<uint16>(outfitCountPos, outfitCount);
    // 66i-Q1 (version 2): u8 wornWorldCount; per world with a handler, Azeroth excepted (its body is the worn item): u8 world, u8 wornCount; per row u8 slot,
    // u32 item (the WORN item, GetItemByPos: the wardrobe's "worn item" cell, not the shown look; the hide flags are not applied), u32 preview (the handler's
    // GetPreviewValue on it; MW_TRANSMOG_PREVIEW_NONE: this body draws nothing there).  Rows only for the world's look slots that hold a worn item
    size_t const wornWorldCountPos = data.wpos();
    data << uint8(0);
    uint8 wornWorlds = 0;
    uint32 wornRows = 0;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        if (world == MW_WORLD_AZEROTH)
            continue;
        MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
        if (!handler)
            continue;
        ++wornWorlds;
        data << uint8(world);
        size_t const wornCountPos = data.wpos();
        data << uint8(0);
        uint8 worn = 0;
        uint32 const slotMask = handler->GetSlotMask();
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            if (!(slotMask & (1u << slot)))
                continue;
            Item const* item = GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!item)
                continue;
            data << uint8(slot);
            data << uint32(item->GetEntry());
            data << uint32(handler->GetPreviewValue(this, item->GetTemplate(), slot));
            ++worn;
        }
        data.put<uint8>(wornCountPos, worn);
        wornRows += worn;
    }
    data.put<uint8>(wornWorldCountPos, wornWorlds);
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
    {
        Item const* item = GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        m_mwSentWornEntry[slot] = item ? item->GetEntry() : 0;
    }
    // The proof's read of what the client got (the client reads it from 66h on): one INFO line; the body as hex at DEBUG (Lane Core S2)
    LOG_INFO(MW_TRANSMOG_LOG, "Player::SendTransmogState: player {} ({}) sent SMSG_MW_TRANSMOG_STATE ({}), {} bytes, shown world {}, {} worlds, {} worn rows", GetName(),
        GetGUID().ToString(), why, uint32(data.size()), uint32(m_mwShownIdentityWorld), uint32(worldCount), wornRows);
    if (sLog->ShouldLog(MW_TRANSMOG_LOG, LogLevel::LOG_LEVEL_DEBUG))
    {
        std::string hex;
        hex.reserve(data.size() * 2);
        for (size_t i = 0; i < data.size(); ++i)
            hex += Acore::StringFormat("{:02X}", data.contents()[i]);
        LOG_DEBUG(MW_TRANSMOG_LOG, "Player::SendTransmogState: player {} ({}) SMSG_MW_TRANSMOG_STATE body: {}", GetName(), GetGUID().ToString(), hex);
    }
    SendDirectMessage(&data);
    uint32 const now = getMSTime();
    m_mwTransmogStateSentMS = now ? now : 1;
    m_mwTransmogResyncPending = false;
    m_mwTransmogResyncWhy = "resync";
}

void Player::NoteWornLookChange(uint8 slot, Item const* worn)
{
    if (!m_mwTransmogStateSentMS || slot >= MW_APPEARANCE_SLOTS)
        return;                                         // before the login 0x550 (which carries the worn rows), or not a look slot
    uint32 const entry = worn ? worn->GetEntry() : 0;
    if (m_mwSentWornEntry[slot] == entry || !(WornRowSlotMask() & (1u << slot)))
        return;                                         // the same item as sent (an apply's refresh, a swap of twins), or no worn row shows the slot
    if (!m_mwTransmogResyncPending)
        m_mwTransmogResyncWhy = "worn";
    m_mwTransmogResyncPending = true;                   // never sent here: the setter runs mid-swap and in the login load (UpdateTransmogStateResync sends)
}

void Player::RequestTransmogStateResync()
{
    if (!m_mwTransmogStateSentMS || getMSTimeDiff(m_mwTransmogStateSentMS, getMSTime()) >= MW_TRANSMOG_STATE_RESYNC_MS)
        SendTransmogState("resync");
    else
        m_mwTransmogResyncPending = true;
}

void Player::UpdateTransmogStateResync()
{
    if (m_mwTransmogResyncPending && getMSTimeDiff(m_mwTransmogStateSentMS, getMSTime()) >= MW_TRANSMOG_STATE_RESYNC_MS)
        SendTransmogState(m_mwTransmogResyncWhy);
}

// ======================================================================================================================================================
// MW-DEV 66e-2 (66e design 7.2 E7, E20, E21, D707, D717; PLAN-66e2 D1-D9 with Lane Core's notes): the outfits and the list.  An outfit is the
// character's, per world (20 each), never a class's: the class switch parks and restores 0x30 buttons with the rest of the bar (D2 (a)) and never
// touches an outfit.  The list is built per request from the learned map (no cache; 0x551 is one per 100 ms per session)
// ======================================================================================================================================================

namespace
{
    constexpr uint8 MW_TRANSMOG_LIST_VERSION = 1;               // SMSG_MW_TRANSMOG_LIST (0x552) mode 0, the page
    constexpr uint8 MW_TRANSMOG_STATUS_VERSION = 2;             // 0x552 mode 1, the status answer: 2 adds the world mask tail (66i-Q2)
    constexpr uint8 MW_TRANSMOG_LIST_MODE_PAGE = 0;
    constexpr uint8 MW_TRANSMOG_LIST_MODE_STATUS = 1;
    constexpr uint8 MW_TRANSMOG_LIST_SORT_NAME = 0;

    enum MWTransmogItemStatus : uint8                           // 0x552 mode 1 (E20)
    {
        MW_TRANSMOG_STATUS_NO_LOOK      = 0,                    // no world offers a look of it
        MW_TRANSMOG_STATUS_COLLECTED    = 1,
        MW_TRANSMOG_STATUS_NEW_LOOK     = 2,                    // not collected, and consuming it would teach a look (E6)
        MW_TRANSMOG_STATUS_ALL_KNOWN    = 3                     // not collected, but every look of it is known: consume refused
    };

    uint16 OutfitKey(uint8 world, uint8 index) { return uint16((uint16(world) << 8) | index); }

    // A name as the player sees it in lowercase (Lane Core D5: characters, not bytes); false when it is not valid UTF-8
    bool LowerName(std::string const& name, std::wstring& lowered)
    {
        if (!Utf8toWStr(name, lowered))
            return false;
        wstrToLower(lowered);
        return true;
    }

    void LogBodyHex(char const* what, Player const* player, WorldPacket const& data)
    {
        if (!sLog->ShouldLog(MW_TRANSMOG_LOG, LogLevel::LOG_LEVEL_DEBUG))
            return;
        std::string hex;
        hex.reserve(data.size() * 2);
        for (size_t i = 0; i < data.size(); ++i)
            hex += Acore::StringFormat("{:02X}", data.contents()[i]);
        LOG_DEBUG(MW_TRANSMOG_LOG, "Player::{}: player {} ({}) SMSG_MW_TRANSMOG_LIST body: {}", what, player->GetName(), player->GetGUID().ToString(), hex);
    }
}

void Player::_LoadOutfits(PreparedQueryResult outfits, PreparedQueryResult slots)
{
    m_mwOutfits.clear();
    m_mwOutfitsDirty.clear();
    if (outfits)
    {
        do
        {
            Field* fields = outfits->Fetch();
            MWOutfit outfit;
            outfit.world = fields[0].Get<uint8>();
            outfit.index = fields[1].Get<uint8>();
            outfit.name = fields[2].Get<std::string>();
            outfit.icon = fields[3].Get<uint32>();
            // A row out of range stays in the database untouched (never dirty).  An outfit of a world with no handler now is held, not offered (N3's rule)
            if (outfit.world >= MAX_MW_WORLDS || outfit.index >= MW_OUTFITS_PER_WORLD)
            {
                LOG_INFO(MW_TRANSMOG_LOG, "Player::_LoadOutfits: player {} ({}): outfit world {} index {} not held (out of range)", GetName(), GetGUID().ToString(),
                    uint32(outfit.world), uint32(outfit.index));
                continue;
            }
            m_mwOutfits.push_back(std::move(outfit));
        } while (outfits->NextRow());
    }
    std::sort(m_mwOutfits.begin(), m_mwOutfits.end(), [](MWOutfit const& a, MWOutfit const& b) { return OutfitKey(a.world, a.index) < OutfitKey(b.world, b.index); });
    uint32 slotRows = 0;
    if (slots)
    {
        do
        {
            Field* fields = slots->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint8 const index = fields[1].Get<uint8>();
            uint8 const slot = fields[2].Get<uint8>();
            uint32 const item = fields[3].Get<uint32>();
            bool const hidden = fields[4].Get<uint8>() != 0;
            MWOutfit* outfit = const_cast<MWOutfit*>(FindOutfit(world, index));
            MWAppearanceHandler const* handler = MWAppearance::GetHandler(world);
            // A slot row outside the world's slot mask, of an outfit not held, or a set row with no item is skipped (DEBUG); a held outfit of a world with
            // no handler keeps its slots as they are
            if (!outfit || slot >= MW_APPEARANCE_SLOTS || (handler && !(handler->GetSlotMask() & (1u << slot))) || (!hidden && item == 0))
            {
                LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LoadOutfits: player {} ({}): outfit world {} index {} slot {} item {} hidden {} skipped", GetName(),
                    GetGUID().ToString(), uint32(world), uint32(index), uint32(slot), item, uint32(hidden));
                continue;
            }
            outfit->slots[slot].item = hidden ? 0 : item;
            outfit->slots[slot].hidden = hidden;
            outfit->namedMask |= 1u << slot;
            ++slotRows;
        } while (slots->NextRow());
    }
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::_LoadOutfits: player {} ({}) has {} outfits, {} named slots", GetName(), GetGUID().ToString(), uint32(m_mwOutfits.size()), slotRows);
}

// In SaveToDB's transaction: each (world, index) changed since the last save, a delete included (Lane Core D4): its rows go, then come back when it
// still exists.  SaveToDB refuses before this while GetSaveBlockReason blocks, so the pairs stay dirty for the next allowed save
void Player::_SaveOutfits(CharacterDatabaseTransaction trans)
{
    if (m_mwOutfitsDirty.empty())
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (uint16 const key : m_mwOutfitsDirty)
    {
        uint8 const world = uint8(key >> 8);
        uint8 const index = uint8(key & 0xFF);
        for (CharacterDatabaseStatements const which : { CHAR_DEL_MW_OUTFIT_ONE, CHAR_DEL_MW_OUTFIT_SLOTS_ONE })
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(which);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, world);
            stmt->SetData(2, index);
            trans->Append(stmt);
        }
        MWOutfit const* outfit = FindOutfit(world, index);
        if (!outfit)
            continue;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_OUTFIT);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, world);
        stmt->SetData(2, index);
        stmt->SetData(3, outfit->name);
        stmt->SetData(4, outfit->icon);
        trans->Append(stmt);
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            if (!(outfit->namedMask & (1u << slot)))
                continue;
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_OUTFIT_SLOT);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, world);
            stmt->SetData(2, index);
            stmt->SetData(3, slot);
            stmt->SetData(4, outfit->slots[slot].hidden ? 0u : outfit->slots[slot].item);
            stmt->SetData(5, uint8(outfit->slots[slot].hidden ? 1 : 0));
            trans->Append(stmt);
        }
    }
    m_mwOutfitsDirty.clear();
}

MWOutfit const* Player::FindOutfit(uint8 world, uint8 index) const
{
    for (MWOutfit const& outfit : m_mwOutfits)
        if (outfit.world == world && outfit.index == index)
            return &outfit;
    return nullptr;
}

bool Player::SaveOutfit(uint8 world, uint8 index, std::string const& name, uint32 icon, std::vector<MWLookChange> const& slots, uint8 cause,
    std::string* refusal, uint8* savedIndex)
{
    auto refuse = [&](std::string const& line, char const* why, std::string const& detail = std::string()) -> bool
    {
        if (cause != MW_LOOK_CAUSE_GM)
            ChatHandler(GetSession()).SendSysMessage(line);
        if (refusal)
            *refusal = detail.empty() ? std::string(why) : Acore::StringFormat("{}: {}", why, detail);
        LOG_INFO(MW_TRANSMOG_LOG, "Player::SaveOutfit refused ({}): player {} ({}) world {} index {} cause {}{}{}", why, GetName(), GetGUID().ToString(),
            uint32(world), uint32(index), LookCauseName(cause), detail.empty() ? "" : ": ", detail);
        return false;
    };

    if (!m_mwAppearancesLoaded || m_mwInLookChangeHook)
        return refuse("You cannot do that right now.", m_mwInLookChangeHook ? "inside the change hook" : "not loaded");
    MWAppearanceHandler const* handler = world < MAX_MW_WORLDS ? MWAppearance::GetHandler(world) : nullptr;
    if (!handler)
        return refuse("That world has no appearances.", "no transmog in that world", Acore::StringFormat("world {}", uint32(world)));
    if (index >= MW_OUTFITS_PER_WORLD && index != MW_OUTFIT_INDEX_FIRST_FREE)
        return refuse("You have no such outfit.", "no such outfit index");
    if (slots.size() > MW_APPEARANCE_SLOTS)
        return refuse("Too many changes.", "too many changes", Acore::StringFormat("{}", uint32(slots.size())));

    // The name (Lane Core D5): trimmed, valid UTF-8, 1-31 characters, no control character, unique in the world without case
    std::string trimmed = name;
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t'))
        trimmed.pop_back();
    size_t const first = trimmed.find_first_not_of(" \t");
    trimmed = first == std::string::npos ? std::string() : trimmed.substr(first);
    std::wstring lowered;
    if (!LowerName(trimmed, lowered))
        return refuse("That name can't be used.", "a bad name", "not UTF-8");
    if (lowered.empty() || lowered.size() > MW_OUTFIT_NAME_MAX)
        return refuse("That name can't be used.", "a bad name", Acore::StringFormat("{} characters", uint32(lowered.size())));
    // C0 and C1 controls (Lane Core NIT 4).  The length counts UTF-16 units on Windows (a character outside the BMP counts 2): accepted
    for (wchar_t const c : lowered)
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F))
            return refuse("That name can't be used.", "a bad name", "a control character");

    uint32 inWorld = 0;
    uint8 firstFree = MW_OUTFIT_INDEX_FIRST_FREE;
    bool used[MW_OUTFITS_PER_WORLD] = { };
    for (MWOutfit const& outfit : m_mwOutfits)
    {
        if (outfit.world != world)
            continue;
        ++inWorld;
        if (outfit.index < MW_OUTFITS_PER_WORLD)
            used[outfit.index] = true;
    }
    for (uint8 i = 0; i < MW_OUTFITS_PER_WORLD && firstFree == MW_OUTFIT_INDEX_FIRST_FREE; ++i)
        if (!used[i])
            firstFree = i;
    uint8 const target = index == MW_OUTFIT_INDEX_FIRST_FREE ? firstFree : index;
    if (target == MW_OUTFIT_INDEX_FIRST_FREE)
        return refuse(Acore::StringFormat("You have {} outfits for {}.", uint32(MW_OUTFITS_PER_WORLD), MWWorlds::GetWorldName(world)), "too many outfits",
            Acore::StringFormat("{} held", inWorld));
    for (MWOutfit const& outfit : m_mwOutfits)
    {
        if (outfit.world != world || outfit.index == target)
            continue;
        std::wstring other;
        if (LowerName(outfit.name, other) && other == lowered)
            return refuse("You already have an outfit with that name.", "a name twice", Acore::StringFormat("index {}", uint32(outfit.index)));
    }
    if (icon && !sObjectMgr->GetItemTemplate(icon))
        return refuse("That icon can't be used.", "no such icon", Acore::StringFormat("item {}", icon));

    // The slots, as an apply (E18); a CLEAR slot is the same as one not named, so it is not stored
    MWOutfit outfit;
    outfit.world = world;
    outfit.index = target;
    outfit.name = trimmed;
    outfit.icon = icon;
    uint32 seen = 0;
    for (MWLookChange const& change : slots)
    {
        char const* line = nullptr;
        std::string detail;
        if (char const* why = _CheckLookChange(handler, change, seen, line, detail))
            return refuse(line, why, detail);
        if (change.op == MW_LOOK_OP_CLEAR)
            continue;
        outfit.slots[change.slot].item = change.op == MW_LOOK_OP_SET ? change.item : 0;
        outfit.slots[change.slot].hidden = change.op == MW_LOOK_OP_HIDE;
        outfit.namedMask |= 1u << change.slot;
    }

    bool const replaced = FindOutfit(world, target) != nullptr;
    m_mwOutfits.erase(std::remove_if(m_mwOutfits.begin(), m_mwOutfits.end(), [&](MWOutfit const& o) { return o.world == world && o.index == target; }),
        m_mwOutfits.end());
    m_mwOutfits.push_back(outfit);
    std::sort(m_mwOutfits.begin(), m_mwOutfits.end(), [](MWOutfit const& a, MWOutfit const& b) { return OutfitKey(a.world, a.index) < OutfitKey(b.world, b.index); });
    m_mwOutfitsDirty.insert(OutfitKey(world, target));
    if (savedIndex)
        *savedIndex = target;
    LOG_INFO(MW_TRANSMOG_LOG, "Player::SaveOutfit: player {} ({}) world {} index {} cause {}: {} '{}', icon {}, named slots 0x{:05X}", GetName(), GetGUID().ToString(),
        uint32(world), uint32(target), LookCauseName(cause), replaced ? "replaced as" : "saved as", trimmed, icon, outfit.namedMask);
    SendTransmogState("outfit save");
    return true;
}

bool Player::DeleteOutfit(uint8 world, uint8 index, uint8 cause, std::string* refusal)
{
    auto refuse = [&](char const* line, char const* why) -> bool
    {
        if (cause != MW_LOOK_CAUSE_GM)
            ChatHandler(GetSession()).SendSysMessage(line);
        if (refusal)
            *refusal = why;
        LOG_INFO(MW_TRANSMOG_LOG, "Player::DeleteOutfit refused ({}): player {} ({}) world {} index {} cause {}", why, GetName(), GetGUID().ToString(),
            uint32(world), uint32(index), LookCauseName(cause));
        return false;
    };
    if (!m_mwAppearancesLoaded || m_mwInLookChangeHook)
        return refuse("You cannot do that right now.", m_mwInLookChangeHook ? "inside the change hook" : "not loaded");
    if (world >= MAX_MW_WORLDS || !MWAppearance::GetHandler(world))                   // Lane Core NIT 7: as D4, a world with no transmog is not offered
        return refuse("That world has no appearances.", "no transmog in that world");
    if (!FindOutfit(world, index))
        return refuse("You have no such outfit.", "no such outfit");
    m_mwOutfits.erase(std::remove_if(m_mwOutfits.begin(), m_mwOutfits.end(), [&](MWOutfit const& o) { return o.world == world && o.index == index; }),
        m_mwOutfits.end());
    m_mwOutfitsDirty.insert(OutfitKey(world, index));
    LOG_INFO(MW_TRANSMOG_LOG, "Player::DeleteOutfit: player {} ({}) world {} index {} cause {}: deleted", GetName(), GetGUID().ToString(), uint32(world),
        uint32(index), LookCauseName(cause));
    SendTransmogState("outfit delete");
    return true;
}

bool Player::UseOutfit(uint8 world, uint8 index, uint8 source, uint8 cause, std::string* refusal)
{
    auto refuse = [&](std::string const& line, char const* why, std::string const& detail = std::string()) -> bool
    {
        if (cause != MW_LOOK_CAUSE_GM)
            ChatHandler(GetSession()).SendSysMessage(line);
        if (refusal)
            *refusal = detail.empty() ? std::string(why) : Acore::StringFormat("{}: {}", why, detail);
        LOG_INFO(MW_TRANSMOG_LOG, "Player::UseOutfit refused ({}): player {} ({}) world {} index {} source {} cause {}{}{}", why, GetName(), GetGUID().ToString(),
            uint32(world), uint32(index), uint32(source), LookCauseName(cause), detail.empty() ? "" : ": ", detail);
        return false;
    };
    if (!m_mwAppearancesLoaded || m_mwInLookChangeHook)
        return refuse("You cannot do that right now.", m_mwInLookChangeHook ? "inside the change hook" : "not loaded");
    MWAppearanceHandler const* handler = world < MAX_MW_WORLDS ? MWAppearance::GetHandler(world) : nullptr;
    if (!handler)
        return refuse("That world has no appearances.", "no transmog in that world", Acore::StringFormat("world {}", uint32(world)));
    MWOutfit const* outfit = FindOutfit(world, index);
    if (!outfit)
        return refuse("You have no such outfit.", "no such outfit");
    // E21 (Q10): a button or macro wears only the shown world's outfits; the window (source 0) any world's (D810)
    if (source == MW_OUTFIT_SOURCE_ACTION && world != GetShownIdentityWorld())
        return refuse(Acore::StringFormat("That outfit belongs to {}.", MWWorlds::GetWorldName(world)), "not the shown world",
            Acore::StringFormat("shown world {}", uint32(GetShownIdentityWorld())));

    // Every slot of the world: named ones set or hidden, the rest cleared (D707); a named item no longer learned is left as it is (E21)
    std::vector<MWLookChange> changes;
    uint32 skipped = 0;
    uint32 skippedSlots = 0;
    for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
    {
        if (!(handler->GetSlotMask() & (1u << slot)))
            continue;
        MWLookChange change;
        change.slot = slot;
        if (outfit->namedMask & (1u << slot))
        {
            MWAppliedLook const& look = outfit->slots[slot];
            if (look.hidden)
                change.op = MW_LOOK_OP_HIDE;
            else if (!HasLearnedAppearance(look.item) || !sObjectMgr->GetItemTemplate(look.item)   // NIT 5: a template gone is skipped the same way
                || !handler->IsLookOfferedTo(this, sObjectMgr->GetItemTemplate(look.item), slot))   // Lane RO (66g-2 Q5): no longer offered, e.g. a job change
            {
                ++skipped;
                skippedSlots |= 1u << slot;
                continue;
            }
            else
            {
                change.op = MW_LOOK_OP_SET;
                change.item = look.item;
            }
        }
        else
            change.op = MW_LOOK_OP_CLEAR;
        changes.push_back(change);
    }
    if (skipped)
        LOG_INFO(MW_TRANSMOG_LOG, "Player::UseOutfit skipped {} named slots (not learned, no template or not offered; slots 0x{:05X}): player {} ({}) world {} index {} '{}'",
            skipped, skippedSlots, GetName(), GetGUID().ToString(), uint32(world), uint32(index), outfit->name);
    std::string applyRefusal;
    if (!ApplyLooks(world, changes, cause == MW_LOOK_CAUSE_GM ? MW_LOOK_CAUSE_GM : MW_LOOK_CAUSE_OUTFIT, &applyRefusal))
    {
        if (refusal)
            *refusal = applyRefusal;
        return false;                                           // ApplyLooks sent its line and logged its reason
    }
    LOG_INFO(MW_TRANSMOG_LOG, "Player::UseOutfit worn (source {}, cause {}): player {} ({}) world {} index {} '{}'", uint32(source), LookCauseName(cause),
        GetName(), GetGUID().ToString(), uint32(world), uint32(index), outfit->name);
    return true;
}

// 0x552 mode 0 (E7, PLAN-66e2 D7): the learned items of world's slot that its handler offers, folded by look key, searched, sorted (stable, entry
// tiebreak) and paged: u8 version, u8 mode 0, u8 world, u8 slot, u16 offset, u16 total, u8 rows; per row u32 item, u32 lookKey, u8 source,
// u32 preview, cstring name, u8 more, more x cstring
void Player::SendTransmogListPage(uint8 world, uint8 slot, uint16 offset, uint8 count, uint8 sort, std::string const& search)
{
    struct Fold
    {
        uint32 lookKey = 0;
        std::vector<uint32> entries;                            // ascending
        uint32 newest = 0;
        uint32 shown = 0;                                       // the representative
        std::wstring sortName;
    };
    std::vector<Fold> folds;
    MWAppearanceHandler const* handler = world < MAX_MW_WORLDS ? MWAppearance::GetHandler(world) : nullptr;
    if (handler && slot < MW_APPEARANCE_SLOTS && (handler->GetSlotMask() & (1u << slot)))
    {
        std::unordered_map<uint32, size_t> byKey;
        std::vector<uint32> entries;
        entries.reserve(m_mwLearnedAppearances.size());
        for (auto const& [entry, row] : m_mwLearnedAppearances)     // source 8 (66c2's held import) included: learned for every reader (Lane Core's ruling 1)
            entries.push_back(entry);
        std::sort(entries.begin(), entries.end());
        for (uint32 const entry : entries)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
            if (!proto || !(handler->GetItemSlotMask(proto) & (1u << slot)) || !handler->IsLookOfferedTo(this, proto, slot))
                continue;
            uint32 const lookKey = handler->GetLookKey(proto, slot);
            auto [itr, added] = byKey.emplace(lookKey, folds.size());
            if (added)
            {
                folds.emplace_back();
                folds.back().lookKey = lookKey;
            }
            Fold& fold = folds[itr->second];
            fold.entries.push_back(entry);
            fold.newest = std::max(fold.newest, m_mwLearnedAppearances.at(entry).learnedAt);
        }
        // The search: a case-insensitive substring of any member's name (the fold matches as a whole)
        std::wstring needle;
        if (!search.empty() && LowerName(search, needle) && !needle.empty())
        {
            folds.erase(std::remove_if(folds.begin(), folds.end(), [&](Fold const& fold)
            {
                for (uint32 const entry : fold.entries)
                {
                    std::wstring name;
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
                    if (proto && LowerName(proto->Name1, name) && name.find(needle) != std::wstring::npos)
                        return false;
                }
                return true;
            }), folds.end());
        }
        uint32 const applied = GetAppearanceItem(world, slot);
        for (Fold& fold : folds)
        {
            fold.shown = std::find(fold.entries.begin(), fold.entries.end(), applied) != fold.entries.end() ? applied : fold.entries.front();
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(fold.shown);
            if (!proto || !LowerName(proto->Name1, fold.sortName))
                fold.sortName.clear();
        }
        if (sort == MW_TRANSMOG_LIST_SORT_NAME)
            std::stable_sort(folds.begin(), folds.end(), [](Fold const& a, Fold const& b) { return a.sortName != b.sortName ? a.sortName < b.sortName : a.shown < b.shown; });
        else
            std::stable_sort(folds.begin(), folds.end(), [](Fold const& a, Fold const& b) { return a.newest != b.newest ? a.newest > b.newest : a.shown < b.shown; });
    }

    uint16 const total = uint16(std::min<size_t>(folds.size(), 0xFFFF));
    uint8 const rows = offset >= total ? 0 : uint8(std::min<uint32>(std::min<uint32>(count, MW_TRANSMOG_LIST_PAGE_MAX), uint32(total - offset)));
    WorldPacket data(SMSG_MW_TRANSMOG_LIST, 16 + rows * 64);
    data << uint8(MW_TRANSMOG_LIST_VERSION);
    data << uint8(MW_TRANSMOG_LIST_MODE_PAGE);
    data << uint8(world);
    data << uint8(slot);
    data << uint16(offset);
    data << uint16(total);
    data << uint8(rows);
    for (uint8 i = 0; i < rows; ++i)
    {
        Fold const& fold = folds[offset + i];
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(fold.shown);
        data << uint32(fold.shown);
        data << uint32(fold.lookKey);
        data << uint8(m_mwLearnedAppearances.at(fold.shown).source);
        data << uint32(proto && handler ? handler->GetPreviewValue(this, proto, slot) : 0u);
        data << (proto ? proto->Name1 : std::string());
        std::vector<uint32> more;
        for (uint32 const entry : fold.entries)
            if (entry != fold.shown && more.size() < MW_TRANSMOG_LIST_MORE_MAX)
                more.push_back(entry);
        data << uint8(more.size());
        for (uint32 const entry : more)
        {
            ItemTemplate const* other = sObjectMgr->GetItemTemplate(entry);
            data << (other ? other->Name1 : std::string());
        }
    }
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::SendTransmogListPage: player {} ({}) world {} slot {} offset {} count {} sort {} search '{}': total {}, rows {}, {} bytes",
        GetName(), GetGUID().ToString(), uint32(world), uint32(slot), uint32(offset), uint32(count), uint32(sort), search, uint32(total), uint32(rows), uint32(data.size()));
    LogBodyHex("SendTransmogListPage", this, data);
    SendDirectMessage(&data);
}

// 0x552 mode 1 (E20; version 2, 66i-Q2): u8 version 2, u8 mode 1, u8 n; per item u32 item, u8 status (MWTransmogItemStatus); then the tail, n x u32
// worldMask in the same order (bit w: a look in world w; MWAppearance::GetLookWorldMask).  The mask is 0 exactly when the status is NO_LOOK (both
// come from the one mask).  A version 1 reader reads the entries and ignores the tail
void Player::SendTransmogItemStatus(std::vector<uint32> const& items)
{
    WorldPacket data(SMSG_MW_TRANSMOG_LIST, 3 + items.size() * 9);
    data << uint8(MW_TRANSMOG_STATUS_VERSION);
    data << uint8(MW_TRANSMOG_LIST_MODE_STATUS);
    data << uint8(items.size());
    std::vector<uint32> masks;
    masks.reserve(items.size());
    for (uint32 const entry : items)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        // 66i-Q2 N3: when 18.30c's play filter (D905) lands, drop the worlds this client does not play from the mask, as 21.1's list does
        uint32 const worldMask = proto ? MWAppearance::GetLookWorldMask(proto) : 0;
        uint8 status = MW_TRANSMOG_STATUS_NO_LOOK;
        if (worldMask != 0)
            status = HasLearnedAppearance(entry) ? MW_TRANSMOG_STATUS_COLLECTED : TeachesNewLook(proto) ? MW_TRANSMOG_STATUS_NEW_LOOK : MW_TRANSMOG_STATUS_ALL_KNOWN;
        data << uint32(entry);
        data << uint8(status);
        masks.push_back(worldMask);
    }
    for (uint32 const worldMask : masks)
        data << uint32(worldMask);
    LOG_DEBUG(MW_TRANSMOG_LOG, "Player::SendTransmogItemStatus: player {} ({}): {} items, {} bytes", GetName(), GetGUID().ToString(), uint32(items.size()), uint32(data.size()));
    LogBodyHex("SendTransmogItemStatus", this, data);
    SendDirectMessage(&data);
}
