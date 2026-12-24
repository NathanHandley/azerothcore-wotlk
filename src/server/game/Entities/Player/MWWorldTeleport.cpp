/*
 * Author: Nathan Handley (nathanhandley@protonmail.com)
 * Copyright (c) 2026 Nathan Handley + Automation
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

// MW-DEV 18.26: the per-world teleports (MWWorldTeleport.h has the overview)

#include "MWWorldTeleport.h"
#include "AreaDefines.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorldStart.h"
#include "MWWorlds.h"
#include "Map.h"
#include "MapWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"
#include <vector>

namespace
{
    constexpr uint32 SPELL_DEATH_GATE = 50977;

    // Written by Load alone, before any session; read by any thread after
    std::vector<MWWorldTeleportRow> TeleportRows;

    // Where a first arrival in Azeroth lands (Nathan 2026-12-21: Stormwind for the Alliance, Orgrimmar for the Horde).  Azeroth has no start of its own:
    // every playercreateinfo start is a Norrath map
    struct Capital
    {
        explicit Capital(char const* teleName) : name(teleName) { }

        char const* name;               // game_tele.name
        bool valid = false;
        WorldLocation loc;
    };
    Capital AllianceCapital("Stormwind");
    Capital HordeCapital("Orgrimmar");

    void LoadCapital(Capital& capital)
    {
        capital.valid = false;
        GameTele const* tele = sObjectMgr->GetGameTele(capital.name, true);
        if (tele)
        {
            capital.loc.WorldRelocate(tele->mapId, tele->position_x, tele->position_y, tele->position_z, tele->orientation);
            capital.valid = MWWorldStart::IsValidStart(MW_WORLD_AZEROTH, capital.loc);
        }
        if (!capital.valid)
            LOG_INFO("server.loading", "World teleports: the game_tele place '{}' {}: a first arrival in Azeroth that would use it is refused", capital.name,
                tele ? "is not a valid place of Azeroth" : "is missing");
    }

    // What the character should have of a row
    enum class Hold : uint8
    {
        Give,
        Take,
        Leave                           // Neither: its module's own handling stays as it is
    };

    // TODO (Nathan, DIRECTION: "For now grant one for each game to the player, and add a TODO for us to add the unlocks/restrictions later for it"): the
    // unlocks and restrictions of each world's teleport go here
    Hold GetHold(Player const* player, MWWorldTeleportRow const& row)
    {
        if (row.side == MW_TELEPORT_SIDE_NONE)
            return Hold::Give;

        // HasWorldSides (chunk 18.25): the world keeps a place per side for a Neutral character too.  Until then a Neutral has Paragon City only, or its
        // two sides would share one stored place
        MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(row.world);
        bool const hasSides = handler && handler->HasWorldSides();
        uint8 const alignment = player->GetAlignment();
        if (row.side == MW_TELEPORT_SIDE_HERO)
        {
            if (alignment != MW_ALIGNMENT_EVIL)
                return Hold::Give;
            // mod-cityofheroes teaches 299900 to everyone until 18.25: taking it away sooner would teach and remove it at every login
            return hasSides ? Hold::Take : Hold::Leave;
        }
        return alignment == MW_ALIGNMENT_EVIL || (alignment == MW_ALIGNMENT_NEUTRAL && hasSides) ? Hold::Give : Hold::Take;
    }

    // The place's name in the player's texts
    char const* GetPlaceName(MWWorldTeleportRow const& row)
    {
        switch (row.side)
        {
            case MW_TELEPORT_SIDE_HERO:     return "Paragon City";
            case MW_TELEPORT_SIDE_VILLAIN:  return "the Rogue Isles";
            default:                        return MWWorlds::GetWorldName(row.world);
        }
    }

    // The world's game, for the line that sends the player to the character screen
    char const* GetGameName(uint8 world)
    {
        switch (world)
        {
            case MW_WORLD_AZEROTH:          return "World of Warcraft";
            case MW_WORLD_MIDGARD:          return "Ragnarok Online";
            case MW_WORLD_PRIMAL_EARTH:     return "City of Heroes";
            case MW_WORLD_NORRATH:          return "EverQuest";
            default:                        return MWWorlds::GetWorldName(world);
        }
    }

    // Two of Player::TeleportTo's refusals that would last: a stored place they apply to is passed over, or the spell would end in a refusal after its
    // whole cast every time.  The Ebon Hold with the Death Knight as the Secondary, and a map of an expansion the account does not have
    bool CanLandOnMap(Player const* player, uint32 mapId)
    {
        MapEntry const* entry = sMapStore.LookupEntry(mapId);
        if (!entry || player->GetSession()->Expansion() < entry->Expansion())
            return false;
        return MapWorlds::GetDataMapId(mapId) != MAP_EBON_HOLD || !player->GetSecondaryClass().IsSet()
            || player->GetSecondaryClass().cls != MWClassId(MW_WORLD_AZEROTH, CLASS_DEATH_KNIGHT);
    }

    struct Destination
    {
        WorldLocation loc;
        uint32 options = 0;             // TeleportToOptions
        char const* source = "none";    // For the log
    };

    // Where the character lands, the first that answers:
    //   1. its stored place of this world and side, as a true map id.  Never _FindLoginIdentityRow's: that one joins Azeroth and Norrath;
    //   2. the world handler's own spot for it (Norrath: the EverQuest bind).  leaving only: it may read the database;
    //   3. the world's start (MWWorldStart::Resolve), the homebind first folded off a plane that is closed to the character;
    //   4. Azeroth only: its team's capital.
    // Starts (2 to 4) are data map ids or homes: travelled to as a hearth is, on the traveller's plane where it may stand there
    bool ResolveDestination(Player const* player, MWWorldTeleportRow const& row, bool leaving, Destination& destination)
    {
        uint8 const sub = MWWorldTeleport::GetPositionSub(row.side);
        bool const astralAccess = player->HasAstralAccess();
        destination = Destination();

        if (MWWorldPositionRow const* stored = player->GetWorldPositionRow(row.world, sub))
        {
            std::string turnedAway;
            if (MWWorldStart::ResolveStoredSpot(*stored, astralAccess, destination.loc, destination.source, turnedAway))
            {
                if (CanLandOnMap(player, destination.loc.GetMapId()))
                {
                    destination.options = TELE_TO_EXACT_MAP;
                    return true;
                }
                turnedAway = Acore::StringFormat("map {} would refuse the character", destination.loc.GetMapId());
            }
            if (leaving)
                LOG_INFO("server.mwclass", "world teleport: player {} ({}) world {} sub {}: the stored place is turned away ({})", player->GetName(),
                    player->GetGUID().GetCounter(), uint32(row.world), uint32(sub), turnedAway);
        }

        if (leaving)
            if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(row.world))
            {
                WorldLocation answer;
                if (handler->GetWorldTeleportStart(player, sub, answer))
                {
                    MWWorldStart::FoldClosedPlane(answer, astralAccess);
                    if (MWWorldStart::IsValidStart(row.world, answer) && CanLandOnMap(player, answer.GetMapId()))
                    {
                        destination.loc = answer;
                        destination.source = "the world's own spot";
                        return true;
                    }
                }
            }

        MWWorldStartHints hints;
        hints.hasHomebind = true;
        hints.homebind.WorldRelocate(player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, player->GetOrientation());
        MWWorldStart::FoldClosedPlane(hints.homebind, astralAccess);
        hints.race = player->getRace(true);
        hints.playerClass = player->getClass();
        uint8 startSource = MW_WORLD_START_NONE;
        if (MWWorldStart::Resolve(player->GetGUID(), row.world, sub, destination.loc, hints, &startSource))
        {
            destination.source = MWWorldStart::GetSourceName(startSource);
            return true;
        }

        if (row.world == MW_WORLD_AZEROTH)
        {
            Capital const& capital = player->GetTeamId(true) == TEAM_HORDE ? HordeCapital : AllianceCapital;
            if (capital.valid)
            {
                destination.loc = capital.loc;
                destination.source = "the capital";
                return true;
            }
        }
        return false;
    }
}

void MWWorldTeleport::Load()
{
    uint32 const oldMSTime = getMSTime();

    TeleportRows.clear();
    uint32 leftOut = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT world, side, spell FROM mw_world_teleport ORDER BY world, side"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWWorldTeleportRow row;
            row.world = fields[0].Get<uint8>();
            row.side = fields[1].Get<uint8>();
            row.spell = fields[2].Get<uint32>();

            char const* why = nullptr;
            if (row.world >= MAX_MW_WORLDS || row.side >= MAX_MW_TELEPORT_SIDES)
                why = "no such world or side";
            else if (row.world != MW_WORLD_AZEROTH && !sMWClassMgr->GetWorldHandler(row.world))
                why = "the world's module is not running here";
            else if (!sSpellMgr->GetSpellInfo(row.spell))
                why = "the spell is not in Spell.dbc";
            else if (Find(row.spell))
                why = "another row has the spell";
            if (why)
            {
                ++leftOut;
                LOG_INFO("server.loading", "World teleports: world {} side {} spell {} is left out: {}", uint32(row.world), uint32(row.side), row.spell, why);
                continue;
            }

            TeleportRows.push_back(row);
            sMWClassMgr->RegisterCharacterWideSpell(row.spell);
        } while (result->NextRow());
    }

    LoadCapital(AllianceCapital);
    LoadCapital(HordeCapital);

    LOG_INFO("server.loading", ">> Loaded {} world teleport spells ({} left out) in {} ms", TeleportRows.size(), leftOut, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

MWWorldTeleportRow const* MWWorldTeleport::Find(uint32 spellId)
{
    for (MWWorldTeleportRow const& row : TeleportRows)
        if (row.spell == spellId)
            return &row;
    return nullptr;
}

bool MWWorldTeleport::IsTeleportSpell(uint32 spellId)
{
    return Find(spellId) != nullptr;
}

void MWWorldTeleport::SyncSpells(Player* player, bool sendPackets)
{
    for (MWWorldTeleportRow const& row : TeleportRows)
    {
        switch (GetHold(player, row))
        {
            case Hold::Give:
                if (!player->HasSpell(row.spell))
                    player->_addSpell(row.spell, SPEC_MASK_ALL, true, false, sendPackets);
                break;
            case Hold::Take:
                if (player->HasSpell(row.spell))
                    player->removeSpell(row.spell, SPEC_MASK_ALL, false, sendPackets);
                break;
            case Hold::Leave:
                break;
        }
    }
}

MWWorldTravelState MWWorldTeleport::GetTravelState(Player const* player, uint8 world)
{
    // Standing there answers it: nothing is closed about the world the character is in (a game master's way in needs no set up character)
    if (player->IsInWorld() && MapWorlds::GetWorldOfMap(player->GetMapId()) == world)
        return MW_WORLD_TRAVEL_USABLE;
    if (!player->GetSession()->PlaysWorld(world))
        return MW_WORLD_TRAVEL_NOT_PLAYED;
    return player->IsIdentitySetUp(world) ? MW_WORLD_TRAVEL_USABLE : MW_WORLD_TRAVEL_NOT_SET_UP;
}

std::string MWWorldTeleport::GetTravelStateLine(MWWorldTravelState state, uint8 world)
{
    switch (state)
    {
        case MW_WORLD_TRAVEL_NOT_PLAYED:    return Acore::StringFormat("{} isn't available right now.", MWWorlds::GetWorldName(world));
        case MW_WORLD_TRAVEL_NOT_SET_UP:    return Acore::StringFormat("You haven't set up your {} character yet. Log out to the character list and choose \"Set up\" there.", GetGameName(world));
        default:                            return "";
    }
}

SpellCastResult MWWorldTeleport::CheckTravel(Player const* player, MWWorldTeleportRow const& row, std::string& line)
{
    line.clear();

    // A second cast while the first one's trip is on its way: nothing to say
    Map const* map = player->FindMap();
    if (!map || !player->IsInWorld() || player->IsBeingTeleported() || map->Instanceable())
        return SPELL_FAILED_NOT_HERE;

    // As Player::TeleportTo, which would refuse only after the whole cast
    if (player->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_TELEPORT) && player->GetDataMapId() == MAP_EBON_HOLD && !player->IsGameMaster()
        && !player->HasSpell(SPELL_DEATH_GATE))
        return SPELL_FAILED_NOT_HERE;

    // Every refusal below is told by its line.  SPELL_FAILED_CUSTOM_ERROR with no custom error (id 0) shows no text of its own and gives the client's
    // global cooldown back (SPELL_FAILED_DONT_REPORT would not)
    char const* const placeName = GetPlaceName(row);
    char const* const worldName = MWWorlds::GetWorldName(row.world);
    uint8 const sub = GetPositionSub(row.side);

    // The place left is where the character comes back to, and a transport's or a vehicle's is no place to stand on
    if (player->GetTransport())
    {
        line = Acore::StringFormat("You can't travel to {} from a boat or zeppelin. Wait until you are ashore.", placeName);
        return SPELL_FAILED_CUSTOM_ERROR;
    }
    if (player->GetVehicle())
    {
        line = Acore::StringFormat("You can't travel to {} from a vehicle. Get off first.", placeName);
        return SPELL_FAILED_CUSTOM_ERROR;
    }

    if (MapWorlds::GetWorldOfMap(player->GetMapId()) == row.world
        && (row.side == MW_TELEPORT_SIDE_NONE || player->GetWorldPositionSub(row.world) == sub))
    {
        line = Acore::StringFormat("You are already in {}.", placeName);
        return SPELL_FAILED_CUSTOM_ERROR;
    }

    if (MWWorldTravelState const state = GetTravelState(player, row.world); state != MW_WORLD_TRAVEL_USABLE)
    {
        line = GetTravelStateLine(state, row.world);
        return SPELL_FAILED_CUSTOM_ERROR;
    }

    if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(row.world))
    {
        std::string reason;
        if (!handler->CanTeleportToWorld(player, sub, reason))
        {
            line = reason.empty() ? Acore::StringFormat("You can't travel to {} right now.", placeName) : reason;
            return SPELL_FAILED_CUSTOM_ERROR;
        }
    }

    Destination destination;
    if (!ResolveDestination(player, row, false, destination))
    {
        line = Acore::StringFormat("You can't travel to {}: there's no place to enter it right now.", placeName);
        return SPELL_FAILED_CUSTOM_ERROR;
    }

    // The border's one lasting refusal (Player::_PrepareBorderDeparture), with its texts
    uint32 options = destination.options;
    uint32 const mapId = player->ResolveTravelMap(destination.loc.GetMapId(), options);
    MWBorderResolution resolution;
    if (player->ResolveBorderSet(row.world, MapWorlds::GetPlaneOfMap(mapId), mapId, resolution) == MW_BORDER_STEP_NONE)
    {
        line = Acore::StringFormat("None of your classes can be played in {} yet, so you cannot go there.", worldName);
        std::string seatText;
        if (resolution.seatRefused.IsSet())
            if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(resolution.seatRefused.world))
                if (!handler->CanSeatClassOnMap(player, resolution.seatRefused, MW_CLASS_SLOT_PRIMARY, mapId, seatText) && !seatText.empty())
                    line = Acore::StringFormat("{} So you cannot go to {} yet.", seatText, worldName);
        return SPELL_FAILED_CUSTOM_ERROR;
    }

    return SPELL_CAST_OK;
}

void MWWorldTeleport::Travel(Player* player, MWWorldTeleportRow const& row)
{
    Destination destination;
    if (!ResolveDestination(player, row, true, destination))
    {
        LOG_INFO("server.mwclass", "world teleport: player {} ({}) spell {}: no place to enter world {} was found", player->GetName(),
            player->GetGUID().GetCounter(), row.spell, uint32(row.world));
        return;
    }

    // Between the two sides of one world Player::TeleportTo sees no world left and writes no place, so the side stood on is written here.  A trip refused
    // after this leaves a true row: the character stands there
    if (MapWorlds::GetWorldOfMap(player->GetMapId()) == row.world)
        player->WriteWorldPosition(row.world, player->GetWorldPositionSub(row.world),
            WorldLocation(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetOrientation()),
            uint16(player->GetZoneId()));

    WorldLocation const& to = destination.loc;
    LOG_INFO("server.mwclass", "world teleport: player {} ({}) spell {} from map {} ({:.1f} {:.1f} {:.1f}) to world {} side {} map {} "
        "({:.1f} {:.1f} {:.1f}): {}", player->GetName(), player->GetGUID().GetCounter(), row.spell, player->GetMapId(), player->GetPositionX(),
        player->GetPositionY(), player->GetPositionZ(), uint32(row.world), uint32(row.side), to.GetMapId(), to.GetPositionX(), to.GetPositionY(), to.GetPositionZ(), destination.source);

    // The class pair, the game form, the pets and the place left are Player::TeleportTo's and the border's, as for any trip to another world
    if (!player->TeleportTo(to, destination.options | TELE_TO_SPELL))
        LOG_INFO("server.mwclass", "world teleport: player {} ({}) spell {}: the trip to map {} was refused", player->GetName(),
            player->GetGUID().GetCounter(), row.spell, to.GetMapId());
}
