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

#include "BankPackets.h"
#include "DBCStores.h"
#include "Item.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

bool WorldSession::CanUseBank(ObjectGuid bankerGUID) const
{
    // bankerGUID parameter is optional, set to 0 by default.
    if (!bankerGUID)
        bankerGUID = m_currentBankerGUID;

    bool isUsingBankCommand = (bankerGUID == GetPlayer()->GetGUID() && bankerGUID == m_currentBankerGUID);

    if (!isUsingBankCommand)
    {
        Creature* creature = GetPlayer()->GetNPCIfCanInteractWith(bankerGUID, UNIT_NPC_FLAG_BANKER);
        if (!creature)
            return false;
    }

    return true;
}

bool WorldSession::IsPlayerBanker() const
{
    return m_currentBankerGUID == GetPlayer()->GetGUID();
}

void WorldSession::ClearPlayerBanker()
{
    if (IsPlayerBanker())
        m_currentBankerGUID.Clear();
}

bool WorldSession::IsBankPosOutOfReach(uint8 bag, uint8 slot) const
{
    // MergedWorlds world equipment: a world container is never a place the stock item handlers may name (only the drags handed to the world's
    // module, HandleSwapItem and HandleAutoStoreBagItemOpcode, which check before this)
    if (Player::IsWorldContainerAddress(bag))
        return true;
    // MergedWorlds stage 9 chunk 9.1 (D303): nor a holder or held bag address of a carried inventory that is not selected
    if (Player::IsCarriedHolderAddress(bag))
        return true;
    return bag != NULL_BAG && Player::IsBankPos(bag, slot) && !CanUseBank();
}

bool WorldSession::RefuseWorldContainerPos(uint8 bag, uint8 slot, Item* lockedItem)
{
    // MergedWorlds stage 9 chunk 9.1 (D303): a holder or held bag address of a carried inventory that is not selected is refused the same way (the use of
    // an item there is admitted by chunk 9.2a, not yet)
    if (!Player::IsWorldContainerAddress(bag) && !Player::IsCarriedHolderAddress(bag))
        return false;
    _player->SendEquipError(EQUIP_ERR_CANT_DO_RIGHT_NOW, lockedItem ? lockedItem : _player->GetItemByPos(bag, slot), nullptr);
    return true;
}

void WorldSession::HandleBankerActivateOpcode(WorldPacket& recvData)
{
    ObjectGuid guid;

    recvData >> guid;

    Creature* unit = GetPlayer()->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_BANKER);
    if (!unit)
    {
        LOG_DEBUG("network", "WORLD: HandleBankerActivateOpcode - Unit ({}) not found or you can not interact with him.", guid.ToString());
        return;
    }

    // remove fake death
    if (GetPlayer()->HasUnitState(UNIT_STATE_DIED))
        GetPlayer()->RemoveAurasByType(SPELL_AURA_FEIGN_DEATH);

    SendShowBank(guid);
}

void WorldSession::HandleAutoBankItemOpcode(WorldPackets::Bank::AutoBankItem& packet)
{
    LOG_DEBUG("network", "STORAGE: receive bag = {}, slot = {}", packet.Bag, packet.Slot);

    if (!CanUseBank())
    {
        LOG_DEBUG("network", "WORLD: HandleAutoBankItemOpcode - Unit ({}) not found or you can't interact with him.", m_currentBankerGUID.ToString());
        return;
    }

    if (RefuseWorldContainerPos(packet.Bag, packet.Slot))     // MergedWorlds world equipment
        return;

    Item* item = IsBankPosOutOfReach(packet.Bag, packet.Slot) ? nullptr : _player->GetItemByPos(packet.Bag, packet.Slot);   // MergedWorlds
    if (!item)
        return;

    // MergedWorlds account bank: with the account bank tab or a world's tab open the item goes there instead.  The bag slots hold one tab's bags at a
    // time, so it has to be the one the server has
    if (packet.AccountBank && packet.AccountBank - 1 != _player->GetBankBagPage())
    {
        _player->SendEquipError(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT, item, nullptr);
        return;
    }

    ItemPosCountVec dest;
    InventoryResult msg = packet.AccountBank ? _player->CanAccountBankItem(NULL_BAG, NULL_SLOT, dest, item, false, packet.AccountBank - 1) : _player->CanBankItem(NULL_BAG, NULL_SLOT, dest, item, false);
    if (msg != EQUIP_ERR_OK)
    {
        _player->SendEquipError(msg, item, nullptr);
        return;
    }

    if (dest.size() == 1 && dest[0].pos == item->GetPos())
    {
        _player->SendEquipError(EQUIP_ERR_NONE, item, nullptr);
        return;
    }

    _player->RemoveItem(packet.Bag, packet.Slot, true);
    _player->ItemRemovedQuestCheck(item->GetEntry(), item->GetCount());
    _player->BankItem(dest, item, true);
    _player->UpdateTitansGrip();
}

void WorldSession::HandleAutoStoreBankItemOpcode(WorldPackets::Bank::AutoStoreBankItem& packet)
{
    LOG_DEBUG("network", "STORAGE: receive bag = {}, slot = {}", packet.Bag, packet.Slot);

    if (!CanUseBank())
    {
        LOG_DEBUG("network", "WORLD: HandleAutoStoreBankItemOpcode - Unit ({}) not found or you can't interact with him.", m_currentBankerGUID.ToString());
        return;
    }

    if (RefuseWorldContainerPos(packet.Bag, packet.Slot))     // MergedWorlds world equipment
        return;

    Item* item = IsBankPosOutOfReach(packet.Bag, packet.Slot) ? nullptr : _player->GetItemByPos(packet.Bag, packet.Slot);   // MergedWorlds
    if (!item)
        return;

    if (_player->IsBankPos(packet.Bag, packet.Slot))                    // moving from bank to inventory
    {
        ItemPosCountVec dest;
        InventoryResult msg = _player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false);
        if (msg != EQUIP_ERR_OK)
        {
            _player->SendEquipError(msg, item, nullptr);
            return;
        }

        _player->RemoveItem(packet.Bag, packet.Slot, true);
        if (Item const* storedItem = _player->StoreItem(dest, item, true))
            _player->ItemAddedQuestCheck(storedItem->GetEntry(), storedItem->GetCount());
    }
    else                                                    // moving from inventory to bank
    {
        ItemPosCountVec dest;
        InventoryResult msg = _player->CanBankItem(NULL_BAG, NULL_SLOT, dest, item, false);
        if (msg != EQUIP_ERR_OK)
        {
            _player->SendEquipError(msg, item, nullptr);
            return;
        }

        _player->RemoveItem(packet.Bag, packet.Slot, true);
        _player->ItemRemovedQuestCheck(item->GetEntry(), item->GetCount());
        _player->BankItem(dest, item, true);
        _player->UpdateTitansGrip();
    }
}

void WorldSession::HandleBuyBankSlotOpcode(WorldPackets::Bank::BuyBankSlot& buyBankSlot)
{
    WorldPackets::Bank::BuyBankSlotResult packet;
    if (!CanUseBank(buyBankSlot.Banker))
    {
        packet.Result = ERR_BANKSLOT_NOTBANKER;
        SendPacket(packet.Write());
        LOG_DEBUG("network", "WORLD: HandleBuyBankSlotOpcode - {} not found or you can't interact with him.", buyBankSlot.Banker.ToString());
        return;
    }

    // MergedWorlds bank expansion: 24 bag slots, for the character and (bought separately, same prices) for the account bank.
    // MergedWorlds world bank: and for each world's tab, which counts its own.  A module can refuse a purchase on every tab
    bool accountBank = buyBankSlot.AccountBank != 0;
    uint8 world = accountBank ? uint8(buyBankSlot.AccountBank - 1) : uint8(WORLD_BANK_ACCOUNT);
    bool canBuy = true;
    sScriptMgr->OnPlayerCanBuyBankSlot(_player, canBuy);
    if (!canBuy || world > MAX_WORLD_BANK_WORLD || (world != WORLD_BANK_ACCOUNT && !Player::IsWorldBankEnabled(world)) || (accountBank && !_player->IsAccountBankLoaded()))
    {
        packet.Result = ERR_BANKSLOT_FAILED_TOO_MANY;
        SendPacket(packet.Write());
        return;
    }

    uint32 slot = accountBank ? _player->GetAccountBankBagSlotCount(world) : _player->GetBankBagSlotCount();

    // next slot
    ++slot;

    BankBagSlotPricesEntry const* slotEntry = sBankBagSlotPricesStore.LookupEntry(slot);

    if (!slotEntry || slot > uint32(accountBank ? MAX_ACCOUNT_BANK_BAG_SLOT_COUNT : MAX_BANK_BAG_SLOT_COUNT))
    {
        packet.Result = ERR_BANKSLOT_FAILED_TOO_MANY;
        SendPacket(packet.Write());
        return;
    }

    uint32 price = slotEntry->price;

    if (!_player->HasEnoughMoney(price))
    {
        packet.Result = ERR_BANKSLOT_INSUFFICIENT_FUNDS;
        SendPacket(packet.Write());
        return;
    }

    if (accountBank)
        _player->SetAccountBankBagSlotCount(slot, world);
    else
        _player->SetBankBagSlotCount(slot);
    _player->ModifyMoney(-int32(price));

    // MergedWorlds account bank: the slot belongs to every character on the account, so it is written right away
    // together with the money, instead of waiting for the next save of this character
    if (accountBank)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        _player->SaveInventoryAndGoldToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
    }

    packet.Result = ERR_BANKSLOT_OK;
    SendPacket(packet.Write());

    if (!accountBank)
        _player->UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_BUY_BANK_SLOT);
}

void WorldSession::SendShowBank(ObjectGuid guid, uint8 world)
{
    m_currentBankerGUID = guid;

    // MergedWorlds world bank: the bag slots follow the tab the window opens on.  The client says when it has shown it (HandleBankShowTabOpcode)
    if (world != WORLD_BANK_ACCOUNT && !Player::IsWorldBankEnabled(world))
        world = WORLD_BANK_ACCOUNT;
    _player->SetBankBagPage(world);

    WorldPackets::Bank::ShowBank packet;
    packet.Banker = guid;
    packet.World = world;
    packet.WorldMask = Player::GetWorldBankEnabledMask();
    bool canBuy = true;
    sScriptMgr->OnPlayerCanBuyBankSlot(_player, canBuy);
    packet.CanBuySlots = canBuy ? 1 : 0;
    SendPacket(packet.Write());
}

void WorldSession::HandleBankShowTabOpcode(WorldPackets::Bank::BankShowTab& packet)
{
    // No bank, no tab of it: leaving the bank is always heard
    if (packet.Tab && !CanUseBank())
        return;

    _player->SetBankTabShowing(packet.Tab);
}
