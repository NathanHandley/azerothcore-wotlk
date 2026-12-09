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
 * MergedWorlds Meta Progression (MW-DEV research 30 Revision 2; plan E:\MW\mw-dev\scratch\s30m\PLAN.md), chunk M1-core: the grid's data shapes and
 * the stat registry.
 *
 * Content-free on purpose (Nathan, T501: the nodes and the layout wait for his direction; Integrator T505):
 *   - The only node kind the server reads is 0, a start node (an entry point of the role in its start_role).  Any number of start nodes, for any
 *     roles; every other kind is an opaque byte, stored and sent, never tested.
 *   - Nothing is keyed to a region, ring, count of starts, or cell.  x and y are whatever the grid's columns hold.
 *   - A limit on held nodes is data: an exclusive group (mw_meta_group) carries its own max_held.
 * The registry lists the stat ids the server knows; which of them nodes use, and how big, is the grid's (Nathan's) business.
 */

#ifndef MW_META_H
#define MW_META_H

#include "Define.h"
#include <string>
#include <vector>

// Spec 6.1 (1-19) and research 36 Revision 1 (20-31).  An id is never reused: 16 (ExperiencePct) was retired by D1890, 24 by research 36 R1
// (Transposition became an EverQuest AA).  A node effect with an unknown or retired id is a grid error (the validator)
enum MWMetaStat : uint8
{
    MW_META_STAT_NONE                   = 0,
    MW_META_STAT_MAX_HEALTH_PCT         = 1,
    MW_META_STAT_MAX_POWER_PCT          = 2,
    MW_META_STAT_PHYSICAL_DAMAGE_PCT    = 3,
    MW_META_STAT_MAGIC_DAMAGE_PCT       = 4,
    MW_META_STAT_HEALING_DONE_PCT       = 5,
    MW_META_STAT_DAMAGE_TAKEN_PCT       = 6,
    MW_META_STAT_CRIT_CHANCE_PTS        = 7,
    MW_META_STAT_ATTACK_SPEED_PCT       = 8,
    MW_META_STAT_CAST_SPEED_PCT         = 9,
    MW_META_STAT_MOVE_SPEED_PCT         = 10,
    MW_META_STAT_HEALTH_REGEN_PCT       = 11,
    MW_META_STAT_POWER_REGEN_PCT        = 12,
    MW_META_STAT_THREAT_PCT             = 13,
    MW_META_STAT_AVOIDANCE_PTS          = 14,
    MW_META_STAT_CONTROL_DURATION_PCT   = 15,
    MW_META_STAT_RETIRED_16             = 16,   // ExperiencePct, retired (D1890)
    MW_META_STAT_PET_DAMAGE_PCT         = 17,
    MW_META_STAT_CLASS_SWITCH_CAST_PCT  = 18,
    MW_META_STAT_MINOR_SCALE_PCT        = 19,
    MW_META_STAT_ELEMENTAL_BALANCE      = 20,   // research 36 mechanics (36-X4 reads them)
    MW_META_STAT_CLARITY_OF_THOUGHT     = 21,
    MW_META_STAT_INSTABLE_COMPANION     = 22,
    MW_META_STAT_QUICKENING_SURGE       = 23,
    MW_META_STAT_RETIRED_24             = 24,   // Transposition, now EverQuest AA 64004 (research 36 R1)
    MW_META_STAT_RETRIBUTIVE_BLOCK      = 25,
    MW_META_STAT_LUCKY_STRIKE           = 26,
    MW_META_STAT_OPPORTUNE_CASTING      = 27,
    MW_META_STAT_CLOSE_QUARTERS_CASTING = 28,
    MW_META_STAT_LINGERING_WOUNDS       = 29,
    MW_META_STAT_UNBROKEN_VIGOR         = 30,
    MW_META_STAT_DESPERATE_CASTING      = 31,
    MW_META_STAT_COUNT                  = 32
};

struct MWMetaStatInfo
{
    char const* name;       // nullptr: not a usable id (0, 16, 24)
    int8 good;              // spec 6.1's Good column: +1 more is better, -1 less is better, 0 neutral
};

// The registry entry for a stat id, or nullptr for 0, a retired id or one at or past MW_META_STAT_COUNT
MWMetaStatInfo const* GetMWMetaStatInfo(uint8 stat);

// Node kinds: only the start is the server's.  The rest belong to the grid (spec 7.2 lists 1-5 as the draft's; they are not tested here)
enum : uint8
{
    MW_META_NODE_KIND_START = 0
};

// mw_meta_node_effect.flags
enum : uint8
{
    MW_META_EFFECT_OUT_OF_COMBAT    = 0x01,     // counts only out of combat (M3a)
    MW_META_EFFECT_KNOWN_FLAGS      = 0x01
};

uint8 constexpr MW_META_WORLD_TAG_NONE = 255;
uint8 constexpr MW_META_GROUP_DEFAULT_MAX_HELD = 1;    // an exclusive group with no mw_meta_group row (spec 7.2's first meaning: one of them)

struct MWMetaEffect
{
    uint8 stat = MW_META_STAT_NONE;
    float value = 0.0f;
    uint8 flags = 0;
};

struct MWMetaNode
{
    uint16 id = 0;
    uint8 kind = 0;
    uint8 x = 0;
    uint8 y = 0;
    uint8 startRole = 0;                    // a start node's role (1 .. MAX_MW_ROLES - 1); 0 on every other node
    uint8 worldTag = MW_META_WORLD_TAG_NONE;
    uint16 exclusiveGroup = 0;              // 0 none
    uint8 cost = 1;
    std::string icon;
    std::string name;
    std::string flavor;
    std::vector<MWMetaEffect> effects;      // in idx order
    std::vector<uint16> neighbours;         // sorted

    bool IsStart() const { return kind == MW_META_NODE_KIND_START; }
};

struct MWMetaCap
{
    bool hasMax = false;
    bool hasMin = false;
    float maxTotal = 0.0f;
    float minTotal = 0.0f;
};

struct MWMetaGroup
{
    uint16 id = 0;
    uint8 maxHeld = MW_META_GROUP_DEFAULT_MAX_HELD;
    bool hasRow = false;                    // false: named by a node only, so the default limit
};

#endif
