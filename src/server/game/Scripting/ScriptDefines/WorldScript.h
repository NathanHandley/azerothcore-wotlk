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

#ifndef SCRIPT_OBJECT_WORLD_SCRIPT_H_
#define SCRIPT_OBJECT_WORLD_SCRIPT_H_

#include "Common.h"
#include "ScriptObject.h"
#include <vector>

enum WorldHook
{
    WORLDHOOK_ON_OPEN_STATE_CHANGE,
    WORLDHOOK_ON_AFTER_CONFIG_LOAD,
    WORLDHOOK_ON_LOAD_CUSTOM_DATABASE_TABLE,
    WORLDHOOK_ON_BEFORE_CONFIG_LOAD,
    WORLDHOOK_ON_MOTD_CHANGE,
    WORLDHOOK_ON_SHUTDOWN_INITIATE,
    WORLDHOOK_ON_SHUTDOWN_CANCEL,
    WORLDHOOK_ON_UPDATE,
    WORLDHOOK_ON_STARTUP,
    WORLDHOOK_ON_SHUTDOWN,
    WORLDHOOK_ON_AFTER_UNLOAD_ALL_MAPS,
    WORLDHOOK_ON_BEFORE_FINALIZE_PLAYER_WORLD_SESSION,
    WORLDHOOK_ON_BEFORE_WORLD_INITIALIZED,
    WORLDHOOK_ON_WORLD_DATA_LOADED,             // MergedWorlds (COH-TAKEOVER)
    WORLDHOOK_END
};

class WorldScript : public ScriptObject
{
protected:
    WorldScript(char const* name, std::vector<uint16> enabledHooks = std::vector<uint16>());

public:
    // Called when the open/closed state of the world changes.
    virtual void OnOpenStateChange(bool /*open*/) { }

    // Called after the world configuration is (re)loaded.
    virtual void OnAfterConfigLoad(bool /*reload*/) { }

    // Called when loading custom database tables
    virtual void OnLoadCustomDatabaseTable() { }

    // Called before the world configuration is (re)loaded.
    virtual void OnBeforeConfigLoad(bool /*reload*/) { }

    // Called before the message of the day is changed.
    virtual void OnMotdChange(std::string& /*newMotd*/, LocaleConstant& /*locale*/) { }

    // Called when a world shutdown is initiated.
    virtual void OnShutdownInitiate(ShutdownExitCode /*code*/, ShutdownMask /*mask*/) { }

    // Called when a world shutdown is cancelled.
    virtual void OnShutdownCancel() { }

    // Called on every world tick (don't execute too heavy code here).
    virtual void OnUpdate(uint32 /*diff*/) { }

    // Called when the world is started.
    virtual void OnStartup() { }

    // Called when the world is actually shut down.
    virtual void OnShutdown() { }

    /**
     * @brief Called after all maps are unloaded from core
     */
    virtual void OnAfterUnloadAllMaps() { }

    /**
     * @brief This hook runs before finalizing the player world session. Can be also used to mutate the cache version of the Client.
     *
     * @param version The cache version that we will be sending to the Client.
     */
    virtual void OnBeforeFinalizePlayerWorldSession(uint32& /*cacheVersion*/) { }

    /**
     * @brief This hook runs after all scripts loading and before itialized
     */
    virtual void OnBeforeWorldInitialized() { }

    /**
     * @brief MergedWorlds (COH-TAKEOVER, SHARED.md): runs once the world data has loaded (DBC, sObjectMgr templates, spawns, GameTele,
     * scripts), right before a standby process waits for its takeover (World.cpp, sMWStandby->WaitForTakeover), in every process.  In a
     * standby process it runs before the realm is claimed, so what a module loads here costs players no downtime at a takeover.
     * World data only, into the module's own memory: WorldDatabase READS (a standby shares the world database with the realm's live
     * process, and the guard does not watch world statements, so no world write either), DBC, sObjectMgr, files under DataDir.  Not here:
     * - any characters or auth statement (the standby guard counts it and refuses a write), a map, a thread that writes;
     * - what core builds after this point: active game events and WorldState, MapMgr, transports, battlegrounds, game time and timers (no
     *   timestamp taken here: in a standby process it would be the standby's time), and the MergedWorlds registries built after it
     *   (MWClassMgr::BuildClassOwnership and BuildClassSpellLevels, MWModuleGuardians::Freeze): registering into them is fine, reading
     *   what they build is not.  MWClassMgr's class rows (LoadFromDB) are loaded before it;
     * - a hard stop on bad data: this also runs in a dry run, which ends right after it.
     * Anything that touches characters or auth stays in OnStartup
     */
    virtual void OnWorldDataLoaded() { }
};

#endif
