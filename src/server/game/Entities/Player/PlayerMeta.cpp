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

/*
 * MergedWorlds Meta Progression, chunk 30-M2a part 1 (research 30 R2 sections 4 and 7.1; plan E:\MW\mw-dev\scratch\s30m\PLAN.md): the character's
 * state.  The copies of the grid (one per class combination), their two layouts, the live layout's derivation, the role reset and the grid-version
 * refund; loaded at login, saved with the character.
 *
 * Content-free (T501/T505): a layout grows from every start node (kind 0) whose role is one of the character's roles, however many the grid has;
 * nothing here knows how many there are, where they are, or any other kind.
 *
 * Off is off: while Meta Progression is off (no grid, a broken grid, MW.Meta.Enable 0) the rows are loaded and kept as they are; no reset, no
 * refund, no seen column is written, no line is sent.  So a restart with a broken grid never costs anyone a layout.
 *
 * Threads: the player's own state, on its map thread or the world thread while the maps are idle (the GM commands).  The grid is immutable.
 */

#include "Chat.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Player.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <deque>

namespace
{
    char const* const LOG_NAME = "server.mwmeta";

    // Drops the nodes of a layout that are gone from the grid or are start nodes; then, with starts, the nodes no longer connected to one of them over
    // held nodes (D1309).  Without starts (roles unset) nothing is judged by connection.  Returns how many were dropped
    uint32 PruneLayout(MWMetaGrid const& grid, std::vector<uint16> const& starts, std::map<uint16, MWMetaHeldNode>& held)
    {
        uint32 dropped = 0;
        for (auto itr = held.begin(); itr != held.end();)
        {
            MWMetaNode const* node = grid.GetNode(itr->first);
            if (!node || node->IsStart())
            {
                itr = held.erase(itr);
                ++dropped;
            }
            else
                ++itr;
        }
        if (starts.empty() || held.empty())
            return dropped;

        std::set<uint16> reached(starts.begin(), starts.end());
        std::deque<uint16> queue(starts.begin(), starts.end());
        while (!queue.empty())
        {
            uint16 const id = queue.front();
            queue.pop_front();
            if (MWMetaNode const* node = grid.GetNode(id))
                for (uint16 next : node->neighbors)
                    if (held.count(next) && reached.insert(next).second)
                        queue.push_back(next);
        }
        for (auto itr = held.begin(); itr != held.end();)
        {
            if (!reached.count(itr->first))
            {
                itr = held.erase(itr);
                ++dropped;
            }
            else
                ++itr;
        }
        return dropped;
    }

    std::string RecordText(Player const* player, uint8 world, uint32 key)
    {
        if (world == MW_META_COMBO_WORLD_NONE)
            return "none";
        uint16 classId = uint16(key);
        if (MWClassRecordRow const* row = player->GetClassRecord(world, key))
            classId = row->classId;
        if (MWClassInfo const* info = sMWClassMgr->GetClassInfo(MWClassId(world, classId)))
            return info->Name;
        return Acore::StringFormat("class ({}, {})", world, key);
    }
}

MWMetaCombo Player::GetMetaLiveCombo() const
{
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (!primary.IsSet())
        return MWMetaCombo();
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    return MWMetaCombo::Make(primary.cls.world, primary.key, secondary.IsSet() ? secondary.cls.world : MW_META_COMBO_WORLD_NONE,
        secondary.IsSet() ? secondary.key : 0);
}

void Player::GetMetaLiveStarts(std::vector<uint16>& starts) const
{
    starts.clear();
    if (!HasClassMatrixAttributes())
        return;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
    for (uint16 id : grid.starts)
        if (MWMetaNode const* node = grid.GetNode(id))
            if (node->startRole == m_mwClassSet.role || node->startRole == m_mwClassSet.secondaryRole)
                starts.push_back(id);
}

uint32 Player::GetMetaSpent(MWMetaCombo const& combo, uint8 spec) const
{
    if (!m_mwMeta || spec < 1 || spec > MW_META_SPEC_COUNT)
        return 0;
    auto itr = m_mwMeta->copies.find(combo);
    if (itr == m_mwMeta->copies.end())
        return 0;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
    uint32 spent = 0;
    for (auto const& [id, heldNode] : itr->second.held[spec - 1])
    {
        MWMetaNode const* node = grid.GetNode(id);
        spent += node ? node->cost : 1;
    }
    return spent;
}

std::string Player::GetMetaComboText(MWMetaCombo const& combo) const
{
    if (!combo.IsSet())
        return "no class";
    std::string text = RecordText(this, combo.aWorld, combo.aKey);
    if (combo.HasSecond())
        text += " + " + RecordText(this, combo.bWorld, combo.bKey);
    return text;
}

void Player::_AddMetaLine(std::string const& line)
{
    if (!m_mwMeta)
        return;
    if (IsInWorld() && GetSession() && !GetSession()->PlayerLoading())
        ChatHandler(GetSession()).SendSysMessage(line);
    else
        m_mwMeta->pendingLines.push_back(line);
}

void Player::SendMetaPendingLines()
{
    if (!m_mwMeta || !GetSession())
        return;
    for (std::string const& line : m_mwMeta->pendingLines)
        ChatHandler(GetSession()).SendSysMessage(line);
    m_mwMeta->pendingLines.clear();
}

void Player::_LoadMetaState(PreparedQueryResult meta, PreparedQueryResult combos, PreparedQueryResult nodes, PreparedQueryResult sources)
{
    // A class switch reload keeps the state in memory (D1759): it never reads the rows again
    if (m_mwMeta && m_mwMeta->loaded)
        return;
    m_mwMeta = std::make_unique<MWMetaState>();
    MWMetaState& state = *m_mwMeta;

    if (meta)
    {
        Field* fields = meta->Fetch();
        state.hasRow = true;
        state.seenCombo.aWorld = fields[0].Get<uint8>();
        state.seenCombo.aKey = fields[1].Get<uint32>();
        state.seenCombo.bWorld = fields[2].Get<uint8>();
        state.seenCombo.bKey = fields[3].Get<uint32>();
        state.seenRole = fields[4].Get<uint8>();
        state.seenSecondaryRole = fields[5].Get<uint8>();
        state.astralEarned = fields[6].Get<uint16>();
        state.testPoints = fields[7].Get<uint16>();
        state.gridVersion = fields[8].Get<uint32>();
        state.stateSeq = fields[9].Get<uint32>();
        state.lastApplyAt = fields[10].Get<uint32>();
        state.flags = fields[11].Get<uint32>();
    }
    if (combos)
    {
        do
        {
            Field* fields = combos->Fetch();
            MWMetaCombo combo;
            combo.aWorld = fields[0].Get<uint8>();
            combo.aKey = fields[1].Get<uint32>();
            combo.bWorld = fields[2].Get<uint8>();
            combo.bKey = fields[3].Get<uint32>();
            MWMetaCopy& copy = state.copies[combo];
            copy.hasRow = true;
            copy.earned = fields[4].Get<uint16>();
            uint8 const spec = fields[5].Get<uint8>();
            copy.activeSpec = (spec >= 1 && spec <= MW_META_SPEC_COUNT) ? spec : 1;
            copy.switchedAt = fields[6].Get<uint32>();
        } while (combos->NextRow());
    }
    uint32 nodeRows = 0;
    if (nodes)
    {
        do
        {
            Field* fields = nodes->Fetch();
            MWMetaCombo combo;
            combo.aWorld = fields[0].Get<uint8>();
            combo.aKey = fields[1].Get<uint32>();
            combo.bWorld = fields[2].Get<uint8>();
            combo.bKey = fields[3].Get<uint32>();
            uint8 const spec = fields[4].Get<uint8>();
            if (spec < 1 || spec > MW_META_SPEC_COUNT)
                continue;
            MWMetaHeldNode heldNode;
            heldNode.seq = fields[6].Get<uint16>();
            heldNode.takenAt = fields[7].Get<uint32>();
            state.copies[combo].held[spec - 1][fields[5].Get<uint16>()] = heldNode;
            ++nodeRows;
        } while (nodes->NextRow());
    }
    if (sources)
    {
        do
            state.sourcesDone.insert(sources->Fetch()[0].Get<uint16>());
        while (sources->NextRow());
    }
    state.loaded = true;

    LOG_DEBUG(LOG_NAME, "Player::_LoadMetaState: player {} ({}): row {}, {} copies, {} held node rows, {} astral sources done", GetName(), GetGUID().GetCounter(),
        state.hasRow ? "yes" : "no", state.copies.size(), nodeRows, state.sourcesDone.size());

    if (!sMWMetaMgr->IsEnabled())
        return;
    // A role change made while offline resets first; then the layouts are checked against the grid that is loaded now
    OnMetaLiveLayoutMaybeChanged("the login", true);
    _RefundMetaForGridChange();
}

void Player::_RefundMetaForGridChange()
{
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled())
        return;
    MWMetaState& state = *m_mwMeta;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
    if (state.gridVersion == grid.version)
        return;

    std::vector<uint16> starts;
    GetMetaLiveStarts(starts);
    uint32 dropped = 0;
    for (auto& [combo, copy] : state.copies)
        for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
            if (uint32 count = PruneLayout(grid, starts, copy.held[spec]))
            {
                dropped += count;
                copy.layoutDirty[spec] = true;
            }

    LOG_INFO(LOG_NAME, "Player::_RefundMetaForGridChange: player {} ({}): grid v{} -> v{}: {} held nodes refunded over {} copies", GetName(), GetGUID().GetCounter(),
        state.gridVersion, grid.version, dropped, state.copies.size());
    state.gridVersion = grid.version;
    state.dirty = true;
    if (dropped)
    {
        ++state.stateSeq;
        state.refundedThisLogin += dropped;
        _AddMetaLine(Acore::StringFormat("The Meta Progression grid changed: {} of your nodes {} refunded.", dropped, dropped == 1 ? "was" : "were"));
    }
}

void Player::OnMetaLiveLayoutMaybeChanged(char const* why, bool silent)
{
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled())
        return;
    MWMetaState& state = *m_mwMeta;

    uint8 role = MW_ROLE_UNSET;
    uint8 secondaryRole = MW_ROLE_UNSET;
    if (HasClassMatrixAttributes())
    {
        role = m_mwClassSet.role;
        secondaryRole = m_mwClassSet.secondaryRole;
    }

    // Role change (D1884): every layout of every copy, both specs, is emptied; earned points, the active specs and the astral sources stay.  From
    // unset to set (the forced selection) there is nothing to reset
    bool const hadRoles = state.seenRole != MW_ROLE_UNSET || state.seenSecondaryRole != MW_ROLE_UNSET;
    if (role != state.seenRole || secondaryRole != state.seenSecondaryRole)
    {
        if (hadRoles)
        {
            uint32 freed = 0;
            for (auto& [combo, copy] : state.copies)
                for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
                {
                    freed += uint32(copy.held[spec].size());
                    copy.held[spec].clear();
                    copy.layoutDirty[spec] = false;     // the one delete of every row below covers them
                }
            state.wipeAllNodes = true;
            ++state.stateSeq;
            LOG_INFO(LOG_NAME, "Player::OnMetaLiveLayoutMaybeChanged: player {} ({}): roles {} {} -> {} {} ({}): every layout of {} copies reset, {} held nodes freed",
                GetName(), GetGUID().GetCounter(), state.seenRole, state.seenSecondaryRole, role, secondaryRole, why, state.copies.size(), freed);
            _AddMetaLine("Your roles changed: Meta Progression is reset in every class pair. All your Meta Points are free.");
        }
        state.seenRole = role;
        state.seenSecondaryRole = secondaryRole;
        state.dirty = true;
    }

    // The live copy (D1757): a new pair is announced; a copy made live for the first time gets its row
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (combo != state.seenCombo)
    {
        bool const hadCombo = state.seenCombo.IsSet();
        state.seenCombo = combo;
        state.dirty = true;
        ++state.stateSeq;
        if (combo.IsSet())
        {
            MWMetaCopy& copy = state.copies[combo];
            if (!copy.hasRow)
                copy.rowDirty = true;
            uint32 const spent = GetMetaSpent(combo, copy.activeSpec);
            LOG_INFO(LOG_NAME, "Player::OnMetaLiveLayoutMaybeChanged: player {} ({}): live copy now {} ({} {} {} {}), spec {}, {} spent ({})", GetName(),
                GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, copy.activeSpec, spent, why);
            if (hadCombo || !silent)
                _AddMetaLine(Acore::StringFormat("Meta Progression: {}, spec {} ({} points spent).", GetMetaComboText(combo), copy.activeSpec, spent));
        }
    }
}

void Player::_SaveMetaState(CharacterDatabaseTransaction trans)
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    MWMetaState& state = *m_mwMeta;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();

    if (state.dirty)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_META);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, state.seenCombo.aWorld);
        stmt->SetData(2, state.seenCombo.aKey);
        stmt->SetData(3, state.seenCombo.bWorld);
        stmt->SetData(4, state.seenCombo.bKey);
        stmt->SetData(5, state.seenRole);
        stmt->SetData(6, state.seenSecondaryRole);
        stmt->SetData(7, state.astralEarned);
        stmt->SetData(8, state.testPoints);
        stmt->SetData(9, state.gridVersion);
        stmt->SetData(10, state.stateSeq);
        stmt->SetData(11, state.lastApplyAt);
        stmt->SetData(12, state.flags);
        trans->Append(stmt);
        state.dirty = false;
        state.hasRow = true;
    }
    if (state.wipeAllNodes)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_META_NODES);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
        state.wipeAllNodes = false;
    }
    for (auto& [combo, copy] : state.copies)
    {
        auto bindCombo = [&combo, lowGuid](CharacterDatabasePreparedStatement* stmt)
        {
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, combo.aWorld);
            stmt->SetData(2, combo.aKey);
            stmt->SetData(3, combo.bWorld);
            stmt->SetData(4, combo.bKey);
        };
        if (copy.rowDirty)
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_META_COMBO);
            bindCombo(stmt);
            stmt->SetData(5, copy.earned);
            stmt->SetData(6, copy.activeSpec);
            stmt->SetData(7, copy.switchedAt);
            trans->Append(stmt);
            copy.rowDirty = false;
            copy.hasRow = true;
        }
        for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
        {
            if (!copy.layoutDirty[spec])
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_META_LAYOUT);
            bindCombo(stmt);
            stmt->SetData(5, uint8(spec + 1));
            trans->Append(stmt);
            for (auto const& [node, heldNode] : copy.held[spec])
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_META_NODE);
                bindCombo(stmt);
                stmt->SetData(5, uint8(spec + 1));
                stmt->SetData(6, node);
                stmt->SetData(7, heldNode.seq);
                stmt->SetData(8, heldNode.takenAt);
                trans->Append(stmt);
            }
            copy.layoutDirty[spec] = false;
        }
    }
}
