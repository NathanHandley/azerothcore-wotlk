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

#ifndef _MW_LOGIN_IDENTITY_H
#define _MW_LOGIN_IDENTITY_H

#include "Define.h"

// MW-DEV 18.19a (research 18 chunk 18.19; MWDevNotes PLAN s1815 Rev 1 C2, S14; E:\MW\SHARED.md sections 3 and 11): login by world identity.
//
// MSG_MW_LOGIN_IDENTITY (0x570), one number both ways, at the character list (STATUS_AUTHED, the world thread):
//   client -> server: u8 version (1), u64 guid, u8 world (core MWWorld)
//   server -> client: u8 version (1), u64 guid, u8 world, u8 result (MWLoginIdentityResult, MWCharEnum.h)
// Every request is answered, 1 and 255 included.  The server reads memory only: the last framed character list's cache
// (WorldSession::GetMWEnumCharacter), which already holds each listed world's reason.  On 0 the session keeps {guid, world} (the stash) for the
// client's CMSG_PLAYER_LOGIN of that guid; the client binds the answer to its selection and sends the stock login.  CMSG_PLAYER_LOGIN alone
// stays today's login.
//
// The answers, first hit wins:
//   255  shorter than 10 bytes, a version other than 1, a login pending or a player on the session;
//   3    cluster mode (not supported by 18.19, PLAN Q-I6);
//   1    not a player guid, or not one of this account's characters;
//   255  no framed list holds the character (a legit character the session has not listed yet);
//   6    the character is still in the world (a connected player or an offline session holds it);
//   2    the world is not listed for it;
//   the list's reason for the world (3, 4, 5, 8, 9), else 0.  That reason is MWCharEnum::IdentityReason(isSaved,
//   MWCharEnum::LoginMoves(world, savedWorld), ...), so the answer and the list agree by construction: the saved world's Azeroth/Norrath sibling
//   (O-291) moves nothing and is never refused for a ghost (4) or a transport (9); it keeps 3, 5 and 8;
//   7    (18.19 review S3c) a login that moves the character, to a world with no stored spot (the list's MW_ENUM_ID_HAS_POSITION), whose start
//        the login's own rule does not find (T903: MWWorldStart::ResolveLoginStart, the one place's homebind else the world start, with the
//        homebind the login would load: the list's row as Player::_LoadHomeBind takes it, else the race start).  O-309: the Azeroth/Norrath
//        place then takes its default start (the Norrath race start), so 7 there needs a data set with no Norrath start at all; Midgard,
//        Primal Earth and the other worlds keep 7 when their own start fails.  The character list does
//        not send 7 yet: it lists such a world loginable, and the login falls back with reason 7's line.
//
// The stash (S14): one per session.  A new request replaces it (requests are refused while a login is pending); it expires after
// MW_LOGIN_IDENTITY_STASH_MS (10 s: the client's own 5 s wait and a margin, review S2); it is dropped by a new CMSG_CHAR_ENUM, a CMSG_CHAR_DELETE, a login of another guid and the reconnect path.  A
// login of its guid moves it into the login's own state, kept through the delayed (account bank, rollover) path and handed to the
// LoginQueryHolder (LoginQueryHolder::GetMWLoginWorld), so no later request can touch a pending login.  Logs: server.mwlogin

constexpr uint8 MW_LOGIN_IDENTITY_VERSION       = 1;
constexpr uint8 MW_LOGIN_IDENTITY_NO_WORLD      = 0xFF;     // The stash is empty; LoginQueryHolder: a plain login
constexpr uint32 MW_LOGIN_IDENTITY_STASH_MS     = 10000;    // An accepted request not used by a login within this expires (the client gives up
                                                            // after 5 s; a late answer must not turn a later plain Enter World into this login)
constexpr uint32 MW_LOGIN_IDENTITY_REQUEST_BYTES = 10;     // version, guid, world

#endif
