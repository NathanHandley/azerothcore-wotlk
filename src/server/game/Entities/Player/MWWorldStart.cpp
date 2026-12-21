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
#include "MWCharEnum.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RaceMgr.h"
#include "StringFormat.h"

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

    // Step 4's walk (18.19 review S3b): the first playercreateinfo start in world, by race then class; the races of race's team first (a Horde
    // character never lands at the Human start), then any race (a world whose starts are all the other team's, or the race not known: 0)
    bool TakeFirstStart(uint8 world, uint8 race, WorldLocation& loc)
    {
        TeamId const team = race ? RaceTeam(race) : TEAM_NEUTRAL;
        for (bool const sameTeamOnly : { true, false })
        {
            if (sameTeamOnly && team == TEAM_NEUTRAL)
                continue;
            for (uint32 startRace = 1; startRace < sRaceMgr->GetMaxRaces(); ++startRace)
            {
                if (sameTeamOnly && RaceTeam(startRace) != team)
                    continue;
                for (uint32 playerClass = 1; playerClass < MAX_CLASSES; ++playerClass)
                    if (TakePlayerInfoStart(world, sObjectMgr->GetPlayerInfo(startRace, playerClass), loc))
                        return true;
            }
        }
        return false;
    }

    // O-309 (Nathan: "Do not refuse and align to what would be the default location"; Integrator T1046/T1047): the Azeroth/Norrath place's default
    // start, asked by ResolveLoginStart only when Resolve of Azeroth answers nothing.  Every character-creation start (playercreateinfo) in this
    // data is a Norrath map, so the default is the Norrath race start: the race and class start, then any class of the race, then the races of the
    // character's team, then any race.  Static data only, as Resolve
    bool TakeDefaultStart(MWWorldStartHints const& hints, WorldLocation& loc)
    {
        uint8 const world = MW_WORLD_NORRATH;
        if (hints.race)
        {
            if (TakePlayerInfoStart(world, sObjectMgr->GetPlayerInfo(hints.race, hints.playerClass), loc))
                return true;
            for (uint32 playerClass = 1; playerClass < MAX_CLASSES; ++playerClass)
                if (TakePlayerInfoStart(world, sObjectMgr->GetPlayerInfo(hints.race, playerClass), loc))
                    return true;
        }
        return TakeFirstStart(world, hints.race, loc);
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

void MWWorldStart::FoldClosedPlane(WorldLocation& loc, bool astralAccess)
{
    if (MapWorlds::IsAstralMap(loc.GetMapId())
        && (!MapWorlds::IsPlaneOpen(MapWorlds::GetWorldOfMap(loc.GetMapId()), MAP_PLANE_ASTRAL) || !astralAccess))
        loc.WorldRelocate(MapWorlds::GetDataMapId(loc.GetMapId()), loc.GetPositionX(), loc.GetPositionY(), loc.GetPositionZ(), loc.GetOrientation());
}

bool MWWorldStart::ResolveStoredSpot(MWWorldPositionRow const& row, bool astralAccess, WorldLocation& loc, char const*& source, std::string& turnedAway)
{
    // 2: a plane that is not open (A1/A7) folds to the data (physical) map, same coordinates.  Folded first, so a closed plane's map id is
    // never judged by item 1
    uint32 trueMapId = uint32(row.mapId) + uint32(row.plane) * MAP_ASTRAL_ID_OFFSET;
    // MW-DEV A1b (plan A1b item 7): or one this character has no astral access to (HasAstralAccess; at the login, the flags it read)
    if (row.plane != MAP_PLANE_PHYSICAL && (!MapWorlds::IsPlaneOpen(row.world, row.plane) || !astralAccess))
        trueMapId = row.mapId;
    WorldLocation spot;
    spot.WorldRelocate(trueMapId, row.x, row.y, row.z, row.o);
    MapEntry const* rowEntry = sMapStore.LookupEntry(trueMapId);
    // 1: a known map of the row's world (Azeroth's and Norrath's rows are one place: the row's own world is the test)
    if (!rowEntry || MapWorlds::GetWorldOfMap(trueMapId) != row.world)
    {
        turnedAway = Acore::StringFormat("row map {} is not a map of world {}", trueMapId, uint32(row.world));
        return false;
    }
    // 3: valid coordinates
    if (!MapMgr::IsValidMapCoord(spot))
    {
        turnedAway = Acore::StringFormat("row coordinates on map {} are invalid", trueMapId);
        return false;
    }
    // 4: a battleground or arena map (never stored) is turned away; a dungeon or raid map is replaced by its go-back trigger (outside, on the
    // continent), never left to the stock fix-ups (which would open or bind an instance at its entrance)
    if (rowEntry->IsBattlegroundOrArena())
    {
        turnedAway = Acore::StringFormat("row map {} is a battleground or arena", trueMapId);
        return false;
    }
    if (rowEntry->Instanceable())
    {
        AreaTriggerTeleport const* at = sObjectMgr->GetGoBackTrigger(trueMapId);
        WorldLocation outside;
        if (at)     // MW-DEV A1b: the trigger's (physical) map on the row's plane
            outside.WorldRelocate(MapWorlds::GetMapOfPlane(at->target_mapId, MapWorlds::GetPlaneOfMap(trueMapId)), at->target_X, at->target_Y, at->target_Z,
                at->target_Orientation);
        if (!at || !IsValidStart(row.world, outside))
        {
            turnedAway = Acore::StringFormat("row map {} is instanced and has no go-back trigger in world {}", trueMapId, uint32(row.world));
            return false;
        }
        loc = outside;
        source = "go-back trigger";
        return true;
    }

    loc = spot;
    source = "row";
    return true;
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
    if (TakeFirstStart(world, hints.race, loc))
    {
        if (source)
            *source = MW_WORLD_START_FIRST;
        return true;
    }

    // 5. None: reason 7
    return false;
}

bool MWWorldStart::ResolveLoginStart(ObjectGuid guid, uint8 world, MWWorldStartHints const& loginHints, WorldLocation& loc, uint8& placeWorld, uint8& source)
{
    source = MW_WORLD_START_NONE;

    // T903 review S3: a homebind on an astral twin whose plane is not open folds to the physical map, same coordinates, as the stored row's step 2
    // (ResolveStoredSpot).  Defensive: no bind lands on a twin until A1b.  By the open plane alone (true): both callers' homebinds are data ids, and
    // the offline one knows no access
    MWWorldStartHints hints = loginHints;
    if (hints.hasHomebind)
        FoldClosedPlane(hints.homebind, true);

    // Lead ruling on 18.19 review N1 (O-291): Azeroth and Norrath are one place, so a homebind on a map of either is a valid start of it
    if (MWCharEnum::SharesPlace(world) && hints.hasHomebind)
    {
        uint8 const homebindWorld = MapWorlds::GetWorldOfMap(hints.homebind.GetMapId());
        if (MWCharEnum::SharesPlace(homebindWorld) && IsValidStart(homebindWorld, hints.homebind))
        {
            loc = hints.homebind;
            placeWorld = homebindWorld;
            source = MW_WORLD_START_HOMEBIND;
            return true;
        }
    }

    // Azeroth's and Norrath's one place otherwise starts at Azeroth's start (O-291, no EverQuest start hook needed).  The sub is 0: Primal Earth's
    // side needs the class set, which loads after the map pick (the seated hook can correct the spot)
    uint8 const startWorld = MWCharEnum::SharesPlace(world) ? MWCharEnum::SHARED_PLACE_WORLDS[0] : world;
    if (Resolve(guid, startWorld, 0, loc, hints, &source))
    {
        placeWorld = startWorld;
        return true;
    }

    // O-309: the one place is never refused while it has a start: its default start, the Norrath race start (a Ragnarok or City of Heroes body
    // bound in its own world, with no 0/5 row, reached here and was refused 7).  T1047: the Azeroth/Norrath place only; every other world keeps
    // Resolve's steps and reason 7
    if (MWCharEnum::SharesPlace(world) && TakeDefaultStart(hints, loc))
    {
        placeWorld = MW_WORLD_NORRATH;
        source = MW_WORLD_START_DEFAULT;
        return true;
    }

    return false;
}

MWWorldStartHints MWWorldStart::OfflineLoginHints(ObjectGuid guid, bool hasRow, WorldLocation const& row, uint8 expansion)
{
    MWWorldStartHints hints;
    if (CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(guid))
    {
        hints.race = entry->Race;
        hints.playerClass = entry->Class;
    }

    // As Player::_LoadHomeBind (PlayerStorage.cpp), which the login runs before its override: the row when valid (the same test), else the race
    // and class start.  Round 19 (T903 x A1b): _LoadHomeBind folds the stored map to its data id BEFORE the test (a homebind is a data id), so
    // this does too, or a legacy twin row would be refused here and accepted at the login
    uint32 const rowMapId = MapWorlds::GetDataMapId(row.GetMapId());
    if (hasRow && IsAcceptedHomebind(rowMapId, row.GetPositionX(), row.GetPositionY(), row.GetPositionZ(), expansion))
    {
        hints.hasHomebind = true;
        hints.homebind.WorldRelocate(rowMapId, row.GetPositionX(), row.GetPositionY(), row.GetPositionZ(), row.GetOrientation());
    }
    else if (PlayerInfo const* info = sObjectMgr->GetPlayerInfo(hints.race, hints.playerClass))
    {
        hints.hasHomebind = true;
        hints.homebind.WorldRelocate(info->mapId, info->positionX, info->positionY, info->positionZ, 0.0f);
    }
    return hints;
}

bool MWWorldStart::IsAcceptedHomebind(uint32 mapId, float x, float y, float z, uint8 expansion)
{
    MapEntry const* bindMapEntry = sMapStore.LookupEntry(mapId);
    return bindMapEntry && MapMgr::IsValidMapCoord(mapId, x, y, z) && !bindMapEntry->Instanceable() && expansion >= bindMapEntry->Expansion();
}

char const* MWWorldStart::GetSourceName(uint8 source)
{
    switch (source)
    {
        case MW_WORLD_START_HANDLER:    return "handler";
        case MW_WORLD_START_HOMEBIND:   return "homebind";
        case MW_WORLD_START_RACE:       return "race";
        case MW_WORLD_START_FIRST:      return "first";
        case MW_WORLD_START_DEFAULT:    return "default start (O-309)";
        default:                        return "none";
    }
}
