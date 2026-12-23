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

#include "Battleground.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Guild.h"
#include "Item.h"
#include "Log.h"
#include "MWAbilityLink.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "Pet.h"
#include "Player.h"
#include "QueryResult.h"
#include "RBAC.h"
#include "ScriptMgr.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "TemporarySummon.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "ObjectMgr.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

// MergedWorlds class system: the class set a Player holds (MWClasses.h; MWDevNotes\DESIGN.md section 4, appendix A).  Stage 2a: the Primary is
// the WoW class of the class byte, the Bonus comes from the registered bonus rules, and every slot plays at the character's level.  Stage 3a-2:
// the record (mw_character) is the truth for the Secondary; mod-everquest puts its legacy secondary EverQuest class on only a character that
// had no mw_character row, and the class switch engine (PlayerClassSwitch.cpp) changes it.  Stage 3b-1 (DESIGN.md 4.4, B.5): each class has
// its own level.  The Primary's record mirrors the character's level and experience at every save (kill and quest experience, level-ups,
// death loss and .levelup are the Primary's); a Secondary's record keeps its own, raised only by GiveClassXP (mod-everquest's secondary experience
// pool, D13, until 37-E4 retires it; research 37's share through AwardBodyExperience from then on) and saved as memory holds it; a Secondary plays at min(its own level, the Primary's) and the Bonus at the Primary's.  An effective
// level is never saved.  The Primary's record also holds the talent hold level (TODO T29).
//
// Threads: the set is written by this file and the class switch engine (PlayerClassSwitch.cpp) only.  At login (_LoadClassSet, the setters a module calls from OnPlayerLoadFromDB, and the write at
// the end of LoadFromDB) the player is in no map yet and the login runs on the world thread in World::UpdateSessions, while no map updates.
// Afterwards the setters run on the player's map thread (a class switch in a player update) or on the world thread while the maps are not
// updating (GM commands: chat commands are thread-unsafe packets, run in World::UpdateSessions; console commands run in World::Update).

static_assert(MW_STOCK_POWER_COUNT == MAX_STOCK_POWERS, "MWClassSet::parkedPowers holds the stock powers, the power1..7 columns' (power step P7)");

namespace
{
    uint32 GetClassRecordCreationTime()
    {
        return uint32(GameTime::GetGameTime().count());
    }

    // MergedWorlds powers: a class's powers.  Its registry row's (mw_class.power_mask), or for a WoW class the registry does not know, its
    // ChrClasses power type
    uint32 GetClassPowerMask(MWClassId cls, MWClassInfo const* info)
    {
        if (info)
            return info->PowerMask;
        if (cls.world != MW_WORLD_AZEROTH)
            return 0;
        ChrClassesEntry const* entry = sChrClassesStore.LookupEntry(cls.id);
        return entry && entry->powerType < MAX_POWERS ? (1u << entry->powerType) : 0;
    }

    // A class's main power (the one it shows as a Primary): a WoW class's ChrClasses power type, any other class's lowest power (never the
    // runes, which have no bar); MAX_POWERS for a class with none
    Powers GetClassMainPower(MWClassId cls, MWClassInfo const* info)
    {
        if (cls.world == MW_WORLD_AZEROTH)
            if (ChrClassesEntry const* entry = sChrClassesStore.LookupEntry(cls.id))
                if (entry->powerType < MAX_POWERS)
                    return Powers(entry->powerType);
        uint32 mask = GetClassPowerMask(cls, info) & ~(1u << POWER_RUNE);
        for (uint32 i = 0; i < MAX_POWERS; ++i)
            if ((mask & (1u << i)) != 0)
                return Powers(i);
        return MAX_POWERS;
    }

    // The power a shapeshift form gives (Player::InitDataForForm): cat and ghoul energy, bear rage
    uint32 GetShapeshiftFormPowerMask(ShapeshiftForm form)
    {
        switch (form)
        {
            case FORM_GHOUL:
            case FORM_CAT:
                return 1u << POWER_ENERGY;
            case FORM_BEAR:
            case FORM_DIREBEAR:
                return 1u << POWER_RAGE;
            default:
                return 0;
        }
    }
}

bool Player::HasActiveClass(uint8 world, uint16 classId) const
{
    MWClassId cls(world, classId);
    for (MWActiveClass const& slot : m_mwClassSet.slots)
        if (slot.IsSet() && slot.cls == cls)
            return true;
    return false;
}

// Stage 5 (chunk 5.1, D51; Player.h): the WoW classes the class rules answer for.  The Primary's is the class byte's (equal to the slot except inside a
// Primary change before its reload sets the new byte); the Secondary's and the Bonus's from their slots.  Stage 5b (chunk 5b.1): the byte counts
// unless it is a stand-in (m_mwClassByteIsStandIn), which is decided where the byte is set, not by the slot: so inside a Primary change between a
// WoW class and a class of another world the rules answer for the outgoing Primary until the reload sets the new byte, in both directions (chunk
// 5.1's reason for taking the byte, kept), and a stand-in never counts, also before the set is loaded (the first lines of a login).  For a
// character whose Primary is a WoW class the flag is always false and the slot always of Azeroth: the answer is the one chunk 5.1 gave.  Three slot
// reads per call: IsClass asks it on every update (the rune fences)
uint32 Player::GetWowClassRuleMask() const
{
    uint8 const classByte = getClass();
    uint32 const byteBit = (classByte > 0 && classByte <= 32 && !m_mwClassByteIsStandIn) ? (1u << (classByte - 1)) : 0u;
    if (!m_mwClassSet.loaded)
        return byteBit;

    uint32 mask = 0;
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[i];
        if (!slot.IsSet())
            continue;
        if (i == MW_CLASS_SLOT_PRIMARY)
            mask |= byteBit;
        else if (slot.cls.world == MW_WORLD_AZEROTH && slot.cls.id > 0 && slot.cls.id <= 32)
            mask |= 1u << (slot.cls.id - 1);
    }
    return mask;
}

bool Player::IsPrimaryWowClass(uint8 wowClass) const
{
    if (wowClass == 0 || getClass() != wowClass || m_mwClassByteIsStandIn)
        return false;
    if (!m_mwClassSet.loaded)
        return true;
    return m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].IsSet();
}

bool Player::SatisfiesPrimaryClassMask(uint32 classMask) const
{
    if (m_mwClassByteIsStandIn)
        return (classMask & CLASSMASK_ALL_PLAYABLE) == CLASSMASK_ALL_PLAYABLE;
    return (classMask & getClassMask()) != 0;
}

bool Player::HasWowClassIn(uint32 classMask) const
{
    if ((classMask & CLASSMASK_ALL_PLAYABLE) == CLASSMASK_ALL_PLAYABLE)
        return true;
    return (classMask & GetWowClassRuleMask()) != 0;
}

SkillRaceClassInfoEntry const* Player::GetSkillRaceClassInfoForClasses(uint32 skill) const
{
    uint8 const classByte = getClass();
    if (SkillRaceClassInfoEntry const* entry = GetSkillRaceClassInfo(skill, getRace(), classByte))
        return entry;
    uint32 const others = GetWowClassRuleMask() & ~((classByte > 0 && classByte <= 32) ? (1u << (classByte - 1)) : 0u);
    for (uint8 wowClass = 1; wowClass <= 32 && others != 0; ++wowClass)
        if ((others & (1u << (wowClass - 1))) != 0)
            if (SkillRaceClassInfoEntry const* entry = GetSkillRaceClassInfo(skill, getRace(), wowClass))
                return entry;
    return nullptr;
}

SkillRaceClassInfoEntry const* Player::GetSkillRaceClassInfoForClasses(uint32 skill, uint8 race, uint8 classByte, std::vector<MWClassId> const& classes)
{
    if (SkillRaceClassInfoEntry const* entry = GetSkillRaceClassInfo(skill, race, classByte))
        return entry;
    for (MWClassId const& cls : classes)
        if (cls.world == MW_WORLD_AZEROTH && cls.id != classByte && cls.id > 0 && cls.id <= 32)
            if (SkillRaceClassInfoEntry const* entry = GetSkillRaceClassInfo(skill, race, uint8(cls.id)))
                return entry;
    return nullptr;
}

uint8 Player::GetWowClassRealLevel(uint8 wowClass) const
{
    if (wowClass == 0)
        return 0;
    if (!m_mwClassSet.loaded)
        return IsPrimaryWowClass(wowClass) ? GetLevel() : 0;     // Stage 5b: never a stand-in byte's
    if (IsPrimaryWowClass(wowClass))
        return GetClassRealLevel(MW_CLASS_SLOT_PRIMARY);
    for (uint8 i = MW_CLASS_SLOT_PRIMARY + 1; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[i];
        if (slot.IsSet() && slot.cls == MWClassId(MW_WORLD_AZEROTH, wowClass))
            return GetClassRealLevel(i);
    }
    return 0;
}

// Stage 5 (chunk 5.2): the rule mask's classes, the class byte's first.  Reads the player's own set; its own thread
std::vector<uint8> Player::GetWowClassesForRules() const
{
    std::vector<uint8> classes;
    uint32 const mask = GetWowClassRuleMask();
    uint8 const classByte = getClass();
    if (classByte > 0 && classByte <= 32 && (mask & (1u << (classByte - 1))) != 0)
        classes.push_back(classByte);
    for (uint8 wowClass = 1; wowClass <= 32; ++wowClass)
        if (wowClass != classByte && (mask & (1u << (wowClass - 1))) != 0)
            classes.push_back(wowClass);
    return classes;
}

// Stage 5 (chunk 5.2, D65): a racial ability that differs by class (Blood Fury, Arcane Torrent) is had in the class byte's version only; every other
// line's class-masked abilities are open to each active WoW class.  The character-wide skill reasons are frozen at startup (any thread)
uint32 Player::GetWowClassMaskForSkillLine(uint32 skillId) const
{
    if ((sMWClassMgr->GetCharacterWideSkillReasons(skillId) & MW_CHARACTER_WIDE_RACIAL) != 0)
        return getClassMask();
    return GetWowClassRuleMask();
}

// Stage 5 (chunk 5.1, D52): the Death Knight is an active WoW class (the block itself always exists)
bool Player::HasRunes() const
{
    return (GetWowClassRuleMask() & (1u << (CLASS_DEATH_KNIGHT - 1))) != 0;
}

// Stage 5 (chunk 5.3, D53; Player.h, research 10 section 5.3): talents by class.  The Primary's class is the class byte's (as GetWowClassRuleMask
// takes it: equal to the slot except inside a Primary change before its reload, and the talents are only loaded after the reload set the byte),
// and only while the Primary slot holds a WoW class (a stand-in byte, stage 5b, has no talents, D79); the Secondary's is its slot's.  The two are
// never the same class (D61).  Startup stores and the player's own set: the player's thread
uint8 Player::GetTalentClassSlot(uint32 talentTabId) const
{
    TalentTabEntry const* talentTab = sTalentTabStore.LookupEntry(talentTabId);
    if (!talentTab)
        return MAX_MW_CLASS_SLOTS;
    uint32 const tabClassMask = talentTab->ClassMask & CLASSMASK_ALL_PLAYABLE;
    if ((tabClassMask & getClassMask()) != 0 && IsPrimaryWowClass(getClass()))
        return MW_CLASS_SLOT_PRIMARY;
    if (HasWowSecondaryForTalents())
    {
        uint16 const secondaryClass = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].cls.id;
        if ((tabClassMask & (1u << (secondaryClass - 1))) != 0)
            return MW_CLASS_SLOT_SECONDARY;
    }
    return MAX_MW_CLASS_SLOTS;
}

uint8 Player::GetTalentSpellClassSlot(uint32 talentSpellId) const
{
    TalentSpellPos const* talentPos = GetTalentSpellPos(talentSpellId);
    if (!talentPos)
        return MAX_MW_CLASS_SLOTS;
    TalentEntry const* talentInfo = sTalentStore.LookupEntry(talentPos->talent_id);
    return talentInfo ? GetTalentClassSlot(talentInfo->TalentTab) : uint8(MAX_MW_CLASS_SLOTS);
}

bool Player::HasWowSecondaryForTalents() const
{
    if (!m_mwClassSet.loaded)
        return false;
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    return secondary.IsSet() && secondary.cls.world == MW_WORLD_AZEROTH && secondary.cls.id > 0 && secondary.cls.id <= 32;
}

uint32 Player::GetUsedTalentPoints(uint8 slot) const
{
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return m_usedTalentCount;
    return slot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents() ? m_mwSecondaryUsedTalentCount : 0;
}

// Stage 6 chunk 6.4a (research 11a sections 4.1 and 8): a WoW Secondary's free points are its allowance less what its live build spent, and 0 when
// that build cannot be changed (its Primary version) or is over its allowance.  Chunk 5.3's automatic reset of a Secondary over its allowance
// (_InitSecondaryTalentsForLevel) and the class set sent again for a point spent (_SendClassSetIfTalentPointsChanged) are gone: nothing is reset
// by a level (D120), and the builds message carries the points (D129)
uint32 Player::GetClassFreeTalentPoints(uint8 slot) const
{
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return GetFreeTalentPoints();
    if (slot != MW_CLASS_SLOT_SECONDARY || !HasWowSecondaryForTalents() || !CanChangeTalentsOfSlot(MW_CLASS_SLOT_SECONDARY))
        return 0;
    uint32 const allowance = CalculateTalentsPoints(MW_CLASS_SLOT_SECONDARY);
    return allowance > m_mwSecondaryUsedTalentCount ? allowance - m_mwSecondaryUsedTalentCount : 0;
}

// Stage 5 (chunk 5.3, D59): the class of a glyph is its item's AllowableClass.  Research 10 section 12 asked whether glyph spells are owned by a
// class; read for chunk 5.3 from the env's data (scratch\s53\glyphcheck.py): neither the glyph items' spells nor the glyph auras
// (GlyphProperties.SpellId) are on any SkillLineAbility row, so the ownership classifier owns none of them, and the aura's spell family is not the
// class's for 9 of the 353 glyph items (three custom items share one aura across three classes), while every class glyph item names exactly one
// class.  So: the cast item's AllowableClass, else (a GM's .cast of the glyph spell, .mwclass glyph) the union over the glyph items that apply this
// glyph, built once from the item store (frozen after startup; a function-local static is built once, safely, whichever thread asks first).  Stage
// 6 chunk 6.4c: the interim rule that only the Primary's class's glyphs go into the six sockets is gone; CheckGlyphSocket puts this mask to the
// page's class
uint32 Player::GetGlyphClassMask(uint32 glyphId, Item const* castItem)
{
    if (castItem && castItem->GetTemplate())
        return uint32(castItem->GetTemplate()->AllowableClass);

    static std::unordered_map<uint32, uint32> const glyphClassMasks = []()
    {
        std::unordered_map<uint32, uint32> masks;
        for (auto const& itemPair : *sObjectMgr->GetItemTemplateStore())
        {
            ItemTemplate const& item = itemPair.second;
            if (item.Class != ITEM_CLASS_GLYPH)
                continue;
            for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            {
                SpellInfo const* spellInfo = item.Spells[i].SpellId > 0 ? sSpellMgr->GetSpellInfo(uint32(item.Spells[i].SpellId)) : nullptr;
                if (!spellInfo)
                    continue;
                for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
                    if (spellInfo->Effects[effect].Effect == SPELL_EFFECT_APPLY_GLYPH && spellInfo->Effects[effect].MiscValue > 0)
                        masks[uint32(spellInfo->Effects[effect].MiscValue)] |= uint32(item.AllowableClass);
            }
        }
        return masks;
    }();
    auto itr = glyphClassMasks.find(glyphId);
    return itr != glyphClassMasks.end() ? itr->second : 0u;
}

// The login's mw_character_class rows (CHAR_SEL_MW_CHARACTER_CLASSES), read once: LoadFromDB needs the Primary's record before it composes the
// class byte, and _LoadClassSet keeps them all (a result set is read forward once)
std::vector<MWClassRecordRow> Player::_ReadClassRecords(PreparedQueryResult classesResult)
{
    std::vector<MWClassRecordRow> records;
    if (classesResult)
    {
        do
        {
            Field* fields = classesResult->Fetch();
            MWClassRecordRow row;
            row.world = fields[0].Get<uint8>();
            row.key = fields[1].Get<uint32>();
            row.classId = fields[2].Get<uint16>();
            row.level = fields[3].Get<uint8>();
            row.xp = fields[4].Get<uint32>();
            row.flags = fields[5].Get<uint32>();
            row.talentHoldLevel = fields[6].Get<uint8>();
            row.peakLevel = fields[7].Get<uint8>();     // Stage 6 chunk 6.1 (W1)
            records.push_back(row);
        } while (classesResult->NextRow());
    }
    return records;
}

// Stage 5b (chunk 5b.1, research 10 section 7.4 item 2, D74): the record names the Primary, and the class byte is settled from it before anything
// reads it.  No mw_character row, or a row whose Primary is of Azeroth (or names no world): nothing is resolved here and the byte is
// characters.class, exactly as before (a GM class change still moves the Primary, _LoadClassSet).  A row whose Primary is of another world: its
// class id is its record's (mw_character_class at (world, key), else the key: a Norrath record's key is its class id, D75), and it is resolved
// when the registry knows the class, the world has a class handler, the class has a valid stand-in (MWClassMgr::GetClassByte) and the race has
// create info for that stand-in (the loaders and the client index by it).  Then the stand-in IS the byte; a characters.class that differs (the
// registry's stand-in edited, or the column changed by hand) is logged and the next save writes the stand-in.  One that cannot be resolved
// refuses the login (false, an error line), as LoadFromDB refuses other broken rows: falling back to "the Primary follows the byte" would make
// the stand-in a real class over the other class's live rows (research 10 section 9, risk 5).  Nothing is written.  The world thread (a login)
bool Player::_ResolveLoginPrimary(PreparedQueryResult characterResult, std::vector<MWClassRecordRow> const& records, uint8 race, uint8 characterClass,
    MWLoginPrimary& loginPrimary) const
{
    loginPrimary = MWLoginPrimary();
    if (!characterResult)
        return true;
    Field* fields = characterResult->Fetch();
    uint8 const primaryWorld = fields[2].Get<uint8>();
    uint32 const primaryKey = fields[3].Get<uint32>();
    if (primaryWorld == MW_WORLD_AZEROTH || primaryWorld == MW_CLASS_WORLD_NONE)
        return true;

    uint16 classId = uint16(primaryKey);
    for (MWClassRecordRow const& row : records)
        if (row.world == primaryWorld && row.key == primaryKey)
            classId = row.classId;
    MWClassId const cls(primaryWorld, classId);
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();

    std::string problem;
    uint8 const classByte = sMWClassMgr->GetClassByte(cls);
    if (!sMWClassMgr->GetClassInfo(cls))
        problem = "the class registry (mw_class) has no such class";
    else if (!sMWClassMgr->GetWorldHandler(primaryWorld))
        problem = "its world has no class handler";
    else if (classByte == 0)
        problem = "it has no valid stand-in WoW class (mw_class.standin_wow_class)";
    else if (!sObjectMgr->GetPlayerInfo(race, classByte))
        problem = Acore::StringFormat("race {} has no create info for its stand-in class {}", uint32(race), uint32(classByte));
    if (!problem.empty())
    {
        LOG_ERROR("entities.player", "Player::LoadFromDB: player {} ({}) has Primary class ({}, {}, key {}) in mw_character, which cannot be loaded: {}. The login is refused",
            GetName(), lowGuid, uint32(primaryWorld), uint32(classId), primaryKey, problem);
        return false;
    }

    if (characterClass != classByte)
        LOG_ERROR("entities.player", "Player::LoadFromDB: player {} ({}) has class {} in `characters` but its Primary class {} ({}, {}) stands in as class {}. The class is {}, and the next save writes it",
            GetName(), lowGuid, uint32(characterClass), sMWClassMgr->GetClassName(cls), uint32(primaryWorld), uint32(classId), uint32(classByte), uint32(classByte));
    loginPrimary.otherWorld = true;
    loginPrimary.cls = cls;
    loginPrimary.key = primaryKey;
    loginPrimary.classByte = classByte;
    return true;
}

// Reads mw_character and mw_character_class.  A character with no mw_character row (every character on its first login after the rewrite)
// gets one made here in memory from its legacy classes (DESIGN.md 4.6): Primary = the WoW class, no role or alignment, flagged as made from
// legacy.  The Secondary is the legacy module's: mod-everquest puts its current secondary class on in OnPlayerLoadFromDB, right after this.
// The new rows are written at the end of LoadFromDB (_PersistClassSetNow), in their own transaction.  Stage 5b (chunk 5b.1): a Primary of another
// world comes from the record (loginPrimary, resolved by LoadFromDB before the class byte was composed from it)
void Player::_LoadClassSet(PreparedQueryResult characterResult, std::vector<MWClassRecordRow> const& records, PreparedQueryResult powersResult,
    MWLoginPrimary const& loginPrimary)
{
    MWClassSet& classSet = m_mwClassSet;
    classSet = MWClassSet();

    uint8 wowClass = getClass();
    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();

    classSet.records = records;
    // Stage 6 chunk 6.2 (W1, the coordinator's point 1a): a class's peak level is the highest own level it has had, so it holds at least the level and
    // the death hold its record has now.  Chunk 6.1's rows were never written with one (0), and a first change of a level could be downwards
    for (MWClassRecordRow& row : classSet.records)
        row.peakLevel = std::max({ row.peakLevel, row.level, row.talentHoldLevel });

    // Stage 2a: the Primary is the class byte's WoW class.  Stage 5b (chunk 5b.1, D74): unless the row names a Primary of another world, whose
    // stand-in the byte is (LoadFromDB): then the Primary is that class, keyed as its record is
    MWActiveClass& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (loginPrimary.otherWorld)
    {
        primary.cls = loginPrimary.cls;
        primary.key = loginPrimary.key;
    }
    else
    {
        primary.cls = MWClassId(MW_WORLD_AZEROTH, wowClass);
        primary.key = wowClass;
    }

    if (characterResult)
    {
        classSet.rowLoaded = true;
        Field* fields = characterResult->Fetch();
        classSet.role = fields[0].Get<uint8>();
        classSet.alignment = fields[1].Get<uint8>();
        uint8 primaryWorld = fields[2].Get<uint8>();
        uint32 primaryKey = fields[3].Get<uint32>();
        uint8 secondaryWorld = fields[4].Get<uint8>();
        uint32 secondaryKey = fields[5].Get<uint32>();
        classSet.activeInventory = fields[6].Get<uint8>();
        classSet.flags = fields[7].Get<uint32>();
        classSet.secondaryRole = fields[8].Get<uint8>();

        if (classSet.role >= MAX_MW_ROLES)
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had role {} in mw_character, which is not a role. It is unset", lowGuid, classSet.role);
            classSet.role = MW_ROLE_UNSET;
            classSet.dirty = true;
        }
        if (classSet.secondaryRole >= MAX_MW_ROLES)
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had secondary role {} in mw_character, which is not a role. It is unset", lowGuid, classSet.secondaryRole);
            classSet.secondaryRole = MW_ROLE_UNSET;
            classSet.dirty = true;
        }
        // Stage 2b (D39): the two roles always differ.  Equal set roles cannot come from Player::SetRoles; a row that has them (written by hand) is
        // read as having no roles, and the next save writes that
        if (classSet.role != MW_ROLE_UNSET && classSet.role == classSet.secondaryRole)
        {
            LOG_ERROR("entities.player.loading", "Player::_LoadClassSet: player {} had the same role {} as its primary and secondary role in mw_character. Both are unset",
                lowGuid, classSet.role);
            classSet.role = MW_ROLE_UNSET;
            classSet.secondaryRole = MW_ROLE_UNSET;
            classSet.dirty = true;
        }
        if (classSet.alignment >= MAX_MW_ALIGNMENTS)
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had alignment {} in mw_character, which is not an alignment. It is unset", lowGuid, classSet.alignment);
            classSet.alignment = MW_ALIGNMENT_UNSET;
            classSet.dirty = true;
        }

        // A class byte changed outside the class system (a GM class change) moves the Primary with it.  Stage 5b: a Primary of another world was
        // taken from the row (loginPrimary) and is not moved
        if (!loginPrimary.otherWorld && (primaryWorld != MW_WORLD_AZEROTH || primaryKey != wowClass))
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had Primary class ({}, {}) in mw_character but is class {}. The Primary follows the class",
                lowGuid, primaryWorld, primaryKey, wowClass);
            classSet.dirty = true;
        }

        if (secondaryWorld != MW_CLASS_WORLD_NONE)
        {
            // A WoW or EverQuest record's class id is its key; a record of another kind of key says which class it is now
            uint16 secondaryClassId = uint16(secondaryKey);
            for (MWClassRecordRow const& row : classSet.records)
                if (row.world == secondaryWorld && row.key == secondaryKey)
                    secondaryClassId = row.classId;

            MWActiveClass& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];
            secondary.cls = MWClassId(secondaryWorld, secondaryClassId);
            secondary.key = secondaryKey;
        }
    }
    else
    {
        classSet.flags |= MW_CHARACTER_FLAG_BOOTSTRAPPED_FROM_LEGACY;
        classSet.dirty = true;
    }

    // Power step P7: the stock power values a class switch parked (mw_character_power).  The runes and an index from 7 are never parked; a row
    // of one is left alone in the database and not used
    if (powersResult)
    {
        do
        {
            Field* fields = powersResult->Fetch();
            uint8 power = fields[0].Get<uint8>();
            if (power >= MW_STOCK_POWER_COUNT || power == POWER_RUNE)
            {
                LOG_ERROR("entities.player.loading", "Player::_LoadClassSet: player {} has a parked value of power {} in mw_character_power, which is not a power that is parked. It is ignored",
                    lowGuid, power);
                continue;
            }
            classSet.parkedPowerMask |= 1u << power;
            classSet.parkedPowers[power] = fields[1].Get<uint32>();
        } while (powersResult->NextRow());
    }

    // The Primary's talent hold level is its record's (a character made from its legacy classes has none until a module brings one over)
    for (MWClassRecordRow const& row : classSet.records)
        if (row.world == primary.cls.world && row.key == primary.key)
            classSet.talentHoldLevel = row.talentHoldLevel;

    classSet.loaded = true;
    classSet.ownLevel = GetLevel();
    // Stage 10 chunk 10.10b: an owned Primary's record wins over characters.level (a crash between a link's commit and the next save, a GM level
    // change): brought together at the first settled update (_UpdateOwnedPrimaryLevel; nothing for a WoW or EverQuest Primary)
    m_mwOwnedLevelCheck = true;
    _RecomputeClassSet();
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        classSet.lastSentRealLevels[i] = classSet.slots[i].realLevel;
        classSet.lastSentLevels[i] = classSet.slots[i].level;
    }
    // 31-B22: the login load takes the lent state silently (modules read IsClassLent at their own login point)
    _NotifyClassLentChanges("the login", true);
}

// The Primary's own level: the character's.  In a game identity form (RO, CoH: the character cannot use its class abilities,
// OnPlayerCanUseClassAbilities) the unit's level is the form's, so the last own level is kept; the forms set their flag before they change the
// level going in and clear it before they put it back going out (TODO T14).  Stage 3b-2: nor while the world clamp is on (the unit's level is
// the play level then; the clamp sets its state before it moves the level and clears it before it moves it back).  Stage 10 chunk 10.2: nor
// while a form that ended is putting the own level back (Player::EndGameForm): its flag goes off a few lines before its SetLevel, and in
// between the unit's level is still the form's
uint8 Player::_GetClassSetLevel()
{
    if (m_mwClassSet.ownLevel == 0 || (m_mwClassSet.worldClampLevel == 0 && sScriptMgr->OnPlayerCanUseClassAbilities(this)))
    {
        if (m_mwGameFormLevelPutBack != 0 && m_mwClassSet.ownLevel != 0)
        {
            if (GetLevel() != m_mwGameFormLevelPutBack)
                return m_mwClassSet.ownLevel;
            m_mwGameFormLevelPutBack = 0;
        }
        m_mwClassSet.ownLevel = GetLevel();
    }
    return m_mwClassSet.ownLevel;
}

// The Bonus from the rules, each slot's registry row and level, and the cached masks
void Player::_RecomputeClassSet()
{
    MWClassSet& classSet = m_mwClassSet;
    MWActiveClass& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];
    MWActiveClass& bonus = classSet.slots[MW_CLASS_SLOT_BONUS];

    // The Bonus has no record of its own while it is only a Bonus (D5): its key is its class id
    MWClassId bonusClass = sMWClassMgr->GetBonusClass(primary.cls, secondary.cls);
    bonus = MWActiveClass();
    if (bonusClass.IsSet())
    {
        bonus.cls = bonusClass;
        bonus.key = bonusClass.id;
    }

    classSet.activeWowClassMask = 0;
    classSet.activePowerMask = 0;
    classSet.activeWorldMask = 0;
    for (MWActiveClass& slot : classSet.slots)
    {
        if (!slot.IsSet())
        {
            slot = MWActiveClass();
            continue;
        }
        slot.info = sMWClassMgr->GetClassInfo(slot.cls);

        // Only a real WoW class counts as an active WoW class: a stand-in byte never does (DESIGN.md 4.5)
        if (slot.cls.world == MW_WORLD_AZEROTH && slot.cls.id > 0 && slot.cls.id <= 32)
            classSet.activeWowClassMask |= 1u << (slot.cls.id - 1);
        classSet.activePowerMask |= GetClassPowerMask(slot.cls, slot.info);
        if (slot.cls.world < 32)
            classSet.activeWorldMask |= 1u << slot.cls.world;
    }

    // 31-B22 (research 31 Revision 2a, D2010): the Secondary is lent when it is of the Primary's world and that world's handler lends it.  The two
    // slots only: no place, form or pending switch
    classSet.lentSlotMask = 0;
    if (primary.IsSet() && secondary.IsSet() && primary.cls.world == secondary.cls.world)
        if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(secondary.cls.world))
            if (handler->LendsSecondaryClass(secondary.cls.id))
                classSet.lentSlotMask |= 1u << MW_CLASS_SLOT_SECONDARY;

    _RecomputeClassLevels();
    _UpdateActivePowers();
    // MW-DEV 75a (PLAN-75a section 3 "Marks"): every class set change comes through here; SMSG_MW_SPELL_OWNERS is built again at the next update (a
    // mark at a load is harmless: the login's send is forced)
    MarkSpellOwnersChanged();
}

// MergedWorlds powers (ask 16; MWDevNotes research 08 section 7.1).  Threads: as the class set (above): the player's map thread, or the world
// thread while the player is in no map or the maps are not updating.  m_mwFormPowerMask is written only by SetFormPowerMask, which the game
// modules call from their form entry and exit: a map arrival (OnPlayerSendInitialPacketsBeforeAddToMap, the player in no map yet: the login, or
// MSG_MOVE_WORLDPORT_ACK handled in World::UpdateSessions while the maps are not updating), a GM command (maps not updating), or the player's
// own map thread (a test command turning a form on or off in the world)
uint32 Player::GetClassSetPowerMask() const
{
    if (m_mwClassSet.loaded)
        return m_mwClassSet.activePowerMask;
    // Before the class set is loaded (a character being created, a login before _LoadClassSet): the class byte's WoW class
    MWClassId wowClass(MW_WORLD_AZEROTH, getClass());
    return GetClassPowerMask(wowClass, sMWClassMgr->GetClassInfo(wowClass));
}

uint32 Player::GetClassesPowerMask(std::vector<MWClassId> const& classes)
{
    uint32 mask = 0;
    for (MWClassId const& cls : classes)
        if (cls.IsSet())
            mask |= GetClassPowerMask(cls, sMWClassMgr->GetClassInfo(cls));
    return mask;
}

uint32 Player::GetActivePowerMask() const
{
    // A game identity form is the whole character: its mask replaces the classes' (research 08 7.1, until those games' classes join the set)
    if (m_mwFormPowerMask != 0)
        return m_mwFormPowerMask;
    // A shapeshift form with a power of its own has that power while it lasts (a Druid has both anyway; a ghoul can be any class)
    return GetClassSetPowerMask() | GetShapeshiftFormPowerMask(GetShapeshiftForm());
}

bool Player::HasActivePowerType(Powers power)
{
    // The stock hook (OnPlayerHasActivePowerType) is not asked any more: the classes decide.  mod-everquest's answer is gone, and
    // mod-multi-class's "every power" answer, which every env's copy of that module still gives, would switch the rule off
    return IsValidPowerIndex(power) && (GetActivePowerMask() & (1u << power)) != 0;
}

void Player::SetFormPowerMask(uint32 mask, Powers displayPower /*= POWER_MANA*/)
{
    m_mwFormDisplayPower = displayPower;
    if (m_mwFormPowerMask == mask)
        return;
    LOG_DEBUG("entities.player", "Player::SetFormPowerMask: player {} ({}) form power mask 0x{:X} -> 0x{:X}", GetName(), GetGUID().GetCounter(),
        m_mwFormPowerMask, mask);
    m_mwFormPowerMask = mask;
    // Stage 3b-2: a form's start or end is where the world clamp stands down or may apply again; worked out at the next update, never here
    RequestWorldLevelClampCheck();
    // The maxima follow at once: a power the form does not have clamps to 0 now, and the module puts back the values it saved after it cleared
    // the mask; the form's own index from 8 gets its maximum (its module's hook), and the one of the form left clamps to 0.  The displayed
    // power is the module's to set
    if (CanModifyStats())
        UpdateAllMaxPowers();
}

// =====================================================================================================================================================
// Stage 10 chunk 10.2 (MWDevNotes research 15 section 4.5, TODO T24): the core holds a game form's seam.  Before it each form module took "the
// character's own values" from the live unit into a copy of its own and wrote that copy at every save, so a direct teleport from a Midgard map to a
// Primal Earth map (mod-cityofheroes' arrival hook runs before mod-rowow's) let the City of Heroes form take the Ragnarok form's level, experience,
// money and health as the character's own and save them.  Now the values are taken once, here, never while a form is on, and a form is left on its
// own map before a transfer to another world (LeaveGameFormForTransfer, called from Player::TeleportTo).  Threads: the player's own state on the
// player's own thread (its map thread, or the world thread while it is in no map or the maps are not updating): the forms' modules call these from
// their entry and leave (the arrival hooks, the map changes, their commands), TeleportTo from whichever thread runs the player, the saves from the
// thread that saves; no other player reads them
bool Player::BeginGameForm(uint8 world)
{
    MarkCurrenciesChanged(); // MW-DEV 21.1: gold leaves the money field (a refused begin changes nothing, and the bytes compare)
    MWGameFormHandler* handler = sMWClassMgr->GetGameFormHandler(world);
    // Stage 10 chunk 10.11 (research 15a D382): a form plays the Primary's own game character, so it goes on only while the Primary is of the form's
    // world.  A character that crossed a border with its set as it was (dead, or a switch that could not run) stays as itself until the arrival repair
    // seats such a Primary, which then puts the map's form on (Player::_UpdateBorderArrival).  Not an error: logged as information
    if (m_mwClassSet.loaded && GetPrimaryClass().cls.world != world)
    {
        LOG_INFO("server.mwclass", "Player::BeginGameForm: player {} ({}) on map {}: the form of world {} waits: the Primary {} is not of that world", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(world), sMWClassMgr->GetClassName(GetPrimaryClass().cls));
        return false;
    }
    // Stage 10 chunk 10.12's fix batch (review S4): nor while the set does not fit the map stood on (a Primary of the world with a Secondary the place
    // does not take: step S, until the arrival repair's switch puts the form on).  The map itself, not DoesClassSetFitHere's flag, so a form asked for
    // before the arrival's check is set is judged the same
    if (m_mwClassSet.loaded && !DoesClassSetFitPlace(MapWorlds::GetWorldOfMap(GetMapId()), MapWorlds::GetPlaneOfMap(GetMapId())))
    {
        LOG_INFO("server.mwclass", "Player::BeginGameForm: player {} ({}) on map {}: the form of world {} waits: the class set does not fit this place yet", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(world));
        return false;
    }
    // MW-DEV 18.27 1C-H (F1): nor while the character service's picks wait to land: their switch cannot run in a form, and the form would play the class
    // they replace.  The landing puts it on (_ReleaseServicePickForm)
    if (HasPendingServicePicks())
    {
        if (!m_mwServicePickFormTold)
            LOG_INFO("server.mwclass", "Player::BeginGameForm: player {} ({}) on map {}: the form of world {} waits: the character service's picks land first", GetName(),
                GetGUID().GetCounter(), GetMapId(), uint32(world));
        m_mwServicePickFormTold = true;
        return false;
    }
    char const* refusal = nullptr;
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE)
        refusal = "another world's form is on";
    else if (m_mwGameFormHeld)
        refusal = "a transfer to another world is under way (the hold)";
    else if (!handler)
        refusal = "the world has no game form handler";
    else if (!handler->WantsGameForm(this, GetMapId()))
        refusal = "its form handler does not want the map the character is on";
    if (refusal)
    {
        LOG_ERROR("server.mwclass", "Player::BeginGameForm: player {} ({}) on map {}: the form of world {} is refused: {} (form on: world {}, hold {})", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(world), refusal, uint32(m_mwGameFormWorld), m_mwGameFormHeld ? "on" : "off");
        return false;
    }

    static_assert(MW_STOCK_POWER_COUNT == MAX_STOCK_POWERS, "MWGameFormOwnValues::powers holds the stock powers");
    MWGameFormOwnValues& own = m_mwGameFormOwn;
    own = MWGameFormOwnValues();
    own.level = GetLevel();
    own.xp = GetUInt32Value(PLAYER_XP);
    own.money = GetMoney();
    own.health = GetHealth();
    for (uint8 i = 0; i < MAX_STOCK_POWERS; ++i)
        own.powers[i] = GetPower(Powers(i));
    own.powerType = uint8(getPowerType());
    m_mwGameFormWorld = world;
    m_mwGameFormLevelPutBack = 0;
    // MW-DEV stage 10 chunk 10.5 (TODO T108 e): the class spells' list again, its locked entries dormant in the form (at the next safe point)
    m_mwClassSpellsFormResend = true;
    // MW-DEV 75a (PLAN-75a section 3 item 5): a form only marks the spell owners' list (a module's answer may change with it)
    MarkSpellOwnersChanged();
    // 30-M4 (plan B3 "form enter/leave", spec 4.5): no recompute; the Meta state again for its stat block's inert flags (at the next update).
    // 30-M3b-core: the numbers that depend on the form (site 1's world rule, 7's crit chance, 8's attack timers) are worked out again then too
    MarkMetaStateDirty();
    OnMetaGameFormChanged();
    // MergedWorlds 29-L T3 (spec 3.8): the Identity Apparition goes at once when a game form starts (there is no player hook for a form start; the
    // player's own thread runs this, see above).  Not before the player is in the world (a form begun during the login has no apparition)
    if (IsInWorld())
        MWAbilityLink::RemoveNow(this, "game form");
    LOG_DEBUG("server.mwclass", "Player::BeginGameForm: player {} ({}) on map {} takes the form of world {} ({}); own level {}, money {}, health {}", GetName(),
        GetGUID().GetCounter(), GetMapId(), uint32(world), handler->GetName(), uint32(own.level), own.money, own.health);
    return true;
}

void Player::EndGameForm(uint8 world)
{
    MarkCurrenciesChanged(); // MW-DEV 21.1: gold comes back to the money field
    if (m_mwGameFormWorld != world)
    {
        LOG_ERROR("server.mwclass", "Player::EndGameForm: player {} ({}): the form of world {} ends, but the form on is world {}; nothing changed", GetName(),
            GetGUID().GetCounter(), uint32(world), uint32(m_mwGameFormWorld));
        return;
    }
    m_mwGameFormWorld = MW_CLASS_WORLD_NONE;
    // The module puts the own level back after its flag is off (the hook answers "abilities usable" in between): until the unit holds it again,
    // the unit's level is still the form's (_GetClassSetLevel, _ApplyGameFormOwnValues)
    m_mwGameFormLevelPutBack = m_mwGameFormOwn.level;
    m_mwGameFormEnded = true;
    m_mwGameFormEndedAtMS = uint64(GameTime::GetGameTimeMS().count());
    // MW-DEV stage 10 chunk 10.5 (TODO T108 e): the class spells' list again, its locked entries back in the spell book (at the next safe point)
    m_mwClassSpellsFormResend = true;
    // MW-DEV 75a (PLAN-75a section 3 item 5): the form's end marks the spell owners' list too
    MarkSpellOwnersChanged();
    // 30-M4 (plan B3, spec 4.5): the Meta state again for its inert flags (at the next update).  30-M3b-core: and the form-dependent numbers
    MarkMetaStateDirty();
    OnMetaGameFormChanged();
}

void Player::SetGameFormOwnPower(Powers power, uint32 value)
{
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE || uint32(power) >= MAX_STOCK_POWERS)
        return;
    m_mwGameFormOwn.powers[power] = value;
}

uint32 Player::GetGameFormEndedMSAgo() const
{
    if (!m_mwGameFormEnded)
        return 0xFFFFFFFF;
    uint64 const now = uint64(GameTime::GetGameTimeMS().count());
    return now <= m_mwGameFormEndedAtMS ? 0 : uint32(std::min<uint64>(now - m_mwGameFormEndedAtMS, 0xFFFFFFFE));
}

bool Player::LeaveGameFormForTransfer(WorldLocation const& destination, uint32 options)
{
    uint8 const world = m_mwGameFormWorld;
    MWGameFormHandler* handler = world != MW_CLASS_WORLD_NONE ? sMWClassMgr->GetGameFormHandler(world) : nullptr;
    if (!handler)
        return true;
    // A spell being carried out now (Spell::IsInterruptable is false only then) asked for this teleport: the stock delayed path, as TeleportTo's
    // own block above it does for Unit::Update.  Player::Update's re-entry runs with no spell carried out
    for (uint8 i = 0; i < CURRENT_MAX_SPELL; ++i)
    {
        Spell const* spell = GetCurrentSpell(CurrentSpellTypes(i));
        if (spell && !spell->IsInterruptable())
        {
            _StoreDelayedTeleport(destination, options);
            LOG_INFO("server.mwclass", "Player::LeaveGameFormForTransfer: player {} ({}) on map {}: spell {} asked for the transfer to map {}; it waits for the end of the update",
                GetName(), GetGUID().GetCounter(), GetMapId(), spell->GetSpellInfo()->Id, destination.GetMapId());
            return false;
        }
    }
    // The hold first: the leave's own completion on the form's map (its safety net) must not put the form straight back on, and nothing enters a
    // form until the arrival
    m_mwGameFormHeld = true;
    LOG_INFO("server.mwclass", "Player::LeaveGameFormForTransfer: player {} ({}) leaves the form of world {} ({}) on map {} before its transfer", GetName(),
        GetGUID().GetCounter(), uint32(world), handler->GetName(), GetMapId());
    handler->LeaveGameFormNow(this);
    // The module's leave is finished: the own level is back on the unit.  A form entered while the world clamp was on took the play level as its
    // own, and with the clamp on _GetClassSetLevel never clears the mark; the clamp's lift right after this call then sets the real level, and a
    // save before the next update would have written the play level from the own values with no clamp left to override it
    m_mwGameFormLevelPutBack = 0;
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE)
        LOG_ERROR("server.mwclass", "Player::LeaveGameFormForTransfer: player {} ({}): the form of world {} is still on after its handler's leave", GetName(),
            GetGUID().GetCounter(), uint32(m_mwGameFormWorld));
    return true;
}

void Player::_ApplyGameFormOwnValues(PlayerSaveValues& values) const
{
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE && m_mwGameFormLevelPutBack == 0)
        return;
    values.Level = m_mwGameFormOwn.level;
    values.XP = m_mwGameFormOwn.xp;
    values.Money = m_mwGameFormOwn.money;
    values.Health = m_mwGameFormOwn.health;
    for (uint8 i = 0; i < MAX_STOCK_POWERS; ++i)
        values.Powers[i] = m_mwGameFormOwn.powers[i];
}

// Chunk W2a (W2.8, research 19 D585; W4, TODO T252 a): the character's own money while a game form shows the form's money in the unit's field.  Memory
// only: the caller's SaveGoldToDB(trans) writes it through _ApplyGameFormOwnValues, in the same transaction as what paid it.  Nothing is sent (the client
// shows the form's money) and OnPlayerMoneyChanged is not called (that hook is the unit's money).  Refused in the put-back window too (form world NONE),
// which is inside the module's own leave
bool Player::ModifyGameFormOwnMoney(int32 amount)
{
    MarkCurrenciesChanged(); // MW-DEV 21.1 (research 21 3.3: W2's writer marks the list): the own gold while a form shows the form's money
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE)
        return false;
    if (!amount)
        return true;
    uint32 const own = m_mwGameFormOwn.money;
    if (amount < 0)
    {
        if (own < uint32(-int64(amount)))
            return false;
        m_mwGameFormOwn.money = own - uint32(-int64(amount));
        return true;
    }
    uint64 const result = uint64(own) + uint64(amount);
    if (result >= uint64(MAX_MONEY_AMOUNT))      // Fix batch N5: below the cap, as ModifyMoney keeps it
        return false;
    // The trial account cap, as ModifyMoney (0 disables it)
    if (uint32 trialMoneyCap = sWorld->getIntConfig(CONFIG_TRIAL_MONEY_CAP))
        if (GetSession() && GetSession()->IsTrialAccount() && result > uint64(trialMoneyCap))
            return false;
    m_mwGameFormOwn.money = uint32(result);
    // The gold criterion reads GetCharacterOwnMoney (AchievementMgr), so the form's money never counts as gold
    UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_HIGHEST_GOLD_VALUE_OWNED);
    return true;
}

// W2.8: _ApplyGameFormOwnValues' predicate, so the gold criterion and the save always read the same money
uint32 Player::GetCharacterOwnMoney() const
{
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE && m_mwGameFormLevelPutBack == 0)
        return GetMoney();
    return m_mwGameFormOwn.money;
}

// MergedWorlds 8i (O-160, O-217, O-219): the form first (no lock; it can still read on for a while after its world's map is left), then W2.8's
// put-back window (the unit still holds the form's values), then the map, which decides out of a form
uint8 Player::GetNonEQWOWAchievementWorld() const
{
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE && !MWWorlds::IsEQWOWWorld(m_mwGameFormWorld))
        return m_mwGameFormWorld;
    if (m_mwGameFormLevelPutBack != 0)
        return MAX_MW_WORLDS;       // held, and no world: matches no world-owned criterion
    uint8 const world = MapWorlds::GetWorldOfMap(GetMapId());
    if (!MWWorlds::IsEQWOWWorld(world))
        return world;
    return MW_CLASS_WORLD_NONE;
}

void Player::_UpdateGameFormHold()
{
    // A put back level is cleared by the module's own SetLevel at once (_GetClassSetLevel); one still here at the next update was never put back
    if (m_mwGameFormLevelPutBack != 0 && m_mwGameFormWorld == MW_CLASS_WORLD_NONE)
    {
        if (GetLevel() != m_mwGameFormLevelPutBack && m_mwClassSet.worldClampLevel == 0)
            LOG_ERROR("server.mwclass", "Player::_UpdateGameFormHold: player {} ({}): the own level {} of the form that ended was never put back (the unit's is {})", GetName(),
                GetGUID().GetCounter(), uint32(m_mwGameFormLevelPutBack), uint32(GetLevel()));
        m_mwGameFormLevelPutBack = 0;
    }

    // Stage 10 chunk 10.10: SetClassProgress moved the own level while the form was on (a Ragnarok or City of Heroes Primary levelled in its own
    // game).  The modules' leave puts the own level back with a bare SetLevel, right while the own level could not move in a form: the level's base
    // stats, health and mana stayed those of the level the form was entered at.  Once the form is off and the level is back (not during a transfer),
    // the base values of the level the unit holds are applied
    if (m_mwGameFormOwnLevelMoved && m_mwGameFormWorld == MW_CLASS_WORLD_NONE && m_mwGameFormLevelPutBack == 0 && IsInWorld() && !IsBeingTeleported())
    {
        m_mwGameFormOwnLevelMoved = false;
        _ApplyLevelBaseValues();
        LOG_INFO("server.mwclass", "Player::_UpdateGameFormHold: player {} ({}): the own level moved in the form; the base values of level {} applied after its leave "
            "(health {}/{})", GetName(), GetGUID().GetCounter(), uint32(GetLevel()), GetHealth(), GetMaxHealth());
    }

    // The hold with no teleport under way: the transfer after a forced leave did not happen, so the form comes back if the map wants it
    if (!m_mwGameFormHeld || IsBeingTeleported())
        return;
    m_mwGameFormHeld = false;
    uint8 const world = MapWorlds::GetWorldOfMap(GetMapId());
    MWGameFormHandler* handler = sMWClassMgr->GetGameFormHandler(world);
    bool const wanted = handler && m_mwGameFormWorld == MW_CLASS_WORLD_NONE && handler->WantsGameForm(this, GetMapId());
    LOG_INFO("server.mwclass", "Player::_UpdateGameFormHold: player {} ({}) on map {} is held with no transfer under way: the hold ends{}", GetName(),
        GetGUID().GetCounter(), GetMapId(), wanted ? ", and the map's form comes back" : "");
    if (wanted)
        handler->EnterGameFormNow(this);
}

void Player::UpdateAllMaxPowers()
{
    for (uint8 i = POWER_MANA; i < MAX_STOCK_POWERS; ++i)
        UpdateMaxPower(Powers(i));
    // An index from 8: active now, or active until now (its maximum is still above 0).  25 field reads, no hook for an unused index
    uint32 const activeMask = GetActivePowerMask();
    for (uint8 i = POWER_EXT_START; i < MAX_POWERS; ++i)
        if ((activeMask & (1u << i)) != 0 || GetMaxPower(Powers(i)) != 0)
            UpdateMaxPower(Powers(i));
}

Powers Player::GetDefaultDisplayPower() const
{
    uint32 const activeMask = GetActivePowerMask();
    auto isActive = [activeMask](Powers power) { return IsValidPowerIndex(power) && power != POWER_RUNE && (activeMask & (1u << power)) != 0; };

    // In a game identity form, the form's own power: its module named it with the mask.  (A form that leaves the character's own powers in
    // its mask, as Ragnarok's does with Midgard Worldwalker, would otherwise show a Warrior's rage where the form's pool belongs)
    if (m_mwFormPowerMask != 0)
        return m_mwFormDisplayPower;

    // A Druid form's power (and a ghoul's)
    uint32 shapeshiftMask = GetShapeshiftFormPowerMask(GetShapeshiftForm());
    for (uint32 i = 0; i < MAX_POWERS; ++i)
        if ((shapeshiftMask & (1u << i)) != 0 && isActive(Powers(i)))
            return Powers(i);

    // The Primary's main power, else the Secondary's, else the Bonus's (before the set is loaded: the class byte's)
    if (m_mwClassSet.loaded)
    {
        for (MWActiveClass const& slot : m_mwClassSet.slots)
        {
            if (!slot.IsSet())
                continue;
            Powers mainPower = GetClassMainPower(slot.cls, slot.info);
            if (isActive(mainPower))
                return mainPower;
        }
    }
    else
    {
        MWClassId wowClass(MW_WORLD_AZEROTH, getClass());
        Powers mainPower = GetClassMainPower(wowClass, sMWClassMgr->GetClassInfo(wowClass));
        if (isActive(mainPower))
            return mainPower;
    }

    // The first active power (a game identity form's), else mana, whose maximum is then 0
    for (uint32 i = 0; i < MAX_POWERS; ++i)
        if (isActive(Powers(i)))
            return Powers(i);
    return POWER_MANA;
}

// The base mana of the classes, at the character's (the Primary's) level.  Stage 5 (chunk 5.2, D58; TODO T52a): the class byte's when its class has
// mana; else that of another active WoW class that uses mana (the rule mask: the Secondary), at its own effective level, min(its real level, the
// level asked: the callers pass the level being applied, GiveLevel and the switch's reload before the slots' levels are worked out again); else the
// Paladin's, as before.  A Warrior with a level 1 Mage gets the Mage's level 1 base, not a Paladin's level 30.  Classes of other worlds are
// deliberately not consulted: a Warrior with an EverQuest Cleric keeps the Paladin's pool it always had (TODO T3, T52a's remainder).  With one WoW
// class nothing changes (no other class in the rule mask).  Reads the player's own set and startup data; its own thread
uint32 Player::GetClassBaseMana(uint8 level) const
{
    if ((GetClassSetPowerMask() & (1u << POWER_MANA)) == 0)
        return 0;
    PlayerClassLevelInfo classInfo;
    sObjectMgr->GetPlayerClassLevelInfo(getClass(), level, &classInfo);
    if (classInfo.basemana != 0)
        return classInfo.basemana;
    for (uint8 wowClass : GetWowClassesForRules())
    {
        if (wowClass == getClass())
            continue;
        uint8 const classLevel = std::max<uint8>(1, std::min<uint8>(GetWowClassRealLevel(wowClass), level));
        PlayerClassLevelInfo otherInfo;
        sObjectMgr->GetPlayerClassLevelInfo(wowClass, classLevel, &otherInfo);
        if (otherInfo.basemana != 0)
            return otherInfo.basemana;
    }
    if (getClass() != CLASS_PALADIN)
        sObjectMgr->GetPlayerClassLevelInfo(CLASS_PALADIN, level, &classInfo);
    return classInfo.basemana;
}

// After the class set changed (the login load once the set is known, a setter, the class switch engine before its reload): the base mana follows
// the classes, every stock maximum the active mask, and the displayed power the classes (in a game identity form its module decides it).  A power
// that is no longer active clamps to 0 with its maximum; one that becomes active again starts from 0 and fills by its own rules.  A class switch's
// reload puts back the values the switch saved, clamped the same way, and since power step P7 the switch parks a stock power it takes out of the
// classes' mask (mw_character_power) and gives the parked value back when a later switch brings the power in again (PlayerClassSwitch.cpp).  The
// setters (GM commands) park nothing
void Player::_UpdateActivePowers()
{
    // Stage 3b-2: the base mana of the level played at, as _SetPlayLevel sets it
    SetCreateMana(GetClassBaseMana(m_mwClassSet.worldClampLevel != 0 ? m_mwClassSet.worldClampLevel : _GetClassSetLevel()));
    // While loading the stats are not built yet: LoadFromDB's UpdateAllStats sets every maximum
    if (CanModifyStats())
    {
        UpdateAllMaxPowers();
        UpdateManaRegen();
    }
    if (m_mwFormPowerMask == 0)
    {
        Powers displayPower = GetDefaultDisplayPower();
        if (getPowerType() != displayPower)
            setPowerType(displayPower);
    }
}

// Each slot's real and effective level (MWActiveClass; DESIGN.md 4.4).  The Primary plays at its own level, held to the world clamp's level
// while that is on (stage 3b-2), the Secondary at min(its record's level, the Primary's play level), the Bonus (no record, D5) at the Primary's
// play level.  A Secondary with no row in memory yet is one the stage 2 bootstrap is about to write from the character's values, so it has the
// character's level until then.  True when any level changed
bool Player::_RecomputeClassLevels()
{
    MWClassSet& classSet = m_mwClassSet;
    // T799: the play level comes from the unit's level as before (_GetClassSetLevel: forms and the clamp keep their own level); the real level is
    // the own level a module gives while the unit's level is borrowed (an EverQuest apprentice's or mentor's mentorship level), so the Primary's
    // peak (UpdateClassSetLevels), its spell gate, its "own reached" checks and Meta Points never see a borrowed level
    uint8 const unitLevel = _GetClassSetLevel();
    uint8 primaryLevel = unitLevel;
    uint32 ownXP = 0;
    _GetPrimaryOwnProgress(primaryLevel, ownXP);
    uint8 const primaryPlay = classSet.worldClampLevel != 0 ? std::min(classSet.worldClampLevel, unitLevel) : unitLevel;
    bool changed = false;
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass& slot = classSet.slots[i];
        uint8 realLevel = 0;
        uint8 level = 0;
        if (slot.IsSet())
        {
            if (i == MW_CLASS_SLOT_SECONDARY)
            {
                MWClassRecordRow const* row = GetClassRecord(slot.cls.world, slot.key);
                realLevel = row ? row->level : primaryLevel;
                level = std::min(realLevel, primaryPlay);
            }
            else
            {
                realLevel = primaryLevel;
                level = primaryPlay;
            }
        }
        if (slot.realLevel != realLevel || slot.level != level)
            changed = true;
        slot.realLevel = realLevel;
        slot.level = level;
    }
    if (changed && m_mwHasOutsideItem)                      // T1330: an item may have reached its level, or lost it
        m_mwOutsideLevelCheck = true;
    return changed;
}

// T799: a level a module lends the unit (a tether: an EverQuest mentorship moves the apprentice up and the mentor down) is not the Primary's own
// (W1: the peak is the highest OWN level), nor is the unit's experience (it is the borrowed level's).  The module answers OnPlayerGetOwnLevel with
// the own level and experience while it holds the unit at a borrowed level.  True when it answered (a level of 0 is no answer): ownLevel is then
// the own level and ownXP the own experience, or MW_OWN_XP_UNKNOWN when the script gave none (the callers then keep the record's experience, or
// start a new record at 0).  False leaves both untouched, so a caller that fills them with the unit's values first keeps trunk behaviour
bool Player::_GetPrimaryOwnProgress(uint8& ownLevel, uint32& ownXP) const
{
    uint8 answeredLevel = 0;
    uint32 answeredXP = MW_OWN_XP_UNKNOWN;
    if (!sScriptMgr->OnPlayerGetOwnLevel(this, answeredLevel, answeredXP) || answeredLevel == 0)
        return false;
    ownLevel = answeredLevel;
    ownXP = answeredXP;
    return true;
}

uint8 Player::GetClassRealLevel(uint8 slot) const
{
    return slot < MAX_MW_CLASS_SLOTS ? m_mwClassSet.slots[slot].realLevel : 0;
}

uint8 Player::GetClassEffectiveLevel(uint8 slot) const
{
    return slot < MAX_MW_CLASS_SLOTS ? m_mwClassSet.slots[slot].level : 0;
}

uint32 Player::GetClassRealXP(uint8 slot) const
{
    if (slot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[slot].IsSet())
        return 0;
    if (slot == MW_CLASS_SLOT_SECONDARY)
    {
        MWActiveClass const& secondary = m_mwClassSet.slots[slot];
        MWClassRecordRow const* row = GetClassRecord(secondary.cls.world, secondary.key);
        return row ? row->xp : 0;
    }
    // The Primary's experience is the character's; the Bonus has no record and so none of its own
    return slot == MW_CLASS_SLOT_PRIMARY ? GetUInt32Value(PLAYER_XP) : 0;
}

MWClassRecordRow const* Player::GetClassRecord(uint8 world, uint32 key) const
{
    for (MWClassRecordRow const& row : m_mwClassSet.records)
        if (row.world == world && row.key == key)
            return &row;
    return nullptr;
}

uint8 Player::GetClassMaxLevel(MWClassId cls)
{
    // Stage 10 chunk 10.1: a class whose game moves its level (a Ragnarok class to 99) is not held to the server's max, which caps the stock curve
    uint32 maxLevel = sMWClassMgr->IsClassProgressOwnedByWorld(cls) ? uint32(STRONG_MAX_LEVEL) : sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    uint8 worldMaxLevel = sMWClassMgr->GetWorldMaxLevel(cls.world);
    if (worldMaxLevel != 0 && worldMaxLevel < maxLevel)
        maxLevel = worldMaxLevel;
    if (MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls))
        if (info->MaxLevel != 0 && info->MaxLevel < maxLevel)
            maxLevel = info->MaxLevel;
    return uint8(std::min<uint32>(maxLevel, STRONG_MAX_LEVEL));
}

uint8 Player::GetNewClassStartLevel(MWClassId cls)
{
    // Stage 10 chunk 10.1: such a class starts where its game starts (a Novice, a level 1 hero), never at the server's start level
    if (sMWClassMgr->IsClassProgressOwnedByWorld(cls))
        return 1;
    // MergedWorlds 8d (O-144, TODO T319): a Death Knight only ever starts at level 1, a hard rule (StartHeroicPlayerLevel is not read)
    if (cls.world == MW_WORLD_AZEROTH && cls.id == CLASS_DEATH_KNIGHT)
        return 1;
    uint32 startLevel = sWorld->getIntConfig(CONFIG_START_PLAYER_LEVEL);
    return uint8(std::clamp<uint32>(startLevel, 1, STRONG_MAX_LEVEL));
}

// The record of an active Primary or Secondary in memory, added if missing.  A row added here is one _PersistClassSetNow is writing at the same
// time: the Primary's and, at the stage 2 bootstrap (no mw_character row at this load), the Secondary's take the character's level and
// experience (under the pre-rewrite model the active profile's level was the character's); any other new Secondary starts at the start level
MWClassRecordRow& Player::_GetOrAddClassRecord(MWActiveClass const& slot)
{
    for (MWClassRecordRow& row : m_mwClassSet.records)
    {
        if (row.world == slot.cls.world && row.key == slot.key)
        {
            row.classId = slot.cls.id;
            return row;
        }
    }

    MWClassRecordRow row;
    row.world = slot.cls.world;
    row.key = slot.key;
    row.classId = slot.cls.id;
    bool isPrimary = &slot == &m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (isPrimary || !m_mwClassSet.rowLoaded)
    {
        // T799: never a borrowed level or its experience: the own ones a module gives (OnPlayerGetOwnLevel), else the unit's as before
        uint8 ownLevel = _GetClassSetLevel();
        uint32 ownXP = GetUInt32Value(PLAYER_XP);
        if (_GetPrimaryOwnProgress(ownLevel, ownXP) && ownXP == MW_OWN_XP_UNKNOWN)
            ownXP = 0;
        row.level = ownLevel;
        row.xp = ownXP;
    }
    else
    {
        row.level = GetNewClassStartLevel(slot.cls);
        row.xp = 0;
    }
    m_mwClassSet.records.push_back(row);
    return m_mwClassSet.records.back();
}

// Experience for the Secondary's own record (stage 3b-1, D13).  The stock curve: the span of a level is GetXPForLevel(level), as
// PLAYER_NEXT_LEVEL_XP is for the character.  perAward: research 37's share (Player::AwardBodyExperience), see Player.h
uint32 Player::GiveClassXP(uint8 slot, uint32 xp, bool perAward)
{
    MarkProgressionSummaryDirty();  // CORE-QUEUE 8c (O-179): the Secondary's experience row
    // The Primary's experience is the character's (Player::GiveXP); the Bonus has no record
    if (!m_mwClassSet.loaded || slot != MW_CLASS_SLOT_SECONDARY || xp == 0)
        return 0;
    // Stage 10 chunk 10.12: none while the set does not fit the place stood on, as Player::GiveXP (the caller keeps what it holds: mod-everquest's
    // Live pool spend keeps its balance; the feed gives nothing then, AwardBodyExperience tests it first)
    if (!DoesClassSetFitHere())
        return 0;
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    if (!active.IsSet())
        return 0;
    // Stage 10 chunk 10.1 (research 15 section 4.2): a class whose game moves its level takes no experience on the stock curve (mod-everquest's pool
    // keeps what it holds); its module reports its own experience through SetClassProgress (the feed: CreditClassExperience)
    if (sMWClassMgr->IsClassProgressOwnedByWorld(active.cls))
        return 0;

    MWClassRecordRow& row = _GetOrAddClassRecord(active);
    uint8 const oldLevel = row.level;
    uint8 const maxLevel = GetClassMaxLevel(active.cls);
    uint8 level = row.level;
    uint32 levelXP = row.xp;
    uint32 taken = 0;
    while (taken < xp && level < maxLevel)
    {
        uint32 levelSpan = sObjectMgr->GetXPForLevel(level);
        if (levelSpan == 0)
            break;
        uint32 needed = levelXP < levelSpan ? levelSpan - levelXP : 0;
        uint32 left = xp - taken;
        if (left >= needed)
        {
            taken += needed;
            levelXP = 0;
            ++level;
        }
        else
        {
            taken += left;
            levelXP += left;
        }
    }
    // A class at its max level holds no experience, as the character does
    if (level >= maxLevel)
        levelXP = 0;
    if (level == row.level && levelXP == row.xp)
        return taken;

    row.level = level;
    row.xp = levelXP;
    // Research 37 (37-E2, PLAN 3.10, T920 Q4): a share comes with every kill, so an experience-only change of one is quiet: the record holds it (the
    // normal save writes it), the Progression summary (marked dirty above, CORE-QUEUE 8c) carries the bar to the client, and no class set is sent.
    // A level change runs the full seam below.  Other callers (mod-everquest's pool spend until 37-E4, a GM) keep today's behavior
    if (perAward && level == oldLevel)
    {
        LOG_DEBUG("server.mwclass", "Player::GiveClassXP: player {} ({}) class ({}, {}) took {} of {} xp (a share): level {}, xp {}", GetName(),
            GetGUID().GetCounter(), uint32(active.cls.world), active.key, taken, xp, uint32(level), levelXP);
        return taken;
    }
    LOG_INFO("server.mwclass", "Player::GiveClassXP: player {} ({}) class ({}, {}) took {} of {} xp: level {} -> {}, xp {}", GetName(), GetGUID().GetCounter(),
        uint32(active.cls.world), active.key, taken, xp, uint32(oldLevel), uint32(level), levelXP);

    _OnClassRealLevelChanged(slot, oldLevel);
    return taken;
}

namespace
{
    // Research 37 (37-E2, PLAN Rev 1 M1): whether Player::GiveXP would take the Primary's top branch now.  Mirrors Player.cpp's GiveXP line for line
    // (keep the two in step): its level after OnPlayerBeforeGetLevelForXPGain (mod-everquest's LevelCap park reports 255, so the park counts as the
    // top, as for the Primary's own AA), at or above its maxLevel (the server's max, the Primary class's max, the trial cap: the trial cap counts).
    // A Primary whose world owns its progress never reaches GiveXP's branch (IsLevelStockProgress): its own class's top is its top.
    // Ruling T953 ("mirror GiveXP", review E2 S3): a Primary held by the world clamp is never at its top here, because GiveXP returns at its clamp
    // guard before its top branch, so a clamped Primary never earns its own AA and its Bonus earns none either (whatever the park hook reports).
    // Review E2 S2: this fires OnPlayerBeforeGetLevelForXPGain outside GiveXP's own level test (under T954 (a) only for GiveXP's awards and, O-315
    // T957/T958, exploration at the max while HasUsableExperienceAtMax; from 37-E4 also a module report the module passes as taken).  mod-everquest's handler is not a pure
    // query (it adds the player to PlayersGainingExperience): a module must treat the hook as a query or guard it; see the hook's doc
    bool IsPrimaryAtExperienceTop(Player const* player)
    {
        if (player->IsWorldLevelClamped())
            return false;

        MWActiveClass const& primary = player->GetPrimaryClass();
        if (player->GetClassSet().loaded && primary.IsSet() && sMWClassMgr->IsClassProgressOwnedByWorld(primary.cls))
            return player->GetClassRealLevel(MW_CLASS_SLOT_PRIMARY) >= Player::GetClassMaxLevel(primary.cls);

        uint8 level = player->GetLevel();
        sScriptMgr->OnPlayerBeforeGetLevelForXPGain(player, level);
        uint32 maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
        if (player->GetClassSet().loaded && primary.IsSet())
            maxLevel = std::min<uint32>(maxLevel, Player::GetClassMaxLevel(primary.cls));
        if (uint32 trialLevelCap = sWorld->getIntConfig(CONFIG_TRIAL_LEVEL_CAP))
            if (player->GetSession()->IsTrialAccount())
                maxLevel = std::min(maxLevel, trialLevelCap);
        return level >= maxLevel;
    }
}

// Research 37 (37-E2; O-315 answered T957, design T958): see Player.h.  The gate first, so trunk (shut) asks no hook and returns false
bool Player::HasUsableExperienceAtMax() const
{
    if (!sMWExperience->AreSharesOn())
        return false;
    return sScriptMgr->OnPlayerCanUseExperienceAtMax(this);
}

// Research 37 (37-E2; MWExperience.h; spec 3.2-3.11, 4.1; PLAN Rev 1), retuned by feed50 (a flat SecondaryShare percent of the Primary's gain,
// base and job, same game only): THE entry for experience a body earned.  See Player.h
uint32 Player::AwardBodyExperience(MWXPAward const& award)
{
    // What the Primary takes: returned by EVERY path below, so GiveXP's amount is never changed (identity)
    uint32 const primary = award.primaryTakes ? uint32(std::min<uint64>(award.amount, std::numeric_limits<uint32>::max())) : 0;

    // THE GATE, before anything else (no lock, hook or log while it is shut): dark until the pool's owner declares it retired (or Enable 2)
    if (!sMWExperience->AreSharesOn())
        return primary;
    // feed50: a job-only award (Ragnarok, base 0) still feeds job
    if (!award.amount && !award.jobAmount)
        return primary;

    // Not re-entrant: a module's credit path (CreditClassExperience, a seam listener) that awards again would count the same experience twice
    if (m_mwAwardingExperience)
    {
        LOG_ERROR("server.mwclass", "Player::AwardBodyExperience: player {} ({}): a nested award ({} xp, {} job, world {}, source {}) was refused: "
            "something awarded again from inside an award (re-entry); no share given for it", GetName(), GetGUID().GetCounter(), award.amount,
            award.jobAmount, uint32(award.world), uint32(award.source));
        return primary;
    }
    struct AwardingReset
    {
        bool& flag;
        ~AwardingReset() { flag = false; }
    };
    m_mwAwardingExperience = true;
    AwardingReset const awardingReset{ m_mwAwardingExperience };

    MWXPConfig const config = sMWExperience->GetConfig();   // a copy per award (review E1 N7)
    // MW.Experience.LogAwards: one line per award that passed the gate, whatever it gave (INFO on server.mwclass, so the rig's logs carry it)
    auto finish = [&](std::string const& outcome) -> uint32
    {
        if (config.logAwards)
            LOG_INFO("server.mwclass", "Cross-world experience award: player {} ({}) world {} body level {} amount {} job {} source {} victim {} "
                "primaryTakes {}: share {}%; {}", GetName(), GetGUID().GetCounter(), uint32(award.world), award.bodyLevel, award.amount, award.jobAmount,
                uint32(award.source), award.victim ? award.victim->GetEntry() : 0, award.primaryTakes ? 1 : 0, config.secondaryShare, outcome);
        return primary;
    };

    // The guards (D1945): exactly Player::GiveXP's dead test (design check S1: a dead body in a battleground, or a dungeon finder reward, still earns;
    // QUEST_DF is RewardQuest's isLFGReward), its flags, its loot-recipient test for stock sources only (Rev 1 Lane RO answer 3: a module report
    // passes the real victim its own rules already paid for), then the set: loaded, and fitting the place stood on
    if (!IsAlive() && !GetBattlegroundId() && award.source != XPSOURCE_QUEST_DF)
        return finish("no share: dead");
    if (HasPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN) || HasPlayerFlag(PLAYER_FLAGS_NO_PLAY_TIME))
        return finish("no share: no-experience flag");
    if (!IsModuleXPSource(award.source) && award.victim && award.victim->IsCreature() && !award.victim->ToCreature()->hasLootRecipient())
        return finish("no share: the creature has no loot recipient");
    if (!m_mwClassSet.loaded)
        return finish("no share: the class set is not loaded");
    if (!DoesClassSetFitHere())
        return finish("no share: the class set does not fit this place");

    std::string outcome;

    // ---- The Secondary (feed50): SecondaryShare percent of the award's amount (and job amount), when the award's world and the class's are one
    // game (Azeroth and Norrath count as one, MWExperience::GameOf) ----
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    if (!secondary.IsSet())
        outcome = "Secondary: none";
    else if (!MWExperience::IsSameGame(award.world, secondary.cls.world))
    {
        // After the descope the fit guard and the world class rule stop such sets; this catches a stock award reaching a set that is not stock
        LOG_DEBUG("server.mwclass", "Player::AwardBodyExperience: player {} ({}): award of world {} does not feed the Secondary ({}, {}): another game",
            GetName(), GetGUID().GetCounter(), uint32(award.world), uint32(secondary.cls.world), secondary.key);
        outcome = Acore::StringFormat("Secondary ({}, {}): another game, nothing", uint32(secondary.cls.world), secondary.key);
    }
    else if (!sScriptMgr->OnPlayerCanEarnClassShare(this, MW_CLASS_SLOT_SECONDARY, award))
        outcome = "Secondary: vetoed by a module (OnPlayerCanEarnClassShare)";
    else
    {
        MWClassId const cls = secondary.cls;   // copies: the credit below may run the class level seam
        uint32 const key = secondary.key;
        bool const owned = sMWClassMgr->IsClassProgressOwnedByWorld(cls);
        uint8 const classLevel = GetClassRealLevel(MW_CLASS_SLOT_SECONDARY);

        MWXPShareInput in;
        in.amount = double(award.amount);
        in.jobAmount = double(award.jobAmount);
        in.sharePct = config.secondaryShare;
        in.ownedProgress = owned;
        in.maxLevelsPerAward = config.maxLevelsPerAward;
        if (!owned)
        {
            // The class's bar; at its top (where the row may be 0) the bar below, so the seam's rest is never capped to 0.  The same as
            // .mwclass xp simulate, so the GM tool predicts the award
            in.levelSpan = sObjectMgr->GetXPForLevel(classLevel);
            if (!in.levelSpan && classLevel > 1)
                in.levelSpan = sObjectMgr->GetXPForLevel(uint8(classLevel - 1));
        }
        MWXPShareResult const share = MWExperience::ComputeShare(in);
        std::string const head = Acore::StringFormat("Secondary ({}, {}) level {}", uint32(cls.world), key, uint32(classLevel));

        if (!owned)
        {
            // Stock curve (WoW, EverQuest): GiveClassXP; at the class's top the rest goes where that game sends it (research 34's seam with the
            // slot, D1950: EverQuest AA, behind mod-everquest's WillCreditAA; WoW: nothing listens, so it takes nothing).  "At the top" is the
            // record's level, never inferred from what GiveClassXP took.  A job amount is Ragnarok's and never feeds a stock class
            uint32 const credit = uint32(std::min<uint64>(share.base, std::numeric_limits<uint32>::max()));
            if (!credit)
                outcome = head + ": credit 0";
            else
            {
                uint32 const taken = GiveClassXP(MW_CLASS_SLOT_SECONDARY, credit, true);
                if (taken)
                {
                    // D1951: one combat experience line, where WoW's own goes (combat-log addons see it); none when nothing was taken
                    WorldPacket data;
                    ChatHandler::BuildChatPacket(data, CHAT_MSG_COMBAT_XP_GAIN, LANG_UNIVERSAL, nullptr, nullptr,
                        Acore::StringFormat("Your {} gains {} experience.", sMWClassMgr->GetClassName(cls), taken));
                    SendDirectMessage(&data);
                }
                uint32 const rest = credit > taken ? credit - taken : 0;
                MWClassRecordRow const* record = GetClassRecord(cls.world, key);
                bool const atTop = record && record->level >= GetClassMaxLevel(cls);
                if (rest && atTop)
                    sScriptMgr->OnPlayerGiveXPToProgression(this, MW_CLASS_SLOT_SECONDARY, rest, award.victim);
                outcome = Acore::StringFormat("{}: credit {}{}, took {}{}", head, credit, share.capped ? " (capped)" : "", taken,
                    (rest && atTop) ? Acore::StringFormat(", {} to the top seam", rest) : std::string());
            }
        }
        else
        {
            // A class whose world owns its progress (Ragnarok, City of Heroes): its module credits its identity, caps (LC-3: at its max base or
            // job level that part is 0), prints (LC-4); the core's seam is never called for it (A8).  Base and job rounded apart (Rev 1 RO answer 1)
            if (!share.base && !share.job)
                outcome = head + ": credit 0";
            else if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.world))
            {
                uint64 const took = handler->CreditClassExperience(this, MW_CLASS_SLOT_SECONDARY, cls, share.base, share.job, award.source);
                outcome = Acore::StringFormat("{}: credit {} base {} job, the module took {}", head, share.base, share.job, took);
            }
            else
                outcome = head + ": no world handler to credit it";
        }
    }

    // ---- The Bonus (D1999, T920 Q2, Rev 1 M1/N3, T954; feed50 item 10): no 50% feed (it has no record).  Past its top it earns EverQuest AA,
    // only on an award the Primary takes while the PRIMARY is at its top (O-210), and only from the same game.  The core passes the award's raw
    // amount and never a level credit (D1940); mod-everquest's WillCreditAA decides whether the Bonus itself is at its own top and applies
    // EverQuest.AA.BonusSharePercent.  A class whose world owns its progress earns nothing here ----
    MWActiveClass const& bonus = m_mwClassSet.slots[MW_CLASS_SLOT_BONUS];
    if (bonus.IsSet() && !sMWClassMgr->IsClassProgressOwnedByWorld(bonus.cls))
    {
        // Ruling T954 (review E2 S1), kept by O-315's answer (T957, design T958): the Bonus earns only on an award the Primary takes (primaryTakes:
        // GiveXP's, or a module's RO/CoH kill or quest paid as experience in its own system, T961), never on one paid in money (RewardQuest's money branch). While
        // a seated class can use the experience at the max (HasUsableExperienceAtMax) the quest takes GiveXP (so this passes as "taken") and
        // exploration at the max or the park passes primaryTakes true; otherwise they are paid elsewhere, as before
        if (!award.primaryTakes)
            outcome += "; Bonus: the Primary is paid elsewhere";
        else if (!MWExperience::IsSameGame(award.world, bonus.cls.world))
            outcome += "; Bonus: another game";
        else if (!IsPrimaryAtExperienceTop(this))
            outcome += "; Bonus: the Primary is below its top";
        else if (!sScriptMgr->OnPlayerCanEarnClassShare(this, MW_CLASS_SLOT_BONUS, award))
            outcome += "; Bonus: vetoed by a module (OnPlayerCanEarnClassShare)";
        else
        {
            uint32 const bonusXP = uint32(std::min<uint64>(award.amount, std::numeric_limits<uint32>::max()));
            if (bonusXP)
            {
                sScriptMgr->OnPlayerGiveXPToProgression(this, MW_CLASS_SLOT_BONUS, bonusXP, award.victim);
                outcome += Acore::StringFormat("; Bonus ({}, {}): {} to the top seam (unshared)", uint32(bonus.cls.world), bonus.key, bonusXP);
            }
            else
                outcome += Acore::StringFormat("; Bonus ({}, {}): 0, no call", uint32(bonus.cls.world), bonus.key);
        }
    }

    return finish(outcome);
}

// The seam of a Secondary's own level (or experience) change, once its record holds the new values: GiveClassXP's since stage 3b-1, shared with the GM
// setter since stage 6 chunk 6.1 (D107) so both run exactly the same steps.  oldLevel is the record's level before the change
void Player::_OnClassRealLevelChanged(uint8 slot, uint8 oldLevel, bool raisePeak)
{
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    MWClassRecordRow const* row = GetClassRecord(active.cls.world, active.key);
    uint8 const level = row ? row->level : oldLevel;
    // Stage 6 chunk 6.2 (W1): the class's highest own level, also when this change goes down.  Not for UndoClassProgress's rerun (30-M2a-2, R-M1):
    // there oldLevel is the level whose commit failed, which the class never had
    if (raisePeak)
        _RaiseClassPeakLevel(active.cls.world, active.key, std::max(level, oldLevel));

    _RecomputeClassLevels();
    // Stage 5 (chunk 5.2, D58): a WoW Secondary's level can be the one its base mana is read at (GetClassBaseMana), so the pool follows it now as a
    // relog would give it.  An EverQuest Secondary's level never is: nothing is recomputed for it, as before.  Stage 5 (chunk 5.3, D53): its
    // talent allowance follows its level.  Stage 6 chunk 6.4a (D120): nothing is reset by it; the builds message says the new numbers.  Stage 6
    // chunk 6.4b (research 11a 3.5): the pass holds or brings back its points by the new level
    if (level != oldLevel && active.cls.world == MW_WORLD_AZEROTH)
    {
        _UpdateActivePowers();
        UpdateHeldTalents();
        UpdateGlyphSockets();       // Stage 6 chunk 6.4c (research 11a 6.2): its pages' sockets open and close by the lower level
        SendClassBuilds();
    }
    if (IsInWorld())
        SendClassSet();
    // Stage 6 chunk 6.2 (research 11 section 3.4): the learned spells follow the new level before the world module hears of it (its autolearn and
    // class auras then see the spell map as it is now)
    MarkClassSpellsChanged();
    ProcessClassSpellsChange();
    if (level != oldLevel)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(active.cls.world))
            handler->OnClassLevelChanged(this, slot, active.cls, oldLevel);
}

bool Player::SetClassRealLevel(uint8 slot, uint8 level, std::string* refusal)
{
    auto refuse = [refusal](std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return false;
    };
    if (!m_mwClassSet.loaded)
        return refuse("no class set is loaded");
    // Stage 10 chunk 10.10b: a Primary whose world owns its progress: its own game sets its level and reports it (SetClassProgress: the record first,
    // the character's own level after it), as for a Secondary of such a class below
    if (slot == MW_CLASS_SLOT_PRIMARY && m_mwClassSet.slots[slot].IsSet() && sMWClassMgr->IsClassProgressOwnedByWorld(m_mwClassSet.slots[slot].cls))
        return _SetOwnedClassLevelByCore(m_mwClassSet.slots[slot].cls, level, refusal);
    if (slot != MW_CLASS_SLOT_SECONDARY)
        return refuse("only the Secondary's own level is set here (the Primary's is the character's level; the Bonus has none of its own)");
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    if (!active.IsSet())
        return refuse("there is no Secondary");
    // Stage 10 chunk 10.1: such a record is written only by SetClassProgress, so its module changes its game character and reports back
    if (sMWClassMgr->IsClassProgressOwnedByWorld(active.cls))
        return _SetOwnedClassLevelByCore(active.cls, level, refusal);
    uint8 const maxLevel = GetClassMaxLevel(active.cls);
    if (level < 1 || level > maxLevel)
        return refuse(Acore::StringFormat("the level must be 1 to {} (the class's max level)", uint32(maxLevel)));

    MWClassRecordRow& row = _GetOrAddClassRecord(active);
    uint8 const oldLevel = row.level;
    uint32 const oldXP = row.xp;
    // No experience in the new level, as the stock .character level leaves PLAYER_XP 0 (the world module's own pools are not touched)
    row.level = level;
    row.xp = 0;
    LOG_INFO("server.mwclass", "Player::SetClassRealLevel: player {} ({}) class ({}, {}) level {} -> {}, xp {} -> 0 (GM)", GetName(), GetGUID().GetCounter(),
        uint32(active.cls.world), active.key, uint32(oldLevel), uint32(level), oldXP);
    _OnClassRealLevelChanged(slot, oldLevel);
    return true;
}

// Stage 8 chunk 8.7 (Player.h; mod-everquest's Adventurer restore): a held class's own level while it is in no slot.  The saves write only the Primary's
// and the Secondary's rows (_SaveClassSet), so the row is written here, in its own transaction waited for, and the record in memory (which a switch that
// activates the class reads) only after that commit.  No world handler is told: a class in no slot has no level hooks to run; its spells are gated by
// its level and peak when it becomes active again (GetClassSpellGateLevel), and the peak keeps the highest level it had (W1)
bool Player::SetHeldClassLevel(MWClassId cls, uint32 key, uint8 level, std::string* refusal)
{
    auto refuse = [refusal](std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return false;
    };
    if (!m_mwClassSet.loaded)
        return refuse("no class set is loaded");
    if (!cls.IsSet() || !sMWClassMgr->GetClassInfo(cls))
        return refuse("not a class of the registry");
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls && m_mwClassSet.slots[n].key == key)
            return refuse(Acore::StringFormat("the class is in class slot {} (the Primary's level is the character's, the Secondary's is set by its own setter, the Bonus has "
                "none of its own)", uint32(n + 1)));
    MWClassRecordRow* row = nullptr;
    for (MWClassRecordRow& record : m_mwClassSet.records)
        if (record.world == cls.world && record.key == key)
            row = &record;
    if (!row)
        return refuse("the character holds no record of the class");
    // Stage 10 chunk 10.1: as SetClassRealLevel, such a record is its module's to move
    if (sMWClassMgr->IsClassProgressOwnedByWorld(cls))
        return _SetOwnedClassLevelByCore(cls, level, refusal);
    uint8 const maxLevel = GetClassMaxLevel(cls);
    if (level < 1 || level > maxLevel)
        return refuse(Acore::StringFormat("the level must be 1 to {} (the class's max level)", uint32(maxLevel)));
    if (row->level == level && row->xp == 0)
        return true;

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_HELD_LEVEL);
    stmt->SetData(0, level);
    stmt->SetData(1, level);
    stmt->SetData(2, lowGuid);
    stmt->SetData(3, cls.world);
    stmt->SetData(4, key);
    trans->Append(stmt);
    if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
    {
        LOG_ERROR("entities.player", "Player::SetHeldClassLevel: player {} ({}): the level of class ({}, {}) was not set and nothing changed: the transaction did not commit",
            GetName(), lowGuid, uint32(cls.world), key);
        return refuse("the transaction did not commit");
    }
    uint8 const oldLevel = row->level;
    uint32 const oldXP = row->xp;
    // 30-M2a-2 (R-S3): through the one peak writer, which marks the Meta Points flag when it raises
    _RaiseClassPeakLevel(cls.world, key, std::max(oldLevel, level));
    row->level = level;
    row->xp = 0;
    LOG_INFO("server.mwclass", "Player::SetHeldClassLevel: player {} ({}) held class ({}, {}) level {} -> {}, xp {} -> 0, peak level {}", GetName(), lowGuid,
        uint32(cls.world), key, uint32(oldLevel), uint32(level), oldXP, uint32(row->peakLevel));
    return true;
}

// Stage 10 chunk 10.1: the two GM setters above for a class whose world owns its progress.  The module changes its game character by its own rules and
// reports the new values through SetClassProgress; the record is never written here
bool Player::_SetOwnedClassLevelByCore(MWClassId cls, uint8 level, std::string* refusal)
{
    MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.world);
    std::string text;
    if (handler && handler->SetClassLevelByCore(this, cls, level, &text))
        return true;
    if (refusal)
        *refusal = text.empty() ? std::string("the class's own game sets its level, and it did not") : text;
    return false;
}

// Stage 10 chunk 10.3: a record whose world's module owns its progress, as SetClassProgress keeps it (CHAR_UPS_MW_CHARACTER_CLASS_PROGRESS): appended to
// the module's transaction at once, and to the character's save for every marked row (_SaveClassSet)
static void AppendClassProgressRow(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid, MWClassRecordRow const& row)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CHARACTER_CLASS_PROGRESS);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, row.world);
    stmt->SetData(2, row.key);
    stmt->SetData(3, row.classId);
    stmt->SetData(4, row.level);
    stmt->SetData(5, row.xp);
    stmt->SetData(6, row.flags);
    stmt->SetData(7, GetClassRecordCreationTime());
    stmt->SetData(8, row.peakLevel);
    trans->Append(stmt);
}

// feed50 (Player.h): a stock-curve Secondary's record row into a module's transaction (mod-everquest's Live pool spend writes the lowered pool and
// the record together).  Memory is not touched; the character's next save writes level, xp and peak again (Player.h: call it for a saved row)
bool Player::AppendClassRecordSave(uint8 slot, CharacterDatabaseTransaction trans)
{
    auto refuse = [this, slot](char const* why)
    {
        LOG_DEBUG("server.mwclass", "Player::AppendClassRecordSave: player {} ({}) slot {}: nothing appended: {}", GetName(), GetGUID().GetCounter(),
            uint32(slot), why);
        return false;
    };
    if (!trans)
        return refuse("no transaction");
    if (!m_mwClassSet.loaded)
        return refuse("no class set is loaded");
    if (slot != MW_CLASS_SLOT_SECONDARY)
        return refuse("only the Secondary (the Primary's row is the character's save; the Bonus has no record)");
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    if (!active.IsSet())
        return refuse("no Secondary is seated");
    if (sMWClassMgr->IsClassProgressOwnedByWorld(active.cls))
        return refuse("its world owns its progress (SetClassProgress with the transaction writes it)");
    // As SetClassProgress: the switch reads and writes the records in its own two transactions
    if (m_mwClassSwitch.pending)
        return refuse("a class switch is pending");
    MWClassRecordRow const* record = GetClassRecord(active.cls.world, active.key);
    if (!record)
        return refuse("no record in memory");
    // The seated class's id, as _SaveClassSet writes it (a copy: memory is not touched)
    MWClassRecordRow row = *record;
    row.classId = active.cls.id;
    AppendClassProgressRow(trans, GetGUID().GetCounter(), row);
    return true;
}

// Stage 10 chunk 10.1 (Player.h); since chunk 10.3 also a class in no slot (held), a record made here, and the module's transaction.  Its callers:
// mod-rowow's Ragnarok class handler (the fill and OnClassActivated with their transactions; the identity's level and experience changes without)
bool Player::SetClassProgress(MWClassId cls, uint8 level, uint32 xp, CharacterDatabaseTransaction trans)
{
    MarkProgressionSummaryDirty();  // CORE-QUEUE 8c (O-179): a refused call changes nothing, and an unchanged summary is not sent
    auto refuse = [this, cls, level, xp](char const* why)
    {
        LOG_ERROR("entities.player", "Player::SetClassProgress: player {} ({}): class ({}, {}) level {} xp {} refused, nothing changed: {}", GetName(), GetGUID().GetCounter(),
            uint32(cls.world), cls.id, uint32(level), xp, why);
        return false;
    };
    // Stage 10 chunk 10.10b: what an earlier call kept is never undone by a later one's failure
    m_mwClassProgressUndoSet = false;
    if (!m_mwClassSet.loaded)
        return refuse("no class set is loaded");
    // The one-writer rule: a class the core levels by its own rules (WoW, EverQuest) is never written from a module's report
    if (!sMWClassMgr->GetClassInfo(cls) || !sMWClassMgr->IsClassProgressOwnedByWorld(cls))
        return refuse("its world's handler does not own its progress");
    if (level == 0)
        return refuse("level 0");
    // The switch reads and writes the records in its two transactions: a level moved between them would be overwritten or half saved
    if (m_mwClassSwitch.pending)
        return refuse("a class switch is pending");
    // Stage 10 chunk 10.10 (research 15 section 4.3, research 15a section 4): such a class as the Primary.  Its level IS the character's, so the record
    // takes the report and the character's own level and experience follow it (_ApplyOwnedPrimaryProgress); with a transaction, only at the next update
    // (_UpdateOwnedPrimaryLevel), so a commit that fails and its UndoClassProgress leave the character as it was.  While a game form is on (its own world's: the unit already plays the
    // form's level, which is this class's) the form's own values take it, so the saves write it as the character's and the form's leave puts it back:
    // the form never holds an older level and experience of its own Primary (it swaps money, health and powers only, in effect).  While the world clamp
    // holds the level down, the real level kept beside it (MWClassSet::ownLevel) takes it and the clamp works the play level out again at the next
    // update.  Otherwise the unit's level moves by the clamp's quiet level path (_SetPlayLevel: the level's base stats, talents, glyph sockets, skill
    // maxima, up or down, a rebirth included; health and powers kept, never refilled) and its experience is set.  Never GiveLevel: a level its own game
    // gave is not a World of Warcraft level-up (no level-up packet or hooks; the chunk's rig saw GiveLevel send the Level 80 reward at .ro level 99).
    // Nor does any stock reward come from such a level later: IsLevelStockProgress keeps the level achievements (the login's check included), the level
    // reward mail and stock experience off while such a class is the Primary (chunk 10.10b).  Not prevented: a level-ranged line always at its maximum
    // is trained up to the new maximum (UpdateSkillsForLevel, D216: it shows the lower of it and the maximum at a lower level later).  The save writes
    // this record as memory holds it, never the unit's level (_SaveClassSet).  In a form, the base values of the new level follow the form's leave
    // (_UpdateGameFormHold)
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (primary.IsSet() && primary.cls == cls)
    {
        if (primary.key != cls.id)
            return refuse("the Primary's record key is not its class id");
        if (trans)
            _KeepClassProgressUndo(cls);
        MWClassRecordRow& primaryRow = _GetOrAddClassRecord(primary);
        uint8 const oldPrimaryLevel = primaryRow.level;
        uint32 const oldPrimaryXP = primaryRow.xp;
        primaryRow.classId = cls.id;
        primaryRow.level = level;
        primaryRow.xp = xp;
        // 30-M2a-2 (R-S3): through the one peak writer, which marks the Meta Points flag when it raises; and marked when the level moved without
        // raising the peak (a transcendent base level moves progress below the peak, spec 5.4), never for experience alone (R-S1)
        _RaiseClassPeakLevel(primaryRow.world, primaryRow.key, std::max(oldPrimaryLevel, level));
        if (oldPrimaryLevel != level)
            MarkMetaPointsDirty(true);
        primaryRow.progressMarked = true;
        if (trans)
            AppendClassProgressRow(trans, GetGUID().GetCounter(), primaryRow);
        // The character's own level and experience follow the record (a report that leaves the record as it was still brings them back to it when
        // they differ: the record wins, research 15 section 3.6).  With a transaction not before the next update: the module commits first
        char const* applied = nullptr;
        if (trans)
        {
            m_mwOwnedLevelCheck = true;
            applied = "the character's own level follows at the next update, once the module's commit stood";
        }
        else
            applied = _ApplyOwnedPrimaryProgress(level, xp);
        if (!applied && oldPrimaryLevel == level && oldPrimaryXP == xp)
            return true;
        if (!applied)
            applied = "the character's own level and experience already hold it";
        LOG_INFO("server.mwclass", "Player::SetClassProgress: player {} ({}) Primary ({}, {}) level {} -> {}, xp {} -> {}, peak {} (its module's report{}); {} (unit level {})",
            GetName(), GetGUID().GetCounter(), uint32(cls.world), cls.id, uint32(oldPrimaryLevel), uint32(level), oldPrimaryXP, xp, uint32(primaryRow.peakLevel),
            trans ? "; into its transaction" : "", applied, uint32(GetLevel()));
        return true;
    }
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    bool const isSecondary = secondary.IsSet() && secondary.cls == cls;
    // Such a record's key is its class id (D362): a Secondary of the class under another key is not this record
    if (isSecondary && secondary.key != cls.id)
        return refuse("the Secondary's record key is not its class id");
    if (trans)
        _KeepClassProgressUndo(cls);

    // The record: the active Secondary's as the slot has it (made at the start level if missing, as the switch made it), else the held one, made
    // here when the character has none (the module's fill and its class taken new)
    MWClassRecordRow* row = nullptr;
    bool added = false;
    if (isSecondary)
        row = &_GetOrAddClassRecord(secondary);
    else
    {
        for (MWClassRecordRow& record : m_mwClassSet.records)
            if (record.world == cls.world && record.key == cls.id)
                row = &record;
        if (!row)
        {
            MWClassRecordRow record;
            record.world = cls.world;
            record.key = cls.id;
            record.classId = cls.id;
            record.level = level;
            record.xp = xp;
            record.flags = MW_CHARACTER_CLASS_FLAG_NATIVE;     // No pre-rewrite profile is ever brought over for it (DESIGN.md B.0)
            m_mwClassSet.records.push_back(record);
            row = &m_mwClassSet.records.back();
            added = true;
        }
    }
    uint8 const oldLevel = row->level;
    uint32 const oldXP = row->xp;
    bool const changed = added || oldLevel != level || oldXP != xp;
    row->classId = cls.id;
    row->level = level;
    row->xp = xp;
    // W1: the highest own level it has had, also when this report goes down (a rebirth).  30-M2a-2 (R-S3): through the one peak writer, which marks
    // the Meta Points flag when it raises; and marked when the level moved or the record is new without raising the peak (a transcendent base
    // level, spec 5.4), never for experience alone (R-S1)
    _RaiseClassPeakLevel(cls.world, cls.id, std::max(oldLevel, level));
    if (added || oldLevel != level)
        MarkMetaPointsDirty(true);
    // Written by the character's next save (in the same transaction as the module's own row), and now into the given transaction
    row->progressMarked = true;
    if (trans)
        AppendClassProgressRow(trans, GetGUID().GetCounter(), *row);
    if (changed)
        LOG_INFO("server.mwclass", "Player::SetClassProgress: player {} ({}) {} ({}, {}) level {} -> {}, xp {} -> {}, peak {} (its module's report{}{})", GetName(),
            GetGUID().GetCounter(), isSecondary ? "Secondary" : "held class", uint32(cls.world), cls.id, added ? 0u : uint32(oldLevel), uint32(level), added ? 0u : oldXP, xp,
            uint32(row->peakLevel), added ? "; the record is new" : "", trans ? "; into its transaction" : "");
    if (isSecondary && !added && (oldLevel != level || oldXP != xp))
        _OnClassRealLevelChanged(MW_CLASS_SLOT_SECONDARY, oldLevel);
    return true;
}

void Player::SetClassTalentHoldLevel(uint8 level)
{
    if (!m_mwClassSet.loaded || m_mwClassSet.talentHoldLevel == level)
        return;
    m_mwClassSet.talentHoldLevel = level;
    // Stage 6 chunk 6.2 (W1): a level the Primary held before a death is a level it had (its peak); clearing the hold lowers nothing
    MWActiveClass const& holdPrimary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (holdPrimary.IsSet())
        _RaiseClassPeakLevel(holdPrimary.cls.world, holdPrimary.key, level);
    if (IsInWorld())
        MarkClassSpellsChanged();
    // While loading, LoadFromDB writes it with mw_character at its end (_PersistClassSetNow), so a carry-over and its flag commit together.  In
    // the world the record's next save writes it, in the same transaction as the level it was set for
    if (!IsInWorld())
        m_mwClassSet.dirty = true;
    // Stage 6 chunk 6.4a (research 11a 4.1): a WoW Secondary's allowance counts by the Primary's talent level, which this raises or lowers.
    // Stage 6 chunk 6.4b (research 11a 3.5): the pass, in the world (at login InitTalentForLevel runs it after the module has set this)
    if (IsInWorld() && GetSession() && !GetSession()->PlayerLoading())
    {
        UpdateHeldTalents();
        UpdateGlyphSockets();       // Stage 6 chunk 6.4c (research 11a 6.2): the Primary's page opens by its talent level, the Secondary's by the lower one
    }
    SendClassBuilds();
}

void Player::AddClassSetFlags(uint32 flags)
{
    if (!m_mwClassSet.loaded || (m_mwClassSet.flags & flags) == flags)
        return;
    m_mwClassSet.flags |= flags;
    m_mwClassSet.dirty = true;
    if (IsInWorld() && !_profileSwapSaveBlocked)
        _PersistClassSetNow();
}

void Player::_OnClassSetChanged()
{
    _RecomputeClassSet();
    m_mwClassSet.dirty = true;
    // Stage 9 chunk 9.1: the class inventories follow (only after the login loaded them; the switch engine reloads them itself)
    _SyncCarriedInventoryClasses();

    // Stage 5 (chunk 5.1, D52): the runes follow the Death Knight's being active.  Only on a flip: a change that leaves it as it was (a role, an
    // alignment, an EverQuest Secondary) must not reset a Death Knight's rune cooldowns and conversions.  Since chunk 5.4 a Death Knight can be the
    // Secondary, but only through the class switch engine, which writes the slots itself and sets the runes up in its reload (ReloadProfileFromDB,
    // step 9c); the setters' one caller (mod-everquest's stage 2 bootstrap) sets a Norrath Secondary, so no setter flips it today
    if (HasRunes() != m_runesActive)
        InitRunes();

    // In the world the change is written at once, so the record never waits on the next save; while loading, LoadFromDB writes it at its end.
    // A character whose database is ahead of it (a profile swap that could not be loaded) writes nothing: its next login rebuilds the set
    if (IsInWorld())
    {
        if (!_profileSwapSaveBlocked)
            _PersistClassSetNow();
        SendClassSet();
        // Stage 6 chunk 6.2 (the coordinator's point 1a): a setter in the world can take a class out of the set (the first login's Secondary,
        // mod-everquest's SetInitialEQClassesForPlayer in OnPlayerLogin, where the session's loading flag is already off), so the learned
        // spells' states are worked out again at once, the lock included
        MarkClassSpellsChanged();
        ProcessClassSpellsChange();
    }

    // 31-B22: a setter outside the login load announces a lent change (silent only while the login loads, never inside a profile-swap reload)
    _NotifyClassLentChanges("a class set change", !IsInWorld() && GetSession() && GetSession()->PlayerLoading() && !IsProfileSwapReloading());
    // 30-M2a: a role or a pair changed by a setter or a matrix change (nothing before the login loaded the Meta state; never inside a reload)
    if (!IsProfileSwapReloading())
    {
        OnMetaLiveLayoutMaybeChanged("a class set change", !IsInWorld());
        // 30-M3a-core (plan B3 "setter", "matrix change, no switch"): the vector follows the live layout; memory only while the login loads (a module's
        // setter in OnPlayerLoadFromDB: RecomputeMetaBonus stores only while _IsMetaPointsWaiting, and the load's UpdateAllStats reads it), applied at
        // once in the world (review N8)
        RecomputeMetaBonus("a class set change");
    }
    sScriptMgr->OnPlayerClassSetChanged(this);
}

// 31-B22 (research 31 Revision 2a): OnClassLentChanged only on a change of a slot's lent class; X to Y is (X, false) then (Y, true)
void Player::_NotifyClassLentChanges(char const* why, bool loginLoad)
{
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
    {
        MWClassId const wanted = IsClassLent(slot) ? m_mwClassSet.slots[slot].cls : MWClassId();
        MWClassId const old = m_mwLentAnnounced[slot];
        if (wanted == old)
            continue;
        if (loginLoad)
        {
            m_mwLentAnnounced[slot] = wanted;
            LOG_DEBUG("server.mwclass", "Player::_NotifyClassLentChanges: player {} ({}): slot {} lent class {}/{} taken silently ({})", GetName(),
                GetGUID().GetCounter(), uint32(slot), uint32(wanted.world), uint32(wanted.id), why);
            continue;
        }
        if (IsProfileSwapReloading())
        {
            LOG_ERROR("server.mwclass", "Player::_NotifyClassLentChanges: player {} ({}): asked inside a profile-swap reload ({}); left to the switch's end",
                GetName(), GetGUID().GetCounter(), why);
            return;
        }
        m_mwLentAnnounced[slot] = wanted;
        auto announce = [this, slot, why](MWClassId cls, bool lent)
        {
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
            LOG_INFO("server.mwclass", "Player::_NotifyClassLentChanges: player {} ({}): {} {} ({}) {} ({})", GetName(), GetGUID().GetCounter(),
                slot == MW_CLASS_SLOT_SECONDARY ? "Secondary" : (slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Bonus"), info ? info->Token : std::to_string(cls.id),
                MWWorlds::GetWorldName(cls.world), lent ? "lent" : "no longer lent", why);
            if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.world))
                handler->OnClassLentChanged(this, slot, cls, lent);
        };
        if (old.IsSet())
            announce(old, false);
        if (wanted.IsSet())
            announce(wanted, true);
    }
}

void Player::SetPrimaryClass(uint8 world, uint32 key, uint16 classId)
{
    if (!m_mwClassSet.loaded || world == MW_CLASS_WORLD_NONE)
    {
        LOG_ERROR("entities.player", "Player::SetPrimaryClass: player {} ({}) cannot take Primary class ({}, {}, key {}){}", GetName(), GetGUID().ToString(),
            world, classId, key, m_mwClassSet.loaded ? ": a Primary is required" : " before its class set is loaded");
        return;
    }

    MWActiveClass& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (primary.cls == MWClassId(world, classId) && primary.key == key)
        return;
    primary.cls = MWClassId(world, classId);
    primary.key = key;
    _OnClassSetChanged();
}

void Player::SetSecondaryClass(uint8 world, uint32 key, uint16 classId)
{
    if (world == MW_CLASS_WORLD_NONE)
    {
        ClearSecondaryClass();
        return;
    }
    if (!m_mwClassSet.loaded)
    {
        LOG_ERROR("entities.player", "Player::SetSecondaryClass: player {} ({}) cannot take Secondary class ({}, {}, key {}) before its class set is loaded",
            GetName(), GetGUID().ToString(), world, classId, key);
        return;
    }

    MWActiveClass& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    if (secondary.cls == MWClassId(world, classId) && secondary.key == key)
        return;
    secondary.cls = MWClassId(world, classId);
    secondary.key = key;
    _OnClassSetChanged();
}

void Player::ClearSecondaryClass()
{
    if (!m_mwClassSet.loaded)
        return;

    MWActiveClass& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    if (!secondary.IsSet())
        return;
    secondary = MWActiveClass();
    _OnClassSetChanged();
}

bool Player::HasClassMatrixAttributes() const
{
    MWClassSet const& classSet = m_mwClassSet;
    return classSet.loaded && classSet.role != MW_ROLE_UNSET && classSet.secondaryRole != MW_ROLE_UNSET && classSet.alignment != MW_ALIGNMENT_UNSET;
}

uint32 Player::GetClassClosedReasons(MWClassId cls) const
{
    return sMWClassMgr->GetClassClosedReasons(cls, GetIdentityGender(cls.world), m_mwClassSet.alignment, m_mwClassSet.role, m_mwClassSet.secondaryRole);
}

// Stage 2c: the values a class switch is judged by.  A switch that lands new roles and alignment (a change of them, Player::ChangeClassMatrixAttributes)
// is judged by those, any other by the character's.  Registry rows and the player's own set: the thread that runs the player
bool Player::HasClassMatrixAttributes(MWClassSwitchRequest const& request) const
{
    if (!request.landsMatrixValues)
        return HasClassMatrixAttributes();
    return m_mwClassSet.loaded && request.role != MW_ROLE_UNSET && request.secondaryRole != MW_ROLE_UNSET && request.alignment != MW_ALIGNMENT_UNSET;
}

uint32 Player::GetClassClosedReasons(MWClassId cls, MWClassSwitchRequest const& request) const
{
    if (!request.landsMatrixValues)
        return GetClassClosedReasons(cls);
    return sMWClassMgr->GetClassClosedReasons(cls, GetIdentityGender(cls.world), request.alignment, request.role, request.secondaryRole);
}

// Stage 2c (D44): dormancy is worked out, never stored, so nothing can drift: the record's class put to the matrix with the character's values now
bool Player::IsClassRecordDormant(MWClassRecordRow const& row) const
{
    return HasClassMatrixAttributes() && !IsClassOpen(MWClassId(row.world, row.classId));
}

void Player::UpdateClassSetLevels()
{
    if (!m_mwClassSet.loaded)
        return;

    // Stage 3b-2: a level change (a level-up, a GM, a form, the class switch's reload) may change the world clamp; the next update works it out
    RequestWorldLevelClampCheck();
    uint8 const oldPrimaryLevel = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].realLevel;
    _RecomputeClassLevels();
    // Stage 6 chunk 6.2 (W1, the coordinator's point 1a): the Primary's peak is the highest of its own levels, before and after the change, so a
    // level lost (a death, a GM) never lowers its gate.  Never inside the class switch's reload, where the Primary in the slot is the incoming one
    // and the level still the outgoing one's until the reload sets it
    if (!IsProfileSwapReloading())
    {
        MWActiveClass const& peakPrimary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
        if (peakPrimary.IsSet())
            _RaiseClassPeakLevel(peakPrimary.cls.world, peakPrimary.key, std::max(oldPrimaryLevel, peakPrimary.realLevel));
        if (IsInWorld())
            MarkClassSpellsChanged();
    }
    // A profile reload (the class switch engine's, ReloadProfileFromDB) sets the level partway through: the switch sends the set itself when it
    // is done (stage 4, step 0j)
    if (!IsInWorld() || IsProfileSwapReloading())
        return;
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        if (m_mwClassSet.lastSentRealLevels[i] != m_mwClassSet.slots[i].realLevel || m_mwClassSet.lastSentLevels[i] != m_mwClassSet.slots[i].level)
        {
            SendClassSet();
            return;
        }
    }
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 3b-2 (MWDevNotes research 14, TODO T45): the world max level clamp of the Primary.  The unit's level is moved to
// the play level (MWClassMgr::GetWorldPlayMaxLevel of the map's world) when the Primary's real level is above it; the real level stays in
// MWClassSet::ownLevel, which the save writes.  THE INVARIANT: while worldClampLevel != 0 nothing takes the unit's level, or a value a module hands
// back, as the real level.  The state is set before the level moves down and cleared before it moves back (Unit::SetLevel reads it in the same
// call, through UpdateClassSetLevels and _GetClassSetLevel), and is never applied, lifted or cleared while a game identity form is on (the form
// keeps the level it captured; its end is resolved at the next update).  Threads: the player's own state on the thread that owns it (its map
// thread; the world thread for a command, a logout and the config reload, while no map updates)
// =====================================================================================================================================================

uint8 Player::GetLevelForMap(uint32 mapId) const
{
    // Stage 10 chunk 10.11 (research 15a D383, research 15b section 2.5): a map whose place the set does not fit is entered with the set the border
    // gives there (ResolveBorderSet, memory only), so the level is that Primary's (its record's, else its start level), held to the world's play level
    if (m_mwClassSet.loaded)
    {
        uint8 const world = MapWorlds::GetWorldOfMap(mapId);
        uint8 const plane = MapWorlds::GetPlaneOfMap(mapId);
        MWBorderResolution resolution;
        if (!DoesClassSetFitPlace(world, plane) && ResolveBorderSet(world, plane, mapId, resolution) != MW_BORDER_STEP_NONE && resolution.primary != GetPrimaryClass().cls)
        {
            uint8 level = GetNewClassStartLevel(resolution.primary);
            if (MWClassRecordRow const* row = GetClassRecord(resolution.primary.world, resolution.primary.id))
                level = std::max<uint8>(row->level, 1);
            uint8 const borderPlayMax = sMWClassMgr->GetWorldPlayMaxLevel(world);
            return (borderPlayMax != 0 && level > borderPlayMax) ? borderPlayMax : level;
        }
    }
    // Not clamped: the level as today (a character in a form, and every character the clamp never holds).  An unclamped character asking about a
    // map of a world that would clamp it is judged by the level it has where it stands
    if (m_mwClassSet.worldClampLevel == 0)
        return GetLevel();
    uint8 const playMax = sMWClassMgr->GetWorldPlayMaxLevel(MapWorlds::GetWorldOfMap(mapId));
    return (playMax != 0 && m_mwClassSet.ownLevel > playMax) ? playMax : m_mwClassSet.ownLevel;
}

void Player::LiftWorldLevelClamp(bool announce /*= false*/)
{
    if (m_mwClassSet.worldClampLevel == 0)
        return;
    // A game identity form keeps the state as it is: the form shows its own level and puts back the one it captured when it ends, which is the
    // clamp's; lifting under it would put the real level on a form (or have the form take it as its own)
    if (!sScriptMgr->OnPlayerCanUseClassAbilities(this))
        return;

    uint8 const realLevel = m_mwClassSet.ownLevel;
    uint8 const playLevel = GetLevel();
    uint8 const world = m_mwClassSet.worldClampWorld;
    // The state goes first: SetLevel (inside _SetPlayLevel) refreshes ownLevel from the unit only once the clamp is off
    m_mwClassSet.worldClampLevel = 0;
    m_mwClassSet.worldClampWorld = 0;
    _SetPlayLevel(realLevel);
    // The experience bar is the real level's throughout; a .reset stats while clamped set it to the play level's
    SetUInt32Value(PLAYER_NEXT_LEVEL_XP, sObjectMgr->GetXPForLevel(realLevel));
    RequestWorldLevelClampCheck();

    LOG_INFO("server.mwclass", "Player::LiftWorldLevelClamp: player {} ({}) on map {}: the world clamp of world {} is lifted, real level {}, play level {} -> {}",
        GetName(), GetGUID().GetCounter(), GetMapId(), uint32(world), uint32(realLevel), uint32(playLevel), uint32(GetLevel()));
    if (announce && GetSession())
        ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("Your level is {} again.", uint32(realLevel)));
}

void Player::_UpdateWorldLevelClamp()
{
    MWClassSet& classSet = m_mwClassSet;
    if (!classSet.loaded)
    {
        m_mwWorldClampCheck = false;
        return;
    }
    // Not now: tried again at the next update, the flag kept.  Lane Core classset31 step D (D10): nor while an in-place change's form is to come back
    // (its return mark, for up to 30 seconds: _UpdateInPlaceFormReturn), so the form takes the real level as its own, as at an arrival, and the clamp
    // is then left as it is while the form is on (below)
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() ||
        IsProfileSwapReloading() || IsClassSwitchPending() || (m_mwInPlaceFormWorld != MW_CLASS_WORLD_NONE && !m_mwInPlaceFormLate))
        return;

    m_mwWorldClampCheck = false;
    uint32 const mapId = GetMapId();
    uint8 const world = MapWorlds::GetWorldOfMap(mapId);
    uint8 const playMax = sMWClassMgr->GetWorldPlayMaxLevel(world);

    // The no-op: not clamped, and the world does not hold this level lower.  Nothing is written, sent or called
    if (classSet.worldClampLevel == 0 && (playMax == 0 || GetLevel() <= playMax))
        return;

    // A game identity form is on: the state stays as it is until the form ends (its end asks again, SetFormPowerMask)
    if (!sScriptMgr->OnPlayerCanUseClassAbilities(this))
        return;

    uint8 const realLevel = classSet.worldClampLevel != 0 ? classSet.ownLevel : GetLevel();
    uint8 const target = (playMax != 0 && realLevel > playMax) ? playMax : 0;
    if (target == classSet.worldClampLevel && (target == 0 || (GetLevel() == target && classSet.worldClampWorld == world)))
        return;

    uint8 const oldPlayLevel = GetLevel();
    if (target == 0)
    {
        // The world no longer holds it lower (the setting raised or removed by a reload)
        LiftWorldLevelClamp(true);
        return;
    }

    // The state before the level moves, so SetLevel keeps ownLevel as the real level
    classSet.ownLevel = realLevel;
    classSet.worldClampLevel = target;
    classSet.worldClampWorld = world;
    _SetPlayLevel(target);

    LOG_INFO("server.mwclass", "Player::_UpdateWorldLevelClamp: player {} ({}) on map {} (world {}): real level {}, play level {} -> {} (play max {}{})",
        GetName(), GetGUID().GetCounter(), mapId, uint32(world), uint32(realLevel), uint32(oldPlayLevel), uint32(GetLevel()), uint32(playMax),
        sMWClassMgr->GetWorldMaxLevelOverride(world) != 0 ? ", the MW.World setting" : "");
    MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(world);
    std::string const worldName = worldInfo ? worldInfo->Name : std::string(MWWorlds::GetWorldName(world));
    ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("Your level is held to {} in {}. You gain no experience here.", uint32(target), worldName));
}

// Stage 10 chunk 10.10b (Player.h): the one predicate for "the character's level is a stock World of Warcraft level"
bool Player::IsLevelStockProgress() const
{
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    return !(m_mwClassSet.loaded && primary.IsSet() && sMWClassMgr->IsClassProgressOwnedByWorld(primary.cls));
}

// Stage 10 chunk 10.10b: an owned Primary's level and experience onto the character's own values.  While a game form is on (its own world's), the
// form's own values take it (the leave puts them back; its base values follow it, _UpdateGameFormHold); while the world clamp holds the level down,
// the real level kept beside it (the clamp works the play level out again at the next update); otherwise the unit's level moves by the clamp's
// quiet level path (_SetPlayLevel: no level-up packet, hooks or rewards) and its experience is set.  Out of the world: at the next update in it
char const* Player::_ApplyOwnedPrimaryProgress(uint8 level, uint32 xp)
{
    bool const inForm = m_mwGameFormWorld != MW_CLASS_WORLD_NONE;
    uint8 const ownLevel = inForm ? m_mwGameFormOwn.level : (IsWorldLevelClamped() ? m_mwClassSet.ownLevel : GetLevel());
    uint32 const ownXP = inForm ? m_mwGameFormOwn.xp : GetUInt32Value(PLAYER_XP);
    if (ownLevel == level && ownXP == xp)
        return nullptr;
    if (inForm)
    {
        // The leave puts this level back with a bare SetLevel: its base values follow after it (_UpdateGameFormHold)
        if (m_mwGameFormOwn.level != level)
            m_mwGameFormOwnLevelMoved = true;
        m_mwGameFormOwn.level = level;
        m_mwGameFormOwn.xp = xp;
        m_mwClassSet.ownLevel = level;
        UpdateClassSetLevels();
        return "a game form is on: its own values take it";
    }
    if (IsWorldLevelClamped())
    {
        m_mwClassSet.ownLevel = level;
        SetUInt32Value(PLAYER_XP, xp);
        UpdateClassSetLevels();         // The clamp check is asked for: the next update holds the new real level to the world's play maximum
        return "the world clamp is on: the real level takes it, the play level follows at the next update";
    }
    if (!IsInWorld())
    {
        m_mwOwnedLevelCheck = true;
        return "the character is not in the world: its own level follows at its next update in the world";
    }
    _SetPlayLevel(level);
    SetUInt32Value(PLAYER_NEXT_LEVEL_XP, sObjectMgr->GetXPForLevel(level));
    SetUInt32Value(PLAYER_XP, xp);
    return GetLevel() == level ? "the character's own level and experience follow by the quiet level path (no level-up packet, hooks or stock rewards)" :
        "the character's level did NOT follow; the record keeps the report";
}

// Stage 10 chunk 10.10b: at a settled update (in the world, no transfer, switch, reload, form leave or clamp check under way) after a load or a report
// given with a transaction.  A Primary whose world owns its progress: the record wins; a WoW or EverQuest Primary: nothing.  The player's own thread
void Player::_UpdateOwnedPrimaryLevel()
{
    if (!IsInWorld() || IsBeingTeleported() || m_mwClassSwitch.pending || IsProfileSwapReloading() || m_mwGameFormHeld || m_mwGameFormLevelPutBack != 0
        || m_mwWorldClampCheck || !GetSession() || GetSession()->PlayerLoading())
        return;
    m_mwOwnedLevelCheck = false;
    if (!m_mwClassSet.loaded)
        return;
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (!primary.IsSet() || !sMWClassMgr->IsClassProgressOwnedByWorld(primary.cls))
        return;
    MWClassRecordRow const* row = GetClassRecord(primary.cls.world, primary.key);
    if (!row || row->level == 0)
        return;
    bool const inForm = m_mwGameFormWorld != MW_CLASS_WORLD_NONE;
    uint8 const ownLevel = inForm ? m_mwGameFormOwn.level : (IsWorldLevelClamped() ? m_mwClassSet.ownLevel : GetLevel());
    uint32 const ownXP = inForm ? m_mwGameFormOwn.xp : GetUInt32Value(PLAYER_XP);
    uint8 const level = row->level;
    uint32 const xp = row->xp;
    if (char const* applied = _ApplyOwnedPrimaryProgress(level, xp))
        LOG_INFO("server.mwclass", "Player::_UpdateOwnedPrimaryLevel: player {} ({}): its own level {} xp {} differed from its Primary ({}, {})'s record (level {} xp {}): "
            "the record wins; {} (unit level {})", GetName(), GetGUID().GetCounter(), uint32(ownLevel), ownXP, uint32(primary.cls.world), primary.cls.id, uint32(level), xp,
            applied, uint32(GetLevel()));
}

void Player::_KeepClassProgressUndo(MWClassId cls)
{
    m_mwClassProgressUndoSet = true;
    MWClassRecordRow const* row = GetClassRecord(cls.world, cls.id);
    m_mwClassProgressUndoAdded = row == nullptr;
    m_mwClassProgressUndoRow = row ? *row : MWClassRecordRow();
    m_mwClassProgressUndoRow.world = cls.world;
    m_mwClassProgressUndoRow.key = cls.id;
}

bool Player::UndoClassProgress(MWClassId cls)
{
    if (!m_mwClassProgressUndoSet || m_mwClassProgressUndoRow.world != cls.world || m_mwClassProgressUndoRow.key != cls.id)
    {
        LOG_ERROR("entities.player", "Player::UndoClassProgress: player {} ({}): nothing kept to undo for class ({}, {})", GetName(), GetGUID().GetCounter(),
            uint32(cls.world), cls.id);
        return false;
    }
    m_mwClassProgressUndoSet = false;
    std::vector<MWClassRecordRow>& records = m_mwClassSet.records;
    auto itr = std::find_if(records.begin(), records.end(), [cls](MWClassRecordRow const& row) { return row.world == cls.world && row.key == cls.id; });
    if (itr == records.end())
    {
        LOG_ERROR("entities.player", "Player::UndoClassProgress: player {} ({}): class ({}, {}) has no record to undo", GetName(), GetGUID().GetCounter(),
            uint32(cls.world), cls.id);
        return false;
    }
    uint8 const movedLevel = itr->level;
    uint32 const movedXP = itr->xp;
    if (m_mwClassProgressUndoAdded)
        records.erase(itr);
    else
        *itr = m_mwClassProgressUndoRow;
    LOG_INFO("server.mwclass", "Player::UndoClassProgress: player {} ({}): class ({}, {}) record level {} xp {} undone ({}): its module's commit failed", GetName(),
        GetGUID().GetCounter(), uint32(cls.world), cls.id, uint32(movedLevel), movedXP, m_mwClassProgressUndoAdded ? std::string("the record removed") :
        Acore::StringFormat("back to level {} xp {}", uint32(m_mwClassProgressUndoRow.level), m_mwClassProgressUndoRow.xp));
    // The Secondary ran its level seam with the moved level: again with the level it has back.  30-M2a-2 (R-M1, a W1 fix): the rerun raises no
    // peak (its oldLevel is the moved level, which never committed); the restore above already put the kept peak back.  The peak is checked after
    // the rerun, never set: a peak is only ever raised (W1), so a difference is logged, not lowered
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    if (!m_mwClassProgressUndoAdded && secondary.IsSet() && secondary.cls == cls && movedLevel != m_mwClassProgressUndoRow.level)
    {
        _OnClassRealLevelChanged(MW_CLASS_SLOT_SECONDARY, movedLevel, false);
        if (MWClassRecordRow const* row = GetClassRecord(cls.world, cls.id))
            if (row->peakLevel != m_mwClassProgressUndoRow.peakLevel)
                LOG_ERROR("entities.player", "Player::UndoClassProgress: player {} ({}): class ({}, {}) peak level {} after the undo, kept {}: something in the "
                    "level seam's rerun raised it", GetName(), GetGUID().GetCounter(), uint32(cls.world), cls.id, uint32(row->peakLevel),
                    uint32(m_mwClassProgressUndoRow.peakLevel));
    }
    return true;
}

// Stage 10 chunk 10.10: the base values of the level the unit holds, as _SetPlayLevel sets them for a level it moves to (the level's skill maxima, base
// stats, health and mana, the talents held, the stats), with health and powers kept (capped by the new maxima, never refilled).  The level-scaled
// items' stats are left as they are (a form put the character's own items back on at its own level).  The player's own thread
void Player::_ApplyLevelBaseValues()
{
    uint8 const level = GetLevel();
    PlayerLevelInfo info;
    sObjectMgr->GetPlayerLevelInfo(getRace(true), getClass(), level, &info);
    PlayerClassLevelInfo classInfo;
    sObjectMgr->GetPlayerClassLevelInfo(getClass(), level, &classInfo);

    uint32 const health = GetHealth();
    uint32 powers[MAX_POWERS];
    for (uint8 i = POWER_MANA; i < MAX_POWERS; ++i)
        powers[i] = GetPower(Powers(i));

    UpdateSkillsForLevel();
    for (uint8 i = STAT_STRENGTH; i < MAX_STATS; ++i)
        SetCreateStat(Stats(i), info.stats[i]);
    SetCreateHealth(classInfo.basehealth);
    SetCreateMana(GetClassBaseMana(level));
    InitTalentForLevel();
    UpdateAllStats();

    if (IsAlive())
    {
        SetHealth(health);
        for (uint8 i = POWER_MANA; i < MAX_POWERS; ++i)
            SetPower(Powers(i), powers[i]);
    }
    // MergedWorlds 24-P3c (E, A): every class pet (MW.ClassPets.Enable 0: GetPet() only)
    for (Pet* pet : GetClassPetsOrPet())
        pet->SynchronizeLevelWithOwner();
}

bool Player::_SetPlayLevel(uint8 level)
{
    uint8 const oldLevel = GetLevel();
    if (level == 0 || level == oldLevel)
        return false;

    // The level's base values, by the class byte (a stand-in for a Primary of another world), as GiveLevel takes them
    PlayerLevelInfo info;
    sObjectMgr->GetPlayerLevelInfo(getRace(true), getClass(), level, &info);
    PlayerClassLevelInfo classInfo;
    sObjectMgr->GetPlayerClassLevelInfo(getClass(), level, &classInfo);

    // _ApplyAllLevelScaleItemMods takes the maxima down with the items' stats, which would pull health and every power down with them: what the
    // character has is put back after, capped by the new maxima (never a refill)
    uint32 const health = GetHealth();
    uint32 powers[MAX_POWERS];
    for (uint8 i = POWER_MANA; i < MAX_POWERS; ++i)
        powers[i] = GetPower(Powers(i));
    // The slots' play levels before (SetLevel works them out again in the same call), for the world handlers below
    uint8 oldSlotLevels[MAX_MW_CLASS_SLOTS];
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        oldSlotLevels[i] = m_mwClassSet.slots[i].level;

    _ApplyAllLevelScaleItemMods(false);
    SetLevel(level);
    // D216: the level-ranged skills show min(trained, the new maximum); the trained value is never lowered
    UpdateSkillsForLevel();
    for (uint8 i = STAT_STRENGTH; i < MAX_STATS; ++i)
        SetCreateStat(Stats(i), info.stats[i]);
    SetCreateHealth(classInfo.basehealth);
    SetCreateMana(GetClassBaseMana(level));
    // Nothing is reset by a level (stage 6): a build over the new allowance is held by its pick order, glyph sockets close, and both come back
    InitTalentForLevel();
    UpdateAllStats();
    _ApplyAllLevelScaleItemMods(true);

    if (IsAlive())
    {
        SetHealth(health);
        for (uint8 i = POWER_MANA; i < MAX_POWERS; ++i)
            SetPower(Powers(i), powers[i]);
    }

    // MergedWorlds 24-P3c (E, A): every class pet (MW.ClassPets.Enable 0: GetPet() only)
    for (Pet* pet : GetClassPetsOrPet())
        pet->SynchronizeLevelWithOwner();
    if (Guild* guild = GetGuild())
        guild->UpdateMemberData(this, GUILD_MEMBER_DATA_LEVEL, level);

    // The learned class spells follow the gate (held to the play level) now; out of the world it waits for the next update
    ProcessClassSpellsChange();
    SendQuestGiverStatusMultiple();

    // The world modules refresh what goes by a class's play level (mod-everquest: autolearn, class auras, discipline reuse, tracking range); the
    // real level did not change, so oldRealLevel is the slot's real level
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[i];
        if (!slot.IsSet() || slot.level == oldSlotLevels[i])
            continue;
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(slot.cls.world))
            handler->OnClassLevelChanged(this, i, slot.cls, slot.realLevel);
    }
    return true;
}

// SMSG_MW_CLASS_SET (E:\MW\SHARED.md section 3), read by the client as written here, little endian:
//   uint8 version (2), uint8 role (the primary role), uint8 alignment, uint8 slotCount (3), then per slot (Primary, Secondary, Bonus):
//   uint8 world (0xFF: empty, the rest still written as zeros and an empty name), uint16 classId, uint32 classKey, uint8 realLevel,
//   uint8 level (effective, never above realLevel), uint32 flags (bit 0 MW_CLASS_SLOT_FLAG_LENT, round 35; the rest 0), cstring name (mw_class.name, at most 127 bytes);
//   then, since version 2 (stage 2b), uint8 secondaryRole;
//   then, since version 3 (stage 5 chunk 5.3), per slot (Primary, Secondary, Bonus) uint32 freeTalentPoints: the free talent points of the slot's
//   WoW class (Player::GetClassFreeTalentPoints; 0 for an empty slot or a class of another world).  The Primary's is its value when the set was
//   sent: the client keeps reading the Primary's from PLAYER_CHARACTER_POINTS1 and SMSG_TALENTS_INFO, which are always current.  Stage 6 chunk
//   6.4a: the Secondary's is its value when the set was sent too (0 on its Primary version, which cannot be changed); the set is no longer sent
//   again for a point spent, the builds message (SMSG_MW_CLASS_BUILDS) carries the current numbers
// A later field goes after all the slots, never inside one.  The client reads the fields of the versions it knows and leaves the rest unread
void Player::SendClassSet()
{
    MarkCurrenciesChanged(); // MW-DEV 21.1: the login (SendInitialPacketsBeforeAddToMap) and every class change (the hero in use can change)
    // CORE-QUEUE 8c (D1821): the summary follows the class set, at the login and a class switch's end (the next update sends it: a module's data
    // settles first)
    MarkProgressionSummaryDirty();
    if (!m_mwClassSet.loaded || !GetSession())
        return;

    WorldPacket data(SMSG_MW_CLASS_SET, 5 + MAX_MW_CLASS_SLOTS * 36);
    data << uint8(MW_CLASS_SET_PACKET_VERSION);
    data << uint8(m_mwClassSet.role);
    data << uint8(m_mwClassSet.alignment);
    data << uint8(MAX_MW_CLASS_SLOTS);
    for (uint8 slotIndex = 0; slotIndex < MAX_MW_CLASS_SLOTS; ++slotIndex)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[slotIndex];
        if (!slot.IsSet())
        {
            data << uint8(MW_CLASS_WORLD_NONE);
            data << uint16(0);
            data << uint32(0);
            data << uint8(0);
            data << uint8(0);
            data << uint32(0);
            data << uint8(0);   // Empty name
            continue;
        }

        std::string name = slot.info ? slot.info->Name : std::string();
        if (name.size() > MW_CLASS_NAME_MAX_BYTES)
            name.resize(MW_CLASS_NAME_MAX_BYTES);
        data << uint8(slot.cls.world);
        data << uint16(slot.cls.id);
        data << uint32(slot.key);
        data << uint8(slot.realLevel);
        data << uint8(std::min(slot.level, slot.realLevel));
        // Round 35 (D23): the lent bit, from the state _RecomputeClassSet caches (every in-world change of it is followed by this send)
        data << uint32(IsClassLent(slotIndex) ? MW_CLASS_SLOT_FLAG_LENT : 0u);
        data << name;
    }
    // Round 35 (D23): the proof's read of the lent bit; one line only when a slot is sent lent (no line for every other set)
    if (m_mwClassSet.lentSlotMask)
        LOG_INFO("server.mwclass", "Player::SendClassSet: player {} ({}) sent SMSG_MW_CLASS_SET with lent slot mask 0x{:X} (flag 0x{:X})", GetName(),
            GetGUID().ToString(), uint32(m_mwClassSet.lentSlotMask), uint32(MW_CLASS_SLOT_FLAG_LENT));
    data << uint8(m_mwClassSet.secondaryRole);
    uint32 freeTalentPoints[MAX_MW_CLASS_SLOTS] = { };
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        freeTalentPoints[i] = GetClassFreeTalentPoints(i);
        data << uint32(freeTalentPoints[i]);
    }
    SendDirectMessage(&data);
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        m_mwClassSet.lastSentRealLevels[i] = m_mwClassSet.slots[i].realLevel;
        m_mwClassSet.lastSentLevels[i] = m_mwClassSet.slots[i].level;
        m_mwClassSet.lastSentFreeTalentPoints[i] = freeTalentPoints[i];
    }
    // Stage 8 chunk 8.3: the equipment message after the class set (its containers and group masks follow the set)
    SendClassEquipment();
    // MW-DEV 67a: the equipment sets after it (a set's "worn" mark follows the pair and the choices)
    SendEquipSets();
    SendClassBook();                                        // MW-DEV 68a: the class book follows the class set (login, every switch's end)
    // Stage 9 chunk 9.3 (research 13 section 9.2): the carried inventories after the equipment message (the login and every class switch)
    SendCarriedInventories();

    // Stage 5 (chunk 5.5c): what a change of the set moved between the stock spell modifier sums and a family's.  The set is sent at the login
    // (after SMSG_LOGIN_VERIFY_WORLD: every family sum is sent again there, whatever went before it) and at the end of a class switch
    SyncSpellModsWithClient(GetSession()->PlayerLoading());
}

// Stage 10 chunk 10.7 (Player.h)
void Player::SendClassList(bool force)
{
    if (!GetSession())
        return;
    uint8 const world = MapWorlds::GetWorldOfMap(GetMapId());
    uint8 const plane = MapWorlds::GetPlaneOfMap(GetMapId());
    uint16 const place = uint16((uint32(world) << 8) | plane);
    if (!force && place == m_mwClassListPlace)
        return;
    bool const atLogin = m_mwClassListPlace == 0xFFFF;
    m_mwClassListPlace = place;
    GetSession()->SendClassList(world, plane);
    // MW-DEV 68a: the class book's request level is the world stood on's, so the book follows the list (a far teleport to another world, a
    // .reload config that changed a level); at the login SendClassSet has just sent it
    if (!atLogin)
        SendClassBook();
}

// Stage 5 (chunk 5.5c): spell modifier sums per spell family (Player.h, GetSpellModOtherClientFamilies)
static uint32 MakeSentSpellModKey(uint32 clientFamily, SpellModType type, uint8 op, uint8 bit)
{
    return (clientFamily << 24) | (uint32(type == SPELLMOD_FLAT ? 0 : 1) << 16) | (uint32(op) << 8) | bit;
}

MWSpellModFamilies Player::GetSpellModOtherClientFamilies() const
{
    MWSpellModFamilies families;
    uint32 const classMask = GetWowClassRuleMask();
    uint8 const classByte = getClass();
    // One WoW class (or none): the class byte's bit alone, nothing to look up
    if (!classMask || (classByte > 0 && classByte <= 32 && classMask == (1u << (classByte - 1))))
        return families;

    ChrClassesEntry const* byteEntry = sChrClassesStore.LookupEntry(classByte);
    uint32 const byteFamily = byteEntry ? byteEntry->spellfamily : 0;
    for (uint8 cls = 1; cls <= 32; ++cls)
    {
        if (!(classMask & (1u << (cls - 1))))
            continue;
        ChrClassesEntry const* entry = sChrClassesStore.LookupEntry(cls);
        // A family the one byte of the message cannot hold stays in the stock sums
        if (!entry || !entry->spellfamily || entry->spellfamily == byteFamily || entry->spellfamily > 0xFF || families.Has(entry->spellfamily))
            continue;
        if (families.count < MWSpellModFamilies::MAX)
            families.family[families.count++] = entry->spellfamily;
    }
    return families;
}

uint32 Player::GetSpellModClientFamily(SpellModifier const* mod, MWSpellModFamilies const& otherFamilies)
{
    if (!otherFamilies.count)
        return 0;
    // The family IsAffectedBySpellMod tests: the modifier's own spell's
    SpellInfo const* modSpellInfo = sSpellMgr->GetSpellInfo(mod->spellId);
    if (!modSpellInfo || !otherFamilies.Has(modSpellInfo->SpellFamilyName))
        return 0;
    return modSpellInfo->SpellFamilyName;
}

int32 Player::GetSpellModClientSum(uint32 clientFamily, SpellModType type, uint8 op, uint8 bit, MWSpellModFamilies const& otherFamilies) const
{
    if (op >= MAX_SPELLMOD || bit >= 96)
        return 0;
    int32 sum = 0;
    for (SpellModifier const* mod : m_spellMods[op])
    {
        if (mod->type != type || !(mod->mask[bit / 32] & (uint32(1) << (bit % 32))))
            continue;
        uint32 const modClientFamily = GetSpellModClientFamily(mod, otherFamilies);
        if (modClientFamily == clientFamily)
            sum += mod->value;
        else if (clientFamily != 0 && modClientFamily == 0)
        {
            // A family 0 modifier is in every family's sums
            SpellInfo const* modSpellInfo = sSpellMgr->GetSpellInfo(mod->spellId);
            if (modSpellInfo && modSpellInfo->SpellFamilyName == SPELLFAMILY_GENERIC)
                sum += mod->value;
        }
    }
    return sum;
}

void Player::NoteSentSpellMod(uint32 clientFamily, SpellModType type, uint8 op, uint8 bit, int32 value)
{
    uint32 const key = MakeSentSpellModKey(clientFamily, type, op, bit);
    if (value)
        m_mwSentSpellMods[key] = value;
    else
        m_mwSentSpellMods.erase(key);
}

void Player::SyncSpellModsWithClient(bool resendFamilies)
{
    if (!GetSession())
        return;

    MWSpellModFamilies const otherFamilies = GetSpellModOtherClientFamilies();
    bool familyTold = false;
    for (auto const& [key, value] : m_mwSentSpellMods)
    {
        if ((key >> 24) != 0)
        {
            familyTold = true;
            break;
        }
    }
    // One WoW class, and no family sum ever told: the stock packets alone, as they always were
    if (!otherFamilies.count && !familyTold)
        return;

    // Every sum as it should stand now
    std::unordered_map<uint32, int32> wanted;
    for (uint8 op = 0; op < MAX_SPELLMOD; ++op)
    {
        for (SpellModifier const* mod : m_spellMods[op])
        {
            if (!mod->mask)
                continue;
            uint32 const modClientFamily = GetSpellModClientFamily(mod, otherFamilies);
            bool generic = false;
            if (modClientFamily == 0 && otherFamilies.count)
            {
                SpellInfo const* modSpellInfo = sSpellMgr->GetSpellInfo(mod->spellId);
                generic = modSpellInfo && modSpellInfo->SpellFamilyName == SPELLFAMILY_GENERIC;
            }
            for (uint8 bit = 0; bit < 96; ++bit)
            {
                if (!(mod->mask[bit / 32] & (uint32(1) << (bit % 32))))
                    continue;
                wanted[MakeSentSpellModKey(modClientFamily, mod->type, op, bit)] += mod->value;
                if (generic)
                    for (uint32 f = 0; f < otherFamilies.count; ++f)
                        wanted[MakeSentSpellModKey(otherFamilies.family[f], mod->type, op, bit)] += mod->value;
            }
        }
    }
    for (auto itr = wanted.begin(); itr != wanted.end();)
    {
        if (!itr->second)
            itr = wanted.erase(itr);
        else
            ++itr;
    }

    // What differs from what the client holds: the new value, or 0 for one it holds and should no longer.  Sorted, so the packets come in one order
    std::vector<std::pair<uint32, int32>> changes;
    for (auto const& [key, value] : wanted)
    {
        auto sent = m_mwSentSpellMods.find(key);
        if (sent == m_mwSentSpellMods.end() || sent->second != value || (resendFamilies && (key >> 24) != 0))
            changes.emplace_back(key, value);
    }
    for (auto const& [key, value] : m_mwSentSpellMods)
        if (wanted.find(key) == wanted.end())
            changes.emplace_back(key, 0);
    std::sort(changes.begin(), changes.end());

    WorldPacket familyData(SMSG_MW_SPELL_MOD_FAMILY, 1 + 2 + changes.size() * 8);
    familyData << uint8(0);                         // flags: none yet
    size_t const countPos = familyData.wpos();
    familyData << uint16(0);
    uint16 familyCount = 0;
    for (auto const& [key, value] : changes)
    {
        uint32 const family = key >> 24;
        uint8 const typeIndex = uint8((key >> 16) & 0xFF);
        uint8 const op = uint8((key >> 8) & 0xFF);
        uint8 const bit = uint8(key & 0xFF);
        if (family == 0)
        {
            WorldPacket data(typeIndex == 0 ? SMSG_SET_FLAT_SPELL_MODIFIER : SMSG_SET_PCT_SPELL_MODIFIER, (1 + 1 + 4));
            data << uint8(bit);
            data << uint8(op);
            data << int32(value);
            SendDirectMessage(&data);
            continue;
        }
        familyData << uint8(family);
        familyData << uint8(typeIndex);
        familyData << uint8(op);
        familyData << uint8(bit);
        familyData << int32(value);
        ++familyCount;
    }
    if (familyCount)
    {
        familyData.put<uint16>(countPos, familyCount);
        SendDirectMessage(&familyData);
    }

    m_mwSentSpellMods = std::move(wanted);
}

// mw_character as memory holds it, a mw_character_class row for an active class that has none, and the Primary's talent hold level.  A missing
// Primary row, and a missing Secondary row at the stage 2 bootstrap (no mw_character row at this load), are made from what `characters` holds
// (the active pre-rewrite profile's level was the character's); any other missing Secondary row is a new class at the start level (stage 3b-1).
// A row that is there is left as it is; the next save brings it up to date.  Its own transaction
void Player::_PersistClassSetNow()
{
    if (!m_mwClassSet.loaded)
        return;

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _AppendClassSetPersist(trans);
    CharacterDatabase.CommitTransaction(trans);
    m_mwClassSet.dirty = false;
    _RecomputeClassLevels();
}

// Stage 6 chunk 6.2: _PersistClassSetNow's statements, appended to the caller's transaction (also the take-over's, so a character's first login with
// chunk 6.2 writes its class set, its flag and its learned rows together).  Memory: the records of the active classes are made if missing (the rows
// the statements make), the Primary's talent hold level copied onto its record
void Player::_AppendClassSetPersist(CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    MWClassSet& classSet = m_mwClassSet;
    MWActiveClass const& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass const& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CHARACTER);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, classSet.role);
    stmt->SetData(2, classSet.alignment);
    stmt->SetData(3, primary.cls.world);
    stmt->SetData(4, primary.key);
    stmt->SetData(5, secondary.IsSet() ? secondary.cls.world : uint8(MW_CLASS_WORLD_NONE));
    stmt->SetData(6, secondary.IsSet() ? secondary.key : 0u);
    stmt->SetData(7, classSet.activeInventory);
    stmt->SetData(8, classSet.flags);
    stmt->SetData(9, classSet.secondaryRole);
    trans->Append(stmt);

    uint32 createdAt = GetClassRecordCreationTime();
    for (MWActiveClass const* slot : { &primary, &secondary })
    {
        if (!slot->IsSet())
            continue;

        if (slot == &primary || !classSet.rowLoaded)
        {
            // T799: this copies characters.level and xp.  During a tether a crash left on (an EverQuest mentorship), those are the borrowed level's,
            // so the new record holds a borrowed level until the next character save, which writes the own level and experience over it
            // (_SaveClassSet asks OnPlayerGetOwnLevel).  The window is one crash before a save
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER);
            stmt->SetData(0, slot->cls.world);
            stmt->SetData(1, slot->key);
            stmt->SetData(2, slot->cls.id);
            stmt->SetData(3, createdAt);
            stmt->SetData(4, lowGuid);
            trans->Append(stmt);
        }
        else
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, slot->cls.world);
            stmt->SetData(2, slot->key);
            stmt->SetData(3, slot->cls.id);
            stmt->SetData(4, GetNewClassStartLevel(slot->cls));
            stmt->SetData(5, createdAt);
            trans->Append(stmt);
        }
        _GetOrAddClassRecord(*slot);
    }

    // The Primary's talent hold level (its row exists now): a module's carry-over at login commits with the flag that marks it done
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_TALENT_HOLD);
    stmt->SetData(0, classSet.talentHoldLevel);
    stmt->SetData(1, lowGuid);
    stmt->SetData(2, primary.cls.world);
    stmt->SetData(3, primary.key);
    trans->Append(stmt);
    _GetOrAddClassRecord(primary).talentHoldLevel = classSet.talentHoldLevel;
}

// In SaveToDB's transaction (from _SaveCharacter, with the values `characters` gets: a game identity form saves the character's own):
// mw_character when it changed, the Primary's row with every value mirrored and its talent hold level, the Secondary's with its own level and
// experience as memory holds them (stage 3b-1; the rest of its row only when the row is made).  Never an effective level
void Player::_SaveClassSet(CharacterDatabaseTransaction trans, PlayerSaveValues const& saveValues)
{
    // A character being created has no set: its first login makes it
    if (!m_mwClassSet.loaded)
        return;

    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    MWClassSet& classSet = m_mwClassSet;
    MWActiveClass const& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass const& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];

    CharacterDatabasePreparedStatement* stmt = nullptr;
    if (classSet.dirty)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CHARACTER);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, classSet.role);
        stmt->SetData(2, classSet.alignment);
        stmt->SetData(3, primary.cls.world);
        stmt->SetData(4, primary.key);
        stmt->SetData(5, secondary.IsSet() ? secondary.cls.world : uint8(MW_CLASS_WORLD_NONE));
        stmt->SetData(6, secondary.IsSet() ? secondary.key : 0u);
        stmt->SetData(7, classSet.activeInventory);
        stmt->SetData(8, classSet.flags);
        stmt->SetData(9, classSet.secondaryRole);
        trans->Append(stmt);
        classSet.dirty = false;
    }

    float restBonus = std::isfinite(_restBonus) ? _restBonus : 0.0f;
    uint32 createdAt = GetClassRecordCreationTime();
    for (MWActiveClass const* slot : { &primary, &secondary })
    {
        if (!slot->IsSet())
            continue;

        bool isPrimary = slot == &primary;
        MWClassRecordRow& row = _GetOrAddClassRecord(*slot);
        if (isPrimary)
        {
            // Stage 10 chunk 10.10: a Primary whose world owns its progress keeps the level and experience its module reported (SetClassProgress, which
            // moves the unit or a form's own values with it), never the unit's: a level the unit got some other way (a GM's .levelup or .character
            // level) must not overwrite its game character's.  What heals the unit is the core (chunk 10.10b): after every load (a login, a switch's
            // reload) the first settled update brings the character's own level and experience back to this record (_UpdateOwnedPrimaryLevel)
            // T799: nor a level a module lends the unit (an EverQuest mentorship): the record keeps the own level, so the peak below never takes a
            // borrowed one, and takes the own experience the module gives (the unit's is the borrowed level's), or keeps the record's when the
            // module gave none (MW_OWN_XP_UNKNOWN).  characters.level and characters.xp still save the unit's (the module's login restore puts a
            // tether's level back from them)
            if (!sMWClassMgr->IsClassProgressOwnedByWorld(slot->cls))
            {
                uint8 ownLevel = saveValues.Level;
                uint32 ownXP = saveValues.XP;
                if (!_GetPrimaryOwnProgress(ownLevel, ownXP))
                {
                    row.level = saveValues.Level;
                    row.xp = saveValues.XP;
                }
                else
                {
                    row.level = ownLevel;
                    if (ownXP != MW_OWN_XP_UNKNOWN)
                        row.xp = ownXP;
                }
            }
            row.talentHoldLevel = classSet.talentHoldLevel;
        }

        stmt = CharacterDatabase.GetPreparedStatement(isPrimary ? CHAR_UPS_MW_CHARACTER_CLASS : CHAR_UPS_MW_CHARACTER_CLASS_LEVEL);
        uint8 index = 0;
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, slot->cls.world);
        stmt->SetData(index++, slot->key);
        stmt->SetData(index++, slot->cls.id);
        stmt->SetData(index++, row.level);
        stmt->SetData(index++, row.xp);
        stmt->SetData(index++, restBonus);
        stmt->SetData(index++, m_Played_time[PLAYED_TIME_LEVEL]);
        stmt->SetData(index++, saveValues.Health);
        for (uint32 i = 0; i < MAX_STOCK_POWERS; ++i)  // MergedWorlds power extension: the power1..7 columns
            stmt->SetData(index++, saveValues.Powers[i]);
        stmt->SetData(index++, m_specsCount);
        stmt->SetData(index++, m_activeSpec);
        stmt->SetData(index++, m_resetTalentsCost);
        stmt->SetData(index++, uint32(m_resetTalentsTime));
        stmt->SetData(index++, createdAt);
        if (isPrimary)
            stmt->SetData(index++, classSet.talentHoldLevel);
        // Stage 6 chunk 6.2 (W1): the peak level, kept as the highest of the stored and this one by the statement.  The Primary's own level is
        // the one just saved (outside a game identity form's level, which saveValues already leaves out)
        if (isPrimary)
            row.peakLevel = std::max({ row.peakLevel, row.level, row.talentHoldLevel });
        stmt->SetData(index++, row.peakLevel);
        trans->Append(stmt);
    }

    // Stage 10 chunk 10.3 (research 15 sections 3.1 and 4.2): the rows a module's report marked (SetClassProgress), whatever slot they are in.  The
    // Primary's and the Secondary's were just written with the rest of their row; every other one (a held Ragnarok class whose game character levelled,
    // or that the module's fill made) is written here, so the record and the module's own row (its save hook, earlier in this transaction) commit
    // together.  Only the class, the level, the experience, the marks and the peak level (no character value is put on such a record)
    for (MWClassRecordRow& row : classSet.records)
    {
        if (!row.progressMarked)
            continue;
        row.progressMarked = false;
        bool const inSlot = (primary.IsSet() && row.world == primary.cls.world && row.key == primary.key) ||
            (secondary.IsSet() && row.world == secondary.cls.world && row.key == secondary.key);
        if (!inSlot)
            AppendClassProgressRow(trans, lowGuid, row);
    }

    // Stage 10 chunk 10.11 (research 15a section 3.1, research 15b section 2.3): the remembered set of the place stood on follows the set there: a
    // memory comparison, a row only when it differs.  Never while the set does not fit the place, never during a transfer (the map is still the old
    // one's until the arrival).  Research 18 chunk 18.14 (L3: the class pair of a world is this row): a place with no row gets one (15a 3.1 "Written
    // (2)": an absent row differs), so a world entered without a border's switch remembers its pair too; on a battleground or arena map only a row
    // the place already has follows (a visit there never makes one)
    Map const* placeMap = FindMap();
    // T1389: a teleport within the map doesn't count as a transfer, or a logout before the client's answer leaves the old pair in the row
    if (IsInWorld() && !IsBeingTeleportedFar() && primary.IsSet() && placeMap)
    {
        uint32 const mapId = GetMapId();
        uint8 const world = MapWorlds::GetWorldOfMap(mapId);
        uint8 const plane = MapWorlds::GetPlaneOfMap(mapId);
        MWClassId const secondaryClass = secondary.IsSet() ? secondary.cls : MWClassId();
        MWWorldSetRow const* placeRow = GetWorldSetRow(world, plane);
        bool const write = placeRow ? (placeRow->primary != primary.cls || placeRow->secondary != secondaryClass) : !placeMap->IsBattlegroundOrArena();
        if (write && DoesClassSetFitPlace(world, plane))
        {
            MWWorldSetRow updated;
            if (placeRow)
                updated = *placeRow;
            updated.world = world;
            updated.plane = plane;
            updated.primary = primary.cls;
            updated.primaryKey = primary.key;
            updated.secondary = secondaryClass;
            updated.secondaryKey = secondary.IsSet() ? secondary.key : 0;
            _AppendWorldSetRow(trans, updated);
            _SetWorldSetRow(updated);
        }
    }
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.4a: talent builds (MWDevNotes research 11a sections 1, 2, 4, 7; DESIGN.md section 9, D112 to D133).
//
// A WoW class in the Secondary slot has two talent builds beside its Primary P: its Primary version (its OWN build, the one it has as a Primary:
// in effect, but it cannot be changed in the Secondary slot) and its Secondary version under P (free to fill up to the allowance of the lower of
// its level and P's).  The toggle between them is kept per class and Primary (mw_character_class_build.talent_version).  The live talent table
// holds each active WoW class's SELECTED build and nothing else; every other build rests in mw_character_class_talent under its build key
// (research 11a 1.3).  The class switch engine moves rows by that key (PlayerClassSwitch.cpp); a flip moves one class's rows (SetClassBuildVersion).
// Chunk 6.4b (the block at the end of this file) holds the points of a build over its allowance by its pick order (0 free points, the first
// allowance-many points in effect).  Glyph pages per version are chunk 6.4c (the glyph toggle is stored, not used).
//
// Threads: everything here is the player's own state, read and written on the thread that owns the player: its map thread (a learn, a reset at a
// trainer, a level change, the class switch engine) or the world thread while no map updates (a GM command, the client's CMSG_MW_CLASS_BUILD_SET,
// which is PROCESS_THREADUNSAFE).  The waits on the database (the flip, a reset of a build at rest) block that thread, as the class switch's do.
// Nothing is shared between players
// =====================================================================================================================================================

MWClassBuildRow const* Player::GetClassBuildRow(uint8 world, uint32 key, uint8 underWorld, uint32 underKey) const
{
    for (MWClassBuildRow const& row : m_mwClassBuilds)
        if (row.world == world && row.key == key && row.underWorld == underWorld && row.underKey == underKey)
            return &row;
    return nullptr;
}

uint8 Player::GetSecondaryTalentVersion() const
{
    if (!HasWowSecondaryForTalents())
        return MW_BUILD_VERSION_PRIMARY;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    // A pair with no row is on its own build: a WoW Secondary held before chunk 6.4a, whose live rows are its own build (research 11a 1.3)
    MWClassBuildRow const* row = GetClassBuildRow(secondary.cls.world, secondary.key, primary.cls.world, primary.key);
    return row ? row->talentVersion : uint8(MW_BUILD_VERSION_PRIMARY);
}

bool Player::HasTwoTalentVersions(uint8 slot) const
{
    return slot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents();
}

MWBuildKey Player::GetLiveTalentBuildKey(uint8 slot) const
{
    MWBuildKey none;
    none.world = MW_CLASS_WORLD_NONE;
    if (!m_mwClassSet.loaded)
        return none;
    if (slot == MW_CLASS_SLOT_PRIMARY)
    {
        // A Primary that is not a WoW class has no talents (D79)
        MWActiveClass const& primary = GetPrimaryClass();
        if (!primary.IsSet() || primary.cls.world != MW_WORLD_AZEROTH || primary.cls.id == 0 || primary.cls.id > 32)
            return none;
        return MWBuildKey(primary.cls.world, primary.key);
    }
    if (slot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents())
    {
        MWActiveClass const& primary = GetPrimaryClass();
        MWActiveClass const& secondary = GetSecondaryClass();
        if (GetSecondaryTalentVersion() == MW_BUILD_VERSION_SECONDARY)
            return MWBuildKey(secondary.cls.world, secondary.key, primary.cls.world, primary.key);
        return MWBuildKey(secondary.cls.world, secondary.key);
    }
    return none;
}

MWBuildKey Player::GetOtherTalentBuildKey(uint8 slot) const
{
    MWBuildKey none;
    none.world = MW_CLASS_WORLD_NONE;
    if (!HasTwoTalentVersions(slot))
        return none;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    if (GetSecondaryTalentVersion() == MW_BUILD_VERSION_SECONDARY)
        return MWBuildKey(secondary.cls.world, secondary.key);
    return MWBuildKey(secondary.cls.world, secondary.key, primary.cls.world, primary.key);
}

bool Player::CanChangeTalentsOfSlot(uint8 slot, std::string* reason) const
{
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return true;
    if (slot != MW_CLASS_SLOT_SECONDARY || !HasWowSecondaryForTalents())
    {
        if (reason)
            *reason = "Your Secondary class has no talents.";
        return false;
    }
    if (GetSecondaryTalentVersion() == MW_BUILD_VERSION_PRIMARY)
    {
        // Research 11a section 7.5: the text the talent screen shows on a Primary version in the Secondary slot
        if (reason)
        {
            std::string const className = sMWClassMgr->GetClassName(GetSecondaryClass().cls);
            *reason = Acore::StringFormat("This is your {}'s Primary version. It cannot be changed while {} is your Secondary.", className, className);
        }
        return false;
    }
    return true;
}

uint8 Player::GetTalentLevelForSlot(uint8 slot) const
{
    // The Primary's talent level: its level, raised to the level whose talent points it kept after a death (W1).  Stage 3b-2: never above the
    // world clamp's level while that is on (the hold level would otherwise lift the talents and glyph sockets over the clamp)
    uint8 primaryLevel = std::max<uint8>(GetLevel(), GetClassTalentHoldLevel());
    if (m_mwClassSet.worldClampLevel != 0)
        primaryLevel = std::min(primaryLevel, m_mwClassSet.worldClampLevel);
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return primaryLevel;
    if (slot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents())
        return std::min<uint8>(GetClassRealLevel(MW_CLASS_SLOT_SECONDARY), primaryLevel);
    return 0;
}

uint32 Player::GetParkedBuildPoints(MWBuildKey const& build, uint8 specMask) const
{
    uint32 points = 0;
    for (MWParkedTalentRow const& row : m_mwParkedTalents)
        if (row.build == build && (row.specMask & specMask) != 0)
            if (TalentSpellPos const* talentPos = GetTalentSpellPos(row.spell))
                points += talentPos->rank + 1;
    return points;
}

// Login and the class switch's reload, after _LoadTalents: the toggles, the copy of the parked rows and the pick order replace what memory held.
// A parked row under the key of a build that is live breaks the invariant (research 11a 1.3): it is logged and left where it is (the next switch
// or flip that would park into that key refuses, so nothing is overwritten).  Then the pick order is repaired against the live builds (2.3)
void Player::_LoadClassBuilds(PreparedQueryResult buildsResult, PreparedQueryResult parkedResult, PreparedQueryResult picksResult)
{
    m_mwClassBuilds.clear();
    m_mwParkedTalents.clear();
    m_mwPicks.clear();

    if (buildsResult)
    {
        do
        {
            Field* fields = buildsResult->Fetch();
            MWClassBuildRow row;
            row.world = fields[0].Get<uint8>();
            row.key = fields[1].Get<uint32>();
            row.underWorld = fields[2].Get<uint8>();
            row.underKey = fields[3].Get<uint32>();
            row.talentVersion = fields[4].Get<uint8>() == MW_BUILD_VERSION_SECONDARY ? MW_BUILD_VERSION_SECONDARY : MW_BUILD_VERSION_PRIMARY;
            row.glyphVersion = fields[5].Get<uint8>() == MW_BUILD_VERSION_SECONDARY ? MW_BUILD_VERSION_SECONDARY : MW_BUILD_VERSION_PRIMARY;
            m_mwClassBuilds.push_back(row);
        } while (buildsResult->NextRow());
    }

    if (parkedResult)
    {
        do
        {
            Field* fields = parkedResult->Fetch();
            MWParkedTalentRow row;
            row.build = MWBuildKey(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint32>());
            row.spell = fields[4].Get<uint32>();
            row.specMask = fields[5].Get<uint8>();
            m_mwParkedTalents.push_back(row);
        } while (parkedResult->NextRow());
    }

    if (picksResult)
    {
        do
        {
            Field* fields = picksResult->Fetch();
            MWBuildKey const build(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint32>());
            uint8 const spec = fields[4].Get<uint8>();
            // The rows come ordered by build, spec and sequence
            if (m_mwPicks.empty() || m_mwPicks.back().build != build || m_mwPicks.back().spec != spec)
            {
                MWPickList list;
                list.build = build;
                list.spec = spec;
                m_mwPicks.push_back(list);
            }
            MWPickRow row;
            row.seq = fields[5].Get<uint32>();
            row.kind = fields[6].Get<uint8>();
            row.entry = fields[7].Get<uint32>();
            row.rank = fields[8].Get<uint16>();
            row.levelTaken = fields[9].Get<uint8>();
            row.level2Taken = fields[10].Get<uint8>();
            row.takenAt = fields[11].Get<uint32>();
            m_mwPicks.back().rows.push_back(row);
        } while (picksResult->NextRow());
        for (MWPickList& list : m_mwPicks)
            list.savedCount = uint32(list.rows.size());
    }

    for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
    {
        MWBuildKey const live = GetLiveTalentBuildKey(slot);
        if (live.world == MW_CLASS_WORLD_NONE)
            continue;
        uint32 misplaced = 0;
        for (MWParkedTalentRow const& row : m_mwParkedTalents)
            if (row.build == live)
                ++misplaced;
        if (misplaced != 0)
            LOG_ERROR("entities.player", "Player::_LoadClassBuilds: player {} ({}) has {} talent rows parked under the key of its live build {} (slot {}); they are left where they are, "
                "and a switch or flip that would park into that key is refused", GetName(), GetGUID().GetCounter(), misplaced, live.ToString(), uint32(slot));
    }

    _ReconcileTalentPicks();
}

MWPickList& Player::_GetTalentPickList(MWBuildKey const& build, uint8 spec)
{
    for (MWPickList& list : m_mwPicks)
        if (list.build == build && list.spec == spec)
            return list;
    MWPickList list;
    list.build = build;
    list.spec = spec;
    m_mwPicks.push_back(list);
    return m_mwPicks.back();
}

// Research 11a section 2.2: one row per point gained, for the live build of the slot's class and the active spec, with the level that counts for
// that build (section 4.1) and the time.  Written by the next save with the talents (_SaveTalentPicks)
void Player::_AddTalentPicks(uint8 slot, uint32 talentId, uint32 fromRank, uint32 toRank)
{
    MWBuildKey const build = GetLiveTalentBuildKey(slot);
    if (build.world == MW_CLASS_WORLD_NONE || toRank <= fromRank)
        return;
    MWPickList& list = _GetTalentPickList(build, GetActiveSpec());
    uint32 seq = list.rows.empty() ? 0 : list.rows.back().seq;
    uint8 const level = GetTalentLevelForSlot(slot);
    uint32 const now = uint32(GameTime::GetGameTime().count());
    for (uint32 rank = fromRank + 1; rank <= toRank; ++rank)
    {
        MWPickRow row;
        row.seq = ++seq;
        row.kind = MW_PICK_KIND_WOW_TALENT;
        row.entry = talentId;
        row.rank = uint16(rank);
        row.levelTaken = level;
        row.takenAt = now;
        list.rows.push_back(row);
    }
}

// Research 11a section 2.3: the pick order of each live build and spec is compared with the build.  A row for a talent the build does not have,
// or beyond its rank, or out of its rank's turn, is dropped (the list is then written whole at the next save); points the build has and the order
// lacks are appended in a made-up order, level 0: by the talent's row in its tab (top first), then by tab, within a row a talent that another
// talent of the build in the row depends on first, then by column, each talent's ranks rising.  Every prefix of that order is a valid build (the
// "five points per row above" rule counts a tab's own points, and no talent depends on one in a lower row or another tab: section 2.3).  Never
// resets anything, never refuses.  Rows of other kinds (other games' picks) are kept as they are
void Player::_ReconcileTalentPicks()
{
    if (!m_mwClassSet.loaded)
        return;

    for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
    {
        MWBuildKey const build = GetLiveTalentBuildKey(slot);
        if (build.world == MW_CLASS_WORLD_NONE || build.key == 0 || build.key > 32)
            continue;
        uint32 const classBit = 1u << (build.key - 1);

        for (uint8 spec = 0; spec < MAX_TALENT_SPECS; ++spec)
        {
            // The build's talents in this spec, at their real ranks
            std::map<uint32, uint32> ranks;
            for (PlayerTalentMap::const_iterator itr = m_talents.begin(); itr != m_talents.end(); ++itr)
            {
                if (itr->second->State == PLAYERSPELL_REMOVED || (itr->second->specMask & (1u << spec)) == 0)
                    continue;
                TalentSpellPos const* talentPos = GetTalentSpellPos(itr->first);
                TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
                TalentTabEntry const* talentTab = talentInfo ? sTalentTabStore.LookupEntry(talentInfo->TalentTab) : nullptr;
                if (!talentTab || (talentTab->ClassMask & classBit) == 0)
                    continue;
                ranks[talentPos->talent_id] = std::max<uint32>(ranks[talentPos->talent_id], talentPos->rank + 1);
            }

            bool hasList = false;
            for (MWPickList const& list : m_mwPicks)
                if (list.build == build && list.spec == spec)
                    hasList = true;
            if (ranks.empty() && !hasList)
                continue;

            MWPickList& list = _GetTalentPickList(build, spec);
            std::map<uint32, uint32> counted;
            std::vector<MWPickRow> kept;
            uint32 dropped = 0;
            for (MWPickRow const& row : list.rows)
            {
                if (row.kind != MW_PICK_KIND_WOW_TALENT)
                {
                    kept.push_back(row);
                    continue;
                }
                std::map<uint32, uint32>::const_iterator rankItr = ranks.find(row.entry);
                uint32 const done = counted[row.entry];
                if (rankItr != ranks.end() && done < rankItr->second && row.rank == done + 1)
                {
                    counted[row.entry] = done + 1;
                    kept.push_back(row);
                }
                else
                    ++dropped;
            }

            // The points the order lacks, in the made-up order
            std::vector<TalentEntry const*> missing;
            for (std::pair<uint32 const, uint32> const& talent : ranks)
                if (counted[talent.first] < talent.second)
                    if (TalentEntry const* talentInfo = sTalentStore.LookupEntry(talent.first))
                        missing.push_back(talentInfo);
            auto dependedOnInRow = [&ranks](TalentEntry const* talentInfo)
            {
                for (std::pair<uint32 const, uint32> const& other : ranks)
                    if (TalentEntry const* otherInfo = sTalentStore.LookupEntry(other.first))
                        if (otherInfo->DependsOn == talentInfo->TalentID && otherInfo->TalentTab == talentInfo->TalentTab && otherInfo->Row == talentInfo->Row)
                            return true;
                return false;
            };
            auto tabPage = [](TalentEntry const* talentInfo) -> uint32
            {
                TalentTabEntry const* talentTab = sTalentTabStore.LookupEntry(talentInfo->TalentTab);
                return talentTab ? talentTab->tabpage : 0u;
            };
            std::sort(missing.begin(), missing.end(), [&](TalentEntry const* left, TalentEntry const* right)
            {
                if (left->Row != right->Row)
                    return left->Row < right->Row;
                if (tabPage(left) != tabPage(right))
                    return tabPage(left) < tabPage(right);
                bool const leftFirst = dependedOnInRow(left);
                bool const rightFirst = dependedOnInRow(right);
                if (leftFirst != rightFirst)
                    return leftFirst;
                if (left->Col != right->Col)
                    return left->Col < right->Col;
                return left->TalentID < right->TalentID;
            });

            uint32 seq = 0;
            for (MWPickRow const& row : kept)
                seq = std::max(seq, row.seq);
            uint32 appended = 0;
            for (TalentEntry const* talentInfo : missing)
            {
                for (uint32 rank = counted[talentInfo->TalentID] + 1; rank <= ranks[talentInfo->TalentID]; ++rank)
                {
                    MWPickRow row;
                    row.seq = ++seq;
                    row.kind = MW_PICK_KIND_WOW_TALENT;
                    row.entry = talentInfo->TalentID;
                    row.rank = uint16(rank);
                    kept.push_back(row);
                    ++appended;
                }
            }

            if (dropped != 0)
            {
                list.rewrite = true;
                list.savedCount = 0;
            }
            list.rows = kept;
            if (dropped != 0 || appended != 0)
                LOG_INFO("server.mwclass", "Player::_ReconcileTalentPicks: player {} ({}) build {} spec {}: {} pick rows dropped, {} appended in the made-up order ({} rows now)",
                    GetName(), GetGUID().GetCounter(), build.ToString(), uint32(spec), dropped, appended, uint32(list.rows.size()));
        }
    }
}

// Beside _SaveTalents, in the character's save transaction: a list to be written whole has its rows of the build and spec deleted first; then the
// rows not yet in the database (upserts: this transaction must not fail on a pick row)
void Player::_SaveTalentPicks(CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (MWPickList& list : m_mwPicks)
    {
        if (list.rewrite)
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CLASS_PICKS_OF_BUILD_SPEC);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, list.build.world);
            stmt->SetData(2, list.build.key);
            stmt->SetData(3, list.build.underWorld);
            stmt->SetData(4, list.build.underKey);
            stmt->SetData(5, list.spec);
            trans->Append(stmt);
            list.savedCount = 0;
        }
        for (std::size_t i = list.savedCount; i < list.rows.size(); ++i)
        {
            MWPickRow const& row = list.rows[i];
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_PICK);
            uint8 index = 0;
            stmt->SetData(index++, lowGuid);
            stmt->SetData(index++, list.build.world);
            stmt->SetData(index++, list.build.key);
            stmt->SetData(index++, list.build.underWorld);
            stmt->SetData(index++, list.build.underKey);
            stmt->SetData(index++, list.spec);
            stmt->SetData(index++, row.seq);
            stmt->SetData(index++, row.kind);
            stmt->SetData(index++, row.entry);
            stmt->SetData(index++, row.rank);
            stmt->SetData(index++, row.levelTaken);
            stmt->SetData(index++, row.level2Taken);
            stmt->SetData(index++, row.takenAt);
            trans->Append(stmt);
        }
        list.savedCount = uint32(list.rows.size());
        list.rewrite = false;
    }
}

// SMSG_MW_CLASS_BUILDS (0x543, E:\MW\SHARED.md section 3; research 11a section 7.2), little endian:
//   uint8 version (1), uint8 activeSpec, uint8 classCount (the active WoW classes: 0, 1 or 2), then per class:
//   uint8 slot (0 Primary, 1 Secondary), uint16 classId, uint8 flags (1: it has two versions, a WoW class in the Secondary slot; 2: its talents can
//   be changed now; 4: its glyphs can be changed now), uint8 talentVersion (the selected one, the one SMSG_TALENTS_INFO carries: 0 the Primary
//   version, 1 the Secondary version), uint8 glyphVersion, uint8 level (the level that counts for it, research 11a 4.1), uint32 allowance,
//   uint32 spent (the selected build, active spec, real ranks), uint32 free, uint32 otherSpent (the version not selected, active spec; 0 when
//   there is none), uint32 otherFree (what it would have free if selected; always 0 for a Primary version), uint8 heldCount, heldCount times
//   (uint32 talentId, uint8 effectiveRank, uint8 levelOfNextRank), uint8 specCount, specCount times (uint8 openSocketMask, 6 times uint16 glyphId)
// Stage 6 chunk 6.4b fills the held list (each talent of the live build whose effective rank is below its real rank, from the last pass, in talent
// id order; effectiveRank 0 to real rank - 1; levelOfNextRank the level that counts at which its next point comes back, 0 when no level brings it).
// Stage 6 chunk 6.4c fills the glyph block (the class's selected page per spec, with the page's open sockets) and flag 4 (the selected page can be
// changed: the Primary slot's, or a WoW Secondary's Secondary page).  A later field goes at the end of a class's block only with a new version number
void Player::BuildClassBuildsPacket(WorldPacket& data) const
{
    uint8 const specMask = GetActiveSpecMask();
    std::vector<uint8> slots;
    if (GetLiveTalentBuildKey(MW_CLASS_SLOT_PRIMARY).world != MW_CLASS_WORLD_NONE)
        slots.push_back(MW_CLASS_SLOT_PRIMARY);
    if (HasWowSecondaryForTalents())
        slots.push_back(MW_CLASS_SLOT_SECONDARY);

    data << uint8(MW_CLASS_BUILDS_PACKET_VERSION);
    data << uint8(GetActiveSpec());
    data << uint8(slots.size());
    for (uint8 slot : slots)
    {
        MWActiveClass const& active = slot == MW_CLASS_SLOT_PRIMARY ? GetPrimaryClass() : GetSecondaryClass();
        bool const twoVersions = HasTwoTalentVersions(slot);
        bool const changeable = CanChangeTalentsOfSlot(slot);
        uint8 const talentVersion = slot == MW_CLASS_SLOT_SECONDARY ? GetSecondaryTalentVersion() : uint8(MW_BUILD_VERSION_PRIMARY);
        uint8 glyphVersion = MW_BUILD_VERSION_PRIMARY;
        if (slot == MW_CLASS_SLOT_SECONDARY)
            if (MWClassBuildRow const* row = GetClassBuildRow(active.cls.world, active.key, GetPrimaryClass().cls.world, GetPrimaryClass().key))
                glyphVersion = row->glyphVersion;
        uint32 const allowance = CalculateTalentsPoints(slot);
        uint32 const spent = GetUsedTalentPoints(slot);
        uint32 otherSpent = 0;
        uint32 otherFree = 0;
        if (twoVersions)
        {
            otherSpent = GetParkedBuildPoints(GetOtherTalentBuildKey(slot), specMask);
            // The other version is the Secondary version when the Primary version is selected
            if (talentVersion == MW_BUILD_VERSION_PRIMARY)
                otherFree = allowance > otherSpent ? allowance - otherSpent : 0;
        }
        uint8 flags = 0;
        if (twoVersions)
            flags |= 1;
        if (changeable)
            flags |= 2;
        // Stage 6 chunk 6.4c: its selected glyph page can be changed (the Primary slot's page; a WoW Secondary's Secondary page)
        if (CanChangeGlyphsOfSlot(slot))
            flags |= 4;

        data << uint8(slot);
        data << uint16(active.cls.id);
        data << uint8(flags);
        data << uint8(talentVersion);
        data << uint8(glyphVersion);
        data << uint8(GetTalentLevelForSlot(slot));
        data << uint32(allowance);
        data << uint32(spent);
        data << uint32(GetClassFreeTalentPoints(slot));
        data << uint32(otherSpent);
        data << uint32(otherFree);
        std::vector<MWHeldTalent> const& held = GetHeldTalents(slot);
        data << uint8(std::min<std::size_t>(held.size(), 255));     // heldCount (stage 6 chunk 6.4b)
        for (std::size_t i = 0; i < held.size() && i < 255; ++i)
        {
            data << uint32(held[i].talentId);
            data << uint8(held[i].effectiveRank);
            data << uint8(held[i].levelOfNextRank);
        }
        // Stage 6 chunk 6.4c (research 11a 6.4 and 7.2): the selected glyph page, one per spec the character has: the open sockets of the page (the
        // last socket pass) and its six glyphs, in effect or not (a glyph in a closed socket stays in it).  For the Primary slot it repeats the update
        // fields and SMSG_TALENTS_INFO, so a client has one way to read a page of either class
        uint8 const specCount = std::min<uint8>(GetSpecsCount(), MW_GLYPH_PAGE_SPECS);
        data << uint8(specCount);
        for (uint8 spec = 0; spec < specCount; ++spec)
        {
            data << uint8(GetGlyphPageOpenMask(slot));
            for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
                data << uint16(GetPageGlyph(slot, socket, int8(spec)));
        }
    }
}

void Player::SendClassBuilds(bool force)
{
    // CORE-QUEUE 8c: every talent, glyph, flip and level change that may move a build's numbers comes here, sent or not: the Progression summary
    // follows (before the early returns below, so a character with one WoW class is covered too)
    MarkProgressionSummaryDirty();
    if (!m_mwClassSet.loaded || !GetSession())
        return;
    // The login and the class switch send it themselves (force) after the class set
    if (!force && (!IsInWorld() || IsProfileSwapReloading() || GetSession()->PlayerLoading()))
        return;
    // A character with one WoW class (or none) gets no packet it did not get before; one that was told of two classes is told when one goes.
    // Stage 6 chunk 6.4b (research 11a 7.2): nor while nothing of it is held; a held Primary is told (the held list), and told again when the
    // hold ends
    if (!HasWowSecondaryForTalents() && !HasHeldTalents() && !m_mwClassBuildsSent)
        return;

    WorldPacket data(SMSG_MW_CLASS_BUILDS, 3 + 2 * 34);
    BuildClassBuildsPacket(data);
    std::vector<uint8> bytes(data.contents(), data.contents() + data.size());
    if (!force && m_mwClassBuildsSent && bytes == m_mwLastClassBuildsPacket)
        return;
    SendDirectMessage(&data);
    m_mwLastClassBuildsPacket = bytes;
    m_mwClassBuildsSent = true;

    std::string hex;
    for (uint8 byte : bytes)
        hex += Acore::StringFormat("{:02X}", uint32(byte));
    LOG_INFO("server.mwclass", "Player::SendClassBuilds: player {} ({}) sent SMSG_MW_CLASS_BUILDS, {} bytes: {}", GetName(), GetGUID().GetCounter(), uint32(bytes.size()), hex);
}

// Research 11a section 1.5 (the owner's answers of 2026-12-02: a flip leaves the power and the pet alone).  In the class switch engine's order:
// the checks; everything queued for the character written (the row lock, waited for); the character's talents, spells and pick rows saved in
// one transaction (waited for: the move copies the live table's rows, so an unsaved talent would be lost); the parked rows read (rows already
// under the key to park into refuse the flip, nothing changed); then ONE transaction that parks the class's live rows under the old key (plain
// inserts and per-row deletes), puts the other key's rows live and deletes them from the parked table, and writes the toggle, waited for.  If it
// does not commit nothing in memory has changed.  Memory after: the outgoing entries' effects off and the entries dropped without a save mark
// (their rows have moved), the incoming rows added as unchanged entries with their effects on, both counters recounted, the cleanups a spec
// change makes for talents that went (auras they triggered, Titan's Grip, dual wield, the off hand, single-target auras on others, shapeshift
// passives), then the free points, SMSG_TALENTS_INFO and the builds message.  Stage 6 chunk 6.4b: the pass in InitTalentForLevel holds the
// incoming build by its pick order and makes the ability spells of the class's tabs follow it (research 11a 3.3); a character may begin a flip
// only MW_CLASS_BUILD_FLIP_MIN_MS after its last one (D164)
bool Player::SetClassBuildVersion(uint8 slot, uint8 kind, uint8 version, std::string& reason)
{
    uint32 const startMS = getMSTime();
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();

    // Stage 6 chunk 6.4c: the glyph toggle is its own flip (research 11a 6.1), which moves no row
    if (kind == MW_CLASS_BUILD_KIND_GLYPHS)
    {
        if (slot != MW_CLASS_SLOT_SECONDARY)
        {
            reason = "Only a World of Warcraft class in your Secondary slot has two glyph pages.";
            return false;
        }
        return _SetGlyphVersion(version, reason);
    }
    if (!m_mwClassSet.loaded)
    {
        reason = "Your talents cannot be changed right now.";
        return false;
    }
    if (kind != MW_CLASS_BUILD_KIND_TALENTS || version > MW_BUILD_VERSION_SECONDARY)
    {
        reason = "That is not a talent version.";
        return false;
    }
    if (slot != MW_CLASS_SLOT_SECONDARY || !HasWowSecondaryForTalents())
    {
        reason = "Only a World of Warcraft class in your Secondary slot has two talent versions.";
        return false;
    }
    std::string const className = sMWClassMgr->GetClassName(GetSecondaryClass().cls);
    char const* versionName = version == MW_BUILD_VERSION_PRIMARY ? "Primary" : "Secondary";
    if (GetSecondaryTalentVersion() == version)
    {
        reason = Acore::StringFormat("Your {} is already on its {} version.", className, versionName);
        return false;
    }
    // The limits of a spec change (Spell::CheckCast for SPELL_EFFECT_TALENT_SPEC_SELECT), and no class switch on its way
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLogout() || IsProfileSwapReloading() || _profileSwapSaveBlocked)
        reason = "Your talents cannot be changed right now.";
    else if (!IsAlive())
        reason = "You cannot change your talent version while dead.";
    else if (IsInCombat())
        reason = "You cannot change your talent version in combat.";
    else if (IsNonMeleeSpellCast(false))
        reason = "You cannot change your talent version while casting.";
    else if (Battleground const* bg = GetBattleground(); bg && bg->GetStatus() == STATUS_IN_PROGRESS)
        reason = "You cannot change your talent version in a battleground or arena that has started.";
    else if (m_mwClassSwitch.pending)
        reason = "You cannot change your talent version while your class is being changed.";
    // Stage 6 chunk 6.4b (D164): a flip waits for three transactions on this thread, so a character may begin one only MW_CLASS_BUILD_FLIP_MIN_MS
    // after the last one began its database work (whether that committed or not).  Kept in memory only: a relog clears it.  The GM command calls
    // this function, so it has the same limit
    else if (m_mwBuildFlipped && getMSTimeDiff(m_mwLastBuildFlipMS, getMSTime()) < MW_CLASS_BUILD_FLIP_MIN_MS)
        reason = "You cannot change your talent version again so soon.";
    if (!reason.empty())
        return false;

    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    MWBuildKey const oldKey = GetLiveTalentBuildKey(MW_CLASS_SLOT_SECONDARY);
    MWBuildKey const newKey = GetOtherTalentBuildKey(MW_CLASS_SLOT_SECONDARY);
    uint32 const classBit = 1u << (secondary.cls.id - 1);
    auto isClassTalent = [classBit](uint32 spellId)
    {
        TalentSpellPos const* talentPos = GetTalentSpellPos(spellId);
        TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
        TalentTabEntry const* talentTab = talentInfo ? sTalentTabStore.LookupEntry(talentInfo->TalentTab) : nullptr;
        return talentTab && (talentTab->ClassMask & classBit) != 0;
    };
    auto appendRowLock = [lowGuid](CharacterDatabaseTransaction trans)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    };

    // The database work begins: the flip's minimum time counts from here
    m_mwLastBuildFlipMS = getMSTime();
    m_mwBuildFlipped = true;

    // Everything queued for the character is written first, then the rows the move copies are saved
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        appendRowLock(flushTrans);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    {
        CharacterDatabaseTransaction saveTrans = CharacterDatabase.BeginTransaction();
        appendRowLock(saveTrans);
        _SaveTalents(saveTrans);
        _SaveSpells(saveTrans);
        if (!CharacterDatabase.AsyncCommitTransaction(saveTrans).m_future.get())
        {
            LOG_ERROR("entities.player", "Player::SetClassBuildVersion: player {} ({}): the save before the flip of {} to its {} version did not commit; nothing was flipped", GetName(), lowGuid,
                className, versionName);
            reason = "Your talents could not be changed right now.";
            return false;
        }
    }

    // The parked rows as the database holds them: none may be under the key the live rows are about to be parked into
    std::vector<MWParkedTalentRow> parkedRows;
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_TALENTS_PARKED);
        stmt->SetData(0, lowGuid);
        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            do
            {
                Field* fields = result->Fetch();
                MWParkedTalentRow row;
                row.build = MWBuildKey(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint32>());
                row.spell = fields[4].Get<uint32>();
                row.specMask = fields[5].Get<uint8>();
                parkedRows.push_back(row);
            } while (result->NextRow());
        }
    }
    uint32 misplaced = 0;
    std::vector<MWParkedTalentRow> incoming;
    for (MWParkedTalentRow const& row : parkedRows)
    {
        if (row.build == oldKey)
            ++misplaced;
        else if (row.build == newKey)
            incoming.push_back(row);
    }
    if (misplaced != 0)
    {
        LOG_ERROR("entities.player", "Player::SetClassBuildVersion: player {} ({}) has {} talent rows parked under {}, the key its live {} build is to be parked into; the flip to the {} version "
            "was refused and nothing changed", GetName(), lowGuid, misplaced, oldKey.ToString(), className, versionName);
        reason = "Your talents cannot be changed: some of your stored talents need a game master's attention (they are safe and have been logged).";
        return false;
    }

    // The move and the toggle, in one transaction
    std::vector<MWParkedTalentRow> outgoing;
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        appendRowLock(trans);
        for (PlayerTalentMap::const_iterator itr = m_talents.begin(); itr != m_talents.end(); ++itr)
        {
            if (itr->second->State == PLAYERSPELL_REMOVED || itr->second->State == PLAYERSPELL_TEMPORARY || !isClassTalent(itr->first))
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_BUILD_TALENT_FROM_LIVE);
            stmt->SetData(0, oldKey.world);
            stmt->SetData(1, oldKey.key);
            stmt->SetData(2, oldKey.underWorld);
            stmt->SetData(3, oldKey.underKey);
            stmt->SetData(4, lowGuid);
            stmt->SetData(5, itr->first);
            trans->Append(stmt);
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_TALENT);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, itr->first);
            trans->Append(stmt);
            MWParkedTalentRow row;
            row.build = oldKey;
            row.spell = itr->first;
            row.specMask = itr->second->specMask;
            outgoing.push_back(row);
        }
        for (CharacterDatabaseStatements statement : { CHAR_INS_MW_LIVE_TALENTS_FROM_BUILD, CHAR_DEL_MW_CLASS_TALENTS_OF_BUILD })
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, newKey.world);
            stmt->SetData(2, newKey.key);
            stmt->SetData(3, newKey.underWorld);
            stmt->SetData(4, newKey.underKey);
            trans->Append(stmt);
        }
        // Last: the toggle (a pair from before 6.4a gets its row now)
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CLASS_BUILD_TALENT_VERSION);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, secondary.cls.world);
        stmt->SetData(2, secondary.key);
        stmt->SetData(3, primary.cls.world);
        stmt->SetData(4, primary.key);
        stmt->SetData(5, version);
        trans->Append(stmt);
        if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
        {
            LOG_ERROR("entities.player", "Player::SetClassBuildVersion: player {} ({}): the flip of {} from {} to {} did not commit; nothing changed", GetName(), lowGuid, className,
                oldKey.ToString(), newKey.ToString());
            reason = "Your talents could not be changed right now.";
            return false;
        }
    }
    uint32 const committedMS = getMSTime();

    // Memory takes what the transaction wrote.  The outgoing build: effects off, entries dropped (their rows are parked now)
    uint8 const activeSpecMask = GetActiveSpecMask();
    std::unordered_set<uint32> removedSpecAuras;
    for (PlayerTalentMap::iterator itr = m_talents.begin(); itr != m_talents.end();)
    {
        if (itr->second->State == PLAYERSPELL_TEMPORARY || !isClassTalent(itr->first))
        {
            ++itr;
            continue;
        }
        if (itr->second->State != PLAYERSPELL_REMOVED && (itr->second->specMask & activeSpecMask) != 0)
        {
            _removeTalentAurasAndSpells(itr->first);
            if (!itr->second->inSpellBook)
                SendLearnPacket(itr->first, false);
            removedSpecAuras.insert(itr->first);
            // Stage 6 chunk 6.4b: a held talent's lower rank in effect goes too
            uint32 const effectSpell = itr->second->effectSpell;
            if (effectSpell != 0 && effectSpell != itr->first)
            {
                _removeTalentAurasAndSpells(effectSpell);
                if (!itr->second->inSpellBook)
                    SendLearnPacket(effectSpell, false);
                removedSpecAuras.insert(effectSpell);
            }
        }
        delete itr->second;
        itr = m_talents.erase(itr);
    }
    // The incoming build: unchanged entries (their rows are live now), effects on for the active spec
    for (MWParkedTalentRow const& row : incoming)
    {
        if (!addTalent(row.spell, row.specMask, 0, true))
        {
            LOG_ERROR("entities.player", "Player::SetClassBuildVersion: player {} ({}): talent spell {} of {} could not be added (it stays in character_talent)", GetName(), lowGuid, row.spell,
                newKey.ToString());
            continue;
        }
        if ((row.specMask & activeSpecMask) != 0)
        {
            PlayerTalentMap::const_iterator added = m_talents.find(row.spell);
            if (added != m_talents.end() && !added->second->inSpellBook)
                SendLearnPacket(row.spell, true);
            removedSpecAuras.erase(row.spell);
        }
    }
    // Both counters from the map (the stock count of ActivateSpec)
    m_usedTalentCount = 0;
    m_mwSecondaryUsedTalentCount = 0;
    for (PlayerTalentMap::const_iterator itr = m_talents.begin(); itr != m_talents.end(); ++itr)
    {
        if (itr->second->State == PLAYERSPELL_REMOVED || (itr->second->specMask & activeSpecMask) == 0)
            continue;
        TalentSpellPos const* talentPos = GetTalentSpellPos(itr->first);
        uint8 const talentSlot = GetTalentSpellClassSlot(itr->first);
        if (talentPos && talentSlot == MW_CLASS_SLOT_PRIMARY)
            m_usedTalentCount += talentPos->rank + 1;
        else if (talentPos && talentSlot == MW_CLASS_SLOT_SECONDARY)
            m_mwSecondaryUsedTalentCount += talentPos->rank + 1;
    }
    // The copy of the parked rows and the toggle follow the database
    m_mwParkedTalents = parkedRows;
    m_mwParkedTalents.erase(std::remove_if(m_mwParkedTalents.begin(), m_mwParkedTalents.end(), [&newKey](MWParkedTalentRow const& row) { return row.build == newKey; }),
        m_mwParkedTalents.end());
    m_mwParkedTalents.insert(m_mwParkedTalents.end(), outgoing.begin(), outgoing.end());
    bool toggleKnown = false;
    for (MWClassBuildRow& row : m_mwClassBuilds)
    {
        if (row.world == secondary.cls.world && row.key == secondary.key && row.underWorld == primary.cls.world && row.underKey == primary.key)
        {
            row.talentVersion = version;
            toggleKnown = true;
        }
    }
    if (!toggleKnown)
    {
        MWClassBuildRow row;
        row.world = secondary.cls.world;
        row.key = secondary.key;
        row.underWorld = primary.cls.world;
        row.underKey = primary.key;
        row.talentVersion = version;
        m_mwClassBuilds.push_back(row);
    }

    // The cleanups a spec change makes (Player::ActivateSpec) for the talents that went: auras they triggered, Titan's Grip, dual wield, the off
    // hand, this character's single-target auras on others, shapeshift passives.  The pet, the totems and the power are left alone.  Stage 6
    // chunk 6.4b: one helper with the pass, which judges by what is in effect (HasTalentInEffect)
    _CleanupAfterTalentEffectsRemoved(removedSpecAuras);

    // The newly live build's pick order (a build made before chunk 6.4a gets its made-up order), then the free points, the pass (stage 6 chunk
    // 6.4b: the incoming build held by its pick order, the ability spells of the class's tabs made to follow it, research 11a 3.3),
    // SMSG_TALENTS_INFO and the builds message
    _ReconcileTalentPicks();
    InitTalentForLevel();

    LOG_INFO("server.mwclass", "Player::SetClassBuildVersion: player {} ({}) flipped {} to its {} version: {} -> {}, {} rows parked, {} rows live, in {} ms ({} ms of it in the database)",
        GetName(), lowGuid, className, versionName, oldKey.ToString(), newKey.ToString(), uint32(outgoing.size()), uint32(incoming.size()), getMSTimeDiff(startMS, getMSTime()),
        getMSTimeDiff(startMS, committedMS));
    ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("Your {} now uses its {} talent version.", className, versionName));
    return true;
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.4b: held talents (MWDevNotes research 11a sections 3, 4.3 and 7.2; DESIGN.md section 9, D119 to D121,
// D164).
//
// A build over its allowance is HELD by its pick order: it stays in m_talents, character_talent and its pick rows exactly as it is, and only the
// first allowance-many points of its pick order (the active spec's) are in effect.  What is in effect is one value per talent entry worked out in
// memory, PlayerTalent::effectSpell (the entry's own rank spell, a lower rank's, or 0), applied with the stock calls a rank change and a spec change
// use.  The pass (UpdateHeldTalents) runs wherever InitTalentForLevel runs (login and the class switch's reload, every level change, a spec
// change, a quest's talent reward, .character level, .reset level|stats, mod-everquest's level loss and mentorship), after a flip, a learn and a
// reset, and when a WoW Secondary's own level or the Primary's talent hold level changes.  The Primary of an account allowed to keep more talents
// than allowed is never held (D121); a WoW Secondary always can be.  Nothing is reset, saved or parked by it: the only rows it can change are
// character_spell's spec masks of the ability spells it makes follow what is in effect (research 11a 3.3; through learnSpell and removeSpell, the
// rows stay with mask 0 meanwhile).  The pet is left alone (the owner, 2026-12-02: a pet stays out while the class responsible for it is present
// before and after; a hold changes no class): a held talent's pet auras go with it (_removeTalentAurasAndSpells), as the stock code removes them.
// HasTalent keeps meaning "in the build"; code that wants the effect asks HasTalentInEffect or reads effectSpell.
//
// Threads: the player's own state, on the thread that owns the player (its map thread, or the world thread for a GM command, the client's
// CMSG_MW_CLASS_BUILD_SET and a load).  Startup stores only otherwise.  Nothing is shared between players
// =====================================================================================================================================================

std::vector<MWHeldTalent> const& Player::GetHeldTalents(uint8 slot) const
{
    static std::vector<MWHeldTalent> const none;
    return slot == MW_CLASS_SLOT_PRIMARY || slot == MW_CLASS_SLOT_SECONDARY ? m_mwHeldTalents[slot] : none;
}

bool Player::HasHeldTalents() const
{
    return !m_mwHeldTalents[MW_CLASS_SLOT_PRIMARY].empty() || !m_mwHeldTalents[MW_CLASS_SLOT_SECONDARY].empty();
}

// Research 11a 7.2: the level that counts for the slot (4.1) at which the point at this place (1-based) of the live build's pick order comes into
// effect.  The level part of the allowance grows as CalculateTalentsPoints works it out ((level - 9) times the talent rate, truncated, so a rate
// that is not a whole number is answered exactly, research 11a section 12 item 8); what else the allowance holds now (quest, bonus and module
// points of the Primary) is taken to stay.  0 when no level up to the strong maximum brings it (the Death Knight's start-zone rule, a rate of 0)
uint8 Player::_GetLevelForTalentPoint(uint8 slot, uint32 place) const
{
    float const rate = sWorld->getRate(RATE_TALENT);
    uint8 const level = GetTalentLevelForSlot(slot);
    uint32 const allowance = CalculateTalentsPoints(slot);
    if (place <= allowance)
        return level;
    if (rate <= 0.0f)
        return 0;
    uint32 const levelPointsNow = uint32((level < 10 ? 0u : uint32(level) - 9u) * rate);
    for (uint32 next = std::max<uint32>(level, 9) + 1; next <= STRONG_MAX_LEVEL; ++next)
    {
        uint32 const levelPoints = uint32((next - 9) * rate);
        if (allowance + levelPoints >= place + levelPointsNow)
            return uint8(next);
    }
    return 0;
}

// Research 11a 3.1 step 4: the cleanups Player::ActivateSpec makes once talent effects or spells went (the 6.4a flip makes them too): auras that a
// removed spell triggered, Titan's Grip and dual wield by what is in effect, the off hand (to the bags, or the mail), this character's
// single-target auras on others whose spell is no longer in effect, and the shapeshift passives worked out again.  Not the pet, not the totems,
// not the power (the owner's rules for a flip, and a hold changes no class)
void Player::_CleanupAfterTalentEffectsRemoved(std::unordered_set<uint32> const& removed)
{
    if (!removed.empty())
    {
        for (AuraMap::iterator iter = m_ownedAuras.begin(); iter != m_ownedAuras.end();)
        {
            Aura* aura = iter->second;
            if (SpellInfo const* triggeredByAuraSpellInfo = aura->GetTriggeredByAuraSpellInfo())
            {
                if (removed.find(triggeredByAuraSpellInfo->Id) != removed.end())
                {
                    RemoveOwnedAura(iter);
                    continue;
                }
            }
            ++iter;
        }
    }
    if (m_canTitanGrip && !HasTalentInEffect(46917, GetActiveSpec()))
        SetCanTitanGrip(false);
    if (!HasSpell(674) && CanDualWield())
        SetCanDualWield(false);
    AutoUnequipOffhandIfNeed();
    AuraList& singleCastAuras = GetSingleCastAuras();
    for (AuraList::iterator iter = singleCastAuras.begin(); iter != singleCastAuras.end();)
    {
        Aura* aura = *iter;
        if (!HasActiveSpell(aura->GetId()) && !HasTalentInEffect(aura->GetId(), GetActiveSpec()) && !aura->GetCastItemGUID())
        {
            aura->Remove();
            iter = singleCastAuras.begin();
        }
        else
            ++iter;
    }
    if (!removed.empty())
    {
        Unit::AuraEffectList const& shapeshiftAuras = GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT);
        for (AuraEffect* aurEff : shapeshiftAuras)
        {
            aurEff->HandleShapeshiftBoosts(this, false);
            aurEff->HandleShapeshiftBoosts(this, true);
        }
    }
}

// Research 11a 3.3: an ability talent's spell (and the ranked "additional" spell a talent teaches) is a row of character_spell whose spec bits are
// the only thing that says "in this spec", shared by both builds of its class.  For every talent of the slot's class's tabs in Talent.dbc (not
// only those in the build): wanted = its rank in effect (the active spec) reaches the rank that gives the spell; wanted and not in the active spec:
// learnSpell (the trainer ranks the character owns come back with it); not wanted and in the active spec: removeSpell with the active spec's mask,
// not "only temporary", as the stock reset does (the rows stay, mask 0).  The test of an ability talent is addTalent's (addToSpellBook, not
// passive, teaches no spell).  With every ability in step with its talent (any character the stock code made) it changes nothing
bool Player::_ReconcileTalentAbilitySpells(uint8 slot, bool sendPackets, std::unordered_set<uint32>& removed)
{
    uint8 const activeSpecMask = GetActiveSpecMask();
    std::string learnedText;
    std::string removedText;
    auto follow = [&](uint32 spellId, bool wanted, uint32 talentId)
    {
        bool const inSpec = HasSpell(spellId);
        if (wanted && !inSpec)
        {
            learnSpell(spellId);
            learnedText += Acore::StringFormat(" {} (talent {})", spellId, talentId);
        }
        else if (!wanted && inSpec)
        {
            removeSpell(spellId, activeSpecMask, false, sendPackets);
            removed.insert(spellId);
            removedText += Acore::StringFormat(" {} (talent {})", spellId, talentId);
        }
    };

    for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
    {
        TalentEntry const* talentInfo = sTalentStore.LookupEntry(i);
        if (!talentInfo || GetTalentClassSlot(talentInfo->TalentTab) != slot)
            continue;

        // Its rank in effect in the active spec (0: not in the build, wholly held, or not in this spec)
        uint32 effectiveRank = 0;
        for (uint8 rank = 0; rank < MAX_TALENT_RANK; ++rank)
        {
            if (!talentInfo->RankID[rank])
                continue;
            PlayerTalentMap::const_iterator itr = m_talents.find(talentInfo->RankID[rank]);
            if (itr == m_talents.end() || itr->second->State == PLAYERSPELL_REMOVED || (itr->second->specMask & activeSpecMask) == 0 || !itr->second->effectSpell)
                continue;
            if (TalentSpellPos const* effectPos = GetTalentSpellPos(itr->second->effectSpell))
                effectiveRank = std::max<uint32>(effectiveRank, effectPos->rank + 1);
        }

        for (uint8 rank = 0; rank < MAX_TALENT_RANK; ++rank)
        {
            uint32 const rankSpell = talentInfo->RankID[rank];
            SpellInfo const* spellInfo = rankSpell ? sSpellMgr->GetSpellInfo(rankSpell) : nullptr;
            if (!spellInfo)
                continue;
            bool const wanted = effectiveRank >= uint32(rank) + 1;
            if (talentInfo->addToSpellBook && !spellInfo->HasAttribute(SPELL_ATTR0_PASSIVE) && !spellInfo->HasEffect(SPELL_EFFECT_LEARN_SPELL))
                follow(rankSpell, wanted, talentInfo->TalentID);
            for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
                if (spellInfo->Effects[effect].Effect == SPELL_EFFECT_LEARN_SPELL && sSpellMgr->IsAdditionalTalentSpell(spellInfo->Effects[effect].TriggerSpell))
                    follow(spellInfo->Effects[effect].TriggerSpell, wanted, talentInfo->TalentID);
        }
    }

    if (learnedText.empty() && removedText.empty())
        return false;
    LOG_INFO("server.mwclass", "Player::UpdateHeldTalents: player {} ({}) {} ability spells made to follow the talents in effect in spec {}: into the spec:{}; out of the spec (rows kept):{}",
        GetName(), GetGUID().GetCounter(), slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Secondary", uint32(GetActiveSpec()), learnedText.empty() ? std::string(" none") : learnedText,
        removedText.empty() ? std::string(" none") : removedText);
    return true;
}

bool Player::UpdateHeldTalents()
{
    if (!m_mwClassSet.loaded)
        return false;
    // A game identity form (a Ragnarok or City of Heroes form) sets the character's level to the form's, which no allowance of the character's
    // classes counts by, and hides the character's talents: nothing is held or brought back while it is on.  Its module runs InitTalentForLevel
    // once the character's own level is back
    if (GetFormPowerMask() != 0)
    {
        LOG_DEBUG("server.mwclass", "Player::UpdateHeldTalents: player {} ({}) is in a game identity form (power mask 0x{:X}); the pass waits for its end", GetName(),
            GetGUID().GetCounter(), GetFormPowerMask());
        return false;
    }

    WorldSession* session = GetSession();
    // While the character is loaded (login, or the class switch's reload) nothing is sent: the client gets the whole spellbook after
    bool const sendPackets = IsInWorld() && session && !session->PlayerLoading();
    uint8 const activeSpec = GetActiveSpec();
    uint8 const activeSpecMask = GetActiveSpecMask();
    std::unordered_set<uint32> removed;
    bool changed = false;
    std::string heldText;
    bool heldChanged = false;

    for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
    {
        std::vector<MWHeldTalent> held;
        MWBuildKey const build = GetLiveTalentBuildKey(slot);
        uint32 allowance = 0;
        uint32 spent = 0;
        bool limited = false;
        if (build.world != MW_CLASS_WORLD_NONE)
        {
            allowance = CalculateTalentsPoints(slot);
            spent = GetUsedTalentPoints(slot);
            // D121: the permission to keep more talents than allowed is honoured for the Primary only
            bool const mayKeepMore = slot == MW_CLASS_SLOT_PRIMARY && session && session->HasPermission(rbac::RBAC_PERM_SKIP_CHECK_MORE_TALENTS_THAN_ALLOWED);
            limited = spent > allowance && !mayKeepMore;

            // Step 1: the effective rank of each talent is the number of its points among the first allowance-many of the pick order
            std::map<uint32, uint32> effectiveRanks;
            std::map<uint32, uint32> nextPlaces;
            if (limited)
            {
                // The order matches the build (the load, a learn, a flip and a reset keep it so; this is the fence, normally changing nothing)
                _ReconcileTalentPicks();
                for (MWPickList const& list : m_mwPicks)
                {
                    if (list.build != build || list.spec != activeSpec)
                        continue;
                    uint32 place = 0;
                    for (MWPickRow const& row : list.rows)
                    {
                        if (row.kind != MW_PICK_KIND_WOW_TALENT)
                            continue;
                        ++place;
                        if (place <= allowance)
                            ++effectiveRanks[row.entry];
                        else if (nextPlaces.find(row.entry) == nextPlaces.end())
                            nextPlaces[row.entry] = place;
                    }
                }
            }

            // Step 2: each entry of the class whose rank in effect is not the one it should be: the old one out, the new one in, with the
            // packets a spec change sends for a talent that is not in the spellbook
            for (PlayerTalentMap::iterator itr = m_talents.begin(); itr != m_talents.end(); ++itr)
            {
                PlayerTalent* talent = itr->second;
                if (talent->State == PLAYERSPELL_REMOVED || GetTalentSpellClassSlot(itr->first) != slot)
                    continue;
                TalentSpellPos const* talentPos = GetTalentSpellPos(itr->first);
                TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
                if (!talentInfo)
                    continue;

                uint32 wanted = 0;
                if ((talent->specMask & activeSpecMask) != 0)
                {
                    uint32 const realRank = talentPos->rank + 1;
                    uint32 effectiveRank = realRank;
                    if (limited)
                    {
                        std::map<uint32, uint32>::const_iterator rankItr = effectiveRanks.find(talentInfo->TalentID);
                        effectiveRank = std::min<uint32>(realRank, rankItr != effectiveRanks.end() ? rankItr->second : 0);
                    }
                    if (effectiveRank < realRank)
                    {
                        MWHeldTalent heldTalent;
                        heldTalent.talentId = talentInfo->TalentID;
                        heldTalent.realRank = uint8(realRank);
                        heldTalent.effectiveRank = uint8(effectiveRank);
                        std::map<uint32, uint32>::const_iterator placeItr = nextPlaces.find(talentInfo->TalentID);
                        heldTalent.levelOfNextRank = placeItr != nextPlaces.end() ? _GetLevelForTalentPoint(slot, placeItr->second) : 0;
                        held.push_back(heldTalent);
                    }
                    wanted = effectiveRank ? talentInfo->RankID[effectiveRank - 1] : 0;
                }
                if (talent->effectSpell == wanted)
                    continue;

                uint32 const oldSpell = talent->effectSpell;
                if (oldSpell)
                {
                    _removeTalentAurasAndSpells(oldSpell, sendPackets);
                    if (!talent->inSpellBook && sendPackets)
                        SendLearnPacket(oldSpell, false);
                    removed.insert(oldSpell);
                }
                if (wanted)
                {
                    _addTalentAurasAndSpells(wanted);
                    if (!talent->inSpellBook && sendPackets)
                        SendLearnPacket(wanted, true);
                    removed.erase(wanted);
                }
                talent->effectSpell = wanted;
                changed = true;
            }

            // Step 3: the ability spells of the class's tabs follow what is in effect
            if (_ReconcileTalentAbilitySpells(slot, sendPackets, removed))
                changed = true;
        }

        std::sort(held.begin(), held.end(), [](MWHeldTalent const& left, MWHeldTalent const& right) { return left.talentId < right.talentId; });
        std::vector<MWHeldTalent>& was = m_mwHeldTalents[slot];
        bool const same = was.size() == held.size() && std::equal(was.begin(), was.end(), held.begin(), [](MWHeldTalent const& left, MWHeldTalent const& right)
        {
            return left.talentId == right.talentId && left.realRank == right.realRank && left.effectiveRank == right.effectiveRank && left.levelOfNextRank == right.levelOfNextRank;
        });
        if (!same)
        {
            heldChanged = true;
            std::string list;
            for (MWHeldTalent const& heldTalent : held)
                list += Acore::StringFormat(" {} rank {} of {} (next at {})", heldTalent.talentId, uint32(heldTalent.effectiveRank), uint32(heldTalent.realRank),
                    uint32(heldTalent.levelOfNextRank));
            heldText += Acore::StringFormat("; {} {}: allowance {}, spent {}, level {}: held{}", slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Secondary",
                build.world == MW_CLASS_WORLD_NONE ? std::string("none") : build.ToString(), allowance, spent, uint32(GetTalentLevelForSlot(slot)),
                list.empty() ? std::string(" nothing") : list);
        }
        was = held;
    }

    // Step 4: the cleanups a spec change makes, when something went
    if (!removed.empty())
        _CleanupAfterTalentEffectsRemoved(removed);

    // Research 11a 4.3 and TODO T97 (g): one line, only when what is held changed
    if (heldChanged)
        LOG_INFO("server.mwclass", "Player::UpdateHeldTalents: player {} ({}) spec {}{}", GetName(), GetGUID().GetCounter(), uint32(activeSpec), heldText);
    return changed || heldChanged;
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.4c: glyph pages (MWDevNotes research 11a sections 6, 7.2 and 7.3; DESIGN.md section 9, D113, D126 to
// D128).
//
// The Primary slot's page stays the stock one: character_glyphs, m_Glyphs, the six glyph fields and PLAYER_GLYPHS_ENABLED (a Primary change parks
// and restores it whole under the class's own key, as chunk 4.2 built).  A WoW class in the Secondary slot has two pages beside the Primary P, both
// at rest in mw_character_class_glyphs and used in place: its own page under (255, 0), which is never written from here, and its Secondary page
// under P, written to its key in the character's save when it changed.  No glyph row moves at a glyph flip or a Secondary change (research 11a 6.1).
//
// In effect at any moment: the glyphs of the Primary slot's page and of the Secondary slot's SELECTED page, active spec, in a socket the page's level
// opens (15, 15, 50, 30, 70, 80 for sockets 0 to 5), of a type the socket takes.  The Primary slot's page opens by the Primary's talent level (the
// character's level, or the talent hold level after a death, W1); either page of the Secondary by the lower of its own level and that.  A glyph in a
// socket its page's level does not open stays where it is and has no effect (D127), which is new for the Primary's page too (stock kept such a glyph
// working).  m_mwGlyphsInEffect is what has been put in effect; every path that changes a page, a level, the spec or the toggle puts the difference
// in or out of effect with the stock calls (the aura cast with the stock flags, a stance-bound glyph's aura being the stance's to cast; the aura, the
// auras it triggered and the client's spell tooltip removed), and every reader of "the glyphs in effect" walks it (ForEachGlyphInEffect).
//
// Threads: the player's own state, on the thread that owns the player: its map thread (a glyph cast, a level change, a spec change, the class switch
// engine and its reload) or the world thread while no map updates (a load, a GM command, CMSG_REMOVE_GLYPH and CMSG_MW_CLASS_BUILD_SET, which are
// world session packets).  The flip's waits on the database block that thread, as the talent flip's do.  Startup stores only otherwise; nothing is
// shared between players
// =====================================================================================================================================================

static_assert(MW_GLYPH_PAGE_SOCKETS == MAX_GLYPH_SLOT_INDEX, "a glyph page has the stock six sockets");
static_assert(MW_GLYPH_PAGE_SPECS == MAX_TALENT_SPECS, "a glyph page has a row per stock talent spec");

bool Player::HasGlyphPage(uint8 slot) const
{
    // Before the class set is read (a login's first InitGlyphsForLevel, a character being created) the stock page is the only one
    if (!m_mwClassSet.loaded)
        return slot == MW_CLASS_SLOT_PRIMARY && !m_mwClassByteIsStandIn;
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return GetLiveTalentBuildKey(MW_CLASS_SLOT_PRIMARY).world != MW_CLASS_WORLD_NONE;
    if (slot == MW_CLASS_SLOT_SECONDARY)
        return HasWowSecondaryForTalents();
    return false;
}

uint8 Player::GetSecondaryGlyphVersion() const
{
    if (!HasWowSecondaryForTalents())
        return MW_BUILD_VERSION_PRIMARY;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    // A pair with no row is on its own page (a WoW Secondary held before chunk 6.4a), as its talents are on its own build
    MWClassBuildRow const* row = GetClassBuildRow(secondary.cls.world, secondary.key, primary.cls.world, primary.key);
    return row ? row->glyphVersion : uint8(MW_BUILD_VERSION_PRIMARY);
}

bool Player::CanChangeGlyphsOfSlot(uint8 slot, std::string* reason) const
{
    if (slot == MW_CLASS_SLOT_PRIMARY)
    {
        if (HasGlyphPage(MW_CLASS_SLOT_PRIMARY))
            return true;
        if (reason)
            *reason = "Your Primary class has no glyphs.";
        return false;
    }
    if (slot != MW_CLASS_SLOT_SECONDARY || !HasWowSecondaryForTalents())
    {
        if (reason)
            *reason = "Your Secondary class has no glyphs.";
        return false;
    }
    if (GetSecondaryGlyphVersion() == MW_BUILD_VERSION_PRIMARY)
    {
        // D123 for glyphs (research 11a 5.4 and 6.3): its Primary page cannot be changed in any way while the class is the Secondary
        if (reason)
        {
            std::string const className = sMWClassMgr->GetClassName(GetSecondaryClass().cls);
            *reason = Acore::StringFormat("This is your {}'s Primary glyph page. It cannot be changed while {} is your Secondary.", className, className);
        }
        return false;
    }
    return true;
}

uint8 Player::GetGlyphPageLevel(uint8 slot) const
{
    // The level that counts for the slot's talents (research 11a 4.1) is the one that counts for its glyph sockets (6.2)
    return HasGlyphPage(slot) ? GetTalentLevelForSlot(slot) : 0;
}

uint8 Player::GetGlyphSocketMaskForLevel(uint8 level)
{
    // 0x3F = 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x20 for 80 level (the stock InitGlyphsForLevel's numbers)
    uint8 mask = 0;
    if (level >= 15)
        mask |= (0x01 | 0x02);
    if (level >= 30)
        mask |= 0x08;
    if (level >= 50)
        mask |= 0x04;
    if (level >= 70)
        mask |= 0x10;
    if (level >= 80)
        mask |= 0x20;
    return mask;
}

uint8 Player::GetGlyphSocketLevel(uint8 socket)
{
    static uint8 const levels[MW_GLYPH_PAGE_SOCKETS] = { 15, 15, 50, 30, 70, 80 };
    return socket < MW_GLYPH_PAGE_SOCKETS ? levels[socket] : 0;
}

uint32 Player::GetPageGlyph(uint8 slot, uint8 socket, int8 spec) const
{
    uint8 const pageSpec = spec < 0 ? GetActiveSpec() : uint8(spec);
    if (socket >= MW_GLYPH_PAGE_SOCKETS || pageSpec >= MW_GLYPH_PAGE_SPECS)
        return 0;
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return m_Glyphs[pageSpec][socket];
    if (slot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents())
        return m_mwSecondaryGlyphPages[GetSecondaryGlyphVersion() == MW_BUILD_VERSION_SECONDARY ? 1 : 0].glyphs[pageSpec][socket];
    return 0;
}

// Login and the class switch's reload, after _LoadGlyphs and before _LoadGlyphAuras: the WoW Secondary's two pages beside the current Primary, kept
// from all of the character's rows (a login query cannot be given the keys another login query has yet to return; a character has few rows)
void Player::_LoadClassGlyphPages(PreparedQueryResult result)
{
    m_mwSecondaryGlyphPages[0] = MWGlyphPage();
    m_mwSecondaryGlyphPages[1] = MWGlyphPage();
    m_mwSecondaryGlyphPageDirty = false;
    if (!HasWowSecondaryForTalents())
        return;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    m_mwSecondaryGlyphPages[0].key = MWBuildKey(secondary.cls.world, secondary.key);
    m_mwSecondaryGlyphPages[1].key = MWBuildKey(secondary.cls.world, secondary.key, primary.cls.world, primary.key);
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        MWBuildKey const key(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint32>());
        uint8 const spec = fields[4].Get<uint8>();
        if (spec >= m_specsCount || spec >= MW_GLYPH_PAGE_SPECS)
            continue;
        for (MWGlyphPage& page : m_mwSecondaryGlyphPages)
            if (page.key == key)
                for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
                    page.glyphs[spec][socket] = fields[5 + socket].Get<uint16>();
    } while (result->NextRow());
}

// The class switch's reload, where it empties m_Glyphs: the pages and what is in effect are forgotten (the reload took every glyph aura off with the
// character's auras, and its transaction 1 wrote a changed Secondary page)
void Player::_ForgetClassGlyphPages()
{
    m_mwSecondaryGlyphPages[0] = MWGlyphPage();
    m_mwSecondaryGlyphPages[1] = MWGlyphPage();
    m_mwSecondaryGlyphPageDirty = false;
    for (uint8 slot = 0; slot < 2; ++slot)
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            m_mwGlyphsInEffect[slot][socket] = 0;
}

// In the character's save transaction (SaveToDB, beside _SaveGlyphs) and the glyph flip's, when it changed: the Secondary page's rows under the key it
// was read with, deleted and written again, one row per spec (none when the page is empty).  The own page is never written from the Secondary slot
// (research 11a risk 4).  Clears the mark (the flip sets it again when its transaction does not commit)
void Player::_SaveSecondaryGlyphPage(CharacterDatabaseTransaction trans)
{
    if (!m_mwSecondaryGlyphPageDirty)
        return;
    m_mwSecondaryGlyphPageDirty = false;
    MWGlyphPage const& page = m_mwSecondaryGlyphPages[1];
    if (page.key.IsOwn())
    {
        LOG_ERROR("entities.player", "Player::_SaveSecondaryGlyphPage: player {} ({}) had a changed Secondary glyph page under its own key {}; it was not written", GetName(),
            GetGUID().GetCounter(), page.key.ToString());
        return;
    }
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CLASS_GLYPHS_OF_BUILD);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, page.key.world);
    stmt->SetData(2, page.key.key);
    stmt->SetData(3, page.key.underWorld);
    stmt->SetData(4, page.key.underKey);
    trans->Append(stmt);
    bool any = false;
    for (uint8 spec = 0; spec < m_specsCount && spec < MW_GLYPH_PAGE_SPECS; ++spec)
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            any = any || page.glyphs[spec][socket] != 0;
    if (!any)
        return;
    for (uint8 spec = 0; spec < m_specsCount && spec < MW_GLYPH_PAGE_SPECS; ++spec)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_GLYPHS_OF_BUILD);
        uint8 index = 0;
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, page.key.world);
        stmt->SetData(index++, page.key.key);
        stmt->SetData(index++, page.key.underWorld);
        stmt->SetData(index++, page.key.underKey);
        stmt->SetData(index++, spec);
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            stmt->SetData(index++, uint16(page.glyphs[spec][socket]));
        trans->Append(stmt);
    }
}

void Player::_ComputeGlyphOpenMasks()
{
    for (uint8 slot = 0; slot < 2; ++slot)
        m_mwGlyphOpenMask[slot] = HasGlyphPage(slot) ? GetGlyphSocketMaskForLevel(GetGlyphPageLevel(slot)) : uint8(0);
}

// What should be in effect: each page slot's selected page, active spec, sockets open by the last worked-out masks, glyphs that exist and fit their
// socket's type (the socket types are the same for every page: the GlyphSlot fields InitGlyphsForLevel sets)
void Player::_GetWantedGlyphs(uint32 (&wanted)[2][MW_GLYPH_PAGE_SOCKETS]) const
{
    for (uint8 slot = 0; slot < 2; ++slot)
    {
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
        {
            wanted[slot][socket] = 0;
            if (!HasGlyphPage(slot) || (m_mwGlyphOpenMask[slot] & (1u << socket)) == 0)
                continue;
            uint32 const glyphId = GetPageGlyph(slot, socket);
            GlyphPropertiesEntry const* glyphEntry = glyphId ? sGlyphPropertiesStore.LookupEntry(glyphId) : nullptr;
            if (!glyphEntry)
                continue;
            GlyphSlotEntry const* glyphSlotEntry = sGlyphSlotStore.LookupEntry(GetGlyphSlot(socket));
            if (!glyphSlotEntry || glyphSlotEntry->TypeFlags != glyphEntry->TypeFlags)
                continue;
            wanted[slot][socket] = glyphId;
        }
    }
}

// A glyph that went out of effect (its socket's entry in m_mwGlyphsInEffect already cleared): its aura, the auras it triggered and, when asked, the
// client's spell tooltip, as stock EffectApplyGlyph and HandleRemoveGlyph take them off.  An aura that another glyph in effect also gives (a glyph
// aura some custom glyph items of several classes share) stays
void Player::_RemoveGlyphEffect(uint32 glyphId, bool sendPacket, std::unordered_set<uint32>* removedSpells)
{
    GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(glyphId);
    if (!glyphEntry)
        return;
    bool stillGiven = false;
    ForEachGlyphInEffect([&](uint8 /*slot*/, uint8 /*socket*/, uint32 otherGlyphId)
    {
        if (GlyphPropertiesEntry const* other = sGlyphPropertiesStore.LookupEntry(otherGlyphId))
            if (other->SpellId == glyphEntry->SpellId)
                stillGiven = true;
    });
    if (stillGiven)
        return;
    RemoveAurasDueToSpell(glyphEntry->SpellId);
    for (AuraMap::iterator iter = m_ownedAuras.begin(); iter != m_ownedAuras.end();)
    {
        Aura* aura = iter->second;
        if (SpellInfo const* triggeredByAuraSpellInfo = aura->GetTriggeredByAuraSpellInfo())
        {
            if (triggeredByAuraSpellInfo->Id == glyphEntry->SpellId)
            {
                RemoveOwnedAura(iter);
                continue;
            }
        }
        ++iter;
    }
    if (sendPacket)
        SendLearnPacket(glyphEntry->SpellId, false);
    if (removedSpells)
        removedSpells->insert(glyphEntry->SpellId);
}

// The difference between what is in effect and what should be: every glyph that went out first, then every glyph that came in (the stock cast, which
// a stance-bound glyph's aura passes only in its stance; at a load such an aura is left to the stance's code, as stock _LoadGlyphAuras left it)
bool Player::_ApplyGlyphsInEffect(uint32 const (&wanted)[2][MW_GLYPH_PAGE_SOCKETS], bool sendPackets, bool skipStanceGlyphs)
{
    bool changed = false;
    for (uint8 slot = 0; slot < 2; ++slot)
    {
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
        {
            uint32 const had = m_mwGlyphsInEffect[slot][socket];
            if (!had || had == wanted[slot][socket])
                continue;
            m_mwGlyphsInEffect[slot][socket] = 0;
            _RemoveGlyphEffect(had, sendPackets);
            changed = true;
        }
    }
    for (uint8 slot = 0; slot < 2; ++slot)
    {
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
        {
            uint32 const want = wanted[slot][socket];
            if (!want || m_mwGlyphsInEffect[slot][socket] == want)
                continue;
            m_mwGlyphsInEffect[slot][socket] = want;
            changed = true;
            GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(want);
            SpellInfo const* spellInfo = glyphEntry ? sSpellMgr->GetSpellInfo(glyphEntry->SpellId) : nullptr;
            if (!spellInfo)
                continue;
            if (sendPackets)
                SendLearnPacket(glyphEntry->SpellId, true);
            if (skipStanceGlyphs && spellInfo->Stances)
                continue;
            CastSpell(this, glyphEntry->SpellId, TriggerCastFlags(TRIGGERED_FULL_MASK & ~(TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_CASTER_AURASTATE)));
        }
    }
    return changed;
}

bool Player::UpdateGlyphSockets()
{
    // A game identity form sets the character's level to the form's, which no page counts by (as the talent pass, D166): nothing opens or closes
    // while it is on.  Its module runs InitTalentForLevel once the character's own level is back, which runs this
    if (GetFormPowerMask() != 0)
    {
        LOG_DEBUG("server.mwclass", "Player::UpdateGlyphSockets: player {} ({}) is in a game identity form (power mask 0x{:X}); the socket pass waits for its end", GetName(),
            GetGUID().GetCounter(), GetFormPowerMask());
        return false;
    }

    uint8 const oldMasks[2] = { m_mwGlyphOpenMask[0], m_mwGlyphOpenMask[1] };
    _ComputeGlyphOpenMasks();
    SetUInt32Value(PLAYER_GLYPHS_ENABLED, m_mwGlyphOpenMask[MW_CLASS_SLOT_PRIMARY]);

    uint32 wanted[2][MW_GLYPH_PAGE_SOCKETS];
    _GetWantedGlyphs(wanted);
    uint32 before[2][MW_GLYPH_PAGE_SOCKETS];
    for (uint8 slot = 0; slot < 2; ++slot)
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            before[slot][socket] = m_mwGlyphsInEffect[slot][socket];
    WorldSession* session = GetSession();
    bool const sendPackets = IsInWorld() && session && !session->PlayerLoading();
    bool const changed = _ApplyGlyphsInEffect(wanted, sendPackets);

    // One line when a page with glyphs had a socket open or close, or something went in or out of effect
    bool pageHasGlyphs = false;
    for (uint8 slot = 0; slot < 2; ++slot)
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            pageHasGlyphs = pageHasGlyphs || GetPageGlyph(slot, socket) != 0;
    bool const masksChanged = oldMasks[0] != m_mwGlyphOpenMask[0] || oldMasks[1] != m_mwGlyphOpenMask[1];
    if (changed || (pageHasGlyphs && masksChanged))
    {
        std::string text;
        for (uint8 slot = 0; slot < 2; ++slot)
        {
            if (!HasGlyphPage(slot))
                continue;
            text += Acore::StringFormat("; {} page level {} open 0x{:02X} (was 0x{:02X}):", slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Secondary", uint32(GetGlyphPageLevel(slot)),
                uint32(m_mwGlyphOpenMask[slot]), uint32(oldMasks[slot]));
            for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
                if (uint32 glyphId = GetPageGlyph(slot, socket))
                    text += Acore::StringFormat(" socket {} glyph {} {}{}", uint32(socket), glyphId, m_mwGlyphsInEffect[slot][socket] ? "in effect" : "NOT in effect",
                        before[slot][socket] != m_mwGlyphsInEffect[slot][socket] ? " (changed)" : "");
        }
        LOG_INFO("server.mwclass", "Player::UpdateGlyphSockets: player {} ({}) spec {}{}", GetName(), GetGUID().GetCounter(), uint32(GetActiveSpec()), text);
    }
    if (changed || masksChanged)
        SendClassBuilds();
    return changed;
}

SpellCastResult Player::CheckGlyphSocket(uint32 socketIndex, uint32 glyphId, Item const* castItem, std::string* reason) const
{
    auto refuse = [reason](SpellCastResult result, std::string const& text)
    {
        if (reason)
            *reason = text;
        return result;
    };
    if (socketIndex >= MW_GLYPH_SOCKET_INDEX_COUNT)
        return refuse(SPELL_FAILED_INVALID_GLYPH, Acore::StringFormat("There is no glyph socket {}.", socketIndex));
    uint8 const slot = socketIndex < MW_GLYPH_PAGE_SOCKETS ? uint8(MW_CLASS_SLOT_PRIMARY) : uint8(MW_CLASS_SLOT_SECONDARY);
    uint8 const socket = uint8(socketIndex % MW_GLYPH_PAGE_SOCKETS);

    // The page: it exists, and it can be changed (the Secondary's own page cannot, applying or removing: D123, research 11a 6.3)
    std::string why;
    if (!CanChangeGlyphsOfSlot(slot, &why))
        return refuse(SPELL_FAILED_INVALID_GLYPH, why);
    // Removing is allowed on a page that can be changed, even from a socket its level does not open
    if (glyphId == 0)
        return SPELL_CAST_OK;

    GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(glyphId);
    if (!glyphEntry)
        return refuse(SPELL_FAILED_INVALID_GLYPH, Acore::StringFormat("{} is not a glyph.", glyphId));
    MWActiveClass const& active = slot == MW_CLASS_SLOT_PRIMARY ? GetPrimaryClass() : GetSecondaryClass();
    std::string const className = m_mwClassSet.loaded ? sMWClassMgr->GetClassName(active.cls) : std::string("class");

    // The glyph's class is the page's (its item's AllowableClass).  With one WoW class the stock rules alone, as before (an item of another class
    // cannot be used; a GM's .cast of another class's glyph spell still goes on the Primary's page).  A glyph no item names, or one for every
    // class, goes on any page
    if (HasWowSecondaryForTalents())
    {
        uint32 const classMask = GetGlyphClassMask(glyphId, castItem) & CLASSMASK_ALL_PLAYABLE;
        uint32 const pageClass = slot == MW_CLASS_SLOT_PRIMARY ? uint32(getClass()) : uint32(active.cls.id);
        if (classMask != 0 && classMask != CLASSMASK_ALL_PLAYABLE && (pageClass == 0 || pageClass > 32 || (classMask & (1u << (pageClass - 1))) == 0))
            return refuse(SPELL_FAILED_INVALID_GLYPH, Acore::StringFormat("That glyph is not for your {}.", className));
    }

    // The socket is open for the page (research 11a 6.2: the page's level, as the last socket pass worked it out; stock: the character's level)
    if ((m_mwGlyphOpenMask[slot] & (1u << socket)) == 0)
        return refuse(SPELL_FAILED_GLYPH_SOCKET_LOCKED, Acore::StringFormat("Glyph socket {} of your {} opens at level {} (the level that counts for it is {}).", uint32(socket),
            className, uint32(GetGlyphSocketLevel(socket)), uint32(GetGlyphPageLevel(slot))));

    // The socket's type (the same for every page)
    if (GlyphSlotEntry const* glyphSlotEntry = sGlyphSlotStore.LookupEntry(GetGlyphSlot(socket)))
        if (glyphEntry->TypeFlags != glyphSlotEntry->TypeFlags)
            return refuse(SPELL_FAILED_INVALID_GLYPH, Acore::StringFormat("Glyph socket {} takes a {} glyph and that one is {}.", uint32(socket),
                glyphSlotEntry->TypeFlags ? "minor" : "major", glyphEntry->TypeFlags ? "minor" : "major"));

    // One of each glyph on a page: its sockets, so a glyph in a socket its level does not open counts (research 11a 6.3); and the stock test of its
    // aura on the character (a glyph aura some custom glyph items of several classes share)
    for (uint8 other = 0; other < MW_GLYPH_PAGE_SOCKETS; ++other)
        if (GetPageGlyph(slot, other) == glyphId)
            return refuse(SPELL_FAILED_UNIQUE_GLYPH, Acore::StringFormat("That glyph is already in socket {} of your {}'s page.", uint32(other), className));
    if (HasAura(glyphEntry->SpellId))
        return refuse(SPELL_FAILED_UNIQUE_GLYPH, "That glyph's effect is already on you.");
    return SPELL_CAST_OK;
}

SpellCastResult Player::SetGlyphInSocket(uint32 socketIndex, uint32 glyphId, Item const* castItem, std::string* reason)
{
    SpellCastResult const result = CheckGlyphSocket(socketIndex, glyphId, castItem, reason);
    if (result != SPELL_CAST_OK)
    {
        // A refusal is the player's (a click on a closed socket, the wrong glyph): the caller tells him; not a server problem, so not at INFO
        LOG_DEBUG("server.mwclass", "Player::SetGlyphInSocket: player {} ({}) socket {} glyph {} not placed (cast result {}): {}", GetName(), GetGUID().GetCounter(), socketIndex, glyphId,
            uint32(result), reason ? *reason : std::string());
        return result;
    }
    uint8 const slot = socketIndex < MW_GLYPH_PAGE_SOCKETS ? uint8(MW_CLASS_SLOT_PRIMARY) : uint8(MW_CLASS_SLOT_SECONDARY);
    uint8 const socket = uint8(socketIndex % MW_GLYPH_PAGE_SOCKETS);
    uint32 const oldGlyph = GetPageGlyph(slot, socket);
    if (glyphId == 0 && oldGlyph == 0)
    {
        // Stock: removing from an empty socket does nothing
        if (reason)
            *reason = Acore::StringFormat("Glyph socket {} is empty.", uint32(socket));
        return SPELL_CAST_OK;
    }

    // The old glyph out of effect (stock: its aura, the auras it triggered, the client's spell tooltip); one in a closed socket had none
    if (oldGlyph && m_mwGlyphsInEffect[slot][socket] == oldGlyph)
    {
        m_mwGlyphsInEffect[slot][socket] = 0;
        _RemoveGlyphEffect(oldGlyph, true);
    }
    // The new one in (the socket is open: checked), as stock EffectApplyGlyph puts it in
    if (glyphId)
    {
        GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(glyphId);
        SendLearnPacket(glyphEntry->SpellId, true); // Send packet to properly handle client-side spell tooltips
        CastSpell(this, glyphEntry->SpellId, TriggerCastFlags(TRIGGERED_FULL_MASK & ~(TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_CASTER_AURASTATE)));
        m_mwGlyphsInEffect[slot][socket] = glyphId;
    }

    if (slot == MW_CLASS_SLOT_PRIMARY)
    {
        // The stock page and fields (a glyph applied while loading is not marked for a save, as stock)
        SetGlyph(socket, glyphId, glyphId == 0 || !GetSession()->PlayerLoading());
        SendTalentsInfoData(false);
    }
    else
    {
        // Only the Secondary page under the Primary can be changed (CanChangeGlyphsOfSlot); written to its key at the next save
        m_mwSecondaryGlyphPages[1].glyphs[GetActiveSpec()][socket] = glyphId;
        m_mwSecondaryGlyphPageDirty = true;
    }
    LOG_INFO("server.mwclass", "Player::SetGlyphInSocket: player {} ({}) {} page{} spec {} socket {}: glyph {} -> {}{}", GetName(), GetGUID().GetCounter(),
        slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Secondary", slot == MW_CLASS_SLOT_SECONDARY ? " " + m_mwSecondaryGlyphPages[1].key.ToString() : std::string(),
        uint32(GetActiveSpec()), uint32(socket), oldGlyph, glyphId, glyphId ? " (in effect)" : "");
    SendClassBuilds();
    return SPELL_CAST_OK;
}

// Research 11a 6.1: a glyph flip moves no row.  The limits of a talent flip (1.5 step 1) with its own 2 seconds (a talent flip does not count, and
// does not wait for this one); everything queued for the character written first (the row lock, waited for), then ONE transaction: the Secondary
// page if it changed, and glyph_version (an upsert: a pair from before 6.4a gets its row), waited for; if it does not commit nothing in memory has
// changed.  Then the toggle in memory and the difference put in effect: the old page's glyphs out, the other page's in (the same level counts for
// both pages).  The talent toggle, the talents, the pet, the totems and the power are left alone
bool Player::_SetGlyphVersion(uint8 version, std::string& reason)
{
    uint32 const startMS = getMSTime();
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    if (!m_mwClassSet.loaded)
    {
        reason = "Your glyphs cannot be changed right now.";
        return false;
    }
    if (version > MW_BUILD_VERSION_SECONDARY)
    {
        reason = "That is not a glyph version.";
        return false;
    }
    if (!HasWowSecondaryForTalents())
    {
        reason = "Only a World of Warcraft class in your Secondary slot has two glyph pages.";
        return false;
    }
    std::string const className = sMWClassMgr->GetClassName(GetSecondaryClass().cls);
    char const* versionName = version == MW_BUILD_VERSION_PRIMARY ? "Primary" : "Secondary";
    if (GetSecondaryGlyphVersion() == version)
    {
        reason = Acore::StringFormat("Your {} is already on its {} glyph page.", className, versionName);
        return false;
    }
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLogout() || IsProfileSwapReloading() || _profileSwapSaveBlocked)
        reason = "Your glyphs cannot be changed right now.";
    else if (!IsAlive())
        reason = "You cannot change your glyph page while dead.";
    else if (IsInCombat())
        reason = "You cannot change your glyph page in combat.";
    else if (IsNonMeleeSpellCast(false))
        reason = "You cannot change your glyph page while casting.";
    else if (Battleground const* bg = GetBattleground(); bg && bg->GetStatus() == STATUS_IN_PROGRESS)
        reason = "You cannot change your glyph page in a battleground or arena that has started.";
    else if (m_mwClassSwitch.pending)
        reason = "You cannot change your glyph page while your class is being changed.";
    // D164's rule for the glyph toggle, with its own stamp (the owner's separate toggles): kept in memory only, a relog clears it
    else if (m_mwGlyphFlipped && getMSTimeDiff(m_mwLastGlyphFlipMS, getMSTime()) < MW_CLASS_BUILD_FLIP_MIN_MS)
        reason = "You cannot change your glyph page again so soon.";
    if (!reason.empty())
        return false;

    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    auto appendRowLock = [lowGuid](CharacterDatabaseTransaction trans)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    };

    m_mwLastGlyphFlipMS = getMSTime();
    m_mwGlyphFlipped = true;
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        appendRowLock(flushTrans);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    bool const pageWritten = m_mwSecondaryGlyphPageDirty;
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        appendRowLock(trans);
        _SaveSecondaryGlyphPage(trans);     // Only when it changed; it clears the mark, which is set again below if this does not commit
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CLASS_BUILD_GLYPH_VERSION);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, secondary.cls.world);
        stmt->SetData(2, secondary.key);
        stmt->SetData(3, primary.cls.world);
        stmt->SetData(4, primary.key);
        stmt->SetData(5, version);
        trans->Append(stmt);
        if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
        {
            m_mwSecondaryGlyphPageDirty = pageWritten;
            LOG_ERROR("entities.player", "Player::_SetGlyphVersion: player {} ({}): the glyph flip of {} to its {} page did not commit; nothing changed", GetName(), lowGuid, className,
                versionName);
            reason = "Your glyphs could not be changed right now.";
            return false;
        }
    }
    uint32 const committedMS = getMSTime();

    bool toggleKnown = false;
    for (MWClassBuildRow& row : m_mwClassBuilds)
    {
        if (row.world == secondary.cls.world && row.key == secondary.key && row.underWorld == primary.cls.world && row.underKey == primary.key)
        {
            row.glyphVersion = version;
            toggleKnown = true;
        }
    }
    if (!toggleKnown)
    {
        MWClassBuildRow row;
        row.world = secondary.cls.world;
        row.key = secondary.key;
        row.underWorld = primary.cls.world;
        row.underKey = primary.key;
        row.talentVersion = MW_BUILD_VERSION_PRIMARY;   // What no row meant, and what the upsert wrote
        row.glyphVersion = version;
        m_mwClassBuilds.push_back(row);
    }

    uint32 wanted[2][MW_GLYPH_PAGE_SOCKETS];
    _GetWantedGlyphs(wanted);
    bool const sendPackets = IsInWorld() && GetSession() && !GetSession()->PlayerLoading();
    _ApplyGlyphsInEffect(wanted, sendPackets);

    std::string pageText;
    for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
        pageText += Acore::StringFormat(" {}{}", GetPageGlyph(MW_CLASS_SLOT_SECONDARY, socket), m_mwGlyphsInEffect[MW_CLASS_SLOT_SECONDARY][socket] ? "*" : "");
    LOG_INFO("server.mwclass", "Player::_SetGlyphVersion: player {} ({}) flipped {} to its {} glyph page {} (spec {}:{}; * in effect){}, in {} ms ({} ms of it in the database)", GetName(),
        lowGuid, className, versionName, m_mwSecondaryGlyphPages[version == MW_BUILD_VERSION_SECONDARY ? 1 : 0].key.ToString(), uint32(GetActiveSpec()), pageText,
        pageWritten ? ", its Secondary page written" : "", getMSTimeDiff(startMS, getMSTime()), getMSTimeDiff(startMS, committedMS));
    SendClassBuilds();
    ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("Your {} now uses its {} glyph page.", className, versionName));
    return true;
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.1 (MWDevNotes research 11 sections 3.3, 3.4 and 3.10; DESIGN.md section 9, D85, D89 and the owner's W1,
// W5, W13): spells learned once for the character.  The learned record (mw_character_learned_spell) is the character-wide list of the gated spells it
// has learned at all, one row per spell whichever class learned it.  Chunk 6.1 loads it at login, writes it in the character's save, deletes it with
// the character and carries it in the player dump; NOTHING adds a row yet (chunk 6.2 does, through Player::learnSpell), so it is empty for everyone,
// HasLearnedClassSpell answers false, and no spell is gated in play.  The state functions below are read only, for the GM commands.
//
// Threads: everything here is the player's own state, on the thread that owns the player (its map thread, the login on the world thread, or the
// world thread while the maps do not update for a GM command); the registry it reads is frozen at startup (MWClassMgr, read with no lock)
// =====================================================================================================================================================

bool Player::HasLearnedClassSpell(uint32 spellId) const
{
    auto itr = m_mwLearnedSpells.find(spellId);
    return itr != m_mwLearnedSpells.end() && itr->second.saveState != MW_LEARNED_SPELL_REMOVED;
}

uint8 Player::_GetClassOwnLevelForSpells(MWActiveClass const& slot, uint8 level) const
{
    uint8 ownLevel = level;
    if (MWClassRecordRow const* row = GetClassRecord(slot.cls.world, slot.key))
    {
        ownLevel = std::max(ownLevel, row->peakLevel);
        ownLevel = std::max(ownLevel, row->talentHoldLevel);
    }
    return ownLevel;
}

uint8 Player::GetClassSpellGateLevel(uint8 slot) const
{
    if (!m_mwClassSet.loaded || slot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[slot].IsSet())
        return 0;
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    // The Primary at its own level, its peak and its talent hold level (D89: a level lost to a death does not lock; W1: nor one lost any other way).
    // Stage 3b-2: the world clamp of the Primary holds this down to its level while it is on, as it holds the effective level (the peak itself is
    // never lowered).  Only classes with level rows lock by it: Azeroth registers none, so a WoW class's spells stay usable
    uint8 primaryGateLevel = _GetClassOwnLevelForSpells(primary, primary.realLevel);
    primaryGateLevel = std::max(primaryGateLevel, m_mwClassSet.talentHoldLevel);
    if (m_mwClassSet.worldClampLevel != 0)
        primaryGateLevel = std::min(primaryGateLevel, m_mwClassSet.worldClampLevel);
    switch (slot)
    {
        case MW_CLASS_SLOT_PRIMARY:
            return primaryGateLevel;
        case MW_CLASS_SLOT_SECONDARY:
        {
            // Its own level as above, held by the Primary's gate level (ask 13: a Secondary plays at the lower of the two)
            MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
            return std::min(_GetClassOwnLevelForSpells(secondary, secondary.realLevel), primaryGateLevel);
        }
        default:
            // The Bonus has no record and plays at the Primary's level
            return primaryGateLevel;
    }
}

MWClassSpellStateInfo Player::GetClassSpellState(uint32 spellId) const
{
    MWClassSpellStateInfo info;
    if (!m_mwClassSet.loaded || !sMWClassMgr->IsGatedSpell(spellId))
        return info;

    info.state = MW_CLASS_SPELL_DORMANT;
    // Unlocked by the first active class (Primary, Secondary, Bonus) whose gate level reached its row; else locked by the one with the fewest levels to
    // go (a tie to the earlier slot); dormant when no active class has a row
    uint8 fewestMissing = 0;
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[i];
        if (!slot.IsSet())
            continue;
        uint8 rowLevel = sMWClassMgr->GetClassSpellLevel(slot.cls, spellId);
        if (rowLevel == 0)
            continue;
        uint8 gateLevel = GetClassSpellGateLevel(i);
        if (gateLevel >= rowLevel)
        {
            info.state = MW_CLASS_SPELL_UNLOCKED;
            info.slot = i;
            info.rowLevel = rowLevel;
            info.gateLevel = gateLevel;
            return info;
        }
        uint8 missing = rowLevel - gateLevel;
        if (info.state != MW_CLASS_SPELL_LOCKED || missing < fewestMissing)
        {
            info.state = MW_CLASS_SPELL_LOCKED;
            info.slot = i;
            info.rowLevel = rowLevel;
            info.gateLevel = gateLevel;
            fewestMissing = missing;
        }
    }
    return info;
}

void Player::_LoadLearnedClassSpells(PreparedQueryResult result)
{
    m_mwLearnedSpells.clear();
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        MWLearnedClassSpell row;
        row.learnedAt = fields[1].Get<uint32>();
        row.source = fields[2].Get<uint8>();
        row.saveState = MW_LEARNED_SPELL_UNCHANGED;
        m_mwLearnedSpells[fields[0].Get<uint32>()] = row;
    } while (result->NextRow());
    LOG_DEBUG("entities.player.loading", "Player::_LoadLearnedClassSpells: player {} ({}) has {} learned class spells", GetName(), GetGUID().GetCounter(),
        uint32(m_mwLearnedSpells.size()));
}

// In SaveToDB's transaction, beside _SaveSpells: a new row inserted (kept as it is if the database has it), a removed one deleted and forgotten
void Player::_SaveLearnedClassSpells(CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    for (auto itr = m_mwLearnedSpells.begin(); itr != m_mwLearnedSpells.end();)
    {
        CharacterDatabasePreparedStatement* stmt = nullptr;
        switch (itr->second.saveState)
        {
            case MW_LEARNED_SPELL_NEW:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_LEARNED_SPELL);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, itr->first);
                stmt->SetData(2, itr->second.learnedAt);
                stmt->SetData(3, itr->second.source);
                trans->Append(stmt);
                itr->second.saveState = MW_LEARNED_SPELL_UNCHANGED;
                ++itr;
                break;
            case MW_LEARNED_SPELL_REMOVED:
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CHARACTER_LEARNED_SPELL);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, itr->first);
                trans->Append(stmt);
                itr = m_mwLearnedSpells.erase(itr);
                break;
            default:
                ++itr;
                break;
        }
    }

    // Stage 6 chunk 6.2: the live rows of spells taken into the record in play (an adoption), deleted in the same transaction as the learned rows.  Not
    // one whose spell has a saved entry again (an unlearn and a stock learn since: _SaveSpells has just written that row)
    for (uint32 spellId : m_mwAdoptedLiveRowDeletes)
    {
        PlayerSpellMap::const_iterator mapItr = m_spells.find(spellId);
        if (mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED && mapItr->second->State != PLAYERSPELL_TEMPORARY)
            continue;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SPELL_BY_SPELL);
        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, spellId);
        trans->Append(stmt);
    }
    m_mwAdoptedLiveRowDeletes.clear();
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 6 chunk 6.2 (MWDevNotes research 11 sections 3.3 to 3.7, 3.9 and 6.1; DESIGN.md section 9, D85 to D96 and the
// owner's W1, W2, W4, W5, W6, W11, W13; the coordinator's points 1 to 9): the gate on for Norrath.  A gated spell (MWClassMgr::IsGatedSpell: only
// Norrath registers level rows, W6) is learned through the learned record, once for the character whichever class's scroll or grant taught it (W5,
// W13).  It is in the spell map, as a TEMPORARY entry the save never writes, only while an active class has reached its level for it at its gate
// level (UNLOCKED); kept out while an active class has a row and none has reached it (LOCKED), or while no active class has a row (DORMANT, W2).
//
// Where the map is built: _LoadSpells holds back every live row of a gated spell an active class has a row for (so a passive that is locked is never
// cast), and _LoadClassSpellGate takes those rows into the record (the take-over at the first login, an adoption at any later load) and adds the
// unlocked spells, at the login and in the class switch's reload.  The coordinator's point 1a: a class's gate level only rises while the class set
// stays as it is (W1: peak_level, raised at every level change), and every change of the set goes through the switch's reload or a login, except
// mod-everquest's first-login Secondary (SetInitialEQClassesForPlayer in OnPlayerLogin), which can replace the Secondary the load put on.  So the
// only live change is an unlock, and _LockClassSpell is reached only from that setter.
//
// Threads: everything here is the player's own state on the thread that owns it (its map thread; the login on the world thread; the switch's reload
// on its map thread; a GM command on the world thread while the maps do not update).  The registry it reads is frozen at startup.  The take-over's
// commit is waited for on the login's thread, once per character
// =====================================================================================================================================================

namespace
{
    std::string GetClassSpellNameText(uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        return spellInfo && spellInfo->SpellName[0] && *spellInfo->SpellName[0] ? std::string(spellInfo->SpellName[0]) : Acore::StringFormat("spell {}", spellId);
    }

    bool IsClassSpellPassiveWithAura(uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        return spellInfo && spellInfo->HasAttribute(SpellAttr0(SPELL_ATTR0_PASSIVE | SPELL_ATTR0_DO_NOT_DISPLAY)) && spellInfo->HasAnyAura() &&
            !spellInfo->HasEffect(SPELL_EFFECT_LEARN_SPELL);
    }
}

bool Player::IsClassSpellGateOn() const
{
    return m_mwClassSet.loaded && !m_mwClassSpellGateOff && sMWClassMgr->IsClassSpellLevelsBuilt();
}

bool Player::HasActiveClassSpellRow(uint32 spellId) const
{
    if (!m_mwClassSet.loaded)
        return false;
    for (MWActiveClass const& slot : m_mwClassSet.slots)
        if (slot.IsSet() && sMWClassMgr->GetClassSpellLevel(slot.cls, spellId) != 0)
            return true;
    return false;
}

void Player::_RaiseClassPeakLevel(uint8 world, uint32 key, uint8 level)
{
    for (MWClassRecordRow& row : m_mwClassSet.records)
        if (row.world == world && row.key == key && row.peakLevel < level)
        {
            row.peakLevel = level;
            // 30-M2a-2 (D6): a peak that rose may move Meta Points; worked out at the next update (announced)
            MarkMetaPointsDirty(true);
        }
}

void Player::ProcessClassSpellsChange()
{
    // MW-DEV stage 10 chunk 10.5 (TODO T108 e): a game form started or ended: the list goes again as the form changes it (BuildClassSpellsPacket), with
    // no state worked out again.  Not while loading: the login and the switch send it themselves
    if (m_mwClassSpellsFormResend && IsInWorld() && !isBeingLoaded() && !IsProfileSwapReloading())
    {
        m_mwClassSpellsFormResend = false;
        if (IsClassSpellGateOn())
            SendClassSpells();
    }
    if (!m_mwClassSpellsDirty)
        return;
    if (!IsClassSpellGateOn())
    {
        m_mwClassSpellsDirty = false;
        return;
    }
    // Not while loading (the login, the switch's reload): those work the states out themselves; the flag waits for the next update
    if (!IsInWorld() || isBeingLoaded() || IsProfileSwapReloading())
        return;
    m_mwClassSpellsDirty = false;
    // A change of the record alone (an unlearn) changes no state in the map: the list still goes to the client when it differs from the last one
    if (!UpdateClassSpells())
        SendClassSpells();
}

void Player::_AdoptLiveClassSpell(uint32 spellId)
{
    PlayerSpellMap::iterator mapItr = m_spells.find(spellId);
    if (mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED)
    {
        mapItr->second->State = PLAYERSPELL_TEMPORARY;
        mapItr->second->specMask = SPEC_MASK_ALL;
    }
    auto learnedItr = m_mwLearnedSpells.find(spellId);
    if (learnedItr == m_mwLearnedSpells.end())
    {
        MWLearnedClassSpell row;
        row.learnedAt = uint32(GameTime::GetGameTime().count());
        row.source = MW_LEARNED_SPELL_SOURCE_LIVE_ROW;
        row.saveState = MW_LEARNED_SPELL_NEW;
        m_mwLearnedSpells[spellId] = row;
    }
    else if (learnedItr->second.saveState == MW_LEARNED_SPELL_REMOVED)
        learnedItr->second.saveState = MW_LEARNED_SPELL_UNCHANGED;     // Its row is still in the database
    // The live row goes with the next save, in its transaction with the learned row
    m_mwAdoptedLiveRowDeletes.insert(spellId);
}

bool Player::_ForgetLearnedClassSpell(uint32 spellId)
{
    auto itr = m_mwLearnedSpells.find(spellId);
    if (itr == m_mwLearnedSpells.end() || itr->second.saveState == MW_LEARNED_SPELL_REMOVED)
        return false;
    if (itr->second.saveState == MW_LEARNED_SPELL_NEW)
        m_mwLearnedSpells.erase(itr);
    else
        itr->second.saveState = MW_LEARNED_SPELL_REMOVED;
    LOG_INFO("server.mwclass", "Player::_ForgetLearnedClassSpell: player {} ({}) unlearned learned class spell {} ({})", GetName(), GetGUID().GetCounter(), spellId,
        GetClassSpellNameText(spellId));
    MarkClassSpellsChanged();
    return true;
}

void Player::_LockClassSpell(uint32 spellId)
{
    bool const inWorld = IsInWorld() && !isBeingLoaded() && !IsProfileSwapReloading();
    // A cast of it in progress ends
    for (CurrentSpellTypes spellType : { CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL })
        if (Spell* spell = GetCurrentSpell(spellType))
            if (spell->m_spellInfo && spell->m_spellInfo->Id == spellId)
                InterruptSpell(spellType, true, true);

    PlayerSpellMap::iterator itr = m_spells.find(spellId);
    if (itr != m_spells.end())
    {
        delete itr->second;
        m_spells.erase(itr);
    }
    // Its own aura on the character, its pet auras and the auras of its trigger spells (removeSpell's lines); never a skill line, a profession
    // point, a cooldown (D22) or OnPlayerForgotSpell (the modules hear OnPlayerClassSpellsChanged)
    RemoveOwnedAura(spellId);
    if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (PetAura const* petSpell = sSpellMgr->GetPetAura(spellId, i))
                RemovePetAura(petSpell);
            if (spellInfo->Effects[i].TriggerSpell > 0)
                RemoveAurasDueToSpell(spellInfo->Effects[i].TriggerSpell);
        }
    }
    // The quiet remove: the client leaves the action bars alone (D92)
    if (inWorld)
        SendLearnPacket(spellId, false, true);
}

bool Player::UpdateClassSpells()
{
    if (!IsClassSpellGateOn())
        return false;
    bool const loading = !IsInWorld() || isBeingLoaded() || IsProfileSwapReloading();

    // 1. Adoption: a saved entry of a gated spell becomes the record's (at a load _LoadSpells held those rows back and _LoadClassSpellGate took them
    //    already; in the world only one a stock path added straight to the map).  Stage 6 chunk 6.5b (D225): also one no active class has a row for,
    //    which is then dormant
    std::vector<uint32> adopted;
    for (auto const& spellPair : m_spells)
        if (spellPair.second->State != PLAYERSPELL_REMOVED && spellPair.second->State != PLAYERSPELL_TEMPORARY && sMWClassMgr->IsGatedSpell(spellPair.first))
            adopted.push_back(spellPair.first);
    for (uint32 spellId : adopted)
        _AdoptLiveClassSpell(spellId);

    // 2. Each learned spell's state against the map.  An entry is the gate's own because its spell is in the record, never because it is TEMPORARY
    std::vector<std::pair<uint32, MWClassSpellStateInfo>> unlocks;
    std::vector<std::pair<uint32, MWClassSpellStateInfo>> locks;
    for (auto const& learnedPair : m_mwLearnedSpells)
    {
        if (learnedPair.second.saveState == MW_LEARNED_SPELL_REMOVED)
            continue;
        MWClassSpellStateInfo const state = GetClassSpellState(learnedPair.first);
        PlayerSpellMap::const_iterator mapItr = m_spells.find(learnedPair.first);
        bool const inMap = mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED;
        // A learned spell that is not gated any more (the game data changed after it was learned: a rank chain, a new owner without a level row,
        // its rows gone) has no live row to come back from (the take-over deleted it), so it stays the character's: in the map like an unlocked one,
        // never taken out.  Nothing learned is lost to a change of the data
        bool const available = state.state == MW_CLASS_SPELL_UNLOCKED || state.state == MW_CLASS_SPELL_NOT_GATED;
        if (available && !inMap)
            unlocks.emplace_back(learnedPair.first, state);
        else if (!available && inMap && mapItr->second->State == PLAYERSPELL_TEMPORARY)
            locks.emplace_back(learnedPair.first, state);
    }

    m_mwQuietSpellPackets = !loading;
    for (auto const& lockPair : locks)
        _LockClassSpell(lockPair.first);
    for (auto const& unlockPair : unlocks)
    {
        uint32 const spellId = unlockPair.first;
        // _addSpell tells the client of a temporary spell itself (quietly now), except a passive with an aura: that one is told here
        if (addSpell(spellId, SPEC_MASK_ALL, true, true) && !loading && IsClassSpellPassiveWithAura(spellId))
            SendLearnPacket(spellId, true, true);
    }
    m_mwQuietSpellPackets = false;

    bool const changed = !adopted.empty() || !unlocks.empty() || !locks.empty();
    if (!changed)
        return false;

    std::string unlockText;
    for (auto const& unlockPair : unlocks)
        unlockText += Acore::StringFormat(" {}", unlockPair.first);
    std::string lockText;
    for (auto const& lockPair : locks)
        lockText += Acore::StringFormat(" {}", lockPair.first);
    std::string adoptText;
    for (uint32 spellId : adopted)
        adoptText += Acore::StringFormat(" {}", spellId);
    LOG_INFO("server.mwclass", "Player::UpdateClassSpells: player {} ({}){}: {} unlocked{}{}, {} taken out{}{}, {} live rows taken into the learned record{}{}; gate levels {} {} {}",
        GetName(), GetGUID().GetCounter(), loading ? " (loading)" : "", uint32(unlocks.size()), unlockText.empty() ? "" : ":", unlockText, uint32(locks.size()),
        lockText.empty() ? "" : ":", lockText, uint32(adopted.size()), adoptText.empty() ? "" : ":", adoptText, uint32(GetClassSpellGateLevel(MW_CLASS_SLOT_PRIMARY)),
        uint32(GetClassSpellGateLevel(MW_CLASS_SLOT_SECONDARY)), uint32(GetClassSpellGateLevel(MW_CLASS_SLOT_BONUS)));

    if (loading)
        return true;

    // W11: one quiet chat line per spell that became available, at most ten, then a count
    ChatHandler chat(GetSession());
    uint32 lines = 0;
    for (auto const& unlockPair : unlocks)
    {
        MWClassSpellStateInfo const& state = unlockPair.second;
        if (state.state != MW_CLASS_SPELL_UNLOCKED)
            continue;   // No longer gated: it comes back without a line
        if (++lines > 10)
            break;
        std::string className = state.slot < MAX_MW_CLASS_SLOTS ? sMWClassMgr->GetClassName(m_mwClassSet.slots[state.slot].cls) : std::string();
        chat.SendSysMessage(Acore::StringFormat("{} is now available ({} level {}).", GetClassSpellNameText(unlockPair.first), className, uint32(state.rowLevel)));
    }
    if (unlocks.size() > 10)
        chat.SendSysMessage(Acore::StringFormat("{} more of your spells are now available.", uint32(unlocks.size() - 10)));
    for (auto const& lockPair : locks)
    {
        MWClassSpellStateInfo const& state = lockPair.second;
        if (state.state == MW_CLASS_SPELL_LOCKED && state.slot < MAX_MW_CLASS_SLOTS)
            chat.SendSysMessage(Acore::StringFormat("{} is held until level {} ({}).", GetClassSpellNameText(lockPair.first), uint32(state.rowLevel),
                sMWClassMgr->GetClassName(m_mwClassSet.slots[state.slot].cls)));
    }

    SendClassSpells();
    sScriptMgr->OnPlayerClassSpellsChanged(this);
    return true;
}

void Player::_LearnClassSpellThroughRecord(uint32 spellId, uint8 source)
{
    auto learnedItr = m_mwLearnedSpells.find(spellId);
    if (learnedItr != m_mwLearnedSpells.end() && learnedItr->second.saveState != MW_LEARNED_SPELL_REMOVED)
        return;     // Learned already, through any class: nothing happens (research 11 section 3.3)
    if (learnedItr != m_mwLearnedSpells.end())
        learnedItr->second.saveState = MW_LEARNED_SPELL_UNCHANGED;     // An unlearn not saved yet is undone: the database still has the row
    else
    {
        MWLearnedClassSpell row;
        row.learnedAt = uint32(GameTime::GetGameTime().count());
        row.source = source;
        row.saveState = MW_LEARNED_SPELL_NEW;
        m_mwLearnedSpells[spellId] = row;
    }
    // A live row of it (one a GM gave before an active class had a row) is taken into the record with it
    PlayerSpellMap::iterator mapItr = m_spells.find(spellId);
    if (mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED && mapItr->second->State != PLAYERSPELL_TEMPORARY)
        _AdoptLiveClassSpell(spellId);

    bool const inWorld = IsInWorld() && !isBeingLoaded() && !IsProfileSwapReloading();
    MWClassSpellStateInfo const state = GetClassSpellState(spellId);
    std::string const className = state.slot < MAX_MW_CLASS_SLOTS ? sMWClassMgr->GetClassName(m_mwClassSet.slots[state.slot].cls) : std::string();
    if (state.state == MW_CLASS_SPELL_UNLOCKED)
    {
        mapItr = m_spells.find(spellId);
        bool const inMap = mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED;
        // A learn is told as the stock learn tells it (not quietly): _addSpell tells the client itself, except of a passive with an aura
        if (!inMap && addSpell(spellId, SPEC_MASK_ALL, true, true) && inWorld && IsClassSpellPassiveWithAura(spellId))
            SendLearnPacket(spellId, true);
        sScriptMgr->OnPlayerLearnSpell(this, spellId);
    }
    else if (inWorld && state.state == MW_CLASS_SPELL_LOCKED)
        ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("You have learned {}. Your {} will have it at level {}.", GetClassSpellNameText(spellId), className,
            uint32(state.rowLevel)));
    // Stage 6 chunk 6.5b (D225): a gated spell no active class has a row for (a GM's .learn, a reward) is learned and dormant.  No automatic path
    // learns one (mod-everquest's autolearn walks the active Norrath classes, whose rows it is; the core's start spells and a WoW class's own learns
    // are never gated, W6), and a load is silent (not in the world)
    else if (inWorld && state.state == MW_CLASS_SPELL_DORMANT)
        ChatHandler(GetSession()).SendSysMessage(Acore::StringFormat("You have learned {}. None of your active classes has it.", GetClassSpellNameText(spellId)));

    LOG_INFO("server.mwclass", "Player::_LearnClassSpellThroughRecord: player {} ({}) learned class spell {} ({}) through the learned record (source {}): {}{}", GetName(),
        GetGUID().GetCounter(), spellId, GetClassSpellNameText(spellId), uint32(source),
        state.state == MW_CLASS_SPELL_UNLOCKED ? "unlocked" : (state.state == MW_CLASS_SPELL_LOCKED ? "locked" : "dormant"),
        className.empty() ? std::string() : Acore::StringFormat(" ({} level {}, plays at {})", className, uint32(state.rowLevel), uint32(state.gateLevel)));
    if (inWorld)
    {
        SendClassSpells();
        sScriptMgr->OnPlayerClassSpellsChanged(this);
    }
}

void Player::_LoadClassSpellGate(PreparedQueryResult parkedResult)
{
    if (!IsClassSpellGateOn())
    {
        // Nothing was held back while the gate is off; the rows go into the map as the stock load puts them, should any be there
        for (auto const& heldBack : m_mwHeldBackLiveSpells)
            addSpell(heldBack.first, heldBack.second, true);
        m_mwHeldBackLiveSpells.clear();
        return;
    }

    if ((m_mwClassSet.flags & MW_CHARACTER_FLAG_LEARNED_SPELLS_BUILT) == 0)
    {
        // The first login with chunk 6.2: the take-over, in one transaction with the flag.  If it does not commit, the character plays this session as
        // it did before chunk 6.2 (the gate off: the rows held back go into the map as stock loads them) and the next login tries again
        if (!_TakeOverLearnedClassSpells(parkedResult))
        {
            m_mwClassSpellGateOff = true;
            for (auto const& heldBack : m_mwHeldBackLiveSpells)
                addSpell(heldBack.first, heldBack.second, true);
            m_mwHeldBackLiveSpells.clear();
            return;
        }
    }
    else
    {
        // Any later load: a live row of a gated spell (one the fourth case kept before chunk 6.5b, a parked row the switch put back, one an older build
        // wrote) is adopted, whether or not an active class has a row for it (D225: one none has is dormant at once): its learned row and the delete of
        // the live row go with the next save, in one transaction
        for (auto const& heldBack : m_mwHeldBackLiveSpells)
            _AdoptLiveClassSpell(heldBack.first);
        if (!m_mwHeldBackLiveSpells.empty())
            LOG_INFO("server.mwclass", "Player::_LoadClassSpellGate: player {} ({}) took {} live rows into the learned record at this load", GetName(), GetGUID().GetCounter(),
                uint32(m_mwHeldBackLiveSpells.size()));
    }
    m_mwHeldBackLiveSpells.clear();
    UpdateClassSpells();
}

bool Player::_TakeOverLearnedClassSpells(PreparedQueryResult parkedResult)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    uint32 const now = uint32(GameTime::GetGameTime().count());

    // What the take-over writes, worked out before anything in memory changes.  A spell can be live and parked under several classes: it gets one
    // learned row (live first), and every one of its rows is deleted
    std::map<uint32, uint8> newLearned;                                 // Spell -> source
    std::vector<std::tuple<uint8, uint32, uint32>> parkedDeletes;       // world, class key, spell
    std::map<std::string, uint32> movedByClass;
    uint32 parkedGatedLeft = 0;         // Parked rows of a gated spell whose class has no level row for it (they stay parked)
    uint32 lockedAtOwnLevel = 0;        // Rows whose class(es) at their own level have not reached the row (6.1's "would lock with one class at its own level")
    std::string lockedAtOwnText;

    // Live rows: the ones _LoadSpells held back (every gated spell).  Stage 6 chunk 6.5b (D225): one no active class has a row for is adopted too and
    // is dormant at once; it is counted apart (named in the line), not as a row that would lock for a class at its own level
    uint32 liveDormant = 0;
    std::string liveDormantText;
    for (auto const& heldBack : m_mwHeldBackLiveSpells)
    {
        uint32 const spellId = heldBack.first;
        if (!HasLearnedClassSpell(spellId))
            newLearned.emplace(spellId, MW_LEARNED_SPELL_SOURCE_LIVE_ROW);
        if (!HasActiveClassSpellRow(spellId))
        {
            ++liveDormant;
            liveDormantText += Acore::StringFormat(" {} ({})", spellId, GetClassSpellNameText(spellId));
            continue;
        }
        bool reached = false;
        for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        {
            MWActiveClass const& slot = m_mwClassSet.slots[i];
            uint8 const rowLevel = slot.IsSet() ? sMWClassMgr->GetClassSpellLevel(slot.cls, spellId) : 0;
            if (rowLevel != 0 && _GetClassOwnLevelForSpells(slot, slot.realLevel) >= rowLevel)
                reached = true;
        }
        if (!reached)
        {
            ++lockedAtOwnLevel;
            lockedAtOwnText += Acore::StringFormat(" {} (live)", spellId);
        }
    }
    // Stage 6 chunk 6.5b (D225): no live row of a gated spell is left as the fourth case any more (_LoadSpells holds them all back); counted to be sure
    uint32 liveLeft = 0;
    for (auto const& spellPair : m_spells)
        if (spellPair.second->State != PLAYERSPELL_REMOVED && spellPair.second->State != PLAYERSPELL_TEMPORARY && sMWClassMgr->IsGatedSpell(spellPair.first))
            ++liveLeft;

    // Parked rows: each one of a gated spell its class has a level row for moves into the record
    uint32 parkedRows = 0;
    if (parkedResult)
    {
        do
        {
            Field* fields = parkedResult->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint32 const key = fields[1].Get<uint32>();
            uint32 const spellId = fields[2].Get<uint32>();
            ++parkedRows;
            if (!sMWClassMgr->IsGatedSpell(spellId))
                continue;
            // The record's class (a Norrath or WoW record's key is its class id)
            uint16 classId = uint16(key);
            MWClassRecordRow const* record = GetClassRecord(world, key);
            if (record)
                classId = record->classId;
            MWClassId const cls(world, classId);
            uint8 const rowLevel = sMWClassMgr->GetClassSpellLevel(cls, spellId);
            if (rowLevel == 0)
            {
                ++parkedGatedLeft;
                continue;
            }
            parkedDeletes.emplace_back(world, key, spellId);
            ++movedByClass[sMWClassMgr->GetClassName(cls)];
            if (!HasLearnedClassSpell(spellId))
                newLearned.emplace(spellId, MW_LEARNED_SPELL_SOURCE_PARKED_ROW);
            uint8 const ownLevel = record ? std::max({ record->level, record->peakLevel, record->talentHoldLevel }) : 0;
            if (ownLevel < rowLevel)
            {
                ++lockedAtOwnLevel;
                lockedAtOwnText += Acore::StringFormat(" {} ({} own {} row {})", spellId, sMWClassMgr->GetClassName(cls), uint32(ownLevel), uint32(rowLevel));
            }
        } while (parkedResult->NextRow());
    }

    // ONE transaction: the class set with the flag (so a character whose mw_character row this login makes gets it with its rows), the learned rows,
    // the live rows' deletes and the parked rows' deletes.  Waited for: memory changes only once it committed
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    uint32 const oldFlags = m_mwClassSet.flags;
    m_mwClassSet.flags |= MW_CHARACTER_FLAG_LEARNED_SPELLS_BUILT;
    _AppendClassSetPersist(trans);
    for (auto const& learnedPair : newLearned)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_LEARNED_SPELL);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, learnedPair.first);
        stmt->SetData(2, now);
        stmt->SetData(3, learnedPair.second);
        trans->Append(stmt);
    }
    for (auto const& heldBack : m_mwHeldBackLiveSpells)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SPELL_BY_SPELL);
        stmt->SetData(0, GetGUID().GetRawValue());
        stmt->SetData(1, heldBack.first);
        trans->Append(stmt);
    }
    for (auto const& parkedDelete : parkedDeletes)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CLASS_SPELL);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, std::get<0>(parkedDelete));
        stmt->SetData(2, std::get<1>(parkedDelete));
        stmt->SetData(3, std::get<2>(parkedDelete));
        trans->Append(stmt);
    }
    if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
    {
        m_mwClassSet.flags = oldFlags;
        LOG_ERROR("entities.player", "Player::_TakeOverLearnedClassSpells: the take-over of player {} ({}) did not commit ({} learned rows, {} live and {} parked rows to move); "
            "nothing changed, the character plays this session as before chunk 6.2 and its next login tries again", GetName(), lowGuid, uint32(newLearned.size()),
            uint32(m_mwHeldBackLiveSpells.size()), uint32(parkedDeletes.size()));
        return false;
    }
    m_mwClassSet.dirty = false;

    for (auto const& learnedPair : newLearned)
    {
        MWLearnedClassSpell row;
        row.learnedAt = now;
        row.source = learnedPair.second;
        row.saveState = MW_LEARNED_SPELL_UNCHANGED;
        m_mwLearnedSpells[learnedPair.first] = row;
    }

    // The counts line (the coordinator's conservation check and the release audit), worked out against the states the take-over leaves
    uint32 lockedNow = 0;
    uint32 dormantNow = 0;
    for (auto const& learnedPair : newLearned)
    {
        uint8 const state = GetClassSpellState(learnedPair.first).state;
        if (state == MW_CLASS_SPELL_LOCKED)
            ++lockedNow;
        else if (state == MW_CLASS_SPELL_DORMANT)
            ++dormantNow;
    }
    std::string movedText;
    for (auto const& movedPair : movedByClass)
        movedText += Acore::StringFormat("{}{} {}", movedText.empty() ? "" : ", ", movedPair.first, movedPair.second);
    LOG_INFO("server.mwclass", "Player::_TakeOverLearnedClassSpells: player {} ({}) took over its gated spells: {} live rows adopted ({} of them of no active class: "
        "dormant at once{}), {} live rows left as the fourth case; "
        "{} parked rows read, {} moved ({}), {} parked rows of a gated spell left with a class that has no level row; {} learned rows written; of them {} locked "
        "and {} dormant now; {} rows adopted locked for a class at its own level{}", GetName(), lowGuid, uint32(m_mwHeldBackLiveSpells.size()), liveDormant,
        liveDormantText.empty() ? std::string() : ":" + liveDormantText, liveLeft, parkedRows,
        uint32(parkedDeletes.size()), movedText.empty() ? std::string("none") : movedText, parkedGatedLeft, uint32(newLearned.size()), lockedNow, dormantNow,
        lockedAtOwnLevel, lockedAtOwnText.empty() ? std::string() : ":" + lockedAtOwnText);
    return true;
}

// SMSG_MW_CLASS_SPELLS (0x541, E:\MW\SHARED.md section 3; research 11 section 6.1 with the coordinator's point 5: a version byte first and a size
// before every block and entry, so a later field can be added without breaking an older reader).  Little endian:
//   uint8  version (1)
//   uint32 classBlockSize: the bytes of the class block that follows
//     uint8  classCount, then per class:
//       uint8  entrySize: the bytes of this class's entry that follow this byte
//       uint8  world, uint16 classId,
//       uint8  flags: bits 0-1 the slot plus one (1 Primary, 2 Secondary, 3 Bonus; 0 not active), bit 2 the character holds a record of it
//       uint8  realLevel (its own level; 0 when the character neither holds it nor has it active), uint8 level (the level it plays at; 0 not active),
//       uint8  gateLevel (the level the gate judges it at: its own with its peak and death hold, a Secondary's held to the Primary's; 0 not active),
//       cstring name (mw_class.name, at most 127 bytes)
//   uint32 spellBlockSize: the bytes of the spell block that follows
//     uint16 spellCount, uint8 rowSize (the bytes of one level row: 3 in version 1), then per spell:
//       uint8  entrySize: the bytes of this spell's entry that follow this byte
//       uint32 spellId
//       uint8  state: 0 unlocked, 1 locked, 2 dormant (learned, and no active class has a level row for it), 3 to come (an AUTO row of the
//              Secondary above the level it plays at and not above its own level, for a spell not in the learned record: research 11's D95).
//              Dormant spells are listed since chunk 6.3 (D210, changing D208): the client needs them only for a scroll's "Already known" and to keep
//              an action button, and never puts one in the spell book (W2)
//       uint8  unlockClass (an index into the class list: the class that unlocked it, or that will unlock it first; 0xFF none: always for a dormant
//              spell), uint8 unlockLevel (that class's level row; 0 none), uint8 unlockFlags (bit 0: that class's own level has reached it and it waits
//              for the Primary's)
//       uint8  rowCount (0 for a dormant spell), then rowCount rows of rowSize bytes: uint8 classIndex, uint8 level, uint8 flags (bit 0 the class has
//              reached it: an active class at its gate level, another held class at its own level; bit 1 AUTO: the class gets it by reaching the level)
// A reader skips the bytes of a block, an entry or a row it does not know (the sizes), and a version it does not know entirely.  The class list
// holds the active classes first (Primary, Secondary, Bonus) and then every class a listed row names (a dormant spell names none).  A character with
// nothing learned and nothing to come gets no packet at all (SendClassSpells)
void Player::BuildClassSpellsPacket(WorldPacket& data) const
{
    struct SpellEntry
    {
        uint32 spellId = 0;
        uint8 state = 0;
        MWClassSpellStateInfo info;
        bool ownReached = false;
    };
    // MW-DEV stage 10 chunk 10.5 (TODO T108 e): while a game form is on, its own spells are the spell book and the class spells are hidden; the client puts
    // every locked entry and every entry to come into the book, so in a form a locked entry goes as a dormant one (learned, not usable, never in the
    // book: the client's "Already known" and kept action buttons stay right) and an entry to come is left out (it is not learned).  An unlocked entry
    // is listed as before (the client lists only known spells of those).  The form's start and end send the list again (m_mwClassSpellsFormResend)
    bool const inGameForm = m_mwGameFormWorld != MW_CLASS_WORLD_NONE;
    std::vector<SpellEntry> entries;
    for (auto const& learnedPair : m_mwLearnedSpells)
    {
        if (learnedPair.second.saveState == MW_LEARNED_SPELL_REMOVED)
            continue;
        MWClassSpellStateInfo const info = GetClassSpellState(learnedPair.first);
        if (info.state != MW_CLASS_SPELL_UNLOCKED && info.state != MW_CLASS_SPELL_LOCKED && info.state != MW_CLASS_SPELL_DORMANT)
            continue;   // A learned spell that is no longer gated is in the spell map: known to the client as any spell (D206)
        SpellEntry entry;
        entry.spellId = learnedPair.first;
        entry.state = info.state == MW_CLASS_SPELL_UNLOCKED ? 0 : info.state == MW_CLASS_SPELL_LOCKED ? 1 : 2;
        entry.info = info;
        if (inGameForm && entry.state == 1)
            entry.state = 2;
        if (entry.state == 2)
        {
            // D210: listed with no class, no level and no rows (the client keeps it out of the spell book, W2)
            entry.info.slot = MAX_MW_CLASS_SLOTS;
            entry.info.rowLevel = 0;
        }
        if (info.state == MW_CLASS_SPELL_LOCKED && info.slot < MAX_MW_CLASS_SLOTS)
        {
            MWActiveClass const& slot = m_mwClassSet.slots[info.slot];
            entry.ownReached = _GetClassOwnLevelForSpells(slot, slot.realLevel) >= info.rowLevel;
        }
        entries.push_back(entry);
    }
    // To come (D95): only a Secondary can play below its own level
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    if (secondary.IsSet() && !inGameForm)
    {
        uint8 const gateLevel = GetClassSpellGateLevel(MW_CLASS_SLOT_SECONDARY);
        uint8 const ownLevel = _GetClassOwnLevelForSpells(secondary, secondary.realLevel);
        if (ownLevel > gateLevel)
        {
            for (auto const& spellPair : sMWClassMgr->GetAllClassSpellLevels())
            {
                if (HasLearnedClassSpell(spellPair.first) || !sMWClassMgr->IsGatedSpell(spellPair.first))
                    continue;
                for (MWClassSpellLevel const& row : spellPair.second)
                {
                    if (row.cls != secondary.cls || (row.flags & MW_CLASS_SPELL_LEVEL_AUTO) == 0 || (row.flags & MW_CLASS_SPELL_LEVEL_CONDITIONAL) != 0)
                        continue;
                    if (row.level > gateLevel && row.level <= ownLevel)
                    {
                        SpellEntry entry;
                        entry.spellId = spellPair.first;
                        entry.state = 3;
                        entry.info.state = MW_CLASS_SPELL_LOCKED;
                        entry.info.slot = MW_CLASS_SLOT_SECONDARY;
                        entry.info.rowLevel = row.level;
                        entry.info.gateLevel = gateLevel;
                        entry.ownReached = true;
                        entries.push_back(entry);
                    }
                }
            }
        }
    }
    std::sort(entries.begin(), entries.end(), [](SpellEntry const& a, SpellEntry const& b) { return a.spellId < b.spellId; });

    // The class list: the active classes first (Primary, Secondary, Bonus), then every other class a listed row names, in the order met
    std::vector<MWClassId> classes;
    auto classIndex = [&classes](MWClassId cls) -> uint8
    {
        for (std::size_t i = 0; i < classes.size(); ++i)
            if (classes[i] == cls)
                return uint8(i);
        if (classes.size() >= 0xFF)
            return 0xFF;
        classes.push_back(cls);
        return uint8(classes.size() - 1);
    };
    uint8 slotIndex[MAX_MW_CLASS_SLOTS];
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        slotIndex[i] = m_mwClassSet.slots[i].IsSet() ? classIndex(m_mwClassSet.slots[i].cls) : uint8(0xFF);
    for (SpellEntry const& entry : entries)
        if (entry.state != 2)
            if (std::vector<MWClassSpellLevel> const* rows = sMWClassMgr->GetClassSpellLevels(entry.spellId))
                for (MWClassSpellLevel const& row : *rows)
                    classIndex(row.cls);

    // A class's slot (the first that holds it) and its record
    auto classSlot = [this](MWClassId cls) -> uint8
    {
        for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
            if (m_mwClassSet.slots[i].IsSet() && m_mwClassSet.slots[i].cls == cls)
                return i;
        return MAX_MW_CLASS_SLOTS;
    };
    auto classRecord = [this](MWClassId cls) -> MWClassRecordRow const*
    {
        for (MWClassRecordRow const& row : m_mwClassSet.records)
            if (row.world == cls.world && row.classId == cls.id)
                return &row;
        return nullptr;
    };

    ByteBuffer classBlock;
    classBlock << uint8(classes.size());
    for (MWClassId const& cls : classes)
    {
        uint8 const slot = classSlot(cls);
        MWClassRecordRow const* record = classRecord(cls);
        uint8 flags = slot < MAX_MW_CLASS_SLOTS ? uint8(slot + 1) : 0;
        if (record)
            flags |= 0x04;
        uint8 realLevel = 0;
        uint8 level = 0;
        uint8 gateLevel = 0;
        if (slot < MAX_MW_CLASS_SLOTS)
        {
            realLevel = m_mwClassSet.slots[slot].realLevel;
            level = m_mwClassSet.slots[slot].level;
            gateLevel = GetClassSpellGateLevel(slot);
        }
        else if (record)
            realLevel = record->level;
        std::string name = sMWClassMgr->GetClassName(cls);
        if (name.size() > MW_CLASS_NAME_MAX_BYTES)
            name.resize(MW_CLASS_NAME_MAX_BYTES);
        classBlock << uint8(1 + 2 + 1 + 1 + 1 + 1 + name.size() + 1);
        classBlock << uint8(cls.world);
        classBlock << uint16(cls.id);
        classBlock << uint8(flags);
        classBlock << uint8(realLevel);
        classBlock << uint8(level);
        classBlock << uint8(gateLevel);
        classBlock << name;
    }

    // Whether a class has reached a row: an active class at its gate level, a held class that is not active at its own level
    auto reachedRow = [&](MWClassId cls, uint8 rowLevel) -> bool
    {
        uint8 const slot = classSlot(cls);
        if (slot < MAX_MW_CLASS_SLOTS)
            return GetClassSpellGateLevel(slot) >= rowLevel;
        if (MWClassRecordRow const* record = classRecord(cls))
            return std::max({ record->level, record->peakLevel, record->talentHoldLevel }) >= rowLevel;
        return false;
    };

    uint8 const rowSize = 3;
    ByteBuffer spellBlock;
    spellBlock << uint16(entries.size());
    spellBlock << uint8(rowSize);
    for (SpellEntry const& entry : entries)
    {
        std::vector<MWClassSpellLevel> const* rows = entry.state != 2 ? sMWClassMgr->GetClassSpellLevels(entry.spellId) : nullptr;
        uint8 const rowCount = rows ? uint8(std::min<std::size_t>(rows->size(), 40)) : 0;
        spellBlock << uint8(4 + 1 + 1 + 1 + 1 + 1 + rowCount * rowSize);
        spellBlock << uint32(entry.spellId);
        spellBlock << uint8(entry.state);
        spellBlock << uint8(entry.info.slot < MAX_MW_CLASS_SLOTS ? slotIndex[entry.info.slot] : 0xFF);
        spellBlock << uint8(entry.info.rowLevel);
        spellBlock << uint8((entry.state == 1 || entry.state == 3) && entry.ownReached ? 0x01 : 0x00);
        spellBlock << uint8(rowCount);
        for (uint8 i = 0; i < rowCount; ++i)
        {
            MWClassSpellLevel const& row = (*rows)[i];
            uint8 rowFlags = 0;
            if (reachedRow(row.cls, row.level))
                rowFlags |= 0x01;
            if ((row.flags & MW_CLASS_SPELL_LEVEL_AUTO) != 0)
                rowFlags |= 0x02;
            spellBlock << uint8(classIndex(row.cls));
            spellBlock << uint8(row.level);
            spellBlock << uint8(rowFlags);
        }
    }

    data << uint8(MW_CLASS_SPELLS_PACKET_VERSION);
    data << uint32(classBlock.size());
    data.append(classBlock);
    data << uint32(spellBlock.size());
    data.append(spellBlock);
}

void Player::SendClassSpells(bool force)
{
    if (!IsClassSpellGateOn() || !GetSession())
        return;
    // The login and the class switch send it themselves (force), before the spell list
    if (!force && (!IsInWorld() || IsProfileSwapReloading() || GetSession()->PlayerLoading()))
        return;

    WorldPacket data(SMSG_MW_CLASS_SPELLS, 64);
    BuildClassSpellsPacket(data);
    std::vector<uint8> bytes(data.contents(), data.contents() + data.size());
    // A character with nothing learned and nothing to come gets no packet it did not get before (a plain WoW character never gets one); one that was
    // told of spells is told when they go.  The spell count sits after the version, the class block and its size, and the spell block's size
    bool empty = true;
    if (bytes.size() >= 5)
    {
        uint32 const classBlockSize = uint32(bytes[1]) | (uint32(bytes[2]) << 8) | (uint32(bytes[3]) << 16) | (uint32(bytes[4]) << 24);
        std::size_t const countPos = std::size_t(1) + 4 + classBlockSize + 4;
        empty = countPos + 1 < bytes.size() && bytes[countPos] == 0 && bytes[countPos + 1] == 0;
    }
    if (empty && !m_mwClassSpellsSent)
        return;
    if (!force && m_mwClassSpellsSent && bytes == m_mwLastClassSpellsPacket)
        return;
    SendDirectMessage(&data);
    m_mwLastClassSpellsPacket = bytes;
    m_mwClassSpellsSent = true;
    // MW-DEV 75a (PLAN-75a section 3 "Marks"): 0x541 changed, so the locked spells SMSG_MW_SPELL_OWNERS lists may have too (at the next update)
    MarkSpellOwnersChanged();

    LOG_INFO("server.mwclass", "Player::SendClassSpells: player {} ({}) sent SMSG_MW_CLASS_SPELLS, {} bytes", GetName(), GetGUID().GetCounter(), uint32(bytes.size()));
    if (!sLog->ShouldLog("server.mwclass", LogLevel::LOG_LEVEL_DEBUG))
        return;
    std::string hex;
    for (std::size_t i = 0; i < bytes.size() && i < 4096; ++i)
        hex += Acore::StringFormat("{:02X}", uint32(bytes[i]));
    // The bytes at DEBUG only (Logger.server.mwclass=1 in the environment's configuration to read them): a line of up to 8 KB at every login otherwise
    LOG_DEBUG("server.mwclass", "Player::SendClassSpells: player {} ({}) sent SMSG_MW_CLASS_SPELLS, {} bytes{}: {}", GetName(), GetGUID().GetCounter(), uint32(bytes.size()),
        bytes.size() > 4096 ? " (the first 4096 shown)" : "", hex);
}

// MW-DEV 36-X4 (research 36 D1735): a module's pet of this player for the Meta mechanics.  Only a creature this player summoned or owns is asked about;
// each world handler answers for its own (mod-rowow, mod-cityofheroes); a core pet is not a module pet
bool Player::IsModulePet(Creature const* creature) const
{
    if (!creature)
        return false;
    bool const ours = creature->GetOwnerGUID() == GetGUID() || creature->GetCreatorGUID() == GetGUID()
        || (creature->IsSummon() && creature->ToTempSummon()->GetSummonerGUID() == GetGUID());
    if (!ours)
        return false;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
            if (handler->IsModulePet(this, creature))
                return true;
    return false;
}

// MW-DEV 36-X4 (D1734): called by Shadow Exchange after the core auras moved; every world handler moves its own enemy-applied effects
void Player::MoveModuleEnemyEffectsToPet(Unit* pet)
{
    if (!pet)
        return;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(world))
            handler->MoveEnemyEffectsToPet(this, pet);
}
