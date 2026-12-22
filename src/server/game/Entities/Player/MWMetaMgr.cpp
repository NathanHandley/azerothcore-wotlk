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

// MergedWorlds Meta Progression, chunk M1-core: see MWMetaMgr.h

#include "MWMetaMgr.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <set>

namespace
{
    char const* const LOG_NAME = "server.mwmeta";

    // ------------------------------------------------------------------ stat registry (spec 6.1, research 36 R1; 30-M3b-core: the 128-slot register)

    // One row per registered id, written with its id (so a slipped row cannot shift the later ones; STAT_ROWS_IN_ORDER checks the order at compile
    // time): the name (logs, .mwmeta, M4b's notes), spec 6.1's Good sign, the unit kind and the world set (Lane slots64 PROPOSAL sections 1.1-1.3,
    // Integrator T1176; the ids 21, 23, 27 and 30 are free since T1192).  Any id not here (0, retired 16 and 24, free 21, 23, 27, 30, 57-63, 78-127)
    // is not a stat: GetMWMetaStatInfo answers nullptr
    struct MWMetaStatRow
    {
        uint8 id;
        MWMetaStatInfo info;
    };

    uint8 constexpr U_PCT = MW_META_STAT_UNIT_PCT;
    uint8 constexpr U_PTS = MW_META_STAT_UNIT_PTS;
    uint8 constexpr U_FLAT = MW_META_STAT_UNIT_FLAT;
    uint8 constexpr U_SEC = MW_META_STAT_UNIT_SEC;
    uint8 constexpr U_MECH = MW_META_STAT_UNIT_MECH;
    uint16 constexpr W_CORE = MW_META_WORLDS_CORE;                              // WoW, EQ
    uint16 constexpr W_CORE_COH = MW_META_WORLDS_CORE | MW_META_WORLD_COH;      // WoW, EQ, CoH
    uint16 constexpr W_CORE_RO = MW_META_WORLDS_CORE | MW_META_WORLD_RO;        // WoW, EQ, RO
    uint16 constexpr W_ALL = MW_META_WORLDS_ALL;                                // WoW, EQ, RO, CoH
    uint16 constexpr W_NONE = 0;                                                // registered, read by nothing

    MWMetaStatRow constexpr STAT_ROWS[] =
    {
        { MW_META_STAT_MAX_HEALTH_PCT,                  { "MaxHealthPct",               1, U_PCT,  W_CORE } },
        { MW_META_STAT_MAX_MANA_PCT,                    { "MaxManaPct",                 1, U_PCT,  W_CORE } },
        { MW_META_STAT_PHYSICAL_DAMAGE_PCT,             { "PhysicalDamagePct",          1, U_PCT,  W_CORE_COH } },
        { MW_META_STAT_MAGIC_DAMAGE_PCT,                { "MagicDamagePct",             1, U_PCT,  W_CORE_COH } },
        { MW_META_STAT_HEALING_DONE_PCT,                { "HealingDonePct",             1, U_PCT,  W_ALL } },
        { MW_META_STAT_DAMAGE_TAKEN_PCT,                { "DamageTakenPct",            -1, U_PCT,  W_CORE_COH } },
        { MW_META_STAT_CRIT_CHANCE_PTS,                 { "CritChancePts",              1, U_PTS,  W_CORE_COH } },
        { MW_META_STAT_ATTACK_SPEED_PCT,                { "AttackSpeedPct",             1, U_PCT,  W_CORE_RO } },
        { MW_META_STAT_CAST_TIME_PCT,                   { "CastTimePct",               -1, U_PCT,  W_ALL } },
        { MW_META_STAT_MOVE_SPEED_PCT,                  { "MoveSpeedPct",               1, U_PCT,  W_ALL } },
        { MW_META_STAT_HEALTH_REGEN_PCT,                { "HealthRegenPct",             1, U_PCT,  W_ALL } },
        { MW_META_STAT_POWER_REGEN_PCT,                 { "PowerRegenPct",              1, U_PCT,  W_ALL } },
        { MW_META_STAT_THREAT_PCT,                      { "ThreatPct",                  0, U_PCT,  W_NONE } },
        { MW_META_STAT_AVOIDANCE_PTS,                   { "AvoidancePts",               1, U_PTS,  W_NONE } },
        { MW_META_STAT_CONTROL_DURATION_PCT,            { "ControlDurationPct",        -1, U_PCT,  W_NONE } },
        { MW_META_STAT_PET_DAMAGE_PCT,                  { "PetDamagePct",               1, U_PCT,  W_ALL } },
        { MW_META_STAT_CLASS_SWITCH_CAST_PCT,           { "ClassSwitchCastPct",        -1, U_PCT,  W_NONE } },
        { MW_META_STAT_MINOR_SCALE_PCT,                 { "MinorScalePct",              1, U_PCT,  W_NONE } },
        { MW_META_STAT_ELEMENTAL_BALANCE,               { "ElementalBalance",           1, U_MECH, W_ALL } },
        { MW_META_STAT_UNSTABLE_COMPANION,              { "UnstableCompanion",          1, U_MECH, W_ALL } },
        { MW_META_STAT_RETRIBUTIVE_BLOCK,               { "RetributiveBlock",           1, U_MECH, W_ALL } },
        { MW_META_STAT_LUCKY_STRIKE,                    { "LuckyStrike",                1, U_MECH, W_ALL } },
        { MW_META_STAT_CLOSE_QUARTERS_CASTING,          { "CloseQuartersCasting",       1, U_MECH, W_ALL } },
        { MW_META_STAT_LINGERING_WOUNDS,                { "LingeringWounds",            1, U_MECH, W_ALL } },
        { MW_META_STAT_DESPERATE_CASTING,               { "DesperateCasting",           1, U_MECH, W_ALL } },
        { MW_META_STAT_MAX_HEALTH_FLAT,                 { "MaxHealthFlat",              1, U_FLAT, W_CORE } },
        { MW_META_STAT_MAX_HEALTH_PCT_COH,              { "MaxHealthPctCoH",            1, U_PCT,  MW_META_WORLD_COH } },
        { MW_META_STAT_MAX_MANA_FLAT,                   { "MaxManaFlat",                1, U_FLAT, W_CORE } },
        { MW_META_STAT_MAX_SP_PCT,                      { "MaxSPPct",                   1, U_PCT,  MW_META_WORLD_RO } },
        { MW_META_STAT_MAX_SP_FLAT,                     { "MaxSPFlat",                  1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_MAX_COH_POWER_FLAT,              { "MaxCoHPowerFlat",            1, U_FLAT, MW_META_WORLD_COH } },
        { MW_META_STAT_MAX_RAGE_ENERGY_RUNIC_FLAT,      { "MaxRageEnergyRunicFlat",     1, U_FLAT, MW_META_WORLD_WOW } },
        { MW_META_STAT_COMBAT_SKILL_COOLDOWN_PCT,       { "CombatSkillCooldownPct",    -1, U_PCT,  MW_META_WORLD_EQ } },
        { MW_META_STAT_RESTORATION_POWER_PCT,           { "RestorationPowerPct",        1, U_PCT,  W_ALL } },
        { MW_META_STAT_CRIT_DAMAGE_PCT,                 { "CritDamagePct",              1, U_PCT,  W_CORE_COH } },
        { MW_META_STAT_CRIT_CHANCE_TAKEN_PTS,           { "CritChanceTakenPts",        -1, U_PTS,  W_CORE_RO } },
        { MW_META_STAT_HIT_CHANCE_PTS,                  { "HitChancePts",               1, U_PTS,  W_CORE } },
        { MW_META_STAT_ACCURACY_PCT_COH,                { "AccuracyPctCoH",             1, U_PCT,  MW_META_WORLD_COH } },
        { MW_META_STAT_DEBUFF_RESIST_PTS,               { "DebuffResistPts",            1, U_PTS,  W_ALL } },
        { MW_META_STAT_ABILITY_COOLDOWN_PCT,            { "AbilityCooldownPct",        -1, U_PCT,  W_ALL } },
        { MW_META_STAT_TARGETED_EFFECT_DURATION_PCT,    { "TargetedEffectDurationPct",  1, U_PCT,  W_ALL } },
        { MW_META_STAT_PET_MAX_HEALTH_PCT,              { "PetMaxHealthPct",            1, U_PCT,  W_ALL } },
        { MW_META_STAT_PET_HEALTH_REGEN_PCT,            { "PetHealthRegenPct",          1, U_PCT,  W_ALL } },
        { MW_META_STAT_ABILITY_LINK_COOLDOWN_SEC,       { "AbilityLinkCooldownSec",    -1, U_SEC,  W_ALL } },
        { MW_META_STAT_RO_STR,                          { "RoStr",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_RO_AGI,                          { "RoAgi",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_RO_VIT,                          { "RoVit",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_RO_INT,                          { "RoInt",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_RO_DEX,                          { "RoDex",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_RO_LUK,                          { "RoLuk",                      1, U_FLAT, MW_META_WORLD_RO } },
        { MW_META_STAT_BLOOD_PACT,                      { "BloodPact",                  1, U_MECH, W_ALL } },
        { MW_META_STAT_FOCUSED_COMMANDER,               { "FocusedCommander",           1, U_MECH, W_ALL } },
        { MW_META_STAT_RECKLESS_SWINGS,                 { "RecklessSwings",             1, U_MECH, W_ALL } },
        { MW_META_STAT_CHANNELERS_FOCUS,                { "ChannelersFocus",            1, U_MECH, W_ALL } },
        { MW_META_STAT_LOCK_IN,                         { "LockIn",                     1, U_MECH, W_ALL } },
        { MW_META_STAT_MINDFUL_STEPS,                   { "MindfulSteps",               1, U_MECH, W_ALL } },
        { MW_META_STAT_ASTRAL_OSCILLATION,              { "AstralOscillation",          1, U_MECH, W_ALL } },
        { MW_META_STAT_SPREADING_MISERY,                { "SpreadingMisery",            1, U_MECH, W_ALL } },
        { MW_META_STAT_PUPPETMASTER,                    { "Puppetmaster",               1, U_MECH, W_ALL } },
        { MW_META_STAT_PROTECTIVE_INHERITANCE,          { "ProtectiveInheritance",      1, U_MECH, W_ALL } },
        { MW_META_STAT_ALL_FOR_OTHERS,                  { "AllForOthers",               1, U_MECH, W_ALL } },
        { MW_META_STAT_LIFE_SPLASH,                     { "LifeSplash",                 1, U_MECH, W_ALL } },
        { MW_META_STAT_EXCHANGE_SUFFERING,              { "ExchangeSuffering",          1, U_MECH, W_ALL } },
        { MW_META_STAT_IDENTITY_SYMBIOSIS,              { "IdentitySymbiosis",          1, U_MECH, W_ALL } },
    };

    // The rows in strictly rising id order, each id 1 .. MW_META_STAT_COUNT - 1, never a retired one (16, 24) nor a free one (21, 23, 27, 30)
    constexpr bool StatRowsInOrder()
    {
        uint32 last = 0;
        for (MWMetaStatRow const& row : STAT_ROWS)
        {
            if (row.id <= last || row.id >= MW_META_STAT_COUNT || row.id == 16 || row.id == 24 || row.id == 21 || row.id == 23 || row.id == 27 ||
                row.id == 30 || !row.info.name)
                return false;
            last = row.id;
        }
        return true;
    }
    static_assert(StatRowsInOrder(), "STAT_ROWS: one row per registered Meta stat id, in rising id order, no retired or free id");
    static_assert(std::size(STAT_ROWS) == 64, "the 128-slot register: 25 kept ids of 1-31 (16, 24 retired; 21, 23, 27, 30 free), 25 stats 32-56, 14 keystones 64-77");

    // The rows by id (0 everywhere else: name nullptr)
    struct MWMetaStatTable
    {
        MWMetaStatInfo byId[MW_META_STAT_COUNT];
        MWMetaStatTable()
        {
            for (MWMetaStatInfo& info : byId)
                info = { nullptr, 0, MW_META_STAT_UNIT_UNKNOWN, 0 };
            for (MWMetaStatRow const& row : STAT_ROWS)
                byId[row.id] = row.info;
        }
    };

    MWMetaStatTable const& StatTable()
    {
        static MWMetaStatTable const table;
        return table;
    }

    // ------------------------------------------------------------------ settings (the MWAbilityLink pattern)

    struct SettingDef
    {
        char const* name;       // after "MW.Meta."
        double def;
        double min;
        double max;
        bool isFloat;
        char const* unit;
    };

    SettingDef const SETTINGS[MWMetaMgr::SETTING_COUNT] =
    {
        { "Enable",             0,      0,  1,       false, "0 off (the default: going live is an explicit conf change), 1 on (only with a valid grid loaded)" },
        { "PvPScale",           1.0,    0,  2,       true,  "multiplier of every Meta total on a battleground or arena map (D1894)" },
        { "TestGrants",         0,      0,  1,       false, "0/1: .mwmeta grant and revoke allowed (test realms only, D1770)" },
        { "MaxPoints",          80,     1,  250,     false, "Meta Points of a copy when its Primary is at its world's top level (Primary only; floor(MaxPoints x level-ups / (top - 1)))" },
        { "SpecSwitchMs",       5000,   0,  60000,   false, "ms, the Meta spec switch channel" },
        { "SpecSwitchSpell",    0,      0,  1000000, false, "spell cast for the Meta spec switch, 0 none (a timer)" },
        { "ApplyIntervalMs",    2000,   0,  60000,   false, "ms between two applies of one player (0x56D)" },
        { "SourcePoints",       1,      0,  1,       false, "0/1: 1 pays the Meta Points of progress achievements (mw_meta_point_source), 0 pays no new one; what was paid counts on" },
    };

    struct SettingStore
    {
        std::atomic<double> values[MWMetaMgr::SETTING_COUNT];
        std::atomic<uint8> topLevel[MAX_MAP_WORLDS];    // MW.Meta.TopLevel.<world>, 0 = derived
        SettingStore()
        {
            for (uint32 i = 0; i < MWMetaMgr::SETTING_COUNT; ++i)
                values[i].store(SETTINGS[i].def);
            for (uint32 w = 0; w < MAX_MAP_WORLDS; ++w)
                topLevel[w].store(0);
        }
    };

    SettingStore& Store()
    {
        static SettingStore store;
        return store;
    }

    std::string FullKey(uint32 index)
    {
        return std::string("MW.Meta.") + SETTINGS[index].name;
    }

    std::string FormatValue(uint32 index, double value)
    {
        if (SETTINGS[index].isFloat)
            return Acore::StringFormat("{}", float(value));
        return Acore::StringFormat("{}", int64(std::llround(value)));
    }

    bool InRange(uint32 index, double value)
    {
        return value >= SETTINGS[index].min && value <= SETTINGS[index].max;
    }

    bool EqualsNoCase(std::string const& a, std::string const& b)
    {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
            [](char x, char y) { return std::tolower(uint8(x)) == std::tolower(uint8(y)); });
    }

    bool ParseNumber(std::string const& text, double& out)
    {
        char* end = nullptr;
        out = std::strtod(text.c_str(), &end);
        return !text.empty() && end && *end == '\0' && std::isfinite(out);
    }

    std::string WorldName(uint8 world)
    {
        if (MWWorldInfo const* info = sMWClassMgr->GetWorldInfo(world))
            return info->Name;
        return "?";
    }
}

MWMetaStatInfo const* GetMWMetaStatInfo(uint16 stat)
{
    if (stat >= MW_META_STAT_COUNT)
        return nullptr;
    MWMetaStatInfo const& info = StatTable().byId[stat];
    return info.name ? &info : nullptr;
}

// 30-M4b (plan metagrid 1.2, part 5's unit byte); 30-M3b-core (C0c): the registry's unit kind, 255 for an id it does not know
uint8 GetMWMetaStatUnit(uint16 stat)
{
    MWMetaStatInfo const* info = GetMWMetaStatInfo(stat);
    return info ? info->unit : uint8(MW_META_STAT_UNIT_UNKNOWN);
}

// The world bits of MWMeta.h are MWWorlds.h's world ids (a world set is bit 1 << MW_WORLD_*, as M4b's text masks)
static_assert(MW_META_WORLD_WOW == (1 << MW_WORLD_AZEROTH) && MW_META_WORLD_RO == (1 << MW_WORLD_MIDGARD) &&
    MW_META_WORLD_COH == (1 << MW_WORLD_PRIMAL_EARTH) && MW_META_WORLD_EQ == (1 << MW_WORLD_NORRATH), "MWMeta.h's world bits follow MWWorlds.h");

namespace
{
    // 30-M4b: a worlds mask (bit 1 << MW_WORLD_*, 0 every world).  Bits at or past MAX_MW_WORLDS are an error (with MAX_MW_WORLDS 16 and a uint16
    // column none can be set today; the test stays for a wider column).  Which worlds a stat is live in is the registry's (30-M3b C0c), not checked here
    void CheckMetaWorldsMask(uint16 worlds, std::string const& where, std::vector<std::string>& errors)
    {
        uint32 const mask = worlds;
        uint32 constexpr worldCount = uint32(MAX_MW_WORLDS);
        uint32 constexpr known = worldCount >= 32 ? 0xFFFFFFFFu : ((1u << (worldCount % 32)) - 1);
        if (mask & ~known)
            errors.push_back(Acore::StringFormat("{}: worlds 0x{:04X} has bits at or past world {} (MAX_MW_WORLDS)", where, mask, worldCount));
    }

    std::string MetaIdList(std::vector<uint16> const& ids)
    {
        std::string list;
        for (std::size_t i = 0; i < ids.size() && i < 20; ++i)
            list += (list.empty() ? "" : ", ") + std::to_string(ids[i]);
        if (ids.size() > 20)
            list += Acore::StringFormat(" and {} more", ids.size() - 20);
        return list;
    }
}

// ====================================================================== the grid

MWMetaNode const* MWMetaGrid::GetNode(uint16 id) const
{
    auto itr = nodes.find(id);
    return itr != nodes.end() ? &itr->second : nullptr;
}

void MWMetaGrid::LoadFromDB()
{
    *this = MWMetaGrid();

    //                                                        0        1
    if (QueryResult result = WorldDatabase.Query("SELECT version, name FROM mw_meta_grid WHERE id = 1"))
    {
        present = true;
        version = result->Fetch()[0].Get<uint32>();
        name = result->Fetch()[1].Get<std::string>();
    }

    // 30-M4b: x, y are SMALLINT (signed); role_mask, band new (display only)
    //                                                    0   1     2  3  4           5          6                7     8     9     10      11         12
    if (QueryResult result = WorldDatabase.Query("SELECT id, kind, x, y, start_role, world_tag, exclusive_group, cost, icon, name, flavor, role_mask, band FROM mw_meta_node"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWMetaNode node;
            node.id = fields[0].Get<uint16>();
            node.kind = fields[1].Get<uint8>();
            node.x = fields[2].Get<int16>();
            node.y = fields[3].Get<int16>();
            node.startRole = fields[4].Get<uint8>();
            node.worldTag = fields[5].Get<uint8>();
            node.exclusiveGroup = fields[6].Get<uint16>();
            node.cost = fields[7].Get<uint8>();
            node.icon = fields[8].Get<std::string>();
            node.name = fields[9].Get<std::string>();
            node.flavor = fields[10].Get<std::string>();
            node.roleMask = fields[11].Get<uint8>();
            node.band = fields[12].Get<uint8>();
            nodes[node.id] = std::move(node);
        } while (result->NextRow());
    }
    if (!nodes.empty() && !present)
        errors.push_back(Acore::StringFormat("{} nodes but no mw_meta_grid row with id 1 (the grid's version)", nodes.size()));
    if (!nodes.empty())
        present = true;

    // Edges: kept as read, checked by Validate, then stored both ways on the nodes.  30-M4b: and as a list with their drawing (shape, center)
    //                                                    0  1  2      3   4
    if (QueryResult result = WorldDatabase.Query("SELECT a, b, shape, cx, cy FROM mw_meta_edge ORDER BY a, b"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint16 const a = fields[0].Get<uint16>();
            uint16 const b = fields[1].Get<uint16>();
            ++edgeCount;
            if (a >= b)
            {
                errors.push_back(Acore::StringFormat("edge ({}, {}): a must be less than b", a, b));
                continue;
            }
            auto itrA = nodes.find(a);
            auto itrB = nodes.find(b);
            if (itrA == nodes.end() || itrB == nodes.end())
            {
                errors.push_back(Acore::StringFormat("edge ({}, {}): node {} does not exist", a, b, itrA == nodes.end() ? a : b));
                continue;
            }
            itrA->second.neighbors.push_back(b);
            itrB->second.neighbors.push_back(a);
            MWMetaEdge edge;
            edge.a = a;
            edge.b = b;
            edge.shape = fields[2].Get<uint8>();
            edge.cx = fields[3].Get<int16>();
            edge.cy = fields[4].Get<int16>();
            edges.push_back(edge);
        } while (result->NextRow());
    }

    //                                                    0     1    2     3      4
    if (QueryResult result = WorldDatabase.Query("SELECT node, idx, stat, value, flags FROM mw_meta_node_effect ORDER BY node, idx"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint16 const nodeId = fields[0].Get<uint16>();
            uint8 const idx = fields[1].Get<uint8>();
            MWMetaEffect effect;
            effect.stat = fields[2].Get<uint8>();
            effect.value = fields[3].Get<float>();
            effect.flags = fields[4].Get<uint8>();
            ++effectCount;
            auto itr = nodes.find(nodeId);
            if (itr == nodes.end())
            {
                errors.push_back(Acore::StringFormat("effect ({}, {}): node {} does not exist", nodeId, idx, nodeId));
                continue;
            }
            itr->second.effects.push_back(effect);
        } while (result->NextRow());
    }

    //                                                    0     1          2
    if (QueryResult result = WorldDatabase.Query("SELECT stat, max_total, min_total FROM mw_meta_cap"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWMetaCap cap;
            cap.hasMax = !fields[1].IsNull();
            cap.hasMin = !fields[2].IsNull();
            cap.maxTotal = cap.hasMax ? fields[1].Get<float>() : 0.0f;
            cap.minTotal = cap.hasMin ? fields[2].Get<float>() : 0.0f;
            caps[fields[0].Get<uint8>()] = cap;
        } while (result->NextRow());
    }

    // 30-M4b: the node texts (a row naming a missing node is an error, as an effect's) and the stat texts, in key order (stable pages)
    //                                                    0     1    2       3
    if (QueryResult result = WorldDatabase.Query("SELECT node, idx, worlds, text FROM mw_meta_node_text ORDER BY node, idx"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWMetaNodeText text;
            text.node = fields[0].Get<uint16>();
            text.idx = fields[1].Get<uint8>();
            text.worlds = fields[2].Get<uint16>();
            text.text = fields[3].Get<std::string>();
            if (nodes.find(text.node) == nodes.end())
            {
                errors.push_back(Acore::StringFormat("node text ({}, {}): node {} does not exist", text.node, text.idx, text.node));
                continue;
            }
            nodeTexts.push_back(std::move(text));
        } while (result->NextRow());
    }

    //                                                    0     1       2     3
    if (QueryResult result = WorldDatabase.Query("SELECT stat, worlds, name, format FROM mw_meta_stat_text ORDER BY stat, worlds"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWMetaStatText text;
            text.stat = fields[0].Get<uint8>();
            text.worlds = fields[1].Get<uint16>();
            text.name = fields[2].Get<std::string>();
            text.format = fields[3].Get<std::string>();
            statTexts.push_back(std::move(text));
        } while (result->NextRow());
    }

    //                                                    0   1
    if (QueryResult result = WorldDatabase.Query("SELECT id, max_held FROM mw_meta_group"))
    {
        do
        {
            MWMetaGroup group;
            group.id = result->Fetch()[0].Get<uint16>();
            group.maxHeld = result->Fetch()[1].Get<uint8>();
            group.hasRow = true;
            groups[group.id] = group;
        } while (result->NextRow());
    }

    for (auto& [id, node] : nodes)
    {
        std::sort(node.neighbors.begin(), node.neighbors.end());
        if (node.IsStart())
            starts.push_back(id);
    }
    std::sort(starts.begin(), starts.end());
}

void MWMetaGrid::Validate()
{
    if (!present)
        return;

    if (nodes.empty())
        errors.push_back("a mw_meta_grid row but no nodes");

    // Nodes: the id, the start's role, one node per cell, the effects
    std::map<std::pair<int16, int16>, uint16> cells;
    std::set<uint8> rolesWithStart;
    std::set<uint8> usedStats;                  // 30-M4b: the stats effects use, for the stat text note
    std::vector<uint16> startsWithEffects;      // 30-M4b notes
    std::vector<uint16> namesWithPipe;
    for (auto const& [id, node] : nodes)
    {
        if (id == 0)
            errors.push_back("node 0: id 0 is not a node (0 means none on the wire)");
        if (node.IsStart())
        {
            if (node.startRole == MW_ROLE_UNSET || node.startRole >= MAX_MW_ROLES)
                errors.push_back(Acore::StringFormat("node {}: a start node (kind 0) needs start_role 1-{}, has {}", id, MAX_MW_ROLES - 1, node.startRole));
            else
                rolesWithStart.insert(node.startRole);
        }
        else if (node.startRole != 0)
            errors.push_back(Acore::StringFormat("node {}: start_role {} on a node of kind {} (only a start node, kind 0, has a role)", id, node.startRole, node.kind));

        // One node per position (UNIQUE(x, y) in the table too; 30-M4b: signed world units)
        auto [cell, inserted] = cells.emplace(std::make_pair(node.x, node.y), id);
        if (!inserted)
            errors.push_back(Acore::StringFormat("nodes {} and {} are both at ({}, {})", std::min(id, cell->second), std::max(id, cell->second), node.x, node.y));

        if (node.IsStart() && !node.effects.empty())
            startsWithEffects.push_back(id);
        if (node.name.find('|') != std::string::npos)
            namesWithPipe.push_back(id);

        for (MWMetaEffect const& effect : node.effects)
        {
            usedStats.insert(effect.stat);
            if (!GetMWMetaStatInfo(effect.stat))
                errors.push_back(Acore::StringFormat("node {}: stat {} is not a registered Meta stat (1-77 but 16, 21, 23, 24, 27, 30 and 57-63)", id, effect.stat));
            if (!std::isfinite(effect.value))
                errors.push_back(Acore::StringFormat("node {}: stat {} has a value that is not a number", id, effect.stat));
            if (effect.flags & ~MW_META_EFFECT_KNOWN_FLAGS)
                errors.push_back(Acore::StringFormat("node {}: stat {} has unknown flags 0x{:02X}", id, effect.stat, effect.flags));
        }

        if (node.exclusiveGroup != 0 && groups.find(node.exclusiveGroup) == groups.end())
        {
            MWMetaGroup group;
            group.id = node.exclusiveGroup;
            groups[group.id] = group;
        }
    }

    if (!nodes.empty() && starts.empty())
        errors.push_back("no start node (kind 0)");

    // Every node reachable from some start
    if (!starts.empty())
    {
        std::set<uint16> seen(starts.begin(), starts.end());
        std::deque<uint16> queue(starts.begin(), starts.end());
        while (!queue.empty())
        {
            uint16 const id = queue.front();
            queue.pop_front();
            if (MWMetaNode const* node = GetNode(id))
                for (uint16 next : node->neighbors)
                    if (seen.insert(next).second)
                        queue.push_back(next);
        }
        std::vector<uint16> unreachable;
        for (auto const& [id, node] : nodes)
            if (!seen.count(id))
                unreachable.push_back(id);
        if (!unreachable.empty())
        {
            std::sort(unreachable.begin(), unreachable.end());
            std::string list;
            for (size_t i = 0; i < unreachable.size() && i < 20; ++i)
                list += (list.empty() ? "" : ", ") + std::to_string(unreachable[i]);
            if (unreachable.size() > 20)
                list += Acore::StringFormat(" and {} more", unreachable.size() - 20);
            errors.push_back(Acore::StringFormat("{} nodes are not reachable from any start node: {}", unreachable.size(), list));
        }
    }

    // 30-M4b: the edges' drawing (the engine reads a, b only)
    for (MWMetaEdge const& edge : edges)
    {
        if (edge.shape > MW_META_EDGE_SHAPE_MAX)
            errors.push_back(Acore::StringFormat("edge ({}, {}): shape {} (0 straight, 1 arc about the origin, 2 arc about cx, cy)", edge.a, edge.b, edge.shape));
        else if (edge.shape != MW_META_EDGE_SHAPE_ARC_CENTER && (edge.cx != 0 || edge.cy != 0))
            errors.push_back(Acore::StringFormat("edge ({}, {}): center ({}, {}) on shape {} (only shape 2 has a center)", edge.a, edge.b, edge.cx, edge.cy, edge.shape));
    }

    // 30-M4b: the texts.  The missing-node rows were refused by LoadFromDB; a missing stat text is a note (the client then shows "Meta stat <id>")
    for (MWMetaNodeText const& text : nodeTexts)
        CheckMetaWorldsMask(text.worlds, Acore::StringFormat("node text ({}, {})", text.node, text.idx), errors);
    std::set<uint8> statsWithText;
    std::vector<uint16> unregisteredTexts;
    std::vector<uint16> textsOutsideWorlds;     // 30-M3b-core (C0c; plan metagrid 1.2): a text for a world the stat's world set lacks
    for (MWMetaStatText const& text : statTexts)
    {
        MWMetaStatInfo const* info = GetMWMetaStatInfo(text.stat);
        if (text.stat == MW_META_STAT_NONE)
            errors.push_back(Acore::StringFormat("stat text (0, 0x{:04X}): stat 0 is not a stat", text.worlds));
        else if (!info)
            unregisteredTexts.push_back(text.stat);
        else if (text.worlds != 0 && (text.worlds & ~info->worlds) != 0)
            textsOutsideWorlds.push_back(text.stat);
        statsWithText.insert(text.stat);
        CheckMetaWorldsMask(text.worlds, Acore::StringFormat("stat text ({}, 0x{:04X})", text.stat, text.worlds), errors);
    }
    if (!unregisteredTexts.empty())
    {
        unregisteredTexts.erase(std::unique(unregisteredTexts.begin(), unregisteredTexts.end()), unregisteredTexts.end());
        notes.push_back(Acore::StringFormat("stat texts for stats the registry does not know (sent, never used until registered): {}", MetaIdList(unregisteredTexts)));
    }
    if (!textsOutsideWorlds.empty())
    {
        textsOutsideWorlds.erase(std::unique(textsOutsideWorlds.begin(), textsOutsideWorlds.end()), textsOutsideWorlds.end());
        notes.push_back(Acore::StringFormat("stat texts naming a world outside the stat's world set (the stat does nothing there): {}", MetaIdList(textsOutsideWorlds)));
    }
    // 30-M3b-core: effects on a registered stat that no engine reads (an empty world set: 13, 14, 15, 18, 19 today)
    std::vector<uint16> statsReadByNothing;
    for (uint8 stat : usedStats)
        if (MWMetaStatInfo const* info = GetMWMetaStatInfo(stat); info && info->worlds == 0)
            statsReadByNothing.push_back(stat);
    if (!statsReadByNothing.empty())
        notes.push_back(Acore::StringFormat("effects on stats no world reads yet (registered, no read site): {}", MetaIdList(statsReadByNothing)));
    std::vector<uint16> statsWithoutText;
    for (uint8 stat : usedStats)
        if (!statsWithText.count(stat))
            statsWithoutText.push_back(stat);
    if (!statsWithoutText.empty())
        notes.push_back(Acore::StringFormat("stats used by effects with no mw_meta_stat_text row (the client shows \"Meta stat <id> <value>\"): {}",
            MetaIdList(statsWithoutText)));
    std::sort(startsWithEffects.begin(), startsWithEffects.end());     // the node map is unordered
    std::sort(namesWithPipe.begin(), namesWithPipe.end());
    if (!startsWithEffects.empty())
        notes.push_back(Acore::StringFormat("start nodes with effect rows (start nodes carry no stats in the design): {}", MetaIdList(startsWithEffects)));
    if (!namesWithPipe.empty())
        notes.push_back(Acore::StringFormat("node names with '|' (their chat link can never validate): {}", MetaIdList(namesWithPipe)));

    // Caps and groups
    for (auto const& [stat, cap] : caps)
    {
        if (!GetMWMetaStatInfo(stat))
            errors.push_back(Acore::StringFormat("cap: stat {} is not a registered Meta stat", stat));
        if ((cap.hasMax && !std::isfinite(cap.maxTotal)) || (cap.hasMin && !std::isfinite(cap.minTotal)))
            errors.push_back(Acore::StringFormat("cap: stat {} has a bound that is not a number", stat));
        else if (cap.hasMax && cap.hasMin && cap.minTotal > cap.maxTotal)
            errors.push_back(Acore::StringFormat("cap: stat {} has min_total {} above max_total {}", stat, cap.minTotal, cap.maxTotal));
    }
    std::vector<uint16> groupsWithoutRow;
    for (auto const& [id, group] : groups)
    {
        if (id == 0)
            errors.push_back("group 0: id 0 means no group");
        if (group.hasRow && group.maxHeld == 0)
            errors.push_back(Acore::StringFormat("group {}: max_held 0 (at least 1)", id));
        if (!group.hasRow)
            groupsWithoutRow.push_back(id);
    }
    if (!groupsWithoutRow.empty())
    {
        std::string list;
        for (uint16 id : groupsWithoutRow)
            list += (list.empty() ? "" : ", ") + std::to_string(id);
        notes.push_back(Acore::StringFormat("exclusive groups with no mw_meta_group row hold at most {} node: {}", MW_META_GROUP_DEFAULT_MAX_HELD, list));
    }

    // Roles without a start: allowed (the grid decides which roles enter), noted
    std::string missing;
    for (uint8 role = MW_ROLE_UNSET + 1; role < MAX_MW_ROLES; ++role)
        if (!rolesWithStart.count(role))
            missing += (missing.empty() ? "" : ", ") + std::to_string(role);
    if (!nodes.empty() && !missing.empty())
        notes.push_back(Acore::StringFormat("no start node for role {}: a character of that role has no entry point", missing));
}

std::string MWMetaGrid::Summary() const
{
    if (!present)
        return "no grid (no mw_meta_grid row, no nodes)";

    std::map<uint8, uint32> startsByRole;
    for (uint16 id : starts)
        if (MWMetaNode const* node = GetNode(id))
            ++startsByRole[node->startRole];
    std::string roles;
    for (auto const& [role, count] : startsByRole)
        roles += Acore::StringFormat("{}{}{}", roles.empty() ? "" : " ", role, count > 1 ? Acore::StringFormat("x{}", count) : std::string());

    return Acore::StringFormat("grid v{} '{}': {} nodes, {} start nodes (roles {}), {} edges, {} effects, {} caps, {} groups, {} node texts, {} stat texts: {}",
        version, name, nodes.size(), starts.size(), roles.empty() ? "-" : roles, edgeCount, effectCount, caps.size(), groups.size(), nodeTexts.size(), statTexts.size(),
        errors.empty() ? std::string("valid") : Acore::StringFormat("{} errors", errors.size()));
}

// ====================================================================== the manager

MWMetaMgr* MWMetaMgr::instance()
{
    static MWMetaMgr instance;
    return &instance;
}

void MWMetaMgr::LoadFromDB()
{
    uint32 const oldMSTime = getMSTime();

    _grid.LoadFromDB();
    _grid.Validate();

    if (!_grid.present)
        LOG_INFO(LOG_NAME, "Meta Progression: {}: it stays off", _grid.Summary());
    else
    {
        for (std::string const& error : _grid.errors)
            LOG_ERROR(LOG_NAME, "Meta Progression grid error: {}", error);
        for (std::string const& note : _grid.notes)
            LOG_INFO(LOG_NAME, "Meta Progression grid: {}", note);
        if (_grid.errors.empty())
            LOG_INFO(LOG_NAME, "Meta Progression: {}", _grid.Summary());
        else
            LOG_ERROR(LOG_NAME, "Meta Progression: {}: Meta Progression is off until the grid is fixed and the server restarted", _grid.Summary());
    }
    LOG_INFO(LOG_NAME, "Meta Progression top levels: {}", DescribeTopLevels());
    LoadPointSources();

    // 30-M4 (review S3): SMSG_MW_META_GRID's pages, once per grid load (this is the only load: .mwmeta check never replaces the running grid).  A
    // grid that is off still gets its pages built; the handlers send none while Meta Progression is off
    std::size_t pageCount = 0;
    std::size_t pageBytes = 0;
    for (uint8 part = 0; part < MW_META_GRID_PART_COUNT; ++part)
    {
        BuildGridPages(part, _gridPages[part]);
        for (WorldPacket const& page : _gridPages[part])
        {
            ++pageCount;
            pageBytes += page.size();
        }
    }
    LOG_INFO(LOG_NAME, "Meta Progression grid v{}: {} SMSG_MW_META_GRID pages built, {} bytes", _grid.version, pageCount, pageBytes);
    LOG_INFO("server.loading", ">> Loaded the Meta Progression grid in {} ms", GetMSTimeDiffToNow(oldMSTime));
}

std::vector<WorldPacket> const& MWMetaMgr::GetGridPages(uint8 part) const
{
    static std::vector<WorldPacket> const none;
    return part < MW_META_GRID_PART_COUNT ? _gridPages[part] : none;
}

// ====================================================================== the grid on the wire (30-M4; spec 8.2)

void MWMetaMgr::BuildGridPages(uint8 part, std::vector<WorldPacket>& pages) const
{
    pages.clear();
    if (part >= MW_META_GRID_PART_COUNT || part == MW_META_GRID_PART_VIEW)
        return;

    // The nodes in id order (the map is unordered): the pages and their index are the same for every client of this grid
    std::vector<uint16> ids;
    ids.reserve(_grid.nodes.size());
    for (auto const& [id, node] : _grid.nodes)
        ids.push_back(id);
    std::sort(ids.begin(), ids.end());

    // Content-free (plan A3 risk 17, risk 19): every field goes as the table holds it, none is read here; kind, worldTag and exclusiveGroup are
    // sent even when the design leaves them 0 or 255.  An effect's stat id is a uint16 (Integrator T1168/T1169: the vector grows past 32, to 128 in
    // 30-M3b, with no change of this layout).  30-M4b: version 3 (plan metagrid 1.4 and 7; the byte layouts are in the M4b NOTES)
    std::vector<ByteBuffer> items;
    switch (part)
    {
        case MW_META_GRID_PART_NODES:
            // u16 id, u8 kind, i16 x, i16 y, u8 startRole, u8 worldTag, u16 exclusiveGroup, u8 cost, u8 roleMask, u8 band, u8 effectCount,
            // effectCount x (u16 stat, float value, u8 flags): 15 + 7 n bytes
            for (uint16 id : ids)
            {
                MWMetaNode const& node = _grid.nodes.at(id);
                uint8 const effectCount = uint8(std::min<std::size_t>(node.effects.size(), 255));
                ByteBuffer item(15 + std::size_t(effectCount) * 7);
                item << uint16(node.id) << uint8(node.kind) << int16(node.x) << int16(node.y) << uint8(node.startRole) << uint8(node.worldTag)
                    << uint16(node.exclusiveGroup) << uint8(node.cost) << uint8(node.roleMask) << uint8(node.band) << uint8(effectCount);
                for (uint8 i = 0; i < effectCount; ++i)
                    item << uint16(node.effects[i].stat) << float(node.effects[i].value) << uint8(node.effects[i].flags);
                items.push_back(std::move(item));
            }
            break;
        case MW_META_GRID_PART_EDGES:
            // Each edge once, as stored (a < b), in (a, b) order (the loader's ORDER BY): u16 a, u16 b, u8 shape, then i16 cx, i16 cy only for shape 2
            // (5 or 9 bytes)
            for (MWMetaEdge const& edge : _grid.edges)
            {
                bool const center = edge.shape == MW_META_EDGE_SHAPE_ARC_CENTER;
                ByteBuffer item(center ? 9 : 5);
                item << uint16(edge.a) << uint16(edge.b) << uint8(edge.shape);
                if (center)
                    item << int16(edge.cx) << int16(edge.cy);
                items.push_back(std::move(item));
            }
            break;
        case MW_META_GRID_PART_STRINGS:
            // One item per node (id = node id).  The table's column sizes bound them (icon 96, name 48, flavor 160 characters); each a C string
            for (uint16 id : ids)
            {
                MWMetaNode const& node = _grid.nodes.at(id);
                ByteBuffer item(5 + node.icon.size() + node.name.size() + node.flavor.size());
                item << uint16(id) << node.icon << node.name << node.flavor;
                items.push_back(std::move(item));
            }
            break;
        case MW_META_GRID_PART_PINS:
            // TODO(30-M13): the astral sources (mw_meta_point_source) and their pins: count x (uint16 id, uint8 kind, uint8 points, uint8 flags,
            // uint16 mapId, float x, float y, string name).  None yet: one empty page
            break;
        case MW_META_GRID_PART_STAT_TEXT:
            // 30-M4b: one item per mw_meta_stat_text row, (stat, worlds) order: u16 stat, u16 worlds, u8 unit (GetMWMetaStatUnit), i8 good (the
            // registry's; 0 for a stat it lacks), C-string name, C-string format
            for (MWMetaStatText const& text : _grid.statTexts)
            {
                MWMetaStatInfo const* info = GetMWMetaStatInfo(text.stat);
                ByteBuffer item(8 + text.name.size() + text.format.size());
                item << uint16(text.stat) << uint16(text.worlds) << uint8(GetMWMetaStatUnit(text.stat)) << int8(info ? info->good : 0) << text.name
                    << text.format;
                items.push_back(std::move(item));
            }
            break;
        case MW_META_GRID_PART_NODE_TEXT:
            // 30-M4b: one item per mw_meta_node_text row, (node, idx) order: u16 node, u8 idx, u16 worlds, C-string text (VARCHAR(1024), at most 4 KB
            // in UTF-8: one item is always under the page's byte limit)
            for (MWMetaNodeText const& text : _grid.nodeTexts)
            {
                ByteBuffer item(6 + text.text.size());
                item << uint16(text.node) << uint8(text.idx) << uint16(text.worlds) << text.text;
                items.push_back(std::move(item));
            }
            break;
        default:
            break;
    }

    uint16 const total = uint16(std::min<std::size_t>(items.size(), 0xFFFF));
    uint16 index = 0;
    do
    {
        WorldPacket page(SMSG_MW_META_GRID, MW_META_GRID_PAGE_HEADER_BYTES + MW_META_GRID_PAGE_BYTES);
        page << uint8(MW_META_WIRE_VERSION) << uint32(_grid.version) << uint8(part) << uint16(index) << uint16(total);
        uint32 count = 0;
        std::size_t body = 0;
        while (index < total && count < MW_META_GRID_PAGE_ITEMS && (count == 0 || body + items[index].size() <= MW_META_GRID_PAGE_BYTES))
        {
            page.append(items[index]);
            body += items[index].size();
            ++index;
            ++count;
        }
        pages.push_back(std::move(page));
    } while (index < total);
}

bool MWMetaMgr::IsEnabled() const
{
    return GetInt(SETTING_ENABLE) != 0 && _grid.IsValid();
}

uint8 MWMetaMgr::GetTopLevel(uint8 world) const
{
    if (world < MAX_MAP_WORLDS)
        if (uint8 level = Store().topLevel[world].load())
            return level;
    if (uint8 level = sMWClassMgr->GetWorldPlayMaxLevel(world))
        return level;
    if (uint8 level = sMWClassMgr->GetWorldMaxLevel(world))
        return level;
    return uint8(std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), 255));
}

bool MWMetaMgr::IsTopLevelSet(uint8 world) const
{
    return world < MAX_MAP_WORLDS && Store().topLevel[world].load() != 0;
}

std::string MWMetaMgr::DescribeTopLevels() const
{
    std::string line;
    for (uint8 world = 0; world < MAX_MAP_WORLDS; ++world)
    {
        if (!sMWClassMgr->GetWorldInfo(world))
            continue;
        line += Acore::StringFormat("{}world {} {} {} ({})", line.empty() ? "" : ", ", world, WorldName(world), GetTopLevel(world),
            IsTopLevelSet(world) ? "MW.Meta.TopLevel" : "derived");
    }
    return line.empty() ? std::string("no worlds") : line;
}

// ====================================================================== a class's progress (30-M2a-2)

// Level-ups (Nathan 2026-12-15): the first point comes at level 2, MaxPoints at the top
void MWMetaMgr::GetDefaultMetaProgress(MWClassRecordRow const& row, uint16& num, uint16& den) const
{
    uint8 const top = GetTopLevel(row.world);
    if (top <= 1)
    {
        num = 0;
        den = 0;
        return;
    }
    uint16 const level = uint16(std::min<uint8>(std::max<uint8>(row.peakLevel, row.level), top));
    den = uint16(top - 1);
    num = level > 0 ? uint16(level - 1) : uint16(0);
}

void MWMetaMgr::GetMetaProgressFor(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const
{
    num = 0;
    den = 0;
    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(row.world))
        handler->GetMetaProgress(player, row, num, den);
    else
        GetDefaultMetaProgress(row, num, den);
}

uint16 MWMetaMgr::GetMaxPoints() const
{
    return uint16(std::clamp<int32>(GetInt(SETTING_MAX_POINTS), 0, 0xFFFF));
}

uint16 MWMetaMgr::PointsFor(uint16 num, uint16 den) const
{
    if (den == 0)
        return 0;
    uint32 const maxPoints = GetMaxPoints();
    return uint16(maxPoints * uint32(std::min(num, den)) / uint32(den));
}

// Spec 8.1 nextAt: floor(MaxPoints x num / den) > points  <=>  num >= ceil((points + 1) x den / MaxPoints)
uint16 MWMetaMgr::GetNextAt(uint16 points, uint16 den) const
{
    uint32 const maxPoints = GetMaxPoints();
    if (den == 0 || maxPoints == 0 || uint32(points) >= maxPoints)
        return 0;
    uint64 const next = (uint64(points + 1) * den + maxPoints - 1) / maxPoints;
    return next > den ? 0 : uint16(next);
}

// The handler's default (MWClasses.h): defined here beside the rule it answers with.  num / den: level-ups gained / level-ups to the top of the path
void MWClassWorldHandler::GetMetaProgress(Player const* /*player*/, MWClassRecordRow const& row, uint16& num, uint16& den) const
{
    sMWMetaMgr->GetDefaultMetaProgress(row, num, den);
}

// ====================================================================== the point sources (T1290)

void MWMetaMgr::LoadPointSources()
{
    std::map<uint16, MWMetaPointSource> sources;
    uint32 points = 0;
    // The core's own update makes the table (empty) and the converter fills it; asked first, so a database without it is a line and not a crash
    if (WorldDatabase.Query("SHOW TABLES LIKE 'mw_meta_point_source'"))
    {
        if (QueryResult result = WorldDatabase.Query("SELECT id, kind, world, class_level, points, achievement, name FROM mw_meta_point_source ORDER BY id"))
        {
            do
            {
                Field* fields = result->Fetch();
                MWMetaPointSource source;
                source.id = fields[0].Get<uint16>();
                uint8 const kind = fields[1].Get<uint8>();
                source.world = fields[2].Get<uint8>();
                source.classLevel = fields[3].Get<uint8>();
                source.points = fields[4].Get<uint8>();
                source.achievement = fields[5].Get<uint16>();
                source.name = fields[6].Get<std::string>();
                char const* refusal = nullptr;
                if (source.id == 0 || source.id > 255)
                    refusal = "its id is not 1-255";
                else if (kind != MW_META_SOURCE_KIND_LEVEL)
                    refusal = "only kind 1 (a class level milestone) is built";
                else if (!sMWClassMgr->GetWorldInfo(source.world))
                    refusal = "no such world";
                else if (source.classLevel < 2 || source.points == 0)
                    refusal = "a class level below 2, or no points";
                if (refusal)
                {
                    LOG_ERROR(LOG_NAME, "Meta Progression point source {} (kind {}, world {}, class level {}, points {}): {}: skipped", source.id, uint32(kind),
                        uint32(source.world), uint32(source.classLevel), uint32(source.points), refusal);
                    continue;
                }
                points += source.points;
                sources[source.id] = source;
            } while (result->NextRow());
        }
    }
    _pointSources = std::move(sources);
    if (_pointSources.empty())
        LOG_ERROR(LOG_NAME, "Meta Progression: mw_meta_point_source is missing or empty (the converter writes it): no Meta Points from progress achievements are paid; "
            "those already paid count on");
    else
        LOG_INFO(LOG_NAME, "Meta Progression point sources: {}, {} points", _pointSources.size(), points);
}

MWMetaPointSource const* MWMetaMgr::GetPointSource(uint16 id) const
{
    auto itr = _pointSources.find(id);
    return itr != _pointSources.end() ? &itr->second : nullptr;
}

// ====================================================================== settings

void MWMetaMgr::LoadSettings(bool reload)
{
    // T1290: the levels are data; at startup the table is read with the grid (LoadFromDB, after the worlds)
    if (reload)
        LoadPointSources();

    SettingStore& store = Store();
    std::string summary;
    for (uint32 i = 0; i < SETTING_COUNT; ++i)
    {
        SettingDef const& def = SETTINGS[i];
        std::string const key = FullKey(i);
        double value = def.isFloat ? double(sConfigMgr->GetOption<float>(key, float(def.def), false)) :
            double(sConfigMgr->GetOption<int32>(key, int32(def.def), false));
        if (!InRange(i, value))
        {
            double const clamped = std::clamp(value, def.min, def.max);
            LOG_ERROR("server.loading", "{} = {} is outside {} - {}: read as {}", key, FormatValue(i, value), FormatValue(i, def.min),
                FormatValue(i, def.max), FormatValue(i, clamped));
            value = clamped;
        }
        store.values[i].store(value);
        summary += Acore::StringFormat("{}{} {}", summary.empty() ? "" : ", ", def.name, FormatValue(i, value));
    }
    for (uint32 world = 0; world < MAX_MAP_WORLDS; ++world)
    {
        int32 level = sConfigMgr->GetOption<int32>(Acore::StringFormat("MW.Meta.TopLevel.{}", world), 0, false);
        if (level < 0 || level > 255)
        {
            LOG_ERROR("server.loading", "MW.Meta.TopLevel.{} = {} is outside 0 - 255: read as 0 (derived)", world, level);
            level = 0;
        }
        store.topLevel[world].store(uint8(level));
        if (level)
            summary += Acore::StringFormat(", TopLevel.{} {}", world, level);
    }
    LOG_INFO("server.loading", "MW.Meta ({}): {}", reload ? "reload" : "startup", summary);
}

int32 MWMetaMgr::GetInt(Setting setting) const
{
    return int32(std::llround(Store().values[setting].load()));
}

float MWMetaMgr::GetFloat(Setting setting) const
{
    return float(Store().values[setting].load());
}

std::vector<std::string> MWMetaMgr::DescribeSettings() const
{
    std::vector<std::string> lines;
    for (uint32 i = 0; i < SETTING_COUNT; ++i)
        lines.push_back(Acore::StringFormat("{} = {}    # {}", FullKey(i), FormatValue(i, Store().values[i].load()), SETTINGS[i].unit));
    for (uint8 world = 0; world < MAX_MAP_WORLDS; ++world)
        if (sMWClassMgr->GetWorldInfo(world) || IsTopLevelSet(world))
            lines.push_back(Acore::StringFormat("MW.Meta.TopLevel.{} = {}    # {}: 0 derived (now {})", world, uint32(Store().topLevel[world].load()),
                WorldName(world), GetTopLevel(world)));
    return lines;
}

bool MWMetaMgr::TuneSetting(std::string const& key, std::string const& value, std::string& reply)
{
    std::string name = key;
    std::string const prefix = "MW.Meta.";
    if (name.size() > prefix.size() && EqualsNoCase(name.substr(0, prefix.size()), prefix))
        name = name.substr(prefix.size());

    double parsed = 0.0;
    std::string const topPrefix = "TopLevel.";
    if (name.size() > topPrefix.size() && EqualsNoCase(name.substr(0, topPrefix.size()), topPrefix))
    {
        double world = 0.0;
        if (!ParseNumber(name.substr(topPrefix.size()), world) || world < 0 || world >= MAX_MAP_WORLDS || world != std::floor(world))
        {
            reply = Acore::StringFormat("'{}' is not a world 0-{}", name.substr(topPrefix.size()), MAX_MAP_WORLDS - 1);
            return false;
        }
        if (!ParseNumber(value, parsed) || parsed < 0 || parsed > 255)
        {
            reply = Acore::StringFormat("MW.Meta.TopLevel.{} must be 0 - 255 (0 derived)", uint32(world));
            return false;
        }
        Store().topLevel[uint32(world)].store(uint8(std::llround(parsed)));
        LOG_INFO(LOG_NAME, ".mwmeta tune: MW.Meta.TopLevel.{} = {} (running value; top level now {})", uint32(world), std::llround(parsed),
            GetTopLevel(uint8(world)));
        reply = Acore::StringFormat("MW.Meta.TopLevel.{} = {} (top level now {})", uint32(world), std::llround(parsed), GetTopLevel(uint8(world)));
        return true;
    }

    for (uint32 i = 0; i < SETTING_COUNT; ++i)
    {
        if (!EqualsNoCase(SETTINGS[i].name, name))
            continue;
        if (!ParseNumber(value, parsed))
        {
            reply = Acore::StringFormat("'{}' is not a number", value);
            return false;
        }
        if (!SETTINGS[i].isFloat)
            parsed = double(std::llround(parsed));
        if (!InRange(i, parsed))
        {
            reply = Acore::StringFormat("{} must be {} - {}", FullKey(i), FormatValue(i, SETTINGS[i].min), FormatValue(i, SETTINGS[i].max));
            return false;
        }
        Store().values[i].store(parsed);
        LOG_INFO(LOG_NAME, ".mwmeta tune: {} = {} (running value)", FullKey(i), FormatValue(i, parsed));
        reply = Acore::StringFormat("{} = {}", FullKey(i), FormatValue(i, parsed));
        return true;
    }
    reply = Acore::StringFormat("no setting '{}' (.mwmeta tune lists them)", key);
    return false;
}

// ======================================================================================================================================================
// MW-DEV 36-X4 (research 36 D1707): the mechanic registry (MWMetaMgr.h).  Written on the world thread with the maps idle, read after: no lock
// ======================================================================================================================================================

namespace
{
    std::map<std::pair<uint8, std::string>, int32, std::less<>> s_mechanicParams;
    std::unordered_map<uint32, uint8> s_mechanicSpells;
}

void MWMetaMechanics::Clear()
{
    s_mechanicParams.clear();
    s_mechanicSpells.clear();
}

void MWMetaMechanics::SetParam(uint8 stat, std::string const& name, int32 value)
{
    s_mechanicParams[std::make_pair(stat, name)] = value;
}

bool MWMetaMechanics::HasMechanicParam(uint8 stat, std::string_view name)
{
    return s_mechanicParams.find(std::make_pair(stat, std::string(name))) != s_mechanicParams.end();
}

int32 MWMetaMechanics::GetMechanicParam(uint8 stat, std::string_view name, int32 fallback)
{
    auto const itr = s_mechanicParams.find(std::make_pair(stat, std::string(name)));
    return itr != s_mechanicParams.end() ? itr->second : fallback;
}

void MWMetaMechanics::AddMechanicSpell(uint32 spellId, uint8 stat)
{
    if (spellId)
        s_mechanicSpells[spellId] = stat;
}

bool MWMetaMechanics::IsMechanicSpell(uint32 spellId)
{
    return s_mechanicSpells.find(spellId) != s_mechanicSpells.end();
}

uint8 MWMetaMechanics::GetMechanicSpellStat(uint32 spellId)
{
    auto const itr = s_mechanicSpells.find(spellId);
    return itr != s_mechanicSpells.end() ? itr->second : 0;
}

bool MWMetaMechanics::IsFilled()
{
    return !s_mechanicParams.empty() || !s_mechanicSpells.empty();
}

uint32 MWMetaMechanics::GetParamCount()
{
    return uint32(s_mechanicParams.size());
}

uint32 MWMetaMechanics::GetSpellCount()
{
    return uint32(s_mechanicSpells.size());
}

void MWMetaMechanics::ForEachParam(std::function<void(uint8 stat, std::string const& name, int32 value)> const& fn)
{
    for (auto const& [key, value] : s_mechanicParams)
        fn(key.first, key.second, value);
}
