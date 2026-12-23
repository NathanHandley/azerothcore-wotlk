/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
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

// MW-DEV 68a (MWDevNotes research 22 sections 5.1-5.3; E:\MW\mw-dev2\scratch\lane\67a68a\PLAN-67a68a.md Rev 2 section 3): the class book
// (SMSG_MW_CLASS_BOOK 0x559), the switch result (SMSG_MW_CLASS_SWITCH_RESULT 0x55A), the saved pairs (CMSG_MW_CLASS_PAIR 0x55B,
// mw_character_saved_pair) and the prepared pairs (CMSG_MW_CLASS_SWITCH for another place: a mw_character_world_set row written at once).
// Thread: the player's own, or the world thread while the maps are idle (0x54B and 0x55B are PROCESS_THREADUNSAFE).  The book's module hook
// (OnPlayerBuildClassBook) reads memory only

#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <utf8.h>

namespace
{
    // As 67a's set names (Lane Core S1): 1 to 16 UTF-8 characters, no '|', no control byte, not only spaces
    bool IsValidSavedPairName(std::string const& name)
    {
        if (name.empty() || name.find('|') != std::string::npos || !utf8::is_valid(name.begin(), name.end()))
            return false;
        for (char c : name)
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) == 0x7F)
                return false;
        if (utf8::distance(name.begin(), name.end()) > MW_SAVED_PAIR_NAME_MAX)
            return false;
        return name.find_first_not_of(' ') != std::string::npos;
    }

    void SetReason(std::string* reason, std::string const& text)
    {
        if (reason)
            *reason = text;
    }

    void WriteClass(WorldPacket& data, MWClassId cls)
    {
        data << uint8(cls.IsSet() ? cls.world : uint8(MW_CLASS_WORLD_NONE)) << uint16(cls.IsSet() ? cls.id : uint16(0));
    }
}

// The book's data.  held: every class record, in the records' order, capped at MW_CLASS_BOOK_HELD_MAX; the module fills stage, waiting and setAside.
// T1374: setAside goes out behind held in the same list, so the two together keep the cap (the client drops a book past it); a class with a record, one
// named twice and one the server doesn't know are taken out
void Player::BuildClassBook(MWClassBook& book) const
{
    book.held.clear();
    book.waiting.clear();
    book.setAside.clear();
    for (MWClassRecordRow const& row : m_mwClassSet.records)
    {
        if (book.held.size() >= MW_CLASS_BOOK_HELD_MAX)
            break;
        MWClassBook::Held held;
        held.world = row.world;
        held.classId = row.classId;
        held.key = row.key;
        book.held.push_back(held);
    }
    std::size_t const heldCount = book.held.size();
    sScriptMgr->OnPlayerBuildClassBook(const_cast<Player*>(this), book);
    // The module fills stages and waiting only: what it added to held, or removed, is not sent (the core's rows are the truth)
    if (book.held.size() != heldCount)
    {
        LOG_ERROR("server.mwclass", "Player::BuildClassBook: player {} ({}): a module changed the held list ({} -> {} rows); only the core's rows are sent",
            GetName(), GetGUID().GetCounter(), uint32(heldCount), uint32(book.held.size()));
        book.held.resize(heldCount);
    }
    std::vector<MWClassBook::SetAside> setAside;
    for (MWClassBook::SetAside const& entry : book.setAside)
    {
        if (book.held.size() + setAside.size() >= MW_CLASS_BOOK_HELD_MAX)
            break;
        bool const named = std::any_of(setAside.begin(), setAside.end(), [&entry](MWClassBook::SetAside const& other) { return other.world == entry.world && other.key == entry.key; });
        if (!named && !GetClassRecord(entry.world, entry.key) && sMWClassMgr->GetClassInfo(entry.world, entry.classId))
            setAside.push_back(entry);
    }
    book.setAside.swap(setAside);
    if (book.waiting.size() > MW_CLASS_BOOK_WAITING_MAX)
        book.waiting.resize(MW_CLASS_BOOK_WAITING_MAX);
    // Lane Core N1: a module's name is capped at 32 bytes, cut on a UTF-8 character boundary, so 0x559 stays bounded
    for (MWClassBook::Waiting& waiting : book.waiting)
    {
        if (waiting.name.size() <= 32)
            continue;
        std::size_t cut = 32;
        while (cut > 0 && (static_cast<unsigned char>(waiting.name[cut]) & 0xC0) == 0x80)
            --cut;
        waiting.name.resize(cut);
    }
}

void Player::SendClassBook()
{
    if (!m_mwClassSet.loaded || !GetSession())
        return;

    MWClassBook book;
    BuildClassBook(book);

    uint8 const hereWorld = IsInWorld() ? MapWorlds::GetWorldOfMap(GetMapId()) : uint8(MW_WORLD_AZEROTH);
    WorldPacket data(SMSG_MW_CLASS_BOOK, 8 + (book.held.size() + book.setAside.size()) * 22 + MW_SAVED_PAIRS_MAX * 24 + m_mwClassSet.worldSets.size() * 8);
    data << uint8(MW_CLASS_BOOK_PACKET_VERSION);
    data << uint8(sMWClassMgr->GetPlayerRequestLevel(hereWorld));     // Δ2: the level of the world stood on
    data << uint8(0xFF);                                                // Δ1: every Secondary unlocked

    data << uint16(book.held.size() + book.setAside.size());
    for (std::size_t i = 0; i < book.held.size(); ++i)
    {
        MWClassBook::Held const& held = book.held[i];
        MWClassRecordRow const& row = m_mwClassSet.records[i];
        uint8 flags = 0;
        if (row.flags & MW_CHARACTER_CLASS_FLAG_NATIVE)
            flags |= 0x01;
        if (row.flags & MW_CHARACTER_CLASS_FLAG_IMPORTED)
            flags |= 0x02;
        if (IsClassRecordDormant(row))
            flags |= 0x04;
        bool primary = false;
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        {
            MWActiveClass const& active = m_mwClassSet.slots[slot];
            if (active.IsSet() && active.cls.world == row.world && active.key == row.key)
            {
                flags |= uint8(0x10 << slot);
                primary = primary || slot == MW_CLASS_SLOT_PRIMARY;
            }
        }
        // Experience, as the Progression summary's (CORE-QUEUE 8c, PlayerProgression.cpp): a class whose world owns its progress shows its record's
        // experience and no bar (0); the seated Primary on the stock curve shows the live bar below its top level; any other class on the stock curve
        // its record's experience and the stock level table below its top level
        MWClassId const cls(row.world, row.classId);
        uint32 top = std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), Player::GetClassMaxLevel(cls));
        if (primary)
            if (uint32 trialLevelCap = sWorld->getIntConfig(CONFIG_TRIAL_LEVEL_CAP))
                if (GetSession() && GetSession()->IsTrialAccount())
                    top = std::min(top, trialLevelCap);
        uint32 xp = row.xp;
        uint32 xpNext = 0;
        if (!sMWClassMgr->IsClassProgressOwnedByWorld(cls))
        {
            if (primary && IsInWorld())
            {
                if (IsLevelStockProgress() && GetLevel() < top)
                {
                    xp = GetUInt32Value(PLAYER_XP);
                    xpNext = GetUInt32Value(PLAYER_NEXT_LEVEL_XP);
                }
            }
            else if (row.level < top)
                xpNext = sObjectMgr->GetXPForLevel(row.level);
        }
        data << uint8(row.world) << uint16(row.classId) << uint32(row.key) << uint8(row.level) << uint8(std::max(row.peakLevel, row.level))
             << uint8(flags) << uint8(held.stage) << uint32(xp) << uint32(xpNext);
    }
    // T1374: the classes set aside without a record, with the level they come back with.  No native or imported flag; dormant, the Bonus's slot flag
    // (a Bonus needs no record: D5) and the experience bar as for a record
    for (MWClassBook::SetAside const& entry : book.setAside)
    {
        MWClassId const cls(entry.world, entry.classId);
        uint32 const top = std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), Player::GetClassMaxLevel(cls));
        uint8 flags = HasClassMatrixAttributes() && !IsClassOpen(cls) ? 0x04 : 0;
        MWActiveClass const& bonus = m_mwClassSet.slots[MW_CLASS_SLOT_BONUS];
        if (bonus.IsSet() && bonus.cls == cls && bonus.key == entry.key)
            flags |= uint8(0x10 << MW_CLASS_SLOT_BONUS);
        uint32 xpNext = 0;
        if (!sMWClassMgr->IsClassProgressOwnedByWorld(cls) && entry.level < top)
            xpNext = sObjectMgr->GetXPForLevel(entry.level);
        data << uint8(entry.world) << uint16(entry.classId) << uint32(entry.key) << uint8(entry.level) << uint8(entry.level) << uint8(flags) << uint8(0)
             << uint32(entry.xp) << uint32(xpNext);
    }

    uint8 pairCount = 0;
    for (MWSavedPair const& pair : m_mwSavedPairs)
        pairCount += pair.used ? 1 : 0;
    data << uint8(pairCount);
    for (uint8 i = 0; i < MW_SAVED_PAIRS_MAX; ++i)
    {
        MWSavedPair const& pair = m_mwSavedPairs[i];
        if (!pair.used)
            continue;
        data << uint8(i) << pair.name;
        WriteClass(data, pair.primary);
        WriteClass(data, pair.secondary);
    }

    // Every remembered set (the border's and the player's prepared ones alike), keyed by the setup key (Norrath's under Azeroth)
    uint8 const preparedCount = uint8(std::min<std::size_t>(m_mwClassSet.worldSets.size(), MW_CLASS_BOOK_PREPARED_MAX));
    data << uint8(preparedCount);
    for (uint8 i = 0; i < preparedCount; ++i)
    {
        MWWorldSetRow const& row = m_mwClassSet.worldSets[i];
        data << uint8(row.world) << uint8(row.plane);
        WriteClass(data, row.primary);
        WriteClass(data, row.secondary);
    }

    data << uint8(book.waiting.size());
    for (MWClassBook::Waiting const& waiting : book.waiting)
        data << waiting.name << uint16(waiting.jobId) << uint8(waiting.baseLevel) << uint8(waiting.jobLevel);

    GetSession()->SendPacket(&data);
}

void Player::SendClassSwitchResult(uint8 result, std::string const& text)
{
    if (!GetSession())
        return;
    // The text is the chat line already told (refusal wording varies), so only its size is logged: one fixed line per result
    LOG_INFO("server.mwclass", "Player::SendClassSwitchResult: player {} ({}): result {} ({} bytes of text)", GetName(), GetGUID().GetCounter(), uint32(result), text.size());
    WorldPacket data(SMSG_MW_CLASS_SWITCH_RESULT, 3 + text.size());
    data << uint8(MW_CLASS_SWITCH_RESULT_VERSION) << uint8(result) << text;
    GetSession()->SendPacket(&data);
}

// Lane Core S1 (68a review, Δ7): every NotifyClassSwitchEnded.  A player's own request called off after it was accepted (the cast lost, a refusal at
// the commit) gets result 1 with the last line the switch told; a GM's or the system's switch never does (fromPlayer unset)
void Player::OnClassSwitchEnded(bool calledOff)
{
    bool const fromPlayer = m_mwSwitchFromPlayer;
    m_mwSwitchFromPlayer = false;
    if (calledOff && fromPlayer)
        SendClassSwitchResult(MW_CLASS_SWITCH_RESULT_REFUSED, m_mwSwitchLastLine.empty() ? std::string("Your classes are as they were.") : m_mwSwitchLastLine);
}

bool Player::SaveClassPair(uint8 index, std::string const& name, MWClassId primary, MWClassId secondary, std::string* reason)
{
    if (index >= MW_SAVED_PAIRS_MAX)
    {
        SetReason(reason, Acore::StringFormat("pair index {} (0 to {})", uint32(index), MW_SAVED_PAIRS_MAX - 1));
        return false;
    }
    if (!IsValidSavedPairName(name))
    {
        SetReason(reason, "a name of 1 to 16 characters without '|' is needed");
        return false;
    }
    // A pair may name a class not open now (shown grey), never one the registry does not know
    if (!primary.IsSet() || !sMWClassMgr->GetClassInfo(primary) || (secondary.IsSet() && !sMWClassMgr->GetClassInfo(secondary)))
    {
        SetReason(reason, "not a class of the registry");
        return false;
    }
    if (secondary.IsSet() && secondary == primary)
    {
        SetReason(reason, "the Primary and the Secondary are the same class");
        return false;
    }
    MWSavedPair& pair = m_mwSavedPairs[index];
    pair.used = true;
    pair.name = name;
    pair.primary = primary;
    pair.secondary = secondary;
    m_mwSavedPairsDirty = true;
    LOG_INFO("server.mwclass", "Player::SaveClassPair: player {} ({}): pair {} \"{}\" = {} / {}", GetName(), GetGUID().GetCounter(), uint32(index), name,
        sMWClassMgr->GetClassName(primary), secondary.IsSet() ? sMWClassMgr->GetClassName(secondary) : std::string("none"));
    return true;
}

bool Player::RenameClassPair(uint8 index, std::string const& name, std::string* reason)
{
    if (index >= MW_SAVED_PAIRS_MAX || !m_mwSavedPairs[index].used)
    {
        SetReason(reason, "no such pair");
        return false;
    }
    if (!IsValidSavedPairName(name))
    {
        SetReason(reason, "a name of 1 to 16 characters without '|' is needed");
        return false;
    }
    m_mwSavedPairs[index].name = name;
    m_mwSavedPairsDirty = true;
    return true;
}

bool Player::DeleteClassPair(uint8 index, std::string* reason)
{
    if (index >= MW_SAVED_PAIRS_MAX || !m_mwSavedPairs[index].used)
    {
        SetReason(reason, "no such pair");
        return false;
    }
    m_mwSavedPairs[index] = MWSavedPair();
    m_mwSavedPairsDirty = true;
    return true;
}

// PLAN-67a68a Rev 2 section 3.3 (M2; lifts T243 f): a pair for another place, judged by THAT place's world and remembered for it at once.  SaveToDB
// never writes mw_character_world_set (Lane Core's must-fix): the row goes into memory (_SetWorldSetRow) and into its own transaction here, REPLACE (a
// player's prepare overwrites), under the place's setup key.  Q-68-4 (Nathan 2026-12-18): the border uses it only when the pair the player arrives
// with does not fit the place (_FillBorderSecondary / keptRows, unchanged)
bool Player::PrepareClassPair(MWClassId primary, MWClassId secondary, uint8 world, uint8 plane, std::string* reason, char const** code)
{
    // code: a fixed reason per kind of refusal, for the log's first words (errgate's allow lines are per reason; the text names classes and worlds)
    auto refuse = [&](char const* kind, std::string const& text)
    {
        SetReason(reason, text);
        if (code)
            *code = kind;
        return false;
    };
    if (!m_mwClassSet.loaded)
    {
        return refuse("no class set", "no class set");
    }
    // 1. The target world's level, not the one stood on
    uint8 const level = sMWClassMgr->GetPlayerRequestLevel(world);
    if (level == 0)
    {
        return refuse("player requests are off in the target world", Acore::StringFormat("You cannot choose classes for {} yourself yet.", MWWorlds::GetWorldName(world)));
    }
    // T243 e: the physical plane only
    if (plane != 0)
    {
        return refuse("a plane other than the physical one", "Classes can only be prepared for a world's own lands.");
    }
    // 2. Roles and alignment
    if (!HasClassMatrixAttributes())
    {
        return refuse("roles or alignment unset", "Choose your roles and alignment first.");
    }
    // 3. The registry
    if (!primary.IsSet() || !sMWClassMgr->GetClassInfo(primary) || (secondary.IsSet() && !sMWClassMgr->GetClassInfo(secondary)))
    {
        return refuse("not a class of the registry", "That is not a class.");
    }
    // 4. The place's rule for the pair, 5. each slot can be seated there
    if (!DoesClassPairFitPlace(primary, secondary, world, plane) || !_CanSeatClassAt(primary, MW_CLASS_SLOT_PRIMARY, world, plane, secondary) ||
        (secondary.IsSet() && !_CanSeatClassAt(secondary, MW_CLASS_SLOT_SECONDARY, world, plane, primary)))
    {
        return refuse("the pair does not fit the target place", Acore::StringFormat("{} / {} cannot be used in {}.", sMWClassMgr->GetClassName(primary),
            secondary.IsSet() ? sMWClassMgr->GetClassName(secondary) : std::string("none"), MWWorlds::GetWorldName(world)));
    }
    // 6. The Primary-change rule at level 1: only the Secondary may be chosen, so the Primary must be the one held now
    if (level < 2 && GetPrimaryClass().cls != primary)
    {
        return refuse("a Primary change while only the Secondary may be asked for there", "Only your Secondary class can be changed this way.");
    }

    // The keys: the class id (D75, D362: a record's key is its class id in every world).  _LoadClassWorldSets reads the class back from the key
    // (MWClassId(world, key)), so a row must never carry any other key; the handler's own request does the same (request.primaryKey = class id)
    auto keyOf = [](MWClassId cls) -> uint32 { return cls.id; };
    MWWorldSetRow row;
    row.world = world;
    row.plane = plane;
    row.primary = primary;
    row.primaryKey = keyOf(primary);
    if (secondary.IsSet())
    {
        row.secondary = secondary;
        row.secondaryKey = keyOf(secondary);
    }
    _SetWorldSetRow(row);
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _AppendWorldSetRow(trans, row, false);
    CharacterDatabase.CommitTransaction(trans);
    LOG_INFO("server.mwclass", "Player::PrepareClassPair: player {} ({}): {} / {} prepared for world {} plane {} (setup key {}, level {})", GetName(),
        GetGUID().GetCounter(), sMWClassMgr->GetClassName(primary), secondary.IsSet() ? sMWClassMgr->GetClassName(secondary) : std::string("none"),
        uint32(world), uint32(plane), uint32(MWWorlds::SetupKey(world)), uint32(level));
    return true;
}

void Player::_LoadSavedPairs(PreparedQueryResult result)
{
    for (MWSavedPair& pair : m_mwSavedPairs)
        pair = MWSavedPair();
    m_mwSavedPairsDirty = false;
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        uint8 const index = fields[0].Get<uint8>();
        MWClassId const primary(fields[2].Get<uint8>(), fields[3].Get<uint16>());
        uint8 const secondaryWorld = fields[4].Get<uint8>();
        MWClassId const secondary = secondaryWorld == MW_CLASS_WORLD_NONE ? MWClassId() : MWClassId(secondaryWorld, fields[5].Get<uint16>());
        if (index >= MW_SAVED_PAIRS_MAX || !primary.IsSet())
        {
            LOG_ERROR("server.mwclass", "Player::_LoadSavedPairs: player {} ({}): mw_character_saved_pair row idx {} skipped (index 0 to {}, a Primary needed)",
                GetName(), GetGUID().GetCounter(), uint32(index), MW_SAVED_PAIRS_MAX - 1);
            continue;
        }
        MWSavedPair& pair = m_mwSavedPairs[index];
        pair.used = true;
        pair.name = fields[1].Get<std::string>();
        pair.primary = primary;
        pair.secondary = secondary;
    } while (result->NextRow());
}

// In SaveToDB's transaction, only when a pair changed: the character's rows go, then one row per pair (as 67a's sets)
void Player::_SaveSavedPairs(CharacterDatabaseTransaction trans)
{
    if (!m_mwSavedPairsDirty)
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_SAVED_PAIRS);
    stmt->SetData(0, lowGuid);
    trans->Append(stmt);
    for (uint8 i = 0; i < MW_SAVED_PAIRS_MAX; ++i)
    {
        MWSavedPair const& pair = m_mwSavedPairs[i];
        if (!pair.used)
            continue;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_SAVED_PAIR);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, i);
        stmt->SetData(2, pair.name);
        stmt->SetData(3, pair.primary.world);
        stmt->SetData(4, pair.primary.id);
        stmt->SetData(5, pair.secondary.IsSet() ? pair.secondary.world : uint8(MW_CLASS_WORLD_NONE));
        stmt->SetData(6, pair.secondary.IsSet() ? pair.secondary.id : uint16(0));
        trans->Append(stmt);
    }
    m_mwSavedPairsDirty = false;
}
