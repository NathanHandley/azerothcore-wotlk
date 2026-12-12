#pragma once

#include "Define.h"
#include <string>

class Player;
class Unit;

namespace MWAstralVeils
{
    enum Veil : uint8 { Clear, Ember, Terra, Light, Grow, Aqua, Gloam };
    // Always Clear for physical maps. The world thread publishes changes between map updates.
    Veil ForMap(uint32 mapId);
    // Includes direct module restorations which bypass HealInfo.
    uint32 Healing(Unit const* target, uint32 amount);
    bool LandAfterDrain(Player* player, float landingZ);
    void Update();
    void SendOnArrival(Player* player);
    bool Command(uint8 world, char const* choice, std::string& reply);
}
