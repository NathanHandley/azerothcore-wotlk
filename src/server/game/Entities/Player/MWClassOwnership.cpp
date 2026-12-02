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
 * You should have received a copy of the GNU General Public License
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "MWClasses.h"
#include "DBCStores.h"
#include "Log.h"
#include "MWWorlds.h"
#include "Player.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"

// MergedWorlds class system: class ownership (DESIGN.md 4.2 invariant I2 and appendix B.2).  Which class a spell or a skill line belongs to is
// computed from static data, never stored per character: each world's handler answers for its classes, and the core keeps the character-wide
// sets (what is never parked with a class).  Everything here is built once at startup and read lock free after

namespace
{
    // The WoW classes a SkillRaceClassInfo or SkillLineAbility class mask names, or 0 for a mask that names none or every playable class (such
    // rows say "any class", which ties the line to no class)
    uint32 GetRestrictiveWowClassMask(uint32 classMask)
    {
        uint32 playableMask = classMask & CLASSMASK_ALL_PLAYABLE;
        if (playableMask == 0 || playableMask == CLASSMASK_ALL_PLAYABLE)
            return 0;
        return playableMask;
    }

    bool IsRacialSkillLine(uint32 skillId)
    {
        switch (skillId)
        {
            case SKILL_RACIAL_DWARVEN:
            case SKILL_RACIAL_TAUREN:
            case SKILL_ORC_RACIAL:
            case SKILL_RACIAL_NIGHT_ELF:
            case SKILL_RACIAL_UNDED:
            case SKILL_RACIAL_TROLL:
            case SKILL_RACIAL_GNOME:
            case SKILL_RACIAL_HUMAN:
            case SKILL_RACIAL_BLOODELF:
            case SKILL_RACIAL_DRAENEI:
                return true;
            default:
                return false;
        }
    }

    // Azeroth's classes (the WoW classes), the core's own world handler.  A class owns:
    // - the class-category skill lines (SKILL_CATEGORY_CLASS) whose SkillRaceClassInfo rows name it with a mask that is not "every class" (the
    //   converter adds "every class" rows to a few rogue and hunter lines so EQ classes on any WoW class can use them; those rows tie the line
    //   to no class, the stock rows still tie it to its own);
    // - the weapon and armor proficiency lines (SKILL_CATEGORY_WEAPON, SKILL_CATEGORY_ARMOR) by the same rule (DESIGN.md B.0 ruling 1, stage
    //   3a-2): a line every class may have, such as Cloth, Defense or Unarmed, is owned by no WoW class and so stays with the character;
    // - the spells on those lines (SkillLineAbility), limited to the row's class mask where the row has one;
    // - the racial abilities whose SkillLineAbility row on a racial line names it with a mask that is not "every class" (the per-class versions
    //   of Blood Fury, Arcane Torrent, Gift of the Naaru and the like; stage 4, D33).  The racial lines themselves are owned by no class;
    // - the talent spells of its talent tabs (every rank, TalentTab.ClassMask; pet talent tabs have none) and the spells they teach
    //   (SPELL_EFFECT_LEARN_SPELL)
    class MWAzerothClassHandler : public MWClassWorldHandler
    {
    public:
        char const* GetName() const override { return "core: Azeroth (SkillLineAbility, SkillRaceClassInfo, talent tabs)"; }

        bool ClassOwnsSpell(uint16 classId, uint32 spellId) const override
        {
            if (classId == 0 || classId > 32)
                return false;
            auto itr = _spellClassMask.find(spellId);
            return itr != _spellClassMask.end() && (itr->second & (1u << (classId - 1))) != 0;
        }

        bool ClassOwnsSkill(uint16 classId, uint32 skillId) const override
        {
            if (classId == 0 || classId > 32)
                return false;
            auto itr = _skillClassMask.find(skillId);
            return itr != _skillClassMask.end() && (itr->second & (1u << (classId - 1))) != 0;
        }

        // A WoW class's spells, skills and the rest move by ownership; the class byte, the level and the power type are the engine's (stage 4).
        // A WoW class entering the Primary slot gets its start after the reload (stage 4 chunk 4.2, spec section 4: the first time its start
        // outfit and create cast spells, and its create buttons on a combination with none); since stage 5 chunk 5.2 one entering the Secondary
        // slot too (D55 as the owner amended it on 2026-12-02: with its start outfit), its default skill lines and their spells coming from the
        // reload's LearnDefaultSkills as at every login (Player::ApplyWowClassStart).  The Bonus is never a WoW class (no rule gives one, D62)
        void OnClassActivated(Player* player, uint8 slot, MWClassId cls, bool firstTime) override
        {
            if (player && (slot == MW_CLASS_SLOT_PRIMARY || slot == MW_CLASS_SLOT_SECONDARY))
                player->ApplyWowClassStart(cls, slot, firstTime);
        }
        void OnClassDeactivated(Player* /*player*/, uint8 /*slot*/, MWClassId /*cls*/) override { }
        bool CanSwitch(Player* /*player*/, uint8 /*slot*/, MWClassId /*from*/, MWClassId /*to*/, MWClassSwitchRequest const& /*request*/, std::string& /*reason*/) const override { return true; }

        // Once, from MWClassMgr::BuildClassOwnership (world thread, startup)
        void Build()
        {
            _skillClassMask.clear();
            _spellClassMask.clear();
            _racialClassSpellRowCount = 0;

            for (uint32 i = 0; i < sSkillRaceClassInfoStore.GetNumRows(); ++i)
            {
                SkillRaceClassInfoEntry const* raceClassInfo = sSkillRaceClassInfoStore.LookupEntry(i);
                if (!raceClassInfo)
                    continue;
                SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(raceClassInfo->SkillID);
                if (!skillLine || IsRacialSkillLine(skillLine->id))
                    continue;
                if (skillLine->categoryId != SKILL_CATEGORY_CLASS && skillLine->categoryId != SKILL_CATEGORY_WEAPON && skillLine->categoryId != SKILL_CATEGORY_ARMOR)
                    continue;
                if (uint32 classMask = GetRestrictiveWowClassMask(raceClassInfo->ClassMask))
                    _skillClassMask[skillLine->id] |= classMask;
            }

            for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
            {
                SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
                if (!ability)
                    continue;
                // A racial ability that differs by class (Blood Fury, Arcane Torrent, Gift of the Naaru: stage 4, D33) belongs to the classes its
                // row names, so a Primary change parks one class's version and the load teaches the other's.  The racial line itself stays
                // character-wide and owned by no class (MWClassMgr::BuildClassOwnership leaves such a row's spell without the RACIAL reason)
                if (IsRacialSkillLine(ability->SkillLine))
                {
                    if (uint32 racialClassMask = GetRestrictiveWowClassMask(ability->ClassMask))
                    {
                        _spellClassMask[ability->Spell] |= racialClassMask;
                        ++_racialClassSpellRowCount;
                    }
                    continue;
                }
                auto lineItr = _skillClassMask.find(ability->SkillLine);
                if (lineItr == _skillClassMask.end())
                    continue;
                uint32 classMask = lineItr->second;
                if (uint32 abilityMask = ability->ClassMask & CLASSMASK_ALL_PLAYABLE)
                    classMask &= abilityMask;
                if (classMask != 0)
                    _spellClassMask[ability->Spell] |= classMask;
            }

            for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
            {
                TalentEntry const* talent = sTalentStore.LookupEntry(i);
                if (!talent)
                    continue;
                TalentTabEntry const* talentTab = sTalentTabStore.LookupEntry(talent->TalentTab);
                if (!talentTab)
                    continue;
                uint32 classMask = talentTab->ClassMask & CLASSMASK_ALL_PLAYABLE;
                if (classMask == 0)
                    continue;
                for (uint32 rankSpellId : talent->RankID)
                {
                    if (rankSpellId == 0)
                        continue;
                    _spellClassMask[rankSpellId] |= classMask;
                    ++_talentSpellCount;
                    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(rankSpellId);
                    if (!spellInfo)
                        continue;
                    for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
                        if (spellInfo->Effects[effect].Effect == SPELL_EFFECT_LEARN_SPELL && spellInfo->Effects[effect].TriggerSpell != 0)
                            _spellClassMask[spellInfo->Effects[effect].TriggerSpell] |= classMask;
                }
            }
        }

        size_t GetSkillCount() const { return _skillClassMask.size(); }
        size_t GetSpellCount() const { return _spellClassMask.size(); }
        uint32 GetTalentSpellCount() const { return _talentSpellCount; }
        uint32 GetRacialClassSpellRowCount() const { return _racialClassSpellRowCount; }
        uint32 GetMultiClassSpellCount() const
        {
            uint32 count = 0;
            for (auto const& spellPair : _spellClassMask)
                if ((spellPair.second & (spellPair.second - 1)) != 0)
                    ++count;
            return count;
        }

    private:
        std::unordered_map<uint32, uint32> _skillClassMask;     // Skill line -> WoW class mask (bit class - 1)
        std::unordered_map<uint32, uint32> _spellClassMask;     // Spell -> WoW class mask
        uint32 _talentSpellCount = 0;
        uint32 _racialClassSpellRowCount = 0;   // SkillLineAbility rows on a racial line with a class mask (D33)
    };

    MWAzerothClassHandler AzerothClassHandler;
}

void MWClassMgr::RegisterWorldHandler(uint8 world, MWClassWorldHandler* handler)
{
    if (_ownershipBuilt)
    {
        LOG_ERROR("server.loading", "MWClassMgr: a world handler for world {} was registered after startup; ignored", uint32(world));
        return;
    }
    if (_worldHandlers[world] != nullptr && _worldHandlers[world] != handler)
        LOG_ERROR("server.loading", "MWClassMgr: world {} already has a class handler ({}); replaced by {}", uint32(world), _worldHandlers[world]->GetName(),
            handler ? handler->GetName() : "none");
    _worldHandlers[world] = handler;
}

void MWClassMgr::RegisterCharacterWideSkill(uint32 skillId)
{
    if (_ownershipBuilt)
    {
        LOG_ERROR("server.loading", "MWClassMgr: character-wide skill {} was registered after startup; ignored", skillId);
        return;
    }
    _registeredCharacterWideSkills.insert(skillId);
}

void MWClassMgr::RegisterCharacterWideSpell(uint32 spellId)
{
    if (_ownershipBuilt)
    {
        LOG_ERROR("server.loading", "MWClassMgr: character-wide spell {} was registered after startup; ignored", spellId);
        return;
    }
    _registeredCharacterWideSpells.insert(spellId);
}

void MWClassMgr::BuildClassOwnership()
{
    if (_ownershipBuilt)
        return;
    uint32 oldMSTime = getMSTime();

    // Skill lines: every id the SkillLine store can hold, and the registered ones beyond it
    _characterWideSkillReasons.clear();
    uint32 skillIdEnd = sSkillLineStore.GetNumRows();
    if (!_registeredCharacterWideSkills.empty() && *_registeredCharacterWideSkills.rbegin() >= skillIdEnd)
        skillIdEnd = *_registeredCharacterWideSkills.rbegin() + 1;
    for (uint32 skillId = 0; skillId < skillIdEnd; ++skillId)
    {
        uint32 reasons = 0;
        if (IsRacialSkillLine(skillId))
            reasons |= MW_CHARACTER_WIDE_RACIAL;
        if (IsProfessionOrRidingSkill(skillId))
            reasons |= MW_CHARACTER_WIDE_PROFESSION;
        if (_registeredCharacterWideSkills.count(skillId) != 0)
            reasons |= MW_CHARACTER_WIDE_MODULE_SKILL;
        if (skillId == SKILL_MOUNTS)
            reasons |= MW_CHARACTER_WIDE_MOUNT;
        if (skillId == SKILL_COMPANIONS)
            reasons |= MW_CHARACTER_WIDE_COMPANION;
        if (SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(skillId))
        {
            // Weapon and armor lines are not character-wide (DESIGN.md B.0 ruling 1, stage 3a-2): they belong to the classes that grant them, so
            // one stays live while an active class owns it and is parked with its value when the last owner leaves.  A line no class owns
            // (Cloth, Defense, Unarmed: every class has them) stays with the character as anything unowned does
            if (skillLine->categoryId == SKILL_CATEGORY_LANGUAGES)
                reasons |= MW_CHARACTER_WIDE_LANGUAGE;
            else if (skillLine->categoryId == SKILL_CATEGORY_GENERIC)
                reasons |= MW_CHARACTER_WIDE_GENERIC;
        }
        if (reasons != 0)
            _characterWideSkillReasons[skillId] = reasons;
    }

    // Spells: from their skill lines (SkillLineAbility), then from what each spell does.  A skill line's MOUNT and COMPANION reasons pass to no
    // spell: those come only from the spell's own effects, as the pre-rewrite switch decided them
    uint32 const skillOnlyReasons = MW_CHARACTER_WIDE_MOUNT | MW_CHARACTER_WIDE_COMPANION;
    _characterWideSpellReasons.clear();
    for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
    {
        SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
        if (!ability)
            continue;
        uint32 reasons = GetCharacterWideSkillReasons(ability->SkillLine) & ~skillOnlyReasons;
        // A racial ability that differs by class is its classes' (the Azeroth handler owns it by the row's class mask; stage 4, D33): this row
        // gives it no RACIAL reason.  A spell another row gives a reason stays character-wide (character-wide wins)
        if ((reasons & MW_CHARACTER_WIDE_RACIAL) != 0 && IsRacialSkillLine(ability->SkillLine) && GetRestrictiveWowClassMask(ability->ClassMask) != 0)
            reasons &= ~uint32(MW_CHARACTER_WIDE_RACIAL);
        if (reasons != 0)
            _characterWideSpellReasons[ability->Spell] |= reasons;
    }
    for (uint32 spellId : _registeredCharacterWideSpells)
        _characterWideSpellReasons[spellId] |= MW_CHARACTER_WIDE_MODULE_SPELL;
    for (uint32 spellId = 0; spellId < sSpellMgr->GetSpellInfoStoreSize(); ++spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;
        uint32 reasons = 0;
        if (spellInfo->HasAura(SPELL_AURA_MOUNTED))
            reasons |= MW_CHARACTER_WIDE_MOUNT;
        for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
        {
            SpellEffectInfo const& effectInfo = spellInfo->Effects[effect];
            if (effectInfo.Effect == SPELL_EFFECT_SKILL_STEP || effectInfo.Effect == SPELL_EFFECT_SKILL)
                reasons |= GetCharacterWideSkillReasons(uint32(effectInfo.MiscValue)) & ~(skillOnlyReasons | MW_CHARACTER_WIDE_RACIAL);
            else if (effectInfo.Effect == SPELL_EFFECT_SUMMON)
            {
                SummonPropertiesEntry const* summonProperties = sSummonPropertiesStore.LookupEntry(effectInfo.MiscValueB);
                if (summonProperties && summonProperties->Type == SUMMON_TYPE_MINIPET)
                    reasons |= MW_CHARACTER_WIDE_COMPANION;
            }
        }
        if (reasons != 0)
            _characterWideSpellReasons[spellId] |= reasons;
    }

    // Azeroth's handler, unless a module registered its own
    AzerothClassHandler.Build();
    if (_worldHandlers[MW_WORLD_AZEROTH] == nullptr)
        _worldHandlers[MW_WORLD_AZEROTH] = &AzerothClassHandler;

    _ownershipBuilt = true;

    LOG_INFO("server.loading", ">> Built MergedWorlds class ownership in {} ms: {} character-wide spells, {} character-wide skill lines ({} registered by modules, "
        "{} registered spells); Azeroth: {} class skill lines, {} class spells ({} talent ranks, {} spells owned by more than one WoW class, {} racial ability rows owned by class)",
        GetMSTimeDiffToNow(oldMSTime), _characterWideSpellReasons.size(), _characterWideSkillReasons.size(), _registeredCharacterWideSkills.size(),
        _registeredCharacterWideSpells.size(), AzerothClassHandler.GetSkillCount(), AzerothClassHandler.GetSpellCount(),
        AzerothClassHandler.GetTalentSpellCount(), AzerothClassHandler.GetMultiClassSpellCount(), AzerothClassHandler.GetRacialClassSpellRowCount());
    // The class-restricted racial abilities (D33), each with the classes that own it and whether another row keeps it character-wide
    {
        std::string racialText;
        uint32 racialSpellCount = 0;
        std::set<uint32> seenRacialSpells;
        for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
        {
            SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
            if (!ability || !IsRacialSkillLine(ability->SkillLine) || GetRestrictiveWowClassMask(ability->ClassMask) == 0 || !seenRacialSpells.insert(ability->Spell).second)
                continue;
            ++racialSpellCount;
            racialText += Acore::StringFormat(" {} (line {}, classes 0x{:X}{})", ability->Spell, ability->SkillLine, GetRestrictiveWowClassMask(ability->ClassMask),
                IsCharacterWideSpell(ability->Spell) ? ", still character-wide by another reason" : "");
        }
        LOG_INFO("server.loading", ">> Class-restricted racial abilities owned by their classes: {} spells:{}", racialSpellCount, racialText);
    }
    for (uint32 world = 0; world < 256; ++world)
        if (_worldHandlers[world] != nullptr)
            LOG_INFO("server.loading", ">> Class world handler for world {} {}: {}", world, MWWorlds::GetWorldName(uint8(world)), _worldHandlers[world]->GetName());
    LOG_INFO("server.loading", " ");
}

uint32 MWClassMgr::GetCharacterWideSpellReasons(uint32 spellId) const
{
    auto itr = _characterWideSpellReasons.find(spellId);
    return itr != _characterWideSpellReasons.end() ? itr->second : 0;
}

uint32 MWClassMgr::GetCharacterWideSkillReasons(uint32 skillId) const
{
    auto itr = _characterWideSkillReasons.find(skillId);
    return itr != _characterWideSkillReasons.end() ? itr->second : 0;
}

bool MWClassMgr::ClassOwnsSpell(MWClassId cls, uint32 spellId) const
{
    if (!cls.IsSet() || IsCharacterWideSpell(spellId))
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler != nullptr && handler->ClassOwnsSpell(cls.id, spellId);
}

bool MWClassMgr::ClassOwnsSkill(MWClassId cls, uint32 skillId) const
{
    if (!cls.IsSet() || IsCharacterWideSkill(skillId))
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler != nullptr && handler->ClassOwnsSkill(cls.id, skillId);
}

std::vector<MWClassId> MWClassMgr::GetOwnersAmong(std::vector<MWClassId> const& classes, uint32 spellId) const
{
    std::vector<MWClassId> owners;
    for (MWClassId const& cls : classes)
        if (ClassOwnsSpell(cls, spellId))
            owners.push_back(cls);
    return owners;
}

std::vector<MWClassId> MWClassMgr::GetSkillOwnersAmong(std::vector<MWClassId> const& classes, uint32 skillId) const
{
    std::vector<MWClassId> owners;
    for (MWClassId const& cls : classes)
        if (ClassOwnsSkill(cls, skillId))
            owners.push_back(cls);
    return owners;
}
