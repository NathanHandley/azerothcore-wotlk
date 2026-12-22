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

// MergedWorlds research 18 chunks 18.3 and 18.14 (MWDevNotes research 18 R.6 as cut by R3.2, R.7.2 D554/D555, R2.6 D604; Lane Core's design
// scratch\lane\s1803\DESIGN.md with its Rev 1):
//   - 18.3: the identity of each world (mw_character_identity: gender, flags), one row per character and world.  No names (D620).
//   - 18.14: the last position in each world (mw_character_world_position, keyed (world, sub): sub is Primal Earth's side) and the last world played
//     (mw_character.last_world).  The class pair of a world is 10.11's remembered set (mw_character_world_set, keyed (world, plane)), which the save
//     keeps current (Player::_SaveClassSet).
// Everything here runs on the player's own thread.

#include "Map.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "MWWorlds.h"
#include "MWClasses.h"
#include "Player.h"
#include "WorldSession.h"

static_assert(MW_IDENTITY_WORLDS == MAX_MAP_WORLDS, "an identity per map world");

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// 18.3: identities
// ---------------------------------------------------------------------------------------------------------------------------------------------------

uint8 Player::GetIdentityGender(uint8 world) const
{
    // World 0 is the WoW gender itself (R.6.1: kept in step); no row: the native gender, so a caller needs no fallback
    if (world == MAP_WORLD_AZEROTH || world >= MW_IDENTITY_WORLDS || !m_mwIdentities[world].present)
        return GetNativeGender();
    return m_mwIdentities[world].gender;
}

bool Player::IsIdentitySetUp(uint8 world) const
{
    if (world >= MW_IDENTITY_WORLDS)
        return false;
    if (!m_mwIdentities[world].present)
        return world == MAP_WORLD_AZEROTH;
    return (m_mwIdentities[world].flags & MW_IDENTITY_FLAG_SET_UP) != 0;
}

bool Player::HasIdentityRow(uint8 world) const
{
    return world < MW_IDENTITY_WORLDS && m_mwIdentities[world].present;
}

uint32 Player::GetIdentityFlags(uint8 world) const
{
    return HasIdentityRow(world) ? m_mwIdentities[world].flags : 0;
}

void Player::SetIdentity(uint8 world, uint8 gender, uint32 flags)
{
    if (world >= MW_IDENTITY_WORLDS)
    {
        LOG_ERROR("server.mwclass", "Player::SetIdentity: player {} ({}): world {} is out of range; nothing set", GetName(), GetGUID().GetCounter(), uint32(world));
        return;
    }
    MWIdentityRow& row = m_mwIdentities[world];
    if (row.present && row.gender == gender && row.flags == flags)
        return;
    row.present = true;
    row.gender = gender;
    row.flags = flags;
    row.dirty = true;
    MarkSpellOwnersChanged();       // 75b-TRAVEL: a world set up now opens its teleport (0x560's travel byte), at the next update
}

void Player::_LoadIdentities(PreparedQueryResult result)
{
    for (MWIdentityRow& row : m_mwIdentities)
        row = MWIdentityRow();
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        uint8 const world = fields[0].Get<uint8>();
        if (world >= MW_IDENTITY_WORLDS)
        {
            LOG_INFO("server.mwclass", "Player::_LoadIdentities: player {} ({}): an identity row of world {} is out of range; it is not used",
                GetName(), GetGUID().GetCounter(), uint32(world));
            continue;
        }
        MWIdentityRow& row = m_mwIdentities[world];
        row.present = true;
        row.gender = fields[1].Get<uint8>();
        row.flags = fields[2].Get<uint32>();
    } while (result->NextRow());
}

// The backfill's rule (L4; the same as the pending SQL's): worlds 0 and 5, and every world the character holds a class record of or has a class
// in a slot of; the native gender; backfilled and set up.  Only for a character with no world 0 row; written at once
void Player::_FillMissingIdentities(std::vector<MWClassRecordRow> const& classRecords)
{
    if (m_mwIdentities[MAP_WORLD_AZEROTH].present)
        return;

    bool worlds[MW_IDENTITY_WORLDS] = { };
    worlds[MAP_WORLD_AZEROTH] = true;
    worlds[5] = true;   // Norrath (SHARED.md section 8)
    for (MWClassRecordRow const& record : classRecords)
        if (record.world < MW_IDENTITY_WORLDS)
            worlds[record.world] = true;
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
    {
        MWActiveClass const& active = m_mwClassSet.slots[slot];
        if (active.IsSet() && active.cls.world < MW_IDENTITY_WORLDS)
            worlds[active.cls.world] = true;
    }

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    std::string written;
    for (uint8 world = 0; world < MW_IDENTITY_WORLDS; ++world)
    {
        if (!worlds[world] || m_mwIdentities[world].present)
            continue;
        SetIdentity(world, GetNativeGender(), MW_IDENTITY_FLAG_BACKFILLED | MW_IDENTITY_FLAG_SET_UP);
        written += (written.empty() ? "" : ", ") + std::to_string(world);
    }
    _SaveIdentities(trans);
    CharacterDatabase.CommitTransaction(trans);
    LOG_INFO("server.mwclass", "Player::_FillMissingIdentities: player {} ({}) had no identity rows; backfilled worlds {}", GetName(), GetGUID().GetCounter(), written);
}

void Player::_SaveIdentities(CharacterDatabaseTransaction trans)
{
    // R.6.1: world 0's row is the WoW gender (a .modify gender, a stock change), kept in step at every save
    MWIdentityRow& azeroth = m_mwIdentities[MAP_WORLD_AZEROTH];
    if (azeroth.present && azeroth.gender != GetNativeGender())
    {
        azeroth.gender = GetNativeGender();
        azeroth.dirty = true;
    }

    // A world whose class is seated has an identity (a Ragnarok or City of Heroes class is its module's record, which the core backfill cannot
    // see): a seated class's world with no row gets the backfill's row.  Only once the character has its rows (the login fill-in ran)
    if (azeroth.present && m_mwClassSet.loaded)
    {
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        {
            MWActiveClass const& active = m_mwClassSet.slots[slot];
            if (active.IsSet() && active.cls.world < MW_IDENTITY_WORLDS && !m_mwIdentities[active.cls.world].present)
            {
                SetIdentity(active.cls.world, GetNativeGender(), MW_IDENTITY_FLAG_BACKFILLED | MW_IDENTITY_FLAG_SET_UP);
                LOG_INFO("server.mwclass", "Player::_SaveIdentities: player {} ({}): world {} has a seated class and no identity; backfilled", GetName(),
                    GetGUID().GetCounter(), uint32(active.cls.world));
            }
        }
    }

    for (uint8 world = 0; world < MW_IDENTITY_WORLDS; ++world)
    {
        MWIdentityRow& row = m_mwIdentities[world];
        if (!row.present || !row.dirty)
            continue;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_CHARACTER_IDENTITY);
        stmt->SetData(0, GetGUID().GetCounter());
        stmt->SetData(1, world);
        stmt->SetData(2, row.gender);
        stmt->SetData(3, row.flags);
        trans->Append(stmt);
        row.dirty = false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// 18.14: the last position in each world, and the last world played
// ---------------------------------------------------------------------------------------------------------------------------------------------------

void Player::_LoadWorldPositions(PreparedQueryResult result)
{
    m_mwWorldPositions.clear();
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        MWWorldPositionRow row;
        row.world = fields[0].Get<uint8>();
        row.sub = fields[1].Get<uint8>();
        row.mapId = fields[2].Get<uint16>();
        row.plane = fields[3].Get<uint8>();
        row.x = fields[4].Get<float>();
        row.y = fields[5].Get<float>();
        row.z = fields[6].Get<float>();
        row.o = fields[7].Get<float>();
        row.zone = fields[8].Get<uint16>();
        row.updatedAt = fields[9].Get<uint32>();
        m_mwWorldPositions.push_back(row);
    } while (result->NextRow());
}

MWWorldPositionRow const* Player::GetWorldPositionRow(uint8 world, uint8 sub) const
{
    for (MWWorldPositionRow const& row : m_mwWorldPositions)
        if (row.world == world && row.sub == sub)
            return &row;
    return nullptr;
}

uint8 Player::GetWorldPositionSub(uint8 world) const
{
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world);
    return handler ? handler->GetWorldPositionSub(this) : 0;
}

MWWorldPositionRow const* Player::GetNewestWorldPositionRow(std::initializer_list<uint8> worlds) const
{
    // The newest of the worlds' rows, every sub included (a tie: the first found, world order then load order)
    MWWorldPositionRow const* newest = nullptr;
    for (MWWorldPositionRow const& row : m_mwWorldPositions)
        for (uint8 world : worlds)
            if (row.world == world && (!newest || row.updatedAt > newest->updatedAt))
                newest = &row;
    return newest;
}

void Player::WriteWorldPosition(uint8 world, uint8 sub, WorldLocation const& loc, uint16 zone, CharacterDatabaseTransaction trans)
{
    // 17a D451: the data (physical) id and the plane; the true id is mapId + plane * MAP_ASTRAL_ID_OFFSET
    uint32 const trueMapId = loc.GetMapId();
    uint8 const plane = MapWorlds::GetPlaneOfMap(trueMapId);
    MWWorldPositionRow row;
    row.world = world;
    row.sub = sub;
    row.mapId = uint16(trueMapId - uint32(plane) * MAP_ASTRAL_ID_OFFSET);
    row.plane = plane;
    row.x = loc.GetPositionX();
    row.y = loc.GetPositionY();
    row.z = loc.GetPositionZ();
    row.o = loc.GetOrientation();
    row.zone = zone;
    row.updatedAt = uint32(GameTime::GetGameTime().count());

    MWWorldPositionRow* kept = nullptr;
    for (MWWorldPositionRow& existing : m_mwWorldPositions)
        if (existing.world == world && existing.sub == sub)
            kept = &existing;
    if (kept && kept->mapId == row.mapId && kept->plane == row.plane && kept->x == row.x && kept->y == row.y && kept->z == row.z && kept->o == row.o
        && kept->zone == row.zone)
        return;     // Unchanged: nothing to write (an autosave standing still)
    if (kept)
        *kept = row;
    else
        m_mwWorldPositions.push_back(row);

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_CHARACTER_WORLD_POSITION);
    stmt->SetData(0, GetGUID().GetCounter());
    stmt->SetData(1, row.world);
    stmt->SetData(2, row.sub);
    stmt->SetData(3, row.mapId);
    stmt->SetData(4, row.plane);
    stmt->SetData(5, row.x);
    stmt->SetData(6, row.y);
    stmt->SetData(7, row.z);
    stmt->SetData(8, row.o);
    stmt->SetData(9, row.zone);
    stmt->SetData(10, row.updatedAt);
    if (trans)
        trans->Append(stmt);
    else
        CharacterDatabase.Execute(stmt);
}

void Player::WriteLastWorld(uint8 world, CharacterDatabaseTransaction trans)
{
    if (m_mwLastWorld == world)
        return;
    m_mwLastWorld = world;
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_LAST_WORLD);
    stmt->SetData(0, world);
    stmt->SetData(1, GetGUID().GetCounter());
    if (trans)
        trans->Append(stmt);
    else
        CharacterDatabase.Execute(stmt);
}

// MW-DEV A1b (plan A1b item 6): loc is the TRUE map id (an astral twin's id on a twin); WriteWorldPosition splits it into data id + plane, and a
// reader travels to mapId + plane * MAP_ASTRAL_ID_OFFSET with TELE_TO_EXACT_MAP (or folds it when the plane is closed to the character)
bool Player::_GetStoredPlace(WorldLocation& loc, uint8& world, uint16& zone) const
{
    // Lane Two L5: on a battleground or arena map the place stored is the entry point (where the character goes back to), under ITS world; the
    // battleground's own position is never stored.  Dungeons and raids store the instance position, as stock does
    Map const* map = FindMap();
    if (map && map->IsBattlegroundOrArena())
    {
        if (m_entryPointData.joinPos.GetMapId() == MAPID_INVALID)
            return false;
        loc = m_entryPointData.joinPos;
        world = MapWorlds::GetWorldOfMap(loc.GetMapId());
        // Lane Two 18.19 review M1: no sMapMgr->GetZoneId here.  This runs in the autosave inside Player::Update (a map thread), and GetZoneId would
        // CreateBaseMap, inserting into MapMgr::i_maps while the world thread may walk it.  The entry point is where the character stood when it
        // joined, so the zone is the one the world's stored row already has (its last save before the join) when that row is on the same map;
        // else 0 (unknown: the character list shows the map's name)
        zone = 0;
        if (MWWorldPositionRow const* row = GetWorldPositionRow(world, GetWorldPositionSub(world)))
            if (uint32(row->mapId) + uint32(row->plane) * MAP_ASTRAL_ID_OFFSET == loc.GetMapId())
                zone = row->zone;
        return true;
    }
    loc = WorldLocation(GetMapId(), GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation());
    world = MapWorlds::GetWorldOfMap(GetMapId());
    zone = uint16(GetZoneId());
    return true;
}

void Player::_SaveWorldPlace(CharacterDatabaseTransaction trans)
{
    // Never during a transfer (the map is still the old one's until the arrival) or outside the world (a login's own first save is in the world)
    if (!IsInWorld() || IsBeingTeleported())
        return;
    WorldLocation loc;
    uint8 world = MAP_WORLD_AZEROTH;
    uint16 zone = 0;
    if (!_GetStoredPlace(loc, world, zone))
        return;
    WriteWorldPosition(world, GetWorldPositionSub(world), loc, zone, trans);
    WriteLastWorld(world, trans);
}

void Player::_WriteWorldDeparture(uint8 destinationWorld)
{
    // Player::TeleportTo, a far teleport to a map of another world, after the border's switch and the form's leave, still on the old map.  The
    // world left gets its last position, and the last world becomes the destination's (D555).  Outside the save, so the 8c1 mark is honoured here
    if (!IsInWorld() || (GetSession() && GetSession()->IsLogoutWithoutSave()))
        return;
    WorldLocation loc;
    uint8 world = MAP_WORLD_AZEROTH;
    uint16 zone = 0;
    if (_GetStoredPlace(loc, world, zone) && world != destinationWorld)
        WriteWorldPosition(world, GetWorldPositionSub(world), loc, zone);
    WriteLastWorld(destinationWorld);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// 18.4a: the class set, the records and the identities of a character created with the core create block (MWDevNotes research\18-4-PLAN-Rev1.md B.3)
// ---------------------------------------------------------------------------------------------------------------------------------------------------

void Player::InitClassSetAtCreate(MWCreateBlock const& block)
{
    MWClassSet& classSet = m_mwClassSet;
    classSet.role = block.role;
    classSet.secondaryRole = block.secondaryRole;
    classSet.alignment = block.alignment;

    // The pair (slots 1 and 2); the key of a WoW or EverQuest class is its id
    for (uint8 slot : { MW_CLASS_SLOT_PRIMARY, MW_CLASS_SLOT_SECONDARY })
    {
        MWCreateClass const* chosen = block.GetSlotClass(slot == MW_CLASS_SLOT_PRIMARY ? MW_CREATE_SLOT_PRIMARY : MW_CREATE_SLOT_SECONDARY);
        MWActiveClass& active = classSet.slots[slot];
        active = MWActiveClass();
        if (!chosen)
            continue;
        active.cls = MWClassId(chosen->world, chosen->classId);
        active.key = chosen->classId;
        active.info = sMWClassMgr->GetClassInfo(active.cls);
    }

    // The set is this character's own from its first save: no legacy bootstrap at the first login (a row exists), the first login's own steps
    // (the learned-spell take-over, the equipment changeover: flags 0x8 and 0x10 unset) run as for any character
    classSet.flags |= MW_CHARACTER_FLAG_SET_AT_CREATE;
    classSet.loaded = true;
    classSet.rowLoaded = true;
    classSet.dirty = true;

    // The records: the Primary at the character's start level, the Secondary at its start level (GetNewClassStartLevel); a held class (slot 3:
    // worlds 1 and 2, seated by the border at its world) at level 1, written by the save's progress path (progressMarked), peak level 1
    classSet.records.clear();
    for (MWCreateClass const& chosen : block.classes)
    {
        MWClassId const cls(chosen.world, chosen.classId);
        MWClassRecordRow row;
        row.world = chosen.world;
        row.key = chosen.classId;
        row.classId = chosen.classId;
        row.xp = 0;
        row.flags = MW_CHARACTER_CLASS_FLAG_NATIVE;
        if (chosen.slot == MW_CREATE_SLOT_PRIMARY)
            row.level = GetLevel();
        else if (chosen.slot == MW_CREATE_SLOT_SECONDARY)
            row.level = GetNewClassStartLevel(cls);
        else
        {
            row.level = 1;
            row.progressMarked = true;
            // Lane Core classset31 step C (D9 = A): the class picked for its world on the creation screen is that world's first Primary on the
            // first visit (Player::_FindFirstAllowedPrimary).  The progress statement writes row.flags (OR'ed); never cleared
            row.flags |= MW_CHARACTER_CLASS_FLAG_CREATE_PICK;
        }
        row.peakLevel = row.level;      // W1: every record starts with its own level as its peak (the Secondary's upsert writes peak_level as held)
        classSet.records.push_back(row);
    }

    // An EverQuest Primary: the class byte is its stand-in (CheckMWCreateBlock made sure the race has a start for it); the kit stays world 0's WoW
    // class's (the Secondary, active), which Player::Create gave
    MWActiveClass const& primary = classSet.slots[MW_CLASS_SLOT_PRIMARY];
    if (primary.IsSet() && primary.cls.world != MW_WORLD_AZEROTH)
    {
        if (uint8 const standin = sMWClassMgr->GetClassByte(primary.cls))
            SetByteValue(UNIT_FIELD_BYTES_0, 1, standin);   // The class byte (Unit::getClass), as the switch engine sets it (PlayerStorage.cpp ~:7160)
        m_mwClassByteIsStandIn = true;
    }

    // The identities (18.3): every set-up world, its gender, made at creation
    for (MWCreateIdentity const& identity : block.identities)
        SetIdentity(identity.world, identity.gender, MW_IDENTITY_FLAG_CREATED | MW_IDENTITY_FLAG_SET_UP);

    LOG_INFO("server.mwcreate", "Player::InitClassSetAtCreate: {}: Primary ({}, {}), Secondary ({}, {}), roles {} {}, alignment {}, {} class records, {} identities",
        GetName(), uint32(primary.cls.world), primary.cls.id, uint32(classSet.slots[MW_CLASS_SLOT_SECONDARY].cls.world),
        classSet.slots[MW_CLASS_SLOT_SECONDARY].cls.id, uint32(classSet.role), uint32(classSet.secondaryRole), uint32(classSet.alignment),
        classSet.records.size(), block.identities.size());
}

void Player::AppendCreateClassFlags(CharacterDatabaseTransaction trans) const
{
    // The pair's records are written by _SaveClassSet's upserts, which carry no flags: their NATIVE mark follows them in the same transaction (the
    // held records' progress statement carries it already)
    for (uint8 slot : { MW_CLASS_SLOT_PRIMARY, MW_CLASS_SLOT_SECONDARY })
    {
        MWActiveClass const& active = m_mwClassSet.slots[slot];
        if (!active.IsSet())
            continue;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_FLAGS);
        stmt->SetData(0, uint32(MW_CHARACTER_CLASS_FLAG_NATIVE));
        stmt->SetData(1, GetGUID().GetCounter());
        stmt->SetData(2, active.cls.world);
        stmt->SetData(3, active.key);
        trans->Append(stmt);
    }
}

void Player::ActivateClassesMadeAtCreate()
{
    // The first login of a character whose set was made at creation (MW_CHARACTER_FLAG_SET_AT_CREATE): each seated class of a world other than
    // Azeroth gets its world handler's first activation, as a switch gives it (mod-everquest's Norrath start, 18.5).  Azeroth's class had its start
    // from Player::Create (the stock kit), so it is not activated again (no second outfit)
    if (!m_mwClassSet.loaded || (m_mwClassSet.flags & MW_CHARACTER_FLAG_SET_AT_CREATE) == 0)
        return;
    for (uint8 slot : { MW_CLASS_SLOT_PRIMARY, MW_CLASS_SLOT_SECONDARY })
    {
        MWActiveClass const& active = m_mwClassSet.slots[slot];
        if (!active.IsSet() || active.cls.world == MW_WORLD_AZEROTH)
            continue;
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(active.cls.world))
        {
            handler->OnClassActivated(this, slot, active.cls, true);
            LOG_INFO("server.mwcreate", "Player::ActivateClassesMadeAtCreate: {} ({}): slot {} class ({}, {}) activated at the first login", GetName(),
                GetGUID().GetCounter(), uint32(slot), uint32(active.cls.world), active.cls.id);
        }
    }
}
