/*
 * MergedWorlds T1310 C: the Assault abilities (MWAssault.h)
 */

#include "MWAssault.h"
#include "DBCStores.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "MWClasses.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RaceMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "World.h"
#include <algorithm>
#include <cmath>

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
        return item && !item->IsBroken() ? item : nullptr;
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
