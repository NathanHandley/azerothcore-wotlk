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

#ifndef AZEROTHCORE_PET_DEFINES_H
#define AZEROTHCORE_PET_DEFINES_H

#include "Define.h"
#include "Errors.h"
#include "Optional.h"
#include <array>
#include <string>
#include <vector>
#include <numbers>

enum ReactStates : uint8;

enum PetType : uint8
{
    SUMMON_PET                  = 0,
    HUNTER_PET                  = 1,
    MAX_PET_TYPE                = 4
};

constexpr auto MAX_PET_STABLES = 4;

// MergedWorlds 24-P3 (spec 3.1, Rev 0 section 3): a class pet's bucket, its owning class: 0-2 the seat (Primary, Secondary, Bonus), 3 the
// character bucket (no seated class owns it).  Player::m_mwClassPets holds one live class pet per bucket
constexpr uint8 MW_PET_BUCKET_CHARACTER = 3;
constexpr uint8 MAX_MW_PET_BUCKETS = 4;
constexpr uint8 MW_PET_BUCKET_MASK_ALL = (1 << MAX_MW_PET_BUCKETS) - 1;    // 24-P3b: every bucket (RemoveClassPetsOfBuckets)

// MergedWorlds 24-P3c (BUILD-PLAN-24P3c D.2; R1 D.2): 0x568 SMSG_MW_CLASS_PETS.  u8 version, u8 entrySize, u8 count; per entry u64 guid, u8 kind,
// u8 flags, u8 seat, u8 world, u32 classKey, u32 entry (20 bytes; a reader skips entry bytes past what it knows)
constexpr uint8 MW_CLASS_PETS_VERSION = 1;
constexpr uint8 MW_CLASS_PETS_ENTRY_SIZE = 20;
constexpr uint8 MW_CLASS_PETS_MAX_LISTED_GUARDIANS = 12;    // kind 2 entries at most (8k C2); with at most 4 class pets, 16 entries in all
constexpr uint8 MW_CLASS_PETS_SEAT_NONE = 255;              // the seat of a kind 2 entry
enum MWClassPetsKind : uint8
{
    MW_CLASS_PETS_KIND_CLASS_PET        = 1,
    MW_CLASS_PETS_KIND_MODULE_GUARDIAN  = 2     // 8k C2: a module guardian whose row has MW_MODULE_GUARDIAN_LISTED
};
enum MWClassPetsFlag : uint8
{
    MW_CLASS_PETS_FLAG_FOCUSED          = 0x01,
    MW_CLASS_PETS_FLAG_HELD             = 0x02,
    MW_CLASS_PETS_FLAG_DEAD             = 0x04,
    MW_CLASS_PETS_FLAG_PERMANENT        = 0x08, // Pet::IsPermanentPetFor
    MW_CLASS_PETS_FLAG_TEMPORARY        = 0x10  // a summon with a duration
};

// MergedWorlds 24-P3c (D.3): Player::RequestClassPetFocus's answer (0x569 CMSG_MW_PET_FOCUS and GM .mwpet focus)
enum MWClassPetFocusResult : uint8
{
    MW_CLASS_PET_FOCUS_OK               = 0,
    MW_CLASS_PET_FOCUS_DISABLED         = 1,    // MW.ClassPets.Enable 0
    MW_CLASS_PET_FOCUS_NOT_IN_WORLD     = 2,    // not in world, or in a teleport
    MW_CLASS_PET_FOCUS_NOT_CLASS_PET    = 3,    // no live class pet of the player
    MW_CLASS_PET_FOCUS_MODULE_GUARDIAN  = 4,    // a module guardian (kind 2): never focused
    MW_CLASS_PET_FOCUS_CHARMED          = 5,    // a charm holds the bar (Lane Core Q-L)
    MW_CLASS_PET_FOCUS_ALREADY_FOCUSED  = 6,
    MW_CLASS_PET_FOCUS_FAILED           = 7     // SetFocusedPet refused (the focused pet cannot be held, review P3a-3)
};

// stored in character_pet.slot
enum PetSaveMode : int8
{
    PET_SAVE_AS_DELETED         = -1,                        // not saved in fact
    PET_SAVE_AS_CURRENT         =  0,                        // in current slot (with player)
    PET_SAVE_FIRST_STABLE_SLOT  =  1,
    PET_SAVE_LAST_STABLE_SLOT   =  MAX_PET_STABLES,          // last in DB stable slot index (including), all higher have same meaning as PET_SAVE_NOT_IN_SLOT
    PET_SAVE_NOT_IN_SLOT        =  100,                      // for avoid conflict with stable size grow will use 100
    // MergedWorlds 24-P3 (spec 3.2, THREAD 3): a held class pet, out with its class but not focused.  A value of the column and a
    // Pet::GetLoadPetInfo "found in" answer only, never a mode passed to SavePetToDB (SavePetToDB(PET_SAVE_AS_CURRENT) writes it for a held pet)
    PET_SAVE_AS_CLASS_CURRENT   =  101
};

enum HappinessState
{
    UNHAPPY                     = 1,
    CONTENT                     = 2,
    HAPPY                       = 3
};

enum PetSpellState
{
    PETSPELL_UNCHANGED          = 0,
    PETSPELL_CHANGED            = 1,
    PETSPELL_NEW                = 2,
    PETSPELL_REMOVED            = 3
};

enum PetSpellType
{
    PETSPELL_NORMAL             = 0,
    PETSPELL_FAMILY             = 1,
    PETSPELL_TALENT             = 2
};

enum ActionFeedback
{
    FEEDBACK_NONE               = 0,
    FEEDBACK_PET_DEAD           = 1,
    FEEDBACK_NOTHING_TO_ATT     = 2,
    FEEDBACK_CANT_ATT_TARGET    = 3
};

enum PetAction : int32
{
    PET_ACTION_SPECIAL_SPELL    = 0,
    PET_ACTION_ATTACK           = 1
};

enum PetLoadState
{
    PET_LOAD_OK                 = 0,
    PET_LOAD_NO_RESULT          = 1,
    PET_LOAD_ERROR              = 2
};

enum NPCEntries
{
    // Warlock
    NPC_INFERNAL                = 89,
    NPC_IMP                     = 416,
    NPC_FELHUNTER               = 417,
    NPC_VOIDWALKER              = 1860,
    NPC_SUCCUBUS                = 1863,
    NPC_DOOMGUARD               = 11859,
    NPC_FELGUARD                = 17252,
    NPC_EYE_OF_KILROGG          = 4277,

    // Mage
    NPC_WATER_ELEMENTAL_TEMP    = 510,
    NPC_MIRROR_IMAGE            = 31216,
    NPC_WATER_ELEMENTAL_PERM    = 37994,

    // Druid
    NPC_TREANT                  = 1964,

    // Priest
    NPC_SHADOWFIEND             = 19668,

    // Shaman
    NPC_FIRE_ELEMENTAL          = 15438,
    NPC_EARTH_ELEMENTAL         = 15352,
    NPC_FERAL_SPIRIT            = 29264,

    // Death Knight
    NPC_RISEN_GHOUL             = 26125,
    NPC_BLOODWORM               = 28017,
    NPC_ARMY_OF_THE_DEAD        = 24207,
    NPC_EBON_GARGOYLE           = 27829,

    // Hunter
    NPC_VENOMOUS_SNAKE          = 19833,
    NPC_VIPER                   = 19921,

    // Generic
    NPC_GENERIC_IMP             = 12922,
    NPC_GENERIC_VOIDWALKER      = 8996
};

enum PetScalingSpells
{
    SPELL_PET_AVOIDANCE                 = 32233,
    SPELL_PET_SCALING_MASTER_03         = 67557, // Serverside - Pet Scaling - Master Spell 03 - Intellect, Spirit, Resilience
    SPELL_PET_SCALING_MASTER_06         = 67561, // Serverside - Pet Scaling - Master Spell 06 - Spell Hit, Expertise, Spell Penetration

    // Hunter
    SPELL_HUNTER_PET_SCALING_01         = 34902,
    SPELL_HUNTER_PET_SCALING_02         = 34903,
    SPELL_HUNTER_PET_SCALING_03         = 34904,
    SPELL_HUNTER_PET_SCALING_04         = 61017, // Hit / Expertise

    // Warlock
    SPELL_WARLOCK_PET_SCALING_01        = 34947,
    SPELL_WARLOCK_PET_SCALING_02        = 34956,
    SPELL_WARLOCK_PET_SCALING_03        = 34957,
    SPELL_WARLOCK_PET_SCALING_04        = 34958,
    SPELL_WARLOCK_PET_SCALING_05        = 61013, // Hit / Expertise
    SPELL_GLYPH_OF_FELGUARD             = 56246,
    SPELL_GLYPH_OF_VOIDWALKER           = 56247,
    SPELL_INFERNAL_SCALING_01           = 36186,
    SPELL_INFERNAL_SCALING_02           = 36188,
    SPELL_INFERNAL_SCALING_03           = 36189,
    SPELL_INFERNAL_SCALING_04           = 36190,
    SPELL_RITUAL_ENSLAVEMENT            = 22987,

    // Shaman
    SPELL_FERAL_SPIRIT_SPIRIT_HUNT      = 58877,
    SPELL_FERAL_SPIRIT_SCALING_01       = 35674,
    SPELL_FERAL_SPIRIT_SCALING_02       = 35675,
    SPELL_FERAL_SPIRIT_SCALING_03       = 35676,
    SPELL_FIRE_ELEMENTAL_SCALING_01     = 35665,
    SPELL_FIRE_ELEMENTAL_SCALING_02     = 35666,
    SPELL_FIRE_ELEMENTAL_SCALING_03     = 35667,
    SPELL_FIRE_ELEMENTAL_SCALING_04     = 35668,
    SPELL_EARTH_ELEMENTAL_SCALING_01    = 65225,
    SPELL_EARTH_ELEMENTAL_SCALING_02    = 65226,
    SPELL_EARTH_ELEMENTAL_SCALING_03    = 65227,
    SPELL_EARTH_ELEMENTAL_SCALING_04    = 65228,
    SPELL_ORC_RACIAL_COMMAND_SHAMAN     = 65223,

    // Priest
    SPELL_SHADOWFIEND_SCALING_01        = 35661,
    SPELL_SHADOWFIEND_SCALING_02        = 35662,
    SPELL_SHADOWFIEND_SCALING_03        = 35663,
    SPELL_SHADOWFIEND_SCALING_04        = 35664,

    // Druid
    SPELL_TREANT_SCALING_01             = 35669,
    SPELL_TREANT_SCALING_02             = 35670,
    SPELL_TREANT_SCALING_03             = 35671,
    SPELL_TREANT_SCALING_04             = 35672,

    // Mage
    SPELL_MAGE_PET_SCALING_01           = 35657,
    SPELL_MAGE_PET_SCALING_02           = 35658,
    SPELL_MAGE_PET_SCALING_03           = 35659,
    SPELL_MAGE_PET_SCALING_04           = 35660,

    // Death Knight
    SPELL_ORC_RACIAL_COMMAND_DK         = 65221,
    SPELL_NIGHT_OF_THE_DEAD_AVOIDANCE   = 62137,
    SPELL_DK_PET_SCALING_01             = 54566,
    SPELL_DK_PET_SCALING_02             = 51996,
    SPELL_DK_PET_SCALING_03             = 61697,
    SPELL_DK_AVOIDANCE                  = 65220,
    SPELL_DK_ARMY_OF_THE_DEAD_PASSIVE   = 49040,
    SPELL_SUMMON_HEAL                   = 36492, // Serverside - Summon Heal
    SPELL_RISEN_GHOUL_SELF_STUN         = 47466,
};

constexpr float PET_FOLLOW_DIST = 2.0f;
constexpr float PET_FOLLOW_ANGLE = std::numbers::pi_v<float> / 2;
constexpr float MINI_PET_SUMMON_ANGLE = std::numbers::pi_v<float> / 4;
constexpr float MINI_PET_FOLLOW_ANGLE = std::numbers::pi_v<float>;

class PetStable
{
public:
    struct PetInfo
    {
        PetInfo() { }

        std::string Name;
        std::string ActionBar;
        uint32 PetNumber = 0;
        uint32 CreatureId = 0;
        uint32 DisplayId = 0;
        uint32 Experience = 0;
        uint32 Health = 0;
        uint32 Mana = 0;
        uint32 Happiness = 0;
        uint32 LastSaveTime = 0;
        uint32 CreatedBySpellId = 0;
        uint8 Level = 0;
        ReactStates ReactState = ReactStates(0);
        PetType Type = MAX_PET_TYPE;
        bool WasRenamed = false;
        uint8 MWWorld = 0xFF;           // MergedWorlds class system: the class that owns the pet (character_pet.mw_world, mw_class_key); 0xFF none yet
        uint32 MWClassKey = 0;
        // MergedWorlds 24-P3 (Rev 1 C.1, Q-T): memory only.  A second slot-0 row read by _LoadPetStable (a crash between two saves) waits in
        // ClassPets with this set; Player::LoadPet decides which of the two is focused once the class set is loaded
        bool WasCurrent = false;
    };

    Optional<PetInfo> CurrentPet;                                   // PET_SAVE_AS_CURRENT
    std::array<Optional<PetInfo>, MAX_PET_STABLES> StabledPets;     // PET_SAVE_FIRST_STABLE_SLOT - PET_SAVE_LAST_STABLE_SLOT
    uint32 MaxStabledPets = 0;
    std::vector<PetInfo> UnslottedPets;                             // PET_SAVE_NOT_IN_SLOT
    // MergedWorlds 24-P3 (Rev 1 C.1; SHARED "Class pets (24-P3)"): the held class pets' rows (PET_SAVE_AS_CLASS_CURRENT, slot 101), at most one per
    // bucket, plus a second slot-0 row until Player::LoadPet decides (PetInfo::WasCurrent).  Never in UnslottedPets, so GetUnslottedHunterPet is
    // unchanged.  The player's map thread, or the world thread while every map is idle (THREAD R-T1 as amended); at login, _LoadPetStable
    std::vector<PetInfo> ClassPets;

    // MergedWorlds 24-P3: the ClassPets row of this pet number, or null
    [[nodiscard]] PetInfo* FindClassPet(uint32 petNumber)
    {
        for (PetInfo& pet : ClassPets)
            if (pet.PetNumber == petNumber)
                return &pet;
        return nullptr;
    }

    // MergedWorlds chunk 24-P3 row 13 (Q-E): the one HUNTER_PET among the unslotted rows, when exactly one exists.  Stock asked for exactly one
    // unslotted row of any type, but a character seated Hunter and Warlock (or with an EQ pet class) keeps its dismissed demon's slot-100 row
    // beside the hunter pet's, and then the hunter lost Call Pet and the stable.  Two or more hunter rows still give none, as stock's test did
    [[nodiscard]] PetInfo const* GetUnslottedHunterPet() const
    {
        PetInfo const* hunterPet = nullptr;
        for (PetInfo const& pet : UnslottedPets)
        {
            if (pet.Type != HUNTER_PET)
                continue;

            if (hunterPet)
                return nullptr;

            hunterPet = &pet;
        }

        return hunterPet;
    }

    // MergedWorlds chunk 24-P3 row 13 (Q-E): any unslotted HUNTER_PET row (the stable handlers' refusal when GetUnslottedHunterPet gives none:
    // a non-hunter row no longer blocks the hunter's stable)
    [[nodiscard]] bool HasUnslottedHunterPets() const
    {
        for (PetInfo const& pet : UnslottedPets)
            if (pet.Type == HUNTER_PET)
                return true;

        return false;
    }

    // MergedWorlds chunk 24-P3 row 13 (Q-E): moves the unslotted hunter pet (GetUnslottedHunterPet, which the caller has found set) out of
    // UnslottedPets.  Stock moved UnslottedPets.back(), its only row; beside a demon's row that could be the demon
    PetInfo TakeUnslottedHunterPet()
    {
        PetInfo const* hunterPet = GetUnslottedHunterPet();
        ASSERT(hunterPet);
        auto itr = UnslottedPets.begin() + (hunterPet - UnslottedPets.data());
        PetInfo taken = std::move(*itr);
        UnslottedPets.erase(itr);
        return taken;
    }
};

#endif
