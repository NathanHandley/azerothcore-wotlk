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

// MergedWorlds T1330: a dropped EverQuest item has a minimum level of its own outside Norrath (ItemTemplate::OutsideLevel, MWItemOutsideLevel.dbc).
//
// - An item whose wearing class is below that level, on a map that isn't Norrath's (an astral twin is its physical map's world), is ASLEEP: it stays
//   where it is, gives nothing (Item::GivesNothing, as a broken one) and its cell is red.  Nothing is ever taken off.
// - When the item the player chose for a group sleeps and another class's item of the same group may count, that one becomes the active one, really
//   switched (SetEquipmentChoice, every rule asked).  The player's own choice is kept beside it (MWClassSet::equipOwnChoice) and comes back in Norrath
//   or once the level is reached.  A choice made by hand meanwhile ends the lending (_SetEquipChoiceNow).
// - What an incoming item pushes out (the off hand under a two-hander, a covered group) goes to its own class's row first and is lent out with it, so a
//   crossing never puts an item into the bags or the mail.
// - The effects follow the mark, never the map: one setter (_SetItemAsleep).  The marks are set as an item is placed and worked out again in
//   _UpdateOutsideLevels, at the first update after an arrival, a level change or a placement.  A character without such an item pays one flag look.

#include "Chat.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "MapWorlds.h"
#include "MWClasses.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "World.h"
#include "WorldSession.h"

namespace
{
    constexpr uint32 MW_OUTSIDE_LEVEL_RETRY_MS = 2000;
    constexpr uint32 MW_OUTSIDE_LEVEL_RETRY_MAX_MS = 30000;

    // A refusal that passes by itself; any other one leaves the item asleep until the next arrival, level or placement
    bool IsPassingRefusal(InventoryResult result)
    {
        switch (result)
        {
            case EQUIP_ERR_NOT_IN_COMBAT:
            case EQUIP_ERR_YOU_ARE_STUNNED:
            case EQUIP_ERR_YOU_ARE_DEAD:
            case EQUIP_ERR_CANT_DO_RIGHT_NOW:
            case EQUIP_ERR_NOT_DURING_ARENA_MATCH:
            case EQUIP_ERR_NOT_WHILE_DISARMED:
            case EQUIP_ERR_ALREADY_LOOTED:
                return true;
            default:
                return false;
        }
    }

    // One SMSG_MW_EQUIPMENT for the whole call, and no equip cooldown on what comes in (no hand of the player did it)
    struct OutsideSwitchGuard
    {
        OutsideSwitchGuard(Player* player, bool& switching) : _player(player), _switching(switching) { _switching = true; _player->HoldClassEquipmentSend(); }
        ~OutsideSwitchGuard() { _switching = false; _player->ReleaseClassEquipmentSend(); }
        OutsideSwitchGuard(OutsideSwitchGuard const&) = delete;
        OutsideSwitchGuard& operator=(OutsideSwitchGuard const&) = delete;
        Player* _player;
        bool& _switching;
    };
}

// The level the item asks for on this character's map: its own, outside Norrath the higher of it and the outside level
uint32 Player::GetItemRequiredLevelHere(ItemTemplate const* proto) const
{
    if (!proto)
        return 0;
    if (proto->OutsideLevel <= proto->RequiredLevel || !sWorld->getBoolConfig(CONFIG_MW_OUTSIDE_LEVEL_ENABLED)
        || MapWorlds::GetWorldOfMap(GetMapId()) == MW_WORLD_NORRATH)
        return proto->RequiredLevel;
    return proto->OutsideLevel;
}

bool Player::IsBelowOutsideLevel(ItemTemplate const* proto, uint8 level) const
{
    // The cheap test first: GetWorldOfMap may take a lock
    return proto && proto->OutsideLevel > level && GetItemRequiredLevelHere(proto) == proto->OutsideLevel;
}

// classSlot: the class that wears it, negative when no class does (the character's level then)
bool Player::_ShouldItemSleep(Item const* item, int8 classSlot) const
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    return proto && proto->OutsideLevel != 0 && IsBelowOutsideLevel(proto, classSlot >= 0 ? GetClassEffectiveLevel(uint8(classSlot)) : GetLevel());
}

int8 Player::_GetStockItemWearer(uint8 slot, Item const* item) const
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || slot >= EQUIPMENT_SLOT_END || !m_mwClassSet.loaded)
        return -1;
    uint8 const choice = m_mwClassSet.equipChoice[slot];
    if (choice != MW_EQUIP_CHOICE_NONE && choice <= MAX_MW_CLASS_SLOTS && CanClassWearItem(uint8(choice - 1), proto, true, slot) == EQUIP_ERR_OK)
        return int8(choice - 1);
    // As it is placed, before Player::_OnStockSlotEquipped moves the choice: the class that function will pick
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (CanClassWearItem(n, proto, true, slot) == EQUIP_ERR_OK && !GetClassContainerItem(n, slot))
            return int8(n);
    return -1;
}

// An item enters stock slot group (classSlot -1) or classSlot's row place: its mark is right before any effect of it is applied
void Player::_OnWornItemPlaced(Item* item, uint8 group, int8 classSlot)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || group >= MW_EQUIP_GROUP_COUNT)
        return;
    if (proto->OutsideLevel != 0)
    {
        m_mwHasOutsideItem = true;
        item->ApplyModFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_MW_ASLEEP, _ShouldItemSleep(item, classSlot >= 0 ? classSlot : _GetStockItemWearer(group, item)));
    }
    if (m_mwHasOutsideItem)
        m_mwOutsideLevelCheck = true;                       // it may take a sleeping item's place, or be such an item
}

// The one place that puts a worn item to sleep or wakes it.  slot: its stock slot, or a group for an item in a class's row (whose effects, groups 19 to
// 22 only, follow in _UpdateClassContainerItemsInEffect).  Effects off before the mark, on after it: _ApplyItemMods does nothing for a sleeping item
void Player::_SetItemAsleep(Item* item, uint8 slot, bool asleep)
{
    if (!item || item->IsAsleep() == asleep)
        return;
    bool const stock = slot < EQUIPMENT_SLOT_END && m_items[slot] == item;
    ItemTemplate const* proto = item->GetTemplate();
    if (asleep && stock)
    {
        if (proto->ItemSet)
            RemoveItemsSetItem(this, proto);
        _ApplyItemMods(item, slot, false);
    }
    item->ApplyModFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_MW_ASLEEP, asleep);
    if (!asleep && stock)
    {
        if (proto->ItemSet)
            AddItemsSetItem(this, item);
        _ApplyItemMods(item, slot, true);
    }
    if (stock)
    {
        // _ApplyItemMods asked for the weapon's bonuses while it still counted
        if (WeaponAttackType const attackType = GetAttackBySlot(slot); asleep && attackType < MAX_ATTACK)
            UpdateWeaponDependentAuras(attackType);
        // As EquipItem and RemoveItem do for a weapon slot
        if (slot == EQUIPMENT_SLOT_MAINHAND)
            UpdateExpertise(BASE_ATTACK);
        else if (slot == EQUIPMENT_SLOT_OFFHAND)
            UpdateExpertise(OFF_ATTACK);
        if (slot == EQUIPMENT_SLOT_MAINHAND || slot == EQUIPMENT_SLOT_OFFHAND || slot == EQUIPMENT_SLOT_RANGED)
            RecalculateRating(CR_ARMOR_PENETRATION);
    }
    LOG_INFO("server.mwclass", "Player::_SetItemAsleep: player {} ({}) on map {}: item {} (entry {}, level {} outside Norrath) at group {} {}", GetName(),
        GetGUID().GetCounter(), GetMapId(), item->GetGUID().GetCounter(), item->GetEntry(), proto->OutsideLevel, uint32(slot), asleep ? "falls asleep" : "wakes");
}

// The active item of a group: the stock slot's, or the chosen class's in its row (a group with no stock slot)
Item* Player::_GetGroupItemOfChoice(uint8 group, uint8 choice) const
{
    if (choice == MW_EQUIP_CHOICE_NONE || choice > MAX_MW_CLASS_SLOTS || group >= MW_EQUIP_GROUP_COUNT)
        return nullptr;
    if (group < EQUIPMENT_SLOT_END && m_mwClassSet.equipChoice[group] == choice)
        return m_items[group];
    return GetClassContainerItem(uint8(choice - 1), group);
}

uint32 Player::_GetGroupsPushedOutBy(uint8 group, Item const* item) const
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || group >= EQUIPMENT_SLOT_END)
        return 0;
    uint32 pushed = GetCoveredGroupMaskOfItem(proto) & ~(1u << group);
    // Player::AutoUnequipOffhandIfNeed's rule, which would send the off hand to the bags
    if (group == EQUIPMENT_SLOT_MAINHAND && ((proto->InventoryType == INVTYPE_2HWEAPON && !CanTitanGrip()) || IsMainHandSubclassTwoHanded(proto)))
        pushed |= 1u << EQUIPMENT_SLOT_OFFHAND;
    return pushed & ((1u << EQUIPMENT_SLOT_END) - 1);
}

void Player::_UpdateOutsideLevels(uint32 diff)
{
    if (!m_mwOutsideLevelCheck)
    {
        if (m_mwOutsideRetryTimer > diff)
        {
            m_mwOutsideRetryTimer -= diff;
            return;
        }
    }
    else
        m_mwOutsideRetryDelay = MW_OUTSIDE_LEVEL_RETRY_MS;
    if (!m_mwClassSet.loaded)
    {
        m_mwOutsideLevelCheck = false;
        m_mwOutsideRetryTimer = 0;
        return;
    }
    // Not now: asked again at the next update (the world clamp's own rule, and only once the clamp is settled, as the level counts here)
    if (m_mwWorldClampCheck || !IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout()
        || IsProfileSwapReloading() || IsClassSwitchPending())
        return;
    m_mwOutsideRetryTimer = 0;

    MWClassSet& classSet = m_mwClassSet;
    // 1. Which items there are and which of them sleep.  The groups of an item without a class are left alone but for the mark
    struct Found { Item* item; uint8 group; int8 classSlot; bool sleeps; };
    std::vector<Found> found;
    auto look = [&](Item* item, uint8 group, int8 classSlot)
    {
        if (item && item->GetTemplate() && item->GetTemplate()->OutsideLevel != 0)
            found.push_back({ item, group, classSlot, _ShouldItemSleep(item, classSlot) });
    };
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        if (g < EQUIPMENT_SLOT_END)
            look(m_items[g], g, _GetStockItemWearer(g, m_items[g]));
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            look(GetClassContainerItem(n, g), g, int8(n));
    }
    bool lent = false;
    for (uint8 own : classSet.equipOwnChoice)
        lent |= own != MW_EQUIP_CHOICE_KEEP;
    m_mwHasOutsideItem = !found.empty() || lent;
    if (!m_mwHasOutsideItem)
    {
        m_mwOutsideLevelCheck = false;
        m_mwOutsideTold.clear();
        return;
    }

    // 2. The marks.  Health and powers are put back at the end, so taking one item off and another on costs nothing below the new maximum
    uint32 const health = GetHealth();
    std::array<uint32, MAX_POWERS> powers = { };
    for (uint8 p = 0; p < MAX_POWERS; ++p)
        powers[p] = GetPower(Powers(p));
    bool changed = false;
    bool rowChanged = false;
    for (Found const& f : found)
    {
        if (f.item->IsAsleep() == f.sleeps)
            continue;
        _SetItemAsleep(f.item, f.group, f.sleeps);
        changed = true;
        rowChanged |= f.group >= EQUIPMENT_SLOT_END;
    }
    if (rowChanged)
        _UpdateClassContainerItemsInEffect(true);

    // 3. The choice each group should have now
    std::array<uint8, MW_EQUIP_GROUP_COUNT> own = { };
    std::array<uint8, MW_EQUIP_GROUP_COUNT> wanted = { };
    std::array<int8, MW_EQUIP_GROUP_COUNT> pushedBy;
    pushedBy.fill(-1);
    auto counts = [&](uint8 group, uint8 choice)
    {
        Item const* item = _GetGroupItemOfChoice(group, choice);
        return item && !item->IsAsleep();
    };
    // Whether the class may wear its item now: one that is refused for good doesn't keep the next class's from standing in
    auto mayWear = [&](uint8 group, uint8 choice)
    {
        InventoryResult const result = CanClassWearItem(uint8(choice - 1), _GetGroupItemOfChoice(group, choice)->GetTemplate(), false, group);
        return result == EQUIP_ERR_OK || IsPassingRefusal(result);
    };
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        uint8 const live = classSet.equipChoice[g];
        bool const isLent = classSet.equipOwnChoice[g] != MW_EQUIP_CHOICE_KEEP;
        own[g] = isLent ? classSet.equipOwnChoice[g] : live;
        // The own item is gone meanwhile: what is worn stays, and is the player's choice from now on
        if (isLent && !_GetGroupItemOfChoice(g, own[g]))
            own[g] = live;
        wanted[g] = own[g];
        Item const* ownItem = _GetGroupItemOfChoice(g, own[g]);
        if (!ownItem || !ownItem->IsAsleep())
            continue;
        // The one that already stands in stays; else the first class, in the order Primary, Secondary, Bonus, whose item counts
        if (live != own[g] && counts(g, live))
        {
            wanted[g] = live;
            continue;
        }
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && wanted[g] == own[g]; ++n)
            if (own[g] != n + 1 && counts(g, uint8(n + 1)) && mayWear(g, uint8(n + 1)))
                wanted[g] = uint8(n + 1);
        // None: the chosen one stays, asleep; a stand-in whose place the player emptied stays empty
        if (wanted[g] == own[g] && live != own[g] && !_GetGroupItemOfChoice(g, live))
            wanted[g] = live;
    }
    // What the player's own item pushes out is out by the player's choice: a stand-in had sent it home, and then the player chose the stand-in, or another such item
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
    {
        if (wanted[g] != classSet.equipChoice[g] || wanted[g] != own[g])
            continue;
        uint32 const pushed = _GetGroupsPushedOutBy(g, _GetGroupItemOfChoice(g, wanted[g]));
        for (uint8 h = 0; h < EQUIPMENT_SLOT_END; ++h)
            if ((pushed & (1u << h)) != 0 && classSet.equipOwnChoice[h] != MW_EQUIP_CHOICE_KEEP && classSet.equipChoice[h] == MW_EQUIP_CHOICE_NONE)
                wanted[h] = own[h] = MW_EQUIP_CHOICE_NONE;
    }
    // What an item that comes in, or stands in, pushes out goes home; it is lent out only while its pusher is
    for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
    {
        if (wanted[g] == classSet.equipChoice[g] && wanted[g] == own[g])
            continue;
        uint32 const pushed = _GetGroupsPushedOutBy(g, _GetGroupItemOfChoice(g, wanted[g]));
        for (uint8 h = 0; h < EQUIPMENT_SLOT_END; ++h)
            if ((pushed & (1u << h)) != 0 && wanted[h] != MW_EQUIP_CHOICE_NONE && _GetGroupItemOfChoice(h, wanted[h]))
            {
                wanted[h] = MW_EQUIP_CHOICE_NONE;
                pushedBy[h] = int8(g);
            }
    }

    // 4. The switches: first what goes home, then armor, then the hands in the stock order, then the groups with no stock slot
    bool passing = false;
    bool passingIsBusy = false;
    std::array<uint8, MW_EQUIP_GROUP_COUNT> before = { };
    std::copy(std::begin(classSet.equipChoice), std::end(classSet.equipChoice), before.begin());
    {
        OutsideSwitchGuard const guard(this, m_mwOutsideSwitching);
        auto change = [&](uint8 group, uint8 choice) -> bool
        {
            if (classSet.equipChoice[group] == choice)
                return true;
            std::string reason;
            InventoryResult const result = SetEquipmentChoice(group, choice, &reason);
            _ClearClassRefusalText();
            if (result == EQUIP_ERR_OK)
            {
                changed = true;
                return true;
            }
            if (IsPassingRefusal(result))
            {
                passing = true;
                passingIsBusy |= result == EQUIP_ERR_CANT_DO_RIGHT_NOW;
            }
            LOG_DEBUG("server.mwclass", "Player::_UpdateOutsideLevels: player {} ({}): group {} choice {} -> {} refused: equip result {} {}", GetName(),
                GetGUID().GetCounter(), uint32(group), uint32(classSet.equipChoice[group]), uint32(choice), uint32(result), reason);
            return false;
        };
        std::array<bool, MW_EQUIP_GROUP_COUNT> blocked = { };
        // A pair of moves only when both can pass: in combat the first would start the weapon swap's cooldown and the second be refused, again and again
        bool const pairsWait = !IsAlive() || IsInCombat() || HasUnitState(UNIT_STATE_STUNNED) || IsNonMeleeSpellCast(false);
        for (uint8 h = 0; h < EQUIPMENT_SLOT_END; ++h)
            if (pushedBy[h] >= 0 && classSet.equipChoice[h] != MW_EQUIP_CHOICE_NONE && pairsWait)
                passing = blocked[pushedBy[h]] = true;
        for (uint8 h = 0; h < EQUIPMENT_SLOT_END; ++h)
            if (pushedBy[h] >= 0 && !blocked[pushedBy[h]] && !change(h, MW_EQUIP_CHOICE_NONE))
                blocked[pushedBy[h]] = true;                // it has no way home: the pusher must not come in, or it would land in the bags
        std::vector<uint8> order;
        for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
            if (g != EQUIPMENT_SLOT_MAINHAND && g != EQUIPMENT_SLOT_OFFHAND && g != EQUIPMENT_SLOT_RANGED)
                order.push_back(g);
        order.insert(order.end(), { uint8(EQUIPMENT_SLOT_RANGED), uint8(EQUIPMENT_SLOT_MAINHAND), uint8(EQUIPMENT_SLOT_OFFHAND) });
        for (uint8 g = EQUIPMENT_SLOT_END; g < MW_EQUIP_GROUP_COUNT; ++g)
            order.push_back(g);
        for (uint8 g : order)
        {
            if (pushedBy[g] >= 0)
                continue;
            if (!blocked[g] && change(g, wanted[g]))
                continue;
            // Refused: what was sent home for it comes back
            for (uint8 h = 0; h < EQUIPMENT_SLOT_END; ++h)
                if (pushedBy[h] == int8(g))
                    change(h, before[h]);
        }
        // Lent out while the live choice isn't the player's own; a group whose pusher isn't lent (the player's own two-hander is back) is the player's
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        {
            bool const pusherIsOwn = pushedBy[g] >= 0 && classSet.equipChoice[pushedBy[g]] == own[pushedBy[g]] && classSet.equipChoice[pushedBy[g]] == wanted[pushedBy[g]];
            uint8 const keep = classSet.equipChoice[g] == own[g] || pusherIsOwn ? uint8(MW_EQUIP_CHOICE_KEEP) : own[g];
            if (classSet.equipOwnChoice[g] != keep)
            {
                classSet.equipOwnChoice[g] = keep;
                classSet.equipChoiceStoredMask &= ~(1u << g);
                classSet.equipChoiceDirty = true;
            }
        }
    }
    if (IsAlive() && GetHealth() != std::min(health, GetMaxHealth()))
        SetHealth(std::min(health, GetMaxHealth()));
    for (uint8 p = 0; p < MAX_POWERS; ++p)
        if (p != POWER_RUNE)
            if (uint32 const value = std::min(powers[p], GetMaxPower(Powers(p))); GetPower(Powers(p)) != value)
                SetPower(Powers(p), value);

    // 5. The chat line: what sleeps, or was put away for a stand-in, that the player wasn't told of yet, and what stands in for it
    std::vector<std::pair<ObjectGuid, bool>> told;
    std::string line;
    for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
    {
        uint8 const chosen = classSet.equipOwnChoice[g] != MW_EQUIP_CHOICE_KEEP ? classSet.equipOwnChoice[g] : classSet.equipChoice[g];
        Item const* item = _GetGroupItemOfChoice(g, chosen);
        bool const putAway = item && !item->IsAsleep() && chosen != classSet.equipChoice[g] && pushedBy[g] >= 0;
        if (!item || (!item->IsAsleep() && !putAway))
            continue;
        Item const* standIn = chosen != classSet.equipChoice[g] ? _GetGroupItemOfChoice(g, classSet.equipChoice[g]) : nullptr;
        bool const replaced = standIn && !standIn->IsAsleep();
        bool known = false;
        for (auto const& [guid, wasReplaced] : m_mwOutsideTold)
            known |= guid == item->GetGUID() && (wasReplaced || !replaced);
        told.emplace_back(item->GetGUID(), replaced);
        if (known)
            continue;
        line += line.empty() ? "" : "; ";
        if (putAway)
            line += Acore::StringFormat("{} is put away meanwhile", item->GetTemplate()->Name1);
        else
            line += Acore::StringFormat("{} (level {}): {}", item->GetTemplate()->Name1, item->GetTemplate()->OutsideLevel,
                replaced ? Acore::StringFormat("{} takes its place", standIn->GetTemplate()->Name1) : std::string("no effect"));
    }
    m_mwOutsideTold = std::move(told);
    if (!line.empty())
        ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("Outside Norrath, these items need a higher level: {}.", line));

    // 6. The modules that read worn items by themselves (mod-everquest's focus, light, armor of the monk and the bear)
    if (changed)
        sScriptMgr->OnPlayerMWWornItemMarksChanged(this);

    m_mwOutsideLevelCheck = false;                          // the switches above placed items: that isn't a reason to ask again
    if (passing)
    {
        m_mwOutsideRetryTimer = m_mwOutsideRetryDelay;
        // A module may answer "not now" with a chat line of its own: asked less and less often.  Combat and the like are asked every 2 seconds
        if (passingIsBusy)
            m_mwOutsideRetryDelay = std::min(m_mwOutsideRetryDelay * 2, MW_OUTSIDE_LEVEL_RETRY_MAX_MS);
    }
}
