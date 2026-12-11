/*
 * MergedWorlds (MW-DEV A1a, astral; research 17a 10.3, 17b 8.4, CORE-QUEUE 6a plan A1a item 10): the read-only .mwastral commands.
 *
 *   .mwastral info [map]                     the real-client guard line (until A2); a map id's data id, plane, world and whether its plane
 *                                            is open; the live astral twin Maps; the physical-only spawns loaded at startup
 *                                            (mw_spawn_astral_exclude)
 *   .mwastral load <physical map> <x> <y>    creates the astral twin of a physical continent (if it is not up) and loads the grid at x y on
 *                                            it; reports the creatures and game objects it loaded against the physical map's spawn rows there
 *   .mwastral spawn creature|gameobject <guid>   whether a spawn is shared, physical only or astral only
 *
 *
 * MW-DEV A1b (plan A1b item 8; Lane Two point 3: open + access, no GM bypass):
 *   .mwastral go astral|physical             you, to the twin of your continent or back to its physical map, same place (TELE_TO_EXACT_MAP |
 *                                            TELE_TO_GM_MODE); refused while the plane is closed or you have no astral access, on a transport,
 *                                            and on an instanced map.  Review M2, UNTIL A2: a client session never has astral access
 *                                            (MWAstralClientGuard), so only a headless (self-test) character goes astral
 *   .mwastral open <world> 0|1               a world's astral plane (mw_world_astral and MapWorlds' mask at once); closing is refused while a
 *                                            character is on, or on its way to, an astral map of that world; opening schedules its twins' resets
 *   .mwastral access <name> on|off           a character's astral access bit (mw_character.flags 0x20), online or offline
 *
 * Chat and console commands run on the world thread while the map threads are idle, which is where a twin Map may be created and the open
 * mask written (thread rules T2, T4).  The help texts are `command` rows (pending_db_world rev_1797110000000000000.sql,
 * rev_1797110100000000000.sql and the fix batch's rev_1797110100000000001.sql, re-runnable).
 */

#include "CharacterCache.h"
#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "Creature.h"
#include "InstanceSaveMgr.h"
#include "Log.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <shared_mutex>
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
            { "go",     HandleGo,     SEC_GAMEMASTER,    Console::No  },
            { "open",   HandleOpen,   SEC_ADMINISTRATOR, Console::Yes },
            { "access", HandleAccess, SEC_ADMINISTRATOR, Console::Yes },
        };
        static ChatCommandTable commandTable =
        {
            { "mwastral", astralTable },
        };
        return commandTable;
    }

    static bool HandleInfo(ChatHandler* handler, Optional<uint32> mapArg)
    {
        // MW-DEV A1b fix batch (UNTIL A2): first, in every form (errors included), so a rig reads the guard back
        handler->PSendSysMessage("real-client guard: {} (MW.Astral.RealClientGuard)", MWAstralClientGuard() ? "on" : "off");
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

    // MW-DEV A1b: the GM's own map's twin or physical map, same place.  No resolver exception: the resolver keeps an astral id only while the
    // plane is open and the GM has access, so the command refuses first (a folded id would be a near teleport with no SMSG_NEW_WORLD)
    static bool HandleGo(ChatHandler* handler, Variant<EXACT_SEQUENCE("astral"), EXACT_SEQUENCE("physical")> planeArg)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!player || !player->IsInWorld())
        {
            handler->SendErrorMessage("mwastral go: you are not in the world.");
            return false;
        }
        uint8 const plane = planeArg.index() == 0 ? MAP_PLANE_ASTRAL : MAP_PLANE_PHYSICAL;
        uint32 const here = player->GetMapId();
        uint32 const target = MapWorlds::GetMapOfPlane(here, plane);
        MapEntry const* targetEntry = sMapStore.LookupEntry(target);
        if (target == here)
        {
            handler->SendErrorMessage("mwastral go: you are already on the {} map ({}).", PlaneName(plane), here);
            return false;
        }
        if (!targetEntry || targetEntry->Instanceable())
        {
            handler->SendErrorMessage("mwastral go: map {} is not a continent with an astral twin; only a continent is changed here.", here);
            return false;
        }
        if (player->GetTransport() || player->IsInFlight())
        {
            handler->SendErrorMessage("mwastral go: leave the transport or flight first.");
            return false;
        }
        if (plane == MAP_PLANE_ASTRAL && !player->CanEnterAstralMap(target))
        {
            uint8 const world = MapWorlds::GetWorldOfMap(target);
            handler->SendErrorMessage("mwastral go: map {} is closed to you ({}).", target,
                !MapWorlds::IsPlaneOpen(world, MAP_PLANE_ASTRAL) ? Acore::StringFormat("the astral plane of world {} is closed", world) : std::string("no astral access"));
            return false;
        }
        if (!player->TeleportTo(target, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetOrientation(),
                TELE_TO_EXACT_MAP | TELE_TO_GM_MODE))
        {
            handler->SendErrorMessage("mwastral go: the teleport to map {} was refused.", target);
            return false;
        }
        handler->PSendSysMessage("To map {} ({}).", target, PlaneName(plane));
        return true;
    }

    // The characters on an astral map of world, or on their way to one (a far teleport under way or stored); "" when none (Rev 1 nit 17).
    // Review S1: one scan of ObjectAccessor's player registry under its lock, which holds every logged-in player from its login on (in a map or
    // out of every map in far transit; the self-test's headless one, which the session manager does not hold, included): a player counts when
    // its map is a twin of the world (in any state, leaving it included) or it is far-teleporting to one.  The world thread, maps idle
    static std::string PlayersOnAstralWorld(uint8 world)
    {
        auto onWorldTwin = [world](uint32 mapId) { return MapWorlds::IsAstralMap(mapId) && MapWorlds::GetWorldOfMap(mapId) == world; };
        std::string names;
        std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        {
            if (!player)
                continue;
            bool const on = onWorldTwin(player->GetMapId())
                || (player->IsBeingTeleportedFar() && onWorldTwin(player->GetTeleportDest().GetMapId())); // a stored far teleport sets the far flag too
            if (on)
                names += (names.empty() ? "" : ", ") + player->GetName();
        }
        return names;
    }

    static bool HandleOpen(ChatHandler* handler, uint8 world, uint8 open)
    {
        if (world >= MAX_MAP_WORLDS || open > 1)
        {
            handler->SendErrorMessage("mwastral open: world must be under {} and the switch 0 or 1.", MAX_MAP_WORLDS);
            return false;
        }
        if (!WorldDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_world_astral'"))
        {
            handler->SendErrorMessage("mwastral open: the world database has no mw_world_astral table (rev_1797110100000000000.sql is not applied).");
            return false;
        }
        bool const wasOpen = MapWorlds::IsPlaneOpen(world, MAP_PLANE_ASTRAL);
        if (open)
        {
            WorldDatabase.Execute("INSERT INTO `mw_world_astral` (`world`, `astral_open`, `comment`) VALUES ({}, 1, '.mwastral open') "
                "ON DUPLICATE KEY UPDATE `astral_open` = 1", world);
            MapWorlds::SetAstralOpen(world, true);
            sInstanceSaveMgr->ScheduleAstralResets(world);
        }
        else
        {
            std::string const names = PlayersOnAstralWorld(world);
            if (!names.empty())
            {
                handler->SendErrorMessage("mwastral open: the astral plane of world {} stays open: on it or on the way: {}.", world, names);
                return false;
            }
            WorldDatabase.Execute("DELETE FROM `mw_world_astral` WHERE `world` = {}", world);
            MapWorlds::SetAstralOpen(world, false);
        }
        LOG_INFO("server.mwastral", ".mwastral open: the astral plane of world {} {} (was {})", world, open ? "opened" : "closed", wasOpen ? "open" : "closed");
        handler->PSendSysMessage("The astral plane of world {} is {} (was {}).", world, open ? "open" : "closed", wasOpen ? "open" : "closed");
        return true;
    }

    static bool HandleAccess(ChatHandler* handler, PlayerIdentifier target, Variant<EXACT_SEQUENCE("on"), EXACT_SEQUENCE("off")> switchArg)
    {
        bool const on = switchArg.index() == 0;
        // PlayerIdentifier finds in-world players only: a character logged in but out of every map (a far teleport) is found by its guid, so its
        // in-memory flags change (an UPDATE alone would be written over by its next class set save)
        Player* connected = target.GetConnectedPlayer();
        if (!connected)
            connected = ObjectAccessor::FindConnectedPlayer(target.GetGUID());
        if (Player* player = connected)
        {
            if (!player->GetClassSet().loaded)
            {
                handler->SendErrorMessage("mwastral access: {} is still loading; try again.", target.GetName());
                return false;
            }
            player->SetAstralAccess(on);
        }
        else
        {
            // Review S3: a login under way may already have read mw_character; its next class set save would write the old flags back.  Refused
            // while the account is loading a character in (as .character erase); the UPDATE stays queued (async), behind a just-logged-out
            // character's queued save and ahead of the holder of a login that starts after it (one character database worker, as .character erase)
            if (WorldSession* loading = sWorldSessionMgr->FindSession(sCharacterCache->GetCharacterAccountIdByGuid(target.GetGUID())))
            {
                if (loading->PlayerLoading())
                {
                    handler->SendErrorMessage("mwastral access: {}'s account is still loading a character in; try again in a moment.", target.GetName());
                    return false;
                }
            }
            if (!CharacterDatabase.Query("SELECT 1 FROM `mw_character` WHERE `guid` = {}", target.GetGUID().GetCounter()))
            {
                handler->SendErrorMessage("mwastral access: {} has no mw_character row (never logged in with the class system).", target.GetName());
                return false;
            }
            if (on)
                CharacterDatabase.Execute("UPDATE `mw_character` SET `flags` = `flags` | {} WHERE `guid` = {}", uint32(MW_CHARACTER_FLAG_ASTRAL_ACCESS), target.GetGUID().GetCounter());
            else
                CharacterDatabase.Execute("UPDATE `mw_character` SET `flags` = `flags` & ~{} WHERE `guid` = {}", uint32(MW_CHARACTER_FLAG_ASTRAL_ACCESS), target.GetGUID().GetCounter());
        }
        LOG_INFO("server.mwastral", ".mwastral access: {} ({}) {}", target.GetName(), target.GetGUID().GetCounter(), on ? "on" : "off");
        handler->PSendSysMessage("Astral access of {} is {}{}.", target.GetName(), on ? "on" : "off", connected ? "" : " (offline: from its next login)");
        return true;
    }
};

void AddSC_mwastral_commandscript()
{
    new mwastral_commandscript();
}
