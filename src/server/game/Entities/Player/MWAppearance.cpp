/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// MergedWorlds core transmog, chunk 66c (66e design Rev 2 sections 5.1 and 5.2): the world appearance handler registry and the stock-slot handler.
// The registry is written at startup only (the core's Azeroth handler is in it from the first call; modules register from OnAfterConfigLoad) and
// read with no lock from any thread after.

#include "MWAppearance.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWWorlds.h"
#include "Player.h"
#include <array>
#include <atomic>

static_assert(MW_APPEARANCE_SLOTS == EQUIPMENT_SLOT_END, "a look slot is an EQUIPMENT_SLOT_* (66e design E8)");

uint32 MWAppearanceHandler::GetLookKey(ItemTemplate const* proto, uint8 /*slot*/) const
{
    if (!proto)
        return 0;
    // E4: DisplayInfoID; a robe draws other geosets than a chest of the same display, so it is another look
    return (proto->DisplayInfoID & ~MW_LOOK_KEY_ROBE) | (proto->InventoryType == INVTYPE_ROBE ? MW_LOOK_KEY_ROBE : 0u);
}

MWStockSlotAppearanceHandler::MWStockSlotAppearanceHandler(uint8 world, uint32 slotMask, bool offersForeignArmor)
    : _world(world), _slotMask(slotMask), _offersForeignArmor(offersForeignArmor)
{
}

char const* MWStockSlotAppearanceHandler::GetName() const
{
    return MWWorlds::GetWorldName(_world);
}

uint32 MWStockSlotAppearanceHandler::GetItemSlotMask(ItemTemplate const* proto) const
{
    if (!proto || proto->DisplayInfoID == 0)
        return 0;
    // Q-L6: a Ragnarok item is never a stock-slot look (before R8b it has no stock type; after it, it is Midgard's)
    if (proto->World == MW_WORLD_MIDGARD)
        return 0;

    // Research 20 section 3.1: by InventoryType only.  Types above 28 (EverQuest Face 29, Arms 31, and any other) are never looks
    uint32 mask = 0;
    switch (proto->InventoryType)
    {
        case INVTYPE_HEAD:              mask = 1u << EQUIPMENT_SLOT_HEAD;       break;
        case INVTYPE_SHOULDERS:         mask = 1u << EQUIPMENT_SLOT_SHOULDERS;  break;
        case INVTYPE_CLOAK:             mask = 1u << EQUIPMENT_SLOT_BACK;       break;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:              mask = 1u << EQUIPMENT_SLOT_CHEST;      break;
        case INVTYPE_BODY:              mask = 1u << EQUIPMENT_SLOT_BODY;       break;
        case INVTYPE_TABARD:            mask = 1u << EQUIPMENT_SLOT_TABARD;     break;
        case INVTYPE_WRISTS:            mask = 1u << EQUIPMENT_SLOT_WRISTS;     break;
        case INVTYPE_HANDS:             mask = 1u << EQUIPMENT_SLOT_HANDS;      break;
        case INVTYPE_WAIST:             mask = 1u << EQUIPMENT_SLOT_WAIST;      break;
        case INVTYPE_LEGS:              mask = 1u << EQUIPMENT_SLOT_LEGS;       break;
        case INVTYPE_FEET:              mask = 1u << EQUIPMENT_SLOT_FEET;       break;
        case INVTYPE_WEAPON:            mask = (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND); break;
        case INVTYPE_2HWEAPON:                                                  // a two-handed look is not offered for the off hand
        case INVTYPE_WEAPONMAINHAND:    mask = 1u << EQUIPMENT_SLOT_MAINHAND;   break;
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_HOLDABLE:          mask = 1u << EQUIPMENT_SLOT_OFFHAND;    break;
        case INVTYPE_RANGED:
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:       mask = 1u << EQUIPMENT_SLOT_RANGED;     break;
        default:                        return 0;                               // neck, fingers, trinkets, bags, ammo, quivers, relics draw nothing
    }

    // D806: another world's armor and clothing is not offered here; its weapons and held items are
    if (!_offersForeignArmor && proto->World != _world)
        mask &= (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND) | (1u << EQUIPMENT_SLOT_RANGED);

    return mask & _slotMask;
}

namespace
{
    // Research 20 section 3.1 (D704): Head, Shoulder, Back, Chest, Shirt, Tabard, Wrist, Hands, Waist, Legs, Feet, Main Hand, Off Hand, Ranged
    constexpr uint32 AzerothLookSlotMask =
        (1u << EQUIPMENT_SLOT_HEAD) | (1u << EQUIPMENT_SLOT_SHOULDERS) | (1u << EQUIPMENT_SLOT_BACK) | (1u << EQUIPMENT_SLOT_CHEST) |
        (1u << EQUIPMENT_SLOT_BODY) | (1u << EQUIPMENT_SLOT_TABARD) | (1u << EQUIPMENT_SLOT_WRISTS) | (1u << EQUIPMENT_SLOT_HANDS) |
        (1u << EQUIPMENT_SLOT_WAIST) | (1u << EQUIPMENT_SLOT_LEGS) | (1u << EQUIPMENT_SLOT_FEET) | (1u << EQUIPMENT_SLOT_MAINHAND) |
        (1u << EQUIPMENT_SLOT_OFFHAND) | (1u << EQUIPMENT_SLOT_RANGED);

    // The registry.  Function-local, so a module's OnAfterConfigLoad never sees it unbuilt; world 0 is the core's from the first call
    std::array<MWAppearanceHandler*, MAX_MW_WORLDS>& Handlers()
    {
        static MWStockSlotAppearanceHandler azerothHandler(MW_WORLD_AZEROTH, AzerothLookSlotMask, true);
        static std::array<MWAppearanceHandler*, MAX_MW_WORLDS> handlers = [] ()
        {
            std::array<MWAppearanceHandler*, MAX_MW_WORLDS> registered = { };
            registered[MW_WORLD_AZEROTH] = &azerothHandler;
            return registered;
        }();
        return handlers;
    }

    char const* StockSlotName(uint8 slot)
    {
        switch (slot)
        {
            case EQUIPMENT_SLOT_HEAD:       return "Head";
            case EQUIPMENT_SLOT_NECK:       return "Neck";
            case EQUIPMENT_SLOT_SHOULDERS:  return "Shoulder";
            case EQUIPMENT_SLOT_BODY:       return "Shirt";
            case EQUIPMENT_SLOT_CHEST:      return "Chest";
            case EQUIPMENT_SLOT_WAIST:      return "Waist";
            case EQUIPMENT_SLOT_LEGS:       return "Legs";
            case EQUIPMENT_SLOT_FEET:       return "Feet";
            case EQUIPMENT_SLOT_WRISTS:     return "Wrist";
            case EQUIPMENT_SLOT_HANDS:      return "Hands";
            case EQUIPMENT_SLOT_FINGER1:    return "Finger";
            case EQUIPMENT_SLOT_FINGER2:    return "Finger";
            case EQUIPMENT_SLOT_TRINKET1:   return "Trinket";
            case EQUIPMENT_SLOT_TRINKET2:   return "Trinket";
            case EQUIPMENT_SLOT_BACK:       return "Back";
            case EQUIPMENT_SLOT_MAINHAND:   return "Main Hand";
            case EQUIPMENT_SLOT_OFFHAND:    return "Off Hand";
            case EQUIPMENT_SLOT_RANGED:     return "Ranged";
            case EQUIPMENT_SLOT_TABARD:     return "Tabard";
            default:                        return "Unknown";
        }
    }
}

void MWAppearance::RegisterHandler(uint8 world, MWAppearanceHandler* handler)
{
    if (world >= MAX_MW_WORLDS || !handler)
    {
        LOG_ERROR("server.loading", "MWAppearance::RegisterHandler: world {} or its handler is not valid; nothing registered", uint32(world));
        return;
    }
    if (world == MW_WORLD_PRIMAL_EARTH)
    {
        LOG_ERROR("server.loading", "MWAppearance::RegisterHandler: Primal Earth has no transmog (D711); handler {} not registered", handler->GetName());
        return;
    }
    std::array<MWAppearanceHandler*, MAX_MW_WORLDS>& handlers = Handlers();
    if (handlers[world] == handler)
        return;                                                 // a config reload registers the same handler again
    if (handlers[world])
    {
        LOG_ERROR("server.loading", "MWAppearance::RegisterHandler: world {} already has the appearance handler {}; {} is refused (a handler is never replaced)",
            uint32(world), handlers[world]->GetName(), handler->GetName());
        return;
    }
    handlers[world] = handler;
    LOG_INFO("server.loading", "MWAppearance: world {} ({}) has the appearance handler {} (slot mask 0x{:05X})", uint32(world), MWWorlds::GetWorldName(world),
        handler->GetName(), handler->GetSlotMask());
}

MWAppearanceHandler* MWAppearance::GetHandler(uint8 world)
{
    if (world >= MAX_MW_WORLDS)
        return nullptr;
    return Handlers()[world];
}

uint32 MWAppearance::GetLookWorldMask(ItemTemplate const* proto)
{
    if (!proto)
        return 0;
    uint32 mask = 0;
    std::array<MWAppearanceHandler*, MAX_MW_WORLDS> const& handlers = Handlers();
    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        if (handlers[world] && handlers[world]->GetItemSlotMask(proto) != 0)
            mask |= 1u << world;
    return mask;
}

std::string MWAppearance::GetSlotName(uint8 world, uint8 slot)
{
    if (MWAppearanceHandler const* handler = GetHandler(world))
        if (char const* name = handler->GetSlotName(slot))
            return name;
    return StockSlotName(slot);
}

// MW-DEV 66c2 (G10, O-328): the names of mw_character_appearance_learned.source, for logs and .appearance list
char const* MWAppearance::GetSourceName(uint8 source)
{
    static constexpr std::array<char const*, MAX_MW_APPEARANCE_SOURCES> names =
    {
        "bound",                // 0 MW_APPEARANCE_SOURCE_BOUND
        "quest",                // 1 MW_APPEARANCE_SOURCE_QUEST
        "imported",             // 2 MW_APPEARANCE_SOURCE_IMPORTED (66j)
        "quest history",        // 3 MW_APPEARANCE_SOURCE_QUEST_HISTORY
        "owned at the go-live", // 4 MW_APPEARANCE_SOURCE_OWNED_AT_GOLIVE
        "consumed",             // 5 MW_APPEARANCE_SOURCE_CONSUMED (66d)
        "GM",                   // 6 MW_APPEARANCE_SOURCE_GM
        "reserved",             // 7 never written (D723, void)
        "account import"        // 8 MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT (66j, O-328)
    };
    static_assert(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT == 8 && MAX_MW_APPEARANCE_SOURCES == 9, "one name per MWAppearanceSource value");
    return source < names.size() ? names[source] : "unknown";
}

// MW-DEV 66e-1 (PLAN-66e1 D5, Lane Core's ADD 3; rig only): the stand-in handlers of a self-test server.  Stock-slot handlers that count and log their
// change-hook calls (P10), made only for a world no module registered a handler for by the time World::SetInitialWorldSettings calls this (after every
// OnAfterConfigLoad), once per process
namespace
{
    class MWSelfTestStandInHandler : public MWStockSlotAppearanceHandler
    {
    public:
        MWSelfTestStandInHandler(uint8 world, uint32 slotMask, bool offersForeignArmor, char const* name)
            : MWStockSlotAppearanceHandler(world, slotMask, offersForeignArmor), _name(name) { }

        char const* GetName() const override { return _name; }

        // P6's "IsLookOfferedTo false" row: a stand-in never offers a poor-quality (grey) item, so the refusal has a driver before 66g's real rule
        bool IsLookOfferedTo(Player const* /*player*/, ItemTemplate const* proto, uint8 /*slot*/) const override
        {
            return proto && proto->Quality != ITEM_QUALITY_POOR;
        }

        void OnAppliedLooksChanged(Player* player, uint32 changedSlots, uint8 cause) override
        {
            uint32 const calls = ++_calls;
            LOG_INFO("server.mwtransmog", "MWAppearance stand-in {}: OnAppliedLooksChanged player {} ({}) slots 0x{:05X} cause {} (call {})", _name,
                player ? player->GetName() : std::string("<none>"), player ? player->GetGUID().ToString() : std::string(), changedSlots, uint32(cause), calls);
        }

        [[nodiscard]] uint32 GetCalls() const { return _calls.load(); }

    private:
        char const* _name;
        std::atomic<uint32> _calls{ 0 };
    };

    // 66g's Midgard slots (66e design 4: 0, 1, 2, 14, 15, 16) and D705's Norrath slots (no Shoulder, Shirt or Tabard: 11)
    constexpr uint32 StandInMidgardSlotMask = (1u << EQUIPMENT_SLOT_HEAD) | (1u << EQUIPMENT_SLOT_NECK) | (1u << EQUIPMENT_SLOT_SHOULDERS) |
        (1u << EQUIPMENT_SLOT_BACK) | (1u << EQUIPMENT_SLOT_MAINHAND) | (1u << EQUIPMENT_SLOT_OFFHAND);
    constexpr uint32 StandInNorrathSlotMask = AzerothLookSlotMask & ~((1u << EQUIPMENT_SLOT_SHOULDERS) | (1u << EQUIPMENT_SLOT_BODY) | (1u << EQUIPMENT_SLOT_TABARD));

    MWSelfTestStandInHandler& MidgardStandIn()
    {
        static MWSelfTestStandInHandler handler(MW_WORLD_MIDGARD, StandInMidgardSlotMask, true, "Midgard stand-in (self-test)");
        return handler;
    }

    MWSelfTestStandInHandler& NorrathStandIn()
    {
        static MWSelfTestStandInHandler handler(MW_WORLD_NORRATH, StandInNorrathSlotMask, false, "Norrath stand-in (self-test)");
        return handler;
    }

    bool s_standInsDone = false;
    bool s_standInRegistered[MAX_MW_WORLDS] = { };
}

void MWAppearance::RegisterSelfTestStandIns(bool selfTest)
{
    if (s_standInsDone)
        return;                                                 // once per process (ADD 3)
    s_standInsDone = true;
    if (!selfTest)
    {
        LOG_INFO("server.loading", "MWAppearance: no stand-in appearance handlers (MW.SelfTest.Enable = 0)");
        return;
    }
    for (MWSelfTestStandInHandler* handler : { &MidgardStandIn(), &NorrathStandIn() })
    {
        uint8 const world = handler->GetWorld();
        if (GetHandler(world))
        {
            LOG_INFO("server.loading", "MWAppearance: world {} ({}) keeps its handler {}; no stand-in", uint32(world), MWWorlds::GetWorldName(world),
                GetHandler(world)->GetName());
            continue;
        }
        // RegisterHandler's own INFO line names it ("... stand-in (self-test)"): the one line per stand-in (Lane Core N5)
        RegisterHandler(world, handler);
        s_standInRegistered[world] = GetHandler(world) == handler;
    }
}

uint32 MWAppearance::GetStandInHookCalls(uint8 world)
{
    if (world == MW_WORLD_MIDGARD && s_standInRegistered[MW_WORLD_MIDGARD])
        return MidgardStandIn().GetCalls();
    if (world == MW_WORLD_NORRATH && s_standInRegistered[MW_WORLD_NORRATH])
        return NorrathStandIn().GetCalls();
    return 0;
}
