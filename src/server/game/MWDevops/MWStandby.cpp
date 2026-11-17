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
#include <cstdio>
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

    enum class State : uint8 { Off, Loading, Standby, TakingOver, Active, Failed, Stopped };

    char const* StateName(State state)
    {
        switch (state)
        {
            case State::Loading:    return "loading";
            case State::Standby:    return "standby";
            case State::TakingOver: return "taking-over";
            case State::Active:     return "active";
            case State::Failed:     return "failed";
            case State::Stopped:    return "stopped";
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
        { Db::Auth,       "select owner, epoch from mw_release_owner where realm_id =", "who owns the realm: what decides that this process is in standby at all" },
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
        bool FastStop = false;
        std::string OwnerId, StatusFile, TakeoverFile;
        std::string DbAuth, DbCharacters, DbWorld;
        Clock::time_point Started;

        std::atomic<bool> Deferring{ false };
        std::atomic<bool> Guarding{ false };          // the guard looks at statements: from Initialize until this process has claimed the realm
        std::atomic<uint32> HeldEpoch{ 0 };           // the owner row's epoch as this process wrote it when it became the realm
        std::atomic<State> Current{ State::Off };
        std::atomic<int> GuardMode{ 0 };              // 0 off, 1 refuse writes, 2 record only (a development aid: it lets writes through)

        std::atomic<uint32> SeenCharacters{ 0 }, SeenAuth{ 0 }, WorldWrites{ 0 }, RefusedWrites{ 0 }, Unlisted{ 0 }, Maps{ 0 };

        std::mutex FileLock;                          // the status file
        std::mutex Lock;                              // everything below
        std::vector<std::string> Samples;
        std::string Detail;
        std::string CurrentStep;                      // the deferred step that is running
        std::vector<std::pair<std::string, std::function<void()>>> Deferred;
        std::vector<std::pair<std::string, uint32>> StepMs;
        int64 Since = 0;
        uint32 LoadMs = 0, ClaimMs = 0, DeferredMs = 0, OnlineMs = 0, TakeoverMs = 0, LastMarkMs = 0;
        uint16 Port = 0;
        uint32 RealmId = 0;
        bool TookOver = false;
        Clock::time_point TakeoverStart;
        bool Stopping = false;                        // the world loop has ended
        int ExitCode = -1;                            // the exit code as it was when main() was about to return
        Clock::time_point LastOwnerCheck;             // the thread that starts the process only
        Clock::time_point StopStart;
        std::vector<std::pair<std::string, uint32>> StopSteps;
        uint32 StopMs = 0, LastStopMarkMs = 0;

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

    // A JSON string in plain ASCII.  Whatever is not valid UTF-8 (a statement cut in the middle of a character, a name in another
    // encoding) becomes U+FFFD, so the file parses whatever a caught statement held
    std::string JsonString(std::string const& text)
    {
        std::string out = "\"";
        std::size_t const size = text.size();
        for (std::size_t i = 0; i < size;)
        {
            unsigned char c = static_cast<unsigned char>(text[i]);
            if (c == '"' || c == '\\')
            {
                out.push_back('\\');
                out.push_back(char(c));
                ++i;
                continue;
            }
            if (c >= 0x20 && c < 0x7F)
            {
                out.push_back(char(c));
                ++i;
                continue;
            }

            uint32 codePoint = c;
            std::size_t length = 1;
            if (c >= 0x80)
            {
                std::size_t more = (c >= 0xC2 && c <= 0xDF) ? 1 : (c >= 0xE0 && c <= 0xEF) ? 2 : (c >= 0xF0 && c <= 0xF4) ? 3 : 0;
                bool valid = more && i + more < size;
                uint32 value = more ? uint32(c) & (0x3Fu >> more) : 0;
                for (std::size_t k = 1; valid && k <= more; ++k)
                {
                    unsigned char next = static_cast<unsigned char>(text[i + k]);
                    valid = (next & 0xC0) == 0x80;
                    value = (value << 6) | (next & 0x3F);
                }
                if (valid && more == 2 && (value < 0x800 || (value >= 0xD800 && value <= 0xDFFF)))
                    valid = false;
                if (valid && more == 3 && (value < 0x10000 || value > 0x10FFFF))
                    valid = false;
                codePoint = valid ? value : 0xFFFD;
                length = valid ? more + 1 : 1;
            }

            if (codePoint >= 0x10000)
            {
                codePoint -= 0x10000;
                out += Acore::StringFormat("\\u{:04x}\\u{:04x}", 0xD800 + (codePoint >> 10), 0xDC00 + (codePoint & 0x3FF));
            }
            else
                out += Acore::StringFormat("\\u{:04x}", codePoint);
            i += length;
        }
        out.push_back('"');
        return out;
    }

    void WriteStatus()
    {
        Data& d = D();
        if (d.StatusFile.empty())
            return;

        // The file lock first, then the picture: two writers at once must not let the older picture land last (the 5 s thread
        // against the state a process writes as it ends)
        std::lock_guard<std::mutex> fileGuard(d.FileLock);
        std::string json;
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            json = Acore::StringFormat("{{\"schema\":1,\"pid\":{},\"owner\":{},\"state\":\"{}\",\"since\":{},\"detail\":{},\"load_ms\":{},\"takeover_ms\":{},\"port\":{},",
                GetPID(), JsonString(d.OwnerId), StateName(d.Current.load()), d.Since, JsonString(d.Detail), d.LoadMs, d.TakeoverMs, d.Port);
            json += Acore::StringFormat("\"claim_ms\":{},\"deferred_ms\":{},\"online_ms\":{},\"standby\":{},\"took_over\":{},\"epoch\":{},",
                d.ClaimMs, d.DeferredMs, d.OnlineMs, d.Standby ? "true" : "false", d.TookOver ? "true" : "false", d.HeldEpoch.load());
            json += Acore::StringFormat("\"guard\":{{\"mode\":{},\"refused_writes\":{},\"characters\":{},\"auth\":{},\"world_writes\":{},\"unlisted\":{},\"maps\":{},\"samples\":[",
                d.GuardMode.load(), d.RefusedWrites.load(), d.SeenCharacters.load(), d.SeenAuth.load(), d.WorldWrites.load(), d.Unlisted.load(), d.Maps.load());
            for (std::size_t i = 0; i < d.Samples.size(); ++i)
                json += (i ? "," : "") + JsonString(d.Samples[i]);
            json += "]},\"steps\":[";
            for (std::size_t i = 0; i < d.StepMs.size(); ++i)
                json += Acore::StringFormat("{}[{},{}]", i ? "," : "", JsonString(d.StepMs[i].first), d.StepMs[i].second);
            json += Acore::StringFormat("],\"fast_stop\":{},\"stop_ms\":{},\"stop_steps\":[", d.FastStop ? "true" : "false", d.StopMs);
            for (std::size_t i = 0; i < d.StopSteps.size(); ++i)
                json += Acore::StringFormat("{}[{},{}]", i ? "," : "", JsonString(d.StopSteps[i].first), d.StopSteps[i].second);
            json += "]}\n";
        }

        // written whole to another name and renamed, so a reader never sees half of it.  A failure is not worth stopping for: the
        // next write, 5 s later at most, tries again
        std::error_code error;
        std::string temporary = d.StatusFile + ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out)
                return;
            // its owner and group only, before anything is in it: the samples are statement text with its values
            std::filesystem::permissions(temporary, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read,
                std::filesystem::perm_options::replace, error);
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

    // Exit code 0 is a stop that was asked for (state "stopped"); anything else is a failure (state "failed")
    [[noreturn]] void Leave(std::string const& why, int exitCode)
    {
        sLog->SetSynchronous();             // with Log.Async.Enable the line below would wait for a thread that _Exit never lets run
        if (exitCode)
            LOG_FATAL("server.worldserver", "MWStandby: {} (exit code {})", why, exitCode);
        else
            LOG_INFO("server.worldserver", "MWStandby: {}", why);
        SetState(exitCode ? State::Failed : State::Stopped, why);
        std::fflush(nullptr);               // _Exit flushes nothing: what was printed reaches the console log
        // No destructor and no shutdown step of main() runs: whatever this process still held in memory or in a queue is not written
        std::_Exit(exitCode);
    }

    // A standby process that was asked to stop, or that an error stopped (World::StopNow), before it became the realm
    [[noreturn]] void LeaveStopped(char const* when)
    {
        int exitCode = World::GetExitCode();
        if (exitCode)
            Leave(Acore::StringFormat("stopped by an error {}: it was never the realm and wrote nothing", when), exitCode);
        Leave(Acore::StringFormat("stopped {}: it was never the realm and wrote nothing", when), 0);
    }

    // The exit code of a stop: what it was when main() was about to return.  After that the teardown of a thread may call StopNow
    // again and make a restart or an error look like an ordinary stop
    int StopExitCode()
    {
        Data& d = D();
        std::lock_guard<std::mutex> guard(d.Lock);
        return d.ExitCode >= 0 ? d.ExitCode : int(World::GetExitCode());
    }

    // exit() anywhere (a load error, a deferred step that gives up) and main()'s own return end here; Leave's _Exit does not
    void AtExit()
    {
        Data& d = D();
        std::string step;
        int exitCode = StopExitCode();
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            step = d.CurrentStep;
            if (d.Stopping)
            {
                d.StopMs = MsSince(d.StopStart);
                d.StopSteps.emplace_back("memory freed (stores, static objects)", d.StopMs - d.LastStopMarkMs);
            }
        }
        switch (d.Current.load())
        {
            case State::Loading:
            case State::Standby:
                SetState(State::Failed, "the process exited while loading");
                break;
            case State::TakingOver:
                SetState(State::Failed, step.empty() ? std::string("the process exited while it finished its start, after it had claimed the realm")
                    : Acore::StringFormat("the process exited in the start-up step '{}', after it had claimed the realm", step));
                break;
            case State::Active:
                SetState(exitCode == ERROR_EXIT_CODE ? State::Failed : State::Stopped, Acore::StringFormat("the process ended, exit code {}", exitCode));
                break;
            default:
                break;
        }
    }

    // The statements of the claim itself, on the thread that claims, pass a guard that is still in place
    thread_local bool t_claiming = false;

    // Called by MySQLConnection for every statement of every pool, on the thread that sends it
    bool Guard(MySQLConnectionInfo const& connection, std::string_view sql)
    {
        Data& d = D();
        int mode = d.GuardMode.load(std::memory_order_relaxed);
        if (!mode || !d.Guarding.load(std::memory_order_relaxed) || t_claiming)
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
            LOG_WARN("sql.mwstandby", "MWStandby guard [{}] {}{}: {}", where, what, counted ? "" : " (world)", text);
            logging = false;
        }

        return kind == Kind::Read || mode == 2;
    }

    // The owner row.  False: no table, or no row for this realm
    bool ReadOwner(std::string& owner, uint32& epoch, bool* tableExists = nullptr)
    {
        Data& d = D();
        bool exists = bool(LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'"));
        if (tableExists)
            *tableExists = exists;
        if (!exists)
            return false;
        QueryResult result = LoginDatabase.Query("SELECT owner, epoch FROM mw_release_owner WHERE realm_id = {}", d.RealmId);
        if (!result)
            return false;
        owner = (*result)[0].Get<std::string>();
        epoch = (*result)[1].Get<uint32>();
        return true;
    }

    // The owner row for a check, now.  No table (it was dropped under this process) is no answer: asking for the row itself would
    // be an error the database layer ends the process for
    QueryResult OwnerRowNow()
    {
        if (!LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'"))
            return QueryResult(nullptr);
        return LoginDatabase.Query("SELECT owner, epoch FROM mw_release_owner WHERE realm_id = {}", D().RealmId);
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

    // Makes this process the realm if `from` holds it now (empty: if nobody does).  Every process that becomes the realm comes through
    // here, one that finds its own name in the row included (from = its own id): the row is the name AND the epoch, each claim adds one
    // to the epoch, and the process that held the row before, whatever its name, finds an epoch that is not its own and leaves.
    // One statement, which changes the row only if it still is what was read; whether it changed a row says whose claim it was.
    // `fromEpoch`, when it is not negative: `from` must hold the realm at exactly that epoch (a takeover file that names it)
    bool Claim(std::string const& from, std::string& why, int64 fromEpoch = -1)
    {
        Data& d = D();
        struct Claiming
        {
            Claiming() { t_claiming = true; }
            ~Claiming() { t_claiming = false; }
        } claiming;

        bool tableExists = false;
        std::string owner;
        uint32 epoch = 0, wanted = 0;
        bool has = ReadOwner(owner, epoch, &tableExists);
        if (from.empty())
        {
            if (has)
            {
                why = Acore::StringFormat("the realm is owned by '{}', and nobody was to own it", owner);
                return false;
            }
            if (!tableExists)
                CreateOwnerTable();
            // A new row starts at the time, not at 1: a row that was deleted under a running owner and is made again must not get
            // the epoch that owner still holds
            wanted = uint32(std::max<int64>(Epoch(), 2));
            LoginDatabase.DirectExecute("INSERT IGNORE INTO mw_release_owner (realm_id, owner, epoch, since) VALUES ({}, '{}', {}, UNIX_TIMESTAMP())", d.RealmId, d.OwnerId, wanted);
        }
        else
        {
            if (!has || owner != from)
            {
                why = Acore::StringFormat("the realm is owned by '{}', not by '{}'", has ? owner : std::string("nobody"), from);
                return false;
            }
            if (fromEpoch >= 0 && int64(epoch) != fromEpoch)
            {
                why = Acore::StringFormat("the realm is owned by '{}' at epoch {}, not at epoch {}: that owner has become the realm again since the takeover was decided", owner, epoch, fromEpoch);
                return false;
            }
            wanted = epoch + 1;
            LoginDatabase.DirectExecute("UPDATE mw_release_owner SET owner = '{}', epoch = {}, since = UNIX_TIMESTAMP() WHERE realm_id = {} AND owner = '{}' AND epoch = {}",
                d.OwnerId, wanted, d.RealmId, from, epoch);
        }
        if (MySQLConnection::MWLastAffectedRows() != 1)
        {
            // A statement whose answer was lost with its connection is sent again, and the second time it matches nothing if the
            // first one got through.  Then the row is exactly what this process asked for.  Without a second sending, "no row
            // changed" is another process's claim, a moment earlier
            std::string nowOwner;
            uint32 nowEpoch = 0;
            if (!(MySQLConnection::MWLastWasResent() && ReadOwner(nowOwner, nowEpoch) && nowOwner == d.OwnerId && nowEpoch == wanted))
            {
                why = "the claim did not take: another process changed the realm's owner row at the same moment";
                return false;
            }
        }
        d.HeldEpoch.store(wanted);
        d.LastOwnerCheck = Clock::now();
        return true;
    }

    // Does the owner row still say this process is the realm?  True when it cannot be told (no answer, no row)
    bool StillOwner(QueryResult const& result, std::string& why)
    {
        if (!result)
            return true;
        Data& d = D();
        std::string owner = (*result)[0].Get<std::string>();
        uint32 epoch = (*result)[1].Get<uint32>();
        if (owner == d.OwnerId && epoch == d.HeldEpoch.load())
            return true;
        why = owner == d.OwnerId
            ? Acore::StringFormat("the realm is now owned by another process named '{}' (epoch {}, this process holds {})", owner, epoch, d.HeldEpoch.load())
            : Acore::StringFormat("the realm is now owned by '{}'", owner);
        return false;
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

    // Takes away a takeover file that is there before this process may be told anything.  The file may lie where this process
    // cannot delete it (the agent keeps it in a folder only root writes): then it is still there, and false is returned.
    // `removed`: there was one, and it is gone
    bool ClearTakeoverFile(bool& removed)
    {
        Data& d = D();
        std::error_code error;
        removed = std::filesystem::remove(d.TakeoverFile, error);
        return !std::filesystem::exists(d.TakeoverFile, error);
    }

    // {"from":"<owner id>"} or {"from":"<owner id>","epoch":<number>}.  False while the file is not complete.  `epoch` stays -1
    // when the file names none (or null)
    bool ReadTakeover(std::string const& path, std::string& from, int64& epoch)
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

        epoch = -1;
        std::size_t epochKey = text.find("\"epoch\"");
        if (epochKey != std::string::npos && epochKey < end)
        {
            std::size_t at = text.find(':', epochKey + 7);
            if (at == std::string::npos || at > end)
                return false;
            at = text.find_first_not_of(" \t\r\n", at + 1);
            if (at == std::string::npos)
                return false;
            if (text.compare(at, 4, "null") != 0)
            {
                std::size_t stop = text.find_first_not_of("0123456789", at);
                if (stop == at || stop == std::string::npos || stop - at > 10)
                    return false;
                epoch = std::strtoll(text.substr(at, stop - at).c_str(), nullptr, 10);
            }
        }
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
    d.FastStop = sConfigMgr->GetOption<bool>("MW.Standby.FastStop", false);
    if (!d.Standby && d.OwnerId.empty() && d.StatusFile.empty() && !d.FastStop)
        return true;                                    // nothing asked for: nothing here is reached again

    d.Started = Clock::now();
    std::atexit(&AtExit);

    // a configuration this process refuses: it ends with exit code 1 and, where it can, state "failed"
    auto refuse = [](char const* why)
    {
        LOG_FATAL("server.worldserver", "MWStandby: {}", why);
        SetState(State::Failed, why);
        return false;
    };

    if (!ValidOwnerId(d.OwnerId))
        return refuse("MW.Standby.OwnerId may hold letters, digits, '.', '_', ':' and '-' only, 64 at most");

    // The updater runs when the databases open: before the owner row can be read, through the mysql client, which the guard cannot
    // see, and it changes the schema under whichever process is the realm.  Whoever starts a process in standby or with an owner id
    // applies the release's updates first (plan 15.2)
    if ((d.Standby || !d.OwnerId.empty()) && sConfigMgr->GetOption<uint32>("Updates.EnableDatabases", 7) != 0)
        return refuse("a process in standby or with an owner id never runs the database updater. Set Updates.EnableDatabases = 0 for it");

    if (d.Standby)
    {
        // Without a name there is no claim and no later check: the file alone would make the process a second realm
        if (d.OwnerId.empty())
            return refuse("MW.Standby.Enabled needs MW.Standby.OwnerId: a standby process takes the realm over by claiming its owner row");
        if (d.TakeoverFile.empty())
            return refuse("MW.Standby.Enabled needs MW.Standby.TakeoverFile, or the process could never take over");
        d.DbAuth = DatabaseOf("LoginDatabaseInfo", "acore_auth");
        d.DbCharacters = DatabaseOf("CharacterDatabaseInfo", "acore_characters");
        d.DbWorld = DatabaseOf("WorldDatabaseInfo", "acore_world");
        d.GuardMode.store(sConfigMgr->GetOption<int32>("MW.Standby.Guard", 1));
        if (d.GuardMode.load() != 1)
            LOG_WARN("server.worldserver", "MWStandby: MW.Standby.Guard is {}: this standby process is NOT kept from writing to the databases", d.GuardMode.load());

        // a takeover file from an earlier operation would take this process over the moment it is ready.  One that cannot be
        // taken away is never obeyed later: the process does not start
        bool removed = false;
        if (!ClearTakeoverFile(removed))
            return refuse("a takeover file is there before this process has started and cannot be removed: remove it (MW.Standby.TakeoverFile), then start again");
        if (removed)
            LOG_WARN("server.worldserver", "MWStandby: removed a takeover file that was there before this process started ({})", d.TakeoverFile);

        d.Deferring.store(true);
        d.Guarding.store(true);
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
        return;                     // a status file only

    std::string owner;
    uint32 epoch = 0;
    bool has = ReadOwner(owner, epoch);

    if (d.Standby)
    {
        if (!has || owner != d.OwnerId)
        {
            LOG_INFO("server.worldserver", "MWStandby: realm {} is owned by '{}'", realmId, has ? owner : std::string("nobody"));
            return;
        }
        // It was the realm and stopped or crashed: it starts as an ordinary server
        LOG_INFO("server.worldserver", "MWStandby: '{}' already owns realm {}: starting as an ordinary server, not in standby", d.OwnerId, realmId);
        ASSERT(d.Deferred.empty());
        d.Guarding.store(false);
        MySQLConnection::SetMWStatementGuard(nullptr);
        d.GuardMode.store(0);
        d.Deferring.store(false);
        d.Standby = false;
        SetState(State::Loading, "loading (already the owner: not in standby)");
    }
    else if (has && owner != d.OwnerId)
        Leave(Acore::StringFormat("realm {} is owned by '{}', not by this process ('{}'): it must not run", realmId, owner, d.OwnerId), 3);

    // The row is absent or names this process.  It claims either way: if a process with the same name still runs, the new epoch
    // tells it so
    std::string why;
    if (!Claim(has ? d.OwnerId : std::string(), why))
        Leave(Acore::StringFormat("could not become the owner of realm {}: {}", realmId, why), 3);
    LOG_INFO("server.worldserver", "MWStandby: '{}' is the owner of realm {}, epoch {}", d.OwnerId, realmId, d.HeldEpoch.load());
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
    {
        // Only a takeover file that appears after this process has said "standby" is obeyed: one that came while it loaded is from
        // somebody who did not wait for it, or from an earlier operation
        bool removed = false;
        if (!ClearTakeoverFile(removed))
            Leave("a takeover file appeared while this process was loading and cannot be removed: it is not obeyed", 1);
        if (removed)
            LOG_WARN("server.worldserver", "MWStandby: removed a takeover file that appeared while this process was loading ({})", d.TakeoverFile);
    }
    SetState(State::Standby, Acore::StringFormat("ready: {} start-up steps wait for takeover", d.Deferred.size()));
    LOG_INFO("server.worldserver", "MWStandby: in standby after {} ms. {} steps deferred. Guard: {} characters and {} auth statements seen, {} unlisted, {} writes refused, {} maps created",
        d.LoadMs, d.Deferred.size(), d.SeenCharacters.load(), d.SeenAuth.load(), d.Unlisted.load(), d.RefusedWrites.load(), d.Maps.load());

    std::string from;
    int64 fromEpoch = -1;
    Clock::time_point lastPing = Clock::now();
    Clock::time_point firstSeen;
    bool seen = false;
    for (;;)
    {
        if (World::IsStopped())
            LeaveStopped("while in standby");

        std::error_code error;
        if (std::filesystem::exists(d.TakeoverFile, error))
        {
            if (!seen)
            {
                seen = true;
                firstSeen = Clock::now();
            }
            if (ReadTakeover(d.TakeoverFile, from, fromEpoch))
                break;
            if (MsSince(firstSeen) > 5000)
                Leave("the takeover file could not be read as {\"from\":\"<owner id>\",\"epoch\":<number>}", 1);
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
    // a stop that arrived with the takeover file, or right behind it, wins: nothing has been written yet
    if (World::IsStopped())
        LeaveStopped("as its takeover began");
    LOG_INFO("server.worldserver", "MWStandby: taking over from '{}'{}", from, fromEpoch >= 0 ? Acore::StringFormat(" at epoch {}", fromEpoch) : std::string());
    if (!ValidOwnerId(from))            // empty is allowed: "nobody owns the realm now" (a release from before the owner row)
        Leave("the takeover file names an owner that is not an owner id", 1);

    SetState(State::TakingOver, "claiming the realm");

    // World::Update keeps the game clock, and it has not run: without this the steps below (reset times, old mails, which game
    // events are on) would work with the time this process finished loading, which may be hours ago
    GameTime::UpdateGameTimers();

    // The claim is this process's first write anywhere, and the commit point of the swap (plan 6.4).  The guard stays in place until
    // it has taken (the claim's own statements pass by name, t_claiming): a claim that is refused leaves nothing written, by any thread
    std::string why;
    if (!Claim(from, why, fromEpoch))
        Leave("takeover refused, nothing was written: " + why, 3);
    d.Guarding.store(false);
    MySQLConnection::SetMWStatementGuard(nullptr);              // the realm pays nothing for the guard per statement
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
        {
            std::lock_guard<std::mutex> guard(d.Lock);
            d.CurrentStep = name;                   // a step that gives up with exit() is named in the status file (AtExit)
        }
        BeforeStep();
        Clock::time_point begin = Clock::now();
        step();
        uint32 ms = MsSince(begin);
        LOG_INFO("server.worldserver", "MWStandby: deferred step '{}' took {} ms", name, ms);
        std::lock_guard<std::mutex> guard(d.Lock);
        d.StepMs.emplace_back(name, ms);
        d.CurrentStep.clear();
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

    // Between its claim and here a process has loaded or run its start-up steps for seconds: it asks once more before it tells the
    // realm list where the realm is, and the statement itself is the owner's only
    ConfirmOwner("before the realm was set online");

    // The process that is the realm says where it listens, in the statement that makes the realm show online.  It also clears the
    // offline flag the stopped process left: the stock start does that in an earlier statement of its own
    LoginDatabase.DirectExecute("UPDATE realmlist SET flag = flag & ~{}, population = 0, port = {} WHERE id = '{}'{}",
        uint32(REALM_FLAG_VERSION_MISMATCH) | uint32(REALM_FLAG_OFFLINE), port, realm.Id.Realm, OwnerFence());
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
    ConfirmOwner("as it was about to serve");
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

    // The table first, then the row: a table that was dropped is no answer, and asking for a row of it would end the process
    d.OwnerQueries.AddCallback(LoginDatabase.AsyncQuery("SHOW TABLES LIKE 'mw_release_owner'")
        .WithChainingCallback([](QueryCallback& callback, QueryResult result)
    {
        if (result)
            callback.SetNextQuery(LoginDatabase.AsyncQuery(Acore::StringFormat("SELECT owner, epoch FROM mw_release_owner WHERE realm_id = {}", D().RealmId)));
    })
        .WithCallback([](QueryResult result)
    {
        // No answer (the database was away for a moment) is not a reason to stop a realm.  Another owner is: another process
        // has taken the realm and run its start-up clean-ups against the database, so what this one holds in memory is no longer
        // the truth and must not be saved over it (plan 6.4, "after the commit point A never resumes")
        std::string why;
        if (!StillOwner(result, why))
            Leave(why + ": stopping at once, without saving", 3);
    }));
}

void MWStandbyMgr::OnWorldLoopEnd()
{
    Data& d = D();
    if (d.Current.load() == State::Off)
        return;
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        d.Stopping = true;
        d.StopStart = Clock::now();
    }
    if (d.OwnerId.empty() || d.Current.load() != State::Active)
        return;

    // The world loop has ended and main() is about to save every player, clear the online flags and set the realm offline.  The
    // check in Update may be up to 5 s old: look once more before the first of those writes
    ConfirmOwner("at shutdown");
}

void MWStandbyMgr::ConfirmOwner(char const* when)
{
    Data& d = D();
    if (d.OwnerId.empty() || !d.HeldEpoch.load())
        return;
    d.LastOwnerCheck = Clock::now();
    std::string why;
    if (!StillOwner(OwnerRowNow(), why))
        Leave(Acore::StringFormat("{}: found {}, leaving at once without another write", why, when), 3);
}

void MWStandbyMgr::BeforeStep()
{
    Data& d = D();
    if (!d.HeldEpoch.load(std::memory_order_relaxed))
        return;
    // While the process starts only (its claim is seconds old and it writes as it goes); afterwards World::Update asks
    State state = d.Current.load(std::memory_order_relaxed);
    if ((state != State::Loading && state != State::TakingOver) || MsSince(d.LastOwnerCheck) < 1000)
        return;
    ConfirmOwner("while it was starting");
}

std::string MWStandbyMgr::OwnerFence()
{
    Data& d = D();
    if (d.OwnerId.empty() || !d.HeldEpoch.load())
        return {};
    if (!LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'"))        // no table: no fence, or the statement would be an error
        return {};
    return Acore::StringFormat(" AND EXISTS (SELECT 1 FROM mw_release_owner WHERE realm_id = {} AND owner = '{}' AND epoch = {})", d.RealmId, d.OwnerId, d.HeldEpoch.load());
}

bool MWStandbyMgr::FastStop() const
{
    return D().FastStop;
}

void MWStandbyMgr::StopMark(char const* name, bool beforeReturn /*= false*/)
{
    Data& d = D();
    if (d.Current.load(std::memory_order_relaxed) == State::Off)
        return;
    std::lock_guard<std::mutex> guard(d.Lock);
    if (beforeReturn)
        d.ExitCode = World::GetExitCode();
    if (!d.Stopping)
        return;
    uint32 now = MsSince(d.StopStart);
    d.StopSteps.emplace_back(name, now - d.LastStopMarkMs);
    d.LastStopMarkMs = now;
}

void MWStandbyMgr::AfterLastWrite()
{
    Data& d = D();
    StopMark("statements flushed, database pools closed");
    {
        std::lock_guard<std::mutex> guard(d.Lock);
        // only a stop that came through the world loop and the whole shutdown: an early return from main() takes the stock way
        if (!d.FastStop || !d.Stopping || d.Current.load() != State::Active)
            return;
        d.StopMs = MsSince(d.StopStart);
    }
    // Every write of a stop is done and acknowledged: the pools executed what was queued before they closed, and nothing can reach
    // a database any more.  What the stock exit does from here is free memory (the scripts, the stores, every static object)
    int exitCode = StopExitCode();
    SetState(exitCode == ERROR_EXIT_CODE ? State::Failed : State::Stopped, Acore::StringFormat("the process ended after its last write (fast stop), exit code {}", exitCode));
    std::fflush(nullptr);
    std::_Exit(exitCode);
}

void MWStandbyMgr::NoteMapCreated(uint32 mapId)
{
    Data& d = D();
    if (!d.Deferring.load(std::memory_order_relaxed))
        return;
    ++d.Maps;
    LOG_WARN("server.loading", "MWStandby guard: map {} was created before takeover (a standby process creates no map)", mapId);
}
