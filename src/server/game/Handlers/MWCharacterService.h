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

#include "Define.h"
#include "SharedDefines.h"

// MW-DEV 18.27 1A (PLAN-1827-1 Rev 1 sections 3, 4.1 and 11; BUILD-PLAN-1A; E:\MW\SHARED.md: the 0x570-0x577 row): the character service at the
// character list.  MSG_MW_CHARACTER_SERVICE (0x573), one number both ways as 0x570 (STATUS_AUTHED, the world thread), little endian:
//   client -> server: u8 version 1, u8 op, u64 guid
//     op 0 (the state request): nothing more.  Refused with 0x70/7 until 1D
//     op 1 (apply): u8 type (1 Full reset; 2 reserved for the Race change, piece 2), then the WoW part as CMSG_CHAR_CREATE minus the name, the
//       class and the outfit, in create's order: u8 race, u8 gender, u8 skin, u8 face, u8 hairStyle, u8 hairColor, u8 facialHair; then the create
//       block (MWCreateBlock.h; REQUIRED for type 1: there is no class byte, section 5's world 0 class is the WoW class); then the module bytes
//       (the rest, at most 64, as at create: mod-everquest's 9)
//   server -> client: u8 version 1, u8 op, u64 guid, u8 result, u8 mwReason
//     result: 0 RESPONSE_SUCCESS, MW_CHAR_CHANGE_REFUSED (0x70) for an MW rule (mwReason below).  op 1: nothing more; on success the server then
//     sends the character list again.  op 0's success fields are 1D's
// 1A applies a Full reset whose WoW race is the stored one: the look and the gender, each section-4 world's identity (gender, set up), the
// picks as mw_character_service_pick rows (landed by the class switch at the next login, 1C), and at_login loses MW_AT_LOGIN_FULL_RESET and gains
// AT_LOGIN_CHECK_ACHIEVS | AT_LOGIN_RESURRECT.  MW-DEV 18.27 1B (BUILD-PLAN-1B): a changed WoW race passes the stock race and faction checks (a stock
// code with mwReason 0; MW kept mails don't count as mail) and the seated classes' rule (0x70/4: each must have a start for the new race; made
// permanent by 1C), then writes the race and runs the stock conversion (WorldSession::_AppendRaceFactionChange) in the same transaction; characters.class keeps
// its value.  Every refusal writes one INFO line on server.mwclass
// "character service: account A character G refused: <reason text> (0x70/N)"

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
    MW_CHARACTER_SERVICE_OP_STATE       = 0,    // 1D: the state answer (refused with 0x70/7 in 1A)
    MW_CHARACTER_SERVICE_OP_APPLY       = 1
};

enum MWCharacterServiceType : uint8
{
    MW_CHARACTER_SERVICE_FULL_RESET     = 1,    // D605/D606: MW_AT_LOGIN_FULL_RESET (MWCharEnum.h)
    MW_CHARACTER_SERVICE_RACE_CHANGE    = 2     // Reserved: piece 2, on the same wire (refused with 0x70/7 until then)
};

// The answer's mwReason (PLAN-1827-1 section 3; SHARED's 0x573 row).  0 with result 0, and with a stock result code
enum MWCharacterServiceReason : uint8
{
    MW_CHARACTER_SERVICE_REASON_NONE            = 0,
    MW_CHARACTER_SERVICE_REASON_NOT_FLAGGED     = 1,    // The character has no MW_AT_LOGIN_FULL_RESET
    MW_CHARACTER_SERVICE_REASON_BUSY            = 2,    // The character is online (a connected player or an offline session holds it), the session is
                                                        // in the world or logging in, or one of its requests is already in flight
    MW_CHARACTER_SERVICE_REASON_MALFORMED       = 3,    // The packet or the create block, a world-0 class missing or not a WoW class, or a set-up world
                                                        // left out of section 4 (Q12: a Full reset never un-sets-up a world)
    MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED    = 4,    // CheckMWCreateBlock refused (a class closed or not offered), the WoW class has no start for
                                                        // the race, or a Death Knight pick without a held Death Knight record (Q8)
    MW_CHARACTER_SERVICE_REASON_MODULE          = 5,    // PlayerScript::CanMWCharacterService returned false
    MW_CHARACTER_SERVICE_REASON_NOT_YOURS       = 6,    // Not one of the account's characters: the session is kicked, as stock (no answer is sent)
    MW_CHARACTER_SERVICE_REASON_NOT_SUPPORTED   = 7,    // A version, op or type this server does not take yet
    MW_CHARACTER_SERVICE_REASON_DB_FAILURE      = 8     // The read found no character, or the transaction did not commit: nothing changed
};

#endif
