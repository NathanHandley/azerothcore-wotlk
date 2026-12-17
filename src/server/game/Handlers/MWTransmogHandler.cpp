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
// CMSG_MW_TRANSMOG_APPLY (0x553); 66e-2: 0x551, 0x554 and 0x555.  A malformed or short message is dropped with one DEBUG line on server.mwtransmog, never a kick

#include "Log.h"
#include "Opcodes.h"
#include "Player.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Util.h"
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
    constexpr uint32 MW_TRANSMOG_LIST_INTERVAL_MS = 100;                    // 7.2 (R20)
    constexpr uint32 MW_TRANSMOG_OUTFIT_INTERVAL_MS = 250;                  // E23: 0x554 and 0x555 each
    constexpr uint32 MW_TRANSMOG_OUTFIT_SAVE_HEAD_BYTES = 1 + 1 + 1 + 1;    // u8 version, u8 world, u8 op, u8 index (then cstring, u32, u8)
    constexpr uint32 MW_TRANSMOG_OUTFIT_USE_BYTES = 1 + 1 + 1 + 1;          // u8 version, u8 world, u8 index, u8 source
    constexpr uint8 MW_TRANSMOG_OUTFIT_OP_SAVE = 0;
    constexpr uint8 MW_TRANSMOG_OUTFIT_OP_DELETE = 1;

    // A cstring of the body: false (nothing read) when there is no NUL before the body's end
    bool ReadBodyCString(WorldPacket& recvData, std::string& value)
    {
        size_t const start = recvData.rpos();
        for (size_t i = start; i < recvData.size(); ++i)
        {
            if (recvData.contents()[i] != 0)
                continue;
            value.assign(reinterpret_cast<char const*>(recvData.contents()) + start, i - start);
            recvData.rpos(i + 1);
            return true;
        }
        return false;
    }

    // The first max code points of a valid UTF-8 string, cut on the UTF-8 bytes (Lane Core NIT 3: never inside a character, so never an invalid
    // result and never an empty, unfiltered search)
    std::string CutCodePoints(std::string const& text, size_t max)
    {
        size_t points = 0;
        for (size_t i = 0; i < text.size(); ++i)
        {
            if ((uint8(text[i]) & 0xC0) == 0x80)
                continue;                                                   // a continuation byte
            if (points == max)
                return text.substr(0, i);
            ++points;
        }
        return text;
    }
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

// 66e-2 (66e design 7.2, E7, E20): u8 version, u8 mode; mode 0 u8 world, u8 slot, u16 offset, u8 count (<= 60), u8 sort (0 name, 1 newest), cstring
// search (cut to 40 characters); mode 1 u8 n (<= 32), n x u32 item.  One per 100 ms per session: the excess is dropped at DEBUG with no reply (the
// client asks again; the list has no resync)
void WorldSession::HandleMWTransmogListOpcode(WorldPacket& recvData)
{
    auto drop = [&](std::string const& why)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_LIST: account {}: {}; dropped", GetAccountId(), why);
        recvData.rfinish();
    };
    if (recvData.size() - recvData.rpos() < 2)
        return drop("short");
    uint8 version = 0;
    uint8 mode = 0;
    recvData >> version >> mode;
    if (version == 0)
        return drop("version 0");
    uint8 world = 0, slot = 0, count = 0, sort = 0;
    uint16 offset = 0;
    std::string search;
    std::vector<uint32> items;
    if (mode == 0)
    {
        if (recvData.size() - recvData.rpos() < 1 + 1 + 2 + 1 + 1)
            return drop("mode 0, short");
        recvData >> world >> slot >> offset >> count >> sort;
        if (count > MW_TRANSMOG_LIST_PAGE_MAX)
            return drop(Acore::StringFormat("count {} past {}", uint32(count), MW_TRANSMOG_LIST_PAGE_MAX));
        if (sort > 1)
            return drop(Acore::StringFormat("sort {}", uint32(sort)));
        if (!ReadBodyCString(recvData, search))
            return drop("no end to the search");
        std::wstring check;
        if (!Utf8toWStr(search, check))
            return drop("the search is not UTF-8");
        search = CutCodePoints(search, MW_TRANSMOG_LIST_SEARCH_MAX);
    }
    else if (mode == 1)
    {
        if (recvData.size() - recvData.rpos() < 1)
            return drop("mode 1, short");
        uint8 n = 0;
        recvData >> n;
        if (n > MW_TRANSMOG_STATUS_MAX)
            return drop(Acore::StringFormat("n {} past {}", uint32(n), MW_TRANSMOG_STATUS_MAX));
        if (recvData.size() - recvData.rpos() < size_t(n) * 4)
            return drop(Acore::StringFormat("n {} past the body", uint32(n)));
        items.resize(n);
        for (uint32& item : items)
            recvData >> item;
    }
    else
        return drop(Acore::StringFormat("mode {}", uint32(mode)));
    recvData.rfinish();                                                     // a later version's fields are left unread
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;
    uint32 const now = getMSTime();
    if (_mwTransmogListMS && getMSTimeDiff(_mwTransmogListMS, now) < MW_TRANSMOG_LIST_INTERVAL_MS)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_LIST: player {} ({}): within {} ms of the last; dropped", player->GetName(), player->GetGUID().ToString(),
            MW_TRANSMOG_LIST_INTERVAL_MS);
        return;
    }
    _mwTransmogListMS = now ? now : 1;
    if (mode == 0)
        player->SendTransmogListPage(world, slot, offset, count, sort, search);
    else
        player->SendTransmogItemStatus(items);
}

// 66e-2 (66e design 7.2, E21, D707): u8 version, u8 world, u8 op (0 save, 1 delete), u8 index (255 = the first free), cstring name, u32 icon, u8 count,
// per slot u8 slot, u8 op, u32 item (a delete reads only up to the index).  Answered by 0x550, or by one chat line and at most one 0x550 per window
void WorldSession::HandleMWTransmogOutfitSaveOpcode(WorldPacket& recvData)
{
    auto drop = [&](std::string const& why)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_OUTFIT_SAVE: account {}: {}; dropped", GetAccountId(), why);
        recvData.rfinish();
    };
    if (recvData.size() - recvData.rpos() < MW_TRANSMOG_OUTFIT_SAVE_HEAD_BYTES)
        return drop("short");
    uint8 version = 0, world = 0, op = 0, index = 0;
    recvData >> version >> world >> op >> index;
    if (version == 0)
        return drop("version 0");
    if (op != MW_TRANSMOG_OUTFIT_OP_SAVE && op != MW_TRANSMOG_OUTFIT_OP_DELETE)
        return drop(Acore::StringFormat("op {}", uint32(op)));
    std::string name;
    uint32 icon = 0;
    std::vector<MWLookChange> slots;
    if (op == MW_TRANSMOG_OUTFIT_OP_SAVE)
    {
        if (!ReadBodyCString(recvData, name))
            return drop("no end to the name");
        if (recvData.size() - recvData.rpos() < 4 + 1)
            return drop("short after the name");
        uint8 count = 0;
        recvData >> icon >> count;
        if (recvData.size() - recvData.rpos() < size_t(count) * MW_TRANSMOG_APPLY_CHANGE_BYTES)
            return drop(Acore::StringFormat("count {} past the body", uint32(count)));
        slots.resize(count);
        for (MWLookChange& change : slots)
            recvData >> change.slot >> change.op >> change.item;
    }
    recvData.rfinish();
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;
    uint32 const now = getMSTime();
    if (_mwTransmogOutfitSaveMS && getMSTimeDiff(_mwTransmogOutfitSaveMS, now) < MW_TRANSMOG_OUTFIT_INTERVAL_MS)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_OUTFIT_SAVE: player {} ({}): within {} ms of the last; dropped", player->GetName(), player->GetGUID().ToString(),
            MW_TRANSMOG_OUTFIT_INTERVAL_MS);
        player->RequestTransmogStateResync();
        return;
    }
    _mwTransmogOutfitSaveMS = now ? now : 1;
    bool const done = op == MW_TRANSMOG_OUTFIT_OP_SAVE ? player->SaveOutfit(world, index, name, icon, slots, MW_LOOK_CAUSE_APPLY, nullptr)
        : player->DeleteOutfit(world, index, MW_LOOK_CAUSE_APPLY, nullptr);
    if (!done)
        player->RequestTransmogStateResync();                               // S3: the refusal's 0x550, at most one per window
}

// 66e-2 (66e design 7.2, E21): u8 version, u8 world, u8 index, u8 source (0 window, 1 action bar or macro).  Worn through ApplyLooks (cause outfit),
// which sends 0x550; a refusal sends one chat line and at most one 0x550 per window
void WorldSession::HandleMWTransmogOutfitUseOpcode(WorldPacket& recvData)
{
    if (recvData.size() - recvData.rpos() < MW_TRANSMOG_OUTFIT_USE_BYTES)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_OUTFIT_USE: account {}: {} bytes, short; dropped", GetAccountId(), uint32(recvData.size() - recvData.rpos()));
        recvData.rfinish();
        return;
    }
    uint8 version = 0, world = 0, index = 0, source = 0;
    recvData >> version >> world >> index >> source;
    recvData.rfinish();
    if (version == 0 || source > MW_OUTFIT_SOURCE_ACTION)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_OUTFIT_USE: account {}: version {} source {}; dropped", GetAccountId(), uint32(version), uint32(source));
        return;
    }
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;
    uint32 const now = getMSTime();
    if (_mwTransmogOutfitUseMS && getMSTimeDiff(_mwTransmogOutfitUseMS, now) < MW_TRANSMOG_OUTFIT_INTERVAL_MS)
    {
        LOG_DEBUG(MW_TRANSMOG_LOG, "CMSG_MW_TRANSMOG_OUTFIT_USE: player {} ({}): within {} ms of the last; dropped", player->GetName(), player->GetGUID().ToString(),
            MW_TRANSMOG_OUTFIT_INTERVAL_MS);
        player->RequestTransmogStateResync();
        return;
    }
    _mwTransmogOutfitUseMS = now ? now : 1;
    if (!player->UseOutfit(world, index, source, MW_LOOK_CAUSE_OUTFIT, nullptr))
        player->RequestTransmogStateResync();
}
