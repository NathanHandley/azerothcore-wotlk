/*
 * MergedWorlds T1314: the Meta Keystones that act between units, in one place for every world, so that exactly one part acts on each death and each effect.
 *   71 Spreading Misery        a player's own single-target damage over time spreads every 2 seconds to one more enemy within 8 yards of who carries it
 *   73 Protective Inheritance  a creature kills the player or pet it was targeting: the beneficial effects go on to its next target
 *   75 Life Splash             a death heals the party
 *   77 Identity Symbiosis      its two locks are in PlayerAbilityLink.cpp (MWAbilityLink::GetSymbiosisLock)
 * Held: Player::GetMetaBonus(stat) > 0.  Numbers and spell ids: MWMetaMechanics, with the defaults below when a row is missing.
 * WoW, EverQuest and City of Heroes effects are auras and are handled here.  Ragnarok's are statuses of its own: mod-rowow gives them through WorldHooks,
 * and mod-cityofheroes adds what its auras leave out (the numbers behind a buff).
 * Everything runs on the map thread of the units it touches; nothing is saved.
 */

#ifndef MW_META_LINK_H
#define MW_META_LINK_H

#include "Define.h"
#include "ObjectGuid.h"
#include <memory>
#include <string>
#include <vector>

class Aura;
class Creature;
class Player;
class Unit;

namespace MWMetaLink
{
    // What a module took off a slain unit besides its auras.  Plain data only: the unit's effects are gone when it is given on
    struct WorldEffects
    {
        virtual ~WorldEffects() = default;
    };

    // A module fills in what its world does differently, at load; an entry left null means "as the core does it".  world: MWClasses.h's world number,
    // which is also the game form these are asked for
    struct WorldHooks
    {
        // The world's effects are not auras (Ragnarok): the core copies none for a unit in this form
        bool hasOwnEffects = false;
        // 73: the beneficial, timed effects on a unit about to die; null for none
        std::shared_ptr<WorldEffects> (*TakeEffects)(Unit* slain) = nullptr;
        // 73: gives them to target; how many it took
        uint32 (*GiveEffects)(WorldEffects const& effects, Unit* slain, Unit* target) = nullptr;
        // 73: may this beneficial, timed aura go on to another?  Set: it decides in place of the rule that its owner could take it off
        bool (*MayTransferAura)(Unit const* slain, uint32 spellId) = nullptr;
        // 71: a harm of the player's by the world's own number (hasOwnEffects): is it on target, and its copy from one unit to another
        bool (*HasHarm)(Player const* player, Unit const* target, uint32 harm) = nullptr;
        bool (*CopyHarm)(Player* player, Unit* from, Unit* to, uint32 harm) = nullptr;
        // 71: a copied aura's extra numbers (City of Heroes)
        void (*HarmAuraCopied)(Player* player, Unit* from, Unit* to, uint32 spellId) = nullptr;
        // 75: pets that are neither in the class pet list nor among the units the player controls (Ragnarok's mercenary)
        void (*AddPets)(Player* player, std::vector<Creature*>& pets) = nullptr;
    };
    AC_GAME_API void SetWorldHooks(uint8 world, WorldHooks const& hooks);

    // True on this thread while one of these Keystones heals or puts a copy on a unit.  Every other Keystone asks it and stays out
    AC_GAME_API bool IsApplying();

    // One death in Unit::Kill: made before the death state (and before Spirit of Redemption) takes the auras away, finished after OnUnitDeath
    class Death
    {
    public:
        Death(Unit* victim, Unit* killer);
        ~Death();
        Death(Death const&) = delete;
        Death& operator=(Death const&) = delete;
        // isAngel: a priest's Spirit of Redemption: alive for the core, dead for everyone else
        void Finish(bool isAngel);

    private:
        struct Snapshot;
        std::unique_ptr<Snapshot> _snapshot;    // null when no Keystone holder is concerned
    };

    void OnAuraApply(Unit* target, Aura* aura);
    // 71, for a world whose effects are no auras: the player's harm landed on target
    AC_GAME_API void NoteHarm(Player* player, Unit* target, uint8 world, uint32 harm);
    void Update(Player* player);
    // The GM view's lines (.eqmeta)
    AC_GAME_API void BuildStateLines(Player* player, std::vector<std::string>& lines);
}

#endif
