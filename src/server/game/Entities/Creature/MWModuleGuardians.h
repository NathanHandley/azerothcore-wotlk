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

#ifndef _MW_MODULE_GUARDIANS_H
#define _MW_MODULE_GUARDIANS_H

#include "Define.h"
#include "SharedDefines.h"
#include <functional>

class Guardian;
class Player;
class Unit;
class WorldSession;
struct SummonPropertiesEntry;

// MergedWorlds module guardians (MW-DEV CORE-QUEUE 8k C1; plan E:\MW\mw-dev4\scratch\lane\8kC1-PLAN.md; E:\MW\SHARED.md section 11 "Module
// guardians").  A module guardian is an owned, controllable Guardian that a game module summons with a summon-properties row it registered here.
// The row is the mark: the core knows a module guardian from its m_Properties id from the moment it is created, before SetMinion and the first
// bar send.  Every row must be category ally (1) or wild (0), type pet (1), slot 0, flags & 512, so a module guardian is never in the pet slot,
// never GetPet() or GetGuardianPet(), never blocks or evicts a class pet, and is never saved by the core.  Memory only, rebuilt at each start.
//
// What the core does for one (nothing at all while no row is registered):
//   - PlayerScript::OnPlayerBeforePetCommand is called first from the four pet-command handlers when the unit the client named is a module
//     guardian the sender owns (IsOwnedBy); the core never fans a command out to module guardians when a module answers it;
//   - owner death keeps one whose row has MW_MODULE_GUARDIAN_KEEP_ON_OWNER_DEATH (Unit::RemoveAllControlled, beside the Lightwell rule);
//   - the class switch keeps one whose row has MW_MODULE_GUARDIAN_KEEP_THROUGH_SWITCH (the switch judge); any other ends, as before;
//   - one whose row has MW_MODULE_GUARDIAN_NO_OWNER_COMBAT never brings its owner into combat through Unit::AtTargetAttacked (either direction;
//     its own combat, threat and PET_IN_COMBAT as stock); while a charmer holds it, stock rules apply (8k C1c);
//   - a talent spec swap keeps every module guardian (Unit::RemoveAllControlled(false, true) from Player::ActivateSpec);
//   - logout and every map change remove them all (stock).

enum MWModuleGuardianFlags : uint32
{
    MW_MODULE_GUARDIAN_KEEP_ON_OWNER_DEATH  = 0x1, // Unit::RemoveAllControlled(onDeath) skips it
    MW_MODULE_GUARDIAN_KEEP_THROUGH_SWITCH  = 0x2, // the class switch judge keeps it
    MW_MODULE_GUARDIAN_LISTED               = 0x4, // 8k C2 (24-P3c): listed in 0x568 SMSG_MW_CLASS_PETS as kind 2 (never held, never focused)
    MW_MODULE_GUARDIAN_NO_OWNER_COMBAT      = 0x8, // Unit::AtTargetAttacked never engages its owner (8k C1c)
    MW_MODULE_GUARDIAN_ALL_FLAGS            = 0xF
};

// PlayerScript::OnPlayerBeforePetCommand's flag for the two sites whose packet carries none.  The packets' own ActiveStates are 0x00, 0x01,
// 0x06, 0x07, 0x81 and 0xC1, and HandlePetAction offers the hook only ACT_COMMAND, ACT_REACTION, ACT_ENABLED, ACT_DISABLED and ACT_PASSIVE,
// so these never meet one
enum MWPetCommandFlag : uint8
{
    // The core passes these only from their own sites, never from CMSG_PET_ACTION (whose other bytes go to stock)
    MW_PET_COMMAND_STOP_ATTACK  = 0x10, // CMSG_PET_STOP_ATTACK; actionOrSpell 0, target empty
    MW_PET_COMMAND_AUTOCAST_ON  = 0x11, // CMSG_PET_SPELL_AUTOCAST, actionOrSpell = the spell; target empty
    MW_PET_COMMAND_AUTOCAST_OFF = 0x12,
};

constexpr uint8 MW_MODULE_GUARDIAN_NO_WORLD = 255;          // GetWorld of a unit that is not a module guardian (0 is Azeroth)
constexpr uint8 MW_MODULE_GUARDIAN_TEST_WORLD = 254;        // the rig-only test consumer's world (.mwpet guardian, MW.ModuleGuardian.TestConsumer)

// WorldSession's pet-command stash (WorldSession::GetMWPetCommandCast) while the hook runs: not in the hook, in it from CMSG_PET_ACTION (no cast
// count), else CMSG_PET_CAST_SPELL's cast count (0-255)
constexpr int16 MW_PET_COMMAND_CAST_NONE = -2;
constexpr int16 MW_PET_COMMAND_CAST_ACTION = -1;

namespace MWModuleGuardians
{
    // From a module's WorldScript::OnAfterConfigLoad(reload = false), on the world thread before Freeze.  world is the module's world (not 255);
    // flags are MWModuleGuardianFlags.  A second call for one id, a call after Freeze or a call on a config reload is ignored, never fatal: DEBUG
    // when it repeats the registered (id, world, flags), ERROR when it differs from it or names an id that was never registered
    void Register(uint32 summonPropertiesId, uint8 world, uint32 flags);
    // The rig-only test consumer's code-only rows (never in a DBC or a database): the same rules as Register, and the row check of Freeze made
    // here on the struct, which must outlive the server.  For the rig consumer only (cs_mwpet.cpp, behind MW.ModuleGuardian.TestConsumer); never
    // from module code
    void RegisterTestEntry(SummonPropertiesEntry const* entry, uint8 world, uint32 flags);
    // World::SetInitialWorldSettings, beside BuildClassOwnership, after the summon-properties store (the DBC and summonproperties_dbc) is loaded:
    // each registered id must be in the store and be category ally or wild, type pet, slot 0, flags & 512; a row that fails is dropped with an
    // ERROR naming it.  Read without a lock from any thread after
    void Freeze();

    // A summon (IsSummon) whose m_Properties is the registered, checked row itself (the store's entry or the test row; the same id on another
    // struct does not count).  False for everything until Freeze
    bool IsModuleGuardian(Unit const* unit);
    // True when member is a module guardian and holder is not: the stock same-entry fan-outs (HandlePetAction, HandlePetSpellAutocastOpcode,
    // HandlePetSetAction) skip it, so a stock holder's command never reaches a module guardian
    bool IsOutOfStockFanOut(Unit const* member, Unit const* holder);
    // The hook gate: a module guardian whose owner is owner, charmed by no one, in the world
    bool IsOwnedBy(Unit const* unit, Player const* owner);
    // The registering module's world, MW_MODULE_GUARDIAN_NO_WORLD when unit is not a module guardian
    uint8 GetWorld(Unit const* unit);
    // The row's MWModuleGuardianFlags, 0 when unit is not a module guardian
    uint32 GetFlags(Unit const* unit);
    // Unit::AtTargetAttacked's gate (8k C1c): unit is a module guardian whose row has MW_MODULE_GUARDIAN_NO_OWNER_COMBAT, with an owner and
    // no charmer (so GetCharmerOrOwner() is its owner).  Hot path: a non-summon returns at once; else one lock-free lookup in the frozen
    // registry (a small std::map, no lock, no map or ObjectAccessor lookup)
    bool KeepsOwnerOutOfCombat(Unit const* unit);
    // Every module guardian of world in owner's controlled units, alive or dead, in the world, charmed by no one and not already unsummoned
    // (marked for despawn).  The set is copied first, so fn may unsummon
    void ForEachOwned(Player* owner, uint8 world, std::function<void(Guardian*)> const& fn);
    // 24-P3c (G, 8k C2): every module guardian owner owns (IsOwnedBy), alive or dead, not despawning, whose row has MW_MODULE_GUARDIAN_LISTED,
    // of any world, the living first, then in guid order (0x568's kind 2 entries).  The set is copied first, so fn may unsummon
    void ForEachListed(Player* owner, std::function<void(Guardian*)> const& fn);
    // Moves the pet frame and bar to guardian: a module guardian owned by owner (IsOwnedBy), alive, not already unsummoned; no owner charm; frame empty
    // or held by a module guardian of the same world.  Never takes the frame from a class pet, a charm or another world's guardian.  True when
    // guardian holds the frame after the call; the bar (Player::CharmSpellInitialize) is sent then, also when it held the frame already
    bool TakeFrame(Player* owner, Guardian* guardian);
    // True while the hook runs for CMSG_PET_CAST_SPELL (a pet spell with AttributesEx4 0x20, the one that can bring a ground destination)
    bool IsPetCastInFlight(Player const* owner);
    // Ends a pet spell the hook handled without a real cast.  From CMSG_PET_ACTION: a failure sends SMSG_PET_CAST_FAILED and clears the
    // button's cooldown (the client started it); SPELL_CAST_OK sends nothing (the client's cooldown runs).  From CMSG_PET_CAST_SPELL: a failure
    // sends SMSG_PET_CAST_FAILED with the packet's cast count and clears the cooldown; SPELL_CAST_OK sends SPELL_FAILED_DONT_REPORT with the cast
    // count and clears the cooldown, so the client's pending cast ends (proof P6).  Outside those two sites' hook call (the stop-attack and
    // autocast sites included): nothing is sent, an ERROR is logged.  Validate the spell id first: an unknown one only clears the cooldown
    void EndPetCast(Player* owner, Unit* pet, uint32 spellId, SpellCastResult result);

    // The pet-command sites' stash guard: sets the session's stash for the hook call and puts back what was there when it goes
    class PetCommandScope
    {
    public:
        PetCommandScope(WorldSession* session, int16 cast);
        ~PetCommandScope();
        PetCommandScope(PetCommandScope const&) = delete;
        PetCommandScope& operator=(PetCommandScope const&) = delete;

    private:
        WorldSession* _session;
        int16 _previous;
    };
}

#endif
