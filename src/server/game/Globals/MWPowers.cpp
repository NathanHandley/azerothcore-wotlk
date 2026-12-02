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

#include "MWPowers.h"
#include "DBCStores.h"
#include "Log.h"
#include "MWWorlds.h"
#include "Timer.h"
#include <algorithm>
#include <array>

namespace
{
    // One slot per power index; a slot whose Token is empty has no row.  Filled once by LoadPowerTypes at startup, before any map, session or
    // script thread runs, and never changed after
    std::array<MWPowerTypeInfo, MAX_POWERS> PowerTypes;

    // The rows used without MWPowerType.dbc: the converter's (MWPowerTypeDBC.AddRows) and the client's (WorldClient\MWPowers.cpp), kept the same
    struct DefaultPowerType
    {
        uint8 Power;
        uint8 World;
        uint8 Red;
        uint8 Green;
        uint8 Blue;
        char const* Token;
        char const* Name;
    };

    DefaultPowerType const DefaultPowerTypes[] =
    {
        { POWER_RO_SP,          MW_WORLD_MIDGARD,       48,  128, 255, "RO_SP",         "SP" },
        { POWER_COH_ENDURANCE,  MW_WORLD_PRIMAL_EARTH,  112, 216, 255, "COH_ENDURANCE", "Energy" },
    };

    // An index a registry row may name: past the stock seven and past index 7 (Lua's old "displayed power"), below MAX_POWERS
    bool IsAssignableIndex(uint32 power)
    {
        return power > uint32(POWER_EXT_START) && power < uint32(MAX_POWERS);
    }
}

void MWPowers::LoadPowerTypes()
{
    uint32 oldMSTime = getMSTime();

    for (MWPowerTypeInfo& info : PowerTypes)
        info = MWPowerTypeInfo();

    uint32 fileRows = 0;
    for (MWPowerTypeEntry const* entry : sMWPowerTypeStore)
    {
        if (!IsAssignableIndex(entry->ID))
        {
            LOG_ERROR("dbc", "MWPowerType.dbc row {} is not a power index from {} to {}, skipped", entry->ID, uint32(POWER_EXT_START) + 1, uint32(MAX_POWERS) - 1);
            continue;
        }
        if (!entry->Token || !*entry->Token)
        {
            LOG_ERROR("dbc", "MWPowerType.dbc row {} has an empty token, skipped", entry->ID);
            continue;
        }
        if (entry->World >= MAX_MW_WORLDS)
        {
            LOG_ERROR("dbc", "MWPowerType.dbc row {} has World {}, which is not under {}, skipped", entry->ID, entry->World, uint32(MAX_MW_WORLDS));
            continue;
        }

        MWPowerTypeInfo& info = PowerTypes[entry->ID];
        info.Power = uint8(entry->ID);
        info.World = uint8(entry->World);
        info.Flags = entry->Flags;
        info.DisplayDivisor = entry->DisplayDivisor ? entry->DisplayDivisor : 1;
        info.Red = uint8(std::min<uint32>(entry->Red, 255));
        info.Green = uint8(std::min<uint32>(entry->Green, 255));
        info.Blue = uint8(std::min<uint32>(entry->Blue, 255));
        info.Token = entry->Token;
        info.Name = entry->Name ? entry->Name : "";
        ++fileRows;
    }

    // No file, or no usable row in it: the compiled-in rows
    uint32 builtInRows = 0;
    if (!fileRows)
    {
        for (DefaultPowerType const& row : DefaultPowerTypes)
        {
            MWPowerTypeInfo& info = PowerTypes[row.Power];
            info.Power = row.Power;
            info.World = row.World;
            info.Red = row.Red;
            info.Green = row.Green;
            info.Blue = row.Blue;
            info.Token = row.Token;
            info.Name = row.Name;
            ++builtInRows;
        }
    }

    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds power types ({} from MWPowerType.dbc, {} built in) in {} ms", fileRows + builtInRows, fileRows,
        builtInRows, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

MWPowerTypeInfo const* MWPowers::GetInfo(Powers power)
{
    if (!IsAssignableIndex(uint32(power)))
        return nullptr;

    MWPowerTypeInfo const& info = PowerTypes[uint32(power)];
    return info.Token.empty() ? nullptr : &info;
}

bool MWPowers::IsExtPower(Powers power)
{
    return uint32(power) >= uint32(POWER_EXT_START) && uint32(power) < uint32(MAX_POWERS);
}

uint8 MWPowers::GetWorld(Powers power)
{
    MWPowerTypeInfo const* info = GetInfo(power);
    return info ? info->World : uint8(MW_WORLD_AZEROTH);
}
