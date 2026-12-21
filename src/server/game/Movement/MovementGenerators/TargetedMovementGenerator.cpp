/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "TargetedMovementGenerator.h"
#include "Config.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "Log.h"
#include "MWFollow.h"
#include "Map.h"
#include "MoveSplineInit.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "Spell.h"
#include "Transport.h"
#include <algorithm>
#include <atomic>
#include <vector>

static bool IsMutualChase(Unit* owner, Unit* target)
{
    if (target->GetMotionMaster()->GetCurrentMovementGeneratorType() != CHASE_MOTION_TYPE)
        return false;

    return target->GetVictim() == owner;
}

inline float GetChaseRange(Unit const* owner, Unit const* target)
{
    float hitboxSum = owner->GetCombatReach() + target->GetCombatReach();

    float hoverDelta = owner->GetHoverHeight() - target->GetHoverHeight();
    if (hoverDelta != 0.0f)
        return std::sqrt(std::max(hitboxSum * hitboxSum - hoverDelta * hoverDelta, 0.0f));

    return hitboxSum;
}

template<class T>
bool ChaseMovementGenerator<T>::PositionOkay(T* owner, Unit* target, Optional<float> maxDistance, Optional<ChaseAngle> angle)
{
    float const distSq = owner->GetExactDistSq(target);

    // Distance between owner(chaser) and target is greater than the allowed distance.
    if (maxDistance && distSq > G3D::square(*maxDistance))
        return false;

    // owner's relative angle to its target is not within boundaries
    if (angle && !angle->IsAngleOkay(target->GetRelativeAngle(owner)))
        return false;

    // owner cannot see its target
    if (!owner->IsWithinLOSInMap(target))
        return false;
    return true;
}

template<class T>
void ChaseMovementGenerator<T>::SetOffsetAndAngle(std::optional<ChaseRange> dist, std::optional<ChaseAngle> angle)
{
    _range = dist;
    _angle = angle;
    _fallbackPositioning = false;
    _lastTargetPosition.reset();
}

template<class T>
void ChaseMovementGenerator<T>::SetNewTarget(Unit* target)
{
    SetTarget(target);
    _fallbackPositioning = false;
    _lastTargetPosition.reset();
}

template<class T>
void ChaseMovementGenerator<T>::DistanceYourself(T* owner, float distance)
{
    // make a new path if we have to...
    if (!i_path)
        i_path = std::make_unique<PathGenerator>(owner);

    float x, y, z;
    GetTarget()->GetNearPoint(owner, x, y, z, owner->GetBoundaryRadius(), distance, GetTarget()->GetAngle(owner));
    if (DispatchSplineToPosition(owner, x, y, z, false, false, 0.f, false, false))
    {
        m_currentMode = CHASE_MODE_DISTANCING;
        if constexpr (!std::is_same_v<T, Player>)
        {
            owner->AI()->DistancingStarted();
        }
    }
}

template<class T>
bool ChaseMovementGenerator<T>::DispatchSplineToPosition(T* owner, float x, float y, float z, bool walk, bool cutPath, float maxTarget, bool forceDest, bool target)
{
    Creature* cOwner = owner->ToCreature();
    G3D::Vector3 const targetPos = GetTarget()->GetPosition();

    if (owner->IsHovering())
        owner->UpdateAllowedPositionZ(x, y, z);

    auto isPathUsable = [&]()
    {
        uint32 pathType = i_path->GetPathType();
        if (pathType & PATHFIND_NOPATH)
            return false;

        // For pets, treat incomplete paths as failures to avoid clipping through geometry
        // Players and Player-controlled units have more erratic movement, skip failure
        if (cOwner && (cOwner->IsPet() || cOwner->IsControlledByPlayer())
            && !GetTarget()->IsCharmedOwnedByPlayerOrPlayer())
            if (pathType & PATHFIND_INCOMPLETE)
                return false;

        return true;
    };

    bool pathFailed = !i_path->CalculatePath(x, y, z, forceDest) || !isPathUsable();
    bool usedFallback = false;

    // Targets with an oversized combat reach can stand entirely over unwalkable space
    // (e.g. Kologarn) so pathing to their center or to an angled near point (pets chase
    // to behind the target, which may hang over the void) fails even though the melee
    // ring covers the navmesh. Retry against the nearest point on the ring, ignoring the
    // chase angle, via GetNearPoint2D: GetNearPoint's LoS repositioning must be avoided
    // here, it can rotate the point to the far side of the target.
    if (pathFailed && (!_range || _range->MaxRange <= CONTACT_DISTANCE)
        && !GetTarget()->IsCharmedOwnedByPlayerOrPlayer() && GetTarget()->GetCombatReach() > NOMINAL_MELEE_RANGE)
    {
        GetTarget()->GetNearPoint2D(owner, x, y, 0.0f, GetTarget()->GetAngle(owner));
        z = targetPos.z;
        owner->UpdateAllowedPositionZ(x, y, z);
        if (std::abs(z - targetPos.z) < maxTarget)
        {
            pathFailed = !i_path->CalculatePath(x, y, z, forceDest) || !isPathUsable();
            // the destination already lies on the melee ring, nothing to cut
            cutPath = false;

            if (!pathFailed)
                usedFallback = true;
        }

        if (pathFailed)
        {
            // If the nearest point on the melee ring is also unpathable (e.g. Brain of Yogg-Saron
            // where the 30yd combat reach extends beyond the room's walls into geometry, but the
            // floor directly underneath the target is walkable), fall back to pathing directly
            // toward the target's ground position and cut the path once within combat range.
            float groundZ = targetPos.z;
            owner->UpdateAllowedPositionZ(targetPos.x, targetPos.y, groundZ);
            if (std::abs(groundZ - targetPos.z) < maxTarget)
            {
                x = targetPos.x;
                y = targetPos.y;
                z = groundZ;
                pathFailed = !i_path->CalculatePath(x, y, z, forceDest) || !isPathUsable();
                cutPath = true;
                if (!pathFailed)
                    usedFallback = true;
            }
        }
    }

    if (pathFailed)
    {
        _fallbackPositioning = false;
        if (cOwner)
        {
            cOwner->SetCannotReachTarget(GetTarget()->GetGUID());

            if (cOwner->IsPet() || cOwner->IsControlledByPlayer())
                cOwner->AttackStop();
        }

        owner->StopMoving();
        return false;
    }

    _fallbackPositioning = usedFallback;

    if (cutPath)
        i_path->ShortenPathUntilDist(targetPos, maxTarget);

    if (cOwner)
    {
        cOwner->SetCannotReachTarget();
    }

    owner->AddUnitState(UNIT_STATE_CHASE_MOVE);
    i_recalculateTravel = true;

    Movement::MoveSplineInit init(owner);
    init.MovebyPath(i_path->GetPath());
    if (target)
        init.SetFacing(GetTarget());
    init.SetWalk(walk);
    init.Launch();

    return true;
}

template<class T>
bool ChaseMovementGenerator<T>::DoUpdate(T* owner, uint32 time_diff)
{
    if (!GetTarget() || !GetTarget()->IsInWorld() || !owner->IsInMap(GetTarget()))
        return false;

    if (!owner || !owner->IsAlive())
        return false;

    if (owner->HasUnitState(UNIT_STATE_NO_COMBAT_MOVEMENT)) // script paused combat movement
    {
        owner->StopMoving();
        _lastTargetPosition.reset();
        return true;
    }

    Creature* cOwner = owner->ToCreature();
    bool isStoppedBecauseOfCasting = cOwner && cOwner->IsMovementPreventedByCasting();

    // the owner might be unable to move (rooted or casting), or we have lost the target, pause movement
    if (owner->HasUnitState(UNIT_STATE_NOT_MOVE) || HasLostTarget(owner) || isStoppedBecauseOfCasting)
    {
        // Every time a caster mob stops to cast a spell, the leash timer ticks down. Once the timer expires, the mob evades and walks home.
        owner->StopMoving();
        _lastTargetPosition.reset();

        if (cOwner)
            cOwner->SetCannotReachTarget();

        return true;
    }

    bool forceDest =
        //(cOwner && (cOwner->isWorldBoss() || cOwner->IsDungeonBoss())) || // force for all bosses, even not in instances
        (GetTarget()->IsPlayer() && GetTarget()->ToPlayer()->IsGameMaster()) || // for .npc follow
        (owner->CanFly())
        ; // closes "bool forceDest", that way it is more appropriate, so we can comment out crap whenever we need to

    Unit* target = GetTarget();

    bool mutualChase = IsMutualChase(owner, target);
    bool const mutualTarget = target->GetVictim() == owner;
    float const chaseRange = GetChaseRange(owner, target);
    float const meleeRange = owner->GetMeleeRange(target);
    float const minTarget = (_range ? _range->MinTolerance : 0.0f) + chaseRange;
    float const maxRange = _range ? _range->MaxRange + chaseRange : meleeRange; // melee range already includes hitboxes
    float const maxTarget = _range ? _range->MaxTolerance + chaseRange : CONTACT_DISTANCE + chaseRange;

    Optional<ChaseAngle> angle = (mutualChase || _fallbackPositioning) ? Optional<ChaseAngle>() : _angle;

    // Prevent almost infinite spinning of mutual targets.
    if (angle && !mutualChase && _mutualChase && mutualTarget && chaseRange < meleeRange)
    {
        angle = Optional<ChaseAngle>();
        mutualChase = true;
    }

    // Prevent almost infinite spinning for pets with mutualTarget
    // _mutualChase is false for previous check
    if (angle && !mutualChase && !_mutualChase && mutualTarget && chaseRange < meleeRange && cOwner && cOwner->IsPet())
    {
        angle = Optional<ChaseAngle>();
        mutualChase = true;
    }

    // periodically check if we're already in the expected range...
    i_recheckDistance.Update(time_diff);
    if (i_recheckDistance.Passed())
    {
        i_recheckDistance.Reset(400); // Sniffed value

        if (m_currentMode != CHASE_MODE_DISTANCING)
        {
            if (i_recalculateTravel && PositionOkay(owner, target, _movingTowards ? maxTarget : Optional<float>(), angle))
            {
                if ((owner->HasUnitState(UNIT_STATE_CHASE_MOVE) && !target->isMoving() && !mutualChase) || _range)
                {
                    i_recalculateTravel = false;
                    i_path = nullptr;
                    if (cOwner)
                        cOwner->SetCannotReachTarget();
                    owner->StopMoving();
                    owner->SetInFront(target);
                    MovementInform(owner);
                    return true;
                }
            }
        }
    }

    // if we're done moving, we want to clean up
    if (owner->HasUnitState(UNIT_STATE_CHASE_MOVE) && owner->movespline->Finalized())
    {
        i_recalculateTravel = false;
        i_path = nullptr;
        owner->ClearUnitState(UNIT_STATE_CHASE_MOVE);
        owner->SetInFront(target);

        if (cOwner)
            cOwner->SetCannotReachTarget();

        MovementInform(owner);
    }

    if (cOwner)
    {
        if (i_recalculateTravel)
            i_leashExtensionTimer.Reset(cOwner->GetAttackTime(BASE_ATTACK));
    }

    if (m_currentMode == CHASE_MODE_DISTANCING)
        return true;

    // if the target moved, we have to consider whether to adjust
    if (!_lastTargetPosition || target->GetPosition() != _lastTargetPosition.value() || mutualChase != _mutualChase || !owner->IsWithinLOSInMap(target))
    {
        _lastTargetPosition = target->GetPosition();
        _mutualChase = mutualChase;
        _fallbackPositioning = false;
        angle = mutualChase ? Optional<ChaseAngle>() : _angle;
        if (owner->HasUnitState(UNIT_STATE_CHASE_MOVE) || !PositionOkay(owner, target, maxTarget, angle))
        {
            // can we get to the target?
            if (cOwner && !target->isInAccessiblePlaceFor(cOwner))
            {
                cOwner->SetCannotReachTarget(target->GetGUID());
                cOwner->StopMoving();
                i_path = nullptr;
                return true;
            }

            // figure out which way we want to move
            float x, y, z;
            target->GetPosition(x, y, z);
            bool withinRange = owner->IsInDist(target, maxRange);
            bool withinLOS = owner->IsWithinLOS(x, y, z);
            bool moveToward = !(withinRange && withinLOS);

            // make a new path if we have to...
            if (!i_path || moveToward != _movingTowards)
                i_path = std::make_unique<PathGenerator>(owner);
            else
                i_path->Clear();

            // Predict chase destination to keep up with chase target
            float additionalRange = 0;
            bool predictDestination = !mutualChase && target->isMoving();
            if (predictDestination)
            {
                UnitMoveType moveType = MOVE_RUN;
                if (target->CanFly())
                    moveType = target->HasUnitMovementFlag(MOVEMENTFLAG_BACKWARD) ? MOVE_FLIGHT_BACK : MOVE_FLIGHT;
                else
                {
                    if (target->IsWalking())
                        moveType = MOVE_WALK;
                    else
                        moveType = target->HasUnitMovementFlag(MOVEMENTFLAG_BACKWARD) ? MOVE_RUN_BACK : MOVE_RUN;
                }
                float speed = target->GetSpeed(moveType) * 0.5f;
                additionalRange = owner->GetExactDistSq(target) < G3D::square(speed) ? 0 : speed;
            }

            bool shortenPath;

            // if we want to move toward the target and there's no fixed angle...
            if (moveToward && !angle)
            {
                // ...we'll pathfind to the center, then shorten the path
                shortenPath = true;
            }
            else
            {
                // otherwise, we fall back to nearpoint finding
                target->GetNearPoint(owner, x, y, z, (moveToward ? maxTarget : minTarget) - chaseRange - additionalRange, 0, angle ? target->ToAbsoluteAngle(angle->RelativeAngle) : target->GetAngle(owner));
                shortenPath = false;
            }

            bool walk = false;
            if (cOwner && !cOwner->IsPet())
            {
                switch (cOwner->GetMovementTemplate().GetChase())
                {
                    case CreatureChaseMovementType::CanWalk:
                        walk = owner->IsWalking();
                        break;
                    case CreatureChaseMovementType::AlwaysWalk:
                        walk = true;
                        break;
                    default:
                        break;
                }
            }

            DispatchSplineToPosition(owner, x, y, z, walk, shortenPath, maxTarget, forceDest, true);
        }
    }

    return true;
}

//-----------------------------------------------//
template<>
void ChaseMovementGenerator<Player>::DoInitialize(Player* owner)
{
    i_path = nullptr;
    _lastTargetPosition.reset();
    _fallbackPositioning = false;
    owner->StopMoving();
    owner->AddUnitState(UNIT_STATE_CHASE);
}

template<>
void ChaseMovementGenerator<Creature>::DoInitialize(Creature* owner)
{
    i_path = nullptr;
    _lastTargetPosition.reset();
    _fallbackPositioning = false;
    i_recheckDistance.Reset(0);
    i_leashExtensionTimer.Reset(owner->GetAttackTime(BASE_ATTACK));
    owner->AddUnitState(UNIT_STATE_CHASE);
}

template<class T>
void ChaseMovementGenerator<T>::DoFinalize(T* owner)
{
    owner->ClearUnitState(UNIT_STATE_CHASE | UNIT_STATE_CHASE_MOVE);
    if (Creature* cOwner = owner->ToCreature())
    {
        cOwner->SetCannotReachTarget();
    }
}

template<class T>
void ChaseMovementGenerator<T>::DoReset(T* owner)
{
    DoInitialize(owner);
}

template<class T>
void ChaseMovementGenerator<T>::MovementInform(T* owner)
{
    if (!owner->IsCreature())
        return;

    switch (m_currentMode)
    {
        default:
        {
            // Pass back the GUIDLow of the target. If it is pet's owner then PetAI will handle
            if (CreatureAI* AI = owner->ToCreature()->AI())
                AI->MovementInform(CHASE_MOTION_TYPE, GetTarget()->GetGUID().GetCounter());
            break;
        }
        case CHASE_MODE_DISTANCING:
        {
            if (CreatureAI* AI = owner->ToCreature()->AI())
                AI->DistancingEnded();
            break;
        }
    }

    m_currentMode = CHASE_MODE_NORMAL;
}

//-----------------------------------------------//

// Sniffed: a pet catching up to its owner tops out at 2.6x the owner's current run speed.
constexpr float FOLLOW_CATCHUP_MAX_MULTIPLIER = 2.6f;

static float GetTargetSpeedInMotion(Unit* target)
{
    if (!target->movespline->Finalized())
        return target->movespline->Velocity();

    return target->GetSpeed(target->m_movementInfo.GetSpeedType());
}

static Optional<float> GetVelocity(Unit* owner, Unit* target, G3D::Vector3 const& dest, bool playerPet)
{
    Optional<float> speed = {};
    if (owner->IsInCombat() || owner->IsVehicle() || owner->HasUnitFlag(UNIT_FLAG_POSSESSED))
        return speed;

    // Guardians without a pet bar (Mirror Image, Shaman Elementals, ...) keep their own run speed.
    if (owner->IsGuardian() && !owner->IsControllableGuardian())
        return speed;

    bool isPetLike = owner->IsPet() || owner->IsGuardian() || owner->GetGUID() == target->GetCritterGUID() || owner->GetCharmerOrOwnerGUID() == target->GetGUID();

    // For pets/guardians/critters or creature-to-creature follow: sync with target's speed
    if (isPetLike || (owner->IsCreature() && target->IsCreature()))
    {
        speed = GetTargetSpeedInMotion(target);

        if (playerPet)
        {
            float distance = owner->GetDistance2d(dest.x, dest.y) - target->GetObjectSize() - (*speed / 2.f);
            if (distance > 0.f)
            {
                float const multiplier = std::min(1.f + (distance / 10.f), FOLLOW_CATCHUP_MAX_MULTIPLIER);
                *speed *= multiplier;
            }
        }
    }

    return speed;
}

static Position const PredictPosition(Unit* target)
{
    Position pos = target->GetPosition();
    // 0.5 - it's time (0.5 sec) between starting movement opcode (e.g. MSG_MOVE_START_FORWARD) and MSG_MOVE_HEARTBEAT sent by client
    float speed = target->GetSpeed(target->m_movementInfo.GetSpeedType()) * 0.5f;
    float orientation = target->GetOrientation();

    if (target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_FORWARD))
    {
        pos.m_positionX += cos(orientation) * speed;
        pos.m_positionY += std::sin(orientation) * speed;
    }
    else if (target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_BACKWARD))
    {
        pos.m_positionX -= cos(orientation) * speed;
        pos.m_positionY -= std::sin(orientation) * speed;
    }

    if (target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_STRAFE_LEFT))
    {
        pos.m_positionX += cos(orientation + M_PI / 2.f) * speed;
        pos.m_positionY += std::sin(orientation + M_PI / 2.f) * speed;
    }
    else if (target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_STRAFE_RIGHT))
    {
        pos.m_positionX += cos(orientation - M_PI / 2.f) * speed;
        pos.m_positionY += std::sin(orientation - M_PI / 2.f) * speed;
    }

    return pos;
}

static bool IsValidPredictedPosition(Unit* target, Position const& predicted)
{
    Position current = target->GetPosition();

    if (current.GetExactDist2d(&predicted) > 15.0f)
        return false;

    // Check line of sight from current to predicted to avoid clipping through geometry
    if (!target->IsWithinLOS(predicted.GetPositionX(), predicted.GetPositionY(), predicted.GetPositionZ()))
        return false;

    return true;
}

// MergedWorlds 24-P8a (plan B.3, B.4, B.6): a player's follower's keep-up state lives in its CustomData, not in the generator (no field in
// TargetedMovementGenerator.h, which many objects include).  Written from the follower's map thread (its generator, its owner's SetSpeed,
// its own update) or the world thread while every map is idle
namespace
{
    struct MWFollowState final : DataMap::Base
    {
        uint32 lastCheckTime = 0;       // the leash's last look while far (a longer gap starts a new sample)
        uint32 sampleTime = 0;          // the "cannot close" sample: when, and the 2D distance to the owner then
        float sampleDistance = 0.0f;
        uint32 lastLeashTime = 0;
        bool sampling = false;          // lastCheckTime and the sample are set (it was far at the last look)
        bool leashed = false;           // lastLeashTime is set
        bool wakePending = false;       // set by MWFollow::OnOwnerSpeedChanged, read by the next relaunch (why=wake)
        uint32 raisedTypes = 0;         // 1 << UnitMoveType of each rate MWFollow::FloorToOwnerRate raised (what a give-back works out again)
        bool giveBackPending = false;   // a follow ended with a raised rate: given back at the unit's next update unless a follow starts again
        bool giveBackScheduled = false; // the event that does it is queued
        bool angleSpread = false;       // MWFollow::SetClassPetAngle gave it an angle that is not stock's
        uint32 relaunches = 0;          // .mwpet follow's counters
        uint32 leashes = 0;
    };

    constexpr char const* MW_FOLLOW_STATE = "MW.Follow";
    constexpr float MW_FOLLOW_LEASH_DISTANCE = 20.0f;           // rule (a): farther than this,
    constexpr float MW_FOLLOW_LEASH_CLOSING = 1.0f;             // not this much closer
    constexpr uint32 MW_FOLLOW_LEASH_SAMPLE_MS = 3000;          // over this long
    constexpr float MW_FOLLOW_LEASH_VISIBILITY_MARGIN = 10.0f;  // rule (b): this close to the visibility range (PlayerUpdates removes a pet there)
    constexpr uint32 MW_FOLLOW_LEASH_INTERVAL_MS = 2000;        // one leash per follower at most this often
    constexpr uint32 MW_FOLLOW_LEASH_GAP_MS = 500;              // a look after a longer gap (it was close, or paused) starts a new sample,
                                                                // or after 3 updates when the map runs slower than that
    constexpr UnitMoveType MW_FOLLOW_RATE_TYPES[] = { MOVE_RUN, MOVE_SWIM, MOVE_FLIGHT };

    std::atomic<bool> MWFollowKeepUp{ true };                   // MW.PetFollow.KeepUp

    MWFollowState* GetFollowState(Creature const* unit)
    {
        return unit->CustomData.Get<MWFollowState>(MW_FOLLOW_STATE);
    }

    MWFollowState* GetOrAddFollowState(Creature* unit)
    {
        return unit->CustomData.GetDefault<MWFollowState>(MW_FOLLOW_STATE);
    }

    // The player whose follower unit can be (its charmer or owner), when unit is in the world; never a global lookup
    Unit* GetFollowOwner(Creature const* unit)
    {
        if (!unit->IsInWorld() || !unit->IsControlledByPlayer())
            return nullptr;

        Unit* owner = unit->GetCharmerOrOwner();
        return owner && owner->IsPlayer() ? owner : nullptr;
    }

    // B.3: before a relaunch.  Key on: a follower whose follow began before it was in the world (a pet's load: SetMinion, then AddToMap) took
    // no rate at its follow start; it takes any of run, swim, flight the owner has higher and the floor has not raised yet (a rate the floor
    // raised and the follower's own slow brought down again is left alone).  Key 0: a rate still raised from before a reload is given back
    void SyncFollowerRates(Creature* follower, Unit* owner, bool keepUp)
    {
        MWFollowState const* state = GetFollowState(follower);
        uint32 const raised = state ? state->raisedTypes : 0;
        if (!keepUp)
        {
            if (raised)
                MWFollow::RefreshRates(follower);
            return;
        }

        for (UnitMoveType type : MW_FOLLOW_RATE_TYPES)
            if (follower->GetSpeedRate(type) < owner->GetSpeedRate(type) && !(raised & (1 << type)))
            {
                if (MWFollow::IsFollower(follower, owner))
                    MWFollow::RefreshRates(follower);
                return;
            }
    }

    // Key 0 (a reload from 1): a class pet the spread gave another angle follows on stock's again.  True when the angle was put back
    bool TakeBackSpreadAngle(Creature* follower)
    {
        MWFollowState* state = GetFollowState(follower);
        if (!state || !state->angleSpread || !follower->HasUnitTypeMask(UNIT_MASK_MINION))
            return false;

        state->angleSpread = false;
        static_cast<Minion*>(follower)->SetFollowAngle(PET_FOLLOW_ANGLE);
        return true;
    }

    // B.4 (review Q4, M2): a follower of its player that cannot close the gap is put beside it.  Rule (a): farther than 20 yd and not 1 yd
    // closer over 3 s; rule (b): about to leave the visibility range.  One running back from a fight closes, so it is never put back.  Never
    // while the follower is rooted, stunned, confused, feared or cannot move (the root stays a root), never while the owner rides a transport
    // or falls; rule (a) not while the owner flies (P8a: a follower does not fly; 24-P8b).  One leash per 2 s at most.  True when it was put back
    bool LeashFollower(Creature* follower, Unit* owner, float range, float angle, uint32 diff)
    {
        float const distance = follower->GetExactDist2d(owner->GetPositionX(), owner->GetPositionY());
        if (distance <= MW_FOLLOW_LEASH_DISTANCE)
            return false;

        MWFollowState* state = GetOrAddFollowState(follower);
        uint32 const now = getMSTime();
        bool const blocked = follower->HasUnitState(UNIT_STATE_NOT_MOVE | UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED |
            UNIT_STATE_FLEEING) || owner->GetTransport() || owner->IsFalling() || owner->IsInFlight();
        bool const fresh = !state->sampling || getMSTimeDiff(state->lastCheckTime, now) > std::max(MW_FOLLOW_LEASH_GAP_MS, 3 * diff);
        state->sampling = true;
        state->lastCheckTime = now;
        if (blocked || fresh || owner->IsFlying() || distance <= state->sampleDistance - MW_FOLLOW_LEASH_CLOSING)
        {
            state->sampleTime = now;
            state->sampleDistance = distance;
        }
        if (blocked)
            return false;

        bool const nearEdge = !follower->IsWithinDistInMap(owner, follower->GetMap()->GetVisibilityRange() - MW_FOLLOW_LEASH_VISIBILITY_MARGIN);
        if (!nearEdge && getMSTimeDiff(state->sampleTime, now) < MW_FOLLOW_LEASH_SAMPLE_MS)
            return false;
        if (state->leashed && getMSTimeDiff(state->lastLeashTime, now) < MW_FOLLOW_LEASH_INTERVAL_MS)
            return false;

        // Review M2: still following this owner at this moment (top motion FOLLOW on it, alive, out of combat, same map)
        if (!MWFollow::IsFollower(follower, owner))
            return false;

        // Beside the owner at its follow angle and range, as a pet is placed at its summon (Pet::LoadPetFromDB): WorldObject::GetClosePoint
        // with the follower as the searcher gives a height it may stand or swim at (ground, or the water when both are in it), and the
        // owner's own spot, made allowed for the follower, when that point is out of sight or off the owner's height
        float x, y, z;
        owner->GetClosePoint(x, y, z, follower->GetCombatReach(), range, angle, follower, true);
        // An owner flying (no mount: CoH flight, a flight form) may be higher than that point's ground search: the ground (or the water on it)
        // below, searched without a limit; none found, no leash (P8a: the follower cannot fly there)
        if (owner->IsFlying())
        {
            float const ground = follower->GetMapHeight(x, y, z, true, MAX_FALL_DISTANCE);
            if (ground <= INVALID_HEIGHT)
                return false;
            z = follower->GetMapWaterOrGroundLevel(x, y, ground);
        }

        state->leashed = true;
        state->lastLeashTime = now;
        state->sampling = false;
        ++state->leashes;
        LOG_DEBUG("movement.mwfollow", "MWFollow leash {} owner {}: rule={} d={:.2f} to {:.2f} {:.2f} {:.2f}", follower->GetGUID().ToString(),
            owner->GetGUID().ToString(), nearEdge ? "edge" : "stalled", distance, x, y, z);

        follower->StopMoving();
        follower->NearTeleportTo(x, y, z, owner->GetOrientation());
        return true;
    }

    // B.6: one count and one movement.mwfollow DEBUG line per relaunch of a player's follower.  Key on always; key 0 only while the logger is on
    // (the k0 baseline of the relaunch meter), so key 0 with the logger off keeps no state at all.  why: wake (its owner's speed changed), start
    // (its target position was reset: a new follow, a pause, a leash), move
    void NoteRelaunch(Creature* follower, [[maybe_unused]] Unit* owner, [[maybe_unused]] bool restarted)
    {
        if (!MWFollow::IsEnabled() && !sLog->ShouldLog("movement.mwfollow", LogLevel::LOG_LEVEL_DEBUG))
            return;

        MWFollowState* state = GetOrAddFollowState(follower);
        ++state->relaunches;
        LOG_DEBUG("movement.mwfollow", "MWFollow relaunch {} owner {}: why={} v={:.2f} d={:.2f} rate={:.3f} keepup={}", follower->GetGUID().ToString(),
            owner->GetGUID().ToString(), state->wakePending ? "wake" : (restarted ? "start" : "move"),
            follower->movespline->Finalized() ? 0.0f : follower->movespline->Velocity(),
            follower->GetExactDist2d(owner->GetPositionX(), owner->GetPositionY()), follower->GetSpeedRate(MOVE_RUN), MWFollow::IsEnabled() ? 1 : 0);
        state->wakePending = false;
    }

    // B.3 (review 1 MAJOR 2): a follow ended with a raised rate.  The give-back waits for the unit's next update (its event queue), so a module
    // that starts the same follow again in the same call (a MoveFollow each AI tick) costs no rate packet: the new follow's start cancels it
    void ScheduleGiveBack(Creature* unit)
    {
        MWFollowState* state = GetFollowState(unit);
        if (!state || !state->raisedTypes || !unit->IsInWorld())
            return;

        state->giveBackPending = true;
        if (state->giveBackScheduled)
            return;

        state->giveBackScheduled = true;
        unit->m_Events.AddEventAtOffset([unit]()
        {
            MWFollowState* pending = GetFollowState(unit);
            if (!pending)
                return;

            pending->giveBackScheduled = false;
            if (!pending->giveBackPending)
                return;

            [[maybe_unused]] float const runRate = unit->GetSpeedRate(MOVE_RUN);
            MWFollow::RefreshRates(unit);
            // Review N3: the follow-end fallback (K2b)
            [[maybe_unused]] Unit* owner = GetFollowOwner(unit);
            LOG_DEBUG("movement.mwfollow", "MWFollow follow end {} owner {}: stillfollower={} run rate {:.3f} -> {:.3f}", unit->GetGUID().ToString(),
                owner ? owner->GetGUID().ToString() : std::string("-"), owner && MWFollow::IsFollower(unit, owner) ? 1 : 0, runRate,
                unit->GetSpeedRate(MOVE_RUN));
        }, Milliseconds(0));
    }
}

template<class T>
bool FollowMovementGenerator<T>::PositionOkay(Unit* target, bool isPlayerPet, bool& targetIsMoving, uint32 diff)
{
    if (!_lastTargetPosition)
        return false;

    float exactDistSq = target->GetExactDistSq(_lastTargetPosition->GetPositionX(), _lastTargetPosition->GetPositionY(), _lastTargetPosition->GetPositionZ());
    float distanceTolerance = 0.25f;
    // For creatures, increase tolerance
    if (target->IsCreature())
    {
        distanceTolerance += _range + _range;
    }

    if (isPlayerPet)
    {
        targetIsMoving = target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_FORWARD | MOVEMENTFLAG_BACKWARD | MOVEMENTFLAG_STRAFE_LEFT | MOVEMENTFLAG_STRAFE_RIGHT);
    }

    if (exactDistSq > distanceTolerance)
        return false;

    if (isPlayerPet)
    {
        if (!targetIsMoving)
        {
            if (i_recheckPredictedDistanceTimer.GetExpiry())
            {
                i_recheckPredictedDistanceTimer.Update(diff);
                if (i_recheckPredictedDistanceTimer.Passed())
                {
                    i_recheckPredictedDistanceTimer = 0;
                    return false;
                }
            }

            return true;
        }

        return false;
    }

    return true;
}

template<class T>
bool FollowMovementGenerator<T>::DoUpdate(T* owner, uint32 time_diff)
{
    if (!GetTarget() || !GetTarget()->IsInWorld() || !owner->IsInMap(GetTarget()))
        return false;

    if (!owner || !owner->IsAlive())
        return false;

    Creature* cOwner = owner->ToCreature();
    Unit* target = GetTarget();

    // the owner might be unable to move (rooted or casting), or we have lost the target, pause movement
    if (owner->HasUnitState(UNIT_STATE_NOT_MOVE) || (cOwner && owner->ToCreature()->IsMovementPreventedByCasting()))
    {
        i_path = nullptr;
        owner->StopMoving();
        _lastTargetPosition.reset();
        return true;
    }

    // MergedWorlds 24-P8a (review M1): the keep-up paths are for a creature a player controls that follows a player, with MW.PetFollow.KeepUp
    // on.  Every other follow (an escort, a scripted creature-to-creature follow, any follow with the key 0) takes stock's path below
    bool const keepUp = cOwner && target->IsPlayer() && owner->IsControlledByPlayer() && MWFollow::IsEnabled();

    // B.4: the leash, each update (a standing owner too), before the re-path
    if (keepUp && !owner->IsInCombat() && owner->GetCharmerOrOwnerGUID() == target->GetGUID() &&
        LeashFollower(cOwner, target, _range, _angle.RelativeAngle, time_diff))
    {
        i_path = nullptr;
        _lastTargetPosition.reset();
        _lastPredictedPosition.reset();
        return true;
    }

    bool followingMaster = false;
    Pet* oPet = owner->ToPet();
    if (oPet)
    {
        if (target->GetGUID() == oPet->GetOwnerGUID())
            followingMaster = true;
    }

    bool forceDest =
        (followingMaster) || // allow pets following their master to cheat while generating paths
        (GetTarget()->IsPlayer() && GetTarget()->ToPlayer()->IsGameMaster()) // for .npc follow
        ; // closes "bool forceDest", that way it is more appropriate, so we can comment out crap whenever we need to

    bool targetIsMoving = false;
    bool isPlayerPet = owner->IsGuardian() && target->IsPlayer();
    bool isFollowingPlayer = target->IsPlayer();

    // B.2: one relaunch per wake.  Stock's PositionOkay leaves targetIsMoving unset when the target position was reset (the owner's speed
    // changed, a pause, a new follow), so that relaunch aims at the owner's unpredicted spot and the next owner packet relaunches again.  With
    // the key on it is read first here, and the relaunch is never skipped as an unchanged prediction
    bool const restarted = !_lastTargetPosition;
    bool const keepUpRestart = keepUp && isPlayerPet && restarted;
    if (keepUpRestart)
        targetIsMoving = target->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_FORWARD | MOVEMENTFLAG_BACKWARD |
            MOVEMENTFLAG_STRAFE_LEFT | MOVEMENTFLAG_STRAFE_RIGHT);

    if (PositionOkay(target, isPlayerPet, targetIsMoving, time_diff))
    {
        if (owner->HasUnitState(UNIT_STATE_FOLLOW_MOVE) && owner->movespline->Finalized())
        {
            owner->ClearUnitState(UNIT_STATE_FOLLOW_MOVE);
            i_path = nullptr;
            MovementInform(owner);

            if (i_recheckPredictedDistance)
            {
                i_recheckPredictedDistanceTimer.Reset(1000);
            }

            owner->SetFacingTo(target->GetOrientation());
        }
    }
    else
    {
        // MergedWorlds 24-P8a (B.3, review 1 BLOCKER 1, MINOR 5): a player's follower's rates (and with the key 0 its class pet angle) before
        // the relaunch and before _lastTargetPosition is set (a rate change resets it: that would cost one more relaunch)
        if (cOwner && isFollowingPlayer && owner->IsControlledByPlayer() && owner->GetCharmerOrOwnerGUID() == target->GetGUID())
        {
            SyncFollowerRates(cOwner, target, keepUp);
            if (!keepUp && TakeBackSpreadAngle(cOwner))
                _angle = ChaseAngle(PET_FOLLOW_ANGLE);
        }

        Position targetPosition = target->GetPosition();
        _lastTargetPosition = targetPosition;

        // If player is moving and their position is not updated, we need to predict position
        if (targetIsMoving)
        {
            Position predictedPosition = PredictPosition(target);
            if (_lastPredictedPosition && _lastPredictedPosition->GetExactDistSq(&predictedPosition) < 0.25f && !keepUpRestart)
                return true;

            if (IsValidPredictedPosition(target, predictedPosition))
            {
                _lastPredictedPosition = predictedPosition;
                targetPosition = predictedPosition;
                i_recheckPredictedDistance = true;
            }
            else
            {
                _lastPredictedPosition.reset();
                i_recheckPredictedDistance = false;
            }
        }
        else
        {
            i_recheckPredictedDistance = false;
            i_recheckPredictedDistanceTimer.Reset(0);
            _lastPredictedPosition.reset();
        }

        if (!i_path)
            i_path = std::make_unique<PathGenerator>(owner);
        else
            i_path->Clear();

        target->MovePositionToFirstCollision(targetPosition, owner->GetCombatReach() + _range, target->ToAbsoluteAngle(_angle.RelativeAngle) - target->GetOrientation());

        float x, y, z;
        targetPosition.GetPosition(x, y, z);

        if (owner->IsHovering())
            owner->UpdateAllowedPositionZ(x, y, z);

        bool success = i_path->CalculatePath(x, y, z, forceDest);
        if (!success || (i_path->GetPathType() & PATHFIND_NOPATH && !followingMaster))
        {
            if (!owner->IsStopped())
                owner->StopMoving();

            // Teleport if stuck and too far away
            if (cOwner && isFollowingPlayer)
            {
                float const distance = owner->GetDistance2d(target);
                if (distance > 20.f)
                {
                    float teleX;
                    float teleY;
                    float teleZ;

                    target->GetClosePoint(teleX, teleY, teleZ, owner->GetCombatReach());
                    teleZ = owner->GetMapHeight(teleX, teleY, teleZ);
                    owner->NearTeleportTo(teleX, teleY, teleZ, target->GetOrientation());
                    _lastTargetPosition.reset();
                    _lastPredictedPosition.reset();
                }
            }
            return true;
        }

        owner->AddUnitState(UNIT_STATE_FOLLOW_MOVE);

        Movement::MoveSplineInit init(owner);
        init.MovebyPath(i_path->GetPath());
        if (_inheritWalkState)
            init.SetWalk(target->IsWalking());

        if (_inheritSpeed)
            if (Optional<float> velocity = GetVelocity(owner, target, i_path->GetActualEndPosition(), owner->IsGuardian()))
                init.SetVelocity(*velocity);
        init.Launch();

        // B.6: the relaunch meter (any key)
        if (cOwner && isFollowingPlayer && owner->GetCharmerOrOwnerGUID() == target->GetGUID())
            NoteRelaunch(cOwner, target, restarted);
    }

    return true;
}

template<class T>
void FollowMovementGenerator<T>::DoInitialize(T* owner)
{
    i_path = nullptr;
    _lastTargetPosition.reset();
    owner->AddUnitState(UNIT_STATE_FOLLOW);

    // MergedWorlds 24-P8a (B.3, review 1 MAJOR 4): a follower takes its owner's rates as its follow starts (resummon, login, Stay to Follow,
    // after a fight); MotionMaster::Mutate puts this generator in its slot before Initialize, so MWFollow::IsFollower already sees it.  A
    // give-back still pending from a follow on the same owner that just ended is dropped: its rates are already the owner's (MAJOR 2).  Any
    // other creature a player controls is touched only to give back a rate the floor raised (a script's own SetSpeed rate is never redone)
    Creature* creature = owner->ToCreature();
    if (!creature)
        return;

    MWFollowState* state = GetFollowState(creature);
    Unit* followOwner = MWFollow::IsEnabled() ? GetFollowOwner(creature) : nullptr;
    bool const follower = followOwner && MWFollow::IsFollower(creature, followOwner);
    if (state && state->giveBackPending && follower)
    {
        state->giveBackPending = false;
        return;
    }

    // A follower re-followed each AI tick (a module) and not behind a faster owner costs no UpdateSpeed: SyncFollowerRates refreshes only a
    // rate the owner has higher and the floor has not raised yet
    if (follower)
        SyncFollowerRates(creature, followOwner, true);
    else if (state && state->raisedTypes)
        MWFollow::RefreshRates(creature);
}

template<class T>
void FollowMovementGenerator<T>::DoFinalize(T* owner)
{
    owner->ClearUnitState(UNIT_STATE_FOLLOW | UNIT_STATE_FOLLOW_MOVE);

    // MergedWorlds 24-P8a (B.3, review N3, review 1 MAJOR 2): and gives a raised rate back as it ends, at any key: at the unit's next update
    // (ScheduleGiveBack), unless a follow on the owner starts again before.  The slot is emptied before Finalize (MotionMaster::Mutate,
    // DirectExpire, DirectClean); the give-back's DEBUG line is the proof (K2b)
    if (Creature* creature = owner->ToCreature())
        ScheduleGiveBack(creature);
}

template<class T>
void FollowMovementGenerator<T>::DoReset(T* owner)
{
    DoInitialize(owner);
}

template<class T>
void FollowMovementGenerator<T>::MovementInform(T* owner)
{
    if (!owner->IsCreature())
        return;

    // Pass back the GUIDLow of the target. If it is pet's owner then PetAI will handle
    if (CreatureAI* AI = owner->ToCreature()->AI())
        AI->MovementInform(FOLLOW_MOTION_TYPE, GetTarget()->GetGUID().GetCounter());
}

//-----------------------------------------------//

template void ChaseMovementGenerator<Player>::DoFinalize(Player*);
template void ChaseMovementGenerator<Creature>::DoFinalize(Creature*);
template void ChaseMovementGenerator<Player>::DoReset(Player*);
template void ChaseMovementGenerator<Creature>::DoReset(Creature*);
template bool ChaseMovementGenerator<Player>::DoUpdate(Player*, uint32);
template bool ChaseMovementGenerator<Creature>::DoUpdate(Creature*, uint32);
template void ChaseMovementGenerator<Unit>::MovementInform(Unit*);

template void ChaseMovementGenerator<Creature>::SetOffsetAndAngle(std::optional<ChaseRange>, std::optional<ChaseAngle>);
template void ChaseMovementGenerator<Creature>::SetNewTarget(Unit*);
template void ChaseMovementGenerator<Creature>::DistanceYourself(Creature*, float);
template void ChaseMovementGenerator<Player>::SetOffsetAndAngle(std::optional<ChaseRange>, std::optional<ChaseAngle>);
template void ChaseMovementGenerator<Player>::SetNewTarget(Unit*);
template void ChaseMovementGenerator<Player>::DistanceYourself(Player*, float);

template void FollowMovementGenerator<Player>::DoInitialize(Player*);
template void FollowMovementGenerator<Creature>::DoInitialize(Creature*);
template void FollowMovementGenerator<Player>::DoFinalize(Player*);
template void FollowMovementGenerator<Creature>::DoFinalize(Creature*);
template void FollowMovementGenerator<Player>::DoReset(Player*);
template void FollowMovementGenerator<Creature>::DoReset(Creature*);
template bool FollowMovementGenerator<Player>::DoUpdate(Player*, uint32);
template bool FollowMovementGenerator<Creature>::DoUpdate(Creature*, uint32);

//-----------------------------------------------//
// MergedWorlds 24-P8a: MWFollow (MWFollow.h), the followers' API for the core and for module follow code (24-P9)

void MWFollow::LoadConfig()
{
    // Read at startup and at .reload config (the world thread, no map updating); an atomic, as the map threads read it
    bool const on = sConfigMgr->GetOption<bool>("MW.PetFollow.KeepUp", true, false);
    MWFollowKeepUp.store(on, std::memory_order_relaxed);
    LOG_INFO("server.loading", "MergedWorlds 24-P8: followers keep up with their owner {} (MW.PetFollow.KeepUp = {})",
        on ? "on: owner's rate, wake, leash" : "off: stock", on ? 1 : 0);
}

bool MWFollow::IsEnabled()
{
    return MWFollowKeepUp.load(std::memory_order_relaxed);
}

bool MWFollow::IsFollower(Creature const* unit, Unit const* owner)
{
    // In the world first: Unit::UpdateSpeed asks this of units that are not on a map yet
    if (!unit || !owner || !unit->IsInWorld() || !owner->IsInWorld() || !unit->IsAlive() || unit->IsInCombat())
        return false;

    // Stock's exclusions (GetVelocity): possessed, a vehicle, a guardian without a pet bar (review Q2)
    if (unit->HasUnitFlag(UNIT_FLAG_POSSESSED) || unit->IsVehicle() || (unit->IsGuardian() && !unit->IsControllableGuardian()))
        return false;

    if (unit->GetCharmerOrOwnerGUID() != owner->GetGUID() || !unit->IsInMap(owner))
        return false;

    if (unit->GetGUID() != owner->GetCritterGUID() && !owner->m_Controlled.count(const_cast<Creature*>(unit)))
        return false;

    // Only FollowMovementGenerator returns FOLLOW_MOTION_TYPE, and MoveFollow gives a creature the <Creature> one (as cs_npc's unfollow reads it)
    MotionMaster const* motionMaster = unit->GetMotionMaster();
    if (motionMaster->GetCurrentMovementGeneratorType() != FOLLOW_MOTION_TYPE)
        return false;

    return static_cast<FollowMovementGenerator<Creature> const*>(motionMaster->top())->GetTarget() == owner;
}

void MWFollow::ForEachFollower(Unit* owner, std::function<void(Creature*)> const& fn)
{
    if (!owner || !owner->IsInWorld())
        return;

    // A copy, each unit found again by its guid on the owner's map: fn may change m_Controlled (a module hook may unsummon).  A minipet is in
    // m_Controlled too; the critter guid is added only when it is not
    std::vector<ObjectGuid> guids;
    guids.reserve(owner->m_Controlled.size() + 1);
    for (Unit* unit : owner->m_Controlled)
        if (unit->IsCreature())
            guids.push_back(unit->GetGUID());
    if (ObjectGuid const critter = owner->GetCritterGUID())
        if (std::find(guids.begin(), guids.end(), critter) == guids.end())
            guids.push_back(critter);

    for (ObjectGuid const& guid : guids)
        if (Unit* unit = ObjectAccessor::GetUnit(*owner, guid))
            if (Creature* follower = unit->ToCreature())
                if (IsFollower(follower, owner))
                    fn(follower);
}

Optional<float> MWFollow::GetFollowVelocity(Creature const* follower, Unit* owner, Position const& dest)
{
    if (!IsEnabled() || !follower || !owner)
        return {};

    // GetVelocity's first unit is the follower (it only reads it); the catch-up is a guardian's, as the generator gives it
    return GetVelocity(const_cast<Creature*>(follower), owner, G3D::Vector3(dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ()),
        follower->IsGuardian());
}

void MWFollow::OnOwnerSpeedChanged(Unit* owner, UnitMoveType type)
{
    // In the world only: .modify speed (the world thread, maps idle) reaches here in the world; a login or worldport aura before the owner is
    // on a map does not (each follower takes the rate at its own follow start).  Turn and pitch are no travel speed (UpdateSpeed refuses them)
    if (!IsEnabled() || !owner || !owner->IsPlayer() || !owner->IsInWorld() || type == MOVE_TURN_RATE || type == MOVE_PITCH_RATE)
        return;

    // Whether the owner fights or not (D998(3)): the follower's own combat decides, through IsFollower
    ForEachFollower(owner, [type](Creature* follower)
    {
        follower->UpdateSpeed(type, true);
        follower->CustomData.GetDefault<MWFollowState>(MW_FOLLOW_STATE)->wakePending = true;
        follower->GetMotionMaster()->propagateSpeedChange();
    });
}

float MWFollow::FloorToOwnerRate(Creature* unit, UnitMoveType type, float rate)
{
    uint32 const bit = 1 << type;
    if (IsEnabled())
        if (Unit* owner = GetFollowOwner(unit))
            if (owner->GetSpeedRate(type) > rate && IsFollower(unit, owner))
            {
                GetOrAddFollowState(unit)->raisedTypes |= bit;
                return owner->GetSpeedRate(type);
            }

    if (MWFollowState* state = GetFollowState(unit))
        state->raisedTypes &= ~bit;
    return rate;
}

void MWFollow::RefreshRates(Creature* unit)
{
    if (!unit || !unit->IsInWorld())
        return;

    // A creature no player controls now is touched only for a rate raised while one did: a charm that ended (Lane Core M3).  UpdateSpeed asks
    // the floor for a controlled creature only, so the marks are taken here and set again by the floor while the unit still follows
    MWFollowState* state = GetFollowState(unit);
    uint32 const raised = state ? state->raisedTypes : 0;
    if (!raised && !unit->IsControlledByPlayer())
        return;

    if (state)
    {
        state->giveBackPending = false;
        state->raisedTypes = 0;
    }

    Unit* owner = IsEnabled() ? GetFollowOwner(unit) : nullptr;
    bool const follower = owner && IsFollower(unit, owner);
    [[maybe_unused]] float const runRate = unit->GetSpeedRate(MOVE_RUN);
    for (UnitMoveType type : MW_FOLLOW_RATE_TYPES)
        if (follower || (raised & (1 << type)))
            unit->UpdateSpeed(type, true);

    // The proof of a give-back in combat too, where no follow end prints (Lane Core M3's attacking case)
    if (raised)
        LOG_DEBUG("movement.mwfollow", "MWFollow refresh {}: raised={} follower={} controlled={} run rate {:.3f} -> {:.3f}", unit->GetGUID().ToString(),
            raised, follower ? 1 : 0, unit->IsControlledByPlayer() ? 1 : 0, runRate, unit->GetSpeedRate(MOVE_RUN));
}

void MWFollow::SetClassPetAngle(Minion* pet, Player* owner, float angle)
{
    if (!pet || !owner || pet->GetFollowAngle() == angle)
        return;

    pet->SetFollowAngle(angle);
    if (angle != PET_FOLLOW_ANGLE)
        GetOrAddFollowState(pet)->angleSpread = true;
    else if (MWFollowState* state = GetFollowState(pet))
        state->angleSpread = false;

    if (IsFollower(pet, owner))
        pet->GetMotionMaster()->MoveFollow(owner, PET_FOLLOW_DIST, angle);
}

bool MWFollow::WantsFlight(Creature const* /*follower*/, Unit const* /*owner*/)
{
    return false;       // 24-P8b
}

bool MWFollow::JumpWithOwner(Creature* /*follower*/, Player* /*owner*/, MovementInfo const& /*jumpInfo*/)
{
    return false;       // 24-P8b
}

MWFollow::FollowStats MWFollow::GetStats(Creature const* unit)
{
    FollowStats stats;
    if (!unit)
        return stats;

    if (MWFollowState const* state = unit->CustomData.Get<MWFollowState>(MW_FOLLOW_STATE))
    {
        stats.relaunches = state->relaunches;
        stats.leashes = state->leashes;
    }
    return stats;
}
