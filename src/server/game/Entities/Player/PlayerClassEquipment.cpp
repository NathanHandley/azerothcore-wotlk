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
// sections 10 and 11).  Each class has its own equipment: one item per group (a stock slot's number, 0 to 18; 19 Face and 20 Arms, EverQuest's, since
// chunk 8.5b: see below).  The model (research 12 invariants E1 to E5):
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
// Face and Arms (stage 8 chunk 8.5b, research 12 sections 6.3 and 6.4): groups 19 and 20 take inventory types 29 and 31 only and have no stock slot.  Their
// item lives in its class's container always (block 2, slot = group), never in a stock slot, and is IN EFFECT (its stats and its equip spells applied, the
// one place an item is in effect outside a stock slot) exactly while its class is the chosen one for the group, the item is not broken and nothing holds
// the effects off.  One function applies and removes (_ApplyClassContainerItemMods), with one record (m_mwClassItemInEffect) that refuses a second apply
// or a removal of what is not applied; the walkers, the choice, the hand's moves, durability and the loads bring the record to what should be in effect
// (_UpdateClassContainerItemsInEffect); the primitives that take an item out of a container (RemoveItem, DestroyItem) take its effects off first, whoever
// calls them.  GetItemByGuid never finds such an item; the spell code's cast item lookup does (GetItemInEffectByGuid).  Since chunk 8.5u an item in
// effect can be USED at its container address (its use spells; the equip cooldown when the player's hand brings it into effect): see the section's head.
//
// Threads: everything here runs on the player's map thread (the switch's reload, a GM command while the maps do not update) or, at a login, on the
// thread that runs the login (the world thread's session update), before the character is in a map.  Nothing here is shared between players: the
// world handlers' answers are lookups over data fixed at startup

#include "Bag.h"
#include "Battleground.h"
#include "CharacterCache.h"
#include "Chat.h"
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
#include "ScriptMgr.h"
#include "SpellMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <iterator>
#include <set>
#include <utf8.h>

namespace
{
    // MW-DEV R8a-5 (W6): unsized, so a group added without its name fails the assert below instead of reading a null name
    char const* const EquipGroupNames[] =
    {
        "head", "neck", "shoulders", "shirt", "chest", "waist", "legs", "feet", "wrists", "hands", "finger 1", "finger 2", "trinket 1", "trinket 2",
        "back", "main hand", "off hand", "ranged", "tabard", "face", "arms", "ammunition", "instrument"
    };
    static_assert(std::size(EquipGroupNames) == MW_EQUIP_GROUP_COUNT, "one name per equipment group");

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

// R8a proof r1 (T2c): the reason _CanPutClassItemIn gives when OnPlayerCanEquipItem refused; the module sent its own line, so the senders print no second one
static char const* const MW_CLASS_REFUSED_BY_MODULE = "a module refused it (see the chat)";

// The groups of the item's inventory type (proto is not null)
static uint32 GetInventoryTypeEquipGroupMask(ItemTemplate const* proto)
{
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
        case INVTYPE_EQ_FACE:           return 1u << MW_EQUIP_GROUP_FACE;  // chunk 8.5b: no stock slot (research 12 section 6.2)
        case INVTYPE_EQ_ARMS:           return 1u << MW_EQUIP_GROUP_ARMS;
        // MW-DEV R8a-5 (W6, T824): only the ammunition of a world that opts in; every other (a WoW hunter's) has no group, as on trunk
        case INVTYPE_AMMO:              return Player::IsClassAmmunition(proto) ? (1u << MW_EQUIP_GROUP_AMMO) : 0u;
        default:                        return 0;   // bags, quivers, anything not worn: no group (research 12 section 4.1)
    }
}

/*static*/ uint32 Player::GetEquipGroupMaskOfItem(ItemTemplate const* proto)
{
    if (!proto)
        return 0;
    // MW-DEV T1174-C (option A): an instrument fits its hand groups (its inventory type's) and the Instrument place
    return GetInventoryTypeEquipGroupMask(proto) | (IsClassInstrument(proto) ? (1u << MW_EQUIP_GROUP_INSTRUMENT) : 0u);
}

/*static*/ uint32 Player::GetAutoPlaceGroupMaskOfItem(ItemTemplate const* proto)
{
    uint32 const groups = GetEquipGroupMaskOfItem(proto);
    return (groups & MW_EQUIP_GROUP_STOCK_MASK) != 0 ? (groups & MW_EQUIP_GROUP_STOCK_MASK) : groups;
}

/*static*/ bool Player::IsClassAmmunition(ItemTemplate const* proto)
{
    if (!proto || proto->InventoryType != INVTYPE_AMMO)
        return false;
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(proto->World);
    return handler && handler->HasAmmunitionGroup();
}

/*static*/ bool Player::IsClassInstrument(ItemTemplate const* proto)
{
    if (!proto || proto->TotemCategory < MW_EQUIP_TOTEM_CATEGORY_INSTRUMENT_FIRST || proto->TotemCategory > MW_EQUIP_TOTEM_CATEGORY_INSTRUMENT_LAST)
        return false;
    // Held in a hand or ranged only: a ring or shoulders with a song bonus (Tear Shaped Ring, Sharkbone Plated Shoulderpads) are worn, not played
    uint32 constexpr handGroups = (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND) | (1u << EQUIPMENT_SLOT_RANGED);
    if ((GetInventoryTypeEquipGroupMask(proto) & handGroups) == 0)
        return false;
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(proto->World);
    return handler && handler->HasInstrumentGroup();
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
    return GetHandlerEquipmentGroupMask(sMWClassMgr->GetWorldHandler(cls.cls.world), cls.cls.id);
}

/*static*/ uint32 Player::GetHandlerEquipmentGroupMask(MWClassWorldHandler const* handler, uint16 classId)
{
    uint32 mask = (handler ? handler->GetEquipmentGroupMask(classId) : MW_EQUIP_GROUP_STOCK_MASK) & ((1u << MW_EQUIP_GROUP_COUNT) - 1);
    if (!handler || !handler->HasAmmunitionGroup())
        mask &= ~(1u << MW_EQUIP_GROUP_AMMO);           // R8a-5 review: no opt-in, no group 21 (so no choice, row or SMSG_MW_EQUIPMENT bit for it)
    if (!handler || !handler->HasInstrumentGroup())
        mask &= ~(1u << MW_EQUIP_GROUP_INSTRUMENT);     // T1174-C: likewise group 22 (mod-everquest's mask is built from MW_EQUIP_GROUP_NO_STOCK_MASK)
    return mask;
}

// MergedWorlds (MW-DEV R8a-6, W7, A1): covered groups.  The item's world is asked, whatever class owns the item; only stock groups can be covered, and
// never one of the item's own (a ring fits both fingers, so it can cover neither)
/*static*/ uint32 Player::GetCoveredGroupMaskOfItem(ItemTemplate const* proto)
{
    if (!proto || !sMWClassMgr->HasCoveredGroups())
        return 0;
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(proto->World);
    if (!handler)
        return 0;
    return handler->GetCoveredGroupMask(proto) & MW_EQUIP_GROUP_STOCK_MASK & ~GetEquipGroupMaskOfItem(proto);
}

// R8a-6 (W7): the ACTIVE items only (the stock slots), as the hands' rules judge only the stock slots (Q3: a class container is never judged)
uint32 Player::_GetActiveCoveredGroups(uint8 exceptSlot) const
{
    MWCovererSlots coverers;
    return _GetActiveCoverers(coverers, exceptSlot);
}

// MW-DEV T883: the one loop of the covered groups.  Ascending slots, first writer wins: two items covering one group name the lower slot.  A covered
// group is a stock group (GetCoveredGroupMaskOfItem masks to MW_EQUIP_GROUP_STOCK_MASK), so g < EQUIPMENT_SLOT_END
uint32 Player::_GetActiveCoverers(MWCovererSlots& coverers, uint8 exceptSlot) const
{
    coverers.fill(uint8(NULL_SLOT));
    if (!sMWClassMgr->HasCoveredGroups())
        return 0;
    uint32 covered = 0;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == exceptSlot || !m_items[slot])
            continue;
        uint32 const mine = GetCoveredGroupMaskOfItem(m_items[slot]->GetTemplate()) & MW_EQUIP_GROUP_STOCK_MASK;
        for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
            if ((mine & (1u << g)) != 0 && (covered & (1u << g)) == 0)
                coverers[g] = slot;
        covered |= mine;
    }
    return covered;
}

InventoryResult Player::CanClassWearItem(uint8 classSlot, ItemTemplate const* proto, bool atLoad, uint8 group, std::string* reason, bool* handlerCode,
    std::string* handlerText, bool intoRow) const
{
    if (handlerCode)
        *handlerCode = false;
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
        if (!handler->ClassMayWearItem(this, cls.cls.id, proto, &handlerReason, atLoad))
        {
            if (reason)
                *reason = Acore::StringFormat("the {} class {} may not wear it ({})", GetClassSlotName(classSlot), sMWClassMgr->GetClassName(cls.cls),
                    handlerReason.empty() ? std::string("its world's rule") : handlerReason);
            // R8a-2 (W2, T809): the world picks the code (default the stock one).  Only a code of its own is marked, for PS's owner test and the
            // senders to pass through with the raw text; every other refusal of this judge stays as on trunk
            bool changed = false;
            InventoryResult const result = GetEquipRefusalResult(cls.cls.world, cls.cls.id, MW_EQUIP_REFUSED_CLASS_RULE, handlerReason,
                EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM, &changed);
            if (changed)
            {
                if (handlerCode)
                    *handlerCode = true;
                if (handlerText)
                    *handlerText = handlerReason;
            }
            return result;
        }
    }
    if (!atLoad && proto->RequiredLevel > GetClassEffectiveLevel(classSlot))
    {
        if (reason)
            *reason = Acore::StringFormat("the {} class {} is below its level ({} of {})", GetClassSlotName(classSlot), sMWClassMgr->GetClassName(cls.cls),
                uint32(GetClassEffectiveLevel(classSlot)), uint32(proto->RequiredLevel));
        return EQUIP_ERR_CANT_EQUIP_LEVEL_I;
    }
    // T1330: nothing below its level outside Norrath is put on by hand there (a crossing's own switches bring back what sleeps: the chosen one)
    if (!atLoad && !intoRow && !m_mwOutsideSwitching && IsBelowOutsideLevel(proto, GetClassEffectiveLevel(classSlot)))
    {
        if (reason)
            *reason = Acore::StringFormat("outside Norrath it needs level {}, and the {} class {} is level {}", proto->OutsideLevel, GetClassSlotName(classSlot),
                sMWClassMgr->GetClassName(cls.cls), uint32(GetClassEffectiveLevel(classSlot)));
        return EQUIP_ERR_CANT_EQUIP_LEVEL_I;
    }
    return EQUIP_ERR_OK;
}

// MW-DEV R8a-2 (W2, T809, Lane RO need A4): refusal codes and texts through the world handler.  MWClassWorldHandler::GetEquipRefusalResult picks the
// code; the clamp below keeps the core's tests sound (about 25 callers test != EQUIP_ERR_OK, and CanEquipItem's owner test and both rule 3s test
// == EQUIP_ERR_CANT_EQUIP_LEVEL_I).  A class-rule code of the handler's own is passed through by CanEquipItem's owner test, and its raw text is the
// chat line wherever the core sends that code: rule 3 of PlaceUnnamedEquipItem / _PlaceUnnamedNoStockItem print it in place of their own line; the
// other senders (the stock swap and auto-equip, the drag onto a class place) through SendEquipError and the kept text.  With no handler answering, the
// code is the stock one, nothing is marked or kept, and every message is trunk's.  Clamp: OK or CANT_EQUIP_LEVEL_I give stockResult; an answer of
// CANT_DO_RIGHT_NOW for a class-rule source (stockResult is not CANT_DO_RIGHT_NOW) gives stockResult.  A hook source (stockResult CANT_DO_RIGHT_NOW)
// may be remapped (e.g. to the silent code 83); that is recorded in m_mwEquipHookRemapped, because Spell::EffectSummonChangeItem destroys the old item
// and treats only OK or CANT_DO_RIGHT_NOW from CanEquipItem as success: it reads WasEquipHookRefusalRemapped() and keeps the stock meaning
InventoryResult Player::GetEquipRefusalResult(uint8 world, uint16 classId, MWEquipRefusalSource source, std::string const& reason, InventoryResult stockResult,
    bool* changed) const
{
    InventoryResult result = stockResult;
    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
        result = handler->GetEquipRefusalResult(classId, source, reason, stockResult);
    if (result == EQUIP_ERR_OK || result == EQUIP_ERR_CANT_EQUIP_LEVEL_I ||
        (result == EQUIP_ERR_CANT_DO_RIGHT_NOW && stockResult != EQUIP_ERR_CANT_DO_RIGHT_NOW))
        result = stockResult;
    if (stockResult == EQUIP_ERR_CANT_DO_RIGHT_NOW && result != stockResult)
        m_mwEquipHookRemapped = true;
    if (changed)
        *changed = result != stockResult;
    return result;
}

// Review fix: an empty text keeps rule 3's generic line, so a send of the handler's code (83 shows no red line) never shows nothing at all
void Player::_KeepClassRefusalText(InventoryResult code, std::string const& text, uint8 world) const
{
    m_mwClassRefusalCode = code;
    m_mwClassRefusalText = !text.empty() ? text : Acore::StringFormat("You have no {} class that can wear that.", MWWorlds::GetWorldName(world));
}

void Player::_ClearClassRefusalText() const
{
    m_mwClassRefusalCode = EQUIP_ERR_OK;
    m_mwClassRefusalText.clear();
    m_mwEquipHookRemapped = false;
}

// The kept text when code is the kept code (never with no module: nothing is kept then); always clears it
bool Player::_TakeClassRefusalText(InventoryResult code, std::string& text)
{
    bool const match = m_mwClassRefusalCode != EQUIP_ERR_OK && code == m_mwClassRefusalCode && !m_mwClassRefusalText.empty();
    if (match)
        text = m_mwClassRefusalText;
    _ClearClassRefusalText();
    return match;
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

// 29-E2c (spec D1226): the stock slot holds the item of the class that is the group's choice; every other active class keeps its own in its container
Item* Player::GetClassLookItem(uint8 classSlot, uint8 group) const
{
    if (group >= MW_EQUIP_GROUP_COUNT)
        return nullptr;
    if (group == EQUIPMENT_SLOT_HEAD && HasPlayerFlag(PLAYER_FLAGS_HIDE_HELM))
        return nullptr;
    if (group == EQUIPMENT_SLOT_BACK && HasPlayerFlag(PLAYER_FLAGS_HIDE_CLOAK))
        return nullptr;
    return GetClassSetItem(classSlot, group);
}

// MergedWorlds T1310 C: GetClassLookItem without the hidden helm and cloak
Item* Player::GetClassSetItem(uint8 classSlot, uint8 group) const
{
    if (group >= MW_EQUIP_GROUP_COUNT)
        return nullptr;
    bool const stockGroup = group < EQUIPMENT_SLOT_END;
    if (classSlot == 0xFF || !m_mwClassSet.loaded)
        return stockGroup ? GetItemByPos(INVENTORY_SLOT_BAG_0, group) : GetClassContainerItemInEffect(group);
    if (classSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[classSlot].IsSet())
        return nullptr;
    if (stockGroup && GetEquipmentChoice(group) == uint8(classSlot + 1))
        return GetItemByPos(INVENTORY_SLOT_BAG_0, group);
    return GetClassContainerItem(classSlot, group);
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
    // Stage 9 chunk 9.1: the holders and held bags of the carried inventories that are not selected
    for (Bag* container : _GetCarriedContainers())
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
    m_mwClassSet.equipOwnChoice.fill(MW_EQUIP_CHOICE_KEEP);  // T1330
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
        // T1330: logged out outside Norrath with another class's item standing in: the player's own choice beside it, when its class still has the group
        if (uint8 const own = fields[6].Get<uint8>(); own != MW_EQUIP_CHOICE_NONE && own <= MAX_MW_CLASS_SLOTS && own != choice
            && (GetClassEquipmentGroupMask(uint8(own - 1)) & (1u << group)) != 0)
        {
            m_mwClassSet.equipOwnChoice[group] = own;
            m_mwHasOutsideItem = true;                      // the first check settles it, whatever is worn
        }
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
        stmt->SetData(index++, m_mwClassSet.equipOwnChoice[g]);    // T1330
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
    // Stage 8 chunk 8.5b (research 12 section 5.5): the owner may wear the item, but in another group (its type changed under it: a helmet that is a Face
    // item now).  It stays the owner's: the stock check refuses the slot and the item is held with its owner, so the placement puts it in the owner's
    // container at its new group (case (b)), in effect there when nothing else is
    if (choice != MW_EQUIP_CHOICE_NONE && CanClassWearItem(uint8(choice - 1), proto, true) == EQUIP_ERR_OK)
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
        : "its class may wear it, but not in that stock slot by the stock rules");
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
        if (!m_mwOutsideSwitching)
            m_mwClassSet.equipOwnChoice[slot] = MW_EQUIP_CHOICE_KEEP;   // T1330, as in _SetEquipChoiceNow
        m_mwClassSet.equipChoiceStoredMask &= ~(1u << slot);
        m_mwClassSet.equipChoiceDirty = true;
        // Stage 8 chunk 8.3: the client is told of every choice that changes in the world (SMSG_MW_EQUIPMENT)
        if (IsInWorld())
            SendClassEquipment();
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
    // Stage 8 chunk 8.5b (research 12 sections 5.3 and 14 point 8): the effects of the Face and Arms items in effect come off before their objects go, by
    // the record (the class set and the choices in memory are already the new pair's here: PlayerClassSwitch.cpp sets them before the reload), and stay
    // held off until _LoadProfileSwapItems has loaded the new set
    _HoldClassContainerItemEffects(true);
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

            // MergedWorlds (T1274 part 2's rule, Lane Core): an item whose entry has no template is kept, as _LoadInventory keeps it: one line, its row and
            // the item left as they are, so it loads again once its template is back.  _LoadItem is not reached (it would delete both)
            if (uint32 itemEntry = fields[14].Get<uint32>(); itemEntry != ACCOUNT_BANK_VAULT_ITEM_ENTRY && !sObjectMgr->GetItemTemplate(itemEntry))
            {
                LOG_ERROR("entities.player.items", "Player {} ({}) has item {} (entry {}) with no template: kept, not loaded",
                    GetName(), GetGUID().ToString(), itemGuid, itemEntry);
                continue;
            }

            Item* item = _LoadItem(trans, zoneId, timeDiff, fields);
            if (!item)
            {
                // Gone for good (limited to another zone, a holiday over): _LoadItem deleted the item, and its row goes with it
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

            // The same rule: a worn item of an old profile whose entry this world has no template for stays in the inbox
            if (uint32 itemEntry = fields[14].Get<uint32>(); itemEntry != ACCOUNT_BANK_VAULT_ITEM_ENTRY && !sObjectMgr->GetItemTemplate(itemEntry))
            {
                LOG_ERROR("entities.player.items", "Player {} ({}) has item {} (entry {}) with no template: kept, not loaded",
                    GetName(), GetGUID().ToString(), itemGuid, itemEntry);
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
        // MW-DEV R8a-6 review (W7, C1): CanEquipItem sees only the items worn now (m_items), not the ones already planned into stock above.  So a slot a
        // planned item covers is refused, and so is a covering item whose covered slots hold a planned item (the first planned keeps its place)
        if (sMWClassMgr->HasCoveredGroups())
        {
            uint32 plannedCovered = 0;
            uint32 plannedSlots = 0;
            for (EquipPlacement const& planned : placements)
            {
                if (planned.to != EQUIP_TO_STOCK || planned.toGroup >= EQUIPMENT_SLOT_END)
                    continue;
                plannedCovered |= GetCoveredGroupMaskOfItem(planned.item->GetTemplate());
                plannedSlots |= 1u << planned.toGroup;
            }
            if ((plannedCovered & (1u << g)) != 0 || (GetCoveredGroupMaskOfItem(item->GetTemplate()) & plannedSlots) != 0)
                return false;
        }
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
        // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 7.1): the stock search above is the selected inventory's (its
        // places refuse an item its world rule does not allow); then the overflow order, each inventory that may hold the item (GetCarriedOverflowMask:
        // none while the stock slots are borrowed), its backpack places in its holder, then its held bags.  A place holding a reserved row is refused by
        // CanStoreItem; a place promised to an earlier placement is skipped.  The row is written at the item's home place in its inventory's table by
        // the transaction below (Player::_AppendCarriedPlaceRow)
        if (placement.to == EQUIP_TO_NONE)
        {
            uint8 const overflow = _GetCarriedOverflowMask(placement.item->GetTemplate());
            for (uint8 inventory = 0; inventory < MW_CARRIED_INVENTORY_COUNT && placement.to == EQUIP_TO_NONE; ++inventory)
            {
                if ((overflow & (1u << inventory)) == 0)
                    continue;
                uint8 addresses[1 + MW_CARRIED_BAG_PLACES] = { GetCarriedHolderAddress(inventory) };
                for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
                    addresses[1 + n] = GetCarriedBagAddress(inventory, n);
                for (uint8 address : addresses)
                {
                    Bag* pBag = GetBagByPos(address);
                    if (!pBag)
                        continue;
                    for (uint8 slot = 0; slot < pBag->GetBagSize() && placement.to == EQUIP_TO_NONE; ++slot)
                    {
                        if (pBag->GetItemByPos(slot) || bagsTaken.count({ address, slot }))
                            continue;
                        ItemPosCountVec dest;
                        if (CanStoreItem(address, slot, dest, placement.item, false) == EQUIP_ERR_OK)
                        {
                            placement.to = EQUIP_TO_BAGS;
                            placement.toBag = address;
                            placement.toBagSlot = slot;
                        }
                    }
                    if (placement.to != EQUIP_TO_NONE)
                        break;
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

    // MW-DEV T1174-E: an instrument that comes from the ranged place but no longer fits it was a retired ranged version (mod-everquest's update made it the
    // held item).  It goes to the Instrument place of a class that has one, else to the bags or the mail: never into a hand, which its owner did not ask for
    auto isRetiredRangedInstrument = [](EquipPlacement const& placement) -> bool
    {
        ItemTemplate const* proto = placement.item->GetTemplate();
        return placement.fromSlot == EQUIPMENT_SLOT_RANGED && IsClassInstrument(proto) && (GetEquipGroupMaskOfItem(proto) & (1u << EQUIPMENT_SLOT_RANGED)) == 0;
    };
    auto autoPlaceGroups = [&](EquipPlacement const& placement) -> uint32
    {
        return isRetiredRangedInstrument(placement) ? (1u << MW_EQUIP_GROUP_INSTRUMENT) : GetAutoPlaceGroupMaskOfItem(placement.item->GetTemplate());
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
            // MW-DEV T1174-C (M1): its own group, else only the groups an unnamed placement may take (an instrument's hands, never the Instrument place)
            uint32 const ownGroup = g < MW_EQUIP_GROUP_COUNT ? (GetEquipGroupMaskOfItem(proto) & (1u << g)) : 0u;
            uint32 const fitting = (ownGroup | autoPlaceGroups(placement)) & GetClassEquipmentGroupMask(n);
            for (uint8 pass = 0; pass < 2 && placement.to == EQUIP_TO_NONE; ++pass)
            {
                for (uint8 h = 0; h < MW_EQUIP_GROUP_COUNT && placement.to == EQUIP_TO_NONE; ++h)
                {
                    if ((fitting & (1u << h)) == 0 || (pass == 0) != (h == g) || containerTaken[n][h])
                        continue;
                    // Where the class is the chosen one its item has to be the active one: only its own group, while that stock slot is empty (its
                    // choice then becomes none, as a two-hander leaves the off hand, D144).  Stage 8 chunk 8.5b: a group with no stock slot (19, 20)
                    // is no such place: the container is where its active item lives
                    if (h < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[h] == n + 1 && (h != g || stockTaken[h]))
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
            // Stage 8 chunk 8.5b (research 12 section 5.5): an ACTIVE item whose type no longer fits its stock slot (a helmet that is a Face item now)
            // went to its owner's container at its new group.  It stays in effect: the owner becomes the chosen one of the new group unless another
            // class's item is in effect there (the rule of an equip into an empty place, research 12 section 4.3 rule 2; otherwise it waits, inactive,
            // and the chat line says so), and the old group's choice becomes none (section 5.1 step 4 (b))
            if (placement.to == EQUIP_TO_CONTAINER && placement.from == EQUIP_FROM_STOCK_ROW && placement.toGroup >= EQUIPMENT_SLOT_END)
            {
                uint8 const h = placement.toGroup;
                uint8 const current = m_mwClassSet.equipChoice[h];
                if (current != n + 1 && (current == MW_EQUIP_CHOICE_NONE || current > MAX_MW_CLASS_SLOTS || !classHasItemAt(uint8(current - 1), h)))
                {
                    m_mwClassSet.equipChoice[h] = uint8(n + 1);
                    m_mwClassSet.equipChoiceStoredMask &= ~(1u << h);
                    m_mwClassSet.equipChoiceDirty = true;
                }
                placement.why += m_mwClassSet.equipChoice[h] == n + 1 ? Acore::StringFormat("; the {} class is the chosen one at {} (in effect)", GetClassSlotName(n), GetEquipGroupName(h))
                    : Acore::StringFormat("; NOT in effect: the {} class's item is in effect at {}", GetClassSlotName(uint8(m_mwClassSet.equipChoice[h] - 1)), GetEquipGroupName(h));
                if (g < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[g] == n + 1 && !stockTaken[g])
                {
                    m_mwClassSet.equipChoice[g] = MW_EQUIP_CHOICE_NONE;
                    m_mwClassSet.equipChoiceStoredMask &= ~(1u << g);
                    m_mwClassSet.equipChoiceDirty = true;
                    placement.why += Acore::StringFormat("; the choice of {} is now none", GetEquipGroupName(g));
                }
            }
            if (placement.to == EQUIP_TO_CONTAINER)
                placement.why += Acore::StringFormat("; kept in the {} class's container at {}", GetClassSlotName(n), GetEquipGroupName(placement.toGroup));
        }
        // (c) a class of its world may wear it and has a free group it fits, where it is not the chosen class: that class's container.  Stage 8 chunk
        // 8.3 (TODO T112 f, research 12 section 4.3 rule 2): where that group's stock slot is empty and the class holds nothing there, it is worn
        // instead and the class becomes the chosen one, as an equip into an empty place does in the world
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && placement.to == EQUIP_TO_NONE; ++n)
        {
            if (CanClassWearItem(n, proto, true) != EQUIP_ERR_OK)
                continue;
            uint32 const fitting = autoPlaceGroups(placement) & GetClassEquipmentGroupMask(n);    // T1174-C (M1): the Instrument place only from the ranged one (T1174-E)
            for (uint8 h = 0; h < MW_EQUIP_GROUP_COUNT && placement.to == EQUIP_TO_NONE; ++h)
            {
                if ((fitting & (1u << h)) == 0 || classHasItemAt(n, h))
                    continue;
                if (h < EQUIPMENT_SLOT_END && !stockTaken[h] && canActivate(placement.item, n, h))
                {
                    placement.to = EQUIP_TO_STOCK;
                    placement.toClassSlot = int8(n);
                    placement.toGroup = h;
                    stockTaken[h] = true;
                    m_mwClassSet.equipChoice[h] = uint8(n + 1);
                    m_mwClassSet.equipChoiceStoredMask &= ~(1u << h);
                    m_mwClassSet.equipChoiceDirty = true;
                    placement.why += Acore::StringFormat("; worn as the {} class's {} (that stock slot was empty)", GetClassSlotName(n), GetEquipGroupName(h));
                    break;
                }
                if (h < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[h] == n + 1)
                    continue;
                placement.to = EQUIP_TO_CONTAINER;
                placement.toClassSlot = int8(n);
                placement.toGroup = h;
                containerTaken[n][h] = true;
                placement.why += Acore::StringFormat("; put in the {} class's container at {}", GetClassSlotName(n), GetEquipGroupName(h));
                // Stage 8 chunk 8.5b: a group with no stock slot (19, 20) is "an empty place" when no class's item is in effect there: the class
                // becomes the chosen one and its item is in effect, as the stock slot case above wears it
                if (h >= EQUIPMENT_SLOT_END)
                {
                    uint8 const current = m_mwClassSet.equipChoice[h];
                    if (current != n + 1 && (current == MW_EQUIP_CHOICE_NONE || current > MAX_MW_CLASS_SLOTS || !classHasItemAt(uint8(current - 1), h)))
                    {
                        m_mwClassSet.equipChoice[h] = uint8(n + 1);
                        m_mwClassSet.equipChoiceStoredMask &= ~(1u << h);
                        m_mwClassSet.equipChoiceDirty = true;
                    }
                    placement.why += m_mwClassSet.equipChoice[h] == n + 1 ? " (its class is the chosen one there: in effect)" : " (another class's item is in effect there)";
                }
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
        uint8 const g = isRetiredRangedInstrument(placement) ? uint8(MW_EQUIP_GROUP_INSTRUMENT) : placement.fromSlot;    // T1174-E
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
        // the next load to move it again.  With no such class the item goes to the bags (below).  R8a-1: the inbox is a load (atLoad true)
        for (std::pair<MWClassId, uint32> const& candidate : candidates)
        {
            if (!candidate.first.IsSet() || candidate.first.world != proto->World)
                continue;
            MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(candidate.first.world);
            uint32 const groups = GetHandlerEquipmentGroupMask(handler, candidate.first.id);
            if ((groups & (1u << g)) == 0)
                continue;
            if (handler && !handler->ClassMayWearItem(this, candidate.first.id, proto, nullptr, true))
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
        uint8 const g = isRetiredRangedInstrument(placement) ? uint8(MW_EQUIP_GROUP_INSTRUMENT) : placement.fromSlot;    // T1174-E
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

    // MW-DEV round 34 (Lane RO's find, rderived.r1): every "out of where it is now" delete is appended before any insert.  Interleaved, an insert
    // into a place another placement is about to leave (a stock slot, a class row's (world, key, group)) ran first and hit the unique key (1062), so
    // the whole placement did not commit, and every later login and class switch failed the same way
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
    }

    for (EquipPlacement const& placement : placements)
    {
        ObjectGuid::LowType const itemGuid = placement.item->GetGUID().GetCounter();
        bool const staysInStockRow = placement.from == EQUIP_FROM_STOCK_ROW && placement.to == EQUIP_TO_STOCK && placement.toGroup == placement.fromSlot;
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
                // Chunk 9.2b: a stock place of the Shared inventory is the INSERT into character_inventory it always was (the bag's guid, the slot); a
                // holder or held bag place is its inventory's home row (research 13 section 3.5)
                // Chunk 9.3: a stock place too, which is the SELECTED inventory's (a class's when one is selected): _AppendCarriedPlaceRow writes it under
                // that inventory (for the Shared inventory exactly the INSERT into character_inventory this was).  At a login and in a switch's reload the
                // Shared inventory is selected while this runs (Player::_ApplyLoginCarriedSelection runs after it; the switch selects Shared first)
                _AppendCarriedPlaceRow(trans, placement.toBag, placement.toBagSlot, itemGuid);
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
                ++m_mwCarriedStoreQuiet;        // chunk 9.2b: the stage 8 line below names the inventory
                Item* stored = StoreItem(dest, item, true);
                --m_mwCarriedStoreQuiet;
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

    // What the player is told: an item that left a worn slot or the inbox for the bags or the mail, with why.  Stage 8 chunk 8.5b: and a worn item that
    // moved to a Face or Arms place because its type changed (research 12 section 5.5)
    for (EquipPlacement const& placement : placements)
    {
        if (placement.to == EQUIP_TO_CONTAINER && placement.from == EQUIP_FROM_STOCK_ROW && placement.toGroup >= EQUIPMENT_SLOT_END && placement.toClassSlot >= 0)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(placement.itemEntry);
            bool const chosen = m_mwClassSet.equipChoice[placement.toGroup] == placement.toClassSlot + 1;
            _SendClassEquipChatLine(Acore::StringFormat("{} is now worn in your {}'s {} slot{}.", proto ? proto->Name1 : std::string("An item"),
                sMWClassMgr->GetClassName(m_mwClassSet.slots[placement.toClassSlot].cls), GetEquipGroupName(placement.toGroup),
                chosen ? "" : ", which is not the active one"));
            continue;
        }
        if (placement.to != EQUIP_TO_BAGS && placement.to != EQUIP_TO_MAIL)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(placement.itemEntry);
        std::string const name = proto ? proto->Name1 : std::string("An item");
        // Chunk 9.2b: an item that went down the overflow order names the inventory it is in
        uint8 bagsInventory = 0;
        int8 bagsPlace = -1;
        std::string const where = placement.to != EQUIP_TO_BAGS ? std::string("your mailbox (your bags are full; the mail lasts 30 days, 90 on a game master's account, and is then deleted with its items)")
            : GetCarriedAddressInfo(placement.toBag, bagsInventory, bagsPlace) ? Acore::StringFormat("your {} bags", GetCarriedInventoryDisplayName(bagsInventory, true))
            : std::string("your bags");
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
        if (m_mwClassSet.equipOwnChoice[g] != MW_EQUIP_CHOICE_KEEP)     // T1330
            text += Acore::StringFormat("; stands in, own choice {}", uint32(m_mwClassSet.equipOwnChoice[g]));
        if (g < EQUIPMENT_SLOT_END)
        {
            if (Item* item = m_items[g])
                text += Acore::StringFormat("; stock slot: {} {}{}", item->GetEntry(), item->GetGUID().GetCounter(), item->IsAsleep() ? " ASLEEP" : "");
            else
                text += "; stock slot empty";
        }
        else
            text += "; no stock slot";
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        {
            if (Item* item = GetClassContainerItem(n, g))
            {
                // Stage 8 chunk 8.5b: whether a Face or Arms item is in effect (the record), and why not when it is not
                std::string state;
                if (g >= EQUIPMENT_SLOT_END)
                    state = GetClassContainerItemInEffect(g) == item ? " IN EFFECT" : item->IsBroken() ? " (not in effect: broken)" : item->IsAsleep() ? " (not in effect: below its level outside Norrath)"
                        : m_mwClassItemEffectsHeld ? " (not in effect: held)" : m_mwClassSet.equipChoice[g] != n + 1 ? " (not in effect: not chosen)" : " (NOT in effect)";
                text += Acore::StringFormat("; {} container: {} {}{}{}", GetClassSlotName(n), item->GetEntry(), item->GetGUID().GetCounter(), item->IsAsleep() ? " ASLEEP" : "", state);
            }
        }
        lines.push_back(text);
    }
    // Stage 8 chunk 8.5b: the record of what is applied from the class containers
    std::string inEffect;
    for (uint8 g = MW_EQUIP_GROUP_NO_STOCK_FIRST; g < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++g)
    {
        Item const* item = GetClassContainerItemInEffect(g);
        if ((g == MW_EQUIP_GROUP_AMMO || g == MW_EQUIP_GROUP_INSTRUMENT) && !item)
            continue;                                       // R8a proof r1: Ammunition only when in effect, so the line reads as trunk's where no world opts in (T1174-C: Instrument too)
        inEffect += Acore::StringFormat("{}{} {}", inEffect.empty() ? "" : ", ", GetEquipGroupName(g), item ? Acore::StringFormat("{} {}", item->GetEntry(), item->GetGUID().GetCounter()) : std::string("none"));
    }
    lines.push_back(Acore::StringFormat("  in effect from the class containers: {}; effects {}", inEffect, m_mwClassItemEffectsHeld ? "HELD off" : "not held"));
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
    // Stage 8 chunk 8.3 (the coordinator's point 2): the invariant, checked in memory
    std::vector<std::string> breaches;
    CheckClassEquipmentInvariant(breaches);
    lines.push_back(Acore::StringFormat("  check: {}", breaches.empty() ? std::string("the invariant holds (0 breaches)") : Acore::StringFormat("{} BREACHES", breaches.size())));
    for (std::string const& breach : breaches)
        lines.push_back("    BREACH: " + breach);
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
    _UpdateClassContainerItemsInEffect(true);           // Stage 8 chunk 8.5b: an item placed at Face or Arms where its class is chosen
    // MW-DEV R8a-6 review (W7): the backstop of C1 (the placement already refuses a planned conflict) and the covered-groups mask resent if it changed
    // (_AutoUnequipCoveredIfNeed ends with _SendCoveredGroupsIfChanged).  Nothing with no covering handler
    if (sMWClassMgr->HasCoveredGroups())
        _AutoUnequipCoveredIfNeed();
    outcome = Acore::StringFormat("{} inbox rows distributed (the server log, server.mwclass, has each item's place)", rows);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Stage 8 chunk 8.3: the player's hand (MWDevNotes research 12 sections 4.3, 4.4, 4.6, 4.7, 5.2 and 7.2; the coordinator's brief, points 2 to 10).
//
// Every move below takes an item out of its place before another item enters that place, in memory and in the save: the item that leaves a class
// container's place is queued for the save before the one that enters it (_RequeueItemLast), so the save's statements delete the leaving item's
// character_world_item row (by item) before the REPLACE of the entering item's row at the same (class, group) runs (the REPLACE of TODO T111 e
// never displaces a row whose item is still there).  Nothing is written by the moves themselves: the next save writes every moved item's rows and
// the choice rows in its one transaction (Player::_SaveInventory), so a crash before it leaves the database as it was before the moves, whole.
//
// Threads: every function here runs on the player's own thread: the session update that handles the player's item opcodes (PROCESS_INPLACE: the
// player's map's Map::Update, or World::UpdateSessions on the world thread before the maps update), or a GM command on the world thread while no
// map updates.  It reads and writes this character's items, choices and containers only; the world handlers it asks answer from data fixed at
// startup.
// ---------------------------------------------------------------------------------------------------------------------------------------------------

namespace
{
    // A place in the bags the character carries: the backpack, or inside one of the four bags (PlayerWorldEquipment.cpp has the same test)
    bool IsCarriedBagPos(uint8 bag, uint8 slot)
    {
        if (bag == INVENTORY_SLOT_BAG_0)
            return slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END;
        return bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END;
    }

    bool IsHandGroup(uint8 group)
    {
        return group == EQUIPMENT_SLOT_MAINHAND || group == EQUIPMENT_SLOT_OFFHAND || group == EQUIPMENT_SLOT_RANGED;
    }

    void SetReason(std::string* reason, std::string const& text)
    {
        if (reason && reason->empty())
            *reason = text;
    }
}

// What every action of the hand needs: the class set with its equipment (the changeover done), no class switch under way, in the world, alive
InventoryResult Player::_CanUseClassEquipmentHand(std::string* reason) const
{
    if (!m_mwClassSet.loaded || !m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet() || (m_mwClassSet.flags & MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) == 0)
    {
        SetReason(reason, "the character's equipment per class is not loaded");
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    if (IsClassSwitchPending() || IsProfileSwapReloading())
    {
        SetReason(reason, "a class switch is under way");
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    if (!IsInWorld())
    {
        SetReason(reason, "the character is not in the world");
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    if (!IsAlive())
    {
        SetReason(reason, "the character is dead");
        return EQUIP_ERR_YOU_ARE_DEAD;
    }
    return EQUIP_ERR_OK;
}

// An item leaving a class container (the take-off half of research 12 section 4.4's rules, for a place that is not chosen): not looted, not in a
// trade, and no armor change in combat or a running arena.  R8a-3 (W4, Lane RO need A5): an item IN EFFECT (a group with no stock slot: 19 Face, 20 Arms,
// later 21) is also put to OnPlayerCanUnequipItem, as a stock take-off is (Player::CanUnequipItem), unless askModules is false: the core's own forced
// moves (the no-stock choice change, _SetNoStockGroupChoice) skip it.  pos is the item's real container address, (87 + class slot) << 8 | group
// (Lane RO Q1), never INVENTORY_SLOT_BAG_0 << 8 | group (the bag holders 19-22).  The ask comes after the core's own tests, so a module's chat line
// never doubles a core refusal; with no module overriding the hook the result is unchanged
InventoryResult Player::_CanTakeClassItemOut(Item* item, bool askModules, bool swap) const
{
    if (InventoryResult result = _CanTakeFromWorldEquipment(item); result != EQUIP_ERR_OK)
        return result;
    if (item->m_lootGenerated)
        return EQUIP_ERR_ALREADY_LOOTED;
    ItemTemplate const* proto = item->GetTemplate();
    if (proto && !proto->CanChangeEquipStateInCombat())
    {
        if (IsInCombat())
            return EQUIP_ERR_NOT_IN_COMBAT;
        if (Battleground* bg = GetBattleground())
            if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
                return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
    }
    if (askModules && GetClassContainerItemInEffectAt(item->GetBagSlot(), item->GetSlot()) == item
        && !sScriptMgr->OnPlayerCanUnequipItem(const_cast<Player*>(this), item->GetPos(), swap))
    {
        // As W2 site e (Player::CanUnequipItem): the item's world is asked for the code, told the container's class when it is of that world (else 0);
        // the hook sent its own line, so no text is kept.  The clamp keeps CANT_DO_RIGHT_NOW (GetEquipRefusalResult)
        if (!proto)
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        uint16 hookClassId = 0;
        uint8 block = 0;
        uint8 index = 0;
        if (GetWorldContainerOfAddress(item->GetBagSlot(), block, index) && block == WORLD_CONTAINER_CLASS_EQUIPMENT && index >= 1 && index <= MAX_MW_CLASS_SLOTS
            && m_mwClassSet.slots[index - 1].cls.world == proto->World)
            hookClassId = m_mwClassSet.slots[index - 1].cls.id;
        return GetEquipRefusalResult(proto->World, hookClassId, MW_EQUIP_REFUSED_UNEQUIP_HOOK, std::string(), EQUIP_ERR_CANT_DO_RIGHT_NOW);
    }
    return EQUIP_ERR_OK;
}

// An item going into class slot classSlot's container at group (a place that is not chosen): the class's judge and the put-on half of section 4.4's
// rules, as Player::CanEquipItem asks them of a stock equip: the module hook (mod-everquest's mentorship and slotshift tests), the binding, the
// item's own use rules, stun, combat, the weapon change timer, casting.  Not asked: uniqueness among the active items and the hands, which concern
// only an item that becomes active
InventoryResult Player::_CanPutClassItemIn(uint8 classSlot, uint8 group, Item* item, std::string* reason) const
{
    _ClearClassRefusalText();                               // R8a-2 (W2): only this attempt's class refusal is kept for the sender
    if (InventoryResult result = _CanPutInWorldEquipment(item); result != EQUIP_ERR_OK)
        return result;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    if (group >= MW_EQUIP_GROUP_COUNT)
    {
        SetReason(reason, "no such group");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    if (classSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[classSlot].IsSet())
    {
        SetReason(reason, "no class is in that class slot");
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    if ((GetClassEquipmentGroupMask(classSlot) & (1u << group)) == 0)
    {
        SetReason(reason, Acore::StringFormat("the {} class has no {} slot", GetClassSlotName(classSlot), GetEquipGroupName(group)));
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    // What the stock slot of the group would take (the item's type; an off hand weapon only with dual wield, a two-hander there only with Titan's Grip).
    // Stage 8 chunk 8.5b: a group with no stock slot takes its own inventory type only (19 Face: 29; 20 Arms: 31; R8a-5: 21 Ammunition: 24 of an
    // opted-in world)
    if (group >= EQUIPMENT_SLOT_END ? (GetEquipGroupMaskOfItem(proto) & (1u << group)) == 0 : FindEquipSlot(proto, group, true) != group)
    {
        SetReason(reason, Acore::StringFormat("the item does not go in the {} slot", GetEquipGroupName(group)));
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    // R8a-2 (W2): a code of the world's own is kept with its raw text for the sender (HandleClientClassEquipmentSwap, PlaceUnnamed's place failure)
    bool handlerCode = false;
    std::string handlerText;
    if (InventoryResult result = CanClassWearItem(classSlot, proto, false, group, reason, &handlerCode, &handlerText,
        m_mwClassSet.equipChoice[group] != classSlot + 1); result != EQUIP_ERR_OK)
    {
        if (handlerCode)
            _KeepClassRefusalText(result, handlerText, proto->World);
        return result;
    }
    if (item->m_lootGenerated)
        return EQUIP_ERR_ALREADY_LOOTED;
    if (item->IsBindedNotWith(this))
        return EQUIP_ERR_DONT_OWN_THAT_ITEM;
    if (InventoryResult result = CanUseItem(item, true); result != EQUIP_ERR_OK)
        return result;
    if (HasUnitState(UNIT_STATE_STUNNED))
        return EQUIP_ERR_YOU_ARE_STUNNED;
    if (!proto->CanChangeEquipStateInCombat())
    {
        if (IsInCombat())
            return EQUIP_ERR_NOT_IN_COMBAT;
        if (Battleground* bg = GetBattleground())
            if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
                return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
    }
    if (IsInCombat() && (proto->Class == ITEM_CLASS_WEAPON || proto->InventoryType == INVTYPE_RELIC))
    {
        uint32 const cooldownSpell = IsClass(CLASS_ROGUE, CLASS_CONTEXT_WEAPON_SWAP) ? 6123 : 6119;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(cooldownSpell);
        if (spellInfo && m_weaponChangeTimer != 0 && m_weaponChangeTimer != spellInfo->StartRecoveryTime)
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    if (IsNonMeleeSpellCast(false))
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    // R8a proof r1 (T4): the module hook comes after every stock refusal above (combat, stun, looted, bind, cast), as W3 put it after them on the
    // stock path, so a stock refusal is never hidden behind a module's line (like WoW)
    // R8a-1 (W3's slot contract): dest is the class container place, bag 87 + class slot (never INVENTORY_SLOT_BAG_0, 255), slot the group
    uint16 dest = uint16(((WORLD_CONTAINER_ADDRESS_CLASS_EQUIPMENT + classSlot) << 8) | group);
    if (!sScriptMgr->OnPlayerCanEquipItem(const_cast<Player*>(this), group, dest, item, true, true))
    {
        SetReason(reason, MW_CLASS_REFUSED_BY_MODULE);
        // R8a-2 (W2 site d): the item's world is asked for the code; the hook sent its own line.  The module may remap it (GetEquipRefusalResult)
        return GetEquipRefusalResult(proto->World, m_mwClassSet.slots[classSlot].cls.id, MW_EQUIP_REFUSED_EQUIP_HOOK, std::string(), EQUIP_ERR_CANT_DO_RIGHT_NOW);
    }
    return EQUIP_ERR_OK;
}

// The item's statements go after everything queued so far (see the head of this part)
void Player::_RequeueItemLast(Item* item)
{
    if (!item || item->GetState() == ITEM_REMOVED)
        return;
    item->RemoveFromUpdateQueueOf(this);
    item->SetState(ITEM_CHANGED, this);     // an ITEM_NEW item stays new
}

// An item that leaves a stock slot for a class container stops being inventory, as one leaving the bags for world equipment does
// (_TakeFromBagsForWorldEquipment): the quest counts see it no more, and a refund or a trade-back of soulbound loot ends (GetItemByGuid does not
// see containers, so neither could find it there)
void Player::_OnClassItemLeftStock(Item* item)
{
    ItemRemovedQuestCheck(item->GetEntry(), item->GetCount());
    item->SetNotRefundable(this, false);
    item->ClearSoulboundTradeable(this);
    LearnBoundAppearance(item);                             // MW-DEV 66c (research 20 D801): the refund and loot-trade windows ended with the item kept
}

void Player::_SetEquipChoiceNow(uint8 group, uint8 choice)
{
    if (group >= MW_EQUIP_GROUP_COUNT)
        return;
    m_mwClassSet.equipChoice[group] = choice;
    if (!m_mwOutsideSwitching)                              // T1330: a choice by hand ends the lending; a check keeps its own book
        m_mwClassSet.equipOwnChoice[group] = MW_EQUIP_CHOICE_KEEP;
    m_mwClassSet.equipChoiceStoredMask &= ~(1u << group);
    m_mwClassSet.equipChoiceDirty = true;
}

// T1330: the player asked for the choice that is live already.  If a stand-in made it, it is the player's from now on, and what it pushed out is asked again
void Player::_KeepLentChoice(uint8 group)
{
    if (group >= MW_EQUIP_GROUP_COUNT || m_mwOutsideSwitching || m_mwClassSet.equipOwnChoice[group] == MW_EQUIP_CHOICE_KEEP)
        return;
    _SetEquipChoiceNow(group, m_mwClassSet.equipChoice[group]);
    m_mwOutsideLevelCheck = true;
}

// Section 4.4
InventoryResult Player::SetEquipmentChoice(uint8 group, uint8 choice, std::string* reason)
{
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return result;
    if (group >= MW_EQUIP_GROUP_COUNT)
    {
        SetReason(reason, "no such group");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    // Stage 8 chunk 8.5b: Face and Arms have no stock slot; their choice moves what is in effect, and both items stay where they are
    if (group >= EQUIPMENT_SLOT_END)
        return _SetNoStockGroupChoice(group, choice, reason);
    if (choice > MAX_MW_CLASS_SLOTS)
    {
        SetReason(reason, "no such choice (0 none, 1 the Primary, 2 the Secondary, 3 the Bonus)");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    if (choice != MW_EQUIP_CHOICE_NONE && (GetClassEquipmentGroupMask(uint8(choice - 1)) & (1u << group)) == 0)
    {
        SetReason(reason, Acore::StringFormat("the {} class slot is empty or its class has no {} slot", GetClassSlotName(uint8(choice - 1)), GetEquipGroupName(group)));
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }

    uint8 const oldChoice = m_mwClassSet.equipChoice[group];
    uint16 const stockPos = uint16(INVENTORY_SLOT_BAG_0) << 8 | group;
    Item* outgoing = m_items[group];
    Item* incoming = choice != MW_EQUIP_CHOICE_NONE ? GetClassContainerItem(uint8(choice - 1), group) : nullptr;
    if (choice == oldChoice)
    {
        if (incoming)
        {
            SetReason(reason, "the chosen class's item is in its container (a breach: .mwequip check)");
            return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
        }
        _KeepLentChoice(group);
        SendClassEquipment();
        return EQUIP_ERR_OK;
    }

    // Every check before anything moves (a refused change changes nothing).  The take-off: the outgoing item goes to its own class's container, so its
    // class must be named and its place there empty, and it must pass the stock unequip rules (combat for armor, a running arena, disarm, loot) and not
    // be in a trade
    int8 const outOwner = (outgoing && oldChoice != MW_EQUIP_CHOICE_NONE && oldChoice <= MAX_MW_CLASS_SLOTS) ? int8(oldChoice - 1) : int8(-1);
    if (outgoing)
    {
        if (outOwner < 0 || !m_mwClassSet.slots[outOwner].IsSet())
        {
            SetReason(reason, "the item in that slot belongs to no class");
            return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
        }
        if (!_GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(outOwner + 1)) || GetClassContainerItem(uint8(outOwner), group))
        {
            SetReason(reason, Acore::StringFormat("the {} class's container has no free {} place (a breach: .mwequip check)", GetClassSlotName(uint8(outOwner)), GetEquipGroupName(group)));
            return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
        }
        if (InventoryResult result = CanUnequipItem(stockPos, true); result != EQUIP_ERR_OK)
            return result;
        if (outgoing->IsInTrade() || GetLootGUID() == outgoing->GetGUID())
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    // The put-on: the stock equip rules with the new owner (CanEquipItem judges the item by the group's choice: the new one, set for the test only):
    // stun, combat, the weapon change timer, casting, uniqueness among the active items, the hands (an off hand under a two-hander is refused; a
    // two-hander's off hand needs a place: its class's container or the bags), the class's level
    if (incoming)
    {
        if (InventoryResult result = _CanTakeFromWorldEquipment(incoming); result != EQUIP_ERR_OK)
            return result;
        m_mwClassSet.equipChoice[group] = choice;
        uint16 dest = 0;
        InventoryResult result = CanEquipItem(group, dest, incoming, true, true);
        m_mwClassSet.equipChoice[group] = oldChoice;
        if (result != EQUIP_ERR_OK)
            return result;
        if (dest != stockPos)
            return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    // Neither side has an item: the choice still follows the group's combat rule (the hands may change in combat, the rest may not)
    if (!outgoing && !incoming && !IsHandGroup(group))
    {
        if (IsInCombat())
            return EQUIP_ERR_NOT_IN_COMBAT;
        if (Battleground* bg = GetBattleground())
            if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
                return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
    }

    // 1. The outgoing item out of the stock slot (its stats, set count, equip spells and enchants come off in RemoveItem) and into its class's container
    if (outgoing)
    {
        RemoveItem(INVENTORY_SLOT_BAG_0, group, true);
        _OnClassItemLeftStock(outgoing);
        _StoreInClassContainer(uint8(outOwner), group, outgoing, true);
        sScriptMgr->OnPlayerUnequip(this, outgoing);
    }
    // 2. The choice, before the incoming item is equipped (so Player::_OnStockSlotEquipped finds the chosen class and keeps it)
    _SetEquipChoiceNow(group, choice);
    // 3. The incoming item out of its container and equipped as the stock equip does it (effects, the weapon swap cooldown in combat, the 30 second
    // cooldown of its use effects)
    if (incoming)
    {
        RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, choice), group, true);
        EquipItem(stockPos, incoming, true);
        ItemAddedQuestCheck(incoming->GetEntry(), incoming->GetCount());
    }
    // 4. The save's order: the outgoing item (it leaves the stock slot) before the incoming one (it enters it)
    _RequeueItemLast(outgoing);
    _RequeueItemLast(incoming);
    // 5. The hands (section 4.6): a two-hander made active sends the active off hand item to its own class's container (AutoUnequipOffhandIfNeed)
    // MW-DEV R8a-6 (W7): and a covering item made active takes the items it covers off, whatever its group (AutoUnequipOffhandIfNeed does it first)
    if (incoming && group == EQUIPMENT_SLOT_MAINHAND)
        AutoUnequipOffhandIfNeed();
    else
    {
        _AutoUnequipCoveredIfNeed();
        UpdateTitansGrip();
    }
    RemoveItemDependentAurasAndCasts((Item*)nullptr);

    LOG_INFO("server.mwclass", "Player::SetEquipmentChoice: player {} ({}): group {} ({}) choice {} -> {}; {} to the {} class's container; {} worn",
        GetName(), GetGUID().GetCounter(), uint32(group), GetEquipGroupName(group), uint32(oldChoice), uint32(choice),
        outgoing ? DescribeItem(outgoing) : std::string("no item"), outOwner >= 0 ? GetClassSlotName(uint8(outOwner)) : "no", incoming ? DescribeItem(incoming) : std::string("no item"));
    SendClassEquipment();
    return EQUIP_ERR_OK;
}

// Section 5.2, wear
InventoryResult Player::WearClassEquipmentItem(uint8 classSlot, uint8 group, Item* item, std::string* reason, bool* stockErrorSent)
{
    // MW-DEV T883 (Lane RO): true only where the stock path already sent the client its own error (the SwapItem refusal below).  CanEquipItem
    // sends nothing (its kept text waits for the caller's SendEquipError), so its refusal leaves it false
    if (stockErrorSent)
        *stockErrorSent = false;
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return result;
    if (!item || item->GetOwnerGUID() != GetGUID())
        return EQUIP_ERR_ITEM_NOT_FOUND;
    if (classSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[classSlot].IsSet())
    {
        SetReason(reason, "no class is in that class slot");
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    if (group >= MW_EQUIP_GROUP_COUNT)
    {
        SetReason(reason, "no such group");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    uint8 const srcBag = item->GetBagSlot();
    uint8 const srcSlot = item->GetSlot();
    if (GetItemByPos(srcBag, srcSlot) != item)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    bool const fromStock = srcBag == INVENTORY_SLOT_BAG_0 && srcSlot < EQUIPMENT_SLOT_END;
    if (!fromStock && !IsCarriedBagPos(srcBag, srcSlot))
    {
        SetReason(reason, "only an item in the carried bags or a stock slot can be put into a class's slot");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }

    // The chosen class's own place: the stock equip or swap into the stock slot (the client should not send it; an addon or a command might).  Stage 8
    // chunk 8.5b: a group with no stock slot (Face, Arms) has its chosen class's item in the container, so a drop there is a wear below, in effect at once
    if (group < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[group] == classSlot + 1)
    {
        if (fromStock && srcSlot == group)
            return EQUIP_ERR_OK;                            // already the active item there
        uint16 dest = 0;
        if (InventoryResult result = CanEquipItem(group, dest, item, true); result != EQUIP_ERR_OK)
            return result;
        SwapItem(item->GetPos(), uint16(INVENTORY_SLOT_BAG_0) << 8 | group);
        if (m_items[group] != item)
        {
            // SwapItem sends its error on every refusal a bag or stock source into stock slot 0-18 can meet; its silent returns (no source item,
            // a stack merge/fill) are not met here: the item was found above, and the merge needs CanEquipItem without swap to pass, which an
            // occupied named stock slot refuses
            if (stockErrorSent)
                *stockErrorSent = true;
            SetReason(reason, "the stock swap refused it (its own error was sent)");
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        }
        return EQUIP_ERR_OK;
    }

    uint8 const address = GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1));
    if (!_GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1)))
    {
        SetReason(reason, "the class has no container");
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }
    if (InventoryResult result = _CanPutClassItemIn(classSlot, group, item, reason); result != EQUIP_ERR_OK)
        return result;
    // Stage 8 chunk 8.5b: into the chosen class's Face or Arms place the item comes into effect at once: unique-equipped and the limit categories count
    // it (the item it replaces there does not)
    if (group >= EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[group] == classSlot + 1)
    {
        // MW-DEV T1174-C: an item from a stock slot (an instrument from its hand to the Instrument place) is not counted where it leaves.  The place
        // it enters is empty, so nothing is in effect there to leave out (a stock item's swap into an occupied place is refused below)
        if (InventoryResult result = fromStock ? CanEquipUniqueItem(item, srcSlot, 1) : _CanClassItemComeIntoEffect(group, item); result != EQUIP_ERR_OK)
        {
            SetReason(reason, "it would be in effect, and an item in effect limits it");
            return result;
        }
    }
    Item* worn = GetClassContainerItem(classSlot, group);

    if (fromStock)
    {
        // A worn item given to another class's slot (it leaves its own class's set).  The swap with an item already there is refused: that item would
        // have to become the active one in the stock slot as the receiving class's, which may leave that class two items for one group
        if (worn)
        {
            SetReason(reason, "that place holds an item; take it off first, or change the choice");
            return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
        }
        if (InventoryResult result = CanUnequipItem(item->GetPos(), true); result != EQUIP_ERR_OK)
            return result;
        RemoveItem(INVENTORY_SLOT_BAG_0, srcSlot, true);
        _OnClassItemLeftStock(item);
        _StoreInClassContainer(classSlot, group, item, true);
        _RequeueItemLast(item);
        sScriptMgr->OnPlayerUnequip(this, item);
        UpdateTitansGrip();
        RemoveItemDependentAurasAndCasts((Item*)nullptr);
        // MW-DEV T1174-C (the hand-to-place half of the swap): into a place with no stock slot (an instrument into the Instrument place) the item
        // comes into effect there when its class is the chosen one, as a wear from the bags does (with the equip cooldown: the player's hand)
        if (group >= EQUIPMENT_SLOT_END)
            _UpdateClassContainerItemsInEffect(true, true);
        LOG_INFO("server.mwclass", "Player::WearClassEquipmentItem: player {} ({}): {} from stock slot {} into the {} class's container at group {} ({}); the choice of {} stays {}",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(srcSlot), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group), uint32(srcSlot),
            uint32(m_mwClassSet.equipChoice[srcSlot]));
        return EQUIP_ERR_OK;
    }

    // MW-DEV R8a-5 (W6, Rev 1 item 8): the Ammunition top-up, as WoW stacking.  The same stackable entry dropped on the place merges into the stack
    // there up to its maximum (what does not fit stays in the bags); a different entry is the swap below (the old stack to the bags)
    if (InventoryResult result = EQUIP_ERR_OK; worn && group == MW_EQUIP_GROUP_AMMO && _TopUpClassContainerStack(worn, item, classSlot, group, result, reason))
        return result;

    // From the carried bags; the item already in the place (if any) goes where this one was, by the bags' own rules (a quiver takes only ammunition)
    ItemPosCountVec dest;
    if (worn)
    {
        if (InventoryResult result = _CanTakeClassItemOut(worn); result != EQUIP_ERR_OK)
            return result;
        if (InventoryResult result = CanStoreItem(srcBag, srcSlot, dest, worn, true); result != EQUIP_ERR_OK)
            return result;
    }
    _TakeFromBagsForWorldEquipment(item);                   // out of the bags: quest counts, refund and trade-back cleared
    if (worn)
        RemoveItem(address, group, true);                   // the place is empty before another item enters it
    _StoreInClassContainer(classSlot, group, item, true);
    // An item in a class's slot is that class's gear: it binds here as it does when equipped (Player::EquipItem), so that a later choice change binds
    // nothing the player was not asked about (the stock client asks before a right-click equip; chunk 8.4a asks before a drop on a class's slot)
    if (ItemTemplate const* wornProto = item->GetTemplate())
        if (wornProto->Bonding == BIND_WHEN_EQUIPPED || wornProto->Bonding == BIND_WHEN_PICKED_UP || wornProto->Bonding == BIND_QUEST_ITEM)
            item->SetBinding(true);
    LearnBoundAppearance(item);                             // MW-DEV 66c (research 20 D801): bound in a class's slot as when equipped
    if (worn)
        _StoreFromWorldEquipment(dest, worn);
    // The save's order: the item leaving the class container place before the one entering it
    _RequeueItemLast(worn);
    _RequeueItemLast(item);
    // Stage 8 chunk 8.5b: a Face or Arms item put into its chosen class's place is in effect now (the one it replaced came out of effect as it left);
    // chunk 8.5u: with the equip cooldown (the player's hand)
    _UpdateClassContainerItemsInEffect(true, true);
    LOG_INFO("server.mwclass", "Player::WearClassEquipmentItem: player {} ({}): {} from the bags (bag {}, slot {}) into the {} class's container at group {} ({}){}",
        GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(srcBag), uint32(srcSlot), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group),
        worn ? Acore::StringFormat("; {} from there to that bag place", DescribeItem(worn)) : std::string());
    return EQUIP_ERR_OK;
}

namespace
{
    // MW-DEV R8a-5 review: the stock merge's refusals for an Ammunition top-up of target by source (Player::SwapItem's merge: the item being
    // looted, Item::CanBeMergedPartlyWith's maker rule; a stack offered in the trade window stays put, as PlayerWorldEquipment's moves).  OK: they
    // may merge.  ITEM_CANT_STACK: no merge (a different maker; the caller's swap runs, as stock).  Any other code refuses the drop
    InventoryResult CheckClassStackMerge(Player const* player, Item const* target, Item const* source)
    {
        if (target->GetGuidValue(ITEM_FIELD_CREATOR) != source->GetGuidValue(ITEM_FIELD_CREATOR))
            return EQUIP_ERR_ITEM_CANT_STACK;
        if (target->IsInTrade() || source->IsInTrade() || player->GetLootGUID() == target->GetGUID() || player->GetLootGUID() == source->GetGUID())
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        if (target->m_lootGenerated || source->m_lootGenerated)
            return EQUIP_ERR_ALREADY_LOOTED;
        return EQUIP_ERR_OK;
    }
}

// Section 5.2, take off
InventoryResult Player::TakeOffClassEquipmentItem(uint8 classSlot, uint8 group, uint8 bag, uint8 bagSlot, std::string* reason, bool* stockErrorSent)
{
    if (stockErrorSent)                                     // MW-DEV small fix: only the forward to Wear below can set it
        *stockErrorSent = false;
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return result;
    if (classSlot >= MAX_MW_CLASS_SLOTS || group >= WORLD_CONTAINER_SIZE)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    Item* item = GetClassContainerItem(classSlot, group);
    if (!item)
    {
        SetReason(reason, Acore::StringFormat("the {} class has no item at group {}", GetClassSlotName(classSlot), uint32(group)));
        return EQUIP_ERR_ITEM_NOT_FOUND;
    }
    // A drop on a bag place that holds an item is the swap: that item is put into the class's place.  R8a-5 (W6, Rev 1 item 8): an Ammunition stack
    // dropped on a bag stack of the same entry merges into it up to its maximum, as WoW stacking (the rest stays in the place, in effect)
    if (bag != NULL_BAG && bagSlot != NULL_SLOT)
        if (Item* other = GetItemByPos(bag, bagSlot))
        {
            InventoryResult mergeResult = EQUIP_ERR_ITEM_CANT_STACK;
            if (group == MW_EQUIP_GROUP_AMMO && other->GetEntry() == item->GetEntry() && other->GetMaxStackCount() > 1 && IsCarriedBagPos(bag, bagSlot))
                mergeResult = CheckClassStackMerge(this, other, item);
            if (mergeResult != EQUIP_ERR_OK && mergeResult != EQUIP_ERR_ITEM_CANT_STACK)
            {
                SetReason(reason, "the stack is in use (looted or in a trade)");
                return mergeResult;
            }
            if (mergeResult == EQUIP_ERR_OK)
            {
                uint32 const max = other->GetMaxStackCount();
                uint32 const room = other->GetCount() < max ? max - other->GetCount() : 0;
                if (room == 0)
                {
                    SetReason(reason, "the stack there is full");
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
                if (InventoryResult result = _CanTakeClassItemOut(item, true, false); result != EQUIP_ERR_OK)
                    return result;
                uint32 const had = item->GetCount();
                uint32 const moved = std::min(room, had);
                std::string const what = DescribeItem(item);
                other->SetCount(other->GetCount() + moved);
                if (IsInWorld())
                    other->SendUpdateToPlayer(this);
                other->SetState(ITEM_CHANGED, this);
                ItemAddedQuestCheck(other->GetEntry(), moved);
                if (moved == had)
                {
                    DestroyItem(item->GetBagSlot(), item->GetSlot(), true);     // its effects come off (_OnClassContainerItemLeaving); no quest recount there
                    _UpdateClassContainerItemsInEffect(true);
                }
                else
                {
                    item->SetCount(had - moved);
                    if (IsInWorld())
                        item->SendUpdateToPlayer(this);
                    item->SetState(ITEM_CHANGED, this);
                }
                LOG_INFO("server.mwclass", "Player::TakeOffClassEquipmentItem: player {} ({}): {} from the {} class's group {} ({}) onto {} (bag {}, slot {}): {} of {} moved{}",
                    GetName(), GetGUID().GetCounter(), what, GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group), DescribeItem(other), uint32(bag),
                    uint32(bagSlot), moved, had, moved == had ? "; the place is empty" : "");
                return EQUIP_ERR_OK;
            }
            return WearClassEquipmentItem(classSlot, group, other, reason, stockErrorSent);
        }
    if (InventoryResult result = _CanTakeClassItemOut(item, true, false); result != EQUIP_ERR_OK)    // R8a-3 (W4): asks the unequip hook (no swap)
        return result;
    ItemPosCountVec dest;
    if (InventoryResult result = _CanStoreInCarriedBags(bag, bagSlot, dest, item, false); result != EQUIP_ERR_OK)
        return result;
    RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1)), group, true);     // a Face or Arms item's effects come off here
    Item* stored = _StoreFromWorldEquipment(dest, item);
    _RequeueItemLast(stored);
    _UpdateClassContainerItemsInEffect(true);
    LOG_INFO("server.mwclass", "Player::TakeOffClassEquipmentItem: player {} ({}): {} from the {} class's container at group {} ({}) to the bags (bag {}, slot {})",
        GetName(), GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group),
        stored ? uint32(stored->GetBagSlot()) : 0u, stored ? uint32(stored->GetSlot()) : 0u);
    return EQUIP_ERR_OK;
}

// Stage 8 chunk 8.7 (Player.h): an active class's container item out, for a caller that mails it in its transaction (mod-everquest's Adventurer restore).
// As _UnloadClassEquipment drops a container item, but the caller keeps the object; its rows go in the caller's transaction, as
// RemoveWorldEquipmentSetItem does for a world's set, so whenever the server stops the item is here or wherever the caller put it.  The group's choice is
// not changed (a choice names a class slot, not an item: the place is empty now)
Item* Player::RemoveClassContainerItem(uint8 classSlot, uint8 group, CharacterDatabaseTransaction trans)
{
    if (classSlot >= MAX_MW_CLASS_SLOTS || group >= MW_EQUIP_GROUP_COUNT)
        return nullptr;
    Item* item = GetClassContainerItem(classSlot, group);
    if (!item)
        return nullptr;
    bool const wasInEffect = group >= MW_EQUIP_GROUP_NO_STOCK_FIRST && GetClassContainerItemInEffect(group) == item;
    RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1)), group, true);     // a Face or Arms item's effects come off here
    DeleteRefundReference(item->GetGUID());
    item->RemoveFromUpdateQueueOf(this);
    if (item->IsInWorld())
    {
        item->RemoveFromWorld();
        item->DestroyForPlayer(this);
    }
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
    stmt->SetData(0, item->GetGUID().GetCounter());
    trans->Append(stmt);
    Item::DeleteFromInventoryDB(trans, item->GetGUID().GetCounter());
    _UpdateClassContainerItemsInEffect(true);
    LOG_INFO("server.mwclass", "Player::RemoveClassContainerItem: player {} ({}): {} taken from the {} class's container at group {} ({}){} for the caller's transaction",
        GetName(), GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group), wasInEffect ? ", where it was in effect," : "");
    return item;
}

// Section 5.2, move: between two class containers, or to another group of one, as a take-off and a wear (a swap when the place holds an item)
InventoryResult Player::MoveClassEquipmentItem(uint8 fromClassSlot, uint8 fromGroup, uint8 toClassSlot, uint8 toGroup, std::string* reason)
{
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return result;
    if (fromClassSlot >= MAX_MW_CLASS_SLOTS || fromGroup >= WORLD_CONTAINER_SIZE)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    Item* item = GetClassContainerItem(fromClassSlot, fromGroup);
    if (!item)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    if (fromClassSlot == toClassSlot && fromGroup == toGroup)
        return EQUIP_ERR_OK;
    if (toClassSlot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[toClassSlot].IsSet() || !_GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(toClassSlot + 1)))
    {
        SetReason(reason, "no class is in that class slot");
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    if (toGroup < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[toGroup] == toClassSlot + 1)
    {
        SetReason(reason, "that class is the chosen one there: its place is the stock slot (change the choice instead)");
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
    }
    if (InventoryResult result = _CanTakeClassItemOut(item); result != EQUIP_ERR_OK)
        return result;
    if (InventoryResult result = _CanPutClassItemIn(toClassSlot, toGroup, item, reason); result != EQUIP_ERR_OK)
        return result;
    Item* other = GetClassContainerItem(toClassSlot, toGroup);
    // MW-DEV R8a-5 (W6, Rev 1 item 8): the same stackable entry onto an Ammunition place tops it up (WearClassEquipmentItem has the rule)
    if (InventoryResult result = EQUIP_ERR_OK; other && toGroup == MW_EQUIP_GROUP_AMMO && _TopUpClassContainerStack(other, item, toClassSlot, toGroup, result, reason))
        return result;
    if (other)
    {
        if (InventoryResult result = _CanTakeClassItemOut(other); result != EQUIP_ERR_OK)
            return result;
        if (InventoryResult result = _CanPutClassItemIn(fromClassSlot, fromGroup, other, reason); result != EQUIP_ERR_OK)
            return result;
    }
    // Stage 8 chunk 8.5b: an item that lands in a chosen class's Face or Arms place comes into effect (the one it replaces there goes out)
    if (toGroup >= EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[toGroup] == toClassSlot + 1)
        if (InventoryResult result = _CanClassItemComeIntoEffect(toGroup, item); result != EQUIP_ERR_OK)
            return result;
    if (other && fromGroup >= EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[fromGroup] == fromClassSlot + 1)
        if (InventoryResult result = _CanClassItemComeIntoEffect(fromGroup, other); result != EQUIP_ERR_OK)
            return result;
    RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(fromClassSlot + 1)), fromGroup, true);
    if (other)
        RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(toClassSlot + 1)), toGroup, true);
    _StoreInClassContainer(toClassSlot, toGroup, item, true);
    if (other)
        _StoreInClassContainer(fromClassSlot, fromGroup, other, true);
    // A swap is a cycle of two places, and each item's statements are written together: whichever goes first, its REPLACE displaces the other item's
    // old row, which that item's own statements write again right after in the same transaction
    _RequeueItemLast(other);
    _RequeueItemLast(item);
    // Stage 8 chunk 8.5b: what left a chosen Face or Arms place came out of effect as it left (RemoveItem); what arrived in one comes into effect now
    // (chunk 8.5u: with the equip cooldown)
    _UpdateClassContainerItemsInEffect(true, true);
    LOG_INFO("server.mwclass", "Player::MoveClassEquipmentItem: player {} ({}): {} from the {} class's group {} to the {} class's group {}{}", GetName(), GetGUID().GetCounter(),
        DescribeItem(item), GetClassSlotName(fromClassSlot), uint32(fromGroup), GetClassSlotName(toClassSlot), uint32(toGroup),
        other ? Acore::StringFormat("; {} the other way", DescribeItem(other)) : std::string());
    return EQUIP_ERR_OK;
}

// MW-DEV T1174-C (SPEC-T1174 2.1): the place-to-hand move.  The item leaves its place (its effects come off there if it was in effect) and is equipped
// in the stock slot as SetEquipmentChoice equips a container item (the stock equip rules with the slot's chosen class: stun, combat, casting, the
// weapon change timer, the hands, unique-equipped), so it is moved, never copied.  The hand-to-place move is WearClassEquipmentItem's stock source
InventoryResult Player::_MoveClassPlaceItemToStockSlot(uint8 classSlot, uint8 group, uint8 slot, std::string* reason)
{
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return result;
    if (classSlot >= MAX_MW_CLASS_SLOTS || group < MW_EQUIP_GROUP_NO_STOCK_FIRST || group >= MW_EQUIP_GROUP_COUNT || slot >= EQUIPMENT_SLOT_END)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    Item* item = GetClassContainerItem(classSlot, group);
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    if ((GetEquipGroupMaskOfItem(proto) & (1u << slot)) == 0)
    {
        SetReason(reason, Acore::StringFormat("the item does not go in the {} slot", GetEquipGroupName(slot)));
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    // The item stays its own class's: only where that class is the chosen one is the stock slot its place
    if (m_mwClassSet.equipChoice[slot] != classSlot + 1)
    {
        SetReason(reason, Acore::StringFormat("the {} class is not the chosen one at {}; change the choice there first", GetClassSlotName(classSlot), GetEquipGroupName(slot)));
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
    }
    if (m_items[slot])
    {
        SetReason(reason, "that slot holds an item; take it off first");
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
    }
    if (InventoryResult result = _CanTakeFromWorldEquipment(item); result != EQUIP_ERR_OK)
        return result;
    if (InventoryResult result = _CanTakeClassItemOut(item, true, false); result != EQUIP_ERR_OK)    // asks the unequip hook when it is in effect
        return result;
    uint16 const stockPos = uint16(INVENTORY_SLOT_BAG_0) << 8 | slot;
    uint16 dest = 0;
    if (InventoryResult result = CanEquipItem(slot, dest, item, false); result != EQUIP_ERR_OK)
        return result;
    if (dest != stockPos)
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    bool const wasInEffect = GetClassContainerItemInEffect(group) == item;
    RemoveItem(GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(classSlot + 1)), group, true);     // its effects at the place come off here
    EquipItem(stockPos, item, true);
    ItemAddedQuestCheck(item->GetEntry(), item->GetCount());
    _RequeueItemLast(item);
    // The hands, as SetEquipmentChoice's step 5
    if (slot == EQUIPMENT_SLOT_MAINHAND)
        AutoUnequipOffhandIfNeed();
    else
    {
        _AutoUnequipCoveredIfNeed();
        UpdateTitansGrip();
    }
    RemoveItemDependentAurasAndCasts((Item*)nullptr);       // Lane Core S1: as SetEquipmentChoice; what the item at the place allowed may end here
    _UpdateClassContainerItemsInEffect(true);
    LOG_INFO("server.mwclass", "Player::_MoveClassPlaceItemToStockSlot: player {} ({}): {} from the {} class's container at group {} ({}){} to stock slot {} ({})", GetName(),
        GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group), wasInEffect ? ", where it was in effect," : "",
        uint32(slot), GetEquipGroupName(slot));
    return EQUIP_ERR_OK;
}

// MW-DEV R8a-5 (W6, Rev 1 item 8): the top-up, as WoW stacking.  The caller has judged the drop (_CanPutClassItemIn; a source in a class container
// also _CanTakeClassItemOut).  Only counts change: the stack keeps its place, and if it is in effect it stays in effect (an item's effects do not
// depend on its count).  The source loses what moved; used up, it is destroyed at its place (DestroyItem: a class container source's effects come
// off there, and what is in effect is brought up to date)
bool Player::_TopUpClassContainerStack(Item* stack, Item* item, uint8 classSlot, uint8 group, InventoryResult& result, std::string* reason)
{
    if (!stack || !item || stack == item || stack->GetEntry() != item->GetEntry() || stack->GetMaxStackCount() <= 1)
        return false;
    if (InventoryResult const mergeResult = CheckClassStackMerge(this, stack, item); mergeResult != EQUIP_ERR_OK)
    {
        if (mergeResult == EQUIP_ERR_ITEM_CANT_STACK)
            return false;                                   // a different maker: no merge, the caller's swap
        SetReason(reason, "the stack is in use (looted or in a trade)");
        result = mergeResult;
        return true;
    }
    uint32 const max = stack->GetMaxStackCount();
    uint32 const room = stack->GetCount() < max ? max - stack->GetCount() : 0;
    if (room == 0)
    {
        SetReason(reason, "the stack there is full");
        result = EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        return true;
    }
    uint8 const srcBag = item->GetBagSlot();
    uint8 const srcSlot = item->GetSlot();
    bool const fromBags = IsCarriedBagPos(srcBag, srcSlot);
    uint32 const had = item->GetCount();
    uint32 const moved = std::min(room, had);
    std::string const what = DescribeItem(item);
    stack->SetCount(stack->GetCount() + moved);
    if (IsInWorld())
        stack->SendUpdateToPlayer(this);
    stack->SetState(ITEM_CHANGED, this);
    if (moved == had)
    {
        DestroyItem(srcBag, srcSlot, true);                 // the quest recount (a bag source only: DestroyItem skips it at a class container) or its effects off
        if (!fromBags)
            _UpdateClassContainerItemsInEffect(true);
    }
    else
    {
        if (fromBags)
            ItemRemovedQuestCheck(item->GetEntry(), moved);
        item->SetCount(had - moved);
        if (IsInWorld())
            item->SendUpdateToPlayer(this);
        item->SetState(ITEM_CHANGED, this);
    }
    LOG_INFO("server.mwclass", "Player::_TopUpClassContainerStack: player {} ({}): {} (bag {}, slot {}) onto {} at the {} class's group {} ({}): {} of {} moved, the stack now {} of {}{}",
        GetName(), GetGUID().GetCounter(), what, uint32(srcBag), uint32(srcSlot), DescribeItem(stack), GetClassSlotName(classSlot), uint32(group), GetEquipGroupName(group),
        moved, had, stack->GetCount(), max, moved == had ? "; the source is used up" : "");
    result = EQUIP_ERR_OK;
    return true;
}

// CMSG_SWAP_ITEM with a class container on either side
void Player::HandleClientClassEquipmentSwap(uint8 srcBag, uint8 srcSlot, uint8 dstBag, uint8 dstSlot)
{
    LOG_DEBUG("entities.player.items", "Player::HandleClientClassEquipmentSwap: {} from ({}, {}) to ({}, {})", GetName(), srcBag, srcSlot, dstBag, dstSlot);
    Item* srcItem = GetItemByPos(srcBag, srcSlot);
    Item* dstItem = GetItemByPos(dstBag, dstSlot);
    uint8 block = 0;
    uint8 index = 0;
    bool const srcClass = GetWorldContainerOfAddress(srcBag, block, index) && block == WORLD_CONTAINER_CLASS_EQUIPMENT;
    uint8 const srcClassSlot = uint8(index - 1);
    bool const dstClass = GetWorldContainerOfAddress(dstBag, block, index) && block == WORLD_CONTAINER_CLASS_EQUIPMENT;
    uint8 const dstClassSlot = uint8(index - 1);
    bool const otherWorldContainer = (IsWorldContainerAddress(srcBag) && !srcClass) || (IsWorldContainerAddress(dstBag) && !dstClass);
    std::string reason;
    InventoryResult result = EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    uint32 const srcCount = srcItem ? srcItem->GetCount() : 0;     // R8a-5 (W6): a partial top-up leaves the source smaller in its place
    // R8a-5: the answer to a partial top-up.  The client holds the dragged item locked until an answer names it; 83 shows no red line
    InventoryResult const silentAnswer = InventoryResult(83);
    bool stockErrorSent = false;                            // MW-DEV small fix: SwapItem already answered a refusal; no second error

    if (!srcItem)
        result = EQUIP_ERR_ITEM_NOT_FOUND;
    else if (otherWorldContainer)
        result = EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;           // a class's place and a world's equipment (Ragnarok's) never meet
    else if (srcClass && dstClass)
    {
        result = MoveClassEquipmentItem(srcClassSlot, srcSlot, dstClassSlot, dstSlot, &reason);
        if (result == EQUIP_ERR_OK && GetItemByPos(srcBag, srcSlot) == srcItem && srcItem->GetCount() != srcCount)
        {
            _ClearClassRefusalText();                       // R8a-5 review: no kept text ever prints with the silent answer
            result = silentAnswer;
            reason = "a partial top-up (the rest stays)";
        }
    }
    else if (dstClass)
    {
        result = WearClassEquipmentItem(dstClassSlot, dstSlot, srcItem, &reason, &stockErrorSent);
        // Nothing moved (the chosen class's own active item dropped on its own place: chunk 8.4a's client does not send it, but its choices may
        // be a message behind): the client holds the item locked until an answer names it, and only a refusal does (result 0 is not read).
        // R8a-5 (W6): a partial top-up (the source smaller, still in its place) is answered silently
        if (result == EQUIP_ERR_OK && GetItemByPos(srcBag, srcSlot) == srcItem)
        {
            bool const toppedUp = srcItem->GetCount() != srcCount;
            if (toppedUp)
                _ClearClassRefusalText();                   // R8a-5 review: no kept text ever prints with the silent answer
            result = toppedUp ? silentAnswer : EQUIP_ERR_CANT_DO_RIGHT_NOW;
            reason = toppedUp ? "a partial top-up (the rest stays)" : "it is already the active item there";
        }
    }
    else if (dstBag == INVENTORY_SLOT_BAG_0 && dstSlot < EQUIPMENT_SLOT_END)
    {
        // A container item dropped on the stock slot of its own group: that class becomes the chosen one there.  Another stock slot is refused (a
        // ring for the other finger: move it to that group of its container first)
        if (dstSlot == srcSlot)
            result = SetEquipmentChoice(srcSlot, uint8(srcClassSlot + 1), &reason);
        // MW-DEV T1174-C (the place-to-hand half of the swap): an item of a place with no stock slot that also fits this stock slot (an instrument
        // from the Instrument place to its hand) moves there
        else if (srcSlot >= EQUIPMENT_SLOT_END && srcSlot < MW_EQUIP_GROUP_COUNT && (GetEquipGroupMaskOfItem(srcItem->GetTemplate()) & (1u << dstSlot)) != 0)
            result = _MoveClassPlaceItemToStockSlot(srcClassSlot, srcSlot, dstSlot, &reason);
        else
            reason = "a class's item goes to the stock slot of its own group only";
    }
    else if (IsCarriedBagPos(dstBag, dstSlot) && (dstBag == INVENTORY_SLOT_BAG_0 || (GetBagByPos(dstBag) && dstSlot < GetBagByPos(dstBag)->GetBagSize())))
    {
        result = TakeOffClassEquipmentItem(srcClassSlot, srcSlot, dstBag, dstSlot, &reason, &stockErrorSent);
        if (result == EQUIP_ERR_OK && GetItemByPos(srcBag, srcSlot) == srcItem && srcItem->GetCount() != srcCount)
        {
            _ClearClassRefusalText();                       // R8a-5 review: no kept text ever prints with the silent answer
            result = silentAnswer;
            reason = "a partial top-up of the bag stack (the rest stays in the place)";
        }
    }

    if (result != EQUIP_ERR_OK)
    {
        LOG_DEBUG("entities.player.items", "Player::HandleClientClassEquipmentSwap: {} refused ({}): {}", GetName(), uint32(result), reason);
        if (!stockErrorSent)
            SendEquipError(result, srcItem, dstItem);
    }
}

// CMSG_AUTOSTORE_BAG_ITEM with a class container as the source: the take-off into the backpack or a bag
void Player::HandleClientClassEquipmentAutoStore(uint8 srcBag, uint8 srcSlot, uint8 dstBag)
{
    Item* srcItem = GetItemByPos(srcBag, srcSlot);
    uint8 block = 0;
    uint8 index = 0;
    InventoryResult result = EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    std::string reason;
    if (!srcItem || !GetWorldContainerOfAddress(srcBag, block, index) || block != WORLD_CONTAINER_CLASS_EQUIPMENT)
        result = EQUIP_ERR_ITEM_NOT_FOUND;
    else if (dstBag != INVENTORY_SLOT_BAG_0 && !(dstBag >= INVENTORY_SLOT_BAG_START && dstBag < INVENTORY_SLOT_BAG_END && GetBagByPos(dstBag)))
        result = EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    else
        result = TakeOffClassEquipmentItem(uint8(index - 1), srcSlot, dstBag, NULL_SLOT, &reason);
    if (result != EQUIP_ERR_OK)
        SendEquipError(result, srcItem, nullptr);
}

// Section 4.3: no class named
bool Player::PlaceUnnamedEquipItem(Item* item, uint8 namedSlot, uint8& group, uint8& newChoice)
{
    group = NULL_SLOT;
    newChoice = MW_EQUIP_CHOICE_KEEP;
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || !IsItemJudgedByClass(proto) || (m_mwClassSet.flags & MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) == 0 || !IsInWorld())
        return false;
    if (!IsCarriedBagPos(item->GetBagSlot(), item->GetSlot()) || GetItemByPos(item->GetBagSlot(), item->GetSlot()) != item)
        return false;                                       // from the bank, another stock slot: the stock rules as before
    // Stage 8 chunk 8.5b: a Face or Arms item fits no stock slot, so a right-click or a drop on any stock slot names no place for it: its group's place of
    // the class the rules below pick (always done here: group 19, 20, 21 or 22 must never reach the stock equip, whose slot of that number is a bag slot).
    // R8a-5 (W6): the lowest no-stock group the item fits (each such type fits one; Ammunition, 21, is the opted-in INVTYPE_AMMO).  MW-DEV T1174-C
    // (Lane Core M1): only for an item with NO stock group.  An instrument (hand groups and 22) takes the stock path below like any hand item, and
    // reaches the Instrument place only by a drop on it (HandleClientClassEquipmentSwap)
    if (uint32 const noStock = GetAutoPlaceGroupMaskOfItem(proto) & MW_EQUIP_GROUP_NO_STOCK_MASK)
    {
        uint8 noStockGroup = MW_EQUIP_GROUP_NO_STOCK_FIRST;
        while ((noStock & (1u << noStockGroup)) == 0)
            ++noStockGroup;
        return _PlaceUnnamedNoStockItem(item, noStockGroup);
    }
    if (namedSlot != NULL_SLOT && namedSlot >= EQUIPMENT_SLOT_END)
        return false;

    // The fitting groups: the stock slots FindEquipSlot allows for the item (dual wield, Titan's Grip, a relic's class), only the named one when a
    // slot is named; an empty one first
    std::vector<uint8> fitting;
    // MW-DEV R8a-6 review (W7): never a covered group (FindEquipSlot names any slot it is asked for); a named covered slot leaves none, and the stock
    // path refuses it (CanEquipItem, MW_EQUIP_REFUSED_COVERED).  0 with no covering handler
    uint32 const covered = _GetActiveCoveredGroups();
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
        if ((namedSlot == NULL_SLOT || g == namedSlot) && (covered & (1u << g)) == 0 && FindEquipSlot(proto, g, true) == g)
            fitting.push_back(g);
    // A stock slot is free when empty, but the off hand is not free under a two-hander (as FindEquipSlot's own search has it)
    auto isFreeStock = [this](uint8 g) { return m_items[g] == nullptr && (g != EQUIPMENT_SLOT_OFFHAND || !IsTwoHandUsed()); };
    std::stable_partition(fitting.begin(), fitting.end(), isFreeStock);
    if (fitting.empty())
        return false;                                       // the stock path answers (the item does not go there)

    // Rule 1: a fitting group whose chosen class may wear it: the stock equip or swap there
    for (uint8 g : fitting)
    {
        uint8 const choice = m_mwClassSet.equipChoice[g];
        if (choice != MW_EQUIP_CHOICE_NONE && CanClassWearItem(uint8(choice - 1), proto, false, g) == EQUIP_ERR_OK)
        {
            group = g;
            return false;
        }
    }

    // T1330: where another class's item is the active one it only goes into the row, and may be below its level outside Norrath
    auto intoRow = [this](uint8 n, uint8 g) { return m_items[g] && m_mwClassSet.equipChoice[g] != MW_EQUIP_CHOICE_NONE && m_mwClassSet.equipChoice[g] != n + 1; };
    // The candidates: the active classes that may wear it in a fitting group (Primary, Secondary, Bonus)
    int8 first = -1;
    InventoryResult levelRefusal = EQUIP_ERR_OK;
    std::string levelReason;
    InventoryResult handlerRefusal = EQUIP_ERR_OK;          // R8a-2 (W2): the first class-rule refusal whose code is the world's own, and its raw text
    std::string handlerReason;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && first < 0; ++n)
    {
        for (uint8 g : fitting)
        {
            std::string why;
            bool handlerCode = false;
            std::string handlerText;
            InventoryResult result = CanClassWearItem(n, proto, false, g, &why, &handlerCode, &handlerText, intoRow(n, g));
            if (result == EQUIP_ERR_OK)
            {
                first = int8(n);
                break;
            }
            if (result == EQUIP_ERR_CANT_EQUIP_LEVEL_I && levelRefusal == EQUIP_ERR_OK)
            {
                levelRefusal = result;
                levelReason = why;
            }
            if (handlerCode && handlerRefusal == EQUIP_ERR_OK)
            {
                handlerRefusal = result;
                handlerReason = handlerText;
            }
        }
    }

    // Rule 3: no candidate.  R8a-2 (W2): a level refusal answers first, as on trunk; else a code of the world's own is sent with its raw text as the
    // only chat line (the core's own line when the text is empty); else trunk's
    if (first < 0)
    {
        bool const byHandler = levelRefusal == EQUIP_ERR_OK && handlerRefusal != EQUIP_ERR_OK;
        InventoryResult const result = levelRefusal != EQUIP_ERR_OK ? levelRefusal : byHandler ? handlerRefusal : EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        _ClearClassRefusalText();                           // this line is the one printed (no leftover of a probe)
        SendEquipError(result, item, nullptr);
        ChatHandler(GetSession()).PSendSysMessage("{}", levelRefusal != EQUIP_ERR_OK ? Acore::StringFormat("You cannot wear that yet: {}.", levelReason)
            : byHandler && !handlerReason.empty() ? handlerReason
            : Acore::StringFormat("You have no {} class that can wear that.", MWWorlds::GetWorldName(proto->World)));
        // Round 33: the reason first (errgate's kind holds it, so a designed refusal gets an allow line); the old text follows unchanged
        LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem not placed (no active class may wear it): player {} ({}): {} not placed (equip result {}): no active class may wear it in a fitting group", GetName(),
            GetGUID().GetCounter(), DescribeItem(item), uint32(result));
        return true;
    }

    // Rule 2: the first candidate and its first fitting group (an empty stock slot first)
    uint8 const n1 = uint8(first);
    std::vector<uint8> groups;
    for (uint8 g : fitting)
        if (CanClassWearItem(n1, proto, false, g, nullptr, nullptr, nullptr, intoRow(n1, g)) == EQUIP_ERR_OK)
            groups.push_back(g);
    uint8 const g1 = groups.front();
    if (isFreeStock(g1) || (m_items[g1] && m_mwClassSet.equipChoice[g1] == MW_EQUIP_CHOICE_NONE))
    {
        // An empty place, or one no class owns: worn, and that class becomes the chosen one (D142, Y11).  Never a class that holds a container item
        // for the group (8.1's rule, D230: it would have two): the next class that may wear it and holds none there; when every one holds one, the
        // item goes into the first one's container below, its item there going to this item's bag place
        if (!GetClassContainerItem(n1, g1))
        {
            group = g1;
            newChoice = uint8(n1 + 1);
            return false;
        }
        for (uint8 n = uint8(n1 + 1); n < MAX_MW_CLASS_SLOTS; ++n)
        {
            if (CanClassWearItem(n, proto, false, g1) == EQUIP_ERR_OK && !GetClassContainerItem(n, g1))
            {
                group = g1;
                newChoice = uint8(n + 1);
                return false;
            }
        }
    }

    // Into the first candidate's container: a fitting group whose place there is free first, else its first one (a swap)
    uint8 target = groups.front();
    for (uint8 g : groups)
    {
        if (!GetClassContainerItem(n1, g))
        {
            target = g;
            break;
        }
    }
    std::string reason;
    std::string const name = proto->Name1;
    bool stockErrorSent = false;                            // MW-DEV small fix: SwapItem already answered a refusal; no second error
    InventoryResult result = WearClassEquipmentItem(n1, target, item, &reason, &stockErrorSent);
    if (result != EQUIP_ERR_OK)
    {
        // R8a-2 (W2): a class-rule code of the world's own (kept by _CanPutClassItemIn) sends its raw text in place of the core's line
        std::string handlerText;
        bool const byHandler = _TakeClassRefusalText(result, handlerText);
        if (!stockErrorSent)
            SendEquipError(result, item, nullptr);
        if (byHandler)
            ChatHandler(GetSession()).PSendSysMessage("{}", handlerText);
        else if (!reason.empty() && reason != MW_CLASS_REFUSED_BY_MODULE)   // R8a proof r1 (T2c): the module sent its own line; one line only
            ChatHandler(GetSession()).PSendSysMessage("You cannot put that into a class's slot now: {}.", reason);
        // Round 33: the reason first (errgate's kind holds it, so a designed refusal gets an allow line); the old text follows unchanged
        LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem not placed ({}): player {} ({}): {} for the {} class's container at group {} not placed (equip result {}): {}", reason.empty() ? std::string("-") : reason, GetName(),
            GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(n1), uint32(target), uint32(result), reason.empty() ? std::string("-") : reason);
        return true;
    }
    // Section 4.3 rule 2, "equipping into an empty place always works at once": the stock slot of that group is empty (its class held a container item
    // there, which has just gone to this item's bag place), so that class becomes the chosen one and the item is worn.  A refusal (combat, a stun)
    // leaves it in the container, with the chat line
    if (isFreeStock(target))
    {
        InventoryResult const choiceResult = SetEquipmentChoice(target, uint8(n1 + 1));
        _ClearClassRefusalText();                           // R8a-2 review: the result is not sent here, so no kept text outlives it
        if (choiceResult == EQUIP_ERR_OK)
            return true;
    }
    ChatHandler(GetSession()).PSendSysMessage("{} is now in your {}'s {} slot, which is not the active one.", name,
        sMWClassMgr->GetClassName(m_mwClassSet.slots[n1].cls), GetEquipGroupName(target));
    return true;
}

uint8 Player::BeginUnnamedEquipChoice(uint8 group, uint8 newChoice)
{
    if (group >= EQUIPMENT_SLOT_END || newChoice == MW_EQUIP_CHOICE_KEEP)
        return MW_EQUIP_CHOICE_KEEP;
    uint8 const oldChoice = m_mwClassSet.equipChoice[group];
    m_mwClassSet.equipChoice[group] = newChoice;            // held for the stock equip's judge; made lasting below only when the item went on
    return oldChoice;
}

void Player::EndUnnamedEquipChoice(uint8 group, uint8 oldChoice, uint8 newChoice, Item* item)
{
    if (group >= EQUIPMENT_SLOT_END || newChoice == MW_EQUIP_CHOICE_KEEP || oldChoice == MW_EQUIP_CHOICE_KEEP)
        return;
    if (m_items[group] != item)
    {
        m_mwClassSet.equipChoice[group] = oldChoice;        // refused: nothing changed
        return;
    }
    _SetEquipChoiceNow(group, newChoice);
    LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem: player {} ({}): {} equipped in stock slot {} ({}); the {} class is now the chosen one there (was choice {})",
        GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(group), GetEquipGroupName(group), GetClassSlotName(uint8(newChoice - 1)), uint32(oldChoice));
    SendClassEquipment();
}

// Section 4.6: the off hand item has a home when its group's chosen class is a class slot with a container whose off hand place is free.  MW-DEV R8a-6
// (W7): for any stock slot (a covered item goes home the same way); the off hand's callers pass EQUIPMENT_SLOT_OFFHAND
bool Player::_CanStockItemGoHome(uint8 slot) const
{
    if (slot >= EQUIPMENT_SLOT_END || !IsInWorld() || !m_mwClassSet.loaded || (m_mwClassSet.flags & MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) == 0 || IsProfileSwapReloading())
        return false;
    Item* item = m_items[slot];
    if (!item || !IsItemJudgedByClass(item->GetTemplate()))
        return false;
    uint8 const choice = m_mwClassSet.equipChoice[slot];
    if (choice == MW_EQUIP_CHOICE_NONE || choice > MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[choice - 1].IsSet())
        return false;
    return _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, choice) && !GetClassContainerItem(uint8(choice - 1), slot);
}

bool Player::_SendStockItemHome(uint8 slot)
{
    if (!_CanStockItemGoHome(slot))
        return false;
    Item* item = m_items[slot];
    uint8 const owner = uint8(m_mwClassSet.equipChoice[slot] - 1);
    RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
    _OnClassItemLeftStock(item);
    _StoreInClassContainer(owner, slot, item, true);
    _RequeueItemLast(item);
    _SetEquipChoiceNow(slot, MW_EQUIP_CHOICE_NONE);
    if (slot == EQUIPMENT_SLOT_OFFHAND)
        LOG_INFO("server.mwclass", "Player::AutoUnequipOffhandIfNeed: player {} ({}): {} from the off hand to the {} class's container; the off hand's choice is now 0",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(owner));
    else
        LOG_INFO("server.mwclass", "Player::_AutoUnequipCoveredIfNeed: player {} ({}): {} from stock slot {} ({}) to the {} class's container; the group's choice is now 0",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(slot), GetEquipGroupName(slot), GetClassSlotName(owner));
    if (ItemTemplate const* proto = item->GetTemplate())
        ChatHandler(GetSession()).PSendSysMessage("{} went back to your {}'s {} slot.", proto->Name1, sMWClassMgr->GetClassName(m_mwClassSet.slots[owner].cls),
            GetEquipGroupName(slot));
    SendClassEquipment();
    return true;
}

// MW-DEV R8a-6 (W7, A1): invariant C1, kept as the two-hander keeps the off hand free (AutoUnequipOffhandIfNeed).  The coverage is worked out again after
// each move (a moved item may have covered another).  Two items covering each other (only a load can bring that) lose the lower slot's.  The items with
// no home go first, so the bag room CanEquipItem found for them is still there; one with a home takes the bags only when they still have room
void Player::_AutoUnequipCoveredIfNeed()
{
    if (!sMWClassMgr->HasCoveredGroups())
        return;
    bool const atLogin = GetSession() && GetSession()->PlayerLoading() && !IsProfileSwapReloading();   // a switch's reload sets PlayerLoading too
    for (uint8 pass = 0; pass < 2; ++pass)
    {
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        {
            Item* item = m_items[slot];
            if (!item)
                continue;
            uint32 const covered = _GetActiveCoveredGroups(slot);
            if ((covered & (1u << slot)) == 0)
                continue;
            if ((pass == 0) == _CanStockItemGoHome(slot))
                continue;
            if (atLogin)
                LOG_ERROR("server.mwclass", "Player::_AutoUnequipCoveredIfNeed: player {} ({}): migration error: {} in stock slot {} ({}) logged in under a worn item that covers that group (covered mask 0x{:X}); it is taken off",
                    GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(slot), GetEquipGroupName(slot), covered);

            // The bags first, as the off hand: the item stays where the player finds it, and its group's choice stays.  R8a-6 review: an item with a
            // home (pass 1) leaves the bag place CanEquipItem booked for the off hand a two-hander takes off next (AutoUnequipOffhandIfNeed, after this)
            // when that off hand has no home: it takes the bags only when both fit, else it goes home
            bool bagsFit = true;
            if (pass == 1 && IsTwoHandUsed() && item != m_items[EQUIPMENT_SLOT_OFFHAND])
                if (Item* offItem = m_items[EQUIPMENT_SLOT_OFFHAND]; offItem && (_GetActiveCoveredGroups(EQUIPMENT_SLOT_OFFHAND) & (1u << EQUIPMENT_SLOT_OFFHAND)) == 0
                    && !_CanStockItemGoHome(EQUIPMENT_SLOT_OFFHAND))
                {
                    Item* both[2] = { item, offItem };
                    bagsFit = CanStoreItems(both, 2, nullptr) == EQUIP_ERR_OK;
                }
            ItemPosCountVec dest;
            if (bagsFit && CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false) == EQUIP_ERR_OK)
            {
                RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
                StoreItem(dest, item, true);
                LOG_INFO("server.mwclass", "Player::_AutoUnequipCoveredIfNeed: player {} ({}): {} from covered stock slot {} ({}) to the bags",
                    GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(slot), GetEquipGroupName(slot));
                continue;
            }
            if (_SendStockItemHome(slot))
                continue;
            // The mail last, as the off hand's (Player::AutoUnequipOffhandIfNeed)
            LOG_INFO("server.mwclass", "Player::_AutoUnequipCoveredIfNeed: player {} ({}): {} from covered stock slot {} ({}) by mail: no room in the bags and no home",
                GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(slot), GetEquipGroupName(slot));
            MoveItemFromInventory(INVENTORY_SLOT_BAG_0, slot, true);
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            item->DeleteFromInventoryDB(trans);
            item->SaveToDB(trans);
            std::string subject = GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM);
            MailDraft(subject, "There were problems with equipping one or several items").AddItem(item).SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED);
            CharacterDatabase.CommitTransaction(trans);
        }
    }
    _SendCoveredGroupsIfChanged();
}

// R8a-6 (W7): Lane UI draws the covered cells from SMSG_MW_EQUIPMENT's covered-groups mask, so a change of it is sent (an equip or take-off of a covering
// item: EquipItem, RemoveItem, DestroyItem; a choice change and the login send the whole message anyway).  MW-DEV T883: version 2 also names each
// covered group's coverer slot, so a change of a coverer slot under the same mask is sent too (a covering item swapped for another covering item in
// another slot).  Only the mask's bits are compared (an uncovered group's entry means nothing)
void Player::_SendCoveredGroupsIfChanged()
{
    if (!sMWClassMgr->HasCoveredGroups() || !IsInWorld() || !m_mwClassSet.loaded || IsProfileSwapReloading())
        return;
    MWCovererSlots coverers;
    uint32 const covered = _GetActiveCoverers(coverers);
    bool changed = covered != m_mwSentCoveredGroups;
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END && !changed; ++g)
        if ((covered & (1u << g)) != 0 && coverers[g] != m_mwSentCoverers[g])
            changed = true;
    if (changed)
        SendClassEquipment();
}

// Section 4.7: the unique count's view of the class containers (CanTakeMoreSimilarItems only)
uint32 Player::_GetClassContainerItemCount(uint32 entry, Item* skipItem) const
{
    uint32 count = 0;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (Bag* container = _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(n + 1)))
            count += container->GetItemCount(entry, skipItem);
    return count;
}

uint32 Player::_GetClassContainerItemCountWithLimitCategory(uint32 limitCategory, Item* skipItem) const
{
    uint32 count = 0;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (Bag* container = _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, uint8(n + 1)))
            count += container->GetItemCountWithLimitCategory(limitCategory, skipItem);
    return count;
}

// The coordinator's point 2: for every active class and group at most one item (in the stock slot when the class is the chosen one, else in its
// container); a chosen class's item never in its container; a choice of 0 only for an empty stock slot or one holding an item no class owns
void Player::CheckClassEquipmentInvariant(std::vector<std::string>& breaches) const
{
    if (!m_mwClassSet.loaded || !m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet())
        return;
    // MW-DEV R8a-6 (W7): C1, no worn stock item in a group another worn stock item covers
    if (sMWClassMgr->HasCoveredGroups())
        for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
            if (m_items[slot] && (_GetActiveCoveredGroups(slot) & (1u << slot)) != 0)
                breaches.push_back(Acore::StringFormat("{} is worn in stock slot {} ({}), a group another worn item covers (C1)", DescribeItem(m_items[slot]),
                    uint32(slot), GetEquipGroupName(slot)));
    std::set<ObjectGuid::LowType> seen;
    auto see = [&](Item const* item, std::string const& where)
    {
        if (!seen.insert(item->GetGUID().GetCounter()).second)
            breaches.push_back(Acore::StringFormat("{} is in two places (again at {})", DescribeItem(item), where));
        if (item->GetOwnerGUID() != GetGUID())
            breaches.push_back(Acore::StringFormat("{} at {} is owned by another character", DescribeItem(item), where));
    };
    for (uint8 index = 1; index <= WORLD_CONTAINER_CLASS_SLOT_COUNT; ++index)
    {
        uint8 const n = uint8(index - 1);
        Bag* container = _GetWorldContainer(WORLD_CONTAINER_CLASS_EQUIPMENT, index);
        bool const classSet = n < MAX_MW_CLASS_SLOTS && m_mwClassSet.slots[n].IsSet();
        if (classSet && !container)
            breaches.push_back(Acore::StringFormat("the {} class slot is filled and has no container", GetClassSlotName(n)));
        if (!container)
            continue;
        uint8 const address = GetWorldContainerAddress(WORLD_CONTAINER_CLASS_EQUIPMENT, index);
        for (uint8 slot = 0; slot < WORLD_CONTAINER_SIZE; ++slot)
        {
            Item* item = container->GetItemByPos(slot);
            if (!item)
                continue;
            std::string const where = Acore::StringFormat("container {} slot {}", uint32(address), uint32(slot));
            see(item, where);
            if (!classSet)
            {
                breaches.push_back(Acore::StringFormat("{} is in the container of an empty class slot ({})", DescribeItem(item), where));
                continue;
            }
            if (item->GetBagSlot() != address || item->GetSlot() != slot)
                breaches.push_back(Acore::StringFormat("{} at {} says it is at bag {} slot {}", DescribeItem(item), where, uint32(item->GetBagSlot()), uint32(item->GetSlot())));
            if (slot >= MW_EQUIP_GROUP_COUNT || (GetClassEquipmentGroupMask(n) & (1u << slot)) == 0)
            {
                breaches.push_back(Acore::StringFormat("{} is at {}, no group of the {} class", DescribeItem(item), where, GetClassSlotName(n)));
                continue;
            }
            if ((GetEquipGroupMaskOfItem(item->GetTemplate()) & (1u << slot)) == 0)
                breaches.push_back(Acore::StringFormat("{} at {} does not fit group {}", DescribeItem(item), where, uint32(slot)));
            // Stage 8 chunk 8.5b: a group with no stock slot (Face, Arms) keeps its chosen class's item in the container
            if (slot < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[slot] == n + 1)
                breaches.push_back(Acore::StringFormat("{} at {}: the {} class is the chosen one at group {}, so its item belongs in the stock slot", DescribeItem(item), where,
                    GetClassSlotName(n), uint32(slot)));
            if (CanClassWearItem(n, item->GetTemplate(), true, slot) != EQUIP_ERR_OK)
                breaches.push_back(Acore::StringFormat("{} at {}: the {} class may not wear it", DescribeItem(item), where, GetClassSlotName(n)));
        }
    }
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        uint8 const choice = m_mwClassSet.equipChoice[g];
        if (choice > MAX_MW_CLASS_SLOTS || (choice != MW_EQUIP_CHOICE_NONE && !m_mwClassSet.slots[choice - 1].IsSet()))
            breaches.push_back(Acore::StringFormat("group {} chooses {}, an empty or unknown class slot", uint32(g), uint32(choice)));
        else if (choice != MW_EQUIP_CHOICE_NONE && (GetClassEquipmentGroupMask(uint8(choice - 1)) & (1u << g)) == 0)
            breaches.push_back(Acore::StringFormat("group {} chooses the {} class, which has no such group", uint32(g), GetClassSlotName(uint8(choice - 1))));
        if (g >= EQUIPMENT_SLOT_END)
            continue;
        Item* worn = m_items[g];
        if (!worn)
            continue;
        see(worn, Acore::StringFormat("stock slot {}", uint32(g)));
        // Stage 8 chunk 8.5b (the coordinator's point 2): no item of type 29 or 31 in a stock slot.  MW-DEV T1174-C (Lane Core M1): an item with a
        // no-stock group is a breach in a stock slot only when that slot is not one of its own groups too (an instrument in its hand is not)
        uint32 const wornGroups = GetEquipGroupMaskOfItem(worn->GetTemplate());
        if ((wornGroups & MW_EQUIP_GROUP_NO_STOCK_MASK) != 0 && (wornGroups & (1u << g)) == 0)
            breaches.push_back((wornGroups & MW_EQUIP_GROUP_STOCK_MASK) == 0
                ? Acore::StringFormat("stock slot {} holds {}, a Face, Arms or class Ammunition item (inventory type {}), which has no stock slot", uint32(g), DescribeItem(worn),
                    uint32(worn->GetTemplate()->InventoryType))
                : Acore::StringFormat("stock slot {} holds {}, an Instrument item (inventory type {}) that does not fit that slot", uint32(g), DescribeItem(worn),
                    uint32(worn->GetTemplate()->InventoryType)));
        if (choice == MW_EQUIP_CHOICE_NONE)
        {
            if (IsItemJudgedByClass(worn->GetTemplate()))
                breaches.push_back(Acore::StringFormat("stock slot {} holds {}, a class's item, and its group chooses no class", uint32(g), DescribeItem(worn)));
        }
        else if (choice <= MAX_MW_CLASS_SLOTS && m_mwClassSet.slots[choice - 1].IsSet() && IsItemJudgedByClass(worn->GetTemplate())
            && CanClassWearItem(uint8(choice - 1), worn->GetTemplate(), true, g) != EQUIP_ERR_OK)
            breaches.push_back(Acore::StringFormat("stock slot {} holds {}, which its owner (the {} class) may not wear", uint32(g), DescribeItem(worn), GetClassSlotName(uint8(choice - 1))));
    }
    // Stage 8 chunk 8.5b: what is applied from the class containers is exactly what should be (the chosen class's unbroken item at Face and Arms, nothing
    // while the effects are held off), and an applied item is in its place
    for (uint8 g = MW_EQUIP_GROUP_NO_STOCK_FIRST; g < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++g)
    {
        Item* applied = GetClassContainerItemInEffect(g);
        Item* wanted = _GetClassContainerItemWantedInEffect(g);
        if (applied != wanted)
            breaches.push_back(Acore::StringFormat("group {} ({}) has {} in effect where {} should be", uint32(g), GetEquipGroupName(g),
                applied ? DescribeItem(applied) : std::string("nothing"), wanted ? DescribeItem(wanted) : std::string("nothing")));
        if (applied)
        {
            uint8 const choice = m_mwClassSet.equipChoice[g];
            if (choice == MW_EQUIP_CHOICE_NONE || choice > MAX_MW_CLASS_SLOTS || GetClassContainerItem(uint8(choice - 1), g) != applied)
                breaches.push_back(Acore::StringFormat("{} is in effect at group {} but is not the chosen class's item there", DescribeItem(applied), uint32(g)));
        }
    }
}

// Research 12 section 7.2, SMSG_MW_EQUIPMENT (0x545), little endian: uint8 version (MW_EQUIPMENT_PACKET_VERSION, 2); for the Primary, the Secondary and
// the Bonus: uint8 world (255 for an empty slot), uint16 class id, uint8 Lua container id (125 to 127; 0 for an empty slot), uint32 group mask; then
// uint8 group count (23 since T1174-C) and one uint8 choice per group (0 none, 1 Primary, 2 Secondary, 3 Bonus).  New fields only at the end.  Sent after the class
// set (Player::SendClassSet: the login and every class switch) and whenever a choice changes in the world.  MW-DEV R8a-6 (W7): then uint32 covered
// groups (bit g: stock group g is covered by a worn item, _GetActiveCoverers; 0 with no covering handler).  MW-DEV T883, version 2: then for each set
// bit of that mask, in ascending group order, uint8 the stock equipment slot (0-18) of the worn item covering that group (two items covering one
// group: the lowest slot).  Size 53 + popcount(covered) bytes (53 to 72; 52 to 71 with 22 groups before T1174-C).  Resent when the mask or a coverer
// slot changes (_SendCoveredGroupsIfChanged).  Version 1 ended at the mask (52 bytes with 22 groups)
void Player::SendClassEquipment()
{
    if (!m_mwClassSet.loaded || !GetSession())
        return;
    // MW-DEV 67a (Lane Core Q-67-3): while a set is worn the sends are held and one is owed; the last release sends it (ReleaseClassEquipmentSend)
    if (m_mwEquipSendHold)
    {
        m_mwEquipSendPending = true;
        return;
    }
    m_mwEquipSendPending = false;
    WorldPacket data(SMSG_MW_EQUIPMENT, 1 + MAX_MW_CLASS_SLOTS * 8 + 1 + MW_EQUIP_GROUP_COUNT + 4 + EQUIPMENT_SLOT_END);
    data << uint8(MW_EQUIPMENT_PACKET_VERSION);
    std::string classes;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        MWActiveClass const& cls = m_mwClassSet.slots[n];
        if (!cls.IsSet())
        {
            data << uint8(MW_CLASS_WORLD_NONE) << uint16(0) << uint8(0) << uint32(0);
            classes += " -";
            continue;
        }
        uint32 const mask = GetClassEquipmentGroupMask(n);
        data << uint8(cls.cls.world) << uint16(cls.cls.id) << uint8(MW_CLASS_EQUIPMENT_LUA_CONTAINER + n) << uint32(mask);
        classes += Acore::StringFormat(" ({},{},{},0x{:X})", uint32(cls.cls.world), uint32(cls.cls.id), uint32(MW_CLASS_EQUIPMENT_LUA_CONTAINER + n), mask);
    }
    data << uint8(MW_EQUIP_GROUP_COUNT);
    std::string choices;
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        data << uint8(m_mwClassSet.equipChoice[g]);
        choices += char('0' + std::min<uint8>(m_mwClassSet.equipChoice[g], 9));
    }
    m_mwSentCoveredGroups = _GetActiveCoverers(m_mwSentCoverers);   // MW-DEV R8a-6 (W7); T883: the mask and its coverer slots from one loop
    data << uint32(m_mwSentCoveredGroups);
    std::string coverers;                                   // T883: "group:slot" per covered group, as sent
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
    {
        if ((m_mwSentCoveredGroups & (1u << g)) == 0)
            continue;
        data << uint8(m_mwSentCoverers[g]);
        coverers += Acore::StringFormat("{}{}:{}", coverers.empty() ? "" : ",", uint32(g), uint32(m_mwSentCoverers[g]));
    }
    SendDirectMessage(&data);
    LOG_INFO("server.mwclass", "Player::SendClassEquipment: player {} ({}): SMSG_MW_EQUIPMENT version {}, {} bytes: classes{}; choices {}; covered 0x{:X}; coverers {}", GetName(),
        GetGUID().GetCounter(), uint32(MW_EQUIPMENT_PACKET_VERSION), uint32(data.size()), classes, choices, m_mwSentCoveredGroups, coverers.empty() ? std::string("-") : coverers);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Stage 8 chunk 8.5b: Face and Arms in effect (MWDevNotes research 12 sections 5.5, 6.3 and 6.4; E:\MW\SHARED.md section 10).
//
// Groups 19 (Face, inventory type 29) and 20 (Arms, 31) have no stock slot.  Their item lives in its class's container always and is IN EFFECT while
// its class is the chosen one for the group, the item is not broken and the effects are not held off (_GetClassContainerItemWantedInEffect).
// - _ApplyClassContainerItemMods is the one function that applies or removes such an item's effects: _ApplyItemBonuses with a stand-in armor slot (the
//   slot only reaches two module hooks and picks no weapon path) and ApplyItemEquipSpell.  No item set, no enchantment, no socket, no weapon path:
//   no converted Face or Arms item has a set, a socket or a random property (research 12 section 2.7), ApplyEnchantment needs IsEquipped, and an
//   enchantment or gem put on such an item would simply never be applied.  Its procs on hit (CastItemCombatSpell) are not reached either.
// - Its use spells are (chunk 8.5u): the use handler (WorldSession::HandleUseItemOpcode) admits the one container address whose item IS the item in
//   effect for its group (GetClassContainerItemInEffectAt) and counts it as worn for its "only in equipped state" test, nothing else; every other
//   container address is refused as before.  An item coming into effect by the player's hand (a wear, a move, a change of the choice) gets the stock
//   30 second equip cooldown on its use spells (_UpdateClassContainerItemsInEffect's byHand); a login, a switch's reload, the walkers, a break and
//   a repair do not.  A use spell's last charge destroys the item through DestroyItem, whose _OnClassContainerItemLeaving takes its effects off once.
// - It keeps the record m_mwClassItemInEffect (one item per group) and refuses, with an error line, an apply while the group's record is filled or
//   the item is in effect elsewhere, and a removal of an item the record does not name.  So apply and remove can never run twice in a row for one
//   item, whoever calls: the second call logs "REFUSED" and changes nothing.
// - _UpdateClassContainerItemsInEffect brings the record to what should be in effect now (the old item off first, then the new one on): every
//   change of choice, wear, move, break, repair and load ends with it.  _HoldClassContainerItemEffects holds every such item off (the walkers that
//   take every worn item off, a class switch's reload) and lets them back.
// - _OnClassContainerItemLeaving runs inside the primitives that take an item out of a container (RemoveItem, DestroyItem): whatever path removes
//   an item in effect (a take-off, a move, a swap, a timer, a script), its effects come off exactly once, at that moment.
// - GetItemByGuid never finds an item in a container; the spell code's cast item lookup asks GetItemInEffectByGuid.
//
// Threads: the player's own thread, as the rest of this file (its map's update, or the world thread for a login or a GM command while no map
// updates).  Only this character's items, choices and record are touched; the module hooks fired (OnPlayerEquip, OnPlayerUnequip) run there too.
// ---------------------------------------------------------------------------------------------------------------------------------------------------

namespace
{
    bool IsNoStockGroup(uint8 group)
    {
        return group >= MW_EQUIP_GROUP_NO_STOCK_FIRST && group < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT;
    }

    // The stock slot _ApplyItemBonuses is given for an item of a group with no stock slot: an armor slot of the same body part (it reaches only the
    // hooks OnPlayerCustomScalingStatValueBefore and OnPlayerApplyItemModsBefore, which no module of this tree implements, and picks no weapon path).
    // R8a-5 (W6): Ammunition (21) stands in as the shirt, never the ranged slot (that would take _ApplyWeaponDamage's weapon path).  MW-DEV T1174-C
    // (Lane Core M3): Instrument (22) stands in as the shirt too, never a hand slot (the same weapon path), whether or not the instrument has stats
    uint8 GetNoStockGroupStandInSlot(uint8 group)
    {
        switch (group)
        {
            case MW_EQUIP_GROUP_ARMS:       return uint8(EQUIPMENT_SLOT_SHOULDERS);
            case MW_EQUIP_GROUP_AMMO:       return uint8(EQUIPMENT_SLOT_BODY);
            case MW_EQUIP_GROUP_INSTRUMENT: return uint8(EQUIPMENT_SLOT_BODY);
            default:                        return uint8(EQUIPMENT_SLOT_HEAD);      // Face
        }
    }
}

Item* Player::GetClassContainerItemInEffect(uint8 group) const
{
    return IsNoStockGroup(group) ? m_mwClassItemInEffect[group - MW_EQUIP_GROUP_NO_STOCK_FIRST] : nullptr;
}

// MW-DEV R8a-5 (W6, Lane RO need A3): a shot from the Ammunition place (or any stack in effect at a no-stock group).  The last one destroys the stack
// by DestroyItem at its container address: _OnClassContainerItemLeaving takes its effects off once and fires OnPlayerUnequip, and the item's rows
// (item_instance, character_world_item) go at the next save as for any destroyed item.  Not DestroyItemCount: no count sees a class container
uint32 Player::ConsumeClassContainerItemInEffect(uint8 group, uint32 count)
{
    Item* item = GetClassContainerItemInEffect(group);
    if (!item || count == 0)
        return 0;
    uint32 const had = item->GetCount();
    uint32 const taken = std::min(count, had);
    if (taken == had)
    {
        uint8 const bag = item->GetBagSlot();
        uint8 const slot = item->GetSlot();
        LOG_INFO("server.mwclass", "Player::ConsumeClassContainerItemInEffect: player {} ({}): {} at group {} ({}): {} of {} taken; the stack is used up and destroyed",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(group), GetEquipGroupName(group), taken, had);
        DestroyItem(bag, slot, true);
        _UpdateClassContainerItemsInEffect(true);
        return taken;
    }
    item->SetCount(had - taken);
    if (IsInWorld())
        item->SendUpdateToPlayer(this);
    item->SetState(ITEM_CHANGED, this);
    LOG_DEBUG("server.mwclass", "Player::ConsumeClassContainerItemInEffect: player {} ({}): {} at group {} ({}): {} taken, {} left", GetName(), GetGUID().GetCounter(),
        DescribeItem(item), uint32(group), GetEquipGroupName(group), taken, had - taken);
    return taken;
}

Item* Player::GetItemInEffectByGuid(ObjectGuid guid) const
{
    if (Item* item = GetItemByGuid(guid))
        return item;
    for (Item* item : m_mwClassItemInEffect)
        if (item && item->GetGUID() == guid)
            return item;
    return nullptr;
}

Item* Player::GetClassEquipmentItemByGuid(ObjectGuid guid) const
{
    for (uint8 classSlot = 0; classSlot < MAX_MW_CLASS_SLOTS; ++classSlot)
        for (uint8 group = 0; group < MW_EQUIP_GROUP_COUNT; ++group)
            if (Item* item = GetClassContainerItem(classSlot, group))
                if (item->GetGUID() == guid)
                    return item;
    return nullptr;
}

Item* Player::GetClassContainerItemInEffectAt(uint8 bag, uint8 slot) const
{
    uint8 block;
    uint8 world;
    if (!IsNoStockGroup(slot) || !GetWorldContainerOfAddress(bag, block, world) || block != WORLD_CONTAINER_CLASS_EQUIPMENT)
        return nullptr;
    Item* item = GetItemByPos(bag, slot);
    return item && GetClassContainerItemInEffect(slot) == item ? item : nullptr;
}

bool Player::_ApplyClassContainerItemMods(Item* item, uint8 group, bool apply)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || !IsNoStockGroup(group))
        return false;
    uint8 const index = uint8(group - MW_EQUIP_GROUP_NO_STOCK_FIRST);
    if (apply)
    {
        // The guard: a group has at most one item in effect, and an item is in effect at most once
        Item* elsewhere = nullptr;
        for (uint8 i = 0; i < MW_EQUIP_GROUP_NO_STOCK_COUNT; ++i)
            if (i != index && m_mwClassItemInEffect[i] == item)
                elsewhere = item;
        if (m_mwClassItemInEffect[index] || elsewhere)
        {
            Item const* holder = m_mwClassItemInEffect[index] ? m_mwClassItemInEffect[index] : elsewhere;
            LOG_ERROR("entities.player", "Player::_ApplyClassContainerItemMods: player {} ({}): REFUSED a second apply: {} at group {} ({}) was to be put in effect while {} is "
                "in effect{}; nothing was applied (the stats would have doubled)", GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(group), GetEquipGroupName(group),
                DescribeItem(holder), elsewhere ? " at the other group" : " there");
            return false;
        }
        // The record first: the equip spells' triggered cast finds its cast item through GetItemInEffectByGuid (Spell::UpdatePointers)
        m_mwClassItemInEffect[index] = item;
        _ApplyItemBonuses(proto, GetNoStockGroupStandInSlot(group), true);
        ApplyItemEquipSpell(item, true);
    }
    else
    {
        if (m_mwClassItemInEffect[index] != item)
        {
            LOG_ERROR("entities.player", "Player::_ApplyClassContainerItemMods: player {} ({}): REFUSED a removal: {} at group {} ({}) is not in effect ({} is); nothing was taken "
                "off (the stats would have been lost)", GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(group), GetEquipGroupName(group),
                m_mwClassItemInEffect[index] ? DescribeItem(m_mwClassItemInEffect[index]) : std::string("nothing"));
            return false;
        }
        // Whatever its durability now (a break takes it out after the durability fell): what was applied comes off
        ApplyItemEquipSpell(item, false);
        _ApplyItemBonuses(proto, GetNoStockGroupStandInSlot(group), false);
        m_mwClassItemInEffect[index] = nullptr;
    }
    LOG_INFO("server.mwclass", "Player::_ApplyClassContainerItemMods: player {} ({}): {} at group {} ({}) {}", GetName(), GetGUID().GetCounter(), DescribeItem(item),
        uint32(group), GetEquipGroupName(group), apply ? "is in effect" : "is out of effect");
    return true;
}

Item* Player::_GetClassContainerItemWantedInEffect(uint8 group) const
{
    if (!IsNoStockGroup(group) || m_mwClassItemEffectsHeld || !m_mwClassSet.loaded || !m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet())
        return nullptr;
    uint8 const choice = m_mwClassSet.equipChoice[group];
    if (choice == MW_EQUIP_CHOICE_NONE || choice > MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[choice - 1].IsSet())
        return nullptr;
    uint8 const classSlot = uint8(choice - 1);
    if ((GetClassEquipmentGroupMask(classSlot) & (1u << group)) == 0)
        return nullptr;
    Item* item = GetClassContainerItem(classSlot, group);
    if (!item || item->GivesNothing())
        return nullptr;
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto || (GetEquipGroupMaskOfItem(proto) & (1u << group)) == 0 || CanClassWearItem(classSlot, proto, true, group) != EQUIP_ERR_OK)
        return nullptr;
    return item;
}

void Player::_UpdateClassContainerItemsInEffect(bool notify, bool byHand)
{
    // The module hooks a worn item's change fires (mod-everquest's refreshers: the orphaned aura sweep, focus range, monk and bear form armor, the light;
    // mod-rowow's display) are told of a change in the world, never from a walker, a load or a switch's reload (those refresh everything themselves)
    bool const tell = notify && IsInWorld() && !IsProfileSwapReloading() && GetSession() && !GetSession()->PlayerLoading();
    for (uint8 group = MW_EQUIP_GROUP_NO_STOCK_FIRST; group < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++group)
    {
        Item* current = GetClassContainerItemInEffect(group);
        Item* wanted = _GetClassContainerItemWantedInEffect(group);
        if (current == wanted)
            continue;
        if (current && _ApplyClassContainerItemMods(current, group, false) && tell)
            sScriptMgr->OnPlayerUnequip(this, current);
        if (wanted && _ApplyClassContainerItemMods(wanted, group, true) && tell)
        {
            // Stage 8 chunk 8.5u: put on by the player's hand, it gets the stock equip cooldown on its use spells (Player::EquipItem's), so an item
            // cannot be brought into effect to click it at once.  A login, a switch's reload, the walkers (all with notify false), a break and a
            // repair (notify true, byHand false) give none, as a stock item worn through them gets none
            if (byHand)
                ApplyEquipCooldown(wanted);
            sScriptMgr->OnPlayerEquip(this, wanted, wanted->GetBagSlot(), group, true);
        }
    }
}

void Player::_HoldClassContainerItemEffects(bool hold)
{
    m_mwClassItemEffectsHeld = hold;
    _UpdateClassContainerItemsInEffect(false);
}

void Player::_OnClassContainerItemLeaving(Item* item)
{
    if (!item)
        return;
    for (uint8 i = 0; i < MW_EQUIP_GROUP_NO_STOCK_COUNT; ++i)
    {
        if (m_mwClassItemInEffect[i] != item)
            continue;
        uint8 const group = uint8(MW_EQUIP_GROUP_NO_STOCK_FIRST + i);
        if (!_ApplyClassContainerItemMods(item, group, false))
            continue;
        LOG_INFO("server.mwclass", "Player::_OnClassContainerItemLeaving: player {} ({}): {} leaves its class's container at group {} ({}) while in effect: its effects came off",
            GetName(), GetGUID().GetCounter(), DescribeItem(item), uint32(group), GetEquipGroupName(group));
        if (IsInWorld() && !IsProfileSwapReloading() && GetSession() && !GetSession()->PlayerLoading())
            sScriptMgr->OnPlayerUnequip(this, item);
    }
}

void Player::_UpdateClassContainerEquipSpellsAtFormChange()
{
    for (Item* item : m_mwClassItemInEffect)
    {
        if (!item)
            continue;
        ApplyItemEquipSpell(item, false, true);     // what does not fit the form comes off
        ApplyItemEquipSpell(item, true, true);      // what fits it and is not on goes on
    }
}

// Research 12 section 4.7: an item that comes into effect is worn, so unique-equipped and the limit categories count it; the item in effect at its group
// (the one it replaces) is left out of the count
InventoryResult Player::_CanClassItemComeIntoEffect(uint8 group, Item* item) const
{
    if (!item || !IsNoStockGroup(group))
        return EQUIP_ERR_ITEM_NOT_FOUND;
    return CanEquipUniqueItem(item, group, 1);
}

// Research 12 section 4.4 for a group with no stock slot: a take-off and a put-on by the stock rules, where both items stay in their containers and only
// what is in effect changes, in one step
InventoryResult Player::_SetNoStockGroupChoice(uint8 group, uint8 choice, std::string* reason)
{
    if (choice > MAX_MW_CLASS_SLOTS)
    {
        SetReason(reason, "no such choice (0 none, 1 the Primary, 2 the Secondary, 3 the Bonus)");
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }
    if (choice != MW_EQUIP_CHOICE_NONE && (GetClassEquipmentGroupMask(uint8(choice - 1)) & (1u << group)) == 0)
    {
        SetReason(reason, Acore::StringFormat("the {} class slot is empty or its class has no {} slot", GetClassSlotName(uint8(choice - 1)), GetEquipGroupName(group)));
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }
    uint8 const oldChoice = m_mwClassSet.equipChoice[group];
    if (choice == oldChoice)
    {
        _KeepLentChoice(group);
        SendClassEquipment();
        return EQUIP_ERR_OK;
    }
    Item* outgoing = GetClassContainerItemInEffect(group);
    Item* incoming = choice != MW_EQUIP_CHOICE_NONE ? GetClassContainerItem(uint8(choice - 1), group) : nullptr;

    // Face and Arms are armor: the choice never changes in combat or a running arena, whether or not either side holds an item (the group's rule)
    if (IsInCombat())
        return EQUIP_ERR_NOT_IN_COMBAT;
    if (Battleground* bg = GetBattleground())
        if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
            return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
    // The take-off: the item in effect (loot, a trade).  The put-on: the incoming class's judge with its level, the module hook, binding, the item's use
    // rules, stun, casting (_CanPutClassItemIn), and unique-equipped and the limit categories with the outgoing item left out
    if (outgoing)
        if (InventoryResult result = _CanTakeClassItemOut(outgoing, false); result != EQUIP_ERR_OK)     // R8a-3 (W4): forced, no unequip hook
            return result;
    if (incoming)
    {
        if (InventoryResult result = _CanPutClassItemIn(uint8(choice - 1), group, incoming, reason); result != EQUIP_ERR_OK)
            return result;
        // T1330: _CanPutClassItemIn asked for a row place; the item is to be the active one
        if (InventoryResult result = CanClassWearItem(uint8(choice - 1), incoming->GetTemplate(), false, group, reason); result != EQUIP_ERR_OK)
            return result;
        if (InventoryResult result = _CanClassItemComeIntoEffect(group, incoming); result != EQUIP_ERR_OK)
        {
            SetReason(reason, "an item in effect limits it (unique-equipped or a limit category)");
            return result;
        }
    }

    _SetEquipChoiceNow(group, choice);
    _UpdateClassContainerItemsInEffect(true, true);     // chunk 8.5u: the incoming item gets the equip cooldown
    Item* nowInEffect = GetClassContainerItemInEffect(group);
    LOG_INFO("server.mwclass", "Player::SetEquipmentChoice: player {} ({}): group {} ({}) choice {} -> {}; out of effect: {}; in effect: {}", GetName(), GetGUID().GetCounter(),
        uint32(group), GetEquipGroupName(group), uint32(oldChoice), uint32(choice), outgoing ? DescribeItem(outgoing) : std::string("nothing"),
        nowInEffect ? DescribeItem(nowInEffect) : std::string("nothing"));
    SendClassEquipment();
    return EQUIP_ERR_OK;
}

// Research 12 section 4.3 for a Face or Arms item (a right-click, or a drop on any stock slot: the item fits none).  Rule 1: the group's chosen class may
// wear it: into that class's place, in effect at once (a swap when the place holds an item: that one goes to this item's bag place).  Rule 2: else the
// first active class that may wear it; when no class's item is in effect there (no choice, or the chosen class holds nothing at the group) that class
// becomes the chosen one and the item is in effect ("equipping into an empty place always works at once"); else it goes into that class's place, not in
// effect, with the chat line.  Rule 3: no class may wear it: the error and the chat line.  Always done here (true)
bool Player::_PlaceUnnamedNoStockItem(Item* item, uint8 group)
{
    ItemTemplate const* proto = item->GetTemplate();
    uint8 const current = m_mwClassSet.equipChoice[group];
    int8 chosenCandidate = -1;
    int8 first = -1;
    InventoryResult levelRefusal = EQUIP_ERR_OK;
    std::string levelReason;
    InventoryResult handlerRefusal = EQUIP_ERR_OK;          // R8a-2 (W2): as in PlaceUnnamedEquipItem's rule 3
    std::string handlerReason;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        std::string why;
        bool handlerCode = false;
        std::string handlerText;
        InventoryResult result = CanClassWearItem(n, proto, false, group, &why, &handlerCode, &handlerText,
            GetClassContainerItemInEffect(group) && current != n + 1);
        if (result == EQUIP_ERR_OK)
        {
            if (first < 0)
                first = int8(n);
            if (current == n + 1)
                chosenCandidate = int8(n);
        }
        else if (result == EQUIP_ERR_CANT_EQUIP_LEVEL_I && levelRefusal == EQUIP_ERR_OK)
        {
            levelRefusal = result;
            levelReason = why;
        }
        else if (handlerCode && handlerRefusal == EQUIP_ERR_OK)
        {
            handlerRefusal = result;
            handlerReason = handlerText;
        }
    }
    if (first < 0)
    {
        bool const byHandler = levelRefusal == EQUIP_ERR_OK && handlerRefusal != EQUIP_ERR_OK;
        InventoryResult const result = levelRefusal != EQUIP_ERR_OK ? levelRefusal : byHandler ? handlerRefusal : EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        _ClearClassRefusalText();                           // this line is the one printed (no leftover of a probe)
        SendEquipError(result, item, nullptr);
        ChatHandler(GetSession()).PSendSysMessage("{}", levelRefusal != EQUIP_ERR_OK ? Acore::StringFormat("You cannot wear that yet: {}.", levelReason)
            : byHandler && !handlerReason.empty() ? handlerReason
            : Acore::StringFormat("You have no {} class that can wear that.", MWWorlds::GetWorldName(proto->World)));
        // Round 33: the reason first (errgate's kind holds it, so a designed refusal gets an allow line); the old text follows unchanged
        LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem not placed (no active class may wear it): player {} ({}): {} not placed (equip result {}): no active class may wear it at group {} ({})", GetName(),
            GetGUID().GetCounter(), DescribeItem(item), uint32(result), uint32(group), GetEquipGroupName(group));
        return true;
    }

    uint8 const target = uint8(chosenCandidate >= 0 ? chosenCandidate : first);
    bool const makeChosen = chosenCandidate < 0 && (current == MW_EQUIP_CHOICE_NONE || current > MAX_MW_CLASS_SLOTS || !GetClassContainerItem(uint8(current - 1), group));
    std::string const name = proto->Name1;
    std::string reason;
    uint8 const srcBag = item->GetBagSlot();
    uint8 const srcSlot = item->GetSlot();
    bool stockErrorSent = false;                            // MW-DEV small fix: SwapItem already answered a refusal; no second error
    InventoryResult result = WearClassEquipmentItem(target, group, item, &reason, &stockErrorSent);
    // R8a-5 (W6): a partial top-up of an Ammunition stack leaves the item, smaller, in its bag place: the silent answer (83, no red line) releases
    // the client's lock on it, as HandleClientClassEquipmentSwap does
    if (result == EQUIP_ERR_OK && GetItemByPos(srcBag, srcSlot) == item)
    {
        _ClearClassRefusalText();                           // R8a-5 review: no kept text ever prints with the silent answer
        SendEquipError(InventoryResult(83), item, nullptr);
        LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem: player {} ({}): {} topped up the {} class's {} place; the rest stays in the bags", GetName(),
            GetGUID().GetCounter(), DescribeItem(item), GetClassSlotName(target), GetEquipGroupName(group));
        return true;
    }
    if (result != EQUIP_ERR_OK)
    {
        // R8a-2 (W2): a class-rule code of the world's own (kept by _CanPutClassItemIn) sends its raw text in place of the core's line
        std::string handlerText;
        bool const byHandler = _TakeClassRefusalText(result, handlerText);
        if (!stockErrorSent)
            SendEquipError(result, item, nullptr);
        if (byHandler)
            ChatHandler(GetSession()).PSendSysMessage("{}", handlerText);
        else if (!reason.empty() && reason != MW_CLASS_REFUSED_BY_MODULE)   // R8a proof r1 (T2c): the module sent its own line; one line only
            ChatHandler(GetSession()).PSendSysMessage("You cannot put that into a class's slot now: {}.", reason);
        // Round 33: the reason first (errgate's kind holds it, so a designed refusal gets an allow line); the old text follows unchanged
        LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem not placed ({}): player {} ({}): {} for the {} class's {} place not placed (equip result {}): {}", reason.empty() ? std::string("-") : reason, GetName(), GetGUID().GetCounter(),
            DescribeItem(item), GetClassSlotName(target), GetEquipGroupName(group), uint32(result), reason.empty() ? std::string("-") : reason);
        return true;
    }
    LOG_INFO("server.mwclass", "Player::PlaceUnnamedEquipItem: player {} ({}): {} into the {} class's {} place ({})", GetName(), GetGUID().GetCounter(), DescribeItem(item),
        GetClassSlotName(target), GetEquipGroupName(group), chosenCandidate >= 0 ? "its chosen class: in effect" : makeChosen ? "no item was in effect there: it becomes the chosen one"
        : "another class's item is in effect there");
    if (chosenCandidate >= 0)
        return true;
    if (makeChosen)
    {
        InventoryResult const choiceResult = SetEquipmentChoice(group, uint8(target + 1));
        _ClearClassRefusalText();                           // R8a-2 review: the result is not sent here, so no kept text outlives it
        if (choiceResult == EQUIP_ERR_OK)
            return true;
    }
    ChatHandler(GetSession()).PSendSysMessage("{} is now in your {}'s {} slot, which is not the active one.", name, sMWClassMgr->GetClassName(m_mwClassSet.slots[target].cls),
        GetEquipGroupName(group));
    return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------
// MW-DEV 67a: equipment sets (MWDevNotes research 22 sections 3.4 and 5.4, D932 to D935; E:\MW\mw-dev2\scratch\lane\67a68a\PLAN-67a68a.md Rev 1
// section 2).  A set records which class slot's item is the active one per equipment group, never items, so wearing one can only change choices
// through SetEquipmentChoice, which moves nothing when it refuses (K1)
// ------------------------------------------------------------------------------------------------------------------------------------------------
namespace
{
    // The chat words of a refusal SetEquipmentChoice returns without a reason of its own (the client's own error strings are not sent for a set)
    std::string EquipSetRefusalText(InventoryResult result, std::string const& reason)
    {
        switch (result)
        {
            case EQUIP_ERR_NOT_IN_COMBAT:               return "You can't do that while in combat";
            case EQUIP_ERR_NOT_DURING_ARENA_MATCH:      return "You can't do that during an arena match";
            case EQUIP_ERR_CANT_DO_RIGHT_NOW:           return "You can't do that right now";
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:          return "You must reach a higher level to use that item";
            case EQUIP_ERR_CANT_EQUIP_SKILL:            return "You aren't skilled enough to use that item";
            case EQUIP_ERR_ITEM_UNIQUE_EQUIPABLE:       return "You can only have one of those equipped";
            case EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED:   return "You can't equip that with a two-handed weapon";
            case EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE: return "There is no place for the item it replaces";
            default: break;
        }
        return reason.empty() ? Acore::StringFormat("not possible now (error {})", uint32(result)) : reason;
    }

    bool IsValidEquipSetName(std::string const& name)
    {
        if (name.empty() || name.find('|') != std::string::npos || !utf8::is_valid(name.begin(), name.end()))
            return false;
        // Lane Core S1: no control byte (below 0x20, or 0x7F): the name goes into a chat line and the client's set bar
        for (char c : name)
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) == 0x7F)
                return false;
        if (utf8::distance(name.begin(), name.end()) > MW_EQUIP_SET_NAME_MAX)
            return false;
        return name.find_first_not_of(' ') != std::string::npos;
    }

    // Lane Core Q-67-3: the send hold as RAII, so every path out of a wear releases it
    struct EquipSendHoldGuard
    {
        explicit EquipSendHoldGuard(Player* player) : _player(player) { _player->HoldClassEquipmentSend(); }
        ~EquipSendHoldGuard() { _player->ReleaseClassEquipmentSend(); }
        EquipSendHoldGuard(EquipSendHoldGuard const&) = delete;
        EquipSendHoldGuard& operator=(EquipSendHoldGuard const&) = delete;
        Player* _player;
    };

    bool IsValidEquipSetIcon(std::string const& icon)
    {
        if (icon.empty() || icon.size() > MW_EQUIP_SET_ICON_MAX)
            return false;
        for (char c : icon)
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '\\'))
                return false;
        return true;
    }
}

void Player::ReleaseClassEquipmentSend()
{
    if (!m_mwEquipSendHold)
    {
        LOG_ERROR("server.mwclass", "Player::ReleaseClassEquipmentSend: player {} ({}): released with no hold", GetName(), GetGUID().GetCounter());
        return;
    }
    if (--m_mwEquipSendHold == 0 && m_mwEquipSendPending)
        SendClassEquipment();
}

bool Player::SaveEquipSet(uint8 index, std::string const& name, std::string const& icon, std::string* reason)
{
    if (!m_mwClassSet.loaded || index >= MW_EQUIP_SETS_MAX)
    {
        SetReason(reason, "no such set");
        return false;
    }
    if (!IsValidEquipSetName(name) || !IsValidEquipSetIcon(icon))
    {
        SetReason(reason, "a name of 1 to 16 characters without '|' and an icon name are needed");
        return false;
    }
    // Only the groups a seated class has are named: a group no class has now is not this set's to set (it reads as not named under any pair)
    uint32 seatedGroups = 0;
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (m_mwClassSet.slots[n].IsSet())
            seatedGroups |= GetClassEquipmentGroupMask(n);
    MWEquipSet set;
    set.used = true;
    set.name = name;
    set.icon = icon;
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    set.primaryWorld = primary.IsSet() ? primary.cls.world : uint8(MW_CLASS_WORLD_NONE);
    set.primaryClassId = primary.IsSet() ? primary.cls.id : uint16(0);
    set.secondaryWorld = secondary.IsSet() ? secondary.cls.world : uint8(MW_CLASS_WORLD_NONE);
    set.secondaryClassId = secondary.IsSet() ? secondary.cls.id : uint16(0);
    set.choices.assign(MW_EQUIP_GROUP_COUNT, MW_EQUIP_SET_NOT_NAMED);
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        if (seatedGroups & (1u << g))
            set.choices[g] = char('0' + std::min<uint8>(m_mwClassSet.equipOwnChoice[g] != MW_EQUIP_CHOICE_KEEP ? m_mwClassSet.equipOwnChoice[g]   // T1330
                : m_mwClassSet.equipChoice[g], MAX_MW_CLASS_SLOTS));
    m_mwEquipSets[index] = set;
    m_mwEquipSetsDirty = true;
    LOG_INFO("server.mwclass", "Player::SaveEquipSet: player {} ({}): set {} \"{}\" saved: choices {}", GetName(), GetGUID().GetCounter(), uint32(index), name, set.choices);
    SendEquipSets();
    return true;
}

bool Player::RenameEquipSet(uint8 index, std::string const& name, std::string const& icon, std::string* reason)
{
    if (index >= MW_EQUIP_SETS_MAX || !m_mwEquipSets[index].used)
    {
        SetReason(reason, "no such set");
        return false;
    }
    if (!IsValidEquipSetName(name) || !IsValidEquipSetIcon(icon))
    {
        SetReason(reason, "a name of 1 to 16 characters without '|' and an icon name are needed");
        return false;
    }
    m_mwEquipSets[index].name = name;
    m_mwEquipSets[index].icon = icon;
    m_mwEquipSetsDirty = true;
    LOG_INFO("server.mwclass", "Player::RenameEquipSet: player {} ({}): set {} is now \"{}\" ({})", GetName(), GetGUID().GetCounter(), uint32(index), name, icon);
    SendEquipSets();
    return true;
}

bool Player::DeleteEquipSet(uint8 index, std::string* reason)
{
    if (index >= MW_EQUIP_SETS_MAX || !m_mwEquipSets[index].used)
    {
        SetReason(reason, "no such set");
        return false;
    }
    LOG_INFO("server.mwclass", "Player::DeleteEquipSet: player {} ({}): set {} \"{}\" deleted", GetName(), GetGUID().GetCounter(), uint32(index), m_mwEquipSets[index].name);
    m_mwEquipSets[index] = MWEquipSet();
    m_mwEquipSetsDirty = true;
    SendEquipSets();
    return true;
}

bool Player::WearEquipSet(uint8 index, std::string* reason, uint32* changedOut, uint32* refusedOut)
{
    if (!m_mwClassSet.loaded || index >= MW_EQUIP_SETS_MAX || !m_mwEquipSets[index].used)
    {
        SetReason(reason, "no such set");
        return false;
    }
    if (InventoryResult result = _CanUseClassEquipmentHand(reason); result != EQUIP_ERR_OK)
        return false;
    MWEquipSet const set = m_mwEquipSets[index];

    // The target of each group the set names, read by slot under the pair seated now (D933): skipped when not named, when its class slot is empty or
    // its class has no such group, or when it is already the choice
    uint8 target[MW_EQUIP_GROUP_COUNT] = { };
    bool wanted[MW_EQUIP_GROUP_COUNT] = { };
    uint32 coveredByTargets = 0;
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT && g < set.choices.size(); ++g)
    {
        char const c = set.choices[g];
        if (c < '0' || c > char('0' + MAX_MW_CLASS_SLOTS))
            continue;
        uint8 const choice = uint8(c - '0');
        if (choice != MW_EQUIP_CHOICE_NONE && (GetClassEquipmentGroupMask(uint8(choice - 1)) & (1u << g)) == 0)
            continue;
        target[g] = choice;
        // R8a-6 (W7): what the target item of a covering group covers is not set by this set (the covering item takes it off itself)
        if (choice != MW_EQUIP_CHOICE_NONE && g < EQUIPMENT_SLOT_END)
        {
            Item const* item = m_mwClassSet.equipChoice[g] == choice ? m_items[g] : GetClassContainerItem(uint8(choice - 1), g);
            if (item)
                coveredByTargets |= GetCoveredGroupMaskOfItem(item->GetTemplate());
        }
        if (m_mwClassSet.equipChoice[g] != choice)
            wanted[g] = true;
        else
            _KeepLentChoice(g);                             // T1330: the set names the stand-in's class
    }

    // The order (D934, re-derived for R8a-6): every group that is not a hand and whose target covers nothing, then the covering ones, then Ranged,
    // Main Hand and Off Hand, so the two-hander's off hand rule (AutoUnequipOffhandIfNeed) has the final word
    std::vector<uint8> order;
    std::vector<uint8> covering;
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        if (!wanted[g] || IsHandGroup(g))
            continue;
        if (coveredByTargets & (1u << g))
            continue;
        Item const* item = (target[g] != MW_EQUIP_CHOICE_NONE && g < EQUIPMENT_SLOT_END) ? GetClassContainerItem(uint8(target[g] - 1), g) : nullptr;
        if (item && GetCoveredGroupMaskOfItem(item->GetTemplate()))
            covering.push_back(g);
        else
            order.push_back(g);
    }
    order.insert(order.end(), covering.begin(), covering.end());
    for (uint8 g : { uint8(EQUIPMENT_SLOT_RANGED), uint8(EQUIPMENT_SLOT_MAINHAND), uint8(EQUIPMENT_SLOT_OFFHAND) })
        if (wanted[g] && !(coveredByTargets & (1u << g)))
            order.push_back(g);

    uint32 changed = 0;
    std::vector<std::string> notChanged;
    std::string detail;
    {
        // K2: one SMSG_MW_EQUIPMENT at the end on every path, refused or not (released when the block ends)
        EquipSendHoldGuard const hold(this);
        for (uint8 g : order)
        {
            if (m_mwClassSet.equipChoice[g] == target[g])
                continue;       // an earlier change (a two-hander's off hand, a covering item) already settled it
            std::string why;
            InventoryResult result = SetEquipmentChoice(g, target[g], &why);
            if (result == EQUIP_ERR_OK)
            {
                ++changed;
                continue;
            }
            notChanged.push_back(Acore::StringFormat("{} ({})", GetEquipGroupName(g), EquipSetRefusalText(result, why)));
            detail += Acore::StringFormat("; {} -> {}: equip result {}{}", GetEquipGroupName(g), uint32(target[g]), uint32(result), why.empty() ? std::string() : " " + why);
        }
    }

    LOG_INFO("server.mwclass", "Player::WearEquipSet: player {} ({}): set {} \"{}\": {} groups changed, {} not changed{}", GetName(), GetGUID().GetCounter(),
        uint32(index), set.name, changed, uint32(notChanged.size()), detail);
    if (!notChanged.empty())
    {
        std::string line = Acore::StringFormat("{}: {} slots changed. Not changed: ", set.name, changed);
        for (std::size_t i = 0; i < notChanged.size(); ++i)
            line += (i ? ", " : "") + notChanged[i];
        ChatHandler(GetSession()).SendSysMessage(line);
    }
    if (changedOut)
        *changedOut = changed;
    if (refusedOut)
        *refusedOut = uint32(notChanged.size());
    SendEquipSets();
    return true;
}

// SMSG_MW_EQUIP_SETS (0x55C), PLAN-67a68a Rev 1 section 2.1: u8 version 1, u8 groupCount, u8 count, per set u8 index, cstring name, cstring icon, u8
// pWorld, u16 pClassId, u8 sWorld (0xFF none), u16 sClassId, u8 choice[groupCount] (0xFF not named)
void Player::SendEquipSets()
{
    if (!m_mwClassSet.loaded || !GetSession())
        return;
    uint8 count = 0;
    for (MWEquipSet const& set : m_mwEquipSets)
        count += set.used ? 1 : 0;
    WorldPacket data(SMSG_MW_EQUIP_SETS, 3 + count * (1 + MW_EQUIP_SET_NAME_MAX + 1 + MW_EQUIP_SET_ICON_MAX + 1 + 6 + MW_EQUIP_GROUP_COUNT));
    data << uint8(MW_EQUIP_SETS_PACKET_VERSION) << uint8(MW_EQUIP_GROUP_COUNT) << count;
    for (uint8 i = 0; i < MW_EQUIP_SETS_MAX; ++i)
    {
        MWEquipSet const& set = m_mwEquipSets[i];
        if (!set.used)
            continue;
        data << i << set.name << set.icon << set.primaryWorld << set.primaryClassId << set.secondaryWorld << set.secondaryClassId;
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        {
            char const c = g < set.choices.size() ? set.choices[g] : MW_EQUIP_SET_NOT_NAMED;
            data << uint8(c >= '0' && c <= char('0' + MAX_MW_CLASS_SLOTS) ? uint8(c - '0') : 0xFF);
        }
    }
    SendDirectMessage(&data);
}

void Player::_LoadEquipSets(PreparedQueryResult result)
{
    for (MWEquipSet& set : m_mwEquipSets)
        set = MWEquipSet();
    m_mwEquipSetsDirty = false;
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        uint8 const index = fields[0].Get<uint8>();
        std::string choices = fields[7].Get<std::string>();
        bool goodChoices = choices.size() <= MW_EQUIP_SET_CHOICES_MAX;
        for (char c : choices)
            goodChoices = goodChoices && (c == MW_EQUIP_SET_NOT_NAMED || (c >= '0' && c <= char('0' + MAX_MW_CLASS_SLOTS)));
        if (index >= MW_EQUIP_SETS_MAX || !goodChoices)
        {
            LOG_ERROR("server.mwclass", "Player::_LoadEquipSets: player {} ({}): mw_character_equip_set row idx {} choices '{}' skipped (index 0 to {}, choices '0'-'3' or '-')",
                GetName(), GetGUID().GetCounter(), uint32(index), choices, MW_EQUIP_SETS_MAX - 1);
            continue;
        }
        MWEquipSet& set = m_mwEquipSets[index];
        set.used = true;
        set.name = fields[1].Get<std::string>();
        set.icon = fields[2].Get<std::string>();
        set.primaryWorld = fields[3].Get<uint8>();
        set.primaryClassId = fields[4].Get<uint16>();
        set.secondaryWorld = fields[5].Get<uint8>();
        set.secondaryClassId = fields[6].Get<uint16>();
        set.choices = choices;
    } while (result->NextRow());
}

// In SaveToDB's transaction, only when a set changed: the character's rows go, then one row per set (K13: a set saved before a crash is lost as the
// stock sets are).  A send hold still raised here is a leak (Lane Core): logged, never left to block the next sends
void Player::_SaveEquipSets(CharacterDatabaseTransaction trans)
{
    if (m_mwEquipSendHold)
    {
        LOG_ERROR("server.mwclass", "Player::_SaveEquipSets: player {} ({}): the SMSG_MW_EQUIPMENT send hold is {} at a save (a leak); cleared", GetName(),
            GetGUID().GetCounter(), m_mwEquipSendHold);
        m_mwEquipSendHold = 0;
        if (m_mwEquipSendPending)
            SendClassEquipment();
    }
    if (!m_mwEquipSetsDirty)
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_SETS);
    stmt->SetData(0, lowGuid);
    trans->Append(stmt);
    for (uint8 i = 0; i < MW_EQUIP_SETS_MAX; ++i)
    {
        MWEquipSet const& set = m_mwEquipSets[i];
        if (!set.used)
            continue;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_EQUIP_SET);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, i);
        stmt->SetData(2, set.name);
        stmt->SetData(3, set.icon);
        stmt->SetData(4, set.primaryWorld);
        stmt->SetData(5, set.primaryClassId);
        stmt->SetData(6, set.secondaryWorld);
        stmt->SetData(7, set.secondaryClassId);
        stmt->SetData(8, set.choices);
        trans->Append(stmt);
    }
    m_mwEquipSetsDirty = false;
}
