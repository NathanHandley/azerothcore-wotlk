/*
 * MergedWorlds devops: standby mode and takeover of a world server (DevOpsNotes/plan.md sections 6.3 and 15.2, milestone M7).
 *
 * A world server started with MW.Standby.Enabled = 1 loads everything that does not come from the characters or auth database and then
 * waits.  It is not the realm: it opens no port for players, runs none of World::Update, and writes to no database.  When the file named
 * by MW.Standby.TakeoverFile appears it claims the realm (one row in the auth database, a compare-and-set on the owner's name and an
 * epoch that every claim raises), runs the start-up steps it put off, in their original order, and goes on into the ordinary start:
 * the port, the realm list, the world loop.  A process that is the realm reads the row every 5 s and once more when its world loop
 * ends; if the row no longer holds its name and its epoch, it leaves at once and saves nothing.  The old release's
 * process has been stopped by then; what a deployment saves is the long static load, which was done while the old process still served.
 *
 * What may not run before takeover is not kept as a list here.  A guard sits where every pool of the core and of the modules sends its
 * statements (MySQLConnection, one hook).  Before takeover it records every statement against the characters and auth databases, reads
 * included (a read before takeover is a stale cache or a stale counter afterwards), and refuses every write to any database, the world
 * schema too (two releases with the same world data share one).  A start-up step that trips the guard is wrapped in MW_STANDBY_DEFER
 * where it stands; the acceptance test (devops/selftest/m7_core.py) starts a standby process and fails when the guard saw anything that
 * is not on the short list in MWStandby.cpp.  So a new start-up write or counter in anyone's code fails that test by itself.
 *
 * With the keys unset nothing here is reached: no guard is installed, MW_STANDBY_DEFER runs its code in place, no file is written and no
 * table is needed.
 */

#ifndef MW_STANDBY_H
#define MW_STANDBY_H

#include "Common.h"
#include <functional>
#include <string>

class AC_GAME_API MWStandbyMgr
{
public:
    static MWStandbyMgr* instance();

    // worldserver Main, before the databases open: reads the keys and installs the guard.  False: the process must not start
    bool Initialize();

    // worldserver StartDB, once the pools are open and the realm id is known.  Decides from the owner row what this process is: an
    // ordinary server, a standby one, or one that must not run at all (it then exits here, with exit code 3, having written nothing)
    void OnDatabasesOpen(uint32 realmId);

    // True from Initialize until takeover in a process that started in standby
    bool Deferring() const;

    // Puts a start-up step off until takeover.  Use MW_STANDBY_DEFER
    void Defer(char const* name, std::function<void()>&& step);

    // World::SetInitialWorldSettings, where the load that needs no characters or auth data ends.  In a standby process this is where it
    // waits, takes over and runs the deferred steps; in any other it returns at once
    void WaitForTakeover();

    // worldserver Main, where the realm is set online.  With an owner id the process also writes its own port into the realm's row,
    // in the same statement.  False: no owner id, the caller runs the stock statement
    bool SetRealmOnline(uint16 port);

    // After a part of the start that follows the takeover: its time goes into the status file's "steps", so that a takeover can be
    // read afterwards (what did the realm's players wait for).  Does nothing in a process that did not take over
    void Mark(char const* name);

    // worldserver Main, right before the world loop: from here a login is served
    void OnWorldLoopStart();

    // World::Update: an active process that no longer owns the realm stops at once, without saving
    void Update(uint32 diff);

    // worldserver Main, right after the world loop has ended: the same question once more, before the shutdown's first write
    void OnWorldLoopEnd();

    // The same question at any other moment (the caller's thread; one small read): a process that holds the realm's epoch and no
    // longer finds it in the owner row leaves at once, exit code 3, with nothing more written.  `when` goes into the reason
    void ConfirmOwner(char const* when);
    // MW_STANDBY_DEFER, before a start-up step that runs in place: ConfirmOwner, once a second at most, while the process starts
    void BeforeStep();
    // " AND EXISTS (<this process's owner row>)", for a statement on the auth database that only the realm's owner may make; empty
    // for a process without an owner id
    std::string OwnerFence();

    // MW.Standby.FastStop: when the process is told to stop it does everything a stop writes, in the stock order (players saved,
    // online flags, the uptime row, the modules' shutdown hooks, maps unloaded, every queued statement executed and the pools
    // closed), and ends there with _Exit instead of freeing its memory piece by piece.  Off: a stop is exactly the stock one
    bool FastStop() const;
    // worldserver Main, in the shutdown: the time since the world loop ended goes into the status file's "stop_steps"
    // `beforeReturn`: the last one before main() returns; the exit code is taken then (a thread's teardown may change it later)
    void StopMark(char const* name, bool beforeReturn = false);
    // worldserver Main, when the database pools have been closed: with FastStop, the end of the process
    void AfterLastWrite();

    // MapMgr: a standby process creates no map (respawn times and corpses load with one)
    void NoteMapCreated(uint32 mapId);

    // ---- The rollover window (DevOpsNotes/plan.md section 22): for a while two processes of one realm run on one characters
    // database.  The OUTGOING one (the old release) keeps the players it has, in sunset mode; the other is the realm and takes
    // every new login.  All of it is off unless MW.Rollover.SunsetFile is set or a takeover file says "mode":"rollover" ----

    // This process has been told to go into sunset (it may still be the realm for a moment): the jobs that belong to one process
    // of a realm only (auction expiry, mail return, instance resets, guild caps, the calendar, game events) no longer run in it
    bool Sunset() const;
    // The owner row names this process as the outgoing one: it is no longer the realm.  Its stop clears nobody else's online flag
    bool Outgoing() const;
    // This process is the realm while an outgoing process still has players: the start-up clean-ups that would delete under that
    // process are skipped or made to write nothing, id counters start above its blocks, and mail return and instance resets wait
    bool BesideOutgoing() const;
    // Around every start-up step that MW_STANDBY_DEFER names, whether it runs in place or at a takeover.  BeginStep false: the
    // step is not run (beside an outgoing process)
    bool BeginStep(char const* name);
    void EndStep(char const* name);

private:
    void BeginSunset();
    void CancelSunset();
public:

private:
    MWStandbyMgr() = default;
};

#define sMWStandby MWStandbyMgr::instance()

// Runs the code in place, or at takeover when this process is in standby.  The code may use the locals of World::SetInitialWorldSettings
// and of main() (both are still on the stack at takeover); anywhere else it must use none.
#define MW_STANDBY_DEFER(name, ...) \
    do { \
        if (sMWStandby->Deferring()) \
            sMWStandby->Defer(name, [&]() { __VA_ARGS__; }); \
        else if (sMWStandby->BeginStep(name)) \
        { \
            __VA_ARGS__; \
            sMWStandby->EndStep(name); \
        } \
    } while (0)

#endif
