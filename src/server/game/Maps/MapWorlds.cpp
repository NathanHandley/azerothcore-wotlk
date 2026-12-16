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

#include "MapWorlds.h"
#include "Config.h"
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "Log.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "QueryResult.h"
#include <map>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    struct MapWorldRange
    {
        uint32 FirstMapID = 0;
        uint32 LastMapID = 0;
        uint8 World = MAP_WORLD_AZEROTH;
    };

    std::shared_mutex RegistryMutex;
    std::atomic<uint64> registryVersion{1};
    std::unordered_map<uint32, uint8> WorldsByMapID;
    std::vector<MapWorldRange> Ranges; // In registration order: the last one a map falls in wins

    // MergedWorlds (MW-DEV A1b, astral; thread rule T2): bit world = that world's astral plane is open.  Written on the world thread only, read
    // from any thread with a relaxed load (a reader that sees the old value for one update is harmless: the resolver and the saves read it per call)
    std::atomic<uint16> AstralOpenMask{ 0 };
    static_assert(MAX_MAP_WORLDS <= 16, "the astral open mask holds one bit per world");

    // MW-DEV A8 (astral): bit world = that world's plane was closed and its empty twins are to unload (MapMgr::UnloadClosedAstralTwins).  Written
    // on the world thread only (SetAstralOpen, the sweep's clear); read with a relaxed load by the sweep, on the world thread too
    std::atomic<uint16> AstralUnloadPending{ 0 };

    // MW-DEV A1b review M2 (UNTIL A2): MW.Astral.RealClientGuard, cached at config load (World::LoadConfigSettings); on until it is read
    std::atomic<bool> AstralClientGuard{ true };

    // MW-DEV A2b prep (astral): the corpses QueueOtherPlaneCorpse handed over, (map id, owner guid counter), drained by ReleaseOtherPlaneCorpses
    std::mutex OtherPlaneCorpseMutex;
    std::vector<std::pair<uint32, uint32>> OtherPlaneCorpses;
}

bool MWAstralClientGuard()
{
    return AstralClientGuard.load(std::memory_order_relaxed);
}

void MapWorlds::LoadAstralClientGuard()
{
    bool const on = sConfigMgr->GetOption<bool>("MW.Astral.RealClientGuard", true);
    bool const was = AstralClientGuard.exchange(on, std::memory_order_relaxed);
    if (!on || was != on)
        LOG_INFO("server.loading", "MW.Astral.RealClientGuard = {}: {}", on ? 1 : 0, on ? "a client session never gets an astral map id (until A2)"
            : "OFF: client sessions may travel to astral twins (a lane env proving A2 only)");
}

bool MapWorlds::IsPlaneOpen(uint8 world, uint8 plane)
{
    if (plane == MAP_PLANE_PHYSICAL)
        return true;
    if (plane != MAP_PLANE_ASTRAL || world >= MAX_MAP_WORLDS)
        return false;
    return (AstralOpenMask.load(std::memory_order_relaxed) & (1u << world)) != 0;
}

void MapWorlds::SetAstralOpen(uint8 world, bool open)
{
    if (world >= MAX_MAP_WORLDS)
        return;
    uint16 const bit = uint16(1u << world);
    if (open)
    {
        AstralOpenMask.fetch_or(bit, std::memory_order_relaxed);
        AstralUnloadPending.fetch_and(uint16(~bit), std::memory_order_relaxed); // MW-DEV A8: re-opened before the sweep ran: its twins stay
    }
    else
    {
        AstralOpenMask.fetch_and(uint16(~bit), std::memory_order_relaxed);
        AstralUnloadPending.fetch_or(bit, std::memory_order_relaxed);           // MW-DEV A8: its empty twins unload at the next map update
    }
}

uint16 MapWorlds::GetAstralUnloadPending()
{
    return AstralUnloadPending.load(std::memory_order_relaxed);
}

void MapWorlds::ClearAstralUnloadPending(uint16 worlds)
{
    if (worlds)
        AstralUnloadPending.fetch_and(uint16(~worlds), std::memory_order_relaxed);
}

namespace
{
    // MW-DEV A8: PlayersOnAstralMaps' and AnyPlayerOnAstralMaps' predicate (the caller holds the player registry lock; this takes none)
    bool IsPlayerOnAstralMaps(Player* player, uint8 world, uint32 onlyMapId)
    {
        auto onTwin = [world, onlyMapId](uint32 mapId)
        {
            if (!MapWorlds::IsAstralMap(mapId))
                return false;
            return onlyMapId ? mapId == onlyMapId : MapWorlds::GetWorldOfMap(mapId) == world;
        };
        return onTwin(player->GetMapId())
            || (player->IsBeingTeleportedFar() && onTwin(player->GetTeleportDest().GetMapId())); // a stored far teleport sets the far flag too
    }
}

std::string MapWorlds::PlayersOnAstralMaps(uint8 world, uint32 onlyMapId)
{
    std::string names;
    std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        if (player && IsPlayerOnAstralMaps(player, world, onlyMapId))
            names += (names.empty() ? "" : ", ") + player->GetName();
    return names;
}

bool MapWorlds::AnyPlayerOnAstralMaps(uint8 world, uint32 onlyMapId)
{
    std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        if (player && IsPlayerOnAstralMaps(player, world, onlyMapId))
            return true;
    return false;
}

uint16 MapWorlds::GetAstralOpenMask()
{
    return AstralOpenMask.load(std::memory_order_relaxed);
}

// MergedWorlds (MW-DEV A1b, astral; plan A1b item 2, Rev 1 items 4 and 11): silent when there is nothing to do (no table, no open row)
void MapWorlds::LoadAstralOpen()
{
    AstralOpenMask.store(0, std::memory_order_relaxed);
    if (!WorldDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_world_astral'"))
        return;
    QueryResult result = WorldDatabase.Query("SELECT `world` FROM `mw_world_astral` WHERE `astral_open` <> 0");
    if (!result)
        return;
    std::string worlds;
    do
    {
        uint32 const world = result->Fetch()[0].Get<uint8>();
        if (world >= MAX_MAP_WORLDS)
        {
            LOG_ERROR("sql.sql", "Table `mw_world_astral` names world {}, out of range (under {}): left closed.", world, MAX_MAP_WORLDS);
            continue;
        }
        SetAstralOpen(uint8(world), true);
        worlds += (worlds.empty() ? "" : ", ") + std::to_string(world);
    } while (result->NextRow());
    if (!worlds.empty())
        LOG_INFO("server.loading", ">> MergedWorlds astral planes open (mw_world_astral): worlds {}", worlds);
}

void MapWorlds::SetMapWorld(uint32 mapID, uint8 world)
{
    if (world >= MAX_MAP_WORLDS)
    {
        LOG_ERROR("maps", "MapWorlds::SetMapWorld: world {} for map {} is out of range", world, mapID);
        return;
    }
    std::unique_lock<std::shared_mutex> lock(RegistryMutex);
    WorldsByMapID[mapID] = world;
    ++registryVersion;
}

void MapWorlds::SetMapRangeWorld(uint32 firstMapID, uint32 lastMapID, uint8 world)
{
    if (world >= MAX_MAP_WORLDS || lastMapID < firstMapID)
    {
        LOG_ERROR("maps", "MapWorlds::SetMapRangeWorld: world {} for maps {} to {} is out of range", world, firstMapID, lastMapID);
        return;
    }
    std::unique_lock<std::shared_mutex> lock(RegistryMutex);
    MapWorldRange range;
    range.FirstMapID = firstMapID;
    range.LastMapID = lastMapID;
    range.World = world;
    Ranges.push_back(range);
    ++registryVersion;
}

void MapWorlds::ClearWorld(uint8 world)
{
    std::unique_lock<std::shared_mutex> lock(RegistryMutex);
    for (auto mapIter = WorldsByMapID.begin(); mapIter != WorldsByMapID.end();)
    {
        if (mapIter->second == world)
            mapIter = WorldsByMapID.erase(mapIter);
        else
            ++mapIter;
    }
    Ranges.erase(std::remove_if(Ranges.begin(), Ranges.end(), [world](MapWorldRange const& range) { return range.World == world; }), Ranges.end());
    ++registryVersion;
}

uint8 MapWorlds::GetWorldOfMap(uint32 mapID)
{
    mapID = GetDataMapId(mapID); // MergedWorlds (MW-DEV A1a, astral): a twin is its physical map's world
    // A map worker repeatedly asks for the same world. Invalidate on every registry mutation.
    struct CachedWorld { uint64 version = 0; uint32 id = 0; uint8 world = 0; };
    thread_local CachedWorld cached;
    uint64 version = registryVersion.load();
    if (cached.version == version && cached.id == mapID)
        return cached.world;
    std::shared_lock<std::shared_mutex> lock(RegistryMutex);
    cached = { version, mapID, MAP_WORLD_AZEROTH };
    auto mapIter = WorldsByMapID.find(mapID);
    if (mapIter != WorldsByMapID.end())
        return cached.world = mapIter->second;
    for (auto rangeIter = Ranges.rbegin(); rangeIter != Ranges.rend(); ++rangeIter)
        if (mapID >= rangeIter->FirstMapID && mapID <= rangeIter->LastMapID)
            return cached.world = rangeIter->World;
    return MAP_WORLD_AZEROTH;
}

// MergedWorlds (MW-DEV A1a, astral; research 17c 11.1, Rev 1 item 4): mw_world_map from the registry.  World thread, once, after OnStartup.
// Silent: a missing table (the update not applied) or rows that already match write and log nothing, so a startup log is unchanged
void MapWorlds::SyncWorldMapTable()
{
    if (!WorldDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_world_map'"))
        return;

    std::map<uint32, uint8> wanted;
    for (uint32 mapID = 0; mapID < sMapStore.GetNumRows() && mapID < MAP_ASTRAL_ID_OFFSET; ++mapID)
        if (sMapStore.LookupEntry(mapID))
            if (uint8 world = GetWorldOfMap(mapID))
                wanted[mapID] = world;

    std::map<uint32, uint8> stored;
    if (QueryResult result = WorldDatabase.Query("SELECT `map`, `world` FROM `mw_world_map`"))
    {
        do
        {
            Field* fields = result->Fetch();
            stored[fields[0].Get<uint32>()] = fields[1].Get<uint8>();
        } while (result->NextRow());
    }

    if (stored == wanted)
        return;

    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->Append("DELETE FROM `mw_world_map`");
    for (auto const& [mapID, world] : wanted)
        trans->Append("INSERT INTO `mw_world_map` (`map`, `world`) VALUES ({}, {})", mapID, world);
    WorldDatabase.CommitTransaction(trans);
}

void MapWorlds::QueueOtherPlaneCorpse(uint32 corpseMapID, uint32 ownerLowGuid)
{
    std::lock_guard<std::mutex> guard(OtherPlaneCorpseMutex);
    OtherPlaneCorpses.emplace_back(corpseMapID, ownerLowGuid);
}

void MapWorlds::ReleaseOtherPlaneCorpses()
{
    std::vector<std::pair<uint32, uint32>> pending;
    {
        std::lock_guard<std::mutex> guard(OtherPlaneCorpseMutex);
        if (OtherPlaneCorpses.empty())
            return;
        pending.swap(OtherPlaneCorpses);
    }

    for (auto const& [mapID, ownerLowGuid] : pending)
    {
        Map* map = sMapMgr->FindBaseNonInstanceMap(mapID);
        if (!map)
            continue; // not loaded: its corpses are loaded from the rows when it is, and the row was deleted at the resurrect

        ObjectGuid const owner = ObjectGuid::Create<HighGuid::Player>(ownerLowGuid);
        Corpse* corpse = map->GetCorpseByPlayer(owner);
        if (!corpse)
            continue; // already gone (the owner came back to the map alive: Map::AddPlayerToMap turned it to bones)

        // The owner died again before this ran: a corpse it holds on this very map is its new one and stays; while it holds one elsewhere, that
        // corpse's row is the owner's only row and Map::ConvertCorpseToBones (which deletes by owner) would take it, so the old corpse only
        // leaves the map, as Map::RemoveOldCorpses drops expired bones
        if (Player* player = ObjectAccessor::FindConnectedPlayer(owner))
        {
            if (player->HasCorpse())
            {
                if (player->GetCorpseLocation().GetMapId() != mapID)
                {
                    map->RemoveCorpse(corpse);
                    delete corpse;
                }
                continue;
            }
        }

        // review S2: the row was deleted when the corpse was queued (Player::SpawnCorpseBones); deleting by owner again could take a newer row
        map->ConvertCorpseToBones(owner, false, false);
    }
}
