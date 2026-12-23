/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef SCRIPT_OBJECT_PLAYER_SCRIPT_H_
#define SCRIPT_OBJECT_PLAYER_SCRIPT_H_

#include "ScriptObject.h"
#include "SharedDefines.h"
#include "DBCStructure.h"
#include "DatabaseEnvFwd.h"
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

// TODO to remove
#include "AchievementMgr.h"
#include "KillRewarder.h"

namespace Trainer
{
    enum class SpellState : uint8;
}

namespace WorldPackets::NPC
{
    class TrainerList;
}

struct WhoListWorldInfo; // MergedWorlds, WhoListCacheMgr.h
struct MWProgressionSummary; // MergedWorlds (CORE-QUEUE 8c), MWProgression.h
struct MWClassBook;          // MW-DEV 68a, MWClasses.h
struct MWCurrencyEntry; // MergedWorlds (MW-DEV 21.1), MWCurrencies.h
struct Position; // MergedWorlds (MW-DEV CORE-QUEUE 8k C1), OnPlayerBeforePetCommand
class CharacterCreateInfo; // MergedWorlds research 18 chunk 18.4a, CanCreateCharacterWithSections
struct PlayerDumpIdMaps; // MergedWorlds (O-295), PlayerDump.h, OnPlayerDumpLoaded
struct PlayerDumpIdSets; // MergedWorlds (O-295 Rev 3), PlayerDump.h, OnPlayerDumpCollectModuleIds
class WorldSession;
class MWEnumQueryHolder; // MergedWorlds (MW-DEV 18.15a), Handlers/MWCharEnum.h
class MWCharacterServiceStateHolder; // MergedWorlds (MW-DEV 18.27 1D), Handlers/MWCharacterService.h
struct MWStateSection;               // MergedWorlds (MW-DEV 18.27 1D), Handlers/MWCharacterService.h
struct MWOldWorldClasses;            // MergedWorlds (MW-DEV 18.27 old profiles), the same file
class WorldLocation; // MergedWorlds (MW-DEV 18.19b2), OnPlayerLoginIdentityLeft / OnPlayerLoginIdentitySeated
struct MWXPAward; // MergedWorlds (research 37, 37-E2), MWExperience.h, OnPlayerCanEarnClassShare
// MergedWorlds (MW-DEV 18.15a): the looks of a framed character list, guid low -> world -> the look bytes (opaque to the core; at most 65535)
using MWEnumLooks = std::unordered_map<uint32, std::map<uint8, std::vector<uint8>>>;

// MergedWorlds: the values of a character's row that a game identity form (mod-rowow's RO form) changes while it's on
struct PlayerSaveValues
{
    uint8 Level = 0;
    uint32 XP = 0;
    uint32 Money = 0;
    uint32 Health = 0;
    uint32 Powers[MAX_STOCK_POWERS] = { };     // The power1..7 columns: the stock seven only (MergedWorlds power extension)
    bool IsInventorySaved = true; // False for the money alone (Player::SaveGoldToDB outside SaveInventoryAndGoldToDB)
};

// MergedWorlds (T799): the ownXP OnPlayerGetOwnLevel passes in; a script that answers and leaves it so gives no own experience (the core keeps the
// Primary record's, and a new record starts at 0)
constexpr uint32 MW_OWN_XP_UNKNOWN = 0xFFFFFFFF;

enum PlayerHook
{
    PLAYERHOOK_ON_PLAYER_JUST_DIED,
    PLAYERHOOK_ON_CALCULATE_TALENTS_POINTS,
    PLAYERHOOK_ON_PLAYER_RELEASED_GHOST,
    PLAYERHOOK_ON_SEND_INITIAL_PACKETS_BEFORE_ADD_TO_MAP,
    PLAYERHOOK_ON_BATTLEGROUND_DESERTION,
    PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
    PLAYERHOOK_ON_PVP_KILL,
    PLAYERHOOK_ON_PLAYER_PVP_FLAG_CHANGE,
    PLAYERHOOK_ON_CREATURE_KILL,
    PLAYERHOOK_ON_CREATURE_KILLED_BY_PET,
    PLAYERHOOK_ON_PLAYER_KILLED_BY_CREATURE,
    PLAYERHOOK_ON_CREATURE_KILL_CREDIT,
    PLAYERHOOK_ON_LEVEL_CHANGED,
    PLAYERHOOK_ON_FREE_TALENT_POINTS_CHANGED,
    PLAYERHOOK_ON_TALENTS_RESET,
    PLAYERHOOK_CAN_LEARN_TALENT,
    PLAYERHOOK_ON_AFTER_SPEC_SLOT_CHANGED,
    PLAYERHOOK_ON_BEFORE_UPDATE,
    PLAYERHOOK_ON_UPDATE,
    PLAYERHOOK_ON_AFTER_UPDATE,
    PLAYERHOOK_ON_MONEY_CHANGED,
    PLAYERHOOK_ON_BEFORE_LOOT_MONEY,
    PLAYERHOOK_ON_BEFORE_SEND_LOOT,
    PLAYERHOOK_ON_GIVE_EXP,
    PLAYERHOOK_ON_REPUTATION_CHANGE,
    PLAYERHOOK_ON_REPUTATION_RANK_CHANGE,
    PLAYERHOOK_ON_LEARN_SPELL,
    PLAYERHOOK_ON_FORGOT_SPELL,
    PLAYERHOOK_ON_DUEL_REQUEST,
    PLAYERHOOK_ON_DUEL_START,
    PLAYERHOOK_ON_DUEL_END,
    PLAYERHOOK_ON_BEFORE_SEND_CHAT_MESSAGE,
    PLAYERHOOK_ON_EMOTE,
    PLAYERHOOK_ON_TEXT_EMOTE,
    PLAYERHOOK_ON_SPELL_CAST,
    PLAYERHOOK_ON_LOAD_FROM_DB,
    PLAYERHOOK_ON_LOGIN,
    PLAYERHOOK_ON_BEFORE_LOGOUT,
    PLAYERHOOK_ON_LOGOUT,
    PLAYERHOOK_CAN_MARK_ACCOUNT_OFFLINE,
    PLAYERHOOK_ON_CREATE,
    PLAYERHOOK_ON_CHAR_FACTION_OR_RACE_CHANGE,
    PLAYERHOOK_ON_CHAR_ENUM,
    PLAYERHOOK_ON_CHAR_CUSTOMIZE,
    PLAYERHOOK_ON_DELETE,
    PLAYERHOOK_ON_FAILED_DELETE,
    PLAYERHOOK_ON_SAVE,
    PLAYERHOOK_ON_BIND_TO_INSTANCE,
    PLAYERHOOK_ON_UPDATE_ZONE,
    PLAYERHOOK_ON_UPDATE_AREA,
    PLAYERHOOK_ON_MAP_CHANGED,
    PLAYERHOOK_ON_BEFORE_TELEPORT,
    PLAYERHOOK_ON_UPDATE_FACTION,
    PLAYERHOOK_ON_ADD_TO_BATTLEGROUND,
    PLAYERHOOK_ON_QUEUE_RANDOM_DUNGEON,
    PLAYERHOOK_ON_REMOVE_FROM_BATTLEGROUND,
    PLAYERHOOK_ON_ACHI_COMPLETE,
    PLAYERHOOK_ON_BEFORE_ACHI_COMPLETE,
    PLAYERHOOK_ON_CRITERIA_PROGRESS,
    PLAYERHOOK_ON_BEFORE_CRITERIA_PROGRESS,
    PLAYERHOOK_ON_ACHI_SAVE,
    PLAYERHOOK_ON_CRITERIA_SAVE,
    PLAYERHOOK_ON_GOSSIP_SELECT,
    PLAYERHOOK_ON_GOSSIP_SELECT_CODE,
    PLAYERHOOK_ON_BEING_CHARMED,
    PLAYERHOOK_ON_AFTER_SET_VISIBLE_ITEM_SLOT,
    PLAYERHOOK_ON_AFTER_MOVE_ITEM_FROM_INVENTORY,
    PLAYERHOOK_ON_AFTER_MOVE_ITEM_TO_INVENTORY,
    PLAYERHOOK_ON_EQUIP,
    PLAYERHOOK_ON_UNEQUIP_ITEM,
    PLAYERHOOK_ON_PLAYER_JOIN_BG,
    PLAYERHOOK_ON_PLAYER_JOIN_ARENA,
    PLAYERHOOK_GET_CUSTOM_GET_ARENA_TEAM_ID,
    PLAYERHOOK_GET_CUSTOM_ARENA_PERSONAL_RATING,
    PLAYERHOOK_ON_GET_MAX_PERSONAL_ARENA_RATING_REQUIREMENT,
    PLAYERHOOK_ON_LOOT_ITEM,
    PLAYERHOOK_ON_BEFORE_FILL_QUEST_LOOT_ITEM,
    PLAYERHOOK_ON_STORE_NEW_ITEM,
    PLAYERHOOK_ON_CREATE_ITEM,
    PLAYERHOOK_ON_QUEST_REWARD_ITEM,
    PLAYERHOOK_CAN_PLACE_AUCTION_BID,
    PLAYERHOOK_ON_GROUP_ROLL_REWARD_ITEM,
    PLAYERHOOK_ON_BEFORE_OPEN_ITEM,
    PLAYERHOOK_ON_BEFORE_QUEST_COMPLETE,
    PLAYERHOOK_ON_QUEST_COMPUTE_EXP,
    PLAYERHOOK_ON_BEFORE_DURABILITY_REPAIR,
    PLAYERHOOK_ON_BEFORE_BUY_ITEM_FROM_VENDOR,
    PLAYERHOOK_ON_BEFORE_STORE_OR_EQUIP_NEW_ITEM,
    PLAYERHOOK_ON_AFTER_STORE_OR_EQUIP_NEW_ITEM,
    PLAYERHOOK_ON_AFTER_UPDATE_MAX_POWER,
    PLAYERHOOK_ON_AFTER_UPDATE_MAX_HEALTH,
    PLAYERHOOK_ON_BEFORE_UPDATE_ATTACK_POWER_AND_DAMAGE,
    PLAYERHOOK_ON_AFTER_UPDATE_ATTACK_POWER_AND_DAMAGE,
    PLAYERHOOK_ON_BEFORE_INIT_TALENT_FOR_LEVEL,
    PLAYERHOOK_ON_FIRST_LOGIN,
    PLAYERHOOK_ON_SET_MAX_LEVEL,
    PLAYERHOOK_CAN_JOIN_IN_BATTLEGROUND_QUEUE,
    PLAYERHOOK_SHOULD_BE_REWARDED_WITH_MONEY_INSTEAD_OF_EXP,
    PLAYERHOOK_ON_BEFORE_TEMP_SUMMON_INIT_STATS,
    PLAYERHOOK_ON_BEFORE_GUARDIAN_INIT_STATS_FOR_LEVEL,
    PLAYERHOOK_ON_AFTER_GUARDIAN_INIT_STATS_FOR_LEVEL,
    PLAYERHOOK_ON_BEFORE_LOAD_PET_FROM_DB,
    PLAYERHOOK_CAN_JOIN_IN_ARENA_QUEUE,
    PLAYERHOOK_CAN_BATTLEFIELD_PORT,
    PLAYERHOOK_CAN_GROUP_INVITE,
    PLAYERHOOK_CAN_GROUP_ACCEPT,
    PLAYERHOOK_CAN_SELL_ITEM,
    PLAYERHOOK_CAN_SEND_MAIL,
    PLAYERHOOK_PETITION_BUY,
    PLAYERHOOK_PETITION_SHOW_LIST,
    PLAYERHOOK_ON_BEFORE_PETITION_SIGN,
    PLAYERHOOK_ON_REWARD_KILL_REWARDER,
    PLAYERHOOK_CAN_GIVE_MAIL_REWARD_AT_GIVE_LEVEL,
    PLAYERHOOK_ON_DELETE_FROM_DB,
    PLAYERHOOK_CAN_REPOP_AT_GRAVEYARD,
    PLAYERHOOK_ON_PLAYER_IS_CLASS,
    PLAYERHOOK_ON_GET_MAX_SKILL_VALUE,
    PLAYERHOOK_ON_PLAYER_HAS_ACTIVE_POWER_TYPE,
    PLAYERHOOK_ON_UPDATE_GATHERING_SKILL,
    PLAYERHOOK_ON_UPDATE_CRAFTING_SKILL,
    PLAYERHOOK_ON_UPDATE_FISHING_SKILL,
    PLAYERHOOK_CAN_AREA_EXPLORE_AND_OUTDOOR,
    PLAYERHOOK_ON_VICTIM_REWARD_BEFORE,
    PLAYERHOOK_ON_VICTIM_REWARD_AFTER,
    PLAYERHOOK_ON_CUSTOM_SCALING_STAT_VALUE_BEFORE,
    PLAYERHOOK_ON_CUSTOM_SCALING_STAT_VALUE,
    PLAYERHOOK_ON_APPLY_ITEM_MODS_BEFORE,
    PLAYERHOOK_ON_APPLY_ENCHANTMENT_ITEM_MODS_BEFORE,
    PLAYERHOOK_ON_APPLY_WEAPON_DAMAGE,
    PLAYERHOOK_CAN_ARMOR_DAMAGE_MODIFIER,
    PLAYERHOOK_ON_GET_FERAL_AP_BONUS,
    PLAYERHOOK_CAN_APPLY_WEAPON_DEPENDENT_AURA_DAMAGE_MOD,
    PLAYERHOOK_CAN_APPLY_EQUIP_SPELL,
    PLAYERHOOK_CAN_APPLY_EQUIP_SPELLS_ITEM_SET,
    PLAYERHOOK_CAN_CAST_ITEM_COMBAT_SPELL,
    PLAYERHOOK_CAN_CAST_ITEM_USE_SPELL,
    PLAYERHOOK_ON_APPLY_AMMO_BONUSES,
    PLAYERHOOK_CAN_EQUIP_ITEM,
    PLAYERHOOK_CAN_UNEQUIP_ITEM,
    PLAYERHOOK_CAN_USE_ITEM,
    PLAYERHOOK_CAN_SAVE_EQUIP_NEW_ITEM,
    PLAYERHOOK_CAN_APPLY_ENCHANTMENT,
    PLAYERHOOK_PASSED_QUEST_KILLED_MONSTER_CREDIT,
    PLAYERHOOK_CHECK_ITEM_IN_SLOT_AT_LOAD_INVENTORY,
    PLAYERHOOK_NOT_AVOID_SATISFY,
    PLAYERHOOK_NOT_VISIBLE_GLOBALLY_FOR,
    PLAYERHOOK_ON_GET_ARENA_PERSONAL_RATING,
    PLAYERHOOK_ON_GET_ARENA_TEAM_ID,
    PLAYERHOOK_ON_IS_FFA_PVP,
    PLAYERHOOK_ON_FFA_PVP_STATE_UPDATE,
    PLAYERHOOK_ON_IS_PVP,
    PLAYERHOOK_ON_GET_MAX_SKILL_VALUE_FOR_LEVEL,
    PLAYERHOOK_NOT_SET_ARENA_TEAM_INFO_FIELD,
    PLAYERHOOK_CAN_JOIN_LFG,
    PLAYERHOOK_CAN_ENTER_MAP,
    PLAYERHOOK_CAN_INIT_TRADE,
    PLAYERHOOK_CAN_SET_TRADE_ITEM,
    PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY,
    PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY_DETECT,
    PLAYERHOOK_ON_PLAYER_RESURRECT,
    PLAYERHOOK_ON_BEFORE_CHOOSE_GRAVEYARD,
    PLAYERHOOK_CAN_PLAYER_USE_CHAT,
    PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
    PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT,
    PLAYERHOOK_CAN_PLAYER_USE_GUILD_CHAT,
    PLAYERHOOK_CAN_PLAYER_USE_CHANNEL_CHAT,
    PLAYERHOOK_ON_PLAYER_LEARN_TALENTS,
    PLAYERHOOK_ON_PLAYER_ENTER_COMBAT,
    PLAYERHOOK_ON_PLAYER_LEAVE_COMBAT,
    PLAYERHOOK_ON_QUEST_ABANDON,
    PLAYERHOOK_ON_PLAYER_QUEST_ACCEPT,
    PLAYERHOOK_ON_GET_QUEST_RATE,
    PLAYERHOOK_ON_CAN_PLAYER_FLY_IN_ZONE,
    PLAYERHOOK_ANTICHEAT_SET_CAN_FLY_BY_SERVER,
    PLAYERHOOK_ANTICHEAT_SET_UNDER_ACK_MOUNT,
    PLAYERHOOK_ANTICHEAT_SET_ROOT_ACK_UPD,
    PLAYERHOOK_ANTICHEAT_SET_JUMPING_BY_OPCODE,
    PLAYERHOOK_ANTICHEAT_UPDATE_MOVEMENT_INFO,
    PLAYERHOOK_ANTICHEAT_HANDLE_DOUBLE_JUMP,
    PLAYERHOOK_ANTICHEAT_CHECK_MOVEMENT_INFO,
    PLAYERHOOK_CAN_SEND_ERROR_ALREADY_LOOTED,
    PLAYERHOOK_ON_AFTER_CREATURE_LOOT,
    PLAYERHOOK_ON_AFTER_CREATURE_LOOT_MONEY,
    PLAYERHOOK_ON_CAN_UPDATE_SKILL,
    PLAYERHOOK_ON_BEFORE_UPDATE_SKILL,
    PLAYERHOOK_ON_UPDATE_SKILL,
    PLAYERHOOK_ON_SET_SKILL,
    PLAYERHOOK_CAN_RESURRECT,
    PLAYERHOOK_ON_CAN_GIVE_LEVEL,
    PLAYERHOOK_ON_SEND_LIST_INVENTORY,
    PLAYERHOOK_ON_GIVE_REPUTATION,
    PLAYERHOOK_ON_GET_REPUTATION_PRICE_DISCOUNT,
    PLAYERHOOK_ON_LEARN_TAXI_NODE,
    PLAYERHOOK_ON_BEFORE_GET_LEVEL_FOR_XP_GAIN,
    PLAYERHOOK_ON_AFTER_TAKE_ITEM_FROM_MAIL,
    PLAYERHOOK_CAN_LEARN_SPELL,
    PLAYERHOOK_ON_BEFORE_RECEIVE_SPELL_LIST_FROM_TRAINER,
    PLAYERHOOK_ON_GET_TRAINER_SPELL_STATE,
    PLAYERHOOK_ON_AFTER_TRAIN_SPELL,
    PLAYERHOOK_ON_BEFORE_GET_CONTENT_LEVELS_FOR_XP_GAIN,
    PLAYERHOOK_ON_SAVE_CHARACTER_VALUES, // MergedWorlds
    PLAYERHOOK_CAN_LOSE_DURABILITY, // MergedWorlds
    PLAYERHOOK_CAN_REGENERATE, // MergedWorlds
    PLAYERHOOK_ON_BEFORE_AUTO_ATTACK, // MergedWorlds
    PLAYERHOOK_CAN_TAKE_FALL_DAMAGE, // MergedWorlds
    PLAYERHOOK_CAN_BANK_ITEM, // MergedWorlds
    PLAYERHOOK_CAN_BUY_BANK_SLOT, // MergedWorlds
    PLAYERHOOK_ON_BANK_CURRENCY_TEXT, // MergedWorlds
    PLAYERHOOK_CAN_GUILD_BANK_ITEM, // MergedWorlds
    PLAYERHOOK_SELL_ITEM_MONEY, // MergedWorlds
    PLAYERHOOK_MAIL_POSTAGE, // MergedWorlds
    PLAYERHOOK_CAN_BUYBACK_ITEM, // MergedWorlds
    PLAYERHOOK_CAN_USE_CLASS_ABILITIES, // MergedWorlds
    PLAYERHOOK_CAN_AUTO_RELEASE, // MergedWorlds
    PLAYERHOOK_ON_CREATURE_INTERACTION_REACH, // MergedWorlds
    PLAYERHOOK_ON_GET_VENDOR_ITEM_BUY_PRICE, // MergedWorlds vendor prices
    PLAYERHOOK_ON_GET_VENDOR_ITEM_SELL_PRICE,
    PLAYERHOOK_ON_WHO_LIST_INFO, // MergedWorlds
    PLAYERHOOK_ON_GET_VENDOR_ITEM_PRICE, // MergedWorlds
    PLAYERHOOK_ON_GET_DESTINATION_INSTANCE_ID, // MergedWorlds
    PLAYERHOOK_ON_CLASS_SET_CHANGED, // MergedWorlds class system
    PLAYERHOOK_ON_CLASS_SPELLS_CHANGED, // MergedWorlds class system (stage 6 chunk 6.2: E:\MW\SHARED.md sections 7 and 11)
    PLAYERHOOK_ON_GIVE_XP_TO_PROGRESSION, // MergedWorlds (research 34, 34-A1; E:\MW\SHARED.md: EverQuest Alternate Advancement)
    PLAYERHOOK_ON_BEFORE_LOAD_ACTIONS, // MergedWorlds (research 34, 34-A1)
    PLAYERHOOK_ON_PROGRESSION_PACKET, // MergedWorlds (research 34, 34-A1)
    PLAYERHOOK_ON_PROGRESSION_SUMMARY, // MergedWorlds (research 35 D1821, CORE-QUEUE 8c)
    PLAYERHOOK_ON_BEFORE_PET_COMMAND, // MergedWorlds (MW-DEV CORE-QUEUE 8k C1; E:\MW\SHARED.md section 11: module guardians)
    PLAYERHOOK_CAN_CREATE_CHARACTER_WITH_SECTIONS, // MergedWorlds research 18 chunk 18.4a (E:\MW\SHARED.md: Character create block)
    PLAYERHOOK_ON_CREATE_SAVE,                     // MergedWorlds research 18 chunk 18.4a
    PLAYERHOOK_ON_CHAR_ENUM_LOOKS_QUERY, // MergedWorlds (MW-DEV 18.15a: the framed character list, phase 1)
    PLAYERHOOK_ON_CHAR_ENUM_LOOKS, // MergedWorlds (MW-DEV 18.15a: the framed character list, phase 2)
    PLAYERHOOK_ON_GET_OWN_LEVEL, // MergedWorlds (T799; E:\MW\SHARED.md: a borrowed unit level)
    PLAYERHOOK_ON_DUMP_ALLOCATE_MODULE_ID,         // MergedWorlds (O-295; E:\MW\SHARED.md: Player dump module ids)
    PLAYERHOOK_ON_DUMP_LOADED,                     // MergedWorlds (O-295)
    PLAYERHOOK_ON_DUMP_COLLECT_MODULE_IDS,         // MergedWorlds (O-295 Rev 3)
    PLAYERHOOK_CAN_HOLD_OFFHAND_WEAPON, // MergedWorlds (MW-DEV R8a-4, W5: an off hand weapon without Dual Wield)
    PLAYERHOOK_ON_LOGIN_IDENTITY_LEFT, // MergedWorlds (MW-DEV 18.19b2: login by world identity, the saved world left)
    PLAYERHOOK_ON_LOGIN_IDENTITY_SEATED, // MergedWorlds (MW-DEV 18.19b2: login by world identity, seated)
    PLAYERHOOK_CAN_EARN_CLASS_SHARE, // MergedWorlds (research 37, 37-E2; E:\MW\SHARED.md: cross-world experience)
    PLAYERHOOK_CAN_USE_EXPERIENCE_AT_MAX, // MergedWorlds (research 37, 37-E2, O-315 T957/T958; E:\MW\SHARED.md: cross-world experience)
    PLAYERHOOK_ON_META_BONUS_CHANGED, // MergedWorlds (research 30 D1322, 30-M3a-core; E:\MW\SHARED.md: Meta progression core)
    PLAYERHOOK_CAN_HOLD_OFFHAND_WITH_MAINHAND, // MergedWorlds (MW-DEV4 S8, Lane RO; Lane Core review): an off hand item with a one-hand Polearm/Staff/Fishing Pole main hand
    PLAYERHOOK_GET_VIEWER_LOOK_WORLD, // MergedWorlds (MW-DEV 66e-1, 66e design Rev 2a; E:\MW\SHARED.md: Core transmog reservations): the per-viewer look world
    PLAYERHOOK_ON_BUILD_CLASS_BOOK, // MergedWorlds (MW-DEV 68a; E:\MW\SHARED.md section 11): SMSG_MW_CLASS_BOOK's module part (68b: mod-rowow)
    PLAYERHOOK_ON_COLLECT_WORLD_CURRENCIES, // MergedWorlds (MW-DEV 21.1, research 21 D904; E:\MW\SHARED.md: the currency list 0x558)
    PLAYERHOOK_CAN_MW_CHARACTER_SERVICE, // MergedWorlds (MW-DEV 18.27 1A; E:\MW\SHARED.md: the character service hooks): a Full reset's module checks
    PLAYERHOOK_ON_MW_CHARACTER_SERVICE,  // MergedWorlds (MW-DEV 18.27 1A): a Full reset's module rows, in its transaction
    PLAYERHOOK_ON_MW_CHARACTER_SERVICE_STATE_QUERY, // MergedWorlds (MW-DEV 18.27 1D): a module's statements for op 0's read
    PLAYERHOOK_ON_MW_CHARACTER_SERVICE_STATE,       // MergedWorlds (MW-DEV 18.27 1D): a module's state section in op 0's answer
    PLAYERHOOK_ON_MW_CHARACTER_SERVICE_OLD_CLASSES, // MergedWorlds (MW-DEV 18.27 old profiles): a world's classes from before the class system, for op 0
    PLAYERHOOK_CAN_MW_CHARACTER_SERVICE_WITH_STATE, // MergedWorlds (MW-DEV 18.27b): op 1's module check with the stored state
    PLAYERHOOK_ON_MW_CHARACTER_SERVICE_WITH_STATE,  // MergedWorlds (MW-DEV 18.27b): op 1's module rows with the stored state, in its transaction
    PLAYERHOOK_ON_MW_CHARACTER_LIST_SENT,           // MergedWorlds (MW-DEV T1316): after a session's character list and class list
    PLAYERHOOK_ON_MW_WORN_ITEM_MARKS_CHANGED,       // MergedWorlds (T1330): worn items fell asleep or woke
    PLAYERHOOK_END
};

class PlayerScript : public ScriptObject
{
protected:
    PlayerScript(char const* name, std::vector<uint16> enabledHooks = std::vector<uint16>());

public:
    // Called when a player dies
    virtual void OnPlayerJustDied(Player* /*player*/) { }

    // Called player talent points are calculated
    virtual void OnPlayerCalculateTalentsPoints(Player const* /*player*/, uint32& /*talentPointsForLevel*/) { }

    // Called when clicking the release button
    virtual void OnPlayerReleasedGhost(Player* /*player*/) { }

    // Called on Send Initial Packets Before Add To Map
    virtual void OnPlayerSendInitialPacketsBeforeAddToMap(Player* /*player*/, WorldPacket& /*data*/) {}

    // Called when a player does a desertion action (see BattlegroundDesertionType)
    virtual void OnPlayerBattlegroundDesertion(Player* /*player*/, BattlegroundDesertionType const /*desertionType*/) { }

    // Called when a player completes a quest
    virtual void OnPlayerCompleteQuest(Player* /*player*/, Quest const* /*quest_id*/) { }

    // Called when a player kills another player
    virtual void OnPlayerPVPKill(Player* /*killer*/, Player* /*killed*/) { }

    // Called when a player toggles pvp
    virtual void OnPlayerPVPFlagChange(Player* /*player*/, bool /*state*/) { }

    // Called when a player kills a creature
    virtual void OnPlayerCreatureKill(Player* /*killer*/, Creature* /*killed*/) { }

    // Called when a player's pet kills a creature
    virtual void OnPlayerCreatureKilledByPet(Player* /*PetOwner*/, Creature* /*killed*/) { }

    // Called when a player is killed by a creature
    virtual void OnPlayerKilledByCreature(Creature* /*killer*/, Player* /*killed*/) { }

    // Called when a creature dies and a player gets the kill credit (the killer's owner or the loot recipient).
    // Unlike OnPlayerCreatureKill this also fires for kills by pets, totems and for tapped creatures.
    virtual void OnPlayerCreatureKillCredit(Player* /*player*/, Creature* /*killed*/) { }

    // Called when a player's level changes (right after the level is applied)
    virtual void OnPlayerLevelChanged(Player* /*player*/, uint8 /*oldlevel*/) { }

    // Called when a player's free talent points change (right before the change is applied)
    virtual void OnPlayerFreeTalentPointsChanged(Player* /*player*/, uint32 /*points*/) { }

    // Called when a player's talent points are reset (right before the reset is done)
    virtual void OnPlayerTalentsReset(Player* /*player*/, bool /*noCost*/) { }

    // Called when a player attempts to put a point in a talent.
    virtual bool OnPlayerCanLearnTalent(Player* /*player*/, TalentEntry const* /*talent*/, uint32 /*rank*/) { return true; }

    // Called after a player switches specs using the dual spec system
    virtual void OnPlayerAfterSpecSlotChanged(Player* /*player*/, uint8 /*newSlot*/) { }

    // Called for player::update
    virtual void OnPlayerBeforeUpdate(Player* /*player*/, uint32 /*p_time*/) { }
    virtual void OnPlayerAfterUpdate(Player* /*player*/, uint32 /*p_time*/) { }
    virtual void OnPlayerUpdate(Player* /*player*/, uint32 /*p_time*/) { }

    // Called when a player's money is modified (before the modification is done)
    virtual void OnPlayerMoneyChanged(Player* /*player*/, int32& /*amount*/) { }

    // Called before looted money is added to a player
    virtual void OnPlayerBeforeLootMoney(Player* /*player*/, Loot* /*loot*/) {}

    // Called before loot is sent to a player
    virtual void OnPlayerBeforeSendLoot(Player* /*player*/, ObjectGuid /*lootGuid*/, Loot* /*loot*/) { }

    // Called when a player gains XP (before anything is given)
    virtual void OnPlayerGiveXP(Player* /*player*/, uint32& /*amount*/, Unit* /*victim*/, uint8 /*xpSource*/) { }

    // Called when a player's reputation changes (before it is actually changed)
    virtual bool OnPlayerReputationChange(Player* /*player*/, uint32 /*factionID*/, int32& /*standing*/, bool /*incremental*/) { return true; }

    // Called when a player's reputation rank changes (before it is actually changed)
    virtual void OnPlayerReputationRankChange(Player* /*player*/, uint32 /*factionID*/, ReputationRank /*newRank*/, ReputationRank /*olRank*/, bool /*increased*/) { }

    // Called when a player gains Reputation (before anything is given)
    virtual void OnPlayerGiveReputation(Player* /*player*/, int32 /*factionID*/, float& /*amount*/, ReputationSource /*repSource*/) { }

    // Called when a player learned new spell
    virtual void OnPlayerLearnSpell(Player* /*player*/, uint32 /*spellID*/) {}

    // Called when a player forgot spell
    virtual void OnPlayerForgotSpell(Player* /*player*/, uint32 /*spellID*/) {}

    // Called when a duel is requested
    virtual void OnPlayerDuelRequest(Player* /*target*/, Player* /*challenger*/) { }

    // Called when a duel starts (after 3s countdown)
    virtual void OnPlayerDuelStart(Player* /*player1*/, Player* /*player2*/) { }

    // Called when a duel ends
    virtual void OnPlayerDuelEnd(Player* /*winner*/, Player* /*loser*/, DuelCompleteType /*type*/) { }

    // The following methods are called when a player sends a chat message.
    virtual void OnPlayerBeforeSendChatMessage(Player* /*player*/, uint32& /*type*/, uint32& /*lang*/, std::string& /*msg*/) { }

    // Both of the below are called on emote opcodes.
    virtual void OnPlayerEmote(Player* /*player*/, uint32 /*emote*/) { }

    virtual void OnPlayerTextEmote(Player* /*player*/, uint32 /*textEmote*/, uint32 /*emoteNum*/, ObjectGuid /*guid*/) { }

    // Called in Spell::Cast.
    virtual void OnPlayerSpellCast(Player* /*player*/, Spell* /*spell*/, bool /*skipCheck*/) { }

    // Called during data loading
    virtual void OnPlayerLoadFromDB(Player* /*player*/) { };

    // Called when a player logs in.
    virtual void OnPlayerLogin(Player* /*player*/) { }

    // Called before the player is logged out
    virtual void OnPlayerBeforeLogout(Player* /*player*/) { }

    // Called when a player logs out.
    virtual void OnPlayerLogout(Player* /*player*/) { }

    // Called before every character of the account is marked offline on logout.
    // Return false to keep the core from doing so, e.g. when a script holds several characters of one account online.
    [[nodiscard]] virtual bool OnPlayerCanMarkAccountOffline(ObjectGuid /*guid*/, uint32 /*accountId*/) { return true; }

    // Called when a player is created.
    virtual void OnPlayerCreate(Player* /*player*/) { }

    // Called once a character's faction or race change has been written, with whatever the client added to the end of the packet.  The character isn't in the world.
    virtual void OnPlayerCharFactionOrRaceChange(ObjectGuid /*guid*/, bool /*factionChange*/, std::vector<uint8> const& /*modData*/) { }

    // Called with a finished character list packet and the characters in it, so a module can add to the end of the packet
    virtual void OnPlayerCharEnum(std::vector<ObjectGuid> const& /*guids*/, WorldPacket& /*data*/) { }

    // MergedWorlds (MW-DEV 18.15a, research 18 chunk 18.15; E:\MW\SHARED.md section 11): the framed character list, sent only to a client that
    // announced it (CMSG_CHAR_ENUM body MW_ENUM_ANNOUNCE_MAGIC).  Phase 1, before the reads run: add this module's prepared statements (by
    // holder.GetAccountId(), joined to characters.account) with holder.AddModuleQuery(yourWorld, tag, stmt).  World thread
    virtual void OnPlayerCharEnumLooksQuery(MWEnumQueryHolder& /*holder*/) { }
    // Phase 2, on the world thread once the reads are back: read them with holder.GetModuleResult(yourWorld, tag) and write looks[guidLow][yourWorld]
    // for the characters of guids (never another world's entry).  The core frames each look (u16 length) and never reads it; a look over 65535
    // bytes, or one for a world the character has no listed identity of, is dropped.  OnPlayerCharEnum still runs for the same list (its bytes
    // ride in the block's legacy field)
    virtual void OnPlayerCharEnumLooks(MWEnumQueryHolder const& /*holder*/, std::vector<ObjectGuid> const& /*guids*/, MWEnumLooks& /*looks*/) { }

    // MergedWorlds (MW-DEV 18.19b2, research 18 chunk 18.19, PLAN s1815 Rev 1 S7/S10; E:\MW\SHARED.md section 11): login by world identity.
    // OnPlayerLoginIdentityLeft: once per login that moves the character to another world (not a plain login, not the saved world's
    // Azeroth/Norrath sibling), in Player::LoadFromDB right after OnPlayerLoadFromDB (the module's own data is loaded; the character is not in a
    // map yet, its class set is still the saved world's).  savedSpot is S*, where a plain login would have entered (a battleground's entry point,
    // a flight's last node, else the saved position); set the module's return / last position from it, as OnPlayerBeforeTeleport does.  World thread
    virtual void OnPlayerLoginIdentityLeft(Player* /*player*/, uint8 /*savedWorld*/, WorldLocation const& /*savedSpot*/, uint8 /*newWorld*/) { }
    // OnPlayerLoginIdentitySeated: once, when the identity login is settled (the set fits the place entered and the login ward is off), in the
    // world, on the player's map thread.  spot holds the current position; a module may change it to the seated character's own spot in that
    // world.  A valid spot of the same world more than 5 yards away (or on another map of it) is taken by a teleport (the corrective teleport,
    // D558).  Never called when the login was sent back to the saved spot
    virtual void OnPlayerLoginIdentitySeated(Player* /*player*/, uint8 /*world*/, WorldLocation& /*spot*/) { }

    // Called once a paid appearance change has been committed, before the client hears of it, with the gender before and after.  The character isn't in the world.
    virtual void OnPlayerCharCustomize(ObjectGuid /*guid*/, uint8 /*oldGender*/, uint8 /*newGender*/) { }

    // Called when a player is deleted.
    virtual void OnPlayerDelete(ObjectGuid /*guid*/, uint32 /*accountId*/) { }

    // Called when a player delete failed.
    virtual void OnPlayerFailedDelete(ObjectGuid /*guid*/, uint32 /*accountId*/) { }

    // Called when a player is about to be saved.
    virtual void OnPlayerSave(Player* /*player*/) { }

    // Called when a player is bound to an instance
    virtual void OnPlayerBindToInstance(Player* /*player*/, Difficulty /*difficulty*/, uint32 /*mapId*/, bool /*permanent*/) { }

    // Called when a player switches to a new zone
    virtual void OnPlayerUpdateZone(Player* /*player*/, uint32 /*newZone*/, uint32 /*newArea*/) { }

    // Called when a player switches to a new area (more accurate than UpdateZone)
    virtual void OnPlayerUpdateArea(Player* /*player*/, uint32 /*oldArea*/, uint32 /*newArea*/) { }

    // Called when a player changes to a new map (after moving to new map)
    virtual void OnPlayerMapChanged(Player* /*player*/) { }

    // Called before a player is being teleported to new coords
    [[nodiscard]] virtual bool OnPlayerBeforeTeleport(Player* /*player*/, uint32 /*mapid*/, float /*x*/, float /*y*/, float /*z*/, float /*orientation*/, uint32 /*options*/, Unit* /*target*/) { return true; }

    // Called when team/faction is set on player
    virtual void OnPlayerUpdateFaction(Player* /*player*/) { }

    // Called when a player is added to battleground
    virtual void OnPlayerAddToBattleground(Player* /*player*/, Battleground* /*bg*/) { }

    // Called when a player queues a Random Dungeon using the RDF (Random Dungeon Finder)
    virtual void OnPlayerQueueRandomDungeon(Player* /*player*/, uint32 & /*rDungeonId*/) { }

    // Called when a player is removed from battleground
    virtual void OnPlayerRemoveFromBattleground(Player* /*player*/, Battleground* /*bg*/) { }

    // Called when a player complete an achievement
    virtual void OnPlayerAchievementComplete(Player* /*player*/, AchievementEntry const* /*achievement*/) { }

    // Called before player complete an achievement, can be used to disable achievements in certain conditions
    virtual bool OnPlayerBeforeAchievementComplete(Player* /*player*/, AchievementEntry const* /*achievement*/) { return true; }

    // Called when a player complete an achievement criteria
    virtual void OnPlayerCriteriaProgress(Player* /*player*/, AchievementCriteriaEntry const* /*criteria*/) { }

    //  Called before player complete an achievement criteria, can be used to disable achievement criteria in certain conditions
    virtual bool OnPlayerBeforeCriteriaProgress(Player* /*player*/, AchievementCriteriaEntry const* /*criteria*/) { return true; }

    // Called when an Achievement is saved to DB
    virtual void OnPlayerAchievementSave(CharacterDatabaseTransaction /*trans*/, Player* /*player*/, uint16 /*achId*/, CompletedAchievementData /*achiData*/) { }

    // Called when an Criteria is saved to DB
    virtual void OnPlayerCriteriaSave(CharacterDatabaseTransaction /*trans*/, Player* /*player*/, uint16 /*achId*/, CriteriaProgress /*criteriaData*/) { }

    // Called when a player selects an option in a player gossip window
    virtual void OnPlayerGossipSelect(Player* /*player*/, uint32 /*menu_id*/, uint32 /*sender*/, uint32 /*action*/) { }

    // Called when a player selects an option in a player gossip window
    virtual void OnPlayerGossipSelectCode(Player* /*player*/, uint32 /*menu_id*/, uint32 /*sender*/, uint32 /*action*/, char const* /*code*/) { }

    // On player getting charmed
    virtual void OnPlayerBeingCharmed(Player* /*player*/, Unit* /*charmer*/, uint32 /*oldFactionId*/, uint32 /*newFactionId*/) { }

    // To change behaviour of set visible item slot
    virtual void OnPlayerAfterSetVisibleItemSlot(Player* /*player*/, uint8 /*slot*/, Item* /*item*/) { }

    // After an item has been moved from inventory
    virtual void OnPlayerAfterMoveItemFromInventory(Player* /*player*/, Item* /*it*/, uint8 /*bag*/, uint8 /*slot*/, bool /*update*/) { }

    // After an item has been moved to inventory
    virtual void OnPlayerAfterMoveItemToInventory(Player* /*player*/, Item* /*it*/, bool /*update*/) { }

    // After an item has been equipped
    virtual void OnPlayerEquip(Player* /*player*/, Item* /*it*/, uint8 /*bag*/, uint8 /*slot*/, bool /*update*/) { }

    // After an item has been unequipped
    virtual void OnPlayerUnequip(Player* /*player*/, Item* /*it*/) { }

    // After player enters queue for BG
    virtual void OnPlayerJoinBG(Player* /*player*/) { }

    // After player enters queue for Arena
    virtual void OnPlayerJoinArena(Player* /*player*/) { }

    //Called after the normal slots (0..2) for arena have been evaluated so that custom arena teams could modify it if nececasry
    virtual void OnPlayerGetMaxPersonalArenaRatingRequirement(Player const* /*player*/, uint32 /*minSlot*/, uint32& /*maxArenaRating*/) const {}

    //After looting item
    virtual void OnPlayerLootItem(Player* /*player*/, Item* /*item*/, uint32 /*count*/, ObjectGuid /*lootguid*/) { }

    //Before looting item
    virtual void OnPlayerBeforeFillQuestLootItem(Player* /*player*/, LootItem& /*item*/) { }

    //After looting item (includes master loot).
    virtual void OnPlayerStoreNewItem(Player* /*player*/, Item* /*item*/, uint32 /*count*/) { }

    //After creating item (eg profession item creation)
    virtual void OnPlayerCreateItem(Player* /*player*/, Item* /*item*/, uint32 /*count*/) { }

    // After receiving item as a quest reward
    virtual void OnPlayerQuestRewardItem(Player* /*player*/, Item* /*item*/, uint32 /*count*/) { }

    // When placing a bid or buying out an auction
    [[nodiscard]] virtual bool OnPlayerCanPlaceAuctionBid(Player* /*player*/, AuctionEntry* /*auction*/) { return true; }

    // After receiving item as a group roll reward
    virtual void OnPlayerGroupRollRewardItem(Player* /*player*/, Item* /*item*/, uint32 /*count*/, RollVote /*voteType*/, Roll* /*roll*/) { }

    //Before opening an item
    [[nodiscard]] virtual bool OnPlayerBeforeOpenItem(Player* /*player*/, Item* /*item*/) { return true; }

    // After completed a quest
    [[nodiscard]] virtual bool OnPlayerBeforeQuestComplete(Player* /*player*/, uint32 /*quest_id*/) { return true; }

    // Called after computing the XP reward value for a quest
    virtual void OnPlayerQuestComputeXP(Player* /*player*/, Quest const* /*quest*/, uint32& /*xpValue*/) { }

    // Before durability repair action, you can even modify the discount value
    virtual void OnPlayerBeforeDurabilityRepair(Player* /*player*/, ObjectGuid /*npcGUID*/, ObjectGuid /*itemGUID*/, float&/*discountMod*/, uint8 /*guildBank*/) { }

    //Before buying something from any vendor
    virtual void OnPlayerBeforeBuyItemFromVendor(Player* /*player*/, ObjectGuid /*vendorguid*/, uint32 /*vendorslot*/, uint32& /*item*/, uint8 /*count*/, uint8 /*bag*/, uint8 /*slot*/) { };

    //Before buying something from any vendor
    virtual void OnPlayerBeforeStoreOrEquipNewItem(Player* /*player*/, uint32 /*vendorslot*/, uint32& /*item*/, uint8 /*count*/, uint8 /*bag*/, uint8 /*slot*/, ItemTemplate const* /*pProto*/, Creature* /*pVendor*/, VendorItem const* /*crItem*/, bool /*bStore*/) { };

    //After buying something from any vendor
    virtual void OnPlayerAfterStoreOrEquipNewItem(Player* /*player*/, uint32 /*vendorslot*/, Item* /*item*/, uint8 /*count*/, uint8 /*bag*/, uint8 /*slot*/, ItemTemplate const* /*pProto*/, Creature* /*pVendor*/, VendorItem const* /*crItem*/, bool /*bStore*/) { };

    virtual void OnPlayerAfterUpdateMaxPower(Player* /*player*/, Powers& /*power*/, float& /*value*/) { }

    virtual void OnPlayerAfterUpdateMaxHealth(Player* /*player*/, float& /*value*/) { }

    virtual void OnPlayerBeforeUpdateAttackPowerAndDamage(Player* /*player*/, float& /*level*/, float& /*val2*/, bool /*ranged*/) { }
    virtual void OnPlayerAfterUpdateAttackPowerAndDamage(Player* /*player*/, float& /*level*/, float& /*base_attPower*/, float& /*attPowerMod*/, float& /*attPowerMultiplier*/, bool /*ranged*/) { }

    virtual void OnPlayerBeforeInitTalentForLevel(Player* /*player*/, uint8& /*level*/, uint32& /*talentPointsForLevel*/) { }

    virtual void OnPlayerFirstLogin(Player* /*player*/) { }

    virtual void OnPlayerSetMaxLevel(Player* /*player*/, uint32& /*maxPlayerLevel*/) { }

    [[nodiscard]] virtual bool OnPlayerCanJoinInBattlegroundQueue(Player* /*player*/, ObjectGuid /*BattlemasterGuid*/, BattlegroundTypeId /*BGTypeID*/, uint8 /*joinAsGroup*/, GroupJoinBattlegroundResult& /*err*/) { return true; }
    virtual bool OnPlayerShouldBeRewardedWithMoneyInsteadOfExp(Player* /*player*/) { return false; }

    // Called before the player's temporary summoned creature has initialized it's stats
    virtual void OnPlayerBeforeTempSummonInitStats(Player* /*player*/, TempSummon* /*tempSummon*/, uint32& /*duration*/) { }

    // Called before the player's guardian / pet has initialized it's stats for the player's level
    virtual void OnPlayerBeforeGuardianInitStatsForLevel(Player* /*player*/, Guardian* /*guardian*/, CreatureTemplate const* /*cinfo*/, PetType& /*petType*/) { }

    // Called after the player's guardian / pet has initialized it's stats for the player's level
    virtual void OnPlayerAfterGuardianInitStatsForLevel(Player* /*player*/, Guardian* /*guardian*/) { }

    // Called before loading a player's pet from the DB
    virtual void OnPlayerBeforeLoadPetFromDB(Player* /*player*/, uint32& /*petentry*/, uint32& /*petnumber*/, bool& /*current*/, bool& /*forceLoadFromDB*/) { }

    [[nodiscard]] virtual bool OnPlayerCanJoinInArenaQueue(Player* /*player*/, ObjectGuid /*BattlemasterGuid*/, uint8 /*arenaslot*/, BattlegroundTypeId /*BGTypeID*/, uint8 /*joinAsGroup*/, uint8 /*IsRated*/, GroupJoinBattlegroundResult& /*err*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanBattleFieldPort(Player* /*player*/, uint8 /*arenaType*/, BattlegroundTypeId /*BGTypeID*/, uint8 /*action*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanGroupInvite(Player* /*player*/, std::string& /*membername*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanGroupAccept(Player* /*player*/, Group* /*group*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanSellItem(Player* /*player*/, Item* /*item*/, Creature* /*creature*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanSendMail(Player* /*player*/, ObjectGuid /*receiverGuid*/, ObjectGuid /*mailbox*/, std::string& /*subject*/, std::string& /*body*/, uint32 /*money*/, uint32 /*COD*/, Item* /*item*/) { return true; }

    virtual void OnPlayerPetitionBuy(Player* /*player*/, Creature* /*creature*/, uint32& /*charterid*/, uint32& /*cost*/, uint32& /*type*/) { }

    virtual void OnPlayerPetitionShowList(Player* /*player*/, Creature* /*creature*/, uint32& /*CharterEntry*/, uint32& /*CharterDispayID*/, uint32& /*CharterCost*/) { }

    // Called before a petition signature is accepted. alreadySignedByAccount is true when another character
    // of the same account already signed it, which rejects the signature; scripts may override it.
    virtual void OnPlayerBeforePetitionSign(Player* /*player*/, ObjectGuid /*petitionGuid*/, bool& /*alreadySignedByAccount*/) { }

    virtual void OnPlayerRewardKillRewarder(Player* /*player*/, KillRewarder* /*rewarder*/, bool /*isDungeon*/, float& /*rate*/) { }

    [[nodiscard]] virtual bool OnPlayerCanGiveMailRewardAtGiveLevel(Player* /*player*/, uint8 /*level*/) { return true; }

    virtual void OnPlayerDeleteFromDB(CharacterDatabaseTransaction /*trans*/, uint32 /*guid*/) { }

    [[nodiscard]] virtual bool OnPlayerCanRepopAtGraveyard(Player* /*player*/) { return true; }

    // MergedWorlds (stage 5 chunk 5.1, D51; E:\MW\SHARED.md section 11): Player::IsClass asks this FIRST, for every context, and an answer here
    // replaces the core's whole answer (the class byte before the class set is loaded; then the table by context: the class byte, an active WoW
    // class or the real Primary).  Answer only the narrow case a module owns (mod-everquest: the EQ pet's class in CLASS_CONTEXT_PET, the EQ
    // Rogue's pick pocket in CLASS_CONTEXT_ABILITY) and nullopt for everything else.  NEVER answer "true for every class" in a context:
    // mod-multi-class's implementation (MultiClass_PlayerScript.cpp) does exactly that in seven contexts, CLASS_CONTEXT_ABILITY among them, and
    // must stay unregistered (its loader's calls are commented out; TODO T54 asks for the hook to be deleted).  Registered, it would make every
    // character pass every class's ability fences: every player would regenerate runes in every update (no crash since every Player has a runes
    // block, D52, but rune spells and runic power for everybody) and use every class's kit
    [[nodiscard]] virtual Optional<bool> OnPlayerIsClass(Player const* /*player*/, Classes /*playerClass*/, ClassContext /*context*/) { return std::nullopt; }

    virtual void OnPlayerGetMaxSkillValue(Player* /*player*/, uint32 /*skill*/, int32& /*result*/, bool /*IsPure*/) { }

    [[nodiscard]] virtual bool OnPlayerHasActivePowerType(Player const* /*player*/, Powers /*power*/) { return false; }

    /**
     * @brief This hook called before gathering skill gain is applied to the character.
     *
     * @param player Contains information about the Player sender
     * @param skill_id Contains information about the skill line
     * @param current Contains the current skill level for skill
     * @param gray Contains the gray skill level for current application
     * @param green Contains the green skill level for current application
     * @param yellow Contains the yellow skill level for current application
     * @param gain Contains the amount of points that should be added to the Player
     */
    virtual void OnPlayerUpdateGatheringSkill(Player* /*player*/, uint32 /*skill_id*/, uint32 /*current*/, uint32 /*gray*/, uint32 /*green*/, uint32 /*yellow*/, uint32& /*gain*/) { }

    /**
     * @brief This hook is called before crafting skill gain is applied to the character.
     *
     * @param player Contains information about the Player sender
     * @param skill Contains information about the skill line
     * @param current_level Contains the current skill level for skill
     * @param gain Contains the amount of points that should be added to the Player
     */
    virtual void OnPlayerUpdateCraftingSkill(Player* /*player*/, SkillLineAbilityEntry const* /*skill*/, uint32 /*current_level*/, uint32& /*gain*/) { }

    [[nodiscard]] virtual bool OnPlayerUpdateFishingSkill(Player* /*player*/, int32 /*skill*/, int32 /*zone_skill*/, int32 /*chance*/, int32 /*roll*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanAreaExploreAndOutdoor(Player* /*player*/) { return true; }

    virtual void OnPlayerVictimRewardBefore(Player* /*player*/, Player* /*victim*/, uint32& /*killer_title*/, int32& /*victim_rank*/) { }

    virtual void OnPlayerVictimRewardAfter(Player* /*player*/, Player* /*victim*/, uint32& /*killer_title*/, int32& /*victim_rank*/, float& /*honor_f*/) { }

    virtual void OnPlayerCustomScalingStatValueBefore(Player* /*player*/, ItemTemplate const* /*proto*/, uint8 /*slot*/, bool /*apply*/, uint32& /*CustomScalingStatValue*/) { }

    virtual void OnPlayerCustomScalingStatValue(Player* /*player*/, ItemTemplate const* /*proto*/, uint32& /*statType*/, int32& /*val*/, uint8 /*itemProtoStatNumber*/, uint32 /*ScalingStatValue*/, ScalingStatValuesEntry const* /*ssv*/) { }

    virtual void OnPlayerApplyItemModsBefore(Player* /*player*/, uint8 /*slot*/, bool /*apply*/, uint8 /*itemProtoStatNumber*/, uint32 /*statType*/, int32& /*val*/) { }

    virtual void OnPlayerApplyEnchantmentItemModsBefore(Player* /*player*/, Item* /*item*/, EnchantmentSlot /*slot*/, bool /*apply*/, uint32 /*enchant_spell_id*/, uint32& /*enchant_amount*/) { }

    virtual void OnPlayerApplyWeaponDamage(Player* /*player*/, uint8 /*slot*/, ItemTemplate const* /*proto*/, float& /*minDamage*/, float& /*maxDamage*/, uint8 /*damageIndex*/) { }

    [[nodiscard]] virtual bool OnPlayerCanArmorDamageModifier(Player* /*player*/) { return true; }

    virtual void OnPlayerGetFeralApBonus(Player* /*player*/, int32& /*feral_bonus*/, int32 /*dpsMod*/, ItemTemplate const* /*proto*/, ScalingStatValuesEntry const* /*ssv*/) { }

    [[nodiscard]] virtual bool OnPlayerCanApplyWeaponDependentAuraDamageMod(Player* /*player*/, Item* /*item*/, WeaponAttackType /*attackType*/, AuraEffect const* /*aura*/, bool /*apply*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanApplyEquipSpell(Player* /*player*/, SpellInfo const* /*spellInfo*/, Item* /*item*/, bool /*apply*/, bool /*form_change*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanApplyEquipSpellsItemSet(Player* /*player*/, ItemSetEffect* /*eff*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanCastItemCombatSpell(Player* /*player*/, Unit* /*target*/, WeaponAttackType /*attType*/, uint32 /*procVictim*/, uint32 /*procEx*/, Item* /*item*/, ItemTemplate const* /*proto*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanCastItemUseSpell(Player* /*player*/, Item* /*item*/, SpellCastTargets const& /*targets*/, uint8 /*cast_count*/, uint32 /*glyphIndex*/) { return true; }

    virtual void OnPlayerApplyAmmoBonuses(Player* /*player*/, ItemTemplate const* /*proto*/, float& /*currentAmmoDPS*/) { }

    [[nodiscard]] virtual bool OnPlayerCanEquipItem(Player* /*player*/, uint8 /*slot*/, uint16& /*dest*/, Item* /*pItem*/, bool /*swap*/, bool /*not_loading*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanUnequipItem(Player* /*player*/, uint16 /*pos*/, bool /*swap*/) { return true; }

    // MergedWorlds (MW-DEV R8a-4, W5): may the player hold this one-hand or off-hand weapon (INVTYPE_WEAPON, INVTYPE_WEAPONOFFHAND) in the off
    // hand without Dual Wield? Asked only when CanDualWield() is false (Player::CanHoldOffHandWeapon); any script returning true allows.
    // Contract: answer from the player's class set (m_mwClassSet) and the proto only, never module state filled later at login. LoadFromDB loads
    // the class set before _LoadInventory, and _LoadInventory judges the off hand through CanEquipItem before any module login state exists.
    [[nodiscard]] virtual bool OnPlayerCanHoldOffHandWeapon(Player* /*player*/, ItemTemplate const* /*proto*/) { return false; }

    // MergedWorlds (MW-DEV4 S8, Lane RO; Lane Core review): a module may let this main-hand weapon, a Polearm, Staff or Fishing Pole by subclass, be held with an off-hand item
    // (Player::IsMainHandSubclassTwoHanded: CanEquipItem's off hand test and AutoUnequipOffhandIfNeed). It is asked only for those subclasses;
    // any module's true wins; with none answering, the stock rule stands (those subclasses take the off hand off). A two-hand InventoryType still
    // takes the off hand off through IsTwoHandUsed (without Titan's Grip) whatever this says. Contract: answer from the proto (and the class set) only, never module state
    // filled later at login: _LoadInventory judges the off hand through CanEquipItem during LoadFromDB.
    [[nodiscard]] virtual bool OnPlayerCanHoldOffHandWithMainHand(Player* /*player*/, ItemTemplate const* /*mainHandProto*/) { return false; }

    // MergedWorlds (MW-DEV 66e-1; 66e design Rev 2a, PLAN-66e1 D3 with Lane Core's ADD 2): the world whose look viewer is sent in wearer's 38 visible-item
    // fields.  Asked once per values update the core builds for viewer that carries a visible-item field, only while wearer's field world
    // is patchable (Player::HasViewerPatchableLookFields: not Azeroth, not none); never for the wearer's own client.  Default fieldWorld; the LOWEST answer of all scripts wins.  When it
    // differs from fieldWorld the core writes wearer->GetWorldLookEntry(answer, ...) into viewer's copy of the fields, BEFORE every module's
    // OnPatchValuesUpdate.  Runs on the wearer's map thread inside the values build: memory only, no locks, no database, no state change.
    // Contract (ADD 2): the answer may depend only on (a) inputs whose change already re-creates the wearer for that viewer (visibility, the wearer's
    // map) and (b) the viewer's per-session facts fixed at login (mod-rowow's HasRagnarokContent).  A module whose answer can change otherwise calls
    // Player::MarkLookFieldsForViewers() on the wearer when its input changes.  A change on the VIEWER's side (18.32b's option) must re-create every
    // visible wearer for that viewer (the stock visibility update): that is the module's own work, not the core's
    [[nodiscard]] virtual uint8 OnPlayerGetViewerLookWorld(Player const* /*viewer*/, Player const* /*wearer*/, uint8 fieldWorld) { return fieldWorld; }

    [[nodiscard]] virtual bool OnPlayerCanUseItem(Player* /*player*/, ItemTemplate const* /*proto*/, InventoryResult& /*result*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanSaveEquipNewItem(Player* /*player*/, Item* /*item*/, uint16 /*pos*/, bool /*update*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanApplyEnchantment(Player* /*player*/, Item* /*item*/, EnchantmentSlot /*slot*/, bool /*apply*/, bool /*apply_dur*/, bool /*ignore_condition*/) { return true; }

    virtual void OnPlayerGetQuestRate(Player* /*player*/, float& /*result*/) { }

    [[nodiscard]] virtual bool OnPlayerPassedQuestKilledMonsterCredit(Player* /*player*/, Quest const* /*qinfo*/, uint32 /*entry*/, uint32 /*real_entry*/, ObjectGuid /*guid*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCheckItemInSlotAtLoadInventory(Player* /*player*/, Item* /*item*/, uint8 /*slot*/, uint8& /*err*/, uint16& /*dest*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerNotAvoidSatisfy(Player* /*player*/, DungeonProgressionRequirements const* /*ar*/, uint32 /*target_map*/, bool /*report*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerNotVisibleGloballyFor(Player* /*player*/, Player const* /*u*/) { return true; } // Whats that?

    virtual void OnPlayerGetArenaPersonalRating(Player* /*player*/, uint8 /*slot*/, uint32& /*result*/) { }

    virtual void OnPlayerGetArenaTeamId(Player* /*player*/, uint8 /*slot*/, uint32& /*result*/) { }

    virtual void OnPlayerIsFFAPvP(Player* /*player*/, bool& /*result*/) { }

    //Fires whenever the UNIT_BYTE2_FLAG_FFA_PVP bit is Changed on the player
    virtual void OnPlayerFfaPvpStateUpdate(Player* /*player*/, bool /*result*/) { }

    virtual void OnPlayerIsPvP(Player* /*player*/, bool& /*result*/) { }

    virtual void OnPlayerGetMaxSkillValueForLevel(Player* /*player*/, uint16& /*result*/) { }

    [[nodiscard]] virtual bool OnPlayerNotSetArenaTeamInfoField(Player* /*player*/, uint8 /*slot*/, ArenaTeamInfoType /*type*/, uint32 /*value*/) { return true; } // Whats that?

    [[nodiscard]] virtual bool OnPlayerCanJoinLfg(Player* /*player*/, uint8 /*roles*/, std::set<uint32>& /*dungeons*/, std::string const& /*comment*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanEnterMap(Player* /*player*/, MapEntry const* /*entry*/, InstanceTemplate const* /*instance*/, MapDifficulty const* /*mapDiff*/, bool /*loginCheck*/) { return true; }

    [[nodiscard]] virtual bool OnPlayerCanInitTrade(Player* /*player*/, Player* /*target*/) { return true; }

    /**
     * @brief This hook called just before finishing the handling of the action of a player setting an item in a trade slot
     *
     * @param player Contains information about the trade initiator Player
     * @param tradedItem Contains information about the item set in the trade slot
     *
     * @return True if you want to continue setting the item in the trade slot, false if you want to cancel the trade
     */
    [[nodiscard]] virtual bool OnPlayerCanSetTradeItem(Player* /*player*/, Item* /*tradedItem*/, uint8 /*tradeSlot*/) { return true; }

    virtual void OnPlayerSetServerSideVisibility(Player* /*player*/, ServerSideVisibilityType& /*type*/, AccountTypes& /*sec*/) { }

    virtual void OnPlayerSetServerSideVisibilityDetect(Player* /*player*/, ServerSideVisibilityType& /*type*/, AccountTypes& /*sec*/) { }

    virtual void OnPlayerResurrect(Player* /*player*/, float /*restore_percent*/, bool& /*applySickness*/) { }

    // Called before selecting the graveyard when releasing spirit
    virtual void OnPlayerBeforeChooseGraveyard(Player* /*player*/, TeamId /*teamId*/, bool /*nearCorpse*/, uint32& /*graveyardOverride*/) { }

    /**
     * @brief This hook called before player sending message in default chat
     *
     * @param player Contains information about the Player sender
     * @param type Contains information about the chat message type
     * @param language Contains information about the language type
     * @param msg Contains information about the message
     *
     * @return True if you want to continue sending the message, false if you want to disable sending the message
     */
    [[nodiscard]] virtual bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/) { return true; }

    /**
     * @brief This hook called before player sending message to other player via private
     *
     * @param player Contains information about the Player sender
     * @param type Contains information about the chat message type
     * @param language Contains information about the language type
     * @param msg Contains information about the message
     * @param receiver Contains information about the Player receiver
     *
     * @return True if you want to continue sending the message, false if you want to disable sending the message
     */
    [[nodiscard]] virtual bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/, Player* /*receiver*/) { return true; }

    /**
     * @brief This hook called before player sending message to group
     *
     * @param player Contains information about the Player sender
     * @param type Contains information about the chat message type
     * @param language Contains information about the language type
     * @param msg Contains information about the message
     * @param group Contains information about the Group
     *
     * @return True if you want to continue sending the message, false if you want to disable sending the message
     */
    [[nodiscard]] virtual bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/, Group* /*group*/) { return true; }

    /**
     * @brief This hook called before player sending message to guild
     *
     * @param player Contains information about the Player sender
     * @param type Contains information about the chat message type
     * @param language Contains information about the language type
     * @param msg Contains information about the message
     * @param guild Contains information about the Guild
     *
     * @return True if you want to continue sending the message, false if you want to disable sending the message
     */
    [[nodiscard]] virtual bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/, Guild* /*guild*/) { return true; }

    /**
     * @brief This hook called before player sending message to channel
     *
     * @param player Contains information about the Player sender
     * @param type Contains information about the chat message type
     * @param language Contains information about the language type
     * @param msg Contains information about the message
     * @param channel Contains information about the Channel
     *
     * @return True if you want to continue sending the message, false if you want to disable sending the message
     */
    [[nodiscard]] virtual bool OnPlayerCanUseChat(Player* /*player*/, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/, Channel* /*channel*/) { return true; }

    /**
     * @brief This hook called after player learning talents
     *
     * @param player Contains information about the Player
     * @param talentId Contains information about the talent id
     * @param talentRank Contains information about the talent rank
     * @param spellid Contains information about the spell id
     */
    virtual void OnPlayerLearnTalents(Player* /*player*/, uint32 /*talentId*/, uint32 /*talentRank*/, uint32 /*spellid*/) { }

    /**
     * @brief This hook called after player entering combat
     *
     * @param player Contains information about the Player
     * @param Unit Contains information about the Unit
     */
    virtual void OnPlayerEnterCombat(Player* /*player*/, Unit* /*enemy*/) { }

    /**
     * @brief This hook called after player leave combat
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerLeaveCombat(Player* /*player*/) { }

    /**
     * @brief This hook called after player abandoning quest
     *
     * @param player Contains information about the Player
     * @param questId Contains information about the quest id
     */
    virtual void OnPlayerQuestAbandon(Player* /*player*/, uint32 /*questId*/) { }

    /**
     * @brief This hook called after a player accepts a quest, regardless of quest giver type
     *
     * @param player Contains information about the Player
     * @param quest Contains information about the Quest
     */
    virtual void OnPlayerQuestAccept(Player* /*player*/, Quest const* /*quest*/) { }

    /**
     * @brief This hook called before other CanFlyChecks are applied
     *
     * @param player Contains information about the Player
     * @param mapId Contains information about the current map id
     * @param zoneId Contains information about the current zone
     * @param bySpell Contains information about the spell that invoked the check
     */
    [[nodiscard]] virtual bool OnPlayerCanFlyInZone(Player* /*player*/, uint32 /*mapId*/, uint32 /*zoneId*/, SpellInfo const* /*bySpell*/) { return true; }

    // Passive Anticheat System
    virtual void AnticheatSetCanFlybyServer(Player* /*player*/, bool /*apply*/) { }
    virtual void AnticheatSetUnderACKmount(Player* /*player*/) { }
    virtual void AnticheatSetRootACKUpd(Player* /*player*/) { }
    virtual void AnticheatSetJumpingbyOpcode(Player* /*player*/, bool /*jump*/) { }
    virtual void AnticheatUpdateMovementInfo(Player* /*player*/, MovementInfo const& /*movementInfo*/) { }
    [[nodiscard]] virtual bool AnticheatHandleDoubleJump(Player* /*player*/, Unit* /*mover*/) { return true; }
    [[nodiscard]] virtual bool AnticheatCheckMovementInfo(Player* /*player*/, MovementInfo const& /*movementInfo*/, Unit* /*mover*/, bool /*jump*/) { return true; }

    /**
     * @brief This hook is called, to avoid displaying the error message that the body has already been stripped
     *
     * @param player Contains information about the Player
     *
     * @return true Avoiding displaying the error message that the loot has already been taken.
     */
    virtual bool OnPlayerCanSendErrorAlreadyLooted(Player* /*player*/) { return true; }

    /**
     * @brief It is used when an item is taken from a creature.
     *
     * @param player Contains information about the Player
     *
    */
    virtual void OnPlayerAfterCreatureLoot(Player* /*player*/) { }

    /**
     * @brief After a creature's money is taken
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerAfterCreatureLootMoney(Player* /*player*/) { }

    virtual bool OnPlayerCanUpdateSkill(Player* /*player*/, uint32 /*skillId*/) { return true; }
    virtual void OnPlayerBeforeUpdateSkill(Player* /*player*/, uint32 /*skillId*/, uint32& /*value*/, uint32 /*max*/, uint32 /*step*/) { }
    virtual void OnPlayerUpdateSkill(Player* /*player*/, uint32 /*skillId*/, uint32 /*value*/, uint32 /*max*/, uint32 /*step*/, uint32 /*newValue*/) { }
    virtual void OnPlayerSetSkill(Player* /*player*/, uint32 /*skillId*/, uint32 /*value*/, uint32 /*max*/, uint32 /*step*/, uint32 /*newValue*/) { }

    /**
     * @brief This hook is called, to avoid player resurrect
     *
     * @param player Contains information about the Player
     *
     * @return true if player is authorized to resurect
     */
    virtual bool OnPlayerCanResurrect(Player* /*player*/) { return true; }

    /**
     * @brief This hook is called, to cancel the normal level up flow
     *
     * @param player Contains information about the Player
     * @param newLevel The new level the player is about to be given
     *
     * @return true if player is allowed to gain the new level
     */
    virtual bool OnPlayerCanGiveLevel(Player* /*player*/, uint8 /*newLevel*/) { return true; }

    /**
     * @brief This hook is called whenever a player interacts with a vendor, and is then shown the vendor list
     *
     * @param player Contains information about the Player
     * @param vendorGuid Guid of the vendor player is interacting with
     * @param vendorEntry Entry of the vendor player is interacting with
     */
    virtual void OnPlayerSendListInventory(Player* /*player*/, ObjectGuid /*vendorGuid*/, uint32& /*vendorEntry*/) {}

    /**
     * @brief This hook is called whenever a player attempts to buy items, repair, take taxis, or learn spells. This then uses this information to call OnPlayerGetReputationPriceDiscoun(Player, FactionTemplateEntry, float)
     *
     * @param player Contains information about the Player
     * @param creature Contains information about the creature involved in the transaction
     * @param discount Float value of the discount, as a multiplier of the base price
     */
    virtual void OnPlayerGetReputationPriceDiscount(Player const* /*player*/, Creature const* /*creature*/, float& /*discount*/) {}

    /**
     * @brief This hook is called whenever a player attempts to buy items, repair, take taxis, or learn spells. It is also called when continuing along taxis
     *
     * @param player Contains information about the Player
     * @param factionTemplate Contains information about the faction template involved in the transaction. Can be null!
     * @param discount Float value of the discount, as a multiplier of the base price
     */
    virtual void OnPlayerGetReputationPriceDiscount(Player const* /*player*/, FactionTemplateEntry const* /*factionTemplate*/, float& /*discount*/) {}

    /**
     * @brief MergedWorlds vendor prices: called for the gold price of a vendor item, both for the vendor's list and when buying it
     *
     * @param player Contains information about the Player
     * @param vendor The vendor selling the item
     * @param itemTemplate The item
     * @param count How many of the item's buy stacks (itemTemplate->BuyCount each) the price is for
     * @param price The price, after the reputation discount, which the hook can change
     */
    virtual void OnPlayerGetVendorItemBuyPrice(Player const* /*player*/, Creature const* /*vendor*/, ItemTemplate const* /*itemTemplate*/, uint32 /*count*/, uint32& /*price*/) {}

    /**
     * @brief MergedWorlds vendor prices: called for what a vendor pays for one of an item the player sells it (before a damaged item's repair cost
     * comes off).  Only for an item with a sell price
     *
     * @param player Contains information about the Player
     * @param vendor The vendor buying the item
     * @param item The item
     * @param unitPrice What the vendor pays for one, which the hook can change
     */
    virtual void OnPlayerGetVendorItemSellPrice(Player const* /*player*/, Creature const* /*vendor*/, Item const* /*item*/, uint32& /*unitPrice*/) {}

    /**
     * @brief This hook is called when a player learns a new flight path node.
     *
     * @param player Contains information about the Player
     * @param nodeId The id of the learned taxi node
     */
    virtual void OnPlayerLearnTaxiNode(Player const* /*player*/, uint32 /*nodeId*/) {}

    /**
     * @brief This hook is called when XP is calculated for the player, and is used to modify the player level used in the XP formulas.
     *        MergedWorlds (research 37, 37-E2, review E2 S2): the core may also call it outside GiveXP's own level test, with no experience
     *        given to the Primary after it: Player::AwardBodyExperience asks it (only while MWExperience::AreSharesOn) whether the Primary is at its
     *        top for the Bonus.  Under ruling T954 (a) that is on GiveXP's own awards only; under O-315's (b) it would also be the money branch,
     *        exploration at the max and, from 37-E4, a module's own reports.  A handler must treat it as a query, or guard any state it sets
     *        (mod-everquest's adds the player to PlayersGainingExperience: 37-E4 must guard that, e.g. with its
     *        EverQuestRealExperienceLevelReadGuard)
     *
     * @param player Contains information about the Player
     * @param level The level that should be used for XP gain calculations
     */
    virtual void OnPlayerBeforeGetLevelForXPGain(Player const* /*player*/, uint8& /*level*/) {}

    // Called when a kill's experience picks its base amount.  contentLevels is a ContentLevels value
    virtual void OnPlayerBeforeGetContentLevelsForXPGain(Unit const* /*victim*/, uint8& /*contentLevels*/) {}

    /**
     * @brief This hook is called after a player takes an item out of a mailbox.
     *
     * @param player Contains information about the Player
     * @param item The stack the player ends up holding. When the mail's item merges into an
     *             existing stack this is that destination stack, not the mail's own copy -- the
     *             latter is marked ITEM_REMOVED and deleted while the inventory is saved.
     * @param count Number of items taken
     */
    virtual void OnPlayerAfterTakeItemFromMail(Player* /*player*/, Item* /*item*/, uint32 /*count*/) {}

    /**
     * @brief This hook is called before a player learns a spell, and can cancel the learning.
     *
     * It fires late, once its caller has committed: refusing does not undo what that caller already
     * did. A trainer has taken the money and still reports success, and Player::LearnTalent spends
     * the point and records the talent anyway -- use OnPlayerCanLearnTalent to stop a talent.
     *
     * Player::learnSpell reaches it, and so does a trainer about to cast a wrapper entry (below);
     * spells written through addSpell do not. Those bypasses include character loading
     * (_LoadSpells, and the initial class and skill-rewarded spells, which run on every login) and
     * talent spells from _addTalentAurasAndSpells, reapplied on every dual-spec switch -- so a
     * refusal in world is undone the next time one of them runs.
     *
     * What it sees can be indirect: a trainer entry that wraps other spells (a paladin's Summon
     * Warhorse) is cast, so the hook sees the entry first and then each wrapped spell as the cast
     * teaches it. Refusing the entry skips the cast as a whole, and with it whatever else the entry
     * does: a class mount also steps the Riding skill, which refusing the wrapped spells alone does
     * not stop. A talent rank arrives only when it lands in the spell book, which most do not -- but
     * a learn-spell talent still delivers its additional talent spells.
     *
     * @param player Contains information about the Player
     * @param spellId The id of the spell about to be learned, or of the trainer entry about to be cast
     *
     * @return true if the player is allowed to learn the spell
     */
    [[nodiscard]] virtual bool OnPlayerCanLearnSpell(Player* /*player*/, uint32 /*spellId*/) { return true; }

    /**
     * @brief This hook is called before a trainer's spell list is sent to a player, and can edit
     *        the spells the trainer window will display.
     *
     * It only changes what is displayed. Whether the trainer teaches a spell is decided by its
     * state, so one dropped here can still be bought by a client that asks for it directly --
     * refuse it in OnPlayerGetTrainerSpellState as well to make it stick.
     *
     * @param player Contains information about the Player
     * @param trainer Contains information about the trainer
     * @param trainerList The list of spells the trainer is about to display to the player
     */
    virtual void OnPlayerBeforeReceiveSpellListFromTrainer(Player* /*player*/, Creature* /*trainer*/, WorldPackets::NPC::TrainerList& /*trainerList*/) {}

    /**
     * @brief This hook is called when a trainer resolves the state of one of its spells for a
     *        player, and can override it. The state drives both how the spell is displayed and
     *        whether the trainer will teach it, so an override here keeps the two in step.
     *
     * @param player Contains information about the Player
     * @param trainerId The id of the trainer holding the spell
     * @param spellId The id of the trainer spell whose state is being resolved
     * @param state The state the trainer worked out, to be read and overwritten
     */
    virtual void OnPlayerGetTrainerSpellState(Player const* /*player*/, uint32 /*trainerId*/, uint32 /*spellId*/, Trainer::SpellState& /*state*/) {}

    /**
     * @brief This hook is called after a trainer purchase went through, once the money has been
     *        taken and success reported to the client.
     *
     * That does not guarantee the player ended up with the spell: a refused OnPlayerCanLearnSpell,
     * or a spell already active, leaves the trainer's side done and nothing learned.
     *
     * @param player Contains information about the Player
     * @param trainer Contains information about the trainer
     * @param spellId The id of the trainer spell that was bought
     */
    virtual void OnPlayerAfterTrainSpell(Player* /*player*/, Creature* /*trainer*/, uint32 /*spellId*/) {}

    /**
     * @brief MergedWorlds: called when the character row's level, experience, money, health and powers are about to be saved
     *        (Player::_SaveCharacter, and Player::SaveGoldToDB for the money alone).
     *
     * A game identity form saves the character's own values in place of the form's, and its own values to its tables in the
     * same transaction, so the two never come apart.
     *
     * @param player Contains information about the Player
     * @param trans The transaction the character row is saved in
     * @param values The values to save, to be read and overwritten
     */
    virtual void OnPlayerSaveCharacterValues(Player* /*player*/, CharacterDatabaseTransaction /*trans*/, PlayerSaveValues& /*values*/) {}

    /**
     * @brief MergedWorlds: called when a player's equipped items would lose durability, on dying or by chance on a hit dealt or taken.
     *
     * @param player Contains information about the Player
     * @return False to keep the equipped items' durability (a game identity form doesn't wear them)
     */
    [[nodiscard]] virtual bool OnPlayerCanLoseDurability(Player* /*player*/) { return true; }

    /**
     * @brief MergedWorlds: called when a player lands from a fall long enough to hurt.
     *
     * @param player Contains information about the Player
     * @return False to take no fall damage (a game identity form whose game has no falling)
     */
    [[nodiscard]] virtual bool OnPlayerCanTakeFallDamage(Player* /*player*/) { return true; }

    /**
     * @brief MergedWorlds: called when a player moves an item to a bank tab, and for what a bag carries.
     *
     * @param player Contains information about the Player
     * @param item The item going there
     * @param world The tab's world (WorldBankWorld).  WORLD_BANK_ACCOUNT for the Character and Account tabs, and for a bag going to a bag slot of a world's
     *              tab, which takes a general bag of any game.  A module sees what such a bag holds, item by item, with the tab's world
     * @param result Starts as EQUIP_ERR_OK on those.  On a world's tab it starts refused, and only the world's module sets EQUIP_ERR_OK
     */
    virtual void OnPlayerCanBankItem(Player* /*player*/, Item const* /*item*/, uint8 /*world*/, InventoryResult& /*result*/) { }

    /**
     * @brief MergedWorlds: called when a bank window opens, and when a player buys a bank bag slot on any tab.
     *
     * @param player Contains information about the Player
     * @param result Starts true.  False refuses the purchase and hides every purchase panel while that window is open.  A game's form can't change with
     *               the bank open: leaving a form changes map, which closes it
     */
    virtual void OnPlayerCanBuyBankSlot(Player* /*player*/, bool& /*result*/) { }

    /**
     * @brief MergedWorlds: called for the text in the bank window's corner, in place of the money, while a world's tab shows.
     *
     * @param player Contains information about the Player
     * @param world The tab's world (WorldBankWorld).  Leave `text` alone for another module's world
     * @param text The finished text, in the form or out of it, at most about 26 characters to fit: "1,234 z", "Influence: 1,234,567"
     */
    virtual void OnPlayerBankCurrencyText(Player* /*player*/, uint8 /*world*/, std::string& /*text*/) { }

    /**
     * @brief MergedWorlds: called when an item from a player's bags would go into a guild bank.
     *
     * @param player Contains information about the Player
     * @param item The item going there
     * @param result Starts as EQUIP_ERR_OK.  Anything else refuses it, and is sent to the player
     */
    virtual void OnPlayerCanGuildBankItem(Player* /*player*/, Item const* /*item*/, InventoryResult& /*result*/) { }

    /**
     * @brief MergedWorlds: called once a sale to a vendor can't fail, before the player is paid.
     *
     * @param player Contains information about the Player
     * @param money What the sale pays, to be read and overwritten
     */
    virtual void OnPlayerSellItemMoney(Player* /*player*/, uint32& /*money*/) { }

    /**
     * @brief MergedWorlds: called when a player sends mail, before the postage is checked and taken.
     *
     * @param player Contains information about the Player
     * @param cost The postage (30 copper an item, 30 for none), to be read and overwritten
     */
    virtual void OnPlayerMailPostage(Player* /*player*/, uint32& /*cost*/) { }

    /**
     * @brief MergedWorlds: called when a player buys an item back from its buyback list.
     *
     * @param player Contains information about the Player
     * @param item The item
     * @return False to refuse it
     */
    [[nodiscard]] virtual bool OnPlayerCanBuybackItem(Player* /*player*/, Item* /*item*/) { return true; }

    /**
     * @brief MergedWorlds: called before a player's health and powers regenerate.
     *
     * @param player Contains information about the Player
     * @return False to stop the regeneration (a game identity form regenerates by its own game's rules)
     */
    [[nodiscard]] virtual bool OnPlayerCanRegenerate(Player* /*player*/) { return true; }

    /**
     * @brief MergedWorlds: asked by systems that give a player auras or effects for its class (EverQuest's class auras).
     *
     * @param player Contains information about the Player
     * @return False while the character's own class abilities are put away (a game identity form plays by its own game's rules)
     */
    [[nodiscard]] virtual bool OnPlayerCanUseClassAbilities(Player* /*player*/) { return true; }

    /**
     * @brief MergedWorlds (T799): the unit's level is borrowed (a tether such as an EverQuest mentorship moved it); these are the player's own level
     * and experience.
     *
     * The core asks it wherever the Primary's own progress is worked out from the unit's (Player::_GetPrimaryOwnProgress: the slots' real levels at
     * every class level recompute, which every Unit::SetLevel runs, once more right after OnPlayerLoadFromDB, the Primary record's level and
     * experience at every character save, and a new Primary record's).  Often, on the player's own thread: answer from memory.  The play level stays
     * the unit's.  The first script that returns true answers; an answer of level 0 is ignored.  A script that answers sets both: ownXP comes in as
     * MW_OWN_XP_UNKNOWN (0xFFFFFFFF), and one left so keeps the record's experience (a new record starts at 0)
     *
     * @param player Contains information about the Player
     * @param ownLevel The player's own level, set by the script that answers
     * @param ownXP The player's own experience into ownLevel, set by the script that answers
     * @return True while the unit's level is borrowed and ownLevel and ownXP hold the own level and experience
     */
    [[nodiscard]] virtual bool OnPlayerGetOwnLevel(Player const* /*player*/, uint8& /*ownLevel*/, uint32& /*ownXP*/) { return false; }

    /**
     * @brief MergedWorlds: called before a dead player is released to a ghost by itself (the release timer running out, a logout while dead).
     *
     * @param player Contains information about the Player
     * @return False to keep the player dead in its body (a game identity form has no spirit: it stays dead until it returns to its save point)
     */
    [[nodiscard]] virtual bool OnPlayerCanAutoRelease(Player* /*player*/) { return true; }

    /**
     * @brief MergedWorlds: called for the distance check whenever a player would deal with a creature (Player::GetNPCIfCanInteractWith: the
     *        gossip window and its choices, a vendor's list, purchases and sales, a banker, a trainer, a quest giver).
     *
     * @param player Contains information about the Player
     * @param creature Contains information about the Creature
     * @param isInReach Starts as the core's check (INTERACTION_DISTANCE, height included), to be read and changed (a game identity form's NPCs
     *                  answer from its own game's reach)
     */
    virtual void OnPlayerCreatureInteractionReach(Player* /*player*/, Creature const* /*creature*/, bool& /*isInReach*/) { }

    /**
     * @brief MergedWorlds: called when a player's auto attack is ready to swing, before it checks whether its victim is in reach.
     *
     * @param player Contains information about the Player
     * @param victim Contains information about the Unit attacked
     * @param extraRange The yards the attack reaches past melee range (0), to be read and changed (a game identity form's bow reaches further)
     * @param hasOffhandAttack Whether the off-hand weapon swings too, to be read and changed (a game identity form has no off-hand swing)
     * @return False to hold the swing (the script stops the attack itself, as an RO bow with no ammo does)
     */
    [[nodiscard]] virtual bool OnPlayerBeforeAutoAttack(Player* /*player*/, Unit* /*victim*/, float& /*extraRange*/, bool& /*hasOffhandAttack*/) { return true; }

    /**
     * @brief MergedWorlds: called as an item's price at a vendor is worked out, for the vendor's list and for buying it, after the reputation discount.
     *
     * @param player Contains information about the Player buying
     * @param vendor Contains information about the vendor
     * @param vendorEntry The vendor list being sold from (the session's current vendor list, else the vendor's own entry)
     * @param itemID The item's entry
     * @param price The price of one, to be read and changed (mod-cityofheroes's store markups)
     */
    virtual void OnPlayerGetVendorItemPrice(Player const* /*player*/, Creature const* /*vendor*/, uint32 /*vendorEntry*/, uint32 /*itemID*/, uint32& /*price*/) { }

    /**
     * @brief MergedWorlds: asked which instance of a dungeon map a player going there is put in, after its own permanent bind and before its group leader's bind.
     *
     * @param player Contains information about the Player going there
     * @param mapId The map it goes to
     * @param difficulty The difficulty it goes at
     * @param instanceId The instance chosen, to be set (0: a new one)
     * @return False when the script chose (a City of Heroes mission's instance is its owner's, whoever leads the group)
     */
    [[nodiscard]] virtual bool OnPlayerGetDestinationInstanceId(Player* /*player*/, uint32 /*mapId*/, Difficulty /*difficulty*/, uint32& /*instanceId*/) { return true; }

    /**
     * @brief MergedWorlds: called for each player as the who list's cache is rebuilt (WhoListCacheMgr::Update, every few seconds on the world
     *        thread), for the world the player is in and the classes it shows there.
     *
     * @param player Contains information about the Player
     * @param info Starts as the core's: Azeroth, the player's zone, the character's class as the primary class and no secondary class.  A game
     *             module changes what is its own: its world's name and zone on its maps, the classes the player shows in its game
     */
    virtual void OnPlayerWhoListInfo(Player* /*player*/, WhoListWorldInfo& /*info*/) { }

    /**
     * @brief MergedWorlds class system: called after a player's class set (Primary, Secondary, Bonus class, role or alignment; MWClasses.h) changed,
     *        on the player's map thread, or on the world thread while the player is being loaded or a GM command runs.  Not called for the
     *        set the login loads, nor for a level change
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerClassSetChanged(Player* /*player*/) { }

    /**
     * @brief MergedWorlds class system (stage 6 chunk 6.2, MWDevNotes research 11 section 3.4): the states of the character's learned class spells
     *        changed in the world (a learned spell unlocked by a level, learned, unlearned, or taken out by a class set change), after the spell map
     *        and the client were brought up to date.  A module that derives state from known spells refreshes it here.  Not called while a login
     *        or a class switch's reload loads the spells (the login and the switch's end have their own hooks).  The player's own thread
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerClassSpellsChanged(Player* /*player*/) { }

    /**
     * @brief MergedWorlds (MWDevNotes research 34 D1855, research 37 D1950; CORE-QUEUE 8a, 34-A1): experience a class at its top would have had.
     *        For the Primary: called by Player::GiveXP inside its "level >= maxLevel" branch only, just before it returns: after every guard
     *        (alive, no-XP flags, loot recipient, world clamp, set fit, stock progress), after OnPlayerBeforeGetLevelForXPGain and the favored-zone
     *        factor.  Below the top GiveXP is unchanged and this is not called for the Primary.  Research 37 (37-E2): Player::AwardBodyExperience
     *        also calls it, only while MWExperience::AreSharesOn, with MW_CLASS_SLOT_SECONDARY (the part of a stock-curve Secondary's
     *        feed50 share, SecondaryShare percent of the Primary's gain, its record could not take because it is at its top: EverQuest AA; a WoW
     *        Secondary at its top takes nothing) and MW_CLASS_SLOT_BONUS (the UNSHARED raw amount, same game only, of an
     *        award the Primary takes, GiveXP's (and, O-315 T957/T958, exploration at the max while OnPlayerCanUseExperienceAtMax says yes), while the Primary is at GiveXP's top and not world-clamped (T953, T954/O-315); the module applies its own share, e.g. EverQuest.AA.BonusSharePercent).  The core sends no experience
     *        line here; the module that takes it sends its own.  The trial-account cap also lands in that branch, so the module tests its own
     *        class top.  The player's map thread (or the world thread, as GiveXP's callers)
     *
     * @param player Contains information about the Player
     * @param slot The class slot whose top it is, MWClassSlot (MWClasses.h): MW_CLASS_SLOT_PRIMARY (0) from GiveXP; MW_CLASS_SLOT_SECONDARY (1)
     *        and MW_CLASS_SLOT_BONUS (2) from Player::AwardBodyExperience.  The core enum, not the AA packet's slot numbers
     * @param xp The amount: the Primary's after the favored-zone factor (rest bonus is never used at the top); the Secondary's and the Bonus's
     *        as the feed worked them out (never a favored-zone or rest factor)
     * @param victim The kill, or nullptr (exploration, a battleground; a quest only when the top is below the server's maximum level: at the
     *        server's maximum RewardQuest pays money and never calls GiveXP, unless OnPlayerCanUseExperienceAtMax says a seated class can use
     *        the experience (O-315, gate on only): then the quest's GiveXP lands here for the Primary with victim nullptr)
     */
    virtual void OnPlayerGiveXPToProgression(Player* /*player*/, uint8 /*slot*/, uint32 /*xp*/, Unit* /*victim*/) { }

    /**
     * @brief MergedWorlds (MW-DEV 21.1, research 21 D904): a world's module appends its own currency entries to the list SMSG_MW_CURRENCIES
     *        (0x558) sends.  The core has put Azeroth's gold first.  Called from Player::Update after a change mark (Player::MarkCurrenciesChanged),
     *        on the player's MAP THREAD: read the player's own state only (its own memory and module data loaded for it), never world-thread data
     *        or another player's.  Append in the world's order (research 21 Q11); at most MW_CURRENCIES_MAX entries go out in all
     *
     * @param player Contains information about the Player
     * @param entries The list so far (MWCurrencies.h)
     */
    virtual void OnPlayerCollectWorldCurrencies(Player* /*player*/, std::vector<MWCurrencyEntry>& /*entries*/) { }

    /**
     * @brief MergedWorlds (research 37 D1948/D1956, 37-E2): may this class slot take its cross-world share of this award?  Asked by
     *        Player::AwardBodyExperience (only while MWExperience::AreSharesOn), after its own guards and the same-game rule (feed50), once for
     *        the Secondary (slot 1) when it has one and once for the Bonus (slot 2) on an award the Primary takes while the Primary is at its top.  Any script returning false vetoes that slot for this award
     *        (mod-everquest: a mentorship's level-adjusted character, D1956; mod-rowow: an in-form quest, Rev 1 A5; mod-cityofheroes: E5).
     *        Never asked for the Primary.  The player's map thread (or the world thread)
     *
     * @param player Contains information about the Player
     * @param slot MW_CLASS_SLOT_SECONDARY or MW_CLASS_SLOT_BONUS
     * @param award The award (MWExperience.h): world, body level, amount, source (PlayerXPSource), victim, primaryTakes, jobAmount (feed50)
     * @return False to give that slot nothing from this award; default true
     */
    [[nodiscard]] virtual bool OnPlayerCanEarnClassShare(Player* /*player*/, uint8 /*slot*/, MWXPAward const& /*award*/) { return true; }

    /**
     * @brief MergedWorlds (research 37, 37-E2; owner question O-315 answered T957, design T958): can a seated class still use experience while
     *        the Primary is at the server's maximum level?  Asked by Player::HasUsableExperienceAtMax, only while MWExperience::AreSharesOn
     *        (the gate), at most once per quest reward (Player::RewardQuest, when GetLevel() >= MaxPlayerLevel) and once per area
     *        discovered at the max or at mod-everquest's LevelCap park (the exploration branch).  True from any script wins: the quest then pays
     *        its experience (Player::GiveXP: the Primary's top branch, the Secondary's share and the Bonus's AA) and not the max-level gold, and the
     *        exploration award is handed to the entry as one the Primary takes (so the Bonus may earn).  The world clamp, an owned Primary
     *        (IsLevelStockProgress) and OnPlayerShouldBeRewardedWithMoneyInsteadOfExp still pay gold (+ the Secondary's share), whatever this says.
     *        Contract: mod-everquest answers it (37-E4): true when a seated EverQuest class, the Secondary (slot 1) or the Bonus (slot 2), can still
     *        earn from experience: below its level top, or at it and not at its AA top (WillCreditAA / IsClassAtAATop).  Other modules leave it
     *        alone (T958: a Ragnarok or City of Heroes Secondary keeps gold + share).  A module that answers true must not also answer
     *        OnPlayerShouldBeRewardedWithMoneyInsteadOfExp true for the same player (that hook is OR'ed in and would pay gold anyway).
     *        A PURE QUERY (review E2 S2): no state changes, no packets, no log above DEBUG, no OnPlayerBeforeGetLevelForXPGain side effects.
     *        The player's map thread (or the world thread)
     *
     * @param player Contains information about the Player
     * @return True when a seated class can use the experience; default false (stock: the max-level gold)
     */
    [[nodiscard]] virtual bool OnPlayerCanUseExperienceAtMax(Player const* /*player*/) { return false; }

    /**
     * @brief MergedWorlds Meta Progression (research 30 D1322, 30-M3a-core): the Meta bonus vector changed and the core has applied its own read
     *        sites (UpdateAllStats with max health, the pools' maximums and the stored crit and hit chances; the run, swim and flight speeds;
     *        the attack timers; the controlled units' max health).  Read the totals through Player::GetMetaBonus(MWMetaStat) (MWMeta.h's 128-slot
     *        register: each id's unit kind and world set in GetMWMetaStatInfo; after the caps and the PvP scale, which skips keystones) and work
     *        out your world's own numbers again (Ragnarok's status calc and its 51-56 points, City of Heroes' attribute totals, the keystone
     *        handlers).  Read only the ids whose world set names your world.  Never apply max health (1, 32, 33) or a pool's maximum (2, 34-38)
     *        yourself: the core applies them after OnPlayerAfterUpdateMaxHealth and OnPlayerAfterUpdateMaxPower (30-M3b-core contract, SHARED.md).
     *        Called only on a real change, in the world: after the login's first update (the vector itself is
     *        ready before OnPlayerBeforeLoadActions), at the end of a class switch, after an apply, a reset, a spec switch landing, a role change,
     *        combat entered or left with an out-of-combat effect in the layout (at the next update, never inside the combat state change), a
     *        battleground or arena map with a PvP scale, a tune.  Not at a game form's start or end: the vector does not change there (the core
     *        works its own form-dependent numbers out again then, without this hook).  The player's map thread (or the world thread while the maps are idle)
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerMetaBonusChanged(Player* /*player*/) { }

    /**
     * @brief MergedWorlds (research 34 D1624, 34-A1): just before Player::_LoadActions in the two loads that build a character's action bar: the
     *        login (Player::LoadFromDB) and a class switch's reload.  A module that grants temporary spells grants them here, so their action
     *        buttons survive the relog and the switch (_LoadActions drops a button whose spell is not known).  At the switch the class set is
     *        already the new one.  Not called for a talent spec swap's action load (HandleLoadActionsSwitchSpec, Player::LoadActions): the
     *        spells learned before stay learned through it
     *
     * @param player Contains information about the Player
     */
    virtual void OnPlayerBeforeLoadActions(Player* /*player*/) { }

    /**
     * @brief MergedWorlds (research 34 D1640, 34-A1): a progression message from the client, CMSG_MW_EQ_AA_REQUEST (0x57A) or CMSG_MW_EQ_AA_APPLY
     *        (0x57B); packet.GetOpcode() tells which.  The core reads nothing of it and answers nothing: the module that owns the opcode reads it
     *        (from the start), checks it, rate-limits it and answers.  The world thread with no map updating (PROCESS_THREADUNSAFE), so the
     *        module may learn spells, apply auras and wait for its transactions
     *
     * @param player Contains information about the Player
     * @param packet The message, read position at its first byte
     */
    virtual void OnPlayerProgressionPacket(Player* /*player*/, WorldPacket& /*packet*/) { }

    /**
     * @brief MergedWorlds (research 35 D1821, CORE-QUEUE 8c; MWProgression.h): the Progression summary is being built, after the core's rows (the seated
     *        classes in slot order, the WoW slots' kinds 1-3, the pet's kind 2, experience of stock-curve classes).  Add your world's system to your
     *        class's row (summary.FindClass(world, key)->GetOrAddSystem(kind)), fill a world-owned class's xp and xpForNext (and Ragnarok's job
     *        fields), or append a row (a dormant record: slot MW_PROGRESSION_SLOT_DORMANT, read-only).  A row's slot is the WIRE numbering (1-4).
     *        Call Player::MarkProgressionSummaryDirty when a number you add changes, never from inside this hook (a mark made here is cleared).
     *        The player's own thread (the world thread for the GM's .mwinv progression, which builds without sending); called at most once a second,
     *        and for a 0x57D answer
     *
     * @param player Contains information about the Player
     * @param summary The summary to add to
     */
    virtual void OnPlayerProgressionSummary(Player* /*player*/, MWProgressionSummary& /*summary*/) { }

    /**
     * @brief MW-DEV 68a (PLAN-67a68a Rev 2 section 3.2; MWClasses.h MWClassBook): SMSG_MW_CLASS_BOOK is being built.  Set the stage of your world's
     *        held classes, add the identities waiting to be imported and (T1374) to setAside the classes with an old level but no record yet; the core
     *        sends what you filled (waiting capped at 32, held and setAside together at 128).  Memory only: called
     *        on the player's own thread or on the world thread while the maps are idle, so never query the database here
     *
     * @param player Contains information about the Player
     * @param book The book to fill
     */
    virtual void OnPlayerBuildClassBook(Player* /*player*/, MWClassBook& /*book*/) { }

    /**
     * @brief MergedWorlds (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h): a command from the stock pet frame or bar to a module guardian the player
     *        owns, called first from HandlePetAction, HandlePetCastSpellOpcode, HandlePetStopAttack and HandlePetSpellAutocastOpcode, and only when
     *        the unit the client named is a module guardian of the player (MWModuleGuardians::IsOwnedBy); any other unit takes the stock path and
     *        never comes here.  Answer only for your own world (MWModuleGuardians::GetWorld(pet)); the first script that returns true ends the
     *        call.  Handled: the core does nothing more, and never fans the command out to other guardians (do it with
     *        MWModuleGuardians::ForEachOwned).  Not handled by any script: the stock path runs as if the hook were not there.  A handled pet spell
     *        must be ended: a real cast with the guardian as caster, or MWModuleGuardians::EndPetCast (from CMSG_PET_ACTION, SPELL_CAST_OK may also
     *        leave the client's cooldown to run).  The player's map thread, or the world thread while every map is idle
     *
     * @param player The owner who sent the command
     * @param pet The unit the client named (normally the pet frame's holder; any module guardian the player owns passes, e.g. from a module's
     *        own window); called once, never once per controlled unit
     * @param flag The packet's ActiveStates (ACT_COMMAND, ACT_REACTION, ACT_ENABLED, ACT_DISABLED, ACT_PASSIVE), or MW_PET_COMMAND_STOP_ATTACK,
     *        MW_PET_COMMAND_AUTOCAST_ON, MW_PET_COMMAND_AUTOCAST_OFF (only from their own sites, never from CMSG_PET_ACTION)
     * @param actionOrSpell COMMAND_* for ACT_COMMAND, REACT_* for ACT_REACTION, else the spell (0 for MW_PET_COMMAND_STOP_ATTACK)
     * @param target The unit target, may be empty; not checked by the core
     * @param dest The ground destination of a pet spell from CMSG_PET_CAST_SPELL (AttributesEx4 0x20), else nullptr; not checked by the core.
     *        Valid only during the call: copy it, never keep the pointer
     * @return true when handled
     */
    [[nodiscard]] virtual bool OnPlayerBeforePetCommand(Player* /*player*/, Unit* /*pet*/, uint8 /*flag*/, uint32 /*actionOrSpell*/, ObjectGuid /*target*/,
        Position const* /*dest*/) { return false; }

    /**
     * @brief MergedWorlds research 18 chunk 18.4a (MWDevNotes research\18-4-PLAN-Rev1.md B.2): a creation that carries the core create block,
     *        after the core's own checks of sections 1, 4 and 5 passed, before Player::Create.  All or nothing: one false refuses the creation
     *        (CHAR_CREATE_ERROR; the core logs one INFO line with reason).  A module that is off returns true (and logs its own sections as ignored).
     *        Called on the world thread (the session's query callback); read only startup-loaded data, take no lock.  Sections: info.GetMWCreate()
     *        (GetSection(id), GetClass(world), GetIdentity(world)); a not-offered world's entries are already dropped
     * @return false to refuse, with reason set
     */
    [[nodiscard]] virtual bool CanCreateCharacterWithSections(WorldSession* /*session*/, CharacterCreateInfo const& /*info*/, std::string& /*reason*/) { return true; }

    /**
     * @brief MW-DEV T1316: after the character list and the class list went out to a client that announced the framed list, on the world thread, at every
     *        list.  For what a module knows of the account: a class it may not take yet (WorldSession::SendMWClosedClasses).  No blocking read: queue
     *        an async query on session->GetQueryProcessor(), whose callbacks end with the session
     */
    virtual void OnMWCharacterListSent(WorldSession* /*session*/) { }

    /**
     * @brief MergedWorlds T1330: worn items, or items in the class rows, fell asleep or woke (Item::IsAsleep), all switches of that moment done.  For
     *        what a module works out from the worn items by itself.  No equip or unequip hook is called for an item that stays where it is
     */
    virtual void OnPlayerMWWornItemMarksChanged(Player* /*player*/) { }

    /**
     * @brief MergedWorlds research 18 chunk 18.4a (plan B.3): right after the new character's SaveToDB, before the creation's transaction commits,
     *        only for a creation with the core create block.  Rows appended to trans commit (or fail) with the character.  The world thread.
     *        player->GetMWCreateBlock() holds the block
     */
    virtual void OnPlayerCreateSave(Player* /*player*/, CharacterDatabaseTransaction /*trans*/) { }

    /**
     * @brief MergedWorlds MW-DEV 18.27 1A (PLAN-1827-1 sections 4.1 and 11; Handlers\MWCharacterService.h): the character service at the character
     *        list (type 1: a Full reset of an offline character with MW_AT_LOGIN_FULL_RESET; type 2, 18.27 piece 2: a Race change with
     *        MW_AT_LOGIN_RACE_CHANGE, whose genders, roles, alignment, worlds and held classes the core has checked against the stored ones: check
     *        and write the looks only, section 5's classes are no choice), after the core's checks passed (CheckMWCreateBlock,
     *        the set-up worlds, the Death Knight rule), before its transaction.  All or nothing: one false refuses the whole service (0x70/5;
     *        the core logs one INFO line with reason) and nothing is written.  A module that is off returns true (and logs its sections as
     *        ignored, D515).  The world thread (the session's query callback); no blocking reads: read only startup-loaded data (a module's
     *        own reads join the service's async read later, 1D's seam).  info is filled as a creation's: GetRace() (the stored WoW race in 1A),
     *        GetGender(), GetClass() (section 5's world 0 class), GetMWCreate() (a not-offered world's entries already dropped), GetModData();
     *        GetName() is empty (the name is kept)
     * @return false to refuse, with reason set
     */
    [[nodiscard]] virtual bool CanMWCharacterService(uint32 /*accountId*/, ObjectGuid /*guid*/, uint8 /*type*/, CharacterCreateInfo const& /*info*/,
        std::string& /*reason*/) { return true; }

    /**
     * @brief MergedWorlds MW-DEV 18.27 1A: the character service's transaction, after the core's own rows (the look and gender, the identities,
     *        the service picks) and before the at_login update.  Rows appended to trans commit (or fail) with the service.  The character is
     *        offline, so there is no Player.  The world thread; no blocking reads
     */
    virtual void OnMWCharacterService(ObjectGuid /*guid*/, uint8 /*type*/, CharacterCreateInfo const& /*info*/, CharacterDatabaseTransaction /*trans*/) { }

    /**
     * @brief MergedWorlds MW-DEV 18.27 1D: phase 1 of op 0's module seam (the state answer of MSG_MW_CHARACTER_SERVICE), as the framed list's
     *        looks seam: add your statements to the state read with holder.AddModuleQuery(world, tag, stmt).  The character is offline (or at
     *        least not this session's); the world thread; no blocking reads
     */
    virtual void OnMWCharacterServiceStateQuery(MWCharacterServiceStateHolder& /*holder*/, ObjectGuid /*guid*/) { }

    /**
     * @brief MergedWorlds MW-DEV 18.27 1D: phase 2: read your results back (holder.GetModuleResult(world, tag)) and append your section to
     *        sections ({ id, bytes }; 2 and 3 are the create block's own; module state sections are 16-63, registered in SHARED).  The core
     *        drops a duplicate id, an id outside 2-63 and what would take the sections past MW_CHARACTER_SERVICE_STATE_MODULE_MAX bytes
     *        (headers included), one WARN each.  The world thread.  MW-DEV 18.27b: op 1 runs phases 1 and 2 too, for its guard (a set-up world's
     *        section missing refuses it with 0x70/9)
     */
    virtual void OnMWCharacterServiceState(MWCharacterServiceStateHolder const& /*holder*/, ObjectGuid /*guid*/, std::vector<MWStateSection>& /*sections*/) { }

    /**
     * @brief MergedWorlds MW-DEV 18.27 old profiles (PLAN-1827-OLD part B): op 0 only, after its read: name your world's classes when the character's
     *        are only in rows older than the class system (your own rows, by holder.GetModuleResult; the core's by holder.GetPreparedResult).  The
     *        core ignores a world that has class records.  Nothing is written.  The world thread; no blocking reads.
     *        A holder's result is one cursor and the core has walked QUERY_IDENTITY and QUERY_CLASS to their end: Fetch() on them asserts
     */
    virtual void OnMWCharacterServiceOldClasses(MWCharacterServiceStateHolder const& /*holder*/, ObjectGuid /*guid*/, std::vector<MWOldWorldClasses>& /*oldClasses*/) { }

    /**
     * @brief MergedWorlds MW-DEV 18.27b (PLAN-1827b 2.1): op 1's module check with the stored state: after the state read (holder, as op 0's:
     *        read your own rows back with holder.GetModuleResult(world, tag)), the guard and CanMWCharacterService, before the transaction.  All
     *        or nothing, as CanMWCharacterService (false: 0x70/5 with reason).  The world thread; no blocking reads; the holder is read only
     * @return false to refuse, with reason set
     */
    [[nodiscard]] virtual bool CanMWCharacterServiceWithState(uint32 /*accountId*/, ObjectGuid /*guid*/, uint8 /*type*/, CharacterCreateInfo const& /*info*/,
        MWCharacterServiceStateHolder const& /*holder*/, std::string& /*reason*/) { return true; }

    /**
     * @brief MergedWorlds MW-DEV 18.27b: op 1's transaction with the stored state, right after OnMWCharacterService: rows that depend on what is
     *        stored (mod-rowow's gendered job remap reads the stored Midgard gender).  The character is offline; the world thread; no blocking reads
     */
    virtual void OnMWCharacterServiceWithState(ObjectGuid /*guid*/, uint8 /*type*/, CharacterCreateInfo const& /*info*/, MWCharacterServiceStateHolder const& /*holder*/,
        CharacterDatabaseTransaction /*trans*/) { }

    /**
     * @brief MergedWorlds (O-295): a .pdump load needs a new id for a module id column (GUID_TYPE_MODULE_ID in PlayerDump.cpp's DumpTables).  Asked
     *        once per (kind, oldId) in a load: every table and column of that kind then takes the same new id (oldId 0 is never asked: it stays 0).
     *        Answer only for your own kinds, from your own counter (never a MAX() query); the id is spent even if the load then fails.  The first
     *        script that returns true answers.  When none does, the load fails (DUMP_FILE_BROKEN, one server.pdump ERROR line).  The thread that
     *        runs the .pdump load command; nothing of the load is committed yet
     *        Contract: the guid key columns of character-keyed tables already take newCharGuid as a character guid, so a kind whose ids
     *        include the character guid itself (mod-rowow's "rowow_identity", slot 1) must answer newCharGuid when oldId == oldCharGuid.
     *        Check the kind first: another kind's id ("rowow_pet") can equal the character guid by chance and must get its own new id
     *
     * @param kind The id space DumpTables names (mod-rowow: "rowow_identity", "rowow_pet")
     * @param table The table being loaded, for logs
     * @param column The column being remapped, for logs
     * @param oldId The id in the dump
     * @param oldCharGuid The dumped character's guid
     * @param newCharGuid The loaded character's guid
     * @param inDumpSet (Rev 3) true when the dump carries oldId as one of the character's own ids of kind: it is a ModuleIdSources value in the
     *        dump's rows, or the key of one of the dump's DTT_MODULE_ID_TABLE rows of kind (PlayerDumpIdMaps::DumpModuleIds).  false: a foreign id,
     *        named by a carried row but not the character's (mod-rowow: the seller's identity owning a traded egg's pet); a module may adopt it,
     *        e.g. answer newCharGuid, and every foreign id it adopts so maps to that one new id (the map is still per (kind, oldId))
     * @param newId The new id (not 0)
     * @return true when newId is set
     */
    [[nodiscard]] virtual bool OnPlayerDumpAllocateModuleId(std::string const& /*kind*/, std::string const& /*table*/, std::string const& /*column*/, uint32 /*oldId*/,
        uint32 /*oldCharGuid*/, uint32 /*newCharGuid*/, bool /*inDumpSet*/, uint32& /*newId*/) { return false; }

    /**
     * @brief MergedWorlds (O-295): a .pdump load has put every row of the dump into trans, before the commit.  Rows a module appends to trans commit
     *        (or fail) with the character.  Fix what the core cannot read: maps.Items, maps.Pets and maps.GetNewModuleId(kind, oldId) give the new
     *        ids (mod-rowow: its pet egg's enchantment, by the egg's new item guid).  Called for every load, also one with none of your tables
     *
     * @param newCharGuid The loaded character's guid
     * @param maps The load's old -> new ids, and maps.OldCharGuid
     * @param trans The load's transaction
     */
    virtual void OnPlayerDumpLoaded(uint32 /*newCharGuid*/, PlayerDumpIdMaps const& /*maps*/, CharacterDatabaseTransaction /*trans*/) { }

    /**
     * @brief MergedWorlds (O-295 Rev 3): a .pdump write asks for the ids of one module id kind its sources cannot find (ModuleIdSources in
     *        PlayerDump.cpp).  The dump writes the DTT_MODULE_ID_TABLE rows whose key is in the kind's set: the sources' ids plus every id added here
     *        (0 is dropped).  Asked once per kind per dump, in ModuleIdKinds order, after the sources pass: collected then holds every earlier kind
     *        complete (mod-rowow: "rowow_identity" before "rowow_pet") and this kind's source ids.  Add only ids of your own kinds; a kind with no
     *        answer and no source has no rows.  The thread that runs the .pdump write command; read with synchronous CharacterDatabase queries
     *        (mod-rowow's "rowow_pet": the PetIDs of the character's eggs, traded ones included, and its hatched pets)
     *
     * @param kind The id space DumpTables names (mod-rowow: "rowow_identity", "rowow_pet")
     * @param charGuid The dumped character's guid
     * @param collected The ids collected so far: CharGuid, Items, Pets, Mails, ModuleIds (GetModuleIds(kind), Contains(kind, id))
     * @param ids Add this kind's ids here (starts empty; shared by every script)
     */
    virtual void OnPlayerDumpCollectModuleIds(std::string const& /*kind*/, uint32 /*charGuid*/, PlayerDumpIdSets const& /*collected*/, std::set<uint32>& /*ids*/) { }
};

#endif
