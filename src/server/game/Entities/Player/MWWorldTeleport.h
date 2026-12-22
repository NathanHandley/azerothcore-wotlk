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

#ifndef _MW_WORLD_TELEPORT_H
#define _MW_WORLD_TELEPORT_H

#include "Define.h"
#include <string>

class Player;
enum SpellCastResult : uint8;

// MW-DEV 18.26 (DIRECTION: "Every world should have a teleport spell in the general (cross-world) category in the spellbook"; PLAN-1826): one
// teleport spell for each world the server runs, granted to every character, that takes it to the place where it last stood in that world.
//
// The table mw_world_teleport (world, side, spell) names the spells; the core's own band is 86800-86899 (E:\MW\SHARED.md): 86800 Azeroth, 86801
// Norrath, 86802 the Rogue Isles.  Midgard's (200000) and Paragon City's (299900) are their modules' spells with their modules' scripts: the core
// only grants them where they are missing.  A row whose spell is not in Spell.dbc, or whose world has no module here, is left out at startup with
// one INFO line: not granted, never an ERROR, so the core, the converter and the modules may land in any order.
//
// Three numberings, one mapping (GetPositionSub): the table's side (MWWorldTeleportSide), the position's sub-key (mw_character_world_position.sub: 0
// Hero, 1 Villain) and City of Heroes' own side byte (which this never reads).
//
// Everything but Load reads data fixed at startup and the player's own state: the player's own thread (its map thread, or the world thread while no
// map updates).  The hooks are in scripts\World\mw_world_teleport.cpp

enum MWWorldTeleportSide : uint8
{
    MW_TELEPORT_SIDE_NONE       = 0,    // A world with one side: everyone
    MW_TELEPORT_SIDE_HERO       = 1,    // Primal Earth: Paragon City
    MW_TELEPORT_SIDE_VILLAIN    = 2,    // Primal Earth: the Rogue Isles
    MAX_MW_TELEPORT_SIDES       = 3
};

struct MWWorldTeleportRow
{
    uint8 world = 0;
    uint8 side = MW_TELEPORT_SIDE_NONE; // MWWorldTeleportSide
    uint32 spell = 0;
};

// Whether the character may use a world at all.  The numbers are the travel byte of 0x560 (75b-TRAVEL): never renumber
enum MWWorldTravelState : uint8
{
    MW_WORLD_TRAVEL_USABLE      = 0,
    MW_WORLD_TRAVEL_NOT_PLAYED  = 1,    // The session leaves the world out (WorldSession::PlaysWorld)
    MW_WORLD_TRAVEL_NOT_SET_UP  = 2     // The character has none there yet (Player::IsIdentitySetUp)
};

namespace MWWorldTeleport
{
    // The band whose spells the core's own script answers for; a row outside it is another module's spell
    constexpr uint32 SPELL_BAND_FIRST = 86800;
    constexpr uint32 SPELL_BAND_LAST = 86899;
    constexpr bool IsCoreSpell(uint32 spellId) { return spellId >= SPELL_BAND_FIRST && spellId <= SPELL_BAND_LAST; }

    // The position sub-key of a side
    constexpr uint8 GetPositionSub(uint8 side) { return uint8(side == MW_TELEPORT_SIDE_VILLAIN ? 1 : 0); }

    // Reads mw_world_teleport and registers its spells as character-wide (no class switch parks them).  Once, at startup, on the world thread: after
    // the spells, the teleport places (game_tele) and the modules' world handlers, before MWClassMgr::BuildClassOwnership (which closes the register)
    void Load();

    // Whether the spell is one of the world teleports in use on this server (the modules' two included).  For the game forms' lists of kept spells and
    // for lists that leave travel out.  Any thread, no lock
    AC_GAME_API bool IsTeleportSpell(uint32 spellId);
    // Its row, nullptr when it is none of them.  Any thread, no lock
    AC_GAME_API MWWorldTeleportRow const* Find(uint32 spellId);

    // Gives the character the teleports it should have and takes away those it should not (by its alignment).  A grant is temporary: never saved, worked
    // out again at each load.  sendPackets false: a load, whose spell list follows
    AC_GAME_API void SyncSpells(Player* player, bool sendPackets);

    // The one answer for every way into a world: CheckTravel's, the modules' travel spells' (200000, 299900; on the way in only, the way out always
    // works) and the spell list's travel byte.  Usable for the world stood in, whatever the rest says.  Memory only
    AC_GAME_API MWWorldTravelState GetTravelState(Player const* player, uint8 world);
    // The player's text for it, empty when usable
    AC_GAME_API std::string GetTravelStateLine(MWWorldTravelState state, uint8 world);

    // Whether the character may travel by the row now, asked at the start and at the end of the cast.  line: the player's text, empty when the result
    // says it.  Memory only, changes nothing and sends nothing (the check may be a dry one)
    AC_GAME_API SpellCastResult CheckTravel(Player const* player, MWWorldTeleportRow const& row, std::string& line);
    // The trip, once the cast went through.  May read the database (MWClassWorldHandler::GetWorldTeleportStart)
    AC_GAME_API void Travel(Player* player, MWWorldTeleportRow const& row);
}

#endif
