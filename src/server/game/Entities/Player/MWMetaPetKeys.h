/*
 * Author: Nathan Handley (nathanhandley@protonmail.com)
 * Copyright (c) 2026 Nathan Handley + Automation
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

#ifndef MW_META_PET_KEYS_H
#define MW_META_PET_KEYS_H

// MergedWorlds Meta Progression (MW-DEV T1314): the pet keystones 65 Focused Commander, 72 Puppetmaster and 76 Exchange Suffering, for every world: the
// three all sit in functions every engine goes through (Unit::DealDamage, the charm, the pet handlers).  Held: the numbers are loaded (mod-everquest fills
// MWMetaMechanics) and Player::GetMetaBonus(stat) > 0.
// "Your pets" (65, 76): the rule of Unstable Companion (research 36 D1718, D1735): a pet or guardian the player owns, or a module's creature a world handler
// calls the player's (Player::IsModulePet); never a totem, a vehicle or a charmed creature.
// Threads: the map thread of the units in the call.  No database

#include "Define.h"
#include "ObjectGuid.h"
#include "SharedDefines.h"
#include <string>
#include <vector>

class Creature;
class Player;
class SpellInfo;
class Unit;
enum CharmType : uint8;
enum DamageEffectType : uint8;

namespace MWMetaPetKeys
{
    // One MetaMech row, its prefix left off (PuppetmasterBerserkSpellId); the others are ignored.  mod-everquest, on the world thread while the maps are
    // idle (startup, .reload config).  Kept here and not read from MWMetaMechanics: every creature's damage asks for the berserk
    AC_GAME_API void LoadRow(std::string const& name, int32 value);

    // The owner of one of "your pets", else nullptr
    AC_GAME_API Player* GetPetOwner(Unit const* unit);

    // 65 and 72: the factor on what a creature deals: a pet of a holder of 65 at full health 1.2, a creature charmed by a holder of 72 0.75, one gone
    // berserk 1.5; else 1.  Once per amount, beside Meta stat 17's sites (the core's two, mod-rowow's MetaPetDamage, mod-cityofheroes's controller factor)
    AC_GAME_API float GetDamageFactor(Unit const* dealer);

    // 65: whether the player's pets ignore a new command now
    AC_GAME_API bool IgnoresCommands(Player const* player);
    // The pet handlers and the modules' own order windows: true when the command on one of the player's pets is refused, and the player was told (an
    // ability: its failed cast; castCount is the packet's, -1 for CMSG_PET_ACTION).  Dismissing and switching autocast are no commands here
    AC_GAME_API bool RefuseCommand(Player* player, Unit const* pet, uint8 flag, uint32 actionOrSpell, int16 castCount = -1);
    // The same for a module's window, which has no pet or packet at hand: only the test and the words
    AC_GAME_API bool RefuseWindowCommand(Player* player);

    // 76, in Unit::DealDamage right before the OnDamage hook: deals the damage to the other one and returns what is left for the victim (0), or returns
    // damage as it came.  Left alone: damage to oneself, falls and other SELF_DAMAGE, and NODAMAGE (health costs, shared damage)
    uint32 RedirectDamage(Unit* attacker, Unit* victim, uint32 damage, DamageEffectType damageType, SpellSchoolMask schoolMask, SpellInfo const* spellInfo,
        bool durabilityLoss);
    // While the redirected damage is dealt: no other keystone answers it
    AC_GAME_API bool IsRedirecting();
    // Opened and closed around a keystone's own damage or price (mod-everquest's EverQuestMetaKeysScope; a module with its own engine calls it itself): while
    // open on this thread nothing is redirected
    AC_GAME_API void HoldRedirect(bool open);

    // 72.  UNIT_FIELD_CHARM names the first charmed creature (its bar is on screen); the second is in the player's m_Controlled only.  When the first goes, the
    // second takes its place.  Only real charms of creatures (SPELL_AURA_MOD_CHARM), never a possessed unit or a vehicle
    AC_GAME_API Unit* GetSecondCharm(Player const* player);
    // The caster may charm one more beside the one it has
    bool MayCharmSecond(Unit const* caster);
    // Spell::prepare of a "dismiss the pet first" spell: true when a charm spell's room was made here (nothing to release while one is free; the target
    // itself or the older one else); false: stock's release
    bool MakeRoomForCharm(Unit* caster, SpellInfo const* spellInfo, Unit* target);
    // Unit::SetCharmedBy: true when the charm the player has stays; ends the target's berserk either way
    bool KeepsCharm(Player* charmer, Unit* target, CharmType type);
    // Player::StopCastingCharm: the second one first, so ending the first leaves none
    void EndSecondCharm(Player* player);
    // The pet bar's Dismiss: the named charm only
    void ReleaseCharm(Player* player, Unit* charm);
    // Unit::RemoveCharmedBy, before the released creature turns on its charmer: a "passive" one (its pet bar stance) would go home instead of berserk
    void HandleCharmRelease(Player* charmer, Unit* released, CharmType type);
    // Unit::RemoveCharmedBy, after the charm is off: the released creature goes berserk; true when another charm is still there (and has the bar)
    bool HandleCharmEnd(Player* charmer, Unit* released, CharmType type);
    // A pet bar command on a charm: whether member takes it (stock: same entry).  Orders and stances go to both charms, Dismiss to the named one only
    bool TakesCommand(Player* player, Unit const* named, Unit const* member, uint8 flag, uint32 action, bool stock);
    // The guids 0x568 lists as kind 2: both charms while there are two
    void GetListedCharms(Player const* player, std::vector<Unit*>& charms);

    // The berserk's immunities (taunts, snares, roots), from mod-everquest's aura script on the helper spell
    AC_GAME_API void SetBerserk(Unit* unit, bool apply);
    // Is it berserk after a charm, and which player it may attack then (null: not berserk, or that player is dead or not on its map).  For an engine with its own
    // choice of target and its own slows (mod-rowow's)
    AC_GAME_API bool IsBerserk(Unit const* unit);
    AC_GAME_API Player* GetBerserkTarget(Creature const* creature);

    // mod-everquest's keystone tick: the berserk ones keep to their caster; a second charm goes when the keystone does
    AC_GAME_API void Update(Player* player, uint32 diff);
    AC_GAME_API void BuildStateLines(Player* player, std::vector<std::string>& lines);
}

#endif
