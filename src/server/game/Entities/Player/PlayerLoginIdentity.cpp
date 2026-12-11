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

// MW-DEV 18.19b1 (research 18 chunk 18.19; MWDevNotes PLAN s1815 sections 2.3-2.5 as revised by Rev 1 C1 M4, M2b, S9; Nathan O-291): login by
// world identity, the Player's half.  The session's half (the request, the stash, the LoginQueryHolder's world) is Handlers\MWLoginIdentity.cpp.
//
// LoadFromDB, after _LoadEntryPointData and before the map pick (_ApplyLoginIdentity):
//   - S*, the corrected saved spot, and the saved world (the world of S*, the one the character list names): a battleground or arena save's entry
//     point (the homebind when it has none), a flight's last node, else the saved position.
//   - No move (MWCharEnum::LoginMoves false: the saved world, or its Azeroth/Norrath sibling, O-291): a plain login; only the identity's own data
//     follows the world (GetMWLoginIdentityWorld).
//   - The re-check with the loaded data (MWCharEnum::IdentityReason, the list's one rule): not set up (2), not played (3), a service pending (5),
//     a ghost (4), on a transport (9).  Reason 8 is not asked here (the class records load later); the arrival repair's step (d) covers it.  A
//     refusal is a plain login with one chat line.
//   - W's spot: the stored row (_FindLoginIdentityRow), checked in order (PLAN 2.5): the plane folded to the physical map while closed; a known map
//     of the row's world; valid coordinates; a battleground or arena map turned away, a dungeon or raid map replaced by its go-back trigger.  Else
//     the world start (MWWorldStart::Resolve; Azeroth's for the Azeroth/Norrath place).  No start: a plain login with one chat line (reason 7).
//   - The locals the stock fix-ups read are replaced (map, instance 0, no transport, no flight), and the arrival repair's left place is S's.
// After SetMap (_CheckLoginIdentityMap): a stock fix-up that sent the character out of the world entered sends it back to S* at its first update.
// After OnPlayerLoadFromDB (_OnLoginIdentityLoaded): S's sub and pair are captured; the first save (_SaveLoginIdentityPlace) writes S*'s row and
// S's pair through Lane Core's writers, in the save's own transaction.  Logs: server.mwlogin

#include "Chat.h"
#include "DBCStores.h"
#include "Log.h"
#include "MWCharEnum.h"
#include "MWWorldStart.h"
#include "MWWorlds.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "Timer.h"
#include "Tokenize.h"
#include "WorldSession.h"
#include <initializer_list>

namespace
{
    // The player text of a refusal: "You couldn't enter <World>: <why>."
    char const* LoginIdentityRefusalText(uint8 reason)
    {
        switch (reason)
        {
            case MW_LOGIN_IDENTITY_NO_IDENTITY:     return "this character has no identity there yet";
            case MW_LOGIN_IDENTITY_NOT_PLAYED:      return "it isn't available right now";
            case MW_LOGIN_IDENTITY_DEAD:            return "your character is dead";
            case MW_LOGIN_IDENTITY_SERVICE_PENDING: return "this character has a pending change to finish first";
            case MW_LOGIN_IDENTITY_NO_PLACE:        return "there's no place to enter it right now";
            case MW_LOGIN_IDENTITY_NO_CLASS:        return "this character has no class there yet";
            case MW_LOGIN_IDENTITY_ON_TRANSPORT:    return "your character is on a ship or zeppelin";
            default:                                return "it can't be entered right now";
        }
    }

    // A flight's last node from characters.taxi_path ("<flight master's faction> <node> <node> ..."), as the character list reads it
    bool TaxiLastNode(std::string const& taxiNodes, WorldLocation& loc)
    {
        std::vector<std::string_view> tokens = Acore::Tokenize(taxiNodes, ' ', false);
        if (tokens.size() < 2)
            return false;
        Optional<uint32> node = Acore::StringTo<uint32>(tokens.back());
        if (!node)
            return false;
        TaxiNodesEntry const* nodeEntry = sTaxiNodesStore.LookupEntry(*node);
        if (!nodeEntry)
            return false;
        loc.WorldRelocate(nodeEntry->map_id, nodeEntry->x, nodeEntry->y, nodeEntry->z, 0.0f);
        return true;
    }
}

void Player::_FailLoginIdentity(char const* tag, std::string const& reason)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} from saved {}: fallback:{} ({})", GetName(), GetGUID().GetCounter(),
        uint32(state.askedWorld), uint32(state.savedWorld), tag, reason);
    state.pendingLine = Acore::StringFormat("You couldn't enter {}: {}. You are in {} instead.", MWWorlds::GetWorldName(state.askedWorld), reason,
        MWWorlds::GetWorldName(state.savedWorld));
    // 18.19 review S5: a refused login has no identity of its own (GetMWLoginIdentityWorld): the character stands in S as S
    state.world = MW_LOGIN_IDENTITY_PLAIN;
    m_mwLoginIdentityTick = true;
}

MWWorldPositionRow const* Player::_FindLoginIdentityRow(uint8 world) const
{
    // Lane Core's GetNewestWorldPositionRow (MWWorldPositionRow::updatedAt): the newest row of the world, any sub (Primal Earth's side is not known
    // before the class set loads: the newer side row, which is also Neutral's rule, Q-C1).  Azeroth and Norrath share one place (O-291): the newer
    // of their rows, a tie going to Norrath, enforced here whatever the accessor's own tie order
    if (!MWCharEnum::SharesPlace(world))
        return GetNewestWorldPositionRow({ world });
    MWWorldPositionRow const* newest = GetNewestWorldPositionRow({ MW_WORLD_AZEROTH, MW_WORLD_NORRATH });
    if (newest && newest->world != MW_WORLD_NORRATH)
        if (MWWorldPositionRow const* norrath = GetNewestWorldPositionRow({ MW_WORLD_NORRATH }); norrath && norrath->updatedAt == newest->updatedAt)
            newest = norrath;
    return newest;
}

bool Player::_ApplyLoginIdentity(uint16 atLoginFlags, uint32& mapId, uint32& instanceId, int32& transLowGUID, std::string& taxiNodes)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    uint8 const world = state.requestedWorld;
    state.requestedWorld = MW_LOGIN_IDENTITY_PLAIN;
    if (world == MW_LOGIN_IDENTITY_PLAIN)
        return false;

    // S* and the saved world, as the character list reads them (MWCharEnum.cpp's SavedMap), so the login and the list agree
    WorldLocation const homebind(m_homebindMapId, m_homebindX, m_homebindY, m_homebindZ, GetOrientation());
    WorldLocation savedSpot(mapId, GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
    bool isBattleground = false;
    char const* savedKind = "the saved position";
    MapEntry const* savedEntry = sMapStore.LookupEntry(mapId);
    if (!savedEntry || !IsPositionValid())
    {
        // As stock LoadFromDB (an unknown map or invalid coordinates go to the homebind, before the battleground branch; 18.19 review N7)
        savedSpot = homebind;
        savedKind = !savedEntry ? "the homebind (the saved map is unknown)" : "the homebind (the saved coordinates are invalid)";
    }
    else if (savedEntry->IsBattlegroundOrArena())
    {
        isBattleground = true;
        if (GetEntryPoint().GetMapId() != MAPID_INVALID)
        {
            savedSpot = GetEntryPoint();
            savedKind = "the battleground's entry point";
        }
        else
        {
            savedSpot = homebind;
            savedKind = "the homebind (a battleground with no entry point)";
        }
    }
    else if (transLowGUID == 0 && !taxiNodes.empty() && TaxiLastNode(taxiNodes, savedSpot))
        savedKind = "the flight's last node";

    uint8 const savedWorld = MapWorlds::GetWorldOfMap(savedSpot.GetMapId());
    state.world = world;
    state.askedWorld = world;
    state.savedWorld = savedWorld;
    state.savedSpot = savedSpot;

    // O-291: the saved world, or its Azeroth/Norrath sibling, moves nothing: a plain login.  Only the identity's own data follows the world
    if (!MWCharEnum::LoginMoves(world, savedWorld))
    {
        LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} from saved {}: {}; a plain login", GetName(), GetGUID().GetCounter(), uint32(world),
            uint32(savedWorld), world == savedWorld ? "the saved world" : "the saved world's sibling (one shared place)");
        return false;
    }

    // The re-check with the loaded data: the list's one rule (a race between the answer and the login, or a stale list).  Reason 8 needs the class
    // records, which load later: the arrival repair's step (d) and the cap answer it
    bool const hasHandler = world == MW_WORLD_AZEROTH || (world < MW_IDENTITY_WORLDS && sMWClassMgr->GetWorldHandler(world) != nullptr);
    uint8 reason = MW_LOGIN_IDENTITY_NO_IDENTITY;
    if (world < MW_IDENTITY_WORLDS && hasHandler && IsIdentitySetUp(world))
        reason = MWCharEnum::IdentityReason(false, true, hasHandler, sMWClassMgr->IsWorldPlayedBy(world, GetSession()->GetAccountId()),
            (atLoginFlags & MW_ENUM_SERVICE_PENDING_MASK) != 0, HasPlayerFlag(PLAYER_FLAGS_GHOST), !isBattleground && transLowGUID != 0, true);
    if (reason != MW_LOGIN_IDENTITY_OK)
    {
        _FailLoginIdentity(Acore::StringFormat("recheck:{}", uint32(reason)).c_str(), LoginIdentityRefusalText(reason));
        return false;
    }

    // W's spot: the stored row, checked in order (PLAN 2.5), else the world start
    WorldLocation spot;
    bool haveSpot = false;
    uint8 placeWorld = world;
    std::string turnedAway;
    char const* source = "row";
    if (MWWorldPositionRow const* row = _FindLoginIdentityRow(world))
    {
        // 2: a plane that is not open (A1/A7) folds to the data (physical) map, same coordinates.  Folded first, so a closed plane's map id is
        // never judged by item 1
        uint32 trueMapId = uint32(row->mapId) + uint32(row->plane) * MAP_ASTRAL_ID_OFFSET;
        // MW-DEV A1b (plan A1b item 7): or one this character has no astral access to (the flags the login read, HasAstralAccess)
        if (row->plane != MAP_PLANE_PHYSICAL && (!MapWorlds::IsPlaneOpen(row->world, row->plane) || !HasAstralAccess()))
            trueMapId = row->mapId;
        spot.WorldRelocate(trueMapId, row->x, row->y, row->z, row->o);
        MapEntry const* rowEntry = sMapStore.LookupEntry(trueMapId);
        // 1: a known map of the row's world (Azeroth's and Norrath's rows are one place: the row's own world is the test)
        if (!rowEntry || MapWorlds::GetWorldOfMap(trueMapId) != row->world)
            turnedAway = Acore::StringFormat("row map {} is not a map of world {}", trueMapId, uint32(row->world));
        // 3: valid coordinates
        else if (!MapMgr::IsValidMapCoord(spot))
            turnedAway = Acore::StringFormat("row coordinates on map {} are invalid", trueMapId);
        // 4: a battleground or arena map (never stored) is turned away; a dungeon or raid map is replaced by its go-back trigger (outside, on the
        // continent), never left to the stock fix-ups (which would open or bind an instance at its entrance)
        else if (rowEntry->IsBattlegroundOrArena())
            turnedAway = Acore::StringFormat("row map {} is a battleground or arena", trueMapId);
        else if (rowEntry->Instanceable())
        {
            AreaTriggerTeleport const* at = sObjectMgr->GetGoBackTrigger(trueMapId);
            WorldLocation outside;
            if (at)     // MW-DEV A1b: the trigger's (physical) map on the row's plane
                outside.WorldRelocate(MapWorlds::GetMapOfPlane(at->target_mapId, MapWorlds::GetPlaneOfMap(trueMapId)), at->target_X, at->target_Y, at->target_Z,
                    at->target_Orientation);
            if (at && MWWorldStart::IsValidStart(row->world, outside))
            {
                spot = outside;
                haveSpot = true;
                placeWorld = row->world;
                source = "go-back trigger";
            }
            else
                turnedAway = Acore::StringFormat("row map {} is instanced and has no go-back trigger in world {}", trueMapId, uint32(row->world));
        }
        else
        {
            haveSpot = true;
            placeWorld = row->world;
        }
        if (!turnedAway.empty())
            LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {}: the stored spot is turned away ({}); the world start", GetName(),
                GetGUID().GetCounter(), uint32(world), turnedAway);
    }
    // Lead ruling on 18.19 review N1 (O-291): Azeroth and Norrath are one place, so a homebind on a map of either is a valid start of it
    if (!haveSpot && MWCharEnum::SharesPlace(world))
    {
        uint8 const homebindWorld = MapWorlds::GetWorldOfMap(homebind.GetMapId());
        if (MWCharEnum::SharesPlace(homebindWorld) && MWWorldStart::IsValidStart(homebindWorld, homebind))
        {
            spot = homebind;
            haveSpot = true;
            placeWorld = homebindWorld;
            source = MWWorldStart::GetSourceName(MW_WORLD_START_HOMEBIND);
        }
    }
    if (!haveSpot)
    {
        // Azeroth's and Norrath's one place otherwise starts at Azeroth's start (O-291, no EverQuest start hook needed).  The sub is 0: Primal
        // Earth's side needs the class set, which loads after the map pick (the seated hook can correct the spot)
        uint8 const startWorld = MWCharEnum::SharesPlace(world) ? MWCharEnum::SHARED_PLACE_WORLDS[0] : world;
        MWWorldStartHints hints;
        hints.hasHomebind = true;
        hints.homebind = homebind;
        hints.race = getRace(true);
        hints.playerClass = getClass();
        uint8 startSource = MW_WORLD_START_NONE;
        if (!MWWorldStart::Resolve(GetGUID(), startWorld, 0, spot, hints, &startSource))
        {
            _FailLoginIdentity("start", LoginIdentityRefusalText(MW_LOGIN_IDENTITY_NO_PLACE));
            return false;
        }
        haveSpot = true;
        placeWorld = startWorld;
        source = MWWorldStart::GetSourceName(startSource);
        state.source = source;
    }

    // Apply: the locals the stock fix-ups read become W's spot; the transport, the flight and the instance belong to the saved world
    Relocate(spot.GetPositionX(), spot.GetPositionY(), spot.GetPositionZ(), spot.GetOrientation());
    mapId = spot.GetMapId();
    instanceId = 0;
    transLowGUID = 0;
    taxiNodes.clear();

    // 18.19 review M1: S*'s zone, once, here on the world thread (LoadFromDB; MapMgr::GetZoneId makes S*'s base map when nobody made it yet,
    // which a map thread's first save must never do).  An unknown map (a homebind not in Map.dbc) has zone 0
    state.savedZone = sMapStore.LookupEntry(savedSpot.GetMapId()) ? uint16(sMapMgr->GetZoneId(PHASEMASK_NORMAL, savedSpot)) : 0;
    // 18.19 review S3: a return to S* never opens or binds an instance.  S* inside a dungeon or raid returns to its go-back trigger (outside, a
    // valid non-instanced spot), else the homebind, as the login does for a stored row.  S* stays the row written
    // MW-DEV A1b (plan A1b item 5): S* and its go-back trigger are true ids (the trigger's map put on S*'s plane), travelled to with
    // TELE_TO_EXACT_MAP; the homebind fallback (a data id) without, so the resolver keeps the plane as for a hearth
    state.returnSpot = savedSpot;
    state.returnExact = true;
    if (MapEntry const* savedSpotEntry = sMapStore.LookupEntry(savedSpot.GetMapId()); savedSpotEntry && savedSpotEntry->Instanceable())
    {
        WorldLocation outside;
        AreaTriggerTeleport const* at = sObjectMgr->GetGoBackTrigger(savedSpot.GetMapId());
        if (at)
            outside.WorldRelocate(MapWorlds::GetMapOfPlane(at->target_mapId, MapWorlds::GetPlaneOfMap(savedSpot.GetMapId())), at->target_X, at->target_Y,
                at->target_Z, at->target_Orientation);
        bool const outsideValid = at && MWWorldStart::IsValidStart(MapWorlds::GetWorldOfMap(outside.GetMapId()), outside);
        state.returnSpot = outsideValid ? outside : homebind;
        state.returnExact = outsideValid;
    }

    state.placeWorld = placeWorld;
    state.stage = MW_LOGIN_IDENTITY_STAGE_ARMED;
    state.savedSpotWrite = true;
    state.source = source;
    // The arrival repair's left place is S's (PLAN 2.7): its switch writes the old pair as that place's row in the switch's own transaction
    m_mwBorderLeftWorld = savedWorld;
    m_mwBorderLeftPlane = MapWorlds::GetPlaneOfMap(savedSpot.GetMapId());
    m_mwLoginIdentityTick = true;

    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} from saved {} ({}, map {}) -> map {} ({} {:.1f} {:.1f} {:.1f}, {})", GetName(),
        GetGUID().GetCounter(), uint32(world), uint32(savedWorld), savedKind, savedSpot.GetMapId(), mapId, source, spot.GetPositionX(),
        spot.GetPositionY(), spot.GetPositionZ(), placeWorld == world ? std::string("its own place") : Acore::StringFormat("the place of world {}", uint32(placeWorld)));
    return true;
}

void Player::_CheckLoginIdentityMap()
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (state.stage != MW_LOGIN_IDENTITY_STAGE_ARMED)
        return;
    // A stock fix-up after the override (the client's expansion, an instance reset, a map that could not be made) may have sent the character to
    // S's homebind or the race's start.  Azeroth and Norrath are one place: either world is the place entered
    uint8 const mapWorld = MapWorlds::GetWorldOfMap(GetMapId());
    if (mapWorld == state.placeWorld || (MWCharEnum::SharesPlace(mapWorld) && MWCharEnum::SharesPlace(state.placeWorld)))
        return;

    // Not in the world yet: the return is stored at the first update (deferred)
    _SendLoginIdentityBack("fixup", "its way in couldn't be used", Acore::StringFormat("the stock fix-ups moved it to map {} (world {})", GetMapId(),
        uint32(mapWorld)), false);
    m_mwBorderLeftWorld = MW_CLASS_WORLD_NONE;
}

void Player::_OnLoginIdentityLoaded()
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (!state.savedSpotWrite || state.savedCaptured)
        return;

    // The class set and the modules' data are loaded (OnPlayerLoadFromDB ran) and the repair has not switched: the live pair is S's pair, and
    // S's sub is the handler's answer for it.  Written by the first save, so a crash before it loses nothing (characters still holds S)
    uint8 const savedWorldId = state.savedWorld;
    uint8 const sPlane = MapWorlds::GetPlaneOfMap(state.savedSpot.GetMapId());
    state.savedSub = GetWorldPositionSub(savedWorldId);
    state.savedCaptured = true;

    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    MWClassId const secondaryClass = secondary.IsSet() ? secondary.cls : MWClassId();
    uint32 const secondaryKey = secondary.IsSet() ? secondary.key : 0u;
    if (!primary.IsSet() || !DoesClassPairFitPlace(primary.cls, secondaryClass, savedWorldId, sPlane))
        LOG_INFO("server.mwlogin", "login identity: player {} ({}): the live pair does not fit S's place (world {}, plane {}); no pair row is written",
            GetName(), GetGUID().GetCounter(), uint32(savedWorldId), uint32(sPlane));
    else
    {
        MWWorldSetRow const* kept = GetWorldSetRow(savedWorldId, sPlane);
        // S's row already holding the live pair (the follow-write kept it) is not written again
        if (!kept || kept->primary != primary.cls || kept->primaryKey != primary.key || kept->secondary != secondaryClass || kept->secondaryKey != secondaryKey)
        {
            MWWorldSetRow row;
            if (kept)
                row = *kept;
            row.world = savedWorldId;
            row.plane = sPlane;
            row.primary = primary.cls;
            row.primaryKey = primary.key;
            row.secondary = secondaryClass;
            row.secondaryKey = secondaryKey;
            state.savedPair = row;
            state.hasSavedPair = true;
        }
    }

    // MW-DEV 18.19b2 (PLAN Rev 1 S7): the modules hear that the saved world was left, with S*, once per login that moved the character (not when
    // the final-map check already sends it back)
    if (state.stage == MW_LOGIN_IDENTITY_STAGE_ARMED)
    {
        LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {}: OnPlayerLoginIdentityLeft (saved world {}, S* map {})", GetName(),
            GetGUID().GetCounter(), uint32(state.world), uint32(savedWorldId), state.savedSpot.GetMapId());
        sScriptMgr->OnPlayerLoginIdentityLeft(this, savedWorldId, state.savedSpot, state.world);
    }
}

void Player::_SaveLoginIdentityPlace(CharacterDatabaseTransaction trans)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (!state.savedSpotWrite || !state.savedCaptured)
        return;
    state.savedSpotWrite = false;

    // 18.19 review S8: back on S's place (the cap, step (d) or the fix-up's return) before the first save, the save's own writers keep S's row and
    // pair live (_SaveWorldPlace after this call, the follow-write in _SaveClassSet): S* and the pair captured at the login are stale there
    if (IsInWorld() && !IsBeingTeleported() && MapWorlds::GetWorldOfMap(GetMapId()) == state.savedWorld &&
        MapWorlds::GetPlaneOfMap(GetMapId()) == MapWorlds::GetPlaneOfMap(state.savedSpot.GetMapId()))
    {
        LOG_DEBUG("server.mwlogin", "login identity: player {} ({}): the first save finds it back on S's place; S* and S's pair are not written over it",
            GetName(), GetGUID().GetCounter());
        return;
    }

    // PLAN I5: S*'s row under S's world (Lane Core's one writer), so a later login as S comes back to it.  M2b: S's pair, so a later login as S
    // seats it even when no border's switch ever wrote it.  The zone was worked out on the world thread by the override (review M1): this save may
    // be the repair's pre-save on a map thread
    uint16 const zone = state.savedZone;
    WriteWorldPosition(state.savedWorld, state.savedSub, state.savedSpot, zone, trans);
    if (state.hasSavedPair)
    {
        _SetWorldSetRow(state.savedPair);
        _AppendWorldSetRow(trans, state.savedPair);
    }
    LOG_INFO("server.mwlogin", "login identity: player {} ({}): the first save writes S* (world {}, sub {}, map {}, zone {}){}", GetName(), GetGUID().GetCounter(),
        uint32(state.savedWorld), uint32(state.savedSub), state.savedSpot.GetMapId(), zone, state.hasSavedPair ? Acore::StringFormat(" and S's pair (Primary {}, Secondary {})",
        sMWClassMgr->GetClassName(state.savedPair.primary), state.savedPair.secondary.IsSet() ? std::string(sMWClassMgr->GetClassName(state.savedPair.secondary))
        : std::string("none")) : std::string());
}

void Player::_UpdateLoginIdentity(uint32 diff)
{
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return;
    MWLoginIdentityState& state = m_mwLoginIdentity;

    if (!state.pendingLine.empty())
    {
        ChatHandler(GetSession()).SendSysMessage(state.pendingLine);
        state.pendingLine.clear();
    }

    if (state.stage == MW_LOGIN_IDENTITY_STAGE_RETURNING)
    {
        if (m_mwLoginWard)
            _SetLoginWard(true);
        if (state.returnPending)
        {
            // The fix-up's return, decided before the character was in the world (the cap and step (d) store theirs at once, review S4b)
            state.returnPending = false;
            if (!IsAlive())
            {
                _EndLoginIdentityDead();
                return;
            }
            _StoreLoginIdentityReturn();
            return;
        }
        // The return is over (taken and arrived, or turned away): the ward comes off
        if (state.returnStored && HasDelayedTeleport())
            return;
        _SetLoginWard(false);
        state.stage = MW_LOGIN_IDENTITY_STAGE_NONE;
        m_mwLoginIdentityTick = false;
        LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {}: the return is over on map {}; the ward is off", GetName(), GetGUID().GetCounter(),
            uint32(state.askedWorld), GetMapId());
        return;
    }

    if (state.stage != MW_LOGIN_IDENTITY_STAGE_ARMED || !state.arrived)
    {
        if (state.stage != MW_LOGIN_IDENTITY_STAGE_ARMED)
            m_mwLoginIdentityTick = false;      // A refused login's line was told: nothing else to do
        return;
    }

    // Lead ruling on 18.19 review N9: a character that dies while warded (a fall, the environment) gets no cross-world return
    if (!IsAlive())
    {
        _EndLoginIdentityDead();
        return;
    }

    if (m_mwLoginWard)
        _SetLoginWard(true);                    // Re-asserted: nothing may have taken it off before the seat

    if (!state.clientReady)
    {
        if (m_mwBorderClientReady)
            state.clientReady = true;
        else if ((state.clientWaitMS += diff) >= MW_LOGIN_IDENTITY_CLIENT_WAIT_MS)
        {
            state.clientReady = true;
            LOG_INFO("server.mwlogin", "login identity: player {} ({}): the client did not say it was ready within 30 seconds; the cap starts", GetName(),
                GetGUID().GetCounter());
        }
    }

    // The map's world and plane only when the map changed (GetWorldOfMap takes a lock: never every tick; review N6)
    uint32 const mapId = GetMapId();
    if (state.cachedMapId != mapId)
    {
        state.cachedMapId = mapId;
        state.cachedMapWorld = MapWorlds::GetWorldOfMap(mapId);
        state.cachedMapPlane = MapWorlds::GetPlaneOfMap(mapId);
    }
    bool const fits = DoesClassSetFitPlace(state.cachedMapWorld, state.cachedMapPlane);
    // 18.19 review S4: settled only once the arrival repair has seen the set fit (its fit branch puts the map's form on and clears
    // m_mwBorderArrivalCheck, in _UpdateBorderArrival before this call), so OnPlayerLoginIdentitySeated meets the form in use
    if (fits && !m_mwBorderArrivalCheck && (m_mwLoginWard || state.clientReady))
    {
        _SettleLoginIdentity();
        return;
    }
    if (!fits && state.clientReady && (state.capMS += diff) >= MW_LOGIN_IDENTITY_CAP_MS)
        _SendLoginIdentityBack("cap", "your classes couldn't be seated in time", Acore::StringFormat("not seated on map {} 30 seconds after the client was ready",
            mapId), true);
}

void Player::_OnLoginIdentityArrival()
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (state.stage != MW_LOGIN_IDENTITY_STAGE_ARMED)
        return;
    uint32 const mapId = GetMapId();
    uint8 const mapWorld = MapWorlds::GetWorldOfMap(mapId);
    bool const samePlace = mapWorld == state.placeWorld || (MWCharEnum::SharesPlace(mapWorld) && MWCharEnum::SharesPlace(state.placeWorld));
    if (state.arrived)
    {
        if (state.movedOutAtLogin)
        {
            // 18.19 review N2: the stock login moved it on at once (AddPlayerToMap refused: the go-back trigger or S's homebind).  Outside the
            // place: back to S*, as the final-map check does (deferred: stored at the next update).  Still in the place: the ward decision below,
            // as for a first arrival
            state.movedOutAtLogin = false;
            if (!samePlace)
            {
                _SendLoginIdentityBack("fixup", "its way in couldn't be used", Acore::StringFormat("the login was moved on to map {} (world {})", mapId,
                    uint32(mapWorld)), false);
                return;
            }
        }
        // A later arrival before the seat (a teleport of another kind): still the place entered, or the login identity is over there
        else if (samePlace)
            return;
        else
        {
            _SetLoginWard(false);
            state.stage = MW_LOGIN_IDENTITY_STAGE_NONE;
            state.world = MW_LOGIN_IDENTITY_PLAIN;  // Review S5: not in the world entered, and never seated there
            m_mwLoginIdentityTick = false;
            LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {}: arrived on map {} (world {}) before the seat; the login is over, the ward is off",
                GetName(), GetGUID().GetCounter(), uint32(state.askedWorld), mapId, uint32(mapWorld));
            return;
        }
    }
    else
    {
        state.arrived = true;
        if (IsBeingTeleportedFar())
        {
            // The stock login's own move on (CharacterHandler: AddPlayerToMap or the instance check refused): no ward here, the next arrival decides
            state.movedOutAtLogin = true;
            LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} on map {}: the login moves it on at once; its next arrival is checked",
                GetName(), GetGUID().GetCounter(), uint32(state.world), mapId);
            return;
        }
    }
    if (!m_mwClassSet.loaded || DoesClassSetFitPlace(mapWorld, MapWorlds::GetPlaneOfMap(mapId)))
        return;                                 // Nothing to wait for but the client: no ward
    _SetLoginWard(true);
    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} on map {}: the set does not fit yet; the login ward is on", GetName(),
        GetGUID().GetCounter(), uint32(state.world), mapId);
}

void Player::_SetLoginWard(bool on)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (on)
    {
        for (UnitFlags flag : { UNIT_FLAG_IMMUNE_TO_PC, UNIT_FLAG_IMMUNE_TO_NPC })
            if (!HasUnitFlag(flag))
            {
                SetUnitFlag(flag);
                state.wardFlagsAdded |= uint32(flag);
            }
        m_mwLoginWard = true;
        return;
    }
    for (UnitFlags flag : { UNIT_FLAG_IMMUNE_TO_PC, UNIT_FLAG_IMMUNE_TO_NPC })
        if (state.wardFlagsAdded & uint32(flag))
            RemoveUnitFlag(flag);
    state.wardFlagsAdded = 0;
    m_mwLoginWard = false;
}

bool Player::_TellLoginWardRefusal()
{
    // Always true (RefuseWhileLoginWarded's answer): the line is told at most every MW_LOGIN_IDENTITY_REFUSAL_MS
    MWLoginIdentityState& state = m_mwLoginIdentity;
    uint32 const now = getMSTime();
    if (state.lastRefusalMS != 0 && getMSTimeDiff(state.lastRefusalMS, now) < MW_LOGIN_IDENTITY_REFUSAL_MS)
        return true;
    state.lastRefusalMS = now ? now : 1;
    if (GetSession())
        ChatHandler(GetSession()).SendSysMessage("You are still arriving. Your classes change in a moment.");
    return true;
}

void Player::_SendLoginIdentityBack(char const* tag, std::string const& reason, std::string const& detail, bool storeNow)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} from saved {}: fallback:{} ({}; {}); back to S* (map {}) by map {}, the ward stays until then",
        GetName(), GetGUID().GetCounter(), uint32(state.askedWorld), uint32(state.savedWorld), tag, reason, detail, state.savedSpot.GetMapId(),
        state.returnSpot.GetMapId());
    std::string const line = Acore::StringFormat("You couldn't enter {}: {}. You are going back to {}.", MWWorlds::GetWorldName(state.askedWorld), reason,
        MWWorlds::GetWorldName(state.savedWorld));
    // In the world (the cap, step (d)): told now, before the teleport the store sets off.  Else (the fix-ups) at the first update in the world
    if (storeNow && IsInWorld() && GetSession())
        ChatHandler(GetSession()).SendSysMessage(line);
    else
        state.pendingLine = line;
    state.stage = MW_LOGIN_IDENTITY_STAGE_RETURNING;
    // 18.19 review S5: the character goes back as S; the identity of this login is over
    state.world = MW_LOGIN_IDENTITY_PLAIN;
    m_mwLoginIdentityTick = true;
    // 18.19 review S4b: the cap and step (d) run in Player::Update, so the return is stored in the same call (the stock delayed teleport, taken at
    // the end of this update): no repair switch can land between the decision and the teleport.  The fix-up is decided outside the world: deferred
    if (storeNow)
        _StoreLoginIdentityReturn();
    else
        state.returnPending = true;
}

void Player::_StoreLoginIdentityReturn()
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (HasDelayedTeleport())
        LOG_INFO("server.mwlogin", "login identity: player {} ({}): a teleport is already on its way; S* is not sent", GetName(), GetGUID().GetCounter());
    else
    {
        LOG_INFO("server.mwlogin", "login identity: player {} ({}) goes back to S* (map {}) at map {} {:.1f} {:.1f} {:.1f}", GetName(), GetGUID().GetCounter(),
            state.savedSpot.GetMapId(), state.returnSpot.GetMapId(), state.returnSpot.GetPositionX(), state.returnSpot.GetPositionY(),
            state.returnSpot.GetPositionZ());
        _StoreDelayedTeleport(state.returnSpot, state.returnExact ? TELE_TO_EXACT_MAP : 0);
    }
    state.returnStored = true;
}

void Player::_EndLoginIdentityDead()
{
    // Lead ruling on 18.19 review N9: dead (or a ghost) before the seat: no cross-world return of a body.  The ward comes off, and the character stays
    // where it died, to the stock death path (release, corpse, graveyard); the arrival repair goes on as after any arrival
    MWLoginIdentityState& state = m_mwLoginIdentity;
    _SetLoginWard(false);
    state.stage = MW_LOGIN_IDENTITY_STAGE_NONE;
    state.returnPending = false;
    m_mwLoginIdentityTick = false;
    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {}: died before the seat on map {}; no return to S*, the ward is off", GetName(),
        GetGUID().GetCounter(), uint32(state.askedWorld), GetMapId());
}

bool Player::_LoginIdentityTakesUnfitHome(std::string const& why)
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    if (state.stage == MW_LOGIN_IDENTITY_STAGE_RETURNING)
        return true;                            // Already on its way back to S*
    if (state.stage != MW_LOGIN_IDENTITY_STAGE_ARMED)
        return false;
    if (!IsAlive())
    {
        _EndLoginIdentityDead();                // N9: no return; the stock step (d) answers as for any character
        return false;
    }
    _SendLoginIdentityBack("step-d", "none of your classes can be played there yet", Acore::StringFormat("the repair's step (d): {}", why), true);
    return true;
}

void Player::_SettleLoginIdentity()
{
    MWLoginIdentityState& state = m_mwLoginIdentity;
    bool const wasWarded = m_mwLoginWard;
    _SetLoginWard(false);
    state.stage = MW_LOGIN_IDENTITY_STAGE_SETTLED;
    m_mwLoginIdentityTick = false;

    WorldLocation spot(GetMapId(), GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
    LOG_INFO("server.mwlogin", "login identity: player {} ({}) world {} on map {}: seated (Primary {}){}; OnPlayerLoginIdentitySeated", GetName(),
        GetGUID().GetCounter(), uint32(state.world), GetMapId(), sMWClassMgr->GetClassName(GetPrimaryClass().cls), wasWarded ? ", the ward is off" : "");
    sScriptMgr->OnPlayerLoginIdentitySeated(this, state.world, spot);

    // The corrective teleport (D558, S10): a module's spot of the same world (Azeroth and Norrath are one place), valid, and more than 5 yards away
    if (spot.GetMapId() == GetMapId() && GetExactDist(spot.GetPositionX(), spot.GetPositionY(), spot.GetPositionZ()) <= MW_LOGIN_IDENTITY_CORRECTIVE_YARDS)
        return;
    uint8 const spotWorld = MapWorlds::GetWorldOfMap(spot.GetMapId());
    bool const sameWorld = spotWorld == state.placeWorld || (MWCharEnum::SharesPlace(spotWorld) && MWCharEnum::SharesPlace(state.placeWorld));
    if (!sameWorld || !MWWorldStart::IsValidStart(spotWorld, spot) || HasDelayedTeleport())
    {
        LOG_INFO("server.mwlogin", "login identity: player {} ({}): a module's seated spot (map {}) is turned away ({})", GetName(), GetGUID().GetCounter(),
            spot.GetMapId(), !sameWorld ? "another world" : HasDelayedTeleport() ? "a teleport is already on its way" : "not a valid spot");
        return;
    }
    LOG_INFO("server.mwlogin", "login identity: player {} ({}): the corrective teleport to map {} {:.1f} {:.1f} {:.1f}", GetName(), GetGUID().GetCounter(),
        spot.GetMapId(), spot.GetPositionX(), spot.GetPositionY(), spot.GetPositionZ());
    _StoreDelayedTeleport(spot, 0);
}
