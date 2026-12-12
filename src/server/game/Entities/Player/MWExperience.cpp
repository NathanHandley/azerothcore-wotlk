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

// MergedWorlds cross-world experience, chunks 37-E1 (tables) and 37-E2 (the gate; the entry is Player::AwardBodyExperience): see MWExperience.h

#include "MWExperience.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Formulas.h"
#include "Log.h"
#include "MWClasses.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include <algorithm>
#include <cmath>

MWExperience* MWExperience::instance()
{
    static MWExperience instance;
    return &instance;
}

void MWExperience::LoadConfig()
{
    MWXPConfig config;

    int32 const enable = sConfigMgr->GetOption<int32>("MW.Experience.Enable", 1);
    if (enable < 0 || enable > 2)
        LOG_ERROR("server.loading", "MW.Experience.Enable = {} is not 0, 1 or 2; using 1", enable);
    else
        config.enable = uint8(enable);

    float const share = sConfigMgr->GetOption<float>("MW.Experience.SecondaryShare", 50.0f);
    if (!std::isfinite(share) || share < 0.0f || share > 100.0f)
        LOG_ERROR("server.loading", "MW.Experience.SecondaryShare = {} is not 0-100; using 50", share);
    else
        config.secondaryShare = share;

    float const maxLevels = sConfigMgr->GetOption<float>("MW.Experience.MaxLevelsPerAward", 0.5f);
    if (!std::isfinite(maxLevels) || maxLevels < 0.0f || maxLevels > 10.0f)
        LOG_ERROR("server.loading", "MW.Experience.MaxLevelsPerAward = {} is not 0-10; using 0.5", maxLevels);
    else
        config.maxLevelsPerAward = maxLevels;

    config.convert = sConfigMgr->GetOption<bool>("MW.Experience.Convert", true);
    config.logAwards = sConfigMgr->GetOption<bool>("MW.Experience.LogAwards", false);

    // Config only: the runtime state (37-E2's interlock) is not in MWXPConfig, so this assignment cannot clear it (design check S2)
    _config = config;
}

void MWExperience::DeclareSecondaryPoolRetired(char const* by)
{
    // First declaration wins and is logged; a repeat (every .reload config runs the module's OnAfterConfigLoad again) changes nothing
    if (_poolRetired.load(std::memory_order_acquire))
        return;
    _poolRetiredBy = (by && *by) ? by : "a module";
    _poolRetired.store(true, std::memory_order_release);
    LOG_INFO("server.loading", "Cross-world experience: {} declared the Secondary experience pool retired (37-E4); with MW.Experience.Enable 1 "
        "the Secondary and Bonus shares are ON", _poolRetiredBy);
}

std::string MWExperience::GateText() const
{
    if (_selfTestForce.load(std::memory_order_acquire))
        return "shares FORCED ON by a selftest";
    switch (_config.enable)
    {
        case 0:
            return "shares OFF (MW.Experience.Enable 0)";
        case 2:
            return "shares FORCED ON (MW.Experience.Enable 2: test rigs only)";
        default:
            break;
    }
    if (IsSecondaryPoolRetired())
        return Acore::StringFormat("shares ON (the Secondary pool was retired by {})", _poolRetiredBy);
    return "shares OFF, waiting for 37-E4 (the Secondary pool is not retired)";
}

double MWExperience::AzerothRow(uint8 level, float rate)
{
    if (!level || !(rate > 0.0f))
        return 0.0;
    // D1934: where a level-L character levels in 3.3.5: Outland's lowest creatures are 58 (Hellfire), Northrend's 68 (Borean Tundra)
    ContentLevels const band = level <= 57 ? CONTENT_1_60 : (level <= 67 ? CONTENT_61_70 : CONTENT_71_80);
    return double(Acore::XP::BaseGain(level, level, band)) * double(rate);
}

double MWExperience::ReadRow(MWXPTables const& tables, uint8 world, uint32 level, bool job)
{
    uint8 const tableWorld = TableWorld(world);
    uint8 const rowLevel = RowLevel(level);
    if (tableWorld >= MAX_MW_WORLDS || !rowLevel)
        return 0.0;
    MWXPWorldRows const& rows = tables.worlds[tableWorld];
    return job ? rows.job[rowLevel] : rows.base[rowLevel];
}

MWXPWorldSummary MWExperience::FinishWorldRows(MWXPWorldRows& rows, std::vector<MWXPOverride> const& overrides)
{
    MWXPWorldSummary summary;
    // The job values that came from the handler or an override row: the job line's anchors (job has its own fill, review S2)
    bool jobKnown[MW_XP_MAX_LEVEL + 1] = { };
    for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
    {
        if (rows.state[level] == MW_XP_ROW_BUILT && rows.base[level] > 0.0)
        {
            ++summary.built;
            if (rows.job[level] > 0.0)
                jobKnown[level] = true;
            else
                rows.job[level] = 0.0;
        }
        else
        {
            rows.base[level] = 0.0;
            rows.job[level] = 0.0;
            rows.state[level] = MW_XP_ROW_NONE;
        }
    }

    // An override row replaces the fields it gives for its level; a field of 0 is "not overridden" (review S2): base_xp 0 keeps the built (or,
    // after the fill below, the filled) base, job_xp 0 keeps the built (or filled) job.  Values are absolute, at current rates
    for (MWXPOverride const& row : overrides)
    {
        if (!row.level || row.level > MW_XP_MAX_LEVEL)
            continue;
        bool const setsBase = row.base > 0.0;
        bool const setsJob = row.job > 0.0;
        if (!setsBase && !setsJob)
        {
            ++summary.ignored;
            continue;
        }
        if (rows.state[row.level] == MW_XP_ROW_BUILT)
            --summary.built;
        if (setsBase)
            rows.base[row.level] = row.base;
        if (setsJob)
        {
            rows.job[row.level] = row.job;
            jobKnown[row.level] = true;
        }
        rows.state[row.level] = MW_XP_ROW_OVERRIDE;
        ++summary.overrides;
    }

    // D1933: a level with no base between two known ones takes the line between them (its job is filled on the job line below)
    uint8 first = 0;
    uint8 previous = 0;
    for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
    {
        if (!(rows.base[level] > 0.0))
            continue;
        if (!first)
            first = level;
        if (previous && level - previous > 1)
        {
            double const span = double(level - previous);
            for (uint8 hole = uint8(previous + 1); hole < level; ++hole)
            {
                double const t = double(hole - previous) / span;
                rows.base[hole] = rows.base[previous] + (rows.base[level] - rows.base[previous]) * t;
                // A job-only override row on a hole keeps its state (and its job)
                if (rows.state[hole] == MW_XP_ROW_NONE)
                    rows.state[hole] = MW_XP_ROW_FILLED;
                summary.filled.push_back(hole);
            }
        }
        previous = level;
    }
    summary.top = previous;

    // A level still without a base has no value (below the first known level or above the top): 0, no share (D1947).  A job-only override row
    // there stands for nothing
    for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
    {
        if (rows.base[level] > 0.0)
            continue;
        if (rows.state[level] == MW_XP_ROW_OVERRIDE)
        {
            --summary.overrides;
            ++summary.ignored;
        }
        rows.base[level] = 0.0;
        rows.job[level] = 0.0;
        rows.state[level] = MW_XP_ROW_NONE;
        jobKnown[level] = false;
    }

    // The job line (D1933 on its own anchors): a level with a base and no job of its own between two job anchors takes the line between them;
    // outside the anchors it stays 0
    uint8 previousJob = 0;
    for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
    {
        if (!jobKnown[level])
            continue;
        if (previousJob && level - previousJob > 1)
        {
            double const span = double(level - previousJob);
            for (uint8 hole = uint8(previousJob + 1); hole < level; ++hole)
                if (rows.base[hole] > 0.0)
                    rows.job[hole] = rows.job[previousJob] + (rows.job[level] - rows.job[previousJob]) * (double(hole - previousJob) / span);
        }
        previousJob = level;
    }

    // Below the first known level there is no neighbor to draw a line from: those levels stay 0, no share (D1947).  Above the top: not holes
    for (uint8 level = 1; level < first; ++level)
        summary.unfilled.push_back(level);

    return summary;
}

uint64 MWExperience::RoundCredit(double value, bool atLeastOne)
{
    if (!(value > 0.0))
        return 0;
    if (value >= 9.0e18)
        return uint64(9000000000000000000ULL);
    uint64 const rounded = uint64(std::llround(value));
    return (!rounded && atLeastOne) ? 1 : rounded;
}

MWXPShareResult MWExperience::ComputeShare(MWXPShareInput const& in)
{
    MWXPShareResult result;
    if (in.bodyBaseline > 0.0 && in.amount > 0.0)
        result.ke = in.amount / in.bodyBaseline;
    if (!(in.amount > 0.0) || !(in.sharePct > 0.0))
        return result;

    double const share = in.sharePct / 100.0;
    if (in.convert)
    {
        // A missing or zero baseline at L_b or L_credit gives no share (D1947)
        if (!(result.ke > 0.0))
            return result;
        result.base = RoundCredit(share * result.ke * in.classBase, in.classBase > 0.0);
        if (in.ownedProgress)
            result.job = RoundCredit(share * result.ke * in.classJob, in.classJob > 0.0);
    }
    else
    {
        // X11 rollback: SecondaryShare of the raw amount; a Ragnarok earner keeps its own base:job ratio (Rev 1, Lane RO answer 2)
        result.base = RoundCredit(share * in.amount, true);
        if (in.ownedProgress && in.classBase > 0.0)
            result.job = RoundCredit(share * in.amount * in.classJob / in.classBase, in.classJob > 0.0);
    }

    // At most maxLevelsPerAward of one level of a stock class per award (D1947); an owned class is capped by its module (LC-3)
    if (!in.ownedProgress && in.levelSpan && in.maxLevelsPerAward > 0.0f)
    {
        uint64 cap = uint64(double(in.levelSpan) * double(in.maxLevelsPerAward));
        if (!cap)
            cap = 1;
        if (result.base > cap)
        {
            result.base = cap;
            result.capped = true;
        }
    }
    return result;
}

bool MWExperience::BuildWorldRows(uint8 world, MWXPWorldRows& rows, std::vector<MWXPOverride> const& overrides) const
{
    rows = MWXPWorldRows();
    if (world >= MAX_MW_WORLDS || world == MW_WORLD_NORRATH)
        return false;

    if (world == MW_WORLD_AZEROTH)
    {
        float const rate = sWorld->getRate(RATE_XP_KILL);
        for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
        {
            double const value = AzerothRow(level, rate);
            if (value > 0.0)
            {
                rows.base[level] = value;
                rows.state[level] = MW_XP_ROW_BUILT;
            }
        }
        return true;
    }

    // Called with _buildLock held (Build, RebuildWorld): the handler must keep the LOCK CONTRACT in MWExperience.h (review S1)
    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
    {
        for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
        {
            double const base = handler->BuildExperienceBaseline(level, false);
            if (!std::isfinite(base) || !(base > 0.0))
                continue;
            double const job = handler->BuildExperienceBaseline(level, true);
            rows.base[level] = base;
            rows.job[level] = (std::isfinite(job) && job > 0.0) ? job : 0.0;
            rows.state[level] = MW_XP_ROW_BUILT;
        }
        return true;
    }

    // A world with no handler is built only when override rows name it
    return !overrides.empty();
}

namespace
{
    // "3 4 5 9" -> "3-5 9", at most 40 groups named, then " ..." when levels are left over (review S5)
    std::string LevelList(std::vector<uint8> const& levels)
    {
        std::string text;
        std::size_t groups = 0;
        std::size_t i = 0;
        for (; i < levels.size() && groups < 40; ++i, ++groups)
        {
            std::size_t j = i;
            while (j + 1 < levels.size() && levels[j + 1] == levels[j] + 1)
                ++j;
            if (!text.empty())
                text += ' ';
            text += j > i ? Acore::StringFormat("{}-{}", uint32(levels[i]), uint32(levels[j])) : Acore::StringFormat("{}", uint32(levels[i]));
            i = j;
        }
        if (i < levels.size())
            text += " ...";
        return text;
    }
}

std::string MWExperience::SummaryLine(uint8 world, MWXPWorldSummary const& summary, bool fromHandler, char const* why) const
{
    std::string line = Acore::StringFormat("Cross-world experience ({}): world {} ({}): ", why, uint32(world), MWWorlds::GetWorldName(world));
    std::string const ignored = summary.ignored ? Acore::StringFormat("; {} override rows set nothing (both fields 0, or only job_xp at a level "
        "with no base)", summary.ignored) : std::string();
    if (!summary.top)
    {
        // Review S3: Azeroth has no module to fill it later; with no rows there is no share for WoW or EverQuest classes
        if (world == MW_WORLD_AZEROTH)
            return line + Acore::StringFormat("no rows: Rate.XP.Kill is {}, so Azeroth and Norrath have no baseline and WoW and EverQuest classes take "
                "no share{}", sWorld->getRate(RATE_XP_KILL), ignored);
        return line + Acore::StringFormat("no rows yet ({} override rows; a module gives its rows through MWExperience::RebuildWorld){}", summary.overrides,
            ignored);
    }
    line += Acore::StringFormat("{} rows, top {}, holes {}, overrides {}", summary.built, uint32(summary.top), uint32(summary.filled.size()),
        summary.overrides);
    line += ignored;
    // Design check S5: the levels themselves only for a world whose formula or handler gave rows (an empty world is not a list of holes)
    if (fromHandler && !summary.filled.empty())
        line += Acore::StringFormat("; filled {}", LevelList(summary.filled));
    if (fromHandler && !summary.unfilled.empty())
        line += Acore::StringFormat("; no value (no share) {}", LevelList(summary.unfilled));
    return line;
}

void MWExperience::Swap(std::shared_ptr<MWXPTables const> tables)
{
    std::lock_guard<std::mutex> lock(_tablesLock);
    _tables = std::move(tables);
}

std::shared_ptr<MWXPTables const> MWExperience::GetTables() const
{
    std::lock_guard<std::mutex> lock(_tablesLock);
    return _tables;
}

double MWExperience::GetBaseline(uint8 world, uint32 level, bool job) const
{
    std::shared_ptr<MWXPTables const> tables = GetTables();
    return tables ? ReadRow(*tables, world, level, job) : 0.0;
}

void MWExperience::Build(char const* why, std::vector<std::string>* out)
{
    std::lock_guard<std::mutex> lock(_buildLock);
    uint32 const startMs = getMSTime();

    std::vector<MWXPOverride> overrides[MAX_MW_WORLDS];
    std::vector<std::string> lines;
    // Review S6: a query on a missing table aborts the worldserver (ER_NO_SUCH_TABLE is fatal in MySQLConnection), so the table is looked up
    // first (as LoadSpawnAstralExclusions and MapWorlds do).  Without it (world SQL rev_1797120000000000000.sql not applied) the build runs
    // without override rows and says so in one WARN line
    if (!WorldDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_world_xp_baseline'"))
    {
        std::string const missing = Acore::StringFormat("Cross-world experience ({}): the world table mw_world_xp_baseline is missing (world SQL "
            "rev_1797120000000000000.sql not applied): built without override rows", why);
        LOG_WARN("server.loading", "{}", missing); // not sql.sql: env confs route sql.sql at error level only (p1 M1)
        if (out)
            out->push_back(missing);
    }
    //                                                         0      1      2        3
    else if (QueryResult result = WorldDatabase.Query("SELECT world, level, base_xp, job_xp FROM mw_world_xp_baseline"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            MWXPOverride row;
            row.level = fields[1].Get<uint8>();
            row.base = fields[2].Get<double>();
            row.job = fields[3].Get<double>();
            if (world >= MAX_MW_WORLDS || !row.level || row.level > MW_XP_MAX_LEVEL || !std::isfinite(row.base) || !std::isfinite(row.job))
            {
                LOG_ERROR("sql.sql", "mw_world_xp_baseline: world {} level {}: no such world or level (1-{}) or not a number; skipped", uint32(world),
                    uint32(row.level), MW_XP_MAX_LEVEL);
                continue;
            }
            if (world == MW_WORLD_NORRATH)
            {
                LOG_ERROR("sql.sql", "mw_world_xp_baseline: world 5 level {}: Norrath reads Azeroth's rows (O-178); tune world 0; skipped", uint32(row.level));
                continue;
            }
            overrides[world].push_back(row);
        } while (result->NextRow());
    }

    std::shared_ptr<MWXPTables> tables = std::make_shared<MWXPTables>();
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
    {
        if (!BuildWorldRows(world, tables->worlds[world], overrides[world]))
            continue;
        tables->built[world] = true;
        MWXPWorldSummary const summary = FinishWorldRows(tables->worlds[world], overrides[world]);
        lines.push_back(SummaryLine(world, summary, summary.built > 0, why));
    }
    tables->built[MW_WORLD_NORRATH] = tables->built[MW_WORLD_AZEROTH];
    lines.push_back(Acore::StringFormat("Cross-world experience ({}): world 5 (Norrath) reads world 0's rows (O-178); tables built in {} ms; {}",
        why, GetMSTimeDiffToNow(startMs), GateText()));

    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        _overrides[world] = overrides[world];
    Swap(std::move(tables));

    for (std::string const& line : lines)
    {
        LOG_INFO("server.loading", "{}", line);
        if (out)
            out->push_back(line);
    }
    // 37-E2 (PLAN section 4): a forced gate is a test rig's, never a release's: one WARN at every build (designed; allow-core.txt)
    if (_config.enable == 2)
        LOG_WARN("server.loading", "Cross-world experience ({}): MW.Experience.Enable = 2 forces shares ON whether or not the Secondary experience "
            "pool is retired (test rigs only: with the pool alive a Secondary is paid twice)", why);
}

void MWExperience::RebuildWorld(uint8 world, char const* why)
{
    if (world >= MAX_MW_WORLDS)
        return;
    if (world == MW_WORLD_NORRATH)
    {
        LOG_INFO("server.loading", "Cross-world experience ({}): world 5 (Norrath) reads world 0's rows (O-178); nothing to rebuild", why);
        return;
    }

    std::lock_guard<std::mutex> lock(_buildLock);
    std::shared_ptr<MWXPTables const> current = GetTables();
    std::shared_ptr<MWXPTables> tables = current ? std::make_shared<MWXPTables>(*current) : std::make_shared<MWXPTables>();
    bool const built = BuildWorldRows(world, tables->worlds[world], _overrides[world]);
    tables->built[world] = built;
    std::string line;
    if (built)
    {
        MWXPWorldSummary const summary = FinishWorldRows(tables->worlds[world], _overrides[world]);
        line = SummaryLine(world, summary, summary.built > 0, why);
    }
    if (world == MW_WORLD_AZEROTH)
        tables->built[MW_WORLD_NORRATH] = built;
    Swap(std::move(tables));

    if (!line.empty())
        LOG_INFO("server.loading", "{}", line);
}
