/*
 * MergedWorlds devops: world handoff, spike S1.  See MWHandoff.h.
 *
 * The sequence, with A the process that has the session and B the one that takes it (they share the three databases):
 *   A  SMSG_REDIRECT_CLIENT (client: SMSG_CONNECT_TO)      address, port, key, HMAC-SHA1(session key; address, port)
 *      the client opens a second connection, to B
 *   B  SMSG_AUTH_CHALLENGE on the new connection           as on any connection
 *   C  CMSG_REDIRECTION_AUTH_PROOF (client: CMSG_AUTH_CONTINUED_SESSION) to B, in clear: account, uint64 proof of work,
 *      SHA1(account, session key, B's server seed).  From here the new connection is encrypted, keyed from the 32 seed bytes of B's
 *      challenge and not from the fixed seeds.
 *   B  record state 0 -> 1.  B must send NOTHING on the new connection yet: any packet but resume makes the client drop it.
 *   A  SMSG_SUSPEND_COMMS(serial) on the old connection, and nothing after it, not even a pong
 *   C  CMSG_SUSPEND_COMMS_ACK(serial) to A, then holds everything it would send
 *   A  saves the character and takes it out of the world, record state 2 (queued behind the save)
 *   B  SMSG_FORCE_SEND_QUEUED_PACKETS (client: SMSG_RESUME_COMMS) on the new connection: the client makes it the server connection, closes
 *      the old one itself and sends what it held
 *   B  for a character in the world: SMSG_TRANSFER_PENDING, SMSG_NEW_WORLD, then the ordinary login of the character with every packet
 *      held back until the client's MSG_MOVE_WORLDPORT_ACK, which is what a far teleport looks like to the client.
 *      For a session at the character list: a fresh SMSG_CHAR_ENUM.
 */

#include "MWHandoff.h"
#include "AccountMgr.h"
#include "Config.h"
#include "CryptoHash.h"
#include "DatabaseEnv.h"
#include "HMAC.h"
#include "Log.h"
#include "Opcodes.h"
#include "Player.h"
#include "QueryResult.h"
#include "Realm.h"
#include "ScriptMgr.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include "WorldSocket.h"
#include <boost/asio/ip/address_v4.hpp>
#include <chrono>

namespace
{
    enum : uint8 { EVENT_SUSPEND_ACK = 1, EVENT_REDIRECT_FAILED = 2, EVENT_WORLDPORT_ACK = 3 };
    enum : uint8 { OUT_CONNECT_SENT = 0, OUT_SUSPEND_SENT = 1, OUT_DRAINED = 2 };
    enum : uint8 { IN_NEW = 0, IN_WAIT_DRAIN = 1 };
    enum : uint8 { SEND_NORMAL = 0, SEND_DROP = 1, SEND_HOLD = 2 };

    constexpr uint32 POLL_MS = 10;
    constexpr uint32 TIMEOUT_MS = 15000;
    // The CMSG_CHAR_ENUM announce body, "MWE1" in the house order of MWW1/MWW2 (Lane Two's 18.15).  18.15a adds MW_ENUM_ANNOUNCE_MAGIC
    // in a shared header; this becomes that constant when it lands
    constexpr uint32 MW_ENUM_ANNOUNCE = 0x4D574531;
}

MWHandoffMgr* MWHandoffMgr::instance()
{
    static MWHandoffMgr instance;
    return &instance;
}

uint64 MWHandoffMgr::NowMS()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool MWHandoffMgr::Enabled()
{
    if (!_initialized)
        Initialize();
    return _enabled;
}

void MWHandoffMgr::Initialize()
{
    std::lock_guard<std::mutex> guard(_lock);
    if (_initialized)
        return;

    _enabled = sConfigMgr->GetOption<bool>("MW.Handoff.Enabled", false, false);
    if (_enabled)
    {
        // One row per session being handed over.  t_* are wall clock milliseconds, for the spike's measurements
        CharacterDatabase.DirectExecute("CREATE TABLE IF NOT EXISTS mw_handoff_spike ("
            "account INT UNSIGNED NOT NULL PRIMARY KEY, guid INT UNSIGNED NOT NULL DEFAULT 0, redirect_key INT UNSIGNED NOT NULL DEFAULT 0, "
            "state TINYINT UNSIGNED NOT NULL DEFAULT 0, data_version INT UNSIGNED NOT NULL DEFAULT 0, enum_announced TINYINT UNSIGNED NOT NULL DEFAULT 0, "
            "map INT UNSIGNED NOT NULL DEFAULT 0, x FLOAT NOT NULL DEFAULT 0, y FLOAT NOT NULL DEFAULT 0, z FLOAT NOT NULL DEFAULT 0, o FLOAT NOT NULL DEFAULT 0, "
            "t_begin BIGINT NOT NULL DEFAULT 0, t_connected BIGINT NOT NULL DEFAULT 0, t_suspend_sent BIGINT NOT NULL DEFAULT 0, "
            "t_suspend_ack BIGINT NOT NULL DEFAULT 0, t_drained BIGINT NOT NULL DEFAULT 0, t_resume BIGINT NOT NULL DEFAULT 0, "
            "t_session BIGINT NOT NULL DEFAULT 0, t_worldport_ack BIGINT NOT NULL DEFAULT 0, t_in_world BIGINT NOT NULL DEFAULT 0) ENGINE=InnoDB");
        // Columns added after the table first shipped.  CREATE TABLE IF NOT EXISTS leaves an older table as it is
        if (!CharacterDatabase.Query("SELECT 1 FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_handoff_spike' AND COLUMN_NAME = 'enum_announced'"))
            CharacterDatabase.DirectExecute("ALTER TABLE mw_handoff_spike ADD COLUMN enum_announced TINYINT UNSIGNED NOT NULL DEFAULT 0 AFTER data_version");
        LOG_INFO("server.loading", ">> MWHandoff: world handoff spike is ENABLED (MW.Handoff.Enabled = 1)");
    }
    _initialized = true;
}

void MWHandoffMgr::Stamp(uint32 accountId, char const* column)
{
    CharacterDatabase.DirectExecute("UPDATE mw_handoff_spike SET {} = {} WHERE account = {}", column, NowMS(), accountId);
}

// ---- the outgoing side ----------------------------------------------------------------------------------------------------------

void MWHandoffMgr::RememberClientDataVersion(uint32 accountId, uint32 clientDataVersion)
{
    if (!Enabled())
        return;
    std::lock_guard<std::mutex> guard(_lock);
    _clientDataVersions[accountId] = clientDataVersion;
}

bool MWHandoffMgr::Begin(uint32 accountId, std::string const& address, uint16 port, std::string& error)
{
    if (!Enabled())
    {
        error = "MW.Handoff.Enabled is 0";
        return false;
    }

    WorldSession* session = sWorldSessionMgr->FindSession(accountId);
    if (!session || !session->MWGetSocket())
    {
        error = "no session for that account";
        return false;
    }

    if (_outgoing.count(accountId))
    {
        error = "a handoff of that account is already running";
        return false;
    }

    boost::system::error_code ec;
    boost::asio::ip::address_v4 ip = boost::asio::ip::make_address_v4(address, ec);
    if (ec)
    {
        error = "bad IPv4 address";
        return false;
    }

    QueryResult keyResult = LoginDatabase.Query("SELECT session_key FROM account WHERE id = {}", accountId);
    if (!keyResult)
    {
        error = "no session key";
        return false;
    }
    SessionKey sessionKey = (*keyResult)[0].Get<Binary, SESSION_KEY_LENGTH>();

    uint32 clientDataVersion = 0;
    {
        std::lock_guard<std::mutex> guard(_lock);
        auto itr = _clientDataVersions.find(accountId);
        if (itr != _clientDataVersions.end())
            clientDataVersion = itr->second;
    }

    Outgoing out;
    out.Key = urand(1, 0x7FFFFFFF);
    out.Serial = urand(1, 0x7FFFFFFF);
    out.StartMS = getMSTime();

    Player* player = session->GetPlayer();
    CharacterDatabase.DirectExecute("REPLACE INTO mw_handoff_spike (account, guid, redirect_key, state, data_version, t_begin) VALUES ({}, {}, {}, 0, {}, {})",
        accountId, player ? player->GetGUID().GetCounter() : 0, out.Key, clientDataVersion, NowMS());

    // The client connects to exactly these bytes: the address as it sits in a sockaddr (a.b.c.d in that order), the port as a little-endian
    // uint16, and it checks the HMAC over the same six bytes before it connects
    std::array<uint8, 4> addressBytes = ip.to_bytes();
    std::array<uint8, 2> portBytes = { uint8(port & 0xFF), uint8(port >> 8) };

    Acore::Crypto::HMAC_SHA1 hmac(sessionKey);
    hmac.UpdateData(addressBytes);
    hmac.UpdateData(portBytes);
    hmac.Finalize();

    WorldPacket data(SMSG_REDIRECT_CLIENT, 4 + 2 + 4 + 20);
    data.append(addressBytes);
    data << uint16(port);
    data << uint32(out.Key);
    data.append(hmac.GetDigest());
    session->SendPacket(&data);

    _outgoing[accountId] = out;
    LOG_INFO("server.worldserver", "MWHandoff: account {} -> {}:{} begun ({})", accountId, address, port, player ? player->GetName() : "no character in the world");
    return true;
}

void MWHandoffMgr::OnSuspendAck(uint32 accountId, uint32 serial)
{
    std::lock_guard<std::mutex> guard(_lock);
    _events.push_back({ EVENT_SUSPEND_ACK, accountId, serial });
}

void MWHandoffMgr::OnRedirectFailed(uint32 accountId, uint32 key)
{
    std::lock_guard<std::mutex> guard(_lock);
    _events.push_back({ EVENT_REDIRECT_FAILED, accountId, key });
}

void MWHandoffMgr::OnWorldportAck(uint32 accountId)
{
    std::lock_guard<std::mutex> guard(_lock);
    _events.push_back({ EVENT_WORLDPORT_ACK, accountId, 0 });
}

void MWHandoffMgr::UpdateOutgoing(uint32 accountId, Outgoing& out, uint32 nowMS, bool& done)
{
    WorldSession* session = sWorldSessionMgr->FindSession(accountId);
    if (!session || !session->MWGetSocket())
    {
        if (out.Phase != OUT_DRAINED)
            LOG_ERROR("server.worldserver", "MWHandoff: account {} lost its session in phase {}", accountId, out.Phase);
        done = true;
        return;
    }

    if (out.Phase == OUT_CONNECT_SENT)
    {
        if (getMSTimeDiff(out.StartMS, nowMS) > TIMEOUT_MS)
        {
            LOG_ERROR("server.worldserver", "MWHandoff: account {} never connected to the other process, giving up (the session stays here)", accountId);
            CharacterDatabase.DirectExecute("DELETE FROM mw_handoff_spike WHERE account = {}", accountId);
            done = true;
            return;
        }
        if (nowMS < out.NextPollMS)
            return;
        out.NextPollMS = nowMS + POLL_MS;

        QueryResult result = CharacterDatabase.Query("SELECT state FROM mw_handoff_spike WHERE account = {}", accountId);
        if (!result || (*result)[0].Get<uint8>() != 1)
            return;

        // The other process holds the client's second connection.  Suspend is the last thing this process writes on the old one
        WorldPacket data(SMSG_SUSPEND_COMMS, 4);
        data << uint32(out.Serial);
        session->SendPacket(&data);
        session->MWGetSocket()->MWSetSendMode(SEND_DROP);
        Stamp(accountId, "t_suspend_sent");
        out.Phase = OUT_SUSPEND_SENT;
    }
}

// ---- the incoming side ----------------------------------------------------------------------------------------------------------

void MWHandoffMgr::AddIncoming(Incoming&& incoming)
{
    std::lock_guard<std::mutex> guard(_lock);
    _newIncoming.push_back(std::move(incoming));
}

bool MWHandoffMgr::IsContinuedSession(WorldSession const* session)
{
    return _enabled && _continued.count(session->GetAccountId()) != 0;
}

void MWHandoffMgr::UpdateIncoming(Incoming& in, uint32 nowMS, bool& done)
{
    if (!in.Socket->IsOpen() || getMSTimeDiff(in.StartMS, nowMS) > TIMEOUT_MS)
    {
        LOG_ERROR("server.worldserver", "MWHandoff: incoming account {} dropped in phase {} (socket open: {})", in.AccountId, in.Phase, in.Socket->IsOpen());
        in.Socket->CloseSocket();
        done = true;
        return;
    }

    if (in.Phase == IN_NEW)
    {
        QueryResult result = CharacterDatabase.Query("SELECT guid, data_version, state, enum_announced FROM mw_handoff_spike WHERE account = {}", in.AccountId);
        if (!result || (*result)[2].Get<uint8>() != 0)
        {
            LOG_ERROR("server.worldserver", "MWHandoff: account {} continued a session with no open handoff record, closing", in.AccountId);
            in.Socket->CloseSocket();
            done = true;
            return;
        }
        in.Guid = (*result)[0].Get<uint32>();
        uint32 clientDataVersion = (*result)[1].Get<uint32>();
        in.EnumAnnounced = (*result)[3].Get<uint8>() != 0;

        // The client's data version and content flags travel only in CMSG_AUTH_SESSION, which this process never sees for this session.
        // MergedWorlds power extension: the unit field layout first, for every account, GMs too (WorldSocket::HandleAuthSession, UpdateFields.h)
        if (!MWClientHasPowerExtLayout(clientDataVersion))
        {
            LOG_ERROR("server.worldserver", "MWHandoff: account {} has a client without this process's unit field layout (content flags 0x{:02X}, no 0x{:02X}, the power extension); refusing the handoff",
                in.AccountId, uint8(clientDataVersion >> MW_CLIENT_FLAGS_SHIFT), MW_CLIENT_FLAG_POWER_EXT_LAYOUT);
            in.Socket->CloseSocket();
            done = true;
            return;
        }

        // The hook is where the modules check them and record the content the client has
        uint32 expected = 0;
        if (!sScriptMgr->CanAccountLoginWithClientDataVersion(in.AccountId, AccountTypes(in.Security), clientDataVersion, expected))
        {
            LOG_ERROR("server.worldserver", "MWHandoff: account {} has client data version {}, this process expects {}; refusing the handoff", in.AccountId, clientDataVersion, expected);
            in.Socket->CloseSocket();
            done = true;
            return;
        }

        CharacterDatabase.DirectExecute("UPDATE mw_handoff_spike SET state = 1, t_connected = {} WHERE account = {}", NowMS(), in.AccountId);
        in.Phase = IN_WAIT_DRAIN;
        return;
    }

    if (nowMS < in.NextPollMS)
        return;
    in.NextPollMS = nowMS + POLL_MS;

    QueryResult result = CharacterDatabase.Query("SELECT state, map, x, y, z, o FROM mw_handoff_spike WHERE account = {}", in.AccountId);
    if (!result || (*result)[0].Get<uint8>() != 2)
        return;

    Field* fields = result->Fetch();
    in.Map = fields[1].Get<uint32>();
    in.X = fields[2].Get<float>();
    in.Y = fields[3].Get<float>();
    in.Z = fields[4].Get<float>();
    in.O = fields[5].Get<float>();

    // The other process has saved and let go.  Make the session, then tell the client to switch connections
    WorldSession* session = new WorldSession(in.AccountId, std::string(in.AccountName), in.AccountFlags, in.Socket, AccountTypes(in.Security), in.Expansion,
        in.MuteTime, LocaleConstant(in.Locale), in.Recruiter, in.IsRecruiter, in.Security != 0, in.TotalTime);
    session->ValidateAccountFlags();
    _continued[in.AccountId] = in;
    in.Socket->MWAttachSession(session);
    sWorldSessionMgr->AddSession(session);

    WorldPacket resume(SMSG_FORCE_SEND_QUEUED_PACKETS, 0);      // 0x511: the client's SMSG_RESUME_COMMS
    in.Socket->SendPacket(resume);
    Stamp(in.AccountId, "t_resume");
    LOG_INFO("server.worldserver", "MWHandoff: account {} resumed here (character guid {})", in.AccountId, in.Guid);
    done = true;
}

void MWHandoffMgr::OnContinuedSessionReady(WorldSession* session)
{
    auto itr = _continued.find(session->GetAccountId());
    if (itr == _continued.end())
        return;
    Incoming in = itr->second;
    Stamp(in.AccountId, "t_session");

    if (!in.Guid)
    {
        // At the character list: the list again, which also tells this process which characters the session may log in.  A client that
        // announced it reads the MW character-list block ('MWE1' in the CMSG_CHAR_ENUM body, SHARED section 11) gets the same announce
        // here, so it keeps the new list; any other client gets the stock empty request and the legacy list
        WorldPacket enumRequest(CMSG_CHAR_ENUM, in.EnumAnnounced ? 4 : 0);
        if (in.EnumAnnounced)
            enumRequest << uint32(MW_ENUM_ANNOUNCE);
        session->HandleCharEnumOpcode(enumRequest);
        CharacterDatabase.DirectExecute("UPDATE mw_handoff_spike SET state = 3 WHERE account = {}", in.AccountId);
        _continued.erase(itr);
        return;
    }

    // In the world: what a far teleport looks like to the client.  It unloads the world on SMSG_NEW_WORLD, loads it again and answers
    // MSG_MOVE_WORLDPORT_ACK.  Until then it must receive nothing, so the login's packets wait on the socket
    WorldPacket pending(SMSG_TRANSFER_PENDING, 4);
    pending << uint32(in.Map);
    session->SendPacket(&pending);

    WorldPacket newWorld(SMSG_NEW_WORLD, 4 + 4 * 4);
    newWorld << uint32(in.Map) << in.X << in.Y << in.Z << in.O;
    session->SendPacket(&newWorld);

    in.Socket->MWSetSendMode(SEND_HOLD);
    session->MWHandoffEnterWorld(ObjectGuid::Create<HighGuid::Player>(in.Guid));
    CharacterDatabase.DirectExecute("UPDATE mw_handoff_spike SET state = 3 WHERE account = {}", in.AccountId);
}

void MWHandoffMgr::Update()
{
    if (!Enabled())
        return;

    std::vector<Event> events;
    {
        std::lock_guard<std::mutex> guard(_lock);
        events.swap(_events);
        for (Incoming& in : _newIncoming)
        {
            in.StartMS = getMSTime();
            _incoming.push_back(std::move(in));
        }
        _newIncoming.clear();
    }

    uint32 nowMS = getMSTime();

    for (Event const& event : events)
    {
        if (event.Type == EVENT_WORLDPORT_ACK)
        {
            auto itr = _continued.find(event.AccountId);
            if (itr != _continued.end())
            {
                Stamp(event.AccountId, "t_worldport_ack");
                WorldSession* session = sWorldSessionMgr->FindSession(event.AccountId);
                LOG_INFO("server.worldserver", "MWHandoff: account {} finished loading the world here ({})", event.AccountId,
                    session && session->GetPlayer() ? session->GetPlayer()->GetName() : "character still loading");
                _continued.erase(itr);
            }
            continue;
        }

        auto itr = _outgoing.find(event.AccountId);
        if (itr == _outgoing.end())
            continue;
        Outgoing& out = itr->second;

        if (event.Type == EVENT_REDIRECT_FAILED)
        {
            LOG_ERROR("server.worldserver", "MWHandoff: account {} could not connect to the other process (CMSG_REDIRECTION_FAILED, key {}); the session stays here", event.AccountId, event.Value);
            CharacterDatabase.DirectExecute("DELETE FROM mw_handoff_spike WHERE account = {}", event.AccountId);
            _outgoing.erase(itr);
            continue;
        }

        if (event.Type == EVENT_SUSPEND_ACK && out.Phase == OUT_SUSPEND_SENT)
        {
            if (event.Value != out.Serial)
                LOG_ERROR("server.worldserver", "MWHandoff: account {} acknowledged serial {}, sent {}", event.AccountId, event.Value, out.Serial);

            Stamp(event.AccountId, "t_suspend_ack");
            WorldSession* session = sWorldSessionMgr->FindSession(event.AccountId);
            uint32 map = 0;
            float x = 0.f, y = 0.f, z = 0.f, o = 0.f;
            if (session && session->GetPlayer())
            {
                Player* player = session->GetPlayer();
                map = player->GetMapId();
                x = player->GetPositionX();
                y = player->GetPositionY();
                z = player->GetPositionZ();
                o = player->GetOrientation();
                // The client has stopped sending.  Save and leave the world; `redirecting` skips the group, friend and module logout parts
                session->LogoutPlayer(true, true);
            }
            // Queued behind the save on the one characters worker thread, so the other process sees state 2 only once the save has committed
            CharacterDatabase.Execute("UPDATE mw_handoff_spike SET state = 2, map = {}, x = {}, y = {}, z = {}, o = {}, t_drained = {} WHERE account = {}",
                map, x, y, z, o, NowMS(), event.AccountId);
            out.Phase = OUT_DRAINED;
            LOG_INFO("server.worldserver", "MWHandoff: account {} drained here", event.AccountId);
        }
    }

    for (auto itr = _outgoing.begin(); itr != _outgoing.end();)
    {
        bool done = false;
        UpdateOutgoing(itr->first, itr->second, nowMS, done);
        if (done)
            itr = _outgoing.erase(itr);
        else
            ++itr;
    }

    for (std::size_t i = 0; i < _incoming.size();)
    {
        bool done = false;
        UpdateIncoming(_incoming[i], nowMS, done);
        if (done)
            _incoming.erase(_incoming.begin() + i);
        else
            ++i;
    }
}

// ---- WorldSession ---------------------------------------------------------------------------------------------------------------

void WorldSession::MWHandoffEnterWorld(ObjectGuid playerGuid)
{
    // The session never asked for its character list here.  Player::LoadFromDB still refuses a character of another account
    _legitCharacters.insert(playerGuid);
    WorldPacket login(CMSG_PLAYER_LOGIN, 8);
    login << playerGuid;
    HandlePlayerLoginOpcode(login);
}

// ---- WorldSocket ----------------------------------------------------------------------------------------------------------------

void WorldSocket::MWSetSendMode(uint8 mode)
{
    std::vector<WorldPacket> held;
    {
        std::lock_guard<std::mutex> guard(_mwHoldLock);
        _mwSendMode = mode;
        if (mode == SEND_NORMAL)
            held.swap(_mwHeld);
        for (WorldPacket const& packet : held)
            _bufferQueue.Enqueue(new EncryptableAndCompressiblePacket(packet, _authCrypt.IsInitialized()));
    }
}

bool WorldSocket::MWInterceptSend(WorldPacket const& packet)
{
    std::lock_guard<std::mutex> guard(_mwHoldLock);
    if (_mwSendMode == SEND_DROP)
        return true;
    if (_mwSendMode == SEND_HOLD)
    {
        _mwHeld.push_back(packet);
        return true;
    }
    return false;
}

void WorldSocket::MWAttachSession(WorldSession* session)
{
    std::lock_guard<std::mutex> sessionGuard(_worldSessionLock);
    _worldSession = session;
    _authed = true;
}

Optional<WorldSocket::ReadDataHandlerResult> WorldSocket::MWOnClientPacket(OpcodeClient opcode, WorldPacket& packet)
{
    switch (opcode)
    {
        case CMSG_REDIRECTION_AUTH_PROOF:       // 0x512: the client's CMSG_AUTH_CONTINUED_SESSION
        {
            if (_authed || !sMWHandoff->Enabled())
                return ReadDataHandlerResult::Error;
            try
            {
                std::string account;
                uint64 proofOfWork;
                Acore::Crypto::SHA1::Digest digest;
                packet >> account;
                packet >> proofOfWork;
                packet.read(digest);

                LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_SEL_ACCOUNT_INFO_BY_NAME);
                stmt->SetData(0, int32(realm.Id.Realm));
                stmt->SetData(1, account);
                _queryProcessor.AddCallback(LoginDatabase.AsyncQuery(stmt).WithPreparedCallback(
                    [this, account, digest](PreparedQueryResult result) { MWHandleContinuedSessionCallback(account, digest, std::move(result)); }));
                return ReadDataHandlerResult::WaitingForQuery;
            }
            catch (ByteBufferException const&) { }
            LOG_ERROR("network", "MWHandoff: client {} sent a malformed continued session", GetRemoteIpAddress().to_string());
            return ReadDataHandlerResult::Error;
        }
        case CMSG_SUSPEND_COMMS_ACK:            // 0x510
        case CMSG_REDIRECTION_FAILED:           // 0x50E: the client's CMSG_CONNECT_TO_FAILED
        {
            if (!sMWHandoff->Enabled())
                return std::nullopt;
            uint32 value = 0;
            if (packet.size() >= 4)
                packet >> value;
            uint32 accountId = 0;
            {
                std::lock_guard<std::mutex> sessionGuard(_worldSessionLock);
                if (_worldSession)
                    accountId = _worldSession->GetAccountId();
            }
            if (!accountId)
                return ReadDataHandlerResult::Error;
            if (opcode == CMSG_SUSPEND_COMMS_ACK)
                sMWHandoff->OnSuspendAck(accountId, value);
            else
                sMWHandoff->OnRedirectFailed(accountId, value);
            return ReadDataHandlerResult::Ok;
        }
        case MSG_MOVE_WORLDPORT_ACK:
        {
            if (_mwSendMode != SEND_HOLD)
                return std::nullopt;
            // The client has loaded the world again: everything the login sent meanwhile goes out now, in order
            uint32 accountId = 0;
            {
                std::lock_guard<std::mutex> sessionGuard(_worldSessionLock);
                if (_worldSession)
                    accountId = _worldSession->GetAccountId();
            }
            MWSetSendMode(SEND_NORMAL);
            if (accountId)
                sMWHandoff->OnWorldportAck(accountId);
            return std::nullopt;                // the session still gets the packet, and ignores it: no teleport is pending
        }
        default:
            return std::nullopt;
    }
}

void WorldSocket::MWHandleContinuedSessionCallback(std::string account, std::array<uint8, 20> digest, PreparedQueryResult result)
{
    if (!result)
    {
        LOG_ERROR("network", "MWHandoff: continued session for unknown account '{}'", account);
        CloseSocket();
        return;
    }

    // The columns of LOGIN_SEL_ACCOUNT_INFO_BY_NAME, as AccountInfo in WorldSocket.cpp reads them
    Field* fields = result->Fetch();
    MWHandoffMgr::Incoming incoming;
    incoming.AccountId = fields[0].Get<uint32>();
    SessionKey sessionKey = fields[1].Get<Binary, SESSION_KEY_LENGTH>();
    incoming.Expansion = std::min<uint8>(fields[5].Get<uint8>(), sWorld->getIntConfig(CONFIG_EXPANSION));
    incoming.AccountFlags = fields[6].Get<uint32>();
    incoming.MuteTime = fields[7].Get<int64>();
    incoming.Locale = uint8(GetLocaleByName(fields[8].Get<std::string>()));
    incoming.Recruiter = fields[9].Get<uint32>();
    incoming.TotalTime = fields[11].Get<uint32>();
    incoming.Security = fields[12].Get<uint8>();
    bool isBanned = fields[13].Get<uint64>() != 0;
    incoming.IsRecruiter = fields[14].Get<uint32>() != 0;
    incoming.AccountName = account;

    Acore::Crypto::SHA1 sha;
    sha.UpdateData(account);
    sha.UpdateData(sessionKey);
    sha.UpdateData(_authSeed);
    sha.Finalize();

    if (sha.GetDigest() != digest || isBanned)
    {
        LOG_ERROR("network", "MWHandoff: continued session of account {} ('{}') refused (digest {}, banned {})", incoming.AccountId, account,
            sha.GetDigest() == digest ? "ok" : "wrong", isBanned);
        CloseSocket();
        return;
    }

    // From here the client encrypts this connection, keyed from this connection's own challenge seeds
    _authCrypt.InitWithSeeds(sessionKey, _mwEncryptSeeds);

    incoming.Socket = shared_from_this();
    sMWHandoff->AddIncoming(std::move(incoming));
    AsyncRead();
}
