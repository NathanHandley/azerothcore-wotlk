/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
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

#ifndef MW_CHARM_SPELLS_H
#define MW_CHARM_SPELLS_H

// MergedWorlds (MW-DEV CORE-QUEUE 8m-A; O-190, O-246, O-247; PLAN-8M Rev 1): a charmed creature keeps the abilities it has when not charmed.
//
// While a player charms or possesses a creature (not a Pet: a real pet has its own spell book; not a vehicle or a convert), its CharmInfo holds
// a list of the spells it may cast, built once in Unit::SetCharmedBy and cleared in Unit::RemoveCharmedBy.  The chain:
//   1. authored: the creature's m_spells, in their slots, Source Authored.  They keep stock's path byte for byte (Rev 1 M1): the bar fill,
//      the pet spell section, the charmed-only area gate, the cooldown floor and the list-driven autocast skip every Authored entry
//   2. a module (AllCreatureScript::OnCreatureBuildCharmSpells): a world module answers for its own creatures only; true means "mine: skip the
//      core default".  Contract (SHARED): no DB, no blocking, no map change, read-only on the creature except the list; it adds only spells the
//      creature casts when not charmed, and never removes an authored entry (the core keeps them whatever the module does to the list)
//   3. the core default: 8m-B's SmartAI reader (round 42).  In 8m-A it adds nothing
// Steps 2 and 3 are skipped when the creature's AI authors its charm (CreatureAI::IsCharmAuthored: a SMART_EVENT_CHARMED script) or the
// charmed creature's world has MW.World.<N>.CharmOwnAbilities = 0.
//
// What a listed (non-authored) entry gets:
//   - Creature::HasSpell is true for it while charmed (pet action, pet cast, set action: the loadout)
//   - the charm bar's free pet spell slots (3-6, 4 buttons in all) or the possess bar's free slots (0-9), in list order
//   - the pet spell section of SMSG_PET_SPELLS (charm and possess): the client's pet spellbook, dragged onto the bar with CMSG_PET_SET_ACTION
//   - autocast through PetAI (Creature::GetPetAutoSpellOnPos), on or off or never by stock's rule (CharmInfo::InitCharmCreateSpells)
//   - a cooldown floor after each cast, the provider's (its own AI's rationing), sent to the charmer
//   - the area gate of the pet action path (area-enemy spells refused) skipped
// A passive listed spell is cast on the creature at build, as stock does for the authored ones, and is not on the bar or in the spell section; as for
// the authored ones nothing removes it at the charm's end, so a provider lists a passive only if the creature has it uncharmed too.
// Under possess the bar's clicks come as CMSG_PET_ACTION (HandleCastSpellOpcode refuses every cast while the player possesses), so the pet path's
// cooldown and floor cover them.

#include "Define.h"
#include <vector>

class Creature;
class Unit;
enum CharmType : uint8;
enum ActiveStates : uint8;

#define MW_CHARM_SPELLS_MAX 32                              // the list's cap (the packet's spell count is a uint8; sizing max 25)

enum MWCharmSpellSource : uint8
{
    MW_CHARM_SPELL_AUTHORED = 0,                            // m_spells: stock's path only
    MW_CHARM_SPELL_MODULE   = 1,                            // a world module's provider
    MW_CHARM_SPELL_DEFAULT  = 2                             // the core default (8m-B)
};

struct MWCharmSpell
{
    uint32 SpellId = 0;
    uint32 CooldownFloorMs = 0;                             // 0: the spell's own recovery only
    MWCharmSpellSource Source = MW_CHARM_SPELL_MODULE;
    int32 ModuleData = 0;                                   // the provider's own index; unused by core
    uint8 State = 0;                                        // core: its ActiveStates (ACT_ENABLED autocasts, ACT_DISABLED, ACT_PASSIVE never)
    bool Passive = false;                                   // core: a passive spell, cast at build, never on the bar or in the spell section

    [[nodiscard]] bool IsListed() const { return Source != MW_CHARM_SPELL_AUTHORED; }
};

typedef std::vector<MWCharmSpell> MWCharmSpellList;

namespace MWCharmSpells
{
    // MW.World.<N>.CharmOwnAbilities (0/1, default 1) for every world id; at startup and at .reload config (the world thread)
    void LoadConfig();
    [[nodiscard]] bool IsEnabledForWorld(uint8 world);

    // Builds the charmed creature's list into its CharmInfo, after InitCharmCreateSpells / InitPossessCreateSpells, and fills the bar.  Only for
    // CHARM_TYPE_CHARM and CHARM_TYPE_POSSESS of a creature that isn't a Pet, by a player
    void Build(Creature* charmed, Unit* charmer, CharmType type);

    // Whether the creature's own AI authors its charm (CreatureAI::IsCharmAuthored).  Its own AI: the one a charm AI replaced (Unit::GetDisabledAI)
    // when one runs, else the current one (at a charm's build, before the swap)
    [[nodiscard]] bool IsCharmAuthored(Creature const* creature);

    // Whether the charmed creature's list holds any listed (non-authored) entry: a provider or the core default answered for this charm
    [[nodiscard]] bool HasListed(Unit const* unit);

    // The listed (non-authored) entry of a charmed, non-Pet creature, else nullptr
    [[nodiscard]] MWCharmSpell const* GetListed(Unit const* unit, uint32 spellId);

    // After a successful cast of a listed entry by the pet paths (stock AddSpellCooldown first): its floor, when longer than the cooldown
    // stock set, sent to the charmer.  Nothing for an authored or unlisted spell
    void ApplyCooldownFloor(Creature* creature, uint32 spellId);
}

#endif
