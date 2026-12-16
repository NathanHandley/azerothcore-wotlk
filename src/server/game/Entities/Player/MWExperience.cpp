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

// MergedWorlds Secondary experience feed (research 37, retuned by feed50: a flat SecondaryShare percent, same game only), the gate (37-E2) and the
// share math; the entry is Player::AwardBodyExperience: see MWExperience.h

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

void MWExperience::LogGate(char const* why) const
{
    LOG_INFO("server.loading", "Secondary experience feed ({}): SecondaryShare {}%, MaxLevelsPerAward {}, same game only (WoW and EverQuest count as "
        "one); {}", why, _config.secondaryShare, _config.maxLevelsPerAward, GateText());
    // 37-E2 (PLAN section 4): a forced gate is a test rig's, never a release's: one WARN at startup and every .reload config (designed; allow-core.txt)
    if (_config.enable == 2)
        LOG_WARN("server.loading", "Cross-world experience ({}): MW.Experience.Enable = 2 forces shares ON whether or not the Secondary experience "
            "pool is retired (test rigs only: with the pool alive a Secondary is paid twice)", why);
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
    if (!(in.sharePct > 0.0))
        return result;

    // feed50: a flat percent of what the Primary gained, base and job rounded apart, at least 1 each when its amount is > 0
    double const share = in.sharePct / 100.0;
    if (in.amount > 0.0)
        result.base = RoundCredit(share * in.amount, true);
    if (in.ownedProgress && in.jobAmount > 0.0)
        result.job = RoundCredit(share * in.jobAmount, true);

    // At most maxLevelsPerAward of one level of a stock class per award (D1947, kept by feed50 Q2); an owned class is capped by its module (LC-3)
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
