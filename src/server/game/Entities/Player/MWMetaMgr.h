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

/*
 * MergedWorlds Meta Progression, chunk M1-core (research 30 R2 sections 7.2, 10.4; plan E:\MW\mw-dev\scratch\s30m\PLAN.md Part A): the grid in
 * memory, its shape validator, each world's top level (D1769) and the MW.Meta.* settings.
 *
 * The grid (six world tables: mw_meta_grid, _node, _edge, _node_effect, _cap, _group) is read once at startup, after the worlds (sMWClassMgr), and
 * never changed after, so map threads read it without a lock.  .mwmeta check reads the tables again into a grid of its own and reports; it never
 * replaces the running one (a restart does).
 *
 * The validator checks shape only (content-free, T501/T505): the grid row, start nodes (kind 0) with a real role and no other node with a role,
 * edges between existing nodes with a < b, one node per cell, registered stat ids, known effect flags, every node reachable from some start, caps
 * and groups well formed.  It knows no region, ring, start count or keystone rule (those are the content-dependent M1-rules).  A grid with an
 * error turns Meta Progression off (IsEnabled false), never the server.  An empty grid is "no grid": Meta stays off, logged at INFO.
 *
 * 30-M4b (plan E:\MW\mw-dev\scratch\lane\metagrid\PLAN.md 1.2): two more tables, mw_meta_node_text and mw_meta_stat_text, and the display columns
 * (node x/y as signed world units, role_mask, band; edge shape, cx, cy).  New errors: an edge shape past 2, a center on an edge that is not shape 2,
 * a text row for a missing node or stat 0, a worlds mask with bits at or past MAX_MW_WORLDS.  New notes (a display gap never turns Meta off): a stat
 * an effect uses with no stat text row, a stat text for a stat the registry lacks, a start node with an effect, a node name with '|' (its chat link cannot validate).
 *
 * Settings: atomics read anywhere, written at startup, by .reload config and by .mwmeta tune.  Logger: server.mwmeta.
 */

#ifndef MW_META_MGR_H
#define MW_META_MGR_H

#include "MWMeta.h"
#include "WorldPacket.h"
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Player;
struct MWClassRecordRow;

class MWMetaGrid
{
public:
    bool present = false;                   // a mw_meta_grid row or at least one node
    uint32 version = 0;
    std::string name;
    std::unordered_map<uint16, MWMetaNode> nodes;
    std::vector<uint16> starts;             // sorted node ids of kind 0
    uint32 edgeCount = 0;
    std::vector<MWMetaEdge> edges;          // 30-M4b: the edges as read and accepted (a < b, both nodes exist), in (a, b) order, with their drawing
    std::vector<MWMetaNodeText> nodeTexts;  // 30-M4b: mw_meta_node_text in (node, idx) order (rows naming a missing node are errors, not kept)
    std::vector<MWMetaStatText> statTexts;  // 30-M4b: mw_meta_stat_text in (stat, worlds) order
    uint32 effectCount = 0;
    std::map<uint8, MWMetaCap> caps;
    std::map<uint16, MWMetaGroup> groups;   // every group in mw_meta_group or named by a node

    std::vector<std::string> errors;        // the validator's; empty = valid
    std::vector<std::string> notes;         // INFO lines (groups without a row, roles without a start)

    bool IsValid() const { return present && errors.empty(); }
    MWMetaNode const* GetNode(uint16 id) const;
    std::string Summary() const;            // one line: version, counts, starts by role, valid or the error count

    void LoadFromDB();                      // reads the eight tables (world database, synchronous)
    void Validate();
};

class MWMetaMgr
{
public:
    static MWMetaMgr* instance();

    enum Setting : uint8
    {
        SETTING_ENABLE = 0,
        SETTING_PVP_SCALE,
        SETTING_TEST_GRANTS,
        SETTING_MAX_POINTS,             // 2026-12-15: replaces PointsPerClass; AstralKillCap and AstralQuestCap are gone
        SETTING_SPEC_SWITCH_MS,
        SETTING_SPEC_SWITCH_SPELL,
        SETTING_APPLY_INTERVAL_MS,
        SETTING_SOURCE_POINTS,          // T1290: 0 = no source is paid any more (what was paid counts on)
        SETTING_COUNT
    };

    // Startup (World::SetInitialWorldSettings, after sMWClassMgr->LoadFromDB): the grid, validated, and the top-levels line
    void LoadFromDB();
    MWMetaGrid const& GetGrid() const { return _grid; }

    // 30-M4 (spec 8.2), 30-M4b (version 3): every page of one part of the running grid as SMSG_MW_META_GRID: 0 nodes (id, kind, x, y, startRole,
    // worldTag, exclusiveGroup, cost, roleMask, band, effects with a uint16 stat id: every field as the table holds it, opaque), 1 edges (a < b,
    // shape, the center for shape 2), 2 strings (one item per node), 4 astral source pins (none until 30-M13), 5 stat texts, 6 node texts.  In id
    // order; up to MW_META_GRID_PAGE_ITEMS items and MW_META_GRID_PAGE_BYTES bytes a page; a part with nothing still gives one page, so the client
    // learns its total of 0.  Part 3 (a layout view) is the player's (Player::BuildMetaViewPacket): no pages.
    // Review S3: the grid never changes after startup, so LoadFromDB builds every part's pages once (_gridPages) and GetGridPages hands them out
    // (read only after startup: any thread).  BuildGridPages is the builder itself
    void BuildGridPages(uint8 part, std::vector<WorldPacket>& pages) const;
    std::vector<WorldPacket> const& GetGridPages(uint8 part) const;

    // On when MW.Meta.Enable is 1 and the loaded grid is present and valid
    bool IsEnabled() const;
    bool IsGridValid() const { return _grid.IsValid(); }

    // A world's top level (D1769): MW.Meta.TopLevel.<world> when set, else the world's play max level, else its max level, else the server's
    uint8 GetTopLevel(uint8 world) const;
    bool IsTopLevelSet(uint8 world) const;
    std::string DescribeTopLevels() const;

    // 30-M2a-2 (spec 5.2, 5.3), Primary-only points (Nathan 2026-12-15): a class record's default progress (MWClassWorldHandler::GetMetaProgress's
    // body, and the answer when its world has no handler) in level-ups: num = U = min(max(peak_level, level), top) - 1 (never below 0), den = T =
    // top - 1, top = GetTopLevel(row.world); top 0 or 1: den 0 (no points).  GetMetaProgressFor asks the record's world handler (the default when
    // none).  PointsFor: floor(MaxPoints x min(num, den) / den), 0 when den is 0 (32-bit, never above MaxPoints); so one point per level-up in a
    // world whose top is MaxPoints + 1.  GetNextAt: the least num whose PointsFor is above points, 0 when none (all paid, or den 0)
    void GetDefaultMetaProgress(MWClassRecordRow const& row, uint16& num, uint16& den) const;
    void GetMetaProgressFor(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const;
    uint16 PointsFor(uint16 num, uint16 den) const;
    uint16 GetNextAt(uint16 points, uint16 den) const;
    uint16 GetMaxPoints() const;

    // T1290: mw_meta_point_source, in id order (startup and .reload config: the world thread, maps idle).  A missing or empty table is one error line:
    // nothing new is paid then, and what a character was paid stays (its own rows count)
    void LoadPointSources();
    std::map<uint16, MWMetaPointSource> const& GetPointSources() const { return _pointSources; }
    MWMetaPointSource const* GetPointSource(uint16 id) const;

    // Settings (OnAfterConfigLoad: startup and .reload config)
    void LoadSettings(bool reload);
    int32 GetInt(Setting setting) const;
    float GetFloat(Setting setting) const;
    std::vector<std::string> DescribeSettings() const;
    bool TuneSetting(std::string const& key, std::string const& value, std::string& reply);

private:
    MWMetaMgr() = default;

    MWMetaGrid _grid;
    std::map<uint16, MWMetaPointSource> _pointSources;
    std::vector<WorldPacket> _gridPages[MW_META_GRID_PART_COUNT];     // 30-M4 review S3: built at LoadFromDB (part 3 stays empty)
};

#define sMWMetaMgr MWMetaMgr::instance()

// MW-DEV 36-X4 (research 36 D1707, round 36): the Meta keystone mechanics' numbers and spell ids, one source for every module.  mod-everquest fills it
// (36-X3: its MetaMech* systemconfigs rows, the converter's METAMECH_* values, and the mechanic carrier and blast spells); mod-rowow (36-X10) and
// mod-cityofheroes (36-X11) read it.  Empty (IsFilled false: mod-everquest off) means the other modules treat every mechanic as not held.  The holder
// test is not here: it stays Player::GetMetaBonus(stat) > 0.  Written only on the world thread while the maps are idle (startup, .reload config:
// Clear, then the setters); read from any thread after that.  Memory only: no table, opcode or SQL
namespace MWMetaMechanics
{
    AC_GAME_API void Clear();
    AC_GAME_API void SetParam(uint8 stat, std::string const& name, int32 value);
    AC_GAME_API bool HasMechanicParam(uint8 stat, std::string_view name);
    AC_GAME_API int32 GetMechanicParam(uint8 stat, std::string_view name, int32 fallback = 0);
    AC_GAME_API void AddMechanicSpell(uint32 spellId, uint8 stat);
    AC_GAME_API bool IsMechanicSpell(uint32 spellId);               // D1708: the forms keep these auras
    AC_GAME_API uint8 GetMechanicSpellStat(uint32 spellId);         // 0: not a mechanic spell
    AC_GAME_API bool IsFilled();
    AC_GAME_API uint32 GetParamCount();
    AC_GAME_API uint32 GetSpellCount();
    AC_GAME_API void ForEachParam(std::function<void(uint8 stat, std::string const& name, int32 value)> const& fn);   // .mwmeta mech
}

#endif
