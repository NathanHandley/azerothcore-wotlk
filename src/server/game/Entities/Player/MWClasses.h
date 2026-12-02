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
#include <map>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

class Player;

// MergedWorlds class system (MW-DEV, E:\MW\SHARED.md section 11; design MWDevNotes\DESIGN.md sections 3 and 4).  Every character has a Primary
// class (required), a Secondary class (optional) and a Bonus class (derived from the two by rules the owning modules register), each a class of
// any world, plus a Role and an Alignment.  A class is (world, class id) in the map-world numbering of MWWorlds.h; its record on a character is
// keyed (world, class key), the key being the class id for WoW and EverQuest classes.
//
// This header holds the static registry (MWClassMgr: the world DB's mw_world and mw_class, and the bonus rules) and the per-character set the
// Player owns (MWClassSet).  Stage 2a: the set is loaded, kept in step with mod-everquest's secondary class, saved and sent to the client
// (SMSG_MW_CLASS_SET); nothing decides gameplay from it yet.

#define MW_CLASS_WORLD_NONE         0xFF    // A slot that holds no class (and mw_character.secondary_world of none)
#define MW_CLASS_SET_PACKET_VERSION 1       // SMSG_MW_CLASS_SET's first byte
#define MW_CLASS_NAME_MAX_BYTES     127     // The client drops a class set packet with a longer name

enum MWClassSlot : uint8
{
    MW_CLASS_SLOT_PRIMARY       = 0,
    MW_CLASS_SLOT_SECONDARY     = 1,
    MW_CLASS_SLOT_BONUS         = 2,
    MAX_MW_CLASS_SLOTS          = 3
};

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

// mw_character.flags
enum MWCharacterFlags : uint32
{
    MW_CHARACTER_FLAG_BOOTSTRAPPED_FROM_LEGACY  = 0x00000001    // The row was made at a login from the character's pre-rewrite classes
};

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

// One mw_class row
struct MWClassInfo
{
    uint8 World = 0;
    uint16 ClassId = 0;
    std::string Name;
    std::string Token;
    uint32 Flags = 0;
    uint8 GenderMask = 3;           // 1 male, 2 female
    uint32 RoleMask = 0xFFFFFFFF;
    uint8 AlignmentMask = 0xFF;
    uint8 PowerMask = 0;            // Bit = Powers index
    uint8 MaxLevel = 0;             // 0: the world's
    uint8 StandinWowClass = 0;      // The class byte when this class is a Primary and not a WoW class
    uint8 StatWowClass = 0;         // Whose level stats it uses
};

// One mw_world row
struct MWWorldInfo
{
    uint8 World = 0;
    std::string Name;
    uint8 MaxLevel = 0;
};

// A class slot on a character (DESIGN.md 4.3).  realLevel and level are the character's level in stage 2a
struct MWActiveClass
{
    MWClassId cls;
    uint32 key = 0;                     // The record's class key (mw_character_class.class_key); the class id for WoW and EverQuest
    uint8 realLevel = 0;
    uint8 level = 0;                    // Effective level, never above realLevel
    MWClassInfo const* info = nullptr;  // The registry's row, null for a class the registry does not know

    bool IsSet() const { return cls.IsSet(); }
};

// The class rows a character has in mw_character_class, as loaded (stage 2a shows them in .mwclass info; nothing else reads them yet)
struct MWClassRecordRow
{
    uint8 world = 0;
    uint32 key = 0;
    uint16 classId = 0;
    uint8 level = 0;
    uint32 xp = 0;
};

// What a Player holds (Player::GetClassSet).  Written only by the Player's setters, on the player's map thread or, while the player is not in
// a map (the login load, a GM command), from the world thread while the maps are not updating
struct MWClassSet
{
    MWActiveClass slots[MAX_MW_CLASS_SLOTS];
    uint8 role = MW_ROLE_UNSET;
    uint8 alignment = MW_ALIGNMENT_UNSET;
    uint8 activeInventory = 0;
    uint32 flags = 0;                   // MWCharacterFlags

    // Cached from the slots by Player::_RecomputeClassSet
    uint32 activeWowClassMask = 0;      // Bit (class - 1) of each active WoW class (a stand-in byte never counts)
    uint32 activePowerMask = 0;         // The active classes' power_mask bits
    uint32 activeWorldMask = 0;         // Bit world of each active class's world

    std::vector<MWClassRecordRow> records;

    bool loaded = false;                // False until Player::_LoadClassSet ran (a character being created has no set; the first login makes it)
    bool dirty = false;                 // mw_character differs from memory
    uint8 lastSentLevel = 0;            // The level the client was last told, to send again when it changes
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
    // The class's name ("Warrior", "Shadow Knight"), "Unknown" for a class the registry does not know
    std::string GetClassName(MWClassId cls) const;

    // Bonus rules (DESIGN.md 3.5): a Primary of (primaryWorld, primaryClass) with a Secondary of any class of secondaryWorld gives the Bonus
    // (bonusWorld, bonusClass), unless that equals the Secondary.  Written at startup (and a module's reload) by the owning module, under the
    // shared mutex; lookups take the shared lock.  ClearBonusRules removes the rules whose Bonus is of that world
    void RegisterBonusRule(uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld, uint8 bonusWorld, uint16 bonusClass);
    void ClearBonusRules(uint8 bonusWorld);
    MWClassId GetBonusClass(MWClassId primary, MWClassId secondary) const;
    uint32 GetBonusRuleCount() const;

    // Lines a module adds to GM .mwclass info (mod-everquest: the legacy secondary class beside the record's).  Registered from a module's
    // script loader (startup, one thread) and only read after, so no lock.  Called on the thread that runs the command
    typedef void (*InfoLineProvider)(Player* player, std::vector<std::string>& lines);
    void RegisterInfoLineProvider(InfoLineProvider provider);
    std::vector<InfoLineProvider> const& GetInfoLineProviders() const { return _infoLineProviders; }

private:
    static uint32 MakeBonusRuleKey(uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld)
    {
        return (uint32(primaryWorld) << 24) | (uint32(primaryClass) << 8) | secondaryWorld;
    }

    std::unordered_map<uint32, MWClassInfo> _classes;   // By MWClassId::Packed
    std::unordered_map<uint8, MWWorldInfo> _worlds;

    std::map<uint32, MWClassId> _bonusRules;            // By MakeBonusRuleKey
    mutable std::shared_mutex _bonusRuleMutex;

    std::vector<InfoLineProvider> _infoLineProviders;
};

#define sMWClassMgr MWClassMgr::instance()

#endif
