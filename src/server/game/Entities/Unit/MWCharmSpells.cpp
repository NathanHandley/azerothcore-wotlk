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
#include "SmartAI.h"
#include "SmartScript.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "WorldPacket.h"
#include <algorithm>

namespace
{
    // Per world id; written at startup and at .reload config (the world thread, no map updating: a command), read at a charm's build
    bool CharmOwnAbilitiesEnabled[MAX_MAP_WORLDS] = { true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true };

    // MW-DEV CORE-QUEUE 8m-B (PLAN-8M-B Rev 1 M1): an event's own repeatMin (the SmartEvent union keeps it at a different place per kind, as
    // SmartScript::ProcessEvent reads it: the health events go by minMaxRepeat, SmartScript.cpp:4339; minMax is the passenger events'); a kind not
    // read here has none (0: the spell's own recovery is the floor)
    uint32 RepeatMinOf(SmartEvent const& event)
    {
        switch (event.type)
        {
            case SMART_EVENT_UPDATE_IC:
            case SMART_EVENT_UPDATE_OOC:
            case SMART_EVENT_RANGE:
            case SMART_EVENT_HEALTH_PCT:
            case SMART_EVENT_TARGET_HEALTH_PCT:
                return event.minMaxRepeat.repeatMin;
            case SMART_EVENT_VICTIM_CASTING:
                return event.targetCasting.repeatMin;
            case SMART_EVENT_FRIENDLY_HEALTH:
                return event.friendlyHealth.repeatMin;
            case SMART_EVENT_FRIENDLY_IS_CC:
                return event.friendlyCC.repeatMin;
            case SMART_EVENT_FRIENDLY_MISSING_BUFF:
                return event.missingBuff.repeatMin;
            case SMART_EVENT_FRIENDLY_HEALTH_PCT:
                return event.friendlyHealthPct.repeatMin;
            default:
                return 0;
        }
    }

    // 8m-B (PLAN section 1, Rev 1 Q3): the events whose casts are the creature's abilities, and their group in the list (0 combat, 1 heal or help, 2 buff)
    bool IsAbilityEvent(SmartEvent const& event)
    {
        switch (event.type)
        {
            case SMART_EVENT_UPDATE_IC:
            case SMART_EVENT_UPDATE_OOC:
            case SMART_EVENT_HEALTH_PCT:
            case SMART_EVENT_RANGE:
            case SMART_EVENT_TARGET_HEALTH_PCT:
            case SMART_EVENT_VICTIM_CASTING:
            case SMART_EVENT_FRIENDLY_HEALTH:
            case SMART_EVENT_FRIENDLY_IS_CC:
            case SMART_EVENT_FRIENDLY_MISSING_BUFF:
            case SMART_EVENT_FRIENDLY_HEALTH_PCT:
                return true;
            default:
                return false;
        }
    }

    // Rev 1 Q3: reactions (an enemy's cast, a friend's crowd control) and one-shot health casts start click-only
    bool StartsDisabled(SmartEvent const& event)
    {
        switch (event.type)
        {
            case SMART_EVENT_VICTIM_CASTING:
            case SMART_EVENT_FRIENDLY_IS_CC:
                return true;
            case SMART_EVENT_HEALTH_PCT:
            case SMART_EVENT_TARGET_HEALTH_PCT:
                return event.minMaxRepeat.repeatMin == 0 && event.minMaxRepeat.repeatMax == 0;
            default:
                return false;
        }
    }

    // 8m-B (Rev 1 M2): an ability is a spell whose every effect is one of these; a triggered spell must pass too (depth 2)
    bool IsAbilitySpell(SpellInfo const* spellInfo, uint8 depth)
    {
        if (!spellInfo || spellInfo->IsPassive() || depth > 2)
            return false;
        bool any = false;
        for (SpellEffectInfo const& effect : spellInfo->GetEffects())
        {
            if (!effect.Effect)
                continue;
            any = true;
            switch (effect.Effect)
            {
                case SPELL_EFFECT_SCHOOL_DAMAGE:
                case SPELL_EFFECT_WEAPON_DAMAGE:
                case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
                case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
                case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
                case SPELL_EFFECT_HEAL:
                case SPELL_EFFECT_HEAL_PCT:
                case SPELL_EFFECT_HEAL_MAX_HEALTH:
                case SPELL_EFFECT_ENERGIZE:
                case SPELL_EFFECT_ENERGIZE_PCT:
                case SPELL_EFFECT_POWER_DRAIN:
                case SPELL_EFFECT_POWER_BURN:
                case SPELL_EFFECT_HEALTH_LEECH:
                case SPELL_EFFECT_DISPEL:
                case SPELL_EFFECT_INTERRUPT_CAST:
                case SPELL_EFFECT_KNOCK_BACK:
                case SPELL_EFFECT_CHARGE:
                case SPELL_EFFECT_THREAT:
                case SPELL_EFFECT_ENVIRONMENTAL_DAMAGE:
                    break;
                case SPELL_EFFECT_TRIGGER_SPELL:
                    if (!IsAbilitySpell(sSpellMgr->GetSpellInfo(effect.TriggerSpell), depth + 1))
                        return false;
                    break;
                case SPELL_EFFECT_APPLY_AURA:
                case SPELL_EFFECT_APPLY_AREA_AURA_PARTY:
                case SPELL_EFFECT_APPLY_AREA_AURA_RAID:
                case SPELL_EFFECT_APPLY_AREA_AURA_FRIEND:
                case SPELL_EFFECT_APPLY_AREA_AURA_ENEMY:
                case SPELL_EFFECT_APPLY_AREA_AURA_PET:
                case SPELL_EFFECT_APPLY_AREA_AURA_OWNER:
                case SPELL_EFFECT_PERSISTENT_AREA_AURA:
                    switch (effect.ApplyAuraName)
                    {
                        case SPELL_AURA_CONTROL_VEHICLE:
                        case SPELL_AURA_MOD_POSSESS:
                        case SPELL_AURA_MOD_CHARM:
                        case SPELL_AURA_MOD_POSSESS_PET:
                        case SPELL_AURA_TRANSFORM:
                        case SPELL_AURA_FEIGN_DEATH:
                            return false;
                        case SPELL_AURA_PERIODIC_TRIGGER_SPELL:
                        case SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE:
                            if (!IsAbilitySpell(sSpellMgr->GetSpellInfo(effect.TriggerSpell), depth + 1))
                                return false;
                            break;
                        default:
                            break;
                    }
                    break;
                default:
                    return false;
            }
        }
        return any;
    }

    // 8m-B (PLAN section 1): the core default for a charmed SmartAI creature: the casts of its own installed events (read from memory, no DB).  The
    // map thread, inside Unit::SetCharmedBy.  The counts are for the build's INFO line
    void BuildDefault(Creature* charmed, MWCharmSpellList& proposed, uint32& notAbilities, uint32& noManaPool)
    {
        SmartAI* smartAI = dynamic_cast<SmartAI*>(charmed->AI());
        if (!smartAI)
            return;
        struct Candidate
        {
            MWCharmSpell Entry;
            uint8 Group;
            uint32 RepeatMin;
            std::size_t Order;
        };
        std::vector<Candidate> candidates;
        // Lane Core's 8m-B review N1: a spell a WHILE_CHARMED row casts is the charm script's, so the list doesn't cast it as well
        std::vector<uint32> charmScriptSpells;
        for (SmartScriptHolder const& holder : smartAI->GetScript()->GetEvents())
        {
            if (!(holder.event.event_flags & SMART_EVENT_FLAG_WHILE_CHARMED))
                continue;
            if (holder.GetActionType() == SMART_ACTION_CAST || holder.GetActionType() == SMART_ACTION_SELF_CAST ||
                holder.GetActionType() == SMART_ACTION_INVOKER_CAST)
                charmScriptSpells.push_back(holder.action.cast.spell);
            else if (holder.GetActionType() == SMART_ACTION_CROSS_CAST)
                charmScriptSpells.push_back(holder.action.crossCast.spell);
        }
        for (SmartScriptHolder const& holder : smartAI->GetScript()->GetEvents())
        {
            if (holder.source_type != SMART_SCRIPT_TYPE_CREATURE || !IsAbilityEvent(holder.event) || (holder.event.event_flags & SMART_EVENT_FLAG_WHILE_CHARMED))
                continue;
            uint32 spellId = 0;
            switch (holder.GetActionType())
            {
                case SMART_ACTION_CAST:
                case SMART_ACTION_SELF_CAST:
                case SMART_ACTION_INVOKER_CAST:
                    spellId = holder.action.cast.spell;
                    break;
                case SMART_ACTION_CROSS_CAST:
                    if (holder.action.crossCast.targetType == SMART_TARGET_SELF)
                        spellId = holder.action.crossCast.spell;
                    break;
                default:
                    break;
            }
            if (!spellId || std::find(charmScriptSpells.begin(), charmScriptSpells.end(), spellId) != charmScriptSpells.end() ||
                std::any_of(candidates.begin(), candidates.end(), [spellId](Candidate const& c) { return c.Entry.SpellId == spellId; }) ||
                std::any_of(proposed.begin(), proposed.end(), [spellId](MWCharmSpell const& e) { return e.SpellId == spellId; }))
                continue;
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
            if (!spellInfo)
                continue;                                   // Build's ERROR is for a provider; SmartAI already reports its own unknown spells
            if (!IsAbilitySpell(spellInfo, 0))
            {
                ++notAbilities;
                continue;
            }
            // Rev 1 Q2: the creature pays; a mana spell of a creature with no mana pool can never be cast
            if (spellInfo->PowerType == POWER_MANA && (spellInfo->ManaCost || spellInfo->ManaCostPercentage) && charmed->GetMaxPower(POWER_MANA) == 0)
            {
                ++noManaPool;
                continue;
            }
            uint32 const repeatMin = RepeatMinOf(holder.event);
            uint32 const recovery = std::max(spellInfo->RecoveryTime, spellInfo->CategoryRecoveryTime);
            Candidate candidate;
            candidate.Entry.SpellId = spellId;
            candidate.Entry.Source = MW_CHARM_SPELL_DEFAULT;
            candidate.Entry.ModuleData = int32(holder.event_id);
            candidate.Entry.CooldownFloorMs = repeatMin > recovery ? repeatMin : 0;
            candidate.Entry.State = StartsDisabled(holder.event) ? ACT_DISABLED : ACT_ENABLED;
            bool const isBuff = holder.event.type == SMART_EVENT_UPDATE_OOC || holder.event.type == SMART_EVENT_FRIENDLY_MISSING_BUFF;
            candidate.Group = isBuff ? 2 : (spellInfo->IsPositive() ? 1 : 0);
            candidate.RepeatMin = repeatMin;
            candidate.Order = candidates.size();
            candidates.push_back(candidate);
        }
        std::sort(candidates.begin(), candidates.end(), [](Candidate const& a, Candidate const& b)
        {
            if (a.Group != b.Group)
                return a.Group < b.Group;
            if (a.Group == 0 && a.RepeatMin != b.RepeatMin)
                return a.RepeatMin < b.RepeatMin;
            return a.Order < b.Order;
        });
        for (Candidate const& candidate : candidates)
            proposed.push_back(candidate.Entry);
    }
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

    // 2. A world module, for its own creatures; 3. the core default (8m-B) when no module answered: a SmartAI creature's own casts
    MWCharmSpellList proposed = list;
    bool const moduleAnswered = sScriptMgr->OnCreatureBuildCharmSpells(charmed, charmer, type, proposed);
    uint32 notAbilities = 0;
    uint32 noManaPool = 0;
    if (!moduleAnswered)
        BuildDefault(charmed, proposed, notAbilities, noManaPool);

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
        // 8m-B (Rev 1 Q3): a default entry the reader starts click-only stays so
        bool const startsDisabled = entry.Source == MW_CHARM_SPELL_DEFAULT && proposal.State == ACT_DISABLED;
        if (entry.Passive || !spellInfo->IsAutocastable())
            entry.State = ACT_PASSIVE;
        else
            entry.State = spellInfo->NeedsExplicitUnitTarget() && !startsDisabled ? ACT_ENABLED : ACT_DISABLED;
        if (entry.Source == MW_CHARM_SPELL_DEFAULT)
            ++defaultCount;
        else
            ++moduleCount;
        list.push_back(entry);
    }

    std::string const skipped = notAbilities || noManaPool ? Acore::StringFormat(" ({} not abilities, {} no mana pool)", notAbilities, noManaPool) : std::string();
    if (list.size() == authoredCount)
    {
        if (!skipped.empty())
            LOG_INFO("server.mwcharm", "MW charm spells: {} (entry {}): nothing listed{}", charmed->GetGUID().ToString(), charmed->GetEntry(), skipped);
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

    LOG_INFO("server.mwcharm", "MW charm spells: {} (entry {}) {} by {}: {} authored, {} module, {} default, {} on the bar{}{}", charmed->GetGUID().ToString(),
        charmed->GetEntry(), type == CHARM_TYPE_POSSESS ? "possessed" : "charmed", charmer->GetName(), authoredCount, moduleCount, defaultCount, onBar,
        cut ? Acore::StringFormat(" ({} cut at the cap of {})", cut, MW_CHARM_SPELLS_MAX) : std::string(), skipped);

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
