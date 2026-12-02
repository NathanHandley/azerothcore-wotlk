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
#include "DatabaseEnv.h"
#include "Log.h"
#include "QueryResult.h"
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
    //                                                    0      1     2
    if (QueryResult result = WorldDatabase.Query("SELECT world, name, max_level FROM mw_world"))
    {
        do
        {
            Field* fields = result->Fetch();
            MWWorldInfo worldInfo;
            worldInfo.World = fields[0].Get<uint8>();
            worldInfo.Name = fields[1].Get<std::string>();
            worldInfo.MaxLevel = fields[2].Get<uint8>();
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
            _classes[MWClassId(classInfo.World, classInfo.ClassId).Packed()] = classInfo;
        } while (result->NextRow());
    }

    _classIds.clear();
    for (auto const& classPair : _classes)
        _classIds.push_back(MWClassId(classPair.second.World, classPair.second.ClassId));
    std::sort(_classIds.begin(), _classIds.end(), [](MWClassId const& left, MWClassId const& right) { return left.Packed() < right.Packed(); });

    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds worlds and {} classes in {} ms", _worlds.size(), _classes.size(), GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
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

std::string MWClassMgr::GetClassName(MWClassId cls) const
{
    MWClassInfo const* classInfo = GetClassInfo(cls);
    return classInfo ? classInfo->Name : std::string("Unknown");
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
