/*
 * MergedWorlds: the Progression summary, SMSG_MW_PROGRESSION_SUMMARY (0x57C) and CMSG_MW_PROGRESSION_REQUEST (0x57D) (MWDevNotes research 35
 * section 4.2, D1821-D1824; CORE-QUEUE 8c, 35-C1 and O-179).  MWProgression.h has the types; the layout is frozen in MW-DEV
 * scratch\s8c\LAYOUT-0x57C-v1.md.
 */

#include "Log.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "MWProgression.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

namespace
{
    // The level a stock-curve class stops at: its class's and world's maximum, never above the server's (as Player::GiveXP works it out).  The
    // Primary also stops at the trial-account cap, as GiveXP's (review N3)
    uint8 GetStockTopLevel(Player const* player, MWClassId cls, bool primary)
    {
        uint32 top = std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), Player::GetClassMaxLevel(cls));
        if (primary)
            if (uint32 trialLevelCap = sWorld->getIntConfig(CONFIG_TRIAL_LEVEL_CAP))
                if (player->GetSession() && player->GetSession()->IsTrialAccount())
                    top = std::min(top, trialLevelCap);
        return uint8(top);
    }

    void AddWowSystems(Player const* player, uint8 coreSlot, MWProgressionClass& row)
    {
        // Kind 1: the slot's free talent points (the numbers SMSG_MW_CLASS_BUILDS gives); green when they can be spent now
        uint32 const free = player->GetClassFreeTalentPoints(coreSlot);
        MWProgressionSystem& talents = row.GetOrAddSystem(MW_PROGRESSION_KIND_TALENTS);
        talents.count = uint16(std::min<uint32>(free, 0xFFFF));
        talents.flags = (free > 0 && player->CanChangeTalentsOfSlot(coreSlot)) ? (MW_PROGRESSION_FLAG_CAN_SPEND | MW_PROGRESSION_FLAG_ADDS_TO_TOTAL) : 0;

        // Kind 3: the empty open sockets of the slot's selected glyph page for the active spec; grey always (D1805: sockets, not points)
        uint8 const openMask = player->GetGlyphPageOpenMask(coreSlot);
        uint16 empty = 0;
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
            if ((openMask & (1 << socket)) && player->GetPageGlyph(coreSlot, socket) == 0)
                ++empty;
        MWProgressionSystem& glyphs = row.GetOrAddSystem(MW_PROGRESSION_KIND_GLYPHS);
        glyphs.count = empty;
        glyphs.flags = player->CanChangeGlyphsOfSlot(coreSlot) ? MW_PROGRESSION_FLAG_CAN_SPEND : 0;
    }
}

void Player::BuildProgressionSummary(MWProgressionSummary& summary) const
{
    summary = MWProgressionSummary();
    if (!m_mwClassSet.loaded)
        return;

    for (uint8 coreSlot = MW_CLASS_SLOT_PRIMARY; coreSlot < MAX_MW_CLASS_SLOTS; ++coreSlot)
    {
        MWActiveClass const& active = m_mwClassSet.slots[coreSlot];
        if (!active.IsSet())
            continue;

        MWProgressionClass row;
        row.world = active.cls.world;
        row.classKey = active.key;
        row.slot = uint8(coreSlot + 1);
        row.level = active.realLevel;
        row.playedLevel = active.level;

        // O-179: progress to the next level
        bool const ownedByWorld = sMWClassMgr->IsClassProgressOwnedByWorld(active.cls);
        if (coreSlot == MW_CLASS_SLOT_PRIMARY)
        {
            if (ownedByWorld)
            {
                if (MWClassRecordRow const* record = GetClassRecord(active.cls.world, active.key))
                    row.xp = record->xp;
            }
            else if (IsLevelStockProgress() && GetLevel() < GetStockTopLevel(this, active.cls, true))
            {
                row.xp = GetUInt32Value(PLAYER_XP);
                row.xpForNext = GetUInt32Value(PLAYER_NEXT_LEVEL_XP);
            }
        }
        else if (coreSlot == MW_CLASS_SLOT_SECONDARY)
        {
            if (MWClassRecordRow const* record = GetClassRecord(active.cls.world, active.key))
            {
                if (ownedByWorld)
                    row.xp = record->xp;
                else if (record->level < GetStockTopLevel(this, active.cls, false))
                {
                    row.xp = record->xp;
                    row.xpForNext = sObjectMgr->GetXPForLevel(record->level);
                }
            }
        }
        // The Bonus has no level of its own: 0/0

        // Kinds 1 and 3 on the WoW slots that have talents (the slots SMSG_MW_CLASS_BUILDS lists)
        if (coreSlot == MW_CLASS_SLOT_PRIMARY && GetLiveTalentBuildKey(MW_CLASS_SLOT_PRIMARY).world != MW_CLASS_WORLD_NONE)
            AddWowSystems(this, MW_CLASS_SLOT_PRIMARY, row);
        else if (coreSlot == MW_CLASS_SLOT_SECONDARY && HasWowSecondaryForTalents())
            AddWowSystems(this, MW_CLASS_SLOT_SECONDARY, row);

        summary.classes.push_back(std::move(row));
    }

    // Kind 2: the hunter pet's free talent points, on the row of the class that owns the pet (chunk 24-P1's stamp), else the Primary's
    // MergedWorlds 24-P3c (E, B): the hunter pet focused or held (MW.ClassPets.Enable 0: GetPet())
    if (Pet* pet = GetHunterClassPet())
    {
        if (pet->getPetType() == HUNTER_PET && !summary.classes.empty())
        {
            MWProgressionClass* row = summary.FindClass(pet->GetMWClassWorld(), pet->GetMWClassKey());
            if (!row)
                row = &summary.classes.front();
            uint8 const free = pet->GetFreeTalentPoints();
            MWProgressionSystem& petTalents = row->GetOrAddSystem(MW_PROGRESSION_KIND_PET_TALENTS);
            petTalents.count = free;
            petTalents.flags = free > 0 ? (MW_PROGRESSION_FLAG_CAN_SPEND | MW_PROGRESSION_FLAG_ADDS_TO_TOTAL) : 0;
        }
    }

    // Meta (research 30, 30-M2a-2 D17): the live copy's free points while Meta Progression is on and the roles are set (0 when a revoke left them
    // below 0, at most 0xFFFE); else not ready (0xFFFF: Meta off, no or a broken grid, roles unset, no Meta state)
    summary.metaFree = MW_PROGRESSION_META_NOT_READY;
    summary.metaFlags = 0;
    if (m_mwMeta && m_mwMeta->loaded && sMWMetaMgr->IsEnabled() && HasClassMatrixAttributes())
    {
        MWMetaCombo const live = GetMetaLiveCombo();
        if (live.IsSet())
        {
            MWMetaPoints points;
            GetMetaPoints(live, points);
            summary.metaFree = uint16(std::clamp<int32>(points.free, 0, 0xFFFE));
            // 30-M4 (research 35 metaFlags 1 "can edit now"): the same test as SMSG_MW_META_STATE's flag 1 (Meta on, roles set, a live pair with a
            // start node); combat, death and the map are left to the op (it answers 4), so a fight does not resend the summary
            if (IsMetaEditable())
                summary.metaFlags |= 0x01;
        }
    }

    sScriptMgr->OnPlayerProgressionSummary(const_cast<Player*>(this), summary);
}

void Player::BuildProgressionSummaryBody(MWProgressionSummary const& summary, WorldPacket& data)
{
    data << uint16(summary.metaFree);
    data << uint8(summary.metaFlags);
    uint8 const classCount = uint8(std::min<std::size_t>(summary.classes.size(), 255));
    data << uint8(classCount);
    for (uint8 i = 0; i < classCount; ++i)
    {
        MWProgressionClass const& row = summary.classes[i];
        data << uint8(row.world);
        data << uint32(row.classKey);
        data << uint8(row.slot);
        data << uint8(row.level);
        data << uint8(row.playedLevel);
        data << uint32(row.xp);
        data << uint32(row.xpForNext);
        data << uint32(row.jobXp);
        data << uint32(row.jobXpForNext);
        data << uint8(row.jobLevel);
        uint8 const systemCount = uint8(std::min<std::size_t>(row.systems.size(), 255));
        data << uint8(systemCount);
        for (uint8 j = 0; j < systemCount; ++j)
        {
            data << uint8(row.systems[j].kind);
            data << uint16(row.systems[j].count);
            data << uint8(row.systems[j].flags);
        }
    }
}

void Player::MarkProgressionSummaryDirty()
{
    m_mwProgressionDirty = true;
}

void Player::SendProgressionSummary(bool always)
{
    if (!m_mwClassSet.loaded || !GetSession() || !IsInWorld() || IsProfileSwapReloading() || GetSession()->PlayerLoading())
        return;

    MWProgressionSummary summary;
    BuildProgressionSummary(summary);
    // Cleared after the build, so a module that marks dirty inside its hook does not make every second rebuild (review N5)
    m_mwProgressionDirty = false;
    m_mwProgressionWaitMs = MW_PROGRESSION_SEND_INTERVAL_MS;
    // A request that came while this could not send (a class switch's reload) is answered by the first send after it (review S2)
    always = always || m_mwProgressionRequestPending;
    m_mwProgressionRequestPending = false;
    WorldPacket body(SMSG_MW_PROGRESSION_SUMMARY, 64);
    BuildProgressionSummaryBody(summary, body);
    std::vector<uint8> bytes(body.contents(), body.contents() + body.size());
    bool const changed = !m_mwProgressionSent || bytes != m_mwLastProgressionBody;
    if (!changed && !always)
        return;
    if (changed)
        ++m_mwProgressionSeq;

    WorldPacket data(SMSG_MW_PROGRESSION_SUMMARY, 5 + bytes.size());
    data << uint8(MW_PROGRESSION_SUMMARY_VERSION);
    data << uint32(m_mwProgressionSeq);
    data.append(bytes.data(), bytes.size());
    SendDirectMessage(&data);
    m_mwLastProgressionBody = std::move(bytes);
    m_mwProgressionSent = true;

    LOG_DEBUG("server.mwclass", "Player::SendProgressionSummary: player {} ({}) sent SMSG_MW_PROGRESSION_SUMMARY seq {} ({} classes, {} bytes{})", GetName(),
        GetGUID().GetCounter(), m_mwProgressionSeq, uint32(summary.classes.size()), uint32(data.size()), changed ? "" : ", unchanged: a request's answer");
}

// Player::Update: a dirty summary is sent once the second since the last send has passed (D1821).  The first mark after a quiet second (the
// login's, a class switch's end: Player::SendClassSet) goes at the next update
void Player::UpdateProgressionSummary(uint32 diff)
{
    m_mwProgressionWaitMs = m_mwProgressionWaitMs > diff ? m_mwProgressionWaitMs - diff : 0;
    if (m_mwProgressionDirty && m_mwProgressionWaitMs == 0)
        SendProgressionSummary(false);
}

void Player::HandleProgressionSummaryRequest(uint8 what)
{
    if (what != 0)
        return;
    uint32 const now = getMSTime();
    if (m_mwProgressionRequestSeen && getMSTimeDiff(m_mwProgressionLastRequestMs, now) < MW_PROGRESSION_SEND_INTERVAL_MS)
        return;     // D1822: one answer a second per session, the rest dropped unanswered
    m_mwProgressionRequestSeen = true;
    m_mwProgressionLastRequestMs = now;
    m_mwProgressionRequestPending = true;
    m_mwProgressionDirty = true;    // if it cannot send now (loading, a reload), the next update that can answers it
    SendProgressionSummary(true);
}
