#pragma once

#include "Define.h"

class Unit;
class SpellInfo;

namespace MWInversion
{
    enum Direction : uint8 { Normal, Restore, Harm };
    void SetEncounter(Unit* target, bool enable);
    void SetVeil(Unit* target, bool enable);
    Direction For(Unit const* caster, Unit const* target, SpellInfo const* spell);
    bool Allows(Unit const* caster, Unit const* target, Direction direction);
    uint32 ConvertedEffects(SpellInfo const* spell, Direction direction);
}
