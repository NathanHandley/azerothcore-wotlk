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

#ifndef _PLAYER_H
#define _PLAYER_H

#include "ArenaTeam.h"
#include "Battleground.h"
#include "CharmInfo.h"
#include "CharacterCache.h"
#include "CinematicMgr.h"
#include "DBCStores.h"
#include "EQMount.h"
#include "DatabaseEnvFwd.h"
#include "EnumFlag.h"
#include "GroupReference.h"
#include "InstanceSaveMgr.h"
#include "Item.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "MWClasses.h"
#include "MWCurrencies.h"
#include "MWCreateBlock.h"
#include "MWLoginIdentityState.h"
#include "MapReference.h"
#include "ObjectMgr.h"
#include "Optional.h"
#include "PetDefines.h"
#include "PlayerSettings.h"
#include "PlayerTaxi.h"
#include "QuestDef.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "TradeData.h"
#include "Unit.h"
#include "WorldSession.h"
#include <array>
#include <atomic>
#include <bitset>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <vector>
#include <initializer_list>

struct CreatureTemplate;
struct Mail;
struct PlayerSaveValues;
struct TrainerSpell;
struct VendorItem;

class AchievementMgr;
class ReputationMgr;
class Channel;
class CharacterCreateInfo;
class Creature;
class DynamicObject;
class Group;
class Guild;
class OutdoorPvP;
class Pet;
class PlayerMenu;
struct MWProgressionSummary; // MergedWorlds (CORE-QUEUE 8c): MWProgression.h
struct MWXPAward;            // MergedWorlds (research 37, 37-E2): MWExperience.h
class PlayerSocial;
class SpellCastTargets;
class UpdateMask;

typedef std::deque<Mail*> PlayerMails;
typedef void(*bgZoneRef)(Battleground*, WorldPackets::WorldState::InitWorldStates&);

#define PLAYER_MAX_SKILLS           127
#define PLAYER_MAX_DAILY_QUESTS     25
#define PLAYER_EXPLORED_ZONES_SIZE  128

// corpse reclaim times
#define DEATH_EXPIRE_STEP (5*MINUTE)
#define MAX_DEATH_COUNT 3

#define PLAYER_SKILL_INDEX(x)       (PLAYER_SKILL_INFO_1_1 + ((x)*3))
#define PLAYER_SKILL_VALUE_INDEX(x) (PLAYER_SKILL_INDEX(x)+1)
#define PLAYER_SKILL_BONUS_INDEX(x) (PLAYER_SKILL_INDEX(x)+2)

#define SKILL_VALUE(x)         PAIR32_LOPART(x)
#define SKILL_MAX(x)           PAIR32_HIPART(x)
#define MAKE_SKILL_VALUE(v, m) MAKE_PAIR32(v, m)

#define SKILL_TEMP_BONUS(x)    int16(PAIR32_LOPART(x))
#define SKILL_PERM_BONUS(x)    int16(PAIR32_HIPART(x))
#define MAKE_SKILL_BONUS(t, p) MAKE_PAIR32(t, p)

// Note: SPELLMOD_* values is aura types in fact
enum SpellModType
{
    SPELLMOD_FLAT         = 107,                            // SPELL_AURA_ADD_FLAT_MODIFIER
    SPELLMOD_PCT          = 108                             // SPELL_AURA_ADD_PCT_MODIFIER
};

// 2^n values, Player::m_isunderwater is a bitmask. These are Trinity internal values, they are never send to any client
enum PlayerUnderwaterState
{
    UNDERWATER_NONE                     = 0x00,
    UNDERWATER_INWATER                  = 0x01,             // terrain type is water and player is afflicted by it
    UNDERWATER_INLAVA                   = 0x02,             // terrain type is lava and player is afflicted by it
    UNDERWATER_INSLIME                  = 0x04,             // terrain type is lava and player is afflicted by it
    UNDERWATER_INDARKWATER              = 0x08,             // terrain type is dark water and player is afflicted by it

    UNDERWATER_EXIST_TIMERS             = 0x10
};

enum BuyBankSlotResult
{
    ERR_BANKSLOT_FAILED_TOO_MANY    = 0,
    ERR_BANKSLOT_INSUFFICIENT_FUNDS = 1,
    ERR_BANKSLOT_NOTBANKER          = 2,
    ERR_BANKSLOT_OK                 = 3
};

enum PlayerSpellState
{
    PLAYERSPELL_UNCHANGED = 0,
    PLAYERSPELL_CHANGED   = 1,
    PLAYERSPELL_NEW       = 2,
    PLAYERSPELL_REMOVED   = 3,
    PLAYERSPELL_TEMPORARY = 4
};

struct PlayerSpell
{
    PlayerSpellState State : 7; // UPPER CASE TO CAUSE CONSOLE ERRORS (CHECK EVERY USAGE)!
    bool Active            : 1; // UPPER CASE TO CAUSE CONSOLE ERRORS (CHECK EVERY USAGE)! lower rank of a spell are not useable, but learnt
    uint8 specMask         : 8;
    bool IsInSpec(uint8 spec) const { return (specMask & (1 << spec)); }   // MW-DEV 75a: const (Player::IsInitialSpellsEntry)
};

struct PlayerTalent
{
    PlayerSpellState State : 8; // UPPER CASE TO CAUSE CONSOLE ERRORS (CHECK EVERY USAGE)!
    uint8 specMask         : 8;
    uint32 talentID;
    bool inSpellBook;
    // MergedWorlds stage 6 chunk 6.4b (MWDevNotes research 11a section 3.1): the rank spell that is IN EFFECT for this entry: the entry's own rank
    // spell when nothing of it is held, a lower rank's spell when its last points are outside its class's allowance, 0 when none of it is in
    // effect or the entry is not in the active spec.  Worked out in memory by Player::UpdateHeldTalents, never saved, never sent as the talent's
    // rank (SMSG_TALENTS_INFO carries the real rank).  Code that applies or tests a talent's effect reads this; code about the build reads the key
    uint32 effectSpell = 0;
    bool IsInSpec(uint8 spec) { return (specMask & (1 << spec)); }
};

enum TalentTree // talent tabs
{
    TALENT_TREE_WARRIOR_ARMS = 161,
    TALENT_TREE_WARRIOR_FURY = 164,
    TALENT_TREE_WARRIOR_PROTECTION = 163,
    TALENT_TREE_PALADIN_HOLY = 382,
    TALENT_TREE_PALADIN_PROTECTION = 383,
    TALENT_TREE_PALADIN_RETRIBUTION = 381,
    TALENT_TREE_HUNTER_BEAST_MASTERY = 361,
    TALENT_TREE_HUNTER_MARKSMANSHIP = 363,
    TALENT_TREE_HUNTER_SURVIVAL = 362,
    TALENT_TREE_ROGUE_ASSASSINATION = 182,
    TALENT_TREE_ROGUE_COMBAT = 181,
    TALENT_TREE_ROGUE_SUBTLETY = 183,
    TALENT_TREE_PRIEST_DISCIPLINE = 201,
    TALENT_TREE_PRIEST_HOLY = 202,
    TALENT_TREE_PRIEST_SHADOW = 203,
    TALENT_TREE_DEATH_KNIGHT_BLOOD = 398,
    TALENT_TREE_DEATH_KNIGHT_FROST = 399,
    TALENT_TREE_DEATH_KNIGHT_UNHOLY = 400,
    TALENT_TREE_SHAMAN_ELEMENTAL = 261,
    TALENT_TREE_SHAMAN_ENHANCEMENT = 263,
    TALENT_TREE_SHAMAN_RESTORATION = 262,
    TALENT_TREE_MAGE_ARCANE = 81,
    TALENT_TREE_MAGE_FIRE = 41,
    TALENT_TREE_MAGE_FROST = 61,
    TALENT_TREE_WARLOCK_AFFLICTION = 302,
    TALENT_TREE_WARLOCK_DEMONOLOGY = 303,
    TALENT_TREE_WARLOCK_DESTRUCTION = 301,
    TALENT_TREE_DRUID_BALANCE = 283,
    TALENT_TREE_DRUID_FERAL_COMBAT = 281,
    TALENT_TREE_DRUID_RESTORATION = 282
};

#define SPEC_MASK_ALL 255

// Spell modifier (used for modify other spells)
struct SpellModifier
{
    SpellModifier(Aura* _ownerAura = nullptr) : op(SPELLMOD_DAMAGE), type(SPELLMOD_FLAT), value(0), mask(), spellId(0), ownerAura(_ownerAura) {}

    SpellModOp op;
    SpellModType type;
    int32 value;
    flag96 mask;
    uint32 spellId;
    Aura* const ownerAura;
};

typedef std::unordered_map<uint32, PlayerTalent*> PlayerTalentMap;
typedef std::unordered_map<uint32, PlayerSpell*> PlayerSpellMap;
typedef std::unordered_set<SpellModifier*> SpellModContainer;

// MergedWorlds stage 5 (chunk 5.5c): the spell families of the active WoW classes other than the class byte's (Player::GetSpellModOtherClientFamilies)
struct MWSpellModFamilies
{
    static constexpr uint32 MAX = 4;
    uint32 count = 0;
    uint32 family[MAX] = { };

    [[nodiscard]] bool Has(uint32 spellFamily) const
    {
        for (uint32 i = 0; i < count; ++i)
            if (family[i] == spellFamily)
                return true;
        return false;
    }
};

typedef GuidList WhisperListContainer;

struct SpellCooldown
{
    uint32 end;
    uint16 category;
    uint32 itemid;
    uint32 maxduration;
    bool sendToSpectator: 1;
    bool needSendToClient: 1;
};

typedef std::map<uint32, SpellCooldown> SpellCooldowns;
typedef std::unordered_map<uint32 /*instanceId*/, time_t/*releaseTime*/> InstanceTimeMap;

enum ActionButtonUpdateState
{
    ACTIONBUTTON_UNCHANGED = 0,
    ACTIONBUTTON_CHANGED   = 1,
    ACTIONBUTTON_NEW       = 2,
    ACTIONBUTTON_DELETED   = 3
};

enum ActionButtonType
{
    ACTION_BUTTON_SPELL     = 0x00,
    ACTION_BUTTON_C         = 0x01,                         // click?
    ACTION_BUTTON_EQSET     = 0x20,
    ACTION_BUTTON_MW_OUTFIT = 0x30,                         // MW-DEV 66e-2 (66e design 7.2, D717, Q-I1): a transmog outfit, action = world << 8 | index.  Lane UI's
                                                            // client check: every type test compares the whole top nibble, so 0x30 is safe; never use 0x31-0x3F
    ACTION_BUTTON_MACRO     = 0x40,
    ACTION_BUTTON_CMACRO    = ACTION_BUTTON_C | ACTION_BUTTON_MACRO,
    ACTION_BUTTON_ITEM      = 0x80
};

enum QuestSound
{
    QUEST_SOUND_FAILURE = 847
};

#define ACTION_BUTTON_ACTION(X) (uint32(X) & 0x00FFFFFF)
#define ACTION_BUTTON_TYPE(X)   ((uint32(X) & 0xFF000000) >> 24)
#define MAX_ACTION_BUTTON_ACTION_VALUE (0x00FFFFFF+1)

struct ActionButton
{
    ActionButton()  = default;

    uint32 packedData{0};
    ActionButtonUpdateState uState{ACTIONBUTTON_NEW};
    // MergedWorlds 29-E1 (research 29 section 3.3, D1200): the Ability Link partner spell this button's trigger carries, 0 none.  Saved in
    // character_action.link_spell; a new action on the button (or its removal) clears it
    uint32 linkSpell{0};
    // MergedWorlds 29-L C3 (PLAN-29L 2.2, 2.4, 2.5): the link's target mode (MWAbilityLink::TargetMode, 0 the pair's default) and its two settings
    // (MWAbilityLink::LinkFlag: bit 0 Prevent Cast, bit 1 Skip on CC).  character_action.link_mode / link_flags; cleared with the link
    uint8 linkMode{0};
    uint8 linkFlags{0};

    // helpers
    [[nodiscard]] ActionButtonType GetType() const { return ActionButtonType(ACTION_BUTTON_TYPE(packedData)); }
    [[nodiscard]] uint32 GetAction() const { return ACTION_BUTTON_ACTION(packedData); }
    void SetActionAndType(uint32 action, ActionButtonType type)
    {
        uint32 newData = action | (uint32(type) << 24);
        if (newData != packedData || uState == ACTIONBUTTON_DELETED)
        {
            packedData = newData;
            linkSpell = 0;  // MergedWorlds 29-E1: another action (or the button re-made after a removal) drops the link (spec 3.3, design check S2)
            linkMode = 0;   // MergedWorlds 29-L C3: and its mode and settings
            linkFlags = 0;
            if (uState != ACTIONBUTTON_NEW)
                uState = ACTIONBUTTON_CHANGED;
        }
    }
    // MergedWorlds 29-E1: marks the row changed only when the link differs, so a load or an unchanged set never rewrites it.  29-L C3: the mode and
    // the settings are part of the link (a change of either alone marks the row changed; an unlink, partner 0, stores 0 and 0)
    void SetLinkSpell(uint32 partner, uint8 mode = 0, uint8 flags = 0)
    {
        if (!partner)
            mode = flags = 0;
        if (partner != linkSpell || mode != linkMode || flags != linkFlags)
        {
            linkSpell = partner;
            linkMode = mode;
            linkFlags = flags;
            if (uState != ACTIONBUTTON_NEW)
                uState = ACTIONBUTTON_CHANGED;
        }
    }
};

#define  MAX_ACTION_BUTTONS 144                             //checked in 3.2.0

typedef std::map<uint8, ActionButton> ActionButtonList;

struct PlayerCreateInfoItem
{
    PlayerCreateInfoItem(uint32 id, uint32 amount) : item_id(id), item_amount(amount) {}

    uint32 item_id;
    uint32 item_amount;
};

typedef std::list<PlayerCreateInfoItem> PlayerCreateInfoItems;

struct PlayerClassLevelInfo
{
    PlayerClassLevelInfo()  = default;
    uint32 basehealth{0};
    uint32 basemana{0};
};

struct PlayerClassInfo
{
    PlayerClassInfo()  = default;

    PlayerClassLevelInfo* levelInfo{nullptr};                        //[level-1] 0..MaxPlayerLevel-1
};

struct PlayerLevelInfo
{
    PlayerLevelInfo()
    {
        stats.fill(0);
    }

    std::array<uint32, MAX_STATS> stats = { };
};

typedef std::list<uint32> PlayerCreateInfoSpells;

struct PlayerCreateInfoAction
{
    PlayerCreateInfoAction()  = default;
    PlayerCreateInfoAction(uint8 _button, uint32 _action, uint8 _type) : button(_button), type(_type), action(_action) {}

    uint8 button{0};
    uint8 type{0};
    uint32 action{0};
};

typedef std::list<PlayerCreateInfoAction> PlayerCreateInfoActions;

struct PlayerCreateInfoSkill
{
    uint16 SkillId;
    uint16 Rank;
};

typedef std::list<PlayerCreateInfoSkill> PlayerCreateInfoSkills;

struct PlayerInfo
{
    // existence checked by displayId != 0
    PlayerInfo()  = default;

    uint32 mapId{0};
    uint32 areaId{0};
    float positionX{0.0f};
    float positionY{0.0f};
    float positionZ{0.0f};
    float orientation{0.0f};
    uint16 displayId_m{0};
    uint16 displayId_f{0};
    PlayerCreateInfoItems item;
    PlayerCreateInfoSpells customSpells;
    PlayerCreateInfoSpells  castSpells;
    PlayerCreateInfoActions action;
    PlayerCreateInfoSkills skills;

    PlayerLevelInfo* levelInfo{nullptr};                             //[level-1] 0..MaxPlayerLevel-1
};

struct PvPInfo
{
    PvPInfo()  = default;

    bool IsHostile{false};
    bool IsInHostileArea{false};               ///> Marks if player is in an area which forces PvP flag
    bool IsInNoPvPArea{false};                 ///> Marks if player is in a sanctuary or friendly capital city
    bool IsInFFAPvPArea{false};                ///> Marks if player is in an FFAPvP area (such as Gurubashi Arena)
    time_t EndTimer{0};                        ///> Time when player unflags himself for PvP (flag removed after 5 minutes)
    time_t FFAPvPEndTimer{0};                  ///> Time when player unflags himself for FFA PvP (flag removed after 30 sec)
};

// MW-DEV 75a (PLAN-75a Rev 1 MF2): which arrival Player::SendInitialPacketsBeforeAddToMap serves, so SMSG_MW_SPELL_OWNERS (0x560) goes with the right
// why: the login and a reconnect forced, a far teleport only when the list differs from the last one sent.  No default: every caller names its own
enum MWInitialPacketsReason : uint8
{
    MW_INITIAL_PACKETS_LOGIN        = 0,    // CharacterHandler: HandlePlayerLogin
    MW_INITIAL_PACKETS_RECONNECT    = 1,    // CharacterHandler: a reconnect to a character still in the world
    MW_INITIAL_PACKETS_TELEPORT     = 2     // MovementHandler: every far teleport (MSG_MOVE_WORLDPORT_ACK)
};

enum DuelState
{
    DUEL_STATE_CHALLENGED,
    DUEL_STATE_COUNTDOWN,
    DUEL_STATE_IN_PROGRESS,
    DUEL_STATE_COMPLETED
};

struct MWMetaState;     // MergedWorlds Meta Progression (30-M2a; MWMeta.h)
struct MWMetaCombo;
struct MWMetaPoints;    // 30-M2a-2
enum MWMetaStat : uint8; // 30-M3a-core (MWMeta.h): a read site names its stat; the header is not needed here

struct DuelInfo
{
    DuelInfo(Player* opponent, Player* initiator, bool isMounted) : Opponent(opponent), Initiator(initiator), IsMounted(isMounted) {}

    Player* const Opponent;
    Player* const Initiator;
    bool const IsMounted;
    DuelState State = DUEL_STATE_CHALLENGED;
    time_t StartTime = 0;
    time_t OutOfBoundsTime = 0;
};

struct Areas
{
    uint32 areaID;
    uint32 areaFlag;
    float x1;
    float x2;
    float y1;
    float y2;
};

#define MAX_RUNES       6

enum RuneCooldowns
{
    RUNE_BASE_COOLDOWN  = 10000,
    RUNE_GRACE_PERIOD   = 2500,     // xinef: maximum possible grace period
    RUNE_MISS_COOLDOWN  = 1500,     // cooldown applied on runes when the spell misses
};

enum RuneType
{
    RUNE_BLOOD      = 0,
    RUNE_UNHOLY     = 1,
    RUNE_FROST      = 2,
    RUNE_DEATH      = 3,
    NUM_RUNE_TYPES  = 4
};

struct RuneInfo
{
    uint8 BaseRune;
    uint8 CurrentRune;
    uint32 Cooldown;
    uint32 GracePeriod;
    AuraEffect const* ConvertAura;
};

struct Runes
{
    RuneInfo runes[MAX_RUNES];
    uint8 runeState;                                        // mask of available runes
    RuneType lastUsedRune;

    void SetRuneState(uint8 index, bool set = true)
    {
        if (set)
            runeState |= (1 << index);                      // usable
        else
            runeState &= ~(1 << index);                     // on cooldown
    }
};

struct EnchantDuration
{
    EnchantDuration()  = default;
    EnchantDuration(Item* _item, EnchantmentSlot _slot, uint32 _leftduration) : item(_item), slot(_slot),
        leftduration(_leftduration) { ASSERT(item); };

    Item* item{nullptr};
    EnchantmentSlot slot{MAX_ENCHANTMENT_SLOT};
    uint32 leftduration{0};
};

typedef std::list<EnchantDuration> EnchantDurationList;
typedef std::list<Item*> ItemDurationList;

enum PlayerMovementType
{
    MOVE_WATER_WALK = 3,
    MOVE_LAND_WALK  = 4
};

enum DrunkenState
{
    DRUNKEN_SOBER   = 0,
    DRUNKEN_TIPSY   = 1,
    DRUNKEN_DRUNK   = 2,
    DRUNKEN_SMASHED = 3
};

#define MAX_DRUNKEN   4

enum PlayerFlags : uint32
{
    PLAYER_FLAGS_GROUP_LEADER      = 0x00000001,
    PLAYER_FLAGS_AFK               = 0x00000002,
    PLAYER_FLAGS_DND               = 0x00000004,
    PLAYER_FLAGS_GM                = 0x00000008,
    PLAYER_FLAGS_GHOST             = 0x00000010,
    PLAYER_FLAGS_RESTING           = 0x00000020,
    PLAYER_FLAGS_UNK6              = 0x00000040,
    PLAYER_FLAGS_UNK7              = 0x00000080,               // pre-3.0.3 PLAYER_FLAGS_FFA_PVP flag for FFA PVP state
    PLAYER_FLAGS_CONTESTED_PVP     = 0x00000100,               // Player has been involved in a PvP combat and will be attacked by contested guards
    PLAYER_FLAGS_IN_PVP            = 0x00000200,
    PLAYER_FLAGS_HIDE_HELM         = 0x00000400,
    PLAYER_FLAGS_HIDE_CLOAK        = 0x00000800,
    PLAYER_FLAGS_PARTIAL_PLAY_TIME = 0x00001000,               // played long time
    PLAYER_FLAGS_NO_PLAY_TIME      = 0x00002000,               // played too long time
    PLAYER_FLAGS_IS_OUT_OF_BOUNDS  = 0x00004000,
    PLAYER_FLAGS_DEVELOPER         = 0x00008000,               // <Dev> prefix for something?
    PLAYER_FLAGS_UNK16             = 0x00010000,               // pre-3.0.3 PLAYER_FLAGS_SANCTUARY flag for player entered sanctuary
    PLAYER_FLAGS_TAXI_BENCHMARK    = 0x00020000,               // taxi benchmark mode (on/off) (2.0.1)
    PLAYER_FLAGS_PVP_TIMER         = 0x00040000,               // 3.0.2, pvp timer active (after you disable pvp manually)
    PLAYER_FLAGS_UBER              = 0x00080000,
    PLAYER_FLAGS_UNK20             = 0x00100000,
    PLAYER_FLAGS_UNK21             = 0x00200000,
    PLAYER_FLAGS_COMMENTATOR2      = 0x00400000,
    PLAYER_ALLOW_ONLY_ABILITY      = 0x00800000,                // used by bladestorm and killing spree, allowed only spells with SPELL_ATTR0_USES_RANGED_SLOT, SPELL_EFFECT_ATTACK, checked only for active player
    PLAYER_FLAGS_UNK24             = 0x01000000,                // disabled all melee ability on tab include autoattack
    PLAYER_FLAGS_NO_XP_GAIN        = 0x02000000,
    PLAYER_FLAGS_UNK26             = 0x04000000,
    PLAYER_FLAGS_UNK27             = 0x08000000,
    PLAYER_FLAGS_UNK28             = 0x10000000,
    PLAYER_FLAGS_UNK29             = 0x20000000,
    PLAYER_FLAGS_UNK30             = 0x40000000,
    PLAYER_FLAGS_UNK31             = 0x80000000,
};

DEFINE_ENUM_FLAG(PlayerFlags);

enum PlayerBytesOffsets //@todo: Implement
{
    PLAYER_BYTES_OFFSET_SKIN_ID         = 0,
    PLAYER_BYTES_OFFSET_FACE_ID         = 1,
    PLAYER_BYTES_OFFSET_HAIR_STYLE_ID   = 2,
    PLAYER_BYTES_OFFSET_HAIR_COLOR_ID   = 3
};

enum PlayerBytes2Offsets //@todo: Implement
{
    PLAYER_BYTES_2_OFFSET_FACIAL_STYLE      = 0,
    PLAYER_BYTES_2_OFFSET_PARTY_TYPE        = 1,
    PLAYER_BYTES_2_OFFSET_BANK_BAG_SLOTS    = 2,
    PLAYER_BYTES_2_OFFSET_REST_STATE        = 3
};

enum PlayerBytes3Offsets //@todo: Implement
{
    PLAYER_BYTES_3_OFFSET_GENDER        = 0,
    PLAYER_BYTES_3_OFFSET_INEBRIATION   = 1,
    PLAYER_BYTES_3_OFFSET_PVP_TITLE     = 2,
    PLAYER_BYTES_3_OFFSET_ARENA_FACTION = 3
};

enum PlayerFieldBytesOffsets //@todo: Implement
{
    PLAYER_FIELD_BYTES_OFFSET_FLAGS                 = 0,
    PLAYER_FIELD_BYTES_OFFSET_RAF_GRANTABLE_LEVEL   = 1,
    PLAYER_FIELD_BYTES_OFFSET_ACTION_BAR_TOGGLES    = 2,
    PLAYER_FIELD_BYTES_OFFSET_LIFETIME_MAX_PVP_RANK = 3
};

enum PlayerFieldBytes2Offsets
{
    PLAYER_FIELD_BYTES_2_OFFSET_OVERRIDE_SPELLS_ID                  = 0,    // uint16!
    PLAYER_FIELD_BYTES_2_OFFSET_IGNORE_POWER_REGEN_PREDICTION_MASK  = 2,
    PLAYER_FIELD_BYTES_2_OFFSET_AURA_VISION                         = 3
};

static_assert((PLAYER_FIELD_BYTES_2_OFFSET_OVERRIDE_SPELLS_ID & 1) == 0, "PLAYER_FIELD_BYTES_2_OFFSET_OVERRIDE_SPELLS_ID must be aligned to 2 byte boundary");

#define PLAYER_BYTES_2_OVERRIDE_SPELLS_UINT16_OFFSET (PLAYER_FIELD_BYTES_2_OFFSET_OVERRIDE_SPELLS_ID / 2)

#define KNOWN_TITLES_SIZE   3
#define MAX_TITLE_INDEX     (KNOWN_TITLES_SIZE*64)          // 3 uint64 fields

// used in PLAYER_FIELD_BYTES values
enum PlayerFieldByteFlags
{
    PLAYER_FIELD_BYTE_TRACK_STEALTHED   = 0x00000002,
    PLAYER_FIELD_BYTE_RELEASE_TIMER     = 0x00000008,       // Display time till auto release spirit
    PLAYER_FIELD_BYTE_NO_RELEASE_WINDOW = 0x00000010        // Display no "release spirit" window at all
};

// used in PLAYER_FIELD_BYTES2 values
enum PlayerFieldByte2Flags
{
    PLAYER_FIELD_BYTE2_NONE                 = 0x00,
    PLAYER_FIELD_BYTE2_STEALTH              = 0x20,
    PLAYER_FIELD_BYTE2_INVISIBILITY_GLOW    = 0x40
};

enum MirrorTimerType
{
    FATIGUE_TIMER      = 0,
    BREATH_TIMER       = 1,
    FIRE_TIMER         = 2
};
#define MAX_TIMERS      3
#define DISABLED_MIRROR_TIMER   -1

// 2^n values
enum PlayerExtraFlags
{
    // gm abilities
    PLAYER_EXTRA_GM_ON              = 0x0001,
    PLAYER_EXTRA_ACCEPT_WHISPERS    = 0x0004,
    PLAYER_EXTRA_TAXICHEAT          = 0x0008,
    PLAYER_EXTRA_GM_INVISIBLE       = 0x0010,
    PLAYER_EXTRA_GM_CHAT            = 0x0020,               // Show GM badge in chat messages
    PLAYER_EXTRA_HAS_310_FLYER      = 0x0040,               // Marks if player already has 310% speed flying mount
    PLAYER_EXTRA_SPECTATOR_ON       = 0x0080,               // Marks if player is spectactor
    PLAYER_EXTRA_PVP_DEATH          = 0x0100,               // store PvP death status until corpse creating.
    PLAYER_EXTRA_SHOW_DK_PET        = 0x0400,               // Marks if player should see ghoul on login screen
    PLAYER_EXTRA_GM_SPECTATOR       = 0x0800,
    PLAYER_EXTRA_DECLINE_GROUP_INVITES = 0x1000,            // Set when the player opted out of receiving group invites
};

// 2^n values
enum AtLoginFlags
{
    AT_LOGIN_NONE              = 0x00,
    AT_LOGIN_RENAME            = 0x01,
    AT_LOGIN_RESET_SPELLS      = 0x02,
    AT_LOGIN_RESET_TALENTS     = 0x04,
    AT_LOGIN_CUSTOMIZE         = 0x08,
    AT_LOGIN_RESET_PET_TALENTS = 0x10,
    AT_LOGIN_FIRST             = 0x20,
    AT_LOGIN_CHANGE_FACTION    = 0x40,
    AT_LOGIN_CHANGE_RACE       = 0x80,
    AT_LOGIN_RESET_AP          = 0x100,
    AT_LOGIN_RESET_ARENA       = 0x200,
    AT_LOGIN_CHECK_ACHIEVS     = 0x400,
    AT_LOGIN_RESURRECT         = 0x800
};

typedef std::map<uint32, QuestStatusData> QuestStatusMap;
typedef std::unordered_set<uint32> RewardedQuestSet;

//               quest,  keep
typedef std::map<uint32, bool> QuestStatusSaveMap;

enum QuestSlotOffsets
{
    QUEST_ID_OFFSET     = 0,
    QUEST_STATE_OFFSET  = 1,
    QUEST_COUNTS_OFFSET = 2,
    QUEST_TIME_OFFSET   = 4
};

#define MAX_QUEST_OFFSET 5

enum QuestSlotStateMask
{
    QUEST_STATE_NONE     = 0x0000,
    QUEST_STATE_COMPLETE = 0x0001,
    QUEST_STATE_FAIL     = 0x0002
};

enum SkillUpdateState
{
    SKILL_UNCHANGED     = 0,
    SKILL_CHANGED       = 1,
    SKILL_NEW           = 2,
    SKILL_DELETED       = 3
};

struct SkillStatusData
{
    SkillStatusData(uint8 _pos, SkillUpdateState _uState, uint16 _trained = 0) : pos(_pos), uState(_uState), trained(_trained)
    {
    }
    uint8 pos;
    SkillUpdateState uState;
    // MergedWorlds class system, stage 6 chunk 6.5 (W7, TODO T66): the line's TRAINED value, what character_skills and the parked rows hold.  The
    // update field's value is what the line shows and counts: the lower of this and the field's maximum for a line that goes by level
    // (Player::IsSkillHeldToMax), this value for any other line.  Written only through Player::_SetSkillValueField
    uint16 trained;
};

typedef std::unordered_map<uint32, SkillStatusData> SkillStatusMap;

class Quest;
class Spell;
class Item;
class WorldSession;

enum PlayerSlots
{
    // first slot for item stored (in any way in player m_items data)
    PLAYER_SLOT_START           = 0,
    // last+1 slot for item stored (in any way in player m_items data)
    // MergedWorlds bank expansion: 150 -> 242 (72 bank items, 24 bank bags, account bank bags + vaults, the light source slot 237,
    // world bank vaults 238-241)
    PLAYER_SLOT_END             = 242,
    PLAYER_SLOTS_COUNT          = (PLAYER_SLOT_END - PLAYER_SLOT_START)
};

#define INVENTORY_SLOT_BAG_0    255

enum EquipmentSlots                                         // 19 slots
{
    EQUIPMENT_SLOT_START        = 0,
    EQUIPMENT_SLOT_HEAD         = 0,
    EQUIPMENT_SLOT_NECK         = 1,
    EQUIPMENT_SLOT_SHOULDERS    = 2,
    EQUIPMENT_SLOT_BODY         = 3,
    EQUIPMENT_SLOT_CHEST        = 4,
    EQUIPMENT_SLOT_WAIST        = 5,
    EQUIPMENT_SLOT_LEGS         = 6,
    EQUIPMENT_SLOT_FEET         = 7,
    EQUIPMENT_SLOT_WRISTS       = 8,
    EQUIPMENT_SLOT_HANDS        = 9,
    EQUIPMENT_SLOT_FINGER1      = 10,
    EQUIPMENT_SLOT_FINGER2      = 11,
    EQUIPMENT_SLOT_TRINKET1     = 12,
    EQUIPMENT_SLOT_TRINKET2     = 13,
    EQUIPMENT_SLOT_BACK         = 14,
    EQUIPMENT_SLOT_MAINHAND     = 15,
    EQUIPMENT_SLOT_OFFHAND      = 16,
    EQUIPMENT_SLOT_RANGED       = 17,
    EQUIPMENT_SLOT_TABARD       = 18,
    EQUIPMENT_SLOT_END          = 19
};

enum InventorySlots                                         // 4 slots
{
    INVENTORY_SLOT_BAG_START    = 19,
    INVENTORY_SLOT_BAG_END      = 23
};

enum InventoryPackSlots                                     // 16 slots
{
    INVENTORY_SLOT_ITEM_START   = 23,
    INVENTORY_SLOT_ITEM_END     = 39
};

// MergedWorlds bank expansion: the bank is 12x6 item slots and 2x12 bag slots, and every range after it moved up.
// Characters saved with the stock layout are moved by the characters DB update that adds the account bank tables
enum BankItemSlots                                          // 72 slots
{
    BANK_SLOT_ITEM_START        = 39,
    BANK_SLOT_ITEM_END          = 111
};

enum BankBagSlots                                           // 24 slots
{
    BANK_SLOT_BAG_START         = 111,
    BANK_SLOT_BAG_END           = 135
};

enum BuyBackSlots                                           // 12 slots
{
    // stored in m_items, there is no more m_buybackitems
    BUYBACK_SLOT_START          = 135,
    BUYBACK_SLOT_END            = 147
};

enum KeyRingSlots                                           // 32 slots
{
    KEYRING_SLOT_START          = 147,
    KEYRING_SLOT_END            = 179
};

enum CurrencyTokenSlots                                     // 32 slots
{
    CURRENCYTOKEN_SLOT_START    = 179,
    CURRENCYTOKEN_SLOT_END      = 211
};

// MergedWorlds account bank: shared by every character on the account, loaded into these slots while a character is online.
// The 72 item slots live in two hidden 36 slot vault bags, since inventory packets carry one byte per slot
enum AccountBankBagSlots                                    // 24 slots
{
    ACCOUNT_BANK_BAG_SLOT_START     = 211,
    ACCOUNT_BANK_BAG_SLOT_END       = 235
};

enum AccountBankVaultSlots                                  // 2 slots
{
    ACCOUNT_BANK_VAULT_SLOT_START   = 235,
    ACCOUNT_BANK_VAULT_SLOT_END     = 237
};

// MergedWorlds world bank: an account wide tab per game world, the Account tab's shape.  Its 72 item slots are two hidden vault bags like the
// account bank's, a block built once with room for every world, so a world's tab needs no slot, update field or client change of its own.  Its 24
// bag slots are the account bank's: a uint8 slot leaves too few numbers for more, so ACCOUNT_BANK_BAG_SLOT_START-END hold the bags of one tab at a
// time, SetBankBagPage picks which, and the other tabs' bags wait in m_hiddenBankBags.  They follow the light source slot 237 (MergedWorlds)
enum WorldBankVaultSlots                                    // 4 slots
{
    WORLD_BANK_VAULT_SLOT_START     = 238,
    WORLD_BANK_VAULT_SLOT_END       = 242
};

// The bank tabs that are shared by the account.  A world's tab shows only when its module is on (Player::SetWorldBankEnabled)
enum WorldBankWorld : uint8
{
    WORLD_BANK_ACCOUNT              = 0,    // The plain Account tab
    WORLD_BANK_RAGNAROK             = 1,
    WORLD_BANK_CITY_OF_HEROES       = 2,
    MAX_WORLD_BANK_WORLD            = 2
};

#define MAX_BANK_BAG_SLOT_COUNT             (BANK_SLOT_BAG_END - BANK_SLOT_BAG_START)
#define MAX_ACCOUNT_BANK_BAG_SLOT_COUNT     (ACCOUNT_BANK_BAG_SLOT_END - ACCOUNT_BANK_BAG_SLOT_START)

// EQWOW light source slot: one slot on the character sheet that holds any light source, wearable or not. It is storage like the
// keyring, so what is in it gives no stats or equip effects and nothing lands in it by itself
#define LIGHT_SOURCE_SLOT 237
#define ACCOUNT_BANK_VAULT_SIZE             36
#define ACCOUNT_BANK_ITEM_SLOT_COUNT        ((ACCOUNT_BANK_VAULT_SLOT_END - ACCOUNT_BANK_VAULT_SLOT_START) * ACCOUNT_BANK_VAULT_SIZE)
// Inventory slots below this sit in PLAYER_FIELD_INV_SLOT_HEAD, the rest in PLAYER_FIELD_INV_SLOT_EXTENDED
#define PLAYER_INV_SLOT_STOCK_FIELD_COUNT   150
// `account_bank_item` rows with bag 0 use slot 0-71 for the item slots and this + n for bag slot n
#define ACCOUNT_BANK_DB_BAG_SLOT_START      ACCOUNT_BANK_ITEM_SLOT_COUNT
#define WORLD_BANK_VAULTS_PER_WORLD         2

// MergedWorlds world containers (E:\MW\SHARED.md): hidden 36 slot bags in no player slot, found by a bag address of their own, that hold a game
// world's worn equipment (PlayerWorldEquipment.cpp).  Worlds are SHARED.md's world ids 1-32.  Block 0 is a world's equipment in use, block 1
// a set staged for showing.  The client computes the same addresses and fixed GUIDs (MergedWorldClient Player.h)
#define WORLD_CONTAINER_WORLD_COUNT                 32
#define WORLD_CONTAINER_SIZE                        36
#define WORLD_CONTAINER_GUID_OFFSET                 32      // fixed GUID counters sit this far and more below the top of the item range
#define WORLD_CONTAINER_OWN_SLOT                    250     // a container's own slot: no player slot, so no classifier accepts it
#define WORLD_CONTAINER_ADDRESS_EQUIPMENT           147     // bag bytes 147-178: world W's equipment in use is 146 + W
#define WORLD_CONTAINER_ADDRESS_EQUIPMENT_STAGING   179     // bag bytes 179-210: world W's staged set is 178 + W
#define WORLD_CONTAINER_KIND_EQUIPMENT              0       // character_world_item.kind
// MergedWorlds equipment per class (stage 8 chunk 8.1, MWDevNotes research 12; PlayerClassEquipment.cpp): block 2 of the framework holds the
// class containers, one per class SLOT (not per world): the items of an active class that are not in effect.  Its "world" index is the class
// slot + 1 (1 Primary, 2 Secondary, 3 Bonus; 4 kept for a viewer of a class that is not active, not built).  Bag bytes 87-90 (bank item slot
// numbers, never a bag holder: the static_assert in PlayerWorldEquipment.cpp), GUID counter GetMaxCounter(Item) - 32 - 64 - n, client container
// ids 125-128.  Its rows are character_world_item kind 1, keyed by the CLASS (world, set_key = class key, slot = group); the core owns kind 1
#define WORLD_CONTAINER_ADDRESS_CLASS_EQUIPMENT     87      // bag bytes 87-90: class slot n's container is 87 + n (n = MWClassSlot)
#define WORLD_CONTAINER_CLASS_SLOT_COUNT            4       // 3 class slots and the viewer kept for later
#define WORLD_CONTAINER_KIND_CLASS_EQUIPMENT        1       // character_world_item.kind of a class's equipment

// MergedWorlds four carried inventories (stage 9, MWDevNotes research 13 sections 3.1 to 3.7; PlayerCarriedInventory.cpp; E:\MW\SHARED.md sections
// 10 and 11).  A character has up to four inventories (a backpack of 16 places and four bag places with the bags in them): 0 the Shared one (its rows
// stay in character_inventory) and 1 to 3 the inventory of the class in the Primary, Secondary and Bonus slot (inventory = class slot + 1; rows in
// mw_character_inventory under the CLASS's world and key).  The selected inventory is in the stock carried slots (19 to 38); every other loaded
// inventory is held at five bag addresses of its own: a HOLDER (a hidden 16 place bag made like a world container, never saved) for its backpack,
// and its four bags at HELD BAG ADDRESSES (the real bag items, in no player slot, their own slot 19 + n kept).  Bag bytes 91 to 110 (bank item slot
// numbers, never a bag holder: the static_assert in PlayerWorldEquipment.cpp): inventory i's holder is 91 + 5 i, its bag place n is 92 + 5 i + n.
// The holder's GUID counter is block 2's formula continued: GetWorldContainerGuidCounter(WORLD_CONTAINER_CLASS_EQUIPMENT, address - 86), n = 5, 10,
// 15, 20.  Client Lua container ids 129 to 148 (not built: stage 9 chunk 9.4).  Chunk 9.1 builds the storage only: the selection stays Shared
#define MW_CARRIED_INVENTORY_COUNT              4
#define MW_CARRIED_INVENTORY_SHARED             0
#define MW_CARRIED_ADDRESS_FIRST                91      // bag bytes 91-110
#define MW_CARRIED_ADDRESSES_PER_INVENTORY      5       // the holder, then the four held bag places
#define MW_CARRIED_ADDRESS_END                  (MW_CARRIED_ADDRESS_FIRST + MW_CARRIED_INVENTORY_COUNT * MW_CARRIED_ADDRESSES_PER_INVENTORY)
#define MW_CARRIED_HOLDER_SIZE                  (INVENTORY_SLOT_ITEM_END - INVENTORY_SLOT_ITEM_START)  // 16
#define MW_CARRIED_BAG_PLACES                   (INVENTORY_SLOT_BAG_END - INVENTORY_SLOT_BAG_START)    // 4
#define MW_CARRIED_HOLDER_GUID_BASE_ADDRESS     86      // the holder's GUID counter: block 2's with "world" = address - 86
// Chunk 9.3 (research 13 section 9.2): SMSG_MW_INVENTORY (Player::SendCarriedInventories)
#define MW_INVENTORY_PACKET_VERSION             1
#define MW_CARRIED_LUA_CONTAINER_FIRST          129     // the client's Lua container id of inventory i's holder is 129 + 5 i (its held bags the four after it)
#define MW_INVENTORY_WORLD_SHARED               254     // the message's world byte for the Shared inventory
#define MW_INVENTORY_WORLD_NONE                 255     // and for an empty class slot

// What _GetCarriedInventoryDBPosition answers
enum MWCarriedRowKind : uint8
{
    MW_CARRIED_ROW_NONE     = 0,    // not a carried place: the stock save
    MW_CARRIED_ROW_CARRIED  = 1,    // inventory 0 writes character_inventory, 1 to 3 mw_character_inventory
    MW_CARRIED_ROW_BROKEN   = 2     // a carried place with no class to name: never written
};

// One inventory in memory.  For the selected inventory both are empty (its objects are in the stock slots); a class inventory is loaded only while its
// class is in its slot, and remembers which class it was loaded for (its rows are written under that class, whatever the class set says meanwhile)
struct MWCarriedInventory
{
    Bag* holder = nullptr;                                  // the backpack places of an inventory that is not selected (made at login, kept)
    Bag* heldBags[MW_CARRIED_BAG_PLACES] = {};              // the bags of an inventory that is not selected
    bool loaded = false;                                    // Shared always; a class inventory while its class is in its slot
    uint8 world = 0;                                        // the class it was loaded for (a class inventory)
    uint32 key = 0;
    // Chunk 9.2a (TODO T139 b): the home places (bag guid or 0, slot) of the rows the loader left where they are (an item with no template, or one
    // loaded elsewhere), with the item guid and entry of each.  Such a place is EMPTY in memory but its row holds the table's unique place key, so no
    // item may be stored there: the stores into a held inventory respect it (Player::IsCarriedPlaceReserved).  Kept until the inventory is loaded
    // again (the next login or class switch), which rebuilds it from the rows then present
    std::map<std::pair<uint32, uint8>, std::pair<uint32, uint32>> reserved;
};

enum WorldContainerBlock : uint8
{
    WORLD_CONTAINER_EQUIPMENT           = 0,
    WORLD_CONTAINER_EQUIPMENT_STAGING   = 1,
    WORLD_CONTAINER_CLASS_EQUIPMENT     = 2,    // Stage 8: indexed by class slot + 1, not by world
    MAX_WORLD_CONTAINER_BLOCK           = 3
};

// MergedWorlds equipment per class (stage 8): a GROUP is one wearable position.  Groups 0-18 are the stock equipment slots' numbers (so the
// group's active item is the item in that stock slot); 19 EverQuest Face (inventory type 29) and 20 EverQuest Arms (31) have no stock slot (chunk
// 8.5b): their item lives in its class's container always and is IN EFFECT there while its class is the chosen one (Player::GetClassContainerItemInEffect).
// A group's CHOICE says which class slot's item is the active one: 0 none, 1 Primary, 2 Secondary, 3 Bonus.  Groups 19, 20, 21 and 22 are also the
// numbers of bag slots 19 to 22: never use one as a stock slot (m_items, a BAG_0 position, CanEquipItem).  MW-DEV R8a-5 (W6, T824): group 21
// Ammunition has no stock slot either.  It takes the stock INVTYPE_AMMO (24) only for an item whose world's handler opts in
// (MWClassWorldHandler::HasAmmunitionGroup, default false: Player::IsClassAmmunition); every other ammunition (a WoW hunter's arrows) has no group and
// stays PLAYER_AMMO_ID's, as on trunk.  MW-DEV T1174-C (SPEC-T1174 option A; E:\MW\SHARED.md "EverQuest Bard instrument slot"): group 22 Instrument
// has no stock slot and no inventory type of its own.  An instrument (Player::IsClassInstrument: TotemCategory 215-219, its world's handler opts in
// with MWClassWorldHandler::HasInstrumentGroup, default false) keeps its hand groups and ALSO fits 22: the only items with both kinds of group.  Such
// an item goes to the place only when it is named (a drop on the place); every unnamed placement takes its stock groups only
// (Lane Core M1: Player::GetAutoPlaceGroupMaskOfItem).  An item with only no-stock groups never lands in a stock slot.  MW_EQUIP_GROUP_COUNT (23) is
// defined in MWClasses.h (MWClassSet::equipChoice is sized by it)
#define MW_EQUIP_GROUP_STOCK_MASK           0x0007FFFFu     // groups 0-18
#define MW_EQUIP_GROUP_FACE                 19              // chunk 8.5b: INVTYPE_EQ_FACE
#define MW_EQUIP_GROUP_ARMS                 20              // chunk 8.5b: INVTYPE_EQ_ARMS
#define MW_EQUIP_GROUP_AMMO                 21              // R8a-5: INVTYPE_AMMO of an opted-in world only
#define MW_EQUIP_GROUP_INSTRUMENT           22              // T1174-C: an opted-in world's instrument (TotemCategory 215-219), besides its hand groups
#define MW_EQUIP_GROUP_NO_STOCK_FIRST       MW_EQUIP_GROUP_FACE
#define MW_EQUIP_GROUP_NO_STOCK_COUNT       4
#define MW_EQUIP_GROUP_NO_STOCK_MASK        ((1u << MW_EQUIP_GROUP_FACE) | (1u << MW_EQUIP_GROUP_ARMS) | (1u << MW_EQUIP_GROUP_AMMO) | (1u << MW_EQUIP_GROUP_INSTRUMENT))
#define MW_EQUIP_TOTEM_CATEGORY_INSTRUMENT_FIRST    215     // T1174-C (M2): the converter's instrument totem categories, 215 Wind to 219 All
#define MW_EQUIP_TOTEM_CATEGORY_INSTRUMENT_LAST     219
static_assert(MW_EQUIP_GROUP_COUNT <= WORLD_CONTAINER_SIZE, "a class container holds one place per equipment group");
static_assert(MW_EQUIP_GROUP_NO_STOCK_FIRST + MW_EQUIP_GROUP_NO_STOCK_COUNT == MW_EQUIP_GROUP_COUNT, "the groups with no stock slot are the last ones");
static_assert(MW_EQUIP_GROUP_NO_STOCK_FIRST == EQUIPMENT_SLOT_END, "the groups with no stock slot follow the stock slots");
#define MW_EQUIP_CHOICE_NONE                0
#define MW_EQUIP_CHOICE_KEEP                0xFF            // Stage 8 chunk 8.3: Player::PlaceUnnamedEquipItem leaves the choice as it is
#define MW_EQUIPMENT_PACKET_VERSION         2               // SMSG_MW_EQUIPMENT (Player::SendClassEquipment); 2 (MW-DEV T883): each covered group's coverer slot
// MW-DEV T883: per stock group (0-18), the stock slot of the worn item that covers it (Player::_GetActiveCoverers), NULL_SLOT for an uncovered group
typedef std::array<uint8, EQUIPMENT_SLOT_END> MWCovererSlots;
#define MW_CLASS_EQUIPMENT_LUA_CONTAINER    125             // the client's Lua container id of the Primary's container; + class slot
#define MW_HELD_EQUIP_NO_OWNER              1   // A load found an item in a stock slot that no active class may wear there (ask 8, research 12 section 5.4 b)
#define MW_HELD_EQUIP_REFUSED               2   // Its class may wear it but the stock rules refused it there (the hands, uniqueness, a type that no longer fits)

// MergedWorlds equipment per class, stage 8 chunks 8.6 and 8.7 (PlayerClassSwitch.cpp, Player::PrepareClassEquipmentMail): some or all of the items of a
// class that is in no class slot, taken from its character_world_item kind 1 rows into mails.  The dormant mail (Player::MailClassEquipment) takes every
// item to the character itself and deletes the class's choice rows; mod-everquest's Adventurer restore takes the items that are not EverQuest's to a game
// master and keeps the choice rows (the class stays held and open)
// Stage 9 chunk 9.6: where a planned mail item was read from (MWClassEquipmentMailPlan::sources, one per item): the class's kind 1 row (slot: its
// group), or its carried inventory row (bag: 0 or the bag's item guid; slot: the place).  Chunk 9.7: for an item inside a bag, also that bag's
// entry and its bag place (19 to 22), so a mail's text can name the bag (the bag itself may be in a later mail, or stay)
#define MW_CLASS_MAIL_FROM_EQUIPMENT    0
#define MW_CLASS_MAIL_FROM_INVENTORY    1
struct MWClassMailItemSource
{
    uint8 table = MW_CLASS_MAIL_FROM_EQUIPMENT;
    uint32 bag = 0;
    uint8 slot = 0;
    uint32 bagEntry = 0;    // chunk 9.7: bag <> 0: the bag's entry
    uint8 bagSlot = 0;      // chunk 9.7: bag <> 0: the bag's bag place (19 to 22)
    bool moduleCarried = false;     // MW-DEV stage 10 chunk 10.5: table MW_CLASS_MAIL_FROM_MODULE: one of the class's carried things (else worn)
};

// MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3): an item a world's module keeps for a class whose things are its game character's (a
// Ragnarok class: its identity's worn and carried sets), mailed by the dormant mail when a change of roles or alignment closes the class
// (MWClassWorldHandler::OnClassClosed, Player::PrepareClassModuleMail).  Taken from the module's own row, by the module, in the mail's transaction
#define MW_CLASS_MAIL_FROM_MODULE       2
struct MWClassModuleMailItem
{
    Item* item = nullptr;   // the module's object (in memory, or loaded by the module for the mail); the plan never owns it
    bool carried = false;   // of the class's carried things (counted as its bags in the mail's text), else worn
    uint8 bag = 0;          // where it was, for the log line only, in the module's own numbers
    uint8 slot = 0;
};

struct MWClassEquipmentMailItem
{
    uint32 item = 0;        // item_instance guid
    uint32 entry = 0;
    uint8 group = 0;        // the class's place (0 to MW_EQUIP_GROUP_COUNT - 1); an inventory item: its place's slot (as before; source says where it was)
    MWClassMailItemSource source;   // stage 9 chunk 9.7: where it was (the set or the carried inventory, the bag, the place)
};

// Stage 9 chunk 9.7: a bag of a class's stored carried inventory that the filter named but that stays as its row, because the filter left
// items in it (a bag goes only when every item in it goes: MWClassEquipmentMailPlan::keptBags)
struct MWClassMailKeptBag
{
    uint32 item = 0;        // the bag's item guid
    uint32 entry = 0;
    uint8 slot = 0;         // its bag place (19 to 22)
    uint32 itemsLeft = 0;   // the items in it the filter did not take
};

struct MWClassEquipmentMailSpec
{
    std::function<bool(uint32 entry)> filter;   // the items taken (empty: every item of the class)
    ObjectGuid::LowType receiver = 0;           // the mails' receiver (0: the character itself); another character becomes the items' owner
    uint32 expireDays = 0;                      // 0: ten years when the class leaves (the dormant mail does not expire), else 30 days, 90 on a game master's account
    bool classLeaves = false;                   // the class leaves the character (the dormant mail): its choice rows go, and the dormant mail's texts
    std::string logName = "Player::MailClassEquipment";     // the log lines' name
    // A mail's subject and body (mail is 0-based; mails the count); empty: the dormant mail's texts
    std::function<void(uint32 mail, uint32 mails, std::vector<MWClassEquipmentMailItem> const& items, std::string& subject, std::string& body)> text;
    // Stage 9 chunk 9.6 (research 13 section 7.3): the class's carried inventory (its mw_character_inventory rows) is read, checked and taken too,
    // every item its own mail item after the equipment: the backpack, then each bag's contents followed by the bag.  Asked for by the dormant mail
    // (MailClassEquipment) and, since chunk 9.7, mod-everquest's Adventurer restore (with its filter); false: those rows are never read and stay as
    // they are.  Chunk 9.7, WITH a filter: every row is still read and checked whatever is taken; an item is taken when the filter takes its entry,
    // and a bag (a row at a bag place) only when the filter takes the bag AND every item in it is taken.  A bag that is not taken stays as its row
    // with the items the filter left in it (a taken item's row inside it is deleted as any other); the plan lists the bags that stayed although the
    // filter named them (MWClassEquipmentMailPlan::keptBags).  Without a filter everything is taken, exactly as chunk 9.6 built it
    bool withInventory = false;
};

// What Player::PrepareClassEquipmentMail read and checked, ready for one transaction.  It owns the loaded item objects until
// Player::FinishClassEquipmentMail hands them to the mails (after the commit); destroyed before that (the commit failed, or the caller refused), it
// deletes them and nothing changed.  Not copyable
struct MWClassEquipmentMailPlan
{
    MWClassId cls;
    uint32 key = 0;
    std::string className;
    MWClassEquipmentMailSpec spec;
    std::vector<std::pair<Item*, uint8>> items;     // the taken items, loaded, with their group (an inventory item: its place's slot)
    std::vector<MWClassMailItemSource> sources;     // stage 9 chunk 9.6: per item (same order), the row it is taken from
    uint32 rowCount = 0;                            // every row the class has (the read checked them all)
    uint32 inventoryRowCount = 0;                   // stage 9 chunk 9.6: every carried inventory row the class has (spec.withInventory; checked them all)
    uint32 inventoryItems = 0;                      // of items, how many are taken from carried inventory rows
    std::vector<MWClassMailKeptBag> keptBags;       // stage 9 chunk 9.7: the bags the filter named that stay as rows (items the filter left in them)
    std::vector<uint32> mailIds;
    std::vector<std::string> subjects;
    std::vector<std::string> bodies;
    time_t deliverTime = 0;
    time_t expireTime = 0;
    std::string expectedText = "none";
    bool appended = false;
    // MW-DEV stage 10 chunk 10.5: a module's items (Player::PrepareClassModuleMail): the plan never owns them (the module does until
    // FinishClassEquipmentMail hands them to the mails), and its log line is the module mail's
    bool ownsItems = true;
    bool fromModule = false;

    MWClassEquipmentMailPlan() = default;
    MWClassEquipmentMailPlan(MWClassEquipmentMailPlan const&) = delete;
    MWClassEquipmentMailPlan& operator=(MWClassEquipmentMailPlan const&) = delete;
    MWClassEquipmentMailPlan(MWClassEquipmentMailPlan&& other) noexcept { *this = std::move(other); }
    MWClassEquipmentMailPlan& operator=(MWClassEquipmentMailPlan&& other) noexcept
    {
        if (this != &other)
        {
            Clear();
            cls = other.cls;
            key = other.key;
            className = std::move(other.className);
            spec = std::move(other.spec);
            items = std::move(other.items);
            other.items.clear();
            sources = std::move(other.sources);
            other.sources.clear();
            rowCount = other.rowCount;
            inventoryRowCount = other.inventoryRowCount;
            inventoryItems = other.inventoryItems;
            keptBags = std::move(other.keptBags);
            other.keptBags.clear();
            mailIds = std::move(other.mailIds);
            subjects = std::move(other.subjects);
            bodies = std::move(other.bodies);
            deliverTime = other.deliverTime;
            expireTime = other.expireTime;
            expectedText = std::move(other.expectedText);
            appended = other.appended;
            ownsItems = other.ownsItems;
            fromModule = other.fromModule;
        }
        return *this;
    }
    ~MWClassEquipmentMailPlan() { Clear(); }
    void Clear()
    {
        if (ownsItems)
            for (std::pair<Item*, uint8> const& entry : items)
                delete entry.first;
        items.clear();
        sources.clear();
        inventoryItems = 0;
        keptBags.clear();
    }
};

// Chunk W2a (research 19 section 5 row W2, D588 step 2; the W2 contract, Lane RO's W3b-PLAN.md section 2 with addendum D1-D3; scratch\sW2 PLAN.md and
// DESIGN-CHECK.md's "Final W2a header").  W2.7a: one row of mw_character_inventory: bagGuid 0 = bag 0 (slot 19-22 a bag place, 23-38 backpack), else
// the bag's item guid and the place in it
struct MWClassInventoryRow
{
    ObjectGuid::LowType itemGuid = 0;
    ObjectGuid::LowType bagGuid = 0;
    uint8 slot = 0;
    uint32 itemEntry = 0;
};

// W2.4 (the adoption, D588 step 2): one item of a module's list, by guid with its home place
struct MWClassInventoryAdoptItem
{
    ObjectGuid::LowType itemGuid = 0;   // item_instance guid; owner must be this character.  No Item*: the core loads every object (D1)
    ObjectGuid::LowType bagGuid = 0;    // home: 0 = bag 0 with slot 19-22 (a bag place) or 23-38 (backpack); else the item guid of a bag OF THIS LIST
    uint8 slot = 0;                     //   whose own home is a bag place, slot its place in that bag.  bagGuid 0 and slot 0: no home place
};

enum MWClassInventoryAdoptMode : uint8 { MW_ADOPT_MODE_NONE = 0, MW_ADOPT_MODE_LOADED = 1, MW_ADOPT_MODE_ROWS = 2 };
// WAIT: try again at the next trigger (keep the flag).  UNSAVED: save, then Prepare again (at most twice).  ERROR: LOG_ERROR, nothing to retry
enum MWClassInventoryAdoptRefusal : uint8 { MW_ADOPT_OK = 0, MW_ADOPT_WAIT = 1, MW_ADOPT_UNSAVED = 2, MW_ADOPT_ERROR = 3 };
enum MWClassInventoryAdoptOutcome : uint8 { MW_ADOPT_HOME = 0, MW_ADOPT_MOVED = 1, MW_ADOPT_MAILED = 2 };

struct MWClassInventoryAdoptPlaced
{
    ObjectGuid::LowType itemGuid = 0;
    uint32 itemEntry = 0;
    MWClassInventoryAdoptOutcome outcome = MW_ADOPT_HOME;
    ObjectGuid::LowType bagGuid = 0;    // HOME, MOVED: its final place in mw_character_inventory's terms
    uint8 slot = 0;
    uint32 mailIndex = 0;               // MAILED: which of mailIds
};

// What Prepare decided.  Owns its loaded objects (LOADED) until Finish hands each to the inventory or a mail; destroyed or Clear()ed before that
// (a refused Prepare, a failed commit, the caller dropping it), it deletes them and nothing in memory or the database changed.  Move-only
struct MWClassInventoryAdoptPlan
{
    MWClassId cls;
    uint32 key = 0;
    uint8 inventory = MW_CARRIED_INVENTORY_COUNT;   // LOADED: 1-3
    MWClassInventoryAdoptMode mode = MW_ADOPT_MODE_NONE;
    MWClassInventoryAdoptRefusal refusal = MW_ADOPT_OK;
    std::string className;
    std::vector<MWClassInventoryAdoptPlaced> placed;    // one per list item, list order
    std::vector<Item*> objects;                         // LOADED: one per list item, the plan's own (nullptr once handed over); ROWS: empty
    std::vector<uint32> mailIds;                        // LOADED, no room: the mails (12 items each)
    std::vector<std::string> subjects;
    std::vector<std::string> bodies;
    time_t deliverTime = 0;
    time_t expireTime = 0;
    uint32 preparedAtMS = 0;                            // getMSTime() at Prepare (the timing line)
    bool appended = false;
    bool finished = false;

    MWClassInventoryAdoptPlan() = default;
    MWClassInventoryAdoptPlan(MWClassInventoryAdoptPlan const&) = delete;
    MWClassInventoryAdoptPlan& operator=(MWClassInventoryAdoptPlan const&) = delete;
    MWClassInventoryAdoptPlan(MWClassInventoryAdoptPlan&& other) noexcept { *this = std::move(other); }
    MWClassInventoryAdoptPlan& operator=(MWClassInventoryAdoptPlan&& other) noexcept
    {
        if (this != &other)
        {
            Clear();
            cls = other.cls;
            key = other.key;
            inventory = other.inventory;
            mode = other.mode;
            refusal = other.refusal;
            className = std::move(other.className);
            placed = std::move(other.placed);
            objects = std::move(other.objects);
            other.objects.clear();
            mailIds = std::move(other.mailIds);
            subjects = std::move(other.subjects);
            bodies = std::move(other.bodies);
            deliverTime = other.deliverTime;
            expireTime = other.expireTime;
            preparedAtMS = other.preparedAtMS;
            appended = other.appended;
            finished = other.finished;
        }
        return *this;
    }
    ~MWClassInventoryAdoptPlan() { Clear(); }
    void Clear()                                        // deletes every object not handed over (Finish nulls each it hands)
    {
        for (Item* object : objects)
            delete object;
        objects.clear();
    }
};

// What a world's module decides when the client drags on its equipment (Player::RegisterWorldEquipment).  The core has checked only what it
// owns (the item is the player's, is where the packet says, isn't a bag, looted or in a trade); the module checks the rest and moves the items
// with the Player's world equipment calls.  Called on the map thread with the player's session.  Return EQUIP_ERR_OK after moving, or the
// error to show (nothing moved)
class Player;

class WorldEquipmentHandler
{
public:
    virtual ~WorldEquipmentHandler() = default;
    // A carried item dropped on slot of a world container (block 0 the set in use, 1 the staged set)
    virtual InventoryResult OnClientWear(Player* player, uint8 world, uint8 block, uint8 slot, Item* item) = 0;
    // A worn item dropped on the carried bags: bag/bagSlot, or anywhere in bag when bagSlot is NULL_SLOT
    virtual InventoryResult OnClientTakeOff(Player* player, uint8 world, uint8 block, uint8 slot, uint8 bag, uint8 bagSlot) = 0;
    // A worn item dropped on another slot of the same world's containers
    virtual InventoryResult OnClientMove(Player* player, uint8 world, uint8 fromBlock, uint8 fromSlot, uint8 toBlock, uint8 toSlot) = 0;
};

// A set put away: its items detached (in no slot, not in the world)
struct WorldEquipmentSet
{
    Item* Items[WORLD_CONTAINER_SIZE] = {};
};

enum EquipmentSetUpdateState
{
    EQUIPMENT_SET_UNCHANGED = 0,
    EQUIPMENT_SET_CHANGED   = 1,
    EQUIPMENT_SET_NEW       = 2,
    EQUIPMENT_SET_DELETED   = 3
};

struct EquipmentSet
{
    EquipmentSet() = default;

    uint64 Guid;
    std::string Name;
    std::string IconName;
    uint32 IgnoreMask{0};
    ObjectGuid Items[EQUIPMENT_SLOT_END];
    EquipmentSetUpdateState state{EQUIPMENT_SET_NEW};
};

#define MAX_EQUIPMENT_SET_INDEX 10                          // client limit

typedef std::map<uint32, EquipmentSet> EquipmentSets;

struct ItemPosCount
{
    ItemPosCount(uint16 _pos, uint32 _count) : pos(_pos), count(_count) {}
    [[nodiscard]] bool isContainedIn(std::vector<ItemPosCount> const& vec) const;
    uint16 pos;
    uint32 count;
};
typedef std::vector<ItemPosCount> ItemPosCountVec;

struct SavedItem
{
    Item* item;
    uint16 dstpos;

    SavedItem(Item* _item, uint16 dstpos) : item(_item), dstpos(dstpos) {}
};

enum TransferAbortReason
{
    TRANSFER_ABORT_NONE                     = 0x00,
    TRANSFER_ABORT_ERROR                    = 0x01,
    TRANSFER_ABORT_MAX_PLAYERS              = 0x02,         // Transfer Aborted: instance is full
    TRANSFER_ABORT_NOT_FOUND                = 0x03,         // Transfer Aborted: instance not found
    TRANSFER_ABORT_TOO_MANY_INSTANCES       = 0x04,         // You have entered too many instances recently.
    TRANSFER_ABORT_ZONE_IN_COMBAT           = 0x06,         // Unable to zone in while an encounter is in progress.
    TRANSFER_ABORT_INSUF_EXPAN_LVL          = 0x07,         // You must have <TBC, WotLK> expansion installed to access this area.
    TRANSFER_ABORT_DIFFICULTY               = 0x08,         // <Normal, Heroic, Epic> difficulty mode is not available for %s.
    TRANSFER_ABORT_UNIQUE_MESSAGE           = 0x09,         // Until you've escaped TLK's grasp, you cannot leave this place!
    TRANSFER_ABORT_TOO_MANY_REALM_INSTANCES = 0x0A,         // Additional instances cannot be launched, please try again later.
    TRANSFER_ABORT_NEED_GROUP               = 0x0B,         // 3.1
    TRANSFER_ABORT_NOT_FOUND1               = 0x0C,         // 3.1
    TRANSFER_ABORT_NOT_FOUND2               = 0x0D,         // 3.1
    TRANSFER_ABORT_NOT_FOUND3               = 0x0E,         // 3.2
    TRANSFER_ABORT_REALM_ONLY               = 0x0F,         // All players on party must be from the same realm.
    TRANSFER_ABORT_MAP_NOT_ALLOWED          = 0x10,         // Map can't be entered at this time.
};

enum InstanceResetWarningType
{
    RAID_INSTANCE_WARNING_HOURS     = 1,                    // WARNING! %s is scheduled to reset in %d hour(s).
    RAID_INSTANCE_WARNING_MIN       = 2,                    // WARNING! %s is scheduled to reset in %d minute(s)!
    RAID_INSTANCE_WARNING_MIN_SOON  = 3,                    // WARNING! %s is scheduled to reset in %d minute(s). Please exit the zone or you will be returned to your bind location!
    RAID_INSTANCE_WELCOME           = 4,                    // Welcome to %s. This raid instance is scheduled to reset in %s.
    RAID_INSTANCE_EXPIRED           = 5
};

enum InstanceResetFailureReason : uint32
{
    INSTANCE_RESET_FAILED         = 0, // Cannot reset %s.  There are players still inside the instance.
    INSTANCE_RESET_FAILED_OFFLINE = 1, // Cannot reset %s.  There are players offline in your party.
    INSTANCE_RESET_FAILED_ZONING  = 2, // Cannot reset %s.  There are players in your party attempting to zone into an instance.
};

class InstanceSave;

enum RestFlag
{
    REST_FLAG_IN_TAVERN         = 0x1,
    REST_FLAG_IN_CITY           = 0x2,
    REST_FLAG_IN_FACTION_AREA   = 0x4, // used with AREA_FLAG_REST_ZONE_*
};

enum TeleportToOptions
{
    TELE_TO_GM_MODE             = 0x01,
    TELE_TO_NOT_LEAVE_TRANSPORT = 0x02,
    TELE_TO_NOT_LEAVE_COMBAT    = 0x04,
    TELE_TO_NOT_UNSUMMON_PET    = 0x08,
    TELE_TO_SPELL               = 0x10,
    TELE_TO_NOT_LEAVE_VEHICLE   = 0x20,
    TELE_TO_WITH_PET            = 0x40,
    TELE_TO_NOT_LEAVE_TAXI      = 0x80,
    // MergedWorlds stage 10 chunk 10.11: a teleport that can neither wait for the border's switch nor be refused (a map's unload sending its players
    // home): at a border it crosses with the set as it is, and the arrival repair changes it there (Player::_PrepareBorderDeparture)
    TELE_TO_MW_BORDER_NOW       = 0x100,
    // MergedWorlds (MW-DEV A1b, astral; plan A1b item 1, T898): "this map id": Player::ResolveTravelMap does not put a physical id on the
    // traveller's plane.  Server-side only, never on the wire.  An astral id is still folded to its physical map when the traveller may not stand
    // on it (plane closed, or no access)
    TELE_TO_EXACT_MAP           = 0x200
};

/// Type of environmental damages
enum EnviromentalDamage
{
    DAMAGE_EXHAUSTED = 0,
    DAMAGE_DROWNING  = 1,
    DAMAGE_FALL      = 2,
    DAMAGE_LAVA      = 3,
    DAMAGE_SLIME     = 4,
    DAMAGE_FIRE      = 5,
    DAMAGE_FALL_TO_VOID = 6                                 // custom case for fall without durability loss
};

enum PlayerChatTag
{
    CHAT_TAG_NONE       = 0x00,
    CHAT_TAG_AFK        = 0x01,
    CHAT_TAG_DND        = 0x02,
    CHAT_TAG_GM         = 0x04,
    CHAT_TAG_COM        = 0x08, // Commentator tag. Do not exist in clean client
    CHAT_TAG_DEV        = 0x10,
};

enum PlayedTimeIndex
{
    PLAYED_TIME_TOTAL = 0,
    PLAYED_TIME_LEVEL = 1
};

#define MAX_PLAYED_TIME_INDEX 2

// used at player loading query list preparing, and later result selection
enum PlayerLoginQueryIndex
{
    PLAYER_LOGIN_QUERY_LOAD_FROM                         = 0,
    PLAYER_LOGIN_QUERY_LOAD_AURAS                        = 3,
    PLAYER_LOGIN_QUERY_LOAD_SPELLS                       = 4,
    PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS                 = 5,
    PLAYER_LOGIN_QUERY_LOAD_DAILY_QUEST_STATUS           = 6,
    PLAYER_LOGIN_QUERY_LOAD_REPUTATION                   = 7,
    PLAYER_LOGIN_QUERY_LOAD_INVENTORY                    = 8,
    PLAYER_LOGIN_QUERY_LOAD_ACTIONS                      = 9,
    PLAYER_LOGIN_QUERY_LOAD_MAILS                        = 10,
    PLAYER_LOGIN_QUERY_LOAD_MAIL_ITEMS                   = 11,
    PLAYER_LOGIN_QUERY_LOAD_SOCIAL_LIST                  = 13,
    PLAYER_LOGIN_QUERY_LOAD_HOME_BIND                    = 14,
    PLAYER_LOGIN_QUERY_LOAD_SPELL_COOLDOWNS              = 15,
    PLAYER_LOGIN_QUERY_LOAD_DECLINED_NAMES               = 16,
    PLAYER_LOGIN_QUERY_LOAD_ACHIEVEMENTS                 = 18,
    PLAYER_LOGIN_QUERY_LOAD_CRITERIA_PROGRESS            = 19,
    PLAYER_LOGIN_QUERY_LOAD_EQUIPMENT_SETS               = 20,
    PLAYER_LOGIN_QUERY_LOAD_ENTRY_POINT                  = 21,
    PLAYER_LOGIN_QUERY_LOAD_GLYPHS                       = 22,
    PLAYER_LOGIN_QUERY_LOAD_TALENTS                      = 23,
    PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_DATA                 = 24,
    PLAYER_LOGIN_QUERY_LOAD_SKILLS                       = 25,
    PLAYER_LOGIN_QUERY_LOAD_WEEKLY_QUEST_STATUS          = 26,
    PLAYER_LOGIN_QUERY_LOAD_RANDOM_BG                    = 27,
    PLAYER_LOGIN_QUERY_LOAD_BANNED                       = 28,
    PLAYER_LOGIN_QUERY_LOAD_QUEST_STATUS_REW             = 29,
    PLAYER_LOGIN_QUERY_LOAD_INSTANCE_LOCK_TIMES          = 30,
    PLAYER_LOGIN_QUERY_LOAD_SEASONAL_QUEST_STATUS        = 31,
    PLAYER_LOGIN_QUERY_LOAD_MONTHLY_QUEST_STATUS         = 32,
    PLAYER_LOGIN_QUERY_LOAD_BREW_OF_THE_MONTH            = 34,
    PLAYER_LOGIN_QUERY_LOAD_CORPSE_LOCATION              = 35,
    PLAYER_LOGIN_QUERY_LOAD_CHARACTER_SETTINGS           = 36,
    PLAYER_LOGIN_QUERY_LOAD_PET_SLOTS                    = 37,
    PLAYER_LOGIN_QUERY_LOAD_OFFLINE_ACHIEVEMENTS_UPDATES = 38,
    // MergedWorlds account bank
    PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK                 = 39,
    PLAYER_LOGIN_QUERY_LOAD_ACCOUNT_BANK_ITEMS           = 40,
    // MergedWorlds world containers
    PLAYER_LOGIN_QUERY_LOAD_WORLD_ITEMS                  = 41,
    // MergedWorlds class system
    PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER                 = 42,
    PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_CLASSES         = 43,
    PLAYER_LOGIN_QUERY_LOAD_MW_CHARACTER_POWERS          = 44,      // Power step P7: parked stock power values (mw_character_power)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_BUILDS              = 45,      // Stage 6 chunk 6.4a: the talent and glyph toggles (mw_character_class_build)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_TALENTS_PARKED      = 46,      // Stage 6 chunk 6.4a: every parked talent row (the builds not in use)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_PICKS               = 47,      // Stage 6 chunk 6.4a: the pick order (mw_character_class_pick)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_GLYPHS              = 48,      // Stage 6 chunk 6.4c: every glyph page at rest (mw_character_class_glyphs)
    PLAYER_LOGIN_QUERY_LOAD_MW_LEARNED_SPELLS            = 49,      // Stage 6 chunk 6.1: the learned record (mw_character_learned_spell)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SPELLS_PARKED       = 50,      // Stage 6 chunk 6.2: every parked spell row, for the take-over at the first login
    PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_CHOICES             = 51,      // Stage 8 chunk 8.1: the equipment choices of every pair (mw_character_combo_equip_choice)
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_EQUIP_ITEMS         = 52,      // Stage 8 chunk 8.1: the class sets (character_world_item kind 1), with the item columns
    PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_INBOX               = 53,      // Stage 8 chunk 8.1: the inbox (mw_character_combo_inventory), with the item columns
    PLAYER_LOGIN_QUERY_LOAD_MW_CLASS_SKILLS_BEST         = 54,      // Stage 6 chunk 6.5b (D221): the greatest parked value of each skill line
    PLAYER_LOGIN_QUERY_LOAD_MW_CARRIED_ITEMS             = 55,      // Stage 9 chunk 9.1: the classes' carried inventories (mw_character_inventory), with the item columns
    PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_SETS                = 56,      // Stage 10 chunk 10.11: the remembered class set of each place (mw_character_world_set)
    PLAYER_LOGIN_QUERY_LOAD_MW_META                      = 57,      // 30-M2a: Meta Progression state (mw_character_meta)
    PLAYER_LOGIN_QUERY_LOAD_MW_META_COMBOS               = 58,      // 30-M2a: one row per class combination copy (mw_character_meta_combo)
    PLAYER_LOGIN_QUERY_LOAD_MW_META_NODES                = 59,      // 30-M2a: held nodes per copy and spec (mw_character_meta_node)
    PLAYER_LOGIN_QUERY_LOAD_MW_META_SOURCES              = 60,      // 30-M2a (paid by 30-M13): astral sources done (mw_character_meta_source)
    PLAYER_LOGIN_QUERY_LOAD_MW_IDENTITIES                = 61,      // Research 18 chunk 18.3: the identity of each world (mw_character_identity)
    PLAYER_LOGIN_QUERY_LOAD_MW_WORLD_POSITIONS           = 62,      // Research 18 chunk 18.14: the last position in each world (mw_character_world_position)
    // MW-DEV 66c (66e design Rev 2 section 2.4, S4: the next free indices at 66c's commit; the chunk that merges second renumbers its own)
    PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_LEARNED        = 63,      // 66c: the learned appearances (mw_character_appearance_learned), before _LoadInventory
    PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_APPLIED        = 64,      // 66c (read by 66e): the applied looks (mw_character_appearance_applied)
    PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFITS        = 65,      // 66c (read by 66e-2): the outfits (mw_character_outfit)
    PLAYER_LOGIN_QUERY_LOAD_MW_APPEARANCE_OUTFIT_SLOTS   = 66,      // 66c (read by 66e-2): the outfits' slots (mw_character_outfit_slot)
    PLAYER_LOGIN_QUERY_LOAD_MW_EQUIP_SETS                = 67,      // MW-DEV 67a: the equipment sets (mw_character_equip_set)
    PLAYER_LOGIN_QUERY_LOAD_MW_SAVED_PAIRS               = 68,      // MW-DEV 68a: the saved class pairs (mw_character_saved_pair)
    PLAYER_LOGIN_QUERY_LOAD_MW_APPARITION                = 69,      // MergedWorlds 29-L T2: the Identity Apparition settings (mw_character_apparition)
    PLAYER_LOGIN_QUERY_LOAD_MW_SERVICE_PICKS             = 70,      // MW-DEV 18.27 1C: the character service's picks to land (mw_character_service_pick)
    MAX_PLAYER_LOGIN_QUERY
};

// MW-DEV 67a (research 22 sections 3.4 and 5.4, D932 to D934; PLAN-67a68a Rev 1 section 2): an equipment set, a named record of the group choices
// (never of items), four per character.  choices: position i is equipment group id i (M10: keyed by group id, so a group added later appends and an
// older set reads it as not named); '0' to '3' a choice (0 none, 1 the Primary, 2 the Secondary, 3 the Bonus), '-' not named.  The pair is the one
// seated when it was saved, for the client's tooltip only (D933: a set is worn by slot under any pair)
#define MW_EQUIP_SETS_MAX                   4
#define MW_EQUIP_SET_NAME_MAX               16
#define MW_EQUIP_SET_ICON_MAX               100
#define MW_EQUIP_SET_CHOICES_MAX            64              // mw_character_equip_set.choices VARCHAR(64): room for 64 groups without a migration
#define MW_EQUIP_SET_NOT_NAMED              '-'
#define MW_EQUIP_SETS_PACKET_VERSION        1               // SMSG_MW_EQUIP_SETS (0x55C)
#define MW_EQUIP_SET_REQUEST_VERSION        1               // CMSG_MW_EQUIP_SET (0x55D)
#define MW_EQUIP_SET_REQUEST_INTERVAL_MS    250             // CMSG_MW_EQUIP_SET: one per 250 ms per session, the rest dropped
static_assert(MW_EQUIP_GROUP_COUNT <= MW_EQUIP_SET_CHOICES_MAX, "a set's choices string holds one digit per equipment group");

enum MWEquipSetAction : uint8
{
    MW_EQUIP_SET_ACTION_SAVE    = 1,                        // from the server's current choices (the client never sends choices, D958)
    MW_EQUIP_SET_ACTION_RENAME  = 2,                        // name and icon
    MW_EQUIP_SET_ACTION_DELETE  = 3,
    MW_EQUIP_SET_ACTION_WEAR    = 4,
};

struct MWEquipSet
{
    bool used = false;
    std::string name;
    std::string icon;
    uint8 primaryWorld = MW_CLASS_WORLD_NONE;
    uint16 primaryClassId = 0;
    uint8 secondaryWorld = MW_CLASS_WORLD_NONE;                     // MW_CLASS_WORLD_NONE: saved with no Secondary
    uint16 secondaryClassId = 0;
    std::string choices;
};

// MW-DEV 68a (research 22 sections 5.1-5.3; PLAN-67a68a Rev 2 section 3): the class book (SMSG_MW_CLASS_BOOK 0x559), the switch result
// (SMSG_MW_CLASS_SWITCH_RESULT 0x55A), the saved pairs (CMSG_MW_CLASS_PAIR 0x55B, mw_character_saved_pair) and the prepared pairs (0x54B for another
// place, a mw_character_world_set row written at once)
#define MW_SAVED_PAIRS_MAX                  8
#define MW_SAVED_PAIR_NAME_MAX              16
#define MW_CLASS_BOOK_HELD_MAX              128
#define MW_CLASS_BOOK_PREPARED_MAX          16
#define MW_CLASS_BOOK_WAITING_MAX           32
#define MW_CLASS_BOOK_PACKET_VERSION        1               // SMSG_MW_CLASS_BOOK (0x559)
#define MW_CLASS_SWITCH_RESULT_VERSION      1               // SMSG_MW_CLASS_SWITCH_RESULT (0x55A)
#define MW_CLASS_PAIR_REQUEST_VERSION       1               // CMSG_MW_CLASS_PAIR (0x55B)
#define MW_CLASS_PAIR_REQUEST_INTERVAL_MS   250             // CMSG_MW_CLASS_PAIR: one per 250 ms per session, the rest dropped

enum MWClassSwitchResult : uint8
{
    MW_CLASS_SWITCH_RESULT_REFUSED      = 1,                // the request was refused (the text says why)
    MW_CLASS_SWITCH_RESULT_PREPARED     = 4,                // a pair for another place was remembered for it (no class changed)
};

enum MWClassPairAction : uint8
{
    MW_CLASS_PAIR_ACTION_SAVE   = 1,
    MW_CLASS_PAIR_ACTION_RENAME = 2,
    MW_CLASS_PAIR_ACTION_DELETE = 3,
};

// A saved pair names classes, not records: it may name a class never held, or one closed now (the client shows it grey)
struct MWSavedPair
{
    bool used = false;
    std::string name;
    MWClassId primary;
    MWClassId secondary;                                            // Not set: no Secondary
};

enum PlayerDelayedOperations
{
    DELAYED_SAVE_PLAYER         = 0x01,
    DELAYED_RESURRECT_PLAYER    = 0x02,
    DELAYED_SPELL_CAST_DESERTER = 0x04,
    DELAYED_BG_MOUNT_RESTORE    = 0x08,                     ///< Flag to restore mount state after teleport from BG
    DELAYED_BG_TAXI_RESTORE     = 0x10,                     ///< Flag to restore taxi state after teleport from BG
    DELAYED_BG_GROUP_RESTORE    = 0x20,                     ///< Flag to restore group state after teleport from BG
    DELAYED_VEHICLE_TELEPORT    = 0x40,
    DELAYED_END
};

enum PlayerCharmedAISpells
{
    SPELL_T_STUN,
    SPELL_ROOT_OR_FEAR,
    SPELL_INSTANT_DAMAGE,
    SPELL_INSTANT_DAMAGE2,
    SPELL_HIGH_DAMAGE1,
    SPELL_HIGH_DAMAGE2,
    SPELL_DOT_DAMAGE,
    SPELL_T_CHARGE,
    SPELL_IMMUNITY,
    SPELL_FAST_RUN,
    NUM_CAI_SPELLS
};

// Player summoning auto-decline time (in secs)
#define MAX_PLAYER_SUMMON_DELAY                   (2*MINUTE)
#define MAX_MONEY_AMOUNT                       (0x7FFFFFFF-1)

struct ProgressionRequirement
{
    uint32 id;
    TeamId faction;
    std::string note;
    uint32 priority;
    bool checkLeaderOnly;
};

struct DungeonProgressionRequirements
{
    uint8  levelMin;
    uint8  levelMax;
    uint16 reqItemLevel;
    std::vector<ProgressionRequirement*> quests;
    std::vector<ProgressionRequirement*> items;
    std::vector<ProgressionRequirement*> achievements;
};

enum CharDeleteMethod
{
    CHAR_DELETE_REMOVE = 0,                      // Completely remove from the database
    CHAR_DELETE_UNLINK = 1                       // The character gets unlinked from the account,
                         // the name gets freed up and appears as deleted ingame
};

enum CurrencyItems
{
    ITEM_HONOR_POINTS_ID    = 43308,
    ITEM_ARENA_POINTS_ID    = 43307
};

enum ReferAFriendError
{
    ERR_REFER_A_FRIEND_NONE                          = 0x00,
    ERR_REFER_A_FRIEND_NOT_REFERRED_BY               = 0x01,
    ERR_REFER_A_FRIEND_TARGET_TOO_HIGH               = 0x02,
    ERR_REFER_A_FRIEND_INSUFFICIENT_GRANTABLE_LEVELS = 0x03,
    ERR_REFER_A_FRIEND_TOO_FAR                       = 0x04,
    ERR_REFER_A_FRIEND_DIFFERENT_FACTION             = 0x05,
    ERR_REFER_A_FRIEND_NOT_NOW                       = 0x06,
    ERR_REFER_A_FRIEND_GRANT_LEVEL_MAX_I             = 0x07,
    ERR_REFER_A_FRIEND_NO_TARGET                     = 0x08,
    ERR_REFER_A_FRIEND_NOT_IN_GROUP                  = 0x09,
    ERR_REFER_A_FRIEND_SUMMON_LEVEL_MAX_I            = 0x0A,
    ERR_REFER_A_FRIEND_SUMMON_COOLDOWN               = 0x0B,
    ERR_REFER_A_FRIEND_INSUF_EXPAN_LVL               = 0x0C,
    ERR_REFER_A_FRIEND_SUMMON_OFFLINE_S              = 0x0D
};

enum PlayerRestState
{
    REST_STATE_RESTED                                = 0x01,
    REST_STATE_NOT_RAF_LINKED                        = 0x02,
    REST_STATE_TIRED                                 = 0x03,
    REST_STATE_TIRED_XP_REDUCED                      = 0x04, // 50% XP
    REST_STATE_EXHAUSTED                             = 0x05, // 25% XP
    REST_STATE_RAF_LINKED                            = 0x06
};

enum AdditionalSaving
{
    ADDITIONAL_SAVING_NONE                      = 0x00,
    ADDITIONAL_SAVING_INVENTORY_AND_GOLD        = 0x01,
    ADDITIONAL_SAVING_QUEST_STATUS              = 0x02,
    ADDITIONAL_SAVING_ACHIEVEMENTS              = 0x04,
};

enum PlayerCommandStates
{
    CHEAT_NONE = 0x00,
    CHEAT_GOD = 0x01,
    CHEAT_CASTTIME = 0x02,
    CHEAT_COOLDOWN = 0x04,
    CHEAT_POWER = 0x08,
    CHEAT_WATERWALK = 0x10
};

// Used for OnGiveXP PlayerScript hook
enum PlayerXPSource
{
    XPSOURCE_KILL = 0,
    XPSOURCE_QUEST = 1,
    XPSOURCE_QUEST_DF = 2,
    XPSOURCE_EXPLORE = 3,
    XPSOURCE_BATTLEGROUND = 4,
    // MergedWorlds (research 37, 37-E2; PLAN 3.5): a module's report of what a body it owns earned (Ragnarok, City of Heroes) to
    // Player::AwardBodyExperience.  Never passed to OnPlayerGiveXP or GiveXP
    XPSOURCE_MODULE_KILL = 16,
    XPSOURCE_MODULE_QUEST = 17
};

// MergedWorlds (37-E2): 16 and up are module reports (the stock loot-recipient guard does not apply to them, Rev 1 Lane RO answer 3)
inline bool IsModuleXPSource(uint8 source) { return source >= XPSOURCE_MODULE_KILL; }

enum InstantFlightGossipAction
{
    GOSSIP_ACTION_TOGGLE_INSTANT_FLIGHT = 500
};

enum EmoteBroadcastTextID
{
    EMOTE_BROADCAST_TEXT_ID_STRANGE_GESTURES = 91243
};

std::ostringstream& operator<< (std::ostringstream& ss, PlayerTaxi const& taxi);

class Player;

// holder for Battleground data (pussywizard: not stored in db)
struct BGData
{
    BGData()  = default;

    uint32 bgInstanceID{0};
    BattlegroundTypeId bgTypeID{BATTLEGROUND_TYPE_NONE};
    TeamId bgTeamId{TEAM_NEUTRAL};
    uint32 bgQueueSlot{PLAYER_MAX_BATTLEGROUND_QUEUES};
    bool isInvited{false};
    bool bgIsRandom{false};

    GuidSet            bgAfkReporter;
    uint8              bgAfkReportedCount{0};
    time_t             bgAfkReportedTimer{0};
};

// holder for Entry Point data (pussywizard: stored in db)
struct EntryPointData
{
    EntryPointData()
    {
        ClearTaxiPath();
    }

    uint32 mountSpell{0};
    std::array<uint32, 2> taxiPath;
    WorldLocation joinPos;

    void ClearTaxiPath() { taxiPath.fill(0); }
    [[nodiscard]] bool HasTaxiPath() const { return taxiPath[0] && taxiPath[1]; }
};

struct TradeStatusInfo
{
    TradeStatusInfo() = default;

    TradeStatus Status{TRADE_STATUS_BUSY};
    ObjectGuid TraderGuid{};
    InventoryResult Result{EQUIP_ERR_OK};
    bool IsTargetResult{false};
    uint32 ItemLimitedByLimitCategory{0};
    uint8 Slot{0};
};

struct PendingSpellCastRequest
{
    uint32 spellId;
    uint32 category;
    WorldPacket requestPacket;
    bool isItem = false;
    bool cancelInProgress = false;

    PendingSpellCastRequest(uint32 spellId, uint32 category, WorldPacket&& packet, bool item = false, bool cancel = false)
        : spellId(spellId), category(category), requestPacket(std::move(packet)), isItem(item) , cancelInProgress(cancel) {}
};

class Player : public Unit, public GridObject<Player>
{
    friend class WorldSession;
    friend class CinematicMgr;
    friend void Item::AddToUpdateQueueOf(Player* player);
    friend void Item::RemoveFromUpdateQueueOf(Player* player);
public:
    explicit Player(WorldSession* session);
    ~Player() override;

    void CleanupsBeforeDelete(bool finalCleanup = true) override;

    void AddToWorld() override;
    void RemoveFromWorld() override;

    void SetObjectScale(float scale) override
    {
        Unit::SetObjectScale(scale);
        SetFloatValue(UNIT_FIELD_BOUNDINGRADIUS, scale * DEFAULT_WORLD_OBJECT_SIZE);
        SetFloatValue(UNIT_FIELD_COMBATREACH, scale * DEFAULT_COMBAT_REACH);
    }

    bool TeleportTo(uint32 mapid, float x, float y, float z, float orientation, uint32 options = 0, Unit* target = nullptr, bool newInstance = false);
    bool TeleportTo(WorldLocation const& loc, uint32 options = 0, Unit* target = nullptr)
    {
        return TeleportTo(loc.GetMapId(), loc.GetPositionX(), loc.GetPositionY(), loc.GetPositionZ(), loc.GetOrientation(), options, target);
    }
    bool TeleportToEntryPoint();

    // MergedWorlds (MW-DEV A1b, astral; plan A1b items 3 and 4, Rev 1 items 1, 2 and 9; E:\MW\SHARED.md section 12).  The map a teleport to mapid
    // goes to: an astral id stays when this character may stand on it (CanEnterAstralMap), else it folds to its physical map; a physical id with
    // TELE_TO_EXACT_MAP, a battleground or arena, or asked from a physical map stays; a physical id asked from an astral map goes to its twin when
    // the character may stand there.  When the id changes TELE_TO_EXACT_MAP is ORed into options, so a stored (delayed) teleport is not resolved
    // again.  Pure: reads this player, the session's security, MapWorlds (the open mask, the registry's shared lock) and sMapStore; creates no
    // map.  The player's map thread or the world thread (thread rule T3).  Logs one server.mwastral line when it changes the id
    [[nodiscard]] uint32 ResolveTravelMap(uint32 mapid, uint32& options) const;
    // The astral access bit (mw_character.flags 0x20, MW_CHARACTER_FLAG_ASTRAL_ACCESS), or account security GAMEMASTER and up (T874 Q-I5).
    // Before the class set loads it reads the flags the login read first (m_mwLoginCharacterFlags).  Review M2, UNTIL A2: always false for a
    // guarded (client) session (IsAstralClientGuarded)
    [[nodiscard]] bool HasAstralAccess() const;
    // An astral map's world has its astral plane open and this character has access.  False for a physical id
    [[nodiscard]] bool CanEnterAstralMap(uint32 mapid) const;
    // .mwastral access: sets or clears the access bit (written at once in the world).  The world thread
    void SetAstralAccess(bool on);
    // MW-DEV A1b review M2 (UNTIL A2): the real-client guard applies to this player: MWAstralClientGuard() (MapWorlds.h, the one switch) and no
    // session or a session with a socket (WorldSession::IsHeadless false).  Any thread
    [[nodiscard]] bool IsAstralClientGuarded() const;

    void SetSummonPoint(uint32 mapid, float x, float y, float z, uint32 delay = 0, bool asSpectator = false);
    [[nodiscard]] bool IsSummonAsSpectator() const;
    void SetSummonAsSpectator(bool on) { m_summon_asSpectator = on; }
    void SummonIfPossible(bool agree, ObjectGuid summoner_guid);
    [[nodiscard]] time_t GetSummonExpireTimer() const { return m_summon_expire; }

    bool Create(ObjectGuid::LowType guidlow, CharacterCreateInfo* createInfo);
    uint8 GetCreateOutfitId() const { return m_createOutfitId; }
    std::vector<uint8> const& GetCreateModData() const { return m_createModData; }
    // MergedWorlds research 18 chunk 18.4a (MWDevNotes research\18-4-PLAN-Rev1.md B): the core create block of this character's creation (present
    // false otherwise); valid only while it is being created (Player::Create to the creation's commit).  InitClassSetAtCreate: the class set, the
    // records and the identities from it (Player::Create's end).  AppendCreateClassFlags: the records' NATIVE flag into the creation's transaction,
    // after SaveToDB.  ActivateClassesMadeAtCreate: the first login's OnClassActivated of each seated class not of Azeroth (MW_CHARACTER_FLAG_SET_AT_CREATE)
    MWCreateBlock const& GetMWCreateBlock() const { return m_mwCreateBlock; }
    void InitClassSetAtCreate(MWCreateBlock const& block);
    void AppendCreateClassFlags(CharacterDatabaseTransaction trans) const;
    void ActivateClassesMadeAtCreate();

    void Update(uint32 time) override;

    PlayerFlags GetPlayerFlags() const { return PlayerFlags(GetUInt32Value(PLAYER_FLAGS)); }
    bool HasPlayerFlag(PlayerFlags flags) const { return HasFlag(PLAYER_FLAGS, flags) != 0; }
    void SetPlayerFlag(PlayerFlags flags) { SetFlag(PLAYER_FLAGS, flags); }
    void RemovePlayerFlag(PlayerFlags flags) { RemoveFlag(PLAYER_FLAGS, flags); }
    void ReplaceAllPlayerFlags(PlayerFlags flags) { SetUInt32Value(PLAYER_FLAGS, flags); }

    static bool BuildEnumData(PreparedQueryResult result, WorldPacket* data);

    [[nodiscard]] bool IsClass(Classes playerClass, ClassContext context = CLASS_CONTEXT_NONE) const override;

    void SetInWater(bool apply);

    [[nodiscard]] bool IsInWater() const override { return m_isInWater; }
    [[nodiscard]] bool IsFalling() const;
    bool IsInAreaTriggerRadius(AreaTrigger const* trigger, float delta = 0.f) const;

    void SendInitialPacketsBeforeAddToMap(MWInitialPacketsReason reason);   // MW-DEV 75a: reason, for SMSG_MW_SPELL_OWNERS (no default)
    void SendInitialPacketsAfterAddToMap();
    void SendTransferAborted(uint32 mapid, TransferAbortReason reason, uint8 arg = 0);
    void SendInstanceResetWarning(uint32 mapid, Difficulty difficulty, uint32 time, bool onEnterMap);

    bool CanInteractWithQuestGiver(Object* questGiver);
    Creature* GetNPCIfCanInteractWith(ObjectGuid const& guid, uint32 npcflagmask);
    [[nodiscard]] GameObject* GetGameObjectIfCanInteractWith(ObjectGuid const& guid, GameobjectTypes type) const;

    void ToggleAFK();
    void ToggleDND();
    [[nodiscard]] bool isAFK() const { return HasPlayerFlag(PLAYER_FLAGS_AFK); }
    [[nodiscard]] bool isDND() const { return HasPlayerFlag(PLAYER_FLAGS_DND); }
    [[nodiscard]] uint8 GetChatTag() const;
    std::string autoReplyMsg;

    uint32 GetBarberShopCost(uint8 newhairstyle, uint8 newhaircolor, uint8 newfacialhair, BarberShopStyleEntry const* newSkin = nullptr);

    PlayerSocial* GetSocial() { return m_social; }

    PlayerTaxi m_taxi;
    // atCreation: only Player::Create passes true (MergedWorlds stage 4, D29: the Death Knight's old-world flight points are given at creation only)
    void InitTaxiNodesForLevel(bool atCreation = false) { m_taxi.InitTaxiNodesForLevel(getRace(), getClass(), GetLevel(), atCreation); }
    bool ActivateTaxiPathTo(std::vector<uint32> const& nodes, Creature* npc = nullptr, uint32 spellid = 1);
    bool ActivateTaxiPathTo(uint32 taxi_path_id, uint32 spellid = 1);
    void CleanupAfterTaxiFlight();
    void ContinueTaxiFlight();
    void SendTaxiNodeStatusMultiple();
    // mount_id can be used in scripting calls

    [[nodiscard]] bool IsCommentator() const { return HasPlayerFlag(PLAYER_FLAGS_COMMENTATOR2); }
    void SetCommentator(bool on) { ApplyModFlag(PLAYER_FLAGS, PLAYER_FLAGS_COMMENTATOR2, on); }
    [[nodiscard]] bool IsDeveloper() const { return HasPlayerFlag(PLAYER_FLAGS_DEVELOPER); }
    void SetDeveloper(bool on) { ApplyModFlag(PLAYER_FLAGS, PLAYER_FLAGS_DEVELOPER, on); }
    void SetBeastMaster(bool on) { if (on) SetUnitFlag(UNIT_FLAG_NON_ATTACKABLE); else RemoveUnitFlag(UNIT_FLAG_NON_ATTACKABLE); }
    [[nodiscard]] bool isAcceptWhispers() const { return m_ExtraFlags & PLAYER_EXTRA_ACCEPT_WHISPERS; }
    void SetAcceptWhispers(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_ACCEPT_WHISPERS; else m_ExtraFlags &= ~PLAYER_EXTRA_ACCEPT_WHISPERS; }
    [[nodiscard]] bool IsAcceptGroupInvites() const { return !(m_ExtraFlags & PLAYER_EXTRA_DECLINE_GROUP_INVITES); }
    void SetAcceptGroupInvites(bool on) { if (on) m_ExtraFlags &= ~PLAYER_EXTRA_DECLINE_GROUP_INVITES; else m_ExtraFlags |= PLAYER_EXTRA_DECLINE_GROUP_INVITES; }
    [[nodiscard]] bool IsGameMaster() const { return m_ExtraFlags & PLAYER_EXTRA_GM_ON; }
    [[nodiscard]] bool CanBeGameMaster() const;
    void SetGameMaster(bool on);
    [[nodiscard]] bool isGMChat() const { return m_ExtraFlags & PLAYER_EXTRA_GM_CHAT; }
    void SetGMChat(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_GM_CHAT; else m_ExtraFlags &= ~PLAYER_EXTRA_GM_CHAT; }
    [[nodiscard]] bool IsGMSpectator() const { return m_ExtraFlags & PLAYER_EXTRA_GM_SPECTATOR; }
    void SetGMSpectator(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_GM_SPECTATOR; else m_ExtraFlags &= ~PLAYER_EXTRA_GM_SPECTATOR; }

    [[nodiscard]] bool isTaxiCheater() const { return m_ExtraFlags & PLAYER_EXTRA_TAXICHEAT; }
    void SetTaxiCheater(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_TAXICHEAT; else m_ExtraFlags &= ~PLAYER_EXTRA_TAXICHEAT; }
    [[nodiscard]] bool isGMVisible() const { return !(m_ExtraFlags & PLAYER_EXTRA_GM_INVISIBLE); }
    void SetGMVisible(bool on);
    bool Has310Flyer(bool checkAllSpells, uint32 excludeSpellId = 0);
    void SetHas310Flyer(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_HAS_310_FLYER; else m_ExtraFlags &= ~PLAYER_EXTRA_HAS_310_FLYER; }
    void SetPvPDeath(bool on) { if (on) m_ExtraFlags |= PLAYER_EXTRA_PVP_DEATH; else m_ExtraFlags &= ~PLAYER_EXTRA_PVP_DEATH; }

    // MergedWorlds (37-E2): source is what the caller passed to OnPlayerGiveXP; only Player::AwardBodyExperience reads it
    void GiveXP(uint32 xp, Unit* victim, float group_rate = 1.0f, bool isLFGReward = false, PlayerXPSource source = XPSOURCE_KILL);
    void GiveLevel(uint8 level);

    void InitStatsForLevel(bool reapplyMods = false);

    [[nodiscard]] bool HasActivePowerType(Powers power) override;

    // MergedWorlds powers (ask 16; MWDevNotes research 08 section 7.1, PlayerClassSet.cpp).  A player has a power only if one of its active
    // classes uses it: the active power mask is the union of the active classes' mw_class.power_mask (MWClassSet::activePowerMask) or, while a
    // game identity form sets one (SetFormPowerMask: a Ragnarok or City of Heroes form is the whole character), the form's mask alone.  A power
    // outside it has maximum 0 whatever items and auras add (UpdateMaxPower), so its value clamps to 0 and its bar is gone on the client.
    // Before the class set is loaded (a character being created, the start of a login) the mask is the class byte's WoW class's.  Read and
    // written on the player's map thread only (or the world thread while the player is in no map, or while the maps are not updating)
    [[nodiscard]] uint32 GetActivePowerMask() const;
    // The classes' mask, the form's left out (it decides the base mana: a form replaces the maximum itself, through its module's hook)
    [[nodiscard]] uint32 GetClassSetPowerMask() const;
    // The classes' mask a set of classes has (the union of their mw_class.power_mask, as _RecomputeClassSet builds it; the Bonus is one of the
    // classes given).  The class switch engine compares it before and after a switch: a stock power that leaves the mask parks its value, one
    // that comes back takes its parked value again (power step P7)
    [[nodiscard]] static uint32 GetClassesPowerMask(std::vector<MWClassId> const& classes);
    [[nodiscard]] uint32 GetFormPowerMask() const { return m_mwFormPowerMask; }
    // mask 0: no form.  A module sets its form's mask going in, before it sets the form's displayed power and values, and clears it going out
    // before it puts back the character's displayed power and the values it saved (the maxima have to be back first, or they clamp to 0).
    // displayPower is the form's own power, the one shown in it.  A form that leaves the character's own abilities usable (Ragnarok's Midgard
    // Worldwalker) adds GetClassSetPowerMask() to its mask, or those abilities' powers have maximum 0 in it.  Every maximum follows at once,
    // the form's own index from 8 too (UpdateAllMaxPowers)
    void SetFormPowerMask(uint32 mask, Powers displayPower = POWER_MANA);
    // Stage 10 chunk 10.2 (MWDevNotes research 15 section 4.5, TODO T24): the core holds a game form's seam (PlayerClassSet.cpp).  A module with a
    // form (registered MWGameFormHandler) calls BeginGameForm exactly where it takes the character's own values today, before its own flag goes
    // on, and EndGameForm exactly where its flag goes off; it keeps no copy of its own of the character's level, experience, money, health or
    // powers, and reads them back from GetGameFormOwnValues.  Only one form can be on.  The player's own thread (its map thread, or the world
    // thread while it is in no map or the maps are not updating), as SetFormPowerMask
    // The world whose form is on, MW_CLASS_WORLD_NONE for none
    [[nodiscard]] uint8 GetGameFormWorld() const { return m_mwGameFormWorld; }
    // Valid from BeginGameForm until the next BeginGameForm (so a module's leave still reads them after EndGameForm)
    [[nodiscard]] MWGameFormOwnValues const& GetGameFormOwnValues() const { return m_mwGameFormOwn; }
    // A stock power that is live in the form (Midgard Worldwalker): its value now is the one put back and saved.  Only while a form is on
    void SetGameFormOwnPower(Powers power, uint32 value);
    // False (logged) if any form is on, while IsGameFormHeld(), or if the world's form handler does not want the map the character is on: the
    // module then does not enter.  Else the own values are taken from the unit, once, and the world's form is on
    bool BeginGameForm(uint8 world);
    // The form is off; its own values stay readable, and the own level is "being put back" (_GetClassSetLevel keeps the last own level until the
    // unit holds it again, and the saves write the own values until then)
    void EndGameForm(uint8 world);
    // A transfer is under way after a forced leave (LeaveGameFormForTransfer): no form is entered until the arrival
    [[nodiscard]] bool IsGameFormHeld() const { return m_mwGameFormHeld; }
    // Milliseconds since a form last ended, 0xFFFFFFFF when none has since the login
    [[nodiscard]] uint32 GetGameFormEndedMSAgo() const;
    // The forced leave: the form's handler leaves the form now (both halves, in the world, on the form's own map) and the hold is set.  Its one
    // caller (Player::TeleportTo's far branch) decides that the destination is not the form's world; nothing here looks at a world or a map.
    // False when the teleport was asked for inside a spell that is being carried out (an instant cast or an item's use, from a packet): it is then
    // put on the stock delayed path (as a teleport asked for in Unit::Update is) and the leave runs when Player::Update carries it out, never
    // inside the spell (the leave moves bags, which may hold the item being used, and unlearns the form's spells)
    bool LeaveGameFormForTransfer(WorldLocation const& destination, uint32 options);
    // Every power's maximum again (UpdateMaxPower): the stock seven, and each index from POWER_EXT_START that is active or still has a maximum
    // (one that just stopped being active clamps to 0), never all 32, so OnPlayerAfterUpdateMaxPower is not sent for 25 unused indexes.  An
    // active index from 8 gets its maximum from its game's module through that hook (research 08 section 2.7: the hook is the per-power handler)
    void UpdateAllMaxPowers();
    // The power the character shows (UNIT_FIELD_BYTES_0 byte 3) when nothing else decides it: in a game identity form the form's own power
    // (SetFormPowerMask), else a Druid form's power, else the Primary's main power, else the first power another active class has, else mana
    // (with maximum 0, the stock unit frames' empty bar).  All of them only when active.  A class's main power: a WoW class's ChrClasses
    // power type, any other class's lowest power_mask bit (never the runes)
    [[nodiscard]] Powers GetDefaultDisplayPower() const;
    // The base (create) mana at a level: 0 while no active class uses mana (the form's mask is not looked at), else the class byte's
    // player_class_stats.BaseMana or, for a class byte that has none (Warrior, Rogue, Death Knight), the Paladin's at that level: the pool a WoW
    // class with no mana of its own has with a mana class beside it (the converter filled those rows from the Paladin's until power step P4)
    [[nodiscard]] uint32 GetClassBaseMana(uint8 level) const;

    // .cheat command related
    [[nodiscard]] bool GetCommandStatus(uint32 command) const { return _activeCheats & command; }
    void SetCommandStatusOn(uint32 command) { _activeCheats |= command; }
    void SetCommandStatusOff(uint32 command) { _activeCheats &= ~command; }

    // Played Time Stuff
    time_t m_logintime;
    time_t m_Last_tick;
    uint32 m_Played_time[MAX_PLAYED_TIME_INDEX];
    uint32 GetTotalPlayedTime() { return m_Played_time[PLAYED_TIME_TOTAL]; }
    uint32 GetLevelPlayedTime() { return m_Played_time[PLAYED_TIME_LEVEL]; }

    void setDeathState(DeathState s, bool despawn = false) override;                   // overwrite Unit::setDeathState

    void SetRestState(uint32 triggerId);
    void RemoveRestState();
    uint32 GetXPRestBonus(uint32 xp);
    [[nodiscard]] float GetRestBonus() const { return _restBonus; }
    void SetRestBonus(float restBonusNew);

    [[nodiscard]] bool HasRestFlag(RestFlag restFlag) const { return (_restFlagMask & restFlag) != 0; }
    void SetRestFlag(RestFlag restFlag, uint32 triggerId = 0);
    void RemoveRestFlag(RestFlag restFlag);
    [[nodiscard]] uint32 GetInnTriggerId() const { return _innTriggerId; }

    PetStable* GetPetStable() { return m_petStable.get(); }
    PetStable& GetOrInitPetStable();
    [[nodiscard]] PetStable const* GetPetStable() const { return m_petStable.get(); }

    [[nodiscard]] Pet* GetPet() const;
    // MergedWorlds chunk 24-P1 (D990): createdBySpellId, the spell that summons the pet (0: not known, the stock behaviour), is set on a new pet
    // and its owning class resolved before the old pet is removed and before the first save; also set on a known pet loaded from a row that has
    // no spell (not for a spell with a duration)
    Pet* SummonPet(uint32 entry, float x, float y, float z, float ang, PetType petType, Milliseconds duration = 0ms, uint32 healthPct = 0,
        uint32 createdBySpellId = 0);
    void RemovePet(Pet* pet, PetSaveMode mode, bool returnreagent = false);
    bool CanPetResurrect();
    bool IsExistPet();
    Pet* CreatePet(Creature* creatureTarget, uint32 spellID = 0);
    Pet* CreatePet(uint32 creatureEntry, uint32 spellID = 0);

    [[nodiscard]] uint32 GetPhaseMaskForSpawn() const;                // used for proper set phase for DB at GM-mode creature/GO spawn

    /// Handles said message in regular chat based on declared language and in config pre-defined Range.
    void Say(std::string_view text, Language language, WorldObject const* = nullptr) override;
    void Say(uint32 textId, WorldObject const* target = nullptr) override;
    /// Handles yelled message in regular chat based on declared language and in config pre-defined Range.
    void Yell(std::string_view text, Language language, WorldObject const* = nullptr) override;
    void Yell(uint32 textId, WorldObject const* target = nullptr) override;
    /// Outputs an universal text which is supposed to be an action.
    void TextEmote(std::string_view text, WorldObject const* = nullptr, bool = false) override;
    void TextEmote(uint32 textId, WorldObject const* target = nullptr, bool isBossEmote = false) override;
    /// Handles whispers from Addons and players based on sender, receiver's guid and language.
    void Whisper(std::string_view text, Language language, Player* receiver, bool = false) override;
    void Whisper(uint32 textId, Player* target, bool isBossWhisper = false) override;
    /// Returns true if @p text contains any word from the `chat_filter` DB table (substring, case-insensitive).
    static bool IsChatFiltered(std::string_view text);

    /*********************************************************/
    /***                    STORAGE SYSTEM                 ***/
    /*********************************************************/

    void SetVirtualItemSlot(uint8 i, Item* item);
    void SetSheath(SheathState sheathed) override;             // overwrite Unit version
    uint8 FindEquipSlot(ItemTemplate const* proto, uint32 slot, bool swap) const;
    // MergedWorlds (MW-DEV R8a-4, W5): may this one-hand or off-hand weapon go in the off hand? Dual Wield, or a module through
    // OnPlayerCanHoldOffHandWeapon (see its contract). With no module answering it equals CanDualWield().
    [[nodiscard]] bool CanHoldOffHandWeapon(ItemTemplate const* proto) const;
    // MergedWorlds (MW-DEV4 S8, Lane RO; Lane Core review): does this main-hand weapon's subclass (Polearm, Staff, Fishing Pole) keep the off hand empty? True for those
    // unless a module answers OnPlayerCanHoldOffHandWithMainHand (see its contract); false for any other subclass. With no module it is the stock test.
    [[nodiscard]] bool IsMainHandSubclassTwoHanded(ItemTemplate const* mainHandProto) const;
    uint32 GetItemCount(uint32 item, bool inBankAlso = false, Item* skipItem = nullptr) const;
    uint32 GetItemCountWithLimitCategory(uint32 limitCategory, Item* skipItem = nullptr) const;
    [[nodiscard]] Item* GetItemByGuid(ObjectGuid guid) const;
    [[nodiscard]] Item* GetItemByEntry(uint32 entry) const;
    [[nodiscard]] Item* GetItemByPos(uint16 pos) const;
    [[nodiscard]] Item* GetItemByPos(uint8 bag, uint8 slot) const;
    [[nodiscard]] Bag*  GetBagByPos(uint8 slot) const;
    [[nodiscard]] uint32 GetFreeInventorySpace() const;
    // MergedWorlds four carried inventories (stage 9 chunk 9.2a, research 13 section 6.2): the free places for an item to be made (nullptr: an item not
    // known yet), in the inventories the store would put it in: the selected inventory (the stock count above, unchanged) and every other inventory
    // CanStoreItem overflows into for that item.  So a spell that asks for free space and then stores (Spell::CheckItems, AutoStoreLoot) agrees with
    // the store (chunk 9.2b: the selected inventory only when it may hold the item, then each inventory of Player::GetCarriedOverflowMask)
    [[nodiscard]] uint32 GetFreeInventorySpace(ItemTemplate const* proto) const;
    [[nodiscard]] inline Item* GetUseableItemByPos(uint8 bag, uint8 slot) const //Does additional check for disarmed weapons
    {
        if (!CanUseAttackType(GetAttackBySlot(slot)))
            return nullptr;
        return GetItemByPos(bag, slot);
    }
    [[nodiscard]] Item* GetWeaponForAttack(WeaponAttackType attackType, bool useable = false) const;
    bool HasWeapon(WeaponAttackType type) const override { return GetWeaponForAttack(type, false); }
    bool HasWeaponForAttack(WeaponAttackType type) const override { return (Unit::HasWeaponForAttack(type) && GetWeaponForAttack(type, true)); }
    [[nodiscard]] Item* GetShield(bool useable = false) const;
    static WeaponAttackType GetAttackBySlot(uint8 slot);        // MAX_ATTACK if not weapon slot
    std::vector<Item*>& GetItemUpdateQueue() { return m_itemUpdateQueue; }
    static bool IsInventoryPos(uint16 pos) { return IsInventoryPos(pos >> 8, pos & 255); }
    static bool IsInventoryPos(uint8 bag, uint8 slot);
    static bool IsEquipmentPos(uint16 pos) { return IsEquipmentPos(pos >> 8, pos & 255); }
    static bool IsEquipmentPos(uint8 bag, uint8 slot);
    static bool IsBagPos(uint16 pos);
    static bool IsBankPos(uint16 pos) { return IsBankPos(pos >> 8, pos & 255); }
    static bool IsBankPos(uint8 bag, uint8 slot);
    // MergedWorlds account bank: an account bank bag slot, or anything inside an account bank bag or vault (never the vault slot itself)
    static bool IsAccountBankPos(uint16 pos) { return IsAccountBankPos(pos >> 8, pos & 255); }
    static bool IsAccountBankPos(uint8 bag, uint8 slot);
    // MergedWorlds: the light source slot 237 sits between the account vaults and the world vaults
    static bool IsAccountBankVaultSlot(uint8 slot) { return (slot >= ACCOUNT_BANK_VAULT_SLOT_START && slot < ACCOUNT_BANK_VAULT_SLOT_END) || (slot >= WORLD_BANK_VAULT_SLOT_START && slot < WORLD_BANK_VAULT_SLOT_END); }
    // MergedWorlds world bank: the tab a vault slot belongs to (WORLD_BANK_ACCOUNT for the account bank's own), and the vault slots of a tab
    static uint8 GetVaultSlotWorld(uint8 slot) { return slot < WORLD_BANK_VAULT_SLOT_START ? uint8(WORLD_BANK_ACCOUNT) : uint8(1 + (slot - WORLD_BANK_VAULT_SLOT_START) / WORLD_BANK_VAULTS_PER_WORLD); }
    static uint8 GetWorldVaultSlotStart(uint8 world) { return world == WORLD_BANK_ACCOUNT ? uint8(ACCOUNT_BANK_VAULT_SLOT_START) : uint8(WORLD_BANK_VAULT_SLOT_START + (world - 1) * WORLD_BANK_VAULTS_PER_WORLD); }
    static uint8 GetWorldVaultSlotEnd(uint8 world) { return world == WORLD_BANK_ACCOUNT ? uint8(ACCOUNT_BANK_VAULT_SLOT_END) : uint8(GetWorldVaultSlotStart(world) + WORLD_BANK_VAULTS_PER_WORLD); }
    // Modules say which worlds are on at startup, before any session exists.  It's read only after that
    static void SetWorldBankEnabled(uint8 world, bool enabled);
    static bool IsWorldBankEnabled(uint8 world);
    static uint8 GetWorldBankEnabledMask();                 // Bit (world - 1) for each world that's on

    // MergedWorlds world equipment (PlayerWorldEquipment.cpp, E:\MW\SHARED.md).  A world's module registers at startup, before any session
    // exists: how many slots its equipment has (at most WORLD_CONTAINER_SIZE) and who decides the client's drags.  Unregistered worlds have
    // none, and their saved rows are left alone
    static void RegisterWorldEquipment(uint8 world, uint8 slotCount, WorldEquipmentHandler* handler);
    static uint8 GetWorldEquipmentSlotCount(uint8 world);
    static WorldEquipmentHandler* GetWorldEquipmentHandler(uint8 world);
    // The bag byte of a world's container (NULL_BAG if none), and back
    static uint8 GetWorldContainerAddress(uint8 block, uint8 world);
    static bool GetWorldContainerOfAddress(uint8 bag, uint8& block, uint8& world);
    static bool IsWorldContainerAddress(uint8 bag);
    static bool IsWorldEquipmentPos(uint16 pos) { return IsWorldEquipmentPos(pos >> 8, pos & 255); }
    static bool IsWorldEquipmentPos(uint8 bag, uint8 slot);
    static ObjectGuid::LowType GetWorldContainerGuidCounter(uint8 block, uint8 world);

    // MergedWorlds four carried inventories (stage 9, PlayerCarriedInventory.cpp).  The address test: bag bytes 91 to 110 are the holders and held bag
    // places of the inventories that are not selected.  They are NOT world containers for the classifiers (IsWorldContainerAddress is false for them),
    // GetBagByPos resolves them, and every packet that names a place refuses them (IsValidPos, WorldSession::RefuseWorldContainerPos)
    static bool IsCarriedHolderAddress(uint8 bag) { return bag >= MW_CARRIED_ADDRESS_FIRST && bag < MW_CARRIED_ADDRESS_END; }
    // The inventory (0 to 3) an address belongs to, and the bag place (0 to 3) it is, or -1 for the holder
    static bool GetCarriedAddressInfo(uint8 bag, uint8& inventory, int8& bagPlace);
    static uint8 GetCarriedHolderAddress(uint8 inventory) { return uint8(MW_CARRIED_ADDRESS_FIRST + MW_CARRIED_ADDRESSES_PER_INVENTORY * inventory); }
    static uint8 GetCarriedBagAddress(uint8 inventory, uint8 bagPlace) { return uint8(GetCarriedHolderAddress(inventory) + 1 + bagPlace); }
    // The inventory in the stock carried slots: the SELECTED one (chunk 9.3: Shared, or the inventory of a class in a class slot; research 13 section 4)
    [[nodiscard]] uint8 GetSelectedCarriedInventory() const { return m_mwSelectedInventory; }
    // Chunk 9.3 (research 13 section 4.2, D309): the player's choice of which inventory sits in the stock carried slots.  Instant and memory only: the
    // selected inventory's objects go to its holder and held bag addresses and the asked one's come into the stock slots (pointers and slot fields, as
    // Player::SetBankBagPage pages the bank's bag slots; no item enters the update queue, no item row is written); the one byte written is
    // mw_character.active_inventory, with the next save.  Refused with nothing changed and one chat line (refusal: the reason, for a GM command): not
    // one of the four or its class slot empty, a class switch waiting or running, a trade open, the slots borrowed by a game module
    // (AreCarriedSlotsBorrowed), looting an item, a spell cast from or at an item, leaving the world, the last change less than a second ago.  Allowed in
    // combat, dead, and at a vendor, bank, mail or auction window.  Asking for the inventory already selected changes nothing and succeeds.  On success
    // SMSG_MW_INVENTORY is sent
    bool SelectCarriedInventory(uint8 inventory, std::string* refusal);
    // Chunk 9.3 (research 13 section 9.2): SMSG_MW_INVENTORY (0x547), the four inventories and which one is selected
    void SendCarriedInventories();
    // Chunk 9.6 (TODO T143 c and l): the message again when the selection's freeze may have started or ended where the core is told: a trade opened or
    // closed (TradeHandler, Player::TradeCancel), and a module registered with RegisterCarriedSlotsUser whose set went into or out of the stock slots
    // (the module calls this: mod-rowow since chunk W1, T127).  Nothing before the login's message went, or while leaving the world
    void OnCarriedFreezeChanged();
    // Chunk 9.3: the expiry of a held bag's duration (Item::UpdateDuration): a bag held at a held bag address is destroyed there with its contents, never
    // by its own slot (19 + n is the selected inventory's bag place n).  False when the item is no held bag (the stock destroy then runs)
    bool DestroyHeldCarriedBagOnExpiry(Item* item);
    [[nodiscard]] bool IsCarriedInventoryLoaded(uint8 inventory) const { return inventory < MW_CARRIED_INVENTORY_COUNT && m_mwInventories[inventory].loaded; }
    // The class a loaded class inventory belongs to (false for Shared or an inventory that is not loaded)
    bool GetCarriedInventoryClass(uint8 inventory, uint8& world, uint32& key) const;
    // Chunk W2a (research 19 section 5 row W2; the W2 contract W2.2, W2.3, W2.4, W2.7a; scratch\sW2 DESIGN-CHECK.md "Final W2a header").
    // W2.2: the carried inventory (1-3) LOADED now for this class: m_mwInventories[i].loaded, world == cls.world, m_mwInventories[i].key ==
    // GetClassInventoryKey's key (not the slot: an inventory can stay loaded under a class that left its slot).  MW_CARRIED_INVENTORY_COUNT when none.
    // Memory only; the player's own thread
    [[nodiscard]] uint8 GetCarriedInventoryOfClass(MWClassId cls) const;
    // The key a class's carried inventory rows are written under: the key of the ONE record (cls.world, classId == cls.id), with no record the class id
    // (D362); false (key 0) with two or more records of the class.  Memory only
    bool GetClassInventoryKey(MWClassId cls, uint32& key) const;
    // W2.3 (D666): a new item into carried inventory `inventory` (0 Shared, 1-3 a loaded class inventory), selected or held.  bagPlace -1: the
    // inventory's own search, the whole count or nothing.  bagPlace 0-3: that empty, unreserved bag place; the item an INVTYPE_BAG, count 1 (selected:
    // stored at the stock bag slot with its effects on, as the exchange puts them on; held: held by hand); a BoE bag binds.  Asks the world rule and
    // MayCarriedBagPlaceHold; no module equip hook.  Refused, nothing created: EQUIP_ERR_* and *refusal.  Nothing mailed.  The player's own thread, in
    // the world (not while loading or leaving)
    InventoryResult StoreNewItemInCarriedInventory(uint8 inventory, uint32 itemEntry, uint32 count, int8 bagPlace, Item** stored = nullptr, std::string* refusal = nullptr);
    // W2.4 (D588 step 2).  The adoption: three steps in ONE call stack on the player's own thread, with no update, packet or item change of this player
    // between them.
    // 1. Prepare: decides the mode and every item's place; changes nothing (but Item::LoadFromDB's own fix-ups).  False: plan.refusal and *refusal set,
    //    one log line.  Blocking: a flush and reads.  W2a: always WAIT "the adoption is not built yet (W2b)"
    bool PrepareAdoptClassInventoryItems(MWClassId cls, std::vector<MWClassInventoryAdoptItem> const& items, MWClassInventoryAdoptPlan& plan, std::string* refusal);
    // 2. Into the CALLER's transaction, row lock (AppendCarriedRowLock) first: the rows of the placed items, the no-room mails (LOADED, mail_items by
    //    value).  The caller then deletes its source rows IN THE SAME transaction and commits, waited for
    void AppendAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan, CharacterDatabaseTransaction trans);
    // 3. Only after that commit returned true: LOADED: every object to its planned place, the mails into memory, one chat line if something was mailed;
    //    ROWS: the log line.  Commit false: the caller just drops the plan (its objects are deleted; nothing in memory changed)
    void FinishAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan);
    // The switch's row lock (CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK) for a caller's transaction
    void AppendCarriedRowLock(CharacterDatabaseTransaction trans) const;
    // W2.7a: a class inventory that is NOT loaded: after a flush, the strict read of its (cls.world, GetClassInventoryKey) rows.  False, nothing read,
    // *refusal: entering or leaving the world or teleported (fix batch SW2, C-3's gate), loaded, a switch waiting or running, no key, a bad row, an item
    // of it in memory.  The player's own thread, in the world
    bool ReadUnloadedClassInventoryRows(MWClassId cls, std::vector<MWClassInventoryRow>& rows, std::string* refusal);
    // Into the caller's transaction (row lock first): those rows deleted by item guid; the caller moves or deletes each item in the same transaction and
    // commits, waited for.  Nothing in memory.  Out of the world (the same gate), loaded or no key: nothing appended
    void AppendDeleteUnloadedClassInventoryRows(MWClassId cls, std::vector<ObjectGuid::LowType> const& itemGuids, CharacterDatabaseTransaction trans);
    // Stage 10 chunk 10.1 (MWDevNotes research 15 section 5.4, D369): whether class slot classSlot (0 Primary, 1 Secondary, 2 Bonus) has a carried class
    // inventory: it holds a class and that class's world handler does not say UsesClassInventory false.  The one test of the loaders and the invariant
    // (C3, C5), so a slot holding such a class is treated as an empty slot is.  True for every class of Azeroth and Norrath
    [[nodiscard]] bool HasClassSlotInventory(uint8 classSlot) const;
    // A bag held at a held bag address (not in the stock slots), and which inventory and place
    bool IsHeldCarriedBag(Item const* item, uint8* inventory = nullptr, uint8* bagPlace = nullptr) const;
    // Every item of the inventories in inventoryMask (bit i: inventory i), wherever they are (the stock slots for the selected one, else its holder
    // and held bags): the backpack places first, then each bag place's bag before its contents.  The visitor is visit(Item*, uint8 inventory); when it
    // returns bool, false stops the walk (and the call returns false)
    template<class F> bool ForEachCarriedItem(uint8 inventoryMask, F&& visit) const;
    // Chunk 9.2a (research 13 section 6.2, D302): the inventories that are loaded and NOT selected (bit i: inventory i).  The stock carried slots are the
    // selected inventory; ForEachCarriedItem over this mask walks the others in the overflow order (Shared, the Primary's, the Secondary's, the Bonus's),
    // so a primitive that walks the stock slots and then this mask sees all four, the selected one first.  0 for a character with no class inventory
    [[nodiscard]] uint8 GetHeldCarriedInventoryMask() const;
    // Chunk 9.2b (research 13 section 5.1, D305): the world rule, in this one function.  A class inventory (1 to 3) holds only items of its class's
    // world (ItemTemplate::World; a bag is an item like any other), and nothing while it is not loaded.  The Shared inventory (0) holds what the item's
    // world allows at the place (Lane Core C4 step A: MWClassMgr::CanInventoryHoldWorldItem for MW_CARRIED_INVENTORY_SHARED and placeWorld; a null
    // proto or a world with no handler: allowed, as before C4).  The two-argument form takes placeWorld from the character's map now
    // (MapWorlds::GetWorldOfMap(GetMapId()), looked up for Shared only), and asks the item's world only in play (in the world and the session not
    // loading: never at the login load, a profile-swap or class-switch reload or creation, D306; there Shared holds anything, as before C4); the
    // three-argument form always asks it (the border walk passes the destination's world).  Asked by CanStoreItem (a named place
    // by the inventory it belongs to, "anywhere" for the selected inventory and each overflow), CanEquipItem (a bag going into a stock bag place),
    // SwapItem (a bag with items entering a stock bag place) and MoveItemToCarriedInventory; never at a load (D306), and not for the stock places while
    // they are borrowed (AreCarriedSlotsBorrowed: _MaySelectedInventoryHold asks the item's world with MW_CARRIED_INVENTORY_COUNT instead)
    [[nodiscard]] bool CanInventoryHoldItem(uint8 inventory, ItemTemplate const* proto) const;
    // MW-DEV W7 (PLAN-W7 Rev 1): a player's use (CMSG_USE_ITEM) or open (CMSG_OPEN_ITEM, isOpen) of item is allowed only on a map of the item's use
    // group (MWWorlds::GetItemUseGroup).  False when refused, the refusal sent: the equip error that frees the client's lock, a cast result without
    // text for an item with an on-use spell (no global cooldown left), the loot release for an open, and one chat line.  Asked by the two handlers
    // only, before the bind on use and the item scripts (OnItemUse); GM, script and CastItemUseSpell paths are not asked
    bool CheckItemWorldUse(Item* item, uint8 castCount, bool isOpen);
    [[nodiscard]] bool CanInventoryHoldItem(uint8 inventory, ItemTemplate const* proto, uint8 placeWorld) const;
    // Chunk 9.2b (research 13 section 4.5, D311): a game module has its own set of items in the stock carried slots (mod-rowow's Ragnarok set).  While
    // true the four inventories are frozen: nothing overflows into an inventory that is not selected, nothing moves between inventories, the world rule
    // is not asked for the stock places, and the selection cannot change (chunk 9.3); the stock carried slots then behave exactly as before stage 9.
    // Two tests, either of which freezes: a form is on (ScriptMgr::OnPlayerCanUseClassAbilities false) whose handler borrows the slots (chunk W2a, W2.1,
    // D582: MWGameFormHandler::BorrowsCarriedSlots; no form world known, a module's own "cannot use abilities" state, borrows as before), a registered
    // module says its set is in (RegisterCarriedSlotsUser).  An item's world is never asked: chunk W1 (research 19, D581, T127) removed the stand-in that froze on any Midgard item
    // in the stock carried slots, since the main bags hold every world's items.  which (optional): the test that fired, for the GM tools
    [[nodiscard]] bool AreCarriedSlotsBorrowed(char const** which = nullptr) const;
    // Lane Core classset31 step D (D10): AreCarriedSlotsBorrowed without its form test (1) when the form on is the one of the map stood on
    // (IsInPlaceFormHere): only a registered module's own set (2).  Any other state: AreCarriedSlotsBorrowed itself.  The in-place request's test
    [[nodiscard]] bool AreCarriedSlotsBorrowedApartFromForm(char const** which = nullptr) const;
    // The registry of section 4.5: a module that puts its own set into the stock carried slots registers, at startup before any session exists (as
    // RegisterWorldEquipment), a function that answers true while its set is in them.  Read only after startup (any map thread)
    typedef bool (*CarriedSlotsUserTest)(Player* player);
    static void RegisterCarriedSlotsUser(CarriedSlotsUserTest isBorrowing);
    // Chunk 9.2b (research 13 section 6.3, D256): an inventory as the chat lines name it: "Shared", or the class as the character page names it ("Norrath
    // Bard"); with possessive true, "Norrath Bard's" (the Shared inventory stays "Shared")
    [[nodiscard]] std::string GetCarriedInventoryDisplayName(uint8 inventory, bool possessive = false) const;
    // The chat line of a refusal by the world rule (section 5.2): "Only <world> items can go in your <world> <class>'s bags."  Lane Core C4 step A: for
    // the Shared inventory (or MW_CARRIED_INVENTORY_COUNT, the borrowed stock slots), refused by the item's world (CanInventoryHoldWorldItem), the line
    // is "That item stays in <the item's world>." ("That item stays in Midgard." for an RO item); it needs proto, and says nothing without it
    void SendCarriedWorldRuleRefusal(uint8 inventory, ItemTemplate const* proto = nullptr);
    // Chunk 9.2b (research 13 section 6.1): the inventories CanStoreItem overflows into for an item of that template, bit i inventory i, in the overflow
    // order (Shared, the Primary's, the Secondary's, the Bonus's): loaded, not selected, allowed by the world rule; none while the stock slots are borrowed.
    // A template not known yet (nullptr: a random item) overflows into the Shared inventory only.  The store, the trade's test and
    // GetFreeInventorySpace(proto) all take their order from here
    [[nodiscard]] uint8 GetCarriedOverflowMask(ItemTemplate const* proto) const { return _GetCarriedOverflowMask(proto); }
    // Chunk 9.2a (TODO T139 b): a home place of a class inventory (bag 0 and slot 19 to 38, or a bag's guid and a place in it) holding a row the loader
    // left; nothing may be stored there until the row is gone (MWCarriedInventory::reserved)
    [[nodiscard]] bool IsCarriedPlaceReserved(uint8 inventory, ObjectGuid::LowType bagGuid, uint8 slot) const;
    void ListCarriedReservedPlaces(std::vector<std::string>& lines) const;     // .mwinv info and check: one "RESERVED:" line per reserved place
    // The move of an item to another inventory by hand (research 13 section 6.5, D317; chunk 9.1 built it as the path of the GM tool .mwinv put, chunk
    // 9.2b made it the real move: .mwinv move, and later CMSG_MW_INVENTORY_MOVE): the item, at a carried place of a loaded inventory (the stock backpack or
    // a bag in a stock bag place of the selected inventory, a holder or a held bag of another), into inventory toInventory by that inventory's own search
    // (its stacks, its special bags, its backpack places, its bags: _CanStoreItemInInventory), the whole stack or nothing; or with intoBagPlace 0 to 3
    // (the GM tool only) into the first free place of that bag place's bag.  An empty bag goes to the first free bag place of an inventory that is not
    // selected, else by the search.  Refused with nothing changed: not in a carried place, a bag with items in it, in a trade or being looted or cast
    // from, the target the inventory it is in or not loaded or not allowed by the world rule (with its chat line to the player), no room, a class switch
    // under way, the stock slots borrowed (AreCarriedSlotsBorrowed).  The move is the stock RemoveItem and StoreItem (no overflow line of section 6.3, no
    // quest count: the count did not change): the item is queued and the next save writes its new row and deletes its old one in ONE transaction, by
    // item guid; until that save nothing in the database has changed
    InventoryResult MoveItemToCarriedInventory(Item* item, uint8 toInventory, uint8 intoBagPlace, std::string* refusal);
    // T172 (the bulk move; MWDevNotes research 16 section 1): every item of the Shared inventory (its backpack and its bags' contents, wherever it is) whose
    // world is the world of class inventory toInventory (1 to 3), by MoveItemToCarriedInventory one at a time in the walk's order, the target's own search
    // each time.  Left where they are: bags (in a bag place or loose), refundable items and bind-on-pickup items still tradeable (a move out of the selected
    // inventory would end that state), and each item the move refuses (counted: no room, or in use).  Refused as a whole with nothing changed: not one of
    // the three, not loaded, its world is no longer expectedWorld (the client's popup was for another class), a class switch, a trade or the freeze (the
    // frozen bit of SMSG_MW_INVENTORY), the last bulk move less than a second ago, not in the world.  The player is told by one chat line either way.  As a
    // single move, nothing is written now: the next save writes every moved item in its one transaction.  moved and the stayed lists get the item guids
    struct MWCarriedMoveAllCounts
    {
        std::vector<ObjectGuid::LowType> moved;
        std::vector<ObjectGuid::LowType> noRoom;
        std::vector<ObjectGuid::LowType> inUse;
        std::vector<ObjectGuid::LowType> refundable;
        std::vector<ObjectGuid::LowType> looseBags;
    };
    bool MoveWorldItemsToCarriedInventory(uint8 toInventory, uint8 expectedWorld, MWCarriedMoveAllCounts& counts, std::string* refusal);
    // Chunk 9.7 (research 13 section 7.4), for a caller that takes the character's items into mails in its own transaction (mod-everquest's Adventurer
    // restore).  TakeCarriedItem: an item of a loaded carried inventory (any of the four: a stock backpack or bag place or a place in a stock bag of the
    // selected one; a holder place, a held bag or a place in a held bag of another) out of it, as MoveItemFromInventory takes an item out of a stock
    // place: the quest count, its durations and obtain spells, the refund and trade-back state, out of the save queue, off the world and the client (a
    // bag in a stock bag place has its equip effects taken off by RemoveItem; a held bag, which has none, is unheld, and SMSG_MW_INVENTORY follows at the
    // next update); its rows deleted in trans by item guid (Item::DeleteFromInventoryDB).  The caller owns the item.  Null with nothing changed: not at
    // a carried place, a bag with items in it, a class switch under way.  The player's thread
    Item* TakeCarriedItem(Item* item, CharacterDatabaseTransaction trans);
    // Chunk 9.7: items of ONE loaded carried inventory each into an EMPTY place of that same inventory: its backpack's places first, then each bag place's
    // bag in order, never inside a bag one of the items is in nor a bag mayEnterBag refuses (null: any).  Each place is judged by CanStoreItem as a named
    // place (the inventory's world rule, the bag's family, a reserved place never, the unique count), and two items never get one place; never a merge
    // into a stack (each item keeps its guid).  All or nothing: every place is found before anything moves.  The move is the stock RemoveItem and
    // StoreItem (no overflow line; no quest count: the count does not change), so the item is queued and the next save writes its new row.  False
    // with nothing changed (the reason in refusal): an item not in that inventory, a bag, being looted, traded or cast from, a class switch under way,
    // the stock slots borrowed, no place for one of them.  where: the places, for a log line.  The player's thread
    bool MoveCarriedItemsWithinInventory(std::vector<Item*> const& items, std::function<bool(Item const* bag)> const& mayEnterBag, std::string* refusal,
        std::string* where = nullptr);
    // .mwinv info and .mwinv check (the invariants C1 to C6 of research 13 section 3.8: memory, and the rows of items that are saved)
    void BuildCarriedInventoryInfo(std::vector<std::string>& lines) const;
    void CheckCarriedInventoryInvariant(std::vector<std::string>& breaches) const;
    // A GM stand-in for a server crash (.mwinv nosave): from now on this object is never saved, so a server stop leaves the database as the last save left it
    void SetSaveSuppressedForTest() { m_mwSaveSuppressedForTest = true; }

    // A world's sets: the one in use (its equipment container), the one staged (shown, not worn) and the rest put away.  A set is created on
    // first use; the module picks its keys.  All of it is ready once the character is loaded
    [[nodiscard]] bool IsWorldEquipmentLoaded() const { return m_worldEquipmentLoaded; }   // every call below fails cleanly before this
    bool GetWorldEquipmentSet(uint8 world, uint32& key) const;          // the set in use; false if none
    bool GetStagedWorldEquipmentSet(uint8 world, uint32& key) const;
    std::vector<uint32> GetWorldEquipmentSetKeys(uint8 world) const;    // the sets put away
    InventoryResult ActivateWorldEquipmentSet(uint8 world, uint32 key); // puts the set in use (the one in use is put away)
    void DeactivateWorldEquipmentSet(uint8 world);                      // puts the set in use away
    InventoryResult StageWorldEquipmentSet(uint8 world, uint32 key);    // not the set in use
    void UnstageWorldEquipmentSet(uint8 world);
    void DestroyWorldEquipmentSet(uint8 world, uint32 key);             // destroys its items (a character slot deleted)
    // Any set, by key.  Wear: a carried item into an empty slot.  Swap: a carried item with what's worn (worn goes to its place).  TakeOff: to
    // the carried bags (bag NULL_BAG anywhere, bagSlot NULL_SLOT anywhere in bag).  Remove: out of the world in trans, for the caller to put
    // somewhere (a mail).  Put: an item in no slot into an empty slot
    Item* GetWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot) const;
    InventoryResult WearWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot, Item* item);
    InventoryResult SwapWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot, Item* item);
    InventoryResult TakeOffWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot, uint8 bag = NULL_BAG, uint8 bagSlot = NULL_SLOT);
    InventoryResult MoveWorldEquipmentSetItem(uint8 world, uint32 fromKey, uint8 fromSlot, uint32 toKey, uint8 toSlot);
    Item* RemoveWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot, CharacterDatabaseTransaction trans);
    InventoryResult PutWorldEquipmentSetItem(uint8 world, uint32 key, uint8 slot, Item* item);
    // The same for the set in use
    Item* GetWorldEquipmentItem(uint8 world, uint8 slot) const;
    Item* GetWorldEquipmentItemByGuid(uint8 world, ObjectGuid guid) const;
    InventoryResult WearWorldEquipmentItem(uint8 world, uint8 slot, Item* item);
    InventoryResult SwapWorldEquipmentItem(uint8 world, uint8 slot, Item* item);
    InventoryResult TakeOffWorldEquipmentItem(uint8 world, uint8 slot, uint8 bag = NULL_BAG, uint8 bagSlot = NULL_SLOT);
    InventoryResult MoveWorldEquipmentItem(uint8 world, uint8 fromSlot, uint8 toSlot);
    Item* RemoveWorldEquipmentItem(uint8 world, uint8 slot, CharacterDatabaseTransaction trans);
    InventoryResult PutWorldEquipmentItem(uint8 world, uint8 slot, Item* item);
    // The client's drags on a world container (WorldSession::HandleSwapItem, HandleAutoStoreBagItemOpcode)
    void HandleClientWorldEquipmentSwap(uint8 srcBag, uint8 srcSlot, uint8 dstBag, uint8 dstSlot);
    void HandleClientWorldEquipmentAutoStore(uint8 srcBag, uint8 srcSlot, uint8 dstBag);
    [[nodiscard]] std::vector<Bag*> _GetWorldContainers() const;

    // MergedWorlds equipment per class (stage 8 chunk 8.1; PlayerClassEquipment.cpp; MWDevNotes research 12 sections 3 to 5; E:\MW\SHARED.md
    // sections 10 and 11).  Each class has its own set: one item per group.  For each group the ACTIVE item (the chosen class's) is in the stock
    // slot; every other item of an active class is in that class's container (block 2, bag byte 87 + class slot); a class that is not active has
    // only rows (character_world_item kind 1).  The choice is per group and per pair (mw_character_combo_equip_choice).  Every function here runs
    // on the player's map thread (or the world thread for a command while the maps do not update); the world handlers' answers are lookups over
    // data fixed at startup.
    // The groups an item fits (bit g): its inventory type's stock slots; 0 for anything that is not class equipment (bags, a light, ammunition of a
    // world that does not opt in).  MW-DEV R8a-5 (W6): INVTYPE_AMMO gives group 21 only when IsClassAmmunition.  MW-DEV T1174-C: an instrument
    // (IsClassInstrument) gives its hand groups and group 22
    [[nodiscard]] static uint32 GetEquipGroupMaskOfItem(ItemTemplate const* proto);
    // MW-DEV T1174-C (Lane Core M1): the groups an UNNAMED placement may put the item in (a right-click, a drop on a stock slot, a load's or a start
    // item's fallback, .mwequip wear): its stock groups when it has any, else its groups.  So an instrument is placed by its hand groups only and
    // reaches group 22 only when that place is named (a drop on it); every other item's answer is GetEquipGroupMaskOfItem's
    [[nodiscard]] static uint32 GetAutoPlaceGroupMaskOfItem(ItemTemplate const* proto);
    // MW-DEV T1174-C (SPEC-T1174 2.1 option A, Lane Core M2, the one predicate): the item has an instrument TotemCategory (215 to 219), is held in a
    // hand or ranged (groups 15 to 17), and its world's class world handler opts in (MWClassWorldHandler::HasInstrumentGroup; EverQuest's).  It
    // fits group 22 as well as its own hand groups.  The converter writes those categories only on its instrument set (focus > 0, not a weapon,
    // Horn of Shadows included); the client's drop target uses the same test
    [[nodiscard]] static bool IsClassInstrument(ItemTemplate const* proto);
    // MW-DEV R8a-5 (W6, T824): the item is ammunition (INVTYPE_AMMO) of a world whose class world handler opts in (MWClassWorldHandler::
    // HasAmmunitionGroup): it is group 21's (a class container place, in effect while its class is the chosen one) and never PLAYER_AMMO_ID's
    // (CanUseAmmo refuses it; CMSG_SET_AMMO places it by the class rules).  False for every other item, so a WoW hunter's ammunition is as on trunk
    [[nodiscard]] static bool IsClassAmmunition(ItemTemplate const* proto);
    // Whether the class set is loaded and the item is judged by its class (its world has a class world handler: Azeroth and Norrath today; an
    // item of any other world, Ragnarok's or City of Heroes', is judged as before stage 8)
    [[nodiscard]] bool IsItemJudgedByClass(ItemTemplate const* proto) const;
    // The judge (research 12 section 4.1): the class in classSlot is filled and of the item's world, has the group (when one is given, else any
    // group the item fits), its world's handler allows it (MWClassWorldHandler::ClassMayWearItem), and unless atLoad the item's required level
    // is at most that class's effective level.  EQUIP_ERR_OK or the refusal; reason (optional) says why in words
    // R8a-2 (W2, T809): handlerCode (optional) is set true only when the refusal's code is the world handler's own (GetEquipRefusalResult answered a code
    // other than the stock one; never with no module), and handlerText (optional) then holds ClassMayWearItem's raw text, for the senders to print
    // intoRow (T1330): the item only goes into the class's row, where another class's item is the active one: its level outside Norrath isn't asked
    [[nodiscard]] InventoryResult CanClassWearItem(uint8 classSlot, ItemTemplate const* proto, bool atLoad, uint8 group = 0xFF, std::string* reason = nullptr,
        bool* handlerCode = nullptr, std::string* handlerText = nullptr, bool intoRow = false) const;
    // MergedWorlds T1330 (PlayerOutsideLevel.cpp): the level an item asks for on this character's map, and whether a wearer of that level is below an
    // item's level outside Norrath
    [[nodiscard]] uint32 GetItemRequiredLevelHere(ItemTemplate const* proto) const;
    [[nodiscard]] bool IsBelowOutsideLevel(ItemTemplate const* proto, uint8 level) const;
    // R8a-2 (W2): the code to send for a refusal of world's (MWClassWorldHandler::GetEquipRefusalResult), clamped: no handler, EQUIP_ERR_OK or
    // EQUIP_ERR_CANT_EQUIP_LEVEL_I give stockResult, and so does EQUIP_ERR_CANT_DO_RIGHT_NOW on either side (a stockResult of CANT_DO_RIGHT_NOW is never
    // remapped, and the handler can never produce it: SpellEffects' item conversion treats it as success).  changed (optional) is set to whether the
    // answer differs from stockResult
    [[nodiscard]] InventoryResult GetEquipRefusalResult(uint8 world, uint16 classId, MWEquipRefusalSource source, std::string const& reason, InventoryResult stockResult,
        bool* changed = nullptr) const;
    // R8a-2 review: drop the kept class refusal text (m_mwClassRefusalText), for a caller that asks CanEquipItem and does not send its answer (SpellEffects)
    void ClearClassRefusalText() const { _ClearClassRefusalText(); }
    // R8a-2: true when the last GetEquipRefusalResult remapped a hook refusal (stock CANT_DO_RIGHT_NOW) to another code; cleared with the kept text.  Read before ClearClassRefusalText
    [[nodiscard]] bool WasEquipHookRefusalRemapped() const { return m_mwEquipHookRemapped; }
    // The groups the class in a slot has (its world handler's GetEquipmentGroupMask); 0 for an empty slot
    [[nodiscard]] uint32 GetClassEquipmentGroupMask(uint8 classSlot) const;
    // MW-DEV R8a-5 review: a class's groups as its world handler gives them (no handler: the stock groups), every read of a handler's group mask
    // goes through here.  Cut to MW_EQUIP_GROUP_COUNT, and group 21 (Ammunition) only for a handler whose HasAmmunitionGroup is true: a world that
    // does not opt in never has group 21, even when its mask is built from MW_EQUIP_GROUP_NO_STOCK_MASK (mod-everquest's).  MW-DEV T1174-C: likewise
    // group 22 (Instrument) only for a handler whose HasInstrumentGroup is true
    [[nodiscard]] static uint32 GetHandlerEquipmentGroupMask(MWClassWorldHandler const* handler, uint16 classId);
    // MW-DEV R8a-6 (W7, A1): the stock groups (bit g, 0-18) the item covers while worn in a stock slot: its world handler's GetCoveredGroupMask, masked to
    // MW_EQUIP_GROUP_STOCK_MASK and without the item's own groups (GetEquipGroupMaskOfItem).  0 with no covering handler (MWClassMgr::HasCoveredGroups)
    [[nodiscard]] static uint32 GetCoveredGroupMaskOfItem(ItemTemplate const* proto);
    // R8a-6 (W7): the groups the worn stock items cover now (the ACTIVE items only, whichever class owns them; Q3), leaving out the item in stock slot
    // exceptSlot (NULL_SLOT: none).  0 with no covering handler.  Sent as SMSG_MW_EQUIPMENT's covered-groups mask.  _GetActiveCoverers' mask
    [[nodiscard]] uint32 _GetActiveCoveredGroups(uint8 exceptSlot = NULL_SLOT) const;
    // MW-DEV T883: the same mask from the same loop, and for each covered group g coverers[g] = the stock slot of the item covering it (when two
    // worn items cover one group, the LOWEST slot: the slots are walked in ascending order and the first one wins); NULL_SLOT for every group not in
    // the mask, so a set bit always has a slot.  exceptSlot as above.  Sent as SMSG_MW_EQUIPMENT version 2's coverer slots
    uint32 _GetActiveCoverers(MWCovererSlots& coverers, uint8 exceptSlot = NULL_SLOT) const;
    // A group's choice (MW_EQUIP_CHOICE_NONE, or class slot + 1) and whether it was read from or written to the table (else derived)
    [[nodiscard]] uint8 GetEquipmentChoice(uint8 group) const;
    [[nodiscard]] bool IsEquipmentChoiceStored(uint8 group) const;
    [[nodiscard]] Item* GetClassContainerItem(uint8 classSlot, uint8 group) const;
    // 29-E2c (research 29 spec D1226): the item the class in classSlot SHOWS at a group, worn or not: the stock slot's item when that class is the
    // group's choice, else its class container's item, else null.  classSlot 0xFF (or no class set loaded): what the character wears now (the
    // stock slot; for groups 19 and 20 the container item in effect).  Null for the head under PLAYER_FLAGS_HIDE_HELM and for the back under
    // PLAYER_FLAGS_HIDE_CLOAK, and for an empty slot.  Memory only; any thread that may read the player's items (its map thread, or the world
    // thread while no map updates).  The Ability Link apparition's items (core and mod-everquest).  A group whose choice is MW_EQUIP_CHOICE_NONE
    // (a worn item no seated class owns, e.g. a Ragnarok item, _DeriveMissingEquipChoices) shows the class's container item or nothing for a class
    // slot, never that worn item
    [[nodiscard]] Item* GetClassLookItem(uint8 classSlot, uint8 group) const;
    // MergedWorlds T1310 C: the item a seated class has in this place, worn now or kept for it; a hidden helm or cloak too
    [[nodiscard]] Item* GetClassSetItem(uint8 classSlot, uint8 group) const;
    // Stage 8 chunk 8.5b (research 12 sections 6.3 and 6.4; E:\MW\SHARED.md section 10): the item of group 19 (Face), 20 (Arms), 21 (Ammunition, R8a-5)
    // or 22 (Instrument, T1174-C) whose stats and equip
    // spells are applied right now, from its class's container (the chosen class's unbroken item there), or null; null for any other group.  The one
    // record of what is applied: a module's loop over the worn items (focus effects, the orphaned aura sweep, armor tests) adds these two.  The
    // player's own thread
    [[nodiscard]] Item* GetClassContainerItemInEffect(uint8 group) const;
    // MW-DEV R8a-5 (W6, A3): takes up to count from the stack in effect at a group with no stock slot (21 Ammunition: a shot) and returns how many
    // were taken (0 with none in effect, or count 0).  A stack brought to 0 is destroyed (DestroyItem: its effects come off and OnPlayerUnequip
    // fires, its rows go at the next save) and what is in effect is brought up to date; a smaller stack is saved at the next save.  No refill.
    // DestroyItem skips its quest recount for an item in a class container (no quest count ever saw it).  The player's own thread
    uint32 ConsumeClassContainerItemInEffect(uint8 group, uint32 count);
    // GetItemByGuid, and failing that an item in effect in a class container.  Only for the spell and aura code (a cast item: an equip spell's aura
    // names its item).  GetItemByGuid itself never finds an item in a class container, so no handler that finds an item by guid (sell, mail, auction,
    // socket, refund, repair, the equipment manager) can take one away with its stats applied
    [[nodiscard]] Item* GetItemInEffectByGuid(ObjectGuid guid) const;
    // An item in any active class's container (any group, in effect or not) by guid, or null.  For the vendor's single repair only
    // (CMSG_REPAIR_ITEM names an item by guid; repair all already reaches the containers): nothing that could take the item away asks it
    [[nodiscard]] Item* GetClassEquipmentItemByGuid(ObjectGuid guid) const;
    // Stage 8 chunk 8.5u: the item at a class container address (bag 87-89, slot = group) when it IS the item in effect for its group, else null.
    // The one container address the use handler (CMSG_USE_ITEM) admits: an inactive item, an empty place, any other group and any other world
    // container stay refused
    [[nodiscard]] Item* GetClassContainerItemInEffectAt(uint8 bag, uint8 slot) const;
    // GM .mwequip info and distribute (cs_debug.cpp)
    void BuildClassEquipmentInfo(std::vector<std::string>& lines) const;
    bool DistributeEquipInboxNow(std::string& outcome);
    // Stage 8 chunk 8.3 (research 12 sections 4.3, 4.4, 4.6, 4.7, 5.2 and 7.2; E:\MW\SHARED.md section 11): the player's hand.  Every call below runs
    // on the player's own thread (its map's while the map updates its sessions, or the world thread's while no map updates) and touches this
    // character's items only.  Class slots are 0 to 2 here; a choice is 0 (no class) or class slot + 1, as stored, on the wire and in .mwequip.
    // A group's choice changed by the stock rules (section 4.4): the stock slot's item to its own class's container at the group, the chosen class's
    // container item at the group into the stock slot; choice 0 takes the active item off and chooses no class.  Nothing is written until the next
    // save, where both items' rows and the choice rows go in its one transaction.  EQUIP_ERR_OK, or the refusal with nothing changed
    InventoryResult SetEquipmentChoice(uint8 group, uint8 choice, std::string* reason = nullptr);
    // Block 2's handler (section 5.2).  Wear: an item from the carried bags (or a stock slot) into class slot classSlot's container at group (a swap
    // when the place holds an item: it goes where the worn one came from); answered as a stock equip when the class is the chosen one there.
    // MW-DEV T883 (Lane RO): stockErrorSent, when given, is set false at entry and true only where the stock path has already sent the client its
    // own error, i.e. the stock swap (SwapItem) refused it: the reason "the stock swap refused it (its own error was sent)", result
    // EQUIP_ERR_CANT_DO_RIGHT_NOW.  Every other refusal (CanEquipItem's included: it sends nothing) leaves it false, so the caller still sends one
    InventoryResult WearClassEquipmentItem(uint8 classSlot, uint8 group, Item* item, std::string* reason = nullptr, bool* stockErrorSent = nullptr);
    // Take off: a container item to the carried bags (one place, a bag, or anywhere: bag NULL_BAG).  stockErrorSent: as Wear's (the swap with a
    // bag item forwards to Wear); false at entry
    InventoryResult TakeOffClassEquipmentItem(uint8 classSlot, uint8 group, uint8 bag = NULL_BAG, uint8 bagSlot = NULL_SLOT, std::string* reason = nullptr,
        bool* stockErrorSent = nullptr);
    // Move: a container item to another class's container or another group (a swap when the place holds an item)
    InventoryResult MoveClassEquipmentItem(uint8 fromClassSlot, uint8 fromGroup, uint8 toClassSlot, uint8 toGroup, std::string* reason = nullptr);
    // CMSG_SWAP_ITEM and CMSG_AUTOSTORE_BAG_ITEM with a class container (block 2) on either side (PlayerWorldEquipment.cpp hands them here)
    void HandleClientClassEquipmentSwap(uint8 srcBag, uint8 srcSlot, uint8 dstBag, uint8 dstSlot);
    void HandleClientClassEquipmentAutoStore(uint8 srcBag, uint8 srcSlot, uint8 dstBag);
    // Section 4.3: where an item from the carried bags goes when no class is named (a right-click: namedSlot NULL_SLOT; a drop on stock slot
    // namedSlot).  True when it is done (put into a class's container with the chat line, or refused with the error and the chat line); false
    // when the stock equip is to run into stock slot group, with the choice newChoice (MW_EQUIP_CHOICE_KEEP: unchanged) held by
    // BeginUnnamedEquipChoice / EndUnnamedEquipChoice around it
    bool PlaceUnnamedEquipItem(Item* item, uint8 namedSlot, uint8& group, uint8& newChoice);
    uint8 BeginUnnamedEquipChoice(uint8 group, uint8 newChoice);
    void EndUnnamedEquipChoice(uint8 group, uint8 oldChoice, uint8 newChoice, Item* item);
    // Point 2 of chunk 8.3: every breach of the model's invariant in memory (one line each; none when it holds)
    void CheckClassEquipmentInvariant(std::vector<std::string>& breaches) const;
    // SMSG_MW_EQUIPMENT (0x545): the class slots' containers and group masks, the choices, the covered-groups mask and (version 2) each covered
    // group's coverer slot.  Layout at the definition (PlayerClassEquipment.cpp)
    void SendClassEquipment();
    // MW-DEV 67a (PLAN-67a68a Rev 1 section 2.3): the equipment sets.  Save takes the current choices of the groups any seated class has; Wear sets
    // each named group whose class slot has the group, through SetEquipmentChoice, a refused group not stopping the others (D934), with one
    // SMSG_MW_EQUIPMENT at the end (the send hold) and one chat line naming what was not changed; Rename and Delete change memory.  Each answers with
    // SMSG_MW_EQUIP_SETS; nothing is written until the next save.  false with the reason (nothing changed) when refused.  The player's own thread
    bool SaveEquipSet(uint8 index, std::string const& name, std::string const& icon, std::string* reason = nullptr);
    bool RenameEquipSet(uint8 index, std::string const& name, std::string const& icon, std::string* reason = nullptr);
    bool DeleteEquipSet(uint8 index, std::string* reason = nullptr);
    bool WearEquipSet(uint8 index, std::string* reason = nullptr, uint32* changed = nullptr, uint32* refused = nullptr);
    void SendEquipSets();
    [[nodiscard]] MWEquipSet const* GetEquipSet(uint8 index) const { return index < MW_EQUIP_SETS_MAX && m_mwEquipSets[index].used ? &m_mwEquipSets[index] : nullptr; }
    // MW-DEV 68a (PlayerClassBook.cpp): the class book and the saved and prepared pairs.  BuildClassBook: the book's data (the module hook
    // OnPlayerBuildClassBook fills the stages and the waiting identities; memory only).  SendClassBook: SMSG_MW_CLASS_BOOK.  SendClassSwitchResult:
    // SMSG_MW_CLASS_SWITCH_RESULT.  Save/Rename/DeleteClassPair: a saved pair in memory (written by the next save).  PrepareClassPair: a pair for
    // another place, judged by that place's world, written at once.  false with the reason when refused (nothing changed).  The player's own thread,
    // or the world thread while the maps are idle (0x54B and 0x55B are PROCESS_THREADUNSAFE)
    void BuildClassBook(MWClassBook& book) const;
    void SendClassBook();
    void SendClassSwitchResult(uint8 result, std::string const& text);
    // MW-DEV 68a (Lane Core S1, Δ7): a player's own switch that is called off after it was accepted (the cast lost, a refusal at the commit) is answered
    // with result 1 and the last line the switch told; GM and system switches never are.  NoteClassSwitchLine: every switch line (the anonymous
    // SendSwitchMessage); OnClassSwitchEnded: every NotifyClassSwitchEnded
    void NoteClassSwitchLine(std::string const& text) { m_mwSwitchLastLine = text; }
    void OnClassSwitchEnded(bool calledOff);
    bool SaveClassPair(uint8 index, std::string const& name, MWClassId primary, MWClassId secondary, std::string* reason = nullptr);
    bool RenameClassPair(uint8 index, std::string const& name, std::string* reason = nullptr);
    bool DeleteClassPair(uint8 index, std::string* reason = nullptr);
    bool PrepareClassPair(MWClassId primary, MWClassId secondary, uint8 world, uint8 plane, std::string* reason = nullptr, char const** code = nullptr);
    [[nodiscard]] std::vector<MWWorldSetRow> const& GetClassWorldSets() const { return m_mwClassSet.worldSets; }   // the remembered sets (.mwclass book)
    [[nodiscard]] std::vector<MWClassRecordRow> const& GetClassRecords() const { return m_mwClassSet.records; }   // the held class records (.mwclass book)
    [[nodiscard]] MWSavedPair const* GetSavedPair(uint8 index) const { return index < MW_SAVED_PAIRS_MAX && m_mwSavedPairs[index].used ? &m_mwSavedPairs[index] : nullptr; }
    // The send hold (Lane Core Q-67-3: a counter, RAII): while held, SendClassEquipment only marks a send owed; the last release sends it once
    void HoldClassEquipmentSend() { ++m_mwEquipSendHold; }
    void ReleaseClassEquipmentSend();
    [[nodiscard]] uint32 GetClassEquipmentSendHold() const { return m_mwEquipSendHold; }
    // EQWOW light source slot: whether an item may go in it, which only the module knows
    typedef bool (*LightSourceItemCheck)(uint32 itemEntry);
    static void SetLightSourceItemCheck(LightSourceItemCheck check) { s_lightSourceItemCheck = check; }
    // Walks the keyring, the currency tokens and the light source slot: for (i = KEYRING_SLOT_START; i < PLAYER_SLOT_END; i = NextSpecialStorageSlot(i))
    // MergedWorlds: the world bank vaults follow the light source slot, so the walk ends there
    static uint8 NextSpecialStorageSlot(uint8 slot) { return slot + 1 == CURRENCYTOKEN_SLOT_END ? uint8(LIGHT_SOURCE_SLOT) : slot == LIGHT_SOURCE_SLOT ? uint8(PLAYER_SLOT_END) : uint8(slot + 1); }
    // Update field that holds the item guid of inventory slot `slot` (two fields per slot)
    static uint16 GetInventorySlotUpdateField(uint8 slot);
    bool IsValidPos(uint16 pos, bool explicit_pos) { return IsValidPos(pos >> 8, pos & 255, explicit_pos); }
    bool IsValidPos(uint8 bag, uint8 slot, bool explicit_pos);
    [[nodiscard]] uint8 GetBankBagSlotCount() const { return GetByteValue(PLAYER_BYTES_2, 2); }
    void SetBankBagSlotCount(uint8 count) { SetByteValue(PLAYER_BYTES_2, 2, count); }
    // MergedWorlds world bank: each tab counts its own purchased bag slots
    [[nodiscard]] uint8 GetAccountBankBagSlotCount(uint8 world = WORLD_BANK_ACCOUNT) const { return GetByteValue(PLAYER_FIELD_ACCOUNT_BANK_BYTES, world); }
    void SetAccountBankBagSlotCount(uint8 count, uint8 world = WORLD_BANK_ACCOUNT);
    // The bank tab the client is showing (0 the Character tab or no bank, 1 the Account tab, 1 + n world n's tab), as AutoBankItem's byte
    [[nodiscard]] uint8 GetBankTabShowing() const { return m_bankTabShowing; }
    void SetBankTabShowing(uint8 tab);
    // The tab whose bags are in the account bank bag slots (a WorldBankWorld).  The Character tab has none of its own there, so it leaves them
    [[nodiscard]] uint8 GetBankBagPage() const { return m_bankBagPage; }
    void SetBankBagPage(uint8 world);
    // Sends the module's text for the bank window's corner, and does nothing unless that world's tab is showing, so a module can call it on every
    // change of its currency.  It only sends to this player's own session, so the player's own map thread may call it
    void SendBankCurrencyText(uint8 world);
    [[nodiscard]] bool IsAccountBankLoaded() const { return m_accountBankLoaded; }
    // Checks that an item (and anything inside it, for a bag) may be stored in the account bank
    InventoryResult CanPlaceItemInAccountBank(Item const* pItem) const;
    InventoryResult CanAccountBankItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, Item* pItem, bool swap, uint8 world = WORLD_BANK_ACCOUNT) const;
    // What the modules say about an item (and anything inside it, for a bag) going to a bank tab.  A world's tab takes nothing no module accepts, but
    // for a general bag of any game in one of its bag slots.  MergedWorlds: isBagContentKept, a bag exchange's full bag
    InventoryResult CanPlaceItemInBankTab(Item const* pItem, uint8 world, bool isBagContentKept = false, bool isBagSlot = false) const;
    // Queues a bag's contents for saving (they are saved to the character or the account bank by where the bag is)
    void MarkBagContentsChanged(Item* pItem);
    // Unique / limit category checks for the contents of a bag leaving the account bank
    InventoryResult CanTakeAccountBankBagContents(Item const* pItem, uint32* offendingEntry = nullptr) const;
    // Logout saves of characters on an account; a login on that account waits until they have committed
    static void CommitAccountBankLogoutSave(uint32 accountId, CharacterDatabaseTransaction trans);
    static bool IsAccountBankLogoutSavePending(uint32 accountId);
    static void ProcessAccountBankLogoutSaves();
    [[nodiscard]] bool HasItemCount(uint32 item, uint32 count = 1, bool inBankAlso = false) const;
    bool HasItemFitToSpellRequirements(SpellInfo const* spellInfo, Item const* ignoreItem = nullptr) const;
    bool CanNoReagentCast(SpellInfo const* spellInfo) const;
    [[nodiscard]] bool HasItemOrGemWithIdEquipped(uint32 item, uint32 count, uint8 except_slot = NULL_SLOT) const;
    [[nodiscard]] bool HasItemOrGemWithLimitCategoryEquipped(uint32 limitCategory, uint32 count, uint8 except_slot = NULL_SLOT) const;

    InventoryResult CanTakeMoreSimilarItems(Item* item, uint32* itemLimitedByLimitCategory = nullptr) const
    {
        return CanTakeMoreSimilarItems(item->GetEntry(), item->GetCount(), item, nullptr, itemLimitedByLimitCategory);
    }
    InventoryResult CanTakeMoreSimilarItems(uint32 entry, uint32 count, uint32* itemLimitedByLimitCategory = nullptr) const { return CanTakeMoreSimilarItems(entry, count, nullptr, nullptr, itemLimitedByLimitCategory); }
    InventoryResult CanStoreNewItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, uint32 item, uint32 count, uint32* no_space_count = nullptr) const
    {
        return CanStoreItem(bag, slot, dest, item, count, nullptr, false, no_space_count);
    }

    InventoryResult CanStoreItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, Item* pItem, bool swap = false) const
    {
        if (!pItem)
            return EQUIP_ERR_ITEM_NOT_FOUND;
        uint32 count = pItem->GetCount();
        return CanStoreItem(bag, slot, dest, pItem->GetEntry(), count, pItem, swap, nullptr);
    }
    // leaving (MergedWorlds stage 9 chunk 9.8): an item that leaves its place before the stores the test stands for (Player::RefundItem destroys the
    // refunded item first): its place counts as free.  Null (the trade, and every stock caller) changes nothing
    InventoryResult CanStoreItems(Item** items, int count, uint32* itemLimitedByLimitCategory, Item const* leaving = nullptr) const;
    InventoryResult CanEquipNewItem(uint8 slot, uint16& dest, uint32 item, bool swap) const;
    InventoryResult CanEquipItem(uint8 slot, uint16& dest, Item* pItem, bool swap, bool not_loading = true) const;

    InventoryResult CanEquipUniqueItem(Item* pItem, uint8 except_slot = NULL_SLOT, uint32 limit_count = 1) const;
    InventoryResult CanEquipUniqueItem(ItemTemplate const* itemProto, uint8 except_slot = NULL_SLOT, uint32 limit_count = 1) const;
    [[nodiscard]] InventoryResult CanUnequipItems(uint32 item, uint32 count) const;
    [[nodiscard]] InventoryResult CanUnequipItem(uint16 src, bool swap) const;
    InventoryResult CanBankItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, Item* pItem, bool swap, bool not_loading = true, bool isBagExchange = false) const; // MergedWorlds: isBagExchange
    InventoryResult CanUseItem(Item* pItem, bool not_loading = true) const;
    [[nodiscard]] bool HasItemTotemCategory(uint32 TotemCategory) const;
    bool IsTotemCategoryCompatiableWith(ItemTemplate const* pProto, uint32 requiredTotemCategoryId) const;
    InventoryResult CanUseItem(ItemTemplate const* pItem) const;
    [[nodiscard]] InventoryResult CanUseAmmo(uint32 item) const;
    InventoryResult CanRollForItemInLFG(ItemTemplate const* item, WorldObject const* lootedObject) const;
    Item* StoreNewItem(ItemPosCountVec const& pos, uint32 item, bool update, int32 randomPropertyId = 0, bool refund = false);
    Item* StoreNewItem(ItemPosCountVec const& pos, uint32 item, bool update, int32 randomPropertyId, AllowedLooterSet& allowedLooters, bool refund = false);
    Item* StoreItem(ItemPosCountVec const& pos, Item* pItem, bool update);
    Item* EquipNewItem(uint16 pos, uint32 item, bool update);
    Item* EquipItem(uint16 pos, Item* pItem, bool update);
    void AutoUnequipOffhandIfNeed(bool force = false);
    bool StoreNewItemInBestSlots(uint32 item_id, uint32 item_count);
    // mailNoRoom (MergedWorlds stage 9 chunk 9.8): what no carried inventory has room for goes by MailItemsWithNoRoom instead of being dropped; only
    // for a caller whose loot was paid for or earned once (loot-crafting, a random item cast, the disenchant roll, a gas cloud).  False: stock
    void AutoStoreLoot(uint8 bag, uint8 slot, uint32 loot_id, LootStore const& store, bool broadcast = false, bool mailNoRoom = false);
    void AutoStoreLoot(uint32 loot_id, LootStore const& store, bool broadcast = false, bool mailNoRoom = false) { AutoStoreLoot(NULL_BAG, NULL_SLOT, loot_id, store, broadcast, mailNoRoom); }
    LootItem* StoreLootItem(uint8 lootSlot, Loot* loot, InventoryResult& msg);
    void UpdateLootAchievements(LootItem* item, Loot* loot);
    void UpdateTitansGrip();

    InventoryResult CanTakeMoreSimilarItems(uint32 entry, uint32 count, Item* item, uint32* no_space_count = nullptr, uint32* itemLimitCategory = nullptr) const;
    InventoryResult CanStoreItem(uint8 bag, uint8 slot, ItemPosCountVec& dest, uint32 entry, uint32 count, Item* pItem = nullptr, bool swap = false, uint32* no_space_count = nullptr) const;

    void AddRefundReference(ObjectGuid itemGUID);
    void DeleteRefundReference(ObjectGuid itemGUID);

    void ApplyEquipCooldown(Item* pItem);
    void SetAmmo(uint32 item);
    void RemoveAmmo();
    [[nodiscard]] float GetAmmoDPS() const { return m_ammoDPS; }
    bool CheckAmmoCompatibility(ItemTemplate const* ammo_proto) const;
    void QuickEquipItem(uint16 pos, Item* pItem);
    void VisualizeItem(uint8 slot, Item* pItem);
    void SetVisibleItemSlot(uint8 slot, Item* pItem);
    Item* BankItem(ItemPosCountVec const& dest, Item* pItem, bool update)
    {
        return StoreItem(dest, pItem, update);
    }
    void RemoveItem(uint8 bag, uint8 slot, bool update);
    void MoveItemFromInventory(uint8 bag, uint8 slot, bool update);
    // in trade, auction, guild bank, mail....
    Item* MoveItemToInventory(ItemPosCountVec const& dest, Item* pItem, bool update, bool in_characterInventoryDB = false);
    // in trade, guild bank, mail....
    void RemoveItemDependentAurasAndCasts(Item* pItem);
    void DestroyItem(uint8 bag, uint8 slot, bool update);
    void DestroyItemCount(uint32 item, uint32 count, bool update, bool unequip_check = false);
    void DestroyItemCount(Item* item, uint32& count, bool update);
    void DestroyConjuredItems(bool update);
    void DestroyZoneLimitedItem(bool update, uint32 new_zone);
    void SplitItem(uint16 src, uint16 dst, uint32 count);
    void SwapItem(uint16 src, uint16 dst);
    void AddItemToBuyBackSlot(Item* pItem, uint32 money);
    Item* GetItemFromBuyBackSlot(uint32 slot);
    void RemoveItemFromBuyBackSlot(uint32 slot, bool del);
    [[nodiscard]] uint32 GetMaxKeyringSize() const { return KEYRING_SLOT_END - KEYRING_SLOT_START; }
    void SendEquipError(InventoryResult msg, Item* pItem, Item* pItem2 = nullptr, uint32 itemid = 0);
    void SendBuyError(BuyResult msg, Creature* creature, uint32 item, uint32 param);
    void SendSellError(SellResult msg, Creature* creature, ObjectGuid guid, uint32 param);
    void AddWeaponProficiency(uint32 newflag) { m_WeaponProficiency |= newflag; }
    void AddArmorProficiency(uint32 newflag) { m_ArmorProficiency |= newflag; }
    [[nodiscard]] uint32 GetWeaponProficiency() const { return m_WeaponProficiency; }
    [[nodiscard]] uint32 GetArmorProficiency() const { return m_ArmorProficiency; }

    [[nodiscard]] bool IsTwoHandUsed() const
    {
        Item* mainItem = GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        return mainItem && mainItem->GetTemplate()->InventoryType == INVTYPE_2HWEAPON && !CanTitanGrip();
    }
    void SendNewItem(Item* item, uint32 count, bool received, bool created, bool broadcast = false, bool sendChatMessage = true);
    bool BuyItemFromVendorSlot(ObjectGuid vendorguid, uint32 vendorslot, uint32 item, uint8 count, uint8 bag, uint8 slot);
    bool _StoreOrEquipNewItem(uint32 vendorslot, uint32 item, uint8 count, uint8 bag, uint8 slot, int32 price, ItemTemplate const* pProto, Creature* pVendor, VendorItem const* crItem, bool bStore);

    [[nodiscard]] float GetReputationPriceDiscount(Creature const* creature) const;
    [[nodiscard]] float GetReputationPriceDiscount(FactionTemplateEntry const* factionTemplate) const;

    [[nodiscard]] Player* GetTrader() const { return m_trade ? m_trade->GetTrader() : nullptr; }
    [[nodiscard]] TradeData* GetTradeData() const { return m_trade; }
    void TradeCancel(bool sendback, TradeStatus status = TRADE_STATUS_TRADE_CANCELED);

    CinematicMgr& GetCinematicMgr() { return _cinematicMgr; }
    CinematicMgr const& GetCinematicMgr() const { return _cinematicMgr; }

    void UpdateEnchantTime(uint32 time);
    void UpdateSoulboundTradeItems();
    void AddTradeableItem(Item* item);
    void RemoveTradeableItem(Item* item);
    void UpdateItemDuration(uint32 time, bool realtimeonly = false);
    void AddEnchantmentDurations(Item* item);
    void RemoveEnchantmentDurations(Item* item);
    void RemoveEnchantmentDurationsReferences(Item* item); // pussywizard
    void RemoveArenaEnchantments(EnchantmentSlot slot);
    void AddEnchantmentDuration(Item* item, EnchantmentSlot slot, uint32 duration);
    void ApplyEnchantment(Item* item, EnchantmentSlot slot, bool apply, bool apply_dur = true, bool ignore_condition = false);
    void ApplyEnchantment(Item* item, bool apply);
    void UpdateSkillEnchantments(uint16 skill_id, uint16 curr_value, uint16 new_value);
    void SendEnchantmentDurations();
    void UpdateEnchantmentDurations();
    void BuildEnchantmentsInfoData(WorldPacket* data);
    void AddItemDurations(Item* item);
    void RemoveItemDurations(Item* item);
    void SendItemDurations();
    void LoadCorpse(PreparedQueryResult result);
    bool _ReleaseClosedPlaneCorpse(uint32 corpseMapId); // MergedWorlds (MW-DEV A1a, astral): a corpse on a closed astral plane, PlayerStorage.cpp
    void LoadPet();

    bool AddItem(uint32 itemId, uint32 count);

    /*********************************************************/
    /***                    GOSSIP SYSTEM                  ***/
    /*********************************************************/

    void PrepareGossipMenu(WorldObject* source, uint32 menuId = 0, bool showQuests = false);
    void SendPreparedGossip(WorldObject* source);
    void OnGossipSelect(WorldObject* source, uint32 gossipListId, uint32 menuId);

    uint32 GetGossipTextId(uint32 menuId, WorldObject* source);
    uint32 GetGossipTextId(WorldObject* source);
    static uint32 GetDefaultGossipMenuForSource(WorldObject* source);

    void ToggleInstantFlight();

    /*********************************************************/
    /***                    QUEST SYSTEM                   ***/
    /*********************************************************/

    int32 GetQuestLevel(Quest const* quest) const { return quest && (quest->GetQuestLevel() > 0) ? quest->GetQuestLevel() : GetLevel(); }

    void PrepareQuestMenu(ObjectGuid guid);
    void SendPreparedQuest(ObjectGuid guid);
    [[nodiscard]] bool IsActiveQuest(uint32 quest_id) const;
    Quest const* GetNextQuest(ObjectGuid guid, Quest const* quest);
    bool CanSeeStartQuest(Quest const* quest);
    bool CanTakeQuest(Quest const* quest, bool msg);
    bool CanAddQuest(Quest const* quest, bool msg);
    bool CanCompleteQuest(uint32 quest_id, QuestStatusData const* q_savedStatus = nullptr);
    bool CanCompleteRepeatableQuest(Quest const* quest);
    bool CanRewardQuest(Quest const* quest, bool msg);
    bool CanRewardQuest(Quest const* quest, uint32 reward, bool msg);
    void AddQuestAndCheckCompletion(Quest const* quest, Object* questGiver);
    void AddQuest(Quest const* quest, Object* questGiver);
    void AbandonQuest(uint32 quest_id);
    void CompleteQuest(uint32 quest_id);
    void IncompleteQuest(uint32 quest_id);
    void RewardQuest(Quest const* quest, uint32 reward, Object* questGiver, bool announce = true, bool isLFGReward = false);
    void SetRewardedQuest(uint32 quest_id);
    void FailQuest(uint32 quest_id);
    void FailQuestsOnDeath();
    bool SatisfyQuestSkill(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestLevel(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestLog(bool msg);
    bool SatisfyQuestPreviousQuest(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestClass(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestRace(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestReputation(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestStatus(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestConditions(Quest const* qInfo, bool msg);
    bool SatisfyQuestTimed(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestExclusiveGroup(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestBreadcrumb(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestNextChain(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestPrevChain(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestDay(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestWeek(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestMonth(Quest const* qInfo, bool msg) const;
    bool SatisfyQuestSeasonal(Quest const* qInfo, bool msg) const;
    bool GiveQuestSourceItem(Quest const* quest);
    bool TakeQuestSourceItem(uint32 questId, bool msg);
    uint32 CalculateQuestRewardXP(Quest const* quest);
    [[nodiscard]] bool GetQuestRewardStatus(uint32 quest_id) const;
    [[nodiscard]] QuestStatus GetQuestStatus(uint32 quest_id) const;
    void SetQuestStatus(uint32 questId, QuestStatus status, bool update = true);
    void RemoveActiveQuest(uint32 questId, bool update = true);
    void RemoveRewardedQuest(uint32 questId, bool update = true);
    void SendQuestUpdate(uint32 questId);
    QuestGiverStatus GetQuestDialogStatus(Object* questGiver);
    float GetQuestRate(bool isDFQuest = false);
    void SetDailyQuestStatus(uint32 quest_id);
    bool IsDailyQuestDone(uint32 quest_id);
    void SetWeeklyQuestStatus(uint32 quest_id);
    void SetMonthlyQuestStatus(uint32 quest_id);
    void SetSeasonalQuestStatus(uint32 quest_id);
    void ResetDailyQuestStatus();
    void ResetWeeklyQuestStatus();
    void ResetMonthlyQuestStatus();
    void ResetSeasonalQuestStatus(uint16 event_id);

    [[nodiscard]] uint16 FindQuestSlot(uint32 quest_id) const;
    [[nodiscard]] uint32 GetQuestSlotQuestId(uint16 slot) const { return GetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_ID_OFFSET); }
    [[nodiscard]] uint32 GetQuestSlotState(uint16 slot)   const { return GetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_STATE_OFFSET); }
    [[nodiscard]] uint16 GetQuestSlotCounter(uint16 slot, uint8 counter) const { return (uint16)(GetUInt64Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_COUNTS_OFFSET) >> (counter * 16)); }
    [[nodiscard]] uint32 GetQuestSlotTime(uint16 slot)    const { return GetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_TIME_OFFSET); }
    void SetQuestSlot(uint16 slot, uint32 quest_id, uint32 timer = 0)
    {
        SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_ID_OFFSET, quest_id);
        SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_STATE_OFFSET, 0);
        SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_COUNTS_OFFSET, 0);
        SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_COUNTS_OFFSET + 1, 0);
        SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_TIME_OFFSET, timer);
    }
    void SetQuestSlotCounter(uint16 slot, uint8 counter, uint16 count)
    {
        uint64 val = GetUInt64Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_COUNTS_OFFSET);
        val &= ~((uint64)0xFFFF << (counter * 16));
        val |= ((uint64)count << (counter * 16));
        SetUInt64Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_COUNTS_OFFSET, val);
    }
    void SetQuestSlotState(uint16 slot, uint32 state) { SetFlag(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_STATE_OFFSET, state); }
    void RemoveQuestSlotState(uint16 slot, uint32 state) { RemoveFlag(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_STATE_OFFSET, state); }
    void SetQuestSlotTimer(uint16 slot, uint32 timer) { SetUInt32Value(PLAYER_QUEST_LOG_1_1 + slot * MAX_QUEST_OFFSET + QUEST_TIME_OFFSET, timer); }
    void SwapQuestSlot(uint16 slot1, uint16 slot2)
    {
        for (int i = 0; i < MAX_QUEST_OFFSET; ++i)
        {
            uint32 temp1 = GetUInt32Value(PLAYER_QUEST_LOG_1_1 + MAX_QUEST_OFFSET * slot1 + i);
            uint32 temp2 = GetUInt32Value(PLAYER_QUEST_LOG_1_1 + MAX_QUEST_OFFSET * slot2 + i);

            SetUInt32Value(PLAYER_QUEST_LOG_1_1 + MAX_QUEST_OFFSET * slot1 + i, temp2);
            SetUInt32Value(PLAYER_QUEST_LOG_1_1 + MAX_QUEST_OFFSET * slot2 + i, temp1);
        }
    }
    uint16 GetReqKillOrCastCurrentCount(uint32 quest_id, int32 entry);
    void AreaExploredOrEventHappens(uint32 questId);
    void GroupEventHappens(uint32 questId, WorldObject const* pEventObject);
    void ItemAddedQuestCheck(uint32 entry, uint32 count);
    void ItemRemovedQuestCheck(uint32 entry, uint32 count);
    void KilledMonster(CreatureTemplate const* cInfo, ObjectGuid guid);
    void KilledMonsterCredit(uint32 entry, ObjectGuid guid = ObjectGuid::Empty);
    void KilledPlayerCredit(uint16 count = 1);
    void KilledPlayerCreditForQuest(uint16 count, Quest const* quest);
    void KillCreditGO(uint32 entry, ObjectGuid guid = ObjectGuid::Empty);
    void TalkedToCreature(uint32 entry, ObjectGuid guid);
    void MoneyChanged(uint32 value);
    void ReputationChanged(FactionEntry const* factionEntry);
    void ReputationChanged2(FactionEntry const* factionEntry);
    [[nodiscard]] bool HasQuestForItem(uint32 itemId, uint32 excludeQuestId = 0, bool turnIn = false, bool* showInLoot = nullptr) const;
    [[nodiscard]] bool HasQuestForGO(int32 GOId) const;
    [[nodiscard]] bool HasQuest(uint32 questId) const;
    void UpdateForQuestWorldObjects();
    [[nodiscard]] bool CanShareQuest(uint32 quest_id) const;

    void SendQuestComplete(uint32 quest_id);
    // MergedWorlds research 37 (37-E2 follow-up S, T959): the quest-complete packet shows exactly what RewardQuest paid, never worked out again here:
    // experiencePaid is what GiveXP credited the Primary (0 when the quest paid money instead, or GiveXP gave nothing), moneyPaid what ModifyMoney
    // actually changed the money by (the max-level gold, CAIS, OnPlayerMoneyChanged and the gold cap all in it; negative for a quest's required money)
    void SendQuestReward(Quest const* quest, uint32 experiencePaid, int32 moneyPaid);
    void SendQuestFailed(uint32 questId, InventoryResult reason = EQUIP_ERR_OK);
    void SendQuestTimerFailed(uint32 quest_id);
    void SendCanTakeQuestResponse(QuestFailedReason msg) const;
    void SendQuestConfirmAccept(Quest const* quest, Player* pReceiver);
    void SendPushToPartyResponse(Player const* player, QuestShareMessages msg) const;
    void SendQuestUpdateAddItem(Quest const* quest, uint32 item_idx, uint16 count);
    void SendQuestUpdateAddCreatureOrGo(Quest const* quest, ObjectGuid guid, uint32 creatureOrGO_idx, uint16 old_count, uint16 add_count);
    void SendQuestUpdateAddPlayer(Quest const* quest, uint16 old_count, uint16 add_count);

    ObjectGuid GetDivider() { return m_divider; }
    void SetDivider(ObjectGuid guid = ObjectGuid::Empty) { m_divider = guid; }

    uint32 GetInGameTime() { return m_ingametime; }

    void SetInGameTime(uint32 time) { m_ingametime = time; }

    void AddTimedQuest(uint32 quest_id) { m_timedquests.insert(quest_id); }
    void RemoveTimedQuest(uint32 quest_id) { m_timedquests.erase(quest_id); }

    [[nodiscard]] bool HasPvPForcingQuest() const;

    /*********************************************************/
    /***                   LOAD SYSTEM                     ***/
    /*********************************************************/

    bool LoadFromDB(ObjectGuid guid, CharacterDatabaseQueryHolder const& holder);
    [[nodiscard]] bool isBeingLoaded() const override;

    // MergedWorlds live profile swap: a module that keeps several profiles for one character (level, spells, talents, glyphs, skills, action
    // bars, auras, quests, worn equipment, pets) swaps them in the database, then has the character in the world take the new one on without a
    // relog.  The order is: PrepareForProfileSwap, SaveToDB and the module's own statements in one transaction, wait for that to commit, read
    // the holder from CreateProfileSwapQueryHolder, ReloadProfileFromDB, whatever the module itself does at login, then FinishProfileSwap.
    // See PlayerStorage.cpp.  keptSummons (the class switch engine, stage 4 chunk 4.5): summons other than the pet that stay (a class that stays
    // made them); with none given, every summon, totem and charmed unit ends, as at a logout
    void PrepareForProfileSwap(GuidUnorderedSet const* keptSummons = nullptr);
    // withReputation: the class switch engine's Primary change (stage 4, step 9e): the reload reads character_reputation again when the class
    // byte changes, since a faction's default flags depend on the class
    static std::shared_ptr<CharacterDatabaseQueryHolder> CreateProfileSwapQueryHolder(ObjectGuid guid, bool withReputation = false);
    // Stage 8 chunk 8.1: every worn item goes back on with no level test (it is a class's own gear, D7), so no list of exempt items is passed any more
    bool ReloadProfileFromDB(CharacterDatabaseQueryHolder const& holder, std::unordered_set<uint32> const& keptAuraSpellIds);
    void FinishProfileSwap();
    [[nodiscard]] bool IsProfileSwapReloading() const { return _profileSwapReloading; }

    // MergedWorlds class system (MWClasses.h, PlayerClassSet.cpp; MWDevNotes\DESIGN.md 4).  The Primary, Secondary and Bonus classes, role and
    // alignment.  Stage 2a: kept in step with the legacy classes and sent to the client; nothing decides gameplay from them yet.  Read and
    // written on the player's map thread only (or from the world thread while the player is not in a map, or while the maps are not
    // updating: the login load and GM commands).  Each setter recomputes the Bonus and the cached masks and, when anything changed, writes
    // mw_character (and a new class's mw_character_class row) at once when in the world, else at the end of the login load; sends
    // SMSG_MW_CLASS_SET when in the world; and calls OnPlayerClassSetChanged
    [[nodiscard]] MWClassSet const& GetClassSet() const { return m_mwClassSet; }
    [[nodiscard]] MWActiveClass const& GetPrimaryClass() const { return m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY]; }
    [[nodiscard]] MWActiveClass const& GetSecondaryClass() const { return m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY]; }
    [[nodiscard]] MWActiveClass const& GetBonusClass() const { return m_mwClassSet.slots[MW_CLASS_SLOT_BONUS]; }
    // Research 31 Revision 2a (31-B22): the slot holds a class of the Primary's world that its handler lends to the Primary's identity
    // (MWClassWorldHandler::LendsSecondaryClass).  Only the Secondary can be lent.  Depends on the two slots only (no place, no form, no pending
    // switch); reads the new pair from the moment a switch puts it in memory (step 7).  31-B0's IsClassAtWork is false for any Secondary of the
    // Primary's world, so for every lent slot.  The player's own state: its thread, or any thread that may read the class set
    [[nodiscard]] bool IsClassLent(uint8 slot) const { return slot < MAX_MW_CLASS_SLOTS && (m_mwClassSet.lentSlotMask & (1u << slot)) != 0; }
    // MW-DEV 36-X4 (research 36 D1735): creature is a module's pet of this player for the Meta mechanics: a creature this player summoned or owns,
    // about which some world handler's IsModulePet answers true.  The player's map thread
    [[nodiscard]] bool IsModulePet(Creature const* creature) const;
    // MW-DEV 36-X4 (D1734): after Shadow Exchange moved the core auras, every world handler's MoveEnemyEffectsToPet.  The player's map thread
    void MoveModuleEnemyEffectsToPet(Unit* pet);
    // 31-B22: the lent Secondary's class, or unset
    [[nodiscard]] MWClassId GetLentClass() const { return IsClassLent(MW_CLASS_SLOT_SECONDARY) ? m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].cls : MWClassId(); }
    [[nodiscard]] bool HasActiveClass(uint8 world, uint16 classId) const;
    [[nodiscard]] bool HasActiveWowClass(uint8 wowClass) const { return wowClass > 0 && wowClass <= 32 && (m_mwClassSet.activeWowClassMask & (1u << (wowClass - 1))) != 0; }
    [[nodiscard]] uint32 GetActiveWowClassMask() const { return m_mwClassSet.activeWowClassMask; }
    [[nodiscard]] bool HasActiveClassOfWorld(uint8 world) const { return world < 32 && (m_mwClassSet.activeWorldMask & (1u << world)) != 0; }
    // Stage 5 (chunk 5.1, D51; MWDevNotes research 10, sections 3, 4.1 and 5.1): "what class" has three answers.  The class byte (getClass()):
    // which column of a table to read.  An active WoW class (GetWowClassRuleMask): may the character have, learn or use this class's things.
    // The real Primary (IsPrimaryWowClass): what the character is.  The rules read the active WoW classes with the Primary's taken from the class
    // byte whenever the Primary slot holds a WoW class: the two are equal except inside a Primary change, between the engine putting the new set
    // in memory and the reload setting the new byte (ReloadProfileFromDB, step 9c), while the old class's items and auras come off and every
    // stock reader expects the old class.  A stand-in byte (stage 5b: a Primary of another world) never counts.  Before the class set is loaded
    // (a character being created, the first lines of a login): the class byte alone.  So for a character with one WoW class every one of these
    // is the class byte's answer.  Reads of the player's own set, on the thread that runs the player, no lock (DESIGN.md invariant I5)
    // Stage 5b (chunk 5b.1): the class byte counts as the Primary's WoW class unless it is a STAND-IN (IsClassByteStandIn), which never counts, not
    // even before the class set is loaded.  Whether it is one is fixed where the byte is set (the login, the switch's reload), so inside a Primary
    // change the rules keep answering for the OUTGOING Primary in both directions: a WoW class's fences while it comes off (WoW to Norrath, its
    // byte not a stand-in yet), none for a stand-in (Norrath to WoW, its stand-in byte still a stand-in), until the reload sets the new byte
    [[nodiscard]] uint32 GetWowClassRuleMask() const;                   // Bit (class - 1) of each WoW class the rules answer for
    [[nodiscard]] bool IsPrimaryWowClass(uint8 wowClass) const;        // The class byte is wowClass and is not a stand-in (byte alone before the set loads)
    // Stage 5b (chunk 5b.1, research 10 sections 7.1 and 7.4): the class byte stands in for a Primary of another world (MWClassMgr::GetClassByte:
    // mw_class.standin_wow_class), so it is not a class the character has: no active WoW class, no real Primary, no talents or glyph sockets, no
    // class quests, no default class lines.  Set by Player::LoadFromDB where the byte is composed (before anything reads it) and by
    // ReloadProfileFromDB where a class switch sets the byte; false on a character being created.  The player's own field, its own thread
    [[nodiscard]] bool IsClassByteStandIn() const { return m_mwClassByteIsStandIn; }
    // Stage 5b (chunk 5b.1; the owner, 2026-12-02: class quests go by the Primary only): a quest's or a quest condition's class mask is met by the
    // class byte's bit when the byte is the Primary's WoW class; a stand-in meets only a mask that names every playable class
    [[nodiscard]] bool SatisfiesPrimaryClassMask(uint32 classMask) const;
    // A class mask (an item's AllowableClass, a quest's) names one of the rule mask's classes, or names every playable class (so a character with
    // no active WoW class, stage 5b, is not shut out of what is open to all)
    [[nodiscard]] bool HasWowClassIn(uint32 classMask) const;
    // The SkillRaceClassInfo row that makes a skill line valid for this character: the class byte's (race, class) row first, then the row of the
    // first other WoW class of the rule mask that has one; null when none has.  The static form asks it of a race, a class byte and a class set
    // that are not (yet) the character's: the class switch engine's validity check (its WoW classes other than the byte, in the given order)
    [[nodiscard]] SkillRaceClassInfoEntry const* GetSkillRaceClassInfoForClasses(uint32 skill) const;
    [[nodiscard]] static SkillRaceClassInfoEntry const* GetSkillRaceClassInfoForClasses(uint32 skill, uint8 race, uint8 classByte, std::vector<MWClassId> const& classes);
    // The real level of the slot that holds (Azeroth, wowClass) (GetClassRealLevel); 0 when no slot does
    [[nodiscard]] uint8 GetWowClassRealLevel(uint8 wowClass) const;
    // Stage 5 (chunk 5.2): one WoW class of the rule mask (GetWowClassRuleMask), for a caller that must not go through IsClass (a module's own
    // OnPlayerIsClass answer, which IsClass would ask again)
    [[nodiscard]] bool IsWowClassActiveForRules(uint8 wowClass) const { return wowClass > 0 && wowClass <= 32 && (GetWowClassRuleMask() & (1u << (wowClass - 1))) != 0; }
    // Stage 5 (chunk 5.2): the WoW classes of the rule mask as class ids, the class byte's first (when the mask holds it) and then the others by
    // class id: the order in which the default skill lines, custom spells and trainers of every active WoW class are given.  With one WoW class:
    // the class byte alone
    [[nodiscard]] std::vector<uint8> GetWowClassesForRules() const;
    // Stage 5 (chunk 5.2, D65): the class mask a SkillLineAbility row's class mask is put to when a skill line teaches or a trainer offers its
    // spells: the rule mask, except on a racial line, where only the class byte's version of a racial ability that differs by class is had
    [[nodiscard]] uint32 GetWowClassMaskForSkillLine(uint32 skillId) const;
    // Stage 5 (chunk 5.3, D59) found the class of a glyph; stage 6 chunk 6.4c (research 11a 6.3) keeps the method and drops the interim
    // Primary-only rule: the classes a glyph is for, as a class mask: castItem's AllowableClass, else the union over every glyph item that applies
    // glyphId (a GM's .cast or .mwclass glyph).  0 when no item names it.  Startup data (a function-local static built once); any thread
    [[nodiscard]] static uint32 GetGlyphClassMask(uint32 glyphId, Item const* castItem);
    [[nodiscard]] uint8 GetRole() const { return m_mwClassSet.role; }                   // The primary role
    [[nodiscard]] uint8 GetSecondaryRole() const { return m_mwClassSet.secondaryRole; }
    [[nodiscard]] uint8 GetAlignment() const { return m_mwClassSet.alignment; }
    void SetPrimaryClass(uint8 world, uint32 key, uint16 classId);
    void SetSecondaryClass(uint8 world, uint32 key, uint16 classId);
    void ClearSecondaryClass();
    // Stage 2c (D44, D47; PlayerClassSwitch.cpp): THE way a character's two roles (both unset, or both set and different) and alignment change
    // (GM .mwclass role, alignment and attributes; later an in-game event).  Refused (false, the reason in refusal when given, nothing changed):
    // a value out of range, one role set without the other, two equal roles, a change while another one is under way, and a change that closes
    // an active class when the switch it needs cannot run now or no class would be open as the Primary.  A change that closes no active class
    // sets the values at once; one that closes the Secondary drops it, one that closes the Primary switches to FindFallbackPrimaryClass's
    // class (both: two switches), the values landing with the last switch (at the player's next update).  outcome, when given, says which.
    // True when the values are set or will land with the switches
    // MW-DEV 18.27 1C: servicePick (MWServicePickMode) is the service landing's: the values, the landing's extras and the pick rows' delete commit in
    // one transaction (no switch: here; a switch: its transaction 2).  Anything else is refused while picks are pending (review N1)
    bool ChangeClassMatrixAttributes(uint8 primaryRole, uint8 secondaryRole, uint8 alignment, std::string* refusal = nullptr, std::string* outcome = nullptr,
        uint8 servicePick = MW_SERVICE_PICK_NONE);
    // MW-DEV 18.27 1C: the character service's picks wait to land (read at login; landed on the arrival flow)
    [[nodiscard]] bool HasPendingServicePicks() const { return !m_mwServicePicks.empty(); }
    // Stage 8 chunk 8.6 (research 12 section 8; D44, D48, D49; PlayerClassSwitch.cpp): THE way a class's equipment set leaves the character: every item
    // of the class's character_world_item kind 1 rows goes, in ONE transaction waited for, into item error mails (the character to itself, the game
    // master stationery, the "copied" mark, a life of ten years: the dormant mail does not expire) of at most 12 items each, and its
    // rows and the choice rows of every pair it is in go with them (stage 8 chunk 8.7: Prepare, Append and Finish below, with every item, to the
    // character itself, its own transaction).  Refused (false, nothing changed, the reason in refusal and one log line): a class
    // in any of the three slots now, a row whose item is missing, another's or somewhere else, an item loaded anywhere in memory, and, when expected
    // is given (what the class left a switch with, from memory), a read that does not find every one of those items.  True with mailedItems 0: the
    // class has no row.  Nothing of any other class is touched.  The player's map thread or a GM command's world thread.
    // Stage 9 chunk 9.6 (research 13 section 7.3): the class's carried inventory (mw_character_inventory rows) goes with its set, in the same mails and
    // transaction (spec.withInventory): every item its own mail item, the equipment first, then the backpack, then each bag's contents followed by the
    // bag, so each bag is empty in its mail; the subject and body say "equipment and bags" when the class had inventory rows
    bool MailClassEquipment(MWClassId cls, uint32 key, std::vector<uint32> const* expected = nullptr, uint32* mailedItems = nullptr, std::string* refusal = nullptr);
    // Stage 8 chunk 8.7: MailClassEquipment's body in three steps, so a caller can take SOME of a class's items into mails in its own transaction (the
    // Adventurer restore of mod-everquest, with the character's live items).  The rules are MailClassEquipment's, for the class whatever the filter:
    //   1. Prepare: a flush (the row lock, waited), then the reads; refused (false, nothing changed, the reason in refusal and one LOG_ERROR line named
    //      spec.logName) for a class the registry does not know, a class in any of the three slots now, ANY bad row of the class (a missing item,
    //      another's, somewhere else), an item of the class loaded anywhere in memory or in effect, the two reads disagreeing, and (expected given)
    //      a read that does not hold every item the class left its switch with.  The items spec.filter takes are loaded into the plan (the plan owns
    //      them); a plan with no item needs no transaction.  Blocking reads on the player's thread (its map's, or the world thread for a GM command);
    //   2. Append: into the caller's transaction, per mail its row, per item its mail_items row taken FROM its class row (INSERT ... SELECT), its owner
    //      made the receiver when that is another character (only for an item in that mail), and that one row deleted by item guid; with
    //      spec.classLeaves the choice rows of every pair the class is in (else they stay: they name a class slot, not an item, and a class that
    //      becomes active again with an empty place leaves its stock slot empty, as for an active class whose item was taken);
    //   3. Finish, only once that transaction COMMITTED (waited for): the mails into the receiver's memory (the character's, or another online
    //      character's; an offline receiver reads them at its login), the log line, and the chat line of the dormant mail.  If the commit failed, the
    //      caller destroys the plan (its items are deleted, nothing changed).
    // The server stopping at any point leaves each item as its class's row or in a mail, never both and never neither (one transaction).
    // Stage 9 chunk 9.6: with spec.withInventory the class's carried inventory rows are read and checked as the kind 1 rows are (row for row, plus: a
    // place that is no carried place, a bag place holding no bag, a row in a bag that is not a bag place row of the same class or past its size, two
    // rows at one place, a row of anything else inside one of its bags), all before any item is loaded; then taken by their own two statements.  Without
    // it they are never read, and a class with only inventory rows gives an empty plan, no line, nothing changed.  Chunk 9.7: with a filter too (the
    // restore), by the bag rule of MWClassEquipmentMailSpec::withInventory; the bags that stay although the filter named them are in plan.keptBags
    bool PrepareClassEquipmentMail(MWClassId cls, uint32 key, MWClassEquipmentMailSpec const& spec, std::vector<uint32> const* expected, MWClassEquipmentMailPlan& plan,
        std::string* refusal);
    void AppendClassEquipmentMail(MWClassEquipmentMailPlan& plan, CharacterDatabaseTransaction trans);
    void FinishClassEquipmentMail(MWClassEquipmentMailPlan& plan);
    // MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3): the dormant mail for the things a world's module keeps for a class with no class
    // container (a Ragnarok class: its identity's worn and carried sets), from the module's OnClassClosed.  The same mail as MailClassEquipment's: from
    // the character to itself, the game master stationery, MAIL_CHECK_MASK_COPIED, a life of ten years, twelve items a mail, the subject and body by the
    // class's name ("equipment and bags" when carried things are among them).  The module has checked the items against its own rows (memory and
    // database agree, nothing unsaved); this plans the mails, refused (false, nothing changed, one LOG_ERROR line, the reason in refusal) for no class
    // set, a class the registry does not know, a class in a slot, an empty or repeated item, another character's item, a bag with something in it.
    // AppendClassModuleMailRows puts only the mail rows into the module's transaction (which locks the character's row first and is waited for); the
    // module adds per item its mail_items row taken FROM its own row (INSERT ... SELECT, mail id GetClassModuleMailId) and that row's delete.  Once that
    // transaction committed and the module let go of the items, FinishClassEquipmentMail hands them to the mails in memory (its own log line and the
    // dormant mail's chat line).  The plan never owns a module's item: dropped unfinished it deletes nothing.  The player's own thread
    bool PrepareClassModuleMail(MWClassId cls, std::vector<MWClassModuleMailItem> const& items, MWClassEquipmentMailPlan& plan, std::string* refusal);
    void AppendClassModuleMailRows(MWClassEquipmentMailPlan& plan, CharacterDatabaseTransaction trans);
    static uint32 GetClassModuleMailId(MWClassEquipmentMailPlan const& plan, uint32 itemIndex);  // the mail the plan's item (0-based) goes in
    // Stage 8 chunk 8.7: every class with character_world_item kind 1 rows that is in no class slot now (world, class key), and the rows in the engine's
    // inbox (mw_character_combo_inventory, items a placement did not finish with).  After a flush (the row lock, waited); blocking reads; false when a
    // read failed.  The player's thread.  Stage 9 chunk 9.6 (research 13 section 7.2): also every class in no class slot that has carried inventory rows
    // (mw_character_inventory), after the equipment's, each class once
    bool QueryStoredClassEquipment(std::vector<std::pair<uint8, uint32>>& classes, uint32& inboxRows);
    // Stage 8 chunk 8.7: an ACTIVE class's item out of its class container (class slot 0 to 2, group 0 to 22), for a caller that mails it: its effects
    // taken off when it was in effect (a Face or Arms item), out of the world and the save queue, its kind 1 row and any inventory row deleted in the
    // caller's transaction (as RemoveWorldEquipmentSetItem does for a world's set), the in-effect record brought to what is wanted now, the group's
    // choice unchanged.  The caller owns the item; null when the place is empty.  The player's thread
    Item* RemoveClassContainerItem(uint8 classSlot, uint8 group, CharacterDatabaseTransaction trans);
    // Stage 8 chunk 8.7: the own level of a class the character holds a record of and that is in no class slot (the record's level, no experience in it,
    // its peak level kept as the highest it had: W1), written at once (its own transaction, waited for), the record in memory only after that commit.
    // Refused (false, nothing changed): no class set, a class the registry does not know, a class in a slot now (the Primary's level is the character's,
    // GiveLevel; the Secondary's SetClassRealLevel; the Bonus has none of its own), no record, a level outside 1 to GetClassMaxLevel, a failed commit.
    // The player's thread
    bool SetHeldClassLevel(MWClassId cls, uint32 key, uint8 level, std::string* refusal = nullptr);
    // Stage 10 chunk 10.1 (MWDevNotes research 15 section 4.2): THE writer of the level and experience of a record whose world's handler owns its
    // progress (MWClassWorldHandler::OwnsClassProgress: a Ragnarok or City of Heroes class, whose level is its game character's).  The module calls it
    // whenever its character's level or experience changed; the core's own writers never move such a record.  level 1 to 255 (not capped by the server's
    // max player level); the record's key is the class id.  Refused (false, logged, nothing changed): a class whose world does not own its progress, a
    // class switch pending, level 0.  Since chunk 10.10 also the PRIMARY: its record takes the report and the character's OWN level and experience
    // follow it by the quiet level path (Player::_ApplyOwnedPrimaryProgress; never GiveLevel): at once with no transaction, else at the next update
    // (Player::_UpdateOwnedPrimaryLevel), so nothing of the unit moves before the module's commit.  Since chunk 10.3 (mod-rowow's handler):
    // the record is added if the character has none (flags MW_CHARACTER_CLASS_FLAG_NATIVE), its level and experience set, its peak level raised, and the
    // row marked (MWClassRecordRow::progressMarked): the character's next save writes it (_SaveClassSet), in a slot or not, in the same transaction as
    // the module's own rows.  The active Secondary also runs its level seam (_OnClassRealLevelChanged: play levels, the class set sent,
    // OnClassLevelChanged).  With a transaction (the module's fill, its OnClassActivated), the row's statement is also appended to it at once, and
    // the record as it was before is kept: a module whose commit failed calls UndoClassProgress right after (chunk 10.10b), which puts the record back
    // exactly (removes one this call added) and the Secondary's seam with it.  The player's own thread (its map thread, or the world thread while it
    // is in no map or the maps are not updating)
    bool SetClassProgress(MWClassId cls, uint8 level, uint32 xp, CharacterDatabaseTransaction trans = CharacterDatabaseTransaction(nullptr));
    // Stage 10 chunk 10.10b: the last SetClassProgress with a transaction, for this class, undone (its commit failed): false (logged) when that call
    // kept nothing for this class (refused, no transaction, or already undone).  The player's own thread, right after the failed commit
    bool UndoClassProgress(MWClassId cls);
    // Stage 10 chunk 10.10b: whether the character's level is a World of Warcraft level the stock rules give and reward (experience, a quest's
    // experience, the level achievements' criteria, the level reward mail).  No while the Primary is a class whose world owns its progress (a
    // Ragnarok or City of Heroes class): its level is its own game's.  THE one test of it (Player::GiveXP, GiveLevel's mail, RewardQuest,
    // PlayerMenu's quest texts, AchievementMgr's REACH_LEVEL).  The player's own thread, or a thread that reads the player while its map is idle
    [[nodiscard]] bool IsLevelStockProgress() const;
    // A change of roles or alignment waiting on its switch (the system's: Player::BeginClassSwitch refuses every other pick meanwhile)
    [[nodiscard]] bool IsClassMatrixChangePending() const { return m_mwClassSwitch.pending && m_mwClassSwitch.request.matrixChange; }
    // Stage 2c (D47, U1 to confirm): the ONE place the Primary fallback's order is decided.  The class a change of roles or alignment to these
    // values makes the Primary when it closes the current one: the first class, in the registry's order, that is open under them and that the
    // engine can seat as Primary today (_CheckPrimaryClassCandidate), the classes the character holds a record of before the others.  Unset: none.
    // Stage 5 (chunk 5.1, D61, D82): keptSecondary is the class of the Secondary the change keeps beside the new Primary (unset: none kept); it is
    // never picked, since a class sits in one slot only
    [[nodiscard]] MWClassId FindFallbackPrimaryClass(uint8 primaryRole, uint8 secondaryRole, uint8 alignment, MWClassId keptSecondary = MWClassId());
    // Stage 2b (D41, D42): the class matrix for this character.  HasClassMatrixAttributes: its two roles and its alignment are all set, the
    // only case the class switch engine asks the matrix (and the world modules' legacy class lists are not asked).  GetClassClosedReasons:
    // MWClassMgr::GetClassClosedReasons with its native gender, alignment and two roles (MWClassClosedReason bits, 0 open), whether or not they
    // are set.  With a switch request (stage 2c): the values that switch is judged by, the ones it lands (a change of roles or alignment), else
    // the character's
    // MergedWorlds Meta Progression (research 30 R2 section 4, chunk 30-M2a; PlayerMeta.cpp).  The state is loaded at login and kept through a class
    // switch reload (never read again there).  GetMetaLiveCombo: the Primary's and the Secondary's records as the ordered pair, Primary first (unset: no Primary).
    // GetMetaLiveStarts: every start node (kind 0) of the grid whose role is one of the character's two roles; none while the roles are unset
    // (T505: any number of start nodes per role).  OnMetaLiveLayoutMaybeChanged: at the end of the login load, of a class set change and of a class
    // switch; a role change empties every layout of every copy, a new pair is announced.  It changes nothing while Meta Progression is off
    MWMetaState* GetMetaState() const { return m_mwMeta.get(); }
    [[nodiscard]] MWMetaCombo GetMetaLiveCombo() const;
    void GetMetaLiveStarts(std::vector<uint16>& starts) const;
    [[nodiscard]] uint32 GetMetaSpent(MWMetaCombo const& combo, uint8 spec) const;
    void OnMetaLiveLayoutMaybeChanged(char const* why, bool silent);
    void SendMetaPendingLines();
    [[nodiscard]] std::string GetMetaComboText(MWMetaCombo const& combo) const;
    // 30-M2a-2 (spec 4.2, 5.1-5.6; PlayerMeta.cpp): Meta Points.  MarkMetaPointsDirty: a class's peak or reported level may have moved (every raise of
    // _RaiseClassPeakLevel, a level change reported by SetClassProgress, the live copy maybe changed, the login); only a flag, worked out by
    // _UpdateMetaPoints at the next update (never at once: a module's failed commit has undone its report by then).  announce: a rise found then
    // gets its chat line (only for a copy already worked out since the login or since it became live).  GetMetaPoints: any copy's points as worked
    // out now (no side effects).  GetMetaWriteBlock: GetSaveBlockReason under its 30-M2a-2 name (66c generalized it; Meta keeps calling it).  The GM
    // tools (.mwmeta grant, revoke, peak, recompute): AddMetaTestPoints changes test_points (clamped 0-65535); RaiseClassPeakForMetaTest raises the
    // Primary's or the Secondary's peak_level (never lowers it; capped at the class's max level) and refreshes the spell gate;
    // RecomputeMetaPointsNow works out the live copy at once (a rise is announced only with announce, or when a level change was waiting to be), or
    // marks it for the next update while the character is loading, reloading or out of the world (then false).  The player's own thread, or the world thread while the maps are idle
    void MarkMetaPointsDirty(bool announce);
    void GetMetaPoints(MWMetaCombo const& combo, MWMetaPoints& points) const;
    [[nodiscard]] char const* GetMetaWriteBlock() const { return GetSaveBlockReason(); }
    void AddMetaTestPoints(int32 delta, uint16& oldPoints, uint16& newPoints);
    // T1290 (.mwmeta source <id> clear, a test tool): takes a paid source back, in memory and in its row; false when it was not paid.  The next check
    // (this character's next update) pays it again while its milestone holds and MW.Meta.SourcePoints is 1
    bool ClearMetaSource(uint16 source);
    bool RaiseClassPeakForMetaTest(uint8 slot, uint8 level, uint8& oldPeak, std::string& refusal);
    bool RecomputeMetaPointsNow(bool announce, uint16& oldEarned, uint16& newEarned);
    // 30-M2b-core (spec 3.6, 4.4, 8.4; PlayerMeta.cpp): the apply engine, every edit of the live layout (the current pair's active spec).  Each returns a
    // MWMetaResult (also kept as the state's lastResult) and, in detail, why; seq and gridVersion are what the edit was staged against (stateSeq, the
    // grid's version).  ApplyMetaSet (op 0): the resulting set (held - removes + adds) is checked whole (connected to a start, affordable, every
    // exclusive group within max_held), then committed at once, or nothing changes.  ResetMetaLayout (op 1): every held node refunded, the starts
    // kept.  StartMetaSpecSwitch (op 2): the live copy's other spec, after a timer or a spell's cast; cancelled by a move, combat, death, a class
    // switch starting, logout, or CancelMetaSpecSwitch (op 3, true when one was running).  SetMetaSpecNow: .mwmeta spec, at once, no cast, no checks
    // but a live copy (changed: the spec flipped).  who: for the log (a GM's name, "op 0").  The player's own (map) thread, or the world thread while the maps are idle
    // META-35 (D1829): spec, the live copy's spec the edit is aimed at (0x56D version 4's targetSpec): 0 the active one; the other one is checked
    // and written the same way, and leaves the vector, the 0x57C summary and the state's held list (the active spec's) alone
    uint8 ApplyMetaSet(std::vector<uint16> const& adds, std::vector<uint16> const& removes, uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail,
        uint8 spec = 0);
    uint8 ResetMetaLayout(uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail, uint8 spec = 0);
    uint8 StartMetaSpecSwitch(uint8 spec, uint32 seq, uint32 gridVersion, std::string const& who, std::string& detail);
    bool CancelMetaSpecSwitch(char const* why, bool interruptCast = true);
    bool SetMetaSpecNow(uint8 spec, std::string const& who, std::string& detail, bool& changed);
    [[nodiscard]] bool IsMetaSpecSwitching() const;
    [[nodiscard]] uint32 GetMetaSpecSwitchMsLeft() const;
    void OnMetaSpecSwitchCastLanded(uint32 spellId);   // Spell::cast, through OnClassSwitchCastLanded (the map thread)
    // T1192 (.mwmeta resetall; the world thread, maps idle): every layout of every copy emptied, no gate and no rate stamp; marks only (the next
    // update writes, recomputes and sends).  False, nothing changed: no state loaded, or nothing held.  The out values: held nodes and layouts freed
    bool ResetAllMetaLayoutsByGM(std::string const& who, uint32& nodesFreed, uint32& layoutsEmptied);
    // 30-M3a-core (spec 6.2, 10.1, 10.3; plan Part A "M3a-core", B2, B3; PlayerMeta.cpp): the Meta bonus vector, one total per stat id (percent or
    // points as spec 6.1 says; 5 means +5%), worked out from the live layout: the effects of the two roles' start nodes (MQ21) and of the held nodes
    // of the live pair's active spec, world tags filtered (spec 6.5), out-of-combat effects (flag 1) left out while in combat, each total clamped by
    // its mw_meta_cap row (none: no clamp), then every total times MW.Meta.PvPScale on a battleground or arena map.  All 0 while Meta Progression
    // is off, the roles are unset or there is no live pair, so every read site is then exactly the stock code.  GetMetaBonus: the total (modules
    // read it too; 0 for an id past the vector).  GetMetaReadBonus: the same, but 0 while a game form is on when formSkips (the core sites inside
    // math a form's engine replaces: 3, 4, 5, 6, 7, 8, 9, 41, 42; the form's module owns that number then, spec risk 2).  GetMetaFactor: a read
    // site's one factor, 1 + total / 100, never below 0 (D1345).  30-M3b-core: 128 slots (MWMeta.h's register).  IsMetaStatLiveHere: the engine
    // playing now (the game form's world, else WoW and EQ's core) is in the stat's world set (the registry); site 1 reads a slot only then (1 and
    // 32 outside the Ragnarok and City of Heroes forms, 33 in the City of Heroes form; C3b); the state's inert flag is its opposite.
    // IsMetaSystemCast: the class switch's or the Meta spec switch's own cast, which 9 and 46 never touch (review Q4; stat 18 owns that cast).  IsMetaStatCapped: a cap row clamped the stat's total (the state's capped flag, M4b NOTES N2).  GetMetaControllerBonus: for a
    // creature a player controls (a pet, a guardian, a charmed creature; not a vehicle, not a totem's own path), that player's total, else 0 (17,
    // 48, 49: C3).
    // RecomputeMetaBonus: works the vector out now; memoryOnly (or loading, a class switch's reload, out of the world) only stores it, else a
    // change (or one stored earlier and not yet applied) runs UpdateAllStats (with it UpdateMaxHealth and UpdateAllMaxPowers), UpdateSpeed for run
    // and swim, then OnPlayerMetaBonusChanged; true when the vector changed.  OnMetaCombatStateMaybeChanged: combat entered or left (the
    // CombatManager's state change, Unit::ClearInCombat); marks it dirty (worked out at the next update, review S1) only when an out-of-combat effect
    // is in the layout.  The player's map
    // thread, or the world thread while the maps are idle (the GM commands)
    static constexpr uint8 MW_META_BONUS_SLOTS = 128;   // MW_META_STAT_COUNT (static_assert in PlayerMeta.cpp; 30-M3b-core, T1176)
    [[nodiscard]] float GetMetaBonus(MWMetaStat stat) const { return uint8(stat) < MW_META_BONUS_SLOTS ? m_mwMetaBonus[uint8(stat)] : 0.0f; }
    [[nodiscard]] float GetMetaReadBonus(MWMetaStat stat, bool formSkips) const
    {
        return (formSkips && m_mwGameFormWorld != MW_CLASS_WORLD_NONE) ? 0.0f : GetMetaBonus(stat);
    }
    [[nodiscard]] static float GetMetaFactor(float bonus) { return bonus > -100.0f ? 1.0f + bonus / 100.0f : 0.0f; }
    [[nodiscard]] bool IsMetaStatLiveHere(uint16 stat) const;
    [[nodiscard]] bool IsMetaSystemCast(uint32 spellId) const;
    // MergedWorlds T1314 (PlayerMetaCast.cpp): the keystones 67, 70 and 74 for every engine.  HasMetaKeystone: held and the MetaMech rows are loaded.
    // GetMetaKeystoneCastFactor: 74 on a heal (spellId 0: no core spell to look up) times 70's step, asked once at the cast's start.
    // GetMetaFocusDamageFactor: 67's Damage Done.  IsMetaOwnHealBlocked, ModifyMetaOwnHeal, GetMetaOwnRegenModifier: 74's own healing above its share
    [[nodiscard]] bool HasMetaKeystone(MWMetaStat stat) const;
    [[nodiscard]] static int32 GetMetaOscillationPct(uint32* msToNext = nullptr);
    [[nodiscard]] static bool IsMetaHealingSpell(SpellInfo const* spellInfo);
    [[nodiscard]] float GetMetaKeystoneCastFactor(bool isHeal, uint32 spellId = 0) const;
    [[nodiscard]] int32 ApplyMetaKeystoneCastTime(SpellInfo const* spellInfo, int32 castTime) const;
    [[nodiscard]] float GetMetaFocusDamageFactor() const;
    [[nodiscard]] bool IsMetaOwnHealBlocked(Unit const* healer) const;
    [[nodiscard]] static uint32 ModifyMetaOwnHeal(Unit const* healer, Unit const* target, uint32 heal);
    [[nodiscard]] int32 GetMetaOwnRegenModifier(AuraType type) const;
    void FlushMetaCooldownDeltas(uint32 onlySpellId = 0);     // 30-M3b-core: stat 46's change to the client's cooldown lock, after the go (probe p46); T1249: one spell's only
    [[nodiscard]] bool IsMetaStatCapped(uint16 stat) const;
    [[nodiscard]] static float GetMetaControllerBonus(Unit const* unit, MWMetaStat stat);
    [[nodiscard]] std::array<float, MW_META_BONUS_SLOTS> const& GetMetaBonusVector() const { return m_mwMetaBonus; }
    bool RecomputeMetaBonus(char const* why, bool memoryOnly = false, bool quiet = false);   // quiet: a change logged at DEBUG (combat)
    void OnMetaCombatStateMaybeChanged();
    // 30-M3b-core: a game form started or ended (BeginGameForm, EndGameForm): the numbers that depend on the form are worked out again at the next
    // update in the world (bonusFormRefresh; only with a vector that is not all 0)
    void OnMetaGameFormChanged();
    // 30-M4 (spec 8.1-8.4; PlayerMeta.cpp, Handlers\MetaHandler.cpp): the wire.  IsMetaEditable: Meta on, the state loaded, in the world, the roles
    // set, a live pair and a start node for its roles (state flag 1 and 0x57C's metaFlags 1; combat, death and the map are left to the op, which
    // answers 4).  BuildMetaStatePacket: SMSG_MW_META_STATE version 3 (with no state loaded: zeros and lastResult 12); 30-M4b: the echo block at
    // its end carries echoApplyId, echoResult, echoStateSeq when the state answers a 0x56D (echoApplyId 0: all three 0).  SendMetaState: built and
    // sent now (clears the pending send).  MarkMetaStateDirty: sent at the next update in the world (_FlushMetaState).  MarkMetaStateOwed: the
    // outcome of a 0x56D the throttle did not read (8) or could not read (13), kept as lastResult, the state sent at the next update (30-M4b: with
    // the echo given, when not 0, carried by the next state sent).
    // BuildMetaViewPacket: SMSG_MW_META_GRID part 3, a read-only layout of a copy this character has (false: none, or a spec other than 1 or 2)
    [[nodiscard]] bool IsMetaEditable() const;
    void BuildMetaStatePacket(WorldPacket& data, uint32 echoApplyId = 0, uint8 echoResult = 0, uint32 echoStateSeq = 0) const;
    void SendMetaState(char const* why, uint32 echoApplyId = 0, uint8 echoResult = 0, uint32 echoStateSeq = 0);
    void MarkMetaStateDirty();
    void MarkMetaStateOwed(uint8 lastResult, uint32 echoApplyId = 0, uint32 echoStateSeq = 0);
    [[nodiscard]] bool BuildMetaViewPacket(MWMetaCombo const& combo, uint8 spec, WorldPacket& data) const;
    [[nodiscard]] bool HasClassMatrixAttributes() const;
    [[nodiscard]] uint32 GetClassClosedReasons(MWClassId cls) const;
    [[nodiscard]] bool IsClassOpen(MWClassId cls) const { return GetClassClosedReasons(cls) == 0; }
    [[nodiscard]] bool HasClassMatrixAttributes(MWClassSwitchRequest const& request) const;
    [[nodiscard]] uint32 GetClassClosedReasons(MWClassId cls, MWClassSwitchRequest const& request) const;
    // Stage 2c (D44): a class the character holds a record of is dormant while its roles and alignment are all set and the class is not open to
    // it.  Derived, never stored.  A dormant class is left out of the player's listings and rules and every row of it stays as it is, except its
    // equipment set, which is mailed once a change of roles or alignment is final (stage 8 chunk 8.6, MailClassEquipment); GM tools show it marked.  The Bonus is derived from the Primary and never put to the matrix (D43), so a dormant class can be the active Bonus
    [[nodiscard]] bool IsClassRecordDormant(MWClassRecordRow const& row) const;
    void SendClassSet();
    // MW-DEV 21.1 (research 21 3.1-3.3, D902-D904): the currency list SMSG_MW_CURRENCIES 0x558 (PlayerCurrencies.cpp, MWCurrencies.h).  A module
    // whose amount changes outside the money field calls MarkCurrenciesChanged; the list is built and sent at the player's next Update, only when its
    // bytes differ from the last sent.  MarkCurrenciesChanged sets a flag only (any thread); the build and the send run on the player's map thread
    void MarkCurrenciesChanged() { m_mwCurrenciesDirty = true; }
    // Azeroth's gold first, then each module's entries (PlayerScript::OnPlayerCollectWorldCurrencies), at most MW_CURRENCIES_MAX
    void BuildCurrencies(std::vector<MWCurrencyEntry>& entries);
    void SendCurrenciesIfChanged();
    [[nodiscard]] bool AreCurrenciesMarked() const { return m_mwCurrenciesDirty || m_mwCurrenciesDue; }
    [[nodiscard]] uint32 GetCurrenciesSentCount() const { return m_mwCurrenciesSentCount; }
    [[nodiscard]] std::vector<uint8> const& GetCurrenciesLastSent() const { return m_mwCurrenciesLastSent; }
    // Stage 10 chunk 10.7: SMSG_MW_CLASS_LIST with the place the character stands on (the world and plane of its map), when it was not sent since the
    // login or the place changed since (SendInitialPacketsBeforeAddToMap: a login and every far teleport), or always with force.  The player's own thread
    void SendClassList(bool force);
    void UpdateClassSetLevels(); // The character's level changed (Unit::SetLevel): the slots' levels follow, and the client is told

    // MergedWorlds class system, levels per class (PlayerClassSet.cpp; DESIGN.md 4.4, appendix B.5; stage 3b-1).  A slot's real level is its
    // class's own (the Primary's: the character's own level; a Secondary's: its record's; the Bonus: the Primary's) and its effective level what
    // it plays at (the Secondary: min(its own, the Primary's)).  0 for an empty slot.  The real XP of the Primary is PLAYER_XP, of a Secondary
    // its record's.  A class's record (any class the character has held) by (world, class key); null if it has none
    [[nodiscard]] uint8 GetClassRealLevel(uint8 slot) const;
    [[nodiscard]] uint32 GetClassRealXP(uint8 slot) const;
    [[nodiscard]] uint8 GetClassEffectiveLevel(uint8 slot) const;
    [[nodiscard]] MWClassRecordRow const* GetClassRecord(uint8 world, uint32 key) const;
    // Stage 3b-2 (MWDevNotes research 14), the world max level clamp of the Primary (PlayerClassSet.cpp).  On a map of a world whose play max
    // (MWClassMgr::GetWorldPlayMaxLevel) is below the Primary's real level the unit's level (GetLevel()) is that play max: the character plays as
    // if it were that level, the Secondary and the Bonus follow down.  While it is on, the real level is GetClassRealLevel(MW_CLASS_SLOT_PRIMARY)
    // and nothing may take GetLevel() as the real level: a real level change goes through GiveLevel (which lifts the clamp first) or calls
    // LiftWorldLevelClamp before its own SetLevel.  Applied by the character's first update on a map (never at the arrival, where the game identity
    // forms read the level), lifted before a teleport to a map of another world, at a class switch, at GiveLevel and at logout; never applied,
    // lifted or cleared while a game identity form is on.  GetUnclampedLevel: GetLevel() unless the clamp is on, then the real level.
    // GetLevelForMap: the level the character would have on that map (unclamped: GetLevel(), as before).  LiftWorldLevelClamp: the real level put
    // back on the unit now (announce: the player is told), the next update works the clamp out again
    [[nodiscard]] bool IsWorldLevelClamped() const { return m_mwClassSet.worldClampLevel != 0; }
    [[nodiscard]] uint8 GetUnclampedLevel() const { return IsWorldLevelClamped() ? m_mwClassSet.ownLevel : GetLevel(); }
    [[nodiscard]] uint8 GetLevelForMap(uint32 mapId) const;
    void RequestWorldLevelClampCheck() { m_mwWorldClampCheck = true; if (m_mwHasOutsideItem) m_mwOutsideLevelCheck = true; }
    void LiftWorldLevelClamp(bool announce = false);
    // The highest level a class's own level can reach: its world's mw_world.max_level (and its mw_class.max_level), never above the configured
    // max player level.  Stage 10 chunk 10.1: for a class whose world owns its progress the world's and the class's only (the server's max is the
    // cap of the stock curve, not of Ragnarok's 99)
    [[nodiscard]] static uint8 GetClassMaxLevel(MWClassId cls);
    // The level a class the character has never had starts at: the configured start level, the heroic one when cls is the Death Knight (stage 4,
    // step 0c: by the class being taken on, never by the class byte).  Stage 10 chunk 10.1: 1 for a class whose world owns its progress (a Novice,
    // a level 1 hero)
    [[nodiscard]] static uint8 GetNewClassStartLevel(MWClassId cls);
    // Experience for the Secondary's own record (stage 3b-1; until 37-E4 retires mod-everquest's pool, its spend and, once the gate is on, research
    // 37's share through AwardBodyExperience).  Raises the record's xp and level on the stock curve (ObjectMgr::GetXPForLevel), stopping at
    // GetClassMaxLevel; the normal save writes it.  Never touches the character's level, PLAYER_XP, stats or talents.  Sends the class set, and on a
    // level change tells the class's world handler (OnClassLevelChanged).  perAward (37-E2, PLAN 3.10/Q4; only AwardBodyExperience passes it): an
    // experience-only change (no level moved) marks the Progression summary dirty and logs DEBUG, with no class-set send and no level seam; a level
    // change runs the full seam as before.  Returns the experience it took (less than xp at the max level; 0 with no Secondary).  The player's map
    // thread, or a command
    uint32 GiveClassXP(uint8 slot, uint32 xp, bool perAward = false);
    // feed50 (Lane CoH's Live pool spend; the design's atomicity flag): appends the slot's class record row (class, level, experience, flags, peak
    // level: CHAR_UPS_MW_CHARACTER_CLASS_PROGRESS, an upsert) to trans, so a module that moved a stock-curve Secondary's record (GiveClassXP) can
    // commit the record in the same transaction as its own rows (mod-everquest's lowered pool), instead of waiting for the character's save.
    // SetClassProgress refuses a stock class (the one-writer rule), so this is the stock Secondary's way.  Memory is not changed; the character's
    // next save writes level, xp and peak again.  Only MW_CLASS_SLOT_SECONDARY, with the set loaded, the slot seated, a class whose world does NOT
    // own its progress (an owned class: SetClassProgress with trans), no class switch pending and its record in memory; false (nothing appended,
    // DEBUG) otherwise.  A record the database does not hold yet (made in memory since the last save) is inserted here with only these columns,
    // and the save's upsert (CHAR_UPS_MW_CHARACTER_CLASS_LEVEL) then updates only class, level, xp and peak, so its other columns (rest, health,
    // powers, talents) keep their defaults: call it for a Secondary whose row is saved (one loaded at login is).  The player's own thread
    bool AppendClassRecordSave(uint8 slot, CharacterDatabaseTransaction trans);
    // MergedWorlds research 37 (37-E2; MWExperience.h, PlayerClassSet.cpp), retuned by feed50: THE entry for experience a body earned.  Behind
    // the gate (MWExperience::AreSharesOn) it feeds the seated Secondary SecondaryShare percent (50) of award.amount and, for a class whose world
    // owns its progress, of award.jobAmount, when the award's world and the class's are one game (MWExperience::IsSameGame: Azeroth and Norrath
    // count as one).  A flat percent: no conversion, no level scaling.  Stock curve: GiveClassXP (capped at MaxLevelsPerAward of the bar) and, at
    // its top, OnPlayerGiveXPToProgression with the slot (EverQuest AA; a WoW Secondary at its top takes nothing); an owned class: its handler's
    // CreditClassExperience (the module caps).  While the Primary is at its top it hands the Bonus the award's raw amount through
    // OnPlayerGiveXPToProgression with MW_CLASS_SLOT_BONUS (the module applies its own share, D1999/T920 Q2), only on an award the Primary takes
    // (T954; O-315 answered T957: a quest at the max or an area discovered at the max that a seated class can use, HasUsableExperienceAtMax,
    // counts as one), only from the same game, and never while the world clamp holds the Primary (T953).  The Bonus gets no feed of its own.
    // Returns what the Primary takes: award.amount (clamped to uint32) when award.primaryTakes, else 0; ALWAYS that, gate on or off, guard or not.
    // Never raises the Primary's level.  Not re-entrant: a nested call is logged and gives no share.  The player's map thread (or the world
    // thread, as GiveXP's callers).  primaryTakes true means the Primary is paid as experience in its own system (T961: modules pass true for
    // RO/CoH kills and quests paid as experience, false only for money); stock callers (Player::GiveXP, and the exploration branch at the max
    // while HasUsableExperienceAtMax) pass world MW_WORLD_AZEROTH; a module passes false only for an award paid in money
    uint32 AwardBodyExperience(MWXPAward const& award);
    // MergedWorlds research 37 (37-E2; owner question O-315 answered T957, design T958): at the server's max, can a seated class still use
    // experience, so a quest pays it (and not the max-level gold) and an area discovered at the max lets the Bonus earn?  False unless
    // MWExperience::AreSharesOn (no hook is asked while the gate is shut); then OnPlayerCanUseExperienceAtMax (mod-everquest answers in 37-E4: a seated
    // EverQuest Secondary or Bonus below its level top, or at it and not at its AA top).  A pure query.  The callers ask it only for the max-level
    // reason: the world clamp, an owned Primary and a module's money rule still pay gold (+ the Secondary's share)
    [[nodiscard]] bool HasUsableExperienceAtMax() const;
    // The Primary's talent hold level (MWClassSet::talentHoldLevel; TODO T29).  The setter keeps it in memory for the record's save; while the
    // character loads (a module's OnPlayerLoadFromDB) it is written with mw_character at the end of the load
    [[nodiscard]] uint8 GetClassTalentHoldLevel() const { return m_mwClassSet.talentHoldLevel; }
    void SetClassTalentHoldLevel(uint8 level);
    // Sets MWCharacterFlags bits on mw_character (written at once in the world, at the end of the load while loading)
    void AddClassSetFlags(uint32 flags);
    // Stage 6 chunk 6.1 (D107): a GM's setter of the Secondary's own level (.mwclass level secondary).  The record takes the level with no experience
    // in it (as the stock .character level leaves PLAYER_XP 0), and the same seam as GiveClassXP follows (the slots' levels worked out again, a WoW
    // Secondary's powers, held talents, glyph sockets and builds message, the class set sent, the world handler's OnClassLevelChanged).  The level
    // must be 1 to GetClassMaxLevel; false with refusal set otherwise or with no Secondary.  Nothing is written now: the next save writes the record.
    // The Primary's level is not set here (.mwclass level primary goes through the stock GiveLevel).  The player's map thread, or a command
    bool SetClassRealLevel(uint8 slot, uint8 level, std::string* refusal = nullptr);

    // MW-DEV 66c (66e design Rev 2 M1): why SaveToDB would refuse to write this character now, nullptr when it would not: the three refusals of
    // SaveToDB (PlayerStorage.cpp), in its order: a swapped profile never taken on, 8c1's logout without the save, .mwinv nosave.  Lane Two's
    // 30-M2a-2 GetMetaWriteBlock, generalized and renamed (that name stays as a wrapper).  Every write of player state outside SaveToDB asks it
    // first (the Meta writes, the appearance learns and the first-login pass).  Like GetMetaWriteBlock it does not ask SaveToDB's "!create"
    [[nodiscard]] char const* GetSaveBlockReason() const;

    // MW-DEV 66c, core transmog: learning (MWDevNotes research 20 Revision 1 T.3, D800-D803; 66e design Rev 2 sections 2, 3 and 5.3;
    // PlayerAppearance.cpp).  Learned appearances are the character's, stored by item entry (E3); the look index answers "already have this look"
    // (E5, E6).  The player's own thread (its map thread; the world thread while it is in no map or the maps are idle)
    //
    // LearnAppearance: learns itemEntry (false: already known by entry, no look in any world, a source that is not an own learn's, or the learned set
    // not loaded: a character being created).  The row is written at once by its own async insert unless GetSaveBlockReason blocks; then it waits in
    // memory for the next allowed save (M1).  announce: the chat line (D710) and SMSG_MW_TRANSMOG_LEARNED (0x556), only while in the world and not
    // loading.  66c2 (O-328): an entry held as source 8 (the account import) is relabeled to source instead, learned_at kept, written the same way,
    // never announced, and the answer is false
    bool LearnAppearance(uint32 itemEntry, uint8 source, bool announce);
    // D801: beside each SetBinding(true) on the player's own item, at every store and equip, and where a loot-trade or refund window ends with the
    // item kept.  Learns the item (source BOUND, announced) when it is the player's, untradable (soulbound, account-bound, or its world's handler's
    // IsUntradable) and neither loot-tradeable nor refundable; else nothing.  Silent and skipped while the player loads (the first-login pass has
    // those items).  While a hold is on (HoldBoundAppearanceLearns) the item is only noted and judged at the release
    void LearnBoundAppearance(Item* item);
    // D801's delay where the core binds an item first and sets its loot-trade or refund flag after (StoreNewItem, the vendor's purchase): used only
    // through the scoped MWBoundLearnHold (MWAppearance.h), so every hold is released.  Inside it LearnBoundAppearance notes the item's guid; at the
    // last release each noted item is found again by guid (_FindOwnItemForAppearance) and judged against its flags as they are then.  Nested holds count
    void HoldBoundAppearanceLearns() { ++m_mwBoundLearnHold; }
    void ReleaseBoundAppearanceLearns();
    [[nodiscard]] bool HasLearnedAppearance(uint32 itemEntry) const;                         // by entry
    [[nodiscard]] bool HasLearnedLook(uint8 world, uint8 slot, uint32 lookKey) const;        // by look (E5, E6)
    [[nodiscard]] bool TeachesNewLook(ItemTemplate const* proto) const;                      // E6: some world's slot the item draws in has no learned look
    // MW-DEV 66d (research 20 T.4 as amended by 66e design E6, E10, E11; PLAN-66d D1-D9): the Collect slot's consume of the item at (bag, slot), whose
    // guid must be itemGuid.  Every test first (one chat line and refusal set on the first that fails; nothing changed).  A bound item not learned is
    // learned in place and kept (source BOUND, D1); an unbound one is consumed: one of it destroyed and its learned row (source CONSUMED) written in
    // ONE characters transaction with the inventory, then the chat line and 0x556.  The player's own thread (0x557 is PROCESS_INPLACE; the GM command)
    bool ConsumeAppearanceItem(uint8 bag, uint8 slot, ObjectGuid itemGuid, std::string* refusal);
    [[nodiscard]] uint32 GetLearnedAppearanceCount() const { return uint32(m_mwLearnedAppearances.size()); }
    [[nodiscard]] std::unordered_map<uint32, MWLearnedAppearance> const& GetLearnedAppearances() const { return m_mwLearnedAppearances; }
    [[nodiscard]] bool AreAppearancesBuilt() const { return m_mwClassSet.loaded && (m_mwClassSet.flags & MW_CHARACTER_FLAG_APPEARANCES_BUILT) != 0; }
    // GM .appearance reset: forgets every learned appearance (memory and rows, at once); withPass also clears the 0x80 marker, so the first-login pass
    // runs again at the next login.  Refused (false, refusal set) when GetSaveBlockReason blocks.  The world thread while the maps are idle
    bool ResetLearnedAppearances(bool withPass, std::string& refusal);

    // MW-DEV 66e-1, core transmog: the applied looks and the shown identity (66e design Rev 2 + 2a sections 5.3-5.5, 6.1, 7.1-7.3; PLAN-66e1 D1-D6 with
    // Lane Core's ADD 1-3; PlayerAppearance.cpp).  slot is an EQUIPMENT_SLOT_* in every world (E8).  The player's own thread unless said
    //
    // A world's applied row of slot (66g A4): unset out of range.  Also safe from the world thread while no map updates
    [[nodiscard]] MWAppliedLook GetAppliedLook(uint8 world, uint8 slot) const;
    [[nodiscard]] uint32 GetAppearanceItem(uint8 world, uint8 slot) const;                    // the applied item, 0 when none or hidden
    // What world's slot shows now, for a module that draws from templates (mod-everquest's mirror): the applied template, else the worn item's, else
    // nullptr; hidden true when the slot is hidden (then nullptr).  A weapon slot never shows a look with nothing worn (D805)
    [[nodiscard]] ItemTemplate const* GetShownLookTemplate(uint8 world, uint8 slot, bool* hidden = nullptr) const;
    [[nodiscard]] uint32 GetCoveredLookSlots(uint8 world) const;                             // the OR of GetCoveredSlotMask over world's applied rows
    // E18, all or nothing (0x553, the GM tool; 0x555 in 66e-2): every change validated first (5.5); on a refusal nothing changes, the player gets one chat
    // line, refusal gets "<fixed why>[: detail]" and the log one INFO line with the fixed reason first.  On success: memory (written by the next save),
    // the visible fields when world is the field world (else the D1.2 mark), the world handler's OnAppliedLooksChanged once with the changed slots
    // (E17), then 0x550.  Never during the login load
    bool ApplyLooks(uint8 world, std::vector<MWLookChange> const& changes, uint8 cause, std::string* refusal);
    // MW-DEV 66e-2 outfits (66e design 7.2 E21, D707; PLAN-66e2 D4-D6), the player's own thread.  Each refusal as ApplyLooks': one chat line (none for
    // cause GM: the command answers), refusal "<fixed why>[: detail]", one INFO line reason first.  SaveOutfit: index MW_OUTFIT_INDEX_FIRST_FREE takes
    // the lowest free index; an existing index is replaced (a rename); slots validated as an apply (E18), CLEAR slots not stored; savedIndex gets the
    // index; 0x550 after.  The change hook is not called (no applied look changes).  UseOutfit: source MW_OUTFIT_SOURCE_ACTION for a world that is
    // not the shown one is refused; else ApplyLooks(world, every slot of the world, cause outfit): named slots set or hidden, the rest cleared, a named
    // slot whose item is no longer learned left as it is (one INFO line per use counting them)
    [[nodiscard]] std::vector<MWOutfit> const& GetOutfits() const { return m_mwOutfits; }
    [[nodiscard]] MWOutfit const* FindOutfit(uint8 world, uint8 index) const;
    bool SaveOutfit(uint8 world, uint8 index, std::string const& name, uint32 icon, std::vector<MWLookChange> const& slots, uint8 cause,
        std::string* refusal, uint8* savedIndex = nullptr);
    bool DeleteOutfit(uint8 world, uint8 index, uint8 cause, std::string* refusal);
    bool UseOutfit(uint8 world, uint8 index, uint8 source, uint8 cause, std::string* refusal);
    // MW-DEV 66e-2 the list (0x551/0x552; 66e design 7.2, E7, E20; PLAN-66e2 D7): one page of world's slot, folded by look key; the status of up to
    // MW_TRANSMOG_STATUS_MAX items
    void SendTransmogListPage(uint8 world, uint8 slot, uint16 offset, uint8 count, uint8 sort, std::string const& search);
    void SendTransmogItemStatus(std::vector<uint32> const& items);
    // E12 (7.1): the world whose identity the character shows now (Azeroth 0, Midgard 1, Primal Earth 2, Norrath 5): set by the module that decides
    // the look (mod-rowow's RefreshWorldIdentityLook, 66g) and reporting the look that is ON (Rev 2 S1).  Memory only, never saved: Azeroth from the
    // load until a module sets it.  A no-op when unchanged.  When the field world (GetLookFieldWorld) changes: the 19 visible slots are rewritten,
    // all 38 fields are marked for every viewer (ADD 1) and the values update cache is dropped; the change hook is not called (5.4).  A world >=
    // MAX_MW_WORLDS: one error line, nothing set.  The thread that runs the player, the arrival before AddToMap included
    void SetShownIdentityWorld(uint8 world);
    [[nodiscard]] uint8 GetShownIdentityWorld() const { return m_mwShownIdentityWorld; }
    // E13 (Rev 1, Rev 2 S1/S2): the world whose looks the visible fields carry: the shown world when it has a handler; MW_LOOK_FIELD_WORLD_NONE (the
    // worn items, no look) while Primal Earth is shown (D711, Lane Core's ruling); else Azeroth
    [[nodiscard]] uint8 GetLookFieldWorld() const;
    // The fields are patchable (the field world is not Azeroth and not NONE): only then can a viewer be given another world's look (Rev 2a), so
    // only then does a create carry all 38 fields (D1.1) and are fields marked for the viewers (D1.2)
    [[nodiscard]] bool HasViewerPatchableLookFields() const;
    // Rev 1 (T2, T4): the entry and the two enchants slot WOULD carry in the visible fields if world were the field world (E16's steps), changing
    // nothing.  For the per-viewer look (Rev 2a) and the world-0 list look (E14).  The player's map thread, the values-update build included
    void GetWorldLookEntry(uint8 world, uint8 slot, uint32& entry, uint16& permEnchant, uint16& tempEnchant) const;
    // E16: SetVisibleItemSlot again for the slots of slotMask (the worn item of each)
    void RefreshVisibleLooks(uint32 slotMask = MW_APPEARANCE_ALL_SLOTS);
    // PLAN-66e1 D1.2 and ADD 2 (public): marks both visible fields of each slot of slotMask changed, so the next values update carries them to every
    // viewer even when the stored value did not change, and each viewer's look (Rev 2a: GetViewerLookWorld) is worked out again.  The core calls it
    // where a viewer's answer world may have moved without the stored field (an apply in another world, an equip or enchant, while the field world is
    // patchable: not Azeroth, not none) and on every field-world change.  A module whose GetViewerLookWorld answer depends on anything but the wearer's visibility and the
    // viewer's login-fixed facts calls it on the wearer (all slots) when that input changes.  The player's thread
    void MarkLookFieldsForViewers(uint32 slotMask = MW_APPEARANCE_ALL_SLOTS);
    // Rev 2a: in the values update built for viewer (its own copy, never the cached buffer), while this player's fields are patchable (HasViewerPatchableLookFields): asks
    // ScriptMgr::GetViewerLookWorld once (lowest answer wins) and, when that differs from the field world, writes GetWorldLookEntry(answer, ...) into
    // every visible-item field the update carries.  Called by Unit::PatchValuesUpdate before the modules' OnPatchValuesUpdate.  The wearer's map thread
    void PatchViewerLookFields(ByteBuffer& valuesUpdateBuf, BuildValuesCachePosPointers const& posPointers, Player* viewer) const;
    // 0x550 (7.2), why: "login", "apply" or "resync" for its INFO line.  Sent at login (once per session: not again at a far teleport, the client keeps
    // its Lua state) and after an accepted, dropped or refused request; round 35 (66h-Q1, Q2): also through the resync window after a change of the
    // shown world and after a first-login appearance pass that learned anything; round 36 (66i-Q1): version 2 adds the worn rows after the outfits,
    // and a worn change on a look slot owes one through the same window (why "worn", NoteWornLookChange)
    void SendTransmogState(char const* why);
    // E23, Rev 2 S3: a dropped or refused 0x553 resyncs the client with at most one 0x550 per 250 ms window (now, or when the window ends)
    void RequestTransmogStateResync();
    // Lane Core M1: a login to a character still in the world (HandlePlayerLoginToCharInWorld) starts a client with no transmog state, so its login
    // 0x550 is sent again: the "sent this session" mark is forgotten, as ForgetSentSpellMods does for the spell modifier tables
    void ForgetSentTransmogState() { m_mwTransmogStateSentMS = 0; m_mwTransmogResyncPending = false; m_mwTransmogResyncWhy = "resync"; }
    void UpdateTransmogStateResync();                                                        // Player::Update: the window-end resend
    // MW-DEV 66i-Q1 (round 36): SetVisibleItemSlot's note that a look slot's worn item may have changed.  When a world other than Azeroth has a handler
    // whose slot mask holds the slot and the worn entry differs from the one the last 0x550 carried, one 0x550 is owed through the resync window,
    // with why "worn" (unless a resync was already owed).  Nothing before the login 0x550.  Memory only
    void NoteWornLookChange(uint8 slot, Item const* worn);
    // PLAN-66e1 D5 (rig only, .appearance viewerworld): this player as a VIEWER answers GetViewerLookWorld with world (MAX_MW_WORLDS: off).  Read in
    // other players' values builds on the same map; written by the GM command while the maps are idle.  Takes effect for updates built after it
    void SetSelfTestViewerLookWorld(uint8 world) { m_mwSelfTestViewerLookWorld = world; }
    [[nodiscard]] uint8 GetSelfTestViewerLookWorld() const { return m_mwSelfTestViewerLookWorld; }
    // D803: at the end of the login load, when the 0x80 marker is not set: asks the database for the bound items the character owns and its parked
    // classes' rewarded quests (one async query); the answer runs the pass (_RunFirstLoginAppearancePass)
    void StartFirstLoginAppearancePass();

    // MergedWorlds class system, stage 6 chunk 6.1 (MWDevNotes research 11 sections 3.3, 3.4 and 3.10; PlayerClassSet.cpp): spells learned once for
    // the character.  The learned record (mw_character_learned_spell) is loaded at login, saved in the character's save and deleted with it; in
    // chunk 6.1 nothing writes a row, so it is empty for everyone and HasLearnedClassSpell answers false.  The player's own thread
    //
    // Whether a gated spell is in the learned record (learned at all, whatever its state)
    [[nodiscard]] bool HasLearnedClassSpell(uint32 spellId) const;
    [[nodiscard]] std::unordered_map<uint32, MWLearnedClassSpell> const& GetLearnedClassSpells() const { return m_mwLearnedSpells; }
    // The level a slot's class is judged at by the gate (research 11 section 3.10 with the owner's W1: once a spell is unlocked for a class it stays
    // unlocked for that class, so a class never loses a spell because its OWN level went down): a class's own level for the gate is the highest of
    // its level, its record's peak_level and its talent hold level; the Primary is judged at its own; the Secondary at the lower of its own and the
    // Primary's gate level (a class HELD by the Primary counts by the level it plays at); the Bonus at the Primary's.  0 for an empty slot
    [[nodiscard]] uint8 GetClassSpellGateLevel(uint8 slot) const;
    // The state a spell has, or would have once learned, for the active classes at their gate levels (NOT_GATED for a spell that is not gated).
    // Read only: chunk 6.1 asks it only for the GM commands
    [[nodiscard]] MWClassSpellStateInfo GetClassSpellState(uint32 spellId) const;

    // Stage 6 chunk 6.2 (research 11 sections 3.3 to 3.7 and 3.9; the owner's W1, W2, W4, W5, W6, W11, W13; the coordinator's points 1 to 5): the
    // gate on for Norrath.  A gated spell is learned through the learned record; it is in the spell map, as a TEMPORARY entry the save never writes,
    // only while an active class has reached its level for it (unlocked), and kept out while none has (locked) or while no active class has a level
    // row for it at all (dormant).  The player's own thread (its map thread, the login on the world thread, the class switch's reload).
    //
    // Whether the gate works for this character now: its class set is loaded, its take-over is done (or being done by this load), and a take-over
    // that did not commit has not switched it off for this session
    [[nodiscard]] bool IsClassSpellGateOn() const;
    // Whether an active class has a level row for the spell (else a learned gated spell is dormant; before chunk 6.5b a learn of it went the stock
    // way, the fourth case of research 11 section 3.3, which D225 ended: the take-over's count reads it)
    [[nodiscard]] bool HasActiveClassSpellRow(uint32 spellId) const;
    // Works out every learned spell's state for the active classes at their gate levels and makes the spell map follow: a live row of a gated
    // spell that an active class has a row for is taken into the record (adopted); an unlocked spell missing from the map is added (quietly in
    // the world, with one chat line, W11); a learned spell in the map that is no longer unlocked is taken out (_LockClassSpell: only the
    // first-login Secondary setter can do that in the world, the coordinator's point 1a).  In the world, when anything changed, the client gets
    // SMSG_MW_CLASS_SPELLS and the modules OnPlayerClassSpellsChanged.  At a load (the login, the switch's reload) silent.  True when it changed
    // anything
    bool UpdateClassSpells();
    // The level, the class set or the record changed in the world: UpdateClassSpells runs at the next safe point (the end of GiveLevel, of the
    // Secondary's level seam, of a class set change, of a learn, or the start of the next update)
    void MarkClassSpellsChanged() { m_mwClassSpellsDirty = true; }
    void ProcessClassSpellsChange();
    // SMSG_MW_CLASS_SPELLS (0x541): the learned record's spells that are not dormant, with their level rows, and the abilities to come.  force: the
    // login and the switch send it whatever was sent before; otherwise only when it differs from the last one sent.  MW-DEV stage 10 chunk 10.5 (TODO
    // T108 e): while a game form is on (GetGameFormWorld), a locked entry is sent as a dormant one and an entry to come is left out, so the client lists
    // none of the class spells in the form's spell book; the form's start and end send it again at the next safe point
    void SendClassSpells(bool force = false);
    void BuildClassSpellsPacket(WorldPacket& data) const;

    // MW-DEV 75a (PLAN-75a Rev 1; research 23 3.10; PlayerSpellOwners.cpp): SMSG_MW_SPELL_OWNERS (0x560), for every spell the client lists, which seated
    // slots own it (1 Primary, 2 Secondary, 4 Bonus), its world and its character-wide reasons.  Sent to every character: at the login after
    // SMSG_INITIAL_SPELLS (forced), at a reconnect (forced), at a far teleport (only when it differs), at the end of a class switch after 0x540
    // (forced), and from Player::Update when marked (only when it differs, at most once per update).  Built and sent only on the player's own thread
    // (its map thread, or the world thread at the login, a reconnect and a far teleport, while the player is on no map), as 0x541 is.
    //
    // The list's entries, sorted by spellId and not capped: the spells SMSG_INITIAL_SPELLS lists (under its filter, IsInitialSpellsEntry), the
    // learned record's locked entries not in the spell map (0x541's locked spells; none in a game form), and every id a world handler put in a seated slot's inUse
    // (MWClassWorldHandler::GetSeatedAbilities); each once.  seated: when given, each slot's handler answer (the GM command).  Reads only
    // MW-DEV 75e: elsewhere, the seated classes' abilities that can't be used here, sorted by spellId, each once (the first slot's) and none that has
    // an entry; not capped
    void CollectSpellOwners(std::vector<MWSpellOwnerEntry>& entries, std::vector<MWSeatedElsewhereEntry>& elsewhere,
        std::array<MWSeatedAbilities, MAX_MW_CLASS_SLOTS>* seated = nullptr) const;
    // The v1 packet of these entries (at most MW_SPELL_OWNERS_MAX_ENTRIES, the least needed cut first) and 75e's block (the first MW_SPELL_OWNERS_MAX_ELSEWHERE); the number of
    // entries written
    static uint32 SerializeSpellOwners(std::vector<MWSpellOwnerEntry> const& entries, std::vector<MWSeatedElsewhereEntry> const& elsewhere, WorldPacket& data);
    // CollectSpellOwners and SerializeSpellOwners; the full counts (above the caps when the packet was cut).  Reads only
    uint32 BuildSpellOwnersPacket(WorldPacket& data, uint32& elsewhereCount) const;
    // FNV-1a 32 over the packet's bytes (the log line's and the GM command's hash)
    static uint32 GetSpellOwnersHash(std::vector<uint8> const& bytes);
    // force: sent whatever was sent before; otherwise only when nothing was sent yet or the bytes differ from the last ones sent.  why: the log line's
    // (login, reconnect, teleport, switch, update).  Every build clears the mark first.  The player's own thread only
    void SendSpellOwners(bool force, char const* why);
    // Asks for a rebuild at the next update (the dirty path sends only when the bytes differ).  The one call any thread may make (an atomic store)
    void MarkSpellOwnersChanged() { m_mwSpellOwnersDirty.store(true, std::memory_order_relaxed); }
    // The dirty path, from Player::Update only: in the world, not loading, not in a switch's reload, with a session; else the mark waits
    void ProcessSpellOwnersChange();
    // A reconnect: the client holds no list (the next send is compared with nothing)
    // MW-DEV T1653: a login onto the character still in the world (HandlePlayerLoginToCharInWorld).  The new client starts with no Meta state, currency
    // list, Progression summary and class pets' list, which the login and AddToWorld mark and an unchanged one is not sent again: each goes once more at
    // the next updates.  The Meta page waited for a state that never came, and its client asks for none before it has had one
    void ResendStatesToNewClient();
    void ForgetSentSpellOwners() { m_mwLastSpellOwnersPacket.clear(); m_mwSpellOwnersSent = false; }
    // For .mwclass spellowners (the world thread, the maps idle)
    [[nodiscard]] std::vector<uint8> const& GetLastSpellOwnersPacket() const { return m_mwLastSpellOwnersPacket; }
    [[nodiscard]] bool WasSpellOwnersSent() const { return m_mwSpellOwnersSent; }
    [[nodiscard]] uint32 GetSpellOwnersSendCount() const { return m_mwSpellOwnersSendCount; }
    // MW-DEV 75e: how often SendSpellOwners built the list (sent or not) and the microseconds of all builds and of the longest
    [[nodiscard]] uint32 GetSpellOwnersBuildCount() const { return m_mwSpellOwnersBuildCount; }
    [[nodiscard]] uint64 GetSpellOwnersBuildTime() const { return m_mwSpellOwnersBuildTime; }
    [[nodiscard]] uint32 GetSpellOwnersBuildTimeMax() const { return m_mwSpellOwnersBuildTimeMax; }
    [[nodiscard]] bool IsSpellOwnersDirty() const { return m_mwSpellOwnersDirty.load(std::memory_order_relaxed); }

    // MergedWorlds class switch engine (PlayerClassSwitch.cpp; DESIGN.md 5 and appendix B.3).  BeginClassSwitch checks the switch, then the
    // player casts castSpellId (0: no cast); the switch itself is carried out on the player's next update after the cast went through
    // (_UpdateClassSwitch, on the map thread), never inside the spell.  Every refusal tells the player why, and is also written to refusal when
    // given (a GM command shows it to the GM).  Called from a command (world thread, maps not updating) or the player's map thread.  One change
    // at a time: the Secondary (stage 3a-2), or from stage 4 (chunk 4.2) the Primary WoW class to another WoW class with the Secondary kept
    bool BeginClassSwitch(MWClassSwitchRequest const& request, uint32 castSpellId, std::string* refusal = nullptr);
    void CancelClassSwitch(bool interruptCast, std::string const& message);
    void OnClassSwitchCastLanded(uint32 spellId);   // Spell::cast, a cast that went through (the map thread)
    [[nodiscard]] bool IsClassSwitchPending() const { return m_mwClassSwitch.pending; }
    [[nodiscard]] MWClassSwitchRequest const& GetPendingClassSwitch() const { return m_mwClassSwitch.request; }
    // The character's state allows a switch (in the world, alive, out of combat, not in a game identity form ...); reason says why not
    // Stage 10 chunk 10.11's fix batch (research 15a section 2.4, D384): border, a border request's: the battleground, queue and dungeon finder tests are passed
    // Lane Core classset31 step D (D10): inPlace, MWClassSwitchRequest::inPlace's: "in another world's form" and "the form borrows the carried slots"
    // are passed while the form on is the one of the map stood on (IsInPlaceFormHere); a module's own set registered in the slots still refuses
    bool CanSwitchClassesNow(std::string& reason, bool border = false, bool inPlace = false) const;
    // Lane Core classset31 step D (D10): a game form is on and it is the form of the world of the map stood on
    [[nodiscard]] bool IsInPlaceFormHere() const;
    // Lane Core classset31 step D (D10): an in-place change left the form and it is to be put back (the return mark, _UpdateInPlaceFormReturn): the
    // world (MW_CLASS_WORLD_NONE: no mark).  For the GM tools and the modules' guards
    [[nodiscard]] uint8 GetInPlaceFormReturnWorld() const { return m_mwInPlaceFormWorld; }

    // MergedWorlds class system, stage 10 chunk 10.11: the border (PlayerClassSwitch.cpp, the block at its end; MWDevNotes research 15a sections 1.3, 2.3
    // to 2.5, 3.1, research 15b sections 2.1 to 2.5).  DoesClassSetFitPlace: the Primary is in the place's Primary mask and the Secondary none or in its
    // Secondary mask (mw_world_rule; a place with no rule binds nobody).  DoesClassPairFitPlace: the same for any pair.  ResolveBorderSet: the one
    // resolver, the set the character would have on that place and the step that gave it (MWBorderStep); memory only, never the database, so a packet
    // handler may ask it (GetLevelForMap); skipped: classes not to take as the Primary (the departure's pass over a class with a pre-rewrite profile
    // waiting).  GetWorldSetRow: the remembered set of a place by its setup key (MWWorlds::SetupKey: Norrath reads Azeroth's; classset31 step C),
    // nullptr when none.  The player's own thread (or the world thread while the maps are idle)
    [[nodiscard]] bool DoesClassSetFitPlace(uint8 world, uint8 plane) const;
    [[nodiscard]] static bool DoesClassPairFitPlace(MWClassId primary, MWClassId secondary, uint8 world, uint8 plane);
    // Stage 10 chunk 10.12's fix batch (review M2, S3): mapId is the destination map (the one stood on, for the arrival repair): a Primary candidate of
    // steps (a), (b) and (c) its world handler would not seat there (CanSeatClassOnMap) is passed over, the first one kept in out.seatRefused
    uint8 ResolveBorderSet(uint8 world, uint8 plane, uint32 mapId, MWBorderResolution& out, std::vector<MWClassId> const* skipped = nullptr) const;
    [[nodiscard]] MWWorldSetRow const* GetWorldSetRow(uint8 world, uint8 plane) const;

    // MergedWorlds research 18 chunk 18.3 (R.6, as cut by R3.2; D620): the identity of each world, its gender and flags (MWIdentityFlags,
    // mw_character_identity), loaded at login before the position (PlayerIdentity.cpp).  GetIdentityGender never fails: world 0, or a world with no
    // row, answers the native gender (memory only).  IsIdentitySetUp: the row's MW_IDENTITY_FLAG_SET_UP; with no row only world 0 is set up.
    // SetIdentity: memory, written by the next save (creation 18.4, the gender reset 18.20).  World 0's row follows the native gender at every save.
    // Written on the thread that owns the player (its map thread, or the world thread at login); the getters read on that thread, which includes
    // another player on the same map reading it (mod-rowow partner skills, viewers)
    [[nodiscard]] uint8 GetIdentityGender(uint8 world) const;
    [[nodiscard]] bool IsIdentitySetUp(uint8 world) const;
    [[nodiscard]] bool HasIdentityRow(uint8 world) const;
    [[nodiscard]] uint32 GetIdentityFlags(uint8 world) const;
    void SetIdentity(uint8 world, uint8 gender, uint32 flags);

    // MergedWorlds research 18 chunk 18.14 (R.7.2 D554/D555, R2.6 D604): the last position in each world (mw_character_world_position) and the
    // last world played (mw_character.last_world).  GetWorldPositionRow: nullptr when none (start at the world's start).  GetWorldPositionSub: the
    // world handler's sub-key (Primal Earth's side), 0 without one.  WriteWorldPosition: THE writer of a world's row (memory + REPLACE into trans,
    // or its own async statement without one); WriteLastWorld the same for the column.  Written by every save for the place stood on and at a
    // world change for the world left (a battleground or arena writes its entry point, under the entry point's world).  The player's own thread
    [[nodiscard]] MWWorldPositionRow const* GetWorldPositionRow(uint8 world, uint8 sub) const;
    // The newest row (updatedAt) of any of the worlds, any sub; nullptr when none.  Lane Two 18.19b1: Azeroth and Norrath share one place (O-291), so
    // a login into either takes GetNewestWorldPositionRow({0, 5}); Primal Earth's Neutral takes GetNewestWorldPositionRow({2}) (both sides)
    [[nodiscard]] MWWorldPositionRow const* GetNewestWorldPositionRow(std::initializer_list<uint8> worlds) const;
    [[nodiscard]] uint8 GetWorldPositionSub(uint8 world) const;
    void WriteWorldPosition(uint8 world, uint8 sub, WorldLocation const& loc, uint16 zone, CharacterDatabaseTransaction trans = nullptr);
    void WriteLastWorld(uint8 world, CharacterDatabaseTransaction trans = nullptr);
    // MW-DEV 18.19b (PlayerLoginIdentity.cpp, MWLoginIdentityState.h): login by world identity.  SetMWLoginWorld: the LoginQueryHolder's world,
    // before LoadFromDB (MW_LOGIN_IDENTITY_PLAIN: a plain login).  GetMWLoginIdentityWorld: the identity this login entered as (a plain
    // Azeroth/Norrath sibling login's too, O-291), MW_LOGIN_IDENTITY_PLAIN for none, and again once the login was refused, sent back to S*, or
    // left the world entered before its seat (18.19 review S5).  The player's own thread
    void SetMWLoginWorld(uint8 world) { m_mwLoginIdentity.requestedWorld = world; }
    [[nodiscard]] uint8 GetMWLoginIdentityWorld() const { return m_mwLoginIdentity.world; }
    // MW-DEV 18.19b2 (PLAN Rev 1 S8): the login ward, from the arrival of an identity login whose set does not fit yet to its seat (or the cap's
    // return).  18.19 review S6/S7: only the client's own commands are refused, at their opcode handlers (cast, use item, attack swing, pet action
    // and pet cast); server, module and GM casts never are.  RefuseWhileLoginWarded: true while warded, and tells the player why (at most every two
    // seconds).  The player's own thread
    [[nodiscard]] bool IsLoginWarded() const { return m_mwLoginWard; }
    bool RefuseWhileLoginWarded() { return m_mwLoginWard && _TellLoginWardRefusal(); }
    // Stage 10 chunk 10.12 (research 15a section 9.1 row 10.12, SHARED.md): false only while the character stands on a map whose place its set does not
    // fit (after an arrival with no departure's switch: a login, a fallback arrival, a border crossed as it was) and the arrival repair has not seated a
    // set yet.  Memory only, and one member test for a character whose set fits (the arrival repair's flag); true until the arrival's check is asked
    // (SendInitialPacketsAfterAddToMap).  While false, no experience: Player::GiveXP, Player::GiveClassXP, and mod-everquest's OnPlayerGiveXP neither
    // fills the Secondary's pool nor banks a capped anchor's.  (No form either, but BeginGameForm asks DoesClassSetFitPlace for the map itself, flag or
    // not; the Ragnarok and City of Heroes rewards are given only in their forms.)  The player's own thread (or the world thread while the maps are idle)
    [[nodiscard]] bool DoesClassSetFitHere() const;
    // The client set its player up after the last arrival (CMSG_SET_ACTIVE_MOVER, the end of its PostInitActivePlayer): the arrival repair's switch
    // waits for it, since a switch's spell list and action bars that reach a client still setting its player up make it drop, and tell the server to
    // delete, every button of a spell it does not know yet.  World thread (WorldSession::HandleSetActiveMoverOpcode, PROCESS_THREADUNSAFE: the maps idle)
    void SetBorderClientReady() { m_mwBorderClientReady = true; }
    // Stage 10 chunk 10.11's fix batch.  ShouldTellSwitchLine: a chat line of the class switch engine (SendSwitchMessage) goes out, unless a border's
    // switch (the departure's or the arrival repair's, while IsBorderChatQuiet) already told it since the border began: one line per distinct reason.
    // LeaveQueuesAfterBorder (D384, research 15a sections 2.4 and 6.4): the battleground, arena and dungeon finder queues the character still holds after
    // a border are left, with one chat line; the queue of the battleground or arena it is entering or is in stays (its invitation's teleport is the
    // usual border).  The queue managers are the world thread's: a border only marks it (HasBorderQueueLeave, on the map's thread) and
    // WorldSession::Update's thread-unsafe part calls it, while the maps are idle.  SetDebugRefuseReentry: GM .mwclass refusereentry (a test tool)
    bool ShouldTellSwitchLine(std::string const& text);
    [[nodiscard]] bool IsBorderChatQuiet() const { return m_mwBorderChatQuiet; }
    void SetBorderChatQuiet(bool quiet) { m_mwBorderChatQuiet = quiet; }
    [[nodiscard]] bool HasBorderQueueLeave() const { return m_mwBorderLeaveQueues; }
    void LeaveQueuesAfterBorder();
    void SetDebugRefuseReentry(bool refuse) { m_mwDebugRefuseReentry = refuse; }
    // A blocking read of one class's record flags and of its rows in the parked and combination tables (MWClassRecordState)
    bool QueryClassRecordState(MWClassId cls, uint32 key, MWClassRecordState& state) const;
    // The legacy import (stage 3a-3): whether cls (unset: no Secondary) would be brought over from a pre-rewrite profile if it were switched to now
    // (pending), and what its world handler read (import, or the refusal).  Never for a class seated as the Primary or the Secondary: its live rows are
    // the truth, and an old copy may lie beside them (MW-DEV 18.27 old profiles).  Blocking reads, no write; the class switch engine and GM .mwclass info.
    // False when a read failed
    bool QueryClassImport(MWClassId cls, uint32 key, bool& pending, MWClassImport& import, std::string& refusal);
    // While set, CanUseItem does not check an item's required level (the class switch's restore of a combination's own gear)
    [[nodiscard]] bool IsEquipLevelCheckSuspended() const { return _equipLevelCheckSuspended; }
    // Raised by the class switch engine each time a switch commits (the player's map thread).  Player::ActivateSpec's late action bar load takes
    // it when its query is issued and drops its result if a switch ran in between (spec section 10 risk 6)
    [[nodiscard]] uint32 GetClassSwitchSerial() const { return m_mwClassSwitchSerial; }
    // Stage 4 (chunk 4.2): what the Azeroth handler's OnClassActivated gives a WoW class entering the Primary slot after the switch's reload
    // (PlayerClassSwitch.cpp): the first time, the class's start outfit (equipped, else in the bags, else mailed) and its create cast spells
    // (D24, D25); whenever the new combination came with no action button at all, the class's create buttons (D21).  Stage 5 (chunk 5.2; the
    // owner, 2026-12-02: "yes with outfit"): the same for a WoW class entering the Secondary slot (slot MW_CLASS_SLOT_SECONDARY).  "The first
    // time" is the class's first time in ANY slot (no record, nothing parked: MWClassRecordState::IsNew), so a class gets its outfit once,
    // in the slot it first enters.  The player's map thread
    void ApplyWowClassStart(MWClassId cls, uint8 slot, bool firstTime);

    void Initialize(ObjectGuid::LowType guid);
    static uint32 GetZoneIdFromDB(ObjectGuid guid);
    static bool   LoadPositionFromDB(uint32& mapid, float& x, float& y, float& z, float& o, bool& in_flight, ObjectGuid::LowType guid);

    static bool IsValidGender(uint8 Gender) { return Gender <= GENDER_FEMALE; }

    /*********************************************************/
    /***                   SAVE SYSTEM                     ***/
    /*********************************************************/

    void SaveToDB(bool create, bool logout);
    void SaveToDB(CharacterDatabaseTransaction trans, bool create, bool logout);
    void SaveInventoryAndGoldToDB(CharacterDatabaseTransaction trans);                    // fast save function for item/money cheating preventing
    void SaveGoldToDB(CharacterDatabaseTransaction trans, bool isInventorySaved = false); // MergedWorlds: isInventorySaved
    void _SaveSkills(CharacterDatabaseTransaction trans);

    static void Customize(CharacterCustomizeInfo const* customizeInfo, CharacterDatabaseTransaction trans);
    static void SavePositionInDB(uint32 mapid, float x, float y, float z, float o, uint32 zone, ObjectGuid guid);
    static void SavePositionInDB(WorldLocation const& loc, uint16 zoneId, ObjectGuid guid, CharacterDatabaseTransaction trans);

    static void DeleteFromDB(ObjectGuid::LowType lowGuid, uint32 accountId, bool updateRealmChars, bool deleteFinally);
    static void DeleteOldCharacters();
    static void DeleteOldCharacters(uint32 keepDays);

    static void DeleteOldRecoveryItems();
    static void DeleteOldRecoveryItems(uint32 keepDays);

    bool m_mailsUpdated;

    void SetBindPoint(ObjectGuid guid);
    void SendTalentWipeConfirm(ObjectGuid guid);
    void ResetPetTalents();
    void RegenerateAll();
    void Regenerate(Powers power);
    void RegenerateHealth();
    void setRegenTimerCount(uint32 time) {m_regenTimerCount = time;}
    void setWeaponChangeTimer(uint32 time) {m_weaponChangeTimer = time;}

    [[nodiscard]] uint32 GetMoney() const { return GetUInt32Value(PLAYER_FIELD_COINAGE); }
    bool ModifyMoney(int32 amount, bool sendError = true);
    // Chunk W2a (W2.8, research 19 D585; W4, T252 a).  The own money while a form is on: adds amount to m_mwGameFormOwn.money.  False, nothing changed:
    // no form on (use ModifyMoney), below 0, above MAX_MONEY_AMOUNT or the trial cap.  Memory only; the caller's SaveGoldToDB(trans) writes it.
    // OnPlayerMoneyChanged not called; the gold criterion updated when it grows.  The player's own thread
    bool ModifyGameFormOwnMoney(int32 amount);
    // m_mwGameFormOwn.money while a form is on or in its put-back window (_ApplyGameFormOwnValues' predicate), else GetMoney().  Memory only
    [[nodiscard]] uint32 GetCharacterOwnMoney() const;
    // MergedWorlds 8i (O-160, O-217, O-219): the world that holds legacy achievement progress back, MW_CLASS_WORLD_NONE in the EQWOW world
    // (MWWorlds::IsEQWOWWorld).  A form of another world gives its world; the form's put-back window gives MAX_MW_WORLDS (held, no world); else
    // the map's world when it is not the EQWOW one.  The player's own thread, or the world thread with the maps idle (the form seam's rule)
    [[nodiscard]] uint8 GetNonEQWOWAchievementWorld() const;
    [[nodiscard]] bool HasEnoughMoney(uint32 amount) const { return (GetMoney() >= amount); }
    [[nodiscard]] bool HasEnoughMoney(int32 amount) const
    {
        if (amount > 0)
            return (GetMoney() >= (uint32) amount);
        return true;
    }

    void SetMoney(uint32 value)
    {
        m_mwCurrenciesDirty = true; // MW-DEV 21.1: a mark only (any thread); the list is built and sent at the next Update
        SetUInt32Value(PLAYER_FIELD_COINAGE, value);
        MoneyChanged(value);
        UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_HIGHEST_GOLD_VALUE_OWNED);
    }

    [[nodiscard]] RewardedQuestSet const& getRewardedQuests() const { return m_RewardedQuests; }
    QuestStatusMap& getQuestStatusMap() { return m_QuestStatus; }
    QuestStatusSaveMap& GetQuestStatusSaveMap() { return m_QuestStatusSave; }

    [[nodiscard]] std::size_t GetRewardedQuestCount() const { return m_RewardedQuests.size(); }
    [[nodiscard]] bool IsQuestRewarded(uint32 quest_id) const
    {
        return m_RewardedQuests.find(quest_id) != m_RewardedQuests.end();
    }

    [[nodiscard]] Unit* GetSelectedUnit() const;
    [[nodiscard]] Player* GetSelectedPlayer() const;

    void SetTarget(ObjectGuid /*guid*/ = ObjectGuid::Empty) override { } /// Used for serverside target changes, does not apply to players
    void SetSelection(ObjectGuid guid);

    void SendMailResult(uint32 mailId, MailResponseType mailAction, MailResponseResult mailError, uint32 equipError = 0, ObjectGuid::LowType item_guid = 0, uint32 item_count = 0);
    void SendNewMail();
    void UpdateNextMailTimeAndUnreads();
    void AddNewMailDeliverTime(time_t deliver_time);

    void SendUnlearnSpells();
    static bool IsUnlearnNeededForSpell(uint32 spellId);

    void RemoveMail(uint32 id);

    void AddMail(Mail* mail) { m_mail.push_front(mail); }// for call from WorldSession::SendMailTo
    uint32 GetMailSize() { return m_mail.size();}
    Mail* GetMail(uint32 id);

    [[nodiscard]] PlayerMails const& GetMails() const { return m_mail; }
    void SendItemRetrievalMail(uint32 itemEntry, uint32 count); // Item retrieval mails sent by The Postmaster (34337)
    void SendItemRetrievalMail(std::vector<std::pair<uint32, uint32>> mailItems); // Item retrieval mails sent by The Postmaster (34337)
    void SendItemRetrievalMail(Item* item); // As above, but for a pre-created item (preserves randomPropertyId)
    // MergedWorlds stage 9 chunk 9.8 (Nathan's answer Z5, TODO T129; MWDevNotes research 13 section 6.4): the mail for a stock path that would otherwise
    // create nothing, or drop the excess, when no carried inventory that may hold the item has room.  The contract:
    //  - The caller asked CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemEntry, owed, &noSpace) ("anywhere", so the selected inventory and then the
    //    overflow order) and got storeResult; it calls this BEFORE it stores dest, then stores dest exactly as it did (the overflow and its chat line
    //    unchanged).  notStored: what that call could not place (its no_space_count, or owed for a caller that stores all or nothing).
    //  - Only a lack of room is mailed: storeResult must be EQUIP_ERR_INVENTORY_FULL, and the part CanTakeMoreSimilarItems refuses (the unique count, a
    //    limit category) is taken off.  Any other refusal (an item the character may not hold more of, no template, a world container) mails nothing
    //    and the caller answers as it did.  So stored + mailed <= owed, and nothing is both stored and mailed (dest holds only what fits).
    //  - Never mailed: a conjured item (the mail would let it outlive the logout that deletes it); an item with a carry limit (MaxCount, or a limit
    //    category counted in the bags) beyond that limit, counting the copies already in the character's mailbox (the unique test does not see a
    //    mail, so a path run again could otherwise pile copies up there).
    //  - The mail is the stock retrieval mail (sender The Postmaster 34337, "Recovered Item"), but it does not expire (a life of ten years; the owner,
    //    2026-12-05).  Not the stock entry
    //    overloads themselves: they drop a random property, send nothing at all for a count above MaxCount and put up to 14 items in a mail.  Here
    //    the items are the character's (created without an owner, which is set after) with the random property kept, one stack an item, twelve
    //    items a mail, in one transaction.
    //  - No quest count, achievement or "item obtained" hook for the mailed part, as the quest reward's mail: they run when the mail is taken
    //    (MoveItemToInventory).  The player is told once, one system line; the caller sends its stock error only for what was not mailed.
    //  - The freeze (AreCarriedSlotsBorrowed): nothing overflows, so "no room" means the stock slots only while another inventory may have room.  The
    //    rest is mailed all the same: nothing can be lost, and no more is mailed than the same paid paths mail with every inventory full, so the freeze
    //    opens no way to pile up mails.  Storing into an inventory that is not selected would break the freeze.  The line then says the other bags
    //    are put away, not that every bag is full.
    //  - Opt-in: a caller is a path with a cost, a cooldown or a once-only gain.  A free path a player can repeat at will must not call it (a mailbox
    //    must not become unlimited storage).  path: a few words for the log line.  Returns the count mailed (0: nothing mailed).  The player's thread
    uint32 MailItemsWithNoRoom(uint32 itemEntry, uint32 owed, uint32 notStored, InventoryResult storeResult, int32 randomPropertyId = 0, char const* path = "");
    // MergedWorlds C4 (Lane Core, design item 4): mails existing items kept for a world to this character, in the system mail "Kept in <world name>"
    // ("Kept in Midgard" for MW_WORLD_MIDGARD), MAIL_CHECK_MASK_MW_KEPT, sender The Postmaster (34337, MAIL_CREATURE), a life of MW_KEPT_MAIL_LIFE_DAYS,
    // twelve items a mail.  While it holds items such a mail never expires and the player can't delete or return it.  The contract:
    //  - The caller has already taken every item out of every place (stock slots, a carried inventory, the world bank) and out of this player's item
    //    update queue (MoveItemFromInventory does both; a queued mailed item would be judged by a place it no longer has at the next save), and appended
    //    the deletion of the item's place rows (DeleteFromInventoryDB or the carried inventory's own row) to trans.  Refunds and trade-back loot are
    //    the caller's to clear before (as HandleSendMail does).  No bag that holds items.
    //  - It checks all that first and mails nothing (returns false, an ERROR line) if any item breaks it: the caller still holds every item.
    //  - Else each item's row is saved into trans (owner this character, as HandleSendMail saves a mailed item), the mails are written into trans and,
    //    as for any mail to an online receiver, put at once into this player's mailbox, which then owns the Item objects (AddMItem).  The caller commits
    //    trans; if it abandons it, the in-memory mails and items are not undone (so call this only once the caller's move can no longer be refused).
    //  - No chat line (the caller tells the player); one INFO line a mail.  Returns true when every item was mailed (true for an empty list).  The
    //    player's thread
    bool MailItemsKeptForWorld(std::vector<Item*> const& items, uint8 world, CharacterDatabaseTransaction trans);

    /*********************************************************/
    /*** MAILED ITEMS SYSTEM ***/
    /*********************************************************/

    uint8 unReadMails;
    time_t m_nextMailDelivereTime;

    typedef std::unordered_map<ObjectGuid::LowType, Item*> ItemMap;

    ItemMap mMitems;                                    //template defined in objectmgr.cpp

    Item* GetMItem(ObjectGuid::LowType itemLowGuid)
    {
        ItemMap::const_iterator itr = mMitems.find(itemLowGuid);
        return itr != mMitems.end() ? itr->second : nullptr;
    }

    void AddMItem(Item* it)
    {
        ASSERT(it);
        //ASSERT deleted, because items can be added before loading
        mMitems[it->GetGUID().GetCounter()] = it;
    }

    bool RemoveMItem(ObjectGuid::LowType itemLowGuid)
    {
        return mMitems.erase(itemLowGuid);
    }

    void PetSpellInitialize();
    void CharmSpellInitialize();
    void PossessSpellInitialize();
    void VehicleSpellInitialize();
    void SendRemoveControlBar();
    [[nodiscard]] bool HasSpell(uint32 spell) const override;
    [[nodiscard]] bool HasActiveSpell(uint32 spell) const;            // show in spellbook
    [[nodiscard]] bool IsSpellFitByClassAndRace(uint32 spell_id) const;
    bool IsNeedCastPassiveSpellAtLearn(SpellInfo const* spellInfo) const;

    void SendProficiency(ItemClass itemClass, uint32 itemSubclassMask);
    void SendInitialSpells();
    // MW-DEV 75a (PLAN-75a section 2 (a)): whether SMSG_INITIAL_SPELLS lists this spell map entry (not removed, active, in the active spec, not a
    // temporary stance spell of the current form, shapeInfo: GetShapeshiftForm's entry or null).  SendInitialSpells and CollectSpellOwners share it
    [[nodiscard]] bool IsInitialSpellsEntry(uint32 spellId, PlayerSpell const* spell, SpellShapeshiftFormEntry const* shapeInfo) const;
    // MergedWorlds (stage 6 chunk 6.2, research 11 section 2.9): quiet writes the trailing byte 1 the client reads as "no chat line, no action bar
    // change" (also forced while UpdateClassSpells runs, m_mwQuietSpellPackets)
    void SendLearnPacket(uint32 spellId, bool learn, bool quiet = false);
    bool addSpell(uint32 spellId, uint8 addSpecMask, bool updateActive, bool temporary = false, bool learnFromSkill = false);
    bool _addSpell(uint32 spellId, uint8 addSpecMask, bool temporary, bool learnFromSkill = false,
        bool sendPacket = true);
    void learnSpell(uint32 spellId, bool temporary = false, bool learnFromSkill = false);
    // MW-DEV 18.27 old profiles: a spell a module teaches while the character is loading counts as loaded (addSpell), so no save ever writes its row, and a
    // class switch's reload does not find it: its buttons go.  A module calls this after such a learnSpell, and the next save writes the row
    void SaveSpellLearnedWhileLoading(uint32 spellId);
    void removeSpell(uint32 spellId, uint8 removeSpecMask, bool onlyTemporary, bool sendPacket = true);
    void resetSpells();
    void LearnCustomSpells();
    void LearnDefaultSkills();
    void LearnDefaultSkill(uint32 skillId, uint16 rank);
    void learnQuestRewardedSpells();
    void learnQuestRewardedSpells(Quest const* quest);
    void learnSpellHighRank(uint32 spellid);
    bool CheckSkillLearnedBySpell(uint32 spellId);
    // CheckSkillLearnedBySpell's question for any race, class byte and active classes, logging nothing (stage 4, step 0h; Player.cpp)
    [[nodiscard]] bool IsSpellSkillValidFor(uint32 spellId, uint8 race, uint8 classByte, std::vector<MWClassId> const& activeClasses, uint32* errorSkill = nullptr) const;
    void SetReputation(uint32 factionentry, float value);
    [[nodiscard]] uint32 GetReputation(uint32 factionentry) const;
    std::string const& GetGuildName();
    [[nodiscard]] uint32 GetFreeTalentPoints() const { return GetUInt32Value(PLAYER_CHARACTER_POINTS1); }
    void SetFreeTalentPoints(uint32 points);
    // MergedWorlds stage 5 (chunk 5.3, D53, D54; MWDevNotes research 10 section 5.3): talents by class.  A talent belongs to the WoW class of its
    // tab (TalentTab.ClassMask, one class per tab).  Each active WoW class has its own spent points and its own allowance: the Primary's are the
    // stock ones (m_usedTalentCount, PLAYER_CHARACTER_POINTS1, CalculateTalentsPoints' map 609, quest, bonus and module rules, the class taken
    // from the class byte as every rule takes it, GetWowClassRuleMask), a WoW Secondary's are counted beside them (m_mwSecondaryUsedTalentCount)
    // and its free points are worked out (allowance from the lower of its own level and the Primary's since stage 6 chunk 6.4a, minus what it
    // spent, 0 on its Primary version; never stored).  A talent of no active WoW class
    // counts for nobody and is never learned or loaded (_LoadTalents leaves its row in the table).  With one WoW class every answer is the stock
    // one.  The player's own thread (its map thread, or the world thread while it is in no map), as the stock talent code
    //
    // The slot whose points a talent of this tab counts against: MW_CLASS_SLOT_PRIMARY (the class byte's tab while the Primary is a WoW class;
    // before the class set is loaded, the class byte's tab), MW_CLASS_SLOT_SECONDARY (the WoW Secondary's tab), else MAX_MW_CLASS_SLOTS (nobody)
    [[nodiscard]] uint8 GetTalentClassSlot(uint32 talentTabId) const;
    [[nodiscard]] uint8 GetTalentSpellClassSlot(uint32 talentSpellId) const;   // The same for a talent rank spell (MAX_MW_CLASS_SLOTS when not one)
    [[nodiscard]] bool HasWowSecondaryForTalents() const;                       // The Secondary slot holds a WoW class (with the class set loaded)
    [[nodiscard]] uint32 GetUsedTalentPoints(uint8 slot) const;                 // The points spent in the active spec by that slot's class
    // Primary: PLAYER_CHARACTER_POINTS1; a WoW Secondary: allowance - spent when its live build can be changed (stage 6 chunk 6.4a: its Secondary
    // version), else 0 (its Primary version, which cannot be changed in the Secondary slot)
    [[nodiscard]] uint32 GetClassFreeTalentPoints(uint8 slot) const;
    // A talent reset of the active spec, by D114 (stage 6 chunk 6.4a, research 11a section 5): EVERYTHING CHANGEABLE, for one price.  slotMask
    // (bits 1 << MW_CLASS_SLOT_*; MW_TALENT_RESET_ALL_CLASSES, the default, is both): the Primary's bit clears the Primary's own build; the
    // Secondary's bit clears the WoW Secondary's Secondary version under the current Primary, whether it is the one in use (live) or not (cleared
    // where it rests, in a transaction of its own).  A WoW Secondary's Primary version is never cleared here: it can only be reset with its class
    // in the Primary slot.  With one WoW class this is the stock reset.  Nothing resets talents automatically any more (D120)
    bool resetTalents(bool noResetCost = false, uint8 slotMask = MW_TALENT_RESET_ALL_CLASSES);
    // Stage 6 chunk 6.4a (the owner's X5: a later reset clears only the builds of the combinations it closed): clears the given builds' talents and
    // their pick rows in the active spec, whichever builds they are (a live one in memory, as the stock reset; one at rest in its own waited
    // transaction), for one price when anything was cleared.  resetTalents chooses what is changeable and calls it; the forced gender, roles and
    // alignment selection (not built) passes its own list.  False: nothing was cleared (nothing spent, too little money, or the parked part did
    // not commit; then nothing at all changed).  The player's own thread
    bool ResetTalentBuilds(std::vector<MWBuildKey> const& builds, bool noResetCost);

    // MergedWorlds stage 6 chunk 6.4a (MWDevNotes research 11a sections 1, 2, 4, 7; PlayerClassSet.cpp): talent builds.  A WoW class in the
    // Secondary slot has its Primary version (its own build: in effect, cannot be changed) and a Secondary version per Primary (free to fill), a
    // toggle between them stored per class and Primary.  The player's own thread (its map thread, or the world thread for a command or the
    // client's request), as all talent code
    //
    // The key of the build that is live for the slot's class (its own for the Primary; for a WoW Secondary the toggle's version under the current
    // Primary; a pair with no stored toggle is on its own build, research 11a 1.3).  World MW_CLASS_WORLD_NONE when the slot holds no WoW class
    [[nodiscard]] MWBuildKey GetLiveTalentBuildKey(uint8 slot) const;
    // The other version's key of a WoW Secondary (the one not in use); world MW_CLASS_WORLD_NONE when there is none
    [[nodiscard]] MWBuildKey GetOtherTalentBuildKey(uint8 slot) const;
    [[nodiscard]] MWClassBuildRow const* GetClassBuildRow(uint8 world, uint32 key, uint8 underWorld, uint32 underKey) const;
    [[nodiscard]] std::vector<MWClassBuildRow> const& GetClassBuildRows() const { return m_mwClassBuilds; }
    [[nodiscard]] std::vector<MWParkedTalentRow> const& GetParkedTalentRows() const { return m_mwParkedTalents; }
    [[nodiscard]] std::vector<MWPickList> const& GetTalentPickLists() const { return m_mwPicks; }
    [[nodiscard]] uint8 GetSecondaryTalentVersion() const;          // The WoW Secondary's toggle: MW_BUILD_VERSION_PRIMARY (also with no row) or _SECONDARY
    [[nodiscard]] bool HasTwoTalentVersions(uint8 slot) const;      // The slot is the Secondary and holds a WoW class
    // May the slot's live build be changed now (learned into, reset)?  The Primary's own build: yes; a WoW Secondary: only on its Secondary
    // version.  reason (optional) gets the text the player is told
    [[nodiscard]] bool CanChangeTalentsOfSlot(uint8 slot, std::string* reason = nullptr) const;
    // The level that counts for the slot's talents (research 11a 4.1): the Primary's talent level (its level, or the talent hold level after a
    // death, when higher); a WoW Secondary's the lower of its own real level and the Primary's talent level.  0 for no WoW class
    [[nodiscard]] uint8 GetTalentLevelForSlot(uint8 slot) const;
    // The points of the active spec spent in a build at rest (the read-only copy of the parked rows)
    [[nodiscard]] uint32 GetParkedBuildPoints(MWBuildKey const& build, uint8 specMask) const;
    // A toggle flip (CMSG_MW_CLASS_BUILD_SET, .mwclass build): slot must be the Secondary holding a WoW class, version the other one.  Kind
    // MW_CLASS_BUILD_KIND_TALENTS (research 11a 1.5): refused (reason set, nothing changed) in combat, while casting, dead, in a started battleground
    // or arena, while a class switch waits, within 2 seconds of the last talent flip, or when rows are already parked under the key it would park
    // into; database first (save, then one transaction that moves the rows and changes the toggle, waited for), memory after.  Kind
    // MW_CLASS_BUILD_KIND_GLYPHS (stage 6 chunk 6.4c, research 11a 6.1): the same limits with its own 2 seconds; no row moves: the Secondary page
    // (if changed) and glyph_version are written in one waited transaction, then the old page's glyphs go out of effect and the other page's come
    // in.  The two toggles never touch each other.  Both leave the pet, the totems and the power alone (the owner, 2026-12-02)
    bool SetClassBuildVersion(uint8 slot, uint8 kind, uint8 version, std::string& reason);
    // SMSG_MW_CLASS_BUILDS (0x543, PlayerClassSet.cpp has its layout)
    void BuildClassBuildsPacket(WorldPacket& data) const;
    // Sends the builds message when its content changed since the last one (force: even when it did not), to a character with a WoW class in the
    // Secondary slot, or one that was sent a builds message before in this session (so a client is told when the second class goes).  Never while
    // loading or in a class switch's reload: the login and the switch send it after the class set
    void SendClassBuilds(bool force = false);

    // MergedWorlds Progression summary (research 35 section 4.2, D1821-D1822; CORE-QUEUE 8c, 35-C1 and O-179; MWProgression.h, PlayerProgression.cpp).
    // The summary as it would be sent now: the core's rows and kinds 1-3, then PlayerScript::OnPlayerProgressionSummary.  The player's own thread
    void BuildProgressionSummary(MWProgressionSummary& summary) const;
    static void BuildProgressionSummaryBody(MWProgressionSummary const& summary, WorldPacket& data);
    // A number the summary shows changed: SMSG_MW_PROGRESSION_SUMMARY goes at the next update a second after the last send.  Modules call it when
    // a number they report changes; the core calls it for talents, glyphs, pet talents, levels and experience, and at a class set's send
    void MarkProgressionSummaryDirty();
    // Sends it now (a 0x57D answer: always, the same seq when nothing changed; otherwise only when the body changed).  Not while loading
    void SendProgressionSummary(bool always);
    void UpdateProgressionSummary(uint32 diff);
    // CMSG_MW_PROGRESSION_REQUEST: what 0 = the summary now; one answer a second (D1822), the rest dropped
    void HandleProgressionSummaryRequest(uint8 what);
    [[nodiscard]] uint32 GetProgressionSummarySeq() const { return m_mwProgressionSeq; }
    [[nodiscard]] uint32 resetTalentsCost() const;
    // MergedWorlds (research 34 D1862): the talent reset schedule for a given last price and last reset time; resetTalentsCost() is this with the talent pair
    [[nodiscard]] static uint32 GetResetCostFor(uint32 lastCost, time_t lastTime);
    bool IsMaxLevel() const;
    void InitTalentForLevel();
    void BuildPlayerTalentsInfoData(WorldPacket* data);
    void BuildPetTalentsInfoData(WorldPacket* data);
    void SendTalentsInfoData(bool pet);
    void LearnTalent(uint32 talentId, uint32 talentRank, bool command = false);
    void LearnPetTalent(ObjectGuid petGuid, uint32 talentId, uint32 talentRank);

    // fromDatabase (MergedWorlds stage 6 chunk 6.4a, research 11a section 12 item 6): the talent's row is already in character_talent (a toggle
    // flip moved it there), so the entry is added unchanged, as a load adds it, and not marked for a save
    bool addTalent(uint32 spellId, uint8 addSpecMask, uint8 oldTalentRank, bool fromDatabase = false);
    void _removeTalent(PlayerTalentMap::iterator& itr, uint8 specMask);
    void _removeTalent(uint32 spellId, uint8 specMask);
    // sendPacket (stage 6 chunk 6.4b): false while the character is being loaded, so the removal of a held talent's taught spells sends nothing
    // before the client is in the world (the spellbook goes whole after); true, the default, is the stock call
    void _removeTalentAurasAndSpells(uint32 spellId, bool sendPacket = true);
    void _addTalentAurasAndSpells(uint32 spellId);
    // "In the build": the talent map holds this rank spell in that spec (learning, SMSG_TALENTS_INFO, the save, the parking, the counters).  Stage 6
    // chunk 6.4b (research 11a 3.4): code that wants the talent's EFFECT asks HasTalentInEffect instead
    [[nodiscard]] bool HasTalent(uint32 spell_id, uint8 spec) const;
    // "In effect" (stage 6 chunk 6.4b, research 11a 3.4): this exact rank spell is the rank in effect of its talent (PlayerTalent::effectSpell) in
    // the active spec; false for another spec.  The same answer as HasTalent while nothing is held (the map holds one rank per talent, the highest;
    // so with nothing held the rank in effect is that rank).  A held rank, or a rank above the one in effect, answers false
    [[nodiscard]] bool HasTalentInEffect(uint32 spell_id, uint8 spec) const;
    // Stage 6 chunk 6.4b (research 11a sections 3 and 4.3; PlayerClassSet.cpp): THE PASS.  For each active WoW class works out each talent's
    // effective rank (the first allowance-many points of its live build's pick order in the active spec, or every point when the build fits or
    // the class is the Primary of an account allowed to keep more talents than allowed), applies the differences with the stock calls
    // (_removeTalentAurasAndSpells / _addTalentAurasAndSpells and the learned / removed spell packets), makes the ability spells of the class's
    // tabs follow what is in effect (learnSpell / removeSpell with the active spec's mask: rows stay, mask 0 meanwhile), and makes the cleanups a
    // spec change makes when something went.  Never resets, never changes a talent or pick row, never touches the pet.  Changes nothing while a
    // game identity form is on (its level is not the character's; the form's module runs InitTalentForLevel when it ends).  Idempotent: with
    // nothing held and the spells in step it changes and sends nothing.  The player's own thread.  Returns whether anything changed
    bool UpdateHeldTalents();
    [[nodiscard]] std::vector<MWHeldTalent> const& GetHeldTalents(uint8 slot) const;   // The held talents of the slot's live build (the last pass)
    [[nodiscard]] bool HasHeldTalents() const;

    // Stage 6 chunk 6.4c (MWDevNotes research 11a section 6; PlayerClassSet.cpp has the block): glyph pages.  A page slot is a class slot: 0 the
    // Primary slot's page (m_Glyphs, the update fields), 1 the Secondary slot's SELECTED page (its own or its Secondary page under the Primary)
    [[nodiscard]] bool HasGlyphPage(uint8 slot) const;                  // The slot holds a WoW class (a stand-in Primary has no page, D79)
    [[nodiscard]] uint8 GetSecondaryGlyphVersion() const;               // The WoW Secondary's glyph toggle (MW_BUILD_VERSION_PRIMARY also with no row)
    [[nodiscard]] bool CanChangeGlyphsOfSlot(uint8 slot, std::string* reason = nullptr) const;  // The Secondary's own page cannot be changed there
    [[nodiscard]] uint8 GetGlyphPageLevel(uint8 slot) const;            // The level that opens the page's sockets (research 11a 6.2)
    [[nodiscard]] uint8 GetGlyphPageOpenMask(uint8 slot) const { return slot < 2 ? m_mwGlyphOpenMask[slot] : 0; }  // As the last socket pass left it
    [[nodiscard]] static uint8 GetGlyphSocketMaskForLevel(uint8 level); // Stock: 15 sockets 0 and 1, 30 socket 3, 50 socket 2, 70 socket 4, 80 socket 5
    [[nodiscard]] static uint8 GetGlyphSocketLevel(uint8 socket);       // The level that opens a socket (0 to 5)
    // The glyph in a socket of a page (spec: the active one by default); the Primary slot's page is m_Glyphs
    [[nodiscard]] uint32 GetPageGlyph(uint8 slot, uint8 socket, int8 spec = -1) const;
    // The Secondary's two pages (own: MW_BUILD_VERSION_PRIMARY, under the Primary: MW_BUILD_VERSION_SECONDARY), loaded beside the current Primary
    [[nodiscard]] MWGlyphPage const& GetSecondaryGlyphPage(uint8 version) const { return m_mwSecondaryGlyphPages[version ? 1 : 0]; }
    // The glyph whose effect the character has in a socket of a page, active spec (0 none): what the last pass, load, apply, flip or spec change
    // put in effect.  The helper every reader of "the glyphs in effect" uses (the shapeshift passives, the initial spells, the builds command)
    [[nodiscard]] uint32 GetGlyphInEffect(uint8 slot, uint8 socket) const { return slot < 2 && socket < MW_GLYPH_PAGE_SOCKETS ? m_mwGlyphsInEffect[slot][socket] : 0; }
    template<typename Callback> void ForEachGlyphInEffect(Callback&& callback) const
    {
        for (uint8 slot = 0; slot < 2; ++slot)
            for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
                if (uint32 glyphId = m_mwGlyphsInEffect[slot][socket])
                    callback(slot, socket, glyphId);
    }
    // THE glyph socket function (research 11a 6.3): socket 0 to 5 the Primary slot's page, 6 to 11 the Secondary slot's selected page; glyphId 0
    // removes.  CheckGlyphSocket answers why not (SPELL_CAST_OK: allowed; reason, when asked, gets the text): the page's class (two WoW classes),
    // the Secondary's own page, the socket open for the page (applying), the socket type, the glyph already in that page or its aura on.
    // SetGlyphInSocket checks, then applies or removes on the page, the aura and the client's fields as stock did; Spell::CheckCast asks the check
    // before a glyph item is used up, and Spell::EffectApplyGlyph, WorldSession::HandleRemoveGlyph and GM .mwclass glyph call SetGlyphInSocket
    [[nodiscard]] SpellCastResult CheckGlyphSocket(uint32 socketIndex, uint32 glyphId, Item const* castItem, std::string* reason = nullptr) const;
    SpellCastResult SetGlyphInSocket(uint32 socketIndex, uint32 glyphId, Item const* castItem, std::string* reason = nullptr);
    // THE SOCKET PASS (research 11a 6.2): works out each page's open sockets from its level, writes the Primary's into PLAYER_GLYPHS_ENABLED and
    // puts in or out of effect what changed.  Runs from InitGlyphsForLevel and InitTalentForLevel (so at every level change, after a spec change, at
    // a game identity form's end), when a WoW Secondary's level or the talent hold level changes.  Changes nothing while a game identity form is on
    // (its level is not the character's).  Idempotent.  Returns whether anything went in or out of effect
    bool UpdateGlyphSockets();

    // Stage 5 (chunk 5.3, D53): the allowance of the class in a slot.  The Primary's is the stock rule unchanged; a WoW Secondary's is (its level
    // - 9, none below 10) times the talent rate with no quest, bonus or module points, its level being (stage 6 chunk 6.4a, D122) the LOWER of its
    // own real level and the Primary's talent level (GetTalentLevelForSlot); the same for both of its versions; 0 otherwise
    [[nodiscard]] uint32 CalculateTalentsPoints(uint8 slot = MW_CLASS_SLOT_PRIMARY) const;
    void SetBonusTalentCount(uint32 count) { m_extraBonusTalentCount = count; };
    uint32 GetBonusTalentCount() { return m_extraBonusTalentCount; };
    void AddBonusTalent(uint32 count) { m_extraBonusTalentCount += count; };
    void RemoveBonusTalent(uint32 count) { m_extraBonusTalentCount -= count; };

    // Dual Spec
    void UpdateSpecCount(uint8 count);
    [[nodiscard]] uint8 GetActiveSpec() const { return m_activeSpec; }
    [[nodiscard]] uint8 GetActiveSpecMask() const { return (1 << m_activeSpec); }
    void SetActiveSpec(uint8 spec) { m_activeSpec = spec; }
    [[nodiscard]] uint8 GetSpecsCount() const { return m_specsCount; }
    void SetSpecsCount(uint8 count) { m_specsCount = count; }
    void ActivateSpec(uint8 spec);
    void LoadActions(PreparedQueryResult result);
    void GetTalentTreePoints(uint8 (&specPoints)[3]) const;
    [[nodiscard]] uint8 GetMostPointsTalentTree() const;
    bool HasTankSpec();
    bool HasMeleeSpec();
    bool HasCasterSpec();
    bool HasHealSpec();
    uint32 GetSpec(int8 spec = -1);

    // MergedWorlds stage 6 chunk 6.4c (research 11a 6.3): SetGlyph and GetGlyph are the PRIMARY slot's page only (m_Glyphs and the six glyph fields,
    // sockets 0 to 5); a socket number 6 to 11 must never reach them (PLAYER_FIELD_GLYPHS_1 + 6 is PLAYER_GLYPHS_ENABLED).  "Every glyph in
    // effect" is ForEachGlyphInEffect; a glyph is applied or removed through SetGlyphInSocket.  InitGlyphsForLevel sets the socket types and runs
    // the socket pass (UpdateGlyphSockets), which writes PLAYER_GLYPHS_ENABLED
    void InitGlyphsForLevel();
    void SetGlyphSlot(uint8 slot, uint32 slottype) { SetUInt32Value(PLAYER_FIELD_GLYPH_SLOTS_1 + slot, slottype); }
    [[nodiscard]] uint32 GetGlyphSlot(uint8 slot) const { return GetUInt32Value(PLAYER_FIELD_GLYPH_SLOTS_1 + slot); }
    void SetGlyph(uint8 slot, uint32 glyph, bool save)
    {
        m_Glyphs[m_activeSpec][slot] = glyph;
        SetUInt32Value(PLAYER_FIELD_GLYPHS_1 + slot, glyph);

        if (save)
            SetNeedToSaveGlyphs(true);
    }
    [[nodiscard]] uint32 GetGlyph(uint8 slot) const { return m_Glyphs[m_activeSpec][slot]; }

    [[nodiscard]] uint32 GetFreePrimaryProfessionPoints() const { return GetUInt32Value(PLAYER_CHARACTER_POINTS2); }
    void SetFreePrimaryProfessions(uint16 profs) { SetUInt32Value(PLAYER_CHARACTER_POINTS2, profs); }
    void InitPrimaryProfessions();

    [[nodiscard]] PlayerSpellMap const& GetSpellMap() const { return m_spells; }
    PlayerSpellMap&       GetSpellMap()       { return m_spells; }

    [[nodiscard]] SpellCooldowns const& GetSpellCooldownMap() const { return m_spellCooldowns; }
    SpellCooldowns&       GetSpellCooldownMap()       { return m_spellCooldowns; }

    SkillStatusMap const& GetSkillStatusMap() const { return mSkillStatus; }
    SkillStatusMap& GetSkillStatusMap() { return mSkillStatus; }

    void AddSpellMod(SpellModifier* mod, bool apply);
    bool IsAffectedBySpellmod(SpellInfo const* spellInfo, SpellModifier* mod, Spell* spell = nullptr);
    bool HasSpellMod(SpellModifier* mod, Spell* spell);
    // MergedWorlds T1323: MWTalents::WithoutSpellMods only
    [[nodiscard]] bool IsMWWithoutTalentSpellMods() const { return m_mwWithoutTalentSpellMods; }
    void SetMWWithoutTalentSpellMods(bool without) { m_mwWithoutTalentSpellMods = without; }
    template <class T>
    void ApplySpellMod(uint32 spellId, SpellModOp op, T& basevalue, Spell* spell = nullptr, bool temporaryPet = false, uint8 effIndex = MAX_SPELL_EFFECTS); // MergedWorlds extended-effects: effIndex
    void RemoveSpellMods(Spell* spell);
    // MergedWorlds stage 5 (chunk 5.5c): the client is told the spell modifier sums per spell family.  SMSG_SET_FLAT/PCT_SPELL_MODIFIER carry one
    // sum per operation and class mask bit with no family, which the stock client applies to the spells of its class byte's family alone.  A
    // modifier of the family of another active WoW class (a Mage Secondary beside a Warrior byte: GetSpellModOtherClientFamilies) is left out of
    // those sums and told in SMSG_MW_SPELL_MOD_FAMILY (0x542, E:\MW\SHARED.md section 3) with its family; every other modifier (the class
    // byte's family, family 0, a module's own families, an inactive class's family) stays in the stock sums, and a family 0 modifier is also
    // counted in each other family's sums, as it is in the stock ones.  With one WoW class the list is empty and the stock packets are what they
    // always were.  The values the client was last told are kept (m_mwSentSpellMods) so that a change of the class set can put right what
    // moved between the stock sums and a family's (SyncSpellModsWithClient, from SendClassSet).  All on the thread that runs the player
    [[nodiscard]] MWSpellModFamilies GetSpellModOtherClientFamilies() const;
    // 0: the modifier is in the stock packets' sums; else the family it is told under in SMSG_MW_SPELL_MOD_FAMILY
    [[nodiscard]] static uint32 GetSpellModClientFamily(SpellModifier const* mod, MWSpellModFamilies const& otherFamilies);
    // The sum the client is told for one family (0: the stock packets), operation, type and mask bit, over the modifiers held now
    [[nodiscard]] int32 GetSpellModClientSum(uint32 clientFamily, SpellModType type, uint8 op, uint8 bit, MWSpellModFamilies const& otherFamilies) const;
    void NoteSentSpellMod(uint32 clientFamily, SpellModType type, uint8 op, uint8 bit, int32 value);
    void ForgetSentSpellMods() { m_mwSentSpellMods.clear(); }    // The client starts from empty tables (a login)
    // Sends what differs between the sums the client was last told and the ones held now (resendFamilies: every family sum, as a login needs).
    // Nothing at all while no other family is in play and none was ever told
    void SyncSpellModsWithClient(bool resendFamilies);
    void RestoreSpellMods(Spell* spell, uint32 ownerAuraId = 0, Aura* aura = nullptr);
    void RestoreAllSpellMods(uint32 ownerAuraId = 0, Aura* aura = nullptr);
    static void ApplyModToSpell(SpellModifier* mod, Spell* spell);
    [[nodiscard]] static bool HasSpellModApplied(SpellModifier* mod, Spell* spell);
    void SetSpellModTakingSpell(Spell* spell, bool apply);

    [[nodiscard]] bool HasSpellCooldown(uint32 spell_id) const override;
    [[nodiscard]] bool HasSpellItemCooldown(uint32 spell_id, uint32 itemid) const override;
    [[nodiscard]] uint32 GetSpellCooldownDelay(uint32 spell_id) const;
    void AddSpellAndCategoryCooldowns(SpellInfo const* spellInfo, uint32 itemId, Spell* spell = nullptr, bool infinityCooldown = false);
    void AddSpellCooldown(uint32 spell_id, uint32 itemid, uint32 end_time, bool needSendToClient = false, bool forceSendToSpectator = false) override;
    void _AddSpellCooldown(uint32 spell_id, uint16 categoryId, uint32 itemid, uint32 end_time, bool needSendToClient = false, bool forceSendToSpectator = false);
    void ModifySpellCooldown(uint32 spellId, int32 cooldown);
    void SendCooldownEvent(SpellInfo const* spellInfo, uint32 itemId = 0, Spell* spell = nullptr, bool setCooldown = true);
    void ProhibitSpellSchool(SpellSchoolMask idSchoolMask, uint32 unTimeMs) override;
    void RemoveSpellCooldown(uint32 spell_id, bool update = false);
    void SendClearCooldown(uint32 spell_id, Unit* target);

    GlobalCooldownMgr& GetGlobalCooldownMgr() { return m_GlobalCooldownMgr; }

    void RemoveCategoryCooldown(uint32 cat);
    void RemoveArenaSpellCooldowns(bool removeActivePetCooldowns = false);
    void RemoveAllSpellCooldown();
    void _LoadSpellCooldowns(PreparedQueryResult result);
    void _SaveSpellCooldowns(CharacterDatabaseTransaction trans, bool logout);
    uint32 GetLastPotionId() { return m_lastPotionId; }
    void SetLastPotionId(uint32 item_id) { m_lastPotionId = item_id; }
    void UpdatePotionCooldown(Spell* spell = nullptr);
    void AtEnterCombat() override;      // MergedWorlds Meta Progression (30-M3a-core): out-of-combat effects (OnMetaCombatStateMaybeChanged)
    void AtExitCombat() override;

    void setResurrectRequestData(ObjectGuid guid, uint32 mapId, float X, float Y, float Z, uint32 health, uint32 mana)
    {
        m_resurrectGUID = guid;
        m_resurrectMap = mapId;
        m_resurrectX = X;
        m_resurrectY = Y;
        m_resurrectZ = Z;
        m_resurrectHealth = health;
        m_resurrectMana = mana;
    }
    void clearResurrectRequestData() { setResurrectRequestData(ObjectGuid::Empty, 0, 0.0f, 0.0f, 0.0f, 0, 0); }
    [[nodiscard]] bool isResurrectRequestedBy(ObjectGuid guid) const { return m_resurrectGUID && m_resurrectGUID == guid; }
    [[nodiscard]] bool isResurrectRequested() const { return m_resurrectGUID; }
    void ResurectUsingRequestData();

    [[nodiscard]] uint8 getCinematic() const
    {
        return m_cinematic;
    }
    void setCinematic(uint8 cine)
    {
        m_cinematic = cine;
    }

    ActionButton* addActionButton(uint8 button, uint32 action, uint8 type);
    void removeActionButton(uint8 button);
    ActionButton const* GetActionButton(uint8 button);
    // MergedWorlds 29-E1 (research 29 section 3.3): the Ability Link on a live button (MWAbilityLink.h).  Set returns false when the button is
    // empty or deleted; it marks the row changed only when the link differs
    bool SetActionButtonLink(uint8 button, uint32 partner, uint8 mode = 0, uint8 flags = 0);    // MergedWorlds 29-L C3: mode, flags
    [[nodiscard]] ActionButtonList const& GetActionButtons() const { return m_actionButtons; }
    void SendInitialActionButtons() const { SendActionButtons(1); }
    void SendActionButtons(uint32 state) const;
    bool IsActionButtonDataValid(uint8 button, uint32 action, uint8 type);
    // MW-DEV 66e-2 (Lane Core's ruling 2): a type 0x30 action whose world and index are in range (world < MAX_MW_WORLDS, index < MW_OUTFITS_PER_WORLD),
    // whatever the world's handler.  _LoadActions keeps such a row as it is when its world has no handler now (a module off): not deleted, saved
    // unchanged, hidden by the client's login filter, live again when the module is
    static bool IsWellFormedOutfitAction(uint32 action) { return (action >> 8) < MAX_MW_WORLDS && (action & 0xFF) < MW_OUTFITS_PER_WORLD; }

    PvPInfo pvpInfo;
    void UpdatePvPState();
    void UpdateFFAPvPState(bool reset = true);
    void SetPvP(bool state)
    {
        Unit::SetPvP(state);
        if (!m_Controlled.empty())
            for (auto& itr : m_Controlled)
                itr->SetPvP(state);
    }
    void UpdatePvP(bool state, bool _override = false);
    void UpdateZone(uint32 newZone, uint32 newArea, bool force = false);
    void UpdateArea(uint32 newArea);
    void SetNeedZoneUpdate(bool needUpdate) { m_needZoneUpdate = needUpdate; }

    void UpdateZoneDependentAuras(uint32 zone_id);    // zones
    void UpdateAreaDependentAuras(uint32 area_id);    // subzones

    void UpdateAfkReport(time_t currTime);
    void UpdatePvPFlag(time_t currTime);
    void UpdateFFAPvPFlag(time_t currTime);
    void UpdateContestedPvP(uint32 currTime);
    void SetContestedPvPTimer(uint32 newTime) {m_contestedPvPTimer = newTime;}
    void ResetContestedPvP()
    {
        ClearUnitState(UNIT_STATE_ATTACK_PLAYER);
        RemovePlayerFlag(PLAYER_FLAGS_CONTESTED_PVP);
        m_contestedPvPTimer = 0;
    }

    /** todo: -maybe move UpdateDuelFlag+DuelComplete to independent DuelHandler.. **/
    std::unique_ptr<DuelInfo> duel;
    void UpdateDuelFlag(time_t currTime);
    void CheckDuelDistance(time_t currTime);
    void DuelComplete(DuelCompleteType type);
    void SendDuelCountdown(uint32 counter);

    bool IsGroupVisibleFor(Player const* p) const;
    bool IsInSameGroupWith(Player const* p) const;
    bool IsInSameRaidWith(Player const* p) const { return p == this || (GetGroup() != nullptr && GetGroup() == p->GetGroup()); }
    void UninviteFromGroup();
    static void RemoveFromGroup(Group* group, ObjectGuid guid, RemoveMethod method = GROUP_REMOVEMETHOD_DEFAULT, ObjectGuid kicker = ObjectGuid::Empty, char const* reason = nullptr);
    void RemoveFromGroup(RemoveMethod method = GROUP_REMOVEMETHOD_DEFAULT) { RemoveFromGroup(GetGroup(), GetGUID(), method); }
    void SendUpdateToOutOfRangeGroupMembers();

    void SetInGuild(uint32 GuildId)
    {
        SetUInt32Value(PLAYER_GUILDID, GuildId);
        // xinef: update global storage
        sCharacterCache->UpdateCharacterGuildId(GetGUID(), GetGuildId());
    }
    void SetRank(uint8 rankId) { SetUInt32Value(PLAYER_GUILDRANK, rankId); }
    [[nodiscard]] uint8 GetRank() const { return uint8(GetUInt32Value(PLAYER_GUILDRANK)); }
    void SetGuildIdInvited(uint32 GuildId) { m_GuildIdInvited = GuildId; }
    [[nodiscard]] uint32 GetGuildId() const { return GetUInt32Value(PLAYER_GUILDID);  }
    [[nodiscard]] Guild* GetGuild() const;
    uint32 GetGuildIdInvited() { return m_GuildIdInvited; }
    static void RemovePetitionsAndSigns(ObjectGuid guid, uint32 type);

    // Arena Team
    void SetInArenaTeam(uint32 ArenaTeamId, uint8 slot, uint8 type)
    {
        SetArenaTeamInfoField(slot, ARENA_TEAM_ID, ArenaTeamId);
        SetArenaTeamInfoField(slot, ARENA_TEAM_TYPE, type);
    }
    void SetArenaTeamInfoField(uint8 slot, ArenaTeamInfoType type, uint32 value);
    [[nodiscard]] uint32 GetArenaPersonalRating(uint8 slot) const;
    static uint32 GetArenaTeamIdFromDB(ObjectGuid guid, uint8 slot);
    static void LeaveAllArenaTeams(ObjectGuid guid);
    [[nodiscard]] uint32 GetArenaTeamId(uint8 slot) const;
    void SetArenaTeamIdInvited(uint32 ArenaTeamId) { m_ArenaTeamIdInvited = ArenaTeamId; }
    uint32 GetArenaTeamIdInvited() { return m_ArenaTeamIdInvited; }

    [[nodiscard]] Difficulty GetDifficulty(bool isRaid) const { return isRaid ? m_raidDifficulty : m_dungeonDifficulty; }
    [[nodiscard]] Difficulty GetDungeonDifficulty() const { return m_dungeonDifficulty; }
    [[nodiscard]] Difficulty GetRaidDifficulty() const { return m_raidDifficulty; }
    [[nodiscard]] Difficulty GetStoredRaidDifficulty() const { return m_raidMapDifficulty; } // only for use in difficulty packet after exiting to raid map
    void SetDungeonDifficulty(Difficulty dungeon_difficulty) { m_dungeonDifficulty = dungeon_difficulty; }
    void SetRaidDifficulty(Difficulty raid_difficulty) { m_raidDifficulty = raid_difficulty; }
    void StoreRaidMapDifficulty() { m_raidMapDifficulty = GetMap()->GetDifficulty(); }

    bool UpdateSkill(uint32 skill_id, uint32 step);
    bool UpdateSkillPro(uint16 SkillId, int32 Chance, uint32 step);

    bool UpdateCraftSkill(uint32 spellid);
    bool UpdateGatherSkill(uint32 SkillId, uint32 SkillValue, uint32 RedLevel, uint32 Multiplicator = 1);
    bool UpdateFishingSkill();

    [[nodiscard]] uint32 GetBaseDefenseSkillValue() const { return GetBaseSkillValue(SKILL_DEFENSE); }
    [[nodiscard]] uint32 GetBaseWeaponSkillValue(WeaponAttackType attType) const;

    uint32 GetSpellByProto(ItemTemplate* proto);

    float GetHealthBonusFromStamina();
    float GetManaBonusFromIntellect();

    bool UpdateStats(Stats stat) override;
    bool UpdateAllStats() override;
    void ApplySpellPenetrationBonus(int32 amount, bool apply);
    void UpdateResistances(uint32 school) override;
    void UpdateArmor() override;
    void UpdateMaxHealth() override;
    void UpdateMaxPower(Powers power) override;
    void ApplyFeralAPBonus(int32 amount, bool apply);
    void UpdateAttackPowerAndDamage(bool ranged = false) override;
    void UpdateShieldBlockValue();
    void ApplySpellPowerBonus(int32 amount, bool apply);
    void ApplySpellDamageBonus(int32 amount, bool apply);
    void ApplySpellHealingBonus(int32 amount, bool apply);
    void UpdateSpellDamageAndHealingBonus();
    void ApplyRatingMod(CombatRating cr, int32 value, bool apply);
    void UpdateRating(CombatRating cr);
    void UpdateAllRatings();

    void CalculateMinMaxDamage(WeaponAttackType attType, bool normalized, bool addTotalPct, float& minDamage, float& maxDamage, uint8 damageIndex) override;

    void UpdateDefenseBonusesMod();
    inline void RecalculateRating(CombatRating cr) { ApplyRatingMod(cr, 0, true);}
    float GetMeleeCritFromAgility();
    void GetDodgeFromAgility(float& diminishing, float& nondiminishing);
    [[nodiscard]] float GetMissPercentageFromDefence() const;
    float GetSpellCritFromIntellect();
    float OCTRegenHPPerSpirit();
    float OCTRegenMPPerSpirit();
    [[nodiscard]] float GetRatingMultiplier(CombatRating cr) const;
    [[nodiscard]] float GetRatingBonusValue(CombatRating cr) const;
    uint32 GetBaseSpellPowerBonus() { return m_baseSpellPower; }
    uint32 GetBaseSpellDamageBonus() { return m_baseSpellDamage; }
    uint32 GetBaseSpellHealingBonus() { return m_baseSpellHealing; }
    [[nodiscard]] int32 GetSpellPenetrationItemMod() const { return m_spellPenetrationItemMod; }

    [[nodiscard]] float GetExpertiseDodgeOrParryReduction(WeaponAttackType attType) const;
    void UpdateBlockPercentage();
    void UpdateCritPercentage(WeaponAttackType attType);
    void UpdateAllCritPercentages();
    void UpdateParryPercentage();
    void UpdateDodgePercentage();
    void UpdateMeleeHitChances();
    void UpdateRangedHitChances();
    void UpdateSpellHitChances();

    void UpdateAllSpellCritChances();
    void UpdateSpellCritChance(uint32 school);
    void UpdateArmorPenetration(int32 amount);
    void UpdateExpertise(WeaponAttackType attType);
    void ApplyManaRegenBonus(int32 amount, bool apply);
    void ApplyHealthRegenBonus(int32 amount, bool apply);
    void UpdateManaRegen();
    void UpdateEnergyRegen();
    void UpdateRuneRegen(RuneType rune);

    [[nodiscard]] ObjectGuid GetLootGUID() const { return m_lootGuid; }
    void SetLootGUID(ObjectGuid guid) { m_lootGuid = guid; }

    void RemovedInsignia(Player* looterPlr);

    [[nodiscard]] WorldSession* GetSession() const { return m_session; }
    void SetSession(WorldSession* sess) { m_session = sess; }

    void BuildCreateUpdateBlockForPlayer(UpdateData* data, Player* target) override;
    void DestroyForPlayer(Player* target, bool onDeath = false) const override;
    void SendLogXPGain(uint32 GivenXP, Unit* victim, uint32 BonusXP, bool recruitAFriend = false, float group_rate = 1.0f);

    // notifiers
    void SendAttackSwingCantAttack();
    void SendAttackSwingCancelAttack();
    void SendAttackSwingDeadTarget();
    void SendAttackSwingNotInRange();
    void SendAttackSwingBadFacingAttack();
    void SendAutoRepeatCancel(Unit* target);
    void SendExplorationExperience(uint32 Area, uint32 Experience);

    void SendDungeonDifficulty(bool IsInGroup);
    void SendRaidDifficulty(bool IsInGroup, int32 forcedDifficulty = -1);
    static void ResetInstances(ObjectGuid guid, uint8 method, bool isRaid);
    void SendResetInstanceSuccess(uint32 MapId);
    void SendResetInstanceFailed(InstanceResetFailureReason reason, uint32 MapId);
    void SendResetFailedNotify(uint32 mapid);

    bool UpdatePosition(float x, float y, float z, float orientation, bool teleport = false) override;
    bool UpdatePosition(Position const& pos, bool teleport = false) { return UpdatePosition(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(), pos.GetOrientation(), teleport); }

    void ProcessTerrainStatusUpdate() override;

    void SendMessageToSet(WorldPacket const* data, bool self) const override;
    void SendMessageToSetInRange(WorldPacket const* data, float dist, bool self) const override;
    void SendMessageToSet(WorldPacket const* data, Player const* skipped_rcvr) const override;
    void SendTeleportAckPacket();

    [[nodiscard]] Corpse* GetCorpse() const;
    void SpawnCorpseBones(bool triggerSave = true);
    Corpse* CreateCorpse();
    void RemoveCorpse();
    void KillPlayer();
    static void OfflineResurrect(ObjectGuid const& guid, CharacterDatabaseTransaction trans);
    [[nodiscard]] bool HasCorpse() const { return _corpseLocation.GetMapId() != MAPID_INVALID; }
    [[nodiscard]] WorldLocation GetCorpseLocation() const { return _corpseLocation; }
    uint32 GetResurrectionSpellId();
    void ResurrectPlayer(float restore_percent, bool applySickness = false);
    void BuildPlayerRepop();
    void RepopAtGraveyard();

    void SendDurabilityLoss();
    void DurabilityLossAll(double percent, bool inventory);
    void DurabilityLoss(Item* item, double percent);
    void DurabilityPointsLossAll(int32 points, bool inventory);
    void DurabilityPointsLoss(Item* item, int32 points);
    void DurabilityPointLossForEquipSlot(EquipmentSlots slot);
    uint32 DurabilityRepairAll(bool cost, float discountMod, bool guildBank);
    uint32 DurabilityRepair(uint16 pos, bool cost, float discountMod, bool guildBank);

    void UpdateMirrorTimers();
    void StopMirrorTimers()
    {
        StopMirrorTimer(FATIGUE_TIMER);
        StopMirrorTimer(BREATH_TIMER);
        StopMirrorTimer(FIRE_TIMER);
    }
    bool IsMirrorTimerActive(MirrorTimerType type) { return m_MirrorTimer[type] == getMaxTimer(type); }

    bool CanJoinConstantChannelInZone(ChatChannelsEntry const* channel, AreaTableEntry const* zone);

    void JoinedChannel(Channel* c);
    void LeftChannel(Channel* c);
    void CleanupChannels();
    void ClearChannelWatch();
    void UpdateLFGChannel();
    void UpdateLocalChannels(uint32 newZone);

    void UpdateDefense();
    void UpdateWeaponSkill(Unit* victim, WeaponAttackType attType, Item* item = nullptr);
    void UpdateCombatSkills(Unit* victim, WeaponAttackType attType, bool defence, Item* item = nullptr);

    // MergedWorlds stage 6 chunk 6.5 (W7): newVal is the TRAINED value.  On a line that goes by level a call that is not an explicit change of the
    // value (explicitValue false: a spell's learn or unlearn, a default grant, a module passing back what a getter returned) never lowers the trained
    // value; a GM command passes true.  Removing (newVal 0) always removes
    void SetSkill(uint16 id, uint16 step, uint16 currVal, uint16 maxVal, bool explicitValue = false);
    // The trained value (character_skills.value): above the maximum on a line held by the level; GetPureSkillValue and the other getters give the
    // value the line shows and counts (the update field's)
    [[nodiscard]] uint16 GetSkillTrainedValue(uint32 skill) const;
    // Stage 6 chunk 6.5b (D221): for a line whose trained value is the character's (MWClassMgr::IsCharacterTrainedSkill), the greatest value any class's
    // parked row holds for it (read at the login and at the switch's reload, before the skills load); 0 for any other line or none.  _LoadSkills and
    // SetSkill's add branch raise such a line to it, so it is live with the greatest value the character holds in any row.  The player's own thread
    [[nodiscard]] uint16 GetParkedSkillBest(uint32 skill) const;
    // A line whose maximum goes by the level (the test UpdateSkillsForLevel makes: SkillRaceClassInfo range by level) with a maximum above 1: it shows
    // and counts min(trained, maximum).  Profession, language and one-point lines are never held
    [[nodiscard]] bool IsSkillHeldToMax(uint32 skill, uint16 maxVal) const;
    [[nodiscard]] uint16 GetMaxSkillValue(uint32 skill) const;        // max + perm. bonus + temp bonus
    [[nodiscard]] uint16 GetPureMaxSkillValue(uint32 skill) const;    // max
    [[nodiscard]] uint16 GetSkillValue(uint32 skill) const;           // skill value + perm. bonus + temp bonus
    [[nodiscard]] uint16 GetBaseSkillValue(uint32 skill) const;       // skill value + perm. bonus
    [[nodiscard]] uint16 GetPureSkillValue(uint32 skill) const;       // skill value
    [[nodiscard]] int16 GetSkillPermBonusValue(uint32 skill) const;
    [[nodiscard]] int16 GetSkillTempBonusValue(uint32 skill) const;
    [[nodiscard]] uint16 GetSkillStep(uint16 skill) const;            // 0...6
    [[nodiscard]] bool HasSkill(uint32 skill) const;
    void learnSkillRewardedSpells(uint32 id, uint32 value);

    WorldLocation& GetTeleportDest() { return teleportStore_dest; }
    [[nodiscard]] bool IsBeingTeleported() const { return mSemaphoreTeleport_Near != 0 || mSemaphoreTeleport_Far != 0; }
    [[nodiscard]] bool IsBeingTeleportedNear() const { return mSemaphoreTeleport_Near != 0; }
    [[nodiscard]] bool IsBeingTeleportedFar() const { return mSemaphoreTeleport_Far != 0; }
    void SetSemaphoreTeleportNear(time_t tm) { mSemaphoreTeleport_Near = tm; }
    void SetSemaphoreTeleportFar(time_t tm) { mSemaphoreTeleport_Far = tm; }
    [[nodiscard]] time_t GetSemaphoreTeleportNear() const { return mSemaphoreTeleport_Near; }
    [[nodiscard]] time_t GetSemaphoreTeleportFar() const { return mSemaphoreTeleport_Far; }
    void ProcessDelayedOperations();
    [[nodiscard]] uint32 GetDelayedOperations() const { return m_DelayedOperations; }
    void ScheduleDelayedOperation(uint32 operation)
    {
        if (operation < DELAYED_END)
            m_DelayedOperations |= operation;
    }

    void CheckAreaExploreAndOutdoor();

    static TeamId TeamIdForRace(uint8 race);
    [[nodiscard]] TeamId GetTeamId(bool original = false) const { return original ? TeamIdForRace(getRace(true)) : m_team; };
    void SetFactionForRace(uint8 race);
    void setTeamId(TeamId teamid) { m_team = teamid; };

    void InitDisplayIds();

    bool IsAtGroupRewardDistance(WorldObject const* pRewardSource) const;
    bool IsAtLootRewardDistance(WorldObject const* pRewardSource) const;
    bool IsAtRecruitAFriendDistance(WorldObject const* pOther) const;
    void RewardPlayerAndGroupAtKill(Unit* victim, bool isBattleGround);
    void RewardPlayerAndGroupAtEvent(uint32 creature_id, WorldObject* pRewardSource);
    bool isHonorOrXPTarget(Unit* victim) const;

    bool GetsRecruitAFriendBonus(bool forXP);
    uint8 GetGrantableLevels() { return m_grantableLevels; }
    void SetGrantableLevels(uint8 val) { m_grantableLevels = val; }

    ReputationMgr&       GetReputationMgr()       { return *m_reputationMgr; }
    [[nodiscard]] ReputationMgr const& GetReputationMgr() const { return *m_reputationMgr; }
    [[nodiscard]] ReputationRank GetReputationRank(uint32 faction_id) const;
    void RewardReputation(Unit* victim);
    void RewardReputation(Quest const* quest);

    float CalculateReputationGain(ReputationSource source, uint32 creatureOrQuestLevel, float rep, int32 faction, bool noQuestBonus = false);

    void UpdateSkillsForLevel();
    void UpdateSkillsToMaxSkillsForLevel();             // for .levelup
    void ModifySkillBonus(uint32 skillid, int32 val, bool talent);

    /**
     * A talent point boost.
     * Usage:
     * 1). Hot update situation (occurred when character is online, like PlayerScript:OnAchiComplete):
     *     Right after calling this function, character can reward talent points by calling function player->InitTalentForLevel().
     *
     * 2). Data initing situation (like PlayerScript:OnLoadFromDB)
     */
    void RewardExtraBonusTalentPoints(uint32 bonusTalentPoints);

    /*********************************************************/
    /***                  PVP SYSTEM                       ***/
    /*********************************************************/
    void UpdateHonorFields();
    bool RewardHonor(Unit* victim, uint32 groupsize, int32 honor = -1, bool awardXP = true);
    [[nodiscard]] uint32 GetHonorPoints() const { return GetUInt32Value(PLAYER_FIELD_HONOR_CURRENCY); }
    [[nodiscard]] uint32 GetArenaPoints() const { return GetUInt32Value(PLAYER_FIELD_ARENA_CURRENCY); }
    void ModifyHonorPoints(int32 value, CharacterDatabaseTransaction trans = CharacterDatabaseTransaction(nullptr));      //! If trans is specified, honor save query will be added to trans
    void ModifyArenaPoints(int32 value, CharacterDatabaseTransaction trans = CharacterDatabaseTransaction(nullptr));      //! If trans is specified, arena point save query will be added to trans
    [[nodiscard]] uint32 GetMaxPersonalArenaRatingRequirement(uint32 minarenaslot) const;
    void SetHonorPoints(uint32 value);
    void SetArenaPoints(uint32 value);

    // duel health and mana reset methods
    void SaveHealthBeforeDuel()     { healthBeforeDuel = GetHealth(); }
    void SaveManaBeforeDuel()       { manaBeforeDuel = GetPower(POWER_MANA); }
    void RestoreHealthAfterDuel()   { SetHealth(healthBeforeDuel); }
    void RestoreManaAfterDuel()     { SetPower(POWER_MANA, manaBeforeDuel); }

    //End of PvP System

    [[nodiscard]] inline SpellCooldowns GetSpellCooldowns() const { return m_spellCooldowns; }

    void SetDrunkValue(uint8 newDrunkValue, uint32 itemId = 0);
    [[nodiscard]] uint8 GetDrunkValue() const { return GetByteValue(PLAYER_BYTES_3, 1); }
    // MergedWorlds (Nathan 2026-11-22): the character's own sex.  getGender() is the shown display's (Unit::SetDisplayId sets it from the
    // model's creature_model_info), so under an opposite sex look it's the look's: whatever picks a look or asks the character's sex uses this
    [[nodiscard]] uint8 GetNativeGender() const { return GetByteValue(PLAYER_BYTES_3, PLAYER_BYTES_3_OFFSET_GENDER); }
    [[nodiscard]] int32 GetFakeDrunkValue() const { return GetInt32Value(PLAYER_FAKE_INEBRIATION); }
    void UpdateInvisibilityDrunkDetect();
    static DrunkenState GetDrunkenstateByValue(uint8 value);

    [[nodiscard]] uint32 GetDeathTimer() const { return m_deathTimer; }
    [[nodiscard]] uint32 GetCorpseReclaimDelay(bool pvp) const;
    void UpdateCorpseReclaimDelay();
    int32 CalculateCorpseReclaimDelay(bool load = false);
    void SendCorpseReclaimDelay(uint32 delay);

    [[nodiscard]] uint32 GetShieldBlockValue() const override;                 // overwrite Unit version (virtual)
    [[nodiscard]] bool CanParry() const { return m_canParry; }
    void SetCanParry(bool value);
    [[nodiscard]] bool CanBlock() const { return m_canBlock; }
    void SetCanBlock(bool value);
    [[nodiscard]] bool CanTitanGrip() const { return m_canTitanGrip; }
    void SetCanTitanGrip(bool value);
    [[nodiscard]] bool CanTameExoticPets() const { return IsGameMaster() || HasAuraType(SPELL_AURA_ALLOW_TAME_PET_TYPE); }

    void SetRegularAttackTime();

    void HandleBaseModFlatValue(BaseModGroup modGroup, float amount, bool apply);
    void ApplyBaseModPctValue(BaseModGroup modGroup, float pct);

    void SetBaseModFlatValue(BaseModGroup modGroup, float val);
    void SetBaseModPctValue(BaseModGroup modGroup, float val);

    void UpdateDamageDoneMods(WeaponAttackType attackType, int32 skipEnchantSlot = -1) override;
    void UpdateBaseModGroup(BaseModGroup modGroup);

    [[nodiscard]] float GetBaseModValue(BaseModGroup modGroup, BaseModType modType) const;
    [[nodiscard]] float GetTotalBaseModValue(BaseModGroup modGroup) const;

    void _ApplyAllStatBonuses();
    void _RemoveAllStatBonuses();

    void ResetAllPowers();

    void CastAllObtainSpells();
    void ApplyItemObtainSpells(Item* item, bool apply);
    void UpdateItemObtainSpells(Item* item, uint8 bag, uint8 slot);

    SpellSchoolMask GetMeleeDamageSchoolMask(WeaponAttackType attackType = BASE_ATTACK, uint8 damageIndex = 0) const override;

    void UpdateWeaponDependentAuras(WeaponAttackType attackType);
    void ApplyItemDependentAuras(Item* item, bool apply);

    bool CheckAttackFitToAuraRequirement(WeaponAttackType attackType, AuraEffect const* aurEff) const override;

    void UpdateWeaponDependentCritAuras(WeaponAttackType attackType);
    void UpdateAllWeaponDependentCritAuras();

    void _ApplyItemMods(Item* item, uint8 slot, bool apply);
    void _RemoveAllItemMods();
    void _ApplyAllItemMods();
    void _ApplyAllLevelScaleItemMods(bool apply);
    void _ApplyItemBonuses(ItemTemplate const* proto, uint8 slot, bool apply, bool only_level_scale = false);
    void _ApplyWeaponDamage(uint8 slot, ItemTemplate const* proto, ScalingStatValuesEntry const* ssv, bool apply);
    void _ApplyAmmoBonuses();
    bool EnchantmentFitsRequirements(uint32 enchantmentcondition, int8 slot);
    void ToggleMetaGemsActive(uint8 exceptslot, bool apply);
    void CorrectMetaGemEnchants(uint8 slot, bool apply);
    void InitDataForForm(bool reapplyMods = false);

    void ApplyItemEquipSpell(Item* item, bool apply, bool form_change = false);
    void ApplyEquipSpell(SpellInfo const* spellInfo, Item* item, bool apply, bool form_change = false);
    void UpdateEquipSpellsAtFormChange();
    void CastItemCombatSpell(Unit* target, WeaponAttackType attType, uint32 procVictim, uint32 procEx);
    void CastItemUseSpell(Item* item, SpellCastTargets const& targets, uint8 cast_count, uint32 glyphIndex);
    void CastItemCombatSpell(Unit* target, WeaponAttackType attType, uint32 procVictim, uint32 procEx, Item* item, ItemTemplate const* proto);

    void SendEquipmentSetList();
    void SetEquipmentSet(uint32 index, EquipmentSet eqset);
    void DeleteEquipmentSet(uint64 setGuid);

    void SendInitWorldStates(uint32 zoneId, uint32 areaId);
    void SendUpdateWorldState(uint32 variable, uint32 value) const;
    void SendDirectMessage(WorldPacket const* data) const;
    void SendBGWeekendWorldStates();
    void SendBattlefieldWorldStates();

    void GetAurasForTarget(Unit* target, bool force = false);

    PlayerMenu* PlayerTalkClass;
    std::vector<ItemSetEffect*> ItemSetEff;

    void SendLoot(ObjectGuid guid, LootType loot_type);
    void SendLootError(ObjectGuid guid, LootError error);
    void SendLootRelease(ObjectGuid guid);
    void SendNotifyLootItemRemoved(uint8 lootSlot);
    void SendNotifyLootMoneyRemoved();

    /*********************************************************/
    /***               BATTLEGROUND SYSTEM                 ***/
    /*********************************************************/

    [[nodiscard]] bool InBattleground() const { return m_bgData.bgInstanceID != 0; }
    [[nodiscard]] bool InBattlefield() const;   // True if the player is in Wintergrasp and it's war time.
    [[nodiscard]] bool InArena() const;
    [[nodiscard]] uint32 GetBattlegroundId() const { return m_bgData.bgInstanceID; }
    [[nodiscard]] BattlegroundTypeId GetBattlegroundTypeId() const { return m_bgData.bgTypeID; }
    [[nodiscard]] uint32 GetCurrentBattlegroundQueueSlot() const { return m_bgData.bgQueueSlot; }
    [[nodiscard]] bool IsInvitedForBattlegroundInstance() const { return m_bgData.isInvited; }
    [[nodiscard]] bool IsCurrentBattlegroundRandom() const { return m_bgData.bgIsRandom; }
    BGData& GetBGData() { return m_bgData; }
    void SetBGData(BGData& bgdata) { m_bgData = bgdata; }
    [[nodiscard]] Battleground* GetBattleground(bool create = false) const;

    [[nodiscard]] bool InBattlegroundQueue(bool ignoreArena = false) const;
    [[nodiscard]] bool IsDeserter() const { return HasAura(26013); }

    [[nodiscard]] BattlegroundQueueTypeId GetBattlegroundQueueTypeId(uint32 index) const;
    [[nodiscard]] uint32 GetBattlegroundQueueIndex(BattlegroundQueueTypeId bgQueueTypeId) const;
    [[nodiscard]] bool IsInvitedForBattlegroundQueueType(BattlegroundQueueTypeId bgQueueTypeId) const;
    [[nodiscard]] bool InBattlegroundQueueForBattlegroundQueueType(BattlegroundQueueTypeId bgQueueTypeId) const;

    void SetBattlegroundId(uint32 id, BattlegroundTypeId bgTypeId, uint32 queueSlot, bool invited, bool isRandom, TeamId teamId);
    uint32 AddBattlegroundQueueId(BattlegroundQueueTypeId val);
    bool HasFreeBattlegroundQueueId() const;
    void RemoveBattlegroundQueueId(BattlegroundQueueTypeId val);
    void SetInviteForBattlegroundQueueType(BattlegroundQueueTypeId bgQueueTypeId, uint32 instanceId);
    bool IsInvitedForBattlegroundInstance(uint32 instanceId) const;

    [[nodiscard]] TeamId GetBgTeamId() const { return m_bgData.bgTeamId != TEAM_NEUTRAL ? m_bgData.bgTeamId : GetTeamId(); }

    void LeaveBattleground(Battleground* bg = nullptr);
    [[nodiscard]] bool CanJoinToBattleground(Battleground const* bg) const;
    bool CanReportAfkDueToLimit();
    void ReportedAfkBy(Player* reporter);
    void ClearAfkReports() { m_bgData.bgAfkReporter.clear(); }

    [[nodiscard]] bool GetBGAccessByLevel(BattlegroundTypeId bgTypeId) const;
    bool CanUseBattlegroundObject(GameObject* gameobject) const;
    [[nodiscard]] bool isTotalImmune() const;
    [[nodiscard]] bool CanCaptureTowerPoint() const;

    bool GetRandomWinner() { return m_IsBGRandomWinner; }
    void SetRandomWinner(bool isWinner);

    /*********************************************************/
    /***               OUTDOOR PVP SYSTEM                  ***/
    /*********************************************************/

    [[nodiscard]] OutdoorPvP* GetOutdoorPvP() const;
    // returns true if the player is in active state for outdoor pvp objective capturing, false otherwise
    bool IsOutdoorPvPActive();

    /*********************************************************/
    /***              ENVIROMENTAL SYSTEM                  ***/
    /*********************************************************/

    bool IsImmuneToEnvironmentalDamage();

    // MergedWorlds EQ levitation: under one of EQ's Levitate spells (their Hover effect is marked with MiscValue 57)
    [[nodiscard]] bool IsEQLevitating() const;
    // MergedWorlds: a map with no air anywhere (EQ's The Grey), set by the module on every map change.  The breath bar runs there as if the
    // player were under water, so they drown without water breathing
    void SetInAirlessZone(bool isAirless);
    [[nodiscard]] bool IsInAirlessZone() const { return _isInAirlessZone; }
    // MergedWorlds EQ levitation: floating lifts a player into the exit trigger next to many zone-in points (see HandleAreaTriggerOpcode), so
    // a player who has just arrived counts as still at the zone-in until they have moved a little
    // The client reports a trigger only once, so one ignored there gets looked at again when they have moved off the spot
    void SetArrivedOnMap();
    [[nodiscard]] bool IsStillAtMapArrival() const { return _mapArrivalMovementLeft > 0.0f; }
    void SetIgnoredArrivalTrigger(uint32 triggerID) { _ignoredArrivalTriggerID = triggerID; }
    uint32 EnvironmentalDamage(EnviromentalDamage type, uint32 damage);

    /*********************************************************/
    /***               FLOOD FILTER SYSTEM                 ***/
    /*********************************************************/

    struct ChatFloodThrottle
    {
        enum Index
        {
            REGULAR = 0,
            ADDON = 1,
            MAX
        };

        time_t Time = 0;
        uint32 Count = 0;
    };

    void UpdateSpeakTime(ChatFloodThrottle::Index index);
    [[nodiscard]] bool CanSpeak() const;

    /*********************************************************/
    /***                 VARIOUS SYSTEMS                   ***/
    /*********************************************************/
    void UpdateFallInformationIfNeed(MovementInfo const& minfo, uint16 opcode);
    SafeUnitPointer m_mover;
    WorldObject* m_seer;
    std::set<Unit*> m_isInSharedVisionOf;
    void SetFallInformation(uint32 time, float z)
    {
        m_lastFallTime = time;
        m_lastFallZ = z;
    }
    void HandleFall(MovementInfo const& movementInfo);

    [[nodiscard]] bool canFlyInZone(uint32 mapid, uint32 zone, SpellInfo const* bySpell);

    void SetClientControl(Unit* target, bool allowMove, bool packetOnly = false);

    void SetMover(Unit* target);

    void SetSeer(WorldObject* target) { m_seer = target; }
    WorldObject* GetSeer() const { return m_seer; }
    void SetViewpoint(WorldObject* target, bool apply);
    [[nodiscard]] WorldObject* GetViewpoint() const;
    Position const& GetSightPosition() const;
    void StopCastingCharm(Aura* except = nullptr);
    void StopCastingBindSight(Aura* except = nullptr);

    [[nodiscard]] uint32 GetSaveTimer() const { return m_nextSave; }
    void SetSaveTimer(uint32 timer) { m_nextSave = timer; }

    // Recall position
    uint32 m_recallMap;
    float  m_recallX;
    float  m_recallY;
    float  m_recallZ;
    float  m_recallO;
    void   SaveRecallPosition();

    void SetHomebind(WorldLocation const& loc, uint32 areaId);

    // Homebind coordinates
    uint32 m_homebindMapId;
    uint16 m_homebindAreaId;
    float m_homebindX;
    float m_homebindY;
    float m_homebindZ;

    [[nodiscard]] WorldLocation GetStartPosition() const;

    [[nodiscard]] WorldLocation const& GetEntryPoint() const { return m_entryPointData.joinPos; }
    void SetEntryPoint();

    // currently visible objects at player client
    std::vector<Unit*> m_newVisible; // pussywizard

    [[nodiscard]] bool HaveAtClient(WorldObject const* u) const;
    [[nodiscard]] bool HaveAtClient(ObjectGuid guid) const;

    [[nodiscard]] bool IsNeverVisible() const override;

    bool IsVisibleGloballyFor(Player const* player) const;

    void GetInitialVisiblePackets(Unit* target);
    void UpdateObjectVisibility(bool forced = true, bool fromUpdate = false) override;
    void UpdateVisibilityForPlayer(bool mapChange = false);
    void UpdateVisibilityOf(WorldObject* target);
    void UpdateTriggerVisibility();

    template<class T>
    void UpdateVisibilityOf(T* target, UpdateData& data, std::vector<Unit*>& visibleNow);

    uint8 m_forced_speed_changes[MAX_MOVE_TYPE];

    [[nodiscard]] bool HasAtLoginFlag(AtLoginFlags f) const { return m_atLoginFlags & f; }
    void SetAtLoginFlag(AtLoginFlags f) { m_atLoginFlags |= f; }
    void RemoveAtLoginFlag(AtLoginFlags flags, bool persist = false);

    bool IsUsingLfg();
    bool inRandomLfgDungeon();

    typedef std::set<uint32> DFQuestsDoneList;
    DFQuestsDoneList m_DFQuests;

    // Temporarily removed pet cache
    // MergedWorlds 24-P3 (THREAD 4, Rev 1 Must A1): the stock number is the focused bucket's entry of the temporary-unsummon list, so every stock
    // and module caller keeps "the pet the player gets back on the bar".  While MW.ClassPets.Enable is 0 the focused bucket is always the
    // character bucket and this is stock's one number
    [[nodiscard]] uint32 GetTemporaryUnsummonedPetNumber() const { return m_mwTempUnsummoned[m_mwFocusedBucket].petNumber; }
    void SetTemporaryUnsummonedPetNumber(uint32 petnumber) { m_mwTempUnsummoned[m_mwFocusedBucket].petNumber = petnumber; m_mwTempUnsummoned[m_mwFocusedBucket].waitsForTrigger = false; }
    void UnsummonPetTemporaryIfAny();
    void ResummonPetTemporaryUnSummonedIfAny();
    // MergedWorlds 24-P6 core (C1, spec 3.7, D989, Q-N): the place rule applied now, the one call a module makes where it put the character's pet
    // away for a game form (its arrival, a login in the form), in place of UnsummonPetTemporaryIfAny.  Key 0: UnsummonPetTemporaryIfAny exactly.
    // Key 1: every live class pet whose class is not usable here is put away into its bucket's entry, the others stay out, then the usable
    // buckets' put-away pets come back (not while teleporting: the ack's resummon does it on the new map).  Never before the player is in world.
    // The count put away
    uint32 ApplyClassPetPlaceRule();
    // C1: the seated class's place: the bucket's class (its seat's, else its put-away entry's, else its live pet's) is usable here
    // (_IsClassPetPlaceUsable).  Not a promise that a put-away pet comes back: the resummon judges its own entry.  Key 0: always true
    [[nodiscard]] bool IsClassPetBucketUsableHere(uint8 bucket) const;
    // C2 (Lane Core M3, Q-N): one bucket's put-away pet brought back by _ResummonClassPets' own rule (its per-bucket body): seated, usable here,
    // not IsPetNeedBeTemporaryUnsummoned, a live bucket skipped, the entry cleared as its load starts, focused when the pet slot is free and the
    // focused bucket keeps no entry of its own (Q-U), else held.  askCanResummon false: the caller answered CanResummonPet itself (mod-everquest's
    // item pet).  Key 0: false, nothing done.  True when the pet loaded
    bool ResummonTempUnsummonedPet(uint8 bucket, bool askCanResummon = true);
    [[nodiscard]] bool IsPetNeedBeTemporaryUnsummoned() const { return GetSession()->PlayerLogout() || !IsInWorld() || !IsAlive() || (IsMounted() && EQMount::IsRidingEQHorse(this) == false)/*+in flight*/ || GetVehicle() || IsBeingTeleported(); }
    bool CanResummonPet(uint32 spellid);

    // MergedWorlds 24-P3 multi-pet (BUILD-PLAN-24P3 Rev 0 section 3, Rev 1 A.1; SHARED "Class pets (24-P3)").  A bucket is a pet's owning class:
    // 0-2 the seat (Primary, Secondary, Bonus) whose class owns it, 3 the character bucket (no seated owner).  One live class pet (a Pet the player
    // owns) per bucket: the focused one (GetPet(), SUMMON_SLOT_PET, UNIT_FIELD_SUMMON, PetStable::CurrentPet) and the held ones (Pet::IsMWHeld,
    // PetStable::ClassPets, slot 101).  Every call here runs on the player's map thread, or on the world thread while every map is idle (THREAD
    // R-T1 as amended: the stable opcodes, CMSG_PET_ABANDON, rename, set action, request pet info, LogoutPlayer, GM commands).  Lookups are by
    // guid on the player's map (R-T4).  While MW.ClassPets.Enable is 0 every bucket answer is the character bucket, so a summon replaces as stock
    // and no pet is ever held
    struct MWTempUnsummonedPet
    {
        uint32 petNumber = 0;           // 0: no entry
        uint32 spellId = 0;             // UNIT_CREATED_BY_SPELL at the put-away (the focused bucket's resummon asks GetLastPetSpell, as stock)
        uint8 world = MW_CLASS_WORLD_NONE;  // the bucket's class at the put-away (the resummon brings it back only while it is still seated)
        uint32 key = 0;
        // 24-P6 (Q-I; Lane Two 2026-12-21): a held pet put away for being out of range comes back only at the next resummon trigger (a dismount, a
        // teleport's ack, a vehicle's exit): a module's own poll leaves the entry alone while this is set.  _ResummonClassPets clears it
        bool waitsForTrigger = false;
    };
    [[nodiscard]] static bool IsClassPetsEnabled() { return s_mwClassPetsEnabled; }
    static void LoadClassPetsConfig();          // MW.ClassPets.Enable, at startup only (World::LoadConfigSettings)
    [[nodiscard]] uint8 BucketForClass(uint8 world, uint32 key) const;
    // The bucket a pet made by spellId would take now (Pet::ResolveMWClassOwner's rule, so it agrees with the stamp the summon gives)
    [[nodiscard]] uint8 BucketForSpell(uint32 spellId, uint32 creatureEntry = 0, PetType type = SUMMON_PET) const;
    [[nodiscard]] uint8 BucketForPet(Pet const* pet) const;       // its stamp, else resolved now
    [[nodiscard]] uint8 BucketForMinion(Minion* minion) const;    // a Pet by BucketForPet; a guardian pet by its UNIT_CREATED_BY_SPELL
    [[nodiscard]] Pet* GetClassPet(uint8 bucket) const;           // the live class pet of the bucket (focused or held), or null
    // A pet of the bucket is out: its live class pet, or the focused guardian pet (a Water Elemental: no Pet, never held) of that bucket
    [[nodiscard]] bool HasClassPetInBucket(uint8 bucket) const;
    // The cast checks' ALREADY_HAVE_SUMMON test (M1 row 1): the spell's bucket has a pet out; the character bucket keeps stock's "a pet is out"
    [[nodiscard]] bool HasPetBlockingSummon(uint32 spellId, uint32 creatureEntry = 0) const;
    [[nodiscard]] bool IsClassPet(ObjectGuid guid) const;         // the guid is a live class pet of this player (no dereference)
    [[nodiscard]] bool IsHeldClassPet(Pet const* pet) const;      // a held class pet of this player, listed in its bucket
    [[nodiscard]] bool HasAnyLiveClassPet() const;
    [[nodiscard]] std::vector<Pet*> GetClassPets() const;         // focused first, then the held ones by seat
    void ForEachClassPet(std::function<void(Pet*)> const& fn);   // over a copy (fn may remove the pet)
    // Every live class pet removed with mode (held ones save slot 101 at PET_SAVE_AS_CURRENT), then, for NOT_IN_SLOT, every bucket's put-away entry
    // goes to slot 100 (Rev 1 A.6, A.7).  The callers that mean "all": death, repop, logout
    void RemoveAllClassPets(PetSaveMode mode, bool returnreagent = false);
    // 24-P3b (A.6, T1, T2): only the buckets of bucketMask (1 << bucket); liveOnly: live pets only, no put-away entry touched (the spec swap).
    // With the mask short of MW_PET_BUCKET_MASK_ALL a handover marked by the focused pet's removal stays
    void RemoveClassPetsOfBuckets(uint8 bucketMask, PetSaveMode mode, bool returnreagent, bool liveOnly);
    // 24-P3b (Rev 0 2.2 rows 2-5, 7, 8): the HUNTER_PET row in ClassPets (a held hunter pet, live or put away); the hunter bucket's pet as the
    // stable sees it (CurrentPet if a hunter pet, else the held one, else the one unslotted hunter pet); a WoW Hunter is seated (gate on)
    [[nodiscard]] PetStable::PetInfo const* GetHeldHunterPetInfo() const;
    [[nodiscard]] PetStable::PetInfo const* FindHunterPetInfo() const;
    [[nodiscard]] bool HasHunterPetBucket() const;
    // 24-P3b (row 7, Q-4): a tame (Tame Beast, EffectCreateTamedPet, GM .pet create) is refused while the hunter bucket has a pet; stockRefused
    // with the gate off or no Hunter seated
    [[nodiscard]] bool IsTameRefused(uint32 spellId, bool stockRefused) const;
    // 24-P3b (row 12): a deleted pet number leaves ClassPets and the put-away entries
    void ForgetClassPetNumber(uint32 petNumber);
    // The held pet takes the focus; the focused one (if any) is held.  Both rows saved in one transaction (THREAD 3, Q-J).  False: not a live
    // held class pet of this player
    bool SetFocusedPet(ObjectGuid guid);
    [[nodiscard]] MWTempUnsummonedPet const& GetTempUnsummonedPet(uint8 bucket) const { return m_mwTempUnsummoned[bucket < MAX_MW_PET_BUCKETS ? bucket : MW_PET_BUCKET_CHARACTER]; }
    [[nodiscard]] bool HasAnyTempUnsummonedPet() const;
    [[nodiscard]] uint8 GetFocusedPetBucket() const { return m_mwFocusedBucket; }
    [[nodiscard]] bool IsClassPetHandoverPending() const { return m_mwFocusHandoverPending; }
    // The put-away entry of the pet's bucket (SavePetToDB's demotion, THREAD 3: two buckets never demote each other)
    [[nodiscard]] uint32 GetTempUnsummonedPetNumberFor(Pet const* pet) const;
    // M1 row 4: another bucket's focused pet is held before this bucket's summon.  The answer says what was held, for _UndoHoldFocusedPet
    struct MWFocusHold
    {
        ObjectGuid demoted;                     // the live focused pet held
        uint32 putAwayNumber = 0;               // the focused bucket's put-away pet whose PetInfo moved CurrentPet -> ClassPets
    };
    MWFocusHold _HoldFocusedPetFor(uint8 bucket);
    void _UndoHoldFocusedPet(MWFocusHold const& hold);   // a summon that failed after the hold: the held pet takes the focus back
    MWFocusHold _HoldForTame(uint32 spellId);   // 24-P3b (row 7): another bucket's focused pet held before a tame; undone by _UndoHoldFocusedPet
    void _OnClassPetMinion(Pet* pet, bool apply);   // Unit::SetMinion: the live class pet list
    // One live class pet put away temporarily (its entry recorded), as UnsummonPetTemporaryIfAny; outOfRange: the entry waits for a trigger
    void _TempUnsummonClassPet(Pet* pet, bool outOfRange = false);
    void _RecordTempUnsummonedPet(uint8 bucket, uint32 petNumber, uint32 spellId, uint8 world, uint32 key);
    void _UpdateClassPetHandover();             // Player::Update: the deferred handover (Rev 1 A.5)
    void _MarkClassPetHandover();               // the focused guardian pet (no Pet) left the slot: the handover, if a held pet is out
    bool _UnsummonSlotGuardian();               // review r1: a dismiss-first guardian on the frame (no pet slot) replaced; true if one was
    bool _SetDismissFirstCast(bool on) { bool const was = m_mwDismissFirstCast; m_mwDismissFirstCast = on; return was; }   // review r1 (Spell::_cast)
    void _NoteSlotGuardian(Unit const* minion);  // review r1: a non-Pet guardian took the frame inside a dismiss-first cast (SetMinion)
    void _ResummonClassPets();                  // ResummonPetTemporaryUnSummonedIfAny with MW.ClassPets.Enable on (Rev 1 A.4)
    // 24-P6 C2 (M3): _ResummonClassPets' per-bucket body; focusedBucketRefused is the loop's state (A.4 step 6, review P3a-2), read and set
    bool _ResummonTempUnsummonedPet(uint8 bucket, bool askCanResummon, bool& focusedBucketRefused);
    void _LoadClassPets();                      // LoadPet with MW.ClassPets.Enable on (Rev 1 C.5)
    void _ClearClassPetState();                 // the temporary list, the focus bucket and the handover (ReloadProfileFromDB)
    [[nodiscard]] uint8 _ClassPetBucket(ObjectGuid guid) const;   // the bucket that lists the guid, MAX_MW_PET_BUCKETS for none
    [[nodiscard]] bool _IsPetNumberLive(uint32 petNumber) const;  // a live class pet (focused or held) has the number (Rev 1 C.3)
    // A stable row's bucket by its stamp (resolved now when it has none); seated: its class is seated, or it has no class (the character bucket)
    // resolvedWorld (optional): the world its bucket was resolved from (the stamp, else the owner rule now; MW_CLASS_WORLD_NONE for none)
    [[nodiscard]] uint8 _PetInfoBucket(PetStable::PetInfo const& info, bool& seated, uint8* resolvedWorld = nullptr) const;
    // The interim place rule (spec 3.7, Rev 1 A.4 step 3): in a game form only that form world's class pets (24-P6 C1b: not the character bucket,
    // not an entry of no known class); outside a form worlds 0 and 5, the character bucket and an entry of no known class
    [[nodiscard]] bool _IsClassPetPlaceUsable(uint8 bucket, uint8 world) const;
    // row 4 (a)-(d); the pet saved (slot 101) into trans, or alone.  False (nothing changed): it cannot be listed in its bucket (another live pet
    // is listed there), so it is not held
    bool _DemoteFocusedPet(Pet* pet, CharacterDatabaseTransaction trans);

    // MergedWorlds 24-P3c (BUILD-PLAN-24P3c D.2-D.4; R1 D): 0x568 SMSG_MW_CLASS_PETS, the list of live class pets (kind 1; then, 8k C2, the
    // listed module guardians, kind 2), and 0x569 CMSG_MW_PET_FOCUS.  Nothing is ever sent while MW.ClassPets.Enable is 0 (MarkClassPetsDirty does
    // nothing).  A mark is sent from Player::Update after the map's next object update pass (the 0x558 rule), at most once an Update, and only when
    // its bytes differ from the last sent or a resend was asked (login and far-teleport arrival, a UI reload, a refused focus)
    struct MWClassPetWireEntry
    {
        ObjectGuid guid;
        uint8 kind = MW_CLASS_PETS_KIND_CLASS_PET;
        uint8 flags = 0;
        uint8 seat = MW_PET_BUCKET_CHARACTER;
        uint8 world = MW_CLASS_WORLD_NONE;
        uint32 classKey = 0;
        uint32 entry = 0;
    };
    void MarkClassPetsDirty(bool resend = false)
    {
        if (!s_mwClassPetsEnabled)
            return;
        m_mwClassPetsDirty = true;
        if (resend)
            m_mwClassPetsResend = m_mwPetBarsResend = true;
    }
    void BuildClassPetsEntries(std::vector<MWClassPetWireEntry>& entries);   // the list as 0x568 would carry it now (empty out of world)
    static void BuildClassPetsPacket(WorldPacket& data, std::vector<MWClassPetWireEntry> const& entries);
    [[nodiscard]] std::vector<uint8> const& GetClassPetsLastSent() const { return m_mwClassPetsLastSent; }
    [[nodiscard]] uint32 GetClassPetsSentCount() const { return m_mwClassPetsSentCount; }
    // D.3 step 4 (0x569 and .mwpet focus): not a live class pet, a module guardian, a charm holds the bar, already focused, else SetFocusedPet
    MWClassPetFocusResult RequestClassPetFocus(ObjectGuid guid);
    [[nodiscard]] static char const* GetClassPetFocusResultText(MWClassPetFocusResult result);
    // F.1 (spec 3.4, D986): the pet a spell of this player means.  Key 0: GetGuardianPet() / GetPet() exactly.  Key 1: the focused pet when no
    // seated class owns the spell or the focused pet's class does; else the live class pet of the first owning seat; else none
    [[nodiscard]] Guardian* GetGuardianPetForSpell(SpellInfo const* spellInfo) const;
    [[nodiscard]] Pet* GetPetForSpell(SpellInfo const* spellInfo) const;
    // E (B rows "hunter"): the live hunter pet, focused or held.  Key 0, or no WoW Hunter seated: GetPet()
    [[nodiscard]] Pet* GetHunterClassPet() const;
    // E (A rows): every live class pet; key 0 exactly { GetPet() } (empty when none)
    [[nodiscard]] std::vector<Pet*> GetClassPetsOrPet() const;
    // F.2: a live class pet of this player a pet command may name besides GetFirstControlled() (false while the key is 0)
    [[nodiscard]] bool IsClassPetsCommandTarget(Unit const* unit) const;
    void _SendClassPetsIfDue();                 // Player::Update
    // MergedWorlds T1631: 0x567 SMSG_MW_PET_BARS, every living class pet's bar, stance, autocast, spells and cooldowns.  Only while the player has two
    // groups of pets or more: two class pets, or one and a charmed creature or a module's pets; with one pet nothing is ever sent.  Built every
    // PET_BARS_INTERVAL_MS and sent when it differs from the last sent (cooldowns and the time left aside: those have their own messages), so no
    // change can be missed.  MW.ClassPets.Bars, at startup only
    static constexpr uint32 PET_BARS_INTERVAL_MS = 100;
    [[nodiscard]] static bool IsPetBarsEnabled() { return s_mwPetBarsEnabled; }
    [[nodiscard]] bool IsPetBarsActive() const { return m_mwPetBarsActive; }        // the client has bars now
    [[nodiscard]] bool HasCommandedCharm() const;                                   // the charm takes orders (no vehicle, nothing the player steers)
    void ResendPetBars() { m_mwPetBarsResend = true; }                              // after each order of 0x56F: the client sees what the server made of it
    void _SendPetBarsIfDue(uint32 diff);        // Player::Update
    [[nodiscard]] uint8 _SeatsOwningSpell(SpellInfo const* spellInfo) const;   // F.1 steps 1 and 2b: a mask of seats (1 << seat)

    void SendCinematicStart(uint32 CinematicSequenceId) const;
    void SendMovieStart(uint32 MovieId);

    uint32 DoRandomRoll(uint32 minimum, uint32 maximum);

    [[nodiscard]] uint16 GetMaxSkillValueForLevel() const;
    bool IsFFAPvP();
    bool IsPvP();

    /*********************************************************/
    /***                 INSTANCE SYSTEM                   ***/
    /*********************************************************/

    void UpdateHomebindTime(uint32 time);

    uint32 m_HomebindTimer;
    bool m_InstanceValid;
    void BindToInstance();
    void SetPendingBind(uint32 instanceId, uint32 bindTimer) { _pendingBindId = instanceId; _pendingBindTimer = bindTimer; }
    [[nodiscard]] bool HasPendingBind() const { return _pendingBindId > 0; }

    // MergedWorlds gm-summon: a GM's .summon into an instance names the copy the player is going to. Until the player is in it (or a
    // minute has passed) that copy is the map's destination for the player, whatever the player's or the group's binds say, and the
    // entry checks (raid group, the group inside, access requirements) let the player in as they do a GM
    void SetGMSummonInstance(uint32 mapId, uint32 instanceId);
    [[nodiscard]] uint32 GetGMSummonInstanceId(uint32 mapId) const;
    void ClearGMSummonInstance() { _gmSummonMapId = 0; _gmSummonInstanceId = 0; _gmSummonExpireTime = 0; }
    [[nodiscard]] uint32 GetPendingBind() const { return _pendingBindId; }
    void SendRaidInfo();
    void SendSavedInstances();
    void PrettyPrintRequirementsQuestList(std::vector<ProgressionRequirement const*> const& missingQuests) const;
    void PrettyPrintRequirementsAchievementsList(std::vector<ProgressionRequirement const*> const& missingAchievements) const;
    void PrettyPrintRequirementsItemsList(std::vector<ProgressionRequirement const*> const& missingItems) const;
    bool Satisfy(DungeonProgressionRequirements const* ar, uint32 target_map, bool report = false);
    bool CheckInstanceLoginValid();
    [[nodiscard]] bool CheckInstanceCount(uint32 instanceId) const;

    void AddInstanceEnterTime(uint32 instanceId, time_t enterTime)
    {
        if (_instanceResetTimes.find(instanceId) == _instanceResetTimes.end())
            _instanceResetTimes.insert(InstanceTimeMap::value_type(instanceId, enterTime + HOUR));
    }

    // last used pet number (for BG's)
    [[nodiscard]] uint32 GetLastPetNumber() const { return m_lastpetnumber; }
    void SetLastPetNumber(uint32 petnumber) { m_lastpetnumber = petnumber; }
    [[nodiscard]] uint32 GetLastPetSpell() const { return m_oldpetspell; }
    void SetLastPetSpell(uint32 petspell) { m_oldpetspell = petspell; }

    /*********************************************************/
    /***                   GROUP SYSTEM                    ***/
    /*********************************************************/

    Group* GetGroupInvite() { return m_groupInvite; }
    void SetGroupInvite(Group* group) { m_groupInvite = group; }
    Group* GetGroup() { return m_group.getTarget(); }
    [[nodiscard]] Group const* GetGroup() const { return (Group const*)m_group.getTarget(); }
    GroupReference& GetGroupRef() { return m_group; }
    void SetGroup(Group* group, int8 subgroup = -1);
    [[nodiscard]] uint8 GetSubGroup() const { return m_group.getSubGroup(); }
    [[nodiscard]] uint32 GetGroupUpdateFlag() const { return m_groupUpdateMask; }
    void SetGroupUpdateFlag(uint32 flag) { m_groupUpdateMask |= flag; }
    [[nodiscard]] uint64 GetAuraUpdateMaskForRaid() const { return m_auraRaidUpdateMask; }
    void SetAuraUpdateMaskForRaid(uint8 slot) { m_auraRaidUpdateMask |= (uint64(1) << slot); }
    Player* GetNextRandomRaidMember(float radius);
    [[nodiscard]] PartyResult CanUninviteFromGroup(ObjectGuid targetPlayerGUID = ObjectGuid::Empty) const;

    // Battleground Group System
    void SetBattlegroundOrBattlefieldRaid(Group* group, int8 subgroup = -1);
    void RemoveFromBattlegroundOrBattlefieldRaid();
    Group* GetOriginalGroup() { return m_originalGroup.getTarget(); }
    GroupReference& GetOriginalGroupRef() { return m_originalGroup; }
    [[nodiscard]] uint8 GetOriginalSubGroup() const { return m_originalGroup.getSubGroup(); }
    void SetOriginalGroup(Group* group, int8 subgroup = -1);

    void SetPassOnGroupLoot(bool bPassOnGroupLoot) { m_bPassOnGroupLoot = bPassOnGroupLoot; }
    [[nodiscard]] bool GetPassOnGroupLoot() const { return m_bPassOnGroupLoot; }

    MapReference& GetMapRef() { return m_mapRef; }

    // Set map to player and add reference
    void SetMap(Map* map) override;
    void ResetMap() override;

    bool CanTeleport() { return m_canTeleport; }
    void SetCanTeleport(bool value) { m_canTeleport = value; }
    bool CanKnockback() { return m_canKnockback; }
    void SetCanKnockback(bool value) { m_canKnockback = value; }

    bool isAllowedToLoot(Creature const* creature);

    [[nodiscard]] DeclinedName const* GetDeclinedNames() const { return m_declinedname; }
    // Stage 5 (chunk 5.1, D52; replaces chunk 4.4's "the block exists exactly when the class byte is the Death Knight"): every Player has a runes
    // block from its constructor to its destructor, so no rune accessor below can meet a null block whatever a fence, a hook or a script answers.
    // HasRunes() means "the Death Knight is an active WoW class" (GetWowClassRuleMask; before the class set is loaded, the class byte): only then
    // do the runes regenerate, show (PLAYER_RUNE_REGEN, InitRunes) or reach the client.  A path that is not fenced by the Death Knight's
    // IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_ABILITY) test asks this before it acts on runes
    [[nodiscard]] bool HasRunes() const;
    [[nodiscard]] uint8 GetRunesState() const { return m_runes->runeState; }
    [[nodiscard]] RuneType GetBaseRune(uint8 index) const { return RuneType(m_runes->runes[index].BaseRune); }
    [[nodiscard]] RuneType GetCurrentRune(uint8 index) const { return RuneType(m_runes->runes[index].CurrentRune); }
    [[nodiscard]] uint32 GetRuneCooldown(uint8 index) const { return m_runes->runes[index].Cooldown; }
    [[nodiscard]] uint32 GetGracePeriod(uint8 index) const { return m_runes->runes[index].GracePeriod; }
    uint32 GetRuneBaseCooldown(uint8 index, bool skipGrace);
    [[nodiscard]] bool IsBaseRuneSlotsOnCooldown(RuneType runeType) const;
    RuneType GetLastUsedRune() { return m_runes->lastUsedRune; }
    void SetLastUsedRune(RuneType type) { m_runes->lastUsedRune = type; }
    void SetBaseRune(uint8 index, RuneType baseRune) { m_runes->runes[index].BaseRune = baseRune; }
    void SetCurrentRune(uint8 index, RuneType currentRune) { m_runes->runes[index].CurrentRune = currentRune; }
    void SetRuneCooldown(uint8 index, uint32 cooldown) { m_runes->runes[index].Cooldown = cooldown; m_runes->SetRuneState(index, (cooldown == 0)); }
    void SetGracePeriod(uint8 index, uint32 period) { m_runes->runes[index].GracePeriod = period; }
    void SetRuneConvertAura(uint8 index, AuraEffect const* aura) { m_runes->runes[index].ConvertAura = aura; }
    void AddRuneByAuraEffect(uint8 index, RuneType newType, AuraEffect const* aura) { SetRuneConvertAura(index, aura); ConvertRune(index, newType); }
    void RemoveRunesByAuraEffect(AuraEffect const* aura);
    void RestoreBaseRune(uint8 index);
    void ConvertRune(uint8 index, RuneType newType);
    void ResyncRunes(uint8 count);
    void AddRunePower(uint8 index);
    void InitRunes();

    void SendRespondInspectAchievements(Player* player) const;
    [[nodiscard]] bool HasAchieved(uint32 achievementId) const;
    void ResetAchievements();
    void CheckAllAchievementCriteria();
    void ResetAchievementCriteria(AchievementCriteriaCondition condition, uint32 value, bool evenIfCriteriaComplete = false);
    void UpdateAchievementCriteria(AchievementCriteriaTypes type, uint32 miscValue1 = 0, uint32 miscValue2 = 0, Unit* unit = nullptr);
    void StartTimedAchievement(AchievementCriteriaTimedTypes type, uint32 entry, uint32 timeLost = 0);
    void RemoveTimedAchievement(AchievementCriteriaTimedTypes type, uint32 entry);
    void CompletedAchievement(AchievementEntry const* entry);
    [[nodiscard]] AchievementMgr* GetAchievementMgr() const { return m_achievementMgr; }

    void SetCreationTime(Seconds creationTime) { m_creationTime = creationTime; }
    [[nodiscard]] Seconds GetCreationTime() const { return m_creationTime; }

    [[nodiscard]] bool HasTitle(uint32 bitIndex) const;
    bool HasTitle(CharTitlesEntry const* title) const { return HasTitle(title->bit_index); }
    void SetTitle(CharTitlesEntry const* title, bool lost = false);
    void SetCurrentTitle(CharTitlesEntry const* title, bool clear = false) { SetUInt32Value(PLAYER_CHOSEN_TITLE, clear ? 0 : title->bit_index); };

    //bool isActiveObject() const { return true; }
    bool CanSeeSpellClickOn(Creature const* creature) const;
    [[nodiscard]] bool CanSeeObjectByVisibilityConditions(WorldObject const* object) const;
    [[nodiscard]] bool CanSeeVendor(Creature const* creature) const;
    [[nodiscard]] bool CanSeeTrainer(Creature const* creature) const;
    void RefreshVisibleTrainerFlags(); // MW-DEV T318 a: the visible trainers' UNIT_NPC_FLAGS sent again after a class switch (CanSeeTrainer's answer changed)

private:
    [[nodiscard]] bool AnyVendorOptionAvailable(uint32 menuId, Creature const* creature) const;
public:
    [[nodiscard]] uint32 GetChampioningFaction() const { return m_ChampioningFaction; }
    void SetChampioningFaction(uint32 faction) { m_ChampioningFaction = faction; }
    Spell* m_spellModTakingSpell;

    float GetAverageItemLevel();
    [[nodiscard]] float GetTotalItemLevel() const;
    float GetAverageItemLevelForDF();
    bool isDebugAreaTriggers;

    void ClearWhisperWhiteList() { WhisperList.clear(); }
    void AddWhisperWhiteList(ObjectGuid guid) { WhisperList.push_back(guid); }
    bool IsInWhisperWhiteList(ObjectGuid guid);
    void RemoveFromWhisperWhiteList(ObjectGuid guid) { WhisperList.remove(guid); }

    [[nodiscard]] bool CanFly() const override { return m_movementInfo.HasMovementFlag(MOVEMENTFLAG_CAN_FLY); }
    [[nodiscard]] bool CanEnterWater() const override { return true; }
    bool IsFreeFlying() const { return HasAuraType(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED) || HasAuraType(SPELL_AURA_FLY); }

    // saving
    void AdditionalSavingAddMask(uint8 mask);
    // arena spectator
    [[nodiscard]] bool IsSpectator() const { return m_ExtraFlags & PLAYER_EXTRA_SPECTATOR_ON; }
    void SetIsSpectator(bool on);
    [[nodiscard]] bool NeedSendSpectatorData() const;
    void SetPendingSpectatorForBG(uint32 bgInstanceId) { m_pendingSpectatorForBG = bgInstanceId; }
    [[nodiscard]] bool HasPendingSpectatorForBG(uint32 bgInstanceId) const { return m_pendingSpectatorForBG == bgInstanceId; }
    void SetPendingSpectatorInviteInstanceId(uint32 bgInstanceId) { m_pendingSpectatorInviteInstanceId = bgInstanceId; }
    [[nodiscard]] uint32 GetPendingSpectatorInviteInstanceId() const { return m_pendingSpectatorInviteInstanceId; }
    bool HasReceivedSpectatorResetFor(ObjectGuid guid) { return m_receivedSpectatorResetFor.find(guid) != m_receivedSpectatorResetFor.end(); }
    void ClearReceivedSpectatorResetFor() { m_receivedSpectatorResetFor.clear(); }
    void AddReceivedSpectatorResetFor(ObjectGuid guid) { m_receivedSpectatorResetFor.insert(guid); }
    void RemoveReceivedSpectatorResetFor(ObjectGuid guid) { m_receivedSpectatorResetFor.erase(guid); }
    uint32 m_pendingSpectatorForBG;
    uint32 m_pendingSpectatorInviteInstanceId;
    GuidSet m_receivedSpectatorResetFor;

    // Dancing Rune weapon
    void setRuneWeaponGUID(ObjectGuid guid) { m_drwGUID = guid; };
    ObjectGuid getRuneWeaponGUID() { return m_drwGUID; };
    ObjectGuid m_drwGUID;

    [[nodiscard]] bool CanSeeDKPet() const    { return m_ExtraFlags & PLAYER_EXTRA_SHOW_DK_PET; }
    void SetShowDKPet(bool on)  { if (on) m_ExtraFlags |= PLAYER_EXTRA_SHOW_DK_PET; else m_ExtraFlags &= ~PLAYER_EXTRA_SHOW_DK_PET; };
    void PrepareCharmAISpells();
    uint32 m_charmUpdateTimer;

    bool NeedToSaveGlyphs() { return m_NeedToSaveGlyphs; }
    void SetNeedToSaveGlyphs(bool val) { m_NeedToSaveGlyphs = val; }

    uint32 GetMountBlockId() { return m_MountBlockId; }
    void SetMountBlockId(uint32 mount) { m_MountBlockId = mount; }

    [[nodiscard]] float GetRealParry() const { return m_realParry; }
    [[nodiscard]] float GetRealDodge() const { return m_realDodge; }
    // mt maps
    [[nodiscard]] PlayerTalentMap const& GetTalentMap() const { return m_talents; }
    [[nodiscard]] uint32 GetNextSave() const { return m_nextSave; }
    [[nodiscard]] SpellModContainer const& GetSpellModList(uint32 type) const { return m_spellMods[type]; }

    void SetServerSideVisibility(ServerSideVisibilityType type, AccountTypes sec);
    void SetServerSideVisibilityDetect(ServerSideVisibilityType type, AccountTypes sec);

    static std::unordered_map<int, bgZoneRef> bgZoneIdToFillWorldStates; // zoneId -> FillInitialWorldStates

    void SetFarSightDistance(float radius);
    void ResetFarSightDistance();
    [[nodiscard]] Optional<float> GetFarSightDistance() const;

    float GetSightRange(WorldObject const* target = nullptr) const override;
    bool IsWorldObjectOutOfSightRange(WorldObject const* target) const;

    std::string GetPlayerName();

    // Settings
    [[nodiscard]] PlayerSetting GetPlayerSetting(std::string const& source, uint32 index);
    void UpdatePlayerSetting(std::string const& source, uint32 index, uint32 value);

    void SendSystemMessage(std::string_view msg, bool escapeCharacters = false);

    std::string GetDebugInfo() const override;

    bool IsExpectingChangeTransport() const { return _expectingChangeTransport; }
    void SetExpectingChangeTransport(bool state) { _expectingChangeTransport = state; }

    uint32 GetPendingFlightChange() const { return _pendingFlightChangeCounter; }
    void SetPendingFlightChange(uint32 counter) { _pendingFlightChangeCounter = counter; }

    void SetMapChangeOrderCounter() { _mapChangeOrderCounter = GetSession()->GetOrderCounter(); }
    uint32 GetMapChangeOrderCounter() { return _mapChangeOrderCounter; }

    /*********************************************************/
    /***               SPELL QUEUE SYSTEM                  ***/
    /*********************************************************/
protected:
    uint32 GetSpellQueueWindow() const;
    void ProcessSpellQueue();

public:
    std::deque<PendingSpellCastRequest> SpellQueue;
    PendingSpellCastRequest const* GetCastRequest(uint32 category) const;
    bool CanExecutePendingSpellCastRequest(SpellInfo const* spellInfo);
    void ExecuteOrCancelSpellCastRequest(PendingSpellCastRequest* castRequest, bool isCancel = false);
    bool CanRequestSpellCast(SpellInfo const* spellInfo, bool isItem = false);
    // MergedWorlds T1444: the auto-fired cast that runs now (Spell::IsMWAutoFired), or null; whether the global cooldown started last is an auto-fired cast's;
    // and taking back the held presses (never a held item use), each told to the client
    [[nodiscard]] Spell* GetMWAutoFiredCast() const;
    void SetMWAutoFiredGlobalCooldown(bool isAutoFired) { m_mwAutoFiredGlobalCooldown = isAutoFired; }
    void TakeBackHeldSpellCasts();

protected:
    Unit* SelectCharmedAIGroupTarget(float distance) const;

    // MergedWorlds T1444: SetMWAutoFiredGlobalCooldown
    bool m_mwAutoFiredGlobalCooldown = false;

    // Gamemaster whisper whitelist
    WhisperListContainer WhisperList;

    // Performance Varibales
    bool m_NeedToSaveGlyphs;
    // Mount block bug
    uint32 m_MountBlockId;
    // Real stats
    float m_realDodge;
    float m_realParry;

    uint32 m_charmAISpells[NUM_CAI_SPELLS];

    uint32 m_AreaID;
    uint32 m_regenTimerCount;
    uint32 m_foodEmoteTimerCount;
    float m_powerFraction[MAX_POWERS];
    uint32 m_contestedPvPTimer;

    /*********************************************************/
    /***               BATTLEGROUND SYSTEM                 ***/
    /*********************************************************/

    struct BgBattlegroundQueueID_Rec
    {
        BattlegroundQueueTypeId bgQueueTypeId;
        uint32 invitedToInstance;
    };

    std::array<BgBattlegroundQueueID_Rec, PLAYER_MAX_BATTLEGROUND_QUEUES> _BgBattlegroundQueueID;
    BGData m_bgData;
    bool m_IsBGRandomWinner;

    /*********************************************************/
    /***                   ENTRY POINT                     ***/
    /*********************************************************/

    EntryPointData m_entryPointData;

    /*********************************************************/
    /***                    QUEST SYSTEM                   ***/
    /*********************************************************/

    //We allow only one timed quest active at the same time. Below can then be simple value instead of set.
    typedef std::set<uint32> QuestSet;
    typedef std::set<uint32> SeasonalQuestSet;
    typedef std::unordered_map<uint32, SeasonalQuestSet> SeasonalEventQuestMap;
    QuestSet m_timedquests;
    QuestSet m_weeklyquests;
    QuestSet m_monthlyquests;
    SeasonalEventQuestMap m_seasonalquests;

    ObjectGuid m_divider;
    uint32 m_ingametime;
    uint8 m_createOutfitId = 0;
    std::vector<uint8> m_createModData;
    MWCreateBlock m_mwCreateBlock;          // MergedWorlds research 18 chunk 18.4a

    /*********************************************************/
    /***                   LOAD SYSTEM                     ***/
    /*********************************************************/

    void _LoadActions(PreparedQueryResult result);
    void _LoadAuras(PreparedQueryResult result, uint32 timediff, std::unordered_set<uint32> const* skipSpellIds = nullptr);
    void _LoadGlyphAuras();
    void _LoadInventory(PreparedQueryResult result, uint32 timeDiff);
    // MergedWorlds live profile swap
    void _UnloadProfileSwapItems();
    void _UnloadProfileSwapAuras(std::unordered_set<uint32> const& keptAuraSpellIds);
    void _LoadProfileSwapItems(PreparedQueryResult result, PreparedQueryResult classItems, PreparedQueryResult inbox);
    // Stage 8 chunk 8.1 (D148, the owner's Y6): the light source slot is the character's own and no class change touches it, so the swap holds
    // the stock equipment slots only
    static bool IsProfileSwapItemSlot(uint8 slot) { return slot < EQUIPMENT_SLOT_END; }
    // MergedWorlds equipment per class (stage 8 chunk 8.1, PlayerClassEquipment.cpp)
    void _LoadClassEquipChoices(PreparedQueryResult result);
    void _AppendClassEquipChoices(CharacterDatabaseTransaction trans);
    void _SaveClassEquipChoices(CharacterDatabaseTransaction trans);
    // Before an item loaded into stock slot `slot` (0-18) is judged: its owner (the stored choice, else the first class of its world that may wear
    // it, research 12 section 3.4 rule 1).  False when no active class can be its owner: the caller holds it (_HoldClassEquipItem)
    bool _ResolveLoadedEquipOwner(uint8 slot, Item* item);
    void _HoldClassEquipItem(Item* item, uint8 fromSlot, uint8 reason);
    // The class containers, the class sets of the active classes and the held and inbox items placed (login steps 4 and 5, the switch's reload);
    // atLogin also runs the changeover (MW_CHARACTER_FLAG_EQUIPMENT_PER_CLASS) when the flag is not set
    // classItems null: the containers are loaded already (.mwequip distribute).  equippedOut: the items it wore whose effects the caller applies (the
    // switch's reload); null in the world: applied here; at a login _ApplyAllItemMods applies them
    void _LoadClassEquipment(PreparedQueryResult classItems, PreparedQueryResult inbox, bool atLogin, uint32 timeDiff, std::vector<Item*>* equippedOut);
    // The switch's reload: every class container object destroyed (its items are rows the switch's transaction 2 left right)
    void _UnloadClassEquipment();
    // An item went into stock slot `slot` by an equip: the group's choice follows it when the chosen class may not wear it (D142, Y11)
    void _OnStockSlotEquipped(uint8 slot, Item* item);
    // The choices of groups with no valid stored or derived choice, by rules 2 and 3 of research 12 section 3.4
    void _DeriveMissingEquipChoices();
    bool _IsItemGuidLoadedAnywhere(ObjectGuid::LowType itemGuid) const;
    // MergedWorlds four carried inventories (stage 9 chunk 9.1, PlayerCarriedInventory.cpp; research 13 sections 3.5, 4.4 and 7.1).  The holders are
    // made at login and kept; the class inventories of the classes in the class slots are loaded after _LoadInventory (login step 2, and the switch's
    // reload) and unloaded at every class switch's reload.  A row that cannot be placed goes to the item error mail with its row deleted in the same
    // transaction; a row is never deleted without its item going to a mail, and an item with no template is left where it is
    void _CreateCarriedHolders();
    void _LoadCarriedInventories(PreparedQueryResult result, uint32 timeDiff);
    void _UnloadCarriedInventories();
    // A class set changed outside the switch engine (a module's setter, _OnClassSetChanged): an empty class inventory whose slot changed is not loaded until
    // the next login or switch; one with items keeps the class it was loaded for (its rows stay right) and is logged
    void _SyncCarriedInventoryClasses();
    void _DeleteCarriedInventories();               // the destructor: the holders and held bags with what they hold
    std::vector<Bag*> _GetCarriedContainers() const;   // the holders and the held bags (what m_items gets from the world, the client and the destructor)
    void _GetCarriedItemsInOrder(uint8 inventoryMask, std::vector<std::pair<Item*, uint8>>& items) const;   // ForEachCarriedItem's walk
    void _HoldCarriedBag(uint8 inventory, uint8 bagPlace, Bag* bag, bool update);
    Bag* _UnholdCarriedBag(uint8 inventory, uint8 bagPlace, bool update);
    // Chunk 9.2a: a held bag destroyed with what is in it, as Player::DestroyItem destroys a bag in a stock bag place.  A held bag has no address a stock
    // path can name (its container is none and its own slot 19 + n is the selected inventory's bag place n), so it is never destroyed by its position
    void _DestroyHeldCarriedBag(uint8 inventory, uint8 bagPlace, bool update);
    // Chunk 9.2a: every item of the inventories that are not selected that matches (the conjured and zone-bound removals): the items first, by their own
    // holder or held bag address, then the held bags that match, with what is left in them
    void _DestroyHeldCarriedItemsIf(std::function<bool(Item*)> const& match, bool update);
    // Chunk 9.2a, set by chunk 9.2b: the inventories (bit i) CanStoreItem overflows into for an item of that template, in the overflow order
    // (GetCarriedOverflowMask).  GetFreeInventorySpace(proto) counts exactly these, so check and store agree
    [[nodiscard]] uint8 _GetCarriedOverflowMask(ItemTemplate const* proto) const;
    // Chunk 9.2b (research 13 sections 5 and 6.1): may the selected inventory (the stock carried slots) take an item of that template: a class inventory
    // by the world rule.  Lane Core C4 step A: the Shared one and the borrowed stock slots (a module's set: the stock behaviour) by what the item's world
    // allows at the character's map (CanInventoryHoldWorldItem with MW_CARRIED_INVENTORY_SHARED, or MW_CARRIED_INVENTORY_COUNT while borrowed); before
    // C4 both took anything, and still do out of play (a load or a reload: D306)
    [[nodiscard]] bool _MaySelectedInventoryHold(ItemTemplate const* proto) const;
    // Chunk W2a (W2.6, D586): MWClassWorldHandler::MayCarriedBagPlaceHold / MayBagLeaveCarriedBagPlace of the BAG's world's handler for inventory
    // `inventory` (no handler: allowed).  The caller tests AreCarriedSlotsBorrowed first and sends the reason line where it acts
    [[nodiscard]] bool _MayCarriedBagPlaceHold(ItemTemplate const* bag, uint8 inventory, std::string* reason) const;
    [[nodiscard]] bool _MayBagLeaveCarriedBagPlace(Item const* bag, uint8 inventory, std::string* reason) const;
    // The inventory a place belongs to: a stock backpack place, a stock bag place or a place in a stock bag is the selected inventory's, a holder or held
    // bag address its inventory's; false for every other place (the keyring, the currency places, the bank, equipment, a world container)
    [[nodiscard]] bool _GetCarriedInventoryOfPos(uint8 bag, uint8 slot, uint8& inventory) const;
    // Chunk 9.2b (section 6.1): one inventory's search for "anywhere", in the stock inner order: its stacks (backpack, special bags, plain bags), its
    // special bags' free places, its backpack's free places, its plain bags' free places.  The selected inventory on the stock slots, any other on its
    // holder and held bags; places appended to dest, count lowered by what fits; a reserved place is never chosen (CanStoreItem_InBag and
    // CanStoreItem_InSpecificSlot refuse it).  No keyring or currency place (the character's, searched by CanStoreItem itself)
    InventoryResult _CanStoreItemInInventory(uint8 inventory, ItemPosCountVec& dest, ItemTemplate const* proto, uint32& count, Item* pItem) const;
    // Section 6.1 step 3: each inventory of _GetCarriedOverflowMask in the overflow order, until count is 0
    void _CanStoreItemInOverflow(ItemPosCountVec& dest, ItemTemplate const* proto, uint32& count, Item* pItem) const;
    // A place in a holder or held bag that holds a reserved row (IsCarriedPlaceReserved by address)
    [[nodiscard]] bool _IsCarriedAddressPlaceReserved(uint8 bag, uint8 slot) const;
    // Chunk 9.2b (section 6.3): the overflow lines of one store (counts by target inventory), sent to the player now, or queued while it is loading
    void _SendCarriedOverflowLines(ItemTemplate const* proto, uint32 const (&counts)[MW_CARRIED_INVENTORY_COUNT]);
    void _SendCarriedChatLine(std::string const& text);
    // Chunk 9.2b (research 13 section 7.1): the row of an item stored at a carried place by a caller that writes its rows in its own transaction
    // (_LoadClassEquipment's placement): character_inventory for the Shared inventory, mw_character_inventory under the class for a class inventory
    void _AppendCarriedPlaceRow(CharacterDatabaseTransaction trans, uint8 bag, uint8 slot, ObjectGuid::LowType itemGuid) const;
    // Chunk 9.2b: while > 0, StoreItem writes no overflow line (the move, the loaders: not an item obtained)
    uint8 m_mwCarriedStoreQuiet = 0;
    // Chunk 9.2a: the free places of an inventory that is not selected an item of that template may go into (its holder's free places, and the free
    // places of its held bags the item may enter), reserved places left out
    [[nodiscard]] uint32 _GetCarriedFreePlaces(uint8 inventory, ItemTemplate const* proto) const;
    // Where an item of a carried inventory is saved (research 13 section 3.5): its inventory, and its home place there (bag 0 and slot 19 to 38, or its
    // bag's guid and the place in it).  MW_CARRIED_ROW_NONE: not a carried place (the stock save as before); MW_CARRIED_ROW_BROKEN: a carried place this
    // character cannot name a class for (never written)
    uint8 _GetCarriedInventoryDBPosition(Item const* item, uint8& inventory, ObjectGuid::LowType& bagGuid, uint8& slot) const;
    // Stage 9 (research 13 section 7.1 step 6): every item objective counted again (the switch's reload, after a class inventory with items went or came)
    void _RecountQuestItemObjectives(char const* why);
    // Chunk 9.3 (research 13 section 4.2 steps 1 to 4): the exchange itself, with no refusal test (the selection, the login, the class switch and the sync
    // call it).  Everything is checked first (both holders, the selected inventory's holder empty and no bag held for it, the asked inventory loaded, a
    // bag in every non-empty stock bag place), so it either changes nothing (false, logged) or runs whole.  live: the bags' equip effects are taken off
    // and put on (a login's is not live: _ApplyAllItemMods runs after it).  Sets active_inventory (the class set marked for the next save)
    bool _ExchangeCarriedInventory(uint8 toInventory, bool live, char const* why);
    // Login step 4 (research 13 section 4.4): the saved selection applied quietly, or Shared when it names an empty class slot or is no inventory
    void _ApplyLoginCarriedSelection();
    // Chunk 9.3 (research 13 section 9.2): SMSG_MW_INVENTORY again when a bag entered or left a bag place of any inventory (compared at each update)
    void _UpdateCarriedInventoryMessage();
    // Chunk 9.3: a stock carried place (bag 255 slot 19 to 38, or a place in a stock bag) of the selected CLASS inventory that holds a row the loader left
    // (IsCarriedPlaceReserved): never free (CanStoreItem_InInventorySlots, _InSpecificSlot, _InBag, CanEquipItem, CanStoreItems, the move).  Always false
    // with the Shared inventory selected (nothing of Shared is ever reserved)
    [[nodiscard]] bool _IsSelectedStockPlaceReserved(uint8 bag, uint8 slot) const;
    Bag* _GetOrCreateClassContainer(uint8 classSlot);
    void _StoreInClassContainer(uint8 classSlot, uint8 group, Item* item, bool rowChanged);
    void _SendClassEquipChatLine(std::string const& text);
    // Stage 8 chunk 8.3 (PlayerClassEquipment.cpp)
    InventoryResult _CanUseClassEquipmentHand(std::string* reason) const;
    // R8a-3 (W4): askModules false for the core's forced moves (no OnPlayerCanUnequipItem); swap is passed to that hook
    InventoryResult _CanTakeClassItemOut(Item* item, bool askModules = true, bool swap = true) const;
    InventoryResult _CanPutClassItemIn(uint8 classSlot, uint8 group, Item* item, std::string* reason) const;
    // R8a-2 (W2): keep, clear and take the class refusal text (m_mwClassRefusalCode)
    void _KeepClassRefusalText(InventoryResult code, std::string const& text, uint8 world) const;
    void _ClearClassRefusalText() const;
    [[nodiscard]] bool _TakeClassRefusalText(InventoryResult code, std::string& text);
    void _RequeueItemLast(Item* item);
    void _OnClassItemLeftStock(Item* item);
    void _SetEquipChoiceNow(uint8 group, uint8 choice);
    void _KeepLentChoice(uint8 group);                      // T1330: the live choice, a stand-in's, is the player's own from now on
    // MergedWorlds T1330 (PlayerOutsideLevel.cpp): items below their level outside Norrath
    void _UpdateOutsideLevels(uint32 diff);
    void _OnWornItemPlaced(Item* item, uint8 group, int8 classSlot);
    void _SetItemAsleep(Item* item, uint8 slot, bool asleep);
    [[nodiscard]] bool _ShouldItemSleep(Item const* item, int8 classSlot) const;
    [[nodiscard]] int8 _GetStockItemWearer(uint8 slot, Item const* item) const;
    [[nodiscard]] Item* _GetGroupItemOfChoice(uint8 group, uint8 choice) const;
    [[nodiscard]] uint32 _GetGroupsPushedOutBy(uint8 group, Item const* item) const;
    // MW-DEV R8a-6 (W7): the off hand's _CanOffhandGoHome / _SendOffhandHome for any stock slot 0-18 (a covered item goes home as the off hand does)
    bool _CanStockItemGoHome(uint8 slot) const;
    bool _SendStockItemHome(uint8 slot);
    // R8a-6 (W7): takes every worn stock item whose group another worn stock item covers off (invariant C1): the bags (its choice stays), else its
    // class's container with the group's choice none (_SendStockItemHome), else the mail.  Forced (no OnPlayerCanUnequipItem).  Called first in
    // AutoUnequipOffhandIfNeed and by SetEquipmentChoice; at a login (UpdateZone) a move is logged as a migration error
    void _AutoUnequipCoveredIfNeed();
    // R8a-6 (W7): resends SMSG_MW_EQUIPMENT when the covered-groups mask differs from the last one sent (m_mwSentCoveredGroups), or (MW-DEV T883)
    // the mask is the same but a covered group's coverer slot differs (m_mwSentCoverers); in the world only
    void _SendCoveredGroupsIfChanged();
    uint32 _GetClassContainerItemCount(uint32 entry, Item* skipItem) const;
    uint32 _GetClassContainerItemCountWithLimitCategory(uint32 limitCategory, Item* skipItem) const;
    // Stage 8 chunk 8.5b (research 12 section 6.3): the apply path of groups 19 and 20.  _ApplyClassContainerItemMods is the ONE function that applies or
    // removes such an item's effects (its bonuses with a stand-in armor slot, its equip spells); it keeps the record m_mwClassItemInEffect and refuses,
    // with an error in the log, an apply while the group already has an item in effect or a removal of an item that is not in effect.  Everything else
    // goes through _UpdateClassContainerItemsInEffect, which brings the record to what should be in effect now (removing first), or through
    // _OnClassContainerItemLeaving, which the primitives that take an item out of a container (RemoveItem, DestroyItem) call before it leaves
    bool _ApplyClassContainerItemMods(Item* item, uint8 group, bool apply);
    [[nodiscard]] Item* _GetClassContainerItemWantedInEffect(uint8 group) const;
    // byHand (chunk 8.5u): the change is the player's hand in the world (a wear, a move, a change of the choice): an item coming into effect gets the
    // stock 30 second equip cooldown on its use spells (ApplyEquipCooldown), as Player::EquipItem gives a worn item.  Never for a login, a switch's
    // reload, the walkers, a break or a repair
    void _UpdateClassContainerItemsInEffect(bool notify, bool byHand = false);
    void _HoldClassContainerItemEffects(bool hold);
    void _OnClassContainerItemLeaving(Item* item);
    void _UpdateClassContainerEquipSpellsAtFormChange();
    InventoryResult _CanClassItemComeIntoEffect(uint8 group, Item* item) const;
    InventoryResult _SetNoStockGroupChoice(uint8 group, uint8 choice, std::string* reason);
    bool _PlaceUnnamedNoStockItem(Item* item, uint8 group);
    // MW-DEV T1174-C (SPEC-T1174 2.1, the place-to-hand half of the swap): the item at classSlot's place of a group with no stock slot, dragged onto
    // stock slot slot that it also fits (an instrument from the Instrument place to its hand), moves there and is that slot's active item.  Only for
    // the class that is the chosen one at slot, into an empty slot (as WearClassEquipmentItem refuses a stock item's swap into an occupied place)
    InventoryResult _MoveClassPlaceItemToStockSlot(uint8 classSlot, uint8 group, uint8 slot, std::string* reason);
    // MW-DEV R8a-5 (W6, Rev 1 item 8): a drop of item (from the carried bags or another class's place) onto stack, the item at a class's place:
    // true when it is a top-up (same entry, stackable), with result set: merged up to the stack's maximum, or CANT_CARRY_MORE_OF_THIS when full.
    // False (nothing done) for any other pair: the caller's swap runs
    bool _TopUpClassContainerStack(Item* stack, Item* item, uint8 classSlot, uint8 group, InventoryResult& result, std::string* reason);
    void _LoadAccountBank(PreparedQueryResult settingsResult, PreparedQueryResult itemsResult, uint32 timeDiff);
    bool _CreateAccountBankVaults();
    // MergedWorlds world equipment (PlayerWorldEquipment.cpp)
    void _LoadWorldEquipment(PreparedQueryResult result, uint32 timeDiff);
    void _SaveWorldEquipment(CharacterDatabaseTransaction trans);
    bool _GetWorldEquipmentDBPosition(Item const* item, uint8& kind, uint8& world, uint32& key, uint8& slot) const;
    void _DeleteWorldEquipment();
    Bag* _GetWorldContainer(uint8 block, uint8 world) const;
    Bag* _CreateWorldContainer(uint8 block, uint8 world);
    int8 _GetWorldEquipmentSetBlock(uint8 world, uint32 key) const;
    bool _IsWorldEquipmentSetUsable(uint8 world, uint8 slot) const;
    // MergedWorlds class system (PlayerClassSet.cpp)
    // Stage 5b (chunk 5b.1, D74): the login's Primary, worked out from the mw_character row and the class records where LoadFromDB composes the
    // class byte, before anything reads the byte, and then handed to _LoadClassSet.  A row whose Primary is of another world names the class
    // byte (its stand-in, MWClassMgr::GetClassByte); one that cannot be resolved refuses the login (false, logged)
    struct MWLoginPrimary
    {
        bool otherWorld = false;        // The row's Primary is of a world other than Azeroth (then cls, key and classByte are set)
        MWClassId cls;
        uint32 key = 0;
        uint8 classByte = 0;
    };
    static std::vector<MWClassRecordRow> _ReadClassRecords(PreparedQueryResult classesResult);
    bool _ResolveLoginPrimary(PreparedQueryResult characterResult, std::vector<MWClassRecordRow> const& records, uint8 race, uint8 characterClass,
        MWLoginPrimary& loginPrimary) const;
    void _LoadClassSet(PreparedQueryResult characterResult, std::vector<MWClassRecordRow> const& records, PreparedQueryResult powersResult,
        MWLoginPrimary const& loginPrimary);
    // Stage 10 chunk 10.11: the border's private steps (PlayerClassSwitch.cpp).  _LoadClassWorldSets: the login's rows.  _SetWorldSetRow / _AppendWorldSetRow:
    // a remembered set into memory / into a transaction.  _CanSeatClassAt: "can be seated" of research 15a section 1.3 (offered, the place's rule, the
    // matrix when in force, the engine's candidate tests; memory only).  _FillBorderSecondary: research 15b's Fill.
    // _FindFirstAllowedPrimary: step (c)'s Primary (classset31 step C and its amendment: the creation pick, else the handler's GetFirstClassFor, else the list's order; no held level).
    // _GetSwitchPlace: the place a request is judged by.  _PrepareBorderDeparture: the departure hook's
    // first part in Player::TeleportTo (MWBorderDeparture).  _BuildBorderRequest: the border request for a place (the pass over a waiting import; blocking
    // reads).  _CrossBorder: the departure's switch (the re-entry of the delayed teleport, Player::Update's end).  _UpdateBorderArrival: the arrival repair
    void _LoadClassWorldSets(PreparedQueryResult result);
    // MW-DEV 18.27 1C (BUILD-PLAN-1C): the character service's picks: read at login, landed by _UpdateServicePickLanding (the arrival flow, MF3),
    // their extras appended to the landing's one transaction and taken into memory after its commit (Lane Core M1)
    void _LoadServicePicks(PreparedQueryResult result);
    void _UpdateServicePickLanding(uint32 diff, uint8 world, uint8 plane, uint32 mapId);
    void _AppendServicePickLanding(CharacterDatabaseTransaction trans, uint8 servicePick);
    void _OnServicePickLanded(uint8 servicePick, char const* path, std::string const& valuesText);
    // 1C-H: the service landing here is a change in a world with its own setup (Midgard, Primal Earth): its switch runs as a border's (memory only)
    [[nodiscard]] bool _IsServicePickBorder(uint8 servicePick) const;
    // 1C-H: the picks ended (landed, given up or dropped): the next update's arrival check puts the map's form on, which waited for them
    void _ReleaseServicePickForm();
    // MergedWorlds Meta Progression (30-M2a): the four tables at login (only when absent from memory: a switch reload keeps the state), the grid-version
    // refund, and the dirty rows into the character's save
    void _LoadMetaState(PreparedQueryResult meta, PreparedQueryResult combos, PreparedQueryResult nodes, PreparedQueryResult sources);
    void _SaveMetaState(CharacterDatabaseTransaction trans);
    void _RefundMetaForGridChange();
    void _AddMetaLine(std::string const& line);
    // The role change's wipe, shared with ResetAllMetaLayoutsByGM (T1192): every layout of every copy emptied, every node row deleted in the next
    // save, stateSeq raised; returns the held nodes freed
    uint32 _WipeAllMetaLayouts();
    // 30-M2a-2: the deferred flag's consumer (Player::Update, after the class switch, the world clamp and the owned Primary's level settled; before
    // the autosave); the live copy worked out (earned raised when computed passes it; true when it rose); whether the character is in a state the
    // work waits through (loading, a class switch's reload, out of the world); the immediate Meta-only write (async, the save's refusals honored)
    void _UpdateMetaPoints();
    // T1290: pays every point source (mw_meta_point_source) this character has reached and was not paid for, once for good; and completes the
    // achievements of the paid ones (display only: a refusal never holds a point back)
    void _UpdateMetaSources();
    void _CompleteMetaSourceAchievements();
    bool _RecomputeMetaPoints(bool announce, char const* why);
    [[nodiscard]] bool _IsMetaPointsWaiting() const;
    [[nodiscard]] bool _HasMetaDirtyRows() const;
    void _WriteMetaNow(char const* why);
    // 30-M2b-core: the gate every op 0-2 passes first (Meta on, roles set, a live pair, in the world and not reloading, then the grid version and
    // stateSeq); the whole-set check; the commit of a checked set; the rate limit; the spec switch's tick (Player::Update), its landing and the one
    // spec flip; and _OnMetaStateChanged, the one place a change or an outcome of op 0-3 ends (30-M3a's recompute and 30-M4's state send go there)
    uint8 _CheckMetaEditGate(uint32 seq, uint32 gridVersion, MWMetaCombo& combo, std::vector<uint16>& starts, std::string& detail) const;
    uint8 _ResolveMetaTargetSpec(MWMetaCombo const& combo, uint8 spec, uint8& target, std::string& detail) const;
    uint8 _CheckMetaResultSet(MWMetaCombo const& combo, uint8 spec, std::vector<uint16> const& starts, std::vector<uint16> const& adds, std::vector<uint16> const& removes,
        std::string& detail) const;
    void _CommitMetaSet(MWMetaCombo const& combo, uint8 spec, std::vector<uint16> const& adds, std::vector<uint16> const& removes, std::string const& who, char const* what);
    [[nodiscard]] bool _IsMetaApplyRateLimited(uint32& waitMs) const;
    void _UpdateMetaSpecSwitch();
    void _FlipMetaSpec(MWMetaCombo const& combo, uint8 spec, char const* why);
    uint8 _EndMetaOp(uint8 result, std::string const& who, char const* what, std::string const& detail);
    void _OnMetaStateChanged(char const* why, bool layoutChanged);
    // Review S4 (spec 4.2): free below 0 resets the live layout to its starts, one line (from _UpdateMetaPoints, after its recompute)
    void _ResetMetaIfOverspent();
    // 30-M3a-core: _BuildMetaBonus works the vector out from the live layout (no side effects; the build facts in the state's bonus fields);
    // _ApplyMetaBonus hands the stored vector to the stats, the speeds and OnPlayerMetaBonusChanged (in the world only); _UpdateMetaBonus is Player::Update's
    // (a dirty vector worked out again, an unapplied one applied); _OnMetaMapArrival marks it dirty when the PvP scale of the new map differs
    void _BuildMetaBonus(std::array<float, MW_META_BONUS_SLOTS>& bonus, std::bitset<MW_META_BONUS_SLOTS>& cappedMask, bool& hasOutOfCombat, bool& inCombat,
        float& scale) const;
    void _ApplyMetaBonus(char const* why, bool notify = true);
    void _UpdateMetaBonus();
    void _OnMetaMapArrival();
    // 30-M3b-core: _ApplyMetaAttackSpeed puts stat 8 on the attack timers as a delta (attackSpeedApplied); _RefreshMetaControlledHealth works out the
    // max health of the units the player controls (48); _UpdateMetaRegen is Player::Update's 1 s Meta tick (11, 12, 49; only while bonusHasTick)
    void _ApplyMetaAttackSpeed();
    void _RefreshMetaControlledHealth();
    void _UpdateMetaRegen(uint32 diff);
    // 30-M4: Player::Update's pending SMSG_MW_META_STATE (waits while loading or reloading; dropped while Meta is off)
    void _FlushMetaState();
    void _SetWorldSetRow(MWWorldSetRow const& row);
    void _AppendWorldSetRow(CharacterDatabaseTransaction trans, MWWorldSetRow const& row, bool keepExisting = false) const;
    // Research 18 chunks 18.3 and 18.14 (PlayerIdentity.cpp).  _LoadIdentities / _LoadWorldPositions: the login's rows.  _FillMissingIdentities: a
    // character with no world 0 row (made after the backfill SQL and before chunk 18.4) gets the backfill's rows, written at once.  _SaveIdentities:
    // the dirty rows and world 0's gender.  _GetStoredPlace: the place a save or a departure stores (a battleground's or arena's entry point instead of
    // the place itself; false: none).  _SaveWorldPlace: the save's position and last world.  _WriteWorldDeparture: TeleportTo's, for the world left
    void _LoadIdentities(PreparedQueryResult result);
    void _LoadWorldPositions(PreparedQueryResult result);
    void _FillMissingIdentities(std::vector<MWClassRecordRow> const& classRecords);
    void _SaveIdentities(CharacterDatabaseTransaction trans);
    bool _GetStoredPlace(WorldLocation& loc, uint8& world, uint16& zone) const;
    void _SaveWorldPlace(CharacterDatabaseTransaction trans);
    void _WriteWorldDeparture(uint8 destinationWorld);
    // MW-DEV 18.19b (PlayerLoginIdentity.cpp).  _ApplyLoginIdentity: LoadFromDB's position override, after _LoadEntryPointData (it replaces the
    // locals the stock fix-ups read; true: the character was moved).  _FindLoginIdentityRow: the stored spot of an identity login (O-291: Azeroth
    // and Norrath share one).  _CheckLoginIdentityMap: the final-map check after SetMap.  _OnLoginIdentityLoaded: after OnPlayerLoadFromDB.
    // _SaveLoginIdentityPlace: the first save's S* row and S's pair.  _UpdateLoginIdentity: Player::Update, while m_mwLoginIdentityTick
    bool _ApplyLoginIdentity(uint16 atLoginFlags, uint32& mapId, uint32& instanceId, int32& transLowGUID, std::string& taxiNodes);
    [[nodiscard]] MWWorldPositionRow const* _FindLoginIdentityRow(uint8 world) const;
    void _CheckLoginIdentityMap();
    void _OnLoginIdentityLoaded();
    void _SaveLoginIdentityPlace(CharacterDatabaseTransaction trans);
    void _UpdateLoginIdentity(uint32 diff);
    void _FailLoginIdentity(char const* tag, std::string const& reason);
    // MW-DEV 18.19b2.  _OnLoginIdentityArrival: SendInitialPacketsAfterAddToMap (the ward goes on).  _LoginIdentityTakesUnfitHome: the arrival
    // repair's step (d) during an identity login goes back to S*, not home (true: taken).  _SendLoginIdentityBack: the cap, step (d), the fix-ups
    // (storeNow: the return is stored in the same call, review S4b; else at the next update).  _StoreLoginIdentityReturn: the return's delayed
    // teleport.  _EndLoginIdentityDead: dead before the seat, no return (review N9).  _SetLoginWard: on (or re-asserted) / off.
    // _SettleLoginIdentity: the seat (ward off, OnPlayerLoginIdentitySeated and its corrective teleport)
    void _OnLoginIdentityArrival();
    bool _LoginIdentityTakesUnfitHome(std::string const& why);
    void _SendLoginIdentityBack(char const* tag, std::string const& reason, std::string const& detail, bool storeNow);
    void _StoreLoginIdentityReturn();
    void _EndLoginIdentityDead();
    bool _TellLoginWardRefusal();
    void _SetLoginWard(bool on);
    void _SettleLoginIdentity();
    bool _CanSeatClassAt(MWClassId cls, uint8 slot, uint8 world, uint8 plane, MWClassId other) const;
    MWClassId _FillBorderSecondary(uint8 world, uint8 plane, MWClassId primary) const;
    MWClassId _FindFirstAllowedPrimary(uint8 world, uint8 plane, uint32 mapId, std::vector<MWClassId> const* skipped, MWClassId* seatRefused) const;
    // Stage 10 chunk 10.12's fix batch: the world handler's CanSeatClassOnMap for a Primary candidate bound for mapId (reason: its text when given)
    bool _CanSeatPrimaryOnMap(MWClassId cls, uint32 mapId, std::string* reason = nullptr) const;
    void _GetSwitchPlace(MWClassSwitchRequest const& request, uint8& world, uint8& plane) const;
    uint8 _PrepareBorderDeparture(WorldLocation const& destination, uint32 options, uint8 world, uint8 plane);
    // Stage 10 chunk 10.12: nothingResolves (when given) is set when the answer is "no class can be the Primary there" and no read failed on the way (a
    // lasting answer: the arrival repair's step (d)); seatRefused (when given): the first candidate a world handler would not seat on mapId.
    // _MoveUnfitHome: step (d) at an arrival, the homebind or the race's start by the stock delayed teleport (Player::Update's end); its chat text is
    // told when the move is taken (_OnUnfitHomeReentry, the arrival).  _StoreDelayedTeleport: the stock delayed path's store (the re-entry at
    // Player::Update's end)
    bool _BuildBorderRequest(uint8 world, uint8 plane, uint32 mapId, uint8 leftWorld, uint8 leftPlane, MWClassSwitchRequest& request, std::string& why,
        bool* nothingResolves = nullptr, MWClassId* seatRefused = nullptr);
    void _CrossBorder(uint8 world, uint8 plane, uint32 mapId);
    void _UpdateBorderArrival(uint32 diff);
    // Lane Core C4 step C (DESIGN-C4.md Rev 1; PlayerCarriedInventory.cpp): the items of the Shared inventory (wherever it is: the stock carried slots
    // while selected, else its holder and held bags) that their world keeps out of the Shared bags at placeWorld (CanInventoryHoldItem's three-argument
    // form; for the stock slots while a module borrows them, MWClassMgr::CanInventoryHoldWorldItem with MW_CARRIED_INVENTORY_COUNT) leave them: a Midgard
    // item into a FREE place of the Ragnarok tab of the world bank (its vault slots, then its bags; no merge, no bag moved; skipped while the tab is
    // off), else by MailItemsKeptForWorld ("Kept in <world>").  Non-bags first; a bag in a bag place only once it is empty (one still holding items
    // its world allows stays, logged).  An item being looted, traded or cast from stays (the walk asks to be tried again).  The bank moves are memory
    // only and written by the next save of the character (its one transaction writes the account_bank_item row and deletes the carried row, as any
    // deposit); each mail is its own transaction (the items' place rows deleted, item_instance and the mail written), committed and waited for before
    // this returns.  when: "departure" or "arrival", for the lines.  Returns false when it should be tried again later (not in a state to move items,
    // the account bank not loaded while the Ragnarok tab is on: nothing moved then; or an item stayed in use); true when nothing is left to move.
    // _UpdateKeptWorldItems: the arrival's walk (every arrival, the login's included: SendInitialPacketsAfterAddToMap), tried again every 5 seconds
    // until it returns true.  The player's own thread
    // Fix batch (review M1, N1, N2): a mail not committed is taken back out of the mailbox and its items put back at their places (an item that
    // cannot go back kicks the session, so memory never disagrees with the database); a refundable or still tradeable item stays until its window
    // ends (retried); told (the arrival's): once what stays was told at INFO, a retry tells it at DEBUG
    bool _MoveKeptWorldItems(uint8 placeWorld, char const* when, std::string* wait = nullptr, bool* told = nullptr);
    void _UpdateKeptWorldItems(uint32 diff);
    void _MoveUnfitHome(uint8 world, uint8 plane, std::string const& why, MWClassId seatRefused);
    void _OnUnfitHomeReentry(bool taken);
    void _StoreDelayedTeleport(WorldLocation const& destination, uint32 options);
    void _SaveClassSet(CharacterDatabaseTransaction trans, PlayerSaveValues const& saveValues);
    void _PersistClassSetNow();
    void _RecomputeClassSet();
    bool _RecomputeClassLevels();
    // T799: the own level and experience when a module says the unit's level is borrowed (OnPlayerGetOwnLevel); false (both untouched) otherwise
    bool _GetPrimaryOwnProgress(uint8& ownLevel, uint32& ownXP) const;
    MWClassRecordRow& _GetOrAddClassRecord(MWActiveClass const& slot);
    // Stage 6 chunk 6.1: the seam a Secondary's own level change runs (GiveClassXP and SetClassRealLevel), after the record took the new level.
    // raisePeak false (30-M2a-2, R-M1): UndoClassProgress's rerun, whose oldLevel is the level that never committed, so the peak is not raised to it
    void _OnClassRealLevelChanged(uint8 slot, uint8 oldLevel, bool raisePeak = true);
    // Stage 10 chunk 10.1: SetClassRealLevel and SetHeldClassLevel for a class whose world owns its progress (its handler's SetClassLevelByCore)
    bool _SetOwnedClassLevelByCore(MWClassId cls, uint8 level, std::string* refusal);
    // Stage 6 chunk 6.1: a class's own level for the gate (the highest of the level given, the record's peak_level and its talent hold level)
    [[nodiscard]] uint8 _GetClassOwnLevelForSpells(MWActiveClass const& slot, uint8 level) const;
    // Stage 6 chunk 6.1: the learned record, read at login and written in the character's save
    void _LoadLearnedClassSpells(PreparedQueryResult result);
    void _SaveLearnedClassSpells(CharacterDatabaseTransaction trans);
    // MW-DEV 66c (PlayerAppearance.cpp): the learned appearances read at login (before _LoadInventory, 66e design 2.4) and their waiting rows written
    // in the character's save (INSERT IGNORE ... ON DUPLICATE KEY UPDATE of a source 8 only); _LearnAppearance is LearnAppearance in memory only (the
    // row waits in m_mwPendingAppearances: the caller writes it, at once or in its own transaction as the first-login pass does) and silent (learned
    // collects the new entries for the announcement; 66c2: a relabel of a held 8 is never put in learned, *relabeled says it happened);
    // _HoldsOwnAppearance: held with a source other than 8 (what the learn sites skip: a held 8 goes on, to be relabeled);
    // _WriteLearnedAppearancesNow: the waiting rows in an async transaction of their own, unless GetSaveBlockReason blocks; _AnnounceLearnedAppearances:
    // the chat lines and one SMSG_MW_TRANSMOG_LEARNED; _LearnQuestRewardAppearances: every reward and choice of a quest; _RunFirstLoginAppearancePass:
    // D803 with the answer StartFirstLoginAppearancePass asked for
    void _LoadLearnedAppearances(PreparedQueryResult result);
    void _SaveLearnedAppearances(CharacterDatabaseTransaction trans);
    // MW-DEV 66e-1: the applied looks read at login (query 64, before _LoadInventory: its equips reach SetVisibleItemSlot) and their changed rows
    // written in the character's save (REPLACE, or DELETE for a cleared slot); _GetLookEntryFor: E16's steps for world and slot with worn as the item
    // worn there
    void _LoadAppliedLooks(PreparedQueryResult result);
    void _SaveAppliedLooks(CharacterDatabaseTransaction trans);
    void _GetLookEntryFor(uint8 world, uint8 slot, Item const* worn, uint32& entry, uint16& permEnchant, uint16& tempEnchant) const;
    // MW-DEV 66e-2: the outfits read at login (queries 65 and 66) and their changed (world, index) pairs written in the save (DELETE, then INSERT when the
    // outfit still exists); _CheckLookChange: E18 for one change of world's handler (ApplyLooks' and SaveOutfit's), nullptr when valid, else the fixed
    // reason with line the chat line and detail the log detail
    void _LoadOutfits(PreparedQueryResult outfits, PreparedQueryResult slots);
    void _SaveOutfits(CharacterDatabaseTransaction trans);
    // MW-DEV 67a: the equipment sets read at login (query 67) and written in the save when changed (DELETE, then one INSERT per set)
    void _LoadEquipSets(PreparedQueryResult result);
    void _SaveEquipSets(CharacterDatabaseTransaction trans);
    void _LoadSavedPairs(PreparedQueryResult result);         // MW-DEV 68a
    void _SaveSavedPairs(CharacterDatabaseTransaction trans);  // MW-DEV 68a
    char const* _CheckLookChange(MWAppearanceHandler const* handler, MWLookChange const& change, uint32& seen, char const*& line, std::string& detail) const;
    bool _LearnAppearance(uint32 itemEntry, uint8 source, std::vector<uint32>* learned, bool* relabeled = nullptr);
    [[nodiscard]] bool _HoldsOwnAppearance(uint32 itemEntry) const;
    void _WriteLearnedAppearancesNow(char const* why);
    void _AnnounceLearnedAppearances(std::vector<uint32> const& entries);
    void _LearnQuestRewardAppearances(Quest const* quest, uint8 source, std::vector<uint32>* learned);
    [[nodiscard]] bool _IsUntradableForAppearance(Item const* item) const;
    void _RunFirstLoginAppearancePass(PreparedQueryResult result);
    // 66c review S1: an item of the player's by guid, wherever it is loaded (GetItemByGuid's places, the world and class containers, the carried
    // inventories not selected); nullptr when it is gone
    [[nodiscard]] Item* _FindOwnItemForAppearance(ObjectGuid guid) const;
    // The pass's memory walk (and, review S4, every later login's): each loaded item of the player's that is untradable now and outside its loot-trade
    // and refund windows, learned silently with source (the stock places, the carried inventories not selected, the world and class containers)
    void _LearnLoadedUntradableItems(uint8 source, std::vector<uint32>* learned);
    // Stage 6 chunk 6.5b (D221): m_mwParkedSkillBest from CHAR_SEL_MW_CLASS_SKILLS_BEST (the character's trained lines only), before _LoadSkills
    void _LoadParkedSkillBest(PreparedQueryResult result);
    // Stage 6 chunk 6.2: the class set's statements as _PersistClassSetNow writes them, appended to a transaction (the take-over's)
    void _AppendClassSetPersist(CharacterDatabaseTransaction trans);
    // Stage 6 chunk 6.2: after _LoadSpells (the login and the switch's reload): the live rows held back from the map (m_mwHeldBackLiveSpells) taken
    // into the record, at the first login by the take-over (_TakeOverLearnedClassSpells), then the states worked out (UpdateClassSpells)
    void _LoadClassSpellGate(PreparedQueryResult parkedResult);
    bool _TakeOverLearnedClassSpells(PreparedQueryResult parkedResult);
    // A gated spell learned through the record (Player::learnSpell); source MWLearnedClassSpellSource
    void _LearnClassSpellThroughRecord(uint32 spellId, uint8 source);
    // The record's row of a spell forgotten (an explicit unlearn); true when it had one
    bool _ForgetLearnedClassSpell(uint32 spellId);
    // A learned spell taken out of the spell map in the world (research 11 section 3.5 without its rank handling: point 1b keeps chains out)
    void _LockClassSpell(uint32 spellId);
    // A saved spell map entry of a learned spell becomes the gate's own (TEMPORARY), its live row deleted at the next save
    void _AdoptLiveClassSpell(uint32 spellId);
    // Stage 6 chunk 6.2 (W1): a record's peak_level raised to the highest of its peak and the levels given
    void _RaiseClassPeakLevel(uint8 world, uint32 key, uint8 level);
    void _OnClassSetChanged();
    // 31-B22: compares each slot's lent class with the one last announced; on a difference calls OnClassLentChanged (old false, then new true) and
    // logs it.  loginLoad: store it silently (the login load).  Inside a profile-swap reload: an ERROR line, nothing stored (the switch's tail announces)
    void _NotifyClassLentChanges(char const* why, bool loginLoad);
    uint8 _GetClassSetLevel();
    // Stage 10 chunk 10.2: a save's values are the game form's own values while a form is on, or its own level is being put back (the two saves,
    // after the modules' hook); and Player::Update's net for the hold (a transfer that did not happen) and for a put back level left over
    void _ApplyGameFormOwnValues(PlayerSaveValues& values) const;
    void _UpdateGameFormHold();
    // Lane Core classset31 step D (D10, the in-place change; PlayerClassSwitch.cpp).  _LeaveGameFormInPlace: the commit's leave (sets the hold and the
    // return mark, the handler's LeaveGameFormNow, the put back level cleared); false (logged) when the form is still on after it.
    // _UpdateInPlaceFormReturn: Player::Update's return of the form (the mark), before the class switch's own update.  The player's own thread
    bool _LeaveGameFormInPlace();
    void _UpdateInPlaceFormReturn(uint32 diff);
    void _ClearInPlaceFormReturn();
    void _UpdateActivePowers();
    // Stage 3b-2: the world clamp's resolver (Player::Update, only when m_mwWorldClampCheck is set) and its "set the play level live" step (the
    // stats, skills' shown values, talents held, the spell gate, the pet, the guild; never the experience fields, the level-up packet or hooks)
    void _UpdateWorldLevelClamp();
    bool _SetPlayLevel(uint8 level);
    // Stage 10 chunk 10.10: _SetPlayLevel's base values of the level the unit already holds (after a game form's leave put back an own level that
    // SetClassProgress moved in the form)
    void _ApplyLevelBaseValues();
    // Stage 10 chunk 10.10b: an owned Primary's level and experience onto the character's own values (a form's own values, the clamp's real level, else
    // the unit by the quiet level path); nullptr when they already hold them, else what was done (for the log)
    char const* _ApplyOwnedPrimaryProgress(uint8 level, uint32 xp);
    // Stage 10 chunk 10.10b: the character's own level and experience brought to an owned Primary's record (the record wins), at a settled update
    // after a load (login, a switch's reload) or a report given with a transaction; silent (no chat, no rewards)
    void _UpdateOwnedPrimaryLevel();
    void _KeepClassProgressUndo(MWClassId cls);
    // Stage 6 chunk 6.4a (research 11a sections 1.5 and 2; PlayerClassSet.cpp): the toggles, the parked rows' copy and the pick order, read at
    // login and in the class switch's reload (after _LoadTalents: the pick repair compares with the live builds); the pick rows written with the
    // talents (_SaveTalents); the repair (2.3: rows the build does not have dropped, points the order lacks appended in a made-up order that is a
    // valid build at every prefix); one pick row per point learned
    void _LoadClassBuilds(PreparedQueryResult buildsResult, PreparedQueryResult parkedResult, PreparedQueryResult picksResult);
    void _SaveTalentPicks(CharacterDatabaseTransaction trans);
    void _ReconcileTalentPicks();
    void _AddTalentPicks(uint8 slot, uint32 talentId, uint32 fromRank, uint32 toRank);
    MWPickList& _GetTalentPickList(MWBuildKey const& build, uint8 spec);
    // Stage 6 chunk 6.4b (PlayerClassSet.cpp): the pass's parts.  The ability spells of one active WoW class's tabs follow what is in effect
    // (research 11a 3.3; removed: the spells taken out of the active spec); the level that counts for a slot at which a build's point at a place
    // (1-based) in its pick order comes into effect; the cleanups a spec change makes once talent effects or spells went (triggered auras,
    // Titan's Grip, dual wield, the off hand, single-target auras on others, shapeshift passives; the pet is left alone)
    bool _ReconcileTalentAbilitySpells(uint8 slot, bool sendPackets, std::unordered_set<uint32>& removed);
    [[nodiscard]] uint8 _GetLevelForTalentPoint(uint8 slot, uint32 place) const;
    void _CleanupAfterTalentEffectsRemoved(std::unordered_set<uint32> const& removed);
    // Stage 6 chunk 6.4c (research 11a section 6; PlayerClassSet.cpp): the WoW Secondary's two pages read at login and in the class switch's reload
    // (after _LoadGlyphs, before _LoadGlyphAuras), and forgotten by the reload; its Secondary page written to its own key in the character's save
    // (never its own page); each page's open sockets worked out from its level; what should be in effect (both selected pages, active spec, open
    // sockets, a glyph its socket's type takes) and the difference put in or out of effect against m_mwGlyphsInEffect
    void _LoadClassGlyphPages(PreparedQueryResult result);
    void _ForgetClassGlyphPages();
    void _SaveSecondaryGlyphPage(CharacterDatabaseTransaction trans);
    void _ComputeGlyphOpenMasks();
    void _GetWantedGlyphs(uint32 (&wanted)[2][MW_GLYPH_PAGE_SOCKETS]) const;
    bool _ApplyGlyphsInEffect(uint32 const (&wanted)[2][MW_GLYPH_PAGE_SOCKETS], bool sendPackets, bool skipStanceGlyphs = false);
    void _RemoveGlyphEffect(uint32 glyphId, bool sendPacket, std::unordered_set<uint32>* removedSpells = nullptr);
    bool _SetGlyphVersion(uint8 version, std::string& reason);
    // MergedWorlds class switch engine (PlayerClassSwitch.cpp)
    void _UpdateClassSwitch();
    void _PerformClassSwitch();
    bool _CanSwitchClassSet(MWClassSwitchRequest const& request, std::string& reason);
    // Stage 2b (D42): the class matrix put to each class entering the Primary or the Secondary slot, for a character with its two roles and its
    // alignment set (else true).  Stage 2c: a switch that lands new values is judged by them, and every class of its new Primary and Secondary is
    // put to it, the kept ones too
    bool _CheckClassMatrixSwitch(MWClassSwitchRequest const& request, std::string& reason) const;
    // Stage 4 (chunk 4.2): a request that changes the Primary is put to these at the request and again before it is carried out.  Stage 2c:
    // _CheckPrimaryClassCandidate is its part about the class alone (no word on the Secondary), which FindFallbackPrimaryClass also asks
    bool _CheckPrimaryClassRequest(MWClassSwitchRequest const& request, std::string& reason);
    bool _CheckPrimaryClassCandidate(MWClassId cls, std::string& reason) const;
    // MW-DEV 18.27 old profiles: whether a class a border would seat can be asked for its pre-rewrite profile (a blocking read through its world handler).
    // False: the read failed, or failed in this border's switch already (m_mwBorderImportUnread), or the handler refuses the profile: the class is
    // passed over or left out there and its profile stays waiting
    bool _IsClassImportReadable(MWClassId cls, uint32 key);
    // Stage 5 (chunk 5.1, D61): every request, the system's own switches of stage 2c included, is put to this at the request and again before it
    // is carried out: a class cannot be both the Primary and the Secondary, and (until chunk 5.2) a WoW class cannot be the Secondary
    bool _CheckSecondaryClassRequest(MWClassSwitchRequest const& request, std::string& reason) const;
    // Stage 2c: the first of two switches of a change of roles or alignment went through; the second (the Primary to its fallback) starts here
    void _ContinueClassMatrixChange(MWClassSwitchRequest const& done);
    // Stage 8 chunk 8.6: a change of roles or alignment is final (no switch needed, or its last switch landed the values): every class with an
    // equipment set (kind 1 rows, or items it left one of the change's switches with) that the values now close and that is in no slot has its set
    // mailed (MailClassEquipment), whichever slot it had; a closed class still active (only the Bonus can be one) is not, and is logged.  Stage 9 chunk
    // 9.6: a class with carried inventory rows is a candidate too, and its bags go with its set (its inventory's items count among what it left a switch with)
    void _MailClosedClassEquipment(std::vector<MWClassDroppedItems> const& dropped);
    bool _CanChangePrimaryClassNow(std::string& reason, bool border = false) const;
    Item* _DetachWorldEquipmentItem(uint8 world, uint32 key, uint8 slot);
    void _AttachWorldEquipmentItem(uint8 world, uint32 key, uint8 slot, Item* item, bool isRowChanged);
    InventoryResult _CanPutInWorldEquipment(Item* item) const;
    InventoryResult _CanTakeFromWorldEquipment(Item* item) const;
    WorldEquipmentSet& _GetOrAddWorldEquipmentSet(uint8 world, uint32 key);
    InventoryResult _PutWorldContainerSet(uint8 block, uint8 world, uint32 key);
    void _TakeWorldContainerSet(uint8 block, uint8 world);
    void _TakeFromBagsForWorldEquipment(Item* item);
    Item* _StoreFromWorldEquipment(ItemPosCountVec const& dest, Item* item);
    InventoryResult _CanStoreInCarriedBags(uint8 bag, uint8 bagSlot, ItemPosCountVec& dest, Item* item, bool swap) const;
    bool _GetWorldContainerDragSet(uint8 bag, uint8 slot, uint8& block, uint8& world, uint32& key) const;
    void _LoadMail(PreparedQueryResult mailsResult, PreparedQueryResult mailItemsResult);
    static Item* _LoadMailedItem(ObjectGuid const& playerGuid, Player* player, uint32 mailId, Mail* mail, Field* fields);
    void _LoadQuestStatus(PreparedQueryResult result);
    void _LoadQuestStatusRewarded(PreparedQueryResult result);
    void _LoadDailyQuestStatus(PreparedQueryResult result);
    void _LoadWeeklyQuestStatus(PreparedQueryResult result);
    void _LoadMonthlyQuestStatus(PreparedQueryResult result);
    void _LoadSeasonalQuestStatus(PreparedQueryResult result);
    void _LoadRandomBGStatus(PreparedQueryResult result);
    void _LoadGroup();
    void _LoadSkills(PreparedQueryResult result);
    // Stage 6 chunk 6.5 (W7): the one writer of a skill line's value field: keeps the trained value in the status entry and puts the shown value
    // (IsSkillHeldToMax: the lower of trained and max) with max in the field.  Returns the shown value.  Does not change the entry's save state
    uint16 _SetSkillValueField(SkillStatusData& status, uint32 skill, uint16 trained, uint16 maxVal);
    void _LoadSpells(PreparedQueryResult result);
    void _LoadFriendList(PreparedQueryResult result);
    bool _LoadHomeBind(PreparedQueryResult result);
    void _LoadDeclinedNames(PreparedQueryResult result);
    void _LoadArenaTeamInfo();
    void _LoadEquipmentSets(PreparedQueryResult result);
    void _LoadEntryPointData(PreparedQueryResult result);
    void _LoadGlyphs(PreparedQueryResult result);
    void _LoadTalents(PreparedQueryResult result);
    void _LoadInstanceTimeRestrictions(PreparedQueryResult result);
    void _LoadBrewOfTheMonth(PreparedQueryResult result);
    void _LoadCharacterSettings(PreparedQueryResult result);
    void _LoadPetStable(uint8 petStableSlots, PreparedQueryResult result);

    /*********************************************************/
    /***                   SAVE SYSTEM                     ***/
    /*********************************************************/

    void _SaveActions(CharacterDatabaseTransaction trans);
    void _SaveAuras(CharacterDatabaseTransaction trans, bool logout);
    void _SaveInventory(CharacterDatabaseTransaction trans);
    void _SaveAccountBankSettings(CharacterDatabaseTransaction trans);
    [[nodiscard]] uint8 _GetBankBagWorld(Item const* bag) const;
    [[nodiscard]] bool _IsOnHiddenBankBagPage(Item* item) const;
    [[nodiscard]] std::vector<Item*> _GetHiddenBankBags() const;
    bool _GetAccountBankDBPosition(Item const* item, uint8& world, ObjectGuid::LowType& bagGuid, uint8& slot) const;
    void _SaveMail(CharacterDatabaseTransaction trans);
    void _SaveQuestStatus(CharacterDatabaseTransaction trans);
    void _SaveDailyQuestStatus(CharacterDatabaseTransaction trans);
    void _SaveWeeklyQuestStatus(CharacterDatabaseTransaction trans);
    void _SaveMonthlyQuestStatus(CharacterDatabaseTransaction trans);
    void _SaveSeasonalQuestStatus(CharacterDatabaseTransaction trans);
    void _SaveSpells(CharacterDatabaseTransaction trans);
    void _SaveEquipmentSets(CharacterDatabaseTransaction trans);
    void _SaveEntryPoint(CharacterDatabaseTransaction trans);
    void _SaveGlyphs(CharacterDatabaseTransaction trans);
    void _SaveTalents(CharacterDatabaseTransaction trans);
    void _SaveStats(CharacterDatabaseTransaction trans);
    void _SaveCharacter(bool create, CharacterDatabaseTransaction trans);
    void _SaveInstanceTimeRestrictions(CharacterDatabaseTransaction trans);
    void _SavePlayerSettings(CharacterDatabaseTransaction trans);
    void UpdateAdditionalSaves(uint32 p_time);

    /*********************************************************/
    /***              ENVIRONMENTAL SYSTEM                 ***/
    /*********************************************************/
    void HandleSobering();
    void SendMirrorTimer(MirrorTimerType Type, uint32 MaxValue, uint32 CurrentValue, int32 Regen);
    void StopMirrorTimer(MirrorTimerType Type);
    void HandleDrowning(uint32 time_diff);
    int32 getMaxTimer(MirrorTimerType timer);

    /*********************************************************/
    /***                  HONOR SYSTEM                     ***/
    /*********************************************************/
    time_t m_lastHonorUpdateTime;

    void outDebugValues() const;
    ObjectGuid m_lootGuid;

    TeamId m_team;
    uint32 m_nextSave; // pussywizard
    uint16 m_additionalSaveTimer; // pussywizard
    uint8 m_additionalSaveMask; // pussywizard
    uint16 m_hostileReferenceCheckTimer; // pussywizard
    std::array<ChatFloodThrottle, ChatFloodThrottle::MAX> m_chatFloodData;
    Difficulty m_dungeonDifficulty;
    Difficulty m_raidDifficulty;
    Difficulty m_raidMapDifficulty;

    uint32 m_atLoginFlags;

    static LightSourceItemCheck s_lightSourceItemCheck;
    Item* m_items[PLAYER_SLOTS_COUNT];
    uint32 m_currentBuybackSlot;

    std::vector<Item*> m_itemUpdateQueue;
    bool m_itemUpdateQueueBlocked;
    bool m_accountBankLoaded;
    uint8 m_accountBankSettingsChanged;                     // Bit world for each tab with a purchased count to save
    uint8 m_bankTabShowing;
    uint8 m_bankBagPage;
    Item* m_hiddenBankBags[MAX_WORLD_BANK_WORLD + 1][MAX_ACCOUNT_BANK_BAG_SLOT_COUNT]; // By world and bag slot.  A tab's bags while they aren't in the slots
    // MergedWorlds world equipment, by block and world (index 0 unused)
    Bag* m_worldContainers[MAX_WORLD_CONTAINER_BLOCK][WORLD_CONTAINER_WORLD_COUNT + 1];
    uint32 m_worldContainerSetKeys[MAX_WORLD_CONTAINER_BLOCK][WORLD_CONTAINER_WORLD_COUNT + 1];
    bool m_worldContainerHasSet[MAX_WORLD_CONTAINER_BLOCK][WORLD_CONTAINER_WORLD_COUNT + 1];
    std::map<uint32, WorldEquipmentSet> m_worldEquipmentSets[WORLD_CONTAINER_WORLD_COUNT + 1];  // the sets put away, by world and key
    std::vector<Item*> m_worldEquipmentRemovedItems;        // destroyed while put away: their rows go in the next save
    bool m_worldEquipmentLoaded;
    // MergedWorlds four carried inventories (stage 9): by inventory number (0 Shared, 1 to 3 the Primary's, Secondary's, Bonus's), and the selected one
    MWCarriedInventory m_mwInventories[MW_CARRIED_INVENTORY_COUNT];
    uint8 m_mwSelectedInventory = MW_CARRIED_INVENTORY_SHARED;
    bool m_mwCarriedReloadMovedItems = false;   // the switch's reload unloaded or loaded a class inventory with items in it (the quest recount)
    uint32 m_mwCarriedSelectedAtMS = 0;         // chunk 9.3: when the selection last changed by request (getMSTime; 0 never): at most one a second
    uint32 m_mwCarriedMoveAllAtMS = 0;          // T172: when the last bulk move ran (getMSTime; 0 never): at most one a second
    bool m_mwCarriedMessageSent = false;        // chunk 9.3: SMSG_MW_INVENTORY was sent this session, with these (the selection and the 16 bag guids)
    uint8 m_mwCarriedSentSelected = 0;
    ObjectGuid::LowType m_mwCarriedSentBags[MW_CARRIED_INVENTORY_COUNT][MW_CARRIED_BAG_PLACES] = {};
    bool m_mwSaveSuppressedForTest = false;     // .mwinv nosave
    // MergedWorlds equipment per class (stage 8 chunk 8.1): items a load took out of a stock slot because their class may not wear them there,
    // in no slot and not in the world until _LoadClassEquipment places them (their character_inventory row stays until that placement's
    // transaction moves it), with the slot each came from and why (MWHeldEquipReason)
    struct MWHeldEquipItem
    {
        Item* item = nullptr;
        uint8 fromSlot = 0;
        uint8 reason = 0;
    };
    std::vector<MWHeldEquipItem> m_mwHeldEquipItems;
    std::vector<std::string> m_mwEquipChatLines;            // Stage 8 chunk 8.1: told at the first update in the world (_UpdateClassSwitch)
    // R8a-2 (W2, T809): the last class-rule refusal whose code is a world handler's own (GetEquipRefusalResult), with ClassMayWearItem's raw text, kept
    // where the code leaves the judge with no text of its own (CanEquipItem's owner test, _CanPutClassItemIn) and printed by SendEquipError when it sends
    // that code (whichever item the error names: a choice change names the worn item, not the refused one).  Cleared at each CanEquipItem and
    // _CanPutClassItemIn and at every SendEquipError, so it lives from the refusal to the next send at most.  Review fixes: also cleared after each
    // client packet (WorldSession::Update) and after each ask that never sends (the outfit's CanEquipNewItem, SpellEffects' CanEquipItem, the dropped
    // SetEquipmentChoice results of PlaceUnnamedEquipItem / _PlaceUnnamedNoStockItem), so no stale text reaches a later send of the same code.  Empty
    // text is kept as the generic "You have no {world} class that can wear that." line.  The player's own thread only
    mutable InventoryResult m_mwClassRefusalCode = EQUIP_ERR_OK;
    mutable bool m_mwEquipHookRemapped = false;             // R8a-2: a hook refusal was remapped away from CANT_DO_RIGHT_NOW (see WasEquipHookRefusalRemapped)
    mutable std::string m_mwClassRefusalText;
    uint32 m_mwSentCoveredGroups = 0;                       // MW-DEV R8a-6 (W7): the covered-groups mask SendClassEquipment last sent
    MWCovererSlots m_mwSentCoverers = { };                  // MW-DEV T883: the coverer slots it last sent (only the mask's bits are meaningful)
    // Stage 8 chunk 8.5b: the item of group 19 / 20 whose effects are applied now (written only by _ApplyClassContainerItemMods), and whether the
    // effects of every such item are held off: from the object's creation until the login's _ApplyAllItemMods, by the walkers that take every worn
    // item's effects off (until they put them back), and through a class switch's reload (from _UnloadClassEquipment to the end of _LoadProfileSwapItems)
    Item* m_mwClassItemInEffect[MW_EQUIP_GROUP_NO_STOCK_COUNT];
    bool m_mwClassItemEffectsHeld;

    uint32 m_ExtraFlags;

    QuestStatusMap m_QuestStatus;
    QuestStatusSaveMap m_QuestStatusSave;

    RewardedQuestSet m_RewardedQuests;
    QuestStatusSaveMap m_RewardedQuestsSave;
    void SendQuestGiverStatusMultiple();

    SkillStatusMap mSkillStatus;

    uint32 m_GuildIdInvited;
    uint32 m_ArenaTeamIdInvited;

    PlayerMails m_mail;
    PlayerSpellMap m_spells;
    PlayerTalentMap m_talents;
    uint32 m_lastPotionId;                              // last used health/mana potion in combat, that block next potion use

    GlobalCooldownMgr m_GlobalCooldownMgr;

    uint8 m_activeSpec;
    uint8 m_specsCount;

    uint32 m_Glyphs[MAX_TALENT_SPECS][MAX_GLYPH_SLOT_INDEX];

    ActionButtonList m_actionButtons;

    float m_auraBaseFlatMod[BASEMOD_END];
    float m_auraBasePctMod[BASEMOD_END];
    int32 m_baseRatingValue[MAX_COMBAT_RATING];
    uint32 m_baseSpellPower;
    uint32 m_baseSpellDamage;
    uint32 m_baseSpellHealing;
    uint32 m_baseFeralAP;
    uint32 m_baseManaRegen;
    uint32 m_baseHealthRegen;
    int32 m_spellPenetrationItemMod;

    bool m_mwWithoutTalentSpellMods = false;                // MergedWorlds T1323
    SpellModContainer m_spellMods[MAX_SPELLMOD];
    //uint32 m_pad;
    //        Spell* m_spellModTakingSpell;  // Spell for which charges are dropped in spell::finish

    EnchantDurationList m_enchantDuration;
    ItemDurationList m_itemDuration;
    ItemDurationList m_itemSoulboundTradeable;
    std::mutex m_soulboundTradableLock;

    ObjectGuid m_resurrectGUID;
    uint32 m_resurrectMap;
    float m_resurrectX, m_resurrectY, m_resurrectZ;
    uint32 m_resurrectHealth, m_resurrectMana;

    WorldSession* m_session;

    typedef std::list<Channel*> JoinedChannelsList;
    JoinedChannelsList m_channels;

    uint8 m_cinematic;

    TradeData* m_trade;

    bool   m_DailyQuestChanged;
    bool   m_WeeklyQuestChanged;
    bool   m_MonthlyQuestChanged;
    bool   m_SeasonalQuestChanged;
    time_t m_lastDailyQuestTime;

    uint32 m_drunkTimer;
    uint32 m_weaponChangeTimer;

    uint32 m_zoneUpdateId;
    uint32 m_zoneUpdateTimer;
    uint32 m_areaUpdateId;

    uint32 m_deathTimer;
    time_t m_deathExpireTime;

    uint32 m_WeaponProficiency;
    uint32 m_ArmorProficiency;
    bool m_canParry;
    bool m_canBlock;
    bool m_canTitanGrip;
    uint8 m_swingErrorMsg;
    float m_ammoDPS;

    float m_Expertise;
    float m_OffhandExpertise;

    ////////////////////Rest System/////////////////////
    time_t _restTime;
    uint32 _innTriggerId;
    float _restBonus;
    uint32 _restFlagMask;
    ////////////////////Rest System/////////////////////
    uint32 m_resetTalentsCost;
    time_t m_resetTalentsTime;
    uint32 m_usedTalentCount;                       // MergedWorlds stage 5 (chunk 5.3): the Primary's (the class byte's tabs) spent points of the active spec
    uint32 m_mwSecondaryUsedTalentCount = 0;        // Stage 5 (chunk 5.3): a WoW Secondary's spent points of the active spec (0 with no WoW Secondary)
    // Stage 6 chunk 6.4a (talent builds; the player's own thread): the character's toggle rows, a copy of its parked talent rows (the database is
    // the truth; replaced whenever rows move), the pick order of every build, and the last builds message sent in this session
    std::vector<MWClassBuildRow> m_mwClassBuilds;
    std::vector<MWParkedTalentRow> m_mwParkedTalents;
    std::vector<MWPickList> m_mwPicks;
    std::vector<uint8> m_mwLastClassBuildsPacket;
    bool m_mwClassBuildsSent = false;
    // CORE-QUEUE 8c (the player's own thread): the Progression summary's state (PlayerProgression.cpp)
    std::vector<uint8> m_mwLastProgressionBody;     // the last sent body, after version and seq
    uint32 m_mwProgressionSeq = 0;
    uint32 m_mwProgressionWaitMs = 0;               // until the next send may go (Player::UpdateProgressionSummary)
    uint32 m_mwProgressionLastRequestMs = 0;        // getMSTime of the last answered 0x57D
    bool m_mwProgressionDirty = false;
    bool m_mwProgressionSent = false;
    bool m_mwProgressionRequestSeen = false;
    bool m_mwProgressionRequestPending = false;     // a 0x57D not answered yet (review S2)
    // Stage 6 chunk 6.4b (the player's own thread): the held talents of the Primary's and the Secondary's live builds, as the last pass left them;
    // and when the last talent version flip began its database work (getMSTime; a flip waits MW_CLASS_BUILD_FLIP_MIN_MS after it, D164; not
    // saved, a relog clears it)
    std::vector<MWHeldTalent> m_mwHeldTalents[2];
    // Stage 6 chunk 6.1 (research 11 section 3.3; the player's own thread): the learned record by spell, with each row's save state
    std::unordered_map<uint32, MWLearnedClassSpell> m_mwLearnedSpells;
    // MW-DEV 66c (66e design 2.3; the player's own thread): the learned appearances by item entry (the design's unordered_set, with the row's
    // learned_at and source kept for the list's "newest first"); the entries whose row is not written yet (M1: a learn the save block held back,
    // written by the next allowed save); the look index ((world << 40) | (slot << 32) | look key, built at load through each world's handler and
    // at each learn); whether the set was loaded (never for a character being created); the bound-learn hold and the items noted under it
    std::unordered_map<uint32, MWLearnedAppearance> m_mwLearnedAppearances;
    std::vector<uint32> m_mwPendingAppearances;
    std::unordered_set<uint64> m_mwLearnedLooks;
    bool m_mwAppearancesLoaded = false;
    uint32 m_mwBoundLearnHold = 0;
    std::vector<ObjectGuid> m_mwHeldBoundLearns;
    // MW-DEV 66e-1 (66e design 2.3; the player's own thread): the applied looks per world and slot; the (world, slot) rows changed since the last save
    // (bit s of [world]); the shown identity's world (E12, never saved); inside a handler's OnAppliedLooksChanged (no re-entry); the last 0x550 sent
    // (getMSTime) and a resync owed at its window's end (E23, S3); the rig-only viewer answer (.appearance viewerworld, MAX_MW_WORLDS: off)
    MWAppliedLook m_mwApplied[MAX_MW_WORLDS][MW_APPEARANCE_SLOTS];
    uint32 m_mwAppliedDirty[MAX_MW_WORLDS] = { };
    uint32 m_mwAppliedUnheld[MAX_MW_WORLDS] = { };       // N3: (world, slot) rows in the database that the load did not hold (template gone)
    uint8 m_mwShownIdentityWorld = MW_WORLD_AZEROTH;
    // MW-DEV 21.1: the currency list's change mark, the bytes last sent (reserved to the largest message at the first send), whether any was sent,
    // the count sent this login (the GM line and the rig), and the once-a-login log of a list past MW_CURRENCIES_MAX
    bool m_mwCurrenciesDirty = true;
    bool m_mwCurrenciesDue = false; // a mark seen: sent once the map's object update pass moves past m_mwCurrenciesDuePass
    uint32 m_mwCurrenciesDuePass = 0;
    bool m_mwCurrenciesSent = false;
    bool m_mwCurrenciesOverLogged = false;
    uint32 m_mwCurrenciesSentCount = 0;
    std::vector<uint8> m_mwCurrenciesLastSent;
    bool m_mwInLookChangeHook = false;
    uint32 m_mwTransmogStateSentMS = 0;
    bool m_mwTransmogResyncPending = false;
    char const* m_mwTransmogResyncWhy = "resync";       // 66i-Q1: the owed 0x550's INFO label ("resync", or "worn" when a worn change owed it first)
    uint32 m_mwSentWornEntry[MW_APPEARANCE_SLOTS] = { }; // 66i-Q1: the worn entry per look slot when the last 0x550 was built
    uint8 m_mwSelfTestViewerLookWorld = MAX_MW_WORLDS;
    // MW-DEV 66e-2: the outfits (at most MW_OUTFITS_PER_WORLD per world, kept sorted by world then index); the (world << 8 | index) pairs changed since
    // the last save, deletes included (Lane Core D4)
    std::vector<MWOutfit> m_mwOutfits;
    std::set<uint16> m_mwOutfitsDirty;
    // MW-DEV 67a: the equipment sets, changed since the last save; the send hold (HoldClassEquipmentSend) and whether a send is owed
    MWEquipSet m_mwEquipSets[MW_EQUIP_SETS_MAX];
    bool m_mwEquipSetsDirty = false;
    uint32 m_mwEquipSendHold = 0;
    bool m_mwEquipSendPending = false;
    MWSavedPair m_mwSavedPairs[MW_SAVED_PAIRS_MAX];          // MW-DEV 68a: the saved pairs
    bool m_mwSwitchFromPlayer = false;                      // MW-DEV 68a S1: the pending switch is the player's own request
    std::string m_mwSwitchLastLine;                         // MW-DEV 68a S1: the last switch line told (0x55A's text for a late refusal)
    bool m_mwSavedPairsDirty = false;
    // Stage 6 chunk 6.2 (the player's own thread): the gate switched off for this session (a take-over that did not commit: the character plays as
    // before chunk 6.2 until its next login, which tries again); the states to be worked out again; packets made quiet while the states change;
    // the live rows _LoadSpells held back from the map (spell, spec mask) for the gate to take over; the live rows of adopted spells still to be
    // deleted (by the next save, in its transaction with the learned rows); the last SMSG_MW_CLASS_SPELLS sent; a removal that must not forget a
    // learned spell (a load's clean-up, a skill line's spells)
    bool m_mwClassSpellGateOff = false;
    bool m_mwClassSpellsDirty = false;
    bool m_mwQuietSpellPackets = false;
    bool m_mwKeepLearnedOnRemove = false;
    std::vector<std::pair<uint32, uint8>> m_mwHeldBackLiveSpells;
    // Stage 6 chunk 6.5b (D221): skill line -> its greatest parked value, for the lines whose trained value is the character's (GetParkedSkillBest)
    std::unordered_map<uint32, uint16> m_mwParkedSkillBest;
    std::set<uint32> m_mwAdoptedLiveRowDeletes;
    std::vector<uint8> m_mwLastClassSpellsPacket;
    bool m_mwClassSpellsSent = false;
    // MW-DEV stage 10 chunk 10.5 (TODO T108 e): a game form started or ended, so SMSG_MW_CLASS_SPELLS goes again at the next safe point
    // (ProcessClassSpellsChange), with its locked entries dormant while the form is on (BuildClassSpellsPacket)
    bool m_mwClassSpellsFormResend = false;
    // MW-DEV 75a (PLAN-75a section 3, Rev 1 nits): SMSG_MW_SPELL_OWNERS.  The mark is the one member another thread may write (relaxed store and
    // exchange); the rest is the player's own thread's: the last bytes sent, whether any were sent (ForgetSentSpellOwners clears both), the sends
    // this session (the GM command) and whether the cap's error line was written this session (MF3)
    std::atomic<bool> m_mwSpellOwnersDirty{false};
    std::vector<uint8> m_mwLastSpellOwnersPacket;
    bool m_mwSpellOwnersSent = false;
    uint32 m_mwSpellOwnersSendCount = 0;
    bool m_mwSpellOwnersCapLogged = false;
    bool m_mwSpellOwnersElsewhereCapLogged = false;     // 75e's block
    uint32 m_mwSpellOwnersBuildCount = 0;
    uint64 m_mwSpellOwnersBuildTime = 0;                // Microseconds
    uint32 m_mwSpellOwnersBuildTimeMax = 0;
    uint32 m_mwLastBuildFlipMS = 0;
    bool m_mwBuildFlipped = false;
    // Stage 6 chunk 6.4c (glyph pages; the player's own thread): the WoW Secondary's own page and its Secondary page under the current Primary, as
    // read at login or in the reload (keys empty with no WoW Secondary), whether the Secondary page changed since it was written; each page slot's
    // open sockets as the last socket pass worked them out; the glyph in effect per page slot and socket (active spec); and when the last glyph
    // version flip began its database work (its own 2 seconds, D164's rule; memory only)
    MWGlyphPage m_mwSecondaryGlyphPages[2];
    bool m_mwSecondaryGlyphPageDirty = false;
    uint8 m_mwGlyphOpenMask[2] = { };
    uint32 m_mwGlyphsInEffect[2][MW_GLYPH_PAGE_SOCKETS] = { };
    uint32 m_mwLastGlyphFlipMS = 0;
    bool m_mwGlyphFlipped = false;
    // Stage 5 (chunk 5.5c): the spell modifier sums the client was last told, nonzero only, keyed by MakeSentSpellModKey (family 0: the stock packets)
    std::unordered_map<uint32, int32> m_mwSentSpellMods;
    uint32 m_questRewardTalentCount;
    uint32 m_extraBonusTalentCount;

    // Social
    PlayerSocial* m_social;

    // Groups
    GroupReference m_group;
    GroupReference m_originalGroup;
    Group* m_groupInvite;
    uint32 m_groupUpdateMask;
    uint64 m_auraRaidUpdateMask;
    bool m_bPassOnGroupLoot;

    // last used pet number (for BG's)
    uint32 m_lastpetnumber;

    // Player summoning
    time_t m_summon_expire;
    uint32 m_summon_mapid;
    float  m_summon_x;
    float  m_summon_y;
    float  m_summon_z;
    bool   m_summon_asSpectator;

    DeclinedName* m_declinedname;
    Runes* m_runes;                     // Never null from the constructor to the destructor (stage 5 chunk 5.1, D52)
    bool m_runesActive;                 // HasRunes() as InitRunes last applied it (the PLAYER_RUNE_REGEN fields), so a class change re-inits only on a flip
    void _ResetRunesBlock();            // The block to its starting state (base and current types, no cooldown, no grace, no conversion)
    EquipmentSets m_EquipmentSets;

    bool CanAlwaysSee(WorldObject const* obj) const override;

    bool IsAlwaysDetectableFor(WorldObject const* seer) const override;

    uint8 m_grantableLevels;

    bool m_needZoneUpdate;

private:
    // internal common parts for CanStore/StoreItem functions
    InventoryResult CanStoreItem_InSpecificSlot(uint8 bag, uint8 slot, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool swap, Item* pSrcItem) const;
    InventoryResult CanStoreItem_InBag(uint8 bag, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool merge, bool non_specialized, Item* pSrcItem, uint8 skip_bag, uint8 skip_slot) const;
    InventoryResult CanStoreItem_InInventorySlots(uint8 slot_begin, uint8 slot_end, ItemPosCountVec& dest, ItemTemplate const* pProto, uint32& count, bool merge, Item* pSrcItem, uint8 skip_bag, uint8 skip_slot) const;
    Item* _StoreItem(uint16 pos, Item* pItem, uint32 count, bool clone, bool update);
    // T173 (MWDevNotes research 16 section 2): a conjured bag the stock 15-minute rule removed at a login, by its item guid: its entry and its row's slot
    // (a bank bag slot or a bag place).  _LoadItem fills it when a loader passes one; the loader mails the bag's contents (its rows come after the bag's)
    struct MWExpiredConjuredBag
    {
        uint32 entry = 0;
        uint8 slot = 0;
    };
    typedef std::map<ObjectGuid::LowType, MWExpiredConjuredBag> MWExpiredConjuredBagMap;
    Item* _LoadItem(CharacterDatabaseTransaction trans, uint32 zoneId, uint32 timeDiff, Field* fields, MWExpiredConjuredBagMap* expiredConjuredBags = nullptr);
    // T173: the contents of an expired conjured bag, loaded and out of every place, into mails of their own in the loader's transaction (the one that
    // deletes the bag and the contents' rows): from The Postmaster, naming the bag and where it was, ten years, twelve items a mail; one chat line.  where:
    // "your bags", "your bank", "your Norrath Bard bags"
    void _MailExpiredConjuredBagContents(CharacterDatabaseTransaction trans, ObjectGuid::LowType bagGuid, uint32 bagEntry, std::string const& where, std::vector<Item*> const& items);

    CinematicMgr _cinematicMgr;

    typedef GuidSet RefundableItemsSet;
    RefundableItemsSet m_refundableItems;
    void SendRefundInfo(Item* item);
    void RefundItem(Item* item);

    // know currencies are not removed at any point (0 displayed)
    void AddKnownCurrency(uint32 itemId);

    void AdjustQuestReqItemCount(Quest const* quest, QuestStatusData& questStatusData);

    [[nodiscard]] bool MustDelayTeleport() const { return m_bMustDelayTeleport; } // pussywizard: must delay teleports during player update to the very end
    void SetMustDelayTeleport(bool setting) { m_bMustDelayTeleport = setting; }
    [[nodiscard]] bool HasDelayedTeleport() const { return m_bHasDelayedTeleport; }
    void SetHasDelayedTeleport(bool setting) { m_bHasDelayedTeleport = setting; }

    uint8 GetLearnSpellSpecMask(uint32 spellId) const;

    MapReference m_mapRef;

    void UpdateCharmedAI();

    uint32 m_lastFallTime;
    float  m_lastFallZ;

    int32 m_MirrorTimer[MAX_TIMERS];
    bool _profileSwapReloading = false;   // MergedWorlds live profile swap: the spellbook is sent whole afterwards, so nothing is sent per spell
    bool _profileSwapSaveBlocked = false; // MergedWorlds live profile swap: the database is ahead of this object, which must not be written over it
    MWClassSet m_mwClassSet;              // MergedWorlds class system
    MWIdentityRow m_mwIdentities[MW_IDENTITY_WORLDS];   // MergedWorlds research 18 chunk 18.3: indexed by world
    std::vector<MWWorldPositionRow> m_mwWorldPositions; // MergedWorlds research 18 chunk 18.14
    uint8 m_mwLastWorld = MW_LAST_WORLD_UNKNOWN;        // MergedWorlds research 18 chunk 18.14: mw_character.last_world as last written this session
    MWLoginIdentityState m_mwLoginIdentity;             // MW-DEV 18.19b: the login by world identity (MWLoginIdentityState.h)
    bool m_mwLoginIdentityTick = false;                 // ... Player::Update runs _UpdateLoginIdentity (one member test a tick)
    bool m_mwLoginWard = false;                         // ... 18.19b2: the login ward is on (IsLoginWarded, RefuseWhileLoginWarded)
    std::unique_ptr<MWMetaState> m_mwMeta; // MergedWorlds Meta Progression (30-M2a), created at login
    std::array<float, MW_META_BONUS_SLOTS> m_mwMetaBonus = { };   // 30-M3a-core: the Meta bonus vector (GetMetaBonus), all 0 until a compute
    MWClassId m_mwLentAnnounced[MAX_MW_CLASS_SLOTS];  // 31-B22: the lent class last announced per slot (unset: none)
    uint16 m_mwClassListPlace = 0xFFFF;   // Stage 10 chunk 10.7: (world << 8 | plane) of the class list last sent in the world, 0xFFFF none (SendClassList)
    // MergedWorlds T1330 (PlayerOutsideLevel.cpp): a worn item or one in a class's row has a level outside Norrath (else a crossing costs this one
    // look); a check is asked for; the switches of a check run now; the retry of a refused one; the sleeping items the player was told of, and
    // whether another one stood in for it then
    bool m_mwHasOutsideItem = false;
    bool m_mwOutsideLevelCheck = false;
    bool m_mwOutsideSwitching = false;
    uint32 m_mwOutsideRetryTimer = 0;
    uint32 m_mwOutsideRetryDelay = 0;
    std::vector<std::pair<ObjectGuid, bool>> m_mwOutsideTold;
    bool m_mwWorldClampCheck = false;     // Stage 3b-2: work the world clamp out at the next update (RequestWorldLevelClampCheck)
    bool m_mwClassByteIsStandIn = false;  // Stage 5b (chunk 5b.1): the class byte stands in for a Primary of another world (IsClassByteStandIn)
    uint32 m_mwFormPowerMask = 0;         // MergedWorlds powers: a game identity form's power mask (SetFormPowerMask), 0 outside a form
    Powers m_mwFormDisplayPower = POWER_MANA; // ... and the power the form shows (GetDefaultDisplayPower)
    uint8 m_mwGameFormWorld = MW_CLASS_WORLD_NONE;  // Stage 10 chunk 10.2: the world whose game form is on (BeginGameForm .. EndGameForm)
    MWGameFormOwnValues m_mwGameFormOwn;            // ... the character's own values, taken by BeginGameForm
    uint8 m_mwGameFormLevelPutBack = 0;             // ... the own level EndGameForm's module is putting back, until the unit holds it (0: none)
    bool m_mwGameFormOwnLevelMoved = false;         // ... stage 10 chunk 10.10: SetClassProgress moved the own level in the form (_UpdateGameFormHold)
    bool m_mwOwnedLevelCheck = false;               // Stage 10 chunk 10.10b: bring the own level to an owned Primary's record (_UpdateOwnedPrimaryLevel)
    bool m_mwClassProgressUndoSet = false;          // ... the last SetClassProgress with a transaction kept the record before it (UndoClassProgress)
    bool m_mwClassProgressUndoAdded = false;        // ... that call added the record
    MWClassRecordRow m_mwClassProgressUndoRow;      // ... the record before it (world and key name the class)
    bool m_mwGameFormHeld = false;                  // ... the hold: set by the forced leave, cleared at the arrival or by Player::Update
    // Lane Core classset31 step D (D10): the in-place change's return mark (_LeaveGameFormInPlace sets it, _UpdateInPlaceFormReturn clears it once the
    // form is on again, at a map change, or when the map no longer wants the form): the form's world (MW_CLASS_WORLD_NONE: none) and the map it was
    // left on, the getMSTime it was set, the retry timer (1 s), and whether its 30 s line was logged.  The player's own thread only
    uint8 m_mwInPlaceFormWorld = MW_CLASS_WORLD_NONE;
    uint32 m_mwInPlaceFormMap = 0;
    uint32 m_mwInPlaceFormSinceMS = 0;
    uint32 m_mwInPlaceFormRetryTimer = 0;
    bool m_mwInPlaceFormLate = false;
    // Stage 10 chunk 10.11, the border (the player's own thread): the delayed teleport's re-entry from Player::Update is under way (the departure's
    // switch may run); the arrival repair is to look at the set (set at every arrival, SendInitialPacketsAfterAddToMap) and its retry timer, its last
    // logged wait, whether its switch ran (the map's form then goes on); the place a border crossed unfit left (MW_CLASS_WORLD_NONE: none known);
    // the getMSTime of the departure's switch (0: none), for the border's time logged at the arrival
    bool m_mwTeleportReentry = false;
    // Lane Core C4 step C: the arrival's kept-items walk is due (_UpdateKeptWorldItems), its retry timer and its last logged wait
    bool m_mwKeptWorldItemsCheck = false;
    uint32 m_mwKeptWorldItemsTimer = 0;
    std::string m_mwKeptWorldItemsWait;
    bool m_mwKeptWorldItemsTold = false;
    bool m_mwBorderArrivalCheck = false;
    // MW-DEV 18.27 1C: the picks to land, the session's first try (review N2: the one-hour cap is per session), the last refusal (quoted by MF2's
    // WARN line), and what _AppendServicePickLanding wrote, for memory after the commit
    std::vector<MWServicePick> m_mwServicePicks;
    uint32 m_mwServicePickFirstTryMS = 0;
    std::string m_mwServicePickLastRefusal;
    uint32 m_mwServicePickGiveUpRefusedMS = 0;  // MW-DEV 18.27 1C M2/M3: getMSTime() of the session's first refused give-up (one hour of refusals ends the picks); 0 none
    std::vector<MWWorldSetRow> m_mwServicePickRows;
    std::vector<MWActiveClass> m_mwServicePickRecords;
    bool m_mwServicePickFormTold = false;                   // 1C-H: BeginGameForm's "waits for the picks" line, once per login
    uint32 m_mwBorderRetryTimer = 0;
    std::string m_mwBorderWait;
    bool m_mwBorderRepaired = false;
    uint8 m_mwBorderLeftWorld = MW_CLASS_WORLD_NONE;
    uint8 m_mwBorderLeftPlane = 0;
    uint32 m_mwBorderStartMS = 0;
    bool m_mwBorderClientReady = false;             // ... the client set its player up after the arrival (SetBorderClientReady), and the time the
    uint32 m_mwBorderClientWaitMS = 0;              // repair has waited for it (it goes on without after 30 seconds)
    // Stage 10 chunk 10.11's fix batch: the arrival repair's switches since the arrival (its backoff); the chat lines a border's switches told since the
    // border began, and whether a border's switch runs (ShouldTellSwitchLine); a border marked the queues to leave (LeaveQueuesAfterBorder, the world
    // thread); the form's leave before the departure's switch, in ms (logged by _CrossBorder); the entry point TeleportToEntryPoint took for a teleport
    // that waits for its re-entry (put back if that re-entry is refused, review S6); the test tool's refusal of the next re-entry (Player::TeleportTo)
    uint8 m_mwBorderAttempts = 0;
    std::vector<MWClassId> m_mwBorderImportUnread;  // MW-DEV 18.27 old profiles: classes whose profile this border's switch could not read or check
    std::unordered_set<std::string> m_mwBorderTold;
    bool m_mwBorderChatQuiet = false;
    bool m_mwBorderLeaveQueues = false;
    uint32 m_mwBorderFormLeaveMS = 0;
    WorldLocation m_mwEntryPointTaken;
    bool m_mwDebugRefuseReentry = false;
    // Stage 10 chunk 10.12 and its fix batch (review S2): the arrival repair's step (d) since the set last fitted: none, its delayed teleport stored
    // (to m_mwBorderHomeMap from m_mwBorderHomeFromMap, its text told when it is taken), or done (taken, or refused at the homebind and at the race's
    // start: it waits, with one line); whether the race's start was tried.  Experience withheld while the set does not fit was logged (once a login)
    uint8 m_mwBorderHome = 0;
    bool m_mwBorderHomeRaceStart = false;
    uint32 m_mwBorderHomeMap = 0;
    // MergedWorlds (MW-DEV A1b, astral; plan A1b item 7): mw_character.flags as the login read them before the class set loads (HasAstralAccess)
    uint32 m_mwLoginCharacterFlags = 0;
    uint32 m_mwBorderHomeFromMap = 0;
    std::string m_mwBorderHomeText;
    bool m_mwUnfitXpLogged = false;
    uint32 m_mwLastXPCredited = 0;                  // MergedWorlds (37-E2 follow-up S): what the last GiveXP credited the Primary (RewardQuest's packet)
    bool m_mwAwardingExperience = false;            // MergedWorlds (37-E2): AwardBodyExperience is running (its re-entry guard)
    bool m_mwGameFormEnded = false;                 // ... a form ended since the login, at m_mwGameFormEndedAtMS (GameTime::GetGameTimeMS)
    uint64 m_mwGameFormEndedAtMS = 0;
    MWClassSwitchState m_mwClassSwitch;   // MergedWorlds class switch engine: the switch waiting on its cast (the player's map thread, or a command)
    uint32 m_mwClassSwitchSerial = 0;     // MergedWorlds class switch engine: see GetClassSwitchSerial
    bool _equipLevelCheckSuspended = false; // MergedWorlds class switch engine: see IsEquipLevelCheckSuspended
    float _mapArrivalMovementLeft = 0.0f; // MergedWorlds EQ levitation
    uint32 _ignoredArrivalTriggerID = 0;  // MergedWorlds EQ levitation
    bool _isInAirlessZone = false;        // MergedWorlds airless zones
    uint8 m_MirrorTimerFlags;
    uint8 m_MirrorTimerFlagsLast;
    bool m_isInWater;

    // Current teleport data
    WorldLocation teleportStore_dest;
    uint32 teleportStore_options;
    time_t mSemaphoreTeleport_Near;
    time_t mSemaphoreTeleport_Far;

    uint32 m_DelayedOperations;
    bool m_bMustDelayTeleport;
    bool m_bHasDelayedTeleport;
    bool m_canTeleport;
    bool m_canKnockback;

    std::unique_ptr<PetStable> m_petStable;

    // Temporary removed pet cache
    uint32 m_oldpetspell;

    // MergedWorlds 24-P3 (Rev 0 section 3, Rev 1 A.1): the live class pet of each bucket (guid; focused or held), the temporary-unsummon list
    // (the focused bucket's entry is stock's m_temporaryUnsummonedPetNumber), the bucket that holds or last held the focus, the deferred handover
    static bool s_mwClassPetsEnabled;
    ObjectGuid m_mwClassPets[MAX_MW_PET_BUCKETS];
    MWTempUnsummonedPet m_mwTempUnsummoned[MAX_MW_PET_BUCKETS];
    uint8 m_mwFocusedBucket = MW_PET_BUCKET_CHARACTER;
    bool m_mwFocusHandoverPending = false;
    bool m_mwDismissFirstCast = false;           // review r1: a key-on dismiss-pet-first cast is running (Spell::_cast, its scope only)
    ObjectGuid m_mwSlotGuardian;                 // review r1: the guardian that took the frame inside one (the only one _UnsummonSlotGuardian replaces)
    // MergedWorlds 24-P3c (D.2): 0x568's mark (dirty), a resend asked, the mark noted with the map's object update pass (due), the last bytes sent
    bool m_mwClassPetsDirty = false;
    bool m_mwClassPetsResend = false;
    bool m_mwClassPetsDue = false;
    uint32 m_mwClassPetsDuePass = 0;
    uint32 m_mwClassPetsSentCount = 0;
    std::vector<uint8> m_mwClassPetsLastSent;
    // MergedWorlds T1631: 0x567
    static bool s_mwPetBarsEnabled;
    void _AppendPetSpells(WorldPacket& data, Pet* pet, bool stateOnly);     // SMSG_PET_SPELLS after its guid; stateOnly: no time left, no cooldowns
    [[nodiscard]] bool _HasOtherCommandedPets() const;
    bool m_mwPetBarsActive = false;
    bool m_mwPetBarsResend = false;
    uint32 m_mwPetBarsTimerMs = 0;
    std::vector<uint8> m_mwPetBarsLastState;

    AchievementMgr* m_achievementMgr;
    ReputationMgr*  m_reputationMgr;

    SpellCooldowns m_spellCooldowns;

    uint32 m_ChampioningFaction;

    InstanceTimeMap _instanceResetTimes;
    uint32 _pendingBindId;
    uint32 _pendingBindTimer;
    // MergedWorlds gm-summon
    uint32 _gmSummonMapId = 0;
    uint32 _gmSummonInstanceId = 0;
    time_t _gmSummonExpireTime = 0;

    uint32 _activeCheats;

    // duel health and mana reset attributes
    uint32 healthBeforeDuel;
    uint32 manaBeforeDuel;

    bool m_isInstantFlightOn;

    uint32 m_flightSpellActivated;

    WorldLocation _corpseLocation;

    Optional<float> _farSightDistance = { };

    bool _wasOutdoor;

    PlayerSettingMap m_charSettingsMap;

    Seconds m_creationTime;

    bool _expectingChangeTransport;
    uint32 _pendingFlightChangeCounter;
    uint32 _mapChangeOrderCounter;
};

void AddItemsSetItem(Player* player, Item* item);
void RemoveItemsSetItem(Player* player, ItemTemplate const* proto);

// MergedWorlds four carried inventories (stage 9): the walk over the items is worked out by _GetCarriedItemsInOrder (PlayerCarriedInventory.cpp), so
// this header needs nothing of Bag.  A visitor may return void, or bool (false stops the walk)
template<class F>
bool Player::ForEachCarriedItem(uint8 inventoryMask, F&& visit) const
{
    std::vector<std::pair<Item*, uint8>> items;
    _GetCarriedItemsInOrder(inventoryMask, items);
    for (std::pair<Item*, uint8> const& entry : items)
    {
        if constexpr (std::is_same_v<decltype(visit(entry.first, entry.second)), bool>)
        {
            if (!visit(entry.first, entry.second))
                return false;
        }
        else
            visit(entry.first, entry.second);
    }
    return true;
}

#endif
