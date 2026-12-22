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

#ifndef _MW_FOLLOW_H
#define _MW_FOLLOW_H

#include "Define.h"
#include "Optional.h"
#include "UnitDefines.h"
#include <functional>

class Creature;
class Minion;
class Player;
class Unit;
struct MovementInfo;
struct Position;

// MergedWorlds 24-P8 "pets keep up with their owner" (plan E:\MW\mw-dev6\scratch\lane\24p8\PLAN-24P8.md; SHARED "Followers (24-P8)").
// Implemented in TargetedMovementGenerator.cpp beside the follow generator.  A follower is an alive creature in its player's m_Controlled
// (class pets, focused or held; guardians with a pet bar; module guardians; a charm that is not possessed or a vehicle) or its critter, in the
// world on the owner's map, out of combat, whose top motion is FOLLOW on that owner.  No registry: the set is m_Controlled filtered by
// IsFollower.  With MW.PetFollow.KeepUp = 0 the core's follow is stock and GetFollowVelocity answers none.
//
// Threads: the owner's map thread, or the world thread while every map is idle (a GM command, a config reload).  Units are looked up by guid
// on the owner's map, never kept across calls.
namespace MWFollow
{
    // MW.PetFollow.KeepUp, from World::LoadConfigSettings (at startup and at .reload config)
    AC_GAME_API void LoadConfig();
    AC_GAME_API bool IsEnabled();

    // unit follows owner as above (no key test: a pure test)
    AC_GAME_API bool IsFollower(Creature const* unit, Unit const* owner);
    // Every follower of owner, over a copy of m_Controlled and the critter (fn may change m_Controlled); nothing while owner is not in world
    AC_GAME_API void ForEachFollower(Unit* owner, std::function<void(Creature*)> const& fn);
    // For a module that moves its unit itself (its own path or MovePoint): the follow generator's spline velocity toward dest, the owner's
    // speed in motion with the catch-up of a guardian, without IsFollower.  None with the key 0, in combat, possessed, a vehicle, or a guardian
    // without a pet bar (the stock rule): the unit keeps its own speed then
    AC_GAME_API Optional<float> GetFollowVelocity(Creature const* follower, Unit* owner, Position const& dest);
    // Unit::SetSpeed of a player in the world, key on: every follower takes the change (UpdateSpeed, forced) and relaunches (the wake)
    AC_GAME_API void OnOwnerSpeedChanged(Unit* owner, UnitMoveType type);

    // Unit::UpdateSpeed only (run, swim, flight), on a creature a player controls, with its unslowed rate (its own buffs, a pet's 1.15):
    // key on and a follower, the owner's rate when that is higher (the "raised" mark is set); else rate (the mark is cleared).  Its own caps
    // and slows (the normalizing aura, the slow auras, a module's speed hook) are applied after, so a snared follower stays snared
    AC_GAME_API float FloorToOwnerRate(Creature* unit, UnitMoveType type, float rate);
    // The rates of a creature a player controls again (UpdateSpeed, forced: the clients learn a changed rate, an unchanged one sends nothing).
    // Key on and a follower: run, swim and flight (the owner's floor).  Otherwise only the rates the floor raised are worked out again, at any
    // key: the give-back, so a unit P8 never raised (a script's own SetSpeed rate) is never touched, and a reload to key 0 gives every raised
    // rate back
    AC_GAME_API void RefreshRates(Creature* unit);
    // Player::_OnClassPetMinion's angle spread (key on): sets pet's follow angle, marks it when it is not stock's (a follow relaunch with the
    // key 0 puts stock's back), and makes a following pet follow again on it
    AC_GAME_API void SetClassPetAngle(Minion* pet, Player* owner, float angle);
    // 24-P8b (flight with the owner, super jump).  P8a: false (stock: a follower never flies or jumps with its owner)
    AC_GAME_API bool WantsFlight(Creature const* follower, Unit const* owner);
    AC_GAME_API bool JumpWithOwner(Creature* follower, Player* owner, MovementInfo const& jumpInfo);

    // .mwpet follow's counters for one creature (zero when it never relaunched as a player's follower)
    struct FollowStats
    {
        uint32 relaunches = 0;
        uint32 leashes = 0;
    };
    AC_GAME_API FollowStats GetStats(Creature const* unit);
}

#endif
