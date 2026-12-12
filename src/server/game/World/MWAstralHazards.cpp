#include "MWAstralHazards.h"
#include "MWAstralVeils.h"
#include "CellImpl.h"
#include "DynamicObject.h"
#include "TemporarySummon.h"
#include "GridNotifiersImpl.h"
#include "GridTerrainData.h"
#include "Map.h"
#include "Player.h"
#include "Random.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>
#include <map>

namespace
{
    using namespace MWAstralVeils;
    constexpr float Radius = 3.0f;
    constexpr uint32 WarningMs = 3000;
    constexpr uint32 PoolMs = 6000;
    // Only use the existing persistent area art. Never cast the underlying class spells.
    constexpr uint32 FaultRing = 26573, GroundRupture = 49656, FallingFire = 31340, FireRing = 29946, BurningGround = 2120;

    struct Patch
    {
        ObjectGuid visual;
        ObjectGuid accent;
        uint32 age = 0;
        uint32 ticks = 0;
    };

    struct Activity final : DataMap::Base
    {
        ObjectGuid trigger;
        Veil veil = Clear;
        uint32 delay = 0;
        std::vector<Patch> patches;
        uint32 sceneryDelay = 0;
        std::map<std::pair<int, int>, ObjectGuid> scenery;
    };

    Unit* Owner(Map* map, Activity& field, Position const& pos)
    {
        if (auto* existing = map->GetCreature(field.trigger))
            if (existing->IsInWorld() && existing->IsAlive())
                return existing;
        auto* trigger = map->SummonCreature(WORLD_TRIGGER, pos);
        if (trigger)
        {
            trigger->SetTempSummonType(TEMPSUMMON_MANUAL_DESPAWN);
            trigger->SetUnitFlag(UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_NON_ATTACKABLE);
            trigger->setActive(true);
            field.trigger = trigger->GetGUID();
        }
        return trigger;
    }

    ObjectGuid Show(Unit* caster, Position const& where, uint32 spell, uint32 duration)
    {
        if (!caster)
            return {};
        auto* object = new DynamicObject();
        if (spell == 30262 || spell == 33802)
            object->SetVisibilityDistanceOverride(VisibilityDistanceType::Gigantic);
        if (!object->CreateDynamicObject(caster->GetMap()->GenerateLowGuid<HighGuid::DynamicObject>(),
            caster, spell, where, Radius, spell == FaultRing || spell == FireRing ? DYNAMIC_OBJECT_PORTAL : DYNAMIC_OBJECT_AREA_SPELL))
        {
            delete object;
            return ObjectGuid::Empty;
        }
        // The map clock explicitly retires this object. Allow for either update order.
        object->SetDuration(duration + 2000);
        return object->GetGUID();
    }

    // A shared, bounded field of inert effects. Keep their silhouettes distinct
    // from the circular warning and the damaging impact pool.
    void Landscape(Map* map, Activity& activity, uint32 diff)
    {
        if (activity.sceneryDelay > diff)
        {
            activity.sceneryDelay -= diff;
            return;
        }
        activity.sceneryDelay = 3000;
        auto& field = activity.scenery;
        for (auto it = field.begin(); it != field.end();)
            if (!map->GetDynamicObject(it->second))
                it = field.erase(it);
            else
                ++it;
        int probes = 192;
        map->DoForAllPlayers([&](Player* player)
        {
            if (!player->IsInWorld() || player->IsBeingTeleported() || player->IsInFlight() ||
                player->GetTransport() || !player->IsOutdoors())
                return;
            // Fixed world-space lattice with deterministic jitter. Nearby players
            // see the same locations and do not stack emitters on each other.
            constexpr float spacing = 13.0f;
            int cx = int(std::floor(player->GetPositionX() / spacing));
            int cy = int(std::floor(player->GetPositionY() / spacing));
            // Spend a bounded creation budget near the viewer first, then fill
            // the horizon over successive sweeps. A cell is shared by all viewers.
            int budget = 48;
            for (int ring = 0; ring <= 10; ++ring)
              for (int u = cx - ring; u <= cx + ring; ++u)
                for (int v = cy - ring; v <= cy + ring; ++v)
                {
                    if (field.size() >= 512 || !budget || !probes)
                        return;
                    if (std::max(std::abs(u - cx), std::abs(v - cy)) != ring || field.count({u, v}))
                        continue;
                    uint32 seed = uint32(u) * 73856093u ^ uint32(v) * 19349663u;
                    seed ^= seed >> 13;
                    if (seed % 3 == 0)
                        continue;
                    float x = u * spacing + 2 + ((seed >> 4) % 9);
                    float y = v * spacing + 2 + ((seed >> 12) % 9);
                    if (!Acore::IsValidMapCoord(x, y))
                        continue;
                    float distance = player->GetExactDist2d(x, y);
                    if (distance > 125 || (distance > 45 && (seed & 1)) || distance < 4)
                        continue;
                    --probes;
                    uint32 phase = player->GetPhaseMask();
                    float z = map->GetHeight(phase, x, y, player->GetPositionZ() + 28, true, 65);
                    if (std::abs(z - player->GetPositionZ()) > 35 ||
                        !map->isInLineOfSight(x, y, z + .5f, x, y, z + 45, phase, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                        continue;
                    bool steam = false;
                    if (auto* grid = map->GetGridTerrainData(x, y))
                    {
                        auto water = grid->GetLiquidData(x, y, z + .25f, 0, MAP_LIQUID_TYPE_WATER | MAP_LIQUID_TYPE_OCEAN);
                        steam = water.Status != LIQUID_MAP_NO_WATER && water.Level > z;
                    }
                    if (auto guid = Show(Owner(map, activity, *player), Position(x, y, z + .1f), steam ? 30262 : 33802, 32000 + seed % 12000))
                    {
                        field.emplace(std::make_pair(u, v), guid);
                        --budget;
                    }
                }
        });
    }

    void Affect(DynamicObject* mark, Veil veil)
    {
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck nearby(mark, Radius + 1.0f);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> search(mark, units, nearby);
        Cell::VisitObjects(mark, search, Radius + 1.0f);
        for (Unit* unit : units)
        {
            if ((unit->IsPlayer() && unit->ToPlayer()->IsGameMaster()) || unit == mark->GetCaster() || !unit->IsAlive() || !unit->IsInWorld() || unit->GetTransport() || unit->GetVehicle() ||
                unit->IsInFlight() || unit->IsFlying() || mark->GetExactDist2d(unit) > Radius ||
                std::abs(mark->GetPositionZ() - unit->GetPositionZ()) > 2.0f || !mark->IsWithinLOSInMap(unit))
                continue;
            if (veil == Terra)
            {
                if (!unit->IsRooted() && !unit->IsVehicle())
                    unit->KnockbackFrom(mark->GetPositionX(), mark->GetPositionY(), 1.0f, 20.0f);
            }
            else if (unit->IsPlayer() && !unit->IsImmunedToDamageOrSchool(SPELL_SCHOOL_MASK_FIRE))
                unit->ToPlayer()->EnvironmentalDamage(DAMAGE_LAVA, std::max<uint32>(1, unit->GetMaxHealth() / 20));
        }
    }

    bool Advance(Map* map, Veil veil, Patch& patch, uint32 diff)
    {
        DynamicObject* mark = map->GetDynamicObject(patch.visual);
        if (!mark || !mark->IsInWorld())
            return false;
        uint32 old = patch.age;
        patch.age += diff;
        if (patch.age < WarningMs)
            return true;
        if (patch.accent)
        {
            if (auto* accent = map->GetDynamicObject(patch.accent))
                accent->Remove();
            patch.accent.Clear();
        }
        if (veil == Terra)
        {
            Affect(mark, veil);
            mark->Remove();
            return false;
        }
        if (old < WarningMs)
        {
            patch.visual = Show(mark->GetCaster(), mark->GetPosition(), BurningGround, PoolMs);
            mark->Remove();
            mark = map->GetDynamicObject(patch.visual);
            if (!mark)
                return false;
        }
        while (patch.ticks < PoolMs / 1000 && patch.age >= WarningMs + (patch.ticks + 1) * 1000)
        {
            ++patch.ticks;
            Affect(mark, veil);
            if (!mark->IsInWorld())
                return false;
        }
        if (patch.age < WarningMs + PoolMs)
            return true;
        mark->Remove();
        return false;
    }
}

void MWAstralHazards::Update(Map* map, uint32 diff)
{
    Veil veil = ForMap(map->GetId());
    Activity* activity = map->CustomData.Get<Activity>("MW.VeilHazards");
    if (activity && activity->veil != veil)
    {
        for (auto const& patch : activity->patches)
        {
            if (auto* mark = map->GetDynamicObject(patch.visual))
                mark->Remove();
            if (patch.accent)
                if (auto* accent = map->GetDynamicObject(patch.accent))
                    accent->Remove();
        }
        for (auto const& entry : activity->scenery)
            if (auto* object = map->GetDynamicObject(entry.second))
                object->Remove();
        if (auto* trigger = map->GetCreature(activity->trigger))
            trigger->DespawnOrUnsummon();
        map->CustomData.Erase("MW.VeilHazards");
        activity = nullptr;
    }
    if (veil != Terra && veil != Ember)
        return;
    if (!activity)
    {
        activity = map->CustomData.GetDefault<Activity>("MW.VeilHazards");
        activity->veil = veil;
        activity->delay = 15000;
    }
    if (veil == Ember)
        Landscape(map, *activity, diff);
    auto& patches = activity->patches;
    patches.erase(std::remove_if(patches.begin(), patches.end(),
        [=](Patch& patch) { return !Advance(map, veil, patch, diff); }), patches.end());
    if (activity->delay > diff)
    {
        activity->delay -= diff;
        return;
    }
    activity->delay = veil == Ember ? urand(22000, 38000) : urand(43000, 77000);
    // One warning per nearby group. The patch stays where it first appeared.
    map->DoForAllPlayers([&](Player* player)
    {
        if (patches.size() >= 24 || player->IsGameMaster() || !player->IsAlive() || !player->IsInWorld() ||
            player->GetTransport() || player->GetVehicle() || player->IsFlying() || player->IsInFlight() ||
            player->IsInWater() || player->IsFalling() || player->IsBeingTeleported())
            return;
        // Pick a neighborhood, then sample the ground. Never snap a failed
        // placement back to the player's feet. A close roll can still hit.
        Position center = player->GetPosition();
        if (veil == Terra && urand(0, 1))
        {
            std::list<Unit*> nearby;
            Acore::AnyUnitInObjectRangeCheck check(player, 24.0f);
            Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> search(player, nearby, check);
            Cell::VisitObjects(player, search, 24.0f);
            uint32 count = 0;
            for (Unit* unit : nearby)
                if (unit->IsCreature() && unit->IsAlive() && !unit->IsFlying() && !unit->GetTransport() &&
                    player->IsWithinLOSInMap(unit) && urand(1, ++count) == 1)
                    center = unit->GetPosition();
        }
        Position pos;
        if (veil == Ember && !player->IsOutdoors())
            return;
        for (auto const& patch : patches)
            if (auto* other = map->GetDynamicObject(patch.visual))
                if (other->IsWithinDistInMap(player, 32.0f))
                    return;
        for (unsigned attempt = 0; ; ++attempt)
        {
            if (attempt == 8)
                return;
            float angle = frand(0.0f, 6.2831853f);
            float distance = frand(0.75f, veil == Ember ? 18.0f : 12.0f);
            float x = center.GetPositionX() + std::cos(angle) * distance;
            float y = center.GetPositionY() + std::sin(angle) * distance;
            if (!Acore::IsValidMapCoord(x, y))
                continue;
            float z = map->GetHeight(player->GetPhaseMask(), x, y, center.GetPositionZ() + 4, true, 12);
            if (std::abs(z - center.GetPositionZ()) > 4 || !player->IsWithinLOS(x, y, z + 1))
                continue;
            if (veil == Ember && !map->isInLineOfSight(x, y, z + .5f, x, y, z + 40,
                player->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                continue;
            pos.Relocate(x, y, z);
            break;
        }
        // Type 0 makes the client scale a ring to its radius. The accent keeps its native size.
        auto* owner = Owner(map, *activity, pos);
        ObjectGuid guid = Show(owner, pos, veil == Terra ? FaultRing : FireRing, WarningMs);
        if (guid)
            patches.push_back({guid, Show(owner, pos, veil == Terra ? GroundRupture : FallingFire, WarningMs)});
    });
}
