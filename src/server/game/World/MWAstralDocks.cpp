#include "MWAstralDocks.h"
#include "MapWorlds.h"
#include <atomic>
#include "Chat.h"
#include "GameObject.h"
#include "Map.h"
#include "Player.h"
#include <iterator>
#include <vector>

namespace
{
    struct Pad
    {
        uint32 map;
        float x, y, z;
        char const* name;
    };
    struct Route { bool air; Pad dock[2]; };

    // Walkable faces beside the stop nodes, never the ship origins in open water.
    // Only scheduled, two-stop passenger services. No gunships or quest vehicles.
    constexpr Route Lines[] = {
        { false, { { 1, -998.67f, -3826.58f, 5.71f, "Ratchet" }, { 0, -14280.00f, 569.33f, 6.52f, "Booty Bay" } } }, // TaxiPath 241
        { true, { { 1, 1320.44f, -4658.76f, 53.84f, "Orgrimmar" }, { 0, 2061.60f, 272.36f, 114.87f, "Tirisfal Glades" } } }, // TaxiPath 302
        { true, { { 0, -12451.82f, 220.53f, 31.95f, "Grom'gol" }, { 1, 1358.13f, -4630.76f, 53.75f, "Orgrimmar" } } }, // TaxiPath 285
        { false, { { 0, -3905.16f, -602.93f, 5.29f, "Menethil Harbor" }, { 1, -4005.87f, -4728.98f, 5.36f, "Theramore" } } }, // TaxiPath 292
        { false, { { 1, 8548.71f, 1018.31f, 5.95f, "Rut'theran Village" }, { 1, 6579.38f, 770.67f, 5.93f, "Auberdine" } } }, // TaxiPath 293
        { false, { { 0, -8637.69f, 1336.00f, 5.69f, "Stormwind" }, { 1, 6419.82f, 815.82f, 6.10f, "Auberdine" } } }, // TaxiPath 967
        { true, { { 0, -12407.11f, 209.42f, 31.86f, "Grom'gol" }, { 0, 2061.33f, 254.67f, 114.87f, "Tirisfal Glades" } } }, // TaxiPath 301
        { false, { { 1, -4353.60f, 2427.64f, 6.80f, "Feralas" }, { 1, -4214.22f, 3289.24f, 6.44f, "Feathermoon Stronghold" } } }, // TaxiPath 777
        { false, { { 530, -4269.24f, -11329.42f, 5.76f, "Azuremyst Isle" }, { 1, 6551.11f, 926.40f, 6.19f, "Auberdine" } } }, // TaxiPath 503
        { false, { { 0, -3727.29f, -573.07f, 5.03f, "Menethil Harbor" }, { 571, 591.82f, -5103.29f, 5.43f, "Valgarde" } } }, // TaxiPath 964
        { true, { { 571, 1976.44f, -6105.78f, 87.90f, "Vengeance Landing" }, { 0, 2068.36f, 344.89f, 99.05f, "Tirisfal Glades" } } }, // TaxiPath 737
        { true, { { 571, 2860.71f, 6208.71f, 140.38f, "Warsong Hold" }, { 1, 1172.89f, -4143.47f, 62.41f, "Orgrimmar" } } }, // TaxiPath 712
        { false, { { 571, 2626.22f, 936.53f, 4.98f, "Moa'ki Harbor" }, { 571, 2835.38f, 4024.44f, 5.38f, "Unu'pe" } } }, // TaxiPath 799
        { false, { { 571, 2646.67f, 841.07f, 5.07f, "Moa'ki Harbor" }, { 571, 787.11f, -2815.11f, 4.73f, "Kamagua" } } }, // TaxiPath 1079
        { false, { { 0, -8284.44f, 1409.42f, 5.30f, "Stormwind" }, { 571, 2225.42f, 5135.02f, 6.50f, "Valiance Keep" } } }, // TaxiPath 965
        { true, { { 1, -1028.80f, 358.31f, 133.37f, "Thunder Bluff" }, { 1, 1152.53f, -4142.49f, 62.41f, "Orgrimmar" } } }, // TaxiPath 1221
    };

    std::atomic<uint64> nextService{0};
    struct Service final : DataMap::Base
    {
        uint64 generation = ++nextService;
        ObjectGuid portals[std::size(Lines)][2];
        uint32 delay = 0;
    };

    struct Approach final : DataMap::Base
    {
        uint64 generation = 0;
        ObjectGuid portal;
        bool ready = false;
    };

    GameObject* Open(Map* map, Pad const& pad)
    {
        auto* gate = new GameObject();
        // Use the existing portal model as a walk-through marker only.
        if (!gate->Create(map->GenerateLowGuid<HighGuid::GameObject>(), 193908, map, PHASEMASK_NORMAL,
            pad.x, pad.y, pad.z, 0, G3D::Quat(0, 0, 0, 1), 100, GO_STATE_READY))
        {
            delete gate;
            return nullptr;
        }
        // The source is a raid exit at scale 5. Keep the opening at swimmer height.
        gate->SetObjectScale(1.6f);
        gate->SetGameObjectFlag(GO_FLAG_NOT_SELECTABLE);
        gate->SetSpawnedByDefault(false);
        gate->SetRespawnTime(0);
        if (map->AddToMap(gate, false))
            return gate;
        delete gate;
        return nullptr;
    }
}

void MWAstralDocks::Update(Map* map, uint32 diff)
{
    if (!map->IsAstral() || map->GetWorldId() != MAP_WORLD_AZEROTH || map->IsDungeon())
        return;
    bool open = MapWorlds::IsPlaneOpen(MAP_WORLD_AZEROTH, MAP_PLANE_ASTRAL);
    auto* service = map->CustomData.Get<Service>("MW.Docks");
    if (!service && !open)
        return;
    if (!service)
        service = map->CustomData.GetDefault<Service>("MW.Docks");
    if (service->delay > diff)
    {
        service->delay -= diff;
        return;
    }
    service->delay = 150;
    std::vector<std::pair<Player*, Pad const*>> crossings;
    for (size_t i = 0; i < std::size(Lines); ++i)
        for (unsigned end = 0; end < 2; ++end)
        {
            Route const& line = Lines[i];
            Pad const& from = line.dock[end];
            if (from.map != map->GetDataId())
                continue;
            auto& guid = service->portals[i][end];
            GameObject* gate = guid ? map->GetGameObject(guid) : nullptr;
            if (!open)
            {
                if (gate)
                    gate->Delete();
                guid.Clear();
                continue;
            }
            Pad const& to = line.dock[1 - end];
            map->DoForAllPlayers([&](Player* player)
            {
                if (!player->IsInWorld() || player->IsBeingTeleported())
                    return;
                if (!player->CanEnterAstralMap(MapWorlds::GetMapOfPlane(to.map, MAP_PLANE_ASTRAL)))
                    return;
                float distance = player->GetExactDist(from.x, from.y, from.z);
                if (distance > 75)
                    return;
                if (!gate)
                {
                    gate = Open(map, from);
                    if (!gate)
                        return;
                    guid = gate->GetGUID();
                }
                if (distance > 8 || !player->IsAlive())
                    return;
                auto* state = player->CustomData.GetDefault<Approach>("MW.Dock");
                if (state->generation != service->generation || state->portal != guid)
                {
                    state->generation = service->generation;
                    state->portal = guid;
                    state->ready = false;
                    ChatHandler(player->GetSession()).PSendSysMessage("Step through the portal to {}.", to.name);
                }
                // A portal opening underfoot or arrival on a pad never starts a trip.
                if (distance > 3)
                    state->ready = true;
                if (!state->ready || distance > 1.8f || player->GetVehicle() || player->GetTransport() ||
                    player->IsMounted() || player->IsFlying() || player->IsInFlight() || player->IsInCombat() || !player->IsWithinLOS(from.x, from.y, from.z + 1))
                    return;
                state->ready = false;
                crossings.emplace_back(player, &to);
            });
        }
    if (!open)
        map->CustomData.Erase("MW.Docks");
    for (auto [player, to] : crossings)
    {
        uint32 target = MapWorlds::GetMapOfPlane(to->map, MAP_PLANE_ASTRAL);
        // Until moving passenger services are mirrored, the portals serve every day.
        // Pass the physical destination to A1b so its plane selection stays authoritative.
        if (player->CanEnterAstralMap(target) && !player->IsBeingTeleported())
            player->TeleportTo(to->map, to->x, to->y, to->z + 0.5f, player->GetOrientation());
    }
}
