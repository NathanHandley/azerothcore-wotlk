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
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>

// MergedWorlds class system: the class set a Player holds (MWClasses.h; MWDevNotes\DESIGN.md section 4, appendix A).  Stage 2a: the Primary is
// the WoW class of the class byte, the Bonus comes from the registered bonus rules, and every slot plays at the character's level.  Stage 3a-2:
// the record (mw_character) is the truth for the Secondary; mod-everquest puts its legacy secondary EverQuest class on only a character that
// had no mw_character row, and the class switch engine (PlayerClassSwitch.cpp) changes it.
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

    classSet.loaded = true;
    classSet.ownLevel = GetLevel();
    _RecomputeClassSet();
    classSet.lastSentLevel = classSet.ownLevel;
}

// The level the class set's slots play at until stage 3b: the character's own.  In a game identity form (RO, CoH: the character cannot use
// its class abilities, OnPlayerCanUseClassAbilities) the unit's level is the form's, so the last own level is kept; the forms set their flag
// before they change the level going in and clear it before they put it back going out (TODO T14)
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

    uint8 level = _GetClassSetLevel();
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
        slot.realLevel = level;
        slot.level = level;

        // Only a real WoW class counts as an active WoW class: a stand-in byte never does (DESIGN.md 4.5)
        if (slot.cls.world == MW_WORLD_AZEROTH && slot.cls.id > 0 && slot.cls.id <= 32)
            classSet.activeWowClassMask |= 1u << (slot.cls.id - 1);
        if (slot.info)
            classSet.activePowerMask |= slot.info->PowerMask;
        if (slot.cls.world < 32)
            classSet.activeWorldMask |= 1u << slot.cls.world;
    }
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

    uint8 level = _GetClassSetLevel();
    for (MWActiveClass& slot : m_mwClassSet.slots)
    {
        if (!slot.IsSet())
            continue;
        slot.realLevel = level;
        slot.level = level;
    }

    if (IsInWorld() && m_mwClassSet.lastSentLevel != level)
        SendClassSet();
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
    m_mwClassSet.lastSentLevel = m_mwClassSet.ownLevel;
}

// mw_character as memory holds it, and a mw_character_class row for an active class that has none, made from what `characters` holds (the
// first login after the rewrite, or a class taken on in the world: a class switch's own save and swap have already committed by then, so the
// row holds the class's real values).  A row that is there is left as it is; the next save brings it up to date.  Its own transaction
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

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER);
        stmt->SetData(0, slot->cls.world);
        stmt->SetData(1, slot->key);
        stmt->SetData(2, slot->cls.id);
        stmt->SetData(3, createdAt);
        stmt->SetData(4, lowGuid);
        trans->Append(stmt);

        bool known = false;
        for (MWClassRecordRow& row : classSet.records)
        {
            if (row.world == slot->cls.world && row.key == slot->key)
            {
                row.classId = slot->cls.id;
                known = true;
            }
        }
        if (!known)
        {
            MWClassRecordRow row;
            row.world = slot->cls.world;
            row.key = slot->key;
            row.classId = slot->cls.id;
            row.level = GetLevel();
            row.xp = GetUInt32Value(PLAYER_XP);
            classSet.records.push_back(row);
        }
    }

    CharacterDatabase.CommitTransaction(trans);
    classSet.dirty = false;
}

// In SaveToDB's transaction (from _SaveCharacter, with the values `characters` gets: a game identity form saves the character's own):
// mw_character when it changed, the Primary's row with every value mirrored, the Secondary's with its level and experience mirrored (unless it
// was imported, stage 3a-3: then they stay its pre-rewrite profile's)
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

        stmt = CharacterDatabase.GetPreparedStatement(slot == &primary ? CHAR_UPS_MW_CHARACTER_CLASS : CHAR_UPS_MW_CHARACTER_CLASS_LEVEL);
        uint8 index = 0;
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, slot->cls.world);
        stmt->SetData(index++, slot->key);
        stmt->SetData(index++, slot->cls.id);
        stmt->SetData(index++, saveValues.Level);
        stmt->SetData(index++, saveValues.XP);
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
        trans->Append(stmt);

        bool known = false;
        for (MWClassRecordRow& row : classSet.records)
        {
            if (row.world == slot->cls.world && row.key == slot->key)
            {
                row.classId = slot->cls.id;
                // As the statement does: an imported Secondary keeps its profile's level and experience (stage 3a-3; stage 3b gives every
                // class its own)
                if (slot == &primary || (row.flags & MW_CHARACTER_CLASS_FLAG_IMPORTED) == 0)
                {
                    row.level = saveValues.Level;
                    row.xp = saveValues.XP;
                }
                known = true;
            }
        }
        if (!known)
        {
            MWClassRecordRow row;
            row.world = slot->cls.world;
            row.key = slot->key;
            row.classId = slot->cls.id;
            row.level = saveValues.Level;
            row.xp = saveValues.XP;
            classSet.records.push_back(row);
        }
    }
}
