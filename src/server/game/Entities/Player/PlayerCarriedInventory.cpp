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
// switch's unload and reload, the save's position, the walk over the items, and the GM tools.  Chunk 9.3 is the selection (at the end of this file): the
// stock carried slots hold the SELECTED inventory, which may be a class's.
//
// Threads: everything here runs on the player's own thread, as the inventory does (DESIGN.md I5): its map thread, or the world thread while it is in
// no map (the login, a GM command through the console while the maps are not updating).

#include "Bag.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Language.h"
#include "Log.h"
#include "LootItemStorage.h"
#include "MWWorlds.h"
#include "Mail.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellMgr.h"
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

    // Lane Core C4 step A (DESIGN-C4.md, Q3): the player's line when the item's world keeps it out of the Shared bags or the borrowed stock slots
    // (MWClassWorldHandler::CanInventoryHoldWorldItem): "That item stays in Midgard." for an RO item, the item's world's name for any other
    std::string CarriedWorldItemStaysLine(ItemTemplate const* proto)
    {
        return Acore::StringFormat("That item stays in {}.", MWWorlds::GetWorldName(proto->World));
    }

    // Lane Core C4 step A (D306: the world rule is never asked at a load): the item's world is asked by the two-argument CanInventoryHoldItem and by
    // _MaySelectedInventoryHold only in play, the same test as _SendCarriedChatLine's.  Out of it (the login load: _LoadInventory's named-place stores
    // and bag places, _LoadClassEquipment; the profile-swap and class-switch reloads, which run under the loading flag; character creation; the
    // window of a far teleport) the answers are those from before C4, so a load never sends an item of Shared to the item error mail.  The RO items a
    // load keeps in Shared away from Midgard are the login repair's (step C).  The three-argument CanInventoryHoldItem is never skipped (the border walk)
    bool IsCarriedWorldItemAsked(Player const* player)
    {
        return player->IsInWorld() && player->GetSession() && !player->GetSession()->PlayerLoading();
    }

    // The GM tools' and the log's reason for a world rule refusal: a class inventory's world, or (C4) the item's world at the place for Shared
    std::string CarriedWorldRuleReason(ItemTemplate const* proto, uint8 inventory, uint8 inventoryWorld)
    {
        if (inventory == MW_CARRIED_INVENTORY_SHARED)
            return Acore::StringFormat("the item's world: the item is of {}, which keeps it out of the Shared inventory here (CanInventoryHoldWorldItem)",
                MWWorlds::GetWorldName(proto->World));
        return Acore::StringFormat("the world rule: the item is of {}, the {} inventory takes only items of {}", MWWorlds::GetWorldName(proto->World),
            CarriedInventoryNames[inventory], MWWorlds::GetWorldName(inventoryWorld));
    }
}

bool Player::CheckItemWorldUse(Item* item, uint8 castCount, bool isOpen)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || MWWorlds::IsItemUsableAnywhere(proto->ItemId))
        return true;
    uint8 const placeWorld = MapWorlds::GetWorldOfMap(GetMapId());
    if (MWWorlds::GetItemUseGroup(proto->World) == MWWorlds::GetItemUseGroup(placeWorld))
        return true;

    // The refusal: never SPELL_FAILED_DONT_REPORT (it leaves the client's global cooldown, T515/T519); SPELL_FAILED_CUSTOM_ERROR with custom error 0
    // clears it and shows no text (its string isn't in GlobalStrings.lua), so the chat line is the only message.  The equip error frees the item's
    // grey lock, as every other refusal of the use handler; an open's lock is freed only by a loot release for the item
    SpellInfo const* useSpell = nullptr;
    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS && !isOpen && !useSpell; ++i)
        if (proto->Spells[i].SpellId > 0 && proto->Spells[i].SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
            useSpell = sSpellMgr->GetSpellInfo(proto->Spells[i].SpellId);
    if (useSpell)
        Spell::SendCastResult(this, useSpell, castCount, SPELL_FAILED_CUSTOM_ERROR);
    SendEquipError(EQUIP_ERR_NONE, item, nullptr);
    if (isOpen)
        SendLootRelease(item->GetGUID());
    ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("That item can only be used in {}.", MWWorlds::GetItemUseGroupName(proto->World)));
    LOG_INFO("server.mwclass", "item world use refused: player {} ({}) {} item {} (entry {}, world {}) on map {} (world {})", GetName(),
        GetGUID().GetCounter(), isOpen ? "opened" : "used", item->GetGUID().ToString(), proto->ItemId, MWWorlds::GetWorldName(proto->World), GetMapId(),
        MWWorlds::GetWorldName(placeWorld));
    return false;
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

// Chunk W2a (W2.2, research 19 section 5 row W2; addendum D2): the key a class's carried inventory rows are written under.  D362: Azeroth, Norrath
// and Midgard key a class by its id; a world keying by something else has its record's key, which is told only when the character holds ONE record of
// the class (two or more: refused, never guessed)
bool Player::GetClassInventoryKey(MWClassId cls, uint32& key) const
{
    key = 0;
    if (!cls.IsSet())
        return false;
    uint32 found = 0;
    uint32 recordKey = 0;
    for (MWClassRecordRow const& record : m_mwClassSet.records)
    {
        if (record.world == cls.world && record.classId == cls.id)
        {
            ++found;
            recordKey = record.key;
        }
    }
    if (found > 1)
        return false;
    key = found ? recordKey : uint32(cls.id);
    return true;
}

// W2.2: the inventory LOADED for the class, by the inventory's own (world, key) (design check N5): an inventory can stay loaded under a class that
// left its slot (_SyncCarriedInventoryClasses), and a seated class's inventory may not be loaded yet; the slot is never asked
uint8 Player::GetCarriedInventoryOfClass(MWClassId cls) const
{
    uint32 key = 0;
    if (!GetClassInventoryKey(cls, key))
        return MW_CARRIED_INVENTORY_COUNT;
    for (uint8 i = MW_CARRIED_INVENTORY_SHARED + 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
        if (m_mwInventories[i].loaded && m_mwInventories[i].world == cls.world && m_mwInventories[i].key == key)
            return i;
    return MW_CARRIED_INVENTORY_COUNT;
}

// Chunk W2a (W2.3, research 19 D666; design check M1, M2; addendum C-3): a new item into a named carried inventory, selected or held.  The core's own
// placement: the world rule and the bag-place seam (W2.6) are asked, no module equip hook (no CanEquipItem).  Nothing is created unless the whole
// count has a place; nothing is mailed (the caller mails what was refused for room)
InventoryResult Player::StoreNewItemInCarriedInventory(uint8 inventory, uint32 itemEntry, uint32 count, int8 bagPlace, Item** stored, std::string* refusal)
{
    if (stored)
        *stored = nullptr;
    auto refuse = [refusal](InventoryResult result, std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return result;
    };

    // Addendum C-3: in the world, not while loading, leaving or being teleported (first since fix batch N11: the clearest text during a login)
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the character is entering or leaving the world");
    if (IsBeingTeleported())
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the character is being teleported");
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[inventory].loaded)
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, Acore::StringFormat("inventory {} is not loaded", uint32(inventory)));
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a class switch is waiting or running");
    char const* borrowedBy = nullptr;
    if (AreCarriedSlotsBorrowed(&borrowedBy))
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, Acore::StringFormat("the inventories are frozen: {}", borrowedBy));
    // Fix batch N4: -1 is the search, 0-3 a bag place; anything else does not exist
    if (bagPlace < -1)
        return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, Acore::StringFormat("bag place {} does not exist", int32(bagPlace)));
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto)
        return refuse(EQUIP_ERR_ITEM_NOT_FOUND, Acore::StringFormat("no item template {}", itemEntry));
    if (count == 0)
        return refuse(EQUIP_ERR_ITEM_NOT_FOUND, "a count of 0");
    // The world rule (section 5.1); no chat line: the caller says what it says
    if (!CanInventoryHoldItem(inventory, proto))
        return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, CarriedWorldRuleReason(proto, inventory, m_mwInventories[inventory].world));
    // The item's own limits (unique, limit category), as every stock store asks them
    if (InventoryResult limit = CanTakeMoreSimilarItems(itemEntry, count); limit != EQUIP_ERR_OK)
        return refuse(limit, Acore::StringFormat("the character cannot carry {} more of item {} (unique or limit category)", count, itemEntry));

    bool const selected = inventory == m_mwSelectedInventory;
    Item* item = nullptr;
    std::string where;
    if (bagPlace < 0)
    {
        // The inventory's own search: stacks first, its special bags, its backpack, its plain bags (reserved places skipped); the whole count or nothing
        ItemPosCountVec dest;
        uint32 left = count;
        _CanStoreItemInInventory(inventory, dest, proto, left, nullptr);
        if (left > 0 || dest.empty())
            return refuse(EQUIP_ERR_INVENTORY_FULL, Acore::StringFormat("no room for the whole count ({} of {} would not fit)", left, count));
        for (ItemPosCount const& pos : dest)
            where += Acore::StringFormat("{}bag {} slot {} x{}", where.empty() ? "" : ", ", uint32(pos.pos >> 8), uint32(pos.pos & 255), pos.count);
        ++m_mwCarriedStoreQuiet;        // no overflow line of section 6.3: the caller named the inventory
        item = StoreNewItem(dest, itemEntry, true, Item::GenerateItemRandomPropertyId(itemEntry));
        --m_mwCarriedStoreQuiet;
        if (!item)
        {
            LOG_ERROR("entities.player", "Player::StoreNewItemInCarriedInventory: player {} ({}): item {} x{} could not be stored at {} of the {} inventory", GetName(),
                GetGUID().GetCounter(), itemEntry, count, where, CarriedInventoryNames[inventory]);
            return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the store failed (see the error log)");
        }
    }
    else
    {
        // A bag place: empty, not reserved, an INVTYPE_BAG (design check M2: Item::IsBag and NewItemOrBag know INVTYPE_BAG only), one bag
        if (bagPlace >= int8(MW_CARRIED_BAG_PLACES))
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, Acore::StringFormat("bag place {} does not exist (0 to 3)", int32(bagPlace)));
        uint8 const n = uint8(bagPlace);
        uint8 const slot = uint8(INVENTORY_SLOT_BAG_START + n);
        if (proto->InventoryType != INVTYPE_BAG)
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, "not a bag");
        if (count != 1)
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, "a bag place takes one bag");
        if (selected ? m_items[slot] != nullptr : m_mwInventories[inventory].heldBags[n] != nullptr)
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, Acore::StringFormat("bag place {} is taken", uint32(n)));
        if (selected ? _IsSelectedStockPlaceReserved(INVENTORY_SLOT_BAG_0, slot) : IsCarriedPlaceReserved(inventory, 0, slot))
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, Acore::StringFormat("bag place {} is reserved (a row left by the loader)", uint32(n)));
        // W2.6 (D586): the bag's world may keep it out of this inventory's bag places; its line to the player
        std::string reason;
        if (!_MayCarriedBagPlaceHold(proto, inventory, &reason))
        {
            if (!reason.empty())
                _SendCarriedChatLine(reason);
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, reason.empty() ? std::string("the bag's world keeps it out of that bag place") : reason);
        }
        where = Acore::StringFormat("bag place {}", uint32(n));
        if (selected)
        {
            // The stock bag-slot store (_StoreItem binds a BoE, BoP or quest bag at a bag position, queues it, adds its durations), then its equip
            // effects on as the exchange puts them on a stock bag place (design check M1: RemoveItem and the exchange take them off unconditionally)
            ItemPosCountVec dest;
            dest.push_back(ItemPosCount(uint16((uint16(INVENTORY_SLOT_BAG_0) << 8) | slot), 1));
            ++m_mwCarriedStoreQuiet;
            item = StoreNewItem(dest, itemEntry, true, Item::GenerateItemRandomPropertyId(itemEntry));
            --m_mwCarriedStoreQuiet;
            if (!item || m_items[slot] != item)
            {
                LOG_ERROR("entities.player", "Player::StoreNewItemInCarriedInventory: player {} ({}): bag {} could not be stored at stock bag place {}", GetName(),
                    GetGUID().GetCounter(), itemEntry, uint32(n));
                return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the store failed (see the error log)");
            }
            if (proto->ItemSet)
                AddItemsSetItem(this, item);
            _ApplyItemMods(item, slot, true);
        }
        else
        {
            // A held bag place: held by hand (as MoveItemToCarriedInventory's bag place), with what StoreNewItem and _StoreItem do for a new bag
            item = Item::CreateItem(itemEntry, 1, this, false, Item::GenerateItemRandomPropertyId(itemEntry));
            Bag* bag = item ? item->ToBag() : nullptr;
            if (!bag)
            {
                delete item;
                LOG_ERROR("entities.player", "Player::StoreNewItemInCarriedInventory: player {} ({}): bag {} could not be created", GetName(), GetGUID().GetCounter(), itemEntry);
                return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the bag could not be created (see the error log)");
            }
            if (proto->Quality >= ITEM_QUALITY_RARE)
                AdditionalSavingAddMask(ADDITIONAL_SAVING_INVENTORY_AND_GOLD);
            ItemAddedQuestCheck(itemEntry, 1);
            UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_RECEIVE_EPIC_ITEM, itemEntry, 1);
            UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_OWN_ITEM, itemEntry, 1);
            // A bag place binds as a stock bag position does (_StoreItem: BoP, quest and, at a bag position, BoE)
            if (proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_QUEST_ITEM || proto->Bonding == BIND_WHEN_EQUIPPED)
                bag->SetBinding(true);
            _HoldCarriedBag(inventory, n, bag, true);
            AddEnchantmentDurations(bag);
            AddItemDurations(bag);
            bag->SetState(ITEM_CHANGED, this);      // a new item stays ITEM_NEW and is queued: the next save writes its row at slot 19 + n
            sScriptMgr->OnPlayerStoreNewItem(this, bag, 1);
        }
        SendCarriedInventories();
    }

    LOG_INFO("server.mwclass", "Player::StoreNewItemInCarriedInventory: player {} ({}): new item {} (entry {}) x{} into the {} inventory ({}) at {}{}", GetName(),
        GetGUID().GetCounter(), item->GetGUID().GetCounter(), itemEntry, count, CarriedInventoryNames[inventory], selected ? "selected" : "held", where,
        bagPlace >= 0 ? Acore::StringFormat(" (InventoryType {}, bonding {}, bound {})", uint32(proto->InventoryType), uint32(proto->Bonding), item->IsSoulBound() ? 1 : 0) : std::string());
    if (stored)
        *stored = item;
    return EQUIP_ERR_OK;
}

bool Player::HasClassSlotInventory(uint8 classSlot) const
{
    if (!m_mwClassSet.loaded || classSlot >= MAX_MW_CLASS_SLOTS)
        return false;
    MWActiveClass const& slotClass = m_mwClassSet.slots[classSlot];
    return slotClass.IsSet() && sMWClassMgr->DoesClassUseClassInventory(slotClass.cls);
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

// Chunk 9.2b (research 13 section 5.1): the world rule.  Lane Core C4 step A: the place's world is the character's map's, looked up only when the item's
// world is asked (Shared with a known template: MapWorlds takes its registry's lock, and the class inventories' rule never needs it)
bool Player::CanInventoryHoldItem(uint8 inventory, ItemTemplate const* proto) const
{
    if (inventory == MW_CARRIED_INVENTORY_SHARED && proto)
        return !IsCarriedWorldItemAsked(this) || CanInventoryHoldItem(inventory, proto, MapWorlds::GetWorldOfMap(GetMapId()));
    return CanInventoryHoldItem(inventory, proto, MAP_WORLD_AZEROTH);     // placeWorld is not read below
}

// C4 step A: the Shared inventory holds what the item's world allows at placeWorld (no core exceptions; before C4, anything).  A class inventory keeps
// the world rule, whatever the place
bool Player::CanInventoryHoldItem(uint8 inventory, ItemTemplate const* proto, uint8 placeWorld) const
{
    if (inventory == MW_CARRIED_INVENTORY_SHARED)
        return !proto || sMWClassMgr->CanInventoryHoldWorldItem(this, proto, MW_CARRIED_INVENTORY_SHARED, placeWorld);
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || !proto || !m_mwInventories[inventory].loaded)
        return false;
    return proto->World == m_mwInventories[inventory].world;
}

// Chunk 9.2b (research 13 section 4.5): the registry of the modules that put their own set into the stock carried slots.  Written at startup only
// (before any session exists), read from any map thread after
namespace
{
    std::vector<Player::CarriedSlotsUserTest>& CarriedSlotsUsers()
    {
        static std::vector<Player::CarriedSlotsUserTest> users;
        return users;
    }
}

void Player::RegisterCarriedSlotsUser(CarriedSlotsUserTest isBorrowing)
{
    if (!isBorrowing)
        return;
    std::vector<CarriedSlotsUserTest>& users = CarriedSlotsUsers();
    if (std::find(users.begin(), users.end(), isBorrowing) == users.end())
        users.push_back(isBorrowing);
    LOG_INFO("server.mwclass", "Player::RegisterCarriedSlotsUser: a module registered a test for its own set in the stock carried slots ({} registered)", uint32(users.size()));
}

bool Player::AreCarriedSlotsBorrowed(char const** which) const
{
    Player* self = const_cast<Player*>(this);
    // 1. A form is on (mod-rowow's Ragnarok form, mod-cityofheroes' form).  Chunk W2a (W2.1, research 19 D582): only if the form's handler borrows the
    // slots (MWGameFormHandler::BorrowsCarriedSlots, default true: every form today; mod-rowow answers false from W3b).  No form world known (a module's
    // own "cannot use class abilities" state with no form, or the window between EndGameForm and the module's flag going off): borrowed, as before
    if (!sScriptMgr->OnPlayerCanUseClassAbilities(self))
    {
        uint8 const formWorld = GetGameFormWorld();
        MWGameFormHandler const* form = formWorld != MW_CLASS_WORLD_NONE ? sMWClassMgr->GetGameFormHandler(formWorld) : nullptr;
        if (!form || form->BorrowsCarriedSlots())
        {
            // The text is unchanged (mod-everquest's Adventurer restore quotes it to the player); it cannot name the handler (a char const*)
            if (which)
                *which = "a form is on (OnPlayerCanUseClassAbilities)";
            return true;
        }
    }
    // 2. A registered module says its set is in the slots (mod-rowow: its Ragnarok set, in the form or on the Ragnarok page viewed out of it).  Chunk
    // W1 (MWDevNotes research 19, D581, TODO T127): the stand-in that stood here (any Midgard item in the stock carried slots froze them) is gone;
    // an item's world says nothing about whose set is in the slots (the owner's 2026-12-06 decision: the main bags hold every world's items)
    for (CarriedSlotsUserTest test : CarriedSlotsUsers())
    {
        if (test(self))
        {
            if (which)
                *which = "a registered module has its set in the slots (RegisterCarriedSlotsUser)";
            return true;
        }
    }
    if (which)
        *which = "no";
    return false;
}

// Lane Core classset31 step D (D10, the in-place change; Player.h).  Test (2) of AreCarriedSlotsBorrowed alone, the same text, when the form on is the
// map's own; else the whole test
bool Player::AreCarriedSlotsBorrowedApartFromForm(char const** which) const
{
    if (!IsInPlaceFormHere())
        return AreCarriedSlotsBorrowed(which);
    Player* self = const_cast<Player*>(this);
    for (CarriedSlotsUserTest test : CarriedSlotsUsers())
    {
        if (test(self))
        {
            if (which)
                *which = "a registered module has its set in the slots (RegisterCarriedSlotsUser)";
            return true;
        }
    }
    if (which)
        *which = "no";
    return false;
}

std::string Player::GetCarriedInventoryDisplayName(uint8 inventory, bool possessive) const
{
    if (inventory >= MW_CARRIED_INVENTORY_COUNT)
        return std::string("?");
    if (inventory == MW_CARRIED_INVENTORY_SHARED || !m_mwInventories[inventory].loaded)
        return std::string(CarriedInventoryNames[inventory]);
    MWCarriedInventory const& held = m_mwInventories[inventory];
    std::string name = Acore::StringFormat("{} {}", MWWorlds::GetWorldName(held.world), sMWClassMgr->GetClassName(MWClassId(held.world, uint16(held.key))));
    return possessive ? name + "'s" : name;
}

void Player::_SendCarriedChatLine(std::string const& text)
{
    if (IsInWorld() && GetSession() && !GetSession()->PlayerLoading())
        ChatHandler(GetSession()).SendSysMessage(text);
    else
        _SendClassEquipChatLine(text);      // told at the first update in the world, with the class system's other lines
}

void Player::SendCarriedWorldRuleRefusal(uint8 inventory, ItemTemplate const* proto)
{
    // C4 step A: the Shared bags or the borrowed stock slots, refused by the item's world
    if (inventory == MW_CARRIED_INVENTORY_SHARED || inventory == MW_CARRIED_INVENTORY_COUNT)
    {
        if (proto)
            _SendCarriedChatLine(CarriedWorldItemStaysLine(proto));
        return;
    }
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[inventory].loaded)
        return;
    _SendCarriedChatLine(Acore::StringFormat("Only {} items can go in your {} bags.", MWWorlds::GetWorldName(m_mwInventories[inventory].world),
        GetCarriedInventoryDisplayName(inventory, true)));
}

// Chunk 9.2b (research 13 section 6.1): which inventories CanStoreItem overflows into for an item, from the same rule CanStoreItem uses (the world rule,
// the freeze), so the store, the trade's test and GetFreeInventorySpace(proto) cannot drift apart
uint8 Player::_GetCarriedOverflowMask(ItemTemplate const* proto) const
{
    uint8 mask = 0;
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        if (i == m_mwSelectedInventory || !m_mwInventories[i].loaded)
            continue;
        if (proto ? CanInventoryHoldItem(i, proto) : i == MW_CARRIED_INVENTORY_SHARED)
            mask |= uint8(1u << i);
    }
    // Section 4.5: nothing overflows while a module's set is in the stock slots (the test is asked only when there is something to overflow into)
    if (mask && AreCarriedSlotsBorrowed())
        return 0;
    return mask;
}

// Lane Core C4 step A: in play (IsCarriedWorldItemAsked) the borrowed test comes first (before C4 it was asked last, only for a class inventory the
// world rule refused): while a module's set borrows the stock slots, they are no inventory's, and the item's world is asked for
// MW_CARRIED_INVENTORY_COUNT whatever inventory is selected.
// Else the Shared inventory asks the item's world (CanInventoryHoldItem for Shared), a class inventory its world rule.  A null proto keeps the answers
// from before C4 (borrowed or Shared: yes; a class inventory: no).  A false answer does not refuse by itself: CanStoreItem's "anywhere" overflows to
// any loaded inventory that accepts the item (_GetCarriedOverflowMask; none while borrowed), and only when none has room is the store refused
bool Player::_MaySelectedInventoryHold(ItemTemplate const* proto) const
{
    // Out of play: exactly the test from before C4, in its order (AreCarriedSlotsBorrowed asks modules: never for Shared at a load, as before)
    if (!IsCarriedWorldItemAsked(this))
        return m_mwSelectedInventory == MW_CARRIED_INVENTORY_SHARED || CanInventoryHoldItem(m_mwSelectedInventory, proto) || AreCarriedSlotsBorrowed();
    if (AreCarriedSlotsBorrowed())
        return !proto || sMWClassMgr->CanInventoryHoldWorldItem(this, proto, MW_CARRIED_INVENTORY_COUNT, MapWorlds::GetWorldOfMap(GetMapId()));
    return CanInventoryHoldItem(m_mwSelectedInventory, proto);
}

// Chunk W2a (W2.6, research 19 D586): the bag-place seam.  Asked of the handler of the BAG's world (ItemTemplate::World), never of the inventory's; a
// world with no handler allows.  inventoryWorld: the inventory's class world, or MW_INVENTORY_WORLD_SHARED for Shared
bool Player::_MayCarriedBagPlaceHold(ItemTemplate const* bag, uint8 inventory, std::string* reason) const
{
    if (!bag || inventory >= MW_CARRIED_INVENTORY_COUNT)
        return true;
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(bag->World);
    if (!handler)
        return true;
    uint8 const inventoryWorld = inventory == MW_CARRIED_INVENTORY_SHARED ? uint8(MW_INVENTORY_WORLD_SHARED) : m_mwInventories[inventory].world;
    return handler->MayCarriedBagPlaceHold(this, bag, inventory, inventoryWorld, reason);
}

bool Player::_MayBagLeaveCarriedBagPlace(Item const* bag, uint8 inventory, std::string* reason) const
{
    ItemTemplate const* proto = bag ? bag->GetTemplate() : nullptr;
    if (!proto || inventory >= MW_CARRIED_INVENTORY_COUNT)
        return true;
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(proto->World);
    if (!handler)
        return true;
    uint8 const inventoryWorld = inventory == MW_CARRIED_INVENTORY_SHARED ? uint8(MW_INVENTORY_WORLD_SHARED) : m_mwInventories[inventory].world;
    return handler->MayBagLeaveCarriedBagPlace(this, bag, inventory, inventoryWorld, reason);
}

bool Player::_GetCarriedInventoryOfPos(uint8 bag, uint8 slot, uint8& inventory) const
{
    int8 bagPlace = -1;
    if (GetCarriedAddressInfo(bag, inventory, bagPlace))
        return true;
    if ((bag == INVENTORY_SLOT_BAG_0 && slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_ITEM_END) || (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END))
    {
        inventory = m_mwSelectedInventory;
        return true;
    }
    return false;
}

bool Player::_IsCarriedAddressPlaceReserved(uint8 bag, uint8 slot) const
{
    uint8 inventory = 0;
    int8 bagPlace = -1;
    if (!GetCarriedAddressInfo(bag, inventory, bagPlace) || m_mwInventories[inventory].reserved.empty())
        return false;
    if (bagPlace < 0)
        return IsCarriedPlaceReserved(inventory, 0, uint8(INVENTORY_SLOT_ITEM_START + slot));
    Bag* held = m_mwInventories[inventory].heldBags[bagPlace];
    return held && IsCarriedPlaceReserved(inventory, held->GetGUID().GetCounter(), slot);
}

InventoryResult Player::_CanStoreItemInInventory(uint8 inventory, ItemPosCountVec& dest, ItemTemplate const* proto, uint32& count, Item* pItem) const
{
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[inventory].loaded || !proto || count == 0)
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
    if (pItem && pItem->IsNotEmptyBag())
        return EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS;

    bool const selected = inventory == m_mwSelectedInventory;
    // The four bag places (stock 19 to 22, or the held bag addresses) and the backpack (stock 23 to 38, or the holder)
    uint8 bagAddress[MW_CARRIED_BAG_PLACES];
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        bagAddress[n] = selected ? uint8(INVENTORY_SLOT_BAG_START + n) : GetCarriedBagAddress(inventory, n);
    uint8 const holderAddress = GetCarriedHolderAddress(inventory);
    if (!selected && !m_mwInventories[inventory].holder)
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
    auto backpack = [&](bool merge)
    {
        if (selected)
            CanStoreItem_InInventorySlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, dest, proto, count, merge, pItem, NULL_BAG, NULL_SLOT);
        else
            CanStoreItem_InBag(holderAddress, dest, proto, count, merge, true, pItem, NULL_BAG, NULL_SLOT);
    };
    auto bags = [&](bool merge, bool nonSpecialized)
    {
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && count > 0; ++n)
            CanStoreItem_InBag(bagAddress[n], dest, proto, count, merge, nonSpecialized, pItem, NULL_BAG, NULL_SLOT);
    };

    // Its stacks
    if (proto->Stackable != 1)
    {
        backpack(true);
        if (count > 0 && proto->BagFamily)
            bags(true, false);
        if (count > 0)
            bags(true, true);
    }
    // Its special bags, its backpack, its plain bags
    if (count > 0 && proto->BagFamily)
        bags(false, false);
    if (count > 0)
        backpack(false);
    if (count > 0)
        bags(false, true);
    return count == 0 ? EQUIP_ERR_OK : EQUIP_ERR_INVENTORY_FULL;
}

void Player::_CanStoreItemInOverflow(ItemPosCountVec& dest, ItemTemplate const* proto, uint32& count, Item* pItem) const
{
    if (count == 0 || !proto)
        return;
    uint8 const overflow = _GetCarriedOverflowMask(proto);
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT && count > 0; ++i)
        if (overflow & (1u << i))
            _CanStoreItemInInventory(i, dest, proto, count, pItem);
}

void Player::_SendCarriedOverflowLines(ItemTemplate const* proto, uint32 const (&counts)[MW_CARRIED_INVENTORY_COUNT])
{
    if (!proto)
        return;
    uint8 const selected = m_mwSelectedInventory;
    // The two texts of section 6.3: the selected inventory was full, or the world rule kept the item out of it
    bool const selectedMayHold = _MaySelectedInventoryHold(proto);
    std::string const link = Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0:0|h[{}]|h|r", ItemQualityColors[proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0],
        proto->ItemId, proto->Name1);
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        if (!counts[i] || i == selected)
            continue;
        std::string const what = counts[i] > 1 ? Acore::StringFormat("{} x{}", link, counts[i]) : link;
        std::string text;
        if (selectedMayHold)
            text = Acore::StringFormat("Your {} bags are full: {} went to your {} bags.", GetCarriedInventoryDisplayName(selected, true), what, GetCarriedInventoryDisplayName(i, true));
        else if (selected == MW_CARRIED_INVENTORY_SHARED)
            // C4 step A: the item's world kept it out of the Shared bags (the borrowed slots never overflow); Shared has no world of its own to name
            text = Acore::StringFormat("{} went to your {} bags. {}", what, GetCarriedInventoryDisplayName(i, true), CarriedWorldItemStaysLine(proto));
        else
            text = Acore::StringFormat("{} went to your {} bags (your {} bags hold only {} items).", what, GetCarriedInventoryDisplayName(i, true),
                GetCarriedInventoryDisplayName(selected, true), MWWorlds::GetWorldName(m_mwInventories[selected].world));
        _SendCarriedChatLine(text);
        LOG_INFO("server.mwclass", "Player::StoreItem: player {} ({}): {} x{} (entry {}) went to the {} inventory ({}), not the selected {} ({})", GetName(), GetGUID().GetCounter(),
            proto->Name1, counts[i], proto->ItemId, CarriedInventoryNames[i], GetCarriedInventoryDisplayName(i), CarriedInventoryNames[selected],
            selectedMayHold ? "it was full" : (selected == MW_CARRIED_INVENTORY_SHARED ? "the item's world (CanInventoryHoldWorldItem)" : "its world rule"));
    }
}

void Player::_AppendCarriedPlaceRow(CharacterDatabaseTransaction trans, uint8 bag, uint8 slot, ObjectGuid::LowType itemGuid) const
{
    uint8 inventory = 0;
    int8 bagPlace = -1;
    ObjectGuid::LowType bagGuid = 0;
    uint8 homeSlot = slot;
    if (GetCarriedAddressInfo(bag, inventory, bagPlace))
    {
        if (bagPlace < 0)
            homeSlot = uint8(INVENTORY_SLOT_ITEM_START + slot);
        else if (Bag* held = m_mwInventories[inventory].heldBags[bagPlace])
            bagGuid = held->GetGUID().GetCounter();
    }
    else
    {
        // A stock place: the selected inventory's
        inventory = m_mwSelectedInventory;
        if (bag != INVENTORY_SLOT_BAG_0)
            if (Bag* stockBag = GetBagByPos(bag))
                bagGuid = stockBag->GetGUID().GetCounter();
    }
    CharacterDatabasePreparedStatement* stmt = nullptr;
    if (inventory == MW_CARRIED_INVENTORY_SHARED)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_INVENTORY_ITEM);
        stmt->SetData(0, GetGUID().GetCounter());
        stmt->SetData(1, bagGuid);
        stmt->SetData(2, homeSlot);
        stmt->SetData(3, itemGuid);
    }
    else
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CARRIED_ITEM);
        stmt->SetData(0, GetGUID().GetCounter());
        stmt->SetData(1, m_mwInventories[inventory].world);
        stmt->SetData(2, m_mwInventories[inventory].key);
        stmt->SetData(3, bagGuid);
        stmt->SetData(4, homeSlot);
        stmt->SetData(5, itemGuid);
    }
    trans->Append(stmt);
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
            // Chunk 9.3: a class inventory in the stock slots is written under the class it was loaded for, so it must be loaded (never rows under (0, 0)); Shared is
            // always written (also before the login made its holder, as at a character's creation)
            return (selected == MW_CARRIED_INVENTORY_SHARED || m_mwInventories[selected].loaded) ? MW_CARRIED_ROW_CARRIED : MW_CARRIED_ROW_BROKEN;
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
        return (selected == MW_CARRIED_INVENTORY_SHARED || m_mwInventories[selected].loaded) ? MW_CARRIED_ROW_CARRIED : MW_CARRIED_ROW_BROKEN;     // chunk 9.3, as above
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

    // Which classes have an inventory loaded: the class in each slot (a class set not loaded, as at a character's creation: none).  Stage 10 chunk
    // 10.1: not a class whose handler says it uses none (a Ragnarok class: its rows, if any, are left as a class in no slot's are)
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        MWCarriedInventory& inventory = m_mwInventories[n + 1];
        MWActiveClass const& slotClass = m_mwClassSet.slots[n];
        inventory.loaded = HasClassSlotInventory(n);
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
    // T173: the conjured bags the 15-minute rule removed (with the inventory each was in), and their contents, mailed after the loop in this transaction
    MWExpiredConjuredBagMap expiredConjuredBags;
    std::map<ObjectGuid::LowType, uint8> expiredBagInventory;
    std::map<ObjectGuid::LowType, std::vector<Item*>> expiredBagContents;
    std::set<ObjectGuid::LowType> loadedHere;
    std::vector<Item*> stateChanged;
    uint32 loaded = 0;
    uint32 storedRows = 0;
    uint32 leftRows = 0;
    uint32 goneRows = 0;

    bool const wasQueueBlocked = m_itemUpdateQueueBlocked;
    m_itemUpdateQueueBlocked = true;
    ++m_mwCarriedStoreQuiet;        // chunk 9.2b: a load is not an item obtained (no overflow line of section 6.3)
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

        Item* item = _LoadItem(trans, zoneId, timeDiff, fields, &expiredConjuredBags);
        if (!item)
        {
            // The stock rules of a carried item (conjured and expired, limited to another zone, a holiday over, a broken row): _LoadItem deleted it and
            // Item::DeleteFromInventoryDB its rows, as for the Shared inventory
            if (expiredConjuredBags.count(itemGuid))
                expiredBagInventory[itemGuid] = uint8(inventory);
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
                    // Chunk 9.3: a held bag's duration runs as a bag's in a stock bag place does (its expiry: DestroyHeldCarriedBagOnExpiry); it stays in
                    // the list through every exchange, and leaves it when the bag is destroyed or unloaded
                    AddItemDurations(item);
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

        stateChanged.erase(std::remove(stateChanged.begin(), stateChanged.end(), item), stateChanged.end());
        if (bagGuid && expiredConjuredBags.count(bagGuid))
        {
            // T173: its bag was conjured and has expired: its row deleted in the transaction that writes its mail, one that names the bag
            item->DeleteFromInventoryDB(trans);
            expiredBagContents[bagGuid].push_back(item);
            continue;
        }
        LOG_ERROR("entities.player", "Player::_LoadCarriedInventories: player {} ({}) has item {} (entry {}) in the inventory of class ({}, {}) at {} which can't be placed ({}). "
            "Item will be sent by mail.", GetName(), lowGuid, itemGuid, itemEntry, uint32(world), key, DescribeCarriedPlace(bagGuid, slot), refusal);
        item->DeleteFromInventoryDB(trans);         // its row, in the transaction that writes the mail
        problematicItems.push_back(item);
    } while (result->NextRow());
    // A held bag was marked changed by each store into it (Player::_StoreItem marks the bag; the queue was blocked): it is as loaded
    for (auto const& bagEntry : bagMap)
        if (std::find(stateChanged.begin(), stateChanged.end(), bagEntry.second.second) == stateChanged.end())
            bagEntry.second.second->SetState(ITEM_UNCHANGED, this);
    m_itemUpdateQueueBlocked = wasQueueBlocked;
    --m_mwCarriedStoreQuiet;

    // A cleared refund or trade-back state is written at the next save
    for (Item* item : stateChanged)
        item->SetState(ITEM_CHANGED, this);

    // T173: an expired conjured bag's contents, in mails that name it and the class whose bags it was in
    for (auto const& contents : expiredBagContents)
    {
        auto inventoryItr = expiredBagInventory.find(contents.first);
        std::string const where = inventoryItr != expiredBagInventory.end() ? "your " + GetCarriedInventoryDisplayName(inventoryItr->second) + " bags" : std::string("your bags");
        _MailExpiredConjuredBagContents(trans, contents.first, expiredConjuredBags[contents.first].entry, where, contents.second);
    }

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
        draft.SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED, 0, MW_KEPT_MAIL_LIFE_DAYS); // MergedWorlds T1369: ten years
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

// T173 (research 16 section 2; Player.h): the stock 15-minute rule still deletes a conjured bag at a login (_LoadItem), and the loaders put what it held
// here instead of into the item error mail (ten years since T1369).  The items are loaded, out of every place, their rows deleted in trans;
// the mails go in that same transaction, so a crash before its commit leaves everything as it was and the next login does it again
void Player::_MailExpiredConjuredBagContents(CharacterDatabaseTransaction trans, ObjectGuid::LowType bagGuid, uint32 bagEntry, std::string const& where, std::vector<Item*> const& items)
{
    if (items.empty())
        return;     // an empty bag: nothing lost, and stock says nothing

    // The mail does not expire (the owner, 2026-12-05: "Never expire", for the no-room mail; the same here): the mail system has no "never", so ten years
    // MW-DEV 18.27 1B: a kept mail by IsMWKeptMail (Mail.h), which this life, the GM stationery, MAIL_CHECK_MASK_COPIED and the self-sender make; keep them in step
    uint32 const lifeDays = 3650;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(bagEntry);
    std::string const bagName = proto ? proto->Name1 : Acore::StringFormat("bag {}", bagEntry);
    uint32 const mails = uint32((items.size() + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS);
    std::string const body = Acore::StringFormat("Your {} was conjured, and conjured items vanish when you are logged out for more than 15 minutes. It was in {}; what it held "
        "is enclosed.$B$BThis mail does not expire.", bagName, where);
    // The guids for the log first: a mailed item belongs to the mail
    std::string guids;
    for (Item* item : items)
        guids += Acore::StringFormat("{}{}", guids.empty() ? "" : " ", item->GetGUID().GetCounter());

    std::size_t next = 0;
    for (uint32 mail = 1; mail <= mails; ++mail)
    {
        MailDraft draft(mails > 1 ? Acore::StringFormat("{} vanished ({} of {})", bagName, mail, mails) : Acore::StringFormat("{} vanished", bagName), body);
        for (uint8 i = 0; i < MAX_MAIL_ITEMS && next < items.size(); ++i)
            draft.AddItem(items[next++]);
        draft.SendMailTo(trans, MailReceiver(this, GetGUID().GetCounter()), MailSender(MAIL_CREATURE, 34337 /* The Postmaster */), MAIL_CHECK_MASK_NONE, 0, lifeDays);
    }

    std::string const link = proto ? Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0:0|h[{}]|h|r", ItemQualityColors[proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0],
        proto->ItemId, proto->Name1) : bagName;
    _SendCarriedChatLine(items.size() == 1
        ? Acore::StringFormat("Your {} vanished (conjured items do not last 15 minutes logged out): the item in it was sent to your mailbox.", link)
        : Acore::StringFormat("Your {} vanished (conjured items do not last 15 minutes logged out): the {} items in it were sent to your mailbox.", link, items.size()));
    LOG_INFO("server.mwclass", "Player::_MailExpiredConjuredBagContents: player {} ({}): conjured bag {} (entry {}) in {} expired; its {} items mailed in {} mail(s): {}", GetName(),
        GetGUID().GetCounter(), bagGuid, bagEntry, where, items.size(), mails, guids);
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

    // Chunk 9.3 (research 13 section 7.1 step 1): the switch selected Shared before its save, so a class inventory is never selected here.  Should one
    // be, it goes back to its holder first, so that what is unloaded is its own objects and never the stock slots
    if (m_mwSelectedInventory != MW_CARRIED_INVENTORY_SHARED)
    {
        LOG_ERROR("entities.player", "Player::_UnloadCarriedInventories: player {} ({}): inventory {} is selected at a switch's reload; Shared is selected first",
            GetName(), GetGUID().GetCounter(), uint32(m_mwSelectedInventory));
        _ExchangeCarriedInventory(MW_CARRIED_INVENTORY_SHARED, true, "the unload of a switch's reload");
    }
    for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory& inventory = m_mwInventories[i];
        if (i == m_mwSelectedInventory)
        {
            // The exchange above did not run (logged there): this inventory's objects are in the stock slots and stay; nothing of it is dropped
            LOG_ERROR("entities.player", "Player::_UnloadCarriedInventories: player {} ({}): inventory {} is still selected; it is left loaded", GetName(), GetGUID().GetCounter(), i);
            continue;
        }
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
            // Chunk 9.3: a held bag can be in the lists that hold item pointers (its duration, a temporary enchantment it had in a stock bag place before an
            // exchange held it, a trade-back window): out of them before it is deleted, as RemoveItem takes an item out of them
            RemoveEnchantmentDurations(bag);
            RemoveItemDurations(bag);
            RemoveTradeableItem(bag);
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
        bool const wantLoaded = HasClassSlotInventory(i - 1);      // stage 10 chunk 10.1: a class that uses none is as an empty slot
        if (inventory.loaded == wantLoaded && (!wantLoaded || (inventory.world == slotClass.cls.world && inventory.key == slotClass.key)))
            continue;
        // Chunk 9.3: a selected inventory's objects are in the stock slots, where the test below does not look.  Shared is selected first (no refusal
        // test: the class has left its slot), so its objects are in its holder and held bags and stay under the class they were loaded for
        if (i == m_mwSelectedInventory && !_ExchangeCarriedInventory(MW_CARRIED_INVENTORY_SHARED, IsInWorld(), "a class slot changed outside a class switch"))
        {
            LOG_ERROR("entities.player", "Player::_SyncCarriedInventoryClasses: player {} ({}): class slot {} changed outside a class switch while its inventory {} is selected, "
                "and Shared could not be selected; it stays loaded for class ({}, {})", GetName(), GetGUID().GetCounter(), uint32(i - 1), uint32(i), uint32(inventory.world), inventory.key);
            continue;
        }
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
    // Chunk 9.2b (research 13 section 4.5, D311): frozen while a game module has its own set in the stock carried slots
    char const* borrowedBy = nullptr;
    if (AreCarriedSlotsBorrowed(&borrowedBy))
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, Acore::StringFormat("the inventories are frozen: {}", borrowedBy));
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
    // Chunk W2a (W2.6, D586): a held bag leaving its bag place asks the bag's world (the only bag at a bag place this move takes: a stock bag place is
    // refused above); refused with the handler's line to the player
    if (fromHeldBag)
    {
        std::string reason;
        if (!_MayBagLeaveCarriedBagPlace(item, fromInventory, &reason))
        {
            if (!reason.empty())
                _SendCarriedChatLine(reason);
            return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, Acore::StringFormat("the bag's world keeps it in bag place {} of the {} inventory{}{}", uint32(fromBagPlace),
                CarriedInventoryNames[fromInventory], reason.empty() ? "" : ": ", reason));
        }
    }
    if (item->IsNotEmptyBag())
        return refuse(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, "a bag with items in it: empty the bag first (D317)");
    // Chunk 9.2a (T139 b): nor a bag that holds a reserved place (a row the loader left inside it would lose its bag)
    if (item->IsBag())
        for (auto const& entry : m_mwInventories[fromInventory].reserved)
            if (entry.first.first == item->GetGUID().GetCounter())
                return refuse(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, Acore::StringFormat("the bag holds a reserved place (the row of item {} left by the loader)", entry.second.first));
    ItemTemplate const* proto = item->GetTemplate();
    if (item->IsBag() && item->GetUInt32Value(ITEM_FIELD_DURATION))
        return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "a bag with a duration (it keeps its inventory: its timer would be counted twice by the stock store)");

    // The world rule (section 5.1, C6), with its chat line to the player (section 5.2)
    if (!CanInventoryHoldItem(toInventory, proto))
    {
        SendCarriedWorldRuleRefusal(toInventory, proto);
        return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, CarriedWorldRuleReason(proto, toInventory, m_mwInventories[toInventory].world));
    }

    // Where it goes
    bool const toSelected = toInventory == m_mwSelectedInventory;
    MWCarriedInventory& target = m_mwInventories[toInventory];
    ItemPosCountVec destVector;
    int8 destBagPlace = -1;
    if (intoBagPlace < MW_CARRIED_BAG_PLACES)
    {
        // The GM tool's bag place: the first free place of that bag (a place holding a reserved row is never free)
        Bag* bag = toSelected ? (m_items[INVENTORY_SLOT_BAG_START + intoBagPlace] ? m_items[INVENTORY_SLOT_BAG_START + intoBagPlace]->ToBag() : nullptr) : target.heldBags[intoBagPlace];
        if (!bag)
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, Acore::StringFormat("the {} inventory has no bag at bag place {}", CarriedInventoryNames[toInventory], uint32(intoBagPlace)));
        if (item->IsBag())
            return refuse(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG, "a bag does not go into a bag");
        if (bag->GetTemplate() && ItemCanGoIntoBag(proto, bag->GetTemplate()))
        {
            for (uint32 j = 0; j < bag->GetBagSize() && destVector.empty(); ++j)
            {
                // Chunk 9.3: a selected class inventory's stock bag may hold a reserved place too (_IsSelectedStockPlaceReserved)
                bool const reserved = toSelected ? _IsSelectedStockPlaceReserved(bag->GetBagAddress(), uint8(j)) : IsCarriedPlaceReserved(toInventory, bag->GetGUID().GetCounter(), uint8(j));
                if (!bag->GetItemByPos(uint8(j)) && !reserved)
                    destVector.push_back(ItemPosCount(uint16((uint16(bag->GetBagAddress()) << 8) | j), item->GetCount()));
            }
        }
        if (destVector.empty())
            return refuse(EQUIP_ERR_BAG_FULL, Acore::StringFormat("the bag at bag place {} has no free place the item may go into", uint32(intoBagPlace)));
    }
    else
    {
        // An empty bag goes to a free bag place of a held inventory (a held bag is held by hand: it is in no player slot).  Chunk W2a (W2.6, D586; design
        // check S4 c): a place the bag's world refuses (MayCarriedBagPlaceHold) is skipped, as a taken one is, and the bag then goes by the item search
        // below; no line for a skip (the bag still moves)
        if (item->IsBag() && !toSelected)
        {
            bool askedBagWorld = false;
            bool bagWorldAllows = true;
            std::string bagWorldReason;
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && destBagPlace < 0; ++n)
            {
                if (target.heldBags[n] || IsCarriedPlaceReserved(toInventory, 0, uint8(INVENTORY_SLOT_BAG_START + n)))
                    continue;
                if (!askedBagWorld)
                {
                    askedBagWorld = true;
                    bagWorldAllows = _MayCarriedBagPlaceHold(proto, toInventory, &bagWorldReason);
                    if (!bagWorldAllows)
                        LOG_DEBUG("server.mwclass", "Player::MoveItemToCarriedInventory: player {} ({}): bag {} (entry {}) skips the free bag places of the {} inventory: its "
                            "world's handler refuses them ({})", GetName(), GetGUID().GetCounter(), item->GetGUID().GetCounter(), item->GetEntry(),
                            CarriedInventoryNames[toInventory], bagWorldReason);
                }
                if (bagWorldAllows)
                    destBagPlace = int8(n);
            }
        }
        if (destBagPlace < 0)
        {
            // Chunk 9.2b: the target inventory's own search, stacks first (section 6.1's inner order); the whole stack or nothing
            uint32 count = item->GetCount();
            _CanStoreItemInInventory(toInventory, destVector, proto, count, item);
            if (count > 0)
                return refuse(EQUIP_ERR_INVENTORY_FULL, Acore::StringFormat("the {} inventory has no room for the whole stack ({} of {} would not fit)", CarriedInventoryNames[toInventory],
                    count, item->GetCount()));
        }
    }

    // Out of its place, into the new one.  The stock calls (as Player::SwapItem moves an item): RemoveItem, then StoreItem, which marks it changed and
    // queues it (or, merged whole into a stack, marks it removed); a bag in a bag place of a held inventory is held by hand.  The next save writes the row
    // in the table of the inventory it is in now and deletes its rows in every other item table, in one transaction
    ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
    uint32 const itemEntry = item->GetEntry();
    if (fromHeldBag)
        _UnholdCarriedBag(fromInventory, fromBagPlace, true);
    else
        RemoveItem(item->GetBagSlot(), item->GetSlot(), true);

    if (!toSelected)
    {
        // The refund and trade-back state ends when an item leaves the selected inventory (the class containers' D245; the loader ends it too)
        if (item->IsRefundable())
            item->SetNotRefundable(this);
        if (item->IsBOPTradable())
            item->ClearSoulboundTradeable(this);
        LearnBoundAppearance(item);                         // MW-DEV 66c (research 20 D801): the refund and loot-trade windows ended with the item kept
    }

    std::string where;
    if (destBagPlace >= 0)
    {
        // A bag place binds a bag that binds when equipped, as a stock bag place does (Player::_StoreItem)
        if (proto->Bonding == BIND_WHEN_EQUIPPED)
            item->SetBinding(true);
        _HoldCarriedBag(toInventory, uint8(destBagPlace), item->ToBag(), true);
        item->SetState(ITEM_CHANGED, this);
        where = Acore::StringFormat("bag place {}", int32(destBagPlace));
    }
    else
    {
        for (ItemPosCount const& pos : destVector)
            where += Acore::StringFormat("{}bag {} slot {} x{}", where.empty() ? "" : ", ", uint32(pos.pos >> 8), uint32(pos.pos & 255), pos.count);
        ++m_mwCarriedStoreQuiet;        // a move is not an item obtained: no line of section 6.3
        Item* stored = StoreItem(destVector, item, true);
        --m_mwCarriedStoreQuiet;
        if (!stored)
        {
            // Cannot happen (the places were found by the search): the item is out of every place
            LOG_ERROR("entities.player", "Player::MoveItemToCarriedInventory: player {} ({}): item {} could not be stored at {}", GetName(), GetGUID().GetCounter(), itemGuid, where);
            return refuse(EQUIP_ERR_CANT_DO_RIGHT_NOW, "the store failed (see the error log)");
        }
    }

    LOG_INFO("server.mwclass", "Player::MoveItemToCarriedInventory: player {} ({}): item {} (entry {}) from the {} inventory to the {} inventory at {}", GetName(), GetGUID().GetCounter(),
        itemGuid, itemEntry, CarriedInventoryNames[fromInventory], CarriedInventoryNames[toInventory], where);
    return EQUIP_ERR_OK;
}

// T172 (research 16 section 1; Player.h): the bulk move, the one-item move in a loop.  The loop only chooses what to pass it: every rule of a move stays
// in MoveItemToCarriedInventory, and nothing is written here (the next save writes every moved item in its one transaction, as for a single move)
bool Player::MoveWorldItemsToCarriedInventory(uint8 toInventory, uint8 expectedWorld, MWCarriedMoveAllCounts& counts, std::string* refusal)
{
    // Refused as a whole with nothing changed: one chat line to the player, the reason to the caller, and the inventories' message again (it ends any
    // wait on the client and carries the frozen bit)
    auto refuse = [&](std::string const& line, std::string const& why)
    {
        if (refusal)
            *refusal = why;
        _SendCarriedChatLine(line);
        LOG_INFO("server.mwclass", "Player::MoveWorldItemsToCarriedInventory: player {} ({}) asked to move the Shared items of world {} to inventory {}: nothing moved: {}",
            GetName(), GetGUID().GetCounter(), uint32(expectedWorld), uint32(toInventory), why);
        SendCarriedInventories();
        return false;
    };

    if (toInventory == MW_CARRIED_INVENTORY_SHARED || toInventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[toInventory].loaded)
        return refuse("You have no class in that slot, so it has no bags.", Acore::StringFormat("inventory {} is not a loaded class inventory (1 to 3)", uint32(toInventory)));
    MWCarriedInventory const& target = m_mwInventories[toInventory];
    // The client's popup named the class it showed; a class switch since then must not move the items into another class's bags
    if (target.world != expectedWorld)
        return refuse("Your classes changed; nothing was moved.", Acore::StringFormat("inventory {} is of world {} now, the request was for world {}", uint32(toInventory),
            uint32(target.world), uint32(expectedWorld)));
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLogout() || GetSession()->PlayerLoading())
        return refuse("You cannot change your bags right now.", "the character is leaving or entering the world");
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("You cannot change your bags while your classes are being changed.", "a class switch is waiting or running");
    // The same test as the frozen bit of SMSG_MW_INVENTORY, so the server's answer matches what the client was told
    if (GetTradeData())
        return refuse("You cannot move items between your bags while trading.", "a trade is open");
    char const* borrowedBy = nullptr;
    if (AreCarriedSlotsBorrowed(&borrowedBy))
        return refuse("You cannot move items between your bags while another world's set is in them.", Acore::StringFormat("the inventories are frozen: {}", borrowedBy));
    uint32 const now = getMSTime();
    if (m_mwCarriedMoveAllAtMS && getMSTimeDiff(m_mwCarriedMoveAllAtMS, now) < IN_MILLISECONDS)
        return refuse("You moved your items a moment ago.", "the last bulk move was less than a second ago");
    m_mwCarriedMoveAllAtMS = now ? now : 1;

    // The candidates by guid, in the walk's order (the backpack's places, then each bag place's bag and its contents).  Pointers are not kept across the
    // moves: a stack merged whole into the target is deleted (never a candidate: merges go into the target inventory, which is not walked)
    std::vector<std::pair<Item*, uint8>> walk;
    _GetCarriedItemsInOrder(uint8(1u << MW_CARRIED_INVENTORY_SHARED), walk);
    std::vector<ObjectGuid> candidates;
    for (auto const& entry : walk)
    {
        Item* item = entry.first;
        // Only the target's world (the move would refuse the rest with a chat line each)
        if (!CanInventoryHoldItem(toInventory, item->GetTemplate()))
            continue;
        if (item->IsBag())
        {
            // A bag in a bag place is the inventory's shape and is not counted; a loose (so empty) bag stays too: the move would put it into a bag
            // place of the target and bind it (D460)
            bool const inBagPlace = IsHeldCarriedBag(item) || (!item->GetContainer() && item->GetSlot() >= INVENTORY_SLOT_BAG_START && item->GetSlot() < INVENTORY_SLOT_BAG_END);
            if (!inBagPlace)
                counts.looseBags.push_back(item->GetGUID().GetCounter());
            continue;
        }
        // The move into a class inventory that is not selected ends the refund and the trade-back state at once (the refund row is deleted then)
        if (item->IsRefundable() || item->IsBOPTradable())
        {
            counts.refundable.push_back(item->GetGUID().GetCounter());
            continue;
        }
        candidates.push_back(item->GetGUID());
    }

    for (ObjectGuid const& guid : candidates)
    {
        Item* item = GetItemByGuid(guid);
        if (!item)
        {
            counts.inUse.push_back(guid.GetCounter());      // cannot happen (nothing but the moves ran since the walk)
            continue;
        }
        std::string why;
        InventoryResult const result = MoveItemToCarriedInventory(item, toInventory, MW_CARRIED_BAG_PLACES, &why);
        item = nullptr;     // never touched again: merged whole into a stack, it is deleted
        if (result == EQUIP_ERR_OK)
            counts.moved.push_back(guid.GetCounter());
        else if (result == EQUIP_ERR_INVENTORY_FULL)
            counts.noRoom.push_back(guid.GetCounter());
        else
            counts.inUse.push_back(guid.GetCounter());
    }

    // The answer: one chat line
    std::string const worldName = MWWorlds::GetWorldName(target.world);
    auto items = [](std::size_t n) { return n == 1 ? "item" : "items"; };
    std::string line;
    if (candidates.empty())
        line = Acore::StringFormat("Your Shared bags hold no {} items to move.", worldName);
    else
        line = Acore::StringFormat("Moved {} {} {} from your Shared bags to your {} bags.", counts.moved.size(), worldName, items(counts.moved.size()),
            GetCarriedInventoryDisplayName(toInventory));
    if (!counts.noRoom.empty())
        line += Acore::StringFormat(" {} stayed: no room.", counts.noRoom.size());
    if (!counts.inUse.empty())
        line += Acore::StringFormat(" {} stayed: in use.", counts.inUse.size());
    if (!counts.refundable.empty())
        line += Acore::StringFormat(" {} stayed: {} can still be refunded or traded.", counts.refundable.size(), counts.refundable.size() == 1 ? "it" : "they");
    if (!counts.looseBags.empty())
        line += Acore::StringFormat(" {} empty {} stayed: move a bag by hand.", counts.looseBags.size(), counts.looseBags.size() == 1 ? "bag" : "bags");
    _SendCarriedChatLine(line);
    SendCarriedInventories();
    LOG_INFO("server.mwclass", "Player::MoveWorldItemsToCarriedInventory: player {} ({}): the Shared items of {} to inventory {} ({}): {} candidates, {} moved, stayed: {} no room, "
        "{} in use, {} refundable or tradeable, {} loose bags (written at the next save)", GetName(), GetGUID().GetCounter(), worldName, uint32(toInventory),
        GetCarriedInventoryDisplayName(toInventory), candidates.size(), counts.moved.size(), counts.noRoom.size(), counts.inUse.size(), counts.refundable.size(),
        counts.looseBags.size());
    if (refusal)
        refusal->clear();
    return true;
}

// Chunk 9.7 (research 13 section 7.4; Player.h): an item of any loaded carried inventory out of it, for a caller that mails it in its own transaction
Item* Player::TakeCarriedItem(Item* item, CharacterDatabaseTransaction trans)
{
    if (!item || item->IsNotEmptyBag() || IsClassSwitchPending() || IsProfileSwapReloading())
        return nullptr;

    uint8 inventory = 0;
    uint8 bagPlace = 0;
    if (IsHeldCarriedBag(item, &inventory, &bagPlace))
    {
        // A held bag is in no player slot and no container, and its own slot 19 + n names the SELECTED inventory's bag place n, so it is never taken by
        // its position: what MoveItemFromInventory and RemoveItem do for an item in a slot, here by hand (as _DestroyHeldCarriedBag does for a destroy).
        // It has no equip effects to take off (they went when its inventory left the stock slots).  Counted while it is still held, as
        // MoveItemFromInventory counts an item still in its place
        uint8 const address = GetCarriedBagAddress(inventory, bagPlace);
        ItemRemovedQuestCheck(item->GetEntry(), item->GetCount());
        RemoveEnchantmentDurations(item);
        RemoveItemDurations(item);
        RemoveTradeableItem(item);
        ApplyItemObtainSpells(item, false);
        _UnholdCarriedBag(inventory, bagPlace, true);
        item->SetNotRefundable(this, false);
        item->RemoveFromUpdateQueueOf(this);       // never left in the save queue: _SaveInventory would find no place for it
        if (item->IsInWorld())
        {
            item->RemoveFromWorld();
            item->DestroyForPlayer(this);
        }
        sScriptMgr->OnPlayerAfterMoveItemFromInventory(this, item, address, NULL_SLOT, true);
    }
    else
    {
        ObjectGuid::LowType bagGuid = 0;
        uint8 slot = 0;
        if (_GetCarriedInventoryDBPosition(item, inventory, bagGuid, slot) != MW_CARRIED_ROW_CARRIED)
            return nullptr;
        // The stock take: a stock place of the selected inventory, or a holder place or a place in a held bag by its address (GetBagByPos resolves both)
        uint8 const bag = item->GetBagSlot();
        uint8 const place = item->GetSlot();
        if (GetItemByPos(bag, place) != item)
            return nullptr;
        MoveItemFromInventory(bag, place, true);
    }
    item->DeleteFromInventoryDB(trans);
    return item;
}

// Chunk 9.7 (research 13 section 7.4 step 1; Player.h): items of one inventory into empty places of that same inventory, all or nothing
bool Player::MoveCarriedItemsWithinInventory(std::vector<Item*> const& items, std::function<bool(Item const* bag)> const& mayEnterBag, std::string* refusal,
    std::string* where)
{
    auto refuse = [refusal](std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return false;
    };
    if (items.empty())
        return true;
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("a class switch is under way");
    char const* borrowedBy = nullptr;
    if (AreCarriedSlotsBorrowed(&borrowedBy))
        return refuse(Acore::StringFormat("the inventories are frozen: {}", borrowedBy));

    // Every item: at a carried place that is no bag place, all of one inventory, free to move; the bags they are in are never a target
    uint8 inventory = MW_CARRIED_INVENTORY_COUNT;
    std::set<Item const*> sourceBags;
    std::set<Item const*> seen;
    for (Item* item : items)
    {
        if (!item || !seen.insert(item).second)
            return refuse("no item, or one item twice");
        uint8 itemInventory = 0;
        ObjectGuid::LowType bagGuid = 0;
        uint8 slot = 0;
        if (IsHeldCarriedBag(item) || _GetCarriedInventoryDBPosition(item, itemInventory, bagGuid, slot) != MW_CARRIED_ROW_CARRIED)
            return refuse(Acore::StringFormat("item {} is not at a carried place", item->GetGUID().GetCounter()));
        if (!bagGuid && slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END)
            return refuse(Acore::StringFormat("item {} is a bag in a bag place", item->GetGUID().GetCounter()));
        if (item->IsNotEmptyBag())
            return refuse(Acore::StringFormat("item {} is a bag with items in it", item->GetGUID().GetCounter()));
        if (inventory == MW_CARRIED_INVENTORY_COUNT)
            inventory = itemInventory;
        else if (inventory != itemInventory)
            return refuse("the items are in two inventories");
        if (_CanTakeFromWorldEquipment(item) != EQUIP_ERR_OK)
            return refuse(Acore::StringFormat("item {} is being looted or traded", item->GetGUID().GetCounter()));
        for (uint8 i = CURRENT_FIRST_NON_MELEE_SPELL; i < CURRENT_MAX_SPELL; ++i)
            if (Spell* spell = GetCurrentSpell(CurrentSpellTypes(i)))
                if (spell->m_CastItem == item)
                    return refuse(Acore::StringFormat("a spell is being cast from item {}", item->GetGUID().GetCounter()));
        if (Bag* container = item->GetContainer())
            sourceBags.insert(container);
    }
    if (inventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[inventory].loaded)
        return refuse("the inventory is not loaded");
    bool const selected = inventory == m_mwSelectedInventory;

    // The places, in order: the backpack (the stock places of the selected inventory, else the holder), then each bag place's bag (never a bag an item
    // is in, nor one mayEnterBag refuses)
    std::vector<std::pair<uint8, uint8>> places;
    if (selected)
    {
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            places.emplace_back(uint8(INVENTORY_SLOT_BAG_0), slot);
    }
    else
    {
        Bag* holder = m_mwInventories[inventory].holder;
        if (!holder)
            return refuse("the inventory has no holder");
        for (uint32 j = 0; j < holder->GetBagSize(); ++j)
            places.emplace_back(GetCarriedHolderAddress(inventory), uint8(j));
    }
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
    {
        Item* bagItem = selected ? m_items[INVENTORY_SLOT_BAG_START + n] : m_mwInventories[inventory].heldBags[n];
        Bag* bag = bagItem ? bagItem->ToBag() : nullptr;
        if (!bag || sourceBags.count(bag) || (mayEnterBag && !mayEnterBag(bag)))
            continue;
        uint8 const address = selected ? uint8(INVENTORY_SLOT_BAG_START + n) : GetCarriedBagAddress(inventory, n);
        for (uint32 j = 0; j < bag->GetBagSize(); ++j)
            places.emplace_back(address, uint8(j));
    }

    // Each item its own EMPTY place, judged by CanStoreItem as a named place (the world rule of that inventory, the bag's family, a reserved place, the
    // unique count), the whole stack there; every place found before anything moves
    std::vector<ItemPosCountVec> dests(items.size());
    std::set<std::pair<uint8, uint8>> chosen;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        Item* item = items[i];
        for (std::pair<uint8, uint8> const& place : places)
        {
            if (chosen.count(place) || GetItemByPos(place.first, place.second))
                continue;
            ItemPosCountVec dest;
            if (CanStoreItem(place.first, place.second, dest, item, false) != EQUIP_ERR_OK)
                continue;
            if (dest.size() != 1 || dest[0].pos != uint16((uint16(place.first) << 8) | place.second) || dest[0].count != item->GetCount())
                continue;
            dests[i] = dest;
            chosen.insert(place);
            break;
        }
        if (dests[i].empty())
            return refuse(Acore::StringFormat("no empty place of the {} inventory may take item {} (entry {})", CarriedInventoryNames[inventory], item->GetGUID().GetCounter(),
                item->GetEntry()));
    }

    // The moves: the stock RemoveItem and StoreItem, as MoveItemToCarriedInventory moves an item (each place was empty: never a merge)
    std::string placesText;
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        Item* item = items[i];
        uint8 const fromBag = item->GetBagSlot();
        uint8 const fromSlot = item->GetSlot();
        RemoveItem(fromBag, fromSlot, true);
        ++m_mwCarriedStoreQuiet;        // a move is not an item obtained: no line of section 6.3
        Item* stored = StoreItem(dests[i], item, true);
        --m_mwCarriedStoreQuiet;
        if (stored != item)
            LOG_ERROR("entities.player", "Player::MoveCarriedItemsWithinInventory: player {} ({}): item {} was stored as {} at bag {} slot {}", GetName(), GetGUID().GetCounter(),
                item->GetGUID().GetCounter(), stored ? stored->GetGUID().GetCounter() : 0, uint32(dests[i][0].pos >> 8), uint32(dests[i][0].pos & 255));
        placesText += Acore::StringFormat("{}item {} (entry {}) bag {} slot {} to bag {} slot {}", placesText.empty() ? "" : ", ", item->GetGUID().GetCounter(), item->GetEntry(),
            uint32(fromBag), uint32(fromSlot), uint32(dests[i][0].pos >> 8), uint32(dests[i][0].pos & 255));
    }
    LOG_INFO("server.mwclass", "Player::MoveCarriedItemsWithinInventory: player {} ({}): in the {} inventory: {}", GetName(), GetGUID().GetCounter(), CarriedInventoryNames[inventory],
        placesText);
    if (where)
        *where = placesText;
    return true;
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

    // C5: active_inventory names Shared or a class slot that holds a class (stage 10 chunk 10.1: one with a class inventory).  Chunk 9.3: it is the
    // selected inventory, which is loaded
    uint8 const active = m_mwClassSet.activeInventory;
    if (active != MW_CARRIED_INVENTORY_SHARED && (active >= MW_CARRIED_INVENTORY_COUNT || !HasClassSlotInventory(active - 1)))
        breaches.push_back(Acore::StringFormat("C5: active_inventory {} names no class slot that holds a class with an inventory", uint32(active)));
    if (m_mwSelectedInventory != active)
        breaches.push_back(Acore::StringFormat("C5: inventory {} is selected but active_inventory is {}", uint32(m_mwSelectedInventory), uint32(active)));
    if (m_mwSelectedInventory >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[m_mwSelectedInventory].loaded)
    {
        breaches.push_back(Acore::StringFormat("C5: the selected inventory {} is not loaded", uint32(m_mwSelectedInventory)));
        return;
    }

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
        // Stage 10 chunk 10.1: a slot whose class uses no class inventory must have none loaded, as an empty slot
        bool const wantLoaded = HasClassSlotInventory(i - 1);
        if (inventory.loaded != wantLoaded)
            breaches.push_back(Acore::StringFormat("C3: inventory {} is {} while its class slot {}", uint32(i), inventory.loaded ? "loaded" : "not loaded",
                wantLoaded ? "holds a class" : (slotClass.IsSet() ? "holds a class that uses no class inventory" : "is empty")));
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
    bool const borrowed = m_mwSelectedInventory != MW_CARRIED_INVENTORY_SHARED && AreCarriedSlotsBorrowed();
    ForEachCarriedItem(0x0F, [&](Item* item, uint8 inventory)
    {
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        if (inventoryOfItem.count(itemGuid))
            breaches.push_back(Acore::StringFormat("C1: item {} is in inventory {} and inventory {}", itemGuid, uint32(inventoryOfItem[itemGuid]), uint32(inventory)));
        inventoryOfItem[itemGuid] = inventory;
        itemOfGuid[itemGuid] = item;
        ItemTemplate const* proto = item->GetTemplate();
        // Section 4.5: a module's own set in the stock slots is the one exception (the world rule is not asked there while they are borrowed)
        if (inventory != MW_CARRIED_INVENTORY_SHARED && proto && proto->World != m_mwInventories[inventory].world && !(inventory == m_mwSelectedInventory && borrowed))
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

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Chunk 9.3: the selection (research 13 section 4, D309 to D312).  The selected inventory is the one in the stock carried slots; every other loaded one
// is in its holder and held bag addresses.  A change exchanges the objects in memory, as Player::SetBankBagPage pages the bank's bag slots: pointers,
// the player's slot fields and the items' container fields, never RemoveItem and StoreItem, so no item's save state changes and nothing enters the
// update queue.  Every item's row is its home row (section 3.5), the same in both places, so a change of selection writes no item row; the one byte it
// writes is mw_character.active_inventory, with the class set at the next save.

bool Player::_IsSelectedStockPlaceReserved(uint8 bag, uint8 slot) const
{
    uint8 const selected = m_mwSelectedInventory;
    if (selected == MW_CARRIED_INVENTORY_SHARED || selected >= MW_CARRIED_INVENTORY_COUNT || m_mwInventories[selected].reserved.empty())
        return false;
    if (bag == INVENTORY_SLOT_BAG_0)
        return slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_ITEM_END && IsCarriedPlaceReserved(selected, 0, slot);
    if (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END)
        if (Item* stockBag = m_items[bag])
            return IsCarriedPlaceReserved(selected, stockBag->GetGUID().GetCounter(), slot);
    return false;
}

bool Player::_ExchangeCarriedInventory(uint8 toInventory, bool live, char const* why)
{
    uint8 const fromInventory = m_mwSelectedInventory;
    if (toInventory == fromInventory)
        return true;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    auto fail = [&](std::string const& problem)
    {
        LOG_ERROR("entities.player", "Player::_ExchangeCarriedInventory: player {} ({}): inventory {} cannot be selected in place of inventory {} ({}): {}; nothing changed",
            GetName(), lowGuid, uint32(toInventory), uint32(fromInventory), why, problem);
        return false;
    };

    // Everything is checked before anything moves: the exchange below cannot stop half way
    if (toInventory >= MW_CARRIED_INVENTORY_COUNT || fromInventory >= MW_CARRIED_INVENTORY_COUNT)
        return fail("not an inventory");
    MWCarriedInventory& from = m_mwInventories[fromInventory];
    MWCarriedInventory& to = m_mwInventories[toInventory];
    if (!to.loaded)
        return fail("it is not loaded (its class slot is empty)");
    if (!from.holder || !to.holder)
        return fail("a holder is missing");
    if (from.holder->GetBagSize() < MW_CARRIED_HOLDER_SIZE || to.holder->GetBagSize() < MW_CARRIED_HOLDER_SIZE)
        return fail("a holder has fewer than 16 places");
    if (!from.holder->IsEmpty())
        return fail("the selected inventory's holder is not empty (C4)");
    for (uint32 j = MW_CARRIED_HOLDER_SIZE; j < to.holder->GetBagSize(); ++j)
        if (to.holder->GetItemByPos(uint8(j)))
            return fail(Acore::StringFormat("its holder has an item at place {}, past the backpack's 16", j));
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
    {
        if (from.heldBags[n])
            return fail(Acore::StringFormat("the selected inventory has a bag held at bag place {} (C4)", uint32(n)));
        Item* stockBag = m_items[INVENTORY_SLOT_BAG_START + n];
        if (stockBag && !stockBag->ToBag())
            return fail(Acore::StringFormat("stock bag place {} holds item {}, which is not a bag", uint32(n), stockBag->GetGUID().GetCounter()));
    }

    // 1. The selected inventory's bags out of the stock bag places to its held bag addresses (their equip effects off; their contents stay in them)
    uint32 movedOut = 0;
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
    {
        uint8 const slot = uint8(INVENTORY_SLOT_BAG_START + n);
        Item* item = m_items[slot];
        if (!item)
            continue;
        if (live)
        {
            // As RemoveItem takes a bag's effects off a stock bag place (a quiver's or an ammunition pouch's haste)
            ItemTemplate const* proto = item->GetTemplate();
            if (proto && proto->ItemSet)
                RemoveItemsSetItem(this, proto);
            _ApplyItemMods(item, slot, false);
        }
        m_items[slot] = nullptr;
        SetGuidValue(GetInventorySlotUpdateField(slot), ObjectGuid::Empty);
        _HoldCarriedBag(fromInventory, n, item->ToBag(), false);
        ++movedOut;
    }
    // 2. Its backpack into its holder
    for (uint8 k = 0; k < MW_CARRIED_HOLDER_SIZE; ++k)
    {
        uint8 const slot = uint8(INVENTORY_SLOT_ITEM_START + k);
        Item* item = m_items[slot];
        if (!item)
            continue;
        m_items[slot] = nullptr;
        SetGuidValue(GetInventorySlotUpdateField(slot), ObjectGuid::Empty);
        from.holder->StoreItem(k, item, false);       // its container, slot and container field; not its save state
        ++movedOut;
    }
    // 3. The asked inventory's backpack into the stock backpack places, and its bags into the stock bag places (their equip effects on)
    uint32 movedIn = 0;
    for (uint8 k = 0; k < MW_CARRIED_HOLDER_SIZE; ++k)
    {
        Item* item = to.holder->GetItemByPos(k);
        if (!item)
            continue;
        uint8 const slot = uint8(INVENTORY_SLOT_ITEM_START + k);
        to.holder->RemoveItem(k, false);
        m_items[slot] = item;
        item->SetContainer(nullptr);
        item->SetSlot(slot);
        item->SetGuidValue(ITEM_FIELD_CONTAINED, GetGUID());
        item->SetGuidValue(ITEM_FIELD_OWNER, GetGUID());
        SetGuidValue(GetInventorySlotUpdateField(slot), item->GetGUID());
        ++movedIn;
    }
    for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
    {
        Bag* bag = to.heldBags[n];
        if (!bag)
            continue;
        uint8 const slot = uint8(INVENTORY_SLOT_BAG_START + n);
        to.heldBags[n] = nullptr;
        bag->SetBagAddress(0);                          // its contents report the stock bag place again (Item::GetBagSlot)
        bag->SetContainer(nullptr);
        bag->SetSlot(slot);
        bag->SetGuidValue(ITEM_FIELD_CONTAINED, GetGUID());
        bag->SetGuidValue(ITEM_FIELD_OWNER, GetGUID());
        m_items[slot] = bag;
        SetGuidValue(GetInventorySlotUpdateField(slot), bag->GetGUID());
        if (live)
        {
            // As EquipItem puts a bag's effects on in a stock bag place (symmetric with step 1, also while dead: nothing here is equipment)
            ItemTemplate const* proto = bag->GetTemplate();
            if (proto && proto->ItemSet)
                AddItemsSetItem(this, bag);
            _ApplyItemMods(bag, slot, true);
        }
        ++movedIn;
    }

    // 4. The selection, and the one byte the next save writes
    m_mwSelectedInventory = toInventory;
    if (m_mwClassSet.loaded && m_mwClassSet.activeInventory != toInventory)
    {
        m_mwClassSet.activeInventory = toInventory;
        m_mwClassSet.dirty = true;
    }
    LOG_INFO("server.mwclass", "Player::_ExchangeCarriedInventory: player {} ({}): inventory {} ({}) selected in place of inventory {} ({}) ({}): {} objects held, {} into the stock "
        "slots{}", GetName(), lowGuid, uint32(toInventory), GetCarriedInventoryDisplayName(toInventory), uint32(fromInventory), GetCarriedInventoryDisplayName(fromInventory), why,
        movedOut, movedIn, live ? "" : " (quiet: no equip effects, nothing sent)");
    return true;
}

bool Player::SelectCarriedInventory(uint8 inventory, std::string* refusal)
{
    // Refused with nothing changed: one chat line to the player, the reason to the caller
    auto refuse = [&](std::string const& line, std::string const& why)
    {
        if (refusal)
            *refusal = why;
        _SendCarriedChatLine(line);
        LOG_INFO("server.mwclass", "Player::SelectCarriedInventory: player {} ({}) asked for inventory {} (inventory {} is selected): not changed: {}", GetName(),
            GetGUID().GetCounter(), uint32(inventory), uint32(m_mwSelectedInventory), why);
        return false;
    };

    if (inventory >= MW_CARRIED_INVENTORY_COUNT)
        return refuse("There are no such bags.", Acore::StringFormat("there is no inventory {} (0 Shared, 1 the Primary's, 2 the Secondary's, 3 the Bonus's)", uint32(inventory)));
    if (!m_mwInventories[inventory].loaded || !m_mwInventories[inventory].holder)
        return refuse("You have no class in that slot, so it has no bags.", Acore::StringFormat("inventory {}'s class slot is empty", uint32(inventory)));
    if (inventory == m_mwSelectedInventory)
    {
        // Nothing to do; the message again, so a client's selector is drawn from the server's state
        if (refusal)
            refusal->clear();
        SendCarriedInventories();
        return true;
    }
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLogout() || GetSession()->PlayerLoading())
        return refuse("You cannot change your bags right now.", "the character is leaving or entering the world");
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("You cannot change your bags while your classes are being changed.", "a class switch is waiting or running");
    if (GetTradeData())
        return refuse("You cannot change your bags while trading.", "a trade is open");
    char const* borrowedBy = nullptr;
    if (AreCarriedSlotsBorrowed(&borrowedBy))
        return refuse("You cannot change your bags while another world's set is in them.", Acore::StringFormat("the inventories are frozen: {}", borrowedBy));
    if (GetLootGUID().IsItem())
        return refuse("You cannot change your bags while looting an item.", Acore::StringFormat("looting item {}", GetLootGUID().GetCounter()));
    for (uint8 i = 0; i < CURRENT_MAX_SPELL; ++i)
        if (Spell* spell = GetCurrentSpell(CurrentSpellTypes(i)))
            if (spell->m_CastItem || spell->m_targets.GetItemTarget() || spell->m_targets.GetItemTargetGUID())
                return refuse("You cannot change your bags while a spell is cast from or at an item.", Acore::StringFormat("spell {} is cast from or at an item",
                    spell->m_spellInfo ? spell->m_spellInfo->Id : 0));
    uint32 const now = getMSTime();
    if (m_mwCarriedSelectedAtMS && getMSTimeDiff(m_mwCarriedSelectedAtMS, now) < IN_MILLISECONDS)
        return refuse("You changed your bags a moment ago.", "the last change was less than a second ago");

    if (!_ExchangeCarriedInventory(inventory, true, "a selection"))
        return refuse("You cannot change your bags right now.", "the inventories are not as they should be (the server's error log says why); nothing changed");
    m_mwCarriedSelectedAtMS = now ? now : 1;
    SendCarriedInventories();
    return true;
}

// Research 13 section 9.2, SMSG_MW_INVENTORY (0x547), little endian: uint8 version (1); uint8 selected (0 to 3); uint8 flags (bit 0: frozen, the selection
// cannot change now: a module's set in the stock slots, or, from chunk 9.6, a trade open); then for each of the four inventories: uint8 world (254 Shared, 255 an empty class slot), uint16 class id (0 for those two), uint8
// holder container id (129, 134, 139, 144), uint8 backpack size (16), four uint64 bag GUIDs (0 for an empty bag place; for the selected inventory the
// bags in the stock bag places, which the player's slot fields also say).  151 bytes.  New fields only at the end.  Sent after SMSG_MW_EQUIPMENT at a
// login and after every class switch (Player::SendClassSet), after every change of selection, and when a bag entered or left a bag place of any
// inventory (_UpdateCarriedInventoryMessage).  A client that does not know the opcode drops it (NetClient::ProcessMessage: no handler)
void Player::SendCarriedInventories()
{
    if (!GetSession() || !m_mwInventories[MW_CARRIED_INVENTORY_SHARED].holder)
        return;
    // Chunk 9.6 (TODO T143 l): frozen while a module's set is in the stock slots (the freeze), and while a trade is open (SelectCarriedInventory refuses
    // it; the message is sent at its start and end: OnCarriedFreezeChanged).  The trade is only in this flag, never in AreCarriedSlotsBorrowed
    bool const frozen = AreCarriedSlotsBorrowed() || GetTradeData();
    WorldPacket data(SMSG_MW_INVENTORY, 3 + MW_CARRIED_INVENTORY_COUNT * (5 + 8 * MW_CARRIED_BAG_PLACES));
    data << uint8(MW_INVENTORY_PACKET_VERSION) << uint8(m_mwSelectedInventory) << uint8(frozen ? 1 : 0);
    std::string text;
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
    {
        MWCarriedInventory const& inventory = m_mwInventories[i];
        uint8 world = MW_INVENTORY_WORLD_NONE;
        uint16 classId = 0;
        if (i == MW_CARRIED_INVENTORY_SHARED)
            world = MW_INVENTORY_WORLD_SHARED;
        else if (inventory.loaded)
        {
            world = inventory.world;
            MWActiveClass const& slotClass = m_mwClassSet.slots[i - 1];
            if (slotClass.IsSet() && slotClass.cls.world == inventory.world && slotClass.key == inventory.key)
                classId = slotClass.cls.id;
        }
        uint8 const holderId = uint8(MW_CARRIED_LUA_CONTAINER_FIRST + MW_CARRIED_ADDRESSES_PER_INVENTORY * i);
        data << uint8(world) << uint16(classId) << uint8(holderId) << uint8(MW_CARRIED_HOLDER_SIZE);
        text += Acore::StringFormat(" [{}: world {} class {} holder {} bags", uint32(i), uint32(world), uint32(classId), uint32(holderId));
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            Item* bag = i == m_mwSelectedInventory ? m_items[INVENTORY_SLOT_BAG_START + n] : inventory.heldBags[n];
            data << uint64(bag ? bag->GetGUID().GetRawValue() : 0);
            m_mwCarriedSentBags[i][n] = bag ? bag->GetGUID().GetCounter() : 0;
            text += Acore::StringFormat(" {}", bag ? bag->GetGUID().GetCounter() : 0);
        }
        text += "]";
    }
    m_mwCarriedSentSelected = m_mwSelectedInventory;
    m_mwCarriedMessageSent = true;
    SendDirectMessage(&data);
    LOG_INFO("server.mwclass", "Player::SendCarriedInventories: player {} ({}): SMSG_MW_INVENTORY version {}, {} bytes: selected {}, frozen {};{}", GetName(), GetGUID().GetCounter(),
        uint32(MW_INVENTORY_PACKET_VERSION), uint32(data.size()), uint32(m_mwSelectedInventory), frozen ? 1 : 0, text);
}

void Player::OnCarriedFreezeChanged()
{
    // As _UpdateCarriedInventoryMessage: only once the login's message went, in the world, not while leaving it, and not inside a switch's reload
    if (!m_mwCarriedMessageSent || !IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsProfileSwapReloading())
        return;
    SendCarriedInventories();
}

void Player::_UpdateCarriedInventoryMessage()
{
    // Only once the login's message went (Player::SendClassSet), in the world, and not inside a switch's reload (the switch sends its own)
    if (!m_mwCarriedMessageSent || !IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsProfileSwapReloading())
        return;
    bool changed = m_mwCarriedSentSelected != m_mwSelectedInventory;
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT && !changed; ++i)
    {
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && !changed; ++n)
        {
            Item* bag = i == m_mwSelectedInventory ? m_items[INVENTORY_SLOT_BAG_START + n] : m_mwInventories[i].heldBags[n];
            changed = (bag ? bag->GetGUID().GetCounter() : 0) != m_mwCarriedSentBags[i][n];
        }
    }
    if (changed)
        SendCarriedInventories();
}

// Login step 4 (research 13 section 4.4): the saved selection, applied once the inventories are loaded and everything that places an item "in the bags"
// at a login has run (the account bank, the world equipment, the class equipment's placement: with Shared selected, as at a switch, D324), before the
// worn items' effects are put on (_ApplyAllItemMods puts on the selected inventory's bags' effects).  No refusal test, nothing sent: the character is not
// in the world yet.  A value naming an empty class slot, or no inventory, is read as Shared and written back as 0 (section 4.1)
void Player::_ApplyLoginCarriedSelection()
{
    if (!m_mwClassSet.loaded || !m_mwInventories[MW_CARRIED_INVENTORY_SHARED].holder)
        return;
    uint8 const wanted = m_mwClassSet.activeInventory;
    if (wanted == MW_CARRIED_INVENTORY_SHARED)
        return;
    if (wanted >= MW_CARRIED_INVENTORY_COUNT || !m_mwInventories[wanted].loaded)
    {
        LOG_INFO("server.mwclass", "Player::_ApplyLoginCarriedSelection: player {} ({}): active_inventory {} names {}; Shared is selected", GetName(), GetGUID().GetCounter(),
            uint32(wanted), wanted >= MW_CARRIED_INVENTORY_COUNT ? "no inventory" : "an empty class slot");
        m_mwClassSet.activeInventory = MW_CARRIED_INVENTORY_SHARED;
        m_mwClassSet.dirty = true;
        return;
    }
    if (!_ExchangeCarriedInventory(wanted, false, "the login"))
    {
        m_mwClassSet.activeInventory = MW_CARRIED_INVENTORY_SHARED;
        m_mwClassSet.dirty = true;
    }
}

bool Player::DestroyHeldCarriedBagOnExpiry(Item* item)
{
    uint8 inventory = 0;
    uint8 bagPlace = 0;
    if (!item || !IsHeldCarriedBag(item, &inventory, &bagPlace))
        return false;
    LOG_INFO("server.mwclass", "Player::DestroyHeldCarriedBagOnExpiry: player {} ({}): bag {} (entry {}) held at inventory {} bag place {} expired; destroyed there with its contents",
        GetName(), GetGUID().GetCounter(), item->GetGUID().GetCounter(), item->GetEntry(), uint32(inventory), uint32(bagPlace));
    _DestroyHeldCarriedBag(inventory, bagPlace, true);
    return true;
}

// Chunk 9.8 (Nathan's answer Z5, TODO T129; research 13 section 6.4): the mail for a stock path that would otherwise drop what no inventory has room
// for.  The contract is at the declaration (Player.h)
uint32 Player::MailItemsWithNoRoom(uint32 itemEntry, uint32 owed, uint32 notStored, InventoryResult storeResult, int32 randomPropertyId, char const* path)
{
    // Only a lack of room, never another refusal
    if (storeResult != EQUIP_ERR_INVENTORY_FULL || owed == 0 || notStored == 0)
        return 0;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto)
        return 0;
    if (notStored > owed)
        notStored = owed;

    // CanStoreItem answers "inventory full" with the part the unique count or a limit category refuses counted in: that part is no lack of room
    uint32 noSimilar = 0;
    CanTakeMoreSimilarItems(itemEntry, owed, nullptr, &noSimilar);
    if (noSimilar >= notStored)
        return 0;
    uint32 toMail = notStored - noSimilar;
    uint32 const storedNow = owed - notStored;

    // A conjured item is deleted at a logout after a while; a mail would let it outlive that
    if (proto->HasFlag(ITEM_FLAG_CONJURED))
    {
        LOG_INFO("server.mwclass", "Player::MailItemsWithNoRoom: player {} ({}): {} x{} (entry {}, {}) had no room and is conjured: not mailed",
            GetName(), GetGUID().GetCounter(), proto->Name1, toMail, itemEntry, path);
        return 0;
    }

    // A carry limit counts the copies already in the mailbox too, so a path run again cannot pile copies up there.  The limit category's items are
    // counted by their templates (a mail item is known by its entry; its count from the item when it is loaded, else one)
    uint32 const maxCount = (proto->MaxCount > 0 && proto->MaxCount != 2147483647) ? uint32(proto->MaxCount) : 0;
    ItemLimitCategoryEntry const* limitEntry = proto->ItemLimitCategory ? sItemLimitCategoryStore.LookupEntry(proto->ItemLimitCategory) : nullptr;
    bool const limitHave = limitEntry && limitEntry->mode == ITEM_LIMIT_CATEGORY_MODE_HAVE;
    if (maxCount || limitHave)
    {
        uint32 sameInMail = 0;
        uint32 categoryInMail = 0;
        for (Mail const* mail : m_mail)
        {
            if (!mail || mail->state == MAIL_STATE_DELETED)
                continue;
            for (MailItemInfo const& info : mail->items)
            {
                Item* mailed = GetMItem(info.item_guid);
                uint32 const n = mailed ? mailed->GetCount() : 1;
                if (info.item_template == itemEntry)
                    sameInMail += n;
                if (limitHave)
                    if (ItemTemplate const* other = sObjectMgr->GetItemTemplate(info.item_template))
                        if (other->ItemLimitCategory == proto->ItemLimitCategory)
                            categoryInMail += n;
            }
        }
        auto room = [](uint32 limit, uint32 used) { return limit > used ? limit - used : 0u; };
        if (maxCount)
            toMail = std::min(toMail, room(maxCount, GetItemCount(itemEntry, true) + _GetClassContainerItemCount(itemEntry, nullptr) + storedNow + sameInMail));
        if (limitHave)
            toMail = std::min(toMail, room(limitEntry->maxCount, GetItemCountWithLimitCategory(proto->ItemLimitCategory)
                + _GetClassContainerItemCountWithLimitCategory(proto->ItemLimitCategory, nullptr) + storedNow + categoryInMail));
        if (toMail == 0)
        {
            LOG_INFO("server.mwclass", "Player::MailItemsWithNoRoom: player {} ({}): {} x{} (entry {}, {}) had no room; not mailed: its carry limit is reached with {} in the mailbox",
                GetName(), GetGUID().GetCounter(), proto->Name1, notStored - noSimilar, itemEntry, path, limitHave ? categoryInMail : sameInMail);
            return 0;
        }
    }

    // The stock retrieval mail's sender and text; one stack an item, twelve items a mail, one transaction.  The mail does not expire (the owner,
    // 2026-12-05: "Never expire"): the mail system has no "never", so its life is ten years, as the dormant class mail's (PrepareClassEquipmentMail)
    // MW-DEV 18.27 1B: a kept mail by IsMWKeptMail (Mail.h), which this life, the GM stationery, MAIL_CHECK_MASK_COPIED and the self-sender make; keep them in step
    uint32 const noRoomMailLifeDays = 3650;
    uint32 const maxStack = std::max<uint32>(1, proto->GetMaxStackSize());
    uint32 left = toMail;
    uint32 mailed = 0;
    uint32 mails = 0;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    while (left > 0)
    {
        MailDraft draft("Recovered Item", "We recovered a lost item in the twisting nether and noted that it was yours.$B$BPlease find said object enclosed.$B$BThis mail does not expire.");
        uint8 items = 0;
        while (left > 0 && items < MAX_MAIL_ITEMS)
        {
            uint32 const count = std::min(left, maxStack);
            // Created without an owner, as the stock retrieval mail's items are: an item that rolls a random property marks itself changed for its
            // owner, and an owned one would enter this player's save queue, where the next save judges a mailed item by a bag place it does not
            // have (and deletes it when that place is empty).  The owner is set after, for the row
            Item* item = Item::CreateItem(itemEntry, count, nullptr, false, randomPropertyId);
            if (!item)
            {
                LOG_ERROR("server.mwclass", "Player::MailItemsWithNoRoom: player {} ({}): could not create {} x{} (entry {}, {}) for the mail", GetName(),
                    GetGUID().GetCounter(), proto->Name1, count, itemEntry, path);
                left = 0;
                break;
            }
            item->SetOwnerGUID(GetGUID());
            item->SaveToDB(trans);
            draft.AddItem(item);
            left -= count;
            mailed += count;
            ++items;
        }
        if (items == 0)
            break;
        draft.SendMailTo(trans, MailReceiver(this, GetGUID().GetCounter()), MailSender(MAIL_CREATURE, 34337 /* The Postmaster */), MAIL_CHECK_MASK_NONE, 0, noRoomMailLifeDays);
        ++mails;
    }
    CharacterDatabase.CommitTransaction(trans);
    if (mailed == 0)
        return 0;

    std::string const link = Acore::StringFormat("|c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0:0|h[{}]|h|r", ItemQualityColors[proto->Quality < MAX_ITEM_QUALITY ? proto->Quality : 0],
        proto->ItemId, proto->Name1);
    std::string const what = mailed > 1 ? Acore::StringFormat("{} x{}", link, mailed) : link;
    bool const frozen = AreCarriedSlotsBorrowed();
    // C4 step A2 (DESIGN-C4 K2/K3): no loaded inventory may hold the item here (the item's world keeps it out of Shared and no inventory of its world
    // is loaded: an RO item away from Midgard), so it is no lack of room and the line says why
    bool worldKept = !frozen && IsCarriedWorldItemAsked(this);
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT && worldKept; ++i)
        if ((i == MW_CARRIED_INVENTORY_SHARED || m_mwInventories[i].loaded) && CanInventoryHoldItem(i, proto))
            worldKept = false;
    if (worldKept)
        _SendCarriedChatLine(Acore::StringFormat("{} stays in {}: it was sent to your mailbox.", what, MWWorlds::GetWorldName(proto->World)));
    else if (frozen)
        _SendCarriedChatLine(Acore::StringFormat("Your bags in use have no room for {}, and your other bags are put away for now: it was sent to your mailbox.", what));
    else
        _SendCarriedChatLine(Acore::StringFormat("None of your bags has room for {}: it was sent to your mailbox.", what));
    LOG_INFO("server.mwclass", "Player::MailItemsWithNoRoom: player {} ({}): {} x{} (entry {}, random property {}) mailed in {} mail(s) ({}; owed {}, stored {}, held back by the carry limit {}, frozen {})",
        GetName(), GetGUID().GetCounter(), proto->Name1, mailed, itemEntry, randomPropertyId, mails, path, owed, storedNow, noSimilar, frozen ? "yes" : "no");
    return mailed;
}

// C4 (design item 4, the Integrator's ruling: never expires while it holds items): the "Kept in Midgard" mail.  The contract is at the declaration
// (Player.h)
bool Player::MailItemsKeptForWorld(std::vector<Item*> const& items, uint8 world, CharacterDatabaseTransaction trans)
{
    if (items.empty())
        return true;

    // Everything is checked before anything is written: a refusal leaves every item with the caller
    for (Item const* item : items)
    {
        char const* broken = nullptr;
        if (!item)
            broken = "a null item";
        else if (item->GetState() == ITEM_REMOVED)
            broken = "an item marked removed (its save would delete it)";
        else if (item->IsInUpdateQueue())
            broken = "an item still in the save queue";
        else if (item->IsInBag() || item->IsInWorld())
            broken = "an item still in a place";
        else if (item->IsNotEmptyBag())
            broken = "a bag that holds items";
        else if (item->GetOwnerGUID() != GetGUID())
            broken = "an item of another owner";
        if (broken)
        {
            LOG_ERROR("server.mwclass", "Player::MailItemsKeptForWorld: player {} ({}): {} item(s) kept for world {} NOT mailed: {} (item {}, entry {})", GetName(),
                GetGUID().GetCounter(), items.size(), uint32(world), broken, item ? item->GetGUID().GetCounter() : 0, item ? item->GetEntry() : 0);
            return false;
        }
    }

    std::string const subject = Acore::StringFormat("Kept in {}", MWWorlds::GetWorldName(world));
    std::string const body = Acore::StringFormat("These items belong to {} and could not go with you. They are kept here for you; take them in {}.$B$B"
        "This mail does not expire while it holds them.", MWWorlds::GetWorldName(world), MWWorlds::GetWorldName(world));
    uint32 const mails = uint32((items.size() + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS);
    std::size_t next = 0;
    for (uint32 mail = 1; mail <= mails; ++mail)
    {
        MailDraft draft(subject, body);
        std::string what;
        for (uint8 i = 0; i < MAX_MAIL_ITEMS && next < items.size(); ++i)
        {
            Item* item = items[next++];
            // As HandleSendMail saves a mailed item: out of every place, its row written standalone (the owner stays this character)
            if (item->GetState() == ITEM_UNCHANGED)
                item->FSetState(ITEM_CHANGED);
            item->SaveToDB(trans);
            draft.AddItem(item);
            what += Acore::StringFormat("{}{} (entry {} x{})", what.empty() ? "" : ", ", item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount());
        }
        draft.SendMailTo(trans, MailReceiver(this, GetGUID().GetCounter()), MailSender(MAIL_CREATURE, 34337 /* The Postmaster */), MAIL_CHECK_MASK_MW_KEPT, 0,
            MW_KEPT_MAIL_LIFE_DAYS);
        LOG_INFO("server.mwclass", "Player::MailItemsKeptForWorld: player {} ({}): mail {} of {} \"{}\" (world {}): {}", GetName(), GetGUID().GetCounter(), mail, mails,
            subject, uint32(world), what);
    }
    return true;
}

// =====================================================================================================================================================
// Lane Core C4 step C (DESIGN-C4.md Rev 1, Lane RO's ruling Q1): the items another world keeps out of the Shared bags at a place leave them, to that
// world's bank tab (Midgard's: the Ragnarok tab) and else by the "Kept in <world>" mail.  The contract is at the declaration (Player.h).  Called at a
// departure to another world (Player::TeleportTo's far branch after the form's leave; a border's own in _CrossBorder, before its switch, so the switch's
// transaction 1 writes the bank moves) and at every arrival (_UpdateKeptWorldItems: the login's repair of rows from before C4, and the backstop of a
// departure that moved nothing or not everything).
// The stock carried slots: since chunk W3b no module puts a set of its own into them (mod-rowow's form answers BorrowsCarriedSlots false and registers
// no RegisterCarriedSlotsUser; mod-cityofheroes' form borrows but swaps nothing in), so they hold the selected inventory's own items, and what is in
// them before a form's leave is still there after it.  The walk is therefore the Shared inventory's (_GetCarriedItemsInOrder), wherever it is; while
// the slots are borrowed and Shared is in them, its items there are asked with MW_CARRIED_INVENTORY_COUNT, as the store rule asks them.
// One place per item at every moment, in memory and in the database:
//   - to the bank: TakeCarriedItem into a transaction that is NEVER committed (its deletion of the carried row is not wanted on its own: committed
//     before the bank row is written, a crash between would leave the item with no place at all), then BankItem at a free place.  The item is queued
//     (ITEM_CHANGED) and the character's next save (the border's: its switch's transaction 1) writes REP account_bank_item and deletes the
//     character_inventory and mw_character_inventory rows by item guid in its ONE transaction (_SaveInventory), as a deposit at a banker is written.
//     Until that save the database still holds the item in the Shared bags: a crash relogs it there, and the arrival's walk moves it again.
//   - by mail: TakeCarriedItem into the mail's transaction (the place rows deleted), MailItemsKeptForWorld into the same one (the item rows, the mail,
//     mail_items), committed and waited for, one transaction per item world.  Not committed: it rolls back whole, so the database still holds the
//     items in the Shared bags; memory is made the same (the mails taken back out of the mailbox, each item back at its exact place; one that cannot
//     go back kicks the session).
// =====================================================================================================================================================

namespace
{
    // C4 step C: an item's place before the walk took it, to put it back if its mail is refused (MailItemsKeptForWorld's contract check)
    struct KeptItemOrigin
    {
        Item* item = nullptr;
        uint8 bag = 0;
        uint8 slot = 0;
        uint8 heldInventory = MW_CARRIED_INVENTORY_COUNT;  // a held bag (a bag place of an inventory that is not selected): its inventory and place
        uint8 heldPlace = 0;
    };

    struct KeptMailBatch
    {
        CharacterDatabaseTransaction trans;
        std::vector<KeptItemOrigin> taken;
    };

    // The world bank tab of an item's world (WORLD_BANK_ACCOUNT: none; only Midgard has a tab of its own, Lane RO's ruling)
    uint8 KeptBankTab(uint8 itemWorld)
    {
        return itemWorld == MW_WORLD_MIDGARD ? uint8(WORLD_BANK_RAGNAROK) : uint8(WORLD_BANK_ACCOUNT);
    }

    char const* KeptBankTabName(uint8 tab)
    {
        return tab == WORLD_BANK_RAGNAROK ? "Ragnarok" : "?";
    }

    std::string KeptCountText(std::size_t count)
    {
        return Acore::StringFormat("{} {}", count, count == 1 ? "item" : "items");
    }
}

bool Player::_MoveKeptWorldItems(uint8 placeWorld, char const* when, std::string* wait, bool* told)
{
    bool const retry = told && *told;
    auto waitFor = [wait](std::string const& why)
    {
        if (wait)
            *wait = why;
        return false;
    };
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return waitFor("not in play");
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return waitFor("a class switch is under way");
    if (GetTradeData())
        return waitFor("a trade is open");
    if (!m_mwInventories[MW_CARRIED_INVENTORY_SHARED].loaded)
        return true;

    // Which items may not stay: the Shared bags' rule at placeWorld, or the borrowed stock slots' while a module borrows them with Shared in them
    bool const stockBorrowed = m_mwSelectedInventory == MW_CARRIED_INVENTORY_SHARED && AreCarriedSlotsBorrowed();
    auto mayStay = [this, placeWorld, stockBorrowed](Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (!proto)
            return true;
        // stockBorrowed: Shared is selected, so every item of it is in the stock carried slots
        return stockBorrowed ? sMWClassMgr->CanInventoryHoldWorldItem(this, proto, MW_CARRIED_INVENTORY_COUNT, placeWorld)
            : CanInventoryHoldItem(MW_CARRIED_INVENTORY_SHARED, proto, placeWorld);
    };

    // The walk, taken before anything moves: the items that are no bag in a bag place first, then those bags (each only once it is empty)
    std::vector<std::pair<Item*, uint8>> walked;
    _GetCarriedItemsInOrder(1u << MW_CARRIED_INVENTORY_SHARED, walked);
    std::vector<Item*> items;
    std::vector<Item*> placeBags;
    bool bankWanted = false;
    for (std::pair<Item*, uint8> const& entry : walked)
    {
        Item* item = entry.first;
        if (mayStay(item))
            continue;
        bool const atBagPlace = !item->GetContainer() && item->GetSlot() >= INVENTORY_SLOT_BAG_START && item->GetSlot() < INVENTORY_SLOT_BAG_END;
        (atBagPlace ? placeBags : items).push_back(item);
        uint8 const tab = KeptBankTab(item->GetTemplate()->World);
        if (tab != WORLD_BANK_ACCOUNT && IsWorldBankEnabled(tab))
            bankWanted = true;
    }
    if (items.empty() && placeBags.empty())
        return true;
    // The tab first (Lane RO's ruling): while the account bank is still loading, nothing moves (no item goes to the mail the tab would have taken)
    if (bankWanted && !IsAccountBankLoaded())
        return waitFor("the account bank is not loaded yet");

    std::string const who = Acore::StringFormat("Player::_MoveKeptWorldItems: player {} ({}) at the {} (world {} here or ahead)", GetName(), GetGUID().GetCounter(),
        when, uint32(placeWorld));
    uint8 const pageBefore = GetBankBagPage();
    // Fix batch N1: what stays (in use, refundable) and the summary are told at INFO once per departure or arrival; a retry of the arrival's walk tells
    // them at DEBUG unless it moved something.  Every item moved has its INFO line (each moves once)
    auto note = [retry](bool moved, std::string const& text)
    {
        if (retry && !moved)
            LOG_DEBUG("server.mwclass", "{}", text);
        else
            LOG_INFO("server.mwclass", "{}", text);
    };

    // Not now: an item being looted, traded or cast from
    auto inUse = [this](Item* item)
    {
        if (_CanTakeFromWorldEquipment(item) != EQUIP_ERR_OK)
            return true;
        for (uint8 i = CURRENT_FIRST_NON_MELEE_SPELL; i < CURRENT_MAX_SPELL; ++i)
            if (Spell* spell = GetCurrentSpell(CurrentSpellTypes(i)))
                if (spell->m_CastItem == item)
                    return true;
        return false;
    };
    // A FREE place of the tab, the whole stack there (no merge: the item keeps its guid; no bag moved or replaced): its vault slots, then its bags, which
    // are in the account bank bag slots only while its page is (paged in here, the page shown before put back at the end)
    auto findBankPlace = [this](Item* item, uint8 tab, ItemPosCountVec& dest)
    {
        if (!m_items[GetWorldVaultSlotStart(tab)] || item->IsBindedNotWith(this) || CanPlaceItemInBankTab(item, tab) != EQUIP_ERR_OK
            || CanPlaceItemInAccountBank(item) != EQUIP_ERR_OK)
            return false;
        for (uint8 pass = 0; pass < 2; ++pass)
        {
            if (pass == 1)
                SetBankBagPage(tab);
            uint8 const first = pass == 0 ? GetWorldVaultSlotStart(tab) : uint8(ACCOUNT_BANK_BAG_SLOT_START);
            uint8 const end = pass == 0 ? GetWorldVaultSlotEnd(tab) : uint8(ACCOUNT_BANK_BAG_SLOT_END);
            for (uint8 container = first; container < end; ++container)
            {
                Bag* bag = m_items[container] ? m_items[container]->ToBag() : nullptr;
                if (!bag)
                    continue;
                for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                {
                    if (bag->GetItemByPos(uint8(j)))
                        continue;
                    dest.clear();
                    if (CanAccountBankItem(container, uint8(j), dest, item, false) == EQUIP_ERR_OK && dest.size() == 1 && dest[0].count == item->GetCount())
                        return true;
                }
            }
        }
        dest.clear();
        return false;
    };

    CharacterDatabaseTransaction neverCommitted = CharacterDatabase.BeginTransaction();    // see the block comment above: the bank's row is the save's
    std::map<uint8, KeptMailBatch> mails;   // by the item's world
    std::map<uint8, uint32> bankedByTab;
    uint32 banked = 0;
    uint32 stayedInUse = 0;
    uint32 stayedRefund = 0;
    uint32 stayedOther = 0;
    auto moveOne = [&](Item* item)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (inUse(item))
        {
            ++stayedInUse;
            note(false, Acore::StringFormat("{}: item {} (entry {} x{}) of world {} stays for now: it is being looted, traded or cast from", who,
                item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount(), uint32(proto->World)));
            return;
        }
        // Fix batch N2: a refundable item, or a bind-on-pickup one still tradeable, stays for now (as MoveWorldItemsToCarriedInventory leaves them):
        // taking it would end that state (TakeCarriedItem clears the refund and the trade window).  Both windows are timed (the vendor's refund and the
        // loot trade end within hours, Player::UpdateItemDuration / the tradeable timer), so the arrival's retry moves it once they end
        if (item->IsRefundable() || item->IsBOPTradable())
        {
            ++stayedRefund;
            note(false, Acore::StringFormat("{}: item {} (entry {} x{}) of world {} stays for now: it can still be refunded or traded", who,
                item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount(), uint32(proto->World)));
            return;
        }
        KeptItemOrigin origin;
        origin.item = item;
        if (!IsHeldCarriedBag(item, &origin.heldInventory, &origin.heldPlace))
        {
            origin.heldInventory = MW_CARRIED_INVENTORY_COUNT;
            origin.bag = item->GetBagSlot();
            origin.slot = item->GetSlot();
        }
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        uint8 const tab = KeptBankTab(proto->World);
        ItemPosCountVec dest;
        if (tab != WORLD_BANK_ACCOUNT && IsWorldBankEnabled(tab) && IsAccountBankLoaded() && findBankPlace(item, tab, dest))
        {
            if (!TakeCarriedItem(item, neverCommitted))
            {
                ++stayedOther;
                LOG_ERROR("server.mwclass", "{}: item {} (entry {}) could not be taken out of the Shared bags; it stays", who, itemGuid, item->GetEntry());
                return;
            }
            BankItem(dest, item, true);
            ++banked;
            ++bankedByTab[tab];
            LOG_INFO("server.mwclass", "{}: item {} (entry {} x{}) of world {} left the Shared bags for the {} tab of the world bank (bag {}, slot {}; written by the next save)",
                who, itemGuid, item->GetEntry(), item->GetCount(), uint32(proto->World), KeptBankTabName(tab), uint32(dest[0].pos >> 8), uint32(dest[0].pos & 255));
            return;
        }
        KeptMailBatch& batch = mails[proto->World];
        if (!batch.trans)
            batch.trans = CharacterDatabase.BeginTransaction();
        if (!TakeCarriedItem(item, batch.trans))
        {
            ++stayedOther;
            LOG_ERROR("server.mwclass", "{}: item {} (entry {}) could not be taken out of the Shared bags; it stays", who, itemGuid, item->GetEntry());
            return;
        }
        batch.taken.push_back(origin);
    };

    for (Item* item : items)
        moveOne(item);
    // A bag in a bag place leaves only empty, after its contents above; one still holding items its world allows here stays (never lost or moved
    // with it), and so does one its world's handler keeps in its place
    for (Item* bag : placeBags)
    {
        std::string reason;
        if (bag->IsNotEmptyBag())
        {
            ++stayedOther;
            LOG_INFO("server.mwclass", "{}: bag {} (entry {}) of world {} stays in its Shared bag place: it still holds items (never moved with it)", who,
                bag->GetGUID().GetCounter(), bag->GetEntry(), uint32(bag->GetTemplate()->World));
            continue;
        }
        if (!_MayBagLeaveCarriedBagPlace(bag, MW_CARRIED_INVENTORY_SHARED, &reason))
        {
            ++stayedOther;
            LOG_INFO("server.mwclass", "{}: bag {} (entry {}) stays in its Shared bag place: its world keeps it there ({})", who, bag->GetGUID().GetCounter(),
                bag->GetEntry(), reason);
            continue;
        }
        moveOne(bag);
    }
    SetBankBagPage(pageBefore);

    // An item taken for a mail that was not written goes back to its exact place, the last taken first (a bag before what was in it).  The database
    // holds it there (its transaction was dropped or rolled back); its object comes back queued, so the next save writes the same row again.  One that
    // cannot go back (its place gone or taken: the theoretical case of a bag and its contents of two item worlds) would leave memory and the database
    // disagreeing (a later save's REPLACE at that place could drop its row), so the session is kicked: the logout's save does not touch the item and
    // the next login loads it from its row
    auto putBackAll = [&](std::vector<KeptItemOrigin> const& taken, char const* why)
    {
        bool lost = false;
        for (auto itr = taken.rbegin(); itr != taken.rend(); ++itr)
        {
            KeptItemOrigin const& origin = *itr;
            bool restored = false;
            if (origin.heldInventory < MW_CARRIED_INVENTORY_COUNT)
            {
                if (!m_mwInventories[origin.heldInventory].heldBags[origin.heldPlace] && origin.item->ToBag())
                {
                    _HoldCarriedBag(origin.heldInventory, origin.heldPlace, origin.item->ToBag(), true);
                    origin.item->SetState(ITEM_CHANGED, this);
                    restored = true;
                }
            }
            else if (!GetItemByPos(origin.bag, origin.slot) && (origin.bag == INVENTORY_SLOT_BAG_0 || GetBagByPos(origin.bag)))
            {
                ItemPosCountVec dest;
                dest.push_back(ItemPosCount((uint16(origin.bag) << 8) | origin.slot, origin.item->GetCount()));
                StoreItem(dest, origin.item, true);
                ItemAddedQuestCheck(origin.item->GetEntry(), origin.item->GetCount());
                restored = true;
            }
            if (restored)
                LOG_INFO("server.mwclass", "{}: item {} (entry {}) is back at its Shared place (bag {}, slot {}): {}", who, origin.item->GetGUID().GetCounter(),
                    origin.item->GetEntry(), uint32(origin.bag), uint32(origin.slot), why);
            else
            {
                lost = true;
                LOG_ERROR("server.mwclass", "{}: item {} (entry {}) cannot go back to its Shared place (bag {}, slot {}) after {}; the database keeps it there, and "
                    "the session is kicked so memory never disagrees with it", who, origin.item->GetGUID().GetCounter(), origin.item->GetEntry(), uint32(origin.bag),
                    uint32(origin.slot), why);
            }
        }
        if (lost && GetSession())
            GetSession()->KickPlayer("Player::_MoveKeptWorldItems: an item kept for its world could not go back to its place");
    };

    // The mails, one transaction each, waited for (so a switch's flush and reload that follow see them)
    std::map<uint8, uint32> mailedByWorld;
    uint32 mailed = 0;
    for (std::pair<uint8 const, KeptMailBatch>& entry : mails)
    {
        uint8 const world = entry.first;
        KeptMailBatch& batch = entry.second;
        if (batch.taken.empty())
            continue;
        std::vector<Item*> list;
        for (KeptItemOrigin const& origin : batch.taken)
            list.push_back(origin.item);
        if (!MailItemsKeptForWorld(list, world, batch.trans))
        {
            // Its contract refused (logged there): this transaction is dropped (nothing of it is written) and each item goes back to its place
            stayedOther += uint32(batch.taken.size());
            putBackAll(batch.taken, "its mail was refused");
            continue;
        }
        if (!CharacterDatabase.AsyncCommitTransaction(batch.trans).m_future.get())
        {
            // Fix batch M1: not committed, so the database still holds every item at its Shared place.  Memory is made the same again: the mails just
            // put into the mailbox are taken out (nothing of them was saved, nothing is marked for a save) and each item goes back to its exact place
            LOG_ERROR("server.mwclass", "{}: the mail of {} kept for world {} was not committed; the items go back to their Shared places", who,
                KeptCountText(batch.taken.size()), uint32(world));
            std::set<ObjectGuid::LowType> guids;
            for (KeptItemOrigin const& origin : batch.taken)
                guids.insert(origin.item->GetGUID().GetCounter());
            time_t const now = GameTime::GetGameTime().count();
            for (auto itr = m_mail.begin(); itr != m_mail.end();)
            {
                Mail* mail = *itr;
                bool const ours = std::any_of(mail->items.begin(), mail->items.end(), [&guids](MailItemInfo const& info) { return guids.count(info.item_guid) != 0; });
                if (!ours)
                {
                    ++itr;
                    continue;
                }
                if (mail->deliver_time <= now && !(mail->checked & MAIL_CHECK_MASK_READ) && unReadMails > 0)
                    --unReadMails;      // AddNewMailDeliverTime counted it
                itr = m_mail.erase(itr);
                delete mail;
            }
            for (ObjectGuid::LowType guid : guids)
                RemoveMItem(guid);
            stayedOther += uint32(batch.taken.size());
            putBackAll(batch.taken, "its mail was not committed");
            continue;
        }
        for (KeptItemOrigin const& origin : batch.taken)
            LOG_INFO("server.mwclass", "{}: item {} (entry {} x{}) of world {} left the Shared bags by the mail \"Kept in {}\"", who, origin.item->GetGUID().GetCounter(),
                origin.item->GetEntry(), origin.item->GetCount(), uint32(world), MWWorlds::GetWorldName(world));
        mailed += uint32(batch.taken.size());
        mailedByWorld[world] += uint32(batch.taken.size());
    }

    note(banked + mailed > 0, Acore::StringFormat("{}: {} of other worlds may not stay in the Shared bags here: {} to a bank tab, {} by mail, {} stayed in use, "
        "{} stayed refundable or tradeable, {} stayed otherwise", who, KeptCountText(items.size() + placeBags.size()), banked, mailed, stayedInUse, stayedRefund,
        stayedOther));
    for (std::pair<uint8 const, uint32> const& entry : bankedByTab)
        _SendCarriedChatLine(Acore::StringFormat("{} of {} {} put in your {} bank tab.", KeptCountText(entry.second),
            MWWorlds::GetWorldName(MW_WORLD_MIDGARD), entry.second == 1 ? "was" : "were", KeptBankTabName(entry.first)));
    for (std::pair<uint8 const, uint32> const& entry : mailedByWorld)
        _SendCarriedChatLine(Acore::StringFormat("{} of {} {} mailed to you: Kept in {}.", KeptCountText(entry.second), MWWorlds::GetWorldName(entry.first),
            entry.second == 1 ? "was" : "were", MWWorlds::GetWorldName(entry.first)));
    if (stayedInUse + stayedRefund == 0)
        return true;
    if (told)
        *told = true;
    return waitFor(Acore::StringFormat("{} in use, {} refundable or tradeable", KeptCountText(stayedInUse), KeptCountText(stayedRefund)));
}

// C4 step C: the arrival's walk (Player.h), from Player::Update before the arrival repair; tried again every 5 seconds until it is done
void Player::_UpdateKeptWorldItems(uint32 diff)
{
    if (m_mwKeptWorldItemsTimer > diff)
    {
        m_mwKeptWorldItemsTimer -= diff;
        return;
    }
    m_mwKeptWorldItemsTimer = 0;
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return;
    std::string wait;
    // Once the walk has told what stays at this arrival (m_mwKeptWorldItemsTold), a retry tells it at DEBUG (fix batch N1)
    if (_MoveKeptWorldItems(MapWorlds::GetWorldOfMap(GetMapId()), "arrival", &wait, &m_mwKeptWorldItemsTold))
    {
        m_mwKeptWorldItemsCheck = false;
        m_mwKeptWorldItemsWait.clear();
        return;
    }
    m_mwKeptWorldItemsTimer = 5000;
    if (wait != m_mwKeptWorldItemsWait)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateKeptWorldItems: player {} ({}) on map {}: the Shared items other worlds keep out wait ({}; looked at again in 5 s)",
            GetName(), GetGUID().GetCounter(), GetMapId(), wait);
        m_mwKeptWorldItemsWait = wait;
    }
}
