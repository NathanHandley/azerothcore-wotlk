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
 *   0x56C CMSG_MW_META_REQUEST  uint8 what: 0 the state, 1 the grid (every page of parts 0-2, in order), 2 the same (no stream stays open, as
 *                               research 34's 0x57A catalog: "continue" starts from the beginning), 3 a read-only view (then combo, uint8 spec;
 *                               a pair the character has no copy of, or a spec other than 1 or 2, is ignored), 4 the astral source pins (part 4).
 *                               Windows a session: what 0, 3 and 4 one per MW_META_REQUEST_SPACING_MS, what 1 and 2 one stream per
 *                               MW_META_GRID_STREAM_SPACING_MS; the rest dropped unanswered.  While Meta Progression is off, a grid or pins request
 *                               is answered with the state (no pages).  A message too short for its what is dropped.
 *   0x56D CMSG_MW_META_APPLY    uint8 version (2), uint32 gridVersion, uint32 stateSeq, uint8 op; op 0: uint16 addCount, addCount x uint16 node,
 *                               uint16 removeCount, removeCount x uint16 node; op 2: uint8 spec; ops 1 and 3: nothing.  Version 2 must end there; a
 *                               later version's extra bytes at the end are skipped.  Answered at once with one SMSG_MW_META_STATE (lastResult the
 *                               outcome), and a refusal with one chat line (GetMWMetaRefusalReason: none for 6, 7, 8, 11).
 *                               Review S7: at most MW_META_APPLY_FLOOD_MAX a session in MW_META_APPLY_FLOOD_WINDOW_MS, counted before anything is
 *                               read; the excess is not read and owes one coalesced state with lastResult 8 at the next update.
 *                               Malformed (too short; a count past the bytes, past MW_META_APPLY_MAX_NODES or past the grid's node count; version 0
 *                               or 1; an unknown op; version 2 with bytes left over): nothing runs, the state answers 13.
 *                               Op 3 does not test gridVersion or stateSeq (a cancel is always safe); with no switch under way it answers 11 too.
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
        std::vector<uint16> adds;
        std::vector<uint16> removes;
    };

    // One node list of op 0: the count, then the ids, each read only after the bytes for it are known to be there
    bool ReadMetaNodeList(WorldPacket& packet, std::vector<uint16>& nodes, uint32 already, std::string& why)
    {
        if (MetaBytesLeft(packet) < 2)
        {
            why = "a node count cut off";
            return false;
        }
        uint16 count = 0;
        packet >> count;
        std::size_t const gridNodes = sMWMetaMgr->GetGrid().nodes.size();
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

    // Spec 8.4's layout, version 2.  False: malformed (why says how); nothing of it is acted on
    bool ReadMetaApply(WorldPacket& packet, MetaApplyRequest& request, std::string& why)
    {
        if (MetaBytesLeft(packet) < 10)
        {
            why = Acore::StringFormat("{} bytes: the header is 10", MetaBytesLeft(packet));
            return false;
        }
        packet >> request.version >> request.gridVersion >> request.stateSeq >> request.op;
        if (request.version < MW_META_WIRE_VERSION)
        {
            why = Acore::StringFormat("version {}; 2 is the first", request.version);
            return false;
        }
        switch (request.op)
        {
            case MW_META_APPLY_OP_SET:
                if (!ReadMetaNodeList(packet, request.adds, 0, why) || !ReadMetaNodeList(packet, request.removes, uint32(request.adds.size()), why))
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
        // New fields go only at the end, under a new version (spec 8): version 2 ends here
        if (request.version == MW_META_WIRE_VERSION && MetaBytesLeft(packet) != 0)
        {
            why = Acore::StringFormat("{} bytes after a version 2 op {}", MetaBytesLeft(packet), request.op);
            return false;
        }
        return true;
    }
}

void WorldSession::HandleMWMetaRequestOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld() || MetaBytesLeft(recvData) < 1)
    {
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
                recvData >> combo.aWorld >> combo.aKey >> combo.bWorld >> combo.bKey >> spec;
            }
            if (throttle.requestSeen && getMSTimeDiff(throttle.lastRequestMs, now) < MW_META_REQUEST_SPACING_MS)
                break;
            throttle.requestSeen = true;
            throttle.lastRequestMs = now;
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
            std::vector<WorldPacket> pages;
            sMWMetaMgr->BuildGridPages(MW_META_GRID_PART_PINS, pages);
            for (WorldPacket const& page : pages)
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
            for (uint8 part = MW_META_GRID_PART_NODES; part <= MW_META_GRID_PART_STRINGS; ++part)
            {
                std::vector<WorldPacket> pages;
                sMWMetaMgr->BuildGridPages(part, pages);
                for (WorldPacket const& page : pages)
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
    }
    if (++throttle.applyCount > MW_META_APPLY_FLOOD_MAX)
    {
        if (!throttle.floodLogged)
        {
            throttle.floodLogged = true;
            LOG_INFO(LOG_NAME, "0x56D from {} ({}): more than {} in {} ms; the rest are not read, one state (busy) goes at the next update (one line a session)",
                player->GetName(), player->GetGUID().GetCounter(), MW_META_APPLY_FLOOD_MAX, MW_META_APPLY_FLOOD_WINDOW_MS);
        }
        player->MarkMetaStateOwed(MW_META_RESULT_BUSY);
        recvData.rfinish();
        return;
    }

    MetaApplyRequest request;
    std::string why;
    if (!ReadMetaApply(recvData, request, why))
    {
        recvData.rfinish();
        if (!throttle.malformedLogged)
        {
            throttle.malformedLogged = true;
            LOG_INFO(LOG_NAME, "0x56D from {} ({}): malformed ({}); answered 13 (one line a session)", player->GetName(), player->GetGUID().GetCounter(), why);
        }
        else
            LOG_DEBUG(LOG_NAME, "0x56D from {} ({}): malformed ({}); answered 13", player->GetName(), player->GetGUID().GetCounter(), why);
        player->MarkMetaStateOwed(MW_META_RESULT_BAD_SET);
        player->SendMetaState("a malformed 0x56D");
        return;
    }
    recvData.rfinish();     // a later version's extra bytes

    std::string const who = "the player (0x56D)";
    std::string detail;
    uint8 result = MW_META_RESULT_OK;
    switch (request.op)
    {
        case MW_META_APPLY_OP_SET:
            result = player->ApplyMetaSet(request.adds, request.removes, request.stateSeq, request.gridVersion, who, detail);
            break;
        case MW_META_APPLY_OP_RESET:
            result = player->ResetMetaLayout(request.stateSeq, request.gridVersion, who, detail);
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
    if (char const* reason = GetMWMetaRefusalReason(result))
        ChatHandler(this).SendSysMessage(Acore::StringFormat(GetMWMetaLine(MW_META_LINE_REFUSED), reason));
    player->SendMetaState("the answer to 0x56D");
}
