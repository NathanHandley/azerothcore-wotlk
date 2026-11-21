/*
 * MergedWorlds devops: moving players in a rollover window.  See MWRollover.h.
 */

#include "MWRollover.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWStandby.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <map>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <vector>

namespace
{
    struct Poll
    {
        uint32 At = 0;
        bool Held = false;
    };

    struct Data
    {
        std::mutex Lock;                                    // Ready, Queue, Moving, Dest: written from map threads too
        std::set<uint32> Ready;                             // accounts whose client holds the whole new release
        std::vector<std::pair<uint32, char const*>> Queue;  // accounts to move, and why
        std::set<uint32> Moving;                            // accounts whose session has been told to go
        std::map<uint32, WorldLocation> Dest;               // character -> where its vetoed teleport was going

        // world thread only
        std::set<uint32> Leaving;                           // accounts whose player has logged out here: the row goes when the save is in
        std::map<uint32, Poll> Polls;                       // the realm: account -> the last answer of mw_release_held
        uint32 Timer = 0;
        uint32 Moved = 0;
    };

    Data& D()
    {
        static Data d;
        return d;
    }

    char const* const CreateHeld =
        "CREATE TABLE IF NOT EXISTS mw_release_held ("
        "account INT UNSIGNED NOT NULL, "
        "ask TINYINT UNSIGNED NOT NULL DEFAULT 0, "
        "PRIMARY KEY (account)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 "
        "COMMENT='MergedWorlds devops: accounts with a character in the outgoing process of a rollover window'";
}

MWRolloverMgr* MWRolloverMgr::instance()
{
    static MWRolloverMgr mgr;
    return &mgr;
}

void MWRolloverMgr::OnSunsetBegin()
{
    Data& d = D();
    std::set<uint32> accounts;
    for (auto const& [id, session] : sWorldSessionMgr->GetAllSessions())
        if (session->GetPlayer() || session->PlayerLoading())
            accounts.insert(session->GetAccountId());
    {
        // a player whose connection was lost a moment ago is still in the world, on a session that is in no list
        std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            if (player && player->GetSession())
                accounts.insert(player->GetSession()->GetAccountId());
    }

    CharacterDatabase.DirectExecute(CreateHeld);
    CharacterDatabase.DirectExecute("DELETE FROM mw_release_held");
    std::string values;
    for (uint32 account : accounts)
    {
        values += Acore::StringFormat("{}({})", values.empty() ? "" : ", ", account);
        if (values.size() > 60000)
        {
            CharacterDatabase.DirectExecute("REPLACE INTO mw_release_held (account) VALUES " + values);
            values.clear();
        }
    }
    if (!values.empty())
        CharacterDatabase.DirectExecute("REPLACE INTO mw_release_held (account) VALUES " + values);
    d.Leaving.clear();
    LOG_INFO("server.worldserver", "MWRollover: {} accounts have a character in this process; it takes no login from here on", accounts.size());
}

void MWRolloverMgr::Move(uint32 accountId, char const* why)
{
    Data& d = D();
    WorldSession* session = sWorldSessionMgr->FindSession(accountId);
    WorldSession* offline = sWorldSessionMgr->FindOfflineSession(accountId);
    if (session && !session->IsKicked())
    {
        // Closed without a logout packet: to the client this is a lost connection with a character in the world, the one case
        // in which it returns by itself.  The session is deleted at the next session update, and its player saved with it
        LOG_INFO("server.worldserver", "MWRollover: account {} moves to the realm ({})", accountId, why);
        session->KickPlayer(Acore::StringFormat("rollover window: {}", why));
        ++d.Moved;
    }
    if (offline && !offline->IsKicked())
        offline->SetKicked(true);
    std::lock_guard<std::mutex> lock(d.Lock);
    if (session || offline)
        d.Moving.insert(accountId);
}

void MWRolloverMgr::Update(uint32 diff)
{
    if (!sMWStandby->Sunset())
        return;
    Data& d = D();

    // An account's row goes when its logout save is in: the delete is queued behind the save (one worker thread)
    for (auto itr = d.Leaving.begin(); itr != d.Leaving.end();)
    {
        if (Player::IsAccountBankLogoutSavePending(*itr))
        {
            ++itr;
            continue;
        }
        CharacterDatabase.Execute("DELETE FROM mw_release_held WHERE account = {}", *itr);
        itr = d.Leaving.erase(itr);
    }

    if (!sMWStandby->Outgoing())
        return;

    std::vector<std::pair<uint32, char const*>> queue;
    {
        std::lock_guard<std::mutex> lock(d.Lock);
        queue.swap(d.Queue);
    }
    for (auto const& [account, why] : queue)
        Move(account, why);

    d.Timer += diff;
    if (d.Timer < 1000)
        return;
    d.Timer = 0;

    // Nobody stays here without a character in the world: the character list, a new character, a login are the realm's
    for (auto const& [id, session] : sWorldSessionMgr->GetAllSessions())
        if (!session->GetPlayer() && !session->IsKicked())
            session->KickPlayer("rollover window: this process is not the realm any more");
    {
        std::vector<uint32> lost;
        {
            std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
            for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
                if (player && player->GetSession() && player->GetSession()->IsSocketClosed() && !player->GetSession()->IsKicked())
                    lost.push_back(player->GetSession()->GetAccountId());
        }
        for (uint32 account : lost)
            Move(account, "its connection was lost");
    }

    // Accounts the realm holds a login for
    if (QueryResult result = CharacterDatabase.Query("SELECT account FROM mw_release_held WHERE ask = 1"))
    {
        do
        {
            uint32 account = (*result)[0].Get<uint32>();
            if (sWorldSessionMgr->FindSession(account) || sWorldSessionMgr->FindOfflineSession(account))
                Move(account, "the account logs in on the realm");
            else if (!d.Leaving.count(account))
                CharacterDatabase.Execute("DELETE FROM mw_release_held WHERE account = {}", account);   // nothing of it is here
        } while (result->NextRow());
    }
}

bool MWRolloverMgr::LoginHeld(WorldSession* session)
{
    if (sMWStandby->Sunset())
        return true;
    if (!sMWStandby->BesideOutgoing())
        return false;

    Data& d = D();
    uint32 account = session->GetAccountId();
    uint32 now = getMSTime();
    auto itr = d.Polls.find(account);
    if (itr != d.Polls.end() && getMSTimeDiff(itr->second.At, now) < 250)
        return itr->second.Held;

    QueryResult result = CharacterDatabase.Query("SELECT ask FROM mw_release_held WHERE account = {}", account);
    if (!result)
    {
        if (itr != d.Polls.end())
        {
            LOG_INFO("server.worldserver", "MWRollover: account {} is free of the outgoing process, its login goes on", account);
            d.Polls.erase(itr);
        }
        return false;
    }
    if (!(*result)[0].Get<uint8>())
        CharacterDatabase.Execute("UPDATE mw_release_held SET ask = 1 WHERE account = {}", account);
    if (itr == d.Polls.end())
        LOG_INFO("server.worldserver", "MWRollover: the login of account {} waits for the outgoing process to save its character", account);
    d.Polls[account] = { now ? now : 1, true };
    return true;
}

void MWRolloverMgr::OnZoneChanged(Player* player, uint32 oldZone, uint32 newZone)
{
    if (!oldZone || oldZone == newZone || !sMWStandby->Outgoing() || !player->GetSession())
        return;
    Data& d = D();
    uint32 account = player->GetSession()->GetAccountId();
    std::lock_guard<std::mutex> lock(d.Lock);
    if (d.Ready.count(account) && !d.Moving.count(account))
        d.Queue.emplace_back(account, "it changed zone");
}

bool MWRolloverMgr::OnFarTeleport(Player* player, uint32 mapId, float x, float y, float z, float orientation)
{
    if (!sMWStandby->Outgoing() || !player->GetSession())
        return true;
    // A boat or zeppelin carries its passengers to the other map: the destination is a place on the transport, which a saved
    // position cannot name.  The crossing happens here; the zone change at the other side moves the player
    if (player->GetTransport())
        return true;
    Data& d = D();
    WorldSession* session = player->GetSession();
    uint32 account = session->GetAccountId();
    {
        std::lock_guard<std::mutex> lock(d.Lock);
        bool leaving = session->PlayerLogout() || session->IsKicked() || d.Moving.count(account);
        if (leaving || d.Ready.count(account))
        {
            // the first destination stays: it is the one the player chose, a later one comes from the logout itself
            d.Dest.emplace(player->GetGUID().GetCounter(), WorldLocation(mapId, x, y, z, orientation));
            if (!leaving)
                d.Queue.emplace_back(account, "it teleports to another map");
            return false;
        }
    }
    MapEntry const* entry = sMapStore.LookupEntry(mapId);
    if (entry && entry->Instanceable())
    {
        ChatHandler(session).SendSysMessage("A new version of the game is live. This place opens for you once your client has finished downloading it.");
        return false;
    }
    return true;
}

void MWRolloverMgr::AfterLogoutSave(Player* player)
{
    if (!sMWStandby->Outgoing())
        return;
    Data& d = D();
    WorldLocation dest;
    {
        std::lock_guard<std::mutex> lock(d.Lock);
        auto itr = d.Dest.find(player->GetGUID().GetCounter());
        if (itr == d.Dest.end())
            return;
        dest = itr->second;
        d.Dest.erase(itr);
    }
    // Queued behind the save that was queued a moment ago.  The realm puts the character on the map as it does at any login
    // (a dungeon: at its entrance, unless the character may enter)
    CharacterDatabase.Execute("UPDATE characters SET map = {}, instance_id = 0, position_x = {}, position_y = {}, position_z = {}, orientation = {}, "
        "trans_x = 0, trans_y = 0, trans_z = 0, trans_o = 0, transguid = 0, taxi_path = '' WHERE guid = {}",
        dest.GetMapId(), dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ(), dest.GetOrientation(), player->GetGUID().GetCounter());
    LOG_INFO("server.worldserver", "MWRollover: {} is saved where its teleport was going (map {}, {}, {}, {})",
        player->GetName(), dest.GetMapId(), dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ());
}

void MWRolloverMgr::OnPlayerLeft(uint32 accountId, uint32 guidLow)
{
    Data& d = D();
    {
        std::lock_guard<std::mutex> lock(d.Lock);
        d.Ready.erase(accountId);
        d.Moving.erase(accountId);
        d.Dest.erase(guidLow);
    }
    if (!sMWStandby->Sunset())
        return;
    if (World::IsStopped())
        // the world loop has ended and Update with it: the save is in the queue already, so the delete can follow it now
        CharacterDatabase.Execute("DELETE FROM mw_release_held WHERE account = {}", accountId);
    else
        d.Leaving.insert(accountId);
}

bool MWRolloverMgr::OnAddonMessage(WorldSession* session, std::string const& message)
{
    if (message.compare(0, 5, "MWRO\t") != 0)
        return false;
    Data& d = D();
    std::string body = message.substr(5);
    uint32 account = session->GetAccountId();
    std::lock_guard<std::mutex> lock(d.Lock);
    if (body == "ready")
        d.Ready.insert(account);
    else if (body == "notready")
        d.Ready.erase(account);
    else if (body == "move" && sMWStandby->Outgoing() && !d.Moving.count(account))
        d.Queue.emplace_back(account, "the player asked");
    return true;
}
