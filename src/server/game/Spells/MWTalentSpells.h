/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MW_TALENT_SPELLS_H
#define MW_TALENT_SPELLS_H

#include "Define.h"
#include "SpellAuraDefines.h"

class Player;
class SpellInfo;
class Unit;

// MergedWorlds T1323 (Nathan, 2026-12-22: "I want WoW talents to no longer influence EQ spells/abilities"): what a WoW talent gives doesn't count for an
// EverQuest spell or ability, nor for anything an EverQuest pet does.  That is damage, healing done, cost, threat, pushback, and crit or hit against
// certain targets or for only some schools of magic (Critical Mass), whoever's talent it is: a passive, a buff or debuff a talent sets off, and the
// part a talent adds to a class buff (Improved Faerie Fire).
// What stays: crit, hit, haste, attributes and spell power a talent gives the character itself, the target's own defence (Shadowform's 15% less), and
// what changes the healing a character receives (Vampiric Blood, Mortal Strike; Nathan: "Yes, keep both").  Another world's spells are untouched.
//
// The spells are a fixed table (MWTalentSpells.cpp): SpellInfo::MWTalentSpell for every spell of a talent, SpellInfo::MWTalentEffects for its effects
// whose amount doesn't count.  AuraEffect::GetAmountFor and the aura sums of Unit take it from there
namespace MWTalents
{
    // Marks the SpellInfos, once after they are all loaded
    void MarkSpells();

    // A pet of an EverQuest class, or a creature an EverQuest charm holds
    [[nodiscard]] bool IsEverQuestPet(Unit const* unit);

    // Whether talents don't count for this spell, or for this source with it (no spell: the source's auto-attack)
    [[nodiscard]] bool DontCountFor(SpellInfo const* spellInfo);
    [[nodiscard]] bool DontCountFor(Unit const* source, SpellInfo const* spellInfo);

    // Auras on the target that lower what hits it (a negative amount) are its own defence and always count
    [[nodiscard]] bool IsTargetsDefenceAura(AuraType auraType);

    // Auras whose amount an EverQuest spell's numbers can hold, so that the part a talent added has to be known
    [[nodiscard]] bool IsRaisedPartKept(AuraType auraType);

    // The talents' part of the caster's cost for one school, flat and percent (an EverQuest spell takes them out again)
    [[nodiscard]] int32 GetPowerCostFlat(Unit const* caster, uint32 school);
    [[nodiscard]] int32 GetPowerCostPct(Unit const* caster, uint32 school);

    // While one lives, no spell modifier of a talent changes a spell of this player
    class WithoutSpellMods
    {
    public:
        explicit WithoutSpellMods(Player* player);
        ~WithoutSpellMods();
        WithoutSpellMods(WithoutSpellMods const&) = delete;
        WithoutSpellMods& operator=(WithoutSpellMods const&) = delete;

    private:
        Player* _player;
        bool _before;
    };
}

#endif
