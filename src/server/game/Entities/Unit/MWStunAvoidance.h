/*
 * MergedWorlds T1332 (Nathan 2026-12-22): a player stunned only by EverQuest stuns avoids attacks as if he weren't stunned, as in EverQuest (TAKP: neither
 * Mob::AvoidDamage nor Mob::AvoidanceCheck asks about a stun).
 *
 * Dodge, parry, block, deflect and mod-everquest's Block Body and Riposte stay, whoever attacks and whatever his classes are.  Everything else a stun does
 * stays too: no swings, no counter swing, no abilities, casts interrupted, no moving.  Creatures and pets, a mesmerize, a fear, a confusion and any other
 * game's stun, alone or together with an EverQuest one, are as they were.  MW.StunAvoidance.Enable.
 */

#ifndef MW_STUN_AVOIDANCE_H
#define MW_STUN_AVOIDANCE_H

#include "Define.h"

class Unit;

namespace MWStunAvoidance
{
    // For a unit in UNIT_STATE_CONTROLLED (ask that first, it costs nothing): whether it still avoids attacks, because it is a player and EverQuest stuns are
    // all that holds him.  Any map thread
    AC_GAME_API bool KeepsAvoidance(Unit const* victim);
}

#endif
