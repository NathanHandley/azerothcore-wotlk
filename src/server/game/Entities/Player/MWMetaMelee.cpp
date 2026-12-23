/*
 * MergedWorlds T1314: the Meta Keystones of the melee group.  See MWMetaMelee.h
 */

#include "MWMetaMelee.h"
#include "CellImpl.h"
#include "Containers.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "MWLevelGap.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Unit.h"
#include <algorithm>
#include <list>

namespace
{
    thread_local uint32 OpenDamageScopes = 0;

    bool Holds(Unit const* unit, MWMetaStat stat, bool formSkips)
    {
        Player const* player = unit ? unit->ToPlayer() : nullptr;
        return player && player->GetMetaReadBonus(stat, formSkips) > 0.0f && MWMetaMechanics::IsFilled();
    }

    uint32 Param(MWMetaStat stat, std::string_view name, int32 fallback)
    {
        return uint32(std::max(0, MWMetaMechanics::GetMechanicParam(uint8(stat), name, fallback)));
    }

    // An enemy the swing may reach: hostile, or already fighting the player, so nothing peaceful is pulled; never one held by a control effect damage breaks
    bool IsSuitable(Player* player, Unit* unit, float range, SpellSchoolMask schoolMask)
    {
        return unit->IsAlive() && !unit->IsTotem() && !unit->IsCritter() && player->IsWithinCombatRange(unit, range) &&
            player->IsValidAttackTarget(unit) && (player->IsHostileTo(unit) || unit->IsInCombatWith(player)) &&
            !unit->IsImmunedToDamageOrSchool(schoolMask) && !unit->HasBreakableByDamageCrowdControlAura() &&
            !(unit->IsCreature() && unit->ToCreature()->IsEvadingAttacks()) && player->IsWithinLOSInMap(unit) &&
            MWLevelGap::GetRule(player, unit) != MWLevelGap::Rule::NeverLands;     // T1328: a hit without a roll lands on no such creature either
    }

    void SendLog(Player* player, Unit* target, SpellInfo const* spellInfo, SpellSchoolMask schoolMask, uint32 damage, uint32 absorb, uint32 resist)
    {
        SpellNonMeleeDamage log(player, target, spellInfo, schoolMask);
        log.damage = damage;
        log.absorb = absorb;
        log.resist = resist;
        player->SendSpellNonMeleeDamageLog(&log);
    }
}

MWMetaMelee::DamageScope::DamageScope() { ++OpenDamageScopes; }
MWMetaMelee::DamageScope::~DamageScope() { --OpenDamageScopes; }
bool MWMetaMelee::DamageScope::IsOpen() { return OpenDamageScopes != 0; }

bool MWMetaMelee::HoldsBloodPact(Unit const* unit)
{
    return Holds(unit, MW_META_STAT_BLOOD_PACT, false);
}

uint32 MWMetaMelee::GetHealthCost(Unit const* unit, Powers power, uint32 cost)
{
    if (!unit || !cost)
        return 0;
    switch (power)
    {
        case POWER_MANA:
        case POWER_RO_SP:
            return std::max<uint32>(1, uint32(uint64(cost) * Param(MW_META_STAT_BLOOD_PACT, "MetaMechBloodPactManaPercent", 100) / 100));
        case POWER_RAGE:
        case POWER_FOCUS:
        case POWER_ENERGY:
        case POWER_RUNIC_POWER:
        case POWER_COH_ENDURANCE:
        {
            uint32 const maxPower = unit->GetMaxPower(power);
            if (!maxPower)
                return 0;
            // Max HP x (cost / max power) x 10%
            uint64 const share = uint64(unit->GetMaxHealth()) * cost * Param(MW_META_STAT_BLOOD_PACT, "MetaMechBloodPactResourcePercent", 10);
            return std::max<uint32>(1, uint32(share / (uint64(maxPower) * 100)));
        }
        default:
            return 0;
    }
}

bool MWMetaMelee::HoldsRecklessSwings(Unit const* unit)
{
    return Holds(unit, MW_META_STAT_RECKLESS_SWINGS, false);
}

bool MWMetaMelee::IsSingleTargetMeleeAbility(Spell const* spell)
{
    SpellInfo const* spellInfo = spell ? spell->GetSpellInfo() : nullptr;
    if (!spellInfo || spellInfo->DmgClass != SPELL_DAMAGE_CLASS_MELEE || spell->m_CastItem || spell->GetTriggeredByAuraSpellInfo() || spellInfo->IsAffectingArea())
        return false;
    for (SpellEffectInfo const& effect : spellInfo->Effects)
        if (effect.IsEffect() && effect.ChainTarget > 1)
            return false;
    return true;
}

void MWMetaMelee::DealRecklessSwing(Player* player, ObjectGuid struck, uint32 damage, SpellSchoolMask schoolMask, std::function<bool(Unit*)> const& canHit)
{
    if (!player || !damage || !player->IsInWorld() || !player->IsAlive() || DamageScope::IsOpen())
        return;
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(Param(MW_META_STAT_RECKLESS_SWINGS, "MetaMechRecklessSwingsHitSpellId", 0));
    if (!spellInfo)
    {
        LOG_ERROR("server.mwmeta", "Reckless Swings: no spell for its hit (MetaMechRecklessSwingsHitSpellId), nothing dealt");
        return;
    }

    float const range = float(Param(MW_META_STAT_RECKLESS_SWINGS, "MetaMechRecklessSwingsRangeInYards", 8));
    std::list<Unit*> targets;
    Acore::AnyUnfriendlyUnitInObjectRangeCheck check(player, player, range);
    Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(player, targets, check);
    Cell::VisitObjects(player, searcher, range);
    targets.remove_if([&](Unit* unit)
    {
        return unit == player || unit->GetGUID() == struck || !IsSuitable(player, unit, range, schoolMask) || (canHit && !canHit(unit));
    });

    DamageScope scope;
    if (!targets.empty())
    {
        Unit* target = Acore::Containers::SelectRandomContainerElement(targets);
        // The first enemy's armor and block are in the number already; a shield that absorbs still counts here
        DamageInfo info(player, target, damage, spellInfo, schoolMask, SPELL_DIRECT_DAMAGE);
        Unit::CalcAbsorbResist(info, true);
        uint32 dealt = info.GetDamage();
        uint32 absorb = info.GetAbsorb();
        Unit::DealDamageMods(target, dealt, &absorb);
        LOG_DEBUG("server.mwmeta", "Reckless Swings: {} deals {} ({} absorbed) of {} to {}", player->GetName(), dealt, absorb, damage, target->GetName());
        SendLog(player, target, spellInfo, schoolMask, dealt, absorb, info.GetResist());
        player->AtTargetAttacked(target, true);
        Unit::DealDamage(player, target, dealt, nullptr, SPELL_DIRECT_DAMAGE, schoolMask, spellInfo, false);
        return;
    }

    // The graze: never the last HP, and one more left, since a duel ends at 1
    uint32 const health = player->GetHealth();
    uint32 const wanted = uint32(uint64(damage) * Param(MW_META_STAT_RECKLESS_SWINGS, "MetaMechRecklessSwingsGrazePercent", 25) / 100);
    uint32 const graze = std::min(wanted, health > 2 ? health - 2 : 0);
    LOG_DEBUG("server.mwmeta", "Reckless Swings: {} grazes for {} ({} of {}), health {}", player->GetName(), graze, wanted, damage, health);
    if (!graze)
        return;
    SendLog(player, player, spellInfo, schoolMask, graze, 0, 0);
    // NODAMAGE: no broken auras, interrupted cast or shared damage
    Unit::DealDamage(player, player, graze, nullptr, NODAMAGE, schoolMask, spellInfo, false);
}

bool MWMetaMelee::HoldsCarefulStrikes(Unit const* unit)
{
    return Holds(unit, MW_META_STAT_LOCK_IN, false) && Param(MW_META_STAT_LOCK_IN, "MetaMechCarefulStrikesEnabled", 1) != 0;
}

bool MWMetaMelee::IsCarefulHit(Unit const* attacker, SpellInfo const* spellInfo, WeaponAttackType attackType)
{
    // The next-swing abilities are of the melee class too
    if (spellInfo ? spellInfo->DmgClass != SPELL_DAMAGE_CLASS_MELEE : attackType == RANGED_ATTACK)
        return false;
    return Holds(attacker, MW_META_STAT_LOCK_IN, true) && HoldsCarefulStrikes(attacker);
}

bool MWMetaMelee::IsCarefulAbility(Unit const* attacker, SpellInfo const* spellInfo)
{
    return spellInfo && IsCarefulHit(attacker, spellInfo, BASE_ATTACK);
}
