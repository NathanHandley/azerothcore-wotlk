/*
 * MergedWorlds T1328: hits between a player and a creature many levels above him.  See MWLevelGap.h
 */

#include "MWLevelGap.h"
#include "Creature.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Unit.h"
#include "World.h"

namespace
{
    // SHARED.md's world number of EverQuest's Norrath; the core defines only Azeroth's
    constexpr uint8 WORLD_NORRATH = 5;

    bool IsTrainingDummy(Creature const* creature)
    {
        static uint32 const dummyScript = sObjectMgr->GetScriptId("npc_training_dummy");
        static uint32 const tournamentScript = sObjectMgr->GetScriptId("npc_tournament_training_dummy");
        uint32 const script = creature->GetScriptId();
        return script && (script == dummyScript || script == tournamentScript);
    }

    // Whether the spell is an attack at all: a hostile one that rolls to hit, does damage, takes control or taunts.  What has no defense class and does none
    // of it (a quest's or a script's own spell) keeps working
    bool IsAttack(SpellInfo const* spellInfo)
    {
        if (spellInfo->IsPositive())
            return false;
        if (spellInfo->DmgClass != SPELL_DAMAGE_CLASS_NONE || spellInfo->GetAllEffectsMechanicMask() != 0)
            return true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            switch (spellInfo->Effects[i].Effect)
            {
                case SPELL_EFFECT_SCHOOL_DAMAGE:
                case SPELL_EFFECT_ENVIRONMENTAL_DAMAGE:
                case SPELL_EFFECT_HEALTH_LEECH:
                case SPELL_EFFECT_POWER_DRAIN:
                case SPELL_EFFECT_POWER_BURN:
                case SPELL_EFFECT_WEAPON_DAMAGE:
                case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
                case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
                case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
                case SPELL_EFFECT_ATTACK_ME:
                    return true;
                default:
                    break;
            }
            switch (spellInfo->Effects[i].ApplyAuraName)
            {
                case SPELL_AURA_PERIODIC_DAMAGE:
                case SPELL_AURA_PERIODIC_DAMAGE_PERCENT:
                case SPELL_AURA_PERIODIC_LEECH:
                case SPELL_AURA_PERIODIC_MANA_LEECH:
                case SPELL_AURA_MOD_CONFUSE:
                case SPELL_AURA_MOD_CHARM:
                case SPELL_AURA_MOD_POSSESS:
                case SPELL_AURA_MOD_FEAR:
                case SPELL_AURA_MOD_STUN:
                case SPELL_AURA_MOD_ROOT:
                case SPELL_AURA_MOD_SILENCE:
                case SPELL_AURA_MOD_PACIFY:
                case SPELL_AURA_MOD_PACIFY_SILENCE:
                case SPELL_AURA_MOD_DECREASE_SPEED:
                case SPELL_AURA_MOD_TAUNT:
                    return true;
                default:
                    break;
            }
        }
        return false;
    }

    bool IsQuestItem(Item const* item)
    {
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        return proto && (proto->Class == ITEM_CLASS_QUEST || proto->Bonding == BIND_QUEST_ITEM || proto->Bonding == BIND_QUEST_ITEM1);
    }
}

MWLevelGap::Rule MWLevelGap::GetRule(WorldObject const* attacker, Unit const* victim)
{
    if (!attacker || !victim || attacker == victim || !victim->IsAlive())
        return Rule::None;

    Player const* attackingPlayer = attacker->GetCharmerOrOwnerPlayerOrPlayerItself();
    Player const* struckPlayer = victim->GetCharmerOrOwnerPlayerOrPlayerItself();
    if ((attackingPlayer != nullptr) == (struckPlayer != nullptr))
        return Rule::None;

    Player const* player = attackingPlayer ? attackingPlayer : struckPlayer;
    Creature const* creature = attackingPlayer ? victim->ToCreature() : attacker->ToCreature();
    // Signed: a creature below the player has a negative gap
    if (!creature || int32(creature->GetLevel()) - int32(player->GetLevel()) < int32(sWorld->getIntConfig(CONFIG_MW_LEVEL_GAP_LEVELS)))
        return Rule::None;

    if (!sWorld->getBoolConfig(CONFIG_MW_LEVEL_GAP_ENABLED) || player->IsGameMaster() || player->IsCharmed() || creature->IsTrigger() || IsTrainingDummy(creature))
        return Rule::None;

    // In a vehicle the vehicle fights, and a creature the player steers fights as itself (the Eye of Acherus).  A passenger on another player's mount is not
    // in a vehicle
    Unit const* side = attackingPlayer ? attacker->ToUnit() : victim;
    Unit const* base = player->GetVehicleBase();
    if ((side && side->IsCreature() && (side->IsVehicle() || side->isPossessed())) || (base && base->IsCreature()))
        return Rule::None;

    uint8 const world = MapWorlds::GetWorldOfMap(creature->GetMapId());
    if ((world != MAP_WORLD_AZEROTH && world != WORLD_NORRATH) || creature->IsFriendlyTo(player))
        return Rule::None;

    return attackingPlayer ? Rule::NeverLands : Rule::AlwaysLands;
}

MWLevelGap::Rule MWLevelGap::GetRule(WorldObject const* attacker, Unit const* victim, SpellInfo const* spellInfo)
{
    Rule const rule = GetRule(attacker, victim);
    return rule == Rule::NeverLands && !IsAttack(spellInfo) ? Rule::None : rule;
}

void MWLevelGap::Apply(Unit const* attacker, Unit const* victim, MeleeHitOutcome& outcome, uint8& outcomeFlags)
{
    if (outcome == MELEE_HIT_EVADE)
        return;
    switch (GetRule(attacker, victim))
    {
        case Rule::NeverLands:
            outcome = MELEE_HIT_MISS;
            break;
        case Rule::AlwaysLands:
            if (outcome == MELEE_HIT_MISS || outcome == MELEE_HIT_DODGE || outcome == MELEE_HIT_PARRY)
                outcome = MELEE_HIT_NORMAL;
            // A block takes the shield's value off, never the whole swing
            outcomeFlags &= ~MW_MELEE_OUTCOME_FULL_BLOCK;
            break;
        default:
            break;
    }
}

SpellMissInfo MWLevelGap::Apply(WorldObject const* caster, Unit const* target, Spell const* spell, SpellMissInfo missInfo)
{
    switch (missInfo)
    {
        case SPELL_MISS_IMMUNE:
        case SPELL_MISS_IMMUNE2:
        case SPELL_MISS_EVADE:
            return missInfo;
        default:
            break;
    }
    switch (GetRule(caster, target, spell->GetSpellInfo()))
    {
        case Rule::NeverLands:
            return IsQuestItem(spell->m_CastItem) ? missInfo : SPELL_MISS_MISS;
        case Rule::AlwaysLands:
            return missInfo == SPELL_MISS_REFLECT || missInfo == SPELL_MISS_ABSORB ? missInfo : SPELL_MISS_NONE;
        default:
            return missInfo;
    }
}
