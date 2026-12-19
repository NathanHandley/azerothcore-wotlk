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

#include "WorldScript.h"
#include "ScriptMgr.h"
#include "ScriptMgrMacros.h"
#include "Log.h"
#include "MWStandby.h"
#include "Timer.h"
#include <algorithm>

// MergedWorlds (COH-TAKEOVER): runs one WorldScript hook script by script and times each.  The total and the slowest go into the log;
// with `mark`, each script's time also goes into a takeover's status file steps (MWStandby Mark: what the realm's players waited for)
template<class Action>
static void RunTimedWorldHook(WorldHook hook, char const* hookName, bool mark, Action action)
{
    auto const& scripts = ScriptRegistry<WorldScript>::EnabledHooks[hook];
    if (scripts.empty())
        return;
    std::vector<std::pair<uint32, WorldScript*>> times;
    uint32 const startMs = getMSTime();
    for (WorldScript* script : scripts)
    {
        uint32 const scriptStartMs = getMSTime();
        action(script);
        times.emplace_back(getMSTimeDiff(scriptStartMs, getMSTime()), script);
        if (mark && times.back().first > 0)         // the scripts that took no time go into the caller's closing mark
            sMWStandby->Mark(script->GetName().c_str());
    }
    uint32 const totalMs = getMSTimeDiff(startMs, getMSTime());
    std::stable_sort(times.begin(), times.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
    std::string slowest;
    for (std::size_t i = 0; i < times.size() && i < 6 && times[i].first > 0; ++i)
        slowest += Acore::StringFormat("{}{} {} ms", i ? ", " : "", times[i].second->GetName(), times[i].first);
    LOG_INFO("server.loading", ">> WorldScript {}: {} scripts in {} ms{}{}", hookName, times.size(), totalMs, slowest.empty() ? "" : "; slowest: ", slowest);
}

void ScriptMgr::OnOpenStateChange(bool open)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_OPEN_STATE_CHANGE, script->OnOpenStateChange(open));
}

void ScriptMgr::OnAfterConfigLoad(bool reload)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_AFTER_CONFIG_LOAD, script->OnAfterConfigLoad(reload));
}

void ScriptMgr::OnLoadCustomDatabaseTable()
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_LOAD_CUSTOM_DATABASE_TABLE, script->OnLoadCustomDatabaseTable());
}

void ScriptMgr::OnBeforeConfigLoad(bool reload)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_BEFORE_CONFIG_LOAD, script->OnBeforeConfigLoad(reload));
}

void ScriptMgr::OnMotdChange(std::string& newMotd, LocaleConstant& locale)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_MOTD_CHANGE, script->OnMotdChange(newMotd, locale));
}

void ScriptMgr::OnShutdownInitiate(ShutdownExitCode code, ShutdownMask mask)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_SHUTDOWN_INITIATE, script->OnShutdownInitiate(code, mask));
}

void ScriptMgr::OnShutdownCancel()
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_SHUTDOWN_CANCEL, script->OnShutdownCancel());
}

void ScriptMgr::OnWorldUpdate(uint32 diff)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_UPDATE, script->OnUpdate(diff));
}

void ScriptMgr::OnStartup()
{
    RunTimedWorldHook(WORLDHOOK_ON_STARTUP, "OnStartup", true, [](WorldScript* script) { script->OnStartup(); });
}

void ScriptMgr::OnWorldDataLoaded()
{
    // Before a standby process's takeover, where MWStandby Mark records nothing: its time is part of the standby load
    RunTimedWorldHook(WORLDHOOK_ON_WORLD_DATA_LOADED, "OnWorldDataLoaded", false, [](WorldScript* script) { script->OnWorldDataLoaded(); });
}

void ScriptMgr::OnShutdown()
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_SHUTDOWN, script->OnShutdown());
}

void ScriptMgr::OnAfterUnloadAllMaps()
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_AFTER_UNLOAD_ALL_MAPS, script->OnAfterUnloadAllMaps());
}

void ScriptMgr::OnBeforeFinalizePlayerWorldSession(uint32& cacheVersion)
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_BEFORE_FINALIZE_PLAYER_WORLD_SESSION, script->OnBeforeFinalizePlayerWorldSession(cacheVersion));
}

void ScriptMgr::OnBeforeWorldInitialized()
{
    CALL_ENABLED_HOOKS(WorldScript, WORLDHOOK_ON_BEFORE_WORLD_INITIALIZED, script->OnBeforeWorldInitialized());
}

WorldScript::WorldScript(char const* name, std::vector<uint16> enabledHooks)
    : ScriptObject(name, WORLDHOOK_END)
{
    // If empty - enable all available hooks.
    if (enabledHooks.empty())
        for (uint16 i = 0; i < WORLDHOOK_END; ++i)
            enabledHooks.emplace_back(i);

    ScriptRegistry<WorldScript>::AddScript(this, std::move(enabledHooks));
}

template class AC_GAME_API ScriptRegistry<WorldScript>;
