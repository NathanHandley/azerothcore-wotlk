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

#ifndef AZEROTHCORE_PET_H
#define AZEROTHCORE_PET_H

#include "CharmInfo.h"
#include "PetDefines.h"
#include "TemporarySummon.h"

constexpr auto PET_LOSE_HAPPINES_INTERVAL = 7500;
constexpr auto HAPPINESS_LEVEL_SIZE = 333000;

struct PetSpell
{
    ActiveStates active;
    PetSpellState state;
    PetSpellType type;
};

typedef std::unordered_map<uint32, PetSpell> PetSpellMap;
typedef std::vector<uint32> AutoSpellList;

class Player;

class Pet : public Guardian
{
public:
    explicit Pet(Player* owner, PetType type = MAX_PET_TYPE);
    ~Pet() override = default;

    void AddToWorld() override;
    void RemoveFromWorld() override;

    float GetNativeObjectScale() const override;
    void SetDisplayId(uint32 modelId, float displayScale = 1.f) override;

    PetType getPetType() const { return m_petType; }
    void setPetType(PetType type) { m_petType = type; }
    bool isControlled() const { return getPetType() == SUMMON_PET || getPetType() == HUNTER_PET; }
    bool isTemporarySummoned() const { return m_duration > 0ms; }

    // MergedWorlds chunk 24-P1 (D990): also true for a SUMMON_PET owned by a seated non-Azeroth class
    bool IsPermanentPetFor(Player* owner) const;              // pet have tab in character windows and set UNIT_FIELD_PETNUMBER

    bool Create(ObjectGuid::LowType guidlow, Map* map, uint32 phaseMask, uint32 Entry, uint32 pet_number);
    bool CreateBaseAtCreature(Creature* creature);
    bool CreateBaseAtCreatureInfo(CreatureTemplate const* cinfo, Unit* owner);
    bool CreateBaseAtTamed(CreatureTemplate const* cinfo, Map* map, uint32 phaseMask);
    // MergedWorlds 24-P3 (review P3a-1): classPetOwner given (and MW.ClassPets.Enable on), a call pet (no entry, no number) is looked for in the
    // bucket callPetSpellId takes only
    static std::pair<PetStable::PetInfo const*, PetSaveMode> GetLoadPetInfo(PetStable const& stable, uint32 petEntry, uint32 petnumber, bool current,
        Player const* classPetOwner = nullptr, uint32 callPetSpellId = 0);
    // MergedWorlds 24-P3 (Rev 1 C.3): held loads the pet as a held class pet (a slot-101 row at login or at a resummon): it never takes the pet slot,
    // UNIT_FIELD_SUMMON or the bar, and its PetInfo stays in PetStable::ClassPets.  Pass current = true with it
    bool LoadPetFromDB(Player* owner, uint32 petEntry, uint32 petnumber, bool current, uint32 healthPct = 0, bool fullMana = false, bool held = false);
    bool isBeingLoaded() const override { return m_loading; }
    void SavePetToDB(PetSaveMode mode);
    // MergedWorlds 24-P3 (Rev 1 D.5, Q-J): the same save, its statements appended to the caller's transaction (one commit for a focus change's two
    // saves).  The one-argument form keeps stock's own two commits
    void SavePetToDB(PetSaveMode mode, CharacterDatabaseTransaction trans);
    void FillPetInfo(PetStable::PetInfo* petInfo) const;
    void Remove(PetSaveMode mode, bool returnreagent = false);
    static void DeleteFromDB(ObjectGuid::LowType guidlow);

    void setDeathState(DeathState s, bool despawn = false) override;                   // overwrite virtual Creature::setDeathState and Unit::setDeathState
    void Update(uint32 diff) override;                           // overwrite virtual Creature::Update and Unit::Update

    uint8 GetPetAutoSpellSize() const override { return m_autospells.size(); }
    uint32 GetPetAutoSpellOnPos(uint8 pos) const override
    {
        if (pos >= m_autospells.size())
            return 0;
        else
            return m_autospells[pos];
    }

    void LoseHappiness();
    HappinessState GetHappinessState();
    void GivePetXP(uint32 xp);
    void GivePetLevel(uint8 level);
    void SynchronizeLevelWithOwner();
    bool HaveInDiet(ItemTemplate const* item) const;
    uint32 GetCurrentFoodBenefitLevel(uint32 itemlevel) const;
    void SetDuration(Milliseconds dur) { m_duration = dur; }
    Milliseconds GetDuration() const { return m_duration; }

    void ToggleAutocast(SpellInfo const* spellInfo, bool apply);

    bool HasSpell(uint32 spell) const override;

    void LearnPetPassives();
    void CastPetAuras(bool current);

    void CastWhenWillAvailable(uint32 spellid, Unit* spellTarget, ObjectGuid oldTarget, bool spellIsPositive = false);
    void ClearCastWhenWillAvailable();
    void RemoveSpellCooldown(uint32 spell_id, bool update /* = false */);

    void _SaveSpellCooldowns(CharacterDatabaseTransaction trans);
    void _SaveAuras(CharacterDatabaseTransaction trans);
    void _SaveSpells(CharacterDatabaseTransaction trans);

    void _LoadSpellCooldowns(PreparedQueryResult result);
    void _LoadAuras(PreparedQueryResult result, uint32 timediff);
    void _LoadSpells(PreparedQueryResult result);

    bool addSpell(uint32 spellId, ActiveStates active = ACT_DECIDE, PetSpellState state = PETSPELL_NEW, PetSpellType type = PETSPELL_NORMAL);
    bool learnSpell(uint32 spell_id);
    void learnSpellHighRank(uint32 spellid);
    void InitLevelupSpellsForLevel();
    bool unlearnSpell(uint32 spell_id, bool learn_prev, bool clear_ab = true);
    bool removeSpell(uint32 spell_id, bool learn_prev, bool clear_ab = true);
    void CleanupActionBar();
    std::string GenerateActionBarData() const;

    PetSpellMap     m_spells;
    AutoSpellList   m_autospells;

    void InitPetCreateSpells();

    bool resetTalents();
    static void resetTalentsForAllPetsOf(Player* owner, Pet* online_pet = nullptr);
    void InitTalentForLevel();

    uint8 GetMaxTalentPointsForLevel(uint8 level);
    uint8 GetFreeTalentPoints() { return GetByteValue(UNIT_FIELD_BYTES_1, 1); }
    void SetFreeTalentPoints(uint8 points) { SetByteValue(UNIT_FIELD_BYTES_1, UNIT_BYTES_1_OFFSET_PET_TALENTS, points); }

    uint32  m_usedTalentCount;

    uint64 GetAuraUpdateMaskForRaid() const { return m_auraRaidUpdateMask; }
    void SetAuraUpdateMaskForRaid(uint8 slot) { m_auraRaidUpdateMask |= (uint64(1) << slot); }
    void ResetAuraUpdateMaskForRaid() { m_auraRaidUpdateMask = 0; }

    DeclinedName const* GetDeclinedNames() const { return m_declinedname.get(); }

    bool m_removed; // prevent overwrite pet state in DB at next Pet::Update if pet already removed(saved)

    Player* GetOwner() const;
    void SetLoading(bool load) { m_loading = load; }

    [[nodiscard]] bool HasTempSpell() const { return m_tempspell != 0; }

    std::string GetDebugInfo() const override;

    // MergedWorlds class system (DESIGN.md B.0 ruling 5): the class that owns the pet, written by every save of it (character_pet.mw_world,
    // mw_class_key, with mw_owner).  Loaded with the pet; one never saved under a class takes the owner's active class that owns the spell
    // that made it, else (a tamed pet) an active WoW Hunter.  The player's map thread only
    [[nodiscard]] uint8 GetMWClassWorld() const { return m_mwClassWorld; }
    [[nodiscard]] uint32 GetMWClassKey() const { return m_mwClassKey; }
    // Chunk 24-P1 (D990, C1): the owning class a pet made by spellId would take now, with no Pet needed (the DK exception reads a stable row
    // before Create; .mwpet list shows a row's answer without writing it).  The first seated class (Primary, Secondary, Bonus) whose handler owns
    // the spell, else an active WoW Hunter for a HUNTER_PET, else (chunk 24-P1b, TODO T312) the seated class a world module names for the pet
    // (MWClassMgr::GetPetOwnerClass, by spellId and creatureEntry: an item's pet), else none (world MW_CLASS_WORLD_NONE).  A no-op when world is
    // already set
    static void ResolveMWClassOwner(Player const* owner, uint32 spellId, uint32 creatureEntry, PetType type, uint8& world, uint32& key);
    // MergedWorlds 24-P3c (r24p3c-c3t F-f): the WoW class of a spell family that owns pets (0: none), and the owner rule's last step by it
    static uint32 GetWowPetClassOfFamily(uint32 spellFamily);
    static bool ResolveOwnerBySpellFamily(Player const* owner, uint32 spellId, uint8& world, uint32& key);
    // Stamps this pet with ResolveMWClassOwner's answer for its UNIT_CREATED_BY_SPELL and its entry (kept once set).  Chunk 24-P1: public, so
    // Player::SummonPet stamps a fresh pet before its first save
    void _ResolveMWClassOwner(Player const* owner);
    // Chunk 24-P1 (D990, C3/C4/C6): the pet's owning class is seated now (a slot of the same world and key) and is not of Azeroth.  The part of
    // permanence by owning class that P1 adds; a WoW class's pet keeps the stock tests (the Azeroth guard)
    [[nodiscard]] bool IsOwnedBySeatedOtherWorldClass(Player const* owner) const;
    // MergedWorlds 24-P3 (Rev 0 section 3, I1): a held class pet: live, in m_Controlled and Player::m_mwClassPets, never in SUMMON_SLOT_PET,
    // UNIT_FIELD_SUMMON or PetStable::CurrentPet.  Memory only; the save writes the row's slot from it (101 held, 0 focused).  The map thread
    [[nodiscard]] bool IsMWHeld() const { return m_mwHeld; }
    void SetMWHeld(bool held) { m_mwHeld = held; }
protected:
    Player* m_owner;
    int32   m_happinessTimer;
    PetType m_petType;
    Milliseconds m_duration; // time until unsummon (used mostly for summoned guardians and not used for controlled pets)
    uint64  m_auraRaidUpdateMask;
    bool    m_loading;
    Milliseconds m_petRegenTimer; // xinef: used for focus regeneration

    std::unique_ptr<DeclinedName> m_declinedname;

    ObjectGuid m_tempspellTarget;
    ObjectGuid m_tempoldTarget;
    bool       m_tempspellIsPositive;
    uint32     m_tempspell;

    uint8      m_mwClassWorld = 0xFF;
    uint32     m_mwClassKey = 0;
    bool       m_mwHeld = false;        // MergedWorlds 24-P3: IsMWHeld

    // MergedWorlds 24-P3 (Q-J): the body of both SavePetToDB forms; trans null: stock's own two commits
    void _SavePetToDB(PetSaveMode mode, CharacterDatabaseTransaction trans);

private:
    void SaveToDB(uint32, uint8, uint32) override                // override of Creature::SaveToDB     - must not be called
    {
        ABORT();
    }
    void DeleteFromDB() override                                 // override of Creature::DeleteFromDB - must not be called
    {
        ABORT();
    }
    void CastPendingSpell();
};
#endif
