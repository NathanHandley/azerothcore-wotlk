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
#include "GameTime.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "ObjectMgr.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>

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

namespace
{
    uint32 GetClassRecordCreationTime()
    {
        return uint32(GameTime::GetGameTime().count());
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

// Reads mw_character and mw_character_class.  A character with no mw_character row (every character on its first login after the rewrite)
// gets one made here in memory from its legacy classes (DESIGN.md 4.6): Primary = the WoW class, no role or alignment, flagged as made from
// legacy.  The Secondary is the legacy module's: mod-everquest puts its current secondary class on in OnPlayerLoadFromDB, right after this.
// The new rows are written at the end of LoadFromDB (_PersistClassSetNow), in their own transaction
void Player::_LoadClassSet(PreparedQueryResult characterResult, PreparedQueryResult classesResult)
{
    MWClassSet& classSet = m_mwClassSet;
    classSet = MWClassSet();

    uint8 wowClass = getClass();
    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();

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
            classSet.records.push_back(row);
        } while (classesResult->NextRow());
    }

    // Stage 2a: the Primary is always the class byte's WoW class (the byte is not changed by this stage)
    MWActiveClass& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    primary.cls = MWClassId(MW_WORLD_AZEROTH, wowClass);
    primary.key = wowClass;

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

        if (classSet.role >= MAX_MW_ROLES)
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had role {} in mw_character, which is not a role. It is unset", lowGuid, classSet.role);
            classSet.role = MW_ROLE_UNSET;
            classSet.dirty = true;
        }
        if (classSet.alignment >= MAX_MW_ALIGNMENTS)
        {
            LOG_INFO("entities.player.loading", "Player::_LoadClassSet: player {} had alignment {} in mw_character, which is not an alignment. It is unset", lowGuid, classSet.alignment);
            classSet.alignment = MW_ALIGNMENT_UNSET;
            classSet.dirty = true;
        }

        // A class byte changed outside the class system (a GM class change) moves the Primary with it
        if (primaryWorld != MW_WORLD_AZEROTH || primaryKey != wowClass)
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
        if (slot.info)
            classSet.activePowerMask |= slot.info->PowerMask;
        if (slot.cls.world < 32)
            classSet.activeWorldMask |= 1u << slot.cls.world;
    }

    _RecomputeClassLevels();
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

uint8 Player::GetNewClassStartLevel() const
{
    uint32 startLevel = getClass() == CLASS_DEATH_KNIGHT ? sWorld->getIntConfig(CONFIG_START_HEROIC_PLAYER_LEVEL) : sWorld->getIntConfig(CONFIG_START_PLAYER_LEVEL);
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
        row.level = GetNewClassStartLevel();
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

void Player::SetRole(uint8 role)
{
    if (!m_mwClassSet.loaded || role >= MAX_MW_ROLES || m_mwClassSet.role == role)
        return;
    m_mwClassSet.role = role;
    _OnClassSetChanged();
}

void Player::SetAlignment(uint8 alignment)
{
    if (!m_mwClassSet.loaded || alignment >= MAX_MW_ALIGNMENTS || m_mwClassSet.alignment == alignment)
        return;
    m_mwClassSet.alignment = alignment;
    _OnClassSetChanged();
}

void Player::UpdateClassSetLevels()
{
    if (!m_mwClassSet.loaded)
        return;

    _RecomputeClassLevels();
    if (!IsInWorld())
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
//   uint8 version (1), uint8 role, uint8 alignment, uint8 slotCount (3), then per slot (Primary, Secondary, Bonus):
//   uint8 world (0xFF: empty, the rest still written as zeros and an empty name), uint16 classId, uint32 classKey, uint8 realLevel,
//   uint8 level (effective, never above realLevel), uint32 flags (0), cstring name (mw_class.name, at most 127 bytes)
// A later field goes after all the slots, never inside one
void Player::SendClassSet()
{
    if (!m_mwClassSet.loaded || !GetSession())
        return;

    WorldPacket data(SMSG_MW_CLASS_SET, 4 + MAX_MW_CLASS_SLOTS * 32);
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
    SendDirectMessage(&data);
    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
    {
        m_mwClassSet.lastSentRealLevels[i] = m_mwClassSet.slots[i].realLevel;
        m_mwClassSet.lastSentLevels[i] = m_mwClassSet.slots[i].level;
    }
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
            stmt->SetData(4, GetNewClassStartLevel());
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
