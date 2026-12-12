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
 * Part 2 (30-M2a-2, research 30 sections 4.2 and 5.1-5.6; plan E:\MW\mw-dev2\scratch\s30m2a2\PLAN.md with Lane Core's review): Meta Points.  A
 * copy's computed points are floor(PointsPerClass x num / den) for each of its two class records (MWClassWorldHandler::GetMetaProgress); its earned
 * points are a high-water mark, only ever raised (here, and in SQL by GREATEST).  A peak or level change only marks a flag (MarkMetaPointsDirty);
 * Player::Update works the live copy out (_UpdateMetaPoints) and writes the Meta rows at once in their own async transaction, refused exactly when
 * SaveToDB is (a swapped profile never taken on, the 8c1 logout without the save, .mwinv nosave).  The save re-checks the live copy silently.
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
#include <algorithm>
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
    // The state is loaded once per login.  A class switch does not come here (its reload is ReloadProfileFromDB, which keeps m_mwMeta in memory,
    // D1759); this guard only keeps a loaded state if LoadFromDB ever runs again on the same object.  30-M2a-2: DEBUG, with what is kept
    if (m_mwMeta && m_mwMeta->loaded)
    {
        MWMetaState const& kept = *m_mwMeta;
        uint32 halvesKnown = 0;
        for (auto const& [combo, copy] : kept.copies)
            if (copy.halvesKnown)
                ++halvesKnown;
        LOG_DEBUG(LOG_NAME, "Player::_LoadMetaState: player {} ({}): the Meta state kept through a reload: points dirty {}, announce {}, "
            "write pending {}, peak write pending {}; {} copies, {} with halves known; test {}", GetName(), GetGUID().GetCounter(), kept.pointsDirty ? "yes" : "no",
            kept.pointsAnnounce ? "yes" : "no", kept.writePending ? "yes" : "no", kept.peakWritePending ? "yes" : "no", kept.copies.size(), halvesKnown, kept.testPoints);
        return;
    }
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
    // 30-M2a-2 (spec 5.4): the live copy is worked out at the first update in the world, silently (a first compute never announces: halvesKnown)
    state.pointsDirty = true;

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
        MarkProgressionSummaryDirty();      // 30-M2a-2 (R-S8): metaFree follows the roles (unset: not ready)
    }

    // 30-M2a-2 (D6): the live copy's points are worked out at the next update (silently: announce is never asked here)
    state.pointsDirty = true;

    // The live copy (D1757): a new pair is announced; a copy made live for the first time gets its row
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (combo != state.seenCombo)
    {
        bool const hadCombo = state.seenCombo.IsSet();
        state.seenCombo = combo;
        state.dirty = true;
        ++state.stateSeq;
        MarkProgressionSummaryDirty();      // 30-M2a-2 (R-S8): metaFree is the live copy's
        if (combo.IsSet())
        {
            MWMetaCopy& copy = state.copies[combo];
            if (!copy.hasRow)
                copy.rowDirty = true;
            // 30-M2a-2 (R-S1): its first compute as the live copy is silent
            copy.halvesKnown = false;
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

    // 30-M2a-2 (spec 5.4, "the save path re-checks", D11): the live copy worked out again, so a rise a level change marked but no update has worked
    // out yet is saved with the rest (a logout, the class switch's own save, and RewardQuest's full save right after a quest's level-up, whose line
    // is then sent from here).  pointsDirty stays: the next update still runs (after a class switch, for the new live copy) and finds nothing more.
    // Never while loading or inside a class switch's reload; nothing while Meta is off
    if (sMWMetaMgr->IsEnabled() && !IsProfileSwapReloading() && !(GetSession() && GetSession()->PlayerLoading()))
    {
        bool const announce = state.pointsAnnounce;
        if (_RecomputeMetaPoints(announce, "the save's re-check") && announce)
            state.pointsAnnounce = false;
    }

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

// ====================================================================== Meta Points (30-M2a-2)

void Player::MarkMetaPointsDirty(bool announce)
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    m_mwMeta->pointsDirty = true;
    if (announce)
        m_mwMeta->pointsAnnounce = true;
}

void Player::GetMetaPoints(MWMetaCombo const& combo, MWMetaPoints& points) const
{
    points = MWMetaPoints();
    if (!combo.IsSet())
        return;
    uint8 const worlds[2] = { combo.aWorld, combo.bWorld };
    uint32 const keys[2] = { combo.aKey, combo.bKey };
    for (uint8 i = 0; i < 2; ++i)
    {
        if (worlds[i] == MW_META_COMBO_WORLD_NONE)
            continue;
        MWClassRecordRow const* row = GetClassRecord(worlds[i], keys[i]);
        if (!row)
        {
            LOG_DEBUG(LOG_NAME, "Player::GetMetaPoints: player {} ({}): no record of class ({}, {}) of the pair: its half is 0", GetName(), GetGUID().GetCounter(),
                worlds[i], keys[i]);
            continue;
        }
        points.hasRecord[i] = true;
        points.level[i] = std::max(row->peakLevel, row->level);
        sMWMetaMgr->GetMetaProgressFor(this, *row, points.num[i], points.den[i]);
        points.half[i] = sMWMetaMgr->HalfOf(points.num[i], points.den[i]);
    }
    points.computed = uint16(points.half[0] + points.half[1]);
    uint32 const perClass = uint32(std::max(sMWMetaMgr->GetInt(MWMetaMgr::SETTING_POINTS_PER_CLASS), 0));
    points.levelMax = uint16(perClass * (combo.HasSecond() ? 2 : 1));
    uint8 spec = 1;
    if (m_mwMeta)
    {
        auto itr = m_mwMeta->copies.find(combo);
        if (itr != m_mwMeta->copies.end())
        {
            points.storedEarned = itr->second.earned;
            spec = itr->second.activeSpec;
        }
        points.astral = m_mwMeta->astralEarned;
        points.test = m_mwMeta->testPoints;
    }
    points.earned = std::max(points.storedEarned, points.computed);
    points.testCounted = sMWMetaMgr->GetInt(MWMetaMgr::SETTING_TEST_GRANTS) != 0;
    points.total = uint32(points.earned) + points.astral + (points.testCounted ? points.test : 0);
    points.spent = GetMetaSpent(combo, spec);
    points.free = int32(points.total) - int32(points.spent);
}

bool Player::_IsMetaPointsWaiting() const
{
    return !IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || IsProfileSwapReloading();
}

bool Player::_RecomputeMetaPoints(bool announce, char const* why)
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return false;
    MWMetaState& state = *m_mwMeta;
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (!combo.IsSet())
        return false;

    MWMetaPoints points;
    GetMetaPoints(combo, points);
    MWMetaCopy& copy = state.copies[combo];
    bool const known = copy.halvesKnown;
    uint16 const oldHalf[2] = { copy.lastHalf[0], copy.lastHalf[1] };
    copy.lastHalf[0] = points.half[0];
    copy.lastHalf[1] = points.half[1];
    copy.halvesKnown = true;

    if (points.computed <= copy.earned)
    {
        // The copy's first compute (the login, a new live pair) at INFO, so a log shows when it ran; the rest at DEBUG
        if (!known)
            LOG_INFO(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({} {} {} {}) ({}): first compute: halves {} + {} = {}, earned {} kept", GetName(),
                GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, why, points.half[0], points.half[1],
                points.computed, copy.earned);
        else
            LOG_DEBUG(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({}): halves {} {}, computed {}, earned {} kept", GetName(), GetGUID().GetCounter(),
                GetMetaComboText(combo), why, points.half[0], points.half[1], points.computed, copy.earned);
        return false;
    }

    uint16 const oldEarned = copy.earned;
    copy.earned = points.computed;
    copy.rowDirty = true;
    state.writePending = true;
    MarkProgressionSummaryDirty();
    bool const line = announce && known && IsInWorld();
    LOG_INFO(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({} {} {} {}) ({}): halves {} ({}/{}) + {} ({}/{}) = {}: earned {} -> {}; {}", GetName(),
        GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, why, points.half[0], points.num[0], points.den[0],
        points.half[1], points.num[1], points.den[1], points.computed, oldEarned, copy.earned,
        line ? "announced" : (known ? "silent (not asked to announce)" : "silent (the copy's first compute since the login or since it became live)"));
    if (!line)
        return true;

    // "You earned 1 Meta Point (Bard reached level 42): 76 of 100."  The classes whose half rose since the last compute, at max(peak, level)
    uint8 const worlds[2] = { combo.aWorld, combo.bWorld };
    uint32 const keys[2] = { combo.aKey, combo.bKey };
    std::string reached;
    for (uint8 i = 0; i < 2; ++i)
        if (points.hasRecord[i] && points.half[i] > oldHalf[i])
            reached += Acore::StringFormat("{}{} reached level {}", reached.empty() ? "" : ", ", RecordText(this, worlds[i], keys[i]), points.level[i]);
    uint32 const gained = uint32(copy.earned - oldEarned);
    _AddMetaLine(Acore::StringFormat("You earned {} Meta Point{}{}: {} of {}.", gained, gained == 1 ? "" : "s",
        reached.empty() ? std::string() : " (" + reached + ")", copy.earned, points.levelMax));
    return true;
}

void Player::_UpdateMetaPoints()
{
    MWMetaState& state = *m_mwMeta;
    // Off is off (part 1): nothing is worked out or written; metaFree goes back to "not ready"
    if (!state.loaded || !sMWMetaMgr->IsEnabled())
    {
        state.pointsDirty = false;
        state.pointsAnnounce = false;
        state.writePending = false;
        state.peakWritePending = false;
        MarkProgressionSummaryDirty();
        return;
    }
    // Loading, a class switch's reload, out of the world: the flags wait for the next update
    if (_IsMetaPointsWaiting())
        return;
    if (state.pointsDirty)
    {
        bool const announce = state.pointsAnnounce;
        state.pointsDirty = false;
        state.pointsAnnounce = false;
        _RecomputeMetaPoints(announce, announce ? "a level change" : "the login, a class set change or a class switch");
    }
    if (state.writePending || state.peakWritePending)
        _WriteMetaNow("the update");
}

// MW-DEV 66c (66e design Rev 2 M1): Lane Two's 30-M2a-2 GetMetaWriteBlock, generalized and renamed; GetMetaWriteBlock (Player.h) calls this
char const* Player::GetSaveBlockReason() const
{
    // The three refusals of SaveToDB (PlayerStorage.cpp), in its order
    if (_profileSwapSaveBlocked)
        return "the database holds a swapped profile this character never took on";
    if (GetSession() && GetSession()->IsLogoutWithoutSave())
        return "its session is marked to log out without the save";
    if (m_mwSaveSuppressedForTest)
        return ".mwinv nosave stands in for a server crash";
    return nullptr;
}

bool Player::_HasMetaDirtyRows() const
{
    if (!m_mwMeta)
        return false;
    MWMetaState const& state = *m_mwMeta;
    if (state.dirty || state.wipeAllNodes)
        return true;
    for (auto const& [combo, copy] : state.copies)
        if (copy.rowDirty || copy.layoutDirty[0] || copy.layoutDirty[1])
            return true;
    return false;
}

// The immediate write (D9, D10): every dirty Meta row (as the save writes them: _SaveMetaState) and the live pair's stored peak_level raised to
// memory's, in one async transaction of its own, not waited for (the single characters worker keeps it in order with the saves; the SQL keeps earned
// and peak_level by GREATEST).  Refused when SaveToDB would be: the rows stay dirty (the save is refused too), and nothing is appended, since
// _SaveMetaState clears the flags of what it appends
void Player::_WriteMetaNow(char const* why)
{
    MWMetaState& state = *m_mwMeta;
    bool const peaks = state.peakWritePending;
    state.writePending = false;
    state.peakWritePending = false;
    if (char const* block = GetMetaWriteBlock())
    {
        LOG_INFO(LOG_NAME, "Player::_WriteMetaNow: player {} ({}): Meta rows not written ({}); kept dirty in memory ({})", GetName(), GetGUID().GetCounter(), block, why);
        return;
    }
    if (!peaks && !_HasMetaDirtyRows())
        return;

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    _SaveMetaState(trans);
    MWMetaCombo const combo = GetMetaLiveCombo();
    std::string peakText;
    uint8 const worlds[2] = { combo.aWorld, combo.bWorld };
    uint32 const keys[2] = { combo.aKey, combo.bKey };
    for (uint8 i = 0; i < 2 && combo.IsSet(); ++i)
    {
        if (worlds[i] == MW_META_COMBO_WORLD_NONE)
            continue;
        MWClassRecordRow const* row = GetClassRecord(worlds[i], keys[i]);
        if (!row)
            continue;
        uint8 const peak = std::max(row->peakLevel, row->level);
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_PEAK);
        stmt->SetData(0, peak);
        stmt->SetData(1, lowGuid);
        stmt->SetData(2, worlds[i]);
        stmt->SetData(3, keys[i]);
        trans->Append(stmt);
        peakText += Acore::StringFormat("{}({}, {}) {}", peakText.empty() ? "" : ", ", worlds[i], keys[i], peak);
    }
    CharacterDatabase.CommitTransaction(trans);
    auto itr = state.copies.find(combo);
    LOG_INFO(LOG_NAME, "Player::_WriteMetaNow: player {} ({}): Meta rows written ({}): live {} earned {}, test {}; peak_level at least {}", GetName(), lowGuid, why,
        GetMetaComboText(combo), itr != state.copies.end() ? itr->second.earned : 0, state.testPoints, peakText.empty() ? std::string("-") : peakText);
}

void Player::AddMetaTestPoints(int32 delta, uint16& oldPoints, uint16& newPoints)
{
    oldPoints = newPoints = 0;
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    MWMetaState& state = *m_mwMeta;
    oldPoints = state.testPoints;
    newPoints = uint16(std::clamp<int32>(int32(oldPoints) + delta, 0, 65535));
    if (newPoints == oldPoints)
        return;
    state.testPoints = newPoints;
    state.dirty = true;
    state.writePending = true;
    MarkProgressionSummaryDirty();
}

bool Player::RaiseClassPeakForMetaTest(uint8 slot, uint8 level, uint8& oldPeak, std::string& refusal)
{
    oldPeak = 0;
    if (!m_mwClassSet.loaded || slot >= MAX_MW_CLASS_SLOTS || !m_mwClassSet.slots[slot].IsSet())
    {
        refusal = "no class in that slot";
        return false;
    }
    MWActiveClass const& active = m_mwClassSet.slots[slot];
    MWClassRecordRow const* row = GetClassRecord(active.cls.world, active.key);
    if (!row)
    {
        refusal = "the class has no record yet";
        return false;
    }
    oldPeak = row->peakLevel;
    uint8 const maxLevel = GetClassMaxLevel(active.cls);
    if (level > maxLevel)
    {
        refusal = Acore::StringFormat("the level must be at most {} (the class's max level)", uint32(maxLevel));
        return false;
    }
    if (level < oldPeak)
    {
        refusal = Acore::StringFormat("{}'s peak level is {}; the peak only rises.", sMWClassMgr->GetClassName(active.cls), uint32(oldPeak));
        return false;
    }
    if (level == oldPeak)
        return true;
    // Through the one peak writer, so the points flag is marked (announced)
    _RaiseClassPeakLevel(active.cls.world, active.key, level);
    LOG_INFO(LOG_NAME, "Player::RaiseClassPeakForMetaTest: player {} ({}): class ({}, {}) peak level {} -> {} (.mwmeta peak)", GetName(), GetGUID().GetCounter(),
        active.cls.world, active.key, uint32(oldPeak), uint32(level));
    // The W1 spell gate reads the peak: the learned spells' states follow it now
    MarkClassSpellsChanged();
    ProcessClassSpellsChange();
    if (IsInWorld())
        SendClassSet();
    if (m_mwMeta && m_mwMeta->loaded)
    {
        m_mwMeta->writePending = true;
        m_mwMeta->peakWritePending = true;
    }
    return true;
}

bool Player::RecomputeMetaPointsNow(bool announce, uint16& oldEarned, uint16& newEarned)
{
    oldEarned = newEarned = 0;
    if (!m_mwMeta || !m_mwMeta->loaded)
        return false;
    MWMetaState& state = *m_mwMeta;
    MWMetaCombo const combo = GetMetaLiveCombo();
    auto itr = state.copies.find(combo);
    if (itr != state.copies.end())
        oldEarned = newEarned = itr->second.earned;
    // Loading, reloading or out of the world: the next update works it out (R-S9)
    if (_IsMetaPointsWaiting())
    {
        state.pointsDirty = true;
        return false;
    }
    // Silent unless the GM asks (review N2), or a level change was waiting to be announced (its line is not lost)
    bool const pending = state.pointsAnnounce;
    state.pointsDirty = false;
    state.pointsAnnounce = false;
    _RecomputeMetaPoints(announce || pending, pending ? "a GM recompute, a level change pending" : "a GM recompute");
    itr = state.copies.find(combo);
    if (itr != state.copies.end())
        newEarned = itr->second.earned;
    return true;
}
