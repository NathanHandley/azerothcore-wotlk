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

// MW-DEV 18.27 1A: MSG_MW_CHARACTER_SERVICE, the Full reset apply path (MWCharacterService.h has the wire; PLAN-1827-1 Rev 1 section 4.1 and
// BUILD-PLAN-1A "File 4 in detail" the order of the checks)

#include "MWCharacterService.h"
#include "ArenaTeamMgr.h"
#include "AuctionHouseMgr.h"
#include "CharacterCache.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "MWCharEnum.h"
#include "MWClasses.h"
#include "MWCreateBlock.h"
#include "MWRollover.h"
#include "MapWorlds.h"
#include "MWWorlds.h"
#include "MWSelfTest.h"
#include "Config.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "QueryHolder.h"
#include "RaceMgr.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "World.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <vector>

// MW-DEV 18.27 1A: the service's one async read (as MWEnumQueryHolder): the character's row, its identities and its held class records.
// CheckMWCreateBlock reads only the class registry, so mw_character itself is not read (nothing in 1A uses it)
class MWCharacterServiceQueryHolder : public CharacterDatabaseQueryHolder
{
public:
    enum Query : uint8
    {
        QUERY_INFO = 0,             // CHAR_SEL_MW_SERVICE_INFO: at_login, race, gender, class, money, knownTitles, map
        QUERY_IDENTITY,             // CHAR_SEL_MW_CHARACTER_IDENTITIES: world, gender, flags
        QUERY_CLASS,                // CHAR_SEL_MW_CHARACTER_CLASSES: world, class_key, class_id, level, ...
        QUERY_CHARACTER,            // 1B: CHAR_SEL_MW_CHARACTER: role, alignment, primary_world, primary_key, secondary_world, secondary_key, ... (the gate)
        QUERY_PICKS,                // Piece 2: CHAR_SEL_MW_SERVICE_PICKS: world, class_id, slot, role, role2, alignment, made_at (a Race change's locks)
        MAX_QUERY
    };

    explicit MWCharacterServiceQueryHolder(ObjectGuid guid) : _guid(guid) { }

    bool Initialize()
    {
        SetSize(MAX_QUERY);
        bool res = true;
        static constexpr std::pair<Query, CharacterDatabaseStatements> queries[] =
        {
            { QUERY_INFO,       CHAR_SEL_MW_SERVICE_INFO },
            { QUERY_IDENTITY,   CHAR_SEL_MW_CHARACTER_IDENTITIES },
            { QUERY_CLASS,      CHAR_SEL_MW_CHARACTER_CLASSES },
            { QUERY_CHARACTER,  CHAR_SEL_MW_CHARACTER },
            { QUERY_PICKS,      CHAR_SEL_MW_SERVICE_PICKS },
        };
        for (auto const& [index, statement] : queries)
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
            stmt->SetData(0, _guid.GetCounter());
            res &= SetPreparedQuery(index, stmt);
        }
        return res;
    }

private:
    ObjectGuid _guid;
};

// MW-DEV 18.27 1A: one request, from the packet to the commit's answer
struct MWCharacterServiceRequest
{
    uint8 op = MW_CHARACTER_SERVICE_OP_APPLY;
    uint8 type = 0;
    ObjectGuid guid;
    CharacterCreateInfo info;           // Filled as a creation's (no name, no outfit): the WoW part, Class = section 5's world 0 class, the block,
                                        // the module bytes
    std::set<uint8> sentWorlds;         // Section 4's worlds as sent, before CheckMWCreateBlock drops a not-offered world (Q12 is judged on these)
    // MW-DEV 18.27b: what the first read decided, for the apply after the state read (HandleMWCharacterServiceApply)
    std::set<uint8> guardedWorlds;      // Set up, kept by CheckMWCreateBlock (offered: its module is on) and with a state section to have
    bool raceChanged = false;
    bool factionChange = false;
    uint8 storedRace = 0;
    uint8 storedGender = 0;
    uint8 storedClass = 0;
    uint32 storedMap = 0;
    std::string knownTitles;
    // T1362 (type 3), of the world to set up
    bool hasIdentityRow = false;        // It has an identity row, not marked set up
    std::optional<uint32> heldClassKey; // The key of the chosen class's record, when the character has one
};

namespace
{
    constexpr uint8 MW_CHARACTER_SERVICE_NO_OP = 0xFF;     // The answer's op when the packet was too short to carry one

    char const* GenderText(uint8 gender)
    {
        return gender == GENDER_MALE ? "m" : gender == GENDER_FEMALE ? "f" : "?";
    }

    char const* ServiceName(uint8 type)
    {
        switch (type)
        {
            case MW_CHARACTER_SERVICE_RACE_CHANGE:  return "Race change";
            case MW_CHARACTER_SERVICE_SET_UP_WORLD: return "world set up";
            default:                                return "Full reset";
        }
    }

    // The character's own row and its identity, class and waiting pick rows of one request, each result read here and nowhere else: a prepared result goes forward
    // only, and a second Fetch after its last row asserts (piece 2 crashed there: the Race change's locks had read the identities to the end)
    struct MWCharacterServiceStoredRows
    {
        struct Identity { uint8 world; uint8 gender; uint32 flags; };
        struct Class { uint8 world; uint32 classKey; uint16 classId; };
        struct Pick { uint8 world; uint16 classId; uint8 slot; uint8 role; uint8 secondaryRole; uint8 alignment; };

        struct Character { uint8 role; uint8 alignment; uint8 primaryWorld; uint32 primaryKey; uint8 secondaryWorld; uint32 secondaryKey; uint8 secondaryRole; };

        std::optional<Character> character;     // none: the character has no mw_character row yet
        std::vector<Identity> identities;
        std::vector<Class> classes;
        std::vector<Pick> picks;

        explicit MWCharacterServiceStoredRows(MWCharacterServiceQueryHolder const& holder)
        {
            if (PreparedQueryResult result = holder.GetPreparedResult(MWCharacterServiceQueryHolder::QUERY_CHARACTER))
            {
                Field* row = result->Fetch();
                character = Character{ row[0].Get<uint8>(), row[1].Get<uint8>(), row[2].Get<uint8>(), row[3].Get<uint32>(), row[4].Get<uint8>(), row[5].Get<uint32>(),
                    row[8].Get<uint8>() };
            }
            if (PreparedQueryResult result = holder.GetPreparedResult(MWCharacterServiceQueryHolder::QUERY_IDENTITY))
                do
                {
                    Field* row = result->Fetch();
                    identities.push_back({ row[0].Get<uint8>(), row[1].Get<uint8>(), row[2].Get<uint32>() });
                } while (result->NextRow());
            if (PreparedQueryResult result = holder.GetPreparedResult(MWCharacterServiceQueryHolder::QUERY_CLASS))
                do
                {
                    Field* row = result->Fetch();
                    classes.push_back({ row[0].Get<uint8>(), row[1].Get<uint32>(), row[2].Get<uint16>() });
                } while (result->NextRow());
            if (PreparedQueryResult result = holder.GetPreparedResult(MWCharacterServiceQueryHolder::QUERY_PICKS))
                do
                {
                    Field* row = result->Fetch();
                    picks.push_back({ row[0].Get<uint8>(), row[1].Get<uint16>(), row[2].Get<uint8>(), row[3].Get<uint8>(), row[4].Get<uint8>(), row[5].Get<uint8>() });
                } while (result->NextRow());
        }
    };

    // MW-DEV 18.27 piece 2 (PLAN-1827-2 sections 1 and 2): a Race change's locked fields against the stored rows, on the block as it was sent (before
    // CheckMWCreateBlock drops a not-offered world).  The refusal's mwReason with why, or MW_CHARACTER_SERVICE_REASON_NONE.  No read, no write
    uint8 CheckRaceChangeLocks(CharacterCreateInfo const& info, MWCreateBlock const& block, MWCharacterServiceStoredRows const& stored, uint8 storedRace,
        uint8 storedGender, uint8 storedClass, std::string& why)
    {
        if (info.GetGender() != storedGender)
        {
            why = Acore::StringFormat("a Race change keeps the gender ({}, sent {})", GenderText(storedGender), GenderText(info.GetGender()));
            return MW_CHARACTER_SERVICE_REASON_MALFORMED;
        }
        // The race is looked up first: TeamIdForRace writes an ERROR line for one that is none
        if (!sChrRacesStore.LookupEntry(info.GetRace()) || Player::TeamIdForRace(info.GetRace()) != Player::TeamIdForRace(storedRace))
        {
            why = Acore::StringFormat("a Race change keeps the faction (race {} to {})", uint32(storedRace), uint32(info.GetRace()));
            return MW_CHARACTER_SERVICE_REASON_MALFORMED;
        }

        // The roles and the alignment: an applied reset's that waits to land, else the character's
        uint8 role = MW_ROLE_UNSET, secondaryRole = MW_ROLE_UNSET, alignment = MW_ALIGNMENT_UNSET;
        std::set<std::pair<uint8, uint16>> held;
        held.emplace(uint8(MW_WORLD_AZEROTH), uint16(storedClass));     // the stock stand-in, as the Death Knight rule's
        if (!stored.picks.empty())
        {
            for (MWCharacterServiceStoredRows::Pick const& pick : stored.picks)
            {
                held.emplace(pick.world, pick.classId);
                role = pick.role;
                secondaryRole = pick.secondaryRole;
                alignment = pick.alignment;
            }
        }
        else if (stored.character)
        {
            role = stored.character->role;
            alignment = stored.character->alignment;
            secondaryRole = stored.character->secondaryRole;
        }
        if (role == MW_ROLE_UNSET || secondaryRole == MW_ROLE_UNSET || alignment == MW_ALIGNMENT_UNSET)
        {
            why = "a Race change needs set roles and a set alignment: the character needs a Full reset first";
            return MW_CHARACTER_SERVICE_REASON_MALFORMED;
        }
        if (block.role != role || block.secondaryRole != secondaryRole || block.alignment != alignment)
        {
            why = Acore::StringFormat("a Race change keeps the roles and the alignment ({} and {}, {}; sent {} and {}, {})", uint32(role), uint32(secondaryRole), uint32(alignment),
                uint32(block.role), uint32(block.secondaryRole), uint32(block.alignment));
            return MW_CHARACTER_SERVICE_REASON_MALFORMED;
        }

        // Section 4: exactly the set-up worlds, each with its gender
        std::map<uint8, uint8> genders;
        for (MWCharacterServiceStoredRows::Identity const& identity : stored.identities)
            if (identity.flags & MW_IDENTITY_FLAG_SET_UP)
                genders[identity.world] = identity.gender;
        for (MWCreateIdentity const& identity : block.identities)
        {
            auto itr = genders.find(identity.world);
            if (itr == genders.end())
            {
                why = Acore::StringFormat("a Race change sets up no world (world {} is not set up)", uint32(identity.world));
                return MW_CHARACTER_SERVICE_REASON_MALFORMED;
            }
            if (itr->second != identity.gender)
            {
                why = Acore::StringFormat("a Race change keeps world {}'s gender ({}, sent {})", uint32(identity.world), GenderText(itr->second), GenderText(identity.gender));
                return MW_CHARACTER_SERVICE_REASON_MALFORMED;
            }
        }
        for (auto const& [world, gender] : genders)
            if (!block.GetIdentity(world))
            {
                why = Acore::StringFormat("world {} is set up but not in section 4", uint32(world));
                return MW_CHARACTER_SERVICE_REASON_MALFORMED;
            }

        // Section 5: held classes
        for (MWCharacterServiceStoredRows::Class const& storedRow : stored.classes)
            held.emplace(storedRow.world, storedRow.classId);
        for (MWCreateClass const& entry : block.classes)
            if (!held.count({ entry.world, entry.classId }))
            {
                why = Acore::StringFormat("a Race change names held classes only: ({}, {}) is not held", uint32(entry.world), entry.classId);
                return MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED;
            }
        return MW_CHARACTER_SERVICE_REASON_NONE;
    }

    // T1362: the shape of type 3's block, in place of CheckShape (which wants one Primary): one world, Midgard or Primal Earth, with its held class, and
    // no other world's section
    bool CheckSetUpWorldShape(MWCreateBlock const& block, std::string& error)
    {
        if (block.identities.size() != 1 || block.classes.size() != 1)
        {
            error = Acore::StringFormat("{} worlds and {} classes (a world set up names one of each)", block.identities.size(), block.classes.size());
            return false;
        }
        MWCreateIdentity const& identity = block.identities.front();
        MWCreateClass const& cls = block.classes.front();
        if ((identity.world != MW_WORLD_MIDGARD && identity.world != MW_WORLD_PRIMAL_EARTH) || identity.gender > GENDER_FEMALE)
        {
            error = Acore::StringFormat("world {} gender {} can't be set up on its own", uint32(identity.world), uint32(identity.gender));
            return false;
        }
        if (cls.world != identity.world || cls.slot != MW_CREATE_SLOT_HELD)
        {
            error = Acore::StringFormat("the class is world {}'s in slot {} (world {}'s in slot 3)", uint32(cls.world), uint32(cls.slot), uint32(identity.world));
            return false;
        }
        if (block.GetSection(identity.world == MW_WORLD_MIDGARD ? MW_CREATE_SECTION_CITY_OF_HEROES : MW_CREATE_SECTION_RAGNAROK))
        {
            error = "another world's section";
            return false;
        }
        return true;
    }

    // T1362 (Lane Core 2026-12-24): whether the character can set up the block's one world (CheckSetUpWorldShape passed), against the stored rows.  The
    // refusal's mwReason with why, or MW_CHARACTER_SERVICE_REASON_NONE.  No read, no write
    uint8 CheckSetUpWorld(MWCreateBlock const& block, MWCharacterServiceStoredRows const& stored, uint32 atLoginFlags, std::string& why)
    {
        MWCreateIdentity const& identity = block.identities.front();
        if ((atLoginFlags & MW_AT_LOGIN_FULL_RESET) || ((atLoginFlags & MW_AT_LOGIN_RACE_CHANGE) && IsMWRaceChangeOffered()))
        {
            why = (atLoginFlags & MW_AT_LOGIN_FULL_RESET) ? "a Full reset is pending: it goes first" : "a Race change is pending: it goes first";
            return MW_CHARACTER_SERVICE_REASON_SERVICE_WAITS;
        }
        for (MWCharacterServiceStoredRows::Identity const& row : stored.identities)
            if (row.world == identity.world && (row.flags & MW_IDENTITY_FLAG_SET_UP))
            {
                why = Acore::StringFormat("world {} is set up already", uint32(identity.world));
                return MW_CHARACTER_SERVICE_REASON_ALREADY_SET_UP;
            }

        // The roles and the alignment: an applied reset's that waits to land, else the character's.  A character with no class set of its own yet gets
        // none written here: its first login makes the set and brings its old rows over
        uint8 role = MW_ROLE_UNSET, secondaryRole = MW_ROLE_UNSET, alignment = MW_ALIGNMENT_UNSET;
        if (stored.character)
        {
            role = stored.picks.empty() ? stored.character->role : stored.picks.front().role;
            secondaryRole = stored.picks.empty() ? stored.character->secondaryRole : stored.picks.front().secondaryRole;
            alignment = stored.picks.empty() ? stored.character->alignment : stored.picks.front().alignment;
        }
        if (role == MW_ROLE_UNSET || secondaryRole == MW_ROLE_UNSET || alignment == MW_ALIGNMENT_UNSET)
        {
            why = stored.character ? "the character has no roles or no alignment" : "the character has no class set yet: it enters the world once first";
            return MW_CHARACTER_SERVICE_REASON_NO_ROLES;
        }
        if (block.role != role || block.secondaryRole != secondaryRole || block.alignment != alignment)
        {
            why = Acore::StringFormat("a world set up keeps the roles and the alignment ({} and {}, {}; sent {} and {}, {})", uint32(role), uint32(secondaryRole),
                uint32(alignment), uint32(block.role), uint32(block.secondaryRole), uint32(block.alignment));
            return MW_CHARACTER_SERVICE_REASON_MALFORMED;
        }

        MWClassId const cls(identity.world, block.classes.front().classId);
        if (!sMWClassMgr->GetClassInfo(cls))
        {
            why = Acore::StringFormat("class ({}, {}) is not in the registry", uint32(cls.world), cls.id);
            return MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED;
        }
        if (!sMWClassMgr->IsClassOffered(cls))
        {
            why = Acore::StringFormat("class ({}, {}) is not offered: {}", uint32(cls.world), cls.id, sMWClassMgr->GetClassNotOfferedReason(cls));
            return MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED;
        }
        if (uint32 const reasons = sMWClassMgr->GetClassClosedReasons(cls, identity.gender, alignment, role, secondaryRole))
        {
            why = Acore::StringFormat("class ({}, {}) is closed: {}", uint32(cls.world), cls.id, MWClassMgr::GetClassClosedReasonText(reasons));
            return MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED;
        }
        return MW_CHARACTER_SERVICE_REASON_NONE;
    }

    // MW-DEV 18.27b (PLAN-1827b 2.1, Lane Core N1): the modules' state sections and the core's keep/drop rules, one helper for op 0's answer and
    // op 1's guard.  kept points into sections; moduleLen counts the kept ones with their headers.  The rig's filler (C1, PLAN-1827b 4: an id-63
    // section of MW.TestTools.StateFiller bytes, only with MW.TestTools.Enable) is appended after the modules' sections
    void CollectMWStateSections(uint32 accountId, MWCharacterServiceStateHolder const& holder, ObjectGuid guid, std::vector<MWStateSection>& sections,
        std::vector<MWStateSection const*>& kept, uint32& moduleLen)
    {
        sScriptMgr->OnMWCharacterServiceState(holder, guid, sections);
        if (sMWSelfTest->IsTestToolsEnabled())
        {
            uint32 const filler = sConfigMgr->GetOption<uint32>("MW.TestTools.StateFiller", 0, false);
            if (filler > 0)
            {
                MWStateSection section;
                section.id = 63;
                section.bytes.assign(std::min<uint32>(filler, 0xFFFF), uint8(0xAB));
                sections.push_back(std::move(section));
            }
        }
        std::set<uint8> ids;
        moduleLen = 0;
        kept.clear();
        for (MWStateSection const& section : sections)
        {
            std::string why;
            if (section.id < 2 || section.id > 63)
                why = "its id is outside 2-63";
            else if (ids.count(section.id))
                why = "its id is already in the answer";
            else if (moduleLen + 3 + section.bytes.size() > MW_CHARACTER_SERVICE_STATE_MODULE_MAX)
                why = Acore::StringFormat("it would take the sections past {} bytes", MW_CHARACTER_SERVICE_STATE_MODULE_MAX);
            if (!why.empty())
            {
                LOG_WARN("server.mwclass", "character service: account {} character {}: the state section id {} ({} bytes) is dropped: {}", accountId,
                    guid.GetCounter(), uint32(section.id), uint32(section.bytes.size()), why);
                continue;
            }
            ids.insert(section.id);
            moduleLen += 3 + uint32(section.bytes.size());
            kept.push_back(&section);
        }
    }
}

namespace
{
    // MW-DEV 18.27b (Lane Core M-B1): world -> (section id, the registering module); written at startup only, read only after the freeze
    struct MWStateSectionRegistration
    {
        uint8 sectionId = 0;
        std::string owner;
    };
    std::map<uint8, MWStateSectionRegistration> s_mwStateSections;
    bool s_mwStateSectionsFrozen = false;
}

bool IsMWRaceChangeOffered()
{
    return sConfigMgr->GetOption<bool>("MW.RaceChange.Enable", true, false);
}

bool IsMWSelfFullResetOffered()
{
    return sConfigMgr->GetOption<bool>("MW.SelfFullReset.Enable", false, false);
}

MWRaceChangeBlock GetMWRaceChangeBlock(ObjectGuid guid, uint32 money, bool factionChange)
{
    CharacterCacheEntry const* cached = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (factionChange && cached)
    {
        if (cached->GuildId && !sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GUILD))
            return MWRaceChangeBlock::Guild;
        // T1312: as the guild: with teams across the factions the captain keeps the team.  Without them the captain is refused, and only a game
        // master can help (.arena disband): a character with a Full reset waiting can't log in to hand the team over
        if (sArenaTeamMgr->GetArenaTeamByCaptain(guid) && !sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_ARENA))
            return MWRaceChangeBlock::ArenaCaptain;
        // T1312 (Nathan): mail does not refuse a faction change (stock does: CHAR_CREATE_CHARACTER_DELETE_MAIL), its items are converted: a waiting
        // Full reset blocks the login, so a mailbox could never be emptied
        for (uint8 i = 0; i < 2; ++i) // both the neutral and the faction's house, as stock
        {
            AuctionHouseObject* auctionHouse = sAuctionMgr->GetAuctionsMap(i == 0 ? 0 : (((1 << (cached->Race - 1)) & sRaceMgr->GetAllianceRaceMask()) ? 12 : 29));
            for (auto const& [auctionId, auction] : auctionHouse->GetAuctions())
                if (auction && (auction->owner == guid || auction->bidder == guid))
                    return MWRaceChangeBlock::Auction;
        }
    }
    uint32 const maxMoney = sWorld->getIntConfig(CONFIG_CHANGE_FACTION_MAX_MONEY);
    return maxMoney && money > maxMoney ? MWRaceChangeBlock::Money : MWRaceChangeBlock::None;
}

void RegisterMWStateSection(uint8 world, uint8 sectionId, char const* owner)
{
    std::string const who = owner ? owner : "?";
    if (s_mwStateSectionsFrozen)
    {
        LOG_ERROR("server.mwclass", "character service: {} registers state section {} for world {} after startup: refused (registrations are made at startup only)",
            who, uint32(sectionId), uint32(world));
        return;
    }
    if (sectionId < 16 || sectionId > 63)
    {
        LOG_ERROR("server.mwclass", "character service: {} registers state section {} for world {}: refused (module state sections are 16-63, SHARED)", who,
            uint32(sectionId), uint32(world));
        return;
    }
    auto const existing = s_mwStateSections.find(world);
    if (existing != s_mwStateSections.end())
    {
        if (existing->second.sectionId != sectionId)
            LOG_ERROR("server.mwclass", "character service: {} registers state section {} for world {}, which has section {} (by {}): refused, the first kept",
                who, uint32(sectionId), uint32(world), uint32(existing->second.sectionId), existing->second.owner);
        return;
    }
    for (auto const& [otherWorld, registration] : s_mwStateSections)
        if (registration.sectionId == sectionId)
        {
            LOG_ERROR("server.mwclass", "character service: {} registers state section {} for world {}, which world {} has (by {}): refused, the first kept",
                who, uint32(sectionId), uint32(world), uint32(otherWorld), registration.owner);
            return;
        }
    s_mwStateSections[world] = { sectionId, who };
}

void FreezeMWStateSections()
{
    s_mwStateSectionsFrozen = true;
    std::string list;
    for (auto const& [world, registration] : s_mwStateSections)
        list += Acore::StringFormat("{}world {} section {} ({})", list.empty() ? "" : ", ", uint32(world), uint32(registration.sectionId), registration.owner);
    LOG_INFO("server.mwclass", "character service: state sections registered for op 1's guard: {}", list.empty() ? std::string("none") : list);
}

uint8 GetMWStateSectionForWorld(uint8 world)
{
    auto const itr = s_mwStateSections.find(world);
    return itr != s_mwStateSections.end() ? itr->second.sectionId : 0;
}

void WorldSession::SendMWCharacterServiceAnswer(uint8 op, ObjectGuid guid, uint8 result, uint8 mwReason)
{
    WorldPacket data(MSG_MW_CHARACTER_SERVICE, 12);
    data << uint8(MW_CHARACTER_SERVICE_VERSION);
    data << uint8(op);
    data << uint64(guid.GetRawValue());
    data << uint8(result);
    data << uint8(mwReason);
    SendPacket(&data);
}

// 18.27 1A: every refusal is one INFO line and the answer 0x70/N.  It leaves _mwServiceInFlight alone: the busy refusal must not end another
// request, and the read's callback clears the flag itself before it can refuse
void WorldSession::RefuseMWCharacterService(uint8 op, ObjectGuid guid, uint8 mwReason, std::string const& why)
{
    LOG_INFO("server.mwclass", "character service: account {} character {} refused: {} (0x{:02X}/{})", GetAccountId(), guid.GetCounter(), why,
        uint32(MW_CHAR_CHANGE_REFUSED), uint32(mwReason));
    SendMWCharacterServiceAnswer(op, guid, uint8(MW_CHAR_CHANGE_REFUSED), mwReason);
}

// 18.27 1B: a stock rule's refusal of a race or faction change (PLAN-1827-1 Q4): the stock code as the result, mwReason 0, one INFO line
void WorldSession::RefuseMWCharacterServiceStock(uint8 op, ObjectGuid guid, ResponseCodes code, std::string const& why)
{
    LOG_INFO("server.mwclass", "character service: account {} character {} refused: {} (stock code 0x{:02X})", GetAccountId(), guid.GetCounter(), why,
        uint32(code));
    SendMWCharacterServiceAnswer(op, guid, uint8(code), MW_CHARACTER_SERVICE_REASON_NONE);
}

void WorldSession::HandleMWCharacterServiceOpcode(WorldPacket& recvData)
{
    // A ByteBuffer underflow would be an ERROR line for a client's packet: every read is length-checked first and answered 0x70/3
    if (recvData.size() - recvData.rpos() < MW_CHARACTER_SERVICE_HEADER_BYTES)
    {
        recvData.rfinish();
        RefuseMWCharacterService(MW_CHARACTER_SERVICE_NO_OP, ObjectGuid::Empty, MW_CHARACTER_SERVICE_REASON_MALFORMED, "the packet is shorter than its header");
        return;
    }

    std::shared_ptr<MWCharacterServiceRequest> request = std::make_shared<MWCharacterServiceRequest>();
    uint8 version = 0;
    uint64 rawGuid = 0;
    recvData >> version >> request->op >> rawGuid;
    request->guid = ObjectGuid(rawGuid);
    ObjectGuid const guid = request->guid;
    uint8 const op = request->op;

    // Not one of the account's characters: kicked, as the stock customize and faction change do (their cheat log line); no answer
    if (!guid.IsPlayer() || !IsLegitCharacterForAccount(guid))
    {
        LOG_ERROR("entities.player.cheat", "Account {}, IP: {} tried to use the character service on {}, but it does not belong to their account!",
            GetAccountId(), GetRemoteAddress(), guid.ToString());
        LOG_INFO("server.mwclass", "character service: account {} character {} refused: not one of the account's characters (0x{:02X}/{}, kicked)",
            GetAccountId(), guid.GetCounter(), uint32(MW_CHAR_CHANGE_REFUSED), uint32(MW_CHARACTER_SERVICE_REASON_NOT_YOURS));
        recvData.rfinish();
        KickPlayer("WorldSession::HandleMWCharacterServiceOpcode Trying to change a character of another account");
        return;
    }

    // Busy: the session is in the world or logging in (STATUS_AUTHED does not stop an in-world session, and a success resends the list), the
    // character is online (pussywizard's test, as the stock customize), or this session's earlier request is still in flight
    if (GetPlayer() || PlayerLoading())
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_BUSY, "the session is in the world or logging in");
        return;
    }
    if (ObjectAccessor::FindConnectedPlayer(guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guid.GetCounter()))
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_BUSY, "the character is online");
        return;
    }
    if (_mwServiceInFlight)
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_BUSY, "a request is already in flight");
        return;
    }

    if (version != MW_CHARACTER_SERVICE_VERSION)
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_NOT_SUPPORTED, Acore::StringFormat("version {} is not supported", uint32(version)));
        return;
    }
    // 18.27 1D: op 0, the state answer.  Nothing more is read (a later version's tail is skipped); answered for any of the account's characters,
    // flagged or not (Lane Core Q-D3: read-only; pendingType says whether a Full reset is pending)
    if (op == MW_CHARACTER_SERVICE_OP_STATE)
    {
        recvData.rfinish();
        std::shared_ptr<MWCharacterServiceStateHolder> stateHolder = std::make_shared<MWCharacterServiceStateHolder>(guid);
        if (!stateHolder->Initialize())
        {
            LOG_ERROR("server.mwclass", "character service: account {} character {}: the state read could not be set up", GetAccountId(), guid.GetCounter());
            RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the state read could not be set up");
            return;
        }
        sScriptMgr->OnMWCharacterServiceStateQuery(*stateHolder, guid);
        // In flight as op 1's read, so a state request and an apply never overlap on one session
        _mwServiceInFlight = true;
        AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(stateHolder)).AfterComplete([this, guid](SQLQueryHolderBase const& baseHolder)
        {
            HandleMWCharacterServiceState(guid, static_cast<MWCharacterServiceStateHolder const&>(baseHolder));
        });
        return;
    }
    if (op != MW_CHARACTER_SERVICE_OP_APPLY)
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_NOT_SUPPORTED, Acore::StringFormat("op {} is not supported", uint32(op)));
        return;
    }
    // T1514: in a rollover window two processes work on one characters database, as for the stock changes (MWRolloverMgr::Refuses).  The old one
    // changes no character any more, and the realm none of an account whose character the old one may still save
    if (sMWRollover->LoginHeld(this))
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_ROLLOVER, "a rollover window");
        return;
    }

    if (recvData.size() - recvData.rpos() < 1)
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MALFORMED, "no type");
        return;
    }
    recvData >> request->type;
    bool const isSetUpWorld = request->type == MW_CHARACTER_SERVICE_SET_UP_WORLD;
    if (request->type != MW_CHARACTER_SERVICE_FULL_RESET && !isSetUpWorld && !(request->type == MW_CHARACTER_SERVICE_RACE_CHANGE && IsMWRaceChangeOffered()))
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_NOT_SUPPORTED, request->type == MW_CHARACTER_SERVICE_RACE_CHANGE ?
            std::string("type 2, the Race change, is not offered (MW.RaceChange.Enable = 0)") : Acore::StringFormat("type {} is not supported", uint32(request->type)));
        return;
    }

    // The WoW part, in CMSG_CHAR_CREATE's order (not the customize packet's)
    if (recvData.size() - recvData.rpos() < MW_CHARACTER_SERVICE_APPLY_BYTES - 1)
    {
        recvData.rfinish();
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MALFORMED, "the WoW part is cut");
        return;
    }
    CharacterCreateInfo& info = request->info;
    recvData >> info.Race >> info.Gender >> info.Skin >> info.Face >> info.HairStyle >> info.HairColor >> info.FacialHair;

    // The create block, required for every type (Read takes no block, present false, as success), then its shape.  There is no class byte on
    // this wire: section 5's world 0 class is the WoW class (the create rule "the packet's class byte is world 0's class" holds by construction),
    // so it must be there and be a WoW class.  T1362: type 3 names the one world it sets up, with a shape of its own
    {
        std::string blockError;
        MWCreateBlock& block = info.MWCreate;
        bool ok = block.Read(recvData, blockError);
        if (ok && !block.present)
        {
            blockError = "no create block";
            ok = false;
        }
        if (ok)
            ok = isSetUpWorld ? CheckSetUpWorldShape(block, blockError) : block.CheckShape(blockError);
        if (ok && !isSetUpWorld)
        {
            MWCreateClass const* wow = block.GetClass(MW_WORLD_AZEROTH);
            if (!wow || wow->classId > 0xFF || !sChrClassesStore.LookupEntry(wow->classId))
            {
                blockError = wow ? Acore::StringFormat("world 0's class {} is not a WoW class", uint32(wow->classId)) : std::string("no world 0 class");
                ok = false;
            }
            else
                info.Class = uint8(wow->classId);
        }
        if (!ok)
        {
            recvData.rfinish();
            RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MALFORMED, "create block: " + blockError);
            return;
        }
        for (MWCreateIdentity const& identity : block.identities)
            request->sentWorlds.insert(identity.world);
    }
    ReadModDataFromPacket(recvData, info.ModData);

    std::shared_ptr<MWCharacterServiceQueryHolder> holder = std::make_shared<MWCharacterServiceQueryHolder>(guid);
    if (!holder->Initialize())
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the read could not be set up");
        return;
    }

    // In flight from here: the callback clears it on every exit.  The callback lives in the session's holder processor and dies with it
    _mwServiceInFlight = true;
    AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(holder)).AfterComplete([this, request](SQLQueryHolderBase const& baseHolder)
    {
        HandleMWCharacterServiceRead(request, static_cast<MWCharacterServiceQueryHolder const&>(baseHolder));
    });
}

void WorldSession::HandleMWCharacterServiceRead(std::shared_ptr<MWCharacterServiceRequest> request, MWCharacterServiceQueryHolder const& holder)
{
    // Every refusal below ends the request; a commit sets the flag again until its answer
    _mwServiceInFlight = false;

    ObjectGuid const guid = request->guid;
    uint8 const op = request->op;
    CharacterCreateInfo& info = request->info;
    MWCreateBlock& block = info.MWCreate;

    PreparedQueryResult infoResult = holder.GetPreparedResult(MWCharacterServiceQueryHolder::QUERY_INFO);
    if (!infoResult)
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the character's row was not read");
        return;
    }

    // The world went on while the read ran: the same busy tests again (a login of the character is refused while it is flagged, but another
    // session's connected player or this session entering the world with another character must not meet the list resend)
    if (GetPlayer() || PlayerLoading() || ObjectAccessor::FindConnectedPlayer(guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guid.GetCounter()))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_BUSY, "the character or the session went online during the read");
        return;
    }
    // A delete during the read (CMSG_CHAR_DELETE drops the cache entry at once; its rows go in its own transaction): nothing is written for a
    // character that is gone, so no identity or pick row outlives it
    CharacterCacheEntry const* cached = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!cached || cached->AccountId != GetAccountId())
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the character was deleted during the read");
        return;
    }

    Field* fields = infoResult->Fetch();
    uint32 const atLoginFlags = fields[0].Get<uint16>();
    uint8 const storedRace = fields[1].Get<uint8>();
    uint8 const storedGender = fields[2].Get<uint8>();
    uint8 const storedClass = fields[3].Get<uint8>();
    uint32 const storedMoney = fields[4].Get<uint32>();
    std::string const knownTitlesStr = fields[5].Get<std::string>();
    uint32 const storedMap = fields[6].Get<uint16>();

    // MW-DEV 18.27 piece 2: a Race change waits for a pending Full reset, and everything but the race and the looks must be as stored
    bool const isRaceChange = request->type == MW_CHARACTER_SERVICE_RACE_CHANGE;
    MWCharacterServiceStoredRows const stored(holder);
    if (isRaceChange)
    {
        if (!(atLoginFlags & MW_AT_LOGIN_RACE_CHANGE) || (atLoginFlags & MW_AT_LOGIN_FULL_RESET))
        {
            RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_NOT_FLAGGED, (atLoginFlags & MW_AT_LOGIN_FULL_RESET) ? "a Full reset is pending: it goes before a Race change"
                : "no Race change is pending");
            return;
        }
        std::string why;
        uint8 const lockReason = CheckRaceChangeLocks(info, block, stored, storedRace, storedGender, storedClass, why);
        if (lockReason != MW_CHARACTER_SERVICE_REASON_NONE)
        {
            RefuseMWCharacterService(op, guid, lockReason, why);
            return;
        }
    }
    else if (request->type == MW_CHARACTER_SERVICE_SET_UP_WORLD)
    {
        // T1362: a check of its own; none of the shared ones below, which judge a whole character
        std::string why;
        uint8 const setUpReason = CheckSetUpWorld(block, stored, atLoginFlags, why);
        if (setUpReason != MW_CHARACTER_SERVICE_REASON_NONE)
        {
            RefuseMWCharacterService(op, guid, setUpReason, why);
            return;
        }
        // The modules are asked about the character as it is, whatever the seven WoW bytes said
        info.Race = storedRace;
        info.Gender = storedGender;
        info.Class = storedClass;
        MWCreateClass const& chosen = block.classes.front();
        for (MWCharacterServiceStoredRows::Identity const& row : stored.identities)
            if (row.world == chosen.world)
                request->hasIdentityRow = true;
        for (MWCharacterServiceStoredRows::Class const& row : stored.classes)
            if (row.world == chosen.world && row.classId == chosen.classId)
                request->heldClassKey = row.classKey;
        request->storedRace = storedRace;
        request->storedGender = storedGender;
        request->storedClass = storedClass;
        request->storedMap = storedMap;
        ReadMWCharacterServiceState(request);
        return;
    }
    else if (!(atLoginFlags & MW_AT_LOGIN_FULL_RESET))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_NOT_FLAGGED, "no Full reset is pending");
        return;
    }

    // D514: the same section checks as Create, with the packet's race and gender (drops a not-offered world's entries, never the Primary).  A Race
    // change sets up no world: CheckRaceChangeLocks had exactly the set-up ones sent, so a Norrath never set up is not asked for
    std::string error;
    if (!CheckMWCreateBlock(block, info.Race, info.Gender, error, !isRaceChange))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED, error);
        return;
    }

    // The WoW class must have a start for the race (create's Player::Create refuses it there; MF1: the class 1C seats loads).  CheckMWCreateBlock
    // tests that only for a Primary of another world's stand-in byte
    if (block.GetClass(MW_WORLD_AZEROTH) && !sObjectMgr->GetPlayerInfo(info.Race, info.Class))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED, Acore::StringFormat("the WoW class {} has no start for race {}",
            uint32(info.Class), uint32(info.Race)));
        return;
    }

    // 18.27 1B (BUILD-PLAN-1B "The service's race path"): a changed WoW race.  The race is valid here (the class's start for it was found above)
    bool const raceChanged = info.Race != storedRace;
    bool const factionChange = raceChanged && Player::TeamIdForRace(info.Race) != Player::TeamIdForRace(storedRace);
    if (raceChanged)
    {
        // The stock checks, in the stock callback's order and with its codes (Q4); no name check (the name is kept) and no stock flag test (the
        // service's flag was tested above)
        // T1548: the rule itself is GetMWRaceChangeBlock's
        switch (GetMWRaceChangeBlock(guid, storedMoney, factionChange))
        {
            case MWRaceChangeBlock::Guild:
                RefuseMWCharacterServiceStock(op, guid, CHAR_CREATE_CHARACTER_IN_GUILD, Acore::StringFormat("a faction change in guild {}", cached->GuildId));
                return;
            case MWRaceChangeBlock::ArenaCaptain:
                RefuseMWCharacterServiceStock(op, guid, CHAR_CREATE_CHARACTER_ARENA_LEADER, "a faction change of an arena team captain");
                return;
            case MWRaceChangeBlock::Auction:
                // T1312: its own reason, so the page can say why.  An auction ends by itself, and every request looks at the houses again
                RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_AUCTION, "a faction change with an auction or a bid");
                return;
            case MWRaceChangeBlock::Money:
                RefuseMWCharacterServiceStock(op, guid, CHAR_CREATE_CHARACTER_GOLD_LIMIT, Acore::StringFormat("money {} over the cap {}", storedMoney,
                    sWorld->getIntConfig(CONFIG_CHANGE_FACTION_MAX_MONEY)));
                return;
            case MWRaceChangeBlock::None:
                break;
        }
        if (factionChange && Acore::Tokenize(knownTitlesStr, ' ', false).size() != KNOWN_TITLES_SIZE * 2)
        {
            RefuseMWCharacterServiceStock(op, guid, CHAR_CREATE_ERROR, "the stored titles are not a full list");
            return;
        }
        if (!HasPermission(rbac::RBAC_PERM_SKIP_CHECK_CHARACTER_CREATION_RACEMASK)
            && ((1 << (info.Race - 1)) & sWorld->getIntConfig(CONFIG_CHARACTER_CREATING_DISABLED_RACEMASK)))
        {
            RefuseMWCharacterServiceStock(op, guid, CHAR_CREATE_ERROR, Acore::StringFormat("race {} is disabled (the race mask)", uint32(info.Race)));
            return;
        }

        // The seated classes' rule (1B's Q-B1; made permanent by 1C, Lane Core's Q-C1 = (B), in place of MF1's class write): the character must load
        // as it stands under the new race until its picks land at the next login (1C's landing), and characters.class is never written here (it is the
        // Primary at load: PlayerClassSet.cpp _LoadClassSet).  The class byte (characters.class for a WoW Primary; a Primary of another world's
        // stand-in, as Player::_ResolveLoginPrimary) and a WoW Secondary each need a start for the new race.  On today's data every playable race has
        // every class (1B's case B6), so this refuses nothing yet
        uint8 primaryWorld = MW_WORLD_AZEROTH, secondaryWorld = MW_CLASS_WORLD_NONE;
        uint32 primaryKey = storedClass, secondaryKey = 0;
        if (stored.character)
        {
            primaryWorld = stored.character->primaryWorld;
            primaryKey = stored.character->primaryKey;
            secondaryWorld = stored.character->secondaryWorld;
            secondaryKey = stored.character->secondaryKey;
        }
        std::vector<std::pair<MWClassId, uint8>> seated;     // (class, the byte it loads as)
        if (primaryWorld == MW_WORLD_AZEROTH || primaryWorld == MW_CLASS_WORLD_NONE)
            seated.emplace_back(MWClassId(MW_WORLD_AZEROTH, storedClass), storedClass);
        else
        {
            uint16 classId = uint16(primaryKey);
            for (MWCharacterServiceStoredRows::Class const& storedRow : stored.classes)
                if (storedRow.world == primaryWorld && storedRow.classKey == primaryKey)
                    classId = storedRow.classId;
            MWClassId const cls(primaryWorld, classId);
            seated.emplace_back(cls, sMWClassMgr->GetClassByte(cls));
        }
        if (secondaryWorld == MW_WORLD_AZEROTH)
            seated.emplace_back(MWClassId(MW_WORLD_AZEROTH, uint16(secondaryKey)), uint8(secondaryKey));
        // Piece 2: a Race change keeps an applied reset's waiting picks (a Full reset rewrites them), so what they seat needs a start for the race too
        if (isRaceChange)
            for (MWCharacterServiceStoredRows::Pick const& pick : stored.picks)
            {
                MWClassId const cls(pick.world, pick.classId);
                if (cls.world == MW_WORLD_AZEROTH || pick.slot == MW_CREATE_SLOT_PRIMARY)
                    seated.emplace_back(cls, cls.world == MW_WORLD_AZEROTH ? uint8(cls.id) : sMWClassMgr->GetClassByte(cls));
            }
        for (auto const& [cls, classByte] : seated)
            if (!classByte || !sObjectMgr->GetPlayerInfo(info.Race, classByte))
            {
                RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_CLASS_CLOSED, Acore::StringFormat("the seated class ({}, {}; class byte {}) can't be race {} "
                    "(from race {}): a seated class must have a start for the new race", uint32(cls.world), uint32(cls.id), uint32(classByte), uint32(info.Race), uint32(storedRace)));
                return;
            }
    }

    // Q12: a set-up world (MW_IDENTITY_FLAG_SET_UP) may not be un-set-up, so each must be in section 4 as sent.  A world CheckMWCreateBlock dropped
    // (its class not offered: its module is off) was sent, so it passes; its identity row is then left as it is
    for (MWCharacterServiceStoredRows::Identity const& identity : stored.identities)
    {
        uint8 const world = identity.world;
        uint32 const flags = identity.flags;
        if ((flags & MW_IDENTITY_FLAG_SET_UP) && !request->sentWorlds.count(world))
        {
            RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MALFORMED, Acore::StringFormat("world {} is set up but not in section 4", uint32(world)));
            return;
        }
        // 18.27b's guard (C3): a set-up world CheckMWCreateBlock kept (its class offered: its module is on) whose module registered its state
        // section (M-B1)
        if ((flags & MW_IDENTITY_FLAG_SET_UP) && block.GetIdentity(world) && GetMWStateSectionForWorld(world))
            request->guardedWorlds.insert(world);
    }

    // A Death Knight pick is a pick like any other (Nathan's O-282: "Make DK like any other class"); one never had starts at level 1 (O-144,
    // GetNewClassStartLevel).  The first version took it only from a character that held a Death Knight record

    // MW-DEV 18.27b (PLAN-1827b 2.1): the state read, as op 0's (the core's statements and the modules' phase 1), then the guard, the modules
    // and the transaction (HandleMWCharacterServiceApply).  In flight across it
    request->raceChanged = raceChanged;
    request->factionChange = factionChange;
    request->storedRace = storedRace;
    request->storedGender = storedGender;
    request->storedClass = storedClass;
    request->storedMap = storedMap;
    request->knownTitles = knownTitlesStr;
    ReadMWCharacterServiceState(request);
}

void WorldSession::ReadMWCharacterServiceState(std::shared_ptr<MWCharacterServiceRequest> request)
{
    ObjectGuid const guid = request->guid;
    std::shared_ptr<MWCharacterServiceStateHolder> stateHolder = std::make_shared<MWCharacterServiceStateHolder>(guid);
    if (!stateHolder->Initialize())
    {
        LOG_ERROR("server.mwclass", "character service: account {} character {}: op 1's state read could not be set up", GetAccountId(), guid.GetCounter());
        RefuseMWCharacterService(request->op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the state read could not be set up");
        return;
    }
    sScriptMgr->OnMWCharacterServiceStateQuery(*stateHolder, guid);
    _mwServiceInFlight = true;
    AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(stateHolder)).AfterComplete([this, request](SQLQueryHolderBase const& baseHolder)
    {
        HandleMWCharacterServiceApply(request, static_cast<MWCharacterServiceStateHolder const&>(baseHolder));
    });
}

void WorldSession::HandleMWCharacterServiceApply(std::shared_ptr<MWCharacterServiceRequest> request, MWCharacterServiceStateHolder const& stateHolder)
{
    _mwServiceInFlight = false;

    ObjectGuid const guid = request->guid;
    uint8 const op = request->op;
    uint8 const type = request->type;
    bool const isRaceChange = type == MW_CHARACTER_SERVICE_RACE_CHANGE;
    bool const isSetUpWorld = type == MW_CHARACTER_SERVICE_SET_UP_WORLD;
    CharacterCreateInfo& info = request->info;
    MWCreateBlock& block = info.MWCreate;
    bool const raceChanged = request->raceChanged;
    bool const factionChange = request->factionChange;
    uint8 const storedRace = request->storedRace;
    uint8 const storedGender = request->storedGender;
    uint8 const storedClass = request->storedClass;
    uint32 const storedMap = request->storedMap;
    std::string const& knownTitlesStr = request->knownTitles;

    // The first read's busy and delete tests again: the world went on during the state read
    if (GetPlayer() || PlayerLoading() || ObjectAccessor::FindConnectedPlayer(guid) || sWorldSessionMgr->FindOfflineSessionForCharacterGUID(guid.GetCounter()))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_BUSY, "the character or the session went online during the state read");
        return;
    }
    CharacterCacheEntry const* cached = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!cached || cached->AccountId != GetAccountId())
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the character was deleted during the state read");
        return;
    }

    // The guard (mwReason 9): every guarded world's section must be built, so a client can never write defaults over a set-up world's values
    // (QG1: the reset pages prefill from these sections).  The sections are built exactly as op 0's (EQ's and RO's phase-2 reads run here too)
    {
        std::vector<MWStateSection> sections;
        std::vector<MWStateSection const*> kept;
        uint32 moduleLen = 0;
        CollectMWStateSections(GetAccountId(), stateHolder, guid, sections, kept, moduleLen);
        for (uint8 world : request->guardedWorlds)
        {
            uint8 const sectionId = GetMWStateSectionForWorld(world);
            bool found = false;
            for (MWStateSection const* section : kept)
                if (section->id == sectionId)
                    found = true;
            if (!found)
            {
                RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_STATE_UNAVAILABLE, Acore::StringFormat("the state of world {} (section {}) is unavailable",
                    uint32(world), uint32(sectionId)));
                return;
            }
        }
        LOG_DEBUG("server.mwclass", "character service: account {} character {}: op 1's state read: {} sections kept ({} module bytes), {} guarded worlds pass",
            GetAccountId(), guid.GetCounter(), uint32(kept.size()), moduleLen, uint32(request->guardedWorlds.size()));
    }

    // The modules, all or nothing (no blocking reads: Rev 1 note)
    std::string reason;
    if (!sScriptMgr->CanMWCharacterService(GetAccountId(), guid, type, info, reason))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MODULE, "a module refused: " + reason);
        return;
    }
    // 18.27b: with the stored state (a module's own rows of the state read)
    if (!sScriptMgr->CanMWCharacterServiceWithState(GetAccountId(), guid, type, info, stateHolder, reason))
    {
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_MODULE, "a module refused: " + reason);
        return;
    }

    // One transaction (4.1 step 4).  The look and the gender by the stock customize writer (CHAR_UPD_GENDER_AND_APPEARANCE); type 3 changes neither
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    ObjectGuid::LowType const lowGuid = guid.GetCounter();
    if (!isSetUpWorld)
    {
        CharacterCustomizeInfo customize;
        customize.Guid = guid;
        customize.Gender = info.Gender;
        customize.Skin = info.Skin;
        customize.Face = info.Face;
        customize.HairStyle = info.HairStyle;
        customize.HairColor = info.HairColor;
        customize.FacialHair = info.FacialHair;
        Player::Customize(&customize, trans);
    }

    // 18.27 1B: the race, then the stock conversion's writes (CharacterHandler.cpp, _AppendRaceFactionChange) in this transaction.  characters.class
    // keeps its value (Q-B1: the gate above keeps the pair loadable; 1C's landing seats the picks).  Q5: the saved position moves to the capital
    // only when saved in Azeroth, and Azeroth's position row becomes the capital either way; T1312: the items in its mails are converted
    if (raceChanged)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_CHAR_RACE);
        stmt->SetData(0, info.Race);
        stmt->SetData(1, lowGuid);
        trans->Append(stmt);

        CharacterFactionChangeInfo change;
        change.Guid = guid;
        change.Name = cached->Name;
        change.Gender = info.Gender;
        change.Race = info.Race;
        change.FactionChange = factionChange;
        MWRaceChangeOptions options;
        options.moveSavedPosition = MapWorlds::GetWorldOfMap(storedMap) == MW_WORLD_AZEROTH;
        options.resetAzerothPosition = true;
        options.convertMail = true;
        options.convertOwned = true;
        options.keepWithoutCounterpart = true;
        options.keepArenaTeams = sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_ARENA);
        _AppendRaceFactionChange(change, *cached, storedRace, storedClass, cached->Level, knownTitlesStr, trans, options);
    }

    // Each section-4 world: the new gender, set up; an existing row keeps its other flag bits.  A Race change's are as stored: nothing to write.
    // Type 3's one world was not set up when its rows were read; with no row then, a plain INSERT fails the transaction if one was made since
    std::string worldsText;
    for (MWCreateIdentity const& identity : block.identities)
    {
        if (isRaceChange)
            break;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(isSetUpWorld && !request->hasIdentityRow
            ? CHAR_INS_MW_CHARACTER_IDENTITY_SETUP : CHAR_UPS_MW_CHARACTER_IDENTITY_SETUP);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, identity.world);
        stmt->SetData(2, identity.gender);
        stmt->SetData(3, uint32(MW_IDENTITY_FLAG_SET_UP));
        trans->Append(stmt);
        worldsText += Acore::StringFormat("{}{}:{}", worldsText.empty() ? "" : " ", uint32(identity.world), GenderText(identity.gender));
    }

    // The service picks (sections 1 and 5), rewritten: 1C's landing seats them at the next login.  A Race change picks nothing, and an applied reset's
    // waiting picks stay.  Type 3 picks nothing either: its class is a held record, as a creation's
    if (!isRaceChange && !isSetUpWorld)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_SERVICE_PICKS);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    }
    std::string picksText;
    uint32 const now = uint32(GameTime::GetGameTime().count());
    for (MWCreateClass const& entry : block.classes)
    {
        if (isRaceChange || isSetUpWorld)
            break;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_SERVICE_PICK);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, entry.world);
        stmt->SetData(2, entry.classId);
        stmt->SetData(3, entry.slot);
        stmt->SetData(4, block.role);
        stmt->SetData(5, block.secondaryRole);
        stmt->SetData(6, block.alignment);
        stmt->SetData(7, now);
        trans->Append(stmt);
        picksText += Acore::StringFormat("{}({}, {}) slot {}", picksText.empty() ? "" : ", ", uint32(entry.world), entry.classId, uint32(entry.slot));
    }

    // T1362: the new world's class, as InitClassSetAtCreate's held one: level 1 and the creation's mark, so the first visit seats it.  A record the
    // character has keeps its level, its experience and its marks, and gets the creation's one only
    if (isSetUpWorld)
    {
        MWCreateClass const& chosen = block.classes.front();
        uint32 const classKey = request->heldClassKey.value_or(chosen.classId);
        CharacterDatabasePreparedStatement* stmt = nullptr;
        if (!request->heldClassKey)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, chosen.world);
            stmt->SetData(2, classKey);
            stmt->SetData(3, chosen.classId);
            stmt->SetData(4, uint8(1));
            stmt->SetData(5, now);
            trans->Append(stmt);
        }
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_FLAGS);
        stmt->SetData(0, uint32(request->heldClassKey ? MW_CHARACTER_CLASS_FLAG_CREATE_PICK : MW_CHARACTER_CLASS_FLAG_NATIVE | MW_CHARACTER_CLASS_FLAG_CREATE_PICK));
        stmt->SetData(1, lowGuid);
        stmt->SetData(2, chosen.world);
        stmt->SetData(3, classKey);
        trans->Append(stmt);
        // The remembered set of the world's place, as a Full reset's landing writes it (_AppendServicePickLanding): City of Heroes makes the class's hero from
        // it before the first visit, so its creator is fixed to the archetype chosen here (Lane Six's finding, 2026-12-24)
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_CHARACTER_WORLD_SET);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, MWWorlds::SetupKey(chosen.world));
        stmt->SetData(2, uint8(MAP_PLANE_PHYSICAL));
        stmt->SetData(3, chosen.world);
        stmt->SetData(4, classKey);
        stmt->SetData(5, uint8(MW_CLASS_WORLD_NONE));
        stmt->SetData(6, uint32(0));
        stmt->SetData(7, now);
        trans->Append(stmt);
        picksText = Acore::StringFormat("({}, {}) held, {}", uint32(chosen.world), chosen.classId, request->heldClassKey ? "its record kept" : "a new record");
    }

    sScriptMgr->OnMWCharacterService(guid, type, info, trans);
    sScriptMgr->OnMWCharacterServiceWithState(guid, type, info, stateHolder, trans);   // 18.27b

    // at_login: the service done; the achievement recheck and the resurrect as the stock faction change (relative updates, so a flag set
    // meanwhile is kept).  AT_LOGIN_RESURRECT: the login's LoadCorpse spawns the bones.  Type 3 has no flag and leaves the character as it stands
    if (!isSetUpWorld)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_REM_AT_LOGIN_FLAG);
        stmt->SetData(0, uint16(isRaceChange ? MW_AT_LOGIN_RACE_CHANGE : MW_AT_LOGIN_FULL_RESET));
        stmt->SetData(1, lowGuid);
        trans->Append(stmt);
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_ADD_AT_LOGIN_FLAG);
        stmt->SetData(0, uint16(AT_LOGIN_CHECK_ACHIEVS | AT_LOGIN_RESURRECT));
        stmt->SetData(1, lowGuid);
        trans->Append(stmt);
    }

    std::string const summary = Acore::StringFormat("role {} and {}, alignment {}, gender {} to {}, race {} to {}{}; worlds {}; picks {}", uint32(block.role),
        uint32(block.secondaryRole), uint32(block.alignment), GenderText(storedGender), GenderText(info.Gender), uint32(storedRace), uint32(info.Race),
        !raceChanged ? "" : factionChange ? " (a faction change)" : " (the same faction)", isRaceChange ? "kept" : worldsText, isRaceChange ? "none" : picksText);

    _mwServiceInFlight = true;
    if (isRaceChange || isSetUpWorld)
        _mwServiceCommitting = guid;
    AddTransactionCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete([this, guid, op, type, gender = info.Gender, race = info.Race, summary](bool success)
    {
        _mwServiceInFlight = false;
        _mwServiceCommitting.Clear();
        if (!success)
        {
            RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the transaction did not commit; nothing changed");
            return;
        }

        // The cache after the commit (Rev 1 note); UpdateCharacterData writes the name too, so the cached one is passed back
        if (CharacterCacheEntry const* cached = sCharacterCache->GetCharacterCacheByGuid(guid))
        {
            std::string const name = cached->Name;
            sCharacterCache->UpdateCharacterData(guid, name, gender, race);
        }

        SendMWCharacterServiceAnswer(op, guid, uint8(RESPONSE_SUCCESS), MW_CHARACTER_SERVICE_REASON_NONE);
        LOG_INFO("server.mwclass", "character service: account {} character {} {} applied ({})", GetAccountId(), guid.GetCounter(), ServiceName(type), summary);

        // The list again, as MW-DEVOPS's handoff asks for it (an announced session gets the framed list, now without the service's bit)
        if (!GetPlayer() && !PlayerLoading())
        {
            WorldPacket empty(CMSG_CHAR_ENUM, 0);
            HandleCharEnumOpcode(empty);
        }
    });
}

// MW-DEV 18.27 1D: op 0's read
bool MWCharacterServiceStateHolder::Initialize()
{
    SetSize(MAX_CORE_QUERY);
    _size = MAX_CORE_QUERY;
    bool res = true;
    static constexpr std::pair<CoreQuery, CharacterDatabaseStatements> queries[] =
    {
        { QUERY_INFO,       CHAR_SEL_MW_SERVICE_INFO },
        { QUERY_CHARACTER,  CHAR_SEL_MW_CHARACTER },
        { QUERY_IDENTITY,   CHAR_SEL_MW_CHARACTER_IDENTITIES },
        { QUERY_CLASS,      CHAR_SEL_MW_CHARACTER_CLASSES },
        { QUERY_PICKS,      CHAR_SEL_MW_SERVICE_PICKS },
        { QUERY_WORLD_SET,  CHAR_SEL_MW_CHARACTER_WORLD_SETS },
    };
    for (auto const& [index, statement] : queries)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, _guid.GetCounter());
        res &= SetPreparedQuery(index, stmt);
    }
    return res;
}

bool MWCharacterServiceStateHolder::AddModuleQuery(uint8 world, uint8 tag, CharacterDatabasePreparedStatement* stmt)
{
    if (!stmt)
        return false;
    uint16 const key = uint16((uint32(world) << 8) | tag);
    if (_moduleQueries.count(key))
    {
        LOG_ERROR("server.mwclass", "MWCharacterServiceStateHolder::AddModuleQuery: world {} tag {} added twice for character {}; the second is dropped",
            uint32(world), uint32(tag), _guid.GetCounter());
        delete stmt;
        return false;
    }
    SetSize(_size + 1);
    if (!SetPreparedQuery(_size, stmt))
    {
        delete stmt;
        return false;
    }
    _moduleQueries[key] = _size;
    ++_size;
    return true;
}

PreparedQueryResult MWCharacterServiceStateHolder::GetModuleResult(uint8 world, uint8 tag) const
{
    auto itr = _moduleQueries.find(uint16((uint32(world) << 8) | tag));
    if (itr == _moduleQueries.end())
        return PreparedQueryResult();
    return GetPreparedResult(itr->second);
}

// MW-DEV 18.27 1D: op 0's answer (PLAN-1827-1 Rev 1 section 3; BUILD-PLAN-1D).  A failed read (no character row: deleted, or the read failed)
// answers 0x70/8 with one ERROR line, never a part of the body (Lane Core N1)
void WorldSession::HandleMWCharacterServiceState(ObjectGuid guid, MWCharacterServiceStateHolder const& holder)
{
    _mwServiceInFlight = false;
    uint8 const op = MW_CHARACTER_SERVICE_OP_STATE;

    PreparedQueryResult infoResult = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_INFO);
    CharacterCacheEntry const* cached = sCharacterCache->GetCharacterCacheByGuid(guid);
    if (!infoResult || !cached || cached->AccountId != GetAccountId())
    {
        LOG_ERROR("server.mwclass", "character service: account {} character {}: the state read found no character row (deleted during the read, or the read failed)",
            GetAccountId(), guid.GetCounter());
        RefuseMWCharacterService(op, guid, MW_CHARACTER_SERVICE_REASON_DB_FAILURE, "the state read found no character row");
        return;
    }
    Field* fields = infoResult->Fetch();
    uint32 const atLoginFlags = fields[0].Get<uint16>();
    uint8 const storedGender = fields[2].Get<uint8>();
    uint32 const mapId = fields[6].Get<uint16>();
    uint8 const pendingType = (atLoginFlags & MW_AT_LOGIN_FULL_RESET) ? uint8(MW_CHARACTER_SERVICE_FULL_RESET)
        : (atLoginFlags & MW_AT_LOGIN_RACE_CHANGE) && IsMWRaceChangeOffered() ? uint8(MW_CHARACTER_SERVICE_RACE_CHANGE) : uint8(0);

    struct WorldState
    {
        bool hasIdentity = false;
        uint8 gender = 0;
        uint8 flags = 0;
        uint8 pickSlot = 0;
        uint16 pickClassId = 0;
        struct Held { uint32 key; uint16 classId; uint8 level; uint32 classFlags; };
        std::vector<Held> held;
    };
    std::map<uint8, WorldState> worlds;

    if (PreparedQueryResult identities = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_IDENTITY))
    {
        do
        {
            Field* row = identities->Fetch();
            WorldState& state = worlds[row[0].Get<uint8>()];
            state.hasIdentity = true;
            state.gender = row[1].Get<uint8>();
            state.flags = uint8(row[2].Get<uint32>() & 0xFF);
        } while (identities->NextRow());
    }
    if (PreparedQueryResult classes = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_CLASS))
    {
        do
        {
            Field* row = classes->Fetch();
            worlds[row[0].Get<uint8>()].held.push_back({ row[1].Get<uint32>(), row[2].Get<uint16>(), row[3].Get<uint8>(), row[5].Get<uint32>() });
        } while (classes->NextRow());
    }
    // A pair's key is the class id for WoW and EverQuest; for the others, the held record's (its class id), else the key itself
    auto classIdOf = [&worlds](uint8 world, uint32 key) -> uint16
    {
        auto itr = worlds.find(world);
        if (itr != worlds.end())
            for (WorldState::Held const& held : itr->second.held)
                if (held.key == key)
                    return held.classId;
        return uint16(key);
    };
    // Lane Core Q-D4: one pick per world.  A world is at most once in section 5 (MWCreateBlock.cpp, "world W is twice in section 5"), so the
    // prefill can only offer what the screens can send back: the first slot set wins, and the Primary is set first.  A world's other class
    // still shows in its held list
    auto setPick = [&worlds](uint8 world, uint8 slot, uint16 classId)
    {
        WorldState& state = worlds[world];
        if (!state.pickSlot)
        {
            state.pickSlot = slot;
            state.pickClassId = classId;
        }
    };

    uint8 role = MW_ROLE_UNSET, secondaryRole = MW_ROLE_UNSET, alignment = MW_ALIGNMENT_UNSET;
    uint8 primaryWorld = MW_CLASS_WORLD_NONE, secondaryWorld = MW_CLASS_WORLD_NONE;
    uint32 primaryKey = 0, secondaryKey = 0;
    if (PreparedQueryResult character = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_CHARACTER))
    {
        Field* row = character->Fetch();
        role = row[0].Get<uint8>();
        alignment = row[1].Get<uint8>();
        primaryWorld = row[2].Get<uint8>();
        primaryKey = row[3].Get<uint32>();
        secondaryWorld = row[4].Get<uint8>();
        secondaryKey = row[5].Get<uint32>();
        secondaryRole = row[8].Get<uint8>();
    }

    // MW-DEV 18.27 old profiles (PLAN-1827-OLD part B): a character from before the class system, not logged in since, has no records: its classes are read
    // from the old rows, for the pages only (its first login makes the records).  Azeroth: the class column, for a character with no class set; the other
    // worlds: their modules.  A world with a record is never touched, so a character with records is answered as before
    // Not for a waiting Race change (Lane UI's review): it opens no world and names stored classes only, so op 0 shows exactly what op 1 checks
    // (CheckRaceChangeLocks); a character with no stored roles needs a Full reset before it anyway
    std::vector<MWOldWorldClasses> oldClasses;
    bool const isOldRead = pendingType != MW_CHARACTER_SERVICE_RACE_CHANGE;
    if (isOldRead && !holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_CHARACTER))
    {
        MWOldWorldClasses azeroth;
        azeroth.world = MW_WORLD_AZEROTH;
        azeroth.pickSlot = 1;
        azeroth.pickClassId = fields[3].Get<uint8>();
        azeroth.held.push_back({ azeroth.pickClassId, cached->Level });
        oldClasses.push_back(azeroth);
    }
    if (isOldRead)
        sScriptMgr->OnMWCharacterServiceOldClasses(holder, guid, oldClasses);
    std::erase_if(oldClasses, [&worlds](MWOldWorldClasses const& old)
    {
        auto itr = worlds.find(old.world);
        return old.held.empty() || (itr != worlds.end() && !itr->second.held.empty());
    });
    for (MWOldWorldClasses const& old : oldClasses)
    {
        WorldState& state = worlds[old.world];
        for (MWOldWorldClasses::Held const& held : old.held)
            state.held.push_back({ held.classId, held.classId, held.level, 0 });
        // The pages open a world of its own (all but Azeroth and Norrath, which every character has) with what is stored only when it is set up; one with an
        // old class was played.  In the answer only: op 1 judges by the stored flag
        if (old.world != MW_WORLD_AZEROTH && old.world != MW_WORLD_NORRATH)
            state.flags |= MW_IDENTITY_FLAG_SET_UP;
        LOG_DEBUG("server.mwclass", "character service: account {} character {}: world {}'s {} classes are from the old rows (pick {} in slot {})", GetAccountId(),
            guid.GetCounter(), uint32(old.world), old.held.size(), old.pickClassId, uint32(old.pickSlot));
    }

    // The prefill (BUILD-PLAN-1D): (1) picks waiting (applied, not landed): they are the whole new setup, a world without one sends 0/0; else
    // (2) the seated pair, for the setup key stood on; (3) each other setup key's physical-plane remembered set (1C lands the picks of the places
    // not stood on there); (4) 1C-H: a set-up world still without one: the class picked for it at creation (its record's CREATE_PICK mark), slot 3 as
    // its picks send it: a world never visited has no remembered set; (5) 0/0
    PreparedQueryResult picks = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_PICKS);
    if (picks)
    {
        do
        {
            Field* row = picks->Fetch();
            setPick(row[0].Get<uint8>(), row[2].Get<uint8>(), row[1].Get<uint16>());
            // Piece 2: a Race change is locked to the waiting reset's roles and alignment (CheckRaceChangeLocks); a Full reset's answer keeps those in force.
            // T1362: with no service pending they are what a world is set up with (CheckSetUpWorld), for a character with a class set
            if (pendingType == MW_CHARACTER_SERVICE_RACE_CHANGE || (!pendingType && holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_CHARACTER)))
            {
                role = row[3].Get<uint8>();
                secondaryRole = row[4].Get<uint8>();
                alignment = row[5].Get<uint8>();
            }
        } while (picks->NextRow());
    }
    else
    {
        uint8 const standingKey = MWWorlds::SetupKey(MapWorlds::GetWorldOfMap(mapId));
        for (MWOldWorldClasses const& old : oldClasses)
            if (old.pickSlot && old.pickClassId)
                setPick(old.world, old.pickSlot, old.pickClassId);
        if (primaryWorld != MW_CLASS_WORLD_NONE)
            setPick(primaryWorld, 1, classIdOf(primaryWorld, primaryKey));
        if (secondaryWorld != MW_CLASS_WORLD_NONE)
            setPick(secondaryWorld, 2, classIdOf(secondaryWorld, secondaryKey));
        if (PreparedQueryResult sets = holder.GetPreparedResult(MWCharacterServiceStateHolder::QUERY_WORLD_SET))
        {
            do
            {
                Field* row = sets->Fetch();
                if (row[0].Get<uint8>() == standingKey || row[1].Get<uint8>() != MAP_PLANE_PHYSICAL)
                    continue;
                uint8 const setPrimaryWorld = row[2].Get<uint8>();
                uint8 const setSecondaryWorld = row[4].Get<uint8>();
                if (setPrimaryWorld != MW_CLASS_WORLD_NONE)
                    setPick(setPrimaryWorld, 1, classIdOf(setPrimaryWorld, row[3].Get<uint32>()));
                if (setSecondaryWorld != MW_CLASS_WORLD_NONE)
                    setPick(setSecondaryWorld, 2, classIdOf(setSecondaryWorld, row[5].Get<uint32>()));
            } while (sets->NextRow());
        }
        for (auto& [world, state] : worlds)
        {
            if (state.pickSlot || (state.flags & MW_IDENTITY_FLAG_SET_UP) == 0)
                continue;
            for (WorldState::Held const& held : state.held)
                if ((held.classFlags & MW_CHARACTER_CLASS_FLAG_CREATE_PICK) != 0)
                {
                    state.pickSlot = MW_CREATE_SLOT_HELD;
                    state.pickClassId = held.classId;
                    break;
                }
        }
    }

    // The modules' sections (the 18.27a2 seam), checked before anything is written (18.27b: the helper op 1's guard shares)
    std::vector<MWStateSection> sections;
    std::vector<MWStateSection const*> kept;
    uint32 moduleLen = 0;
    CollectMWStateSections(GetAccountId(), holder, guid, sections, kept, moduleLen);

    // closedNow: the closed-reasons mask (Lane Core Q-D1), only with the values in force: GetClassClosedReasons has no unset test of its own, so
    // the caller's (Player::ChangeClassMatrixAttributes, inForce) is applied here: nothing is closed (or mailed) while a value is unset
    bool const inForce = role != MW_ROLE_UNSET && secondaryRole != MW_ROLE_UNSET && alignment != MW_ALIGNMENT_UNSET;
    WorldPacket data(MSG_MW_CHARACTER_SERVICE, 64);
    data << uint8(MW_CHARACTER_SERVICE_VERSION);
    data << uint8(op);
    data << uint64(guid.GetRawValue());
    data << uint8(RESPONSE_SUCCESS);
    data << uint8(MW_CHARACTER_SERVICE_REASON_NONE);
    data << uint8(pendingType);
    data << uint8(role);
    data << uint8(secondaryRole);
    data << uint8(alignment);
    data << uint8(worlds.size());
    uint32 heldTotal = 0;
    for (auto const& [world, state] : worlds)
    {
        uint8 const gender = state.hasIdentity ? state.gender : storedGender;
        data << uint8(world);
        data << uint8(gender);
        data << uint8(state.flags);
        data << uint8(state.pickSlot);
        data << uint16(state.pickClassId);
        data << uint8(state.held.size());
        for (WorldState::Held const& held : state.held)
        {
            uint32 const closed = inForce ? sMWClassMgr->GetClassClosedReasons(MWClassId(world, held.classId), gender, alignment, role, secondaryRole) : 0;
            data << uint16(held.classId);
            data << uint8(held.level);
            data << uint8(closed);
        }
        heldTotal += uint32(state.held.size());
    }
    data << uint16(moduleLen);
    for (MWStateSection const* section : kept)
    {
        data << uint8(section->id);
        data << uint16(section->bytes.size());
        if (!section->bytes.empty())
            data.append(section->bytes.data(), section->bytes.size());
    }
    SendPacket(&data);
    LOG_INFO("server.mwclass", "character service: account {} character {} state answered (pending {}, {} worlds, {} held, {} picks waiting, {} module bytes)",
        GetAccountId(), guid.GetCounter(), uint32(pendingType), uint32(worlds.size()), heldTotal, picks ? "with" : "no", moduleLen);
}
