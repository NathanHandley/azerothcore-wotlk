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

/// \addtogroup u2w
/// @{
/// \file

#ifndef __WORLDSESSION_H
#define __WORLDSESSION_H

#include "AccountMgr.h"
#include "AddonMgr.h"
#include "AuthDefines.h"
#include "CircularBuffer.h"
#include "Common.h"
#include "DatabaseEnv.h"
#include "Duration.h"
#include "GossipDef.h"
#include "MWCreateBlock.h"
#include "Optional.h"
#include "Packet.h"
#include "QueryHolder.h"
#include "SharedDefines.h"
#include "World.h"
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>

class Creature;
class GameObject;
class InstanceSave;
class Item;
class LoadPetFromDBQueryHolder;
class Object;
class Pet;
class Player;
class Quest;
class SpellCastTargets;
class Unit;
class Warden;
class WorldPacket;
class WorldSocket;
class AsynchPetSummon;
struct AreaTableEntry;
struct AuctionEntry;
struct CharacterCacheEntry;
struct DeclinedName;
struct ItemTemplate;
struct MovementInfo;
struct TradeStatusInfo;

namespace lfg
{
    struct LfgJoinResultData;
    struct LfgPlayerBoot;
    struct LfgProposal;
    struct LfgQueueStatusData;
    struct LfgPlayerRewardData;
    struct LfgRoleCheck;
    struct LfgUpdateData;
}

namespace WorldPackets
{
    namespace LFG
    {
        class LFGJoin;
        class LFGLeave;
    }

    namespace Chat
    {
        class EmoteClient;
    }

    namespace Character
    {
        class LogoutCancel;
        class LogoutRequest;
        class ShowingCloak;
        class ShowingHelm;
        class PlayerLogout;
        class PlayedTimeClient;
    }

    namespace Totem
    {
        class TotemDestroyed;
    }

    namespace Bank
    {
        class AutoBankItem;
        class AutoStoreBankItem;
        class BuyBankSlot;
        class BankShowTab;
    }

    namespace Combat
    {
        class SetSheathed;
    }

    namespace Guild
    {
        class QueryGuildInfo;
        class GuildCreate;
        class GuildInviteByName;
        class AcceptGuildInvite;
        class GuildDeclineInvitation;
        class GuildGetInfo;
        class GuildGetRoster;
        class GuildPromoteMember;
        class GuildDemoteMember;
        class GuildOfficerRemoveMember;
        class GuildLeave;
        class GuildDelete;
        class GuildUpdateMotdText;
        class GuildAddRank;
        class GuildDeleteRank;
        class GuildUpdateInfoText;
        class GuildSetMemberNote;
        class GuildEventLogQuery;
        class GuildBankRemainingWithdrawMoneyQuery;
        class GuildPermissionsQuery;
        class GuildSetRankPermissions;
        class GuildBankActivate;
        class GuildBankQueryTab;
        class GuildBankDepositMoney;
        class GuildBankWithdrawMoney;
        class GuildBankSwapItems;
        class GuildBankBuyTab;
        class GuildBankUpdateTab;
        class GuildBankLogQuery;
        class GuildBankTextQuery;
        class GuildBankSetTabText;
        class GuildSetGuildMaster;
        class SaveGuildEmblem;
    }

    namespace Misc
    {
        class MinimapPingClient;
        class RandomRollClient;
        class Complain;
    }

    namespace Pet
    {
        class DismissCritter;
        class PetAbandon;
        class PetStopAttack;
        class PetSpellAutocast;
        class RequestPetInfo;
    }

    namespace Query
    {
        class NameQuery;
        class TimeQuery;
        class CorpseMapPositionQuery;
    }

    namespace Item
    {
        class SplitItem;
        class SwapInventoryItem;
        class AutoEquipItemSlot;
        class SwapItem;
        class AutoEquipItem;
        class DestroyItem;
        class ReadItem;
        class SellItem;
        class BuybackItem;
        class BuyItemInSlot;
        class BuyItem;
        class ListInventory;
        class AutoStoreBagItem;
        class WrapItem;
        class SocketGems;
        class CancelTempEnchantment;
        class ItemRefundInfo;
        class ItemRefund;
    }

    namespace Quest
    {
        class QuestPushResultClient;
        class QuestGiverQuestAutoLaunch;
        class QuestLogSwapQuest;
        class QuestLogRemoveQuest;
        class QuestConfirmAcceptClient;
        class PushQuestToParty;
    }

    namespace Calendar
    {
        class GetEvent;
        class GuildFilter;
        class ArenaTeam;
        class CalendarComplain;
    }

    namespace NPC
    {
        class Hello;
        class TrainerBuySpell;
    }

    namespace Instance
    {
        class SetDungeonDifficultyClient;
        class SetRaidDifficultyClient;
        class ResetInstances;
        class InstanceLockResponse;
    }
}

enum AccountDataType
{
    GLOBAL_CONFIG_CACHE             = 0,                    // 0x01 g
    PER_CHARACTER_CONFIG_CACHE      = 1,                    // 0x02 p
    GLOBAL_BINDINGS_CACHE           = 2,                    // 0x04 g
    PER_CHARACTER_BINDINGS_CACHE    = 3,                    // 0x08 p
    GLOBAL_MACROS_CACHE             = 4,                    // 0x10 g
    PER_CHARACTER_MACROS_CACHE      = 5,                    // 0x20 p
    PER_CHARACTER_LAYOUT_CACHE      = 6,                    // 0x40 p
    PER_CHARACTER_CHAT_CACHE        = 7,                    // 0x80 p
};

#define NUM_ACCOUNT_DATA_TYPES        8

#define GLOBAL_CACHE_MASK           0x15
#define PER_CHARACTER_CACHE_MASK    0xEA

struct AccountData
{
    AccountData() :  Data("") {}

    time_t Time{0};
    std::string Data;
};

enum PartyOperation
{
    PARTY_OP_INVITE = 0,
    PARTY_OP_UNINVITE = 1,
    PARTY_OP_LEAVE = 2,
    PARTY_OP_SWAP = 4
};

enum BFLeaveReason
{
    BF_LEAVE_REASON_CLOSE     = 0x00000001,
    //BF_LEAVE_REASON_UNK1      = 0x00000002, (not used)
    //BF_LEAVE_REASON_UNK2      = 0x00000004, (not used)
    BF_LEAVE_REASON_EXITED    = 0x00000008,
    BF_LEAVE_REASON_LOW_LEVEL = 0x00000010,
};

enum ChatRestrictionType
{
    ERR_CHAT_RESTRICTED = 0,
    ERR_CHAT_THROTTLED  = 1,
    ERR_USER_SQUELCHED  = 2,
    ERR_YELL_RESTRICTED = 3
};

enum DeclinedNameResult
{
    DECLINED_NAMES_RESULT_SUCCESS = 0,
    DECLINED_NAMES_RESULT_ERROR = 1
};

enum CharterTypes
{
    GUILD_CHARTER_TYPE                            = 9,
    ARENA_TEAM_CHARTER_2v2_TYPE                   = 2,
    ARENA_TEAM_CHARTER_3v3_TYPE                   = 3,
    ARENA_TEAM_CHARTER_5v5_TYPE                   = 5
};

class LoginQueryHolder : public CharacterDatabaseQueryHolder
{
public:
    LoginQueryHolder(uint32 accountId, ObjectGuid guid);

    ObjectGuid GetGuid() const { return _guid; }
    uint32 GetAccountId() const { return _accountId; }
    bool Initialize();
    // MW-DEV 18.19a: the world this login enters by identity (MSG_MW_LOGIN_IDENTITY, Handlers\MWLoginIdentity.h); 0xFF: a plain login
    uint8 GetMWLoginWorld() const { return _mwLoginWorld; }
    void SetMWLoginWorld(uint8 world) { _mwLoginWorld = world; }

private:
    uint32 _accountId;
    ObjectGuid _guid;
    uint8 _mwLoginWorld = 0xFF;
};

// MW-DEV 18.15a (research 18 chunk 18.15; the code is Handlers\MWCharEnum.h/.cpp): one character of the last framed character list, kept by the
// session for 18.19's request (memory only): the saved world and, per LISTED world, its reason (0: loginable).  A world not in the map is not
// listed.  The saved world is always listed (reason 3 when its module is off)
class MWEnumQueryHolder;
struct MWPlaySetBlock;                 // MWCharEnum.h (18.30c)
class MWCharacterServiceQueryHolder;    // MW-DEV 18.27 1A (Handlers\MWCharacterService.cpp)
class MWCharacterServiceStateHolder;    // MW-DEV 18.27 1D (Handlers\MWCharacterService.h)
struct MWCharacterServiceRequest;
struct MWEnumCharacterCache
{
    uint8 SavedWorld = 0;
    std::map<uint8, uint8> ReasonByWorld;
    uint16 SpotWorldMask = 0;       // MW-DEV 18.19 review S3c: bit w set when world w's entry has a stored spot (MW_ENUM_ID_HAS_POSITION)
    bool HasHomebind = false;       // T903: the character_homebind row as listed (0x570's reason 7 takes it as Player::_LoadHomeBind does)
    uint32 HomebindMap = 0;
    float HomebindX = 0.0f;
    float HomebindY = 0.0f;
    float HomebindZ = 0.0f;
};

// MW-DEV 18.19a (research 18 chunk 18.19, PLAN Rev 1 S14; the code is Handlers\MWLoginIdentity.h/.cpp): a login by identity the session
// accepted (MSG_MW_LOGIN_IDENTITY answered 0).  One per session; world 0xFF (MW_LOGIN_IDENTITY_NO_WORLD): none
struct MWLoginIdentityStash
{
    ObjectGuid Guid;
    uint8 World = 0xFF;
    uint32 IssuedMS = 0;
};

constexpr Seconds PLAY_TIME_LIMIT_APPROACHING_PARTIAL = Hours(2) + Minutes(30);
constexpr Seconds PLAY_TIME_LIMIT_PARTIAL             = Hours(3);
constexpr Seconds PLAY_TIME_LIMIT_APPROACHING_FULL    = Hours(4) + Minutes(30);
constexpr Seconds PLAY_TIME_LIMIT_FULL                = Hours(5);

enum PlayTimeFlag : uint32
{
    PTF_APPROACHING_PARTIAL_PLAY_TIME = 0x1000,
    PTF_APPROACHING_NO_PLAY_TIME      = 0x2000,
    PTF_UNK_1                         = 0x20000000,
    PTF_UNK_2                         = 0x40000000,
    PTF_UNHEALTHY_TIME                = 0x80000000,
};

//class to deal with packet processing
//allows to determine if next packet is safe to be processed
class PacketFilter
{
public:
    explicit PacketFilter(WorldSession* pSession) : m_pSession(pSession) {}
    virtual ~PacketFilter() = default;

    virtual bool Process(WorldPacket* /*packet*/) { return true; }
    [[nodiscard]] virtual bool ProcessUnsafe() const { return true; }

protected:
    WorldSession* const m_pSession;
};
//process only thread-safe packets in Map::Update()
class MapSessionFilter : public PacketFilter
{
public:
    explicit MapSessionFilter(WorldSession* pSession) : PacketFilter(pSession) {}
    ~MapSessionFilter() override = default;

    bool Process(WorldPacket* packet) override;
    //in Map::Update() we do not process player logout!
    [[nodiscard]] bool ProcessUnsafe() const override { return false; }
};

//class used to filer only thread-unsafe packets from queue
//in order to update only be used in World::UpdateSessions()
class WorldSessionFilter : public PacketFilter
{
public:
    explicit WorldSessionFilter(WorldSession* pSession) : PacketFilter(pSession) {}
    ~WorldSessionFilter() override = default;

    bool Process(WorldPacket* packet) override;
};

// Proxy structure to contain data passed to callback function,
// only to prevent bloating the parameter list
class CharacterCreateInfo
{
    friend class WorldSession;
    friend class Player;

public:
    explicit CharacterCreateInfo(std::string name = "", uint8 race = 0, uint8 playerClass = 0,
        uint8 gender = GENDER_NONE, uint8 skin = 0, uint8 face = 0, uint8 hairStyle = 0, uint8 hairColor = 0,
        uint8 facialHair = 0)
        : Name(std::move(name)), Race(race), Class(playerClass), Gender(gender), Skin(skin), Face(face),
        HairStyle(hairStyle), HairColor(hairColor), FacialHair(facialHair) { }

    // MergedWorlds research 18 chunk 18.4a: the core create block (MWCreateBlock.h), parsed by HandleCharCreateOpcode; present false without one
    MWCreateBlock const& GetMWCreate() const { return MWCreate; }
    uint8 GetRace() const { return Race; }
    uint8 GetClass() const { return Class; }
    uint8 GetGender() const { return Gender; }
    std::string const& GetName() const { return Name; }
    std::vector<uint8> const& GetModData() const { return ModData; }   // The bytes after the create block (mod-everquest's 9)

protected:
    /// User specified variables
    std::string Name;
    uint8 Race = 0;
    uint8 Class = 0;
    uint8 Gender = GENDER_NONE;
    uint8 Skin = 0;
    uint8 Face = 0;
    uint8 HairStyle = 0;
    uint8 HairColor = 0;
    uint8 FacialHair = 0;
    uint8 OutfitId = 0;
    std::vector<uint8> ModData; // Anything the client sent after the standard fields, for modules
    MWCreateBlock MWCreate;     // MergedWorlds research 18 chunk 18.4a

    /// Server side data
    uint8 CharCount = 0;
};

struct CharacterRenameInfo
{
    friend class WorldSession;

protected:
    ObjectGuid Guid;
    std::string Name;
};

struct CharacterCustomizeInfo : public CharacterRenameInfo
{
    friend class Player;
    friend class WorldSession;

protected:
    uint8 Gender = GENDER_NONE;
    uint8 Skin = 0;
    uint8 Face = 0;
    uint8 HairStyle = 0;
    uint8 HairColor = 0;
    uint8 FacialHair = 0;
};

struct CharacterFactionChangeInfo : public CharacterCustomizeInfo
{
    friend class Player;
    friend class WorldSession;

protected:
    uint8 Race = 0;
    bool FactionChange = false;
    std::vector<uint8> ModData; // Anything the client sent after the standard fields, for modules
};

// MW-DEV 18.27 1B (BUILD-PLAN-1B): how the character service's run of the stock race and faction conversion (WorldSession::_AppendRaceFactionChange)
// differs from the stock one.  The defaults are the stock callback's: its writes are unchanged
struct MWRaceChangeOptions
{
    bool moveSavedPosition = true;      // PLAN-1827-1 Q5: the faction part moves the saved position to the capital (the service: only when saved in Azeroth)
    bool resetAzerothPosition = false;  // Q5: the faction part makes world 0's mw_character_world_position row (sub 0) the capital
    bool convertMail = false;           // T1312: the faction part converts the items in the character's mails, but those of an unpaid cash on delivery
    bool convertOwned = false;          // T1312: and every other item the character owns (put-away worn sets, old profiles); not the mails', not the account bank's
    bool keepArenaTeams = false;        // T1312: the faction part leaves the arena teams alone (the service: with AllowTwoSide.Interaction.Arena, as the guild)
    bool keepWithoutCounterpart = false; // T1312: an item whose pair is only a placeholder (the stock table's coin, cloth and tabard) stays as it is
};

struct PacketCounter
{
    time_t lastReceiveTime;
    uint16 amountCounter;
};

/// Player session in the World
class WorldSession
{
public:
    WorldSession(uint32 id, std::string&& name, uint32 accountFlags, std::shared_ptr<WorldSocket> sock,
        AccountTypes sec, uint8 expansion, time_t mute_time, LocaleConstant locale, uint32 recruiter, bool isARecruiter,
        bool skipQueue, uint32 TotalTime);
    ~WorldSession();

    uint32 GetAccountFlags() const { return _accountFlags; }
    bool HasAccountFlag(uint32 flag) const { return (_accountFlags & flag) != 0; }
    void UpdateAccountFlag(uint32 flag, bool remove = false);
    void ValidateAccountFlags();

    bool IsGMAccount() const;
    bool IsTrialAccount() const;
    bool IsInternetGameRoomAccount() const;
    bool IsRecurringBillingAccount() const;
    bool IsAffectedByCAIS() const;

    uint8 GetBillingPlanFlags() const;

    bool PlayerLoading() const { return m_playerLoading; }
    // MergedWorlds live profile swap: Player::ReloadProfileFromDB runs the login loaders on a character that is already in the world, and they
    // only behave as they do at login (nothing they add is marked as needing a save) while this is set.  Nothing else may set it
    void SetPlayerLoadingForProfileSwap(bool loading) { m_playerLoading = loading; }
    bool PlayerLogout() const { return m_playerLogout; }
    bool PlayerRecentlyLoggedOut() const { return m_playerRecentlyLogout; }
    bool PlayerLogoutWithSave() const { return m_playerLogout && m_playerSave; }

    void ReadAddonsInfo(ByteBuffer& data);
    void SendAddonsInfo();

    void ReadMovementInfo(WorldPacket& data, MovementInfo* mi);
    void WriteMovementInfo(WorldPacket* data, MovementInfo* mi);
    void SynchronizeMovement(MovementInfo& movementInfo);
    void HandleMoverRelocation(MovementInfo& movementInfo, Unit* mover);
    bool VerifyMovementInfo(MovementInfo const& movementInfo, Player* plrMover, Unit* mover, Opcodes opcode) const;
    bool ProcessMovementInfo(MovementInfo& movementInfo, Unit* mover, Player* plrMover, WorldPacket& recvData);

    void SendPacket(WorldPacket const* packet);
    void SendPetNameInvalid(uint32 error, std::string const& name, DeclinedName* declinedName);
    void SendPartyResult(PartyOperation operation, std::string const& member, PartyResult res, uint32 val = 0);

    void SendAreaTriggerMessage(std::string_view str);

    template<typename... Args>
    void SendAreaTriggerMessage(char const* fmt, Args&&... args)
    {
        if (!m_playerLoading)
            SendAreaTriggerMessage(Acore::StringFormat(fmt, std::forward<Args>(args)...));
    }
    template<typename... Args>
    void SendAreaTriggerMessage(uint32 strId, Args&&... args)
    {
        if (!m_playerLoading)
            SendAreaTriggerMessage(Acore::StringFormat(GetAcoreString(strId), std::forward<Args>(args)...));
    }

    void SendSetPhaseShift(uint32 phaseShift);
    void SendTimeQueryResponse();

    void SendAuthResponse(uint8 code, bool shortForm, uint32 queuePos = 0);
    void SendClientCacheVersion(uint32 version);

    AccountTypes GetSecurity() const { return _security; }
    bool CanSkipQueue() const { return _skipQueue; }

    // RBAC
    rbac::RBACData* GetRBACData() const { return _RBACData; }
    bool HasPermission(uint32 permissionId);
    void LoadPermissions();
    QueryCallback LoadPermissionsAsync();
    void InvalidateRBACData();

    /// For unit testing - initializes RBAC data without database access
    void InitRBACDataForTest();
    uint32 GetAccountId() const { return _accountId; }
    Player* GetPlayer() const { return _player; }
    std::string const& GetPlayerName() const;
    std::string GetPlayerInfo() const;

    uint32 GetCurrentVendor() const { return m_currentVendorEntry; }
    void SetCurrentVendor(uint32 vendorEntry) { m_currentVendorEntry = vendorEntry; }

    ObjectGuid::LowType GetGuidLow() const;
    void SetSecurity(AccountTypes security) { _security = security; }
    std::string const& GetRemoteAddress() { return m_Address; }
    void SetPlayer(Player* player);
    uint8 Expansion() const { return m_expansion; }

    void SetTotalTime(uint32 TotalTime) { m_total_time = TotalTime; }
    uint32 GetTotalTime() const { return m_total_time; }

    void InitWarden(SessionKey const&, std::string const& os);
    Warden* GetWarden();

    /// Session in auth.queue currently
    void SetInQueue(bool state) { m_inQueue = state; }

    // Playtime limit
    Seconds GetCreateTime() const { return _createTime; }
    // Measured from session creation (authentication), so login queue and character select count
    // toward the limits. Matches the VMaNGOS behaviour this is ported from.
    Seconds GetConsecutivePlayTime(Seconds now) const { return (now - _createTime) + _previousPlayTime; }
    Seconds GetPreviousPlayedTime() const { return _previousPlayTime; }
    void SetPreviousPlayedTime(Seconds playedTime) { _previousPlayTime = playedTime; }
    void CheckPlayedTimeLimit(Seconds now);
    void SendPlayTimeWarning(PlayTimeFlag flag, int32 playTimeRemaining);

    /// Is the user engaged in a log out process?
    bool IsLoggingOut() const { return _logoutTime || m_playerLogout; }

    /// Engage the logout process for the user
    void SetLogoutStartTime(time_t requestTime)
    {
        _logoutTime = requestTime;
    }

    /// Is logout cooldown expired?
    bool ShouldLogOut(time_t currTime) const
    {
        return (_logoutTime > 0 && currTime >= _logoutTime + 20);
    }

    void LogoutPlayer(bool save, bool redirecting = false);
    // MergedWorlds 8c1 (T391): the next LogoutPlayer of this session does not save the player, whoever calls it (the deferred logout in
    // Update, the destructor, a kick); used once, then cleared.  For a module's failure path that must not write the player back.
    void SetLogoutWithoutSave() { _logoutWithoutSave = true; }
    bool IsLogoutWithoutSave() const { return _logoutWithoutSave; }
    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h): while PlayerScript::OnPlayerBeforePetCommand runs from a pet-command site, which
    // site and the pet cast's cast count, for MWModuleGuardians::EndPetCast.  Set only by MWModuleGuardians::PetCommandScope
    int16 GetMWPetCommandCast() const { return _mwPetCommandCast; }
    void SetMWPetCommandCast(int16 cast) { _mwPetCommandCast = cast; }
    void KickPlayer(bool setKicked = true) { return this->KickPlayer("Unknown reason", setKicked); }
    // MergedWorlds CORE-QUEUE 8c2 (Lane CoH's finding): a string literal converts to bool before std::string, so KickPlayer("reason") picked the
    // overload above and logged "Unknown reason"; this one takes it
    void KickPlayer(char const* reason, bool setKicked = true) { return this->KickPlayer(std::string(reason), setKicked); }
    void KickPlayer(std::string const& reason, bool setKicked = true);

    // Returns true if all contained hyperlinks are valid
    // May kick player on false depending on world config (handler should abort)
    bool ValidateHyperlinksAndMaybeKick(std::string_view str);
    // MergedWorlds (30-M4b, Integrator T1188): the same for a message the caller may change: a failing mwmeta link (another grid version, an unknown
    // node, edited text) is first rewritten as its plain [text] (Acore::Hyperlinks::StripInvalidMWMetaLinks), then the check above runs.  Chat and
    // tickets pass a std::string and take this one
    bool ValidateHyperlinksAndMaybeKick(std::string& str);
    // Returns true if the message contains no hyperlinks
    // May kick player on false depending on world config (handler should abort)
    bool DisallowHyperlinksAndMaybeKick(std::string_view str);

    void QueuePacket(WorldPacket* new_packet);
    bool Update(uint32 diff, PacketFilter& updater);

    /// Handle the authentication waiting queue (to be completed)
    void SendAuthWaitQueue(uint32 position);

    //void SendTestCreatureQueryOpcode(uint32 entry, ObjectGuid guid, uint32 testvalue);
    void SendNameQueryOpcode(ObjectGuid guid);

    void SendTrainerList(Creature* npc);
    void SendListInventory(ObjectGuid guid, uint32 vendorEntry = 0);
    void SendShowBank(ObjectGuid guid, uint8 world = 0); // MergedWorlds: world opens the bank window on that world's tab
    bool IsPlayerBanker() const; // MergedWorlds: the player is its own banker (SendShowBank with its GUID)
    void ClearPlayerBanker(); // MergedWorlds: ... and stops being: the window that opened is over
    // MergedWorlds: the guild bank shown with the player as its own banker, with no vault in reach (mod-rowow's Kafra guild storage), as
    // SendShowBank with the player's GUID shows the bank.  An empty GUID ends it
    void SendShowGuildBank(ObjectGuid guid);
    bool CanOpenMailBox(ObjectGuid guid);
    void SendShowMailBox(ObjectGuid guid);
    void SendMailList();
    void SendTabardVendorActivate(ObjectGuid guid);
    void SendSpiritResurrect();
    void SendBindPoint(Creature* npc);

    void SendBattleGroundList(ObjectGuid guid, BattlegroundTypeId bgTypeId = BATTLEGROUND_RB);

    void SendTradeStatus(TradeStatusInfo const& info);
    void SendUpdateTrade(bool trader_data = true);
    void SendCancelTrade(TradeStatus status);

    void SendPetitionQueryOpcode(ObjectGuid petitionguid);

    // Spell
    void HandleClientCastFlags(WorldPacket& recvPacket, uint8 castFlags, SpellCastTargets& targets);

    // Pet
    void SendPetNameQuery(ObjectGuid guid, uint32 petnumber);
    void SendStablePet(ObjectGuid guid);
    void SendStablePetCallback(ObjectGuid guid, PreparedQueryResult result);
    void SendStableResult(uint8 guid);
    bool CheckStableMaster(ObjectGuid guid);

    // Account Data
    AccountData* GetAccountData(AccountDataType type) { return &m_accountData[type]; }
    void SetAccountData(AccountDataType type, time_t tm, std::string const& data);
    void SendAccountDataTimes(uint32 mask);
    void LoadAccountData(PreparedQueryResult result, uint32 mask);

    void LoadTutorialsData(PreparedQueryResult result);
    void SendTutorialsData();
    void SaveTutorialsData(CharacterDatabaseTransaction trans);
    uint32 GetTutorialInt(uint8 index) const { return m_Tutorials[index]; }
    void SetTutorialInt(uint8 index, uint32 value)
    {
        if (m_Tutorials[index] != value)
        {
            m_Tutorials[index] = value;
            m_TutorialsChanged = true;
        }
    }
    //auction
    void SendAuctionHello(ObjectGuid guid, Creature* unit);
    void SendAuctionCommandResult(uint32 auctionId, uint32 Action, uint32 ErrorCode, uint32 bidError = 0);
    void SendAuctionBidderNotification(uint32 location, uint32 auctionId, ObjectGuid bidder, uint32 bidSum, uint32 diff, uint32 item_template);
    void SendAuctionOwnerNotification(AuctionEntry* auction);

    //Item Enchantment
    void SendEnchantmentLog(ObjectGuid target, ObjectGuid caster, uint32 itemId, uint32 enchantId);
    void SendItemEnchantTimeUpdate(ObjectGuid Playerguid, ObjectGuid Itemguid, uint32 slot, uint32 Duration);

    //Taxi
    void SendTaxiStatus(ObjectGuid guid);
    void SendTaxiMenu(Creature* unit);
    void SendDoFlight(uint32 mountDisplayId, uint32 path, uint32 pathNode = 0);
    bool SendLearnNewTaxiNode(Creature* unit);
    void SendDiscoverNewTaxiNode(uint32 nodeid);

    // Guild/Arena Team
    void SendArenaTeamCommandResult(uint32 team_action, std::string const& team, std::string const& player, uint32 error_id = 0);
    void SendNotInArenaTeamPacket(uint8 type);
    void SendPetitionShowList(ObjectGuid guid);

    void BuildPartyMemberStatsChangedPacket(Player* player, WorldPacket* data);

    void DoLootRelease(ObjectGuid lguid);

    // Account mute time
    time_t m_muteTime;

    // Locales
    LocaleConstant GetSessionDbcLocale() const { return m_sessionDbcLocale; }
    LocaleConstant GetSessionDbLocaleIndex() const { return m_sessionDbLocaleIndex; }
    std::string GetAcoreString(uint32 entry) const;
    std::string const* GetModuleString(std::string module, uint32 id) const;

    uint32 GetLatency() const { return m_latency; }
    void SetLatency(uint32 latency) { m_latency = latency; }

    std::atomic<time_t> m_timeOutTime;
    void UpdateTimeOutTime(uint32 diff)
    {
        if (time_t(diff) > m_timeOutTime)
            m_timeOutTime = 0;
        else
            m_timeOutTime -= diff;
    }
    void ResetTimeOutTime(bool onlyActive)
    {
        if (GetPlayer())
            m_timeOutTime = int32(sWorld->getIntConfig(CONFIG_SOCKET_TIMEOUTTIME_ACTIVE));
        else if (!onlyActive)
            m_timeOutTime = int32(sWorld->getIntConfig(CONFIG_SOCKET_TIMEOUTTIME));
    }
    bool IsConnectionIdle() const
    {
        return (m_timeOutTime <= 0 && !m_inQueue);
    }

    // Recruit-A-Friend Handling
    uint32 GetRecruiterId() const { return recruiterId; }
    bool IsARecruiter() const { return isRecruiter; }

    // Packets cooldown
    time_t GetCalendarEventCreationCooldown() const { return _calendarEventCreationCooldown; }
    void SetCalendarEventCreationCooldown(time_t cooldown) { _calendarEventCreationCooldown = cooldown; }

    // Time Synchronisation
    void ResetTimeSync();
    void SendTimeSync();

    // Movement packet order
    uint32 GetOrderCounter() const { return _orderCounter; }
    void IncrementOrderCounter() { ++_orderCounter; }
public:                                                 // opcodes handlers
    void Handle_NULL(WorldPacket& null);                // not used
    void Handle_EarlyProccess(WorldPacket& recvPacket); // just mark packets processed in WorldSocket::OnRead
    void Handle_ServerSide(WorldPacket& recvPacket);    // sever side only, can't be accepted from client
    void Handle_Deprecated(WorldPacket& recvPacket);    // never used anymore by client

    void HandleCharEnumOpcode(WorldPacket& recvPacket);
    void HandleCharDeleteOpcode(WorldPacket& recvPacket);
    void HandleCharCreateOpcode(WorldPacket& recvPacket);
    void HandlePlayerLoginOpcode(WorldPacket& recvPacket);
    // MergedWorlds devops: world handoff (MWDevops/MWHandoff.cpp)
    void MWHandoffEnterWorld(ObjectGuid playerGuid);
    std::shared_ptr<WorldSocket> const& MWGetSocket() const { return m_Socket; }
    // MW-DEV 18.15a: mwHolder set for an announced session's list (the framed block), null for the legacy list
    void HandleCharEnum(PreparedQueryResult result, MWEnumQueryHolder const* mwHolder = nullptr);
    // MW-DEV 18.15a: the session announced the framed list (CMSG_CHAR_ENUM's body was MW_ENUM_ANNOUNCE_MAGIC, MWCharEnum.h); never cleared
    bool MWEnumAnnounced() const { return _mwEnumAnnounced; }
    // MW-DEV 18.30c (PLAN-1830c sections 2, 3 and 8; DESIGN.md D625a; MWCharEnum.h has the wire): THE one reader of "does this session play
    // world".  The account's and server's answer (MWClassMgr::IsWorldPlayedBy, the world modules' handlers) narrowed by the session's play set
    // (D625a: the set narrows, never widens); Azeroth (0) and Norrath (5) are never narrowed (Nathan Q56); a session that never stored a set gets
    // the account's answer alone (the fallback: today's client); a world at or past MAX_MW_WORLDS is not played.  Every reader goes through it:
    // the framed list, LoadFromDB's re-check, the class list's played flag and the modules' in-world gates (18.30d/e).  Threads: at the glue the
    // set may still change, so only the world thread reads it there (the list, the login's re-check before the player is added); once a player
    // loads it is frozen (see the members), so the player's map thread may read it too.  Never from a network thread (the auth session runs
    // before any list request: mod-rowow's RecordClientContent keeps its own content flag, PLAN Q10).  IsWorldPlayedBy's handlers allow any thread
    bool PlaysWorld(uint8 world) const;
    // MW-DEV 18.30c: the session's stored play set (worlds 0-15, Azeroth and Norrath always set); nullopt: none stored (the fallback)
    Optional<uint16> GetMWPlaySet() const;
    // MW-DEV 18.30c: PlaysWorld for worlds 0 to MAX_MW_WORLDS - 1 as a mask (the class list's flag, its INFO line and GM .mwplay show)
    uint16 GetMWPlayedMask() const;
    // MW-DEV 18.30c: stores a read block (MWCharEnum::ReadPlaySetBlock) as the session's play set: the list request and GM .mwplay inject (source
    // names it in the lines).  None: nothing.  Malformed, or a player loading or in the world (a list request is STATUS_AUTHED, so a modified client
    // can send one in the world): a WARN line, the stored set kept.  Set: stored, with an INFO line when the stored set changed (the first store
    // included).  True when stored.  The world thread only (the session's own packets and GM commands)
    bool ApplyMWPlaySet(MWPlaySetBlock const& block, char const* source);
    // MW-DEV 18.15a: a character of the last framed list (null: not in it, or the last list was legacy).  For 18.19's request
    MWEnumCharacterCache const* GetMWEnumCharacter(ObjectGuid::LowType guidLow) const
    {
        auto itr = _mwEnumIdentities.find(guidLow);
        return itr != _mwEnumIdentities.end() ? &itr->second : nullptr;
    }
    // MW-DEV 18.19a (Handlers\MWLoginIdentity.cpp, PLAN Rev 1 S14): the accepted request is dropped by a new list, a delete, a login of
    // another character, the reconnect path and expiry (10 s, review S2); a login of its character moves it into the login's own state
    // (_mwLoginIdentityLogin), which the delayed path keeps and QueryPlayerLogin hands to the LoginQueryHolder, so no later request touches it
    void DropMWLoginIdentity(char const* why);
    void TakeMWLoginIdentityForLogin(ObjectGuid playerGuid);
    void DropMWLoginIdentityLogin(char const* why);
    // The world the login of playerGuid enters by identity, taken out of the login's state (MW_LOGIN_IDENTITY_NO_WORLD: a plain login)
    uint8 TakeMWLoginWorld(ObjectGuid playerGuid);
    void HandlePlayerLoginFromDB(LoginQueryHolder const& holder);
    // MergedWorlds account bank: a login waits while another character of the account is still in the world or being saved
    void QueryPlayerLogin(ObjectGuid playerGuid);
    bool IsAccountBankLoginBlocked() const;
    void ProcessDelayedPlayerLogin();
    void HandlePlayerLoginToCharInWorld(Player* pCurrChar);
    void HandlePlayerLoginToCharOutOfWorld(Player* pCurrChar);
    void HandleCharFactionOrRaceChange(WorldPacket& recvData);
    void HandleCharFactionOrRaceChangeCallback(std::shared_ptr<CharacterFactionChangeInfo> factionChangeInfo, PreparedQueryResult result);
    // MW-DEV 18.27 1B: the stock conversion's writes, shared by the stock callback and the character service (CharacterHandler.cpp)
    void _AppendRaceFactionChange(CharacterFactionChangeInfo const& info, CharacterCacheEntry const& playerData, uint8 oldRace, uint8 playerClass, uint8 level,
        std::string const& knownTitlesStr, CharacterDatabaseTransaction trans, MWRaceChangeOptions const& mw = {});

    void SendCharCreate(ResponseCodes result);
    // MW-DEV T1316: SMSG_MW_CREATE_NOTICE (0x574; the wire is at the definition, CharacterHandler.cpp), at the character list only.  SendMWClosedClasses:
    // the classes of one world this account may not take yet, each with a player's reason (an empty list says none; each message replaces the world's
    // last).  SetMWCreateRefusalText: from CanCreateCharacterWithSections, a text for the player that goes out just before the refusal's SMSG_CHAR_CREATE
    void SendMWClosedClasses(uint8 world, std::vector<std::pair<uint16, std::string>> const& closedClasses);
    void SetMWCreateRefusalText(std::string text) { _mwCreateRefusalText = std::move(text); }
    void SendCharDelete(ResponseCodes result);
    void SendCharLoginFailed(LoginFailureReason reason);
    void SendCharRename(ResponseCodes result, CharacterRenameInfo const* renameInfo);
    void SendCharCustomize(ResponseCodes result, CharacterCustomizeInfo const* customizeInfo);
    void SendCharFactionChange(ResponseCodes result, CharacterFactionChangeInfo const* factionChangeInfo);
    void SendSetPlayerDeclinedNamesResult(DeclinedNameResult result, ObjectGuid guid);

    void HandleTC9PrepareForRedirect(WorldPacket& recvData);

    // played time
    void HandlePlayedTime(WorldPackets::Character::PlayedTimeClient& packet);

    // new
    void HandleMoveRootAck(WorldPacket& recvPacket);

    // new inspect
    void HandleInspectOpcode(WorldPacket& recvPacket);

    // new party stats
    void HandleInspectHonorStatsOpcode(WorldPacket& recvPacket);

    void HandleMountSpecialAnimOpcode(WorldPacket& recvdata);

    // character view
    void HandleShowingHelmOpcode(WorldPackets::Character::ShowingHelm& packet);
    void HandleShowingCloakOpcode(WorldPackets::Character::ShowingCloak& packet);

    // repair
    void HandleRepairItemOpcode(WorldPacket& recvPacket);

    // Knockback
    void HandleMoveKnockBackAck(WorldPacket& recvPacket);

    void HandleMoveTeleportAck(WorldPacket& recvPacket);
    void HandleForceSpeedChangeAck(WorldPacket& recvData);

    void HandleRepopRequestOpcode(WorldPacket& recvPacket);
    void HandleAutostoreLootItemOpcode(WorldPacket& recvPacket);
    void HandleLootMoneyOpcode(WorldPacket& recvPacket);
    void HandleLootOpcode(WorldPacket& recvPacket);
    void HandleLootReleaseOpcode(WorldPacket& recvPacket);
    void HandleLootMasterGiveOpcode(WorldPacket& recvPacket);
    void HandleWhoOpcode(WorldPacket& recvPacket);
    void HandleLogoutRequestOpcode(WorldPackets::Character::LogoutRequest& logoutRequest);
    void HandlePlayerLogoutOpcode(WorldPackets::Character::PlayerLogout& playerLogout);
    void HandleLogoutCancelOpcode(WorldPackets::Character::LogoutCancel& logoutCancel);

    // GM Ticket opcodes
    void HandleGMTicketCreateOpcode(WorldPacket& recvPacket);
    void HandleGMTicketUpdateOpcode(WorldPacket& recvPacket);
    void HandleGMTicketDeleteOpcode(WorldPacket& recvPacket);
    void HandleGMTicketGetTicketOpcode(WorldPacket& recvPacket);
    void HandleGMTicketSystemStatusOpcode(WorldPacket& recvPacket);
    void HandleGMSurveySubmit(WorldPacket& recvPacket);
    void HandleReportLag(WorldPacket& recvPacket);
    void HandleGMResponseResolve(WorldPacket& recvPacket);

    void HandleTogglePvP(WorldPacket& recvPacket);

    void HandleZoneUpdateOpcode(WorldPacket& recvPacket);
    void HandleSetSelectionOpcode(WorldPacket& recvPacket);
    void HandleStandStateChangeOpcode(WorldPacket& recvPacket);
    void HandleEmoteOpcode(WorldPackets::Chat::EmoteClient& packet);
    void HandleContactListOpcode(WorldPacket& recvPacket);
    void HandleAddFriendOpcode(WorldPacket& recvPacket);
    void HandleDelFriendOpcode(WorldPacket& recvPacket);
    void HandleAddIgnoreOpcode(WorldPacket& recvPacket);
    void HandleDelIgnoreOpcode(WorldPacket& recvPacket);
    void HandleSetContactNotesOpcode(WorldPacket& recvPacket);
    void HandleBugOpcode(WorldPacket& recvPacket);
    void HandleSetAmmoOpcode(WorldPacket& recvPacket);
    void HandleItemNameQueryOpcode(WorldPacket& recvPacket);

    void HandleAreaTriggerOpcode(WorldPacket& recvPacket);

    void HandleSetFactionAtWar(WorldPacket& recvData);
    void HandleSetFactionCheat(WorldPacket& recvData);
    void HandleSetWatchedFactionOpcode(WorldPacket& recvData);
    void HandleSetFactionInactiveOpcode(WorldPacket& recvData);

    void HandleUpdateAccountData(WorldPacket& recvPacket);
    void HandleRequestAccountData(WorldPacket& recvPacket);
    void HandleSetActionButtonOpcode(WorldPacket& recvPacket);

    void HandleGameObjectUseOpcode(WorldPacket& recPacket);
    void HandleGameobjectReportUse(WorldPacket& recvPacket);

    void HandleNameQueryOpcode(WorldPackets::Query::NameQuery& packet);

    void HandleTimeQueryOpcode(WorldPackets::Query::TimeQuery& packet);

    void HandleCreatureQueryOpcode(WorldPacket& recvPacket);

    void HandleGameObjectQueryOpcode(WorldPacket& recvPacket);

    void HandleMoveWorldportAckOpcode(WorldPacket& recvPacket);
    void HandleMoveWorldportAck(); // for server-side calls

    void HandleMovementOpcodes(WorldPacket& recvPacket);
    void HandleSetActiveMoverOpcode(WorldPacket& recvData);
    void HandleMoveNotActiveMover(WorldPacket& recvData);
    void HandleDismissControlledVehicle(WorldPacket& recvData);
    void HandleRequestVehicleExit(WorldPacket& recvData);
    void HandleChangeSeatsOnControlledVehicle(WorldPacket& recvData);
    void HandleMoveTimeSkippedOpcode(WorldPacket& recvData);

    void HandleRequestRaidInfoOpcode(WorldPacket& recvData);

    void HandleBattlefieldStatusOpcode(WorldPacket& recvData);

    void HandleGroupInviteOpcode(WorldPacket& recvPacket);
    void HandleGroupAcceptOpcode(WorldPacket& recvPacket);
    void HandleGroupDeclineOpcode(WorldPacket& recvPacket);
    void HandleGroupUninviteOpcode(WorldPacket& recvPacket);
    void HandleGroupUninviteGuidOpcode(WorldPacket& recvPacket);
    void HandleGroupSetLeaderOpcode(WorldPacket& recvPacket);
    void HandleGroupDisbandOpcode(WorldPacket& recvPacket);
    void HandleOptOutOfLootOpcode(WorldPacket& recvData);
    void HandleLootMethodOpcode(WorldPacket& recvPacket);
    void HandleLootRoll(WorldPacket& recvData);
    void HandleRequestPartyMemberStatsOpcode(WorldPacket& recvData);
    void HandleGroupSwapSubGroupOpcode(WorldPacket& recvData);
    void HandleRaidTargetUpdateOpcode(WorldPacket& recvData);
    void HandleRaidReadyCheckOpcode(WorldPacket& recvData);
    void HandleRaidReadyCheckFinishedOpcode(WorldPacket& recvData);
    void HandleGroupRaidConvertOpcode(WorldPacket& recvData);
    void HandleGroupChangeSubGroupOpcode(WorldPacket& recvData);
    void HandleGroupAssistantLeaderOpcode(WorldPacket& recvData);
    void HandlePartyAssignmentOpcode(WorldPacket& recvData);

    void HandlePetitionBuyOpcode(WorldPacket& recvData);
    void HandlePetitionShowSignOpcode(WorldPacket& recvData);
    void HandlePetitionQueryOpcode(WorldPacket& recvData);
    void HandlePetitionRenameOpcode(WorldPacket& recvData);
    void HandlePetitionSignOpcode(WorldPacket& recvData);
    void HandlePetitionDeclineOpcode(WorldPacket& recvData);
    void HandleOfferPetitionOpcode(WorldPacket& recvData);
    void HandleTurnInPetitionOpcode(WorldPacket& recvData);

    void HandleGuildQueryOpcode(WorldPackets::Guild::QueryGuildInfo& query);
    void HandleGuildCreateOpcode(WorldPackets::Guild::GuildCreate& packet);
    void HandleGuildInviteOpcode(WorldPackets::Guild::GuildInviteByName& packet);
    void HandleGuildRemoveOpcode(WorldPackets::Guild::GuildOfficerRemoveMember& packet);
    void HandleGuildAcceptOpcode(WorldPackets::Guild::AcceptGuildInvite& invite);
    void HandleGuildDeclineOpcode(WorldPackets::Guild::GuildDeclineInvitation& decline);
    void HandleGuildInfoOpcode(WorldPackets::Guild::GuildGetInfo& packet);
    void HandleGuildEventLogQueryOpcode(WorldPackets::Guild::GuildEventLogQuery& packet);
    void HandleGuildRosterOpcode(WorldPackets::Guild::GuildGetRoster& packet);
    void HandleGuildPromoteOpcode(WorldPackets::Guild::GuildPromoteMember& promote);
    void HandleGuildDemoteOpcode(WorldPackets::Guild::GuildDemoteMember& demote);
    void HandleGuildLeaveOpcode(WorldPackets::Guild::GuildLeave& leave);
    void HandleGuildDisbandOpcode(WorldPackets::Guild::GuildDelete& packet);
    void HandleGuildLeaderOpcode(WorldPackets::Guild::GuildSetGuildMaster& packet);
    void HandleGuildMOTDOpcode(WorldPackets::Guild::GuildUpdateMotdText& packet);
    void HandleGuildSetPublicNoteOpcode(WorldPackets::Guild::GuildSetMemberNote& packet);
    void HandleGuildSetOfficerNoteOpcode(WorldPackets::Guild::GuildSetMemberNote& packet);
    void HandleGuildRankOpcode(WorldPackets::Guild::GuildSetRankPermissions& packet);
    void HandleGuildAddRankOpcode(WorldPackets::Guild::GuildAddRank& packet);
    void HandleGuildDelRankOpcode(WorldPackets::Guild::GuildDeleteRank& packet);
    void HandleGuildChangeInfoTextOpcode(WorldPackets::Guild::GuildUpdateInfoText& packet);
    void HandleSaveGuildEmblemOpcode(WorldPackets::Guild::SaveGuildEmblem& packet);

    void HandleTaxiNodeStatusQueryOpcode(WorldPacket& recvPacket);
    void HandleTaxiQueryAvailableNodes(WorldPacket& recvPacket);
    void HandleActivateTaxiOpcode(WorldPacket& recvPacket);
    void HandleActivateTaxiExpressOpcode(WorldPacket& recvPacket);
    void HandleMoveSplineDoneOpcode(WorldPacket& recvPacket);
    void SendActivateTaxiReply(ActivateTaxiReply reply);

    void HandleTabardVendorActivateOpcode(WorldPacket& recvPacket);
    void HandleTrainerListOpcode(WorldPackets::NPC::Hello& packet);
    void HandleTrainerBuySpellOpcode(WorldPackets::NPC::TrainerBuySpell& packet);
    void HandlePetitionShowListOpcode(WorldPacket& recvPacket);
    void HandleGossipHelloOpcode(WorldPacket& recvPacket);
    void HandleGossipSelectOptionOpcode(WorldPacket& recvPacket);
    void HandleSpiritHealerActivateOpcode(WorldPacket& recvPacket);
    void HandleNpcTextQueryOpcode(WorldPacket& recvPacket);
    void HandleBinderActivateOpcode(WorldPacket& recvPacket);
    void HandleListStabledPetsOpcode(WorldPacket& recvPacket);
    void HandleStablePet(WorldPacket& recvPacket);
    void HandleUnstablePet(WorldPacket& recvPacket);
    void HandleBuyStableSlot(WorldPacket& recvPacket);
    void HandleStableRevivePet(WorldPacket& recvPacket);
    void HandleStableSwapPet(WorldPacket& recvPacket);
    void HandleOpenWrappedItemCallback(uint8 bagIndex, uint8 slot, ObjectGuid::LowType itemLowGUID, PreparedQueryResult result);
    void HandleLoadActionsSwitchSpec(PreparedQueryResult result);
    void HandleCharacterAuraFrozen(PreparedQueryResult result);

    void HandleDuelAcceptedOpcode(WorldPacket& recvPacket);
    void HandleDuelCancelledOpcode(WorldPacket& recvPacket);

    void HandleAcceptTradeOpcode(WorldPacket& recvPacket);
    void HandleBeginTradeOpcode(WorldPacket& recvPacket);
    void HandleBusyTradeOpcode(WorldPacket& recvPacket);
    void HandleCancelTradeOpcode(WorldPacket& recvPacket);
    void HandleClearTradeItemOpcode(WorldPacket& recvPacket);
    void HandleIgnoreTradeOpcode(WorldPacket& recvPacket);
    void HandleInitiateTradeOpcode(WorldPacket& recvPacket);
    void HandleSetTradeGoldOpcode(WorldPacket& recvPacket);
    void HandleSetTradeItemOpcode(WorldPacket& recvPacket);
    void HandleUnacceptTradeOpcode(WorldPacket& recvPacket);

    void HandleAuctionHelloOpcode(WorldPacket& recvPacket);
    void HandleAuctionListItems(WorldPacket& recvData);
    void HandleAuctionListBidderItems(WorldPacket& recvData);
    void HandleAuctionSellItem(WorldPacket& recvData);
    void HandleAuctionRemoveItem(WorldPacket& recvData);
    void HandleAuctionListOwnerItems(WorldPacket& recvData);
    void HandleAuctionPlaceBid(WorldPacket& recvData);
    void HandleAuctionListPendingSales(WorldPacket& recvData);

    // Bank
    void HandleBankerActivateOpcode(WorldPacket& recvData);
    void HandleAutoBankItemOpcode(WorldPackets::Bank::AutoBankItem& packet);
    void HandleAutoStoreBankItemOpcode(WorldPackets::Bank::AutoStoreBankItem& packet);
    void HandleBuyBankSlotOpcode(WorldPackets::Bank::BuyBankSlot& buyBankSlot);
    void HandleBankShowTabOpcode(WorldPackets::Bank::BankShowTab& packet); // MergedWorlds world bank

    void HandleGetMailList(WorldPacket& recvData);
    void HandleSendMail(WorldPacket& recvData);
    void HandleMailTakeMoney(WorldPacket& recvData);
    void HandleMailTakeItem(WorldPacket& recvData);
    void HandleMailMarkAsRead(WorldPacket& recvData);
    void HandleMailReturnToSender(WorldPacket& recvData);
    void HandleMailDelete(WorldPacket& recvData);
    void HandleItemTextQuery(WorldPacket& recvData);
    void HandleMailCreateTextItem(WorldPacket& recvData);
    void HandleQueryNextMailTime(WorldPacket& recvData);
    void HandleCancelChanneling(WorldPacket& recvData);

    void HandleSplitItemOpcode(WorldPackets::Item::SplitItem& packet);
    void HandleSwapInvItemOpcode(WorldPackets::Item::SwapInventoryItem& packet);
    void HandleDestroyItemOpcode(WorldPackets::Item::DestroyItem& packet);
    void HandleAutoEquipItemOpcode(WorldPackets::Item::AutoEquipItem& packet);
    void HandleItemQuerySingleOpcode(WorldPacket& recvPacket);
    void HandleSellItemOpcode(WorldPackets::Item::SellItem& packet);
    void HandleBuyItemInSlotOpcode(WorldPackets::Item::BuyItemInSlot& packet);
    void HandleBuyItemOpcode(WorldPackets::Item::BuyItem& packet);
    void HandleListInventoryOpcode(WorldPackets::Item::ListInventory& packet);
    void HandleAutoStoreBagItemOpcode(WorldPackets::Item::AutoStoreBagItem& packet);
    void HandleReadItem(WorldPackets::Item::ReadItem& packet);
    void HandleAutoEquipItemSlotOpcode(WorldPackets::Item::AutoEquipItemSlot& packet);
    void HandleSwapItem(WorldPackets::Item::SwapItem& packet);
    void HandleBuybackItem(WorldPackets::Item::BuybackItem& packet);
    void HandleWrapItemOpcode(WorldPackets::Item::WrapItem& packet);

    void HandleAttackSwingOpcode(WorldPacket& recvPacket);
    void HandleAttackStopOpcode(WorldPacket& recvPacket);
    void HandleSetSheathedOpcode(WorldPackets::Combat::SetSheathed& packet);

    void HandleUseItemOpcode(WorldPacket& recvPacket);
    void HandleOpenItemOpcode(WorldPacket& recvPacket);
    void HandleCastSpellOpcode(WorldPacket& recvPacket);
    void HandleCancelCastOpcode(WorldPacket& recvPacket);
    void HandleCancelAuraOpcode(WorldPacket& recvPacket);
    void HandleCancelGrowthAuraOpcode(WorldPacket& recvPacket);
    void HandleCancelAutoRepeatSpellOpcode(WorldPacket& recvPacket);

    void HandleLearnTalentOpcode(WorldPacket& recvPacket);
    void HandleLearnPreviewTalents(WorldPacket& recvPacket);
    void HandleTalentWipeConfirmOpcode(WorldPacket& recvPacket);
    void HandleMWClassBuildSetOpcode(WorldPacket& recvPacket);    // MergedWorlds class system (stage 6 chunk 6.4a): CMSG_MW_CLASS_BUILD_SET
    void HandleMWEquipSetOpcode(WorldPacket& recvPacket);         // MW-DEV 67a: CMSG_MW_EQUIP_SET (Handlers\ItemHandler.cpp)
    void HandleMWClassPairOpcode(WorldPacket& recvPacket);        // MW-DEV 68a: CMSG_MW_CLASS_PAIR (Handlers\SkillHandler.cpp)
    void HandleMWEquipmentChoiceOpcode(WorldPacket& recvPacket);  // MergedWorlds class system (stage 8 chunk 8.3): CMSG_MW_EQUIPMENT_CHOICE
    void HandleMWInventorySelectOpcode(WorldPacket& recvPacket);  // MergedWorlds class system (stage 9 chunk 9.3): CMSG_MW_INVENTORY_SELECT
    void HandleMWInventoryMoveOpcode(WorldPacket& recvPacket);    // MergedWorlds class system (stage 9 chunk 9.3): CMSG_MW_INVENTORY_MOVE
    void HandleMWInventoryMoveAllOpcode(WorldPacket& recvPacket); // MergedWorlds class system (T172): CMSG_MW_INVENTORY_MOVE_ALL
    void HandleMWClassSwitchOpcode(WorldPacket& recvPacket);      // MergedWorlds class system (stage 10 chunk 10.7): CMSG_MW_CLASS_SWITCH
    // Lane Core classset31 step D: the request's whole handling after the opcode's cooldown (HandleMWClassSwitchOpcode); also GM .mwclass request's
    // (a test tool: the very same checks and the same MWClassSwitchRequest, inPlace included, with no cooldown).  The world thread, no map updating
    void HandleMWClassSwitchRequest(uint8 primaryWorld, uint16 primaryClassId, uint8 secondaryWorld, uint16 secondaryClassId, uint8 placeWorld, uint8 placePlane);
    void HandleMWProgressionPacketOpcode(WorldPacket& recvPacket); // MergedWorlds (research 34 D1640, 34-A1; research 35 D1822, 8c): CMSG_MW_EQ_AA_REQUEST, CMSG_MW_EQ_AA_APPLY, CMSG_MW_PROGRESSION_REQUEST
    void HandleMWLinkCastIntentOpcode(WorldPacket& recvPacket);   // MergedWorlds Ability Link (research 29, 29-E1): CMSG_MW_LINK_CAST_INTENT
    void HandleMWActionLinkSetOpcode(WorldPacket& recvPacket);    // MergedWorlds Ability Link (research 29, 29-E1): CMSG_MW_ACTION_LINK_SET
    void HandleMWApparitionSettingsOpcode(WorldPacket& recvPacket); // MergedWorlds 29-L T2: CMSG_MW_APPARITION_SETTINGS (Handlers\AbilityLinkHandler.cpp)
    void HandleMWPetFocusOpcode(WorldPacket& recvPacket);         // MergedWorlds 24-P3c: CMSG_MW_PET_FOCUS (Handlers\PetHandler.cpp)
    void HandleMWPetOrderOpcode(WorldPacket& recvPacket);         // MergedWorlds T1631: CMSG_MW_PET_ORDER (Handlers\PetHandler.cpp)
    void HandleMWAllPetsOrder(uint32 action, ObjectGuid target);  // T1631: its op 2
    // MergedWorlds T1631: true while an order of 0x56F for one pet runs and unit is one of the player's class pets: the stock pet handlers take a held
    // one too then, and carry the order out on that pet only.  Never true for a stock pet message
    [[nodiscard]] bool IsMWPetOrderTarget(Unit const* unit) const;
    void HandleMWTransmogConsumeOpcode(WorldPacket& recvPacket);  // MW-DEV 66d transmog (research 20 T.4): CMSG_MW_TRANSMOG_CONSUME (Handlers\MWTransmogHandler.cpp)
    void HandleMWTransmogApplyOpcode(WorldPacket& recvPacket);    // MW-DEV 66e-1 transmog (66e design 7.2, E18): CMSG_MW_TRANSMOG_APPLY (Handlers\MWTransmogHandler.cpp)
    void HandleMWTransmogListOpcode(WorldPacket& recvPacket);     // MW-DEV 66e-2 transmog (66e design 7.2, E7, E20): CMSG_MW_TRANSMOG_LIST (Handlers\MWTransmogHandler.cpp)
    void HandleMWTransmogOutfitSaveOpcode(WorldPacket& recvPacket); // MW-DEV 66e-2 transmog (66e design 7.2, E21): CMSG_MW_TRANSMOG_OUTFIT_SAVE
    void HandleMWTransmogOutfitUseOpcode(WorldPacket& recvPacket);  // MW-DEV 66e-2 transmog (66e design 7.2, E21): CMSG_MW_TRANSMOG_OUTFIT_USE
    void HandleMWLoginIdentityOpcode(WorldPacket& recvPacket);    // MW-DEV 18.19a (Handlers\MWLoginIdentity.cpp): MSG_MW_LOGIN_IDENTITY
    void HandleMWCharacterServiceOpcode(WorldPacket& recvPacket); // MW-DEV 18.27 1A (Handlers\MWCharacterService.cpp): MSG_MW_CHARACTER_SERVICE
    // 18.27 1A: the read's callback (the checks, then the one transaction), the answer, and the refusal (one INFO line, the answer)
    void HandleMWCharacterServiceRead(std::shared_ptr<MWCharacterServiceRequest> request, MWCharacterServiceQueryHolder const& holder);
    void ReadMWCharacterServiceState(std::shared_ptr<MWCharacterServiceRequest> request); // T1362: op 1's state read, then HandleMWCharacterServiceApply
    void HandleMWCharacterServiceApply(std::shared_ptr<MWCharacterServiceRequest> request, MWCharacterServiceStateHolder const& stateHolder); // MW-DEV 18.27b: after op 1's state read
    void HandleMWCharacterServiceState(ObjectGuid guid, MWCharacterServiceStateHolder const& holder); // MW-DEV 18.27 1D: op 0's answer
    void SendMWCharacterServiceAnswer(uint8 op, ObjectGuid guid, uint8 result, uint8 mwReason);
    void RefuseMWCharacterService(uint8 op, ObjectGuid guid, uint8 mwReason, std::string const& why);
    void RefuseMWCharacterServiceStock(uint8 op, ObjectGuid guid, ResponseCodes code, std::string const& why);
    void HandleMWMetaRequestOpcode(WorldPacket& recvPacket);      // MergedWorlds Meta Progression (research 30 section 8.3, 30-M4; Handlers\MetaHandler.cpp): CMSG_MW_META_REQUEST
    void HandleMWMetaApplyOpcode(WorldPacket& recvPacket);        // MergedWorlds Meta Progression (research 30 section 8.4, 30-M4): CMSG_MW_META_APPLY
    // 30-M4: the session's Meta request and apply windows (Handlers\MetaHandler.cpp; the world thread only, both handlers are PROCESS_THREADUNSAFE)
    struct MWMetaSessionThrottle
    {
        bool requestSeen[3] = { false, false, false };  // 0x56C what 0 state, 3 view, 4 pins: each its own window of MW_META_REQUEST_SPACING_MS (review
        uint32 lastRequestMs[3] = { 0, 0, 0 };          // S4); a view or pins request inside it is dropped, a state request answered by the next push
        bool gridSeen = false;          // 0x56C what 1, 2: one grid stream per MW_META_GRID_STREAM_SPACING_MS (the first at once)
        uint32 lastGridMs = 0;
        uint32 applyWindowMs = 0;       // 0x56D (review S7): at most MW_META_APPLY_FLOOD_MAX per MW_META_APPLY_FLOOD_WINDOW_MS, counted before any read
        uint32 applyCount = 0;
        bool floodOwed = false;         // review M1: the window's one coalesced busy state is already marked
        bool floodLogged = false;       // one INFO line a session for each kind of drop
        bool malformedLogged = false;
        bool requestVersionLogged = false;  // 30-M4b: a 0x56C with another version than 3 (ignored), logged at DEBUG once a session
    };
    MWMetaSessionThrottle& GetMWMetaThrottle() { return _mwMetaThrottle; }
    // MergedWorlds class system (stage 10 chunk 10.7): SMSG_MW_CLASS_LIST to this session, with the place given (MW_CLASS_LIST_PLACE_NONE at the
    // character list).  After every SMSG_CHAR_ENUM (its own message, never appended to the list) and by Player::SendClassList in the world
    void SendClassList(uint8 placeWorld, uint8 placePlane);
    void HandleUnlearnSkillOpcode(WorldPacket& recvPacket);

    void HandleQuestgiverStatusQueryOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverStatusMultipleQuery(WorldPacket& recvPacket);
    void HandleQuestgiverHelloOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverAcceptQuestOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverQueryQuestOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverChooseRewardOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverRequestRewardOpcode(WorldPacket& recvPacket);
    void HandleQuestQueryOpcode(WorldPacket& recvPacket);
    void HandleQuestgiverCancel(WorldPacket& recvData);
    void HandleQuestLogSwapQuest(WorldPackets::Quest::QuestLogSwapQuest& packet);
    void HandleQuestLogRemoveQuest(WorldPackets::Quest::QuestLogRemoveQuest& packet);
    void HandleQuestConfirmAccept(WorldPackets::Quest::QuestConfirmAcceptClient& packet);
    void HandleQuestgiverCompleteQuest(WorldPacket& recvData);
    void HandleQuestgiverQuestAutoLaunch(WorldPackets::Quest::QuestGiverQuestAutoLaunch& packet);
    void HandlePushQuestToParty(WorldPackets::Quest::PushQuestToParty& packet);
    void HandleQuestPushResult(WorldPackets::Quest::QuestPushResultClient& packet);

    void HandleMessagechatOpcode(WorldPacket& recvPacket);
    void SendPlayerNotFoundNotice(std::string const& name);
    void SendPlayerAmbiguousNotice(std::string const& name);
    void SendWrongFactionNotice();
    void SendChatRestrictedNotice(ChatRestrictionType restriction);
    void HandleTextEmoteOpcode(WorldPacket& recvPacket);
    void HandleChatIgnoredOpcode(WorldPacket& recvPacket);

    void HandleReclaimCorpseOpcode(WorldPacket& recvPacket);
    void HandleCorpseQueryOpcode(WorldPacket& recvPacket);
    void HandleCorpseMapPositionQuery(WorldPackets::Query::CorpseMapPositionQuery& packet);
    void HandleResurrectResponseOpcode(WorldPacket& recvPacket);
    void HandleSummonResponseOpcode(WorldPacket& recvData);

    void HandleJoinChannel(WorldPacket& recvPacket);
    void HandleLeaveChannel(WorldPacket& recvPacket);
    void HandleChannelList(WorldPacket& recvPacket);
    void HandleChannelPassword(WorldPacket& recvPacket);
    void HandleChannelSetOwner(WorldPacket& recvPacket);
    void HandleChannelOwner(WorldPacket& recvPacket);
    void HandleChannelModerator(WorldPacket& recvPacket);
    void HandleChannelUnmoderator(WorldPacket& recvPacket);
    void HandleChannelMute(WorldPacket& recvPacket);
    void HandleChannelUnmute(WorldPacket& recvPacket);
    void HandleChannelInvite(WorldPacket& recvPacket);
    void HandleChannelKick(WorldPacket& recvPacket);
    void HandleChannelBan(WorldPacket& recvPacket);
    void HandleChannelUnban(WorldPacket& recvPacket);
    void HandleChannelAnnouncements(WorldPacket& recvPacket);
    void HandleChannelModerateOpcode(WorldPacket& recvPacket);
    void HandleChannelDeclineInvite(WorldPacket& recvPacket);
    void HandleChannelDisplayListQuery(WorldPacket& recvPacket);
    void HandleGetChannelMemberCount(WorldPacket& recvPacket);
    void HandleSetChannelWatch(WorldPacket& recvPacket);
    void HandleClearChannelWatch(WorldPacket& recvPacket);

    void HandleCompleteCinematic(WorldPacket& recvPacket);
    void HandleNextCinematicCamera(WorldPacket& recvPacket);

    void HandlePageTextQueryOpcode(WorldPacket& recvPacket);

    void HandleTutorialFlag (WorldPacket& recvData);
    void HandleTutorialClear(WorldPacket& recvData);
    void HandleTutorialReset(WorldPacket& recvData);

    //Pet
    void HandlePetAction(WorldPacket& recvData);
    void HandlePetStopAttack(WorldPackets::Pet::PetStopAttack& packet);
    void HandlePetActionHelper(Unit* pet, ObjectGuid guid1, uint32 spellid, uint16 flag, ObjectGuid guid2);
    void HandlePetNameQuery(WorldPacket& recvData);
    void HandlePetSetAction(WorldPacket& recvData);
    void HandlePetAbandon(WorldPackets::Pet::PetAbandon& packet);
    void HandlePetRename(WorldPacket& recvData);
    void HandlePetCancelAuraOpcode(WorldPacket& recvPacket);
    void HandlePetSpellAutocastOpcode(WorldPackets::Pet::PetSpellAutocast& packet);
    void HandlePetCastSpellOpcode(WorldPacket& recvPacket);
    void HandlePetLearnTalent(WorldPacket& recvPacket);
    void HandleLearnPreviewTalentsPet(WorldPacket& recvPacket);

    void HandleSetActionBarToggles(WorldPacket& recvData);

    void HandleCharRenameOpcode(WorldPacket& recvData);
    void HandleCharRenameCallBack(std::shared_ptr<CharacterRenameInfo> renameInfo, PreparedQueryResult result);
    void HandleSetPlayerDeclinedNames(WorldPacket& recvData);

    void HandleTotemDestroyed(WorldPackets::Totem::TotemDestroyed& totemDestroyed);
    void HandleDismissCritter(WorldPackets::Pet::DismissCritter& dismissCritter);

    //Battleground
    void HandleBattlemasterHelloOpcode(WorldPacket& recvData);
    void HandleBattlemasterJoinOpcode(WorldPacket& recvData);
    void HandleBattlegroundPlayerPositionsOpcode(WorldPacket& recvData);
    void HandlePVPLogDataOpcode(WorldPacket& recvData);
    void HandleBattleFieldPortOpcode(WorldPacket& recvData);
    void HandleBattlefieldListOpcode(WorldPacket& recvData);
    void HandleBattlefieldLeaveOpcode(WorldPacket& recvData);
    void HandleBattlemasterJoinArena(WorldPacket& recvData);
    void HandleReportPvPAFK(WorldPacket& recvData);

    void HandleWardenDataOpcode(WorldPacket& recvData);
    void HandleWorldTeleportOpcode(WorldPacket& recvData);
    void HandleMinimapPingOpcode(WorldPackets::Misc::MinimapPingClient& packet);
    void HandleRandomRollOpcode(WorldPackets::Misc::RandomRollClient& packet);
    void HandleFarSightOpcode(WorldPacket& recvData);
    void HandleSetDungeonDifficultyOpcode(WorldPackets::Instance::SetDungeonDifficultyClient& packet);
    void HandleSetRaidDifficultyOpcode(WorldPackets::Instance::SetRaidDifficultyClient& packet);
    void HandleMoveFlagChangeOpcode(WorldPacket& recvData);
    void HandleSetTitleOpcode(WorldPacket& recvData);
    void HandleRealmSplitOpcode(WorldPacket& recvData);
    void HandleTimeSyncResp(WorldPacket& recvData);
    void HandleWhoisOpcode(WorldPacket& recvData);
    void HandleResetInstancesOpcode(WorldPackets::Instance::ResetInstances& packet);
    void HandleHearthAndResurrect(WorldPacket& recvData);
    void HandleInstanceLockResponse(WorldPackets::Instance::InstanceLockResponse& packet);
    void HandleUpdateMissileTrajectory(WorldPacket& recvPacket);

    // Battlefield
    void SendBfInvitePlayerToWar(uint32 battleId, uint32 zoneId, uint32 time);
    void SendBfInvitePlayerToQueue(uint32 battleId);
    void SendBfQueueInviteResponse(uint32 battleId, uint32 zoneId, bool canQueue = true, bool full = false);
    void SendBfEntered(uint32 battleId);
    void SendBfLeaveMessage(uint32 battleId, BFLeaveReason reason = BF_LEAVE_REASON_EXITED);
    void HandleBfQueueInviteResponse(WorldPacket& recvData);
    void HandleBfEntryInviteResponse(WorldPacket& recvData);
    void HandleBfExitRequest(WorldPacket& recvData);

    // Looking for Dungeon/Raid
    void HandleLfgSetCommentOpcode(WorldPacket& recvData);
    void HandleLfgPlayerLockInfoRequestOpcode(WorldPacket& recvData);
    void HandleLfgPartyLockInfoRequestOpcode(WorldPacket& recvData);
    void HandleLfgJoinOpcode(WorldPackets::LFG::LFGJoin& lfgJoin);
    void HandleLfgLeaveOpcode(WorldPackets::LFG::LFGLeave& lfgleave);
    void HandleLfgSetRolesOpcode(WorldPacket& recvData);
    void HandleLfgProposalResultOpcode(WorldPacket& recvData);
    void HandleLfgSetBootVoteOpcode(WorldPacket& recvData);
    void HandleLfgTeleportOpcode(WorldPacket& recvData);
    void HandleLfrSearchJoinOpcode(WorldPacket& recvData);
    void HandleLfrSearchLeaveOpcode(WorldPacket& recvData);
    void HandleLfgGetStatus(WorldPacket& recvData);

    void SendLfgUpdatePlayer(lfg::LfgUpdateData const& updateData);
    void SendLfgUpdateParty(lfg::LfgUpdateData const& updateData);
    void SendLfgRoleChosen(ObjectGuid guid, uint8 roles);
    void SendLfgRoleCheckUpdate(lfg::LfgRoleCheck const& pRoleCheck);
    void SendLfgLfrList(bool update);
    void SendLfgJoinResult(lfg::LfgJoinResultData const& joinData);
    void SendLfgQueueStatus(lfg::LfgQueueStatusData const& queueData);
    void SendLfgPlayerReward(lfg::LfgPlayerRewardData const& lfgPlayerRewardData);
    void SendLfgBootProposalUpdate(lfg::LfgPlayerBoot const& boot);
    void SendLfgUpdateProposal(lfg::LfgProposal const& proposal);
    void SendLfgDisabled();
    void SendLfgOfferContinue(uint32 dungeonEntry);
    void SendLfgTeleportError(uint8 err);

    // Arena Team
    void HandleInspectArenaTeamsOpcode(WorldPacket& recvData);
    void HandleArenaTeamQueryOpcode(WorldPacket& recvData);
    void HandleArenaTeamRosterOpcode(WorldPacket& recvData);
    void HandleArenaTeamInviteOpcode(WorldPacket& recvData);
    void HandleArenaTeamAcceptOpcode(WorldPacket& recvData);
    void HandleArenaTeamDeclineOpcode(WorldPacket& recvData);
    void HandleArenaTeamLeaveOpcode(WorldPacket& recvData);
    void HandleArenaTeamRemoveOpcode(WorldPacket& recvData);
    void HandleArenaTeamDisbandOpcode(WorldPacket& recvData);
    void HandleArenaTeamLeaderOpcode(WorldPacket& recvData);

    void HandleAreaSpiritHealerQueryOpcode(WorldPacket& recvData);
    void HandleAreaSpiritHealerQueueOpcode(WorldPacket& recvData);
    void HandleCancelMountAuraOpcode(WorldPacket& recvData);
    void HandleSelfResOpcode(WorldPacket& recvData);
    void HandleComplainOpcode(WorldPackets::Misc::Complain& packet);
    void HandleRequestPetInfo(WorldPackets::Pet::RequestPetInfo& packet);

    // Socket gem
    void HandleSocketOpcode(WorldPackets::Item::SocketGems& packet);

    void HandleCancelTempEnchantmentOpcode(WorldPackets::Item::CancelTempEnchantment& packet);

    void HandleItemRefundInfoRequest(WorldPackets::Item::ItemRefundInfo& packet);
    void HandleItemRefund(WorldPackets::Item::ItemRefund& packet);

    void HandleChannelVoiceOnOpcode(WorldPacket& recvData);
    void HandleVoiceSessionEnableOpcode(WorldPacket& recvData);
    void HandleSetActiveVoiceChannel(WorldPacket& recvData);
    void HandleSetTaxiBenchmarkOpcode(WorldPacket& recvData);

    // Guild Bank
    void HandleGuildPermissions(WorldPackets::Guild::GuildPermissionsQuery& packet);
    void HandleGuildBankMoneyWithdrawn(WorldPackets::Guild::GuildBankRemainingWithdrawMoneyQuery& packet);
    void HandleGuildBankerActivate(WorldPackets::Guild::GuildBankActivate& packet);
    void HandleGuildBankQueryTab(WorldPackets::Guild::GuildBankQueryTab& packet);
    void HandleGuildBankLogQuery(WorldPackets::Guild::GuildBankLogQuery& packet);
    void HandleGuildBankDepositMoney(WorldPackets::Guild::GuildBankDepositMoney& packet);
    void HandleGuildBankWithdrawMoney(WorldPackets::Guild::GuildBankWithdrawMoney& packet);
    void HandleGuildBankSwapItems(WorldPackets::Guild::GuildBankSwapItems& packet);

    void HandleGuildBankUpdateTab(WorldPackets::Guild::GuildBankUpdateTab& packet);
    void HandleGuildBankBuyTab(WorldPackets::Guild::GuildBankBuyTab& packet);
    void HandleQueryGuildBankTabText(WorldPackets::Guild::GuildBankTextQuery& packet);
    void HandleSetGuildBankTabText(WorldPackets::Guild::GuildBankSetTabText& packet);

    // Refer-a-Friend
    void HandleGrantLevel(WorldPacket& recvData);
    void HandleAcceptGrantLevel(WorldPacket& recvData);

    // Calendar
    void HandleCalendarGetCalendar(WorldPacket& recvData);
    void HandleCalendarGetEvent(WorldPackets::Calendar::GetEvent& packet);
    void HandleCalendarGuildFilter(WorldPackets::Calendar::GuildFilter& packet);
    void HandleCalendarArenaTeam(WorldPackets::Calendar::ArenaTeam& packet);
    void HandleCalendarAddEvent(WorldPacket& recvData);
    void HandleCalendarUpdateEvent(WorldPacket& recvData);
    void HandleCalendarRemoveEvent(WorldPacket& recvData);
    void HandleCalendarCopyEvent(WorldPacket& recvData);
    void HandleCalendarEventInvite(WorldPacket& recvData);
    void HandleCalendarEventRsvp(WorldPacket& recvData);
    void HandleCalendarEventRemoveInvite(WorldPacket& recvData);
    void HandleCalendarEventStatus(WorldPacket& recvData);
    void HandleCalendarEventModeratorStatus(WorldPacket& recvData);
    void HandleCalendarComplain(WorldPackets::Calendar::CalendarComplain& packet);
    void HandleCalendarGetNumPending(WorldPacket& recvData);
    void HandleCalendarEventSignup(WorldPacket& recvData);

    void SendCalendarRaidLockout(InstanceSave const* save, bool add);
    void SendCalendarRaidLockoutUpdated(InstanceSave const* save, bool isExtended);
    void HandleSetSavedInstanceExtend(WorldPacket& recvData);

    void HandleSpellClick(WorldPacket& recvData);
    void HandleMirrorImageDataRequest(WorldPacket& recvData);
    void HandleAlterAppearance(WorldPacket& recvData);
    void HandleRemoveGlyph(WorldPacket& recvData);
    void HandleCharCustomize(WorldPacket& recvData);
    void HandleCharCustomizeCallback(std::shared_ptr<CharacterCustomizeInfo> customizeInfo, PreparedQueryResult result);
    void HandleQueryInspectAchievements(WorldPacket& recvData);
    void HandleEquipmentSetSave(WorldPacket& recvData);
    void HandleEquipmentSetDelete(WorldPacket& recvData);
    void HandleEquipmentSetUse(WorldPacket& recvData);
    void HandleWorldStateUITimerUpdate(WorldPacket& recvData);
    void HandleReadyForAccountDataTimes(WorldPacket& recvData);
    void HandleQueryQuestsCompleted(WorldPacket& recvData);
    void HandleQuestPOIQuery(WorldPacket& recvData);
    void HandleEjectPassenger(WorldPacket& data);
    void HandleEnterPlayerVehicle(WorldPacket& data);
    void HandleUpdateProjectilePosition(WorldPacket& recvPacket);

    bool HandleSocketClosed();
    void SetOfflineTime(uint32 time) { _offlineTime = time; }
    uint32 GetOfflineTime() const { return _offlineTime; }
    bool IsKicked() const { return _kicked; }
    void SetKicked(bool val) { _kicked = val; }
    bool IsSocketClosed() const;

    /*
     * CALLBACKS
     */

    QueryCallbackProcessor& GetQueryProcessor() { return _queryProcessor; }
    TransactionCallback& AddTransactionCallback(TransactionCallback&& callback);
    SQLQueryHolderCallback& AddQueryHolderCallback(SQLQueryHolderCallback&& callback);
    void ProcessQueryCallbacks();

    void InitializeSession();
    void InitializeSessionCallback(CharacterDatabaseQueryHolder const& realmHolder, uint32 clientCacheVersion);

    void SetPacketLogging(bool state);

    std::unique_ptr<WorldPacket> NextQueuedPacket();

    [[nodiscard]] bool IsHeadless() const { return _headless; }

private:
    QueryCallbackProcessor _queryProcessor;
    AsyncCallbackProcessor<TransactionCallback> _transactionCallbacks;
    AsyncCallbackProcessor<SQLQueryHolderCallback> _queryHolderProcessor;

    friend class World;
protected:
    class DosProtection
    {
        friend class World;
    public:
        enum class Policy
        {
            Process,
            Kick,
            Ban,
            Log,
            BlockingThrottle,
            DropPacket
        };

        DosProtection(WorldSession* s);
        Policy EvaluateOpcode(WorldPacket const& p, time_t const time) const;
    protected:
        WorldSession* Session;
    private:
        typedef std::unordered_map<uint16, PacketCounter> PacketThrottlingMap;
        // mark this member as "mutable" so it can be modified even in const functions
        mutable PacketThrottlingMap _PacketThrottlingMap;

        DosProtection(DosProtection const& right) = delete;
        DosProtection& operator=(DosProtection const& right) = delete;
    } AntiDOS;

private:
    // private trade methods
    void moveItems(Item* myItems[], Item* hisItems[]);

    bool CanUseBank(ObjectGuid bankerGUID = ObjectGuid::Empty) const;

    // MergedWorlds account bank: a bank or account bank position while no banker is in reach (only possible with a modified client).  Also any
    // world container position (world equipment), which no stock handler may touch
    bool IsBankPosOutOfReach(uint8 bag, uint8 slot) const;
    // MergedWorlds world equipment: true for a world container position, after sending the equip error that unlocks the item on the client
    // (lockedItem, else the item at that position).  First in every stock handler that takes a position from a packet
    bool RefuseWorldContainerPos(uint8 bag, uint8 slot, Item* lockedItem = nullptr);
    // MergedWorlds: a guild vault in reach, or the player itself after SendShowGuildBank
    bool CanUseGuildBank(ObjectGuid bankerGUID) const;

    bool recoveryItem(Item* pItem);

    // logging helper
    void LogUnexpectedOpcode(WorldPacket* packet, char const* status, char const* reason);
    void LogUnprocessedTail(WorldPacket* packet);

    // EnumData helpers
    bool IsLegitCharacterForAccount(ObjectGuid guid)
    {
        return _legitCharacters.find(guid) != _legitCharacters.end();
    }

    // this stores the GUIDs of the characters who can login
    // characters who failed on Player::BuildEnumData shouldn't login
    GuidSet _legitCharacters;

    // MW-DEV 18.15a: the framed character list (Handlers\MWCharEnum.h)
    std::string _mwCreateRefusalText;               // MW-DEV T1316: SetMWCreateRefusalText, for the creation being judged only
    bool _mwEnumAnnounced = false;
    // MW-DEV 18.30c: the session play set (PlaysWorld; review N2).  Session memory only: it describes the client's install, not the account, so
    // nothing is saved and a new session starts with none (the fallback).  Written at the glue only (ApplyMWPlaySet: the world thread, never while a
    // player is loading or in the world); read-only once a player loads, when map threads may read it through PlaysWorld.  So no lock, no atomics
    bool _mwPlaySetStored = false;
    uint16 _mwPlaySetMask = 0;                          // Worlds 0-15; Azeroth and Norrath always set when stored
    bool _mwPlaySetFrozenWarned = false;                // A store refused in the world WARNs once per session, then DEBUG (Lane Core, 18.30c)
    bool _mwPlaySetMalformedWarned = false;             // A malformed block from the client WARNs once per session, then DEBUG (review nit)
    std::unordered_map<ObjectGuid::LowType, MWEnumCharacterCache> _mwEnumIdentities;   // Cleared by every list, refilled by a framed one
    // MW-DEV 18.19a: the accepted request, and the login it was moved into (the session's world thread only)
    MWLoginIdentityStash _mwLoginIdentity;
    MWLoginIdentityStash _mwLoginIdentityLogin;
    // MW-DEV 18.27 1A (Handlers\MWCharacterService.cpp): one character service request per session.  Set when its read is queued, cleared on every
    // exit after that (each refusal, the database failure, the commit's answer); the session's world thread only
    bool _mwServiceInFlight = false;
    ObjectGuid _mwServiceCommitting;        // 18.27 piece 2, T1362: the character whose Race change or new world is being committed: its login waits (HandlePlayerLoginOpcode)
    uint32 _mwTransmogConsumeMS = 0;                    // MW-DEV 66d: the last accepted CMSG_MW_TRANSMOG_CONSUME (getMSTime), for its 200 ms limit
    uint32 _mwTransmogApplyMS = 0;                      // MW-DEV 66e-1 (E23): the last accepted CMSG_MW_TRANSMOG_APPLY (getMSTime; 0: none), one per 250 ms
    uint32 _mwTransmogListMS = 0;                       // MW-DEV 66e-2 (7.2): the last accepted CMSG_MW_TRANSMOG_LIST (getMSTime; 0: none), one per 100 ms
    uint32 _mwTransmogOutfitSaveMS = 0;                 // MW-DEV 66e-2 (E23): the last accepted CMSG_MW_TRANSMOG_OUTFIT_SAVE, one per 250 ms
    uint32 _mwClassPairMS = 0;                          // MW-DEV 68a: the last accepted CMSG_MW_CLASS_PAIR (getMSTime; 0: none), one per 250 ms
    uint32 _mwEquipSetMS = 0;                           // MW-DEV 67a: the last accepted CMSG_MW_EQUIP_SET (getMSTime; 0: none), one per 250 ms
    uint32 _mwTransmogOutfitUseMS = 0;                  // MW-DEV 66e-2 (E23): the last accepted CMSG_MW_TRANSMOG_OUTFIT_USE, one per 250 ms
    // MergedWorlds 24-P3c (D.3, Lane Core Q-L): CMSG_MW_PET_FOCUS's token bucket (4, then one per 250 ms; PetHandler.cpp), this session's only
    uint32 _mwPetFocusTokens = 4;
    uint64 _mwPetFocusRefillMs = 0;
    // MergedWorlds T1631: CMSG_MW_PET_ORDER's token bucket (10, then one per 100 ms), and IsMWPetOrderTarget's scope
    uint32 _mwPetOrderTokens = 10;
    uint64 _mwPetOrderRefillMs = 0;
    bool _mwPetOrderScope = false;

    ObjectGuid::LowType m_GUIDLow;                     // set logined or recently logout player (while m_playerRecentlyLogout set)
    Player* _player;
    std::shared_ptr<WorldSocket> m_Socket;
    std::string m_Address;

    AccountTypes _security;
    bool _skipQueue;
    uint32 _accountId;
    rbac::RBACData* _RBACData;
    std::string _accountName;
    uint32 _accountFlags;
    uint8 m_expansion;
    uint32 m_total_time;

    typedef std::list<AddonInfo> AddonsList;

    // Warden
    std::unique_ptr<Warden> _warden;                    // Remains nullptr if Warden system is not enabled by config

    Seconds _lastUpdateTime;                            // last time session was updated by world
    Seconds _createTime;                                // when session was created
    Seconds _previousPlayTime;                          // play time from previous session less than 5 hours ago
    time_t _logoutTime;
    bool m_inQueue;                                     // session wait in auth.queue
    bool m_playerLoading;                               // code processed in LoginPlayer
    ObjectGuid m_delayedLoginGuid;                      // MergedWorlds account bank: login waiting for the account bank
    uint32 m_delayedLoginStartMS;
    bool m_playerLogout;                                // code processed in LogoutPlayer
    bool m_playerRecentlyLogout;
    bool m_playerSave;
    bool _logoutWithoutSave;                            // MergedWorlds 8c1: SetLogoutWithoutSave
    LocaleConstant m_sessionDbcLocale;
    LocaleConstant m_sessionDbLocaleIndex;
    std::atomic<uint32> m_latency;
    AccountData m_accountData[NUM_ACCOUNT_DATA_TYPES];
    uint32 m_Tutorials[MAX_ACCOUNT_TUTORIAL_VALUES];
    bool   m_TutorialsChanged;
    AddonsList m_addonsList;
    uint32 recruiterId;
    bool isRecruiter;
    LockedQueue<WorldPacket*> _recvQueue;
    uint32 m_currentVendorEntry;
    ObjectGuid m_currentBankerGUID;
    ObjectGuid m_currentGuildBankerGUID; // MergedWorlds: set by SendShowGuildBank
    uint32 _offlineTime;
    bool _kicked;
    // MergedWorlds class system (stage 10 chunk 10.7, review L1): getMSTime() of the last CMSG_MW_CLASS_SWITCH handled; requests closer than
    // MW_CLASS_SWITCH_REQUEST_COOLDOWN_MS to it are dropped unanswered (HandleMWClassSwitchOpcode)
    uint32 _mwClassSwitchRequestTime = 0;
    bool _mwClassSwitchRequested = false;
    MWMetaSessionThrottle _mwMetaThrottle;  // MergedWorlds Meta Progression (30-M4): HandleMWMetaRequestOpcode, HandleMWMetaApplyOpcode
    // MergedWorlds (MW-DEV CORE-QUEUE 8k C1): MW_PET_COMMAND_CAST_NONE (-2) outside the hook, MW_PET_COMMAND_CAST_ACTION (-1) in it from
    // CMSG_PET_ACTION, else CMSG_PET_CAST_SPELL's cast count
    int16 _mwPetCommandCast = -2;
    // Packets cooldown
    time_t _calendarEventCreationCooldown;

    // Addon Message count for Metric
    std::atomic<uint32> _addonMessageReceiveCount;

    CircularBuffer<std::pair<int64, uint32>> _timeSyncClockDeltaQueue; // first member: clockDelta. Second member: latency of the packet exchange that was used to compute that clockDelta.
    int64 _timeSyncClockDelta;
    void ComputeNewClockDelta();

    std::map<uint32, uint32> _pendingTimeSyncRequests; // key: counter. value: server time when packet with that counter was sent.
    uint32 _timeSyncNextCounter;
    uint32 _timeSyncTimer;

    uint32 _orderCounter;

    bool const _headless;

    WorldSession(WorldSession const& right) = delete;
    WorldSession& operator=(WorldSession const& right) = delete;
};
#endif
/// @}
