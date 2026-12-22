/*
 * MergedWorlds T1314: the Meta Keystones of the melee group (lanecore-DESIGN-KEYS14): 64 Blood Pact, 66 Reckless Swings, 68 Careful Strikes.  The rules every
 * engine shares are here; mod-everquest, mod-rowow and mod-cityofheroes ask them from their own hooks.
 *
 * 64 Blood Pact: a cost in Mana or SP is paid in HP, 1 for 1; one in Rage, Energy, Focus, Runic Power or City of Heroes endurance in a tenth of the same share
 * of Max HP as the cost is of that power's maximum.  Runes stay.  Refused when the cost would kill.
 * 66 Reckless Swings: a landed single-target melee ability deals its damage to one more enemy within 8 yards of the attacker, else 25% of it to the attacker, who
 * never dies of it.  Neither procs, gives a resource, or sets off a reaction, and no Keystone answers it.
 * 68 Careful Strikes: the holder's melee swings and abilities cannot miss, be avoided, glance or be blocked, armor does not reduce them, and they never crit.  An
 * immune or evading target stays so, and absorbs and percentage reductions still count.  Ranged attacks and spells are not touched.
 *
 * A Keystone is held when the player's total is above 0 and the mechanics registry is filled (mod-everquest on, its rows read).
 */

#ifndef MW_META_MELEE_H
#define MW_META_MELEE_H

#include "Define.h"
#include "ObjectGuid.h"
#include "SharedDefines.h"
#include <functional>

class Player;
class Spell;
class SpellInfo;
class Unit;
enum WeaponAttackType : uint8;

namespace MWMetaMelee
{
    // --- 64 Blood Pact
    AC_GAME_API bool HoldsBloodPact(Unit const* unit);
    // The HP that pay for this cost, 0 when the power is none the Keystone converts.  It does not ask whether the Keystone is held
    AC_GAME_API uint32 GetHealthCost(Unit const* unit, Powers power, uint32 cost);

    // --- 66 Reckless Swings
    AC_GAME_API bool HoldsRecklessSwings(Unit const* unit);
    // Whether a spell of the core path is a single-target melee ability: no proc of an aura or an item, no area, no chain (Cleave)
    AC_GAME_API bool IsSingleTargetMeleeAbility(Spell const* spell);
    // The second hit or the graze.  canHit: a game's own rule for whom this player may hit, on top of the core's
    AC_GAME_API void DealRecklessSwing(Player* player, ObjectGuid struck, uint32 damage, SpellSchoolMask schoolMask,
        std::function<bool(Unit*)> const& canHit = nullptr);

    // --- 68 Careful Strikes.  In every form: whether the Keystone is held
    AC_GAME_API bool HoldsCarefulStrikes(Unit const* unit);
    // The core path only (no game form): whether this swing (no spell) or this spell is one of the attacker's careful hits
    AC_GAME_API bool IsCarefulHit(Unit const* attacker, SpellInfo const* spellInfo, WeaponAttackType attackType);
    AC_GAME_API bool IsCarefulAbility(Unit const* attacker, SpellInfo const* spellInfo);

    // Open on this thread while a Keystone deals damage by itself: nothing may answer it
    class AC_GAME_API DamageScope
    {
    public:
        DamageScope();
        ~DamageScope();
        DamageScope(DamageScope const&) = delete;
        DamageScope& operator=(DamageScope const&) = delete;
        static bool IsOpen();
    };
}

#endif
