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

// MergedWorlds module guardians (MW-DEV CORE-QUEUE 8k C1): MWModuleGuardians.h has the rules

#include "MWModuleGuardians.h"
#include "DBCStores.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace
{
    constexpr uint32 MW_MODULE_GUARDIAN_REQUIRED_PROPERTIES_FLAG = 512; // Map::SummonCreature makes a Guardian of any ally/wild type with it

    struct GuardianRow
    {
        uint8 world = MW_MODULE_GUARDIAN_NO_WORLD;
        uint32 flags = 0;
        SummonPropertiesEntry const* entry = nullptr;     // the checked row: the store's (set by Freeze) or the test consumer's code-only one
        bool test = false;                                // a code-only row of the test consumer, checked when it was registered
    };

    // Written on the world thread before Freeze only; read without a lock after
    std::map<uint32, GuardianRow> _rows;
    bool _frozen = false;

    // The row check: empty when entry has a module guardian's shape, else what is wrong with it
    std::string CheckShape(SummonPropertiesEntry const* entry)
    {
        if (entry->Category != SUMMON_CATEGORY_ALLY && entry->Category != SUMMON_CATEGORY_WILD)
            return Acore::StringFormat("category {} (must be 1 ally or 0 wild: a category pet row takes the pet slot)", entry->Category);
        if (entry->Type != SUMMON_TYPE_PET)
            return Acore::StringFormat("type {} (must be 1 pet)", entry->Type);
        if (entry->Slot != 0)
            return Acore::StringFormat("slot {} (must be 0)", entry->Slot);
        if (!(entry->Flags & MW_MODULE_GUARDIAN_REQUIRED_PROPERTIES_FLAG))
            return Acore::StringFormat("flags 0x{:X} (must have 0x200)", entry->Flags);
        return {};
    }

    // True when a Register / RegisterTestEntry call may go on; otherwise it was logged and is ignored
    bool CheckRegisterCall(char const* what, uint32 id, uint8 world, uint32 flags)
    {
        auto itr = _rows.find(id);
        if (itr != _rows.end())
        {
            if (itr->second.world == world && itr->second.flags == flags)
                LOG_DEBUG("server.loading", "MWModuleGuardians: {} of summon properties {} (world {}, flags 0x{:X}) again{}: ignored", what, id,
                    uint32(world), flags, _frozen ? " after the startup check (a config reload)" : "");
            else
                LOG_ERROR("server.loading", "MWModuleGuardians: {} of summon properties {} (world {}, flags 0x{:X}) ignored: it is registered for world {} with flags 0x{:X}",
                    what, id, uint32(world), flags, uint32(itr->second.world), itr->second.flags);
            return false;
        }
        if (_frozen)
        {
            LOG_ERROR("server.loading", "MWModuleGuardians: {} of summon properties {} (world {}, flags 0x{:X}) after the startup check ignored: it was never registered, or "
                "its row was dropped; a module registers from OnAfterConfigLoad(reload = false)", what, id, uint32(world), flags);
            return false;
        }
        if (id == 0 || world == MW_MODULE_GUARDIAN_NO_WORLD || (flags & ~uint32(MW_MODULE_GUARDIAN_ALL_FLAGS)))
        {
            LOG_ERROR("server.loading", "MWModuleGuardians: {} of summon properties {} (world {}, flags 0x{:X}) ignored: a bad id, world or flag", what, id, uint32(world), flags);
            return false;
        }
        return true;
    }

    GuardianRow const* FindRow(Unit const* unit)
    {
        if (!_frozen || _rows.empty() || !unit || !unit->IsSummon())
            return nullptr;
        SummonPropertiesEntry const* properties = unit->ToTempSummon()->m_Properties;
        if (!properties)
            return nullptr;
        // The checked row itself (the store's entry, or the test consumer's), not only its id: a copy with the same id never passes
        auto itr = _rows.find(properties->Id);
        return itr != _rows.end() && itr->second.entry == properties ? &itr->second : nullptr;
    }

    bool IsDespawning(Unit const* unit)
    {
        return unit->ToTempSummon()->GetSummonType() == TEMPSUMMON_DESPAWNED;
    }
}

void MWModuleGuardians::Register(uint32 summonPropertiesId, uint8 world, uint32 flags)
{
    if (!CheckRegisterCall("Register", summonPropertiesId, world, flags))
        return;

    GuardianRow& row = _rows[summonPropertiesId];
    row.world = world;
    row.flags = flags;
    LOG_DEBUG("server.loading", "MWModuleGuardians: summon properties {} registered for world {} (flags 0x{:X}); checked at startup", summonPropertiesId,
        uint32(world), flags);
}

void MWModuleGuardians::RegisterTestEntry(SummonPropertiesEntry const* entry, uint8 world, uint32 flags)
{
    if (!entry || !CheckRegisterCall("RegisterTestEntry", entry->Id, world, flags))
        return;

    std::string const fault = CheckShape(entry);
    if (!fault.empty())
    {
        LOG_ERROR("server.loading", "MWModuleGuardians: test row {} (world {}) dropped: {}", entry->Id, uint32(world), fault);
        return;
    }

    GuardianRow& row = _rows[entry->Id];
    row.world = world;
    row.flags = flags;
    row.entry = entry;
    row.test = true;
}

void MWModuleGuardians::Freeze()
{
    if (_frozen)
        return;

    for (auto itr = _rows.begin(); itr != _rows.end();)
    {
        uint32 const id = itr->first;
        GuardianRow& row = itr->second;
        SummonPropertiesEntry const* stored = sSummonPropertiesStore.LookupEntry(id);
        if (row.test)
        {
            if (stored)
                LOG_ERROR("server.loading", "MWModuleGuardians: test row {} is also in the summon-properties store; a summon with the stored row is not a module guardian",
                    id);
            LOG_INFO("server.loading", "MWModuleGuardians: test row {} (code-only) is a module guardian row of world {} (flags 0x{:X})", id, uint32(row.world),
                row.flags);
            ++itr;
            continue;
        }

        std::string const fault = stored ? CheckShape(stored) : std::string("it is in neither SummonProperties.dbc nor summonproperties_dbc");
        if (!fault.empty())
        {
            LOG_ERROR("server.loading", "MWModuleGuardians: summon properties {} (world {}) dropped: {}", id, uint32(row.world), fault);
            itr = _rows.erase(itr);
            continue;
        }

        row.entry = stored;
        LOG_INFO("server.loading", "MWModuleGuardians: summon properties {} is a module guardian row of world {} (flags 0x{:X})", id, uint32(row.world), row.flags);
        ++itr;
    }

    _frozen = true;
    LOG_INFO("server.loading", ">> {} MergedWorlds module guardian row(s)", _rows.size());
}

bool MWModuleGuardians::IsModuleGuardian(Unit const* unit)
{
    return FindRow(unit) != nullptr;
}

bool MWModuleGuardians::IsOutOfStockFanOut(Unit const* member, Unit const* holder)
{
    return FindRow(member) && !FindRow(holder);
}

bool MWModuleGuardians::IsOwnedBy(Unit const* unit, Player const* owner)
{
    return owner && FindRow(unit) && unit->IsInWorld() && !unit->GetCharmerGUID() && unit->GetOwnerGUID() == owner->GetGUID();
}

uint8 MWModuleGuardians::GetWorld(Unit const* unit)
{
    GuardianRow const* row = FindRow(unit);
    return row ? row->world : MW_MODULE_GUARDIAN_NO_WORLD;
}

uint32 MWModuleGuardians::GetFlags(Unit const* unit)
{
    GuardianRow const* row = FindRow(unit);
    return row ? row->flags : 0;
}

bool MWModuleGuardians::KeepsOwnerOutOfCombat(Unit const* unit)
{
    if (!unit || !unit->IsSummon())   // every non-summon (players, ordinary creatures) leaves here, before any lookup
        return false;
    GuardianRow const* row = FindRow(unit);
    return row && (row->flags & MW_MODULE_GUARDIAN_NO_OWNER_COMBAT) && !unit->GetCharmerGUID() && unit->GetOwnerGUID();
}

void MWModuleGuardians::ForEachOwned(Player* owner, uint8 world, std::function<void(Guardian*)> const& fn)
{
    if (!owner || !_frozen || _rows.empty())
        return;

    std::vector<Guardian*> guardians;
    for (Unit* unit : owner->m_Controlled)
    {
        if (!unit->IsGuardian() || !unit->IsInWorld() || unit->GetOwnerGUID() != owner->GetGUID() || unit->GetCharmerGUID())
            continue;
        GuardianRow const* row = FindRow(unit);
        if (row && row->world == world && !IsDespawning(unit))
            guardians.push_back(static_cast<Guardian*>(unit));
    }

    for (Guardian* guardian : guardians)
        fn(guardian);
}

// MergedWorlds 24-P3c (G, 8k C2; BUILD-PLAN-24P3c section 6): every module guardian owner owns (IsOwnedBy: in world, no charmer), alive or dead,
// not despawning, whose row has MW_MODULE_GUARDIAN_LISTED, of any world, the living first, then in guid order (m_Controlled is ordered by pointer:
// 0x568's kind 2 entries and .mwpet focus <n> need an order that is the same from one build to the next; the living first, as the client draws only the
// first few entries and the list is capped: a corpse never takes a living guardian's place).  The set is copied first, so fn may unsummon
void MWModuleGuardians::ForEachListed(Player* owner, std::function<void(Guardian*)> const& fn)
{
    if (!owner || !_frozen || _rows.empty())
        return;

    std::vector<Guardian*> guardians;
    for (Unit* unit : owner->m_Controlled)
    {
        if (!unit->IsGuardian() || !IsOwnedBy(unit, owner) || IsDespawning(unit))
            continue;
        GuardianRow const* row = FindRow(unit);
        if (row && (row->flags & MW_MODULE_GUARDIAN_LISTED))
            guardians.push_back(static_cast<Guardian*>(unit));
    }
    std::sort(guardians.begin(), guardians.end(), [](Guardian const* a, Guardian const* b)
    {
        return a->IsAlive() != b->IsAlive() ? a->IsAlive() : a->GetGUID() < b->GetGUID();
    });

    for (Guardian* guardian : guardians)
        fn(guardian);
}

bool MWModuleGuardians::TakeFrame(Player* owner, Guardian* guardian)
{
    if (!IsOwnedBy(guardian, owner) || !guardian->IsAlive() || IsDespawning(guardian) || !guardian->HasUnitTypeMask(UNIT_MASK_CONTROLLABLE_GUARDIAN) ||
        owner->GetCharmGUID())
        return false;

    // Already the holder: the bar is sent again (a class pet's removal ends with an empty SMSG_PET_SPELLS after the stock hand-over has sent the
    // guardian's bar, Player::RemovePet), so a module refreshes it with this call
    ObjectGuid const holderGuid = owner->GetMinionGUID();
    if (holderGuid && holderGuid != guardian->GetGUID())
    {
        // Only from a module guardian of the same world: never from a class pet, a charm or another module's guardian
        Unit* holder = ObjectAccessor::GetUnit(*owner, holderGuid);
        if (!holder || holder->GetOwnerGUID() != owner->GetGUID() || GetWorld(holder) != GetWorld(guardian))
            return false;
    }

    owner->SetMinionGUID(guardian->GetGUID());
    owner->CharmSpellInitialize();
    return true;
}

bool MWModuleGuardians::IsPetCastInFlight(Player const* owner)
{
    return owner && owner->GetSession() && owner->GetSession()->GetMWPetCommandCast() >= 0;
}

void MWModuleGuardians::EndPetCast(Player* owner, Unit* pet, uint32 spellId, SpellCastResult result)
{
    if (!owner || !pet)
        return;

    int16 const cast = owner->GetSession() ? owner->GetSession()->GetMWPetCommandCast() : MW_PET_COMMAND_CAST_NONE;
    if (cast == MW_PET_COMMAND_CAST_NONE)
    {
        LOG_ERROR("server.mwpet", "MWModuleGuardians::EndPetCast: player {} ({}): spell {} of {} ended outside a pet-spell site's hook call: nothing sent", owner->GetName(),
            owner->GetGUID().GetCounter(), spellId, pet->GetGUID().ToString());
        return;
    }

    bool const castSpell = cast >= 0;
    // CMSG_PET_ACTION, accepted: the cooldown the client started runs
    if (result == SPELL_CAST_OK && !castSpell)
        return;

    // CMSG_PET_CAST_SPELL, accepted without a real cast: the client's pending cast is ended quietly (SHARED "Quiet spell refusals": that skips
    // the client's own cooldown removal, so the clear below goes with it)
    SpellCastResult const sent = result == SPELL_CAST_OK ? SPELL_FAILED_DONT_REPORT : result;
    if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
    {
        WorldPacket data(SMSG_PET_CAST_FAILED, 1 + 4 + 1);
        Spell::WriteCastResultInfo(data, owner, spellInfo, castSpell ? uint8(cast) : uint8(0), sent, SPELL_CUSTOM_ERROR_NONE);
        owner->SendDirectMessage(&data);
    }
    else    // a client's spell id the module did not validate: DEBUG, so a crafted id makes no ERROR line per packet
        LOG_DEBUG("server.mwpet", "MWModuleGuardians::EndPetCast: player {} ({}): unknown spell {}: only its cooldown is cleared", owner->GetName(),
            owner->GetGUID().GetCounter(), spellId);

    owner->SendClearCooldown(spellId, pet);
}

MWModuleGuardians::PetCommandScope::PetCommandScope(WorldSession* session, int16 cast) : _session(session), _previous(session->GetMWPetCommandCast())
{
    _session->SetMWPetCommandCast(cast);
}

MWModuleGuardians::PetCommandScope::~PetCommandScope()
{
    _session->SetMWPetCommandCast(_previous);
}
