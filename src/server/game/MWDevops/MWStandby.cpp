/*
 * MergedWorlds devops: standby mode and takeover of a world server.  See MWStandby.h.
 */

#include "MWStandby.h"
#include "AsyncCallbackProcessor.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "EQZoneMap.h"
#include "Field.h"
#include "GameEventMgr.h"
#include "GameTime.h"
#include "Log.h"
#include "MySQLConnection.h"
#include "ObjectMgr.h"
#include "QueryCallback.h"
#include "QueryResult.h"
#include "Realm.h"
#include "Tokenize.h"
#include "TransportMgr.h"
#include "Util.h"
#include "World.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    enum class State : uint8 { Off, Loading, Standby, TakingOver, Active, Failed };

    char const* StateName(State state)
    {
        switch (state)
        {
            case State::Loading:    return "loading";
            case State::Standby:    return "standby";
            case State::TakingOver: return "taking-over";
            case State::Active:     return "active";
            case State::Failed:     return "failed";
            default:                return "off";
        }
    }

    enum class Db : uint8 { Auth, Characters, World, Other };
    enum class Kind : uint8 { Control, Read, Write };

    // What a standby process may send to the characters and auth databases before takeover.  Everything else is counted as unlisted and
    // fails the guard test.  Reads only: no write is ever allowed.  Compared against the statement in lower case, without backticks, with
    // runs of white space made one space; an entry matches when the statement starts with it.
    struct Listed
    {
        Db Database;
        char const* Prefix;
        char const* Why;
    };

    Listed const ListedStatements[] =
    {
        { Db::Auth,       "select id, name, address, localaddress, localsubnetmask, port, icon, flag, timezone, allowedsecuritylevel, population, gamebuild from realmlist where id =",
                          "its own realm's row: the name and addresses, which only an operator changes" },
        { Db::Auth,       "show tables like 'mw_release_owner'", "whether the owner table exists" },
        { Db::Auth,       "select owner from mw_release_owner where realm_id =", "who owns the realm: what decides that this process is in standby at all" },
        { Db::Characters, "select version from character_inventory_slot_layout where id = 0",
                          "the schema's layout marker, which only a database update changes; updates are applied before a standby process starts" },
        { Db::Characters, "desc ",
                          "PlayerDump::InitializeTables reads the columns of the character tables: the schema, not the rows, and only an update changes it" },
        { Db::Characters, "select guid, account from characters where guid in (",
                          "mod-ah-bot-plus (a shared module, not ours to hook) maps its configured bot characters to their accounts when the configuration "
                          "loads; a character's account changes only by a GM's `character changeaccount`" },
    };

    struct Data
    {
        // set once in Initialize, before any other thread looks
        bool Standby = false;
        std::string OwnerId, StatusFile, TakeoverFile;
        std::string DbAuth, DbCharacters, DbWorld;
        Clock::time_point Started;

        std::atomic<bool> Deferring{ false };
        std::atomic<State> Current{ State::Off };
        std::atomic<int> GuardMode{ 0 };              // 0 off, 1 refuse writes, 2 record only (a development aid: it lets writes through)

        std::atomic<uint32> SeenCharacters{ 0 }, SeenAuth{ 0 }, WorldWrites{ 0 }, RefusedWrites{ 0 }, Unlisted{ 0 }, Maps{ 0 };

        std::mutex Lock;                              // everything below
        std::vector<std::string> Samples;
        std::string Detail;
        std::vector<std::pair<std::string, std::function<void()>>> Deferred;
        std::vector<std::pair<std::string, uint32>> StepMs;
        int64 Since = 0;
        uint32 LoadMs = 0, ClaimMs = 0, DeferredMs = 0, OnlineMs = 0, TakeoverMs = 0, LastMarkMs = 0;
        uint16 Port = 0;
        uint32 RealmId = 0;
        bool TookOver = false;
        Clock::time_point TakeoverStart;

        // world thread only
        QueryCallbackProcessor OwnerQueries;
        uint32 OwnerCheckTimer = 0;
    };

    Data& D()
    {
        static Data* data = new Data();           // never destroyed: the status thread and the guard may outlive main()
        return *data;
    }

    uint32 MsSince(Clock::time_point from)
    {
        return uint32(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count());
    }

    int64 Epoch()
    {
        return int64(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    }

    bool ValidOwnerId(std::string const& id)
    {
        if (id.size() > 64)
            return false;
        for (char c : id)
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == ':' || c == '-'))
                return false;
        return true;
    }

    std::string DatabaseOf(char const* key, char const* fallback)
    {
        std::string info = sConfigMgr->GetOption<std::string>(key, "");
        std::vector<std::string_view> tokens = Acore::Tokenize(info, ';', true);
        return tokens.size() >= 5 ? std::string(tokens[4]) : std::string(fallback);
    }

    std::string Normalized(std::string_view sql)
    {
        std::string out;
        out.reserve(std::min<std::size_t>(sql.size(), 400));
        bool space = false;
        for (char c : sql)
        {
            if (out.size() >= 400)
                break;
            if (c == '`')
                continue;
            if (std::isspace(static_cast<unsigned char>(c)))
            {
                space = !out.empty();
                continue;
            }
            if (space)
                out.push_back(' ');
            space = false;
            out.push_back(char(std::tolower(static_cast<unsigned char>(c))));
        }
        return out;
    }

    bool StartsWith(std::string const& text, char const* prefix)
    {
        return text.rfind(prefix, 0) == 0;
    }

    Kind KindOf(std::string const& sql)
    {
        std::size_t at = sql.find_first_not_of("( ");
        std::string head = at == std::string::npos ? std::string() : sql.substr(at, 20);
        for (char const* word : { "start transaction", "begin", "commit", "rollback", "set names", "set character", "set session", "set @", "use " })
            if (StartsWith(head, word))
                return Kind::Control;
        for (char const* word : { "select", "show ", "describe ", "desc ", "explain " })
            if (StartsWith(head, word))
                return sql.find(" for update") == std::string::npos && sql.find(" into outfile") == std::string::npos ? Kind::Read : Kind::Write;
        return Kind::Write;         // whatever is not known to read is taken to write
    }

    std::string JsonString(std::string const& text)
    {
        std::string out = "\"";
        for (unsigned char c : text)
        {
            if (c == '"' || c == '\\')
            {
                out.push_back('\\');
                out.push_back(char(c));
            }
            else if (c < 0x20)
                out += Acore::StringFormat("\\u{:04x}", uint32(c));
            else
                out.push_back(char(c));
        }
        out.push_back('"');
        return out;
    }

    void WriteStatus()
    {
        Data& d = D();
        if (d.StatusFile.empty())
            return;

        std::string json;
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            json = Acore::StringFormat("{{\"schema\":1,\"pid\":{},\"owner\":{},\"state\":\"{}\",\"since\":{},\"detail\":{},\"load_ms\":{},\"takeover_ms\":{},\"port\":{},",
                GetPID(), JsonString(d.OwnerId), StateName(d.Current.load()), d.Since, JsonString(d.Detail), d.LoadMs, d.TakeoverMs, d.Port);
            json += Acore::StringFormat("\"claim_ms\":{},\"deferred_ms\":{},\"online_ms\":{},\"standby\":{},\"took_over\":{},",
                d.ClaimMs, d.DeferredMs, d.OnlineMs, d.Standby ? "true" : "false", d.TookOver ? "true" : "false");
            json += Acore::StringFormat("\"guard\":{{\"mode\":{},\"refused_writes\":{},\"characters\":{},\"auth\":{},\"world_writes\":{},\"unlisted\":{},\"maps\":{},\"samples\":[",
                d.GuardMode.load(), d.RefusedWrites.load(), d.SeenCharacters.load(), d.SeenAuth.load(), d.WorldWrites.load(), d.Unlisted.load(), d.Maps.load());
            for (std::size_t i = 0; i < d.Samples.size(); ++i)
                json += (i ? "," : "") + JsonString(d.Samples[i]);
            json += "]},\"steps\":[";
            for (std::size_t i = 0; i < d.StepMs.size(); ++i)
                json += Acore::StringFormat("{}[{},{}]", i ? "," : "", JsonString(d.StepMs[i].first), d.StepMs[i].second);
            json += "]}\n";
        }

        // written whole to another name and renamed, so a reader never sees half of it.  A failure is not worth stopping for: the
        // next write, 5 s later at most, tries again
        static std::mutex fileLock;
        std::lock_guard<std::mutex> guard(fileLock);
        std::error_code error;
        std::string temporary = d.StatusFile + ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out)
                return;
            out << json;
        }
        std::filesystem::rename(temporary, d.StatusFile, error);
    }

    void SetState(State state, std::string const& detail = "")
    {
        Data& d = D();
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            d.Current.store(state);
            d.Since = Epoch();
            d.Detail = detail;
        }
        WriteStatus();
    }

    [[noreturn]] void Leave(std::string const& why, int exitCode)
    {
        if (exitCode)
            LOG_FATAL("server.worldserver", "MWStandby: {} (exit code {})", why, exitCode);
        else
            LOG_INFO("server.worldserver", "MWStandby: {}", why);
        SetState(State::Failed, why);
        // No destructor and no shutdown step of main() runs: whatever this process still held in memory or in a queue is not written
        std::_Exit(exitCode);
    }

    // Called by MySQLConnection for every statement of every pool, on the thread that sends it
    bool Guard(MySQLConnectionInfo const& connection, std::string_view sql)
    {
        Data& d = D();
        int mode = d.GuardMode.load(std::memory_order_relaxed);
        if (!mode)
            return true;
        State state = d.Current.load(std::memory_order_relaxed);
        if (state != State::Loading && state != State::Standby)
            return true;

        std::string text = Normalized(sql);
        Kind kind = KindOf(text);
        if (kind == Kind::Control)
            return true;

        Db db = connection.database == d.DbCharacters ? Db::Characters : connection.database == d.DbAuth ? Db::Auth
            : connection.database == d.DbWorld ? Db::World : Db::Other;

        bool counted = false;
        if (db == Db::World || db == Db::Other)
        {
            if (kind == Kind::Read)
                return true;                    // a release's own world data, and a module's own database: reading them is what loading is
            if (db == Db::World)
                ++d.WorldWrites;
        }
        else
        {
            ++(db == Db::Characters ? d.SeenCharacters : d.SeenAuth);
            if (kind == Kind::Read)
                for (Listed const& listed : ListedStatements)
                    if (listed.Database == db && StartsWith(text, listed.Prefix))
                        return true;
            ++d.Unlisted;
            counted = true;
        }
        if (kind == Kind::Write)
            ++d.RefusedWrites;

        char const* where = db == Db::Characters ? "characters" : db == Db::Auth ? "auth" : db == Db::World ? "world" : "other";
        char const* what = kind == Kind::Write ? (mode == 2 ? "WRITE (let through: record only)" : "WRITE REFUSED") : "READ not listed";
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            if (d.Samples.size() < 60)
                d.Samples.push_back(Acore::StringFormat("{} {}: {}", where, kind == Kind::Write ? "write" : "read", text.substr(0, 200)));
        }

        // the log may itself write to a database (a database appender): never come back in here from it
        static thread_local bool logging = false;
        if (!logging)
        {
            logging = true;
            LOG_WARN("server.loading", "MWStandby guard [{}] {}{}: {}", where, what, counted ? "" : " (world)", text);
            logging = false;
        }

        return kind == Kind::Read || mode == 2;
    }

    // The owner row.  False: no table, or no row for this realm
    bool ReadOwner(std::string& owner, bool* tableExists = nullptr)
    {
        Data& d = D();
        bool exists = bool(LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'"));
        if (tableExists)
            *tableExists = exists;
        if (!exists)
            return false;
        QueryResult result = LoginDatabase.Query("SELECT owner FROM mw_release_owner WHERE realm_id = {}", d.RealmId);
        if (!result)
            return false;
        owner = (*result)[0].Get<std::string>();
        return true;
    }

    void CreateOwnerTable()
    {
        // the same statement as the auth update that ships with this code (data/sql/updates/pending_db_auth); here for a database that
        // has not had it yet
        LoginDatabase.DirectExecute("CREATE TABLE IF NOT EXISTS `mw_release_owner` ("
            "`realm_id` INT UNSIGNED NOT NULL, `owner` VARCHAR(64) NOT NULL, `epoch` INT UNSIGNED NOT NULL DEFAULT 1, `since` BIGINT NOT NULL DEFAULT 0, "
            "PRIMARY KEY (`realm_id`)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci "
            "COMMENT='MergedWorlds devops: which world server process is the realm'");
    }

    // Makes this process the owner if `from` holds the realm now (empty: if nobody does).  The statement changes nothing when it does not
    bool Claim(std::string const& from, std::string& why)
    {
        Data& d = D();
        bool tableExists = false;
        std::string owner;
        bool has = ReadOwner(owner, &tableExists);
        if (from.empty())
        {
            if (has)
            {
                why = Acore::StringFormat("the realm is owned by '{}', and the takeover names no owner to take it from", owner);
                return false;
            }
            if (!tableExists)
                CreateOwnerTable();
            LoginDatabase.DirectExecute("INSERT IGNORE INTO mw_release_owner (realm_id, owner, epoch, since) VALUES ({}, '{}', 1, UNIX_TIMESTAMP())", d.RealmId, d.OwnerId);
        }
        else
        {
            if (!has || owner != from)
            {
                why = Acore::StringFormat("the realm is owned by '{}', not by '{}' as the takeover says", has ? owner : std::string("nobody"), from);
                return false;
            }
            LoginDatabase.DirectExecute("UPDATE mw_release_owner SET owner = '{}', epoch = epoch + 1, since = UNIX_TIMESTAMP() WHERE realm_id = {} AND owner = '{}'",
                d.OwnerId, d.RealmId, from);
        }
        // read back: of two processes that tried at once, one changed the row and the other did not
        if (!ReadOwner(owner) || owner != d.OwnerId)
        {
            why = Acore::StringFormat("the claim did not take: the realm is owned by '{}'", owner);
            return false;
        }
        return true;
    }

    // The first thing a process does as the realm is start the game events, and that makes a map for every map an event has a spawn
    // on.  Nearly all of a map's making is reading its EverQuest zone map from disk, which the zone map manager keeps once read.  So
    // a standby process reads those files while it waits to be asked: no map is made and nothing else changes, the takeover just finds
    // them in memory (on the env's data this took 1.3 s out of a 3.5 s takeover)
    void ReadAhead()
    {
        Clock::time_point begin = Clock::now();
        std::set<uint32> maps;
        for (auto const& guids : sGameEventMgr->GameEventCreatureGuids)
            for (ObjectGuid::LowType guid : guids)
                if (CreatureData const* data = sObjectMgr->GetCreatureData(guid))
                    maps.insert(data->mapid);
        for (auto const& guids : sGameEventMgr->GameEventGameobjectGuids)
            for (ObjectGuid::LowType guid : guids)
                if (GameObjectData const* data = sObjectMgr->GetGameObjectData(guid))
                    maps.insert(data->mapid);
        // and the maps the continent transports sail on, which are made next
        if (QueryResult result = WorldDatabase.Query("SELECT entry FROM transports"))
        {
            do
            {
                if (TransportTemplate const* transport = sTransportMgr->GetTransportTemplate((*result)[0].Get<uint32>()))
                    maps.insert(transport->mapsUsed.begin(), transport->mapsUsed.end());
            } while (result->NextRow());
        }
        uint32 read = 0;
        for (uint32 mapId : maps)
            if (sEQZoneMapMgr->GetZoneMap(mapId))
                ++read;
        LOG_INFO("server.worldserver", "MWStandby: read ahead {} zone maps of the {} maps that game events and transports use, in {} ms", read, maps.size(), MsSince(begin));
    }

    // {"from":"<owner id>"}.  False while the file is not complete
    bool ReadTakeover(std::string const& path, std::string& from)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        char buffer[1024];
        in.read(buffer, sizeof(buffer));
        std::string text(buffer, std::size_t(in.gcount()));
        std::size_t key = text.find("\"from\"");
        std::size_t end = text.rfind('}');
        if (key == std::string::npos || end == std::string::npos || end < key)
            return false;
        std::size_t open = text.find('"', text.find(':', key + 6));
        if (open == std::string::npos)
            return false;
        std::size_t close = text.find('"', open + 1);
        if (close == std::string::npos || close > end)
            return false;
        from = text.substr(open + 1, close - open - 1);
        return true;
    }
}

MWStandbyMgr* MWStandbyMgr::instance()
{
    static MWStandbyMgr instance;
    return &instance;
}

bool MWStandbyMgr::Initialize()
{
    Data& d = D();
    d.Standby = sConfigMgr->GetOption<bool>("MW.Standby.Enabled", false);
    d.OwnerId = sConfigMgr->GetOption<std::string>("MW.Standby.OwnerId", "");
    d.StatusFile = sConfigMgr->GetOption<std::string>("MW.Standby.StatusFile", "");
    d.TakeoverFile = sConfigMgr->GetOption<std::string>("MW.Standby.TakeoverFile", "");
    if (!d.Standby && d.OwnerId.empty() && d.StatusFile.empty())
        return true;                                    // nothing asked for: nothing here is reached again

    d.Started = Clock::now();
    if (!ValidOwnerId(d.OwnerId))
    {
        LOG_FATAL("server.worldserver", "MWStandby: MW.Standby.OwnerId may hold letters, digits, '.', '_', ':' and '-' only, 64 at most");
        return false;
    }

    // The updater runs when the databases open: before the owner row can be read, through the mysql client, which the guard cannot
    // see, and it changes the schema under whichever process is the realm.  Whoever starts a process in standby or with an owner id
    // applies the release's updates first (plan 15.2)
    if ((d.Standby || !d.OwnerId.empty()) && sConfigMgr->GetOption<uint32>("Updates.EnableDatabases", 7) != 0)
    {
        LOG_FATAL("server.worldserver", "MWStandby: a process in standby or with an owner id never runs the database updater. Set Updates.EnableDatabases = 0 for it");
        return false;
    }

    if (d.Standby)
    {
        if (d.TakeoverFile.empty())
        {
            LOG_FATAL("server.worldserver", "MWStandby: MW.Standby.Enabled needs MW.Standby.TakeoverFile, or the process could never take over");
            return false;
        }
        d.DbAuth = DatabaseOf("LoginDatabaseInfo", "acore_auth");
        d.DbCharacters = DatabaseOf("CharacterDatabaseInfo", "acore_characters");
        d.DbWorld = DatabaseOf("WorldDatabaseInfo", "acore_world");
        d.GuardMode.store(sConfigMgr->GetOption<int32>("MW.Standby.Guard", 1));
        if (d.GuardMode.load() != 1)
            LOG_WARN("server.worldserver", "MWStandby: MW.Standby.Guard is {}: this standby process is NOT kept from writing to the databases", d.GuardMode.load());

        // a takeover file from an earlier operation would take this process over the moment it is ready
        std::error_code error;
        if (std::filesystem::remove(d.TakeoverFile, error))
            LOG_WARN("server.worldserver", "MWStandby: removed a takeover file that was there before this process started ({})", d.TakeoverFile);

        d.Deferring.store(true);
        MySQLConnection::SetMWStatementGuard(&Guard);
        LOG_INFO("server.worldserver", "MWStandby: starting in standby as '{}'. Takeover file {}", d.OwnerId, d.TakeoverFile);
    }

    SetState(State::Loading, d.Standby ? "loading, in standby" : "loading");
    if (!d.StatusFile.empty())
    {
        std::thread([]()
        {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                WriteStatus();
            }
        }).detach();
    }
    return true;
}

void MWStandbyMgr::OnDatabasesOpen(uint32 realmId)
{
    Data& d = D();
    if (d.Current.load() == State::Off)
        return;
    d.RealmId = realmId;
    if (d.OwnerId.empty())
    {
        if (d.Standby)
            LOG_WARN("server.worldserver", "MWStandby: no MW.Standby.OwnerId: this standby process will take over without claiming the realm");
        return;
    }

    bool tableExists = false;
    std::string owner;
    bool has = ReadOwner(owner, &tableExists);

    if (d.Standby)
    {
        if (has && owner == d.OwnerId)
        {
            // It was the realm and stopped or crashed: nobody else is, so it starts as an ordinary server
            LOG_INFO("server.worldserver", "MWStandby: '{}' already owns realm {}: starting as an ordinary server, not in standby", d.OwnerId, realmId);
            ASSERT(d.Deferred.empty());
            MySQLConnection::SetMWStatementGuard(nullptr);
            d.GuardMode.store(0);
            d.Deferring.store(false);
            d.Standby = false;
            SetState(State::Loading, "loading (already the owner: not in standby)");
        }
        else
            LOG_INFO("server.worldserver", "MWStandby: realm {} is owned by '{}'", realmId, has ? owner : std::string("nobody"));
        return;
    }

    if (has && owner != d.OwnerId)
        Leave(Acore::StringFormat("realm {} is owned by '{}', not by this process ('{}'): it must not run", realmId, owner, d.OwnerId), 3);
    if (!has)
    {
        std::string why;
        if (!Claim("", why))
            Leave(Acore::StringFormat("could not become the owner of realm {}: {}", realmId, why), 3);
        LOG_INFO("server.worldserver", "MWStandby: '{}' is now the owner of realm {}", d.OwnerId, realmId);
    }
}

bool MWStandbyMgr::Deferring() const
{
    return D().Deferring.load(std::memory_order_relaxed);
}

void MWStandbyMgr::Defer(char const* name, std::function<void()>&& step)
{
    Data& d = D();
    std::lock_guard<std::mutex> guard(d.Lock);
    d.Deferred.emplace_back(name, std::move(step));
}

void MWStandbyMgr::WaitForTakeover()
{
    Data& d = D();
    if (!d.Deferring.load())
        return;

    ReadAhead();
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.LoadMs = MsSince(d.Started);
    }
    SetState(State::Standby, Acore::StringFormat("ready: {} start-up steps wait for takeover", d.Deferred.size()));
    LOG_INFO("server.worldserver", "MWStandby: in standby after {} ms. {} steps deferred. Guard: {} characters and {} auth statements seen, {} unlisted, {} writes refused, {} maps created",
        d.LoadMs, d.Deferred.size(), d.SeenCharacters.load(), d.SeenAuth.load(), d.Unlisted.load(), d.RefusedWrites.load(), d.Maps.load());

    std::string from;
    Clock::time_point lastPing = Clock::now();
    Clock::time_point firstSeen;
    bool seen = false;
    for (;;)
    {
        if (World::IsStopped())
            Leave("stopped while in standby: it was never the realm and wrote nothing", 0);

        std::error_code error;
        if (std::filesystem::exists(d.TakeoverFile, error))
        {
            if (!seen)
            {
                seen = true;
                firstSeen = Clock::now();
            }
            if (ReadTakeover(d.TakeoverFile, from))
                break;
            if (MsSince(firstSeen) > 5000)
                Leave("the takeover file could not be read as {\"from\":\"<owner id>\"}", 1);
        }
        else
            seen = false;

        if (MsSince(lastPing) > 60000)              // World::Update's keep-alive does not run here
        {
            lastPing = Clock::now();
            LoginDatabase.KeepAlive();
            CharacterDatabase.KeepAlive();
            WorldDatabase.KeepAlive();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // ---- takeover ----
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.TakeoverStart = firstSeen;
    }
    std::error_code error;
    std::filesystem::remove(d.TakeoverFile, error);
    LOG_INFO("server.worldserver", "MWStandby: taking over from '{}'", from);
    if (!ValidOwnerId(from))
        Leave("the takeover file names an owner that is not an owner id", 1);

    SetState(State::TakingOver, "claiming the realm");          // the guard lets everything through from here...
    MySQLConnection::SetMWStatementGuard(nullptr);              // ...and is taken out: the realm pays nothing for it per statement

    // World::Update keeps the game clock, and it has not run: without this the steps below (reset times, old mails, which game
    // events are on) would work with the time this process finished loading, which may be hours ago
    GameTime::UpdateGameTimers();

    if (!d.OwnerId.empty())
    {
        // The claim is this process's first write anywhere, and the commit point of the swap (plan 6.4)
        std::string why;
        if (!Claim(from, why))
            Leave("takeover refused, nothing was written: " + why, 3);
    }
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.ClaimMs = MsSince(d.TakeoverStart);
        d.Detail = "running the deferred start-up steps";
    }

    d.Deferring.store(false);                   // a deferred step that defers something itself runs it in place
    std::vector<std::pair<std::string, std::function<void()>>> steps;
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        steps.swap(d.Deferred);
    }
    for (auto& [name, step] : steps)
    {
        Clock::time_point begin = Clock::now();
        step();
        uint32 ms = MsSince(begin);
        LOG_INFO("server.worldserver", "MWStandby: deferred step '{}' took {} ms", name, ms);
        std::lock_guard<std::mutex> guard(d.Lock);
        d.StepMs.emplace_back(name, ms);
    }
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.DeferredMs = MsSince(d.TakeoverStart);
        d.LastMarkMs = d.DeferredMs;
        d.TookOver = true;
        d.Detail = "finishing the start";
    }
    WriteStatus();
    LOG_INFO("server.worldserver", "MWStandby: realm claimed after {} ms, {} deferred steps done after {} ms", d.ClaimMs, steps.size(), d.DeferredMs);
}

bool MWStandbyMgr::SetRealmOnline(uint16 port)
{
    Data& d = D();
    if (d.Current.load() == State::Off)
        return false;
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.Port = port;
    }
    if (d.OwnerId.empty())
        return false;

    // The process that is the realm says where it listens, in the statement that makes the realm show online.  It also clears the
    // offline flag the stopped process left: the stock start does that in an earlier statement of its own
    LoginDatabase.DirectExecute("UPDATE realmlist SET flag = flag & ~{}, population = 0, port = {} WHERE id = '{}'",
        uint32(REALM_FLAG_VERSION_MISMATCH) | uint32(REALM_FLAG_OFFLINE), port, realm.Id.Realm);
    realm.Flags = RealmFlags(realm.Flags & ~uint32(REALM_FLAG_OFFLINE));
    realm.Port = port;
    if (d.TookOver)
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.OnlineMs = MsSince(d.TakeoverStart);
    }
    return true;
}

void MWStandbyMgr::Mark(char const* name)
{
    Data& d = D();
    if (d.Current.load(std::memory_order_relaxed) != State::TakingOver)
        return;
    std::lock_guard<std::mutex> guard(d.Lock);
    if (!d.TookOver)
        return;
    uint32 now = MsSince(d.TakeoverStart);
    d.StepMs.emplace_back(name, now - d.LastMarkMs);
    d.LastMarkMs = now;
}

void MWStandbyMgr::OnWorldLoopStart()
{
    Data& d = D();
    if (d.Current.load() == State::Off)
        return;
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        if (d.TookOver)
            d.TakeoverMs = MsSince(d.TakeoverStart);
        else
            d.LoadMs = MsSince(d.Started);
    }
    SetState(State::Active, d.TookOver ? "the realm, after a takeover" : "the realm");
    if (d.TookOver)
        LOG_INFO("server.worldserver", "MWStandby: takeover complete in {} ms (claim {} ms, deferred steps done at {} ms, realm online at {} ms)",
            d.TakeoverMs, d.ClaimMs, d.DeferredMs, d.OnlineMs);
}

void MWStandbyMgr::Update(uint32 diff)
{
    Data& d = D();
    if (d.OwnerId.empty() || d.Current.load(std::memory_order_relaxed) != State::Active)
        return;

    d.OwnerQueries.ProcessReadyCallbacks();
    d.OwnerCheckTimer += diff;
    if (d.OwnerCheckTimer < 5000)
        return;
    d.OwnerCheckTimer = 0;

    d.OwnerQueries.AddCallback(LoginDatabase.AsyncQuery(Acore::StringFormat("SELECT owner FROM mw_release_owner WHERE realm_id = {}", d.RealmId))
        .WithCallback([](QueryResult result)
    {
        // No answer (the database was away for a moment) is not a reason to stop a realm.  Another owner's name is: another process
        // has taken the realm and run its start-up clean-ups against the database, so what this one holds in memory is no longer
        // the truth and must not be saved over it (plan 6.4, "after the commit point A never resumes")
        if (!result)
            return;
        std::string owner = (*result)[0].Get<std::string>();
        if (owner != D().OwnerId)
            Leave(Acore::StringFormat("the realm is now owned by '{}': stopping at once, without saving", owner), 3);
    }));
}

void MWStandbyMgr::NoteMapCreated(uint32 mapId)
{
    Data& d = D();
    if (!d.Deferring.load(std::memory_order_relaxed))
        return;
    ++d.Maps;
    LOG_WARN("server.loading", "MWStandby guard: map {} was created before takeover (a standby process creates no map)", mapId);
}
