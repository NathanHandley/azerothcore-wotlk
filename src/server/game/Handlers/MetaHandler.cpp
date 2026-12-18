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
 * MergedWorlds Meta Progression, chunk 30-M4 (research 30 sections 8.1-8.4; plan E:\MW\mw-dev\scratch\s30m\PLAN.md Part A "M4", B2): the client's two
 * messages.  The rules are the apply engine's (PlayerMeta.cpp, 30-M2b-core); the state and the pages are built there and in MWMetaMgr.
 *
 *   0x56C CMSG_MW_META_REQUEST  uint8 version (3; 30-M4b: any other version is ignored, no answer, no state, one DEBUG line a session), then
 *                               uint8 what: 0 the state, 1 the grid (every page of parts 0, 1, 2, 5, 6, in that order; 30-M4b),
 *                               2 the same (no stream stays open, as
 *                               research 34's 0x57A catalog: "continue" starts from the beginning), 3 a read-only view (then combo, uint8 spec;
 *                               a pair the character has no copy of, or a spec other than 1 or 2, is ignored), 4 the astral source pins (part 4).
 *                               Windows a session (review S4: one per kind): what 0, 3 and 4 each one per MW_META_REQUEST_SPACING_MS (a view or
 *                               pins request inside its window is dropped unanswered; a state request is answered by the next push, coalesced);
 *                               what 1 and 2 the session's first stream at once, then one per MW_META_GRID_STREAM_SPACING_MS (review S3; the pages
 *                               are built once at startup, MWMetaMgr::GetGridPages).  While Meta Progression is off, a grid, view or pins request is
 *                               answered with the state (lastResult 12, gridVersion 0; no pages).  A message too short for its what is dropped.  A
 *                               view's 11 bytes are read before its window is tested (fixed size, nothing allocated).
 *   0x56D CMSG_MW_META_APPLY    uint8 version (3), uint32 gridVersion, uint32 stateSeq, uint8 op; op 0: uint16 addCount, addCount x uint16 node,
 *                               uint16 removeCount, removeCount x uint16 node; op 2: uint8 spec; ops 1 and 3: nothing; then (30-M4b, version 3)
 *                               uint32 applyId after every op (the bodies of 1 and 3 are empty), chosen by the client (rising from 1; 0 is
 *                               malformed).  Version 3 must end there; a later version's extra bytes after applyId are skipped.  Answered at once
 *                               with one SMSG_MW_META_STATE (lastResult the outcome) whose echo block
 *                               carries applyId, the outcome and the stateSeq the apply was staged against (30-M4b; every other state echoes 0),
 *                               and a refusal with one chat line (GetMWMetaRefusalReason: none for 6, 7, 8, 11).
 *                               Review S7: at most MW_META_APPLY_FLOOD_MAX a session in MW_META_APPLY_FLOOD_WINDOW_MS, counted before anything is
 *                               read; the excess is not read, and the window's first excess packet owes one coalesced state with lastResult 8 at
 *                               the next update (review M1: one a window, not one a tick).  30-M4b: that owed state echoes the first excess packet's
 *                               applyId with result 8 (peeked at its last 4 bytes only when its length is exactly a version 3 frame for its op and
 *                               counts, PeekMetaApplyEcho; else 0).
 *                               Malformed (too short; a count past the bytes, past MW_META_APPLY_MAX_NODES or, staged against this grid, past
 *                               its node count; a version below 3; an unknown op; no applyId or applyId 0; version 3 with bytes left over):
 *                               nothing runs, the state answers 13.  Its echo (review S1): the applyId ReadMetaApply parsed, when it got that far
 *                               (applyId 0, bytes after it); else the last 4 bytes when the length is exactly a version 3 frame for its op and
 *                               counts (a count past the limits, with the bytes all there); else 0.
 *                               Op 3 does not test gridVersion or stateSeq (a cancel is always safe); with no switch under way it answers 11 too.
 *                               META-35 (D1829): version 4 (0x56D only; MW_META_APPLY_VERSION_SPEC) adds uint8 targetSpec after applyId.  Ops 0 and
 *                               1: 0 the active spec (version 3's meaning), 1 or 2 that spec of the live copy, checked and written the same way; an
 *                               edit of the spec not in effect leaves the vector, 0x57C and the state's held list (the active spec's) alone.  Ops
 *                               2 and 3: 0.  Malformed (13, applyId echoed): the byte missing, above 2 on op 0 or 1, not 0 on op 2 or 3, bytes after
 *                               it.  A later version's bytes after targetSpec are skipped.  The state says the server reads it: flag 0x40.
 *
 * Node ids from the client are only ever looked up in the grid (the engine's sets); nothing is allocated before the byte count is checked.
 * Both handlers are PROCESS_THREADUNSAFE (the world thread while the maps are idle), so the session's windows need no lock; .mwmeta packet calls them
 * the same way.
 */

#include "Chat.h"
#include "Log.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Player.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
    char const* const LOG_NAME = "server.mwmeta";

    std::size_t MetaBytesLeft(WorldPacket const& packet)
    {
        return packet.size() > packet.rpos() ? packet.size() - packet.rpos() : 0;
    }

    struct MetaApplyRequest
    {
        uint8 version = 0;
        uint32 gridVersion = 0;
        uint32 stateSeq = 0;
        uint8 op = 0;
        uint8 spec = 0;
        uint32 applyId = 0;             // 30-M4b, version 3: echoed in the answering state
        uint8 targetSpec = 0;           // META-35, version 4: ops 0 and 1, the spec aimed at (0: the active one)
        bool applyIdRead = false;       // review S1: applyId was read (a later refusal still echoes it)
        std::vector<uint16> adds;
        std::vector<uint16> removes;
    };

    // One node list of op 0: the count, then the ids, each read only after the bytes for it are known to be there
    // Review N1: the grid's node count bounds a set only when it was staged against this grid; another version is left to the engine's 7 (T1134)
    bool ReadMetaNodeList(WorldPacket& packet, std::vector<uint16>& nodes, uint32 already, uint32 gridVersion, std::string& why)
    {
        if (MetaBytesLeft(packet) < 2)
        {
            why = "a node count cut off";
            return false;
        }
        uint16 count = 0;
        packet >> count;
        MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
        std::size_t const gridNodes = gridVersion == grid.version ? grid.nodes.size() : 0;
        if (already + count > MW_META_APPLY_MAX_NODES || (gridNodes && already + count > gridNodes))
        {
            why = Acore::StringFormat("{} nodes named; at most {} (and the grid's {})", already + count, MW_META_APPLY_MAX_NODES, gridNodes);
            return false;
        }
        if (MetaBytesLeft(packet) < std::size_t(count) * 2)
        {
            why = Acore::StringFormat("{} nodes named, {} bytes left", count, MetaBytesLeft(packet));
            return false;
        }
        nodes.reserve(count);
        for (uint16 i = 0; i < count; ++i)
        {
            uint16 node = 0;
            packet >> node;
            nodes.push_back(node);
        }
        return true;
    }

    // Spec 8.4's layout, version 3 (30-M4b: applyId at the end).  False: malformed (why says how); nothing of it is acted on
    bool ReadMetaApply(WorldPacket& packet, MetaApplyRequest& request, std::string& why)
    {
        if (MetaBytesLeft(packet) < MW_META_APPLY_HEADER_BYTES)
        {
            why = Acore::StringFormat("{} bytes: the header is {}", MetaBytesLeft(packet), MW_META_APPLY_HEADER_BYTES);
            return false;
        }
        packet >> request.version >> request.gridVersion >> request.stateSeq >> request.op;
        if (request.version < MW_META_WIRE_VERSION)
        {
            why = Acore::StringFormat("version {}; {} is the first read (30-M4b)", request.version, MW_META_WIRE_VERSION);
            return false;
        }
        switch (request.op)
        {
            case MW_META_APPLY_OP_SET:
                if (!ReadMetaNodeList(packet, request.adds, 0, request.gridVersion, why) ||
                    !ReadMetaNodeList(packet, request.removes, uint32(request.adds.size()), request.gridVersion, why))
                    return false;
                break;
            case MW_META_APPLY_OP_SWITCH:
                if (MetaBytesLeft(packet) < 1)
                {
                    why = "the spec cut off";
                    return false;
                }
                packet >> request.spec;
                break;
            case MW_META_APPLY_OP_RESET:
            case MW_META_APPLY_OP_CANCEL:
                break;
            default:
                why = Acore::StringFormat("op {}", request.op);
                return false;
        }
        // 30-M4b: version 3 ends with the client's applyId
        if (MetaBytesLeft(packet) < MW_META_APPLY_ID_BYTES)
        {
            why = Acore::StringFormat("the applyId cut off ({} bytes left after op {})", MetaBytesLeft(packet), request.op);
            return false;
        }
        packet >> request.applyId;
        request.applyIdRead = true;
        if (request.applyId == 0)
        {
            why = "applyId 0 (the client's ids start at 1)";
            return false;
        }
        // New fields go only at the end, under a new version (spec 8): version 3 ends here
        if (request.version == MW_META_WIRE_VERSION && MetaBytesLeft(packet) != 0)
        {
            why = Acore::StringFormat("{} bytes after a version 3 op {} and its applyId", MetaBytesLeft(packet), request.op);
            return false;
        }
        // META-35 (D1829): version 4, the target spec after applyId (ops 0 and 1: 0, 1 or 2; ops 2 and 3: 0), and version 4 ends there
        if (request.version >= MW_META_APPLY_VERSION_SPEC)
        {
            if (MetaBytesLeft(packet) < MW_META_APPLY_SPEC_BYTES)
            {
                why = Acore::StringFormat("the target spec cut off (version {} op {})", request.version, request.op);
                return false;
            }
            packet >> request.targetSpec;
            bool const aimed = request.op == MW_META_APPLY_OP_SET || request.op == MW_META_APPLY_OP_RESET;
            if (aimed ? request.targetSpec > MW_META_SPEC_COUNT : request.targetSpec != 0)
            {
                why = Acore::StringFormat("target spec {} on op {} ({})", request.targetSpec, request.op, aimed ? "0, 1 or 2" : "0");
                return false;
            }
            if (request.version == MW_META_APPLY_VERSION_SPEC && MetaBytesLeft(packet) != 0)
            {
                why = Acore::StringFormat("{} bytes after a version 4 op {} and its target spec", MetaBytesLeft(packet), request.op);
                return false;
            }
        }
        return true;
    }

    // 30-M4b (review S1): the applyId (and stateSeq) of a 0x56D that was not parsed to its applyId (the flood's excess, or a malformed message that
    // failed before it), peeked without parsing, and only when the message's length is exactly a version 3 frame for its op and its counts:
    // header 10 + body + applyId 4 (op 0: 2 + 2 x adds + 2 + 2 x removes, each count read in bounds; op 2: 1; ops 1, 3: 0).  Then the last 4 bytes
    // really are the client's applyId.  META-35: or exactly a version 4 frame, one byte longer (targetSpec after applyId).  Anything else (another
    // version, an unknown op, a count past the bytes, a cut or padded frame): 0, 0
    void PeekMetaApplyEcho(WorldPacket const& packet, std::size_t start, uint32& applyId, uint32& stateSeq)
    {
        applyId = 0;
        stateSeq = 0;
        std::size_t const length = packet.size() > start ? packet.size() - start : 0;
        if (length < MW_META_APPLY_HEADER_BYTES + MW_META_APPLY_ID_BYTES)
            return;
        uint8 const version = packet.read<uint8>(start);
        if (version != MW_META_WIRE_VERSION && version != MW_META_APPLY_VERSION_SPEC)
            return;
        std::size_t const tail = version == MW_META_APPLY_VERSION_SPEC ? MW_META_APPLY_SPEC_BYTES : 0;
        std::size_t expected = MW_META_APPLY_HEADER_BYTES;
        switch (packet.read<uint8>(start + 9))
        {
            case MW_META_APPLY_OP_SET:
            {
                // Each count only where it lies inside the message (the frame test below then rejects a wrong count)
                if (start + expected + 2 > packet.size())
                    return;
                expected += 2 + std::size_t(packet.read<uint16>(start + expected)) * 2;
                if (start + expected + 2 > packet.size())
                    return;
                expected += 2 + std::size_t(packet.read<uint16>(start + expected)) * 2;
                break;
            }
            case MW_META_APPLY_OP_SWITCH:
                expected += 1;
                break;
            case MW_META_APPLY_OP_RESET:
            case MW_META_APPLY_OP_CANCEL:
                break;
            default:
                return;
        }
        if (length != expected + MW_META_APPLY_ID_BYTES + tail)
            return;
        applyId = packet.read<uint32>(start + expected);
        stateSeq = packet.read<uint32>(start + 5);      // after u8 version, u32 gridVersion
    }
}

void WorldSession::HandleMWMetaRequestOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld() || MetaBytesLeft(recvData) < 2)
    {
        recvData.rfinish();
        return;
    }
    // 30-M4b (coordinator decision on M4b Q1): 0x56C starts with its version byte like the other three.  Another version: ignored, no answer and no
    // state (the window is not touched), one DEBUG line a session
    uint8 version = 0;
    recvData >> version;
    if (version != MW_META_WIRE_VERSION)
    {
        if (!_mwMetaThrottle.requestVersionLogged)
        {
            _mwMetaThrottle.requestVersionLogged = true;
            LOG_DEBUG(LOG_NAME, "0x56C from {} ({}): version {}, {} is read; ignored, no answer (one line a session)", player->GetName(),
                player->GetGUID().GetCounter(), version, MW_META_WIRE_VERSION);
        }
        recvData.rfinish();
        return;
    }
    uint8 what = 0;
    recvData >> what;
    MWMetaSessionThrottle& throttle = _mwMetaThrottle;
    uint32 const now = getMSTime();

    switch (what)
    {
        case MW_META_REQUEST_STATE:
        case MW_META_REQUEST_VIEW:
        case MW_META_REQUEST_PINS:
        {
            MWMetaCombo combo;
            uint8 spec = 0;
            if (what == MW_META_REQUEST_VIEW)
            {
                if (MetaBytesLeft(recvData) < MW_META_WIRE_COMBO_BYTES + 1)
                    break;
                // As sent, never reordered: the Primary, then the Secondary (the ordered pair, 2026-12-15); the reversed pair is another copy
                recvData >> combo.aWorld >> combo.aKey >> combo.bWorld >> combo.bKey >> spec;
            }
            uint8 const kind = what == MW_META_REQUEST_STATE ? 0 : (what == MW_META_REQUEST_VIEW ? 1 : 2);
            if (throttle.requestSeen[kind] && getMSTimeDiff(throttle.lastRequestMs[kind], now) < MW_META_REQUEST_SPACING_MS)
            {
                // Review S4: a state asked again inside its window is answered by the next push (one, coalesced; none while Meta is off)
                if (what == MW_META_REQUEST_STATE)
                    player->MarkMetaStateDirty();
                break;
            }
            throttle.requestSeen[kind] = true;
            throttle.lastRequestMs[kind] = now;
            if (what == MW_META_REQUEST_STATE || !sMWMetaMgr->IsEnabled())
            {
                player->SendMetaState("a request");
                break;
            }
            if (what == MW_META_REQUEST_VIEW)
            {
                WorldPacket data(SMSG_MW_META_GRID, MW_META_GRID_PAGE_HEADER_BYTES + MW_META_WIRE_COMBO_BYTES + 3 + 128);
                if (player->BuildMetaViewPacket(combo, spec, data))
                    SendPacket(&data);
                else
                    LOG_DEBUG(LOG_NAME, "0x56C from {} ({}): a view of ({} {} {} {}) spec {}: no such copy or spec; ignored", player->GetName(),
                        player->GetGUID().GetCounter(), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, spec);
                break;
            }
            for (WorldPacket const& page : sMWMetaMgr->GetGridPages(MW_META_GRID_PART_PINS))
                SendPacket(&page);
            break;
        }
        case MW_META_REQUEST_GRID:
        case MW_META_REQUEST_GRID_CONTINUE:
        {
            if (throttle.gridSeen && getMSTimeDiff(throttle.lastGridMs, now) < MW_META_GRID_STREAM_SPACING_MS)
                break;
            throttle.gridSeen = true;
            throttle.lastGridMs = now;
            if (!sMWMetaMgr->IsEnabled())
            {
                player->SendMetaState("a grid request while Meta Progression is off");
                break;
            }
            uint32 pageCount = 0;
            std::size_t bytes = 0;
            for (uint8 part : MW_META_GRID_STREAM_PARTS)      // 30-M4b: 0, 1, 2, 5, 6 (3 and 4 have their own requests)
            {
                for (WorldPacket const& page : sMWMetaMgr->GetGridPages(part))
                {
                    SendPacket(&page);
                    ++pageCount;
                    bytes += page.size();
                }
            }
            LOG_DEBUG(LOG_NAME, "0x56C from {} ({}): grid v{} sent: {} pages, {} bytes", player->GetName(), player->GetGUID().GetCounter(),
                sMWMetaMgr->GetGrid().version, pageCount, bytes);
            break;
        }
        default:
            break;
    }
    recvData.rfinish();     // a later version's extra bytes
}

void WorldSession::HandleMWMetaApplyOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
    {
        recvData.rfinish();
        return;
    }

    // Review S7: the session's window, counted before anything is read.  The engine's own rate (MW.Meta.ApplyIntervalMs) stamps only an accepted op
    // (M2b D3), so without this every refused message would run the gate and the set check and send a state
    MWMetaSessionThrottle& throttle = _mwMetaThrottle;
    uint32 const now = getMSTime();
    if (throttle.applyCount == 0 || getMSTimeDiff(throttle.applyWindowMs, now) >= MW_META_APPLY_FLOOD_WINDOW_MS)
    {
        throttle.applyWindowMs = now;
        throttle.applyCount = 0;
        throttle.floodOwed = false;
    }
    if (++throttle.applyCount > MW_META_APPLY_FLOOD_MAX)
    {
        if (!throttle.floodLogged)
        {
            throttle.floodLogged = true;
            LOG_INFO(LOG_NAME, "0x56D from {} ({}): more than {} in {} ms; the rest are not read, one state (busy) goes at the next update (one line a session)",
                player->GetName(), player->GetGUID().GetCounter(), MW_META_APPLY_FLOOD_MAX, MW_META_APPLY_FLOOD_WINDOW_MS);
        }
        // Review M1: one owed state a window, marked by its first excess packet; the rest cost nothing (no build, no send).  30-M4b: that state
        // echoes the first excess packet's applyId with result 8 (the later ones in the window are never echoed)
        if (!throttle.floodOwed)
        {
            throttle.floodOwed = true;
            uint32 droppedApplyId = 0;
            uint32 droppedStateSeq = 0;
            PeekMetaApplyEcho(recvData, recvData.rpos(), droppedApplyId, droppedStateSeq);
            player->MarkMetaStateOwed(MW_META_RESULT_BUSY, droppedApplyId, droppedStateSeq);
        }
        recvData.rfinish();
        return;
    }

    MetaApplyRequest request;
    std::string why;
    std::size_t const start = recvData.rpos();
    if (!ReadMetaApply(recvData, request, why))
    {
        uint32 echoApplyId = 0;
        uint32 echoStateSeq = 0;
        if (request.applyIdRead)        // review S1: the id it carried (applyId 0 or bytes after it)
        {
            echoApplyId = request.applyId;
            echoStateSeq = request.stateSeq;
        }
        else
            PeekMetaApplyEcho(recvData, start, echoApplyId, echoStateSeq);
        recvData.rfinish();
        if (!throttle.malformedLogged)
        {
            throttle.malformedLogged = true;
            LOG_INFO(LOG_NAME, "0x56D from {} ({}): malformed ({}); answered 13 (one line a session)", player->GetName(), player->GetGUID().GetCounter(), why);
        }
        else
            LOG_DEBUG(LOG_NAME, "0x56D from {} ({}): malformed ({}); answered 13", player->GetName(), player->GetGUID().GetCounter(), why);
        player->MarkMetaStateOwed(MW_META_RESULT_BAD_SET);
        player->SendMetaState("a malformed 0x56D", echoApplyId, MW_META_RESULT_BAD_SET, echoStateSeq);
        return;
    }
    recvData.rfinish();     // a later version's extra bytes

    std::string const who = "the player (0x56D)";
    std::string detail;
    uint8 result = MW_META_RESULT_OK;
    switch (request.op)
    {
        case MW_META_APPLY_OP_SET:
            result = player->ApplyMetaSet(request.adds, request.removes, request.stateSeq, request.gridVersion, who, detail, request.targetSpec);
            break;
        case MW_META_APPLY_OP_RESET:
            result = player->ResetMetaLayout(request.stateSeq, request.gridVersion, who, detail, request.targetSpec);
            break;
        case MW_META_APPLY_OP_SWITCH:
            result = player->StartMetaSpecSwitch(request.spec, request.stateSeq, request.gridVersion, who, detail);
            break;
        case MW_META_APPLY_OP_CANCEL:
            // Spec 8.4 op 3: lastResult 11.  Nothing under way: nothing changes, and the answer says the same (no switch runs after it)
            if (!player->CancelMetaSpecSwitch("op 3 (0x56D)"))
                player->MarkMetaStateOwed(MW_META_RESULT_SWITCH_CANCELLED);
            result = MW_META_RESULT_SWITCH_CANCELLED;
            break;
        default:
            break;
    }

    // Spec 8.5: a refused apply tells the player why (the client's own op only: a GM's .mwmeta op answers the GM)
    // Review S5: 12 with the roles unset (the common case) is spec 9.4's own line
    if (result == MW_META_RESULT_UNAVAILABLE && sMWMetaMgr->IsEnabled() && !player->HasClassMatrixAttributes())
        ChatHandler(this).SendSysMessage(GetMWMetaLine(MW_META_LINE_CHOOSE_ROLES));
    else if (char const* reason = GetMWMetaRefusalReason(result))
        ChatHandler(this).SendSysMessage(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_REFUSED), reason));
    // 30-M4b: the answer echoes this apply (applyId, its outcome, the stateSeq it was staged against)
    player->SendMetaState("the answer to 0x56D", request.applyId, result, request.stateSeq);
}
