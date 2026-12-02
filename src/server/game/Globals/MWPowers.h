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

#ifndef _MW_POWERS_H
#define _MW_POWERS_H

#include "Define.h"
#include "SharedDefines.h"
#include <string>

// MergedWorlds power types (E:\MW\SHARED.md section 11, MWDevNotes research 08 section 2.4): the registry of the power indexes past the stock seven,
// each game's own resource (8 Ragnarok SP, 9 City of Heroes endurance, 10-31 free; 7 is never assigned).  The source is MWPowerType.dbc, written
// by the converter and read by the client too: one row per index with its world, display divisor, bar colour, Lua token and English name.  The file
// is optional: without it, or when it has no usable row, the rows compiled in here (the same as the converter's) are used.  A row whose index is
// below 8 or above 31, or whose token is empty, is ignored with a log line.
//
// Loaded once at startup (LoadPowerTypes, after the DBC stores) and never changed after: every thread reads it with no lock.  It only names and
// places a power; nothing here gives any unit a maximum or regenerates anything (the owning module's work, research 08 sections 2.6 and 2.7)

struct MWPowerTypeInfo
{
    uint8 Power = 0;                // The index, POWER_EXT_START + 1 .. MAX_POWERS - 1
    uint8 World = 0;                // MWWorld (MWWorlds.h)
    uint32 Flags = 0;               // Reserved, 0
    uint32 DisplayDivisor = 1;      // What the client divides shown values by; never 0
    uint8 Red = 0;                  // The bar colour, 0-255
    uint8 Green = 0;
    uint8 Blue = 0;
    std::string Token;              // The Lua global name ("RO_SP"), never empty
    std::string Name;               // The English display name ("SP")
};

namespace MWPowers
{
    // Builds the registry from sMWPowerTypeStore or the compiled-in rows.  Called once at startup, after the DBC stores load
    void LoadPowerTypes();

    // The registry row of a power, nullptr for a stock power (0-6), index 7, an unassigned index or anything past MAX_POWERS
    MWPowerTypeInfo const* GetInfo(Powers power);

    // True for an index past the stock seven that has fields (7-31), assigned or not
    bool IsExtPower(Powers power);

    // The world a power belongs to: the registry's for an assigned index past the stock seven, MW_WORLD_AZEROTH for the stock seven and for any
    // index with no row
    uint8 GetWorld(Powers power);
}

#endif
