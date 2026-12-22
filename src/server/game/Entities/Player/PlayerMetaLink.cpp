/*
 * MergedWorlds T1314: Spreading Misery, Protective Inheritance and Life Splash.  See MWMetaLink.h
 */

#include "MWMetaLink.h"
#include "CellImpl.h"
#include "Creature.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "MWAbilityLink.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWMetaMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "Player.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "Unit.h"
#include <algorithm>
#include <array>
#include <set>

namespace
{
    constexpr char const* LOG_NAME = "server.mwmetalink";
    constexpr char const* STATE_KEY = "MWMetaLinkState";

    std::array<MWMetaLink::WorldHooks, MAX_MW_WORLDS> Hooks;    // written at load only
    thread_local uint32 ApplyDepth = 0;

    struct ApplyScope
    {
        ApplyScope() { ++ApplyDepth; }
        ~ApplyScope() { --ApplyDepth; }
        ApplyScope(ApplyScope const&) = delete;
        ApplyScope& operator=(ApplyScope const&) = delete;
    };

    // An aura as plain data
    struct AuraCopy
    {
        uint32 spellId = 0;
        ObjectGuid casterGuid;
        int32 duration = 0;
        int32 maxDuration = 0;
        uint8 charges = 0;
        uint8 stacks = 1;
        uint32 effectMask = 0;
        std::array<int32, MAX_SPELL_EFFECTS> amounts = { };
        std::array<int32, MAX_SPELL_EFFECTS> baseAmounts = { };
        std::array<float, MAX_SPELL_EFFECTS> critChances = { };
        std::array<float, MAX_SPELL_EFFECTS> pctMods = { };
        bool isPetOnly = false;
    };

    // 71: one effect of the player's on one unit.  reached: every unit its chain has been on; the copies of one cast share it
    struct Harm
    {
        ObjectGuid target;
        uint8 world = MW_CLASS_WORLD_NONE;      // NONE: an aura
        uint32 id = 0;                          // the aura's spell, or the world's own number
        uint64 nextMs = 0;
        std::shared_ptr<std::set<ObjectGuid>> reached;
    };

    // 73: what a slain unit left, until its killer attacks someone else
    struct Inheritance
    {
        ObjectGuid creature;
        ObjectGuid slain;
        std::string slainName;
        uint8 form = MW_CLASS_WORLD_NONE;
        uint64 untilMs = 0;
        std::vector<AuraCopy> auras;
        std::shared_ptr<MWMetaLink::WorldEffects> worldEffects;
    };

    struct LinkKeysState : public DataMap::Base
    {
        std::vector<Harm> harms;
        std::vector<Inheritance> inheritances;
        uint64 inheritReadyMs = 0;
        uint32 spreads = 0;
        uint32 transfers = 0;
        uint32 transferredEffects = 0;
        uint32 splashes = 0;
        uint64 splashHealing = 0;
    };

    uint64 NowMs()
    {
        return uint64(GameTime::GetGameTimeMS().count());
    }

    int32 Param(MWMetaStat stat, char const* name, int32 fallback)
    {
        return MWMetaMechanics::GetMechanicParam(uint8(stat), name, fallback);
    }

    bool Holds(Player const* player, MWMetaStat stat)
    {
        return player && player->GetMetaBonus(stat) > 0.0f;
    }

    LinkKeysState* State(Player* player)
    {
        return player->CustomData.GetDefault<LinkKeysState>(STATE_KEY);
    }

    // The player whose pet this is, null for everything else.  As mod-everquest's Unstable Companion: no totem and no charmed creature
    Player* PetOwner(Creature* creature)
    {
        if (!creature || creature->IsCharmed() || creature->IsTotem())
            return nullptr;
        if (creature->IsPet() || creature->IsGuardian())
            if (Unit* owner = creature->GetOwner())
                if (Player* player = owner->ToPlayer())
                    return player;
        if (TempSummon* summon = creature->ToTempSummon())
            if (Unit* summoner = summon->GetSummonerUnit())
                if (Player* player = summoner->ToPlayer())
                    if (player->IsModulePet(creature))
                        return player;
        return nullptr;
    }

    std::vector<Creature*> LivingPets(Player* player)
    {
        std::vector<Creature*> pets;
        for (Unit* controlled : player->m_Controlled)
            if (Creature* creature = controlled->ToCreature())
                pets.push_back(creature);
        for (Pet* pet : player->GetClassPetsOrPet())
            pets.push_back(pet);
        for (MWMetaLink::WorldHooks const& hooks : Hooks)
            if (hooks.AddPets)
                hooks.AddPets(player, pets);
        std::sort(pets.begin(), pets.end());
        pets.erase(std::unique(pets.begin(), pets.end()), pets.end());
        std::erase_if(pets, [player](Creature* creature)
        {
            return !creature || !creature->IsInWorld() || !creature->IsAlive() || creature->GetMap() != player->GetMap() || PetOwner(creature) != player;
        });
        return pets;
    }

    // The player's own group of five on this map, the player included, dead or alive
    std::vector<Player*> PartyOf(Player* player)
    {
        std::vector<Player*> party = { player };
        if (Group* group = player->GetGroup())
            for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
                if (Player* member = itr->GetSource())
                    if (member != player && member->IsInWorld() && member->FindMap() == player->FindMap() && group->SameSubGroup(player, member))
                        party.push_back(member);
        return party;
    }

    // The game form whose effects a unit has: a player's, or a pet's owner's.  NONE: WoW and EverQuest
    uint8 FormOf(Unit* unit)
    {
        Player* player = unit->IsPlayer() ? unit->ToPlayer() : PetOwner(unit->ToCreature());
        return player ? player->GetGameFormWorld() : uint8(MW_CLASS_WORLD_NONE);
    }

    MWMetaLink::WorldHooks const* HooksOf(uint8 world)
    {
        return world < MAX_MW_WORLDS ? &Hooks[world] : nullptr;
    }

    bool HasOwnEffects(uint8 world)
    {
        MWMetaLink::WorldHooks const* hooks = HooksOf(world);
        return hooks && hooks->hasOwnEffects;
    }

    // ------------------------------------------------------------------ auras as data

    AuraCopy TakeAura(Aura const* aura)
    {
        AuraCopy copy;
        copy.spellId = aura->GetId();
        copy.casterGuid = aura->GetCasterGUID();
        copy.duration = aura->GetDuration();
        copy.maxDuration = aura->GetMaxDuration();
        copy.charges = aura->GetCharges();
        copy.stacks = aura->GetStackAmount();
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect const* effect = aura->GetEffect(i))
            {
                copy.effectMask |= 1 << i;
                copy.amounts[i] = effect->GetAmount();
                copy.baseAmounts[i] = effect->GetBaseAmount();
                copy.critChances[i] = effect->GetCritChance();
                copy.pctMods[i] = effect->GetPctMods();
            }
        return copy;
    }

    // Puts the copy on target with the numbers and the time it had.  One already there that lasts as long, or a higher rank, stays
    bool GiveAura(AuraCopy copy, Unit* target)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(copy.spellId);
        if (!spellInfo || !copy.effectMask || copy.duration <= 0 || !target->IsInWorld() || !target->IsAlive() || target->IsImmunedToSpell(spellInfo))
            return false;
        if (Aura const* present = target->GetAuraOfRankedSpell(copy.spellId))
        {
            SpellInfo const* presentInfo = present->GetSpellInfo();
            if (presentInfo->Id != spellInfo->Id && presentInfo->IsHighRankOf(spellInfo))
                return false;
        }
        if (Aura const* present = target->GetAura(copy.spellId))
            if (present->IsPermanent() || present->GetDuration() >= copy.duration)
                return false;
        target->RemoveAurasDueToSpell(copy.spellId, copy.casterGuid);

        ApplyScope const scope;
        Unit* caster = ObjectAccessor::GetUnit(*target, copy.casterGuid);
        Aura* aura = Aura::TryCreate(spellInfo, copy.effectMask, target, caster, copy.baseAmounts.data(), nullptr, copy.casterGuid);
        if (!aura || aura->IsRemoved())
            return false;
        // No effect is worked out anew (recalculate mask 0): the copy keeps what the first one was worth
        aura->SetLoadedState(copy.maxDuration, copy.duration, copy.charges, copy.stacks, 0, copy.amounts.data());
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect* effect = aura->GetEffect(i))
            {
                effect->SetCritChance(copy.critChances[i]);
                effect->SetPctMods(copy.pctMods[i]);
                effect->ResetPeriodic(true);
            }
        aura->ApplyForTargets();
        return !aura->IsRemoved();
    }

    // ------------------------------------------------------------------ 71 Spreading Misery

    bool IsPeriodicDamage(AuraType type)
    {
        return type == SPELL_AURA_PERIODIC_DAMAGE || type == SPELL_AURA_PERIODIC_LEECH || type == SPELL_AURA_PERIODIC_DAMAGE_PERCENT;
    }

    // A damage over time effect put on one enemy.  Not a channel, not an area's, not a spell its caster can keep on one target only
    bool IsSingleTargetHarm(SpellInfo const* spellInfo)
    {
        if (spellInfo->IsChanneled() || spellInfo->IsPassive() || spellInfo->IsSingleTarget() || spellInfo->IsPositive())
            return false;
        bool isHarm = false;
        for (SpellEffectInfo const& effect : spellInfo->GetEffects())
        {
            if (effect.Effect != SPELL_EFFECT_APPLY_AURA || !IsPeriodicDamage(AuraType(effect.ApplyAuraName)))
                continue;
            if (effect.IsTargetingArea() || effect.ChainTarget > 1)
                return false;
            isHarm = true;
        }
        return isHarm;
    }

    void AddHarm(Player* player, ObjectGuid target, uint8 world, uint32 id, std::shared_ptr<std::set<ObjectGuid>> reached)
    {
        LinkKeysState* state = State(player);
        for (Harm const& harm : state->harms)
            if (harm.target == target && harm.world == world && harm.id == id)
                return;                         // put on again while it runs: the same chain goes on
        Harm harm;
        harm.target = target;
        harm.world = world;
        harm.id = id;
        harm.nextMs = NowMs() + uint64(std::max(Param(MW_META_STAT_SPREADING_MISERY, "MetaMechSpreadingMiseryIntervalInMS", 2000), 500));
        harm.reached = reached ? std::move(reached) : std::make_shared<std::set<ObjectGuid>>();
        harm.reached->insert(target);
        state->harms.push_back(std::move(harm));
    }

    bool HasHarm(Player* player, Unit* target, Harm const& harm)
    {
        if (harm.world == MW_CLASS_WORLD_NONE)
            return target->HasAura(harm.id, player->GetGUID());
        MWMetaLink::WorldHooks const* hooks = HooksOf(harm.world);
        return hooks && hooks->HasHarm && hooks->HasHarm(player, target, harm.id);
    }

    bool CopyHarm(Player* player, Unit* from, Unit* to, Harm const& harm)
    {
        if (harm.world != MW_CLASS_WORLD_NONE)
        {
            MWMetaLink::WorldHooks const* hooks = HooksOf(harm.world);
            ApplyScope const scope;
            return hooks && hooks->CopyHarm && hooks->CopyHarm(player, from, to, harm.id);
        }
        Aura const* aura = from->GetAura(harm.id, player->GetGUID());
        if (!aura)
            return false;
        // Another caster's effect of the same spell is that caster's: it doesn't stand in the way of this one's copy
        AuraCopy const copy = TakeAura(aura);
        SpellInfo const* spellInfo = aura->GetSpellInfo();
        if (to->IsImmunedToSpell(spellInfo))
            return false;
        if (!GiveAura(copy, to))
            return false;
        MWMetaLink::WorldHooks const* hooks = HooksOf(player->GetGameFormWorld());
        if (hooks && hooks->HarmAuraCopied)
            hooks->HarmAuraCopied(player, from, to, harm.id);
        return true;
    }

    // The nearest enemy within the radius that this chain has not been on.  True when one took the effect
    bool Spread(Player* player, Unit* from, Harm const& harm, ObjectGuid& reached)
    {
        float const radius = float(Param(MW_META_STAT_SPREADING_MISERY, "MetaMechSpreadingMiseryRadiusInYards", 8));
        SpellInfo const* spellInfo = harm.world == MW_CLASS_WORLD_NONE ? sSpellMgr->GetSpellInfo(harm.id) : nullptr;
        std::list<Unit*> units;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(from, player, radius);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(from, units, check);
        Cell::VisitObjects(from, searcher, radius);
        units.remove_if([&](Unit* unit)
        {
            // An enemy that is not fighting the player is reached only if it would attack anyway: no neutral bystander is pulled in
            return unit == from || unit->IsTotem() || harm.reached->count(unit->GetGUID()) != 0 || HasHarm(player, unit, harm) || !player->IsValidAttackTarget(unit)
                || !(unit->IsHostileTo(player) || unit->IsInCombatWith(player)) || MWAbilityLink::IsBreakableControl(unit, spellInfo) || !from->IsWithinLOSInMap(unit);
        });
        units.sort([from](Unit* a, Unit* b) { return from->GetExactDistSq(a) < from->GetExactDistSq(b); });
        for (Unit* unit : units)
        {
            if (!CopyHarm(player, from, unit, harm))
                continue;
            reached = unit->GetGUID();
            LOG_DEBUG(LOG_NAME, "Spreading Misery: {}'s effect {} (world {}) from {} to {}", player->GetName(), harm.id, uint32(harm.world),
                from->GetGUID().ToString(), reached.ToString());
            return true;
        }
        return false;
    }

    void UpdateHarms(Player* player, LinkKeysState* state)
    {
        if (!Holds(player, MW_META_STAT_SPREADING_MISERY))
        {
            state->harms.clear();
            return;
        }
        uint64 const now = NowMs();
        uint64 const interval = uint64(std::max(Param(MW_META_STAT_SPREADING_MISERY, "MetaMechSpreadingMiseryIntervalInMS", 2000), 500));
        std::vector<Harm> due;
        for (Harm& harm : state->harms)
            if (harm.nextMs <= now)
            {
                harm.nextMs = now + interval;
                due.push_back(harm);
            }
        for (Harm const& harm : due)
        {
            Unit* carrier = ObjectAccessor::GetUnit(*player, harm.target);
            if (!carrier || !carrier->IsAlive() || !HasHarm(player, carrier, harm))
            {
                std::erase_if(state->harms, [&harm](Harm const& other) { return other.target == harm.target && other.world == harm.world && other.id == harm.id; });
                continue;
            }
            ObjectGuid reached;
            if (Spread(player, carrier, harm, reached))
            {
                ++state->spreads;
                AddHarm(player, reached, harm.world, harm.id, harm.reached);
            }
        }
    }

    // ------------------------------------------------------------------ 73 Protective Inheritance

    // An effect of a pet's own, or one that only a pet can get
    bool IsPetOnly(Aura const* aura, Unit const* slain)
    {
        SpellInfo const* spellInfo = aura->GetSpellInfo();
        for (SpellEffectInfo const& effect : spellInfo->GetEffects())
            if (effect.IsEffect() && (effect.TargetA.GetTarget() == TARGET_UNIT_PET || effect.TargetB.GetTarget() == TARGET_UNIT_PET))
                return true;
        return slain->IsCreature() && aura->GetCasterGUID() == slain->GetGUID();
    }

    // A timed, beneficial effect its owner could take off.  Not one that changes what the unit is or who moves it, and not one that stays through death
    bool IsInheritable(Aura const* aura, Unit const* slain, MWMetaLink::WorldHooks const* hooks)
    {
        if (aura->IsRemoved() || aura->GetType() != UNIT_AURA_TYPE || aura->IsPassive() || aura->IsPermanent() || aura->GetDuration() <= 0 || aura->IsDeathPersistent())
            return false;
        SpellInfo const* spellInfo = aura->GetSpellInfo();
        bool const hasWorldRule = hooks && hooks->MayTransferAura;
        if (spellInfo->IsChanneled() || spellInfo->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) || (!hasWorldRule && spellInfo->HasAttribute(SPELL_ATTR0_NO_AURA_CANCEL))
            || MWMetaMechanics::IsMechanicSpell(aura->GetId()))
            return false;
        AuraApplication const* application = aura->GetApplicationOfTarget(slain->GetGUID());
        if (!application || !application->IsPositive())
            return false;
        for (AuraType type : { SPELL_AURA_MOD_SHAPESHIFT, SPELL_AURA_TRANSFORM, SPELL_AURA_MOUNTED, SPELL_AURA_MOD_POSSESS, SPELL_AURA_MOD_POSSESS_PET, SPELL_AURA_MOD_CHARM,
            SPELL_AURA_CONTROL_VEHICLE, SPELL_AURA_FEIGN_DEATH, SPELL_AURA_MOD_STEALTH, SPELL_AURA_MOD_INVISIBILITY, SPELL_AURA_BIND_SIGHT })
            if (aura->HasEffectType(type))
                return false;
        return !hasWorldRule || hooks->MayTransferAura(slain, aura->GetId());
    }

    // Who the slain belongs to: a living member of their party who holds 73 and is ready.  A pet's owner is asked first
    Player* FindHeir(Player* belongsTo, Unit const* slain)
    {
        for (Player* member : PartyOf(belongsTo))
            if (member != slain && member->IsAlive() && Holds(member, MW_META_STAT_PROTECTIVE_INHERITANCE) && State(member)->inheritReadyMs <= NowMs())
                return member;
        return nullptr;
    }

    void UpdateInheritances(Player* player, LinkKeysState* state)
    {
        uint64 const now = NowMs();
        for (size_t i = 0; i < state->inheritances.size();)
        {
            Inheritance const& inheritance = state->inheritances[i];
            Creature* creature = ObjectAccessor::GetCreature(*player, inheritance.creature);
            if (now >= inheritance.untilMs || !creature || !creature->IsAlive() || !Holds(player, MW_META_STAT_PROTECTIVE_INHERITANCE))
            {
                state->inheritances.erase(state->inheritances.begin() + i);
                continue;
            }
            Unit* target = creature->GetVictim();
            bool const isPlayersSide = target && target->IsAlive() && target->GetGUID() != inheritance.slain
                && (target->IsPlayer() || PetOwner(target->ToCreature())) && target->IsFriendlyTo(player);
            if (!isPlayersSide)
            {
                ++i;
                continue;
            }

            uint32 given = 0;
            // A Ragnarok or City of Heroes effect means nothing outside its form, and a form shows no other world's
            if (FormOf(target) == inheritance.form)
            {
                for (AuraCopy const& copy : inheritance.auras)
                    if ((!copy.isPetOnly || !target->IsPlayer()) && GiveAura(copy, target))
                        ++given;
                MWMetaLink::WorldHooks const* hooks = HooksOf(inheritance.form);
                if (inheritance.worldEffects && hooks && hooks->GiveEffects)
                {
                    ApplyScope const scope;
                    given += hooks->GiveEffects(*inheritance.worldEffects, ObjectAccessor::GetUnit(*player, inheritance.slain), target);
                }
            }
            LOG_DEBUG(LOG_NAME, "Protective Inheritance of {}: {} effects of {} to {}", player->GetName(), given, inheritance.slainName, target->GetName());
            if (!given)
            {
                state->inheritances.erase(state->inheritances.begin() + i);
                continue;
            }
            ++state->transfers;
            state->transferredEffects += given;
            state->inheritReadyMs = now + uint64(std::max(Param(MW_META_STAT_PROTECTIVE_INHERITANCE, "MetaMechProtectiveInheritanceCooldownInMS", 30000), 0));
            state->inheritances.clear();
            return;
        }
    }

    // ------------------------------------------------------------------ 75 Life Splash

    // No critical, no threat, nothing the healer's or the target's healing bonuses change.  The slain is named as the healer
    void SplashHeal(Player* holder, Unit* slain, Unit* target, uint32 maxHealth, int32 percent)
    {
        uint32 const amount = uint32(uint64(maxHealth) * uint32(std::max(percent, 0)) / 100);
        if (!amount || !target->IsAlive() || !target->IsInWorld())
            return;
        ApplyScope const scope;
        int32 gain = 0;
        if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(uint32(std::max(Param(MW_META_STAT_LIFE_SPLASH, "MetaMechLifeSplashHealSpellId", 0), 0))))
        {
            HealInfo healInfo(slain, target, amount, spellInfo, SPELL_SCHOOL_MASK_HOLY);
            Unit::CalcHealAbsorb(healInfo);
            gain = Unit::DealHeal(slain, target, healInfo.GetHeal());
            healInfo.SetEffectiveHeal(uint32(std::max(gain, 0)));
            slain->SendHealSpellLog(healInfo);
        }
        else
            gain = Unit::DealHeal(slain, target, amount);
        LinkKeysState* state = State(holder);
        ++state->splashes;
        state->splashHealing += uint64(std::max(gain, 0));
        LOG_DEBUG(LOG_NAME, "Life Splash of {}: {} healed for {} ({} of {}%) by the death of {}", holder->GetName(), target->GetName(), gain, amount, percent, slain->GetName());
    }

    void SplashParty(Player* holder, Unit* slain, uint32 maxHealth, int32 percent)
    {
        for (Player* member : PartyOf(holder))
        {
            if (member != slain)
                SplashHeal(holder, slain, member, maxHealth, percent);
            for (Creature* pet : LivingPets(member))
                if (pet != slain)
                    SplashHeal(holder, slain, pet, maxHealth, percent);
        }
    }
}

// ====================================================================== the parts others call

void MWMetaLink::SetWorldHooks(uint8 world, WorldHooks const& hooks)
{
    if (world < MAX_MW_WORLDS)
        Hooks[world] = hooks;
}

bool MWMetaLink::IsApplying()
{
    return ApplyDepth != 0;
}

struct MWMetaLink::Death::Snapshot
{
    Unit* victim = nullptr;
    Player* belongsTo = nullptr;        // the slain player, or the slain pet's owner
    uint32 maxHealth = 0;
    Player* heir = nullptr;
    Inheritance inheritance;
};

// Both are asked inside one Unit::Kill, so the pointers hold: no unit leaves the world in between
MWMetaLink::Death::Death(Unit* victim, Unit* killer)
{
    Player* belongsTo = victim->IsPlayer() ? victim->ToPlayer() : PetOwner(victim->ToCreature());
    if (!belongsTo || !belongsTo->IsInWorld() || belongsTo->FindMap() != victim->FindMap())
        return;
    _snapshot = std::make_unique<Snapshot>();
    _snapshot->victim = victim;
    _snapshot->belongsTo = belongsTo;
    _snapshot->maxHealth = victim->GetMaxHealth();

    // 73: a creature of the world's, not a player's, that was after this very unit
    Creature* creature = killer ? killer->ToCreature() : nullptr;
    if (!creature || creature->GetVictim() != victim || creature->GetCharmerOrOwnerPlayerOrPlayerItself())
        return;
    Player* heir = FindHeir(belongsTo, victim);
    if (!heir)
        return;
    Inheritance& inheritance = _snapshot->inheritance;
    inheritance.creature = creature->GetGUID();
    inheritance.slain = victim->GetGUID();
    inheritance.slainName = victim->GetName();
    inheritance.form = FormOf(victim);
    WorldHooks const* hooks = HooksOf(inheritance.form);
    if (!HasOwnEffects(inheritance.form))
        for (auto const& [spellId, aura] : victim->GetOwnedAuras())
            if (IsInheritable(aura, victim, hooks))
            {
                AuraCopy copy = TakeAura(aura);
                copy.isPetOnly = IsPetOnly(aura, victim);
                inheritance.auras.push_back(copy);
            }
    if (hooks && hooks->TakeEffects)
        inheritance.worldEffects = hooks->TakeEffects(victim);
    if (!inheritance.auras.empty() || inheritance.worldEffects)
        _snapshot->heir = heir;
}

MWMetaLink::Death::~Death() = default;

void MWMetaLink::Death::Finish(bool isAngel)
{
    // A module may have raised the unit again at its death (Ragnarok's Kaizel): then it did not die
    if (!_snapshot || (_snapshot->victim->IsAlive() && !isAngel))
        return;
    Snapshot& death = *_snapshot;

    if (death.heir && death.heir->IsInWorld())
    {
        death.inheritance.untilMs = NowMs() + uint64(std::max(Param(MW_META_STAT_PROTECTIVE_INHERITANCE, "MetaMechProtectiveInheritanceWaitInMS", 5000), 0));
        State(death.heir)->inheritances.push_back(std::move(death.inheritance));
    }

    if (Player* slain = death.victim->ToPlayer())
    {
        if (Holds(slain, MW_META_STAT_LIFE_SPLASH))
            SplashParty(slain, slain, death.maxHealth, Param(MW_META_STAT_LIFE_SPLASH, "MetaMechLifeSplashOwnDeathPercent", 100));
        for (Player* member : PartyOf(slain))
            if (member != slain && Holds(member, MW_META_STAT_LIFE_SPLASH))
                SplashHeal(member, slain, member, death.maxHealth, Param(MW_META_STAT_LIFE_SPLASH, "MetaMechLifeSplashMemberDeathPercent", 25));
    }
    else if (Holds(death.belongsTo, MW_META_STAT_LIFE_SPLASH))
        SplashParty(death.belongsTo, death.victim, death.maxHealth, Param(MW_META_STAT_LIFE_SPLASH, "MetaMechLifeSplashPetDeathPercent", 50));
}

void MWMetaLink::OnAuraApply(Unit* target, Aura* aura)
{
    if (ApplyDepth || !aura->GetCasterGUID().IsPlayer() || aura->GetCasterGUID() == target->GetGUID() || aura->GetType() != UNIT_AURA_TYPE)
        return;
    if (!aura->HasEffectType(SPELL_AURA_PERIODIC_DAMAGE) && !aura->HasEffectType(SPELL_AURA_PERIODIC_LEECH) && !aura->HasEffectType(SPELL_AURA_PERIODIC_DAMAGE_PERCENT))
        return;
    Unit* caster = aura->GetCaster();
    Player* player = caster ? caster->ToPlayer() : nullptr;
    if (!Holds(player, MW_META_STAT_SPREADING_MISERY) || HasOwnEffects(player->GetGameFormWorld()) || aura->IsPermanent() || !IsSingleTargetHarm(aura->GetSpellInfo()))
        return;
    AddHarm(player, target->GetGUID(), MW_CLASS_WORLD_NONE, aura->GetId(), nullptr);
}

void MWMetaLink::NoteHarm(Player* player, Unit* target, uint8 world, uint32 harm)
{
    if (ApplyDepth || !target || target == player || !Holds(player, MW_META_STAT_SPREADING_MISERY))
        return;
    AddHarm(player, target->GetGUID(), world, harm, nullptr);
}

void MWMetaLink::Update(Player* player)
{
    LinkKeysState* state = player->CustomData.Get<LinkKeysState>(STATE_KEY);
    if (!state)
        return;
    if (!state->harms.empty())
        UpdateHarms(player, state);
    if (!state->inheritances.empty())
        UpdateInheritances(player, state);
}

void MWMetaLink::BuildStateLines(Player* player, std::vector<std::string>& lines)
{
    LinkKeysState const* state = player->CustomData.Get<LinkKeysState>(STATE_KEY);
    LinkKeysState const none;
    if (!state)
        state = &none;
    uint64 const now = NowMs();
    if (Holds(player, MW_META_STAT_SPREADING_MISERY))
        lines.push_back(Acore::StringFormat("Spreading Misery: {} effects watched, {} spread", state->harms.size(), state->spreads));
    if (Holds(player, MW_META_STAT_PROTECTIVE_INHERITANCE))
        lines.push_back(Acore::StringFormat("Protective Inheritance: {} waiting, {} transfers with {} effects, next in {} ms", state->inheritances.size(), state->transfers,
            state->transferredEffects, state->inheritReadyMs > now ? state->inheritReadyMs - now : 0));
    if (Holds(player, MW_META_STAT_LIFE_SPLASH))
        lines.push_back(Acore::StringFormat("Life Splash: {} heals, {} health", state->splashes, state->splashHealing));
}
