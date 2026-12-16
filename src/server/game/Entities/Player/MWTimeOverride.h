/*
 * MergedWorlds T334: `.mwtime`, a GM's own client at a chosen time of day (cs_mwtime.cpp).
 *
 * The client's whole day/night look (sky, light, the astral look's night weight) follows its game clock, which only SMSG_LOGIN_SETTIMESPEED
 * sets: packed time, speed in game minutes per real second (the client clamps it to 1/60..60, so it cannot be stopped), uint32 0.  The core
 * sends it in Player::SendInitialPacketsBeforeAddToMap, at login and again on every far teleport (the worldport ack).  `.mwtime` sends that
 * packet to the GM's own session only, and keeps an override here so the next teleport sends it again instead of the real clock.  Nothing on
 * the server changes: GameTime, game events and every other player are untouched.
 *
 * The override is an entry in the Player's CustomData (key MWTIME_OVERRIDE_KEY), not a Player field: Player is the shared hot class and gets
 * no new member for a GM tool; the map is empty for nearly every player (Get returns at once) and is only read at login and on a far
 * teleport.  It dies with the Player, so it ends at logout; a reconnect while the character is still in the world
 * (WorldSession::HandlePlayerLoginToCharInWorld reuses the Player and calls this send) keeps it and sends it to the new client.  Written by the command (CMSG_MESSAGECHAT, PROCESS_THREADUNSAFE: the world
 * thread) and read by SendInitialPacketsBeforeAddToMap (login and MSG_MOVE_WORLDPORT_ACK, also handled on the world thread).
 *
 * With no override MWTimeOverrideApply returns the packet untouched, so the core's send is byte-identical to the stock one.  Its debug line
 * (logger server.mwtime, off unless `Logger.server.mwtime=5,Server`) prints the 12 bytes sent either way, for the proof.
 *
 * Limit: mod-TimeIsTime, when enabled, replaces this clock.  Its OnPlayerSendInitialPacketsBeforeAddToMap hook runs right after this send,
 * so on every login and teleport to an accelerated map the module's clock wins at once (the override holds only on its standard-time maps),
 * and its accelerated-midnight realign resends too.  And `.mwtime real` on an accelerated map sends real time at real speed while the
 * module's own record still says the client holds its accelerated clock, so the client stays on real-speed time until a teleport.  The
 * module is off on every env today (TimeIsTime.Enable = 0), but its shipped default config (and its code default) have it on.
 */

#ifndef MW_TIME_OVERRIDE_H
#define MW_TIME_OVERRIDE_H

#include "DataMap.h"
#include "GameTime.h"
#include "Log.h"
#include "Opcodes.h"
#include "Player.h"
#include "Util.h"
#include "WorldPacket.h"

static char const* const MWTIME_OVERRIDE_KEY = "MWTimeOverride";
static char const* const MWTIME_LOG = "server.mwtime";

struct MWTimeOverride : public DataMap::Base
{
    time_t baseShown = 0;     // the time of day sent with the command (today's date)
    time_t baseReal  = 0;     // the real epoch second it was sent at
    float  rate      = 1.0f;  // game minutes per real minute: 1 = real time (the client's slowest), else a day speed

    time_t ShownAt(time_t realNow) const { return baseShown + time_t(double(realNow - baseReal) * double(rate)); }
};

// Builds the clock packet as the core does, at the given time and rate (1 = the core's own 0.01666667 game minutes a second).
inline void MWTimeOverrideBuild(WorldPacket& data, time_t clientTime, float rate)
{
    data.Initialize(SMSG_LOGIN_SETTIMESPEED, 4 + 4 + 4);
    data.AppendPackedTime(clientTime);
    data << float(0.01666667f) * rate;
    data << uint32(0);
}

inline void MWTimeOverrideLog(Player const* player, char const* cause, WorldPacket const& data)
{
    LOG_DEBUG(MWTIME_LOG, "MWTime: clock send to {} (map {}): {} | bytes {}", player->GetName(), player->GetMapId(), cause,
              data.empty() ? std::string() : Acore::Impl::ByteArrayToHexStr(data.contents(), data.size()));
}

// The core's clock send (Player::SendInitialPacketsBeforeAddToMap): with an override, the packet is rebuilt as the override projected to now;
// with none it is returned as it came.
inline WorldPacket const* MWTimeOverrideApply(Player* player, WorldPacket* data)
{
    if (MWTimeOverride const* mwTime = player->CustomData.Get<MWTimeOverride>(MWTIME_OVERRIDE_KEY))
    {
        MWTimeOverrideBuild(*data, mwTime->ShownAt(GameTime::GetGameTime().count()), mwTime->rate);
        MWTimeOverrideLog(player, "login/teleport, .mwtime override", *data);
    }
    else
        MWTimeOverrideLog(player, "login/teleport, the core's clock (no override)", *data);

    return data;
}

#endif
