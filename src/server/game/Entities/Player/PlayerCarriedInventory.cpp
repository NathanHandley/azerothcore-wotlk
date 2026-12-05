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

// MergedWorlds four carried inventories (stage 9; MWDevNotes research 13 sections 3, 4.4 and 7.1; E:\MW\SHARED.md sections 10 and 11).  Chunk 9.1 is
// the storage: the holders and held bag addresses, the rows of the classes' inventories (mw_character_inventory, keyed by the class), the load, the
// switch's unload and reload, the save's position, the walk over the items, and the GM tools.  The selection stays the Shared inventory, so the stock
// carried slots hold exactly what they always held; the only way an item reaches a class inventory is the GM test tool (.mwinv put).
//
// Threads: everything here runs on the player's own thread, as the inventory does (DESIGN.md I5): its map thread, or the world thread while it is in
// no map (the login, a GM command through the console while the maps are not updating).

#include "Bag.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Language.h"
#include "Log.h"
#include "LootItemStorage.h"
#include "MWWorlds.h"
#include "Mail.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "WorldSession.h"
#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace
{
    char const* const CarriedInventoryNames[MW_CARRIED_INVENTORY_COUNT] = { "Shared", "Primary's", "Secondary's", "Bonus's" };

    std::string DescribeCarriedPlace(ObjectGuid::LowType bagGuid, uint8 slot)
    {
        if (bagGuid)
            return Acore::StringFormat("in bag {} at {}", bagGuid, uint32(slot));
        if (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END)
            return Acore::StringFormat("bag place {}", uint32(slot - INVENTORY_SLOT_BAG_START));
        if (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END)
            return Acore::StringFormat("backpack place {}", uint32(slot - INVENTORY_SLOT_ITEM_START));
        return Acore::StringFormat("slot {} (no carried place)", uint32(slot));
    }
}

bool Player::GetCarriedAddressInfo(uint8 bag, uint8& inventory, int8& bagPlace)
{
    if (!IsCarriedHolderAddress(bag))
        return false;
    uint8 const offset = uint8(bag - MW_CARRIED_ADDRESS_FIRST);
    inventory = uint8(offset / MW_CARRIED_ADDRESSES_PER_INVENTORY);
    bagPlace = int8(offset % MW_CARRIED_ADDRESSES_PER_INVENTORY) - 1;
    return true;
}

bool Player::GetCarriedInventoryClass(uint8 inventory, uint8& world, uint32& key) const
{
    if (inventory == MW_CARRIED_INVENTORY_SHARED || inventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[inventory].loaded)
        return false;
    world = m_mwInventories[inventory].world;
    key = m_mwInventories[inventory].key;
    return true;
}

bool Player::IsHeldCarriedBag(Item const* item, uint8* inventory, uint8* bagPlace) const
{
    if (!item || const_cast<Item*>(item)->GetContainer())
        return false;
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            if (m_mwInventories[i].heldBags[n] == item)
            {
                if (inventory)
                    *inventory = i;
                if (bagPlace)
                    *bagPlace = n;
                return true;
            }
        }
    }
    return false;
}

uint8 Player::GetHeldCarriedInventoryMask() const
{
    uint8 mask = 0;
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
        if (i != m_mwSelectedInventory && m_mwInventories[i].loaded)
            mask |= uint8(1u << i);
    return mask;
}

bool Player::IsCarriedPlaceReserved(uint8 inventory, ObjectGuid::LowType bagGuid, uint8 slot) const
{
    if (inventory >= MW_CARRIED_INVENTORY_COUNT)
        return false;
    std::map<std::pair<uint32, uint8>, std::pair<uint32, uint32>> const& reserved = m_mwInventories[inventory].reserved;
    return !reserved.empty() && reserved.count(std::make_pair(uint32(bagGuid), slot)) != 0;
}

void Player::ListCarriedReservedPlaces(std::vector<std::string>& lines) const
{
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
        for (auto const& entry : m_mwInventories[i].reserved)
            lines.push_back(Acore::StringFormat("RESERVED: inventory {} ({}) {}: the row of item {} (entry {}) was left there by the loader (no template, or loaded elsewhere); "
                "no item is stored there until the row is gone", uint32(i), CarriedInventoryNames[i], DescribeCarriedPlace(entry.first.first, entry.first.second),
                entry.second.first, entry.second.second));
}

// Chunk 9.2a: as Player::DestroyItem for a bag in a stock bag place (its contents first, then the bag), for a bag held at a held bag address
void Player::_DestroyHeldCarriedBag(uint8 inventory, uint8 bagPlace, bool update)
{
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || bagPlace >= MW_CARRIED_BAG_PLACES)
        return;
    Bag* bag = m_mwInventories[inventory].heldBags[bagPlace];
    if (!bag)
        return;
    LOG_DEBUG("entities.player.items", "STORAGE: _DestroyHeldCarriedBag inventory = {}, bag place = {}, item = {}", inventory, bagPlace, bag->GetEntry());
    uint8 const address = GetCarriedBagAddress(inventory, bagPlace);
    for (uint32 j = 0; j < bag->GetBagSize(); ++j)
        if (bag->GetItemByPos(uint8(j)))
            DestroyItem(address, uint8(j), update);

    if (bag->IsWrapped())
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_GIFT);
        stmt->SetData(0, bag->GetGUID().GetCounter());
        CharacterDatabase.Execute(stmt);
    }
    RemoveEnchantmentDurations(bag);
    RemoveItemDurations(bag);
    bag->SetNotRefundable(this);
    bag->ClearSoulboundTradeable(this);
    RemoveTradeableItem(bag);
    ApplyItemObtainSpells(bag, false);
    // Counted while it is still held, as DestroyItem counts an item still in its place
    ItemRemovedQuestCheck(bag->GetEntry(), bag->GetCount());
    sScriptMgr->OnItemRemove(this, bag);

    _UnholdCarriedBag(inventory, bagPlace, false);
    if (ItemTemplate const* proto = bag->GetTemplate())
        if (proto->HasFlag(ITEM_FLAG_HAS_LOOT))
            sLootItemStorage->RemoveStoredLoot(bag->GetGUID());
    if (IsInWorld() && update)
    {
        bag->RemoveFromWorld();
        bag->DestroyForPlayer(this);
    }
    bag->SetGuidValue(ITEM_FIELD_CONTAINED, ObjectGuid::Empty);
    bag->SetSlot(NULL_SLOT);
    bag->SetState(ITEM_REMOVED, this);     // the next save deletes its rows by item guid in every item table, and its item_instance
}

void Player::_DestroyHeldCarriedItemsIf(std::function<bool(Item*)> const& match, bool update)
{
    uint8 const heldMask = GetHeldCarriedInventoryMask();
    if (!heldMask)
        return;
    // Every item is judged before any is destroyed; a held bag goes only after the items, so its contents are judged one by one first
    std::vector<Item*> items;
    ForEachCarriedItem(heldMask, [&](Item* item, uint8)
    {
        if (!IsHeldCarriedBag(item) && match(item))
            items.push_back(item);
    });
    for (Item* item : items)
        DestroyItem(item->GetBagSlot(), item->GetSlot(), update);
    for (uint8 inventory = 0; inventory < MW_CARRIED_INVENTORY_COUNT; ++inventory)
        if (heldMask & (1u << inventory))
            for (uint8 bagPlace = 0; bagPlace < MW_CARRIED_BAG_PLACES; ++bagPlace)
                if (Bag* bag = m_mwInventories[inventory].heldBags[bagPlace])
                    if (match(bag))
                        _DestroyHeldCarriedBag(inventory, bagPlace, update);
}

// Chunk 9.2a: which inventories CanStoreItem overflows into for an item.  Before chunk 9.2b none: the store's search for "anywhere" covers the stock
// carried slots (the selected inventory) only, and a free place counted where the store cannot reach would let Spell::CheckItems pass a create that
// AutoStoreLoot then drops.  Chunk 9.2b sets this with the overflow, from the same rule CanStoreItem uses (the world rule, the freeze), so the two
// cannot drift apart
uint8 Player::_GetCarriedOverflowMask(ItemTemplate const* /*proto*/) const
{
    return 0;
}

uint32 Player::_GetCarriedFreePlaces(uint8 inventory, ItemTemplate const* proto) const
{
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || inventory == m_mwSelectedInventory || !m_mwInventories[inventory].loaded)
        return 0;
    MWCarriedInventory const& held = m_mwInventories[inventory];
    uint32 freePlaces = 0;
    if (held.holder)
        for (uint8 place = 0; place < MW_CARRIED_HOLDER_SIZE && place < held.holder->GetBagSize(); ++place)
            if (!held.holder->GetItemByPos(place) && !IsCarriedPlaceReserved(inventory, 0, uint8(INVENTORY_SLOT_ITEM_START + place)))
                ++freePlaces;
    for (Bag* bag : held.heldBags)
    {
        if (!bag || !bag->GetTemplate() || (proto && !ItemCanGoIntoBag(proto, bag->GetTemplate())))
            continue;
        for (uint32 j = 0; j < bag->GetBagSize(); ++j)
            if (!bag->GetItemByPos(uint8(j)) && !IsCarriedPlaceReserved(inventory, bag->GetGUID().GetCounter(), uint8(j)))
                ++freePlaces;
    }
    return freePlaces;
}

// The holders are made once (at login) and kept for the session: an empty one costs nothing, and a class switch only empties them.  Built as a world
// container is (Player::_CreateWorldContainer): the vault template, which keeps it out of every save (Item::IsAccountBankVault), its own slot no
// classifier accepts, its address, and a fixed GUID: block 2's formula continued (research 13 section 3.6), with 16 places
void Player::_CreateCarriedHolders()
{
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        if (m_mwInventories[i].holder)
            continue;
        uint8 const address = GetCarriedHolderAddress(i);
        Bag* holder = new Bag();
        if (!holder->Create(GetWorldContainerGuidCounter(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(address - MW_CARRIED_HOLDER_GUID_BASE_ADDRESS)), ACCOUNT_BANK_VAULT_ITEM_ENTRY, this))
        {
            LOG_ERROR("entities.player", "Player::_CreateCarriedHolders: could not create the holder of inventory {} (item template {} missing?) for player {}", i,
                ACCOUNT_BANK_VAULT_ITEM_ENTRY, GetGUID().ToString());
            delete holder;
            continue;
        }
        holder->SetUInt32Value(CONTAINER_FIELD_NUM_SLOTS, MW_CARRIED_HOLDER_SIZE);
        holder->SetBinding(true);
        holder->SetContainer(nullptr);
        holder->SetSlot(WORLD_CONTAINER_OWN_SLOT);
        holder->SetBagAddress(address);
        holder->SetState(ITEM_UNCHANGED, this);
        m_mwInventories[i].holder = holder;
        if (IsInWorld())
        {
            holder->AddToWorld();
            holder->SendUpdateToPlayer(this);
        }
    }
    m_mwInventories[MW_CARRIED_INVENTORY_SHARED].loaded = true;
}

void Player::_HoldCarriedBag(uint8 inventory, uint8 bagPlace, Bag* bag, bool update)
{
    bag->SetContainer(nullptr);
    bag->SetSlot(uint8(INVENTORY_SLOT_BAG_START + bagPlace));      // its bag place in its inventory, which is also the save's slot
    bag->SetBagAddress(GetCarriedBagAddress(inventory, bagPlace));  // what its contents report as their bag (Item::GetBagSlot)
    bag->SetGuidValue(ITEM_FIELD_CONTAINED, GetGUID());
    bag->SetGuidValue(ITEM_FIELD_OWNER, GetGUID());
    m_mwInventories[inventory].heldBags[bagPlace] = bag;
    if (update && IsInWorld())
    {
        if (!bag->IsInWorld())
            bag->AddToWorld();
        bag->SendUpdateToPlayer(this);
    }
}

Bag* Player::_UnholdCarriedBag(uint8 inventory, uint8 bagPlace, bool update)
{
    Bag* bag = m_mwInventories[inventory].heldBags[bagPlace];
    if (!bag)
        return nullptr;
    m_mwInventories[inventory].heldBags[bagPlace] = nullptr;
    bag->SetBagAddress(0);
    bag->SetGuidValue(ITEM_FIELD_CONTAINED, ObjectGuid::Empty);
    bag->SetSlot(NULL_SLOT);
    if (update && IsInWorld())
        bag->SendUpdateToPlayer(this);
    return bag;
}

std::vector<Bag*> Player::_GetCarriedContainers() const
{
    std::vector<Bag*> containers;
    for (MWCarriedInventory const& inventory : m_mwInventories)
    {
        if (inventory.holder)
            containers.push_back(inventory.holder);
        for (Bag* bag : inventory.heldBags)
            if (bag)
                containers.push_back(bag);
    }
    return containers;
}

void Player::_DeleteCarriedInventories()
{
    for (MWCarriedInventory& inventory : m_mwInventories)
    {
        for (Bag*& bag : inventory.heldBags)
        {
            delete bag;                 // a Bag deletes what it holds
            bag = nullptr;
        }
        delete inventory.holder;
        inventory.holder = nullptr;
        inventory.loaded = false;
    }
}

void Player::_GetCarriedItemsInOrder(uint8 inventoryMask, std::vector<std::pair<Item*, uint8>>& items) const
{
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        if ((inventoryMask & (1u << i)) == 0 || !m_mwInventories[i].loaded)
            continue;
        if (i == m_mwSelectedInventory)
        {
            for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
                if (Item* item = m_items[slot])
                    items.emplace_back(item, i);
            for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
            {
                Item* item = m_items[slot];
                if (!item)
                    continue;
                items.emplace_back(item, i);
                if (Bag* bag = item->ToBag())
                    for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                        if (Item* inner = bag->GetItemByPos(uint8(j)))
                            items.emplace_back(inner, i);
            }
            continue;
        }
        if (Bag* holder = m_mwInventories[i].holder)
            for (uint32 j = 0; j < holder->GetBagSize(); ++j)
                if (Item* item = holder->GetItemByPos(uint8(j)))
                    items.emplace_back(item, i);
        for (Bag* bag : m_mwInventories[i].heldBags)
        {
            if (!bag)
                continue;
            items.emplace_back(bag, i);
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                if (Item* inner = bag->GetItemByPos(uint8(j)))
                    items.emplace_back(inner, i);
        }
    }
}

// Where an item of a carried inventory is saved (research 13 section 3.5): its inventory and its home place there, whatever is selected.  The selected
// inventory's items are in the stock slots, so with the Shared inventory selected (always, in chunk 9.1) this answers exactly the stock values for every
// item in a stock backpack place, a stock bag place or a stock bag: bag 0 and the slot, or the bag's guid and the slot in it
uint8 Player::_GetCarriedInventoryDBPosition(Item const* item, uint8& inventory, ObjectGuid::LowType& bagGuid, uint8& slot) const
{
    Bag* container = const_cast<Item*>(item)->GetContainer();
    uint8 const selected = m_mwSelectedInventory;
    if (!container)
    {
        uint8 heldInventory = 0;
        uint8 bagPlace = 0;
        if (IsHeldCarriedBag(item, &heldInventory, &bagPlace))
        {
            inventory = heldInventory;
            bagGuid = 0;
            slot = uint8(INVENTORY_SLOT_BAG_START + bagPlace);
            return m_mwInventories[heldInventory].loaded ? MW_CARRIED_ROW_CARRIED : MW_CARRIED_ROW_BROKEN;
        }
        uint8 const own = item->GetSlot();
        if (own >= INVENTORY_SLOT_BAG_START && own < INVENTORY_SLOT_ITEM_END && m_items[own] == item)
        {
            inventory = selected;
            bagGuid = 0;
            slot = own;
            return MW_CARRIED_ROW_CARRIED;
        }
        return MW_CARRIED_ROW_NONE;
    }

    uint8 addressInventory = 0;
    int8 place = -1;
    if (GetCarriedAddressInfo(container->GetBagAddress(), addressInventory, place))
    {
        MWCarriedInventory const& held = m_mwInventories[addressInventory];
        inventory = addressInventory;
        if (place < 0)
        {
            bagGuid = 0;
            slot = uint8(INVENTORY_SLOT_ITEM_START + item->GetSlot());
            if (container != held.holder || item->GetSlot() >= MW_CARRIED_HOLDER_SIZE)
                return MW_CARRIED_ROW_BROKEN;
        }
        else
        {
            bagGuid = container->GetGUID().GetCounter();
            slot = item->GetSlot();
            if (container != held.heldBags[place])
                return MW_CARRIED_ROW_BROKEN;
        }
        return held.loaded ? MW_CARRIED_ROW_CARRIED : MW_CARRIED_ROW_BROKEN;
    }

    uint8 const containerSlot = container->GetSlot();
    if (containerSlot >= INVENTORY_SLOT_BAG_START && containerSlot < INVENTORY_SLOT_BAG_END && m_items[containerSlot] == container)
    {
        inventory = selected;
        bagGuid = container->GetGUID().GetCounter();
        slot = item->GetSlot();
        return MW_CARRIED_ROW_CARRIED;
    }
    return MW_CARRIED_ROW_NONE;
}

// Login step 2 and 3 (research 13 section 4.4), and the class switch's reload (section 7.1 step 4).  The rows of the classes in the class slots are
// loaded at their home places in their holders and held bags; every other class's rows are left alone.  A row that cannot be placed goes to the item
// error mail, its row deleted in the same transaction (never a row without its item going to a mail); an item with no template is left as it is, row
// and item_instance both, and logged (a reduced convert); a row whose item is loaded elsewhere already is left and logged (the save that writes that
// item deletes it)
void Player::_LoadCarriedInventories(PreparedQueryResult result, uint32 timeDiff)
{
    _CreateCarriedHolders();

    // Which classes have an inventory loaded: the class in each slot (a class set not loaded, as at a character's creation: none)
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        MWCarriedInventory& inventory = m_mwInventories[n + 1];
        MWActiveClass const& slotClass = m_mwClassSet.slots[n];
        inventory.loaded = m_mwClassSet.loaded && slotClass.IsSet();
        inventory.world = inventory.loaded ? slotClass.cls.world : 0;
        inventory.key = inventory.loaded ? slotClass.key : 0;
        inventory.reserved.clear();     // rebuilt below from the rows left where they are (chunk 9.2a, T139 b)
    }

    if (!result)
        return;

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    uint32 const zoneId = GetZoneId();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    std::list<Item*> problematicItems;
    std::map<ObjectGuid::LowType, std::pair<uint8, Bag*>> bagMap;      // a loaded bag's guid: its inventory and the bag
    std::set<ObjectGuid::LowType> loadedHere;
    std::vector<Item*> stateChanged;
    uint32 loaded = 0;
    uint32 storedRows = 0;
    uint32 leftRows = 0;
    uint32 goneRows = 0;

    bool const wasQueueBlocked = m_itemUpdateQueueBlocked;
    m_itemUpdateQueueBlocked = true;
    do
    {
        Field* fields = result->Fetch();
        ObjectGuid::LowType const bagGuid = fields[11].Get<uint32>();
        uint8 const slot = fields[12].Get<uint8>();
        ObjectGuid::LowType const itemGuid = fields[13].Get<uint32>();
        uint32 const itemEntry = fields[14].Get<uint32>();
        uint8 const world = fields[15].Get<uint8>();
        uint32 const key = fields[16].Get<uint32>();

        int8 inventory = -1;
        for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT && inventory < 0; ++i)
            if (m_mwInventories[i].loaded && m_mwInventories[i].world == world && m_mwInventories[i].key == key)
                inventory = int8(i);
        if (inventory < 0)
        {
            ++storedRows;       // a class in no slot: rows only, left alone (C3)
            continue;
        }

        ItemTemplate const* proto = itemEntry == ACCOUNT_BANK_VAULT_ITEM_ENTRY ? nullptr : sObjectMgr->GetItemTemplate(itemEntry);
        if (!proto)
        {
            // _LoadItem would delete it; it is left as it is (row and item) until its template exists again
            LOG_ERROR("entities.player", "Player::_LoadCarriedInventories: player {} ({}) has item {} (entry {}) with no item template in the inventory of class ({}, {}) at {}. "
                "It is left where it is (row and item kept); its place is reserved.", GetName(), lowGuid, itemGuid, itemEntry, uint32(world), key, DescribeCarriedPlace(bagGuid, slot));
            // Chunk 9.2a (TODO T139 b): the row keeps the place's unique key, so the place stays unusable in memory (a store there would make the save's
            // INSERT collide and the whole save transaction fail)
            m_mwInventories[inventory].reserved[std::make_pair(uint32(bagGuid), slot)] = std::make_pair(uint32(itemGuid), itemEntry);
            ++leftRows;
            continue;
        }
        if (loadedHere.count(itemGuid) || _IsItemGuidLoadedAnywhere(itemGuid))
        {
            LOG_ERROR("entities.player", "Player::_LoadCarriedInventories: player {} ({}) has item {} (entry {}) in the inventory of class ({}, {}) at {} that is loaded elsewhere "
                "already. The row is left (the save that writes the item deletes it); its place is reserved.", GetName(), lowGuid, itemGuid, itemEntry, uint32(world), key,
                DescribeCarriedPlace(bagGuid, slot));
            m_mwInventories[inventory].reserved[std::make_pair(uint32(bagGuid), slot)] = std::make_pair(uint32(itemGuid), itemEntry);    // chunk 9.2a, T139 b
            ++leftRows;
            continue;
        }

        Item* item = _LoadItem(trans, zoneId, timeDiff, fields);
        if (!item)
        {
            // The stock rules of a carried item (conjured and expired, limited to another zone, a holiday over, a broken row): _LoadItem deleted it and
            // Item::DeleteFromInventoryDB its rows, as for the Shared inventory
            ++goneRows;
            continue;
        }
        loadedHere.insert(itemGuid);
        item->SetContainer(nullptr);
        item->SetSlot(NULL_SLOT);

        // The refund and trade-back state ends in a class inventory (as the class containers' D245; chunk 9.2a lets GetItemByGuid see these places)
        if (item->IsRefundable() || item->IsBOPTradable())
        {
            item->SetNotRefundable(this, false);
            item->ClearSoulboundTradeable(this);
            stateChanged.push_back(item);
        }

        MWCarriedInventory& held = m_mwInventories[inventory];
        std::string refusal;
        if (!bagGuid)
        {
            if (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END)
            {
                uint8 const bagPlace = uint8(slot - INVENTORY_SLOT_BAG_START);
                if (!item->IsBag())
                    refusal = "a bag place holds an item that is not a bag";
                else if (held.heldBags[bagPlace])
                    refusal = "the bag place holds another bag";
                else
                {
                    _HoldCarriedBag(uint8(inventory), bagPlace, item->ToBag(), true);
                    bagMap[itemGuid] = std::make_pair(uint8(inventory), item->ToBag());
                }
            }
            else if (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END)
            {
                uint8 const place = uint8(slot - INVENTORY_SLOT_ITEM_START);
                if (!held.holder)
                    refusal = "the inventory has no holder";
                else if (held.holder->GetItemByPos(place))
                    refusal = "the backpack place holds another item";
                else
                {
                    ItemPosCountVec dest;
                    dest.push_back(ItemPosCount((uint16(GetCarriedHolderAddress(uint8(inventory))) << 8) | place, item->GetCount()));
                    item = StoreItem(dest, item, true);
                    if (!item)
                        refusal = "the store failed";
                }
            }
            else
                refusal = "not a carried place";
        }
        else
        {
            auto bagItr = bagMap.find(bagGuid);
            if (bagItr == bagMap.end() || bagItr->second.first != uint8(inventory))
                refusal = "its bag is not in this inventory";
            else
            {
                Bag* bag = bagItr->second.second;
                if (slot >= bag->GetBagSize())
                    refusal = Acore::StringFormat("the bag has {} places", bag->GetBagSize());
                else if (bag->GetItemByPos(slot))
                    refusal = "the place in the bag holds another item";
                else if (!bag->GetTemplate() || !ItemCanGoIntoBag(proto, bag->GetTemplate()))
                    refusal = "the item does not go into that bag";
                else
                {
                    ItemPosCountVec dest;
                    dest.push_back(ItemPosCount((uint16(bag->GetBagAddress()) << 8) | slot, item->GetCount()));
                    item = StoreItem(dest, item, true);
                    if (!item)
                        refusal = "the store failed";
                }
            }
        }

        if (refusal.empty())
        {
            item->SetState(ITEM_UNCHANGED, this);
            ++loaded;
            continue;
        }

        LOG_ERROR("entities.player", "Player::_LoadCarriedInventories: player {} ({}) has item {} (entry {}) in the inventory of class ({}, {}) at {} which can't be placed ({}). "
            "Item will be sent by mail.", GetName(), lowGuid, itemGuid, itemEntry, uint32(world), key, DescribeCarriedPlace(bagGuid, slot), refusal);
        stateChanged.erase(std::remove(stateChanged.begin(), stateChanged.end(), item), stateChanged.end());
        item->DeleteFromInventoryDB(trans);         // its row, in the transaction that writes the mail
        problematicItems.push_back(item);
    } while (result->NextRow());
    // A held bag was marked changed by each store into it (Player::_StoreItem marks the bag; the queue was blocked): it is as loaded
    for (auto const& bagEntry : bagMap)
        if (std::find(stateChanged.begin(), stateChanged.end(), bagEntry.second.second) == stateChanged.end())
            bagEntry.second.second->SetState(ITEM_UNCHANGED, this);
    m_itemUpdateQueueBlocked = wasQueueBlocked;

    // A cleared refund or trade-back state is written at the next save
    for (Item* item : stateChanged)
        item->SetState(ITEM_CHANGED, this);

    uint32 const mailed = uint32(problematicItems.size());
    while (!problematicItems.empty())
    {
        std::string subject = GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM);
        MailDraft draft(subject, "There were problems with item(s) of a class's inventory.");
        for (uint8 i = 0; !problematicItems.empty() && i < MAX_MAIL_ITEMS; ++i)
        {
            draft.AddItem(problematicItems.front());
            problematicItems.pop_front();
        }
        draft.SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED);
    }
    CharacterDatabase.CommitTransaction(trans);

    if (loaded || leftRows || goneRows || mailed)
    {
        m_mwCarriedReloadMovedItems = m_mwCarriedReloadMovedItems || loaded != 0;
        LOG_INFO("server.mwclass", "Player::_LoadCarriedInventories: player {} ({}): {} items loaded into the class inventories, {} rows of classes in no slot left alone, "
            "{} rows left (no template, or loaded elsewhere), {} items gone by the stock load rules, {} items mailed", GetName(), lowGuid, loaded, storedRows, leftRows,
            goneRows, mailed);
    }
}

// The class switch's reload (research 13 section 7.1 step 4): every class inventory's objects go, contents before their bags, as _UnloadClassEquipment
// drops a container item; the rows are right as the switch's transaction 1 left them (no row moves in a switch).  The holders stay, empty
void Player::_UnloadCarriedInventories()
{
    m_mwCarriedReloadMovedItems = false;
    auto dropItem = [this](uint8 address, uint8 slot, Item* item)
    {
        if (item->GetState() != ITEM_UNCHANGED)
            LOG_ERROR("entities.player", "Player::_UnloadCarriedInventories: player {} ({}): item {} (entry {}) at bag {} slot {} has a change not saved (state {}); its row is as "
                "the last save left it", GetName(), GetGUID().GetCounter(), item->GetGUID().GetCounter(), item->GetEntry(), uint32(address), uint32(slot), uint32(item->GetState()));
        RemoveItem(address, slot, false);
        DeleteRefundReference(item->GetGUID());
        item->RemoveFromUpdateQueueOf(this);
        if (item->IsInWorld())
        {
            item->RemoveFromWorld();
            item->DestroyForPlayer(this);
        }
        delete item;
        m_mwCarriedReloadMovedItems = true;
    };

    for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory& inventory = m_mwInventories[i];
        if (i == m_mwSelectedInventory)
            LOG_ERROR("entities.player", "Player::_UnloadCarriedInventories: player {} ({}): inventory {} is selected at a switch's reload; its stock slots are left as they are",
                GetName(), GetGUID().GetCounter(), i);
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            Bag* bag = inventory.heldBags[n];
            if (!bag)
                continue;
            uint8 const address = GetCarriedBagAddress(i, n);
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                if (Item* item = bag->GetItemByPos(uint8(j)))
                    dropItem(address, uint8(j), item);
            _UnholdCarriedBag(i, n, false);
            DeleteRefundReference(bag->GetGUID());
            bag->RemoveFromUpdateQueueOf(this);
            if (bag->IsInWorld())
            {
                bag->RemoveFromWorld();
                bag->DestroyForPlayer(this);
            }
            delete bag;
            m_mwCarriedReloadMovedItems = true;
        }
        if (Bag* holder = inventory.holder)
        {
            uint8 const address = GetCarriedHolderAddress(i);
            for (uint32 j = 0; j < holder->GetBagSize(); ++j)
                if (Item* item = holder->GetItemByPos(uint8(j)))
                    dropItem(address, uint8(j), item);
        }
        inventory.loaded = false;
        inventory.world = 0;
        inventory.key = 0;
        inventory.reserved.clear();
    }
}

void Player::_SyncCarriedInventoryClasses()
{
    // Before the login's load (no holder yet) the loader sets every inventory up itself; a switch's reload unloads and loads them
    if (!m_mwInventories[MW_CARRIED_INVENTORY_SHARED].holder || IsProfileSwapReloading())
        return;
    for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory& inventory = m_mwInventories[i];
        MWActiveClass const& slotClass = m_mwClassSet.slots[i - 1];
        bool const wantLoaded = m_mwClassSet.loaded && slotClass.IsSet();
        if (inventory.loaded == wantLoaded && (!wantLoaded || (inventory.world == slotClass.cls.world && inventory.key == slotClass.key)))
            continue;
        bool holds = inventory.holder && !inventory.holder->IsEmpty();
        for (Bag* bag : inventory.heldBags)
            holds = holds || bag;
        if (holds)
        {
            LOG_ERROR("entities.player", "Player::_SyncCarriedInventoryClasses: player {} ({}): class slot {} changed outside a class switch while inventory {} holds items of class ({}, {}); "
                "they stay under that class until the next login or switch", GetName(), GetGUID().GetCounter(), uint32(i - 1), uint32(i), uint32(inventory.world), inventory.key);
            continue;
        }
        // Not loaded until the next login or switch, which loads the new class's rows whole: nothing may be put into it before (two rows could claim one place)
        inventory.loaded = false;
        inventory.world = 0;
        inventory.key = 0;
        inventory.reserved.clear();
        LOG_INFO("server.mwclass", "Player::_SyncCarriedInventoryClasses: player {} ({}): class slot {} changed outside a class switch; its (empty) inventory {} is not loaded until the next "
            "login or switch", GetName(), GetGUID().GetCounter(), uint32(i - 1), uint32(i));
    }
}

InventoryResult Player::MoveItemToCarriedInventory(Item* item, uint8 toInventory, uint8 intoBagPlace, std::string* refusal)
{
    auto refuse = [refusal](InventoryResult result, std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return result;
    };

    if (!item)
        return refuse(EQUIP_ERR_ITEM_NOT_FOUND, "no item");
    if (toInventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[toInventory].loaded)
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, Acore::StringFormat("inventory {} is not loaded (0 Shared, 1 to 3 the class slots; an empty class slot has none)", uint32(toInventory)));
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a class switch is under way");
    if (InventoryResult result = _CanTakeFromWorldEquipment(item); result != EQUIP_ERR_OK)
        return refuse(result, "the item is being looted or traded");
    for (uint8 i = CURRENT_FIRST_NON_MELEE_SPELL; i < CURRENT_MAX_SPELL; ++i)
        if (Spell* spell = GetCurrentSpell(CurrentSpellTypes(i)))
            if (spell->m_CastItem == item)
                return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a spell is being cast from the item");

    // Where it is now
    uint8 fromInventory = 0;
    uint8 fromBagPlace = 0;
    bool const fromHeldBag = IsHeldCarriedBag(item, &fromInventory, &fromBagPlace);
    if (!fromHeldBag)
    {
        ObjectGuid::LowType bagGuid = 0;
        uint8 slot = 0;
        if (_GetCarriedInventoryDBPosition(item, fromInventory, bagGuid, slot) != MW_CARRIED_ROW_CARRIED)
            return refuse(EQUIP_ERR_ITEM_NOT_FOUND, "the item is not in a carried inventory (worn, in the bank, on the keyring, in a class's container...)");
        if (!bagGuid && slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END && fromInventory == m_mwSelectedInventory)
            return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a bag in a stock bag place: take it to the backpack first");
    }
    if (fromInventory == toInventory)
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the item is in that inventory already");
    if (item->IsNotEmptyBag())
        return refuse(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, "a bag with items in it (D317)");
    // Chunk 9.2a (T139 b): nor a bag that holds a reserved place (a row the loader left inside it would lose its bag)
    if (item->IsBag())
        for (auto const& entry : m_mwInventories[fromInventory].reserved)
            if (entry.first.first == item->GetGUID().GetCounter())
                return refuse(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, Acore::StringFormat("the bag holds a reserved place (the row of item {} left by the loader)", entry.second.first));
    ItemTemplate const* proto = item->GetTemplate();
    if (item->IsBag() && item->GetUInt32Value(ITEM_FIELD_DURATION))
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a bag with a duration (a held bag's timer is not run before chunk 9.3)");

    // The world rule (C6): a class inventory takes only items of its class's world, the bag in a bag place included
    if (toInventory != MW_CARRIED_INVENTORY_SHARED && proto->World != m_mwInventories[toInventory].world)
        return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, Acore::StringFormat("the world rule: the item is of {}, the {} inventory takes only items of {}", MWWorlds::GetWorldName(proto->World),
            CarriedInventoryNames[toInventory], MWWorlds::GetWorldName(m_mwInventories[toInventory].world)));

    // The first free place
    bool const toSelected = toInventory == m_mwSelectedInventory;
    MWCarriedInventory& target = m_mwInventories[toInventory];
    auto bagAt = [this, &target, toSelected](uint8 bagPlace) -> Bag*
    {
        if (toSelected)
            return m_items[INVENTORY_SLOT_BAG_START + bagPlace] ? m_items[INVENTORY_SLOT_BAG_START + bagPlace]->ToBag() : nullptr;
        return target.heldBags[bagPlace];
    };
    // Chunk 9.2a (T139 b): a place holding a row the loader left is never a free place
    auto freePlaceInBag = [this, proto, toInventory](Bag* bag, uint16& pos) -> bool
    {
        if (!bag || !bag->GetTemplate() || !ItemCanGoIntoBag(proto, bag->GetTemplate()))
            return false;
        for (uint32 j = 0; j < bag->GetBagSize(); ++j)
        {
            if (!bag->GetItemByPos(uint8(j)) && !IsCarriedPlaceReserved(toInventory, bag->GetGUID().GetCounter(), uint8(j)))
            {
                pos = uint16((uint16(bag->GetBagAddress()) << 8) | j);
                return true;
            }
        }
        return false;
    };

    uint16 dest = 0;
    bool haveDest = false;
    int8 destBagPlace = -1;
    if (intoBagPlace < MW_CARRIED_BAG_PLACES)
    {
        Bag* bag = bagAt(intoBagPlace);
        if (!bag)
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, Acore::StringFormat("the {} inventory has no bag at bag place {}", CarriedInventoryNames[toInventory], uint32(intoBagPlace)));
        if (item->IsBag())
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, "a bag does not go into a bag");
        haveDest = freePlaceInBag(bag, dest);
        if (!haveDest)
            return refuse(EQUIP_ERR_BAG_FULL, Acore::StringFormat("the bag at bag place {} has no free place the item may go into", uint32(intoBagPlace)));
    }
    else
    {
        if (item->IsBag() && !toSelected)
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && destBagPlace < 0; ++n)
                if (!target.heldBags[n] && !IsCarriedPlaceReserved(toInventory, 0, uint8(INVENTORY_SLOT_BAG_START + n)))
                    destBagPlace = int8(n);
        if (destBagPlace < 0)
        {
            for (uint8 place = 0; place < MW_CARRIED_HOLDER_SIZE && !haveDest; ++place)
            {
                if (IsCarriedPlaceReserved(toInventory, 0, uint8(INVENTORY_SLOT_ITEM_START + place)))
                    continue;
                if (toSelected ? !m_items[INVENTORY_SLOT_ITEM_START + place] : (target.holder && !target.holder->GetItemByPos(place)))
                {
                    dest = toSelected ? uint16((uint16(INVENTORY_SLOT_BAG_0) << 8) | (INVENTORY_SLOT_ITEM_START + place))
                        : uint16((uint16(GetCarriedHolderAddress(toInventory)) << 8) | place);
                    haveDest = true;
                }
            }
            if (!haveDest && !item->IsBag())
                for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && !haveDest; ++n)
                    haveDest = freePlaceInBag(bagAt(n), dest);
            if (!haveDest)
                return refuse(EQUIP_ERR_INVENTORY_FULL, Acore::StringFormat("the {} inventory has no free place", CarriedInventoryNames[toInventory]));
        }
    }

    // Out of its place, into the new one.  The stock calls (as Player::SwapItem moves an item): RemoveItem, then StoreItem, which marks it changed and
    // queues it; a bag in a bag place of a held inventory is held by hand (it is in no player slot).  The next save writes the row in the table of the
    // inventory it is in now and deletes its rows in every other item table, in one transaction
    if (fromHeldBag)
        _UnholdCarriedBag(fromInventory, fromBagPlace, true);
    else
        RemoveItem(item->GetBagSlot(), item->GetSlot(), true);

    if (!toSelected)
    {
        // The refund and trade-back state ends when an item leaves the selected inventory (the class containers' D245; GetItemByGuid sees only the stock
        // places before chunk 9.2a, and the save would drop a refund reference it cannot find)
        if (item->IsRefundable())
            item->SetNotRefundable(this);
        if (item->IsBOPTradable())
            item->ClearSoulboundTradeable(this);
    }

    if (destBagPlace >= 0)
    {
        // A bag place binds a bag that binds when equipped, as a stock bag place does (Player::_StoreItem)
        if (proto->Bonding == BIND_WHEN_EQUIPPED)
            item->SetBinding(true);
        _HoldCarriedBag(toInventory, uint8(destBagPlace), item->ToBag(), true);
        item->SetState(ITEM_CHANGED, this);
    }
    else
    {
        ItemPosCountVec destVector;
        destVector.push_back(ItemPosCount(dest, item->GetCount()));
        if (!StoreItem(destVector, item, true))
        {
            // Cannot happen (the place was checked empty): the item is out of every place; it goes back where it was by the same stock call, or to the mail
            LOG_ERROR("entities.player", "Player::MoveItemToCarriedInventory: player {} ({}): item {} could not be stored at bag {} slot {}", GetName(), GetGUID().GetCounter(),
                item->GetGUID().GetCounter(), uint32(dest >> 8), uint32(dest & 255));
            return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the store failed (see the error log)");
        }
    }

    LOG_INFO("server.mwclass", "Player::MoveItemToCarriedInventory: player {} ({}): item {} (entry {}) from the {} inventory to the {} inventory at {}", GetName(), GetGUID().GetCounter(),
        item->GetGUID().GetCounter(), item->GetEntry(), CarriedInventoryNames[fromInventory], CarriedInventoryNames[toInventory],
        destBagPlace >= 0 ? Acore::StringFormat("bag place {}", int32(destBagPlace)) : Acore::StringFormat("bag {} slot {}", uint32(dest >> 8), uint32(dest & 255)));
    return EQUIP_ERR_OK;
}

void Player::BuildCarriedInventoryInfo(std::vector<std::string>& lines) const
{
    lines.push_back(Acore::StringFormat("mwinv {} ({}): selected inventory {} ({}); mw_character.active_inventory {}", GetName(), GetGUID().GetCounter(), uint32(m_mwSelectedInventory),
        CarriedInventoryNames[m_mwSelectedInventory], uint32(m_mwClassSet.activeInventory)));
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory const& inventory = m_mwInventories[i];
        std::string owner = i == MW_CARRIED_INVENTORY_SHARED ? std::string("the character (character_inventory)") : std::string("no class (an empty class slot)");
        if (i != MW_CARRIED_INVENTORY_SHARED && inventory.loaded)
        {
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(MWClassId(inventory.world, uint16(inventory.key)));
            owner = Acore::StringFormat("class ({}, {}) {} of {} (mw_character_inventory)", uint32(inventory.world), inventory.key, info ? info->Name : std::string("?"),
                MWWorlds::GetWorldName(inventory.world));
        }
        uint32 count = 0;
        ForEachCarriedItem(uint8(1u << i), [&count](Item*, uint8) { ++count; });
        lines.push_back(Acore::StringFormat("  inventory {} ({}): {}; {}; {}; holder at bag {} ({} places), held bags at {} to {}; {} items", uint32(i), CarriedInventoryNames[i],
            owner, inventory.loaded ? "loaded" : "not loaded", i == m_mwSelectedInventory ? "SELECTED: in the stock carried slots" : "held", uint32(GetCarriedHolderAddress(i)),
            inventory.holder ? inventory.holder->GetBagSize() : 0, uint32(GetCarriedBagAddress(i, 0)), uint32(GetCarriedBagAddress(i, MW_CARRIED_BAG_PLACES - 1)), count));
        ForEachCarriedItem(uint8(1u << i), [this, &lines](Item* item, uint8)
        {
            uint8 inv = 0;
            ObjectGuid::LowType bagGuid = 0;
            uint8 slot = 0;
            uint8 const kind = _GetCarriedInventoryDBPosition(item, inv, bagGuid, slot);
            ItemTemplate const* proto = item->GetTemplate();
            lines.push_back(Acore::StringFormat("    {}: item {} entry {} \"{}\" x{}, world {}; at bag {} slot {}; state {}{}", DescribeCarriedPlace(bagGuid, slot), item->GetGUID().GetCounter(),
                item->GetEntry(), proto ? proto->Name1 : std::string("?"), item->GetCount(), proto ? MWWorlds::GetWorldName(proto->World) : "?", uint32(item->GetBagSlot()),
                uint32(item->GetSlot()), uint32(item->GetState()), kind == MW_CARRIED_ROW_CARRIED ? "" : " (NO HOME PLACE)"));
        });
    }

    // The classes in no slot: their inventories are rows only (C3)
    if (QueryResult result = CharacterDatabase.Query("SELECT world, class_key, COUNT(*) FROM mw_character_inventory WHERE guid = {} GROUP BY world, class_key ORDER BY world, class_key",
        GetGUID().GetCounter()))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint32 const key = fields[1].Get<uint32>();
            bool loadedNow = false;
            for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
                if (m_mwInventories[i].loaded && m_mwInventories[i].world == world && m_mwInventories[i].key == key)
                    loadedNow = true;
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(MWClassId(world, uint16(key)));
            lines.push_back(Acore::StringFormat("  rows of class ({}, {}) {}: {} in mw_character_inventory ({})", uint32(world), key, info ? info->Name : std::string("?"),
                fields[2].Get<uint64>(), loadedNow ? "its inventory is loaded" : "STORED: rows only, nothing in memory"));
        } while (result->NextRow());
    }
    else
        lines.push_back("  no row in mw_character_inventory");
    // Chunk 9.2a (T139 b): the places reserved for rows the loader left
    std::vector<std::string> reservedLines;
    ListCarriedReservedPlaces(reservedLines);
    for (std::string const& line : reservedLines)
        lines.push_back("  " + line);
}

void Player::CheckCarriedInventoryInvariant(std::vector<std::string>& breaches) const
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();

    // C5: active_inventory names Shared or a class slot that holds a class.  Chunk 9.1 never selects anything but Shared
    uint8 const active = m_mwClassSet.activeInventory;
    if (active != MW_CARRIED_INVENTORY_SHARED && (active >= MW_CARRIED_INVENTORY_COUNT || !m_mwClassSet.slots[active - 1].IsSet()))
        breaches.push_back(Acore::StringFormat("C5: active_inventory {} names no class slot that holds a class", uint32(active)));
    if (m_mwSelectedInventory != MW_CARRIED_INVENTORY_SHARED)
        breaches.push_back(Acore::StringFormat("C5: inventory {} is selected (chunk 9.1 never selects one)", uint32(m_mwSelectedInventory)));

    // C3: an inventory is loaded exactly for the class in its slot
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory const& inventory = m_mwInventories[i];
        if (!inventory.holder)
            breaches.push_back(Acore::StringFormat("inventory {} has no holder", uint32(i)));
        if (i == MW_CARRIED_INVENTORY_SHARED)
        {
            if (!inventory.loaded)
                breaches.push_back("C3: the Shared inventory is not loaded");
            continue;
        }
        MWActiveClass const& slotClass = m_mwClassSet.slots[i - 1];
        if (inventory.loaded != slotClass.IsSet())
            breaches.push_back(Acore::StringFormat("C3: inventory {} is {} while its class slot {}", uint32(i), inventory.loaded ? "loaded" : "not loaded",
                slotClass.IsSet() ? "holds a class" : "is empty"));
        else if (inventory.loaded && (inventory.world != slotClass.cls.world || inventory.key != slotClass.key))
            breaches.push_back(Acore::StringFormat("C3: inventory {} is loaded for class ({}, {}) but its slot holds ({}, {})", uint32(i), uint32(inventory.world), inventory.key,
                uint32(slotClass.cls.world), slotClass.key));
        if (!inventory.loaded)
        {
            bool holds = false;
            for (Bag* bag : inventory.heldBags)
                holds = holds || bag;
            if (inventory.holder && !inventory.holder->IsEmpty())
                holds = true;
            if (holds)
                breaches.push_back(Acore::StringFormat("C3: inventory {} is not loaded but holds items", uint32(i)));
        }
    }

    // C4: the selected inventory's holder is empty and it holds no bag at a held address; every other inventory is in its holder and held bags only
    MWCarriedInventory const& selected = m_mwInventories[m_mwSelectedInventory];
    if (selected.holder && !selected.holder->IsEmpty())
        breaches.push_back("C4: the selected inventory's holder is not empty");
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        if (selected.heldBags[n])
            breaches.push_back(Acore::StringFormat("C4: the selected inventory has a bag held at bag place {}", uint32(n)));
    std::set<Item const*> inSlots;
    for (uint8 slot = 0; slot < PLAYER_SLOT_END; ++slot)
        if (m_items[slot])
            inSlots.insert(m_items[slot]);
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        if (i == m_mwSelectedInventory)
            continue;
        MWCarriedInventory const& inventory = m_mwInventories[i];
        if (inventory.holder)
        {
            if (inventory.holder->GetBagAddress() != GetCarriedHolderAddress(i))
                breaches.push_back(Acore::StringFormat("C4: inventory {}'s holder has address {}", uint32(i), uint32(inventory.holder->GetBagAddress())));
            for (uint32 j = 0; j < inventory.holder->GetBagSize(); ++j)
                if (Item* item = inventory.holder->GetItemByPos(uint8(j)))
                    if (inSlots.count(item) || GetItemByPos(GetCarriedHolderAddress(i), uint8(j)) != item || item->GetContainer() != inventory.holder)
                        breaches.push_back(Acore::StringFormat("C4: item {} in inventory {}'s holder at {} is also in a player slot or not found at its address", item->GetGUID().GetCounter(),
                            uint32(i), j));
        }
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            Bag* bag = inventory.heldBags[n];
            if (!bag)
                continue;
            if (inSlots.count(bag) || const_cast<Bag*>(bag)->GetContainer() || bag->GetSlot() != INVENTORY_SLOT_BAG_START + n || bag->GetBagAddress() != GetCarriedBagAddress(i, n))
                breaches.push_back(Acore::StringFormat("C4: bag {} held at inventory {} bag place {} has slot {}, address {}{}", bag->GetGUID().GetCounter(), uint32(i), uint32(n),
                    uint32(bag->GetSlot()), uint32(bag->GetBagAddress()), inSlots.count(bag) ? ", and is in a player slot too" : ""));
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                if (Item* item = bag->GetItemByPos(uint8(j)))
                    if (item->GetContainer() != bag || GetItemByPos(GetCarriedBagAddress(i, n), uint8(j)) != item)
                        breaches.push_back(Acore::StringFormat("C4: item {} in the bag held at inventory {} bag place {} is not found at its address", item->GetGUID().GetCounter(), uint32(i),
                            uint32(n)));
        }
    }

    // C6: every item of a class inventory is of its class's world; and no item is in two inventories (C1, memory)
    std::map<ObjectGuid::LowType, uint8> inventoryOfItem;
    std::map<ObjectGuid::LowType, Item*> itemOfGuid;
    ForEachCarriedItem(0x0F, [&](Item* item, uint8 inventory)
    {
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        if (inventoryOfItem.count(itemGuid))
            breaches.push_back(Acore::StringFormat("C1: item {} is in inventory {} and inventory {}", itemGuid, uint32(inventoryOfItem[itemGuid]), uint32(inventory)));
        inventoryOfItem[itemGuid] = inventory;
        itemOfGuid[itemGuid] = item;
        ItemTemplate const* proto = item->GetTemplate();
        if (inventory != MW_CARRIED_INVENTORY_SHARED && proto && proto->World != m_mwInventories[inventory].world)
            breaches.push_back(Acore::StringFormat("C6: item {} (entry {}) of {} is in the inventory of a class of {}", itemGuid, item->GetEntry(), MWWorlds::GetWorldName(proto->World),
                MWWorlds::GetWorldName(m_mwInventories[inventory].world)));
    });

    // C1 and C2 against the rows (for the items whose state is saved; an item with a change not saved yet is not compared)
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CARRIED_ROWS_CHECK);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, lowGuid);
    PreparedQueryResult result = CharacterDatabase.Query(stmt);
    struct RowSeen
    {
        uint8 table;
        uint8 world;
        uint32 key;
        uint32 bag;
        uint8 slot;
    };
    std::map<ObjectGuid::LowType, RowSeen> rowOfItem;
    std::map<std::tuple<uint8, uint8, uint32, uint32, uint8>, uint32> rowsAtPlace;
    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            RowSeen row;
            row.table = uint8(fields[0].Get<uint64>());
            row.world = uint8(fields[1].Get<uint64>());
            row.key = uint32(fields[2].Get<uint64>());
            row.bag = uint32(fields[3].Get<uint64>());
            row.slot = uint8(fields[4].Get<uint64>());
            ObjectGuid::LowType const itemGuid = ObjectGuid::LowType(fields[5].Get<uint64>());
            bool const noInstance = fields[6].IsNull();
            uint32 const entry = noInstance ? 0 : uint32(fields[6].Get<uint64>());
            uint64 const owner = fields[7].IsNull() ? 0 : fields[7].Get<uint64>();
            uint64 const inOther = fields[8].Get<uint64>();
            uint64 const bagRows = fields[9].Get<uint64>();
            char const* const tableName = row.table ? "mw_character_inventory" : "character_inventory";
            ++rowsAtPlace[std::make_tuple(row.table, row.world, row.key, row.bag, row.slot)];
            rowOfItem[itemGuid] = row;

            // Only the carried places of character_inventory concern this check (its other rows are the stock save's)
            bool const carriedStockRow = row.table == 0 && ((row.bag == 0 && row.slot >= INVENTORY_SLOT_BAG_START && row.slot < INVENTORY_SLOT_ITEM_END) || row.bag != 0);
            if (row.table == 0 && !carriedStockRow)
                continue;
            if (noInstance)
                breaches.push_back(Acore::StringFormat("C1: {} row of item {} has no item_instance", tableName, itemGuid));
            else if (owner != lowGuid)
                breaches.push_back(Acore::StringFormat("C1: {} row of item {} names an item owned by {}", tableName, itemGuid, owner));
            if (inOther)
                breaches.push_back(Acore::StringFormat("C1: item {} has rows in both character_inventory and mw_character_inventory", itemGuid));
            if (row.table == 1)
            {
                if (row.bag == 0 && row.slot >= INVENTORY_SLOT_BAG_START && row.slot < INVENTORY_SLOT_BAG_END)
                {
                    ItemTemplate const* proto = entry ? sObjectMgr->GetItemTemplate(entry) : nullptr;
                    if (proto && proto->InventoryType != INVTYPE_BAG)
                        breaches.push_back(Acore::StringFormat("C2: the bag place row of item {} (entry {}) is not a bag", itemGuid, entry));
                }
                else if (row.bag == 0 && (row.slot < INVENTORY_SLOT_ITEM_START || row.slot >= INVENTORY_SLOT_ITEM_END))
                    breaches.push_back(Acore::StringFormat("C2: the row of item {} has bag 0 and slot {} (no carried place)", itemGuid, uint32(row.slot)));
                else if (row.bag != 0 && !bagRows)
                    breaches.push_back(Acore::StringFormat("C2: the row of item {} is in bag {}, which is no bag place row of the same class's inventory", itemGuid, row.bag));

                int8 inventory = -1;
                for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
                    if (m_mwInventories[i].loaded && m_mwInventories[i].world == row.world && m_mwInventories[i].key == row.key)
                        inventory = int8(i);
                if (inventory < 0)
                {
                    if (_IsItemGuidLoadedAnywhere(itemGuid))
                        breaches.push_back(Acore::StringFormat("C3: item {} of class ({}, {}), which is in no slot, is loaded in memory", itemGuid, uint32(row.world), row.key));
                    continue;
                }
                auto itemItr = itemOfGuid.find(itemGuid);
                // Chunk 9.2a (T139 b): a row the loader left at a reserved place is named by ListCarriedReservedPlaces, not a breach
                auto reservedItr = m_mwInventories[inventory].reserved.find(std::make_pair(row.bag, row.slot));
                if (itemItr == itemOfGuid.end() && reservedItr != m_mwInventories[inventory].reserved.end() && reservedItr->second.first == itemGuid)
                    continue;
                if (itemItr == itemOfGuid.end())
                {
                    breaches.push_back(Acore::StringFormat("C3: item {} of the loaded inventory of class ({}, {}) is not in memory", itemGuid, uint32(row.world), row.key));
                    continue;
                }
                if (inventoryOfItem[itemGuid] != uint8(inventory) && itemItr->second->GetState() == ITEM_UNCHANGED)
                    breaches.push_back(Acore::StringFormat("C1: item {}'s row is under class ({}, {}) but the item is in inventory {}", itemGuid, uint32(row.world), row.key,
                        uint32(inventoryOfItem[itemGuid])));
            }
        } while (result->NextRow());
    }
    for (auto const& placeCount : rowsAtPlace)
        if (placeCount.second > 1)
            breaches.push_back(Acore::StringFormat("C2: {} rows at one place (table {}, class ({}, {}), bag {}, slot {})", placeCount.second, uint32(std::get<0>(placeCount.first)),
                uint32(std::get<1>(placeCount.first)), std::get<2>(placeCount.first), std::get<3>(placeCount.first), uint32(std::get<4>(placeCount.first))));

    // Every saved carried item has its one row at its home place in the table of its inventory
    for (auto const& entry : itemOfGuid)
    {
        Item* item = entry.second;
        if (item->GetState() != ITEM_UNCHANGED)
            continue;
        uint8 inventory = 0;
        ObjectGuid::LowType bagGuid = 0;
        uint8 slot = 0;
        if (_GetCarriedInventoryDBPosition(item, inventory, bagGuid, slot) != MW_CARRIED_ROW_CARRIED)
        {
            breaches.push_back(Acore::StringFormat("C2: item {} has no home place", entry.first));
            continue;
        }
        auto rowItr = rowOfItem.find(entry.first);
        if (rowItr == rowOfItem.end())
        {
            breaches.push_back(Acore::StringFormat("C1: item {} of inventory {} has no row (it is saved)", entry.first, uint32(inventory)));
            continue;
        }
        RowSeen const& row = rowItr->second;
        uint8 const wantTable = inventory == MW_CARRIED_INVENTORY_SHARED ? 0 : 1;
        bool const sameClass = wantTable == 0 || (row.world == m_mwInventories[inventory].world && row.key == m_mwInventories[inventory].key);
        if (row.table != wantTable || !sameClass || row.bag != bagGuid || row.slot != slot)
            breaches.push_back(Acore::StringFormat("C2: item {} is at inventory {} {} but its row is in {} (class ({}, {})) {}", entry.first, uint32(inventory),
                DescribeCarriedPlace(bagGuid, slot), row.table ? "mw_character_inventory" : "character_inventory", uint32(row.world), row.key, DescribeCarriedPlace(row.bag, row.slot)));
    }
}

// Stage 9 (research 13 section 7.1 step 6), and the Primary change's step 10 item 5 (stage 4): every item objective of the quests in the log counted
// again, as AddQuest does, and a quest whose counts changed put to complete or incomplete by what it now needs
void Player::_RecountQuestItemObjectives(char const* why)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (QuestStatusMap::iterator itr = m_QuestStatus.begin(); itr != m_QuestStatus.end(); ++itr)
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(itr->first);
        // A tracking quest is rewarded by CompleteQuest itself, so it is left as it was saved
        if (!quest || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_DELIVER) || quest->IsAutoComplete() || quest->HasFlag(QUEST_FLAGS_TRACKING))
            continue;
        QuestStatusData& questStatus = itr->second;
        if (questStatus.Status != QUEST_STATUS_INCOMPLETE && questStatus.Status != QUEST_STATUS_COMPLETE)
            continue;
        bool countsChanged = false;
        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 const required = quest->RequiredItemCount[i];
            if (required == 0)
                continue;
            uint16 const count = uint16(std::min<uint32>(GetItemCount(quest->RequiredItemId[i], true), required));
            if (questStatus.ItemCount[i] != count)
            {
                questStatus.ItemCount[i] = count;
                countsChanged = true;
            }
        }
        if (!countsChanged)
            continue;
        m_QuestStatusSave[itr->first] = true;
        QuestStatusData asked = questStatus;
        asked.Status = QUEST_STATUS_INCOMPLETE;
        bool const canComplete = CanCompleteQuest(itr->first, &asked);
        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): quest {} item counts follow the bags (status {}, can complete {}){}", GetName(), lowGuid,
            itr->first, uint32(questStatus.Status), canComplete ? 1 : 0, why);
        if (questStatus.Status == QUEST_STATUS_INCOMPLETE && canComplete)
            CompleteQuest(itr->first);
        else if (questStatus.Status == QUEST_STATUS_COMPLETE && !canComplete)
            IncompleteQuest(itr->first);
    }
}
