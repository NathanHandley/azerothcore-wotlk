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
 * copy's computed points are floor(MW.Meta.MaxPoints x num / den) of its PRIMARY record alone (Nathan 2026-12-15; num / den = level-ups gained /
 * level-ups to the top, MWClassWorldHandler::GetMetaProgress); the Secondary gives none, and the astral points are not counted.  A copy is keyed
 * by the ordered pair (Primary, Secondary), so each copy has one Primary.  Its earned points are a high-water mark, only ever raised (here, and
 * in SQL by GREATEST).  A peak or level change only marks a flag (MarkMetaPointsDirty);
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
 *
 * 30-M2b-core (research 30 sections 3.6, 4.4, 5.7, 8.4; plan E:\MW\mw-dev\scratch\s30m\PLAN.md Part A "M2b-core" and B2): the apply engine.  Every
 * edit of the live layout (the live pair's active spec) goes through one gate (Meta on, roles set, a live pair, the staged grid version and stateSeq),
 * then the state's own conditions (out of combat, alive, off battleground and arena maps; the rate), then one check of the resulting set as a whole:
 * every held node joined to one of the starts over held nodes (a breadth-first search seeded with every start of the two roles), its cost within the
 * points, every exclusive group within its max_held (mw_meta_group; a group with no row: 1).  Only a set that passes is committed, all of it; a
 * refused one changes nothing.  The rows go out through _WriteMetaNow at the next update (the save's refusals honored, GetMetaWriteBlock).  The spec
 * switch is a timer or a spell's cast, ticked in Player::Update and cancelled by a move, combat, death, a class switch starting, logout or op 3.
 * Content-free: no kind but the start (0) is tested; limits are the groups' data.  _OnMetaStateChanged is the one place 30-M3a's recompute and
 * 30-M4's state send hook in.
 *
 * 30-M3a-core (research 30 sections 4.5, 6.1-6.2, 10.1, 10.3; plan Part A "M3a-core", B2, B3): the bonus vector.  One total per stat id, summed from the
 * live layout (both roles' start nodes and the held nodes of the live pair's active spec), clamped by mw_meta_cap, scaled by MW.Meta.PvPScale on a
 * battleground or arena map; Player::m_mwMetaBonus, read inline (GetMetaBonus) by the core's read sites (StatSystem.cpp, Unit.cpp) and by modules.
 * Worked out (RecomputeMetaBonus) at the login and before a class switch's reload (memory only: the stats are worked out by the load itself), and in
 * the world at a class set change, the end of a class switch, every change of the live layout (_OnMetaStateChanged), combat entered or left with an
 * out-of-combat effect in the layout, a map arrival that changes the PvP scale, a tune; a real change then runs UpdateAllStats, UpdateSpeed and
 * OnPlayerMetaBonusChanged.  A game form changes nothing here: the read sites that a form's module owns test GetGameFormWorld() live (spec 4.5).
 * Content-free: every stat id the registry knows is summed and capped alike; which ones a node uses is the grid's.
 *
 * 30-M4 (research 30 sections 8.1-8.5; plan Part A "M4", B2): the wire.  SMSG_MW_META_STATE (version 3 since 30-M4b: the apply echo at its end)
 * is built here (BuildMetaStatePacket) and
 * marked at every change (stateSendPending), sent once at the next update in the world (_FlushMetaState), or at once as the answer to the client's
 * own 0x56C/0x56D (Handlers\MetaHandler.cpp).  The grid's pages are MWMetaMgr's; a layout view (part 3) is here.  The player's lines are one table
 * (GetMWMetaLine, spec 9.4).  Content-free: a node's kind, cell, group, cost and effects go on the wire as the table holds them, never read here.
 */

#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <deque>
#include <map>
#include <set>

namespace
{
    char const* const LOG_NAME = "server.mwmeta";

    // 30-M2b-core: the nodes of members reached from the starts over edges between members (a breadth-first search seeded with every start, D1308,
    // D1882).  The starts are in the result; a member reached is joined to at least one of them.  The grid's own refund (PruneLayout) and the apply
    // engine's check share it
    std::set<uint16> ReachFromStarts(MWMetaGrid const& grid, std::vector<uint16> const& starts, std::set<uint16> const& members)
    {
        std::set<uint16> reached(starts.begin(), starts.end());
        std::deque<uint16> queue(starts.begin(), starts.end());
        while (!queue.empty())
        {
            uint16 const id = queue.front();
            queue.pop_front();
            if (MWMetaNode const* node = grid.GetNode(id))
                for (uint16 next : node->neighbors)
                    if (members.count(next) && reached.insert(next).second)
                        queue.push_back(next);
        }
        return reached;
    }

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

        std::set<uint16> members;
        for (auto const& [id, heldNode] : held)
            members.insert(id);
        std::set<uint16> const reached = ReachFromStarts(grid, starts, members);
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
    // The ordered pair (Nathan 2026-12-15): the Primary first, so a Primary/Secondary swap is another copy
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
    // The copies as stored, never reordered: a is the Primary, b the Secondary (the ordered pair since 2026-12-15; rows of the sorted era are
    // cleared by pending_db_characters rev_1797270000000000000)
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
        {
            Field* fields = sources->Fetch();
            MWMetaSourcePaid& paid = state.sourcesDone[fields[0].Get<uint16>()];
            paid.points = fields[1].Get<uint8>();
            paid.map = fields[2].Get<uint16>();
            paid.doneAt = fields[3].Get<uint32>();
        } while (sources->NextRow());
    }
    state.loaded = true;
    // 30-M2a-2 (spec 5.4): the live copy is worked out at the first update in the world, silently (a first compute never announces: halvesKnown)
    state.pointsDirty = true;
    // 30-M4 (spec 8.1, "sent at login after SMSG_MW_CLASS_SET"): at the first update in the world, after those points (one state, not two)
    state.stateSendPending = true;

    LOG_DEBUG(LOG_NAME, "Player::_LoadMetaState: player {} ({}): row {}, {} copies, {} held node rows, {} point sources done", GetName(), GetGUID().GetCounter(),
        state.hasRow ? "yes" : "no", state.copies.size(), nodeRows, state.sourcesDone.size());

    if (!sMWMetaMgr->IsEnabled())
        return;
    // T1192: .mwmeta resetall emptied the layouts while this character was offline or Meta was off; told once, the bit cleared with the next save
    if (state.flags & MW_META_ROW_FLAG_RESET_NOTICE)
    {
        state.flags &= ~MW_META_ROW_FLAG_RESET_NOTICE;
        state.dirty = true;
        _AddMetaLine(GetMWMetaLine(MW_META_LINE_GM_RESET));
    }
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
        _AddMetaLine(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_GRID_REFUND), dropped, dropped == 1 ? "was" : "were"));
    }
}

void Player::OnMetaLiveLayoutMaybeChanged(char const* why, bool silent)
{
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled())
        return;
    MWMetaState& state = *m_mwMeta;
    // 30-M4 (spec 8.1): the state again at the end of every class switch, class set change and the login (the live copy, the roles, the stat block)
    state.stateSendPending = true;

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
            uint32 const freed = _WipeAllMetaLayouts();
            LOG_INFO(LOG_NAME, "Player::OnMetaLiveLayoutMaybeChanged: player {} ({}): roles {} {} -> {} {} ({}): every layout of {} copies reset, {} held nodes freed",
                GetName(), GetGUID().GetCounter(), state.seenRole, state.seenSecondaryRole, role, secondaryRole, why, state.copies.size(), freed);
            _AddMetaLine(GetMWMetaLine(MW_META_LINE_ROLES_RESET));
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
                _AddMetaLine(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_LIVE_COPY), GetMetaComboText(combo), copy.activeSpec, spent));
        }
    }
}

// Every layout of every copy, both specs, emptied in memory (a role change, D1884; .mwmeta resetall, T1192): held cleared, the one delete of every
// node row in the next save (wipeAllNodes: no layout is marked dirty), stateSeq raised.  The starts are never held, so they stay.  Returns the
// held nodes freed
uint32 Player::_WipeAllMetaLayouts()
{
    MWMetaState& state = *m_mwMeta;
    uint32 freed = 0;
    for (auto& [combo, copy] : state.copies)
        for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
        {
            freed += uint32(copy.held[spec].size());
            copy.held[spec].clear();
            copy.layoutDirty[spec] = false;     // the one delete of every row (wipeAllNodes) covers them
        }
    state.wipeAllNodes = true;
    ++state.stateSeq;
    return freed;
}

// T1192 (.mwmeta resetall): every layout of every copy, both specs, reset by a GM.  No gate (combat, death, a battleground or arena, the staged seq
// and grid) and no rate stamp, so the player's own next op is never busy (8) because of it; a spec switch under way runs on (both specs are empty,
// so its landing is harmless).  Marks only, as MarkOverspentCheck does (cs_mwmeta.cpp; the world thread, maps idle): the player's own next update
// works out the vector and the stats, writes the rows and sends the state, so one world tick never runs UpdateAllStats for every player.  False,
// and nothing changes (no seq, no write, no line), when the state is not loaded or no layout holds a node
bool Player::ResetAllMetaLayoutsByGM(std::string const& who, uint32& nodesFreed, uint32& layoutsEmptied)
{
    nodesFreed = 0;
    layoutsEmptied = 0;
    if (!m_mwMeta || !m_mwMeta->loaded)
        return false;
    MWMetaState& state = *m_mwMeta;
    for (auto const& [combo, copy] : state.copies)
        for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
            if (!copy.held[spec].empty())
                ++layoutsEmptied;
    // Nothing held (as ResetMetaLayout's own exit): a second run is a true no-op
    if (!layoutsEmptied)
        return false;

    nodesFreed = _WipeAllMetaLayouts();
    state.dirty = true;
    state.writePending = true;
    state.bonusDirty = true;
    state.stateSendPending = true;
    MarkProgressionSummaryDirty();      // metaFree is the live layout's free points
    // Off is off: no line now; the notice bit goes into the row with the next save and the line waits for a login with Meta on (_LoadMetaState)
    bool const told = sMWMetaMgr->IsEnabled();
    if (told)
        _AddMetaLine(GetMWMetaLine(MW_META_LINE_GM_RESET));
    else
        state.flags |= MW_META_ROW_FLAG_RESET_NOTICE;
    LOG_INFO(LOG_NAME, "Player::ResetAllMetaLayoutsByGM: player {} ({}) by {}: every layout of {} copies reset (.mwmeta resetall), {} held nodes freed in {} layouts; "
        "state {}; {}", GetName(), GetGUID().GetCounter(), who, state.copies.size(), nodesFreed, layoutsEmptied, state.stateSeq,
        told ? "told now" : "Meta Progression is off: told at a login with it on");
    return true;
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
    // T1290: the sources paid since the last write.  INSERT IGNORE: a row that is there stays as it is
    for (auto& [source, paid] : state.sourcesDone)
    {
        if (!paid.dirty)
            continue;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_META_SOURCE);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, source);
        stmt->SetData(2, paid.points);
        stmt->SetData(3, paid.map);
        stmt->SetData(4, paid.doneAt);
        trans->Append(stmt);
        paid.dirty = false;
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
    // Nathan 2026-12-15: only the Primary (the combo's a record) earns; the b record (the Secondary) is never worked out, index 1 stays 0
    if (MWClassRecordRow const* row = GetClassRecord(combo.aWorld, combo.aKey))
    {
        points.hasRecord[0] = true;
        points.level[0] = std::max(row->peakLevel, row->level);
        sMWMetaMgr->GetMetaProgressFor(this, *row, points.num[0], points.den[0]);
        points.half[0] = sMWMetaMgr->PointsFor(points.num[0], points.den[0]);
    }
    else
        LOG_DEBUG(LOG_NAME, "Player::GetMetaPoints: player {} ({}): no record of the Primary class ({}, {}) of the pair: 0 points", GetName(),
            GetGUID().GetCounter(), combo.aWorld, combo.aKey);
    points.computed = points.half[0];
    points.levelMax = sMWMetaMgr->GetMaxPoints();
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
        // T1290: what the character was paid (its own rows), never the world table's points: with that table missing or changed the total stays
        for (auto const& [source, paid] : m_mwMeta->sourcesDone)
            points.sources += paid.points;
    }
    points.earned = std::max(points.storedEarned, points.computed);
    points.testCounted = sMWMetaMgr->GetInt(MWMetaMgr::SETTING_TEST_GRANTS) != 0;
    // The astral points are out (Nathan 2026-12-15): astral_earned is loaded and saved but never counted
    uint32 const testPoints = points.testCounted ? points.test : 0;
    points.total = uint32(points.earned) + points.sources + testPoints;
    points.maxEarnable = uint32(points.levelMax) + points.sources + testPoints;
    if (m_mwMeta && sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SOURCE_POINTS) != 0)
        for (auto const& [id, source] : sMWMetaMgr->GetPointSources())
            if (!m_mwMeta->sourcesDone.count(id))
                points.maxEarnable += source.points;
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
            LOG_INFO(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({} {} {} {}) ({}): first compute: Primary {} ({}/{}) = {}, earned {} kept", GetName(),
                GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, why, points.half[0], points.num[0],
                points.den[0], points.computed, copy.earned);
        else
            LOG_DEBUG(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({}): Primary {} ({}/{}), computed {}, earned {} kept", GetName(), GetGUID().GetCounter(),
                GetMetaComboText(combo), why, points.half[0], points.num[0], points.den[0], points.computed, copy.earned);
        return false;
    }

    uint16 const oldEarned = copy.earned;
    copy.earned = points.computed;
    copy.rowDirty = true;
    state.writePending = true;
    state.stateSendPending = true;      // 30-M4 (spec 8.1): after a points rise
    MarkProgressionSummaryDirty();
    bool const line = announce && known && IsInWorld();
    LOG_INFO(LOG_NAME, "Player::_RecomputeMetaPoints: player {} ({}): {} ({} {} {} {}) ({}): Primary {} ({}/{}) = {}: earned {} -> {}; {}", GetName(),
        GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, why, points.half[0], points.num[0], points.den[0],
        points.computed, oldEarned, copy.earned,
        line ? "announced" : (known ? "silent (not asked to announce)" : "silent (the copy's first compute since the login or since it became live)"));
    if (!line)
        return true;

    // "You earned 1 Meta Point (Bard reached level 42): 76 of 88."  The Primary when its points rose since the last compute, at max(peak, level)
    // (index 1, the Secondary, is always 0 since 2026-12-15, so it is never named)
    uint8 const worlds[2] = { combo.aWorld, combo.bWorld };
    uint32 const keys[2] = { combo.aKey, combo.bKey };
    std::string reached;
    for (uint8 i = 0; i < 2; ++i)
        if (points.hasRecord[i] && points.half[i] > oldHalf[i])
            reached += Acore::StringFormat("{}{} reached level {}", reached.empty() ? "" : ", ", RecordText(this, worlds[i], keys[i]), points.level[i]);
    uint32 const gained = uint32(copy.earned - oldEarned);
    _AddMetaLine(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_POINTS_EARNED), gained, gained == 1 ? "" : "s",
        reached.empty() ? std::string() : " (" + reached + ")", points.total, points.maxEarnable));
    return true;
}

// T1290: two Meta Points from each world for class level milestones there, once per character and for good, for every pair.  The level pays, not the
// achievement: any class record of the source's world whose highest own level reaches it (mentoring and a rebirth change nothing).  With or without a
// live pair.  The rows go out with the update's write (_WriteMetaNow; a refused one leaves them dirty for the next)
void Player::_UpdateMetaSources()
{
    MWMetaState& state = *m_mwMeta;
    if (!m_mwClassSet.loaded)
        return;
    bool const firstCheck = !state.sourcesChecked;
    state.sourcesChecked = true;

    std::vector<MWMetaPointSource const*> reached;
    if (sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SOURCE_POINTS) != 0)
    {
        std::map<uint8, uint8> highest;     // by world: the highest level of any class held
        for (MWClassRecordRow const& row : m_mwClassSet.records)
        {
            uint8& level = highest[row.world];
            level = std::max({ level, row.peakLevel, row.level });
        }
        std::set<uint8> asked;
        for (auto const& [id, source] : sMWMetaMgr->GetPointSources())
        {
            if (state.sourcesDone.count(id))
                continue;
            uint8& level = highest[source.world];
            // The login's first check also asks the world's module, for a class held from before the class records
            if (firstCheck && level < source.classLevel && asked.insert(source.world).second)
                if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(source.world))
                    level = std::max(level, handler->GetHighestHeldClassLevel(this));
            if (level >= source.classLevel)
                reached.push_back(&source);
        }
    }

    MWMetaCombo const live = GetMetaLiveCombo();
    auto addLine = [this, &live](uint32 gained, std::string const& milestones)
    {
        std::string standing;
        if (live.IsSet())
        {
            MWMetaPoints points;
            GetMetaPoints(live, points);
            standing = Acore::StringFormat(": {} of {}", points.total, points.maxEarnable);
        }
        std::string const line = Acore::StringFormat(GetMWMetaLine(MW_META_LINE_SOURCE_EARNED), gained, gained == 1 ? "" : "s", milestones, standing);
        LOG_INFO(LOG_NAME, "Player::_UpdateMetaSources: player {} ({}) told: {}", GetName(), GetGUID().GetCounter(), line);
        _AddMetaLine(line);
    };
    uint32 gainedTotal = 0;
    std::string allMilestones;
    for (MWMetaPointSource const* source : reached)
    {
        MWMetaSourcePaid& paid = state.sourcesDone[source->id];
        paid.points = source->points;
        paid.map = uint16(GetMapId());
        paid.doneAt = uint32(GameTime::GetGameTime().count());
        paid.dirty = true;
        MWWorldInfo const* world = sMWClassMgr->GetWorldInfo(source->world);
        std::string const milestone = Acore::StringFormat("level {} in {}", uint32(source->classLevel), world ? world->Name : std::string("?"));
        LOG_INFO(LOG_NAME, "Player::_UpdateMetaSources: player {} ({}): source {} ({}): {} paid", GetName(), GetGUID().GetCounter(), source->id, milestone,
            uint32(source->points));
        gainedTotal += source->points;
        allMilestones += (allMilestones.empty() ? "" : ", ") + milestone;
        // The login's first check says all it found in one line (a character already past several); later each has its own
        if (!firstCheck)
            addLine(source->points, milestone);
    }
    if (!reached.empty())
    {
        if (firstCheck)
            addLine(gainedTotal, allMilestones);
        state.writePending = true;
        state.stateSendPending = true;
        MarkProgressionSummaryDirty();
    }
    if (firstCheck || !reached.empty())
        _CompleteMetaSourceAchievements();
}

void Player::_CompleteMetaSourceAchievements()
{
    // In GM mode a grant is refused with a chat line: made up at a later login without it
    if (!m_mwMeta || IsGameMaster())
        return;
    for (auto const& [id, paid] : m_mwMeta->sourcesDone)
        if (MWMetaPointSource const* source = sMWMetaMgr->GetPointSource(id))
            if (source->achievement != 0 && !HasAchieved(source->achievement))
            {
                if (AchievementEntry const* achievement = sAchievementStore.LookupEntry(source->achievement))
                    CompletedAchievement(achievement);
                else
                    LOG_ERROR(LOG_NAME, "Player::_CompleteMetaSourceAchievements: point source {}: no achievement {} in Achievement.dbc", id, source->achievement);
            }
}

bool Player::ClearMetaSource(uint16 source)
{
    if (!m_mwMeta || !m_mwMeta->loaded || !m_mwMeta->sourcesDone.erase(source))
        return false;
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_META_SOURCE);
    stmt->SetData(0, GetGUID().GetCounter());
    stmt->SetData(1, source);
    CharacterDatabase.Execute(stmt);
    LOG_INFO(LOG_NAME, "Player::ClearMetaSource: player {} ({}): source {} taken back (.mwmeta source)", GetName(), GetGUID().GetCounter(), source);
    m_mwMeta->writePending = true;      // the next update: the check, then free below 0 (_ResetMetaIfOverspent)
    m_mwMeta->stateSendPending = true;
    MarkProgressionSummaryDirty();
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
    // T1290: the progress achievements' points, after the levels' (each chat line then shows the running total) and before the overspent check
    _UpdateMetaSources();
    // 30-M2b-core (review S4, spec 4.2): free below 0 resets the live layout; after the recompute, before the write, so the reset's rows go out now
    _ResetMetaIfOverspent();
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
    for (auto const& [source, paid] : state.sourcesDone)
        if (paid.dirty)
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
    state.stateSendPending = true;      // 30-M4: earned, free and maxEarnable follow test_points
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

// ====================================================================== the apply engine, reset, spec switch (30-M2b-core)

namespace
{
    std::string NodeListText(std::vector<uint16> const& ids)
    {
        std::string text;
        for (uint16 id : ids)
            text += (text.empty() ? "" : " ") + std::to_string(id);
        return text;
    }

    // D1307 (e) for an edit, spec 4.4 for a spec switch: why the character cannot act now, nullptr when it can
    char const* GetMetaNotNowReason(Player const* player)
    {
        if (player->IsInCombat())
            return "in combat";
        if (!player->IsAlive())
            return "dead";
        if (player->FindMap() && player->FindMap()->IsBattlegroundOrArena())
            return "on a battleground or arena map";
        return nullptr;
    }
}

char const* GetMWMetaResultText(uint8 result)
{
    switch (result)
    {
        case MW_META_RESULT_OK:                 return "ok";
        case MW_META_RESULT_NOT_ADJACENT:       return "not adjacent";
        case MW_META_RESULT_NOT_CONNECTED:      return "not connected";
        case MW_META_RESULT_NO_POINTS:          return "not enough points";
        case MW_META_RESULT_NOT_NOW:            return "not now (combat, death, battleground or arena)";
        case MW_META_RESULT_LIMIT:              return "group limit";
        case MW_META_RESULT_STALE_SEQ:          return "stale state";
        case MW_META_RESULT_GRID_CHANGED:       return "grid changed";
        case MW_META_RESULT_BUSY:               return "busy (rate)";
        case MW_META_RESULT_CANNOT_SWITCH:      return "cannot switch now";
        case MW_META_RESULT_SWITCH_CANCELLED:   return "switch cancelled";
        case MW_META_RESULT_UNAVAILABLE:        return "unavailable";
        case MW_META_RESULT_BAD_SET:            return "malformed set";
        default:                                return "unknown";
    }
}

// 30-M4 (spec 8.1, T1134): every value spec 8.1 lists goes as is; 9 (never used) and anything past 13 would be a value the client's table lacks
uint8 MWMetaResultToWire(uint8 result)
{
    switch (result)
    {
        case MW_META_RESULT_OK:
        case MW_META_RESULT_NOT_ADJACENT:
        case MW_META_RESULT_NOT_CONNECTED:
        case MW_META_RESULT_NO_POINTS:
        case MW_META_RESULT_NOT_NOW:
        case MW_META_RESULT_LIMIT:
        case MW_META_RESULT_STALE_SEQ:
        case MW_META_RESULT_GRID_CHANGED:
        case MW_META_RESULT_BUSY:
        case MW_META_RESULT_CANNOT_SWITCH:
        case MW_META_RESULT_SWITCH_CANCELLED:
        case MW_META_RESULT_UNAVAILABLE:
        case MW_META_RESULT_BAD_SET:
            return result;
        default:
            return MW_META_RESULT_UNAVAILABLE;
    }
}

// Spec 9.4 (D1339): the server's player lines, one set.  Merged Worlds wording: nothing here names one game's systems; a bought node is a "Meta
// Skill" (spec section 1, 9.4; review S5), never a "node"
char const* GetMWMetaLine(MWMetaLine line)
{
    switch (line)
    {
        case MW_META_LINE_POINTS_EARNED:    return "You earned {} Meta Point{}{}: {} of {}.";
        case MW_META_LINE_GRID_REFUND:      return "The Meta Progression grid changed: {} of your Meta Skills {} refunded.";
        case MW_META_LINE_ROLES_RESET:      return "Your roles changed: Meta Progression is reset in every class pair. All your Meta Points are free.";
        case MW_META_LINE_LIVE_COPY:        return "Meta Progression: {}, spec {} ({} points spent).";
        case MW_META_LINE_SPEC_ACTIVE:      return "Meta spec {} is now active ({}).";
        case MW_META_LINE_OVERSPENT:        return "Your Meta Points no longer cover your Meta Skills: this spec is reset to its starting skills, and all your Meta Points are free.";
        case MW_META_LINE_REFUSED:          return "Your Meta Progression change was not made: {}";
        case MW_META_LINE_CHOOSE_ROLES:     return "Choose your roles to begin Meta Progression.";
        case MW_META_LINE_SOURCE_EARNED:    return "You earned {} Meta Point{} ({}){}.";
        case MW_META_LINE_GM_RESET:         return "Meta Progression has been reset: every Meta Skill in every class pair was refunded, and all your Meta Points are free.";
        default:                            return "";
    }
}

char const* GetMWMetaRefusalReason(uint8 result)
{
    switch (result)
    {
        case MW_META_RESULT_NOT_ADJACENT:   return "that Meta Skill does not connect to one you hold or to your starting skills.";
        case MW_META_RESULT_NOT_CONNECTED:  return "that refund would cut other Meta Skills off from your starting skills.";
        case MW_META_RESULT_NO_POINTS:      return "you do not have enough Meta Points.";
        case MW_META_RESULT_NOT_NOW:        return "you cannot change it in combat, while dead, or in a PvP match.";
        case MW_META_RESULT_LIMIT:          return "you already hold as many Meta Skills of that group as it allows.";
        case MW_META_RESULT_CANNOT_SWITCH:  return "you cannot switch Meta specs right now.";
        case MW_META_RESULT_UNAVAILABLE:    return "Meta Progression is not available right now.";
        case MW_META_RESULT_BAD_SET:        return "the change was not valid.";
        default:                            return nullptr;     // ok, 6, 7, 8, 11: no line (the state carries them)
    }
}

// Every op 0-2 passes this first.  The grid version, then stateSeq (spec 8.4: "a mismatch answers lastResult 6 or 7 and nothing changes")
uint8 Player::_CheckMetaEditGate(uint32 seq, uint32 gridVersion, MWMetaCombo& combo, std::vector<uint16>& starts, std::string& detail) const
{
    combo = MWMetaCombo();
    starts.clear();
    if (!m_mwMeta || !m_mwMeta->loaded)
    {
        detail = "no Meta state loaded";
        return MW_META_RESULT_UNAVAILABLE;
    }
    if (!sMWMetaMgr->IsEnabled())
    {
        detail = "Meta Progression is off";
        return MW_META_RESULT_UNAVAILABLE;
    }
    if (_IsMetaPointsWaiting())
    {
        detail = "loading, in a class switch's reload or out of the world";
        return MW_META_RESULT_UNAVAILABLE;
    }
    combo = GetMetaLiveCombo();
    if (!combo.IsSet())
    {
        detail = "no live class pair";
        return MW_META_RESULT_UNAVAILABLE;
    }
    // D1314: roles unset (or equal, or one of them unset) is no live layout
    if (!HasClassMatrixAttributes())
    {
        detail = "the roles are unset: Meta Progression begins once they are chosen";
        return MW_META_RESULT_UNAVAILABLE;
    }
    GetMetaLiveStarts(starts);
    if (starts.empty())
    {
        detail = Acore::StringFormat("the grid has no start node for roles {} and {}", m_mwClassSet.role, m_mwClassSet.secondaryRole);
        return MW_META_RESULT_UNAVAILABLE;
    }
    uint32 const version = sMWMetaMgr->GetGrid().version;
    if (gridVersion != version)
    {
        detail = Acore::StringFormat("staged against grid v{}; the grid is v{}", gridVersion, version);
        return MW_META_RESULT_GRID_CHANGED;
    }
    if (seq != m_mwMeta->stateSeq)
    {
        detail = Acore::StringFormat("staged against state {}; the state is {}", seq, m_mwMeta->stateSeq);
        return MW_META_RESULT_STALE_SEQ;
    }
    return MW_META_RESULT_OK;
}

// D1319: 1 accepted op 0-2 per MW.Meta.ApplyIntervalMs (0: no limit).  Only an accepted op stamps it (_CommitMetaSet, a spec switch started), so a
// refusal never makes the next try wait
bool Player::_IsMetaApplyRateLimited(uint32& waitMs) const
{
    waitMs = 0;
    int32 const interval = sMWMetaMgr->GetInt(MWMetaMgr::SETTING_APPLY_INTERVAL_MS);
    if (interval <= 0 || !m_mwMeta || !m_mwMeta->applyStamped)
        return false;
    uint32 const since = getMSTimeDiff(m_mwMeta->lastApplyMs, getMSTime());
    if (since >= uint32(interval))
        return false;
    waitMs = uint32(interval) - since;
    return true;
}

// META-35 (D1829): the spec an edit is aimed at.  0: the live copy's active spec (1 with no copy yet: a new copy starts on spec 1); 1 or 2: that
// spec.  Anything else is a malformed set (13; the handler refuses it first, this guards the other callers)
uint8 Player::_ResolveMetaTargetSpec(MWMetaCombo const& combo, uint8 spec, uint8& target, std::string& detail) const
{
    auto copyItr = m_mwMeta->copies.find(combo);
    uint8 const active = copyItr != m_mwMeta->copies.end() ? copyItr->second.activeSpec : 1;
    if (spec > MW_META_SPEC_COUNT)
    {
        detail = Acore::StringFormat("spec {}: 0 (the active one), 1 or 2", spec);
        return MW_META_RESULT_BAD_SET;
    }
    target = spec ? spec : active;
    return MW_META_RESULT_OK;
}

// The resulting set (D1308), checked whole against the live copy's spec named (META-35: the active one unless the edit is aimed at the other): what is named first (every node in the grid, no start, nothing named
// twice, a buy not held, a refund held), then the set held - removes + adds: joined to the starts, affordable, within every group's limit.  A result
// that breaks a limit is accepted only as a pure refund (no buy), which can never make a limit worse (review S3): so a layout already over one (a grid
// change lowered a max_held or raised a cost) can always be refunded back under it, and nothing can be bought or swapped while it is over
uint8 Player::_CheckMetaResultSet(MWMetaCombo const& combo, uint8 spec, std::vector<uint16> const& starts, std::vector<uint16> const& adds,
    std::vector<uint16> const& removes, std::string& detail) const
{
    MWMetaState const& state = *m_mwMeta;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
    static std::map<uint16, MWMetaHeldNode> const noneHeld;
    auto copyItr = state.copies.find(combo);
    std::map<uint16, MWMetaHeldNode> const& held = copyItr != state.copies.end() ? copyItr->second.held[spec - 1] : noneHeld;

    if (adds.empty() && removes.empty())
    {
        detail = "nothing to buy or refund";
        return MW_META_RESULT_BAD_SET;
    }
    std::set<uint16> addSet;
    for (uint16 id : adds)
    {
        MWMetaNode const* node = grid.GetNode(id);
        if (!node)
        {
            // Integrator T1134 (spec 8.1): the version already matched above, so an unknown node is a malformed set (13), never 7: a 7 would
            // make a client re-request an unchanged grid in a loop
            detail = Acore::StringFormat("node {} is not in the grid (v{})", id, grid.version);
            return MW_META_RESULT_BAD_SET;
        }
        if (node->IsStart())
        {
            detail = Acore::StringFormat("node {} is a start node: always held, never bought", id);
            return MW_META_RESULT_BAD_SET;
        }
        if (held.count(id))
        {
            detail = Acore::StringFormat("node {} is already held", id);
            return MW_META_RESULT_BAD_SET;
        }
        if (!addSet.insert(id).second)
        {
            detail = Acore::StringFormat("node {} is named twice", id);
            return MW_META_RESULT_BAD_SET;
        }
    }
    std::set<uint16> removeSet;
    for (uint16 id : removes)
    {
        MWMetaNode const* node = grid.GetNode(id);
        if (node && node->IsStart())
        {
            detail = Acore::StringFormat("node {} is a start node: it cannot be refunded (D1308)", id);
            return MW_META_RESULT_BAD_SET;
        }
        if (!held.count(id))
        {
            detail = node ? Acore::StringFormat("node {} is not held", id) : Acore::StringFormat("node {} is not in the grid (v{})", id, grid.version);
            return MW_META_RESULT_BAD_SET;    // T1134: an unknown node is 13 too (the version matched above)
        }
        if (addSet.count(id))
        {
            detail = Acore::StringFormat("node {} is both bought and refunded", id);
            return MW_META_RESULT_BAD_SET;
        }
        if (!removeSet.insert(id).second)
        {
            detail = Acore::StringFormat("node {} is named twice", id);
            return MW_META_RESULT_BAD_SET;
        }
    }

    std::set<uint16> after;
    for (auto const& [id, heldNode] : held)
        if (!removeSet.count(id))
            after.insert(id);
    after.insert(addSet.begin(), addSet.end());

    // Joined to a start (D1307 (b), D1308, D1882).  A node held before and now joined to none: a refund cut it off (2).  Else a node bought and joined
    // to none: it touches neither a start nor a node of the resulting set (1)
    std::set<uint16> const reached = ReachFromStarts(grid, starts, after);
    uint16 cutOff = 0;
    uint16 unjoined = 0;
    for (uint16 id : after)
    {
        if (reached.count(id))
            continue;
        if (addSet.count(id))
        {
            if (!unjoined)
                unjoined = id;
        }
        else if (!cutOff)
            cutOff = id;
    }
    if (cutOff)
    {
        detail = Acore::StringFormat("node {} would be joined to no start", cutOff);
        return MW_META_RESULT_NOT_CONNECTED;
    }
    if (unjoined)
    {
        detail = Acore::StringFormat("node {} touches no start and no node held", unjoined);
        return MW_META_RESULT_NOT_ADJACENT;
    }

    // Affordable (D1307 (c)): the cost of the set (GetMetaSpent's rule) within the copy's total (levelling + astral + test while counted), the same for
    // both specs (META-35: free is the total less the aimed spec's spend)
    MWMetaPoints points;
    GetMetaPoints(combo, points);
    uint32 newSpent = 0;
    for (uint16 id : after)
    {
        MWMetaNode const* node = grid.GetNode(id);
        newSpent += node ? node->cost : 1;
    }
    if (newSpent > points.total && !addSet.empty())
    {
        detail = Acore::StringFormat("the set costs {} of {} points ({} spent now in spec {})", newSpent, points.total, GetMetaSpent(combo, spec), spec);
        return MW_META_RESULT_NO_POINTS;
    }

    // Exclusive groups (D1307 (d); plan A3 risk 18: limits are data, never a kind rule)
    std::map<uint16, uint32> countAfter;
    for (uint16 id : after)
        if (MWMetaNode const* node = grid.GetNode(id))
            if (node->exclusiveGroup)
                ++countAfter[node->exclusiveGroup];
    for (auto const& [group, count] : countAfter)
    {
        uint32 maxHeld = MW_META_GROUP_DEFAULT_MAX_HELD;
        auto groupItr = grid.groups.find(group);
        if (groupItr != grid.groups.end())
            maxHeld = groupItr->second.maxHeld;
        if (count > maxHeld && !addSet.empty())
        {
            detail = Acore::StringFormat("group {} would hold {} nodes; at most {}", group, count, maxHeld);
            return MW_META_RESULT_LIMIT;
        }
    }
    return MW_META_RESULT_OK;
}

// A checked set into the live copy's spec named (META-35: the active one, or the other, which leaves the vector alone), all of it: the refunds out, the buys in (seq in the order named, taken_at now), stateSeq raised, the
// rate stamped, the rows dirty and written at the next update (_WriteMetaNow), one server.mwmeta line (spec 8.4)
void Player::_CommitMetaSet(MWMetaCombo const& combo, uint8 spec, std::vector<uint16> const& adds, std::vector<uint16> const& removes, std::string const& who,
    char const* what)
{
    MWMetaState& state = *m_mwMeta;
    MWMetaCopy& copy = state.copies[combo];
    bool const inEffect = spec == copy.activeSpec;
    std::map<uint16, MWMetaHeldNode>& held = copy.held[spec - 1];
    uint16 nextSeq = 0;
    for (auto const& [id, heldNode] : held)
        nextSeq = std::max(nextSeq, heldNode.seq);
    for (uint16 id : removes)
        held.erase(id);
    uint32 const now = uint32(GameTime::GetGameTime().count());
    for (uint16 id : adds)
    {
        MWMetaHeldNode heldNode;
        if (nextSeq < 0xFFFF)
            ++nextSeq;
        heldNode.seq = nextSeq;
        heldNode.takenAt = now;
        held[id] = heldNode;
    }
    copy.layoutDirty[spec - 1] = true;
    if (!copy.hasRow)
        copy.rowDirty = true;
    ++state.stateSeq;
    state.lastApplyAt = now;
    state.dirty = true;
    state.writePending = true;
    state.applyStamped = true;
    state.lastApplyMs = getMSTime();
    state.lastResult = MW_META_RESULT_OK;

    MWMetaPoints points;
    GetMetaPoints(combo, points);
    // META-35: spent and free are the aimed spec's (GetMetaPoints counts the active one)
    uint32 const specSpent = GetMetaSpent(combo, spec);
    LOG_INFO(LOG_NAME, "Player::{}: player {} ({}) by {}: {} ({} {} {} {}) spec {} ({}), roles {} {}: bought [{}], refunded [{}]; {} held; earned {} (levelling {}, astral {} not counted, test {}{}), "
        "spent {}, free {}; state {}", what, GetName(), GetGUID().GetCounter(), who, GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, spec,
        inEffect ? "in effect" : "not in effect", m_mwClassSet.role, m_mwClassSet.secondaryRole, NodeListText(adds), NodeListText(removes), held.size(), points.total,
        points.earned, points.astral, points.test, points.testCounted ? "" : " not counted", specSpent, int32(points.total) - int32(specSpent), state.stateSeq);
    // META-35: only the spec in effect is the live layout (the vector, the 0x57C summary); the other spec's change still raises stateSeq and sends the state
    _OnMetaStateChanged(what, inEffect);
}

// The outcome of an op kept for the state message (lastResult); a refusal logged at DEBUG (a client may send many) and handed on like a change
uint8 Player::_EndMetaOp(uint8 result, std::string const& who, char const* what, std::string const& detail)
{
    if (!m_mwMeta)
        return result;
    m_mwMeta->lastResult = result;
    if (result != MW_META_RESULT_OK)
    {
        LOG_DEBUG(LOG_NAME, "Player::{}: player {} ({}) by {}: refused, {} ({}): {}", what, GetName(), GetGUID().GetCounter(), who, uint32(result),
            GetMWMetaResultText(result), detail);
        if (m_mwMeta->loaded)
            _OnMetaStateChanged(what, false);
    }
    return result;
}

// The one place a change or an outcome of op 0-3 ends.  layoutChanged: the live layout or the active spec changed (an apply, a reset, a spec landing)
void Player::_OnMetaStateChanged(char const* why, bool layoutChanged)
{
    if (layoutChanged)
    {
        // metaFree in the Progression summary (0x57C) is the live layout's free points
        MarkProgressionSummaryDirty();
        // 30-M3a-core (plan B3 "spec switch landing, apply, reset, refund"): the vector from the new live layout; the stats, the speeds and
        // OnPlayerMetaBonusChanged follow only on a real change (RecomputeMetaBonus)
        RecomputeMetaBonus(why);
    }
    // 30-M4 (spec 8.1): SMSG_MW_META_STATE after every apply (success or refusal), at the start, cancel and landing of a spec switch, after a reset
    // and an overspent reset.  Marked here and sent at the next update in the world (_FlushMetaState); the client's own 0x56D is answered at once by
    // its handler, which clears the mark (Handlers\MetaHandler.cpp).  lastResult goes on the wire through MWMetaResultToWire
    if (m_mwMeta)
        m_mwMeta->stateSendPending = true;
    LOG_DEBUG(LOG_NAME, "Player::_OnMetaStateChanged: player {} ({}): {}{}", GetName(), GetGUID().GetCounter(), why, layoutChanged ? " (the live layout)" : "");
}

uint8 Player::ApplyMetaSet(std::vector<uint16> const& adds, std::vector<uint16> const& removes, uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail,
    uint8 spec)
{
    detail.clear();
    MWMetaCombo combo;
    std::vector<uint16> starts;
    uint8 result = _CheckMetaEditGate(seq, gridVersion, combo, starts, detail);
    if (result == MW_META_RESULT_OK)
    {
        if (char const* reason = GetMetaNotNowReason(this))
        {
            detail = reason;
            result = MW_META_RESULT_NOT_NOW;
        }
    }
    uint32 waitMs = 0;
    if (result == MW_META_RESULT_OK && _IsMetaApplyRateLimited(waitMs))
    {
        detail = Acore::StringFormat("one change per {} ms: {} ms to wait", sMWMetaMgr->GetInt(MWMetaMgr::SETTING_APPLY_INTERVAL_MS), waitMs);
        result = MW_META_RESULT_BUSY;
    }
    uint8 target = 0;
    if (result == MW_META_RESULT_OK)
        result = _ResolveMetaTargetSpec(combo, spec, target, detail);
    if (result == MW_META_RESULT_OK)
        result = _CheckMetaResultSet(combo, target, starts, adds, removes, detail);
    if (result != MW_META_RESULT_OK)
        return _EndMetaOp(result, who, "ApplyMetaSet", detail);

    _CommitMetaSet(combo, target, adds, removes, who, "ApplyMetaSet");
    detail = Acore::StringFormat("bought {}, refunded {}", adds.size(), removes.size());
    return _EndMetaOp(MW_META_RESULT_OK, who, "ApplyMetaSet", detail);
}

// Op 1, "Reset all" (D1308, 5.7): every held node of the live layout (META-35: or of the spec named) refunded, the starts kept; free, under the same conditions as a buy
uint8 Player::ResetMetaLayout(uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail, uint8 spec)
{
    detail.clear();
    MWMetaCombo combo;
    std::vector<uint16> starts;
    uint8 result = _CheckMetaEditGate(seq, gridVersion, combo, starts, detail);
    if (result == MW_META_RESULT_OK)
    {
        if (char const* reason = GetMetaNotNowReason(this))
        {
            detail = reason;
            result = MW_META_RESULT_NOT_NOW;
        }
    }
    uint32 waitMs = 0;
    if (result == MW_META_RESULT_OK && _IsMetaApplyRateLimited(waitMs))
    {
        detail = Acore::StringFormat("one change per {} ms: {} ms to wait", sMWMetaMgr->GetInt(MWMetaMgr::SETTING_APPLY_INTERVAL_MS), waitMs);
        result = MW_META_RESULT_BUSY;
    }
    uint8 target = 0;
    if (result == MW_META_RESULT_OK)
        result = _ResolveMetaTargetSpec(combo, spec, target, detail);
    if (result != MW_META_RESULT_OK)
        return _EndMetaOp(result, who, "ResetMetaLayout", detail);

    std::vector<uint16> removes;
    auto copyItr = m_mwMeta->copies.find(combo);
    if (copyItr != m_mwMeta->copies.end())
        for (auto const& [id, heldNode] : copyItr->second.held[target - 1])
            removes.push_back(id);
    if (removes.empty())
    {
        // Nothing held: nothing changes, no seq, no stamp; the outcome still reaches the end point (review S5: 8.1 answers every apply)
        detail = "nothing held: the layout is its starts already";
        _EndMetaOp(MW_META_RESULT_OK, who, "ResetMetaLayout", detail);
        _OnMetaStateChanged("ResetMetaLayout", false);
        return MW_META_RESULT_OK;
    }
    // An empty set is joined, affordable and within every limit: nothing to check
    _CommitMetaSet(combo, target, std::vector<uint16>(), removes, who, "ResetMetaLayout");
    detail = Acore::StringFormat("refunded {}", removes.size());
    return _EndMetaOp(MW_META_RESULT_OK, who, "ResetMetaLayout", detail);
}

// Op 2 (spec 4.4): the live copy's other spec, after MW.Meta.SpecSwitchMs or the cast of MW.Meta.SpecSwitchSpell.  Refused (10) unless out of combat,
// alive, off battleground and arena maps, no class switch pending, not already switching, and the spec is the other one
uint8 Player::StartMetaSpecSwitch(uint8 spec, uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail)
{
    detail.clear();
    MWMetaCombo combo;
    std::vector<uint16> starts;
    uint8 result = _CheckMetaEditGate(seq, gridVersion, combo, starts, detail);
    if (result == MW_META_RESULT_OK)
    {
        auto copyItr = m_mwMeta->copies.find(combo);
        uint8 const activeSpec = copyItr != m_mwMeta->copies.end() ? copyItr->second.activeSpec : 1;
        result = MW_META_RESULT_CANNOT_SWITCH;
        if (spec < 1 || spec > MW_META_SPEC_COUNT)
            detail = "spec 1 or 2";
        else if (spec == activeSpec)
            detail = Acore::StringFormat("spec {} is already active", spec);
        else if (m_mwMeta->specSwitch.active)
            detail = Acore::StringFormat("a switch to spec {} is already under way", m_mwMeta->specSwitch.spec);
        else if (IsClassSwitchPending() || IsProfileSwapReloading())
            detail = "a class switch is under way";
        else if (IsBeingTeleported())
            detail = "being teleported";
        else if (char const* reason = GetMetaNotNowReason(this))
            detail = reason;
        else
            result = MW_META_RESULT_OK;
    }
    uint32 waitMs = 0;
    if (result == MW_META_RESULT_OK && _IsMetaApplyRateLimited(waitMs))
    {
        detail = Acore::StringFormat("one change per {} ms: {} ms to wait", sMWMetaMgr->GetInt(MWMetaMgr::SETTING_APPLY_INTERVAL_MS), waitMs);
        result = MW_META_RESULT_BUSY;
    }
    uint32 const spellId = uint32(std::max(sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SPEC_SWITCH_SPELL), 0));
    if (result == MW_META_RESULT_OK && spellId && !sSpellMgr->GetSpellInfo(spellId))
    {
        LOG_ERROR(LOG_NAME, "Player::StartMetaSpecSwitch: MW.Meta.SpecSwitchSpell {} does not exist, so player {} ({}) cannot switch Meta specs", spellId, GetName(),
            GetGUID().GetCounter());
        detail = Acore::StringFormat("MW.Meta.SpecSwitchSpell {} does not exist", spellId);
        result = MW_META_RESULT_CANNOT_SWITCH;
    }
    // Review S1 (spec 4.4): never the stock dual spec spells (they switch the WoW talent spec too), never 86921 (mod-everquest's .class change) and
    // never the class switch's own cast (MW.ClassSwitch.PlayerRequestSpell).  Checked at each use, so a .mwmeta tune or .reload config is covered too
    if (result == MW_META_RESULT_OK && spellId && (spellId == 63644 || spellId == 63645 || spellId == 86921 || spellId == sMWClassMgr->GetPlayerRequestSpell()))
    {
        LOG_ERROR(LOG_NAME, "Player::StartMetaSpecSwitch: MW.Meta.SpecSwitchSpell {} is a spell research 30 section 4.4 forbids (63644, 63645, 86921 or "
            "MW.ClassSwitch.PlayerRequestSpell {}), so player {} ({}) cannot switch Meta specs", spellId, sMWClassMgr->GetPlayerRequestSpell(), GetName(),
            GetGUID().GetCounter());
        detail = Acore::StringFormat("MW.Meta.SpecSwitchSpell {} is a forbidden spell (spec 4.4)", spellId);
        result = MW_META_RESULT_CANNOT_SWITCH;
    }
    // Review N4: in spell mode a cast of the player's own under way is not replaced
    if (result == MW_META_RESULT_OK && spellId && IsNonMeleeSpellCast(false))
    {
        detail = "casting another spell";
        result = MW_META_RESULT_CANNOT_SWITCH;
    }
    if (result != MW_META_RESULT_OK)
        return _EndMetaOp(result, who, "StartMetaSpecSwitch", detail);

    MWMetaSpecSwitch& specSwitch = m_mwMeta->specSwitch;
    specSwitch = MWMetaSpecSwitch();
    specSwitch.active = true;
    specSwitch.combo = combo;
    specSwitch.spec = spec;
    specSwitch.spellId = spellId;
    specSwitch.startMs = getMSTime();
    specSwitch.durationMs = spellId ? 0 : uint32(std::max(sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SPEC_SWITCH_MS), 0));
    specSwitch.mapId = GetMapId();
    specSwitch.transportGuid = GetTransGUID().GetRawValue();
    if (specSwitch.transportGuid)
    {
        specSwitch.x = GetTransOffsetX();
        specSwitch.y = GetTransOffsetY();
        specSwitch.z = GetTransOffsetZ();
    }
    else
    {
        specSwitch.x = GetPositionX();
        specSwitch.y = GetPositionY();
        specSwitch.z = GetPositionZ();
    }
    specSwitch.role = m_mwClassSet.role;
    specSwitch.secondaryRole = m_mwClassSet.secondaryRole;
    // The cast is the player's own, as the class switch's (PlayerClassSwitch.cpp BeginClassSwitch): it can be refused, pushed back or interrupted.  An
    // instant spell lands inside CastSpell (castLanded), so the switch is set first
    if (spellId)
    {
        SpellCastResult const castResult = CastSpell(this, spellId, false);
        if (castResult != SPELL_CAST_OK)
        {
            m_mwMeta->specSwitch = MWMetaSpecSwitch();
            detail = Acore::StringFormat("the cast of spell {} failed (cast result {})", spellId, uint32(castResult));
            return _EndMetaOp(MW_META_RESULT_CANNOT_SWITCH, who, "StartMetaSpecSwitch", detail);
        }
    }
    m_mwMeta->applyStamped = true;
    m_mwMeta->lastApplyMs = getMSTime();
    LOG_INFO(LOG_NAME, "Player::StartMetaSpecSwitch: player {} ({}) by {}: {} ({} {} {} {}) spec {} -> {}, roles {} {}: {}", GetName(), GetGUID().GetCounter(), who,
        GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, spec == 1 ? 2 : 1, spec, m_mwClassSet.role, m_mwClassSet.secondaryRole,
        spellId ? Acore::StringFormat("spell {}", spellId) : Acore::StringFormat("timer {} ms", specSwitch.durationMs));
    detail = spellId ? Acore::StringFormat("casting spell {}", spellId) : Acore::StringFormat("lands in {} ms", specSwitch.durationMs);
    m_mwMeta->lastResult = MW_META_RESULT_OK;
    _OnMetaStateChanged("a spec switch started", false);
    return MW_META_RESULT_OK;
}

// Op 3, and every cancel (spec 4.4: a move, combat, death, a class switch starting, logout).  A cancel changes nothing (lastResult 11)
bool Player::CancelMetaSpecSwitch(char const* why, bool interruptCast)
{
    if (!m_mwMeta || !m_mwMeta->specSwitch.active)
        return false;
    MWMetaSpecSwitch const cancelled = m_mwMeta->specSwitch;
    m_mwMeta->specSwitch = MWMetaSpecSwitch();
    if (interruptCast && cancelled.spellId)
    {
        Spell* spell = GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (spell && spell->m_spellInfo->Id == cancelled.spellId && spell->getState() != SPELL_STATE_FINISHED)
            InterruptSpell(CURRENT_GENERIC_SPELL, false, false, true);
    }
    m_mwMeta->lastResult = MW_META_RESULT_SWITCH_CANCELLED;
    LOG_INFO(LOG_NAME, "Player::CancelMetaSpecSwitch: player {} ({}): the switch of {} to spec {} cancelled ({}) after {} ms; nothing changed", GetName(),
        GetGUID().GetCounter(), GetMetaComboText(cancelled.combo), cancelled.spec, why, getMSTimeDiff(cancelled.startMs, getMSTime()));
    _OnMetaStateChanged("a spec switch cancelled", false);
    return true;
}

bool Player::IsMetaSpecSwitching() const
{
    return m_mwMeta && m_mwMeta->specSwitch.active;
}

uint32 Player::GetMetaSpecSwitchMsLeft() const
{
    if (!IsMetaSpecSwitching())
        return 0;
    MWMetaSpecSwitch const& specSwitch = m_mwMeta->specSwitch;
    if (specSwitch.spellId)
    {
        if (specSwitch.castLanded)
            return 0;
        Spell* spell = GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (spell && spell->m_spellInfo->Id == specSwitch.spellId)
            return uint32(std::max<int32>(spell->GetCastTimeRemaining(), 0));
        return 0;
    }
    uint32 const elapsed = getMSTimeDiff(specSwitch.startMs, getMSTime());
    return elapsed >= specSwitch.durationMs ? 0 : specSwitch.durationMs - elapsed;
}

void Player::OnMetaSpecSwitchCastLanded(uint32 spellId)
{
    if (m_mwMeta && m_mwMeta->specSwitch.active && m_mwMeta->specSwitch.spellId != 0 && m_mwMeta->specSwitch.spellId == spellId)
        m_mwMeta->specSwitch.castLanded = true;
}

// Player::Update while a switch is under way: the cancels first (plan B2: a move is a position more than 0.1 yd from where it started, checked every
// tick, or another map), then the landing
void Player::_UpdateMetaSpecSwitch()
{
    MWMetaState& state = *m_mwMeta;
    MWMetaSpecSwitch const& specSwitch = state.specSwitch;
    char const* cancel = nullptr;
    if (!state.loaded || !sMWMetaMgr->IsEnabled())
        cancel = "Meta Progression is off";
    else if (!GetSession() || GetSession()->IsLoggingOut())
        cancel = "logout";
    else if (IsClassSwitchPending() || IsProfileSwapReloading())
        cancel = "a class switch";
    else if (!IsAlive())
        cancel = "death";
    else if (IsInCombat())
        cancel = "combat";
    else if (IsBeingTeleported())
        cancel = "a teleport";                      // review N1: a near teleport moves the character only at its ack
    else if (GetMapId() != specSwitch.mapId || GetTransGUID().GetRawValue() != specSwitch.transportGuid)
        cancel = "a move";                          // another map, or a transport boarded, left or changed (review S2)
    else if (specSwitch.transportGuid ? Position(GetTransOffsetX(), GetTransOffsetY(), GetTransOffsetZ()).GetExactDist(specSwitch.x, specSwitch.y,
        specSwitch.z) > 0.1f : GetExactDist(specSwitch.x, specSwitch.y, specSwitch.z) > 0.1f)
        cancel = "a move";                          // on a transport its offset there, else the world position (review S2)
    else if (GetMetaLiveCombo() != specSwitch.combo)
        cancel = "the class pair changed";
    else if (m_mwClassSet.role != specSwitch.role || m_mwClassSet.secondaryRole != specSwitch.secondaryRole)
        cancel = "the roles changed";               // review N2: a role change (and its reset of every layout) lands nothing
    else if (specSwitch.spellId && !specSwitch.castLanded)
    {
        Spell* spell = GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell || spell->m_spellInfo->Id != specSwitch.spellId || spell->getState() == SPELL_STATE_FINISHED)
            cancel = "the cast was interrupted";
    }
    if (cancel)
    {
        CancelMetaSpecSwitch(cancel, true);
        return;
    }

    bool const done = specSwitch.spellId ? specSwitch.castLanded : getMSTimeDiff(specSwitch.startMs, getMSTime()) >= specSwitch.durationMs;
    if (!done)
        return;
    MWMetaSpecSwitch const landed = specSwitch;
    state.specSwitch = MWMetaSpecSwitch();
    _FlipMetaSpec(landed.combo, landed.spec, "a spec switch landed");
}

// The one spec flip (a landing, .mwmeta spec): active_spec, switched_at, stateSeq, the row written at the next update, one line (spec 4.4)
void Player::_FlipMetaSpec(MWMetaCombo const& combo, uint8 spec, char const* why)
{
    MWMetaState& state = *m_mwMeta;
    MWMetaCopy& copy = state.copies[combo];
    uint8 const oldSpec = copy.activeSpec;
    copy.activeSpec = spec;
    copy.switchedAt = uint32(GameTime::GetGameTime().count());
    copy.rowDirty = true;
    ++state.stateSeq;
    state.dirty = true;
    state.writePending = true;
    state.lastResult = MW_META_RESULT_OK;
    MWMetaPoints points;
    GetMetaPoints(combo, points);
    LOG_INFO(LOG_NAME, "Player::_FlipMetaSpec: player {} ({}): {} ({} {} {} {}) spec {} -> {} ({}), roles {} {}; {} held, spent {} of {}; state {}", GetName(),
        GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, oldSpec, spec, why, m_mwClassSet.role,
        m_mwClassSet.secondaryRole, copy.held[spec - 1].size(), points.spent, points.total, state.stateSeq);
    _AddMetaLine(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_SPEC_ACTIVE), spec, GetMetaComboText(combo)));
    _OnMetaStateChanged(why, true);
}

// .mwmeta spec (spec 8.5: "switches at once, no cast; for proofs"): no combat, place or rate check; a switch under way is cancelled first
bool Player::SetMetaSpecNow(uint8 spec, std::string const& who, std::string& detail, bool& changed)
{
    detail.clear();
    changed = false;
    if (!m_mwMeta || !m_mwMeta->loaded)
    {
        detail = "no Meta state loaded";
        return false;
    }
    if (!sMWMetaMgr->IsEnabled())
    {
        detail = "Meta Progression is off";
        return false;
    }
    if (_IsMetaPointsWaiting())
    {
        detail = "loading, in a class switch's reload or out of the world";
        return false;
    }
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (!combo.IsSet())
    {
        detail = "no live class pair";
        return false;
    }
    if (spec < 1 || spec > MW_META_SPEC_COUNT)
    {
        detail = "spec 1 or 2";
        return false;
    }
    auto copyItr = m_mwMeta->copies.find(combo);
    uint8 const activeSpec = copyItr != m_mwMeta->copies.end() ? copyItr->second.activeSpec : 1;
    if (spec == activeSpec)
    {
        detail = Acore::StringFormat("spec {} is already active; nothing changed", spec);
        // Review S5: the outcome still reaches the end point (a switch under way to the other spec is left running)
        m_mwMeta->lastResult = MW_META_RESULT_OK;
        _OnMetaStateChanged("a GM spec change", false);
        return true;
    }
    changed = true;
    CancelMetaSpecSwitch("a GM spec change", true);
    LOG_INFO(LOG_NAME, "Player::SetMetaSpecNow: player {} ({}) by {}: spec {} -> {} at once", GetName(), GetGUID().GetCounter(), who, activeSpec, spec);
    _FlipMetaSpec(combo, spec, "a GM spec change");
    detail = Acore::StringFormat("spec {} -> {}", activeSpec, spec);
    return true;
}

// Spec 4.2 (review S4): "If free ever goes below 0 (only when test grants are switched off), the live layout is reset to its two start nodes, with one
// chat line."  Free falls only when the total falls: test points revoked or no longer counted (.mwmeta revoke; MW.Meta.TestGrants 0 by .mwmeta tune
// or .reload config, which ask it of every online player through writePending), or a grid change that raised a cost (seen at the login's first update).  Run from
// _UpdateMetaPoints, after its recompute: the login's first update, a peak or level change, a class set change or switch (a new live copy), a spec
// landing, every Meta write.  Only the live layout (the live pair's active spec) with the roles set (4.6: no live layout without them); a spec or copy
// made live later is checked then.  Earned, astral and test points are untouched; nothing is charged
void Player::_ResetMetaIfOverspent()
{
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled() || !HasClassMatrixAttributes() || _IsMetaPointsWaiting())
        return;
    MWMetaState& state = *m_mwMeta;
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (!combo.IsSet())
        return;
    auto copyItr = state.copies.find(combo);
    if (copyItr == state.copies.end())
        return;
    MWMetaCopy& copy = copyItr->second;
    std::map<uint16, MWMetaHeldNode>& held = copy.held[copy.activeSpec - 1];
    if (held.empty())
        return;
    MWMetaPoints points;
    GetMetaPoints(combo, points);
    if (points.free >= 0)
        return;

    size_t const freed = held.size();
    held.clear();
    copy.layoutDirty[copy.activeSpec - 1] = true;
    if (!copy.hasRow)
        copy.rowDirty = true;
    ++state.stateSeq;
    state.dirty = true;
    state.writePending = true;
    LOG_INFO(LOG_NAME, "Player::_ResetMetaIfOverspent: player {} ({}): {} ({} {} {} {}) spec {}: spent {} of {} (free {}; test {}{}): the live layout reset to its "
        "starts, {} held nodes freed; state {}", GetName(), GetGUID().GetCounter(), GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey,
        copy.activeSpec, points.spent, points.total, points.free, points.test, points.testCounted ? "" : " not counted", freed, state.stateSeq);
    _AddMetaLine(GetMWMetaLine(MW_META_LINE_OVERSPENT));
    _OnMetaStateChanged("free below 0 (spec 4.2)", true);
}

// ====================================================================== the bonus vector (30-M3a-core)

static_assert(Player::MW_META_BONUS_SLOTS == MW_META_STAT_COUNT, "Player::m_mwMetaBonus holds one total per Meta stat id (MWMeta.h)");

std::string GetMWMetaBonusText(MWMetaBonusVector const& bonus, MWMetaStatMask const& cappedMask)
{
    std::string text;
    for (uint8 stat = 1; stat < MW_META_STAT_COUNT; ++stat)
    {
        if (bonus[stat] == 0.0f)
            continue;
        MWMetaStatInfo const* info = GetMWMetaStatInfo(stat);
        text += Acore::StringFormat("{}{} {} {}{}", text.empty() ? "" : ", ", uint32(stat), info ? info->name : "?", bonus[stat],
            cappedMask.test(stat) ? " (cap)" : "");
    }
    return text.empty() ? std::string("all 0") : text;
}

// The vector from the live layout (spec 6.2's order: effects summed, world tags filtered, caps applied, PvP scale applied).  No side effects.  All 0
// while Meta Progression is off, with the roles unset (D1314: no live layout) or with no live pair
void Player::_BuildMetaBonus(std::array<float, MW_META_BONUS_SLOTS>& bonus, std::bitset<MW_META_BONUS_SLOTS>& cappedMask, bool& hasOutOfCombat, bool& inCombat,
    float& scale) const
{
    bonus.fill(0.0f);
    cappedMask.reset();
    hasOutOfCombat = false;
    inCombat = IsInCombat();
    // The scale of the map stood on, read before any return (review N1), so _OnMetaMapArrival compares it exactly even for an all-0 vector
    scale = 1.0f;
    if (Map* map = FindMap(); map && map->IsBattlegroundOrArena())
        scale = sMWMetaMgr->GetFloat(MWMetaMgr::SETTING_PVP_SCALE);
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled() || !HasClassMatrixAttributes())
        return;
    MWMetaState const& state = *m_mwMeta;
    MWMetaCombo const combo = GetMetaLiveCombo();
    if (!combo.IsSet())
        return;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();

    // Both roles' start nodes give their effects (MQ21, plan B4 item 15), then the held nodes of the live layout (D1757).  A role change that
    // OnMetaLiveLayoutMaybeChanged has not seen yet (the roles a class switch lands, before its tail empties every layout, D1884) leaves only the
    // starts, as that reset will (spec risk 4: the live layout is derived here, never trusted from a writer)
    std::vector<uint16> nodes;
    GetMetaLiveStarts(nodes);
    bool const resetPending = (state.seenRole != MW_ROLE_UNSET || state.seenSecondaryRole != MW_ROLE_UNSET) &&
        (m_mwClassSet.role != state.seenRole || m_mwClassSet.secondaryRole != state.seenSecondaryRole);
    if (!resetPending)
    {
        auto copyItr = state.copies.find(combo);
        if (copyItr != state.copies.end())
            for (auto const& [id, heldNode] : copyItr->second.held[copyItr->second.activeSpec - 1])
                nodes.push_back(id);
    }

    // Spec 6.5 (D1893): a world-tagged node counts while a class of that world is the Primary or the Secondary (never the Bonus)
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    MWActiveClass const& secondary = m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY];
    for (uint16 id : nodes)
    {
        MWMetaNode const* node = grid.GetNode(id);
        if (!node)
            continue;       // gone from the grid: refunded at the next login (_RefundMetaForGridChange)
        if (node->worldTag != MW_META_WORLD_TAG_NONE && !(primary.IsSet() && primary.cls.world == node->worldTag) &&
            !(secondary.IsSet() && secondary.cls.world == node->worldTag))
            continue;
        for (MWMetaEffect const& effect : node->effects)
        {
            if (effect.stat == MW_META_STAT_NONE || effect.stat >= MW_META_STAT_COUNT)
                continue;   // never in a valid grid (the validator)
            if (effect.flags & MW_META_EFFECT_OUT_OF_COMBAT)
            {
                hasOutOfCombat = true;
                if (inCombat)
                    continue;
            }
            bonus[effect.stat] += effect.value;
        }
    }

    // Spec 10.1 (D1343): each total within its mw_meta_cap row (no row, or a NULL bound: no clamp).  A total of 0 (nothing of the stat in the layout)
    // is never moved by a cap, so a cap row alone never gives a bonus
    for (auto const& [stat, cap] : grid.caps)
    {
        if (stat >= MW_META_STAT_COUNT || bonus[stat] == 0.0f)
            continue;
        float& total = bonus[stat];
        if (cap.hasMax && total > cap.maxTotal)
        {
            total = cap.maxTotal;
            cappedMask.set(stat);
        }
        else if (cap.hasMin && total < cap.minTotal)
        {
            total = cap.minTotal;
            cappedMask.set(stat);
        }
    }

    // Integrator T1150 (OQ2): open-world flagged PvP scaling must be built before PvPScale is set != 1 (BG and arena maps only today).
    // Spec 10.3 (D1345, D1894): every total times MW.Meta.PvPScale on a battleground or arena map (1.0 by default: nothing changes).  Spec 10.3's
    // "or flagged PvP and fighting a player" is not built (plan B3 names only the battleground and arena maps; NOTES, an owner question).
    // 30-M3b-core (C0f, T3; M3a risk 11): the scale skips the keystone and mechanic slots (unit kind mech): a keystone is held or not, its numbers
    // are its handler's, and a scale of 0 must not switch one off.  Flats and points are scaled like percents (a module floors whole-number stats
    // at its read)
    if (scale != 1.0f)
        for (uint16 stat = 1; stat < MW_META_STAT_COUNT; ++stat)
            if (bonus[stat] != 0.0f)
                if (MWMetaStatInfo const* info = GetMWMetaStatInfo(stat); !info || info->unit != MW_META_STAT_UNIT_MECH)
                    bonus[stat] *= scale;
}

bool Player::RecomputeMetaBonus(char const* why, bool memoryOnly, bool quiet)
{
    std::array<float, MW_META_BONUS_SLOTS> bonus;
    MWMetaStatMask cappedMask;
    bool hasOutOfCombat = false;
    bool inCombat = false;
    float scale = 1.0f;
    _BuildMetaBonus(bonus, cappedMask, hasOutOfCombat, inCombat, scale);
    bool const changed = bonus != m_mwMetaBonus;
    // No state (nothing loaded): the build is all 0, as the vector has always been
    if (!m_mwMeta)
        return false;
    MWMetaState& state = *m_mwMeta;
    std::array<float, MW_META_BONUS_SLOTS> const old = m_mwMetaBonus;
    m_mwMetaBonus = bonus;
    state.bonusDirty = false;
    state.bonusHasOutOfCombat = hasOutOfCombat;
    state.bonusBuiltInCombat = inCombat;
    state.bonusBuiltScale = scale;
    state.bonusCappedMask = cappedMask;
    state.bonusUnapplied = m_mwMetaBonus != state.bonusApplied;
    // 30-M3b-core: the 1 s Meta tick runs only while a regeneration slot is above 0 (Player::Update: one load and one branch otherwise)
    state.bonusHasTick = m_mwMetaBonus[MW_META_STAT_HEALTH_REGEN_PCT] > 0.0f || m_mwMetaBonus[MW_META_STAT_POWER_REGEN_PCT] > 0.0f ||
        m_mwMetaBonus[MW_META_STAT_PET_HEALTH_REGEN_PCT] > 0.0f;
    if (!state.bonusHasTick)
    {
        state.regenTimerMs = 0;
        state.regenHealthCarry = 0.0f;
        state.regenPowerCarry[0] = state.regenPowerCarry[1] = state.regenPowerCarry[2] = 0.0f;
        state.regenPetCarry.clear();
    }
    bool const waits = memoryOnly || _IsMetaPointsWaiting();
    if (changed)
    {
        ++state.bonusComputes;
        if (quiet)
            LOG_DEBUG(LOG_NAME, "Player::RecomputeMetaBonus: player {} ({}) ({}): [{}] (was [{}]); {}", GetName(), GetGUID().GetCounter(), why,
                GetMWMetaBonusText(m_mwMetaBonus, cappedMask), GetMWMetaBonusText(old, MWMetaStatMask()), waits ? "stored" : "applied");
        else
            LOG_INFO(LOG_NAME, "Player::RecomputeMetaBonus: player {} ({}) ({}): [{}] (was [{}]); in combat {}, out-of-combat effects {}, PvP scale {}; {}", GetName(),
                GetGUID().GetCounter(), why, GetMWMetaBonusText(m_mwMetaBonus, cappedMask), GetMWMetaBonusText(old, MWMetaStatMask()), inCombat ? "yes" : "no",
                hasOutOfCombat ? "yes" : "no", scale, waits ? "stored (memory only: applied at the next update in the world)" : "applied");
    }
    // Loading, a class switch before or inside its reload, out of the world: the load's own UpdateAllStats reads the vector; the speeds and the hook
    // follow at the next update in the world (_UpdateMetaBonus)
    if (waits)
        return changed;
    if (state.bonusUnapplied)
        _ApplyMetaBonus(why);
    return changed;
}

// The stored vector into the numbers (D1322): UpdateAllStats works out every stat with UpdateMaxHealth (read site 1) and UpdateAllMaxPowers (read site
// 2) inside it (StatSystem.cpp), and with them the stored chances (30-M3b-core: 7 crit chance, 43 hit chance, through UpdateAllRatings and the crit
// updates); the run, swim and flight speeds (read site 10; C1: flight too); the attack timers (8, a delta); the controlled units' max health (48,
// only when its total changed); then the modules (OnPlayerMetaBonusChanged: Ragnarok's status calc, City of Heroes' attribute totals, the keystone
// handlers).  notify false (30-M3b: a game form's start or end, bonusFormRefresh): the same numbers again without the hook, the vector being unchanged.
// The per-hit sites (3-6, 9, 17, 40-42, 45-47, 50) and the tick (11, 12, 49) read the vector live and need nothing here
void Player::_ApplyMetaBonus(char const* why, bool notify)
{
    MWMetaState& state = *m_mwMeta;
    bool const petHealthChanged = state.bonusApplied[MW_META_STAT_PET_MAX_HEALTH_PCT] != m_mwMetaBonus[MW_META_STAT_PET_MAX_HEALTH_PCT];
    state.bonusApplied = m_mwMetaBonus;
    state.bonusUnapplied = false;
    state.bonusFormRefresh = false;
    ++state.bonusApplies;
    UpdateAllStats();
    // Review N11: a form refresh (notify false) leaves 10 as it was, so the speeds are sent again only for a player holding it
    if (notify || GetMetaBonus(MW_META_STAT_MOVE_SPEED_PCT) != 0.0f)
    {
        UpdateSpeed(MOVE_RUN, true);
        UpdateSpeed(MOVE_SWIM, true);
        UpdateSpeed(MOVE_FLIGHT, true);
    }
    _ApplyMetaAttackSpeed();
    if (petHealthChanged)
        _RefreshMetaControlledHealth();
    LOG_DEBUG(LOG_NAME, "Player::_ApplyMetaBonus: player {} ({}) ({}): stats, speeds and attack timers worked out{}; apply {}", GetName(),
        GetGUID().GetCounter(), why, notify ? ", OnPlayerMetaBonusChanged" : " (no hook: the vector did not change)", state.bonusApplies);
    if (notify)
        sScriptMgr->OnPlayerMetaBonusChanged(this);
}

// Player::Update, while bonusDirty, bonusUnapplied or bonusFormRefresh: worked out again (and applied when it differs from what the stats saw) once in
// the world; a game form's start or end alone applies the same vector again without the hook (30-M3b-core)
void Player::_UpdateMetaBonus()
{
    if (_IsMetaPointsWaiting())
        return;
    MWMetaState& state = *m_mwMeta;
    if (state.bonusDirty || state.bonusUnapplied)
    {
        // A dirty mark from a combat state change alone (the build's combat state differs from now) logs at DEBUG, as before review S1
        bool const combat = state.bonusDirty && state.bonusHasOutOfCombat && state.bonusBuiltInCombat != IsInCombat();
        bool const changed = RecomputeMetaBonus(combat ? (IsInCombat() ? "combat entered" : "combat left") : state.bonusDirty ? "a setting or the map changed" :
            "the first update in the world since a compute while loading or reloading", false, combat);
        // 30-M4 (review S1): a vector a setting or a map's PvP scale changed goes to the client's stat block (combat is left out: NOTES risk 2)
        if (changed && !combat)
            state.stateSendPending = true;
    }
    // _ApplyMetaBonus clears it: nothing more when the recompute above applied
    if (state.bonusFormRefresh)
        _ApplyMetaBonus("a game form started or ended", false);
}

// 30-M3b-core (BeginGameForm, EndGameForm): the form-dependent numbers at the next update in the world (never inside the form's own transition).  A
// vector all 0 with no attack speed on the timers has nothing that depends on the form
void Player::OnMetaGameFormChanged()
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    bool held = m_mwMeta->attackSpeedApplied != 0.0f;
    for (std::size_t stat = 1; !held && stat < m_mwMetaBonus.size(); ++stat)
        held = m_mwMetaBonus[stat] != 0.0f;
    if (held)
        m_mwMeta->bonusFormRefresh = true;
}

// 30-M3b-core (C0c, the form rule of PROPOSAL section 0): the engine playing now is the game form's world while one is on, else the core's (WoW, EQ)
bool Player::IsMetaStatLiveHere(uint16 stat) const
{
    MWMetaStatInfo const* info = GetMWMetaStatInfo(stat);
    if (!info)
        return false;
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE)
        return (info->worlds & MW_META_WORLDS_CORE) != 0;
    return m_mwGameFormWorld < 16 && (info->worlds & (1u << m_mwGameFormWorld)) != 0;
}

// 30-M3b-core (stat 46, probes p46/p46b; scratch COOLDOWN-CLIENT.md): the cooldowns Meta changed since the last flush, reset on the client to the
// server's time.  The client keeps every lock entry and reports the one ending last, so the go's full-length entry has to go first: SMSG_CLEAR_COOLDOWN
// (spell id, the player's guid) drops every client entry for the spell, then SMSG_SPELL_COOLDOWN (guid, flags, spell id, ms) adds the new one from
// receipt.  SMSG_MODIFY_COOLDOWN after the go did not apply (p46b).  Flag INCLUDE_GCD (instant casts with a GCD only, decided when queued) puts back the
// GCD entry the clear removed; a cast with a cast time gets 0, or the client would add an extra GCD after it.  An explicit time leaves the client no
// category lock (NOTES N3).  The server's own cooldown is not touched.  Called after the cast's SMSG_SPELL_GO (Spell::_cast), after SMSG_COOLDOWN_EVENT
// (Player::SendCooldownEvent), and by Player::Update for anything left.  One load and one branch when nothing is queued.
// T1249 (probe p49): onlySpellId != 0 sends and drops that spell's entries only.  A spell triggered at the launch phase (SPELL_EFFECT_TRIGGER_SPELL, e.g.
// Bloodrage 2687 -> 29131) is cast whole between its parent's SendSpellCooldown (which queued the parent's entry) and the parent's SMSG_SPELL_GO; a full
// flush there sent the parent's clear + time BEFORE the parent's go, whose full-length entry then outranked it on the client (60 s kept, not 45)
void Player::FlushMetaCooldownDeltas(uint32 onlySpellId)
{
    if (!m_mwMeta || m_mwMeta->cooldownDeltas.empty())
        return;
    std::vector<MWMetaState::MetaClientCooldown>& q = m_mwMeta->cooldownDeltas;
    size_t sent = 0;
    for (auto it = q.begin(); it != q.end();)
    {
        if (onlySpellId && it->spellId != onlySpellId)
        {
            ++it;
            continue;
        }
        SendClearCooldown(it->spellId, this);
        WorldPacket data;
        BuildCooldownPacket(data, it->flags, it->spellId, it->lockMs);
        SendDirectMessage(&data);
        it = q.erase(it);
        ++sent;
    }
    if (sent)
        LOG_DEBUG(LOG_NAME, "Player::FlushMetaCooldownDeltas: player {} ({}): {} cooldown change(s) sent (spell {}), {} left", GetName(),
            GetGUID().GetCounter(), sent, onlySpellId, q.size());
}

// 30-M3b-core review Q4: the class switch's own cast (while that switch is pending) and the Meta spec switch spell are system actions, gated by their own
// rules and stat 18: Cast Time (9) and Ability Cooldown (46) never touch them
bool Player::IsMetaSystemCast(uint32 spellId) const
{
    if (!spellId)
        return false;
    if (m_mwClassSwitch.pending && m_mwClassSwitch.castSpellId == spellId)
        return true;
    int32 const specSwitchSpell = sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SPEC_SWITCH_SPELL);
    return specSwitchSpell > 0 && uint32(specSwitchSpell) == spellId;
}

bool Player::IsMetaStatCapped(uint16 stat) const
{
    return m_mwMeta && stat < MW_META_STAT_COUNT && m_mwMeta->bonusCappedMask.test(stat);
}

// 30-M3b-core (C3, T11): a creature a player controls: a pet, a guardian (Dancing Rune Weapon too), a minion or a charmed creature, never a vehicle (the
// player drives it).  IsControlledByPlayer first, so an uncontrolled creature costs one load and one branch.  A totem is a creature the player owns:
// a caller leaves it out where it must (the damage sites send a totem's damage through its owner before they get here; 48 and 49 skip totems)
float Player::GetMetaControllerBonus(Unit const* unit, MWMetaStat stat)
{
    if (!unit || !unit->IsControlledByPlayer() || !unit->IsCreature() || unit->IsVehicle())
        return 0.0f;
    Player const* controller = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    return controller ? controller->GetMetaBonus(stat) : 0.0f;
}

// 30-M3b-core, read site 8 (AttackSpeedPct; PROPOSAL 1.1 row 8): the attack timers of all three attacks through Unit::ApplyAttackTimePercentMod, as a
// haste aura does (a positive total shortens the swing time by the factor 1 + total / 100 of speed).  A delta (plan R10): the total on the timers now is
// taken off before the new one goes on.  Skipped in a game form (the form's engine owns its attack speed: Ragnarok's ASPD, 30-M5), so the form's start
// and end apply it again (bonusFormRefresh).  The timers' percent and the state both live as long as the Player object (a class switch's reload keeps
// them; nothing else resets m_modAttackSpeedPct)
void Player::_ApplyMetaAttackSpeed()
{
    MWMetaState& state = *m_mwMeta;
    float const want = GetMetaReadBonus(MW_META_STAT_ATTACK_SPEED_PCT, true);
    if (want == state.attackSpeedApplied)
        return;
    for (uint8 att = BASE_ATTACK; att < MAX_ATTACK; ++att)
    {
        if (state.attackSpeedApplied != 0.0f)
            ApplyAttackTimePercentMod(WeaponAttackType(att), state.attackSpeedApplied, false);
        if (want != 0.0f)
            ApplyAttackTimePercentMod(WeaponAttackType(att), want, true);
    }
    LOG_DEBUG(LOG_NAME, "Player::_ApplyMetaAttackSpeed: player {} ({}): attack speed {} -> {}", GetName(), GetGUID().GetCounter(), state.attackSpeedApplied, want);
    state.attackSpeedApplied = want;
}

// 30-M3b-core (48, PetMaxHealthPct): the max health of every creature the player controls is worked out again; the read is in Guardian::UpdateMaxHealth
// (pets, guardians) and Creature::UpdateMaxHealth (a charmed creature), each through GetMetaControllerBonus, so nothing is stored per unit and the
// end of a charm needs no revert beyond working it out once more (Unit::RemoveCharmedBy).
// LC-1 (round 35, SHARED LC-2): a unit marked !CanModifyStats() has its maxima computed by a module's engine (Ragnarok's followers and homunculi),
// which applies 48 itself; the core never recomputes it here (UpdateMaxHealth would overwrite the module's value with the stock formula)
void Player::_RefreshMetaControlledHealth()
{
    for (Unit* unit : m_Controlled)
        if (unit && unit->IsCreature() && !unit->IsTotem() && !unit->IsVehicle() && unit->CanModifyStats())
            unit->UpdateMaxHealth();
}

// 30-M3b-core: the 1 s Meta tick (T6: in and out of combat; never the stock regeneration rate), Player::Update while bonusHasTick.  Each second (at most
// 5 seconds caught up after a long update), while alive and in the world:
//   11 HealthRegenPct: the player's health + Max HP x total / 100;
//   12 PowerRegenPct: each Mystic Resource the player has (mana, Ragnarok SP, City of Heroes endurance; never rage, energy or runic power) + its max x
//      total / 100 / 5 (the total is per 5 seconds);
//   49 PetHealthRegenPct: every living creature the player controls (pets, guardians, charmed creatures; not totems, not vehicles) + its Max HP x
//      total / 100.
// Whole points are given; the fraction is carried to the next second (per pool, per pet), so the amount over time is exact.  A full bar carries nothing.
// Review S2: the tick honors what stops a heal or a regeneration, as the stock paths do:
//   - health (11, and each pet's for 49) is multiplied by the unit's healing-taken percent (SPELL_AURA_MOD_HEALING_PCT, the strongest reduction and
//     the strongest increase, as Unit::SpellHealingBonusTaken; floored at 0: Necrotic Aura stops it, Mortal Strike cuts it);
//   - a pool under SPELL_AURA_PREVENT_REGENERATE_POWER gets nothing (Player::Regenerate, Player::UpdateManaRegen);
//   - while OnPlayerCanRegenerate answers false (a game identity form regenerates by its own game's rules, Player::Update) the player's own 11 and 12
//     are not ticked here at all: that form's module applies them in its own regeneration (the contract: exactly one owner).  49 (pets) still ticks.
void Player::_UpdateMetaRegen(uint32 diff)
{
    MWMetaState& state = *m_mwMeta;
    state.regenTimerMs += diff;
    if (state.regenTimerMs < 1000)
        return;
    uint32 const seconds = std::min<uint32>(state.regenTimerMs / 1000, 5);
    state.regenTimerMs %= 1000;
    if (!IsAlive() || _IsMetaPointsWaiting())
        return;

    // A whole amount from an exact one and the carried fraction; carry keeps the rest
    auto takeWhole = [](float exact, float& carry) -> uint32
    {
        if (exact <= 0.0f)
        {
            carry = 0.0f;
            return 0;
        }
        uint32 const whole = uint32(exact);
        carry = exact - float(whole);
        return whole;
    };

    // The healing-taken percent of a unit (review S2), as Unit::SpellHealingBonusTaken's aura part: one factor, never below 0
    auto healTakenFactor = [](Unit const* unit) -> float
    {
        float factor = 1.0f;
        if (int32 const reduction = unit->GetMaxNegativeAuraModifier(SPELL_AURA_MOD_HEALING_PCT))
            factor *= 1.0f + float(reduction) / 100.0f;
        if (int32 const increase = unit->GetMaxPositiveAuraModifier(SPELL_AURA_MOD_HEALING_PCT))
            factor *= 1.0f + float(increase) / 100.0f;
        return std::max(factor, 0.0f);
    };

    // A game form that regenerates by its own rules owns the player's 11 and 12 then (review S2; Player::Update's own test)
    bool const coreRegenerates = sScriptMgr->OnPlayerCanRegenerate(this);

    if (float const total = GetMetaBonus(MW_META_STAT_HEALTH_REGEN_PCT); coreRegenerates && total > 0.0f && GetHealth() < GetMaxHealth())
    {
        if (uint32 const whole = takeWhole(float(GetMaxHealth()) * total / 100.0f * float(seconds) * healTakenFactor(this) + state.regenHealthCarry,
            state.regenHealthCarry))
            ModifyHealth(int32(whole));
    }
    else
        state.regenHealthCarry = 0.0f;

    static Powers const MYSTIC_POOLS[3] = { POWER_MANA, POWER_RO_SP, POWER_COH_ENDURANCE };
    float const powerTotal = coreRegenerates ? GetMetaBonus(MW_META_STAT_POWER_REGEN_PCT) : 0.0f;
    for (uint8 i = 0; i < 3; ++i)
    {
        Powers const power = MYSTIC_POOLS[i];
        bool const blocked = powerTotal <= 0.0f || !HasActivePowerType(power) || HasAuraTypeWithMiscvalue(SPELL_AURA_PREVENT_REGENERATE_POWER, power + 1);
        uint32 const maxPower = blocked ? 0 : GetMaxPower(power);
        if (!maxPower || GetPower(power) >= maxPower)
        {
            state.regenPowerCarry[i] = 0.0f;
            continue;
        }
        if (uint32 const whole = takeWhole(float(maxPower) * powerTotal / 100.0f / 5.0f * float(seconds) + state.regenPowerCarry[i], state.regenPowerCarry[i]))
            ModifyPower(power, int32(whole));
    }

    std::map<uint64, float> petCarry;
    if (float const total = GetMetaBonus(MW_META_STAT_PET_HEALTH_REGEN_PCT); total > 0.0f)
    {
        for (Unit* unit : m_Controlled)
        {
            if (!unit || !unit->IsCreature() || unit->IsTotem() || unit->IsVehicle() || !unit->IsInWorld() || !unit->IsAlive())
                continue;
            uint32 const maxHealth = unit->GetMaxHealth();
            if (!maxHealth || unit->GetHealth() >= maxHealth)
                continue;
            uint64 const key = unit->GetGUID().GetRawValue();
            auto const itr = state.regenPetCarry.find(key);
            float carry = itr != state.regenPetCarry.end() ? itr->second : 0.0f;
            uint32 const whole = takeWhole(float(maxHealth) * total / 100.0f * float(seconds) * healTakenFactor(unit) + carry, carry);
            petCarry[key] = carry;
            if (whole)
                unit->ModifyHealth(int32(whole));
        }
    }
    state.regenPetCarry.swap(petCarry);
}

// Combat entered or left (Player::AtEnterCombat, Player::AtExitCombat, Unit::ClearInCombat): only an out-of-combat effect in the layout makes the
// vector depend on it (plan B3); a repeat call with the state unchanged does nothing.  Review S1: only marked here, worked out and applied at the next
// Player::Update (_UpdateMetaBonus), never inside CombatManager's state change (mid DealDamage, a spell hit, a death or an evade): no UpdateAllStats,
// speed packet or OnPlayerMetaBonusChanged from there.  At most one tick late
void Player::OnMetaCombatStateMaybeChanged()
{
    if (!m_mwMeta || !m_mwMeta->bonusHasOutOfCombat || m_mwMeta->bonusBuiltInCombat == IsInCombat())
        return;
    m_mwMeta->bonusDirty = true;
}

// SendInitialPacketsAfterAddToMap (a login, every map change): a battleground or arena map entered or left changes the vector only when the PvP scale
// there differs from the one it was built with (plan B3: only if MW.Meta.PvPScale is not 1); worked out at the next update
void Player::_OnMetaMapArrival()
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    float scale = 1.0f;
    if (Map* map = FindMap(); map && map->IsBattlegroundOrArena())
        scale = sMWMetaMgr->GetFloat(MWMetaMgr::SETTING_PVP_SCALE);
    if (scale != m_mwMeta->bonusBuiltScale)
        m_mwMeta->bonusDirty = true;
}

// ====================================================================== the wire (30-M4; spec 8.1-8.4; version 3 since 30-M4b)

namespace
{
    // A combination on the wire (spec 8): uint8 aWorld, uint32 aKey, uint8 bWorld, uint32 bKey, as stored: the Primary, then the Secondary (the
    // ordered pair since 2026-12-15; no Secondary: 255, 0)
    void PutMetaCombo(WorldPacket& data, MWMetaCombo const& combo)
    {
        data << uint8(combo.aWorld) << uint32(combo.aKey) << uint8(combo.bWorld) << uint32(combo.bKey);
    }

    uint16 ClampMeta16(uint64 value)
    {
        return uint16(std::min<uint64>(value, 0xFFFF));
    }

    uint8 ClampMeta8(uint64 value)
    {
        return uint8(std::min<uint64>(value, 0xFF));
    }

    // Spec 8.1 nextAt: the LEVEL that pays the class's next point; 0 when all of its points are paid or there is no answer (den 0).  Since
    // 2026-12-15 num counts level-ups (the default progress: min(peak, top) - 1 over top - 1), so the least num that pays (MWMetaMgr::GetNextAt)
    // is sent plus 1, which keeps the wire's meaning (the client prints "Next point at level N") and MW_META_WIRE_VERSION.  A world handler's
    // override counts its own level-ups (Ragnarok: base level-ups over the line's whole path), so its nextAt is that count plus 1
    uint16 GetMetaNextAt(uint16 half, uint16 den)
    {
        uint16 const at = sMWMetaMgr->GetNextAt(half, den);
        if (at == 0)
            return 0;
        return at >= 0xFFFF ? uint16(0xFFFF) : uint16(at + 1);
    }
}

bool Player::IsMetaEditable() const
{
    if (!m_mwMeta || !m_mwMeta->loaded || !sMWMetaMgr->IsEnabled() || _IsMetaPointsWaiting() || !HasClassMatrixAttributes() || !GetMetaLiveCombo().IsSet())
        return false;
    std::vector<uint16> starts;
    GetMetaLiveStarts(starts);
    return !starts.empty();
}

void Player::MarkMetaStateDirty()
{
    if (m_mwMeta && m_mwMeta->loaded)
        m_mwMeta->stateSendPending = true;
}

void Player::MarkMetaStateOwed(uint8 lastResult, uint32 echoApplyId, uint32 echoStateSeq)
{
    if (!m_mwMeta || !m_mwMeta->loaded)
        return;
    m_mwMeta->lastResult = lastResult;
    m_mwMeta->stateSendPending = true;
    // Review N2: an owed echo not yet sent is kept (the first dropped apply is echoed; a later window's excess then is not)
    if (echoApplyId != 0 && m_mwMeta->owedEchoApplyId == 0)
    {
        m_mwMeta->owedEchoApplyId = echoApplyId;
        m_mwMeta->owedEchoResult = lastResult;
        m_mwMeta->owedEchoStateSeq = echoStateSeq;
    }
}

// SMSG_MW_META_STATE, version 3 (spec 8.1; the byte layout in E:\MW\mw-dev\scratch\lane\m4b\NOTES.md, which supersedes lane\m4's).  Deviations
// from 8.1's text, all agreed or owed to the Integrator: the stat block's stat id is a uint16 (T1168/T1169); astralKill, astralQuest and sourcesSeq
// are 0 and flag 32 is never set until 30-M13 builds the astral sources; 30-M4b (plan metagrid 7, review OQ11): a 9-byte echo block after the stat
// block (uint32 echoApplyId, uint8 echoResult, uint32 echoStateSeq), all 0 unless this state answers a 0x56D.  No state loaded: every number 0 and
// lastResult 12.  Meta off: gridVersion 0, lastResult 12 (and echoResult 12 in an echo).  No side effects
void Player::BuildMetaStatePacket(WorldPacket& data, uint32 echoApplyId, uint8 echoResult, uint32 echoStateSeq) const
{
    MWMetaState const* state = (m_mwMeta && m_mwMeta->loaded) ? m_mwMeta.get() : nullptr;
    MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
    bool const roles = HasClassMatrixAttributes();
    MWMetaCombo const live = state ? GetMetaLiveCombo() : MWMetaCombo();
    MWMetaCopy const* liveCopy = nullptr;
    if (state && live.IsSet())
    {
        auto itr = state->copies.find(live);
        if (itr != state->copies.end())
            liveCopy = &itr->second;
    }
    uint8 const activeSpec = liveCopy ? liveCopy->activeSpec : 1;
    MWMetaPoints points;
    if (live.IsSet())
        GetMetaPoints(live, points);
    bool const switching = IsMetaSpecSwitching();
    // Review S2: Meta off (MW.Meta.Enable 0, no grid, a broken grid) says so: gridVersion 0 and lastResult 12, whatever the last op answered
    bool const on = sMWMetaMgr->IsEnabled();

    uint8 flags = 0;
    if (IsMetaEditable())
        flags |= MW_META_STATE_FLAG_CAN_EDIT;
    if (!roles)
        flags |= MW_META_STATE_FLAG_ROLES_UNSET;
    if (state && state->refundedThisLogin)
        flags |= MW_META_STATE_FLAG_GRID_REFUND;
    if (switching)
        flags |= MW_META_STATE_FLAG_SPEC_SWITCHING;
    if (sMWMetaMgr->GetInt(MWMetaMgr::SETTING_TEST_GRANTS) != 0)
        flags |= MW_META_STATE_FLAG_TEST_COUNTED;
    flags |= MW_META_STATE_FLAG_APPLY_SPEC;     // META-35: 0x56D version 4 is read (a capability, whatever the state)

    // Spec 8.1, Nathan 2026-12-15: MW.Meta.MaxPoints (whatever the Secondary) plus test points while counted; the astral caps are out.  T1290: plus the
    // point sources, paid or still to earn (GetMetaPoints), the same ones as the list at the end names
    uint64 const maxEarnable = points.maxEarnable;

    data << uint8(MW_META_WIRE_VERSION);
    data << uint32(on ? grid.version : 0);
    data << uint32(state ? state->stateSeq : 0);
    data << uint8(flags);
    data << uint8(roles ? m_mwClassSet.role : 0) << uint8(roles ? m_mwClassSet.secondaryRole : 0);
    PutMetaCombo(data, live);
    data << uint8(activeSpec);
    data << ClampMeta16(GetMetaSpent(live, 1)) << ClampMeta16(GetMetaSpent(live, 2));
    data << ClampMeta16(points.total) << ClampMeta16(points.spent) << ClampMeta16(uint64(std::max<int32>(points.free, 0))) << ClampMeta16(maxEarnable);
    // The astral points by kind (astralKill, astralQuest), their caps and sourcesSeq: always 0 since the astral caps went out (Nathan 2026-12-15;
    // the bytes stay, so the layout and MW_META_WIRE_VERSION are unchanged)
    data << uint8(0) << uint8(0) << uint8(0) << uint8(0);
    data << uint32(0);
    data << uint8(MWMetaResultToWire((state && on) ? state->lastResult : uint8(MW_META_RESULT_UNAVAILABLE)));
    data << uint32(switching ? GetMetaSpecSwitchMsLeft() : 0);

    // The live layout (the starts are never held)
    if (liveCopy)
    {
        std::map<uint16, MWMetaHeldNode> const& held = liveCopy->held[activeSpec - 1];
        uint16 const heldCount = ClampMeta16(held.size());
        data << uint16(heldCount);
        uint32 written = 0;
        for (auto const& [id, heldNode] : held)
        {
            if (written++ >= heldCount)
                break;
            data << uint16(id);
        }
    }
    else
        data << uint16(0);

    // Each earning class's share of the live pair.  Since 2026-12-15 only the Primary earns (the combo's a record: the ordered pair), so the list
    // has the Primary alone (count 1, 0 with no live pair), with or without a Secondary: the count byte already allowed 1, so the layout and
    // MW_META_WIRE_VERSION are unchanged (the client shows one share per entry).  slot still names the seat from the class set
    MWActiveClass const& primary = m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY];
    uint8 const worlds[1] = { live.aWorld };
    uint32 const keys[1] = { live.aKey };
    uint8 const classCount = worlds[0] != MW_META_COMBO_WORLD_NONE ? 1 : 0;
    data << uint8(classCount);
    for (uint8 i = 0; i < classCount; ++i)
    {
        if (worlds[i] == MW_META_COMBO_WORLD_NONE)
            continue;
        MWClassRecordRow const* row = GetClassRecord(worlds[i], keys[i]);
        bool const isPrimary = primary.IsSet() && primary.cls.world == worlds[i] && primary.key == keys[i];
        data << uint8(isPrimary ? 0 : 1) << uint8(worlds[i]) << uint32(keys[i]) << uint16(row ? uint16(row->classId) : uint16(0));
        data << ClampMeta8(points.half[i]) << uint16(points.num[i]) << uint16(points.den[i]) << GetMetaNextAt(points.half[i], points.den[i]);
    }

    // Every copy with rows, the live one first (so a cut at 255 never drops it); earned is the copy's leveling points worked out now, clamped to
    // 255 (plan risk 7: above 255 only with test grants, which are not in it)
    std::vector<MWMetaCombo> combos;
    if (state)
    {
        if (liveCopy)
            combos.push_back(live);
        for (auto const& [combo, copy] : state->copies)
            if (!(liveCopy && combo == live))
                combos.push_back(combo);
    }
    uint8 const copyCount = uint8(std::min<std::size_t>(combos.size(), 255));
    data << uint8(copyCount);
    for (uint8 i = 0; i < copyCount; ++i)
    {
        MWMetaCombo const& combo = combos[i];
        MWMetaCopy const& copy = state->copies.at(combo);
        MWMetaPoints copyPoints;
        GetMetaPoints(combo, copyPoints);
        MWClassRecordRow const* rowA = GetClassRecord(combo.aWorld, combo.aKey);
        MWClassRecordRow const* rowB = combo.HasSecond() ? GetClassRecord(combo.bWorld, combo.bKey) : nullptr;
        PutMetaCombo(data, combo);
        data << uint16(rowA ? uint16(rowA->classId) : uint16(0)) << uint16(rowB ? uint16(rowB->classId) : uint16(0)) << ClampMeta8(copyPoints.earned)
            << uint8(copy.activeSpec) << ClampMeta16(GetMetaSpent(combo, 1)) << ClampMeta16(GetMetaSpent(combo, 2));
    }

    // The vector after caps (and the PvP scale), every total that is not 0, in id order.  The stat id is a uint16 and the block is as long as the
    // vector has totals (T1168/T1169: no fixed width on the wire).  30-M3b-core: the capped flag from the 128-bit mask (IsMetaStatCapped, M4b NOTES
    // N2), the inert flag from the registry's world set against the engine playing now (IsMetaStatLiveHere; a game form's start and end send the
    // state again)
    std::vector<uint16> stats;
    for (std::size_t stat = 1; stat < m_mwMetaBonus.size(); ++stat)
        if (m_mwMetaBonus[stat] != 0.0f)
            stats.push_back(uint16(stat));
    uint8 const statCount = uint8(std::min<std::size_t>(stats.size(), 255));
    data << uint8(statCount);
    for (uint8 i = 0; i < statCount; ++i)
    {
        uint16 const stat = stats[i];
        uint8 statFlags = 0;
        if (IsMetaStatCapped(stat))
            statFlags |= MW_META_STAT_FLAG_CAPPED;
        if (!IsMetaStatLiveHere(stat))
            statFlags |= MW_META_STAT_FLAG_INERT;
        data << uint16(stat) << float(m_mwMetaBonus[stat]) << uint8(statFlags);
    }

    // 30-M4b: the apply echo, always present in version 3 (MW_META_STATE_ECHO_BYTES).  applyId 0 is "answers no apply": the other two are then 0
    if (echoApplyId != 0)
        data << uint32(echoApplyId) << uint8(on ? MWMetaResultToWire(echoResult) : uint8(MW_META_RESULT_UNAVAILABLE)) << uint32(echoStateSeq);
    else
        data << uint32(0) << uint8(0) << uint32(0);

    // T1290: the point sources, after the echo, where a version 3 client without them leaves the bytes unread: uint8 count, then per source uint8 id,
    // uint8 world, uint8 classLevel, uint8 points, uint16 achievement, uint8 done; in id order.  Every source paid (with the points paid) and, while
    // MW.Meta.SourcePoints is 1, every one still to earn; so maxEarnable less these points and the test points is what levels give.  A paid source the
    // world table no longer has goes with class level 0.  Meta off or no state: count 0
    std::map<uint16, std::pair<MWMetaPointSource, bool>> sources;       // by id; second: paid
    if (state && on)
    {
        if (sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SOURCE_POINTS) != 0)
            for (auto const& [id, source] : sMWMetaMgr->GetPointSources())
                sources[id] = { source, false };
        for (auto const& [id, paid] : state->sourcesDone)
        {
            MWMetaPointSource source;
            if (MWMetaPointSource const* known = sMWMetaMgr->GetPointSource(id))
                source = *known;
            source.id = id;
            source.points = paid.points;
            sources[id] = { source, true };
        }
    }
    uint8 const sourceCount = uint8(std::min<std::size_t>(sources.size(), 255));
    data << uint8(sourceCount);
    uint8 sourcesWritten = 0;
    for (auto const& [id, entry] : sources)
    {
        if (sourcesWritten++ >= sourceCount)
            break;
        MWMetaPointSource const& source = entry.first;
        data << uint8(id) << uint8(source.world) << uint8(source.classLevel) << uint8(source.points) << uint16(source.achievement) << uint8(entry.second ? 1 : 0);
    }
}

void Player::SendMetaState(char const* why, uint32 echoApplyId, uint8 echoResult, uint32 echoStateSeq)
{
    // 30-M4b: an owed echo (the flood's busy answer) rides on this state; when this state already echoes another apply, the owed one goes first in a
    // state of its own (each apply is echoed once, in arrival order)
    if (m_mwMeta && m_mwMeta->owedEchoApplyId != 0)
    {
        uint32 const owedApplyId = m_mwMeta->owedEchoApplyId;
        uint8 const owedResult = m_mwMeta->owedEchoResult;
        uint32 const owedStateSeq = m_mwMeta->owedEchoStateSeq;
        m_mwMeta->owedEchoApplyId = 0;
        m_mwMeta->owedEchoResult = 0;
        m_mwMeta->owedEchoStateSeq = 0;
        if (echoApplyId == 0)
        {
            echoApplyId = owedApplyId;
            echoResult = owedResult;
            echoStateSeq = owedStateSeq;
        }
        else
            SendMetaState("an owed busy echo", owedApplyId, owedResult, owedStateSeq);
    }

    // Review S1: a send while points or the vector still wait to be worked out (a request answered before this update's recompute) keeps the mark,
    // so the next flush carries the new numbers.  Both flags are cleared by Player::Update in the world, and the flush waits whenever they wait
    if (m_mwMeta)
        m_mwMeta->stateSendPending = m_mwMeta->bonusDirty || m_mwMeta->pointsDirty;
    if (!GetSession())
        return;
    WorldPacket data(SMSG_MW_META_STATE, 128);
    BuildMetaStatePacket(data, echoApplyId, echoResult, echoStateSeq);
    SendDirectMessage(&data);
    if (m_mwMeta)
        ++m_mwMeta->stateSends;
    LOG_DEBUG(LOG_NAME, "Player::SendMetaState: player {} ({}): SMSG_MW_META_STATE, {} bytes, state {}, lastResult {}, echo applyId {} ({})", GetName(),
        GetGUID().GetCounter(), data.size(), m_mwMeta ? m_mwMeta->stateSeq : 0, m_mwMeta ? uint32(m_mwMeta->lastResult) : uint32(MW_META_RESULT_UNAVAILABLE),
        echoApplyId, why);
}

// Player::Update, after the points and the bonus blocks (so the state carries this update's numbers).  Off is off: nothing is pushed while Meta
// Progression is off (a request is still answered, Handlers\MetaHandler.cpp); loading or a class switch's reload: it waits for the world
void Player::_FlushMetaState()
{
    MWMetaState& state = *m_mwMeta;
    if (!state.loaded || !sMWMetaMgr->IsEnabled())
    {
        state.stateSendPending = false;
        state.owedEchoApplyId = 0;      // 30-M4b: off is off (the owed busy echo goes with the owed state)
        return;
    }
    if (_IsMetaPointsWaiting())
        return;
    SendMetaState("a change");
}

// SMSG_MW_META_GRID part 3 (spec 8.2, D1763): a read-only view of one layout of a copy the character has.  The combo is looked up as sent (as
// stored: the Primary, then the Secondary; the reversed pair is another copy): any other is no copy.  index 0, total 1, then combo, uint8 spec,
// uint16 count, count x uint16 node
bool Player::BuildMetaViewPacket(MWMetaCombo const& combo, uint8 spec, WorldPacket& data) const
{
    if (!m_mwMeta || !m_mwMeta->loaded || spec < 1 || spec > MW_META_SPEC_COUNT)
        return false;
    auto itr = m_mwMeta->copies.find(combo);
    if (itr == m_mwMeta->copies.end())
        return false;
    std::map<uint16, MWMetaHeldNode> const& held = itr->second.held[spec - 1];
    uint16 const count = ClampMeta16(held.size());
    data << uint8(MW_META_WIRE_VERSION) << uint32(sMWMetaMgr->GetGrid().version) << uint8(MW_META_GRID_PART_VIEW) << uint16(0) << uint16(1);
    PutMetaCombo(data, combo);
    data << uint8(spec) << uint16(count);
    uint32 written = 0;
    for (auto const& [id, heldNode] : held)
    {
        if (written++ >= count)
            break;
        data << uint16(id);
    }
    return true;
}
