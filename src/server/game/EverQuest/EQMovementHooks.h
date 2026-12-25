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

#ifndef _EQ_MOVEMENT_HOOKS_H
#define _EQ_MOVEMENT_HOOKS_H

#include "Define.h"

class AuraEffect;
class Creature;
class MovementGenerator;
class Pet;
class Player;
class Spell;
class SpellInfo;
class Unit;

// MergedWorlds: lets mod-everquest give creatures on EverQuest maps their EverQuest idle movement (grids and roam boxes), which it keeps the
// data for.  Only consulted for creatures on EverQuest maps (maps with an EQ zone map).
// The spell and pet hooks below aren't movement, but they're the same kind of function pointer the module fills in at load, and a header of
// their own would move every core call site for no change in what they do
namespace EverQuestMovementHooks
{
    // Returns a new idle movement generator for the creature, or nullptr to use the creature's normal one
    typedef MovementGenerator* (*IdleMovementSelectorFunction)(Creature* creature);

    AC_GAME_API extern IdleMovementSelectorFunction IdleMovementSelector;

    // Lets mod-everquest change what a spell costs, for worn focus effects.  Returns the new cost
    typedef int32 (*SpellPowerCostModifierFunction)(Spell const* spell, int32 powerCost);

    AC_GAME_API extern SpellPowerCostModifierFunction SpellPowerCostModifier;

    // Lets mod-everquest save some of a spell's reagents, for worn focus effects.  Asked once for each reagent the spell names, with that reagent's item and
    // the count the spell takes of it.  Returns how many of them to keep (more than the count keeps them all)
    typedef uint32 (*SpellReagentSaverFunction)(Spell const* spell, uint32 itemID, uint32 itemCount);

    AC_GAME_API extern SpellReagentSaverFunction SpellReagentSaver;

    // Lets mod-everquest change a spell's range after spell mods, for worn focus effects.  Returns the new range.  Asked wherever the core applies the
    // range spell mod for a caster (Spell::CheckRange, the channel range, SpellInfo::GetMaxRange)
    typedef float (*SpellRangeModifierFunction)(Unit const* caster, SpellInfo const* spellInfo, float range);

    AC_GAME_API extern SpellRangeModifierFunction SpellRangeModifier;

    // Lets mod-everquest change the threat a spell makes, for worn focus effects.  Returns the new threat
    typedef float (*SpellThreatModifierFunction)(Unit const* caster, SpellInfo const* spellInfo, float threat);

    AC_GAME_API extern SpellThreatModifierFunction SpellThreatModifier;

    // Asked when a pet being loaded has no valid spot beside its owner.  True has the pet come in at the owner.  Unset, or false, leaves the core's
    // own handling (the pet isn't loaded)
    typedef bool (*PetLoadAtOwnerSelectorFunction)(Pet const* pet);

    AC_GAME_API extern PetLoadAtOwnerSelectorFunction PetLoadAtOwnerSelector;

    // Asked as an instant kill effect hits a living target, so that mod-everquest can carry out EverQuest's Destroy (which removes the target instead).  True
    // means the module dealt with the hit and the core does nothing more.  Unset, or false, leaves the core's own instant kill
    typedef bool (*SpellInstaKillHandlerFunction)(Spell* spell, Unit* target);

    AC_GAME_API extern SpellInstaKillHandlerFunction SpellInstaKillHandler;

    // Asked for each heal over time or mana regen (energize, obs mod power) tick before its threat is forwarded.  True means the tick draws
    // no threat (EverQuest's long heals and regen buffs)
    typedef bool (*HealTickThreatlessFunction)(AuraEffect const* auraEffect);

    AC_GAME_API extern HealTickThreatlessFunction HealTickThreatless;

    // The amount an aura effect already on a unit is compared by in the highest only spell group rule.  mod-everquest's haste cap and attack power rules move
    // amounts between auras (a buff that is held back has zero), so it hands back what the buff is worth on its own
    typedef int32 (*ExclusiveAuraAmountFunction)(Unit const* target, AuraEffect const* auraEffect);

    AC_GAME_API extern ExclusiveAuraAmountFunction ExclusiveAuraAmount;

    // The base mana a spell's percent of base mana cost is taken of.  Returns the new base mana
    typedef uint32 (*SpellBaseManaFunction)(Unit const* caster, SpellInfo const* spellInfo, uint32 baseMana);

    AC_GAME_API extern SpellBaseManaFunction SpellBaseMana;

    // MergedWorlds Meta Progression (30-M3b-core, stat 39 CombatSkillCooldownPct, EverQuest only): asked when a player who holds stat 39 starts a
    // spell's cooldown (Player::AddSpellAndCategoryCooldowns, beside stat 46).  True means the spell is an EverQuest combat skill (research 38's
    // combat skills: Bash, Kick, the Monk attacks and the rest), so 39's total joins 46's in the one cooldown factor.  Unset, or false: 39 does
    // nothing (mod-everquest fills it in, an EQ lane chunk: NOTES "module-side needs")
    typedef bool (*MetaCombatSkillSelectorFunction)(Player const* player, SpellInfo const* spellInfo);

    AC_GAME_API extern MetaCombatSkillSelectorFunction MetaCombatSkillSelector;

    // MergedWorlds EverQuest AA (MW-DEV 34-A5 group C, 263 Bandage Wound, DIRECTION D32): asked by Unit::RemoveAurasWithInterruptFlags only when the
    // flags are AURA_INTERRUPT_FLAG_TAKE_DAMAGE alone, once for each aura that damage would remove and once for the channeled spell damage would
    // interrupt, on the unit taking the damage.  True means damage leaves that aura or channel alone (any other interrupt flag still applies).
    // Unset: damage interrupts as it always has.  mod-everquest sets it; a second user has to chain
    typedef bool (*DamageInterruptExemptFunction)(Unit const* unit, SpellInfo const* spellInfo);

    AC_GAME_API extern DamageInterruptExemptFunction DamageInterruptExempt;

    // MergedWorlds EverQuest AA (T1555, 283 Acrobatics): what a fall does to a player, after Safe Fall has shortened it and before the core limits it to
    // the player's full health (Player::HandleFall).  Returns the new damage.  Never asked for a fall out of the world.  Unset: the damage stays as it is
    typedef uint32 (*FallDamageModifierFunction)(Player* player, uint32 damage);

    AC_GAME_API extern FallDamageModifierFunction FallDamageModifier;

    // MergedWorlds EverQuest AA (T1555, 205 Endless Quiver): whether a shot leaves the player's ammo in the bags (Spell::TakeAmmo, on the player's map
    // thread).  Asked only where the core would take one from the ammo slot, never for a thrown weapon.  Unset: the shot takes it, as before
    typedef bool (*AmmoKeptFunction)(Player* player, uint32 ammoItemID);

    AC_GAME_API extern AmmoKeptFunction AmmoKept;
}

#endif
