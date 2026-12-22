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

#ifndef SCRIPT_OBJECT_ALL_SPELL_SCRIPT_H_
#define SCRIPT_OBJECT_ALL_SPELL_SCRIPT_H_

#include "ScriptObject.h"
#include <list>
#include <vector>

typedef std::list< std::pair<Aura*, uint8> > DispelChargesList; // MergedWorlds eq-dispel-order: same as Unit.h

enum AllSpellHook
{
    ALLSPELLHOOK_ON_CALC_MAX_DURATION,
    ALLSPELLHOOK_ON_SPELL_CHECK_CAST,
    ALLSPELLHOOK_CAN_PREPARE,
    ALLSPELLHOOK_CAN_SCALING_EVERYTHING,
    ALLSPELLHOOK_CAN_SELECT_SPEC_TALENT,
    ALLSPELLHOOK_ON_SCALE_AURA_UNIT_ADD,
    ALLSPELLHOOK_ON_REMOVE_AURA_SCALE_TARGETS,
    ALLSPELLHOOK_ON_BEFORE_AURA_RANK_FOR_LEVEL,
    ALLSPELLHOOK_ON_DUMMY_EFFECT_GAMEOBJECT,
    ALLSPELLHOOK_ON_DUMMY_EFFECT_CREATURE,
    ALLSPELLHOOK_ON_DUMMY_EFFECT_ITEM,
    ALLSPELLHOOK_ON_CAST_CANCEL,
    ALLSPELLHOOK_ON_CAST,
    ALLSPELLHOOK_ON_PREPARE,
    ALLSPELLHOOK_ON_IS_AURA_EXCLUSIVE_BY_SPECIFIC_WITH,
    ALLSPELLHOOK_ON_AFTER_SPELL_HIT_RESULT, // MergedWorlds
    ALLSPELLHOOK_ON_DISPEL_SELECTION, // MergedWorlds
    ALLSPELLHOOK_ON_CALC_CAST_TIME, // MergedWorlds
    ALLSPELLHOOK_ON_SPELL_IGNORE_MIN_RANGE, // MergedWorlds
    ALLSPELLHOOK_ON_SPELL_IGNORE_RUNE_COST, // MergedWorlds (36-X4)
    ALLSPELLHOOK_ON_SPELL_MAX_RANGE, // MergedWorlds
    ALLSPELLHOOK_ON_CALC_POWER_COST, // MergedWorlds
    ALLSPELLHOOK_ON_MODIFY_RANGE, // MergedWorlds
    ALLSPELLHOOK_ON_AREA_TARGETS, // MergedWorlds
    ALLSPELLHOOK_ON_DIRECT_DAMAGE_DEALT, // MergedWorlds (T1314)
    ALLSPELLHOOK_END
};

enum SpellCastResult : uint8;
struct SpellNonMeleeDamage;
enum SpellEffIndex : uint8;

class AllSpellScript : public ScriptObject
{
protected:
    AllSpellScript(char const* name, std::vector<uint16> enabledHooks = std::vector<uint16>());

public:
    [[nodiscard]] bool IsDatabaseBound() const override { return false; }

    // Calculate max duration in applying aura
    virtual void OnCalcMaxDuration(Aura const* /*aura*/, int32& /*maxDuration*/) { }

    virtual void OnSpellCheckCast(Spell* /*spell*/, bool /*strict*/, SpellCastResult& /*res*/) { }

    [[nodiscard]] virtual bool CanPrepare(Spell* /*spell*/, SpellCastTargets const* /*targets*/, AuraEffect const* /*triggeredByAura*/) { return true; }

    [[nodiscard]] virtual bool CanScalingEverything(Spell* /*spell*/) { return false; }

    [[nodiscard]] virtual bool CanSelectSpecTalent(Spell* /*spell*/) { return true; }

    virtual void OnScaleAuraUnitAdd(Spell* /*spell*/, Unit* /*target*/, uint32 /*effectMask*/, bool /*checkIfValid*/, bool /*implicit*/, uint32 /*auraScaleMask*/, TargetInfo& /*targetInfo*/) { }

    virtual void OnRemoveAuraScaleTargets(Spell* /*spell*/, TargetInfo& /*targetInfo*/, uint32 /*auraScaleMask*/, bool& /*needErase*/) { }

    // MergedWorlds: the hit result (targetInfo.missCondition) was just rolled for a target, and can be changed
    virtual void OnAfterSpellHitResult(Spell* /*spell*/, Unit* /*target*/, TargetInfo& /*targetInfo*/) { }

    // MergedWorlds eq-dispel-order: a dispel effect is about to pick auras off of a target. Sort dispelList and set inListOrder to remove them front to back instead of at random
    virtual void OnDispelSelection(Spell* /*spell*/, Unit* /*target*/, DispelChargesList& /*dispelList*/, bool& /*inListOrder*/) { }

    // MergedWorlds: a spell's cast time was just worked out (Spell::prepare, after the first CheckCast), and can be replaced (mod-rowow's RO
    // skills use RO's cast time rules)
    virtual void OnSpellCalcCastTime(Spell* /*spell*/, int32& /*castTime*/) { }

    // MergedWorlds: Spell::CheckRange is about to hold a cast to its minimum range; set ignoreMinRange to skip that (mod-everquest's Ranger's Focus)
    virtual void OnSpellIgnoreMinRange(Spell* /*spell*/, bool& /*ignoreMinRange*/) { }

    // MergedWorlds (MW-DEV 36-X4, research 36 D1729): the spell's rune cost is about to be checked (Spell::CheckRuneCost) or taken (Spell::TakeRunePower);
    // set ignore to make it cost no runes (mod-everquest's Desperate Casting below 20% health).  The runic power the spell gives is still given (a gain, not
    // a cost: Integrator default, MW_RUNE_COST_SKIP_KEEPS_RUNIC_GAIN in Spell.cpp flips it).  Unset: stock
    virtual void OnSpellIgnoreRuneCost(Spell* /*spell*/, bool& /*ignore*/) { }

    // MergedWorlds: Spell::CheckRange's maximum range, after the spell mods; a module may change it (mod-rowow: an RO skill's range with
    // Vulture's Eye or Snake Eye, which the spell's fixed SpellRange can't know)
    virtual void OnSpellMaxRange(Spell* /*spell*/, float& /*maxRange*/) { }

    // MergedWorlds: a spell's power cost was just worked out (Spell::prepare, before the first CheckCast), and can be replaced (mod-cityofheroes's
    // enhancements: Endurance Reduction divides a power's cost)
    virtual void OnSpellCalcPowerCost(Spell* /*spell*/, int32& /*powerCost*/) { }

    // MergedWorlds (T1314): a spell's direct damage was dealt to a target, with armor, crit, block and absorbs in the number; its procs ran.  The target may be dead
    virtual void OnSpellDirectDamageDealt(Spell* /*spell*/, Unit* /*target*/, SpellNonMeleeDamage const& /*damageInfo*/) { }

    // MergedWorlds: a spell's most range was just worked out for a caster, after its spell mods (the cast's range checks and SpellInfo::GetMaxRange with a
    // caster), and can be changed (mod-cityofheroes's Range enhancements and set bonuses)
    virtual void OnSpellModifyRange(WorldObject const* /*caster*/, SpellInfo const* /*spellInfo*/, float& /*range*/) { }

    // MergedWorlds: an area or cone effect's targets were just found (Spell::SelectImplicitAreaTargets and SelectImplicitConeTargets, after the spell scripts'
    // area target handlers and before the spell's most targets are picked), and can be taken out or put in order (mod-cityofheroes: the units a power's
    // TargetRequires doesn't take aren't its targets and don't count toward its most targets, and the nearest go first)
    virtual void OnSpellAreaTargets(Spell* /*spell*/, std::list<WorldObject*>& /*targets*/, SpellEffIndex /*effIndex*/) { }

    virtual void OnBeforeAuraRankForLevel(SpellInfo const* /*spellInfo*/, SpellInfo const* /*latestSpellInfo*/, uint8 /*level*/) { }

    virtual void OnIsAuraExclusiveBySpecificWith(SpellInfo const* /*spellInfo*/, SpellInfo const* /*otherSpellInfo*/, bool& /*isExclusive*/) { }

    /**
     * @brief This hook called after spell dummy effect
     *
     * @param caster Contains information about the WorldObject
     * @param spellID Contains information about the spell id
     * @param effIndex Contains information about the SpellEffIndex
     * @param gameObjTarget Contains information about the GameObject
     */
    virtual void OnDummyEffect(WorldObject* /*caster*/, uint32 /*spellID*/, SpellEffIndex /*effIndex*/, GameObject* /*gameObjTarget*/) { }

    /**
     * @brief This hook called after spell dummy effect
     *
     * @param caster Contains information about the WorldObject
     * @param spellID Contains information about the spell id
     * @param effIndex Contains information about the SpellEffIndex
     * @param creatureTarget Contains information about the Creature
     */
    virtual void OnDummyEffect(WorldObject* /*caster*/, uint32 /*spellID*/, SpellEffIndex /*effIndex*/, Creature* /*creatureTarget*/) { }

    /**
     * @brief This hook called after spell dummy effect
     *
     * @param caster Contains information about the WorldObject
     * @param spellID Contains information about the spell id
     * @param effIndex Contains information about the SpellEffIndex
     * @param itemTarget Contains information about the Item
     */
    virtual void OnDummyEffect(WorldObject* /*caster*/, uint32 /*spellID*/, SpellEffIndex /*effIndex*/, Item* /*itemTarget*/) { }

    virtual void OnSpellCastCancel(Spell* /*spell*/, Unit* /*caster*/, SpellInfo const* /*spellInfo*/, bool /*bySelf*/) { }

    virtual void OnSpellCast(Spell* /*spell*/, Unit* /*caster*/, SpellInfo const* /*spellInfo*/, bool /*skipCheck*/) { }

    virtual void OnSpellPrepare(Spell* /*spell*/, Unit* /*caster*/, SpellInfo const* /*spellInfo*/) { }
};

// Compatibility for old scripts
using SpellSC = AllSpellScript;

#endif
