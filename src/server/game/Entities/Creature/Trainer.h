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

#ifndef Trainer_h__
#define Trainer_h__

#include "Common.h"
#include <array>
#include <unordered_map>
#include <vector>

class Creature;
class ObjectMgr;
class Player;

namespace Trainer
{
    enum class Type : uint32
    {
        Class = 0,
        Mount = 1,
        Tradeskill = 2,
        Pet = 3,
        // MergedWorlds 27-T1 (D1060): a trainer of a world's class.  Requirement = world << 16 | class id, the layout of MWClassId::Packed()
        // (MWClasses.h): keep the two in step.  Valid only for a character with that class seated (D1061); sent to the client as type 0
        WorldClass = 4
    };

    enum class SpellState : uint8
    {
        Available = 0,
        Unavailable = 1,
        Known = 2
    };

    enum class FailReason : uint32
    {
        Unavailable = 0,
        NotEnoughMoney = 1,
        NotEnoughSkill = 2
    };

    struct AC_GAME_API Spell
    {
        uint32 SpellId = 0;
        uint32 MoneyCost = 0;
        uint32 ReqSkillLine = 0;
        uint32 ReqSkillRank = 0;
        std::array<uint32, 3> ReqAbility = { };
        uint8 ReqLevel = 0;

        [[nodiscard]] bool IsCastable() const;
    };

    class AC_GAME_API Trainer
    {
        public:
            Trainer(uint32 trainerId, Type type, uint32 requirement, std::string greeting, std::vector<Spell> spells);

            [[nodiscard]] Spell const* GetSpell(uint32 spellId) const;
            [[nodiscard]] std::vector<Spell> const& GetSpells() const { return _spells; }
            void SendSpells(Creature* npc, Player* player, LocaleConstant locale) const;
            bool CanTeachSpell(Player const* player, Spell const* trainerSpell) const;
            void TeachSpell(Creature* npc, Player* player, uint32 spellId);

            [[nodiscard]] Type GetTrainerType() const { return _type; }
            [[nodiscard]] uint32 GetTrainerRequirement() const { return _requirement; }
            bool IsTrainerValidForPlayer(Player const* player) const;

            // MergedWorlds 27-T1 (D1060): a world-class trainer's class, unpacked from the Requirement (MWClassId::Packed() layout); the id for logs
            [[nodiscard]] uint32 GetTrainerId() const { return _trainerId; }
            [[nodiscard]] bool IsWorldClass() const { return _type == Type::WorldClass; }
            [[nodiscard]] uint8 GetWorldClassWorld() const { return uint8(_requirement >> 16); }
            [[nodiscard]] uint16 GetWorldClassId() const { return uint16(_requirement & 0xFFFF); }
            // MergedWorlds 27-T1 (D1064): for a world-class trainer, the spells a row teaches (the row's spell, or a LEARN_SPELL wrapper's spells),
            // by the row's spell, worked out once when the trainer is made; the one list MWClassMgr's ownership and the sale check read.  Null for a
            // spell it does not sell or another trainer type
            [[nodiscard]] std::vector<uint32> const* GetWorldClassTaughtSpells(uint32 spellId) const;

            private:
            // MergedWorlds 27-T1 (D1062): the gate level of the seated slot holding this trainer's class (the highest, should two hold it); 0 when none
            // does or the class set is not loaded
            uint8 GetWorldClassLevel(Player const* player) const;
            // MergedWorlds 27-T1 (D1064, review SHOULD-1): every spell the row teaches is owned by the class at startup (or is character-wide).  False
            // for a row a `.reload trainer` added after startup, whose ownership and level rows were never built
            bool IsWorldClassSpellOwned(Spell const* trainerSpell) const;
            SpellState GetSpellState(Player const* player, Spell const* trainerSpell) const;
            SpellState GetDefaultSpellState(Player const* player, Spell const* trainerSpell) const;
            void SendTeachFailure(Creature const* npc, Player const* player, uint32 spellId, FailReason reason) const;
            void SendTeachSucceeded(Creature const* npc, Player const* player, uint32 spellId) const;
            [[nodiscard]] std::string const& GetGreeting(LocaleConstant locale) const;

            friend ObjectMgr;
            void AddGreetingLocale(LocaleConstant locale, std::string greeting);

            uint32 _trainerId;
            Type _type;
            uint32 _requirement;
            std::vector<Spell> _spells;
            std::array<std::string, TOTAL_LOCALES> _greeting;
            std::unordered_map<uint32, std::vector<uint32>> _worldClassTaughtSpells;    // MergedWorlds 27-T1: world-class trainers only
    };
}

#endif // Trainer_h__
