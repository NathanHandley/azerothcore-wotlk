/*
 * MergedWorlds class system: the selftest (.mwclass selftest; scratch\lane\selftest\PLAN.md and DESIGN-CHECK.md, phase 1).
 *
 * A class-system regression run inside the worldserver, with no client.  The runner owns one socket-less (headless) WorldSession for the one
 * character of MW.SelfTest.Characters, logs it in and out through the stock login path (WorldSession::QueryPlayerLogin, HandlePlayerLoginFromDB,
 * LogoutPlayer), runs the real WorldSession::Update for it every world update (DESIGN-CHECK M1), answers the teleports a client would answer
 * (M2), and drives the class switch engine through the same console commands the rig's `mw gm` types.  Every result is a line
 *
 *     MWST <run> <case>[/<check>] PASS|FAIL <detail>
 *
 * to the logger server.mwselftest and to <logs>/mwselftest/run-<run>.txt, and one line MWST <run> SUMMARY pass N fail M time S at the end.
 *
 * Safety (all of them, always):
 *   - MW.SelfTest.Enable, read at startup only: with 0 nothing of this is registered but the command, which refuses.
 *   - MW.SelfTest.Characters: exact guid:name:account triples; the name and the account must match the characters table or nothing runs.
 *   - Console and SOAP only: a player's chat command is refused whatever its security (the handler has a session).
 *   - Refused while any session or any player is in the world (phase 1), while the account holds a character outside the allow list, while
 *     MW-DEVOPS standby, sunset, rollover or handoff could act, and while CharacterDatabase.WorkerThreads is not 1; the run aborts if one of
 *     these changes, or as soon as any session exists.  While a run is active every character-list opcode of the held account (the list,
 *     create, delete, rename, customize, faction and race change, the login) is refused (a ServerScript's CanPacketReceive: no core change).
 *   - Before its first write the run captures every row of the character (and of its account's shared tables) into a marker file,
 *     <logs>/mwselftest/snapshot-<guid>.mwst (not SQL; hashed; every row a literal list, validated against the row set before use); each
 *     case starts from that state, the run ends by restoring it (one transaction whose result is checked, then a digest of every row against
 *     the capture), and the marker goes only when that digest matched.  A run refuses while a marker is on disk; only an explicit
 *     `.mwclass selftest restore` applies one, and only to the same character (its creation_date).
 *
 * Threads: everything here runs on the world thread (the command in World::ProcessCliCommands, the tick in WorldScript::OnUpdate, after the
 * maps were updated and joined), except RefusesLogin, which reads one atomic.  The class switch itself, the arrival check and the session's
 * map-filtered update run on the map threads as for any player.
 */

#ifndef MW_SELFTEST_H
#define MW_SELFTEST_H

#include "Define.h"
#include <atomic>
#include <memory>
#include <string>
#include <vector>

class MWSelfTestRunner;

class AC_GAME_API MWSelfTestMgr
{
public:
    static MWSelfTestMgr* instance();

    // AddSC of the command file, once, at startup: MW.SelfTest.Enable and MW.SelfTest.Characters.  Never read again (.reload config does not)
    void LoadConfig();
    [[nodiscard]] bool IsEnabled() const { return _enabled; }
    // MW-DEV G-TOOLS (Lane Core ruling (b), 2026-12-19): MW.TestTools.Enable, read with MW.SelfTest.* at startup only: the rig's packet and no-save
    // tools (.mwinv packet, .mwinv nosave).  Its own key, so the case stage keeps MW.SelfTest.Enable at 0 (that key also registers the selftest
    // scripts and the stand-in appearance handlers).  Never on Live
    [[nodiscard]] bool IsTestToolsEnabled() const { return _testToolsEnabled; }
    // Why the configuration refuses every run (empty: it does not)
    [[nodiscard]] std::string const& GetConfigError() const { return _configError; }

    // The command's subcommands (world thread).  Each writes what it has to say into out
    void ListCases(std::vector<std::string>& out) const;
    bool StartRun(std::string const& what, std::vector<std::string>& out);
    void Status(std::vector<std::string>& out) const;
    bool Abort(std::vector<std::string>& out);
    bool StartRestore(std::vector<std::string>& out);

    // WorldScript hooks (world thread)
    void OnStartup();
    void Update(uint32 diff);
    void OnShutdown();

    // ServerScript::CanPacketReceive for the character-list opcodes of a client (any thread: it reads one atomic).  True: refuse it
    [[nodiscard]] bool RefusesLogin(uint32 accountId) const;

    // The allow-listed character (phase 1: exactly one)
    struct Target
    {
        uint32 guid = 0;
        std::string name;
        uint32 account = 0;
    };

private:
    MWSelfTestMgr();
    ~MWSelfTestMgr();

    bool _enabled = false;
    bool _testToolsEnabled = false;
    std::string _configError;
    Target _target;
    uint32 _nextRunId = 1;
    std::atomic<uint32> _heldAccount{ 0 };
    std::unique_ptr<MWSelfTestRunner> _runner;
    std::vector<std::string> _lastSummary;

    friend class MWSelfTestRunner;
};

#define sMWSelfTest MWSelfTestMgr::instance()

#endif
