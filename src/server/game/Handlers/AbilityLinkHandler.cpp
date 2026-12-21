/*
 * MergedWorlds 29-E1 (research 29 section 5): the Ability Link's two client messages.  The rules are MWAbilityLink's (PlayerAbilityLink.cpp).
 *
 *   0x561 CMSG_MW_LINK_CAST_INTENT  u8 version (>= 1), u8 cast count, u32 trigger, u32 partner, u8 source (0-119 button; 0xFE macro, 29-L
 *                                   T4), then (29-L C3, PLAN-29L 2.5, Q-R2) a packed guid: the client's focus when the link's mode is
 *                                   Focus, else 0 (one byte 0x00).  11 bytes without the tail (a 29-E1 client: no focus), 12-19 with it.
 *                                   A macro has no stored link (the pair's default mode, flags 0): its tail is skipped unread.
 *                                   PROCESS_THREADSAFE: read on the map thread right before the CMSG_CAST_SPELL it goes with.
 *   0x562 CMSG_MW_ACTION_LINK_SET   u8 version (>= 1), u8 button (0-119), u32 trigger (the button's spell), u32 partner (0 unlinks), then (29-L
 *                                   C3) u8 target mode (MWAbilityLink::TargetMode, 0 the pair's default) and u8 link flags (bit 0 Prevent Cast,
 *                                   bit 1 Skip on crowd control).  10 bytes without the tail (mode 0, flags 0), 12 with it.
 *                                   PROCESS_THREADUNSAFE, as CMSG_SET_ACTION_BUTTON.  A refusal gives one chat line; 0x563 follows either way.
 *                                   29-E2b: a token bucket (8 sets, then one per 125 ms).  A set refused for rate gives no chat line and no 0x563
 *                                   at once: one coalesced 0x563 is owed (the next handled set's echo, or the player's update once a token is back;
 *                                   while a game form is on, the form-end resend).
 *
 *   0x565 CMSG_MW_APPARITION_SETTINGS  (29-L T2) u8 version (>= 1), u8 action (0 save, 1 preview), u8 mode, u8 entry flare, u8 exit flare,
 *                                   u8 scale %, u8 opacity %.  PROCESS_THREADSAFE (the map thread: the apparition and the link state).  Values are
 *                                   clamped, never refused.  Save: written at once, echoed in 0x564 kind 4; a save refused by its token bucket gets
 *                                   no echo and no chat line.  Preview: a refusal gives one chat line "Apparition preview refused: <why>".
 *
 * A later version may add bytes at the end: they are skipped.
 */

#include "Chat.h"
#include "MWClasses.h"
#include "Log.h"
#include "MWAbilityLink.h"
#include "Player.h"
#include "WorldPacket.h"
#include "WorldSession.h"

void WorldSession::HandleMWLinkCastIntentOpcode(WorldPacket& recvData)
{
    uint8 version = 0;
    uint8 castCount = 0;
    uint32 trigger = 0;
    uint32 partner = 0;
    uint8 source = 0;
    recvData >> version >> castCount >> trigger >> partner >> source;
    // MergedWorlds 29-L C3 (PLAN-29L 2.5, Q-R2): the focus guid, packed, when the client sent the tail (a 29-E1 client sends 11 bytes: no focus)
    // A truncated tail (the mask names more bytes than remain) reads as no focus rather than dropping the intent (Lane RO's C3 review, N2)
    // 29-L T4 (PLAN-29L 2.12): a macro press uses the pair's default mode, never Focus: its tail is not read
    ObjectGuid focus;
    if (source != MWAbilityLink::LINK_SOURCE_MACRO && recvData.rpos() < recvData.size())
    {
        uint8 const mask = recvData.read<uint8>(recvData.rpos());
        size_t need = 1;
        for (uint8 bit = 0; bit < 8; ++bit)
            if (mask & (1 << bit))
                ++need;
        if (recvData.size() - recvData.rpos() >= need)
            recvData >> focus.ReadAsPacked();
    }
    recvData.rfinish();     // a later version's extra bytes

    Player* player = GetPlayer();
    if (!player || version == 0)
        return;

    std::string why;
    if (!MWAbilityLink::StoreIntent(player, castCount, trigger, partner, source, false, why, focus))
        LOG_DEBUG("server.mwlink", "0x561 from {} ({}): intent cast count {} trigger {} partner {} source {} focus {} dropped: {}", player->GetName(),
            player->GetGUID().GetCounter(), castCount, trigger, partner, source, focus.IsEmpty() ? std::string("none") : focus.ToString(), why);
}

void WorldSession::HandleMWActionLinkSetOpcode(WorldPacket& recvData)
{
    uint8 version = 0;
    uint8 button = 0;
    uint32 trigger = 0;
    uint32 partner = 0;
    recvData >> version >> button >> trigger >> partner;
    // MergedWorlds 29-L C3 (PLAN-29L 2.5): the target mode and the link flags, when the client sent the tail (a 29-E1 client sends 10 bytes: the
    // pair's default mode, Ignore Triggered, no CC skip)
    uint8 mode = MWAbilityLink::MODE_DEFAULT;
    uint8 flags = 0;
    if (recvData.size() - recvData.rpos() >= 2)
        recvData >> mode >> flags;
    recvData.rfinish();

    Player* player = GetPlayer();
    if (!player || version == 0)
        return;

    std::string why;
    bool const done = MWAbilityLink::SetLink(player, button, trigger, partner, true, why, mode, flags);
    // Review S2: a rate-limited message gets no chat line and no INFO log, so a client sending at line rate fills neither.  29-E2b (review R5): it is
    // no longer lost for the client: SetLink marked one 0x563 owed, which the next echo below or the player's update sends
    if (!done && why == MWAbilityLink::SET_REFUSED_TOO_FAST)
    {
        LOG_DEBUG("server.mwlink", "0x562 from {} ({}): button {} trigger {} partner {} mode {} flags {}: {}", player->GetName(),
            player->GetGUID().GetCounter(), button, trigger, partner, mode, flags, why);
        return;
    }
    LOG_INFO("server.mwlink", "0x562 from {} ({}): button {} trigger {} partner {} mode {} flags {}: {}", player->GetName(), player->GetGUID().GetCounter(),
        button, trigger, partner, mode, flags, done ? "set" : why);
    if (!done)
        ChatHandler(this).SendSysMessage("Ability Link refused: " + why);

    // Spec 3.3: the last good state back on a refusal; 29-E1 also confirms a success (PLAN-DRAFT question 7).  It also pays an echo owed for an
    // earlier set refused for rate (29-E2b).  Not while a game form is on: its bar shows no links (review S1)
    if (player->GetGameFormWorld() == MW_CLASS_WORLD_NONE)
        MWAbilityLink::SendActionLinks(player);
}

void WorldSession::HandleMWApparitionSettingsOpcode(WorldPacket& recvData)
{
    uint8 version = 0;
    uint8 action = 0;
    uint8 mode = 0;
    uint8 entryFlare = 0;
    uint8 exitFlare = 0;
    uint8 scalePct = 0;
    uint8 opacityPct = 0;
    recvData >> version >> action >> mode >> entryFlare >> exitFlare >> scalePct >> opacityPct;
    recvData.rfinish();

    Player* player = GetPlayer();
    if (!player || version == 0)
        return;

    // Review S2 (Lane Core's ruling): Ability Links off means inert: 0x565 is refused before anything is written (no row, no echo, no preview),
    // one DEBUG line like the rate refusal (SendLinkState sends nothing while off, so a save would otherwise be written with no kind 4 echo)
    if (!MWAbilityLink::IsEnabled())
    {
        LOG_DEBUG("server.mwlink", "0x565 from {} ({}): action {}: Ability Links are off (MW.AbilityLink.Enable = 0): ignored", player->GetName(),
            player->GetGUID().GetCounter(), action);
        return;
    }

    MWAbilityLink::ApparitionValues const values = MWAbilityLink::ClampApparitionValues(mode, entryFlare, exitFlare, scalePct, opacityPct);
    std::string why;
    if (action == 0)
    {
        if (!MWAbilityLink::SaveApparitionSettings(player, values, why))
            LOG_DEBUG("server.mwlink", "0x565 from {} ({}): save {} {} {} {} {}: {}", player->GetName(), player->GetGUID().GetCounter(), mode, entryFlare,
                exitFlare, scalePct, opacityPct, why);
    }
    else if (action == 1)
    {
        if (!MWAbilityLink::PreviewApparitionSettings(player, values, why))
            ChatHandler(this).SendSysMessage("Apparition preview refused: " + why);
    }
    else
        LOG_DEBUG("server.mwlink", "0x565 from {} ({}): action {} is not 0 (save) or 1 (preview): ignored", player->GetName(),
            player->GetGUID().GetCounter(), action);
}
