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

#include "MWWorlds.h"
#include "DBCStores.h"
#include "Log.h"
#include "Timer.h"
#include <algorithm>
#include <array>
#include <vector>

namespace
{
    // One piece of the ID line with a single world: the rows' overlapping ranges flattened by the narrowest-wins rule
    struct WorldSegment
    {
        uint32 FirstID = 0;
        uint32 LastID = 0;
        uint8 World = MW_WORLD_AZEROTH;
    };

    // Per kind, sorted by FirstID, not overlapping, only worlds other than Azeroth.  Built once by LoadWorldIDRanges at startup, before any map,
    // session or script thread runs, and never changed after: every thread reads them with no lock
    std::array<std::vector<WorldSegment>, MAX_MW_WORLD_ID_KINDS> SegmentsByKind;

    // The modules' sweep checks (RegisterSweepCheck): filled while the scripts load, read only after
    std::vector<MWWorlds::SweepCheck> SweepChecks;

    struct WorldRangeRow
    {
        uint32 RowID = 0;
        uint32 FirstID = 0;
        uint32 LastID = 0;
        uint8 World = MW_WORLD_AZEROTH;
    };

    // The narrowest-wins rule over one kind's rows, flattened into segments
    std::vector<WorldSegment> BuildSegments(std::vector<WorldRangeRow> const& rows)
    {
        // Every place the answer can change: a range's first ID and the ID after its last
        std::vector<uint64> boundaries;
        for (WorldRangeRow const& row : rows)
        {
            boundaries.push_back(row.FirstID);
            boundaries.push_back(uint64(row.LastID) + 1);
        }
        std::sort(boundaries.begin(), boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

        std::vector<WorldSegment> segments;
        for (size_t i = 0; i + 1 < boundaries.size(); ++i)
        {
            uint64 first = boundaries[i];
            uint64 last = boundaries[i + 1] - 1;

            // The whole piece is inside or outside each range, so its first ID decides
            WorldRangeRow const* winner = nullptr;
            for (WorldRangeRow const& row : rows)
            {
                if (first < row.FirstID || first > row.LastID)
                    continue;
                if (!winner)
                {
                    winner = &row;
                    continue;
                }
                uint64 width = uint64(row.LastID) - row.FirstID;
                uint64 winnerWidth = uint64(winner->LastID) - winner->FirstID;
                if (width < winnerWidth || (width == winnerWidth && row.RowID > winner->RowID))
                    winner = &row;
            }
            if (!winner || winner->World == MW_WORLD_AZEROTH)
                continue;

            if (!segments.empty() && segments.back().World == winner->World && uint64(segments.back().LastID) + 1 == first)
                segments.back().LastID = uint32(last);
            else
                segments.push_back({ uint32(first), uint32(last), winner->World });
        }
        return segments;
    }

    uint8 FindWorld(std::vector<WorldSegment> const& segments, uint32 id)
    {
        auto itr = std::upper_bound(segments.begin(), segments.end(), id, [](uint32 value, WorldSegment const& segment) { return value < segment.FirstID; });
        if (itr == segments.begin())
            return MW_WORLD_AZEROTH;
        --itr;
        return id <= itr->LastID ? itr->World : uint8(MW_WORLD_AZEROTH);
    }
}

void MWWorlds::LoadWorldIDRanges()
{
    uint32 oldMSTime = getMSTime();

    std::array<std::vector<WorldRangeRow>, MAX_MW_WORLD_ID_KINDS> rowsByKind;
    uint32 count = 0;
    for (MWWorldIDRangeEntry const* entry : sMWWorldIDRangeStore)
    {
        if (entry->Kind >= MAX_MW_WORLD_ID_KINDS)
        {
            LOG_ERROR("dbc", "MWWorldIDRange.dbc row {} has an unknown Kind {}, skipped", entry->ID, entry->Kind);
            continue;
        }
        if (entry->World >= MAX_MW_WORLDS)
        {
            LOG_ERROR("dbc", "MWWorldIDRange.dbc row {} has World {}, which is not under {}, skipped", entry->ID, entry->World, uint32(MAX_MW_WORLDS));
            continue;
        }
        if (entry->FirstID > entry->LastID)
        {
            LOG_ERROR("dbc", "MWWorldIDRange.dbc row {} has FirstID {} above LastID {}, skipped", entry->ID, entry->FirstID, entry->LastID);
            continue;
        }
        rowsByKind[entry->Kind].push_back({ entry->ID, entry->FirstID, entry->LastID, uint8(entry->World) });
        ++count;
    }

    for (uint8 kind = 0; kind < MAX_MW_WORLD_ID_KINDS; ++kind)
        SegmentsByKind[kind] = BuildSegments(rowsByKind[kind]);

    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds world ID ranges ({} item and {} spell segments) in {} ms", count,
        SegmentsByKind[MW_WORLD_ID_KIND_ITEM_TEMPLATE].size(), SegmentsByKind[MW_WORLD_ID_KIND_SPELL].size(), GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

uint8 MWWorlds::GetItemWorld(uint32 itemEntry)
{
    return FindWorld(SegmentsByKind[MW_WORLD_ID_KIND_ITEM_TEMPLATE], itemEntry);
}

uint8 MWWorlds::GetSpellWorld(uint32 spellId)
{
    return FindWorld(SegmentsByKind[MW_WORLD_ID_KIND_SPELL], spellId);
}

char const* MWWorlds::GetWorldName(uint8 world)
{
    switch (world)
    {
        case MW_WORLD_AZEROTH:      return "Azeroth";
        case MW_WORLD_MIDGARD:      return "Midgard";
        case MW_WORLD_PRIMAL_EARTH: return "Primal Earth";
        case MW_WORLD_MERIDIAN59:   return "Meridian 59";
        case MW_WORLD_GUNBOUND:     return "GunBound";
        case MW_WORLD_NORRATH:      return "Norrath";
        default:                    return "Unknown";
    }
}

char const* MWWorlds::GetItemUseGroupName(uint8 world)
{
    return GetItemUseGroup(world) == MW_WORLD_AZEROTH ? "Azeroth or Norrath" : GetWorldName(world);
}

bool MWWorlds::IsItemUsableAnywhere(uint32 /*itemEntry*/)
{
    return false;
}

uint8 MWWorlds::GetBankWorld(uint8 world)
{
    return world == MW_WORLD_NORRATH ? uint8(MW_WORLD_AZEROTH) : world;
}

void MWWorlds::RegisterSweepCheck(SweepCheck const& check)
{
    SweepChecks.push_back(check);
}

std::vector<MWWorlds::SweepCheck> const& MWWorlds::GetSweepChecks()
{
    return SweepChecks;
}
