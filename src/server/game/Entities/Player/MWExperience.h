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

// MergedWorlds cross-world experience (MWDevNotes research 37 Revision 1; scratch\lane\e37\PLAN.md Rev 1), chunk 37-E1: the per-world baseline
// tables (the ordinary same-level kill of each level, D1930/D1933), their overrides (world table mw_world_xp_baseline), the MW.Experience.* keys
// and the share math.  37-E2 adds the entry (Player::AwardBodyExperience) that reads these tables, behind the gate below.
//
// Tables: Azeroth (0) is built by the core from Acore::XP::BaseGain(L, L, band(L)) x Rate.XP.Kill (D1934); Norrath (5) reads Azeroth's rows
// (O-178: one shared table); every other world with a registered handler is asked MWClassWorldHandler::BuildExperienceBaseline per level.  Then
// the override rows replace single fields of single levels and a level with no value between two known ones is filled on the line between them
// (D1933).  A level below the first known row stays 0 (no share, D1947); levels above the world's top are not holes.  Levels 1-100; above 100
// reads row 100.
//
// Override rows (review S2): absolute values at current rates (an Azeroth row is NOT rescaled by Rate.XP.Kill: retune it when the rate
// changes).  A field of 0 means "not overridden": base_xp 0 keeps the built (or filled) base, job_xp 0 keeps the built (or filled) job; a row
// with both 0 sets nothing.  There is no "no share at this level" override.  Job has its own fill: its anchors are the levels whose job came
// from the handler or an override (> 0), and a level with a base value between two of them takes the job line, so a base-only override never
// drags its neighbors' job toward 0.  A world database without the mw_world_xp_baseline table (world SQL not applied) builds without
// overrides and logs one WARN (review S6); it never aborts.
//
// Threads: the tables are an immutable snapshot (std::shared_ptr<MWXPTables const>) swapped under a small reader mutex; readers copy the pointer
// once per award and never block a rebuild for longer than that copy.  Every rebuild (Build, RebuildWorld) is copy-modify-swap under one writer
// mutex, so two rebuilds never lose each other's rows.  Build reads mw_world_xp_baseline (world thread: startup, .reload config,
// .mwclass xp reload); RebuildWorld reapplies the override rows read by the last Build and never reads the database, so a module may call it
// from its own thread.  No award reads the database.
//
// LOCK CONTRACT for modules (review S1): MWClassWorldHandler::BuildExperienceBaseline runs WHILE the writer mutex is held, from Build (world
// thread, at startup and at every .reload config / .mwclass xp reload) and from RebuildWorld (the calling thread), possibly at the same time as
// the module's own reload on another thread.  So: (1) guard the tables BuildExperienceBaseline reads with the module's own lock; (2) never call
// RebuildWorld (or anything that calls it) from inside BuildExperienceBaseline (the writer mutex is not recursive: self-deadlock); (3) never
// call RebuildWorld while holding a lock that BuildExperienceBaseline takes (lock-order inversion with a concurrent Build: deadlock).  Reload
// your tables, release your lock, then call RebuildWorld.
//
// Chunk 37-E2: the entry, uint32 Player::AwardBodyExperience(MWXPAward const&) (PlayerClassSet.cpp), called by Player::GiveXP before its clamp
// guard, by RewardQuest's money branch, by the exploration branch at the max/park, and later by the modules (37-E4..E6).  THE GATE: it does
// nothing at all (returns the amount, reads no table, calls no hook) unless AreSharesOn(): MW.Experience.Enable 2 (forced, rig only), or
// Enable 1 AND a module declared the Secondary experience pool retired (DeclareSecondaryPoolRetired, 37-E4, from its OnAfterConfigLoad).  The
// declaration is runtime state: LoadConfig never clears it, so .reload config keeps shares on (design check S2).  On trunk before 37-E4 nobody
// declares, so the entry is dark and every award path is byte-identical to E1.

#ifndef MW_EXPERIENCE_H
#define MW_EXPERIENCE_H

#include "Define.h"
#include "MWWorlds.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define MW_XP_MAX_LEVEL 100

class Unit;

// One award a body earned (spec 4.1; PLAN Rev 1, T578 LC-8).  Brace-initialized by callers in this order: { world, bodyLevel, amount, source,
// victim, primaryTakes }; nothing is ever inserted between these fields.  Pass the source as uint8(...) (PlayerXPSource, Player.h)
struct MWXPAward
{
    uint8 world = 0;            // the world whose RULES valued amount (T578 LC-8): a stock award is MW_WORLD_AZEROTH (one shared table, O-178)
    uint32 bodyLevel = 0;       // L_b: the level those rules valued it against (stock: GetLevel() at the award, the clamped play level when clamped)
    uint64 amount = 0;          // A: after character-wide factors, before game-bound bonuses (rest, RaF, favored zone, patrol, card bonuses)
    uint8 source = 0;           // PlayerXPSource (Player.h): 0-4 stock, 16+ a module report (IsModuleXPSource)
    Unit* victim = nullptr;     // the creature, or null
    bool primaryTakes = true;   // T961: true when the Primary is paid this award as experience in its own system (stock GiveXP, and a module's RO/CoH kill or quest
                                // paid as experience); false only when it is paid in money (RewardQuest's money branch), so only Secondary/Bonus shares
};

enum MWXPRowState : uint8
{
    MW_XP_ROW_NONE      = 0,    // no value: a share against this level is nothing (D1947)
    MW_XP_ROW_BUILT     = 1,    // the core's formula (Azeroth) or the world handler's BuildExperienceBaseline
    MW_XP_ROW_FILLED    = 2,    // a hole filled on the line between its known neighbors (D1933)
    MW_XP_ROW_OVERRIDE  = 3     // a mw_world_xp_baseline row
};

// One world's rows; index 0 is unused
struct MWXPWorldRows
{
    double base[MW_XP_MAX_LEVEL + 1] = { };
    double job[MW_XP_MAX_LEVEL + 1] = { };      // Ragnarok's job table (D1943); 0 elsewhere
    uint8 state[MW_XP_MAX_LEVEL + 1] = { };     // MWXPRowState
};

struct MWXPTables
{
    MWXPWorldRows worlds[MAX_MW_WORLDS];
    bool built[MAX_MW_WORLDS] = { };            // the world's rows were asked for (Azeroth, a world with a handler, a world with override rows)
};

struct MWXPOverride
{
    uint8 level = 0;
    double base = 0.0;
    double job = 0.0;
};

// What one world's build gave (the startup and reload lines, .mwclass xp baseline)
struct MWXPWorldSummary
{
    uint32 built = 0;                           // levels the formula or the handler gave and no override row replaced
    uint32 overrides = 0;                       // override rows that set a value
    uint32 ignored = 0;                         // override rows that set nothing (both fields 0, or only job_xp at a level with no base)
    uint8 top = 0;                              // the highest level with a value
    std::vector<uint8> filled;                  // holes filled between two known levels
    std::vector<uint8> unfilled;                // levels below the first known one: 0, no share
};

// MW.Experience.*, read by LoadConfig only (startup, .reload config).  Config only: runtime state (37-E2's "the Secondary pool is retired"
// interlock, declared by a module from OnAfterConfigLoad) is kept outside this struct, so a reload never clears it (design check S2)
struct MWXPConfig
{
    uint8 enable = 1;                           // 0 off, 1 on once the pool's owner retired it (37-E4), 2 forced on (rig only): AreSharesOn
    float secondaryShare = 50.0f;               // percent (O-031)
    float maxLevelsPerAward = 0.5f;             // at most this much of one level of a class per award; 0 = no cap
    bool convert = true;                        // false: the share is SecondaryShare of the raw amount (rollback, X11)
    bool logAwards = false;                     // one INFO line on server.mwclass per award (37-E2)
};

// The share math's input (spec 3.2, 3.6, 3.11; Rev 1 Lane RO answers 1 and 2).  Pure: no table or config is read
struct MWXPShareInput
{
    double amount = 0.0;                        // A: what the body's world gave
    double bodyBaseline = 0.0;                  // B_W(L_b)
    double classBase = 0.0;                     // B_G(L_credit)
    double classJob = 0.0;                      // J_G(L_credit) (Ragnarok); 0 elsewhere
    double sharePct = 50.0;
    bool convert = true;
    bool ownedProgress = false;                 // the class's world owns its progress: base and job, no cap (the module caps, LC-3)
    uint64 levelSpan = 0;                       // a stock class's bar for the cap (XPForLevel(L_c), or XPForLevel(top - 1) at its top); 0 = no cap
    float maxLevelsPerAward = 0.5f;
};

struct MWXPShareResult
{
    double ke = 0.0;                            // KE = A / B_W(L_b); 0 when the baseline is 0
    uint64 base = 0;
    uint64 job = 0;
    bool capped = false;
};

class AC_GAME_API MWExperience
{
public:
    static MWExperience* instance();

    // MW.Experience.* (World::LoadConfigSettings, the world thread, startup and .reload config).  Overwrites the config struct only
    void LoadConfig();
    [[nodiscard]] MWXPConfig const& GetConfig() const { return _config; }
    [[nodiscard]] float GetMaxLevelsPerAward() const { return _config.maxLevelsPerAward; }

    // ---- 37-E2: the gate (PLAN section 4, T920 Q1) ----
    // The Secondary experience pool's owner (mod-everquest, 37-E4) says the pool is gone: from its OnAfterConfigLoad, unconditionally, in the SAME
    // commit that deletes the pool's fill and spend (D1965).  Runtime state: never cleared (not by LoadConfig, not by .reload config).  The first
    // declaration is logged (INFO) and kept; a repeat (every .reload config) is silent.  The world thread (config load)
    void DeclareSecondaryPoolRetired(char const* by);
    [[nodiscard]] bool IsSecondaryPoolRetired() const { return _poolRetired.load(std::memory_order_acquire); }
    // Whether Player::AwardBodyExperience awards anything: Enable 2, or Enable 1 with the pool retired, or a selftest forcing it.  Lock-free; any
    // thread (the config is rewritten only by .reload config while the maps are idle)
    [[nodiscard]] bool AreSharesOn() const
    {
        if (_selfTestForce.load(std::memory_order_acquire))
            return true;
        uint8 const enable = _config.enable;
        return enable == 2 || (enable == 1 && IsSecondaryPoolRetired());
    }
    // The gate in words (the startup/reload closing line, .mwclass xp simulate)
    [[nodiscard]] std::string GateText() const;

    // 37-E3's xp-award selftest: the gate forced on for one scope (and restored), so the case passes with any deployed conf.  Selftests only.
    // PROCESS-GLOBAL: while it lives every player's award is forced on.  Safe only because the selftest harness runs alone on the world thread
    // with the maps joined and no other session in the world; never use it from a map-thread test or with other players online (review E2 N9)
    class ScopedForceForSelfTest
    {
    public:
        ScopedForceForSelfTest() : _was(MWExperience::instance()->_selfTestForce.exchange(true, std::memory_order_acq_rel)) { }
        ~ScopedForceForSelfTest() { MWExperience::instance()->_selfTestForce.store(_was, std::memory_order_release); }
        ScopedForceForSelfTest(ScopedForceForSelfTest const&) = delete;
        ScopedForceForSelfTest& operator=(ScopedForceForSelfTest const&) = delete;
    private:
        bool _was;
    };

    // Builds every world's rows and swaps them in: startup (end of World::SetInitialWorldSettings, before the modules' OnStartup), .reload config,
    // .mwclass xp reload.  Reads mw_world_xp_baseline.  World thread.  One INFO line per built world (and into out, when given)
    void Build(char const* why, std::vector<std::string>* out = nullptr);
    // Rebuilds one world from its handler (or the core's formula for Azeroth) with the override rows of the last Build, and swaps it in.  For a
    // module: at the end of its OnStartup and after it reloaded its own tables (Lane RO A3/LC-2).  No database read.  Any one thread at a time
    // (the writer mutex).  Calls the world's handler under the writer mutex: see the LOCK CONTRACT above (never from inside
    // BuildExperienceBaseline, never while holding a lock it takes)
    void RebuildWorld(uint8 world, char const* why = "module");

    // The current snapshot (never null after the first Build; null before it)
    [[nodiscard]] std::shared_ptr<MWXPTables const> GetTables() const;
    // B_W(level) (job: J_W(level)) of the current snapshot; 0 = none.  Norrath reads Azeroth's rows (O-178)
    [[nodiscard]] double GetBaseline(uint8 world, uint32 level, bool job = false) const;

    // ---- Pure math (the build, .mwclass xp simulate, the selftest; 37-E2's entry) ----
    // The table a world's rows are read from: Norrath -> Azeroth (O-178), every other world its own
    [[nodiscard]] static uint8 TableWorld(uint8 world) { return world == MW_WORLD_NORRATH ? uint8(MW_WORLD_AZEROTH) : world; }
    // The level a row is read at: 0 stays 0, above MW_XP_MAX_LEVEL reads MW_XP_MAX_LEVEL
    [[nodiscard]] static uint8 RowLevel(uint32 level) { return level > MW_XP_MAX_LEVEL ? uint8(MW_XP_MAX_LEVEL) : uint8(level); }
    [[nodiscard]] static double ReadRow(MWXPTables const& tables, uint8 world, uint32 level, bool job);
    // Azeroth's row: BaseGain(L, L, band(L)) x rate; band 1-57 classic, 58-67 Outland, 68+ Northrend (D1934)
    [[nodiscard]] static double AzerothRow(uint8 level, float rate);
    // Applies the override rows (a field of 0 is not overridden), then fills the base holes and, on its own anchors, the job holes (D1933);
    // rows already hold the built values (state BUILT where base > 0)
    static MWXPWorldSummary FinishWorldRows(MWXPWorldRows& rows, std::vector<MWXPOverride> const& overrides);
    // One credit: rounded to the nearest point, at least 1 when KE > 0 and the table value is > 0 (D1947); a stock class capped at
    // maxLevelsPerAward x levelSpan (D1947); an owned class's base and job rounded separately and never capped here (Lane RO answer 1)
    [[nodiscard]] static MWXPShareResult ComputeShare(MWXPShareInput const& in);
    [[nodiscard]] static uint64 RoundCredit(double value, bool atLeastOne);

private:
    MWExperience() = default;

    // Fills one world's rows from the formula or its handler (not the overrides); false: nothing to build (no handler, no override rows)
    bool BuildWorldRows(uint8 world, MWXPWorldRows& rows, std::vector<MWXPOverride> const& overrides) const;
    std::string SummaryLine(uint8 world, MWXPWorldSummary const& summary, bool fromHandler, char const* why) const;
    void Swap(std::shared_ptr<MWXPTables const> tables);

    MWXPConfig _config;

    // Runtime state (never touched by LoadConfig).  37-E2's pool-retired interlock (design check S2: a reload never clears it)
    std::atomic<bool> _poolRetired{ false };
    std::string _poolRetiredBy;                             // who declared it (written once, on the world thread; read by GateText)
    std::atomic<bool> _selfTestForce{ false };              // ScopedForceForSelfTest
    std::vector<MWXPOverride> _overrides[MAX_MW_WORLDS];   // the last Build's rows; guarded by _buildLock
    std::mutex _buildLock;                                  // writers: Build, RebuildWorld
    mutable std::mutex _tablesLock;                         // the snapshot pointer only
    std::shared_ptr<MWXPTables const> _tables;
};

#define sMWExperience MWExperience::instance()

#endif
