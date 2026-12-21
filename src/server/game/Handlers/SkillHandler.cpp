/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "Chat.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

void WorldSession::HandleLearnTalentOpcode(WorldPacket& recvData)
{
    uint32 talent_id, requested_rank;
    recvData >> talent_id >> requested_rank;

    _player->LearnTalent(talent_id, requested_rank);
    _player->SendTalentsInfoData(false);
}

void WorldSession::HandleLearnPreviewTalents(WorldPacket& recvPacket)
{
    LOG_DEBUG("network", "CMSG_LEARN_PREVIEW_TALENTS");

    uint32 talentsCount;
    recvPacket >> talentsCount;

    uint32 talentId, talentRank;

    // Client has max 44 talents for tree for 3 trees, rounded up : 150
    uint32 const MaxTalentsCount = 150;

    for (uint32 i = 0; i < talentsCount && i < MaxTalentsCount; ++i)
    {
        recvPacket >> talentId >> talentRank;

        _player->LearnTalent(talentId, talentRank);
    }

    _player->SendTalentsInfoData(false);

    recvPacket.rfinish();
}

void WorldSession::HandleTalentWipeConfirmOpcode(WorldPacket& recvData)
{
    LOG_DEBUG("network", "MSG_TALENT_WIPE_CONFIRM");
    ObjectGuid guid;
    recvData >> guid;

    Creature* unit = GetPlayer()->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_TRAINER);
    if (!unit)
    {
        LOG_DEBUG("network", "WORLD: HandleTalentWipeConfirmOpcode - Unit ({}) not found or you can't interact with him.", guid.ToString());
        return;
    }

    if (!unit->CanResetTalents(_player))
        return;

    // remove fake death
    if (GetPlayer()->HasUnitState(UNIT_STATE_DIED))
        GetPlayer()->RemoveAurasByType(SPELL_AURA_FEIGN_DEATH);

    if (!(_player->resetTalents()))
    {
        WorldPacket data(MSG_TALENT_WIPE_CONFIRM, 8 + 4);  //you have not any talent
        data << uint64(0);
        data << uint32(0);
        SendPacket(&data);
        return;
    }

    _player->SendTalentsInfoData(false);
    unit->CastSpell(_player, 14867, true);                  //spell: "Untalent Visual Effect"
}

// MergedWorlds class system, stage 6 chunk 6.4a (MWDevNotes research 11a section 7.3): CMSG_MW_CLASS_BUILD_SET, uint8 slot (1, the Secondary),
// uint8 kind (0 talents, 1 glyphs), uint8 version (0 the Primary version, 1 the Secondary version).  The flip is Player::SetClassBuildVersion,
// which answers with SMSG_TALENTS_INFO and SMSG_MW_CLASS_BUILDS; a refusal is one chat line.  PROCESS_THREADUNSAFE: it runs in the world
// session update on the world thread while no map updates, since the flip waits for its transactions
void WorldSession::HandleMWClassBuildSetOpcode(WorldPacket& recvData)
{
    uint8 slot = 0;
    uint8 kind = 0;
    uint8 version = 0;
    recvData >> slot >> kind >> version;

    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;

    std::string reason;
    if (!player->SetClassBuildVersion(slot, kind, version, reason) && !reason.empty())
        ChatHandler(this).SendSysMessage(reason);
}

// MergedWorlds class system, stage 10 chunk 10.7 (MWDevNotes research 15 section 6.2 g, research 15b section 6.1): CMSG_MW_CLASS_SWITCH, a player's own
// request for a Primary and a Secondary: uint8 primaryWorld, uint16 primaryClassId, uint8 secondaryWorld (0xFF: none), uint16 secondaryClassId, uint8
// placeWorld, uint8 placePlane (the place the pair is for; 0xFF: where the character stands).  What only a GM had stays a GM's: the world setting
// MW.ClassSwitch.PlayerRequests (0 off, the default until the class selector ships; 1 the Secondary only; 2 the Primary too), and whatever its value a
// character whose two roles and alignment are not all set is refused (the class matrix does not judge it, D42).  A pair for another place than the one
// stood on is refused until chunk 10.11 builds the prepared pair.  Everything else is the class switch engine's, with the class change cast
// (Player::BeginClassSwitch, as mod-everquest's .class change): the matrix, IsClassOffered, the handlers' CanSwitch; since chunk 10.10 a request that
// changes both slots at setting 2 is one switch (MWClassSwitchRequest::bothSlots); the engine tells the player every refusal.  This handler also refuses a new Primary or Secondary the
// place's class rule (mw_world_rule) does not allow (review L3), before the cast: since chunk 10.11 the engine refuses it itself too, for every caller
// (_CheckPrimaryClassRequest, _CheckSecondaryClassRequest).  The T211 Secondary lock of Midgard and Primal Earth was dropped 2026-12-15 (Nathan D10).  One request per session
// per MW_CLASS_SWITCH_REQUEST_COOLDOWN_MS, the rest dropped unanswered (review L1).  No game master bypass.  PROCESS_THREADUNSAFE: the world thread
// while no map updates, as the GM class commands.  Lane Core classset31 step D (D10): the setting is the one of the world stood on
// (MWClassMgr::GetPlayerRequestLevel(world): MW.ClassSwitch.PlayerRequests.<world>, else the global; Midgard and Primal Earth default to 2), and on a
// map of a world with a game form whose form is on or wanted there the request is flagged MWClassSwitchRequest::inPlace (the in-place change)
void WorldSession::HandleMWClassSwitchOpcode(WorldPacket& recvData)
{
    uint8 primaryWorld = 0;
    uint16 primaryClassId = 0;
    uint8 secondaryWorld = 0;
    uint16 secondaryClassId = 0;
    uint8 placeWorld = 0;
    uint8 placePlane = 0;
    recvData >> primaryWorld >> primaryClassId >> secondaryWorld >> secondaryClassId >> placeWorld >> placePlane;

    // Review L1: one request per session in MW_CLASS_SWITCH_REQUEST_COOLDOWN_MS, before anything else (no log line, no chat line, no database read):
    // a request inside the window is dropped unanswered
    uint32 const now = getMSTime();
    if (_mwClassSwitchRequested && getMSTimeDiff(_mwClassSwitchRequestTime, now) < MW_CLASS_SWITCH_REQUEST_COOLDOWN_MS)
        return;
    _mwClassSwitchRequested = true;
    _mwClassSwitchRequestTime = now;

    HandleMWClassSwitchRequest(primaryWorld, primaryClassId, secondaryWorld, secondaryClassId, placeWorld, placePlane);
}

void WorldSession::HandleMWClassSwitchRequest(uint8 primaryWorld, uint16 primaryClassId, uint8 secondaryWorld, uint16 secondaryClassId, uint8 placeWorld, uint8 placePlane)
{
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
        return;

    ChatHandler chat(this);
    uint32 const mapId = player->GetMapId();
    uint8 const hereWorld = MapWorlds::GetWorldOfMap(mapId);
    uint8 const herePlane = MapWorlds::GetPlaneOfMap(mapId);
    // Lane Core classset31 step D (D10, Integrator ruling 2026-12-15): the setting of the world stood on
    uint8 const level = sMWClassMgr->GetPlayerRequestLevel(hereWorld);
    auto refuse = [&](char const* why, std::string const& text)
    {
        // Round 33 (Integrator ruling B, round 31): the reason comes first, so errgate's 90-character kind holds it and a designed refusal gets an
        // allow line per reason; the old text follows unchanged (the lanes' cases match "refused, <why>")
        LOG_INFO("server.mwclass", "WorldSession::HandleMWClassSwitchOpcode refused ({}): player {} ({}) asked for Primary ({}, {}) Secondary ({}, {}) at place ({}, {}): refused, {} (MW.ClassSwitch.PlayerRequests on world {}: {})",
            why, player->GetName(), player->GetGUID().ToString(), uint32(primaryWorld), primaryClassId, uint32(secondaryWorld), secondaryClassId, uint32(placeWorld),
            uint32(placePlane), why, uint32(hereWorld), uint32(level));
        chat.SendSysMessage(text);
        player->SendClassSwitchResult(MW_CLASS_SWITCH_RESULT_REFUSED, text);   // MW-DEV 68a: and the class book's answer
    };

    MWClassId const primary(primaryWorld, primaryClassId);
    MWClassId const secondary = secondaryWorld == MW_CLASS_WORLD_NONE ? MWClassId() : MWClassId(secondaryWorld, secondaryClassId);

    // MW-DEV 68a (PLAN-67a68a Rev 2 section 3.3, M2; lifts T243 f): a pair for another place than the one stood on is PREPARED for that place, judged
    // by THAT place's world (Player::PrepareClassPair: its level, roles, the registry, the place's rule, ...), never by the level of the world stood
    // on, so this comes before the gate below; written at once, no class changes and no cast.  The answer is result 4 and the book
    if (placeWorld != MW_CLASS_LIST_PLACE_NONE && (placeWorld != hereWorld || placePlane != herePlane))
    {
        std::string why;
        char const* code = "refused";
        if (!player->PrepareClassPair(primary, secondary, placeWorld, placePlane, &why, &code))
            return refuse(code, why);               // a fixed reason first (one errgate kind per reason), the player's text after
        std::string const text = Acore::StringFormat("Prepared: {} / {} for {}.", sMWClassMgr->GetClassName(primary),
            secondary.IsSet() ? sMWClassMgr->GetClassName(secondary) : std::string("none"), MWWorlds::GetWorldName(placeWorld));
        chat.SendSysMessage(text);
        player->SendClassSwitchResult(MW_CLASS_SWITCH_RESULT_PREPARED, text);
        player->SendClassBook();
        return;
    }

    if (level == 0)
        return refuse("player requests are off", "You cannot change your classes yourself yet.");
    if (!player->HasClassMatrixAttributes())
        return refuse("roles or alignment unset", "Choose your roles and alignment first.");
    if (!sMWClassMgr->GetClassInfo(primary) || (secondary.IsSet() && !sMWClassMgr->GetClassInfo(secondary)))
        return refuse("not a class of the registry", "That is not a class.");

    MWActiveClass const& currentPrimary = player->GetPrimaryClass();
    MWActiveClass const& currentSecondary = player->GetSecondaryClass();
    bool const primaryChanges = !currentPrimary.IsSet() || currentPrimary.cls != primary;
    if (primaryChanges && level < 2)
        return refuse("a Primary change while only the Secondary may be asked for", "Only your Secondary class can be changed this way.");

    // Review L3 (the engine asks it too since chunk 10.11): what the data already forbids for a class that changes, the place's class rule
    // (mw_world_rule, MWClassMgr::CanClassBeInSlotAt) for a new Primary and a new Secondary.  A class kept is not judged here.  The T211 Secondary
    // lock of Midgard and Primal Earth asked here before was dropped 2026-12-15 (Nathan D10)
    bool const secondaryChanges = secondary.IsSet() && (!currentSecondary.IsSet() || currentSecondary.cls != secondary);
    if (primaryChanges && !sMWClassMgr->CanClassBeInSlotAt(primary, MW_CLASS_SLOT_PRIMARY, hereWorld, herePlane))
        return refuse("the place's class rule does not allow that Primary", Acore::StringFormat("{} cannot be your Primary class here.", sMWClassMgr->GetClassName(primary)));
    if (secondaryChanges && !sMWClassMgr->CanClassBeInSlotAt(secondary, MW_CLASS_SLOT_SECONDARY, hereWorld, herePlane))
        return refuse("the place's class rule does not allow that Secondary", Acore::StringFormat("{} cannot be your Secondary class here.", sMWClassMgr->GetClassName(secondary)));

    // A class's record key is its class id in every world (D75, D362); a class kept keeps its own
    MWClassSwitchRequest request;
    request.fromPlayer = true;                          // MW-DEV 68a S1: answered with 0x55A if called off later
    request.primary = primary;
    request.primaryKey = primaryChanges ? uint32(primary.id) : currentPrimary.key;
    if (secondary.IsSet())
    {
        request.secondary = secondary;
        request.secondaryKey = (currentSecondary.IsSet() && currentSecondary.cls == secondary) ? currentSecondary.key : uint32(secondary.id);
    }
    // Stage 10 chunk 10.10 (research 15a section 2.3, D375): at setting 2 a request that changes both slots (a swap included, or a new Primary with the
    // Secondary dropped) is ONE switch of the engine, with the cast, rather than refused as "one change at a time"
    bool const secondarySlotChanges = secondary.IsSet() ? (!currentSecondary.IsSet() || currentSecondary.cls != secondary) : currentSecondary.IsSet();
    request.bothSlots = primaryChanges && secondarySlotChanges;
    // Lane Core classset31 step D (D10 = A): the in-place change.  Only here, and only on a map of a world with a game form (Midgard, Primal Earth)
    // whose form is on, or wanted on this map (the form is off for a moment: the return after an earlier in-place change, a module's deferred entry).
    // A GM's form-off hold (mod-rowow .ro form off: WantsGameForm false) leaves it unset, so the module's own-map refusal stands.  The place rule above
    // is asked whatever it is (a Ragnarok class only in Midgard, a City of Heroes class only in Primal Earth)
    if (MWGameFormHandler* formHandler = sMWClassMgr->GetGameFormHandler(hereWorld))
        request.inPlace = player->GetGameFormWorld() == hereWorld || formHandler->WantsGameForm(player, mapId);

    LOG_INFO("server.mwclass", "WorldSession::HandleMWClassSwitchOpcode: player {} ({}) asked for Primary {} and Secondary {} at place ({}, {}); handed to the class switch engine with cast {}{}",
        player->GetName(), player->GetGUID().ToString(), sMWClassMgr->GetClassName(primary), secondary.IsSet() ? sMWClassMgr->GetClassName(secondary) : std::string("none"),
        uint32(hereWorld), uint32(herePlane), sMWClassMgr->GetPlayerRequestSpell(),
        request.inPlace ? Acore::StringFormat(" (in place: the form of world {} is {})", uint32(hereWorld), player->GetGameFormWorld() == hereWorld ? "on" : "off, wanted") : std::string());
    std::string refusal;
    if (!player->BeginClassSwitch(request, sMWClassMgr->GetPlayerRequestSpell(), &refusal))
    {
        // Round 33: the reason first (errgate's kind holds it); the old text follows unchanged (the lanes' cases match "the class switch engine refused: <why>")
        LOG_INFO("server.mwclass", "WorldSession::HandleMWClassSwitchOpcode engine refused ({}): player {} ({}): the class switch engine refused: {}", refusal, player->GetName(),
            player->GetGUID().ToString(), refusal);
        // MW-DEV 68a (Δ7): the class book's answer (the engine already told the player in chat)
        player->SendClassSwitchResult(MW_CLASS_SWITCH_RESULT_REFUSED, refusal);
    }
}

// MW-DEV 68a (PLAN-67a68a Rev 2 section 3.5): CMSG_MW_CLASS_PAIR, the class book's saved pairs: u8 version 1, u8 action (1 save, 2 rename, 3 delete), u8 index
// (0-7), cstring name, u8 pWorld, u16 pClassId, u8 sWorld (0xFF none), u16 sClassId (read for save only; rename and delete send zeros).  One per
// MW_CLASS_PAIR_REQUEST_INTERVAL_MS per session, the rest dropped unanswered.  A malformed message is dropped (logged); a refusal is one chat line; the
// answer is the book.  PROCESS_THREADUNSAFE, as 0x54B: the world thread while the maps are idle.  Nothing is written until the next save
void WorldSession::HandleMWClassPairOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    if (!player || !player->IsInWorld())
    {
        recvData.rfinish();
        return;
    }
    uint32 const now = getMSTime();
    if (_mwClassPairMS && getMSTimeDiff(_mwClassPairMS, now) < MW_CLASS_PAIR_REQUEST_INTERVAL_MS)
    {
        recvData.rfinish();
        return;
    }
    _mwClassPairMS = now ? now : 1;

    auto drop = [&](char const* why)
    {
        LOG_INFO("server.mwclass", "WorldSession::HandleMWClassPairOpcode dropped ({}): player {} ({}): nothing changed", why, player->GetName(), player->GetGUID().GetCounter());
        recvData.rfinish();
        player->SendClassBook();
    };

    if (recvData.size() < 3)
        return drop("too short");
    uint8 version = 0;
    uint8 action = 0;
    uint8 index = 0;
    recvData >> version >> action >> index;
    if (version != MW_CLASS_PAIR_REQUEST_VERSION)
        return drop(Acore::StringFormat("version {}", uint32(version)).c_str());
    if (action < MW_CLASS_PAIR_ACTION_SAVE || action > MW_CLASS_PAIR_ACTION_DELETE)
        return drop(Acore::StringFormat("action {}", uint32(action)).c_str());
    if (index >= MW_SAVED_PAIRS_MAX)
        return drop(Acore::StringFormat("index {}", uint32(index)).c_str());
    // The name: a cstring of at most 64 bytes inside the message
    std::string name;
    std::size_t pos = recvData.rpos();
    std::size_t end = pos;
    while (end < recvData.size() && end - pos <= 64 && recvData.contents()[end] != 0)
        ++end;
    if (end >= recvData.size() || recvData.contents()[end] != 0)
        return drop("no end to the name");
    recvData >> name;
    if (recvData.size() - recvData.rpos() < 6)
        return drop("no classes after the name");
    // Not sWorld: that is the World singleton's macro
    uint8 firstWorld = 0;
    uint16 firstClassId = 0;
    uint8 secondWorld = 0;
    uint16 secondClassId = 0;
    recvData >> firstWorld >> firstClassId >> secondWorld >> secondClassId;
    recvData.rfinish();

    std::string reason;
    bool ok = false;
    switch (action)
    {
        case MW_CLASS_PAIR_ACTION_SAVE:
            ok = player->SaveClassPair(index, name, MWClassId(firstWorld, firstClassId),
                secondWorld == MW_CLASS_WORLD_NONE ? MWClassId() : MWClassId(secondWorld, secondClassId), &reason);
            break;
        case MW_CLASS_PAIR_ACTION_RENAME:
            ok = player->RenameClassPair(index, name, &reason);
            break;
        default:
            ok = player->DeleteClassPair(index, &reason);
            break;
    }
    if (!ok)
    {
        LOG_INFO("server.mwclass", "WorldSession::HandleMWClassPairOpcode refused ({}): player {} ({}) action {} pair {}: nothing changed", reason, player->GetName(),
            player->GetGUID().GetCounter(), uint32(action), uint32(index));
        ChatHandler(this).SendSysMessage(Acore::StringFormat("Class pair not changed: {}.", reason));
    }
    player->SendClassBook();
}

void WorldSession::HandleUnlearnSkillOpcode(WorldPacket& recvData)
{
    uint32 skillId;
    recvData >> skillId;

    if (!IsPrimaryProfessionSkill(skillId))
        return;

    GetPlayer()->SetSkill(skillId, 0, 0, 0);
}

// MergedWorlds (MWDevNotes research 34 D1640, CORE-QUEUE 8a): CMSG_MW_EQ_AA_REQUEST and CMSG_MW_EQ_AA_APPLY.  The core reads nothing: the module that
// owns the message (mod-everquest) takes it through OnPlayerProgressionPacket, checks and rate-limits it and answers.  PROCESS_THREADUNSAFE (the world
// thread while no map updates), since a buy learns spells, applies auras and waits for its transaction.  What no module read is dropped
void WorldSession::HandleMWProgressionPacketOpcode(WorldPacket& recvData)
{
    Player* player = GetPlayer();
    if (player && player->IsInWorld())
    {
        // CORE-QUEUE 8c (research 35 D1822): the summary request is the core's own; the modules' hook sees only the AA messages
        if (recvData.GetOpcode() == CMSG_MW_PROGRESSION_REQUEST)
        {
            uint8 what = 0;
            recvData >> what;
            player->HandleProgressionSummaryRequest(what);
        }
        else
            sScriptMgr->OnPlayerProgressionPacket(player, recvData);
    }

    recvData.rfinish();
}
