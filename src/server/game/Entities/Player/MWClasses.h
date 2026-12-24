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

#ifndef _MW_CLASSES_H
#define _MW_CLASSES_H

#include "Define.h"
#include "ObjectGuid.h"         // chunk W2a: ObjectGuid::LowType in the W2.6/W2.7 seams
#include <map>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Creature;
class Item;
class Player;
class SpellInfo;
class Unit;
class WorldLocation;
class WorldPacket;
struct ItemTemplate;
enum InventoryResult : uint8;           // Item.h (R8a-2: MWClassWorldHandler::GetEquipRefusalResult)

// MW-DEV R8a-2 (W2, T809): which test refused an equip, for MWClassWorldHandler::GetEquipRefusalResult
enum MWEquipRefusalSource : uint8
{
    MW_EQUIP_REFUSED_CLASS_RULE     = 0,    // the world's ClassMayWearItem said no (Player::CanClassWearItem)
    MW_EQUIP_REFUSED_EQUIP_HOOK     = 1,    // OnPlayerCanEquipItem said no (Player::CanEquipItem, Player::_CanPutClassItemIn)
    MW_EQUIP_REFUSED_UNEQUIP_HOOK   = 2,    // OnPlayerCanUnequipItem said no (Player::CanUnequipItem)
    MW_EQUIP_REFUSED_COVERED        = 3,    // MW-DEV R8a-6 (W7): the stock slot's group is covered by another worn item (Player::CanEquipItem)
};

// MergedWorlds class system (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md sections 3 and 4).  Every character has a Primary
// class (required), a Secondary class (optional) and a Bonus class (derived from the two by rules the owning modules register), each a class of
// any world, plus a Role and an Alignment.  A class is (world, class id) in the map-world numbering of MWWorlds.h; its record on a character is
// keyed (world, class key), the key being the class id for WoW and EverQuest classes.
//
// This header holds the static registry (MWClassMgr: the world DB's mw_world and mw_class, and the bonus rules) and the per-character set the
// Player owns (MWClassSet).  Stage 2a: the set is loaded, kept in step with mod-everquest's secondary class, saved and sent to the client
// (SMSG_MW_CLASS_SET); nothing decides gameplay from it yet.  Stage 3a-1 adds class ownership (which class a spell or skill belongs to, through
// world handlers, and what is character-wide), measured by GM .mwclass coverage.  Stage 3a-2: the record is the truth for the Secondary, and
// the class switch engine (PlayerClassSwitch.cpp) parks and loads a class's and a class combination's rows by that ownership.  Stage 3a-3: the
// engine brings a class's pre-rewrite profile over the first time it activates the class (MWClassWorldHandler::PrepareClassImport).  Stage 3b-1:
// each class has its own level (mw_character_class.level / xp): the Primary's is the character's, a Secondary's is raised only by
// Player::GiveClassXP, and a Secondary plays at min(its own level, the Primary's); the death-held talent level is on the Primary's record.
// Stage 2b (DESIGN.md section 9, D39 to D43): a character has two roles, a primary and a secondary (always different), and one alignment, and a
// class is open to it by its gender, its alignment and either role (MWClassMgr::IsClassOpenTo, from mw_class's masks, the class matrix).  The
// class switch engine asks it only for a character whose two roles and alignment are all set (Player::HasClassMatrixAttributes).
// Stage 2c (D44, D47): a change of roles or alignment (Player::ChangeClassMatrixAttributes) that closes an active class goes through with class
// switches of the system's own (a closed Secondary dropped, a closed Primary to its fallback); a class the character holds a record of that is
// not open is DORMANT (Player::IsClassRecordDormant): derived from the matrix, never stored, every row of it left as it is, except its equipment
// set, which is mailed to the character once the change is final (stage 8 chunk 8.6, Player::MailClassEquipment).

#define MW_CLASS_WORLD_NONE         0xFF    // A slot that holds no class (and mw_character.secondary_world of none)
// Stage 6 chunk 6.5b (D222): the Secondary key of a mw_character_combo_aura row kept with the PRIMARY ALONE (the penalties of MW.ClassSwitch.PrimaryKeptAuras),
// with s_world MW_CLASS_WORLD_NONE.  No pair has it: a pair with no Secondary always has the key 0 (the engine binds 0 when the Secondary is unset), and no
// class is of world 255 (MWClassId::IsSet), so a real Secondary never has s_world 255
#define MW_COMBO_PRIMARY_ALONE_KEY  0xFFFFFFFFu
#define MW_CLASS_SET_PACKET_VERSION 3       // SMSG_MW_CLASS_SET's first byte (2: the secondary role after the slots, stage 2b; 3: the free talent points of each slot after it, stage 5 chunk 5.3)
#define MW_TALENT_RESET_ALL_CLASSES 0xFF    // Player::resetTalents: everything changeable of the active spec (stage 5 chunk 5.3, D54; stage 6 chunk 6.4a, D114: the Primary's own build and the WoW Secondary's Secondary version, never its Primary version)
#define MW_CLASS_NAME_MAX_BYTES     127     // The client drops a class set packet with a longer name
#define MW_CLASS_SPELLS_PACKET_VERSION 1    // SMSG_MW_CLASS_SPELLS' first byte (stage 6 chunk 6.2; Player::BuildClassSpellsPacket has the layout)
// MW-DEV 75a (PLAN-75a Rev 1 MF1, MF3): SMSG_MW_SPELL_OWNERS (0x560).  v1 is frozen: a later version only appends fields to each entry (entrySize grows)
// or blocks after the entries.  Past the cap the list sorted by spellId is cut (one LOG_ERROR per player per session; Player::SendSpellOwners)
// MW-DEV 75e: the first block after the entries, always there: the seated classes' abilities that can't be used here (MWSeatedElsewhereEntry), which the
// spell book shows dimmed.  The version stays 1: a client that knows the block reads it when bytes are left after the entries (none from an older
// server: no block), and an older client leaves them unread.  A later block goes after this one.  An ability with an entry is never in it
#define MW_SPELL_OWNERS_PACKET_VERSION 1    // SMSG_MW_SPELL_OWNERS' first byte (Player::SerializeSpellOwners has the layout)
#define MW_SPELL_OWNERS_ENTRY_SIZE  9       // u32 spellId, u8 ownerMask, u8 world, u16 charWide, u8 travel (75b-TRAVEL; 8 bytes before it)
#define MW_SPELL_OWNERS_MAX_ENTRIES 4096    // 4 + 9 x 4096 = 36,868 bytes at most
#define MW_SPELL_OWNERS_ELSEWHERE_SIZE 7    // 75e's block, each: u32 spellId, u8 slot (0 to 2), u8 world, u8 reason (1 another world, 2 not the class in use)
#define MW_SPELL_OWNERS_MAX_ELSEWHERE 512   // 3 + 7 x 512 = 3,587 bytes at most
#define MW_STOCK_POWER_COUNT        7       // MAX_STOCK_POWERS (SharedDefines.h; checked in PlayerClassSet.cpp): the power1..7 columns' powers
// Stage 8 (equipment per class): the number of equipment groups (Player.h has the groups: 0-18 the stock slots, 19 Face, 20 Arms; MW-DEV R8a-5
// (W6, T824): 21 Ammunition; MW-DEV T1174-C: 22 Instrument).  Defined here because MWClassSet::equipChoice is sized by it; every group mask
// is a uint32
#define MW_EQUIP_GROUP_COUNT        23
static_assert(MW_EQUIP_GROUP_COUNT <= 32, "an equipment group mask is a uint32");

enum MWClassSlot : uint8
{
    MW_CLASS_SLOT_PRIMARY       = 0,
    MW_CLASS_SLOT_SECONDARY     = 1,
    MW_CLASS_SLOT_BONUS         = 2,
    MAX_MW_CLASS_SLOTS          = 3
};

// SMSG_MW_CLASS_SET per-slot uint32 flags (E:\MW\SHARED.md section 3).  Round 35 (D23): bit 0 marks a lent slot (Player::IsClassLent; only the
// Secondary can be lent).  Bits 1-31 are reserved and written 0.  No packet version bump: every client so far reads the flags and never tests them
#define MW_CLASS_SLOT_FLAG_LENT     0x00000001u

enum MWClassRole : uint8
{
    MW_ROLE_UNSET               = 0,
    MW_ROLE_HEAVY               = 1,
    MW_ROLE_LIGHT               = 2,
    MW_ROLE_CASTER              = 3,
    MW_ROLE_SUPPORT             = 4,
    MAX_MW_ROLES                = 5
};

enum MWClassAlignment : uint8
{
    MW_ALIGNMENT_UNSET          = 0,
    MW_ALIGNMENT_GOOD           = 1,
    MW_ALIGNMENT_NEUTRAL        = 2,
    MW_ALIGNMENT_EVIL           = 3,
    MAX_MW_ALIGNMENTS           = 4
};

// Why a class is not open to a character (MWClassMgr::GetClassClosedReasons; stage 2b, D41).  0: open
enum MWClassClosedReason : uint32
{
    MW_CLASS_CLOSED_GENDER      = 0x01,     // mw_class.gender_mask has no bit for the character's gender (1 << gender: 1 male, 2 female)
    MW_CLASS_CLOSED_ALIGNMENT   = 0x02,     // alignment_mask has no bit for its alignment (1 << alignment)
    MW_CLASS_CLOSED_ROLE        = 0x04,     // role_mask has the bit of neither of its two roles (1 << role)
    MW_CLASS_CLOSED_UNKNOWN     = 0x08      // Not a class of the registry
};

// mw_class.flags (stage 10 chunk 10.1)
enum MWClassFlags : uint32
{
    // The class is in the registry but is never listed to a player nor taken into a slot (MWClassMgr::IsClassOffered): City of Heroes' Sentinel,
    // which has no archetype data, so its world's module could not play it
    MW_CLASS_FLAG_NOT_OFFERED                   = 0x00000001
};

// mw_character.flags
enum MWCharacterFlags : uint32
{
    MW_CHARACTER_FLAG_BOOTSTRAPPED_FROM_LEGACY  = 0x00000001,   // The row was made at a login from the character's pre-rewrite classes
    // The import mark of having no Secondary, which has no mw_character_class row to hold one (stage 3a-3, TODO T32): set by the class switch
    // engine when a switch leaves no Secondary (its truth is the live tables) or enters it (its pre-rewrite profile, if any, imported then).
    // Once set, no pre-rewrite "no Secondary" profile is ever imported
    MW_CHARACTER_FLAG_NO_SECONDARY_MARKED       = 0x00000002,
    // A world module's pre-rewrite talent hold level (mod-everquest's death-held talent level) was brought onto the Primary's record
    // (mw_character_class.talent_hold_level) at the character's first login with stage 3b-1.  Set once, whether or not there was one to bring,
    // so it is never brought again (Player::AddClassSetFlags)
    MW_CHARACTER_FLAG_TALENT_HOLD_CARRIED       = 0x00000004,
    // Stage 6 chunk 6.2 (research 11 section 3.7): the character's gated spells were taken into the learned record (mw_character_learned_spell) at
    // its first login with chunk 6.2: its parked rows of gated spells moved into it, and its live rows of gated spells an active class has a level
    // row for.  Written in ONE transaction with those rows (Player::_TakeOverLearnedClassSpells), so a take-over that did not commit leaves the
    // character exactly as it was and is tried again at its next login
    MW_CHARACTER_FLAG_LEARNED_SPELLS_BUILT      = 0x00000008,
    // Stage 8 chunk 8.1 (MWDevNotes research 12 section 5.4, the changeover): the character's first login under equipment per class gave every
    // worn item an owner (its group's choice rows of the current pair were written), placed the worn items no active class may wear (the bags, the
    // mail when they are full) and emptied the inbox (mw_character_combo_inventory) into the class sets.  Written in ONE transaction with those
    // rows (Player::_LoadClassEquipment), so a changeover that did not commit leaves the character as it was and is tried again at its next login
    MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS       = 0x00000010,
    // MW-DEV A1b (astral; plan A1b item 3): the character may stand on an open astral plane (Player::HasAstralAccess; a GM's .mwastral access)
    MW_CHARACTER_FLAG_ASTRAL_ACCESS             = 0x00000020,
    // Research 18 chunk 18.4a: the set was made at creation from the core create block (Player::InitClassSetAtCreate): no legacy bootstrap ran; a
    // module skips its own first-login class start (mod-everquest's SetInitialEQClassesForPlayer, 18.5).  At the first login the core activates each
    // seated class of a world other than Azeroth (Player::ActivateClassesMadeAtCreate)
    MW_CHARACTER_FLAG_SET_AT_CREATE             = 0x00000040,
    // MW-DEV 66c (research 20 D803; 66e design Rev 2 section 2.1, Q-L2; reserved in E:\MW\SHARED.md by T717): the first-login appearance pass ran:
    // the bound items the character owned and its rewarded quests' rewards were learned.  Written in ONE transaction with those learned rows
    // (Player::_RunFirstLoginAppearancePass); a pass the save block held back leaves it unset, so the next login runs the pass again
    MW_CHARACTER_FLAG_APPEARANCES_BUILT         = 0x00000080
};

// mw_character_class.flags (DESIGN.md appendix B.0's import marks).  The class switch engine (stage 3a-2) marks the Primary and the Secondary
// it switches away from native the first time it touches a character, and a class it activates for the first time native too; one it
// activates with a pre-rewrite profile to bring over is imported (stage 3a-3) and marked imported instead
enum MWCharacterClassFlags : uint32
{
    MW_CHARACTER_CLASS_FLAG_NATIVE              = 0x00000001,   // The class's truth is the live tables: its legacy rows are never imported
    // The class's legacy profile was imported once (its record took the profile's level and experience then; since stage 3b-1 every class
    // keeps its own, so the flag no longer changes what the save writes)
    MW_CHARACTER_CLASS_FLAG_IMPORTED            = 0x00000002,
    // Lane Core classset31 step C (D9 = A, Nathan / Integrator 2026-12-15): the class was picked on the creation screen as its world's held Primary
    // (MW_CREATE_SLOT_HELD: worlds 1 and 2).  Set by Player::InitClassSetAtCreate on the held record (written by the first save's progress
    // statement, flags OR'ed); never cleared (every flags writer ORs).  Read by the border's step (c) (Player::_FindFirstAllowedPrimary): the
    // picked class is the world's first Primary when it can be seated there, before the list's order.  Not an import mark (not in MARKED)
    MW_CHARACTER_CLASS_FLAG_CREATE_PICK         = 0x00000004
};
#define MW_CHARACTER_CLASS_FLAGS_MARKED (MW_CHARACTER_CLASS_FLAG_NATIVE | MW_CHARACTER_CLASS_FLAG_IMPORTED)

// Why a spell or a skill line is character-wide, that is never parked with a class (MWClassMgr::GetCharacterWideSpellReasons).  A spell gets
// a skill line's reasons from its SkillLineAbility rows; from a spell effect that teaches the skill (SPELL_EFFECT_SKILL, SKILL_STEP) it gets
// them too, except RACIAL, which comes only from SkillLineAbility (the pre-rewrite rule).  MOUNT and COMPANION on a spell come only from what
// the spell does (the pre-rewrite rule); on a skill line they are the Mounts and Companions lines, which pass them to no spell
enum MWCharacterWideReason : uint32
{
    MW_CHARACTER_WIDE_RACIAL            = 0x00000001,   // A racial skill line (the ten SKILL_*RACIAL* lines)
    MW_CHARACTER_WIDE_PROFESSION        = 0x00000002,   // A profession or riding (IsProfessionOrRidingSkill)
    MW_CHARACTER_WIDE_MODULE_SKILL      = 0x00000004,   // A skill line a module registered (RegisterCharacterWideSkill)
    MW_CHARACTER_WIDE_MODULE_SPELL      = 0x00000008,   // A spell a module registered (RegisterCharacterWideSpell)
    MW_CHARACTER_WIDE_MOUNT             = 0x00000010,   // A spell with a mounted aura; the Mounts skill line
    MW_CHARACTER_WIDE_COMPANION         = 0x00000020,   // A spell that summons a companion (minipet); the Companions skill line
    MW_CHARACTER_WIDE_LANGUAGE          = 0x00000040,   // A language skill line (SKILL_CATEGORY_LANGUAGES)
    MW_CHARACTER_WIDE_WEAPON            = 0x00000080,   // Not given since stage 3a-2 (DESIGN.md B.0 ruling 1: weapon lines belong to the classes that grant them)
    MW_CHARACTER_WIDE_ARMOR             = 0x00000100,   // Not given since stage 3a-2 (ruling 1: armor lines belong to the classes that grant them)
    MW_CHARACTER_WIDE_GENERIC           = 0x00000200    // A generic skill line (SKILL_CATEGORY_GENERIC: auto attack, duel, opening, relic proficiencies)
};

// The reasons the pre-rewrite (mod-everquest legacy) secondary class switch kept a spell or skill on the character.  Its classifiers are thin
// wrappers that test only these, so the legacy switch parks exactly what it did before the move into the core.  Languages and the generic line
// were parked by it and are character-wide only for the new engine
#define MW_CHARACTER_WIDE_PRE_REWRITE_REASONS (MW_CHARACTER_WIDE_RACIAL | MW_CHARACTER_WIDE_PROFESSION | MW_CHARACTER_WIDE_MODULE_SKILL | \
    MW_CHARACTER_WIDE_MODULE_SPELL | MW_CHARACTER_WIDE_MOUNT | MW_CHARACTER_WIDE_COMPANION)

struct MWClassId
{
    uint8 world = MW_CLASS_WORLD_NONE;
    uint16 id = 0;

    MWClassId() = default;
    MWClassId(uint8 classWorld, uint16 classId) : world(classWorld), id(classId) { }

    bool IsSet() const { return world != MW_CLASS_WORLD_NONE; }
    uint32 Packed() const { return (uint32(world) << 16) | id; }
    bool operator==(MWClassId const& other) const { return world == other.world && id == other.id; }
    bool operator!=(MWClassId const& other) const { return !(*this == other); }
};

// One mw_class_stage row (stage 10 chunk 10.1, D45): a step of a class's line, the game's own id of it (a Ragnarok job id).  The core does not
// interpret it beyond reading it at startup and showing it; the class's world module enforces the line
struct MWClassStage
{
    uint8 Step = 0;                 // 0: where the class starts
    uint16 StageId = 0;
    uint16 StageIdFemale = 0;       // 0: the same as StageId (Ragnarok's Bard and Dancer, Clown and Gypsy differ by gender)
    std::string Name;
};

// One mw_class row
struct MWClassInfo
{
    uint8 World = 0;
    uint16 ClassId = 0;
    std::string Name;
    std::string Token;
    uint32 Flags = 0;
    uint8 GenderMask = 3;           // 1 male, 2 female
    uint32 RoleMask = 0xFFFFFFFF;   // The class matrix (stage 2b): bit N = role N (Heavy 1 = 2, Light 2 = 4, Caster 3 = 8, Support 4 = 16)
    uint8 AlignmentMask = 0xFF;     // Bit N = alignment N (Good 1 = 2, Neutral 2 = 4, Evil 3 = 8)
    uint32 PowerMask = 0;           // Bit = Powers index, 0..31 (MAX_POWERS; MergedWorlds power extension)
    uint8 MaxLevel = 0;             // 0: the world's
    uint8 StandinWowClass = 0;      // The class byte when this class is a Primary and not a WoW class
    uint8 StatWowClass = 0;         // Whose level stats it uses (stage 5b, D71: must equal StandinWowClass until TODO T3; the registry uses the stand-in for both)
    // Stage 5b (chunk 5b.1, research 10 sections 7.1 and 7.4 item 1): the class byte this class gives when it is the Primary, worked out once at load
    // (MWClassMgr::GetClassByte): a WoW class's own id; for a class of another world its stand-in when that is a playable WoW class with a
    // ChrClasses row, else 0 (the class cannot be a Primary)
    uint8 ClassByte = 0;
    // Stage 10 chunk 10.1: the class's line (mw_class_stage), by step; empty for a class of a world with no lines (WoW, EverQuest, City of Heroes)
    std::vector<MWClassStage> Stages;
    // Stage 10 chunk 10.7 (research 15a D379): mw_class.list_order, the class's place in its world's list (1 first; 0 after the others).  Read only by
    // the class list message (MWClassMgr::BuildClassListPacket); every other reader keeps the registry's own order (MWClassMgr::GetClassIds)
    uint16 ListOrder = 0;
};

// One mw_world row
struct MWWorldInfo
{
    uint8 World = 0;
    std::string Name;
    uint8 MaxLevel = 0;             // the highest level a class of this world reaches
    uint8 PlayMaxLevel = 0;         // the level the world clamp holds a higher Primary to on this world's maps; 0: it holds nobody
};

// Stage 10 chunk 10.7 (research 15b section 1, D387): one world and plane's class rule (mw_world_rule, or derived for a world with a mw_world row and
// no rule row: physical (own bit, own bit), astral (own bit, any)).  Bit W of a mask: a class of world W.  Read by the class list message only until
// chunk 10.11 makes the engine ask it (MWClassMgr::CanClassBeInSlotAt)
#define MW_WORLD_RULE_ANY_WORLD     0xFFFFFFFFu     // A Secondary mask that takes every world, a world added later included
struct MWWorldRule
{
    uint32 PrimaryWorldMask = 0;
    uint32 SecondaryWorldMask = 0;  // 0: no Secondary on this place
    bool Derived = false;           // No mw_world_rule row: the general rule
};

// Stage 10 chunk 10.7 (research 15 section 6.2 a, 15a section 9.1, 15b section 6.1): SMSG_MW_CLASS_LIST, the class registry as the client sees it
// (MWClassMgr::BuildClassListPacket has the layout).  Version 1 is the first that ships
#define MW_CLASS_LIST_PACKET_VERSION    1
// The character list's serverFeatures bits: MWServerFeatures in MWCreateBlock.h (merge round 16 kept the one enum)
#define MW_CLASS_LIST_PLACE_NONE        0xFF    // The place byte of a list sent with no character in the world (the character list)
#define MW_CLASS_SWITCH_REQUEST_COOLDOWN_MS 1000 // CMSG_MW_CLASS_SWITCH: one request handled per session in this time (review L1)
#define MW_CLASS_LIST_SHORT_STRING_MAX_BYTES 63 // A token, world or stage name in the list, without its terminator (the client's buffer is 64; longer drops the list)

// A class's flags in the class list message
enum MWClassListClassFlags : uint8
{
    MW_CLASS_LIST_CLASS_OFFERED             = 0x01,     // MWClassMgr::IsClassOffered: a player may be offered it
    MW_CLASS_LIST_CLASS_PRIMARY             = 0x02,     // It may be a Primary now, at creation included (the Primary gate, and a usable class byte)
    MW_CLASS_LIST_CLASS_GAME_FORM           = 0x04,     // Its world has a game form (MWClassMgr::GetGameFormHandler)
    MW_CLASS_LIST_CLASS_SECONDARY_LOCKED    = 0x08      // Reserved, never set; T211 dropped 2026-12-15 (Nathan D10).  Was: its world locks the Secondary slot behind an unlock
};

// A world's flags in the class list message
enum MWClassListWorldFlags : uint8
{
    MW_CLASS_LIST_WORLD_OFFERED             = 0x01,     // A class handler is registered: its classes can be offered
    MW_CLASS_LIST_WORLD_GAME_FORM           = 0x02,     // A game form handler is registered
    MW_CLASS_LIST_WORLD_SECONDARY_LOCKED    = 0x04,     // Reserved, never set; T211 dropped 2026-12-15 (Nathan D10).  Was: its classes may not be the Secondary until its unlock
    MW_CLASS_LIST_WORLD_REQUEST_LEVEL_MASK  = 0x18,     // Round 32: bits 3-4, the world's player request level (GetPlayerRequestLevel(world): 0 off, 1 a Secondary
                                                        // change, 2 a Primary or Secondary change); read only when serverFeatures has MW_SERVER_FEATURE_REQUEST_LEVELS
    MW_CLASS_LIST_WORLD_PLAYED              = 0x20      // MW-DEV 18.30c: this session plays the world (WorldSession::PlaysWorld); read only when serverFeatures has
                                                        // MW_SERVER_FEATURE_PLAY_SET.  0x40-0x80 free
};
static constexpr uint8 MW_CLASS_LIST_WORLD_REQUEST_LEVEL_SHIFT = 3;

// One Bonus rule, as the class list message carries it (MWClassMgr::GetBonusRules)
struct MWBonusRuleInfo
{
    uint8 PrimaryWorld = 0;
    uint16 PrimaryClass = 0;
    uint8 SecondaryWorld = 0;
    MWClassId Bonus;
};

// A class slot on a character (DESIGN.md 4.3 and 4.4; stage 3b-1).  realLevel is the class's own level: the Primary's is the character's
// own (kept through a game identity form, whose level is not the character's: Player::_GetClassSetLevel), a Secondary's is its record's,
// the Bonus has no record and takes the Primary's.  level is what the class plays at: the Primary's own level, held to the play max of the
// map's world while the world clamp is on (stage 3b-2, MWClassSet::worldClampLevel), min(own, the Primary's play level) for the Secondary, the
// Primary's play level for the Bonus.  Written only by Player::_RecomputeClassLevels
struct MWActiveClass
{
    MWClassId cls;
    uint32 key = 0;                     // The record's class key (mw_character_class.class_key); the class id for WoW and EverQuest
    uint8 realLevel = 0;
    uint8 level = 0;                    // Effective level, never above realLevel
    MWClassInfo const* info = nullptr;  // The registry's row, null for a class the registry does not know

    bool IsSet() const { return cls.IsSet(); }
};

// The class rows a character has in mw_character_class, as loaded and kept up by the saves and the class switch engine (.mwclass info, the
// world modules' class level lists, the levels sent in a game identity form)
struct MWClassRecordRow
{
    uint8 world = 0;
    uint32 key = 0;
    uint16 classId = 0;
    uint8 level = 0;                    // The class's own (real) level; never an effective one
    uint32 xp = 0;
    uint32 flags = 0;                   // MWCharacterClassFlags
    uint8 talentHoldLevel = 0;          // mw_character_class.talent_hold_level as loaded (the Primary's is held in MWClassSet::talentHoldLevel)
    // Stage 6 chunk 6.1 (W1: once a spell is unlocked for a class it stays unlocked for that class): mw_character_class.peak_level as loaded, the
    // highest own level the class has had (0: none recorded beyond level).  Read, never written, in chunk 6.1: chunk 6.2 keeps it.  A class's own
    // level for the gate is the highest of level, peakLevel and talentHoldLevel (Player::GetClassSpellGateLevel)
    uint8 peakLevel = 0;
    // Stage 10 chunk 10.3 (research 15 section 4.2): its world's module reported its level or experience (Player::SetClassProgress) and the row has not
    // been written by a save since.  The character's next save writes every such row, in a slot or not (Player::_SaveClassSet), in the save's own
    // transaction with the module's game character.  Never loaded (false at a login); the player's own thread
    bool progressMarked = false;
};

// What the class switch engine reads about one class of a character before it activates it (Player::QueryClassRecordState; a blocking read)
struct MWClassRecordState
{
    bool hasRecord = false;             // A mw_character_class row
    uint32 flags = 0;                   // Its MWCharacterClassFlags
    uint32 parkedRows = 0;              // Rows of it in the per-class tables (mw_character_class_spell, _skill, _talent, _glyphs, _queststatus*)
    uint32 comboRows = 0;               // Rows of a combination it is in (mw_character_combo_action, _aura, _inventory)

    // A class with no mark and no row in a new table has never been played under the class system (DESIGN.md B.0).  The switch imports one
    // that has pre-rewrite data to bring over (MWClassWorldHandler::PrepareClassImport); one that has none is new
    bool IsNew() const { return (flags & MW_CHARACTER_CLASS_FLAGS_MARKED) == 0 && parkedRows == 0 && comboRows == 0; }
    // MW-DEV 18.27 old profiles (PLAN-1827-OLD; Lane Core's condition 5): whether a pre-rewrite profile of it may still be brought over.  Not IsNew: parked
    // rows with no mark are only ever from a time as the Bonus (a class in the Primary or the Secondary slot is marked by the switch that seats it or the one
    // it leaves by, and the Bonus never is), and they are no reason to give its profile up: the two are joined.  Nor are rows of a combination it is in: only
    // the profile's action bars and auras give way to them (Player::QueryClassImport); its worn items always come over
    bool CanStillImport() const { return (flags & MW_CHARACTER_CLASS_FLAGS_MARKED) == 0; }
};

// A class's pre-rewrite (legacy) profile, as a world handler reads it for the class switch engine to bring over the first time the class is
// activated (MWClassWorldHandler::PrepareClassImport; DESIGN.md B.0 and B.4, stage 3a-3).  The handler fills it from its own tables, which it
// only reads; the engine checks it and writes it into the new tables in the switch's own transaction, before the restore that puts it live
struct MWClassImportSpell
{
    uint32 spell = 0;
    uint8 specMask = 0;
};

struct MWClassImportSkill
{
    uint16 skill = 0;
    uint16 value = 0;
    uint16 max = 0;
};

struct MWClassImportAction
{
    uint8 spec = 0;
    uint8 button = 0;
    uint32 action = 0;
    uint8 type = 0;
};

// An aura row as character_aura holds it (amount and base amount 0-11)
struct MWClassImportAura
{
    uint64 casterGuid = 0;
    uint64 itemGuid = 0;
    uint32 spell = 0;
    uint16 effectMask = 0;
    uint16 recalculateMask = 0;
    uint8 stackCount = 1;
    int32 amount[12] = { };
    int32 baseAmount[12] = { };
    int32 maxDuration = 0;
    int32 remainTime = 0;
    uint8 remainCharges = 0;
};

// A worn item row of the profile: where it was (only bag 0, an equipment slot or the light source slot, can be brought over) and the item
struct MWClassImportItem
{
    uint32 bag = 0;
    uint8 slot = 0;
    uint32 item = 0;                    // item_instance guid
};

struct MWClassImport
{
    std::string source;                 // What it is read from, for the log
    // MW-DEV 18.27 old profiles: the Primary the profile was made beside.  Its action bars, auras and worn items are the pair's (pairPrimary, the class), and go to
    // that pair's rows whatever the Primary is now; its level, spells and skills are the class's, under any Primary
    MWClassId pairPrimary;
    // There is no profile, only worn items stored for a class that was never played (the old Secondary Class Equipment window took them): the class is as new
    // as it was (its start, its native mark), and the items come over
    bool itemsOnly = false;
    bool pairHasRows = false;           // Set by the engine: the pair has rows already, so the profile's action bars and auras were left out
    bool hasLevel = false;              // The profile's real level and experience become the class record's (not for no Secondary)
    uint8 level = 0;
    uint32 xp = 0;
    std::vector<MWClassImportSpell> spells;     // Only those the class owns (MWClassMgr::ClassOwnsSpell): its parked spells
    std::vector<MWClassImportSkill> skills;     // Only those the class owns: its parked skills
    std::vector<MWClassImportAction> actions;   // The combination's action bars
    std::vector<MWClassImportAura> auras;       // The combination's auras
    std::vector<MWClassImportItem> items;       // The combination's worn items, before the engine's checks
};

// How a class switch ended (MWClassWorldHandler::OnClassSwitchEnded)
enum MWClassSwitchOutcome : uint8
{
    MW_CLASS_SWITCH_SWITCHED        = 0,    // It went through: the character has its new classes, and the client is about to be told
    MW_CLASS_SWITCH_NOT_COMMITTED   = 1,    // It did not reach the database after OnClassDeactivated ran: start again what that ended
    MW_CLASS_SWITCH_CALLED_OFF      = 2     // Refused, interrupted or called off before anything was ended: nothing to undo
};

// A class switch asked for and waiting on its cast (Player::BeginClassSwitch): the Primary and Secondary to have afterwards.  Stage 2c (D44,
// D47): a switch that a change of roles or alignment needs (Player::ChangeClassMatrixAttributes) is the system's (matrixChange): no cast, no
// cooldown, never replaced or called off by another pick, and no world module's legacy class list (the matrix is in force by definition).  It
// carries the new values.  The LAST switch the change needs lands them (landsMatrixValues): its transaction 2 writes them into mw_character with
// the classes, memory takes them after the commit, and its matrix test judges every class of the new Primary and Secondary by them
// (Player::HasClassMatrixAttributes / GetClassClosedReasons with the request).  The first of two (the Secondary dropped while the Primary closes
// too) lands nothing and says a Primary fallback follows: once it went through, the engine starts the second (Player::_ContinueClassMatrixChange)
// Stage 8 chunk 8.6 (the dormant mail): the items a class LEFT with in a switch of the change, as memory held them when that switch committed (its
// worn items by the owner transaction 2 parked them with, and its container's), one entry per class; Player::MailClassEquipment mails a closed
// class only when its rows hold every one of them
struct MWClassDroppedItems
{
    uint8 world = MW_CLASS_WORLD_NONE;
    uint32 key = 0;
    std::vector<uint32> items;          // item_instance guids
};

struct MWClassSwitchRequest
{
    MWClassId primary;
    uint32 primaryKey = 0;
    MWClassId secondary;                // Not set: no Secondary
    uint32 secondaryKey = 0;

    bool matrixChange = false;          // Stage 2c: the system's switch for a change of roles or alignment
    bool fromPlayer = false;            // MW-DEV 68a: the player's own request (CMSG_MW_CLASS_SWITCH, .mwclass request): its end is answered with 0x55A
    bool landsMatrixValues = false;     // It writes role, secondaryRole and alignment with its classes and is judged by them
    bool primaryFallbackFollows = false;    // The first of two: the Primary falls back in a second switch, which lands the values
    uint8 role = MW_ROLE_UNSET;         // The new values (a matrix change only)
    uint8 secondaryRole = MW_ROLE_UNSET;
    uint8 alignment = MW_ALIGNMENT_UNSET;
    // Stage 8 chunk 8.6, a matrix change only, carried from the first switch to the second (_ContinueClassMatrixChange): what each class left with
    // in the switches made so far (filled after each switch's commit)
    std::vector<MWClassDroppedItems> matrixDroppedItems;

    // Stage 10 chunk 10.10 (MWDevNotes research 15a section 2.3, D375): the Primary and the Secondary may BOTH change in this one switch (a swap, or a
    // new Primary with a new Secondary or none), carried out as one switch: one save, one transaction 2, one reload.  Unset, a request that changes the
    // Primary must keep the Secondary ("one change at a time"), as before.  Set by the player's request (CMSG_MW_CLASS_SWITCH at
    // MW.ClassSwitch.PlayerRequests 2) when it changes both, and by GM .mwclass set.  Both classes may bring a pre-rewrite profile (MW-DEV 18.27 old
    // profiles; before it a class with one waiting was refused beside a new Primary)
    bool bothSlots = false;
    // Stage 10 chunk 10.10 (research 15a sections 2.3 and 2.4): the system's own set change for the place the character stands on or travels to.
    // It implies bothSlots and has no cast.  A world handler's refusal "not on my own maps" lets it through (mod-rowow, mod-cityofheroes CanSwitch).
    // Stage 10 chunk 10.11: set only by the border (Player::_CrossBorder at the departure, Player::_UpdateBorderArrival's repair); GM .mwclass set no
    // longer sets it.  A border request brings pre-rewrite profiles over as any other (MW-DEV 18.27 old profiles); a class whose profile cannot be read is
    // passed over or left out (Player::_BuildBorderRequest).  Its transaction 2 writes the remembered set of the place left (leftWorld, leftPlane)
    bool border = false;
    // Stage 10 chunk 10.11 (D386): the place whose class rule (mw_world_rule) the classes entering a slot are judged by: a border's destination.
    // MW_CLASS_WORLD_NONE: the place of the map the character stands on
    uint8 placeWorld = MW_CLASS_WORLD_NONE;
    uint8 placePlane = 0;
    // Stage 10 chunk 10.11 (research 15a section 3.1, 15b section 2.3): a border's place left, whose remembered set becomes the set left (only when
    // that set fits it).  MW_CLASS_WORLD_NONE: none written (an arrival repair after a relog does not know the place left)
    uint8 leftWorld = MW_CLASS_WORLD_NONE;
    uint8 leftPlane = 0;
    // Stage 10 chunk 10.11's fix batch: set only by GM .mwclass forceset (a test tool; MWClassSetForCommand in cs_debug.cpp); never set by the system.
    // Since C1 (2026-12-15) it no longer skips the place's world rule (mw_world_rule): T211 is gone, so it skips nothing in core.  mod-rowow reads
    // it as "a GM forceset" (Lane RO G5, ROWOW_ClassHandler CanSwitch: let through on a Ragnarok map out of the form): do not rename or set it
    // elsewhere without telling Lane RO
    bool ignorePlace = false;
    // Lane Core classset31 step D (D10 = A, the in-place change; design scratch\lane\descope\d10-inplace-design.md): set ONLY by the player's request
    // handler (WorldSession::HandleMWClassSwitchOpcode), and only when the character stands on a map of a world with a game form (Midgard, Primal
    // Earth) with that world's form on or wanted there (MWGameFormHandler::WantsGameForm).  Never set by the border, GM .mwclass set or forceset.  It
    // skips NO place rule (CanClassBeInSlotAt still keeps the request to that world's classes; ignorePlace is untouched).  What it does:
    //  - core: CanSwitchClassesNow lets the request through "in another world's form" and "the form borrows the carried slots" while the form on is
    //    the one of the map stood on (a module's own set registered in the slots still refuses); every other busy test stays;
    //  - the modules (Lane RO CanSwitchROClass, Lane CoH CanSwitch / CoHIdentityCanChangeHero) let it through their in-form and own-map clauses;
    //  - at the commit (Player::_PerformClassSwitch) the request is checked again in the form, the form is left under the transfer hold, and a return
    //    mark puts it back on at a later Player::Update (_UpdateInPlaceFormReturn), after the module's identity or hero swap
    bool inPlace = false;
    // MW-DEV 18.27 1C (BUILD-PLAN-1C, Lane Core M1): the character service's picks ride the switch that lands the values: MW_SERVICE_PICK_LAND seats
    // them (the held records, the remembered sets of the places not stood on and the pick rows' delete go into this switch's transaction 2,
    // Player::_AppendServicePickLanding); MW_SERVICE_PICK_GIVE_UP is MF2's fallback (only the delete rides).  Carried from switch 1 to switch 2 of a
    // matrix change; appended only by the switch that lands the values.  Never set by anything else
    uint8 servicePick = 0;
};

// MW-DEV 18.27 1C: MWClassSwitchRequest::servicePick and Player::ChangeClassMatrixAttributes's servicePick
enum MWServicePickMode : uint8
{
    MW_SERVICE_PICK_NONE    = 0,
    MW_SERVICE_PICK_LAND    = 1,
    MW_SERVICE_PICK_GIVE_UP = 2
};

// MW-DEV 18.27 1C: one mw_character_service_pick row as the login reads it (1A writes them; the landing seats and deletes them).  Slot 1 is the
// Primary of its place (MWWorlds::SetupKey of its world), 2 the Secondary, 3 (MW_CREATE_SLOT_HELD: worlds 1 and 2, the only slot they send) the Primary
// of its own world, with no word on a Secondary (1C-H).  The values are the same on every row
struct MWServicePick
{
    uint8 world = 0;
    uint16 classId = 0;
    uint8 slot = 0;
    uint8 role = 0;
    uint8 secondaryRole = 0;
    uint8 alignment = 0;
};

// Stage 10 chunk 10.11 (research 15a section 3.1, research 15b section 2.3, D377, D389): one mw_character_world_set row, the remembered set of a place
// (world, plane): the Primary and the Secondary the character last had there.  Keys are the classes' record keys (the class id in every world)
struct MWWorldSetRow
{
    uint8 world = 0;
    uint8 plane = 0;
    MWClassId primary;
    uint32 primaryKey = 0;
    MWClassId secondary;                // Not set: no Secondary
    uint32 secondaryKey = 0;
};

// MW-DEV 68a (PLAN-67a68a Rev 2 section 3.2): what the core hands a world's module while it builds SMSG_MW_CLASS_BOOK
// (PlayerScript::OnPlayerBuildClassBook).  The core fills held (its own rows) and leaves stage 0 and waiting empty; a module fills the stage of its
// world's held classes and the identities waiting to be imported.  The core caps waiting at MW_CLASS_BOOK_WAITING_MAX after the hook.  T1374: a module also
// adds to setAside its world's classes the character has played but holds no record of yet (a pre-rewrite profile that is brought over when the class is
// next taken up); the core sends them after held, as held classes with neither import mark.  Memory only:
// the hook runs on the player's own thread or on the world thread while the maps are idle, and must not query the database
struct MWClassBook
{
    struct Held
    {
        uint8 world = 0;
        uint16 classId = 0;
        uint32 key = 0;
        uint8 stage = 0;                // The module's: 0 none
    };
    struct Waiting
    {
        std::string name;
        uint16 jobId = 0;
        uint8 baseLevel = 0;
        uint8 jobLevel = 0;
    };
    struct SetAside                     // T1374
    {
        uint8 world = 0;
        uint16 classId = 0;
        uint32 key = 0;
        uint8 level = 1;                // The class's own level, which it comes back with
        uint32 xp = 0;
    };
    std::vector<Held> held;
    std::vector<Waiting> waiting;
    std::vector<SetAside> setAside;
};

// Research 18 chunk 18.3 (R.6, as cut by R3.2; D620: no names): mw_character_identity.flags, one row per character and world
enum MWIdentityFlags : uint32
{
    MW_IDENTITY_FLAG_CREATED                    = 0x00000001,   // Written by the character's creation (chunk 18.4)
    MW_IDENTITY_FLAG_BACKFILLED                 = 0x00000002,   // Written by the backfill (the pending SQL, or the login fill-in)
    MW_IDENTITY_FLAG_SET_UP                     = 0x00000004    // The world is set up (D742): its identity was made at creation or by "Set up <game>"
};

// Research 18 chunk 18.3: one world's identity in memory (Player::m_mwIdentities, indexed by world).  The player's own thread
struct MWIdentityRow
{
    bool present = false;               // A row exists (in the database, or to be written by the next save)
    bool dirty = false;                 // To be written by the next save
    uint8 gender = 0;
    uint32 flags = 0;                   // MWIdentityFlags
};

// Research 18 chunk 18.14 (R.7.2 D554, R2.6 D604): one mw_character_world_position row, the last position in a world.  sub is 0, except in a
// world whose handler answers GetWorldPositionSub (Primal Earth: the side, 0 Hero, 1 Villain).  mapId is the DATA (physical) map id and plane the
// map's plane (MapPlane): the true map id is mapId + plane * MAP_ASTRAL_ID_OFFSET (17a D451).  zone is the area table zone, for the list (18.15).
// MW-DEV A1b (plan A1b item 6): a row is travelled to as its true id with TELE_TO_EXACT_MAP (or loaded as the login's map), never as mapId alone;
// a row on a plane that is closed, or that the character has no access to, folds to mapId
struct MWWorldPositionRow
{
    uint8 world = 0;
    uint8 sub = 0;
    uint16 mapId = 0;
    uint8 plane = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float o = 0.0f;
    uint16 zone = 0;
    uint32 updatedAt = 0;   // Unix time of its last write (Lane Two 18.19b1: the newer of world 0's and world 5's rows, O-291; Primal Earth's two sides)
};

#define MW_IDENTITY_WORLDS              16      // Worlds an identity can have (MapWorlds' MAX_MAP_WORLDS)
#define MW_LAST_WORLD_UNKNOWN           0xFF    // mw_character.last_world before its first write: the world of characters.map

// Stage 10 chunk 10.11 (research 15b section 2.1): the step of the one resolver (Player::ResolveBorderSet) that gave the set for a place
enum MWBorderStep : uint8
{
    MW_BORDER_STEP_FITS         = 0,    // Step 0: the set fits the place; nothing changes
    MW_BORDER_STEP_SECONDARY    = 1,    // Step S: the Primary fits, the Secondary does not: (P, Fill)
    MW_BORDER_STEP_SWAP         = 2,    // (a): the Secondary fits as the Primary (an astral place only, classset31 step C)
    MW_BORDER_STEP_REMEMBERED   = 3,    // (b): the remembered set of the place (or of its world's other plane)
    MW_BORDER_STEP_FIRST        = 4,    // (c): the first allowed Primary (the creation pick, else GetFirstClassFor, else list_order), no Secondary (classset31 step C)
    MW_BORDER_STEP_NONE         = 5     // (d): no Primary can be seated
};

struct MWBorderResolution
{
    uint8 step = MW_BORDER_STEP_NONE;
    MWClassId primary;
    MWClassId secondary;                // Not set: no Secondary
    // Stage 10 chunk 10.12's fix batch (review M2, S3): the first Primary candidate its world handler would not seat on the destination map
    // (MWClassWorldHandler::CanSeatClassOnMap), passed over; not set: none was.  Asked again for its text when the answer is step (d)
    MWClassId seatRefused;
};

// Stage 10 chunk 10.11: what the departure hook in Player::TeleportTo does with a far teleport across a border (Player::_PrepareBorderDeparture)
enum MWBorderDeparture : uint8
{
    MW_BORDER_DEPARTURE_REFUSED = 0,    // The character stays (research 15a section 2.4 step 2a): TeleportTo returns false
    MW_BORDER_DEPARTURE_DELAYED = 1,    // Put on the delayed path: the switch runs at the re-entry from Player::Update; TeleportTo returns true
    MW_BORDER_DEPARTURE_SWITCH  = 2,    // The re-entry: the switch runs after the form's leave, then the transfer goes on whatever it did
    MW_BORDER_DEPARTURE_UNFIT   = 3     // A teleport that cannot wait: it crosses with the set as it is (the arrival repair changes it there)
};

// Stage 10 chunk 10.12's fix batch (review S2): the arrival repair's step (d) move since the set last fitted (Player::_MoveUnfitHome)
enum MWBorderHome : uint8
{
    MW_BORDER_HOME_NONE     = 0,    // Not moved (or the homebind was turned away: the race's start is next)
    MW_BORDER_HOME_STORED   = 1,    // The delayed teleport is stored; Player::Update's re-entry says whether it was taken (_OnUnfitHomeReentry)
    MW_BORDER_HOME_DONE     = 2     // Taken, or turned away at the race's start too: no other move until the set fits
};

struct MWClassSwitchState
{
    bool pending = false;
    bool castLanded = false;            // The cast went through (Player::OnClassSwitchCastLanded); the switch runs at the next player update
    uint32 castSpellId = 0;             // 0: no cast, the switch runs at the next player update
    MWClassSwitchRequest request;
};

// T1330: MWClassSet::equipOwnChoice with nothing lent out
constexpr std::array<uint8, MW_EQUIP_GROUP_COUNT> MWNoOwnEquipChoices()
{
    std::array<uint8, MW_EQUIP_GROUP_COUNT> none = { };
    for (uint8& choice : none)
        choice = 0xFF;
    return none;
}

// What a Player holds (Player::GetClassSet).  Written only by the Player's setters and the class switch engine, on the player's map thread
// or, while the player is not in a map (the login load, a GM command), from the world thread while the maps are not updating
struct MWClassSet
{
    MWActiveClass slots[MAX_MW_CLASS_SLOTS];
    uint8 role = MW_ROLE_UNSET;                 // The primary role (mw_character.role)
    uint8 secondaryRole = MW_ROLE_UNSET;        // The secondary role (mw_character.secondary_role, stage 2b): both set and different, or both unset
    uint8 alignment = MW_ALIGNMENT_UNSET;
    uint8 activeInventory = 0;
    uint32 flags = 0;                   // MWCharacterFlags

    // Cached from the slots by Player::_RecomputeClassSet
    uint32 activeWowClassMask = 0;      // Bit (class - 1) of each active WoW class (a stand-in byte never counts)
    uint32 activePowerMask = 0;         // The active classes' power_mask bits
    uint32 activeWorldMask = 0;         // Bit world of each active class's world
    uint8 lentSlotMask = 0;             // 31-B22: bit slot of each lent slot (only MW_CLASS_SLOT_SECONDARY can be one; Player::IsClassLent)

    std::vector<MWClassRecordRow> records;

    bool loaded = false;                // False until Player::_LoadClassSet ran (a character being created has no set; the first login makes it)
    bool rowLoaded = false;             // The character had a mw_character row at this load (false: made from its legacy classes by this load)
    bool dirty = false;                 // mw_character (or the Primary's talent hold level, at login) differs from the database
    uint8 lastSentRealLevels[MAX_MW_CLASS_SLOTS] = { };     // The levels the client was last told, to send again when one changes
    uint8 lastSentLevels[MAX_MW_CLASS_SLOTS] = { };
    uint32 lastSentFreeTalentPoints[MAX_MW_CLASS_SLOTS] = { };   // Stage 5 chunk 5.3: the free talent points the client was last told (SMSG_MW_CLASS_SET version 3)
    // The character's own (real) level, the Primary's: kept while a game identity form shows another, and while the world clamp holds the unit's
    // level lower (then it is the only home of the real level: the save writes it, Player::_GetClassSetLevel does not refresh it)
    uint8 ownLevel = 0;
    // Stage 3b-2, the world max level clamp of the Primary (MWDevNotes research 14): the level the clamp set the unit to (0: the clamp is off) and
    // the world it was worked out for (meaningful only while worldClampLevel != 0).  Written only by Player::_UpdateWorldLevelClamp and
    // Player::LiftWorldLevelClamp, always BEFORE the unit's level moves (Unit::SetLevel reads them in the same call); never saved.  The player's
    // map thread (or the world thread for a command, a logout and the config reload)
    uint8 worldClampLevel = 0;
    uint8 worldClampWorld = 0;
    // The Primary's record's talent_hold_level (stage 3b-1, TODO T29): the highest level whose talent points the Primary still holds after it
    // lost levels (0: none).  A world module reads and writes it (mod-everquest's death-held talent level); the core saves it with the record
    uint8 talentHoldLevel = 0;
    // Power step P7 (mw_character_power, TODO T49): the stock powers (index 0 to 6, never the runes) whose value a class switch parked when it
    // took them out of the classes' power mask, bit = power index, and each one's value.  Loaded with the set at login; written by the class
    // switch engine only, after its transaction committed (the player's map thread)
    uint32 parkedPowerMask = 0;
    uint32 parkedPowers[MW_STOCK_POWER_COUNT] = { };
    // Stage 8 chunk 8.1 (MWDevNotes research 12 sections 3.4 and 3.5): equipment per class.  For each group (MW_EQUIP_GROUP_COUNT, above) of
    // the current pair, which class slot's item is the active one (0 none, 1 Primary, 2 Secondary, 3 Bonus); equipChoiceStoredMask has bit g when
    // group g's choice was read from mw_character_combo_equip_choice or written there (else it is derived and is written at the next save, with
    // equipChoiceDirty).  Loaded before the inventory at a login, set by the class switch engine once its transaction 2 committed (it writes the
    // new pair's rows there), written in the character's save with the items (Player::_SaveInventory).  The player's map thread only
    uint8 equipChoice[MW_EQUIP_GROUP_COUNT] = { };     // MW-DEV R8a-5 (W6): sized by the count, never a literal (static_assert below)
    uint32 equipChoiceStoredMask = 0;
    // MergedWorlds T1330: the player's own choice of a group whose live choice stands in for it, as its item is below its level outside Norrath (or was
    // put away for such a stand-in).  MW_EQUIP_CHOICE_KEEP (0xFF): none, the live choice is the player's.  Column own_choice of the same row
    std::array<uint8, MW_EQUIP_GROUP_COUNT> equipOwnChoice = MWNoOwnEquipChoices();
    bool equipChoiceDirty = false;
    // Stage 10 chunk 10.11 (mw_character_world_set): the remembered set of each place.  Loaded at login (Player::_LoadClassWorldSets), written by a
    // border's switch after its transaction 2 committed and by the save of the place stood on (Player::_SaveClassSet).  The player's own thread
    std::vector<MWWorldSetRow> worldSets;
};
static_assert(sizeof(MWClassSet::equipChoice) == MW_EQUIP_GROUP_COUNT, "MWClassSet::equipChoice holds one choice per equipment group");

// MergedWorlds class system, stage 6 chunk 6.4a (MWDevNotes research 11a, D112 to D133): talent builds.  A build is one complete set of a WoW class's
// talents (every spec).  Its key is the class and "under": the Primary it belongs under, or 255, 0 for the class's OWN build (its Primary version).
// A WoW class in the Secondary slot has two versions beside its Primary P: its own build, which cannot be changed there, and its Secondary version
// under P, free to fill; a toggle per class and Primary says which one is in use (mw_character_class_build).  The invariant (research 11a 1.3):
// character_talent holds, for each active WoW class, the rows of its SELECTED build and nothing else; every other build rests in
// mw_character_class_talent under its key; a toggle changes in the same transaction that moves the rows
#define MW_BUILD_UNDER_OWN_WORLD        0xFF    // under_world of a class's own build (with under_key 0)
#define MW_CLASS_BUILDS_PACKET_VERSION  1       // SMSG_MW_CLASS_BUILDS' first byte (Player::BuildClassBuildsPacket)
#define MW_PICK_KIND_WOW_TALENT         1       // mw_character_class_pick.kind of a WoW talent point (2 to 7 kept for Ragnarok and City of Heroes)
#define MW_BUILD_VERSION_PRIMARY        0       // A toggle on the class's own build (its Primary version)
#define MW_BUILD_VERSION_SECONDARY      1       // A toggle on the Secondary version under the Primary
#define MW_CLASS_BUILD_FLIP_MIN_MS      2000    // Stage 6 chunk 6.4b (D164): the least time between two talent version flips of a character

enum MWClassBuildKind : uint8
{
    MW_CLASS_BUILD_KIND_TALENTS     = 0,
    MW_CLASS_BUILD_KIND_GLYPHS      = 1
};

struct MWBuildKey
{
    uint8 world = 0;
    uint32 key = 0;
    uint8 underWorld = MW_BUILD_UNDER_OWN_WORLD;
    uint32 underKey = 0;

    MWBuildKey() = default;
    MWBuildKey(uint8 classWorld, uint32 classKey, uint8 primaryWorld = MW_BUILD_UNDER_OWN_WORLD, uint32 primaryKey = 0)
        : world(classWorld), key(classKey), underWorld(primaryWorld), underKey(primaryWorld == MW_BUILD_UNDER_OWN_WORLD ? 0 : primaryKey) { }
    [[nodiscard]] bool IsOwn() const { return underWorld == MW_BUILD_UNDER_OWN_WORLD; }
    [[nodiscard]] bool IsSameClass(MWBuildKey const& other) const { return world == other.world && key == other.key; }
    bool operator==(MWBuildKey const& other) const
    {
        return world == other.world && key == other.key && underWorld == other.underWorld && underKey == other.underKey;
    }
    bool operator!=(MWBuildKey const& other) const { return !(*this == other); }
    [[nodiscard]] std::string ToString() const
    {
        return "(" + std::to_string(world) + ", " + std::to_string(key) + "; " + std::to_string(underWorld) + ", " + std::to_string(underKey) + ")";
    }
};

// A row of mw_character_class_build: the two toggles of class (world, key) beside the Primary (underWorld, underKey)
struct MWClassBuildRow
{
    uint8 world = 0;
    uint32 key = 0;
    uint8 underWorld = 0;
    uint32 underKey = 0;
    uint8 talentVersion = MW_BUILD_VERSION_PRIMARY;
    uint8 glyphVersion = MW_BUILD_VERSION_PRIMARY;
};

// A parked talent row, as the database holds it (the read-only copy of research 11a 1.5: what the version not in use has, for the builds message
// and the reset)
struct MWParkedTalentRow
{
    MWBuildKey build;
    uint32 spell = 0;
    uint8 specMask = 0;
};

// One point of a build's pick order (mw_character_class_pick)
struct MWPickRow
{
    uint32 seq = 0;
    uint8 kind = MW_PICK_KIND_WOW_TALENT;
    uint32 entry = 0;                   // Kind 1: the Talent.dbc id
    uint16 rank = 1;                    // Kind 1: the talent's rank after this point
    uint8 levelTaken = 0;               // The level that counted when picked (0: not known, the order was made up)
    uint8 level2Taken = 0;
    uint32 takenAt = 0;
};

// The pick order of one build and spec.  rows[0, savedCount) are in the database; rewrite: the database rows are deleted and every row written
// again at the next save (a reset emptied the list, or the repair dropped rows)
struct MWPickList
{
    MWBuildKey build;
    uint8 spec = 0;
    std::vector<MWPickRow> rows;
    uint32 savedCount = 0;
    bool rewrite = false;
};

// Stage 6 chunk 6.4b (research 11a sections 3.1 and 7.2): a talent of a live build whose effective rank is below its real rank (its last points are
// outside its class's allowance, held by the build's pick order).  levelOfNextRank: the level that counts for the class (research 11a 4.1) at
// which its next held point comes into effect (0: not by a level, e.g. the Death Knight's start-zone rule)
struct MWHeldTalent
{
    uint32 talentId = 0;
    uint8 realRank = 0;
    uint8 effectiveRank = 0;
    uint8 levelOfNextRank = 0;
};

// Stage 6 chunk 6.4c (MWDevNotes research 11a section 6, D126 to D128): glyph pages.  A page is six sockets per spec.  The Primary slot's page is the
// stock one (character_glyphs, Player::m_Glyphs, the six glyph update fields and PLAYER_GLYPHS_ENABLED).  A WoW class in the Secondary slot has two
// pages beside the Primary P, each at rest in mw_character_class_glyphs under its build key and used there in place: its OWN page (255, 0: the one it
// has as a Primary, which cannot be changed in the Secondary slot) and its Secondary page under P; mw_character_class_build.glyph_version says which
// one is selected.  Socket numbers 0 to 5 name the Primary slot's page, 6 to 11 the Secondary slot's selected page (the glyph cast, CMSG_REMOVE_GLYPH,
// .mwclass glyph).  A glyph is in effect when its page is the Primary slot's or the Secondary slot's selected one, in the active spec, in a socket
// its page's level opens (research 11a 6.2)
#define MW_GLYPH_PAGE_SOCKETS           6       // Sockets of a page (MAX_GLYPH_SLOT_INDEX)
#define MW_GLYPH_SOCKET_INDEX_COUNT     12      // Socket numbers a client or a command may name: 0 to 5 the Primary slot's page, 6 to 11 the Secondary's
#define MW_GLYPH_PAGE_SPECS             2       // Specs of a page (MAX_TALENT_SPECS)

// One glyph page of the WoW class in the Secondary slot, as mw_character_class_glyphs holds it (the key it is read from and written to)
struct MWGlyphPage
{
    MWBuildKey key;
    uint32 glyphs[MW_GLYPH_PAGE_SPECS][MW_GLYPH_PAGE_SOCKETS] = { };
};

// MergedWorlds: what a world handler adds to GM .mwclass coverage (an offline analysis of the characters database, run on the world thread):
// the classes characters hold that the core's tables do not show yet, and the rows a world's pre-rewrite tables park outside the live ones
struct MWClassCoverageRow
{
    uint32 guid = 0;
    uint32 id = 0;                      // A spell or a skill line
    MWClassId parkedClass;              // The class the row is parked under (it counts as held for this row); none for a live row
};

// Stage 6 chunk 6.1 (GM .mwclass spellcoverage): a held class's own level as a world's pre-rewrite tables keep it (a parked profile's level), and the
// highest level it held before a death took levels (0: none)
struct MWClassCoverageLevel
{
    uint8 level = 0;
    uint8 holdLevel = 0;
};

struct MWClassCoverageInput
{
    std::unordered_map<uint32, std::vector<MWClassId>> classesByGuid;               // Held classes beyond mw_character's
    std::map<std::string, std::vector<MWClassCoverageRow>> spellRowsBySource;       // By table name
    std::map<std::string, std::vector<MWClassCoverageRow>> skillRowsBySource;
    // Stage 6 chunk 6.1: by (guid, MWClassId::Packed()) of the class (a Norrath profile of eqclass E: (5, E)); filled only by .mwclass spellcoverage
    std::map<std::pair<uint32, uint32>, MWClassCoverageLevel> levelsByGuidClass;
};

// MergedWorlds class system, stage 6 chunk 6.1 (MWDevNotes research 11 sections 3.2 and 9; DESIGN.md section 9, D85, D86, W1, W5, W6, W13): the
// class-spell registry.  A LEVEL ROW says "class C has spell S from level L": (world, class id, spell, level 1 to 255, flags).  A world's module
// registers its rows from OnAfterConfigLoad with its handler (MWClassMgr::RegisterClassSpellLevel); MWClassMgr::BuildClassSpellLevels closes the
// registry once at startup, after class ownership, and works out which spells are GATED: the spells whose availability the level rows decide (a spell
// learned once for the character, which each class that can have it gets at its own level).  Only Norrath registers rows (W6: the rule is not applied
// to World of Warcraft abilities, so Azeroth registers none and has no gate).  Chunk 6.1 builds the registry and the read-only answers; nothing is
// gated in play until chunk 6.2
enum MWClassSpellLevelFlags : uint8
{
    MW_CLASS_SPELL_LEVEL_AUTO           = 0x01,     // The class gets it by reaching the level, with nothing to use or buy (a module's own grant)
    MW_CLASS_SPELL_LEVEL_ITEM           = 0x02,     // An item teaches it (a class scroll)
    MW_CLASS_SPELL_LEVEL_TRAINER        = 0x04,     // A trainer teaches it.  27-T1 (D1064): registered by the core from world-class (type 4) trainers' rows at their
                                                    // ReqLevel (MWClassMgr::BuildClassOwnership); no module registers these, and Azeroth has none (W6)
    MW_CLASS_SPELL_LEVEL_CONDITIONAL    = 0x08,     // The module's own grant has a condition beyond the class (mod-everquest: a WoW class, 86947; some races only, 86911)
    MW_CLASS_SPELL_LEVEL_DISCIPLINE     = 0x10      // A discipline (mod-everquest's mod_everquest_discipline UseLevel)
};

struct MWClassSpellLevel
{
    MWClassId cls;
    uint8 level = 0;                    // 1 to 255
    uint8 flags = 0;                    // MWClassSpellLevelFlags
};

// Why a spell with level rows is NOT gated (MWClassMgr::GetClassSpellGateRefusal; research 11 section 3.2's rules).  Every reason that applies is
// given.  0 for a gated spell
enum MWClassSpellGateRefusal : uint32
{
    MW_CLASS_SPELL_GATE_NO_ROWS             = 0x01,     // No level row (every spell no world registered: not a refusal, the answer for "not in the registry")
    MW_CLASS_SPELL_GATE_NO_SPELL_INFO       = 0x02,     // The spell store has no such spell
    MW_CLASS_SPELL_GATE_CHARACTER_WIDE      = 0x04,     // Rule 1: character-wide (racial, profession, mount, companion, a module's registered spell, ...)
    MW_CLASS_SPELL_GATE_OWNER_WITHOUT_ROW   = 0x08,     // Rule 2: a class that owns it has no level row for it (with W6, every WoW owner)
    MW_CLASS_SPELL_GATE_TALENT              = 0x10,     // Rule 3: a talent rank, a spell a talent teaches, or a rank of a chain whose first rank is one
    MW_CLASS_SPELL_GATE_TEACHES_SKILL       = 0x20,     // Rule 4: it teaches a skill line (a proficiency): taking it away would take the line and its value
    MW_CLASS_SPELL_GATE_SKILL_LINE_GRANT    = 0x40,     // Rule 5: a SkillLineAbility row gives it by itself (acquire method 1 or 2)
    MW_CLASS_SPELL_GATE_ROW_NOT_OWNED       = 0x80,     // A level row names a class that does not own the spell (a registration error; the spell is refused)
    // Stage 6 chunk 6.2 (the coordinator's point 1b): the gate has no rank handling, so a spell of a rank chain (spell_ranks) and a form's stance
    // spell (a shapeshift aura) stay out of it whatever the data becomes.  Chunk 6.1 found none of either among the gated spells
    MW_CLASS_SPELL_GATE_RANK_CHAIN          = 0x100,    // A rank of a chain (it has a previous or a next rank)
    MW_CLASS_SPELL_GATE_STANCE              = 0x200     // A form's stance spell (SPELL_AURA_MOD_SHAPESHIFT)
};
#define MW_CLASS_SPELL_GATE_REFUSAL_COUNT 10

// The state a gated spell has, or would have once learned, for a character's active classes (Player::GetClassSpellState; research 11 section 3.3)
enum MWClassSpellState : uint8
{
    MW_CLASS_SPELL_NOT_GATED    = 0,    // Not a gated spell: the stock rules decide (the spell map, the class switch engine's parking)
    MW_CLASS_SPELL_UNLOCKED     = 1,    // An active class with a level row for it has reached that level (at its gate level)
    MW_CLASS_SPELL_LOCKED       = 2,    // An active class has a level row for it and none has reached it
    MW_CLASS_SPELL_DORMANT      = 3     // No active class has a level row for it
};

struct MWClassSpellStateInfo
{
    uint8 state = MW_CLASS_SPELL_NOT_GATED;
    // UNLOCKED: the first slot (Primary, Secondary, Bonus) that reached its level.  LOCKED: the slot with the fewest levels to go (a tie goes to the
    // Primary, then the Secondary, then the Bonus).  MAX_MW_CLASS_SLOTS otherwise
    uint8 slot = MAX_MW_CLASS_SLOTS;
    uint8 rowLevel = 0;                 // That slot's class's level row
    uint8 gateLevel = 0;                // That slot's gate level (Player::GetClassSpellGateLevel)
};

// A row of the learned record (mw_character_learned_spell; research 11 section 3.3, W5, W13): a gated spell the character has learned at all, once,
// whichever class's scroll, grant or trainer taught it.  Player::m_mwLearnedSpells by spell
enum MWLearnedClassSpellSource : uint8
{
    MW_LEARNED_SPELL_SOURCE_PLAY        = 0,    // Learned in play
    MW_LEARNED_SPELL_SOURCE_LIVE_ROW    = 1,    // Taken over from a live character_spell row
    MW_LEARNED_SPELL_SOURCE_PARKED_ROW  = 2,    // Taken over from a parked mw_character_class_spell row
    MW_LEARNED_SPELL_SOURCE_PROFILE     = 3     // Taken over from a pre-rewrite profile at its import
};

enum MWLearnedClassSpellSaveState : uint8
{
    MW_LEARNED_SPELL_UNCHANGED          = 0,    // As the database has it
    MW_LEARNED_SPELL_NEW                = 1,    // To be inserted at the next save
    MW_LEARNED_SPELL_REMOVED            = 2     // To be deleted at the next save (then forgotten)
};

struct MWLearnedClassSpell
{
    uint32 learnedAt = 0;               // Unix time, for audit only
    uint8 source = MW_LEARNED_SPELL_SOURCE_PLAY;
    uint8 saveState = MW_LEARNED_SPELL_UNCHANGED;
};

// Startup totals of the registry, for the log line and GM .mwclass spellcoverage
struct MWClassSpellLevelTotals
{
    uint32 registeredRows = 0;          // RegisterClassSpellLevel calls that were kept (before rows for the same class and spell were joined)
    uint32 levelZeroRows = 0;           // Of them, rows registered at level 0 (kept at level 1: "from the start")
    uint32 refusedRegistrations = 0;    // Calls after the build, or with no spell, class or world
    std::map<uint8, uint32> rowsByWorld;        // Level rows (one per class and spell) by world
    std::map<uint8, uint32> spellsByWorld;      // Spells with a row of that world
    std::map<uint8, uint32> rowsByFlag;         // Level rows having each MWClassSpellLevelFlags bit (by bit)
    uint32 spells = 0;                  // Spells with at least one row
    uint32 gatedSpells = 0;
    std::map<uint32, uint32> refusedByReason;   // MWClassSpellGateRefusal bit -> spells with rows refused by it (a spell can count under several)
};

// MW-DEV 18.15a (research 18 chunk 18.15, PLAN Rev 1 M3 with Lane Core's L5 and the tri-state agreement): a world handler's answer to "does
// this account play my world".  NoAnswer (the default) leaves it to the core: MWClassMgr::IsWorldPlayedBy maps it, and a world with no
// handler, to played for Azeroth (0) and Norrath (5) and to not played for every other world, so any merge order of a module's answer is safe
enum class MWWorldPlayed : uint8
{
    NoAnswer,
    Played,
    NotPlayed
};

// MW-DEV 75a (PLAN-75a section 4; research 23 3.10): what a world handler says of one seated class of its world while SMSG_MW_SPELL_OWNERS is built
// (MWClassWorldHandler::GetSeatedAbilities).  Memory only
struct MWSeatedAbilities
{
    std::vector<uint32> inUse;          // Spell ids of this class the character can use now: the class's slot is an owner of each in 0x560
    std::vector<uint32> notUsable;      // Its abilities it cannot use here: 0x560's block after the entries (75e), unless the ability has an entry
    std::vector<uint8> reason;          // Per notUsable entry: 1 another world, 2 not the class in use

    void Clear() { inUse.clear(); notUsable.clear(); reason.clear(); }
};

// MW-DEV 75a (PLAN-75a Rev 1 MF1): one entry of SMSG_MW_SPELL_OWNERS v1 (Player::CollectSpellOwners)
struct MWSpellOwnerEntry
{
    uint32 spellId = 0;
    uint8 ownerMask = 0;                // Bit (1 << slot) of every seated slot that owns it: 1 Primary, 2 Secondary, 4 Bonus; 0 none (character-wide or no owner)
    uint8 world = 0;                    // The spell's own world (SpellInfo::World, MWWorld numbering)
    uint16 charWide = 0;                // MWClassMgr::GetCharacterWideSpellReasons bits; 0 = not character-wide
    uint8 travel = 0;                   // 75b-TRAVEL: a world teleport's MWWorldTravelState now (MWWorldTeleport.h); 0 for every other spell
};

// MW-DEV 75e: one ability of a seated class that can't be used here (0x560's block after the entries; Player::CollectSpellOwners)
struct MWSeatedElsewhereEntry
{
    uint32 spellId = 0;
    uint8 slot = 0;                     // The seated class's MWClassSlot
    uint8 world = 0;                    // That class's world
    uint8 reason = 0;                   // MWSeatedAbilities::reason
};

// MergedWorlds: a world's class rules (DESIGN.md appendix B.2).  One per world, registered with MWClassMgr::RegisterWorldHandler at startup
// (OnAfterConfigLoad) and never replaced.  ClassOwnsSpell and ClassOwnsSkill are pure lookups over data the handler builds once at startup and
// never changes after, so any thread may call them with no lock.  The core registers Azeroth's (MWClassOwnership.cpp); a world module
// registers its own world's.  classId is the class's id in its world (mw_class.class_id)
class AC_GAME_API MWClassWorldHandler
{
public:
    virtual ~MWClassWorldHandler() = default;

    virtual char const* GetName() const = 0;
    virtual bool ClassOwnsSpell(uint16 classId, uint32 spellId) const = 0;
    virtual bool ClassOwnsSkill(uint16 classId, uint32 skillId) const = 0;

    // The class switch engine's (Player::BeginClassSwitch / _PerformClassSwitch, PlayerClassSwitch.cpp).  slot is a MWClassSlot.
    //
    // CanSwitch: asked of the handler of every world a class leaving or entering a slot belongs to (from or to may be unset: no class), when
    // the switch is asked for (world thread, a command) and again just before it is carried out (the player's map thread).  slot is the slot
    // whose class changes and request the whole switch (the Primary and Secondary to have afterwards).  When the request changes the Primary
    // (stage 4), the handler of the Secondary's world is also asked about the Secondary it keeps (slot MW_CLASS_SLOT_SECONDARY, from == to),
    // so it can refuse a Secondary that may not go with the new Primary.  The Bonus is derived from the other two, never picked.  May read the
    // database synchronously.  A refusal's reason is shown to the player as it is.
    //
    // OnClassDeactivated: for each class leaving the set, on the map thread, before the character is saved for the switch (end what the class
    // was doing).  OnPrimaryClassChanging (stage 4): when the switch changes the Primary, for EVERY registered handler (whatever worlds the two
    // sets hold), right after the OnClassDeactivated calls, on the map thread: a world module that derives state from the Primary (the class
    // byte) ends it here.  OnClassActivated: for each class entering the set, after the character took its new rows on and before the client
    // is told (firstTime: the class was never played under the class system and has no pre-rewrite data).  OnClassSwitchEnded: once for each
    // world with a class in the set before or after, at the end, with how it ended (MWClassSwitchOutcome); for every registered handler when the
    // switch changed (or was to change) the Primary
    virtual void OnClassActivated(Player* player, uint8 slot, MWClassId cls, bool firstTime) = 0;
    virtual void OnClassDeactivated(Player* player, uint8 slot, MWClassId cls) = 0;
    virtual bool CanSwitch(Player* player, uint8 slot, MWClassId from, MWClassId to, MWClassSwitchRequest const& request, std::string& reason) const = 0;
    virtual void OnPrimaryClassChanging(Player* /*player*/, MWClassId /*from*/, MWClassId /*to*/) { }
    virtual void OnClassSwitchEnded(Player* /*player*/, uint8 /*outcome*/) { }

    // A class of this world in a slot changed its own level outside the character's level-up (stage 3b-1: Player::GiveClassXP raising a
    // Secondary's record), on the player's map thread (or the world thread while the maps are not updating, a command).  The class set is
    // already updated and sent; GetClassRealLevel / GetClassEffectiveLevel give the new levels.  The Primary's level changes reach a module
    // through OnPlayerLevelChanged as before, and so does a Secondary's effective level rising with the Primary's.  Stage 3b-2: also called, for
    // each slot whose PLAY level changed, when the world clamp of the Primary moves the play level (on or off); then oldRealLevel equals the
    // slot's real level (nothing was gained) and OnPlayerLevelChanged is not called
    virtual void OnClassLevelChanged(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/, uint8 /*oldRealLevel*/) { }

    // Auras that stay on the character through a class switch whatever the classes (a world's tethers, a feat aura).  Data that never changes
    // after startup; any thread
    virtual void AddClassSwitchKeptAuras(std::unordered_set<uint32>& /*spellIds*/) const { }

    // Stage 6 chunk 6.5 (D105, research 11 section 5 item 2): auras the module itself puts on and takes off from what the character has (a class's
    // permanent aura worked out from its passive), which are no class combination's state.  The engine neither parks nor restores them (a row of
    // one already parked is dropped when its combination is entered) and takes them off in memory with the rest; the module puts the right ones back
    // when the switch ends, as it does at a login.  A spell named here and as kept is kept.  Data that never changes after startup; any thread
    virtual void AddClassSwitchDerivedAuras(std::unordered_set<uint32>& /*spellIds*/) const { }

    // The legacy import (stage 3a-3, DESIGN.md B.0 and B.4).  Asked by the engine, on the player's map thread before anything of the switch is
    // written (blocking reads allowed, never a write), for a class the switch enters whose profile may still be brought over
    // (MWClassRecordState::CanStillImport): cls is a class of this handler's world, or unset for having no Secondary (then every handler is asked, until
    // one answers).  primary is the character's Primary now; the profile may have been made beside another, which the handler names (import.pairPrimary,
    // MW-DEV 18.27 old profiles).  Returns false when the world holds no pre-rewrite profile for it (the class is new).  Returns true when it does: with
    // refusal empty, import holds what to bring over (the engine checks the items, writes it all in the switch's transaction and marks the class
    // imported); with refusal set, the profile cannot be brought over safely and the switch is refused with that text.  Also asked by GM .mwclass
    // info, which writes nothing
    virtual bool PrepareClassImport(Player* /*player*/, MWClassId /*primary*/, MWClassId /*cls*/, MWClassImport& /*import*/, std::string& /*refusal*/) const { return false; }

    // GM .mwclass coverage only (world thread, synchronous queries): the world's pre-rewrite data
    virtual void AddCoverageInput(MWClassCoverageInput& /*input*/) const { }

    // Stage 8 chunk 8.1 (MWDevNotes research 12 sections 4.1 and 4.2): equipment per class.  An item worn in a class's slot is judged by that class
    // (Player::CanClassWearItem): the class's world must be the item's (the core tests that), the class must have the group, and its world's handler
    // must allow the item.  The defaults are for a world that does not answer yet (Norrath until chunk 8.2): every stock group (0 to 18; Face and
    // Arms, 19 and 20, come with chunk 8.5) and every item allowed, the world's own permission test staying where it is (mod-everquest's
    // OnPlayerCanEquipItem).  Pure lookups over data fixed at startup and the player's own state: the player's map thread
    virtual uint32 GetEquipmentGroupMask(uint16 /*classId*/) const { return 0x0007FFFFu; }
    // MW-DEV R8a-5 (W6, T824): true makes this world's ammunition (the stock INVTYPE_AMMO, 24) equipment group 21's (Ammunition: a class container
    // place, in effect while its class is the chosen one, used up through Player::ConsumeClassContainerItemInEffect), and never PLAYER_AMMO_ID's:
    // Player::CanUseAmmo refuses it and CMSG_SET_AMMO places it by the class rules.  A class takes it only if its GetEquipmentGroupMask has bit 21.
    // Default false: the world's ammunition has no group and stays the stock ammunition (Azeroth's and Norrath's must keep it).  Fixed at startup
    virtual bool HasAmmunitionGroup() const { return false; }
    // MW-DEV T1174-C (SPEC-T1174 2.1 option A, Lane Core M2): true makes this world's instruments (an item of the world with TotemCategory 215 to 219,
    // MW_EQUIP_TOTEM_CATEGORY_INSTRUMENT_FIRST..LAST: Player::IsClassInstrument) fit equipment group 22 (Instrument: a class container place, in
    // effect while its class is the chosen one) as well as their own hand slots.  A class takes it only if its GetEquipmentGroupMask has bit 22:
    // the world gives that bit to its instrument classes only (EverQuest: the Bard, Q2), never to every class through MW_EQUIP_GROUP_NO_STOCK_MASK.
    // Default false: no item is an instrument and no class of the world has group 22.  Fixed at startup
    virtual bool HasInstrumentGroup() const { return false; }
    virtual bool ClassMayWearItem(Player const* /*player*/, uint16 /*classId*/, ItemTemplate const* /*proto*/, std::string* /*reason*/) const { return true; }
    // MW-DEV R8a-1 (W1, Lane RO need 1): the form the core asks.  atLoad is CanClassWearItem's: true when the item is already worn (a load, a switch's
    // park and unpark, the in-effect machinery) or the question is a probe (which class could wear it), false for a new equip in play.  At atLoad a
    // handler skips its level test (as the core does for RequiredLevel).  The default asks the
    // 4-argument form, so a handler that overrides only that one answers as before; one that overrides only this one adds
    // `using MWClassWorldHandler::ClassMayWearItem;` (or overrides both) so the other is not hidden
    virtual bool ClassMayWearItem(Player const* player, uint16 classId, ItemTemplate const* proto, std::string* reason, bool /*atLoad*/) const
    {
        return ClassMayWearItem(player, classId, proto, reason);
    }
    // MW-DEV R8a-2 (W2, T809, Lane RO need A4): the code the core sends for a refusal of this world's, in place of the core's own (stockResult, which the
    // default returns: byte-identical).  source says which test refused: CLASS_RULE (ClassMayWearItem said no; reason is its raw text), EQUIP_HOOK
    // (OnPlayerCanEquipItem, stock CANT_DO_RIGHT_NOW), UNEQUIP_HOOK (OnPlayerCanUnequipItem, stock CANT_DO_RIGHT_NOW), COVERED (W7).  classId is the
    // class judged (0 when none is).  Only picks a code: no side effects (CanEquipItem is probed).  The core clamps it: EQUIP_ERR_OK or
    // EQUIP_ERR_CANT_EQUIP_LEVEL_I fall back to stockResult.  CONTRACT (EQUIP_ERR_CANT_DO_RIGHT_NOW): a class-rule refusal may not be
    // answered with CANT_DO_RIGHT_NOW (the core falls back to stockResult).  A hook refusal (EQUIP_HOOK, UNEQUIP_HOOK, stock CANT_DO_RIGHT_NOW) may be
    // remapped, e.g. to a silent code.  The core keeps the stock meaning where a caller depends on it: Spell::EffectSummonChangeItem (SpellEffects.cpp)
    // destroys the old item, then asks CanEquipItem and treats only EQUIP_ERR_OK or CANT_DO_RIGHT_NOW as success (equip to MAINHAND anyway); it reads
    // Player::WasEquipHookRefusalRemapped() and treats a remapped hook refusal as CANT_DO_RIGHT_NOW.  For a CLASS_RULE answer that
    // differs from stockResult the core prints reason itself, as the only chat line, wherever it sends the code (Player::SendEquipError,
    // PlaceUnnamedEquipItem's rule 3); an empty reason prints the core's generic "You have no {world} class that can wear that." line.  Code 83
    // (Item.h "no output", ROWOW_EQUIP_ERR_SILENT) shows no red line, so the text is all the player sees.  A hook refusal prints nothing here: the
    // hook sends its own line
    virtual InventoryResult GetEquipRefusalResult(uint16 /*classId*/, MWEquipRefusalSource /*source*/, std::string const& /*reason*/, InventoryResult stockResult) const
    {
        return stockResult;
    }
    // MergedWorlds (MW-DEV R8a-6, W7, A1): covered equipment groups, on the two-hander's precedent.  GetCoveredGroupMask: the stock groups (bit g, 0 to 18)
    // an item of this world covers while it is worn in a stock slot (a full face helm in Head covering Neck, say), asked of the ITEM's world whatever
    // class owns it.  No item may be worn in a stock slot whose group another worn item covers (invariant C1, whichever class owns either): CanEquipItem
    // refuses one (MW_EQUIP_REFUSED_COVERED, stock EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT), and equipping a covering item takes the covered ones off (the
    // bags, else their class's container with the group's choice none, else the mail), as a two-hander takes off the off hand.  Only the ACTIVE items
    // (the stock slots) are judged; a class container is not.  The core masks the answer to groups 0-18 and removes the item's own groups
    // (Player::GetCoveredGroupMaskOfItem).  A pure lookup over the template and data fixed at startup; any thread.  Default 0: nothing is covered.
    // CoversGroups: true when this handler's GetCoveredGroupMask may answer anything but 0.  Read once, by MWClassMgr::RegisterWorldHandler (so it
    // must already answer when the handler is registered); while no registered handler says true the core asks no covered-group question at all
    virtual uint32 GetCoveredGroupMask(ItemTemplate const* /*proto*/) const { return 0; }
    virtual bool CoversGroups() const { return false; }

    // Stage 10 chunk 10.1 (MWDevNotes research 15 sections 2.5, 4.2, 5.4): what a world whose classes are another game's own characters (Ragnarok,
    // City of Heroes) answers differently.  The defaults are today's behaviour, so the Azeroth and Norrath handlers need no change.  Pure lookups
    // over data fixed at startup unless said otherwise.
    //
    // OwnsClassProgress: the module, not the core, moves this class's level and experience (they are its game character's).  Then the core's own
    // writers leave the record alone (Player::GiveClassXP gives nothing, Player::SetClassRealLevel and SetHeldClassLevel ask SetClassLevelByCore,
    // Player::GetClassMaxLevel is the world's and the class's only, a new record starts at level 1) and the module reports every change through
    // Player::SetClassProgress, the only writer of such a record
    virtual bool OwnsClassProgress(uint16 /*classId*/) const { return false; }
    // The core wants such a class's level changed (GM .mwclass level): the module does it by its own rules and reports back through
    // Player::SetClassProgress.  False with a text when it cannot.  The thread that runs the player (a command: the world thread)
    virtual bool SetClassLevelByCore(Player* /*player*/, MWClassId /*cls*/, uint8 /*level*/, std::string* /*refusal*/) { return false; }
    // False: a slot holding this class has no carried class inventory (stage 9), as an empty slot has none.  A Ragnarok class's items are its
    // game character's set (mod-rowow's swap) until research 19's chunk W3b gives each Ragnarok class its own bags as its class inventory (D580)
    virtual bool UsesClassInventory(uint16 /*classId*/) const { return true; }
    // A change of roles or alignment closed this class (it went dormant), for a class with no equipment group to mail from (the dormant mail of
    // stage 8 chunk 8.6 knows the equipment containers and the carried class inventories only).  Since chunk 10.5 Player::_MailClosedClassEquipment
    // calls it once the change is final, for every class the character holds a record of whose handler gives it no equipment group
    // (GetEquipmentGroupMask 0), that the roles or the alignment close and that is in no slot; again at every later change while it stays closed.
    // Since chunk W2a (W2.5, research 19 D589) whether or not the class has a carried class inventory (UsesClassInventory): the dormant mail's
    // candidates (CHAR_SEL_MW_CLASS_INV_COUNTS) have tried to mail that inventory's rows when the class is handed here (a refused mail keeps
    // them: do not assume the inventory is gone).
    // The module mails the class's things by the dormant mail (Player::PrepareClassModuleMail) by its own rules, or keeps them with a line in the log.
    // The thread that runs the player: its map thread (the end of the switch that landed the values, an in-game event), or the world thread while the
    // maps are not updating (a GM command that needed no switch); a module that must wait for a settled moment marks the class and mails later
    virtual void OnClassClosed(Player* /*player*/, MWClassId /*cls*/) { }
    // Whether a class of this world may be a Primary.  Since chunk 10.10 THE GATE (MWClassMgr::CanClassOfWorldBePrimary) asks it of every world but
    // Azeroth and Norrath, which stay open in the core (Norrath since stage 5b.2: mod-everquest's handler keeps this default and is not edited by the
    // class system's stream).  mod-rowow and mod-cityofheroes say true.  A constant answer: any thread
    virtual bool CanBePrimary() const { return false; }
    // MW-DEV 18.15a (PLAN Rev 1 M3, the tri-state): whether the account plays this world (mod-rowow: its Ragnarok content flag and .ro content;
    // mod-cityofheroes: Played while enabled; mod-everquest keeps NoAnswer, so Norrath is played by the core's default).  Since 18.30c this is the
    // account's and server's half: WorldSession::PlaysWorld narrows it by the session's play set (DESIGN.md D625a), and it is asked only through
    // MWClassMgr::IsWorldPlayedBy from PlaysWorld, never directly.  18.30c (PLAN-1830c Q8): called on ANY thread (the world thread for the
    // character list, the login request and LoadFromDB's re-check; map threads for the in-world gates of 18.30d/e): a module that keeps a
    // per-account answer reads it under its own lock.  NoAnswer: the core decides (see MWWorldPlayed)
    virtual MWWorldPlayed IsWorldPlayedBy(uint32 /*accountId*/) const { return MWWorldPlayed::NoAnswer; }
    // MW-DEV 18.19b1 (research 18 chunk 18.19, PLAN "Lane RO's 18.6 Q-T1", decided (b)): the world start of this world for a character's FIRST
    // entry by identity login (no mw_character_world_position row for the world, or a stored row the override turned away).  Asked only through
    // MWWorldStart::Resolve, never directly.  Called from Player::LoadFromDB's position override BEFORE any module per-character data loads (no
    // OnPlayerLoadFromDB yet, no class set, no CustomData), and possibly for a character that is offline and has no Player at all (the
    // MSG_MW_LOGIN_IDENTITY answer asks it for reason 7): answer from the guid and static or configuration data only, never from a Player lookup or a module's
    // per-character state.  sub is the position sub-key (mw_character_world_position.sub: Primal Earth's side, else 0).  True with loc set (map
    // id, x, y, z, orientation) when the world has a start for the character.  The core validates the answer (the map is one of this world:
    // MapWorlds::GetWorldOfMap(map) == world; a known, non-instanced map; MapMgr::IsValidMapCoord); false or a refused answer falls back to the
    // core's starts (the homebind; the race's start; the first start point of the world; else no place, reason 7).  The world thread, or
    // since 18.26 a player's map thread (the world teleports' cast check, MWWorldTeleport.h).  Default false: mod-rowow answers Midgard (world 1)
    // beside 18.19r
    virtual bool GetWorldStartPosition(ObjectGuid /*guid*/, uint8 /*sub*/, WorldLocation& /*loc*/) const { return false; }
    // Stage 10 chunk 10.10: the class of this world the character already has a claim to here (mod-rowow: a Live-era player's deepest existing RO
    // character, read from its loaded identity data only; mod-cityofheroes: the made hero's archetype).  Not set: none (or not known yet).  Asked by
    // the border resolver's step (c) (Player::_FindFirstAllowedPrimary) as STEP 2 of the first-visit order, after the creation pick and before
    // mw_class.list_order (Integrator ruling 2026-12-15, classset31 step C amendment): its answer passes the same tests as any candidate (the place's
    // rule, offered, roles and alignment, the engine's candidate tests, the handler's CanSeatClassOnMap, the skipped list); a refused answer falls
    // through to the list.  Memory only, the player's own thread (as CanSeatClassOnMap)
    virtual MWClassId GetFirstClassFor(Player const* /*player*/) const { return MWClassId(); }
    // Chunk 24-P1b (TODO T312, spec 24 D980): the class of this world that owns a pet no seated class's ClassOwnsSpell claims (an item's pet:
    // mod-everquest's Manifest Elements, Rage of Zomm 93710, for the Magician).  spellId: the pet's created-by spell (may be 0); creatureEntry: the
    // pet's creature entry.  Not set: none.  Asked by MWClassMgr::GetPetOwnerClass, the third step of Pet::ResolveMWClassOwner's rule (and its copy
    // in PlanSwitchPets), only of a world with a seated class; the core takes the answer only when that class is seated now.  Runs in a pet's saves
    // and at its load on the map thread: memory only, never the database.  Default none
    virtual MWClassId GetPetOwnerClass(Player const* /*player*/, uint32 /*spellId*/, uint32 /*creatureEntry*/) const { return MWClassId(); }
    // MW-DEV 75a (PLAN-75a section 4, research 23 3.10): the seated class's abilities its ClassOwnsSpell cannot answer (mod-rowow 75d: the in-use
    // Ragnarok identity's learned skills).  Asked once per seated slot of this world (slot: a MWClassSlot; cls: the class in it) while 0x560 is built
    // (Player::CollectSpellOwners), on the player's own thread: its map thread, or the world thread at the login (before the player is on a map, so a
    // module's identity data must be loaded by then), a reconnect and a far teleport; read only from the world thread by .mwclass spellowners while
    // the maps are idle.  out is cleared before each call.  out.inUse makes the slot an owner of each id (unless the spell is character-wide);
    // out.notUsable and out.reason (1 another world, 2 not the class in use) go in the block after the entries (75e), so a change of them needs the mark
    // too, out of the form as well.  Memory only: never the database, never a packet, never Player::MarkSpellOwnersChanged inside it (a module calls
    // that wherever its answer may change).  Default empty
    virtual void GetSeatedAbilities(Player const* /*player*/, uint8 /*slot*/, MWClassId /*cls*/, MWSeatedAbilities& /*out*/) const { }
    // Stage 10 chunk 10.12 (MWDevNotes research 15b's read at ~356) and its fix batch (review M2, S1, S3): whether a class of this world can be put in a
    // slot for a character bound for mapId, as a LASTING fact of the place and the character (never a busy state: those are CanSwitch's).  Asked by the
    // border resolver (Player::ResolveBorderSet) for each Primary candidate of steps (a), (b) and (c), the ones that change the Primary, on the
    // destination map: so the departure, the arrival repair and GetLevelForMap agree.  False passes the candidate over (the next step is tried); when
    // none is left the answer is step (d).  reason: the player's text, told when that refusal leaves nothing to seat.  mod-rowow: false on a Ragnarok
    // map when the class is not played by the identity in use (it cannot change in the Ragnarok world).  Memory only: the player's own thread, or the
    // thread that runs its teleport or its packets.  Default true
    virtual bool CanSeatClassOnMap(Player const* /*player*/, MWClassId /*cls*/, uint8 /*slot*/, uint32 /*mapId*/, std::string& /*reason*/) const { return true; }

    // Chunk W2a (W2.6, research 19 D586).  Asked of the handler of the BAG's world (ItemTemplate::World), never of the inventory's; a world with no
    // handler: allowed.  inventoryWorld: the inventory's class world, or MW_INVENTORY_WORLD_SHARED (254) for Shared.  Never asked while
    // AreCarriedSlotsBorrowed, at a load, at character creation (out of the world), at the selection exchange or by the adoption.  Memory only; the
    // player's thread.  reason: one line for the player, sent by the core at the action sites only (never from CanEquipItem)
    // May this bag ENTER a bag place of that inventory?  Asked by CanEquipItem for a stock bag place (not_loading, in the world), SwapItem's arriving
    // bag (whatever inventory is selected), MoveItemToCarriedInventory's held bag places (a refusing place is skipped: the bag goes by the item search),
    // StoreNewItemInCarriedInventory (bagPlace >= 0)
    virtual bool MayCarriedBagPlaceHold(Player const* /*player*/, ItemTemplate const* /*bag*/, uint8 /*inventory*/, uint8 /*inventoryWorld*/, std::string* /*reason*/) const { return true; }
    // May this bag LEAVE its HELD bag place by MoveItemToCarriedInventory?  The stock item opcodes and a selected stock bag place stay the module's
    // packet filter's; TakeCarriedItem is not asked
    virtual bool MayBagLeaveCarriedBagPlace(Player const* /*player*/, Item const* /*bag*/, uint8 /*inventory*/, uint8 /*inventoryWorld*/, std::string* /*reason*/) const { return true; }
    // Lane Core C4 step A (DESIGN-C4.md, Rev 1; SHARED.md): may an item of this world be held, at a place of world placeWorld, by a carried inventory
    // that is not this world's own class inventory.  Asked of the handler of proto->World (the ITEM's world), only through
    // MWClassMgr::CanInventoryHoldWorldItem (a world with no handler: allowed).  inventory: MW_CARRIED_INVENTORY_SHARED (the Shared bags), or
    // MW_CARRIED_INVENTORY_COUNT for the stock carried slots while a module's set borrows them (Player::AreCarriedSlotsBorrowed).  placeWorld: the
    // world of the character's map (MapWorlds::GetWorldOfMap; at a border, the destination's).  No core exceptions: the core never overrides an
    // answer.  A false answer does not refuse by itself: Player::CanStoreItem overflows to any loaded inventory that accepts the item.  Memory only,
    // no database: any thread that runs the player (its map thread, the world thread while the maps are idle).  Default true.
    // mod-rowow overrides it under #ifdef MW_CLASS_HANDLER_WORLD_ITEM_HOLD (false for a Midgard item when placeWorld is not Midgard), so the define
    // must stay in this header beside the virtual: renaming either one silently drops the override
    virtual bool CanInventoryHoldWorldItem(Player const* player, ItemTemplate const* proto, uint8 inventory, uint8 placeWorld) const { return true; }
#define MW_CLASS_HANDLER_WORLD_ITEM_HOLD
    // Chunk W2a (W2.7).  The legacy import's worn-item check asks this when its SQL found the item in no core place: true and `where` when the module
    // holds it.  A blocking read is allowed.  The player's map thread (the switch).  Default false
    virtual bool IsItemHeldByModule(ObjectGuid::LowType /*characterGuid*/, ObjectGuid::LowType /*itemGuid*/, std::string& /*where*/) const { return false; }
    // Research 31 Revision 2a (D2010, chunk 31-B22): two classes of one world share one identity.  True: a Secondary of this class beside a Primary
    // of THIS world is lent to the Primary's identity (its abilities act beside the Primary's, by the module's rules).  Never asked for a pair of two
    // worlds.  A constant per class: any thread.  Default OwnsClassProgress (mod-rowow, mod-cityofheroes: classes that are their game's own
    // characters); Azeroth and Norrath answer false (both classes of a WoW or EverQuest pair are active natively).  "Lent" is a fact of the two slots
    // and the game, not a promise that the lent abilities are granted now (a module may lend nothing for a while); a world that owns its progress
    // and does not lend yet overrides this to false
    virtual bool LendsSecondaryClass(uint16 classId) const { return OwnsClassProgress(classId); }
    // 31-B22: a slot of this world's class started (lent true) or stopped (false) being lent.  Called only when the slot's lent CLASS changes: X to Y
    // is (X, false) then (Y, true); a Primary change that keeps the lent Secondary calls nothing.  The thread that runs the player: at the end of a
    // class switch that went through (from Player::Update, or a border departure's _CrossBorder after the form was left), after OnClassActivated,
    // OnClassSwitchEnded, FinishProfileSwap, SendClassSet and SendClassBuilds, right before OnPlayerClassSetChanged; or of a class set setter outside
    // the login load, right before OnPlayerClassSetChanged (a setter brings no OnClassActivated / OnClassDeactivated).  From a switch never while a
    // game form is on (no class switch finishes in one; a setter can run in one).  Never during the login load (stored silently: read
    // Player::IsClassLent at your own login point), never inside a profile-swap reload, never from a form change or EnterGameFormNow, never between
    // OnClassDeactivated and a switch's save or reload, never for a refused, called-off or failed switch, never at logout.  Memory only: no
    // database, no class switch, no class set setter, no packet
    virtual void OnClassLentChanged(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/, bool /*lent*/) { }
    // MW-DEV 36-X4 (research 36 D1735, round 36): whether this module counts creature as one of player's pets for the Meta keystone mechanics (Unstable
    // Companion, Shadow Exchange): mod-rowow the homunculus, mercenary and taming pet; mod-cityofheroes its henchmen and pets.  Asked through
    // Player::IsModulePet only for a creature the player summoned or owns; core pets (GetPet, the class pet list) are not asked.  The player's map
    // thread; memory only.  Default false
    virtual bool IsModulePet(Player const* /*player*/, Creature const* /*creature*/) const { return false; }
    // MW-DEV T1314 (Meta 76 Exchange Suffering, MWMetaPetKeys): the other way round: every living creature of player's that IsModulePet answers true for,
    // added to pets (one may be in the player's controlled units too: the caller drops a second mention).  The player's map thread; memory only
    virtual void CollectModulePets(Player* /*player*/, std::vector<Creature*>& /*pets*/) const { }
    // MW-DEV 36-X4 (D1734): mod-everquest's Shadow Exchange has moved the player's enemy-applied core auras onto pet; move this module's own
    // enemy-applied effects of the player there too (mod-rowow: the RO status entries whose SourceGUID is an enemy).  Called through
    // Player::MoveModuleEnemyEffectsToPet for every world's handler; one with nothing of the player's does nothing.  The player's map thread
    virtual void MoveEnemyEffectsToPet(Player* /*player*/, Unit* /*pet*/) { }

    // 29-E2c (research 29 spec D1226, s29e1b PLAN.md 2.1, agreed with Lane CoH and reviewed by Lane Core R1, 2026-12-09): the Ability Link's
    // apparition wears the look of the world that owns the linked partner spell.  The core asks these two only of that world's handler, never of
    // Azeroth's (the core writes the WoW look itself: the character's native display and race, its bytes and the class's items).  classSlot: the
    // slot (MWClassSlot) of this world's class that owns the partner spell, or 0xFF when no seated class owns it (use the worn items).  Both are
    // read-only and stateless: they must work while the player shows another world (any form, illusion or transform), so they read the character's
    // own identity, never what it shows now.  Memory only, never the database: ApparitionDisplay runs on the player's map thread (at the summon,
    // before the creature is added to the map, and at a re-dress); BuildApparitionMirrorData runs there (the push at the summon) and on the world
    // thread while no map updates (CMSG_GET_MIRRORIMAGE_DATA, PROCESS_THREADUNSAFE, from any client in view).  The functions take Player* (not
    // const) only because the module's helpers do; they must not change the player.
    //
    // ApparitionDisplay: true with the creature display id and its scale (1.0 = the model's own size; the core multiplies it by
    // MW.AbilityLink.Apparition.ScalePct) when this world has a character model for the character's identity.  False: the core shows the WoW look
    // (and then never asks BuildApparitionMirrorData).
    virtual bool ApparitionDisplay(Player* /*player*/, uint8 /*classSlot*/, uint32& /*displayIdOut*/, float& /*scaleOut*/) const { return false; }
    // BuildApparitionMirrorData: asked only when ApparitionDisplay said true for this apparition.  data arrives as an empty SMSG_MIRRORIMAGE_DATA
    // (the handler may Initialize it again); true when it holds the whole body for apparition: its guid, its display (UNIT_FIELD_DISPLAYID: the
    // client drops data whose display differs), race, gender, class, skin, face, hair, hair color, facial hair, guild and the 11 item displays (head,
    // shoulders, body, chest, waist, legs, feet, wrists, hands, back, tabard).  The items of the class are Player::GetClassLookItem(classSlot, group).
    // Asked first at the dress, right after ApparitionDisplay, on the map thread, with a scratch packet (review S3): the creature then has its guid
    // and the handler's display in UNIT_FIELD_DISPLAYID but may not be in the world yet (before AddToMap).  False there: the core shows the whole
    // WoW look (display and bytes) instead.  False at a later request: the core sends the WoW bytes with the creature's display (a LOG_DEBUG line).
    virtual bool BuildApparitionMirrorData(Player* /*player*/, Creature const* /*apparition*/, uint8 /*classSlot*/, WorldPacket& /*data*/) const { return false; }

    // MergedWorlds 29-L C3 (PLAN-29L 2.4, the Ability Link's Skip on crowd control): true when target holds a crowd control of this world that
    // partnerSpell's landing would break by this module's rule (Lane CoH, CoH-Q5: EverQuest mez, if its break is not by AuraInterruptFlags).
    // The core asks it only for a hostile partner (an enemy partner, a two-sided one on an enemy, a non-positive Place, Around or Cone partner)
    // with the setting on, after its own test (an aura with a control mechanic POLYMORPH, SAPPED, SLEEP, FEAR, HORROR, BANISH or CHARM whose
    // AuraInterruptFlags include TAKE_DAMAGE or DIRECT_DAMAGE: MWAbilityLink::HasBreakableControlAura) said no, and of every registered world's
    // handler in world order (MWClassMgr::IsBreakableControl); the first true skips the partner.  The default (false) leaves the core test alone.
    // Answer for this world's controls only.  Read-only, memory only: the player's map thread, at the press or the partner's start; target is on
    // that map
    virtual bool IsBreakableControl(Unit const* /*target*/, SpellInfo const* /*partnerSpell*/) const { return false; }

    // MergedWorlds 29-L C7 (PLAN-29L R3, R4; T326 a): true for a spell of this world that is free of the Ability Link's target and time rules as
    // the partner: a continuous bard song (Norrath: PERIODIC_DUMMY types 9-14).  It is cast on the player when the trigger finishes and its own
    // cast time is left out; as the trigger it does not link.  Answer for this world's spells only.  Constant after startup, memory only, any thread
    virtual bool IsLinkFreeSpell(uint32 /*spellId*/) const { return false; }

    // MergedWorlds 29-L C4b (D1216, PLAN-29L 2.17; Nathan 2026-12-21: movement follows the spells): true when this module stops the player's own cast
    // of spell on movement by a rule that is not SPELL_INTERRUPT_FLAG_MOVEMENT (mod-everquest: a listed cast with .eqmovecast off).  The Ability
    // Link then treats the spell as one with the flag: a press made while moving goes alone (code 6), and moving stops the joint cast.  Asked of
    // every registered world's handler in world order, for any world's spell (MWClassMgr::IsCastStoppedByMovement: the EverQuest rule is for stock
    // class casts too), and only for a spell with a cast time of its own above 0.  Read-only, memory only: the player's map thread, at the press
    // and in each update of a joint cast while the player moves
    virtual bool IsCastStoppedByMovement(Player const* /*player*/, SpellInfo const* /*spell*/) const { return false; }

    // Research 18 chunk 18.14 (R2.6 D604): the sub-key of this world's last position (mw_character_world_position.sub) for the character now.
    // Default 0 (one position per world).  Primal Earth's handler answers the side (0 Hero, 1 Villain; chunk 18.25).  Memory only, any thread
    // that runs the player
    virtual uint8 GetWorldPositionSub(Player const* /*player*/) const { return 0; }

    // MW-DEV 18.26 (MWWorldTeleport.h, the per-world teleport spells): three questions.
    //
    // HasWorldSides: this world keeps a last position per side for a Neutral character too: GetWorldPositionSub answers the side the character stands
    // on.  Only then does a Neutral get both of the world's teleports, and an Evil one lose the hero side's (Primal Earth: chunk 18.25).  A constant:
    // any thread.  Default false
    virtual bool HasWorldSides() const { return false; }
    // CanTeleportToWorld: the world's own reason to refuse a teleport into it (sub: the position sub-key bound for), asked at the start and at the end
    // of the cast, after the core's own tests (played, set up).  False with reason, the player's text.  It runs on the player's map thread: memory
    // only, changes nothing and sends nothing (the check may be a dry one, Spell::IsMWDryCheck).  Default true
    virtual bool CanTeleportToWorld(Player const* /*player*/, uint8 /*sub*/, std::string& /*reason*/) const { return true; }
    // GetWorldTeleportStart: this character's own spot in the world when it has no stored position there (Norrath: the EverQuest bind).  Asked once,
    // when the cast went through, on the player's map thread: may read the database.  The core checks the answer (MWWorldStart::IsValidStart); false
    // or a bad answer goes on to the world's start (MWWorldStart::Resolve).  Default false
    virtual bool GetWorldTeleportStart(Player const* /*player*/, uint8 /*sub*/, WorldLocation& /*loc*/) const { return false; }

    // 30-M2a-2 (research 30 section 5.2, D1752; reserved in SHARED.md's Meta row): a class record's progress for Meta Points, num / den in [0, 1].
    // Since 2026-12-15 (Nathan: points from the Primary only) it is asked only for a copy's Primary record, and num / den are level-ups gained /
    // level-ups to the top of the class's path; the points are MWMetaMgr::PointsFor(num, den) = floor(MW.Meta.MaxPoints x min(num, den) / den).
    // num above den is read as den; den 0 is "no answer", 0 points (a module not ready to answer).  The default (MWMetaMgr::GetDefaultMetaProgress,
    // body in MWMetaMgr.cpp): num = min(max(peak_level, level), top) - 1 (never below 0), den = top - 1, top = MWMetaMgr::GetTopLevel(row.world)
    // (top 0 or 1: den 0).  Never AA, never an effective or clamped level (D1891).  Memory only, no database: the player's map thread, or the world
    // thread while the maps are idle (the GM commands).  mod-rowow overrides it (the line's base level-ups gained over its whole path's total, two
    // runs of 1-99 for a line that can be reborn); mod-everquest and mod-cityofheroes keep the default
    virtual void GetMetaProgress(Player const* player, MWClassRecordRow const& row, uint16& num, uint16& den) const;

    // T1290 (the Meta Points of progress achievements): the highest level of any class of this world the character holds that its class records may not
    // show, such as a class from before the class system that was never seated since.  The core takes the larger of this and the records' (peak or level);
    // the default 0 adds nothing.  A class's own level, never an effective one.  Asked at most once per login, and only while a point of this world is
    // still to earn, so it may read the database.  The player's map thread
    virtual uint8 GetHighestHeldClassLevel(Player* /*player*/) const { return 0; }

    // 37-E2, retuned by feed50 (MWExperience.h): credit a class whose world owns its progress (OwnsClassProgress) with its own game's experience,
    // in or out of the form: the module writes its identity, caps it (LC-3; at its max it takes 0), prints its line (LC-4) and reports through
    // Player::SetClassProgress; returns the base it took.  base and job are SecondaryShare percent (50) of the Primary's base and job gain, same
    // game only, rounded and uncapped.  Only the Secondary reaches this.  source: PlayerXPSource.  Called by Player::AwardBodyExperience, only
    // while MWExperience::AreSharesOn
    virtual uint64 CreditClassExperience(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/, uint64 /*base*/, uint64 /*job*/, uint8 /*source*/) { return 0; }
};

// Stage 10 chunk 10.2 (MWDevNotes research 15 section 4.5, TODO T24): the character's own values while a game form shows another game's.  Taken
// from the unit once, by Player::BeginGameForm; the character's saves write them while a form is on; the form's module puts them back on leaving
// (Player::GetGameFormOwnValues).  Only the player's own thread reads or writes them
struct MWGameFormOwnValues
{
    uint8 level = 0;
    uint32 xp = 0;
    uint32 money = 0;
    uint32 health = 0;
    uint32 powers[MW_STOCK_POWER_COUNT] = { };     // The stock seven (the characters.power1..7 columns)
    uint8 powerType = 0;
};

// Stage 10 chunk 10.1 (MWDevNotes research 15 section 4.5), registered from chunk 10.2: a world's game form (the character playing its game
// identity on that world's maps), apart from its class handler, since a world can have a form before its classes are offered.  One per world,
// registered with MWClassMgr::RegisterGameFormHandler from OnAfterConfigLoad, never replaced.  Its module enters its form only through
// Player::BeginGameForm and ends it with Player::EndGameForm (Player.h)
class AC_GAME_API MWGameFormHandler
{
public:
    virtual ~MWGameFormHandler() = default;

    virtual char const* GetName() const = 0;
    // On this map this character is in this world's form
    virtual bool WantsGameForm(Player* player, uint32 mapId) const = 0;
    // The module's whole entry and whole leave, in the world (both halves of a form change)
    virtual void EnterGameFormNow(Player* player) = 0;
    virtual void LeaveGameFormNow(Player* player) = 0;
    // Chunk W2a (W2.1, research 19 D582).  While this world's form is on, does it borrow the stock carried slots (the four inventories frozen: nothing
    // overflows, nothing moves between inventories, the selection cannot change, the world rule is not asked for the stock places)?  Default true:
    // every form today.  mod-rowow answers false from W3b (D665); mod-cityofheroes since T1412, while its classes have an inventory of
    // their own (a setting read at the start).  A constant while the server runs: any thread
    virtual bool BorrowsCarriedSlots() const { return true; }
};

class AC_GAME_API MWClassMgr
{
    MWClassMgr() = default;
    ~MWClassMgr() = default;

public:
    MWClassMgr(MWClassMgr const&) = delete;
    MWClassMgr& operator=(MWClassMgr const&) = delete;

    static MWClassMgr* instance();

    // Reads mw_world and mw_class.  Called once at startup (World::SetInitialWorldSettings, after the DBC stores and before the maps, the
    // sessions and the modules' OnStartup); the rows never change after, so every thread reads them with no lock.  It leaves the bonus
    // rules alone: modules register those from OnAfterConfigLoad, which runs before it
    void LoadFromDB();

    MWClassInfo const* GetClassInfo(uint8 world, uint16 classId) const;
    MWClassInfo const* GetClassInfo(MWClassId cls) const { return GetClassInfo(cls.world, cls.id); }
    MWWorldInfo const* GetWorldInfo(uint8 world) const;
    uint8 GetWorldMaxLevel(uint8 world) const;          // 0 for a world with no row
    // Stage 3b-2: the play max of a world, the level the world clamp holds a higher Primary to on that world's maps: the world setting
    // MW.World.<id>.MaxLevel when it is not 0 (a testing override), else the world's mw_world.play_max_level (0: no limit).  That column is apart
    // from max_level, the cap of the world's own classes: Primal Earth's classes stop at 50, and a character of another world's class is not
    // held to 50 on its maps.  Only the clamp reads the play max: the levelling caps (Player::GetClassMaxLevel) keep max_level, so neither an
    // override nor a play max ever stops a class from levelling or zeroes a record's experience.
    // GetWorldMaxLevelOverride is the setting alone (0: not set)
    uint8 GetWorldPlayMaxLevel(uint8 world) const;
    uint8 GetWorldMaxLevelOverride(uint8 world) const;
    // Reads MW.World.<id>.MaxLevel for every world id (values above STRONG_MAX_LEVEL held to it).  World::LoadConfigSettings calls it at startup
    // and at .reload config, on the world thread while no map updates; map threads read the array with no lock afterwards, as they read the rows
    void LoadWorldPlayMaxLevels();
    // Stage 10 chunk 10.7 (research 15 section 6.2 g): the player's class switch request (CMSG_MW_CLASS_SWITCH).  MW.ClassSwitch.PlayerRequests: 0 off
    // (the default until the class selector ships), 1 a Secondary change only, 2 a Primary change too; MW.ClassSwitch.PlayerRequestSpell: the class
    // change cast (86921 by default, the spell mod-everquest's .class change casts, from its own configuration the core does not read).  Read at
    // startup and at .reload config by World::LoadConfigSettings (the world thread, no map updating); read by the request's handler, which runs on
    // the world thread too (PROCESS_THREADUNSAFE), so no lock
    // Lane Core classset31 step D (D10, Integrator ruling 2026-12-15): MW.ClassSwitch.PlayerRequests.<world> (0, 1 or 2 as the global) overrides the
    // global for a request made standing on a map of that world (the handler asks GetPlayerRequestLevel(hereWorld)).  Not set: the global (fail-closed;
    // worldserver.conf.dist sets Midgard (1) and Primal Earth (2) to 2, reaching an env through mw conf follow).  Read with the global
    // Round 32: returns true when any world's resolved level changed, so .reload config re-sends the class list (its world flags carry the levels)
    bool LoadClassSwitchSettings();
    uint8 GetPlayerRequestLevel() const { return _playerRequestLevel; }
    uint8 GetPlayerRequestLevel(uint8 world) const { return world < MAX_MW_PLAYER_REQUEST_WORLDS ? _playerRequestLevels[world] : _playerRequestLevel; }
    uint32 GetPlayerRequestSpell() const { return _playerRequestSpell; }
    // The class's name ("Warrior", "Shadow Knight"), "Unknown" for a class the registry does not know
    std::string GetClassName(MWClassId cls) const;

    // Stage 5b (chunk 5b.1, research 10 section 7.4 item 1, D71): the class byte (UNIT_FIELD_BYTES_0 byte 1, characters.class) a character has
    // while this class is its Primary: the class id for a class of Azeroth, mw_class.standin_wow_class for a class of any other world (a stand-in:
    // the byte indexes the level stats and the game tables and is what other players see, D72, but it is not a class the character has).  0 when
    // the registry has no row for the class or its stand-in is not a playable WoW class with a ChrClasses row (checked and logged at load).
    // Registry rows, frozen at startup: any thread, no lock
    uint8 GetClassByte(MWClassId cls) const;

    // Stage 5b (chunk 5b.1, coordinator point 6): THE GATE.  Whether a class of this world may be a character's Primary through the class switch
    // engine (Player::_CheckPrimaryClassCandidate asks it of the current Primary's world and of the new one's, so it covers every request, GM, player
    // or the stage 2c fallback).  Azeroth: always.  Norrath: since chunk 5b.2 (mod-everquest is right for a Norrath Primary).  Stage 10 chunk 10.10
    // (research 15a section 4): any other world whose class handler says CanBePrimary (Midgard, Primal Earth); a world with no handler, no.  The login
    // is NOT gated: a Primary of another world that a database holds is loaded as its stand-in (Player::LoadFromDB).  Handlers are frozen at startup
    // (BuildClassOwnership) and answer constants: any thread, no lock
    bool CanClassOfWorldBePrimary(uint8 world) const;
    // Stage 10 chunk 10.10: the worlds whose classes the system itself or a new character may take as the Primary today, with no place rule in force:
    // Azeroth and Norrath (the exception of research 15a).  A Ragnarok or City of Heroes Primary is only ever an explicit pick (a GM; the border of
    // chunk 10.11) until chunks 10.11 and 10.12 build the place rule, so the Primary fallback of a change of roles or alignment
    // (Player::FindFallbackPrimaryClass) never seats one, and SMSG_MW_CLASS_LIST's "may be a Primary, at creation included" flag stays off for them
    // (research 15a section 7: "not at creation" until 10.12).  A constant answer: any thread
    static bool CanClassOfWorldBePrimaryByDefault(uint8 world);

    // Bonus rules (DESIGN.md 3.5): a Primary of (primaryWorld, primaryClass) with a Secondary of any class of secondaryWorld gives the Bonus
    // (bonusWorld, bonusClass), unless that equals the Secondary.  Written at startup (and a module's reload) by the owning module, under the
    // shared mutex; lookups take the shared lock.  ClearBonusRules removes the rules whose Bonus is of that world
    void RegisterBonusRule(uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld, uint8 bonusWorld, uint16 bonusClass);
    void ClearBonusRules(uint8 bonusWorld);
    MWClassId GetBonusClass(MWClassId primary, MWClassId secondary) const;
    uint32 GetBonusRuleCount() const;
    // Stage 10 chunk 10.7: a copy of every Bonus rule, taken under the rules' lock (modules may register them again at a config reload)
    std::vector<MWBonusRuleInfo> GetBonusRules() const;

    // Stage 10 chunk 10.7 (research 15b section 1): a world and plane's class rule.  False, and nothing written, for a world with no mw_world row (its
    // module is off: no rule binds anyone there) or a plane past MAX_MAP_PLANES.  Rows loaded at startup with the registry: any thread, no lock
    bool GetWorldRule(uint8 world, uint8 plane, MWWorldRule& rule) const;
    // MW-DEV 18.15a (PLAN Rev 1 M3, the tri-state): the one dispatcher for "does this account play the world".  The world's handler answers
    // (MWClassWorldHandler::IsWorldPlayedBy); NoAnswer or no handler: Azeroth (0) and Norrath (5) played, every other world not.  MW-DEV 18.30c:
    // asked only by WorldSession::PlaysWorld (the one reader, which narrows it by the session's play set): the framed list, the login re-check,
    // the class list, the world teleports' cast check (18.26, a player's map thread) and the modules' in-world gates all go through PlaysWorld.
    // Any thread (the handlers' contract since 18.30c)
    bool IsWorldPlayedBy(uint8 world, uint32 accountId) const;
    // Whether the place's rule lets the class sit in the slot (MW_CLASS_SLOT_PRIMARY or MW_CLASS_SLOT_SECONDARY; the Bonus is never judged by it).
    // A place with no rule binds nobody: true.  Asked by nothing but GM output until chunk 10.11 (the matrix, IsClassOffered and the handlers'
    // CanSwitch are separate tests and are not asked here).  Gate plan C3 (2026-12-15, checked, no change): every world with a mw_world row has a
    // rule on every plane (its mw_world_rule row, else the derived rule LoadFromDB writes: physical Primary and Secondary its own world only), so
    // another game's class is already denied on a physical place by default; "no rule" is left only for a world with no mw_world row (its module
    // off), a world past MAX_MAP_WORLDS or a plane past MAX_MAP_PLANES
    bool CanClassBeInSlotAt(MWClassId cls, uint8 slot, uint8 world, uint8 plane) const;
    // (IsWorldSecondaryLocked, the T211 Secondary lock of Midgard and Primal Earth, was removed 2026-12-15: Nathan D10.  Its class list flag bits stay
    // reserved and are never set)

    // Lines a module adds to GM .mwclass info (mod-everquest: the legacy secondary class beside the record's).  Registered from a module's
    // script loader (startup, one thread) and only read after, so no lock.  Called on the thread that runs the command
    typedef void (*InfoLineProvider)(Player* player, std::vector<std::string>& lines);
    void RegisterInfoLineProvider(InfoLineProvider provider);
    std::vector<InfoLineProvider> const& GetInfoLineProviders() const { return _infoLineProviders; }

    // Every class of the registry (mw_class), sorted by world then class id
    std::vector<MWClassId> const& GetClassIds() const { return _classIds; }

    // Stage 10 chunk 10.7: SMSG_MW_CLASS_LIST's body (the layout is at the definition, MWClasses.cpp; E:\MW\SHARED.md section 3).  The same for every
    // receiver but the place, the world and plane the character stands on (MW_CLASS_LIST_PLACE_NONE for a list sent to the character list), and
    // (18.30c) playedMask, the receiving session's played worlds (WorldSession::GetMWPlayedMask; bit w: world w) for MW_CLASS_LIST_WORLD_PLAYED.
    // Reads startup data and takes the Bonus rules' lock: any thread
    // False (with an error line, nothing to send) when a count does not fit its field: a list is never sent out of step with its layout
    [[nodiscard]] bool BuildClassListPacket(WorldPacket& data, uint8 placeWorld, uint8 placePlane, uint16 playedMask) const;

    // The class matrix (stage 2b, D41): whether a class is open to a character of this gender (GENDER_MALE 0, GENDER_FEMALE 1: its native one),
    // alignment and two roles, from mw_class's gender_mask, alignment_mask and role_mask: the gender's bit, the alignment's bit, and the bit of
    // either role.  The reasons are MWClassClosedReason bits (0: open; every reason that applies is given).  Reads registry rows, which never
    // change after startup: any thread, no lock.  The caller decides when to ask (the switch engine: only when the two roles and the alignment
    // are all set; the Bonus never)
    uint32 GetClassClosedReasons(MWClassId cls, uint8 gender, uint8 alignment, uint8 role1, uint8 role2) const;
    bool IsClassOpenTo(MWClassId cls, uint8 gender, uint8 alignment, uint8 role1, uint8 role2) const
    {
        return GetClassClosedReasons(cls, gender, alignment, role1, role2) == 0;
    }
    // The reasons as words for a message: "gender", "alignment", "role", "alignment and role", ...  "" for 0
    static std::string GetClassClosedReasonText(uint32 reasons);

    // Stage 10 chunk 10.1 (MWDevNotes research 15 section 2.5).  Whether a class may be listed to a player and taken into a slot at all: a row of
    // the registry, a world with a registered class handler, and not flagged MW_CLASS_FLAG_NOT_OFFERED.  The class matrix decides on top of it.
    // Asked by the class switch engine of a class ENTERING a slot (Player::_CheckSecondaryClassRequest, _CheckPrimaryClassCandidate), so the
    // Ragnarok and City of Heroes rows, which have no handler until their modules register one, can be neither taken nor listed.  Registry rows
    // and handlers are frozen at startup (BuildClassOwnership): any thread, no lock.  The reason words for a refusal or a GM line: "" when offered
    bool IsClassOffered(MWClassId cls) const { return GetClassNotOfferedReason(cls).empty(); }
    std::string GetClassNotOfferedReason(MWClassId cls) const;
    // The class's line (mw_class_stage), by step; empty for a class with none or not in the registry.  Frozen at startup: any thread, no lock
    std::vector<MWClassStage> const& GetClassStages(MWClassId cls) const;
    // The class's world handler says it owns the class's progress (MWClassWorldHandler::OwnsClassProgress); false for a world with no handler
    bool IsClassProgressOwnedByWorld(MWClassId cls) const;
    // The class gets a carried class inventory in a slot (MWClassWorldHandler::UsesClassInventory); true for a world with no handler (today's rule)
    bool DoesClassUseClassInventory(MWClassId cls) const;
    // Lane Core C4 step A: MWClassWorldHandler::CanInventoryHoldWorldItem of proto->World's handler; true for a null proto or a world with no
    // handler.  The handlers are frozen at startup (RegisterWorldHandler refuses after BuildClassOwnership): any thread, no lock
    bool CanInventoryHoldWorldItem(Player const* player, ItemTemplate const* proto, uint8 inventory, uint8 placeWorld) const;
    // Chunk W2a (W2.7): MWClassWorldHandler::IsItemHeldByModule of every registered world handler in world order; the first true wins
    bool IsItemHeldByModule(ObjectGuid::LowType characterGuid, ObjectGuid::LowType itemGuid, std::string& where) const;
    // MergedWorlds 29-L C3 (PLAN-29L 2.4): MWClassWorldHandler::IsBreakableControl of every registered world handler in world order; the first
    // true wins (world: its handler's name).  False with no handler: the core test alone (MWAbilityLink::IsBreakableControl runs it first)
    bool IsBreakableControl(Unit const* target, SpellInfo const* partnerSpell, std::string* world = nullptr) const;
    // MergedWorlds 29-L C7: MWClassWorldHandler::IsLinkFreeSpell of every registered world handler in world order (each answers for its own spells
    // only, so this is the owner world's answer); false with no handler
    bool IsLinkFreeSpell(uint32 spellId) const;
    // MergedWorlds 29-L C4b: MWClassWorldHandler::IsCastStoppedByMovement of every registered world handler in world order; the first true wins
    bool IsCastStoppedByMovement(Player const* player, SpellInfo const* spell) const;
    // Rows of mw_class_stage loaded (the startup line and GM .mwclass registry)
    uint32 GetClassStageRowCount() const { return _classStageRows; }

    // Class ownership (DESIGN.md 4.2 invariant I2: ownership is computed, not stored; appendix B.2).  MWClassOwnership.cpp.
    //
    // Startup order: a module registers its world handler and its character-wide skill lines and spells from OnAfterConfigLoad (not on a
    // reload); World::SetInitialWorldSettings then calls BuildClassOwnership once, after the spell store and the SkillLineAbility map, which
    // builds the character-wide sets and Azeroth's handler and freezes all of it.  Registering after that is refused (logged).  Every lookup
    // below reads data that never changes after the build, so any thread may call it with no lock
    void RegisterWorldHandler(uint8 world, MWClassWorldHandler* handler);
    MWClassWorldHandler* GetWorldHandler(uint8 world) const { return _worldHandlers[world]; }   // Non-const for the engine's OnClassActivated / OnClassDeactivated
    // MW-DEV R8a-6 (W7): some registered world handler says CoversGroups (recomputed at each registration, frozen at startup: any thread, no lock).
    // False (every trunk handler): the covered-group code costs this one test
    bool HasCoveredGroups() const { return _coveredGroups; }
    // Stage 10 chunk 10.1: a world's game form handler (mod-rowow's and mod-cityofheroes' since chunk 10.2), under the same startup rule as the
    // class handlers (refused after BuildClassOwnership)
    void RegisterGameFormHandler(uint8 world, MWGameFormHandler* handler);
    MWGameFormHandler* GetGameFormHandler(uint8 world) const { return _gameFormHandlers[world]; }
    void RegisterCharacterWideSkill(uint32 skillId);
    void RegisterCharacterWideSpell(uint32 spellId);
    void BuildClassOwnership();
    bool IsClassOwnershipBuilt() const { return _ownershipBuilt; }

    // Stage 6 chunk 6.5 (D104, W10): the stock auras that stay with the character through every class switch (Resurrection Sickness, the Deserter
    // marks, the dungeon finder cooldown), the world setting MW.ClassSwitch.KeptAuras read once by BuildClassOwnership (startup, never on a config
    // reload) and named by the Azeroth handler's AddClassSwitchKeptAuras.  Frozen after startup: any thread, no lock
    std::unordered_set<uint32> const& GetConfigKeptAuraSpellIds() const { return _configKeptAuraSpellIds; }
    // Stage 6 chunk 6.5b (D222, the owner's "they should sticky to the primary"): the penalties that stay with the PRIMARY class, the world setting
    // MW.ClassSwitch.PrimaryKeptAuras read once by BuildClassOwnership (a spell also in MW.ClassSwitch.KeptAuras is left out: it is kept through everything).  On
    // through a change of the Secondary; at a change of the Primary parked with the outgoing Primary alone (MW_COMBO_PRIMARY_ALONE_KEY) and given back when
    // that Primary returns, whatever the Secondary.  Frozen after startup: any thread, no lock
    std::unordered_set<uint32> const& GetConfigPrimaryKeptAuraSpellIds() const { return _configPrimaryKeptAuraSpellIds; }

    // Stage 6 chunk 6.5b (D221, TODO T110 a): the skill lines whose TRAINED value is the character's: Defense, Unarmed and the weapon lines (SkillLine.dbc
    // category weapon), not Dual Wield (a proficiency, always at its maximum).  Such a line is still owned and parked by its classes; wherever it is
    // live its trained value is at least the greatest the character holds for it in any row (Player::GetParkedSkillBest), held by the level as every
    // line that goes by level is (chunk 6.5).  Built once by BuildClassOwnership, frozen after: any thread, no lock.  The list is the comma list of the
    // same ids, for the switch's FIND_IN_SET
    bool IsCharacterTrainedSkill(uint32 skillId) const { return _characterTrainedSkills.count(skillId) != 0; }
    std::string const& GetCharacterTrainedSkillList() const { return _characterTrainedSkillList; }

    // Character-wide: never parked with a class (professions, riding, mounts, companions, racials, languages, weapon and armor skills and
    // what modules register).  The reasons are MWCharacterWideReason bits, 0 for a spell or skill that is not character-wide
    uint32 GetCharacterWideSpellReasons(uint32 spellId) const;
    uint32 GetCharacterWideSkillReasons(uint32 skillId) const;
    bool IsCharacterWideSpell(uint32 spellId) const { return GetCharacterWideSpellReasons(spellId) != 0; }
    bool IsCharacterWideSkill(uint32 skillId) const { return GetCharacterWideSkillReasons(skillId) != 0; }
    // A spell that teaches a profession or riding or belongs to one (recipes, gathering): the PROFESSION reason
    bool IsProfessionOrRidingSpell(uint32 spellId) const { return (GetCharacterWideSpellReasons(spellId) & MW_CHARACTER_WIDE_PROFESSION) != 0; }

    // Whether a class owns a spell or a skill line: its world handler's answer, and false for anything character-wide (character-wide wins;
    // a handler's own answer stays available through GetWorldHandler) or for a class of a world with no handler.  27-T1 (D1064): a spell a
    // world-class (type 4) trainer of the class sells is owned by it as well, with or without a handler (IsTrainerOwnedSpell).  Every caller
    // (GetOwnersAmong, GetSpellOwners, Player::IsSpellSkillValidFor, the gate's rule 2, the class switch, pets) sees it through here
    bool ClassOwnsSpell(MWClassId cls, uint32 spellId) const;
    // Chunk 24-P1b (TODO T312): the owning class a world module names for a pet no seated class's ClassOwnsSpell claims (MWClassWorldHandler::
    // GetPetOwnerClass).  Asks the handler of each world that has a seated class, once per world, in slot order (Primary, Secondary, Bonus); the
    // first answer that is set, of that handler's world and a class seated now wins, else none.  Memory only: the player's map thread
    MWClassId GetPetOwnerClass(Player const* player, uint32 spellId, uint32 creatureEntry) const;
    // 27-T1 (D1064): whether a world-class trainer of the class sells the spell (for a LEARN_SPELL wrapper row, the spells it teaches).  Built once by
    // BuildClassOwnership from ObjectMgr::GetWorldClassTrainers() and frozen: a `.reload trainer` does not change it (restart after editing type-4
    // rows).  Character-wide spells are never trainer-owned.  Any thread, no lock
    bool IsTrainerOwnedSpell(MWClassId cls, uint32 spellId) const;
    // 27-T1 (D1064): how many world-class trainers BuildClassOwnership found (for ObjectMgr::LoadTrainers' reload warning)
    uint32 GetStartupWorldClassTrainerCount() const { return _worldClassTrainerCount; }
    bool ClassOwnsSkill(MWClassId cls, uint32 skillId) const;
    // Of the given classes (a character's active ones), those that own the spell or skill, in the given order; empty if none does
    std::vector<MWClassId> GetOwnersAmong(std::vector<MWClassId> const& classes, uint32 spellId) const;
    std::vector<MWClassId> GetSkillOwnersAmong(std::vector<MWClassId> const& classes, uint32 skillId) const;
    // Of every class of the registry
    std::vector<MWClassId> GetSpellOwners(uint32 spellId) const { return GetOwnersAmong(_classIds, spellId); }
    std::vector<MWClassId> GetSkillOwners(uint32 skillId) const { return GetSkillOwnersAmong(_classIds, skillId); }
    // Stage 8 chunk 8.1 (research 12 section 4.2, the proficiency rule of a class's slot): whether a class can have a proficiency line, by its world
    // handler's OWN answer (weapon and armor lines are character-wide, so ClassOwnsSkill above is false for them): the class owns the line, or no
    // class of its world owns it at all (Cloth, Defense, Unarmed: a line every class may have).  True for a class of a world with no handler
    bool CanClassHaveSkill(MWClassId cls, uint32 skillId) const;

    // Stage 6 chunk 6.1: the class-spell registry (MWClassOwnership.cpp; research 11 section 3.2).  Thread safety, the rule class ownership follows: a
    // world module registers its rows from OnAfterConfigLoad (the startup thread, before the world runs; never on a reload), and BuildClassSpellLevels
    // runs once on the same thread in World::SetInitialWorldSettings, straight after BuildClassOwnership.  Nothing writes the registry after that
    // (a registration then is refused and logged), and every reader (GM commands on the world thread, a player's own thread from chunk 6.2) comes
    // after the world started, so every lookup below reads frozen data with no lock.
    //
    // A row for a class and spell that already has one keeps the lower level and joins the flags.  A level of 0 is kept as 1 (from the start).
    // classId is the class's id in its world (mw_class.class_id)
    void RegisterClassSpellLevel(uint8 world, uint16 classId, uint32 spellId, uint8 level, uint8 flags);
    // Closes the registry and works out each spell's gate (research 11 section 3.2): a spell is GATED when it has a level row, its spell exists, and
    // none of MWClassSpellGateRefusal's rules refuses it.  Logs the totals by world, the gated count and the refused spells by reason
    void BuildClassSpellLevels();
    bool IsClassSpellLevelsBuilt() const { return _classSpellLevelsBuilt; }
    // The three questions (the third, the state for a player, is Player::GetClassSpellState):
    // the level rows of a spell (null: none), in registration order of their classes; and one class's level row for it (0: none)
    std::vector<MWClassSpellLevel> const* GetClassSpellLevels(uint32 spellId) const;
    uint8 GetClassSpellLevel(MWClassId cls, uint32 spellId) const;
    // Whether the level rows decide a spell, and if not why: 0 for a gated spell, else MWClassSpellGateRefusal bits (NO_ROWS for a spell with none)
    uint32 GetClassSpellGateRefusal(uint32 spellId) const;
    bool IsGatedSpell(uint32 spellId) const { return GetClassSpellGateRefusal(spellId) == 0; }
    // Every spell with rows (for the coverage command and the log)
    std::unordered_map<uint32, std::vector<MWClassSpellLevel>> const& GetAllClassSpellLevels() const { return _classSpellLevels; }
    MWClassSpellLevelTotals const& GetClassSpellLevelTotals() const { return _classSpellLevelTotals; }
    // Words for a refusal mask ("an owner without a level row, teaches a skill line") and for a row's flags ("item, auto")
    static std::string GetClassSpellGateRefusalText(uint32 refusal);
    static std::string GetClassSpellLevelFlagsText(uint8 flags);

private:
    static uint32 MakeBonusRuleKey(uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld)
    {
        return (uint32(primaryWorld) << 24) | (uint32(primaryClass) << 8) | secondaryWorld;
    }

    std::unordered_map<uint32, MWClassInfo> _classes;   // By MWClassId::Packed
    std::unordered_map<uint8, MWWorldInfo> _worlds;
    uint8 _worldMaxLevelOverrides[16] = { };            // MW.World.<id>.MaxLevel by world id (MAX_MAP_WORLDS), 0: not set

    std::map<uint32, MWClassId> _bonusRules;           // By MakeBonusRuleKey
    // Stage 10 chunk 10.7: mw_world_rule by (world << 8 | plane), the derived rules included; loaded with the registry, never changed after
    std::map<uint16, MWWorldRule> _worldRules;
    uint8 _playerRequestLevel = 0;                      // MW.ClassSwitch.PlayerRequests (LoadClassSwitchSettings)
    static constexpr uint8 MAX_MW_PLAYER_REQUEST_WORLDS = 16;   // MAX_MAP_WORLDS (static_assert in LoadClassSwitchSettings)
    uint8 _playerRequestLevels[MAX_MW_PLAYER_REQUEST_WORLDS] = {};   // MW.ClassSwitch.PlayerRequests.<world>, resolved (the global when not set)
    uint32 _playerRequestSpell = 86921;                 // MW.ClassSwitch.PlayerRequestSpell
    mutable std::shared_mutex _bonusRuleMutex;

    std::vector<InfoLineProvider> _infoLineProviders;

    std::vector<MWClassId> _classIds;

    uint32 _classStageRows = 0;

    // Ownership: written at startup only (registration, then BuildClassOwnership), read lock free after
    MWClassWorldHandler* _worldHandlers[256] = { };
    MWGameFormHandler* _gameFormHandlers[256] = { };    // Stage 10 chunk 10.1: the same rule
    bool _coveredGroups = false;                        // MW-DEV R8a-6 (W7): HasCoveredGroups, the same rule
    std::set<uint32> _registeredCharacterWideSkills;
    std::set<uint32> _registeredCharacterWideSpells;
    std::unordered_map<uint32, uint32> _characterWideSpellReasons;      // Spell -> MWCharacterWideReason bits
    std::unordered_map<uint32, uint32> _characterWideSkillReasons;      // Skill line -> MWCharacterWideReason bits
    bool _ownershipBuilt = false;
    std::unordered_set<uint32> _configKeptAuraSpellIds;     // MW.ClassSwitch.KeptAuras (stage 6 chunk 6.5), read once by BuildClassOwnership
    std::unordered_set<uint32> _configPrimaryKeptAuraSpellIds;  // MW.ClassSwitch.PrimaryKeptAuras (stage 6 chunk 6.5b), read once by BuildClassOwnership
    std::unordered_set<uint32> _characterTrainedSkills;     // Stage 6 chunk 6.5b (D221): built once by BuildClassOwnership
    std::string _characterTrainedSkillList;

    // Stage 6 chunk 6.1: the class-spell registry, written at startup only (registration, then BuildClassSpellLevels), read lock free after
    std::unordered_map<uint32, std::vector<MWClassSpellLevel>> _classSpellLevels;  // Spell -> its level rows
    std::unordered_map<uint32, uint32> _classSpellGateRefusals;                     // Spell with rows -> MWClassSpellGateRefusal bits (0: gated)
    MWClassSpellLevelTotals _classSpellLevelTotals;
    bool _classSpellLevelsBuilt = false;

    // 27-T1 (D1064): world-class trainers' spells -> the classes whose trainers sell them; its own copy of spell ids (no pointer into ObjectMgr), built
    // once by BuildClassOwnership (BuildWorldClassTrainerOwnership) and read lock free after.  Empty with no type-4 rows, the fast path of ClassOwnsSpell
    std::unordered_map<uint32, std::vector<MWClassId>> _trainerSpellOwners;
    uint32 _worldClassTrainerCount = 0;
    void BuildWorldClassTrainerOwnership();
    // 27-T1 (D1063's reach): after BuildClassSpellLevels, logs how many trainers of types 0-3 sell a gated spell (or teach one through a wrapper)
    void LogTrainersSellingGatedSpells() const;
};

#define sMWClassMgr MWClassMgr::instance()

#endif
