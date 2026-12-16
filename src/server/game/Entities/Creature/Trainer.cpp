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

#include "Trainer.h"
#include "Creature.h"
#include "NPCPackets.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace Trainer
{
    bool Spell::IsCastable() const
    {
        return sSpellMgr->AssertSpellInfo(SpellId)->HasEffect(SPELL_EFFECT_LEARN_SPELL);
    }

    Trainer::Trainer(uint32 trainerId, Type type, uint32 requirement, std::string greeting, std::vector<Spell> spells) : _trainerId(trainerId), _type(type), _requirement(requirement), _spells(std::move(spells))
    {
        _greeting[DEFAULT_LOCALE] = std::move(greeting);

        // MergedWorlds 27-T1 (D1064): what each row of a world-class trainer teaches, once, so neither the ownership build nor a sale walks the
        // spell's effects again.  A wrapper's spells with no SpellInfo are left out (ObjectMgr::LoadTrainers checked the row's own spell)
        if (IsWorldClass())
        {
            for (Spell const& trainerSpell : _spells)
            {
                std::vector<uint32>& taughtSpells = _worldClassTaughtSpells[trainerSpell.SpellId];
                SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(trainerSpell.SpellId);
                if (spellInfo && spellInfo->HasEffect(SPELL_EFFECT_LEARN_SPELL))
                {
                    for (SpellEffectInfo const& effect : spellInfo->GetEffects())
                        if (effect.IsEffect(SPELL_EFFECT_LEARN_SPELL) && effect.TriggerSpell && sSpellMgr->GetSpellInfo(effect.TriggerSpell))
                            taughtSpells.push_back(effect.TriggerSpell);
                }
                else
                    taughtSpells.push_back(trainerSpell.SpellId);
            }
        }
    }

    std::vector<uint32> const* Trainer::GetWorldClassTaughtSpells(uint32 spellId) const
    {
        auto itr = _worldClassTaughtSpells.find(spellId);
        return itr != _worldClassTaughtSpells.end() ? &itr->second : nullptr;
    }

    bool Trainer::IsWorldClassSpellOwned(Spell const* trainerSpell) const
    {
        std::vector<uint32> const* taughtSpells = GetWorldClassTaughtSpells(trainerSpell->SpellId);
        if (!taughtSpells || taughtSpells->empty())
            return false;
        MWClassId const cls(GetWorldClassWorld(), GetWorldClassId());
        for (uint32 spellId : *taughtSpells)
            if (!sMWClassMgr->IsCharacterWideSpell(spellId) && !sMWClassMgr->IsTrainerOwnedSpell(cls, spellId))
                return false;
        return true;
    }

    void Trainer::SendSpells(Creature* npc, Player* player, LocaleConstant locale) const
    {
        float reputationDiscount = player->GetReputationPriceDiscount(npc);

        WorldPackets::NPC::TrainerList trainerList;
        trainerList.TrainerGUID = npc->GetGUID();
        // MergedWorlds 27-T1 (D1060): a world-class trainer is a class trainer to the client, so the stock window is used
        trainerList.TrainerType = IsWorldClass() ? AsUnderlyingType(Type::Class) : AsUnderlyingType(_type);
        trainerList.Greeting = GetGreeting(locale);
        trainerList.Spells.reserve(_spells.size());
        for (Spell const& trainerSpell : _spells)
        {
            // MergedWorlds 27-T1 (D1062): a world-class trainer's own class decides, not the WoW class and race masks
            if (!IsWorldClass() && !player->IsSpellFitByClassAndRace(trainerSpell.SpellId))
                continue;

            SpellInfo const* trainerSpellInfo = sSpellMgr->AssertSpellInfo(trainerSpell.SpellId);

            bool primaryProfessionFirstRank = false;
            for (SpellEffectInfo const& spellEffectInfo : trainerSpellInfo->GetEffects())
            {
                if (!spellEffectInfo.IsEffect(SPELL_EFFECT_LEARN_SPELL))
                    continue;

                SpellInfo const* learnedSpellInfo = sSpellMgr->GetSpellInfo(spellEffectInfo.TriggerSpell);
                if (learnedSpellInfo && learnedSpellInfo->IsPrimaryProfessionFirstRank())
                    primaryProfessionFirstRank = true;
            }

            trainerList.Spells.emplace_back();
            WorldPackets::NPC::TrainerListSpell& trainerListSpell = trainerList.Spells.back();
            trainerListSpell.SpellID = trainerSpell.SpellId;
            trainerListSpell.Usable = AsUnderlyingType(GetSpellState(player, &trainerSpell));
            trainerListSpell.MoneyCost = int32(trainerSpell.MoneyCost * reputationDiscount);
            trainerListSpell.PointCost[0] = 0; // spells don't cost talent points
            trainerListSpell.PointCost[1] = (primaryProfessionFirstRank ? 1 : 0);
            trainerListSpell.ReqLevel = trainerSpell.ReqLevel;
            trainerListSpell.ReqSkillLine = trainerSpell.ReqSkillLine;
            trainerListSpell.ReqSkillRank = trainerSpell.ReqSkillRank;
            std::copy(trainerSpell.ReqAbility.begin(), trainerSpell.ReqAbility.end(), trainerListSpell.ReqAbility.begin());
        }

        sScriptMgr->OnPlayerBeforeReceiveSpellListFromTrainer(player, npc, trainerList);

        player->SendDirectMessage(trainerList.Write());
    }

    void Trainer::TeachSpell(Creature* npc, Player* player, uint32 spellId)
    {
        if (!IsTrainerValidForPlayer(player))
            return;

        Spell const* trainerSpell = GetSpell(spellId);
        if (!trainerSpell)
        {
            SendTeachFailure(npc, player, spellId, FailReason::Unavailable);
            return;
        }

        if (!CanTeachSpell(player, trainerSpell))
        {
            SendTeachFailure(npc, player, spellId, FailReason::NotEnoughSkill);
            return;
        }

        float reputationDiscount = player->GetReputationPriceDiscount(npc);
        int32 moneyCost = int32(trainerSpell->MoneyCost * reputationDiscount);
        if (!player->HasEnoughMoney(moneyCost))
        {
            SendTeachFailure(npc, player, spellId, FailReason::NotEnoughMoney);
            return;
        }

        player->ModifyMoney(-moneyCost);

        npc->SendPlaySpellVisual(179); // 53 SpellCastDirected
        npc->SendPlaySpellImpact(player->GetGUID(), 362); // 113 EmoteSalute

        // learn explicitly or cast explicitly. A cast puts each wrapped spell through learnSpell and
        // its hook, but also runs whatever else the entry does (a class mount steps the Riding skill),
        // so the entry itself is put to the hook first and a refusal skips the cast as a whole
        if (!trainerSpell->IsCastable())
            player->learnSpell(trainerSpell->SpellId, false);
        else if (sScriptMgr->OnPlayerCanLearnSpell(player, trainerSpell->SpellId))
            player->CastSpell(player, trainerSpell->SpellId, true);

        SendTeachSucceeded(npc, player, spellId);

        sScriptMgr->OnPlayerAfterTrainSpell(player, npc, spellId);
    }

    Spell const* Trainer::GetSpell(uint32 spellId) const
    {
        auto itr = std::find_if(_spells.begin(), _spells.end(), [spellId](Spell const& trainerSpell)
        {
            return trainerSpell.SpellId == spellId;
        });

        if (itr != _spells.end())
            return &(*itr);

        return nullptr;
    }

    bool Trainer::CanTeachSpell(Player const* player, Spell const* trainerSpell) const
    {
        SpellState state = GetSpellState(player, trainerSpell);
        if (state != SpellState::Available)
            return false;

        SpellInfo const* trainerSpellInfo = sSpellMgr->AssertSpellInfo(trainerSpell->SpellId);

        for (SpellEffectInfo const& spellEffectInfo : trainerSpellInfo->GetEffects())
        {
            if (!spellEffectInfo.IsEffect(SPELL_EFFECT_LEARN_SPELL))
                continue;

            SpellInfo const* learnedSpellInfo = sSpellMgr->GetSpellInfo(spellEffectInfo.TriggerSpell);
            if (learnedSpellInfo && learnedSpellInfo->IsPrimaryProfessionFirstRank() && !player->GetFreePrimaryProfessionPoints())
                return false;
        }

        return true;
    }

    SpellState Trainer::GetSpellState(Player const* player, Spell const* trainerSpell) const
    {
        SpellState state = GetDefaultSpellState(player, trainerSpell);
        sScriptMgr->OnPlayerGetTrainerSpellState(player, _trainerId, trainerSpell->SpellId, state);
        return state;
    }

    SpellState Trainer::GetDefaultSpellState(Player const* player, Spell const* trainerSpell) const
    {
        // MergedWorlds 27-T1 (D1063, D108): a spell in the learned record is held, even while it is locked or dormant (not in the spell map), so
        // every trainer answers Known for it and never sells it twice
        if (player->HasSpell(trainerSpell->SpellId) || player->HasLearnedClassSpell(trainerSpell->SpellId))
            return SpellState::Known;

        // check race/class requirement.  MergedWorlds 27-T1 (D1062): not for a world-class trainer, whose own class decides
        if (!IsWorldClass() && !player->IsSpellFitByClassAndRace(trainerSpell->SpellId))
            return SpellState::Unavailable;

        // MergedWorlds 27-T1 (D1064, review SHOULD-1): a world-class trainer sells only what its class owns since startup.  A row a `.reload trainer`
        // added has no ownership or level row, so a buy would land dormant or unowned: Unavailable until a restart.  One hash lookup per spell
        if (IsWorldClass() && !IsWorldClassSpellOwned(trainerSpell))
            return SpellState::Unavailable;

        // check skill requirement
        if (trainerSpell->ReqSkillLine && player->GetBaseSkillValue(trainerSpell->ReqSkillLine) < trainerSpell->ReqSkillRank)
            return SpellState::Unavailable;

        // MergedWorlds 27-T1 (review N5): a prerequisite counts only while usable (HasSpell): one held but locked or dormant in the learned record
        // does not.  Ranks are never gated, so the rank checks below are not affected; a row should not name a gated spell as ReqAbility
        for (int32 reqAbility : trainerSpell->ReqAbility)
            if (reqAbility && !player->HasSpell(reqAbility))
                return SpellState::Unavailable;

        // check level requirement.  MergedWorlds stage 5 (chunk 5.2, D56): a class trainer of a class that is not the Primary judges by that
        // class's own real level (a WoW Secondary's record, Player::GetWowClassRealLevel); the Primary's trainer and every other trainer by the
        // character's level, as before.  What a Secondary above the Primary's level may use is stage 6's lock
        // MergedWorlds 27-T1 (D1062): a world-class trainer by the gate level of the slot holding its class
        bool const otherClassTrainer = GetTrainerType() == Type::Class && GetTrainerRequirement() != 0 && !player->IsPrimaryWowClass(uint8(GetTrainerRequirement()));
        uint8 const level = IsWorldClass() ? GetWorldClassLevel(player) :
            (otherClassTrainer ? player->GetWowClassRealLevel(uint8(GetTrainerRequirement())) : player->GetLevel());
        if (level < trainerSpell->ReqLevel)
            return SpellState::Unavailable;

        // check ranks
        bool hasLearnSpellEffect = false;
        bool knowsAllLearnedSpells = true;
        for (SpellEffectInfo const& spellEffectInfo : sSpellMgr->AssertSpellInfo(trainerSpell->SpellId)->GetEffects())
        {
            if (!spellEffectInfo.IsEffect(SPELL_EFFECT_LEARN_SPELL))
                continue;

            hasLearnSpellEffect = true;
            // MergedWorlds 27-T1 (D1063): a taught spell in the learned record is held as well
            if (!player->HasSpell(spellEffectInfo.TriggerSpell) && !player->HasLearnedClassSpell(spellEffectInfo.TriggerSpell))
                knowsAllLearnedSpells = false;

            if (uint32 previousRankSpellId = sSpellMgr->GetPrevSpellInChain(spellEffectInfo.TriggerSpell))
                if (!player->HasSpell(previousRankSpellId))
                    return SpellState::Unavailable;
        }

        if (!hasLearnSpellEffect)
        {
            if (uint32 previousRankSpellId = sSpellMgr->GetPrevSpellInChain(trainerSpell->SpellId))
                if (!player->HasSpell(previousRankSpellId))
                    return SpellState::Unavailable;
        }
        else if (knowsAllLearnedSpells)
            return SpellState::Known;

        // check additional spell requirement
        for (auto const& requirePair : sSpellMgr->GetSpellsRequiredForSpellBounds(trainerSpell->SpellId))
            if (!player->HasSpell(requirePair.second))
                return SpellState::Unavailable;

        return SpellState::Available;
    }

    bool Trainer::IsTrainerValidForPlayer(Player const* player) const
    {
        // MergedWorlds 27-T1 (D1061, D1075): a world-class trainer only for a character with its class seated (the Primary, Secondary or Bonus).
        // Ahead of the Requirement test below: a type-4 row never reaches here with Requirement 0 (ObjectMgr::LoadTrainers drops it)
        if (IsWorldClass())
            return player->HasActiveClass(GetWorldClassWorld(), GetWorldClassId());

        if (!GetTrainerRequirement())
            return true;

        switch (GetTrainerType())
        {
            case Type::Class:
            case Type::Pet:
                // check class for class trainers.  MergedWorlds stage 5 (chunk 5.2, D56): any active WoW class (the class byte alone with one WoW
                // class; Player::IsClass, CLASS_CONTEXT_CLASS_TRAINER)
                return GetTrainerRequirement() < MAX_CLASSES && player->IsClass(Classes(GetTrainerRequirement()), CLASS_CONTEXT_CLASS_TRAINER);
            case Type::Mount:
                // check race for mount trainers
                return player->getRace() == GetTrainerRequirement();
            case Type::Tradeskill:
                // check spell for profession trainers
                return player->HasSpell(GetTrainerRequirement());
            default:
                break;
        }

        return true;
    }

    uint8 Trainer::GetWorldClassLevel(Player const* player) const
    {
        // MergedWorlds 27-T1 (D1062): the level the class plays at, as the spell gate judges it (Player::GetClassSpellGateLevel: peak and talent
        // hold included, W1; the Secondary held by the Primary's, the Bonus at the Primary's).  So a spell shows Available exactly when the gate
        // would unlock it on purchase.  Two slots never hold the same class today (no Bonus equal to the Secondary); the higher wins
        MWClassId const cls(GetWorldClassWorld(), GetWorldClassId());
        MWClassSet const& classSet = player->GetClassSet();
        uint8 level = 0;
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
            if (classSet.slots[slot].IsSet() && classSet.slots[slot].cls == cls)
                level = std::max(level, player->GetClassSpellGateLevel(slot));
        return level;
    }

    void Trainer::SendTeachFailure(Creature const* npc, Player const* player, uint32 spellId, FailReason reason) const
    {
        WorldPackets::NPC::TrainerBuyFailed trainerBuyFailed;
        trainerBuyFailed.TrainerGUID = npc->GetGUID();
        trainerBuyFailed.SpellID = spellId;
        trainerBuyFailed.TrainerFailedReason = AsUnderlyingType(reason);
        player->SendDirectMessage(trainerBuyFailed.Write());
    }

    void Trainer::SendTeachSucceeded(Creature const* npc, Player const* player, uint32 spellId) const
    {
        WorldPackets::NPC::TrainerBuySucceeded trainerBuySucceeded;
        trainerBuySucceeded.TrainerGUID = npc->GetGUID();
        trainerBuySucceeded.SpellID = spellId;
        player->SendDirectMessage(trainerBuySucceeded.Write());
    }

    std::string const& Trainer::GetGreeting(LocaleConstant locale) const
    {
        if (_greeting[locale].empty())
            return _greeting[DEFAULT_LOCALE];

        return _greeting[locale];
    }

    void Trainer::AddGreetingLocale(LocaleConstant locale, std::string greeting)
    {
        _greeting[locale] = std::move(greeting);
    }
}
