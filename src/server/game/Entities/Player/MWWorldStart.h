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

#ifndef _MW_WORLD_START_H
#define _MW_WORLD_START_H

#include "Define.h"
#include "ObjectGuid.h"
#include "Position.h"
#include <string>

struct MWWorldPositionRow;

// MW-DEV 18.19b1 (research 18 chunk 18.19, PLAN I9, S9 and "Lane RO's 18.6 Q-T1"): the world start, where a character enters a world it has no
// stored position in (its first entry by identity login), or where an identity login goes when the stored position was turned away.  It works
// BEFORE module per-character data loads and for an offline character: it reads the guid, the hints its caller passes and static data only.
//
// The order, first valid answer wins (valid: a known, non-instanced map of the world asked for, MapWorlds::GetWorldOfMap(map) == world, and
// MapMgr::IsValidMapCoord):
//   1. the world's class handler (MWClassWorldHandler::GetWorldStartPosition);
//   2. the character's homebind, when the caller knows it and it lies in the world (Azeroth's start; another world's when a bind lies there);
//   3. the start of the character's race and class (playercreateinfo), when it lies in the world (S9: Azeroth's fallback when the homebind is
//      on a Norrath map);
//   4. the world's first start point: the first playercreateinfo start, by race then class, that lies in the world; the races of the
//      character's own team first (18.19 review S3b), then any race;
//   5. none: Resolve returns false, which the login and the MSG_MW_LOGIN_IDENTITY answer give as reason 7 (MW_LOGIN_IDENTITY_NO_PLACE; the
//      character list does not ask yet).
// The core keeps no start table of its own for a module world: one with no handler answer and no playercreateinfo start on its maps has no
// start (5).  The world thread (LoadFromDB, the session's handlers), or a player's map thread: every step reads data fixed at startup, or changed
// by the world thread while no map updates (MW-DEV 18.26: the world teleports' cast check, MWWorldTeleport.h)
//
// ResolveLoginStart adds one step for the Azeroth/Norrath place only (O-291), after Resolve of Azeroth answers nothing: the default start
// (O-309, Nathan: "Do not refuse and align to what would be the default location"; Integrator T1046/T1047).  Every playercreateinfo start is a
// Norrath map, so Resolve of Azeroth never answers by steps 3 and 4; a character bound outside the place (a Ragnarok or City of Heroes body)
// with no 0/5 row was refused 7.  The default start is the Norrath race start: the race and class start, then any class of the race, then the
// races of the character's team, then any race, each on a Norrath map.  Other worlds (Midgard, Primal Earth, ...) keep steps 1-5 unchanged

enum MWWorldStartSource : uint8
{
    MW_WORLD_START_NONE         = 0,    // No start: reason 7
    MW_WORLD_START_HANDLER      = 1,    // The world handler's answer
    MW_WORLD_START_HOMEBIND     = 2,    // The character's homebind
    MW_WORLD_START_RACE         = 3,    // The race and class start (playercreateinfo)
    MW_WORLD_START_FIRST        = 4,    // The world's first playercreateinfo start
    MW_WORLD_START_DEFAULT      = 5     // O-309: the Azeroth/Norrath place's default start, the Norrath race start (ResolveLoginStart only)
};

// What a caller already knows about the character.  LoadFromDB has all of it (the homebind is loaded before the override).  A caller with a guid
// alone, for an identity login or its 0x570 answer, builds them with OfflineLoginHints (the homebind the login would load) and asks
// ResolveLoginStart, never Resolve with no homebind (T903: that was reason 7's bug)
struct MWWorldStartHints
{
    bool hasHomebind = false;
    WorldLocation homebind;
    uint8 race = 0;                     // 0: not known (step 3 skipped)
    uint8 playerClass = 0;
};

namespace MWWorldStart
{
    // The world start of world for the character, sub its position sub-key (Primal Earth's side, else 0).  True with loc set; false: none
    // (reason 7).  source, when given, says which step answered (MWWorldStartSource)
    AC_GAME_API bool Resolve(ObjectGuid guid, uint8 world, uint8 sub, WorldLocation& loc, MWWorldStartHints const& hints, uint8* source = nullptr);

    // T903: the start of an identity login with no stored spot (or one turned away), the one rule of the login's override (PlayerLoginIdentity.cpp)
    // and of MSG_MW_LOGIN_IDENTITY's reason 7, so the two never drift.  Azeroth and Norrath are one place (O-291): a homebind on a map of either
    // is its start; otherwise the world start of the world (Azeroth's for the one place, sub 0); for the one place only, then the default start
    // (O-309: the Norrath race start, MW_WORLD_START_DEFAULT) instead of a refusal.  placeWorld: the world the start lies in.
    // T903 review S3: a homebind on an astral twin whose plane is not open folds to its physical map first (as the stored row's step 2)
    AC_GAME_API bool ResolveLoginStart(ObjectGuid guid, uint8 world, MWWorldStartHints const& hints, WorldLocation& loc, uint8& placeWorld, uint8& source);
    // T903: the hints the login has, for a character offline: race and class from the character cache, and the homebind as Player::_LoadHomeBind
    // makes it from the stored row (hasRow; IsAcceptedHomebind), else the race and class start
    AC_GAME_API MWWorldStartHints OfflineLoginHints(ObjectGuid guid, bool hasRow, WorldLocation const& row, uint8 expansion);
    // T903 review S2: whether Player::_LoadHomeBind keeps a character_homebind row: a known map, valid coordinates, not instanced, and a map of
    // the session's expansion.  The one test of _LoadHomeBind and OfflineLoginHints.  Any thread
    AC_GAME_API bool IsAcceptedHomebind(uint32 mapId, float x, float y, float z, uint8 expansion);

    // MW-DEV 18.26: the place a stored last position (mw_character_world_position) leads to, the one rule of the login by world identity and of the
    // world teleports.  Checked in order (PLAN s1815 2.5): a plane that is not open, or not open to the character (astralAccess:
    // Player::HasAstralAccess), folds to the physical map, same coordinates; a known map of the row's world; valid coordinates; a battleground or
    // arena is turned away; a dungeon or raid gives its go-back trigger (outside, on the row's plane).  True with loc set (a true map id: travel to it
    // with TELE_TO_EXACT_MAP) and source "row" or "go-back trigger"; false with turnedAway saying why (for the log), loc not set.  Any thread
    AC_GAME_API bool ResolveStoredSpot(MWWorldPositionRow const& row, bool astralAccess, WorldLocation& loc, char const*& source, std::string& turnedAway);
    // T903 review S3: loc on an astral twin whose plane is not open, or not open to the character (astralAccess), folds to the physical map, same
    // coordinates.  For a homebind, before Resolve (18.26: the login's start and the world teleports).  Any thread
    AC_GAME_API void FoldClosedPlane(WorldLocation& loc, bool astralAccess);

    // Whether loc is a valid start in world: a known, non-instanced map of the world and valid coordinates.  Any thread
    AC_GAME_API bool IsValidStart(uint8 world, WorldLocation const& loc);

    // "handler", "homebind", "race", "first", "default start (O-309)", "none": for the login's log line
    AC_GAME_API char const* GetSourceName(uint8 source);
}

#endif
