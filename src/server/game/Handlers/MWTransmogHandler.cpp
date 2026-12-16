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

// MW-DEV 66d (research 20 T.4; the 66e design 7.2 and E23; PLAN-66d): the transmog client messages.  66d: CMSG_MW_TRANSMOG_CONSUME (0x557); 66e-1:
// CMSG_MW_TRANSMOG_APPLY (0x553); 66e-2 adds 0x551, 0x554 and 0x555 here.  A malformed or short message is dropped with one DEBUG line on server.mwtransmog, never a kick

#include "Log.h"
#include "Opcodes.h"
#include "Player.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
    constexpr char const* MW_TRANSMOG_LOG = "server.mwtransmog";
    constexpr uint8 MW_TRANSMOG_CONSUME_VERSION = 1;
    constexpr uint32 MW_TRANSMOG_CONSUME_BYTES = 1 + 1 + 1 + 8;             // u8 version, u8 bag, u8 slot, u64 itemGuid
    constexpr uint32 MW_TRANSMOG_CONSUME_INTERVAL_MS = 200;                 // T.4 test 7
    constexpr uint32 MW_TRANSMOG_APPLY_HEAD_BYTES = 1 + 1 + 1;              // u8 version, u8 world, u8 count
    constexpr uint32 MW_TRANSMOG_APPLY_CHANGE_BYTES = 1 + 1 + 4;            // u8 slot, u8 op, u32 item
    constexpr uint32 MW_TRANSMOG_APPLY_INTERVAL_MS = 250;                   // E23
}

void WorldSession::HandleMWTransmogConsumeOpcode(WorldPacket& recvData)
{
    if (recvData.size() - recvData.rpos() < MW_TRANSMOG_CONSUME_BYTES)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_CONSUME: account {}: {} bytes, short; dropped", GetAccountId(), uint32(recvData.size() - recvData.rpos()));
        recvData.rfinish();
        return;
    }
    uint8 version = 0;
    uint8 bag = 0;
    uint8 slot = 0;
    uint64 rawGuid = 0;
    recvData >> version >> bag >> slot >> rawGuid;
    recvData.rfinish();                                                     // a later version's fields are left unread
    if (version == 0)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_CONSUME: account {}: version 0; dropped", GetAccountId());
        return;
    }
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;
    // T.4 test 7, E23 (D5): one per 200 ms; the excess is dropped silently (0x557 has no state message to resend)
    uint32 const now = getMSTime();
    if (_mwTransmogConsumeMS && getMSTimeDiff(_mwTransmogConsumeMS, now) < MW_TRANSMOG_CONSUME_INTERVAL_MS)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_CONSUME: player {} ({}): within {} ms of the last; dropped", player->GetName(), player->GetGUID().ToString(),
            MW_TRANSMOG_CONSUME_INTERVAL_MS);
        return;
    }
    _mwTransmogConsumeMS = now ? now : 1;
    player->ConsumeAppearanceItem(bag, slot, ObjectGuid(rawGuid), nullptr);
}

// 66e-1 (66e design 7.2, E18, E23, Rev 2 S3): u8 version, u8 world, u8 count, per change u8 slot, u8 op, u32 item.  All or nothing (Player::ApplyLooks):
// answered by 0x550, or by one chat line and at most one 0x550 per 250 ms window on a refusal.  One per 250 ms: the excess is dropped and the client
// resynced once at the window's end
void WorldSession::HandleMWTransmogApplyOpcode(WorldPacket& recvData)
{
    uint32 const available = uint32(recvData.size() - recvData.rpos());
    if (available < MW_TRANSMOG_APPLY_HEAD_BYTES)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_APPLY: account {}: {} bytes, short; dropped", GetAccountId(), available);
        recvData.rfinish();
        return;
    }
    uint8 version = 0;
    uint8 world = 0;
    uint8 count = 0;
    recvData >> version >> world >> count;
    if (version == 0)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_APPLY: account {}: version 0; dropped", GetAccountId());
        recvData.rfinish();
        return;
    }
    if (recvData.size() - recvData.rpos() < size_t(count) * MW_TRANSMOG_APPLY_CHANGE_BYTES)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_APPLY: account {}: count {} past the body ({} bytes left); dropped", GetAccountId(), uint32(count),
            uint32(recvData.size() - recvData.rpos()));
        recvData.rfinish();
        return;
    }
    std::vector<MWLookChange> changes(count);
    for (MWLookChange& change : changes)
        recvData >> change.slot >> change.op >> change.item;
    recvData.rfinish();                                                     // a later version's fields are left unread
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;
    // E23: one per 250 ms; the excess dropped, the client resynced by one 0x550 when the window ends
    uint32 const now = getMSTime();
    if (_mwTransmogApplyMS && getMSTimeDiff(_mwTransmogApplyMS, now) < MW_TRANSMOG_APPLY_INTERVAL_MS)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_APPLY: player {} ({}): within {} ms of the last; dropped", player->GetName(), player->GetGUID().ToString(),
            MW_TRANSMOG_APPLY_INTERVAL_MS);
        player->RequestTransmogStateResync();
        return;
    }
    _mwTransmogApplyMS = now ? now : 1;
    // A refusal: ApplyLooks sent its chat line; S3: the 0x550 at most once per window.  An accepted apply sent 0x550 itself
    if (!player->ApplyLooks(world, changes, MW_LOOK_CAUSE_APPLY, nullptr))
        player->RequestTransmogStateResync();
}
