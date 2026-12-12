#include "MWAstralHazards.h"
#include "MWAstralVeils.h"
#include "CellImpl.h"
#include "DynamicObject.h"
#include "GridNotifiersImpl.h"
#include "Map.h"
#include "Player.h"
#include "Random.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <vector>

namespace
{
    using namespace MWAstralVeils;
    constexpr float Radius = 3.0f;
    constexpr uint32 WarningMs = 3000;
    constexpr uint32 PoolMs = 6000;
    // Only use the existing persistent area art. Never cast the underlying class spells.
    constexpr uint32 FaultRing = 26573, GroundRupture = 49656, FallingFire = 5740, FireRing = 29946, BurningGround = 2120;

    struct Patch
    {
        ObjectGuid visual;
        ObjectGuid accent;
        uint32 age = 0;
        uint32 ticks = 0;
    };

    struct Activity final : DataMap::Base
    {
        Veil veil = Clear;
        uint32 delay = 0;
        std::vector<Patch> patches;
    };

    ObjectGuid Show(Unit* caster, Position const& where, uint32 spell, uint32 duration)
    {
        auto* object = new DynamicObject();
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

    void Affect(DynamicObject* mark, Veil veil)
    {
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck nearby(mark, Radius + 1.0f);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> search(mark, units, nearby);
        Cell::VisitObjects(mark, search, Radius + 1.0f);
        for (Unit* unit : units)
        {
            if (!unit->IsAlive() || !unit->IsInWorld() || unit->GetTransport() || unit->GetVehicle() ||
                unit->IsInFlight() || unit->IsFlying() || mark->GetExactDist2d(unit) > Radius ||
                std::abs(mark->GetPositionZ() - unit->GetPositionZ()) > 2.0f || !mark->IsWithinLOSInMap(unit))
                continue;
            if (veil == Terra)
            {
                if (!unit->IsRooted() && !unit->IsVehicle())
                    unit->KnockbackFrom(mark->GetPositionX(), mark->GetPositionY(), 1.0f, 20.0f);
            }
            else if (unit->IsPlayer() && !unit->IsImmunedToDamageOrSchool(SPELL_SCHOOL_MASK_FIRE))
                Unit::DealDamage(unit, unit, std::max<uint32>(1, unit->GetMaxHealth() / 20),
                    nullptr, DOT, SPELL_SCHOOL_MASK_FIRE, nullptr, false);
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
    auto& patches = activity->patches;
    patches.erase(std::remove_if(patches.begin(), patches.end(),
        [=](Patch& patch) { return !Advance(map, veil, patch, diff); }), patches.end());
    if (activity->delay > diff)
    {
        activity->delay -= diff;
        return;
    }
    activity->delay = urand(55000, 95000);
    // One warning per nearby group. The patch stays where it first appeared.
    map->DoForAllPlayers([&](Player* player)
    {
        if (patches.size() >= 24 || !player->IsAlive() || !player->IsInWorld() ||
            player->GetTransport() || player->GetVehicle() || player->IsFlying() || player->IsInFlight() ||
            player->IsInWater() || player->IsFalling() || player->IsBeingTeleported())
            return;
        Position pos = player->GetPosition();
        if (veil == Ember && (!player->IsOutdoors() ||
            !player->IsWithinLOS(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ() + 40.0f)))
            return;
        for (auto const& patch : patches)
            if (auto* other = map->GetDynamicObject(patch.visual))
                if (other->IsWithinDistInMap(player, 32.0f))
                    return;
        // Type 0 makes the client scale a ring to its radius. The accent keeps its native size.
        ObjectGuid guid = Show(player, pos, veil == Terra ? FaultRing : FireRing, WarningMs);
        if (guid)
            patches.push_back({guid, Show(player, pos, veil == Terra ? GroundRupture : FallingFire, WarningMs)});
    });
}
