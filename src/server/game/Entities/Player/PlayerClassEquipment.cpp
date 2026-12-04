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

// MergedWorlds equipment per class (MW-DEV stage 8 chunk 8.1; MWDevNotes research 12 sections 3, 4.1, 4.2, 5.1, 5.2, 5.4 and 5.5; E:\MW\SHARED.md
// sections 10 and 11).  Each class has its own equipment: one item per group (a stock slot's number, 0 to 18; 19 Face and 20 Arms come with chunk
// 8.5).  The model (research 12 invariants E1 to E5):
//   - for each group of the current pair, the CHOICE names the class slot whose item is the active one; the active item is in the stock slot, so
//     stats, sets, procs, enchants, looks, durability and inspect stay the stock code's (D136);
//   - every other item of an active class is in that class's CONTAINER: block 2 of the world container framework (PlayerWorldEquipment.cpp), one
//     per class slot, bag byte 87 + slot; it does nothing at all (D139);
//   - a class that is not active holds nothing in memory: its set is its rows, character_world_item kind 1 keyed by the class (world, set_key =
//     class key, slot = group);
//   - in the database at every commit, character_inventory rows at bag 0, slot 0 to 18 are exactly the active items and kind 1 rows exactly every
//     other item of every class; the choice rows of the current pair (mw_character_combo_equip_choice) say who owns each stock slot.
// An item is judged by the class whose slot it is in (Player::CanClassWearItem): the class's world must be the item's (ask 8), it must have the
// group, its world's handler must allow it (MWClassWorldHandler::ClassMayWearItem) and, outside a load, the item's required level is that class's
// effective level's.
//
// The pair rows of before stage 8 (mw_character_combo_inventory) are an INBOX: the legacy import still writes worn rows there, and the placement
// below empties it into class sets (research 12 section 5.4 c): each row's item goes to its pair's class of its world, at the row's group; among the
// rows that want one free (class, group), the higher item level wins, then the lower item guid; the losers go to the bags, and to the item error
// mail only when the bags are full.  Such a mail is the item error mail: it lives 30 days (90 when the character's account is a game master's) and is
// then DELETED WITH ITS ITEMS, with no returned mail (the owner's answer Y3; MailMgr::ReturnOrDeleteOldMails never returns a mail with the game
// master stationery).
//
// The changeover (research 12 section 5.4): a character's first login with this chunk derives an owner for every worn item (the first class of its
// world that may wear it), takes off a worn item no active class may wear (ask 8, the owner's Y1: the bags, the mail when they are full), empties
// the inbox and writes the pair's choice rows and the flag MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS in ONE transaction, waited for.  Nothing changes in
// memory before it committed; if it does not commit, the character plays the session with its items where they were and the next login tries again
// (the pattern of chunk 6.2's take-over, PlayerClassSet.cpp).
//
// No path here deletes an item to settle a conflict (the coordinator's point 3): an item that cannot go where it should goes to the bags, then the
// mail, and the log says which item and why.  Every write that moves an item is a plain INSERT and a DELETE, so a conflict fails the transaction.
//
// Threads: everything here runs on the player's map thread (the switch's reload, a GM command while the maps do not update) or, at a login, on the
// thread that runs the login (the world thread's session update), before the character is in a map.  Nothing here is shared between players: the
// world handlers' answers are lookups over data fixed at startup

#include "Bag.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Language.h"
#include "Log.h"
#include "Mail.h"
#include "MailMgr.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <set>

namespace
{
    char const* const EquipGroupNames[MW_EQUIP_GROUP_COUNT] =
    {
        "head", "neck", "shoulders", "shirt", "chest", "waist", "legs", "feet", "wrists", "hands", "finger 1", "finger 2", "trinket 1", "trinket 2",
        "back", "main hand", "off hand", "ranged", "tabard", "face", "arms"
    };

    char const* GetEquipGroupName(uint8 group)
    {
        return group < MW_EQUIP_GROUP_COUNT ? EquipGroupNames[group] : "?";
    }

    char const* GetClassSlotName(uint8 classSlot)
    {
        switch (classSlot)
        {
            case MW_CLASS_SLOT_PRIMARY: return "Primary";
            case MW_CLASS_SLOT_SECONDARY: return "Secondary";
            case MW_CLASS_SLOT_BONUS: return "Bonus";
            default: return "none";
        }
    }

    // The engine's combination (PlayerClassSwitch.cpp, SwitchCombo): the Primary and the Secondary, (255, 0) for none
    struct EquipPair
    {
        uint8 primaryWorld = MW_CLASS_WORLD_NONE;
        uint32 primaryKey = 0;
        uint8 secondaryWorld = MW_CLASS_WORLD_NONE;
        uint32 secondaryKey = 0;
    };

    EquipPair GetCurrentEquipPair(MWClassSet const& classSet)
    {
        EquipPair pair;
        MWActiveClass const& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
        MWActiveClass const& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];
        pair.primaryWorld = primary.IsSet() ? primary.cls.world : uint8(MW_CLASS_WORLD_NONE);
        pair.primaryKey = primary.IsSet() ? primary.key : 0;
        pair.secondaryWorld = secondary.IsSet() ? secondary.cls.world : uint8(MW_CLASS_WORLD_NONE);
        pair.secondaryKey = secondary.IsSet() ? secondary.key : 0;
        return pair;
    }

    uint8 BindEquipPair(CharacterDatabasePreparedStatement* stmt, uint8 index, ObjectGuid::LowType lowGuid, EquipPair const& pair)
    {
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, pair.primaryWorld);
        stmt->SetData(index++, pair.primaryKey);
        stmt->SetData(index++, pair.secondaryWorld);
        stmt->SetData(index++, pair.secondaryKey);
        return index;
    }

    // Where a placed item is now (in the database) and where it goes
    enum EquipPlaceFrom : uint8
    {
        EQUIP_FROM_STOCK_ROW,       // A held item: its character_inventory row at bag 0, its stock slot
        EQUIP_FROM_CLASS_ROW,       // A kind 1 row of an active class that cannot stay where it is (or is to become active)
        EQUIP_FROM_INBOX            // A mw_character_combo_inventory row
    };

    enum EquipPlaceTo : uint8
    {
        EQUIP_TO_NONE,
        EQUIP_TO_STOCK,             // Worn in stock slot toGroup, the active item of its class (toClassSlot)
        EQUIP_TO_CONTAINER,         // In the container of active class slot toClassSlot at toGroup
        EQUIP_TO_ROW,               // A kind 1 row of a class that is not active (toWorld, toKey, toGroup); the object is dropped from memory
        EQUIP_TO_BAGS,              // The carried bags at (toBag, toBagSlot)
        EQUIP_TO_MAIL               // The item error mail number mailIndex
    };

    struct EquipPlacement
    {
        Item* item = nullptr;
        uint32 itemGuid = 0;                        // Kept for the log once the object may be gone (a row of a class that is not active)
        uint32 itemEntry = 0;
        uint8 from = EQUIP_FROM_STOCK_ROW;
        uint8 fromSlot = 0;                         // The stock slot (held) or the group (a class row, an inbox row)
        uint8 fromWorld = 0;                        // A class row's class
        uint32 fromKey = 0;
        uint8 heldReason = 0;
        int8 heldOwnerSlot = -1;                    // A held item's owner class slot at the time it was held (-1: none)
        EquipPair inboxPair;                        // An inbox row's pair
        uint8 to = EQUIP_TO_NONE;
        int8 toClassSlot = -1;
        uint8 toWorld = 0;
        uint32 toKey = 0;
        uint8 toGroup = 0;
        uint8 toBag = 0;
        uint8 toBagSlot = 0;
        uint32 mailIndex = 0;
        std::string why;
    };

    std::string DescribeItem(Item const* item)
    {
        return Acore::StringFormat("item {} (entry {})", item->GetGUID().GetCounter(), item->GetEntry());
    }

    char const* GetPlaceFromText(uint8 from)
    {
        switch (from)
        {
            case EQUIP_FROM_STOCK_ROW: return "a stock slot";
            case EQUIP_FROM_CLASS_ROW: return "a class set row";
            default: return "the inbox";
        }
    }

    std::string GetPlaceToText(EquipPlacement const& placement)
    {
        switch (placement.to)
        {
            case EQUIP_TO_STOCK: return Acore::StringFormat("worn in stock slot {} ({}) as the {} class's", uint32(placement.toGroup), GetEquipGroupName(placement.toGroup),
                GetClassSlotName(uint8(placement.toClassSlot)));
            case EQUIP_TO_CONTAINER: return Acore::StringFormat("the {} class's container (bag {}) at group {} ({})", GetClassSlotName(uint8(placement.toClassSlot)),
                uint32(Player::GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(placement.toClassSlot + 1))), uint32(placement.toGroup), GetEquipGroupName(placement.toGroup));
            case EQUIP_TO_ROW: return Acore::StringFormat("a kind 1 row of class ({}, {}) at group {} ({}), not active", uint32(placement.toWorld), placement.toKey,
                uint32(placement.toGroup), GetEquipGroupName(placement.toGroup));
            case EQUIP_TO_BAGS: return Acore::StringFormat("the bags (bag {}, slot {})", uint32(placement.toBag), uint32(placement.toBagSlot));
            case EQUIP_TO_MAIL: return Acore::StringFormat("the item error mail {} (30 days, 90 on a game master's account, then deleted with its items)", placement.mailIndex + 1);
            default: return "nowhere";
        }
    }

    // One summary line, and one line per placed item (the coordinator's conservation check reads the item lines)
    void LogClassEquipmentLoad(Player const* player, bool atLogin, bool changeover, bool committed, uint32 loaded, uint32 inactiveRows, uint32 staleRows,
        uint32 inboxRows, uint32 inboxStale, std::vector<EquipPlacement> const& placements)
    {
        uint32 counts[EQUIP_TO_MAIL + 1] = { };
        for (EquipPlacement const& placement : placements)
            ++counts[placement.to <= EQUIP_TO_MAIL ? placement.to : EQUIP_TO_NONE];
        LOG_INFO("server.mwclass", "Player::_LoadClassEquipment: player {} ({}) {}{}: {} class set items loaded into containers or placed, {} rows of classes not active left alone, "
            "{} stale class rows removed; inbox {} rows ({} stale removed); {} placed: {} worn, {} into containers, {} as rows of classes not active, {} to the bags, {} mailed{}",
            player->GetName(), player->GetGUID().GetCounter(), atLogin ? "at login" : "after a switch or a command", changeover ? " (the changeover)" : "", loaded, inactiveRows,
            staleRows, inboxRows, inboxStale, uint32(placements.size()), counts[EQUIP_TO_STOCK], counts[EQUIP_TO_CONTAINER], counts[EQUIP_TO_ROW], counts[EQUIP_TO_BAGS],
            counts[EQUIP_TO_MAIL], committed ? "" : " (NOT COMMITTED: nothing moved)");
        for (EquipPlacement const& placement : placements)
            LOG_INFO("server.mwclass", "Player::_LoadClassEquipment: player {} ({}): item {} (entry {}) from {} (slot or group {}) to {}{}: {}", player->GetName(),
                player->GetGUID().GetCounter(), placement.itemGuid, placement.itemEntry, GetPlaceFromText(placement.from), uint32(placement.fromSlot),
                GetPlaceToText(placement), committed ? "" : " (not committed)", placement.why.empty() ? std::string("-") : placement.why);
    }
}

/*static*/ uint32 Player::GetEquipGroupMaskOfItem(ItemTemplate const* proto)
{
    if (!proto)
        return 0;
    switch (proto->InventoryType)
    {
        case INVTYPE_HEAD:              return 1u << EQUIPMENT_SLOT_HEAD;
        case INVTYPE_NECK:              return 1u << EQUIPMENT_SLOT_NECK;
        case INVTYPE_SHOULDERS:         return 1u << EQUIPMENT_SLOT_SHOULDERS;
        case INVTYPE_BODY:              return 1u << EQUIPMENT_SLOT_BODY;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:              return 1u << EQUIPMENT_SLOT_CHEST;
        case INVTYPE_WAIST:             return 1u << EQUIPMENT_SLOT_WAIST;
        case INVTYPE_LEGS:              return 1u << EQUIPMENT_SLOT_LEGS;
        case INVTYPE_FEET:              return 1u << EQUIPMENT_SLOT_FEET;
        case INVTYPE_WRISTS:            return 1u << EQUIPMENT_SLOT_WRISTS;
        case INVTYPE_HANDS:             return 1u << EQUIPMENT_SLOT_HANDS;
        case INVTYPE_FINGER:            return (1u << EQUIPMENT_SLOT_FINGER1) | (1u << EQUIPMENT_SLOT_FINGER2);
        case INVTYPE_TRINKET:           return (1u << EQUIPMENT_SLOT_TRINKET1) | (1u << EQUIPMENT_SLOT_TRINKET2);
        case INVTYPE_CLOAK:             return 1u << EQUIPMENT_SLOT_BACK;
        case INVTYPE_WEAPON:            return (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND);
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_HOLDABLE:          return 1u << EQUIPMENT_SLOT_OFFHAND;
        case INVTYPE_2HWEAPON:          return (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND);    // the off hand only with Titan's Grip
        case INVTYPE_WEAPONMAINHAND:    return 1u << EQUIPMENT_SLOT_MAINHAND;
        case INVTYPE_RANGED:
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_RELIC:             return 1u << EQUIPMENT_SLOT_RANGED;
        case INVTYPE_TABARD:            return 1u << EQUIPMENT_SLOT_TABARD;
        default:                        return 0;   // bags, quivers, ammunition, anything not worn: no group (research 12 section 4.1)
    }
}

bool Player::IsItemJudgedByClass(ItemTemplate const* proto) const
{
    return m_mwClassSet.loaded && m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet() && proto && GetEquipGroupMaskOfItem(proto) != 0
        && sMWClassMgr->GetWorldHandler(proto->World) != nullptr;
}

uint32 Player::GetClassEquipmentGroupMask(uint8 classSlot) const
{
    if (classSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[classSlot].IsSet())
        return 0;
    MWActiveClass const& cls = m_mwClassSet.slots[classSlot];
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(cls.cls.world);
    return (handler ? handler->GetEquipmentGroupMask(cls.cls.id) : MW_EQUIP_GROUP_STOCK_MASK) & ((1u << MW_EQUIP_GROUP_COUNT) - 1);
}

InventoryResult Player::CanClassWearItem(uint8 classSlot, ItemTemplate const* proto, bool atLoad, uint8 group, std::string* reason) const
{
    if (!proto)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    if (classSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[classSlot].IsSet())
    {
        if (reason)
            *reason = "no class is in that slot";
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    MWActiveClass const& cls = m_mwClassSet.slots[classSlot];
    if (cls.cls.world != proto->World)
    {
        if (reason)
            *reason = Acore::StringFormat("the item is of {} and the {} class {} of {}", MWWorlds::GetWorldName(proto->World), GetClassSlotName(classSlot),
                sMWClassMgr->GetClassName(cls.cls), MWWorlds::GetWorldName(cls.cls.world));
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    uint32 const wanted = group < MW_EQUIP_GROUP_COUNT ? (1u << group) : 0xFFFFFFFFu;
    if ((GetEquipGroupMaskOfItem(proto) & GetClassEquipmentGroupMask(classSlot) & wanted) == 0)
    {
        if (reason)
            *reason = Acore::StringFormat("the {} class {} has no slot it fits", GetClassSlotName(classSlot), sMWClassMgr->GetClassName(cls.cls));
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
    {
        std::string handlerReason;
        if (!handler->ClassMayWearItem(this, cls.cls.id, proto, &handlerReason))
        {
            if (reason)
                *reason = Acore::StringFormat("the {} class {} may not wear it ({})", GetClassSlotName(classSlot), sMWClassMgr->GetClassName(cls.cls),
                    handlerReason.empty() ? std::string("its world's rule") : handlerReason);
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        }
    }
    if (!atLoad && proto->RequiredLevel > GetClassEffectiveLevel(classSlot))
    {
        if (reason)
            *reason = Acore::StringFormat("the {} class {} is below its level ({} of {})", GetClassSlotName(classSlot), sMWClassMgr->GetClassName(cls.cls),
                uint32(GetClassEffectiveLevel(classSlot)), uint32(proto->RequiredLevel));
        return EQUIP_ERR_CANT_EQUIP_LEVEL_I;
    }
    return EQUIP_ERR_OK;
}

uint8 Player::GetEquipmentChoice(uint8 group) const
{
    return group < MW_EQUIP_GROUP_COUNT ? m_mwClassSet.equipChoice[group] : uint8(MW_EQUIP_CHOICE_NONE);
}

bool Player::IsEquipmentChoiceStored(uint8 group) const
{
    return group < MW_EQUIP_GROUP_COUNT && (m_mwClassSet.equipChoiceStoredMask & (1u << group)) != 0;
}

Item* Player::GetClassContainerItem(uint8 classSlot, uint8 group) const
{
    Bag* container = _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1));
    return container ? container->GetItemByPos(group) : nullptr;
}

Bag* Player::_GetOrCreateClassContainer(uint8 classSlot)
{
    if (classSlot >= MAX_MW_CLASS_SLOTS)
        return nullptr;
    return _CreateWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1));
}

// As _AttachWorldEquipmentItem stores into a container: kept out of the save queue while it is stored, then queued only when its row needs writing
void Player::_StoreInClassContainer(uint8 classSlot, uint8 group, Item* item, bool rowChanged)
{
    Bag* container = _GetOrCreateClassContainer(classSlot);
    if (!container || !item)
        return;
    ItemUpdateState state = item->GetState();
    item->SetContainer(nullptr);
    item->SetSlot(NULL_SLOT);
    ItemPosCountVec dest;
    dest.push_back(ItemPosCount((uint16(Player::GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1))) << 8) | group, item->GetCount()));
    bool wasQueueBlocked = m_itemUpdateQueueBlocked;
    m_itemUpdateQueueBlocked = true;
    Item* stored = StoreItem(dest, item, true);
    m_itemUpdateQueueBlocked = wasQueueBlocked;
    if (!stored)
        return;
    stored->FSetState(state);
    if (rowChanged || state != ITEM_UNCHANGED)
        stored->SetState(ITEM_CHANGED, this);
}

void Player::_SendClassEquipChatLine(std::string const& text)
{
    m_mwEquipChatLines.push_back(text);
}

// Every item object this character holds: the player slots (bags with what they hold), the world bank pages not in the slots, every world and
// class container, the world equipment sets put away, the mail and the items a load holds
bool Player::_IsItemGuidLoadedAnywhere(ObjectGuid::LowType itemGuid) const
{
    auto inBag = [itemGuid](Item const* item) -> bool
    {
        if (!item)
            return false;
        if (item->GetGUID().GetCounter() == itemGuid)
            return true;
        if (Bag const* bag = const_cast<Item*>(item)->ToBag())
            for (uint32 i = 0; i < bag->GetBagSize(); ++i)
                if (Item const* inner = bag->GetItemByPos(uint8(i)))
                    if (inner->GetGUID().GetCounter() == itemGuid)
                        return true;
        return false;
    };
    for (uint32 slot = 0; slot < PLAYER_SLOT_END; ++slot)
        if (inBag(m_items[slot]))
            return true;
    for (Item* bag : _GetHiddenBankBags())
        if (inBag(bag))
            return true;
    for (Bag* container : _GetWorldContainers())
        if (inBag(container))
            return true;
    for (uint8 world = 1; world <= WORLD_CONTAINER_WORLD_COUNT; ++world)
        for (auto const& setPair : m_worldEquipmentSets[world])
            for (Item* item : setPair.second.Items)
                if (item && item->GetGUID().GetCounter() == itemGuid)
                    return true;
    if (mMitems.find(itemGuid) != mMitems.end())
        return true;
    for (MWHeldEquipItem const& held : m_mwHeldEquipItems)
        if (held.item && held.item->GetGUID().GetCounter() == itemGuid)
            return true;
    return false;
}

// Login step 1 (research 12 section 5.1): the stored choices of the current pair.  A stored choice that names an empty class slot, or one whose class
// has no such group, is dropped and derived again (section 5.5)
void Player::_LoadClassEquipChoices(PreparedQueryResult result)
{
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        m_mwClassSet.equipChoice[g] = MW_EQUIP_CHOICE_NONE;
    m_mwClassSet.equipChoiceStoredMask = 0;
    m_mwClassSet.equipChoiceDirty = false;
    if (!m_mwClassSet.loaded || !result)
        return;

    EquipPair const pair = GetCurrentEquipPair(m_mwClassSet);
    do
    {
        Field* fields = result->Fetch();
        if (fields[0].Get<uint8>() != pair.primaryWorld || fields[1].Get<uint32>() != pair.primaryKey || fields[2].Get<uint8>() != pair.secondaryWorld
            || fields[3].Get<uint32>() != pair.secondaryKey)
            continue;
        uint8 const group = fields[4].Get<uint8>();
        uint8 const choice = fields[5].Get<uint8>();
        if (group >= MW_EQUIP_GROUP_COUNT)
            continue;
        if (choice > MAX_MW_CLASS_SLOTS || (choice != MW_EQUIP_CHOICE_NONE && (GetClassEquipmentGroupMask(uint8(choice - 1)) & (1u << group)) == 0))
        {
            LOG_INFO("server.mwclass", "Player::_LoadClassEquipChoices: player {} ({}): the stored choice {} of group {} ({}) names a class slot that is empty or has no such group; it is derived again",
                GetName(), GetGUID().GetCounter(), uint32(choice), uint32(group), GetEquipGroupName(group));
            m_mwClassSet.equipChoiceDirty = true;
            continue;
        }
        m_mwClassSet.equipChoice[group] = choice;
        m_mwClassSet.equipChoiceStoredMask |= 1u << group;
    } while (result->NextRow());
}

// The current pair's rows: deleted and written again, one per group that some active class has (a group no class has gets no row, so it is derived
// again when a class with it comes)
void Player::_AppendClassEquipChoices(CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    EquipPair const pair = GetCurrentEquipPair(m_mwClassSet);
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_CHOICES_OF_PAIR);
    BindEquipPair(stmt, 0, lowGuid, pair);
    trans->Append(stmt);
    uint32 groupsOfClasses = 0;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        groupsOfClasses |= GetClassEquipmentGroupMask(n);
    uint32 written = 0;
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        if ((groupsOfClasses & (1u << g)) == 0)
            continue;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_EQUIP_CHOICE);
        uint8 index = BindEquipPair(stmt, 0, lowGuid, pair);
        stmt->SetData(index++, g);
        stmt->SetData(index++, m_mwClassSet.equipChoice[g]);
        trans->Append(stmt);
        written |= 1u << g;
    }
    m_mwClassSet.equipChoiceStoredMask = written;
    m_mwClassSet.equipChoiceDirty = false;
}

void Player::_SaveClassEquipChoices(CharacterDatabaseTransaction trans)
{
    if (!m_mwClassSet.loaded || !m_mwClassSet.equipChoiceDirty || !m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet())
        return;
    _AppendClassEquipChoices(trans);
}

bool Player::_ResolveLoadedEquipOwner(uint8 slot, Item* item)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || slot >= EQUIPMENT_SLOT_END)
        return false;
    uint8 const choice = m_mwClassSet.equipChoice[slot];
    if (choice != MW_EQUIP_CHOICE_NONE && CanClassWearItem(uint8(choice - 1), proto, true, slot) == EQUIP_ERR_OK)
        return true;
    // A stored owner that refuses it: held, and placed by the list (research 12 section 5.1 step 4: another class of its world first)
    if (choice != MW_EQUIP_CHOICE_NONE && IsEquipmentChoiceStored(slot))
        return false;
    // Rule 1 of section 3.4: the first class slot, in the order Primary, Secondary, Bonus, whose class is of the item's world, has the group and
    // may wear the item
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        if (CanClassWearItem(n, proto, true, slot) != EQUIP_ERR_OK)
            continue;
        m_mwClassSet.equipChoice[slot] = uint8(n + 1);
        m_mwClassSet.equipChoiceStoredMask &= ~(1u << slot);
        m_mwClassSet.equipChoiceDirty = true;
        return true;
    }
    return false;
}

void Player::_HoldClassEquipItem(Item* item, uint8 fromSlot, uint8 reason)
{
    MWHeldEquipItem held;
    held.item = item;
    held.fromSlot = fromSlot;
    held.reason = reason;
    item->SetContainer(nullptr);
    item->SetSlot(NULL_SLOT);
    m_mwHeldEquipItems.push_back(held);
    LOG_INFO("server.mwclass", "Player::_HoldClassEquipItem: player {} ({}): {} in stock slot {} ({}) is held for placement: {}", GetName(), GetGUID().GetCounter(),
        DescribeItem(item), uint32(fromSlot), GetEquipGroupName(fromSlot), reason == MW_HELD_EQUIP_NO_OWNER ? "no active class of its world may wear it there"
        : "its class may wear it, but the stock rules refused it there");
}

void Player::_OnStockSlotEquipped(uint8 slot, Item* item)
{
    if (slot >= EQUIPMENT_SLOT_END || !item || !IsItemJudgedByClass(item->GetTemplate()))
        return;
    ItemTemplate const* proto = item->GetTemplate();
    uint8 const choice = m_mwClassSet.equipChoice[slot];
    if (choice != MW_EQUIP_CHOICE_NONE && CanClassWearItem(uint8(choice - 1), proto, true, slot) == EQUIP_ERR_OK)
        return;
    // D142 and Y11: an item equipped into a place whose chosen class may not wear it makes the first class that may the chosen one (Player::CanEquipItem
    // lets that happen only for an empty stock slot or a group with no choice)
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        // Never a class that already holds a container item for this group (one item per class and group, E2; Player::CanEquipItem's same test)
        if (CanClassWearItem(n, proto, true, slot) != EQUIP_ERR_OK || GetClassContainerItem(n, slot))
            continue;
        LOG_INFO("server.mwclass", "Player::_OnStockSlotEquipped: player {} ({}): {} equipped in stock slot {} ({}): the {} class is now the chosen one there (was choice {})",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(slot), GetEquipGroupName(slot), GetClassSlotName(n), uint32(choice));
        m_mwClassSet.equipChoice[slot] = uint8(n + 1);
        m_mwClassSet.equipChoiceStoredMask &= ~(1u << slot);
        m_mwClassSet.equipChoiceDirty = true;
        return;
    }
}

void Player::_DeriveMissingEquipChoices()
{
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        if (m_mwClassSet.equipChoice[g] != MW_EQUIP_CHOICE_NONE || IsEquipmentChoiceStored(g))
            continue;
        uint8 choice = MW_EQUIP_CHOICE_NONE;
        // Rule 2: a class with an item for the group
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && choice == MW_EQUIP_CHOICE_NONE; ++n)
            if ((GetClassEquipmentGroupMask(n) & (1u << g)) != 0 && GetClassContainerItem(n, g))
                choice = uint8(n + 1);
        // Rule 3: a class whose world has the group
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && choice == MW_EQUIP_CHOICE_NONE; ++n)
            if ((GetClassEquipmentGroupMask(n) & (1u << g)) != 0)
                choice = uint8(n + 1);
        if (choice != MW_EQUIP_CHOICE_NONE)
        {
            m_mwClassSet.equipChoice[g] = choice;
            m_mwClassSet.equipChoiceDirty = true;
        }
    }
}

void Player::_UnloadClassEquipment()
{
    for (uint8 index = 1; index <= WORLD_CONTAINER_CLASS_SLOT_COUNT; ++index)
    {
        Bag* container = m_worldContainers[WORLD_CONTAINER_CLASS_EQUIPMENT][index];
        if (!container)
            continue;
        uint8 const address = GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, index);
        for (uint8 slot = 0; slot < WORLD_CONTAINER_SIZE; ++slot)
        {
            Item* item = container->GetItemByPos(slot);
            if (!item)
                continue;
            // As _UnloadProfileSwapItems drops a worn item: its rows are the switch's business now (its transaction 2 left them right), so it must
            // leave no trace in the save queue or the refund list
            RemoveItem(address, slot, false);
            DeleteRefundReference(item->GetGUID());
            item->RemoveFromUpdateQueueOf(this);
            if (item->IsInWorld())
            {
                item->RemoveFromWorld();
                item->DestroyForPlayer(this);
            }
            delete item;
        }
        if (container->IsInWorld())
        {
            container->RemoveFromWorld();
            container->DestroyForPlayer(this);
        }
        delete container;
        m_worldContainers[WORLD_CONTAINER_CLASS_EQUIPMENT][index] = nullptr;
    }
}

void Player::_LoadClassEquipment(PreparedQueryResult classItems, PreparedQueryResult inbox, bool atLogin, uint32 timeDiff, std::vector<Item*>* equippedOut)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    if (!m_mwClassSet.loaded || !m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet())
    {
        // No class set (a character being created): nothing is judged by class, and a held item cannot exist.  Should one, it goes back where it was
        for (MWHeldEquipItem const& held : m_mwHeldEquipItems)
            QuickEquipItem(uint16(INVENTORY_SLOT_BAG_0) << 8 | held.fromSlot, held.item);
        m_mwHeldEquipItems.clear();
        return;
    }

    bool const changeover = atLogin && (m_mwClassSet.flags & MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) == 0;
    uint32 const zoneId = GetZoneId();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    std::vector<EquipPlacement> placements;

    // 1. The containers of the filled class slots (a reload made them none: _UnloadClassEquipment)
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (m_mwClassSet.slots[n].IsSet())
            _GetOrCreateClassContainer(n);

    // 2. The class sets of the active classes (login step 4).  Rows of classes that are not active are skipped and left alone
    struct LoadedClassItem
    {
        Item* item;
        uint8 classSlot;
        uint8 group;
    };
    std::vector<LoadedClassItem> loadedClassItems;
    uint32 inactiveRows = 0;
    uint32 staleRows = 0;
    if (classItems)
    {
        m_itemUpdateQueueBlocked = true;
        do
        {
            Field* fields = classItems->Fetch();
            uint8 const world = fields[11].Get<uint8>();
            uint8 const group = fields[12].Get<uint8>();
            ObjectGuid::LowType const itemGuid = fields[13].Get<uint32>();
            uint32 const key = fields[15].Get<uint32>();
            int8 classSlot = -1;
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
                if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls.world == world && m_mwClassSet.slots[n].key == key)
                    classSlot = int8(n);
            if (classSlot < 0)
            {
                ++inactiveRows;
                continue;
            }

            // An item is in one place only: already loaded from elsewhere, the class row is stale (the framework's rule, _LoadWorldEquipment)
            bool alsoLoadedHere = false;
            for (LoadedClassItem const& loaded : loadedClassItems)
                if (loaded.item->GetGUID().GetCounter() == itemGuid)
                    alsoLoadedHere = true;
            if (alsoLoadedHere || _IsItemGuidLoadedAnywhere(itemGuid))
            {
                LOG_ERROR("entities.player", "Player::_LoadClassEquipment: player {} ({}) has item {} in the set of class ({}, {}) group {} that is also elsewhere. Removing the class row.",
                    GetName(), lowGuid, itemGuid, uint32(world), key, uint32(group));
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, itemGuid);
                trans->Append(stmt);
                ++staleRows;
                continue;
            }

            Item* item = _LoadItem(trans, zoneId, timeDiff, fields);
            if (!item)
            {
                // Gone for good (no template, limited to another zone, a holiday over): _LoadItem deleted the item, and its row goes with it
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, itemGuid);
                trans->Append(stmt);
                continue;
            }
            item->SetContainer(nullptr);
            item->SetSlot(NULL_SLOT);
            item->FSetState(ITEM_UNCHANGED);
            loadedClassItems.push_back({ item, uint8(classSlot), group });
        } while (classItems->NextRow());
        m_itemUpdateQueueBlocked = false;
    }

    // The choices of the groups that have none yet: rules 2 and 3 (a class with an item in the group, else a class with the group).  The loaded rows
    // count as the classes' items here (they are not in the containers yet)
    if (classItems)
    {
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        {
            if (m_mwClassSet.equipChoice[g] != MW_EQUIP_CHOICE_NONE || IsEquipmentChoiceStored(g))
                continue;
            if (g < EQUIPMENT_SLOT_END && m_items[g])
                continue;   // A worn item's owner was set when it was loaded; a held one's place is worked out below
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && m_mwClassSet.equipChoice[g] == MW_EQUIP_CHOICE_NONE; ++n)
                for (LoadedClassItem const& loaded : loadedClassItems)
                    if (loaded.classSlot == n && loaded.group == g && (GetClassEquipmentGroupMask(n) & (1u << g)) != 0)
                        m_mwClassSet.equipChoice[g] = uint8(n + 1);
        }
    }
    _DeriveMissingEquipChoices();

    // Each loaded row: in its class's container at its group; the active item of its group when its class is the chosen one there and the stock slot
    // is empty (E1); anywhere else (a group the class lacks or the item does not fit, a second item for one group) it is placed by the list below.
    // Stage 8 chunk 8.2 (invariant E2 with the worlds' real answers): a row whose class may not wear its item at all (a class mask a convert changed,
    // or an item 8.1's changeover filed under the Secondary by the default answer) goes where a held item with no owner goes: another active class of
    // its world that may wear it, else the bags, else the mail, in this load's one transaction
    for (LoadedClassItem const& loaded : loadedClassItems)
    {
        ItemTemplate const* proto = loaded.item->GetTemplate();
        uint8 const n = loaded.classSlot;
        uint8 const g = loaded.group;
        bool const classMayWear = CanClassWearItem(n, proto, true) == EQUIP_ERR_OK;
        bool const fits = classMayWear && g < MW_EQUIP_GROUP_COUNT && (GetClassEquipmentGroupMask(n) & (1u << g)) != 0 && (GetEquipGroupMaskOfItem(proto) & (1u << g)) != 0;
        bool const chosen = fits && m_mwClassSet.equipChoice[g] == n + 1 && g < EQUIPMENT_SLOT_END;
        if (fits && !chosen && !GetClassContainerItem(n, g))
        {
            _StoreInClassContainer(n, g, loaded.item, false);
            continue;
        }
        EquipPlacement placement;
        placement.item = loaded.item;
        placement.itemGuid = loaded.item->GetGUID().GetCounter();
        placement.itemEntry = loaded.item->GetEntry();
        placement.from = EQUIP_FROM_CLASS_ROW;
        placement.fromSlot = g;
        placement.fromWorld = m_mwClassSet.slots[n].cls.world;
        placement.fromKey = m_mwClassSet.slots[n].key;
        placement.heldOwnerSlot = int8(n);
        if (chosen && !m_items[g])
            placement.heldReason = 0;   // To become the active item (below)
        else
            placement.heldReason = classMayWear ? MW_HELD_EQUIP_REFUSED : MW_HELD_EQUIP_NO_OWNER;    // NO_OWNER: never back into its own class's container (4b's (b))
        placement.why = !classMayWear ? "its class may not wear it (its world's rule)" : !fits ? "its group is not one its class has or the item fits"
            : (chosen ? "its class is the chosen one there" : "a second item for one group");
        placements.push_back(placement);
    }

    // The held items (login step 3, the switch's reload): out of their stock slots, placed below
    for (MWHeldEquipItem const& held : m_mwHeldEquipItems)
    {
        EquipPlacement placement;
        placement.item = held.item;
        placement.itemGuid = held.item->GetGUID().GetCounter();
        placement.itemEntry = held.item->GetEntry();
        placement.from = EQUIP_FROM_STOCK_ROW;
        placement.fromSlot = held.fromSlot;
        placement.heldReason = held.reason;
        uint8 const choice = held.fromSlot < MW_EQUIP_GROUP_COUNT ? m_mwClassSet.equipChoice[held.fromSlot] : 0;
        placement.heldOwnerSlot = (held.reason == MW_HELD_EQUIP_REFUSED && choice != MW_EQUIP_CHOICE_NONE) ? int8(choice - 1) : int8(-1);
        placement.why = held.reason == MW_HELD_EQUIP_NO_OWNER ? "no active class of its world may wear it" : "its class may wear it, but not there now";
        placements.push_back(placement);
    }
    m_mwHeldEquipItems.clear();

    // 3. The inbox (research 12 section 5.4 c)
    uint32 inboxStale = 0;
    uint32 inboxRows = 0;
    if (inbox)
    {
        m_itemUpdateQueueBlocked = true;
        do
        {
            Field* fields = inbox->Fetch();
            ++inboxRows;
            ObjectGuid::LowType const itemGuid = fields[13].Get<uint32>();
            bool alsoHere = false;
            for (EquipPlacement const& placement : placements)
                if (placement.item->GetGUID().GetCounter() == itemGuid)
                    alsoHere = true;
            if (alsoHere || _IsItemGuidLoadedAnywhere(itemGuid))
            {
                // The item is somewhere already: the inbox row is stale and goes; the item stays where it is
                LOG_ERROR("entities.player", "Player::_LoadClassEquipment: player {} ({}) has item {} in the inbox (mw_character_combo_inventory) that is also elsewhere. Removing the inbox row; the item stays where it is.",
                    GetName(), lowGuid, itemGuid);
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_INBOX_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, itemGuid);
                trans->Append(stmt);
                ++inboxStale;
                continue;
            }
            Item* item = _LoadItem(trans, zoneId, timeDiff, fields);
            if (!item)
            {
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_INBOX_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, itemGuid);
                trans->Append(stmt);
                continue;
            }
            item->SetContainer(nullptr);
            item->SetSlot(NULL_SLOT);
            item->FSetState(ITEM_UNCHANGED);
            EquipPlacement placement;
            placement.item = item;
            placement.itemGuid = itemGuid;
            placement.itemEntry = item->GetEntry();
            placement.from = EQUIP_FROM_INBOX;
            placement.fromSlot = fields[12].Get<uint8>();
            placement.inboxPair.primaryWorld = fields[11].Get<uint8>();
            placement.inboxPair.primaryKey = fields[15].Get<uint32>();
            placement.inboxPair.secondaryWorld = fields[16].Get<uint8>();
            placement.inboxPair.secondaryKey = fields[17].Get<uint32>();
            placements.push_back(placement);
        } while (inbox->NextRow());
        m_itemUpdateQueueBlocked = false;
    }

    // 4. Where each goes.  The occupancy: an active class's group is taken when its item is the active one there (the stock slot holds an item and the
    // choice names it) or its container holds one; an inactive class's when it has a kind 1 row there (read now, only when the inbox needs it), and
    // either once something below was given that place
    std::set<std::tuple<uint8, uint32, uint8>> takenRows;      // (world, class key, group) of the classes that are not active
    bool inboxPresent = false;
    for (EquipPlacement const& placement : placements)
        if (placement.from == EQUIP_FROM_INBOX)
            inboxPresent = true;
    if (inboxPresent)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_KEYS);
        stmt->SetData(0, lowGuid);
        if (PreparedQueryResult keys = CharacterDatabase.Query(stmt))
        {
            do
            {
                Field* fields = keys->Fetch();
                takenRows.emplace(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>());
            } while (keys->NextRow());
        }
    }
    bool stockTaken[EQUIPMENT_SLOT_END] = { };
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
        stockTaken[g] = m_items[g] != nullptr;
    bool containerTaken[MAX_MW_CLASS_SLOTS][MW_EQUIP_GROUP_COUNT] = { };
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
            containerTaken[n][g] = GetClassContainerItem(n, g) != nullptr;
    std::set<std::pair<uint8, uint8>> bagsTaken;
    uint32 mailCount = 0;
    uint32 itemsInLastMail = MAX_MAIL_ITEMS;

    auto classHasItemAt = [&](uint8 n, uint8 g) -> bool
    {
        return containerTaken[n][g] || (g < EQUIPMENT_SLOT_END && stockTaken[g] && m_mwClassSet.equipChoice[g] == n + 1);
    };

    // The stock equip of a placed item into stock slot g by its class n: the stock rules with no level test (a class's own gear going back on, D7)
    auto canActivate = [&](Item* item, uint8 n, uint8 g) -> bool
    {
        if (g >= EQUIPMENT_SLOT_END || stockTaken[g])
            return false;
        uint8 const oldChoice = m_mwClassSet.equipChoice[g];
        m_mwClassSet.equipChoice[g] = uint8(n + 1);
        uint16 dest = 0;
        bool const wasSuspended = _equipLevelCheckSuspended;
        _equipLevelCheckSuspended = true;
        InventoryResult result = CanEquipItem(g, dest, item, false, false);
        _equipLevelCheckSuspended = wasSuspended;
        m_mwClassSet.equipChoice[g] = oldChoice;
        return result == EQUIP_ERR_OK && (dest & 255) == g;
    };

    auto toBagsOrMail = [&](EquipPlacement& placement)
    {
        // The backpack, then each bag, an empty place the item may go (no stacking: worn gear)
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END && placement.to == EQUIP_TO_NONE; ++slot)
        {
            if (GetItemByPos(INVENTORY_SLOT_BAG_0, slot) || bagsTaken.count({ uint8(INVENTORY_SLOT_BAG_0), slot }))
                continue;
            ItemPosCountVec dest;
            if (CanStoreItem(INVENTORY_SLOT_BAG_0, slot, dest, placement.item, false) == EQUIP_ERR_OK)
            {
                placement.to = EQUIP_TO_BAGS;
                placement.toBag = INVENTORY_SLOT_BAG_0;
                placement.toBagSlot = slot;
            }
        }
        for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END && placement.to == EQUIP_TO_NONE; ++bag)
        {
            Bag* pBag = GetBagByPos(bag);
            if (!pBag)
                continue;
            for (uint8 slot = 0; slot < pBag->GetBagSize() && placement.to == EQUIP_TO_NONE; ++slot)
            {
                if (pBag->GetItemByPos(slot) || bagsTaken.count({ bag, slot }))
                    continue;
                ItemPosCountVec dest;
                if (CanStoreItem(bag, slot, dest, placement.item, false) == EQUIP_ERR_OK)
                {
                    placement.to = EQUIP_TO_BAGS;
                    placement.toBag = bag;
                    placement.toBagSlot = slot;
                }
            }
        }
        if (placement.to == EQUIP_TO_BAGS)
        {
            bagsTaken.insert({ placement.toBag, placement.toBagSlot });
            return;
        }
        // The last resort: the item error mail, twelve items a mail
        if (itemsInLastMail >= MAX_MAIL_ITEMS)
        {
            ++mailCount;
            itemsInLastMail = 0;
        }
        ++itemsInLastMail;
        placement.to = EQUIP_TO_MAIL;
        placement.mailIndex = mailCount - 1;
    };

    // 4a. Rows of active classes that become the active item of their group (the class is chosen there and the stock slot is empty)
    for (EquipPlacement& placement : placements)
    {
        if (placement.from != EQUIP_FROM_CLASS_ROW || placement.heldReason != 0)
            continue;
        uint8 const n = uint8(placement.heldOwnerSlot);
        uint8 const g = placement.fromSlot;
        if (canActivate(placement.item, uint8(n), g))
        {
            placement.to = EQUIP_TO_STOCK;
            placement.toClassSlot = int8(n);
            placement.toGroup = g;
            stockTaken[g] = true;
        }
        else
            placement.heldReason = MW_HELD_EQUIP_REFUSED;
    }

    // 4b. The held items and the class rows that cannot stay (research 12 section 5.1 step 4, (a) to (e))
    for (EquipPlacement& placement : placements)
    {
        if (placement.to != EQUIP_TO_NONE || placement.from == EQUIP_FROM_INBOX)
            continue;
        ItemTemplate const* proto = placement.item->GetTemplate();
        uint8 const g = placement.fromSlot;
        // (a) another active class of its world may wear it and has nothing in that group: it is worn again, and that class is the chosen one there
        if (placement.from == EQUIP_FROM_STOCK_ROW && g < EQUIPMENT_SLOT_END)
        {
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && placement.to == EQUIP_TO_NONE; ++n)
            {
                if (CanClassWearItem(n, proto, true, g) != EQUIP_ERR_OK || classHasItemAt(n, g) || !canActivate(placement.item, n, g))
                    continue;
                placement.to = EQUIP_TO_STOCK;
                placement.toClassSlot = int8(n);
                placement.toGroup = g;
                stockTaken[g] = true;
                m_mwClassSet.equipChoice[g] = uint8(n + 1);
                m_mwClassSet.equipChoiceStoredMask &= ~(1u << g);
                m_mwClassSet.equipChoiceDirty = true;
                placement.why += Acore::StringFormat("; worn again as the {} class's", GetClassSlotName(n));
            }
        }
        // (b) its owner's item that cannot be active: the owner's container at a group it fits (its own first), and the choice of the old group none
        if (placement.to == EQUIP_TO_NONE && placement.heldOwnerSlot >= 0 && placement.heldReason == MW_HELD_EQUIP_REFUSED)
        {
            uint8 const n = uint8(placement.heldOwnerSlot);
            uint32 const fitting = GetEquipGroupMaskOfItem(proto) & GetClassEquipmentGroupMask(n);
            for (uint8 pass = 0; pass < 2 && placement.to == EQUIP_TO_NONE; ++pass)
            {
                for (uint8 h = 0; h < MW_EQUIP_GROUP_COUNT && placement.to == EQUIP_TO_NONE; ++h)
                {
                    if ((fitting & (1u << h)) == 0 || (pass == 0) != (h == g) || containerTaken[n][h])
                        continue;
                    // Where the class is the chosen one its item has to be the active one: only its own group, while that stock slot is empty (its
                    // choice then becomes none, as a two-hander leaves the off hand, D144)
                    if (m_mwClassSet.equipChoice[h] == n + 1 && (h != g || (h < EQUIPMENT_SLOT_END && stockTaken[h])))
                        continue;
                    placement.to = EQUIP_TO_CONTAINER;
                    placement.toClassSlot = int8(n);
                    placement.toGroup = h;
                    containerTaken[n][h] = true;
                }
            }
            if (placement.to == EQUIP_TO_CONTAINER && placement.toGroup == g && m_mwClassSet.equipChoice[g] == n + 1)
            {
                m_mwClassSet.equipChoice[g] = MW_EQUIP_CHOICE_NONE;
                m_mwClassSet.equipChoiceStoredMask &= ~(1u << g);
                m_mwClassSet.equipChoiceDirty = true;
            }
            if (placement.to == EQUIP_TO_CONTAINER)
                placement.why += Acore::StringFormat("; kept in the {} class's container at {}", GetClassSlotName(n), GetEquipGroupName(placement.toGroup));
        }
        // (c) a class of its world may wear it and has a free group it fits, where it is not the chosen class: that class's container
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && placement.to == EQUIP_TO_NONE; ++n)
        {
            if (CanClassWearItem(n, proto, true) != EQUIP_ERR_OK)
                continue;
            uint32 const fitting = GetEquipGroupMaskOfItem(proto) & GetClassEquipmentGroupMask(n);
            for (uint8 h = 0; h < MW_EQUIP_GROUP_COUNT && placement.to == EQUIP_TO_NONE; ++h)
            {
                if ((fitting & (1u << h)) == 0 || containerTaken[n][h] || m_mwClassSet.equipChoice[h] == n + 1)
                    continue;
                placement.to = EQUIP_TO_CONTAINER;
                placement.toClassSlot = int8(n);
                placement.toGroup = h;
                containerTaken[n][h] = true;
                placement.why += Acore::StringFormat("; put in the {} class's container at {}", GetClassSlotName(n), GetEquipGroupName(h));
            }
        }
        // (d) the bags, (e) the mail
        if (placement.to == EQUIP_TO_NONE)
            toBagsOrMail(placement);
    }

    // 4c. The inbox: each row's target class (by the item's world, from the row's pair) and group; among the rows that want one free place, the higher
    // item level wins, then the lower item guid; the rest go to the bags, else the mail
    struct InboxTarget
    {
        bool has = false;
        uint8 world = 0;
        uint32 key = 0;
        uint16 classId = 0;
        int8 activeSlot = -1;
    };
    std::vector<InboxTarget> targets(placements.size());
    std::vector<std::size_t> inboxOrder;
    for (std::size_t i = 0; i < placements.size(); ++i)
    {
        EquipPlacement& placement = placements[i];
        if (placement.from != EQUIP_FROM_INBOX)
            continue;
        inboxOrder.push_back(i);
        ItemTemplate const* proto = placement.item->GetTemplate();
        uint8 const g = placement.fromSlot;
        if (g == LIGHT_SOURCE_SLOT || g >= MW_EQUIP_GROUP_COUNT || (GetEquipGroupMaskOfItem(proto) & (1u << g)) == 0)
        {
            placement.why = g == LIGHT_SOURCE_SLOT ? "a light source row (the light source slot is the character's, D148)" : "its row's slot is not a group the item fits";
            continue;
        }
        EquipPair const& pair = placement.inboxPair;
        MWClassId const primary(pair.primaryWorld, uint16(pair.primaryKey));
        MWClassId const secondary = pair.secondaryWorld != MW_CLASS_WORLD_NONE ? MWClassId(pair.secondaryWorld, uint16(pair.secondaryKey)) : MWClassId();
        MWClassId const bonus = sMWClassMgr->GetBonusClass(primary, secondary);
        // The candidates in the specification's order: an Azeroth item to the pair's WoW class (the Primary, else a WoW Secondary); a Norrath item to the
        // pair's EverQuest Secondary when it may wear it, else the Bonus, else the Secondary.  Generally: the classes of the item's world, Azeroth's
        // Primary first, every other world's Secondary first, the first that may wear it, else the first of the world
        std::vector<std::pair<MWClassId, uint32>> candidates;
        if (proto->World == MW_WORLD_AZEROTH)
        {
            candidates.emplace_back(primary, pair.primaryKey);
            if (secondary.IsSet())
                candidates.emplace_back(secondary, pair.secondaryKey);
        }
        else
        {
            if (secondary.IsSet())
                candidates.emplace_back(secondary, pair.secondaryKey);
            if (bonus.IsSet())
                candidates.emplace_back(bonus, uint32(bonus.id));
            candidates.emplace_back(primary, pair.primaryKey);
        }
        InboxTarget target;
        // Stage 8 chunk 8.2: only a class that may wear the item (its world's rule) is its target.  There was a second pass, "else the first class of
        // the world", for the time a world gave no answer; with both worlds answering it only filed the item under a class that may not wear it, for
        // the next load to move it again.  With no such class the item goes to the bags (below)
        for (std::pair<MWClassId, uint32> const& candidate : candidates)
        {
            if (!candidate.first.IsSet() || candidate.first.world != proto->World)
                continue;
            MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(candidate.first.world);
            uint32 const groups = handler ? handler->GetEquipmentGroupMask(candidate.first.id) : MW_EQUIP_GROUP_STOCK_MASK;
            if ((groups & (1u << g)) == 0)
                continue;
            if (handler && !handler->ClassMayWearItem(this, candidate.first.id, proto, nullptr))
                continue;
            target.has = true;
            target.world = candidate.first.world;
            target.key = candidate.second;
            target.classId = candidate.first.id;
            break;
        }
        if (!target.has)
        {
            placement.why = Acore::StringFormat("its pair ({}, {}, {}, {}) has no class of {} that has that slot and may wear it", uint32(pair.primaryWorld), pair.primaryKey, uint32(pair.secondaryWorld),
                pair.secondaryKey, MWWorlds::GetWorldName(proto->World));
            continue;
        }
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls.world == target.world && m_mwClassSet.slots[n].key == target.key)
                target.activeSlot = int8(n);
        targets[i] = target;
    }
    std::stable_sort(inboxOrder.begin(), inboxOrder.end(), [&placements](std::size_t left, std::size_t right)
    {
        ItemTemplate const* leftProto = placements[left].item->GetTemplate();
        ItemTemplate const* rightProto = placements[right].item->GetTemplate();
        if (leftProto->ItemLevel != rightProto->ItemLevel)
            return leftProto->ItemLevel > rightProto->ItemLevel;
        return placements[left].item->GetGUID().GetCounter() < placements[right].item->GetGUID().GetCounter();
    });
    for (std::size_t i : inboxOrder)
    {
        EquipPlacement& placement = placements[i];
        InboxTarget const& target = targets[i];
        uint8 const g = placement.fromSlot;
        if (target.has)
        {
            if (target.activeSlot >= 0)
            {
                uint8 const n = uint8(target.activeSlot);
                if (!classHasItemAt(n, g))
                {
                    if (m_mwClassSet.equipChoice[g] == n + 1 && g < EQUIPMENT_SLOT_END)
                    {
                        if (canActivate(placement.item, n, g))
                        {
                            placement.to = EQUIP_TO_STOCK;
                            placement.toClassSlot = int8(n);
                            placement.toGroup = g;
                            stockTaken[g] = true;
                            placement.why = Acore::StringFormat("worn as the {} class's {}", GetClassSlotName(n), GetEquipGroupName(g));
                        }
                    }
                    else
                    {
                        placement.to = EQUIP_TO_CONTAINER;
                        placement.toClassSlot = int8(n);
                        placement.toGroup = g;
                        containerTaken[n][g] = true;
                        placement.why = Acore::StringFormat("the {} class's {}, in its container (not the chosen one there)", GetClassSlotName(n), GetEquipGroupName(g));
                    }
                }
                if (placement.to == EQUIP_TO_NONE)
                    placement.why = Acore::StringFormat("the {} class already has a {} item", GetClassSlotName(n), GetEquipGroupName(g));
            }
            else if (takenRows.count({ target.world, target.key, g }) == 0)
            {
                placement.to = EQUIP_TO_ROW;
                placement.toWorld = target.world;
                placement.toKey = target.key;
                placement.toGroup = g;
                takenRows.emplace(target.world, target.key, g);
                placement.why = Acore::StringFormat("the set of class {} (not active), {}", sMWClassMgr->GetClassName(MWClassId(target.world, target.classId)), GetEquipGroupName(g));
            }
            else
                placement.why = Acore::StringFormat("class {} already has a {} item", sMWClassMgr->GetClassName(MWClassId(target.world, target.classId)), GetEquipGroupName(g));
        }
        if (placement.to == EQUIP_TO_NONE)
            toBagsOrMail(placement);
    }

    // Nothing to write and no changeover: done (the containers are filled, the choices derived; a derived choice is written at the next save)
    bool const writeChoices = changeover || m_mwClassSet.equipChoiceDirty;
    if (placements.empty() && !changeover && trans->GetSize() == 0)
    {
        LogClassEquipmentLoad(this, atLogin, changeover, true, uint32(loadedClassItems.size()), inactiveRows, staleRows, inboxRows, inboxStale, placements);
        return;
    }

    // 5. ONE transaction: every placement's rows, the choices when they changed (always at the changeover) and the flag at the changeover.  Waited for:
    // memory changes only once it committed
    std::vector<uint32> mailIds(mailCount, 0);
    for (uint32& mailId : mailIds)
        mailId = sObjectMgr->GenerateMailID();
    time_t const deliverTime = GameTime::GetGameTime().count();
    // The item error mail's life (Y3): 30 days, 90 when the character's own session is a game master's, as MailDraft::SendMailTo gives an online
    // sender's own mail; then deleted with its items (the game master stationery is never returned)
    time_t const expireTime = deliverTime + (GetSession() && GetSession()->GetSecurity() ? 90 : 30) * DAY;
    std::string const mailSubject = GetSession() ? GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM) : std::string("Not equipped item");
    std::string const mailBody = "There were problems with equipping item(s).";
    for (uint32 m = 0; m < mailCount; ++m)
    {
        uint8 index = 0;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL);
        stmt->SetData(index, mailIds[m]);
        stmt->SetData(++index, uint8(MAIL_NORMAL));
        stmt->SetData(++index, int8(MAIL_STATIONERY_GM));
        stmt->SetData(++index, uint16(0));
        stmt->SetData(++index, lowGuid);
        stmt->SetData(++index, lowGuid);
        stmt->SetData(++index, mailSubject);
        stmt->SetData(++index, mailBody);
        stmt->SetData(++index, true);
        stmt->SetData(++index, uint32(expireTime));
        stmt->SetData(++index, uint32(deliverTime));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint8(MAIL_CHECK_MASK_COPIED));
        trans->Append(stmt);
    }

    for (EquipPlacement const& placement : placements)
    {
        ObjectGuid::LowType const itemGuid = placement.item->GetGUID().GetCounter();
        // Out of where it is now
        bool const staysInStockRow = placement.from == EQUIP_FROM_STOCK_ROW && placement.to == EQUIP_TO_STOCK && placement.toGroup == placement.fromSlot;
        if (!staysInStockRow)
        {
            CharacterDatabasePreparedStatement* stmt = nullptr;
            if (placement.from == EQUIP_FROM_STOCK_ROW)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                stmt->SetData(0, itemGuid);
            }
            else if (placement.from == EQUIP_FROM_CLASS_ROW)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, itemGuid);
            }
            else
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_INBOX_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, itemGuid);
            }
            trans->Append(stmt);
        }
        // Into its new place (plain inserts)
        switch (placement.to)
        {
            case EQUIP_TO_STOCK:
            {
                if (staysInStockRow)
                    break;
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_INVENTORY_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, 0u);
                stmt->SetData(2, placement.toGroup);
                stmt->SetData(3, itemGuid);
                trans->Append(stmt);
                break;
            }
            case EQUIP_TO_CONTAINER:
            case EQUIP_TO_ROW:
            {
                uint8 const world = placement.to == EQUIP_TO_CONTAINER ? m_mwClassSet.slots[placement.toClassSlot].cls.world : placement.toWorld;
                uint32 const key = placement.to == EQUIP_TO_CONTAINER ? m_mwClassSet.slots[placement.toClassSlot].key : placement.toKey;
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_EQUIP_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, world);
                stmt->SetData(2, key);
                stmt->SetData(3, placement.toGroup);
                stmt->SetData(4, itemGuid);
                trans->Append(stmt);
                break;
            }
            case EQUIP_TO_BAGS:
            {
                Bag* pBag = placement.toBag == INVENTORY_SLOT_BAG_0 ? nullptr : GetBagByPos(placement.toBag);
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_INVENTORY_ITEM);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, pBag ? pBag->GetGUID().GetCounter() : 0u);
                stmt->SetData(2, placement.toBagSlot);
                stmt->SetData(3, itemGuid);
                trans->Append(stmt);
                break;
            }
            case EQUIP_TO_MAIL:
            {
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL_ITEM);
                stmt->SetData(0, mailIds[placement.mailIndex]);
                stmt->SetData(1, itemGuid);
                stmt->SetData(2, lowGuid);
                trans->Append(stmt);
                break;
            }
            default:
                break;
        }
    }

    uint32 const oldFlags = m_mwClassSet.flags;
    if (writeChoices)
        _AppendClassEquipChoices(trans);
    if (changeover)
    {
        m_mwClassSet.flags |= MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS;
        _AppendClassSetPersist(trans);
    }

    if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
    {
        // Nothing changed in the database.  Memory goes back to what it was: a held item into its stock slot as it was loaded, a class row's item into its
        // container where its group is free (else dropped from memory: its row is still there), an inbox item dropped from memory (its row stays)
        m_mwClassSet.flags = oldFlags;
        m_mwClassSet.equipChoiceDirty = true;
        LOG_ERROR("entities.player", "Player::_LoadClassEquipment: player {} ({}): the equipment placement{} did not commit ({} items); nothing changed in the database, {}",
            GetName(), lowGuid, changeover ? " and changeover" : "", uint32(placements.size()),
            changeover ? "the character plays this session with its items where they were and its next login tries again" : "the items stay where the database has them");
        LogClassEquipmentLoad(this, atLogin, changeover, false, uint32(loadedClassItems.size()), inactiveRows, staleRows, inboxRows, inboxStale, placements);
        for (EquipPlacement const& placement : placements)
        {
            if (placement.from == EQUIP_FROM_STOCK_ROW && !m_items[placement.fromSlot])
            {
                QuickEquipItem(uint16(INVENTORY_SLOT_BAG_0) << 8 | placement.fromSlot, placement.item);
                placement.item->FSetState(ITEM_UNCHANGED);
                if (equippedOut)
                    equippedOut->push_back(placement.item);
                continue;
            }
            if (placement.from == EQUIP_FROM_CLASS_ROW && placement.heldOwnerSlot >= 0 && placement.fromSlot < WORLD_CONTAINER_SIZE
                && !GetClassContainerItem(uint8(placement.heldOwnerSlot), placement.fromSlot))
            {
                _StoreInClassContainer(uint8(placement.heldOwnerSlot), placement.fromSlot, placement.item, false);
                continue;
            }
            DeleteRefundReference(placement.item->GetGUID());
            RemoveTradeableItem(placement.item);
            delete placement.item;
        }
        return;
    }

    // 6. Memory takes what the database holds now
    std::vector<Mail*> mails(mailCount, nullptr);
    for (uint32 m = 0; m < mailCount; ++m)
    {
        Mail* mail = new Mail;
        mail->messageID = mailIds[m];
        mail->mailTemplateId = 0;
        mail->subject = mailSubject;
        mail->body = mailBody;
        mail->money = 0;
        mail->COD = 0;
        mail->messageType = MAIL_NORMAL;
        mail->stationery = MAIL_STATIONERY_GM;
        mail->sender = lowGuid;
        mail->receiver = lowGuid;
        mail->expire_time = expireTime;
        mail->deliver_time = deliverTime;
        mail->checked = MAIL_CHECK_MASK_COPIED;
        mail->state = MAIL_STATE_UNCHANGED;
        mails[m] = mail;
    }
    for (EquipPlacement& placement : placements)
    {
        Item* item = placement.item;
        switch (placement.to)
        {
            case EQUIP_TO_STOCK:
            {
                uint16 const pos = uint16(INVENTORY_SLOT_BAG_0) << 8 | placement.toGroup;
                QuickEquipItem(pos, item);
                item->FSetState(ITEM_UNCHANGED);
                if (equippedOut)
                    equippedOut->push_back(item);
                else if (IsInWorld())
                {
                    // .mwequip distribute, in the world: the item's effects as an equip gives them
                    if (item->GetTemplate()->ItemSet)
                        AddItemsSetItem(this, item);
                    _ApplyItemMods(item, placement.toGroup, true);
                }
                break;
            }
            case EQUIP_TO_CONTAINER:
                _StoreInClassContainer(uint8(placement.toClassSlot), placement.toGroup, item, false);
                break;
            case EQUIP_TO_ROW:
                // A class that is not active holds nothing in memory (E3)
                DeleteRefundReference(item->GetGUID());
                RemoveTradeableItem(item);
                delete item;
                placement.item = nullptr;
                break;
            case EQUIP_TO_BAGS:
            {
                ItemPosCountVec dest;
                dest.push_back(ItemPosCount((uint16(placement.toBag) << 8) | placement.toBagSlot, item->GetCount()));
                bool const wasQueueBlocked = m_itemUpdateQueueBlocked;
                m_itemUpdateQueueBlocked = true;
                Item* stored = StoreItem(dest, item, true);
                m_itemUpdateQueueBlocked = wasQueueBlocked;
                if (stored)
                {
                    stored->FSetState(ITEM_UNCHANGED);
                    if (IsInWorld())
                        ItemAddedQuestCheck(stored->GetEntry(), stored->GetCount());
                }
                break;
            }
            case EQUIP_TO_MAIL:
            {
                Mail* mail = mails[placement.mailIndex];
                mail->AddItem(item->GetGUID().GetCounter(), item->GetEntry());
                item->SetContainer(nullptr);
                item->SetSlot(NULL_SLOT);
                AddMItem(item);
                break;
            }
            default:
                break;
        }
    }
    for (Mail* mail : mails)
    {
        AddMail(mail);
        sMailMgr->OnMailSent(lowGuid);
        if (IsInWorld())
            AddNewMailDeliverTime(deliverTime);
    }

    // What the player is told: an item that left a worn slot or the inbox for the bags or the mail, with why
    for (EquipPlacement const& placement : placements)
    {
        if (placement.to != EQUIP_TO_BAGS && placement.to != EQUIP_TO_MAIL)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(placement.itemEntry);
        std::string const name = proto ? proto->Name1 : std::string("An item");
        std::string const where = placement.to == EQUIP_TO_BAGS ? "your bags" : "your mailbox (your bags are full; the mail lasts 30 days, 90 on a game master's account, and is then deleted with its items)";
        std::string const from = placement.from == EQUIP_FROM_INBOX ? "your stored gear" : "your equipment";
        _SendClassEquipChatLine(Acore::StringFormat("{} was moved from {} to {}: {}.", name, from, where, placement.why));
    }

    LogClassEquipmentLoad(this, atLogin, changeover, true, uint32(loadedClassItems.size()), inactiveRows, staleRows, inboxRows, inboxStale, placements);
}

// GM .mwequip info (research 12 section 10.2): per class slot the class and its container, per group the choice (stored or derived), the stock slot's
// item and each container's item; then the sets of the classes that are not active (their kind 1 rows, counted by class), the inbox count and the flag
void Player::BuildClassEquipmentInfo(std::vector<std::string>& lines) const
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    EquipPair const pair = GetCurrentEquipPair(m_mwClassSet);
    lines.push_back(Acore::StringFormat("mwequip {} ({}): equipment per class flag 0x{:X} {}; pair ({}, {}, {}, {}); choices {}", GetName(), lowGuid,
        uint32(MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS), (m_mwClassSet.flags & MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) ? "set" : "NOT set", uint32(pair.primaryWorld),
        pair.primaryKey, uint32(pair.secondaryWorld), pair.secondaryKey, m_mwClassSet.equipChoiceDirty ? "changed since the last save" : "as saved"));
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        MWActiveClass const& cls = m_mwClassSet.slots[n];
        if (!cls.IsSet())
        {
            lines.push_back(Acore::StringFormat("  {}: none", GetClassSlotName(n)));
            continue;
        }
        Bag* container = _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(n + 1));
        uint32 held = 0;
        if (container)
            for (uint8 slot = 0; slot < WORLD_CONTAINER_SIZE; ++slot)
                if (container->GetItemByPos(slot))
                    ++held;
        lines.push_back(Acore::StringFormat("  {}: {} (world {}, key {}), groups 0x{:X}, container bag {} {} ({} items)", GetClassSlotName(n), sMWClassMgr->GetClassName(cls.cls),
            uint32(cls.cls.world), cls.key, GetClassEquipmentGroupMask(n), uint32(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(n + 1))),
            container ? "present" : "MISSING", held));
    }
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        uint8 const choice = m_mwClassSet.equipChoice[g];
        std::string text = Acore::StringFormat("  group {} {}: choice {} {} ({})", uint32(g), GetEquipGroupName(g), uint32(choice),
            choice == MW_EQUIP_CHOICE_NONE ? "none" : GetClassSlotName(uint8(choice - 1)), IsEquipmentChoiceStored(g) ? "stored" : "derived");
        if (g < EQUIPMENT_SLOT_END)
        {
            if (Item* item = m_items[g])
                text += Acore::StringFormat("; stock slot: {} {}", item->GetEntry(), item->GetGUID().GetCounter());
            else
                text += "; stock slot empty";
        }
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            if (Item* item = GetClassContainerItem(n, g))
                text += Acore::StringFormat("; {} container: {} {}", GetClassSlotName(n), item->GetEntry(), item->GetGUID().GetCounter());
        lines.push_back(text);
    }
    // The tables (blocking reads: a GM command)
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_COUNTS);
    stmt->SetData(0, lowGuid);
    std::string sets;
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint32 const key = fields[1].Get<uint32>();
            bool active = false;
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
                if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls.world == world && m_mwClassSet.slots[n].key == key)
                    active = true;
            MWClassRecordRow const* record = GetClassRecord(world, key);
            MWClassId const cls(world, record ? record->classId : uint16(key));
            sets += Acore::StringFormat("{}{} ({}, {}){}: {} rows", sets.empty() ? "" : ", ", sMWClassMgr->GetClassName(cls), uint32(world), key, active ? " active" : "",
                fields[2].Get<uint64>());
        } while (result->NextRow());
    }
    lines.push_back(Acore::StringFormat("  kind 1 rows in the database by class: {}", sets.empty() ? std::string("none") : sets));
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_INBOX_COUNT);
    stmt->SetData(0, lowGuid);
    uint64 inboxCount = 0;
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        inboxCount = result->Fetch()[0].Get<uint64>();
    lines.push_back(Acore::StringFormat("  inbox (mw_character_combo_inventory): {} rows", inboxCount));
}

// GM .mwequip distribute: the inbox emptied now, as a login does (in the world, outside a class switch)
bool Player::DistributeEquipInboxNow(std::string& outcome)
{
    if (!IsInWorld() || !m_mwClassSet.loaded || m_mwClassSwitch.pending || IsProfileSwapReloading())
    {
        outcome = "not now (not in the world, no class set, or a class switch is waiting)";
        return false;
    }
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_INBOX_ITEMS);
    stmt->SetData(0, GetGUID().GetCounter());
    PreparedQueryResult inbox = CharacterDatabase.Query(stmt);
    if (!inbox)
    {
        outcome = "the inbox is empty";
        return true;
    }
    uint64 const rows = inbox->GetRowCount();
    _LoadClassEquipment(PreparedQueryResult(nullptr), inbox, false, 0, nullptr);
    outcome = Acore::StringFormat("{} inbox rows distributed (the server log, server.mwclass, has each item's place)", rows);
    return true;
}
