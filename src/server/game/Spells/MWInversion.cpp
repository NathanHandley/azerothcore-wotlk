#include "MWInversion.h"
#include "SpellInfo.h"
#include "SpellAuras.h"
#include "Unit.h"

namespace
{
    struct Inversion final : DataMap::Base
    {
        bool encounter = false;
        bool veil = false;
    };

    void Change(Unit* target, bool enable, bool Inversion::*source)
    {
        Inversion* state = target->CustomData.Get<Inversion>("MW.Inversion");
        if (!state && enable)
            state = target->CustomData.GetDefault<Inversion>("MW.Inversion");
        if (!state)
            return;
        state->*source = enable;
        if (!state->encounter && !state->veil)
        {
            target->CustomData.Erase("MW.Inversion");
            // Never let a reversed periodic spell revert to its original polarity on the wrong unit.
            target->RemoveAppliedAuras([](AuraApplication const* app) { return app->IsInverted(); });
        }
    }

    MWInversion::Direction Classify(SpellEffectInfo const& effect, SpellInfo const* spell)
    {
        if (effect.IsAura())
        {
            if (effect.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)
                return MWInversion::Harm;
            if ((effect.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE || effect.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE_PERCENT) &&
                !(spell->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL))
                return MWInversion::Restore;
        }
        switch (effect.Effect)
        {
            case SPELL_EFFECT_HEAL:
            case SPELL_EFFECT_HEAL_PCT:
            case SPELL_EFFECT_HEAL_MECHANICAL:
                return MWInversion::Harm;
            case SPELL_EFFECT_SCHOOL_DAMAGE:
                if (!(spell->GetSchoolMask() & SPELL_SCHOOL_MASK_NORMAL))
                    return MWInversion::Restore;
                break;
            default:
                break;
        }
        return MWInversion::Normal;
    }
}

void MWInversion::SetEncounter(Unit* target, bool enable)
{
    Change(target, enable, &Inversion::encounter);
}

void MWInversion::SetVeil(Unit* target, bool enable)
{
    Change(target, enable, &Inversion::veil);
}

MWInversion::Direction MWInversion::For(Unit const* caster, Unit const* target, SpellInfo const* spell)
{
    if (!caster || !caster->IsPlayer() || !target || !spell ||
        !target->CustomData.Get<Inversion>("MW.Inversion"))
        return Normal;
    for (auto const& effect : spell->GetEffects())
        if (Direction direction = Classify(effect, spell))
            return direction;
    return Normal;
}

bool MWInversion::Allows(Unit const* caster, Unit const* target, Direction direction)
{
    // Never borrow the original spell's friendly/hostile targeting exceptions.
    if (direction == Restore)
        return target->IsPlayer() && (caster == target || caster->IsValidAssistTarget(target));
    return direction == Harm && caster != target && caster->IsValidAttackTarget(target);
}

uint32 MWInversion::ConvertedEffects(SpellInfo const* spell, Direction direction)
{
    uint32 mask = 0;
    for (uint32 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (Classify(spell->Effects[i], spell) == direction)
            mask |= 1u << i;
    return mask;
}
