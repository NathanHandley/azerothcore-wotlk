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

// MW-DEV 75a (PLAN-75a Rev 1, Lane RO; research 23 sections 3.10 and 4): SMSG_MW_SPELL_OWNERS (0x560), the spell book's owner list.  For every spell
// the client lists, the seated slots that own it, its world and its character-wide reasons, so the client (75b) can place each spell under its class.
// Built and sent only on the player's own thread (Player.h has the send points); MarkSpellOwnersChanged is the one call another thread may make

#include "DBCStores.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorldTeleport.h"
#include "MWWorlds.h"
#include "Player.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <array>
#include <chrono>

void Player::CollectSpellOwners(std::vector<MWSpellOwnerEntry>& entries, std::vector<MWSeatedElsewhereEntry>& elsewhere,
    std::array<MWSeatedAbilities, MAX_MW_CLASS_SLOTS>* seated) const
{
    entries.clear();
    elsewhere.clear();

    // MW-DEV 75a (PLAN-75a section 4): each seated slot's handler answer, asked once per slot with a cleared out (the GM command keeps them)
    std::array<MWSeatedAbilities, MAX_MW_CLASS_SLOTS> localSeated;
    std::array<MWSeatedAbilities, MAX_MW_CLASS_SLOTS>& abilities = seated ? *seated : localSeated;
    MWClassSet const& classSet = GetClassSet();
    std::array<std::vector<uint32>, MAX_MW_CLASS_SLOTS> inUseSorted;
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
    {
        abilities[slot].Clear();
        MWActiveClass const& active = classSet.slots[slot];
        if (!active.IsSet())
            continue;
        if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(active.cls.world))
            handler->GetSeatedAbilities(this, slot, active.cls, abilities[slot]);
        inUseSorted[slot] = abilities[slot].inUse;
        std::sort(inUseSorted[slot].begin(), inUseSorted[slot].end());
    }

    // MW-DEV 75a (PLAN-75a section 2 "Which spells"): (a) what SMSG_INITIAL_SPELLS lists from the spell map, under its filter (no glyph or talent rows);
    // (b) the learned record's entries that are not removed and not in the spell map and are locked (0x541's locked spells, the ones its client puts in
    // the spell book; none while a game form is on, where 0x541 sends them as dormant; a dormant one, of no seated class, is never listed: SHARED
    // section 3 "the learned record's locked ones"); (c) the modules' in-use ids
    std::vector<uint32> spellIds;
    spellIds.reserve(m_spells.size() + m_mwLearnedSpells.size());
    SpellShapeshiftFormEntry const* shapeInfo = sSpellShapeshiftFormStore.LookupEntry(GetShapeshiftForm());
    bool const inGameForm = m_mwGameFormWorld != MW_CLASS_WORLD_NONE;
    for (auto const& [spellId, spell] : m_spells)
        if (IsInitialSpellsEntry(spellId, spell, shapeInfo))
            spellIds.push_back(spellId);
    for (auto const& [spellId, learned] : m_mwLearnedSpells)
    {
        if (learned.saveState == MW_LEARNED_SPELL_REMOVED)
            continue;
        PlayerSpellMap::const_iterator mapItr = m_spells.find(spellId);
        if (mapItr != m_spells.end() && mapItr->second->State != PLAYERSPELL_REMOVED)
            continue;
        if (inGameForm || GetClassSpellState(spellId).state != MW_CLASS_SPELL_LOCKED)
            continue;
        spellIds.push_back(spellId);
    }
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        spellIds.insert(spellIds.end(), inUseSorted[slot].begin(), inUseSorted[slot].end());

    // Sorted by spellId, each once: the spell map is unordered, and an unsorted list would make the byte compare see changes that are none
    std::sort(spellIds.begin(), spellIds.end());
    spellIds.erase(std::unique(spellIds.begin(), spellIds.end()), spellIds.end());

    // MW-DEV 75a (PLAN-75a Rev 1 MF1): a character-wide spell has mask 0 and its reasons, and no handler nor inUse list is asked about it; any other
    // spell has the bit of every seated slot that owns it (ClassOwnsSpell, or the slot's inUse list); none: mask 0, charWide 0
    entries.reserve(spellIds.size());
    for (uint32 spellId : spellIds)
    {
        MWSpellOwnerEntry entry;
        entry.spellId = spellId;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        entry.world = spellInfo ? spellInfo->World : MWWorlds::GetSpellWorld(spellId);
        entry.charWide = uint16(sMWClassMgr->GetCharacterWideSpellReasons(spellId));
        // 75b-TRAVEL: whether a world teleport's world is open to the character, by the rule the cast itself asks (CheckTravel), so the spell book can say
        // so before the press.  The row's world: the spell's own may be another
        if (MWWorldTeleportRow const* teleport = MWWorldTeleport::Find(spellId))
            entry.travel = uint8(MWWorldTeleport::GetTravelState(this, teleport->world));
        if (entry.charWide == 0)
        {
            for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
            {
                MWActiveClass const& active = classSet.slots[slot];
                if (!active.IsSet())
                    continue;
                if (sMWClassMgr->ClassOwnsSpell(active.cls, spellId) ||
                    std::binary_search(inUseSorted[slot].begin(), inUseSorted[slot].end(), spellId))
                    entry.ownerMask |= uint8(1u << slot);
            }
        }
        entries.push_back(entry);
    }

    // MW-DEV 75e (research 23 section 3.7): the seated classes' abilities that can't be used here.  One that has an entry (learned and usable, by whichever
    // class) is left out, and one two seated classes name is the first slot's
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        for (std::size_t i = 0; i < abilities[slot].notUsable.size(); ++i)
        {
            MWSeatedElsewhereEntry entry;
            entry.spellId = abilities[slot].notUsable[i];
            entry.slot = slot;
            entry.world = classSet.slots[slot].cls.world;
            entry.reason = i < abilities[slot].reason.size() ? abilities[slot].reason[i] : 0;
            if (entry.spellId != 0 && !std::binary_search(spellIds.begin(), spellIds.end(), entry.spellId))
                elsewhere.push_back(entry);
        }
    std::sort(elsewhere.begin(), elsewhere.end(), [](MWSeatedElsewhereEntry const& a, MWSeatedElsewhereEntry const& b)
        { return a.spellId != b.spellId ? a.spellId < b.spellId : a.slot < b.slot; });
    elsewhere.erase(std::unique(elsewhere.begin(), elsewhere.end(), [](MWSeatedElsewhereEntry const& a, MWSeatedElsewhereEntry const& b)
        { return a.spellId == b.spellId; }), elsewhere.end());
}

namespace
{
    // T1367: how much the client misses an entry that is cut from SMSG_MW_SPELL_OWNERS.  0: a seated class's spell (its chapter and its links need the
    // owner) or a world teleport with a state to show.  1: a character-wide spell the spell book lists (its group).  2: nothing, either the book never
    // lists it (a recipe, a hidden spell) or it has no owner and no reason, which the client reads as a missing entry anyway (the group Other)
    std::size_t GetSpellOwnerEntryRank(MWSpellOwnerEntry const& entry)
    {
        if (entry.ownerMask != 0 || entry.travel != 0)
            return 0;
        if (entry.charWide == 0)
            return 2;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(entry.spellId);
        return spellInfo && !spellInfo->HasAttribute(SpellAttr0(SPELL_ATTR0_IS_TRADESKILL | SPELL_ATTR0_DO_NOT_DISPLAY)) ? 1 : 2;
    }
}

uint32 Player::SerializeSpellOwners(std::vector<MWSpellOwnerEntry> const& entries, std::vector<MWSeatedElsewhereEntry> const& elsewhere, WorldPacket& data)
{
    // MW-DEV 75a (PLAN-75a Rev 1 MF1), little endian: u8 version 1, u16 count, u8 entrySize 9, count x (u32 spellId, u8 ownerMask, u8 world,
    // u16 charWide, u8 travel: 75b-TRAVEL).  A reader skips the bytes past entrySize in each entry; a later version appends fields to each entry or blocks after the entries.
    // At most MW_SPELL_OWNERS_MAX_ENTRIES (the caller logs a cut).  T1367: a cut takes what the client doesn't miss first (GetSpellOwnerEntryRank), so a
    // seated class's spell keeps its chapter and its links; the kept entries stay sorted by spellId, and a list within the cap is sent as it is
    // MW-DEV 75e: then the block of what can't be used here: u16 count, u8 size 7, count x (u32 spellId, u8 slot, u8 world, u8 reason), at most
    // MW_SPELL_OWNERS_MAX_ELSEWHERE, cut by spellId too.  A reader skips the bytes past its size; a later block follows it
    uint32 const count = uint32(std::min<std::size_t>(entries.size(), MW_SPELL_OWNERS_MAX_ENTRIES));
    std::vector<MWSpellOwnerEntry> kept;
    if (entries.size() > count)
    {
        // The rank first, then the spellId; each rank is asked once
        std::array<std::vector<MWSpellOwnerEntry>, 3> byRank;
        for (MWSpellOwnerEntry const& entry : entries)
            byRank[GetSpellOwnerEntryRank(entry)].push_back(entry);
        kept.reserve(entries.size());
        for (std::vector<MWSpellOwnerEntry> const& rankEntries : byRank)
            kept.insert(kept.end(), rankEntries.begin(), rankEntries.end());
        kept.resize(count);
        std::sort(kept.begin(), kept.end(), [](MWSpellOwnerEntry const& a, MWSpellOwnerEntry const& b) { return a.spellId < b.spellId; });
    }
    std::vector<MWSpellOwnerEntry> const& sent = kept.empty() ? entries : kept;
    data << uint8(MW_SPELL_OWNERS_PACKET_VERSION);
    data << uint16(count);
    data << uint8(MW_SPELL_OWNERS_ENTRY_SIZE);
    for (uint32 i = 0; i < count; ++i)
    {
        MWSpellOwnerEntry const& entry = sent[i];
        data << uint32(entry.spellId);
        data << uint8(entry.ownerMask);
        data << uint8(entry.world);
        data << uint16(entry.charWide);
        data << uint8(entry.travel);
    }
    uint32 const elsewhereCount = uint32(std::min<std::size_t>(elsewhere.size(), MW_SPELL_OWNERS_MAX_ELSEWHERE));
    data << uint16(elsewhereCount);
    data << uint8(MW_SPELL_OWNERS_ELSEWHERE_SIZE);
    for (uint32 i = 0; i < elsewhereCount; ++i)
    {
        data << uint32(elsewhere[i].spellId);
        data << uint8(elsewhere[i].slot);
        data << uint8(elsewhere[i].world);
        data << uint8(elsewhere[i].reason);
    }
    return count;
}

uint32 Player::BuildSpellOwnersPacket(WorldPacket& data, uint32& elsewhereCount) const
{
    std::vector<MWSpellOwnerEntry> entries;
    std::vector<MWSeatedElsewhereEntry> elsewhere;
    CollectSpellOwners(entries, elsewhere);
    SerializeSpellOwners(entries, elsewhere, data);
    elsewhereCount = uint32(elsewhere.size());
    return uint32(entries.size());
}

uint32 Player::GetSpellOwnersHash(std::vector<uint8> const& bytes)
{
    uint32 hash = 2166136261u;
    for (uint8 byte : bytes)
    {
        hash ^= byte;
        hash *= 16777619u;
    }
    return hash;
}

void Player::SendSpellOwners(bool force, char const* why)
{
    if (!GetSession())
        return;

    // MW-DEV 75a (PLAN-75a section 3): every build clears the mark first, so a mark made after it (on this thread or another) asks for the next one
    m_mwSpellOwnersDirty.store(false, std::memory_order_relaxed);

    WorldPacket data(SMSG_MW_SPELL_OWNERS, 4 + MW_SPELL_OWNERS_ENTRY_SIZE * 512);
    uint32 fullElsewhereCount = 0;
    std::chrono::steady_clock::time_point const buildStart = std::chrono::steady_clock::now();
    uint32 const fullCount = BuildSpellOwnersPacket(data, fullElsewhereCount);
    // MW-DEV 75e: the modules mark more often now, so the builds are counted and timed (.mwclass spellowners)
    uint32 const buildTime = uint32(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - buildStart).count());
    ++m_mwSpellOwnersBuildCount;
    m_mwSpellOwnersBuildTime += buildTime;
    m_mwSpellOwnersBuildTimeMax = std::max(m_mwSpellOwnersBuildTimeMax, buildTime);
    uint32 const count = std::min<uint32>(fullCount, MW_SPELL_OWNERS_MAX_ENTRIES);
    // MW-DEV 75a (PLAN-75a Rev 1 MF3): one error line per player per session at the cap
    if (fullCount > MW_SPELL_OWNERS_MAX_ENTRIES && !m_mwSpellOwnersCapLogged)
    {
        m_mwSpellOwnersCapLogged = true;
        LOG_ERROR("server.mwclass", "Player::SendSpellOwners: player {} ({}) has {} spell owner entries, above the cap of {}: {} dropped (what the spell book doesn't need first)",
            GetName(), GetGUID().GetCounter(), fullCount, uint32(MW_SPELL_OWNERS_MAX_ENTRIES), fullCount - count);
    }
    uint32 const elsewhereCount = std::min<uint32>(fullElsewhereCount, MW_SPELL_OWNERS_MAX_ELSEWHERE);
    if (fullElsewhereCount > MW_SPELL_OWNERS_MAX_ELSEWHERE && !m_mwSpellOwnersElsewhereCapLogged)
    {
        m_mwSpellOwnersElsewhereCapLogged = true;
        LOG_ERROR("server.mwclass", "Player::SendSpellOwners: player {} ({}) has {} abilities not usable here, above the cap of {}: {} dropped (the highest spell ids)",
            GetName(), GetGUID().GetCounter(), fullElsewhereCount, uint32(MW_SPELL_OWNERS_MAX_ELSEWHERE), fullElsewhereCount - elsewhereCount);
    }

    std::vector<uint8> bytes(data.contents(), data.contents() + data.size());
    // Not forced: only when nothing was sent yet (an empty list too) or the bytes differ from the last ones sent
    if (!force && m_mwSpellOwnersSent && bytes == m_mwLastSpellOwnersPacket)
        return;
    SendDirectMessage(&data);
    m_mwLastSpellOwnersPacket = bytes;
    m_mwSpellOwnersSent = true;
    ++m_mwSpellOwnersSendCount;

    uint32 const hash = GetSpellOwnersHash(bytes);
    LOG_INFO("server.mwclass", "Player::SendSpellOwners: player {} ({}) sent SMSG_MW_SPELL_OWNERS, {} entries, {} bytes, hash {:08X}, why {}, {} not usable here", GetName(),
        GetGUID().GetCounter(), count, uint32(bytes.size()), hash, why, elsewhereCount);
    if (!sLog->ShouldLog("server.mwclass", LogLevel::LOG_LEVEL_DEBUG))
        return;
    std::string hex;
    for (std::size_t i = 0; i < bytes.size() && i < 4096; ++i)
        hex += Acore::StringFormat("{:02X}", uint32(bytes[i]));
    // The bytes at DEBUG only (Logger.server.mwclass=1 in the environment's configuration to read them), as SendClassSpells
    // (worded apart from the INFO line, so a count of "sent SMSG_MW_SPELL_OWNERS" lines is one per send at any log level)
    LOG_DEBUG("server.mwclass", "Player::SendSpellOwners: player {} ({}) SMSG_MW_SPELL_OWNERS bytes, {} bytes{}: {}", GetName(), GetGUID().GetCounter(),
        uint32(bytes.size()), bytes.size() > 4096 ? " (the first 4096 shown)" : "", hex);
}

void Player::ProcessSpellOwnersChange()
{
    // MW-DEV 75a (PLAN-75a section 3, Rev 1 nits): the guards first; one that blocks leaves the mark for the next update.  Then the mark is taken
    // (relaxed exchange) and the list built, sent only when the bytes differ
    if (!m_mwSpellOwnersDirty.load(std::memory_order_relaxed))
        return;
    if (!IsInWorld() || isBeingLoaded() || IsProfileSwapReloading() || !GetSession())
        return;
    if (!m_mwSpellOwnersDirty.exchange(false, std::memory_order_relaxed))
        return;
    SendSpellOwners(false, "update");
}
