/*
 * MergedWorlds T1310 B (Nathan 2026-12-22): what a module's own rules do to an Ability Link's partner.  The partner is cast as a triggered spell, which a
 * module's cast hooks leave alone, so the link asks for the answer before it plans the press.  Function pointers a module fills in at load, as
 * EQMovementHooks.h; a header of its own, so a change here does not rebuild every script.  Asked and called on the player's map thread
 */

#ifndef MW_LINK_PARTNER_HOOKS_H
#define MW_LINK_PARTNER_HOOKS_H

#include "Define.h"

class Player;
class SpellInfo;
class Unit;
struct Position;

namespace MWLinkPartnerHooks
{
    // True when a rule of the player's makes this spell instant and holds it to melee range (mod-everquest's Battlemage), judged by the spell itself.
    // The link takes the instant mark of the trigger's own cast off the player first
    typedef bool (*InstantInMeleeFunction)(Player* player, SpellInfo const* spellInfo);

    AC_GAME_API extern InstantInMeleeFunction InstantInMelee;

    // Is the target, or the place when target is null, in that rule's melee range of the player
    typedef bool (*InMeleeFunction)(Player* player, Unit* target, Position const* place);

    AC_GAME_API extern InMeleeFunction InMelee;

    // Such a partner went: the rule's added cooldown
    typedef void (*WentFunction)(Player* player, SpellInfo const* spellInfo);

    AC_GAME_API extern WentFunction Went;
}

#endif
