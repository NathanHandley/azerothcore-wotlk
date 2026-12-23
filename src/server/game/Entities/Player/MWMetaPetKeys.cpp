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

#include "MWMetaPetKeys.h"
#include "MWMetaLink.h"
#include "CharmInfo.h"
#include "Chat.h"
#include "CombatManager.h"
#include "Creature.h"
#include "DataMap.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "Random.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "ThreatManager.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

namespace
{
    char const* const LOG_NAME = "entities.pet";
    char const* const STATE_KEY = "MWMetaPetKeys";
    constexpr uint32 UPDATE_INTERVAL_MS = 250;
    constexpr uint32 REFUSED_TEXT_INTERVAL_MS = 1500;

    struct PetKeysState : public DataMap::Base
    {
        std::vector<ObjectGuid> Berserk;            // the creatures this player's charm let go
        uint32 UpdateTimerMs = 0;
        uint32 RefusedTextTimerMs = 0;
        uint64 ToPets = 0;                          // .eqmeta: the damage moved, the commands refused, the creatures gone berserk (this login)
        uint64 ToOwner = 0;
        uint32 Refused = 0;
        uint32 WentBerserk = 0;
    };

    // The rows (the approved numbers until they are loaded; a spell id has none)
    struct PetKeysNumbers
    {
        uint32 CommanderDamagePercent = 20;
        uint32 CharmDamageReductionPercent = 25;
        uint32 BerserkDamagePercent = 50;
        uint32 BerserkSpellId = 0;
        uint32 SufferingDamageSpellId = 0;
    };
    PetKeysNumbers s_numbers;

    thread_local uint32 s_redirecting = 0;
    thread_local uint32 s_noRedirect = 0;

    struct RedirectScope
    {
        RedirectScope() { ++s_redirecting; }
        ~RedirectScope() { --s_redirecting; }
        RedirectScope(RedirectScope const&) = delete;
        RedirectScope& operator=(RedirectScope const&) = delete;
    };

    bool Holds(Player const* player, MWMetaStat stat)
    {
        return player && player->GetMetaBonus(stat) > 0.0f && MWMetaMechanics::IsFilled();
    }

    PetKeysState* GetState(Player* player)
    {
        return player->CustomData.GetDefault<PetKeysState>(STATE_KEY);
    }

    // A crowd control that keeps a pet from taking commands.  States, not UNIT_FLAG_STUNNED: a mounted owner's waiting pet has only the flag.  Ragnarok's
    // stun, freeze, stone and sleep are a root and a silence at once on its own creatures (mod-rowow UpdateStatusChangeOptions), never a stun
    bool IsOutOfCommand(Unit const* pet)
    {
        return pet->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING) ||
            (!pet->IsPet() && pet->HasUnitState(UNIT_STATE_ROOT) && pet->HasUnitFlag(UNIT_FLAG_SILENCED));
    }

    bool CanTakeRedirect(Player const* player, Unit const* pet)
    {
        return pet->IsInWorld() && pet->IsAlive() && pet->GetMap() == player->GetMap() && !IsOutOfCommand(pet) &&
            !pet->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_NON_ATTACKABLE);
    }

    Unit* SelectPet(Player* player, Unit const* attacker)
    {
        std::vector<Unit*> pets;
        for (Unit* unit : player->m_Controlled)
            if (unit != attacker && MWMetaPetKeys::GetPetOwner(unit) == player && CanTakeRedirect(player, unit))
                pets.push_back(unit);
        std::vector<Creature*> modulePets;
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
            if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
                handler->CollectModulePets(player, modulePets);
        for (Creature* creature : modulePets)
            if (creature && creature != attacker && std::find(pets.begin(), pets.end(), creature) == pets.end() &&
                MWMetaPetKeys::GetPetOwner(creature) == player && CanTakeRedirect(player, creature))
                pets.push_back(creature);
        return pets.empty() ? nullptr : pets[urand(0, uint32(pets.size() - 1))];
    }

    // The client takes a hit off the health it shows as soon as the hit's log line comes, which every engine sends before it deals the damage, and puts that right
    // only when the health changes.  A moved hit changes nothing on its victim, so everyone who saw the line gets the true health
    void SendHealthCorrection(Unit* victim)
    {
        WorldPacket data(SMSG_HEALTH_UPDATE, 8 + 1 + 4);
        data << victim->GetPackGUID();
        data << uint32(victim->GetHealth());
        victim->SendMessageToSet(&data, true);
    }

    // A creature under a player's real charm: not possessed, not driven
    bool IsRealCharm(Unit const* unit)
    {
        return unit && unit->IsCreature() && !unit->IsVehicle() && !unit->HasUnitState(UNIT_STATE_POSSESSED);
    }

    void EndCharmOf(Unit* charm)
    {
        charm->RemoveAurasByType(SPELL_AURA_MOD_CHARM);
        charm->RemoveAurasByType(SPELL_AURA_AOE_CHARM);
    }

    void KeepOnCaster(Unit* creature, Player* player)
    {
        ThreatManager& threat = creature->GetThreatMgr();
        if (threat.GetFixateTarget() == player || !creature->CanHaveThreatList())
            return;
        if (!threat.IsThreatenedBy(player, true))
            threat.AddThreat(player, 1.0f, nullptr, true, true);
        threat.FixateTarget(player);
    }

    void StartBerserk(Player* charmer, Unit* released)
    {
        uint32 const spellId = s_numbers.BerserkSpellId;
        if (!spellId || !Holds(charmer, MW_META_STAT_PUPPETMASTER) || !released->IsAlive() || !released->IsInWorld() || released->IsDuringRemoveFromWorld() ||
            !charmer->IsAlive() || !charmer->IsInWorld() || charmer->IsDuringRemoveFromWorld() || charmer->IsBeingTeleportedFar() ||
            released->GetMap() != charmer->GetMap() || (released->GetOwnerGUID() && released->GetOwnerGUID().IsPlayer()))
            return;
        Aura* aura = charmer->AddAura(spellId, released);
        if (!aura)
            return;
        KeepOnCaster(released, charmer);
        PetKeysState* state = GetState(charmer);
        ++state->WentBerserk;
        if (std::find(state->Berserk.begin(), state->Berserk.end(), released->GetGUID()) == state->Berserk.end())
            state->Berserk.push_back(released->GetGUID());
        LOG_DEBUG(LOG_NAME, "MWMetaPetKeys: {} let go by {} ({}) goes berserk for {} ms", released->GetGUID().ToString(), charmer->GetName(),
            charmer->GetGUID().GetCounter(), aura->GetDuration());
    }
}

void MWMetaPetKeys::LoadRow(std::string const& name, int32 value)
{
    uint32 const number = uint32(std::max(0, value));
    if (name == "FocusedCommanderDamagePercent")
        s_numbers.CommanderDamagePercent = number;
    else if (name == "PuppetmasterDamageReductionPercent")
        s_numbers.CharmDamageReductionPercent = std::min<uint32>(number, 100);
    else if (name == "PuppetmasterBerserkDamagePercent")
        s_numbers.BerserkDamagePercent = number;
    else if (name == "PuppetmasterBerserkSpellId")
        s_numbers.BerserkSpellId = number;
    else if (name == "ExchangeSufferingDamageSpellId")
        s_numbers.SufferingDamageSpellId = number;
}

Player* MWMetaPetKeys::GetPetOwner(Unit const* unit)
{
    if (!unit || !unit->IsCreature() || unit->IsCharmed() || unit->IsTotem() || unit->IsVehicle())
        return nullptr;
    if (unit->IsPet() || unit->IsGuardian())
        if (Unit* owner = unit->GetOwner(); owner && owner->IsPlayer())
            return owner->ToPlayer();
    Creature const* creature = unit->ToCreature();
    if (!creature->IsSummon())
        return nullptr;
    Unit* summoner = creature->ToTempSummon()->GetSummonerUnit();
    if (summoner && summoner->IsPlayer() && summoner->ToPlayer()->IsModulePet(creature))
        return summoner->ToPlayer();
    return nullptr;
}

float MWMetaPetKeys::GetDamageFactor(Unit const* dealer)
{
    if (!dealer || !dealer->IsCreature())
        return 1.0f;
    if (ObjectGuid const charmerGuid = dealer->GetCharmerGUID())
    {
        if (!charmerGuid.IsPlayer() || !IsRealCharm(dealer))
            return 1.0f;
        Unit const* charmer = dealer->GetCharmer();
        if (!charmer || !Holds(charmer->ToPlayer(), MW_META_STAT_PUPPETMASTER))
            return 1.0f;
        return float(100 - s_numbers.CharmDamageReductionPercent) / 100.0f;
    }
    if (Player const* owner = GetPetOwner(dealer))
    {
        if (!Holds(owner, MW_META_STAT_FOCUSED_COMMANDER) || owner->GetHealth() < owner->GetMaxHealth())
            return 1.0f;
        return 1.0f + float(s_numbers.CommanderDamagePercent) / 100.0f;
    }
    if (uint32 const berserk = s_numbers.BerserkSpellId; berserk && dealer->HasAura(berserk))
        return 1.0f + float(s_numbers.BerserkDamagePercent) / 100.0f;
    return 1.0f;
}

bool MWMetaPetKeys::IgnoresCommands(Player const* player)
{
    return Holds(player, MW_META_STAT_FOCUSED_COMMANDER) && player->GetHealth() < player->GetMaxHealth();
}

bool MWMetaPetKeys::RefuseWindowCommand(Player* player)
{
    if (!IgnoresCommands(player))
        return false;
    PetKeysState* state = GetState(player);
    ++state->Refused;
    if (!state->RefusedTextTimerMs)
    {
        state->RefusedTextTimerMs = REFUSED_TEXT_INTERVAL_MS;
        ChatHandler(player->GetSession()).SendNotification("Your pets ignore your commands until you are at full health.");
    }
    return true;
}

bool MWMetaPetKeys::RefuseCommand(Player* player, Unit const* pet, uint8 flag, uint32 actionOrSpell, int16 castCount)
{
    if ((flag == ACT_COMMAND && actionOrSpell == COMMAND_ABANDON) || !IgnoresCommands(player) || GetPetOwner(pet) != player)
        return false;
    RefuseWindowCommand(player);
    bool const isSpell = flag == ACT_ENABLED || flag == ACT_DISABLED || (flag == ACT_PASSIVE && actionOrSpell);
    if (!isSpell)
        return true;
    // The client's pending cast and the button's cooldown end, as MWModuleGuardians::EndPetCast and stock's own refusal do
    if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(actionOrSpell))
    {
        WorldPacket data(SMSG_PET_CAST_FAILED, 1 + 4 + 1);
        Spell::WriteCastResultInfo(data, player, spellInfo, castCount >= 0 ? uint8(castCount) : uint8(0), SPELL_FAILED_DONT_REPORT, SPELL_CUSTOM_ERROR_NONE);
        player->SendDirectMessage(&data);
        if (!pet->ToCreature()->HasSpellCooldown(actionOrSpell))
            player->SendClearCooldown(actionOrSpell, const_cast<Unit*>(pet));
    }
    return true;
}

bool MWMetaPetKeys::IsRedirecting()
{
    return s_redirecting != 0;
}

void MWMetaPetKeys::HoldRedirect(bool open)
{
    if (open)
        ++s_noRedirect;
    else if (s_noRedirect)
        --s_noRedirect;
}

uint32 MWMetaPetKeys::RedirectDamage(Unit* attacker, Unit* victim, uint32 damage, DamageEffectType damageType, SpellSchoolMask schoolMask,
    SpellInfo const* spellInfo, bool durabilityLoss)
{
    if (!damage || s_redirecting || s_noRedirect || MWMetaLink::IsApplying() || attacker == victim || damageType == SELF_DAMAGE || damageType == NODAMAGE || !victim->IsAlive())
        return damage;
    Player* player = victim->ToPlayer();
    bool const toPet = player != nullptr;
    if (!player)
        player = GetPetOwner(victim);
    if (!Holds(player, MW_META_STAT_EXCHANGE_SUFFERING) || !player->IsAlive() || !player->IsInWorld() || player->GetMap() != victim->GetMap())
        return damage;
    // A game master's god mode keeps the damage where it is: nothing happens to them anyway
    if (toPet && player->GetCommandStatus(CHEAT_GOD))
        return damage;
    if (!toPet && IsOutOfCommand(victim))
        return damage;
    Unit* receiver = toPet ? SelectPet(player, attacker) : player;
    if (!receiver || receiver == attacker)
        return damage;

    // The victim's armor, resistances and absorbs were counted before Unit::DealDamage; the receiver's immunity and absorbs count now, as for stock's shared
    // damage (SPELL_AURA_SHARE_DAMAGE_PCT)
    uint32 dealt = damage;
    uint32 absorb = 0;
    uint32 resist = 0;
    RedirectScope scope;
    if (receiver->IsImmunedToDamageOrSchool(schoolMask))
    {
        absorb = dealt;
        dealt = 0;
    }
    else
    {
        DamageInfo info(attacker, receiver, dealt, spellInfo, schoolMask, damageType);
        Unit::CalcAbsorbResist(info, true);
        absorb = info.GetAbsorb();
        resist = info.GetResist();
        dealt = info.GetDamage();
        Unit::DealDamageMods(receiver, dealt, &absorb);
    }

    PetKeysState* state = GetState(player);
    (toPet ? state->ToPets : state->ToOwner) += dealt;
    if (attacker)
    {
        if (SpellInfo const* logSpell = sSpellMgr->GetSpellInfo(s_numbers.SufferingDamageSpellId))
            attacker->SendSpellNonMeleeDamageLog(receiver, logSpell, dealt, schoolMask, absorb, resist, damageType == DIRECT_DAMAGE, 0, false, true);
        // A tick starts no fight, as in stock: a long poison would hold both in combat
        if (damageType != DOT && !attacker->IsFriendlyTo(receiver))
            attacker->AtTargetAttacked(receiver, !spellInfo || spellInfo->HasInitialAggro());
    }
    // No CleanDamage: the attacker's rage comes from the hit itself, once.  A melee ability is not handed on, so the receiver's damage shields stay quiet
    Unit::DealDamage(attacker, receiver, dealt, nullptr, damageType, schoolMask, spellInfo && spellInfo->DmgClass == SPELL_DAMAGE_CLASS_MELEE ? nullptr : spellInfo,
        durabilityLoss);
    SendHealthCorrection(victim);
    return 0;
}

Unit* MWMetaPetKeys::GetSecondCharm(Player const* player)
{
    if (!player || player->m_Controlled.empty())
        return nullptr;
    ObjectGuid const first = player->GetCharmGUID();
    for (Unit* unit : player->m_Controlled)
        if (unit->GetCharmerGUID() == player->GetGUID() && unit->GetGUID() != first)
            return unit;
    return nullptr;
}

bool MWMetaPetKeys::MayCharmSecond(Unit const* caster)
{
    Player const* player = caster ? caster->ToPlayer() : nullptr;
    return Holds(player, MW_META_STAT_PUPPETMASTER) && IsRealCharm(player->GetCharm()) && !GetSecondCharm(player);
}

bool MWMetaPetKeys::MakeRoomForCharm(Unit* caster, SpellInfo const* spellInfo, Unit* target)
{
    Player* player = caster ? caster->ToPlayer() : nullptr;
    if (!player)
        return false;
    Unit* second = GetSecondCharm(player);
    if (!Holds(player, MW_META_STAT_PUPPETMASTER) || !spellInfo->HasAura(SPELL_AURA_MOD_CHARM) || !IsRealCharm(player->GetCharm()))
    {
        if (second)
            EndCharmOf(second);
        return false;
    }
    if (target && target->GetCharmerGUID() == player->GetGUID())
        EndCharmOf(target);
    else if (second)
        EndCharmOf(player->GetCharm());
    return true;
}

bool MWMetaPetKeys::KeepsCharm(Player* charmer, Unit* target, CharmType type)
{
    if (type != CHARM_TYPE_CHARM || !target->IsCreature())
        return false;
    if (uint32 const berserk = s_numbers.BerserkSpellId)
        target->RemoveAurasDueToSpell(berserk);
    if (!MayCharmSecond(charmer))
        return false;
    charmer->MarkClassPetsDirty();      // the list names both from the next update on
    return true;
}

void MWMetaPetKeys::EndSecondCharm(Player* player)
{
    if (Unit* second = GetSecondCharm(player))
        EndCharmOf(second);
}

void MWMetaPetKeys::ReleaseCharm(Player* player, Unit* charm)
{
    if (GetSecondCharm(player))
        EndCharmOf(charm);
    else
        player->StopCastingCharm();
}

void MWMetaPetKeys::HandleCharmRelease(Player* charmer, Unit* released, CharmType type)
{
    if (!charmer || type != CHARM_TYPE_CHARM || !released->IsCreature() || !released->GetCharmInfo() || !Holds(charmer, MW_META_STAT_PUPPETMASTER))
        return;
    if (released->ToCreature()->HasReactState(REACT_PASSIVE))
        released->ToCreature()->SetReactState(REACT_AGGRESSIVE);
}

bool MWMetaPetKeys::HandleCharmEnd(Player* charmer, Unit* released, CharmType type)
{
    if (type == CHARM_TYPE_CHARM && released->IsCreature())
        StartBerserk(charmer, released);
    if (charmer->GetCharmGUID())
    {
        charmer->MarkClassPetsDirty();
        return charmer->GetCharmGUID() != released->GetGUID();
    }
    Unit* second = GetSecondCharm(charmer);
    if (!second)
        return false;
    charmer->SetGuidValue(UNIT_FIELD_CHARM, second->GetGUID());
    charmer->CharmSpellInitialize();
    charmer->MarkClassPetsDirty();
    return true;
}

bool MWMetaPetKeys::TakesCommand(Player* player, Unit const* named, Unit const* member, uint8 flag, uint32 action, bool stock)
{
    if (member == named || named->GetCharmerGUID() != player->GetGUID() || member->GetCharmerGUID() != player->GetGUID())
        return stock;
    if (flag == ACT_REACTION)
        return member->IsAlive();
    if (flag == ACT_COMMAND)
        return action != COMMAND_ABANDON && member->IsAlive();
    return stock;
}

void MWMetaPetKeys::GetListedCharms(Player const* player, std::vector<Unit*>& charms)
{
    Unit* second = GetSecondCharm(player);
    Unit* first = second ? player->GetCharm() : nullptr;
    if (!first)
        return;
    charms.push_back(first);
    charms.push_back(second);
}

void MWMetaPetKeys::SetBerserk(Unit* unit, bool apply)
{
    uint32 const spellId = s_numbers.BerserkSpellId;
    unit->ApplySpellImmune(spellId, IMMUNITY_STATE, SPELL_AURA_MOD_TAUNT, apply);
    unit->ApplySpellImmune(spellId, IMMUNITY_EFFECT, SPELL_EFFECT_ATTACK_ME, apply);
    unit->ApplySpellImmune(spellId, IMMUNITY_STATE, SPELL_AURA_MOD_ROOT, apply);
    unit->ApplySpellImmune(spellId, IMMUNITY_STATE, SPELL_AURA_MOD_DECREASE_SPEED, apply);
    unit->ApplySpellImmune(spellId, IMMUNITY_MECHANIC, MECHANIC_ROOT, apply);
    unit->ApplySpellImmune(spellId, IMMUNITY_MECHANIC, MECHANIC_SNARE, apply);
    if (apply)
    {
        unit->RemoveAurasByType(SPELL_AURA_MOD_ROOT);
        unit->RemoveAurasByType(SPELL_AURA_MOD_DECREASE_SPEED);
    }
    else
        unit->GetThreatMgr().FixateTarget(nullptr);
}

bool MWMetaPetKeys::IsBerserk(Unit const* unit)
{
    return unit && unit->IsCreature() && s_numbers.BerserkSpellId && unit->HasAura(s_numbers.BerserkSpellId);
}

Player* MWMetaPetKeys::GetBerserkTarget(Creature const* creature)
{
    if (!IsBerserk(creature))
        return nullptr;
    Player* player = ObjectAccessor::GetPlayer(*creature, creature->GetAura(s_numbers.BerserkSpellId)->GetCasterGUID());
    return player && player->IsAlive() ? player : nullptr;
}

void MWMetaPetKeys::Update(Player* player, uint32 diff)
{
    // The state is there only once one of the three did something
    PetKeysState* state = player->CustomData.Get<PetKeysState>(STATE_KEY);
    if (!state)
    {
        if (player->GetCharmGUID() && GetSecondCharm(player) && !Holds(player, MW_META_STAT_PUPPETMASTER))
            EndSecondCharm(player);
        return;
    }
    state->RefusedTextTimerMs = state->RefusedTextTimerMs > diff ? state->RefusedTextTimerMs - diff : 0;
    state->UpdateTimerMs += diff;
    if (state->UpdateTimerMs < UPDATE_INTERVAL_MS)
        return;
    state->UpdateTimerMs = 0;

    if (player->GetCharmGUID() && GetSecondCharm(player) && !Holds(player, MW_META_STAT_PUPPETMASTER))
        EndSecondCharm(player);

    if (state->Berserk.empty())
        return;
    uint32 const spellId = s_numbers.BerserkSpellId;
    std::vector<ObjectGuid> const guids = state->Berserk;
    for (ObjectGuid const& guid : guids)
    {
        Creature* creature = ObjectAccessor::GetCreature(*player, guid);
        bool const berserk = creature && creature->IsAlive() && creature->HasAura(spellId, player->GetGUID());
        if (berserk && player->IsAlive())
        {
            KeepOnCaster(creature, player);
            continue;
        }
        if (berserk)
            creature->RemoveAurasDueToSpell(spellId);
        state->Berserk.erase(std::remove(state->Berserk.begin(), state->Berserk.end(), guid), state->Berserk.end());
    }
}

void MWMetaPetKeys::BuildStateLines(Player* player, std::vector<std::string>& lines)
{
    PetKeysState const* state = player->CustomData.Get<PetKeysState>(STATE_KEY);
    PetKeysState const none;
    if (!state)
        state = &none;
    lines.push_back(Acore::StringFormat("pet keystones: 65 {} 72 {} 76 {}; refused {}, moved to pets {}, moved to you {}, berserk {} ({} now)",
        Holds(player, MW_META_STAT_FOCUSED_COMMANDER) ? "on" : "off", Holds(player, MW_META_STAT_PUPPETMASTER) ? "on" : "off",
        Holds(player, MW_META_STAT_EXCHANGE_SUFFERING) ? "on" : "off", state->Refused, state->ToPets, state->ToOwner, state->WentBerserk, state->Berserk.size()));
    Unit const* second = GetSecondCharm(player);
    lines.push_back(Acore::StringFormat("pet keystones: charm {} second charm {}", player->GetCharmGUID().GetCounter(), second ? second->GetGUID().GetCounter() : 0));
    if (Unit const* target = player->GetSelectedUnit())
        lines.push_back(Acore::StringFormat("pet keystones: target {} deals x{:.2f}, health {} of {}", target->GetGUID().GetCounter(), GetDamageFactor(target),
            target->GetHealth(), target->GetMaxHealth()));
}
