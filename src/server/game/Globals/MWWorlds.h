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

#ifndef _MW_WORLDS_H
#define _MW_WORLDS_H

#include "Define.h"
#include <vector>

// MergedWorlds worlds (E:\MW\SHARED.md section 11): which game world an item template or a spell belongs to.  The numbering is the map-world one
// (Maps\MapWorlds.h, SHARED.md section 8), so Norrath (EverQuest) is 5 here; the bank and carried sets count Norrath as 0, which GetBankWorld gives.
//
// The source is MWWorldIDRange.dbc, written by the converter from its ID bands: rows of (Kind, FirstID, LastID, World).  Among the rows of a kind
// whose range holds an ID, the narrowest range wins (a tie goes to the higher row ID); an ID in no range is MW_WORLD_AZEROTH.  The client reads
// the same file with the same rule.  ItemTemplate::World and SpellInfo::World hold the answer for every loaded template and spell.

enum MWWorld : uint8
{
    MW_WORLD_AZEROTH        = 0,    // WoW, and every ID in no range
    MW_WORLD_MIDGARD        = 1,    // Ragnarok Online
    MW_WORLD_PRIMAL_EARTH   = 2,    // City of Heroes
    MW_WORLD_MERIDIAN59     = 3,
    MW_WORLD_GUNBOUND       = 4,
    MW_WORLD_NORRATH        = 5,    // EverQuest
    MAX_MW_WORLDS           = 16
};

// MWWorldIDRange.dbc's Kind column
enum MWWorldIDKind : uint8
{
    MW_WORLD_ID_KIND_ITEM_TEMPLATE  = 0,
    MW_WORLD_ID_KIND_SPELL          = 1,
    MAX_MW_WORLD_ID_KINDS           = 2
};

namespace MWWorlds
{
    // Builds the lookups from sMWWorldIDRangeStore.  Called once at startup, after the DBC stores load and before the spell infos and item
    // templates are built
    void LoadWorldIDRanges();

    // The world of an item template entry or a spell ID, MW_WORLD_AZEROTH when no range holds it.  Lock free from any thread after startup
    uint8 GetItemWorld(uint32 itemEntry);
    uint8 GetSpellWorld(uint32 spellId);

    // "Azeroth", "Midgard", "Primal Earth", "Meridian 59", "GunBound", "Norrath"; "Unknown" for any other number
    char const* GetWorldName(uint8 world);

    // The world bank's and the carried sets' numbering of a world: Norrath shares Azeroth's (0), every other world keeps its number
    uint8 GetBankWorld(uint8 world);

    // Lane Core classset31 step C (first-visit design 4.4, Nathan O-291): the key of a world's class setup, the remembered set of
    // mw_character_world_set.  Azeroth and Norrath keep ONE shared setup, under Azeroth's key (0); every other world keeps its own number.  The same
    // group as MWCharEnum::SharesPlace (a static_assert in MWCharEnum.h holds them together).  Rule checks (mw_world_rule) keep the raw world
    constexpr uint8 SetupKey(uint8 world) { return world == MW_WORLD_NORRATH ? uint8(MW_WORLD_AZEROTH) : world; }

    // MW-DEV W7 (Nathan 2026-12-18 "Only use in its own world"; PLAN-W7 Rev 1): an item's use group.  Azeroth and Norrath are one group (Nathan: no
    // cross-world use outside EverQuest + WoW in this release); every other world is its own.  A player uses an item only on a map of its group
    constexpr uint8 GetItemUseGroup(uint8 world) { return world == MW_WORLD_NORRATH ? uint8(MW_WORLD_AZEROTH) : world; }
    // "Azeroth or Norrath" for that group, else the world's name (GetWorldName)
    char const* GetItemUseGroupName(uint8 world);
    // W7's exemptions: an item usable in every world.  The list is empty (the Integrator, 2026-12-18): an item that is meant to be used across
    // worlds is added here in the change that makes it.  Lock free, any thread
    bool IsItemUsableAnywhere(uint32 itemEntry);
    // MergedWorlds 8i (Nathan O-160, O-217: an allow-list, so GunBound and Meridian 59 are out): the EQWOW world, the only one where legacy (stock)
    // achievement criteria and statistics advance.  Azeroth and Norrath; every other world's achievements are its own (AchievementMgr.cpp)
    constexpr bool IsEQWOWWorld(uint8 world) { return world == MW_WORLD_AZEROTH || world == MW_WORLD_NORRATH; }

    // The equivalence sweep (GM .mwworld sweep, MW-DEV stage 1c): each world module registers the ID band test it used before the core knew
    // worlds, and the command compares it, ID by ID, with GetItemWorld / GetSpellWorld.  Registered from a module's script loader (startup, one
    // thread) and only read after, so no lock
    typedef bool (*SweepTest)(uint32 id);
    struct SweepCheck
    {
        char const* Name = nullptr;
        uint8 Kind = MW_WORLD_ID_KIND_ITEM_TEMPLATE;    // MWWorldIDKind
        uint8 World = MW_WORLD_AZEROTH;                 // The world the old test meant
        SweepTest OldTest = nullptr;                    // The pre-rewrite band
        SweepTest LiveTest = nullptr;                   // The module's helper as it is built now (optional)
    };
    void RegisterSweepCheck(SweepCheck const& check);
    std::vector<SweepCheck> const& GetSweepChecks();
}

#endif
