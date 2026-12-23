/*
 * MergedWorlds T1328 (Nathan 2026-12-22): between a player and a Warcraft or EverQuest creature many levels above him the creature always lands its hits and
 * the player never lands one.
 *
 * The creature is at least MW.LevelGap.Levels (15) levels above the player.  Then no swing, ability or spell of the creature misses, is dodged, parried, blocked
 * in full, deflected or resisted; a shield still takes its block value off, and armor, resistance's share of the damage, absorbs, immunities and a reflected spell
 * stay.  Every hostile swing, shot, ability and spell of the player misses, whatever his gear and his spells say; an immune or evading creature stays that.
 * A pet, guardian, totem or charmed creature counts as its player, with the player's level, on either side.
 *
 * Not touched: creatures on the maps of another game than these two, players against players, training dummies, a vehicle or a creature the player steers,
 * creatures friendly to the player, a player in GM mode, helpful spells, spells that never were an attack, and quest items used on a creature.
 */

#ifndef MW_LEVEL_GAP_H
#define MW_LEVEL_GAP_H

#include "Define.h"
#include "SharedDefines.h"

class Creature;
class Spell;
class SpellInfo;
class Unit;
class WorldObject;
enum MeleeHitOutcome : uint8;

namespace MWLevelGap
{
    enum class Rule : uint8
    {
        None,
        AlwaysLands,
        NeverLands
    };

    // What the levels say about a hit of attacker on victim.  Cheap: two levels are compared before anything else is looked at.  Any map thread
    AC_GAME_API Rule GetRule(WorldObject const* attacker, Unit const* victim);

    // The same for a spell: never lands counts for hostile attacks only
    AC_GAME_API Rule GetRule(WorldObject const* attacker, Unit const* victim, SpellInfo const* spellInfo);

    // The last word on a swing's rolled outcome (after the modules) and on a spell's result.  outcomeFlags: MWMeleeOutcomeFlags
    AC_GAME_API void Apply(Unit const* attacker, Unit const* victim, MeleeHitOutcome& outcome, uint8& outcomeFlags);
    AC_GAME_API SpellMissInfo Apply(WorldObject const* caster, Unit const* target, Spell const* spell, SpellMissInfo missInfo);
}

#endif
