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

#include "MWCharmSpells.h"
#include "CharmInfo.h"
#include "Config.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "Log.h"
#include "MapWorlds.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include <algorithm>

namespace
{
    // Per world id; written at startup and at .reload config (the world thread, no map updating: a command), read at a charm's build
    bool CharmOwnAbilitiesEnabled[MAX_MAP_WORLDS] = { true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true };
}

void MWCharmSpells::LoadConfig()
{
    for (uint8 world = 0; world < MAX_MAP_WORLDS; ++world)
    {
        // No log for a missing key (default 1): only the worlds with a row are in worldserver.conf.dist
        bool const enabled = sConfigMgr->GetOption<uint32>(Acore::StringFormat("MW.World.{}.CharmOwnAbilities", uint32(world)), 1, false) != 0;
        if (enabled != CharmOwnAbilitiesEnabled[world] || !enabled)
            LOG_INFO("server.loading", "MW.World.{}.CharmOwnAbilities = {}: a creature charmed in world {} {}", uint32(world), enabled ? 1 : 0,
                uint32(world), enabled ? "keeps its own abilities (8m)" : "keeps only its authored spells (stock)");
        CharmOwnAbilitiesEnabled[world] = enabled;
    }
}

bool MWCharmSpells::IsEnabledForWorld(uint8 world)
{
    return world < MAX_MAP_WORLDS && CharmOwnAbilitiesEnabled[world];
}

void MWCharmSpells::Build(Creature* charmed, Unit* charmer, CharmType type)
{
    CharmInfo* charmInfo = charmed->GetCharmInfo();
    if (!charmInfo)
        return;

    MWCharmSpellList& list = charmInfo->GetMWCharmSpells();
    list.clear();

    // 1. Authored: m_spells, in their slots (ModuleData: the slot).  Stock's path owns them; they are listed for the rest of the chain and the
    //    GM command only, and nothing here casts, places or changes them
    for (uint8 i = 0; i < MAX_CREATURE_SPELLS; ++i)
    {
        uint32 const spellId = charmed->m_spells[i];
        SpellInfo const* spellInfo = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!spellInfo || std::any_of(list.begin(), list.end(), [spellId](MWCharmSpell const& entry) { return entry.SpellId == spellId; }))
            continue;
        MWCharmSpell entry;
        entry.SpellId = spellId;
        entry.Source = MW_CHARM_SPELL_AUTHORED;
        entry.ModuleData = int32(i);
        entry.Passive = spellInfo->IsPassive();
        list.push_back(entry);
    }
    std::size_t const authoredCount = list.size();

    if (!charmer || !charmer->IsPlayer())
        return;
    if (!IsEnabledForWorld(MapWorlds::GetWorldOfMap(charmed->GetMapId())))
        return;
    // Q7 / Rev 1 Q6: an AI that authors its charm (a SMART_EVENT_CHARMED script) keeps only its authored spells.  The AI asked is the creature's
    // own: the charm AI replaces it at the creature's next update
    if (IsCharmAuthored(charmed))
        return;

    // 2. A world module, for its own creatures; 3. the core default (8m-B, round 42: nothing yet) when no module answered
    MWCharmSpellList proposed = list;
    bool const moduleAnswered = sScriptMgr->OnCreatureBuildCharmSpells(charmed, charmer, type, proposed);

    // The proposals: the authored entries stay as built above whatever the provider did to them; every other valid, new spell is listed, to the
    // cap.  An entry a provider marked authored is its own (module)
    uint32 cut = 0;
    uint32 moduleCount = 0;
    uint32 defaultCount = 0;
    for (MWCharmSpell const& proposal : proposed)
    {
        if (!proposal.SpellId || std::any_of(list.begin(), list.end(), [&proposal](MWCharmSpell const& entry) { return entry.SpellId == proposal.SpellId; }))
            continue;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(proposal.SpellId);
        if (!spellInfo)
        {
            LOG_ERROR("server.mwcharm", "MW charm spells: a provider listed unknown spell {} for {} (entry {}): not listed", proposal.SpellId,
                charmed->GetGUID().ToString(), charmed->GetEntry());
            continue;
        }
        if (list.size() >= MW_CHARM_SPELLS_MAX)
        {
            ++cut;
            continue;
        }

        MWCharmSpell entry = proposal;
        if (entry.Source == MW_CHARM_SPELL_AUTHORED)
            entry.Source = MW_CHARM_SPELL_MODULE;
        entry.Passive = spellInfo->IsPassive();
        // Stock's autocast rule (CharmInfo::InitCharmCreateSpells): a spell that needs an explicit unit target autocasts; another autocastable
        // one can be turned on; one that can't autocast is clicked only
        if (entry.Passive || !spellInfo->IsAutocastable())
            entry.State = ACT_PASSIVE;
        else
            entry.State = spellInfo->NeedsExplicitUnitTarget() ? ACT_ENABLED : ACT_DISABLED;
        if (entry.Source == MW_CHARM_SPELL_DEFAULT)
            ++defaultCount;
        else
            ++moduleCount;
        list.push_back(entry);
    }

    if (list.size() == authoredCount)
    {
        if (cut)
            LOG_INFO("server.mwcharm", "MW charm spells: {} (entry {}): {} proposals cut at the cap of {}", charmed->GetGUID().ToString(), charmed->GetEntry(),
                cut, MW_CHARM_SPELLS_MAX);
        return;
    }

    // The bar: the listed castable entries into the free spell slots, in list order.  Charm: the pet spell slots 3-6 (4 buttons in all, O-247),
    // with their autocast state; possess: any free slot 0-9, passive (stock possess has no autocast)
    uint32 onBar = 0;
    uint8 const firstSlot = type == CHARM_TYPE_CHARM ? uint8(ACTION_BAR_INDEX_PET_SPELL_START) : uint8(ACTION_BAR_INDEX_START);
    uint8 const endSlot = type == CHARM_TYPE_CHARM ? uint8(ACTION_BAR_INDEX_PET_SPELL_END) : uint8(ACTION_BAR_INDEX_END);
    std::size_t next = authoredCount;
    for (uint8 slot = firstSlot; slot < endSlot && next < list.size(); ++slot)
    {
        UnitActionBarEntry const* barEntry = charmInfo->GetActionBarEntry(slot);
        if (barEntry->GetAction() || !barEntry->IsActionBarForSpell())
            continue;
        while (next < list.size() && list[next].Passive)
            ++next;
        if (next >= list.size())
            break;
        charmInfo->SetActionBar(slot, list[next].SpellId, type == CHARM_TYPE_CHARM ? ActiveStates(list[next].State) : ACT_PASSIVE);
        ++next;
        ++onBar;
    }

    LOG_INFO("server.mwcharm", "MW charm spells: {} (entry {}) {} by {}: {} authored, {} module, {} default, {} on the bar{}", charmed->GetGUID().ToString(),
        charmed->GetEntry(), type == CHARM_TYPE_POSSESS ? "possessed" : "charmed", charmer->GetName(), authoredCount, moduleCount, defaultCount, onBar,
        cut ? Acore::StringFormat(" ({} cut at the cap of {})", cut, MW_CHARM_SPELLS_MAX) : std::string());

    // The listed passive spells on the creature, as stock casts the authored ones; last, from a copy, as a cast may change the charm
    std::vector<uint32> passiveSpells;
    for (std::size_t i = authoredCount; i < list.size(); ++i)
        if (list[i].Passive)
            passiveSpells.push_back(list[i].SpellId);
    for (uint32 spellId : passiveSpells)
        if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
            charmed->CastSpell(charmed, spellInfo, true);
}

bool MWCharmSpells::IsCharmAuthored(Creature const* creature)
{
    // A creature's AIs are CreatureAIs (Creature::AIM_Initialize, Unit::UpdateCharmAI)
    if (UnitAI* disabledAI = creature->GetDisabledAI())
        return static_cast<CreatureAI*>(disabledAI)->IsCharmAuthored();
    return creature->AI() && creature->AI()->IsCharmAuthored();
}

bool MWCharmSpells::HasListed(Unit const* unit)
{
    if (!unit || !unit->IsCreature() || unit->IsPet() || !unit->IsCharmed())
        return false;
    CharmInfo* charmInfo = const_cast<Unit*>(unit)->GetCharmInfo();
    if (!charmInfo)
        return false;
    for (MWCharmSpell const& entry : charmInfo->GetMWCharmSpells())
        if (entry.IsListed())
            return true;
    return false;
}

MWCharmSpell const* MWCharmSpells::GetListed(Unit const* unit, uint32 spellId)
{
    if (!unit || !unit->IsCreature() || unit->IsPet() || !unit->IsCharmed())
        return nullptr;
    CharmInfo* charmInfo = const_cast<Unit*>(unit)->GetCharmInfo();
    if (!charmInfo)
        return nullptr;
    for (MWCharmSpell const& entry : charmInfo->GetMWCharmSpells())
        if (entry.SpellId == spellId)
            return entry.IsListed() ? &entry : nullptr;
    return nullptr;
}

void MWCharmSpells::ApplyCooldownFloor(Creature* creature, uint32 spellId)
{
    MWCharmSpell const* entry = GetListed(creature, spellId);
    if (!entry || !entry->CooldownFloorMs || creature->GetSpellCooldown(spellId) >= entry->CooldownFloorMs)
        return;
    uint32 const floorMs = entry->CooldownFloorMs;
    creature->AddSpellCooldown(spellId, 0, floorMs);
    if (Unit* charmer = creature->GetCharmer())
        if (Player* player = charmer->ToPlayer())
        {
            WorldPacket data;
            creature->BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_NONE, spellId, floorMs);
            player->SendDirectMessage(&data);
        }
}
