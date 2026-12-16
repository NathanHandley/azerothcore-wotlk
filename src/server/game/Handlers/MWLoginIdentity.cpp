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

// MW-DEV 18.19a: MSG_MW_LOGIN_IDENTITY and the session's stash (MWLoginIdentity.h has the wire and the rules)

#include "MWLoginIdentity.h"
#include "GameTime.h"
#include "Log.h"
#include "MWCharEnum.h"
#include "MWWorldStart.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "TC9Sidecar.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"

namespace
{
    void SendLoginIdentityAnswer(WorldSession* session, ObjectGuid guid, uint8 world, uint8 result)
    {
        WorldPacket data(MSG_MW_LOGIN_IDENTITY, 11);
        data << uint8(MW_LOGIN_IDENTITY_VERSION);
        data << uint64(guid.GetRawValue());
        data << uint8(world);
        data << uint8(result);
        session->SendPacket(&data);

        // 18.19 review N4: the request is the client's to send, so 1 and 255 (nothing decided) log at DEBUG; the real outcomes at INFO
        if (result == MW_LOGIN_IDENTITY_NOT_YOUR_CHARACTER || result == MW_LOGIN_IDENTITY_BAD_REQUEST)
            LOG_DEBUG("server.mwlogin", "login identity: account {} character {} world {}: answer {}", session->GetAccountId(), guid.GetCounter(),
                uint32(world), uint32(result));
        else
            LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: answer {}", session->GetAccountId(), guid.GetCounter(),
                uint32(world), uint32(result));
    }
}

void WorldSession::HandleMWLoginIdentityOpcode(WorldPacket& recvData)
{
    if (recvData.size() - recvData.rpos() < MW_LOGIN_IDENTITY_REQUEST_BYTES)
    {
        recvData.rfinish();
        SendLoginIdentityAnswer(this, ObjectGuid::Empty, MW_LOGIN_IDENTITY_NO_WORLD, MW_LOGIN_IDENTITY_BAD_REQUEST);
        return;
    }

    uint8 version = 0;
    uint64 rawGuid = 0;
    uint8 world = 0;
    recvData >> version >> rawGuid >> world;
    recvData.rfinish();                                 // A later version may add fields after these
    ObjectGuid guid(rawGuid);

    if (version != MW_LOGIN_IDENTITY_VERSION || PlayerLoading() || GetPlayer())
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_BAD_REQUEST);
        return;
    }

    // 18.19 review S2: world 0xFF clears the stash, whatever the guid (the client sends it after a timeout or an answer it could not use, and
    // before a plain EnterWorld), so a late answer never turns a plain login into an identity login.  Answered 0 with world 0xFF
    if (world == MW_LOGIN_IDENTITY_NO_WORLD)
    {
        DropMWLoginIdentity("cleared by the client");
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_OK);
        return;
    }

    if (sToCloud9Sidecar->ClusterModeEnabled())
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_NOT_PLAYED);
        return;
    }

    if (!guid.IsPlayer() || !IsLegitCharacterForAccount(guid))
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_NOT_YOUR_CHARACTER);
        return;
    }

    MWEnumCharacterCache const* cache = GetMWEnumCharacter(guid.GetCounter());
    if (!cache)
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_BAD_REQUEST);
        return;
    }

    if (ObjectAccessor::FindConnectedPlayer(guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guid.GetCounter()))
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_IN_WORLD);
        return;
    }

    auto itr = cache->ReasonByWorld.find(world);
    if (itr == cache->ReasonByWorld.end())
    {
        SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_NO_IDENTITY);
        return;
    }

    if (itr->second != MW_LOGIN_IDENTITY_OK)
    {
        SendLoginIdentityAnswer(this, guid, world, itr->second);
        return;
    }

    // 18.19 review S3c: reason 7.  A login that moves the character to a world with no stored spot enters at the login start; none: 7, and
    // nothing is stashed.  T903: the login's own rule (MWWorldStart::ResolveLoginStart) with the homebind the login would load (the list's row,
    // as Player::_LoadHomeBind takes it), so the one place's homebind or race start is accepted as the login accepts it; O-309: the one place
    // then takes its default start (the Norrath race start) rather than 7, as the login does.  The world thread.
    // The list's homebind is current because every list clears the cache and an inn bind's queued write (Player::SetHomebind) lands before the
    // next CMSG_CHAR_ENUM's read only while CharacterDatabase.WorkerThreads = 1 (a MergedWorlds rule, worldserver.conf.dist).  A stale one only
    // makes the login fall back with reason 7's line; it never misplaces the character
    if (MWCharEnum::LoginMoves(world, cache->SavedWorld) && world < MW_IDENTITY_WORLDS && !(cache->SpotWorldMask & (1u << world)))
    {
        WorldLocation const homebindRow(cache->HomebindMap, cache->HomebindX, cache->HomebindY, cache->HomebindZ, 0.0f);
        MWWorldStartHints const hints = MWWorldStart::OfflineLoginHints(guid, cache->HasHomebind, homebindRow, Expansion());
        WorldLocation start;
        uint8 placeWorld = world;               // Out-params only here: the answer needs the yes or no
        uint8 source = MW_WORLD_START_NONE;
        if (!MWWorldStart::ResolveLoginStart(guid, world, hints, start, placeWorld, source))
        {
            // T903 review N4: what the rule was asked, for reason 7's diagnosis
            LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: no login start (listed homebind row {} map {}; asked homebind {} "
                "map {}; race {} class {})", GetAccountId(), guid.GetCounter(), uint32(world), cache->HasHomebind ? "yes" : "no", cache->HomebindMap,
                hints.hasHomebind ? "yes" : "no", hints.homebind.GetMapId(), uint32(hints.race), uint32(hints.playerClass));
            SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_NO_PLACE);
            return;
        }
    }

    if (_mwLoginIdentity.World != MW_LOGIN_IDENTITY_NO_WORLD)
        DropMWLoginIdentity("replaced by a new request");

    _mwLoginIdentity.Guid = guid;
    _mwLoginIdentity.World = world;
    _mwLoginIdentity.IssuedMS = uint32(GameTime::GetGameTimeMS().count());
    // The answer above is the list's reason, which MWCharEnum::IdentityReason(isSaved, MWCharEnum::LoginMoves(world, savedWorld), ...) made: the
    // saved world's Azeroth/Norrath sibling moves nothing, so a ghost or a transport never refuses it (18.15a's sibling rule).  Such a login is plain
    LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: stashed{}", GetAccountId(), guid.GetCounter(), uint32(world),
        !MWCharEnum::LoginMoves(world, cache->SavedWorld) ? (world == cache->SavedWorld ? " (the saved world: a plain login)"
        : " (the saved world's sibling, one shared place: a plain login)") : "");
    SendLoginIdentityAnswer(this, guid, world, MW_LOGIN_IDENTITY_OK);
}

void WorldSession::DropMWLoginIdentity(char const* why)
{
    if (_mwLoginIdentity.World == MW_LOGIN_IDENTITY_NO_WORLD)
        return;

    LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: stash dropped ({})", GetAccountId(),
        _mwLoginIdentity.Guid.GetCounter(), uint32(_mwLoginIdentity.World), why);
    _mwLoginIdentity = MWLoginIdentityStash();
}

void WorldSession::TakeMWLoginIdentityForLogin(ObjectGuid playerGuid)
{
    // The login's own state always starts from this login: whatever an earlier, refused login left is gone
    _mwLoginIdentityLogin = MWLoginIdentityStash();

    if (_mwLoginIdentity.World == MW_LOGIN_IDENTITY_NO_WORLD)
        return;

    if (_mwLoginIdentity.Guid != playerGuid)
    {
        DropMWLoginIdentity("a login of another character");
        return;
    }

    if (getMSTimeDiff(_mwLoginIdentity.IssuedMS, uint32(GameTime::GetGameTimeMS().count())) > MW_LOGIN_IDENTITY_STASH_MS)
    {
        DropMWLoginIdentity("stash expired");
        return;
    }

    _mwLoginIdentityLogin = _mwLoginIdentity;
    _mwLoginIdentity = MWLoginIdentityStash();
    LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: taken by the login", GetAccountId(), playerGuid.GetCounter(),
        uint32(_mwLoginIdentityLogin.World));
}

void WorldSession::DropMWLoginIdentityLogin(char const* why)
{
    if (_mwLoginIdentityLogin.World == MW_LOGIN_IDENTITY_NO_WORLD)
        return;

    LOG_INFO("server.mwlogin", "login identity: account {} character {} world {}: the login's request dropped ({})", GetAccountId(),
        _mwLoginIdentityLogin.Guid.GetCounter(), uint32(_mwLoginIdentityLogin.World), why);
    _mwLoginIdentityLogin = MWLoginIdentityStash();
}

uint8 WorldSession::TakeMWLoginWorld(ObjectGuid playerGuid)
{
    if (_mwLoginIdentityLogin.World == MW_LOGIN_IDENTITY_NO_WORLD)
        return MW_LOGIN_IDENTITY_NO_WORLD;

    if (_mwLoginIdentityLogin.Guid != playerGuid)
    {
        DropMWLoginIdentityLogin("the login loads another character");
        return MW_LOGIN_IDENTITY_NO_WORLD;
    }

    uint8 const world = _mwLoginIdentityLogin.World;
    _mwLoginIdentityLogin = MWLoginIdentityStash();
    return world;
}
