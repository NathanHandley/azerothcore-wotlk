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

#include "Common.h"
#include "CharmInfo.h"
#include "CreatureAI.h"
#include "DisableMgr.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "MWCharmSpells.h"
#include "MWMetaPetKeys.h"
#include "MWModuleGuardians.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Pet.h"
#include "PetPackets.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Util.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

void WorldSession::HandleDismissCritter(WorldPackets::Pet::DismissCritter& packet)
{
    Unit* pet = ObjectAccessor::GetCreatureOrPetOrVehicle(*_player, packet.CritterGUID);

    if (!pet)
    {
        LOG_DEBUG("network", "Vanitypet ({}) does not exist - player {} ({} / account: {}) attempted to dismiss it (possibly lagged out)",
                  packet.CritterGUID.ToString(), GetPlayer()->GetName(), GetPlayer()->GetGUID().ToString(), GetAccountId());
        return;
    }

    if (_player->GetCritterGUID() == pet->GetGUID())
    {
        if (pet->IsCreature() && pet->ToCreature()->IsSummon())
            pet->ToTempSummon()->UnSummon();
    }
}

void WorldSession::HandlePetAction(WorldPacket& recvData)
{
    ObjectGuid guid1;
    uint32 data;
    ObjectGuid guid2;
    recvData >> guid1;                                     //pet guid
    recvData >> data;
    recvData >> guid2;                                     //tag guid

    uint32 spellId = UNIT_ACTION_BUTTON_ACTION(data);
    uint8 flag = UNIT_ACTION_BUTTON_TYPE(data);             //delete = 0x07 CastSpell = C1

    // used also for charmed creature
    Unit* pet = ObjectAccessor::GetUnit(*_player, guid1);
    LOG_DEBUG("network.opcode", "HandlePetAction: Pet {} - flag: {}, spellId: {}, target: {}.", guid1.ToString(), uint32(flag), spellId, guid2.ToString());

    if (!pet)
    {
        LOG_ERROR("network.opcode", "HandlePetAction: Pet ({}) doesn't exist for player {}", guid1.ToString(), GetPlayer()->GetName());
        return;
    }

    // MW-DEV 18.19b2 (PLAN Rev 1 S8; review S6): a login by world identity not seated yet: the pet's (or charm's, or module guardian's) attack and
    // casts wait, so its fight cannot hold the seat (one member test).  Follow, stay, dismiss and the stances still work
    if ((flag == ACT_COMMAND && spellId == COMMAND_ATTACK) || ((flag == ACT_ENABLED || flag == ACT_DISABLED || flag == ACT_PASSIVE) && spellId))
        if (_player->RefuseWhileLoginWarded())
            return;

    // MergedWorlds T1314 (Meta 65 Focused Commander): below full health the player's pets take no command, whichever world's they are
    if (MWMetaPetKeys::RefuseCommand(_player, pet, flag, spellId))
        return;

    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h): a module guardian the player owns is its module's to command, first and once
    // (the module fans the command out itself).  Only the packet's real action types reach the hook (never the MWPetCommandFlag values); any
    // other byte, or no module handling it: the stock path below, unchanged
    if ((flag == ACT_COMMAND || flag == ACT_REACTION || flag == ACT_ENABLED || flag == ACT_DISABLED || flag == ACT_PASSIVE) &&
        MWModuleGuardians::IsOwnedBy(pet, _player))
    {
        MWModuleGuardians::PetCommandScope scope(this, MW_PET_COMMAND_CAST_ACTION);
        if (sScriptMgr->OnPlayerBeforePetCommand(_player, pet, flag, spellId, guid2, nullptr))
            return;
    }

    if (pet != GetPlayer()->GetFirstControlled() && pet != MWMetaPetKeys::GetSecondCharm(GetPlayer()))  // T1314 (Meta 72): or the second charm
    {
        // MergedWorlds 24-P3c (F.2, spec 3.5 Q1): a live class pet of the player (a held one, from the small frames) is accepted too, unless a
        // charm holds the bar: then commands go to the charm only (Lane Core Q-R), and the class pet's is dropped quietly.  Key 0: stock
        // T1631: an order from the class pet's own bar or the block for all pets (0x56F) names it on purpose: it is carried out beside a charm too
        bool const mwClassPet = GetPlayer()->IsClassPetsCommandTarget(pet);
        if (mwClassPet && GetPlayer()->GetCharmGUID() && !IsMWPetOrderTarget(pet))
        {
            LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: HandlePetAction from {}: class pet {} named while a charm holds the bar: dropped",
                GetPlayer()->GetName(), guid1.ToString());
            return;
        }
        if (!mwClassPet)
        {
            LOG_ERROR("network.opcode", "HandlePetAction: Pet ({}) does not belong to player {}", guid1.ToString(), GetPlayer()->GetName());
            return;
        }
    }

    if (!pet->IsAlive())
    {
        // xinef: allow dissmis dead pets
        SpellInfo const* spell = (flag == ACT_ENABLED || flag == ACT_PASSIVE) ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if ((flag != ACT_COMMAND || spellId != COMMAND_ABANDON) && (!spell || !spell->HasAttribute(SPELL_ATTR0_ALLOW_CAST_WHILE_DEAD)))
            return;
    }

    // Xinef: allow to controll players
    if (pet->IsPlayer() && flag != ACT_COMMAND && flag != ACT_REACTION)
        return;

    // Do not follow itself vehicle
    if (spellId == COMMAND_FOLLOW && _player->IsOnVehicle(pet))
    {
        return;
    }

    // MergedWorlds 24-P3c (F.2, spec Q1 "Agreed"): named on a class pet, Attack, Follow and Stay go to every live class pet, plus stock's same-entry
    // fan-out of the other minions; every other action (Dismiss, stances, abilities) to the named class pet and stock's same-entry fan-out of the
    // minions that are no class pet (two buckets can share an entry).  Each unit once.  Module guardians stay out (8k C1).  While a charm holds
    // the bar (a possessed class pet included), stock's path below (Q-R).  Key 0: never taken
    // T1631: an order of 0x56F for this pet goes to it alone of the class pets, also Attack, Follow and Stay
    bool const mwOnePet = IsMWPetOrderTarget(pet) && pet != GetPlayer()->GetCharm();
    if (GetPlayer()->IsClassPetsCommandTarget(pet) && (!GetPlayer()->GetCharmGUID() || mwOnePet))
    {
        bool const allClassPets = !mwOnePet && flag == ACT_COMMAND && (spellId == COMMAND_ATTACK || spellId == COMMAND_FOLLOW || spellId == COMMAND_STAY);
        std::vector<Unit*> controlled;
        if (allClassPets)
            for (Pet* classPet : GetPlayer()->GetClassPets())
                if (classPet->IsAlive())
                    controlled.push_back(classPet);
        for (Unit* unit : GetPlayer()->m_Controlled)
        {
            if (std::find(controlled.begin(), controlled.end(), unit) != controlled.end())
                continue;
            if (MWModuleGuardians::IsOutOfStockFanOut(unit, pet))
                continue;
            if (unit != pet && (GetPlayer()->IsClassPetsCommandTarget(unit) || (mwOnePet && unit->IsCharmed())))
                continue;
            if (unit->GetEntry() == pet->GetEntry() && (unit->IsAlive() || (flag == ACT_COMMAND && spellId == COMMAND_ABANDON)))
                controlled.push_back(unit);
            else if (unit->GetEntry() == NPC_MIRROR_IMAGE && flag == ACT_COMMAND && spellId == COMMAND_FOLLOW)
                unit->InterruptNonMeleeSpells(false);
        }

        for (Unit* target : controlled)
            if (target && target->IsInWorld() && target->GetMap() == _player->GetMap())
                HandlePetActionHelper(target, guid1, spellId, flag, guid2);
        return;
    }

    if (GetPlayer()->m_Controlled.size() == 1)
        HandlePetActionHelper(pet, guid1, spellId, flag, guid2);
    else
    {
        //If a pet is dismissed, m_Controlled will change
        std::vector<Unit*> controlled;
        for (Unit::ControlSet::iterator itr = GetPlayer()->m_Controlled.begin(); itr != GetPlayer()->m_Controlled.end(); ++itr)
        {
            // MergedWorlds (MW-DEV CORE-QUEUE 8k C1): a stock holder's fan-out never reaches a module guardian
            if (MWModuleGuardians::IsOutOfStockFanOut(*itr, pet))
                continue;
            // xinef: allow to dissmis dead pets
            // MergedWorlds T1314 (Meta 72 Puppetmaster): an order to one charm goes to both, a dismissal to the named one only
            if (MWMetaPetKeys::TakesCommand(GetPlayer(), pet, *itr, flag, spellId,
                (*itr)->GetEntry() == pet->GetEntry() && ((*itr)->IsAlive() || (flag == ACT_COMMAND && spellId == COMMAND_ABANDON))))
                controlled.push_back(*itr);
            // xinef: mirror image blizzard
            else if ((*itr)->GetEntry() == NPC_MIRROR_IMAGE && flag == ACT_COMMAND && spellId == COMMAND_FOLLOW)
            {
                (*itr)->InterruptNonMeleeSpells(false);
            }
        }

        for (Unit* pet : controlled)
            if (pet && pet->IsInWorld() && pet->GetMap() == _player->GetMap())
                HandlePetActionHelper(pet, guid1, spellId, flag, guid2);
    }
}

void WorldSession::HandlePetStopAttack(WorldPackets::Pet::PetStopAttack& packet)
{
    Unit* pet = ObjectAccessor::GetCreatureOrPetOrVehicle(*_player, packet.PetGUID);

    if (!pet)
    {
        LOG_ERROR("network.opcode", "HandlePetStopAttack: Pet {} does not exist", packet.PetGUID.ToString());
        return;
    }

    if (MWMetaPetKeys::RefuseCommand(_player, pet, ACT_COMMAND, COMMAND_STAY))                          // MergedWorlds T1314 (Meta 65)
        return;

    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1): a module guardian the player owns, first.  Not handled: the stock path below, unchanged
    if (MWModuleGuardians::IsOwnedBy(pet, _player) &&
        sScriptMgr->OnPlayerBeforePetCommand(_player, pet, MW_PET_COMMAND_STOP_ATTACK, 0, ObjectGuid::Empty, nullptr))
        return;

    // MergedWorlds 24-P3c (F.2): a live class pet (a held one) is accepted too; no fan-out (key 0: stock)
    if (pet != GetPlayer()->GetPet() && pet != GetPlayer()->GetCharm() && pet != MWMetaPetKeys::GetSecondCharm(GetPlayer()) && !GetPlayer()->IsClassPetsCommandTarget(pet))
    {
        LOG_ERROR("network.opcode", "HandlePetStopAttack: Pet {} isn't a pet or charmed creature of player {}", packet.PetGUID.ToString(), GetPlayer()->GetName());
        return;
    }

    if (!pet->IsAlive())
        return;

    pet->AttackStop();
    pet->ClearInPetCombat();
    // MergedWorlds T1314 (Meta 72 Puppetmaster): and the other charm
    if (Unit* second = MWMetaPetKeys::GetSecondCharm(GetPlayer()); second && second != pet && pet == GetPlayer()->GetCharm())
    {
        second->AttackStop();
        second->ClearInPetCombat();
    }
}

void WorldSession::HandlePetActionHelper(Unit* pet, ObjectGuid guid1, uint32 spellId, uint16 flag, ObjectGuid guid2)
{
    CharmInfo* charmInfo = pet->GetCharmInfo();
    if (!charmInfo)
    {
        LOG_ERROR("network.opcode", "WorldSession::HandlePetAction(petGuid: {}, tagGuid: {}, spellId: {}, flag: {}): object ({}) is considered pet-like but doesn't have a charminfo!",
                       guid1.ToString(), guid2.ToString(), spellId, flag, pet->GetGUID().ToString());
        return;
    }

    switch (flag)
    {
        case ACT_COMMAND:                                   //0x07
            switch (spellId)
            {
                case COMMAND_STAY:                          //flat=1792  //STAY
                    {
                        bool controlledMotion = pet->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
                        if (!controlledMotion)
                        {
                            pet->StopMovingOnCurrentPos();
                            pet->GetMotionMaster()->Clear(false);
                            pet->GetMotionMaster()->MoveIdle();
                        }

                        charmInfo->SetCommandState(COMMAND_STAY);
                        charmInfo->SetIsCommandAttack(false);
                        charmInfo->SetIsCommandFollow(false);
                        charmInfo->SetIsFollowing(false);
                        charmInfo->SetIsReturning(false);
                        charmInfo->SetIsAtStay(!controlledMotion);
                        charmInfo->SaveStayPosition(controlledMotion);
                        if (pet->ToPet())
                            pet->ToPet()->ClearCastWhenWillAvailable();

                        charmInfo->SetForcedSpell(0);
                        charmInfo->SetForcedTargetGUID();
                        break;
                    }
                case COMMAND_FOLLOW:                        //spellId=1792  //FOLLOW
                    {
                        pet->AttackStop();
                        pet->InterruptNonMeleeSpells(false);
                        pet->ClearInPetCombat();
                        pet->GetMotionMaster()->MoveFollow(_player, PET_FOLLOW_DIST, pet->GetFollowAngle());
                        if (pet->ToPet())
                            pet->ToPet()->ClearCastWhenWillAvailable();
                        charmInfo->SetCommandState(COMMAND_FOLLOW);

                        charmInfo->SetIsCommandAttack(false);
                        charmInfo->SetIsAtStay(false);
                        charmInfo->SetIsReturning(true);
                        charmInfo->SetIsCommandFollow(true);
                        charmInfo->SetIsFollowing(false);
                        charmInfo->RemoveStayPosition();
                        charmInfo->SetForcedSpell(0);
                        charmInfo->SetForcedTargetGUID();
                        break;
                    }
                case COMMAND_ATTACK:                        //spellId=1792  //ATTACK
                    {
                        // Can't attack if owner is pacified
                        if (_player->HasPacifyAura())
                        {
                            //pet->SendPetCastFail(spellId, SPELL_FAILED_PACIFIED);
                            //TODO: Send proper error message to client
                            return;
                        }

                        // only place where pet can be player
                        Unit* TargetUnit = ObjectAccessor::GetUnit(*_player, guid2);
                        if (!TargetUnit)
                            return;

                        if (Unit* owner = pet->GetOwner())
                            if (!owner->IsValidAttackTarget(TargetUnit))
                                return;

                        // pussywizard (excluded charmed)
                        if (!pet->IsCharmed())
                            if (Creature* creaturePet = pet->ToCreature())
                                if (!creaturePet->CanCreatureAttack(TargetUnit))
                                    return;

                        // Don't bother if pet is already attacking target
                        if (pet->GetVictim() == TargetUnit && pet->GetCharmInfo()->IsCommandAttack())
                            return;

                        pet->ClearUnitState(UNIT_STATE_FOLLOW);
                        // This is true if pet has no target or has target but targets differs.
                        if (pet->GetVictim() != TargetUnit || (pet->GetVictim() == TargetUnit && !pet->GetCharmInfo()->IsCommandAttack()))
                        {
                            pet->AttackStop();

                            if (!pet->IsPlayer() && pet->ToCreature()->IsAIEnabled)
                            {
                                charmInfo->SetIsCommandAttack(true);
                                charmInfo->SetIsAtStay(false);
                                charmInfo->SetIsFollowing(false);
                                charmInfo->SetIsCommandFollow(false);
                                charmInfo->SetIsReturning(false);

                                pet->ToCreature()->AI()->AttackStart(TargetUnit);

                                //10% chance to play special pet attack talk, else growl
                                if (pet->IsPet() && pet->ToPet()->getPetType() == SUMMON_PET && pet != TargetUnit && roll_chance_i(10))
                                    pet->SendPetActionSound(PET_ACTION_ATTACK);
                                else
                                {
                                    // 90% chance for pet and 100% chance for charmed creature
                                    pet->SendPetAIReaction(guid1);
                                }
                            }
                            else                                // charmed player
                            {
                                charmInfo->SetIsCommandAttack(true);
                                charmInfo->SetIsAtStay(false);
                                charmInfo->SetIsFollowing(false);
                                charmInfo->SetIsCommandFollow(false);
                                charmInfo->SetIsReturning(false);

                                pet->Attack(TargetUnit, true);
                                pet->SendPetAIReaction(guid1);
                            }
                        }
                        break;
                    }
                case COMMAND_ABANDON:                       // abandon (hunter pet) or dismiss (summoned pet)
                    if (pet->GetCharmerGUID() == GetPlayer()->GetGUID())
                    {
                        MWMetaPetKeys::ReleaseCharm(_player, pet);      // MergedWorlds T1314 (Meta 72): the named one of two, else stock's
                    }
                    else if (pet->GetOwnerGUID() == GetPlayer()->GetGUID())
                    {
                        ASSERT(pet->IsCreature());
                        if (pet->IsPet())
                        {
                            if (pet->ToPet()->getPetType() == HUNTER_PET)
                                GetPlayer()->RemovePet(pet->ToPet(), PET_SAVE_AS_DELETED);
                            else
                            {
                                pet->SendPetDismissSound();
                                //dismissing a summoned pet is like killing them (this prevents returning a soulshard...)
                                pet->setDeathState(DeathState::Corpse);
                            }
                        }
                        else if (pet->HasUnitTypeMask(UNIT_MASK_MINION | UNIT_MASK_SUMMON | UNIT_MASK_GUARDIAN | UNIT_MASK_CONTROLLABLE_GUARDIAN))
                        {
                            pet->ToTempSummon()->UnSummon();
                        }
                    }
                    break;
                default:
                    LOG_ERROR("network.opcode", "WORLD: unknown PET flag Action {} and spellId {}.", uint32(flag), spellId);
            }
            break;
        case ACT_REACTION:                                  // 0x6
            switch (spellId)
            {
                case REACT_PASSIVE:                         //passive
                    pet->AttackStop();
                    if (pet->ToPet())
                        pet->ToPet()->ClearCastWhenWillAvailable();
                    pet->ClearInPetCombat();
                    [[fallthrough]]; /// @todo: Not sure whether the fallthrough was a mistake (forgetting a break) or intended. This should be double-checked.

                case REACT_DEFENSIVE:                       //recovery
                case REACT_AGGRESSIVE:                      //activete
                    if (pet->IsCreature())
                        pet->ToCreature()->SetReactState(ReactStates(spellId));
                    else
                        charmInfo->SetPlayerReactState(ReactStates(spellId));
                    break;
            }
            break;
        case ACT_DISABLED:                                  // 0x81    spell (disabled), ignore
        case ACT_PASSIVE:                                   // 0x01
        case ACT_ENABLED:                                   // 0xC1    spell
            {
                Unit* unit_target = nullptr;

                // do not cast unknown spells
                SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
                if (!spellInfo)
                {
                    LOG_ERROR("network.opcode", "WORLD: unknown PET spell id {}", spellId);
                    return;
                }

                if (guid2)
                    unit_target = ObjectAccessor::GetUnit(*_player, guid2);
                else if (!spellInfo->IsPositive())
                    return;

                // MergedWorlds (MW-DEV CORE-QUEUE 8m-A): a charmed creature's listed spell (its own, MWCharmSpells.h) is not gated here; a Pet's and an
                // authored spell are, as stock (Rev 1 M1)
                bool const mwListed = MWCharmSpells::GetListed(pet, spellId) != nullptr;
                for (uint32 i = 0; i < MAX_SPELL_EFFECTS && !mwListed; ++i)
                {
                    if (spellInfo->Effects[i].TargetA.GetTarget() == TARGET_UNIT_SRC_AREA_ENEMY || spellInfo->Effects[i].TargetA.GetTarget() == TARGET_UNIT_DEST_AREA_ENEMY || spellInfo->Effects[i].TargetA.GetTarget() == TARGET_DEST_DYNOBJ_ENEMY)
                        return;
                }

                TriggerCastFlags triggerCastFlags = TRIGGERED_NONE;

                if (spellInfo->IsPassive())
                    return;

                // cast only learned spells
                if (!pet->HasSpell(spellId))
                {
                    bool allow = false;

                    // allow casting of spells triggered by clientside periodic trigger auras
                    if (pet->HasAuraTypeWithTriggerSpell(SPELL_AURA_PERIODIC_TRIGGER_SPELL_FROM_CLIENT, spellId))
                    {
                        allow = true;
                        triggerCastFlags = TRIGGERED_FULL_MASK;
                    }

                    if (!allow)
                        return;
                }

                Spell* spell = new Spell(pet, spellInfo, triggerCastFlags);
                spell->LoadScripts(); // xinef: load for CheckPetCast

                SpellCastResult result = spell->CheckPetCast(unit_target);

                //auto turn to target unless possessed
                if (result == SPELL_FAILED_UNIT_NOT_INFRONT && !pet->isPossessed() && !pet->IsVehicle())
                {
                    if (unit_target)
                    {
                        pet->SetInFront(unit_target);
                        if (unit_target->IsPlayer())
                            pet->SendUpdateToPlayer(unit_target->ToPlayer());
                    }
                    else if (Unit* unit_target2 = spell->m_targets.GetUnitTarget())
                    {
                        pet->SetInFront(unit_target2);
                        if (unit_target2->IsPlayer())
                            pet->SendUpdateToPlayer(unit_target2->ToPlayer());
                    }
                    if (Unit* powner = pet->GetCharmerOrOwner())
                        if (powner->IsPlayer())
                            pet->SendUpdateToPlayer(powner->ToPlayer());

                    result = SPELL_CAST_OK;
                }

                if (result == SPELL_CAST_OK)
                {
                    if (!spellInfo->IsCooldownStartedOnEvent())
                    {
                        pet->ToCreature()->AddSpellCooldown(spellId, 0, 0);
                        MWCharmSpells::ApplyCooldownFloor(pet->ToCreature(), spellId);     // MergedWorlds 8m-A: a listed spell's floor
                    }

                    unit_target = spell->m_targets.GetUnitTarget();

                    //10% chance to play special pet attack talk, else growl
                    //actually this only seems to happen on special spells, fire shield for imp, torment for voidwalker, but it's stupid to check every spell
                    if (pet->IsPet() && (pet->ToPet()->getPetType() == SUMMON_PET) && (pet != unit_target) && roll_chance_i(10))
                        pet->SendPetActionSound(PET_ACTION_SPECIAL_SPELL);
                    else
                    {
                        pet->SendPetAIReaction(guid1);
                    }

                    if (unit_target && !GetPlayer()->IsFriendlyTo(unit_target) && !pet->isPossessed() && !pet->IsVehicle())
                    {
                        // This is true if pet has no target or has target but targets differs.
                        if (pet->GetVictim() != unit_target)
                        {
                            pet->ToCreature()->AI()->AttackStart(unit_target);
                        }
                    }

                    spell->prepare(&(spell->m_targets));

                    // Stop the current spline before the next movement update can interrupt a stationary channel.
                    if (Pet* controlledPet = pet->ToPet())
                        if (spellInfo->IsChanneled() && !spellInfo->IsActionAllowedChannel()
                            && controlledPet->IsMovementPreventedByCasting())
                            controlledPet->StopMoving();

                    // spell->prepare() can delete charm info.
                    // Let's refresh the pointer.
                    charmInfo = pet->GetCharmInfo();
                    if (charmInfo)
                    {
                        charmInfo->SetForcedSpell(0);
                        charmInfo->SetForcedTargetGUID();
                    }
                }
                else if (pet->ToPet() && (result == SPELL_FAILED_LINE_OF_SIGHT || result == SPELL_FAILED_OUT_OF_RANGE))
                {
                    unit_target = spell->m_targets.GetUnitTarget();
                    bool haspositiveeffect = false;

                    if (!unit_target)
                    {
                        delete spell;
                        return;
                    }

                    // search positive effects for spell
                    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                    {
                        // MergedWorlds extended-effects: the empty slots past Spell.dbc's three must not count as positive effects
                        if (i >= MAX_SPELL_EFFECTS_DBC && !spellInfo->Effects[i].IsEffect())
                            continue;
                        if (spellInfo->_IsPositiveEffect(i, true))
                        {
                            haspositiveeffect = true;
                            break;
                        }
                    }

                    if (pet->isPossessed() || pet->IsVehicle())
                        Spell::SendCastResult(GetPlayer(), spellInfo, 0, result);
                    else if (charmInfo->HasCommandState(COMMAND_STAY))
                        spell->SendPetCastResult(result);
                    else if (GetPlayer()->IsFriendlyTo(unit_target) && !haspositiveeffect)
                        spell->SendPetCastResult(SPELL_FAILED_TARGET_FRIENDLY);
                    else
                        spell->SendPetCastResult(SPELL_FAILED_DONT_REPORT);

                    if (!pet->HasSpellCooldown(spellId))
                        if (pet->ToPet())
                            pet->ToPet()->RemoveSpellCooldown(spellId, true);

                    spell->finish(false);
                    delete spell;

                    if (_player->HasPacifyAura())
                        return;

                    if (charmInfo->HasCommandState(COMMAND_STAY))
                    {
                        charmInfo->SetForcedSpell(0);
                        charmInfo->SetForcedTargetGUID();
                        return;
                    }

                    bool tempspellIsPositive = false;

                    if (!GetPlayer()->IsFriendlyTo(unit_target))
                    {
                        // only place where pet can be player
                        Unit* TargetUnit = ObjectAccessor::GetUnit(*_player, guid2);
                        if (!TargetUnit)
                            return;

                        if (Unit* owner = pet->GetOwner())
                            if (!owner->IsValidAttackTarget(TargetUnit))
                                return;

                        pet->ClearUnitState(UNIT_STATE_FOLLOW);
                        // This is true if pet has no target or has target but targets differs.
                        if (pet->GetVictim() != TargetUnit || (pet->GetVictim() == TargetUnit && !pet->GetCharmInfo()->IsCommandAttack()))
                        {
                            if (pet->GetVictim())
                                pet->AttackStop();

                            if (!pet->IsPlayer() && pet->ToCreature() && pet->ToCreature()->IsAIEnabled)
                            {
                                charmInfo->SetIsCommandAttack(true);
                                charmInfo->SetIsAtStay(false);
                                charmInfo->SetIsFollowing(false);
                                charmInfo->SetIsCommandFollow(false);
                                charmInfo->SetIsReturning(false);

                                pet->ToCreature()->AI()->AttackStart(TargetUnit);

                                if (pet->IsPet() && pet->ToPet()->getPetType() == SUMMON_PET && pet != TargetUnit && roll_chance_i(10))
                                    pet->SendPetActionSound(PET_ACTION_SPECIAL_SPELL);
                                else
                                    pet->SendPetAIReaction(guid1);
                            }
                            else // charmed player
                            {
                                if (pet->GetVictim() && pet->GetVictim() != TargetUnit)
                                    pet->AttackStop();

                                charmInfo->SetIsCommandAttack(true);
                                charmInfo->SetIsAtStay(false);
                                charmInfo->SetIsFollowing(false);
                                charmInfo->SetIsCommandFollow(false);
                                charmInfo->SetIsReturning(false);

                                pet->Attack(TargetUnit, true);
                                pet->SendPetAIReaction(guid1);
                            }

                            pet->ToPet()->CastWhenWillAvailable(spellId, unit_target, ObjectGuid::Empty, tempspellIsPositive);
                        }
                    }
                    else if (haspositiveeffect)
                    {
                        bool tmpSpellIsPositive = true;
                        pet->ClearUnitState(UNIT_STATE_FOLLOW);
                        // This is true if pet has no target or has target but targets differs.
                        Unit* victim = pet->GetVictim();
                        if (victim)
                        {
                            pet->AttackStop();
                        }
                        else
                            victim = nullptr;

                        if (!pet->IsPlayer() && pet->ToCreature() && pet->ToCreature()->IsAIEnabled)
                        {
                            pet->StopMoving();
                            pet->GetMotionMaster()->Clear();

                            charmInfo->SetIsCommandAttack(false);
                            charmInfo->SetIsAtStay(false);
                            charmInfo->SetIsFollowing(false);
                            charmInfo->SetIsCommandFollow(false);
                            charmInfo->SetIsReturning(false);

                            pet->GetMotionMaster()->MoveFollow(unit_target, PET_FOLLOW_DIST, rand_norm() * 2 * M_PI);

                            if (pet->IsPet() && pet->ToPet()->getPetType() == SUMMON_PET && pet != unit_target && roll_chance_i(10))
                                pet->SendPetActionSound(PET_ACTION_SPECIAL_SPELL);
                            else
                            {
                                pet->SendPetAIReaction(guid1);
                            }

                            ObjectGuid oldTarget = ObjectGuid::Empty;
                            if (victim)
                                oldTarget = victim->GetGUID();

                            pet->ToPet()->CastWhenWillAvailable(spellId, unit_target, oldTarget, tmpSpellIsPositive);
                        }
                    }
                }
                else
                {
                    // dont spam alerts
                    if (charmInfo->HasCommandState(COMMAND_STAY) || !charmInfo->GetForcedSpell())
                    {
                        if (pet->isPossessed() || pet->IsVehicle())
                            Spell::SendCastResult(GetPlayer(), spellInfo, 0, result);
                        else
                            spell->SendPetCastResult(result);
                    }

                    if (!pet->ToCreature()->HasSpellCooldown(spellId))
                        GetPlayer()->SendClearCooldown(spellId, pet);

                    spell->finish(false);
                    delete spell;

                    // reset specific flags in case of spell fail. AI will reset other flags
                    if (charmInfo->HasCommandState(COMMAND_STAY))
                    {
                        charmInfo->SetForcedSpell(0);
                        charmInfo->SetForcedTargetGUID();
                    }
                    else
                        pet->PetSpellFail(spellInfo, unit_target, result);
                }
                break;
            }
        default:
            LOG_ERROR("network.opcode", "WORLD: unknown PET flag Action {} and spellId {}.", uint32(flag), spellId);
    }
}

void WorldSession::HandlePetNameQuery(WorldPacket& recvData)
{
    LOG_DEBUG("network.opcode", "HandlePetNameQuery. CMSG_PET_NAME_QUERY");

    uint32 petnumber;
    ObjectGuid petguid;

    recvData >> petnumber;
    recvData >> petguid;

    SendPetNameQuery(petguid, petnumber);
}

void WorldSession::SendPetNameQuery(ObjectGuid petguid, uint32 petnumber)
{
    Creature* pet = ObjectAccessor::GetCreatureOrPetOrVehicle(*_player, petguid);
    if (!pet)
    {
        WorldPacket data(SMSG_PET_NAME_QUERY_RESPONSE, (4 + 1 + 4 + 1));
        data << uint32(petnumber);
        data << uint8(0);
        data << uint32(0);
        data << uint8(0);
        SendPacket(&data);
        return;
    }

    std::string name;
    if (pet->GetEntry() == NPC_WATER_ELEMENTAL_PERM)
    {
        // Use localized creature name for the mage pet
        LocaleConstant loc_idx = GetSessionDbLocaleIndex();
        if (loc_idx != DEFAULT_LOCALE)
            name = pet->GetNameForLocaleIdx(loc_idx);
        else
            name = pet->GetCreatureTemplate()->Name;
    }
    else
        name = pet->GetName();

    WorldPacket data(SMSG_PET_NAME_QUERY_RESPONSE, (4 + 4 + name.size() + 1));
    data << uint32(petnumber);
    data << name.c_str();
    data << uint32(pet->GetUInt32Value(UNIT_FIELD_PET_NAME_TIMESTAMP));

    if (pet->IsPet() && ((Pet*)pet)->GetDeclinedNames())
    {
        data << uint8(1);
        for (uint8 i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
            data << ((Pet*)pet)->GetDeclinedNames()->name[i];
    }
    else
        data << uint8(0);

    SendPacket(&data);
}

bool WorldSession::CheckStableMaster(ObjectGuid guid)
{
    // spell case or GM
    if (guid == GetPlayer()->GetGUID())
    {
        if (!GetPlayer()->IsGameMaster() && !GetPlayer()->HasOpenStableAura())
        {
            LOG_DEBUG("network.opcode", "Player ({}) attempt open stable in cheating way.", guid.ToString());
            return false;
        }
    }
    // stable master case
    else
    {
        if (!GetPlayer()->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_STABLEMASTER))
        {
            LOG_DEBUG("network.opcode", "Stablemaster ({}) not found or you can't interact with him.", guid.ToString());
            return false;
        }
    }
    return true;
}

void WorldSession::HandlePetSetAction(WorldPacket& recvData)
{
    LOG_DEBUG("network.opcode", "HandlePetSetAction. CMSG_PET_SET_ACTION");

    ObjectGuid petguid;
    uint8  count;

    recvData >> petguid;

    Unit* checkPet = ObjectAccessor::GetUnit(*_player, petguid);
    if (!checkPet || (checkPet != _player->GetFirstControlled() && !IsMWPetOrderTarget(checkPet)))     // T1631: or a class pet's own bar
    {
        LOG_ERROR("network.opcode", "HandlePetSetAction: Unknown pet ({}) or pet owner ({})", petguid.ToString(), _player->GetGUID().ToString());
        return;
    }

    count = (recvData.size() == 24) ? 2 : 1;

    uint32 position[2];
    uint32 data[2];
    bool move_command = false;

    for (uint8 i = 0; i < count; ++i)
    {
        recvData >> position[i];
        recvData >> data[i];

        uint8 act_state = UNIT_ACTION_BUTTON_TYPE(data[i]);

        //ignore invalid position
        if (position[i] >= MAX_UNIT_ACTION_BAR_INDEX)
            return;

        // in the normal case, command and reaction buttons can only be moved, not removed
        // at moving count == 2, at removing count == 1
        // ignore attempt to remove command|reaction buttons (not possible at normal case)
        if (act_state == ACT_COMMAND || act_state == ACT_REACTION)
        {
            if (count == 1)
                return;

            move_command = true;
        }
    }

    Unit::ControlSet petsSet;
    if (checkPet->GetEntry() != petguid.GetEntry() || IsMWPetOrderTarget(checkPet))
        petsSet.insert(checkPet);
    else
        petsSet = _player->m_Controlled;

    // Xinef: loop all pets with same entry (fixes partial state change for feral spirits)
    for (Unit::ControlSet::const_iterator itr = petsSet.begin(); itr != petsSet.end(); ++itr)
    {
        Unit* pet = *itr;
        if (checkPet->GetEntry() == petguid.GetEntry() && pet->GetEntry() != petguid.GetEntry())
            continue;
        if (MWModuleGuardians::IsOutOfStockFanOut(pet, checkPet))     // MergedWorlds (MW-DEV CORE-QUEUE 8k C1)
            continue;
        // MergedWorlds 24-P3c (F.2): the bar is the focused pet's or the charm's; a held class pet sharing its entry keeps its own bar
        if (pet != checkPet && Player::IsClassPetsEnabled() && pet->IsPet() && pet->ToPet()->IsMWHeld())
            continue;

        CharmInfo* charmInfo = pet->GetCharmInfo();
        if (!charmInfo)
        {
            LOG_ERROR("network.opcode", "WorldSession::HandlePetSetAction: object ({} TypeId: {}) is considered pet-like but doesn't have a charminfo!",
                pet->GetGUID().ToString(), pet->GetTypeId());
            continue;
        }

        // check swap (at command->spell swap client remove spell first in another packet, so check only command move correctness)
        if (move_command)
        {
            uint8 act_state_0 = UNIT_ACTION_BUTTON_TYPE(data[0]);
            if (act_state_0 == ACT_COMMAND || act_state_0 == ACT_REACTION)
            {
                uint32 spell_id_0 = UNIT_ACTION_BUTTON_ACTION(data[0]);
                UnitActionBarEntry const* actionEntry_1 = charmInfo->GetActionBarEntry(position[1]);
                if (!actionEntry_1 || spell_id_0 != actionEntry_1->GetAction() ||
                        act_state_0 != actionEntry_1->GetType())
                    continue;
            }

            uint8 act_state_1 = UNIT_ACTION_BUTTON_TYPE(data[1]);
            if (act_state_1 == ACT_COMMAND || act_state_1 == ACT_REACTION)
            {
                uint32 spell_id_1 = UNIT_ACTION_BUTTON_ACTION(data[1]);
                UnitActionBarEntry const* actionEntry_0 = charmInfo->GetActionBarEntry(position[0]);
                if (!actionEntry_0 || spell_id_1 != actionEntry_0->GetAction() ||
                        act_state_1 != actionEntry_0->GetType())
                    continue;
            }
        }

        for (uint8 i = 0; i < count; ++i)
        {
            uint32 spell_id = UNIT_ACTION_BUTTON_ACTION(data[i]);
            uint8 act_state = UNIT_ACTION_BUTTON_TYPE(data[i]);

            //if it's act for spell (en/disable/cast) and there is a spell given (0 = remove spell) which pet doesn't know, don't add
            if (!((act_state == ACT_ENABLED || act_state == ACT_DISABLED || act_state == ACT_PASSIVE) && spell_id && !pet->HasSpell(spell_id)))
            {
                if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spell_id))
                {
                    //sign for autocast
                    if (act_state == ACT_ENABLED)
                    {
                        if (pet->IsCreature() && pet->IsPet())
                        {
                            ((Pet*)pet)->ToggleAutocast(spellInfo, true);
                        }
                        else
                        {
                            for (auto iterator = GetPlayer()->m_Controlled.begin(); iterator != GetPlayer()->m_Controlled.end(); ++iterator)
                            {
                                if ((*iterator)->GetEntry() == pet->GetEntry() && !MWModuleGuardians::IsOutOfStockFanOut(*iterator, checkPet))
                                {
                                    (*iterator)->GetCharmInfo()->ToggleCreatureAutocast(spellInfo, true);
                                }
                            }
                        }
                    }
                    //sign for no/turn off autocast
                    else if (act_state == ACT_DISABLED)
                    {
                        if (pet->IsCreature() && pet->IsPet())
                        {
                            ((Pet*)pet)->ToggleAutocast(spellInfo, false);
                        }
                        else
                        {
                            for (auto iterator = GetPlayer()->m_Controlled.begin(); iterator != GetPlayer()->m_Controlled.end(); ++iterator)
                            {
                                if ((*iterator)->GetEntry() == pet->GetEntry() && !MWModuleGuardians::IsOutOfStockFanOut(*iterator, checkPet))
                                {
                                    (*iterator)->GetCharmInfo()->ToggleCreatureAutocast(spellInfo, false);
                                }
                            }
                        }
                    }
                }

                charmInfo->SetActionBar(position[i], spell_id, ActiveStates(act_state));
            }
        }
    }
}

void WorldSession::HandlePetRename(WorldPacket& recvData)
{
    LOG_DEBUG("network.opcode", "HandlePetRename. CMSG_PET_RENAME");

    ObjectGuid petguid;
    uint8 isdeclined;

    std::string name;
    DeclinedName declinedname;

    recvData >> petguid;
    recvData >> name;
    recvData >> isdeclined;

    PetStable* petStable = _player->GetPetStable();

    Pet* pet = ObjectAccessor::GetPet(*_player, petguid);

    // check it!
    if (!pet || !pet->IsPet() || ((Pet*)pet)->getPetType() != HUNTER_PET ||
        !pet->HasByteFlag(UNIT_FIELD_BYTES_2, 2, UNIT_CAN_BE_RENAMED) ||
        pet->GetOwnerGUID() != _player->GetGUID() || !pet->GetCharmInfo() ||
        !petStable || !petStable->CurrentPet || petStable->CurrentPet->PetNumber != pet->GetCharmInfo()->GetPetNumber())
    {
        return;
    }

    PetNameInvalidReason res = ObjectMgr::CheckPetName(name);
    if (res != PET_NAME_SUCCESS)
    {
        SendPetNameInvalid(res, name, nullptr);
        return;
    }

    pet->SetName(name);

    Unit* owner = pet->GetOwner();
    if (owner && (owner->IsPlayer()) && owner->ToPlayer()->GetGroup())
        owner->ToPlayer()->SetGroupUpdateFlag(GROUP_UPDATE_FLAG_PET_NAME);

    pet->RemoveByteFlag(UNIT_FIELD_BYTES_2, 2, UNIT_CAN_BE_RENAMED);

    petStable->CurrentPet->Name = name;
    petStable->CurrentPet->WasRenamed = true;

    if (isdeclined)
    {
        for (uint8 i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
        {
            recvData >> declinedname.name[i];
        }

        std::wstring wname;
        Utf8toWStr(name, wname);
        if (!ObjectMgr::CheckDeclinedNames(wname, declinedname))
        {
            SendPetNameInvalid(PET_NAME_DECLENSION_DOESNT_MATCH_BASE_NAME, name, &declinedname);
            return;
        }
    }

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    if (isdeclined)
    {
        if (sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_PET_DECLINEDNAME);
            stmt->SetData(0, pet->GetCharmInfo()->GetPetNumber());
            trans->Append(stmt);

            stmt = CharacterDatabase.GetPreparedStatement(CHAR_ADD_CHAR_PET_DECLINEDNAME);
            stmt->SetData(0, _player->GetGUID().GetCounter());

            for (uint8 i = 0; i < 5; i++)
                stmt->SetData(i + 1, declinedname.name[i]);

            trans->Append(stmt);
        }
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_PET_NAME);
    stmt->SetData(0, name);
    stmt->SetData(1, _player->GetGUID().GetCounter());
    stmt->SetData(2, pet->GetCharmInfo()->GetPetNumber());
    trans->Append(stmt);

    CharacterDatabase.CommitTransaction(trans);

    pet->SetUInt32Value(UNIT_FIELD_PET_NAME_TIMESTAMP, uint32(GameTime::GetGameTime().count())); // cast can't be helped
}

void WorldSession::HandlePetAbandon(WorldPackets::Pet::PetAbandon& packet)
{
    if (!_player->IsInWorld())
        return;

    // pet/charmed
    Creature* pet = ObjectAccessor::GetCreatureOrPetOrVehicle(*_player, packet.PetGUID);
    if (pet && pet->ToPet() && pet->ToPet()->getPetType() == HUNTER_PET)
    {
        if (pet->IsPet())
        {
            if (pet->GetGUID() == _player->GetPetGUID())
            {
                uint32 feelty = pet->GetPower(POWER_HAPPINESS);
                pet->SetPower(POWER_HAPPINESS, feelty > 50000 ? (feelty - 50000) : 0);
            }

            _player->RemovePet(pet->ToPet(), PET_SAVE_AS_DELETED);
        }
        else if (pet->GetGUID() == _player->GetCharmGUID())
            _player->StopCastingCharm();
    }
}

void WorldSession::HandlePetSpellAutocastOpcode(WorldPackets::Pet::PetSpellAutocast& packet)
{
    Creature* checkPet = ObjectAccessor::GetCreatureOrPetOrVehicle(*_player, packet.PetGUID);
    if (!checkPet)
    {
        LOG_ERROR("entities.pet", "WorldSession::HandlePetSpellAutocastOpcode: Pet {} not found.", packet.PetGUID.ToString());
        return;
    }

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(packet.SpellID);
    if (!spellInfo)
    {
        LOG_ERROR("spells.pet", "WorldSession::HandlePetSpellAutocastOpcode: Unknown spell id {} used by {}.", packet.SpellID, packet.PetGUID.ToString());
        return;
    }

    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1): a module guardian the player owns, first.  Not handled: the stock path below, unchanged
    if (MWModuleGuardians::IsOwnedBy(checkPet, _player) && sScriptMgr->OnPlayerBeforePetCommand(_player, checkPet,
        packet.AutocastEnabled ? MW_PET_COMMAND_AUTOCAST_ON : MW_PET_COMMAND_AUTOCAST_OFF, packet.SpellID, ObjectGuid::Empty, nullptr))
        return;

    if (checkPet != _player->GetGuardianPet() && checkPet != _player->GetCharm() && checkPet != MWMetaPetKeys::GetSecondCharm(_player) && // T1314 (Meta 72)
        !IsMWPetOrderTarget(checkPet))                          // T1631
    {
        LOG_ERROR("entities.pet", "WorldSession::HandlePetSpellAutocastOpcode: {} isn't pet of player {} ({}).",
                  packet.PetGUID.ToString(), GetPlayer()->GetName(), GetPlayer()->GetGUID().ToString());
        return;
    }

    Unit::ControlSet petsSet;
    if (checkPet->GetEntry() != packet.PetGUID.GetEntry() || IsMWPetOrderTarget(checkPet))
        petsSet.insert(checkPet);
    else
        petsSet = _player->m_Controlled;

    // Xinef: loop all pets with same entry (fixes partial state change for feral spirits)
    for (Unit* pet : petsSet)
    {
        if (checkPet->GetEntry() == packet.PetGUID.GetEntry() && pet->GetEntry() != packet.PetGUID.GetEntry())
            continue;
        if (MWModuleGuardians::IsOutOfStockFanOut(pet, checkPet))     // MergedWorlds (MW-DEV CORE-QUEUE 8k C1)
            continue;
        // MergedWorlds 24-P3c (F.2): autocast is the focused pet's; a held class pet sharing its entry keeps its own
        if (pet != checkPet && Player::IsClassPetsEnabled() && pet->IsPet() && pet->ToPet()->IsMWHeld())
            continue;

        // do not add not learned spells/ passive spells
        if (!pet->HasSpell(packet.SpellID) || !spellInfo->IsAutocastable())
            continue;

        CharmInfo* charmInfo = pet->GetCharmInfo();
        if (!charmInfo)
        {
            LOG_ERROR("network.opcode", "WorldSession::HandlePetSpellAutocastOpcode: object ({} TypeId: {}) is considered pet-like but doesn't have a charminfo!",
                pet->GetGUID().ToString(), pet->GetTypeId());
            continue;
        }

        if (Pet* summon = pet->ToPet())
            summon->ToggleAutocast(spellInfo, packet.AutocastEnabled);
        else
            charmInfo->ToggleCreatureAutocast(spellInfo, packet.AutocastEnabled);

        charmInfo->SetSpellAutocast(spellInfo, packet.AutocastEnabled);
    }
}

void WorldSession::HandlePetCastSpellOpcode(WorldPacket& recvPacket)
{
    LOG_DEBUG("network", "WORLD: CMSG_PET_CAST_SPELL");

    ObjectGuid guid;
    uint8  castCount;
    uint32 spellId;
    uint8  castFlags;

    recvPacket >> guid >> castCount >> spellId >> castFlags;

    LOG_DEBUG("network", "WORLD: CMSG_PET_CAST_SPELL, guid: {}, castCount: {}, spellId {}, castFlags {}", guid.ToString(), castCount, spellId, castFlags);

    // MW-DEV 18.19b2 (PLAN Rev 1 S8; review S6): a login by world identity not seated yet: the pet's casts wait (one member test)
    if (_player->RefuseWhileLoginWarded())
    {
        recvPacket.rfinish();
        return;
    }

    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h): a module guardian the player owns, first (before the stock test below, which a
    // player whose only controlled units are module guardians fails).  The targets are read as stock reads them, for the unit target and the
    // ground destination; a packet whose targets cannot be read is not offered.  HandleClientCastFlags runs only when a module handled the cast
    // (its trajectory part may carry a movement packet).  Not handled or unreadable: the read position goes back to where it was, so the stock
    // path below sees the packet exactly as it arrived and rejects it, as before
    // MergedWorlds T1314 (Meta 65 Focused Commander): before either
    if (MWMetaPetKeys::RefuseCommand(_player, ObjectAccessor::GetUnit(*_player, guid), ACT_ENABLED, spellId, int16(castCount)))
    {
        recvPacket.rfinish();
        return;
    }

    if (Unit* mwPet = ObjectAccessor::GetUnit(*_player, guid); mwPet && MWModuleGuardians::IsOwnedBy(mwPet, _player))
    {
        std::size_t const mwReadPos = recvPacket.rpos();
        SpellCastTargets mwTargets;
        bool mwReadable = true;
        try
        {
            mwTargets.Read(recvPacket, mwPet);
        }
        catch (ByteBufferException const&)
        {
            mwReadable = false;
        }
        bool mwHandled = false;
        if (mwReadable)
        {
            MWModuleGuardians::PetCommandScope scope(this, int16(castCount));
            mwHandled = sScriptMgr->OnPlayerBeforePetCommand(_player, mwPet, ACT_ENABLED, spellId, mwTargets.GetUnitTargetGUID(),
                mwTargets.HasDst() ? mwTargets.GetDstPos() : nullptr);
        }
        if (mwHandled)
        {
            HandleClientCastFlags(recvPacket, castFlags, mwTargets);
            return;
        }
        recvPacket.rpos(mwReadPos);
    }

    // This opcode is also sent from charmed and possessed units (players and creatures)
    if (!_player->GetGuardianPet() && !_player->GetCharm() && !_mwPetOrderScope)
        return;

    Unit* caster = ObjectAccessor::GetUnit(*_player, guid);

    if (!caster || (caster != _player->GetGuardianPet() && caster != _player->GetCharm() && caster != MWMetaPetKeys::GetSecondCharm(_player) && // T1314 (Meta 72)
        !IsMWPetOrderTarget(caster)))                           // T1631
    {
        LOG_ERROR("network.opcode", "HandlePetCastSpellOpcode: Pet {} isn't pet of player {} .", guid.ToString(), GetPlayer()->GetName());
        return;
    }

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
    {
        LOG_ERROR("network.opcode", "WORLD: unknown PET spell id {}", spellId);
        return;
    }

    // do not cast not learned spells
    if (!caster->HasSpell(spellId) || spellInfo->IsPassive())
        return;

    SpellCastTargets targets;
    targets.Read(recvPacket, caster);
    HandleClientCastFlags(recvPacket, castFlags, targets);

    bool SetFollow = caster->HasUnitState(UNIT_STATE_FOLLOW);
    caster->ClearUnitState(UNIT_STATE_FOLLOW);

    Spell* spell = new Spell(caster, spellInfo, TRIGGERED_NONE);
    spell->m_cast_count = castCount;                    // probably pending spell cast
    spell->m_targets = targets;
    spell->LoadScripts();

    // Xinef: Send default target, fixes return on NeedExplicitUnitTarget
    Unit* target = targets.GetUnitTarget();
    if (!target && spell->m_spellInfo->NeedsExplicitUnitTarget())
        target = _player->GetSelectedUnit();

    SpellCastResult result = spell->CheckPetCast(target);

    if (result == SPELL_CAST_OK)
    {
        if (Creature* creature = caster->ToCreature())
        {
            creature->AddSpellCooldown(spellId, 0, 0);
            MWCharmSpells::ApplyCooldownFloor(creature, spellId);                           // MergedWorlds 8m-A: a listed spell's floor
            if (Pet* pet = creature->ToPet())
            {
                // 10% chance to play special pet attack talk, else growl
                // actually this only seems to happen on special spells, fire shield for imp, torment for voidwalker, but it's stupid to check every spell
                if (pet->getPetType() == SUMMON_PET && roll_chance_i(10))
                    pet->SendPetActionSound(PET_ACTION_SPECIAL_SPELL);
                else
                    pet->SendPetAIReaction(guid);
            }
        }

        spell->prepare(&(spell->m_targets));
    }
    else
    {
        if (!caster->GetCharmInfo() || !caster->GetCharmInfo()->GetForcedSpell())
            spell->SendPetCastResult(result);

        if (caster->IsPlayer())
        {
            if (!caster->ToPlayer()->HasSpellCooldown(spellId))
                GetPlayer()->SendClearCooldown(spellId, caster);
        }
        else
        {
            if (!caster->ToCreature()->HasSpellCooldown(spellId))
                GetPlayer()->SendClearCooldown(spellId, caster);

            // reset specific flags in case of spell fail. AI will reset other flags
            if (caster->IsPet())
                caster->PetSpellFail(spellInfo, targets.GetUnitTarget(), result);
        }

        spell->finish(false);
        delete spell;
    }

    if (SetFollow && !caster->IsInCombat())
        caster->AddUnitState(UNIT_STATE_FOLLOW);
}

void WorldSession::SendPetNameInvalid(uint32 error, std::string const& name, DeclinedName* declinedName)
{
    WorldPacket data(SMSG_PET_NAME_INVALID, 4 + name.size() + 1 + 1);
    data << uint32(error);
    data << name;
    if (declinedName)
    {
        data << uint8(1);
        for (uint32 i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
            data << declinedName->name[i];
    }
    else
        data << uint8(0);
    SendPacket(&data);
}

void WorldSession::HandlePetLearnTalent(WorldPacket& recvData)
{
    LOG_DEBUG("network", "WORLD: CMSG_PET_LEARN_TALENT");

    ObjectGuid guid;
    uint32 talent_id, requested_rank;
    recvData >> guid >> talent_id >> requested_rank;

    _player->LearnPetTalent(guid, talent_id, requested_rank);
    _player->SendTalentsInfoData(true);
}

void WorldSession::HandleLearnPreviewTalentsPet(WorldPacket& recvData)
{
    LOG_DEBUG("network", "CMSG_LEARN_PREVIEW_TALENTS_PET");

    ObjectGuid guid;
    recvData >> guid;

    uint32 talentsCount;
    recvData >> talentsCount;

    uint32 talentId, talentRank;

    // Client has max 24 talents, rounded up : 30
    uint32 const MaxTalentsCount = 30;

    for (uint32 i = 0; i < talentsCount && i < MaxTalentsCount; ++i)
    {
        recvData >> talentId >> talentRank;

        _player->LearnPetTalent(guid, talentId, talentRank);
    }

    _player->SendTalentsInfoData(true);

    recvData.rfinish();
}

// MergedWorlds 24-P3c (BUILD-PLAN-24P3c D.3; R1 D.3, Lane Core Q-L): 0x569 CMSG_MW_PET_FOCUS's token bucket.  The arithmetic of 0x562 / 0x565's
// RefillTokens (Entities/Player/PlayerAbilityLink.cpp, file-local there): whole refill steps since refillMs are added, a remainder carries over
namespace
{
    constexpr uint32 MW_PET_FOCUS_TOKENS = 4;
    constexpr uint32 MW_PET_FOCUS_REFILL_MS = 250;

    constexpr uint32 MW_PET_ORDER_TOKENS = 10;          // T1631: 0x56F's
    constexpr uint32 MW_PET_ORDER_REFILL_MS = 100;

    void RefillPetFocusTokens(uint32& tokens, uint64& refillMs, uint64 now, uint32 maxTokens = MW_PET_FOCUS_TOKENS, uint32 stepMs = MW_PET_FOCUS_REFILL_MS)
    {
        if (tokens >= maxTokens || now < refillMs)
        {
            tokens = std::min(tokens, maxTokens);
            refillMs = now;
            return;
        }
        uint64 const steps = (now - refillMs) / stepMs;
        tokens = uint32(std::min<uint64>(maxTokens, tokens + steps));
        if (tokens >= maxTokens)
            refillMs = now;
        else
            refillMs += steps * stepMs;
    }
}

// MergedWorlds 24-P3c (D.3): u8 version (1), u64 guid.  STATUS_LOGGEDIN, PROCESS_THREADSAFE (THREAD answer 1): in world it runs in the map's
// session pass; a player not in world has it handled in the world pass (WorldSessionFilter::Process), so the in-world and teleport refusal comes
// before any read of the class pet list.  Order: the gate (MW.ClassPets.Enable 0: ignored), in world, the token bucket (the excess dropped
// unread), the size and version, then Player::RequestClassPetFocus (not a live class pet, a module guardian, a charm holds the bar, already
// focused, SetFocusedPet).  A refusal resends 0x568 (the client's view resyncs); no chat line.  Success: 0x568 from SetFocusedPet's mark
void WorldSession::HandleMWPetFocusOpcode(WorldPacket& recvData)
{
    if (!Player::IsClassPetsEnabled())
    {
        recvData.rfinish();
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: 0x569 from account {}: class pets are off (MW.ClassPets.Enable = 0): ignored", GetAccountId());
        return;
    }

    Player* player = GetPlayer();
    if (!player || !player->IsInWorld() || player->IsBeingTeleported())
    {
        recvData.rfinish();
        return;
    }

    RefillPetFocusTokens(_mwPetFocusTokens, _mwPetFocusRefillMs, uint64(GameTime::GetGameTimeMS().count()));
    if (!_mwPetFocusTokens)
    {
        recvData.rfinish();
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: 0x569 from {} ({}): too fast ({} focus changes, then one per {} ms): dropped", player->GetName(),
            player->GetGUID().ToString(), MW_PET_FOCUS_TOKENS, MW_PET_FOCUS_REFILL_MS);
        return;
    }
    --_mwPetFocusTokens;

    // The size before any read (a short read throws)
    if (recvData.size() < 1 + 8)
    {
        recvData.rfinish();
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: 0x569 from {} ({}): {} bytes, want 9: ignored", player->GetName(), player->GetGUID().ToString(),
            recvData.size());
        return;
    }
    uint8 version = 0;
    uint64 rawGuid = 0;
    recvData >> version >> rawGuid;
    recvData.rfinish();
    if (version != 1)
    {
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: 0x569 from {} ({}): version {} (want 1): ignored", player->GetName(), player->GetGUID().ToString(),
            uint32(version));
        return;
    }

    ObjectGuid const guid(rawGuid);
    MWClassPetFocusResult const result = player->RequestClassPetFocus(guid);
    if (result != MW_CLASS_PET_FOCUS_OK)
    {
        player->MarkClassPetsDirty(true);
        LOG_DEBUG("entities.pet", "MergedWorlds 24-P3c: 0x569 from {} ({}) for {}: {}", player->GetName(), player->GetGUID().ToString(), guid.ToString(),
            Player::GetClassPetFocusResultText(result));
    }
}

// MergedWorlds T1631: 0x56F CMSG_MW_PET_ORDER, an order from one class pet's own bar or from the block for all pets.  u8 version 1, u8 op, then the body
// of the stock pet message.  The orders run through the stock handlers, so every test there holds (known spells, the login ward, Focused Commander, a
// module's pets by their module); IsMWPetOrderTarget widens them to a held class pet and narrows them to the one named
namespace
{
    enum MWPetOrderOp : uint8
    {
        MW_PET_ORDER_ACTION         = 1,
        MW_PET_ORDER_ALL            = 2,    // the body of CMSG_PET_ACTION, its pet guid ignored: Attack, Follow, Stay or a stance, to every pet
        MW_PET_ORDER_SET_ACTION     = 3,
        MW_PET_ORDER_AUTOCAST       = 4,
        MW_PET_ORDER_CAST_SPELL     = 5,
        MW_PET_ORDER_STOP_ATTACK    = 6
    };

    class PetOrderScope
    {
    public:
        explicit PetOrderScope(bool& flag) : _flag(flag) { _flag = true; }
        ~PetOrderScope() { _flag = false; }
        PetOrderScope(PetOrderScope const&) = delete;
        PetOrderScope& operator=(PetOrderScope const&) = delete;
    private:
        bool& _flag;
    };

    WorldPacket MakePetAction(ObjectGuid guid, uint32 action, ObjectGuid target)
    {
        WorldPacket packet(CMSG_PET_ACTION, 8 + 4 + 8);
        packet << guid << action << target;
        return packet;
    }
}

bool WorldSession::IsMWPetOrderTarget(Unit const* unit) const
{
    return _mwPetOrderScope && _player->IsClassPetsCommandTarget(unit);
}

void WorldSession::HandleMWPetOrderOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    uint8 version = 0;
    uint8 op = 0;
    if (recvData.size() >= 2)
        recvData >> version >> op;
    std::size_t const bodySize = recvData.size() >= 2 ? recvData.size() - 2 : 0;
    recvData.rfinish();

    if (!Player::IsPetBarsEnabled() || version != 1 || !player || !player->IsInWorld() || player->IsBeingTeleported())
    {
        LOG_DEBUG("entities.pet", "MergedWorlds T1631: 0x56F from account {}: version {} op {}: ignored", GetAccountId(), uint32(version), uint32(op));
        return;
    }
    RefillPetFocusTokens(_mwPetOrderTokens, _mwPetOrderRefillMs, uint64(GameTime::GetGameTimeMS().count()), MW_PET_ORDER_TOKENS, MW_PET_ORDER_REFILL_MS);
    if (!_mwPetOrderTokens)
    {
        player->ResendPetBars();
        return;
    }
    --_mwPetOrderTokens;

    // The stock message and its size, before anything is read
    uint16 opcode = 0;
    bool sizeOk = false;
    switch (op)
    {
        case MW_PET_ORDER_ACTION:
        case MW_PET_ORDER_ALL:          opcode = CMSG_PET_ACTION;           sizeOk = bodySize == 8 + 4 + 8;                     break;
        case MW_PET_ORDER_SET_ACTION:   opcode = CMSG_PET_SET_ACTION;       sizeOk = bodySize == 16 || bodySize == 24;          break;
        case MW_PET_ORDER_AUTOCAST:     opcode = CMSG_PET_SPELL_AUTOCAST;   sizeOk = bodySize == 8 + 4 + 1;                     break;
        case MW_PET_ORDER_CAST_SPELL:   opcode = CMSG_PET_CAST_SPELL;       sizeOk = bodySize >= 8 + 1 + 4 + 1 + 4;             break;
        case MW_PET_ORDER_STOP_ATTACK:  opcode = CMSG_PET_STOP_ATTACK;      sizeOk = bodySize == 8;                             break;
        default:                                                                                                                break;
    }
    if (!sizeOk)
    {
        LOG_DEBUG("entities.pet", "MergedWorlds T1631: 0x56F from {}: op {} with {} bytes: ignored", player->GetName(), uint32(op), bodySize);
        return;
    }
    WorldPacket packet(opcode, bodySize);
    packet.append(recvData.contents() + 2, bodySize);
    ObjectGuid guid;
    packet >> guid;
    player->ResendPetBars();                    // done or refused: the client sees what is so now

    if (op == MW_PET_ORDER_ALL)
    {
        uint32 action = 0;
        ObjectGuid target;
        packet >> action >> target;
        HandleMWAllPetsOrder(action, target);
        return;
    }

    Unit* pet = ObjectAccessor::GetUnit(*player, guid);
    if (!pet || !player->IsClassPetsCommandTarget(pet))
    {
        LOG_DEBUG("entities.pet", "MergedWorlds T1631: 0x56F from {}: op {}: {} is no class pet of the player: refused", player->GetName(), uint32(op), guid.ToString());
        return;
    }
    packet.rpos(0);

    // What a module does with the stock message (an attack order ends /pet hold, a target nobody may attack is refused)
    if (!sScriptMgr->CanPacketReceive(this, packet))
        return;
    PetOrderScope scope(_mwPetOrderScope);
    switch (op)
    {
        case MW_PET_ORDER_ACTION:
            HandlePetAction(packet);
            break;
        case MW_PET_ORDER_SET_ACTION:
            HandlePetSetAction(packet);
            break;
        case MW_PET_ORDER_CAST_SPELL:
            HandlePetCastSpellOpcode(packet);
            break;
        case MW_PET_ORDER_AUTOCAST:
        {
            WorldPackets::Pet::PetSpellAutocast autocast(std::move(packet));
            autocast.Read();
            HandlePetSpellAutocastOpcode(autocast);
            break;
        }
        case MW_PET_ORDER_STOP_ATTACK:
        {
            WorldPackets::Pet::PetStopAttack stopAttack(std::move(packet));
            stopAttack.Read();
            HandlePetStopAttack(stopAttack);
            break;
        }
        default:
            break;
    }
}

// The block for all pets: the charm (both of them, T1314), every class pet, and each module's pets once, as the module fans the order out itself
void WorldSession::HandleMWAllPetsOrder(uint32 action, ObjectGuid target)
{
    uint32 const id = UNIT_ACTION_BUTTON_ACTION(action);
    uint8 const flag = UNIT_ACTION_BUTTON_TYPE(action);
    bool const isAttack = flag == ACT_COMMAND && id == COMMAND_ATTACK;
    if (!isAttack && !(flag == ACT_COMMAND && (id == COMMAND_FOLLOW || id == COMMAND_STAY)) && !(flag == ACT_REACTION && id <= REACT_AGGRESSIVE))
        return;
    if (isAttack && (!target || _player->RefuseWhileLoginWarded()))
        return;

    // By guid: an order may end a pet.  The charm obeys if it is a creature under the player's orders; a vehicle they drive or a class pet they steer
    // gets none
    ObjectGuid const steered = _player->GetCharmGUID();
    ObjectGuid const charm = _player->HasCommandedCharm() ? steered : ObjectGuid::Empty;
    std::vector<ObjectGuid> classPets;
    for (Pet* pet : _player->GetClassPets())
        if (pet->IsAlive() && pet->GetGUID() != steered)
            classPets.push_back(pet->GetGUID());
    std::vector<ObjectGuid> others;             // a module's pets, one of each world, and a guardian on the bar that is neither
    std::vector<uint8> worlds;
    for (Unit* unit : _player->m_Controlled)
    {
        if (!unit || !unit->IsAlive() || !MWModuleGuardians::IsOwnedBy(unit, _player))
            continue;
        uint8 const world = MWModuleGuardians::GetWorld(unit);
        if (std::find(worlds.begin(), worlds.end(), world) != worlds.end())
            continue;
        worlds.push_back(world);
        others.push_back(unit->GetGUID());
    }
    if (Guardian* guardian = _player->GetGuardianPet(); guardian && !steered && !guardian->IsPet() && !MWModuleGuardians::IsModuleGuardian(guardian))
        others.push_back(guardian->GetGUID());

    ObjectGuid const first = charm ? charm : !classPets.empty() ? classPets.front() : !others.empty() ? others.front() : ObjectGuid::Empty;
    if (!first || !sScriptMgr->CanPacketReceive(this, MakePetAction(first, action, target)))
        return;
    if (charm)
    {
        WorldPacket packet = MakePetAction(charm, action, target);
        HandlePetAction(packet);
    }
    // Focused Commander says so once, not once a pet
    if ((classPets.empty() && others.empty()) || MWMetaPetKeys::RefuseWindowCommand(_player))
        return;
    for (ObjectGuid const& guid : others)
    {
        WorldPacket packet = MakePetAction(guid, action, target);
        HandlePetAction(packet);
    }
    PetOrderScope scope(_mwPetOrderScope);
    for (ObjectGuid const& guid : classPets)
    {
        WorldPacket packet = MakePetAction(guid, action, target);
        HandlePetAction(packet);
    }
}
