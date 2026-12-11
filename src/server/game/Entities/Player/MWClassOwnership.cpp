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
#include "Config.h"
#include "DBCStores.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Tokenize.h"
#include <array>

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

        // Stage 10 chunk 10.1: a WoW class may always be a Primary (the gate, MWClassMgr::CanClassOfWorldBePrimary, answers Azeroth itself)
        bool CanBePrimary() const override { return true; }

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

        // Stage 8 chunk 8.1 (MWDevNotes research 12 section 4.2): a WoW class has the 19 stock groups (the default), and may wear an item when the
        // item's AllowableClass names it (a mask naming every playable class passes), a relic is of its own kind, and, for an item with a
        // proficiency line, the class can have that line (MWClassMgr::CanClassHaveSkill: it owns it, or no WoW class owns it, as Cloth).  Whether
        // the CHARACTER has the line, the required skill, spell, reputation and race stay the character's tests (Player::CanUseItem).  Startup data
        // only: any thread.  R8a-1: the 5-argument form (atLoad) is the base's, which asks this one (no level test here to skip)
        using MWClassWorldHandler::ClassMayWearItem;
        bool ClassMayWearItem(Player const* /*player*/, uint16 classId, ItemTemplate const* proto, std::string* reason) const override
        {
            if (!proto || classId == 0 || classId > 32)
                return false;
            uint32 const classBit = 1u << (classId - 1);
            uint32 const allowable = uint32(proto->AllowableClass) & CLASSMASK_ALL_PLAYABLE;
            if (allowable != CLASSMASK_ALL_PLAYABLE && (uint32(proto->AllowableClass) & classBit) == 0)
            {
                if (reason)
                    *reason = "the item is not for that class";
                return false;
            }
            if (proto->InventoryType == INVTYPE_RELIC)
            {
                uint32 relicClass = 0;
                switch (proto->SubClass)
                {
                    case ITEM_SUBCLASS_ARMOR_LIBRAM: relicClass = CLASS_PALADIN; break;
                    case ITEM_SUBCLASS_ARMOR_IDOL: relicClass = CLASS_DRUID; break;
                    case ITEM_SUBCLASS_ARMOR_TOTEM: relicClass = CLASS_SHAMAN; break;
                    case ITEM_SUBCLASS_ARMOR_MISC: relicClass = CLASS_WARLOCK; break;
                    case ITEM_SUBCLASS_ARMOR_SIGIL: relicClass = CLASS_DEATH_KNIGHT; break;
                    default: break;
                }
                if (relicClass != 0 && relicClass != classId)
                {
                    if (reason)
                        *reason = "the relic is another class's";
                    return false;
                }
            }
            if (uint32 skill = proto->GetSkill())
            {
                if (!sMWClassMgr->CanClassHaveSkill(MWClassId(MW_WORLD_AZEROTH, classId), skill))
                {
                    if (reason)
                        *reason = Acore::StringFormat("that class cannot have its proficiency (skill line {})", skill);
                    return false;
                }
            }
            return true;
        }

        // Stage 6 chunk 6.5 (D104, W10): the stock penalties stay with the character through every switch (MW.ClassSwitch.KeptAuras, read at startup)
        void AddClassSwitchKeptAuras(std::unordered_set<uint32>& spellIds) const override
        {
            for (uint32 spellId : sMWClassMgr->GetConfigKeptAuraSpellIds())
                spellIds.insert(spellId);
        }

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
    // MW-DEV R8a-6 (W7): over every handler, so a replaced or removed (null) one leaves no stale answer
    _coveredGroups = false;
    for (MWClassWorldHandler const* registered : _worldHandlers)
        if (registered && registered->CoversGroups())
            _coveredGroups = true;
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

    // Stage 6 chunk 6.5 (D104, W10; research 11 section 5 item 1): the stock auras every class switch leaves on the character.  Default: Resurrection
    // Sickness (15007), Deserter (26013), Dungeon Deserter (71041), Dungeon Cooldown (71328).  Read here once (the startup thread; a config reload does
    // not change it, since map threads read the list with no lock); an id with no spell is left out and logged
    _configKeptAuraSpellIds.clear();
    {
        std::string const keptAuraSetting = sConfigMgr->GetOption<std::string>("MW.ClassSwitch.KeptAuras", "15007,26013,71041,71328");
        for (std::string_view token : Acore::Tokenize(keptAuraSetting, ',', false))
        {
            std::string const trimmed = Acore::String::Trim(std::string(token));
            if (trimmed.empty())
                continue;
            Optional<uint32> spellId = Acore::StringTo<uint32>(trimmed);
            if (!spellId || !*spellId || !sSpellMgr->GetSpellInfo(*spellId))
            {
                LOG_ERROR("server.loading", "MWClassMgr: MW.ClassSwitch.KeptAuras names '{}', which is not a spell; it is left out", trimmed);
                continue;
            }
            _configKeptAuraSpellIds.insert(*spellId);
        }
        std::string keptAuraText;
        for (uint32 spellId : _configKeptAuraSpellIds)
            keptAuraText += Acore::StringFormat("{}{} ({})", keptAuraText.empty() ? "" : ", ", spellId, sSpellMgr->GetSpellInfo(spellId)->SpellName[0]);
        LOG_INFO("server.loading", ">> MergedWorlds class switch: {} stock auras stay with the character (MW.ClassSwitch.KeptAuras): {}", _configKeptAuraSpellIds.size(),
            keptAuraText.empty() ? std::string("none") : keptAuraText);
    }

    // Stage 6 chunk 6.5b (D222, TODO T110 b): the penalties that stay with the Primary.  Default: Exhaustion (57723) and Sated (57724), the Heroism and
    // Bloodlust lockouts; Forbearance (25771); Recently Bandaged (11196); Weakened Soul (6788); Hypothermia (41425).  Read here once, as the kept list
    // above; a spell also on the kept list is kept through everything and left out here (logged); an id with no spell is left out and logged
    _configPrimaryKeptAuraSpellIds.clear();
    {
        std::string const primaryKeptSetting = sConfigMgr->GetOption<std::string>("MW.ClassSwitch.PrimaryKeptAuras", "57723,57724,25771,11196,6788,41425");
        for (std::string_view token : Acore::Tokenize(primaryKeptSetting, ',', false))
        {
            std::string const trimmed = Acore::String::Trim(std::string(token));
            if (trimmed.empty())
                continue;
            Optional<uint32> spellId = Acore::StringTo<uint32>(trimmed);
            if (!spellId || !*spellId || !sSpellMgr->GetSpellInfo(*spellId))
            {
                LOG_ERROR("server.loading", "MWClassMgr: MW.ClassSwitch.PrimaryKeptAuras names '{}', which is not a spell; it is left out", trimmed);
                continue;
            }
            if (_configKeptAuraSpellIds.count(*spellId) != 0)
            {
                LOG_INFO("server.loading", "MWClassMgr: MW.ClassSwitch.PrimaryKeptAuras names {}, which MW.ClassSwitch.KeptAuras keeps through every switch; it is kept so", *spellId);
                continue;
            }
            _configPrimaryKeptAuraSpellIds.insert(*spellId);
        }
        std::string primaryKeptText;
        for (uint32 spellId : _configPrimaryKeptAuraSpellIds)
            primaryKeptText += Acore::StringFormat("{}{} ({})", primaryKeptText.empty() ? "" : ", ", spellId, sSpellMgr->GetSpellInfo(spellId)->SpellName[0]);
        LOG_INFO("server.loading", ">> MergedWorlds class switch: {} stock auras stay with the Primary class (MW.ClassSwitch.PrimaryKeptAuras): {}", _configPrimaryKeptAuraSpellIds.size(),
            primaryKeptText.empty() ? std::string("none") : primaryKeptText);
    }

    // Stage 6 chunk 6.5b (D221, TODO T110 a): the lines whose trained value is the character's: every line of the weapon category (Defense and Unarmed
    // are in it) but Dual Wield, which is a proficiency always at its maximum and trains nothing.  Armor lines, class lines and professions are not
    _characterTrainedSkills.clear();
    _characterTrainedSkillList.clear();
    {
        std::string trainedText;
        for (uint32 skillId = 0; skillId < sSkillLineStore.GetNumRows(); ++skillId)
        {
            SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(skillId);
            if (!skillLine || skillLine->categoryId != SKILL_CATEGORY_WEAPON || skillId == SKILL_DUAL_WIELD)
                continue;
            _characterTrainedSkills.insert(skillId);
            _characterTrainedSkillList += Acore::StringFormat("{}{}", _characterTrainedSkillList.empty() ? "" : ",", skillId);
            trainedText += Acore::StringFormat("{}{} ({})", trainedText.empty() ? "" : ", ", skillId, skillLine->name[0]);
        }
        LOG_INFO("server.loading", ">> MergedWorlds class switch: {} skill lines whose trained value is the character's (D221): {}", _characterTrainedSkills.size(),
            trainedText.empty() ? std::string("none") : trainedText);
    }

    // 27-T1 (D1064): world-class trainers' spells, last, so the character-wide sets and every handler (Azeroth's included) are final, and
    // ownership is complete when the flag below flips
    BuildWorldClassTrainerOwnership();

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
    // Stage 10 chunk 10.1: per world of the registry, how many classes are offered (MWClassMgr::IsClassOffered: here, after Azeroth's handler is set,
    // the answer every later caller gets), what the handler says of their progress and inventories, the lines, and the game form handler
    {
        std::map<uint8, std::array<uint32, 6>> countsByWorld;   // classes, offered, flagged not offered, progress owned, no class inventory, with a line
        for (MWClassId const& cls : _classIds)
        {
            MWClassInfo const* info = GetClassInfo(cls);
            std::array<uint32, 6>& counts = countsByWorld[cls.world];
            ++counts[0];
            counts[1] += IsClassOffered(cls) ? 1 : 0;
            counts[2] += (info && (info->Flags & MW_CLASS_FLAG_NOT_OFFERED) != 0) ? 1 : 0;
            counts[3] += IsClassProgressOwnedByWorld(cls) ? 1 : 0;
            counts[4] += DoesClassUseClassInventory(cls) ? 0 : 1;
            counts[5] += (info && !info->Stages.empty()) ? 1 : 0;
        }
        for (auto const& [world, counts] : countsByWorld)
            LOG_INFO("server.loading", ">> MergedWorlds classes of world {} {}: {} offered of {} ({} flagged not offered); class handler {}; {} owning their progress, {} with no "
                "class inventory, {} with a line; game form handler {}", uint32(world), MWWorlds::GetWorldName(world), counts[1], counts[0], counts[2],
                _worldHandlers[world] ? _worldHandlers[world]->GetName() : "none (no class of this world is offered)", counts[3], counts[4], counts[5],
                _gameFormHandlers[world] ? _gameFormHandlers[world]->GetName() : "none");
    }
    // MW-DEV R8a-6 review (W7): CoversGroups is read once, at registration (RegisterWorldHandler); this line names the handlers that said true.
    // Printed only when some handler covers, so a trunk startup log stays line-for-line as before (fastrig compares it).
    if (_coveredGroups)
    {
        std::string coverers;
        for (uint32 world = 0; world < 256; ++world)
            if (_worldHandlers[world] && _worldHandlers[world]->CoversGroups())
                coverers += Acore::StringFormat("{}{} (world {})", coverers.empty() ? "" : ", ", _worldHandlers[world]->GetName(), world);
        LOG_INFO("server.loading", ">> MergedWorlds covered equipment groups (W7): {}", coverers);
    }
    LOG_INFO("server.loading", " ");
}

void MWClassMgr::RegisterGameFormHandler(uint8 world, MWGameFormHandler* handler)
{
    if (_ownershipBuilt)
    {
        LOG_ERROR("server.loading", "MWClassMgr: a game form handler for world {} was registered after startup; ignored", uint32(world));
        return;
    }
    if (_gameFormHandlers[world] != nullptr && _gameFormHandlers[world] != handler)
        LOG_ERROR("server.loading", "MWClassMgr: world {} already has a game form handler ({}); replaced by {}", uint32(world), _gameFormHandlers[world]->GetName(),
            handler ? handler->GetName() : "none");
    _gameFormHandlers[world] = handler;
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
    // 27-T1 (D1064): sold by a world-class trainer of the class.  Empty with no type-4 rows (the class switch calls this in tight loops)
    if (!_trainerSpellOwners.empty() && IsTrainerOwnedSpell(cls, spellId))
        return true;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler != nullptr && handler->ClassOwnsSpell(cls.id, spellId);
}

// Chunk 24-P1b (TODO T312): Pet::ResolveMWClassOwner's third step.  Each world with a seated class is asked once, in slot order; an answer of another
// world or of a class not seated now is passed over (the next world is asked).  With no handler overriding GetPetOwnerClass every answer is unset,
// so this returns none
MWClassId MWClassMgr::GetPetOwnerClass(Player const* player, uint32 spellId, uint32 creatureEntry) const
{
    if (player == nullptr || !player->GetClassSet().loaded)
        return MWClassId();

    MWClassSet const& classSet = player->GetClassSet();
    auto seated = [&classSet](MWClassId cls)
    {
        for (MWActiveClass const& slot : classSet.slots)
            if (slot.IsSet() && slot.cls == cls)
                return true;
        return false;
    };

    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass const& slot = classSet.slots[i];
        if (!slot.IsSet())
            continue;
        uint8 const world = slot.cls.world;
        bool asked = false;
        for (uint8 j = 0; j < i; ++j)
            if (classSet.slots[j].IsSet() && classSet.slots[j].cls.world == world)
                asked = true;
        MWClassWorldHandler const* handler = _worldHandlers[world];
        if (asked || handler == nullptr)
            continue;
        MWClassId const cls = handler->GetPetOwnerClass(player, spellId, creatureEntry);
        if (cls.IsSet() && cls.world == world && seated(cls))
            return cls;
    }
    return MWClassId();
}

bool MWClassMgr::IsTrainerOwnedSpell(MWClassId cls, uint32 spellId) const
{
    auto itr = _trainerSpellOwners.find(spellId);
    if (itr == _trainerSpellOwners.end())
        return false;
    for (MWClassId const& owner : itr->second)
        if (owner == cls)
            return true;
    return false;
}

// MergedWorlds 27-T1 (MWDevNotes research 27 section 3.1, D1064): a world-class (type 4) trainer's spells are owned by its class, each with a TRAINER
// level row at the row's ReqLevel (the registry keeps 0 as 1; a module's row for the same class and spell joins, keeping the lower level and both
// flags).  For a LEARN_SPELL wrapper row the spells it teaches are owned, not the wrapper.  A character-wide spell is sold but not owned (ClassOwnsSpell
// says no for it anyway) and gets no row.  Run once from BuildClassOwnership, after ObjectMgr::LoadTrainers and before BuildClassSpellLevels closes
// the registry; a later `.reload trainer` does not come here.  Always logs one line, so a server with no type-4 rows is log-comparable
void MWClassMgr::BuildWorldClassTrainerOwnership()
{
    _trainerSpellOwners.clear();
    _worldClassTrainerCount = 0;

    // In a fixed order (by class, then trainer id), so the log lines compare between starts
    std::map<uint32, std::vector<Trainer::Trainer const*>> trainersByClass;
    for (auto const& [packed, trainers] : sObjectMgr->GetWorldClassTrainers())
    {
        std::vector<Trainer::Trainer const*>& sorted = trainersByClass[packed];
        sorted = trainers;
        std::sort(sorted.begin(), sorted.end(), [](Trainer::Trainer const* a, Trainer::Trainer const* b) { return a->GetTrainerId() < b->GetTrainerId(); });
    }

    std::set<uint32> ownerClasses;
    std::set<std::tuple<uint8, uint16, uint32, uint32, uint32>> ownedRows;     // world, class, spell, ReqLevel, trainer
    std::set<std::pair<uint32, uint32>> characterWideRows;                      // spell, trainer
    std::vector<std::string> joinedRows;
    for (auto const& [packed, trainers] : trainersByClass)
    {
        MWClassId const cls(uint8(packed >> 16), uint16(packed & 0xFFFF));
        for (Trainer::Trainer const* trainer : trainers)
        {
            ++_worldClassTrainerCount;
            for (Trainer::Spell const& trainerSpell : trainer->GetSpells())
            {
                // The trainer's own list (Trainer::GetWorldClassTaughtSpells), the one its sale check reads
                std::vector<uint32> const* taughtSpells = trainer->GetWorldClassTaughtSpells(trainerSpell.SpellId);
                if (!taughtSpells)
                    continue;
                for (uint32 spellId : *taughtSpells)
                {
                    if (IsCharacterWideSpell(spellId))
                    {
                        characterWideRows.emplace(spellId, trainer->GetTrainerId());
                        continue;
                    }
                    std::vector<MWClassId>& owners = _trainerSpellOwners[spellId];
                    if (std::find(owners.begin(), owners.end(), cls) == owners.end())
                        owners.push_back(cls);
                    ownerClasses.insert(packed);
                    ownedRows.emplace(cls.world, cls.id, spellId, uint32(trainerSpell.ReqLevel), trainer->GetTrainerId());
                    // S4: a row that joins a module's row for the class (an AUTO row: the lower level wins, and AUTO is read by the Secondary's "to
                    // come" list and the client's auto bit), with both levels and the flags it joined.  Review N3: not a join with the class's own
                    // TRAINER row (a second trainer of the class, or a spell two wrappers teach)
                    uint8 oldFlags = 0;
                    if (std::vector<MWClassSpellLevel> const* rows = GetClassSpellLevels(spellId))
                        for (MWClassSpellLevel const& row : *rows)
                            if (row.cls == cls)
                                oldFlags = row.flags;
                    if (uint8 const oldLevel = GetClassSpellLevel(cls, spellId); (oldFlags & ~MW_CLASS_SPELL_LEVEL_TRAINER) != 0)
                    {
                        joinedRows.push_back(Acore::StringFormat("{} {} {}: trainer {} @{} joined {} @{} -> @{}", uint32(cls.world), cls.id, spellId,
                            trainer->GetTrainerId(), uint32(trainerSpell.ReqLevel), GetClassSpellLevelFlagsText(oldFlags), uint32(oldLevel),
                            uint32(std::min(oldLevel, std::max<uint8>(trainerSpell.ReqLevel, 1)))));
                    }
                    RegisterClassSpellLevel(cls.world, cls.id, spellId, trainerSpell.ReqLevel, MW_CLASS_SPELL_LEVEL_TRAINER);
                }
            }
        }
    }

    if (_worldClassTrainerCount == 0)
    {
        LOG_INFO("server.loading", ">> World-class trainers: none");
        return;
    }
    std::string rowText;
    for (auto const& [world, classId, spellId, reqLevel, trainerId] : ownedRows)
        rowText += Acore::StringFormat("{}{} {} {}@{} by {}", rowText.empty() ? " " : ", ", uint32(world), classId, spellId, reqLevel, trainerId);
    LOG_INFO("server.loading", ">> World-class trainers: {} trainers, {} spells owned by {} classes:{}", _worldClassTrainerCount, uint32(_trainerSpellOwners.size()),
        uint32(ownerClasses.size()), rowText.empty() ? std::string(" none") : rowText);
    if (!characterWideRows.empty())
    {
        std::string wideText;
        for (auto const& [spellId, trainerId] : characterWideRows)
            wideText += Acore::StringFormat(" {} (trainer {})", spellId, trainerId);
        LOG_INFO("server.loading", ">> World-class trainers: {} character-wide spells sold but not owned (no level row):{}", uint32(characterWideRows.size()), wideText);
    }
    std::string joinText;
    for (std::string const& joined : joinedRows)
        joinText += (joinText.empty() ? " " : "; ") + joined;
    LOG_INFO("server.loading", ">> World-class trainer rows joining a module's level row of their class: {}{}", uint32(joinedRows.size()),
        joinText.empty() ? std::string("") : ":" + joinText);
}

void MWClassMgr::LogTrainersSellingGatedSpells() const
{
    // MergedWorlds 27-T1 (D1063's reach): every trainer now answers Known for a spell in the learned record, and the record only holds gated spells.
    // So this counts the trainers that are not world-class (types 0-3; an unknown type 5+ counts too) selling a gated spell, by the row's spell
    // or, for a LEARN_SPELL wrapper, a spell it teaches (SQL cannot see those).  Expected 0 until a stream decides otherwise
    std::set<std::pair<uint32, uint32>> hits;   // trainer, spell (the row's)
    for (auto const& [trainerId, trainer] : sObjectMgr->GetTrainers())
    {
        if (trainer.IsWorldClass())
            continue;
        for (Trainer::Spell const& trainerSpell : trainer.GetSpells())
        {
            bool gated = IsGatedSpell(trainerSpell.SpellId);
            if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(trainerSpell.SpellId))
                for (SpellEffectInfo const& effect : spellInfo->GetEffects())
                    if (effect.IsEffect(SPELL_EFFECT_LEARN_SPELL) && effect.TriggerSpell && IsGatedSpell(effect.TriggerSpell))
                        gated = true;
            if (gated)
                hits.emplace(trainerId, trainerSpell.SpellId);
        }
    }
    std::set<uint32> trainers;
    std::string hitText;
    for (auto const& [trainerId, spellId] : hits)
    {
        trainers.insert(trainerId);
        hitText += Acore::StringFormat(" {}:{}", trainerId, spellId);
    }
    if (hits.empty())
        LOG_INFO("server.loading", ">> Trainers of types 0-3 selling a gated spell: 0");
    else
        LOG_INFO("server.loading", ">> Trainers of types 0-3 selling a gated spell: {} ({} rows, trainer:spell):{}", uint32(trainers.size()), uint32(hits.size()), hitText);
}

bool MWClassMgr::ClassOwnsSkill(MWClassId cls, uint32 skillId) const
{
    if (!cls.IsSet() || IsCharacterWideSkill(skillId))
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler != nullptr && handler->ClassOwnsSkill(cls.id, skillId);
}

bool MWClassMgr::CanClassHaveSkill(MWClassId cls, uint32 skillId) const
{
    if (!cls.IsSet())
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    if (!handler || handler->ClassOwnsSkill(cls.id, skillId))
        return true;
    // No class of the world owns it: a line every class may have
    for (MWClassId const& other : _classIds)
        if (other.world == cls.world && handler->ClassOwnsSkill(other.id, skillId))
            return false;
    return true;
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

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.1 (MWDevNotes research 11 section 3.2; DESIGN.md section 9, D86 and the owner's W6): the class-spell
// registry.  "Class C has spell S from level L", registered by the world modules from the data they already hold (mod-everquest: its class scrolls,
// its autolearn rows, its disciplines), closed once at startup.  Azeroth registers nothing (W6: a WoW class learns its own abilities from its
// trainers), so a spell a WoW class also owns is never gated (rule 2).  Threads: as class ownership above (startup only, then read lock free)
// =====================================================================================================================================================

namespace
{
    // Rules 3, 4 and 5 of research 11 section 3.2, which need the spell store, the talent store and the SkillLineAbility map (all final before
    // BuildClassSpellLevels).  Rule 4 is read as RemoveSpell reads "teaches a skill line" (SpellMgr::GetSpellLearnSkill) and widened to the
    // effects that teach one or set a proficiency or dual wield, so no proficiency can be gated (D87)
    uint32 GetSpellDataGateRefusal(SpellInfo const* spellInfo)
    {
        uint32 refusal = 0;
        uint32 const spellId = spellInfo->Id;
        uint32 const firstRankSpellId = sSpellMgr->GetFirstSpellInChain(spellId);
        if (GetTalentSpellCost(spellId) > 0 || GetTalentSpellCost(firstRankSpellId) > 0 || sSpellMgr->IsAdditionalTalentSpell(spellId) ||
            sSpellMgr->IsAdditionalTalentSpell(firstRankSpellId))
            refusal |= MW_CLASS_SPELL_GATE_TALENT;

        bool teachesSkill = sSpellMgr->GetSpellLearnSkill(spellId) != nullptr;
        for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS && !teachesSkill; ++effect)
        {
            switch (spellInfo->Effects[effect].Effect)
            {
                case SPELL_EFFECT_SKILL:
                case SPELL_EFFECT_SKILL_STEP:
                case SPELL_EFFECT_PROFICIENCY:
                case SPELL_EFFECT_DUAL_WIELD:
                    teachesSkill = true;
                    break;
                default:
                    break;
            }
        }
        if (teachesSkill)
            refusal |= MW_CLASS_SPELL_GATE_TEACHES_SKILL;

        SkillLineAbilityMapBounds bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        for (SkillLineAbilityMap::const_iterator itr = bounds.first; itr != bounds.second; ++itr)
        {
            if (itr->second->AcquireMethod == SKILL_LINE_ABILITY_LEARNED_ON_SKILL_VALUE || itr->second->AcquireMethod == SKILL_LINE_ABILITY_LEARNED_ON_SKILL_LEARN)
            {
                refusal |= MW_CLASS_SPELL_GATE_SKILL_LINE_GRANT;
                break;
            }
        }

        // Stage 6 chunk 6.2 (the coordinator's point 1b): the gate builds no rank handling (a lower rank made active again, ranks learned in order),
        // so a rank of a chain and a form's stance spell never enter it.  Chunk 6.1's coverage found none of either among the gated spells
        if (firstRankSpellId != spellId || sSpellMgr->GetNextSpellInChain(spellId) != 0)
            refusal |= MW_CLASS_SPELL_GATE_RANK_CHAIN;
        if (spellInfo->HasAura(SPELL_AURA_MOD_SHAPESHIFT))
            refusal |= MW_CLASS_SPELL_GATE_STANCE;
        return refusal;
    }

    char const* const ClassSpellGateRefusalNames[MW_CLASS_SPELL_GATE_REFUSAL_COUNT] =
    {
        "no level row",
        "no spell info",
        "character-wide",
        "an owner without a level row",
        "a talent or taught by one",
        "teaches a skill line or a proficiency",
        "a skill line grants it by itself",
        "a level row of a class that does not own it",
        "a rank of a chain",
        "a form's stance spell"
    };

    char const* const ClassSpellLevelFlagNames[8] = { "auto", "item", "trainer", "conditional", "discipline", "flag 0x20", "flag 0x40", "flag 0x80" };
}

std::string MWClassMgr::GetClassSpellGateRefusalText(uint32 refusal)
{
    if (refusal == 0)
        return "gated";
    std::string text;
    for (uint32 bit = 0; bit < MW_CLASS_SPELL_GATE_REFUSAL_COUNT; ++bit)
        if ((refusal & (1u << bit)) != 0)
            text += (text.empty() ? "" : ", ") + std::string(ClassSpellGateRefusalNames[bit]);
    return text;
}

std::string MWClassMgr::GetClassSpellLevelFlagsText(uint8 flags)
{
    std::string text;
    for (uint32 bit = 0; bit < 8; ++bit)
        if ((flags & (1u << bit)) != 0)
            text += (text.empty() ? "" : ", ") + std::string(ClassSpellLevelFlagNames[bit]);
    return text.empty() ? std::string("none") : text;
}

void MWClassMgr::RegisterClassSpellLevel(uint8 world, uint16 classId, uint32 spellId, uint8 level, uint8 flags)
{
    if (_classSpellLevelsBuilt)
    {
        ++_classSpellLevelTotals.refusedRegistrations;
        LOG_ERROR("server.loading", "MWClassMgr: a class spell level row (world {}, class {}, spell {}, level {}) was registered after startup; ignored", uint32(world),
            uint32(classId), spellId, uint32(level));
        return;
    }
    if (spellId == 0 || classId == 0 || world == MW_CLASS_WORLD_NONE)
    {
        ++_classSpellLevelTotals.refusedRegistrations;
        LOG_ERROR("server.loading", "MWClassMgr: a class spell level row with no spell, class or world (world {}, class {}, spell {}, level {}); ignored", uint32(world),
            uint32(classId), spellId, uint32(level));
        return;
    }
    // A level of 0 (mod-everquest's scrolls any class may use, RequiredLevel 0) means from the start
    if (level == 0)
    {
        ++_classSpellLevelTotals.levelZeroRows;
        level = 1;
    }
    ++_classSpellLevelTotals.registeredRows;

    MWClassId cls(world, classId);
    std::vector<MWClassSpellLevel>& rows = _classSpellLevels[spellId];
    for (MWClassSpellLevel& row : rows)
    {
        if (row.cls == cls)
        {
            row.level = std::min(row.level, level);
            row.flags |= flags;
            return;
        }
    }
    MWClassSpellLevel row;
    row.cls = cls;
    row.level = level;
    row.flags = flags;
    rows.push_back(row);
}

void MWClassMgr::BuildClassSpellLevels()
{
    if (_classSpellLevelsBuilt)
        return;
    if (!_ownershipBuilt)
        LOG_ERROR("server.loading", "MWClassMgr: BuildClassSpellLevels ran before BuildClassOwnership: every spell's rule 1 and 2 are judged without ownership");
    uint32 oldMSTime = getMSTime();

    MWClassSpellLevelTotals& totals = _classSpellLevelTotals;
    _classSpellGateRefusals.clear();
    std::map<uint32, std::set<uint32>> refusedSpellsByReason;   // For the log: by reason bit
    for (auto const& spellPair : _classSpellLevels)
    {
        uint32 const spellId = spellPair.first;
        std::vector<MWClassSpellLevel> const& rows = spellPair.second;
        ++totals.spells;
        std::set<uint8> worlds;
        for (MWClassSpellLevel const& row : rows)
        {
            ++totals.rowsByWorld[row.cls.world];
            worlds.insert(row.cls.world);
            for (uint32 bit = 0; bit < 8; ++bit)
                if ((row.flags & (1u << bit)) != 0)
                    ++totals.rowsByFlag[uint8(bit)];
        }
        for (uint8 world : worlds)
            ++totals.spellsByWorld[world];

        uint32 refusal = 0;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            refusal |= MW_CLASS_SPELL_GATE_NO_SPELL_INFO;
        // Rule 1: character-wide.  A character-wide spell is owned by no class, so rules 2 and the owner test say nothing more about it
        if (IsCharacterWideSpell(spellId))
            refusal |= MW_CLASS_SPELL_GATE_CHARACTER_WIDE;
        else
        {
            // Rule 2: every class that owns it has a level row (what keeps a spell two worlds share from being taken from one of them)
            for (MWClassId const& owner : GetSpellOwners(spellId))
            {
                bool hasRow = false;
                for (MWClassSpellLevel const& row : rows)
                    if (row.cls == owner)
                        hasRow = true;
                if (!hasRow)
                    refusal |= MW_CLASS_SPELL_GATE_OWNER_WITHOUT_ROW;
            }
            // A row must be its class's: a module that registers a row for a class its handler does not say owns the spell made an error
            for (MWClassSpellLevel const& row : rows)
                if (!ClassOwnsSpell(row.cls, spellId))
                    refusal |= MW_CLASS_SPELL_GATE_ROW_NOT_OWNED;
        }
        // Rules 3 to 5
        if (spellInfo)
            refusal |= GetSpellDataGateRefusal(spellInfo);

        _classSpellGateRefusals[spellId] = refusal;
        if (refusal == 0)
            ++totals.gatedSpells;
        for (uint32 bit = 0; bit < MW_CLASS_SPELL_GATE_REFUSAL_COUNT; ++bit)
        {
            if ((refusal & (1u << bit)) == 0)
                continue;
            ++totals.refusedByReason[1u << bit];
            refusedSpellsByReason[1u << bit].insert(spellId);
        }
    }
    _classSpellLevelsBuilt = true;

    std::string worldText;
    for (auto const& worldPair : totals.rowsByWorld)
        worldText += Acore::StringFormat("{}world {} {}: {} rows, {} spells", worldText.empty() ? "" : "; ", uint32(worldPair.first), MWWorlds::GetWorldName(worldPair.first),
            worldPair.second, totals.spellsByWorld[worldPair.first]);
    std::string flagText;
    for (auto const& flagPair : totals.rowsByFlag)
        flagText += Acore::StringFormat("{}{} {}", flagText.empty() ? "" : ", ", ClassSpellLevelFlagNames[flagPair.first], flagPair.second);
    std::string refusedText;
    uint32 refusedSpells = totals.spells - totals.gatedSpells;
    for (auto const& reasonPair : totals.refusedByReason)
        refusedText += Acore::StringFormat("{}{} {}", refusedText.empty() ? "" : ", ", GetClassSpellGateRefusalText(reasonPair.first), reasonPair.second);
    LOG_INFO("server.loading", ">> Built MergedWorlds class spell levels in {} ms: {} level rows for {} spells from {} registrations ({} at level 0, kept at 1; {} turned away after startup or with no spell, class or world); "
        "{}; rows by flag: {}; {} gated spells; {} spells with level rows not gated ({})",
        GetMSTimeDiffToNow(oldMSTime), [&totals]() { uint32 count = 0; for (auto const& worldPair : totals.rowsByWorld) count += worldPair.second; return count; }(),
        totals.spells, totals.registeredRows, totals.levelZeroRows, totals.refusedRegistrations, worldText.empty() ? std::string("no world registered rows") : worldText,
        flagText.empty() ? std::string("none") : flagText, totals.gatedSpells, refusedSpells, refusedText.empty() ? std::string("none") : refusedText);
    // Every spell with rows that is not gated, by reason (a spell refused for two reasons is listed under both)
    for (auto const& reasonPair : refusedSpellsByReason)
    {
        std::string idText;
        for (uint32 spellId : reasonPair.second)
            idText += Acore::StringFormat(" {}", spellId);
        LOG_INFO("server.loading", ">> Class spell levels not gated, {}: {} spells:{}", GetClassSpellGateRefusalText(reasonPair.first), uint32(reasonPair.second.size()), idText);
    }
    // 27-T1 (D1063's reach), now that the gate is known
    LogTrainersSellingGatedSpells();
    LOG_INFO("server.loading", " ");
}

std::vector<MWClassSpellLevel> const* MWClassMgr::GetClassSpellLevels(uint32 spellId) const
{
    auto itr = _classSpellLevels.find(spellId);
    return itr != _classSpellLevels.end() ? &itr->second : nullptr;
}

uint8 MWClassMgr::GetClassSpellLevel(MWClassId cls, uint32 spellId) const
{
    if (!cls.IsSet())
        return 0;
    if (std::vector<MWClassSpellLevel> const* rows = GetClassSpellLevels(spellId))
        for (MWClassSpellLevel const& row : *rows)
            if (row.cls == cls)
                return row.level;
    return 0;
}

uint32 MWClassMgr::GetClassSpellGateRefusal(uint32 spellId) const
{
    auto itr = _classSpellGateRefusals.find(spellId);
    if (itr != _classSpellGateRefusals.end())
        return itr->second;
    // Before the build every spell is refused, so nothing can be gated by rows that were not judged
    return _classSpellLevels.count(spellId) != 0 ? uint32(MW_CLASS_SPELL_GATE_OWNER_WITHOUT_ROW) : uint32(MW_CLASS_SPELL_GATE_NO_ROWS);
}
