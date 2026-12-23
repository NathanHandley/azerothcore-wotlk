/*
 * MergedWorlds T1332: a player stunned only by EverQuest stuns still avoids attacks.  See MWStunAvoidance.h
 */

#include "MWStunAvoidance.h"
#include "MWWorlds.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Unit.h"
#include "World.h"

bool MWStunAvoidance::KeepsAvoidance(Unit const* victim)
{
    if (!victim->IsPlayer() || !victim->HasUnitState(UNIT_STATE_STUNNED) || victim->HasUnitState(UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
        return false;
    if (!sWorld->getBoolConfig(CONFIG_MW_STUN_AVOIDANCE_ENABLED))
        return false;

    // Stunned without an aura for it (a module's or a script's own hold): as before
    Unit::AuraEffectList const& stuns = victim->GetAuraEffectsByType(SPELL_AURA_MOD_STUN);
    if (stuns.empty())
        return false;

    // The converter gives an EverQuest stun the mechanic stunned; a mesmerize is the same aura with the mechanic incapacitated
    for (AuraEffect const* stun : stuns)
        if (stun->GetSpellInfo()->World != MW_WORLD_NORRATH || stun->GetSpellInfo()->GetEffectMechanic(stun->GetEffIndex()) != MECHANIC_STUN)
            return false;

    // City of Heroes' sleep and terrorize hold a player by the stunned state alone, without a stun aura (mod-cityofheroes, UpdateControlLock): what tells them
    // from the EverQuest stun beside them is their own aura
    for (AuraEffect const* hold : victim->GetAuraEffectsByType(SPELL_AURA_MOD_PACIFY_SILENCE))
    {
        if (hold->GetSpellInfo()->World != MW_WORLD_PRIMAL_EARTH)
            continue;
        Mechanics const mechanic = hold->GetSpellInfo()->GetEffectMechanic(hold->GetEffIndex());
        if (mechanic == MECHANIC_SLEEP || mechanic == MECHANIC_HORROR)
            return false;
    }
    return true;
}
