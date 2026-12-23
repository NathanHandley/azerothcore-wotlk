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

#include "AccountMgr.h"
#include "AsyncCallbackProcessor.h"
#include "AchievementMgr.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "BankPackets.h"
#include "Battlefield.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "CharacterDatabaseCleaner.h"
#include "Chat.h"
#include "Common.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DisableMgr.h"
#include "GameEventMgr.h"
#include "GameObjectAI.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "Group.h"
#include "GroupMgr.h"
#include "Guild.h"
#include "InstanceSaveMgr.h"
#include "LFGMgr.h"
#include "Language.h"
#include "Log.h"
#include "LootItemStorage.h"
#include "MailMgr.h"
#include "MapMgr.h"
#include "MWAbilityLink.h"
#include "MWWorldStart.h"
#include "MWWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "OutdoorPvP.h"
#include "Pet.h"
#include "Player.h"
#include "QueryHolder.h"
#include "QuestDef.h"
#include "RBAC.h"
#include "ReputationMgr.h"
#include "ScriptMgr.h"
#include "ScriptObjectFwd.h"
#include "SocialMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "Transport.h"
#include "Unit.h"
#include "UpdateFieldFlags.h"
#include "Util.h"
#include "World.h"
#include "WorldPacket.h"

/// @todo: this import is not necessary for compilation and marked as unused by the IDE
//  however, for some reasons removing it would cause a damn linking issue
//  there is probably some underlying problem with imports which should properly addressed
//  see: https://github.com/azerothcore/azerothcore-wotlk/issues/9766
#include "GridNotifiersImpl.h"
#include <mutex>
#include <unordered_map>

/*********************************************************/
/***                    STORAGE SYSTEM                 ***/
/*********************************************************/

void Player::SetVirtualItemSlot(uint8 i, Item* item)
{
    ASSERT(i < 3);
    if (i < 2 && item)
    {
        if (!item->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
            return;
        uint32 charges = item->GetEnchantmentCharges(TEMP_ENCHANTMENT_SLOT);
        if (charges == 0)
            return;
        if (charges > 1)
            item->SetEnchantmentCharges(TEMP_ENCHANTMENT_SLOT, charges - 1);
        else if (charges <= 1)
        {
            ApplyEnchantment(item, TEMP_ENCHANTMENT_SLOT, false);
            item->ClearEnchantment(TEMP_ENCHANTMENT_SLOT);
        }
    }
}

void Player::SetSheath(SheathState sheathed)
{
    switch (sheathed)
    {
        case SHEATH_STATE_UNARMED:                          // no prepared weapon
            SetVirtualItemSlot(0, nullptr);
            SetVirtualItemSlot(1, nullptr);
            SetVirtualItemSlot(2, nullptr);
            break;
        case SHEATH_STATE_MELEE:                            // prepared melee weapon
            SetVirtualItemSlot(0, GetWeaponForAttack(BASE_ATTACK, true));
            SetVirtualItemSlot(1, GetWeaponForAttack(OFF_ATTACK, true));
            SetVirtualItemSlot(2, nullptr);
            break;
        case SHEATH_STATE_RANGED:                           // prepared ranged weapon
            SetVirtualItemSlot(0, nullptr);
            SetVirtualItemSlot(1, nullptr);
            SetVirtualItemSlot(2, GetWeaponForAttack(RANGED_ATTACK, true));
            break;
        default:
            SetVirtualItemSlot(0, nullptr);
            SetVirtualItemSlot(1, nullptr);
            SetVirtualItemSlot(2, nullptr);
            break;
    }
    Unit::SetSheath(sheathed);                              // this must visualize Sheath changing for other players...
}

// MergedWorlds (MW-DEV R8a-4, W5): Dual Wield, or a module allows this weapon in the off hand (OnPlayerCanHoldOffHandWeapon; the module answers
// from the class set and the proto only, as _LoadInventory asks during LoadFromDB). No module: CanDualWield(), as on trunk.
bool Player::CanHoldOffHandWeapon(ItemTemplate const* proto) const
{
    return CanDualWield() || (proto && sScriptMgr->OnPlayerCanHoldOffHandWeapon(const_cast<Player*>(this), proto));
}

// MergedWorlds (MW-DEV4 S8, Lane RO; Lane Core review): the stock main-hand subclass test (a Polearm, Staff or Fishing Pole keeps the off hand empty), unless a module lets this
// one be held with an off-hand item (OnPlayerCanHoldOffHandWithMainHand, asked only for those subclasses; any true wins). No module: the stock test.
bool Player::IsMainHandSubclassTwoHanded(ItemTemplate const* mainHandProto) const
{
    if (!mainHandProto || (mainHandProto->SubClass != ITEM_SUBCLASS_WEAPON_POLEARM && mainHandProto->SubClass != ITEM_SUBCLASS_WEAPON_STAFF &&
        mainHandProto->SubClass != ITEM_SUBCLASS_WEAPON_FISHING_POLE))
        return false;
    return !sScriptMgr->OnPlayerCanHoldOffHandWithMainHand(const_cast<Player*>(this), mainHandProto);
}

uint8 Player::FindEquipSlot(ItemTemplate const* proto, uint32 slot, bool swap) const
{
    uint8 slots[4];
    slots[0] = NULL_SLOT;
    slots[1] = NULL_SLOT;
    slots[2] = NULL_SLOT;
    slots[3] = NULL_SLOT;
    switch (proto->InventoryType)
    {
        case INVTYPE_HEAD:
            slots[0] = EQUIPMENT_SLOT_HEAD;
            break;
        case INVTYPE_NECK:
            slots[0] = EQUIPMENT_SLOT_NECK;
            break;
        case INVTYPE_SHOULDERS:
            slots[0] = EQUIPMENT_SLOT_SHOULDERS;
            break;
        case INVTYPE_BODY:
            slots[0] = EQUIPMENT_SLOT_BODY;
            break;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
            slots[0] = EQUIPMENT_SLOT_CHEST;
            break;
        case INVTYPE_WAIST:
            slots[0] = EQUIPMENT_SLOT_WAIST;
            break;
        case INVTYPE_LEGS:
            slots[0] = EQUIPMENT_SLOT_LEGS;
            break;
        case INVTYPE_FEET:
            slots[0] = EQUIPMENT_SLOT_FEET;
            break;
        case INVTYPE_WRISTS:
            slots[0] = EQUIPMENT_SLOT_WRISTS;
            break;
        case INVTYPE_HANDS:
            slots[0] = EQUIPMENT_SLOT_HANDS;
            break;
        case INVTYPE_FINGER:
            slots[0] = EQUIPMENT_SLOT_FINGER1;
            slots[1] = EQUIPMENT_SLOT_FINGER2;
            break;
        case INVTYPE_TRINKET:
            slots[0] = EQUIPMENT_SLOT_TRINKET1;
            slots[1] = EQUIPMENT_SLOT_TRINKET2;
            break;
        case INVTYPE_CLOAK:
            slots[0] = EQUIPMENT_SLOT_BACK;
            break;
        case INVTYPE_WEAPON:
        {
            slots[0] = EQUIPMENT_SLOT_MAINHAND;

            // suggest offhand slot only if know dual wielding
            // (this will be replace mainhand weapon at auto equip instead unwonted "you don't known dual wielding" ...
            // MergedWorlds (MW-DEV R8a-4, W5): or a module allows it in the off hand
            if (CanHoldOffHandWeapon(proto))
                slots[1] = EQUIPMENT_SLOT_OFFHAND;
            break;
        }
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_HOLDABLE:
            slots[0] = EQUIPMENT_SLOT_OFFHAND;
            break;
        case INVTYPE_RANGED:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_THROWN:
            slots[0] = EQUIPMENT_SLOT_RANGED;
            break;
        case INVTYPE_2HWEAPON:
            slots[0] = EQUIPMENT_SLOT_MAINHAND;
            if (CanDualWield() && CanTitanGrip() && proto->SubClass != ITEM_SUBCLASS_WEAPON_POLEARM && proto->SubClass != ITEM_SUBCLASS_WEAPON_STAFF && proto->SubClass != ITEM_SUBCLASS_WEAPON_FISHING_POLE)
                if (Item* mhWeapon = GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND))
                    if (ItemTemplate const* mhWeaponProto = mhWeapon->GetTemplate())
                        // MergedWorlds (T1028, round 33): the auto-equip slot asks the same S8 test as CanEquipItem (IsMainHandSubclassTwoHanded: the stock
                        // subclass test unless a module lets this main hand hold an off hand); the candidate's own subclass test above stays stock
                        if (!IsMainHandSubclassTwoHanded(mhWeaponProto))
                            slots[1] = EQUIPMENT_SLOT_OFFHAND;
            break;
        case INVTYPE_TABARD:
            slots[0] = EQUIPMENT_SLOT_TABARD;
            break;
        case INVTYPE_WEAPONMAINHAND:
            slots[0] = EQUIPMENT_SLOT_MAINHAND;
            break;
        case INVTYPE_BAG:
            slots[0] = INVENTORY_SLOT_BAG_START + 0;
            slots[1] = INVENTORY_SLOT_BAG_START + 1;
            slots[2] = INVENTORY_SLOT_BAG_START + 2;
            slots[3] = INVENTORY_SLOT_BAG_START + 3;
            break;
        case INVTYPE_RELIC:
        {
            switch (proto->SubClass)
            {
                case ITEM_SUBCLASS_ARMOR_LIBRAM:
                    if (IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_IDOL:
                    if (IsClass(CLASS_DRUID, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_TOTEM:
                    if (IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_MISC:
                    if (IsClass(CLASS_WARLOCK, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_SIGIL:
                    if (IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
            }
            break;
        }
        default:
            return NULL_SLOT;
    }

    if (slot != NULL_SLOT)
    {
        if (swap || !GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            for (uint8 i = 0; i < 4; ++i)
                if (slots[i] == slot)
                    return slot;
    }
    else
    {
        // MergedWorlds (MW-DEV R8a-6 review, W7): a covered stock slot is never picked, as the empty off hand under a two-hander is not (a ring goes to the
        // finger that is not covered).  0 with no covering handler: both loops as stock
        uint32 const covered = sMWClassMgr->HasCoveredGroups() ? _GetActiveCoveredGroups() : 0;

        // search free slot at first
        for (uint8 i = 0; i < 4; ++i)
            if (slots[i] != NULL_SLOT && !GetItemByPos(INVENTORY_SLOT_BAG_0, slots[i]))
                // in case 2hand equipped weapon (without titan grip) offhand slot empty but not free
                if (slots[i] != EQUIPMENT_SLOT_OFFHAND || !IsTwoHandUsed())
                    if (slots[i] >= EQUIPMENT_SLOT_END || (covered & (1u << slots[i])) == 0)
                        return slots[i];

        // if not found free and can swap return first appropriate from used
        for (uint8 i = 0; i < 4; ++i)
            if (slots[i] != NULL_SLOT && swap)
                if (slots[i] >= EQUIPMENT_SLOT_END || (covered & (1u << slots[i])) == 0)
                    return slots[i];

        // R8a-6 review: only covered slots fit (a necklace under a helm that covers the neck): the first one, as stock's swap search names the off hand
        // under a two-hander, so CanEquipItem answers with the covered refusal (MW_EQUIP_REFUSED_COVERED) rather than a bare ITEM_CANT_BE_EQUIPPED
        if (covered && swap)
            for (uint8 i = 0; i < 4; ++i)
                if (slots[i] != NULL_SLOT)
                    return slots[i];
    }

    // no free position
    return NULL_SLOT;
}

InventoryResult Player::CanUnequipItems(uint32 item, uint32 count) const
{
    uint32 tempcount = 0;

    InventoryResult res = EQUIP_ERR_OK;

    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == item)
            {
                InventoryResult ires = CanUnequipItem(INVENTORY_SLOT_BAG_0 << 8 | i, false);
                if (ires == EQUIP_ERR_OK)
                {
                    tempcount += pItem->GetCount();
                    if (tempcount >= count)
                        return EQUIP_ERR_OK;
                }
                else
                    res = ires;
            }

    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == item)
            {
                tempcount += pItem->GetCount();
                if (tempcount >= count)
                    return EQUIP_ERR_OK;
            }

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == item)
            {
                tempcount += pItem->GetCount();
                if (tempcount >= count)
                    return EQUIP_ERR_OK;
            }

    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                if (Item* pItem = GetItemByPos(i, j))
                    if (pItem->GetEntry() == item)
                    {
                        tempcount += pItem->GetCount();
                        if (tempcount >= count)
                            return EQUIP_ERR_OK;
                    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D302): the inventories that are not selected are carried too
    // (nothing in them is worn, so nothing there needs unequipping).  None for a character with no class inventory
    bool enough = false;
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8) -> bool
    {
        if (pItem->GetEntry() != item)
            return true;
        tempcount += pItem->GetCount();
        enough = tempcount >= count;
        return !enough;
    });
    if (enough)
        return EQUIP_ERR_OK;

    // not found req. item count and have unequippable items
    return res;
}

uint32 Player::GetItemCount(uint32 item, bool inBankAlso, Item* skipItem) const
{
    uint32 count = 0;
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; i++)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem != skipItem &&  pItem->GetEntry() == item)
                count += pItem->GetCount();

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem != skipItem && pItem->GetEntry() == item)
                count += pItem->GetCount();

    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            count += pBag->GetItemCount(item, skipItem);

    if (skipItem && skipItem->GetTemplate()->GemProperties)
        for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                if (pItem != skipItem && pItem->HasSocket())
                    count += pItem->GetGemCountWithID(item);

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D302): the inventories that are not selected count as the stock
    // carried slots above do (their backpack places, their bags, what is in their bags; gems as above).  Nothing for a character with no class inventory
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8)
    {
        if (pItem == skipItem)
            return;
        if (pItem->GetEntry() == item)
            count += pItem->GetCount();
        if (skipItem && skipItem->GetTemplate()->GemProperties && pItem->HasSocket())
            count += pItem->GetGemCountWithID(item);
    });

    if (inBankAlso)
    {
        // checking every item from 39 to 74 (including bank bags)
        for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_BAG_END; ++i)
            if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                if (pItem != skipItem && pItem->GetEntry() == item)
                    count += pItem->GetCount();

        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; ++i)
            if (Bag* pBag = GetBagByPos(i))
                count += pBag->GetItemCount(item, skipItem);

        if (skipItem && skipItem->GetTemplate()->GemProperties)
            for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_ITEM_END; ++i)
                if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                    if (pItem != skipItem && pItem->HasSocket())
                        count += pItem->GetGemCountWithID(item);
    }

    return count;
}

uint32 Player::GetItemCountWithLimitCategory(uint32 limitCategory, Item* skipItem) const
{
    uint32 count = 0;
    for (int i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem != skipItem)
                if (ItemTemplate const* pProto = pItem->GetTemplate())
                    if (pProto->ItemLimitCategory == limitCategory)
                        count += pItem->GetCount();

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem != skipItem)
                if (ItemTemplate const* pProto = pItem->GetTemplate())
                    if (pProto->ItemLimitCategory == limitCategory)
                        count += pItem->GetCount();

    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            count += pBag->GetItemCountWithLimitCategory(limitCategory, skipItem);

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): the inventories that are not selected too
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8)
    {
        if (pItem != skipItem)
            if (ItemTemplate const* pProto = pItem->GetTemplate())
                if (pProto->ItemLimitCategory == limitCategory)
                    count += pItem->GetCount();
    });

    for (int i = BANK_SLOT_ITEM_START; i < BANK_SLOT_BAG_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem != skipItem)
                if (ItemTemplate const* pProto = pItem->GetTemplate())
                    if (pProto->ItemLimitCategory == limitCategory)
                        count += pItem->GetCount();

    for (int i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            count += pBag->GetItemCountWithLimitCategory(limitCategory, skipItem);

    return count;
}

Item* Player::GetItemByGuid(ObjectGuid guid) const
{
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetGUID() == guid)
                return pItem;

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetGUID() == guid)
                return pItem;

    for (int i = BANK_SLOT_ITEM_START; i < BANK_SLOT_BAG_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetGUID() == guid)
                return pItem;

    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (pItem->GetGUID() == guid)
                        return pItem;

    for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (pItem->GetGUID() == guid)
                        return pItem;

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): an item in an inventory that is not selected, at its holder or
    // held bag address (Item::GetBagSlot), as an item in the bank is found here.  A held bag ITSELF is not: it has no address a stock path can name (no
    // container, and its own slot 19 + n is the selected inventory's bag place n), so every handler that acts on GetBagSlot / GetSlot would act on
    // another bag.  Its guid answers nullptr, the stock "not found"
    Item* held = nullptr;
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8) -> bool
    {
        if (pItem->GetGUID() != guid)
            return true;
        if (!IsHeldCarriedBag(pItem))
            held = pItem;
        return false;
    });
    if (held)
        return held;

    return nullptr;
}

Item* Player::GetItemByPos(uint16 pos) const
{
    uint8 bag = pos >> 8;
    uint8 slot = pos & 255;
    return GetItemByPos(bag, slot);
}

Player::LightSourceItemCheck Player::s_lightSourceItemCheck = nullptr;

Item* Player::GetItemByPos(uint8 bag, uint8 slot) const
{
    // MergedWorlds account bank: the account bank bag slots are reachable, the vault slots are not (only through GetBagByPos)
    if (bag == INVENTORY_SLOT_BAG_0 && (slot < BANK_SLOT_BAG_END || (slot >= KEYRING_SLOT_START && slot < CURRENCYTOKEN_SLOT_END)
        || (slot >= ACCOUNT_BANK_BAG_SLOT_START && slot < ACCOUNT_BANK_BAG_SLOT_END) || slot == LIGHT_SOURCE_SLOT))
        return m_items[slot];
    else if (Bag* pBag = GetBagByPos(bag))
        return pBag->GetItemByPos(slot);
    return nullptr;
}

Bag* Player::GetBagByPos(uint8 bag) const
{
    // MergedWorlds account bank: account bank bags and the vaults, a world tab's too (m_items directly, GetItemByPos hides the vaults)
    if ((bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END)
        || (bag >= BANK_SLOT_BAG_START && bag < BANK_SLOT_BAG_END)
        || (bag >= ACCOUNT_BANK_BAG_SLOT_START && bag < WORLD_BANK_VAULT_SLOT_END && bag != LIGHT_SOURCE_SLOT)) // MergedWorlds: not the light source slot between
        if (Item* item = m_items[bag])
            return item->ToBag();
    // MergedWorlds world equipment: a world's containers, by their bag address (PlayerWorldEquipment.cpp)
    uint8 block;
    uint8 world;
    if (GetWorldContainerOfAddress(bag, block, world))
        return m_worldContainers[block][world];
    // MergedWorlds four carried inventories (stage 9, PlayerCarriedInventory.cpp): an inventory that is not selected, its holder or a held bag
    uint8 inventory;
    int8 bagPlace;
    if (GetCarriedAddressInfo(bag, inventory, bagPlace))
        return bagPlace < 0 ? m_mwInventories[inventory].holder : m_mwInventories[inventory].heldBags[bagPlace];
    return nullptr;
}

uint32 Player::GetFreeInventorySpace() const
{
    uint32 freeSpace = 0;

    // Check backpack (MergedWorlds stage 9 chunk 9.3: a reserved place of the selected class inventory is not free)
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
    {
        Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item && !_IsSelectedStockPlaceReserved(INVENTORY_SLOT_BAG_0, slot))
            freeSpace += 1;
    }

    // Check bags
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
    {
        if (Bag* bag = GetBagByPos(i))
        {
            freeSpace += bag->GetFreeSlots();
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                if (!bag->GetItemByPos(uint8(j)) && _IsSelectedStockPlaceReserved(i, uint8(j)) && freeSpace)
                    --freeSpace;
        }
    }

    return freeSpace;
}

// MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): the selected inventory's free places exactly as the stock count above,
// plus those of each inventory the store overflows into for this item (none before chunk 9.2b: _GetCarriedOverflowMask), so a check and the store agree
uint32 Player::GetFreeInventorySpace(ItemTemplate const* proto) const
{
    // Chunk 9.2b: the selected inventory's places count when the store may put the item there (an item not known yet: only when it is the Shared one)
    bool const selectedCounts = proto ? _MaySelectedInventoryHold(proto) : (m_mwSelectedInventory == MW_CARRIED_INVENTORY_SHARED || AreCarriedSlotsBorrowed());
    uint32 freeSpace = selectedCounts ? GetFreeInventorySpace() : 0;
    uint8 const overflow = _GetCarriedOverflowMask(proto);
    for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
        if (overflow & (1u << i))
            freeSpace += _GetCarriedFreePlaces(i, proto);
    return freeSpace;
}

Item* Player::GetWeaponForAttack(WeaponAttackType attackType, bool useable /*= false*/) const
{
    uint8 slot;
    switch (attackType)
    {
        case BASE_ATTACK:
            slot = EQUIPMENT_SLOT_MAINHAND;
            break;
        case OFF_ATTACK:
            slot = EQUIPMENT_SLOT_OFFHAND;
            break;
        case RANGED_ATTACK:
            slot = EQUIPMENT_SLOT_RANGED;
            break;
        default:
            return nullptr;
    }

    Item* item = nullptr;
    if (useable)
        item = GetUseableItemByPos(INVENTORY_SLOT_BAG_0, slot);
    else
        item = GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    if (!item || item->GetTemplate()->Class != ITEM_CLASS_WEAPON)
        return nullptr;

    if (!useable)
        return item;

    if (item->GivesNothing() || IsInFeralForm())
        return nullptr;

    return item;
}

Item* Player::GetShield(bool useable) const
{
    Item* item = nullptr;
    if (useable)
        item = GetUseableItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    else
        item = GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
    if (!item || item->GetTemplate()->Class != ITEM_CLASS_ARMOR)
        return nullptr;

    if (!useable)
        return item;

    if (item->GivesNothing())
        return nullptr;

    return item;
}

WeaponAttackType Player::GetAttackBySlot(uint8 slot)
{
    switch (slot)
    {
        case EQUIPMENT_SLOT_MAINHAND:
            return BASE_ATTACK;
        case EQUIPMENT_SLOT_OFFHAND:
            return OFF_ATTACK;
        case EQUIPMENT_SLOT_RANGED:
            return RANGED_ATTACK;
        default:
            return MAX_ATTACK;
    }
}

bool Player::IsInventoryPos(uint8 bag, uint8 slot)
{
    if (bag == INVENTORY_SLOT_BAG_0 && slot == NULL_SLOT)
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END))
        return true;
    if (bag >= INVENTORY_SLOT_BAG_START && bag < INVENTORY_SLOT_BAG_END)
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= KEYRING_SLOT_START && slot < CURRENCYTOKEN_SLOT_END))
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && slot == LIGHT_SOURCE_SLOT)
        return true;
    return false;
}

bool Player::IsEquipmentPos(uint8 bag, uint8 slot)
{
    if (bag == INVENTORY_SLOT_BAG_0 && (slot < EQUIPMENT_SLOT_END))
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END))
        return true;
    return false;
}

bool Player::IsBankPos(uint8 bag, uint8 slot)
{
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= BANK_SLOT_ITEM_START && slot < BANK_SLOT_ITEM_END))
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= BANK_SLOT_BAG_START && slot < BANK_SLOT_BAG_END))
        return true;
    if (bag >= BANK_SLOT_BAG_START && bag < BANK_SLOT_BAG_END)
        return true;
    // MergedWorlds account bank: it is used through the banker like the bank, so it counts as a bank position
    if (IsAccountBankPos(bag, slot))
        return true;
    return false;
}

bool Player::IsAccountBankPos(uint8 bag, uint8 slot)
{
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= ACCOUNT_BANK_BAG_SLOT_START && slot < ACCOUNT_BANK_BAG_SLOT_END))
        return true;
    if (bag >= ACCOUNT_BANK_BAG_SLOT_START && bag < WORLD_BANK_VAULT_SLOT_END && bag != LIGHT_SOURCE_SLOT) // MergedWorlds: not the light source slot between
        return true;
    return false;
}

// MergedWorlds world bank: written by the modules at startup, before any session exists, and only read after that
static uint8 WorldBankEnabledMask = 0;

void Player::SetWorldBankEnabled(uint8 world, bool enabled)
{
    if (world == WORLD_BANK_ACCOUNT || world > MAX_WORLD_BANK_WORLD)
        return;

    uint8 worldBit = uint8(1 << (world - 1));
    WorldBankEnabledMask = enabled ? uint8(WorldBankEnabledMask | worldBit) : uint8(WorldBankEnabledMask & ~worldBit);
}

bool Player::IsWorldBankEnabled(uint8 world)
{
    return world != WORLD_BANK_ACCOUNT && world <= MAX_WORLD_BANK_WORLD && (WorldBankEnabledMask & (1 << (world - 1))) != 0;
}

uint8 Player::GetWorldBankEnabledMask()
{
    return WorldBankEnabledMask;
}

uint16 Player::GetInventorySlotUpdateField(uint8 slot)
{
    // MergedWorlds bank expansion: the stock fields hold the first 150 slots, the rest were appended to the player fields
    if (slot < PLAYER_INV_SLOT_STOCK_FIELD_COUNT)
        return PLAYER_FIELD_INV_SLOT_HEAD + (slot * 2);
    return PLAYER_FIELD_INV_SLOT_EXTENDED + ((slot - PLAYER_INV_SLOT_STOCK_FIELD_COUNT) * 2);
}

bool Player::IsBagPos(uint16 pos)
{
    uint8 bag = pos >> 8;
    uint8 slot = pos & 255;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END))
        return true;
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= BANK_SLOT_BAG_START && slot < BANK_SLOT_BAG_END))
        return true;
    // MergedWorlds account bank bag slots (the vault slots are never a position an item can be moved to or from)
    if (bag == INVENTORY_SLOT_BAG_0 && (slot >= ACCOUNT_BANK_BAG_SLOT_START && slot < ACCOUNT_BANK_BAG_SLOT_END))
        return true;
    return false;
}

bool Player::IsValidPos(uint8 bag, uint8 slot, bool explicit_pos)
{
    // MergedWorlds world equipment: never a place a packet may name for the stock handlers.  The drags that may are handed to the world's
    // module before this (WorldSession::HandleSwapItem, HandleAutoStoreBagItemOpcode)
    if (IsWorldContainerAddress(bag))
        return false;

    // MergedWorlds four carried inventories (stage 9 chunk 9.1, D303): nor the holders and held bags of the inventories that are not selected (GetBagByPos
    // resolves them).  A packet names the selected inventory's places (the stock slots) only
    if (IsCarriedHolderAddress(bag))
        return false;

    // post selected
    if (bag == NULL_BAG && !explicit_pos)
        return true;

    if (bag == INVENTORY_SLOT_BAG_0)
    {
        // any post selected
        if (slot == NULL_SLOT && !explicit_pos)
            return true;

        // equipment
        if (slot < EQUIPMENT_SLOT_END)
            return true;

        // bag equip slots
        if (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END)
            return true;

        // backpack slots
        if (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END)
            return true;

        // keyring slots
        if (slot >= KEYRING_SLOT_START && slot < KEYRING_SLOT_END)
            return true;

        // light source slot
        if (slot == LIGHT_SOURCE_SLOT)
            return true;

        // bank main slots
        if (slot >= BANK_SLOT_ITEM_START && slot < BANK_SLOT_ITEM_END)
            return true;

        // bank bag slots
        if (slot >= BANK_SLOT_BAG_START && slot < BANK_SLOT_BAG_END)
            return true;

        // MergedWorlds account bank bag slots
        if (slot >= ACCOUNT_BANK_BAG_SLOT_START && slot < ACCOUNT_BANK_BAG_SLOT_END)
            return true;

        return false;
    }

    // bag content slots
    // bank bag content slots
    if (Bag* pBag = GetBagByPos(bag))
    {
        // any post selected
        if (slot == NULL_SLOT && !explicit_pos)
            return true;

        return slot < pBag->GetBagSize();
    }

    // where this?
    return false;
}

bool Player::HasItemCount(uint32 item, uint32 count, bool inBankAlso) const
{
    uint32 tempcount = 0;
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; i++)
    {
        Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (pItem && pItem->GetEntry() == item && !pItem->IsInTrade())
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }
    }
    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
    {
        Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (pItem && pItem->GetEntry() == item && !pItem->IsInTrade())
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }
    }
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
    {
        if (Bag* pBag = GetBagByPos(i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); j++)
            {
                Item* pItem = GetItemByPos(i, j);
                if (pItem && pItem->GetEntry() == item && !pItem->IsInTrade())
                {
                    tempcount += pItem->GetCount();
                    if (tempcount >= count)
                        return true;
                }
            }
        }
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D302): the inventories that are not selected count too.  Nothing
    // for a character with no class inventory
    bool enough = false;
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8) -> bool
    {
        if (pItem->GetEntry() != item || pItem->IsInTrade())
            return true;
        tempcount += pItem->GetCount();
        enough = tempcount >= count;
        return !enough;
    });
    if (enough)
        return true;

    if (inBankAlso)
    {
        for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_ITEM_END; i++)
        {
            Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
            if (pItem && pItem->GetEntry() == item && !pItem->IsInTrade())
            {
                tempcount += pItem->GetCount();
                if (tempcount >= count)
                    return true;
            }
        }
        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
        {
            if (Bag* pBag = GetBagByPos(i))
            {
                for (uint32 j = 0; j < pBag->GetBagSize(); j++)
                {
                    Item* pItem = GetItemByPos(i, j);
                    if (pItem && pItem->GetEntry() == item && !pItem->IsInTrade())
                    {
                        tempcount += pItem->GetCount();
                        if (tempcount >= count)
                            return true;
                    }
                }
            }
        }
    }

    return false;
}

bool Player::HasItemOrGemWithIdEquipped(uint32 item, uint32 count, uint8 except_slot) const
{
    uint32 tempcount = 0;
    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        if (i == except_slot)
            continue;

        Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (pItem && pItem->GetEntry() == item)
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }
    }

    // MergedWorlds stage 8 chunk 8.5b (research 12 section 4.7): an item in effect in a class container (Face, Arms) is worn: it counts for
    // unique-equipped; except_slot 19 to 22 leaves out the one of that group (it is the one being replaced)
    for (uint8 g = MW_EQUIP_GROUP_NO_STOCK_FIRST; g < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++g)
    {
        if (g == except_slot)
            continue;
        Item* pItem = GetClassContainerItemInEffect(g);
        if (pItem && pItem->GetEntry() == item)
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }
    }

    ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(item);
    if (pProto && pProto->GemProperties)
    {
        for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
        {
            if (i == except_slot)
                continue;

            Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
            if (pItem && pItem->HasSocket())
            {
                tempcount += pItem->GetGemCountWithID(item);
                if (tempcount >= count)
                    return true;
            }
        }
    }

    return false;
}

bool Player::HasItemOrGemWithLimitCategoryEquipped(uint32 limitCategory, uint32 count, uint8 except_slot) const
{
    uint32 tempcount = 0;
    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        if (i == except_slot)
            continue;

        Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (!pItem)
            continue;

        ItemTemplate const* pProto = pItem->GetTemplate();
        if (!pProto)
            continue;

        if (pProto->ItemLimitCategory == limitCategory)
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }

        if (pProto->Socket[0].Color || pItem->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT))
        {
            tempcount += pItem->GetGemCountWithLimitCategory(limitCategory);
            if (tempcount >= count)
                return true;
        }
    }

    // MergedWorlds stage 8 chunk 8.5b (research 12 section 4.7): an item in effect in a class container counts for a limit category; one that is not in
    // effect does not.  except_slot 19 to 22 leaves out the one of that group
    for (uint8 g = MW_EQUIP_GROUP_NO_STOCK_FIRST; g < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++g)
    {
        if (g == except_slot)
            continue;
        Item* pItem = GetClassContainerItemInEffect(g);
        ItemTemplate const* pProto = pItem ? pItem->GetTemplate() : nullptr;
        if (pProto && pProto->ItemLimitCategory == limitCategory)
        {
            tempcount += pItem->GetCount();
            if (tempcount >= count)
                return true;
        }
    }

    return false;
}

InventoryResult Player::CanTakeMoreSimilarItems(uint32 entry, uint32 count, Item* item, uint32* no_space_count /*= nullptr*/, uint32* itemLimitedByLimitCategory /*= nullptr*/) const
{
    ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(entry);
    if (!pProto)
    {
        if (no_space_count)
            *no_space_count = count;
        return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
    }

    if (item && item->m_lootGenerated)
        return EQUIP_ERR_ALREADY_LOOTED;

    // no maximum
    if ((pProto->MaxCount <= 0 && pProto->ItemLimitCategory == 0) || pProto->MaxCount == 2147483647)
        return EQUIP_ERR_OK;

    if (pProto->MaxCount > 0)
    {
        // MergedWorlds equipment per class (stage 8 chunk 8.3, research 12 section 4.7): a unique item in an active class's container counts too, so a
        // container is no place to hide one.  Only here: GetItemCount itself (quests, reagents, DestroyItemCount) does not see the containers
        uint32 curcount = GetItemCount(pProto->ItemId, true, item) + _GetClassContainerItemCount(pProto->ItemId, item);
        if (curcount + count > uint32(pProto->MaxCount))
        {
            if (no_space_count)
                *no_space_count = count + curcount - pProto->MaxCount;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }
    }

    // check unique-equipped limit
    if (pProto->ItemLimitCategory)
    {
        ItemLimitCategoryEntry const* limitEntry = sItemLimitCategoryStore.LookupEntry(pProto->ItemLimitCategory);
        if (!limitEntry)
        {
            if (no_space_count)
                *no_space_count = count;
            return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;
        }

        if (limitEntry->mode == ITEM_LIMIT_CATEGORY_MODE_HAVE)
        {
            uint32 curcount = GetItemCountWithLimitCategory(pProto->ItemLimitCategory, item) + _GetClassContainerItemCountWithLimitCategory(pProto->ItemLimitCategory, item);   // MergedWorlds stage 8.3
            if (curcount + count > uint32(limitEntry->maxCount))
            {
                if (no_space_count)
                    *no_space_count = count + curcount - limitEntry->maxCount;
                if (itemLimitedByLimitCategory)
                    *itemLimitedByLimitCategory = pProto->ItemId;
                return EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED;
            }
        }
    }

    return EQUIP_ERR_OK;
}

bool Player::HasItemTotemCategory(uint32 TotemCategory) const
{
    Item* pItem;
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (pItem && IsTotemCategoryCompatiableWith(pItem->GetTemplate(), TotemCategory))
            return true;
    }
    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
    {
        pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (pItem && IsTotemCategoryCompatiableWith(pItem->GetTemplate(), TotemCategory))
            return true;
    }
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = GetBagByPos(i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                pItem = GetItemByPos(i, j);
                if (pItem && IsTotemCategoryCompatiableWith(pItem->GetTemplate(), TotemCategory))
                    return true;
            }
        }
    }
    // MW-DEV T1174-C (SPEC-T1174 Q4, Lane Core's ruling): an item IN EFFECT at a group with no stock slot is worn (an instrument in the Bard's
    // Instrument place answers a song's totem category).  Only those, as Spell::CheckItems counts a cast item in effect: the other items of a class
    // container (a held class's place) are not carried
    for (uint8 g = MW_EQUIP_GROUP_NO_STOCK_FIRST; g < MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT; ++g)
    {
        pItem = GetClassContainerItemInEffect(g);
        if (pItem && IsTotemCategoryCompatiableWith(pItem->GetTemplate(), TotemCategory))
            return true;
    }
    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): a tool in an inventory that is not selected is carried too
    return !ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* heldItem, uint8) -> bool
    {
        return !IsTotemCategoryCompatiableWith(heldItem->GetTemplate(), TotemCategory);
    });
}

bool Player::IsTotemCategoryCompatiableWith(ItemTemplate const* pProto, uint32 requiredTotemCategoryId) const
{
    if (requiredTotemCategoryId == 0)
        return true;
    if (pProto->TotemCategory == 0)
        return false;

    TotemCategoryEntry const* itemEntry = sTotemCategoryStore.LookupEntry(pProto->TotemCategory);
    if (!itemEntry)
        return false;
    TotemCategoryEntry const* reqEntry = sTotemCategoryStore.LookupEntry(requiredTotemCategoryId);
    if (!reqEntry)
        return false;

    if (itemEntry->categoryType != reqEntry->categoryType)
        return false;

    if ((itemEntry->categoryMask & reqEntry->categoryMask) != reqEntry->categoryMask)
        return false;

    // xinef: check skill requirements, needed for enchants!
    if (pProto->RequiredSkill)
        if (this->GetSkillValue(pProto->RequiredSkill) < pProto->RequiredSkillRank)
            return false;

    return true;
}

InventoryResult Player::CanStoreItem_InSpecificSlot(uint8 bag, uint8 slot, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool swap, Item* pSrcItem) const
{
    Item* pItem2 = GetItemByPos(bag, slot);

    // ignore move item (this slot will be empty at move)
    if (pItem2 == pSrcItem)
        pItem2 = nullptr;

    uint32 need_space;

    // empty specific slot - check item fit to slot
    if (!pItem2 || swap)
    {
        if (bag == INVENTORY_SLOT_BAG_0)
        {
            // keyring case
            if (slot >= KEYRING_SLOT_START && slot < KEYRING_SLOT_START + GetMaxKeyringSize() && !(pProto->BagFamily & BAG_FAMILY_MASK_KEYS))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            // currencytoken case
            if (slot >= CURRENCYTOKEN_SLOT_START && slot < CURRENCYTOKEN_SLOT_END && !(pProto->IsCurrencyToken()))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            // EQWOW light source slot
            if (slot == LIGHT_SOURCE_SLOT && (!s_lightSourceItemCheck || !s_lightSourceItemCheck(pProto->ItemId)))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            // prevent cheating (MergedWorlds account bank: the vault slots never hold anything but the vaults)
            if ((slot >= BUYBACK_SLOT_START && slot < BUYBACK_SLOT_END) || IsAccountBankVaultSlot(slot) || slot >= PLAYER_SLOT_END)
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            // MergedWorlds four carried inventories (stage 9 chunk 9.3): a stock place of the selected class inventory that holds a row the loader left
            if (_IsSelectedStockPlaceReserved(bag, slot))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
        }
        else
        {
            Bag* pBag = GetBagByPos(bag);
            if (!pBag)
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            ItemTemplate const* pBagProto = pBag->GetTemplate();
            if (!pBagProto)
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            if (slot >= pBagProto->ContainerSlots)
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            if (!ItemCanGoIntoBag(pProto, pBagProto))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

            // MergedWorlds four carried inventories (stage 9 chunk 9.2b): a holder has 16 places (its template has the vault's 36), and a place holding a
            // row the loader left is never free (IsCarriedPlaceReserved)
            if (IsCarriedHolderAddress(bag) && (slot >= pBag->GetBagSize() || _IsCarriedAddressPlaceReserved(bag, slot)))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
            // Chunk 9.3: a stock bag's place of the selected class inventory that holds one
            if (_IsSelectedStockPlaceReserved(bag, slot))
                return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
        }

        // non empty stack with space
        need_space = pProto->GetMaxStackSize();
    }
        // non empty slot, check item type
    else
    {
        // can be merged at least partly
        InventoryResult res  = pItem2->CanBeMergedPartlyWith(pProto, pSrcItem); // MergedWorlds: the source
        if (res != EQUIP_ERR_OK)
            return res;

        // free stack space or infinity
        need_space = pProto->GetMaxStackSize() - pItem2->GetCount();
    }

    if (need_space > count)
        need_space = count;

    ItemPosCount newPosition = ItemPosCount((bag << 8) | slot, need_space);
    if (!newPosition.isContainedIn(dest))
    {
        dest.push_back(newPosition);
        count -= need_space;
    }
    return EQUIP_ERR_OK;
}

InventoryResult Player::CanStoreItem_InBag(uint8 bag, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool merge, bool non_specialized, Item* pSrcItem, uint8 skip_bag, uint8 skip_slot) const
{
    // skip specific bag already processed in first called CanStoreItem_InBag
    if (bag == skip_bag)
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    // skip not existed bag or self targeted bag
    Bag* pBag = GetBagByPos(bag);
    if (!pBag || pBag == pSrcItem || (pSrcItem && (pSrcItem->GetGUID() == pBag->GetGUID())))
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    if (pSrcItem && pSrcItem->IsNotEmptyBag())
        return EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS;

    ItemTemplate const* pBagProto = pBag->GetTemplate();
    if (!pBagProto)
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    // specialized bag mode or non-specilized
    if (non_specialized != (pBagProto->Class == ITEM_CLASS_CONTAINER && pBagProto->SubClass == ITEM_SUBCLASS_CONTAINER))
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    if (!ItemCanGoIntoBag(pProto, pBagProto))
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    // MergedWorlds four carried inventories (stage 9 chunk 9.2b): a holder or held bag's places that hold a row the loader left are never chosen
    bool const carriedAddress = IsCarriedHolderAddress(bag);

    for (uint32 j = 0; j < pBag->GetBagSize(); j++)
    {
        // skip specific slot already processed in first called CanStoreItem_InSpecificSlot
        if (j == skip_slot)
            continue;

        if (carriedAddress && _IsCarriedAddressPlaceReserved(bag, uint8(j)))
            continue;
        // Chunk 9.3: and a stock bag's places of the selected class inventory that hold one
        if (_IsSelectedStockPlaceReserved(bag, uint8(j)))
            continue;

        Item* pItem2 = GetItemByPos(bag, j);

        // ignore move item (this slot will be empty at move)
        if (pItem2 == pSrcItem)
            pItem2 = nullptr;

        // if merge skip empty, if !merge skip non-empty
        if ((pItem2 != nullptr) != merge)
            continue;

        uint32 need_space = pProto->GetMaxStackSize();

        if (pItem2)
        {
            // can be merged at least partly
            uint8 res  = pItem2->CanBeMergedPartlyWith(pProto, pSrcItem); // MergedWorlds: the source
            if (res != EQUIP_ERR_OK)
                continue;

            // descrease at current stacksize
            need_space -= pItem2->GetCount();
        }

        if (need_space > count)
            need_space = count;

        ItemPosCount newPosition = ItemPosCount((bag << 8) | j, need_space);
        if (!newPosition.isContainedIn(dest))
        {
            dest.push_back(newPosition);
            count -= need_space;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }
    return EQUIP_ERR_OK;
}

InventoryResult Player::CanStoreItem_InInventorySlots(uint8 slot_begin, uint8 slot_end, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool merge, Item* pSrcItem, uint8 skip_bag, uint8 skip_slot) const
{
    //this is never called for non-bag slots so we can do this
    if (pSrcItem && pSrcItem->IsNotEmptyBag())
        return EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS;

    for (uint32 j = slot_begin; j < slot_end; j++)
    {
        // skip specific slot already processed in first called CanStoreItem_InSpecificSlot
        if (INVENTORY_SLOT_BAG_0 == skip_bag && j == skip_slot)
            continue;

        // MergedWorlds four carried inventories (stage 9 chunk 9.3): a stock place of the selected class inventory that holds a row the loader left
        if (_IsSelectedStockPlaceReserved(INVENTORY_SLOT_BAG_0, uint8(j)))
            continue;

        Item* pItem2 = GetItemByPos(INVENTORY_SLOT_BAG_0, j);

        // ignore move item (this slot will be empty at move)
        if (pItem2 == pSrcItem)
            pItem2 = nullptr;

        // if merge skip empty, if !merge skip non-empty
        if ((pItem2 != nullptr) != merge)
            continue;

        uint32 need_space = pProto->GetMaxStackSize();

        if (pItem2)
        {
            // can be merged at least partly
            uint8 res  = pItem2->CanBeMergedPartlyWith(pProto, pSrcItem); // MergedWorlds: the source
            if (res != EQUIP_ERR_OK)
                continue;

            // descrease at current stacksize
            need_space -= pItem2->GetCount();
        }

        if (need_space > count)
            need_space = count;

        ItemPosCount newPosition = ItemPosCount((INVENTORY_SLOT_BAG_0 << 8) | j, need_space);
        if (!newPosition.isContainedIn(dest))
        {
            dest.push_back(newPosition);
            count -= need_space;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }
    return EQUIP_ERR_OK;
}

InventoryResult Player::CanStoreItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, uint32 entry, uint32 count, Item* pItem, bool swap, uint32* no_space_count) const
{
    LOG_DEBUG("entities.player.items", "STORAGE: CanStoreItem bag = {}, slot = {}, item = {}, count = {}", bag, slot, entry, count);

    // MergedWorlds world equipment: only its own calls store there, never a generic store (loot, buy, split, autostore)
    if (IsWorldContainerAddress(bag))
    {
        if (no_space_count)
            *no_space_count = count;
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
    }

    ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(entry);
    if (!pProto)
    {
        if (no_space_count)
            *no_space_count = count;
        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_ITEM_NOT_FOUND;
    }

    if (pItem)
    {
        // you bad chet0rz, wpe pro
        if (bag == NULL_BAG && slot == NULL_SLOT)
            if (pItem->IsBag() && pItem->IsNotEmptyBag())
                return EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS;

        // swapping/merging with currently looted item
        if (pItem->GetGUID() == GetLootGUID())
        {
            if (no_space_count)
                *no_space_count = count;
            return EQUIP_ERR_ALREADY_LOOTED;
        }

        if (pItem->IsBindedNotWith(this))
        {
            if (no_space_count)
                *no_space_count = count;
            return EQUIP_ERR_DONT_OWN_THAT_ITEM;
        }
    }

    // check count of items (skip for auto move for same player from bank)
    uint32 no_similar_count = 0;                            // can't store this amount similar items
    InventoryResult res = CanTakeMoreSimilarItems(entry, count, pItem, &no_similar_count);
    if (res != EQUIP_ERR_OK)
    {
        if (count == no_similar_count)
        {
            if (no_space_count)
                *no_space_count = no_similar_count;
            return res;
        }
        count -= no_similar_count;
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 sections 5.1, 5.2 and 6.1): the world rule.  The stock carried slots are
    // the selected inventory's; a holder or held bag address is its inventory's; the keyring and the currency places are the character's and take
    // anything as before.  With the Shared inventory selected (always before chunk 9.3) both are true and every search below is the stock one, unless
    // the item's world keeps it out of the Shared bags (or the borrowed stock slots) at the character's map (Lane Core C4 step A, _MaySelectedInventoryHold)
    bool const selectedMayHold = _MaySelectedInventoryHold(pProto);
    bool namedBagMayHold = true;
    if (bag != NULL_BAG)
    {
        uint8 placeInventory = 0;
        if (_GetCarriedInventoryOfPos(bag, slot == NULL_SLOT ? uint8(INVENTORY_SLOT_ITEM_START) : slot, placeInventory))
            namedBagMayHold = placeInventory == m_mwSelectedInventory ? selectedMayHold : CanInventoryHoldItem(placeInventory, pProto);
    }

    // in specific slot
    if (bag != NULL_BAG && slot != NULL_SLOT)
    {
        // MergedWorlds (chunk 9.2b): a named place is judged by the inventory it belongs to, and never overflows
        if (!namedBagMayHold)
        {
            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
        }
        res = CanStoreItem_InSpecificSlot(bag, slot, dest, pProto, count, swap, pItem);
        if (res != EQUIP_ERR_OK)
        {
            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return res;
        }

        if (count == 0)
        {
            if (no_similar_count == 0)
                return EQUIP_ERR_OK;

            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }
    }

    // not specific slot or have space for partly store only in specific slot

    // in specific bag
    if (bag != NULL_BAG)
    {
        // search stack in bag for merge to
        if (pProto->Stackable != 1)
        {
            if (bag == INVENTORY_SLOT_BAG_0)               // inventory
            {
                res = CanStoreItem_InInventorySlots(KEYRING_SLOT_START, CURRENCYTOKEN_SLOT_END, dest, pProto, count, true, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }

                res = selectedMayHold ? CanStoreItem_InInventorySlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, dest, pProto, count, true, pItem, bag, slot) : EQUIP_ERR_OK;
                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
            }
            else                                            // equipped bag
            {
                // we need check 2 time (specialized/non_specialized), use NULL_BAG to prevent skipping bag
                res = namedBagMayHold ? CanStoreItem_InBag(bag, dest, pProto, count, true, false, pItem, NULL_BAG, slot) : EQUIP_ERR_OK;
                if (res != EQUIP_ERR_OK)
                    res = namedBagMayHold ? CanStoreItem_InBag(bag, dest, pProto, count, true, true, pItem, NULL_BAG, slot) : EQUIP_ERR_OK;

                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
            }
        }

        // search free slot in bag for place to
        if (bag == INVENTORY_SLOT_BAG_0)                     // inventory
        {
            // search free slot - keyring case
            if (pProto->BagFamily & BAG_FAMILY_MASK_KEYS)
            {
                uint32 keyringSize = GetMaxKeyringSize();
                res = CanStoreItem_InInventorySlots(KEYRING_SLOT_START, KEYRING_SLOT_START + keyringSize, dest, pProto, count, false, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }

                res = CanStoreItem_InInventorySlots(CURRENCYTOKEN_SLOT_START, CURRENCYTOKEN_SLOT_END, dest, pProto, count, false, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
            }
            else if (pProto->IsCurrencyToken())
            {
                res = CanStoreItem_InInventorySlots(CURRENCYTOKEN_SLOT_START, CURRENCYTOKEN_SLOT_END, dest, pProto, count, false, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                {
                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return res;
                }

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
            }

            res = selectedMayHold ? CanStoreItem_InInventorySlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, dest, pProto, count, false, pItem, bag, slot) : EQUIP_ERR_OK;
            if (res != EQUIP_ERR_OK)
            {
                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return res;
            }

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }
        else                                                // equipped bag
        {
            res = namedBagMayHold ? CanStoreItem_InBag(bag, dest, pProto, count, false, false, pItem, NULL_BAG, slot) : EQUIP_ERR_OK;
            if (res != EQUIP_ERR_OK)
                res = namedBagMayHold ? CanStoreItem_InBag(bag, dest, pProto, count, false, true, pItem, NULL_BAG, slot) : EQUIP_ERR_OK;

            if (res != EQUIP_ERR_OK)
            {
                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return res;
            }

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }
    }

    // not specific bag or have space for partly store only in specific bag

    // search stack for merge to
    if (pProto->Stackable != 1)
    {
        res = CanStoreItem_InInventorySlots(KEYRING_SLOT_START, CURRENCYTOKEN_SLOT_END, dest, pProto, count, true, pItem, bag, slot);
        if (res != EQUIP_ERR_OK)
        {
            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return res;
        }

        if (count == 0)
        {
            if (no_similar_count == 0)
                return EQUIP_ERR_OK;

            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }

        res = selectedMayHold ? CanStoreItem_InInventorySlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, dest, pProto, count, true, pItem, bag, slot) : EQUIP_ERR_OK;
        if (res != EQUIP_ERR_OK)
        {
            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return res;
        }

        if (count == 0)
        {
            if (no_similar_count == 0)
                return EQUIP_ERR_OK;

            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }

        if (pProto->BagFamily)
        {
            for (uint32 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
            {
                res = selectedMayHold ? CanStoreItem_InBag(i, dest, pProto, count, true, false, pItem, bag, slot) : EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
                if (res != EQUIP_ERR_OK)
                    continue;

                if (count == 0)
                {
                    if (no_similar_count == 0)
                        return EQUIP_ERR_OK;

                    if (no_space_count)
                        *no_space_count = count + no_similar_count;
                    return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
                }
            }
        }

        for (uint32 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
        {
            res = selectedMayHold ? CanStoreItem_InBag(i, dest, pProto, count, true, true, pItem, bag, slot) : EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }
    }

    // search free slot - special bag case
    if (pProto->BagFamily)
    {
        if (pProto->BagFamily & BAG_FAMILY_MASK_KEYS)
        {
            uint32 keyringSize = GetMaxKeyringSize();
            res = CanStoreItem_InInventorySlots(KEYRING_SLOT_START, KEYRING_SLOT_START + keyringSize, dest, pProto, count, false, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
            {
                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return res;
            }

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }
        else if (pProto->IsCurrencyToken())
        {
            res = CanStoreItem_InInventorySlots(CURRENCYTOKEN_SLOT_START, CURRENCYTOKEN_SLOT_END, dest, pProto, count, false, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
            {
                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return res;
            }

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }

        for (uint32 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
        {
            res = selectedMayHold ? CanStoreItem_InBag(i, dest, pProto, count, false, false, pItem, bag, slot) : EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
            {
                if (no_similar_count == 0)
                    return EQUIP_ERR_OK;

                if (no_space_count)
                    *no_space_count = count + no_similar_count;
                return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
            }
        }
    }

    if (pItem && pItem->IsNotEmptyBag())
        return EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG;

    // search free slot
    res = selectedMayHold ? CanStoreItem_InInventorySlots(INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END, dest, pProto, count, false, pItem, bag, slot) : EQUIP_ERR_OK;
    if (res != EQUIP_ERR_OK)
    {
        if (no_space_count)
            *no_space_count = count + no_similar_count;
        return res;
    }

    if (count == 0)
    {
        if (no_similar_count == 0)
            return EQUIP_ERR_OK;

        if (no_space_count)
            *no_space_count = count + no_similar_count;
        return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
    }

    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
    {
        res = selectedMayHold ? CanStoreItem_InBag(i, dest, pProto, count, false, true, pItem, bag, slot) : EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;
        if (res != EQUIP_ERR_OK)
            continue;

        if (count == 0)
        {
            if (no_similar_count == 0)
                return EQUIP_ERR_OK;

            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 6.1 step 3, D304): what the selected inventory had no room for, or
    // may not hold, goes down the overflow order (Shared, the Primary's, the Secondary's, the Bonus's), each inventory that may hold it searched whole
    // with the same inner order.  Only for "anywhere" (NULL_BAG): a named place or bag, and the stock search it falls through to, never overflows.  None
    // while a module has its own set in the stock slots (section 4.5).  A character with room in its selected inventory never gets here
    if (bag == NULL_BAG && count > 0)
    {
        _CanStoreItemInOverflow(dest, pProto, count, pItem);
        if (count == 0)
        {
            if (no_similar_count == 0)
                return EQUIP_ERR_OK;

            if (no_space_count)
                *no_space_count = count + no_similar_count;
            return EQUIP_ERR_CANT_CARRY_MORE_OF_THIS;
        }
    }

    if (no_space_count)
        *no_space_count = count + no_similar_count;

    // MergedWorlds four carried inventories (chunk 9.6, TODO T142 e and T143 l): a named bag (the backpack included) of an inventory that may not hold
    // the item answered "Inventory is full", which it need not be: the stock "That item doesn't go in that container." (as a named place answers)
    if (bag != NULL_BAG && !namedBagMayHold)
        return EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG;

    return EQUIP_ERR_INVENTORY_FULL;
}

//////////////////////////////////////////////////////////////////////////
InventoryResult Player::CanStoreItems(Item** items, int count, uint32* itemLimitedByLimitCategory, Item const* leaving) const
{
    // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 6.4 and risk 5): the trade's test for several items at once, made
    // to simulate exactly what the stores after it do (WorldSession::moveItems: CanStoreItem "anywhere" then MoveItemToInventory, item by item; a store
    // that fails after this test passed leaves the item in nobody's bags).  A mock-up of every place the store can choose, in CanStoreItem's own order:
    // the keyring and currency places (the character's), the selected inventory if the world rule lets it hold the item (its stacks: backpack, special
    // bags, plain bags; then its special bags', backpack's and plain bags' free places), then each inventory of the overflow order that may hold it
    // (GetCarriedOverflowMask: its holder and held bags, the same inner order; a place holding a reserved row is never free).  An item in a trade leaves
    // its place first (the trade removes both sides' items before it stores any).  Stricter than the stock test where that was looser: a merge books
    // only what the stack has room for, and the unique and limit counts are asked for every copy of an entry in the trade together
    struct MockPlace
    {
        Item* item = nullptr;       // what is there, or the traded item booked there
        uint32 count = 0;
        bool blocked = false;       // a reserved place (a row the loader left)
    };
    struct MockBag
    {
        ItemTemplate const* proto = nullptr;
        bool plain = false;
        std::vector<MockPlace> places;
    };
    struct MockInventory
    {
        bool present = false;
        MockPlace backpack[MW_CARRIED_HOLDER_SIZE];
        MockBag bags[MW_CARRIED_BAG_PLACES];
    };

    MockPlace keyring[KEYRING_SLOT_END - KEYRING_SLOT_START];
    MockPlace currency[CURRENCYTOKEN_SLOT_END - CURRENCYTOKEN_SLOT_START];
    MockInventory inventories[MW_CARRIED_INVENTORY_COUNT];

    // Chunk 9.8: an item that leaves its place before the stores (leaving: the refunded item) leaves it free, as an item in a trade does
    auto fill = [leaving](MockPlace& place, Item* item)
    {
        if (item && !item->IsInTrade() && item != leaving)
        {
            place.item = item;
            place.count = item->GetCount();
        }
    };
    auto fillBag = [&fill, leaving](MockBag& mock, Bag* bag)
    {
        if (!bag || !bag->GetTemplate() || bag == leaving)
            return;
        mock.proto = bag->GetTemplate();
        mock.plain = mock.proto->Class == ITEM_CLASS_CONTAINER && mock.proto->SubClass == ITEM_SUBCLASS_CONTAINER;
        mock.places.resize(bag->GetBagSize());
        for (uint32 j = 0; j < bag->GetBagSize(); ++j)
            fill(mock.places[j], bag->GetItemByPos(uint8(j)));
    };

    for (uint8 i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
        fill(keyring[i - KEYRING_SLOT_START], GetItemByPos(INVENTORY_SLOT_BAG_0, i));
    for (uint8 i = CURRENCYTOKEN_SLOT_START; i < CURRENCYTOKEN_SLOT_END; ++i)
        fill(currency[i - CURRENCYTOKEN_SLOT_START], GetItemByPos(INVENTORY_SLOT_BAG_0, i));
    for (uint8 inv = 0; inv < MW_CARRIED_INVENTORY_COUNT; ++inv)
    {
        MockInventory& mock = inventories[inv];
        MWCarriedInventory const& held = m_mwInventories[inv];
        if (!held.loaded)
            continue;
        mock.present = true;
        if (inv == m_mwSelectedInventory)
        {
            for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
            {
                fill(mock.backpack[i - INVENTORY_SLOT_ITEM_START], GetItemByPos(INVENTORY_SLOT_BAG_0, i));
                mock.backpack[i - INVENTORY_SLOT_ITEM_START].blocked = _IsSelectedStockPlaceReserved(INVENTORY_SLOT_BAG_0, i);     // chunk 9.3
            }
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
            {
                fillBag(mock.bags[n], GetBagByPos(uint8(INVENTORY_SLOT_BAG_START + n)));
                for (uint32 j = 0; j < mock.bags[n].places.size(); ++j)
                    mock.bags[n].places[j].blocked = _IsSelectedStockPlaceReserved(uint8(INVENTORY_SLOT_BAG_START + n), uint8(j));     // chunk 9.3
            }
            continue;
        }
        if (!held.holder)
        {
            mock.present = false;
            continue;
        }
        for (uint8 j = 0; j < MW_CARRIED_HOLDER_SIZE; ++j)
        {
            fill(mock.backpack[j], j < held.holder->GetBagSize() ? held.holder->GetItemByPos(j) : nullptr);
            mock.backpack[j].blocked = j >= held.holder->GetBagSize() || IsCarriedPlaceReserved(inv, 0, uint8(INVENTORY_SLOT_ITEM_START + j));
        }
        for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES; ++n)
        {
            fillBag(mock.bags[n], held.heldBags[n]);
            if (held.heldBags[n])
                for (uint32 j = 0; j < mock.bags[n].places.size(); ++j)
                    mock.bags[n].places[j].blocked = IsCarriedPlaceReserved(inv, held.heldBags[n]->GetGUID().GetCounter(), uint8(j));
        }
    }

    std::map<uint32, uint32> entryCounts;
    for (int k = 0; k < count; ++k)
    {
        Item* item = items[k];
        if (!item)
            continue;

        LOG_DEBUG("entities.player.items", "STORAGE: CanStoreItems {}. item = {}, count = {}", k + 1, item->GetEntry(), item->GetCount());
        ItemTemplate const* pProto = item->GetTemplate();
        if (!pProto)
            return EQUIP_ERR_ITEM_NOT_FOUND;
        if (item->GetGUID() == GetLootGUID())
            return EQUIP_ERR_ALREADY_LOOTED;
        if (item->IsBindedNotWith(this))
            return EQUIP_ERR_DONT_OWN_THAT_ITEM;

        // Every copy of the entry in this trade together, as the stores will hold them
        uint32& entryCount = entryCounts[item->GetEntry()];
        entryCount += item->GetCount();
        InventoryResult res = CanTakeMoreSimilarItems(item->GetEntry(), entryCount, item, nullptr, itemLimitedByLimitCategory);
        if (res != EQUIP_ERR_OK)
            return res;

        uint32 remaining = item->GetCount();
        uint32 const maxStack = pProto->GetMaxStackSize();
        bool const stackable = pProto->Stackable != 1;
        auto merge = [&](MockPlace& place)
        {
            if (remaining == 0 || place.blocked || !place.item || place.count >= maxStack || place.item->CanBeMergedPartlyWith(pProto, item) != EQUIP_ERR_OK)
                return;
            uint32 const added = std::min(remaining, maxStack - place.count);
            place.count += added;
            remaining -= added;
        };
        auto putFree = [&](MockPlace& place)
        {
            if (remaining == 0 || place.blocked || place.item)
                return;
            uint32 const put = std::min(remaining, maxStack);
            place.item = item;
            place.count = put;
            remaining -= put;
        };
        // A bag's places, for a merge or a free place, in plain bags or in special ones (CanStoreItem_InBag's non_specialized)
        auto inBags = [&](MockInventory& mock, bool doMerge, bool plain)
        {
            for (MockBag& bag : mock.bags)
            {
                if (remaining == 0)
                    return;
                if (!bag.proto || bag.plain != plain || !ItemCanGoIntoBag(pProto, bag.proto))
                    continue;
                for (MockPlace& place : bag.places)
                    doMerge ? merge(place) : putFree(place);
            }
        };
        // One inventory's search (Player::_CanStoreItemInInventory's order): its stacks, its special bags, its backpack, its plain bags
        auto inInventory = [&](MockInventory& mock, bool withKeyringFree)
        {
            if (!mock.present)
                return;
            if (stackable)
            {
                for (MockPlace& place : mock.backpack)
                    merge(place);
                if (pProto->BagFamily)
                    inBags(mock, true, false);
                inBags(mock, true, true);
            }
            if (pProto->BagFamily)
            {
                // CanStoreItem's own order for the selected inventory: the keyring or the currency places before its special bags
                if (withKeyringFree)
                {
                    if (pProto->BagFamily & BAG_FAMILY_MASK_KEYS)
                    {
                        uint32 const keyringSize = GetMaxKeyringSize();
                        for (uint32 t = 0; t < keyringSize && t < uint32(KEYRING_SLOT_END - KEYRING_SLOT_START); ++t)
                            putFree(keyring[t]);
                    }
                    else if (pProto->IsCurrencyToken())
                        for (MockPlace& place : currency)
                            putFree(place);
                }
                inBags(mock, false, false);
            }
            for (MockPlace& place : mock.backpack)
                putFree(place);
            inBags(mock, false, true);
        };

        // The keyring and the currency places' stacks (the character's)
        if (stackable)
        {
            for (MockPlace& place : keyring)
                merge(place);
            for (MockPlace& place : currency)
                merge(place);
        }
        // The selected inventory, if it may hold the item; else only the keyring or the currency places' free places
        if (_MaySelectedInventoryHold(pProto))
            inInventory(inventories[m_mwSelectedInventory], true);
        else if (pProto->BagFamily & BAG_FAMILY_MASK_KEYS)
        {
            uint32 const keyringSize = GetMaxKeyringSize();
            for (uint32 t = 0; t < keyringSize && t < uint32(KEYRING_SLOT_END - KEYRING_SLOT_START); ++t)
                putFree(keyring[t]);
        }
        else if (pProto->BagFamily && pProto->IsCurrencyToken())
            for (MockPlace& place : currency)
                putFree(place);
        // The overflow order (section 6.1 step 3)
        uint8 const overflow = remaining ? _GetCarriedOverflowMask(pProto) : 0;
        for (uint8 inv = 0; inv < MW_CARRIED_INVENTORY_COUNT && remaining; ++inv)
            if (overflow & (1u << inv))
                inInventory(inventories[inv], false);

        // if no free slot found for all pieces of the item, then return an error
        if (remaining)
            return EQUIP_ERR_BAG_FULL;
    }

    return EQUIP_ERR_OK;
}

//////////////////////////////////////////////////////////////////////////
InventoryResult Player::CanEquipNewItem(uint8 slot, uint16& dest, uint32 item, bool swap) const
{
    dest = 0;
    Item* pItem = Item::CreateItem(item, 1, this);
    if (pItem)
    {
        InventoryResult result = CanEquipItem(slot, dest, pItem, swap);
        // Random-property items queue themselves on creation (SetItemRandomProperties
        // -> SetState(ITEM_CHANGED, owner)); the probe must leave the update queue
        // before deletion or the queue keeps a pointer to freed memory.
        pItem->RemoveFromUpdateQueueOf(const_cast<Player*>(this));
        delete pItem;
        return result;
    }

    return EQUIP_ERR_ITEM_NOT_FOUND;
}

InventoryResult Player::CanEquipItem(uint8 slot, uint16& dest, Item* pItem, bool swap, bool not_loading) const
{
    dest = 0;
    _ClearClassRefusalText();                               // R8a-2 (W2): only this attempt's class refusal is kept for the sender
    if (pItem)
    {
        LOG_DEBUG("entities.player.items", "STORAGE: CanEquipItem slot = {}, item = {}, count = {}", slot, pItem->GetEntry(), pItem->GetCount());
        ItemTemplate const* pProto = pItem->GetTemplate();
        if (pProto)
        {
            // item used
            if (pItem->m_lootGenerated)
                return EQUIP_ERR_ALREADY_LOOTED;

            if (pItem->IsBindedNotWith(this))
                return EQUIP_ERR_DONT_OWN_THAT_ITEM;

            // check count of items (skip for auto move for same player from bank)
            InventoryResult res = CanTakeMoreSimilarItems(pItem);
            if (res != EQUIP_ERR_OK)
                return res;

            // check this only in game
            if (not_loading)
            {
                // May be here should be more stronger checks; STUNNED checked
                // ROOT, CONFUSED, DISTRACTED, FLEEING this needs to be checked.
                if (HasUnitState(UNIT_STATE_STUNNED))
                    return EQUIP_ERR_YOU_ARE_STUNNED;

                // do not allow equipping gear except weapons, offhands, projectiles, relics in
                // - combat
                // - in-progress arenas
                if (!pProto->CanChangeEquipStateInCombat())
                {
                    if (IsInCombat())
                        return EQUIP_ERR_NOT_IN_COMBAT;

                    if (Battleground* bg = GetBattleground())
                        if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
                            return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
                }

                if (IsInCombat() && (pProto->Class == ITEM_CLASS_WEAPON || pProto->InventoryType == INVTYPE_RELIC))
                {
                    uint32 cooldownSpell = IsClass(CLASS_ROGUE, CLASS_CONTEXT_WEAPON_SWAP) ? 6123 : 6119;
                    uint32 startRecoveryTime = sSpellMgr->GetSpellInfo(cooldownSpell)->StartRecoveryTime;
                    if (m_weaponChangeTimer != 0 && m_weaponChangeTimer != startRecoveryTime)
                        return EQUIP_ERR_CANT_DO_RIGHT_NOW;         // maybe exist better err
                }

                if (IsNonMeleeSpellCast(false))
                    return EQUIP_ERR_CANT_DO_RIGHT_NOW;
            }

            ScalingStatDistributionEntry const* ssd = pProto->ScalingStatDistribution ? sScalingStatDistributionStore.LookupEntry(pProto->ScalingStatDistribution) : 0;
            // check allowed level (extend range to upper values if MaxLevel more or equal max player level, this let GM set high level with 1...max range items)
            if (ssd && ssd->MaxLevel < DEFAULT_MAX_LEVEL && ssd->MaxLevel < GetLevel())
                return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

            uint8 eslot = FindEquipSlot(pProto, slot, swap);
            if (eslot == NULL_SLOT)
                return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

            // MW-DEV R8a-1 (W3, Lane RO need 3): the module hook runs here, after FindEquipSlot, so it gets the resolved slot (0-18 a stock slot, 19-22 a
            // bag holder) and dest as it will be (high byte INVENTORY_SLOT_BAG_0, 255; a class place's is 87-89); before, it ran first and a right-click or
            // auto-equip gave it NULL_SLOT.  A local copy of dest: the hook cannot change the answer's address.  The stock checks above (looted, bind,
            // unique, stun, combat, weapon timer, casting, scaling level, no slot) now answer before the module; one call per attempt as before
            uint16 hookDest = uint16((INVENTORY_SLOT_BAG_0 << 8) | eslot);
            if (!sScriptMgr->OnPlayerCanEquipItem(const_cast<Player*>(this), eslot, hookDest, pItem, swap, not_loading))
            {
                // R8a-2 (W2 site c): the item's world is asked for the code, told the class the slot's choice names when it is of that world (else 0);
                // the hook sent its own line.  The clamp keeps CANT_DO_RIGHT_NOW (SpellEffects' contract, GetEquipRefusalResult)
                uint16 hookClassId = 0;
                if (eslot < EQUIPMENT_SLOT_END)
                    if (uint8 const choice = GetEquipmentChoice(eslot); choice != MW_EQUIP_CHOICE_NONE && choice <= MAX_MW_CLASS_SLOTS
                        && m_mwClassSet.slots[choice - 1].cls.world == pProto->World)
                        hookClassId = m_mwClassSet.slots[choice - 1].cls.id;
                return GetEquipRefusalResult(pProto->World, hookClassId, MW_EQUIP_REFUSED_EQUIP_HOOK, std::string(), EQUIP_ERR_CANT_DO_RIGHT_NOW);
            }

            // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 5.2, D305): a stock bag place is the selected inventory's,
            // and a class inventory's bag place takes only a bag of its class's world (the Shared inventory's and the borrowed slots' any the bag's world
            // allows at the character's map: Lane Core C4 step A; before it, any)
            if (eslot >= INVENTORY_SLOT_BAG_START && eslot < INVENTORY_SLOT_BAG_END && !_MaySelectedInventoryHold(pProto))
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
            // Chunk 9.3: nor a stock bag place of the selected class inventory that holds a row the loader left (a reserved place)
            if (eslot >= INVENTORY_SLOT_BAG_START && eslot < INVENTORY_SLOT_BAG_END && _IsSelectedStockPlaceReserved(INVENTORY_SLOT_BAG_0, eslot))
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;
            // Chunk W2a (W2.6, research 19 D586): the bag's world may keep it out of the selected inventory's bag places (MayCarriedBagPlaceHold).  Only
            // in play (not_loading and in the world: never at character creation, fix batch SW5), never while the slots are borrowed; no line here
            // (CanEquipItem is probed by autoequip and searches: design check S4 b)
            if (eslot >= INVENTORY_SLOT_BAG_START && eslot < INVENTORY_SLOT_BAG_END && not_loading && IsInWorld() && !AreCarriedSlotsBorrowed() &&
                !_MayCarriedBagPlaceHold(pProto, m_mwSelectedInventory, nullptr))
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

            // Xinef: dont allow to equip items on disarmed slot
            if (!CanUseAttackType(GetAttackBySlot(eslot)))
                return EQUIP_ERR_NOT_WHILE_DISARMED;

            res = CanUseItem(pItem, not_loading);
            if (res != EQUIP_ERR_OK)
                return res;

            // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 4.1): an item going into stock slot g is judged by its OWNER,
            // the class the choice of g names (its world, its group, its world's rule and, outside a load, the item's level against that class's
            // effective level).  Into an empty stock slot, or a group with no choice, the first class that may wear it becomes the chosen one when it
            // is equipped (D142, the owner's Y11; Player::_OnStockSlotEquipped).  Anything else is refused here: putting an item into the slot of a
            // class that is not the chosen one is the player's hand of chunk 8.3.  A bag slot and an item of a world with no class handler are judged
            // as before
            if (eslot < EQUIPMENT_SLOT_END && IsItemJudgedByClass(pProto))
            {
                bool const atLoad = !not_loading || _equipLevelCheckSuspended;
                uint8 const choice = GetEquipmentChoice(eslot);
                // R8a-2 (W2b, T809): the first class-rule refusal whose code is the world's own (CanClassWearItem's handlerCode), of the chosen class or
                // of the search below, and its raw text.  Only that code passes; every other refusal becomes YOU_CAN_NEVER_USE as on trunk
                InventoryResult handlerRefusal = EQUIP_ERR_OK;
                std::string handlerReason;
                bool handlerCode = false;
                std::string handlerText;
                InventoryResult ownerResult = choice == MW_EQUIP_CHOICE_NONE ? EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM
                    : CanClassWearItem(uint8(choice - 1), pProto, atLoad, eslot, nullptr, &handlerCode, &handlerText);
                if (handlerCode)
                {
                    handlerRefusal = ownerResult;
                    handlerReason = handlerText;
                }
                if (ownerResult != EQUIP_ERR_OK && (choice == MW_EQUIP_CHOICE_NONE || !GetItemByPos(INVENTORY_SLOT_BAG_0, eslot)))
                    for (uint8 classSlot = 0; classSlot < MAX_MW_CLASS_SLOTS && ownerResult != EQUIP_ERR_OK; ++classSlot)
                    {
                        // Not a class that already holds an item for this group in its container: it would have two for one place (E2), and the
                        // next switch's park would fail on it (the same test as Player::_OnStockSlotEquipped; at a load the containers are empty)
                        InventoryResult const classResult = CanClassWearItem(classSlot, pProto, atLoad, eslot, nullptr, &handlerCode, &handlerText);
                        if (classResult == EQUIP_ERR_OK && !GetClassContainerItem(classSlot, eslot))
                            ownerResult = EQUIP_ERR_OK;
                        else if (handlerCode && handlerRefusal == EQUIP_ERR_OK)
                        {
                            handlerRefusal = classResult;
                            handlerReason = handlerText;
                        }
                    }
                if (ownerResult != EQUIP_ERR_OK)
                {
                    if (ownerResult == EQUIP_ERR_CANT_EQUIP_LEVEL_I)
                        return ownerResult;
                    if (handlerRefusal != EQUIP_ERR_OK)
                    {
                        // Kept for the sender (SendEquipError prints it; never on a load, which sends nothing to a player in the world)
                        if (not_loading)
                            _KeepClassRefusalText(handlerRefusal, handlerReason, pProto->World);
                        return handlerRefusal;
                    }
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                }
            }

            // MergedWorlds (MW-DEV R8a-6, W7, A1): covered groups (MWClassWorldHandler::GetCoveredGroupMask), invariant C1: no worn stock item in a group
            // another worn stock item covers, whichever class owns either, any item of any world (only the ACTIVE items are judged: Q3).  The two-hander's
            // precedent: (i) a covered slot takes nothing, as the off hand under a two-hander (also at a load: the item is held and placed, as such an
            // off hand is); (ii) a covering item needs every item it covers to come off (CanUnequipItem) and to have a place (its class's container, or
            // the bags for those with none: Player::_AutoUnequipCoveredIfNeed puts them there), refused at a load as the two-hander is.  The worn item
            // the new one replaces (swap) covers nothing any more.  No covering handler: this one test
            if (eslot < EQUIPMENT_SLOT_END && sMWClassMgr->HasCoveredGroups())
            {
                // A conflict met at a login's load is a migration error (play never leaves one); at a class switch's reload it is a normal event
                bool const atLogin = !not_loading && GetSession() && GetSession()->PlayerLoading() && !IsProfileSwapReloading();
                // R8a-6 review: what _LoadInventory does with the refused item (an item no class judges goes to the item error mail, as on stock)
                char const* loginFate = IsItemJudgedByClass(pProto) ? "it is held for placement (_LoadClassEquipment)" : "no class judges it, so it goes to the item error mail";
                if (_GetActiveCoveredGroups(eslot) & (1u << eslot))
                {
                    uint16 coveredClassId = 0;
                    if (uint8 const choice = GetEquipmentChoice(eslot); choice != MW_EQUIP_CHOICE_NONE && choice <= MAX_MW_CLASS_SLOTS
                        && m_mwClassSet.slots[choice - 1].cls.world == pProto->World)
                        coveredClassId = m_mwClassSet.slots[choice - 1].cls.id;
                    if (atLogin)
                        LOG_ERROR("server.mwclass", "Player::CanEquipItem: player {} ({}): migration error: item {} (entry {}) in stock slot {} is under a worn item that covers that group; {}",
                            GetName(), GetGUID().GetCounter(), pItem->GetGUID().GetCounter(), pItem->GetEntry(), uint32(eslot), loginFate);
                    else if (!not_loading)
                        LOG_INFO("server.mwclass", "Player::CanEquipItem: player {} ({}): item {} (entry {}) is refused at a load in stock slot {}: another worn item covers that group",
                            GetName(), GetGUID().GetCounter(), pItem->GetGUID().GetCounter(), pItem->GetEntry(), uint32(eslot));
                    return GetEquipRefusalResult(pProto->World, coveredClassId, MW_EQUIP_REFUSED_COVERED, std::string(), EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT);
                }
                if (uint32 const covers = GetCoveredGroupMaskOfItem(pProto))
                {
                    Item* noHome[EQUIPMENT_SLOT_END + 1];               // R8a-6 review: + 1, the two-hander's off hand below
                    int noHomeCount = 0;
                    for (uint8 g = EQUIPMENT_SLOT_START; g < EQUIPMENT_SLOT_END; ++g)
                    {
                        Item* coveredItem = (covers & (1u << g)) ? m_items[g] : nullptr;
                        if (!coveredItem || coveredItem == pItem)
                            continue;
                        if (!not_loading)
                        {
                            if (atLogin)
                                LOG_ERROR("server.mwclass", "Player::CanEquipItem: player {} ({}): migration error: item {} (entry {}) in stock slot {} covers group {}, which item {} (entry {}) is worn in; {}",
                                    GetName(), GetGUID().GetCounter(), pItem->GetGUID().GetCounter(), pItem->GetEntry(), uint32(eslot), uint32(g),
                                    coveredItem->GetGUID().GetCounter(), coveredItem->GetEntry(), loginFate);
                            else
                                LOG_INFO("server.mwclass", "Player::CanEquipItem: player {} ({}): item {} (entry {}) is refused at a load in stock slot {}: it covers group {}, which item {} (entry {}) is worn in",
                                    GetName(), GetGUID().GetCounter(), pItem->GetGUID().GetCounter(), pItem->GetEntry(), uint32(eslot), uint32(g),
                                    coveredItem->GetGUID().GetCounter(), coveredItem->GetEntry());
                            return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_INVENTORY_FULL;
                        }
                        if (CanUnequipItem(uint16(INVENTORY_SLOT_BAG_0) << 8 | g, false) != EQUIP_ERR_OK)
                            return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_INVENTORY_FULL;
                        if (!_CanStockItemGoHome(g))
                            noHome[noHomeCount++] = coveredItem;
                    }
                    // R8a-6 review: a two-hander in the main hand that also covers groups takes the off hand off too (the two-hander's check below, which
                    // books its own place): with a covered item that needs the bags as well, both are booked together here, so one free place is not
                    // counted twice.  The conditions are the two-hander check's own
                    if (noHomeCount > 0 && eslot == EQUIPMENT_SLOT_MAINHAND && pProto->InventoryType == INVTYPE_2HWEAPON && (!CanTitanGrip() ||
                        pProto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || pProto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF || pProto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE))
                        if (Item* offItem = m_items[EQUIPMENT_SLOT_OFFHAND]; offItem && offItem != pItem && (covers & (1u << EQUIPMENT_SLOT_OFFHAND)) == 0
                            && !_CanStockItemGoHome(EQUIPMENT_SLOT_OFFHAND))
                            noHome[noHomeCount++] = offItem;
                    // Several at once: CanStoreItems books the places together (one CanStoreItem each would count one free place for all of them)
                    ItemPosCountVec coveredDest;
                    if ((noHomeCount == 1 && CanStoreItem(NULL_BAG, NULL_SLOT, coveredDest, noHome[0], false) != EQUIP_ERR_OK) ||
                        (noHomeCount > 1 && CanStoreItems(noHome, noHomeCount, nullptr) != EQUIP_ERR_OK))
                        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_INVENTORY_FULL;
                }
            }

            if (!swap && GetItemByPos(INVENTORY_SLOT_BAG_0, eslot))
                return EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE;

            // if we are swapping 2 equipped items, CanEquipUniqueItem check
            // should ignore the item we are trying to swap, and not the
            // destination item. CanEquipUniqueItem should ignore destination
            // item only when we are swapping weapon from bag
            uint8 ignore = uint8(NULL_SLOT);
            switch (eslot)
            {
                case EQUIPMENT_SLOT_MAINHAND:
                    ignore = EQUIPMENT_SLOT_OFFHAND;
                    break;
                case EQUIPMENT_SLOT_OFFHAND:
                    ignore = EQUIPMENT_SLOT_MAINHAND;
                    break;
                case EQUIPMENT_SLOT_FINGER1:
                    ignore = EQUIPMENT_SLOT_FINGER2;
                    break;
                case EQUIPMENT_SLOT_FINGER2:
                    ignore = EQUIPMENT_SLOT_FINGER1;
                    break;
                case EQUIPMENT_SLOT_TRINKET1:
                    ignore = EQUIPMENT_SLOT_TRINKET2;
                    break;
                case EQUIPMENT_SLOT_TRINKET2:
                    ignore = EQUIPMENT_SLOT_TRINKET1;
                    break;
            }

            if (ignore == uint8(NULL_SLOT) || pItem != GetItemByPos(INVENTORY_SLOT_BAG_0, ignore))
                ignore = eslot;

            InventoryResult res2 = CanEquipUniqueItem(pItem, swap ? ignore : uint8(NULL_SLOT));
            if (res2 != EQUIP_ERR_OK)
                return res2;

            // check unique-equipped special item classes
            if (pProto->Class == ITEM_CLASS_QUIVER)
                for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
                    if (Item* pBag = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                        if (pBag != pItem)
                            if (ItemTemplate const* pBagProto = pBag->GetTemplate())
                                if (pBagProto->Class == pProto->Class && (!swap || pBag->GetSlot() != eslot))
                                    return (pBagProto->SubClass == ITEM_SUBCLASS_AMMO_POUCH)
                                           ? EQUIP_ERR_CAN_EQUIP_ONLY1_AMMOPOUCH
                                           : EQUIP_ERR_CAN_EQUIP_ONLY1_QUIVER;

            uint32 type = pProto->InventoryType;

            if (eslot == EQUIPMENT_SLOT_OFFHAND)
            {
                // Do not allow polearm to be equipped in the offhand (rare case for the only 1h polearm 41750)
                // xinef: same for fishing poles
                if (type == INVTYPE_WEAPON && (pProto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || pProto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE))
                    return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

                else if (type == INVTYPE_WEAPON || type == INVTYPE_WEAPONOFFHAND)
                {
                    // MergedWorlds (MW-DEV R8a-4, W5): Dual Wield or a module (also at load: _LoadInventory asks here)
                    if (!CanHoldOffHandWeapon(pProto))
                        return EQUIP_ERR_CANT_DUAL_WIELD;
                }
                else if (type == INVTYPE_2HWEAPON)
                {
                    if (!CanDualWield() || !CanTitanGrip())
                        return EQUIP_ERR_CANT_DUAL_WIELD;
                }

                // Do not allow offhand with main hand polearm, staff or fishing pole
                // MergedWorlds (MW-DEV4 S8, Lane RO; Lane Core review): unless a module lets this main hand hold an off hand (IsMainHandSubclassTwoHanded)
                if (Item* mhWeapon = GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND))
                    if (ItemTemplate const* mhWeaponProto = mhWeapon->GetTemplate())
                        if (IsMainHandSubclassTwoHanded(mhWeaponProto))
                            return EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED;

                if (IsTwoHandUsed())
                    return EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED;
            }

            // equip two-hand weapon case (with possible unequip 2 items)
            if (type == INVTYPE_2HWEAPON)
            {
                if (eslot == EQUIPMENT_SLOT_OFFHAND)
                {
                    if (!CanTitanGrip())
                        return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;
                }
                else if (eslot != EQUIPMENT_SLOT_MAINHAND)
                    return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

                if (!CanTitanGrip() || (pProto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || pProto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF || pProto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE))
                {
                    // offhand item must can be stored in inventory for offhand item and it also must be unequipped
                    // MergedWorlds equipment per class (stage 8 chunk 8.3, research 12 section 4.6): an off hand item with a class to go back to goes
                    // to that class's container (Player::AutoUnequipOffhandIfNeed), so it needs no room in the bags
                    Item* offItem = GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
                    ItemPosCountVec off_dest;
                    if (offItem && (!not_loading ||
                                    CanUnequipItem(uint16(INVENTORY_SLOT_BAG_0) << 8 | EQUIPMENT_SLOT_OFFHAND, false) != EQUIP_ERR_OK ||
                                    (!_CanStockItemGoHome(EQUIPMENT_SLOT_OFFHAND) && CanStoreItem(NULL_BAG, NULL_SLOT, off_dest, offItem, false) != EQUIP_ERR_OK)))
                        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_INVENTORY_FULL;
                }
            }
            dest = ((INVENTORY_SLOT_BAG_0 << 8) | eslot);
            return EQUIP_ERR_OK;
        }
    }

    return !swap ? EQUIP_ERR_ITEM_NOT_FOUND : EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
}

InventoryResult Player::CanUnequipItem(uint16 pos, bool swap) const
{
    if (!sScriptMgr->OnPlayerCanUnequipItem(const_cast<Player*>(this), pos, swap))
    {
        // R8a-2 (W2 site e): the world of the item at pos is asked for the code, told the class the slot's choice names when it is of that world
        // (else 0); the hook sent its own line.  The clamp keeps CANT_DO_RIGHT_NOW (GetEquipRefusalResult)
        Item* hookItem = GetItemByPos(pos);
        ItemTemplate const* hookProto = hookItem ? hookItem->GetTemplate() : nullptr;
        if (!hookProto)
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        uint16 hookClassId = 0;
        if ((pos >> 8) == INVENTORY_SLOT_BAG_0 && (pos & 255) < EQUIPMENT_SLOT_END)
            if (uint8 const choice = GetEquipmentChoice(uint8(pos & 255)); choice != MW_EQUIP_CHOICE_NONE && choice <= MAX_MW_CLASS_SLOTS
                && m_mwClassSet.slots[choice - 1].cls.world == hookProto->World)
                hookClassId = m_mwClassSet.slots[choice - 1].cls.id;
        return GetEquipRefusalResult(hookProto->World, hookClassId, MW_EQUIP_REFUSED_UNEQUIP_HOOK, std::string(), EQUIP_ERR_CANT_DO_RIGHT_NOW);
    }

    // Applied only to equipped items and bank bags
    if (!IsEquipmentPos(pos) && !IsBagPos(pos))
        return EQUIP_ERR_OK;

    Item* pItem = GetItemByPos(pos);

    // Applied only to existed equipped item
    if (!pItem)
        return EQUIP_ERR_OK;

    LOG_DEBUG("entities.player.items", "STORAGE: CanUnequipItem slot = {}, item = {}, count = {}", pos, pItem->GetEntry(), pItem->GetCount());

    ItemTemplate const* pProto = pItem->GetTemplate();
    if (!pProto)
        return EQUIP_ERR_ITEM_NOT_FOUND;

    // item used
    if (pItem->m_lootGenerated)
        return EQUIP_ERR_ALREADY_LOOTED;

    // do not allow unequipping gear except weapons, offhands, projectiles, relics in
    // - combat
    // - in-progress arenas
    if (!pProto->CanChangeEquipStateInCombat())
    {
        if (IsInCombat())
            return EQUIP_ERR_NOT_IN_COMBAT;

        if (Battleground* bg = GetBattleground())
            if (bg->isArena() && bg->GetStatus() == STATUS_IN_PROGRESS)
                return EQUIP_ERR_NOT_DURING_ARENA_MATCH;
    }

    // Xinef: dont allow to unequip items on disarmed slot
    if (!CanUseAttackType(GetAttackBySlot(pItem->GetSlot())))
        return EQUIP_ERR_NOT_WHILE_DISARMED;

    if (!swap && pItem->IsNotEmptyBag())
        return EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS;

    return EQUIP_ERR_OK;
}

InventoryResult Player::CanBankItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, Item* pItem, bool swap, bool not_loading, bool isBagExchange) const
{
    // MergedWorlds world equipment: never a bank destination
    if (IsWorldContainerAddress(bag))
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

    // MergedWorlds account bank: an account bank destination has its own rules
    if (bag != NULL_BAG && IsAccountBankPos(bag, slot))
        return CanAccountBankItem(bag, slot, dest, pItem, swap);

    if (!pItem)
        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_ITEM_NOT_FOUND;

    uint32 count = pItem->GetCount();

    LOG_DEBUG("entities.player.items", "STORAGE: CanBankItem bag = {}, slot = {}, item = {}, count = {}", bag, slot, pItem->GetEntry(), pItem->GetCount());
    ItemTemplate const* pProto = pItem->GetTemplate();
    if (!pProto)
        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_ITEM_NOT_FOUND;

    // Xinef: Removed next loot generated check
    if (pItem->GetGUID() == GetLootGUID())
        return EQUIP_ERR_ALREADY_LOOTED;

    if (pItem->IsBindedNotWith(this))
        return EQUIP_ERR_DONT_OWN_THAT_ITEM;

    // Currency tokens are not supposed to be swapped out of their hidden bag
    uint8 pItemslot = pItem->GetSlot();
    if (pItemslot >= CURRENCYTOKEN_SLOT_START && pItemslot < CURRENCYTOKEN_SLOT_END)
    {
        LOG_ERROR("entities.player", "Possible hacking attempt: Player {} [{}] tried to move token [{}, entry: {}] out of the currency bag!",
                  GetName(), GetGUID().ToString(), pItem->GetGUID().ToString(), pProto->ItemId);
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
    }

    // MergedWorlds world bank: a module can keep an item out of the bank (not at login, when what's in it stays)
    if (not_loading)
    {
        InventoryResult tabResult = CanPlaceItemInBankTab(pItem, WORLD_BANK_ACCOUNT, isBagExchange);
        if (tabResult != EQUIP_ERR_OK)
            return tabResult;
    }

    // check count of items (skip for auto move for same player from bank)
    InventoryResult res = CanTakeMoreSimilarItems(pItem);
    if (res != EQUIP_ERR_OK)
        return res;

    // in specific slot
    if (bag != NULL_BAG && slot != NULL_SLOT)
    {
        if (slot >= BANK_SLOT_BAG_START && slot < BANK_SLOT_BAG_END)
        {
            if (!pItem->IsBag())
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

            if (slot - BANK_SLOT_BAG_START >= GetBankBagSlotCount())
                return EQUIP_ERR_MUST_PURCHASE_THAT_BAG_SLOT;

            res = CanUseItem(pItem, not_loading);
            if (res != EQUIP_ERR_OK)
                return res;
        }

        res = CanStoreItem_InSpecificSlot(bag, slot, dest, pProto, count, swap, pItem);
        if (res != EQUIP_ERR_OK)
            return res;

        if (count == 0)
            return EQUIP_ERR_OK;
    }

    // not specific slot or have space for partly store only in specific slot

    // in specific bag
    if (bag != NULL_BAG)
    {
        if (pItem->IsNotEmptyBag())
            return EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG;

        // search stack in bag for merge to
        if (pProto->Stackable != 1)
        {
            if (bag == INVENTORY_SLOT_BAG_0)
            {
                res = CanStoreItem_InInventorySlots(BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, dest, pProto, count, true, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                    return res;

                if (count == 0)
                    return EQUIP_ERR_OK;
            }
            else
            {
                res = CanStoreItem_InBag(bag, dest, pProto, count, true, false, pItem, NULL_BAG, slot);
                if (res != EQUIP_ERR_OK)
                    res = CanStoreItem_InBag(bag, dest, pProto, count, true, true, pItem, NULL_BAG, slot);

                if (res != EQUIP_ERR_OK)
                    return res;

                if (count == 0)
                    return EQUIP_ERR_OK;
            }
        }

        // search free slot in bag
        if (bag == INVENTORY_SLOT_BAG_0)
        {
            res = CanStoreItem_InInventorySlots(BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, dest, pProto, count, false, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                return res;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
        else
        {
            res = CanStoreItem_InBag(bag, dest, pProto, count, false, false, pItem, NULL_BAG, slot);
            if (res != EQUIP_ERR_OK)
                res = CanStoreItem_InBag(bag, dest, pProto, count, false, true, pItem, NULL_BAG, slot);

            if (res != EQUIP_ERR_OK)
                return res;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }

    // not specific bag or have space for partly store only in specific bag

    // search stack for merge to
    if (pProto->Stackable != 1)
    {
        // in slots
        res = CanStoreItem_InInventorySlots(BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, dest, pProto, count, true, pItem, bag, slot);
        if (res != EQUIP_ERR_OK)
            return res;

        if (count == 0)
            return EQUIP_ERR_OK;

        // in special bags
        if (pProto->BagFamily)
        {
            for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
            {
                res = CanStoreItem_InBag(i, dest, pProto, count, true, false, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                    continue;

                if (count == 0)
                    return EQUIP_ERR_OK;
            }
        }

        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, true, true, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }

    // search free place in special bag
    if (pProto->BagFamily)
    {
        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, false, false, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }

    // search free space
    res = CanStoreItem_InInventorySlots(BANK_SLOT_ITEM_START, BANK_SLOT_ITEM_END, dest, pProto, count, false, pItem, bag, slot);
    if (res != EQUIP_ERR_OK)
        return res;

    if (count == 0)
        return EQUIP_ERR_OK;

    for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
    {
        res = CanStoreItem_InBag(i, dest, pProto, count, false, true, pItem, bag, slot);
        if (res != EQUIP_ERR_OK)
            continue;

        if (count == 0)
            return EQUIP_ERR_OK;
    }
    return EQUIP_ERR_BANK_FULL;
}

InventoryResult Player::CanTakeAccountBankBagContents(Item const* pItem, uint32* offendingEntry) const
{
    if (offendingEntry)
        *offendingEntry = 0;

    Bag const* pBag = pItem ? pItem->ToBag() : nullptr;
    if (!pBag)
        return EQUIP_ERR_OK;

    // add up each entry first, the bag itself may hold several copies of a unique item
    std::map<uint32, uint32> countsByEntry;
    for (uint32 i = 0; i < pBag->GetBagSize(); ++i)
        if (Item const* pBagItem = pBag->GetItemByPos(i))
            countsByEntry[pBagItem->GetEntry()] += pBagItem->GetCount();

    // and each "have" limit category, different entries may share one
    std::map<uint32, uint32> countsByLimitCategory;
    for (std::map<uint32, uint32>::const_iterator itr = countsByEntry.begin(); itr != countsByEntry.end(); ++itr)
    {
        InventoryResult res = CanTakeMoreSimilarItems(itr->first, itr->second);
        if (res != EQUIP_ERR_OK)
        {
            if (offendingEntry)
                *offendingEntry = itr->first;
            return res;
        }

        if (ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(itr->first))
            if (pProto->ItemLimitCategory)
                countsByLimitCategory[pProto->ItemLimitCategory] += itr->second;
    }

    for (std::map<uint32, uint32>::const_iterator itr = countsByLimitCategory.begin(); itr != countsByLimitCategory.end(); ++itr)
    {
        ItemLimitCategoryEntry const* limitEntry = sItemLimitCategoryStore.LookupEntry(itr->first);
        if (limitEntry && limitEntry->mode == ITEM_LIMIT_CATEGORY_MODE_HAVE && GetItemCountWithLimitCategory(itr->first) + itr->second > uint32(limitEntry->maxCount))
        {
            // any entry of the category names it in the client's message
            if (offendingEntry)
            {
                for (std::map<uint32, uint32>::const_iterator entryItr = countsByEntry.begin(); entryItr != countsByEntry.end(); ++entryItr)
                {
                    ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(entryItr->first);
                    if (pProto && pProto->ItemLimitCategory == itr->first)
                    {
                        *offendingEntry = entryItr->first;
                        break;
                    }
                }
            }
            return EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED;
        }
    }

    return EQUIP_ERR_OK;
}

void Player::MarkBagContentsChanged(Item* pItem)
{
    if (Bag* pBag = pItem->ToBag())
        for (uint32 i = 0; i < pBag->GetBagSize(); ++i)
            if (Item* bagItem = pBag->GetItemByPos(i))
                bagItem->SetState(ITEM_CHANGED, this);
}

InventoryResult Player::CanPlaceItemInBankTab(Item const* pItem, uint8 world, bool isBagContentKept, bool isBagSlot) const
{
    if (!pItem)
        return EQUIP_ERR_ITEM_NOT_FOUND;

    // The core knows no game, so only the world's module can accept an item for a world's tab.  A bag slot there takes a general bag of any game
    // instead, and a module can only refuse that, as on the Account tab.  What the bag holds is the tab's, below
    InventoryResult result = EQUIP_ERR_OK;
    uint8 moduleWorld = world;
    if (world != WORLD_BANK_ACCOUNT)
    {
        if (isBagSlot)
        {
            ItemTemplate const* pProto = pItem->GetTemplate();
            if (!pProto || pProto->Class != ITEM_CLASS_CONTAINER || pProto->SubClass != ITEM_SUBCLASS_CONTAINER)
                return EQUIP_ERR_WORLD_BANK_BAG_NOT_ALLOWED;
            moduleWorld = WORLD_BANK_ACCOUNT;
        }
        else
        {
            result = EQUIP_ERR_WORLD_BANK_ITEM_NOT_ALLOWED;
            if (pItem->IsBag())
                return result;
        }
    }

    sScriptMgr->OnPlayerCanBankItem(const_cast<Player*>(this), pItem, moduleWorld, result);
    if (result != EQUIP_ERR_OK)
        return result;

    // A bag carries what it holds, but for a bag exchange's full bag, which leaves it where it is
    if (Bag const* pBag = !isBagContentKept ? pItem->ToBag() : nullptr)
    {
        for (uint32 i = 0; i < pBag->GetBagSize(); ++i)
        {
            if (Item const* pBagItem = pBag->GetItemByPos(i))
            {
                InventoryResult res = CanPlaceItemInBankTab(pBagItem, world);
                if (res != EQUIP_ERR_OK)
                    return res;
            }
        }
    }

    return EQUIP_ERR_OK;
}

InventoryResult Player::CanPlaceItemInAccountBank(Item const* pItem) const
{
    if (!pItem)
        return EQUIP_ERR_ITEM_NOT_FOUND;

    ItemTemplate const* pProto = pItem->GetTemplate();
    if (!pProto || pItem->IsAccountBankVault())
        return EQUIP_ERR_ITEM_NOT_FOUND;

    // Other characters on the account can take it, so nothing bound to this character (account bound items are fine)
    if ((pItem->IsSoulBound() && !pItem->IsBoundAccountWide()) || pItem->IsBoundByTempEnchant() || (pItem->IsBoundByEnchant() && !pItem->IsBoundAccountWide()))
        return EQUIP_ERR_ACCOUNT_BANK_BOUND_ITEM;

    // Loot release and the trade window find their item by guid among this character's items, which leaves out the account bank,
    // so an item (or bag content) being looted or offered in a trade must stay put
    if (pItem->m_lootGenerated || pItem->GetGUID() == GetLootGUID())
        return EQUIP_ERR_ALREADY_LOOTED;

    if (pItem->IsInTrade() || (GetTradeData() && GetTradeData()->GetTradeSlotForItem(pItem->GetGUID()) != TRADE_SLOT_INVALID))
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;

    // Refund data, the conjured lifetime, item durations (counted by the online / offline time of whoever holds it), gift wraps
    // (kept with the wrapping character) and map / zone limits all follow the character, not the account
    if (pItem->IsRefundable() || pItem->IsBOPTradable() || pItem->IsWrapped() || pProto->HasFlag(ITEM_FLAG_CONJURED) || pProto->Duration
        || pItem->GetUInt32Value(ITEM_FIELD_DURATION) || pProto->Map || pProto->Area)
        return EQUIP_ERR_ACCOUNT_BANK_ITEM_NOT_ALLOWED;

    // A bag carries what it holds
    if (Bag const* pBag = pItem->ToBag())
    {
        for (uint32 i = 0; i < pBag->GetBagSize(); ++i)
        {
            if (Item const* pBagItem = pBag->GetItemByPos(i))
            {
                InventoryResult res = CanPlaceItemInAccountBank(pBagItem);
                if (res != EQUIP_ERR_OK)
                    return res;
            }
        }
    }

    return EQUIP_ERR_OK;
}

InventoryResult Player::CanAccountBankItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, Item* pItem, bool swap, uint8 world) const
{
    if (!pItem)
        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_ITEM_NOT_FOUND;

    uint32 count = pItem->GetCount();

    LOG_DEBUG("entities.player.items", "STORAGE: CanAccountBankItem bag = {}, slot = {}, item = {}, count = {}", bag, slot, pItem->GetEntry(), pItem->GetCount());
    ItemTemplate const* pProto = pItem->GetTemplate();
    if (!pProto)
        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_ITEM_NOT_FOUND;

    // Nothing to put it in until the account bank has loaded
    if (!m_accountBankLoaded)
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;

    // MergedWorlds world bank: a position says which tab it is: a vault is its tab's, and the bag slots and what's in them are the page's that's in
    // them.  A world that's off has no tab, whatever a client sends
    if (bag != NULL_BAG)
        world = IsAccountBankVaultSlot(bag) ? GetVaultSlotWorld(bag) : m_bankBagPage;
    if (world != WORLD_BANK_ACCOUNT && !IsWorldBankEnabled(world))
        return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

    if (pItem->IsBindedNotWith(this))
        return EQUIP_ERR_DONT_OWN_THAT_ITEM;

    // Currency tokens are not supposed to be swapped out of their hidden bag
    uint8 pItemslot = pItem->GetSlot();
    if (pItem->GetBagSlot() == INVENTORY_SLOT_BAG_0 && pItemslot >= CURRENCYTOKEN_SLOT_START && pItemslot < CURRENCYTOKEN_SLOT_END)
    {
        LOG_ERROR("entities.player", "Possible hacking attempt: Player {} [{}] tried to move token [{}, entry: {}] out of the currency bag!",
                  GetName(), GetGUID().ToString(), pItem->GetGUID().ToString(), pProto->ItemId);
        return EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
    }

    // The modules first, so a world's tab turns an item away for what the tab holds, not for an account bank rule
    InventoryResult res = CanPlaceItemInBankTab(pItem, world, false, bag == INVENTORY_SLOT_BAG_0 && slot >= ACCOUNT_BANK_BAG_SLOT_START && slot < ACCOUNT_BANK_BAG_SLOT_END);
    if (res != EQUIP_ERR_OK)
        return res;

    res = CanPlaceItemInAccountBank(pItem);
    if (res != EQUIP_ERR_OK)
        return res;

    // No unique / limit category check: the account bank may hold any number of copies, and it never counts towards them

    // in specific slot
    if (bag != NULL_BAG && slot != NULL_SLOT)
    {
        if (bag == INVENTORY_SLOT_BAG_0)
        {
            // only the account bank bag slots are flat slots (IsAccountBankPos checked by the caller)
            if (slot < ACCOUNT_BANK_BAG_SLOT_START || slot >= ACCOUNT_BANK_BAG_SLOT_END)
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

            if (!pItem->IsBag())
                return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

            if (slot - ACCOUNT_BANK_BAG_SLOT_START >= GetAccountBankBagSlotCount(world))
                return EQUIP_ERR_MUST_PURCHASE_THAT_BAG_SLOT;

            res = CanUseItem(pItem, true);
            if (res != EQUIP_ERR_OK)
                return res;
        }

        res = CanStoreItem_InSpecificSlot(bag, slot, dest, pProto, count, swap, pItem);
        if (res != EQUIP_ERR_OK)
            return res;

        if (count == 0)
            return EQUIP_ERR_OK;
    }

    // not specific slot or have space for partly store only in specific slot

    // in specific bag (a vault means its tab's item slots, so all of that tab's vaults are searched)
    if (bag != NULL_BAG && bag != INVENTORY_SLOT_BAG_0)
    {
        if (pItem->IsNotEmptyBag())
            return EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG;

        bool isVault = IsAccountBankVaultSlot(bag);
        uint8 firstBag = isVault ? GetWorldVaultSlotStart(world) : bag;
        uint8 endBag = isVault ? GetWorldVaultSlotEnd(world) : uint8(bag + 1);

        // search stack in bag for merge to
        if (pProto->Stackable != 1)
        {
            for (uint8 i = firstBag; i < endBag; ++i)
            {
                res = CanStoreItem_InBag(i, dest, pProto, count, true, false, pItem, NULL_BAG, i == bag ? slot : uint8(NULL_SLOT));
                if (res != EQUIP_ERR_OK)
                    res = CanStoreItem_InBag(i, dest, pProto, count, true, true, pItem, NULL_BAG, i == bag ? slot : uint8(NULL_SLOT));

                if (res != EQUIP_ERR_OK && !isVault)
                    return res;

                if (count == 0)
                    return EQUIP_ERR_OK;
            }
        }

        // search free slot in bag
        for (uint8 i = firstBag; i < endBag; ++i)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, false, false, pItem, NULL_BAG, i == bag ? slot : uint8(NULL_SLOT));
            if (res != EQUIP_ERR_OK)
                res = CanStoreItem_InBag(i, dest, pProto, count, false, true, pItem, NULL_BAG, i == bag ? slot : uint8(NULL_SLOT));

            if (res != EQUIP_ERR_OK && !isVault)
                return res;

            if (count == 0)
                return EQUIP_ERR_OK;
        }

        return EQUIP_ERR_BANK_FULL;
    }

    // not specific bag: the item slots first, then the account bank bags (special bags before plain ones), like CanBankItem.
    // The bag slots hold the bags of `world`'s tab: HandleAutoBankItemOpcode sees to that
    if (pItem->IsNotEmptyBag())
        return EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG;

    uint8 firstVault = GetWorldVaultSlotStart(world);
    uint8 endVault = GetWorldVaultSlotEnd(world);

    // search stack for merge to
    if (pProto->Stackable != 1)
    {
        for (uint8 i = firstVault; i < endVault; i++)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, true, true, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
                return EQUIP_ERR_OK;
        }

        if (pProto->BagFamily)
        {
            for (uint8 i = ACCOUNT_BANK_BAG_SLOT_START; i < ACCOUNT_BANK_BAG_SLOT_END; i++)
            {
                res = CanStoreItem_InBag(i, dest, pProto, count, true, false, pItem, bag, slot);
                if (res != EQUIP_ERR_OK)
                    continue;

                if (count == 0)
                    return EQUIP_ERR_OK;
            }
        }

        for (uint8 i = ACCOUNT_BANK_BAG_SLOT_START; i < ACCOUNT_BANK_BAG_SLOT_END; i++)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, true, true, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }

    // search free place in special bag
    if (pProto->BagFamily)
    {
        for (uint8 i = ACCOUNT_BANK_BAG_SLOT_START; i < ACCOUNT_BANK_BAG_SLOT_END; i++)
        {
            res = CanStoreItem_InBag(i, dest, pProto, count, false, false, pItem, bag, slot);
            if (res != EQUIP_ERR_OK)
                continue;

            if (count == 0)
                return EQUIP_ERR_OK;
        }
    }

    // search free space
    for (uint8 i = firstVault; i < endVault; i++)
    {
        res = CanStoreItem_InBag(i, dest, pProto, count, false, true, pItem, bag, slot);
        if (res != EQUIP_ERR_OK)
            continue;

        if (count == 0)
            return EQUIP_ERR_OK;
    }

    for (uint8 i = ACCOUNT_BANK_BAG_SLOT_START; i < ACCOUNT_BANK_BAG_SLOT_END; i++)
    {
        res = CanStoreItem_InBag(i, dest, pProto, count, false, true, pItem, bag, slot);
        if (res != EQUIP_ERR_OK)
            continue;

        if (count == 0)
            return EQUIP_ERR_OK;
    }

    return EQUIP_ERR_BANK_FULL;
}

InventoryResult Player::CanUseItem(Item* pItem, bool not_loading) const
{
    if (pItem)
    {
        LOG_DEBUG("entities.player.items", "STORAGE: CanUseItem item = {}", pItem->GetEntry());

        if (!IsAlive() && not_loading)
        {
            // An item whose use spell may be cast dead is usable dead (MergedWorlds: City of Heroes' resurrection inspirations)
            bool isUsableWhileDead = false;
            if (ItemTemplate const* deadProto = pItem->GetTemplate())
                for (uint8 spellIndex = 0; spellIndex < MAX_ITEM_PROTO_SPELLS; ++spellIndex)
                    if (deadProto->Spells[spellIndex].SpellTrigger == ITEM_SPELLTRIGGER_ON_USE && deadProto->Spells[spellIndex].SpellId > 0)
                        if (SpellInfo const* deadSpellInfo = sSpellMgr->GetSpellInfo(deadProto->Spells[spellIndex].SpellId))
                            isUsableWhileDead |= deadSpellInfo->HasAttribute(SPELL_ATTR0_ALLOW_CAST_WHILE_DEAD);
            if (isUsableWhileDead == false)
                return EQUIP_ERR_YOU_ARE_DEAD;
        }

        //if (isStunned())
        //    return EQUIP_ERR_YOU_ARE_STUNNED;

        ItemTemplate const* pProto = pItem->GetTemplate();
        if (pProto)
        {
            if (pItem->IsBindedNotWith(this))
                return EQUIP_ERR_DONT_OWN_THAT_ITEM;

            InventoryResult res = CanUseItem(pProto);
            if (res != EQUIP_ERR_OK)
                return res;

            // MergedWorlds (MW-DEV R8a-7, T872): an item judged by class (its world has a class rule, IsItemJudgedByClass) was judged by that
            // rule in CanUseItem(proto) above, so the stock class/subclass proficiency (weapon skill, armor class) is not asked again: an RO dagger
            // (2/15) for a Swordman with no WoW Daggers skill.  A WoW item (world Azeroth) keeps the stock test: Azeroth has a handler too, so it is
            // also judged by class, but its rule (MWAzerothClassHandler::ClassMayWearItem) leaves the character's proficiency to this test
            if (pItem->GetSkill() != 0 && (pProto->World == MW_WORLD_AZEROTH || !IsItemJudgedByClass(pProto)))
            {
                bool allowEquip = false;
                uint32 itemSkill = pItem->GetSkill();
                // Armor that is binded to account can "morph" from plate to mail, etc. if skill is not learned yet.
                if (pProto->Quality == ITEM_QUALITY_HEIRLOOM && pProto->Class == ITEM_CLASS_ARMOR && !HasSkill(itemSkill))
                {
                    /// @todo: when you right-click already equipped item it throws EQUIP_ERR_NO_REQUIRED_PROFICIENCY.

                    // In fact it's a visual bug, everything works properly... I need sniffs of operations with
                    // binded to account items from off server.

                    if (IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_ARMOR_CLASS) || IsClass(CLASS_WARRIOR, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
                    {
                        allowEquip = (itemSkill == SKILL_PLATE_MAIL);
                    }
                    else if (IsClass(CLASS_HUNTER, CLASS_CONTEXT_EQUIP_ARMOR_CLASS) || IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
                    {
                        allowEquip = (itemSkill == SKILL_MAIL);
                    }
                }
                if (!allowEquip && GetSkillValue(itemSkill) == 0)
                    return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;
            }

            if (pProto->RequiredReputationFaction && uint32(GetReputationRank(pProto->RequiredReputationFaction)) < pProto->RequiredReputationRank)
                return EQUIP_ERR_CANT_EQUIP_REPUTATION;

            return EQUIP_ERR_OK;
        }
    }
    return EQUIP_ERR_ITEM_NOT_FOUND;
}

InventoryResult Player::CanUseItem(ItemTemplate const* proto) const
{
    // Used by group, function NeedBeforeGreed, to know if a prototype can be used by a player

    if (!proto)
    {
        return EQUIP_ERR_ITEM_NOT_FOUND;
    }

    if (proto->HasFlag2(ITEM_FLAG2_FACTION_HORDE) && GetTeamId(true) != TEAM_HORDE)
    {
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }

    if (proto->HasFlag2(ITEM_FLAG2_FACTION_ALLIANCE) && GetTeamId(true) != TEAM_ALLIANCE)
    {
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }

    // MergedWorlds stage 5 (chunk 5.2, D57): any active WoW class may use a class-restricted item (HasWowClassIn: the class byte's bit alone with
    // one WoW class; a mask naming every playable class passes)
    if (!HasWowClassIn(proto->AllowableClass) || (proto->AllowableRace & getRaceMask()) == 0)
    {
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }

    // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 4.1, ask 8): an item worn in a class's slot (one whose inventory type
    // maps to a group) is usable when some active class may wear it: of the item's world, with a group it fits, by its world's rule.  So a character
    // with no class of an item's world cannot use it (the owner's Y1).  The level stays the character's test below; the class's own level is asked
    // where the slot is known (CanEquipItem).  Bags, ammunition and an item of a world with no class handler are judged as before
    if (IsItemJudgedByClass(proto))
    {
        bool anyClass = false;
        for (uint8 classSlot = 0; classSlot < MAX_MW_CLASS_SLOTS && !anyClass; ++classSlot)
            anyClass = CanClassWearItem(classSlot, proto, true) == EQUIP_ERR_OK;
        if (!anyClass)
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
    }

    if (proto->InventoryType == INVTYPE_RELIC)
    {
        switch (proto->SubClass)
        {
            case ITEM_SUBCLASS_ARMOR_LIBRAM:
                if (!IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_RELIC))
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                break;
            case ITEM_SUBCLASS_ARMOR_IDOL:
                if (!IsClass(CLASS_DRUID, CLASS_CONTEXT_EQUIP_RELIC))
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                break;
            case ITEM_SUBCLASS_ARMOR_TOTEM:
                if (!IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_RELIC))
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                break;
            case ITEM_SUBCLASS_ARMOR_MISC:
                if (!IsClass(CLASS_WARLOCK, CLASS_CONTEXT_EQUIP_RELIC))
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                break;
            case ITEM_SUBCLASS_ARMOR_SIGIL:
                if (!IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_EQUIP_RELIC))
                    return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
                break;
            default:
                break;
        }
    }

    if (proto->RequiredSkill != 0)
    {
        if (GetSkillValue(proto->RequiredSkill) == 0)
        {
            return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;
        }
        else if (GetSkillValue(proto->RequiredSkill) < proto->RequiredSkillRank)
        {
            return EQUIP_ERR_CANT_EQUIP_SKILL;
        }
    }

    if (proto->RequiredSpell != 0 && !HasSpell(proto->RequiredSpell))
    {
        return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;
    }

    // MergedWorlds class switch: not while a class combination's own gear goes back on (IsEquipLevelCheckSuspended)
    if (GetLevel() < proto->RequiredLevel && !_equipLevelCheckSuspended)
    {
        return EQUIP_ERR_CANT_EQUIP_LEVEL_I;
    }

    // If World Event is not active, prevent using event dependant items
    if (proto->HolidayId && !IsHolidayActive((HolidayIds)proto->HolidayId))
    {
        return EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }

    InventoryResult result = EQUIP_ERR_OK;

    if (!sScriptMgr->OnPlayerCanUseItem(const_cast<Player*>(this), proto, result))
    {
        return result;
    }

    return EQUIP_ERR_OK;
}

InventoryResult Player::CanRollForItemInLFG(ItemTemplate const* proto, WorldObject const* lootedObject) const
{
    if (!GetGroup() || !GetGroup()->isLFGGroup(true))
        return EQUIP_ERR_OK;    // not in LFG group

    // check if looted object is inside the lfg dungeon
    Map const* map = lootedObject->GetMap();
    if (!sLFGMgr->inLfgDungeonMap(GetGroup()->GetGUID(), map->GetId(), map->GetDifficulty()))
        return EQUIP_ERR_OK;

    if (!proto)
        return EQUIP_ERR_ITEM_NOT_FOUND;
    // Used by group, function NeedBeforeGreed, to know if a prototype can be used by a player

    const static uint32 item_weapon_skills[MAX_ITEM_SUBCLASS_WEAPON] =
    {
        SKILL_AXES,     SKILL_2H_AXES,  SKILL_BOWS,          SKILL_GUNS,        SKILL_MACES,
        SKILL_2H_MACES, SKILL_POLEARMS, SKILL_SWORDS,        SKILL_2H_SWORDS,   0,
        SKILL_STAVES,   0,              0,                   SKILL_FIST_WEAPONS,0,
        SKILL_DAGGERS,  SKILL_THROWN,   SKILL_ASSASSINATION, SKILL_CROSSBOWS,   SKILL_WANDS,
        SKILL_FISHING
    }; //Copy from function Item::GetSkill()

    // Anyone can roll need on this item
    if (proto->HasFlag2(ITEM_FLAG2_EVERYONE_CAN_ROLL_NEED))
        return EQUIP_ERR_OK;

    // MergedWorlds stage 5 (chunk 5.2, D57): a need roll as any active WoW class (the class byte's bit alone with one WoW class)
    if (!HasWowClassIn(proto->AllowableClass) || (proto->AllowableRace & getRaceMask()) == 0)
        return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;

    if (proto->RequiredSpell != 0 && !HasSpell(proto->RequiredSpell))
        return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;

    if (proto->RequiredSkill != 0)
    {
        if (!GetSkillValue(proto->RequiredSkill))
            return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;
        else if (GetSkillValue(proto->RequiredSkill) < proto->RequiredSkillRank)
            return EQUIP_ERR_CANT_EQUIP_SKILL;
    }

    if (proto->Class == ITEM_CLASS_WEAPON && GetSkillValue(item_weapon_skills[proto->SubClass]) == 0)
        return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;

    if (proto->Class == ITEM_CLASS_ARMOR)
    {
        // Check for shields
        if (proto->SubClass == ITEM_SUBCLASS_ARMOR_SHIELD && !(
            IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_SHIELDS)
            || IsClass(CLASS_WARRIOR, CLASS_CONTEXT_EQUIP_SHIELDS)
            || IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_SHIELDS)))
        {
            return EQUIP_ERR_NO_REQUIRED_PROFICIENCY;
        }

        // Check for librams.
        if (proto->SubClass == ITEM_SUBCLASS_ARMOR_LIBRAM && !IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_RELIC))
        {
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        }

        // CHeck for idols.
        if (proto->SubClass == ITEM_SUBCLASS_ARMOR_IDOL && !IsClass(CLASS_DRUID, CLASS_CONTEXT_EQUIP_RELIC))
        {
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        }

        // Check for totems.
        if (proto->SubClass == ITEM_SUBCLASS_ARMOR_TOTEM && !IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_RELIC))
        {
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        }

        // Check for sigils.
        if (proto->SubClass == ITEM_SUBCLASS_ARMOR_SIGIL && !IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_EQUIP_RELIC))
        {
            return EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM;
        }
    }

    if (proto->Class == ITEM_CLASS_ARMOR && proto->SubClass > ITEM_SUBCLASS_ARMOR_MISC && proto->SubClass < ITEM_SUBCLASS_ARMOR_BUCKLER &&
        proto->InventoryType != INVTYPE_CLOAK)
    {
        uint32 subclassToCompare = ITEM_SUBCLASS_ARMOR_CLOTH;
        if (IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_EQUIP_ARMOR_CLASS) || IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
        {
            subclassToCompare = ITEM_SUBCLASS_ARMOR_PLATE;
        }
        else if (IsClass(CLASS_WARRIOR, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
        {
            if ((proto->HasStat(ITEM_MOD_SPELL_POWER) || proto->HasSpellPowerStat()))
            {
                return EQUIP_ERR_CANT_DO_RIGHT_NOW;
            }
            subclassToCompare = ITEM_SUBCLASS_ARMOR_PLATE;
        }
        else if (IsClass(CLASS_HUNTER, CLASS_CONTEXT_EQUIP_ARMOR_CLASS) || IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
        {
            subclassToCompare = ITEM_SUBCLASS_ARMOR_MAIL;
        }
        else if (IsClass(CLASS_DRUID, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
        {
            subclassToCompare = ITEM_SUBCLASS_ARMOR_LEATHER;
        }
        else if (IsClass(CLASS_ROGUE, CLASS_CONTEXT_EQUIP_ARMOR_CLASS))
        {
            if (proto->HasStat(ITEM_MOD_SPELL_POWER) || proto->HasSpellPowerStat())
            {
                return EQUIP_ERR_CANT_DO_RIGHT_NOW;
            }
            subclassToCompare = ITEM_SUBCLASS_ARMOR_LEATHER;
        }

        if (proto->SubClass > subclassToCompare)
        {
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        }
        else if (sWorld->getIntConfig(CONFIG_LOOT_NEED_BEFORE_GREED_ILVL_RESTRICTION) && proto->ItemLevel > sWorld->getIntConfig(CONFIG_LOOT_NEED_BEFORE_GREED_ILVL_RESTRICTION))
        {
            if (proto->SubClass < subclassToCompare)
            {
                return EQUIP_ERR_CANT_DO_RIGHT_NOW;
            }
        }
    }

    return EQUIP_ERR_OK;
}

InventoryResult Player::CanUseAmmo(uint32 item) const
{
    LOG_DEBUG("entities.player.items", "STORAGE: CanUseAmmo item = {}", item);
    if (!IsAlive())
        return EQUIP_ERR_YOU_ARE_DEAD;
    //if (isStunned())
    //    return EQUIP_ERR_YOU_ARE_STUNNED;
    ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(item);
    if (pProto)
    {
        if (pProto->InventoryType != INVTYPE_AMMO)
            return EQUIP_ERR_ONLY_AMMO_CAN_GO_HERE;

        // MW-DEV R8a-5 (W6, T824): an opted-in world's ammunition is equipment group 21's, never PLAYER_AMMO_ID's (SetAmmo, the start gear,
        // scripts).  CMSG_SET_AMMO places it by the class rules before it gets here (WorldSession::HandleSetAmmoOpcode)
        if (IsClassAmmunition(pProto))
            return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

        InventoryResult res = CanUseItem(pProto);
        if (res != EQUIP_ERR_OK)
            return res;

        /*if (GetReputationMgr().GetReputation() < pProto->RequiredReputation)
        return EQUIP_ERR_CANT_EQUIP_REPUTATION;
        */

        // Requires No Ammo
        if (HasAura(46699))
            return EQUIP_ERR_BAG_FULL6;

        return EQUIP_ERR_OK;
    }
    return EQUIP_ERR_ITEM_NOT_FOUND;
}

void Player::SetAmmo(uint32 item)
{
    if (!item)
        return;

    // already set
    if (GetUInt32Value(PLAYER_AMMO_ID) == item)
        return;

    // check ammo
    InventoryResult msg = CanUseAmmo(item);
    if (msg != EQUIP_ERR_OK)
    {
        SendEquipError(msg, nullptr, nullptr, item);
        return;
    }

    SetUInt32Value(PLAYER_AMMO_ID, item);

    _ApplyAmmoBonuses();
}

void Player::RemoveAmmo()
{
    SetUInt32Value(PLAYER_AMMO_ID, 0);

    m_ammoDPS = 0.0f;

    if (CanModifyStats())
        UpdateDamagePhysical(RANGED_ATTACK);
}

Item* Player::StoreNewItem(ItemPosCountVec const& dest, uint32 item, bool update, int32 randomPropertyId, bool refund)
{
    AllowedLooterSet allowedLooters;
    return StoreNewItem(dest, item, update, randomPropertyId, allowedLooters, refund);
}

// Return stored item (if stored to stack, it can diff. from pItem). And pItem ca be deleted in this case.
Item* Player::StoreNewItem(ItemPosCountVec const& dest, uint32 item, bool update, int32 randomPropertyId, AllowedLooterSet& allowedLooters, bool refund)
{
    uint32 count = 0;
    for (ItemPosCountVec::const_iterator itr = dest.begin(); itr != dest.end(); ++itr)
        count += itr->count;

    Item* pItem = Item::CreateItem(item, count, this, false, randomPropertyId);
    if (pItem)
    {
        // pussywizard: obtaining blue or better items saves to db
        if (ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(item))
            if (pProto->Quality >= ITEM_QUALITY_RARE)
                AdditionalSavingAddMask(ADDITIONAL_SAVING_INVENTORY_AND_GOLD);

        ItemAddedQuestCheck(item, count);

        if (!refund)
        { // Don't update counter criteria for refunded items (primarily currencies)
            UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_RECEIVE_EPIC_ITEM, item, count);
            UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_OWN_ITEM, item, count);
        }

        // MW-DEV 66c (D801): the store binds first and the loot-trade flag comes after, so the binding's learn is judged when this scope ends (a
        // loot-tradeable item then waits for its window to end)
        {
            MWBoundLearnHold boundLearnHold(this);
            pItem = StoreItem(dest, pItem, update);

            if (allowedLooters.size() > 1 && pItem->GetTemplate()->GetMaxStackSize() == 1 && pItem->IsSoulBound() && sWorld->getBoolConfig(CONFIG_SET_BOP_ITEM_TRADEABLE))
            {
                pItem->SetSoulboundTradeable(allowedLooters);
                pItem->SetUInt32Value(ITEM_FIELD_CREATE_PLAYED_TIME, GetTotalPlayedTime());
                AddTradeableItem(pItem);

                // save data
                std::ostringstream ss;
                AllowedLooterSet::const_iterator itr = allowedLooters.begin();
                ss << (*itr).GetCounter();
                for (++itr; itr != allowedLooters.end(); ++itr)
                    ss << ' ' << (*itr).GetCounter();

                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_ITEM_BOP_TRADE);
                stmt->SetData(0, pItem->GetGUID().GetCounter());
                stmt->SetData(1, ss.str());
                CharacterDatabase.Execute(stmt);
            }
        }

        sScriptMgr->OnPlayerStoreNewItem(this, pItem, count);
    }
    return pItem;
}

Item* Player::StoreItem(ItemPosCountVec const& dest, Item* pItem, bool update)
{
    if (!pItem)
        return nullptr;

    // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 6.3): what of this store lands in an inventory that is not the
    // selected one (a holder or held bag address), counted before the store (a merge retires the source item); one line per target inventory after it.
    // Not for a move between inventories or a load (m_mwCarriedStoreQuiet)
    uint32 carriedCounts[MW_CARRIED_INVENTORY_COUNT] = {};
    bool toHeld = false;
    ItemTemplate const* carriedProto = nullptr;
    if (!m_mwCarriedStoreQuiet)
    {
        for (ItemPosCount const& part : dest)
        {
            uint8 inventory = 0;
            int8 bagPlace = -1;
            if (GetCarriedAddressInfo(uint8(part.pos >> 8), inventory, bagPlace) && inventory != m_mwSelectedInventory)
            {
                carriedCounts[inventory] += part.count;
                toHeld = true;
            }
        }
        if (toHeld)
            carriedProto = pItem->GetTemplate();
    }

    Item* lastItem = pItem;
    for (ItemPosCountVec::const_iterator itr = dest.begin(); itr != dest.end();)
    {
        uint16 pos = itr->pos;
        uint32 count = itr->count;

        ++itr;

        if (itr == dest.end())
        {
            lastItem = _StoreItem(pos, pItem, count, false, update);
            break;
        }

        lastItem = _StoreItem(pos, pItem, count, true, update);
    }

    if (toHeld && lastItem)
        _SendCarriedOverflowLines(carriedProto, carriedCounts);

    return lastItem;
}

// Return stored item (if stored to stack, it can diff. from pItem). And pItem ca be deleted in this case.
Item* Player::_StoreItem(uint16 pos, Item* pItem, uint32 count, bool clone, bool update)
{
    if (!pItem)
        return nullptr;

    uint8 bag = pos >> 8;
    uint8 slot = pos & 255;

    LOG_DEBUG("entities.player.items", "STORAGE: StoreItem bag = {}, slot = {}, item = {}, count = {}, {}", bag, slot, pItem->GetEntry(), count, pItem->GetGUID().ToString());

    // MergedWorlds world equipment: a world address with no container must never fall through to m_items below (stage 9: nor a carried
    // inventory's holder or held bag address)
    if ((IsWorldContainerAddress(bag) || IsCarriedHolderAddress(bag)) && !GetBagByPos(bag))
    {
        LOG_ERROR("entities.player.items", "Player::_StoreItem: {} has no world container at bag {} for item {}", GetName(), bag, pItem->GetGUID().ToString());
        return nullptr;
    }

    Item* pItem2 = GetItemByPos(bag, slot);

    if (!pItem2)
    {
        if (clone)
            pItem = pItem->CloneItem(count, this);
        else
            pItem->SetCount(count);

        if (!pItem)
            return nullptr;

        // MergedWorlds account bank: a bag in an account bank bag slot is not equipped by this character, so it stays unbound
        if (pItem->GetTemplate()->Bonding == BIND_WHEN_PICKED_UP ||
            pItem->GetTemplate()->Bonding == BIND_QUEST_ITEM ||
            (pItem->GetTemplate()->Bonding == BIND_WHEN_EQUIPPED && IsBagPos(pos) && !IsAccountBankPos(pos)))
            pItem->SetBinding(true);

        Bag* pBag = (bag == INVENTORY_SLOT_BAG_0) ? nullptr : GetBagByPos(bag);
        if (!pBag)
        {
            m_items[slot] = pItem;
            SetGuidValue(GetInventorySlotUpdateField(slot), pItem->GetGUID());
            pItem->SetGuidValue(ITEM_FIELD_CONTAINED, GetGUID());
            pItem->SetGuidValue(ITEM_FIELD_OWNER, GetGUID());

            pItem->SetSlot(slot);
            pItem->SetContainer(nullptr);

            // need update known currency
            if (slot >= CURRENCYTOKEN_SLOT_START && slot < CURRENCYTOKEN_SLOT_END)
                AddKnownCurrency(pItem->GetEntry());
        }
        else
        {
            pBag->StoreItem(slot, pItem, update);
            if (uint8 block = 0, world = 0; GetWorldContainerOfAddress(bag, block, world) && block == WORLD_CONTAINER_CLASS_EQUIPMENT)
                _OnWornItemPlaced(pItem, slot, int8(bag - WORLD_CONTAINER_ADDRESS_CLASS_EQUIPMENT));    // MergedWorlds T1330
        }

        if (IsInWorld() && update)
        {
            pItem->AddToWorld();
            pItem->SendUpdateToPlayer(this);
        }

        pItem->SetState(ITEM_CHANGED, this);
        if (pBag)
            pBag->SetState(ITEM_CHANGED, this);

        // MergedWorlds account bank: a bag's contents are saved to the character or the account bank by where the bag is
        MarkBagContentsChanged(pItem);

        AddEnchantmentDurations(pItem);
        AddItemDurations(pItem);
        UpdateItemObtainSpells(pItem, bag, slot);

        // MW-DEV 66c (D801): a store binds (above) or keeps an untradable item: its look is learned (judged after StoreNewItem's loot-trade flag)
        LearnBoundAppearance(pItem);

        return pItem;
    }
    else
    {
        if (pItem2->GetTemplate()->Bonding == BIND_WHEN_PICKED_UP ||
            pItem2->GetTemplate()->Bonding == BIND_QUEST_ITEM ||
            (pItem2->GetTemplate()->Bonding == BIND_WHEN_EQUIPPED && IsBagPos(pos) && !IsAccountBankPos(pos)))
            pItem2->SetBinding(true);

        pItem2->SetCount(pItem2->GetCount() + count);
        if (IsInWorld() && update)
            pItem2->SendUpdateToPlayer(this);

        if (!clone)
        {
            // delete item (it not in any slot currently)
            if (IsInWorld() && update)
            {
                pItem->RemoveFromWorld();
                pItem->DestroyForPlayer(this);
            }

            RemoveEnchantmentDurations(pItem);
            RemoveItemDurations(pItem);

            pItem->SetOwnerGUID(GetGUID());                 // prevent error at next SetState in case trade/mail/buy from vendor
            pItem->SetNotRefundable(this);
            pItem->ClearSoulboundTradeable(this);
            RemoveTradeableItem(pItem);
            pItem->SetState(ITEM_REMOVED, this);
        }

        AddEnchantmentDurations(pItem2);

        pItem2->SetState(ITEM_CHANGED, this);

        UpdateItemObtainSpells(pItem2, bag, slot);

        // MW-DEV 66c (D801): as the new-slot branch above, for the stack the store joined
        LearnBoundAppearance(pItem2);

        return pItem2;
    }
}

Item* Player::EquipNewItem(uint16 pos, uint32 item, bool update)
{
    Item* _item = Item::CreateItem(item, 1, this);
    if (!_item)
        return nullptr;

    if (!IsEquipmentPos(pos) || sScriptMgr->OnPlayerCanSaveEquipNewItem(this, _item, pos, update))
    {
        // pussywizard: obtaining blue or better items saves to db
        if (ItemTemplate const* pProto = sObjectMgr->GetItemTemplate(item))
            if (pProto->Quality >= ITEM_QUALITY_RARE)
                AdditionalSavingAddMask(ADDITIONAL_SAVING_INVENTORY_AND_GOLD);

        ItemAddedQuestCheck(item, 1);
        UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_RECEIVE_EPIC_ITEM, item, 1);
    }

    return EquipItem(pos, _item, update);
}

Item* Player::EquipItem(uint16 pos, Item* pItem, bool update)
{
    AddEnchantmentDurations(pItem);
    AddItemDurations(pItem);

    uint8 bag = pos >> 8;
    uint8 slot = pos & 255;

    Item* pItem2 = GetItemByPos(bag, slot);

    if (!pItem2)
    {
        VisualizeItem(slot, pItem);

        // MergedWorlds equipment per class (stage 8 chunk 8.1): the group's choice follows the item when the chosen class may not wear it (D142, Y11)
        if (bag == INVENTORY_SLOT_BAG_0)
            _OnStockSlotEquipped(slot, pItem);

        if (IsAlive())
        {
            ItemTemplate const* pProto = pItem->GetTemplate();

            // item set bonuses applied only at equip and removed at unequip, and still active for broken items
            if (pProto && pProto->ItemSet)
                AddItemsSetItem(this, pItem);

            _ApplyItemMods(pItem, slot, true);

            if (pProto && IsInCombat() && (pProto->Class == ITEM_CLASS_WEAPON || pProto->InventoryType == INVTYPE_RELIC) && m_weaponChangeTimer == 0)
            {
                uint32 cooldownSpell = IsClass(CLASS_ROGUE, CLASS_CONTEXT_WEAPON_SWAP) ? 6123 : 6119;
                SpellInfo const* spellProto = sSpellMgr->GetSpellInfo(cooldownSpell);

                if (!spellProto)
                    LOG_ERROR("entities.player", "Weapon switch cooldown spell {} couldn't be found in Spell.dbc", cooldownSpell);
                else
                {
                    m_weaponChangeTimer = spellProto->StartRecoveryTime;

                    GetGlobalCooldownMgr().AddGlobalCooldown(spellProto, m_weaponChangeTimer);

                    WorldPacket data;
                    BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_INCLUDE_GCD, cooldownSpell, 0);
                    SendDirectMessage(&data);
                }
            }
        }

        if (IsInWorld() && update)
        {
            pItem->AddToWorld();
            pItem->SendUpdateToPlayer(this);
        }

        ApplyEquipCooldown(pItem);

        // update expertise and armor penetration - passive auras may need it

        if (slot == EQUIPMENT_SLOT_MAINHAND)
            UpdateExpertise(BASE_ATTACK);

        else if (slot == EQUIPMENT_SLOT_OFFHAND)
            UpdateExpertise(OFF_ATTACK);

        switch (slot)
        {
            case EQUIPMENT_SLOT_MAINHAND:
            case EQUIPMENT_SLOT_OFFHAND:
            case EQUIPMENT_SLOT_RANGED:
                RecalculateRating(CR_ARMOR_PENETRATION);
            default:
                break;
        }

        // MergedWorlds (MW-DEV R8a-6, W7): a covering item put on changes SMSG_MW_EQUIPMENT's covered-groups mask
        if (bag == INVENTORY_SLOT_BAG_0 && slot < EQUIPMENT_SLOT_END)
            _SendCoveredGroupsIfChanged();
    }
    else
    {
        pItem2->SetCount(pItem2->GetCount() + pItem->GetCount());
        if (IsInWorld() && update)
            pItem2->SendUpdateToPlayer(this);

        // delete item (it not in any slot currently)
        //pItem->DeleteFromDB();
        if (IsInWorld() && update)
        {
            pItem->RemoveFromWorld();
            pItem->DestroyForPlayer(this);
        }

        RemoveEnchantmentDurations(pItem);
        RemoveItemDurations(pItem);

        pItem->SetOwnerGUID(GetGUID());                     // prevent error at next SetState in case trade/mail/buy from vendor
        pItem->SetNotRefundable(this);
        pItem->ClearSoulboundTradeable(this);
        RemoveTradeableItem(pItem);
        pItem->SetState(ITEM_REMOVED, this);
        pItem2->SetState(ITEM_CHANGED, this);

        ApplyEquipCooldown(pItem2);
        sScriptMgr->OnPlayerEquip(this, pItem2, bag, slot, update);
        return pItem2;
    }

    // MergedWorlds account bank: a bag equipped from an account bank bag slot takes its contents along
    MarkBagContentsChanged(pItem);

    // only for full equip instead adding to stack
    UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_EQUIP_ITEM, pItem->GetEntry());
    UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_EQUIP_EPIC_ITEM, pItem->GetEntry(), slot);

    sScriptMgr->OnPlayerEquip(this, pItem, bag, slot, update);
    UpdateForQuestWorldObjects();
    return pItem;
}

void Player::QuickEquipItem(uint16 pos, Item* pItem)
{
    if (pItem)
    {
        AddEnchantmentDurations(pItem);
        AddItemDurations(pItem);

        uint8 slot = pos & 255;
        VisualizeItem(slot, pItem);

        if (IsInWorld())
        {
            pItem->AddToWorld();
            pItem->SendUpdateToPlayer(this);
        }

        UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_EQUIP_ITEM, pItem->GetEntry());
        UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_EQUIP_EPIC_ITEM, pItem->GetEntry(), slot);

        sScriptMgr->OnPlayerEquip(this, pItem, (pos >> 8), slot, true);
    }
}

void Player::SetVisibleItemSlot(uint8 slot, Item* pItem)
{
    // MW-DEV 66e-1 (66e design E16): the field world's look over the worn item (hidden: nothing; an applied look: it, with the worn item's enchants;
    // an armor look shows with nothing worn, a weapon look needs a worn item; else the worn item, as stock).  With no applied row this is the stock body
    uint32 entry = 0;
    uint16 permEnchant = 0;
    uint16 tempEnchant = 0;
    _GetLookEntryFor(GetLookFieldWorld(), slot, pItem, entry, permEnchant, tempEnchant);
    SetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENTRYID + (slot * 2), entry);
    SetUInt16Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + (slot * 2), 0, permEnchant);
    SetUInt16Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + (slot * 2), 1, tempEnchant);
    // PLAN-66e1 D1.2: while another world's look is in the fields, a viewer shown another world's look (Rev 2a) may need this slot though the stored
    // value did not move (an equip under an applied look)
    if (HasViewerPatchableLookFields())
        MarkLookFieldsForViewers(1u << slot);
    // MW-DEV 66i-Q1 (round 36): a worn change on a look slot owes the client's worn rows one 0x550 through the resync window (a refresh with the same
    // worn item owes nothing)
    NoteWornLookChange(slot, pItem);

    sScriptMgr->OnPlayerAfterSetVisibleItemSlot(this, slot, pItem);
}

void Player::VisualizeItem(uint8 slot, Item* pItem)
{
    if (!pItem)
        return;

    // check also  BIND_WHEN_PICKED_UP and BIND_QUEST_ITEM for .additem or .additemset case by GM (not binded at adding to inventory)
    if (pItem->GetTemplate()->Bonding == BIND_WHEN_EQUIPPED || pItem->GetTemplate()->Bonding == BIND_WHEN_PICKED_UP || pItem->GetTemplate()->Bonding == BIND_QUEST_ITEM)
        pItem->SetBinding(true);

    LOG_DEBUG("entities.player.items", "STORAGE: EquipItem slot = {}, item = {}", slot, pItem->GetEntry());

    m_items[slot] = pItem;
    SetGuidValue(GetInventorySlotUpdateField(slot), pItem->GetGUID());
    pItem->SetGuidValue(ITEM_FIELD_CONTAINED, GetGUID());
    pItem->SetGuidValue(ITEM_FIELD_OWNER, GetGUID());
    pItem->SetSlot(slot);
    pItem->SetContainer(nullptr);

    if (slot < EQUIPMENT_SLOT_END)
    {
        _OnWornItemPlaced(pItem, slot, -1);                 // MergedWorlds T1330: its mark, before any effect of it
        SetVisibleItemSlot(slot, pItem);
    }

    pItem->SetState(ITEM_CHANGED, this);

    // MW-DEV 66c (D801): equipping binds a bind-on-equip item (above): its look is learned (judged after the vendor's refund flag, under its hold)
    LearnBoundAppearance(pItem);
}

void Player::RemoveItem(uint8 bag, uint8 slot, bool update)
{
    // note: removeitem does not actually change the item
    // it only takes the item out of storage temporarily
    // note2: if removeitem is to be used for delinking
    // the item must be removed from the player's updatequeue

    Item* pItem = GetItemByPos(bag, slot);
    if (pItem)
    {
        LOG_DEBUG("entities.player.items", "STORAGE: RemoveItem bag = {}, slot = {}, item = {}", bag, slot, pItem->GetEntry());

        // MergedWorlds stage 8 chunk 8.5b: a Face or Arms item in effect in a class container has its effects taken off here, once, before it
        // leaves, whoever takes it out
        _OnClassContainerItemLeaving(pItem);

        RemoveEnchantmentDurations(pItem);
        RemoveItemDurations(pItem);
        RemoveTradeableItem(pItem);
        ApplyItemObtainSpells(pItem, false);

        if (bag == INVENTORY_SLOT_BAG_0)
        {
            if (slot < INVENTORY_SLOT_BAG_END)
            {
                ItemTemplate const* pProto = pItem->GetTemplate();
                // item set bonuses applied only at equip and removed at unequip, and still active for broken items

                if (pProto && pProto->ItemSet && !pItem->IsAsleep())    // T1330: a sleeping one counts in no set
                    RemoveItemsSetItem(this, pProto);

                _ApplyItemMods(pItem, slot, false);
            }

            m_items[slot] = nullptr;

            // remove item dependent auras and casts (only weapon and armor slots)
            if (slot < INVENTORY_SLOT_BAG_END && slot < EQUIPMENT_SLOT_END)
            {
                // remove held enchantments, update expertise
                if (slot == EQUIPMENT_SLOT_MAINHAND)
                {
                    UpdateExpertise(BASE_ATTACK);
                }
                else if (slot == EQUIPMENT_SLOT_OFFHAND)
                {
                    UpdateExpertise(OFF_ATTACK);
                }

                // update armor penetration - passive auras may need it
                switch (slot)
                {
                    case EQUIPMENT_SLOT_MAINHAND:
                    case EQUIPMENT_SLOT_OFFHAND:
                    case EQUIPMENT_SLOT_RANGED:
                        RecalculateRating(CR_ARMOR_PENETRATION);
                    default:
                        break;
                }
            }

            SetGuidValue(GetInventorySlotUpdateField(slot), ObjectGuid::Empty);

            if (slot < EQUIPMENT_SLOT_END)
            {
                SetVisibleItemSlot(slot, nullptr);
                _SendCoveredGroupsIfChanged();              // MergedWorlds (MW-DEV R8a-6, W7): a covering item taken off
            }
        }
        else if (Bag* pBag = GetBagByPos(bag))
            pBag->RemoveItem(slot, update);

        pItem->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_MW_ASLEEP);     // MergedWorlds T1330: only a worn item, or one in a class's row, sleeps
        pItem->SetGuidValue(ITEM_FIELD_CONTAINED, ObjectGuid::Empty);
        // pItem->SetGuidValue(ITEM_FIELD_OWNER, ObjectGuid::Empty); not clear owner at remove (it will be set at store). This used in mail and auction code
        pItem->SetSlot(NULL_SLOT);
        if (IsInWorld() && update)
            pItem->SendUpdateToPlayer(this);
    }
}

// Common operation need to remove item from inventory without delete in trade, auction, guild bank, mail....
void Player::MoveItemFromInventory(uint8 bag, uint8 slot, bool update)
{
    if (Item* it = GetItemByPos(bag, slot))
    {
        ItemRemovedQuestCheck(it->GetEntry(), it->GetCount());
        RemoveItem(bag, slot, update);
        UpdateTitansGrip();
        it->SetNotRefundable(this, false);
        it->RemoveFromUpdateQueueOf(this);
        if (it->IsInWorld())
        {
            it->RemoveFromWorld();
            it->DestroyForPlayer(this);
        }

        sScriptMgr->OnPlayerAfterMoveItemFromInventory(this, it, bag, slot, update);
    }
}

// Common operation need to add item from inventory without delete in trade, guild bank, mail....
Item* Player::MoveItemToInventory(ItemPosCountVec const& dest, Item* pItem, bool update, bool in_characterInventoryDB)
{
    // update quest counters
    ItemAddedQuestCheck(pItem->GetEntry(), pItem->GetCount());
    UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_RECEIVE_EPIC_ITEM, pItem->GetEntry(), pItem->GetCount());

    // store item
    Item* pLastItem = StoreItem(dest, pItem, update);

    // only set if not merged to existed stack (pItem can be deleted already but we can compare pointers any way)
    if (pLastItem == pItem)
    {
        // update owner for last item (this can be original item with wrong owner
        if (pLastItem->GetOwnerGUID() != GetGUID())
            pLastItem->SetOwnerGUID(GetGUID());

        // if this original item then it need create record in inventory
        // in case trade we already have item in other player inventory
        pLastItem->SetState(in_characterInventoryDB ? ITEM_CHANGED : ITEM_NEW, this);

        if (pLastItem->IsBOPTradable())
            AddTradeableItem(pLastItem);
    }

    sScriptMgr->OnPlayerAfterMoveItemToInventory(this, pLastItem, update);

    return pLastItem;
}

void Player::DestroyItem(uint8 bag, uint8 slot, bool update)
{
    Item* pItem = GetItemByPos(bag, slot);
    if (pItem)
    {
        LOG_DEBUG("entities.player.items", "STORAGE: DestroyItem bag = {}, slot = {}, item = {}", bag, slot, pItem->GetEntry());
        // MergedWorlds stage 8 chunk 8.5b: as RemoveItem (a timer running out, a script destroying it by its place)
        _OnClassContainerItemLeaving(pItem);
        // Also remove all contained items if the item is a bag.
        // This if () prevents item saving crashes if the condition for a bag to be empty before being destroyed was bypassed somehow.
        if (pItem->IsNotEmptyBag())
            for (uint8 i = 0; i < MAX_BAG_SIZE; ++i)
                DestroyItem(slot, i, update);

        if (pItem->IsWrapped())
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_GIFT);
            stmt->SetData(0, pItem->GetGUID().GetCounter());
            CharacterDatabase.Execute(stmt);
        }

        RemoveEnchantmentDurations(pItem);
        RemoveItemDurations(pItem);

        pItem->SetNotRefundable(this);
        pItem->ClearSoulboundTradeable(this);
        RemoveTradeableItem(pItem);

        ApplyItemObtainSpells(pItem, false);

        // MW-DEV R8a-5 review: an item at a world container address (a class's place: an Ammunition stack used up or emptied by a top-up; also a
        // timer or script destroying one there) was never in a quest count (GetItemCount does not see world containers), so its destroy changes none
        if (!IsWorldContainerAddress(bag))
            ItemRemovedQuestCheck(pItem->GetEntry(), pItem->GetCount());

        sScriptMgr->OnItemRemove(this, pItem);

        if (bag == INVENTORY_SLOT_BAG_0)
        {
            SetGuidValue(GetInventorySlotUpdateField(slot), ObjectGuid::Empty);

            // equipment and equipped bags can have applied bonuses
            if (slot < INVENTORY_SLOT_BAG_END)
            {
                ItemTemplate const* pProto = pItem->GetTemplate();

                // item set bonuses applied only at equip and removed at unequip, and still active for broken items
                if (pProto && pProto->ItemSet && !pItem->IsAsleep())    // T1330: a sleeping one counts in no set
                    RemoveItemsSetItem(this, pProto);

                _ApplyItemMods(pItem, slot, false);
            }

            if (slot < EQUIPMENT_SLOT_END)
            {
                // update expertise and armor penetration - passive auras may need it
                switch (slot)
                {
                    case EQUIPMENT_SLOT_MAINHAND:
                    case EQUIPMENT_SLOT_OFFHAND:
                    case EQUIPMENT_SLOT_RANGED:
                        RecalculateRating(CR_ARMOR_PENETRATION);
                    default:
                        break;
                }

                if (slot == EQUIPMENT_SLOT_MAINHAND)
                    UpdateExpertise(BASE_ATTACK);
                else if (slot == EQUIPMENT_SLOT_OFFHAND)
                    UpdateExpertise(OFF_ATTACK);

                // equipment visual show
                SetVisibleItemSlot(slot, nullptr);
            }

            m_items[slot] = nullptr;
            if (slot < EQUIPMENT_SLOT_END)
                _SendCoveredGroupsIfChanged();              // MergedWorlds (MW-DEV R8a-6, W7): a covering item destroyed
        }
        else if (Bag* pBag = GetBagByPos(bag))
            pBag->RemoveItem(slot, update);

        // Xinef: item is removed, remove loot from storage if any
        if (ItemTemplate const* proto = pItem->GetTemplate())
            if (proto->HasFlag(ITEM_FLAG_HAS_LOOT))
                sLootItemStorage->RemoveStoredLoot(pItem->GetGUID());

        if (IsInWorld() && update)
        {
            pItem->RemoveFromWorld();
            pItem->DestroyForPlayer(this);
        }

        //pItem->SetOwnerGUID(0);
        pItem->SetGuidValue(ITEM_FIELD_CONTAINED, ObjectGuid::Empty);
        pItem->SetSlot(NULL_SLOT);
        pItem->SetState(ITEM_REMOVED, this);
    }
}

void Player::DestroyItemCount(uint32 itemEntry, uint32 count, bool update, bool unequip_check)
{
    LOG_DEBUG("entities.player.items", "STORAGE: DestroyItemCount item = {}, count = {}", itemEntry, count);
    uint32 remcount = 0;

    // in inventory
    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (item->GetEntry() == itemEntry && !item->IsInTrade())
            {
                if (item->GetCount() + remcount <= count)
                {
                    // all items in inventory can unequipped
                    remcount += item->GetCount();
                    DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

                    if (remcount >= count)
                        return;
                }
                else
                {
                    ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                    item->SetCount(item->GetCount() - count + remcount);
                    if (IsInWorld() && update)
                        item->SendUpdateToPlayer(this);
                    item->SetState(ITEM_CHANGED, this);
                    return;
                }
            }
        }
    }

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
    {
        if (Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (item->GetEntry() == itemEntry && !item->IsInTrade())
            {
                if (item->GetCount() + remcount <= count)
                {
                    // all keys can be unequipped
                    remcount += item->GetCount();
                    DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

                    if (remcount >= count)
                        return;
                }
                else
                {
                    ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                    item->SetCount(item->GetCount() - count + remcount);
                    if (IsInWorld() && update)
                        item->SendUpdateToPlayer(this);
                    item->SetState(ITEM_CHANGED, this);
                    return;
                }
            }
        }
    }

    // in inventory bags
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
    {
        if (Bag* bag = GetBagByPos(i))
        {
            for (uint32 j = 0; j < bag->GetBagSize(); j++)
            {
                if (Item* item = bag->GetItemByPos(j))
                {
                    if (item->GetEntry() == itemEntry && !item->IsInTrade())
                    {
                        // all items in bags can be unequipped
                        if (item->GetCount() + remcount <= count)
                        {
                            remcount += item->GetCount();
                            DestroyItem(i, j, update);

                            if (remcount >= count)
                                return;
                        }
                        else
                        {
                            ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                            item->SetCount(item->GetCount() - count + remcount);
                            if (IsInWorld() && update)
                                item->SendUpdateToPlayer(this);
                            item->SetState(ITEM_CHANGED, this);
                            return;
                        }
                    }
                }
            }
        }
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D302; the owner's rule of 2026-12-04: all four count, "but
    // should pull from active first").  The loops above are the selected inventory (the stock carried slots), unchanged.  Then the inventories that are
    // not selected, in the overflow order (Shared, the Primary's, the Secondary's, the Bonus's): their backpack places and the contents of their bags
    // here, each item taken where it is (a stack that is enough is reduced in place, by its own address); their bags themselves after the worn items
    // below, as the stock bag places are.  Nothing for a character with no class inventory
    uint8 const heldMask = GetHeldCarriedInventoryMask();
    if (heldMask)
    {
        bool done = false;
        ForEachCarriedItem(heldMask, [&](Item* item, uint8) -> bool
        {
            if (item->GetEntry() != itemEntry || item->IsInTrade() || IsHeldCarriedBag(item))
                return true;
            if (item->GetCount() + remcount <= count)
            {
                remcount += item->GetCount();
                DestroyItem(item->GetBagSlot(), item->GetSlot(), update);
                done = remcount >= count;
                return !done;
            }
            ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
            item->SetCount(item->GetCount() - count + remcount);
            if (IsInWorld() && update)
                item->SendUpdateToPlayer(this);
            item->SetState(ITEM_CHANGED, this);
            done = true;
            return false;
        });
        if (done)
            return;
    }

    // in equipment and bag list
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_BAG_END; i++)
    {
        if (Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (item && item->GetEntry() == itemEntry && !item->IsInTrade())
            {
                if (item->GetCount() + remcount <= count)
                {
                    if (!unequip_check || CanUnequipItem(INVENTORY_SLOT_BAG_0 << 8 | i, false) == EQUIP_ERR_OK)
                    {
                        remcount += item->GetCount();
                        DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

                        if (remcount >= count)
                            return;
                    }
                }
                else
                {
                    ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                    item->SetCount(item->GetCount() - count + remcount);
                    if (IsInWorld() && update)
                        item->SendUpdateToPlayer(this);
                    item->SetState(ITEM_CHANGED, this);
                    return;
                }
            }
        }
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a): the bags of the inventories that are not selected, as the stock bag places just above (with
    // unequip_check only an empty one, as CanUnequipItem allows; without it, with what is in it, as DestroyItem does).  By their inventory and place,
    // never by a position (Player::_DestroyHeldCarriedBag)
    for (uint8 inventory = 0; heldMask && inventory < MW_CARRIED_INVENTORY_COUNT; ++inventory)
    {
        if (!(heldMask & (1u << inventory)))
            continue;
        for (uint8 bagPlace = 0; bagPlace < MW_CARRIED_BAG_PLACES; ++bagPlace)
        {
            Bag* bag = m_mwInventories[inventory].heldBags[bagPlace];
            if (!bag || bag->GetEntry() != itemEntry || bag->IsInTrade())
                continue;
            if (bag->GetCount() + remcount <= count)
            {
                if (!unequip_check || bag->IsEmpty())
                {
                    remcount += bag->GetCount();
                    _DestroyHeldCarriedBag(inventory, bagPlace, update);
                    if (remcount >= count)
                        return;
                }
            }
            else
            {
                ItemRemovedQuestCheck(bag->GetEntry(), count - remcount);
                bag->SetCount(bag->GetCount() - count + remcount);
                if (IsInWorld() && update)
                    bag->SendUpdateToPlayer(this);
                bag->SetState(ITEM_CHANGED, this);
                return;
            }
        }
    }

    // in bank
    for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_ITEM_END; i++)
    {
        if (Item* item = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (item->GetEntry() == itemEntry && !item->IsInTrade())
            {
                if (item->GetCount() + remcount <= count)
                {
                    remcount += item->GetCount();
                    DestroyItem(INVENTORY_SLOT_BAG_0, i, update);
                    if (remcount >= count)
                        return;
                }
                else
                {
                    ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                    item->SetCount(item->GetCount() - count + remcount);
                    if (IsInWorld() && update)
                        item->SendUpdateToPlayer(this);
                    item->SetState(ITEM_CHANGED, this);
                    return;
                }
            }
        }
    }

    // in bank bags
    for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; i++)
    {
        if (Bag* bag = GetBagByPos(i))
        {
            for (uint32 j = 0; j < bag->GetBagSize(); j++)
            {
                if (Item* item = bag->GetItemByPos(j))
                {
                    if (item->GetEntry() == itemEntry && !item->IsInTrade())
                    {
                        // all items in bags can be unequipped
                        if (item->GetCount() + remcount <= count)
                        {
                            remcount += item->GetCount();
                            DestroyItem(i, j, update);

                            if (remcount >= count)
                                return;
                        }
                        else
                        {
                            ItemRemovedQuestCheck(item->GetEntry(), count - remcount);
                            item->SetCount(item->GetCount() - count + remcount);
                            if (IsInWorld() && update)
                                item->SendUpdateToPlayer(this);
                            item->SetState(ITEM_CHANGED, this);
                            return;
                        }
                    }
                }
            }
        }
    }
}

void Player::DestroyZoneLimitedItem(bool update, uint32 new_zone)
{
    LOG_DEBUG("entities.player.items", "STORAGE: DestroyZoneLimitedItem in map {} and area {}", GetMapId(), new_zone);

    // in inventory
    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; i++)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->IsLimitedToAnotherMapOrZone(GetMapId(), new_zone))
                DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->IsLimitedToAnotherMapOrZone(GetMapId(), new_zone))
                DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

    // in inventory bags
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); j++)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (pItem->IsLimitedToAnotherMapOrZone(GetMapId(), new_zone))
                        DestroyItem(i, j, update);

    // in equipment and bag list
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_BAG_END; i++)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->IsLimitedToAnotherMapOrZone(GetMapId(), new_zone))
                DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D323): a zone-bound item must not survive in an inventory that is
    // not selected either
    _DestroyHeldCarriedItemsIf([this, new_zone](Item* item) { return item->IsLimitedToAnotherMapOrZone(GetMapId(), new_zone); }, update);
}

void Player::DestroyConjuredItems(bool update)
{
    // used when entering arena
    // destroys all conjured items
    LOG_DEBUG("entities.player.items", "STORAGE: DestroyConjuredItems");

    // in inventory
    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; i++)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->IsConjuredConsumable())
                DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

    // in inventory bags
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; i++)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); j++)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (pItem->IsConjuredConsumable())
                        DestroyItem(i, j, update);

    // in equipment and bag list
    for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_BAG_END; i++)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->IsConjuredConsumable())
                DestroyItem(INVENTORY_SLOT_BAG_0, i, update);

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D323): nor in an inventory that is not selected
    _DestroyHeldCarriedItemsIf([](Item* item) { return item->IsConjuredConsumable(); }, update);
}

Item* Player::GetItemByEntry(uint32 entry) const
{
    // in inventory
    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == entry)
                return pItem;

    for (uint8 i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == entry)
                return pItem;

    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (pItem->GetEntry() == entry)
                        return pItem;

    for (int i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (pItem->GetEntry() == entry)
                return pItem;

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): after every stock place (the selected inventory first), the
    // inventories that are not selected in the overflow order.  A held bag itself is never answered (no address a stock path can name: GetItemByGuid)
    Item* held = nullptr;
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8) -> bool
    {
        if (pItem->GetEntry() != entry || IsHeldCarriedBag(pItem))
            return true;
        held = pItem;
        return false;
    });
    return held;
}

void Player::DestroyItemCount(Item* pItem, uint32& count, bool update)
{
    if (!pItem)
        return;

    LOG_DEBUG("entities.player.items", "STORAGE: DestroyItemCount item ({}, Entry: {}) count = {}", pItem->GetGUID().ToString(), pItem->GetEntry(), count);

    if (pItem->GetCount() <= count)
    {
        count -= pItem->GetCount();

        DestroyItem(pItem->GetBagSlot(), pItem->GetSlot(), update);
    }
    else
    {
        ItemRemovedQuestCheck(pItem->GetEntry(), count);
        pItem->SetCount(pItem->GetCount() - count);
        count = 0;
        if (IsInWorld() && update)
            pItem->SendUpdateToPlayer(this);
        pItem->SetState(ITEM_CHANGED, this);
    }
}

void Player::SplitItem(uint16 src, uint16 dst, uint32 count)
{
    uint8 srcbag = src >> 8;
    uint8 srcslot = src & 255;

    uint8 dstbag = dst >> 8;
    uint8 dstslot = dst & 255;

    Item* pSrcItem = GetItemByPos(srcbag, srcslot);
    if (!pSrcItem)
    {
        SendEquipError(EQUIP_ERR_ITEM_NOT_FOUND, pSrcItem, nullptr);
        return;
    }

    if (pSrcItem->m_lootGenerated)                           // prevent split looting item (item
    {
        //best error message found for attempting to split while looting
        SendEquipError(EQUIP_ERR_COULDNT_SPLIT_ITEMS, pSrcItem, nullptr);
        return;
    }

    // not let split all items (can be only at cheating)
    if (pSrcItem->GetCount() == count)
    {
        SendEquipError(EQUIP_ERR_COULDNT_SPLIT_ITEMS, pSrcItem, nullptr);
        return;
    }

    // not let split more existed items (can be only at cheating)
    if (pSrcItem->GetCount() < count)
    {
        SendEquipError(EQUIP_ERR_TRIED_TO_SPLIT_MORE_THAN_COUNT, pSrcItem, nullptr);
        return;
    }

    //! If trading
    if (TradeData* tradeData = GetTradeData())
    {
        //! If current item is in trade window (only possible with packet spoofing - silent return)
        if (tradeData->GetTradeSlotForItem(pSrcItem->GetGUID()) != TRADE_SLOT_INVALID)
            return;
    }

    LOG_DEBUG("entities.player.items", "STORAGE: SplitItem bag = {}, slot = {}, item = {}, count = {}", dstbag, dstslot, pSrcItem->GetEntry(), count);
    Item* pNewItem = pSrcItem->CloneItem(count, this);
    if (!pNewItem)
    {
        SendEquipError(EQUIP_ERR_ITEM_NOT_FOUND, pSrcItem, nullptr);
        return;
    }

    if (IsInventoryPos(dst))
    {
        // change item amount before check (for unique max count check)
        pSrcItem->SetCount(pSrcItem->GetCount() - count);

        ItemPosCountVec dest;
        InventoryResult msg = CanStoreItem(dstbag, dstslot, dest, pNewItem, false);
        if (msg != EQUIP_ERR_OK)
        {
            delete pNewItem;
            pSrcItem->SetCount(pSrcItem->GetCount() + count);
            SendEquipError(msg, pSrcItem, nullptr);
            return;
        }

        if (IsInWorld())
            pSrcItem->SendUpdateToPlayer(this);
        pSrcItem->SetState(ITEM_CHANGED, this);
        StoreItem(dest, pNewItem, true);
    }
    else if (IsBankPos(dst))
    {
        // change item amount before check (for unique max count check)
        pSrcItem->SetCount(pSrcItem->GetCount() - count);

        ItemPosCountVec dest;
        InventoryResult msg = CanBankItem(dstbag, dstslot, dest, pNewItem, false);
        if (msg != EQUIP_ERR_OK)
        {
            delete pNewItem;
            pSrcItem->SetCount(pSrcItem->GetCount() + count);
            SendEquipError(msg, pSrcItem, nullptr);
            return;
        }

        if (IsInWorld())
            pSrcItem->SendUpdateToPlayer(this);
        pSrcItem->SetState(ITEM_CHANGED, this);
        BankItem(dest, pNewItem, true);
    }
    else if (IsEquipmentPos(dst))
    {
        // change item amount before check (for unique max count check), provide space for splitted items
        pSrcItem->SetCount(pSrcItem->GetCount() - count);

        uint16 dest;
        InventoryResult msg = CanEquipItem(dstslot, dest, pNewItem, false);
        if (msg != EQUIP_ERR_OK)
        {
            delete pNewItem;
            pSrcItem->SetCount(pSrcItem->GetCount() + count);
            SendEquipError(msg, pSrcItem, nullptr);
            return;
        }

        if (IsInWorld())
            pSrcItem->SendUpdateToPlayer(this);
        pSrcItem->SetState(ITEM_CHANGED, this);
        EquipItem(dest, pNewItem, true);
        AutoUnequipOffhandIfNeed();
    }
}

void Player::SwapItem(uint16 src, uint16 dst)
{
    uint8 srcbag = src >> 8;
    uint8 srcslot = src & 255;

    uint8 dstbag = dst >> 8;
    uint8 dstslot = dst & 255;

    Item* pSrcItem = GetItemByPos(srcbag, srcslot);
    Item* pDstItem = GetItemByPos(dstbag, dstslot);

    bool isUnequipingItem = false;

    if (!pSrcItem)
        return;

    LOG_DEBUG("entities.player.items", "STORAGE: SwapItem bag = {}, slot = {}, item = {}", dstbag, dstslot, pSrcItem->GetEntry());

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2, D303): never from or to a holder or held bag address (an inventory
    // that is not selected).  The handlers that name a place refuse those addresses through IsValidPos; the handlers that name an item BY GUID
    // (HandleAutoEquipItemSlotOpcode, HandleEquipmentSetUse) reach here with the position of an item GetItemByGuid found there, and no classifier below
    // knows the address: an occupied destination's item would be taken out and put nowhere.  The stock refusal; to equip it, its inventory is selected
    if (IsCarriedHolderAddress(srcbag) || IsCarriedHolderAddress(dstbag))
    {
        SendEquipError(EQUIP_ERR_CANT_DO_RIGHT_NOW, pSrcItem, pDstItem);
        return;
    }

    if (!IsAlive())
    {
        SendEquipError(EQUIP_ERR_YOU_ARE_DEAD, pSrcItem, pDstItem);
        return;
    }

    // SRC checks

    if (GetLootGUID() == pSrcItem->GetGUID())                           // prevent swap looting item
    {
        //best error message found for attempting to swap while looting
        SendEquipError(EQUIP_ERR_CANT_DO_RIGHT_NOW, pSrcItem, nullptr);
        return;
    }

    // check unequip potability for equipped items and bank bags
    if (IsEquipmentPos(src) || IsBagPos(src))
    {
        // bags can be swapped with empty bag slots, or with empty bag (items move possibility checked later)
        InventoryResult msg = CanUnequipItem(src, !IsBagPos(src) || IsBagPos(dst) || (pDstItem && pDstItem->ToBag() && pDstItem->ToBag()->IsEmpty()));
        if (msg != EQUIP_ERR_OK)
        {
            SendEquipError(msg, pSrcItem, pDstItem);
            return;
        }
        isUnequipingItem = true;
    }

    // anti-wpe
    if (pSrcItem->IsBag() && pSrcItem->IsNotEmptyBag() && !IsBagPos(dst))
    {
        SendEquipError(EQUIP_ERR_CAN_ONLY_DO_WITH_EMPTY_BAGS, pSrcItem, pDstItem);
        return;
    }

    // prevent put equipped/bank bag in self
    if (IsBagPos(src) && srcslot == dstbag)
    {
        SendEquipError(EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG, pSrcItem, pDstItem);
        return;
    }

    // prevent equipping bag in the same slot from its inside
    if (IsBagPos(dst) && srcbag == dstslot)
    {
        SendEquipError(EQUIP_ERR_ITEMS_CANT_BE_SWAPPED, pSrcItem, pDstItem);
        return;
    }

    // DST checks

    if (pDstItem)
    {
        // Xinef: Removed next loot generated check
        if (pDstItem->GetGUID() == GetLootGUID())                       // prevent swap looting item
        {
            //best error message found for attempting to swap while looting
            SendEquipError(EQUIP_ERR_CANT_DO_RIGHT_NOW, pDstItem, nullptr);
            return;
        }

        // check unequip potability for equipped items and bank bags
        if (IsEquipmentPos(dst) || IsBagPos(dst))
        {
            // bags can be swapped with empty bag slots, or with empty bag (items move possibility checked later)
            InventoryResult msg = CanUnequipItem(dst, !IsBagPos(dst) || IsBagPos(src) || (pSrcItem->ToBag() && pSrcItem->ToBag()->IsEmpty()));
            if (msg != EQUIP_ERR_OK)
            {
                SendEquipError(msg, pSrcItem, pDstItem);
                return;
            }
        }
    }

    // MergedWorlds account bank: a bag moved out of it brings its contents along, so they must pass the unique / limit category
    // checks it skipped while they were in the account bank.  (A bag exchange keeps the contents where they were.)
    {
        bool bagExchange = pDstItem && pSrcItem->ToBag() && pDstItem->ToBag()
            && ((pSrcItem->ToBag()->IsEmpty() && !IsBagPos(src)) || (pDstItem->ToBag()->IsEmpty() && !IsBagPos(dst)));
        if (!bagExchange)
        {
            InventoryResult contentsResult = EQUIP_ERR_OK;
            uint32 offendingEntry = 0;
            if (IsAccountBankPos(src) && !IsAccountBankPos(dst))
                contentsResult = CanTakeAccountBankBagContents(pSrcItem, &offendingEntry);
            if (contentsResult == EQUIP_ERR_OK && pDstItem && IsAccountBankPos(dst) && !IsAccountBankPos(src))
                contentsResult = CanTakeAccountBankBagContents(pDstItem, &offendingEntry);
            if (contentsResult != EQUIP_ERR_OK)
            {
                // the limit category message names the content's category, not the bag's
                if (contentsResult == EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED && offendingEntry)
                    SendEquipError(contentsResult, nullptr, pSrcItem, offendingEntry);
                else
                    SendEquipError(contentsResult, pSrcItem, pDstItem);
                return;
            }
        }
    }

    // MergedWorlds four carried inventories (stage 9 chunk 9.2b, research 13 section 5.2, D305): a bag that enters a stock bag place while a class
    // inventory is selected must be of its class's world, and so must everything that will be in it (its own contents, or both bags' in a bag exchange,
    // which moves the full bag's contents into the empty one); else the swap is refused with nothing changed.  An item going into a stock bag or the
    // backpack is judged by CanStoreItem, a bag by CanEquipItem; this is the contents' test.  Never while the slots are borrowed.  Lane Core C4 step C
    // (the step A review): with the Shared inventory selected too, where the contents' worlds keep them out of the Shared bags (CanInventoryHoldItem's
    // two-argument form: the character's map, in play only; elsewhere and out of play it holds anything, as before C4), with "That item stays in
    // <world>." for the first item refused
    if (!AreCarriedSlotsBorrowed())
    {
        ItemTemplate const* refusedProto = nullptr;
        auto mayHold = [this, &refusedProto](Item const* item)
        {
            if (!item || CanInventoryHoldItem(m_mwSelectedInventory, item->GetTemplate()))
                return true;
            if (!refusedProto)
                refusedProto = item->GetTemplate();
            return false;
        };
        auto contentsMayStay = [&mayHold](Item* item)
        {
            if (Bag* bag = item ? item->ToBag() : nullptr)
                for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                    if (!mayHold(bag->GetItemByPos(uint8(j))))
                        return false;
            return true;
        };
        bool const exchange = pDstItem && pSrcItem->ToBag() && pDstItem->ToBag();
        for (uint8 side = 0; side < 2; ++side)
        {
            uint8 const placeBag = side ? srcbag : dstbag;
            uint8 const placeSlot = side ? srcslot : dstslot;
            Item* arriving = side ? pDstItem : pSrcItem;
            if (!arriving || placeBag != INVENTORY_SLOT_BAG_0 || placeSlot < INVENTORY_SLOT_BAG_START || placeSlot >= INVENTORY_SLOT_BAG_END || !arriving->ToBag())
                continue;
            // C4 step C fix batch (review N3): with Shared selected, a bag that comes from another Shared bag place (a move or an exchange between them)
            // brings nothing into the Shared bags: only a bag entering from elsewhere is judged
            uint8 const fromBag = side ? dstbag : srcbag;
            uint8 const fromSlot = side ? dstslot : srcslot;
            if (m_mwSelectedInventory == MW_CARRIED_INVENTORY_SHARED && fromBag == INVENTORY_SLOT_BAG_0 && fromSlot >= INVENTORY_SLOT_BAG_START
                && fromSlot < INVENTORY_SLOT_BAG_END)
                continue;
            bool const allowed = mayHold(arriving) && contentsMayStay(arriving) && (!exchange || (contentsMayStay(pSrcItem) && contentsMayStay(pDstItem)));
            if (!allowed)
            {
                SendEquipError(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, pSrcItem, pDstItem);
                SendCarriedWorldRuleRefusal(m_mwSelectedInventory, refusedProto);
                return;
            }
        }
    }

    // Chunk W2a (W2.6, research 19 D586; design check S4 a): a bag arriving at a stock bag place asks its world's handler whatever inventory is selected
    // (Shared's bag places are D586's main case); never while the slots are borrowed.  Refused with nothing changed and the handler's line
    if (!AreCarriedSlotsBorrowed())
    {
        for (uint8 side = 0; side < 2; ++side)
        {
            uint8 const placeBag = side ? srcbag : dstbag;
            uint8 const placeSlot = side ? srcslot : dstslot;
            Item* arriving = side ? pDstItem : pSrcItem;
            if (!arriving || placeBag != INVENTORY_SLOT_BAG_0 || placeSlot < INVENTORY_SLOT_BAG_START || placeSlot >= INVENTORY_SLOT_BAG_END || !arriving->ToBag())
                continue;
            std::string reason;
            if (!_MayCarriedBagPlaceHold(arriving->GetTemplate(), m_mwSelectedInventory, &reason))
            {
                SendEquipError(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, pSrcItem, pDstItem);
                if (!reason.empty())
                    _SendCarriedChatLine(reason);
                return;
            }
        }
    }

    // NOW this is or item move (swap with empty), or swap with another item (including bags in bag possitions)
    // or swap empty bag with another empty or not empty bag (with items exchange)

    // Move case
    if (!pDstItem)
    {
        if (IsInventoryPos(dst))
        {
            ItemPosCountVec dest;
            InventoryResult msg = CanStoreItem(dstbag, dstslot, dest, pSrcItem, false);
            if (msg != EQUIP_ERR_OK)
            {
                SendEquipError(msg, pSrcItem, nullptr);
                return;
            }

            RemoveItem(srcbag, srcslot, true);
            StoreItem(dest, pSrcItem, true);
            UpdateTitansGrip();
            if (IsBankPos(src))
                ItemAddedQuestCheck(pSrcItem->GetEntry(), pSrcItem->GetCount());
        }
        else if (IsBankPos(dst))
        {
            ItemPosCountVec dest;
            InventoryResult msg = CanBankItem(dstbag, dstslot, dest, pSrcItem, false);
            if (msg != EQUIP_ERR_OK)
            {
                SendEquipError(msg, pSrcItem, nullptr);
                return;
            }

            RemoveItem(srcbag, srcslot, true);
            BankItem(dest, pSrcItem, true);
            UpdateTitansGrip();
            ItemRemovedQuestCheck(pSrcItem->GetEntry(), pSrcItem->GetCount());
        }
        else if (IsEquipmentPos(dst))
        {
            uint16 dest;
            InventoryResult msg = CanEquipItem(dstslot, dest, pSrcItem, false);
            if (msg != EQUIP_ERR_OK)
            {
                SendEquipError(msg, pSrcItem, nullptr);
                return;
            }

            RemoveItem(srcbag, srcslot, true);
            EquipItem(dest, pSrcItem, true);
            AutoUnequipOffhandIfNeed();
        }

        if (isUnequipingItem)
            sScriptMgr->OnPlayerUnequip(this, pSrcItem);

        return;
    }

    // attempt merge to / fill target item
    if (!pSrcItem->IsBag() && !pDstItem->IsBag())
    {
        InventoryResult msg;
        ItemPosCountVec sDest;
        uint16 eDest = 0;
        if (IsInventoryPos(dst))
            msg = CanStoreItem(dstbag, dstslot, sDest, pSrcItem, false);
        else if (IsBankPos(dst))
            msg = CanBankItem(dstbag, dstslot, sDest, pSrcItem, false);
        else if (IsEquipmentPos(dst))
            msg = CanEquipItem(dstslot, eDest, pSrcItem, false);
        else
            return;

        // can be merge/fill
        if (msg == EQUIP_ERR_OK)
        {
            if (pSrcItem->GetCount() + pDstItem->GetCount() <= pSrcItem->GetTemplate()->GetMaxStackSize())
            {
                RemoveItem(srcbag, srcslot, true);

                if (IsInventoryPos(dst))
                    StoreItem(sDest, pSrcItem, true);
                else if (IsBankPos(dst))
                    BankItem(sDest, pSrcItem, true);
                else if (IsEquipmentPos(dst))
                {
                    EquipItem(eDest, pSrcItem, true);
                    AutoUnequipOffhandIfNeed();
                }
            }
            else
            {
                pSrcItem->SetCount(pSrcItem->GetCount() + pDstItem->GetCount() - pSrcItem->GetTemplate()->GetMaxStackSize());
                pDstItem->SetCount(pSrcItem->GetTemplate()->GetMaxStackSize());
                pSrcItem->SetState(ITEM_CHANGED, this);
                pDstItem->SetState(ITEM_CHANGED, this);
                if (IsInWorld())
                {
                    pSrcItem->SendUpdateToPlayer(this);
                    pDstItem->SendUpdateToPlayer(this);
                }
            }
            SendRefundInfo(pDstItem);
            return;
        }
    }

    // Remove item enchantments for now and restore it later
    // Needed for swap sanity checks
    ApplyEnchantment(pSrcItem, false);
    if (pDstItem)
    {
        ApplyEnchantment(pDstItem, false);
    }

    // impossible merge/fill, do real swap
    InventoryResult msg = EQUIP_ERR_OK;

    // MergedWorlds: the bag swap with item exchange below moves what the full bag holds into the empty one, so it stays where it is
    Bag const* srcExchangeBag = pSrcItem->ToBag();
    Bag const* dstExchangeBag = pDstItem->ToBag();
    bool isBagExchange = srcExchangeBag && dstExchangeBag && ((srcExchangeBag->IsEmpty() && !IsBagPos(src)) || (dstExchangeBag->IsEmpty() && !IsBagPos(dst)));

    // check src->dest move possibility
    ItemPosCountVec sDest;
    uint16 eDest = 0;
    if (IsInventoryPos(dst))
        msg = CanStoreItem(dstbag, dstslot, sDest, pSrcItem, true);
    else if (IsBankPos(dst))
        msg = CanBankItem(dstbag, dstslot, sDest, pSrcItem, true, true, isBagExchange); // MergedWorlds: isBagExchange
    else if (IsEquipmentPos(dst))
    {
        msg = CanEquipItem(dstslot, eDest, pSrcItem, true);
        if (msg == EQUIP_ERR_OK)
            msg = CanUnequipItem(eDest, true);
    }

    if (msg != EQUIP_ERR_OK)
    {
        // Restore enchantments
        ApplyEnchantment(pSrcItem, true);
        if (pDstItem)
        {
            ApplyEnchantment(pDstItem, true);
        }

        SendEquipError(msg, pSrcItem, pDstItem);
        return;
    }

    // check dest->src move possibility
    ItemPosCountVec sDest2;
    uint16 eDest2 = 0;
    if (IsInventoryPos(src))
        msg = CanStoreItem(srcbag, srcslot, sDest2, pDstItem, true);
    else if (IsBankPos(src))
        msg = CanBankItem(srcbag, srcslot, sDest2, pDstItem, true, true, isBagExchange); // MergedWorlds: isBagExchange
    else if (IsEquipmentPos(src))
    {
        msg = CanEquipItem(srcslot, eDest2, pDstItem, true);
        if (msg == EQUIP_ERR_OK)
            msg = CanUnequipItem(eDest2, true);
    }

    if (msg != EQUIP_ERR_OK)
    {
        // Restore enchantments
        ApplyEnchantment(pSrcItem, true);
        if (pDstItem)
        {
            ApplyEnchantment(pDstItem, true);
        }

        SendEquipError(msg, pDstItem, pSrcItem);
        return;
    }

    // Restore enchantments
    ApplyEnchantment(pSrcItem, true);
    if (pDstItem)
    {
        ApplyEnchantment(pDstItem, true);
    }

    // Check bag swap with item exchange (one from empty in not bag possition (equipped (not possible in fact) or store)
    if (Bag* srcBag = pSrcItem->ToBag())
    {
        if (Bag* dstBag = pDstItem->ToBag())
        {
            Bag* emptyBag = nullptr;
            Bag* fullBag = nullptr;
            if (srcBag->IsEmpty() && !IsBagPos(src))
            {
                emptyBag = srcBag;
                fullBag  = dstBag;
            }
            else if (dstBag->IsEmpty() && !IsBagPos(dst))
            {
                emptyBag = dstBag;
                fullBag  = srcBag;
            }

            // bag swap (with items exchange) case
            if (emptyBag && fullBag)
            {
                ItemTemplate const* emptyProto = emptyBag->GetTemplate();

                uint32 count = 0;

                for (uint32 i = 0; i < fullBag->GetBagSize(); ++i)
                {
                    Item* bagItem = fullBag->GetItemByPos(i);
                    if (!bagItem)
                        continue;

                    ItemTemplate const* bagItemProto = bagItem->GetTemplate();
                    if (!bagItemProto || !ItemCanGoIntoBag(bagItemProto, emptyProto))
                    {
                        // one from items not go to empty target bag
                        SendEquipError(EQUIP_ERR_NONEMPTY_BAG_OVER_OTHER_BAG, pSrcItem, pDstItem);
                        return;
                    }

                    ++count;
                }

                if (count > emptyBag->GetBagSize())
                {
                    // too small targeted bag
                    SendEquipError(EQUIP_ERR_ITEMS_CANT_BE_SWAPPED, pSrcItem, pDstItem);
                    return;
                }

                // Items swap
                count = 0;                                      // will pos in new bag
                for (uint32 i = 0; i < fullBag->GetBagSize(); ++i)
                {
                    Item* bagItem = fullBag->GetItemByPos(i);
                    if (!bagItem)
                        continue;

                    fullBag->RemoveItem(i, true);
                    emptyBag->StoreItem(count, bagItem, true);
                    bagItem->SetState(ITEM_CHANGED, this);

                    ++count;
                }
            }
        }
    }

    // now do moves, remove...
    RemoveItem(dstbag, dstslot, false);
    RemoveItem(srcbag, srcslot, false);

    // add to dest
    if (IsInventoryPos(dst))
        StoreItem(sDest, pSrcItem, true);
    else if (IsBankPos(dst))
        BankItem(sDest, pSrcItem, true);
    else if (IsEquipmentPos(dst))
        EquipItem(eDest, pSrcItem, true);

    // add to src
    if (IsInventoryPos(src))
        StoreItem(sDest2, pDstItem, true);
    else if (IsBankPos(src))
        BankItem(sDest2, pDstItem, true);
    else if (IsEquipmentPos(src))
        EquipItem(eDest2, pDstItem, true);

    // Xinef: Call this here after all needed items are equipped
    RemoveItemDependentAurasAndCasts((Item*)nullptr);

    // if player is moving bags and is looting an item inside this bag
    // release the loot
    if (GetLootGUID())
    {
        bool released = false;
        if (IsBagPos(src))
        {
            Bag* bag = pSrcItem->ToBag();
            for (uint32 i = 0; i < bag->GetBagSize(); ++i)
            {
                if (Item* bagItem = bag->GetItemByPos(i))
                {
                    // Xinef: Removed next loot generated check
                    if (bagItem->GetGUID() == GetLootGUID())
                    {
                        m_session->DoLootRelease(GetLootGUID());
                        released = true;                    // so we don't need to look at dstBag
                        break;
                    }
                }
            }
        }

        if (!released && IsBagPos(dst))
        {
            Bag* bag = pDstItem->ToBag();
            for (uint32 i = 0; i < bag->GetBagSize(); ++i)
            {
                if (Item* bagItem = bag->GetItemByPos(i))
                {
                    // Xinef: Removed next loot generated check
                    if (bagItem->GetGUID() == GetLootGUID())
                    {
                        m_session->DoLootRelease(GetLootGUID());
                        released = true;                    // not realy needed here
                        break;
                    }
                }
            }
        }
    }

    AutoUnequipOffhandIfNeed();
}

void Player::AddItemToBuyBackSlot(Item* pItem, uint32 money)
{
    if (pItem)
    {
        uint32 slot = m_currentBuybackSlot;
        // if current back slot non-empty search oldest or free
        if (m_items[slot])
        {
            uint32 oldest_time = GetUInt32Value(PLAYER_FIELD_BUYBACK_TIMESTAMP_1);
            uint32 oldest_slot = BUYBACK_SLOT_START;

            for (uint32 i = BUYBACK_SLOT_START + 1; i < BUYBACK_SLOT_END; ++i)
            {
                // found empty
                if (!m_items[i])
                {
                    slot = i;
                    break;
                }

                uint32 i_time = GetUInt32Value(PLAYER_FIELD_BUYBACK_TIMESTAMP_1 + i - BUYBACK_SLOT_START);

                if (oldest_time > i_time)
                {
                    oldest_time = i_time;
                    oldest_slot = i;
                }
            }

            // find oldest
            slot = oldest_slot;
        }

        RemoveItemFromBuyBackSlot(slot, true);
        LOG_DEBUG("entities.player.items", "STORAGE: AddItemToBuyBackSlot item = {}, slot = {}", pItem->GetEntry(), slot);

        m_items[slot] = pItem;
        time_t base = GameTime::GetGameTime().count();
        uint32 etime = uint32(base - m_logintime + (30 * 3600));
        uint32 eslot = slot - BUYBACK_SLOT_START;

        SetGuidValue(Player::GetInventorySlotUpdateField(BUYBACK_SLOT_START + eslot), pItem->GetGUID());
        SetUInt32Value(PLAYER_FIELD_BUYBACK_PRICE_1 + eslot, money);
        SetUInt32Value(PLAYER_FIELD_BUYBACK_TIMESTAMP_1 + eslot, (uint32)etime);

        // move to next (for non filled list is move most optimized choice)
        if (m_currentBuybackSlot < BUYBACK_SLOT_END - 1)
            ++m_currentBuybackSlot;
    }
}

Item* Player::GetItemFromBuyBackSlot(uint32 slot)
{
    LOG_DEBUG("entities.player.items", "STORAGE: GetItemFromBuyBackSlot slot = {}", slot);
    if (slot >= BUYBACK_SLOT_START && slot < BUYBACK_SLOT_END)
        return m_items[slot];
    return nullptr;
}

void Player::RemoveItemFromBuyBackSlot(uint32 slot, bool del)
{
    LOG_DEBUG("entities.player.items", "STORAGE: RemoveItemFromBuyBackSlot slot = {}", slot);
    if (slot >= BUYBACK_SLOT_START && slot < BUYBACK_SLOT_END)
    {
        Item* pItem = m_items[slot];
        if (pItem)
        {
            pItem->RemoveFromWorld();
            if (del)
                pItem->SetState(ITEM_REMOVED, this);
        }

        m_items[slot] = nullptr;

        uint32 eslot = slot - BUYBACK_SLOT_START;
        SetGuidValue(Player::GetInventorySlotUpdateField(BUYBACK_SLOT_START + eslot), ObjectGuid::Empty);
        SetUInt32Value(PLAYER_FIELD_BUYBACK_PRICE_1 + eslot, 0);
        SetUInt32Value(PLAYER_FIELD_BUYBACK_TIMESTAMP_1 + eslot, 0);

        // if current backslot is filled set to now free slot
        if (m_items[m_currentBuybackSlot])
            m_currentBuybackSlot = slot;
    }
}

void Player::SendEquipError(InventoryResult msg, Item* pItem, Item* pItem2, uint32 itemid)
{
    LOG_DEBUG("network", "WORLD: Sent SMSG_INVENTORY_CHANGE_FAILURE ({})", msg);
    WorldPacket data(SMSG_INVENTORY_CHANGE_FAILURE, (msg == EQUIP_ERR_CANT_EQUIP_LEVEL_I ? 22 : 18));
    data << uint8(msg);

    if (msg != EQUIP_ERR_OK)
    {
        data << (pItem ? pItem->GetGUID() : ObjectGuid::Empty);
        data << (pItem2 ? pItem2->GetGUID() : ObjectGuid::Empty);
        data << uint8(0);                                   // bag type subclass, used with EQUIP_ERR_EVENT_AUTOEQUIP_BIND_CONFIRM and EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG2

        switch (msg)
        {
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:
            case EQUIP_ERR_PURCHASE_LEVEL_TOO_LOW:
            {
                ItemTemplate const* proto = pItem ? pItem->GetTemplate() : sObjectMgr->GetItemTemplate(itemid);
                data << uint32(GetItemRequiredLevelHere(proto));     // MergedWorlds T1330
                break;
            }
            case EQUIP_ERR_EVENT_AUTOEQUIP_BIND_CONFIRM:    // no idea about this one...
            {
                data << ObjectGuid::Empty;  // item guid
                data << uint32(0);          // slot
                data << ObjectGuid::Empty;  // container
                break;
            }
            case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED:
            case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_SOCKETED_EXCEEDED:
            case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_EQUIPPED_EXCEEDED:
            {
                ItemTemplate const* proto = pItem ? pItem->GetTemplate() : sObjectMgr->GetItemTemplate(itemid);
                data << uint32(proto ? proto->ItemLimitCategory : 0);
                break;
            }
            default:
                break;
        }
    }
    SendDirectMessage(&data);
    // MW-DEV R8a-2 (W2f, T809): a class-rule refusal whose code is its world's own (GetEquipRefusalResult) carries the world's raw text, kept where the
    // code was chosen (CanEquipItem's owner test, _CanPutClassItemIn): this send of that code prints it as the chat line, with the call the class rules'
    // lines use (code 83 shows no red line, so the text is all the player sees).  The stock swap and auto-equip (SwapItem, ItemHandler), the drag onto a
    // class place and the choice change send it here.  Every send clears it; with no module nothing is kept, and nothing is printed
    std::string classRefusalText;
    if (_TakeClassRefusalText(msg, classRefusalText))
        ChatHandler(GetSession()).PSendSysMessage("{}", classRefusalText);
}

void Player::SendBuyError(BuyResult msg, Creature* creature, uint32 item, uint32 param)
{
    LOG_DEBUG("network", "WORLD: Sent SMSG_BUY_FAILED");
    WorldPacket data(SMSG_BUY_FAILED, (8 + 4 + 4 + 1));
    data << (creature ? creature->GetGUID() : ObjectGuid::Empty);
    data << uint32(item);
    if (param > 0)
        data << uint32(param);
    data << uint8(msg);
    SendDirectMessage(&data);
}

void Player::SendSellError(SellResult msg, Creature* creature, ObjectGuid guid, uint32 param)
{
    LOG_DEBUG("network", "WORLD: Sent SMSG_SELL_ITEM");
    WorldPacket data(SMSG_SELL_ITEM, (8 + 8 + (param ? 4 : 0) + 1)); // last check 2.0.10
    data << (creature ? creature->GetGUID() : ObjectGuid::Empty);
    data << guid;
    if (param > 0)
        data << uint32(param);
    data << uint8(msg);
    SendDirectMessage(&data);
}

void Player::TradeCancel(bool sendback, TradeStatus status /*= TRADE_STATUS_TRADE_CANCELED*/)
{
    if (m_trade)
    {
        Player* trader = m_trade->GetTrader();

        // send yellow "Trade canceled" message to both traders
        if (sendback)
            GetSession()->SendCancelTrade(status);

        trader->GetSession()->SendCancelTrade(status);

        // cleanup
        delete m_trade;
        m_trade = nullptr;
        delete trader->m_trade;
        trader->m_trade = nullptr;

        // MergedWorlds four carried inventories (chunk 9.6, TODO T143 l): the trade froze both selections; SMSG_MW_INVENTORY says it ended
        OnCarriedFreezeChanged();
        trader->OnCarriedFreezeChanged();
    }
}

void Player::UpdateSoulboundTradeItems()
{
    std::lock_guard<std::mutex> guard(m_soulboundTradableLock);
    if (m_itemSoulboundTradeable.empty())
        return;

    // also checks for garbage data
    for (ItemDurationList::iterator itr = m_itemSoulboundTradeable.begin(); itr != m_itemSoulboundTradeable.end();)
    {
        ASSERT(*itr);
        if ((*itr)->GetOwnerGUID() != GetGUID())
        {
            m_itemSoulboundTradeable.erase(itr++);
            continue;
        }
        if ((*itr)->CheckSoulboundTradeExpire())
        {
            m_itemSoulboundTradeable.erase(itr++);
            continue;
        }
        ++itr;
    }
}

void Player::AddTradeableItem(Item* item)
{
    std::lock_guard<std::mutex> guard(m_soulboundTradableLock);
    m_itemSoulboundTradeable.push_back(item);
}

//TODO: should never allow an item to be added to m_itemSoulboundTradeable twice
void Player::RemoveTradeableItem(Item* item)
{
    std::lock_guard<std::mutex> guard(m_soulboundTradableLock);
    m_itemSoulboundTradeable.remove(item);
}

void Player::UpdateItemDuration(uint32 time, bool realtimeonly)
{
    if (m_itemDuration.empty())
        return;

    LOG_DEBUG("entities.player.items", "Player::UpdateItemDuration({}, {})", time, realtimeonly);

    for (ItemDurationList::const_iterator itr = m_itemDuration.begin(); itr != m_itemDuration.end();)
    {
        Item* item = *itr;
        ++itr;                                              // current element can be erased in UpdateDuration

        if (!realtimeonly || item->GetTemplate()->HasFlagCu(ITEM_FLAGS_CU_DURATION_REAL_TIME))
            item->UpdateDuration(this, time);
    }
}

void Player::UpdateEnchantTime(uint32 time)
{
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(), next; itr != m_enchantDuration.end(); itr = next)
    {
        ASSERT(itr->item);
        next = itr;
        if (!itr->item->GetEnchantmentId(itr->slot))
        {
            next = m_enchantDuration.erase(itr);
        }
        else if (itr->leftduration <= time)
        {
            ApplyEnchantment(itr->item, itr->slot, false, false);
            itr->item->ClearEnchantment(itr->slot);
            next = m_enchantDuration.erase(itr);
        }
        else if (itr->leftduration > time)
        {
            itr->leftduration -= time;
            ++next;
        }
    }
}

void Player::AddEnchantmentDurations(Item* item)
{
    for (int x = 0; x < MAX_ENCHANTMENT_SLOT; ++x)
    {
        if (!item->GetEnchantmentId(EnchantmentSlot(x)))
            continue;

        uint32 duration = item->GetEnchantmentDuration(EnchantmentSlot(x));
        if (duration > 0)
            AddEnchantmentDuration(item, EnchantmentSlot(x), duration);
    }
}

void Player::RemoveEnchantmentDurations(Item* item)
{
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end();)
    {
        if (itr->item == item)
        {
            // save duration in item
            item->SetEnchantmentDuration(EnchantmentSlot(itr->slot), itr->leftduration, this);
            itr = m_enchantDuration.erase(itr);
        }
        else
            ++itr;
    }
}

void Player::RemoveEnchantmentDurationsReferences(Item* item)
{
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end();)
    {
        if (itr->item == item)
            itr = m_enchantDuration.erase(itr);
        else
            ++itr;
    }
}

void Player::RemoveArenaEnchantments(EnchantmentSlot slot)
{
    // remove enchantments from equipped items first to clean up the m_enchantDuration list
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(), next; itr != m_enchantDuration.end(); itr = next)
    {
        next = itr;
        if (itr->slot == slot)
        {
            if (itr->item && itr->item->GetEnchantmentId(slot))
            {
                // Poisons and DK runes are enchants which are allowed on arenas
                if (sSpellMgr->IsArenaAllowedEnchancment(itr->item->GetEnchantmentId(slot)))
                {
                    ++next;
                    continue;
                }
                // remove from stats
                ApplyEnchantment(itr->item, slot, false, false);
                // remove visual
                itr->item->ClearEnchantment(slot);
            }
            // remove from update list
            next = m_enchantDuration.erase(itr);
        }
        else
            ++next;
    }

    // Xinef: check arena allowed enchantments :)
    // remove enchants from inventory items
    // NOTE: no need to remove these from stats, since these aren't equipped
    // in inventory
    for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        if (Item* pItem = GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            if (uint32 enchId = pItem->GetEnchantmentId(slot))
                if (!sSpellMgr->IsArenaAllowedEnchancment(enchId))
                    pItem->ClearEnchantment(slot);

    // in inventory bags
    for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* pBag = GetBagByPos(i))
            for (uint32 j = 0; j < pBag->GetBagSize(); j++)
                if (Item* pItem = pBag->GetItemByPos(j))
                    if (uint32 enchId = pItem->GetEnchantmentId(slot))
                        if (!sSpellMgr->IsArenaAllowedEnchancment(enchId))
                            pItem->ClearEnchantment(slot);

    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): in the inventories that are not selected (their backpack places
    // and what is in their bags, as the two loops above; a bag itself carries no such enchantment there either)
    ForEachCarriedItem(GetHeldCarriedInventoryMask(), [&](Item* pItem, uint8)
    {
        if (IsHeldCarriedBag(pItem))
            return;
        if (uint32 enchId = pItem->GetEnchantmentId(slot))
            if (!sSpellMgr->IsArenaAllowedEnchancment(enchId))
                pItem->ClearEnchantment(slot);
    });
}

// duration == 0 will remove item enchant
void Player::AddEnchantmentDuration(Item* item, EnchantmentSlot slot, uint32 duration)
{
    if (!item)
        return;

    if (slot >= MAX_ENCHANTMENT_SLOT)
        return;

    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end(); ++itr)
    {
        if (itr->item == item && itr->slot == slot)
        {
            itr->item->SetEnchantmentDuration(itr->slot, itr->leftduration, this);
            m_enchantDuration.erase(itr);
            break;
        }
    }
    if (item && duration > 0)
    {
        GetSession()->SendItemEnchantTimeUpdate(GetGUID(), item->GetGUID(), slot, uint32(duration / 1000));
        m_enchantDuration.push_back(EnchantDuration(item, slot, duration));
    }
}

void Player::ApplyEnchantment(Item* item, bool apply)
{
    for (uint32 slot = 0; slot < MAX_ENCHANTMENT_SLOT; ++slot)
        ApplyEnchantment(item, EnchantmentSlot(slot), apply);
}

void Player::ApplyEnchantment(Item* item, EnchantmentSlot slot, bool apply, bool apply_dur, bool ignore_condition)
{
    if (!item || !item->IsEquipped())
        return;

    if (slot >= MAX_ENCHANTMENT_SLOT)
        return;

    uint32 enchant_id = item->GetEnchantmentId(slot);
    if (!enchant_id)
        return;

    SpellItemEnchantmentEntry const* pEnchant = sSpellItemEnchantmentStore.LookupEntry(enchant_id);
    if (!pEnchant)
        return;

    if (!ignore_condition && pEnchant->EnchantmentCondition && !EnchantmentFitsRequirements(pEnchant->EnchantmentCondition, -1))
        return;

    if (pEnchant->requiredLevel > GetLevel())
        return;

    if (pEnchant->requiredSkill > 0 && pEnchant->requiredSkillValue > GetSkillValue(pEnchant->requiredSkill))
        return;

    if (!sScriptMgr->OnPlayerCanApplyEnchantment(this, item, slot, apply, apply_dur, ignore_condition))
        return;

    // If we're dealing with a gem inside a prismatic socket we need to check the prismatic socket requirements
    // rather than the gem requirements itself. If the socket has no color it is a prismatic socket.
    if ((slot == SOCK_ENCHANTMENT_SLOT || slot == SOCK_ENCHANTMENT_SLOT_2 || slot == SOCK_ENCHANTMENT_SLOT_3)
        && !item->GetTemplate()->Socket[slot - SOCK_ENCHANTMENT_SLOT].Color)
    {
        // Check if the requirements for the prismatic socket are met before applying the gem stats
        SpellItemEnchantmentEntry const* pPrismaticEnchant = sSpellItemEnchantmentStore.LookupEntry(item->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT));
        if (!pPrismaticEnchant || (pPrismaticEnchant->requiredSkill > 0 && pPrismaticEnchant->requiredSkillValue > GetSkillValue(pPrismaticEnchant->requiredSkill)))
            return;
    }

    if (!item->GivesNothing())
    {
        for (int s = 0; s < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++s)
        {
            uint32 enchant_display_type = pEnchant->type[s];
            uint32 enchant_amount = pEnchant->amount[s];
            uint32 enchant_spell_id = pEnchant->spellid[s];

            switch (enchant_display_type)
            {
                case ITEM_ENCHANTMENT_TYPE_NONE:
                    break;
                case ITEM_ENCHANTMENT_TYPE_COMBAT_SPELL:
                    // processed in Player::CastItemCombatSpell
                    break;
                case ITEM_ENCHANTMENT_TYPE_DAMAGE:
                {
                    WeaponAttackType const attackType = Player::GetAttackBySlot(item->GetSlot());
                    if (attackType != MAX_ATTACK)
                        UpdateDamageDoneMods(attackType, apply ? -1 : slot);
                    break;
                }
                case ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL:
                    if (enchant_spell_id)
                    {
                        if (apply)
                        {
                            int32 basepoints = 0;
                            // Random Property Exist - try found basepoints for spell (basepoints depends from item suffix factor)
                            if (item->GetItemRandomPropertyId())
                            {
                                ItemRandomSuffixEntry const* item_rand = sItemRandomSuffixStore.LookupEntry(std::abs(item->GetItemRandomPropertyId()));
                                if (item_rand)
                                {
                                    // Search enchant_amount
                                    for (int k = 0; k < MAX_ITEM_ENCHANTMENT_EFFECTS; ++k)
                                    {
                                        if (item_rand->Enchantment[k] == enchant_id)
                                        {
                                            basepoints = int32((item_rand->AllocationPct[k] * item->GetItemSuffixFactor()) / 10000);
                                            break;
                                        }
                                    }
                                }
                            }
                            // Cast custom spell vs all equal basepoints got from enchant_amount
                            if (basepoints)
                                CastCustomSpell(this, enchant_spell_id, &basepoints, &basepoints, &basepoints, true, item);
                            else
                                CastSpell(this, enchant_spell_id, true, item);
                        }
                        else
                            RemoveAurasDueToItemSpell(enchant_spell_id, item->GetGUID());
                    }
                    break;
                case ITEM_ENCHANTMENT_TYPE_RESISTANCE:
                    if (!enchant_amount)
                    {
                        ItemRandomSuffixEntry const* item_rand = sItemRandomSuffixStore.LookupEntry(std::abs(item->GetItemRandomPropertyId()));
                        if (item_rand)
                        {
                            for (int k = 0; k < MAX_ITEM_ENCHANTMENT_EFFECTS; ++k)
                            {
                                if (item_rand->Enchantment[k] == enchant_id)
                                {
                                    enchant_amount = uint32((item_rand->AllocationPct[k] * item->GetItemSuffixFactor()) / 10000);
                                    break;
                                }
                            }
                        }
                    }

                    HandleStatFlatModifier(UnitMods(UNIT_MOD_RESISTANCE_START + enchant_spell_id), TOTAL_VALUE, float(enchant_amount), apply);
                    break;
                case ITEM_ENCHANTMENT_TYPE_STAT:
                {
                    if (!enchant_amount)
                    {
                        ItemRandomSuffixEntry const* item_rand_suffix = sItemRandomSuffixStore.LookupEntry(std::abs(item->GetItemRandomPropertyId()));
                        if (item_rand_suffix)
                        {
                            for (int k = 0; k < MAX_ITEM_ENCHANTMENT_EFFECTS; ++k)
                            {
                                if (item_rand_suffix->Enchantment[k] == enchant_id)
                                {
                                    enchant_amount = uint32((item_rand_suffix->AllocationPct[k] * item->GetItemSuffixFactor()) / 10000);
                                    break;
                                }
                            }
                        }
                    }

                    sScriptMgr->OnPlayerApplyEnchantmentItemModsBefore(this, item, slot, apply, enchant_spell_id, enchant_amount);

                    LOG_DEBUG("entities.player.items", "Adding {} to stat nb {}", enchant_amount, enchant_spell_id);
                    switch (enchant_spell_id)
                    {
                        case ITEM_MOD_MANA:
                            LOG_DEBUG("entities.player.items", "+ {} MANA", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_MANA, BASE_VALUE, float(enchant_amount), apply);
                            break;
                        case ITEM_MOD_HEALTH:
                            LOG_DEBUG("entities.player.items", "+ {} HEALTH", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(enchant_amount), apply);
                            break;
                        case ITEM_MOD_AGILITY:
                            LOG_DEBUG("entities.player.items", "+ {} AGILITY", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_STAT_AGILITY, TOTAL_VALUE, float(enchant_amount), apply);
                            UpdateStatBuffMod(STAT_AGILITY);
                            break;
                        case ITEM_MOD_STRENGTH:
                            LOG_DEBUG("entities.player.items", "+ {} STRENGTH", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_STAT_STRENGTH, TOTAL_VALUE, float(enchant_amount), apply);
                            UpdateStatBuffMod(STAT_STRENGTH);
                            break;
                        case ITEM_MOD_INTELLECT:
                            LOG_DEBUG("entities.player.items", "+ {} INTELLECT", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_STAT_INTELLECT, TOTAL_VALUE, float(enchant_amount), apply);
                            UpdateStatBuffMod(STAT_INTELLECT);
                            break;
                        case ITEM_MOD_SPIRIT:
                            LOG_DEBUG("entities.player.items", "+ {} SPIRIT", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_STAT_SPIRIT, TOTAL_VALUE, float(enchant_amount), apply);
                            UpdateStatBuffMod(STAT_SPIRIT);
                            break;
                        case ITEM_MOD_STAMINA:
                            LOG_DEBUG("entities.player.items", "+ {} STAMINA", enchant_amount);
                            HandleStatFlatModifier(UNIT_MOD_STAT_STAMINA, TOTAL_VALUE, float(enchant_amount), apply);
                            UpdateStatBuffMod(STAT_STAMINA);
                            break;
                        case ITEM_MOD_DEFENSE_SKILL_RATING:
                            ApplyRatingMod(CR_DEFENSE_SKILL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} DEFENCE", enchant_amount);
                            break;
                        case  ITEM_MOD_DODGE_RATING:
                            ApplyRatingMod(CR_DODGE, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} DODGE", enchant_amount);
                            break;
                        case ITEM_MOD_PARRY_RATING:
                            ApplyRatingMod(CR_PARRY, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} PARRY", enchant_amount);
                            break;
                        case ITEM_MOD_BLOCK_RATING:
                            ApplyRatingMod(CR_BLOCK, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SHIELD_BLOCK", enchant_amount);
                            break;
                        case ITEM_MOD_HIT_MELEE_RATING:
                            ApplyRatingMod(CR_HIT_MELEE, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} MELEE_HIT", enchant_amount);
                            break;
                        case ITEM_MOD_HIT_RANGED_RATING:
                            ApplyRatingMod(CR_HIT_RANGED, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} RANGED_HIT", enchant_amount);
                            break;
                        case ITEM_MOD_HIT_SPELL_RATING:
                            ApplyRatingMod(CR_HIT_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_HIT", enchant_amount);
                            break;
                        case ITEM_MOD_CRIT_MELEE_RATING:
                            ApplyRatingMod(CR_CRIT_MELEE, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} MELEE_CRIT", enchant_amount);
                            break;
                        case ITEM_MOD_CRIT_RANGED_RATING:
                            ApplyRatingMod(CR_CRIT_RANGED, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} RANGED_CRIT", enchant_amount);
                            break;
                        case ITEM_MOD_CRIT_SPELL_RATING:
                            ApplyRatingMod(CR_CRIT_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_CRIT", enchant_amount);
                            break;
                            //                        Values from ITEM_STAT_MELEE_HA_RATING to ITEM_MOD_HASTE_RANGED_RATING are never used
                            //                        in Enchantments
                            //                        case ITEM_MOD_HIT_TAKEN_MELEE_RATING:
                            //                            ApplyRatingMod(CR_HIT_TAKEN_MELEE, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_HIT_TAKEN_RANGED_RATING:
                            //                            ApplyRatingMod(CR_HIT_TAKEN_RANGED, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_HIT_TAKEN_SPELL_RATING:
                            //                            ApplyRatingMod(CR_HIT_TAKEN_SPELL, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_CRIT_TAKEN_MELEE_RATING:
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_MELEE, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_CRIT_TAKEN_RANGED_RATING:
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_RANGED, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_CRIT_TAKEN_SPELL_RATING:
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_SPELL, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_HASTE_MELEE_RATING:
                            //                            ApplyRatingMod(CR_HASTE_MELEE, enchant_amount, apply);
                            //                            break;
                        case ITEM_MOD_HASTE_RANGED_RATING:
                            ApplyRatingMod(CR_HASTE_RANGED, enchant_amount, apply);
                            break;
                        case ITEM_MOD_HASTE_SPELL_RATING:
                            ApplyRatingMod(CR_HASTE_SPELL, enchant_amount, apply);
                            break;
                        case ITEM_MOD_HIT_RATING:
                            ApplyRatingMod(CR_HIT_MELEE, enchant_amount, apply);
                            ApplyRatingMod(CR_HIT_RANGED, enchant_amount, apply);
                            ApplyRatingMod(CR_HIT_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} HIT", enchant_amount);
                            break;
                        case ITEM_MOD_CRIT_RATING:
                            ApplyRatingMod(CR_CRIT_MELEE, enchant_amount, apply);
                            ApplyRatingMod(CR_CRIT_RANGED, enchant_amount, apply);
                            ApplyRatingMod(CR_CRIT_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} CRITICAL", enchant_amount);
                            break;
                            //                        Values ITEM_MOD_HIT_TAKEN_RATING and ITEM_MOD_CRIT_TAKEN_RATING are never used in Enchantment
                            //                        case ITEM_MOD_HIT_TAKEN_RATING:
                            //                            ApplyRatingMod(CR_HIT_TAKEN_MELEE, enchant_amount, apply);
                            //                            ApplyRatingMod(CR_HIT_TAKEN_RANGED, enchant_amount, apply);
                            //                            ApplyRatingMod(CR_HIT_TAKEN_SPELL, enchant_amount, apply);
                            //                            break;
                            //                        case ITEM_MOD_CRIT_TAKEN_RATING:
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_MELEE, enchant_amount, apply);
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_RANGED, enchant_amount, apply);
                            //                            ApplyRatingMod(CR_CRIT_TAKEN_SPELL, enchant_amount, apply);
                            //                            break;
                        case ITEM_MOD_RESILIENCE_RATING:
                            ApplyRatingMod(CR_CRIT_TAKEN_MELEE, enchant_amount, apply);
                            ApplyRatingMod(CR_CRIT_TAKEN_RANGED, enchant_amount, apply);
                            ApplyRatingMod(CR_CRIT_TAKEN_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} RESILIENCE", enchant_amount);
                            break;
                        case ITEM_MOD_HASTE_RATING:
                            ApplyRatingMod(CR_HASTE_MELEE, enchant_amount, apply);
                            ApplyRatingMod(CR_HASTE_RANGED, enchant_amount, apply);
                            ApplyRatingMod(CR_HASTE_SPELL, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} HASTE", enchant_amount);
                            break;
                        case ITEM_MOD_EXPERTISE_RATING:
                            ApplyRatingMod(CR_EXPERTISE, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} EXPERTISE", enchant_amount);
                            break;
                        case ITEM_MOD_ATTACK_POWER:
                            HandleStatFlatModifier(UNIT_MOD_ATTACK_POWER, TOTAL_VALUE, float(enchant_amount), apply);
                            HandleStatFlatModifier(UNIT_MOD_ATTACK_POWER_RANGED, TOTAL_VALUE, float(enchant_amount), apply);
                            LOG_DEBUG("entities.player.items", "+ {} ATTACK_POWER", enchant_amount);
                            break;
                        case ITEM_MOD_RANGED_ATTACK_POWER:
                            HandleStatFlatModifier(UNIT_MOD_ATTACK_POWER_RANGED, TOTAL_VALUE, float(enchant_amount), apply);
                            LOG_DEBUG("entities.player.items", "+ {} RANGED_ATTACK_POWER", enchant_amount);
                            break;
                            //                        case ITEM_MOD_FERAL_ATTACK_POWER:
                            //                            ApplyFeralAPBonus(enchant_amount, apply);
                            //                            LOG_DEBUG("entities.player.items", "+ {} FERAL_ATTACK_POWER", enchant_amount);
                            //                            break;
                        case ITEM_MOD_MANA_REGENERATION:
                            ApplyManaRegenBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} MANA_REGENERATION", enchant_amount);
                            break;
                        case ITEM_MOD_ARMOR_PENETRATION_RATING:
                            ApplyRatingMod(CR_ARMOR_PENETRATION, enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} ARMOR PENETRATION", enchant_amount);
                            break;
                        case ITEM_MOD_SPELL_POWER:
                            ApplySpellPowerBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_POWER", enchant_amount);
                            break;
                        case ITEM_MOD_HEALTH_REGEN:
                            ApplyHealthRegenBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} HEALTH_REGENERATION", enchant_amount);
                            break;
                        case ITEM_MOD_SPELL_PENETRATION:
                            ApplySpellPenetrationBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_PENETRATION", enchant_amount);
                            break;
                        case ITEM_MOD_BLOCK_VALUE:
                            HandleBaseModFlatValue(SHIELD_BLOCK_VALUE, float(enchant_amount), apply);
                            LOG_DEBUG("entities.player.items", "+ {} BLOCK_VALUE", enchant_amount);
                            break;
                        /// @deprecated item mods
                        case ITEM_MOD_SPELL_HEALING_DONE:
                            ApplySpellHealingBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_HEALING", enchant_amount);
                            break;
                        case ITEM_MOD_SPELL_DAMAGE_DONE:
                            ApplySpellDamageBonus(enchant_amount, apply);
                            LOG_DEBUG("entities.player.items", "+ {} SPELL_DAMAGE", enchant_amount);
                            break;
                        default:
                            break;
                    }
                    break;
                }
                case ITEM_ENCHANTMENT_TYPE_TOTEM:           // Shaman Rockbiter Weapon
                {
                    WeaponAttackType const attackType = Player::GetAttackBySlot(item->GetSlot());
                    if (attackType != MAX_ATTACK)
                        UpdateDamageDoneMods(attackType, apply ? -1 : slot);
                    break;
                }
                case ITEM_ENCHANTMENT_TYPE_USE_SPELL:
                    // processed in Player::CastItemUseSpell
                    break;
                case ITEM_ENCHANTMENT_TYPE_PRISMATIC_SOCKET:
                    // nothing do..
                    break;
                default:
                    LOG_ERROR("entities.player", "Unknown item enchantment (id = {}) display type: {}", enchant_id, enchant_display_type);
                    break;
            }                                               /*switch (enchant_display_type)*/
        }                                                   /*for*/
    }

    // visualize enchantment at player and equipped items
    // MW-DEV 66e-1 (66e design 6.1, the :5646 guard): a slot hidden in the field world shows no enchant, else a poison or oil on a hidden weapon
    // leaks a glow; PLAN-66e1 D1.2: while another world's look is in the fields, viewers shown another world's look get the slot again
    // Lane Core N-b: a broken item shows no enchant here either, so the field and GetWorldLookEntry (_GetLookEntryFor) agree
    bool const lookHidden = item->GivesNothing() || (item->GetSlot() < MW_APPEARANCE_SLOTS && GetAppliedLook(GetLookFieldWorld(), item->GetSlot()).hidden &&
        MWAppearance::GetHandler(GetLookFieldWorld()) && (MWAppearance::GetHandler(GetLookFieldWorld())->GetSlotMask() & (1u << item->GetSlot())));
    if (slot == PERM_ENCHANTMENT_SLOT)
        SetUInt16Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + (item->GetSlot() * 2), 0, apply && !lookHidden ? item->GetEnchantmentId(slot) : 0);

    if (slot == TEMP_ENCHANTMENT_SLOT)
        SetUInt16Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + (item->GetSlot() * 2), 1, apply && !lookHidden ? item->GetEnchantmentId(slot) : 0);

    if ((slot == PERM_ENCHANTMENT_SLOT || slot == TEMP_ENCHANTMENT_SLOT) && item->GetSlot() < MW_APPEARANCE_SLOTS && HasViewerPatchableLookFields())
        MarkLookFieldsForViewers(1u << item->GetSlot());

    if (apply_dur)
    {
        if (apply)
        {
            // set duration
            uint32 duration = item->GetEnchantmentDuration(slot);
            if (duration > 0)
                AddEnchantmentDuration(item, slot, duration);
        }
        else
        {
            // duration == 0 will remove EnchantDuration
            AddEnchantmentDuration(item, slot, 0);
        }
    }
}

void Player::UpdateSkillEnchantments(uint16 skill_id, uint16 curr_value, uint16 new_value)
{
    for (uint8 i = 0; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (m_items[i])
        {
            for (uint8 slot = 0; slot < MAX_ENCHANTMENT_SLOT; ++slot)
            {
                uint32 ench_id = m_items[i]->GetEnchantmentId(EnchantmentSlot(slot));
                if (!ench_id)
                    continue;

                SpellItemEnchantmentEntry const* Enchant = sSpellItemEnchantmentStore.LookupEntry(ench_id);
                if (!Enchant)
                    return;

                if (Enchant->requiredSkill == skill_id)
                {
                    // Checks if the enchantment needs to be applied or removed
                    if (curr_value < Enchant->requiredSkillValue && new_value >= Enchant->requiredSkillValue)
                        ApplyEnchantment(m_items[i], EnchantmentSlot(slot), true);
                    else if (new_value < Enchant->requiredSkillValue && curr_value >= Enchant->requiredSkillValue)
                        ApplyEnchantment(m_items[i], EnchantmentSlot(slot), false);
                }

                // If we're dealing with a gem inside a prismatic socket we need to check the prismatic socket requirements
                // rather than the gem requirements itself. If the socket has no color it is a prismatic socket.
                if ((slot == SOCK_ENCHANTMENT_SLOT || slot == SOCK_ENCHANTMENT_SLOT_2 || slot == SOCK_ENCHANTMENT_SLOT_3)
                    && !m_items[i]->GetTemplate()->Socket[slot - SOCK_ENCHANTMENT_SLOT].Color)
                {
                    SpellItemEnchantmentEntry const* pPrismaticEnchant = sSpellItemEnchantmentStore.LookupEntry(m_items[i]->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT));

                    if (pPrismaticEnchant && pPrismaticEnchant->requiredSkill == skill_id)
                    {
                        if (curr_value < pPrismaticEnchant->requiredSkillValue && new_value >= pPrismaticEnchant->requiredSkillValue)
                            ApplyEnchantment(m_items[i], EnchantmentSlot(slot), true);
                        else if (new_value < pPrismaticEnchant->requiredSkillValue && curr_value >= pPrismaticEnchant->requiredSkillValue)
                            ApplyEnchantment(m_items[i], EnchantmentSlot(slot), false);
                    }
                }
            }
        }
    }
}

void Player::SendEnchantmentDurations()
{
    for (EnchantDurationList::const_iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end(); ++itr)
    {
        GetSession()->SendItemEnchantTimeUpdate(GetGUID(), itr->item->GetGUID(), itr->slot, uint32(itr->leftduration) / 1000);
    }
}

void Player::UpdateEnchantmentDurations()
{
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end(); ++itr)
    {
        itr->item->SetEnchantmentDuration(itr->slot, itr->leftduration, this);
    }
}

void Player::SendItemDurations()
{
    for (ItemDurationList::const_iterator itr = m_itemDuration.begin(); itr != m_itemDuration.end(); ++itr)
    {
        (*itr)->SendTimeUpdate(this);
    }
}

void Player::SendNewItem(Item* item, uint32 count, bool received, bool created, bool broadcast, bool sendChatMessage)
{
    if (!item)                                               // prevent crash
        return;

    // last check 2.0.10
    WorldPacket data(SMSG_ITEM_PUSH_RESULT, (8 + 4 + 4 + 4 + 1 + 4 + 4 + 4 + 4 + 4));
    data << GetGUID();                                      // player GUID
    data << uint32(received);                               // 0=looted, 1=from npc
    data << uint32(created);                                // 0=received, 1=created
    data << uint32(sendChatMessage);                        // bool print message to chat
    data << uint8(item->GetBagSlot());                      // bagslot
    // item slot, but when added to stack: 0xFFFFFFFF
    data << uint32((item->GetCount() == count) ? item->GetSlot() : -1);
    data << uint32(item->GetEntry());                       // item id
    data << uint32(item->GetItemSuffixFactor());            // SuffixFactor
    data << int32(item->GetItemRandomPropertyId());         // random item property id
    data << uint32(count);                                  // count of items
    data << uint32(GetItemCount(item->GetEntry()));         // count of items in inventory

    if (broadcast && GetGroup())
        GetGroup()->BroadcastPacket(&data, true);
    else
        SendDirectMessage(&data);
}

/*********************************************************/
/***                   LOAD SYSTEM                     ***/
/*********************************************************/

void Player::Initialize(ObjectGuid::LowType guid)
{
    Object::_Create(guid, 0, HighGuid::Player);
}

void Player::_LoadDeclinedNames(PreparedQueryResult result)
{
    if (!result)
        return;

    delete m_declinedname;
    m_declinedname = new DeclinedName;
    for (uint8 i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
        m_declinedname->name[i] = (*result)[i].Get<std::string>();
}

void Player::_LoadArenaTeamInfo()
{
    memset((void*)&m_uint32Values[PLAYER_FIELD_ARENA_TEAM_INFO_1_1], 0, sizeof(uint32) * MAX_ARENA_SLOT * ARENA_TEAM_END);

    for (auto const& itr : ArenaTeam::ArenaSlotByType)
        if (uint32 arenaTeamId = sCharacterCache->GetCharacterArenaTeamIdByGuid(GetGUID(), itr.second))
        {
            ArenaTeam* arenaTeam = sArenaTeamMgr->GetArenaTeamById(arenaTeamId);
            if (!arenaTeam)
            {
                LOG_ERROR("bg.arena", "Player::_LoadArenaTeamInfo: Team with ID {} not found.", arenaTeamId);
                continue;
            }
            ArenaTeamMember const* member = arenaTeam->GetMember(GetGUID());
            if (!member)
            {
                LOG_ERROR("bg.arena", "Player::_LoadArenaTeamInfo: No members in the arena team ({}) was found.", arenaTeamId);
                continue;
            }
            uint8 slot = itr.second;

            SetArenaTeamInfoField(slot, ARENA_TEAM_ID, arenaTeamId);
            SetArenaTeamInfoField(slot, ARENA_TEAM_TYPE, arenaTeam->GetType());
            SetArenaTeamInfoField(slot, ARENA_TEAM_MEMBER, (arenaTeam->GetCaptain() == GetGUID()) ? 0 : 1);
            SetArenaTeamInfoField(slot, ARENA_TEAM_GAMES_WEEK, member->WeekGames);
            SetArenaTeamInfoField(slot, ARENA_TEAM_GAMES_SEASON, member->SeasonGames);
            SetArenaTeamInfoField(slot, ARENA_TEAM_WINS_SEASON, member->SeasonWins);
            SetArenaTeamInfoField(slot, ARENA_TEAM_PERSONAL_RATING, member->PersonalRating);
        }
}

void Player::_LoadEquipmentSets(PreparedQueryResult result)
{
    // SetQuery(PLAYER_LOGIN_QUERY_LOADEQUIPMENTSETS,   "SELECT setguid, setindex, name, iconname, item0, item1, item2, item3, item4, item5, item6, item7, item8, item9, item10, item11, item12, item13, item14, item15, item16, item17, item18 FROM character_equipmentsets WHERE guid = '{}' ORDER BY setindex", m_guid.GetCounter());
    if (!result)
        return;

    uint32 count = 0;
    do
    {
        Field* fields = result->Fetch();
        EquipmentSet eqSet;

        eqSet.Guid      = fields[0].Get<uint64>();
        uint8 index    = fields[1].Get<uint8>();
        eqSet.Name      = fields[2].Get<std::string>();
        eqSet.IconName  = fields[3].Get<std::string>();
        eqSet.IgnoreMask = fields[4].Get<uint32>();
        eqSet.state     = EQUIPMENT_SET_UNCHANGED;

        for (uint32 i = 0; i < EQUIPMENT_SLOT_END; ++i)
            eqSet.Items[i] = ObjectGuid::Create<HighGuid::Item>(fields[5 + i].Get<uint32>());

        m_EquipmentSets[index] = eqSet;

        ++count;

        if (count >= MAX_EQUIPMENT_SET_INDEX)                // client limit
            break;
    } while (result->NextRow());
}

void Player::_LoadEntryPointData(PreparedQueryResult result)
{
    if (!result)
        return;

    Field* fields = result->Fetch();
    m_entryPointData.joinPos = WorldLocation(fields[4].Get<uint32>(),  // Map
                                             fields[0].Get<float>(),   // X
                                             fields[1].Get<float>(),   // Y
                                             fields[2].Get<float>(),   // Z
                                             fields[3].Get<float>());  // Orientation

    m_entryPointData.taxiPath[0] = fields[5].Get<uint32>();
    m_entryPointData.taxiPath[1] = fields[6].Get<uint32>();
    m_entryPointData.mountSpell = fields[7].Get<uint32>();
}

bool Player::LoadPositionFromDB(uint32& mapid, float& x, float& y, float& z, float& o, bool& in_flight, ObjectGuid::LowType guid)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_POSITION);
    stmt->SetData(0, guid);
    PreparedQueryResult result = CharacterDatabase.Query(stmt);

    if (!result)
        return false;

    Field* fields = result->Fetch();

    x = fields[0].Get<float>();
    y = fields[1].Get<float>();
    z = fields[2].Get<float>();
    o = fields[3].Get<float>();
    mapid = fields[4].Get<uint16>();
    in_flight = !fields[5].Get<std::string>().empty();

    return true;
}

void Player::SetHomebind(WorldLocation const& loc, uint32 areaId)
{
    loc.GetPosition(m_homebindX, m_homebindY, m_homebindZ);
    m_homebindMapId = loc.GetDataMapId();   // MergedWorlds (MW-DEV A1b, astral; plan A1b item 5, 17a D451): a homebind is a data id
    m_homebindAreaId = areaId;

    // update sql homebind
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_PLAYER_HOMEBIND);
    stmt->SetData(0, m_homebindMapId);
    stmt->SetData(1, m_homebindAreaId);
    stmt->SetData (2, m_homebindX);
    stmt->SetData (3, m_homebindY);
    stmt->SetData (4, m_homebindZ);
    stmt->SetData(5, GetGUID().GetRawValue());
    CharacterDatabase.Execute(stmt);
}

bool Player::isBeingLoaded() const
{
    return GetSession()->PlayerLoading();
}

bool Player::LoadFromDB(ObjectGuid playerGuid, CharacterDatabaseQueryHolder const& holder)
{
    ////                                                     0     1        2     3     4        5      6    7      8     9    10    11         12         13           14         15         16
    //QueryResult* result = CharacterDatabase.Query("SELECT guid, account, name, race, class, gender, level, xp, money, skin, face, hairStyle, hairColor, facialStyle, bankSlots, restState, playerFlags, "
    // 17          18          19          20   21           22        23        24         25         26          27           28                 29
    //"position_x, position_y, position_z, map, orientation, taximask, cinematic, totaltime, leveltime, rest_bonus, logout_time, is_logout_resting, resettalents_cost, "
    // 30                 31       32       33       34       35         36           37             38        39    40      41                 42         43
    //"resettalents_time, trans_x, trans_y, trans_z, trans_o, transguid, extra_flags, stable_slots, at_login, zone, online, death_expire_time, taxi_path, instance_mode_mask, "
    // 44           45                46                 47                    48          49          50              51           52               53              54
    //"arenaPoints, totalHonorPoints, todayHonorPoints, yesterdayHonorPoints, totalKills, todayKills, yesterdayKills, chosenTitle, knownCurrencies, watchedFaction, drunk, "
    // 55      56      57      58      59      60      61      62      63           64                 65                 66             67              68      69
    //"health, power1, power2, power3, power4, power5, power6, power7, instance_id, talentGroupsCount, activeTalentGroup, exploredZones, equipmentCache, ammoId, knownTitles,
    // 70          71               72            73                     74
    //"actionBars, grantableLevels, innTriggerId, extraBonusTalentCount, UNIX_TIMESTAMP(creation_date) FROM characters WHERE guid = '{}'", guid);
    PreparedQueryResult result = holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_FROM);

    if (!result)
    {
        LOG_ERROR("entities.player", "Player ({}) not found in table `characters`, can't load. ", playerGuid.ToString());
        return false;
    }

    Field* fields = result->Fetch();

    uint32 dbAccountId = fields[1].Get<uint32>();

    // check if the character's account in the db and the logged in account match.
    // player should be able to load/delete character only with correct account!
    if (dbAccountId != GetSession()->GetAccountId())
    {
        LOG_ERROR("entities.player", "Player ({}) loading from wrong account (is: {}, should be: {})", playerGuid.ToString(), GetSession()->GetAccountId(), dbAccountId);
        return false;
    }

    if (holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_BANNED))
    {
        LOG_ERROR("entities.player", "Player ({}) is banned, can't load.", playerGuid.ToString());
        return false;
    }

    uint64 guid = playerGuid.GetRawValue();

    Object::_Create(playerGuid);

    m_name = fields[2].Get<std::string>();

    // check name limitations
    uint8 nameResult = ObjectMgr::CheckPlayerName(m_name);
    if (nameResult != CHAR_NAME_SUCCESS &&
        !(nameResult == CHAR_NAME_RESERVED && GetSession()->HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RESERVEDNAME)))
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
        stmt->SetData(0, uint16(AT_LOGIN_RENAME));
        stmt->SetData(1, guid);
        CharacterDatabase.Execute(stmt);
        return false;
    }

    uint8 Gender = fields[5].Get<uint8>();
    if (!IsValidGender(Gender))
    {
        LOG_ERROR("entities.player", "Player (GUID: {}) has wrong gender ({}), can't be loaded.", guid, Gender);
        return false;
    }

    // MergedWorlds class system, stage 5b (chunk 5b.1, research 10 section 7.4 item 2, D74): the class byte is settled before anything reads it.
    // A mw_character row whose Primary is of another world names it (its stand-in, Player::_ResolveLoginPrimary), and one that cannot be resolved
    // refuses the login here, before anything is written; with no row or a WoW Primary it is characters.class, as always
    std::vector<MWClassRecordRow> classRecords = _ReadClassRecords(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_CLASSES));
    MWLoginPrimary loginPrimary;
    if (!_ResolveLoginPrimary(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER), classRecords, fields[3].Get<uint8>(), fields[4].Get<uint8>(), loginPrimary))
        return false;
    uint8 const classByte = loginPrimary.otherWorld ? loginPrimary.classByte : fields[4].Get<uint8>();
    m_mwClassByteIsStandIn = loginPrimary.otherWorld;

    // overwrite some data fields
    uint32 bytes0 = 0;
    bytes0 |= fields[3].Get<uint8>();                         // race
    bytes0 |= classByte << 8;                                 // class
    bytes0 |= Gender << 16;                                 // gender
    SetUInt32Value(UNIT_FIELD_BYTES_0, bytes0);

    m_realRace = fields[3].Get<uint8>(); // set real race
    m_race = fields[3].Get<uint8>(); // set real race

    SetUInt32Value(UNIT_FIELD_LEVEL, fields[6].Get<uint8>());
    SetUInt32Value(PLAYER_XP, fields[7].Get<uint32>());

    if (!_LoadIntoDataField(fields[66].Get<std::string>(), PLAYER_EXPLORED_ZONES_1, PLAYER_EXPLORED_ZONES_SIZE))
    {
        LOG_WARN("entities.player.loading", "Player::LoadFromDB: Player ({}) has invalid exploredzones data ({}). Forcing partial load.", guid, fields[66].Get<std::string_view>());
    }

    if (!_LoadIntoDataField(fields[69].Get<std::string>(), PLAYER__FIELD_KNOWN_TITLES, KNOWN_TITLES_SIZE * 2))
    {
        LOG_WARN("entities.player.loading", "Player::LoadFromDB: Player ({}) has invalid knowntitles mask ({}). Forcing partial load.", guid, fields[69].Get<std::string_view>());
    }

    SetObjectScale(1.0f);
    SetFloatValue(UNIT_FIELD_HOVERHEIGHT, 1.0f);

    // load character creation date, relevant for achievements of type average
    SetCreationTime(fields[74].Get<Seconds>());

    // load achievements before anything else to prevent multiple gains for the same achievement/criteria on every loading (as loading does call UpdateAchievementCriteria)
    m_achievementMgr->LoadFromDB(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACHIEVEMENTS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_CRITERIA_PROGRESS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_OFFLINE_ACHIEVEMENTS_UPDATES));

    uint32 money = fields[8].Get<uint32>();
    if (money > MAX_MONEY_AMOUNT)
        money = MAX_MONEY_AMOUNT;
    SetMoney(money);

    SetByteValue(PLAYER_BYTES, 0, fields[9].Get<uint8>());
    SetByteValue(PLAYER_BYTES, 1, fields[10].Get<uint8>());
    SetByteValue(PLAYER_BYTES, 2, fields[11].Get<uint8>());
    SetByteValue(PLAYER_BYTES, 3, fields[12].Get<uint8>());
    SetByteValue(PLAYER_BYTES_2, 0, fields[13].Get<uint8>());
    SetByteValue(PLAYER_BYTES_2, 2, fields[14].Get<uint8>());
    SetByteValue(PLAYER_BYTES_2, 3, fields[15].Get<uint8>());
    SetByteValue(PLAYER_BYTES_3, 0, fields[5].Get<uint8>());
    SetByteValue(PLAYER_BYTES_3, 1, fields[54].Get<uint8>());
    ReplaceAllPlayerFlags((PlayerFlags)fields[16].Get<uint32>());

    RemovePlayerFlag(PLAYER_FLAGS_NO_PLAY_TIME);
    RemovePlayerFlag(PLAYER_FLAGS_PARTIAL_PLAY_TIME);

    if (GetSession()->IsAffectedByCAIS())
    {
        Seconds const accountPlayedTime = GetSession()->GetConsecutivePlayTime(GameTime::GetGameTime());

        if (accountPlayedTime >= PLAY_TIME_LIMIT_FULL)
            SetPlayerFlag(PLAYER_FLAGS_NO_PLAY_TIME);
        else if (accountPlayedTime >= PLAY_TIME_LIMIT_PARTIAL)
            SetPlayerFlag(PLAYER_FLAGS_PARTIAL_PLAY_TIME);
    }

    SetInt32Value(PLAYER_FIELD_WATCHED_FACTION_INDEX, fields[53].Get<uint32>());

    SetUInt64Value(PLAYER_FIELD_KNOWN_CURRENCIES, fields[52].Get<uint64>());

    // MW-DEV R8a-5 (W6): PLAYER_AMMO_ID never holds an opted-in world's ammunition (Player::IsClassAmmunition); a saved one (from before its world
    // opted in) is cleared here, and the next save writes 0.  With no world opting in this is the stock line
    uint32 savedAmmoId = fields[68].Get<uint32>();
    if (savedAmmoId && IsClassAmmunition(sObjectMgr->GetItemTemplate(savedAmmoId)))
    {
        LOG_INFO("server.mwclass", "Player::LoadFromDB: player {} ({}): the saved ammunition {} is an opted-in world's (equipment group 21): PLAYER_AMMO_ID cleared",
            GetName(), GetGUID().GetCounter(), savedAmmoId);
        savedAmmoId = 0;
    }
    SetUInt32Value(PLAYER_AMMO_ID, savedAmmoId);

    // set which actionbars the client has active - DO NOT REMOVE EVER AGAIN (can be changed though, if it does change fieldwise)
    SetByteValue(PLAYER_FIELD_BYTES, 2, fields[70].Get<uint8>());

    InitDisplayIds();

    // cleanup inventory related item value fields (its will be filled correctly in _LoadInventory)
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        SetGuidValue(GetInventorySlotUpdateField(slot), ObjectGuid::Empty);
        SetVisibleItemSlot(slot, nullptr);

        delete m_items[slot];
        m_items[slot] = nullptr;
    }

    LOG_DEBUG("entities.player.loading", "Load Basic value of player {} is: ", m_name);
    outDebugValues();

    //Need to call it to initialize m_team (m_team can be calculated from race)
    //Other way is to saves m_team into characters table.
    SetFactionForRace(getRace(true));

    // pussywizard: create empty instance bind containers if necessary
    sInstanceSaveMgr->PlayerCreateBoundInstancesMaps(playerGuid);

    // load home bind and check in same time class/race pair, it used later for restore broken positions
    if (!_LoadHomeBind(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_HOME_BIND)))
        return false;

    InitPrimaryProfessions();                               // to max set before any spell loaded

    // MergedWorlds research 18 chunks 18.3 and 18.14: the identities and the last position in each world, before the position below (chunk 18.19
    // replaces the position with a world's own here) and before the class set (the class gate reads each world's gender)
    _LoadIdentities(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_IDENTITIES));
    _LoadWorldPositions(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_POSITIONS));

    // init saved position, and fix it later if problematic
    int32 transLowGUID = fields[35].Get<int32>();
    Relocate(fields[17].Get<float>(), fields[18].Get<float>(), fields[19].Get<float>(), fields[21].Get<float>());
    uint32 mapId = fields[20].Get<uint16>();
    uint32 instanceId = fields[63].Get<uint32>();

    // MergedWorlds (MW-DEV A1a, astral; plan Rev 1 item 12, A1b item 7): a character saved on an astral twin (characters.map >= 10000) whose
    // world's astral plane is closed, or that has no astral access, loads on the physical map (its data id), same place, no instance; before the
    // login identity below, so its S* is folded too.  The class set loads later (_LoadClassSet), so the access bit is read here from the same
    // mw_character result (field 7, flags; no row: no bit) and kept for HasAstralAccess until then; the session's security counts too
    if (PreparedQueryResult mwCharacter = holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER))
        m_mwLoginCharacterFlags = mwCharacter->Fetch()[7].Get<uint32>();
    if (MapWorlds::IsAstralMap(mapId) && !CanEnterAstralMap(mapId))
    {
        LOG_INFO("server.mwastral", "Player::LoadFromDB: player {} ({}) was saved on astral map {}, {}: loads on map {}", GetName(), GetGUID().GetCounter(), mapId,
            !MapWorlds::IsPlaneOpen(MapWorlds::GetWorldOfMap(mapId), MAP_PLANE_ASTRAL) ? "whose plane is closed"
            : IsAstralClientGuarded() ? "with a client session (client guard until A2)" : "and has no astral access", MapWorlds::GetDataMapId(mapId));
        mapId = MapWorlds::GetDataMapId(mapId);
        instanceId = 0;
    }

    uint32 dungeonDiff = fields[43].Get<uint8>() & 0x0F;
    if (dungeonDiff >= MAX_DUNGEON_DIFFICULTY)
        dungeonDiff = DUNGEON_DIFFICULTY_NORMAL;
    uint32 raidDiff = (fields[43].Get<uint8>() >> 4) & 0x0F;
    if (raidDiff >= MAX_RAID_DIFFICULTY)
        raidDiff = RAID_DIFFICULTY_10MAN_NORMAL;
    SetDungeonDifficulty(Difficulty(dungeonDiff));          // may be changed in _LoadGroup
    SetRaidDifficulty(Difficulty(raidDiff));                // may be changed in _LoadGroup

    std::string taxi_nodes = fields[42].Get<std::string>();

    auto RelocateToHomebind = [this, &mapId, &instanceId]() { mapId = m_homebindMapId; instanceId = 0; Relocate(m_homebindX, m_homebindY, m_homebindZ); };

    _LoadGroup();

    _LoadArenaTeamInfo();

    SetArenaPoints(fields[44].Get<uint32>());

    SetHonorPoints(fields[45].Get<uint32>());
    SetUInt32Value(PLAYER_FIELD_TODAY_CONTRIBUTION, fields[46].Get<uint32>());
    SetUInt32Value(PLAYER_FIELD_YESTERDAY_CONTRIBUTION, fields[47].Get<uint32>());
    SetUInt32Value(PLAYER_FIELD_LIFETIME_HONORABLE_KILLS, fields[48].Get<uint32>());
    SetUInt16Value(PLAYER_FIELD_KILLS, 0, fields[49].Get<uint16>());
    SetUInt16Value(PLAYER_FIELD_KILLS, 1, fields[50].Get<uint16>());

    _LoadInstanceTimeRestrictions(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_INSTANCE_LOCK_TIMES));
    _LoadEntryPointData(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ENTRY_POINT));
    // MW-DEV A1b review M1: a battleground entry point on an astral twin (SetEntryPoint stores true ids) folds by the same rule as the saved map
    // above (plane open and access; a client session never, until A2), before the battleground branch below and the login identity (S*) read it,
    // so no login lands on, or makes the Map of, a twin closed to the character
    if (uint32 const entryMap = m_entryPointData.joinPos.GetMapId(); MapWorlds::IsAstralMap(entryMap) && !CanEnterAstralMap(entryMap))
    {
        LOG_INFO("server.mwastral", "Player::LoadFromDB: player {} ({}) has its battleground entry point on astral map {}, closed to it: map {}", GetName(),
            GetGUID().GetCounter(), entryMap, MapWorlds::GetDataMapId(entryMap));
        m_entryPointData.joinPos.m_mapId = MapWorlds::GetDataMapId(entryMap);
    }

    // MW-DEV 18.19b1: a login by world identity replaces the position here (PlayerLoginIdentity.cpp): S* is read from the entry point and the
    // flight loaded above, and the locals below become the identity world's spot
    _ApplyLoginIdentity(fields[38].Get<uint16>(), mapId, instanceId, transLowGUID, taxi_nodes);

    GetSession()->SetPlayer(this);
    MapEntry const* mapEntry = sMapStore.LookupEntry(mapId);

    Map* map = nullptr;

    // pussywizard: group changed difficulty when player was offline, teleport to the enterance of new difficulty
    if (mapEntry && ((mapEntry->IsNonRaidDungeon() && dungeonDiff != GetDungeonDifficulty()) || (mapEntry->IsRaid() && raidDiff != GetRaidDifficulty())))
    {
        bool fixed = false;
        if (uint32 destInstId = sInstanceSaveMgr->PlayerGetDestinationInstanceId(this, mapId, GetDifficulty(mapEntry->IsRaid())))
        {
            instanceId = destInstId;
            if (AreaTriggerTeleport const* at = sObjectMgr->GetMapEntranceTrigger(mapId))
            {
                Relocate(at->target_X, at->target_Y, at->target_Z, at->target_Orientation);
                fixed = true;
            }
        }
        if (!fixed)
        {
            RelocateToHomebind();
            mapEntry = sMapStore.LookupEntry(mapId);
        }
    }

    if (!mapEntry || !IsPositionValid())
    {
        LOG_ERROR("entities.player", "Player (guidlow {}) have invalid coordinates (MapId: {} X: {} Y: {} Z: {} O: {}). Teleport to default race/class locations.", guid, mapId, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
        RelocateToHomebind();
    }
        // Player was saved in Arena or Bg
    else if (mapEntry->IsBattlegroundOrArena())
    {
        // xinef: resurrect player, cant log in dead without corpse
        {
            if (HasSpiritOfRedemptionAura())
                RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
            if (!IsAlive())
                ResurrectPlayer(1.0f);
        }

        WorldLocation const& _loc = GetEntryPoint();
        mapId = _loc.GetMapId();
        instanceId = 0;

        if (mapId == MAPID_INVALID)
        {
            RelocateToHomebind();
        }
        else
        {
            Relocate(&_loc);

            // xinef: restore taxi flight from entry point data
            if (m_entryPointData.HasTaxiPath())
            {
                m_taxi.AddTaxiDestination(m_entryPointData.taxiPath[0]);
                m_taxi.AddTaxiDestination(m_entryPointData.taxiPath[1]);
                m_entryPointData.ClearTaxiPath();
            }
        }
    }
        // currently we do not support transport in bg
    else if (transLowGUID != 0)
    {
        // transLowGUID > 0 ---> motion transport guid
        // transLowGUID < 0 ---> static transport spawn id
        Transport* transGO = nullptr;
        if (transLowGUID > 0)
        {
            ObjectGuid transGUID = ObjectGuid::Create<HighGuid::Mo_Transport>(transLowGUID);
            transGO = HashMapHolder<MotionTransport>::Find(transGUID);
        }
        else
        {
            map = sMapMgr->CreateMap(mapId, this);
            if (map)
            {
                auto bounds = map->GetGameObjectBySpawnIdStore().equal_range(std::abs(transLowGUID));
                if (bounds.first != bounds.second)
                    transGO = bounds.first->second->ToTransport();
            }
        }

        // pussywizard: must be on map, for one world tick transport is not in map and has old GetMapId(), player would be added to old map and to the transport, multithreading crashfix
        if (transGO && transGO->IsInWorld() && transGO->FindMap())
            m_transport = transGO;

        if (m_transport)
        {
            float x = fields[31].Get<float>(), y = fields[32].Get<float>(), z = fields[33].Get<float>(), o = fields[34].Get<float>();
            m_movementInfo.transport.guid = m_transport->GetGUID();
            m_movementInfo.transport.pos.Relocate(x, y, z, o);
            m_transport->CalculatePassengerPosition(x, y, z, &o);

            if (!Acore::IsValidMapCoord(x, y, z, o) || std::fabs(m_movementInfo.transport.pos.GetPositionX()) > 75.0f || std::fabs(m_movementInfo.transport.pos.GetPositionY()) > 75.0f || std::fabs(m_movementInfo.transport.pos.GetPositionZ()) > 75.0f)
            {
                m_transport = nullptr;
                m_movementInfo.transport.Reset();
                m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
                RelocateToHomebind();
            }
            else
            {
                Relocate(x, y, z, o);
                mapId = m_transport->GetMapId();
                m_transport->AddPassenger(this);
                AddUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
            }
        }
        else
        {
            bool fixed = false;
            if (mapEntry->Instanceable())
                if (AreaTriggerTeleport const* at = sObjectMgr->GetMapEntranceTrigger(mapId))
                {
                    fixed = true;
                    Relocate(at->target_X, at->target_Y, at->target_Z, at->target_Orientation);
                }
            if (!fixed)
            RelocateToHomebind();
        }
    }
        // currently we do not support taxi in instance
    else if (!taxi_nodes.empty())
    {
        instanceId = 0;
        if (!m_taxi.LoadTaxiDestinationsFromString(taxi_nodes, GetTeamId(true)))
        {
            // xinef: could no load valid data for taxi, relocate to homebind and clear
            m_taxi.ClearTaxiDestinations();
            RelocateToHomebind();
        }
    }

    // Map could be changed before
    mapEntry = sMapStore.LookupEntry(mapId);
    // client without expansion support
    if (mapEntry)
    {
        if (GetSession()->Expansion() < mapEntry->Expansion())
        {
            LOG_DEBUG("entities.player.loading", "Player {} using client without required expansion tried login at non accessible map {}", GetName(), mapId);
            RelocateToHomebind();
        }

        // check whether player was unbound or is bound to another instance
        if (instanceId)
        {
            InstanceSave* save = sInstanceSaveMgr->PlayerGetInstanceSave(GetGUID(), mapId, GetDifficulty(mapEntry->IsRaid()));
            if (!save || save->GetInstanceId() != instanceId)
                instanceId = 0;
        }
    }

    // if the player is in an instance and it has been reset in the meantime teleport him to the entrance
    if ((instanceId && !sInstanceSaveMgr->GetInstanceSave(instanceId) && !mapEntry->IsBattlegroundOrArena()) || (!instanceId && mapEntry->IsDungeon()))
    {
        AreaTriggerTeleport const* at = sObjectMgr->GetMapEntranceTrigger(mapId);
        if (at)
            Relocate(at->target_X, at->target_Y, at->target_Z, at->target_Orientation);
        else
            RelocateToHomebind();
    }

    // MW-DEV A1b review M2, UNTIL A2 (MWAstralClientGuard): the login backstop.  Whatever set mapId last (a fix-up, a transport, the login
    // identity), a client session is never placed on an astral id: the data map, same place, no instance (an instanced one: the homebind)
    if (mapId >= MAP_ASTRAL_ID_OFFSET && IsAstralClientGuarded())
    {
        uint32 const guardedMap = mapId;
        if (m_transport)
        {
            m_transport->RemovePassenger(this);
            m_transport = nullptr;
            m_movementInfo.transport.Reset();
            m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
        }
        map = nullptr;
        instanceId = 0;
        MapEntry const* dataEntry = MapWorlds::IsAstralMap(mapId) ? sMapStore.LookupEntry(MapWorlds::GetDataMapId(mapId)) : nullptr;
        if (dataEntry && !dataEntry->Instanceable())
            mapId = MapWorlds::GetDataMapId(mapId);
        else
            RelocateToHomebind();
        LOG_INFO("server.mwastral", "Player::LoadFromDB: client guard (until A2): player {} ({}) was to log in on map {}: map {}", GetName(), GetGUID().GetCounter(),
            guardedMap, mapId);
    }

    // NOW player must have valid map
    // load the player's map here if it's not already loaded
    if (!map)
        map = sMapMgr->CreateMap(mapId, this);

    if (!map)
    {
        instanceId = 0;
        AreaTriggerTeleport const* at = sObjectMgr->GetGoBackTrigger(mapId);
        if (at)
        {
            LOG_ERROR("entities.player", "Player (guidlow {}) is teleported to gobacktrigger (Map: {} X: {} Y: {} Z: {} O: {}).", guid, mapId, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
            Relocate(at->target_X, at->target_Y, at->target_Z, GetOrientation());
            mapId = at->target_mapId;
        }
        else
        {
            LOG_ERROR("entities.player", "Player (guidlow {}) is teleported to home (Map: {} X: {} Y: {} Z: {} O: {}).", guid, mapId, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
            RelocateToHomebind();
        }

        map = sMapMgr->CreateMap(mapId, this);
        if (!map)
        {
            PlayerInfo const* info = sObjectMgr->GetPlayerInfo(getRace(true), getClass());
            mapId = info->mapId;
            Relocate(info->positionX, info->positionY, info->positionZ, 0.0f);
            LOG_ERROR("entities.player", "Player (guidlow {}) have invalid coordinates (X: {} Y: {} Z: {} O: {}). Teleport to default race/class locations.", guid, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
            map = sMapMgr->CreateMap(mapId, this);
            if (!map)
            {
                LOG_ERROR("entities.player", "Player (guidlow {}) has invalid default map coordinates (X: {} Y: {} Z: {} O: {}). or instance couldn't be created", guid, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
                return false;
            }
        }
    }

    SetMap(map);
    _CheckLoginIdentityMap();                               // MW-DEV 18.19b1: a stock fix-up that left the identity world sends it back to S*
    StoreRaidMapDifficulty();

    UpdatePositionData();

    SaveRecallPosition();

    time_t now = GameTime::GetGameTime().count();
    time_t logoutTime = time_t(fields[27].Get<uint32>());

    // since last logout (in seconds)
    uint32 time_diff = uint32(now - logoutTime); //uint64 is excessive for a time_diff in seconds.. uint32 allows for 136~ year difference.

    // randomize first save time in range [CONFIG_INTERVAL_SAVE] around [CONFIG_INTERVAL_SAVE]
    // this must help in case next save after mass player load after server startup
    m_nextSave = urand(m_nextSave / 2, m_nextSave * 3 / 2);

    // set value, including drunk invisibility detection
    // calculate sobering. after 15 minutes logged out, the player will be sober again
    uint8 newDrunkValue = 0;
    if (time_diff < uint32(GetDrunkValue()) * 9)
        newDrunkValue = GetDrunkValue() - time_diff / 9;

    SetDrunkValue(newDrunkValue);

    m_cinematic = fields[23].Get<uint8>();
    m_Played_time[PLAYED_TIME_TOTAL] = fields[24].Get<uint32>();
    m_Played_time[PLAYED_TIME_LEVEL] = fields[25].Get<uint32>();

    m_resetTalentsCost = fields[29].Get<uint32>();
    m_resetTalentsTime = time_t(fields[30].Get<uint32>());

    m_taxi.LoadTaxiMask(fields[22].Get<std::string_view>());            // must be before InitTaxiNodesForLevel

    uint32 extraflags = fields[36].Get<uint16>();

    // Mirror before the gate below so saved bits survive when the gate
    // skips effect application; otherwise the next SaveToDB writes 0
    // over them.
    m_ExtraFlags = extraflags;

    _LoadPetStable(fields[37].Get<uint8>(), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_PET_SLOTS));

    m_atLoginFlags = fields[38].Get<uint16>();

    if (HasAtLoginFlag(AT_LOGIN_RENAME))
    {
        LOG_ERROR("entities.player", "Player {} tried to login while forced to rename, can't load.'", GetGUID().ToString());
        return false;
    }

    // Honor system
    // Update Honor kills data
    m_lastHonorUpdateTime = logoutTime;
    UpdateHonorFields();

    m_deathExpireTime = time_t(fields[41].Get<uint32>());

    if (m_deathExpireTime > now + MAX_DEATH_COUNT * DEATH_EXPIRE_STEP)
        m_deathExpireTime = now + MAX_DEATH_COUNT * DEATH_EXPIRE_STEP - 1;

    // clear channel spell data (if saved at channel spell casting)
    SetGuidValue(UNIT_FIELD_CHANNEL_OBJECT, ObjectGuid::Empty);
    SetUInt32Value(UNIT_CHANNEL_SPELL, 0);

    // clear charm/summon related fields
    SetOwnerGUID(ObjectGuid::Empty);
    SetGuidValue(UNIT_FIELD_CHARMEDBY, ObjectGuid::Empty);
    SetGuidValue(UNIT_FIELD_CHARM, ObjectGuid::Empty);
    SetGuidValue(UNIT_FIELD_SUMMON, ObjectGuid::Empty);
    SetGuidValue(PLAYER_FARSIGHT, ObjectGuid::Empty);
    SetCreatorGUID(ObjectGuid::Empty);

    RemoveUnitFlag2(UNIT_FLAG2_FORCE_MOVEMENT);

    // reset some aura modifiers before aura apply
    SetUInt32Value(PLAYER_TRACK_CREATURES, 0);
    SetUInt32Value(PLAYER_TRACK_RESOURCES, 0);

    // make sure the unit is considered not in duel for proper loading
    SetGuidValue(PLAYER_DUEL_ARBITER, ObjectGuid::Empty);
    SetUInt32Value(PLAYER_DUEL_TEAM, 0);

    // reset stats before loading any modifiers
    InitStatsForLevel();
    InitGlyphsForLevel();
    InitTaxiNodesForLevel();

    // MergedWorlds class system: the class set is known before anything below asks what the character is (DESIGN.md invariant I1: before
    // _LoadSkills, _LoadSpells, _LoadTalents and _LoadInventory), and before OnPlayerLoadFromDB, where a module puts its legacy class on it
    _LoadClassSet(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER), classRecords, holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_POWERS),
        loginPrimary);
    // Stage 10 chunk 10.11: the remembered class set of each place, with the set (memory only after this; written by a border and the save)
    _LoadClassWorldSets(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_SETS));
    // MW-DEV 18.27 1C: the character service's picks, landed on the arrival flow (_UpdateBorderArrival)
    _LoadServicePicks(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_SERVICE_PICKS));
    // Research 18 chunk 18.3: a character with no identity rows (made after the backfill and before chunk 18.4) gets the backfill's, written at once
    _FillMissingIdentities(classRecords);
    // 30-M2a: Meta Progression, once the class set and the roles are in place (memory; a change found here is announced once in the world)
    _LoadMetaState(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_META), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_META_COMBOS),
        holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_META_NODES), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_META_SOURCES));
    // 30-M3a-core (plan B3 "login"; research 36 D1713): the Meta bonus vector, in memory, before OnPlayerBeforeLoadActions and the UpdateAllStats below
    // read it; the speeds and OnPlayerMetaBonusChanged follow at the first update in the world
    RecomputeMetaBonus("the login", true);

    // Stage 5 (chunk 5.1, D52): the runes follow the class set (HasRunes: the Death Knight is an active WoW class), so they are set up once it is
    // loaded (stock and stage 4 did it just above, by the class byte).  Nothing between the two places reads runes.  A module's setter in
    // OnPlayerLoadFromDB that changes the answer sets them up again (_OnClassSetChanged)
    InitRunes();

    sScriptMgr->OnPlayerLoadFromDB(this);
    // T799: the slots' real levels again, now that a module that lent the unit a level (a tether a crash left on: characters.level holds the borrowed
    // level) has its state loaded and answers OnPlayerGetOwnLevel.  No peak is raised here; the next UpdateClassSetLevels starts from the own level.
    // Only when a module answers with a level that is not the unit's, so without one nothing runs here (as trunk)
    if (m_mwClassSet.loaded)
    {
        uint8 ownLevel = GetLevel();
        uint32 ownXP = 0;
        if (_GetPrimaryOwnProgress(ownLevel, ownXP) && ownLevel != GetLevel())
            _RecomputeClassLevels();
    }
    _OnLoginIdentityLoaded();                               // MW-DEV 18.19b1: S's sub and pair, for the first save

    // make sure the unit is considered out of combat for proper loading
    ClearInCombat();

    // rest bonus can only be calculated after InitStatsForLevel()
    _restBonus = fields[26].Get<float>();

    if (time_diff > 0)
    {
        //speed collect rest bonus in offline, in logout, far from tavern, city (section/in hour)
        float bubble0 = 0.031f;
        //speed collect rest bonus in offline, in logout, in tavern, city (section/in hour)
        float bubble1 = 0.125f;
        float bubble  = fields[28].Get<uint8>() > 0
                       ? bubble1 * sWorld->getRate(RATE_REST_OFFLINE_IN_TAVERN_OR_CITY)
                       : bubble0 * sWorld->getRate(RATE_REST_OFFLINE_IN_WILDERNESS);

        // Client automatically doubles the value sent so we have to divide it by 2
        SetRestBonus(GetRestBonus() + time_diff * ((float)GetUInt32Value(PLAYER_NEXT_LEVEL_XP) / 144000)*bubble);
    }

    uint32 innTriggerId = fields[72].Get<uint32>();
    if (innTriggerId)
    {
        SetRestFlag(REST_FLAG_IN_TAVERN, innTriggerId);
    }

    // load skills after InitStatsForLevel because it triggering aura apply also.  MergedWorlds stage 6 chunk 6.5b (D221): the greatest parked value of
    // each trained line first: _LoadSkills and every line created after it (LearnDefaultSkills, a spell's line, a module's grant) start from it
    _LoadParkedSkillBest(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SKILLS_BEST));
    _LoadSkills(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SKILLS));
    UpdateSkillsForLevel(); //update skills after load, to make sure they are correctly update at player load

    // apply original stats mods before spell loading or item equipment that call before equip _RemoveStatsMods()

    m_specsCount = fields[64].Get<uint8>();
    m_activeSpec = fields[65].Get<uint8>();

    LearnDefaultSkills();
    LearnCustomSpells();

    // MergedWorlds class system, stage 6 chunk 6.1 (research 11 section 3.3): the learned record, before the spells (chunk 6.2 works the gated spells'
    // states out straight after _LoadSpells; in 6.1 it is only read into memory).  Character-wide: the class switch's reload keeps it as it is
    _LoadLearnedClassSpells(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_LEARNED_SPELLS));
    _LoadSpells(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SPELLS));
    // Stage 6 chunk 6.2 (research 11 sections 3.4 and 3.7): straight after the spells, before the talents, the auras and the action buttons: the take-over
    // at the first login with chunk 6.2 (one transaction with the flag, waited for), the live rows held back taken into the record, the unlocked
    // learned spells added.  Silent
    _LoadClassSpellGate(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SPELLS_PARKED));
    _LoadTalents(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_TALENTS));
    // MergedWorlds class system, stage 6 chunk 6.4a: the talent build toggles, the parked rows' copy and the pick order, once the class set and the
    // live talents are known (the pick repair compares the order with the live builds)
    _LoadClassBuilds(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_BUILDS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_TALENTS_PARKED),
        holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_PICKS));

    _LoadGlyphs(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_GLYPHS));
    // MergedWorlds class system, stage 6 chunk 6.4c: the WoW Secondary's two glyph pages, before the glyphs in effect are applied
    _LoadClassGlyphPages(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_GLYPHS));
    _LoadGlyphAuras();
    _LoadAuras(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_AURAS), time_diff);
    // add ghost flag (must be after aura load: PLAYER_FLAGS_GHOST set in aura)
    if (HasPlayerFlag(PLAYER_FLAGS_GHOST))
    {
        m_deathState = DeathState::Dead;
        AddUnitState(UNIT_STATE_ISOLATED);
    }

    // pussywizard: remove auras that are removed at map change (after _LoadAuras)
    RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_CHANGE_MAP);

    // after spell load, learn rewarded spell if need also
    _LoadQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS));
    _LoadQuestStatusRewarded(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS_REW));
    _LoadDailyQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_DAILY_QUEST_STATUS));
    _LoadWeeklyQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_WEEKLY_QUEST_STATUS));
    _LoadSeasonalQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SEASONAL_QUEST_STATUS));
    _LoadMonthlyQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MONTHLY_QUEST_STATUS));
    _LoadRandomBGStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_RANDOM_BG));

    // Extra Bonus Talent Points
    m_extraBonusTalentCount = fields[73].Get<uint8>();

    // after spell, bonus talents, and quest load
    InitTalentForLevel();

    // must be before inventory (some items required reputation check)
    m_reputationMgr->LoadFromDB(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_REPUTATION));

    // xinef: load mails before inventory, so problematic items can be added to already loaded mails
    _LoadMail(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MAILS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MAIL_ITEMS));

    // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 5.1 step 1): the stored choices of the current pair, before any worn
    // item is judged (the class set is final here: OnPlayerLoadFromDB ran above)
    _LoadClassEquipChoices(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_CHOICES));

    // MW-DEV 66c (66e design Rev 2 section 2.4): the learned appearances, before _LoadInventory (its QuickEquipItem reaches VisualizeItem; 66e's
    // SetVisibleItemSlot reads the looks there).  MW-DEV 66e-1: the applied looks too (the outfit rows are read by 66e-2)
    _LoadLearnedAppearances(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_LEARNED));
    _LoadAppliedLooks(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_APPLIED));
    // MW-DEV 66e-2: the outfits (66c's queries 65 and 66)
    _LoadOutfits(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFITS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFIT_SLOTS));
    // MW-DEV 67a: the equipment sets (sent after SMSG_MW_EQUIPMENT with the class set: Player::SendClassSet)
    _LoadEquipSets(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_SETS));
    // MW-DEV 68a: the saved class pairs (sent in SMSG_MW_CLASS_BOOK with the class set: Player::SendClassSet)
    _LoadSavedPairs(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_SAVED_PAIRS));
    // MergedWorlds 29-L T2: the Identity Apparition settings (no row: the world settings; 0x564 kind 1 at login carries them)
    MWAbilityLink::LoadApparitionRow(this, holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_APPARITION));

    _LoadInventory(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_INVENTORY), time_diff);

    // MergedWorlds four carried inventories (stage 9 chunk 9.1, research 13 section 4.4 steps 1 to 3): the inventory just loaded is the Shared one; the
    // holders are made and the inventories of the classes in the class slots loaded, before anything below places an item "in the bags"
    _LoadCarriedInventories(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CARRIED_ITEMS), time_diff);

    // MergedWorlds account bank
    _LoadAccountBank(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK_ITEMS), time_diff);

    // MergedWorlds world equipment: after everything else that holds items, so a stale row loses to the place the item really is.  Its sets
    // are put away; each world's module puts one in use
    _LoadWorldEquipment(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_WORLD_ITEMS), time_diff);

    // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 5.1 steps 4 and 5 and 5.4): the class containers and the active classes'
    // sets, last of everything that holds items (a stale row loses to the item's real place); the items the inventory load held placed; the inbox
    // emptied; at the first login the changeover with its flag, in one transaction, waited for
    _LoadClassEquipment(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_EQUIP_ITEMS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_INBOX), true,
        time_diff, nullptr);

    // MergedWorlds four carried inventories (stage 9 chunk 9.3, research 13 section 4.4 step 4): the saved selection, once everything above that places an
    // item "in the bags" ran with the Shared inventory selected, and before the effects below (they include the selected inventory's bags')
    _ApplyLoginCarriedSelection();

    // Every worn item's effects in one go (stage 8: moved here from the end of _LoadInventory, so an item the placement above wore is counted too)
    _ApplyAllItemMods();

    // MW-DEV 66e-1 (66e design 2.4, E16): the load writes the visible fields only for filled slots, so an armor look over an empty slot (D805) is drawn
    // here, once every placement above is done.  The shown world is Azeroth until a module sets it at the arrival
    RefreshVisibleLooks();

    // update items with duration and realtime
    UpdateItemDuration(time_diff, true);

    // MergedWorlds (research 34 D1624, CORE-QUEUE 8a): a module grants its temporary spells here, so their buttons load
    sScriptMgr->OnPlayerBeforeLoadActions(this);
    _LoadActions(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACTIONS));

    m_social = sSocialMgr->LoadFromDB(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SOCIAL_LIST), GetGUID());

    // check PLAYER_CHOSEN_TITLE compatibility with PLAYER__FIELD_KNOWN_TITLES
    // note: PLAYER__FIELD_KNOWN_TITLES updated at quest status loaded
    uint32 curTitle = fields[51].Get<uint32>();
    if (curTitle && !HasTitle(curTitle))
        curTitle = 0;

    SetUInt32Value(PLAYER_CHOSEN_TITLE, curTitle);

    // has to be called after last Relocate() in Player::LoadFromDB
    SetFallInformation(GameTime::GetGameTime().count(), GetPositionZ());

    _LoadSpellCooldowns(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SPELL_COOLDOWNS));

    // Spell code allow apply any auras to dead character in load time in aura/spell/item loading
    // Do now before stats re-calculation cleanup for ghost state unexpected auras
    if (!IsAlive())
        RemoveAllAurasOnDeath();
    else
        RemoveAllAurasRequiringDeadTarget();

    //apply all stat bonuses from items and auras
    SetCanModifyStats(true);
    UpdateAllStats();

    // restore remembered power/health values (but not more max values)
    uint32 savedHealth = fields[55].Get<uint32>();
    SetHealth(savedHealth > GetMaxHealth() ? GetMaxHealth() : savedHealth);
    for (uint8 i = 0; i < MAX_STOCK_POWERS; ++i)    // MergedWorlds power extension: the power1..7 columns
    {
        uint32 savedPower = fields[56 + i].Get<uint32>();
        SetPower(Powers(i), savedPower > GetMaxPower(Powers(i)) ? GetMaxPower(Powers(i)) : savedPower);
    }

    LOG_DEBUG("entities.player.loading", "The value of player {} after load item and aura is: ", m_name);
    outDebugValues();

    // GM state
    if (GetSession()->HasPermission(rbac::RBAC_PERM_RESTORE_SAVED_GM_STATE))
    {
        switch (sWorld->getIntConfig(CONFIG_GM_LOGIN_STATE))
        {
            default:
            case 0:
                break;             // disable
            case 1:
                SetGameMaster(true);
                break;             // enable
            case 2:                                         // save state
                if (extraflags & PLAYER_EXTRA_GM_ON)
                    SetGameMaster(true);
                break;
        }

        switch (sWorld->getIntConfig(CONFIG_GM_VISIBLE_STATE))
        {
            default:
            case 0:
                SetGMVisible(false);
                break;             // invisible
            case 1:
                break;             // visible
            case 2:                                         // save state
                if (extraflags & PLAYER_EXTRA_GM_INVISIBLE)
                    SetGMVisible(false);
                break;
        }

        switch (sWorld->getIntConfig(CONFIG_GM_CHAT))
        {
            default:
            case 0:
                break;                 // disable
            case 1:
                SetGMChat(true);
                break;                 // enable
            case 2:                                         // save state
                if (extraflags & PLAYER_EXTRA_GM_CHAT)
                    SetGMChat(true);
                break;
        }

        switch (sWorld->getIntConfig(CONFIG_GM_WHISPERING_TO))
        {
            default:
            case 0:
                break;         // disable
            case 1:
                SetAcceptWhispers(true);
                break;         // enable
            case 2:                                         // save state
                if (extraflags & PLAYER_EXTRA_ACCEPT_WHISPERS)
                    SetAcceptWhispers(true);
                break;
        }
    }

    // RaF stuff.
    m_grantableLevels = fields[71].Get<uint8>();
    if (GetSession()->IsARecruiter() || (GetSession()->GetRecruiterId() != 0))
        SetDynamicFlag(UNIT_DYNFLAG_REFER_A_FRIEND);

    if (m_grantableLevels > 0)
        SetByteValue(PLAYER_FIELD_BYTES, 1, 0x01);

    _LoadDeclinedNames(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_DECLINED_NAMES));

    //m_achievementMgr->CheckAllAchievementCriteria(); // pussywizard: disabled this

    _LoadEquipmentSets(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_EQUIPMENT_SETS));

    _LoadBrewOfTheMonth(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_BREW_OF_THE_MONTH));

    _LoadCharacterSettings(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_CHARACTER_SETTINGS));

    // Players are immune to taunt
    ApplySpellImmune(0, IMMUNITY_STATE, SPELL_AURA_MOD_TAUNT, true);
    ApplySpellImmune(0, IMMUNITY_EFFECT, SPELL_EFFECT_ATTACK_ME, true);

    // Init charm info
    PrepareCharmAISpells();

    // Fix aurastate auras, depending on health!
    // Set aurastate manualy, prevents aura switching
    if (HealthBelowPct(20))
        SetFlag(UNIT_FIELD_AURASTATE, 1 << (AURA_STATE_HEALTHLESS_20_PERCENT - 1));
    if (HealthBelowPct(35))
        SetFlag(UNIT_FIELD_AURASTATE, 1 << (AURA_STATE_HEALTHLESS_35_PERCENT - 1));
    if (HealthAbovePct(75))
        SetFlag(UNIT_FIELD_AURASTATE, 1 << (AURA_STATE_HEALTH_ABOVE_75_PERCENT - 1));

    // unapply aura stats if dont meet requirements
    AuraApplicationMap const& Auras = GetAppliedAuras();
    for (AuraApplicationMap::const_iterator itr = Auras.begin(); itr != Auras.end(); ++itr)
    {
        // we assume that all auras are applied now, aurastate was modfied MANUALY preventing any apply/unapply state switching
        Aura* aura = itr->second->GetBase();
        SpellInfo const* m_spellInfo = aura->GetSpellInfo();
        if (m_spellInfo->CasterAuraState != AURA_STATE_HEALTHLESS_20_PERCENT &&
            m_spellInfo->CasterAuraState != AURA_STATE_HEALTHLESS_35_PERCENT &&
            m_spellInfo->CasterAuraState != AURA_STATE_HEALTH_ABOVE_75_PERCENT)
            continue;

        if (!HasAuraState((AuraStateType)m_spellInfo->CasterAuraState))
            aura->HandleAllEffects(itr->second, AURA_EFFECT_HANDLE_REAL, false);
    }

    // MergedWorlds class system: a set made or changed by this load (the first login after the rewrite, a module's legacy class) is written now
    if (m_mwClassSet.dirty)
        _PersistClassSetNow();
    // MW-DEV 66c (research 20 D803): the first-login appearance pass, once every place that holds items and the rewarded quests are loaded
    StartFirstLoginAppearancePass();
    return true;
}

/*********************************************************/
/***          MergedWorlds live profile swap           ***/
/*********************************************************/
// A module can keep several profiles for one character and swap which one is live by moving rows between its own tables and the character
// tables.  That used to need a relog, since everything below is only ever read at login.  These four functions let a character who is in
// the world take the swapped rows on in place:
//
//   PrepareForProfileSwap          ends what the outgoing profile was doing (casts, pet, totems, charms, open windows)
//   (caller)                       SaveToDB and the swap statements in one transaction, and waits for it to commit
//   CreateProfileSwapQueryHolder   the same login queries LoadFromDB reads, for the parts of a character a profile holds
//   ReloadProfileFromDB            drops those parts from memory without marking anything for a save, then loads them the way login does
//   FinishProfileSwap              sends the client what login would have sent, and brings the profile's pet back
//
// What is reloaded is exactly what the database now holds, so the result is the one a relog would give.  Everything a profile does not hold
// (bags, bank, money, reputation, achievements, cooldowns, position, group, guild) is left alone.  ReloadProfileFromDB must not be given a
// character whose database rows differ from memory in any way other than the swap, or the difference is lost

void Player::PrepareForProfileSwap(GuidUnorderedSet const* keptSummons)
{
    InterruptNonMeleeSpells(true);
    AttackStop();
    SendAttackSwingCancelAttack();
    ClearComboPoints();

    // Windows on the client that show or act on what is about to change
    PlayerTalkClass->SendCloseGossip();
    if (ObjectGuid lootGuid = GetLootGUID())
        GetSession()->DoLootRelease(lootGuid);
    if (GetTrader())
        TradeCancel(true);
    if (duel)
        DuelComplete(DUEL_INTERRUPTED);

    // The pet is saved as the profile's current pet, as a logout leaves it, so it comes back with the profile.  MergedWorlds 24-P3b (Rev 1 B.2,
    // S2): with class pets on, every class pet: the focused one at slot 0, each held one at 101, their PetInfos kept (CurrentPet, ClassPets), so a
    // switch that does not commit brings them all back from memory (LoadPet).  No handover (AS_CURRENT); put-away entries are left to the reload
    if (IsClassPetsEnabled())
        RemoveAllClassPets(PET_SAVE_AS_CURRENT);
    else if (Pet* pet = GetPet())
        RemovePet(pet, PET_SAVE_AS_CURRENT);

    ClearAllReactives();
    if (!keptSummons)
    {
        UnsummonAllTotems();
        RemoveAllControlled();
    }
    else
    {
        // As UnsummonAllTotems and RemoveAllControlled do, except that the summons the caller names stay (the class switch engine: those a class
        // that stays made).  A charmed or possessed unit is always let go
        for (uint8 i = 0; i < MAX_SUMMON_SLOT; ++i)
        {
            if (!m_SummonSlot[i] || keptSummons->count(m_SummonSlot[i]) != 0)
                continue;
            if (Creature* summon = GetMap()->GetCreature(m_SummonSlot[i]))
                if (summon->IsSummon())
                    summon->ToTempSummon()->UnSummon();
        }

        StopCastingCharm();
        for (ControlSet::iterator itr = m_Controlled.begin(); itr != m_Controlled.end();)
        {
            Unit* target = *itr;
            ++itr;

            if (target->GetCharmerGUID() == GetGUID())
            {
                m_Controlled.erase(target);
                target->RemoveCharmAuras();
            }
            else if (target->GetOwnerGUID() == GetGUID() && target->IsSummon())
            {
                if (keptSummons->count(target->GetGUID()) == 0)
                    target->ToTempSummon()->UnSummon();
            }
            else
            {
                LOG_ERROR("entities.unit", "Player::PrepareForProfileSwap: player {} is trying to release unit {} which is neither charmed nor owned by it", GetName(), target->GetEntry());
                m_Controlled.erase(target);
            }
        }
    }
    StopCastingBindSight();

    // What its spells left standing in the world (ground effects, traps and the like), which a logout takes away too
    RemoveAllGameObjects();
    RemoveAllDynObjects();
}

std::shared_ptr<CharacterDatabaseQueryHolder> Player::CreateProfileSwapQueryHolder(ObjectGuid guid, bool withReputation)
{
    std::shared_ptr<CharacterDatabaseQueryHolder> holder = std::make_shared<CharacterDatabaseQueryHolder>();
    holder->SetSize(MAX_PLAYER_LOGIN_QUERY);

    ObjectGuid::LowType lowGuid = guid.GetCounter();
    auto setQuery = [&holder, lowGuid](PlayerLoginQueryIndex index, CharacterDatabaseStatements statement)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, lowGuid);
        holder->SetPreparedQuery(index, stmt);
    };

    setQuery(PLAYER_LOGIN_QUERY_LOAD_FROM, CHAR_SEL_CHARACTER);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_AURAS, CHAR_SEL_CHARACTER_AURAS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_SPELLS, CHAR_SEL_CHARACTER_SPELL);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS, CHAR_SEL_CHARACTER_QUESTSTATUS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS_REW, CHAR_SEL_CHARACTER_QUESTSTATUSREW);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_INVENTORY, CHAR_SEL_CHARACTER_INVENTORY);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_ACTIONS, CHAR_SEL_CHARACTER_ACTIONS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_GLYPHS, CHAR_SEL_CHARACTER_GLYPHS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_TALENTS, CHAR_SEL_CHARACTER_TALENTS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_SKILLS, CHAR_SEL_CHARACTER_SKILLS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_PET_SLOTS, CHAR_SEL_CHAR_PETS);
    // MergedWorlds class system, stage 6 chunk 6.4a: the talent build toggles, the parked talent rows and the pick order, as the login reads them
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_BUILDS, CHAR_SEL_MW_CLASS_BUILDS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_TALENTS_PARKED, CHAR_SEL_MW_CLASS_TALENTS_PARKED);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_PICKS, CHAR_SEL_MW_CLASS_PICKS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_GLYPHS, CHAR_SEL_MW_CLASS_GLYPH_PAGES);    // Stage 6 chunk 6.4c: the glyph pages at rest
    // Stage 8 chunk 8.1: the class sets (character_world_item kind 1) and the inbox, as the login reads them.  The choices are not read: the switch put
    // the new pair's in memory when its transaction 2 had written them
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_EQUIP_ITEMS, CHAR_SEL_MW_CLASS_EQUIP_ITEMS);
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_INBOX, CHAR_SEL_MW_EQUIP_INBOX_ITEMS);
    // Stage 6 chunk 6.5b (D221): the greatest parked value of each skill line, as the login reads it (after the switch's transaction 2 parked the leaving lines)
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SKILLS_BEST, CHAR_SEL_MW_CLASS_SKILLS_BEST);
    // Stage 9 chunk 9.1 (research 13 section 7.1 step 4): the classes' carried inventories, as the login reads them (after transaction 1 wrote every item)
    setQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CARRIED_ITEMS, CHAR_SEL_MW_CARRIED_ITEMS);
    if (withReputation)
        setQuery(PLAYER_LOGIN_QUERY_LOAD_REPUTATION, CHAR_SEL_CHARACTER_REPUTATION);
    return holder;
}

void Player::_UnloadProfileSwapItems()
{
    for (uint16 slot = 0; slot < PLAYER_SLOT_END; ++slot)
    {
        if (!IsProfileSwapItemSlot(uint8(slot)))
            continue;

        Item* item = m_items[slot];
        if (!item)
            continue;

        // Takes off its stats, enchantments, set bonus and equip effects.  The item's rows are no business of this character's inventory any
        // more, so it must leave no trace in the save queue or the refund list: the next save would write it back otherwise
        RemoveItem(INVENTORY_SLOT_BAG_0, uint8(slot), false);
        DeleteRefundReference(item->GetGUID());
        item->RemoveFromUpdateQueueOf(this);
        if (item->IsInWorld())
        {
            item->RemoveFromWorld();
            item->DestroyForPlayer(this);
        }
        delete item;
    }

    UpdateTitansGrip();
}

void Player::_UnloadProfileSwapAuras(std::unordered_set<uint32> const& keptAuraSpellIds)
{
    // The equipped bags stay on through a swap, and nothing puts back what wearing one gives short of a login.  (An item carried in a bag
    // gives its aura back in CastAllObtainSpells, and the profile's own worn items are already gone by now)
    GuidUnorderedSet bagGuids;
    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        if (Item* bag = m_items[slot])
            bagGuids.insert(bag->GetGUID());

    auto staysOn = [&keptAuraSpellIds, &bagGuids](Aura const* aura)
    {
        if (keptAuraSpellIds.find(aura->GetId()) != keptAuraSpellIds.end())
            return true;
        return aura->GetCastItemGUID() && bagGuids.find(aura->GetCastItemGUID()) != bagGuids.end();
    };

    // Removing one aura can take others with it, so each pass starts over rather than trusting an iterator
    bool removedAny = true;
    while (removedAny)
    {
        removedAny = false;
        for (AuraMap::iterator itr = m_ownedAuras.begin(); itr != m_ownedAuras.end(); ++itr)
        {
            if (staysOn(itr->second))
                continue;
            RemoveOwnedAura(itr, AURA_REMOVE_BY_DEFAULT);
            removedAny = true;
            break;
        }
    }

    // What others put on this character belongs to the outgoing profile too
    removedAny = true;
    while (removedAny)
    {
        removedAny = false;
        for (AuraApplicationMap::iterator itr = m_appliedAuras.begin(); itr != m_appliedAuras.end(); ++itr)
        {
            // One already on its way out is left to whoever is removing it (RemoveAura would do nothing, and this would never end)
            if (itr->second->GetRemoveMode())
                continue;
            if (staysOn(itr->second->GetBase()))
                continue;
            RemoveAura(itr, AURA_REMOVE_BY_DEFAULT);
            removedAny = true;
            break;
        }
    }
}

void Player::_LoadProfileSwapItems(PreparedQueryResult result, PreparedQueryResult classItems, PreparedQueryResult inbox)
{
    // The same handling _LoadInventory gives an item outside the bags, for the slots a profile holds
    uint32 zoneId = GetZoneId();
    std::list<Item*> problematicItems;
    std::vector<Item*> equippedItems;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

    m_itemUpdateQueueBlocked = true;
    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            ObjectGuid::LowType bagGuid = fields[11].Get<uint32>();
            uint8 slot = fields[12].Get<uint8>();
            if (bagGuid || !IsProfileSwapItemSlot(slot))
                continue;

            // Nothing but the swap may have put an item here
            if (m_items[slot])
            {
                LOG_ERROR("entities.player", "Player::_LoadProfileSwapItems: player ({}, name: '{}') already holds an item in slot {}, so item guid {} is left for the next login to place",
                          GetGUID().ToString(), GetName(), slot, fields[13].Get<uint32>());
                continue;
            }

            // MergedWorlds (T1274 part 2, DevOps design; Lane Core): the same character_inventory rows _LoadInventory keeps when their entry has no
            // template: kept here too (one line, no row touched), or the swap would delete what the login kept
            if (uint32 itemEntry = fields[14].Get<uint32>(); itemEntry != ACCOUNT_BANK_VAULT_ITEM_ENTRY && !sObjectMgr->GetItemTemplate(itemEntry))
            {
                LOG_ERROR("entities.player.items", "Player {} ({}) has item {} (entry {}) with no template: kept, not loaded",
                    GetName(), GetGUID().ToString(), fields[13].Get<uint32>(), itemEntry);
                continue;
            }

            Item* item = _LoadItem(trans, zoneId, 0, fields);
            if (!item)
                continue;

            item->SetContainer(nullptr);
            item->SetSlot(slot);

            uint8 err = EQUIP_ERR_OK;
            if (IsInventoryPos(INVENTORY_SLOT_BAG_0, slot))
            {
                ItemPosCountVec dest;
                err = CanStoreItem(INVENTORY_SLOT_BAG_0, slot, dest, item, false);
                if (err == EQUIP_ERR_OK)
                    item = StoreItem(dest, item, true);
            }
            else
            {
                // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 5.3): every item here is a class's own gear coming back (the
                // switch's transaction 2 put the new pair's chosen rows live), judged by its new owner with no level test (D7).  One its owner may not
                // wear, or the stock rules refuse, is held and placed by _LoadClassEquipment below: another class, else its class's container with
                // the group's choice none.  It is never mailed for that (D150)
                bool const judgedByClass = slot < EQUIPMENT_SLOT_END && IsItemJudgedByClass(item->GetTemplate());
                if (judgedByClass && !_ResolveLoadedEquipOwner(slot, item))
                {
                    _HoldClassEquipItem(item, slot, MW_HELD_EQUIP_NO_OWNER);
                    continue;
                }
                _equipLevelCheckSuspended = true;
                uint16 dest;
                if (sScriptMgr->OnPlayerCheckItemInSlotAtLoadInventory(this, item, slot, err, dest))
                    err = CanEquipItem(slot, dest, item, false, false);
                _equipLevelCheckSuspended = false;
                if (err == EQUIP_ERR_OK)
                {
                    if (item->GetTemplate() && item->GetTemplate()->RequiredLevel > GetLevel())
                        LOG_INFO("server.mwclass", "Player::_LoadProfileSwapItems: player ({}, name: '{}') wears item ({}, entry: {}) in slot {} again above its required level {} (a class's own gear)",
                            GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), slot, item->GetTemplate()->RequiredLevel);
                    QuickEquipItem(dest, item);
                    equippedItems.push_back(item);
                }
                else if (judgedByClass)
                {
                    LOG_INFO("server.mwclass", "Player::_LoadProfileSwapItems: player ({}, name: '{}') has item ({}, entry: {}) in slot {} that the stock rules refuse there (reason {}); it is held for placement",
                        GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), slot, err);
                    _HoldClassEquipItem(item, slot, MW_HELD_EQUIP_REFUSED);
                    continue;
                }
            }

            if (err == EQUIP_ERR_OK)
                item->SetState(ITEM_UNCHANGED, this);
            else
            {
                LOG_ERROR("entities.player", "Player::_LoadProfileSwapItems: player ({}, name: '{}') has item ({}, entry: {}) which can't be loaded into slot {} by reason {}. Item will be sent by mail.",
                          GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), slot, err);
                item->DeleteFromInventoryDB(trans);
                problematicItems.push_back(item);
            }
        } while (result->NextRow());
    }
    m_itemUpdateQueueBlocked = false;

    // MergedWorlds equipment per class (stage 8 chunk 8.1): the new set's containers and their items, the held items placed and the inbox emptied (the
    // legacy import's worn rows), in that function's own transaction, waited for
    _LoadClassEquipment(classItems, inbox, false, 0, &equippedItems);

    while (!problematicItems.empty())
    {
        std::string subject = GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM);

        MailDraft draft(subject, "There were problems with equipping item(s).");
        for (uint8 i = 0; !problematicItems.empty() && i < MAX_MAIL_ITEMS; ++i)
        {
            draft.AddItem(problematicItems.front());
            problematicItems.pop_front();
        }
        draft.SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED, 0, MW_KEPT_MAIL_LIFE_DAYS); // MergedWorlds T1369: ten years
    }
    CharacterDatabase.CommitTransaction(trans);

    // Login applies every worn item's effects in one go (_ApplyAllItemMods).  The bags are worn too and kept theirs through the swap, so
    // here it is done an item at a time, the way equipping one does
    for (Item* item : equippedItems)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (proto && proto->ItemSet)
            AddItemsSetItem(this, item);
        _ApplyItemMods(item, item->GetSlot(), true);
    }

    // MergedWorlds stage 8 chunk 8.5b: the reload's hold ends (_UnloadClassEquipment began it): the new set's Face and Arms items that should be in
    // effect are applied, once each
    _HoldClassContainerItemEffects(false);
}

bool Player::ReloadProfileFromDB(CharacterDatabaseQueryHolder const& holder, std::unordered_set<uint32> const& keptAuraSpellIds)
{
    PreparedQueryResult result = holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_FROM);
    // MergedWorlds 24-P3b (Rev 1 B.2, S3): any live class pet refuses too (PrepareForProfileSwap left none; this guards a stray path)
    bool const petOut = GetPet() || (IsClassPetsEnabled() && HasAnyLiveClassPet());
    if (!result || !IsInWorld() || !IsAlive() || petOut)
    {
        LOG_ERROR("entities.player", "Player::ReloadProfileFromDB: player ({}, name: '{}') can't take on a swapped profile (row found: {}, in world: {}, alive: {}, pet out: {})",
                  GetGUID().ToString(), GetName(), result ? 1 : 0, IsInWorld() ? 1 : 0, IsAlive() ? 1 : 0, petOut ? 1 : 0);

        // The database holds the swapped profile and this object the one before it.  Saving would write the old profile over the new one, so
        // this object never saves again: the caller has to disconnect the player, and the next login loads what the database holds
        _profileSwapSaveBlocked = true;
        return false;
    }

    // The field numbers are those of CHAR_SEL_CHARACTER, listed at the top of LoadFromDB
    Field* fields = result->Fetch();
    uint8 newLevel = fields[6].Get<uint8>();
    if (newLevel == 0)
        newLevel = 1;

    // MergedWorlds class switch (stage 4, step 9a): the class byte follows the row, as a login takes it.  A class that changed is checked again
    // before anything is unloaded: one with no ChrClasses row or no create info for this race would crash the client or the loaders below.  The
    // runes are set up for the new byte at step 9c (chunk 4.4; chunk 5.1: the block always exists)
    uint8 const newClass = fields[4].Get<uint8>();
    bool const classChanged = newClass != getClass();
    if (classChanged)
    {
        bool const playable = newClass != 0 && newClass < 32 && (CLASSMASK_ALL_PLAYABLE & (1u << (newClass - 1))) != 0;
        if (!playable || !sChrClassesStore.LookupEntry(newClass) || !sObjectMgr->GetPlayerInfo(getRace(true), newClass) || !sObjectMgr->GetPlayerInfo(getRace(), newClass))
        {
            LOG_ERROR("entities.player", "Player::ReloadProfileFromDB: player ({}, name: '{}') can't take on class {} from class {} (no class or create info for race {})",
                GetGUID().ToString(), GetName(), uint32(newClass), uint32(getClass()), uint32(getRace(true)));
            _profileSwapSaveBlocked = true;
            return false;
        }
    }

    // The factions the outgoing class stands hostile with: at war because of that standing, never by the player's choice (a hostile faction
    // cannot be taken off at war), and the save wrote the flag.  Step 9e puts them back to the new class's default
    std::vector<FactionEntry const*> hostileFactionsOfOldClass;
    if (classChanged)
    {
        for (FactionStateList::value_type const& factionState : m_reputationMgr->GetStateList())
        {
            FactionEntry const* factionEntry = sFactionStore.LookupEntry(factionState.second.ID);
            if (factionEntry && m_reputationMgr->GetRank(factionEntry) <= REP_HOSTILE)
                hostileFactionsOfOldClass.push_back(factionEntry);
        }
    }

    // Loaders only leave what they add unmarked for saving while the session says the character is loading, and the spellbook goes to the
    // client whole at the end.  FinishProfileSwap ends the second of these
    GetSession()->SetPlayerLoadingForProfileSwap(true);
    _profileSwapReloading = true;

    // Final values are worked out once, at the end, as login does
    SetCanModifyStats(false);

    //
    // Out with the old.  Items and auras are taken off properly, so everything they changed is changed back.  The rest is only forgotten
    //
    _UnloadProfileSwapItems();
    // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 finding 5): the class containers' objects go too, since the switch's transaction 2
    // moved their rows; they are loaded again from the database below (_LoadProfileSwapItems), so no item lives twice in memory or is saved twice
    _UnloadClassEquipment();
    // MergedWorlds four carried inventories (stage 9 chunk 9.1, research 13 section 7.1 step 4): every class inventory's objects go too (transaction 1
    // saved every item at its home row, and no row moves in a switch); the new set's are loaded again below, before _LoadProfileSwapItems
    _UnloadCarriedInventories();
    _UnloadProfileSwapAuras(keptAuraSpellIds);

    for (PlayerTalentMap::iterator itr = m_talents.begin(); itr != m_talents.end(); ++itr)
        delete itr->second;
    m_talents.clear();
    m_usedTalentCount = 0;
    m_mwSecondaryUsedTalentCount = 0;   // Stage 5 (chunk 5.3): the WoW Secondary's count too, or _LoadTalents below would add to the old one

    for (PlayerSpellMap::iterator itr = m_spells.begin(); itr != m_spells.end(); ++itr)
        delete itr->second;
    m_spells.clear();

    // What casting a learned spell switches on, which nothing switches off again short of a login
    SetCanParry(false);
    SetCanBlock(false);
    SetCanDualWield(false);
    SetCanTitanGrip(false);
    SetHas310Flyer(false);
    m_WeaponProficiency = 0;
    m_ArmorProficiency = 0;
    InitPrimaryProfessions();

    mSkillStatus.clear();

    for (uint8 spec = 0; spec < MAX_TALENT_SPECS; ++spec)
        for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
            m_Glyphs[spec][slot] = 0;
    for (uint8 slot = 0; slot < MAX_GLYPH_SLOT_INDEX; ++slot)
        SetUInt32Value(PLAYER_FIELD_GLYPHS_1 + slot, 0);
    SetNeedToSaveGlyphs(false);
    _ForgetClassGlyphPages();   // Stage 6 chunk 6.4c: the Secondary's pages and what was in effect (the auras went with the character's above)

    m_QuestStatus.clear();
    m_QuestStatusSave.clear();
    m_RewardedQuests.clear();
    m_RewardedQuestsSave.clear();
    m_timedquests.clear();
    m_questRewardTalentCount = 0;
    SetDivider();

    m_petStable.reset();
    _ClearClassPetState();      // MergedWorlds 24-P3 (Rev 1 A.3): all four temporary entries (the stock number is the focused bucket's), the focus bucket
    m_oldpetspell = 0;

    // MergedWorlds class switch (stage 4, step 9c): the new class byte, once everything of the old class is off (the aura and item removal above
    // read the old byte) and before anything of the new class is read (create stats, skills, spells, talents below).  Stage 5 (chunk 5.1, D52):
    // the runes block always exists, so nothing is freed; the runes are set up again (Player::InitRunes) when the byte changed or the Death
    // Knight's being active did (HasRunes against what InitRunes last applied: a Death Knight Secondary entering or leaving, chunk 5.4).  Not on
    // every reload: a Death Knight changing its EverQuest Secondary keeps its rune cooldowns and conversions, as before.  The class rules took
    // the Primary from the old byte until here (Player::GetWowClassRuleMask), so the aura and item removal above saw the old class's answers and
    // every rune conversion aura came off with its fence passing (RemoveRunesByAuraEffect); InitRunes clears every conversion pointer in any case.
    // The kept auras are module auras and forms, none of them a Death Knight's.  The next rune regeneration (Player::RegenerateAll, later in the
    // same Player::Update as _UpdateClassSwitch) sees the new byte and fields together
    // Stage 5b (chunk 5b.1): whether the byte stands in for a Primary of another world is set with it, from the Primary the engine has put in
    // memory (also when the byte stays the same: a WoW Paladin to an EverQuest Paladin, both on byte 2).  Until here the rules answered for the
    // outgoing Primary (Player::GetWowClassRuleMask); from here for the incoming one
    if (classChanged)
        SetByteValue(UNIT_FIELD_BYTES_0, 1, newClass);
    m_mwClassByteIsStandIn = m_mwClassSet.loaded && GetPrimaryClass().IsSet() && GetPrimaryClass().cls.world != MW_WORLD_AZEROTH;
    if (classChanged || HasRunes() != m_runesActive)
        InitRunes();

    //
    // In with the new, in the order LoadFromDB keeps
    //
    if (newLevel != GetLevel())
    {
        if (Guild* guild = GetGuild())
            guild->UpdateMemberData(this, GUILD_MEMBER_DATA_LEVEL, newLevel);
        SetLevel(newLevel);
    }

    PlayerLevelInfo levelInfo;
    sObjectMgr->GetPlayerLevelInfo(getRace(true), getClass(), newLevel, &levelInfo);
    PlayerClassLevelInfo classLevelInfo;
    sObjectMgr->GetPlayerClassLevelInfo(getClass(), newLevel, &classLevelInfo);
    for (uint8 i = STAT_STRENGTH; i < MAX_STATS; ++i)
        SetCreateStat(Stats(i), levelInfo.stats[i]);
    SetCreateHealth(classLevelInfo.basehealth);
    SetCreateMana(GetClassBaseMana(newLevel));          // MergedWorlds powers: the new classes' base mana (0 while none of them uses mana)

    SetUInt32Value(PLAYER_NEXT_LEVEL_XP, sObjectMgr->GetXPForLevel(newLevel));
    SetUInt32Value(PLAYER_XP, fields[7].Get<uint32>());
    m_Played_time[PLAYED_TIME_LEVEL] = fields[25].Get<uint32>();
    m_resetTalentsCost = fields[29].Get<uint32>();
    m_resetTalentsTime = time_t(fields[30].Get<uint32>());
    SetRestBonus(fields[26].Get<float>());

    InitGlyphsForLevel();
    InitTaxiNodesForLevel();

    // _LoadSkills starts every skill's bonus from nothing.  An aura that stayed through the swap is not applied again to put its own bonus
    // back, so that is done here, and only for those: an aura cast while the skills load (a racial passive) has already added its own
    std::vector<AuraEffect*> keptSkillEffects;
    for (AuraType skillAuraType : { SPELL_AURA_MOD_SKILL, SPELL_AURA_MOD_SKILL_TALENT })
    {
        AuraEffectList const& skillEffects = GetAuraEffectsByType(skillAuraType);
        keptSkillEffects.insert(keptSkillEffects.end(), skillEffects.begin(), skillEffects.end());
    }

    // MergedWorlds stage 6 chunk 6.5b (D221): the greatest parked value of each trained line as the switch's transaction 2 left it, before the skills
    _LoadParkedSkillBest(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SKILLS_BEST));
    _LoadSkills(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SKILLS));
    UpdateSkillsForLevel();

    for (AuraEffect* keptSkillEffect : keptSkillEffects)
    {
        // Still there (nothing in loading skills takes an aura off, but a pointer is not taken on trust)
        bool stillApplied = false;
        for (AuraType skillAuraType : { SPELL_AURA_MOD_SKILL, SPELL_AURA_MOD_SKILL_TALENT })
        {
            AuraEffectList const& skillEffects = GetAuraEffectsByType(skillAuraType);
            if (std::find(skillEffects.begin(), skillEffects.end(), keptSkillEffect) != skillEffects.end())
                stillApplied = true;
        }
        if (stillApplied)
            keptSkillEffect->HandleEffect(this, AURA_EFFECT_HANDLE_SKILL, true);
    }

    m_specsCount = fields[64].Get<uint8>();
    m_activeSpec = fields[65].Get<uint8>();

    LearnDefaultSkills();
    // LearnCustomSpells, as it goes for a character who is not in the world yet.  Stage 5 (chunk 5.2): for each active WoW class, as the login's
    // LearnCustomSpells gives them (the class byte alone with one WoW class)
    if (sWorld->getBoolConfig(CONFIG_START_CUSTOM_SPELLS))
        for (uint8 wowClass : GetWowClassesForRules())
            if (PlayerInfo const* info = sObjectMgr->GetPlayerInfo(getRace(), wowClass))
                for (PlayerCreateInfoSpells::const_iterator itr = info->customSpells.begin(); itr != info->customSpells.end(); ++itr)
                    addSpell(*itr, SPEC_MASK_ALL, true);

    _LoadSpells(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_SPELLS));
    // MergedWorlds class system, stage 6 chunk 6.2: the learned spells for the new class set, straight after the spells (the record is the character's
    // and stays in memory as it is; the set and its levels are in memory: the engine put the slots there and SetLevel above set the level).  Silent:
    // FinishProfileSwap sends the list
    _LoadClassSpellGate(PreparedQueryResult(nullptr));
    _LoadTalents(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_TALENTS));
    // MergedWorlds class system, stage 6 chunk 6.4a: the talent builds as the switch left them (its transaction 2 moved the rows and made the toggles)
    _LoadClassBuilds(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_BUILDS), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_TALENTS_PARKED),
        holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_PICKS));

    _LoadGlyphs(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_GLYPHS));
    // MergedWorlds class system, stage 6 chunk 6.4c: the WoW Secondary's two glyph pages, before the glyphs in effect are applied
    _LoadClassGlyphPages(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_GLYPHS));
    _LoadGlyphAuras();
    _LoadAuras(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_AURAS), 0, &keptAuraSpellIds);

    _LoadQuestStatus(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS));
    _LoadQuestStatusRewarded(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS_REW));

    // MergedWorlds class switch (stage 4, step 9e): a faction's base standing and default flags depend on the class (ReputationMgr::
    // GetBaseReputation, GetDefaultStateFlags: 26 Faction.dbc rows here, most of them EverQuest's), and the default flags and rank counters
    // are only worked out when the list is built.  So the list is built again for the new class byte from the rows transaction 1 saved, as a
    // login builds it (Initialize, then the rows).  Nothing holds a pointer into the list across a call, and while the session says it is
    // loading nothing is sent (the switch sends the whole list after FinishProfileSwap).  The switch's holder carries the query when it
    // changes the class (CreateProfileSwapQueryHolder(guid, true))
    // A faction the old class stood hostile with was saved at war; the new class has it at war only by its own default or standing (without
    // this the old class's wars stay on the character: seen on the rig, a Warrior back from Warlock at war with eight Qeynos factions)
    if (classChanged)
    {
        m_reputationMgr->LoadFromDB(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_REPUTATION));
        for (FactionEntry const* factionEntry : hostileFactionsOfOldClass)
            m_reputationMgr->SetAtWarToDefault(factionEntry);
    }

    // after spell, bonus talents, and quest load
    InitTalentForLevel();

    // MergedWorlds four carried inventories (stage 9 chunk 9.1): the inventories of the classes now in the class slots, as the login loads them, before
    // the class sets are placed (their "else the bags" paths)
    _LoadCarriedInventories(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CARRIED_ITEMS), 0);

    _LoadProfileSwapItems(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_INVENTORY), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_EQUIP_ITEMS),
        holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_INBOX));

    // An item in the bags gives its on-pickup aura when it is put there, which login does for every item and this never did
    CastAllObtainSpells();

    // MergedWorlds (research 34 D1624, CORE-QUEUE 8a): as at the login, for the classes this switch seated
    sScriptMgr->OnPlayerBeforeLoadActions(this);
    _LoadActions(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACTIONS));

    _LoadPetStable(fields[37].Get<uint8>(), holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_PET_SLOTS));

    RemoveAllAurasRequiringDeadTarget();

    //apply all stat bonuses from items and auras
    SetCanModifyStats(true);
    UpdateAllStats();

    // restore remembered power/health values (but not more max values).  A profile set aside at no health is not one to die of
    uint32 savedHealth = fields[55].Get<uint32>();
    SetHealth(savedHealth == 0 || savedHealth > GetMaxHealth() ? GetMaxHealth() : savedHealth);
    for (uint8 i = 0; i < MAX_STOCK_POWERS; ++i)    // MergedWorlds power extension: the power1..7 columns
    {
        uint32 savedPower = fields[56 + i].Get<uint32>();
        SetPower(Powers(i), savedPower > GetMaxPower(Powers(i)) ? GetMaxPower(Powers(i)) : savedPower);
    }

    // unapply aura stats if dont meet requirements, as LoadFromDB ends.  A passive that only works at some level of health was cast above
    // with its effects on whatever the health was (while loading, addSpell leaves this to the end).  The health states themselves are live
    // here and follow the health just set at the next update, which turns such an aura on or off from where this leaves it
    AuraApplicationMap const& appliedAuras = GetAppliedAuras();
    for (AuraApplicationMap::const_iterator itr = appliedAuras.begin(); itr != appliedAuras.end(); ++itr)
    {
        Aura* aura = itr->second->GetBase();
        SpellInfo const* auraSpellInfo = aura->GetSpellInfo();
        if (auraSpellInfo->CasterAuraState != AURA_STATE_HEALTHLESS_20_PERCENT &&
            auraSpellInfo->CasterAuraState != AURA_STATE_HEALTHLESS_35_PERCENT &&
            auraSpellInfo->CasterAuraState != AURA_STATE_HEALTH_ABOVE_75_PERCENT)
            continue;

        // One that stayed through the swap is already as its state has it
        if (keptAuraSpellIds.find(aura->GetId()) != keptAuraSpellIds.end())
            continue;

        if (!HasAuraState((AuraStateType)auraSpellInfo->CasterAuraState))
            aura->HandleAllEffects(itr->second, AURA_EFFECT_HANDLE_REAL, false);
    }

    GetSession()->SetPlayerLoadingForProfileSwap(false);
    return true;
}

void Player::FinishProfileSwap()
{
    _profileSwapReloading = false;

    // MergedWorlds (MW-DEV R8a-6 review, W7): the backstop of invariant C1 after the reload's placement (_LoadClassEquipment), which no UpdateZone
    // follows as at a login.  Only now: _CanStockItemGoHome answers false while the reload flag is up.  Its mask resend only if changed (the class
    // set the caller sends next carries it anyway).  Nothing with no covering handler
    if (sMWClassMgr->HasCoveredGroups())
        _AutoUnequipCoveredIfNeed();

    // A mount saved with the profile, which _LoadAuras leaves for after loading
    if (GetMountBlockId())
    {
        if (!HasMountedAura())
            CastSpell(this, GetMountBlockId(), true);
        SetMountBlockId(0);
    }

    // Auras the place gives, which may depend on the quests now held
    UpdateZoneDependentAuras(GetZoneId());
    UpdateAreaDependentAuras(GetAreaId());

    // What SendInitialPacketsBeforeAddToMap sends for the parts that changed.  The spellbook has to be known before the action bars: the
    // client drops, and tells the server to drop, a button for a spell it does not know
    SendTalentsInfoData(false);
    // MergedWorlds class system, stage 6 chunk 6.2: the learned class spells' states before the spell list, as the login sends them
    SendClassSpells(true);
    SendInitialSpells();
    SendUnlearnSpells();
    SendActionButtons(1);
    SendProficiency(ITEM_CLASS_WEAPON, GetWeaponProficiency());
    SendProficiency(ITEM_CLASS_ARMOR, GetArmorProficiency());

    // Quest markers over heads and on objects follow the quest log
    SendQuestGiverStatusMultiple();
    UpdateForQuestWorldObjects();

    if (GetGroup())
        SetGroupUpdateFlag(GROUP_UPDATE_FULL);

    UpdateObjectVisibility(false);

    // Load pet if any, as login does
    LoadPet();
    // MergedWorlds 24-P3c (D.2): the switch may have moved the seats; 0x568 goes if its bytes changed (nothing while MW.ClassPets.Enable is 0)
    MarkClassPetsDirty();
}

bool Player::isAllowedToLoot(Creature const* creature)
{
    if (!creature->isDead() || !creature->IsDamageEnoughForLootingAndReward() || creature->IsLootRewardDisabled())
        return false;

    if (HasPendingBind())
        return false;

    Loot const* loot = &creature->loot;
    if (loot->isLooted()) // nothing to loot or everything looted.
        return false;

    if (!loot->hasItemForAll() && !loot->hasItemFor(this)) // no loot in creature for this player
        return false;

    if (loot->loot_type == LOOT_SKINNING)
        return creature->GetLootRecipientGUID() == GetGUID();

    Group* thisGroup = GetGroup();
    if (!thisGroup)
        return this == creature->GetLootRecipient();
    else if (thisGroup != creature->GetLootRecipientGroup())
        return false;

    switch (thisGroup->GetLootMethod())
    {
        case MASTER_LOOT:
        case FREE_FOR_ALL:
            return true;
        case ROUND_ROBIN:
            // may only loot if the player is the loot roundrobin player
            // or if there are free/quest/conditional item for the player
            if (!loot->roundRobinPlayer || loot->roundRobinPlayer == GetGUID())
                return true;

            return loot->hasItemFor(this);
        case GROUP_LOOT:
        case NEED_BEFORE_GREED:
            // may only loot if the player is the loot roundrobin player
            // or item over threshold (so roll(s) can be launched)
            // or if there are free/quest/conditional item for the player
            if (!loot->roundRobinPlayer || loot->roundRobinPlayer == GetGUID())
                return true;

            if (loot->hasOverThresholdItem())
                return true;

            return loot->hasItemFor(this);
    }

    return false;
}

void Player::_LoadActions(PreparedQueryResult result)
{
    m_actionButtons.clear();

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 button = fields[0].Get<uint8>();
            uint32 action = fields[1].Get<uint32>();
            uint8 type = fields[2].Get<uint8>();
            uint32 linkSpell = fields[3].Get<uint32>();     // MergedWorlds 29-E1: the Ability Link partner, 0 none
            uint8 linkMode = fields[4].Get<uint8>();        // MergedWorlds 29-L C3: its target mode (0 the pair's default) and settings
            uint8 linkFlags = fields[5].Get<uint8>();

            if (ActionButton* ab = addActionButton(button, action, type))
            {
                ab->uState = ACTIONBUTTON_UNCHANGED;
                // MergedWorlds 29-E1 (research 29 section 3.3): a link is kept while its partner spell exists, even when not known now (a class
                // swapped out keeps its links; the partner never joins, design check M3).  A link on a button that holds no spell, or to a
                // spell that no longer exists, is dropped and the row saved changed.  Written directly: the setter would mark every row changed
                if (linkSpell)
                {
                    if (type == ACTION_BUTTON_SPELL && button < MWAbilityLink::MAX_LINK_BUTTON && sSpellMgr->GetSpellInfo(linkSpell))
                    {
                        ab->linkSpell = linkSpell;
                        // MergedWorlds 29-L C3 (PLAN-29L 2.5): a mode past the enum reads as the pair's default and an unknown flag bit is dropped,
                        // the row saved changed.  A known mode the pair does not offer is kept (the press reads it as the default: ResolveMode)
                        uint8 const mode = linkMode < MWAbilityLink::MODE_COUNT ? linkMode : uint8(MWAbilityLink::MODE_DEFAULT);
                        uint8 const flags = linkFlags & MWAbilityLink::LINK_FLAGS_KNOWN;
                        ab->linkMode = mode;
                        ab->linkFlags = flags;
                        if (mode != linkMode || flags != linkFlags)
                        {
                            LOG_INFO("server.mwlink", "Player::_LoadActions: {} ({}) button {} link {}: mode {} flags {} read as mode {} flags {}",
                                GetName(), GetGUID().GetCounter(), button, linkSpell, linkMode, linkFlags, mode, flags);
                            ab->uState = ACTIONBUTTON_CHANGED;
                        }
                    }
                    else
                    {
                        LOG_INFO("server.mwlink", "Player::_LoadActions: {} ({}) button {} action {} type {}: link {} dropped (no spell button, or the partner does not exist)",
                            GetName(), GetGUID().GetCounter(), button, action, type, linkSpell);
                        ab->uState = ACTIONBUTTON_CHANGED;
                    }
                }
            }
            else if (type == ACTION_BUTTON_MW_OUTFIT && button < MAX_ACTION_BUTTONS && IsWellFormedOutfitAction(action))
            {
                // MW-DEV 66e-2 (Lane Core's ruling 2, design 7.2): an outfit button of a world with no transmog now (its module off) is kept as it is: not
                // deleted, not changed, so it is saved unchanged and comes back with the module; the client's login filter hides it meanwhile
                ActionButton& kept = m_actionButtons[button];
                kept.SetActionAndType(action, ACTION_BUTTON_MW_OUTFIT);
                kept.uState = ACTIONBUTTON_UNCHANGED;
                LOG_DEBUG("entities.player.loading", "Player::_LoadActions: {} ({}) button {}: transmog outfit action {} (world {}, index {}) kept; its world has no transmog now",
                    GetName(), GetGUID().GetCounter(), button, action, action >> 8, action & 0xFF);
            }
            else
            {

                LOG_ERROR("entities.player", "ActionButton loading problem, will be deleted from db. player: {}, guid: {}, button: {}, action: {}, type: {}", GetName(), GetGUID().GetCounter(), button, action, type);

                // Will deleted in DB at next save (it can create data until save but marked as deleted)
                m_actionButtons[button].uState = ACTIONBUTTON_DELETED;
            }
        } while (result->NextRow());
    }
}

void Player::_LoadAuras(PreparedQueryResult result, uint32 timediff, std::unordered_set<uint32> const* skipSpellIds /*= nullptr*/)
{
    LOG_DEBUG("entities.player.loading", "Loading auras for player {}", GetGUID().ToString());

    /*                                                     0           1         2           3      4                5           6        7        8        9             10            11
    QueryResult* result = CharacterDatabase.Query("SELECT casterGuid, itemGuid, spell, effectMask, recalculateMask, stackCount, amount0, amount1, amount2, base_amount0, base_amount1, base_amount2,
                                                    12           13          14
                                                    maxDuration, remainTime, remainCharges FROM character_aura WHERE guid = '{}'", GetGUID().GetCounter());
    */

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            int32 damage[MAX_SPELL_EFFECTS];
            int32 baseDamage[MAX_SPELL_EFFECTS];
            ObjectGuid caster_guid = ObjectGuid(fields[0].Get<uint64>());
            ObjectGuid itemGuid = ObjectGuid(fields[1].Get<uint64>());
            uint32 spellid = fields[2].Get<uint32>();
            uint32 effmask = fields[3].Get<uint16>();
            uint32 recalculatemask = fields[4].Get<uint16>();
            uint8 stackcount = fields[5].Get<uint8>();
            damage[0] = fields[6].Get<int32>();
            damage[1] = fields[7].Get<int32>();
            damage[2] = fields[8].Get<int32>();
            baseDamage[0] = fields[9].Get<int32>();
            baseDamage[1] = fields[10].Get<int32>();
            baseDamage[2] = fields[11].Get<int32>();
            int32 maxduration = fields[12].Get<int32>();
            int32 remaintime = fields[13].Get<int32>();
            uint8 remaincharges = fields[14].Get<uint8>();
            // MergedWorlds extended-effects: effects 3 and up follow the stock columns
            for (uint8 i = MAX_SPELL_EFFECTS_DBC; i < MAX_SPELL_EFFECTS; ++i)
            {
                damage[i] = fields[15 + i - MAX_SPELL_EFFECTS_DBC].Get<int32>();
                baseDamage[i] = fields[15 + MAX_SPELL_EFFECTS_EXTENDED + i - MAX_SPELL_EFFECTS_DBC].Get<int32>();
            }

            // MergedWorlds live profile swap: an aura that stayed on the character through the swap is still applied
            if (skipSpellIds && skipSpellIds->find(spellid) != skipSpellIds->end())
                continue;

            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
            if (!spellInfo)
            {
                LOG_ERROR("entities.player", "Unknown aura (spellid {}), ignore.", spellid);
                continue;
            }

            // auras without a caster guid cannot be restored (Aura::TryCreate requires one)
            if (!caster_guid)
            {
                LOG_ERROR("entities.player", "Aura (spellid {}) with empty caster guid, ignore.", spellid);
                continue;
            }

            // Xinef: leave this
            if (spellInfo->HasAura(SPELL_AURA_MOUNTED))
            {
                SetMountBlockId(spellInfo->Id);
                continue;
            }

            // negative effects should continue counting down after logout
            if (remaintime != -1 && ((!spellInfo->IsPositive() && spellInfo->Id != 15007) || spellInfo->HasAttribute(SPELL_ATTR4_AURA_EXPIRES_OFFLINE))) // Xinef: resurrection sickness should not tick when logged off
            {
                if (remaintime / IN_MILLISECONDS <= int32(timediff))
                    continue;

                remaintime -= timediff * IN_MILLISECONDS;
            }

            // prevent wrong values of remaincharges
            if (spellInfo->ProcCharges)
            {
                // we have no control over the order of applying auras and modifiers allow auras
                // to have more charges than value in SpellInfo
                if (remaincharges <= 0/* || remaincharges > spellproto->procCharges*/)
                    remaincharges = spellInfo->ProcCharges;
            }
            else
                remaincharges = 0;

            if (Aura* aura = Aura::TryCreate(spellInfo, effmask, this, nullptr, &baseDamage[0], nullptr, caster_guid, itemGuid))
            {
                if (!aura->CanBeSaved())
                {
                    aura->Remove();
                    continue;
                }

                aura->SetLoadedState(maxduration, remaintime, remaincharges, stackcount, recalculatemask, &damage[0]);
                aura->ApplyForTargets();
                LOG_DEBUG("entities.player", "Added aura spellid {}, effectmask {}", spellInfo->Id, effmask);
            }
        } while (result->NextRow());
    }
}

void Player::_LoadGlyphAuras()
{
    // Stock: the Primary slot's page of the active spec is checked socket by socket, and a glyph that does not exist or does not fit its socket's
    // type is logged and taken out of the page (saved).  MergedWorlds stage 6 chunk 6.4c (research 11a 6.1 and risk 4): the WoW Secondary's pages
    // are never written here: a glyph of theirs that does not exist or does not fit is simply not put in effect (_GetWantedGlyphs)
    for (uint8 i = 0; i < MAX_GLYPH_SLOT_INDEX; ++i)
    {
        if (uint32 glyph = GetGlyph(i))
        {
            if (GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(glyph))
            {
                if (GlyphSlotEntry const* glyphSlotEntry = sGlyphSlotStore.LookupEntry(GetGlyphSlot(i)))
                {
                    if (glyphEntry->TypeFlags == glyphSlotEntry->TypeFlags)
                        continue;
                    else
                        LOG_ERROR("entities.player", "Player {} has glyph with typeflags {} in slot with typeflags {}, removing.", m_name, glyphEntry->TypeFlags, glyphSlotEntry->TypeFlags);
                }
                else
                    LOG_ERROR("entities.player", "Player {} has not existing glyph slot entry {} on index {}", m_name, GetGlyphSlot(i), i);
            }
            else
                LOG_ERROR("entities.player", "Player {} has not existing glyph entry {} on index {}", m_name, glyph, i);

            // On any error remove glyph
            SetGlyph(i, 0, true);
        }
    }

    // MergedWorlds MW-DEV chunk 5b.3 (TODO T102 b): the six glyph fields hold the Primary slot's page of the active spec, as stock SetGlyph and
    // ActivateSpec keep them: the stored glyph id, whether its socket is open at this level or not (stock ActivateSpec writes the page whole, and a
    // level loss closes a socket without touching the field).  Stock never wrote them at a login (only m_Glyphs was filled), so the client's own
    // "already inscribed" test on the page saw nothing until a glyph changed, and the class switch's reload zeroes them; both come here after
    // _LoadGlyphs.  Sockets 6 to 11 (a WoW Secondary's pages) never reach these fields
    for (uint8 i = 0; i < MAX_GLYPH_SLOT_INDEX; ++i)
        SetUInt32Value(PLAYER_FIELD_GLYPHS_1 + i, GetGlyph(i));

    // Stage 6 chunk 6.4c (research 11a 6.2 and 6.3): each page's open sockets by its level (the class set is loaded now: the talent hold level and a
    // WoW Secondary's level are known), PLAYER_GLYPHS_ENABLED, then the glyphs in effect of both active WoW classes' selected pages applied as stock
    // applied the six (a stance-bound glyph's aura is left to the stance).  With one WoW class whose level opens the sockets it uses: the stock six.
    // Inside a game identity form (a reload in it) the masks stay as the form found them, as the socket pass waits
    if (GetFormPowerMask() == 0)
        _ComputeGlyphOpenMasks();
    SetUInt32Value(PLAYER_GLYPHS_ENABLED, GetGlyphPageOpenMask(MW_CLASS_SLOT_PRIMARY));
    uint32 wanted[2][MW_GLYPH_PAGE_SOCKETS];
    _GetWantedGlyphs(wanted);
    _ApplyGlyphsInEffect(wanted, false, true);
}

// MergedWorlds (MW-DEV A1a, astral; plan Rev 1 item 13): a corpse row on an astral twin whose world's plane is closed is turned to bones on the
// live twin Map if one holds it, else its row is deleted; true when it was released.  A physical corpse: false, nothing done.  The login's own
// thread (the world thread: login is not map-threaded)
bool Player::_ReleaseClosedPlaneCorpse(uint32 corpseMapId)
{
    // MW-DEV A1b: also when the character has no astral access (the login put it on the physical map); the class set is loaded here
    if (!MapWorlds::IsAstralMap(corpseMapId) || CanEnterAstralMap(corpseMapId))
        return false;

    bool released = false;
    if (Map* twin = sMapMgr->FindBaseNonInstanceMap(corpseMapId))
        released = twin->ConvertCorpseToBones(GetGUID()) != nullptr;
    if (!released)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CORPSE);
        stmt->SetData(0, GetGUID().GetCounter());
        CharacterDatabase.Execute(stmt);
    }
    _corpseLocation.WorldRelocate();
    LOG_INFO("server.mwastral", "Player::LoadCorpse: player {} ({}) had a corpse on astral map {}, closed to it: released", GetName(), GetGUID().GetCounter(),
        corpseMapId);
    return true;
}

void Player::LoadCorpse(PreparedQueryResult result)
{
    // MergedWorlds (MW-DEV A1a, astral): a living character's corpse row on a closed astral plane is released too (SpawnCorpseBones below looks
    // on the character's own map only)
    if (result && (IsAlive() || HasAtLoginFlag(AT_LOGIN_RESURRECT)))
        _ReleaseClosedPlaneCorpse(result->Fetch()[0].Get<uint16>());

    if (IsAlive() || HasAtLoginFlag(AT_LOGIN_RESURRECT))
        SpawnCorpseBones(false);

    if (!IsAlive())
    {
        // MergedWorlds (MW-DEV A1a, astral; plan Rev 1 item 13): a corpse left on an astral twin whose plane is closed cannot be reached (the
        // login put the character on the physical map), and its location would name the twin to the client: the corpse is released and the
        // character comes back as stock does with no corpse
        if (result && !HasAtLoginFlag(AT_LOGIN_RESURRECT) && _ReleaseClosedPlaneCorpse(result->Fetch()[0].Get<uint16>()))
            result = nullptr;

        if (result && !HasAtLoginFlag(AT_LOGIN_RESURRECT))
        {
            Field* fields = result->Fetch();
            _corpseLocation.WorldRelocate(fields[0].Get<uint16>(), fields[1].Get<float>(), fields[2].Get<float>(), fields[3].Get<float>(), fields[4].Get<float>());
            ApplyModFlag(PLAYER_FIELD_BYTES, PLAYER_FIELD_BYTE_RELEASE_TIMER, !sMapStore.LookupEntry(_corpseLocation.GetMapId())->Instanceable());
        }
        else
            ResurrectPlayer(0.5f);
    }

    RemoveAtLoginFlag(AT_LOGIN_RESURRECT);
}

void Player::_LoadInventory(PreparedQueryResult result, uint32 timeDiff)
{
    //QueryResult* result = CharacterDatabase.Query("SELECT data, text, bag, slot, item, item_template FROM character_inventory JOIN item_instance ON character_inventory.item = item_instance.guid WHERE character_inventory.guid = '{}' ORDER BY bag, slot", GetGUID().GetCounter());
    //NOTE: the "order by `bag`" is important because it makes sure
    //the bagMap is filled before items in the bags are loaded
    //NOTE2: the "order by `slot`" is needed because mainhand weapons are (wrongly?)
    //expected to be equipped before offhand items (TODO: fixme)

    if (result)
    {
        uint32 zoneId = GetZoneId();

        std::map<ObjectGuid::LowType, Bag*> bagMap;                 // fast guid lookup for bags
        std::map<ObjectGuid::LowType, Item*> invalidBagMap;         // fast guid lookup for bags
        std::list<Item*> problematicItems;
        // MergedWorlds T173: the conjured bags the 15-minute rule removed, and their contents, mailed after the loop in this transaction
        MWExpiredConjuredBagMap expiredConjuredBags;
        std::map<ObjectGuid::LowType, std::vector<Item*>> expiredBagContents;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

        // Prevent items from being added to the queue while loading
        m_itemUpdateQueueBlocked = true;
        do
        {
            Field* fields = result->Fetch();
            // MergedWorlds (T1274 part 2, DevOps design; Lane Core): an item whose entry has no template is kept, not deleted, as the auction house
            // and the guild bank do: skipped with one line, its character_inventory row and its item_instance row left as they are, so it loads
            // again once its template is back.  _LoadItem is not reached (its no-template branch deletes both rows; the account bank vault entry,
            // never a saved item, still goes that way).  Its slot reads empty meanwhile
            if (uint32 itemEntry = fields[14].Get<uint32>(); itemEntry != ACCOUNT_BANK_VAULT_ITEM_ENTRY && !sObjectMgr->GetItemTemplate(itemEntry))
            {
                LOG_ERROR("entities.player.items", "Player {} ({}) has item {} (entry {}) with no template: kept, not loaded",
                    GetName(), GetGUID().ToString(), fields[13].Get<uint32>(), itemEntry);
                continue;
            }
            if (Item* item = _LoadItem(trans, zoneId, timeDiff, fields, &expiredConjuredBags))
            {
                ObjectGuid::LowType bagGuid  = fields[11].Get<uint32>();
                uint8  slot     = fields[12].Get<uint8>();

                uint8 err = EQUIP_ERR_OK;
                // Item is not in bag
                if (!bagGuid)
                {
                    item->SetContainer(nullptr);
                    item->SetSlot(slot);

                    if (IsInventoryPos(INVENTORY_SLOT_BAG_0, slot))
                    {
                        ItemPosCountVec dest;
                        err = CanStoreItem(INVENTORY_SLOT_BAG_0, slot, dest, item, false);
                        if (err == EQUIP_ERR_OK)
                            item = StoreItem(dest, item, true);
                    }
                    else if (IsEquipmentPos(INVENTORY_SLOT_BAG_0, slot))
                    {
                        // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 section 5.1 steps 2 and 3): an item in a stock slot 0 to 18
                        // is judged by its owner, the class its group's choice names (the stored choice, else the first class of its world that may
                        // wear it).  One no class may own, or one the stock rules refuse there, is HELD, out of every slot, and placed once the class
                        // containers are loaded (_LoadClassEquipment: another class, its class's container, the bags, the mail last); it is no longer
                        // mailed on the spot.  An item of a world with no class handler, and a bag in a bag slot, are judged as before
                        bool const judgedByClass = slot < EQUIPMENT_SLOT_END && IsItemJudgedByClass(item->GetTemplate());
                        if (judgedByClass && !_ResolveLoadedEquipOwner(slot, item))
                        {
                            _HoldClassEquipItem(item, slot, MW_HELD_EQUIP_NO_OWNER);
                            continue;
                        }
                        // MergedWorlds class system (TODO T30, DESIGN.md B.0 and D7): an item already worn is not taken off at login for its
                        // required level alone, so a class combination's gear a switch put back on above the character's level stays on.  Only
                        // the level test is left out (CanUseItem reads the flag; a module's hook may call CanEquipItem itself, so the flag is up
                        // around it too): proficiency, uniqueness, the hands and the rest are checked as ever, and equipping by the player is
                        // unchanged
                        _equipLevelCheckSuspended = true;
                        uint16 dest;
                        if (sScriptMgr->OnPlayerCheckItemInSlotAtLoadInventory(this, item, slot, err, dest))
                            err = CanEquipItem(slot, dest, item, false, false);
                        _equipLevelCheckSuspended = false;
                        if (err == EQUIP_ERR_OK)
                        {
                            if (item->GetTemplate() && item->GetTemplate()->RequiredLevel > GetLevel())
                                LOG_INFO("server.mwclass", "Player::_LoadInventory: player ({}, name: '{}') wears item ({}, entry: {}) in slot {} above its required level {}",
                                    GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), slot, item->GetTemplate()->RequiredLevel);
                            QuickEquipItem(dest, item);
                        }
                        else if (judgedByClass)
                        {
                            LOG_INFO("server.mwclass", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) in slot {} that the stock rules refuse there (reason {}); it is held for placement",
                                GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), slot, err);
                            _HoldClassEquipItem(item, slot, MW_HELD_EQUIP_REFUSED);
                            continue;
                        }
                    }
                    else if (IsBankPos(INVENTORY_SLOT_BAG_0, slot))
                    {
                        ItemPosCountVec dest;
                        err = CanBankItem(INVENTORY_SLOT_BAG_0, slot, dest, item, false, false);
                        if (err == EQUIP_ERR_OK)
                            item = BankItem(dest, item, true);
                    }
                    // MergedWorlds: a slot no item can be in (old layout leftovers, account bank slots) - mail it instead of losing it
                    else
                        err = EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

                    // Remember bags that may contain items in them
                    if (err == EQUIP_ERR_OK)
                    {
                        if (IsBagPos(item->GetPos()))
                            if (Bag* pBag = item->ToBag())
                                bagMap[item->GetGUID().GetCounter()] = pBag;
                    }
                    else if (IsBagPos(item->GetPos()))
                        if (item->IsBag())
                            invalidBagMap[item->GetGUID().GetCounter()] = item;
                }
                else
                {
                    item->SetSlot(NULL_SLOT);
                    // Item is in the bag, find the bag
                    std::map<ObjectGuid::LowType, Bag*>::iterator itr = bagMap.find(bagGuid);
                    if (itr != bagMap.end())
                    {
                        ItemPosCountVec dest;
                        err = CanStoreItem(itr->second->GetSlot(), slot, dest, item);
                        if (err == EQUIP_ERR_OK)
                            item = StoreItem(dest, item, true);
                    }
                    else if (invalidBagMap.find(bagGuid) != invalidBagMap.end())
                    {
                        std::map<ObjectGuid::LowType, Item*>::iterator iterator = invalidBagMap.find(bagGuid);
                        if (std::find(problematicItems.begin(), problematicItems.end(), iterator->second) != problematicItems.end())
                        {
                            err = EQUIP_ERR_INT_BAG_ERROR;
                        }
                    }
                    else if (expiredConjuredBags.count(bagGuid))
                        err = EQUIP_ERR_INT_BAG_ERROR;      // MergedWorlds T173: its bag was conjured and has expired: mailed below, in a mail that names it
                    else
                    {
                        // MergedWorlds stage 9 chunk 9.1 (MWDevNotes research 13, section 11 risk 3, D321): the stock code deleted the row here and
                        // dropped the object, which left the item_instance row with no place: the item was lost.  It goes to the item error mail
                        // below with the other items that cannot be placed (its row deleted in the same transaction as the mail is written)
                        LOG_ERROR("entities.player", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) which doesnt have a valid bag (Bag GUID: {}, slot: {}). Possible cheat? Item will be sent by mail.",
                                  GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), bagGuid, slot);
                        err = EQUIP_ERR_INT_BAG_ERROR;
                    }
                }

                // Item's state may have changed after storing
                if (err == EQUIP_ERR_OK)
                    item->SetState(ITEM_UNCHANGED, this);
                else if (bagGuid && expiredConjuredBags.count(bagGuid))
                {
                    // MergedWorlds T173: its row deleted in the transaction that writes its mail (as the item error mail's items)
                    item->DeleteFromInventoryDB(trans);
                    expiredBagContents[bagGuid].push_back(item);
                }
                else
                {
                    LOG_ERROR("entities.player", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) which can't be loaded into inventory (Bag GUID: {}, slot: {}) by reason {}. Item will be sent by mail.",
                              GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), bagGuid, slot, err);
                    item->DeleteFromInventoryDB(trans);
                    problematicItems.push_back(item);
                }
            }
        } while (result->NextRow());

        m_itemUpdateQueueBlocked = false;

        // MergedWorlds T173: an expired conjured bag's contents, in mails that name it (a bank bag slot: "your bank")
        for (auto const& contents : expiredBagContents)
        {
            MWExpiredConjuredBag const& bag = expiredConjuredBags[contents.first];
            _MailExpiredConjuredBagContents(trans, contents.first, bag.entry, IsBankPos(INVENTORY_SLOT_BAG_0, bag.slot) ? "your bank" : "your bags", contents.second);
        }

        // Send problematic items by mail
        while (!problematicItems.empty())
        {
            std::string subject = GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM);

            MailDraft draft(subject, "There were problems with equipping item(s).");
            for (uint8 i = 0; !problematicItems.empty() && i < MAX_MAIL_ITEMS; ++i)
            {
                draft.AddItem(problematicItems.front());
                problematicItems.pop_front();
            }
            draft.SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED, 0, MW_KEPT_MAIL_LIFE_DAYS); // MergedWorlds T1369: ten years
        }
        CharacterDatabase.CommitTransaction(trans);
    }
    // MergedWorlds equipment per class (stage 8 chunk 8.1): every worn item's effects are applied once LoadFromDB has placed the class sets
    // (_ApplyAllItemMods after _LoadClassEquipment)
}

bool Player::_CreateAccountBankVaults()
{
    for (uint8 vaultSlot = ACCOUNT_BANK_VAULT_SLOT_START; vaultSlot < WORLD_BANK_VAULT_SLOT_END; ++vaultSlot)
    {
        // MergedWorlds: the light source slot sits between the account vaults and the world vaults
        if (!IsAccountBankVaultSlot(vaultSlot) || m_items[vaultSlot])
            continue;

        // MergedWorlds world bank: only the tabs of the worlds that are on
        uint8 world = GetVaultSlotWorld(vaultSlot);
        if (world != WORLD_BANK_ACCOUNT && !IsWorldBankEnabled(world))
            continue;

        // Fixed guids at the very top of the item range: the vaults are rebuilt at every login and never saved, so they
        // never meet a real item (the guid generator would have to run out first)
        Bag* vault = new Bag();
        if (!vault->Create(ObjectGuid::GetMaxCounter(HighGuid::Item) - 1 - (vaultSlot - ACCOUNT_BANK_VAULT_SLOT_START), ACCOUNT_BANK_VAULT_ITEM_ENTRY, this))
        {
            LOG_ERROR("entities.player", "Player::_CreateAccountBankVaults: could not create the account bank vault (item template {} missing?) for player {}", ACCOUNT_BANK_VAULT_ITEM_ENTRY, GetGUID().ToString());
            delete vault;
            return false;
        }

        vault->SetBinding(true);
        vault->SetContainer(nullptr);
        vault->SetSlot(vaultSlot);
        vault->SetState(ITEM_UNCHANGED, this);
        m_items[vaultSlot] = vault;
        SetGuidValue(GetInventorySlotUpdateField(vaultSlot), vault->GetGUID());
    }
    return true;
}

void Player::SetAccountBankBagSlotCount(uint8 count, uint8 world)
{
    SetByteValue(PLAYER_FIELD_ACCOUNT_BANK_BYTES, world, count);
    m_accountBankSettingsChanged |= uint8(1 << world);
}

// MergedWorlds world bank: only one character of an account is ever in world, so a tab's bags have one owner, wherever they wait
void Player::SetBankBagPage(uint8 world)
{
    if (world == m_bankBagPage || world > MAX_WORLD_BANK_WORLD)
        return;

    for (uint8 i = 0; i < MAX_ACCOUNT_BANK_BAG_SLOT_COUNT; ++i)
    {
        uint8 slot = ACCOUNT_BANK_BAG_SLOT_START + i;
        Item* bag = m_hiddenBankBags[world][i];
        m_hiddenBankBags[world][i] = nullptr;
        m_hiddenBankBags[m_bankBagPage][i] = m_items[slot];
        m_items[slot] = bag;
        SetGuidValue(GetInventorySlotUpdateField(slot), bag ? bag->GetGUID() : ObjectGuid::Empty);
    }
    m_bankBagPage = world;
}

void Player::SetBankTabShowing(uint8 tab)
{
    // Tab 0 is the Character tab or no bank.  Any other is a tab of the account, and its bags come into the slots
    uint8 world = tab ? uint8(tab - 1) : uint8(WORLD_BANK_ACCOUNT);
    if (world > MAX_WORLD_BANK_WORLD || (world != WORLD_BANK_ACCOUNT && !IsWorldBankEnabled(world)) || !m_accountBankLoaded)
        return;

    m_bankTabShowing = tab;
    if (tab)
        SetBankBagPage(world);
    SendBankCurrencyText(world);
}

void Player::SendBankCurrencyText(uint8 world)
{
    if (world == WORLD_BANK_ACCOUNT || m_bankTabShowing != world + 1)
        return;

    WorldPackets::Bank::BankCurrency packet;
    packet.World = world;
    sScriptMgr->OnPlayerBankCurrencyText(this, world, packet.Text);
    SendDirectMessage(packet.Write());
}

// The world of a bag in a bag slot, whichever page it's on
uint8 Player::_GetBankBagWorld(Item const* bag) const
{
    for (uint8 world = 0; world <= MAX_WORLD_BANK_WORLD; ++world)
        if (m_hiddenBankBags[world][bag->GetSlot() - ACCOUNT_BANK_BAG_SLOT_START] == bag)
            return world;
    return m_bankBagPage;
}

// A bag on a page that isn't in the slots, or something inside one
bool Player::_IsOnHiddenBankBagPage(Item* item) const
{
    Item const* holder = item->GetContainer() ? item->GetContainer() : item;
    if (holder->GetBagSlot() != INVENTORY_SLOT_BAG_0 || holder->GetSlot() < ACCOUNT_BANK_BAG_SLOT_START || holder->GetSlot() >= ACCOUNT_BANK_BAG_SLOT_END)
        return false;
    return m_items[holder->GetSlot()] != holder && _GetBankBagWorld(holder) != m_bankBagPage;
}

// The bags of the pages that aren't in the slots.  Each needs what m_items gets from the player's world, client and destructor
std::vector<Item*> Player::_GetHiddenBankBags() const
{
    std::vector<Item*> bags;
    for (uint8 world = 0; world <= MAX_WORLD_BANK_WORLD; ++world)
        for (uint8 i = 0; i < MAX_ACCOUNT_BANK_BAG_SLOT_COUNT; ++i)
            if (m_hiddenBankBags[world][i])
                bags.push_back(m_hiddenBankBags[world][i]);
    return bags;
}

void Player::_LoadAccountBank(PreparedQueryResult settingsResult, PreparedQueryResult itemsResult, uint32 timeDiff)
{
    m_accountBankLoaded = false;
    if (!_CreateAccountBankVaults())
        return;

    // MergedWorlds world bank: one row per tab with a slot bought.  A world that's off has no tab, and its row stays as it is
    SetUInt32Value(PLAYER_FIELD_ACCOUNT_BANK_BYTES, 0);
    if (settingsResult)
    {
        do
        {
            uint8 world = (*settingsResult)[0].Get<uint8>();
            if (world == WORLD_BANK_ACCOUNT || IsWorldBankEnabled(world))
                SetByteValue(PLAYER_FIELD_ACCOUNT_BANK_BYTES, world, std::min<uint8>((*settingsResult)[1].Get<uint8>(), MAX_ACCOUNT_BANK_BAG_SLOT_COUNT));
        } while (settingsResult->NextRow());
    }
    m_accountBankSettingsChanged = 0;

    if (itemsResult)
    {
        uint32 zoneId = GetZoneId();
        std::map<ObjectGuid::LowType, std::pair<Bag*, uint8>> bagMap;  // Each bag and its world
        std::list<Item*> problematicItems;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

        m_itemUpdateQueueBlocked = true;
        do
        {
            Field* fields = itemsResult->Fetch();
            ObjectGuid::LowType bagGuid = fields[11].Get<uint32>();
            uint8 dbSlot = fields[12].Get<uint8>();
            uint8 world = fields[15].Get<uint8>();

            // MergedWorlds world bank: a world that's off keeps its rows as they are.  Its item templates may not exist, and every path
            // below can delete a row or an item, so nothing here looks at it
            if (world != WORLD_BANK_ACCOUNT && !IsWorldBankEnabled(world))
                continue;

            // an item is in one place only: already loaded from this character's inventory or mail, the account row is stale
            ObjectGuid itemGuid = ObjectGuid::Create<HighGuid::Item>(fields[13].Get<uint32>());
            if (GetItemByGuid(itemGuid) || GetMItem(itemGuid.GetCounter()))
            {
                LOG_ERROR("entities.player", "Player::_LoadAccountBank: account {} has item {} in the account bank that player {} also holds. Removing the account bank row.",
                          GetSession()->GetAccountId(), itemGuid.ToString(), GetName());
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                stmt->SetData(0, itemGuid.GetCounter());
                trans->Append(stmt);
                continue;
            }

            Item* item = _LoadItem(trans, zoneId, timeDiff, fields);
            if (!item)
                continue;   // gone for good (broken, holiday over, zone limited...) - _LoadItem already deleted it

            // Where does it go?  Anything out of place is mailed to this character (below)
            uint8 bag = NULL_BAG;
            uint8 slot = NULL_SLOT;
            if (!bagGuid)
            {
                if (dbSlot < ACCOUNT_BANK_ITEM_SLOT_COUNT)
                {
                    bag = GetWorldVaultSlotStart(world) + dbSlot / ACCOUNT_BANK_VAULT_SIZE;
                    slot = dbSlot % ACCOUNT_BANK_VAULT_SIZE;
                }
                else if (dbSlot < ACCOUNT_BANK_DB_BAG_SLOT_START + MAX_ACCOUNT_BANK_BAG_SLOT_COUNT && item->IsBag())
                {
                    bag = INVENTORY_SLOT_BAG_0;
                    slot = ACCOUNT_BANK_BAG_SLOT_START + (dbSlot - ACCOUNT_BANK_DB_BAG_SLOT_START);
                }
            }
            else
            {
                std::map<ObjectGuid::LowType, std::pair<Bag*, uint8>>::const_iterator itr = bagMap.find(bagGuid);
                if (itr != bagMap.end())
                {
                    bag = itr->second.first->GetSlot();
                    slot = dbSlot;
                    world = itr->second.second;
                }
            }

            // MergedWorlds world bank: a tab's bags, and what's in them, go in through its page.  The slots go back to the Account tab below
            SetBankBagPage(world);

            Item* placed = nullptr;
            if (bag != NULL_BAG && GetItemByPos(bag, slot) == nullptr)
            {
                Bag* pBag = bag == INVENTORY_SLOT_BAG_0 ? nullptr : GetBagByPos(bag);
                if (bag == INVENTORY_SLOT_BAG_0 || (pBag && slot < pBag->GetBagSize()))
                {
                    item->SetContainer(nullptr);
                    item->SetSlot(NULL_SLOT);
                    ItemPosCountVec dest;
                    dest.push_back(ItemPosCount((uint16(bag) << 8) | slot, item->GetCount()));
                    placed = StoreItem(dest, item, true);
                }
            }

            if (!placed)
            {
                // the same handling as broken character inventory rows: it leaves the account bank by mail to this character
                LOG_ERROR("entities.player", "Player::_LoadAccountBank: account {} has item ({}, entry: {}) at an unusable account bank position (bag {}, slot {}). Item will be sent by mail to {}.",
                          GetSession()->GetAccountId(), item->GetGUID().ToString(), item->GetEntry(), bagGuid, dbSlot, GetName());
                item->DeleteFromInventoryDB(trans);

                // the mail hands it to this character (account items are saved without an owner)
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ITEM_OWNER);
                stmt->SetData(0, GetGUID().GetCounter());
                stmt->SetData(1, item->GetGUID().GetCounter());
                trans->Append(stmt);

                problematicItems.push_back(item);
                continue;
            }

            // stored as loaded - nothing to save
            placed->SetState(ITEM_UNCHANGED, this);
            if (bag == INVENTORY_SLOT_BAG_0)
                if (Bag* pBag = placed->ToBag())
                    bagMap[placed->GetGUID().GetCounter()] = std::make_pair(pBag, world);
        } while (itemsResult->NextRow());
        m_itemUpdateQueueBlocked = false;
        SetBankBagPage(WORLD_BANK_ACCOUNT);

        while (!problematicItems.empty())
        {
            std::string subject = GetSession()->GetAcoreString(LANG_NOT_EQUIPPED_ITEM);

            MailDraft draft(subject, "There were problems with item(s) in the account bank.");
            for (uint8 i = 0; !problematicItems.empty() && i < MAX_MAIL_ITEMS; ++i)
            {
                draft.AddItem(problematicItems.front());
                problematicItems.pop_front();
            }
            draft.SendMailTo(trans, this, MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED, 0, MW_KEPT_MAIL_LIFE_DAYS); // MergedWorlds T1369: ten years
        }

        CharacterDatabase.CommitTransaction(trans);
    }

    m_accountBankLoaded = true;
}

Item* Player::_LoadItem(CharacterDatabaseTransaction trans, uint32 zoneId, uint32 timeDiff, Field* fields, MWExpiredConjuredBagMap* expiredConjuredBags)
{
    Item* item = nullptr;
    ObjectGuid::LowType itemGuid  = fields[13].Get<uint32>();
    uint32 itemEntry = fields[14].Get<uint32>();
    // MergedWorlds account bank: the vault template is only for the vaults built at login, never a saved item
    ItemTemplate const* proto = itemEntry == ACCOUNT_BANK_VAULT_ITEM_ENTRY ? nullptr : sObjectMgr->GetItemTemplate(itemEntry);
    if (proto)
    {
        bool remove = false;
        item = NewItemOrBag(proto);
        if (item->LoadFromDB(itemGuid, GetGUID(), fields, itemEntry))
        {
            CharacterDatabasePreparedStatement* stmt = nullptr;

            // Do not allow to have item limited to another map/zone in alive state
            if (IsAlive() && item->IsLimitedToAnotherMapOrZone(GetMapId(), zoneId))
            {
                LOG_DEBUG("entities.player.loading", "Player::_LoadInventory: player ({}, name: '{}', map: {}) has item ({}, entry: {}) limited to another map ({}). Deleting item.",
                          GetGUID().ToString(), GetName(), GetMapId(), item->GetGUID().ToString(), item->GetEntry(), zoneId);
                remove = true;
            }
                // "Conjured items disappear if you are logged out for more than 15 minutes"
            else if (timeDiff > 15 * MINUTE && proto->HasFlag(ITEM_FLAG_CONJURED))
            {
                LOG_DEBUG("entities.player.loading", "Player::_LoadInventory: player ({}, name: '{}', diff: {}) has conjured item ({}, entry: {}) with expired lifetime (15 minutes). Deleting item.",
                          GetGUID().ToString(), GetName(), timeDiff, item->GetGUID().ToString(), item->GetEntry());
                // MergedWorlds T173: a bag's contents are not lost with it: the loader mails them (their rows come after the bag's)
                if (expiredConjuredBags && item->IsBag())
                    (*expiredConjuredBags)[itemGuid] = MWExpiredConjuredBag{ itemEntry, fields[12].Get<uint8>() };
                remove = true;
            }
            else if (item->IsRefundable())
            {
                if (item->GetPlayedTime() > (2 * HOUR))
                {
                    LOG_DEBUG("entities.player.loading", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) with expired refund time ({}). Deleting refund data and removing refundable flag.",
                              GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry(), item->GetPlayedTime());
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ITEM_REFUND_INSTANCE);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    item->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_REFUNDABLE);
                }
                else
                {
                    // xinef: sync query
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ITEM_REFUNDS);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    stmt->SetData(1, GetGUID().GetRawValue());
                    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
                    {
                        item->SetRefundRecipient((*result)[0].Get<uint32>());
                        item->SetPaidMoney((*result)[1].Get<uint32>());
                        item->SetPaidExtendedCost((*result)[2].Get<uint16>());
                        AddRefundReference(item->GetGUID());
                    }
                    else
                    {
                        LOG_DEBUG("entities.player.loading", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) with refundable flags, but without data in item_refund_instance. Removing flag.",
                                  GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry());
                        item->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_REFUNDABLE);
                    }
                }
            }
            else if (item->IsBOPTradable())
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ITEM_BOP_TRADE);
                stmt->SetData(0, item->GetGUID().GetCounter());

                if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
                {
                    AllowedLooterSet looters;
                    for (std::string_view guidStr : Acore::Tokenize((*result)[0].Get<std::string_view>(), ' ', false))
                    {
                        if (Optional<ObjectGuid::LowType> guid = Acore::StringTo<ObjectGuid::LowType>(guidStr))
                        {
                            looters.insert(ObjectGuid::Create<HighGuid::Player>(*guid));
                        }
                        else
                        {
                            LOG_WARN("entities.player.loading", "Player::_LoadInventory: invalid item_soulbound_trade_data GUID '{}' for item {}. Skipped.", guidStr, item->GetGUID().ToString());
                        }
                    }

                    if (looters.size() > 1 && item->GetTemplate()->GetMaxStackSize() == 1 && item->IsSoulBound())
                    {
                        item->SetSoulboundTradeable(looters);
                        AddTradeableItem(item);
                    }
                    else
                        item->ClearSoulboundTradeable(this);
                }
                else
                {
                    LOG_DEBUG("entities.player.loading", "Player::_LoadInventory: player ({}, name: '{}') has item ({}, entry: {}) with ITEM_FIELD_FLAG_BOP_TRADEABLE flag, but without data in item_soulbound_trade_data. Removing flag.",
                              GetGUID().ToString(), GetName(), item->GetGUID().ToString(), item->GetEntry());
                    item->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_BOP_TRADEABLE);
                }
            }
            else if (proto->HolidayId)
            {
                // matches on holiday id alone, unlike IsHolidayActive(): a stage aware check here
                // would delete holiday items on login while a building stage runs
                remove = true;
                GameEventMgr::GameEventDataMap const& events = sGameEventMgr->GetEventMap();
                GameEventMgr::ActiveEvents const& activeEventsList = sGameEventMgr->GetActiveEventList();
                for (GameEventMgr::ActiveEvents::const_iterator itr = activeEventsList.begin(); itr != activeEventsList.end(); ++itr)
                {
                    if (uint32(events[*itr].HolidayId) == proto->HolidayId)
                    {
                        remove = false;
                        break;
                    }
                }
            }
        }
        else
        {
            LOG_ERROR("entities.player", "Player::_LoadInventory: player ({}, name: '{}') has broken item (GUID: {}, entry: {}) in inventory. Deleting item.",
                      GetGUID().ToString(), GetName(), itemGuid, itemEntry);
            remove = true;
        }
        // Remove item from inventory if necessary
        if (remove)
        {
            Item::DeleteFromInventoryDB(trans, itemGuid);
            item->FSetState(ITEM_REMOVED);
            item->SaveToDB(trans);                           // it also deletes item object!
            item = nullptr;
        }
    }
    else
    {
        LOG_ERROR("entities.player", "Player::_LoadInventory: player ({}, name: '{}') has unknown item (entry: {}) in inventory. Deleting item.",
                  GetGUID().ToString(), GetName(), itemEntry);
        Item::DeleteFromInventoryDB(trans, itemGuid);
        Item::DeleteFromDB(trans, itemGuid);
    }
    return item;
}

// load mailed item which should receive current player
Item* Player::_LoadMailedItem(ObjectGuid const& playerGuid, Player* player, uint32 mailId, Mail* mail, Field* fields)
{
    ObjectGuid::LowType itemGuid = fields[11].Get<uint32>();
    uint32 itemEntry = fields[12].Get<uint32>();

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
    if (!proto)
    {
        // MergedWorlds (T1274 part 2, DevOps design; Lane Core): an item whose entry has no template is kept, not deleted, as the auction house and
        // the guild bank do: skipped with one line, its mail_items row and its item_instance row left as they are, so it comes back with its
        // template.  The mail shows without it; the mail remembers it so a save of the mail does not write has_items 0 (_SaveMail)
        LOG_ERROR("entities.player.items", "Player {} ({}) has item {} (entry {}) in mail ({}) with no template: kept, not loaded",
            player ? player->GetName() : "<unknown>", playerGuid.ToString(), itemGuid, itemEntry, mailId);
        if (mail)
            mail->mwKeptItems = true;
        return nullptr;
    }

    Item* item = NewItemOrBag(proto);

    ObjectGuid ownerGuid = fields[13].Get<uint32>() ? ObjectGuid::Create<HighGuid::Player>(fields[13].Get<uint32>()) : ObjectGuid::Empty;
    if (!item->LoadFromDB(itemGuid, ownerGuid, fields, itemEntry))
    {
        LOG_ERROR("entities.player", "Player::_LoadMailedItems: Item (GUID: {}) in mail ({}) doesn't exist, deleted from mail.", itemGuid, mailId);

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_ITEM);
        stmt->SetData(0, itemGuid);
        CharacterDatabase.Execute(stmt);

        item->FSetState(ITEM_REMOVED);

        CharacterDatabaseTransaction temp = CharacterDatabaseTransaction(nullptr);
        item->SaveToDB(temp);
        return nullptr;
    }

    // Rehydrate looters for BoP-tradeable mail items; only the LFG mail path writes this flag, gated on the same config.
    if (item->IsBOPTradable() && sWorld->getBoolConfig(CONFIG_SET_BOP_ITEM_TRADEABLE))
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ITEM_BOP_TRADE);
        stmt->SetData(0, item->GetGUID().GetCounter());

        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            AllowedLooterSet looters;
            for (std::string_view guidStr : Acore::Tokenize((*result)[0].Get<std::string_view>(), ' ', false))
            {
                if (Optional<ObjectGuid::LowType> guid = Acore::StringTo<ObjectGuid::LowType>(guidStr))
                    looters.insert(ObjectGuid::Create<HighGuid::Player>(*guid));
                else
                    LOG_WARN("entities.player.loading", "Player::_LoadMailedItem: invalid item_soulbound_trade_data GUID '{}' for item {}. Skipped.", guidStr, item->GetGUID().ToString());
            }

            if (looters.size() > 1 && proto->GetMaxStackSize() == 1 && item->IsSoulBound())
                item->SetSoulboundTradeable(looters);
            else
                item->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_BOP_TRADEABLE);
        }
        else
            item->RemoveFlag(ITEM_FIELD_FLAGS, ITEM_FIELD_FLAG_BOP_TRADEABLE);
    }

    if (mail)
    {
        mail->AddItem(itemGuid, itemEntry);
    }

    if (player)
    {
        player->AddMItem(item);
    }

    return item;
}

void Player::_LoadMail(PreparedQueryResult mailsResult, PreparedQueryResult mailItemsResult)
{
    time_t cur_time = GameTime::GetGameTime().count();

    m_mail.clear();

    std::unordered_map<uint32, Mail*> mailById;

    if (mailsResult)
    {
        do
        {
            Field* fields = mailsResult->Fetch();
            Mail* m = new Mail;

            m->messageID      = fields[0].Get<uint32>();
            m->messageType    = fields[1].Get<uint8>();
            m->sender         = fields[2].Get<uint32>();
            m->receiver       = fields[3].Get<uint32>();
            m->subject        = fields[4].Get<std::string>();
            m->body           = fields[5].Get<std::string>();
            m->expire_time    = time_t(fields[6].Get<uint32>());
            m->deliver_time   = time_t(fields[7].Get<uint32>());
            m->money          = fields[8].Get<uint32>();
            m->COD            = fields[9].Get<uint32>();
            m->checked        = fields[10].Get<uint8>();
            m->stationery     = fields[11].Get<uint8>();
            m->mailTemplateId = fields[12].Get<int16>();
            bool has_items    = fields[13].Get<bool>();

            // MergedWorlds C4 (Lane Core; the Integrator's ruling): a "Kept in Midgard" mail holding items never expires.  The expiry pass leaves it
            // (MailMgr::ReturnOrDeleteOldMails); here it is loaded and its life renewed (ten years, as when sent), saved by the next _SaveMail, so the
            // mail list (it hides an expired mail) shows it again
            bool mwKeptRenewed = false;
            if (cur_time > m->expire_time && has_items && (m->checked & MAIL_CHECK_MASK_MW_KEPT))
            {
                LOG_INFO("entities.player", "Player::_LoadMail: player {} ({}): kept mail {} expired while holding items; its life is renewed", GetName(),
                    GetGUID().GetCounter(), m->messageID);
                m->expire_time = cur_time + time_t(MW_KEPT_MAIL_LIFE_DAYS) * DAY;
                mwKeptRenewed = true;
            }

            if (cur_time > m->expire_time)
            {
                // Drop empty expired mail now; mail with items or money is left
                // for ReturnOrDeleteOldMails, which owns return-to-sender handling
                if (!has_items && !m->money && !m->COD)
                {
                    LOG_DEBUG("entities.player", "Player::_LoadMail: Mail ({}) has expired - deleted.", m->messageID);
                    sMailMgr->DeleteEmptyExpiredMail(m->messageID, GetGUID().GetCounter());
                }
                else
                    LOG_DEBUG("entities.player", "Player::_LoadMail: Mail ({}) has expired - ignored.", m->messageID);

                delete m;
                continue;
            }

            if (m->mailTemplateId && !sMailTemplateStore.LookupEntry(m->mailTemplateId))
            {
                LOG_ERROR("entities.player", "Player::_LoadMail: Mail ({}) has nonexistent MailTemplateId ({}), remove at load", m->messageID, m->mailTemplateId);
                m->mailTemplateId = 0;
            }

            m->state = MAIL_STATE_UNCHANGED;
            if (mwKeptRenewed)  // MergedWorlds C4: the renewed life is saved
            {
                m->state = MAIL_STATE_CHANGED;
                m_mailsUpdated = true;
            }

            m_mail.push_back(m);
            mailById[m->messageID] = m;
        } while (mailsResult->NextRow());
    }

    if (mailItemsResult)
    {
        do
        {
            Field* fields = mailItemsResult->Fetch();
            uint32 mailId = fields[14].Get<uint32>();
            _LoadMailedItem(GetGUID(), this, mailId, mailById[mailId], fields);
        } while (mailItemsResult->NextRow());
    }

    UpdateNextMailTimeAndUnreads();
}

void Player::LoadPet()
{
    //fixme: the pet should still be loaded if the player is not in world
    // just not added to the map
    if (m_petStable && IsInWorld())
    {
        // MergedWorlds 24-P3 (Rev 1 C.5): the focused pet and every held one
        if (IsClassPetsEnabled())
        {
            _LoadClassPets();
            return;
        }

        Pet* pet = new Pet(this);
        if (!pet->LoadPetFromDB(this, 0, 0, true))
            delete pet;
    }
}

// MergedWorlds 24-P3 (Rev 1 C.5, C.7, Q-T): run with the class set loaded (login, FinishProfileSwap, a switch that did not commit).
//  1. The focused pet: of CurrentPet and the second slot-0 row (ClassPets, WasCurrent), the one whose class is seated first (Primary, Secondary,
//     Bonus, then none).  When neither is seated (a stale row) or there is no slot-0 row, the first seated class's ClassPets row is promoted.
//     A slot-0 row that is not chosen waits in ClassPets: held if its class is seated, else left alone.
//  2. Every other ClassPets row whose class is seated and usable at the place loads held, one per bucket.  A second row of a bucket already out
//     (bad data) stays in memory as an unslotted row (logged once); its row is not touched.
//  Nothing is deleted; the next save writes each row's slot from its held flag.  A mounted login records each into its bucket (LoadPetFromDB)
void Player::_LoadClassPets()
{
    PetStable& petStable = *m_petStable;

    // Review P3a-6: pets already out (a class switch that kept held pets, a focused pet out) are never chosen, moved or loaded again; a live
    // focused pet keeps the focus, and every live class pet's bucket counts as out in step 2
    bool const focusLive = GetPet() != nullptr || (petStable.CurrentPet && _IsPetNumberLive(petStable.CurrentPet->PetNumber));

    // 1. the focus
    int32 chosen = -2;                  // -2 none, -1 CurrentPet, else the ClassPets index
    uint8 chosenBucket = MAX_MW_PET_BUCKETS;
    bool seated = false;
    if (focusLive)
        chosen = -3;                    // -3: the focus is out already (nothing below chooses or loads one)
    else if (petStable.CurrentPet)
    {
        uint8 const bucket = _PetInfoBucket(*petStable.CurrentPet, seated);
        if (seated)
        {
            chosen = -1;
            chosenBucket = bucket;
        }
    }
    for (int32 i = 0; chosen != -3 && i < int32(petStable.ClassPets.size()); ++i)
    {
        if (!petStable.ClassPets[i].WasCurrent || _IsPetNumberLive(petStable.ClassPets[i].PetNumber))
            continue;
        uint8 const bucket = _PetInfoBucket(petStable.ClassPets[i], seated);
        if (seated && bucket < chosenBucket)
        {
            chosen = i;
            chosenBucket = bucket;
        }
    }
    // MergedWorlds 24-P3b (S5, Q-1): no promote while the frame holds the dismiss-first guardian noted at its cast (one a class switch kept:
    // Feral Spirit, Shadowfiend); the rows load held, as before the switch, and the handover promotes one when the guardian ends (Unit::SetMinion)
    ObjectGuid const framedGuardian = (chosen == -2 && GetMinionGUID() && GetMinionGUID() == m_mwSlotGuardian) ? m_mwSlotGuardian : ObjectGuid::Empty;
    if (framedGuardian)
    {
        Creature const* guardian = IsInWorld() ? GetMap()->GetCreature(framedGuardian) : nullptr;
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3b: {}: no held pet takes the focus: slot guardian {} (entry {}, spell {}) holds the frame", GetName(),
            framedGuardian.ToString(), guardian ? guardian->GetEntry() : 0, guardian ? guardian->GetUInt32Value(UNIT_CREATED_BY_SPELL) : 0);
    }
    else if (chosen == -2)
    {
        for (int32 i = 0; i < int32(petStable.ClassPets.size()); ++i)
        {
            if (_IsPetNumberLive(petStable.ClassPets[i].PetNumber))
                continue;
            uint8 const bucket = _PetInfoBucket(petStable.ClassPets[i], seated);
            if (seated && bucket < chosenBucket)
            {
                chosen = i;
                chosenBucket = bucket;
            }
        }
    }

    if (chosen >= 0)
    {
        // The chosen row takes CurrentPet; a slot-0 row there (lower in the seat order, or stale) waits in ClassPets
        PetStable::PetInfo chosenInfo = std::move(petStable.ClassPets[chosen]);
        petStable.ClassPets.erase(petStable.ClassPets.begin() + chosen);
        chosenInfo.WasCurrent = false;
        if (petStable.CurrentPet)
        {
            petStable.CurrentPet->WasCurrent = true;
            petStable.ClassPets.push_back(std::move(*petStable.CurrentPet));
        }
        petStable.CurrentPet = std::move(chosenInfo);
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3: {} login: pet number {} (bucket {}) takes the focus", GetName(), petStable.CurrentPet->PetNumber,
            uint32(chosenBucket));
    }

    // No row of a seated class at all: CurrentPet still loads as stock (its own class or none decides nothing more here)
    if (chosen == -2 && petStable.CurrentPet)
        chosenBucket = _PetInfoBucket(*petStable.CurrentPet, seated);

    uint32 const focusedNumber = (petStable.CurrentPet && !focusLive) ? petStable.CurrentPet->PetNumber : 0;
    if (focusedNumber)
    {
        m_mwFocusedBucket = chosenBucket < MAX_MW_PET_BUCKETS ? chosenBucket : MW_PET_BUCKET_CHARACTER;
        Pet* pet = new Pet(this);
        if (!pet->LoadPetFromDB(this, 0, 0, true))
            delete pet;
    }

    // 2. the held pets
    bool bucketOut[MAX_MW_PET_BUCKETS] = { };
    if (focusedNumber && chosenBucket < MAX_MW_PET_BUCKETS)
        bucketOut[chosenBucket] = true;
    for (Pet* live : GetClassPets())
    {
        uint8 const bucket = _ClassPetBucket(live->GetGUID());
        bucketOut[bucket < MAX_MW_PET_BUCKETS ? bucket : BucketForPet(live)] = true;
    }

    std::vector<uint32> heldNumbers;
    std::vector<uint32> extraNumbers;
    for (PetStable::PetInfo& info : petStable.ClassPets)
    {
        info.WasCurrent = false;
        if (_IsPetNumberLive(info.PetNumber))
            continue;                           // out already (review P3a-6)
        // Review P3a-8: the place test takes the world the bucket was resolved from (an unstamped row's raw MWWorld is MW_CLASS_WORLD_NONE)
        uint8 world = MW_CLASS_WORLD_NONE;
        uint8 const bucket = _PetInfoBucket(info, seated, &world);
        if (!seated || !_IsClassPetPlaceUsable(bucket, world))
            continue;
        if (bucketOut[bucket])
        {
            extraNumbers.push_back(info.PetNumber);
            continue;
        }
        bucketOut[bucket] = true;
        heldNumbers.push_back(info.PetNumber);
    }

    for (uint32 petNumber : extraNumbers)
    {
        auto itr = std::find_if(petStable.ClassPets.begin(), petStable.ClassPets.end(), [petNumber](PetStable::PetInfo const& info)
        {
            return info.PetNumber == petNumber;
        });
        if (itr == petStable.ClassPets.end())
            continue;
        LOG_INFO("entities.pet", "MergedWorlds 24-P3: {} pet number {}: a second pet row of a bucket already out, kept unslotted in memory (row not touched)",
            GetName(), petNumber);
        petStable.UnslottedPets.push_back(std::move(*itr));
        petStable.ClassPets.erase(itr);
    }

    for (uint32 petNumber : heldNumbers)
    {
        Pet* pet = new Pet(this);
        if (!pet->LoadPetFromDB(this, 0, petNumber, true, 0, false, true))
            delete pet;
    }
}

void Player::_LoadQuestStatus(PreparedQueryResult result)
{
    uint16 slot = 0;

    ////                                                       0      1       2        3        4           5          6         7           8           9           10
    //QueryResult* result = CharacterDatabase.Query("SELECT quest, status, explored, timer, mobcount1, mobcount2, mobcount3, mobcount4, itemcount1, itemcount2, itemcount3,
    //                                                    11          12          13           14
    //                                                itemcount4, itemcount5, itemcount6, playercount FROM character_queststatus WHERE guid = '{}'", GetGUID().GetCounter());

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();

            uint32 quest_id = fields[0].Get<uint32>();
            // used to be new, no delete?
            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (quest)
            {
                // find or create
                QuestStatusData& questStatusData = m_QuestStatus[quest_id];

                uint8 qstatus = fields[1].Get<uint8>();
                if (qstatus < MAX_QUEST_STATUS)
                    questStatusData.Status = QuestStatus(qstatus);
                else
                {
                    questStatusData.Status = QUEST_STATUS_INCOMPLETE;
                    LOG_ERROR("entities.player", "Player {} ({}) has invalid quest {} status ({}), replaced by QUEST_STATUS_INCOMPLETE(3).",
                              GetName(), GetGUID().ToString(), quest_id, qstatus);
                }

                questStatusData.Explored = (fields[2].Get<uint8>() > 0);

                time_t quest_time = time_t(fields[3].Get<uint32>());

                if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_TIMED) && !GetQuestRewardStatus(quest_id))
                {
                    AddTimedQuest(quest_id);

                    if (quest_time <= GameTime::GetGameTime().count())
                        questStatusData.Timer = 1;
                    else
                        questStatusData.Timer = uint32((quest_time - GameTime::GetGameTime().count()) * IN_MILLISECONDS);
                }
                else
                    quest_time = 0;

                for (uint32 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                    questStatusData.CreatureOrGOCount[i] = fields[4 + i].Get<uint16>();

                for (uint32 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
                    questStatusData.ItemCount[i] = fields[8 + i].Get<uint16>();

                questStatusData.PlayerCount = fields[14].Get<uint16>();

                // add to quest log
                if (slot < MAX_QUEST_LOG_SIZE && questStatusData.Status != QUEST_STATUS_NONE)
                {
                    SetQuestSlot(slot, quest_id, uint32(quest_time)); // cast can't be helped

                    if (questStatusData.Status == QUEST_STATUS_COMPLETE)
                        SetQuestSlotState(slot, QUEST_STATE_COMPLETE);
                    else if (questStatusData.Status == QUEST_STATUS_FAILED)
                        SetQuestSlotState(slot, QUEST_STATE_FAIL);

                    for (uint8 idx = 0; idx < QUEST_OBJECTIVES_COUNT; ++idx)
                        if (questStatusData.CreatureOrGOCount[idx])
                            SetQuestSlotCounter(slot, idx, questStatusData.CreatureOrGOCount[idx]);

                    if (questStatusData.PlayerCount)
                        SetQuestSlotCounter(slot, QUEST_PVP_KILL_SLOT, questStatusData.PlayerCount);

                    ++slot;
                }

                LOG_DEBUG("entities.player.loading", "Quest status is ({}) for quest ({}) for player ({})", questStatusData.Status, quest_id, GetGUID().ToString());
            }
        } while (result->NextRow());
    }

    // clear quest log tail
    for (uint16 i = slot; i < MAX_QUEST_LOG_SIZE; ++i)
        SetQuestSlot(i, 0);
}

void Player::_LoadQuestStatusRewarded(PreparedQueryResult result)
{
    // SELECT quest FROM character_queststatus_rewarded WHERE guid = ?

    if (result)
    {
        m_RewardedQuests.rehash(result->GetRowCount());
        do
        {
            Field* fields = result->Fetch();

            uint32 quest_id = fields[0].Get<uint32>();
            // used to be new, no delete?
            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (quest)
            {
                // learn rewarded spell if unknown
                learnQuestRewardedSpells(quest);

                // set rewarded title if any
                if (quest->GetCharTitleId())
                {
                    if (CharTitlesEntry const* titleEntry = sCharTitlesStore.LookupEntry(quest->GetCharTitleId()))
                        SetTitle(titleEntry);
                }

                if (quest->GetBonusTalents())
                    m_questRewardTalentCount += quest->GetBonusTalents();
            }

            m_RewardedQuests.insert(quest_id);
        } while (result->NextRow());
    }
}

void Player::_LoadDailyQuestStatus(PreparedQueryResult result)
{
    for (uint32 quest_daily_idx = 0; quest_daily_idx < PLAYER_MAX_DAILY_QUESTS; ++quest_daily_idx)
        SetUInt32Value(PLAYER_FIELD_DAILY_QUESTS_1 + quest_daily_idx, 0);

    m_DFQuests.clear();

    //QueryResult* result = CharacterDatabase.Query("SELECT quest, time FROM character_queststatus_daily WHERE guid = '{}'", GetGUID().GetCounter());

    if (result)
    {
        uint32 quest_daily_idx = 0;

        do
        {
            Field* fields = result->Fetch();
            if (Quest const* qQuest = sObjectMgr->GetQuestTemplate(fields[0].Get<uint32>()))
            {
                if (qQuest->IsDFQuest())
                {
                    m_DFQuests.insert(qQuest->GetQuestId());
                    m_lastDailyQuestTime = time_t(fields[1].Get<uint32>());
                    continue;
                }
            }

            if (quest_daily_idx >= PLAYER_MAX_DAILY_QUESTS)  // max amount with exist data in query
            {
                LOG_ERROR("entities.player", "Player ({}) have more 25 daily quest records in `charcter_queststatus_daily`", GetGUID().ToString());
                break;
            }

            uint32 quest_id = fields[0].Get<uint32>();

            // save _any_ from daily quest times (it must be after last reset anyway)
            m_lastDailyQuestTime = time_t(fields[1].Get<uint32>());

            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (!quest)
                continue;

            SetUInt32Value(PLAYER_FIELD_DAILY_QUESTS_1 + quest_daily_idx, quest_id);
            ++quest_daily_idx;

            LOG_DEBUG("entities.player.loading", "Daily quest ({}) cooldown for player ({})", quest_id, GetGUID().ToString());
        } while (result->NextRow());
    }

    m_DailyQuestChanged = false;
}

void Player::_LoadWeeklyQuestStatus(PreparedQueryResult result)
{
    m_weeklyquests.clear();

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 quest_id = fields[0].Get<uint32>();
            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (!quest)
                continue;

            m_weeklyquests.insert(quest_id);
            LOG_DEBUG("entities.player.loading", "Weekly quest ({}) cooldown for player ({})", quest_id, GetGUID().ToString());
        } while (result->NextRow());
    }

    m_WeeklyQuestChanged = false;
}

void Player::_LoadSeasonalQuestStatus(PreparedQueryResult result)
{
    m_seasonalquests.clear();

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 quest_id = fields[0].Get<uint32>();
            uint32 event_id = fields[1].Get<uint32>();
            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (!quest)
                continue;

            m_seasonalquests[event_id].insert(quest_id);
            LOG_DEBUG("entities.player.loading", "Seasonal quest ({}) cooldown for player ({})", quest_id, GetGUID().ToString());
        } while (result->NextRow());
    }

    m_SeasonalQuestChanged = false;
}

void Player::_LoadMonthlyQuestStatus(PreparedQueryResult result)
{
    m_monthlyquests.clear();

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 quest_id = fields[0].Get<uint32>();
            Quest const* quest = sObjectMgr->GetQuestTemplate(quest_id);
            if (!quest)
                continue;

            m_monthlyquests.insert(quest_id);
            LOG_DEBUG("entities.player.loading", "Monthly quest ({}) cooldown for player ({})", quest_id, GetGUID().ToString());
        } while (result->NextRow());
    }

    m_MonthlyQuestChanged = false;
}

void Player::_LoadSpells(PreparedQueryResult result)
{
    //QueryResult* result = CharacterDatabase.Query("SELECT spell, specMask FROM character_spell WHERE guid = '{}'", GetGUID().GetCounter());

    if (result)
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 spellId = fields[0].Get<uint32>();
            uint8 specMask = fields[1].Get<uint8>();

            // MergedWorlds class system, stage 6 chunk 6.2 (research 11 sections 3.3 and 3.7): a live row of a gated spell is held back from the map;
            // _LoadClassSpellGate takes it into the learned record and adds it only if it is unlocked, so a locked passive is never cast.  Stage 6 chunk
            // 6.5b (D225, the owner's 4b option B, changing D88's fourth case): also one no active class has a level row for: it goes into the record
            // at once and is dormant (hidden, W2) until a class that has it is active and at its level
            if (IsClassSpellGateOn() && sMWClassMgr->IsGatedSpell(spellId))
            {
                m_mwHeldBackLiveSpells.emplace_back(spellId, specMask);
                continue;
            }

            if (CheckSkillLearnedBySpell(spellId))
                addSpell(spellId, specMask, true);
            else
            {
                // Spell was never addSpell()'d, so removeSpell is often a no-op and would
                // leave an orphan character_spell row (MySQL 1062 on later re-learn/save).
                // MergedWorlds (stage 6 chunk 6.2): a clean-up, not an unlearn: a learned class spell stays learned
                bool const keepLearned = m_mwKeepLearnedOnRemove;
                m_mwKeepLearnedOnRemove = true;
                removeSpell(spellId, SPEC_MASK_ALL, false);
                m_mwKeepLearnedOnRemove = keepLearned;

                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SPELL_BY_SPELL);
                stmt->SetData(0, GetGUID().GetRawValue());
                stmt->SetData(1, spellId);
                CharacterDatabase.Execute(stmt);
            }
        } while (result->NextRow());
    }
}

void Player::_LoadGroup()
{
    if (ObjectGuid groupId = sCharacterCache->GetCharacterGroupGuidByGuid(GetGUID()))
    {
        if (Group* group = sGroupMgr->GetGroupByGUID(groupId.GetCounter()))
        {
            if (group->GetMemberGroup(GetGUID()) <= MAX_RAID_SUBGROUPS)
            {
                if (group->IsLeader(GetGUID()))
                {
                    SetPlayerFlag(PLAYER_FLAGS_GROUP_LEADER);
                }

                uint8 subgroup = group->GetMemberGroup(GetGUID());
                SetGroup(group, subgroup);

                // the group leader may change the instance difficulty while the player is offline
                SetDungeonDifficulty(group->GetDungeonDifficulty());
                SetRaidDifficulty(group->GetRaidDifficulty());
            }
        }
    }

    if (!GetGroup() || !GetGroup()->IsLeader(GetGUID()))
        RemovePlayerFlag(PLAYER_FLAGS_GROUP_LEADER);
}

void Player::BindToInstance()
{
    InstanceSave* mapSave = sInstanceSaveMgr->GetInstanceSave(_pendingBindId);
    if (!mapSave) //it seems sometimes mapSave is nullptr, but I did not check why
        return;

    WorldPacket data(SMSG_INSTANCE_SAVE_CREATED, 4);
    data << uint32(0);
    SendDirectMessage(&data);
    sInstanceSaveMgr->PlayerBindToInstance(this->GetGUID(), mapSave, true, this);
}

void Player::SendRaidInfo()
{
    uint32 counter = 0;

    WorldPacket data(SMSG_RAID_INSTANCE_INFO, 4);

    std::size_t p_counter = data.wpos();
    data << uint32(counter);                                // placeholder

    time_t now = GameTime::GetGameTime().count();

    for (uint8 i = 0; i < MAX_DIFFICULTY; ++i)
    {
        BoundInstancesMap const& m_boundInstances = sInstanceSaveMgr->PlayerGetBoundInstances(GetGUID(), Difficulty(i));
        for (BoundInstancesMap::const_iterator itr = m_boundInstances.begin(); itr != m_boundInstances.end(); ++itr)
        {
            if (itr->second.perm)
            {
                InstanceSave* save = itr->second.save;
                time_t resetTime = itr->second.extended ? save->GetExtendedResetTime() : save->GetResetTime();
                // MW-DEV A1b review M2, UNTIL A2: a twin raid bind is shown to a client session on its data map
                data << uint32(IsAstralClientGuarded() ? MapWorlds::GetDataMapId(save->GetMapId()) : save->GetMapId()); // map id
                data << uint32(save->GetDifficulty());      // difficulty
                data << ObjectGuid::Create<HighGuid::Instance>(save->GetInstanceId()); // instance id
                data << uint8(1);                           // expired = 0
                data << uint8(itr->second.extended ? 1 : 0);// extended = 1
                data << uint32(resetTime >= now ? resetTime - now : 0); // reset time
                ++counter;
            }
        }
    }
    data.put<uint32>(p_counter, counter);
    SendDirectMessage(&data);
}

/*
- called on every successful teleportation to a map
*/
void Player::SendSavedInstances()
{
    bool hasBeenSaved = false;
    WorldPacket data;

    for (uint8 i = 0; i < MAX_DIFFICULTY; ++i)
    {
        BoundInstancesMap const& m_boundInstances = sInstanceSaveMgr->PlayerGetBoundInstances(GetGUID(), Difficulty(i));
        for (BoundInstancesMap::const_iterator itr = m_boundInstances.begin(); itr != m_boundInstances.end(); ++itr)
        {
            if (itr->second.perm)                               // only permanent binds are sent
            {
                hasBeenSaved = true;
                break;
            }
        }
    }

    //Send opcode 811. true or false means, whether you have current raid/heroic instances
    data.Initialize(SMSG_UPDATE_INSTANCE_OWNERSHIP);
    data << uint32(hasBeenSaved);
    SendDirectMessage(&data);

    if (!hasBeenSaved)
        return;

    for (uint8 i = 0; i < MAX_DIFFICULTY; ++i)
    {
        BoundInstancesMap const& m_boundInstances = sInstanceSaveMgr->PlayerGetBoundInstances(GetGUID(), Difficulty(i));
        for (BoundInstancesMap::const_iterator itr = m_boundInstances.begin(); itr != m_boundInstances.end(); ++itr)
        {
            if (itr->second.perm)
            {
                data.Initialize(SMSG_UPDATE_LAST_INSTANCE);
                data << uint32(itr->second.save->GetMapId());
                SendDirectMessage(&data);
            }
        }
    }
}

void Player::PrettyPrintRequirementsQuestList(std::vector<ProgressionRequirement const*> const& missingQuests) const
{
    LocaleConstant loc_idx = GetSession()->GetSessionDbLocaleIndex();
    for (ProgressionRequirement const* missingReq : missingQuests)
    {
        Quest const* questTemplate = sObjectMgr->GetQuestTemplate(missingReq->id);
        if (!questTemplate)
        {
            continue;
        }

        std::string questTitle = questTemplate->GetTitle();
        if (QuestLocale const* questLocale = sObjectMgr->GetQuestLocale(questTemplate->GetQuestId()))
        {
            ObjectMgr::GetLocaleString(questLocale->Title, loc_idx, questTitle);
        }

        std::stringstream stream;
        stream << "|cffff7c0a|Hquest:";
        stream << questTemplate->GetQuestId();
        stream << ":";
        stream << questTemplate->GetQuestLevel();
        stream << "|h[";
        stream << questTitle;
        stream << "]|h|r";

        if (missingReq->note.empty())
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {}", stream.str());
        }
        else
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {} {} {}", stream.str(), sObjectMgr->GetAcoreString(LANG_ACCESS_REQUIREMENT_NOTE, loc_idx), missingReq->note);
        }
    }
}

void Player::PrettyPrintRequirementsAchievementsList(std::vector<ProgressionRequirement const*> const& missingAchievements) const
{
    LocaleConstant loc_idx = GetSession()->GetSessionDbLocaleIndex();
    for (ProgressionRequirement const* missingReq : missingAchievements)
    {
        AchievementEntry const* achievementEntry = sAchievementStore.LookupEntry(missingReq->id);
        if (!achievementEntry)
        {
            continue;
        }

        std::string name = achievementEntry->name[sObjectMgr->GetDBCLocaleIndex()];

        std::stringstream stream;
        stream << "|cffff7c0a|Hachievement:";
        stream << missingReq->id;
        stream << ":";
        stream << GetGUID().ToString();
        stream << ":0:0:0:0:0:0:0:0|h[";
        stream << name;
        stream << "]|h|r";

        if (missingReq->note.empty())
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {}", stream.str());
        }
        else
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {} {} {}", stream.str(), sObjectMgr->GetAcoreString(LANG_ACCESS_REQUIREMENT_NOTE, loc_idx), missingReq->note);
        }
    }
}

void Player::PrettyPrintRequirementsItemsList(std::vector<ProgressionRequirement const*> const& missingItems) const
{
    LocaleConstant loc_idx = GetSession()->GetSessionDbLocaleIndex();
    for (ProgressionRequirement const* missingReq : missingItems)
    {
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(missingReq->id);
        if (!itemTemplate)
        {
            continue;
        }

        //Get the localised name
        std::string name = itemTemplate->Name1;
        if (ItemLocale const* il = sObjectMgr->GetItemLocale(itemTemplate->ItemId))
        {
            ObjectMgr::GetLocaleString(il->Name, loc_idx, name);
        }

        std::stringstream stream;
        stream << "|c";
        stream << std::hex << ItemQualityColors[itemTemplate->Quality] << std::dec;
        stream << "|Hitem:";
        stream << itemTemplate->ItemId;
        stream << ":0:0:0:0:0:0:0:0:0|h[";
        stream << name;
        stream << "]|h|r";

        if (missingReq->note.empty())
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {}", stream.str());
        }
        else
        {
            ChatHandler(GetSession()).PSendSysMessage("    - {} {} {}", stream.str(), sObjectMgr->GetAcoreString(LANG_ACCESS_REQUIREMENT_NOTE, loc_idx), missingReq->note);
        }
    }
}

bool Player::Satisfy(DungeonProgressionRequirements const* ar, uint32 target_map, bool report)
{
    if (!IsGameMaster() && ar)
    {
        uint8 LevelMin = 0;
        uint8 LevelMax = 0;

        MapEntry const* mapEntry = sMapStore.LookupEntry(target_map);
        if (!mapEntry)
            return false;

        if (!sWorld->getBoolConfig(CONFIG_INSTANCE_IGNORE_LEVEL))
        {
            // MergedWorlds stage 3b-2: the level the character will have on the target map (GetLevelForMap), not the one the world level clamp
            // holds it at where it stands
            uint8 const levelOnTargetMap = GetLevelForMap(target_map);
            if (ar->levelMin && levelOnTargetMap < ar->levelMin)
                LevelMin = ar->levelMin;
            if (ar->levelMax && levelOnTargetMap > ar->levelMax)
                LevelMax = ar->levelMax;
        }

        if (sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, target_map, this))
        {
            GetSession()->SendAreaTriggerMessage(LANG_INSTANCE_CLOSED);
            return false;
        }

        Player* partyLeader = this;
        std::string leaderName = m_session->GetAcoreString(LANG_YOU);
        {
            ObjectGuid leaderGuid = GetGroup() ? GetGroup()->GetLeaderGUID() : GetGUID();
            Player* tempLeader = HashMapHolder<Player>::Find(leaderGuid);
            if (leaderGuid != GetGUID())
            {
                if (tempLeader != nullptr)
                {
                    partyLeader = tempLeader;
                }
                leaderName = GetGroup()->GetLeaderName();
            }
        }

        //Check all items
        std::vector<ProgressionRequirement const*> missingPlayerItems;
        std::vector<ProgressionRequirement const*> missingLeaderItems;
        for (ProgressionRequirement const* itemRequirement : ar->items)
        {
            Player* checkPlayer = this;
            std::vector<ProgressionRequirement const*>* missingItems = &missingPlayerItems;
            if (itemRequirement->checkLeaderOnly)
            {
                checkPlayer = partyLeader;
                missingItems = &missingLeaderItems;
            }

            if (itemRequirement->faction == TEAM_NEUTRAL || itemRequirement->faction == checkPlayer->GetTeamId(true))
            {
                if (!checkPlayer->HasItemCount(itemRequirement->id, 1))
                {
                    missingItems->push_back(itemRequirement);
                }
            }
        }

        //Check all achievements
        std::vector<ProgressionRequirement const*> missingPlayerAchievements;
        std::vector<ProgressionRequirement const*> missingLeaderAchievements;
        for (ProgressionRequirement const* achievementRequirement : ar->achievements)
        {
            Player* checkPlayer = this;
            std::vector<ProgressionRequirement const*>* missingAchievements = &missingPlayerAchievements;
            if (achievementRequirement->checkLeaderOnly)
            {
                checkPlayer = partyLeader;
                missingAchievements = &missingLeaderAchievements;
            }

            if (achievementRequirement->faction == TEAM_NEUTRAL || achievementRequirement->faction == GetTeamId(true))
            {
                if (!checkPlayer || !checkPlayer->HasAchieved(achievementRequirement->id))
                {
                    missingAchievements->push_back(achievementRequirement);
                }
            }
        }

        //Check all quests
        std::vector<ProgressionRequirement const*> missingPlayerQuests;
        std::vector<ProgressionRequirement const*> missingLeaderQuests;
        for (ProgressionRequirement const* questRequirement : ar->quests)
        {
            Player* checkPlayer = this;
            std::vector<ProgressionRequirement const*>* missingQuests = &missingPlayerQuests;
            if (questRequirement->checkLeaderOnly)
            {
                checkPlayer = partyLeader;
                missingQuests = &missingLeaderQuests;
            }

            if (questRequirement->faction == TEAM_NEUTRAL || questRequirement->faction == checkPlayer->GetTeamId(true))
            {
                if (!checkPlayer->GetQuestRewardStatus(questRequirement->id))
                {
                    missingQuests->push_back(questRequirement);
                }
            }
        }

        //Check if avg ILVL requirement is allowed
        bool ilvlRequirementNotMet = false;
        if (sWorld->getBoolConfig(CONFIG_DUNGEON_ACCESS_REQUIREMENTS_PORTAL_CHECK_ILVL))
        {
            const int32 currentIlvl = (int32)GetAverageItemLevelForDF();
            if (ar->reqItemLevel > currentIlvl)
            {
                ilvlRequirementNotMet = true;
            }
        }

        Difficulty target_difficulty = GetDifficulty(mapEntry->IsRaid());
        MapDifficulty const* mapDiff = GetDownscaledMapDifficultyData(target_map, target_difficulty);
        if (LevelMin || LevelMax || ilvlRequirementNotMet
            || missingPlayerItems.size() || missingPlayerQuests.size() || missingPlayerAchievements.size()
            || missingLeaderItems.size() || missingLeaderQuests.size() || missingLeaderAchievements.size())
        {
            if (!sScriptMgr->OnPlayerNotAvoidSatisfy(this, ar, target_map, report))
                return true;

            if (report)
            {
                uint8 requirementPrintMode = sWorld->getIntConfig(CONFIG_DUNGEON_ACCESS_REQUIREMENTS_PRINT_MODE);

                if (requirementPrintMode == 0)
                {
                    //Just print out the requirements are not met
                    ChatHandler(GetSession()).SendSysMessage(LANG_ACCESS_REQUIREMENT_NOT_MET);
                }
                else if (requirementPrintMode == 1)
                {
                    //Blizzlike method of printing out the requirements
                    if (missingPlayerQuests.size() && !missingPlayerQuests[0]->note.empty())
                    {
                        ChatHandler(GetSession()).PSendSysMessage("{}", missingPlayerQuests[0]->note);
                    }
                    else if (missingLeaderQuests.size() && !missingLeaderQuests[0]->note.empty())
                    {
                        ChatHandler(GetSession()).PSendSysMessage("{}", missingLeaderQuests[0]->note);
                    }
                    else if (mapDiff->hasErrorMessage)
                    {
                        // if (missingAchievement) covered by this case
                        SendTransferAborted(target_map, TRANSFER_ABORT_DIFFICULTY, target_difficulty);
                    }
                    else if (missingPlayerItems.size())
                    {
                        LocaleConstant loc_idx = GetSession()->GetSessionDbLocaleIndex();
                        std::string name = sObjectMgr->GetItemTemplate(missingPlayerItems[0]->id)->Name1;
                        if (ItemLocale const* il = sObjectMgr->GetItemLocale(missingPlayerItems[0]->id))
                        {
                            ObjectMgr::GetLocaleString(il->Name, loc_idx, name);
                        }
                        GetSession()->SendAreaTriggerMessage(LANG_LEVEL_MINREQUIRED_AND_ITEM, ar->levelMin, name);
                    }
                    else if (LevelMin)
                    {
                        GetSession()->SendAreaTriggerMessage(LANG_LEVEL_MINREQUIRED, LevelMin);
                    }
                    else if (ilvlRequirementNotMet)
                    {
                        ChatHandler(GetSession()).PSendSysMessage(LANG_ACCESS_REQUIREMENT_AVERAGE_ILVL_NOT_MET, ar->reqItemLevel, (uint16)GetAverageItemLevelForDF());
                    }
                }
                else
                {
                    bool errorAlreadyPrinted = false;
                    //Pretty way of printing out requirements
                    if (missingPlayerQuests.size())
                    {
                        ChatHandler(GetSession()).SendSysMessage(LANG_ACCESS_REQUIREMENT_COMPLETE_QUESTS);
                        PrettyPrintRequirementsQuestList(missingPlayerQuests);
                        errorAlreadyPrinted = true;
                    }
                    if (missingLeaderQuests.size())
                    {
                        ChatHandler(GetSession()).PSendSysMessage(LANG_ACCESS_REQUIREMENT_LEADER_COMPLETE_QUESTS, leaderName);
                        PrettyPrintRequirementsQuestList(missingLeaderQuests);
                        errorAlreadyPrinted = true;
                    }

                    if (missingPlayerAchievements.size())
                    {
                        ChatHandler(GetSession()).SendSysMessage(LANG_ACCESS_REQUIREMENT_COMPLETE_ACHIEVEMENTS);
                        PrettyPrintRequirementsAchievementsList(missingPlayerAchievements);
                        errorAlreadyPrinted = true;
                    }
                    if (missingLeaderAchievements.size())
                    {
                        ChatHandler(GetSession()).PSendSysMessage(LANG_ACCESS_REQUIREMENT_LEADER_COMPLETE_ACHIEVEMENTS, leaderName);
                        PrettyPrintRequirementsAchievementsList(missingLeaderAchievements);
                        errorAlreadyPrinted = true;
                    }

                    if (missingPlayerItems.size())
                    {
                        ChatHandler(GetSession()).SendSysMessage(LANG_ACCESS_REQUIREMENT_OBTAIN_ITEMS);
                        PrettyPrintRequirementsItemsList(missingPlayerItems);
                        errorAlreadyPrinted = true;
                    }

                    if (missingLeaderItems.size())
                    {
                        ChatHandler(GetSession()).PSendSysMessage(LANG_ACCESS_REQUIREMENT_LEADER_OBTAIN_ITEMS, leaderName);
                        PrettyPrintRequirementsItemsList(missingLeaderItems);
                        errorAlreadyPrinted = true;
                    }

                    if (ilvlRequirementNotMet)
                    {
                        ChatHandler(GetSession()).PSendSysMessage(LANG_ACCESS_REQUIREMENT_AVERAGE_ILVL_NOT_MET, ar->reqItemLevel, (uint16)GetAverageItemLevelForDF());
                    }

                    if (LevelMin)
                    {
                        GetSession()->SendAreaTriggerMessage(LANG_LEVEL_MINREQUIRED, LevelMin);
                    }
                    else if (LevelMax)
                    {
                        GetSession()->SendAreaTriggerMessage(LANG_ACCESS_REQUIREMENT_MAX_LEVEL, LevelMax);
                    }
                    else if (mapDiff->hasErrorMessage && !errorAlreadyPrinted)
                    {
                        SendTransferAborted(target_map, TRANSFER_ABORT_DIFFICULTY, target_difficulty);
                    }
                }

                //Print the extra string
                uint32 optionalStringID = sWorld->getIntConfig(CONFIG_DUNGEON_ACCESS_REQUIREMENTS_OPTIONAL_STRING_ID);
                if (optionalStringID > 0)
                {
                    ChatHandler(GetSession()).SendSysMessage(optionalStringID);
                }
            }
            return false;
        }
    }
    return true;
}

bool Player::CheckInstanceLoginValid()
{
    if (!GetMap())
        return false;

    if (!GetMap()->IsDungeon() || IsGameMaster())
        return true;

    if (GetMap()->IsRaid())
    {
        // cannot be in raid instance without a group
        if (!GetGroup() && !sWorld->getBoolConfig(CONFIG_INSTANCE_IGNORE_RAID))
            return false;
    }
    else
    {
        // cannot be in normal instance without a group and more players than 1 in instance
        if (!GetGroup() && GetMap()->GetPlayersCountExceptGMs() > 1)
            return false;
    }

    // pussywizard: check CanEnter for GetMap(), because in PlayerCannotEnter it is called for a map decided before loading screen (can change)
    if (GetMap()->CannotEnter(this, true))
        return false;

    // do checks for satisfy accessreqs, instance full, encounter in progress (raid), perm bind group != perm bind player
    return sMapMgr->PlayerCannotEnter(GetMap()->GetId(), this, true) == Map::CAN_ENTER;
}

bool Player::CheckInstanceCount(uint32 instanceId) const
{
    if (_instanceResetTimes.size() < sWorld->getIntConfig(CONFIG_MAX_INSTANCES_PER_HOUR))
        return true;
    return _instanceResetTimes.find(instanceId) != _instanceResetTimes.end();
}

bool Player::_LoadHomeBind(PreparedQueryResult result)
{
    PlayerInfo const* info = sObjectMgr->GetPlayerInfo(getRace(true), getClass());
    if (!info)
    {
        LOG_ERROR("entities.player", "Player (Name {}) has incorrect race/class pair. Can't be loaded.", GetName());
        return false;
    }

    bool ok = false;
    // SELECT mapId, zoneId, posX, posY, posZ FROM character_homebind WHERE guid = ?
    if (result)
    {
        Field* fields = result->Fetch();

        m_homebindMapId = MapWorlds::GetDataMapId(fields[0].Get<uint16>());   // MW-DEV A1b review N2: a homebind is a data id (SetHomebind)
        m_homebindAreaId = fields[1].Get<uint16>();
        m_homebindX = fields[2].Get<float>();
        m_homebindY = fields[3].Get<float>();
        m_homebindZ = fields[4].Get<float>();

        // accept saved data only for valid position (and non instanceable), and accessable
        // MergedWorlds (MW-DEV 18.19 T903 review S2): the one test, shared with the 0x570 pre-check (MWWorldStart::OfflineLoginHints)
        if (MWWorldStart::IsAcceptedHomebind(m_homebindMapId, m_homebindX, m_homebindY, m_homebindZ, GetSession()->Expansion()))
            ok = true;
        else
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_PLAYER_HOMEBIND);
            stmt->SetData(0, GetGUID().GetRawValue());
            CharacterDatabase.Execute(stmt);
        }
    }

    if (!ok)
    {
        m_homebindMapId = info->mapId;
        m_homebindAreaId = info->areaId;
        m_homebindX = info->positionX;
        m_homebindY = info->positionY;
        m_homebindZ = info->positionZ;

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_PLAYER_HOMEBIND);
        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, m_homebindMapId);
        stmt->SetData(2, m_homebindAreaId);
        stmt->SetData (3, m_homebindX);
        stmt->SetData (4, m_homebindY);
        stmt->SetData (5, m_homebindZ);
        CharacterDatabase.Execute(stmt);
    }

    LOG_DEBUG("entities.player", "Setting player home position - mapid: {}, areaid: {}, X: {}, Y: {}, Z: {}",
              m_homebindMapId, m_homebindAreaId, m_homebindX, m_homebindY, m_homebindZ);
    return true;
}

/*********************************************************/
/***                   SAVE SYSTEM                     ***/
/*********************************************************/

void Player::SaveToDB(bool create, bool logout)
{
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

    SaveToDB(trans, create, logout);

    // MergedWorlds account bank: the next login on this account waits for this save, so it reads the account bank as it was left
    if (logout)
        CommitAccountBankLogoutSave(GetSession()->GetAccountId(), trans);
    else
        CharacterDatabase.CommitTransaction(trans);
}

// MergedWorlds account bank: logout saves not yet committed, per account.  Logins on the account wait for them
// (WorldSession::HandlePlayerLoginOpcode), since the account bank is shared by all its characters
static std::unordered_map<uint32, uint32> AccountBankPendingLogoutSaveCounts;
static std::mutex AccountBankPendingLogoutSaveCountsMutex;
static AsyncCallbackProcessor<TransactionCallback> AccountBankLogoutSaveCallbacks;
static std::mutex AccountBankLogoutSaveCallbacksMutex;

static void OnAccountBankLogoutSaveCommitted(uint32 accountId, bool success)
{
    if (!success)
        LOG_ERROR("entities.player", "Player::SaveToDB: logout save for account {} failed to commit", accountId);

    std::lock_guard<std::mutex> lock(AccountBankPendingLogoutSaveCountsMutex);
    std::unordered_map<uint32, uint32>::iterator itr = AccountBankPendingLogoutSaveCounts.find(accountId);
    if (itr == AccountBankPendingLogoutSaveCounts.end())
        return;
    if (itr->second <= 1)
        AccountBankPendingLogoutSaveCounts.erase(itr);
    else
        --itr->second;
}

void Player::CommitAccountBankLogoutSave(uint32 accountId, CharacterDatabaseTransaction trans)
{
    {
        std::lock_guard<std::mutex> lock(AccountBankPendingLogoutSaveCountsMutex);
        ++AccountBankPendingLogoutSaveCounts[accountId];
    }

    std::lock_guard<std::mutex> lock(AccountBankLogoutSaveCallbacksMutex);
    AccountBankLogoutSaveCallbacks.AddCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete(std::bind(&OnAccountBankLogoutSaveCommitted, accountId, std::placeholders::_1));
}

bool Player::IsAccountBankLogoutSavePending(uint32 accountId)
{
    std::lock_guard<std::mutex> lock(AccountBankPendingLogoutSaveCountsMutex);
    return AccountBankPendingLogoutSaveCounts.find(accountId) != AccountBankPendingLogoutSaveCounts.end();
}

void Player::ProcessAccountBankLogoutSaves()
{
    std::lock_guard<std::mutex> lock(AccountBankLogoutSaveCallbacksMutex);
    AccountBankLogoutSaveCallbacks.ProcessReadyCallbacks();
}

void Player::SaveToDB(CharacterDatabaseTransaction trans, bool create, bool logout)
{
    // delay auto save at any saves (manual, in code, or autosave)
    m_nextSave = sWorld->getIntConfig(CONFIG_INTERVAL_SAVE);

    // MergedWorlds live profile swap: see ReloadProfileFromDB
    if (_profileSwapSaveBlocked)
    {
        LOG_ERROR("entities.player", "Player::SaveToDB: player ({}, name: '{}') is not saved, since the database holds a swapped profile this object never took on", GetGUID().ToString(), GetName());
        return;
    }

    // MergedWorlds 8c1 (T391, review): a session marked SetLogoutWithoutSave writes nothing until its logout either (autosave, .save, a
    // module's save), so a deferred logout (a kick) cannot write back the state the mark keeps out
    if (!create && GetSession() && GetSession()->IsLogoutWithoutSave())
    {
        LOG_INFO("server.mwlogin", "Player::SaveToDB: {} ({}) not saved: its session is marked to log out without the save", GetName(), GetGUID().GetCounter());
        return;
    }

    // MergedWorlds stage 9 chunk 9.1: a GM test's stand-in for a server crash (.mwinv nosave): the database keeps what the last save wrote
    if (m_mwSaveSuppressedForTest)
    {
        LOG_INFO("server.mwclass", "Player::SaveToDB: player ({}, name: '{}') is not saved: .mwinv nosave stands in for a server crash", GetGUID().ToString(), GetName());
        return;
    }

    //lets allow only players in world to be saved
    if (IsBeingTeleportedFar())
    {
        ScheduleDelayedOperation(DELAYED_SAVE_PLAYER);
        return;
    }

    // pussywizard: full save now, so clear partial additional saves
    m_additionalSaveTimer = 0;
    m_additionalSaveMask = 0;

    // first save/honor gain after midnight will also update the player's honor fields
    UpdateHonorFields();

    LOG_DEBUG("entities.unit", "The value of player {} at save: ", m_name);
    outDebugValues();

    if (!create)
        sScriptMgr->OnPlayerSave(this);

    _SaveCharacter(create, trans);

    if (m_mailsUpdated)                                     //save mails only when needed
        _SaveMail(trans);

    _SaveEntryPoint(trans);
    _SaveInventory(trans);
    _SaveQuestStatus(trans);
    _SaveDailyQuestStatus(trans);
    _SaveWeeklyQuestStatus(trans);
    _SaveSeasonalQuestStatus(trans);
    _SaveMonthlyQuestStatus(trans);
    _SaveTalents(trans);                                    // MergedWorlds stage 6 chunk 6.4a: the pick rows with them (_SaveTalentPicks)
    _SaveSpells(trans);
    _SaveLearnedClassSpells(trans);                         // MergedWorlds stage 6 chunk 6.1: the learned record (chunk 6.2: with the live rows it adopted)
    _SaveLearnedAppearances(trans);                         // MW-DEV 66c: the learned appearances not written yet (a learn the save block held back, M1)
    _SaveAppliedLooks(trans);                               // MW-DEV 66e-1: the applied looks changed since the last save
    _SaveOutfits(trans);                                    // MW-DEV 66e-2: the outfits changed or deleted since the last save
    _SaveSavedPairs(trans);                                 // MW-DEV 68a: the saved class pairs when changed
    _SaveEquipSets(trans);                                  // MW-DEV 67a: the equipment sets when changed (and the send hold's leak check)
    _SaveSpellCooldowns(trans, logout);
    _SaveActions(trans);
    _SaveAuras(trans, logout);
    _SaveSkills(trans);
    m_achievementMgr->SaveToDB(trans);
    m_reputationMgr->SaveToDB(trans);
    _SaveEquipmentSets(trans);
    GetSession()->SaveTutorialsData(trans);                 // changed only while character in game
    _SaveGlyphs(trans);
    _SaveSecondaryGlyphPage(trans);                         // MergedWorlds stage 6 chunk 6.4c: a WoW Secondary's Secondary glyph page, when it changed
    _SaveMetaState(trans);                                  // MergedWorlds 30-M2a: Meta Progression's dirty rows
    _SaveIdentities(trans);                                 // MergedWorlds research 18 chunk 18.3: the dirty identity rows, world 0's gender in step
    _SaveLoginIdentityPlace(trans);                         // MW-DEV 18.19b1: an identity login's first save, S*'s row and S's pair (before the place stood on's, review S8)
    _SaveWorldPlace(trans);                                 // MergedWorlds research 18 chunk 18.14: the place stood on's last position and the last world
    _SaveInstanceTimeRestrictions(trans);
    _SavePlayerSettings(trans);

    // check if stats should only be saved on logout
    // save stats can be out of transaction
    if (m_session->IsLoggingOut() || !sWorld->getBoolConfig(CONFIG_STATS_SAVE_ONLY_ON_LOGOUT))
        _SaveStats(trans);

    // save pet (hunter pet level and experience and all type pets health/mana).
    // MergedWorlds 24-P3 (Rev 1 A.6): every live class pet (a held one writes slot 101)
    if (IsClassPetsEnabled())
    {
        if (IsInWorld())        // (GetPet() finds no pet out of world either)
            ForEachClassPet([](Pet* classPet) { classPet->SavePetToDB(PET_SAVE_AS_CURRENT); });
    }
    else if (Pet* pet = GetPet())
        pet->SavePetToDB(PET_SAVE_AS_CURRENT);
}

// flag data to be saved by UpdateAdditionalSaves a moment after an important change,
// filtered by the PlayerSave.AdditionalSaves config mask
void Player::AdditionalSavingAddMask(uint8 mask)
{
    mask &= sWorld->getIntConfig(CONFIG_ADDITIONAL_SAVES);
    if (!mask)
        return;

    m_additionalSaveTimer = 2000;
    m_additionalSaveMask |= mask;
}

// fast save function for item/money cheating preventing - save only inventory and money state
void Player::SaveInventoryAndGoldToDB(CharacterDatabaseTransaction trans)
{
    _SaveInventory(trans);
    SaveGoldToDB(trans, true); // MergedWorlds: with the inventory
}

void Player::SaveGoldToDB(CharacterDatabaseTransaction trans, bool isInventorySaved)
{
    // MergedWorlds: a game identity form saves the character's own money (_ApplyGameFormOwnValues, below the modules' OnPlayerSaveCharacterValues)
    PlayerSaveValues saveValues;
    saveValues.Level = GetLevel();
    saveValues.XP = GetUInt32Value(PLAYER_XP);
    saveValues.Money = GetMoney();
    saveValues.Health = GetHealth();
    for (uint32 i = 0; i < MAX_STOCK_POWERS; ++i)      // MergedWorlds power extension: the power1..7 columns
        saveValues.Powers[i] = GetPower(Powers(i));
    saveValues.IsInventorySaved = isInventorySaved;
    sScriptMgr->OnPlayerSaveCharacterValues(this, trans, saveValues);
    _ApplyGameFormOwnValues(saveValues);    // MergedWorlds stage 10 chunk 10.2: a game form's own money is the core's (BeginGameForm)

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UDP_CHAR_MONEY);
    stmt->SetData(0, saveValues.Money);
    stmt->SetData(1, GetGUID().GetRawValue());
    trans->Append(stmt);
}

void Player::_SaveActions(CharacterDatabaseTransaction trans)
{
    CharacterDatabasePreparedStatement* stmt = nullptr;

    for (ActionButtonList::iterator itr = m_actionButtons.begin(); itr != m_actionButtons.end();)
    {
        switch (itr->second.uState)
        {
            case ACTIONBUTTON_NEW:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_ACTION);
                stmt->SetData(0, GetGUID().GetRawValue());
                stmt->SetData(1, m_activeSpec);
                stmt->SetData(2, itr->first);
                stmt->SetData(3, itr->second.GetAction());
                stmt->SetData(4, uint8(itr->second.GetType()));
                stmt->SetData(5, itr->second.linkSpell);        // MergedWorlds 29-E1: link_spell
                stmt->SetData(6, itr->second.linkMode);         // MergedWorlds 29-L C3: link_mode, link_flags
                stmt->SetData(7, itr->second.linkFlags);
                trans->Append(stmt);

                itr->second.uState = ACTIONBUTTON_UNCHANGED;
                ++itr;
                break;
            case ACTIONBUTTON_CHANGED:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_ACTION);
                stmt->SetData(0, itr->second.GetAction());
                stmt->SetData(1, uint8(itr->second.GetType()));
                stmt->SetData(2, itr->second.linkSpell);        // MergedWorlds 29-E1: link_spell
                stmt->SetData(3, itr->second.linkMode);         // MergedWorlds 29-L C3: link_mode, link_flags (the WHERE moves to 5-7)
                stmt->SetData(4, itr->second.linkFlags);
                stmt->SetData(5, GetGUID().GetRawValue());
                stmt->SetData(6, itr->first);
                stmt->SetData(7, m_activeSpec);
                trans->Append(stmt);

                itr->second.uState = ACTIONBUTTON_UNCHANGED;
                ++itr;
                break;
            case ACTIONBUTTON_DELETED:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_ACTION_BY_BUTTON_SPEC);
                stmt->SetData(0, GetGUID().GetRawValue());
                stmt->SetData(1, itr->first);
                stmt->SetData(2, m_activeSpec);
                trans->Append(stmt);

                m_actionButtons.erase(itr++);
                break;
            default:
                ++itr;
                break;
        }
    }
}

void Player::_SaveAuras(CharacterDatabaseTransaction trans, bool logout)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_AURA);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);

    for (AuraMap::const_iterator itr = m_ownedAuras.begin(); itr != m_ownedAuras.end(); ++itr)
    {
        if (!itr->second->CanBeSaved())
            continue;

        Aura* aura = itr->second;
        if (!logout && aura->GetDuration() < 60 * IN_MILLISECONDS )
            continue;

        int32 damage[MAX_SPELL_EFFECTS];
        int32 baseDamage[MAX_SPELL_EFFECTS];
        uint32 effMask = 0;
        uint32 recalculateMask = 0;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (AuraEffect const* effect = aura->GetEffect(i))
            {
                baseDamage[i] = effect->GetBaseAmount();
                damage[i] = effect->GetAmount();
                effMask |= 1 << i;
                if (effect->CanBeRecalculated())
                    recalculateMask |= 1 << i;
            }
            else
            {
                baseDamage[i] = 0;
                damage[i] = 0;
            }
        }

        uint8 index = 0;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_AURA);
        stmt->SetData(index++, GetGUID().GetRawValue());
        stmt->SetData(index++, itr->second->GetCasterGUID().GetRawValue());
        stmt->SetData(index++, itr->second->GetCastItemGUID().GetRawValue());
        stmt->SetData(index++, itr->second->GetId());
        stmt->SetData(index++, uint16(effMask));
        stmt->SetData(index++, uint16(recalculateMask));
        stmt->SetData(index++, itr->second->GetStackAmount());
        stmt->SetData(index++, damage[0]);
        stmt->SetData(index++, damage[1]);
        stmt->SetData(index++, damage[2]);
        stmt->SetData(index++, baseDamage[0]);
        stmt->SetData(index++, baseDamage[1]);
        stmt->SetData(index++, baseDamage[2]);
        stmt->SetData(index++, itr->second->GetMaxDuration());
        stmt->SetData(index++, itr->second->GetDuration());
        stmt->SetData(index++, itr->second->GetCharges());
        // MergedWorlds extended-effects: effects 3 and up
        for (uint8 i = MAX_SPELL_EFFECTS_DBC; i < MAX_SPELL_EFFECTS; ++i)
            stmt->SetData(index++, damage[i]);
        for (uint8 i = MAX_SPELL_EFFECTS_DBC; i < MAX_SPELL_EFFECTS; ++i)
            stmt->SetData(index++, baseDamage[i]);
        trans->Append(stmt);
    }
}

void Player::_SaveAccountBankSettings(CharacterDatabaseTransaction trans)
{
    if (!m_accountBankSettingsChanged || !m_accountBankLoaded)
        return;

    // MergedWorlds world bank: only the tabs that changed, so a world that's off keeps its row
    for (uint8 world = 0; world <= MAX_WORLD_BANK_WORLD; ++world)
    {
        if (!(m_accountBankSettingsChanged & (1 << world)))
            continue;

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_ACCOUNT_BANK);
        stmt->SetData(0, GetSession()->GetAccountId());
        stmt->SetData(1, world);
        stmt->SetData(2, GetAccountBankBagSlotCount(world));
        trans->Append(stmt);
    }
    m_accountBankSettingsChanged = 0;
}

bool Player::_GetAccountBankDBPosition(Item const* item, uint8& world, ObjectGuid::LowType& bagGuid, uint8& slot) const
{
    if (!IsAccountBankPos(item->GetBagSlot(), item->GetSlot()))
        return false;

    world = WORLD_BANK_ACCOUNT;
    Bag* container = const_cast<Item*>(item)->GetContainer();
    if (!container)
    {
        // an account bank bag slot, of the tab whose page it's on
        bagGuid = 0;
        world = _GetBankBagWorld(item);
        slot = ACCOUNT_BANK_DB_BAG_SLOT_START + (item->GetSlot() - ACCOUNT_BANK_BAG_SLOT_START);
    }
    else if (container->IsAccountBankVault())
    {
        // one of the item slots of the account bank or a world's tab
        bagGuid = 0;
        world = GetVaultSlotWorld(container->GetSlot());
        slot = (container->GetSlot() - GetWorldVaultSlotStart(world)) * ACCOUNT_BANK_VAULT_SIZE + item->GetSlot();
    }
    else
    {
        // inside an account bank bag
        bagGuid = container->GetGUID().GetCounter();
        world = _GetBankBagWorld(container);
        slot = item->GetSlot();
    }
    return true;
}

void Player::_SaveInventory(CharacterDatabaseTransaction trans)
{
    CharacterDatabasePreparedStatement* stmt = nullptr;

    _SaveAccountBankSettings(trans);
    // force items in buyback slots to new state
    // and remove those that aren't already
    for (uint8 i = BUYBACK_SLOT_START; i < BUYBACK_SLOT_END; ++i)
    {
        Item* item = m_items[i];
        if (!item)
            continue;

        if (item->GetState() == ITEM_NEW)
        {
            // Xinef: item is removed, remove loot from storage if any
            if (item->GetTemplate()->HasFlag(ITEM_FLAG_HAS_LOOT))
                sLootItemStorage->RemoveStoredLoot(item->GetGUID());
            continue;
        }

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
        stmt->SetData(0, item->GetGUID().GetCounter());
        trans->Append(stmt);

        // MergedWorlds four carried inventories (stage 9 chunk 9.3): an item sold from a class inventory (selected, or by guid from a held one) has its row
        // in mw_character_inventory; it goes with the item_instance row, or it would be an orphan holding its home place's unique key
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM);
        stmt->SetData(0, item->GetGUID().GetCounter());
        trans->Append(stmt);

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ITEM_INSTANCE);
        stmt->SetData(0, item->GetGUID().GetCounter());
        trans->Append(stmt);
        m_items[i]->FSetState(ITEM_NEW);

        // Xinef: item is removed, remove loot from storage if any
        if (item->GetTemplate()->HasFlag(ITEM_FLAG_HAS_LOOT))
            sLootItemStorage->RemoveStoredLoot(item->GetGUID());
    }

    // Updated played time for refundable items. We don't do this in Player::Update because there's simply no need for it,
    // the client auto counts down in real time after having received the initial played time on the first
    // SMSG_ITEM_REFUND_INFO_RESPONSE packet.
    // Item::UpdatePlayedTime is only called when needed, which is in DB saves, and item refund info requests.
    RefundableItemsSet::iterator i_next;
    for (RefundableItemsSet::iterator itr = m_refundableItems.begin(); itr != m_refundableItems.end(); itr = i_next)
    {
        // use copy iterator because itr may be invalid after operations in this loop
        i_next = itr;
        ++i_next;

        Item* iPtr = GetItemByGuid((*itr));
        if (iPtr)
        {
            iPtr->UpdatePlayedTime(this);
            continue;
        }
        else
        {
            LOG_ERROR("entities.player", "Can't find item {} but is in refundable storage for player {} ! Removing.", (*itr).ToString(), GetGUID().ToString());
            m_refundableItems.erase(itr);
        }
    }

    // update enchantment durations
    for (EnchantDurationList::iterator itr = m_enchantDuration.begin(); itr != m_enchantDuration.end(); ++itr)
        itr->item->SetEnchantmentDuration(itr->slot, itr->leftduration, this);

    // MergedWorlds world equipment: the sets put away are outside the queue
    _SaveWorldEquipment(trans);

    // MergedWorlds equipment per class (stage 8 chunk 8.1, research 12 invariant E5): the choice rows of the current pair, in the same transaction
    // as the item rows they describe
    _SaveClassEquipChoices(trans);

    // if no changes
    if (m_itemUpdateQueue.empty())
        return;

    uint64 guid = GetGUID().GetRawValue();
    // MergedWorlds stage 9 chunk 9.1: the rows of the classes' carried inventories (mw_character_inventory) are written last, as plain INSERTs, once every
    // queued item's rows were deleted by item above them: two queued items that change places (a swap) never meet a row the save is about to delete,
    // and a conflict with a row that stays (two items claiming one home place) fails the transaction, so nothing moves rather than an item losing its row
    struct CarriedRowInsert
    {
        uint8 world;
        uint32 key;
        ObjectGuid::LowType bag;
        uint8 slot;
        ObjectGuid::LowType item;
    };
    std::vector<CarriedRowInsert> carriedRowInserts;
    for (std::size_t i = 0; i < m_itemUpdateQueue.size(); ++i)
    {
        Item* item = m_itemUpdateQueue[i];
        if (!item)
            continue;

        Bag* container = item->GetContainer();
        ObjectGuid::LowType bag_guid = container ? container->GetGUID().GetCounter() : 0;

        if (item->GetState() != ITEM_REMOVED)
        {
            // MergedWorlds world bank: the slots hold one tab's bags, so a position says nothing about another tab's.  MergedWorlds stage 9: nor about a
            // bag held at a held bag address (in no player slot, its own slot the stock bag place it has in its inventory)
            Item* test = (_IsOnHiddenBankBagPage(item) || IsHeldCarriedBag(item)) ? item : GetItemByPos(item->GetBagSlot(), item->GetSlot());
            if (!test)
            {
                LOG_ERROR("entities.player", "Player(GUID: {} Name: {})::_SaveInventory - the bag({}) and slot({}) values for the item {} (state {}) are incorrect, the player doesn't have an item at that position!",
                          guid, GetName(), item->GetBagSlot(), item->GetSlot(), item->GetGUID().ToString(), (int32)item->GetState());
                // according to the test that was just performed nothing should be in this slot: the item's own rows go.  MergedWorlds stage 9
                // chunk 9.1 (MWDevNotes research 13, section 11 risk 2, D321): never a row BY POSITION any more.  The stock code deleted the
                // character_inventory row at this bag and slot (CHAR_DEL_CHAR_INVENTORY_BY_BAG_SLOT), which may be another item's: with the four
                // carried inventories a stock slot number in character_inventory is the Shared inventory's home place, also while another
                // inventory is in the stock slots.  The form the account bank and the world containers already had here: this item's rows, by its
                // guid, in every item table
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                RemoveTradeableItem(item); // pussywizard
                RemoveEnchantmentDurationsReferences(item); // pussywizard
                RemoveItemDurations(item); // pussywizard

                // also THIS item should be somewhere else, cheat attempt
                item->FSetState(ITEM_REMOVED); // we are IN updateQueue right now, can't use SetState which modifies the queue
                DeleteRefundReference(item->GetGUID());
                // don't skip, let the switch delete it
                continue;
            }
            else if (test != item)
            {
                LOG_ERROR("entities.player", "Player(GUID: {} Name: {})::_SaveInventory - the bag({}) and slot({}) values for the item ({}) are incorrect, the item ({}) is there instead!",
                          guid, GetName(), item->GetBagSlot(), item->GetSlot(), item->GetGUID().ToString(), test->GetGUID().ToString());
                // save all changes to the item...
                if (item->GetState() != ITEM_NEW) // only for existing items, no dupes
                {
                    bool savesItemRow = item->GetState() == ITEM_CHANGED;
                    item->SaveToDB(trans);

                    // MergedWorlds account bank: SaveToDB wrote this character as the owner
                    if (savesItemRow && IsAccountBankPos(item->GetBagSlot(), item->GetSlot()))
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ITEM_OWNER);
                        stmt->SetData(0, 0);
                        stmt->SetData(1, item->GetGUID().GetCounter());
                        trans->Append(stmt);
                    }
                }
                // ...but do not save position in invntory
                continue;
            }
        }

        // MergedWorlds account bank: an item lives in exactly one of character_inventory / account_bank_item
        uint8 accountBankWorld = WORLD_BANK_ACCOUNT;
        ObjectGuid::LowType accountBankBagGuid = 0;
        uint8 accountBankSlot = 0;
        bool isInAccountBank = item->GetState() != ITEM_REMOVED && _GetAccountBankDBPosition(item, accountBankWorld, accountBankBagGuid, accountBankSlot);
        // MergedWorlds world equipment: or in character_world_item, for an item in a world container.  Stage 8 chunk 8.1: of the kind its block
        // gives (kind 1 for a class container, keyed by the class in that slot)
        uint8 worldEquipmentKind = WORLD_CONTAINER_KIND_EQUIPMENT;
        uint8 worldEquipmentWorld = 0;
        uint32 worldEquipmentKey = 0;
        uint8 worldEquipmentSlot = 0;
        bool isInWorldEquipment = item->GetState() != ITEM_REMOVED && !isInAccountBank
            && _GetWorldEquipmentDBPosition(item, worldEquipmentKind, worldEquipmentWorld, worldEquipmentKey, worldEquipmentSlot);
        // MergedWorlds stage 9 chunk 9.1 (research 13 section 3.5): or, for an item of a carried inventory, its home row: inventory 0 (Shared) in
        // character_inventory, 1 to 3 in mw_character_inventory under the class that inventory was loaded for.  For the Shared inventory in the stock
        // slots the place is exactly the stock bag guid and slot.  A carried place with no class to name is never written
        uint8 carriedInventory = MW_CARRIED_INVENTORY_SHARED;
        ObjectGuid::LowType carriedBagGuid = 0;
        uint8 carriedSlot = 0;
        uint8 const carriedRow = (item->GetState() != ITEM_REMOVED && !isInAccountBank && !isInWorldEquipment)
            ? _GetCarriedInventoryDBPosition(item, carriedInventory, carriedBagGuid, carriedSlot) : uint8(MW_CARRIED_ROW_NONE);
        if (carriedRow == MW_CARRIED_ROW_BROKEN)
        {
            LOG_ERROR("entities.player", "Player(GUID: {} Name: {})::_SaveInventory - item {} (state {}) is at bag {} slot {} of carried inventory {}, which has no class to name: "
                "nothing of it is written (its rows stay as the last save left them)", guid, GetName(), item->GetGUID().ToString(), (int32)item->GetState(), item->GetBagSlot(),
                item->GetSlot(), carriedInventory);
            continue;
        }

        switch (item->GetState())
        {
            case ITEM_NEW:
            case ITEM_CHANGED:
                if (isInWorldEquipment)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_CHAR_WORLD_ITEM);
                    stmt->SetData(0, GetGUID().GetCounter());
                    stmt->SetData(1, worldEquipmentKind);
                    stmt->SetData(2, worldEquipmentWorld);
                    stmt->SetData(3, worldEquipmentKey);
                    stmt->SetData(4, worldEquipmentSlot);
                    stmt->SetData(5, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);
                    break;
                }

                // MergedWorlds world equipment: an item that left it has no row there any more
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                // MergedWorlds stage 9 chunk 9.1: nor in mw_character_inventory (its own row there, when it has one, is written again below)
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                if (carriedRow == MW_CARRIED_ROW_CARRIED && carriedInventory != MW_CARRIED_INVENTORY_SHARED)
                {
                    // A class's carried inventory: out of character_inventory and the account bank, its row after the loop
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    carriedRowInserts.push_back({ m_mwInventories[carriedInventory].world, m_mwInventories[carriedInventory].key, carriedBagGuid, carriedSlot,
                        item->GetGUID().GetCounter() });
                }
                else if (isInAccountBank)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_ACCOUNT_BANK_ITEM);
                    stmt->SetData(0, GetSession()->GetAccountId());
                    stmt->SetData(1, accountBankWorld);
                    stmt->SetData(2, accountBankBagGuid);
                    stmt->SetData(3, accountBankSlot);
                    stmt->SetData(4, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);
                }
                else
                {
                    // MergedWorlds stage 9 chunk 9.1: an item of the Shared inventory at its home place (with the Shared inventory in the stock slots,
                    // always in chunk 9.1, that is the stock bag guid and slot); every other place as before
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_INVENTORY_ITEM);
                    stmt->SetData(0, guid);
                    stmt->SetData(1, carriedRow == MW_CARRIED_ROW_CARRIED ? carriedBagGuid : bag_guid);
                    stmt->SetData (2, carriedRow == MW_CARRIED_ROW_CARRIED ? carriedSlot : item->GetSlot());
                    stmt->SetData(3, item->GetGUID().GetCounter());
                    trans->Append(stmt);

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                    stmt->SetData(0, item->GetGUID().GetCounter());
                    trans->Append(stmt);
                }
                break;
            case ITEM_REMOVED:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_INVENTORY_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ACCOUNT_BANK_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_WORLD_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);

                // MergedWorlds stage 9 chunk 9.1
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CARRIED_ITEM_BY_ITEM);
                stmt->SetData(0, item->GetGUID().GetCounter());
                trans->Append(stmt);
                [[fallthrough]];
            case ITEM_UNCHANGED:
                break;
        }

        bool savesItemRow = item->GetState() == ITEM_NEW || item->GetState() == ITEM_CHANGED;
        item->SaveToDB(trans);                                   // item have unchanged inventory record and can be save standalone

        // MergedWorlds account bank: the account owns it, so no character's deletion or dump takes it along
        if (isInAccountBank && savesItemRow)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ITEM_OWNER);
            stmt->SetData(0, 0);
            stmt->SetData(1, item->GetGUID().GetCounter());
            trans->Append(stmt);
        }
    }

    // MergedWorlds stage 9 chunk 9.1: the carried inventories' rows of the classes, after every delete above
    for (CarriedRowInsert const& row : carriedRowInserts)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CARRIED_ITEM);
        stmt->SetData(0, GetGUID().GetCounter());
        stmt->SetData(1, row.world);
        stmt->SetData(2, row.key);
        stmt->SetData(3, row.bag);
        stmt->SetData(4, row.slot);
        stmt->SetData(5, row.item);
        trans->Append(stmt);
    }
    m_itemUpdateQueue.clear();
}

void Player::_SaveMail(CharacterDatabaseTransaction trans)
{
    if (!GetMailSize() || !m_mailsUpdated)
    {
        return;
    }

    CharacterDatabasePreparedStatement* stmt = nullptr;

    for (PlayerMails::iterator itr = m_mail.begin(); itr != m_mail.end(); ++itr)
    {
        Mail* m = (*itr);
        if (m->state == MAIL_STATE_CHANGED)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MAIL);
            // MergedWorlds (T1274 part 2, DevOps design; Lane Core): an item kept for want of its template (_LoadMailedItem) still counts
            stmt->SetData(0, uint8((m->HasItems() || m->mwKeptItems) ? 1 : 0));
            stmt->SetData(1, uint32(m->expire_time));
            stmt->SetData(2, uint32(m->deliver_time));
            stmt->SetData(3, m->money);
            stmt->SetData(4, m->COD);
            stmt->SetData(5, uint8(m->checked));
            stmt->SetData(6, m->messageID);

            trans->Append(stmt);

            if (!m->removedItems.empty())
            {
                for (std::vector<uint32>::iterator itr2 = m->removedItems.begin(); itr2 != m->removedItems.end(); ++itr2)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_ITEM);
                    stmt->SetData(0, *itr2);
                    trans->Append(stmt);
                }
                m->removedItems.clear();
            }
            m->state = MAIL_STATE_UNCHANGED;
        }
        else if (m->state == MAIL_STATE_DELETED)
        {
            if (m->HasItems())
            {
                for (MailItemInfoVec::iterator itr2 = m->items.begin(); itr2 != m->items.end(); ++itr2)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ITEM_INSTANCE);
                    stmt->SetData(0, itr2->item_guid);
                    trans->Append(stmt);
                }
            }
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_BY_ID);
            stmt->SetData(0, m->messageID);
            trans->Append(stmt);

            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MAIL_ITEM_BY_ID);
            stmt->SetData(0, m->messageID);
            trans->Append(stmt);
        }
    }

    //deallocate deleted mails...
    for (PlayerMails::iterator itr = m_mail.begin(); itr != m_mail.end();)
    {
        if ((*itr)->state == MAIL_STATE_DELETED)
        {
            Mail* m = *itr;
            m_mail.erase(itr);
            delete m;
            itr = m_mail.begin();
        }
        else
            ++itr;
    }

    m_mailsUpdated = false;
}

void Player::_SaveQuestStatus(CharacterDatabaseTransaction trans)
{
    bool isTransaction = static_cast<bool>(trans);
    if (!isTransaction)
        trans = CharacterDatabase.BeginTransaction();

    QuestStatusSaveMap::iterator saveItr;
    QuestStatusMap::iterator statusItr;
    CharacterDatabasePreparedStatement* stmt = nullptr;

    bool keepAbandoned = !(sWorld->GetCleaningFlags() & CharacterDatabaseCleaner::CLEANING_FLAG_QUESTSTATUS);

    for (saveItr = m_QuestStatusSave.begin(); saveItr != m_QuestStatusSave.end(); ++saveItr)
    {
        if (saveItr->second)
        {
            statusItr = m_QuestStatus.find(saveItr->first);
            if (statusItr != m_QuestStatus.end() && (keepAbandoned || statusItr->second.Status != QUEST_STATUS_NONE))
            {
                uint8 index = 0;
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_CHAR_QUESTSTATUS);

                stmt->SetData(index++, GetGUID().GetRawValue());
                stmt->SetData(index++, statusItr->first);
                stmt->SetData(index++, uint8(statusItr->second.Status));
                stmt->SetData(index++, statusItr->second.Explored);
                stmt->SetData(index++, uint32(statusItr->second.Timer / IN_MILLISECONDS + GameTime::GetGameTime().count()));

                for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; i++)
                    stmt->SetData(index++, statusItr->second.CreatureOrGOCount[i]);

                for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; i++)
                    stmt->SetData(index++, statusItr->second.ItemCount[i]);

                stmt->SetData(index, statusItr->second.PlayerCount);
                trans->Append(stmt);
            }
        }
        else
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_QUESTSTATUS_BY_QUEST);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, saveItr->first);
            trans->Append(stmt);
        }
    }

    m_QuestStatusSave.clear();

    for (saveItr = m_RewardedQuestsSave.begin(); saveItr != m_RewardedQuestsSave.end(); ++saveItr)
    {
        if (saveItr->second)
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_QUESTSTATUS_REWARDED);
        else // xinef: what the is this? quest can be removed by spelleffect if (!keepAbandoned)
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_QUESTSTATUS_REWARDED_BY_QUEST);

        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, saveItr->first);
        trans->Append(stmt);
    }

    m_RewardedQuestsSave.clear();

    if (!isTransaction)
        CharacterDatabase.CommitTransaction(trans);
}

void Player::_SaveDailyQuestStatus(CharacterDatabaseTransaction trans)
{
    if (!m_DailyQuestChanged)
        return;

    m_DailyQuestChanged = false;

    // save last daily quest time for all quests: we need only mostly reset time for reset check anyway

    // we don't need transactions here.
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_QUEST_STATUS_DAILY_CHAR);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);
    for (uint32 quest_daily_idx = 0; quest_daily_idx < PLAYER_MAX_DAILY_QUESTS; ++quest_daily_idx)
    {
        if (GetUInt32Value(PLAYER_FIELD_DAILY_QUESTS_1 + quest_daily_idx))
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHARACTER_DAILYQUESTSTATUS);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, GetUInt32Value(PLAYER_FIELD_DAILY_QUESTS_1 + quest_daily_idx));
            stmt->SetData(2, uint64(m_lastDailyQuestTime));
            trans->Append(stmt);
        }
    }

    if (!m_DFQuests.empty())
    {
        for (DFQuestsDoneList::iterator itr = m_DFQuests.begin(); itr != m_DFQuests.end(); ++itr)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHARACTER_DAILYQUESTSTATUS);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, (*itr));
            stmt->SetData(2, uint64(m_lastDailyQuestTime));
            trans->Append(stmt);
        }
    }
}

void Player::_SaveWeeklyQuestStatus(CharacterDatabaseTransaction trans)
{
    if (!m_WeeklyQuestChanged || m_weeklyquests.empty())
        return;

    // we don't need transactions here.
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_QUEST_STATUS_WEEKLY_CHAR);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);

    for (QuestSet::const_iterator iter = m_weeklyquests.begin(); iter != m_weeklyquests.end(); ++iter)
    {
        uint32 quest_id  = *iter;

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHARACTER_WEEKLYQUESTSTATUS);
        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, quest_id);
        trans->Append(stmt);
    }

    m_WeeklyQuestChanged = false;
}

void Player::_SaveSeasonalQuestStatus(CharacterDatabaseTransaction trans)
{
    if (!m_SeasonalQuestChanged)
    {
        return;
    }

    // we don't need transactions here.
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_QUEST_STATUS_SEASONAL_CHAR);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);

    m_SeasonalQuestChanged = false;

    if (m_seasonalquests.empty())
    {
        return;
    }

    for (SeasonalEventQuestMap::const_iterator iter = m_seasonalquests.begin(); iter != m_seasonalquests.end(); ++iter)
    {
        uint16 eventId = iter->first;

        for (SeasonalQuestSet::const_iterator itr = iter->second.begin(); itr != iter->second.end(); ++itr)
        {
            uint32 questId = *itr;

            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHARACTER_SEASONALQUESTSTATUS);
            stmt->SetArguments(GetGUID().GetRawValue(), questId, eventId);
            trans->Append(stmt);
        }
    }
}

void Player::_SaveMonthlyQuestStatus(CharacterDatabaseTransaction trans)
{
    if (!m_MonthlyQuestChanged || m_monthlyquests.empty())
        return;

    // we don't need transactions here.
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_QUEST_STATUS_MONTHLY_CHAR);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);

    for (QuestSet::const_iterator iter = m_monthlyquests.begin(); iter != m_monthlyquests.end(); ++iter)
    {
        uint32 quest_id = *iter;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHARACTER_MONTHLYQUESTSTATUS);
        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, quest_id);
        trans->Append(stmt);
    }

    m_MonthlyQuestChanged = false;
}

void Player::_SaveSkills(CharacterDatabaseTransaction trans)
{
    CharacterDatabasePreparedStatement* stmt = nullptr;
    // we don't need transactions here.
    for (SkillStatusMap::iterator itr = mSkillStatus.begin(); itr != mSkillStatus.end();)
    {
        if (itr->second.uState == SKILL_UNCHANGED)
        {
            ++itr;
            continue;
        }

        if (itr->second.uState == SKILL_DELETED)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SKILL_BY_SKILL);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, itr->first);
            trans->Append(stmt);

            mSkillStatus.erase(itr++);
            continue;
        }

        // MergedWorlds stage 6 chunk 6.5 (W7): the row holds the TRAINED value (the field holds what the line shows: lower on a held line), so the
        // save, and the class switch's park and restore, which copy the rows, never write the held value over it
        uint32 valueData = GetUInt32Value(PLAYER_SKILL_VALUE_INDEX(itr->second.pos));
        uint16 value = itr->second.trained;
        uint16 max = SKILL_MAX(valueData);

        switch (itr->second.uState)
        {
            case SKILL_NEW:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_SKILLS);
                stmt->SetData(0, GetGUID().GetRawValue());
                stmt->SetData(1, uint16(itr->first));
                stmt->SetData(2, value);
                stmt->SetData(3, max);
                trans->Append(stmt);

                break;
            case SKILL_CHANGED:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UDP_CHAR_SKILLS);
                stmt->SetData(0, value);
                stmt->SetData(1, max);
                stmt->SetData(2, GetGUID().GetRawValue());
                stmt->SetData(3, uint16(itr->first));
                trans->Append(stmt);

                break;
            default:
                break;
        }
        itr->second.uState = SKILL_UNCHANGED;

        ++itr;
    }
}

void Player::_SaveSpells(CharacterDatabaseTransaction trans)
{
    CharacterDatabasePreparedStatement* stmt = nullptr;

    for (PlayerSpellMap::iterator itr = m_spells.begin(); itr != m_spells.end();)
    {
        // xinef: skip temporary spells
        if (itr->second->State == PLAYERSPELL_TEMPORARY)
        {
            ++itr;
            continue;
        }

        // xinef: Delete statement for removed / updated spell
        if (itr->second->State == PLAYERSPELL_REMOVED || itr->second->State == PLAYERSPELL_CHANGED)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SPELL_BY_SPELL);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, itr->first);
            trans->Append(stmt);
        }

        // xinef: insert statement for new / updated spell
        if (itr->second->State == PLAYERSPELL_NEW || itr->second->State == PLAYERSPELL_CHANGED)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_SPELL);
            stmt->SetData(0, GetGUID().GetRawValue());
            stmt->SetData(1, itr->first);
            stmt->SetData(2, itr->second->specMask);
            trans->Append(stmt);
        }

        if (itr->second->State == PLAYERSPELL_REMOVED)
        {
            delete itr->second;
            m_spells.erase(itr++);
        }
        else
        {
            itr->second->State = PLAYERSPELL_UNCHANGED;
            ++itr;
        }
    }
}

// save player stats -- only for external usage
// real stats will be recalculated on player login
void Player::_SaveStats(CharacterDatabaseTransaction trans)
{
    // check if stat saving is enabled and if char level is high enough
    if (!sWorld->getIntConfig(CONFIG_MIN_LEVEL_STAT_SAVE) || GetLevel() < sWorld->getIntConfig(CONFIG_MIN_LEVEL_STAT_SAVE))
        return;

    CharacterDatabasePreparedStatement* stmt = nullptr;

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_STATS);
    stmt->SetData(0, GetGUID().GetRawValue());
    trans->Append(stmt);

    uint8 index = 0;

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_STATS);
    stmt->SetData(index++, GetGUID().GetRawValue());
    stmt->SetData(index++, GetMaxHealth());

    for (uint8 i = 0; i < MAX_STOCK_POWERS; ++i)    // MergedWorlds power extension: the maxpower1..7 columns
        stmt->SetData(index++, GetMaxPower(Powers(i)));

    for (uint8 i = 0; i < MAX_STATS; ++i)
        stmt->SetData(index++, GetStat(Stats(i)));

    for (int i = 0; i < MAX_SPELL_SCHOOL; ++i)
        stmt->SetData(index++, GetResistance(SpellSchools(i)));

    stmt->SetData(index++, GetFloatValue(PLAYER_BLOCK_PERCENTAGE));
    stmt->SetData(index++, GetFloatValue(PLAYER_DODGE_PERCENTAGE));
    stmt->SetData(index++, GetFloatValue(PLAYER_PARRY_PERCENTAGE));
    stmt->SetData(index++, GetFloatValue(PLAYER_CRIT_PERCENTAGE));
    stmt->SetData(index++, GetFloatValue(PLAYER_RANGED_CRIT_PERCENTAGE));
    stmt->SetData(index++, GetFloatValue(PLAYER_SPELL_CRIT_PERCENTAGE1));
    stmt->SetData(index++, GetUInt32Value(UNIT_FIELD_ATTACK_POWER));
    stmt->SetData(index++, GetUInt32Value(UNIT_FIELD_RANGED_ATTACK_POWER));
    stmt->SetData(index++, GetBaseSpellPowerBonus());
    stmt->SetData(index++, GetUInt32Value(PLAYER_FIELD_COMBAT_RATING_1 + static_cast<uint16>(CR_CRIT_TAKEN_SPELL)));

    trans->Append(stmt);
}

void Player::outDebugValues() const
{
    if (!sLog->ShouldLog("entities.player", LogLevel::LOG_LEVEL_DEBUG))                                  // optimize disabled debug output
        return;

    LOG_DEBUG("entities.player", "HP is: \t\t\t{}\t\tMP is: \t\t\t{}", GetMaxHealth(), GetMaxPower(POWER_MANA));
    LOG_DEBUG("entities.player", "AGILITY is: \t\t{}\t\tSTRENGTH is: \t\t{}", GetStat(STAT_AGILITY), GetStat(STAT_STRENGTH));
    LOG_DEBUG("entities.player", "INTELLECT is: \t\t{}\t\tSPIRIT is: \t\t{}", GetStat(STAT_INTELLECT), GetStat(STAT_SPIRIT));
    LOG_DEBUG("entities.player", "STAMINA is: \t\t{}", GetStat(STAT_STAMINA));
    LOG_DEBUG("entities.player", "Armor is: \t\t{}\t\tBlock is: \t\t{}", GetArmor(), GetFloatValue(PLAYER_BLOCK_PERCENTAGE));
    LOG_DEBUG("entities.player", "HolyRes is: \t\t{}\t\tFireRes is: \t\t{}", GetResistance(SPELL_SCHOOL_HOLY), GetResistance(SPELL_SCHOOL_FIRE));
    LOG_DEBUG("entities.player", "NatureRes is: \t\t{}\t\tFrostRes is: \t\t{}", GetResistance(SPELL_SCHOOL_NATURE), GetResistance(SPELL_SCHOOL_FROST));
    LOG_DEBUG("entities.player", "ShadowRes is: \t\t{}\t\tArcaneRes is: \t\t{}", GetResistance(SPELL_SCHOOL_SHADOW), GetResistance(SPELL_SCHOOL_ARCANE));
    LOG_DEBUG("entities.player", "MIN_DAMAGE is: \t\t{}\tMAX_DAMAGE is: \t\t{}", GetFloatValue(UNIT_FIELD_MINDAMAGE), GetFloatValue(UNIT_FIELD_MAXDAMAGE));
    LOG_DEBUG("entities.player", "MIN_OFFHAND_DAMAGE is: \t{}\tMAX_OFFHAND_DAMAGE is: \t{}", GetFloatValue(UNIT_FIELD_MINOFFHANDDAMAGE), GetFloatValue(UNIT_FIELD_MAXOFFHANDDAMAGE));
    LOG_DEBUG("entities.player", "MIN_RANGED_DAMAGE is: \t{}\tMAX_RANGED_DAMAGE is: \t{}", GetFloatValue(UNIT_FIELD_MINRANGEDDAMAGE), GetFloatValue(UNIT_FIELD_MAXRANGEDDAMAGE));
    LOG_DEBUG("entities.player", "ATTACK_TIME is: \t{}\t\tRANGE_ATTACK_TIME is: \t{}", GetAttackTime(BASE_ATTACK), GetAttackTime(RANGED_ATTACK));
}
