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

// MergedWorlds Secondary experience feed (MWDevNotes research 37; retuned by Lane Core's feed50 design, scratch\lane\descope\feed50-design.md,
// Nathan 2026-12-15: "50% of experience or job point gain of a primary also feeds the secondary.  This will apply to any and all worlds").
// The MW.Experience.* keys, the gate, and the share math.  The entry is Player::AwardBodyExperience (PlayerClassSet.cpp).
//
// The feed: every award the Primary earns gives its seated Secondary SecondaryShare percent (default 50) of the award's amount, and of its job
// amount (Ragnarok's job points), each rounded apart.  A flat percent: no conversion between games, no level scaling (37-E1's cross-world
// baseline tables are gone).  Same game only (GameOf): the award's world and the Secondary's class world must be one game, where Azeroth (0)
// and Norrath (5) count as one, so a WoW Primary feeds an EverQuest Secondary and back (both on the stock curve).  A stock (WoW, EverQuest)
// Secondary takes at most MaxLevelsPerAward of one level per award (0 = no cap); a class whose world owns its progress is capped by its module.
// "The gain" is the amount at the report point, before the Primary's own bonuses (rest, Recruit-a-Friend, favored zone; Ragnarok's cards and
// EXPBOOST), so a capped Primary still feeds.  No death loss is mirrored.  The Bonus gets no feed (only its AA path at the Primary's top).
//
// Chunk 37-E2: the entry, uint32 Player::AwardBodyExperience(MWXPAward const&) (PlayerClassSet.cpp), called by Player::GiveXP before its clamp
// guard, by RewardQuest's money branch, by the exploration branch at the max/park, and by the modules.  THE GATE: it does nothing at all
// (returns the amount, calls no hook) unless AreSharesOn(): MW.Experience.Enable 2 (forced, rig only), or Enable 1 AND a module declared the
// Secondary experience pool retired (DeclareSecondaryPoolRetired, from its OnAfterConfigLoad).  The declaration is runtime state: LoadConfig
// never clears it, so .reload config keeps shares on (design check S2).

#ifndef MW_EXPERIENCE_H
#define MW_EXPERIENCE_H

#include "Define.h"
#include "MWWorlds.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class Unit;

// One award a body earned (spec 4.1; PLAN Rev 1, T578 LC-8).  Brace-initialized by callers in this order: { world, bodyLevel, amount, source,
// victim, primaryTakes } and, from feed50, optionally jobAmount last; nothing is ever inserted between these fields (a new field goes at the
// END).  Pass the source as uint8(...) (PlayerXPSource, Player.h)
struct MWXPAward
{
    uint8 world = 0;            // the world whose RULES valued amount (T578 LC-8): a stock award is MW_WORLD_AZEROTH; decides the game (GameOf)
    uint32 bodyLevel = 0;       // the level those rules valued it against (stock: GetLevel() at the award, the clamped play level when clamped)
    uint64 amount = 0;          // after character-wide factors, before game-bound bonuses (rest, RaF, favored zone, patrol, card bonuses)
    uint8 source = 0;           // PlayerXPSource (Player.h): 0-4 stock, 16+ a module report (IsModuleXPSource)
    Unit* victim = nullptr;     // the creature, or null
    bool primaryTakes = true;   // T961: true when the Primary is paid this award as experience in its own system (stock GiveXP, and a module's RO/CoH kill or quest
                                // paid as experience); false only when it is paid in money (RewardQuest's money branch), so only Secondary/Bonus shares
    uint64 jobAmount = 0;       // feed50: Ragnarok's job points of the same award (before cards and JEXPBOOST); 0 elsewhere.  A job-only award feeds job
};

// MW.Experience.*, read by LoadConfig only (startup, .reload config).  Config only: runtime state (37-E2's "the Secondary pool is retired"
// interlock, declared by a module from OnAfterConfigLoad) is kept outside this struct, so a reload never clears it (design check S2)
struct MWXPConfig
{
    uint8 enable = 1;                           // 0 off, 1 on once the pool's owner retired it, 2 forced on (rig only): AreSharesOn
    float secondaryShare = 50.0f;               // percent of the Primary's gain (Nathan 2026-12-15)
    float maxLevelsPerAward = 0.5f;             // at most this much of one level of a stock Secondary per award; 0 = no cap (D11: Nathan decides)
    bool logAwards = false;                     // one INFO line on server.mwclass per award (37-E2)
};

// The share math's input.  Pure: no config is read
struct MWXPShareInput
{
    double amount = 0.0;                        // the award's amount
    double jobAmount = 0.0;                     // the award's job amount (Ragnarok); 0 elsewhere
    double sharePct = 50.0;
    bool ownedProgress = false;                 // the class's world owns its progress: base and job, no cap here (the module caps, LC-3)
    uint64 levelSpan = 0;                       // a stock class's bar for the cap (XPForLevel(L_c), or XPForLevel(top - 1) at its top); 0 = no cap
    float maxLevelsPerAward = 0.5f;
};

struct MWXPShareResult
{
    uint64 base = 0;
    uint64 job = 0;                             // only for a class whose world owns its progress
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
    // The Secondary experience pool's owner (mod-everquest) says the pool is gone: from its OnAfterConfigLoad, unconditionally, in the SAME
    // commit that deletes the pool's fill (D1965).  Runtime state: never cleared (not by LoadConfig, not by .reload config).  The first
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
    // The gate in words (the startup/reload line, .mwclass xp simulate)
    [[nodiscard]] std::string GateText() const;
    // The startup and .reload config line (after the modules' OnAfterConfigLoad, so a declaration shows): the keys and the gate, and one WARN
    // while Enable 2 forces the feed on.  The world thread
    void LogGate(char const* why) const;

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

    // ---- Pure math (the entry, .mwclass xp simulate, the selftest) ----
    // The game a world belongs to: Norrath -> Azeroth (WoW and EverQuest are one game, one shared setup), every other world its own
    [[nodiscard]] static uint8 GameOf(uint8 world) { return world == MW_WORLD_NORRATH ? uint8(MW_WORLD_AZEROTH) : world; }
    // Whether an award valued by awardWorld's rules may feed a class of classWorld (feed50 item 2)
    [[nodiscard]] static bool IsSameGame(uint8 awardWorld, uint8 classWorld) { return GameOf(awardWorld) == GameOf(classWorld); }
    // One credit: base = sharePct of amount, job = sharePct of jobAmount (an owned class only), each rounded to the nearest point and at least 1
    // when its amount is > 0; a stock class's base capped at maxLevelsPerAward x levelSpan (D1947); an owned class never capped here (LC-3)
    [[nodiscard]] static MWXPShareResult ComputeShare(MWXPShareInput const& in);
    [[nodiscard]] static uint64 RoundCredit(double value, bool atLeastOne);

private:
    MWExperience() = default;

    MWXPConfig _config;

    // Runtime state (never touched by LoadConfig).  37-E2's pool-retired interlock (design check S2: a reload never clears it)
    std::atomic<bool> _poolRetired{ false };
    std::string _poolRetiredBy;                             // who declared it (written once, on the world thread; read by GateText)
    std::atomic<bool> _selfTestForce{ false };              // ScopedForceForSelfTest
};

#define sMWExperience MWExperience::instance()

#endif
