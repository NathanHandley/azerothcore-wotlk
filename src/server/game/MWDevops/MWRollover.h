/*
 * MergedWorlds devops: moving players in a rollover window (DevOpsNotes/plan.md section 22; the two roles are in MWStandby.h).
 *
 * In a window the OUTGOING process (the old release) keeps the players it has and the realm (the new release) takes every login.
 * A player goes from the one to the other the way a dropped connection does: the outgoing process saves the character, logs it
 * out and closes the connection, and the client returns by itself, onto the realm.  Nothing is copied between the processes: both
 * work on one characters database, and the realm reads the character only after the outgoing process's save has landed.
 *
 * What tells the realm that it has landed is a table in the characters database, mw_release_held: one row per account that has
 * a character in the outgoing process.  The process writes the rows when it goes into sunset, before it marks the realm's owner
 * row (so the realm, which may only claim after that mark, finds them all), takes no login from then on, and deletes an account's
 * row with a statement queued behind that account's logout save (one worker thread: the delete runs after the save).  The realm
 * holds a login whose account has a row, and marks the row as asked for; the outgoing process moves that account's session.
 *
 * The outgoing process moves a player when the player's zone changes or a teleport to another map starts (both only once the
 * client has said that it holds the whole new release), when the player asks, when the account logs in on the realm, when the
 * connection is lost, and after a logout.  A teleport to another map never happens in it: the destination is written over the
 * saved position, so the player arrives on the realm where they were going.  A player whose client is not ready stays, and is
 * refused maps that would make a new instance.
 *
 * The outgoing process refuses what would change state both processes hold in memory or count ids for (Refuses, by opcode,
 * before the handler; Closed, inside two handlers).  Game master commands and the console are not refused.
 *
 * All of it does nothing in a process that is neither in sunset nor the realm beside an outgoing process.
 */

#ifndef MW_ROLLOVER_H
#define MW_ROLLOVER_H

#include "Common.h"
#include <string>

class Player;
class WorldPacket;
class WorldSession;

class AC_GAME_API MWRolloverMgr
{
public:
    static MWRolloverMgr* instance();

    // MWStandbyMgr::BeginSunset, world thread, before the characters queue is waited for: the rows of mw_release_held
    void OnSunsetBegin();
    // The sunset was cancelled: nobody is held any more
    void OnSunsetCancelled();
    // World::Update, world thread
    void Update(uint32 diff);

    // WorldSession::HandlePlayerLoginOpcode and the delayed login, world thread.  True: this login must wait (the account has a
    // character whose save in the outgoing process has not landed, or this process is in sunset and takes no login)
    bool LoginHeld(WorldSession* session);

    // Player::UpdateZone, any thread
    void OnZoneChanged(Player* player, uint32 oldZone, uint32 newZone);
    // Player::TeleportTo for another map, any thread.  False: the teleport does not happen in this process
    bool OnFarTeleport(Player* player, uint32 mapId, float x, float y, float z, float orientation);
    // WorldSession::LogoutPlayer, world thread: right after the logout save has been queued, and when the player is gone
    void AfterLogoutSave(Player* player);
    void OnPlayerLeft(uint32 accountId, uint32 guidLow);
    // WorldSession::Update, before a packet's handler, any thread.  True: the packet is not handled.  In an outgoing process:
    // what would change state that the realm holds too (the auction house, sending mail, guilds, groups, queues, the calendar,
    // petitions, tickets).  In the realm: changes to the characters of an account whose character is still in the outgoing process
    bool Refuses(WorldSession* session, WorldPacket const& packet);
    // Inside a handler, for what the opcode alone does not tell (a mail's item that is paid on delivery, a repair from the guild
    // bank).  True: this is an outgoing process, the player has been told, the handler does nothing
    bool Closed(WorldSession* session, char const* feature);

    // WorldSession::HandleMessagechatOpcode, an addon whisper.  True: it was for this code ("MWRO\tready", "notready", "hello",
    // "move").  All but "move" are answered with "MWRO\told" (this is the outgoing process) or "MWRO\tlive", as a whisper from
    // the player to itself; "old" is also sent to everyone here at the moment this process becomes the outgoing one
    bool OnAddonMessage(WorldSession* session, std::string const& message);

private:
    MWRolloverMgr() = default;
    void Move(uint32 accountId, char const* why);
};

#define sMWRollover MWRolloverMgr::instance()

#endif
