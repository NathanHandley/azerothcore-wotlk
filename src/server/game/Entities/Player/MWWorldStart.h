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
// start (5).  The world thread (LoadFromDB, the session's handlers)

enum MWWorldStartSource : uint8
{
    MW_WORLD_START_NONE         = 0,    // No start: reason 7
    MW_WORLD_START_HANDLER      = 1,    // The world handler's answer
    MW_WORLD_START_HOMEBIND     = 2,    // The character's homebind
    MW_WORLD_START_RACE         = 3,    // The race and class start (playercreateinfo)
    MW_WORLD_START_FIRST        = 4     // The world's first playercreateinfo start
};

// What a caller already knows about the character.  LoadFromDB has all of it (the homebind is loaded before the override); a caller with a guid
// alone uses the plain Resolve, which takes race and class from the character cache and has no homebind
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
    // The same with no homebind, race and class from the character cache
    AC_GAME_API bool Resolve(ObjectGuid guid, uint8 world, uint8 sub, WorldLocation& loc);

    // Whether loc is a valid start in world: a known, non-instanced map of the world and valid coordinates.  Any thread
    AC_GAME_API bool IsValidStart(uint8 world, WorldLocation const& loc);

    // "handler", "homebind", "race", "first", "none": for the login's log line
    AC_GAME_API char const* GetSourceName(uint8 source);
}

#endif
