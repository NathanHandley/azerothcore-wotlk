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
#include "Opcodes.h"
#include "Player.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <atomic>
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
        std::map<uint32, uint32> Told;                      // account -> when it was last told that something is closed
        std::atomic<uint32> Refused{ 0 };

        // world thread only
        std::set<uint32> Leaving;                           // accounts whose player has logged out here: the row goes when the save is in
        std::map<uint32, Poll> Polls;                       // the realm: account -> the last answer of mw_release_held
        uint32 Timer = 0;
        uint32 Moved = 0;
        bool Announced = false;                             // every player here has been told that this process is the outgoing one
    };

    Data& D()
    {
        static Data d;
        return d;
    }

    // The server's word to the client's own interface code (an addon whisper from the player to itself, which only the server
    // can make): "old", this process is the outgoing one of a rollover window; "live", it is the realm
    void Tell(Player* player, char const* word)
    {
        if (!player || !player->GetSession())
            return;
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, std::string("MWRO\t") + word);
        player->GetSession()->SendPacket(&data);
    }

    // What an outgoing process does not handle, by opcode.  Reads stay (a guild's roster, the calendar, a mail's text); so does
    // everything that touches the player's own rows only (taking a mail's money or items, deleting a mail, trade, the bank)
    struct Refusal
    {
        uint16 Opcode;
        char const* Feature;
    };
    constexpr char const* Auction = "The auction house";
    constexpr char const* Mail = "Sending mail";
    constexpr char const* GuildWord = "Changing a guild";
    constexpr char const* GuildBank = "The guild bank";
    constexpr char const* GroupWord = "Changing a group";
    constexpr char const* Queue = "Queues for battlegrounds, arenas and dungeons";
    constexpr char const* Arena = "Changing an arena team";
    constexpr char const* Calendar = "Changing the calendar";
    constexpr char const* Petition = "Charters";
    constexpr char const* Ticket = "Tickets";
    constexpr char const* Instances = "Resetting or extending instances";
    Refusal const Refusals[] =
    {
        { MSG_AUCTION_HELLO, Auction }, { CMSG_AUCTION_SELL_ITEM, Auction }, { CMSG_AUCTION_REMOVE_ITEM, Auction }, { CMSG_AUCTION_PLACE_BID, Auction },
        { CMSG_AUCTION_LIST_ITEMS, Auction }, { CMSG_AUCTION_LIST_OWNER_ITEMS, Auction }, { CMSG_AUCTION_LIST_BIDDER_ITEMS, Auction }, { CMSG_AUCTION_LIST_PENDING_SALES, Auction },
        { CMSG_SEND_MAIL, Mail }, { CMSG_MAIL_RETURN_TO_SENDER, Mail },
        { CMSG_GUILD_CREATE, GuildWord }, { CMSG_GUILD_INVITE, GuildWord }, { CMSG_GUILD_ACCEPT, GuildWord }, { CMSG_GUILD_PROMOTE, GuildWord }, { CMSG_GUILD_DEMOTE, GuildWord },
        { CMSG_GUILD_LEAVE, GuildWord }, { CMSG_GUILD_REMOVE, GuildWord }, { CMSG_GUILD_DISBAND, GuildWord }, { CMSG_GUILD_LEADER, GuildWord }, { CMSG_GUILD_MOTD, GuildWord },
        { CMSG_GUILD_RANK, GuildWord }, { CMSG_GUILD_ADD_RANK, GuildWord }, { CMSG_GUILD_DEL_RANK, GuildWord }, { CMSG_GUILD_SET_PUBLIC_NOTE, GuildWord },
        { CMSG_GUILD_SET_OFFICER_NOTE, GuildWord }, { CMSG_GUILD_INFO_TEXT, GuildWord }, { MSG_SAVE_GUILD_EMBLEM, GuildWord },
        { CMSG_GUILD_BANKER_ACTIVATE, GuildBank }, { CMSG_GUILD_BANK_QUERY_TAB, GuildBank }, { CMSG_GUILD_BANK_SWAP_ITEMS, GuildBank }, { CMSG_GUILD_BANK_BUY_TAB, GuildBank },
        { CMSG_GUILD_BANK_UPDATE_TAB, GuildBank }, { CMSG_GUILD_BANK_DEPOSIT_MONEY, GuildBank }, { CMSG_GUILD_BANK_WITHDRAW_MONEY, GuildBank }, { CMSG_SET_GUILD_BANK_TEXT, GuildBank },
        { CMSG_GROUP_INVITE, GroupWord }, { CMSG_GROUP_ACCEPT, GroupWord }, { CMSG_GROUP_UNINVITE, GroupWord }, { CMSG_GROUP_UNINVITE_GUID, GroupWord },
        { CMSG_GROUP_SET_LEADER, GroupWord }, { CMSG_GROUP_DISBAND, GroupWord }, { CMSG_GROUP_CHANGE_SUB_GROUP, GroupWord }, { CMSG_GROUP_SWAP_SUB_GROUP, GroupWord },
        { CMSG_GROUP_RAID_CONVERT, GroupWord }, { CMSG_GROUP_ASSISTANT_LEADER, GroupWord }, { MSG_PARTY_ASSIGNMENT, GroupWord }, { CMSG_LOOT_METHOD, GroupWord },
        { MSG_SET_DUNGEON_DIFFICULTY, GroupWord }, { MSG_SET_RAID_DIFFICULTY, GroupWord },
        { CMSG_RESET_INSTANCES, Instances }, { CMSG_SET_SAVED_INSTANCE_EXTEND, Instances },
        { CMSG_BATTLEMASTER_JOIN, Queue }, { CMSG_BATTLEMASTER_JOIN_ARENA, Queue }, { CMSG_BATTLEFIELD_PORT, Queue }, { CMSG_BATTLEFIELD_MGR_ENTRY_INVITE_RESPONSE, Queue },
        { CMSG_BATTLEFIELD_MGR_QUEUE_INVITE_RESPONSE, Queue }, { CMSG_BATTLEFIELD_MGR_QUEUE_REQUEST, Queue }, { CMSG_LFG_JOIN, Queue }, { CMSG_LFG_PROPOSAL_RESULT, Queue },
        { CMSG_LFG_SET_ROLES, Queue }, { CMSG_LFG_TELEPORT, Queue }, { CMSG_LFG_SET_BOOT_VOTE, Queue },
        { CMSG_ARENA_TEAM_INVITE, Arena }, { CMSG_ARENA_TEAM_ACCEPT, Arena }, { CMSG_ARENA_TEAM_LEAVE, Arena }, { CMSG_ARENA_TEAM_REMOVE, Arena },
        { CMSG_ARENA_TEAM_DISBAND, Arena }, { CMSG_ARENA_TEAM_LEADER, Arena },
        { CMSG_CALENDAR_ADD_EVENT, Calendar }, { CMSG_CALENDAR_UPDATE_EVENT, Calendar }, { CMSG_CALENDAR_REMOVE_EVENT, Calendar }, { CMSG_CALENDAR_COPY_EVENT, Calendar },
        { CMSG_CALENDAR_EVENT_INVITE, Calendar }, { CMSG_CALENDAR_EVENT_RSVP, Calendar }, { CMSG_CALENDAR_EVENT_REMOVE_INVITE, Calendar }, { CMSG_CALENDAR_EVENT_STATUS, Calendar },
        { CMSG_CALENDAR_EVENT_MODERATOR_STATUS, Calendar }, { CMSG_CALENDAR_EVENT_SIGNUP, Calendar }, { CMSG_CALENDAR_COMPLAIN, Calendar },
        { CMSG_PETITION_BUY, Petition }, { CMSG_PETITION_SIGN, Petition }, { MSG_PETITION_DECLINE, Petition }, { CMSG_OFFER_PETITION, Petition },
        { CMSG_TURN_IN_PETITION, Petition }, { MSG_PETITION_RENAME, Petition },
        { CMSG_GMTICKET_CREATE, Ticket }, { CMSG_GMTICKET_UPDATETEXT, Ticket }, { CMSG_GMTICKET_DELETETICKET, Ticket }, { CMSG_GMSURVEY_SUBMIT, Ticket },
        { CMSG_GMRESPONSE_RESOLVE, Ticket },
    };

    char const* RefusalOf(uint16 opcode)
    {
        static std::map<uint16, char const*> const byOpcode = []
        {
            std::map<uint16, char const*> out;
            for (Refusal const& refusal : Refusals)
                out[refusal.Opcode] = refusal.Feature;
            return out;
        }();
        auto itr = byOpcode.find(opcode);
        return itr == byOpcode.end() ? nullptr : itr->second;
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

void MWRolloverMgr::OnSunsetCancelled()
{
    D().Leaving.clear();
    CharacterDatabase.Execute("DELETE FROM mw_release_held");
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

    // Once, when this process has become the outgoing one: every client is told, so its notice is up at once (a client that
    // comes in later, or reloads its interface, asks: OnAddonMessage)
    if (!d.Announced)
    {
        d.Announced = true;
        std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            Tell(player, "old");
    }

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
        d.Told.erase(accountId);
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
    {
        std::lock_guard<std::mutex> lock(d.Lock);
        if (body == "ready")
            d.Ready.insert(account);
        else if (body == "notready")
            d.Ready.erase(account);
        else if (body == "move" && sMWStandby->Outgoing() && !d.Moving.count(account))
            d.Queue.emplace_back(account, "the player asked");
    }
    // Every word but "move" is answered with which process this is: the client cannot tell from the patch index alone (a
    // release that changes nothing in the client has one set for both)
    if (body == "ready" || body == "notready" || body == "hello")
        Tell(session->GetPlayer(), sMWStandby->Outgoing() ? "old" : "live");
    return true;
}

bool MWRolloverMgr::Closed(WorldSession* session, char const* feature)
{
    if (!sMWStandby->Outgoing())
        return false;
    Data& d = D();
    ++d.Refused;
    uint32 now = getMSTime();
    {
        // told once in five seconds: a closed window's buttons send a packet each
        std::lock_guard<std::mutex> lock(d.Lock);
        uint32& told = d.Told[session->GetAccountId()];
        if (told && getMSTimeDiff(told, now) < 5000)
            return true;
        told = now ? now : 1;
    }
    ChatHandler(session).SendSysMessage(Acore::StringFormat("{} is closed here: a new version of the game is live, and you are still on the old one. "
        "You move to the new one when you log out and in again.", feature));
    return true;
}

bool MWRolloverMgr::Refuses(WorldSession* session, WorldPacket const& packet)
{
    uint16 opcode = packet.GetOpcode();
    bool const changesCharacters = opcode == CMSG_CHAR_CREATE || opcode == CMSG_CHAR_DELETE || opcode == CMSG_CHAR_RENAME || opcode == CMSG_CHAR_CUSTOMIZE ||
        opcode == CMSG_CHAR_FACTION_CHANGE || opcode == CMSG_CHAR_RACE_CHANGE;
    if (changesCharacters || opcode == CMSG_CHAR_ENUM)
    {
        // The character list.  A process in sunset changes no character (its player guid counter has no block, and "is this
        // character online" is asked of one process).  The realm changes none of an account whose character is still in the
        // outgoing process; asking for the list is that account logging in here, so that process is asked to let the character go
        bool refuse = false;
        if (sMWStandby->Sunset())
            refuse = changesCharacters;
        else if (sMWStandby->BesideOutgoing() && !session->GetPlayer() && LoginHeld(session))
            refuse = changesCharacters && opcode != CMSG_CHAR_CREATE;
        if (!refuse)
            return false;
        WorldPacket answer(opcode == CMSG_CHAR_CREATE ? SMSG_CHAR_CREATE : opcode == CMSG_CHAR_DELETE ? SMSG_CHAR_DELETE : opcode == CMSG_CHAR_RENAME ? SMSG_CHAR_RENAME :
            opcode == CMSG_CHAR_CUSTOMIZE ? SMSG_CHAR_CUSTOMIZE : SMSG_CHAR_FACTION_CHANGE, 1);
        answer << uint8(opcode == CMSG_CHAR_DELETE ? CHAR_DELETE_FAILED : CHAR_CREATE_ERROR);
        session->SendPacket(&answer);
        LOG_INFO("server.worldserver", "MWRollover: account {} may not change its characters here now (a rollover window)", session->GetAccountId());
        return true;
    }

    if (!sMWStandby->Outgoing())
        return false;
    char const* feature = RefusalOf(opcode);
    if (!feature || !session->GetPlayer())
        return false;
    Closed(session, feature);
    if (opcode == CMSG_SEND_MAIL)          // the client's mail window waits for an answer
        session->GetPlayer()->SendMailResult(0, MAIL_SEND, MAIL_ERR_INTERNAL_ERROR);
    return true;
}
