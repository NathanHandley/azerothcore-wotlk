/*
 * Author: Nathan Handley (nathanhandley@protonmail.com)
 * Copyright (c) 2026 Nathan Handley + Automation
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

// MergedWorlds chunks W2a and W2b (research 19 section 5 row W2 as amended by R2.7, D588 step 2; the W2 contract, Lane RO's W3b-PLAN.md section 2 with
// addendum D1-D3; scratch\sW2 PLAN.md sections 2, 3.1-3.4 and 9, DESIGN-CHECK.md with its addendum).  A module's items into a class's carried inventory
// (the adoption, W2.4) and the rows of a class inventory that is not loaded (W2.7a).
//
// The adoption is three steps in ONE call stack on the player's own thread (mod-rowow: its session update, the world thread with the maps idle):
//   Prepare  checks, the mode (LOADED: the class's inventory is loaded, its objects placed in memory; ROWS: a class in no slot, rows only), the flush,
//            ONE read of the listed items, the inventory's rows (and, LOADED, their compare with memory), every item's place, and (LOADED) the
//            objects loaded into the plan.  Changes nothing (but Item::LoadFromDB's own fix-ups of an item's row).
//   Append   the rows of the placed items and (LOADED) the no-room mails into the caller's transaction (its row lock first; its own source-row deletes
//            after; the caller commits, waited for).
//   Finish   after that commit returned true: LOADED, every object to its planned place, the mails into memory; ROWS, the log line.
// W2b's helpers are file-local here (design check S6: W2b adds no Player.h declaration).
//
// Threads: the player's own.  The flush, the reads and the caller's commit block that thread.

#include "Bag.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "MailMgr.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerClassInventoryRows.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <unordered_set>

using MWClassInventoryRows::AppendSwitchRowLock;
using MWClassInventoryRows::ClassInventoryRow;
using MWClassInventoryRows::DescribeClassInventoryPlace;
using MWClassInventoryRows::ReadClassInventoryRows;

namespace
{
    // Design check S3, addendum C-2: Prepare refuses WAIT "the character database queue is busy" while the characters database's async queue holds
    // more than this many operations (the flush and the caller's commit would each wait behind all of them on the world thread).  mod-rowow keeps its
    // own copy, ROWOW_ADOPT_QUEUE_LIMIT (W3b phase B, 200), tested before its own flush: keep the two equal
    constexpr std::size_t MW_CARRIED_ADOPT_QUEUE_LIMIT = 200;

    // S3: the characters whose queue-busy WAIT has been logged and has not passed since (one line per character until the queue drains).  Prepare runs
    // on the player's own thread, so two maps' players may ask at once
    std::mutex AdoptQueueBusyLock;
    std::unordered_set<ObjectGuid::LowType> AdoptQueueBusyLogged;

    // The no-room mail's life (PLAN.md section 3.1: as the dormant mail, ten years: the mail system has no "never")
    // MW-DEV 18.27 1B: a kept mail by IsMWKeptMail (Mail.h), which this life, the GM stationery, MAIL_CHECK_MASK_COPIED and the self-sender make; keep them in step
    constexpr uint32 AdoptMailLifeDays = 3650;

    // A place of a carried inventory in mw_character_inventory's terms: (0, 19-22) a bag place, (0, 23-38) a backpack place, (bag guid, n) a place in a bag
    typedef std::pair<ObjectGuid::LowType, uint8> AdoptPlace;

    bool IsAdoptBagPlaceSlot(uint8 slot) { return slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END; }
    bool IsAdoptBackpackSlot(uint8 slot) { return slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END; }

    char const* AdoptModeName(MWClassInventoryAdoptMode mode)
    {
        switch (mode)
        {
            case MW_ADOPT_MODE_LOADED: return "LOADED";
            case MW_ADOPT_MODE_ROWS:   return "ROWS";
            default:                   return "NONE";
        }
    }

    // Prepare's step 6: what is where, from memory (LOADED) or the rows (ROWS), plus every place the plan has given out
    struct AdoptModel
    {
        std::map<AdoptPlace, ObjectGuid::LowType> occupant;                     // a place: the item there (a row, an object, a reserved row, a planned item)
        std::map<ObjectGuid::LowType, ItemTemplate const*> bagTemplate;         // the bag at each bag place, by its guid
        std::map<ObjectGuid::LowType, uint32> bagSize;
        ObjectGuid::LowType bagAt[MW_CARRIED_BAG_PLACES] = {};                  // the guid of the bag at bag place n, 0 none

        bool IsFree(AdoptPlace const& place) const { return occupant.find(place) == occupant.end(); }
        ObjectGuid::LowType Occupant(AdoptPlace const& place) const
        {
            auto itr = occupant.find(place);
            return itr == occupant.end() ? 0 : itr->second;
        }
        void AddBag(uint8 bagPlace, ObjectGuid::LowType guid, ItemTemplate const* proto, uint32 size)
        {
            bagAt[bagPlace] = guid;
            bagTemplate[guid] = proto;
            bagSize[guid] = size;
        }
        // Can the item go to this place of a bag at a bag place: within the bag's size and taken by the bag's family (ItemCanGoIntoBag)
        bool BagTakes(ObjectGuid::LowType bag, uint8 slot, ItemTemplate const* proto) const
        {
            auto sizeItr = bagSize.find(bag);
            auto protoItr = bagTemplate.find(bag);
            return sizeItr != bagSize.end() && protoItr != bagTemplate.end() && protoItr->second && slot < sizeItr->second &&
                ItemCanGoIntoBag(proto, protoItr->second);
        }
        // LOADED's fallback (PLAN.md section 3.1 step 6): the first free place an item may take: the backpack (23-38), then each bag place's bag in order,
        // each of its places in order
        bool FirstFree(ItemTemplate const* proto, AdoptPlace& place) const
        {
            for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            {
                if (IsFree(AdoptPlace(0, slot)))
                {
                    place = AdoptPlace(0, slot);
                    return true;
                }
            }
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
            {
                ObjectGuid::LowType const bag = bagAt[n];
                if (!bag)
                    continue;
                auto sizeItr = bagSize.find(bag);
                for (uint32 j = 0; sizeItr != bagSize.end() && j < sizeItr->second && j < MAX_BAG_SIZE; ++j)
                {
                    if (IsFree(AdoptPlace(bag, uint8(j))) && BagTakes(bag, uint8(j), proto))
                    {
                        place = AdoptPlace(bag, uint8(j));
                        return true;
                    }
                }
            }
            return false;
        }
    };
}

// W2.4 (contract change 4): the switch's row lock, for a caller's transaction (first in it).  The same statement as every class switch transaction, so a
// caller's commit orders with the switch's and the dormant mail's
void Player::AppendCarriedRowLock(CharacterDatabaseTransaction trans) const
{
    AppendSwitchRowLock(trans, GetGUID().GetCounter());
}

// W2.4 step 1 (W2b; PLAN.md section 3.1 "Prepare in detail" with DESIGN-CHECK.md S2, S3, N2).  Every refusal leaves the plan with no object and nothing
// in memory or the database changed; WAIT and UNSAVED log LOG_INFO server.mwclass, ERROR LOG_ERROR entities.player (one line each; the queue-busy WAIT
// once per character until the queue drains)
bool Player::PrepareAdoptClassInventoryItems(MWClassId cls, std::vector<MWClassInventoryAdoptItem> const& items, MWClassInventoryAdoptPlan& plan, std::string* refusal)
{
    plan = MWClassInventoryAdoptPlan();
    plan.cls = cls;
    plan.preparedAtMS = getMSTime();
    plan.className = sMWClassMgr->GetClassName(cls);
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    std::string const what = Acore::StringFormat("Player::PrepareAdoptClassInventoryItems: player {} ({}): class ({}, {}) {} not adopted, nothing changed: ", GetName(),
        lowGuid, uint32(cls.world), uint32(cls.id), plan.className);
    auto refuse = [&](MWClassInventoryAdoptRefusal kind, std::string const& text, bool log = true) -> bool
    {
        plan.Clear();               // the objects loaded so far (D1: the plan owns them)
        plan.placed.clear();
        plan.mailIds.clear();
        plan.subjects.clear();
        plan.bodies.clear();
        plan.refusal = kind;
        if (log)
        {
            if (kind == MW_ADOPT_ERROR)
                LOG_ERROR("entities.player", "{}{} ({} items listed)", what, text, uint32(items.size()));
            else
                LOG_INFO("server.mwclass", "{}{} ({} items listed)", what, text, uint32(items.size()));
        }
        if (refusal)
            *refusal = text;
        return false;
    };

    // (1) Checks with no I/O.  The gate of addendum C-3 (W2.3's, W2.7a's): in the world, not while loading, leaving or being teleported
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return refuse(MW_ADOPT_WAIT, "the character is entering or leaving the world");
    if (IsBeingTeleported())
        return refuse(MW_ADOPT_WAIT, "the character is being teleported");
    if (!m_mwClassSet.loaded || !cls.IsSet())
        return refuse(MW_ADOPT_ERROR, "no class set");
    if (!sMWClassMgr->GetClassInfo(cls))
        return refuse(MW_ADOPT_ERROR, "not a class of the registry");
    if (!sMWClassMgr->DoesClassUseClassInventory(cls))
        return refuse(MW_ADOPT_ERROR, "its world's handler gives it no class inventory (UsesClassInventory false)");
    uint32 key = 0;
    if (!GetClassInventoryKey(cls, key))
    {
        uint32 records = 0;
        for (MWClassRecordRow const& record : m_mwClassSet.records)
            if (record.world == cls.world && record.classId == cls.id)
                ++records;
        return refuse(MW_ADOPT_ERROR, Acore::StringFormat("its key cannot be told ({} records of the class)", records));
    }
    plan.key = key;
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse(MW_ADOPT_WAIT, "a class switch is waiting or running");
    if (items.empty())
        return refuse(MW_ADOPT_ERROR, "the list is empty");

    // The list: guids non-zero and unique; a home is bag 0 with slot 19-38, or a list item whose own home is a bag place (bag 0, 19-22) and a place below
    // MAX_BAG_SIZE in it; bag 0 and slot 0 is no home
    std::map<ObjectGuid::LowType, std::size_t> indexOf;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        if (!items[i].itemGuid)
            return refuse(MW_ADOPT_ERROR, "item guid 0 in the list");
        if (!indexOf.emplace(items[i].itemGuid, i).second)
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} is listed twice", items[i].itemGuid));
    }
    for (MWClassInventoryAdoptItem const& item : items)
    {
        if (!item.bagGuid)
        {
            if (item.slot != 0 && !IsAdoptBagPlaceSlot(item.slot) && !IsAdoptBackpackSlot(item.slot))
                return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {}'s home (bag 0, slot {}) is no carried place", item.itemGuid, uint32(item.slot)));
            continue;
        }
        auto bagItr = indexOf.find(item.bagGuid);
        if (bagItr == indexOf.end() || items[bagItr->second].bagGuid != 0 || !IsAdoptBagPlaceSlot(items[bagItr->second].slot))
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} names bag {}, which is not a bag place item of the list", item.itemGuid, item.bagGuid));
        if (item.slot >= MAX_BAG_SIZE)
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {}'s home (bag {}, slot {}) is no carried place", item.itemGuid, item.bagGuid, uint32(item.slot)));
    }

    // (2) The mode: the class's inventory loaded now (whatever slot it is in) -> LOADED; a seated class whose inventory is not loaded -> WAIT; else ROWS
    uint8 const inventory = GetCarriedInventoryOfClass(cls);
    if (inventory < MW_CARRIED_INVENTORY_COUNT)
    {
        plan.mode = MW_ADOPT_MODE_LOADED;
        plan.inventory = inventory;
        char const* borrowedBy = nullptr;
        if (AreCarriedSlotsBorrowed(&borrowedBy))
            return refuse(MW_ADOPT_WAIT, Acore::StringFormat("the inventories are frozen: {}", borrowedBy ? borrowedBy : "?"));
    }
    else
    {
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls)
                return refuse(MW_ADOPT_WAIT, "the class is in a slot but its inventory is not loaded until the next login or class switch");
        plan.mode = MW_ADOPT_MODE_ROWS;
    }
    bool const loadedMode = plan.mode == MW_ADOPT_MODE_LOADED;

    // Design check S3: the surge.  The flush below and the caller's commit each wait for the whole characters async queue (one worker); while it is long,
    // WAIT (logged once per character until it passes)
    {
        std::size_t const queued = CharacterDatabase.QueueSize();
        std::lock_guard<std::mutex> guard(AdoptQueueBusyLock);
        if (queued > MW_CARRIED_ADOPT_QUEUE_LIMIT)
        {
            bool const first = AdoptQueueBusyLogged.insert(lowGuid).second;
            return refuse(MW_ADOPT_WAIT, Acore::StringFormat("the character database queue is busy ({} operations, the limit {})", uint32(queued),
                uint32(MW_CARRIED_ADOPT_QUEUE_LIMIT)), first);
        }
        if (AdoptQueueBusyLogged.erase(lowGuid))
            LOG_INFO("server.mwclass", "Player::PrepareAdoptClassInventoryItems: player {} ({}): the character database queue is no longer busy ({} operations)", GetName(),
                lowGuid, uint32(queued));
    }

    // (3) The flush: everything queued for the character before this is written (one CharacterDatabase worker: World.cpp refuses more)
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }

    // (4) The listed items, where each is: ONE integer-only read (S3) of up to MW_ADOPT_ITEM_READ_BATCH guids (a longer list: one read per batch).  The
    // results are kept so their fields stay valid for Item::LoadFromDB below
    std::vector<PreparedQueryResult> results;
    std::map<ObjectGuid::LowType, Field*> fieldsOf;
    for (std::size_t start = 0; start < items.size(); start += MW_ADOPT_ITEM_READ_BATCH)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_ADOPT_ITEM);
        for (uint32 b = 0; b < MW_ADOPT_ITEM_READ_BATCH; ++b)
            stmt->SetData(uint8(b), start + b < items.size() ? uint32(items[start + b].itemGuid) : uint32(0));
        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            do
            {
                Field* fields = result->Fetch();
                fieldsOf[fields[11].Get<uint32>()] = fields;
            } while (result->NextRow());
            results.push_back(result);
        }
    }
    std::vector<ItemTemplate const*> protos(items.size(), nullptr);
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        ObjectGuid::LowType const itemGuid = items[i].itemGuid;
        auto fieldsItr = fieldsOf.find(itemGuid);
        if (fieldsItr == fieldsOf.end())
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} does not exist", itemGuid));
        Field* fields = fieldsItr->second;
        uint32 const entry = fields[12].Get<uint32>();
        uint32 const owner = fields[13].Get<uint32>();
        if (owner != lowGuid)
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} belongs to character {}", itemGuid, owner));
        protos[i] = sObjectMgr->GetItemTemplate(entry);
        if (!protos[i])
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} (entry {}) has no item template", itemGuid, entry));
        static char const* const placeNames[8] = { "the slots or bags", "a world item row", "the inbox", "a mail", "the bank of account", "the bank of guild",
            "auction", "a class's carried inventory" };
        for (uint8 p = 0; p < 8; ++p)
        {
            if (fields[14 + p].IsNull())
                continue;
            uint64 const holder = fields[14 + p].Get<uint64>();
            if (p == 4 || p == 5 || p == 6)
                return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} is in {} {}", itemGuid, placeNames[p], holder));
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} is in {} of character {}", itemGuid, placeNames[p], holder));
        }
        if (_IsItemGuidLoadedAnywhere(itemGuid))
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} is loaded in memory", itemGuid));
        // A bag place takes a bag only (as ReadClassInventoryRows reads one): a list item homed at a bag place must be an INVTYPE_BAG (design check M2)
        if (!items[i].bagGuid && IsAdoptBagPlaceSlot(items[i].slot) && protos[i]->InventoryType != INVTYPE_BAG)
            return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} (entry {})'s home is bag place {} but it is not a bag (InventoryType {})", itemGuid, entry,
                uint32(items[i].slot - INVENTORY_SLOT_BAG_START), uint32(protos[i]->InventoryType)));
    }

    // (5) The inventory's rows, strictly read (a bad row refuses the class whole)
    std::vector<ClassInventoryRow> rows;
    std::string problem;
    if (!ReadClassInventoryRows(lowGuid, cls.world, key, rows, problem))
        return refuse(MW_ADOPT_ERROR, "the class inventory's rows cannot be read: " + problem);

    AdoptModel model;
    if (loadedMode)
    {
        // LOADED: memory (every object of the inventory at its saved place, plus the reserved places) against the rows (design check S2: this compare is
        // the whole "unsaved" test; no clause on the save queue).  A queued CHANGED item at its own row's place compares equal: its save deletes and
        // re-inserts that same row.  Equal, the rows are also the occupancy below
        MWCarriedInventory const& target = m_mwInventories[inventory];
        std::set<std::tuple<ObjectGuid::LowType, ObjectGuid::LowType, uint8>> inMemory;
        uint32 broken = 0;
        ForEachCarriedItem(uint8(1u << inventory), [&](Item* item, uint8 /*inv*/)
        {
            uint8 itemInventory = 0;
            ObjectGuid::LowType bag = 0;
            uint8 slot = 0;
            if (_GetCarriedInventoryDBPosition(item, itemInventory, bag, slot) != MW_CARRIED_ROW_CARRIED || itemInventory != inventory)
                ++broken;
            else
                inMemory.emplace(item->GetGUID().GetCounter(), bag, slot);
        });
        for (auto const& reserved : target.reserved)
            inMemory.emplace(ObjectGuid::LowType(reserved.second.first), ObjectGuid::LowType(reserved.first.first), reserved.first.second);
        std::set<std::tuple<ObjectGuid::LowType, ObjectGuid::LowType, uint8>> inRows;
        for (ClassInventoryRow const& row : rows)
            inRows.emplace(ObjectGuid::LowType(row.item), ObjectGuid::LowType(row.bag), row.slot);
        uint32 differ = broken;
        for (auto const& place : inMemory)
            differ += inRows.count(place) ? 0 : 1;
        for (auto const& place : inRows)
            differ += inMemory.count(place) ? 0 : 1;
        if (differ)
            return refuse(MW_ADOPT_UNSAVED, Acore::StringFormat("unsaved: the class inventory's rows differ from memory ({} places): save and try again", differ));

        // The occupancy: memory as it is (equal to the rows), its bags by their objects
        bool const selected = inventory == m_mwSelectedInventory;
        for (auto const& place : inMemory)
            model.occupant[AdoptPlace(std::get<1>(place), std::get<2>(place))] = std::get<0>(place);
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            Item* bagItem = selected ? m_items[INVENTORY_SLOT_BAG_START + n] : target.heldBags[n];
            if (Bag* bag = bagItem ? bagItem->ToBag() : nullptr)
                model.AddBag(n, bag->GetGUID().GetCounter(), bag->GetTemplate(), bag->GetBagSize());
        }
    }
    else
    {
        // ROWS: the rows (no memory: the inventory is not loaded); a bag place row's bag by its template
        for (ClassInventoryRow const& row : rows)
        {
            model.occupant[AdoptPlace(row.bag, row.slot)] = row.item;
            if (!row.bag && IsAdoptBagPlaceSlot(row.slot))
                if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(row.entry))
                    model.AddBag(uint8(row.slot - INVENTORY_SLOT_BAG_START), row.item, proto, proto->ContainerSlots);
        }
    }

    // (6) The places.  No world rule, unique count, quest or can-store test (D306: places only).  D2: first in list order wins a home; LOADED, a later
    // claimant or a taken home goes to the first free place (else the mail), ROWS refuses WAIT "places taken".  Homes are given out before any fallback
    // (a moved item never takes a later item's free home)
    plan.placed.assign(items.size(), MWClassInventoryAdoptPlaced());
    std::vector<bool> decided(items.size(), false);
    std::vector<bool> asItem(items.size(), false);          // a bag that found no bag place: placed as an item (its contents then have no home)
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        plan.placed[i].itemGuid = items[i].itemGuid;
        plan.placed[i].itemEntry = protos[i]->ItemId;
    }
    auto takenText = [&](std::size_t i, AdoptPlace const& home) -> std::string
    {
        ObjectGuid::LowType const other = model.Occupant(home);
        if (indexOf.count(other))
            return Acore::StringFormat("places taken: items {} and {} name one home ({})", other, items[i].itemGuid, DescribeClassInventoryPlace(home.first, home.second));
        return Acore::StringFormat("places taken: item {}'s home ({}) holds item {}", items[i].itemGuid, DescribeClassInventoryPlace(home.first, home.second), other);
    };
    auto give = [&](std::size_t i, AdoptPlace const& place, MWClassInventoryAdoptOutcome outcome)
    {
        plan.placed[i].outcome = outcome;
        plan.placed[i].bagGuid = place.first;
        plan.placed[i].slot = place.second;
        model.occupant[place] = items[i].itemGuid;
        decided[i] = true;
    };
    // The bags at their home bag places
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        if (items[i].bagGuid || !IsAdoptBagPlaceSlot(items[i].slot))
            continue;
        AdoptPlace const home(0, items[i].slot);
        if (model.IsFree(home))
        {
            give(i, home, MW_ADOPT_HOME);
            model.AddBag(uint8(items[i].slot - INVENTORY_SLOT_BAG_START), items[i].itemGuid, protos[i], protos[i]->ContainerSlots);
        }
        else if (!loadedMode)
            return refuse(MW_ADOPT_WAIT, takenText(i, home));
    }
    // LOADED: a bag whose bag place is taken goes to another empty bag place, else it is an item
    for (std::size_t i = 0; i < items.size() && loadedMode; ++i)
    {
        if (decided[i] || items[i].bagGuid || !IsAdoptBagPlaceSlot(items[i].slot))
            continue;
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && !decided[i]; ++n)
        {
            AdoptPlace const place(0, uint8(INVENTORY_SLOT_BAG_START + n));
            if (model.IsFree(place))
            {
                give(i, place, MW_ADOPT_MOVED);
                model.AddBag(n, items[i].itemGuid, protos[i], protos[i]->ContainerSlots);
            }
        }
        if (!decided[i])
            asItem[i] = true;
    }
    // Every other item at its home: a backpack place, or a place of a list bag that is at a bag place now
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        if (decided[i])
            continue;
        AdoptPlace const home(items[i].bagGuid, items[i].slot);
        bool const hasHome = asItem[i] ? false : (items[i].bagGuid ? true : IsAdoptBackpackSlot(items[i].slot));
        if (!hasHome)
        {
            if (!loadedMode)
                return refuse(MW_ADOPT_WAIT, Acore::StringFormat("places taken: item {} has no home place", items[i].itemGuid));
            continue;
        }
        if (items[i].bagGuid && !model.BagTakes(items[i].bagGuid, items[i].slot, protos[i]))
        {
            if (!loadedMode)
                return refuse(MW_ADOPT_WAIT, Acore::StringFormat("places taken: item {}'s home is past bag {}'s {} places, or does not take it", items[i].itemGuid,
                    items[i].bagGuid, model.bagSize.count(items[i].bagGuid) ? model.bagSize[items[i].bagGuid] : 0));
            continue;
        }
        if (!model.IsFree(home))
        {
            if (!loadedMode)
                return refuse(MW_ADOPT_WAIT, takenText(i, home));
            continue;
        }
        give(i, home, MW_ADOPT_HOME);
    }
    // LOADED: the rest to the first free place, else the mail (12 items a mail)
    uint32 mailedCount = 0;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        if (decided[i])
            continue;
        AdoptPlace place;
        if (model.FirstFree(protos[i], place))
            give(i, place, MW_ADOPT_MOVED);
        else
        {
            plan.placed[i].outcome = MW_ADOPT_MAILED;
            plan.placed[i].bagGuid = 0;
            plan.placed[i].slot = 0;
            plan.placed[i].mailIndex = mailedCount / MAX_MAIL_ITEMS;
            ++mailedCount;
            decided[i] = true;
        }
    }

    // (7) LOADED: the objects (D1: the core loads them; the plan owns them until Finish), as PrepareClassEquipmentMail loads its items
    if (loadedMode)
    {
        plan.objects.reserve(items.size());
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            Item* object = NewItemOrBag(protos[i]);
            if (!object->LoadFromDB(items[i].itemGuid, GetGUID(), fieldsOf[items[i].itemGuid], protos[i]->ItemId))
            {
                delete object;
                return refuse(MW_ADOPT_ERROR, Acore::StringFormat("item {} could not be loaded", items[i].itemGuid));
            }
            plan.objects.push_back(object);
            if (object->IsRefundable() || object->IsBOPTradable())
                LOG_INFO("server.mwclass", "Player::PrepareAdoptClassInventoryItems: player {} ({}): item {} (entry {}) is refundable or tradeable as bind on pickup: "
                    "that state ends in the class inventory", GetName(), lowGuid, items[i].itemGuid, protos[i]->ItemId);
        }
        if (mailedCount)
        {
            std::string const owner = Acore::StringFormat("{} {}", MWWorlds::GetWorldName(cls.world), plan.className);
            uint32 const mailCount = (mailedCount + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS;
            plan.mailIds.assign(mailCount, 0);
            for (uint32& mailId : plan.mailIds)
                mailId = sObjectMgr->GenerateMailID();
            plan.deliverTime = GameTime::GetGameTime().count();
            plan.expireTime = plan.deliverTime + time_t(AdoptMailLifeDays) * DAY;
            plan.subjects.assign(mailCount, std::string());
            plan.bodies.assign(mailCount, std::string());
            for (uint32 m = 0; m < mailCount; ++m)
            {
                plan.subjects[m] = mailCount > 1 ? Acore::StringFormat("Your {}'s bags had no room ({} of {})", owner, m + 1, mailCount)
                    : Acore::StringFormat("Your {}'s bags had no room", owner);
                plan.bodies[m] = Acore::StringFormat("These things were brought to your {}'s bags and found no room there. This mail does not expire.", owner);
            }
        }
    }
    // D306: an item of another world in this class's inventory is placed (places only) and logged
    for (std::size_t i = 0; i < items.size(); ++i)
        if (protos[i]->World != cls.world)
            LOG_INFO("server.mwclass", "Player::PrepareAdoptClassInventoryItems: player {} ({}): item {} (entry {}) is of world {}, not of the class's world {}: placed all the same "
                "(D306: the adoption places only)", GetName(), lowGuid, items[i].itemGuid, protos[i]->ItemId, uint32(protos[i]->World), uint32(cls.world));

    plan.refusal = MW_ADOPT_OK;
    LOG_DEBUG("server.mwclass", "Player::PrepareAdoptClassInventoryItems: player {} ({}): class ({}, {}) {} key {}: mode {}, inventory {}, {} items, {} mailed in {} mails",
        GetName(), lowGuid, uint32(cls.world), uint32(cls.id), plan.className, key, AdoptModeName(plan.mode), uint32(plan.inventory), uint32(items.size()), mailedCount,
        uint32(plan.mailIds.size()));
    return true;
}

// W2.4 step 2 (W2b).  Design check N3: a plan Prepare did not accept appends nothing, with one error line.  Into the caller's transaction (its row lock
// first): the rows of the placed items, bags first, then backpack items, then bag contents; LOADED, the no-room mails and their items BY VALUE (D3: the
// item keeps its guid and owner; mail_items' key is the item guid).  The caller deletes its source rows in the same transaction and commits, waited for
void Player::AppendAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan, CharacterDatabaseTransaction trans)
{
    if (plan.refusal != MW_ADOPT_OK || plan.mode == MW_ADOPT_MODE_NONE)
    {
        LOG_ERROR("entities.player", "Player::AppendAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was not accepted by Prepare (refusal {}, mode {}); "
            "nothing appended", GetName(), GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className, uint32(plan.refusal), uint32(plan.mode));
        return;
    }
    if (plan.appended || plan.finished)
    {
        LOG_ERROR("entities.player", "Player::AppendAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was appended already; nothing appended again",
            GetName(), GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className);
        return;
    }
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    auto appendRow = [&](MWClassInventoryAdoptPlaced const& placed)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CARRIED_ITEM);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, plan.cls.world);
        stmt->SetData(2, plan.key);
        stmt->SetData(3, uint32(placed.bagGuid));
        stmt->SetData(4, placed.slot);
        stmt->SetData(5, uint32(placed.itemGuid));
        trans->Append(stmt);
    };
    for (uint8 pass = 0; pass < 3; ++pass)
    {
        for (MWClassInventoryAdoptPlaced const& placed : plan.placed)
        {
            if (placed.outcome == MW_ADOPT_MAILED)
                continue;
            uint8 const kind = placed.bagGuid ? 2 : (IsAdoptBagPlaceSlot(placed.slot) ? 0 : 1);
            if (kind == pass)
                appendRow(placed);
        }
    }
    if (plan.mode == MW_ADOPT_MODE_LOADED)
    {
        for (uint32 m = 0; m < uint32(plan.mailIds.size()); ++m)
        {
            uint8 index = 0;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL);
            stmt->SetData(index, plan.mailIds[m]);
            stmt->SetData(++index, uint8(MAIL_NORMAL));
            stmt->SetData(++index, int8(MAIL_STATIONERY_GM));
            stmt->SetData(++index, uint16(0));
            stmt->SetData(++index, lowGuid);
            stmt->SetData(++index, lowGuid);
            stmt->SetData(++index, m < plan.subjects.size() ? plan.subjects[m] : std::string());
            stmt->SetData(++index, m < plan.bodies.size() ? plan.bodies[m] : std::string());
            stmt->SetData(++index, true);
            stmt->SetData(++index, uint32(plan.expireTime));
            stmt->SetData(++index, uint32(plan.deliverTime));
            stmt->SetData(++index, uint32(0));
            stmt->SetData(++index, uint32(0));
            stmt->SetData(++index, uint8(MAIL_CHECK_MASK_COPIED));
            trans->Append(stmt);
        }
        for (MWClassInventoryAdoptPlaced const& placed : plan.placed)
        {
            if (placed.outcome != MW_ADOPT_MAILED || placed.mailIndex >= plan.mailIds.size())
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL_ITEM);
            stmt->SetData(0, plan.mailIds[placed.mailIndex]);
            stmt->SetData(1, uint32(placed.itemGuid));
            stmt->SetData(2, lowGuid);
            trans->Append(stmt);
        }
    }
    plan.appended = true;
}

// W2.4 step 3 (W2b; PLAN.md section 3.1 "Finish (LOADED)", the loader's pattern, with DESIGN-CHECK.md M1, M4, S1).  Only after the caller's commit returned
// true, in Prepare's call stack.  Design check N3 as Append
void Player::FinishAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan)
{
    if (plan.refusal != MW_ADOPT_OK || plan.mode == MW_ADOPT_MODE_NONE)
    {
        LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was not accepted by Prepare (refusal {}, mode {}); "
            "nothing done", GetName(), GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className, uint32(plan.refusal), uint32(plan.mode));
        return;
    }
    if (!plan.appended || plan.finished)
    {
        LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was {}; nothing done", GetName(),
            GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className, plan.finished ? "finished already" : "never appended");
        return;
    }
    plan.finished = true;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    uint32 const elapsed = GetMSTimeDiffToNow(plan.preparedAtMS);
    uint32 home = 0, moved = 0, mailed = 0;
    std::string itemText;
    for (MWClassInventoryAdoptPlaced const& placed : plan.placed)
    {
        if (placed.outcome == MW_ADOPT_MAILED)
        {
            ++mailed;
            itemText += Acore::StringFormat("{}{} ({}) mailed {}", itemText.empty() ? "" : ", ", placed.itemGuid, placed.itemEntry, placed.mailIndex);
            continue;
        }
        ++(placed.outcome == MW_ADOPT_HOME ? home : moved);
        itemText += Acore::StringFormat("{}{} ({}) at {}{}", itemText.empty() ? "" : ", ", placed.itemGuid, placed.itemEntry,
            DescribeClassInventoryPlace(placed.bagGuid, placed.slot), placed.outcome == MW_ADOPT_MOVED ? " (moved)" : "");
    }
    std::string const summary = Acore::StringFormat("Player::FinishAdoptClassInventoryItems: player {} ({}): class ({}, {}) {} key {} mode {}: {} items ({} home, {} moved, {} mailed "
        "in {} mails), ms={}", GetName(), lowGuid, uint32(plan.cls.world), uint32(plan.cls.id), plan.className, plan.key, AdoptModeName(plan.mode), uint32(plan.placed.size()),
        home, moved, mailed, uint32(plan.mailIds.size()), elapsed);

    if (plan.mode == MW_ADOPT_MODE_ROWS)
    {
        // ROWS: the rows are the inventory (the class is in no slot); nothing in memory
        LOG_INFO("server.mwclass", "{}; items: {}", summary, itemText);
        return;
    }

    // LOADED.  The inventory is the one Prepare planned for (one call stack: it cannot have changed)
    uint8 const inventory = plan.inventory;
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || inventory == MW_CARRIED_INVENTORY_SHARED || GetCarriedInventoryOfClass(plan.cls) != inventory ||
        plan.objects.size() != plan.placed.size())
    {
        LOG_ERROR("entities.player", "{}: the class inventory is no longer loaded as inventory {} (or the plan has {} objects); the objects are dropped from memory, the "
            "committed rows and mails load at the next login; items: {}", summary, uint32(inventory), uint32(plan.objects.size()), itemText);
        plan.Clear();
        return;
    }
    bool const selected = inventory == m_mwSelectedInventory;
    MWCarriedInventory& target = m_mwInventories[inventory];
    uint8 const holderAddress = GetCarriedHolderAddress(inventory);

    // The bag at bag place n now (a pre-existing one, or one of the plan's placed above)
    auto bagAtPlace = [&](uint8 n) -> Bag*
    {
        Item* bagItem = selected ? m_items[INVENTORY_SLOT_BAG_START + n] : target.heldBags[n];
        return bagItem ? bagItem->ToBag() : nullptr;
    };
    // A place in mw_character_inventory's terms -> the address the stock store takes (bag byte, slot); false: no such place in memory now
    auto addressOf = [&](AdoptPlace const& place, uint8& bagAddress, uint8& slot) -> bool
    {
        if (!place.first)
        {
            if (!IsAdoptBackpackSlot(place.second))
                return false;
            bagAddress = selected ? uint8(INVENTORY_SLOT_BAG_0) : holderAddress;
            slot = selected ? place.second : uint8(place.second - INVENTORY_SLOT_ITEM_START);
            return selected || target.holder != nullptr;
        }
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            Bag* bag = bagAtPlace(n);
            if (bag && bag->GetGUID().GetCounter() == place.first)
            {
                bagAddress = selected ? uint8(INVENTORY_SLOT_BAG_START + n) : GetCarriedBagAddress(inventory, n);
                slot = place.second;
                return place.second < bag->GetBagSize();
            }
        }
        return false;
    };
    std::set<Item*> ownObjects(plan.objects.begin(), plan.objects.end());
    ownObjects.erase(nullptr);
    // Design check M4: a pre-existing container (a bag of the inventory, the holder) gets back the state it had before the first store into it
    std::map<Item*, ItemUpdateState> priorState;
    auto noteContainer = [&](uint8 bagAddress)
    {
        if (bagAddress == INVENTORY_SLOT_BAG_0)
            return;
        Bag* container = GetBagByPos(bagAddress);
        if (container && !ownObjects.count(container) && !priorState.count(container))
            priorState[container] = container->GetState();
    };
    // Is the place free in memory now (no object, no reserved row), and may the item go there (a bag's size and family)
    auto placeFree = [&](AdoptPlace const& place, ItemTemplate const* proto, uint8& bagAddress, uint8& slot) -> bool
    {
        if (!addressOf(place, bagAddress, slot) || GetItemByPos(bagAddress, slot) || IsCarriedPlaceReserved(inventory, place.first, place.second))
            return false;
        if (place.first)
        {
            Bag* bag = GetBagByPos(bagAddress);
            return bag && bag->GetTemplate() && ItemCanGoIntoBag(proto, bag->GetTemplate());
        }
        return true;
    };
    // The place an item found taken at Finish (cannot happen: one call stack) goes to: the first free place of the inventory in memory, never a stack
    auto firstFreeInMemory = [&](ItemTemplate const* proto, uint8& bagAddress, uint8& slot) -> bool
    {
        for (uint8 s = INVENTORY_SLOT_ITEM_START; s < INVENTORY_SLOT_ITEM_END; ++s)
            if (placeFree(AdoptPlace(0, s), proto, bagAddress, slot))
                return true;
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
            if (Bag* bag = bagAtPlace(n))
                for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                    if (placeFree(AdoptPlace(bag->GetGUID().GetCounter(), uint8(j)), proto, bagAddress, slot))
                        return true;
        return false;
    };

    std::vector<Item*> stateChanged;        // written at the next save (refund or trade-back state ended, a bind made here, a fallback place)
    std::vector<Item*> placedObjects;
    bool bagPlaceChanged = false;
    uint32 fallbackStored = 0;
    uint32 dropped = 0;
    std::string dropText;

    bool const wasQueueBlocked = m_itemUpdateQueueBlocked;
    m_itemUpdateQueueBlocked = true;
    ++m_mwCarriedStoreQuiet;                // an adoption is not an item obtained: no overflow line

    // Before an object goes in: the refund and trade-back state ends in a class inventory (as the loader does); its bind state, to see a bind made here
    auto beforeStore = [&](Item* object) -> bool
    {
        bool changed = false;
        if (object->IsRefundable() || object->IsBOPTradable())
        {
            object->SetNotRefundable(this, false);
            object->ClearSoulboundTradeable(this);
            changed = true;
        }
        return changed;
    };
    auto afterStore = [&](Item* object, bool changed, bool wasBound)
    {
        if (changed || object->IsSoulBound() != wasBound)
            stateChanged.push_back(object);
        placedObjects.push_back(object);
        // MW-DEV 66c (review S4): beforeStore ended a refund or loot-trade window on an item that stays: its look is learned (under the loading flag
        // this does nothing, and the login walk learns it)
        if (changed)
            LearnBoundAppearance(object);
    };
    // Review W2b N-1: StoreItem returned another item than the object (only _StoreItem's merge branch does: the object, still ITEM_NEW, is then already
    // deleted by SetState(ITEM_REMOVED)).  Cannot happen (every place is checked empty just before the store); if it does, the pointer is never touched
    // again: the log uses the plan's saved guid and entry, and the committed place is reserved as S1's fallback reserves it
    auto lost = [&](std::size_t i, uint8 bagAddress, uint8 slot)
    {
        MWClassInventoryAdoptPlaced const& placed = plan.placed[i];
        target.reserved[std::make_pair(uint32(placed.bagGuid), placed.slot)] = std::make_pair(uint32(placed.itemGuid), placed.itemEntry);
        LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): item {} (entry {}): StoreItem at bag {} slot {} returned another item (a "
            "merge; cannot happen at an empty place); the object is gone from memory, its committed row ({}) loads at the next login and the place is reserved "
            "until then", GetName(), lowGuid, placed.itemGuid, placed.itemEntry, uint32(bagAddress), uint32(slot), DescribeClassInventoryPlace(placed.bagGuid,
            placed.slot));
        ++dropped;
        dropText += Acore::StringFormat("{}{}", dropText.empty() ? "" : " ", placed.itemGuid);
    };
    // A planned place found taken: the first free place (the row is rewritten there at the next save: ITEM_CHANGED), else the object leaves memory and its
    // committed place is reserved until the next load (design check S1: a later store there would fail every save on idx_place); never lost: its row is
    // in the database for the next login's loader
    auto fallback = [&](std::size_t i, Item* object, bool changed, bool wasBound)
    {
        MWClassInventoryAdoptPlaced const& placed = plan.placed[i];
        uint8 bagAddress = 0, slot = 0;
        if (firstFreeInMemory(object->GetTemplate(), bagAddress, slot))
        {
            noteContainer(bagAddress);
            ItemPosCountVec dest;
            dest.push_back(ItemPosCount(uint16((uint16(bagAddress) << 8) | slot), object->GetCount()));
            Item* const storedAs = StoreItem(dest, object, true);
            if (storedAs != object)
            {
                lost(i, bagAddress, slot);              // N-1: object not used again
                return;
            }
            LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): item {} (entry {}) found its planned place ({}) taken; stored at bag {} "
                "slot {} instead, its row rewritten at the next save", GetName(), lowGuid, placed.itemGuid, placed.itemEntry,
                DescribeClassInventoryPlace(placed.bagGuid, placed.slot), uint32(bagAddress), uint32(slot));
            afterStore(object, true, wasBound);          // ITEM_CHANGED: the save rewrites its row here (it was committed at the planned place)
            ++fallbackStored;
            return;
        }
        (void)changed;      // dropped: nothing of it is written from memory
        target.reserved[std::make_pair(uint32(placed.bagGuid), placed.slot)] = std::make_pair(uint32(placed.itemGuid), placed.itemEntry);
        LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): item {} (entry {}) found its planned place ({}) taken and no free place; "
            "dropped from memory, its committed row loads at the next login and the place is reserved until then", GetName(), lowGuid, placed.itemGuid,
            placed.itemEntry, DescribeClassInventoryPlace(placed.bagGuid, placed.slot));
        delete object;
        ++dropped;
        dropText += Acore::StringFormat("{}{}", dropText.empty() ? "" : " ", placed.itemGuid);
    };

    // The bags first: selected, at the stock bag slot with the equip effects on as the exchange puts them on (design check M1); held, held by hand as the
    // loader holds one (with its durations)
    for (std::size_t i = 0; i < plan.placed.size(); ++i)
    {
        MWClassInventoryAdoptPlaced const& placed = plan.placed[i];
        if (placed.outcome == MW_ADOPT_MAILED || placed.bagGuid || !IsAdoptBagPlaceSlot(placed.slot))
            continue;
        Item* object = plan.objects[i];
        plan.objects[i] = nullptr;
        if (!object)
            continue;
        bool const changed = beforeStore(object);
        bool const wasBound = object->IsSoulBound();
        uint8 const n = uint8(placed.slot - INVENTORY_SLOT_BAG_START);
        Bag* bag = object->ToBag();
        bool const free = (selected ? m_items[placed.slot] == nullptr : target.heldBags[n] == nullptr) && !IsCarriedPlaceReserved(inventory, 0, placed.slot);
        if (!bag || !free)
        {
            fallback(i, object, changed, wasBound);
            continue;
        }
        if (selected)
        {
            ItemPosCountVec dest;
            dest.push_back(ItemPosCount(uint16((uint16(INVENTORY_SLOT_BAG_0) << 8) | placed.slot), 1));
            if (StoreItem(dest, bag, true) != bag)
            {
                lost(i, INVENTORY_SLOT_BAG_0, placed.slot);  // N-1: bag (the object) not used again
                continue;
            }
            if (ItemTemplate const* proto = bag->GetTemplate(); proto && proto->ItemSet)
                AddItemsSetItem(this, bag);
            _ApplyItemMods(bag, placed.slot, true);
        }
        else
        {
            _HoldCarriedBag(inventory, n, bag, true);
            AddItemDurations(bag);
        }
        bagPlaceChanged = true;
        afterStore(bag, changed, wasBound);
    }
    // Then every other object at its planned place (a backpack place, or a place of a bag at a bag place)
    for (std::size_t i = 0; i < plan.placed.size(); ++i)
    {
        MWClassInventoryAdoptPlaced const& placed = plan.placed[i];
        if (placed.outcome == MW_ADOPT_MAILED || (!placed.bagGuid && IsAdoptBagPlaceSlot(placed.slot)))
            continue;
        Item* object = plan.objects[i];
        plan.objects[i] = nullptr;
        if (!object)
            continue;
        bool const changed = beforeStore(object);
        bool const wasBound = object->IsSoulBound();
        uint8 bagAddress = 0, slot = 0;
        if (!placeFree(AdoptPlace(placed.bagGuid, placed.slot), object->GetTemplate(), bagAddress, slot))
        {
            fallback(i, object, changed, wasBound);
            continue;
        }
        noteContainer(bagAddress);
        ItemPosCountVec dest;
        dest.push_back(ItemPosCount(uint16((uint16(bagAddress) << 8) | slot), object->GetCount()));
        if (StoreItem(dest, object, true) != object)
        {
            lost(i, bagAddress, slot);                  // N-1: object not used again
            continue;
        }
        afterStore(object, changed, wasBound);
    }

    // Design check M4: only the plan's own objects are reset (a content stored into an own bag marked that bag again, so after every store); a
    // pre-existing container that was UNCHANGED is again (its own row did not change), one that was CHANGED or NEW is queued again below
    for (Item* object : placedObjects)
        object->SetState(ITEM_UNCHANGED, this);
    for (auto const& prior : priorState)
        if (prior.second == ITEM_UNCHANGED)
            prior.first->SetState(ITEM_UNCHANGED, this);
    m_itemUpdateQueueBlocked = wasQueueBlocked;
    --m_mwCarriedStoreQuiet;
    for (Item* object : stateChanged)
        object->SetState(ITEM_CHANGED, this);
    for (auto const& prior : priorState)
        if (prior.second == ITEM_CHANGED || prior.second == ITEM_NEW)
            prior.first->SetState(ITEM_CHANGED, this);

    // The no-room mails into memory, as FinishClassEquipmentMail puts a dormant mail there (the receiver is the character itself)
    for (uint32 m = 0; m < uint32(plan.mailIds.size()); ++m)
    {
        Mail* mail = new Mail;
        mail->messageID = plan.mailIds[m];
        mail->mailTemplateId = 0;
        mail->subject = m < plan.subjects.size() ? plan.subjects[m] : std::string();
        mail->body = m < plan.bodies.size() ? plan.bodies[m] : std::string();
        mail->money = 0;
        mail->COD = 0;
        mail->messageType = MAIL_NORMAL;
        mail->stationery = MAIL_STATIONERY_GM;
        mail->sender = lowGuid;
        mail->receiver = lowGuid;
        mail->expire_time = plan.expireTime;
        mail->deliver_time = plan.deliverTime;
        mail->checked = MAIL_CHECK_MASK_COPIED;
        mail->state = MAIL_STATE_UNCHANGED;
        for (std::size_t i = 0; i < plan.placed.size(); ++i)
        {
            if (plan.placed[i].outcome != MW_ADOPT_MAILED || plan.placed[i].mailIndex != m || !plan.objects[i])
                continue;
            Item* object = plan.objects[i];
            plan.objects[i] = nullptr;
            mail->AddItem(object->GetGUID().GetCounter(), object->GetEntry());
            AddMItem(object);
        }
        sMailMgr->OnMailSent(lowGuid);
        AddMail(mail);
        if (IsInWorld())
            AddNewMailDeliverTime(plan.deliverTime);
    }
    plan.Clear();       // nothing is left: every object was handed to the inventory or a mail (or dropped above)

    _RecountQuestItemObjectives("adoption");
    if (bagPlaceChanged)
        SendCarriedInventories();
    if (mailed && IsInWorld())
        _SendCarriedChatLine(Acore::StringFormat("Your {} {}'s bags had no room for {} items: they were sent to you by mail. The mail does not expire.",
            MWWorlds::GetWorldName(plan.cls.world), plan.className, mailed));

    if (fallbackStored || dropped)
        LOG_ERROR("entities.player", "{}, inventory {} ({}); {} stored elsewhere, {} dropped ({}); items: {}", summary, uint32(inventory), selected ? "selected" : "held",
            fallbackStored, dropped, dropText, itemText);
    else
        LOG_INFO("server.mwclass", "{}, inventory {} ({}); items: {}", summary, uint32(inventory), selected ? "selected" : "held", itemText);
}

// W2.7a (the contract's reverse direction: mod-rowow's unlink, swap and reset).  The gate is "not loaded" (W2.2), never "not in a slot": an inventory can
// stay loaded under a class that left its slot.  The read is the dormant mail's strict one: one bad row refuses the class whole (a GM repairs the row)
bool Player::ReadUnloadedClassInventoryRows(MWClassId cls, std::vector<MWClassInventoryRow>& rows, std::string* refusal)
{
    rows.clear();
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    auto refuse = [&](std::string const& text)
    {
        LOG_INFO("server.mwclass", "Player::ReadUnloadedClassInventoryRows: player {} ({}): class ({}, {}) {}: not read: {}", GetName(), lowGuid, uint32(cls.world),
            uint32(cls.id), sMWClassMgr->GetClassName(cls), text);
        if (refusal)
            *refusal = text;
        rows.clear();
        return false;
    };

    // Fix batch SW2 (the gate of addendum C-3, W2.3's): in the world, not while loading, leaving or being teleported.  A class whose rows the login has
    // read but not yet loaded, or that logout has unloaded, would read as "not loaded"
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return refuse("the character is entering or leaving the world");
    if (IsBeingTeleported())
        return refuse("the character is being teleported");
    if (!m_mwClassSet.loaded || !cls.IsSet())
        return refuse("no class set");
    if (!sMWClassMgr->GetClassInfo(cls))
        return refuse("not a class of the registry");
    uint8 const inventory = GetCarriedInventoryOfClass(cls);
    if (inventory != MW_CARRIED_INVENTORY_COUNT)
        return refuse(Acore::StringFormat("the class inventory is loaded (inventory {})", uint32(inventory)));
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("a class switch is waiting or running");
    uint32 key = 0;
    if (!GetClassInventoryKey(cls, key))
        return refuse("its key cannot be told (two or more records of the class)");

    // Everything queued for the character before this is written (one CharacterDatabase worker: World.cpp refuses more)
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }

    std::vector<ClassInventoryRow> read;
    std::string problem;
    if (!ReadClassInventoryRows(lowGuid, cls.world, key, read, problem))
        return refuse(problem);
    for (ClassInventoryRow const& row : read)
        if (_IsItemGuidLoadedAnywhere(row.item))
            return refuse(Acore::StringFormat("item {} is loaded in memory", row.item));

    rows.reserve(read.size());
    for (ClassInventoryRow const& row : read)
    {
        MWClassInventoryRow out;
        out.itemGuid = row.item;
        out.bagGuid = row.bag;
        out.slot = row.slot;
        out.itemEntry = row.entry;
        rows.push_back(out);
    }
    LOG_INFO("server.mwclass", "Player::ReadUnloadedClassInventoryRows: player {} ({}): class ({}, {}) {} key {}: {} rows read", GetName(), lowGuid, uint32(cls.world),
        uint32(cls.id), sMWClassMgr->GetClassName(cls), key, uint32(rows.size()));
    return true;
}

// W2.7a: the rows by item guid AND (guid, world, class_key), into the caller's transaction (its row lock first).  Nothing in memory: the inventory is
// not loaded.  A loaded inventory, or a key that cannot be told, appends nothing (one error line): its rows are written by the saves
void Player::AppendDeleteUnloadedClassInventoryRows(MWClassId cls, std::vector<ObjectGuid::LowType> const& itemGuids, CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    // Fix batch SW2: ReadUnloadedClassInventoryRows' gate (C-3); out of it, nothing appended (one error line)
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsBeingTeleported())
    {
        LOG_ERROR("entities.player", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}): the character is entering or leaving the world or "
            "being teleported; nothing appended", GetName(), lowGuid, uint32(cls.world), uint32(cls.id));
        return;
    }
    uint32 key = 0;
    uint8 const inventory = GetCarriedInventoryOfClass(cls);
    if (inventory != MW_CARRIED_INVENTORY_COUNT || !GetClassInventoryKey(cls, key))
    {
        LOG_ERROR("entities.player", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}): {}; nothing appended", GetName(), lowGuid,
            uint32(cls.world), uint32(cls.id), inventory != MW_CARRIED_INVENTORY_COUNT ? Acore::StringFormat("its inventory is loaded (inventory {})", uint32(inventory))
            : std::string("its key cannot be told"));
        return;
    }
    for (ObjectGuid::LowType itemGuid : itemGuids)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CLASS_INV_ITEM_OF_CLASS);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, cls.world);
        stmt->SetData(2, key);
        stmt->SetData(3, itemGuid);
        trans->Append(stmt);
    }
    LOG_INFO("server.mwclass", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}) key {}: {} row deletes appended", GetName(), lowGuid,
        uint32(cls.world), uint32(cls.id), key, uint32(itemGuids.size()));
}
