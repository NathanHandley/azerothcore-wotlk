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

#include "WhoListCacheMgr.h"
#include "AreaDefines.h"
#include "GuildMgr.h"
#include "MapWorlds.h"
#include "MWClasses.h"
#include "ObjectAccessor.h"
#include "ScriptMgr.h"
#include "World.h"
#include "WorldSessionMgr.h"

WhoListCacheMgr* WhoListCacheMgr::instance()
{
    static WhoListCacheMgr instance;
    return &instance;
}

void WhoListCacheMgr::Update()
{
    // clear current list
    _whoListStorage.clear();
    _whoListStorage.reserve(sWorldSessionMgr->GetPlayerCount() + 1);

    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
    {
        if (!player->FindMap() || player->GetSession()->PlayerLoading())
            continue;

        std::string playerName = player->GetName();
        std::wstring widePlayerName;

        if (!Utf8toWStr(playerName, widePlayerName))
            continue;

        wstrToLower(widePlayerName);

        std::string guildName = sGuildMgr->GetGuildNameById(player->GetGuildId());
        std::wstring wideGuildName;

        if (!Utf8toWStr(guildName, wideGuildName))
            continue;

        wstrToLower(wideGuildName);

        uint32 zoneId = (player->IsSpectator() ? AREA_DALARAN : player->GetZoneId());

        // MergedWorlds: the world the player is in and its classes there, from the game modules
        WhoListWorldInfo worldInfo;
        worldInfo.ZoneID = zoneId;
        if (player->IsSpectator() == false)
        {
            // MW-DEV chunk 18.31 (TODO T221): a map a module registered is in that world, named by its mw_world row (Primal Earth); a module's
            // hook may still name it (Norrath, Midgard: the same names).  Both tables never change after startup (MapWorlds is locked)
            uint8 const mapWorld = MapWorlds::GetWorldOfMap(player->GetMapId());
            if (mapWorld != MAP_WORLD_AZEROTH)
                if (MWWorldInfo const* mwWorld = sMWClassMgr->GetWorldInfo(mapWorld))
                    worldInfo.World = mwWorld->Name;
            sScriptMgr->OnPlayerWhoListInfo(player, worldInfo);
        }

        // MW-DEV chunk 18.31 (D745): the character's own roles, after the hook, so no module's identity changes them (research 18 R4.6).  The
        // world thread, as the rest of this rebuild: the map threads that change a class set are not running now (World::Update)
        worldInfo.PrimaryRole = player->GetRole();
        worldInfo.SecondaryRole = player->GetSecondaryRole();

        _whoListStorage.emplace_back(player->GetGUID(), player->GetTeamId(), player->GetSession()->GetSecurity(), player->GetLevel(),
            player->getClass(), player->getRace(),
            zoneId, player->getGender(), player->IsVisible(),
            widePlayerName, wideGuildName, playerName, guildName, worldInfo);
    }
}
