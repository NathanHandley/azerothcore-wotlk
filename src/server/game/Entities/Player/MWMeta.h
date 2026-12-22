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
#include <array>
#include <bitset>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

// The Meta stat ids (30-M3b-core: the 128-slot register of Lane slots64's PROPOSAL, approved by the Integrator T1176; rulings T1168, T1169, T1192).
// Spec 6.1 (1-19), research 36 Revision 1 (20-31) and Nathan's r2 grid (32-56 stats, 64-77 keystones).  An id never changes its meaning:
//   - 16 (ExperiencePct, D1890) and 24 (Transposition, now an EverQuest AA, research 36 R1) are retired for ever.
//   - 21, 23, 27 and 30 are FREE since T1192 (Clarity of Thought, Quickening Surge, Opportune Casting and Unbroken Vigor are gone from Meta, no
//     handlers): no name, not registered, so the validator refuses them; a later id takes one only through SHARED.md.
//   - 57-63 are free (stats), 78-95 free (keystones and mechanics), 96-127 free (a later world's own stats: Meridian 59, GunBound ask MW-DEV).
// Each id has one unit kind and one world set (the registry, GetMWMetaStatInfo).  A keystone (unit kind mech) is a flag slot: its handler (K-core,
// K-EQ, K-RO, K-CoH, later chunks) tests GetMetaBonus(id) > 0 and reads its numbers from its own registry; the core reads no keystone here.
// A node effect with an unknown, free or retired id is a grid error (the validator)
enum MWMetaStat : uint8
{
    MW_META_STAT_NONE                           = 0,
    MW_META_STAT_MAX_HEALTH_PCT                 = 1,    // WoW, EQ (site 1; not in the Ragnarok or City of Heroes form: C3b)
    MW_META_STAT_MAX_MANA_PCT                   = 2,    // WoW, EQ; Max Mana only (renamed from MAX_POWER_PCT, T1176 T13; site 2, POWER_MANA)
    MW_META_STAT_PHYSICAL_DAMAGE_PCT            = 3,
    MW_META_STAT_MAGIC_DAMAGE_PCT               = 4,    // the player's "Spell Damage"
    MW_META_STAT_HEALING_DONE_PCT               = 5,
    MW_META_STAT_DAMAGE_TAKEN_PCT               = 6,
    MW_META_STAT_CRIT_CHANCE_PTS                = 7,
    MW_META_STAT_ATTACK_SPEED_PCT               = 8,
    MW_META_STAT_CAST_TIME_PCT                  = 9,    // Cast Time %, less is better, a factor on the time (redefined from CAST_SPEED_PCT, T2)
    MW_META_STAT_MOVE_SPEED_PCT                 = 10,   // on foot, swimming, mounted and flying; not in a vehicle (C1)
    MW_META_STAT_HEALTH_REGEN_PCT               = 11,   // % of Max HP restored every second (redefined unit, T2)
    MW_META_STAT_POWER_REGEN_PCT                = 12,   // % of max Mana, SP or Power restored every 5 seconds (redefined unit, T2)
    MW_META_STAT_THREAT_PCT                     = 13,   // registered, no r2 node, no read site
    MW_META_STAT_AVOIDANCE_PTS                  = 14,   // registered, no r2 node, no read site
    MW_META_STAT_CONTROL_DURATION_PCT           = 15,   // registered, no r2 node, no read site (Targeted Effect Duration is 47: C2)
    MW_META_STAT_RETIRED_16                     = 16,   // ExperiencePct, retired (D1890)
    MW_META_STAT_PET_DAMAGE_PCT                 = 17,   // pets, guardians and charmed creatures (C3)
    MW_META_STAT_CLASS_SWITCH_CAST_PCT          = 18,   // registered, no r2 node, no read site
    MW_META_STAT_MINOR_SCALE_PCT                = 19,   // registered, no r2 node, read by nothing (M3a-scale parked)
    MW_META_STAT_ELEMENTAL_BALANCE              = 20,   // keystones 20-31: research 36's mechanics as r2 keeps them
    //                                            21       free (T1192: Clarity of Thought gone)
    MW_META_STAT_UNSTABLE_COMPANION             = 22,   // renamed from INSTABLE_COMPANION (Nathan's spelling, T1176 T13)
    //                                            23       free (T1192: Quickening Surge gone)
    MW_META_STAT_RETIRED_24                     = 24,   // Transposition, now EverQuest AA 64004 (research 36 R1)
    MW_META_STAT_RETRIBUTIVE_BLOCK              = 25,
    MW_META_STAT_LUCKY_STRIKE                   = 26,
    //                                            27       free (T1192: Opportune Casting gone)
    MW_META_STAT_CLOSE_QUARTERS_CASTING         = 28,   // the player's "Battlemage"
    MW_META_STAT_LINGERING_WOUNDS               = 29,   // the player's "Continued Suffering"
    //                                            30       free (T1192: Unbroken Vigor gone)
    MW_META_STAT_DESPERATE_CASTING              = 31,
    // 32-56: Nathan's r2 stats (57-63 free)
    MW_META_STAT_MAX_HEALTH_FLAT                = 32,   // WoW, EQ (site 1, before the factor)
    MW_META_STAT_MAX_HEALTH_PCT_COH             = 33,   // City of Heroes (site 1 in the City of Heroes form only)
    MW_META_STAT_MAX_MANA_FLAT                  = 34,   // WoW, EQ (site 2, POWER_MANA, before the factor)
    MW_META_STAT_MAX_SP_PCT                     = 35,   // Ragnarok (site 2, POWER_RO_SP)
    MW_META_STAT_MAX_SP_FLAT                    = 36,   // Ragnarok (site 2, POWER_RO_SP, before the factor)
    MW_META_STAT_MAX_COH_POWER_FLAT             = 37,   // City of Heroes (site 2, POWER_COH_ENDURANCE)
    MW_META_STAT_MAX_RAGE_ENERGY_RUNIC_FLAT     = 38,   // WoW (site 2, rage, energy, runic power; in the points the player sees)
    MW_META_STAT_COMBAT_SKILL_COOLDOWN_PCT      = 39,   // EverQuest combat skills (the 46 site, through EverQuestMovementHooks::MetaCombatSkillSelector)
    MW_META_STAT_RESTORATION_POWER_PCT          = 40,
    MW_META_STAT_CRIT_DAMAGE_PCT                = 41,
    MW_META_STAT_CRIT_CHANCE_TAKEN_PTS          = 42,
    MW_META_STAT_HIT_CHANCE_PTS                 = 43,
    MW_META_STAT_ACCURACY_PCT_COH               = 44,   // mod-cityofheroes only (30-M6)
    MW_META_STAT_DEBUFF_RESIST_PTS              = 45,
    MW_META_STAT_ABILITY_COOLDOWN_PCT           = 46,
    MW_META_STAT_TARGETED_EFFECT_DURATION_PCT   = 47,
    MW_META_STAT_PET_MAX_HEALTH_PCT             = 48,
    MW_META_STAT_PET_HEALTH_REGEN_PCT           = 49,   // % of each pet's Max HP restored every second
    MW_META_STAT_ABILITY_LINK_COOLDOWN_SEC      = 50,
    MW_META_STAT_RO_STR                         = 51,   // 51-56: Ragnarok bonus points, read only by mod-rowow (30-M5)
    MW_META_STAT_RO_AGI                         = 52,
    MW_META_STAT_RO_VIT                         = 53,
    MW_META_STAT_RO_INT                         = 54,
    MW_META_STAT_RO_DEX                         = 55,
    MW_META_STAT_RO_LUK                         = 56,
    // 64-77: Nathan's r2 keystones, flag slots (78-95 free)
    MW_META_STAT_BLOOD_PACT                     = 64,
    MW_META_STAT_FOCUSED_COMMANDER              = 65,
    MW_META_STAT_RECKLESS_SWINGS                = 66,
    MW_META_STAT_CHANNELERS_FOCUS               = 67,
    MW_META_STAT_LOCK_IN                        = 68,
    MW_META_STAT_MINDFUL_STEPS                  = 69,
    MW_META_STAT_ASTRAL_OSCILLATION             = 70,
    MW_META_STAT_SPREADING_MISERY               = 71,
    MW_META_STAT_PUPPETMASTER                   = 72,
    MW_META_STAT_PROTECTIVE_INHERITANCE         = 73,
    MW_META_STAT_ALL_FOR_OTHERS                 = 74,
    MW_META_STAT_LIFE_SPLASH                    = 75,
    MW_META_STAT_EXCHANGE_SUFFERING             = 76,
    MW_META_STAT_IDENTITY_SYMBIOSIS             = 77,
    MW_META_STAT_COUNT                          = 128   // the vector's size (Player::MW_META_BONUS_SLOTS); ids go on the wire as uint16
};

// 30-M3a-core: the bonus vector, one total per stat id (Player::m_mwMetaBonus; Player.h keeps the size as MW_META_BONUS_SLOTS without this header).
// 30-M3b-core: one bit per stat id (the stats a cap clamped; review C0b: a uint32 mask was undefined past 31)
typedef std::array<float, MW_META_STAT_COUNT> MWMetaBonusVector;
typedef std::bitset<MW_META_STAT_COUNT> MWMetaStatMask;

// A stat's unit kind (30-M3b C0c; SMSG_MW_META_GRID part 5's unit byte, plan metagrid 1.2):
//   pct  a percent total, read as one factor 1 + total / 100 (D1345)          pts  percentage points added to a chance
//   flat an amount in the resource's or stat's own points                      sec  seconds
//   mech a keystone or mechanic flag slot: held when > 0; the PvP scale skips it (T3); the client never renders its line
enum : uint8
{
    MW_META_STAT_UNIT_PCT               = 0,
    MW_META_STAT_UNIT_PTS               = 1,
    MW_META_STAT_UNIT_FLAT              = 2,
    MW_META_STAT_UNIT_SEC               = 3,
    MW_META_STAT_UNIT_MECH              = 4,
    MW_META_STAT_UNIT_UNKNOWN           = 255
};

// A stat's world set (30-M3b C0c): bit 1 << MW_WORLD_* (MWWorlds.h; static_assert in MWMetaMgr.cpp) of the engines that read the slot.  A world not
// in the set reads nothing from it (it is inert there: spec 8.1 stat flag 2, Player::IsMetaStatLiveHere).  0: no engine reads it (13, 14, 15, 18, 19).
// The four r2 worlds only; a later world adds itself to a slot's set (and the client table) or takes ids 96-127 (PROPOSAL C10)
uint16 constexpr MW_META_WORLD_WOW      = 1 << 0;      // MW_WORLD_AZEROTH
uint16 constexpr MW_META_WORLD_RO       = 1 << 1;      // MW_WORLD_MIDGARD (Ragnarok Online)
uint16 constexpr MW_META_WORLD_COH      = 1 << 2;      // MW_WORLD_PRIMAL_EARTH (City of Heroes)
uint16 constexpr MW_META_WORLD_EQ       = 1 << 5;      // MW_WORLD_NORRATH (EverQuest)
uint16 constexpr MW_META_WORLDS_CORE    = MW_META_WORLD_WOW | MW_META_WORLD_EQ;    // the bodies the core's own engine plays (no game form on)
uint16 constexpr MW_META_WORLDS_ALL     = MW_META_WORLD_WOW | MW_META_WORLD_EQ | MW_META_WORLD_RO | MW_META_WORLD_COH;

struct MWMetaStatInfo
{
    char const* name;       // nullptr: not a usable id (0, retired 16 and 24, free 21, 23, 27, 30, 57-63, 78-127)
    int8 good;              // spec 6.1's Good column: +1 more is better, -1 less is better, 0 neutral
    uint8 unit;             // MW_META_STAT_UNIT_*
    uint16 worlds;          // MW_META_WORLD_* bits: the engines that read it
};

// The registry entry for a stat id, or nullptr for 0, a retired or free id, or one at or past MW_META_STAT_COUNT
MWMetaStatInfo const* GetMWMetaStatInfo(uint16 stat);

// Node kinds: only the start is the server's.  The rest belong to the grid and are never tested here.  The values the grid and the client agree
// (30-M4b, plan metagrid 1.2/1.4): 1 minor, 2 notable, 3 keystone, 6 major (4 bridge and 5 world keep spec 7.2's meaning, unused); the rules
// treat every non-start kind alike
enum : uint8
{
    MW_META_NODE_KIND_START = 0
};

// 30-M4b (plan metagrid 1.2): mw_meta_edge.shape, drawing only (the engine reads a, b alone)
enum : uint8
{
    MW_META_EDGE_SHAPE_LINE             = 0,
    MW_META_EDGE_SHAPE_ARC_ORIGIN       = 1,        // an arc about the grid origin (0, 0)
    MW_META_EDGE_SHAPE_ARC_CENTER       = 2,        // an arc about (cx, cy); always the minor arc
    MW_META_EDGE_SHAPE_MAX              = 2
};

// mw_meta_node_effect.flags
enum : uint8
{
    MW_META_EFFECT_OUT_OF_COMBAT    = 0x01,     // counts only out of combat (30-M3a-core: left out of the vector while the character is in combat)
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
    int16 x = 0;                            // 30-M4b: world units from the grid center, x right, y down (display only; one node per (x, y))
    int16 y = 0;
    uint8 startRole = 0;                    // a start node's role (1 .. MAX_MW_ROLES - 1); 0 on every other node
    uint8 worldTag = MW_META_WORLD_TAG_NONE;
    uint16 exclusiveGroup = 0;              // 0 none
    uint8 cost = 1;
    uint8 roleMask = 0;                     // 30-M4b, display only: bit 1 << (role - 1) of the node's sector, 0 center
    uint8 band = 0;                         // 30-M4b, display only: 0 center, 1 inner, 2 middle, 3 outer
    std::string icon;
    std::string name;
    std::string flavor;
    std::vector<MWMetaEffect> effects;      // in idx order
    std::vector<uint16> neighbors;         // sorted

    bool IsStart() const { return kind == MW_META_NODE_KIND_START; }
};

// 30-M4b: an edge as stored (a < b), with its drawing.  The engine reads only the nodes' neighbor lists
struct MWMetaEdge
{
    uint16 a = 0;
    uint16 b = 0;
    uint8 shape = MW_META_EDGE_SHAPE_LINE;
    int16 cx = 0;                           // shape 2 only (0 otherwise)
    int16 cy = 0;
};

// 30-M4b: mw_meta_node_text, one line of a node's text (keystone prose).  worlds: bit 1 << MW_WORLD_*, 0 every world
struct MWMetaNodeText
{
    uint16 node = 0;
    uint8 idx = 0;
    uint16 worlds = 0;
    std::string text;
};

// 30-M4b: mw_meta_stat_text, a stat's display line for a world group.  format: {v} the value, {s} the plural mark (the client renders)
struct MWMetaStatText
{
    uint8 stat = 0;
    uint16 worlds = 0;
    std::string name;
    std::string format;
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

// ====================================================================== the character's state (30-M2a; spec 4, 7.1)

uint8 constexpr MW_META_COMBO_WORLD_NONE = 255;
uint8 constexpr MW_META_SPEC_COUNT = 2;

// A class combination (D1756): the Primary's and the Secondary's class records as an ORDERED pair (Nathan 2026-12-15, was an unordered pair):
// a = the Primary, b = the Secondary; no Secondary: b = (255, 0).  So X/Y and Y/X are two copies, each with one Primary whose record alone sets
// its Meta Points.  The Bonus is never part of it
struct MWMetaCombo
{
    uint8 aWorld = MW_META_COMBO_WORLD_NONE;
    uint32 aKey = 0;
    uint8 bWorld = MW_META_COMBO_WORLD_NONE;
    uint32 bKey = 0;

    bool IsSet() const { return aWorld != MW_META_COMBO_WORLD_NONE; }
    bool HasSecond() const { return bWorld != MW_META_COMBO_WORLD_NONE; }
    // Make(Primary, Secondary): kept in that order, never sorted.  No Primary (world1 255): unset, whatever the Secondary (a Secondary is never
    // promoted into a)
    static MWMetaCombo Make(uint8 world1, uint32 key1, uint8 world2, uint32 key2)
    {
        MWMetaCombo combo;
        if (world1 == MW_META_COMBO_WORLD_NONE)
            return combo;
        combo.aWorld = world1;
        combo.aKey = key1;
        combo.bWorld = world2;
        combo.bKey = world2 == MW_META_COMBO_WORLD_NONE ? 0 : key2;
        return combo;
    }
    // The map order of the copies only (no meaning: a is the Primary, not the lower record)
    bool operator<(MWMetaCombo const& other) const
    {
        return std::tie(aWorld, aKey, bWorld, bKey) < std::tie(other.aWorld, other.aKey, other.bWorld, other.bKey);
    }
    bool operator==(MWMetaCombo const& other) const
    {
        return aWorld == other.aWorld && aKey == other.aKey && bWorld == other.bWorld && bKey == other.bKey;
    }
    bool operator!=(MWMetaCombo const& other) const { return !(*this == other); }
};

struct MWMetaHeldNode
{
    uint16 seq = 0;         // order bought in its layout
    uint32 takenAt = 0;
};

// One copy of the grid (mw_character_meta_combo plus its two layouts in mw_character_meta_node).  Start nodes are never held: a layout grows
// from the start nodes of the character's roles, worked out from the grid each time
struct MWMetaCopy
{
    uint16 earned = 0;                                      // leveling points, high-water mark (30-M2a-2: only ever raised, here and in SQL)
    uint8 activeSpec = 1;                                   // 1 or 2
    uint32 switchedAt = 0;
    std::map<uint16, MWMetaHeldNode> held[MW_META_SPEC_COUNT];
    bool hasRow = false;                                    // a mw_character_meta_combo row exists
    bool rowDirty = false;
    bool layoutDirty[MW_META_SPEC_COUNT] = { false, false };
    // 30-M2a-2, memory only: the shares (a, b) of the last compute of this copy while live; since 2026-12-15 only a (the Primary) earns, so
    // lastHalf[1] stays 0 (the names are kept for the GM text).  halvesKnown false: not computed since the login or since it became live, so that
    // first compute is silent (R-S1); later rises are announced and lastHalf names the class that rose
    uint16 lastHalf[2] = { 0, 0 };
    bool halvesKnown = false;
};

// ====================================================================== applying a set, the spec switch (30-M2b-core; spec 3.6, 4.4, 8.1, 8.4)

// The outcome of an apply (op 0), a reset (op 1) or a spec switch (ops 2 and 3), as SMSG_MW_META_STATE's lastResult (spec 8.1).  0-13 are 8.1's
// version 2 values (9 is unused there; 12 and 13 added by Integrator T1134).  30-M4 puts them on the wire through MWMetaResultToWire, which passes
// every one of these as is and turns anything else into 12
enum MWMetaResult : uint8
{
    MW_META_RESULT_OK                   = 0,
    MW_META_RESULT_NOT_ADJACENT         = 1,    // a node bought touches neither a start nor a node held in the resulting set
    MW_META_RESULT_NOT_CONNECTED        = 2,    // a refund leaves a held node joined to no start (D1308, D1882)
    MW_META_RESULT_NO_POINTS            = 3,
    MW_META_RESULT_NOT_NOW              = 4,    // in combat, dead, or on a battleground or arena map (D1307 (e); spec 8.1 "not now", T1134)
    MW_META_RESULT_LIMIT                = 5,    // an exclusive group's max_held (mw_meta_group; no row: 1)
    MW_META_RESULT_STALE_SEQ            = 6,
    MW_META_RESULT_GRID_CHANGED         = 7,    // the grid version differs (an unknown node with the version unchanged is 13, T1134)
    MW_META_RESULT_BUSY                 = 8,    // MW.Meta.ApplyIntervalMs since the last accepted op 0-2
    MW_META_RESULT_CANNOT_SWITCH        = 10,   // a spec switch refused (spec 4.4)
    MW_META_RESULT_SWITCH_CANCELLED     = 11,
    MW_META_RESULT_UNAVAILABLE          = 12,   // spec 8.1 (T1134): Meta off, roles unset, no live class pair, loading or reloading
    MW_META_RESULT_BAD_SET              = 13    // spec 8.1 (T1134): a malformed set, or a node not in the grid (empty; a start node; a node named twice or in both lists;
                                                // a buy already held; a refund not held)
};

// A short English text for a result (logs, GM replies); the player-facing lines are the string table below (GetMWMetaLine, GetMWMetaRefusalReason)
char const* GetMWMetaResultText(uint8 result);

// ====================================================================== the wire (30-M4; spec 8.1-8.4; 30-M4b version 3; Handlers\MetaHandler.cpp)

// The first byte of all four messages, 0x56A-0x56D (0x56C too since the coordinator's decision on M4b Q1: version, then uint8 what).  30-M4b (plan metagrid 1.4 and 7, agreed with Lane UI): version 3, and
// nothing older is read (no version 2 sender ever shipped).  Byte layouts: E:\MW\mw-dev\scratch\lane\m4b\NOTES.md
uint8 constexpr MW_META_WIRE_VERSION = 3;

// SMSG_MW_META_STATE flags (spec 8.1)
enum : uint8
{
    MW_META_STATE_FLAG_CAN_EDIT         = 0x01,     // Meta on, the roles set, a live pair with a start (Player::IsMetaEditable; combat, death and the map are
                                                    // not in it: a try then answers 4)
    MW_META_STATE_FLAG_ROLES_UNSET      = 0x02,
    MW_META_STATE_FLAG_GRID_REFUND      = 0x04,     // a grid change refunded nodes at this login
    MW_META_STATE_FLAG_SPEC_SWITCHING   = 0x08,
    MW_META_STATE_FLAG_TEST_COUNTED     = 0x10,     // MW.Meta.TestGrants 1
    MW_META_STATE_FLAG_ASTRAL_VIEW      = 0x20,     // spec 9.2a (D1888): not sent until the astral sources are built (30-M13)
    MW_META_STATE_FLAG_APPLY_SPEC       = 0x40      // META-35 (D1829): this server reads 0x56D version 4 (targetSpec); set on every state.  A client sends
                                                    // version 4 only when it is set (an older server skips the byte and applies to the active spec)
};

// The state's stat block flags (spec 8.1)
enum : uint8
{
    MW_META_STAT_FLAG_CAPPED            = 0x01,     // a mw_meta_cap row clamped the total (Player::IsMetaStatCapped)
    MW_META_STAT_FLAG_INERT             = 0x02      // the total does nothing here now: the engine playing now (the game form's world, else WoW and EQ's core) is
                                                    // not in the stat's world set (30-M3b: Player::IsMetaStatLiveHere, from the registry)
};

// SMSG_MW_META_GRID parts (spec 8.2)
enum MWMetaGridPart : uint8
{
    MW_META_GRID_PART_NODES             = 0,
    MW_META_GRID_PART_EDGES             = 1,
    MW_META_GRID_PART_STRINGS           = 2,
    MW_META_GRID_PART_VIEW              = 3,
    MW_META_GRID_PART_PINS              = 4,
    MW_META_GRID_PART_STAT_TEXT         = 5,        // 30-M4b: mw_meta_stat_text
    MW_META_GRID_PART_NODE_TEXT         = 6,        // 30-M4b: mw_meta_node_text
    MW_META_GRID_PART_COUNT             = 7
};

// The parts a grid request (0x56C what 1, 2) streams, in this order (30-M4b: parts 3 and 4 have their own requests)
uint8 constexpr MW_META_GRID_STREAM_PARTS[] = { MW_META_GRID_PART_NODES, MW_META_GRID_PART_EDGES, MW_META_GRID_PART_STRINGS,
    MW_META_GRID_PART_STAT_TEXT, MW_META_GRID_PART_NODE_TEXT };

// Part 5's unit byte (plan metagrid 1.2): the registry's unit kind (MW_META_STAT_UNIT_* above; 30-M3b-core C0c replaces M4b's rule by id), 255 for an
// id the registry does not know
uint8 GetMWMetaStatUnit(uint16 stat);

// CMSG_MW_META_REQUEST what (spec 8.3)
enum : uint8
{
    MW_META_REQUEST_STATE               = 0,
    MW_META_REQUEST_GRID                = 1,        // the grid from the start: every page of parts 0, 1, 2, 5, 6 (MW_META_GRID_STREAM_PARTS)
    MW_META_REQUEST_GRID_CONTINUE       = 2,        // no stream stays open (research 34's catalog precedent): the same as 1
    MW_META_REQUEST_VIEW                = 3,        // then combo, uint8 spec
    MW_META_REQUEST_PINS                = 4
};

// CMSG_MW_META_APPLY op (spec 8.4)
enum : uint8
{
    MW_META_APPLY_OP_SET                = 0,
    MW_META_APPLY_OP_RESET              = 1,
    MW_META_APPLY_OP_SWITCH             = 2,
    MW_META_APPLY_OP_CANCEL             = 3
};

uint32 constexpr MW_META_WIRE_COMBO_BYTES        = 10;       // uint8 aWorld, uint32 aKey, uint8 bWorld, uint32 bKey
uint32 constexpr MW_META_GRID_PAGE_ITEMS         = 64;       // spec 8.2: pages of up to 64 items
uint32 constexpr MW_META_GRID_PAGE_BYTES         = 8192;     // and at most this many bytes after the header (one item past it goes alone)
uint32 constexpr MW_META_GRID_PAGE_HEADER_BYTES  = 10;       // version, gridVersion, part, index, total
uint32 constexpr MW_META_REQUEST_SPACING_MS      = 250;      // 0x56C what 0, 3, 4: each kind one per 250 ms a session (plan B2; review S4: a window
                                                             // per kind).  A state request inside its window is answered by the next push
uint32 constexpr MW_META_GRID_STREAM_SPACING_MS  = 30000;    // 0x56C what 1, 2: the first stream of a session at once, then one per 30 s (review S3;
                                                             // the grid cannot change while the server runs)
uint32 constexpr MW_META_APPLY_FLOOD_WINDOW_MS   = 1000;     // 0x56D (review S7): at most MW_META_APPLY_FLOOD_MAX a session in one window;
uint32 constexpr MW_META_APPLY_FLOOD_MAX         = 4;        // the excess is not read; one coalesced state (lastResult 8) a window (review M1)
uint32 constexpr MW_META_APPLY_MAX_NODES         = 1024;     // 0x56D op 0: adds + removes at most this many (and at most the grid's node count)
uint32 constexpr MW_META_APPLY_HEADER_BYTES      = 10;       // 0x56D: version, gridVersion, stateSeq, op
uint32 constexpr MW_META_APPLY_ID_BYTES          = 4;        // 30-M4b: 0x56D version 3 ends with uint32 applyId (client-chosen, never 0)
// META-35 (D1829): 0x56D alone has a version 4 (MW_META_WIRE_VERSION, the first byte of all four messages, stays 3): after applyId, uint8 targetSpec
// (ops 0 and 1: 0 the active spec, else 1 or 2; ops 2 and 3: 0)
uint8 constexpr MW_META_APPLY_VERSION_SPEC      = 4;
uint32 constexpr MW_META_APPLY_SPEC_BYTES        = 1;
uint32 constexpr MW_META_STATE_ECHO_BYTES        = 9;        // 30-M4b: 0x56A version 3 ends with uint32 echoApplyId, uint8 echoResult,
                                                             // uint32 echoStateSeq (all 0: this state answers no 0x56D)

// lastResult on the wire (spec 8.1): every MWMetaResult as is; anything else (9, or past 13) as 12 (unavailable), so the client never gets a value
// its table lacks
uint8 MWMetaResultToWire(uint8 result);

// ====================================================================== the server's player lines (spec 9.4, D1339: one set, so a rename is one edit)

enum MWMetaLine : uint8
{
    MW_META_LINE_POINTS_EARNED = 0,     // {gained} {s} {reached} {total} {maxEarnable}
    MW_META_LINE_GRID_REFUND,           // {count} {was/were}
    MW_META_LINE_ROLES_RESET,
    MW_META_LINE_LIVE_COPY,             // {pair} {spec} {spent}
    MW_META_LINE_SPEC_ACTIVE,           // {spec} {pair}
    MW_META_LINE_OVERSPENT,             // spec 4.2 (review S4)
    MW_META_LINE_REFUSED,               // {reason}: GetMWMetaRefusalReason
    MW_META_LINE_CHOOSE_ROLES,          // spec 9.4's own line: a 0x56D refused 12 while the roles are unset (review S5)
    MW_META_LINE_SOURCE_EARNED,         // T1290: {points} {s} {milestones} {": 57 of 88" or nothing}
    MW_META_LINE_GM_RESET,              // T1192: .mwmeta resetall (live, or at the next login through MW_META_ROW_FLAG_RESET_NOTICE)
    MW_META_LINE_COUNT
};

// A line's text: a format string for Acore::StringFormat with the arguments its enum line names
char const* GetMWMetaLine(MWMetaLine line);

// The reason a refused 0x56D gives the player (spec 8.5 "a refused apply (the reason)"), or nullptr for no line: ok, 6 and 7 (the client stages
// again), 8 (busy) and 11 (a cancel the player asked for, or one the state shows, M2b D9)
char const* GetMWMetaRefusalReason(uint8 result);

// 30-M3a-core: a bonus vector as text for logs and .mwmeta state: "id Name total" for every total that is not 0, " (cap)" where cappedMask has the
// stat's bit; "all 0" when none
std::string GetMWMetaBonusText(MWMetaBonusVector const& bonus, MWMetaStatMask const& cappedMask);

// The spec switch under way (spec 4.4), memory only: never saved, so a logout or a crash lands nothing.  A timer of MW.Meta.SpecSwitchMs, or, with
// MW.Meta.SpecSwitchSpell set, that spell's cast (its landing is Spell::cast's, through Player::OnClassSwitchCastLanded)
struct MWMetaSpecSwitch
{
    bool active = false;
    MWMetaCombo combo;                                      // the live copy it was started for; a landing on any other copy is cancelled
    uint8 spec = 0;                                         // the spec it makes active
    uint32 spellId = 0;                                     // 0: the timer
    bool castLanded = false;
    uint32 startMs = 0;                                     // getMSTime() at the start
    uint32 durationMs = 0;                                  // the timer's length (spell mode: 0, the spell's own cast time rules)
    uint32 mapId = 0;                                       // where it started: a move of more than 0.1 yd, or another map, cancels
    float x = 0.0f;                                         // the world position; on a transport (transportGuid set) its offset on the
    float y = 0.0f;                                         // transport instead (review S2), so riding a boat standing still is no move
    float z = 0.0f;
    uint64 transportGuid = 0;                               // GetTransGUID() raw at the start, 0 none; boarding or leaving one is a move
    uint8 role = 0;                                         // the two roles at the start: a role change mid-switch cancels it (review N2)
    uint8 secondaryRole = 0;
};

// mw_character_meta.flags (MWMetaState::flags; the schema's comment still says "Reserved": applied files are not edited).  T1192: RESET_NOTICE,
// .mwmeta resetall emptied this character's layouts while it was offline or while Meta Progression was off; the next login with Meta on sends
// MW_META_LINE_GM_RESET once and clears the bit (Player::_LoadMetaState)
uint32 constexpr MW_META_ROW_FLAG_RESET_NOTICE = 0x01;

// T1290: one Meta point source (mw_meta_point_source, written by the converter from MetaPointSources.csv; MWMetaMgr::GetPointSources).  Only kind 1
// (a class level milestone of a world) is built; 2 (a quest) and 3 (a first kill) are Astral's and refused at the load
uint8 constexpr MW_META_SOURCE_KIND_LEVEL = 1;

struct MWMetaPointSource
{
    uint16 id = 0;                                          // 1-255 (a uint8 on the wire); mw_character_meta_source.source
    uint8 world = 0;
    uint8 classLevel = 0;                                   // any class record of the world whose max(peak_level, level) is at least this
    uint8 points = 0;
    uint16 achievement = 0;                                 // display only (Achievement.dbc, no criteria); 0 none
    std::string name;
};

// T1290: a source this character was paid for (mw_character_meta_source).  points is the character's own row, and that is what counts: a missing or
// changed mw_meta_point_source never lowers a total (_ResetMetaIfOverspent would empty the layout)
struct MWMetaSourcePaid
{
    uint8 points = 0;
    uint16 map = 0;
    uint32 doneAt = 0;
    bool dirty = false;                                     // the row is not written yet (_SaveMetaState)
};

struct MWMetaState
{
    bool loaded = false;
    bool hasRow = false;                                    // a mw_character_meta row exists
    bool dirty = false;                                     // the mw_character_meta row
    bool wipeAllNodes = false;                              // a role change or .mwmeta resetall: every node row goes first, in the next save
    MWMetaCombo seenCombo;
    uint8 seenRole = 0;
    uint8 seenSecondaryRole = 0;
    uint16 astralEarned = 0;                                // astral_earned as loaded and saved; never counted in a total since 2026-12-15
                                                            // (Nathan: the astral caps are out); kept for the schema, a later round drops it
    uint16 testPoints = 0;
    uint32 gridVersion = 0;
    uint32 stateSeq = 0;
    uint32 lastApplyAt = 0;
    uint32 flags = 0;                                       // mw_character_meta.flags: MW_META_ROW_FLAG_* (T1192)
    uint32 refundedThisLogin = 0;                           // nodes a grid change refunded at this login (state flag 4)
    std::map<MWMetaCombo, MWMetaCopy> copies;
    std::map<uint16, MWMetaSourcePaid> sourcesDone;         // mw_character_meta_source (T1290: _UpdateMetaSources pays them)
    bool sourcesChecked = false;                            // T1290, memory only: this login's first check ran (it says all it found in one line)
    std::vector<std::string> pendingLines;                  // chat lines found while loading, sent once in the world
    // 30-M2a-2 (Player::MarkMetaPointsDirty, Player::_UpdateMetaPoints), memory only.  pointsDirty: a peak or a reported level of a class may have
    // moved, so the live copy's points are worked out at the next update; pointsAnnounce: a rise found then gets its chat line.  writePending: the
    // dirty Meta rows go out in an immediate Meta-only transaction at the next update; peakWritePending: that write also raises the stored
    // peak_level of the live pair's records even when no Meta row is dirty (.mwmeta peak).  They survive a class switch's reload (the state is kept)
    bool pointsDirty = false;
    bool pointsAnnounce = false;
    bool writePending = false;
    bool peakWritePending = false;
    // 30-M2b-core, memory only.  lastResult: the outcome of the last op 0-3 (spec 8.1's lastResult, for 30-M4's state message).  lastApplyMs: getMSTime()
    // of the last accepted op 0-2 (applyStamped false: none yet), for MW.Meta.ApplyIntervalMs; the column last_apply_at keeps whole seconds, too
    // coarse for it.  specSwitch: the spec switch under way
    // (last_apply_at, the column, is the last layout edit: an apply or a reset, not a spec switch start; review N6)
    uint8 lastResult = MW_META_RESULT_OK;
    bool applyStamped = false;
    uint32 lastApplyMs = 0;
    MWMetaSpecSwitch specSwitch;
    // 30-M3a-core (spec 6.2, 10.1, 10.3; Player::RecomputeMetaBonus), memory only.  The vector itself is Player::m_mwMetaBonus (read inline at the read
    // sites).  bonusApplied: the vector as the stats, the speeds and OnPlayerMetaBonusChanged last saw it; bonusUnapplied: the vector differs from it (a
    // compute while loading or inside a class switch), so the next point in the world applies it.  bonusDirty: work it out again at the next update (a
    // .mwmeta tune, .reload config, a map arrival with a PvP scale to change).  What the last compute was built with: whether a flag-1 (out of combat
    // only) effect was in the layout, whether the character was in combat, the PvP scale used, which stats a cap clamped
    MWMetaBonusVector bonusApplied = { };
    bool bonusUnapplied = false;
    bool bonusDirty = false;
    bool bonusHasOutOfCombat = false;
    bool bonusBuiltInCombat = false;
    float bonusBuiltScale = 1.0f;
    MWMetaStatMask bonusCappedMask;                         // bit n: stat n's total was clamped by its mw_meta_cap row (30-M3b: a bitset, C0b)
    uint32 bonusComputes = 0;                               // computes that changed the vector, and applies (for .mwmeta state and the proofs)
    uint32 bonusApplies = 0;
    // 30-M3b-core, memory only.  bonusFormRefresh: a game form started or ended (Player::_OnMetaGameFormChanged), so the numbers that depend on the
    // form (site 1's world rule, the crit chance of 7 and the attack speed of 8 stored in the stats) are worked out again at the next update in the
    // world, without OnPlayerMetaBonusChanged (the vector itself did not change).  attackSpeedApplied: the stat 8 total the attack timers carry now
    // (Unit::ApplyAttackTimePercentMod, a delta: the old one is taken off before the new one goes on, plan R10); it survives a class switch's reload
    // as the timers' percent does.  bonusHasTick: 11, 12 or 49 is above 0, so Player::Update runs the 1 s Meta tick (_UpdateMetaRegen); the tick's
    // timer and the fractions it carries (health, the three Mystic pools: mana, Ragnarok SP, City of Heroes endurance; each pet by its raw guid)
    bool bonusFormRefresh = false;
    float attackSpeedApplied = 0.0f;
    bool bonusHasTick = false;
    uint32 regenTimerMs = 0;
    float regenHealthCarry = 0.0f;
    float regenPowerCarry[3] = { 0.0f, 0.0f, 0.0f };
    std::map<uint64, float> regenPetCarry;
    // 30-M3b-core (stat 46 on the client, probes p46/p46b): a cooldown whose locking time Meta changed: the spell, its NEW time (ms) and the
    // SMSG_SPELL_COOLDOWN flags (INCLUDE_GCD only for an instant cast with a GCD), reset on the client after the cast's SMSG_SPELL_GO
    // (Player::FlushMetaCooldownDeltas)
    struct MetaClientCooldown
    {
        uint32 spellId;
        uint32 lockMs;
        uint8 flags;
    };
    std::vector<MetaClientCooldown> cooldownDeltas;
    // 30-M4 (spec 8.1), memory only.  stateSendPending: SMSG_MW_META_STATE goes at the next update in the world (Player::_FlushMetaState): set at the
    // login, by every op's end (_OnMetaStateChanged), a points rise, a grant or revoke, a role or pair change and every class switch's end, a game
    // form's start and end, a tune; an answer to the client's own 0x56C/0x56D goes at once and clears it.  stateSends: states sent (for the proofs)
    bool stateSendPending = false;
    uint32 stateSends = 0;
    // 30-M4b: the echo the owed busy state carries (the flood's first excess 0x56D of a window, Player::MarkMetaStateOwed): sent with the next state
    // (SendMetaState), then cleared; 0 none.  Dropped while Meta is off (no push then)
    uint32 owedEchoApplyId = 0;
    uint8 owedEchoResult = 0;
    uint32 owedEchoStateSeq = 0;
};

// 30-M2a-2 (spec 4.2, 5.1-5.3): a copy's points as worked out now (Player::GetMetaPoints).  Index 0 is the combo's a record (the Primary), 1 its
// b record (the Secondary).  Since 2026-12-15 (Nathan: Meta Points from the Primary only) index 1 is never worked out: all 0, kept so the arrays
// keep their shape (the wire's share list sends index 0 alone).  No side effects: the stored earned is never raised by the read
struct MWMetaPoints
{
    uint16 num[2] = { 0, 0 };                               // the Primary's progress (GetMetaProgress): level-ups gained / level-ups to the top
    uint16 den[2] = { 0, 0 };                               // of its path; den 0 = no points (no answer, or a top of 1)
    uint8 level[2] = { 0, 0 };                              // the record's max(peak_level, level), for the text; 0 no record
    bool hasRecord[2] = { false, false };
    uint16 half[2] = { 0, 0 };                              // MWMetaMgr::PointsFor(num, den): the Primary's points; [1] always 0
    uint16 computed = 0;                                    // half[0]
    uint16 levelMax = 0;                                    // MW.Meta.MaxPoints (whatever the Secondary)
    uint16 storedEarned = 0;                                // the copy's earned as held now (0: no copy yet)
    uint16 earned = 0;                                      // max(storedEarned, computed)
    uint16 astral = 0;                                      // astralEarned as held, for the GM text only: never counted (2026-12-15)
    uint16 test = 0;                                        // test_points as held
    bool testCounted = false;                               // MW.Meta.TestGrants is 1
    uint16 sources = 0;                                     // T1290: the points of the sources done (the character's rows), whatever the pair
    uint32 maxEarnable = 0;                                 // T1290: levelMax + sources + the sources still to earn (+ test while counted)
    uint32 total = 0;                                       // earned + sources (+ test while counted); astral is not counted
    uint32 spent = 0;                                       // the copy's active spec
    int32 free = 0;                                         // total - spent (below 0 after a revoke or with TestGrants off: spec 4.2; the live layout is then reset, _ResetMetaIfOverspent)
};

#endif
