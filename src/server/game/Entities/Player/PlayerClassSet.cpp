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

#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"
#include "QueryResult.h"
#include "RBAC.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "ObjectMgr.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>

// MergedWorlds class system: the class set a Player holds (MWClasses.h; MWDevNotes\DESIGN.md section 4, appendix A).  Stage 2a: the Primary is
// the WoW class of the class byte, the Bonus comes from the registered bonus rules, and every slot plays at the character's level.  Stage 3a-2:
// the record (mw_character) is the truth for the Secondary; mod-everquest puts its legacy secondary EverQuest class on only a character that
// had no mw_character row, and the class switch engine (PlayerClassSwitch.cpp) changes it.  Stage 3b-1 (DESIGN.md 4.4, B.5): each class has
// its own level.  The Primary's record mirrors the character's level and experience at every save (kill and quest experience, level-ups,
// death loss and .levelup are the Primary's); a Secondary's record keeps its own, raised only by GiveClassXP (the secondary experience pool,
// D13) and saved as memory holds it; a Secondary plays at min(its own level, the Primary's) and the Bonus at the Primary's.  An effective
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

uint32 Player::GetClassFreeTalentPoints(uint8 slot) const
{
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return GetFreeTalentPoints();
    if (slot != MW_CLASS_SLOT_SECONDARY || !HasWowSecondaryForTalents())
        return 0;
    uint32 const allowance = CalculateTalentsPoints(MW_CLASS_SLOT_SECONDARY);
    return allowance > m_mwSecondaryUsedTalentCount ? allowance - m_mwSecondaryUsedTalentCount : 0;
}

// Stage 5 (chunk 5.3, research 10 section 5.3 item 4): the Secondary's half of InitTalentForLevel.  Over its allowance, the Secondary's talents of
// the active spec alone are reset (no price), unless the account may keep more talents than allowed (the RBAC permission the stock check
// honours; its free points then read 0).  A Secondary whose real level is not known (0) is never reset.  Runs wherever InitTalentForLevel does
// (login, the switch's reload, a level change, a spec change, a quest's talent reward) and when the Secondary's own level changes (GiveClassXP)
void Player::_InitSecondaryTalentsForLevel()
{
    if (!HasWowSecondaryForTalents())
    {
        m_mwSecondaryUsedTalentCount = 0;
        return;
    }
    if (GetClassRealLevel(MW_CLASS_SLOT_SECONDARY) != 0 && m_mwSecondaryUsedTalentCount > CalculateTalentsPoints(MW_CLASS_SLOT_SECONDARY)
        && !GetSession()->HasPermission(rbac::RBAC_PERM_SKIP_CHECK_MORE_TALENTS_THAN_ALLOWED))
    {
        LOG_INFO("server.mwclass", "Player::_InitSecondaryTalentsForLevel: player {} ({}) Secondary {} (real level {}) has {} talent points spent of {} allowed; its talents of spec {} are reset",
            GetName(), GetGUID().GetCounter(), sMWClassMgr->GetClassName(GetSecondaryClass().cls), uint32(GetClassRealLevel(MW_CLASS_SLOT_SECONDARY)), m_mwSecondaryUsedTalentCount,
            CalculateTalentsPoints(MW_CLASS_SLOT_SECONDARY), uint32(GetActiveSpec()));
        resetTalents(true, uint8(1u << MW_CLASS_SLOT_SECONDARY));
    }
    _SendClassSetIfTalentPointsChanged();
}

// The class set carries each slot's free talent points (version 3).  It is sent again here only when the Secondary's number changed, so a
// character with one WoW class (whose Secondary number is always 0) gets no packet it did not get before; the Primary's own number reaches the
// client through PLAYER_CHARACTER_POINTS1 and SMSG_TALENTS_INFO as stock.  Not while loading or reloading: the login and the class switch send
// the set themselves once they are done
void Player::_SendClassSetIfTalentPointsChanged()
{
    if (!m_mwClassSet.loaded || !IsInWorld() || IsProfileSwapReloading() || !GetSession() || GetSession()->PlayerLoading())
        return;
    if (m_mwClassSet.lastSentFreeTalentPoints[MW_CLASS_SLOT_SECONDARY] != GetClassFreeTalentPoints(MW_CLASS_SLOT_SECONDARY))
        SendClassSet();
}

// Stage 5 (chunk 5.3, D59): the INTERIM glyph rule (Player.h).  The class of a glyph is its item's AllowableClass: research 10 section 12 asked
// whether glyph spells are owned by a class; read for this chunk from the env's data (scratch\s53\glyphcheck.py): neither the glyph items' spells
// nor the glyph auras (GlyphProperties.SpellId) are on any SkillLineAbility row, so the ownership classifier owns none of them, and the aura's
// spell family is not the class's for 9 of the 353 glyph items (three custom items share one aura across three classes), while every class
// glyph item names exactly one class.  So: the cast item's AllowableClass, else (a GM's .cast of the glyph spell) the union over the glyph
// items that apply this glyph, built once from the item store (frozen after startup; a function-local static is built once, safely, whichever
// map thread asks first).  CHUNK 5.3b replaces this with a glyph page per WoW class
bool Player::CanApplyGlyphForClasses(uint32 glyphId, Item const* castItem) const
{
    uint8 const classByte = getClass();
    uint32 const primaryBit = (classByte > 0 && classByte <= 32) ? (1u << (classByte - 1)) : 0u;
    // One WoW class (or none beside a stand-in): the stock rules alone
    if ((GetWowClassRuleMask() & ~primaryBit) == 0)
        return true;

    uint32 classMask = 0;
    if (castItem && castItem->GetTemplate())
        classMask = uint32(castItem->GetTemplate()->AllowableClass);
    else
    {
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
        if (itr != glyphClassMasks.end())
            classMask = itr->second;
    }

    // No item names it, or it is for every class: allowed
    if ((classMask & CLASSMASK_ALL_PLAYABLE) == 0 || (classMask & CLASSMASK_ALL_PLAYABLE) == CLASSMASK_ALL_PLAYABLE)
        return true;
    return IsPrimaryWowClass(classByte) && (classMask & primaryBit) != 0;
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
    _RecomputeClassSet();
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        classSet.lastSentRealLevels[i] = classSet.slots[i].realLevel;
        classSet.lastSentLevels[i] = classSet.slots[i].level;
    }
}

// The Primary's own level: the character's.  In a game identity form (RO, CoH: the character cannot use its class abilities,
// OnPlayerCanUseClassAbilities) the unit's level is the form's, so the last own level is kept; the forms set their flag before they change the
// level going in and clear it before they put it back going out (TODO T14)
uint8 Player::_GetClassSetLevel()
{
    if (m_mwClassSet.ownLevel == 0 || sScriptMgr->OnPlayerCanUseClassAbilities(this))
        m_mwClassSet.ownLevel = GetLevel();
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

    _RecomputeClassLevels();
    _UpdateActivePowers();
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
    // The maxima follow at once: a power the form does not have clamps to 0 now, and the module puts back the values it saved after it cleared
    // the mask; the form's own index from 8 gets its maximum (its module's hook), and the one of the form left clamps to 0.  The displayed
    // power is the module's to set
    if (CanModifyStats())
        UpdateAllMaxPowers();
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
    SetCreateMana(GetClassBaseMana(_GetClassSetLevel()));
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

// Each slot's real and effective level (MWActiveClass; DESIGN.md 4.4).  The Primary plays at its own level (stage 3b-2 adds the world clamp),
// the Secondary at min(its record's level, the Primary's), the Bonus (no record, D5) at the Primary's.  A Secondary with no row in memory yet
// is one the stage 2 bootstrap is about to write from the character's values, so it has the character's level until then.  True when any
// level changed
bool Player::_RecomputeClassLevels()
{
    MWClassSet& classSet = m_mwClassSet;
    uint8 primaryLevel = _GetClassSetLevel();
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
                level = std::min(realLevel, primaryLevel);
            }
            else
            {
                realLevel = primaryLevel;
                level = primaryLevel;
            }
        }
        if (slot.realLevel != realLevel || slot.level != level)
            changed = true;
        slot.realLevel = realLevel;
        slot.level = level;
    }
    return changed;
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
    uint32 maxLevel = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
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
    bool const deathKnight = cls.world == MW_WORLD_AZEROTH && cls.id == CLASS_DEATH_KNIGHT;
    uint32 startLevel = deathKnight ? sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL) : sWorld->getIntConfig(CONFIG_START_PLAYER_LEVEL);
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
        row.level = _GetClassSetLevel();
        row.xp = GetUInt32Value(PLAYER_XP);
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
// PLAYER_NEXT_LEVEL_XP is for the character
uint32 Player::GiveClassXP(uint8 slot, uint32 xp)
{
    // The Primary's experience is the character's (Player::GiveXP); the Bonus has no record
    if (!m_mwClassSet.loaded || slot != MW_CLASS_SLOT_SECONDARY || xp == 0)
        return 0;
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    if (!active.IsSet())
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
    LOG_INFO("server.mwclass", "Player::GiveClassXP: player {} ({}) class ({}, {}) took {} of {} xp: level {} -> {}, xp {}", GetName(), GetGUID().GetCounter(),
        uint32(active.cls.world), active.key, taken, xp, uint32(oldLevel), uint32(level), levelXP);

    _RecomputeClassLevels();
    // Stage 5 (chunk 5.2, D58): a WoW Secondary's level can be the one its base mana is read at (GetClassBaseMana), so the pool follows it now as a
    // relog would give it.  An EverQuest Secondary's level never is: nothing is recomputed for it, as before.  Stage 5 (chunk 5.3, D53): its
    // talent allowance follows its own level (the free points the class set below carries; an automatic reset when it is over, which a level
    // gained never makes)
    if (level != oldLevel && active.cls.world == MW_WORLD_AZEROTH)
    {
        _UpdateActivePowers();
        _InitSecondaryTalentsForLevel();
    }
    if (IsInWorld())
        SendClassSet();
    if (level != oldLevel)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(active.cls.world))
            handler->OnClassLevelChanged(this, slot, active.cls, oldLevel);
    return taken;
}

void Player::SetClassTalentHoldLevel(uint8 level)
{
    if (!m_mwClassSet.loaded || m_mwClassSet.talentHoldLevel == level)
        return;
    m_mwClassSet.talentHoldLevel = level;
    // While loading, LoadFromDB writes it with mw_character at its end (_PersistClassSetNow), so a carry-over and its flag commit together.  In
    // the world the record's next save writes it, in the same transaction as the level it was set for
    if (!IsInWorld())
        m_mwClassSet.dirty = true;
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

    // Stage 5 (chunk 5.1, D52): the runes follow the Death Knight's being active.  Only on a flip: a change that leaves it as it was (a role, an
    // alignment, an EverQuest Secondary) must not reset a Death Knight's rune cooldowns and conversions.  No setter changes it before chunk 5.4
    if (HasRunes() != m_runesActive)
        InitRunes();

    // In the world the change is written at once, so the record never waits on the next save; while loading, LoadFromDB writes it at its end.
    // A character whose database is ahead of it (a profile swap that could not be loaded) writes nothing: its next login rebuilds the set
    if (IsInWorld())
    {
        if (!_profileSwapSaveBlocked)
            _PersistClassSetNow();
        SendClassSet();
    }

    sScriptMgr->OnPlayerClassSetChanged(this);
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
    return sMWClassMgr->GetClassClosedReasons(cls, GetNativeGender(), m_mwClassSet.alignment, m_mwClassSet.role, m_mwClassSet.secondaryRole);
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
    return sMWClassMgr->GetClassClosedReasons(cls, GetNativeGender(), request.alignment, request.role, request.secondaryRole);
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

    _RecomputeClassLevels();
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

// SMSG_MW_CLASS_SET (E:\MW\SHARED.md section 3), read by the client as written here, little endian:
//   uint8 version (2), uint8 role (the primary role), uint8 alignment, uint8 slotCount (3), then per slot (Primary, Secondary, Bonus):
//   uint8 world (0xFF: empty, the rest still written as zeros and an empty name), uint16 classId, uint32 classKey, uint8 realLevel,
//   uint8 level (effective, never above realLevel), uint32 flags (0), cstring name (mw_class.name, at most 127 bytes);
//   then, since version 2 (stage 2b), uint8 secondaryRole;
//   then, since version 3 (stage 5 chunk 5.3), per slot (Primary, Secondary, Bonus) uint32 freeTalentPoints: the free talent points of the slot's
//   WoW class (Player::GetClassFreeTalentPoints; 0 for an empty slot or a class of another world).  The Primary's is its value when the set was
//   sent: the client keeps reading the Primary's from PLAYER_CHARACTER_POINTS1 and SMSG_TALENTS_INFO, which are always current; the set is sent
//   again whenever the Secondary's changes
// A later field goes after all the slots, never inside one.  The client reads the fields of the versions it knows and leaves the rest unread
void Player::SendClassSet()
{
    if (!m_mwClassSet.loaded || !GetSession())
        return;

    WorldPacket data(SMSG_MW_CLASS_SET, 5 + MAX_MW_CLASS_SLOTS * 36);
    data << uint8(MW_CLASS_SET_PACKET_VERSION);
    data << uint8(m_mwClassSet.role);
    data << uint8(m_mwClassSet.alignment);
    data << uint8(MAX_MW_CLASS_SLOTS);
    for (MWActiveClass const& slot : m_mwClassSet.slots)
    {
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
        data << uint32(0);
        data << name;
    }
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

    // Stage 5 (chunk 5.5c): what a change of the set moved between the stock spell modifier sums and a family's.  The set is sent at the login
    // (after SMSG_LOGIN_VERIFY_WORLD: every family sum is sent again there, whatever went before it) and at the end of a class switch
    SyncSpellModsWithClient(GetSession()->PlayerLoading());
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

    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    MWClassSet& classSet = m_mwClassSet;
    MWActiveClass const& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass const& secondary = classSet.slots[MW_CLASS_SLOT_SECONDARY];

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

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

    CharacterDatabase.CommitTransaction(trans);
    classSet.dirty = false;
    _RecomputeClassLevels();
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
            row.level = saveValues.Level;
            row.xp = saveValues.XP;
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
        trans->Append(stmt);
    }
}
