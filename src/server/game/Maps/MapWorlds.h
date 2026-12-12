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

#ifndef _MAP_WORLDS_H
#define _MAP_WORLDS_H

#include "Define.h"
#include <string>

// MergedWorlds map worlds (Nathan 2026-11-14, E:\MW\SHARED.md section 8): which game world a map belongs to.  Every module whose game has maps of
// its own registers them here, and every module that cares asks the core (GetWorldOfMap) instead of deciding alone, so a map one module doesn't
// know (another game's) is never taken for Azeroth.  A map nobody registered is Azeroth's (MAP_WORLD_AZEROTH, WoW's own maps).
//
// World ids are SHARED.md's one numbering (1 Ragnarok Online, 3 Meridian 59, 4 GunBound, 5 EverQuest's Norrath, ...); the core defines only
// Azeroth's.  A module registers single maps (SetMapWorld) or a range of map IDs (SetMapRangeWorld), and can take all of its world's maps back
// (ClearWorld) before registering them again on a reload.  A single map's registration wins over any range it falls in, and of two ranges the
// later registered.
//
// Threads: registration happens at startup or on a module's reload; queries come from any thread (map updates, sessions), so both take a lock.

#define MAP_WORLD_AZEROTH           0   // Every map no module registered: WoW's own
#define MAX_MAP_WORLDS              16

// MergedWorlds planes (Astral Worlds; MWDevNotes research 17a section 3.1, D405 as corrected by the coordinator; E:\MW\SHARED.md section 12).
// Declared by stage 10 chunk 10.7 for the class list; the astral maps themselves are research 17a's chunk A1, which also makes GetWorldOfMap
// answer an astral twin's world.  An astral map is its physical map's id + MAP_ASTRAL_ID_OFFSET (ids 10000 to 19999 are reserved for them); no
// such map exists until A1, so every map answers physical today
#define MAP_ASTRAL_ID_OFFSET        10000
// MergedWorlds (MW-DEV A1a, astral; research 17a D453): the instanceId of an astral continent's respawn rows (Map::GetRespawnInstanceId)
#define MAP_ASTRAL_RESPAWN_INSTANCE_ID  0x7FFFFFFF

enum MapPlane : uint8
{
    MAP_PLANE_PHYSICAL          = 0,
    MAP_PLANE_ASTRAL            = 1,
    MAX_MAP_PLANES              = 2
};

namespace MapWorlds
{
    // A map's world.  world must be under MAX_MAP_WORLDS
    void SetMapWorld(uint32 mapID, uint8 world);

    // Every map ID from firstMapID to lastMapID, both included, is world's
    void SetMapRangeWorld(uint32 firstMapID, uint32 lastMapID, uint8 world);

    // Takes back every map and range the world registered (a module reloading its map list)
    void ClearWorld(uint8 world);

    // The world a map belongs to, MAP_WORLD_AZEROTH when no module registered it.  An astral twin is its physical map's world (MW-DEV A1a:
    // the registry holds physical ids only)
    uint8 GetWorldOfMap(uint32 mapID);

    inline bool IsMapOfWorld(uint32 mapID, uint8 world) { return GetWorldOfMap(mapID) == world; }

    // The plane of a map id (MapPlane): pure arithmetic, no lock, any thread
    inline uint8 GetPlaneOfMap(uint32 mapID) { return (mapID >= MAP_ASTRAL_ID_OFFSET && mapID < 2 * MAP_ASTRAL_ID_OFFSET) ? MAP_PLANE_ASTRAL : MAP_PLANE_PHYSICAL; }

    // MergedWorlds (MW-DEV A1a, astral): the data id of a map id (research 17a D446/D448): the physical map whose files, Map.dbc row and
    // database rows an astral twin reads; a physical id is its own data id.  Every lookup of data by map id (a file name, a table row, a map
    // range test, a map constant) uses this; state keyed by map id stays on the true id.  Pure arithmetic, no lock, any thread
    inline uint32 GetDataMapId(uint32 mapID) { return GetPlaneOfMap(mapID) == MAP_PLANE_ASTRAL ? mapID - MAP_ASTRAL_ID_OFFSET : mapID; }

    // MergedWorlds (MW-DEV A1a, astral): the map id of a map on a plane (the twin of a physical map, or a twin's physical map).  Pure
    // arithmetic, any thread
    inline uint32 GetMapOfPlane(uint32 mapID, uint8 plane) { return GetDataMapId(mapID) + (plane == MAP_PLANE_ASTRAL ? MAP_ASTRAL_ID_OFFSET : 0); }

    inline bool IsAstralMap(uint32 mapID) { return GetPlaneOfMap(mapID) == MAP_PLANE_ASTRAL; }

    // Whether a world's plane is open to play (research 17 section 2.8; research 15b coordinator's note 6: the class list names only open planes).
    // MergedWorlds (MW-DEV A1b, astral; plan A1b item 2, T874 Q-I1): every world's physical plane is open; its astral plane is open when its
    // bit of the astral open mask is set (mw_world_astral.astral_open, default closed).  A relaxed atomic load: any thread (thread rule T2)
    bool IsPlaneOpen(uint8 world, uint8 plane);

    // MergedWorlds (MW-DEV A1b, astral): the astral open mask (bit = world).  Set in memory only; the world thread only (startup, .mwastral open,
    // the selftest's cleanup).  The row is the caller's (.mwastral open writes mw_world_astral)
    void SetAstralOpen(uint8 world, bool open);
    uint16 GetAstralOpenMask();

    // MergedWorlds (MW-DEV A1b, astral): reads mw_world_astral into the mask (world thread, startup: MWClassMgr::LoadFromDB).  A missing table (the
    // update not applied) or no open row: every plane closed, and nothing is logged.  One INFO line names the open worlds when there are any
    void LoadAstralOpen();

    // MergedWorlds (MW-DEV A1b review M2, Lane Core; UNTIL A2): reads MW.Astral.RealClientGuard (default 1) into the switch MWAstralClientGuard
    // returns.  World::LoadConfigSettings (startup and .reload config), the world thread
    void LoadAstralClientGuard();
}

// MergedWorlds (MW-DEV A1b review M2; UNTIL A2 - Lane Two's A2 gives clients the twins' Map.dbc rows, then removes this switch and every caller,
// or leaves the key at 0).  The ONE switch of the real-client guard: while true, a session with a socket (not headless) never travels to, logs in
// on, or is sent in a packet an astral map id (>= MAP_ASTRAL_ID_OFFSET): Player::HasAstralAccess answers false for it, Player::TeleportTo and
// Player::LoadFromDB fold what is left, and the character list, raid info, calendar lockouts and corpse query fold or skip twin ids.  The cached
// MW.Astral.RealClientGuard (default 1).  A relaxed atomic load: any thread
bool MWAstralClientGuard();

namespace MapWorlds
{
    // MergedWorlds (MW-DEV A1a, astral; research 17c 11.1): rewrites the world database's mw_world_map (the world of every physical map that is
    // not Azeroth's, for tools and the database site; the core never reads it back) from this registry, only when its rows differ.  Called once
    // on the world thread after the modules' OnStartup registered their maps.  Logs nothing when there is nothing to write
    void SyncWorldMapTable();

    // MergedWorlds (MW-DEV A2b prep, astral): a ghost resurrected on the other plane of its corpse's map (Player::SpawnCorpseBones: the corpse
    // is on the twin, the ghost on the physical map, or the reverse) has its corpse row deleted at once and the Corpse object left on the other
    // plane's Map handed here, because the caller may be a map thread (a resurrect spell accepted, CMSG_RESURRECT_RESPONSE) and a map thread may
    // not touch another Map.  QueueOtherPlaneCorpse takes a lock: any thread.  ReleaseOtherPlaneCorpses runs from MapMgr::Update on the world
    // thread once every map update finished (maps idle) and turns each queued corpse still on its loaded Map to bones (an unloaded Map: nothing,
    // the row is gone).  ownerLowGuid is the player's guid counter
    void QueueOtherPlaneCorpse(uint32 corpseMapID, uint32 ownerLowGuid);
    void ReleaseOtherPlaneCorpses();

    // MergedWorlds (MW-DEV A8, astral): a closed plane's empty twin Maps unload.  SetAstralOpen(world, false) marks the world (bit = world);
    // SetAstralOpen(world, true) takes the mark back.  MapMgr::UnloadClosedAstralTwins reads the marks on the world thread once every map update
    // finished, unloads each continent twin of a marked world whose plane is still closed and that nobody is on or travelling to, and clears
    // the marks of the worlds it finished (a world with a twin kept for a player stays marked and is tried again next update).  The world
    // thread for every write (SetAstralOpen's mark and take-back, the sweep's clear; all atomic read-modify-writes); the read is a relaxed
    // atomic load (no mark: the only cost of a tick)
    uint16 GetAstralUnloadPending();
    void ClearAstralUnloadPending(uint16 worlds);

    // MergedWorlds (MW-DEV A8, astral; hoisted from .mwastral open's review S1 scan): the names of the characters on an astral map of world, or
    // on their way to one (a far teleport under way or stored), comma separated; "" when none.  onlyMapId != 0: that one astral map instead
    // (world is then not read).  One scan of ObjectAccessor's player registry under its lock (every logged-in player from its login on, in a
    // map or out of every map in far transit, the self-test's headless one included): a player counts when its map id is such a twin (in any
    // state, leaving it included) or it is far-teleporting to one.  The world thread, maps idle
    std::string PlayersOnAstralMaps(uint8 world, uint32 onlyMapId = 0);
    // MW-DEV A8 review N1: the same predicate, true at the first such character (no names built).  The world thread, maps idle
    bool AnyPlayerOnAstralMaps(uint8 world, uint32 onlyMapId = 0);
}

#endif
