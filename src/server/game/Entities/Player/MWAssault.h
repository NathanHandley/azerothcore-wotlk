/*
 * MergedWorlds T1310 C (Nathan 2026-12-22): the Assault abilities.  "<class> Assault" makes the apparition attack the target for 3 seconds, by the
 * equipment of that class alone: no buff, talent, aura, set bonus or proc of the player's.
 *
 * The class's own set is read as the class wears it, whichever class's items are in effect now: the player's own numbers (weapon damage, attack power,
 * ratings) are never asked, because they hold the buffs and the other classes' items.
 *
 * The world table mw_assault_spell (the converter's) names the spells; no code names an id.  Without the table there are no Assaults.
 * Everything but Load runs on the player's own map thread
 */

#ifndef MW_ASSAULT_H
#define MW_ASSAULT_H

#include "Define.h"
#include "ItemTemplate.h"
#include "MWClasses.h"
#include "ObjectGuid.h"
#include "Position.h"
#include "Unit.h"
#include <array>

enum WeaponAttackType : uint8;
class Player;
class SpellInfo;

namespace MWAssault
{
    // The apparition attacks this long after the cast: a hit due at its end no longer comes, but the cat's does (Nathan 2026-12-22: its fourth, at 3.0 s)
    constexpr uint32 DURATION_MS = 3000;

    constexpr bool IsHitInTime(ShapeshiftForm form, uint64 afterMs)
    {
        return afterMs < DURATION_MS || (form == FORM_CAT && afterMs == DURATION_MS);
    }

    // How long the apparition is kept: the cat's a little longer, so it is still there for the hit at the end
    constexpr uint32 GetHoldMs(ShapeshiftForm form)
    {
        return DURATION_MS + (form == FORM_CAT ? 250 : 0);
    }

    // The weapons a ranged Assault can use, for the refusal's text
    constexpr uint32 RANGED_WEAPON_MASK = (1 << ITEM_SUBCLASS_WEAPON_BOW) | (1 << ITEM_SUBCLASS_WEAPON_GUN) | (1 << ITEM_SUBCLASS_WEAPON_CROSSBOW) |
        (1 << ITEM_SUBCLASS_WEAPON_THROWN);

    struct Row
    {
        uint32 spell = 0;
        MWClassId cls;
        bool ranged = false;
        uint8 level = 1;                        // the class's real level that has it
    };

    void Load();
    // null: not an Assault
    Row const* Find(uint32 spellId);
    // The slot the row's class is seated in; 0xFF when it is not
    uint8 GetClassSlot(Player const* player, Row const& row);
    // The Druid's form for one use: bear, dire bear from 40, and from 20 a cat every other time by chance.  FORM_NONE for every other class
    ShapeshiftForm PickForm(Player const* player, Row const& row);
    // The Assaults a class gets at a level above 1, which its world's own lists can't do (the Druid's at 10): given and taken by the class's REAL level,
    // so being mentored down takes nothing away.  Those from level 1 are the worlds' own (skill lines, EverQuest's auto-learned abilities)
    void SyncSpells(Player* player, bool sendPackets);
    // What a cast needs beyond the spell's own row: the class seated, no game form, and a ranged weapon in the set of a ranged one
    SpellCastResult CheckCast(Player const* player, Row const& row);
    // The cast went through: the apparition comes and the hits start
    void Start(Player* player, Row const& row, SpellInfo const* spellInfo, Unit* target);

    // A module's flat extra damage of a weapon against this target, for each hit (mod-everquest's bane damage): the weapon's own, so it counts for an
    // Assault.  Filled in at load, null without one; asked on the player's map thread
    typedef uint32 (*WeaponBonusDamageFunction)(uint32 weaponEntry, Unit const* target);

    AC_GAME_API extern WeaponBonusDamageFunction WeaponBonusDamage;

    // One hand's weapon, or the ranged one
    struct Weapon
    {
        bool present = false;                   // false: fists for the main hand, no attack for the others
        uint32 entry = 0;
        uint8 inventoryType = 0;
        uint8 subClass = 0;
        float minDamage = 0.0f;                 // the weapon's own first damage line
        float maxDamage = 0.0f;
        float flatDamage = 0.0f;                // enchants and "Equip:" effects that add to the weapon's damage
        uint32 speedMs = BASE_ATTACK_TIME;      // without haste
    };

    // What a class's own set gives it at its own level.  Chances are in percent
    struct SetNumbers
    {
        uint8 classSlot = 0xFF;
        uint8 wowClass = 0;                     // the class whose stock formulas it uses (its own, or the one that stands in for it)
        uint8 level = 0;                        // the class's level in effect (the lower one while mentored)
        ShapeshiftForm form = FORM_NONE;        // the Druid's: cat, bear or dire bear
        float strength = 0.0f;
        float agility = 0.0f;
        float attackPower = 0.0f;
        float rangedAttackPower = 0.0f;
        float meleeHit = 0.0f;
        float rangedHit = 0.0f;
        float meleeCrit = 0.0f;
        float rangedCrit = 0.0f;
        float meleeHaste = 1.0f;                // the factor on the speed: 1.1 = 10% faster
        float rangedHaste = 1.0f;
        float expertise = 0.0f;                 // off the target's dodge and parry
        float armorPenetration = 0.0f;
        float ammoDps = 0.0f;
        std::array<Weapon, MAX_ATTACK> weapons;

        // The smallest and largest damage of one hit before armor and the melee table.  0 and 0: this hand has no attack
        void GetDamageRange(WeaponAttackType attType, float& minDamage, float& maxDamage) const;
        // The time between two hits of this hand, with the set's haste
        [[nodiscard]] uint32 GetSwingMs(WeaponAttackType attType) const;
        [[nodiscard]] bool IsFeral() const { return form != FORM_NONE; }
        // The weapon's speed the damage formula uses, in seconds
        [[nodiscard]] float GetBaseSpeed(WeaponAttackType attType) const;
    };

    // Adds up the set of the class seated in classSlot.  False when no class is seated there
    bool ReadSet(Player const* player, uint8 classSlot, ShapeshiftForm form, SetNumbers& numbers);
}

#endif
