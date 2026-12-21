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

#ifndef _MW_CHAR_ENUM_H
#define _MW_CHAR_ENUM_H

#include "DatabaseEnv.h"
#include "Define.h"
#include "MWWorlds.h"
#include "ObjectGuid.h"
#include "QueryHolder.h"
#include <map>
#include <unordered_map>
#include <vector>

class WorldPacket;
class WorldSession;
struct MWEnumCharacterCache;    // WorldSession.h

// MW-DEV 18.15a (research 18 chunk 18.15; MWDevNotes PLAN s1815 Rev 1 C2; E:\MW\SHARED.md sections 3 and 11): the framed character list.
//
// A client announces it by a 4-byte body on CMSG_CHAR_ENUM, MW_ENUM_ANNOUNCE_MAGIC (the stock packet is empty).  The session keeps that for its
// life (WorldSession::MWEnumAnnounced); MW-DEVOPS's handoff rebuild sends the same body for a session that had announced.  A client that sends
// no body gets today's list, byte for byte.  The block after the stock SMSG_CHAR_ENUM rows (little endian):
//   u32 magic (the same 4 bytes), u32 blockLen (bytes after this field), u8 version 1, u8 features (MWEnumFeature), u8 charCount (= stock count),
//   u32 legacyLen, legacy[legacyLen] (what PlayerScript::OnPlayerCharEnum appended: today mod-everquest's 2 + 8n bytes, verbatim),
//   per character in the stock order: u16 charLen (bytes after it), u32 guidLow, u8 charFlags (MWEnumCharFlags), u8 lastWorld (0xFF unknown),
//     u8 savedWorld, u8 identityCount, per identity: u16 entryLen (bytes after it), u8 world, u8 idFlags (MWEnumIdentityFlags), u8 gender,
//     u8 reason (MWLoginIdentityResult), u8 primaryWorld (0xFF none), u16 primaryClassId, u8 primaryLevel, u8 secondaryWorld (0xFF none),
//     u16 secondaryClassId, u32 mapId (0xFFFFFFFF none stored), u32 zoneId (0 unknown), u16 lookLen, look[lookLen].
// Readers skip what they do not know by the lengths; a later version adds fields only at the end of a record or an entry.  A record that would
// pass 65535 bytes is sent with every look of that character emptied (a WARN line); a look that alone passes an entry's room is dropped
constexpr uint32 MW_ENUM_ANNOUNCE_MAGIC         = 0x4D574531;   // "MWE1" (the house order of MWW1 / MWW2)
constexpr uint8 MW_ENUM_BLOCK_VERSION           = 1;
constexpr uint32 MW_ENUM_NO_MAP                 = 0xFFFFFFFF;
constexpr uint8 MW_ENUM_NO_WORLD                = 0xFF;
constexpr std::size_t MW_ENUM_HEADER_BYTES      = 15;           // magic to legacyLen: the whole frame of a 0-character list
constexpr std::size_t MW_ENUM_RECORD_FIXED_BYTES = 8;           // guidLow to identityCount
constexpr std::size_t MW_ENUM_ENTRY_FIXED_BYTES = 21;           // world to lookLen

// research 18's at-login services (MW-DEV, reserved by 18.15a for their chunks; Player.h's AtLoginFlags end at 0x800): 18.20's gender reset,
// D605's full reset and D606's race change.  Nothing sets them yet.  MW_AT_LOGIN_GENDER_RESET is unused and stays reserved: 18.20 is a refusal,
// not a service (Nathan 2026-12-19: no gender change; the full reset is the way)
constexpr uint32 MW_AT_LOGIN_GENDER_RESET       = 0x1000;
constexpr uint32 MW_AT_LOGIN_FULL_RESET         = 0x2000;
constexpr uint32 MW_AT_LOGIN_RACE_CHANGE        = 0x4000;
// The at-login services that refuse a login as another world (reason 5): rename (0x01), customize (0x08), faction (0x40) and race change (0x80)
// and the three above.  AT_LOGIN_FIRST and the AT_LOGIN_RESET_* flags do not refuse
constexpr uint32 MW_ENUM_SERVICE_PENDING_MASK   = 0x01 | 0x08 | 0x40 | 0x80 | MW_AT_LOGIN_GENDER_RESET | MW_AT_LOGIN_FULL_RESET | MW_AT_LOGIN_RACE_CHANGE;

enum MWEnumFeature : uint8
{
    MW_ENUM_FEATURE_LOGIN_IDENTITY  = 0x01      // The server answers MSG_MW_LOGIN_IDENTITY (18.19a); 0 until then
};

enum MWEnumCharFlags : uint8
{
    MW_ENUM_CHAR_GENDER_RESET       = 0x01,     // Reserved for 18.20 (never set by 18.15a)
    MW_ENUM_CHAR_GHOST              = 0x02      // characters.playerFlags has PLAYER_FLAGS_GHOST
    // 0x04-0x80 reserved for 18.27
};

enum MWEnumIdentityFlags : uint8
{
    MW_ENUM_ID_LOGINABLE            = 0x01,     // Reason 0.  The saved world has it even when bit 4 is set: a plain login is never refused
    MW_ENUM_ID_HAS_POSITION         = 0x02,     // mapId / zoneId are a stored spot (the saved world's own, or 18.14's row)
    MW_ENUM_ID_SAVED_WORLD          = 0x04,     // The world a plain login enters
    MW_ENUM_ID_HAS_PAIR             = 0x08,     // The pair fields are filled (the live pair for the saved world, else the remembered row)
    MW_ENUM_ID_NOT_PLAYED           = 0x10      // MWClassMgr::IsWorldPlayedBy said no for this account
};

// The list's reason and, from 18.19a, MSG_MW_LOGIN_IDENTITY's result (PLAN Rev 1 C2).  254 is the client's own timeout
enum MWLoginIdentityResult : uint8
{
    MW_LOGIN_IDENTITY_OK                    = 0,
    MW_LOGIN_IDENTITY_NOT_YOUR_CHARACTER    = 1,
    MW_LOGIN_IDENTITY_NO_IDENTITY           = 2,
    MW_LOGIN_IDENTITY_NOT_PLAYED            = 3,    // Also "unavailable": the saved world whose module is off
    MW_LOGIN_IDENTITY_DEAD                  = 4,
    MW_LOGIN_IDENTITY_SERVICE_PENDING       = 5,
    MW_LOGIN_IDENTITY_IN_WORLD              = 6,
    MW_LOGIN_IDENTITY_NO_PLACE              = 7,
    MW_LOGIN_IDENTITY_NO_CLASS              = 8,
    MW_LOGIN_IDENTITY_ON_TRANSPORT          = 9,
    MW_LOGIN_IDENTITY_BAD_REQUEST           = 255
};

// The framed list's reads (announced sessions only): the stock list's statement, the core's MW statements, then the modules' (phase 1 of the
// look seam: PlayerScript::OnPlayerCharEnumLooksQuery adds them with AddModuleQuery; phase 2, OnPlayerCharEnumLooks, reads them back with
// GetModuleResult by the same world and tag).  One async holder per list
class AC_GAME_API MWEnumQueryHolder : public CharacterDatabaseQueryHolder
{
public:
    enum CoreQuery : uint8
    {
        QUERY_STOCK = 0,            // CHAR_SEL_ENUM or CHAR_SEL_ENUM_DECLINED_NAME, exactly as the legacy list
        QUERY_CHARACTER,
        QUERY_IDENTITY,
        QUERY_WORLD_POSITION,
        QUERY_WORLD_SET,
        QUERY_CLASS,
        MAX_CORE_QUERY
    };

    explicit MWEnumQueryHolder(uint32 accountId) : _accountId(accountId) { }
    uint32 GetAccountId() const { return _accountId; }
    bool Initialize();

    // A module's statement, keyed by its own world and a tag of its choosing (one statement per key).  The holder takes the statement WHATEVER
    // the result: on false (a second statement for a key, logged) it is already deleted.  Never touch stmt after the call.  Only from
    // OnPlayerCharEnumLooksQuery
    bool AddModuleQuery(uint8 world, uint8 tag, CharacterDatabasePreparedStatement* stmt);
    // Null for a key never added and for a query with no rows
    PreparedQueryResult GetModuleResult(uint8 world, uint8 tag) const;

private:
    uint32 _accountId;
    std::size_t _size = 0;
    std::map<uint16, std::size_t> _moduleQueries;   // (world << 8 | tag) -> index
};

namespace MWCharEnum
{
    // Nathan O-291 (N1/N2): Azeroth and Norrath are two identities at the character list (each its own gender, flags, look and reason) that
    // SHARE one place and one class pair: either logs in at the same spot as the same pair.  The one definition of that group, for the list
    // and for 18.19's login
    constexpr uint8 SHARED_PLACE_WORLDS[] = { MW_WORLD_AZEROTH, MW_WORLD_NORRATH };
    constexpr bool SharesPlace(uint8 world) { return world == MW_WORLD_AZEROTH || world == MW_WORLD_NORRATH; }
    // The class setup's key (MWWorlds::SetupKey) folds exactly this group into one key
    static_assert(MWWorlds::SetupKey(MW_WORLD_AZEROTH) == MWWorlds::SetupKey(MW_WORLD_NORRATH) && MWWorlds::SetupKey(MW_WORLD_MIDGARD) == MW_WORLD_MIDGARD &&
        MWWorlds::SetupKey(MW_WORLD_PRIMAL_EARTH) == MW_WORLD_PRIMAL_EARTH, "MWWorlds::SetupKey must fold exactly MWCharEnum::SharesPlace's group");
    // Whether a login as world moves the character away from its saved place: not for the saved world, and not for the saved world's sibling
    // in the shared group (same spot, same pair).  Only a move is refused for a ghost (4) or on a transport (9) (coordinator's ruling on O-291)
    constexpr bool LoginMoves(uint8 world, uint8 savedWorld) { return world != savedWorld && !(SharesPlace(world) && SharesPlace(savedWorld)); }

    // CMSG_CHAR_ENUM's body: true when it is the announce.  Reads 4 bytes when there are at least 4, then finishes the packet
    bool ReadAnnounce(WorldPacket& recvData);

    // Queues the framed list's reads for an announced session; the session's HandleCharEnum(stock result, &holder) runs when they are back.
    // False (logged) when the reads could not be set up: the caller sends the legacy list
    bool QueueFramedList(WorldSession* session);

    // Appends the block to a finished stock list (guids: the characters BuildEnumData accepted, in order) and refills the session's cache
    void AppendBlock(MWEnumQueryHolder const& holder, std::vector<ObjectGuid> const& guids, WorldPacket& data,
        std::unordered_map<ObjectGuid::LowType, MWEnumCharacterCache>& cache);

    // One identity's reason (MWLoginIdentityResult): the single rule of the list, for 18.19's request and LoadFromDB's re-check too.  The saved
    // world: 0, or 3 when its world has no handler (its module is off).  Any other world, first hit wins: not played (3), an at-login service
    // pending (5), a ghost (4) and saved on a transport (9) only when the login moves the character (moves: LoginMoves), no class the world's rule
    // lets be the Primary (8).  7 (no place) needs the world-start
    // resolver and is never given by 18.15a
    uint8 IdentityReason(bool isSavedWorld, bool moves, bool hasHandler, bool played, bool servicePending, bool ghost, bool onTransport, bool hasClassForWorld);
}

#endif
