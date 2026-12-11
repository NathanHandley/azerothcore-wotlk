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

// MW-DEV 18.19b1: the world start (MWWorldStart.h has the order)

#include "MWWorldStart.h"
#include "CharacterCache.h"
#include "DBCStores.h"
#include "Log.h"
#include "MWClasses.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RaceMgr.h"

namespace
{
    bool TakePlayerInfoStart(uint8 world, PlayerInfo const* info, WorldLocation& loc)
    {
        if (!info)
            return false;

        WorldLocation start(info->mapId, info->positionX, info->positionY, info->positionZ, info->orientation);
        if (!MWWorldStart::IsValidStart(world, start))
            return false;

        loc = start;
        return true;
    }

    // A race's team from ChrRaces (1 Horde, 7 Alliance), without Player::TeamIdForRace's error log for an id the DBC lacks: step 4 walks every id
    TeamId RaceTeam(uint32 race)
    {
        if (ChrRacesEntry const* entry = sChrRacesStore.LookupEntry(race))
            return entry->TeamID == 1 ? TEAM_HORDE : entry->TeamID == 7 ? TEAM_ALLIANCE : TEAM_NEUTRAL;
        return TEAM_NEUTRAL;
    }
}

bool MWWorldStart::IsValidStart(uint8 world, WorldLocation const& loc)
{
    MapEntry const* mapEntry = sMapStore.LookupEntry(loc.GetMapId());
    if (!mapEntry || mapEntry->Instanceable())
        return false;

    if (MapWorlds::GetWorldOfMap(loc.GetMapId()) != world)
        return false;

    return MapMgr::IsValidMapCoord(loc);
}

bool MWWorldStart::Resolve(ObjectGuid guid, uint8 world, uint8 sub, WorldLocation& loc, MWWorldStartHints const& hints, uint8* source)
{
    if (source)
        *source = MW_WORLD_START_NONE;

    if (world >= MAX_MAP_WORLDS)
        return false;

    // 1. The world handler, from the guid and static data only
    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
    {
        WorldLocation answer;
        if (handler->GetWorldStartPosition(guid, sub, answer))
        {
            if (IsValidStart(world, answer))
            {
                loc = answer;
                if (source)
                    *source = MW_WORLD_START_HANDLER;
                return true;
            }

            LOG_INFO("server.mwclass", "world start: character {} world {} sub {}: the {} handler's start (map {} {:.1f} {:.1f} {:.1f}) is not a "
                "valid place of the world; the core's starts are next", guid.GetCounter(), uint32(world), uint32(sub), handler->GetName(),
                answer.GetMapId(), answer.GetPositionX(), answer.GetPositionY(), answer.GetPositionZ());
        }
    }

    // 2. The homebind, when it lies in the world
    if (hints.hasHomebind && IsValidStart(world, hints.homebind))
    {
        loc = hints.homebind;
        if (source)
            *source = MW_WORLD_START_HOMEBIND;
        return true;
    }

    // 3. The race and class start (S9: Azeroth's when the homebind lies in another world)
    if (hints.race && TakePlayerInfoStart(world, sObjectMgr->GetPlayerInfo(hints.race, hints.playerClass), loc))
    {
        if (source)
            *source = MW_WORLD_START_RACE;
        return true;
    }

    // 4. The world's first start point: the first playercreateinfo start on its maps, by race then class.  18.19 review S3b: first among the races
    // of the character's own team (a Horde character never lands at the Human start), then any race (a world whose starts are all the other team's,
    // or the race not known)
    TeamId const team = hints.race ? RaceTeam(hints.race) : TEAM_NEUTRAL;
    for (bool const sameTeamOnly : { true, false })
    {
        if (sameTeamOnly && team == TEAM_NEUTRAL)
            continue;
        for (uint32 race = 1; race < sRaceMgr->GetMaxRaces(); ++race)
        {
            if (sameTeamOnly && RaceTeam(race) != team)
                continue;
            for (uint32 playerClass = 1; playerClass < MAX_CLASSES; ++playerClass)
            {
                if (TakePlayerInfoStart(world, sObjectMgr->GetPlayerInfo(race, playerClass), loc))
                {
                    if (source)
                        *source = MW_WORLD_START_FIRST;
                    return true;
                }
            }
        }
    }

    // 5. None: reason 7
    return false;
}

bool MWWorldStart::Resolve(ObjectGuid guid, uint8 world, uint8 sub, WorldLocation& loc)
{
    MWWorldStartHints hints;
    if (CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid))
    {
        hints.race = entry->Race;
        hints.playerClass = entry->Class;
    }

    return Resolve(guid, world, sub, loc, hints);
}

char const* MWWorldStart::GetSourceName(uint8 source)
{
    switch (source)
    {
        case MW_WORLD_START_HANDLER:    return "handler";
        case MW_WORLD_START_HOMEBIND:   return "homebind";
        case MW_WORLD_START_RACE:       return "race";
        case MW_WORLD_START_FIRST:      return "first";
        default:                        return "none";
    }
}
