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

#ifndef _MW_CHARACTER_SERVICE_H
#define _MW_CHARACTER_SERVICE_H

#include "DatabaseEnv.h"
#include "Define.h"
#include "ObjectGuid.h"
#include "QueryHolder.h"
#include "SharedDefines.h"
#include <map>
#include <vector>

// MW-DEV 18.27 1A (PLAN-1827-1 Rev 1 sections 3, 4.1 and 11; BUILD-PLAN-1A; E:\MW\SHARED.md: the 0x570-0x577 row): the character service at the
// character list.  MSG_MW_CHARACTER_SERVICE (0x573), one number both ways as 0x570 (STATUS_AUTHED, the world thread), little endian:
//   client -> server: u8 version 1, u8 op, u64 guid
//     op 0 (the state request): nothing more (a longer tail is skipped).  Answered by 1D for any of the account's characters
//     op 1 (apply): u8 type (1 Full reset, 2 Race change, 3 set up a world), then the WoW part as CMSG_CHAR_CREATE minus the name, the
//       class and the outfit, in create's order: u8 race, u8 gender, u8 skin, u8 face, u8 hairStyle, u8 hairColor, u8 facialHair; then the create
//       block (MWCreateBlock.h; REQUIRED: there is no class byte, section 5's world 0 class is the WoW class); then the module bytes
//       (the rest, at most 64, as at create: mod-everquest's 9)
//   server -> client: u8 version 1, u8 op, u64 guid, u8 result, u8 mwReason
//     result: 0 RESPONSE_SUCCESS, MW_CHAR_CHANGE_REFUSED (0x70) for an MW rule (mwReason below).  op 1: nothing more; on success the server then
//     sends the character list again.
//     op 0, result 0 only (1D): u8 pendingType (1 a Full reset is pending, else 2 a Race change, else 0), u8 role, u8 role2, u8 alignment, u8 worldCount, then per world
//       (ascending) u8 world, u8 gender, u8 identityFlags (the low byte), u8 pickSlot (1 Primary, 2 Secondary, 0 none), u16 pickClassId,
//       u8 heldCount, heldCount x { u16 classId, u8 level, u8 closedMask (MWClassClosedReason; 0 while a value is unset) }; then u16 moduleLen
//       and the module sections as TLV (u8 id, u16 len, bytes).  A failed read answers 0x70/8, never a part of the body
// 1A applies a Full reset whose WoW race is the stored one: the look and the gender, each section-4 world's identity (gender, set up), the
// picks as mw_character_service_pick rows (landed by the class switch at the next login, 1C), and at_login loses MW_AT_LOGIN_FULL_RESET and gains
// AT_LOGIN_CHECK_ACHIEVS | AT_LOGIN_RESURRECT.  MW-DEV 18.27 1B (BUILD-PLAN-1B): a changed WoW race passes the stock race and faction checks (a stock
// code with mwReason 0; mail does not refuse, T1312) and the seated classes' rule (0x70/4: each must have a start for the new race; made
// permanent by 1C), then writes the race and runs the stock conversion (WorldSession::_AppendRaceFactionChange) in the same transaction; characters.class keeps
// its value.  Every refusal writes one INFO line on server.mwclass
// "character service: account A character G refused: <reason text> (0x70/N)"
// MW-DEV 18.27 piece 2 (PLAN-1827-2; Nathan's answer 12, and 2026-12-19: no gender and no faction change): type 2, the Race change, is type 1's packet
// with most of it LOCKED: the WoW gender, the roles and the alignment, section 4 (exactly the set-up worlds, each with its stored gender) and the WoW
// race's faction must be as stored (0x70/3), and section 5 names a class the character holds in each world (0x70/4; it is only checked against, never
// saved).  Free: the WoW race and look, and the modules' look (EverQuest's race, look and start town, Ragnarok's head, City of Heroes' costume).
// Roles and alignment are the waiting service picks' when an applied Full reset has not landed yet (op 0 answers them for pendingType 2), so its choices
// and the Race change fit together.  Written: the look, a changed race with the stock conversion (no faction change: languages and the achievement
// recheck), the modules' rows, at_login.  Never: the identity rows, the service picks, characters.class, the place.  A pending Full reset goes first
// (type 2: 0x70/1) and leaves a waiting Race change alone
// T1362 (Nathan's Q41; Lane Core 2026-12-24): type 3, "set up a world", is type 1's packet for ONE world the character skipped, Midgard (1) or Primal
// Earth (2); no at_login flag asks for it.  The seven WoW bytes are read and ignored.  The block has section 1 (the roles and the alignment as stored,
// or the picks' of an applied Full reset that has not landed yet: else 0x70/3), sections 4 and 5 with that world alone (its class in slot 3) and the
// world's own section (2 or 3).  Refused: 0x70/11 the world is set up already, 0x70/12 a Full reset or a Race change waits, 0x70/13 the character has no
// stored roles or alignment, 0x70/4 the class is not offered or closed.  Written, in one transaction: the world's identity (its gender, set up), its class
// as a creation's held one (level 1, MW_CHARACTER_CLASS_FLAG_CREATE_PICK: the first visit seats it; a record the character has keeps everything and
// gets the mark only), the class as the Primary of the world's remembered set and the module's rows.  Never: the WoW race and look, the
// service picks, at_login, the place, another world

constexpr uint8 MW_CHARACTER_SERVICE_VERSION        = 1;
constexpr uint32 MW_CHARACTER_SERVICE_HEADER_BYTES  = 10;   // version, op, guid
constexpr uint32 MW_CHARACTER_SERVICE_APPLY_BYTES   = 8;    // type, then the seven WoW bytes (race to facialHair)

// MW-DEV 18.20 (Nathan 2026-12-19: "Disable gender change capability (as well as specifically faction change). If a player wants to change gender or
// faction, we'll require them to do the full alignment/role/creation reset"; PLAN-1820 Rev 2): the answer to a refused customize, faction change or race
// change.  The first value past the stock ResponseCodes (the last is 0x67), reserved in SHARED; the MW client shows it as GlueStrings
// CHAR_MW_CHANGE_REFUSED, an older one its stock failure text.  MW-DEV 18.27 1A: moved here from CharacterHandler.cpp (where 18.20 made it a
// file-static) so the character service answers its MW refusals with the same value; 18.20's three refusals are unchanged
constexpr ResponseCodes MW_CHAR_CHANGE_REFUSED = ResponseCodes(0x70);

enum MWCharacterServiceOp : uint8
{
    MW_CHARACTER_SERVICE_OP_STATE       = 0,    // 1D: the state answer (BUILD-PLAN-1D; 1A-1C refused it with 0x70/7)
    MW_CHARACTER_SERVICE_OP_APPLY       = 1
};

enum MWCharacterServiceType : uint8
{
    MW_CHARACTER_SERVICE_FULL_RESET     = 1,    // D605/D606: MW_AT_LOGIN_FULL_RESET (MWCharEnum.h)
    MW_CHARACTER_SERVICE_RACE_CHANGE    = 2,    // Piece 2: MW_AT_LOGIN_RACE_CHANGE; 0x70/7 while the server doesn't offer it (IsMWRaceChangeOffered)
    MW_CHARACTER_SERVICE_SET_UP_WORLD   = 3     // T1362: a world skipped at creation; no at_login flag
};

// The answer's mwReason (PLAN-1827-1 section 3; SHARED's 0x573 row).  0 with result 0, and with a stock result code
enum MWCharacterServiceReason : uint8
{
    MW_CHARACTER_SERVICE_REASON_NONE            = 0,
    MW_CHARACTER_SERVICE_REASON_NOT_FLAGGED     = 1,    // The type's at_login flag is not set, or (type 2) a Full reset is pending: it goes first
    MW_CHARACTER_SERVICE_REASON_BUSY            = 2,    // The character is online (a connected player or an offline session holds it), the session is
                                                        // in the world or logging in, or one of its requests is already in flight
    MW_CHARACTER_SERVICE_REASON_MALFORMED       = 3,    // The packet or the create block, a world-0 class missing or not a WoW class, or a set-up world
                                                        // left out of section 4 (Q12: a Full reset never un-sets-up a world); type 2: a locked field
                                                        // that is not as stored
    MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED    = 4,    // CheckMWCreateBlock refused (a class closed or not offered), the WoW class has no start for
                                                        // the race, or a Death Knight pick without a held Death Knight record (Q8); type 2: a class
                                                        // the character does not hold
    MW_CHARACTER_SERVICE_REASON_MODULE          = 5,    // PlayerScript::CanMWCharacterService returned false
    MW_CHARACTER_SERVICE_REASON_NOT_YOURS       = 6,    // Not one of the account's characters: the session is kicked, as stock (no answer is sent)
    MW_CHARACTER_SERVICE_REASON_NOT_SUPPORTED   = 7,    // A version, op or type this server does not take yet
    MW_CHARACTER_SERVICE_REASON_DB_FAILURE      = 8,    // The read found no character, or the transaction did not commit: nothing changed
    MW_CHARACTER_SERVICE_REASON_STATE_UNAVAILABLE = 9,  // MW-DEV 18.27b (op 1 only): a set-up world's state section (GetMWStateSectionForWorld) could
                                                        // not be built, so no client can write defaults over its stored values
    MW_CHARACTER_SERVICE_REASON_AUCTION         = 10,   // T1312: a faction change with a running auction or a bid
    // T1362, type 3 only
    MW_CHARACTER_SERVICE_REASON_ALREADY_SET_UP  = 11,   // The world is set up already
    MW_CHARACTER_SERVICE_REASON_SERVICE_WAITS   = 12,   // A Full reset or a Race change is pending: it goes first
    MW_CHARACTER_SERVICE_REASON_NO_ROLES        = 13,   // No stored roles or alignment: the character enters the world once first
    MW_CHARACTER_SERVICE_REASON_ROLLOVER        = 14    // T1514, op 1: a new release is taking over and the old one may still hold this account
};

// MW-DEV 18.27 piece 2: whether this server offers the Race change (MW.RaceChange.Enable, read at each use, so a config reload is enough).  Off: the
// list and op 0 say nothing of a waiting one, type 2 is refused with 0x70/7 and .character racechange sets no flag.  Any thread
bool IsMWRaceChangeOffered();

// T1548: whether players may mark their own character for a Full reset (.fullreset; MW.SelfFullReset.Enable, 0 unless set, read at each use).  For
// test realms only.  Any thread
bool IsMWSelfFullResetOffered();

// T1548: what stops a character from changing its WoW race, one rule for the service's race path and for .fullreset confirm, which can't know yet which
// race will be picked and asks as if it were one of the other faction.  In the stock callback's order: guild, arena team captain and auctions for a
// race of the other faction, the money for any other race.  World thread
enum class MWRaceChangeBlock : uint8
{
    None,
    Guild,
    ArenaCaptain,
    Auction,
    Money
};
MWRaceChangeBlock GetMWRaceChangeBlock(ObjectGuid guid, uint32 money, bool factionChange);

// T1410: whether the stock customize and race change requests are answered (MW.StockCharacterChange.Enable, 0 unless set).  CharacterHandler.cpp
bool IsMWStockCharacterChangeOffered();

// MW-DEV 18.27 1D (BUILD-PLAN-1D, Lane Core APPROVED): op 0's one async read, as MWEnumQueryHolder: the core's statements, then the modules'
// (PlayerScript::OnMWCharacterServiceStateQuery adds them with AddModuleQuery; OnMWCharacterServiceState reads them back with GetModuleResult by
// the same world and tag and appends its state section)
class AC_GAME_API MWCharacterServiceStateHolder : public CharacterDatabaseQueryHolder
{
public:
    enum CoreQuery : uint8
    {
        QUERY_INFO = 0,             // CHAR_SEL_MW_SERVICE_INFO: at_login, race, gender, class, money, knownTitles, map
        QUERY_CHARACTER,            // CHAR_SEL_MW_CHARACTER: role, alignment, primary_world, primary_key, secondary_world, secondary_key, ..., secondary_role
        QUERY_IDENTITY,             // CHAR_SEL_MW_CHARACTER_IDENTITIES: world, gender, flags
        QUERY_CLASS,                // CHAR_SEL_MW_CHARACTER_CLASSES: world, class_key, class_id, level, ... (ordered by world, class_key)
        QUERY_PICKS,                // CHAR_SEL_MW_SERVICE_PICKS: world, class_id, slot, role, role2, alignment, made_at
        QUERY_WORLD_SET,            // CHAR_SEL_MW_CHARACTER_WORLD_SETS: world (a setup key), plane, primary_world, primary_key, secondary_world, secondary_key
        MAX_CORE_QUERY
    };

    explicit MWCharacterServiceStateHolder(ObjectGuid guid) : _guid(guid) { }
    ObjectGuid GetGuid() const { return _guid; }
    bool Initialize();

    // A module's statement, keyed by its own world and a tag of its choosing (one statement per key).  The holder takes the statement WHATEVER
    // the result: on false (a second statement for a key, logged) it is already deleted.  Never touch stmt after the call.  A null
    // one (the module's own statement isn't ready: IsMWModuleStatementReady, CORE-MODSTMT) is false and no line.  Only from
    // OnMWCharacterServiceStateQuery
    bool AddModuleQuery(uint8 world, uint8 tag, CharacterDatabasePreparedStatement* stmt);
    // Null for a key never added and for a query with no rows
    PreparedQueryResult GetModuleResult(uint8 world, uint8 tag) const;

private:
    ObjectGuid _guid;
    std::size_t _size = 0;
    std::map<uint16, std::size_t> _moduleQueries;   // (world << 8 | tag) -> index
};

// MW-DEV 18.27 1D: one module section of op 0's answer, TLV on the wire (u8 id, u16 len, bytes).  2 and 3 are the create block's own; module
// state sections are 16-63, registered in SHARED.  The core drops a duplicate id, an id outside 2-63, and any section that would take the
// sections past MW_CHARACTER_SERVICE_STATE_MODULE_MAX bytes (headers included), one WARN each.  MW-DEV 18.27b: op 1 builds the same sections for
// its guard (CollectMWStateSections), so op 0 and op 1 keep and drop alike
struct MWStateSection
{
    uint8 id = 0;
    std::vector<uint8> bytes;
};

// MW-DEV 18.27 old profiles (PLAN-1827-OLD part B): a world's classes read from rows older than the class system, for op 0's answer only (a character from
// before it that has not logged in since: its first login makes the real records).  PlayerScript::OnMWCharacterServiceOldClasses fills them; the core uses
// one only for a world with no class record, and writes nothing
struct MWOldWorldClasses
{
    struct Held { uint16 classId; uint8 level; };
    uint8 world = 0;
    uint8 pickSlot = 0;             // MW_CREATE_SLOT_* of the class played now; 0: none, or more than one it could be (the page asks)
    uint16 pickClassId = 0;
    std::vector<Held> held;
};

// MW-DEV 18.27b (Lane Core and the Integrator, 2026-12-21: 2048 final): the sum of every registered section's worst case, headers included,
// stays at most this (SHARED; 2026-12-21: 16 + 17 + 18 = 17 + 7 + 832 = 856).  The client's constant (piece G) moves with it
constexpr uint32 MW_CHARACTER_SERVICE_STATE_MODULE_MAX = 2048;

// MW-DEV 18.27b (PLAN-1827b 2.1; Lane Core M-B1, replacing N4's fixed table): op 1's guard follows registrations.  A module that builds a world's
// state section registers (world, section id) once at startup, in the commit that ships the section (C4), and only while it is on: an
// unregistered world is never guarded, so the pieces land in any order and a module that is off blocks no reset (Q-B2's rule).  SHARED assigns
// the ids (16 Norrath / mod-everquest, 17 Midgard / mod-rowow, 18 Primal Earth / mod-cityofheroes); the code only follows the registrations.
// RegisterMWStateSection refuses with one ERROR, the first registration kept (C1): an id outside 16-63, a world registered again with another
// id, an id already registered for another world, a call after the freeze.  The world thread at startup (a WorldScript's OnWorldDataLoaded or
// OnStartup); FreezeMWStateSections (Main.cpp, right after the modules' OnStartup) logs one INFO line with every registration and makes the
// registry read only, read without a lock afterwards.  C2: a module turned off by a .reload of its conf stays registered until the restart (the
// safe direction: its world is still guarded, and its off module sends no section, so such a reset is refused 9 rather than writing defaults)
void RegisterMWStateSection(uint8 world, uint8 sectionId, char const* owner);
void FreezeMWStateSections();
// The registered state section of a world (0: none, the world is not guarded)
uint8 GetMWStateSectionForWorld(uint8 world);

#endif
