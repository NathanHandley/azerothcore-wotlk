/*
 * MergedWorlds T334: a GM views the world at a chosen time of day, on their own client only (design: MWTimeOverride.h).
 *
 *   .mwtime <hh[:mm]>        this client shows that time of day (today's date), advancing at real time (the client cannot stop its clock)
 *   .mwtime <hh[:mm]> run    the same, advancing at the world's day speed (TimeIsTime.SpeedRate when that module is enabled, else real time)
 *   .mwtime real             back to the actual clock (`actual` too).  The override ends at logout; a reconnect while the
 *                           character is still in the world (HandlePlayerLoginToCharInWorld reuses the Player) keeps it
 *   .mwtime                  the shown time, whether an override is on, and the actual time
 *
 * Only SMSG_LOGIN_SETTIMESPEED to the GM's own session is sent; the server's time, game events and other players are unchanged, so it needs
 * no release gate beyond the GameMaster level.  Look only: maps with a fixed hour (some Ragnarok and EverQuest maps) ignore the clock.  The
 * help text is a `command` row (data/sql/updates/pending_db_world, re-runnable).
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "GameTime.h"
#include "MWTimeOverride.h"
#include "Player.h"
#include "StringConvert.h"
#include "Timer.h"
#include "Tokenize.h"
#include "WorldSession.h"
#include <algorithm>
#include <ctime>

using namespace Acore::ChatCommands;

class mwtime_commandscript : public CommandScript
{
public:
    mwtime_commandscript() : CommandScript("mwtime_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable commandTable =
        {
            { "mwtime", HandleMWTimeCommand, SEC_GAMEMASTER, Console::No },
        };

        return commandTable;
    }

    static void SendUsage(ChatHandler* handler)
    {
        handler->SendSysMessage("Syntax: .mwtime <hh[:mm]> [run] | .mwtime real | .mwtime");
        handler->SendSysMessage("  <hh[:mm]>: your own client shows that time of day (today's date), advancing at real time (the client cannot stop its clock).");
        handler->SendSysMessage("  run: advance at the world's day speed instead, to watch a dawn or dusk pass.");
        handler->SendSysMessage("  real: back to the actual clock. No argument: the shown and the actual time.");
        handler->SendSysMessage("  Look only: server time, game events and other players are unchanged. It ends at logout; a reconnect while the character is still in the world keeps it. Maps with a fixed hour (some Ragnarok and EverQuest maps) ignore the clock.");
    }

    static std::string FormatClock(time_t clientTime)
    {
        tm shown = Acore::Time::TimeBreakdown(clientTime);
        return Acore::StringFormat("{:02}:{:02}", shown.tm_hour, shown.tm_min);
    }

    static std::string FormatRate(float rate)
    {
        if (rate == 1.0f)
            return "real time";
        return Acore::StringFormat("{}x", rate);
    }

    // The world's day speed for `run`: mod-TimeIsTime's accelerated rate when that module is on, else real time.  Read from the config so
    // the core does not depend on the module (the config manager keeps every loaded module conf).  Enable defaults to true as in the
    // module.  Clamped to 3600, the client's ceiling (60 game minutes a second), so the server's projection matches what the client runs.
    // TimeIsTime.StandardTimeMapIDs is not consulted: with the module on, `run` on a standard-time map uses the accelerated rate.
    static float DaySpeed()
    {
        if (!sConfigMgr->GetOption<bool>("TimeIsTime.Enable", true, false))
            return 1.0f;
        float const rate = sConfigMgr->GetOption<float>("TimeIsTime.SpeedRate", 1.0f, false);
        return rate > 0.0f ? std::min(rate, 3600.0f) : 1.0f;
    }

    static void SendClock(Player* player, time_t clientTime, float rate, char const* cause)
    {
        WorldPacket data;
        MWTimeOverrideBuild(data, clientTime, rate);
        player->SendDirectMessage(&data);
        MWTimeOverrideLog(player, cause, data);
    }

    static bool HandleMWTimeCommand(ChatHandler* handler, Tail args)
    {
        Player* player = handler->GetPlayer();
        if (!player)
            return false;

        std::vector<std::string_view> words = Acore::Tokenize(args, ' ', false);
        time_t const realNow = GameTime::GetGameTime().count();
        MWTimeOverride* mwTime = player->CustomData.Get<MWTimeOverride>(MWTIME_OVERRIDE_KEY);

        if (words.empty())
        {
            if (mwTime)
                handler->PSendSysMessage("mwtime: shown {} (override, {}) | actual {} (server clock) | map {}", FormatClock(mwTime->ShownAt(realNow)),
                                         FormatRate(mwTime->rate), FormatClock(realNow), player->GetMapId());
            else
                handler->PSendSysMessage("mwtime: shown is actual, {} (server clock) | no override | map {}", FormatClock(realNow), player->GetMapId());
            return true;
        }

        if (words.size() == 1 && (words[0] == "real" || words[0] == "actual"))
        {
            bool const wasOn = player->CustomData.Erase(MWTIME_OVERRIDE_KEY);

            // What the core sends at login: the server's clock at normal speed.
            SendClock(player, realNow, 1.0f, ".mwtime real");
            handler->PSendSysMessage("mwtime: back to the actual clock, {}{}", FormatClock(realNow), wasOn ? "" : " (there was no override)");
            return true;
        }

        bool run = false;
        if (words.size() == 2 && words[1] == "run")
            run = true;
        else if (words.size() != 1)
        {
            SendUsage(handler);
            handler->SetSentErrorMessage(true);
            return false;
        }

        std::string_view const timeWord = words[0];
        size_t const colon = timeWord.find(':');
        Optional<uint32> hour   = Acore::StringTo<uint32>(timeWord.substr(0, colon));
        Optional<uint32> minute = colon == std::string_view::npos ? Optional<uint32>(0) : Acore::StringTo<uint32>(timeWord.substr(colon + 1));
        if (!hour || !minute || *hour > 23 || *minute > 59)
        {
            SendUsage(handler);
            handler->SetSentErrorMessage(true);
            return false;
        }

        // Today's (the server's local) date at the chosen time of day.
        tm shown = Acore::Time::TimeBreakdown(realNow);
        shown.tm_hour  = int(*hour);
        shown.tm_min   = int(*minute);
        shown.tm_sec   = 0;
        shown.tm_isdst = -1;
        time_t const shownTime = mktime(&shown);
        if (shownTime == time_t(-1))
        {
            handler->SendErrorMessage("mwtime: could not build that time.");
            return false;
        }

        if (!mwTime)
            mwTime = player->CustomData.GetDefault<MWTimeOverride>(MWTIME_OVERRIDE_KEY);
        mwTime->baseShown = shownTime;
        mwTime->baseReal  = realNow;
        mwTime->rate      = run ? DaySpeed() : 1.0f;

        SendClock(player, shownTime, mwTime->rate, run ? ".mwtime (run)" : ".mwtime (hold)");
        handler->PSendSysMessage("mwtime: your client now shows {} ({}); the actual time is {}. `.mwtime real` to go back. It ends at logout; a reconnect while the character is still in the world keeps it.",
                                 FormatClock(shownTime), FormatRate(mwTime->rate), FormatClock(realNow));
        return true;
    }
};

void AddSC_mwtime_commandscript()
{
    new mwtime_commandscript();
}
