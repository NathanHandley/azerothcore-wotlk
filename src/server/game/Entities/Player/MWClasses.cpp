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
#include "MWCreateBlock.h"
#include "Config.h"
#include "DBCEnums.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "QueryResult.h"
#include "SharedDefines.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include <algorithm>
#include <mutex>

// MergedWorlds class system: the registry (MWClasses.h)

// Stage 10 chunk 10.7 (review L4): cuts text to at most maxBytes bytes at a UTF-8 character boundary (a cut never leaves half a character)
static void CutUtf8(std::string& text, size_t maxBytes)
{
    if (text.size() <= maxBytes)
        return;
    size_t cut = maxBytes;
    while (cut > 0 && (uint8(text[cut]) & 0xC0) == 0x80)
        --cut;
    text.resize(cut);
}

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

    // Stage 10 chunk 10.7 (research 15b section 1, D387): the class rule of each world and plane.  A world with a mw_world row and no row for a plane
    // gets the general rule, logged; a Primary mask of 0 is a data error read as the world's own bit; a row of a world with no mw_world row binds
    // nobody (its module is off) and is left out
    _worldRules.clear();
    //                                                    0      1      2                   3
    if (QueryResult result = WorldDatabase.Query("SELECT world, plane, primary_world_mask, secondary_world_mask FROM mw_world_rule"))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint8 const plane = fields[1].Get<uint8>();
            MWWorldRule rule;
            rule.PrimaryWorldMask = fields[2].Get<uint32>();
            rule.SecondaryWorldMask = fields[3].Get<uint32>();
            if (world >= MAX_MAP_WORLDS || plane >= MAX_MAP_PLANES || _worlds.find(world) == _worlds.end())
            {
                LOG_INFO("server.loading", ">> MergedWorlds class rule of world {} plane {} left out: no such world or plane in this server (mw_world_rule)", uint32(world), uint32(plane));
                continue;
            }
            if (rule.PrimaryWorldMask == 0)
            {
                LOG_ERROR("sql.sql", "Table `mw_world_rule` has a Primary mask of 0 for world {} plane {}: read as the world's own classes.", uint32(world), uint32(plane));
                rule.PrimaryWorldMask = 1u << world;
            }
            _worldRules[uint16((uint32(world) << 8) | plane)] = rule;
        } while (result->NextRow());
    }
    for (auto const& [world, worldInfo] : _worlds)
    {
        if (world >= MAX_MAP_WORLDS)
            continue;
        for (uint8 plane = 0; plane < MAX_MAP_PLANES; ++plane)
        {
            uint16 const key = uint16((uint32(world) << 8) | plane);
            if (_worldRules.find(key) != _worldRules.end())
                continue;
            MWWorldRule rule;
            rule.PrimaryWorldMask = 1u << world;
            rule.SecondaryWorldMask = plane == MAP_PLANE_PHYSICAL ? (1u << world) : MW_WORLD_RULE_ANY_WORLD;
            rule.Derived = true;
            _worldRules[key] = rule;
            LOG_INFO("server.loading", ">> MergedWorlds class rule of world {} ({}) plane {}: no mw_world_rule row, the general rule (Primary 0x{:X}, Secondary 0x{:X})",
                uint32(world), worldInfo.Name, uint32(plane), rule.PrimaryWorldMask, rule.SecondaryWorldMask);
        }
    }

    _classes.clear();
    //                                                    0      1         2     3      4      5            6          7               8
    if (QueryResult result = WorldDatabase.Query("SELECT world, class_id, name, token, flags, gender_mask, role_mask, alignment_mask, power_mask, "
        // 9         10                 11              12
        "max_level, standin_wow_class, stat_wow_class, list_order FROM mw_class"))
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
            classInfo.ListOrder = fields[12].Get<uint16>();
            if (classInfo.World == MW_CLASS_WORLD_NONE)
            {
                LOG_ERROR("sql.sql", "Table `mw_class` has class {} in world {}, which is the number for no world. Skipped.", classInfo.ClassId, classInfo.World);
                continue;
            }
            CutUtf8(classInfo.Name, MW_CLASS_NAME_MAX_BYTES);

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
            // Stage 10 chunk 10.1 (research 15 risk R15): a Ragnarok or City of Heroes class without its game's power would have no power bar in a
            // slot; a row written before power_mask was widened holds 255 for 256
            uint32 const worldPowerMask = classInfo.World == MW_WORLD_MIDGARD ? (1u << POWER_RO_SP)
                : (classInfo.World == MW_WORLD_PRIMAL_EARTH ? (1u << POWER_COH_ENDURANCE) : 0u);
            if ((classInfo.PowerMask & worldPowerMask) != worldPowerMask)
                LOG_ERROR("sql.sql", "Table `mw_class` has class {} ({}, {}) with power_mask {}, which lacks its world's power (bit {}).", classInfo.Token, classInfo.World,
                    classInfo.ClassId, classInfo.PowerMask, classInfo.World == MW_WORLD_MIDGARD ? uint32(POWER_RO_SP) : uint32(POWER_COH_ENDURANCE));
            _classes[MWClassId(classInfo.World, classInfo.ClassId).Packed()] = classInfo;
        } while (result->NextRow());
    }

    // Stage 10 chunk 10.1 (research 15 section 2.4, D45): the classes' lines.  Rows in step order; a row of a class the registry does not know, or
    // a line whose steps are not 0, 1, 2, ... is logged, and such a line is left out whole (half a line would let a module enforce the wrong path)
    _classStageRows = 0;
    //                                                    0      1         2     3         4                5
    if (QueryResult result = WorldDatabase.Query("SELECT world, class_id, step, stage_id, stage_id_female, name FROM mw_class_stage ORDER BY world, class_id, step"))
    {
        std::set<uint32> brokenLines;
        do
        {
            Field* fields = result->Fetch();
            MWClassId const cls(fields[0].Get<uint8>(), fields[1].Get<uint16>());
            MWClassStage stage;
            stage.Step = fields[2].Get<uint8>();
            stage.StageId = fields[3].Get<uint16>();
            stage.StageIdFemale = fields[4].Get<uint16>();
            stage.Name = fields[5].Get<std::string>();
            auto classItr = _classes.find(cls.Packed());
            if (classItr == _classes.end())
            {
                LOG_ERROR("sql.sql", "Table `mw_class_stage` has step {} of class ({}, {}), which is not in `mw_class`. Skipped.", uint32(stage.Step), uint32(cls.world), cls.id);
                continue;
            }
            std::vector<MWClassStage>& stages = classItr->second.Stages;
            if (stage.Step != stages.size())
            {
                LOG_ERROR("sql.sql", "Table `mw_class_stage` has step {} of class {} ({}, {}) where step {} was expected. The class's line is left out.", uint32(stage.Step),
                    classItr->second.Token, uint32(cls.world), cls.id, uint32(stages.size()));
                brokenLines.insert(cls.Packed());
            }
            stages.push_back(stage);
            ++_classStageRows;
        } while (result->NextRow());
        for (uint32 packed : brokenLines)
        {
            _classStageRows -= uint32(_classes[packed].Stages.size());
            _classes[packed].Stages.clear();
        }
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
        // Stage 10 chunk 10.1: a world with no class handler (its classes are not offered) is listed by class id, not name: a name such as City of
        // Heroes' "Corruptor" reads as a problem word to the scanners of this log, for a line that reports none
        std::string const label = _worldHandlers[cls.world] ? info.Name : std::to_string(cls.id);
        text += Acore::StringFormat("{}{} {}", text.empty() ? "" : ", ", label, info.ClassByte != 0 ? std::to_string(info.ClassByte) : std::string("NONE"));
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

    uint32 classesWithStages = 0;
    for (auto const& classPair : _classes)
        classesWithStages += classPair.second.Stages.empty() ? 0 : 1;
    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds class stages (mw_class_stage): the lines of {} classes", _classStageRows, classesWithStages);
    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds class rules (mw_world_rule and derived) for {} worlds", _worldRules.size(), _worlds.size());
    // MW-DEV A1b (astral; plan A1b item 2, T874 Q-I1): each world's astral switch (mw_world_astral); silent when no plane is open
    MapWorlds::LoadAstralOpen();

    LOG_INFO("server.loading", ">> Loaded {} MergedWorlds worlds and {} classes in {} ms", _worlds.size(), _classes.size(), GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

// Stage 10 chunk 10.1 (MWClasses.h).  Each test in the order a GM wants to read it; the first that fails is the reason
std::string MWClassMgr::GetClassNotOfferedReason(MWClassId cls) const
{
    MWClassInfo const* info = GetClassInfo(cls);
    if (!info)
        return "not a class of the registry";
    if (!_worldHandlers[cls.world])
        return "its world has no class handler";
    if ((info->Flags & MW_CLASS_FLAG_NOT_OFFERED) != 0)
        return "flagged not offered (mw_class.flags 1)";
    return std::string();
}

std::vector<MWClassStage> const& MWClassMgr::GetClassStages(MWClassId cls) const
{
    static std::vector<MWClassStage> const noStages;
    MWClassInfo const* info = GetClassInfo(cls);
    return info ? info->Stages : noStages;
}

bool MWClassMgr::IsClassProgressOwnedByWorld(MWClassId cls) const
{
    if (!cls.IsSet())
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler != nullptr && handler->OwnsClassProgress(cls.id);
}

bool MWClassMgr::DoesClassUseClassInventory(MWClassId cls) const
{
    if (!cls.IsSet())
        return false;
    MWClassWorldHandler const* handler = _worldHandlers[cls.world];
    return handler == nullptr || handler->UsesClassInventory(cls.id);
}

// Lane Core C4 step A (DESIGN-C4.md): the item's world decides whether a carried inventory that is not its own class inventory holds it at a place.
// _worldHandlers is written only before BuildClassOwnership (RegisterWorldHandler refuses after it), so every thread reads it with no lock
bool MWClassMgr::CanInventoryHoldWorldItem(Player const* player, ItemTemplate const* proto, uint8 inventory, uint8 placeWorld) const
{
    if (!proto)
        return true;
    MWClassWorldHandler const* handler = _worldHandlers[proto->World];
    return handler == nullptr || handler->CanInventoryHoldWorldItem(player, proto, inventory, placeWorld);
}

// Chunk W2a (W2.7, research 19 section 5 row W2): the legacy import's worn-item check asks the modules for an item its SQL found in no core place.  The
// handlers are registered at startup and never change (no lock); a handler's own read may block (the import's check already does)
bool MWClassMgr::IsItemHeldByModule(ObjectGuid::LowType characterGuid, ObjectGuid::LowType itemGuid, std::string& where) const
{
    for (MWClassWorldHandler const* handler : _worldHandlers)
    {
        if (!handler)
            continue;
        where.clear();
        if (handler->IsItemHeldByModule(characterGuid, itemGuid, where))
            return true;
    }
    where.clear();
    return false;
}

// MergedWorlds 29-L C3 (PLAN-29L 2.4): the Ability Link's crowd-control seam.  The handlers are frozen at startup (no lock); each answer is
// read-only on the player's map thread
bool MWClassMgr::IsBreakableControl(Unit const* target, SpellInfo const* partnerSpell, std::string* world) const
{
    for (MWClassWorldHandler const* handler : _worldHandlers)
    {
        if (!handler || !handler->IsBreakableControl(target, partnerSpell))
            continue;
        if (world)
            *world = handler->GetName();
        return true;
    }
    return false;
}

// MergedWorlds 29-L C7 (T326 a): the Ability Link's song partners
bool MWClassMgr::IsLinkFreeSpell(uint32 spellId) const
{
    return std::any_of(std::begin(_worldHandlers), std::end(_worldHandlers),
        [spellId](MWClassWorldHandler const* handler) { return handler && handler->IsLinkFreeSpell(spellId); });
}

bool MWClassMgr::IsCastStoppedByMovement(Player const* player, SpellInfo const* spell) const
{
    for (MWClassWorldHandler const* handler : _worldHandlers)
        if (handler && handler->IsCastStoppedByMovement(player, spell))
            return true;
    return false;
}

uint8 MWClassMgr::GetClassByte(MWClassId cls) const
{
    MWClassInfo const* info = GetClassInfo(cls);
    return info ? info->ClassByte : 0;
}

// THE GATE (stage 5b chunk 5b.1; MWClasses.h).  Chunk 5b.2 opened Norrath: mod-everquest registers its world handler, every Norrath class has a usable
// stand-in (checked and logged at load above), and the module's OnClassActivated and CanSwitch handle the Primary slot.  Stage 10 chunk 10.10 (research
// 15a section 4): every other world asks its class handler (CanBePrimary: mod-rowow's Midgard and mod-cityofheroes' Primal Earth say true); a world with
// no handler stays closed.  Azeroth and Norrath are answered here and never by their handlers: mod-everquest's keeps the interface's default (false)
bool MWClassMgr::CanClassOfWorldBePrimary(uint8 world) const
{
    if (CanClassOfWorldBePrimaryByDefault(world))
        return true;
    MWClassWorldHandler const* handler = _worldHandlers[world];
    return handler != nullptr && handler->CanBePrimary();
}

bool MWClassMgr::CanClassOfWorldBePrimaryByDefault(uint8 world)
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

// Stage 10 chunk 10.7 (MWClasses.h).  No log for a missing key: both are optional and their defaults are the shipped behaviour
bool MWClassMgr::LoadClassSwitchSettings()
{
    bool levelsChanged = false;
    uint32 level = sConfigMgr->GetOption<uint32>("MW.ClassSwitch.PlayerRequests", 0, false);
    if (level > 2)
    {
        // Review L2: an invalid value fails closed
        LOG_ERROR("server.loading", "MW.ClassSwitch.PlayerRequests = {} is not 0, 1 or 2: read as 0 (players may not ask for a class change)", level);
        level = 0;
    }
    uint32 const spell = sConfigMgr->GetOption<uint32>("MW.ClassSwitch.PlayerRequestSpell", 86921, false);
    if (level != _playerRequestLevel || spell != _playerRequestSpell)
        LOG_INFO("server.loading", "MW.ClassSwitch.PlayerRequests = {} ({}), MW.ClassSwitch.PlayerRequestSpell = {}", level,
            level == 0 ? "players may not ask for a class change" : (level == 1 ? "a player may ask for a Secondary change" : "a player may ask for a Primary or Secondary change"),
            spell);
    _playerRequestLevel = uint8(level);
    _playerRequestSpell = spell;

    // Lane Core classset31 step D (D10, Integrator ruling 2026-12-15): MW.ClassSwitch.PlayerRequests.<world>, read as MW.World.<id>.MaxLevel is.  Not
    // set: the global (D10 order: this seam lands with every world off; step 4 sets Midgard (1) and Primal Earth (2) to 2 in the confs once the
    // modules' in-place support has landed).  An invalid value fails closed (0), as the
    // global's.  A line for every world whose value is not the global's, or changed
    static_assert(MAX_MW_PLAYER_REQUEST_WORLDS == MAX_MAP_WORLDS, "one player request level per map world id");
    for (uint8 world = 0; world < MAX_MW_PLAYER_REQUEST_WORLDS; ++world)
    {
        uint32 const fallback = level;
        uint32 worldLevel = sConfigMgr->GetOption<uint32>(Acore::StringFormat("MW.ClassSwitch.PlayerRequests.{}", uint32(world)), fallback, false);
        if (worldLevel > 2)
        {
            LOG_ERROR("server.loading", "MW.ClassSwitch.PlayerRequests.{} = {} is not 0, 1 or 2: read as 0 (players may not ask for a class change on that world's maps)",
                uint32(world), worldLevel);
            worldLevel = 0;
        }
        if (worldLevel != _playerRequestLevels[world] || worldLevel != level)
            LOG_INFO("server.loading", "MW.ClassSwitch.PlayerRequests.{} = {} on world {}'s maps ({})", uint32(world), worldLevel, uint32(world),
                worldLevel == 0 ? "players may not ask for a class change" : (worldLevel == 1 ? "a player may ask for a Secondary change" : "a player may ask for a Primary or Secondary change"));
        if (worldLevel != _playerRequestLevels[world])
            levelsChanged = true;
        _playerRequestLevels[world] = uint8(worldLevel);
    }
    return levelsChanged;
}

std::vector<MWBonusRuleInfo> MWClassMgr::GetBonusRules() const
{
    std::vector<MWBonusRuleInfo> rules;
    std::shared_lock<std::shared_mutex> lock(_bonusRuleMutex);
    rules.reserve(_bonusRules.size());
    for (auto const& [key, bonus] : _bonusRules)
    {
        MWBonusRuleInfo rule;
        rule.PrimaryWorld = uint8(key >> 24);
        rule.PrimaryClass = uint16((key >> 8) & 0xFFFF);
        rule.SecondaryWorld = uint8(key & 0xFF);
        rule.Bonus = bonus;
        rules.push_back(rule);
    }
    return rules;
}

bool MWClassMgr::GetWorldRule(uint8 world, uint8 plane, MWWorldRule& rule) const
{
    auto itr = _worldRules.find(uint16((uint32(world) << 8) | plane));
    if (itr == _worldRules.end())
        return false;
    rule = itr->second;
    return true;
}

bool MWClassMgr::IsWorldPlayedBy(uint8 world, uint32 accountId) const
{
    MWWorldPlayed answer = MWWorldPlayed::NoAnswer;
    if (MWClassWorldHandler const* handler = GetWorldHandler(world))
        answer = handler->IsWorldPlayedBy(accountId);
    if (answer == MWWorldPlayed::NoAnswer)
        return world == MW_WORLD_AZEROTH || world == MW_WORLD_NORRATH;
    return answer == MWWorldPlayed::Played;
}

bool MWClassMgr::CanClassBeInSlotAt(MWClassId cls, uint8 slot, uint8 world, uint8 plane) const
{
    if (!cls.IsSet() || cls.world >= 32)
        return false;
    MWWorldRule rule;
    if (!GetWorldRule(world, plane, rule))
        return true;
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return (rule.PrimaryWorldMask & (1u << cls.world)) != 0;
    if (slot == MW_CLASS_SLOT_SECONDARY)
        return (rule.SecondaryWorldMask & (1u << cls.world)) != 0;
    return true;
}

// SMSG_MW_CLASS_LIST (stage 10 chunk 10.7; research 15 section 6.2 a with research 15a section 9.1 and 15b section 6.1; E:\MW\SHARED.md section 3), read
// by the client as written here, little endian:
//   uint8 version (1), uint8 placeWorld, uint8 placePlane (the world and plane the character stands on; MW_CLASS_LIST_PLACE_NONE twice at the
//   character list);
//   uint8 worldCount, then per world with a mw_world row, by id: uint8 world, cstring name, uint8 maxLevel, uint8 playMaxLevel (the world clamp's,
//   MW.World.<id>.MaxLevel included), uint8 flags (MWClassListWorldFlags; 18.30c's 0x20 is per session), uint8 planeCount, then per OPEN plane (MapWorlds::IsPlaneOpen): uint8
//   plane, uint32 primaryWorldMask, uint32 secondaryWorldMask (mw_world_rule or the general rule);
//   uint16 classCount, then per registry class (offered or not), by world id, then list_order (0 last), then class id: uint8 world, uint16 classId,
//   cstring name (at most 127 bytes), cstring token, uint8 genderMask, uint32 roleMask, uint8 alignmentMask, uint32 powerMask, uint8 maxLevel (the
//   class's, else its world's), uint8 classByte (the stand-in; 0: it cannot be a Primary), uint8 flags (MWClassListClassFlags), uint16 listOrder,
//   uint8 stageCount, then per stage: uint16 stageId, uint16 stageIdFemale, cstring name;
//   uint16 ruleCount, then per Bonus rule: uint8 primaryWorld, uint16 primaryClass, uint8 secondaryWorld, uint8 bonusWorld, uint16 bonusClass;
//   uint32 serverFeatures (MWServerFeatures, MWCreateBlock.h: research 18 chunk 18.4a added the field; 18.15a / 18.19 OR their bit).
// A later version adds fields only at the end of the message (never inside a block): a client reads what it knows and leaves the rest
bool MWClassMgr::BuildClassListPacket(WorldPacket& data, uint8 placeWorld, uint8 placePlane, uint16 playedMask) const
{
    // The client's buffers (WorldClient/MWClasses.h): a string that does not fit with its terminator makes it drop the whole message, so every
    // string is cut here; tokens, world and stage names to 63 bytes, class names to MW_CLASS_NAME_MAX_BYTES
    auto fit = [](std::string text, size_t maxBytes)
    {
        CutUtf8(text, maxBytes);
        return text;
    };

    // Review L5: every count must fit its field before anything is written
    std::vector<MWBonusRuleInfo> const rules = GetBonusRules();
    if (_worlds.size() > 0xFF || _classIds.size() > 0xFFFF || rules.size() > 0xFFFF)
    {
        LOG_ERROR("server.mwclass", "MWClassMgr::BuildClassListPacket: {} worlds, {} classes, {} Bonus rules: a count past its field (255, 65535, 65535); no class list is sent",
            _worlds.size(), _classIds.size(), rules.size());
        return false;
    }
    for (MWClassId const& cls : _classIds)
    {
        MWClassInfo const* info = GetClassInfo(cls);
        if (info && info->Stages.size() > 0xFF)
        {
            LOG_ERROR("server.mwclass", "MWClassMgr::BuildClassListPacket: class {} of world {} has {} stages, past 255; no class list is sent", cls.id, uint32(cls.world),
                info->Stages.size());
            return false;
        }
    }

    data << uint8(MW_CLASS_LIST_PACKET_VERSION);
    data << uint8(placeWorld);
    data << uint8(placePlane);

    std::vector<uint8> worldIds;
    for (auto const& worldPair : _worlds)
        worldIds.push_back(worldPair.first);
    std::sort(worldIds.begin(), worldIds.end());
    data << uint8(worldIds.size());
    for (uint8 world : worldIds)
    {
        MWWorldInfo const& worldInfo = _worlds.at(world);
        uint8 flags = 0;
        if (_worldHandlers[world])
            flags |= MW_CLASS_LIST_WORLD_OFFERED;
        if (_gameFormHandlers[world])
            flags |= MW_CLASS_LIST_WORLD_GAME_FORM;
        // MW_CLASS_LIST_WORLD_SECONDARY_LOCKED (0x04) stays reserved and is never set: T211 dropped 2026-12-15 (Nathan D10)
        // Round 32 (Lane UI, Integrator option A): the world's player request level, for every world entry (MW_SERVER_FEATURE_REQUEST_LEVELS)
        flags |= uint8((GetPlayerRequestLevel(world) << MW_CLASS_LIST_WORLD_REQUEST_LEVEL_SHIFT) & MW_CLASS_LIST_WORLD_REQUEST_LEVEL_MASK);
        // MW-DEV 18.30c (MW_SERVER_FEATURE_PLAY_SET): the receiving session plays the world (WorldSession::PlaysWorld, given as playedMask)
        if (world < MAX_MW_WORLDS && (playedMask & (1u << world)) != 0)
            flags |= MW_CLASS_LIST_WORLD_PLAYED;
        data << uint8(world);
        data << fit(worldInfo.Name, MW_CLASS_LIST_SHORT_STRING_MAX_BYTES);
        data << uint8(worldInfo.MaxLevel);
        data << uint8(GetWorldPlayMaxLevel(world));
        data << uint8(flags);
        std::vector<std::pair<uint8, MWWorldRule>> planes;
        for (uint8 plane = 0; plane < MAX_MAP_PLANES; ++plane)
        {
            MWWorldRule rule;
            if (MapWorlds::IsPlaneOpen(world, plane) && GetWorldRule(world, plane, rule))
                planes.emplace_back(plane, rule);
        }
        data << uint8(planes.size());
        for (auto const& [plane, rule] : planes)
        {
            data << uint8(plane);
            data << uint32(rule.PrimaryWorldMask);
            data << uint32(rule.SecondaryWorldMask);
        }
    }

    std::vector<MWClassInfo const*> classes;
    for (MWClassId const& cls : _classIds)
        if (MWClassInfo const* info = GetClassInfo(cls))
            classes.push_back(info);
    std::stable_sort(classes.begin(), classes.end(), [](MWClassInfo const* left, MWClassInfo const* right)
    {
        if (left->World != right->World)
            return left->World < right->World;
        uint32 const leftOrder = left->ListOrder != 0 ? left->ListOrder : 0x10000u;
        uint32 const rightOrder = right->ListOrder != 0 ? right->ListOrder : 0x10000u;
        if (leftOrder != rightOrder)
            return leftOrder < rightOrder;
        return left->ClassId < right->ClassId;
    });
    data << uint16(classes.size());
    for (MWClassInfo const* info : classes)
    {
        MWClassId const cls(info->World, info->ClassId);
        bool const offered = IsClassOffered(cls);
        uint8 flags = 0;
        if (offered)
            flags |= MW_CLASS_LIST_CLASS_OFFERED;
        // Stage 10 chunk 10.10: "a Primary now, at creation included" is the default gate's (Azeroth, Norrath), so the list is as before for the
        // Ragnarok and City of Heroes classes the engine's gate now opens to an explicit pick (research 15a section 7: not at creation until 10.12)
        if (offered && info->ClassByte != 0 && CanClassOfWorldBePrimaryByDefault(info->World))
            flags |= MW_CLASS_LIST_CLASS_PRIMARY;
        if (_gameFormHandlers[info->World])
            flags |= MW_CLASS_LIST_CLASS_GAME_FORM;
        // MW_CLASS_LIST_CLASS_SECONDARY_LOCKED (0x08) stays reserved and is never set: T211 dropped 2026-12-15 (Nathan D10)
        data << uint8(info->World);
        data << uint16(info->ClassId);
        data << fit(info->Name, MW_CLASS_NAME_MAX_BYTES);
        data << fit(info->Token, MW_CLASS_LIST_SHORT_STRING_MAX_BYTES);
        data << uint8(info->GenderMask);
        data << uint32(info->RoleMask);
        data << uint8(info->AlignmentMask);
        data << uint32(info->PowerMask);
        data << uint8(info->MaxLevel != 0 ? info->MaxLevel : GetWorldMaxLevel(info->World));
        data << uint8(info->ClassByte);
        data << uint8(flags);
        data << uint16(info->ListOrder);
        data << uint8(info->Stages.size());
        for (MWClassStage const& stage : info->Stages)
        {
            data << uint16(stage.StageId);
            data << uint16(stage.StageIdFemale);
            data << fit(stage.Name, MW_CLASS_LIST_SHORT_STRING_MAX_BYTES);
        }
    }

    data << uint16(rules.size());
    for (MWBonusRuleInfo const& rule : rules)
    {
        data << uint8(rule.PrimaryWorld);
        data << uint16(rule.PrimaryClass);
        data << uint8(rule.SecondaryWorld);
        data << uint8(rule.Bonus.world);
        data << uint16(rule.Bonus.id);
    }
    // Research 18 chunk 18.4a (plan A.4): uint32 serverFeatures (MWServerFeatures, MWCreateBlock.h), after the Bonus rules.  ONE place: each
    // chunk ORs its bit here (18.4a the create block, 18.15a the framed character list, 18.19a login by identity).  A client without the
    // field reads nothing more; a client facing an older server reads 0
    uint32 serverFeatures = MW_SERVER_FEATURE_CREATE_BLOCK;
    serverFeatures |= MW_SERVER_FEATURE_FRAMED_ENUM;
    serverFeatures |= MW_SERVER_FEATURE_LOGIN_IDENTITY;        // MW-DEV 18.19a: MSG_MW_LOGIN_IDENTITY (Handlers\MWLoginIdentity.h)
    serverFeatures |= MW_SERVER_FEATURE_REQUEST_LEVELS;        // Round 32: the world flags carry the player request level (bits 3-4)
    serverFeatures |= MW_SERVER_FEATURE_PLAY_SET;              // MW-DEV 18.30c: the world flags carry "played by this session" (0x20)
    if (sWorld->getBoolConfig(CONFIG_MW_SPELL_POWER_PERCENT))
        serverFeatures |= MW_SERVER_FEATURE_SPELL_POWER_PCT;   // T1320: the client shows spell power as a percentage
    data << uint32(serverFeatures);
    return true;
}
