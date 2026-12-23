/*
 * MergedWorlds T1310 C: the Assault abilities (MWAssault.h)
 */

#include "MWAssault.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWAbilityLink.h"
#include "MWLevelGap.h"
#include "MWMeta.h"
#include "MWMetaMelee.h"
#include "MWStunAvoidance.h"
#include "MWWorlds.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RaceMgr.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "World.h"
#include <algorithm>
#include <cmath>
#include <list>
#include <unordered_map>

namespace
{
    // The stock levels up to which a form's damage grows (Player::CalculateMinMaxDamage)
    constexpr uint8 FERAL_MAX_DAMAGE_LEVEL = 60;
    constexpr uint32 BEAR_SPEED_MS = 2500;
    constexpr uint32 CAT_SPEED_MS = 1000;

    // The plain sums of the set's items, before any formula
    struct Sums
    {
        std::array<float, MAX_STATS> stats = { };
        std::array<float, MAX_COMBAT_RATING> ratings = { };
        float attackPower = 0.0f;
        float rangedAttackPower = 0.0f;
        float feralAttackPower = 0.0f;
        float hit = 0.0f;
        float crit = 0.0f;
        float expertise = 0.0f;                 // points, 4 to a percent
        float armorPenetration = 0.0f;
        float meleeHaste = 0.0f;                // the strongest "Equip:" haste: haste effects of this kind don't add up
        float rangedHaste = 0.0f;
        float rangedAmmoHaste = 0.0f;           // a quiver's
        float physicalDamage = 0.0f;            // flat, on each hit
    };

    // A set's item in one place; a broken one gives nothing
    Item const* GetSetItem(Player const* player, uint8 classSlot, uint8 group)
    {
        Item const* item = player->GetClassSetItem(classSlot, group);
        return item && !item->GivesNothing() ? item : nullptr;
    }

    void AddRating(Sums& sums, std::initializer_list<CombatRating> ratings, float value)
    {
        for (CombatRating rating : ratings)
            sums.ratings[rating] += value;
    }

    // As Player::_ApplyItemBonuses and the stat part of Player::ApplyEnchantment, for what a weapon hit needs
    void AddStat(Sums& sums, uint32 statType, float value)
    {
        switch (statType)
        {
            case ITEM_MOD_AGILITY:                  sums.stats[STAT_AGILITY] += value; break;
            case ITEM_MOD_STRENGTH:                 sums.stats[STAT_STRENGTH] += value; break;
            case ITEM_MOD_HIT_MELEE_RATING:         AddRating(sums, { CR_HIT_MELEE }, value); break;
            case ITEM_MOD_HIT_RANGED_RATING:        AddRating(sums, { CR_HIT_RANGED }, value); break;
            case ITEM_MOD_HIT_RATING:               AddRating(sums, { CR_HIT_MELEE, CR_HIT_RANGED }, value); break;
            case ITEM_MOD_CRIT_MELEE_RATING:        AddRating(sums, { CR_CRIT_MELEE }, value); break;
            case ITEM_MOD_CRIT_RANGED_RATING:       AddRating(sums, { CR_CRIT_RANGED }, value); break;
            case ITEM_MOD_CRIT_RATING:              AddRating(sums, { CR_CRIT_MELEE, CR_CRIT_RANGED }, value); break;
            case ITEM_MOD_HASTE_MELEE_RATING:       AddRating(sums, { CR_HASTE_MELEE }, value); break;
            case ITEM_MOD_HASTE_RANGED_RATING:      AddRating(sums, { CR_HASTE_RANGED }, value); break;
            case ITEM_MOD_HASTE_RATING:             AddRating(sums, { CR_HASTE_MELEE, CR_HASTE_RANGED }, value); break;
            case ITEM_MOD_EXPERTISE_RATING:         AddRating(sums, { CR_EXPERTISE }, value); break;
            case ITEM_MOD_ARMOR_PENETRATION_RATING: AddRating(sums, { CR_ARMOR_PENETRATION }, value); break;
            case ITEM_MOD_ATTACK_POWER:
                sums.attackPower += value;
                sums.rangedAttackPower += value;
                break;
            case ITEM_MOD_RANGED_ATTACK_POWER:      sums.rangedAttackPower += value; break;
            default:
                break;
        }
    }

    // An "Equip:" effect of an item or an enchant: its lasting effects on the wearer, as the aura would give them.  Procs, effects on others and effects
    // for one kind of target or spell are left out.  amount: the value a random suffix gives instead of the spell's own (0: the spell's own)
    void AddEquipSpell(Sums& sums, Player const* player, uint8 classSlot, uint32 spellId, ShapeshiftForm form, int32 amount)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo || spellInfo->CheckShapeshift(form) != SPELL_CAST_OK)
            return;
        // "while a dagger is worn": the set's own weapons decide
        if (spellInfo->EquippedItemClass >= 0)
        {
            bool fits = false;
            for (uint8 group : { EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED })
                if (Item const* item = GetSetItem(player, classSlot, group))
                    fits = fits || item->IsFitToSpellRequirements(spellInfo);
            if (!fits)
                return;
        }

        for (SpellEffectInfo const& effect : spellInfo->GetEffects())
        {
            if (effect.Effect != SPELL_EFFECT_APPLY_AURA)
                continue;
            float const value = float(amount ? amount : effect.CalcValue());
            switch (effect.ApplyAuraName)
            {
                case SPELL_AURA_MOD_STAT:
                    for (uint8 stat = STAT_STRENGTH; stat < MAX_STATS; ++stat)
                        if (effect.MiscValue < 0 || effect.MiscValue == int32(stat))
                            sums.stats[stat] += value;
                    break;
                case SPELL_AURA_MOD_RATING:
                    for (uint8 rating = 0; rating < MAX_COMBAT_RATING; ++rating)
                        if (effect.MiscValue & (1 << rating))
                            sums.ratings[rating] += value;
                    break;
                case SPELL_AURA_MOD_ATTACK_POWER:           sums.attackPower += value; break;
                case SPELL_AURA_MOD_RANGED_ATTACK_POWER:    sums.rangedAttackPower += value; break;
                case SPELL_AURA_MOD_HIT_CHANCE:             sums.hit += value; break;
                case SPELL_AURA_MOD_WEAPON_CRIT_PERCENT:
                case SPELL_AURA_MOD_CRIT_PCT:               sums.crit += value; break;
                case SPELL_AURA_MOD_EXPERTISE:              sums.expertise += value; break;
                case SPELL_AURA_MOD_ARMOR_PENETRATION_PCT:  sums.armorPenetration += value; break;
                case SPELL_AURA_MOD_MELEE_HASTE:            sums.meleeHaste = std::max(sums.meleeHaste, value); break;
                case SPELL_AURA_MOD_RANGED_HASTE:           sums.rangedHaste = std::max(sums.rangedHaste, value); break;
                case SPELL_AURA_MOD_MELEE_RANGED_HASTE:
                    sums.meleeHaste = std::max(sums.meleeHaste, value);
                    sums.rangedHaste = std::max(sums.rangedHaste, value);
                    break;
                case SPELL_AURA_MOD_RANGED_AMMO_HASTE:      sums.rangedAmmoHaste = std::max(sums.rangedAmmoHaste, value); break;
                case SPELL_AURA_MOD_DAMAGE_DONE:
                    if (effect.MiscValue & SPELL_SCHOOL_MASK_NORMAL)
                        sums.physicalDamage += value;
                    break;
                default:
                    break;
            }
        }
    }

    // The value of a random suffix's enchant, whose own row holds none (Player::ApplyEnchantment)
    uint32 GetSuffixAmount(Item const* item, uint32 enchantId)
    {
        ItemRandomSuffixEntry const* suffix = sItemRandomSuffixStore.LookupEntry(std::abs(item->GetItemRandomPropertyId()));
        if (!suffix)
            return 0;
        for (uint8 i = 0; i < MAX_ITEM_ENCHANTMENT_EFFECTS; ++i)
            if (suffix->Enchantment[i] == enchantId)
                return uint32((suffix->AllocationPct[i] * item->GetItemSuffixFactor()) / 10000);
        return 0;
    }

    // The set's gems by color, and a meta gem's condition on them (Player::EnchantmentFitsRequirements, which counts the worn items)
    std::array<uint8, 4> CountGems(Player const* player, uint8 classSlot)
    {
        std::array<uint8, 4> gems = { };
        for (uint8 group = 0; group < MW_EQUIP_GROUP_COUNT; ++group)
        {
            Item const* item = group != MW_EQUIP_GROUP_AMMO ? GetSetItem(player, classSlot, group) : nullptr;
            if (!item || !item->HasSocket())
                continue;
            for (uint8 slot = SOCK_ENCHANTMENT_SLOT; slot <= PRISMATIC_ENCHANTMENT_SLOT; ++slot)
            {
                if (slot == BONUS_ENCHANTMENT_SLOT)
                    continue;
                SpellItemEnchantmentEntry const* enchant = sSpellItemEnchantmentStore.LookupEntry(item->GetEnchantmentId(EnchantmentSlot(slot)));
                ItemTemplate const* gem = enchant && enchant->GemID ? sObjectMgr->GetItemTemplate(enchant->GemID) : nullptr;
                GemPropertiesEntry const* properties = gem ? sGemPropertiesStore.LookupEntry(gem->GemProperties) : nullptr;
                if (!properties)
                    continue;
                for (uint8 color = 0; color < gems.size(); ++color)
                    if (properties->color & (1 << color))
                        ++gems[color];
            }
        }
        return gems;
    }

    bool FitsGems(std::array<uint8, 4> const& gems, uint32 conditionId)
    {
        SpellItemEnchantmentConditionEntry const* condition = conditionId ? sSpellItemEnchantmentConditionStore.LookupEntry(conditionId) : nullptr;
        if (!condition)
            return true;
        for (uint8 i = 0; i < 5; ++i)
        {
            if (!condition->Color[i])
                continue;
            uint32 const count = gems[condition->Color[i] - 1];
            uint32 const compared = condition->CompareColor[i] ? gems[condition->CompareColor[i] - 1] : condition->Value[i];
            if ((condition->Comparator[i] == 2 && count >= compared) || (condition->Comparator[i] == 3 && count <= compared) ||
                (condition->Comparator[i] == 5 && count < compared))
                return false;
        }
        return true;
    }

    // An item's enchants, gems and random suffix (Player::ApplyEnchantment).  A temporary one (a sharpening stone, a poison, a shaman's weapon spell) is a
    // buff and is left out.  weapon: the hand the item is in, which alone takes a weapon damage enchant
    void AddEnchants(Sums& sums, Player const* player, uint8 classSlot, uint8 level, ShapeshiftForm form, Item const* item, MWAssault::Weapon* weapon,
        std::array<uint8, 4> const& gems)
    {
        for (uint8 slot = 0; slot < MAX_ENCHANTMENT_SLOT; ++slot)
        {
            uint32 const enchantId = slot != TEMP_ENCHANTMENT_SLOT ? item->GetEnchantmentId(EnchantmentSlot(slot)) : 0;
            SpellItemEnchantmentEntry const* enchant = enchantId ? sSpellItemEnchantmentStore.LookupEntry(enchantId) : nullptr;
            if (!enchant || enchant->requiredLevel > level || !FitsGems(gems, enchant->EnchantmentCondition) ||
                (enchant->requiredSkill > 0 && enchant->requiredSkillValue > player->GetSkillValue(enchant->requiredSkill)))
                continue;
            // A gem in a socket without a color needs the enchant that made the socket
            if (slot >= SOCK_ENCHANTMENT_SLOT && slot <= SOCK_ENCHANTMENT_SLOT_3 && !item->GetTemplate()->Socket[slot - SOCK_ENCHANTMENT_SLOT].Color)
            {
                SpellItemEnchantmentEntry const* prismatic = sSpellItemEnchantmentStore.LookupEntry(item->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT));
                if (!prismatic || (prismatic->requiredSkill > 0 && prismatic->requiredSkillValue > player->GetSkillValue(prismatic->requiredSkill)))
                    continue;
            }

            for (uint8 i = 0; i < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++i)
            {
                switch (enchant->type[i])
                {
                    case ITEM_ENCHANTMENT_TYPE_DAMAGE:
                        if (weapon)
                            weapon->flatDamage += float(enchant->amount[i]);
                        break;
                    case ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL:
                        if (enchant->spellid[i])
                            AddEquipSpell(sums, player, classSlot, enchant->spellid[i], form,
                                item->GetItemRandomPropertyId() ? int32(GetSuffixAmount(item, enchantId)) : 0);
                        break;
                    case ITEM_ENCHANTMENT_TYPE_STAT:
                        AddStat(sums, enchant->spellid[i], float(enchant->amount[i] ? enchant->amount[i] : GetSuffixAmount(item, enchantId)));
                        break;
                    default:
                        break;
                }
            }
        }
    }

    // One item's own stats, and its damage when it is a weapon in a hand or in the ranged place (Player::_ApplyItemBonuses, _ApplyWeaponDamage).  Only
    // the first damage line counts: a second one is another school's, and no hit of an Assault is more than one line
    void AddItem(Sums& sums, uint8 level, ItemTemplate const* proto, MWAssault::Weapon* weapon)
    {
        ScalingStatDistributionEntry const* distribution = proto->ScalingStatDistribution ?
            sScalingStatDistributionStore.LookupEntry(proto->ScalingStatDistribution) : nullptr;
        uint32 const scalingLevel = distribution ? std::min<uint32>(level, distribution->MaxLevel) : level;
        ScalingStatValuesEntry const* values = proto->ScalingStatValue ? sScalingStatValuesStore.LookupEntry(scalingLevel) : nullptr;
        if (values && distribution)
        {
            for (uint8 i = 0; i < MAX_ITEM_PROTO_STATS; ++i)
                if (distribution->StatMod[i] >= 0)
                    AddStat(sums, distribution->StatMod[i], float(int32(values->getssdMultiplier(proto->ScalingStatValue) * distribution->Modifier[i]) / 10000));
        }
        else if (!values)
        {
            for (uint8 i = 0; i < std::min<uint32>(proto->StatsCount, MAX_ITEM_PROTO_STATS); ++i)
                AddStat(sums, proto->ItemStat[i].ItemStatType, float(proto->ItemStat[i].ItemStatValue));
        }

        int32 const scalingDps = values ? values->getDPSMod(proto->ScalingStatValue) : 0;
        sums.feralAttackPower += float((values ? values->getFeralBonus(proto->ScalingStatValue) : 0) + proto->getFeralBonus(scalingDps));

        if (!weapon || proto->Class != ITEM_CLASS_WEAPON || !proto->Delay)
            return;
        weapon->present = true;
        weapon->entry = proto->ItemId;
        weapon->inventoryType = uint8(proto->InventoryType);
        weapon->subClass = uint8(proto->SubClass);
        weapon->speedMs = proto->Delay;
        weapon->minDamage = proto->Damage[0].DamageMin;
        weapon->maxDamage = proto->Damage[0].DamageMax;
        if (scalingDps)
        {
            float const average = float(scalingDps) * proto->Delay / 1000.0f;
            float const spread = values->IsTwoHand(proto->ScalingStatValue) ? 0.2f : 0.3f;
            weapon->minDamage = (1.0f - spread) * average;
            weapon->maxDamage = (1.0f + spread) * average;
        }
    }

    // The level's strength and agility.  A class the player's race has no rows for takes another race's
    PlayerLevelInfo GetLevelStats(Player const* player, uint8 wowClass, uint8 level)
    {
        uint32 race = player->getRace(true);
        if (!sObjectMgr->GetPlayerInfo(race, wowClass))
            for (uint32 other = 1; other < sRaceMgr->GetMaxRaces(); ++other)
                if (sObjectMgr->GetPlayerInfo(other, wowClass))
                {
                    race = other;
                    break;
                }
        PlayerLevelInfo info;
        sObjectMgr->GetPlayerLevelInfo(race, wowClass, level, &info);
        return info;
    }

    // Player::GetRatingMultiplier, by the class and level of the set
    float GetRatingPercent(Sums const& sums, CombatRating rating, uint8 wowClass, uint8 level)
    {
        GtCombatRatingsEntry const* perLevel = sGtCombatRatingsStore.LookupEntry(rating * GT_MAX_LEVEL + level - 1);
        GtOCTClassCombatRatingScalarEntry const* perClass = sGtOCTClassCombatRatingScalarStore.LookupEntry((wowClass - 1) * GT_MAX_RATING + rating + 1);
        return perLevel && perClass ? sums.ratings[rating] * perClass->ratio / perLevel->ratio : sums.ratings[rating];
    }

    // Player::GetMeleeCritFromAgility, likewise
    float GetCritFromAgility(float agility, uint8 wowClass, uint8 level)
    {
        GtChanceToMeleeCritBaseEntry const* base = sGtChanceToMeleeCritBaseStore.LookupEntry(wowClass - 1);
        GtChanceToMeleeCritEntry const* ratio = sGtChanceToMeleeCritStore.LookupEntry((wowClass - 1) * GT_MAX_LEVEL + level - 1);
        return base && ratio ? (base->base + agility * ratio->ratio) * 100.0f : 0.0f;
    }

    // Player::UpdateAttackPowerAndDamage, without its talents
    float GetClassAttackPower(MWAssault::SetNumbers const& numbers, float feralAttackPower, bool ranged)
    {
        float const level = float(numbers.level);
        if (ranged)
        {
            switch (numbers.wowClass)
            {
                case CLASS_HUNTER:  return level * 2.0f + numbers.agility - 10.0f;
                case CLASS_ROGUE:
                case CLASS_WARRIOR: return level + numbers.agility - 10.0f;
                default:            return numbers.agility - 10.0f;
            }
        }
        switch (numbers.wowClass)
        {
            case CLASS_WARRIOR:
            case CLASS_PALADIN:
            case CLASS_DEATH_KNIGHT:
                return level * 3.0f + numbers.strength * 2.0f - 20.0f;
            case CLASS_HUNTER:
            case CLASS_SHAMAN:
            case CLASS_ROGUE:
                return level * 2.0f + numbers.strength + numbers.agility - 20.0f;
            case CLASS_DRUID:
                return numbers.strength * 2.0f - 20.0f + (numbers.form == FORM_CAT ? numbers.agility : 0.0f) + (numbers.IsFeral() ? feralAttackPower : 0.0f);
            default:
                return numbers.strength - 10.0f;
        }
    }

    // The damage per second of the ammunition the character has chosen, when the set's weapon shoots it (Player::_ApplyAmmoBonuses).  Neither world of the
    // Assaults has ammunition of a class's own
    float GetAmmoDps(Player const* player, MWAssault::Weapon const& weapon)
    {
        uint32 const entry = player->GetUInt32Value(PLAYER_AMMO_ID);
        ItemTemplate const* ammo = entry && weapon.present ? sObjectMgr->GetItemTemplate(entry) : nullptr;
        if (!ammo || ammo->Class != ITEM_CLASS_PROJECTILE || !player->HasItemCount(entry))
            return 0.0f;
        bool const arrow = weapon.subClass == ITEM_SUBCLASS_WEAPON_BOW || weapon.subClass == ITEM_SUBCLASS_WEAPON_CROSSBOW;
        bool const bullet = weapon.subClass == ITEM_SUBCLASS_WEAPON_GUN;
        if (!(arrow && ammo->SubClass == ITEM_SUBCLASS_ARROW) && !(bullet && ammo->SubClass == ITEM_SUBCLASS_BULLET))
            return 0.0f;
        return (ammo->Damage[0].DamageMin + ammo->Damage[0].DamageMax) / 2.0f;
    }
}

bool MWAssault::ReadSet(Player const* player, uint8 classSlot, ShapeshiftForm form, SetNumbers& numbers)
{
    numbers = SetNumbers();
    if (classSlot >= MAX_MW_CLASS_SLOTS || !player->GetClassSet().slots[classSlot].IsSet())
        return false;
    MWClassId const cls = player->GetClassSet().slots[classSlot].cls;
    MWClassInfo const* classInfo = sMWClassMgr->GetClassInfo(cls);
    numbers.classSlot = classSlot;
    numbers.wowClass = cls.world == MW_WORLD_AZEROTH ? uint8(cls.id) : classInfo ? classInfo->StatWowClass : 0;
    if (!numbers.wowClass || numbers.wowClass >= MAX_CLASSES)
        return false;
    numbers.level = std::max<uint8>(player->GetClassEffectiveLevel(classSlot), 1);
    numbers.form = form;

    Sums sums;
    PlayerLevelInfo const base = GetLevelStats(player, numbers.wowClass, numbers.level);
    sums.stats[STAT_STRENGTH] = float(base.stats[STAT_STRENGTH]);
    sums.stats[STAT_AGILITY] = float(base.stats[STAT_AGILITY]);

    std::array<uint8, 4> const gems = CountGems(player, classSlot);
    for (uint8 group = 0; group < MW_EQUIP_GROUP_COUNT; ++group)
    {
        Item const* item = group != MW_EQUIP_GROUP_AMMO ? GetSetItem(player, classSlot, group) : nullptr;
        if (!item)
            continue;
        WeaponAttackType const attType = group < EQUIPMENT_SLOT_END ? Player::GetAttackBySlot(group) : MAX_ATTACK;
        Weapon* weapon = attType != MAX_ATTACK ? &numbers.weapons[attType] : nullptr;
        AddItem(sums, numbers.level, item->GetTemplate(), weapon);
        for (_Spell const& spell : item->GetTemplate()->Spells)
            if (spell.SpellId && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_EQUIP)
                AddEquipSpell(sums, player, classSlot, spell.SpellId, form, 0);
        AddEnchants(sums, player, classSlot, numbers.level, form, item, weapon, gems);
    }

    uint8 const tableLevel = std::min<uint8>(numbers.level, GT_MAX_LEVEL);
    auto percent = [&](CombatRating rating) { return GetRatingPercent(sums, rating, numbers.wowClass, tableLevel); };
    numbers.strength = sums.stats[STAT_STRENGTH];
    numbers.agility = sums.stats[STAT_AGILITY];
    numbers.attackPower = std::max(GetClassAttackPower(numbers, sums.feralAttackPower, false) + sums.attackPower, 0.0f);
    numbers.rangedAttackPower = std::max(GetClassAttackPower(numbers, 0.0f, true) + sums.rangedAttackPower, 0.0f);
    float const agilityCrit = GetCritFromAgility(numbers.agility, numbers.wowClass, tableLevel);
    numbers.meleeCrit = agilityCrit + sums.crit + percent(CR_CRIT_MELEE);
    numbers.rangedCrit = agilityCrit + sums.crit + percent(CR_CRIT_RANGED);
    numbers.meleeHit = sums.hit + percent(CR_HIT_MELEE);
    numbers.rangedHit = sums.hit + percent(CR_HIT_RANGED);
    numbers.expertise = (sums.expertise + std::floor(percent(CR_EXPERTISE))) / 4.0f;
    numbers.armorPenetration = std::min(sums.armorPenetration + percent(CR_ARMOR_PENETRATION), 100.0f);
    numbers.meleeHaste = (1.0f + percent(CR_HASTE_MELEE) / 100.0f) * (1.0f + sums.meleeHaste / 100.0f);
    numbers.rangedHaste = (1.0f + percent(CR_HASTE_RANGED) / 100.0f) * (1.0f + sums.rangedHaste / 100.0f) * (1.0f + sums.rangedAmmoHaste / 100.0f);
    numbers.ammoDps = GetAmmoDps(player, numbers.weapons[RANGED_ATTACK]);
    for (Weapon& weapon : numbers.weapons)
        weapon.flatDamage += sums.physicalDamage;
    return true;
}

float MWAssault::SetNumbers::GetBaseSpeed(WeaponAttackType attType) const
{
    if (IsFeral())
        return (form == FORM_CAT ? CAT_SPEED_MS : BEAR_SPEED_MS) / 1000.0f;
    return weapons[attType].speedMs / 1000.0f;
}

uint32 MWAssault::SetNumbers::GetSwingMs(WeaponAttackType attType) const
{
    float const haste = std::max(attType == RANGED_ATTACK ? rangedHaste : meleeHaste, 0.1f);
    return std::max<uint32>(uint32(GetBaseSpeed(attType) * 1000.0f / haste), 100);
}

// As Player::CalculateMinMaxDamage, from the set alone
void MWAssault::SetNumbers::GetDamageRange(WeaponAttackType attType, float& minDamage, float& maxDamage) const
{
    Weapon const& weapon = weapons[attType];
    minDamage = maxDamage = 0.0f;
    if (attType != BASE_ATTACK && (IsFeral() || !weapon.present))
        return;

    float const speed = GetBaseSpeed(attType);
    if (IsFeral())
    {
        float const damageLevel = float(std::min(level, FERAL_MAX_DAMAGE_LEVEL));
        minDamage = damageLevel * 0.85f * speed;
        maxDamage = damageLevel * 1.25f * speed;
    }
    else if (!weapon.present)
    {
        minDamage = BASE_MINDAMAGE;
        maxDamage = BASE_MAXDAMAGE;
    }
    else
    {
        minDamage = weapon.minDamage;
        maxDamage = weapon.maxDamage;
    }

    float const added = (attType == RANGED_ATTACK ? rangedAttackPower : attackPower) / 14.0f * speed + (attType == RANGED_ATTACK ? ammoDps * speed : 0.0f) +
        weapon.flatDamage;
    minDamage += added;
    maxDamage += added;
    if (attType == OFF_ATTACK)
    {
        minDamage *= 0.5f;
        maxDamage *= 0.5f;
    }
    minDamage = std::max(minDamage, 0.0f);
    maxDamage = std::max(maxDamage, minDamage);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// The spells
// ---------------------------------------------------------------------------------------------------------------------------------------------------

namespace
{
    constexpr char const* LOG_NAME = "server.mwclass";
    constexpr char const* STATE_KEY = "MWAssaultState";
    constexpr uint8 BEAR_OR_CAT_LEVEL = 20;
    constexpr uint8 DIRE_BEAR_LEVEL = 40;
    // The off hand's first hit after the main hand's, as two weapons swing one after the other
    constexpr uint32 OFF_HAND_DELAY_MS = 200;
    constexpr float DUAL_WIELD_MISS = 19.0f;

    // Filled at startup, read lock free after
    std::unordered_map<uint32, MWAssault::Row> Rows;

    // One use still going
    struct Running
    {
        uint32 serial = 0;
        uint32 spell = 0;
        bool ranged = false;
        ObjectGuid target;
        uint32 mapId = 0;
        uint32 instanceId = 0;
        uint64 startMs = 0;
        MWAssault::SetNumbers numbers;
        std::array<uint64, MAX_ATTACK> nextMs = { };    // each hand's next hit; 0: none left
        Position stand;                                 // where it hits from: the apparition's last place, the player's without one
        uint32 hits = 0;
    };

    struct PlayerState : public DataMap::Base
    {
        uint32 serial = 0;
        std::list<Running> running;                     // a list: a hit can start another cast, which adds to it
    };

    uint64 NowMs()
    {
        return uint64(GameTime::GetGameTimeMS().count());
    }

    char const* GetHandName(WeaponAttackType attType)
    {
        return attType == BASE_ATTACK ? "main hand" : attType == OFF_ATTACK ? "off hand" : "ranged";
    }
}

void MWAssault::Load()
{
    uint32 const oldMSTime = getMSTime();
    Rows.clear();
    // Asked first: a query on a missing table stops the server, and the core can start before the converter's rows are in
    if (!WorldDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'mw_assault_spell'"))
    {
        LOG_INFO("server.loading", ">> No table mw_assault_spell: no Assault abilities");
        return;
    }

    uint32 leftOut = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT spell, world, class_id, ranged, level FROM mw_assault_spell ORDER BY spell"))
    {
        do
        {
            Field* fields = result->Fetch();
            Row row;
            row.spell = fields[0].Get<uint32>();
            row.cls = MWClassId(fields[1].Get<uint8>(), fields[2].Get<uint16>());
            row.ranged = fields[3].Get<uint8>() != 0;
            row.level = fields[4].Get<uint8>();
            char const* why = nullptr;
            if (!sMWClassMgr->GetClassInfo(row.cls))
                why = "no such class";
            else if (row.cls.world != MW_WORLD_AZEROTH && !sMWClassMgr->GetWorldHandler(row.cls.world))
                why = "the world's module is not running here";
            else if (!sSpellMgr->GetSpellInfo(row.spell))
                why = "the spell is not in Spell.dbc";
            if (why)
            {
                ++leftOut;
                LOG_INFO("server.loading", "Assault abilities: spell {} (world {} class {}) is left out: {}", row.spell, uint32(row.cls.world), row.cls.id, why);
                continue;
            }
            Rows[row.spell] = row;
        } while (result->NextRow());
    }
    LOG_INFO("server.loading", ">> Loaded {} Assault abilities ({} left out) in {} ms", Rows.size(), leftOut, GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

MWAssault::WeaponBonusDamageFunction MWAssault::WeaponBonusDamage = nullptr;

MWAssault::Row const* MWAssault::Find(uint32 spellId)
{
    auto const itr = Rows.find(spellId);
    return itr != Rows.end() ? &itr->second : nullptr;
}

uint8 MWAssault::GetClassSlot(Player const* player, Row const& row)
{
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
    {
        MWActiveClass const& active = player->GetClassSet().slots[slot];
        if (active.IsSet() && active.cls == row.cls)
            return slot;
    }
    return 0xFF;
}

ShapeshiftForm MWAssault::PickForm(Player const* player, Row const& row)
{
    if (row.cls != MWClassId(MW_WORLD_AZEROTH, CLASS_DRUID))
        return FORM_NONE;
    uint8 const slot = GetClassSlot(player, row);
    uint8 const level = slot != 0xFF ? player->GetClassEffectiveLevel(slot) : 0;
    if (level >= BEAR_OR_CAT_LEVEL && urand(0, 1))
        return FORM_CAT;
    return level >= DIRE_BEAR_LEVEL ? FORM_DIREBEAR : FORM_BEAR;
}

void MWAssault::SyncSpells(Player* player, bool sendPackets)
{
    for (auto const& [spell, row] : Rows)
    {
        if (row.level <= 1)
            continue;
        uint8 const slot = GetClassSlot(player, row);
        bool const has = player->HasSpell(spell);
        if (slot != 0xFF && player->GetClassRealLevel(slot) >= row.level)
        {
            if (!has)
                player->_addSpell(spell, SPEC_MASK_ALL, true, false, sendPackets);
        }
        else if (has)
            player->removeSpell(spell, SPEC_MASK_ALL, false, sendPackets);
    }
}

SpellCastResult MWAssault::CheckCast(Player const* player, Row const& row)
{
    uint8 const slot = GetClassSlot(player, row);
    if (slot == 0xFF)
        return SPELL_FAILED_SPELL_UNAVAILABLE;
    if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
        return SPELL_FAILED_NOT_SHAPESHIFT;
    if (row.ranged)
    {
        Item const* weapon = GetSetItem(player, slot, EQUIPMENT_SLOT_RANGED);
        if (!weapon || weapon->GetTemplate()->Class != ITEM_CLASS_WEAPON)
            return SPELL_FAILED_EQUIPPED_ITEM_CLASS;    // the packet names the ranged weapons (Spell::WriteCastResultInfo)
    }
    return SPELL_CAST_OK;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// The hits
// ---------------------------------------------------------------------------------------------------------------------------------------------------

namespace
{
    // The core's melee table (Unit::RollMeleeOutcomeAgainst) for one hit of an Assault: the set's chances in place of the player's, the front or back judged
    // from where the apparition stands, and the player's level against the target's, as for any other spell of a lower class.  A ranged hit can't be
    // dodged or parried and never glances.  attacker: whom the modules' hook sees (the apparition, so an enraged EverQuest creature parries by its place)
    MeleeHitOutcome RollHit(Player const* player, Unit const* attacker, Unit const* target, Running const& run, WeaponAttackType attType)
    {
        if (target->IsCreature() && target->ToCreature()->IsEvadingAttacks())
            return MELEE_HIT_EVADE;

        // T1328: no hit lands on a creature many levels above the player
        if (MWLevelGap::GetRule(player, target) == MWLevelGap::Rule::NeverLands)
            return MELEE_HIT_MISS;

        // T1314, Meta 68 Careful Strikes: a melee hit always lands and never crits (Unit::RollMeleeOutcomeAgainst)
        if (MWMetaMelee::IsCarefulHit(player, nullptr, attType))
            return MELEE_HIT_NORMAL;

        MWAssault::SetNumbers const& numbers = run.numbers;
        bool const ranged = attType == RANGED_ATTACK;
        int32 attackerMaxSkill = static_cast<Unit const*>(player)->GetMaxSkillValueForLevel(target);
        int32 targetMaxSkill = target->GetMaxSkillValueForLevel(player);
        int32 attackerSkill = attackerMaxSkill;
        int32 targetDefense = target->GetDefenseSkillValue(player);

        // Unit::MeleeSpellMissChance
        float miss = target->GetUnitMissChance(attType);
        if (!ranged && numbers.weapons[OFF_ATTACK].present && !numbers.IsFeral())
            miss += DUAL_WIELD_MISS;
        int32 const diff = targetMaxSkill - attackerSkill;
        if (target->IsPlayer())
            miss += diff > 0 ? diff * 0.04f : diff * 0.02f;
        else
            miss += diff > 10 ? 1 + (diff - 10) * 0.4f : diff * 0.1f;
        miss = std::clamp(miss - (ranged ? numbers.rangedHit : numbers.meleeHit), 0.0f, 60.0f);

        // Unit::GetUnitCriticalChance
        float crit = ranged ? numbers.rangedCrit : numbers.meleeCrit;
        crit += target->GetTotalAuraModifier(ranged ? SPELL_AURA_MOD_ATTACKER_RANGED_CRIT_CHANCE : SPELL_AURA_MOD_ATTACKER_MELEE_CRIT_CHANCE);
        Unit::ApplyResilience(target, &crit, nullptr, false, ranged ? CR_CRIT_TAKEN_RANGED : CR_CRIT_TAKEN_MELEE);
        crit += (attackerMaxSkill - targetDefense) * 0.04f;
        crit += target->GetTotalAuraModifier(SPELL_AURA_MOD_ATTACKER_SPELL_AND_WEAPON_CRIT_CHANCE);
        if (Player const* targetPlayer = target->ToPlayer())
            crit += targetPlayer->GetMetaReadBonus(MW_META_STAT_CRIT_CHANCE_TAKEN_PTS, true);

        int32 critChance = int32(std::max(crit, 0.0f) * 100);
        int32 missChance = int32(miss * 100);
        int32 dodgeChance = int32(target->GetUnitDodgeChance() * 100);
        int32 parryChance = int32(target->GetUnitParryChance() * 100);
        int32 blockChance = int32(target->GetUnitBlockChance() * 100);
        int32 const setCrit = critChance;
        sScriptMgr->OnBeforeRollMeleeOutcomeAgainst(attacker, target, attType, attackerMaxSkill, targetMaxSkill, attackerSkill, targetDefense, critChance,
            missChance, dodgeChance, parryChance, blockChance);
        // Without an apparition the hook sees the player, whose own bonuses don't count
        critChance = std::min(critChance, setCrit);

        int32 const skillBonus = 4 * (attackerSkill - targetMaxSkill);
        int32 const expertise = int32(numbers.expertise * 100);
        int32 const roll = irand(0, 10000);
        int32 sum = missChance;
        if (roll < sum)
            return MELEE_HIT_MISS;

        bool const front = target->HasInArc(float(M_PI), &run.stand) || target->HasIgnoreHitDirectionAura();
        bool const helpless = (target->IsNonMeleeSpellCast(false, false, true) && !target->IsKeepingCombatWhileCasting()) ||
            (target->HasUnitState(UNIT_STATE_CONTROLLED) && !MWStunAvoidance::KeepsAvoidance(target));
        Creature const* creature = target->ToCreature();
        auto avoids = [&](int32 chance, uint32 forbiddenFlag)
        {
            chance -= skillBonus;
            return !helpless && !(creature && creature->HasFlagsExtra(forbiddenFlag)) && chance > 0 && roll < (sum += chance);
        };
        // Only a player can't dodge what comes from behind; nobody parries or blocks it
        if (!ranged && (front || creature) && dodgeChance > expertise && avoids(dodgeChance - expertise, CREATURE_FLAG_EXTRA_NO_DODGE))
            return MELEE_HIT_DODGE;
        if (!ranged && front && parryChance > expertise && avoids(parryChance - expertise, CREATURE_FLAG_EXTRA_NO_PARRY))
            return MELEE_HIT_PARRY;
        if (front && blockChance > 0 && avoids(blockChance, CREATURE_FLAG_EXTRA_NO_BLOCK))
            return MELEE_HIT_BLOCK;

        if (!ranged && creature && !target->IsPet() && player->GetLevel() < target->getLevelForTarget(player))
        {
            int32 const glancing = std::min((10 + targetDefense - std::min(attackerSkill, attackerMaxSkill)) * 100, 4000);
            if (glancing > 0 && roll < (sum += glancing))
                return MELEE_HIT_GLANCING;
        }
        return critChance > 0 && roll < sum + critChance ? MELEE_HIT_CRIT : MELEE_HIT_NORMAL;
    }

    // Unit::CalcArmorReducedDamage with the set's armor penetration; the player's own auras and rating are left out
    uint32 TakeArmorOff(Player const* player, Unit const* target, uint32 damage, float armorPenetration, WeaponAttackType attType)
    {
        // T1314, Meta 68 Careful Strikes: armor takes nothing off
        if (MWMetaMelee::IsCarefulHit(player, nullptr, attType))
            return damage;

        float armor = float(target->GetArmor());
        float const targetLevel = float(target->GetLevel());
        float const most = 400.0f + 85.0f * targetLevel + (targetLevel >= 60.0f ? 4.5f * 85.0f * (targetLevel - 59.0f) : 0.0f);
        armor -= std::min((armor + most) / 3.0f, armor) * armorPenetration / 100.0f;
        armor = std::max(armor, 0.0f);

        float level = float(player->GetLevel());
        if (level > 59.0f)
            level += 4.5f * (level - 59.0f);
        float reduced = 0.1f * armor / (8.5f * level + 40.0f);
        reduced = std::clamp(reduced / (1.0f + reduced), 0.0f, 0.75f);
        return uint32(std::ceil(damage * (1.0f - reduced)));
    }

    char const* GetOutcomeName(MeleeHitOutcome outcome)
    {
        switch (outcome)
        {
            case MELEE_HIT_EVADE:       return "evaded";
            case MELEE_HIT_MISS:        return "missed";
            case MELEE_HIT_DODGE:       return "dodged";
            case MELEE_HIT_PARRY:       return "parried";
            case MELEE_HIT_BLOCK:       return "blocked";
            case MELEE_HIT_GLANCING:    return "glancing";
            case MELEE_HIT_CRIT:        return "crit";
            default:                    return "hit";
        }
    }

    // One hit, the player's in damage, threat and combat log.  Every step is taken here and not by Unit::CalculateSpellDamageTaken, which would take the
    // player's auras, talents and armor penetration in: what the target brings (damage taken, armor, block, resilience, absorbs) counts once, what the
    // player has on does not.  It is no melee swing and has no cast, so it sets off nothing on the player's side
    void DealHit(Player* player, Creature* apparition, Unit* target, Running const& run, WeaponAttackType attType)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(run.spell);
        if (!spellInfo)
            return;
        Unit* attacker = apparition ? static_cast<Unit*>(apparition) : static_cast<Unit*>(player);
        uint32 bonus = 0;                               // a module's weapon bonus against this target
        auto log = [&](char const* outcome, uint32 rolled, uint32 armored, SpellNonMeleeDamage const* info)
        {
            LOG_INFO(LOG_NAME, "Assault {} of {} ({}): +{} ms {} on {}: {}; rolled {}, after armor {}, dealt {} (blocked {}, absorbed {}), weapon bonus {}",
                run.spell,
                player->GetName(), player->GetGUID().GetCounter(), NowMs() - run.startMs, GetHandName(attType), target->GetGUID().ToString(), outcome, rolled,
                armored, info ? info->damage : 0, info ? info->blocked : 0, info ? info->absorb : 0, bonus);
        };

        if (target->IsImmunedToDamageOrSchool(SPELL_SCHOOL_MASK_NORMAL))
        {
            player->SendSpellDamageImmune(target, run.spell);
            player->AtTargetAttacked(target, true);
            log("immune", 0, 0, nullptr);
            return;
        }

        MeleeHitOutcome const outcome = RollHit(player, attacker, target, run, attType);
        SpellMissInfo const missInfo = outcome == MELEE_HIT_MISS ? SPELL_MISS_MISS : outcome == MELEE_HIT_DODGE ? SPELL_MISS_DODGE :
            outcome == MELEE_HIT_PARRY ? SPELL_MISS_PARRY : outcome == MELEE_HIT_EVADE ? SPELL_MISS_EVADE : SPELL_MISS_NONE;
        if (missInfo != SPELL_MISS_NONE)
        {
            player->SendSpellMiss(target, run.spell, missInfo);
            if (missInfo != SPELL_MISS_EVADE)
                player->AtTargetAttacked(target, true);
            log(GetOutcomeName(outcome), 0, 0, nullptr);
            return;
        }

        float minDamage = 0.0f;
        float maxDamage = 0.0f;
        run.numbers.GetDamageRange(attType, minDamage, maxDamage);
        uint32 const rolled = uint32(std::lround(frand(minDamage, maxDamage)));
        bool const ranged = attType == RANGED_ATTACK;

        // The target's "damage taken" effects.  The attacker named is the apparition: the player's own effect that ignores them must not count
        int32 damage = int32(target->MeleeDamageBonusTaken(attacker, rolled, attType, spellInfo, SPELL_SCHOOL_MASK_NORMAL));
        sScriptMgr->ModifySpellDamageTaken(target, player, damage, spellInfo);
        // Where a swing gets it, before armor and the critical hit; a bear or a cat swings no weapon
        MWAssault::Weapon const& weapon = run.numbers.weapons[attType];
        if (MWAssault::WeaponBonusDamage && weapon.present && !run.numbers.IsFeral() && damage > 0)
            bonus = MWAssault::WeaponBonusDamage(weapon.entry, target);
        damage += int32(bonus);
        if (target->IsAIEnabled && target->GetAI())
            target->GetAI()->OnCalculateSpellDamageReceived(damage, player);
        damage = std::max(damage, 0);

        uint32 const armored = TakeArmorOff(player, target, uint32(damage), run.numbers.armorPenetration, attType);
        int32 cleanDamage = damage - int32(armored);
        damage = int32(armored);

        SpellNonMeleeDamage info(player, target, spellInfo, SPELL_SCHOOL_MASK_NORMAL);
        if (outcome == MELEE_HIT_CRIT)
        {
            info.HitInfo |= SPELL_HIT_TYPE_CRIT;
            damage *= 2;
            if (int32 const more = target->GetTotalAuraModifier(ranged ? SPELL_AURA_MOD_ATTACKER_RANGED_CRIT_DAMAGE : SPELL_AURA_MOD_ATTACKER_MELEE_CRIT_DAMAGE))
                AddPct(damage, more);
        }
        else if (outcome == MELEE_HIT_GLANCING)
        {
            int32 const levels = std::clamp(int32(target->GetLevel()) - int32(player->GetLevel()), 0, 3);
            int32 const reduced = int32(damage * (1.0f - levels * 0.1f));
            cleanDamage += damage - reduced;
            damage = reduced;
        }
        else if (outcome == MELEE_HIT_BLOCK)
        {
            info.blocked = std::min(target->GetShieldBlockValue() * (target->isBlockCritical() ? 2 : 1), uint32(damage));
            damage -= int32(info.blocked);
            cleanDamage += int32(info.blocked);
        }

        if (player->CanApplyResilience())
        {
            int32 const before = damage;
            Unit::ApplyResilience(target, nullptr, &damage, outcome == MELEE_HIT_CRIT, ranged ? CR_CRIT_TAKEN_RANGED : CR_CRIT_TAKEN_MELEE);
            cleanDamage += before - damage;
        }

        info.damage = uint32(std::max(damage, 0));
        info.cleanDamage = uint32(std::max(cleanDamage, 0));
        if (info.damage)
        {
            DamageInfo absorbInfo(info, SPELL_DIRECT_DAMAGE, attType, 0);
            Unit::CalcAbsorbResist(absorbInfo);
            info.absorb = absorbInfo.GetAbsorb();
            info.resist = absorbInfo.GetResist();
            info.damage = absorbInfo.GetDamage();
        }
        Unit::DealDamageMods(target, info.damage, &info.absorb);
        player->SendSpellNonMeleeDamageLog(&info);
        log(GetOutcomeName(outcome), rolled, armored, &info);
        player->AtTargetAttacked(target, true);
        player->DealSpellDamage(&info, false);
    }

    void Tick(Player* player, uint32 serial);

    void AddTick(Player* player, Running const& run)
    {
        uint64 next = 0;
        for (uint64 const due : run.nextMs)
            if (due && (!next || due < next))
                next = due;
        uint64 const now = NowMs();
        uint32 const serial = run.serial;
        player->m_Events.AddEventAtOffset([player, serial]() { Tick(player, serial); }, Milliseconds(next > now ? next - now : 1));
    }

    // Why the use is over before its time, or null
    char const* GetEnd(Player const* player, Running const& run, Unit const* target)
    {
        if (!player->IsAlive())
            return "the player died";
        if (player->GetMapId() != run.mapId || player->GetInstanceId() != run.instanceId)
            return "the player left the map";
        if (!target || !target->IsInWorld() || target->GetMap() != player->GetMap())
            return "the target is gone";
        if (!target->IsAlive())
            return "the target died";
        return nullptr;
    }

    void Tick(Player* player, uint32 serial)
    {
        if (!player->IsInWorld() || !player->FindMap())
            return;                                     // on its way to another map: the arrival clears the list with the next use
        PlayerState* state = player->CustomData.Get<PlayerState>(STATE_KEY);
        if (!state)
            return;
        auto find = [&]() { return std::find_if(state->running.begin(), state->running.end(), [&](Running const& run) { return run.serial == serial; }); };
        auto itr = find();
        if (itr == state->running.end())
            return;

        for (uint8 hand = BASE_ATTACK; hand < MAX_ATTACK; ++hand)
        {
            uint64 const due = itr->nextMs[hand];
            if (!due || due > NowMs())
                continue;
            Unit* target = ObjectAccessor::GetUnit(*player, itr->target);
            if (char const* why = GetEnd(player, *itr, target))
            {
                LOG_INFO(LOG_NAME, "Assault {} of {} ({}) ends after {} hits: {}", itr->spell, player->GetName(), player->GetGUID().GetCounter(), itr->hits, why);
                MWAbilityLink::EndAssault(player, itr->spell);
                state->running.erase(itr);
                return;
            }
            WeaponAttackType const attType = WeaponAttackType(hand);
            uint64 const next = due + itr->numbers.GetSwingMs(attType);
            itr->nextMs[hand] = MWAssault::IsHitInTime(itr->numbers.form, next - itr->startMs) ? next : 0;

            // The apparition follows a target that ran, and swings; the hit itself needs the target in the ability's range and in sight
            Creature* apparition = MWAbilityLink::SwingAssault(player, itr->spell, target, itr->numbers, attType);
            itr->stand = apparition ? apparition->GetPosition() : player->GetPosition();
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(itr->spell);
            float const range = spellInfo ? spellInfo->GetMaxRange(false) + player->GetCombatReach() + target->GetCombatReach() : 0.0f;
            if (!player->IsWithinDist3d(target, range) || !player->IsWithinLOSInMap(target) || !player->IsValidAttackTarget(target, spellInfo))
            {
                LOG_INFO(LOG_NAME, "Assault {} of {} ({}): +{} ms {}: the target is out of range or sight, or can't be attacked: no hit", itr->spell,
                    player->GetName(), player->GetGUID().GetCounter(), NowMs() - itr->startMs, GetHandName(attType));
                continue;
            }
            ++itr->hits;
            Running const run = *itr;                   // a hit can kill, cast or teleport: nothing of the list is held over it
            DealHit(player, apparition, target, run, attType);
            if (!player->IsInWorld() || !player->FindMap())
                return;
            itr = find();
            if (itr == state->running.end())
                return;
        }

        if (std::all_of(itr->nextMs.begin(), itr->nextMs.end(), [](uint64 due) { return due == 0; }))
            state->running.erase(itr);
        else
            AddTick(player, *itr);
    }
}

void MWAssault::Start(Player* player, Row const& row, SpellInfo const* spellInfo, Unit* target)
{
    uint8 const slot = GetClassSlot(player, row);
    if (slot == 0xFF || !target || target == player || !player->IsInWorld() || !player->FindMap())
        return;

    // The apparition first: the Druid's form is chosen with its look, and a link's partner has it on already
    ShapeshiftForm form = FORM_NONE;
    Creature const* apparition = MWAbilityLink::ShowAssault(player, row.spell, target, DURATION_MS, form);
    if (!apparition)
        form = PickForm(player, row);

    Running run;
    if (!ReadSet(player, slot, form, run.numbers))
        return;
    PlayerState* state = player->CustomData.GetDefault<PlayerState>(STATE_KEY);
    uint64 const now = NowMs();
    // What a map change left behind
    state->running.remove_if([now](Running const& old) { return now > old.startMs + 2 * DURATION_MS; });
    run.serial = ++state->serial;
    run.spell = row.spell;
    run.ranged = row.ranged;
    run.target = target->GetGUID();
    run.mapId = player->GetMapId();
    run.instanceId = player->GetInstanceId();
    run.startMs = now;
    if (row.ranged)
        run.nextMs[RANGED_ATTACK] = now;
    else
    {
        run.nextMs[BASE_ATTACK] = now;
        if (run.numbers.weapons[OFF_ATTACK].present && !run.numbers.IsFeral())
            run.nextMs[OFF_ATTACK] = now + OFF_HAND_DELAY_MS;
    }

    SetNumbers const& numbers = run.numbers;
    LOG_INFO(LOG_NAME, "Assault {} ({}) of {} ({}) on {}: class {}/{} in slot {}, level {}, form {}; strength {:.0f}, agility {:.0f}, attack power {:.0f}, ranged {:.0f}; "
        "melee hit {:.2f} crit {:.2f} haste x{:.3f}, ranged hit {:.2f} crit {:.2f} haste x{:.3f}; expertise {:.2f}, armor penetration {:.2f}, ammunition {:.1f}; {}",
        row.spell, spellInfo->SpellName[0], player->GetName(), player->GetGUID().GetCounter(), target->GetGUID().ToString(), uint32(row.cls.world), row.cls.id,
        uint32(slot), uint32(numbers.level), uint32(form), numbers.strength, numbers.agility, numbers.attackPower, numbers.rangedAttackPower, numbers.meleeHit,
        numbers.meleeCrit, numbers.meleeHaste, numbers.rangedHit, numbers.rangedCrit, numbers.rangedHaste, numbers.expertise, numbers.armorPenetration,
        numbers.ammoDps, apparition ? "with its apparition" : "no apparition of its own");
    for (uint8 hand = BASE_ATTACK; hand < MAX_ATTACK; ++hand)
    {
        if (!run.nextMs[hand])
            continue;
        float minDamage = 0.0f;
        float maxDamage = 0.0f;
        numbers.GetDamageRange(WeaponAttackType(hand), minDamage, maxDamage);
        LOG_INFO(LOG_NAME, "Assault {} of {} ({}): {} item {}, {:.1f} to {:.1f} before armor, every {} ms", row.spell, player->GetName(),
            player->GetGUID().GetCounter(), GetHandName(WeaponAttackType(hand)), numbers.weapons[hand].entry, minDamage, maxDamage,
            numbers.GetSwingMs(WeaponAttackType(hand)));
    }

    state->running.push_back(run);
    AddTick(player, state->running.back());
}
