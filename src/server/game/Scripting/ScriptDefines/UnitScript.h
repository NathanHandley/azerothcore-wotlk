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

#ifndef SCRIPT_OBJECT_UNIT_SCRIPT_H_
#define SCRIPT_OBJECT_UNIT_SCRIPT_H_

#include "ScriptObject.h"
#include <vector>

enum UnitHook
{
    UNITHOOK_ON_HEAL,
    UNITHOOK_ON_DAMAGE,
    UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK,
    UNITHOOK_MODIFY_MELEE_DAMAGE,
    UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
    UNITHOOK_MODIFY_HEAL_RECEIVED,
    UNITHOOK_ON_BEFORE_ROLL_MELEE_OUTCOME_AGAINST,
    UNITHOOK_ON_AURA_APPLY,
    UNITHOOK_ON_AURA_REMOVE,
    UNITHOOK_IF_NORMAL_REACTION,
    UNITHOOK_CAN_SET_PHASE_MASK,
    UNITHOOK_IS_CUSTOM_BUILD_VALUES_UPDATE,
    UNITHOOK_SHOULD_TRACK_VALUES_UPDATE_POS_BY_INDEX,
    UNITHOOK_ON_PATCH_VALUES_UPDATE,
    UNITHOOK_ON_UNIT_UPDATE,
    UNITHOOK_ON_DISPLAYID_CHANGE,
    UNITHOOK_ON_UNIT_ENTER_EVADE_MODE,
    UNITHOOK_ON_UNIT_ENTER_COMBAT,
    UNITHOOK_ON_UNIT_EXIT_COMBAT,
    UNITHOOK_ON_UNIT_DEATH,
    UNITHOOK_ON_UNIT_SET_SHAPESHIFT_FORM,
    UNITHOOK_ON_CALCULATE_MELEE_DAMAGE, // MergedWorlds
    UNITHOOK_ON_UNIT_UPDATE_SPEED, // MergedWorlds
    UNITHOOK_IF_NORMAL_PLAYER_REACTION, // MergedWorlds
    UNITHOOK_IF_NORMAL_ATTACK_TARGET, // MergedWorlds
    UNITHOOK_ON_UNIT_KNOCK_BACK, // MergedWorlds
    UNITHOOK_IF_NORMAL_ASSIST_TARGET, // MergedWorlds
    UNITHOOK_IS_UNIT_KEEPING_COMBAT_WHILE_CASTING, // MergedWorlds
    UNITHOOK_ON_AFTER_ROLL_MELEE_OUTCOME, // MergedWorlds
    UNITHOOK_ON_DAMAGE_ABSORBED, // MergedWorlds
    UNITHOOK_END
};

enum ReputationRank : uint8;
class ByteBuffer;
class Spell;
class SpellInfo;
struct CalcDamageInfo;
struct BuildValuesCachePosPointers;

class UnitScript : public ScriptObject
{
protected:
    UnitScript(char const* name, bool addToScripts = true, std::vector<uint16> enabledHooks = std::vector<uint16>());

public:
    // Called when a unit deals healing to another unit
    virtual void OnHeal(Unit* /*healer*/, Unit* /*reciever*/, uint32& /*gain*/) { }

    // Called when a unit deals damage to another unit
    virtual void OnDamage(Unit* /*attacker*/, Unit* /*victim*/, uint32& /*damage*/) { }

    // MergedWorlds (T1482): called when absorb auras took some of a hit or tick, before what is left of it is dealt.  damageLeft is 0 when they took it whole,
    // which OnDamage never tells apart from no damage.  The attacker can be nullptr
    virtual void OnDamageAbsorbed(Unit* /*attacker*/, Unit* /*victim*/, uint32 /*absorbed*/, uint32 /*damageLeft*/) { }

    // Called when DoT's Tick Damage is being Dealt
    // Attacker can be nullptr if he is despawned while the aura still exists on target
    virtual void ModifyPeriodicDamageAurasTick(Unit* /*target*/, Unit* /*attacker*/, uint32& /*damage*/, SpellInfo const* /*spellInfo*/) { }

    // Called when Melee Damage is being Dealt
    virtual void ModifyMeleeDamage(Unit* /*target*/, Unit* /*attacker*/, uint32& /*damage*/) { }

    // Called when Spell Damage is being Dealt
    virtual void ModifySpellDamageTaken(Unit* /*target*/, Unit* /*attacker*/, int32& /*damage*/, SpellInfo const* /*spellInfo*/) { }

    // Called when Heal is Recieved
    virtual void ModifyHealReceived(Unit* /*target*/, Unit* /*healer*/, uint32& /*heal*/, SpellInfo const* /*spellInfo*/) { }

    //Called when Damage is Dealt
    virtual uint32 DealDamage(Unit* /*AttackerUnit*/, Unit* /*pVictim*/, uint32 damage, DamageEffectType /*damagetype*/) { return damage; }

    virtual void OnBeforeRollMeleeOutcomeAgainst(Unit const* /*attacker*/, Unit const* /*victim*/, WeaponAttackType /*attType*/, int32& /*attackerMaxSkillValueForLevel*/, int32& /*victimMaxSkillValueForLevel*/, int32& /*attackerWeaponSkill*/, int32& /*victimDefenseSkill*/, int32& /*crit_chance*/, int32& /*miss_chance*/, int32& /*dodge_chance*/, int32& /*parry_chance*/, int32& /*block_chance*/ ) {   };

    virtual void OnAuraApply(Unit* /*unit*/, Aura* /*aura*/) { }

    virtual void OnAuraRemove(Unit* /*unit*/, AuraApplication* /*aurApp*/, AuraRemoveMode /*mode*/) { }

    [[nodiscard]] virtual bool IfNormalReaction(Unit const* /*unit*/, Unit const* /*target*/, ReputationRank& /*repRank*/) { return true; }

    [[nodiscard]] virtual bool CanSetPhaseMask(Unit const* /*unit*/, uint32 /*newPhaseMask*/, bool /*update*/) { return true; }

    [[nodiscard]] virtual bool IsCustomBuildValuesUpdate(Unit const* /*unit*/, uint8 /*updateType*/, ByteBuffer& /*fieldBuffer*/, Player const* /*target*/, uint16 /*index*/) { return false; }

    [[nodiscard]] virtual bool ShouldTrackValuesUpdatePosByIndex(Unit const* /*unit*/, uint8 /*updateType*/, uint16 /*index*/) { return false; }

    virtual void OnPatchValuesUpdate(Unit const* /*unit*/, ByteBuffer& /*valuesUpdateBuf*/, BuildValuesCachePosPointers& /*posPointers*/, Player* /*target*/) { }

    /**
     * @brief This hook runs in Unit::Update
     *
     * @param unit Contains information about the Unit
     * @param diff Contains information about the diff time
     */
    virtual void OnUnitUpdate(Unit* /*unit*/, uint32 /*diff*/) { }

    virtual void OnDisplayIdChange(Unit* /*unit*/, uint32 /*displayId*/) { }

    virtual void OnUnitEnterEvadeMode(Unit* /*unit*/, uint8 /*evadeReason*/) { }
    virtual void OnUnitEnterCombat(Unit* /*unit*/, Unit* /*victim*/) { }
    virtual void OnUnitExitCombat(Unit* /*unit*/) { }
    virtual void OnUnitDeath(Unit* /*unit*/, Unit* /*killer*/) { }
    virtual void OnUnitSetShapeshiftForm(Unit* /*unit*/, uint8 /*form*/) { }

    /**
     * @brief MergedWorlds: called as a melee swing is worked out (Unit::CalculateMeleeDamage), once the attack type's proc flags are set.
     *
     * @param attacker Contains information about the attacking Unit
     * @param victim Contains information about the Unit attacked
     * @param damageInfo The swing's result, to be filled in: its damage, hitOutCome, HitInfo and TargetState
     * @return True when the script worked out the whole swing (a game's own combat rules, like mod-rowow's RO combat), so the core's
     * outcome roll, damage, armor, resilience, absorbs, item procs and daze are all skipped
     */
    [[nodiscard]] virtual bool OnCalculateMeleeDamage(Unit* /*attacker*/, Unit* /*victim*/, CalcDamageInfo* /*damageInfo*/) { return false; }

    /**
     * @brief MergedWorlds (research 38 section 7): called after the core rolls a white swing's outcome (and the sitting-victim crit rule),
     * before it is applied (Unit::CalculateMeleeDamage).  A module may replace the outcome (MELEE_HIT_BLOCK or MELEE_HIT_PARRY from any side)
     * and set MWMeleeOutcomeFlags: MW_MELEE_OUTCOME_FULL_BLOCK does nothing without MELEE_HIT_BLOCK, MW_MELEE_OUTCOME_NO_PARRY_HASTE nothing
     * without MELEE_HIT_PARRY.  Not called on MELEE_HIT_EVADE, nor when OnCalculateMeleeDamage returned true; a module must not set EVADE
     *
     * @param attacker The attacking Unit
     * @param victim The Unit attacked
     * @param attType The attack type of the swing
     * @param outcome The rolled outcome, which the module may change
     * @param mwOutcomeFlags MWMeleeOutcomeFlags for the outcome, 0 when called
     */
    virtual void OnAfterRollMeleeOutcome(Unit* /*attacker*/, Unit* /*victim*/, WeaponAttackType /*attType*/, MeleeHitOutcome& /*outcome*/,
        uint8& /*mwOutcomeFlags*/) { }

    /**
     * @brief MergedWorlds: called as a unit's speed is worked out (Unit::UpdateSpeed), just before it's set.
     *
     * @param unit The unit whose speed changes
     * @param moveType The movement type (UnitMoveType)
     * @param speed The speed rate the core worked out from the unit's template and auras, which the script may change (a game's own
     * walk speed rules, like mod-rowow's RO statuses)
     */
    virtual void OnUnitUpdateSpeed(Unit* /*unit*/, uint8 /*moveType*/, float& /*speed*/) { }

    /**
     * @brief MergedWorlds: asked in Unit::GetReactionTo between two players' units (or their pets) of different players, before the core's own rules
     * (the group's friendliness, PvP).
     *
     * @param selfPlayer The player whose unit reacts
     * @param targetPlayer The player whose unit it reacts to
     * @param repRank Set by a script that decides (City of Heroes: a confused hero's teammates are its foes)
     * @return false when the script decided (repRank is the reaction), true to leave it to the core
     */
    [[nodiscard]] virtual bool IfNormalPlayerReaction(Player const* /*selfPlayer*/, Player const* /*targetPlayer*/, ReputationRank& /*repRank*/) { return true; }

    /**
     * @brief MergedWorlds: asked in Unit::_IsValidAttackTarget once the unit flags allow the attack, before the reactions and PvP rules.
     *
     * @param attacker The unit attacking
     * @param target The unit attacked
     * @param bySpell The spell attacking, if any
     * @param isValid Set by a script that decides (City of Heroes: a confused hero may attack its teammates, who stay friendly to it)
     * @return false when the script decided (isValid is the answer), true to leave it to the core
     */
    [[nodiscard]] virtual bool IfNormalAttackTarget(Unit const* /*attacker*/, Unit const* /*target*/, SpellInfo const* /*bySpell*/, bool& /*isValid*/) { return true; }

    /**
     * @brief MergedWorlds: called in Spell::EffectKnockBack with the speeds the spell's effect gives, before the unit is knocked.
     *
     * @param target The unit knocked
     * @param spell The spell knocking it
     * @param effIndex The knockback effect
     * @param speedXY The horizontal speed (yards a second), which a script may change (City of Heroes: the knock's own magnitude on this target)
     * @param speedZ The vertical speed (yards a second), likewise
     */
    virtual void OnUnitKnockBack(Unit* /*target*/, Spell* /*spell*/, uint8 /*effIndex*/, float& /*speedXY*/, float& /*speedZ*/) { }

    /**
     * @brief MergedWorlds: asked in Unit::_IsValidAssistTarget once the target's own flags (unattackable, untargetable, immune) allow it, before the
     * reactions and PvP rules.
     *
     * @param assister The unit helping
     * @param target The unit helped
     * @param bySpell The spell helping, if any
     * @param isValid Set by a script that decides (City of Heroes: a confused hero's friend powers reach anyone, villains too)
     * @return false when the script decided (isValid is the answer), true to leave it to the core
     */
    [[nodiscard]] virtual bool IfNormalAssistTarget(Unit const* /*assister*/, Unit const* /*target*/, SpellInfo const* /*bySpell*/, bool& /*isValid*/) { return true; }

    /**
     * @brief MergedWorlds (CORE-QUEUE 8g, T326 b): whether this unit's cast in progress keeps full combat, its auto attack swings and its dodge, parry
     * and block (stock: a casting unit neither swings nor avoids).  mod-everquest answers yes for a player singing an EverQuest Bard song.  Asked on
     * every melee swing and avoidance roll that meets a casting unit, so an answer must be cheap (no aura scans, no allocation)
     *
     * @param unit The casting unit
     * @return true when the cast keeps full combat (any script's yes wins)
     */
    [[nodiscard]] virtual bool IsUnitKeepingCombatWhileCasting(Unit const* /*unit*/) { return false; }
};

#endif
