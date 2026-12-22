/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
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

#ifndef _MW_CREATE_BLOCK_H
#define _MW_CREATE_BLOCK_H

// MergedWorlds research 18 chunk 18.4a: the core create block of CMSG_CHAR_CREATE (MWDevNotes research\18-4-PLAN-Rev1.md section A; E:\MW\SHARED.md,
// the "Character create block" row).  Little endian, after the ten stock fields and before any module bytes:
//   uint8 marker 0x4D, uint8 version 1, uint16 length (4 to 2048: the bytes of the sections that follow),
//   then sections until length is used: uint8 id, uint16 sectionLength, sectionLength bytes.
// Sections (version 1; a section grows only by appending, a reader ignores a known section's tail and skips an unknown id by its length):
//   1 core: uint8 role, uint8 secondaryRole, uint8 alignment, uint8 flags                                   (required when the block is present)
//   2 mod-rowow: uint8 hairStyle, uint8 hairColor                                                          (only with world 1 set up)
//   3 mod-cityofheroes: uint8 origin, uint8 side, uint16 costumeLength, costume bytes                     (only with world 2 set up)
//   4 core: uint8 count, count x { uint8 world, uint8 gender, uint8 flags }: one entry per SET-UP world (presence = set up; flags: none in v1)
//   5 core: uint8 count, count x { uint8 world, uint16 classId, uint8 slot }: slot 1 Primary, 2 Secondary, 3 the world's held Primary
// Ids 6-15 are the core's, 16-63 modules' (each by a SHARED row), 64-255 reserved.

#include "Define.h"
#include <map>
#include <string>
#include <vector>

class ByteBuffer;

#define MW_CREATE_BLOCK_MARKER          0x4D
#define MW_CREATE_BLOCK_VERSION         1
#define MW_CREATE_BLOCK_MAX_LENGTH      2048
#define MW_CREATE_MAX_WORLDS            16      // MAX_MW_WORLDS, MW_IDENTITY_WORLDS

enum MWCreateSection : uint8
{
    MW_CREATE_SECTION_MATRIX            = 1,
    MW_CREATE_SECTION_RAGNAROK          = 2,
    MW_CREATE_SECTION_CITY_OF_HEROES    = 3,
    MW_CREATE_SECTION_IDENTITIES        = 4,
    MW_CREATE_SECTION_CLASSES           = 5
};

enum MWCreateSlot : uint8
{
    MW_CREATE_SLOT_PRIMARY              = 1,
    MW_CREATE_SLOT_SECONDARY            = 2,
    MW_CREATE_SLOT_HELD                 = 3     // The world's held Primary (worlds 1 and 2), seated by the border on arrival
};

// MW-DEV T1316: SMSG_MW_CREATE_NOTICE (the wire is at WorldSession::SendMWClosedClasses)
#define MW_CREATE_NOTICE_VERSION            1
#define MW_CREATE_NOTICE_CLOSED_CLASSES     1
#define MW_CREATE_NOTICE_REFUSED            2
#define MW_CREATE_NOTICE_REASON_MAX_BYTES   127
#define MW_CREATE_NOTICE_TEXT_MAX_BYTES     255

// The 0x54A class list's trailing uint32 serverFeatures (18.4 plan A.4; the first of 18.4a / 18.15a to merge adds the field, the others OR a bit)
enum MWServerFeatures : uint32
{
    MW_SERVER_FEATURE_CREATE_BLOCK      = 0x00000001,   // 18.4: this server reads the create block v1
    MW_SERVER_FEATURE_FRAMED_ENUM       = 0x00000002,   // 18.15
    MW_SERVER_FEATURE_LOGIN_IDENTITY    = 0x00000004,   // 18.19
    MW_SERVER_FEATURE_REQUEST_LEVELS    = 0x00000008,   // Round 32 (Lane UI, Integrator option A): each world entry's flags carry its player request
                                                        // level (MW_CLASS_LIST_WORLD_REQUEST_LEVEL_MASK); without this bit a client reads no level
    MW_SERVER_FEATURE_PLAY_SET          = 0x00000010,   // MW-DEV 18.30c: this server reads the play set block in CMSG_CHAR_ENUM's tail (MWCharEnum.h), and
                                                        // each world entry's flags carry MW_CLASS_LIST_WORLD_PLAYED for the session
    MW_SERVER_FEATURE_SPELL_POWER_PCT   = 0x00000020    // T1320: MW.SpellPower.Percent is on: spell power is a percentage by level (Unit::GetSpellPowerPercent)
};

struct MWCreateIdentity
{
    uint8 world = 0;
    uint8 gender = 0;
    uint8 flags = 0;
};

struct MWCreateClass
{
    uint8 world = 0;
    uint16 classId = 0;
    uint8 slot = 0;                     // MWCreateSlot
};

struct MWCreateBlock
{
    bool present = false;
    uint8 role = 0;                     // Section 1
    uint8 secondaryRole = 0;
    uint8 alignment = 0;
    std::vector<MWCreateIdentity> identities;                   // Section 4, as sent (the core drops a not-offered world's entry at validation)
    std::vector<MWCreateClass> classes;                         // Section 5, as sent (likewise)
    std::map<uint8, std::vector<uint8>> sections;               // Every section's raw bytes, by id (known ones included)

    MWCreateIdentity const* GetIdentity(uint8 world) const;     // nullptr: the world is not set up
    MWCreateClass const* GetClass(uint8 world) const;           // nullptr: no class of the world
    std::vector<uint8> const* GetSection(uint8 id) const;       // nullptr: not sent
    MWCreateClass const* GetSlotClass(uint8 slot) const;        // The class sent for a slot (Primary, Secondary), nullptr: none

    // Reads the block at the packet's read position when its next byte is the marker; leaves the position untouched (and present false) when
    // it is not.  False: a malformed block (refusal: the reason in error, no game words that trip the error gate); the read position is then
    // past the block, or at the packet's end
    bool Read(ByteBuffer& packet, std::string& error);
    // The world-independent shape: each world at most once in sections 4 and 5, slots legal per world, the counts; false with the reason
    bool CheckShape(std::string& error) const;
};

// MW-DEV 18.27 1A (BUILD-PLAN-1A row 5, Lane Core review (1)): the core's rules for sections 1, 4 and 5 against the class registry (CharacterHandler.cpp,
// research 18 chunk 18.4a's body unchanged), shared by the creation and the character service's Full reset (D514: "the same section checks as
// Create").  Drops a not-offered class with its world's section 4 entry (never the Primary); false: refused, error says which rule.  The world thread
// needsNorrath (18.27 piece 2): an offered Norrath must be set up; false for the Race change, which sets up no world, so a character that never had
// Norrath set up (made or reset while EverQuest was off) goes without it
bool CheckMWCreateBlock(MWCreateBlock& block, uint8 race, uint8 packetGender, std::string& error, bool needsNorrath = true);

// MW-DEV 18.27 1A: the module bytes after the create block (the rest of the packet, at most 64; more, or none: nothing is taken and the packet is
// finished), as create reads them (CharacterHandler.cpp), so the character service hands modules the same CharacterCreateInfo::ModData
void ReadModDataFromPacket(ByteBuffer& recvData, std::vector<uint8>& modDataOut);

#endif
