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

#include "MapMgr.h"
#include "MWStandby.h"        // MergedWorlds devops
#include "Chat.h"
#include "Creature.h"         // MergedWorlds (MW-DEV A8 review S1)
#include "DatabaseEnv.h"
#include "GameObject.h"       // MergedWorlds (MW-DEV A8 review S1)
#include "GameTime.h"         // MergedWorlds (MW-DEV A8 review S1)
#include "GridDefines.h"
#include "GridTerrainLoader.h"
#include "Group.h"
#include "InstanceSaveMgr.h"
#include "LFGMgr.h"
#include "Language.h"
#include "Log.h"
#include "MapInstanced.h"
#include "MapWorlds.h"      // MergedWorlds (MW-DEV A2b prep, astral)
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "TC9Sidecar.h"
#include "Transport.h"
#include "World.h"
#include "WorldPacket.h"
#include <string>
#include <unordered_set>
#include <vector>

MapMgr::MapMgr()
{
    i_timer[3].SetInterval(sWorld->getIntConfig(CONFIG_INTERVAL_MAPUPDATE));
    mapUpdateStep = 0;
    _nextInstanceId = 0;
}

MapMgr::~MapMgr()
{
}

MapMgr* MapMgr::instance()
{
    static MapMgr instance;
    return &instance;
}

void MapMgr::Initialize()
{
    int num_threads(sWorld->getIntConfig(CONFIG_NUMTHREADS));

    // Start mtmaps if needed
    if (num_threads > 0)
        m_updater.activate(num_threads);
}

void MapMgr::InitializeVisibilityDistanceInfo()
{
    for (MapMapType::iterator iter = i_maps.begin(); iter != i_maps.end(); ++iter)
        (*iter).second->InitVisibilityDistance();
}

Map* MapMgr::CreateBaseMap(uint32 id)
{
    Map* map = FindBaseMap(id);

    if (!map)
    {
        std::lock_guard<std::mutex> guard(Lock);

        map = FindBaseMap(id);
        if (!map) // pussywizard: check again after acquiring mutex
        {
            sMWStandby->NoteMapCreated(id);         // MergedWorlds devops: a standby process creates no map
            // MergedWorlds (MW-DEV A1a, astral; thread rule T4): an astral twin (id >= 10000, an ordinary base map, D449) is created on the world
            // thread only: the worldport ack, a load at startup, a GM or console command (.mwastral load).  Never from a map thread (a
            // MapMgr::GetZoneId/GetAreaId/GetHeight with a twin id there would create it)
            MapEntry const* entry = sMapStore.LookupEntry(id);
            ASSERT(entry);

            if (entry->Instanceable())
                map = new MapInstanced(id);
            else
                map = new Map(id, 0, REGULAR_DIFFICULTY);

            i_maps[id] = map;

            if (!entry->Instanceable())
            {
                map->LoadRespawnTimes();
                map->LoadCorpseData();
            }

            map->OnCreateMap();
        }
    }

    ASSERT(map);
    return map;
}

Map* MapMgr::FindBaseNonInstanceMap(uint32 mapId) const
{
    Map* map = FindBaseMap(mapId);
    if (map && map->Instanceable())
        return nullptr;
    return map;
}

Map* MapMgr::CreateMap(uint32 id, Player* player)
{
    Map* m = CreateBaseMap(id);

    if (m && m->Instanceable())
        m = ((MapInstanced*)m)->CreateInstanceForPlayer(id, player);

    return m;
}

Map* MapMgr::FindMap(uint32 mapid, uint32 instanceId) const
{
    Map* map = FindBaseMap(mapid);
    if (!map)
        return nullptr;

    if (!map->Instanceable())
        return instanceId == 0 ? map : nullptr;

    return ((MapInstanced*)map)->FindInstanceMap(instanceId);
}

Map::EnterState MapMgr::PlayerCannotEnter(uint32 mapid, Player* player, bool loginCheck)
{
    MapEntry const* entry = sMapStore.LookupEntry(mapid);
    if (!entry)
        return Map::CANNOT_ENTER_NO_ENTRY;

    if (!entry->IsDungeon())
        return Map::CAN_ENTER;

    InstanceTemplate const* instance = sObjectMgr->GetInstanceTemplate(mapid);
    if (!instance)
        return Map::CANNOT_ENTER_UNINSTANCED_DUNGEON;

    Difficulty targetDifficulty, requestedDifficulty;
    targetDifficulty = requestedDifficulty = player->GetDifficulty(entry->IsRaid());
    // Get the highest available difficulty if current setting is higher than the instance allows
    MapDifficulty const* mapDiff = GetDownscaledMapDifficultyData(entry->MapID, targetDifficulty);
    if (!mapDiff)
    {
        player->SendTransferAborted(mapid, TRANSFER_ABORT_DIFFICULTY, requestedDifficulty);
        return Map::CANNOT_ENTER_DIFFICULTY_UNAVAILABLE;
    }

    //Bypass checks for GMs
    if (player->IsGameMaster())
        return Map::CAN_ENTER;

    // MergedWorlds gm-summon: and for a player a GM is summoning into a copy of this map
    if (player->GetGMSummonInstanceId(mapid))
        return Map::CAN_ENTER;

    char const* mapName = entry->name[player->GetSession()->GetSessionDbcLocale()];

    if (!sScriptMgr->OnPlayerCanEnterMap(player, entry, instance, mapDiff, loginCheck))
        return Map::CANNOT_ENTER_UNSPECIFIED_REASON;

    Group* group = player->GetGroup();
    if (entry->IsRaid())
    {
        // can only enter in a raid group
        if ((!group || !group->isRaidGroup()) && !sWorld->getBoolConfig(CONFIG_INSTANCE_IGNORE_RAID))
        {
            // probably there must be special opcode, because client has this string constant in GlobalStrings.lua
            /// @todo: this is not a good place to send the message
            player->GetSession()->SendAreaTriggerMessage(LANG_INSTANCE_RAID_GROUP_ONLY, mapName);
            LOG_DEBUG("maps", "MAP: Player '{}' must be in a raid group to enter instance '{}'", player->GetName(), mapName);
            return Map::CANNOT_ENTER_NOT_IN_RAID;
        }
    }

    // xinef: dont allow LFG Group to enter other instance that is selected
    if (group)
        if (group->isLFGGroup())
            if (!sLFGMgr->inLfgDungeonMap(group->GetGUID(), mapid, targetDifficulty))
            {
                player->SendTransferAborted(mapid, TRANSFER_ABORT_MAP_NOT_ALLOWED);
                return Map::CANNOT_ENTER_UNSPECIFIED_REASON;
            }

    if (!player->IsAlive())
    {
        if (player->HasCorpse())
        {
            // let enter in ghost mode in instance that connected to inner instance with corpse
            uint32 corpseMap = player->GetCorpseLocation().GetMapId();
            do
            {
                if (corpseMap == mapid)
                    break;

                InstanceTemplate const* corpseInstance = sObjectMgr->GetInstanceTemplate(corpseMap);
                corpseMap = corpseInstance ? corpseInstance->Parent : 0;
            } while (corpseMap);

            if (!corpseMap)
            {
                WorldPacket data(SMSG_CORPSE_NOT_IN_INSTANCE, 0);
                player->SendDirectMessage(&data);
                LOG_DEBUG("maps", "MAP: Player '{}' does not have a corpse in instance '{}' and cannot enter.", player->GetName(), mapName);
                return Map::CANNOT_ENTER_CORPSE_IN_DIFFERENT_INSTANCE;
            }
            LOG_DEBUG("maps", "MAP: Player '{}' has corpse in instance '{}' and can enter.", player->GetName(), mapName);
        }
        else
        {
            LOG_DEBUG("maps", "Map::PlayerCannotEnter - player '{}' is dead but does not have a corpse!", player->GetName());
            return Map::CANNOT_ENTER_CORPSE_IN_DIFFERENT_INSTANCE;
        }
    }

    // if map exists - check for being full, etc.
    if (!loginCheck) // for login this is done by the calling function
    {
        uint32 destInstId = sInstanceSaveMgr->PlayerGetDestinationInstanceId(player, mapid, targetDifficulty);
        if (destInstId)
            if (Map* boundMap = FindMap(mapid, destInstId))
                if (Map::EnterState denyReason = boundMap->CannotEnter(player, loginCheck))
                    return denyReason;
    }

    // players are only allowed to enter 5 instances per hour
    if (entry->IsNonRaidDungeon() && (!group || !group->isLFGGroup() || !group->IsLfgRandomInstance()))
    {
        uint32 instaceIdToCheck = 0;
        if (InstanceSave* save = sInstanceSaveMgr->PlayerGetInstanceSave(player->GetGUID(), mapid, player->GetDifficulty(entry->IsRaid())))
            instaceIdToCheck = save->GetInstanceId();

        // instaceIdToCheck can be 0 if save not found - means no bind so the instance is new
        if (!player->CheckInstanceCount(instaceIdToCheck))
        {
            player->SendTransferAborted(mapid, TRANSFER_ABORT_TOO_MANY_INSTANCES);
            return Map::CANNOT_ENTER_TOO_MANY_INSTANCES;
        }
    }

    //Other requirements
    return player->Satisfy(sObjectMgr->GetAccessRequirement(mapid, targetDifficulty), mapid, true) ? Map::CAN_ENTER : Map::CANNOT_ENTER_UNSPECIFIED_REASON;
}

void MapMgr::Update(uint32 diff)
{
    for (uint8 i = 0; i < 4; ++i)
        i_timer[i].Update(diff);

    // pussywizard: lfg compatibles update, schedule before maps so it is processed from the very beginning
    //if (mapUpdateStep == 0)
    {
        if (m_updater.activated())
        {
            m_updater.schedule_lfg_update(diff);
        }
        else
        {
            sLFGMgr->Update(diff, 1);
        }
    }

    MapMapType::iterator iter = i_maps.begin();
    for (; iter != i_maps.end(); ++iter)
    {
        bool full = mapUpdateStep < 3 && ((mapUpdateStep == 0 && !iter->second->IsBattlegroundOrArena() && !iter->second->IsDungeon()) || (mapUpdateStep == 1 && iter->second->IsBattlegroundOrArena()) || (mapUpdateStep == 2 && iter->second->IsDungeon()));
        if (m_updater.activated())
            m_updater.schedule_update(*iter->second, uint32(full ? i_timer[mapUpdateStep].GetCurrent() : 0), diff);
        else
            iter->second->Update(uint32(full ? i_timer[mapUpdateStep].GetCurrent() : 0), diff);
    }

    if (m_updater.activated())
        m_updater.wait();

    // MergedWorlds (MW-DEV A2b prep, astral): the corpses a ghost resurrected on the other plane left there (Player::SpawnCorpseBones), turned
    // to bones on their own Map here: the world thread, every map update finished.  Nothing queued (every physical-only tick): one locked check
    MapWorlds::ReleaseOtherPlaneCorpses();

    // MergedWorlds (MW-DEV A8, astral): a closed plane's empty twin Maps unload here, after the corpse drain above (a corpse queued for a twin is
    // turned to bones on it first) and before DelayedUpdate below walks i_maps.  No plane closed since the last sweep: one relaxed load
    UnloadClosedAstralTwins();

    if (mapUpdateStep < 3)
    {
        for (iter = i_maps.begin(); iter != i_maps.end(); ++iter)
        {
            bool full = ((mapUpdateStep == 0 && !iter->second->IsBattlegroundOrArena() && !iter->second->IsDungeon()) || (mapUpdateStep == 1 && iter->second->IsBattlegroundOrArena()) || (mapUpdateStep == 2 && iter->second->IsDungeon()));
            if (full)
                iter->second->DelayedUpdate(uint32(i_timer[mapUpdateStep].GetCurrent()));
        }

        i_timer[mapUpdateStep].SetCurrent(0);
        ++mapUpdateStep;
    }

    if (mapUpdateStep == 3 && i_timer[3].Passed())
    {
        mapUpdateStep = 0;
        i_timer[3].SetCurrent(0);
    }
}

void MapMgr::DoDelayedMovesAndRemoves()
{
}

namespace
{
    // MW-DEV A8: the twins whose "kept" line was logged while their world stays marked (one line per twin and close, not one per update)
    std::unordered_set<uint32> AstralTwinsKeptLogged;
}

// MergedWorlds (MW-DEV A8, astral).  The world thread, every map update finished (MapUpdater::wait above): no map thread runs, so a twin Map is
// unloaded (UnloadAll, erase, delete) without racing its own update.  Like MapInstanced::DestroyInstance, but erased from i_maps before the
// delete (stock deletes with the map still in its container), and with no OnDestroyInstance and no RemoveAllPlayers (a continent, and nobody
// is on it).  Only a continent twin
// (an ordinary base map; an instanced twin's instances unload by the stock timer in MapInstanced::Update, its MapInstanced parent holds no
// spawns and stays, as every stock instanced base map does).  Kept while a character is on it, leaving it (a far teleport keeps its map
// reference until the worldport ack, HavePlayers) or on its way to it (PlayersOnAstralMaps); its world then stays marked and it is tried again
// next update.  What the unload drops is what a grid unload drops (Map::UnloadAll), except respawn times: stock writes a creature's row at death
// only for an elite, a world boss or a dungeon (at corpse removal otherwise) and a continent gameobject's never (its grid-unload save is
// commented out, GridObjectLoader.cpp), so the sweep saves every pending one first (review S1).  Respawn and corpse rows come back when the
// twin is made again (CreateBaseMap: LoadRespawnTimes, LoadCorpseData)
void MapMgr::UnloadClosedAstralTwins()
{
    uint16 const pending = MapWorlds::GetAstralUnloadPending();
    if (!pending)
    {
        if (!AstralTwinsKeptLogged.empty())
            AstralTwinsKeptLogged.clear();
        return;
    }
    // A kept twin whose world is no longer marked (re-opened) logs again at its world's next close
    for (auto itr = AstralTwinsKeptLogged.begin(); itr != AstralTwinsKeptLogged.end();)
    {
        uint8 const world = MapWorlds::GetWorldOfMap(*itr);
        if (world < MAX_MAP_WORLDS && (pending & (1u << world)))
            ++itr;
        else
            itr = AstralTwinsKeptLogged.erase(itr);
    }

    // The twins first (ids), then each unloaded by its own find: nothing below inserts into or erases from i_maps while it is walked
    std::vector<uint32> twins;
    for (auto const& [mapId, map] : i_maps)
    {
        if (!MapWorlds::IsAstralMap(mapId) || map->Instanceable())
            continue;
        uint8 const world = MapWorlds::GetWorldOfMap(mapId);
        if (world < MAX_MAP_WORLDS && (pending & (1u << world)) && !MapWorlds::IsPlaneOpen(world, MAP_PLANE_ASTRAL))
            twins.push_back(mapId);
    }

    uint16 keptWorlds = 0;
    for (uint32 mapId : twins)
    {
        Map* twin = FindBaseNonInstanceMap(mapId);
        if (!twin)
            continue;
        uint8 const world = MapWorlds::GetWorldOfMap(mapId);
        bool const onMap = twin->HavePlayers();
        if (onMap || MapWorlds::AnyPlayerOnAstralMaps(world, mapId))
        {
            keptWorlds |= uint16(1u << world);
            // Review N1: the names are built only for the one "kept" line per twin and close; each later update pays the early-exit scan
            if (AstralTwinsKeptLogged.insert(mapId).second)
            {
                std::string who = onMap ? std::string("a character still in the map's player list") : MapWorlds::PlayersOnAstralMaps(world, mapId);
                LOG_INFO("server.mwastral", "Astral twin map {} kept loaded: world {}'s astral plane is closed but someone is on it or on the way ({}); tried "
                    "again each map update", mapId, world, who);
            }
            continue;
        }

        AstralTwinsKeptLogged.erase(mapId);

        // Review S1: persist every pending respawn while the twin and its objects are still in the world (SaveRespawnTime needs GetMap()).  Stock
        // writes a creature's row at death only for an elite, a world boss or a dungeon (corpse removal otherwise), and a continent gameobject's
        // row never (only its grid-unload save would, and that is commented out), so a mob killed or a node looted shortly before the close would
        // be back at once on the next twin.  Saving again what was already saved is a REPLACE of the same row.  Neither save touches the
        // spawn-id stores.  Creatures: dead with a future time only (a zero time would delete the row; an alive creature's time is stale).
        // Gameobjects: SaveRespawnTime checks a db spawn, spawned by default and a future time itself
        time_t const now = GameTime::GetGameTime().count();
        for (auto const& [spawnId, creature] : twin->GetCreatureBySpawnIdStore())
            if (creature && !creature->IsAlive() && creature->GetRespawnTime() > now)
                creature->SaveRespawnTime(); // Map::SaveCreatureRespawnTime under GetRespawnInstanceId() (0x7FFFFFFF on a twin)
        for (auto const& [spawnId, go] : twin->GetGameObjectBySpawnIdStore())
            if (go)
                go->SaveRespawnTime();       // Map::SaveGORespawnTime, the same instance id

        // UnloadAll with the map still in i_maps (a cleanup that finds its map by id still finds it; Lock is not held, so one that creates or
        // walks maps does not deadlock), then out of i_maps under Lock, then delete (~Map: OnDestroyMap, events killed unrun)
        twin->UnloadAll();
        {
            std::lock_guard<std::mutex> guard(Lock);
            i_maps.erase(mapId);
        }
        delete twin;
        LOG_INFO("server.mwastral", "Astral twin map {} unloaded: world {}'s astral plane is closed and nobody is on it or on the way", mapId, world);
    }

    // Every marked world finished but those with a twin kept (a world re-opened meanwhile had its mark taken back by SetAstralOpen)
    MapWorlds::ClearAstralUnloadPending(uint16(pending & ~keptWorlds));
}

bool MapMgr::ExistMapAndVMap(uint32 mapid, float x, float y)
{
    GridCoord p = Acore::ComputeGridCoord(x, y);
    return GridTerrainLoader::ExistMap(mapid, p.x_coord, p.y_coord) && GridTerrainLoader::ExistVMap(mapid, p.x_coord, p.y_coord);
}

bool MapMgr::IsValidMAP(uint32 mapid, bool startUp)
{
    MapEntry const* mEntry = sMapStore.LookupEntry(mapid);

    if (startUp)
    {
        return mEntry != nullptr;
    }
    else
    {
        return mEntry && (!mEntry->IsDungeon() || sObjectMgr->GetInstanceTemplate(mapid));
    }

    /// @todo: add check for battleground template
}

void MapMgr::UnloadAll()
{
    for (MapMapType::iterator iter = i_maps.begin(); iter != i_maps.end();)
    {
        iter->second->UnloadAll();
        delete iter->second;
        i_maps.erase(iter++);
    }

    if (m_updater.activated())
        m_updater.deactivate();
}

void MapMgr::GetNumInstances(uint32& dungeons, uint32& battlegrounds, uint32& arenas)
{
    for (MapMapType::iterator itr = i_maps.begin(); itr != i_maps.end(); ++itr)
    {
        Map* map = itr->second;
        if (!map->Instanceable())
            continue;
        MapInstanced::InstancedMaps& maps = ((MapInstanced*)map)->GetInstancedMaps();
        for (MapInstanced::InstancedMaps::iterator mitr = maps.begin(); mitr != maps.end(); ++mitr)
        {
            if (mitr->second->IsDungeon()) dungeons++;
            else if (mitr->second->IsBattleground()) battlegrounds++;
            else if (mitr->second->IsBattleArena()) arenas++;
        }
    }
}

void MapMgr::GetNumPlayersInInstances(uint32& dungeons, uint32& battlegrounds, uint32& arenas, uint32& spectators)
{
    for (MapMapType::iterator itr = i_maps.begin(); itr != i_maps.end(); ++itr)
    {
        Map* map = itr->second;
        if (!map->Instanceable())
            continue;
        MapInstanced::InstancedMaps& maps = ((MapInstanced*)map)->GetInstancedMaps();
        for (MapInstanced::InstancedMaps::iterator mitr = maps.begin(); mitr != maps.end(); ++mitr)
        {
            if (mitr->second->IsDungeon()) dungeons += ((InstanceMap*)mitr->second)->GetPlayers().getSize();
            else if (mitr->second->IsBattleground()) battlegrounds += ((InstanceMap*)mitr->second)->GetPlayers().getSize();
            else if (mitr->second->IsBattleArena())
            {
                uint32 spect = 0;
                if (BattlegroundMap* bgmap = mitr->second->ToBattlegroundMap())
                    if (Battleground* bg = bgmap->GetBG())
                        spect = bg->GetSpectators().size();

                arenas += ((InstanceMap*)mitr->second)->GetPlayers().getSize() - spect;
                spectators += spect;
            }
        }
    }
}

void MapMgr::InitInstanceIds()
{
    _nextInstanceId = 1;

    QueryResult result = CharacterDatabase.Query("SELECT MAX(id) FROM instance");
    if (result)
    {
        uint32 maxId = (*result)[0].Get<uint32>();
        _instanceIds.resize(maxId + 1);
    }
}

void MapMgr::RegisterInstanceId(uint32 instanceId)
{
    // Allocation was done in InitInstanceIds()
    _instanceIds[instanceId] = true;

    // Instances are pulled in ascending order from db and _nextInstanceId is initialized with 1,
    // so if the instance id is used, increment
    if (_nextInstanceId == instanceId)
        ++_nextInstanceId;
}

uint32 MapMgr::GenerateInstanceId()
{
    if (sToCloud9Sidecar->ClusterModeEnabled())
        return sToCloud9Sidecar->GenerateInstanceGuid();

    uint32 newInstanceId = _nextInstanceId;

    // find the lowest available id starting from the current _nextInstanceId
    while (_nextInstanceId < 0xFFFFFFFF && ++_nextInstanceId < _instanceIds.size() && _instanceIds[_nextInstanceId]);

    if (_nextInstanceId == 0xFFFFFFFF)
    {
        LOG_ERROR("server.worldserver", "Instance ID overflow!! Can't continue, shutting down server. ");
        World::StopNow(ERROR_EXIT_CODE);
    }

    return newInstanceId;
}
