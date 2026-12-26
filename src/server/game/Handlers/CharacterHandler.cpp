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

#include "MWRollover.h"
#include "MWStandby.h"
#include "MWWorlds.h"
#include "AccountMgr.h"
#include "AreaDefines.h"
#include "RBAC.h"
#include "ArenaTeamMgr.h"
#include "AuctionHouseMgr.h"
#include "Battleground.h"
#include "CalendarMgr.h"
#include "CharacterCache.h"
#include "CharacterPackets.h"
#include "Chat.h"
#include "Common.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GitRevision.h"
#include "Group.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "InstanceSaveMgr.h"
#include "Language.h"
#include "Log.h"
#include "MWCharEnum.h"
#include "MWCharacterService.h"
#include "MWLoginIdentity.h"
#include "MapWorlds.h"
#include "MapMgr.h"
#include "Metric.h"
#include "MotdMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerDump.h"
#include "QueryHolder.h"
#include "RaceMgr.h"
#include "Realm.h"
#include "ReputationMgr.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SocialMgr.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "StringConvert.h"
#include "TC9Sidecar.h"
#include "Tokenize.h"
#include "Transport.h"
#include "Util.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <algorithm>
#include <unordered_set>

LoginQueryHolder::LoginQueryHolder(uint32 accountId, ObjectGuid guid)
    : _accountId(accountId), _guid(guid) { }

bool LoginQueryHolder::Initialize()
{
    SetSize(MAX_PLAYER_LOGIN_QUERY);

    bool res = true;
    uint64 rawGUID = _guid.GetRawValue();

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_FROM, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_AURAS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_AURAS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_SPELL);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_SPELLS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_QUESTSTATUS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_DAILYQUESTSTATUS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_DAILY_QUEST_STATUS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_WEEKLYQUESTSTATUS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_WEEKLY_QUEST_STATUS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_MONTHLYQUESTSTATUS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MONTHLY_QUEST_STATUS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_SEASONALQUESTSTATUS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_SEASONAL_QUEST_STATUS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_REPUTATION);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_REPUTATION, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_INVENTORY);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_INVENTORY, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_ACTIONS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ACTIONS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MAIL);
    stmt->SetData(0, rawGUID);

    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MAILS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MAILITEMS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MAIL_ITEMS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_SOCIALLIST);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_SOCIAL_LIST, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_HOMEBIND);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_HOME_BIND, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_SPELLCOOLDOWNS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_SPELL_COOLDOWNS, stmt);

    if (sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_DECLINEDNAMES);
        stmt->SetData(0, rawGUID);
        res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_DECLINED_NAMES, stmt);
    }

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_ACHIEVEMENTS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ACHIEVEMENTS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_CRITERIAPROGRESS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_CRITERIA_PROGRESS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_EQUIPMENTSETS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_EQUIPMENT_SETS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_ENTRY_POINT);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ENTRY_POINT, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_GLYPHS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_GLYPHS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_TALENTS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_TALENTS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_PLAYER_ACCOUNT_DATA);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_DATA, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_SKILLS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_SKILLS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_RANDOMBG);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_RANDOM_BG, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_BANNED);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_BANNED, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHARACTER_QUESTSTATUSREW);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS_REW, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_BREW_OF_THE_MONTH);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_BREW_OF_THE_MONTH, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ACCOUNT_INSTANCELOCKTIMES);
    stmt->SetData(0, _accountId);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_INSTANCE_LOCK_TIMES, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CORPSE_LOCATION);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_CORPSE_LOCATION, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_SETTINGS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_CHARACTER_SETTINGS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_PETS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_PET_SLOTS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_ACHIEVEMENT_OFFLINE_UPDATES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_OFFLINE_ACHIEVEMENTS_UPDATES, stmt);

    // MergedWorlds account bank (the login waits for this account's previous logout save, see WorldSession::HandlePlayerLoginOpcode)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ACCOUNT_BANK);
    stmt->SetData(0, _accountId);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ACCOUNT_BANK_ITEMS);
    stmt->SetData(0, _accountId);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK_ITEMS, stmt);

    // MergedWorlds world containers
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_WORLD_ITEMS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_WORLD_ITEMS, stmt);

    // MergedWorlds class system: the class set is read before the skills, spells, talents and inventory (Player::_LoadClassSet)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_CLASSES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_CLASSES, stmt);

    // MergedWorlds powers, step P7: the stock power values a class switch parked (mw_character_power), read with the class set
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_POWERS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_POWERS, stmt);

    // MergedWorlds class system, stage 6 chunk 6.4a: the talent build toggles, the parked talent rows and the pick order (Player::_LoadClassBuilds)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_BUILDS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_BUILDS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_TALENTS_PARKED);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_TALENTS_PARKED, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_PICKS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_PICKS, stmt);

    // MergedWorlds class system, stage 6 chunk 6.4c: every glyph page at rest (Player::_LoadClassGlyphPages keeps the WoW Secondary's two)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_GLYPH_PAGES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_GLYPHS, stmt);

    // MergedWorlds class system, stage 6 chunk 6.1: the learned record, the gated spells the character has learned at all (Player::_LoadLearnedClassSpells)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_LEARNED_SPELLS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_LEARNED_SPELLS, stmt);

    // Stage 6 chunk 6.2: every parked spell row, read for the take-over at the first login with chunk 6.2 (Player::_TakeOverLearnedClassSpells; a
    // character whose take-over is done reads it and leaves it).  In the holder, so it is read after everything queued for the character was written
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_SPELLS_PARKED);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SPELLS_PARKED, stmt);

    // Stage 8 chunk 8.1 (equipment per class): the choices of every pair (Player::_LoadClassEquipChoices keeps the current pair's), the class sets
    // (character_world_item kind 1) and the inbox (mw_character_combo_inventory), with the item columns (Player::_LoadClassEquipment)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_CHOICES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_CHOICES, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_ITEMS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_EQUIP_ITEMS, stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_INBOX_ITEMS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_INBOX, stmt);

    // Stage 6 chunk 6.5b (D221): the greatest parked value of each skill line (Player::_LoadParkedSkillBest, before the skills)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_SKILLS_BEST);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SKILLS_BEST, stmt);

    // Stage 9 chunk 9.1: the classes' carried inventories (mw_character_inventory) with the item columns (Player::_LoadCarriedInventories)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CARRIED_ITEMS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_CARRIED_ITEMS, stmt);

    // Stage 10 chunk 10.11: the remembered class set of each place (Player::_LoadClassWorldSets)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_WORLD_SETS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_SETS, stmt);

    // 30-M2a: Meta Progression (Player::_LoadMetaState)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_META);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_META, stmt);
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_META_COMBOS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_META_COMBOS, stmt);
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_META_NODES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_META_NODES, stmt);
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_META_SOURCES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_META_SOURCES, stmt);

    // Research 18 chunks 18.3 and 18.14: the identities and the last position in each world (Player::_LoadIdentities, _LoadWorldPositions)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_IDENTITIES);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_IDENTITIES, stmt);
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CHARACTER_WORLD_POSITIONS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_POSITIONS, stmt);

    // MW-DEV 66c (66e design Rev 2 section 2.4): the four transmog tables by guid.  The learned rows are read by 66c (before _LoadInventory); the
    // applied looks and the outfits are 66e's to read
    for (std::pair<PlayerLoginQueryIndex, CharacterDatabaseStatements> const& appearanceQuery : {
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_LEARNED, CHAR_SEL_MW_APPEARANCE_LEARNED),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_APPLIED, CHAR_SEL_MW_APPEARANCE_APPLIED),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFITS, CHAR_SEL_MW_OUTFITS),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFIT_SLOTS, CHAR_SEL_MW_OUTFIT_SLOTS),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_SETS, CHAR_SEL_MW_EQUIP_SETS),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_SAVED_PAIRS, CHAR_SEL_MW_SAVED_PAIRS),
        std::make_pair(PLAYER_LOGIN_QUERY_LOAD_MW_APPARITION, CHAR_SEL_MW_APPARITION) })   // MW-DEV 67a: the equipment sets (Player::_LoadEquipSets); 68a: the saved pairs (_LoadSavedPairs)
    {
        stmt = CharacterDatabase.GetPreparedStatement(appearanceQuery.second);
        stmt->SetData(0, rawGUID);
        res &= SetPreparedQuery(appearanceQuery.first, stmt);
    }

    // MW-DEV 18.27 1C: the character service's picks to land (Player::_LoadServicePicks; 1A's statement)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_SERVICE_PICKS);
    stmt->SetData(0, rawGUID);
    res &= SetPreparedQuery(PLAYER_LOGIN_QUERY_LOAD_MW_SERVICE_PICKS, stmt);

    return res;
}

void WorldSession::HandleCharEnum(PreparedQueryResult result, MWEnumQueryHolder const* mwHolder)
{
    WorldPacket data(SMSG_CHAR_ENUM, 100);                  // we guess size

    uint8 num = 0;

    data << num;

    _legitCharacters.clear();
    std::vector<ObjectGuid> enumGuids;
    if (result)
    {
        do
        {
            ObjectGuid guid = ObjectGuid::Create<HighGuid::Player>((*result)[0].Get<uint32>());
            LOG_DEBUG("network.opcode", "Loading char {} from account {}.", guid.ToString(), GetAccountId());
            if (Player::BuildEnumData(result, &data))
            {
                _legitCharacters.insert(guid);
                enumGuids.push_back(guid);
                ++num;
            }
        } while (result->NextRow());
    }

    data.put<uint8>(0, num);

    // MW-DEV 18.15a (MWCharEnum.h): an announced session's list carries the framed block (the modules' legacy bytes inside it); any other is today's
    _mwEnumIdentities.clear();
    if (mwHolder)
        MWCharEnum::AppendBlock(*this, *mwHolder, enumGuids, data, _mwEnumIdentities);
    else
    {
        sScriptMgr->OnPlayerCharEnum(enumGuids, data);
        LOG_DEBUG("server.mwclass", "enum: legacy {} chars {} bytes, account {}", uint32(num), data.size(), GetAccountId());
    }

    SendPacket(&data);

    // MergedWorlds class system (stage 10 chunk 10.7, research 15 section 6.2 a): the class list after every character list, as its own message (a
    // block appended to the list would be taken for a module's: research 18 K14).  A client that does not know the message drops it
    SendClassList(MW_CLASS_LIST_PLACE_NONE, MW_CLASS_LIST_PLACE_NONE);
    // MW-DEV T1316: then what the modules know of the account (a class it may not take yet: SendMWClosedClasses)
    if (_mwEnumAnnounced)
        sScriptMgr->OnMWCharacterListSent(this);
}

void WorldSession::SendClassList(uint8 placeWorld, uint8 placePlane)
{
    WorldPacket data(SMSG_MW_CLASS_LIST, 4096);
    // MW-DEV 18.30c: this session's played worlds (the world flag MW_CLASS_LIST_WORLD_PLAYED); in the world the set is frozen, so the value is too
    uint16 const playedMask = GetMWPlayedMask();
    if (!sMWClassMgr->BuildClassListPacket(data, placeWorld, placePlane, playedMask))
        return;
    LOG_INFO("server.mwclass", "WorldSession::SendClassList: account {}: {} bytes, place ({}, {}), played 0x{:04X} ({})", GetAccountId(), data.size(),
        uint32(placeWorld), uint32(placePlane), playedMask, _mwPlaySetStored ? "set" : "fallback");
    SendPacket(&data);
}

// MW-DEV 18.30c (WorldSession.h; DESIGN.md D625a): the account's answer, narrowed by the session's play set, never widened
bool WorldSession::PlaysWorld(uint8 world) const
{
    if (world >= MAX_MW_WORLDS)
        return false;
    bool const base = sMWClassMgr->IsWorldPlayedBy(world, GetAccountId());
    if (!_mwPlaySetStored || world == MW_WORLD_AZEROTH || world == MW_WORLD_NORRATH)
        return base;
    return base && (_mwPlaySetMask & (1u << world)) != 0;
}

Optional<uint16> WorldSession::GetMWPlaySet() const
{
    if (!_mwPlaySetStored)
        return std::nullopt;
    return _mwPlaySetMask;
}

uint16 WorldSession::GetMWPlayedMask() const
{
    uint16 mask = 0;
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        if (PlaysWorld(world))
            mask |= uint16(1u << world);
    return mask;
}

bool WorldSession::ApplyMWPlaySet(MWPlaySetBlock const& block, char const* source)
{
    if (block.Result == MWPlaySetRead::None)
        return false;
    if (block.Result == MWPlaySetRead::Malformed)
    {
        // Lane Core's review nit: a malformed block from the client (the list request) WARNs once per session, then DEBUG, like the frozen store;
        // the GM's .mwplay inject (an explicit tool, cases Y5) WARNs every time
        bool const fromClient = std::string_view(source) == "list";
        if (!fromClient || !_mwPlaySetMalformedWarned)
        {
            if (fromClient)
                _mwPlaySetMalformedWarned = true;
            LOG_WARN("server.mwclass", "play set: account {}: {}; ignored, the stored set is kept ({}{})", GetAccountId(), block.Why, source,
                fromClient ? "; later ones DEBUG" : "");
        }
        else
            LOG_DEBUG("server.mwclass", "play set: account {}: {}; ignored, the stored set is kept ({})", GetAccountId(), block.Why, source);
        return false;
    }
    // Review N2: the set is frozen once a player loads (map threads read it through PlaysWorld)
    if (GetPlayer() || PlayerLoading())
    {
        // Lane Core (18.30c departure 2): the client sends this packet at will, so WARN once per session, then DEBUG
        if (!_mwPlaySetFrozenWarned)
        {
            _mwPlaySetFrozenWarned = true;
            LOG_WARN("server.mwclass", "play set: account {}: a player is loading or in the world; ignored, the stored set is kept ({}; later ones DEBUG)",
                GetAccountId(), source);
        }
        else
            LOG_DEBUG("server.mwclass", "play set: account {}: a player is loading or in the world; ignored, the stored set is kept ({})", GetAccountId(),
                source);
        return false;
    }
    bool const changed = !_mwPlaySetStored || _mwPlaySetMask != block.Mask;
    _mwPlaySetStored = true;
    _mwPlaySetMask = block.Mask;
    // Review N1: only a change is logged (a list request already drops a pending identity login: HandleCharEnumOpcode)
    if (changed)
        LOG_INFO("server.mwclass", "play set: account {} v{} mask 0x{:04X} -> 0x{:04X}{} ({})", GetAccountId(), uint32(block.Version), block.SentMask, block.Mask,
            (block.SentMask & MW_PLAY_SET_FORCED_MASK) != MW_PLAY_SET_FORCED_MASK ? ", worlds 0 and 5 forced" : "", source);
    return true;
}

void WorldSession::HandleCharEnumOpcode(WorldPacket& recvData)
{
    DropMWLoginIdentity("a new character list");    // MW-DEV 18.19a (MWLoginIdentity.h)

    // MW-DEV 18.15a (MWCharEnum.h): the announce, never cleared in a session; an announced session gets the framed list.  MW-DEV 18.30c: the
    // play set block after the magic, stored before the list below is built (no block: the session keeps what it has)
    MWPlaySetBlock playSet;
    if (MWCharEnum::ReadAnnounce(recvData, &playSet))
        _mwEnumAnnounced = true;
    ApplyMWPlaySet(playSet, "list");
    if (_mwEnumAnnounced && MWCharEnum::QueueFramedList(this))
        return;

    CharacterDatabasePreparedStatement* stmt = nullptr;

    /// get all the data necessary for loading all characters (along with their pets) on the account

    if (sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ENUM_DECLINED_NAME);
    else
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_ENUM);

    stmt->SetData(0, PET_SAVE_AS_CURRENT);
    stmt->SetData(1, GetAccountId());

    _queryProcessor.AddCallback(CharacterDatabase.AsyncQuery(stmt).WithPreparedCallback([this](PreparedQueryResult result) { HandleCharEnum(std::move(result)); }));
}

// Modules can have the client add data to the end of these packets.  It's unchecked, so anything oversized is dropped
// MW-DEV 18.27 1A (MWCreateBlock.h): not static, so the character service reads its module bytes as create does; the body is unchanged
void ReadModDataFromPacket(ByteBuffer& recvData, std::vector<uint8>& modDataOut)
{
    constexpr size_t MAX_MOD_DATA_SIZE = 64;
    size_t remainingSize = recvData.size() - recvData.rpos();
    if (remainingSize == 0 || remainingSize > MAX_MOD_DATA_SIZE)
    {
        recvData.rfinish();
        return;
    }
    modDataOut.resize(remainingSize);
    recvData.read(modDataOut.data(), remainingSize);
}

// MergedWorlds research 18 chunk 18.4a (MWDevNotes research\18-4-PLAN-Rev1.md B.2): the core's rules for the create block's sections 1, 4 and 5,
// against the class registry, in the creation's callback before Player::Create.  A class whose module is off (not offered) is dropped with its world's
// section 4 entry (D515: that world is not set up), unless it was to be the Primary.  False: refused, error says which rule
// MW-DEV 18.27 1A (Lane Core review (1)): declared in MWCreateBlock.h and no longer static, so the character service's Full reset runs the same
// section checks as Create (D514); the body is unchanged
bool CheckMWCreateBlock(MWCreateBlock& block, uint8 race, uint8 packetGender, std::string& error, bool needsNorrath)
{
    if (block.role == MW_ROLE_UNSET || block.role >= MAX_MW_ROLES || block.secondaryRole == MW_ROLE_UNSET || block.secondaryRole >= MAX_MW_ROLES
        || block.role == block.secondaryRole)
    {
        error = Acore::StringFormat("roles {} and {} (two set roles that differ)", uint32(block.role), uint32(block.secondaryRole));
        return false;
    }
    if (block.alignment == MW_ALIGNMENT_UNSET || block.alignment >= MAX_MW_ALIGNMENTS)
    {
        error = Acore::StringFormat("alignment {} (a set alignment)", uint32(block.alignment));
        return false;
    }

    // Not offered (its module off, its world closed): dropped with its world's identity, logged; never the Primary
    for (auto itr = block.classes.begin(); itr != block.classes.end();)
    {
        MWClassId const cls(itr->world, itr->classId);
        if (!sMWClassMgr->GetClassInfo(cls))
        {
            error = Acore::StringFormat("class ({}, {}) is not in the registry", uint32(itr->world), itr->classId);
            return false;
        }
        if (!sMWClassMgr->IsClassOffered(cls))
        {
            if (itr->slot == MW_CREATE_SLOT_PRIMARY)
            {
                error = Acore::StringFormat("the Primary ({}, {}) is not offered: {}", uint32(itr->world), itr->classId, sMWClassMgr->GetClassNotOfferedReason(cls));
                return false;
            }
            LOG_INFO("server.mwcreate", "Character creation: class ({}, {}) is not offered ({}); world {} is not set up, its entries are ignored",
                uint32(itr->world), itr->classId, sMWClassMgr->GetClassNotOfferedReason(cls), uint32(itr->world));
            uint8 const world = itr->world;
            block.identities.erase(std::remove_if(block.identities.begin(), block.identities.end(), [world](MWCreateIdentity const& id) { return id.world == world; }),
                block.identities.end());
            itr = block.classes.erase(itr);
            continue;
        }
        ++itr;
    }

    // Azeroth is always set up; Norrath whenever one of its classes is offered (D742: screens 2 and 3 always)
    MWCreateIdentity const* azeroth = block.GetIdentity(MW_WORLD_AZEROTH);
    if (!azeroth || azeroth->gender != packetGender)
    {
        error = azeroth ? Acore::StringFormat("world 0's gender {} differs from the packet's {}", uint32(azeroth->gender), uint32(packetGender))
                        : std::string("world 0 is not set up");
        return false;
    }
    bool norrathOffered = false;
    for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        if (cls.world == MW_WORLD_NORRATH && sMWClassMgr->IsClassOffered(cls))
            norrathOffered = true;
    if (needsNorrath && norrathOffered && !block.GetIdentity(MW_WORLD_NORRATH))
    {
        error = "world 5 is offered but not set up";
        return false;
    }

    // Each class is open to its own world's gender, the alignment and the roles
    for (MWCreateClass const& entry : block.classes)
    {
        MWClassId const cls(entry.world, entry.classId);
        MWCreateIdentity const* identity = block.GetIdentity(entry.world);
        uint32 const reasons = sMWClassMgr->GetClassClosedReasons(cls, identity ? identity->gender : packetGender, block.alignment, block.role, block.secondaryRole);
        if (reasons != 0)
        {
            error = Acore::StringFormat("class ({}, {}) is closed: {}", uint32(entry.world), entry.classId, MWClassMgr::GetClassClosedReasonText(reasons));
            return false;
        }
    }

    // The pair fits the Primary's world (physical plane); an EverQuest Primary's stand-in byte has a start for the race (a login loads that pair)
    MWCreateClass const* primary = block.GetSlotClass(MW_CREATE_SLOT_PRIMARY);
    MWCreateClass const* secondary = block.GetSlotClass(MW_CREATE_SLOT_SECONDARY);
    if (!primary)
    {
        error = "no Primary";
        return false;
    }
    MWClassId const primaryCls(primary->world, primary->classId);
    MWClassId const secondaryCls = secondary ? MWClassId(secondary->world, secondary->classId) : MWClassId();
    if (!Player::DoesClassPairFitPlace(primaryCls, secondaryCls, primary->world, MAP_PLANE_PHYSICAL))
    {
        error = Acore::StringFormat("the pair ({}, {}) + ({}, {}) does not fit world {}", uint32(primaryCls.world), primaryCls.id, uint32(secondaryCls.world),
            secondaryCls.id, uint32(primary->world));
        return false;
    }
    if (primary->world != MW_WORLD_AZEROTH)
    {
        uint8 const standin = sMWClassMgr->GetClassByte(primaryCls);
        if (!standin || !sObjectMgr->GetPlayerInfo(race, standin))
        {
            error = Acore::StringFormat("the Primary ({}, {})'s class byte {} has no start for race {}", uint32(primaryCls.world), primaryCls.id, uint32(standin), uint32(race));
            return false;
        }
    }
    return true;
}

void WorldSession::HandleCharCreateOpcode(WorldPacket& recvData)
{
    std::shared_ptr<CharacterCreateInfo> createInfo = std::make_shared<CharacterCreateInfo>();

    recvData >> createInfo->Name
             >> createInfo->Race
             >> createInfo->Class
             >> createInfo->Gender
             >> createInfo->Skin
             >> createInfo->Face
             >> createInfo->HairStyle
             >> createInfo->HairColor
             >> createInfo->FacialHair
             >> createInfo->OutfitId;

    // MergedWorlds research 18 chunk 18.4a (plan A.3): the core create block, read before the module bytes (ReadModDataFromPacket's 64-byte cap) and
    // before the stock checks below.  The packet's class byte must be world 0's class (a WoW class id is its byte), so every stock check (the DBC
    // class, the expansion, the disabled mask, the heroic and level limits) judges the real WoW class.  No block: today's creation, byte for byte
    {
        std::string blockError;
        MWCreateBlock& block = createInfo->MWCreate;
        bool ok = block.Read(recvData, blockError);
        if (ok && block.present)
            ok = block.CheckShape(blockError);
        if (ok && block.present)
        {
            MWCreateClass const* wow = block.GetClass(MW_WORLD_AZEROTH);
            if (!wow || wow->classId != createInfo->Class)
            {
                blockError = Acore::StringFormat("the packet's class byte {} is not world 0's class {}", uint32(createInfo->Class), wow ? uint32(wow->classId) : 0u);
                ok = false;
            }
        }
        if (!ok)
        {
            LOG_INFO("server.mwcreate", "Character creation not made (account {}): create block: {}", GetAccountId(), blockError);
            SendCharCreate(CHAR_CREATE_FAILED);
            return;
        }
    }
    ReadModDataFromPacket(recvData, createInfo->ModData);

    if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_TEAMMASK))
    {
        if (uint32 mask = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED))
        {
            if (mask & (1 << Player::TeamIdForRace(createInfo->Race)))
            {
                SendCharCreate(CHAR_CREATE_DISABLED);
                return;
            }
        }
    }

    ChrClassesEntry const* classEntry = sChrClassesStore.LookupEntry(createInfo->Class);
    if (!classEntry)
    {
        SendCharCreate(CHAR_CREATE_FAILED);
        LOG_ERROR("network.opcode", "Class ({}) not found in DBC while creating new char for account (ID: {}): wrong DBC files or cheater?", createInfo->Class, GetAccountId());
        return;
    }

    ChrRacesEntry const* raceEntry = sChrRacesStore.LookupEntry(createInfo->Race);
    if (!raceEntry)
    {
        SendCharCreate(CHAR_CREATE_FAILED);
        LOG_ERROR("network.opcode", "Race ({}) not found in DBC while creating new char for account (ID: {}): wrong DBC files or cheater?", createInfo->Race, GetAccountId());
        return;
    }

    // prevent character creating Expansion race without Expansion account
    if (raceEntry->expansion > Expansion())
    {
        SendCharCreate(CHAR_CREATE_EXPANSION);
        LOG_ERROR("network.opcode", "Expansion {} account:[{}] tried to Create character with expansion {} race ({})", Expansion(), GetAccountId(), raceEntry->expansion, createInfo->Race);
        return;
    }

    // prevent character creating Expansion class without Expansion account
    if (classEntry->expansion > Expansion())
    {
        SendCharCreate(CHAR_CREATE_EXPANSION_CLASS);
        LOG_ERROR("network.opcode", "Expansion {} account:[{}] tried to Create character with expansion {} class ({})", Expansion(), GetAccountId(), classEntry->expansion, createInfo->Class);
        return;
    }

    if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RACEMASK))
    {
        uint32 raceMaskDisabled = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK);
        if ((1 << (createInfo->Race - 1)) & raceMaskDisabled)
        {
            SendCharCreate(CHAR_CREATE_DISABLED);
            return;
        }
    }

    if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_CLASSMASK))
    {
        uint32 classMaskDisabled = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_CLASSMASK);
        if ((1 << (createInfo->Class - 1)) & classMaskDisabled)
        {
            SendCharCreate(CHAR_CREATE_DISABLED);
            return;
        }
    }

    // prevent character creating with invalid name
    if (!normalizePlayerName(createInfo->Name))
    {
        SendCharCreate(CHAR_NAME_NO_NAME);
        LOG_ERROR("network.opcode", "Account:[{}] but tried to Create character with empty [name] ", GetAccountId());
        return;
    }

    // check name limitations
    uint8 res = ObjectMgr::CheckPlayerName(createInfo->Name, true);
    if (res != CHAR_NAME_SUCCESS)
    {
        if (res != CHAR_NAME_RESERVED || !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RESERVEDNAME))
        {
            SendCharCreate(ResponseCodes(res));
            return;
        }
    }

    // speedup check for heroic class disabled case
    uint32 heroic_free_slots = sWorld->getIntConfig(CONFIG_HEROIC_CHARACTERS_PER_REALM);
    if (heroic_free_slots == 0 && !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_DEATH_KNIGHT) && createInfo->Class == CLASS_DEATH_KNIGHT)
    {
        SendCharCreate(CHAR_CREATE_UNIQUE_CLASS_LIMIT);
        return;
    }

    // speedup check for heroic class disabled case
    uint32 req_level_for_heroic = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_MIN_LEVEL_FOR_HEROIC_CHARACTER);
    if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_DEATH_KNIGHT) && createInfo->Class == CLASS_DEATH_KNIGHT
        && req_level_for_heroic > sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL) && !HasAccountFlag(ACCOUNT_FLAG_DEATH_KNIGHT_OK))
    {
        SendCharCreate(CHAR_CREATE_LEVEL_REQUIREMENT);
        return;
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
    stmt->SetData(0, createInfo->Name);

    _queryProcessor.AddCallback(CharacterDatabase.AsyncQuery(stmt)
    .WithChainingPreparedCallback([this](QueryCallback& queryCallback, PreparedQueryResult result)
    {
        if (result)
        {
            SendCharCreate(CHAR_CREATE_NAME_IN_USE);
            return;
        }

        LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_SEL_SUM_REALM_CHARACTERS);
        stmt->SetData(0, GetAccountId());
        queryCallback.SetNextQuery(LoginDatabase.AsyncQuery(stmt));
    })
    .WithChainingPreparedCallback([this](QueryCallback& queryCallback, PreparedQueryResult result)
    {
        uint64 acctCharCount = 0;
        if (result)
        {
            Field* fields = result->Fetch();
            acctCharCount = uint64(fields[0].Get<double>());
        }

        if (acctCharCount >= static_cast<uint64>(sWorld->getIntConfig(CONFIG_CHARACTERS_PER_ACCOUNT)))
        {
            SendCharCreate(CHAR_CREATE_ACCOUNT_LIMIT);
            return;
        }

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_SUM_CHARS);
        stmt->SetData(0, GetAccountId());
        queryCallback.SetNextQuery(CharacterDatabase.AsyncQuery(stmt));
    })
    .WithChainingPreparedCallback([this, createInfo](QueryCallback& queryCallback, PreparedQueryResult result)
    {
        if (result)
        {
            Field* fields = result->Fetch();
            createInfo->CharCount = uint8(fields[0].Get<uint64>()); // SQL's COUNT() returns uint64 but it will always be less than uint8.Max

            if (createInfo->CharCount >= sWorld->getIntConfig(CONFIG_CHARACTERS_PER_REALM))
            {
                SendCharCreate(CHAR_CREATE_SERVER_LIMIT);
                return;
            }
        }

        bool allowTwoSideAccounts = !sWorld->IsPvPRealm() || sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_ACCOUNTS) || HasPermission(rbac::RBAC_PERM_TWO_SIDE_CHARACTER_CREATION);
        uint32 skipCinematics = sWorld->getIntConfig(CONFIG_SKIP_CINEMATICS);

        std::function<void(PreparedQueryResult)> finalizeCharacterCreation = [this, createInfo](PreparedQueryResult result)
        {
            if (!sScriptMgr->CanAccountCreateCharacter(GetAccountId(), createInfo->Race, createInfo->Class))
            {
                SendCharCreate(CHAR_CREATE_DISABLED);
                return;
            }
            bool haveSameRace = false;
            uint32 heroicReqLevel = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_MIN_LEVEL_FOR_HEROIC_CHARACTER);
            bool const deathKnightFlagAlreadySet = HasAccountFlag(ACCOUNT_FLAG_DEATH_KNIGHT_OK); // Account flag is superior to level requirement.
            bool hasHeroicReqLevel = (heroicReqLevel == 0) || deathKnightFlagAlreadySet;
            bool allowTwoSideAccounts = !sWorld->IsPvPRealm() || sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_ACCOUNTS) || HasPermission(rbac::RBAC_PERM_TWO_SIDE_CHARACTER_CREATION);
            uint32 skipCinematics = sWorld->getIntConfig(CONFIG_SKIP_CINEMATICS);
            bool checkDeathKnightReqs = !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_DEATH_KNIGHT) && createInfo->Class == CLASS_DEATH_KNIGHT;

            if (result)
            {
                TeamId teamId = Player::TeamIdForRace(createInfo->Race);
                uint32 freeDeathKnightSlots = sWorld->getIntConfig(CONFIG_HEROIC_CHARACTERS_PER_REALM);

                Field* field = result->Fetch();
                uint8 accRace = field[1].Get<uint8>();

                if (checkDeathKnightReqs)
                {
                    uint8 accClass = field[2].Get<uint8>();
                    if (accClass == CLASS_DEATH_KNIGHT)
                    {
                        if (freeDeathKnightSlots > 0)
                            --freeDeathKnightSlots;

                        if (freeDeathKnightSlots == 0)
                        {
                            SendCharCreate(CHAR_CREATE_UNIQUE_CLASS_LIMIT);
                            return;
                        }
                    }

                    if (!hasHeroicReqLevel)
                    {
                        uint8 accLevel = field[0].Get<uint8>();
                        if (accLevel >= heroicReqLevel)
                            hasHeroicReqLevel = true;
                    }
                }

                // need to check team only for first character
                /// @todo what to if account already has characters of both races?
                if (!allowTwoSideAccounts)
                {
                    uint32 accTeam = 0;
                    if (accRace > 0)
                        accTeam = Player::TeamIdForRace(accRace);

                    if (accTeam != teamId)
                    {
                        SendCharCreate(CHAR_CREATE_PVP_TEAMS_VIOLATION);
                        return;
                    }
                }

                // search same race for cinematic or same class if need
                /// @todo check if cinematic already shown? (already logged in?; cinematic field)
                while ((skipCinematics == 1 && !haveSameRace) || createInfo->Class == CLASS_DEATH_KNIGHT)
                {
                    if (!result->NextRow())
                        break;

                    field = result->Fetch();
                    accRace = field[1].Get<uint8>();

                    if (!haveSameRace)
                        haveSameRace = createInfo->Race == accRace;

                    if (checkDeathKnightReqs)
                    {
                        uint8 acc_class = field[2].Get<uint8>();
                        if (acc_class == CLASS_DEATH_KNIGHT)
                        {
                            if (freeDeathKnightSlots > 0)
                                --freeDeathKnightSlots;

                            if (freeDeathKnightSlots == 0)
                            {
                                SendCharCreate(CHAR_CREATE_UNIQUE_CLASS_LIMIT);
                                return;
                            }
                        }

                        if (!hasHeroicReqLevel)
                        {
                            uint8 acc_level = field[0].Get<uint8>();
                            if (acc_level >= heroicReqLevel)
                                hasHeroicReqLevel = true;
                        }
                    }
                }
            }

            if (checkDeathKnightReqs)
            {
                if (!deathKnightFlagAlreadySet && hasHeroicReqLevel)
                    UpdateAccountFlag(ACCOUNT_FLAG_DEATH_KNIGHT_OK);

                if (!hasHeroicReqLevel)
                {
                    SendCharCreate(CHAR_CREATE_LEVEL_REQUIREMENT);
                    return;
                }
            }

            // Check name uniqueness in the same step as saving to database
            if (sCharacterCache->GetCharacterGuidByName(createInfo->Name))
            {
                SendCharCreate(CHAR_CREATE_NAME_IN_USE);
                return;
            }

            // MergedWorlds research 18 chunk 18.4a (plan B.2): the create block's core rules, then the modules' (all or nothing)
            if (createInfo->MWCreate.present)
            {
                std::string reason;
                if (!CheckMWCreateBlock(createInfo->MWCreate, createInfo->Race, createInfo->Gender, reason))
                {
                    LOG_INFO("server.mwcreate", "Character creation not made (account {}, name {}): {}", GetAccountId(), createInfo->Name, reason);
                    SendCharCreate(CHAR_CREATE_ERROR);
                    return;
                }
                _mwCreateRefusalText.clear();
                if (!sScriptMgr->CanCreateCharacterWithSections(this, *createInfo, reason))
                {
                    // MW-DEV T1316: the module's words for the player, before the answer (kind 2)
                    if (_mwEnumAnnounced && !_mwCreateRefusalText.empty())
                    {
                        _mwCreateRefusalText.resize(std::min<std::size_t>(_mwCreateRefusalText.size(), MW_CREATE_NOTICE_TEXT_MAX_BYTES));
                        WorldPacket notice(SMSG_MW_CREATE_NOTICE, 3 + _mwCreateRefusalText.size());
                        notice << uint8(MW_CREATE_NOTICE_VERSION) << uint8(MW_CREATE_NOTICE_REFUSED) << _mwCreateRefusalText;
                        SendPacket(&notice);
                    }
                    LOG_INFO("server.mwcreate", "Character creation stopped by a module (account {}, name {}): {}", GetAccountId(), createInfo->Name, reason);
                    SendCharCreate(CHAR_CREATE_ERROR);
                    return;
                }
            }

            std::shared_ptr<Player> newChar(new Player(this), [](Player* ptr)
            {
                // Only when player is created correctly do clean
                if (ptr->HasAtLoginFlag(AT_LOGIN_FIRST))
                {
                    ptr->CleanupsBeforeDelete();
                }
                delete ptr;
            });

            newChar->GetMotionMaster()->Initialize();
            if (!newChar->Create(sObjectMgr->GetGenerator<HighGuid::Player>().Generate(), createInfo.get()))
            {
                // Player not create (race/class/etc problem?)
                SendCharCreate(CHAR_CREATE_ERROR);
                return;
            }

            if ((haveSameRace && skipCinematics == 1) || skipCinematics == 2)
                newChar->setCinematic(1);                         // not show intro

            newChar->SetAtLoginFlag(AT_LOGIN_FIRST);              // First login

            CharacterDatabaseTransaction characterTransaction = CharacterDatabase.BeginTransaction();
            LoginDatabaseTransaction trans = LoginDatabase.BeginTransaction();

            // Player created, save it now
            newChar->SaveToDB(characterTransaction, true, false);
            // MergedWorlds research 18 chunk 18.4a (plan B.3): the modules' rows of a creation with the create block, in the same transaction
            if (createInfo->MWCreate.present)
            {
                newChar->AppendCreateClassFlags(characterTransaction);
                sScriptMgr->OnPlayerCreateSave(newChar.get(), characterTransaction);
            }
            createInfo->CharCount++;

            LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_REP_REALM_CHARACTERS);
            stmt->SetData(0, createInfo->CharCount);
            stmt->SetData(1, GetAccountId());
            stmt->SetData(2, realm.Id.Realm);
            trans->Append(stmt);

            LoginDatabase.CommitTransaction(trans);

            AddTransactionCallback(CharacterDatabase.AsyncCommitTransaction(characterTransaction)).AfterComplete([this, newChar = std::move(newChar)](bool success)
            {
                if (success)
                {
                    LOG_INFO("entities.player.character", "Account: {} (IP: {}) Create Character: {} {}", GetAccountId(), GetRemoteAddress(), newChar->GetName(), newChar->GetGUID().ToString());
                    sScriptMgr->OnPlayerCreate(newChar.get());
                    sCharacterCache->AddCharacterCacheEntry(newChar->GetGUID(), GetAccountId(), newChar->GetName(), newChar->getGender(), newChar->getRace(), newChar->getClass(), newChar->GetLevel());
                    SendCharCreate(CHAR_CREATE_SUCCESS);
                }
                else
                    SendCharCreate(CHAR_CREATE_ERROR);
            });
        };

        if (allowTwoSideAccounts && !skipCinematics && createInfo->Class != CLASS_DEATH_KNIGHT)
        {
            finalizeCharacterCreation(PreparedQueryResult(nullptr));
            return;
        }

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_CREATE_INFO);
        stmt->SetData(0, GetAccountId());
        stmt->SetData(1, (skipCinematics == 1 || createInfo->Class == CLASS_DEATH_KNIGHT) ? 10 : 1);
        queryCallback.WithPreparedCallback(std::move(finalizeCharacterCreation)).SetNextQuery(CharacterDatabase.AsyncQuery(stmt));
    }));
}

void WorldSession::HandleCharDeleteOpcode(WorldPacket& recvData)
{
    ObjectGuid guid;
    recvData >> guid;

    DropMWLoginIdentity("a character delete");      // MW-DEV 18.19a (MWLoginIdentity.h)

    // MW-DEV 18.27 1A N1 (REVIEW-1827-1A): no delete while this session's character service request is in flight (its read is queued or its
    // commit not answered), so a delete's rows can never go before a Full reset's identity and pick rows commit on another async worker
    if (_mwServiceInFlight)
    {
        LOG_INFO("entities.player.character", "Account {} tried to delete character {} while a character service request is in flight; refused",
            GetAccountId(), guid.ToString());
        sScriptMgr->OnPlayerFailedDelete(guid, GetAccountId());
        SendCharDelete(CHAR_DELETE_FAILED);
        return;
    }

    // Initiating
    uint32 initAccountId = GetAccountId();

    // can't delete loaded character
    // MergedWorlds: answered and logged, as the client otherwise waits at "Deleting Character" until it's cancelled (seen once on ROWOW 11-05, cause unknown)
    if (Player* loadedPlayer = ObjectAccessor::FindConnectedPlayer(guid))
    {
        LOG_ERROR("entities.player.character", "Account {} tried to delete character {} while it is still loaded (in world: {}, has map: {}, being teleported far: {}, session account: {}, logging out: {})",
            initAccountId, guid.ToString(), loadedPlayer->IsInWorld(), loadedPlayer->FindMap() != nullptr, loadedPlayer->IsBeingTeleportedFar(),
            loadedPlayer->GetSession() ? loadedPlayer->GetSession()->GetAccountId() : 0, loadedPlayer->GetSession() ? loadedPlayer->GetSession()->PlayerLogout() : false);
        sScriptMgr->OnPlayerFailedDelete(guid, initAccountId);
        SendCharDelete(CHAR_DELETE_FAILED);
        return;
    }
    if (sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guid.GetCounter()))
    {
        LOG_ERROR("entities.player.character", "Account {} tried to delete character {} while an offline session still holds it", initAccountId, guid.ToString());
        sScriptMgr->OnPlayerFailedDelete(guid, initAccountId);
        SendCharDelete(CHAR_DELETE_FAILED);
        return;
    }

    uint32 accountId = 0;
    uint8 level = 0;
    std::string name;

    // is guild leader
    if (sGuildMgr->GetGuildByLeader(guid))
    {
        sScriptMgr->OnPlayerFailedDelete(guid, initAccountId);
        SendCharDelete(CHAR_DELETE_FAILED_GUILD_LEADER);
        return;
    }

    // is arena team captain
    if (sArenaTeamMgr->GetArenaTeamByCaptain(guid))
    {
        sScriptMgr->OnPlayerFailedDelete(guid, initAccountId);
        SendCharDelete(CHAR_DELETE_FAILED_ARENA_CAPTAIN);
        return;
    }

    if (CharacterCacheEntry const* playerData = sCharacterCache->GetCharacterCacheByGuid(guid))
    {
        accountId = playerData->AccountId;
        name = playerData->Name;
        level = playerData->Level;
    }

    // prevent deleting other players' characters using cheating tools
    if (accountId != initAccountId)
    {
        // MergedWorlds: answered and logged (see the loaded character's check above)
        LOG_ERROR("entities.player.character", "Account {} tried to delete character {}, which the character cache gives to account {}", initAccountId, guid.ToString(), accountId);
        sScriptMgr->OnPlayerFailedDelete(guid, initAccountId);
        SendCharDelete(CHAR_DELETE_FAILED);
        return;
    }

    LOG_INFO("entities.player.character", "Account: {}, IP: {} deleted character: {}, {}, Level: {}", accountId, GetRemoteAddress(), name, guid.ToString(), level);

    // To prevent hook failure, place hook before removing reference from DB
    sScriptMgr->OnPlayerDelete(guid, initAccountId); // To prevent race conditioning, but as it also makes sense, we hand the accountId over for successful delete.
    sCalendarMgr->RemoveAllPlayerEventsAndInvites(guid);
    Player::DeleteFromDB(guid.GetCounter(), GetAccountId(), true, false);

    sWorld->UpdateRealmCharCount(GetAccountId());

    SendCharDelete(CHAR_DELETE_SUCCESS);
}

void WorldSession::HandlePlayerLoginOpcode(WorldPacket& recvData)
{
    if (!sWorld->getBoolConfig(CONFIG_REALM_LOGIN_ENABLED))
    {
        SendCharLoginFailed(LoginFailureReason::NoWorld);
        return;
    }

    if (PlayerLoading() || GetPlayer() != nullptr)
    {
        LOG_ERROR("network", "Player tried to login again, AccountId = {}", GetAccountId());
        KickPlayer("WorldSession::HandlePlayerLoginOpcode Another client logging in");
        return;
    }

    // MergedWorlds devops (plan 22): an outgoing process takes no login.  Closed without an answer: the client was entering the
    // world, so it returns by itself, onto the realm
    if (sMWStandby->Outgoing())
    {
        KickPlayer("rollover window: a login on the outgoing process");
        return;
    }

    ObjectGuid playerGuid;
    recvData >> playerGuid;

    // The ownership check is delegated to the gateway in cluster mode, but a
    // non-player GUID is invalid regardless of who authenticated the session.
    if (!playerGuid.IsPlayer() || (!sToCloud9Sidecar->ClusterModeEnabled() && !IsLegitCharacterForAccount(playerGuid)))
    {
        LOG_ERROR("network", "Account ({}) can't login with that character ({}).", GetAccountId(), playerGuid.ToString());
        KickPlayer("Account can't login with this character");
        return;
    }

    // MW-DEV 18.19a (MWLoginIdentity.h): an accepted request for this character goes with this login; any other is dropped
    TakeMWLoginIdentityForLogin(playerGuid);

    // MW-DEV 18.27 piece 2: a waiting Race change does not refuse the login as a Full reset does, so its commit has to: a login that read the rows from
    // before the commit would save the old race and the flag back over it.  The commit's answer (milliseconds) ends it.  The guard is this session's: a
    // player who disconnects and is back within those milliseconds comes with a new session, which does not know of it (accepted, Lane Core 2026-12-22)
    // T1362: setting up a world the same: a login from before its commit would play without the world until the next one
    if (_mwServiceCommitting == playerGuid)
    {
        LOG_INFO("server.mwclass", "character service: login refused: account {} character {}'s Race change or new world is being written", GetAccountId(), playerGuid.GetCounter());
        SendCharLoginFailed(LoginFailureReason::Failed);
        return;
    }

    // pussywizard:
    if (WorldSession* sess = sWorldSessionMgr->FindOfflineSessionForCharacterGUID(playerGuid.GetCounter()))
    {
        if (sess->GetAccountId() != GetAccountId())
        {
            SendCharLoginFailed(LoginFailureReason::DuplicateCharacter);
            return;
        }
    }

    // pussywizard:
    if (WorldSession* sess = sWorldSessionMgr->FindOfflineSession(GetAccountId()))
    {
        Player* p = sess->GetPlayer();
        if (!p || sess->IsKicked())
        {
            SendCharLoginFailed(LoginFailureReason::DuplicateCharacter);
            return;
        }

        if (p->GetGUID() != playerGuid)
            sess->KickPlayer("No return, go to normal loading"); // no return, go to normal loading
        else
        {
            // pussywizard: players stay ingame no matter what (prevent abuse), but allow to turn it off to stop crashing
            if (!sWorld->getBoolConfig(CONFIG_ENABLE_LOGIN_AFTER_DC))
            {
                SendCharLoginFailed(LoginFailureReason::DuplicateCharacter);
                return;
            }

            uint8 limitA = 10, limitB = 10, limitC = 10; // pussywizard: this somehow froze (probably, ahh crash logs ...), and while (far) have never frozen in LogoutPlayer o_O maybe it's the combination of while(far); while(near);
            while (sess->GetPlayer() && (sess->GetPlayer()->IsBeingTeleportedFar() || (sess->GetPlayer()->IsInWorld() && sess->GetPlayer()->IsBeingTeleportedNear())))
            {
                if (limitA == 0 || --limitA == 0)
                {
                    LOG_INFO("misc", "HandlePlayerLoginOpcode A");
                    break;
                }
                while (sess->GetPlayer() && sess->GetPlayer()->IsBeingTeleportedFar())
                {
                    if (limitB == 0 || --limitB == 0)
                    {
                        LOG_INFO("misc", "HandlePlayerLoginOpcode B");
                        break;
                    }
                    sess->HandleMoveWorldportAck();
                }
                while (sess->GetPlayer() && sess->GetPlayer()->IsInWorld() && sess->GetPlayer()->IsBeingTeleportedNear())
                {
                    if (limitC == 0 || --limitC == 0)
                    {
                        LOG_INFO("misc", "HandlePlayerLoginOpcode C");
                        break;
                    }

                    Player* plMover = sess->GetPlayer()->m_mover->ToPlayer();
                    if (!plMover)
                        break;

                    WorldPacket pkt(MSG_MOVE_TELEPORT_ACK, 20);
                    pkt << plMover->GetPackGUID();
                    pkt << uint32(0); // flags
                    pkt << uint32(0); // time
                    sess->HandleMoveTeleportAck(pkt);
                }
            }
            if (!p->FindMap() || !p->IsInWorld() || sess->IsKicked())
            {
                SendCharLoginFailed(LoginFailureReason::DuplicateCharacter);
                return;
            }

            // MergedWorlds 8c1 (T466): a logout-without-save mark means "this logout, now"; a reconnect drops it (it stays on the old
            // session, which ends without a player), so the player saves normally from here on
            if (sess->IsLogoutWithoutSave())
                LOG_INFO("server.mwlogin", "nosavelogout mark dropped: reconnect of {} ({})", p->GetName(), p->GetGUID().GetCounter());
            sess->SetPlayer(nullptr);
            SetPlayer(p);
            p->SetSession(this);
            delete p->PlayerTalkClass;
            p->PlayerTalkClass = new PlayerMenu(p->GetSession());
            DropMWLoginIdentityLogin("reconnect: the character resumes where it is");   // MW-DEV 18.19a
            HandlePlayerLoginToCharInWorld(p);
            return;
        }
    }

    // MergedWorlds account bank: every character of the account shares it, so the login reads it only once the account's
    // other character has left the world and its logout save has committed (otherwise both could hold the same items)
    // MergedWorlds devops (plan 22): and in a rollover window, once the outgoing process has saved the account's character
    if (IsAccountBankLoginBlocked() || sMWRollover->LoginHeld(this))
    {
        m_playerLoading = true;
        m_delayedLoginGuid = playerGuid;
        m_delayedLoginStartMS = GameTime::GetGameTimeMS().count();
        return;
    }

    QueryPlayerLogin(playerGuid);
}

bool WorldSession::IsAccountBankLoginBlocked() const
{
    if (Player::IsAccountBankLogoutSavePending(GetAccountId()))
        return true;

    std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
    HashMapHolder<Player>::MapType const& players = ObjectAccessor::GetPlayers();
    for (HashMapHolder<Player>::MapType::const_iterator itr = players.begin(); itr != players.end(); ++itr)
    {
        Player* otherPlayer = itr->second;
        if (otherPlayer && otherPlayer->GetSession() && otherPlayer->GetSession() != this && otherPlayer->GetSession()->GetAccountId() == GetAccountId())
            return true;
    }
    return false;
}

void WorldSession::ProcessDelayedPlayerLogin()
{
    if (!m_delayedLoginGuid)
        return;

    if (sMWStandby->Outgoing())         // MergedWorlds devops (plan 22): it waited while this process went into sunset
    {
        m_delayedLoginGuid.Clear();
        m_playerLoading = false;
        KickPlayer("rollover window: a login on the outgoing process");
        return;
    }

    if (IsAccountBankLoginBlocked() || sMWRollover->LoginHeld(this))
    {
        // the other character always leaves within a few updates; give up rather than risk loading a stale account bank
        if (getMSTimeDiff(m_delayedLoginStartMS, GameTime::GetGameTimeMS().count()) < 60 * IN_MILLISECONDS)
            return;

        LOG_ERROR("network", "WorldSession::ProcessDelayedPlayerLogin: account {} still has another character in the world or saving after 60 seconds, login of {} refused",
            GetAccountId(), m_delayedLoginGuid.ToString());
        m_delayedLoginGuid.Clear();
        m_playerLoading = false;
        SendCharLoginFailed(LoginFailureReason::Failed);
        return;
    }

    ObjectGuid playerGuid = m_delayedLoginGuid;
    m_delayedLoginGuid.Clear();
    m_playerLoading = false;
    if (GetPlayer())
        return;

    QueryPlayerLogin(playerGuid);
}

void WorldSession::QueryPlayerLogin(ObjectGuid playerGuid)
{
    std::shared_ptr<LoginQueryHolder> holder = std::make_shared<LoginQueryHolder>(GetAccountId(), playerGuid);
    if (!holder->Initialize())
        return;
    holder->SetMWLoginWorld(TakeMWLoginWorld(playerGuid));     // MW-DEV 18.19a: a login by identity (MWLoginIdentity.h)

    m_playerLoading = true;
    AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(holder)).AfterComplete([this](SQLQueryHolderBase const& holder)
    {
        HandlePlayerLoginFromDB(static_cast<LoginQueryHolder const&>(holder));
    });
}

void WorldSession::HandlePlayerLoginFromDB(LoginQueryHolder const& holder)
{
    m_playerLoading = true; // Set here for direct callers.
    ObjectGuid playerGuid = holder.GetGuid();

    // MW-DEV 18.27 1A (PLAN-1827-1 section 4.3, Q2; BUILD-PLAN-1A Lane Core review, row 6 corrected): a character with a Full reset pending
    // (MW_AT_LOGIN_FULL_RESET, MWCharEnum.h) does not enter the world until the reset is applied at the character list, so "Enter World
    // disabled" is not only the client's.  at_login is read from the login's own character row (CHAR_SEL_CHARACTER's column 38, as
    // Player::LoadFromDB reads it), before any Player is made: no new query, nothing to tear down.  The session goes back to the character
    // list as stock's other refused logins leave it (ProcessDelayedPlayerLogin's): m_playerLoading cleared, SMSG_CHARACTER_LOGIN_FAILED with
    // LoginFailureReason::LockedForTransfer (T1548): "You cannot log in until the character update process you recently initiated is complete".  Not
    // Failed: a client that returns by itself after a lost connection or a release switch takes that for a world that isn't ready and asks again, up
    // to 30 times (MWReturn::OnCharacterLoginFailed); with this one it stays at the character list.  A GM clears the flag with
    // .character fullreset <name> clear.  No row: the stock path below refuses it as before
    if (PreparedQueryResult characterRow = holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_FROM))
    {
        uint32 const atLoginFlags = (*characterRow)[38].Get<uint16>();
        if (atLoginFlags & MW_AT_LOGIN_FULL_RESET)
        {
            LOG_INFO("server.mwclass", "character service: login refused: account {} character {} has a Full reset pending", GetAccountId(),
                playerGuid.GetCounter());
            m_playerLoading = false;
            SendCharLoginFailed(LoginFailureReason::LockedForTransfer);
            return;
        }
    }

    Player* pCurrChar = new Player(this);
    // MW-DEV 18.19a/b1: a login by identity hands its world to the Player; LoadFromDB's position override takes it (PlayerLoginIdentity.cpp)
    if (holder.GetMWLoginWorld() != MW_LOGIN_IDENTITY_NO_WORLD)
    {
        LOG_INFO("server.mwlogin", "login identity: account {} character {}: loads as world {}", GetAccountId(), playerGuid.GetCounter(),
            uint32(holder.GetMWLoginWorld()));
        pCurrChar->SetMWLoginWorld(holder.GetMWLoginWorld());
    }
    // for send server info and strings (config)
    ChatHandler chH = ChatHandler(pCurrChar->GetSession());

    // "GetAccountId() == db stored account id" checked in LoadFromDB (prevent login not own character using cheating tools)
    if (!pCurrChar->LoadFromDB(playerGuid, holder))
    {
        SetPlayer(nullptr);
        KickPlayer("WorldSession::HandlePlayerLogin Player::LoadFromDB failed"); // disconnect client, player no set to session and it will not deleted or saved at kick
        delete pCurrChar; // delete it manually
        m_playerLoading = false;
        return;
    }

    pCurrChar->GetMotionMaster()->Initialize();
    pCurrChar->SendDungeonDifficulty(false);

    WorldPacket data(SMSG_LOGIN_VERIFY_WORLD, 20);
    data << pCurrChar->GetMapId();
    data << pCurrChar->GetPositionX();
    data << pCurrChar->GetPositionY();
    data << pCurrChar->GetPositionZ();
    data << pCurrChar->GetOrientation();
    SendPacket(&data);

    // load player specific part before send times
    LoadAccountData(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_DATA), PER_CHARACTER_CACHE_MASK);
    SendAccountDataTimes(PER_CHARACTER_CACHE_MASK);

    data.Initialize(SMSG_FEATURE_SYSTEM_STATUS, 2);         // added in 2.2.0
    data << uint8(2);                                       // 2 - COMPLAINT_ENABLED_WITH_AUTO_IGNORE
    data << uint8(0);                                       // enable(1)/disable(0) voice chat interface in client
    SendPacket(&data);

    // Send MOTD
    {
        SendPacket(sMotdMgr->GetMotdPacket(pCurrChar->GetSession()->GetSessionDbLocaleIndex()));

        // send server info
        if (sWorld->getIntConfig(CONFIG_ENABLE_SINFO_LOGIN) == 1)
            chH.PSendSysMessage("{}", GitRevision::GetFullVersion());
    }

    if (!sToCloud9Sidecar->ClusterModeEnabled())
    {
        if (uint32 guildId = sCharacterCache->GetCharacterGuildIdByGuid(pCurrChar->GetGUID()))
        {
            Guild* guild = sGuildMgr->GetGuildById(guildId);
            Guild::Member const* member = guild ? guild->GetMember(pCurrChar->GetGUID()) : nullptr;
            if (member)
            {
                pCurrChar->SetInGuild(guildId);
                pCurrChar->SetRank(member->GetRankId());
                guild->SendLoginInfo(this);
            }
            else
            {
                LOG_ERROR("network.opcode", "Player {} ({}) marked as member of not existing guild (id: {}), removing guild membership for player.",
                    pCurrChar->GetName(), pCurrChar->GetGUID().ToString(), guildId);
                pCurrChar->SetInGuild(0);
                pCurrChar->SetRank(0);
            }
        }
        else
        {
            pCurrChar->SetInGuild(0);
            pCurrChar->SetRank(0);
        }
    }
    else
    {
        pCurrChar->SetInGuild(0);
        pCurrChar->SetRank(0);
    }

    data.Initialize(SMSG_LEARNED_DANCE_MOVES, 4 + 4);
    data << uint32(0);
    data << uint32(0);
    SendPacket(&data);

    pCurrChar->SendInitialPacketsBeforeAddToMap(MW_INITIAL_PACKETS_LOGIN);   // MW-DEV 75a: SMSG_MW_SPELL_OWNERS forced, why login

    //Show cinematic at the first time that player login
    if (!pCurrChar->getCinematic())
    {
        pCurrChar->setCinematic(1);

        if (ChrClassesEntry const* cEntry = sChrClassesStore.LookupEntry(pCurrChar->getClass()))
        {
            // MergedWorlds (Nathan 2026-11-22): a character who starts in another game's world (Norrath, Midgard, ...) gets no race or class
            // intro, which shows Azeroth; they see their character at once
            bool const startsInAzeroth = MapWorlds::GetWorldOfMap(pCurrChar->GetMapId()) == MAP_WORLD_AZEROTH;
            if (startsInAzeroth && cEntry->CinematicSequence)
                pCurrChar->GetCinematicMgr().StartCinematic(cEntry->CinematicSequence);
            else if (startsInAzeroth)
            {
                if (ChrRacesEntry const* rEntry = sChrRacesStore.LookupEntry(pCurrChar->getRace()))
                    pCurrChar->GetCinematicMgr().StartCinematic(rEntry->CinematicSequence);
            }

            // send new char string if not empty
            std::string_view newCharString = sWorld->getStringConfig(CONFIG_NEW_CHAR_STRING);
            if (!newCharString.empty())
                chH.PSendSysMessage("{}", newCharString);
        }
    }

    // Xinef: moved this from below
    ObjectAccessor::AddObject(pCurrChar);

    if (!pCurrChar->GetMap()->AddPlayerToMap(pCurrChar) || !pCurrChar->CheckInstanceLoginValid())
    {
        AreaTriggerTeleport const* at = sObjectMgr->GetGoBackTrigger(pCurrChar->GetMapId());
        if (at)
            pCurrChar->TeleportTo(at->target_mapId, at->target_X, at->target_Y, at->target_Z, pCurrChar->GetOrientation());
        else
            pCurrChar->TeleportTo(pCurrChar->m_homebindMapId, pCurrChar->m_homebindX, pCurrChar->m_homebindY, pCurrChar->m_homebindZ, pCurrChar->GetOrientation());

        // Probably a hackfix, but currently the best workaround to prevent character names showing as Unknown after teleport out from instances at login.
        pCurrChar->GetSession()->SendNameQueryOpcode(pCurrChar->GetGUID());
    }

    pCurrChar->SendInitialPacketsAfterAddToMap();

    if (!sToCloud9Sidecar->ClusterModeEnabled())
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_ONLINE);
        stmt->SetData(0, pCurrChar->GetGUID().GetCounter());
        CharacterDatabase.Execute(stmt);
    }

    LoginDatabasePreparedStatement* loginStmt = LoginDatabase.GetPreparedStatement(LOGIN_UPD_ACCOUNT_ONLINE);
    loginStmt->SetData(0, realm.Id.Realm);
    loginStmt->SetData(1, GetAccountId());
    LoginDatabase.Execute(loginStmt);

    pCurrChar->SetInGameTime(GameTime::GetGameTimeMS().count());

    // announce group about member online (must be after add to player list to receive announce to self)
    if (Group* group = pCurrChar->GetGroup())
    {
        group->SendUpdate();
        group->ResetMaxEnchantingLevel();
    }

    // pussywizard: send instance welcome message as when entering the instance through a portal
    if (MapDifficulty const* mapDiff = GetMapDifficultyData(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty()))
        if (mapDiff->resetTime)
            if (time_t timeReset = sInstanceSaveMgr->GetResetTimeFor(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty()))
            {
                uint32 timeleft = uint32(timeReset - GameTime::GetGameTime().count());
                pCurrChar->SendInstanceResetWarning(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty(), timeleft, true);
            }

    // pussywizard: ensure that we end up on map with our loaded transport:
    if (Transport* t = pCurrChar->GetTransport())
        if (!t->IsInMap(pCurrChar))
        {
            t->RemovePassenger(pCurrChar);
            pCurrChar->m_transport = nullptr;
            pCurrChar->m_movementInfo.transport.Reset();
            pCurrChar->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
        }

    // friend status
    sSocialMgr->SendFriendStatus(pCurrChar, FRIEND_ONLINE, pCurrChar->GetGUID(), true);

    // Place character in world (and load zone) before some object loading
    pCurrChar->LoadCorpse(holder.GetPreparedResult(PLAYER_LOGIN_QUERY_LOAD_CORPSE_LOCATION));

    // Set FFA PvP for non GM in non-rest mode
    if (sWorld->IsFFAPvPRealm() && !pCurrChar->IsGameMaster() && !pCurrChar->HasPlayerFlag(PLAYER_FLAGS_RESTING))
        if (!pCurrChar->HasByteFlag(UNIT_FIELD_BYTES_2, 1, UNIT_BYTE2_FLAG_FFA_PVP))
        {
            sScriptMgr->OnPlayerFfaPvpStateUpdate(pCurrChar,true);
            pCurrChar->SetByteFlag(UNIT_FIELD_BYTES_2, 1, UNIT_BYTE2_FLAG_FFA_PVP);
        }

    if (pCurrChar->HasPlayerFlag(PLAYER_FLAGS_CONTESTED_PVP))
    {
        pCurrChar->SetContestedPvP(nullptr, false);
    }

    // Apply at_login requests
    if (pCurrChar->HasAtLoginFlag(AT_LOGIN_RESET_SPELLS))
    {
        pCurrChar->resetSpells();
        ChatHandler(this).SendNotification(LANG_RESET_SPELLS);
    }

    if (pCurrChar->HasAtLoginFlag(AT_LOGIN_RESET_TALENTS))
    {
        pCurrChar->resetTalents(true);
        pCurrChar->SendTalentsInfoData(false);              // original talents send already in to SendInitialPacketsBeforeAddToMap, resend reset state
        ChatHandler(this).SendNotification(LANG_RESET_TALENTS);
    }

    if (pCurrChar->HasAtLoginFlag(AT_LOGIN_CHECK_ACHIEVS))
    {
        // If we process the check while players are loading they won't be notified of the changes.
        pCurrChar->m_Events.AddEventAtOffset([pCurrChar]
        {
            // MergedWorlds 8i (Lane Core S1): out of the EQWOW world the legacy gate would skip most of the check, so the flag is kept for the
            // first login in the EQWOW world.  Decided once, 1 s after the login: a held login (a form, its put-back, a map of another world)
            // defers the whole check, the exempt types too, to the next login, even if the character walks into the EQWOW world meanwhile
            if (pCurrChar->GetNonEQWOWAchievementWorld() != MW_CLASS_WORLD_NONE)
                return;
            pCurrChar->RemoveAtLoginFlag(AT_LOGIN_CHECK_ACHIEVS, true);
            pCurrChar->CheckAllAchievementCriteria();
        }, 1s);
    }

    bool firstLogin = pCurrChar->HasAtLoginFlag(AT_LOGIN_FIRST);
    if (firstLogin)
    {
        PlayerInfo const* info = sObjectMgr->GetPlayerInfo(pCurrChar->getRace(), pCurrChar->getClass());
        for (uint32 spellId : info->castSpells)
        {
            pCurrChar->CastSpell(pCurrChar, spellId, true);
        }

        // start with every map explored
        if (sWorld->getBoolConfig(CONFIG_START_ALL_EXPLORED))
        {
            for (uint8 i = 0; i < PLAYER_EXPLORED_ZONES_SIZE; i++)
            {
                pCurrChar->SetFlag(PLAYER_EXPLORED_ZONES_1 + i, 0xFFFFFFFF);
            }
        }

        // Reputations if "StartAllReputation" is enabled, -- TODO: Fix this in a better way
        if (sWorld->getBoolConfig(CONFIG_START_ALL_REP))
        {
            ReputationMgr& repMgr = pCurrChar->GetReputationMgr();

            auto SendFullReputation = [&repMgr](std::initializer_list<uint32> factionsList)
            {
                for (auto const& itr : factionsList)
                {
                    repMgr.SetOneFactionReputation(sFactionStore.LookupEntry(itr), 42999.f, false);
                }
            };

            SendFullReputation({ 942, 935, 936, 1011, 970, 967, 989, 932, 934, 1038, 1077, 1106, 1104, 1090, 1098, 1156, 1073, 1105, 1119, 1091 });

            switch (pCurrChar->GetFaction())
            {
                case ALLIANCE:
                    SendFullReputation({ 72, 47, 69, 930, 730, 978, 54, 946, 1037, 1068, 1126, 1094, 1050 });
                    break;
                case HORDE:
                    SendFullReputation({ 76, 68, 81, 911, 729, 941, 530, 947, 1052, 1067, 1124, 1064, 1085 });
                    break;
                default:
                    break;
            }

            repMgr.SendStates();
        }
    }

    // show time before shutdown if shutdown planned.
    if (sWorld->IsShuttingDown())
        sWorld->ShutdownMsg(true, pCurrChar);

    if (sWorld->getBoolConfig(CONFIG_ALL_TAXI_PATHS))
        pCurrChar->SetTaxiCheater(true);

    if (pCurrChar->IsGameMaster())
        ChatHandler(this).SendNotification(LANG_GM_ON);

    std::string IP_str = GetRemoteAddress();
    LOG_INFO("entities.player", "Account: {} (IP: {}) Login Character:[{}] ({}) Level: {}",
                  GetAccountId(), IP_str, pCurrChar->GetName(), pCurrChar->GetGUID().ToString(), pCurrChar->GetLevel());

    if (!pCurrChar->IsStandState() && !pCurrChar->HasUnitState(UNIT_STATE_STUNNED))
        pCurrChar->SetStandState(UNIT_STAND_STATE_STAND);

    m_playerLoading = false;

    // Handle Login-Achievements (should be handled after loading)
    _player->UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_ON_LOGIN, 1);

    // Xinef: fix vendors falling of player vehicle, due to isBeingLoaded checks
    if (pCurrChar->IsInWorld())
    {
        if (pCurrChar->GetMountBlockId() && !pCurrChar->HasMountedAura())
        {
            pCurrChar->CastSpell(pCurrChar, pCurrChar->GetMountBlockId(), true);
            pCurrChar->SetMountBlockId(0);

            // Xinef: refresh this in case mount aura changes anything (eg no fly zone)
            pCurrChar->UpdateAreaDependentAuras(pCurrChar->GetAreaId());
            pCurrChar->UpdateZoneDependentAuras(pCurrChar->GetZoneId());
        }
    }

    // pussywizard: pvp mode
    pCurrChar->RemovePlayerFlag(PLAYER_FLAGS_PVP_TIMER);
    if (pCurrChar->HasPlayerFlag(PLAYER_FLAGS_IN_PVP))
        pCurrChar->UpdatePvP(true, true);

    // pussywizard: on login it's not possible to go back to arena as a spectator, HandleMoveWorldportAckOpcode is not sent, so call it here
    pCurrChar->SetIsSpectator(false);

    // xinef: do this after everything is loaded
    pCurrChar->ContinueTaxiFlight();

    // reset for all pets before pet loading
    if (pCurrChar->HasAtLoginFlag(AT_LOGIN_RESET_PET_TALENTS))
        Pet::resetTalentsForAllPetsOf(pCurrChar);

    // Load pet if any (if player not alive and in taxi flight or another then pet will remember as temporary unsummoned)
    pCurrChar->LoadPet();

    if (pCurrChar->GetSession()->GetRecruiterId() != 0 || pCurrChar->GetSession()->IsARecruiter())
    {
        bool isReferrer = pCurrChar->GetSession()->IsARecruiter();

        for (auto const& [accID, session] : sWorldSessionMgr->GetAllSessions())
        {
            if (!session->GetRecruiterId() && !session->IsARecruiter())
                continue;

            if ((isReferrer && pCurrChar->GetSession()->GetAccountId() == session->GetRecruiterId()) || (!isReferrer && pCurrChar->GetSession()->GetRecruiterId() == session->GetAccountId()))
            {
                Player* rf = session->GetPlayer();
                if (rf)
                {
                    pCurrChar->SendUpdateToPlayer(rf);
                    rf->SendUpdateToPlayer(pCurrChar);
                }
            }
        }
    }

    sScriptMgr->OnPlayerLogin(pCurrChar);

    if (pCurrChar->HasAtLoginFlag(AT_LOGIN_FIRST))
    {
        pCurrChar->RemoveAtLoginFlag(AT_LOGIN_FIRST);
        // MergedWorlds research 18 chunk 18.4a (plan B.3): a set made at creation: each seated class not of Azeroth gets its first activation,
        // before the modules' first-login hook (mod-everquest skips its own class start for such a set, 18.5)
        pCurrChar->ActivateClassesMadeAtCreate();
        sScriptMgr->OnPlayerFirstLogin(pCurrChar);
    }

    METRIC_EVENT("player_events", "Login", pCurrChar->GetName());
}

void WorldSession::HandlePlayerLoginToCharInWorld(Player* pCurrChar)
{
    ChatHandler chH = ChatHandler(this);
    m_playerLoading = true;

    // Exit vehicle on reconnect - the client has fully reset so
    // the player can no longer control the vehicle. Without this
    // the player is stuck: server-side still seated, but the
    // client has no vehicle UI or movement control.
    if (pCurrChar->GetVehicle())
        pCurrChar->ExitVehicle();

    pCurrChar->SendDungeonDifficulty(false);

    WorldPacket data(SMSG_LOGIN_VERIFY_WORLD, 20);
    data << pCurrChar->GetMapId();
    data << pCurrChar->GetPositionX();
    data << pCurrChar->GetPositionY();
    data << pCurrChar->GetPositionZ();
    data << pCurrChar->GetOrientation();
    SendPacket(&data);

    SendAccountDataTimes(PER_CHARACTER_CACHE_MASK);

    data.Initialize(SMSG_FEATURE_SYSTEM_STATUS, 2);         // added in 2.2.0
    data << uint8(2);                                       // unknown value
    data << uint8(0);                                       // enable(1)/disable(0) voice chat interface in client
    SendPacket(&data);

    // Send MOTD
    {
        SendPacket(sMotdMgr->GetMotdPacket(pCurrChar->GetSession()->GetSessionDbLocaleIndex()));

        // send server info
        if (sWorld->getIntConfig(CONFIG_ENABLE_SINFO_LOGIN) == 1)
            chH.PSendSysMessage("{}", GitRevision::GetFullVersion());

        LOG_DEBUG("network.opcode", "WORLD: Sent server info");
    }

    data.Initialize(SMSG_LEARNED_DANCE_MOVES, 4 + 4);
    data << uint32(0);
    data << uint32(0);
    SendPacket(&data);

    // Xinef: fix possible problem with flag UNIT_FLAG_STUNNED added during logout
    if (pCurrChar->HasUnitState(UNIT_STATE_LOGOUT_TIMER))
    {
        pCurrChar->SetRooted(false, true, true);
        pCurrChar->RemoveUnitFlag(UNIT_FLAG_STUNNED);
    }

    if (pCurrChar->GetPendingFlightChange() <= pCurrChar->GetMapChangeOrderCounter())
    {
        if (!pCurrChar->HasIncreaseMountedFlightSpeedAura() && !pCurrChar->HasFlyAura())
            pCurrChar->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_CAN_FLY);
    }

    // MergedWorlds: the movement keys the old client held went with it.  A client that dropped mid-run left FORWARD (or a strafe, turn,
    // pitch, ascent) in the character's movement, which the new client was given with itself: its unit kept running in place with no key
    // held (a CoH hero's run cycle) until a move start and stop cleared it.  The others see it stop too
    uint32 const heldKeyFlags = MOVEMENTFLAG_FORWARD | MOVEMENTFLAG_BACKWARD | MOVEMENTFLAG_STRAFE_LEFT | MOVEMENTFLAG_STRAFE_RIGHT |
        MOVEMENTFLAG_LEFT | MOVEMENTFLAG_RIGHT | MOVEMENTFLAG_PITCH_UP | MOVEMENTFLAG_PITCH_DOWN | MOVEMENTFLAG_ASCENDING | MOVEMENTFLAG_DESCENDING;
    if (pCurrChar->m_movementInfo.HasMovementFlag(heldKeyFlags))
    {
        pCurrChar->m_movementInfo.RemoveMovementFlag(heldKeyFlags);
        if (!pCurrChar->IsRooted())
            pCurrChar->SendMovementFlagUpdate();
    }

    // MergedWorlds stage 5 (chunk 5.5c): the client starts this login from empty spell modifier tables
    pCurrChar->ForgetSentSpellMods();
    // MW-DEV 66e-1 (Lane Core M1): nor has it the transmog state: the reconnect gets the login 0x550 again
    pCurrChar->ForgetSentTransmogState();
    // MW-DEV 75a (PLAN-75a section 3 item 2, Rev 1 MF2): nor the spell owners' list: the cache starts empty, and the send below is forced (why reconnect)
    pCurrChar->ForgetSentSpellOwners();
    // MW-DEV T1653: nor the Meta state, the currencies, the Progression summary and the class pets
    pCurrChar->ResendStatesToNewClient();
    pCurrChar->SendInitialPacketsBeforeAddToMap(MW_INITIAL_PACKETS_RECONNECT);

    // necessary actions from AddPlayerToMap:
    pCurrChar->GetMap()->SendInitTransports(pCurrChar);
    pCurrChar->GetMap()->SendInitSelf(pCurrChar);

    // If we are logging into an existing player, simply clear visibility references
    // so player will receive a fresh list of new objects on the next vis update.
    pCurrChar->GetObjectVisibilityContainer().CleanVisibilityReferences();
    pCurrChar->UpdateObjectVisibility(false);

    pCurrChar->CleanupChannels();
    pCurrChar->SendInitialPacketsAfterAddToMap();
    uint32 currZone, currArea;
    pCurrChar->GetZoneAndAreaId(currZone, currArea);
    pCurrChar->SendInitWorldStates(currZone, currArea);
    pCurrChar->SetInGameTime(GameTime::GetGameTimeMS().count());

    // Xinef: we need to resend all spell mods.  MergedWorlds stage 5 (chunk 5.5c): the stock sums only (all of them with one WoW class); the
    // other families' went with the class set in SendInitialPacketsBeforeAddToMap (Player::SyncSpellModsWithClient)
    MWSpellModFamilies const otherSpellModFamilies = pCurrChar->GetSpellModOtherClientFamilies();
    for (uint16 Opcode = SMSG_SET_FLAT_SPELL_MODIFIER; Opcode <= SMSG_SET_PCT_SPELL_MODIFIER; ++Opcode) // PCT = FLAT+1
    {
        uint32 modType = (Opcode == SMSG_SET_FLAT_SPELL_MODIFIER) ? SPELLMOD_FLAT : SPELLMOD_PCT;
        for (uint32 opType = SPELLMOD_DAMAGE; opType < MAX_SPELLMOD; ++opType)
        {
            int32 i = 0;
            flag96 _mask = 0;
            SpellModContainer const& spellMods = pCurrChar->GetSpellModList(opType);
            if (spellMods.empty())
                continue;

            for (int32 eff = 0; eff < 96; ++eff)
            {
                if (eff != 0 && eff % 32 == 0)
                    _mask[i++] = 0;

                _mask[i] = uint32(1) << (eff - (32 * i));
                int32 val = 0;
                for (auto const& spellMod : spellMods)
                    if (spellMod->type == modType && spellMod->mask & _mask && Player::GetSpellModClientFamily(spellMod, otherSpellModFamilies) == 0)
                        val += spellMod->value;

                if (val == 0)
                    continue;

                WorldPacket data(Opcode, (1 + 1 + 4));
                data << uint8(eff);
                data << uint8(opType);
                data << int32(val);
                SendPacket(&data);
                pCurrChar->NoteSentSpellMod(0, SpellModType(modType), uint8(opType), uint8(eff), val);
            }
        }
    }

    if (Group* group = pCurrChar->GetGroup())
        group->SendUpdate();

    // pussywizard: send instance welcome message as when entering the instance through a portal
    if (MapDifficulty const* mapDiff = GetMapDifficultyData(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty()))
        if (mapDiff->resetTime)
            if (time_t timeReset = sInstanceSaveMgr->GetResetTimeFor(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty()))
            {
                uint32 timeleft = uint32(timeReset - GameTime::GetGameTime().count());
                GetPlayer()->SendInstanceResetWarning(pCurrChar->GetMap()->GetId(), pCurrChar->GetMap()->GetDifficulty(), timeleft, true);
            }

    // this shouldn't do anything, becaues offline can't be on taxi, but just in case
    pCurrChar->ContinueTaxiFlight();

    // send pet data, action bar, talents, etc.
    pCurrChar->PetSpellInitialize();
    pCurrChar->SendTalentsInfoData(true);

    // show time before shutdown if shutdown planned.
    if (sWorld->IsShuttingDown())
        sWorld->ShutdownMsg(true, pCurrChar);

    if (pCurrChar->IsGameMaster())
        ChatHandler(pCurrChar->GetSession()).SendNotification(LANG_GM_ON);

    m_playerLoading = false;
}

void WorldSession::HandlePlayerLoginToCharOutOfWorld(Player* /*pCurrChar*/)
{
    ABORT();
}

void WorldSession::HandleSetFactionAtWar(WorldPacket& recvData)
{
    uint32 repListID;
    uint8  flag;

    recvData >> repListID;
    recvData >> flag;

    GetPlayer()->GetReputationMgr().SetAtWar(repListID, flag);
}

//I think this function is never used :/ I dunno, but i guess this opcode not exists
void WorldSession::HandleSetFactionCheat(WorldPacket& /*recvData*/)
{
    LOG_ERROR("network.opcode", "WORLD SESSION: HandleSetFactionCheat, not expected call, please report.");
    GetPlayer()->GetReputationMgr().SendStates();
}

void WorldSession::HandleTutorialFlag(WorldPacket& recvData)
{
    uint32 data;
    recvData >> data;

    uint8 index = uint8(data / 32);
    if (index >= MAX_ACCOUNT_TUTORIAL_VALUES)
        return;

    uint32 value = (data % 32);

    uint32 flag = GetTutorialInt(index);
    flag |= (1 << value);
    SetTutorialInt(index, flag);
}

void WorldSession::HandleTutorialClear(WorldPacket& /*recvData*/)
{
    for (uint8 i = 0; i < MAX_ACCOUNT_TUTORIAL_VALUES; ++i)
        SetTutorialInt(i, 0xFFFFFFFF);
}

void WorldSession::HandleTutorialReset(WorldPacket& /*recvData*/)
{
    for (uint8 i = 0; i < MAX_ACCOUNT_TUTORIAL_VALUES; ++i)
        SetTutorialInt(i, 0x00000000);
}

void WorldSession::HandleSetWatchedFactionOpcode(WorldPacket& recvData)
{
    uint32 fact;
    recvData >> fact;
    GetPlayer()->SetUInt32Value(PLAYER_FIELD_WATCHED_FACTION_INDEX, fact);
}

void WorldSession::HandleSetFactionInactiveOpcode(WorldPacket& recvData)
{
    uint32 replistid;
    uint8 inactive;
    recvData >> replistid >> inactive;

    _player->GetReputationMgr().SetInactive(replistid, inactive);
}

void WorldSession::HandleShowingHelmOpcode(WorldPackets::Character::ShowingHelm& packet)
{
    if (packet.ShowHelm)
        _player->RemovePlayerFlag(PLAYER_FLAGS_HIDE_HELM);
    else
        _player->SetPlayerFlag(PLAYER_FLAGS_HIDE_HELM);
}

void WorldSession::HandleShowingCloakOpcode(WorldPackets::Character::ShowingCloak& packet)
{
    if (packet.ShowCloak)
        _player->RemovePlayerFlag(PLAYER_FLAGS_HIDE_CLOAK);
    else
        _player->SetPlayerFlag(PLAYER_FLAGS_HIDE_CLOAK);
}

void WorldSession::HandleCharRenameOpcode(WorldPacket& recvData)
{
    std::shared_ptr<CharacterRenameInfo> renameInfo = std::make_shared<CharacterRenameInfo>();

    recvData >> renameInfo->Guid
             >> renameInfo->Name;

    // prevent character rename to invalid name
    if (!normalizePlayerName(renameInfo->Name))
    {
        SendCharRename(CHAR_NAME_NO_NAME, renameInfo.get());
        return;
    }

    uint8 res = ObjectMgr::CheckPlayerName(renameInfo->Name, true);
    if (res != CHAR_NAME_SUCCESS)
    {
        if (res != CHAR_NAME_RESERVED || !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RESERVEDNAME))
        {
            SendCharRename(ResponseCodes(res), renameInfo.get());
            return;
        }
    }

    // Ensure that the character belongs to the current account, that rename at login is enabled
    // and that there is no character with the desired new name
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_FREE_NAME);

    stmt->SetData(0, renameInfo->Guid.GetCounter());
    stmt->SetData(1, GetAccountId());
    stmt->SetData(2, renameInfo->Name);

    _queryProcessor.AddCallback(CharacterDatabase.AsyncQuery(stmt)
        .WithPreparedCallback(std::bind(&WorldSession::HandleCharRenameCallBack, this, renameInfo, std::placeholders::_1)));
}

void WorldSession::HandleCharRenameCallBack(std::shared_ptr<CharacterRenameInfo> renameInfo, PreparedQueryResult result)
{
    if (!result)
    {
        SendCharRename(CHAR_CREATE_ERROR, renameInfo.get());
        return;
    }

    Field* fields = result->Fetch();

    ObjectGuid::LowType guidLow = fields[0].Get<uint32>();
    std::string oldName = fields[1].Get<std::string>();
    uint16 atLoginFlags = fields[2].Get<uint16>();

    if (!(atLoginFlags & AT_LOGIN_RENAME))
    {
        SendCharRename(CHAR_CREATE_ERROR, renameInfo.get());
        return;
    }

    atLoginFlags &= ~AT_LOGIN_RENAME;

    // pussywizard:
    if (ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guidLow)) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guidLow))
    {
        SendCharRename(CHAR_CREATE_ERROR, renameInfo.get());
        return;
    }

    // Update name and at_login flag in the db
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_NAME_AT_LOGIN);
    stmt->SetData(0, renameInfo->Name);
    stmt->SetData(1, atLoginFlags);
    stmt->SetData(2, guidLow);
    CharacterDatabase.Execute(stmt);

    // Removed declined name from db
    if (sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_DECLINED_NAME);
        stmt->SetData(0, guidLow);
        CharacterDatabase.Execute(stmt);
    }

    LOG_INFO("entities.player.character", "Account: {} (IP: {}), Character [{}] (guid: {}) Changed name to: {}", GetAccountId(), GetRemoteAddress(), oldName, guidLow, renameInfo->Name);

    SendCharRename(RESPONSE_SUCCESS, renameInfo.get());

    // xinef: update global data
    sCharacterCache->UpdateCharacterData(renameInfo->Guid, renameInfo->Name);
}

void WorldSession::HandleSetPlayerDeclinedNames(WorldPacket& recvData)
{
    // pussywizard:
    if (!sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
        return;

    ObjectGuid guid;
    recvData >> guid;

    // not accept declined names for unsupported languages
    std::string name;
    if (!sCharacterCache->GetCharacterNameByGuid(guid, name))
    {
        SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
        return;
    }

    std::wstring wname;
    if (!Utf8toWStr(name, wname))
    {
        SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
        return;
    }

    if (!isCyrillicCharacter(wname[0]))                      // name already stored as only single alphabet using
    {
        SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
        return;
    }

    std::string name2;
    DeclinedName declinedname;

    recvData >> name2;

    if (name2 != name)                                       // character have different name
    {
        SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
        return;
    }

    for (int i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
    {
        recvData >> declinedname.name[i];
        if (!normalizePlayerName(declinedname.name[i]))
        {
            SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
            return;
        }
    }

    if (!ObjectMgr::CheckDeclinedNames(wname, declinedname))
    {
        SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_ERROR, guid);
        return;
    }

    for (int i = 0; i < MAX_DECLINED_NAME_CASES; ++i)
        CharacterDatabase.EscapeString(declinedname.name[i]);

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_DECLINED_NAME);
    stmt->SetData(0, guid.GetCounter());
    trans->Append(stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_DECLINED_NAME);
    stmt->SetData(0, guid.GetCounter());

    for (uint8 i = 0; i < 5; i++)
        stmt->SetData(i + 1, declinedname.name[i]);

    trans->Append(stmt);

    CharacterDatabase.CommitTransaction(trans);

    SendSetPlayerDeclinedNamesResult(DECLINED_NAMES_RESULT_SUCCESS, guid);
}

void WorldSession::HandleAlterAppearance(WorldPacket& recvData)
{
    LOG_DEBUG("network", "CMSG_ALTER_APPEARANCE");

    uint32 Hair, Color, FacialHair, SkinColor;
    recvData >> Hair >> Color >> FacialHair >> SkinColor;

    BarberShopStyleEntry const* bs_hair = sBarberShopStyleStore.LookupEntry(Hair);

    if (!bs_hair || bs_hair->type != 0 || bs_hair->race != _player->getRace() || bs_hair->gender != _player->getGender())
        return;

    BarberShopStyleEntry const* bs_facialHair = sBarberShopStyleStore.LookupEntry(FacialHair);

    if (!bs_facialHair || bs_facialHair->type != 2 || bs_facialHair->race != _player->getRace() || bs_facialHair->gender != _player->getGender())
        return;

    BarberShopStyleEntry const* bs_skinColor = sBarberShopStyleStore.LookupEntry(SkinColor);

    if (bs_skinColor && (bs_skinColor->type != 3 || bs_skinColor->race != _player->getRace() || bs_skinColor->gender != _player->getGender()))
        return;

    GameObject* go = _player->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_BARBER_CHAIR, 5.0f);
    if (!go)
    {
        WorldPacket data(SMSG_BARBER_SHOP_RESULT, 4);
        data << uint32(2);
        SendPacket(&data);
        return;
    }

    if (_player->getStandState() != UNIT_STAND_STATE_SIT_LOW_CHAIR + go->GetGOInfo()->barberChair.chairheight)
    {
        WorldPacket data(SMSG_BARBER_SHOP_RESULT, 4);
        data << uint32(2);
        SendPacket(&data);
        return;
    }

    uint32 cost = _player->GetBarberShopCost(bs_hair->hair_id, Color, bs_facialHair->hair_id, bs_skinColor);

    // 0 - ok
    // 1, 3 - not enough money
    // 2 - you have to seat on barber chair
    if (!_player->HasEnoughMoney(cost))
    {
        WorldPacket data(SMSG_BARBER_SHOP_RESULT, 4);
        data << uint32(1);                                  // no money
        SendPacket(&data);
        return;
    }
    else
    {
        WorldPacket data(SMSG_BARBER_SHOP_RESULT, 4);
        data << uint32(0);                                  // ok
        SendPacket(&data);
    }

    _player->ModifyMoney(-int32(cost));                     // it isn't free
    _player->UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_GOLD_SPENT_AT_BARBER, cost);

    _player->SetByteValue(PLAYER_BYTES, 2, uint8(bs_hair->hair_id));
    _player->SetByteValue(PLAYER_BYTES, 3, uint8(Color));
    _player->SetByteValue(PLAYER_BYTES_2, 0, uint8(bs_facialHair->hair_id));
    if (bs_skinColor)
        _player->SetByteValue(PLAYER_BYTES, 0, uint8(bs_skinColor->hair_id));

    _player->UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_VISIT_BARBER_SHOP, 1);

    _player->SetStandState(0);                              // stand up
}

// MergedWorlds class system, stage 6 chunk 6.4c (MWDevNotes research 11a 6.3, D128): the socket number names the page: 0 to 5 the Primary slot's,
// 6 to 11 the WoW Secondary's selected page.  The removal is Player::SetGlyphInSocket's (the same function as the glyph cast and GM .mwclass glyph):
// refused on the Secondary's own page (one chat line), allowed on a page that can be changed even from a socket its level does not open; for the
// Primary's page the stock removal (the aura and the auras it triggered, the spell tooltip, the field, SMSG_TALENTS_INFO).  A client that knows
// nothing of a second page only ever sends 0 to 5.  The world session update (CMSG_REMOVE_GLYPH is PROCESS_THREADUNSAFE): the player's own state
void WorldSession::HandleRemoveGlyph(WorldPacket& recvData)
{
    uint32 slot;
    recvData >> slot;

    if (slot >= MW_GLYPH_SOCKET_INDEX_COUNT)
    {
        LOG_DEBUG("network", "Client sent wrong glyph slot number in opcode CMSG_REMOVE_GLYPH {}", slot);
        return;
    }

    std::string reason;
    if (_player->SetGlyphInSocket(slot, 0, nullptr, &reason) != SPELL_CAST_OK && !reason.empty())
        ChatHandler(this).SendSysMessage(reason);
}

// MW-DEV 18.20: MW_CHAR_CHANGE_REFUSED (0x70), the answer to a refused customize, faction change or race change, is in MWCharacterService.h since
// MW-DEV 18.27 1A (the character service answers its MW refusals with the same value); 18.20's refusals below are unchanged

// 18.20: the refusal's INFO line (server.mwclass)
static void LogMWCharChangeRefused(WorldSession const* session, ObjectGuid guid, char const* what)
{
    std::string name;
    sCharacterCache->GetCharacterNameByGuid(guid, name);
    LOG_INFO("server.mwclass", "character change refused: account {} character {} ({}): {}", session->GetAccountId(), guid.GetCounter(), name, what);
}

// MW-DEV T1410: the stock customize and race change know nothing of a character's other worlds, classes and looks, and the character list hasn't offered
// them since the new creation (D605), so only a changed client could still ask.  Refused with the flag left as it is; the Full reset and the new Race
// change have their own message (MWCharacterService.cpp)
bool IsMWStockCharacterChangeOffered()
{
    return sConfigMgr->GetOption<bool>("MW.StockCharacterChange.Enable", false, false);
}

void WorldSession::HandleCharCustomize(WorldPacket& recvData)
{
    std::shared_ptr<CharacterCustomizeInfo> customizeInfo = std::make_shared<CharacterCustomizeInfo>();

    recvData >> customizeInfo->Guid;

    if (!IsLegitCharacterForAccount(customizeInfo->Guid))
    {
        LOG_ERROR("entities.player.cheat", "Account {}, IP: {} tried to customise {}, but it does not belong to their account!",
            GetAccountId(), GetRemoteAddress(), customizeInfo->Guid.ToString());
        recvData.rfinish();
        KickPlayer("WorldSession::HandleCharCustomize Trying to customise character of another account");
        return;
    }

    // pussywizard:
    if (ObjectAccessor::FindConnectedPlayer(customizeInfo->Guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(customizeInfo->Guid.GetCounter()))
    {
        recvData.rfinish();
        WorldPacket data(SMSG_CHAR_CUSTOMIZE, 1);
        data << uint8(CHAR_CREATE_ERROR);
        SendPacket(&data);
        return;
    }

    recvData >> customizeInfo->Name
             >> customizeInfo->Gender
             >> customizeInfo->Skin
             >> customizeInfo->HairColor
             >> customizeInfo->HairStyle
             >> customizeInfo->FacialHair
             >> customizeInfo->Face;

    if (!IsMWStockCharacterChangeOffered())
    {
        LogMWCharChangeRefused(this, customizeInfo->Guid, "stock customize (its flag stays)");
        SendCharCustomize(MW_CHAR_CHANGE_REFUSED, customizeInfo.get());
        return;
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_CUSTOMIZE_INFO);
    stmt->SetData(0, customizeInfo->Guid.GetCounter());

    _queryProcessor.AddCallback(CharacterDatabase.AsyncQuery(stmt)
        .WithPreparedCallback(std::bind(&WorldSession::HandleCharCustomizeCallback, this, customizeInfo, std::placeholders::_1)));
}

void WorldSession::HandleCharCustomizeCallback(std::shared_ptr<CharacterCustomizeInfo> customizeInfo, PreparedQueryResult result)
{
    if (!result)
    {
        SendCharCustomize(CHAR_CREATE_ERROR, customizeInfo.get());
        return;
    }

    // get the players old (at this moment current) race
    CharacterCacheEntry const* playerData = sCharacterCache->GetCharacterCacheByGuid(customizeInfo->Guid);
    if (!playerData)
    {
        SendCharCustomize(CHAR_CREATE_ERROR, customizeInfo.get());
        return;
    }

    Field* fields = result->Fetch();
    std::string oldName = fields[0].Get<std::string>();
    //uint8 plrRace = fields[1].Get<uint8>();
    //uint8 plrClass = fields[2].Get<uint8>();
    uint8 plrGender = fields[3].Get<uint8>();
    uint32 atLoginFlags = fields[4].Get<uint16>();

    if (!(atLoginFlags & AT_LOGIN_CUSTOMIZE))
    {
        SendCharCustomize(CHAR_CREATE_ERROR, customizeInfo.get());
        return;
    }

    // MW-DEV 18.20 (G1): a customize keeps the gender.  Refused with the flag left set, so the appearance alone can still be customized
    if (customizeInfo->Gender != plrGender)
    {
        LogMWCharChangeRefused(this, customizeInfo->Guid, "gender change");
        SendCharCustomize(MW_CHAR_CHANGE_REFUSED, customizeInfo.get());
        return;
    }

    atLoginFlags &= ~AT_LOGIN_CUSTOMIZE;

    // prevent character rename to invalid name
    if (!normalizePlayerName(customizeInfo->Name))
    {
        SendCharCustomize(CHAR_NAME_NO_NAME, customizeInfo.get());
        return;
    }

    ResponseCodes res = static_cast<ResponseCodes>(ObjectMgr::CheckPlayerName(customizeInfo->Name, true));
    if (res != CHAR_NAME_SUCCESS)
    {
        if (res != CHAR_NAME_RESERVED || !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RESERVEDNAME))
        {
            SendCharCustomize(res, customizeInfo.get());
            return;
        }
    }

    // character with this name already exist
    if (ObjectGuid newguid = sCharacterCache->GetCharacterGuidByName(customizeInfo->Name))
    {
        if (newguid != customizeInfo->Guid)
        {
            SendCharCustomize(CHAR_CREATE_NAME_IN_USE, customizeInfo.get());
            return;
        }
    }

    CharacterDatabasePreparedStatement* stmt = nullptr;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

    ObjectGuid::LowType lowGuid = customizeInfo->Guid.GetCounter();

    /// Customize
    Player::Customize(customizeInfo.get(), trans);

    /// Name Change and update atLogin flags
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_NAME_AT_LOGIN);
        stmt->SetData(0, customizeInfo->Name);
        stmt->SetData(1, atLoginFlags);
        stmt->SetData(2, lowGuid);

        trans->Append(stmt);

        if (sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED))
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_DECLINED_NAME);
            stmt->SetData(0, lowGuid);

            trans->Append(stmt);
        }
    }

    CharacterDatabase.CommitTransaction(trans);

    sCharacterCache->UpdateCharacterData(customizeInfo->Guid, customizeInfo->Name, customizeInfo->Gender);

    // MergedWorlds: modules keep looks of their own that depend on the gender
    sScriptMgr->OnPlayerCharCustomize(customizeInfo->Guid, plrGender, customizeInfo->Gender);

    SendCharCustomize(RESPONSE_SUCCESS, customizeInfo.get());

    LOG_INFO("entities.player.character", "Account: {} (IP: {}), Character[{}] ({}) Customized to: {}",
        GetAccountId(), GetRemoteAddress(), oldName, customizeInfo->Guid.ToString(), customizeInfo->Name);
}

void WorldSession::HandleEquipmentSetSave(WorldPacket& recvData)
{
    LOG_DEBUG("network", "CMSG_EQUIPMENT_SET_SAVE");

    uint64 setGuid;
    recvData.readPackGUID(setGuid);

    uint32 index;
    recvData >> index;
    if (index >= MAX_EQUIPMENT_SET_INDEX)                    // client set slots amount
        return;

    std::string name;
    recvData >> name;

    if (name.length() > 16) // Client limitation
    {
        LOG_ERROR("entities.player.cheat", "Character GUID {} tried to create equipment set {} with too long a name!", _player->GetGUID().ToString(), setGuid);
        return;
    }

    std::string iconName;
    recvData >> iconName;

    if (iconName.length() > 100) // DB limitation
    {
        LOG_ERROR("entities.player.cheat", "Character GUID {} tried to create equipment set {} with too long an icon name!", _player->GetGUID().ToString(), setGuid);
        return;
    }

    EquipmentSet eqSet;

    eqSet.Guid      = setGuid;
    eqSet.Name      = name;
    eqSet.IconName  = iconName;
    eqSet.state     = EQUIPMENT_SET_NEW;

    for (uint32 i = 0; i < EQUIPMENT_SLOT_END; ++i)
    {
        ObjectGuid itemGuid;
        recvData >> itemGuid.ReadAsPacked();

        // xinef: if client sends 0, it means empty slot
        if (!itemGuid)
        {
            eqSet.Items[i].Clear();
            continue;
        }

        // equipment manager sends "1" (as raw GUID) for slots set to "ignore" (don't touch slot at equip set)
        if (itemGuid.GetRawValue() == 1)
        {
            // ignored slots saved as bit mask because we have no free special values for Items[i]
            eqSet.IgnoreMask |= 1 << i;
            continue;
        }

        // xinef: some cheating checks
        Item* item = _player->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (!item || item->GetGUID() != itemGuid)
        {
            eqSet.Items[i].Clear();
            continue;
        }

        eqSet.Items[i] = itemGuid;
    }

    _player->SetEquipmentSet(index, eqSet);
}

void WorldSession::HandleEquipmentSetDelete(WorldPacket& recvData)
{
    LOG_DEBUG("network", "CMSG_EQUIPMENT_SET_DELETE");

    uint64 setGuid;
    recvData.readPackGUID(setGuid);

    _player->DeleteEquipmentSet(setGuid);
}

void WorldSession::HandleEquipmentSetUse(WorldPacket& recvData)
{
    LOG_DEBUG("network", "CMSG_EQUIPMENT_SET_USE");

    std::vector<std::unique_ptr<SavedItem>> savedItems;
    uint8 errorId = 0;
    for (uint32 i = 0; i < EQUIPMENT_SLOT_END; ++i)
    {
        ObjectGuid itemGuid;
        recvData >> itemGuid.ReadAsPacked();

        uint8 srcbag, srcslot;
        recvData >> srcbag >> srcslot;

        LOG_DEBUG("entities.player.items", "Item {}: srcbag {}, srcslot {}", itemGuid.ToString(), srcbag, srcslot);

        // check if item slot is set to "ignored" (raw value == 1), must not be unequipped then
        if (itemGuid.GetRawValue() == 1)
            continue;

        // Only equip weapons in combat
        if (_player->IsInCombat() && i != EQUIPMENT_SLOT_MAINHAND && i != EQUIPMENT_SLOT_OFFHAND && i != EQUIPMENT_SLOT_RANGED)
            continue;

        Item* item = nullptr;
        if (itemGuid)
            item = _player->GetItemByGuid(itemGuid);

        uint16 dstpos = i | (INVENTORY_SLOT_BAG_0 << 8);

        InventoryResult msg;
        Item* uItem = _player->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (uItem)
        {
            if (uItem->IsEquipped())
            {
                msg = _player->CanUnequipItem(dstpos, true);
                if (msg != EQUIP_ERR_OK)
                {
                    _player->SendEquipError(msg, uItem, nullptr);
                    continue;
                }
            }

            if (!item)
            {
                ItemPosCountVec sDest;
                msg = _player->CanStoreItem(NULL_BAG, NULL_SLOT, sDest, uItem, false);
                if (msg == EQUIP_ERR_OK)
                {
                    savedItems.emplace_back(std::make_unique<SavedItem>(uItem, dstpos));
                    _player->RemoveItem(INVENTORY_SLOT_BAG_0, i, true);
                    _player->StoreItem(sDest, uItem, true);
                }
                else
                {
                    errorId = 4;
                    for (uint8_t j = 0; j < savedItems.size(); ++j)
                    {
                        _player->SwapItem(savedItems[j].get()->item->GetPos(), savedItems[j].get()->dstpos);
                    }
                    break;
                }

                continue;
            }
        }

        if (item)
        {
            if (item->GetPos() == dstpos)
                continue;

            if (!item->IsEquipped())
            {
                uint16 _candidatePos;
                msg = _player->CanEquipItem(NULL_SLOT, _candidatePos, item, true);
                if (msg != EQUIP_ERR_OK)
                {
                    _player->SendEquipError(msg, item, nullptr);
                    continue;
                }
            }

            _player->SwapItem(item->GetPos(), dstpos);
        }
    }

    WorldPacket data(SMSG_EQUIPMENT_SET_USE_RESULT, 1);
    data << uint8(errorId);                                       // 4 - equipment swap failed - inventory is full
    SendPacket(&data);
}

void WorldSession::HandleCharFactionOrRaceChange(WorldPacket& recvData)
{
    std::shared_ptr<CharacterFactionChangeInfo> factionChangeInfo = std::make_shared<CharacterFactionChangeInfo>();

    recvData >> factionChangeInfo->Guid;

    if (!IsLegitCharacterForAccount(factionChangeInfo->Guid))
    {
        LOG_ERROR("entities.player.cheat", "Account {}, IP: {} tried to factionchange character {}, but it does not belong to their account!",
            GetAccountId(), GetRemoteAddress(), factionChangeInfo->Guid.ToString());
        recvData.rfinish();
        KickPlayer("WorldSession::HandleCharFactionOrRaceChange Trying to change faction of character of another account");
        return;
    }

    recvData >> factionChangeInfo->Name
             >> factionChangeInfo->Gender
             >> factionChangeInfo->Skin
             >> factionChangeInfo->HairColor
             >> factionChangeInfo->HairStyle
             >> factionChangeInfo->FacialHair
             >> factionChangeInfo->Face
             >> factionChangeInfo->Race;
    ReadModDataFromPacket(recvData, factionChangeInfo->ModData);

    // pussywizard:
    if (ObjectAccessor::FindConnectedPlayer(factionChangeInfo->Guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(factionChangeInfo->Guid.GetCounter()))
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    factionChangeInfo->FactionChange = (recvData.GetOpcode() == CMSG_CHAR_FACTION_CHANGE);

    // MW-DEV 18.20 (G2, G2b: Lane Core's M1): no faction change.  The character is offline (above); its faction change flag, which can never be used
    // now, is cleared
    if (factionChangeInfo->FactionChange)
    {
        CharacterDatabasePreparedStatement* remFlag = CharacterDatabase.GetPreparedStatement(CHAR_UPD_REM_AT_LOGIN_FLAG);
        remFlag->SetData(0, uint16(AT_LOGIN_CHANGE_FACTION));
        remFlag->SetData(1, factionChangeInfo->Guid.GetCounter());
        CharacterDatabase.Execute(remFlag);
        LogMWCharChangeRefused(this, factionChangeInfo->Guid, "faction change (its flag cleared)");
        SendCharFactionChange(MW_CHAR_CHANGE_REFUSED, factionChangeInfo.get());
        return;
    }

    if (!IsMWStockCharacterChangeOffered())
    {
        LogMWCharChangeRefused(this, factionChangeInfo->Guid, "stock race change (its flag stays)");
        SendCharFactionChange(MW_CHAR_CHANGE_REFUSED, factionChangeInfo.get());
        return;
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_RACE_OR_FACTION_CHANGE_INFOS);
    stmt->SetData(0, factionChangeInfo->Guid.GetCounter());

    _queryProcessor.AddCallback(CharacterDatabase.AsyncQuery(stmt)
        .WithPreparedCallback(std::bind(&WorldSession::HandleCharFactionOrRaceChangeCallback, this, factionChangeInfo, std::placeholders::_1)));
}

void WorldSession::HandleCharFactionOrRaceChangeCallback(std::shared_ptr<CharacterFactionChangeInfo> factionChangeInfo, PreparedQueryResult result)
{
    if (!result)
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    ObjectGuid::LowType lowGuid = factionChangeInfo->Guid.GetCounter();

    // get the players old (at this moment current) race
    CharacterCacheEntry const* playerData = sCharacterCache->GetCharacterCacheByGuid(factionChangeInfo->Guid);
    if (!playerData)
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    uint8 oldRace = playerData->Race;
    uint8 playerClass = playerData->Class;
    uint8 level = playerData->Level;

    if (!sObjectMgr->GetPlayerInfo(factionChangeInfo->Race, playerClass))
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    Field* fields = result->Fetch();
    uint32 atLoginFlags = fields[0].Get<uint16>();
    std::string knownTitlesStr = fields[1].Get<std::string>();
    uint32 money = fields[2].Get<uint32>();

    uint32 usedLoginFlag = (factionChangeInfo->FactionChange ? AT_LOGIN_CHANGE_FACTION : AT_LOGIN_CHANGE_RACE);
    if (!(atLoginFlags & usedLoginFlag))
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    // MW-DEV 18.20 (G3): a race change keeps the faction and the gender (the flag stays, for a race change that does)
    if (Player::TeamIdForRace(factionChangeInfo->Race) != Player::TeamIdForRace(oldRace) || factionChangeInfo->Gender != playerData->Sex)
    {
        LogMWCharChangeRefused(this, factionChangeInfo->Guid, factionChangeInfo->Gender != playerData->Sex ? "gender change at a race change" :
            "race change across factions");
        SendCharFactionChange(MW_CHAR_CHANGE_REFUSED, factionChangeInfo.get());
        return;
    }

    // xinef: add some safety checks
    if (factionChangeInfo->FactionChange)
    {
        // if player is in a guild
        if (playerData->GuildId && !sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GUILD))
        {
            SendCharFactionChange(CHAR_CREATE_CHARACTER_IN_GUILD, factionChangeInfo.get());
            return;
        }

        // is arena team captain
        if (sArenaTeamMgr->GetArenaTeamByCaptain(factionChangeInfo->Guid))
        {
            SendCharFactionChange(CHAR_CREATE_CHARACTER_ARENA_LEADER, factionChangeInfo.get());
            return;
        }

        // check mailbox
        if (playerData->MailCount)
        {
            SendCharFactionChange(CHAR_CREATE_CHARACTER_DELETE_MAIL, factionChangeInfo.get());
            return;
        }

        // check auctions, current packet is processed single-threaded way, so not a problem
        bool has_auctions = false;

        for (uint8 i = 0; i < 2; ++i) // check both neutral and faction-specific AH
        {
            AuctionHouseObject* auctionHouse = sAuctionMgr->GetAuctionsMap(i == 0 ? 0 : (((1 << (playerData->Race - 1)) & sRaceMgr->GetAllianceRaceMask()) ? 12 : 29));

            for (auto const& [auID, Aentry] : auctionHouse->GetAuctions())
            {
                if (Aentry && (Aentry->owner == factionChangeInfo->Guid || Aentry->bidder == factionChangeInfo->Guid))
                {
                    has_auctions = true;
                    break;
                }
            }

            if (has_auctions)
                break;
        }

        if (has_auctions)
        {
            SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
            return;
        }
    }

    TeamId newTeam = Player::TeamIdForRace(factionChangeInfo->Race);
    if (factionChangeInfo->FactionChange == (Player::TeamIdForRace(oldRace) == newTeam))
    {
        SendCharFactionChange(factionChangeInfo->FactionChange ? CHAR_CREATE_CHARACTER_SWAP_FACTION : CHAR_CREATE_CHARACTER_RACE_ONLY, factionChangeInfo.get());
        return;
    }

    uint32 maxMoney = sWorld->getIntConfig(CONFIG_CHANGE_FACTION_MAX_MONEY);
    if (maxMoney && money > maxMoney)
    {
        SendCharFactionChange(CHAR_CREATE_CHARACTER_GOLD_LIMIT, factionChangeInfo.get());
        return;
    }

    // pussywizard: check titles here to prevent return while building queries
    const uint32 ktcount = KNOWN_TITLES_SIZE * 2;
    std::vector<std::string_view> tokens = Acore::Tokenize(knownTitlesStr, ' ', false);

    if (factionChangeInfo->FactionChange && tokens.size() != ktcount)
    {
        SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
        return;
    }

    if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RACEMASK))
    {
        uint32 raceMaskDisabled = sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK);
        if ((1 << (factionChangeInfo->Race - 1)) & raceMaskDisabled)
        {
            SendCharFactionChange(CHAR_CREATE_ERROR, factionChangeInfo.get());
            return;
        }
    }

    // prevent character rename to invalid name
    if (!normalizePlayerName(factionChangeInfo->Name))
    {
        SendCharFactionChange(CHAR_NAME_NO_NAME, factionChangeInfo.get());
        return;
    }

    ResponseCodes res = static_cast<ResponseCodes>(ObjectMgr::CheckPlayerName(factionChangeInfo->Name, true));
    if (res != CHAR_NAME_SUCCESS)
    {
        if (res != CHAR_NAME_RESERVED || !HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RESERVEDNAME))
        {
            SendCharFactionChange(res, factionChangeInfo.get());
            return;
        }
    }

    // character with this name already exist
    if (ObjectGuid newguid = sCharacterCache->GetCharacterGuidByName(factionChangeInfo->Name))
    {
        if (newguid != factionChangeInfo->Guid)
        {
            SendCharFactionChange(CHAR_CREATE_NAME_IN_USE, factionChangeInfo.get());
            return;
        }
    }

    CharacterDatabasePreparedStatement* stmt = nullptr;
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

    // resurrect the character in case he's dead
    Player::OfflineResurrect(factionChangeInfo->Guid, trans);

    // Name Change and update atLogin flags
    {
        CharacterDatabase.EscapeString(factionChangeInfo->Name);

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_NAME_AT_LOGIN);
        stmt->SetData(0, factionChangeInfo->Name);
        stmt->SetData(1, uint16((atLoginFlags | AT_LOGIN_RESURRECT) & ~usedLoginFlag));
        stmt->SetData(2, lowGuid);
        trans->Append(stmt);

        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_DECLINED_NAME);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    }

    // Customize
    Player::Customize(factionChangeInfo.get(), trans);

    // Race Change
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_RACE);
        stmt->SetData(0, factionChangeInfo->Race);
        stmt->SetData(1, lowGuid);
        trans->Append(stmt);
    }

    LOG_INFO("entities.player.character", "Account: {} (IP: {}), Character [{}] (guid: {}) Changed Race/Faction to: {}",
        GetAccountId(), GetRemoteAddress(), playerData->Name, lowGuid, factionChangeInfo->Name);

    // xinef: update global data
    sCharacterCache->UpdateCharacterData(factionChangeInfo->Guid, factionChangeInfo->Name, factionChangeInfo->Gender, factionChangeInfo->Race);

    // MW-DEV 18.27 1B: the conversion, moved to _AppendRaceFactionChange (the character service runs it too)
    _AppendRaceFactionChange(*factionChangeInfo, *playerData, oldRace, playerClass, level, knownTitlesStr, trans);

    CharacterDatabase.CommitTransaction(trans);

    LOG_DEBUG("entities.player", "{} (IP: {}) changed race from {} to {}", GetPlayerInfo(), GetRemoteAddress(), oldRace, factionChangeInfo->Race);

    sScriptMgr->OnPlayerCharFactionOrRaceChange(factionChangeInfo->Guid, factionChangeInfo->FactionChange, factionChangeInfo->ModData);

    SendCharFactionChange(RESPONSE_SUCCESS, factionChangeInfo.get());
}

// MW-DEV T1387: a faction change's conversions, one statement a table.  The stock way sends one or two statements a pair whatever the character has, about
// 7,500 in all: seconds in one transaction, more with every item it owns, longer than the client's character service waits for its answer
namespace
{
    struct MWConversionPairs
    {
        std::vector<std::pair<uint32, uint32>> Pairs;   // old id, new id, in the order the stock way took them
        std::unordered_set<uint32> OldIds;
        std::unordered_set<uint32> NewIds;
        std::string Cases;
        std::string OldList;
        std::string NewList;

        void Add(uint32 oldId, uint32 newId)
        {
            Pairs.emplace_back(oldId, newId);
            OldIds.insert(oldId);
            NewIds.insert(newId);
            Cases += Acore::StringFormat(" WHEN {} THEN {}", oldId, newId);
            OldList += Acore::StringFormat("{}{}", OldList.empty() ? "" : ",", oldId);
            NewList += Acore::StringFormat("{}{}", NewList.empty() ? "" : ",", newId);
        }

        // No pair's new id is another's (or its own) old one: a row is converted at most once, pair by pair or in one statement
        bool IsChainFree() const
        {
            return std::none_of(NewIds.begin(), NewIds.end(), [this](uint32 id) { return OldIds.contains(id); });
        }

        // And no id comes twice on a side: no two rows of a character become the same one, which a table with the id in its key would refuse
        bool IsOneToOne() const
        {
            return OldIds.size() == Pairs.size() && NewIds.size() == Pairs.size() && IsChainFree();
        }
    };

    // A table with the id in its key (guid, id): the new ids go first, as the character may have both.
    // "+ 0" keeps the ids out of the choice of the way: for a long list MySQL may read the whole table and hold every row it read locked, other characters' too, until the commit
    void AppendIdConversion(CharacterDatabaseTransaction trans, std::string_view table, std::string_view column, MWConversionPairs const& pairs, ObjectGuid::LowType guid)
    {
        if (pairs.Pairs.empty())
            return;

        if (pairs.IsOneToOne())
        {
            trans->Append(Acore::StringFormat("DELETE FROM {} WHERE guid = {} AND {} + 0 IN ({})", table, guid, column, pairs.NewList));
            trans->Append(Acore::StringFormat("UPDATE {0} SET {1} = CASE {1}{2} ELSE {1} END WHERE guid = {3} AND {1} + 0 IN ({4})", table, column, pairs.Cases, guid, pairs.OldList));
            return;
        }

        for (auto const& [oldId, newId] : pairs.Pairs)
        {
            trans->Append(Acore::StringFormat("DELETE FROM {} WHERE guid = {} AND {} = {}", table, guid, column, newId));
            trans->Append(Acore::StringFormat("UPDATE {0} SET {1} = {2} WHERE guid = {3} AND {1} = {4}", table, column, newId, guid, oldId));
        }
    }

    // The items (ii) that `tables` and `where` name.  Several old items may become the same new one
    void AppendItemConversion(CharacterDatabaseTransaction trans, std::string_view tables, std::string_view where, MWConversionPairs const& pairs)
    {
        if (pairs.Pairs.empty())
            return;

        if (pairs.IsChainFree())
        {
            trans->Append(Acore::StringFormat("UPDATE item_instance ii, {} SET ii.itemEntry = CASE ii.itemEntry{} ELSE ii.itemEntry END WHERE {} AND ii.itemEntry IN ({})",
                tables, pairs.Cases, where, pairs.OldList));
            return;
        }

        for (auto const& [oldId, newId] : pairs.Pairs)
            trans->Append(Acore::StringFormat("UPDATE item_instance ii, {} SET ii.itemEntry = {} WHERE {} AND ii.itemEntry = {}", tables, newId, where, oldId));
    }
}

// MW-DEV 18.27 1B (PLAN-1827-1 sections 1.5 and 2; BUILD-PLAN-1B): the stock race and faction conversion, moved here from
// HandleCharFactionOrRaceChangeCallback so the character service (MWCharacterService.cpp) runs the same writes in its own transaction.  It is
// everything after the race statement and the cache update up to and including the achievement recheck flag: languages, then for a faction change
// the taxi, the guild and arena teams (immediate, not transactional, as stock), the homebind and position, achievements, items, quests, spells,
// reputations and titles.  The stock callback calls it with the default options, so its writes are unchanged; the commit, the stock hook
// OnPlayerCharFactionOrRaceChange and the answer stay in the callback (the service fires no stock hook: its modules get OnMWCharacterService).
// playerData is the character's cache entry before the change (its guild); oldRace, playerClass and level as stored; knownTitlesStr as read
void WorldSession::_AppendRaceFactionChange(CharacterFactionChangeInfo const& info, CharacterCacheEntry const& playerData, uint8 oldRace, uint8 playerClass,
    uint8 level, std::string const& knownTitlesStr, CharacterDatabaseTransaction trans, MWRaceChangeOptions const& mw)
{
    ObjectGuid::LowType lowGuid = info.Guid.GetCounter();
    TeamId newTeam = Player::TeamIdForRace(info.Race);
    std::vector<std::string_view> tokens = Acore::Tokenize(knownTitlesStr, ' ', false);
    CharacterDatabasePreparedStatement* stmt = nullptr;
    Field* fields = nullptr;    // the reputation conversion reads into it, as the callback's own did

    if (oldRace != info.Race)
    {
        // Switch Languages
        // delete all languages first
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SKILL_LANGUAGES);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);

        // Now add them back
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_SKILL_LANGUAGE);
        stmt->SetData(0, lowGuid);

        // Faction specific languages
        if (newTeam == TEAM_HORDE)
            stmt->SetData(1, 109);
        else
            stmt->SetData(1, 98);

        trans->Append(stmt);

        // Race specific languages
        if (info.Race != RACE_ORC && info.Race != RACE_HUMAN)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CHAR_SKILL_LANGUAGE);
            stmt->SetData(0, lowGuid);

            switch (info.Race)
            {
            case RACE_DWARF:
                stmt->SetData(1, 111);
                break;
            case RACE_DRAENEI:
                stmt->SetData(1, 759);
                break;
            case RACE_GNOME:
                stmt->SetData(1, 313);
                break;
            case RACE_NIGHTELF:
                stmt->SetData(1, 113);
                break;
            case RACE_UNDEAD_PLAYER:
                stmt->SetData(1, 673);
                break;
            case RACE_TAUREN:
                stmt->SetData(1, 115);
                break;
            case RACE_TROLL:
                stmt->SetData(1, 315);
                break;
            case RACE_BLOODELF:
                stmt->SetData(1, 137);
                break;
            }

            trans->Append(stmt);
        }

        if (info.FactionChange)
        {
            {
                // Delete all Flypaths
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_TAXI_PATH);
                stmt->SetData(0, lowGuid);
                trans->Append(stmt);

                // Update Taxi path
                TaxiMask newTaxiMask;
                newTaxiMask.fill(0);

                TaxiMask const& factionMask = newTeam == TEAM_HORDE ? sHordeTaxiNodesMask : sAllianceTaxiNodesMask;
                for (auto const& itr : sTaxiPathSetBySource)
                {
                    auto FillTaxiMask = [&](uint8 field, uint32 mask)
                    {
                        if (playerClass == CLASS_DEATH_KNIGHT)
                        {
                            newTaxiMask[field] |= uint32(mask | (sDeathKnightTaxiNodesMask[field] & mask));
                        }
                        else
                        {
                            newTaxiMask[field] |= mask;
                        }
                    };

                    uint32 nodeId = itr.first;
                    uint8 field = (uint8)((nodeId - 1) / 32);
                    uint32 submask = 1 << ((nodeId - 1) % 32);

                    if ((factionMask[field] & submask) == 0)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    TaxiPathSetForSource const& taxiPaths = itr.second;
                    if (taxiPaths.empty())
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    TaxiPathEntry const* taxiPath = taxiPaths.begin()->second;
                    if (!taxiPath)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    TaxiPathNodeList const& taxiNodePaths = sTaxiPathNodesByPath[taxiPath->ID];
                    if (taxiNodePaths.empty())
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    TaxiPathNodeEntry const* pathNode = taxiNodePaths.front();
                    if (!pathNode)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    AreaTableEntry const* zone = sAreaTableStore.LookupEntry(sMapMgr->GetZoneId(PHASEMASK_NORMAL, pathNode->mapid, pathNode->x, pathNode->y, pathNode->z));
                    if (!zone)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    LFGDungeonEntry const* lfgDungeon = GetZoneLFGDungeonEntry(zone->area_name[GetSessionDbLocaleIndex()], GetSessionDbLocaleIndex());
                    if (!lfgDungeon)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    // Get level from LFGDungeonEntry because the one from AreaTableEntry is not valid
                    // If area level is too big, do not add new taxi
                    if (lfgDungeon->MinLevel > level)
                    {
                        FillTaxiMask(field, 0);
                        continue;
                    }

                    FillTaxiMask(field, submask);
                }

                std::ostringstream taximaskstream;
                for (uint8 i = 0; i < TaxiMaskSize; ++i)
                    taximaskstream << uint32(newTaxiMask[i]) << ' ';

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_TAXIMASK);
                stmt->SetData(0, taximaskstream.str());
                stmt->SetData(1, lowGuid);
                trans->Append(stmt);
            }

            // Reset guild.  MW-DEV 18.27 1B: unreachable on the character service path, which refuses a faction change in a guild first (the stock check)
            if (!sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GUILD))
            {
                if (uint32 guildId = playerData.GuildId)
                    if (Guild* guild = sGuildMgr->GetGuildById(guildId))
                        guild->DeleteMember(info.Guid, false, false, true);
            }

            if (!HasPermission(rbac::RBAC_PERM_TWO_SIDE_ADD_FRIEND))
            {
                // Delete Friend List
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SOCIAL_BY_GUID);
                stmt->SetData(0, lowGuid);
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_SOCIAL_BY_FRIEND);
                stmt->SetData(0, lowGuid);
                trans->Append(stmt);
            }

            // Leave Arena Teams
            // MW-DEV T1312: with arena teams across the factions the character service leaves the character in its teams, a captain included
            if (!mw.keepArenaTeams)
                Player::LeaveAllArenaTeams(info.Guid);

            // Reset homebind and position
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_PLAYER_HOMEBIND);
            stmt->SetData(0, lowGuid);
            trans->Append(stmt);

            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_PLAYER_HOMEBIND);
            stmt->SetData(0, lowGuid);

            WorldLocation loc;
            uint16 zoneId = 0;

            if (newTeam == TEAM_ALLIANCE)
            {
                loc.WorldRelocate(MAP_EASTERN_KINGDOMS, -8867.68f, 673.373f, 97.9034f, 0.0f);
                zoneId = AREA_STORMWIND_CITY;
            }
            else
            {
                loc.WorldRelocate(MAP_KALIMDOR, 1633.33f, -4439.11f, 15.7588f, 0.0f);
                zoneId = AREA_ORGRIMMAR;
            }

            stmt->SetData(1, loc.GetMapId());
            stmt->SetData(2, zoneId);
            stmt->SetData(3, loc.GetPositionX());
            stmt->SetData(4, loc.GetPositionY());
            stmt->SetData(5, loc.GetPositionZ());
            trans->Append(stmt);

            // MW-DEV 18.27 1B (PLAN-1827-1 Q5): the character service moves the saved position only when it is in Azeroth; a character saved in another
            // world stays there, and its Azeroth position (world 0's mw_character_world_position row, sub 0) becomes the capital, so its next return to
            // Azeroth lands there.  The stock path writes neither option (defaults: move, no row)
            if (mw.moveSavedPosition)
                Player::SavePositionInDB(loc, zoneId, info.Guid, trans);
            if (mw.resetAzerothPosition)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_WORLD_POSITION_AZEROTH_CAPITAL);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, uint16(loc.GetMapId()));
                stmt->SetData(2, loc.GetPositionX());
                stmt->SetData(3, loc.GetPositionY());
                stmt->SetData(4, loc.GetPositionZ());
                stmt->SetData(5, loc.GetOrientation());
                stmt->SetData(6, zoneId);
                trans->Append(stmt);
            }

            // Achievement conversion
            MWConversionPairs achievementPairs;
            for (auto const& [achiev_alliance, achiev_horde] : sObjectMgr->FactionChangeAchievements)
                achievementPairs.Add(newTeam == TEAM_ALLIANCE ? achiev_horde : achiev_alliance, newTeam == TEAM_ALLIANCE ? achiev_alliance : achiev_horde);
            AppendIdConversion(trans, "character_achievement", "achievement", achievementPairs, lowGuid);

            // Item conversion
            MWConversionPairs itemPairs;
            for (auto const& [item_alliance, item_horde] : sObjectMgr->FactionChangeItems)
            {
                uint32 new_entry = (newTeam == TEAM_ALLIANCE ? item_alliance : item_horde);
                uint32 old_entry = (newTeam == TEAM_ALLIANCE ? item_horde : item_alliance);

                if (old_entry == 45978 /*Solid Gold Coin*/ || old_entry == 2589 /*Linen Cloth*/ || old_entry == 5976 /*Guild Tabard*/)
                    continue;

                // MW-DEV T1312: the same three as the NEW entry are no counterpart: player_factionchange_items has them only as the other half of quest items
                // and tabards that have none.  The character service leaves such an item as it is
                if (mw.keepWithoutCounterpart && (new_entry == 45978 || new_entry == 2589 || new_entry == 5976))
                    continue;

                itemPairs.Add(old_entry, new_entry);
            }

            AppendItemConversion(trans, "character_inventory ci", Acore::StringFormat("ci.guid = {} AND ci.item = ii.guid", lowGuid), itemPairs);

            // MergedWorlds stage 9 chunk 9.1: and the items of the classes' carried inventories
            AppendItemConversion(trans, "mw_character_inventory mci", Acore::StringFormat("mci.guid = {} AND mci.item = ii.guid", lowGuid), itemPairs);

            // MW-DEV 18.27 1B, T1312: and the items in the character's mails.  Only the character service asks for it (stock refuses a character with mail)
            if (mw.convertMail)
                AppendItemConversion(trans, "mail_items mi, mail m", Acore::StringFormat("mi.receiver = {} AND mi.item_guid = ii.guid AND m.id = mi.mail_id AND m.cod = 0", lowGuid),
                    itemPairs);

            // MW-DEV T1312: and all else the character owns: the classes' put-away worn sets, and the worn items of old profiles, brought over or not (a module's
            // table).  By owner, so no table is named here.  Not what lies in a mail (an unpaid cash on delivery's item is the receiver's in item_instance
            // already) and not the account bank's, which the account's characters of both factions share.  One statement over all pairs: one for each would read
            // all the character's items more than a thousand times
            if (mw.convertOwned && !itemPairs.Pairs.empty())
                trans->Append(Acore::StringFormat("UPDATE item_instance ii SET ii.itemEntry = CASE ii.itemEntry{} ELSE ii.itemEntry END WHERE ii.owner_guid = {} AND ii.itemEntry IN ({}) "
                    "AND NOT EXISTS (SELECT 1 FROM mail_items mi WHERE mi.item_guid = ii.guid) AND NOT EXISTS (SELECT 1 FROM account_bank_item abi WHERE abi.item = ii.guid)",
                    itemPairs.Cases, lowGuid, itemPairs.OldList));

            // Delete all current quests
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_QUESTSTATUS);
            stmt->SetData(0, lowGuid);
            trans->Append(stmt);

            // Quest conversion
            MWConversionPairs questPairs;
            for (auto const& [quest_alliance, quest_horde] : sObjectMgr->FactionChangeQuests)
                questPairs.Add(newTeam == TEAM_ALLIANCE ? quest_horde : quest_alliance, newTeam == TEAM_ALLIANCE ? quest_alliance : quest_horde);
            AppendIdConversion(trans, "character_queststatus_rewarded", "quest", questPairs, lowGuid);

            // Mark all rewarded quests as "active" (will count for completed quests achievements)
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_QUESTSTATUS_REWARDED_ACTIVE);
            stmt->SetData(0, lowGuid);
            trans->Append(stmt);

            // Disable all old-faction specific quests
            std::string otherSideQuests;
            for (auto const& [questID, quest] : sObjectMgr->GetQuestTemplates())
            {
                uint32 newRaceMask = (newTeam == TEAM_ALLIANCE) ? sRaceMgr->GetAllianceRaceMask() : sRaceMgr->GetHordeRaceMask();

                if (quest->GetAllowableRaces() && !(quest->GetAllowableRaces() & newRaceMask))
                    otherSideQuests += Acore::StringFormat("{}{}", otherSideQuests.empty() ? "" : ",", quest->GetQuestId());
            }

            if (!otherSideQuests.empty())
                trans->Append(Acore::StringFormat("UPDATE character_queststatus_rewarded SET active = 0 WHERE guid = {} AND quest + 0 IN ({})", lowGuid, otherSideQuests));

            // Spell conversion
            MWConversionPairs spellPairs;
            for (auto const& [spell_alliance, spell_horde] : sObjectMgr->FactionChangeSpells)
                spellPairs.Add(newTeam == TEAM_ALLIANCE ? spell_horde : spell_alliance, newTeam == TEAM_ALLIANCE ? spell_alliance : spell_horde);
            AppendIdConversion(trans, "character_spell", "spell", spellPairs, lowGuid);

            // Reputation conversion
            for (auto const& [reputation_alliance, reputation_horde] : sObjectMgr->FactionChangeReputation)
            {
                uint32 newReputation = (newTeam == TEAM_ALLIANCE) ? reputation_alliance : reputation_horde;
                uint32 oldReputation = (newTeam == TEAM_ALLIANCE) ? reputation_horde : reputation_alliance;

                // select old standing set in db
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_REP_BY_FACTION);
                stmt->SetData(0, oldReputation);
                stmt->SetData(1, lowGuid);

                PreparedQueryResult result = CharacterDatabase.Query(stmt);
                if (!result)
                    continue;

                fields = result->Fetch();
                int32 oldDBRep = fields[0].Get<int32>();
                FactionEntry const* factionEntry = sFactionStore.LookupEntry(oldReputation);

                // old base reputation
                int32 oldBaseRep = sObjectMgr->GetBaseReputationOf(factionEntry, oldRace, playerClass);

                // new base reputation
                int32 newBaseRep = sObjectMgr->GetBaseReputationOf(sFactionStore.LookupEntry(newReputation), info.Race, playerClass);

                // final reputation shouldnt change
                int32 FinalRep = oldDBRep + oldBaseRep;
                int32 newDBRep = FinalRep - newBaseRep;

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CHAR_REP_BY_FACTION);
                stmt->SetData(0, newReputation);
                stmt->SetData(1, lowGuid);
                trans->Append(stmt);

                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_REP_FACTION_CHANGE);
                stmt->SetData(0, uint16(newReputation));
                stmt->SetData(1, newDBRep);
                stmt->SetData(2, uint16(oldReputation));
                stmt->SetData(3, lowGuid);
                trans->Append(stmt);
            }

            // Title conversion
            if (!knownTitlesStr.empty())
            {
                std::array<uint32, KNOWN_TITLES_SIZE * 2> knownTitles;

                for (uint32 index = 0; index < knownTitles.size(); ++index)
                {
                    Optional<uint32> thisMask;
                    if (index < tokens.size())
                        thisMask = Acore::StringTo<uint32>(tokens[index]);

                    if (thisMask)
                        knownTitles[index] = *thisMask;
                    else
                    {
                        LOG_WARN("entities.player", "{} has invalid title data '{}' at index {} - skipped, this may result in titles being lost",
                            GetPlayerInfo(), (index < tokens.size()) ? std::string(tokens[index]) : "<none>", index);

                        knownTitles[index] = 0;
                    }
                }

                for (auto const& [title_alliance, title_horde] : sObjectMgr->FactionChangeTitles)
                {
                    CharTitlesEntry const* atitleInfo = sCharTitlesStore.LookupEntry(title_alliance);
                    CharTitlesEntry const* htitleInfo = sCharTitlesStore.LookupEntry(title_horde);

                    // new team
                    if (newTeam == TEAM_ALLIANCE)
                    {
                        uint32 bitIndex = htitleInfo->bit_index;
                        uint32 index = bitIndex / 32;
                        uint32 old_flag = 1 << (bitIndex % 32);
                        uint32 new_flag = 1 << (atitleInfo->bit_index % 32);

                        if (knownTitles[index] & old_flag)
                        {
                            knownTitles[index] &= ~old_flag;
                            // use index of the new title
                            knownTitles[atitleInfo->bit_index / 32] |= new_flag;
                        }
                    }
                    else
                    {
                        uint32 bitIndex = atitleInfo->bit_index;
                        uint32 index = bitIndex / 32;
                        uint32 old_flag = 1 << (bitIndex % 32);
                        uint32 new_flag = 1 << (htitleInfo->bit_index % 32);

                        if (knownTitles[index] & old_flag)
                        {
                            knownTitles[index] &= ~old_flag;
                            // use index of the new title
                            knownTitles[htitleInfo->bit_index / 32] |= new_flag;
                        }
                    }

                    std::ostringstream ss;
                    for (uint32 mask : knownTitles)
                        ss << mask << ' ';

                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_TITLES_FACTION_CHANGE);
                    stmt->SetData(0, ss.str().c_str());
                    stmt->SetData(1, lowGuid);
                    trans->Append(stmt);

                    // unset any currently chosen title
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_RES_CHAR_TITLES_FACTION_CHANGE);
                    stmt->SetData(0, lowGuid);
                    trans->Append(stmt);
                }
            }
        }
    }

    // Re-check all achievement criterias
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
    stmt->SetData(0, uint16(AT_LOGIN_CHECK_ACHIEVS));
    stmt->SetData(1, lowGuid);
    trans->Append(stmt);
}

// MW-DEV T1316: SMSG_MW_CREATE_NOTICE (0x574), server to client, little endian: uint8 version (1), uint8 kind, then
//   kind 1 (closed classes): uint8 world (MWWorld), uint8 count, count x { uint16 classId, cstring reason (at most 127 bytes) }.  The classes of that world
//     the account may not take at a creation or a Full reset yet; it replaces the world's last list, and count 0 says none is closed.  After every
//     character list, when the module's query is back
//   kind 2 (refused): cstring text (at most 255 bytes), right before the SMSG_CHAR_CREATE of a creation a module refused with words for the player
// A client that does not know the message drops it
void WorldSession::SendMWClosedClasses(uint8 world, std::vector<std::pair<uint16, std::string>> const& closedClasses)
{
    // The query came back after the character went in: nothing to choose there, and the next list says it again
    if (GetPlayer() || PlayerLoading())
        return;
    if (closedClasses.size() > 0xFF)
    {
        LOG_ERROR("server.mwcreate", "WorldSession::SendMWClosedClasses: {} closed classes of world {} (255 at most); not sent", closedClasses.size(), uint32(world));
        return;
    }
    WorldPacket data(SMSG_MW_CREATE_NOTICE, 4 + closedClasses.size() * 64);
    data << uint8(MW_CREATE_NOTICE_VERSION) << uint8(MW_CREATE_NOTICE_CLOSED_CLASSES) << uint8(world) << uint8(closedClasses.size());
    for (auto const& [classId, reason] : closedClasses)
    {
        data << uint16(classId) << reason.substr(0, MW_CREATE_NOTICE_REASON_MAX_BYTES);
    }
    LOG_DEBUG("server.mwcreate", "WorldSession::SendMWClosedClasses: account {}: {} classes of world {} closed", GetAccountId(), closedClasses.size(), uint32(world));
    SendPacket(&data);
}

void WorldSession::SendCharCreate(ResponseCodes result)
{
    WorldPacket data(SMSG_CHAR_CREATE, 1);
    data << uint8(result);
    SendPacket(&data);
}

void WorldSession::SendCharDelete(ResponseCodes result)
{
    WorldPacket data(SMSG_CHAR_DELETE, 1);
    data << uint8(result);
    SendPacket(&data);
}

void WorldSession::SendCharLoginFailed(LoginFailureReason reason)
{
    WorldPacket data(SMSG_CHARACTER_LOGIN_FAILED, 1);
    data << uint8(reason);
    SendPacket(&data);
};

void WorldSession::SendCharRename(ResponseCodes result, CharacterRenameInfo const* renameInfo)
{
    WorldPacket data(SMSG_CHAR_RENAME, 1 + 8 + renameInfo->Name.size() + 1);
    data << uint8(result);
    if (result == RESPONSE_SUCCESS)
    {
        data << renameInfo->Guid;
        data << renameInfo->Name;
    }
    SendPacket(&data);
}

void WorldSession::SendCharFactionChange(ResponseCodes result, CharacterFactionChangeInfo const* factionChangeInfo)
{
    WorldPacket data(SMSG_CHAR_FACTION_CHANGE, 1 + 8 + factionChangeInfo->Name.size() + 1 + 7);
    data << uint8(result);
    if (result == RESPONSE_SUCCESS)
    {
        data << factionChangeInfo->Guid;
        data << factionChangeInfo->Name;
        data << uint8(factionChangeInfo->Gender);
        data << uint8(factionChangeInfo->Skin);
        data << uint8(factionChangeInfo->Face);
        data << uint8(factionChangeInfo->HairStyle);
        data << uint8(factionChangeInfo->HairColor);
        data << uint8(factionChangeInfo->FacialHair);
        data << uint8(factionChangeInfo->Race);
    }
    SendPacket(&data);
}

void WorldSession::SendCharCustomize(ResponseCodes result, CharacterCustomizeInfo const* customizeInfo)
{
    WorldPacket data(SMSG_CHAR_CUSTOMIZE, 1 + 8 + customizeInfo->Name.size() + 1 + 6);
    data << uint8(result);
    if (result == RESPONSE_SUCCESS)
    {
        data << customizeInfo->Guid;
        data << customizeInfo->Name;
        data << uint8(customizeInfo->Gender);
        data << uint8(customizeInfo->Skin);
        data << uint8(customizeInfo->Face);
        data << uint8(customizeInfo->HairStyle);
        data << uint8(customizeInfo->HairColor);
        data << uint8(customizeInfo->FacialHair);
    }
    SendPacket(&data);
}

void WorldSession::SendSetPlayerDeclinedNamesResult(DeclinedNameResult result, ObjectGuid guid)
{
    WorldPacket data(SMSG_SET_PLAYER_DECLINED_NAMES_RESULT, 4 + 8);
    data << uint32(result);
    data << guid;
    SendPacket(&data);
}
