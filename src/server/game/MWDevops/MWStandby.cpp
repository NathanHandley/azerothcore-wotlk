/*
 * MergedWorlds devops: standby mode and takeover of a world server.  See MWStandby.h.
 */

#include "MWStandby.h"
#include "MWRollover.h"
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
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    enum class State : uint8 { Off, Loading, Standby, TakingOver, Active, Failed, Stopped, Sunset };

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
            case State::Sunset:     return "sunset";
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
        { Db::Auth,       "show columns from mw_release_owner like 'outgoing'", "whether the owner table has the rollover window's columns" },
        { Db::Auth,       "select owner, epoch, sunset, outgoing, outgoing_epoch from mw_release_owner where realm_id =", "the same row with the rollover window's columns" },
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

        // ---- the rollover window (plan 22) ----
        std::string SunsetFile;                       // set once in Initialize
        std::atomic<bool> HasRoles{ false };          // the owner table has the columns sunset, outgoing, outgoing_epoch
        std::atomic<bool> InSunset{ false };          // told to go into sunset
        std::atomic<bool> IsOutgoing{ false };        // the owner row names this process as the outgoing one
        std::atomic<bool> Beside{ false };            // this process is the realm and the row names an outgoing process
        std::atomic<bool> StepRefuse{ false };        // a start-up step runs whose writes to the characters database are refused
        std::atomic<bool> Record{ false };            // sunset: every write to the characters and auth databases is counted by table
        std::atomic<uint32> StepRefused{ 0 };
        std::map<std::string, uint32> SunsetWrites;   // (Lock) "characters update character_inventory" -> how often
        std::vector<std::string> BesideLog;           // (Lock) what a start beside an outgoing process skipped or kept from writing
        uint64 Floors[4] = { 0, 0, 0, 0 };            // item, mail, equipment set, pet: where this process's counters start at least
        uint64 Ceilings[4] = { 0, 0, 0, 0 };          // the same four: where this (outgoing) process's blocks end
        bool SunsetMarked = false;                    // world thread
        bool SunsetFileStale = false;                 // world thread: the file that began a sunset is still there after its cancel
        uint32 SunsetTimer = 0, BlockTimer = 0;       // world thread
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

    // A read of the schema, not of rows: whether a table or a column exists.  Modules ask this at load, in many shapes
    // (mod-rowow, mod-everquest, mod-cityofheroes, mod-gunbound, mod-meridian59: "select 1 / count(*) / exists (select 1 ...) /
    // table_name ... from information_schema.tables|columns", "show tables like", "show columns from ... like").  Like `desc `
    // below, only a database update changes the answer, and updates are applied before a standby process starts.  Every FROM of
    // the statement must name information_schema, and it joins nothing, so no row of a realm table is read through it
    bool IsSchemaRead(std::string const& text)
    {
        if (StartsWith(text, "show tables like ") || StartsWith(text, "show columns from "))
            return true;
        if (!StartsWith(text, "select ") || text.find(" join ") != std::string::npos || text.size() >= 400)        // 400: Normalized cut it
            return false;
        bool any = false;
        for (std::size_t at = text.find(" from "); at != std::string::npos; at = text.find(" from ", at + 6))
        {
            if (text.compare(at + 6, 19, "information_schema.") != 0)
                return false;
            any = true;
        }
        return any;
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
            // the rollover window (plan 22)
            json += Acore::StringFormat("],\"rollover\":{{\"roles\":{},\"sunset\":{},\"outgoing\":{},\"beside_outgoing\":{},\"step_writes_refused\":{},",
                d.HasRoles.load() ? "true" : "false", d.InSunset.load() ? "true" : "false", d.IsOutgoing.load() ? "true" : "false", d.Beside.load() ? "true" : "false",
                d.StepRefused.load());
            json += Acore::StringFormat("\"floors\":[{},{},{},{}],\"ceilings\":[{},{},{},{}],\"beside\":[", d.Floors[0], d.Floors[1], d.Floors[2], d.Floors[3],
                d.Ceilings[0], d.Ceilings[1], d.Ceilings[2], d.Ceilings[3]);
            for (std::size_t i = 0; i < d.BesideLog.size(); ++i)
                json += (i ? "," : "") + JsonString(d.BesideLog[i]);
            json += "],\"sunset_writes\":{";
            bool first = true;
            for (auto const& [key, count] : d.SunsetWrites)
            {
                json += Acore::StringFormat("{}{}:{}", first ? "" : ",", JsonString(key), count);
                first = false;
            }
            json += "}}}\n";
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
            case State::Sunset:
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
        if (t_claiming)
            return true;

        // The rollover window (plan 22).  A start-up step that runs beside an outgoing process: its writes to the characters database
        // are not made (they are clean-ups that delete what that process still holds in memory).  An outgoing process: what it
        // still writes is counted by table, so that the list of what it must refuse comes from what it does, not from a reading
        bool stepRefuse = d.StepRefuse.load(std::memory_order_relaxed), record = d.Record.load(std::memory_order_relaxed);
        if (stepRefuse || record)
        {
            std::string statement = Normalized(sql);
            if (KindOf(statement) == Kind::Write)
            {
                bool characters = connection.database == d.DbCharacters, auth = connection.database == d.DbAuth;
                if (stepRefuse && characters)
                {
                    ++d.StepRefused;
                    std::lock_guard<std::mutex> guard(d.Lock);
                    if (d.BesideLog.size() < 80)
                        d.BesideLog.push_back("not written: " + statement.substr(0, 160));
                    return false;
                }
                if (record && (characters || auth))
                {
                    // "insert into t", "replace into t", "update t", "delete from t": the verb and the table
                    std::size_t words = 0, end = 0;
                    // ("delete g from guild g left join ...": one word more)
                    std::size_t const wanted = StartsWith(statement, "update ") ? 2 : (StartsWith(statement, "delete ") && !StartsWith(statement, "delete from ")) ? 4 : 3;
                    while (end < statement.size() && words < wanted)
                    {
                        end = statement.find(' ', end + 1);
                        if (end == std::string::npos)
                            end = statement.size();
                        ++words;
                    }
                    std::string key = std::string(characters ? "characters " : "auth ") + statement.substr(0, std::min<std::size_t>(end, 80));
                    std::lock_guard<std::mutex> guard(d.Lock);
                    if (d.SunsetWrites.size() < 400 || d.SunsetWrites.count(key))
                        ++d.SunsetWrites[key];
                }
            }
        }

        if (!mode || !d.Guarding.load(std::memory_order_relaxed))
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
            if (kind == Kind::Read && IsSchemaRead(text))
                return true;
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

    // ---- the rollover window's columns (plan 22).  A table from before them has none: they are never asked for unless they are
    // there (a statement that names a missing column ends the process in the database layer) ----
    bool RolesExist()
    {
        Data& d = D();
        if (!d.HasRoles.load() && LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'") && LoginDatabase.Query("SHOW COLUMNS FROM mw_release_owner LIKE 'outgoing'"))
            d.HasRoles.store(true);
        return d.HasRoles.load();
    }

    // the same statements as the auth update that ships with this code; here for a database that has not had it yet.  Only a
    // process that is the realm comes here (never one in standby: it writes nothing)
    void EnsureRoles()
    {
        if (RolesExist())
            return;
        LoginDatabase.DirectExecute("ALTER TABLE `mw_release_owner` ADD COLUMN `sunset` TINYINT UNSIGNED NOT NULL DEFAULT 0, "
            "ADD COLUMN `outgoing` VARCHAR(64) NOT NULL DEFAULT '', ADD COLUMN `outgoing_epoch` INT UNSIGNED NOT NULL DEFAULT 0");
        RolesExist();
    }

    char const* OwnerRowSql()
    {
        return D().HasRoles.load() ? "SELECT owner, epoch, sunset, outgoing, outgoing_epoch FROM mw_release_owner WHERE realm_id = {}"
            : "SELECT owner, epoch FROM mw_release_owner WHERE realm_id = {}";
    }

    char const* const CounterNames[4] = { "item", "mail", "equipment_set", "pet" };
    uint64 const CounterBlocks[4] = { 2000000, 200000, 100000, 200000 };

    void CreateIdsTable()
    {
        // the same statement as the characters update that ships with this code
        CharacterDatabase.DirectExecute("CREATE TABLE IF NOT EXISTS `mw_release_ids` ("
            "`name` VARCHAR(32) NOT NULL, `next` BIGINT UNSIGNED NOT NULL, `ceiling` BIGINT UNSIGNED NOT NULL, `owner` VARCHAR(64) NOT NULL, "
            "`epoch` INT UNSIGNED NOT NULL, PRIMARY KEY (`name`)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci "
            "COMMENT='MergedWorlds devops: the id blocks of the outgoing world process in a rollover window'");
    }

    // The blocks the outgoing process `owner` (at `epoch`) wrote down when it went into sunset: this process's counters start above
    // them.  False: not all four are there
    bool ReadFloors(std::string const& owner, uint32 epoch)
    {
        Data& d = D();
        if (!CharacterDatabase.Query("SHOW TABLES LIKE 'mw_release_ids'"))
            return false;
        QueryResult result = CharacterDatabase.Query("SELECT name, ceiling FROM mw_release_ids WHERE owner = '{}' AND epoch = {}", owner, epoch);
        uint32 found = 0;
        if (result)
        {
            do
            {
                std::string name = (*result)[0].Get<std::string>();
                for (std::size_t i = 0; i < 4; ++i)
                    if (name == CounterNames[i])
                    {
                        d.Floors[i] = (*result)[1].Get<uint64>();
                        ++found;
                    }
            } while (result->NextRow());
        }
        return found == 4;
    }

    void NoteBeside(std::string const& line)
    {
        Data& d = D();
        LOG_INFO("server.worldserver", "MWStandby: beside an outgoing process: {}", line);
        std::lock_guard<std::mutex> guard(d.Lock);
        if (d.BesideLog.size() < 80)
            d.BesideLog.push_back(line);
    }

    // The guard is in the path of every statement only while something needs it
    void RefreshGuard()
    {
        Data& d = D();
        MySQLConnection::SetMWStatementGuard(d.Guarding.load() || d.StepRefuse.load() || d.Record.load() ? &Guard : nullptr);
    }

    // What a start-up step does when this process starts, or takes over, beside an outgoing process that still has players
    enum class BesideRule : uint8 { Run, Skip, NoWrites };

    BesideRule BesideRuleOf(std::string_view name)
    {
        // Not run: each only deletes or rewrites rows the outgoing process may hold in memory.  They run at the next ordinary start
        for (char const* skip : { "ClearOnlineAccounts", "CharacterDatabaseCleaner", "invalid mail items", "old mails", "mod-everquest: AlignRaidInstanceResetTimes" })
            if (name == skip)
                return BesideRule::Skip;
        // Run, for what they load, with their writes to the characters database not made: the deletes of rows above the highest
        // item id (the outgoing process has unsaved items there), and the orphan clean-ups of instances, guilds, teams and groups
        for (char const* quiet : { "SetHighestGuids", "instances", "guilds", "arena teams", "groups" })
            if (name == quiet)
                return BesideRule::NoWrites;
        return BesideRule::Run;
    }

    // The owner row for a check, now.  No table (it was dropped under this process) is no answer: asking for the row itself would
    // be an error the database layer ends the process for
    QueryResult OwnerRowNow()
    {
        if (!LoginDatabase.Query("SHOW TABLES LIKE 'mw_release_owner'"))
            return QueryResult(nullptr);
        return LoginDatabase.Query(OwnerRowSql(), D().RealmId);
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
    // `rollover` (plan 22): the process `from` is not stopped.  It stays, as the outgoing process, with the players it has: the
    // claim moves its name and epoch into the row's outgoing columns in the same statement, and takes only if that process has
    // marked the row (sunset = 1), which it does once it is in sunset mode and has written its id blocks down
    bool Claim(std::string const& from, std::string& why, int64 fromEpoch = -1, bool rollover = false)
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
            if (rollover)
            {
                if (from == d.OwnerId)
                {
                    why = "a rollover is from another process, and the takeover file names this one";
                    return false;
                }
                if (!RolesExist())
                {
                    why = "the owner table has no columns for a rollover window (the release's auth update was not applied)";
                    return false;
                }
                QueryResult roles = LoginDatabase.Query("SELECT sunset, outgoing FROM mw_release_owner WHERE realm_id = {}", d.RealmId);
                if (!roles || (*roles)[0].Get<uint8>() != 1 || !(*roles)[1].Get<std::string>().empty())
                {
                    why = Acore::StringFormat("'{}' has not marked the realm's row as in sunset, or the row already names an outgoing process: nothing may run beside it", from);
                    return false;
                }
                if (!ReadFloors(from, epoch))
                {
                    why = Acore::StringFormat("'{}' wrote down no id blocks (mw_release_ids): this process's counters could collide with its", from);
                    return false;
                }
                // MySQL assigns left to right: outgoing takes the old owner and epoch before they change
                LoginDatabase.DirectExecute("UPDATE mw_release_owner SET outgoing = owner, outgoing_epoch = epoch, sunset = 0, owner = '{}', epoch = {}, since = UNIX_TIMESTAMP() "
                    "WHERE realm_id = {} AND owner = '{}' AND epoch = {} AND sunset = 1 AND outgoing = ''", d.OwnerId, wanted, d.RealmId, from, epoch);
            }
            else if (RolesExist())
                // An ordinary claim ends whatever sunset the row was marked with (the process that marked it is gone, or this is it
                // starting again); the outgoing columns stay: a realm that starts again inside a window is still beside that process
                LoginDatabase.DirectExecute("UPDATE mw_release_owner SET owner = '{}', epoch = {}, sunset = 0, since = UNIX_TIMESTAMP() WHERE realm_id = {} AND owner = '{}' AND epoch = {}",
                    d.OwnerId, wanted, d.RealmId, from, epoch);
            else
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
        if (rollover)
        {
            d.Beside.store(true);
            NoteBeside(Acore::StringFormat("the realm was claimed in a rollover; '{}' stays as the outgoing process. Counters start at least at item {}, mail {}, equipment set {}, pet {}",
                from, d.Floors[0], d.Floors[1], d.Floors[2], d.Floors[3]));
        }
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
        bool roles = result->GetFieldCount() >= 5;
        std::string outgoing = roles ? (*result)[3].Get<std::string>() : std::string();
        if (owner == d.OwnerId && epoch == d.HeldEpoch.load())
        {
            // The realm.  Whether an outgoing process is still beside it is the row's word, each time it is read
            if (roles && d.Beside.load() != !outgoing.empty())
            {
                d.Beside.store(!outgoing.empty());
                NoteBeside(outgoing.empty() ? std::string("the row names no outgoing process any more: the window has ended, mail return and instance resets run again")
                    : Acore::StringFormat("the row names '{}' as the outgoing process", outgoing));
            }
            return true;
        }
        if (roles && outgoing == d.OwnerId && (*result)[4].Get<uint32>() == d.HeldEpoch.load())
        {
            // The outgoing process of a rollover window (plan 22): not the realm any more, and not to leave either.  It keeps the
            // players it has until they move or the window ends
            if (!d.IsOutgoing.exchange(true))
            {
                LOG_INFO("server.worldserver", "MWStandby: the realm is now owned by '{}'; this process is the outgoing one of a rollover window and keeps its players", owner);
                SetState(State::Sunset, Acore::StringFormat("outgoing: '{}' is the realm, this process keeps the players it has", owner));
            }
            return true;
        }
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
    d.SunsetFile = sConfigMgr->GetOption<std::string>("MW.Rollover.SunsetFile", "");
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

    if (!d.SunsetFile.empty() && d.OwnerId.empty())
        return refuse("MW.Rollover.SunsetFile needs MW.Standby.OwnerId: a process goes into sunset by marking the realm's owner row");

    d.DbAuth = DatabaseOf("LoginDatabaseInfo", "acore_auth");
    d.DbCharacters = DatabaseOf("CharacterDatabaseInfo", "acore_characters");
    d.DbWorld = DatabaseOf("WorldDatabaseInfo", "acore_world");

    if (!d.SunsetFile.empty())
    {
        // as for a takeover file: one that is there before this process runs is from an earlier operation
        std::error_code error;
        std::filesystem::remove(d.SunsetFile, error);
        std::filesystem::remove(d.SunsetFile + ".cancel", error);
        if (std::filesystem::exists(d.SunsetFile, error))
            return refuse("a sunset file is there before this process has started and cannot be removed: remove it (MW.Rollover.SunsetFile), then start again");
    }

    if (d.Standby)
    {
        // Without a name there is no claim and no later check: the file alone would make the process a second realm
        if (d.OwnerId.empty())
            return refuse("MW.Standby.Enabled needs MW.Standby.OwnerId: a standby process takes the realm over by claiming its owner row");
        if (d.TakeoverFile.empty())
            return refuse("MW.Standby.Enabled needs MW.Standby.TakeoverFile, or the process could never take over");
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

    // The rollover window (plan 22).  This process is the realm, so it may bring the owner table up to date.  And when the row
    // names an outgoing process, this is the realm starting again inside a window (it crashed, or its host came up again): that
    // process still has players, so this start is the one beside an outgoing process, whatever started it
    EnsureRoles();
    if (d.HasRoles.load())
    {
        QueryResult roles = LoginDatabase.Query("SELECT outgoing, outgoing_epoch FROM mw_release_owner WHERE realm_id = {}", realmId);
        if (roles && !(*roles)[0].Get<std::string>().empty())
        {
            std::string outgoing = (*roles)[0].Get<std::string>();
            if (!ReadFloors(outgoing, (*roles)[1].Get<uint32>()))
                Leave(Acore::StringFormat("the realm's row names '{}' as an outgoing process, and its id blocks are not written down (mw_release_ids): starting beside it "
                    "could give two items one id. End the window first (stop that process, clear the row's outgoing columns)", outgoing), 3);
            d.Beside.store(true);
            NoteBeside(Acore::StringFormat("this start finds '{}' named as the outgoing process. Counters start at least at item {}, mail {}, equipment set {}, pet {}",
                outgoing, d.Floors[0], d.Floors[1], d.Floors[2], d.Floors[3]));
        }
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
    bool rollover = false;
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
            {
                // {"from":..., "epoch":..., "mode":"rollover"}: the process named stays, as the outgoing one (plan 22)
                std::ifstream in(d.TakeoverFile, std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                std::size_t mode = text.find("\"mode\"");
                rollover = mode != std::string::npos && text.find("\"rollover\"", mode) != std::string::npos;
                break;
            }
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
    LOG_INFO("server.worldserver", "MWStandby: taking over from '{}'{}{}", from, fromEpoch >= 0 ? Acore::StringFormat(" at epoch {}", fromEpoch) : std::string(),
        rollover ? " in a rollover: that process stays, as the outgoing one" : "");
    if (rollover && sConfigMgr->GetOption<uint32>("CharacterDatabase.WorkerThreads", 1) != 1)
        Leave("a rollover needs CharacterDatabase.WorkerThreads = 1 (the order of a logout's writes is what tells the other process that a save has landed)", 1);
    if (!ValidOwnerId(from))            // empty is allowed: "nobody owns the realm now" (a release from before the owner row)
        Leave("the takeover file names an owner that is not an owner id", 1);

    SetState(State::TakingOver, "claiming the realm");

    // World::Update keeps the game clock, and it has not run: without this the steps below (reset times, old mails, which game
    // events are on) would work with the time this process finished loading, which may be hours ago
    GameTime::UpdateGameTimers();

    // The claim is this process's first write anywhere, and the commit point of the swap (plan 6.4).  The guard stays in place until
    // it has taken (the claim's own statements pass by name, t_claiming): a claim that is refused leaves nothing written, by any thread
    std::string why;
    if (!Claim(from, why, fromEpoch, rollover))
        Leave("takeover refused, nothing was written: " + why, 3);
    d.Guarding.store(false);
    RefreshGuard();              // the realm pays nothing for the guard per statement
    EnsureRoles();               // this process is the realm now: it may bring the owner table up to date (plan 22), as an ordinary start does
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
        if (!BeginStep(name.c_str()))
            continue;
        Clock::time_point begin = Clock::now();
        step();
        EndStep(name.c_str());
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
    State state = d.Current.load(std::memory_order_relaxed);
    if (d.OwnerId.empty() || (state != State::Active && state != State::Sunset))
        return;

    d.OwnerQueries.ProcessReadyCallbacks();

    // ---- the rollover window (plan 22) ----
    if (!d.SunsetFile.empty() && !d.InSunset.load(std::memory_order_relaxed))
    {
        d.SunsetTimer += diff;
        if (d.SunsetTimer >= 500)
        {
            d.SunsetTimer = 0;
            std::error_code error;
            if (!std::filesystem::exists(d.SunsetFile, error))
                d.SunsetFileStale = false;
            else if (!d.SunsetFileStale)
            {
                std::filesystem::remove(d.SunsetFile, error);
                BeginSunset();
            }
        }
    }
    else if (!d.SunsetFile.empty() && !d.IsOutgoing.load(std::memory_order_relaxed))
    {
        // The way back: a file beside the sunset file, while this process is still the realm
        d.SunsetTimer += diff;
        if (d.SunsetTimer >= 500)
        {
            d.SunsetTimer = 0;
            std::error_code error;
            if (std::filesystem::exists(d.SunsetFile + ".cancel", error))
            {
                std::filesystem::remove(d.SunsetFile + ".cancel", error);
                CancelSunset();
            }
        }
    }
    if (d.InSunset.load(std::memory_order_relaxed))
    {
        d.BlockTimer += diff;
        if (d.BlockTimer >= 5000)
        {
            d.BlockTimer = 0;
            // A block that is nearly used up ends the window for this process: everyone is saved and dropped, and returns on the realm
            uint64 now[4];
            sObjectMgr->MWGetCounters(now);
            for (std::size_t i = 0; i < 4; ++i)
                if (d.Ceilings[i] && now[i] + CounterBlocks[i] / 10 >= d.Ceilings[i] && !World::IsStopped())
                {
                    LOG_ERROR("server.worldserver", "MWStandby: the {} id block of this outgoing process is nearly used up ({} of {}): stopping, its players return on the realm",
                        CounterNames[i], now[i], d.Ceilings[i]);
                    World::StopNow(SHUTDOWN_EXIT_CODE);
                }
        }
    }

    d.OwnerCheckTimer += diff;
    if (d.OwnerCheckTimer < 5000)
        return;
    d.OwnerCheckTimer = 0;

    // The table first, then the row: a table that was dropped is no answer, and asking for a row of it would end the process
    d.OwnerQueries.AddCallback(LoginDatabase.AsyncQuery("SHOW TABLES LIKE 'mw_release_owner'")
        .WithChainingCallback([](QueryCallback& callback, QueryResult result)
    {
        if (result)
            callback.SetNextQuery(LoginDatabase.AsyncQuery(Acore::StringFormat(OwnerRowSql(), D().RealmId)));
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
    if (d.OwnerId.empty() || (d.Current.load() != State::Active && d.Current.load() != State::Sunset))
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
        if (!d.FastStop || !d.Stopping || (d.Current.load() != State::Active && d.Current.load() != State::Sunset))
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

// ---- the rollover window (plan 22) ----

bool MWStandbyMgr::Sunset() const
{
    return D().InSunset.load(std::memory_order_relaxed);
}

bool MWStandbyMgr::Outgoing() const
{
    return D().IsOutgoing.load(std::memory_order_relaxed);
}

bool MWStandbyMgr::BesideOutgoing() const
{
    return D().Beside.load(std::memory_order_relaxed);
}

// World thread.  The process is told to go into sunset: from here the jobs that belong to one process of a realm do not run in it,
// its id blocks are written down, and once what it had queued for the characters database has been executed it marks the realm's
// row.  Only then may another process claim the realm beside it (Claim, rollover)
// The sunset is given up and this process goes on as the realm it still is.  The row decides: the statement takes the mark
// back only while this process owns the row, and a rollover claim needs the mark in its own statement, so of a cancel and a
// claim at the same moment exactly one happens
void MWStandbyMgr::CancelSunset()
{
    Data& d = D();
    if (!d.InSunset.load() || d.IsOutgoing.load())
        return;
    LoginDatabase.DirectExecute("UPDATE mw_release_owner SET sunset = 0 WHERE realm_id = {} AND owner = '{}' AND epoch = {}", d.RealmId, d.OwnerId, d.HeldEpoch.load());
    std::string owner;
    uint32 epoch = 0;
    if (!ReadOwner(owner, epoch) || owner != d.OwnerId || epoch != d.HeldEpoch.load())
    {
        LOG_INFO("server.worldserver", "MWStandby: a cancel of the sunset came after another process had claimed the realm: this process stays in sunset");
        return;
    }
    std::error_code error;
    std::filesystem::remove(d.SunsetFile, error);
    d.SunsetFileStale = std::filesystem::exists(d.SunsetFile, error);
    d.InSunset.store(false);
    d.Record.store(false);
    d.SunsetMarked = false;
    for (uint64& ceiling : d.Ceilings)
        ceiling = 0;
    RefreshGuard();
    sMWRollover->OnSunsetCancelled();
    SetState(State::Active, "the sunset was cancelled: this process is the realm as before");
    LOG_INFO("server.worldserver", "MWStandby: the sunset was cancelled; the realm's jobs run again and logins are served");
}

void MWStandbyMgr::BeginSunset()
{
    Data& d = D();
    if (!RolesExist())
    {
        LOG_ERROR("server.worldserver", "MWStandby: a sunset was asked for and the owner table has no columns for a rollover window: not done");
        return;
    }
    if (sConfigMgr->GetOption<uint32>("CharacterDatabase.WorkerThreads", 1) != 1)
    {
        LOG_ERROR("server.worldserver", "MWStandby: a sunset was asked for and CharacterDatabase.WorkerThreads is not 1: not done");
        return;
    }
    d.InSunset.store(true);
    d.Record.store(true);
    RefreshGuard();

    uint64 now[4];
    sObjectMgr->MWGetCounters(now);
    CreateIdsTable();
    for (std::size_t i = 0; i < 4; ++i)
    {
        d.Ceilings[i] = now[i] + CounterBlocks[i];
        CharacterDatabase.DirectExecute("REPLACE INTO mw_release_ids (name, next, ceiling, owner, epoch) VALUES ('{}', {}, {}, '{}', {})",
            CounterNames[i], now[i], d.Ceilings[i], d.OwnerId, d.HeldEpoch.load());
    }
    LOG_INFO("server.worldserver", "MWStandby: in sunset. Id blocks: item {} to {}, mail {} to {}, equipment set {} to {}, pet {} to {}",
        now[0], d.Ceilings[0], now[1], d.Ceilings[1], now[2], d.Ceilings[2], now[3], d.Ceilings[3]);

    sMWRollover->OnSunsetBegin();        // who is here: the realm-to-be holds their logins until this process has saved them

    // One worker thread executes the characters queue in order: when this answer comes, everything queued before it has been run
    d.OwnerQueries.AddCallback(CharacterDatabase.AsyncQuery("SELECT 1").WithCallback([](QueryResult)
    {
        Data& d = D();
        if (!d.InSunset.load())
            return;          // the sunset was cancelled before its mark
        LoginDatabase.DirectExecute("UPDATE mw_release_owner SET sunset = 1 WHERE realm_id = {} AND owner = '{}' AND epoch = {}", d.RealmId, d.OwnerId, d.HeldEpoch.load());
        if (MySQLConnection::MWLastAffectedRows() != 1)
        {
            LOG_ERROR("server.worldserver", "MWStandby: the realm's row could not be marked as in sunset (this process is not its owner any more?)");
            return;
        }
        d.SunsetMarked = true;
        SetState(State::Sunset, "in sunset: the realm's row is marked, this process is still the realm until another claims it");
        LOG_INFO("server.worldserver", "MWStandby: the realm's row is marked as in sunset");
    }));
}

bool MWStandbyMgr::BeginStep(char const* name)
{
    BeforeStep();
    Data& d = D();
    if (!d.Beside.load(std::memory_order_relaxed))
        return true;
    switch (BesideRuleOf(name))
    {
        case BesideRule::Skip:
            NoteBeside(Acore::StringFormat("start-up step '{}' not run", name));
            return false;
        case BesideRule::NoWrites:
            d.StepRefuse.store(true);
            RefreshGuard();
            break;
        default:
            break;
    }
    return true;
}

void MWStandbyMgr::EndStep(char const* name)
{
    Data& d = D();
    if (d.StepRefuse.load())
    {
        // what the step queued is executed by the worker thread: it is waited for, so that the refusal ends with the step's own
        // statements and not in the middle of them
        for (uint32 quiet = 0; quiet < 3;)
        {
            quiet = CharacterDatabase.QueueSize() ? 0 : quiet + 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        d.StepRefuse.store(false);
        RefreshGuard();
        NoteBeside(Acore::StringFormat("start-up step '{}' run with its writes to the characters database not made ({} so far)", name, d.StepRefused.load()));
    }
    if (!d.Beside.load(std::memory_order_relaxed))
        return;
    std::string_view step(name);
    if (step == "SetHighestGuids" || step == "pet number")
    {
        // the counters were read from the tables' highest ids; the outgoing process holds higher ones in memory
        sObjectMgr->MWRaiseCounters(d.Floors);
        uint64 now[4];
        sObjectMgr->MWGetCounters(now);
        NoteBeside(Acore::StringFormat("after '{}' the counters are item {}, mail {}, equipment set {}, pet {}", name, now[0], now[1], now[2], now[3]));
    }
}

void MWStandbyMgr::NoteMapCreated(uint32 mapId)
{
    Data& d = D();
    if (!d.Deferring.load(std::memory_order_relaxed))
        return;
    ++d.Maps;
    LOG_WARN("server.loading", "MWStandby guard: map {} was created before takeover (a standby process creates no map)", mapId);
}
