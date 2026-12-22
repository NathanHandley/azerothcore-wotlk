/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// MergedWorlds T1314: what the Meta keystones 67 Channeler's Focus, 70 Astral Oscillation and 74 All for Others need in every world, asked by the core's
// own sites and by mod-everquest, mod-rowow and mod-cityofheroes for their engines.  Numbers and spell ids are the MetaMech rows (MWMetaMechanics,
// filled by mod-everquest; empty: nothing is held).  Nobody without a keystone pays more than one load and one branch

#include "GameTime.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Player.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Totem.h"

namespace
{
    int32 KeyParam(MWMetaStat stat, char const* name, int32 fallback)
    {
        return MWMetaMechanics::GetMechanicParam(uint8(stat), name, fallback);
    }
}

bool Player::HasMetaKeystone(MWMetaStat stat) const
{
    return GetMetaBonus(stat) > 0.0f && MWMetaMechanics::IsFilled();
}

// 70: the step the whole server is on, from the uptime: fastest to slowest and back, each value once on the way, the two ends once a round
// (-50, -45, ... +25, +20, ... -45: 30 steps of 5 s)
int32 Player::GetMetaOscillationPct(uint32* msToNext /*= nullptr*/)
{
    int32 const fastest = std::clamp(KeyParam(MW_META_STAT_ASTRAL_OSCILLATION, "MetaMechAstralOscillationFastestPercent", 50), 0, 99);
    int32 const slowest = std::max(KeyParam(MW_META_STAT_ASTRAL_OSCILLATION, "MetaMechAstralOscillationSlowestPercent", 25), 0);
    int32 const step = std::max(KeyParam(MW_META_STAT_ASTRAL_OSCILLATION, "MetaMechAstralOscillationStepPercent", 5), 1);
    uint64 const interval = uint64(std::max(KeyParam(MW_META_STAT_ASTRAL_OSCILLATION, "MetaMechAstralOscillationStepInMS", 5000), 100));
    uint64 const now = uint64(GameTime::GetGameTimeMS().count());
    if (msToNext)
        *msToNext = uint32(interval - now % interval);
    int32 const rise = (fastest + slowest) / step;
    if (rise <= 0)
        return 0;
    int32 const at = int32((now / interval) % uint64(2 * rise));
    return -fastest + step * (at <= rise ? at : 2 * rise - at);
}

// 74: a spell that restores health and is cast on a friend.  A spell that harms and heals its caster beside it (a leech) is none
bool Player::IsMetaHealingSpell(SpellInfo const* spellInfo)
{
    if (!spellInfo || !spellInfo->IsPositive())
        return false;
    auto heals = [](SpellInfo const* info) -> bool
    {
        for (SpellEffectInfo const& effect : info->GetEffects())
        {
            if (effect.Effect == SPELL_EFFECT_HEAL || effect.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH || effect.Effect == SPELL_EFFECT_HEAL_PCT ||
                effect.Effect == SPELL_EFFECT_HEAL_MECHANICAL)
                return true;
            if (effect.IsAura() && (effect.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL || effect.ApplyAuraName == SPELL_AURA_OBS_MOD_HEALTH))
                return true;
        }
        return false;
    };
    if (heals(spellInfo))
        return true;
    // One that casts its heal as a second spell
    for (SpellEffectInfo const& effect : spellInfo->GetEffects())
        if (effect.Effect == SPELL_EFFECT_TRIGGER_SPELL && effect.TriggerSpell)
            if (SpellInfo const* triggered = sSpellMgr->GetSpellInfo(effect.TriggerSpell); triggered && triggered->IsPositive() && heals(triggered))
                return true;
    return false;
}

// 74, then 70 (the order of the design): the factor on a cast time that is already the player's own (haste, stat 9).  The callers ask once, at the cast's start
float Player::GetMetaKeystoneCastFactor(bool isHeal, uint32 spellId) const
{
    float factor = 1.0f;
    if (isHeal && HasMetaKeystone(MW_META_STAT_ALL_FOR_OTHERS) &&
        (!spellId || (spellId != uint32(KeyParam(MW_META_STAT_ALL_FOR_OTHERS, "MetaMechAllForOthersFullCastTimeSpell1", 0)) &&
        spellId != uint32(KeyParam(MW_META_STAT_ALL_FOR_OTHERS, "MetaMechAllForOthersFullCastTimeSpell2", 0)))))
        factor *= GetMetaFactor(-float(KeyParam(MW_META_STAT_ALL_FOR_OTHERS, "MetaMechAllForOthersCastTimeReductionPercent", 50)));
    if (HasMetaKeystone(MW_META_STAT_ASTRAL_OSCILLATION))
        factor *= GetMetaFactor(float(GetMetaOscillationPct()));
    return factor;
}

// The core's own site (WorldObject::ModSpellCastTime).  An instant spell stays one; a game form's engine asks for its own powers
int32 Player::ApplyMetaKeystoneCastTime(SpellInfo const* spellInfo, int32 castTime) const
{
    if (castTime <= 0 || (GetMetaBonus(MW_META_STAT_ALL_FOR_OTHERS) <= 0.0f && GetMetaBonus(MW_META_STAT_ASTRAL_OSCILLATION) <= 0.0f))
        return castTime;
    if (GetGameFormWorld() != MW_CLASS_WORLD_NONE || IsMetaSystemCast(spellInfo->Id))
        return castTime;
    float const factor = GetMetaKeystoneCastFactor(IsMetaHealingSpell(spellInfo), spellInfo->Id);
    return factor != 1.0f ? std::max(1, int32(float(castTime) * factor + 0.5f)) : castTime;
}

// 67: the player's Damage Done, -5% and +1% for each stack of its aura.  mod-everquest builds and takes the stacks in every world
float Player::GetMetaFocusDamageFactor() const
{
    if (GetMetaBonus(MW_META_STAT_CHANNELERS_FOCUS) <= 0.0f || !MWMetaMechanics::IsFilled())
        return 1.0f;
    int32 total = -KeyParam(MW_META_STAT_CHANNELERS_FOCUS, "MetaMechChannelersFocusDamagePenaltyPercent", 5);
    if (uint32 const spellId = uint32(KeyParam(MW_META_STAT_CHANNELERS_FOCUS, "MetaMechChannelersFocusStackSpellId", 0)))
        if (Aura const* aura = GetAura(spellId))
            total += int32(aura->GetStackAmount()) * KeyParam(MW_META_STAT_CHANNELERS_FOCUS, "MetaMechChannelersFocusDamagePercentPerStack", 1);
    return GetMetaFactor(float(total));
}

// 74: what the player does to restore its own health does nothing above the share.  Its own: healed by itself or by its totem.  A pet's, another
// player's or a dead ally's heal (75 Life Splash) is not, and neither is the natural regeneration, which never comes here
bool Player::IsMetaOwnHealBlocked(Unit const* healer) const
{
    if (GetMetaBonus(MW_META_STAT_ALL_FOR_OTHERS) <= 0.0f || !healer)
        return false;
    if (healer != this && !(healer->IsTotem() && healer->GetOwnerGUID() == GetGUID()))
        return false;
    return MWMetaMechanics::IsFilled() &&
        uint64(GetHealth()) * 100 > uint64(GetMaxHealth()) * uint64(std::max(KeyParam(MW_META_STAT_ALL_FOR_OTHERS, "MetaMechAllForOthersSelfHealMaxHealthPercent", 25), 0));
}

uint32 Player::ModifyMetaOwnHeal(Unit const* healer, Unit const* target, uint32 heal)
{
    Player const* player = heal && target ? target->ToPlayer() : nullptr;
    return player && player->IsMetaOwnHealBlocked(healer) ? 0 : heal;
}

// 74: the part of the core's regeneration tick that comes from the player's own effects (food, a self-cast regeneration, its gear) and not from its
// spirit: nothing while its own heals are blocked
int32 Player::GetMetaOwnRegenModifier(AuraType type) const
{
    int32 total = GetTotalAuraModifier(type);
    if (total <= 0 || !IsMetaOwnHealBlocked(this))
        return total;
    for (AuraEffect const* effect : GetAuraEffectsByType(type))
        if (effect->GetCasterGUID() == GetGUID() && effect->GetAmount() > 0)
            total -= effect->GetAmount();
    return std::max(total, 0);
}
