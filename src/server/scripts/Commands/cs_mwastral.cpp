/*
 * MergedWorlds (MW-DEV A1a, astral; research 17a 10.3, 17b 8.4, CORE-QUEUE 6a plan A1a item 10): the read-only .mwastral commands.
 *
 *   .mwastral info [map]                     a map id's data id, plane, world and whether its plane is open; the live astral twin Maps; the
 *                                            physical-only spawns loaded at startup (mw_spawn_astral_exclude)
 *   .mwastral load <physical map> <x> <y>    creates the astral twin of a physical continent (if it is not up) and loads the grid at x y on
 *                                            it; reports the creatures and game objects it loaded against the physical map's spawn rows there
 *   .mwastral spawn creature|gameobject <guid>   whether a spawn is shared, physical only or astral only
 *
 * Nothing here moves a player or writes a row: travel (go, open, access) is A1b.  Chat and console commands run on the world thread while the
 * map threads are idle, which is where a twin Map may be created (thread rule T4).  The help texts are `command` rows
 * (data/sql/updates/pending_db_world/rev_1797110000000000000.sql, re-runnable).
 */

#include "Chat.h"
#include "CommandScript.h"
#include "GameObject.h"
#include "Creature.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "WorldSession.h"
#include <unordered_set>

using namespace Acore::ChatCommands;

namespace
{
    char const* PlaneName(uint8 plane)
    {
        return plane == MAP_PLANE_ASTRAL ? "astral" : "physical";
    }

    // shared, physical only or astral only
    char const* SpawnKind(SpawnData const& data)
    {
        if (MapWorlds::IsAstralMap(data.mapid))
            return "astral only";
        return data.astralExcluded ? "physical only" : "shared";
    }
}

class mwastral_commandscript : public CommandScript
{
public:
    mwastral_commandscript() : CommandScript("mwastral_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable astralTable =
        {
            { "info",  HandleInfo,  SEC_GAMEMASTER,    Console::Yes },
            { "load",  HandleLoad,  SEC_ADMINISTRATOR, Console::Yes },
            { "spawn", HandleSpawn, SEC_GAMEMASTER,    Console::Yes },
        };
        static ChatCommandTable commandTable =
        {
            { "mwastral", astralTable },
        };
        return commandTable;
    }

    static bool HandleInfo(ChatHandler* handler, Optional<uint32> mapArg)
    {
        uint32 mapId = 0;
        if (mapArg)
            mapId = *mapArg;
        else if (handler->GetSession() && handler->GetSession()->GetPlayer())
            mapId = handler->GetSession()->GetPlayer()->GetMapId();
        else
        {
            handler->SendErrorMessage("mwastral info: name a map from the console.");
            return false;
        }

        MapEntry const* entry = sMapStore.LookupEntry(mapId);
        if (!entry)
        {
            handler->SendErrorMessage("mwastral info: map {} has no Map.dbc row.", mapId);
            return false;
        }

        uint8 plane = MapWorlds::GetPlaneOfMap(mapId);
        uint8 world = MapWorlds::GetWorldOfMap(mapId);
        handler->PSendSysMessage("Map {} ({}): data id {}, plane {} ({}), world {}, plane {}; twin {}, physical {}", mapId, entry->name[0] ? entry->name[0] : "",
            MapWorlds::GetDataMapId(mapId), plane, PlaneName(plane), world, MapWorlds::IsPlaneOpen(world, plane) ? "open" : "closed",
            MapWorlds::GetMapOfPlane(mapId, MAP_PLANE_ASTRAL), MapWorlds::GetMapOfPlane(mapId, MAP_PLANE_PHYSICAL));

        uint32 liveTwins = 0;
        std::string twinList;
        sMapMgr->DoForAllMaps([&liveTwins, &twinList](Map* map)
        {
            if (!map->IsAstral())
                return;
            ++liveTwins;
            if (!twinList.empty())
                twinList += ", ";
            twinList += std::to_string(map->GetId());
            if (map->GetInstanceId())
                twinList += "/" + std::to_string(map->GetInstanceId());
        });
        handler->PSendSysMessage("Live astral maps: {}{}{}", liveTwins, liveTwins ? ": " : "", twinList);
        handler->PSendSysMessage("Physical-only spawns loaded at startup: {} creatures, {} game objects", sObjectMgr->GetAstralExcludedCount(SPAWN_TYPE_CREATURE),
            sObjectMgr->GetAstralExcludedCount(SPAWN_TYPE_GAMEOBJECT));
        return true;
    }

    // World thread (a chat or console command): the only kind of caller that may create a twin Map besides the worldport ack (thread rule T4)
    static bool HandleLoad(ChatHandler* handler, uint32 physicalMapId, float x, float y)
    {
        if (MapWorlds::IsAstralMap(physicalMapId))
        {
            handler->SendErrorMessage("mwastral load: name the physical map ({} is astral; its physical map is {}).", physicalMapId, MapWorlds::GetDataMapId(physicalMapId));
            return false;
        }
        uint32 twinId = MapWorlds::GetMapOfPlane(physicalMapId, MAP_PLANE_ASTRAL);
        MapEntry const* twinEntry = sMapStore.LookupEntry(twinId);
        if (!sMapStore.LookupEntry(physicalMapId) || !twinEntry)
        {
            handler->SendErrorMessage("mwastral load: map {} has no Map.dbc row (or no twin).", physicalMapId);
            return false;
        }
        if (twinEntry->Instanceable())
        {
            handler->SendErrorMessage("mwastral load: map {} is instanced; only a continent's twin is loaded here.", physicalMapId);
            return false;
        }
        if (!MapMgr::IsValidMapCoord(twinId, x, y))
        {
            handler->SendErrorMessage("mwastral load: {} {} is not a valid place on map {}.", x, y, twinId);
            return false;
        }

        Map* twin = sMapMgr->CreateBaseMap(twinId);
        if (!twin)
        {
            handler->SendErrorMessage("mwastral load: map {} could not be created.", twinId);
            return false;
        }
        twin->LoadGrid(x, y);

        GridCoord gridCoord = Acore::ComputeGridCoord(x, y);
        CellObjectGuids const& physicalGuids = sObjectMgr->GetGridObjectGuids(physicalMapId, 0, gridCoord.GetId());
        CellObjectGuids const& astralGuids = sObjectMgr->GetGridObjectGuids(twinId, 0, gridCoord.GetId());

        std::unordered_set<ObjectGuid::LowType> gridCreatures, gridGameObjects;
        uint32 excludedCreatures = 0, excludedGameObjects = 0;
        for (CellObjectGuids const* guids : { &physicalGuids, &astralGuids })
        {
            for (ObjectGuid::LowType spawnId : guids->creatures)
            {
                gridCreatures.insert(spawnId);
                if (CreatureData const* data = sObjectMgr->GetCreatureData(spawnId))
                    if (data->astralExcluded && !MapWorlds::IsAstralMap(data->mapid))
                        ++excludedCreatures;
            }
            for (ObjectGuid::LowType spawnId : guids->gameobjects)
            {
                gridGameObjects.insert(spawnId);
                if (GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId))
                    if (data->astralExcluded && !MapWorlds::IsAstralMap(data->mapid))
                        ++excludedGameObjects;
            }
        }

        uint32 loadedCreatures = 0, loadedGameObjects = 0;
        for (auto const& [spawnId, creature] : twin->GetCreatureBySpawnIdStore())
            if (gridCreatures.count(spawnId))
                ++loadedCreatures;
        for (auto const& [spawnId, object] : twin->GetGameObjectBySpawnIdStore())
            if (gridGameObjects.count(spawnId))
                ++loadedGameObjects;

        uint32 physicalCreatures = physicalGuids.creatures.size(), physicalGameObjects = physicalGuids.gameobjects.size();
        uint32 astralCreatures = astralGuids.creatures.size(), astralGameObjects = astralGuids.gameobjects.size();

        handler->PSendSysMessage("Map {} grid {} ({} {}): loaded {} creatures, {} game objects", twinId, gridCoord.GetId(), x, y, loadedCreatures, loadedGameObjects);
        handler->PSendSysMessage("Spawn rows there: physical map {}: {} creatures ({} physical only), {} game objects ({} physical only); astral only: {} creatures, {} game objects",
            physicalMapId, physicalCreatures, excludedCreatures, physicalGameObjects, excludedGameObjects, astralCreatures, astralGameObjects);
        return true;
    }

    static bool HandleSpawn(ChatHandler* handler, Variant<EXACT_SEQUENCE("creature"), EXACT_SEQUENCE("gameobject")> type, uint32 spawnId)
    {
        SpawnData const* data = nullptr;
        if (type.index() == 0)
            data = sObjectMgr->GetCreatureData(spawnId);
        else
            data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data)
        {
            handler->SendErrorMessage("mwastral spawn: no {} spawn {} is loaded.", type.index() == 0 ? "creature" : "game object", spawnId);
            return false;
        }

        handler->PSendSysMessage("{} spawn {}: row on map {} (plane {}), {}", type.index() == 0 ? "Creature" : "Game object", spawnId, data->mapid,
            PlaneName(MapWorlds::GetPlaneOfMap(data->mapid)), SpawnKind(*data));
        return true;
    }
};

void AddSC_mwastral_commandscript()
{
    new mwastral_commandscript();
}
