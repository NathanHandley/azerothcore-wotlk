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

// MW-DEV 18.15a: the framed character list (MWCharEnum.h has the wire)

#include "MWCharEnum.h"
#include "MWCharacterService.h"
#include "DBCStores.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "Player.h"
#include "Position.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "Tokenize.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>

bool MWEnumQueryHolder::Initialize()
{
    SetSize(MAX_CORE_QUERY);
    _size = MAX_CORE_QUERY;

    bool res = true;

    // The stock list's statement, exactly as HandleCharEnumOpcode's legacy path sends it
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(sWorld->getBoolConfig(CONFIG_DECLINED_NAMES_USED) ? CHAR_SEL_ENUM_DECLINED_NAME : CHAR_SEL_ENUM);
    stmt->SetData(0, PET_SAVE_AS_CURRENT);
    stmt->SetData(1, _accountId);
    res &= SetPreparedQuery(QUERY_STOCK, stmt);

    static constexpr std::pair<CoreQuery, CharacterDatabaseStatements> mwQueries[] =
    {
        { QUERY_CHARACTER,      CHAR_SEL_MW_ENUM_CHARACTER },
        { QUERY_IDENTITY,       CHAR_SEL_MW_ENUM_IDENTITY },
        { QUERY_WORLD_POSITION, CHAR_SEL_MW_ENUM_WORLD_POSITION },
        { QUERY_WORLD_SET,      CHAR_SEL_MW_ENUM_WORLD_SET },
        { QUERY_CLASS,          CHAR_SEL_MW_ENUM_CLASS },
    };
    for (auto const& [index, statement] : mwQueries)
    {
        stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, _accountId);
        res &= SetPreparedQuery(index, stmt);
    }

    return res;
}

bool MWEnumQueryHolder::AddModuleQuery(uint8 world, uint8 tag, CharacterDatabasePreparedStatement* stmt)
{
    if (!stmt)
        return false;
    uint16 const key = uint16((uint32(world) << 8) | tag);
    if (_moduleQueries.count(key))
    {
        LOG_ERROR("server.mwclass", "MWEnumQueryHolder::AddModuleQuery: world {} tag {} added twice for account {}; the second is dropped", uint32(world), uint32(tag), _accountId);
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

PreparedQueryResult MWEnumQueryHolder::GetModuleResult(uint8 world, uint8 tag) const
{
    auto itr = _moduleQueries.find(uint16((uint32(world) << 8) | tag));
    if (itr == _moduleQueries.end())
        return PreparedQueryResult();
    return GetPreparedResult(itr->second);
}

bool MWCharEnum::ReadAnnounce(WorldPacket& recvData, MWPlaySetBlock* playSet)
{
    bool announced = false;
    if (recvData.size() - recvData.rpos() >= sizeof(uint32))
    {
        uint32 announce = 0;
        recvData >> announce;
        announced = announce == MW_ENUM_ANNOUNCE_MAGIC;
    }
    // MW-DEV 18.30c: the play set block rides after the magic only (MWCharEnum.h)
    if (announced && playSet)
        *playSet = ReadPlaySetBlock(recvData);
    recvData.rfinish();
    return announced;
}

MWPlaySetBlock MWCharEnum::ReadPlaySetBlock(ByteBuffer& data)
{
    MWPlaySetBlock block;
    std::size_t const left = data.size() > data.rpos() ? data.size() - data.rpos() : 0;
    if (left == 0)
        return block;

    block.Result = MWPlaySetRead::Malformed;
    block.Version = data.read<uint8>();
    if (block.Version == 0)
    {
        block.Why = "block version 0";
        return block;
    }
    if (left < 2)
    {
        block.Why = Acore::StringFormat("block version {} with no N byte", uint32(block.Version));
        return block;
    }
    block.Count = data.read<uint8>();
    if (block.Count == 0 || block.Count > MW_PLAY_SET_MAX_BYTES)
    {
        block.Why = Acore::StringFormat("block version {} N {} (1-{})", uint32(block.Version), uint32(block.Count), uint32(MW_PLAY_SET_MAX_BYTES));
        return block;
    }
    if (left - 2 < block.Count)
    {
        block.Why = Acore::StringFormat("block version {} N {} with {} bytes after it", uint32(block.Version), uint32(block.Count), left - 2);
        return block;
    }

    // Worlds 0 to MAX_MW_WORLDS - 1 (two bytes) are kept; the bytes past them are read and dropped, as is anything after the N bytes (a later
    // version's fields)
    static_assert(MAX_MW_WORLDS <= 16, "the play set is held in a uint16");
    uint16 sent = 0;
    for (uint8 i = 0; i < block.Count; ++i)
    {
        uint8 const bits = data.read<uint8>();
        if (i * 8u < MAX_MW_WORLDS)
            sent |= uint16(uint32(bits) << (i * 8u));
    }
    block.Result = MWPlaySetRead::Set;
    block.SentMask = sent;
    block.Mask = sent | MW_PLAY_SET_FORCED_MASK;   // Nathan Q56: Azeroth and Norrath are always played
    return block;
}

bool MWCharEnum::QueueFramedList(WorldSession* session)
{
    std::shared_ptr<MWEnumQueryHolder> holder = std::make_shared<MWEnumQueryHolder>(session->GetAccountId());
    if (!holder->Initialize())
    {
        LOG_ERROR("server.mwclass", "enum: account {}: the framed list's reads could not be set up; the legacy list is sent", session->GetAccountId());
        return false;
    }
    sScriptMgr->OnPlayerCharEnumLooksQuery(*holder);
    // The callback lives in the session's holder processor: it dies with the session (as the login's LoginQueryHolder)
    session->AddQueryHolderCallback(CharacterDatabase.DelayQueryHolder(holder)).AfterComplete([session](SQLQueryHolderBase const& baseHolder)
    {
        MWEnumQueryHolder const& mwHolder = static_cast<MWEnumQueryHolder const&>(baseHolder);
        session->HandleCharEnum(mwHolder.GetPreparedResult(MWEnumQueryHolder::QUERY_STOCK), &mwHolder);
    });
    return true;
}

uint8 MWCharEnum::IdentityReason(bool isSavedWorld, bool moves, bool hasHandler, bool played, bool servicePending, bool ghost, bool onTransport, bool hasClassForWorld)
{
    if (isSavedWorld)
        return hasHandler ? MW_LOGIN_IDENTITY_OK : MW_LOGIN_IDENTITY_NOT_PLAYED;
    if (!played)
        return MW_LOGIN_IDENTITY_NOT_PLAYED;
    if (servicePending)
        return MW_LOGIN_IDENTITY_SERVICE_PENDING;
    if (moves && ghost)                 // Only a login that moves the character (LoginMoves): the saved world's sibling enters the same spot
        return MW_LOGIN_IDENTITY_DEAD;
    if (moves && onTransport)
        return MW_LOGIN_IDENTITY_ON_TRANSPORT;
    if (!hasClassForWorld)
        return MW_LOGIN_IDENTITY_NO_CLASS;
    return MW_LOGIN_IDENTITY_OK;
}

namespace
{
    struct CharRow
    {
        uint32 Map = 0;
        uint16 Zone = 0;
        uint8 Level = 0;
        uint8 Gender = 0;
        uint32 PlayerFlags = 0;
        uint32 AtLogin = 0;
        int32 TransGuid = 0;
        std::string TaxiPath;
        bool HasLivePair = false;
        uint8 PrimaryWorld = MW_ENUM_NO_WORLD;
        uint32 PrimaryKey = 0;
        uint8 SecondaryWorld = MW_ENUM_NO_WORLD;
        uint32 SecondaryKey = 0;
        uint8 LastWorld = MW_LAST_WORLD_UNKNOWN;
        bool HasEntryPoint = false;
        uint32 EntryPointMap = 0;
        bool HasHomebind = false;
        uint32 HomebindMap = 0;
        float HomebindX = 0.0f;
        float HomebindY = 0.0f;
        float HomebindZ = 0.0f;
    };

    struct IdentityRow
    {
        uint8 Gender = 0;
        uint32 Flags = 0;
    };

    struct PositionRow
    {
        uint32 Map = 0;         // The true id (data id + plane * MAP_ASTRAL_ID_OFFSET)
        uint8 Plane = 0;
        uint16 Zone = 0;
        uint32 UpdatedAt = 0;
    };

    struct PairRow
    {
        uint8 PrimaryWorld = MW_ENUM_NO_WORLD;
        uint32 PrimaryKey = 0;
        uint8 SecondaryWorld = MW_ENUM_NO_WORLD;
        uint32 SecondaryKey = 0;
    };

    struct ClassRow
    {
        uint16 ClassId = 0;
        uint8 Level = 0;
    };

    // Where a login as a world enters and what it seats there (see makePlace in AppendBlock)
    struct Place
    {
        uint8 World = 0;                // The world whose rows (and rule) the place is: the saved world, or the row's world
        bool HasSpot = false;
        uint32 MapId = MW_ENUM_NO_MAP;
        uint32 ZoneId = 0;
        uint8 Plane = MAP_PLANE_PHYSICAL;
        bool HasPair = false;
        PairRow Pair;
        uint16 PrimaryClassId = 0;
        uint8 PrimaryLevel = 0;
        uint16 SecondaryClassId = 0;
        bool HasClassForWorld = true;
    };

    // One identity entry before it is written: the fields in wire order, and its look (null: lookLen 0)
    struct Entry
    {
        uint8 World = 0;
        uint8 IdFlags = 0;
        uint8 Gender = 0;
        uint8 Reason = 0;
        PairRow Pair;
        uint16 PrimaryClassId = 0;
        uint8 PrimaryLevel = 0;
        uint16 SecondaryClassId = 0;
        uint32 MapId = MW_ENUM_NO_MAP;
        uint32 ZoneId = 0;
        std::vector<uint8> const* Look = nullptr;
    };

    uint64 ClassKey(uint8 world, uint32 classKey) { return (uint64(world) << 32) | classKey; }

    // The map a plain login enters, as Player::LoadFromDB decides it before its fix-ups (PlayerStorage.cpp, "init saved position"): a
    // battleground or arena save goes to its entry point (or the homebind), a flight to its last node (PLAN Rev 1 M4), an unknown map to the
    // homebind.  Not mirrored (rare, a corrupt row): invalid coordinates (LoadFromDB: the homebind) and the dungeon difficulty fix-up (the
    // entrance or the homebind); the list can then name the saved world wrong for that one character until its next save
    uint32 SavedMap(CharRow const& row, bool& isBattleground)
    {
        isBattleground = false;
        MapEntry const* mapEntry = sMapStore.LookupEntry(row.Map);
        if (!mapEntry)
            return row.HasHomebind ? row.HomebindMap : row.Map;
        if (mapEntry->IsBattlegroundOrArena())
        {
            isBattleground = true;
            if (row.HasEntryPoint && row.EntryPointMap != MAPID_INVALID)
                return row.EntryPointMap;
            return row.HasHomebind ? row.HomebindMap : row.Map;
        }
        if (row.TransGuid == 0 && !row.TaxiPath.empty())
        {
            std::vector<std::string_view> tokens = Acore::Tokenize(row.TaxiPath, ' ', false);
            if (tokens.size() >= 2)     // the flight master's faction, then the nodes
                if (Optional<uint32> node = Acore::StringTo<uint32>(tokens.back()))
                    if (TaxiNodesEntry const* nodeEntry = sTaxiNodesStore.LookupEntry(*node))
                        return nodeEntry->map_id;
        }
        return row.Map;
    }

    std::size_t EntryBytes(Entry const& entry) { return sizeof(uint16) + MW_ENUM_ENTRY_FIXED_BYTES + (entry.Look ? entry.Look->size() : 0); }
}

void MWCharEnum::AppendBlock(WorldSession const& session, MWEnumQueryHolder const& holder, std::vector<ObjectGuid> const& guids, WorldPacket& data,
    std::unordered_map<ObjectGuid::LowType, MWEnumCharacterCache>& cache)
{
    uint32 const accountId = holder.GetAccountId();

    // The legacy blob (PLAN Rev 1 M5): what OnPlayerCharEnum appends to the finished stock list, cut back out and carried verbatim in the frame
    std::size_t const stockSize = data.size();
    sScriptMgr->OnPlayerCharEnum(guids, data);
    std::vector<uint8> legacy;
    if (data.size() > stockSize)
    {
        legacy.assign(data.contents() + stockSize, data.contents() + data.size());
        data.resize(stockSize);
    }

    // The reads, by guid low.  Column types are the tables' own (Lane Core's rev_1797050000000000000 for identity, position and last_world)
    std::unordered_map<uint32, CharRow> chars;
    if (PreparedQueryResult result = holder.GetPreparedResult(MWEnumQueryHolder::QUERY_CHARACTER))
    {
        do
        {
            Field* fields = result->Fetch();
            CharRow& row = chars[fields[0].Get<uint32>()];
            row.Map = fields[1].Get<uint16>();
            row.Zone = fields[2].Get<uint16>();
            row.Level = fields[3].Get<uint8>();
            row.Gender = fields[4].Get<uint8>();
            row.PlayerFlags = fields[5].Get<uint32>();
            row.AtLogin = fields[6].Get<uint16>();
            row.TransGuid = fields[7].Get<int32>();
            row.TaxiPath = fields[8].IsNull() ? std::string() : fields[8].Get<std::string>();
            row.HasLivePair = !fields[9].IsNull();
            if (row.HasLivePair)
            {
                row.PrimaryWorld = fields[9].Get<uint8>();
                row.PrimaryKey = fields[10].Get<uint32>();
                row.SecondaryWorld = fields[11].Get<uint8>();
                row.SecondaryKey = fields[12].Get<uint32>();
                row.LastWorld = fields[13].Get<uint8>();
            }
            row.HasEntryPoint = !fields[14].IsNull();
            row.EntryPointMap = row.HasEntryPoint ? fields[14].Get<uint32>() : 0;
            row.HasHomebind = !fields[15].IsNull();
            row.HomebindMap = row.HasHomebind ? fields[15].Get<uint16>() : 0;
            if (row.HasHomebind)
            {
                row.HomebindX = fields[16].Get<float>();
                row.HomebindY = fields[17].Get<float>();
                row.HomebindZ = fields[18].Get<float>();
            }
        } while (result->NextRow());
    }

    std::unordered_map<uint32, std::map<uint8, IdentityRow>> identities;
    if (PreparedQueryResult result = holder.GetPreparedResult(MWEnumQueryHolder::QUERY_IDENTITY))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[1].Get<uint8>();
            if (world >= MW_IDENTITY_WORLDS)
                continue;
            IdentityRow& row = identities[fields[0].Get<uint32>()][world];
            row.Gender = fields[2].Get<uint8>();
            row.Flags = fields[3].Get<uint32>();
        } while (result->NextRow());
    }

    // Per world the newest row of its subs (Primal Earth's sides: the newer is the one played, Lane CoH C1); the statement orders by updated_at
    // then sub, so a later row wins and a tie goes to the higher sub.  The sub is not on the wire
    std::unordered_map<uint32, std::map<uint8, PositionRow>> positions;
    if (PreparedQueryResult result = holder.GetPreparedResult(MWEnumQueryHolder::QUERY_WORLD_POSITION))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[1].Get<uint8>();
            if (world >= MW_IDENTITY_WORLDS)
                continue;
            PositionRow& row = positions[fields[0].Get<uint32>()][world];
            row.Plane = fields[4].Get<uint8>();
            row.Map = uint32(fields[3].Get<uint16>()) + uint32(row.Plane) * MAP_ASTRAL_ID_OFFSET;
            row.Zone = fields[5].Get<uint16>();
            row.UpdatedAt = fields[6].Get<uint32>();
        } while (result->NextRow());
    }

    std::unordered_map<uint32, std::map<uint16, PairRow>> pairs;     // (world << 8 | plane)
    if (PreparedQueryResult result = holder.GetPreparedResult(MWEnumQueryHolder::QUERY_WORLD_SET))
    {
        do
        {
            Field* fields = result->Fetch();
            PairRow& row = pairs[fields[0].Get<uint32>()][uint16((uint32(fields[1].Get<uint8>()) << 8) | fields[2].Get<uint8>())];
            row.PrimaryWorld = fields[3].Get<uint8>();
            row.PrimaryKey = fields[4].Get<uint32>();
            row.SecondaryWorld = fields[5].Get<uint8>();
            row.SecondaryKey = fields[6].Get<uint32>();
        } while (result->NextRow());
    }

    std::unordered_map<uint32, std::unordered_map<uint64, ClassRow>> classes;
    if (PreparedQueryResult result = holder.GetPreparedResult(MWEnumQueryHolder::QUERY_CLASS))
    {
        do
        {
            Field* fields = result->Fetch();
            ClassRow& row = classes[fields[0].Get<uint32>()][ClassKey(fields[1].Get<uint8>(), fields[2].Get<uint32>())];
            row.ClassId = fields[3].Get<uint16>();
            row.Level = fields[4].Get<uint8>();
        } while (result->NextRow());
    }

    // Phase 2 of the look seam
    MWEnumLooks looks;
    sScriptMgr->OnPlayerCharEnumLooks(holder, guids, looks);

    // Asked once per list: the session's answer does not change between characters (18.30c: WorldSession::PlaysWorld, the account's answer
    // narrowed by the session's play set)
    bool played[MW_IDENTITY_WORLDS];
    bool hasHandler[MW_IDENTITY_WORLDS];
    for (uint8 world = 0; world < MW_IDENTITY_WORLDS; ++world)
    {
        played[world] = session.PlaysWorld(world);
        hasHandler[world] = world == MW_WORLD_AZEROTH || sMWClassMgr->GetWorldHandler(world) != nullptr;
    }

    // The frame
    data << uint32(MW_ENUM_ANNOUNCE_MAGIC);
    std::size_t const blockLenPos = data.wpos();
    data << uint32(0);
    data << uint8(MW_ENUM_BLOCK_VERSION);
    data << uint8(MW_ENUM_FEATURE_LOGIN_IDENTITY);      // features: MSG_MW_LOGIN_IDENTITY is answered (MW-DEV 18.19a, MWLoginIdentity.h)
    data << uint8(guids.size());
    data << uint32(legacy.size());
    if (!legacy.empty())
        data.append(legacy.data(), legacy.size());

    // Lane Core classset31 step C (reason 8 with no pair): whether a Primary mask holds an offered class of the registry.  Asked per place; the
    // answer of a mask is kept for the list (the registry does not change while it is built)
    std::map<uint32, bool> offeredByMask;
    auto maskOffersClass = [&offeredByMask](uint32 mask)
    {
        if (auto itr = offeredByMask.find(mask); itr != offeredByMask.end())
            return itr->second;
        bool offers = false;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            if (cls.world < 32 && (mask & (1u << cls.world)) != 0 && sMWClassMgr->IsClassOffered(cls))
            {
                offers = true;
                break;
            }
        offeredByMask[mask] = offers;
        return offers;
    };

    uint32 identityTotal = 0;
    uint32 droppedLooks = 0;
    for (ObjectGuid const& guid : guids)
    {
        uint32 const guidLow = guid.GetCounter();
        auto charItr = chars.find(guidLow);
        if (charItr == chars.end())
        {
            // Only a race between the holder's statements (a create or delete in between: they are not one transaction).  Framed with no
            // identity rather than from defaults; not in the cache, so 18.19 answers it as unlisted until the next list
            LOG_WARN("server.mwclass", "enum: account {} character {}: in the stock list but not in the MW read; framed with no identity", accountId, guidLow);
            data << uint16(MW_ENUM_RECORD_FIXED_BYTES);
            data << uint32(guidLow);
            data << uint8(0);
            data << uint8(MW_ENUM_NO_WORLD);
            data << uint8(MW_ENUM_NO_WORLD);
            data << uint8(0);
            continue;
        }
        CharRow const& charRow = charItr->second;

        // The saved world is where a plain login enters: the world of the map LoadFromDB would pick.  last_world (18.14: every save, every far
        // teleport) normally names the same world; when it does not (a crash between a far teleport's write and the next save), the map wins
        bool isBattleground = false;
        uint32 const savedMap = SavedMap(charRow, isBattleground);
        uint8 const savedWorld = MapWorlds::GetWorldOfMap(savedMap);
        uint8 const lastWorld = charRow.LastWorld < MW_IDENTITY_WORLDS ? charRow.LastWorld : MW_ENUM_NO_WORLD;
        if (lastWorld != MW_ENUM_NO_WORLD && lastWorld != savedWorld)
            LOG_DEBUG("server.mwclass", "enum: account {} character {}: last_world {} but a plain login enters map {} of world {}; the saved world is {}",
                accountId, guidLow, uint32(lastWorld), savedMap, uint32(savedWorld), uint32(savedWorld));

        bool const ghost = (charRow.PlayerFlags & PLAYER_FLAGS_GHOST) != 0;
        bool const servicePending = (charRow.AtLogin & MW_ENUM_SERVICE_PENDING_MASK) != 0;
        bool const onTransport = !isBattleground && charRow.TransGuid != 0;     // LoadFromDB tests the battleground first
        uint8 charFlags = 0;
        if (ghost)
            charFlags |= MW_ENUM_CHAR_GHOST;
        if (charRow.AtLogin & MW_AT_LOGIN_FULL_RESET)     // MW-DEV 18.27 1A
            charFlags |= MW_ENUM_CHAR_FULL_RESET;
        if ((charRow.AtLogin & MW_AT_LOGIN_RACE_CHANGE) && IsMWRaceChangeOffered())     // MW-DEV 18.27 piece 2
            charFlags |= MW_ENUM_CHAR_RACE_CHANGE;

        std::map<uint8, IdentityRow> const* charIdentities = nullptr;
        if (auto itr = identities.find(guidLow); itr != identities.end())
            charIdentities = &itr->second;
        std::map<uint8, PositionRow> const* charPositions = nullptr;
        if (auto itr = positions.find(guidLow); itr != positions.end())
            charPositions = &itr->second;
        std::map<uint16, PairRow> const* charPairs = nullptr;
        if (auto itr = pairs.find(guidLow); itr != pairs.end())
            charPairs = &itr->second;
        std::unordered_map<uint64, ClassRow> const* charClasses = nullptr;
        if (auto itr = classes.find(guidLow); itr != classes.end())
            charClasses = &itr->second;
        std::map<uint8, std::vector<uint8>> const* charLooks = nullptr;
        if (auto itr = looks.find(guidLow); itr != looks.end())
            charLooks = &itr->second;

        // A place: the spot a login as a world enters (map, zone) and the class pair seated there, with the reason 8 test.  The saved world's is
        // the plain login's (characters, corrected as LoadFromDB would, and the live pair); another world's is 18.14's row of a world and the
        // 10.11 remembered pair at (that row's world, its plane; 0 without a row).  No row: the world's start (no spot)
        auto makePlace = [&](uint8 placeWorld, bool isSavedPlace, PositionRow const* row) -> Place
        {
            Place place;
            place.World = placeWorld;
            if (isSavedPlace)
            {
                place.HasSpot = true;
                place.MapId = savedMap;
                place.ZoneId = savedMap == charRow.Map ? charRow.Zone : 0;
                place.Plane = MapWorlds::GetPlaneOfMap(savedMap);
                // Lane Core classset31 step C (first-visit design 4.5): the live pair is shown only when it fits the saved place's rule.  A save
                // made before the first-visit seat (a crash between the arrival and the repair) shows no pair, never a WoW class on a Midgard card
                bool livePairFits = false;
                if (charRow.HasLivePair && charRow.PrimaryWorld != MW_ENUM_NO_WORLD)
                {
                    MWClassId const livePrimary(charRow.PrimaryWorld, uint16(charRow.PrimaryKey));
                    MWClassId const liveSecondary = charRow.SecondaryWorld != MW_ENUM_NO_WORLD ? MWClassId(charRow.SecondaryWorld, uint16(charRow.SecondaryKey)) : MWClassId();
                    livePairFits = Player::DoesClassPairFitPlace(livePrimary, liveSecondary, placeWorld, place.Plane);
                    if (!livePairFits)
                        LOG_DEBUG("server.mwclass", "enum: account {} character {}: the live pair ({}, {}) / ({}, {}) does not fit the saved place (world {}, plane {}); listed with no pair",
                            accountId, guidLow, uint32(charRow.PrimaryWorld), charRow.PrimaryKey, uint32(charRow.SecondaryWorld), charRow.SecondaryKey, uint32(placeWorld), uint32(place.Plane));
                }
                if (livePairFits)
                {
                    place.HasPair = true;
                    place.Pair.PrimaryWorld = charRow.PrimaryWorld;
                    place.Pair.PrimaryKey = charRow.PrimaryKey;
                    place.Pair.SecondaryWorld = charRow.SecondaryWorld;
                    place.Pair.SecondaryKey = charRow.SecondaryKey;
                }
            }
            else
            {
                if (row)
                {
                    place.HasSpot = true;
                    place.MapId = row->Map;
                    place.ZoneId = row->Zone;
                    place.Plane = row->Plane;
                }
                // Lane Core classset31 step C (first-visit design 4.4): the pair of the place's setup key (MWWorlds::SetupKey: Norrath reads Azeroth's).
                // A row written under Norrath before step C is read only when its key has none, as Player::_LoadClassWorldSets folds it
                if (charPairs)
                {
                    uint8 const setupKey = MWWorlds::SetupKey(placeWorld);
                    auto itr = charPairs->find(uint16((uint32(setupKey) << 8) | place.Plane));
                    if (itr == charPairs->end() && setupKey == MW_WORLD_AZEROTH)
                        itr = charPairs->find(uint16((uint32(MW_WORLD_NORRATH) << 8) | place.Plane));
                    if (itr != charPairs->end() && itr->second.PrimaryWorld != MW_ENUM_NO_WORLD)
                    {
                        place.HasPair = true;
                        place.Pair = itr->second;
                    }
                }
            }

            if (place.HasPair)
            {
                place.PrimaryClassId = uint16(place.Pair.PrimaryKey);       // The key is the class id (10.11); the record says it when there is one
                if (charClasses)
                    if (auto itr = charClasses->find(ClassKey(place.Pair.PrimaryWorld, place.Pair.PrimaryKey)); itr != charClasses->end())
                    {
                        place.PrimaryClassId = itr->second.ClassId;
                        place.PrimaryLevel = itr->second.Level;
                    }
                if (isSavedPlace)
                    place.PrimaryLevel = charRow.Level;                     // The live Primary's level is the character's
                if (place.Pair.SecondaryWorld != MW_ENUM_NO_WORLD)
                {
                    place.SecondaryClassId = uint16(place.Pair.SecondaryKey);
                    if (charClasses)
                        if (auto itr = charClasses->find(ClassKey(place.Pair.SecondaryWorld, place.Pair.SecondaryKey)); itr != charClasses->end())
                            place.SecondaryClassId = itr->second.ClassId;
                }
            }

            // Reason 8: the place's rule (its world at its plane, else the physical rule; no rule binds nobody) must let a class be the Primary.
            // With a pair, that pair's Primary (so Azeroth and Norrath, which share the pair, agree).  Without one (Lane Core classset31 step C,
            // first-visit design 4.5): the world offers a class, that is an offered class of the registry is in the rule's Primary mask, so a first
            // visit can happen through the list (the login arrives unfit and the arrival repair's step (c) seats the first allowed Primary).  The
            // list cannot see the roles and alignment closures or the handler's map check: those end in step (d) at the arrival, as before
            MWWorldRule rule;
            if (sMWClassMgr->GetWorldRule(placeWorld, place.Plane, rule) || sMWClassMgr->GetWorldRule(placeWorld, MAP_PLANE_PHYSICAL, rule))
            {
                auto fits = [&rule](uint8 classWorld) { return classWorld < 32 && (rule.PrimaryWorldMask & (1u << classWorld)) != 0; };
                if (place.HasPair)
                    place.HasClassForWorld = fits(place.Pair.PrimaryWorld);
                else
                    place.HasClassForWorld = maskOffersClass(rule.PrimaryWorldMask);
            }
            return place;
        };
        auto placeOf = [&](uint8 world) -> Place
        {
            PositionRow const* row = nullptr;
            if (world != savedWorld && charPositions)
                if (auto itr = charPositions->find(world); itr != charPositions->end())
                    row = &itr->second;
            return makePlace(world, world == savedWorld, row);
        };
        // Azeroth's and Norrath's one place (Nathan O-291): the saved place when the saved world is one of them; else the newer of their two
        // 18.14 rows (a tie: the later world of SHARED_PLACE_WORLDS), with the pair remembered for that row's world and plane; no row: the start
        Place sharedPlace;
        if (MWCharEnum::SharesPlace(savedWorld))
            sharedPlace = makePlace(savedWorld, true, nullptr);
        else
        {
            uint8 newestWorld = MWCharEnum::SHARED_PLACE_WORLDS[0];
            PositionRow const* newest = nullptr;
            if (charPositions)
                for (uint8 shared : MWCharEnum::SHARED_PLACE_WORLDS)
                    if (auto itr = charPositions->find(shared); itr != charPositions->end() && (!newest || itr->second.UpdatedAt >= newest->UpdatedAt))
                    {
                        newest = &itr->second;
                        newestWorld = shared;
                    }
            sharedPlace = makePlace(newestWorld, false, newest);
        }

        // The listed worlds (PLAN section 2.1 with Lane Core's offline rule): Azeroth always; the saved world always (with no handler it is
        // reason 3, unavailable, still marked saved); another world when its identity row has the set-up bit and its class handler is
        // registered (its module is loaded)
        std::vector<Entry> entries;
        for (uint8 world = 0; world < MW_IDENTITY_WORLDS; ++world)
        {
            bool const isSaved = world == savedWorld;
            bool isListed = world == MW_WORLD_AZEROTH || isSaved;
            if (!isListed && hasHandler[world] && charIdentities)
                if (auto itr = charIdentities->find(world); itr != charIdentities->end())
                    isListed = (itr->second.Flags & MW_IDENTITY_FLAG_SET_UP) != 0;
            if (!isListed)
                continue;

            Entry entry;
            entry.World = world;
            if (isSaved)
                entry.IdFlags |= MW_ENUM_ID_SAVED_WORLD;
            if (!played[world])
                entry.IdFlags |= MW_ENUM_ID_NOT_PLAYED;

            entry.Gender = charRow.Gender;      // No row: the native gender (Lane Core's offline rule)
            if (charIdentities)
                if (auto itr = charIdentities->find(world); itr != charIdentities->end())
                    entry.Gender = itr->second.Gender;

            // The place (spot and pair) of this entry: its own world's, or the shared one of Azeroth and Norrath (MWCharEnum::SharesPlace)
            Place const& place = MWCharEnum::SharesPlace(world) ? sharedPlace : placeOf(world);
            if (place.HasSpot)
            {
                // MW-DEV A1b fix batch, UNTIL A2 (MWAstralClientGuard): a twin id is listed as its data map, as the login folds it
                entry.MapId = MWAstralClientGuard() && MapWorlds::IsAstralMap(place.MapId) ? MapWorlds::GetDataMapId(place.MapId) : place.MapId;
                entry.ZoneId = place.ZoneId;
                entry.IdFlags |= MW_ENUM_ID_HAS_POSITION;
            }
            if (place.HasPair)
            {
                entry.Pair = place.Pair;
                entry.PrimaryClassId = place.PrimaryClassId;
                entry.PrimaryLevel = place.PrimaryLevel;
                entry.SecondaryClassId = place.SecondaryClassId;
                entry.IdFlags |= MW_ENUM_ID_HAS_PAIR;
            }
            bool const hasClassForWorld = place.HasClassForWorld;

            entry.Reason = MWCharEnum::IdentityReason(isSaved, MWCharEnum::LoginMoves(world, savedWorld), hasHandler[world], played[world], servicePending, ghost, onTransport, hasClassForWorld);
            if (entry.Reason == MW_LOGIN_IDENTITY_OK)
                entry.IdFlags |= MW_ENUM_ID_LOGINABLE;

            if (charLooks)
                if (auto itr = charLooks->find(world); itr != charLooks->end() && !itr->second.empty())
                {
                    if (MW_ENUM_ENTRY_FIXED_BYTES + itr->second.size() <= 0xFFFFu)     // entryLen (u16) counts the bytes after itself
                        entry.Look = &itr->second;
                    else
                    {
                        ++droppedLooks;
                        LOG_WARN("server.mwclass", "enum: account {} character {} world {}: a {}-byte look does not fit an entry; dropped", accountId, guidLow, uint32(world), itr->second.size());
                    }
                }

            entries.push_back(entry);
        }

        // Looks for a world not listed are dropped (counted for the log)
        if (charLooks)
            for (auto const& [lookWorld, lookBytes] : *charLooks)
                if (!lookBytes.empty() && std::none_of(entries.begin(), entries.end(), [w = lookWorld](Entry const& e) { return e.World == w; }))
                    ++droppedLooks;

        // charLen is a u16 (C2): a record that would pass it goes out with every look of this character emptied, the rest of the frame kept
        std::size_t recordBytes = MW_ENUM_RECORD_FIXED_BYTES;
        for (Entry const& entry : entries)
            recordBytes += EntryBytes(entry);
        if (recordBytes > 0xFFFFu)
        {
            uint32 emptied = 0;
            for (Entry& entry : entries)
                if (entry.Look)
                {
                    entry.Look = nullptr;
                    ++emptied;
                }
            droppedLooks += emptied;
            LOG_WARN("server.mwclass", "enum: account {} character {}: the record would be {} bytes, past the u16 charLen; its {} looks are sent empty",
                accountId, guidLow, recordBytes, emptied);
            recordBytes = MW_ENUM_RECORD_FIXED_BYTES;
            for (Entry const& entry : entries)
                recordBytes += EntryBytes(entry);
        }

        MWEnumCharacterCache& cached = cache[guidLow];
        cached.SavedWorld = savedWorld;
        cached.HasHomebind = charRow.HasHomebind;
        cached.HomebindMap = charRow.HomebindMap;
        cached.HomebindX = charRow.HomebindX;
        cached.HomebindY = charRow.HomebindY;
        cached.HomebindZ = charRow.HomebindZ;

        data << uint16(recordBytes);
        data << uint32(guidLow);
        data << uint8(charFlags);
        data << uint8(lastWorld);
        data << uint8(savedWorld);
        data << uint8(entries.size());
        for (Entry const& entry : entries)
        {
            uint16 const lookLen = uint16(entry.Look ? entry.Look->size() : 0);
            data << uint16(EntryBytes(entry) - sizeof(uint16));
            data << uint8(entry.World);
            data << uint8(entry.IdFlags);
            data << uint8(entry.Gender);
            data << uint8(entry.Reason);
            data << uint8(entry.Pair.PrimaryWorld);
            data << uint16(entry.PrimaryClassId);
            data << uint8(entry.PrimaryLevel);
            data << uint8(entry.Pair.SecondaryWorld);
            data << uint16(entry.SecondaryClassId);
            data << uint32(entry.MapId);
            data << uint32(entry.ZoneId);
            data << uint16(lookLen);
            if (lookLen)
                data.append(entry.Look->data(), lookLen);
            cached.ReasonByWorld[entry.World] = entry.Reason;
            if (entry.IdFlags & MW_ENUM_ID_HAS_POSITION)
                cached.SpotWorldMask |= uint16(1u << entry.World);     // 0x570's reason 7 asks the world start only without a spot (18.19 review S3c)
            ++identityTotal;

            LOG_DEBUG("server.mwclass", "enum: account {} character {} world {}: idFlags 0x{:02X} reason {} gender {} map {} zone {} pair {}:{}/{}:{} level {} look {} (saved {}, last {})",
                accountId, guidLow, uint32(entry.World), uint32(entry.IdFlags), uint32(entry.Reason), uint32(entry.Gender),
                entry.MapId == MW_ENUM_NO_MAP ? int64(-1) : int64(entry.MapId), entry.ZoneId, uint32(entry.Pair.PrimaryWorld), entry.PrimaryClassId,
                uint32(entry.Pair.SecondaryWorld), entry.SecondaryClassId, uint32(entry.PrimaryLevel), uint32(lookLen), uint32(savedWorld), uint32(lastWorld));
        }
        LOG_DEBUG("server.mwclass", "enum: account {} character {}: charFlags 0x{:02X} lastWorld {} savedWorld {} identities {} record {} bytes",
            accountId, guidLow, uint32(charFlags), uint32(lastWorld), uint32(savedWorld), entries.size(), recordBytes + sizeof(uint16));
    }

    uint32 const blockLen = uint32(data.wpos() - blockLenPos - sizeof(uint32));
    data.put<uint32>(blockLenPos, blockLen);

    LOG_INFO("server.mwclass", "enum: framed {} chars {} identities {} bytes (legacy {} bytes, looks dropped {}), account {}",
        guids.size(), identityTotal, blockLen + 2 * sizeof(uint32), legacy.size(), droppedLooks, accountId);
}
