#include "MWAstralVeils.h"
#include "Chat.h"
#include "Config.h"
#include "MapWorlds.h"
#include "MWWorlds.h"
#include "Player.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSessionMgr.h"
#include <algorithm>
#include <iterator>
#include <atomic>
#include <cctype>
#include <ctime>

namespace MWAstralVeils
{
namespace
{
    // Ranks are stable across expansions. The game ids themselves are not rotation offsets.
    constexpr uint8 Worlds[] = { MW_WORLD_AZEROTH, MW_WORLD_NORRATH, MW_WORLD_MIDGARD, MW_WORLD_PRIMAL_EARTH };
    constexpr char const* Names[] = { "Clear", "Emberveil", "Terraveil", "Lightveil", "Growveil", "Aquaveil", "Gloamveil" };
    int anchor = 0;
    constexpr int LeapDays(int year) { return year / 4 - year / 100 + year / 400; }
    constexpr int Day(int year, int dayOfYear)
    {
        return (year - 1970) * 365 + LeapDays(year - 1) - LeapDays(1969) + dayOfYear;
    }

    constexpr Veil Scheduled(int day, int rank, int offset = 0)
    {
        int slot = ((day - rank - offset % 12) % 12 + 12) % 12;
        return slot % 2 ? Clear : Veil(1 + slot / 2);
    }

    static_assert(Day(1970, 0) == 0 && Day(2026, 344) == 20798);
    static_assert(Day(2025, 0) - Day(2024, 0) == 366 && Day(2101, 0) - Day(2100, 0) == 365);
    static_assert(Scheduled(0, 2) == Gloam && Scheduled(12, 0) == Ember);
    static_assert(Scheduled(4, 0) == Light && Scheduled(4, 1) == Clear && Scheduled(4, 2) == Terra && Scheduled(4, 3) == Clear);

    // Compare against a literal calendar across the first wrap for all four ranks.
    constexpr bool CheckCycle()
    {
        constexpr Veil expected[] = { Ember, Clear, Terra, Clear, Light, Clear, Grow, Clear, Aqua, Clear, Gloam, Clear };
        for (int rank = 0; rank < 4; ++rank)
            for (int day = 0; day < 12; ++day)
                if (Scheduled(day, rank) != expected[(day + 12 - rank) % 12] ||
                    Scheduled(day + 12, rank) != Scheduled(day, rank))
                    return false;
        return true;
    }
    static_assert(CheckCycle());
    static_assert(Scheduled(1, 0, 1) == Ember && Scheduled(0, 0, -4) == Light && Scheduled(24, 3, 13) == Aqua);

    struct State
    {
        std::atomic<Veil> active{Clear};
        int forced = -1;
    };
    State states[MAX_MW_WORLDS];
    int today = -1;

    void Send(Player* player, Veil veil)
    {
        // Existing astral Light carrier on 3999. Clear removes it. Works in skyless zones too.
        WorldPacket packet(SMSG_OVERRIDE_LIGHT, 12);
        packet << uint32(22000) << uint32(veil == Clear ? 0 : 22000 + veil) << uint32(0);
        player->SendDirectMessage(&packet);
    }

    struct Drain final : DataMap::Base
    {
        uint32 map = 0, started = 0;
        float height = 0;
    };

    void Apply(int rank)
    {
        uint8 world = Worlds[rank];
        State& state = states[world];
        Veil next = state.forced < 0 ? Scheduled(today, rank, anchor) : Veil(state.forced);
        Veil previous = state.active.exchange(next);
        if (previous == next)
            return;

        sWorldSessionMgr->DoForAllOnlinePlayers([world, previous, next](Player* player)
        {
            uint32 id = player->GetMapId();
            if (!MapWorlds::IsAstralMap(id) || MapWorlds::GetWorldOfMap(id) != world)
                return;
            if (previous == Aqua && player->IsInWorld() && player->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING))
            {
                auto* fall = player->CustomData.GetDefault<Drain>("MW.Drain");
                fall->map = id;
                fall->height = player->GetPositionZ();
                fall->started = getMSTime();
            }
            if ((previous == Ember || next == Ember || previous == Aqua || next == Aqua) && player->IsInWorld())
                player->UpdatePositionData();
            Send(player, next);
            ChatHandler(player->GetSession()).PSendSysMessage("Astral {} {} {}.", MWWorlds::GetWorldName(world),
                next == Clear ? "is" : "lies under the", Names[next]);
        });
    }
}

// Only the first descent from the old water column can qualify.
bool LandAfterDrain(Player* player, float landingZ)
{
    auto* fall = player->CustomData.Get<Drain>("MW.Drain");
    if (!fall)
        return false;
    bool safe = player->GetMapId() == fall->map && landingZ < fall->height &&
        getMSTimeDiff(fall->started, getMSTime()) <= 5000 + (fall->height - landingZ) * 25;
    player->CustomData.Erase("MW.Drain");
    return safe;
}

Veil ForMap(uint32 mapId)
{
    if (!MapWorlds::IsAstralMap(mapId))
        return Clear;
    uint8 world = MapWorlds::GetWorldOfMap(mapId);
    return world < MAX_MW_WORLDS ? states[world].active.load() : Clear;
}

void SendOnArrival(Player* player)
{
    if (MapWorlds::IsAstralMap(player->GetMapId()))
        Send(player, ForMap(player->GetMapId()));
}

void Update()
{
    static std::time_t last = 0;
    std::time_t now = std::time(nullptr);
    if (last == now)
        return;
    last = now;
    std::tm local = Acore::Time::TimeBreakdown(now);
    int day = Day(local.tm_year + 1900, local.tm_yday);
    int phase = sConfigMgr->GetOption<int32>("MW.Astral.VeilAnchorDays", 0, false) % 12;
    if (day <= today && phase == anchor)
        return;
    anchor = phase;
    today = std::max(today, day);
    for (int rank = 0; rank < int(std::size(Worlds)); ++rank)
        Apply(rank);
}

bool Command(uint8 world, char const* choice, std::string& reply)
{
    auto found = std::find(std::begin(Worlds), std::end(Worlds), world);
    if (found == std::end(Worlds))
    {
        reply = "Expected world 0 (Azeroth), 5 (Norrath), 1 (Midgard) or 2 (Primal Earth).";
        return false;
    }
    int rank = int(found - std::begin(Worlds));
    Update();
    State& state = states[world];
    if (choice)
    {
        std::string value(choice);
        auto lower = [](unsigned char c) { return char(std::tolower(c)); };
        std::transform(value.begin(), value.end(), value.begin(), lower);
        int index = -1;
        if (value != "auto")
        {
            for (int i = 0; i < int(std::size(Names)); ++i)
                if (std::equal(value.begin(), value.end(), Names[i], Names[i] + std::char_traits<char>::length(Names[i]),
                    [lower](char a, char b) { return a == lower(b); }))
                    index = i;
            if (index < 0)
            {
                reply = "Expected auto, Clear, Emberveil, Terraveil, Lightveil, Growveil, Aquaveil or Gloamveil.";
                return false;
            }
        }
        state.forced = index;
        Apply(rank);
    }
    reply = std::string(MWWorlds::GetWorldName(world)) + " scheduled " + Names[Scheduled(today, rank, anchor)]
        + ", active " + Names[state.active.load()] + (state.forced < 0 ? " (auto)" : " (forced)");
    return true;
}
}
