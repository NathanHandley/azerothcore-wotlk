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

// MW-DEV 66d (research 20 T.4; the 66e design 7.2 and E23; PLAN-66d): the transmog client messages.  66d: CMSG_MW_TRANSMOG_CONSUME (0x557).  66e adds
// 0x551, 0x553, 0x554 and 0x555 here.  A malformed or short message is dropped with one DEBUG line on server.mwtransmog, never a kick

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
