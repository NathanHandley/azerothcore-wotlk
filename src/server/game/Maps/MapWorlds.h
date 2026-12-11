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
    // The stub until research 17's chunks give a world its astral switch (mw_world.astral_open, reserved): every world's physical plane is open,
    // no astral plane is.  Any thread
    inline bool IsPlaneOpen(uint8 /*world*/, uint8 plane) { return plane == MAP_PLANE_PHYSICAL; }

    // MergedWorlds (MW-DEV A1a, astral; research 17c 11.1): rewrites the world database's mw_world_map (the world of every physical map that is
    // not Azeroth's, for tools and the database site; the core never reads it back) from this registry, only when its rows differ.  Called once
    // on the world thread after the modules' OnStartup registered their maps.  Logs nothing when there is nothing to write
    void SyncWorldMapTable();
}

#endif
