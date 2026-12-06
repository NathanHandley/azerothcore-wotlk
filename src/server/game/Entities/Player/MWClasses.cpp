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

#include "MWClasses.h"
#include "Config.h"
#include "DBCEnums.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "QueryResult.h"
#include "SharedDefines.h"
#include "StringFormat.h"
#include "Timer.h"
#include <algorithm>
#include <mutex>

// MergedWorlds class system: the registry (MWClasses.h)

MWClassMgr* MWClassMgr::instance()
{
    static MWClassMgr instance;
    return &instance;
}

void MWClassMgr::LoadFromDB()
{
    uint32 oldMSTime = getMSTime();

    _worlds.clear();
    //                                                    0      1     2          3
    if (QueryResult result = WorldDatabase.Query("SELECT world, name, max_level, play_max_level FROM mw_world"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWWorldInfo worldInfo;
            worldInfo.World = fields[0].Get<uint8>();
            worldInfo.Name = fields[1].Get<std::string>();
            worldInfo.MaxLevel = fields[2].Get<uint8>();
            worldInfo.PlayMaxLevel = fields[3].Get<uint8>();
            _worlds[worldInfo.World] = worldInfo;
        } while (result->NextRow());
    }

    _classes.clear();
    //                                                    0      1         2     3      4      5            6          7               8
    if (QueryResult result = WorldDatabase.Query("SELECT world, class_id, name, token, flags, gender_mask, role_mask, alignment_mask, power_mask, "
        // 9         10                 11
        "max_level, standin_wow_class, stat_wow_class FROM mw_class"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWClassInfo classInfo;
            classInfo.World = fields[0].Get<uint8>();
            classInfo.ClassId = fields[1].Get<uint16>();
            classInfo.Name = fields[2].Get<std::string>();
            classInfo.Token = fields[3].Get<std::string>();
            classInfo.Flags = fields[4].Get<uint32>();
            classInfo.GenderMask = fields[5].Get<uint8>();
            classInfo.RoleMask = fields[6].Get<uint32>();
            classInfo.AlignmentMask = fields[7].Get<uint8>();
            classInfo.PowerMask = fields[8].Get<uint32>();
            classInfo.MaxLevel = fields[9].Get<uint8>();
            classInfo.StandinWowClass = fields[10].Get<uint8>();
            classInfo.StatWowClass = fields[11].Get<uint8>();
            if (classInfo.World == MW_CLASS_WORLD_NONE)
            {
                LOG_ERROR("sql.sql", "Table `mw_class` has class {} in world {}, which is the number for no world. Skipped.", classInfo.ClassId, classInfo.World);
                continue;
            }
            if (classInfo.Name.size() > MW_CLASS_NAME_MAX_BYTES)
                classInfo.Name.resize(MW_CLASS_NAME_MAX_BYTES);

            // Stage 5b (chunk 5b.1, research 10 section 7.1, D71): the class byte the class gives as a Primary.  A WoW class is its own byte.  A class
            // of another world stands in as standin_wow_class, which must be a playable WoW class with a ChrClasses row (the client cannot enter
            // the world with any other byte), else the class cannot be a Primary.  stat_wow_class must equal it until TODO T3: the byte indexes the
            // level stats and the game tables on both sides, so a row where the two differ is logged and the stand-in is used for both
            if (classInfo.World == MW_WORLD_AZEROTH)
                classInfo.ClassByte = uint8(classInfo.ClassId);
            else
            {
                uint8 const standin = classInfo.StandinWowClass;
                bool const playable = standin != 0 && standin < 32 && (CLASSMASK_ALL_PLAYABLE & (1u << (standin - 1))) != 0;
                if (!playable || !sChrClassesStore.LookupEntry(standin))
                    LOG_ERROR("sql.sql", "Table `mw_class` has class {} ({}, {}) with stand-in WoW class {}, which is not a playable class with a ChrClasses row. It cannot be a Primary.",
                        classInfo.Token, classInfo.World, classInfo.ClassId, standin);
                else
                    classInfo.ClassByte = standin;
                if (classInfo.StatWowClass != standin)
                {
                    LOG_ERROR("sql.sql", "Table `mw_class` has class {} ({}, {}) with stat class {} and stand-in {}: they must be equal until the stat class is built (TODO T3). The stand-in is used for both.",
                        classInfo.Token, classInfo.World, classInfo.ClassId, classInfo.StatWowClass, standin);
                    classInfo.StatWowClass = standin;
                }
            }
            _classes[MWClassId(classInfo.World, classInfo.ClassId).Packed()] = classInfo;
        } while (result->NextRow());
    }

    _classIds.clear();
    for (auto const& classPair : _classes)
        _classIds.push_back(MWClassId(classPair.second.World, classPair.second.ClassId));
    std::sort(_classIds.begin(), _classIds.end(), [](MWClassId const& left, MWClassId const& right) { return left.Packed() < right.Packed(); });

    // Stage 5b (chunk 5b.1): each class of another world's stand-in, per world, and whether the world can give a Primary (its handler is
    // registered from a module's OnAfterConfigLoad, before this; the gate, CanClassOfWorldBePrimary, is reported as it stands)
    std::map<uint8, std::string> standinsByWorld;
    std::map<uint8, uint32> invalidByWorld;
    for (MWClassId const& cls : _classIds)
    {
        if (cls.world == MW_WORLD_AZEROTH)
            continue;
        MWClassInfo const& info = _classes[cls.Packed()];
        std::string& text = standinsByWorld[cls.world];
        text += Acore::StringFormat("{}{} {}", text.empty() ? "" : ", ", info.Name, info.ClassByte != 0 ? std::to_string(info.ClassByte) : std::string("NONE"));
        if (info.ClassByte == 0)
            ++invalidByWorld[cls.world];
    }
    for (auto const& [world, text] : standinsByWorld)
    {
        auto worldItr = _worlds.find(world);
        LOG_INFO("server.loading", ">> MergedWorlds class stand-ins of world {} ({}): {}; {} with no usable stand-in; world handler {}, Primary gate {}", uint32(world),
            worldItr != _worlds.end() ? worldItr->second.Name : std::string("no mw_world row"), text, invalidByWorld[world],
            _worldHandlers[world] ? "registered" : "none (its classes are never a Primary)", CanClassOfWorldBePrimary(world) ? "open" : "closed");
    }

    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds worlds and {} classes in {} ms", _worlds.size(), _classes.size(), GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

uint8 MWClassMgr::GetClassByte(MWClassId cls) const
{
    MWClassInfo const* info = GetClassInfo(cls);
    return info ? info->ClassByte : 0;
}

// THE GATE (stage 5b chunk 5b.1; MWClasses.h).  Chunk 5b.2 opened Norrath: mod-everquest registers its world handler, every Norrath class has a usable
// stand-in (checked and logged at load above), and the module's OnClassActivated and CanSwitch handle the Primary slot.  Ragnarok (Midgard) and City of
// Heroes (Primal Earth) stay closed: no class handler and no registry rows (TODO T22, T74)
bool MWClassMgr::CanClassOfWorldBePrimary(uint8 world)
{
    return world == MW_WORLD_AZEROTH || world == MW_WORLD_NORRATH;
}

MWClassInfo const* MWClassMgr::GetClassInfo(uint8 world, uint16 classId) const
{
    auto itr = _classes.find(MWClassId(world, classId).Packed());
    return itr != _classes.end() ? &itr->second : nullptr;
}

MWWorldInfo const* MWClassMgr::GetWorldInfo(uint8 world) const
{
    auto itr = _worlds.find(world);
    return itr != _worlds.end() ? &itr->second : nullptr;
}

uint8 MWClassMgr::GetWorldMaxLevel(uint8 world) const
{
    MWWorldInfo const* worldInfo = GetWorldInfo(world);
    return worldInfo ? worldInfo->MaxLevel : 0;
}

uint8 MWClassMgr::GetWorldMaxLevelOverride(uint8 world) const
{
    return world < MAX_MAP_WORLDS ? _worldMaxLevelOverrides[world] : 0;
}

uint8 MWClassMgr::GetWorldPlayMaxLevel(uint8 world) const
{
    if (uint8 overrideLevel = GetWorldMaxLevelOverride(world))
        return overrideLevel;
    MWWorldInfo const* worldInfo = GetWorldInfo(world);
    return worldInfo ? worldInfo->PlayMaxLevel : 0;
}

void MWClassMgr::LoadWorldPlayMaxLevels()
{
    static_assert(sizeof(_worldMaxLevelOverrides) == MAX_MAP_WORLDS, "one override per map world id");
    for (uint8 world = 0; world < MAX_MAP_WORLDS; ++world)
    {
        // No log for a missing key: the setting is optional, and only the worlds with a row are in worldserver.conf.dist
        uint32 value = sConfigMgr->GetOption<uint32>(Acore::StringFormat("MW.World.{}.MaxLevel", uint32(world)), 0, false);
        if (value > STRONG_MAX_LEVEL)
            value = STRONG_MAX_LEVEL;
        if (value != 0 || _worldMaxLevelOverrides[world] != 0)
            LOG_INFO("server.loading", "MW.World.{}.MaxLevel = {}: the world clamp's play max of world {} is {}", uint32(world), value, uint32(world),
                value != 0 ? std::to_string(value) + " (the setting)" : std::string("its mw_world row's again"));
        _worldMaxLevelOverrides[world] = uint8(value);
    }
}

std::string MWClassMgr::GetClassName(MWClassId cls) const
{
    MWClassInfo const* classInfo = GetClassInfo(cls);
    return classInfo ? classInfo->Name : std::string("Unknown");
}

// The bit of a value in a mask (bit N for value N); a value past the mask's bits has none
static bool MWMaskHasValue(uint32 mask, uint8 value)
{
    return value < 32 && (mask & (1u << value)) != 0;
}

uint32 MWClassMgr::GetClassClosedReasons(MWClassId cls, uint8 gender, uint8 alignment, uint8 role1, uint8 role2) const
{
    MWClassInfo const* classInfo = GetClassInfo(cls);
    if (!classInfo)
        return MW_CLASS_CLOSED_UNKNOWN;

    uint32 reasons = 0;
    if (!MWMaskHasValue(classInfo->GenderMask, gender))
        reasons |= MW_CLASS_CLOSED_GENDER;
    if (!MWMaskHasValue(classInfo->AlignmentMask, alignment))
        reasons |= MW_CLASS_CLOSED_ALIGNMENT;
    if (!MWMaskHasValue(classInfo->RoleMask, role1) && !MWMaskHasValue(classInfo->RoleMask, role2))
        reasons |= MW_CLASS_CLOSED_ROLE;
    return reasons;
}

std::string MWClassMgr::GetClassClosedReasonText(uint32 reasons)
{
    std::vector<std::string> words;
    if (reasons & MW_CLASS_CLOSED_UNKNOWN)
        words.push_back("unknown class");
    if (reasons & MW_CLASS_CLOSED_GENDER)
        words.push_back("gender");
    if (reasons & MW_CLASS_CLOSED_ALIGNMENT)
        words.push_back("alignment");
    if (reasons & MW_CLASS_CLOSED_ROLE)
        words.push_back("role");

    std::string text;
    for (size_t i = 0; i < words.size(); ++i)
    {
        if (i > 0)
            text += (i + 1 == words.size()) ? " and " : ", ";
        text += words[i];
    }
    return text;
}

void MWClassMgr::RegisterBonusRule(uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld, uint8 bonusWorld, uint16 bonusClass)
{
    std::unique_lock<std::shared_mutex> lock(_bonusRuleMutex);
    _bonusRules[MakeBonusRuleKey(primaryWorld, primaryClass, secondaryWorld)] = MWClassId(bonusWorld, bonusClass);
}

void MWClassMgr::ClearBonusRules(uint8 bonusWorld)
{
    std::unique_lock<std::shared_mutex> lock(_bonusRuleMutex);
    for (auto itr = _bonusRules.begin(); itr != _bonusRules.end();)
    {
        if (itr->second.world == bonusWorld)
            itr = _bonusRules.erase(itr);
        else
            ++itr;
    }
}

MWClassId MWClassMgr::GetBonusClass(MWClassId primary, MWClassId secondary) const
{
    // A Bonus needs both: a character with no Secondary has none
    if (!primary.IsSet() || !secondary.IsSet())
        return MWClassId();

    MWClassId bonus;
    {
        std::shared_lock<std::shared_mutex> lock(_bonusRuleMutex);
        auto itr = _bonusRules.find(MakeBonusRuleKey(primary.world, primary.id, secondary.world));
        if (itr == _bonusRules.end())
            return MWClassId();
        bonus = itr->second;
    }

    // No Bonus when it would be the Secondary itself (D5)
    if (bonus == secondary)
        return MWClassId();
    return bonus;
}

uint32 MWClassMgr::GetBonusRuleCount() const
{
    std::shared_lock<std::shared_mutex> lock(_bonusRuleMutex);
    return uint32(_bonusRules.size());
}

void MWClassMgr::RegisterInfoLineProvider(InfoLineProvider provider)
{
    if (provider != nullptr)
        _infoLineProviders.push_back(provider);
}
