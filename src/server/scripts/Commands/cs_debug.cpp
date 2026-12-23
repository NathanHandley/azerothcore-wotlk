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

#include "ArenaTeamMgr.h"
#include "AuctionHouseMgr.h"
#include "Bag.h"
#include "BattlegroundMgr.h"
#include "CellImpl.h"
#include "Channel.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GuildMgr.h"
#include "ItemTemplate.h"
#include "LFGMgr.h"
#include "Language.h"
#include "Log.h"
#include "LootMgr.h"
#include "M2Stores.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "MWPowers.h"
#include "MWProgression.h"
#include "MWAppearance.h"
#include "MWCharEnum.h"
#include "MWSelfTest.h"
#include "MWTalentSpells.h"
#include "MWWorlds.h"
#include "Mail.h"
#include "MapMgr.h"
#include "MapWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PoolMgr.h"
#include "RBAC.h"
#include "RaceMgr.h"
#include "ScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "Timer.h"
#include "Tokenize.h"
#include "Transport.h"
#include "Warden.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

using namespace Acore::ChatCommands;

class debug_commandscript : public CommandScript
{
public:
    debug_commandscript() : CommandScript("debug_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable debugPlayCommandTable =
        {
            { "cinematic",      HandleDebugPlayCinematicCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "movie",          HandleDebugPlayMovieCommand,           rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "sound",          HandleDebugPlaySoundCommand,           rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "music",          HandleDebugPlayMusicCommand,           rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "visual",         HandleDebugVisualCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No }
        };
        static ChatCommandTable debugSendCommandTable =
        {
            { "buyerror",       HandleDebugSendBuyErrorCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "channelnotify",  HandleDebugSendChannelNotifyCommand,   rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "chatmessage",    HandleDebugSendChatMsgCommand,         rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "equiperror",     HandleDebugSendEquipErrorCommand,      rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "largepacket",    HandleDebugSendLargePacketCommand,     rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "opcode",         HandleDebugSendOpcodeCommand,          rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "qpartymsg",      HandleDebugSendQuestPartyMsgCommand,   rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "qinvalidmsg",    HandleDebugSendQuestInvalidMsgCommand, rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "sellerror",      HandleDebugSendSellErrorCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "setphaseshift",  HandleDebugSendSetPhaseShiftCommand,   rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "spellfail",      HandleDebugSendSpellFailCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No }
        };
        // MergedWorlds world equipment (PlayerWorldEquipment.cpp): the core's calls, for tests
        static ChatCommandTable debugWorldEquipCommandTable =
        {
            { "status",         HandleDebugWorldEquipStatusCommand,     rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "activate",       HandleDebugWorldEquipActivateCommand,   rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "deactivate",     HandleDebugWorldEquipDeactivateCommand, rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "stage",          HandleDebugWorldEquipStageCommand,      rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "unstage",        HandleDebugWorldEquipUnstageCommand,    rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "wear",           HandleDebugWorldEquipWearCommand,       rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "takeoff",        HandleDebugWorldEquipTakeOffCommand,    rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "move",           HandleDebugWorldEquipMoveCommand,       rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "mail",           HandleDebugWorldEquipMailCommand,       rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "destroy",        HandleDebugWorldEquipDestroyCommand,    rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "put",            HandleDebugWorldEquipPutCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No }
        };
        static ChatCommandTable debugCommandTable =
        {
            { "worldequip",     debugWorldEquipCommandTable },
            { "setbit",         HandleDebugSet32BitCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "threat",         HandleDebugThreatListCommand,          rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "threatinfo",     HandleDebugThreatInfoCommand,          rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "combat",         HandleDebugCombatListCommand,          rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "hostile",        HandleDebugHostileRefListCommand,      rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "anim",           HandleDebugAnimCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "arena",          HandleDebugArenaCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "bg",             HandleDebugBattlegroundCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "cooldown",       HandleDebugCooldownCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "getitemstate",   HandleDebugGetItemStateCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "lootrecipient",  HandleDebugGetLootRecipientCommand,    rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "getvalue",       HandleDebugGetValueCommand,            rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "getitemvalue",   HandleDebugGetItemValueCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "Mod32Value",     HandleDebugMod32ValueCommand,          rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "play",           debugPlayCommandTable },
            { "send",           debugSendCommandTable },
            { "setaurastate",   HandleDebugSetAuraStateCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "setitemvalue",   HandleDebugSetItemValueCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "setvalue",       HandleDebugSetValueCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "spawnvehicle",   HandleDebugSpawnVehicleCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "setvid",         HandleDebugSetVehicleIdCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "entervehicle",   HandleDebugEnterVehicleCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "uws",            HandleDebugUpdateWorldStateCommand,    rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "update",         HandleDebugUpdateCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "itemexpire",     HandleDebugItemExpireCommand,          rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "areatriggers",   HandleDebugAreaTriggersCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "lfg",            HandleDebugDungeonFinderCommand,       rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "loot",           HandleDebugLootCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "los",            HandleDebugLoSCommand,                 rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "moveflags",      HandleDebugMoveflagsCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "unitstate",      HandleDebugUnitStateCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "objectcount",    HandleDebugObjectCountCommand,         rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "dummy",          HandleDebugDummyCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            { "mapdata",        HandleDebugMapDataCommand,             rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "boundary",       HandleDebugBoundaryCommand,            rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No },
            { "visibilitydata", HandleDebugVisibilityDataCommand,      rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No },
            { "factionchange",  HandleDebugFactionChangeCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "zonestats",      HandleDebugZoneStatsCommand,           rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes}
        };
        // MergedWorlds worlds (MWWorlds.h): the world the core stamped on an item template or a spell, and how many of each there are
        static ChatCommandTable mwWorldCommandTable =
        {
            { "item",           HandleMWWorldItemCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "spell",          HandleMWWorldSpellCommand,             rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "count",          HandleMWWorldCountCommand,             rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "sweep",          HandleMWWorldSweepCommand,             rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes}
        };
        // Research 37 (MWExperience.h), feed50: the Secondary experience feed's math; read only
        static ChatCommandTable mwClassXpCommandTable =
        {
            { "simulate",       HandleMWClassXpSimulateCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes}
        };
        // MergedWorlds class system (MWClasses.h): a character's class set, role and alignment
        static ChatCommandTable mwClassCommandTable =
        {
            { "info",           HandleMWClassInfoCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "coverage",       HandleMWClassCoverageCommand,          rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "role",          HandleMWClassRoleCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "alignment",      HandleMWClassAlignmentCommand,         rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "attributes",     HandleMWClassAttributesCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "open",           HandleMWClassOpenCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "primary",        HandleMWClassPrimaryCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "secondary",      HandleMWClassSecondaryCommand,         rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Stage 10 chunk 10.10: both slots in one switch
            { "set",            HandleMWClassSetCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Stage 10 chunk 10.11's fix batch: test tools (the same switch flagged a GM forceset, the place's class rule still asked since gate plan
            // C1; the next delayed teleport's re-entry refused)
            { "forceset",       HandleMWClassForceSetCommand,          rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "refusereentry",  HandleMWClassRefuseReentryCommand,     rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Lane Core classset31 step D (D10): a test tool, the player's own request (CMSG_MW_CLASS_SWITCH's handling, the in-place flag included)
            { "request",        HandleMWClassRequestCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // MW-DEV 68a: the class book as text (the cases' reader until 68c)
            { "book",           HandleMWClassBookCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "talent",         HandleMWClassTalentCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "build",          HandleMWClassBuildCommand,             rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "glyph",          HandleMWClassGlyphCommand,             rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Stage 6 chunk 6.1: the class-spell registry seen from a character and over the database, and a class's own level (D107)
            { "spells",         HandleMWClassSpellsCommand,            rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "spellcoverage",  HandleMWClassSpellCoverageCommand,     rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            // MW-DEV 75a (PLAN-75a section 5, Rev 1 MF1): SMSG_MW_SPELL_OWNERS as it would be built now, against the last one sent; read only
            { "spellowners",    HandleMWClassSpellOwnersCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            // Stage 6 chunk 6.5 (W7): each skill line's trained, shown and counted value and maximum, and whether the level holds it
            { "skills",         HandleMWClassSkillsCommand,            rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "level",          HandleMWClassLevelCommand,             rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Stage 10 chunk 10.1: the registry, the classes offered and a class's line
            { "registry",       HandleMWClassRegistryCommand,          rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "xp",             mwClassXpCommandTable }
        };
        // MergedWorlds equipment per class (stage 8 chunk 8.1, MWDevNotes research 12 section 10.2): a character's class sets, choices and inbox
        static ChatCommandTable mwEquipCommandTable =
        {
            { "info",           HandleMWEquipInfoCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "distribute",     HandleMWEquipDistributeCommand,        rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Stage 8 chunk 8.3: the player's hand (the same calls as the client's paths) and the invariant check
            { "choose",         HandleMWEquipChooseCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "wear",           HandleMWEquipWearCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "takeoff",        HandleMWEquipTakeoffCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "move",           HandleMWEquipMoveCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "check",          HandleMWEquipCheckCommand,             rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            // MW-DEV 67a: the equipment sets in memory (index, name, icon, saved pair, choices per group id)
            { "sets",           HandleMWEquipSetsCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            // Stage 8 chunk 8.5b: a class's item loses (or, with a negative number, regains) durability through the stock path, to break one and see it mended
            { "damage",         HandleMWEquipDamageCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // MW-DEV R8a-5 (W6, A3): Player::ConsumeClassContainerItemInEffect by hand; refused unless MW.SelfTest.Enable = 1 at startup (never on Live)
            { "consume",        HandleMWEquipConsumeCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes}
        };
        // MergedWorlds four carried inventories (stage 9 chunk 9.1, MWDevNotes research 13 section 10.2): a character's inventories, the invariants C1 to C6,
        // and the test tools (put: chunk 9.1's one way an item reaches a class inventory; nosave: a stand-in for a server crash; packet: a client packet
        // naming a place, queued on the character's session as if the client had sent it)
        static ChatCommandTable mwInvCommandTable =
        {
            { "info",           HandleMWInvInfoCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "check",          HandleMWInvCheckCommand,               rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "count",          HandleMWInvCountCommand,               rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "put",            HandleMWInvPutCommand,                 rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "move",           HandleMWInvMoveCommand,                rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "moveall",        HandleMWInvMoveAllCommand,             rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "overflow",       HandleMWInvOverflowCommand,            rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "trade",          HandleMWInvTradeCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // MW-DEV G-TOOLS: nosave and packet are refused unless MW.TestTools.Enable = 1 at startup (never on Live; IsMWTestToolAllowed)
            { "nosave",         HandleMWInvNoSaveCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "select",         HandleMWInvSelectCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "packet",         HandleMWInvPacketCommand,              rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Chunk W2a (research 19 section 5 row W2; design check M3): the W2 seams by hand, refused unless MW.SelfTest.Enable = 1 at startup (never on Live)
            { "store",          HandleMWInvStoreCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "rows",           HandleMWInvRowsCommand,                rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "ownmoney",       HandleMWInvOwnMoneyCommand,            rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // Chunk W2b (W2.4): the adoption by hand, refused unless MW.SelfTest.Enable = 1 at startup
            { "adopttest",      HandleMWInvAdoptTestCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // CORE-QUEUE 8a (research 34 D1862): the talent reset schedule for a given pair, Player::GetResetCostFor
            { "resetcost",      HandleMWInvResetCostCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // CORE-QUEUE 8c (research 35 D1821): the Progression summary as it would be sent now, and the last sent seq
            { "progression",    HandleMWInvProgressionCommand,         rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes}
        };
        // MergedWorlds power extension (MWDevNotes research 08): a character's power indexes 0..31 and its displayed power, for testing
        static ChatCommandTable mwPowerCommandTable =
        {
            { "info",           HandleMWPowerInfoCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "max",            HandleMWPowerMaxCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "set",            HandleMWPowerSetCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "display",        HandleMWPowerDisplayCommand,           rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes}
        };
        // MergedWorlds debug tools (research 28 chunk 28.0): other streams add their debug subcommands here, not in new top-level tables
        static ChatCommandTable mwDebugCommandTable =
        {
            { "worldreload",    HandleMWDebugWorldReloadCommand,       rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            // 8c1 (T391): the next logout of your own session does not save you (WorldSession::SetLogoutWithoutSave), to test that path
            { "nosavelogout",   HandleMWDebugNoSaveLogoutCommand,      rbac::RBAC_PERM_COMMAND_DEBUG,          Console::No },
            // 30-M2a-2 (R-M1): a module's failed commit of a class report, by hand (SetClassProgress with a transaction never committed, then
            // UndoClassProgress), on a Secondary whose world owns its progress; refused unless MW.SelfTest.Enable = 1 at startup (never on Live)
            { "progressfail",   HandleMWDebugProgressFailCommand,      rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // MW-DEV 66d D9: the next transmog consume aborts the process before its commit (the crash test); refused unless MW.SelfTest.Enable = 1
            // at startup (never on Live)
            { "consumecrash",   HandleMWDebugConsumeCrashCommand,      rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            // T1320: what that much spell power is worth to a character, as the server counts it (read only)
            { "spellpower",     HandleMWDebugSpellPowerCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            // T1323: the numbers of a spell of yours, or of your pet's (0: its auto-attack), against your target, as the server calculates them (read only)
            { "spellnumbers",   HandleMWDebugSpellNumbersCommand,      rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No }
        };
        // MW-DEV 18.30c (PLAN-1830c Q9, approved as written): a session's play set by hand (inject: as if its next list request had carried the block,
        // through the same validation; show: the stored set and the played worlds).  Refused unless MW.TestTools.Enable = 1 at startup (never on Live)
        static ChatCommandTable mwPlayCommandTable =
        {
            { "inject",         HandleMWPlayInjectCommand,             rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes},
            { "show",           HandleMWPlayShowCommand,               rbac::RBAC_PERM_COMMAND_DEBUG,          Console::Yes}
        };
        static ChatCommandTable commandTable =
        {
            { "debug", debugCommandTable },
            { "mwworld", mwWorldCommandTable },
            { "mwclass", mwClassCommandTable },
            { "mwpower", mwPowerCommandTable },
            { "mwequip", mwEquipCommandTable },
            { "mwinv", mwInvCommandTable },
            { "mwdebug", mwDebugCommandTable },
            // MW-DEV 21.1 (research 21 row 76): the currency list as the server would send it now (read only)
            { "mwcurrency", HandleMWCurrencyCommand, rbac::RBAC_PERM_COMMAND_DEBUG, Console::No },
            { "mwplay", mwPlayCommandTable },
            { "wpgps", HandleWPGPSCommand, rbac::RBAC_PERM_COMMAND_DEBUG_COSMETIC, Console::No }
        };
        return commandTable;
    }

    // cinematicId - ID from CinematicSequences.dbc
    static bool HandleDebugPlayCinematicCommand(ChatHandler* handler, uint32 cinematicId)
    {
        CinematicSequencesEntry const* cineSeq = sCinematicSequencesStore.LookupEntry(cinematicId);
        if (!cineSeq)
        {
            handler->SendErrorMessage(LANG_CINEMATIC_NOT_EXIST, cinematicId);
            return false;
        }

        // Dump camera locations
        if (std::vector<FlyByCamera> const* flyByCameras = GetFlyByCameras(cineSeq->cinematicCamera))
        {
            handler->PSendSysMessage("Waypoints for sequence {}, camera {}", cinematicId, cineSeq->cinematicCamera);
            uint32 count = 1;
            for (FlyByCamera const& cam : *flyByCameras)
            {
                handler->PSendSysMessage("{} - {}ms [{} ({} degrees)]", count, cam.timeStamp, cam.locations.ToString(), cam.locations.GetOrientation() * (180 / M_PI));
                ++count;
            }
            handler->PSendSysMessage("{} waypoints dumped", flyByCameras->size());
        }

        handler->GetPlayer()->GetCinematicMgr().StartCinematic(cinematicId);
        return true;
    }

    // movieId - ID from Movie.dbc
    static bool HandleDebugPlayMovieCommand(ChatHandler* handler, uint32 movieId)
    {
        if (!sMovieStore.LookupEntry(movieId))
        {
            handler->SendErrorMessage(LANG_MOVIE_NOT_EXIST, movieId);
            return false;
        }

        handler->GetPlayer()->SendMovieStart(movieId);
        return true;
    }

    // soundId - ID from SoundEntries.dbc
    static bool HandleDebugPlaySoundCommand(ChatHandler* handler, uint32 soundId)
    {
        if (!sSoundEntriesStore.LookupEntry(soundId))
        {
            handler->SendErrorMessage(LANG_SOUND_NOT_EXIST, soundId);
            return false;
        }

        Player* player = handler->GetPlayer();

        Unit* unit = handler->getSelectedUnit();
        if (!unit)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        if (player->GetTarget())
            unit->PlayDistanceSound(soundId, player);
        else
            unit->PlayDirectSound(soundId, player);

        handler->PSendSysMessage(LANG_YOU_HEAR_SOUND, soundId);
        return true;
    }

    // musicId - ID from SoundEntries.dbc
    static bool HandleDebugPlayMusicCommand(ChatHandler* handler, uint32 musicId)
    {
        if (!sSoundEntriesStore.LookupEntry(musicId))
        {
            handler->SendErrorMessage(LANG_SOUND_NOT_EXIST, musicId);
            return false;
        }

        Player* player = handler->GetPlayer();

        player->PlayDirectMusic(musicId, player);

        handler->PSendSysMessage(LANG_YOU_HEAR_SOUND, musicId);
        return true;
    }

    static bool HandleDebugVisualCommand(ChatHandler* handler, uint32 visualId)
    {
        if (!visualId)
        {
            handler->SendErrorMessage(LANG_BAD_VALUE);
            return false;
        }

        Player* player = handler->GetPlayer();
        Unit* target = handler->getSelectedUnit();

        if (!target)
        {
            player->SendPlaySpellVisual(visualId);
            return true;
        }

        player->SendPlaySpellImpact(target->GetGUID(), visualId);
        return true;
    }

    static bool HandleDebugSendSpellFailCommand(ChatHandler* handler, SpellCastResult result, Optional<uint32> failArg1, Optional<uint32> failArg2)
    {
        WorldPacket data(SMSG_CAST_FAILED, 5);
        data << uint8(0);
        data << uint32(133); // Spell "Fireball"
        data << uint8(result);

        if (failArg1 || failArg2)
        {
            data << uint32(failArg1.value_or(0));
        }

        if (failArg2)
        {
            data << uint32(*failArg2);
        }

        handler->GetSession()->SendPacket(&data);
        return true;
    }

    static bool HandleDebugSendEquipErrorCommand(ChatHandler* handler, InventoryResult error)
    {
        handler->GetPlayer()->SendEquipError(InventoryResult(error), nullptr, nullptr);
        return true;
    }

    static bool HandleDebugSendSellErrorCommand(ChatHandler* handler, SellResult error)
    {
        handler->GetPlayer()->SendSellError(SellResult(error), nullptr, ObjectGuid::Empty, 0);
        return true;
    }

    static bool HandleDebugSendBuyErrorCommand(ChatHandler* handler, BuyResult error)
    {
        handler->GetPlayer()->SendBuyError(BuyResult(error), nullptr, 0, 0);
        return true;
    }

    static bool HandleDebugSendOpcodeCommand(ChatHandler* handler)
    {
        Unit* unit = handler->getSelectedUnit();
        Player* player = nullptr;

        if (!unit || (!unit->IsPlayer()))
        {
            player = handler->GetSession()->GetPlayer();
        }
        else
        {
            player = unit->ToPlayer();
        }

        if (!unit)
        {
            unit = player;
        }

        std::ifstream ifs("opcode.txt");
        if (!ifs.is_open())
        {
            handler->SendErrorMessage(LANG_DEBUG_OPCODE_FILE_MISSING);
            return false;
        }

        // remove comments from file
        std::stringstream parsedStream;
        while (!ifs.eof())
        {
            char commentToken[2];
            ifs.get(commentToken[0]);
            if (commentToken[0] == '/' && !ifs.eof())
            {
                ifs.get(commentToken[1]);
                // /* comment
                if (commentToken[1] == '*')
                {
                    while (!ifs.eof())
                    {
                        ifs.get(commentToken[0]);
                        if (commentToken[0] == '*' && !ifs.eof())
                        {
                            ifs.get(commentToken[1]);
                            if (commentToken[1] == '/')
                                break;
                            else
                                ifs.putback(commentToken[1]);
                        }
                    }
                    continue;
                }
                // line comment
                else if (commentToken[1] == '/')
                {
                    std::string str;
                    getline(ifs, str);
                    continue;
                }
                // regular data
                else
                {
                    ifs.putback(commentToken[1]);
                }
            }

            parsedStream.put(commentToken[0]);
        }

        ifs.close();

        uint32 opcode;
        parsedStream >> opcode;

        WorldPacket data(opcode, 0);

        while (!parsedStream.eof())
        {
            std::string type;
            parsedStream >> type;

            if (type.empty())
                break;

            if (type == "uint8")
            {
                uint16 val1;
                parsedStream >> val1;
                data << uint8(val1);
            }
            else if (type == "uint16")
            {
                uint16 val2;
                parsedStream >> val2;
                data << val2;
            }
            else if (type == "uint32")
            {
                uint32 val3;
                parsedStream >> val3;
                data << val3;
            }
            else if (type == "uint64")
            {
                uint64 val4;
                parsedStream >> val4;
                data << val4;
            }
            else if (type == "float")
            {
                float val5;
                parsedStream >> val5;
                data << val5;
            }
            else if (type == "string")
            {
                std::string val6;
                parsedStream >> val6;
                data << val6;
            }
            else if (type == "appitsguid")
            {
                data << unit->GetPackGUID();
            }
            else if (type == "appmyguid")
            {
                data << player->GetPackGUID();
            }
            else if (type == "appgoguid")
            {
                GameObject* obj = handler->GetNearbyGameObject();
                if (!obj)
                {
                    handler->SendErrorMessage(LANG_COMMAND_OBJNOTFOUND, 0);
                    ifs.close();
                    return false;
                }
                data << obj->GetPackGUID();
            }
            else if (type == "goguid")
            {
                GameObject* obj = handler->GetNearbyGameObject();
                if (!obj)
                {
                    handler->SendErrorMessage(LANG_COMMAND_OBJNOTFOUND, 0);
                    ifs.close();
                    return false;
                }
                data << obj->GetGUID();
            }
            else if (type == "myguid")
            {
                data << player->GetGUID();
            }
            else if (type == "itsguid")
            {
                data << unit->GetGUID();
            }
            else if (type == "itspos")
            {
                data << unit->GetPositionX();
                data << unit->GetPositionY();
                data << unit->GetPositionZ();
            }
            else if (type == "mypos")
            {
                data << player->GetPositionX();
                data << player->GetPositionY();
                data << player->GetPositionZ();
            }
            else
            {
                LOG_ERROR("network.opcode", "Sending opcode that has unknown type '{}'", type);
                break;
            }
        }

        data.hexlike();
        player->SendDirectMessage(&data);
        handler->PSendSysMessage(LANG_COMMAND_OPCODESENT, data.GetOpcode(), unit->GetName());
        return true;
    }

    static bool HandleDebugUpdateWorldStateCommand(ChatHandler* handler, uint32 variable, uint32 value)
    {
        handler->GetPlayer()->SendUpdateWorldState(variable, value);
        return true;
    }

    static bool HandleDebugAreaTriggersCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (!player->isDebugAreaTriggers)
        {
            handler->PSendSysMessage(LANG_DEBUG_AREATRIGGER_ON);
            player->isDebugAreaTriggers = true;
        }
        else
        {
            handler->PSendSysMessage(LANG_DEBUG_AREATRIGGER_OFF);
            player->isDebugAreaTriggers = false;
        }

        return true;
    }

    static bool HandleDebugSendChannelNotifyCommand(ChatHandler* handler, ChatNotify type)
    {
        WorldPacket data(SMSG_CHANNEL_NOTIFY, (1 + 10));
        data << type;
        data << "test";
        data << uint32(0);
        data << uint32(0);
        handler->GetSession()->SendPacket(&data);
        return true;
    }

    static bool HandleDebugSendChatMsgCommand(ChatHandler* handler, ChatMsg type)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, type, LANG_UNIVERSAL, handler->GetPlayer(), handler->GetPlayer(), "testtest", 0, "chan");
        handler->GetSession()->SendPacket(&data);
        return true;
    }

    static bool HandleDebugSendQuestPartyMsgCommand(ChatHandler* handler, QuestShareMessages msg)
    {
        handler->GetPlayer()->SendPushToPartyResponse(handler->GetPlayer(), msg);
        return true;
    }

    static bool HandleDebugGetLootRecipientCommand(ChatHandler* handler)
    {
        Creature* target = handler->getSelectedCreature();
        if (!target)
            return false;

        handler->PSendSysMessage("Loot recipient for creature {} (GUID {}, SpawnID {}) is {}",
            target->GetName(), target->GetGUID().ToString(), target->GetSpawnId(),
            target->hasLootRecipient() ? (target->GetLootRecipient() ? target->GetLootRecipient()->GetName() : "offline") : "no loot recipient");
        return true;
    }

    static bool HandleDebugSendQuestInvalidMsgCommand(ChatHandler* handler, QuestFailedReason msg)
    {
        handler->GetPlayer()->SendCanTakeQuestResponse(msg);
        return true;
    }

    static bool HandleDebugGetItemStateCommand(ChatHandler* handler, std::string itemState)
    {
        ItemUpdateState state = ITEM_UNCHANGED;
        bool listQueue = false;
        bool checkAll = false;

        if (itemState == "unchanged")
            state = ITEM_UNCHANGED;
        else if (itemState == "changed")
            state = ITEM_CHANGED;
        else if (itemState == "new")
            state = ITEM_NEW;
        else if (itemState == "removed")
            state = ITEM_REMOVED;
        else if (itemState == "queue")
            listQueue = true;
        else if (itemState == "check_all")
            checkAll = true;
        else
            return false;

        Player* player = handler->getSelectedPlayer();
        if (!player)
            player = handler->GetPlayer();

        if (!listQueue && !checkAll)
        {
            itemState = "The player has the following " + itemState + " items: ";
            handler->SendSysMessage(itemState.c_str());
            for (uint8 i = PLAYER_SLOT_START; i < PLAYER_SLOT_END; ++i)
            {
                if (i >= BUYBACK_SLOT_START && i < BUYBACK_SLOT_END)
                    continue;

                if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                {
                    if (Bag* bag = item->ToBag())
                    {
                        for (uint8 j = 0; j < bag->GetBagSize(); ++j)
                            if (Item* item2 = bag->GetItemByPos(j))
                                if (item2->GetState() == state)
                                    handler->PSendSysMessage("bag: 255 slot: {} {} owner: {}", item2->GetSlot(), item2->GetGUID().ToString(), item2->GetOwnerGUID().ToString());
                    }
                    else if (item->GetState() == state)
                        handler->PSendSysMessage("bag: 255 slot: {} {} owner: {}", item->GetSlot(), item->GetGUID().ToString(), item->GetOwnerGUID().ToString());
                }
            }
        }

        if (listQueue)
        {
            auto const& updateQueue = player->GetItemUpdateQueue();

            for (auto const& item : updateQueue)
            {
                Bag* container = item->GetContainer();
                uint8 bagSlot = container ? container->GetSlot() : uint8(INVENTORY_SLOT_BAG_0);

                std::string st;
                switch (item->GetState())
                {
                case ITEM_UNCHANGED:
                    st = "unchanged";
                    break;
                case ITEM_CHANGED:
                    st = "changed";
                    break;
                case ITEM_NEW:
                    st = "new";
                    break;
                case ITEM_REMOVED:
                    st = "removed";
                    break;
                }

                handler->PSendSysMessage("bag: {} slot: {} guid: {} - state: {}", bagSlot, item->GetSlot(), item->GetGUID().ToString(), st);
            }

            if (updateQueue.empty())
                handler->PSendSysMessage("The player's updatequeue is empty");
        }

        if (checkAll)
        {
            bool error = false;
            auto const& updateQueue = player->GetItemUpdateQueue();
            for (uint8 i = PLAYER_SLOT_START; i < PLAYER_SLOT_END; ++i)
            {
                if (i >= BUYBACK_SLOT_START && i < BUYBACK_SLOT_END)
                    continue;

                Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
                if (!item)
                    continue;

                if (item->GetSlot() != i)
                {
                    handler->PSendSysMessage("Item with slot {} and guid {} has an incorrect slot value: {}", i, item->GetGUID().ToString(), item->GetSlot());
                    error = true;
                    continue;
                }

                if (item->GetOwnerGUID() != player->GetGUID())
                {
                    handler->PSendSysMessage("The item with slot {} {} does have non-matching owner guid {} and {}!", item->GetSlot(), item->GetGUID().ToString(), item->GetOwnerGUID().ToString(), player->GetGUID().ToString());
                    error = true;
                    continue;
                }

                if (Bag* container = item->GetContainer())
                {
                    handler->PSendSysMessage("The item with slot {} {} has a container (slot: {}, {}) but shouldn't!", item->GetSlot(), item->GetGUID().ToString(), container->GetSlot(), container->GetGUID().ToString());
                    error = true;
                    continue;
                }

                if (item->IsInUpdateQueue())
                {
                    uint16 qp = item->GetQueuePos();
                    if (qp > updateQueue.size())
                    {
                        handler->PSendSysMessage("The item with slot {} and guid {} has its queuepos ({}) larger than the update queue size! ", item->GetSlot(), item->GetGUID().ToString(), qp);
                        error = true;
                        continue;
                    }

                    if (!updateQueue[qp])
                    {
                        handler->PSendSysMessage("The item with slot {} and guid {} has its queuepos ({}) pointing to NULL in the queue!", item->GetSlot(), item->GetGUID().ToString(), qp);
                        error = true;
                        continue;
                    }

                    if (updateQueue[qp] != item)
                    {
                        handler->PSendSysMessage("The item with slot {} and guid {} has a queuepos ({}) that points to another item in the queue (bag: {}, slot: {}, guid: {})", item->GetSlot(), item->GetGUID().ToString(), qp, updateQueue[qp]->GetBagSlot(), updateQueue[qp]->GetSlot(), updateQueue[qp]->GetGUID().ToString());
                        error = true;
                        continue;
                    }
                }
                else if (item->GetState() != ITEM_UNCHANGED)
                {
                    handler->PSendSysMessage("The item with slot {} and guid {} is not in queue but should be (state: {})!", item->GetSlot(), item->GetGUID().ToString(), item->GetState());
                    error = true;
                    continue;
                }

                if (Bag* bag = item->ToBag())
                {
                    for (uint8 j = 0; j < bag->GetBagSize(); ++j)
                    {
                        Item* item2 = bag->GetItemByPos(j);
                        if (!item2)
                            continue;

                        if (item2->GetSlot() != j)
                        {
                            handler->PSendSysMessage("The item in bag {} and slot {} (guid: {}) has an incorrect slot value: {}", bag->GetSlot(), j, item2->GetGUID().ToString(), item2->GetSlot());
                            error = true;
                            continue;
                        }

                        if (item2->GetOwnerGUID() != player->GetGUID())
                        {
                            handler->PSendSysMessage("The item in bag {} at slot {} and {}, the owner ({}) and the player ({}) don't match!", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), item2->GetOwnerGUID().ToString(), player->GetGUID().ToString());
                            error = true;
                            continue;
                        }

                        Bag* container = item2->GetContainer();
                        if (!container)
                        {
                            handler->PSendSysMessage("The item in bag {} at slot {} {} has no container!", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString());
                            error = true;
                            continue;
                        }

                        if (container != bag)
                        {
                            handler->PSendSysMessage("The item in bag {} at slot {} {} has a different container(slot {} {})!", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), container->GetSlot(), container->GetGUID().ToString());
                            error = true;
                            continue;
                        }

                        if (item2->IsInUpdateQueue())
                        {
                            uint16 qp = item2->GetQueuePos();
                            if (qp > updateQueue.size())
                            {
                                handler->PSendSysMessage("The item in bag {} at slot {} having guid {} has a queuepos ({}) larger than the update queue size! ", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), qp);
                                error = true;
                                continue;
                            }

                            if (!updateQueue[qp])
                            {
                                handler->PSendSysMessage("The item in bag {} at slot {} having guid {} has a queuepos ({}) that points to NULL in the queue!", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), qp);
                                error = true;
                                continue;
                            }

                            if (updateQueue[qp] != item2)
                            {
                                handler->PSendSysMessage("The item in bag {} at slot {} having guid {} has a queuepos ({}) that points to another item in the queue (bag: {}, slot: {}, guid: {})", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), qp, updateQueue[qp]->GetBagSlot(), updateQueue[qp]->GetSlot(), updateQueue[qp]->GetGUID().ToString());
                                error = true;
                                continue;
                            }
                        }
                        else if (item2->GetState() != ITEM_UNCHANGED)
                        {
                            handler->PSendSysMessage("The item in bag {} at slot {} having guid {} is not in queue but should be (state: {})!", bag->GetSlot(), item2->GetSlot(), item2->GetGUID().ToString(), item2->GetState());
                            error = true;
                            continue;
                        }
                    }
                }
            }

            uint32 index = 0;

            for (auto const& item : updateQueue)
            {
                index++;

                if (item->GetOwnerGUID() != player->GetGUID())
                {
                    handler->SendSysMessage(Acore::StringFormat("queue({}): For the item {}, the owner ({}) and the player ({}) don't match!", index, item->GetGUID().ToString(), item->GetOwnerGUID().ToString(), player->GetGUID().ToString()));
                    error = true;
                    continue;
                }

                if (item->GetQueuePos() != index)
                {
                    handler->SendSysMessage(Acore::StringFormat("queue({}): For the item {}, the queuepos doesn't match it's position in the queue!", index, item->GetGUID().ToString()));
                    error = true;
                    continue;
                }

                if (item->GetState() == ITEM_REMOVED)
                    continue;

                Item* test = player->GetItemByPos(item->GetBagSlot(), item->GetSlot());

                if (!test)
                {
                    handler->SendSysMessage(Acore::StringFormat("queue({}): The bag({}) and slot({}) values for {} are incorrect, the player doesn't have any item at that position!", index, item->GetBagSlot(), item->GetSlot(), item->GetGUID().ToString()));
                    error = true;
                    continue;
                }

                if (test != item)
                {
                    handler->SendSysMessage(Acore::StringFormat("queue({}): The bag({}) and slot({}) values for the {} are incorrect, {} is there instead!", index, item->GetBagSlot(), item->GetSlot(), item->GetGUID().ToString(), test->GetGUID().ToString()));
                    error = true;
                    continue;
                }
            }

            if (!error)
                handler->SendSysMessage("All OK!");
        }

        return true;
    }

    static bool HandleDebugDungeonFinderCommand(ChatHandler* /*handler*/)
    {
        sLFGMgr->ToggleTesting();
        return true;
    }

    static bool HandleDebugBattlegroundCommand(ChatHandler* /*handler*/)
    {
        sBattlegroundMgr->ToggleTesting();
        return true;
    }

    static bool HandleDebugCooldownCommand(ChatHandler* handler, uint32 spell_id, uint32 end_time, Optional<uint32> item_id)
    {
        Player* player = handler->GetPlayer();

        if (!player || !spell_id || !end_time)
            return false;

        if (!sSpellMgr->GetSpellInfo(spell_id))
            return false;

        if (!item_id)
            item_id = 0;
        else if (!sItemStore.LookupEntry(*item_id))
            return false;

        if (end_time < player->GetSpellCooldownDelay(spell_id))
            player->RemoveSpellCooldown(spell_id, true);

        player->AddSpellCooldown(spell_id, *item_id, end_time, true, false);

        WorldPacket data;
        player->BuildCooldownPacket(data, SPELL_COOLDOWN_FLAG_NONE, spell_id, end_time);
        player->SendDirectMessage(&data);

        return true;
    }

    static bool HandleDebugArenaCommand(ChatHandler* /*handler*/)
    {
        sBattlegroundMgr->ToggleArenaTesting();
        return true;
    }

    static bool HandleDebugThreatListCommand(ChatHandler* handler)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
            target = handler->GetPlayer();

        ThreatManager& mgr = target->GetThreatMgr();
        if (!target->IsAlive())
        {
            handler->PSendSysMessage("{} ({}) is not alive.{}", target->GetName(), target->GetGUID().ToString(), target->IsEngaged() ? " (It is, however, engaged. Huh?)" : "");
            return true;
        }

        uint32 count = 0;
        auto const& threatenedByMe = target->GetThreatMgr().GetThreatenedByMeList();
        if (threatenedByMe.empty())
            handler->PSendSysMessage("{} ({}) does not threaten any units.", target->GetName(), target->GetGUID().ToString());
        else
        {
            handler->PSendSysMessage("List of units threatened by {} ({})", target->GetName(), target->GetGUID().ToString());
            for (auto const& pair : threatenedByMe)
            {
                Unit* unit = pair.second->GetOwner();
                handler->PSendSysMessage("   {}.   {}   ({}, SpawnID {})  - threat {}", ++count, unit->GetName(), unit->GetGUID().ToString(), unit->IsCreature() ? unit->ToCreature()->GetSpawnId() : 0, pair.second->GetThreat());
            }
            handler->SendSysMessage("End of threatened-by-me list.");
        }

        if (mgr.CanHaveThreatList())
        {
            if (!mgr.IsThreatListEmpty(true))
            {
                if (target->IsEngaged())
                    handler->PSendSysMessage("Threat list of {} ({}, SpawnID {}):", target->GetName(), target->GetGUID().ToString(), target->IsCreature() ? target->ToCreature()->GetSpawnId() : 0);
                else
                    handler->PSendSysMessage("{} ({}, SpawnID {}) is not engaged, but still has a threat list? Well, here it is:", target->GetName(), target->GetGUID().ToString(), target->IsCreature() ? target->ToCreature()->GetSpawnId() : 0);

                count = 0;
                Unit* fixateVictim = mgr.GetFixateTarget();
                for (ThreatReference const* ref : mgr.GetSortedThreatList())
                {
                    Unit* unit = ref->GetVictim();
                    char const* onlineStr;
                    switch (ref->GetOnlineState())
                    {
                        case ThreatReference::ONLINE_STATE_SUPPRESSED:
                            onlineStr = " [SUPPRESSED]";
                            break;
                        case ThreatReference::ONLINE_STATE_OFFLINE:
                            onlineStr = " [OFFLINE]";
                            break;
                        default:
                            onlineStr = "";
                    }
                    char const* tauntStr;
                    if (unit == fixateVictim)
                        tauntStr = " [FIXATE]";
                    else
                        switch (ref->GetTauntState())
                        {
                            case ThreatReference::TAUNT_STATE_TAUNT:
                                tauntStr = " [TAUNT]";
                                break;
                            case ThreatReference::TAUNT_STATE_DETAUNT:
                                tauntStr = " [DETAUNT]";
                                break;
                            default:
                                tauntStr = "";
                        }
                    handler->PSendSysMessage("   {}.   {}   ({})  - threat {}{}{}", ++count, unit->GetName(), unit->GetGUID().ToString(), ref->GetThreat(), tauntStr, onlineStr);
                }
                handler->SendSysMessage("End of threat list.");
            }
            else if (!target->IsEngaged())
                handler->PSendSysMessage("{} ({}, SpawnID {}) is not currently engaged.", target->GetName(), target->GetGUID().ToString(), target->IsCreature() ? target->ToCreature()->GetSpawnId() : 0);
            else
                handler->PSendSysMessage("{} ({}, SpawnID {}) seems to be engaged, but does not have a threat list??", target->GetName(), target->GetGUID().ToString(), target->IsCreature() ? target->ToCreature()->GetSpawnId() : 0);
        }
        else if (target->IsEngaged())
            handler->PSendSysMessage("{} ({}) is currently engaged. (This unit cannot have a threat list.)", target->GetName(), target->GetGUID().ToString());
        else
            handler->PSendSysMessage("{} ({}) is not currently engaged. (This unit cannot have a threat list.)", target->GetName(), target->GetGUID().ToString());

        return true;
    }

    static bool HandleDebugThreatInfoCommand(ChatHandler* handler)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
        {
            handler->SendSysMessage(LANG_SELECT_CHAR_OR_CREATURE);
            handler->SetSentErrorMessage(true);
            return false;
        }

        handler->PSendSysMessage("Threat info for {} ({}):", target->GetName(), target->GetGUID().ToString());

        ThreatManager const& mgr = target->GetThreatMgr();

        // _singleSchoolModifiers
        {
            auto& mods = mgr._singleSchoolModifiers;
            handler->SendSysMessage(" - Single-school threat modifiers:");
            handler->PSendSysMessage(" |-- Physical: {:.2f}%", mods[SPELL_SCHOOL_NORMAL] * 100.0f);
            handler->PSendSysMessage(" |-- Holy    : {:.2f}%", mods[SPELL_SCHOOL_HOLY] * 100.0f);
            handler->PSendSysMessage(" |-- Fire    : {:.2f}%", mods[SPELL_SCHOOL_FIRE] * 100.0f);
            handler->PSendSysMessage(" |-- Nature  : {:.2f}%", mods[SPELL_SCHOOL_NATURE] * 100.0f);
            handler->PSendSysMessage(" |-- Frost   : {:.2f}%", mods[SPELL_SCHOOL_FROST] * 100.0f);
            handler->PSendSysMessage(" |-- Shadow  : {:.2f}%", mods[SPELL_SCHOOL_SHADOW] * 100.0f);
            handler->PSendSysMessage(" |-- Arcane  : {:.2f}%", mods[SPELL_SCHOOL_ARCANE] * 100.0f);
        }

        // _multiSchoolModifiers
        {
            auto& mods = mgr._multiSchoolModifiers;
            handler->PSendSysMessage(" - Multi-school threat modifiers ({} entries):", mods.size());
            for (auto const& pair : mods)
                handler->PSendSysMessage(" |-- Mask 0x{:x}: {:.2f}%", uint32(pair.first), pair.second * 100.0f);
        }

        // _redirectInfo
        {
            auto const& redirectInfo = mgr._redirectInfo;
            if (redirectInfo.empty())
                handler->SendSysMessage(" - No redirects being applied");
            else
            {
                handler->PSendSysMessage(" - {:02} redirects being applied:", redirectInfo.size());
                for (auto const& pair : redirectInfo)
                {
                    Unit* unit = ObjectAccessor::GetUnit(*target, pair.first);
                    handler->PSendSysMessage(" |-- {:02}% to {}", pair.second, unit ? unit->GetName() : pair.first.ToString());
                }
            }
        }

        // _redirectRegistry
        {
            auto const& redirectRegistry = mgr._redirectRegistry;
            if (redirectRegistry.empty())
                handler->SendSysMessage(" - No redirects are registered");
            else
            {
                handler->PSendSysMessage(" - {:02} spells may have redirects registered", redirectRegistry.size());
                for (auto const& outerPair : redirectRegistry)
                {
                    SpellInfo const* const spell = sSpellMgr->GetSpellInfo(outerPair.first);
                    handler->PSendSysMessage(" |-- #{:06} {} ({} entries):", outerPair.first, spell ? spell->SpellName[0] : "<unknown>", outerPair.second.size());
                    for (auto const& innerPair : outerPair.second)
                    {
                        Unit* unit = ObjectAccessor::GetUnit(*target, innerPair.first);
                        handler->PSendSysMessage("   |-- {:02}% to {}", innerPair.second, unit ? unit->GetName() : innerPair.first.ToString());
                    }
                }
            }
        }

        return true;
    }

    static bool HandleDebugCombatListCommand(ChatHandler* handler)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
            target = handler->GetPlayer();

        handler->PSendSysMessage("Combat refs: (Combat state: {} | Manager state: {})", target->IsInCombat(), target->GetCombatManager().HasCombat());
        for (auto const& ref : target->GetCombatManager().GetPvPCombatRefs())
        {
            Unit* unit = ref.second->GetOther(target);
            handler->PSendSysMessage("[PvP] {} (SpawnID {})", unit->GetName(), unit->IsCreature() ? unit->ToCreature()->GetSpawnId() : 0);
        }
        for (auto const& ref : target->GetCombatManager().GetPvECombatRefs())
        {
            Unit* unit = ref.second->GetOther(target);
            handler->PSendSysMessage("[PvE] {} (SpawnID {})", unit->GetName(), unit->IsCreature() ? unit->ToCreature()->GetSpawnId() : 0);
        }
        return true;
    }

    static bool HandleDebugHostileRefListCommand(ChatHandler* handler)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
            target = handler->GetSession()->GetPlayer();

        uint32 count = 0;

        handler->PSendSysMessage("Threatened by me list of {} ({})", target->GetName(), target->GetGUID().ToString());

        for (auto const& pair : target->GetThreatMgr().GetThreatenedByMeList())
        {
            ThreatReference const* ref = pair.second;
            Creature* owner = ref->GetOwner();
            if (owner)
            {
                std::string stateStr = "";
                if (ref->IsOffline())
                    stateStr = "[offline] ";
                else if (ref->IsSuppressed())
                    stateStr = "[suppressed] ";

                handler->PSendSysMessage("   {}.   {}{}   ({})  - threat {}", ++count, stateStr,
                    owner->GetName(), owner->GetGUID().ToString(), ref->GetThreat());
            }
            else
            {
                handler->PSendSysMessage("   {}.   No Owner  - threat {}", ++count, ref->GetThreat());
            }
        }

        handler->SendSysMessage("End of threatened by me list.");

        // Also show combat refs that may not appear in the threat list
        // (e.g. creatures without threat lists like triggers/environmental hazards)
        handler->PSendSysMessage("Combat refs (InCombat: {} | HasCombat: {})", target->IsInCombat(), target->GetCombatManager().HasCombat());
        for (auto const& ref : target->GetCombatManager().GetPvECombatRefs())
        {
            Unit* unit = ref.second->GetOther(target);
            handler->PSendSysMessage("   [PvE] {} ({}) Entry: {}", unit->GetName(), unit->GetGUID().ToString(),
                unit->IsCreature() ? unit->ToCreature()->GetEntry() : 0);
        }
        for (auto const& ref : target->GetCombatManager().GetPvPCombatRefs())
        {
            Unit* unit = ref.second->GetOther(target);
            handler->PSendSysMessage("   [PvP] {} ({})", unit->GetName(), unit->GetGUID().ToString());
        }

        return true;
    }

    static bool HandleDebugSetVehicleIdCommand(ChatHandler* handler, uint32 id)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target || target->IsVehicle())
            return false;

        //target->SetVehicleId(id);
        handler->PSendSysMessage("Vehicle id set to {}", id);
        return true;
    }

    static bool HandleDebugEnterVehicleCommand(ChatHandler* handler, uint32 entry, Optional<int8> seatId)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target || !target->IsVehicle())
            return false;

        if (!seatId)
            seatId = -1;

        if (!entry)
            handler->GetPlayer()->EnterVehicle(target, *seatId);
        else
        {
            Creature* passenger = nullptr;
            Acore::AllCreaturesOfEntryInRange check(handler->GetPlayer(), entry, 20.0f);
            Acore::CreatureSearcher<Acore::AllCreaturesOfEntryInRange> searcher(handler->GetPlayer(), passenger, check);
            Cell::VisitObjects(handler->GetPlayer(), searcher, 30.0f);

            if (!passenger || passenger == target)
                return false;

            passenger->EnterVehicle(target, *seatId);
        }

        handler->PSendSysMessage("Unit {} entered vehicle {:d}", entry, *seatId);
        return true;
    }

    static bool HandleDebugSpawnVehicleCommand(ChatHandler* handler, uint32 entry, Optional<uint32> id)
    {
        float x, y, z, o = handler->GetPlayer()->GetOrientation();
        handler->GetPlayer()->GetClosePoint(x, y, z, handler->GetPlayer()->GetCombatReach());

        if (!id)
            return handler->GetPlayer()->SummonCreature(entry, x, y, z, o) != nullptr;

        CreatureTemplate const* ci = sObjectMgr->GetCreatureTemplate(entry);

        if (!ci)
            return false;

        VehicleEntry const* ve = sVehicleStore.LookupEntry(*id);

        if (!ve)
            return false;

        Creature* v = new Creature();

        Map* map = handler->GetPlayer()->GetMap();

        if (!v->Create(map->GenerateLowGuid<HighGuid::Vehicle>(), map, handler->GetSession()->GetPlayer()->GetPhaseMask(), entry, *id, x, y, z, o))
        {
            delete v;
            return false;
        }

        map->AddToMap(v->ToCreature());

        return true;
    }

    static bool HandleDebugSendLargePacketCommand(ChatHandler* handler)
    {
        std::ostringstream ss;

        while (ss.str().size() < 128000)
            ss << "This is a dummy string to push the packet's size beyond 128000 bytes. ";

        handler->SendSysMessage(ss.str().c_str());
        return true;
    }

    static bool HandleDebugSendSetPhaseShiftCommand(ChatHandler* handler, uint32 phaseShift)
    {
        handler->GetSession()->SendSetPhaseShift(phaseShift);
        return true;
    }

    static bool HandleDebugGetItemValueCommand(ChatHandler* handler, ObjectGuid::LowType guid, uint32 index)
    {
        Item* i = handler->GetPlayer()->GetItemByGuid(ObjectGuid(HighGuid::Item, 0, guid));

        if (!i)
            return false;

        if (index >= i->GetValuesCount())
            return false;

        uint32 value = i->GetUInt32Value(index);

        handler->PSendSysMessage("Item {}: value at {} is {}", guid, index, value);

        return true;
    }

    static bool HandleDebugSetItemValueCommand(ChatHandler* handler, ObjectGuid::LowType guid, uint32 index, uint32 value)
    {
        Item* i = handler->GetPlayer()->GetItemByGuid(ObjectGuid(HighGuid::Item, 0, guid));

        if (!i)
            return false;

        if (index >= i->GetValuesCount())
            return false;

        i->SetUInt32Value(index, value);

        return true;
    }

    static bool HandleDebugItemExpireCommand(ChatHandler* handler, ObjectGuid::LowType guid)
    {
        Item* i = handler->GetPlayer()->GetItemByGuid(ObjectGuid(HighGuid::Item, guid));

        if (!i)
            return false;

        handler->GetPlayer()->DestroyItem(i->GetBagSlot(), i->GetSlot(), true);
        sScriptMgr->OnItemExpire(handler->GetPlayer(), i->GetTemplate());

        return true;
    }

    // Play emote animation
    static bool HandleDebugAnimCommand(ChatHandler* handler, Emote emote)
    {
        if (Unit* unit = handler->getSelectedUnit())
            unit->HandleEmoteCommand(emote);

        handler->PSendSysMessage("Playing emote {}", EnumUtils::ToConstant(emote));

        return true;
    }

    static bool HandleDebugLoSCommand(ChatHandler* handler)
    {
        if (Unit* unit = handler->getSelectedUnit())
        {
            Player* player = handler->GetSession()->GetPlayer();
            handler->PSendSysMessage("Checking LoS {} -> {}:", player->GetName(), unit->GetName());
            handler->PSendSysMessage("    VMAP LoS: {}", player->IsWithinLOSInMap(unit, VMAP::ModelIgnoreFlags::Nothing, LINEOFSIGHT_CHECK_VMAP) ? "clear" : "obstructed");
            handler->PSendSysMessage("    GObj LoS: {}", player->IsWithinLOSInMap(unit, VMAP::ModelIgnoreFlags::Nothing, LINEOFSIGHT_CHECK_GOBJECT_ALL) ? "clear" : "obstructed");
            handler->PSendSysMessage("{} is {}in line of sight of {}.", unit->GetName(), (player->IsWithinLOSInMap(unit) ? "" : "not "), player->GetName());
            return true;
        }

        return false;
    }

    static bool HandleDebugSetAuraStateCommand(ChatHandler* handler, Optional<AuraStateType> state, bool apply)
    {
        Unit* unit = handler->getSelectedUnit();
        if (!unit)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        if (!state)
        {
            // reset all states
            for (AuraStateType s : EnumUtils::Iterate<AuraStateType>())
                unit->ModifyAuraState(s, false);
            return true;
        }

        unit->ModifyAuraState(*state, apply);
        return true;
    }

    static bool HandleDebugSetValueCommand(ChatHandler* handler, uint32 index, Variant<uint32, float> value)
    {
        WorldObject* target = handler->getSelectedObject();
        if (!target)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        if (index >= target->GetValuesCount())
        {
            handler->PSendSysMessage(LANG_TOO_BIG_INDEX, index, target->GetGUID().ToString(), target->GetValuesCount());
            return false;
        }

        if (value.holds_alternative<uint32>())
        {
            target->SetUInt32Value(index, value.get<uint32>());
            handler->PSendSysMessage(LANG_SET_UINT_FIELD, target->GetGUID().ToString(), uint32(index), uint32(value));
        }
        else if (value.holds_alternative<float>())
        {
            target->SetFloatValue(index, value.get<float>());
            handler->PSendSysMessage(LANG_SET_FLOAT_FIELD, target->GetGUID().ToString(), static_cast<float>(index), uint32(value));
        }

        return true;
    }

    static bool HandleDebugGetValueCommand(ChatHandler* handler, uint32 index, bool isInt)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        ObjectGuid guid = target->GetGUID();

        if (index >= target->GetValuesCount())
        {
            handler->PSendSysMessage(LANG_TOO_BIG_INDEX, index, guid.ToString(), target->GetValuesCount());
            return false;
        }

        if (isInt)
        {
            uint32 value = target->GetUInt32Value(index);
            handler->PSendSysMessage(LANG_GET_UINT_FIELD, guid.ToString(), index, value);
        }
        else
        {
            float value = target->GetFloatValue(index);
            handler->PSendSysMessage(LANG_GET_FLOAT_FIELD, guid.ToString(), index, value);
        }

        return true;
    }

    static bool HandleDebugMod32ValueCommand(ChatHandler* handler, uint32 index, uint32 value)
    {
        if (index >= handler->GetPlayer()->GetValuesCount())
        {
            handler->PSendSysMessage(LANG_TOO_BIG_INDEX, index, handler->GetPlayer()->GetGUID().ToString(), handler->GetPlayer()->GetValuesCount());
            return false;
        }

        uint32 currentValue = handler->GetPlayer()->GetUInt32Value(index);

        currentValue += value;
        handler->GetPlayer()->SetUInt32Value(index, currentValue);

        handler->PSendSysMessage(LANG_CHANGE_32BIT_FIELD, index, currentValue);

        return true;
    }

    static bool HandleDebugUpdateCommand(ChatHandler* handler, uint32 index, Optional<uint32> value)
    {
        Unit* unit = handler->getSelectedUnit();
        if (!unit)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        if (!index)
            return true;

        // check index
        if (unit->IsPlayer())
        {
            if (index >= PLAYER_END)
                return true;
        }
        else if (index >= UNIT_END)
            return true;

        if (!value)
        {
            value = unit->GetUInt32Value(index);

            handler->PSendSysMessage(LANG_UPDATE, unit->GetGUID().ToString(), index, *value);
            return true;
        }

        unit->SetUInt32Value(index, *value);

        handler->PSendSysMessage(LANG_UPDATE_CHANGE, unit->GetGUID().ToString(), index, *value);
        return true;
    }

    static bool HandleDebugSet32BitCommand(ChatHandler* handler, uint32 index, uint8 bit)
    {
        WorldObject* target = handler->getSelectedObject();
        if (!target)
        {
            handler->SendErrorMessage(LANG_SELECT_CHAR_OR_CREATURE);
            return false;
        }

        if (bit > 32) // uint32 = 32 bits
            return false;

        uint32 value = bit ? 1 << (bit - 1) : 0;
        target->SetUInt32Value(index, value);

        handler->PSendSysMessage(LANG_SET_32BIT_FIELD, index, value);
        return true;
    }

    static bool HandleDebugMoveflagsCommand(ChatHandler* handler, Optional<uint32> moveFlags, Optional<uint32> moveFlagsExtra)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
            target = handler->GetPlayer();

        if (!moveFlags)
        {
            //! Display case
            handler->PSendSysMessage(LANG_MOVEFLAGS_GET, target->GetUnitMovementFlags(), target->GetExtraUnitMovementFlags());
        }
        else
        {
            static uint32 const FlagsWithHandlers = MOVEMENTFLAG_MASK_HAS_PLAYER_STATUS_OPCODE |
                MOVEMENTFLAG_WALKING | MOVEMENTFLAG_SWIMMING |
                MOVEMENTFLAG_SPLINE_ENABLED;

            bool unhandledFlag = ((*moveFlags ^ target->GetUnitMovementFlags()) & ~FlagsWithHandlers) != 0;

            target->SetWalk((*moveFlags & MOVEMENTFLAG_WALKING) != 0);
            target->SetDisableGravity((*moveFlags & MOVEMENTFLAG_DISABLE_GRAVITY) != 0);
            target->SetSwim((*moveFlags & MOVEMENTFLAG_SWIMMING) != 0);
            target->SetCanFly((*moveFlags & MOVEMENTFLAG_CAN_FLY) != 0);
            target->SetWaterWalking((*moveFlags & MOVEMENTFLAG_WATERWALKING) != 0);
            target->SetFeatherFall((*moveFlags & MOVEMENTFLAG_FALLING_SLOW) != 0);
            target->SetHover((*moveFlags & MOVEMENTFLAG_HOVER) != 0);

            if (*moveFlags & (MOVEMENTFLAG_DISABLE_GRAVITY | MOVEMENTFLAG_CAN_FLY))
                *moveFlags &= ~MOVEMENTFLAG_FALLING;

            if (*moveFlags & MOVEMENTFLAG_ROOT)
            {
                target->SetControlled(true, UNIT_STATE_ROOT);
                *moveFlags &= ~MOVEMENTFLAG_MASK_MOVING;
            }

            if (target->HasUnitMovementFlag(MOVEMENTFLAG_SPLINE_ENABLED) && !(*moveFlags & MOVEMENTFLAG_SPLINE_ENABLED))
                target->StopMoving();

            if (unhandledFlag)
                target->SetUnitMovementFlags(*moveFlags);

            if (moveFlagsExtra)
            {
                target->SetExtraUnitMovementFlags(*moveFlagsExtra);
            }

            if (moveFlagsExtra || unhandledFlag)
                target->SendMovementFlagUpdate();

            handler->PSendSysMessage(LANG_MOVEFLAGS_SET, target->GetUnitMovementFlags(), target->GetExtraUnitMovementFlags());
        }

        return true;
    }

    static bool HandleDebugUnitStateCommand(ChatHandler* handler, uint32 unitState)
    {
        Unit* target = handler->getSelectedUnit();
        if (!target)
            target = handler->GetSession()->GetPlayer();

        target->ClearUnitState(target->GetUnitState());
        target->AddUnitState(unitState);

        return true;
    }

    static bool HandleWPGPSCommand(ChatHandler* handler, Optional<std::string> type)
    {
        Player* player = handler->GetSession()->GetPlayer();

        if (!type)
        {
            // waypoint_data - id, point, X, Y, Z, O, delay, move_type, action, action_chance, wpguid
            LOG_INFO("sql.dev", "(@PATH, XX, {:.3f}, {:.3f}, {:.5f}, {:.5f}, 0, 0, 0, 100, 0),", player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetOrientation());
        }

        if (type == "sai")
        {
            // waypoint (SAI) - entry, pointid, X, Y, Z, O, delay
            LOG_INFO("sql.dev", "(@PATH, XX, {:.3f}, {:.3f}, {:.5f}, {:.5f}, 0),", player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(), player->GetOrientation());
        }

        handler->PSendSysMessage("Waypoint SQL written to SQL Developer log");
        return true;
    }

    static bool HandleDebugObjectCountCommand(ChatHandler* handler, Optional<uint32> mapId)
    {
        if (mapId)
        {
            sMapMgr->DoForAllMapsWithMapId(mapId.value(),
               [handler](Map* map) -> void
                {
                   HandleDebugObjectCountMap(handler, map);
                }
            );
        }
        else
        {
            sMapMgr->DoForAllMaps(
                [handler](Map* map) -> void
                {
                    HandleDebugObjectCountMap(handler, map);
                }
            );
        }

        return true;
    }

    class CreatureCountWorker
    {
    public:
        CreatureCountWorker() { }

        void Visit(std::unordered_map<ObjectGuid, Creature*>& creatureMap)
        {
            for (auto const& p : creatureMap)
            {
                uint32& count = creatureIds[p.second->GetEntry()];
                ++count;
            }
        }

        template<class T>
        void Visit(std::unordered_map<ObjectGuid, T*>&) { }

        std::vector<std::pair<uint32, uint32>> GetTopCreatureCount(uint32 count)
        {
            auto comp = [](std::pair<uint32, uint32> const& a, std::pair<uint32, uint32> const& b)
            {
                return a.second > b.second;
            };
            std::set<std::pair<uint32, uint32>, decltype(comp)> set(creatureIds.begin(), creatureIds.end(), comp);

            count = std::min(count, uint32(set.size()));
            std::vector<std::pair<uint32, uint32>> result(count);
            std::copy_n(set.begin(), count, result.begin());

            return result;
        }

    private:
        std::unordered_map<uint32, uint32> creatureIds;
    };

    static void HandleDebugObjectCountMap(ChatHandler* handler, Map* map)
    {
        handler->PSendSysMessage("Map Id: {} Name: '{}' Instance Id: {} Creatures: {} GameObjects: {} Update Objects: {}",
                map->GetId(), map->GetMapName(), map->GetInstanceId(),
                uint64(map->GetObjectsStore().Size<Creature>()),
                uint64(map->GetObjectsStore().Size<GameObject>()),
                uint64(map->GetUpdatableObjectsCount()));

        CreatureCountWorker worker;
        TypeContainerVisitor<CreatureCountWorker, MapStoredObjectTypesContainer> visitor(worker);
        visitor.Visit(map->GetObjectsStore());

        handler->PSendSysMessage("Top Creatures count:");

        for (auto&& p : worker.GetTopCreatureCount(5))
            handler->PSendSysMessage("Entry: {} Count: {}", p.first, p.second);
    }

    static bool HandleDebugDummyCommand(ChatHandler* handler)
    {
        handler->SendSysMessage("This command does nothing right now. Edit your local core (cs_debug.cpp) to make it do whatever you need for testing.");
        return true;
    }

    static bool HandleDebugMapDataCommand(ChatHandler* handler)
    {
        Cell cell(handler->GetPlayer()->GetPositionX(), handler->GetPlayer()->GetPositionY());
        Map* map = handler->GetPlayer()->GetMap();

        handler->PSendSysMessage("GridX {} GridY {}", cell.GridX(), cell.GridY());
        handler->PSendSysMessage("CellX {} CellY {}", cell.CellX(), cell.CellY());
        handler->PSendSysMessage("Created Grids: {} / {}", map->GetCreatedGridsCount(), MAX_NUMBER_OF_GRIDS * MAX_NUMBER_OF_GRIDS);
        handler->PSendSysMessage("Loaded Grids: {} / {}", map->GetLoadedGridsCount(), MAX_NUMBER_OF_GRIDS * MAX_NUMBER_OF_GRIDS);
        handler->PSendSysMessage("Created Cells In Grid: {} / {}", map->GetCreatedCellsInGridCount(cell.GridX(), cell.GridY()), MAX_NUMBER_OF_CELLS * MAX_NUMBER_OF_CELLS);
        handler->PSendSysMessage("Created Cells In Map: {} / {}", map->GetCreatedCellsInMapCount(), TOTAL_NUMBER_OF_CELLS_PER_MAP * TOTAL_NUMBER_OF_CELLS_PER_MAP);
        return true;
    }

    static bool HandleDebugBoundaryCommand(ChatHandler* handler, Optional<uint32> durationArg, Optional<EXACT_SEQUENCE("fill")> fill, Optional<EXACT_SEQUENCE("z")> checkZ)
    {
        Player* player = handler->GetPlayer();
        if (!player)
            return false;

        Creature* target = handler->getSelectedCreature();
        if (!target || !target->IsAIEnabled)
            return false;

        uint32 duration = durationArg.value_or(5 * IN_MILLISECONDS);
        if (duration > 180 * IN_MILLISECONDS) // arbitrary upper limit
            duration = 180 * IN_MILLISECONDS;

        int32 errMsg = target->AI()->VisualizeBoundary(duration, player, fill.has_value(), checkZ.has_value());
        if (errMsg > 0)
            handler->PSendSysMessage(errMsg);

        return true;
    }

    static bool HandleDebugVisibilityDataCommand(ChatHandler* handler)
    {
        Player* player = handler->GetPlayer();
        if (!player)
            return false;

        std::array<uint32, NUM_CLIENT_OBJECT_TYPES> objectByTypeCount = {};

        ObjectVisibilityContainer const& objectVisibilityContainer = player->GetObjectVisibilityContainer();
        for (auto const& kvPair : *objectVisibilityContainer.GetVisibleWorldObjectsMap())
        {
            WorldObject const* obj = kvPair.second;
            ++objectByTypeCount[obj->GetTypeId()];
        }

        uint32 zoneWideVisibleObjectsInZone = 0;
        if (ZoneWideVisibleWorldObjectsSet const* farVisibleSet = player->GetMap()->GetZoneWideVisibleWorldObjectsForZone(player->GetZoneId()))
            zoneWideVisibleObjectsInZone = farVisibleSet->size();

        handler->PSendSysMessage("Visibility Range: {}", player->GetVisibilityRange());
        handler->PSendSysMessage("Visible Creatures: {}", objectByTypeCount[TYPEID_UNIT]);
        handler->PSendSysMessage("Visible Players: {}", objectByTypeCount[TYPEID_PLAYER]);
        handler->PSendSysMessage("Visible GameObjects: {}", objectByTypeCount[TYPEID_GAMEOBJECT]);
        handler->PSendSysMessage("Visible DynamicObjects: {}", objectByTypeCount[TYPEID_DYNAMICOBJECT]);
        handler->PSendSysMessage("Visible Corpses: {}", objectByTypeCount[TYPEID_CORPSE]);
        handler->PSendSysMessage("Players we are visible to: {}", objectVisibilityContainer.GetVisiblePlayersMap().size());
        handler->PSendSysMessage("Zone wide visible objects in zone: {}", zoneWideVisibleObjectsInZone);
        return true;
    }

    static bool HandleDebugZoneStatsCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);

        if (!playerTarget)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        Player* player = playerTarget->GetConnectedPlayer();

        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        uint32 zoneId = player->GetZoneId();
        AreaTableEntry const* zoneEntry = sAreaTableStore.LookupEntry(zoneId);
        handler->PSendSysMessage("Player count in zone {} ({}): {}.", zoneId, (zoneEntry ? zoneEntry->area_name[LOCALE_enUS] : "<unknown>"), player->GetMap()->GetPlayerCountInZone(zoneId));
        return true;
    }

    static std::string GetLootSourceName(std::string const& type, uint32 lootId)
    {
        if (type == "creature" || type == "skinning" || type == "pickpocketing")
        {
            if (CreatureTemplate const* ct = sObjectMgr->GetCreatureTemplate(lootId))
                return ct->Name;
        }
        else if (type == "gameobject")
        {
            if (GameObjectTemplate const* gt = sObjectMgr->GetGameObjectTemplate(lootId))
                return gt->name;
        }
        else if (type == "item" || type == "disenchant" || type == "prospecting" || type == "milling")
        {
            if (ItemTemplate const* it = sObjectMgr->GetItemTemplate(lootId))
                return it->Name1;
        }
        else if (type == "fishing")
        {
            if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(lootId))
                return area->area_name[LOCALE_enUS];
        }

        return "";
    }

    static char const* GetItemQualityName(uint32 quality)
    {
        static char const* const qualityNames[MAX_ITEM_QUALITY] =
        {
            "Poor", "Normal", "Uncommon", "Rare",
            "Epic", "Legendary", "Artifact", "Heirloom"
        };

        if (quality < MAX_ITEM_QUALITY)
            return qualityNames[quality];
        return "Unknown";
    }

    static void GenerateLoot(Loot& loot, LootTemplate const* tab,
        LootStore const& store, Player* player, std::string const& type, uint32 lootId)
    {
        loot.clear();
        loot.items.reserve(MAX_NR_LOOT_ITEMS);
        loot.quest_items.reserve(MAX_NR_QUEST_ITEMS);
        tab->Process(loot, store, LOOT_MODE_DEFAULT, player);

        if (type == "creature")
        {
            if (CreatureTemplate const* ct = sObjectMgr->GetCreatureTemplate(lootId))
                loot.generateMoneyLoot(ct->mingold, ct->maxgold);
        }
        else if (type == "gameobject")
        {
            if (GameObjectTemplateAddon const* addon = sObjectMgr->GetGameObjectTemplateAddon(lootId))
                loot.generateMoneyLoot(addon->mingold, addon->maxgold);
        }
        else if (type == "item")
        {
            if (ItemTemplate const* it = sObjectMgr->GetItemTemplate(lootId))
                loot.generateMoneyLoot(it->MinMoneyLoot, it->MaxMoneyLoot);
        }
    }

    static bool HandleDebugLootCommand(ChatHandler* handler, std::string type, uint32 lootId, Optional<uint32> count)
    {
        static std::unordered_map<std::string, LootStore*> const lootStoreMap =
        {
            { "creature",       &LootTemplates_Creature },
            { "gameobject",     &LootTemplates_Gameobject },
            { "fishing",        &LootTemplates_Fishing },
            { "item",           &LootTemplates_Item },
            { "pickpocketing",  &LootTemplates_Pickpocketing },
            { "skinning",       &LootTemplates_Skinning },
            { "disenchant",     &LootTemplates_Disenchant },
            { "prospecting",    &LootTemplates_Prospecting },
            { "milling",        &LootTemplates_Milling },
            { "spell",          &LootTemplates_Spell },
            { "reference",      &LootTemplates_Reference },
            { "mail",           &LootTemplates_Mail },
            { "player",         &LootTemplates_Player }
        };

        // Lowercase the type for case-insensitive matching
        std::transform(type.begin(), type.end(), type.begin(), ::tolower);

        auto itr = lootStoreMap.find(type);
        if (itr == lootStoreMap.end())
        {
            handler->SendErrorMessage(LANG_DEBUG_LOOT_INVALID_TYPE, type);
            return false;
        }

        LootStore const* store = itr->second;

        LootTemplate const* tab = store->GetLootFor(lootId);
        if (!tab)
        {
            handler->SendErrorMessage(LANG_DEBUG_LOOT_NO_TEMPLATE, type, lootId);
            return false;
        }

        uint32 iterations = std::min(count.value_or(1), uint32(100));
        if (iterations == 0)
            iterations = 1;

        Player* player = handler->GetPlayer();
        std::string sourceName = GetLootSourceName(type, lootId);

        // Single iteration - original behavior
        if (iterations == 1)
        {
            Loot loot;
            GenerateLoot(loot, tab, *store, player, type, lootId);

            handler->PSendSysMessage(LANG_DEBUG_LOOT_HEADER, type, sourceName, lootId);

            if (loot.items.empty() && loot.quest_items.empty() && loot.gold == 0)
            {
                handler->PSendSysMessage(LANG_DEBUG_LOOT_EMPTY);
                return true;
            }

            for (LootItem const& li : loot.items)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(li.itemid);
                std::string name = proto ? proto->Name1 : "Unknown";
                char const* qualityName = GetItemQualityName(proto ? proto->Quality : 0);
                handler->PSendSysMessage(LANG_DEBUG_LOOT_ITEM,
                    li.itemid, uint32(li.count), name, qualityName,
                    li.randomPropertyId, li.randomSuffix);
            }

            for (LootItem const& li : loot.quest_items)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(li.itemid);
                std::string name = proto ? proto->Name1 : "Unknown";
                char const* qualityName = GetItemQualityName(proto ? proto->Quality : 0);
                handler->PSendSysMessage(LANG_DEBUG_LOOT_ITEM_QUEST,
                    li.itemid, uint32(li.count), name, qualityName);
            }

            if (loot.gold > 0)
            {
                uint32 gold = loot.gold / 10000;
                uint32 silver = (loot.gold % 10000) / 100;
                uint32 copper = loot.gold % 100;
                handler->PSendSysMessage(LANG_DEBUG_LOOT_GOLD,
                    loot.gold, gold, silver, copper);
            }

            return true;
        }

        // Multi iteration - aggregate results
        struct ItemStats
        {
            uint32 totalCount = 0;
            uint32 timesDropped = 0;
            bool questItem = false;
        };

        std::map<uint32, ItemStats> itemStats;
        uint64 totalGold = 0;

        for (uint32 i = 0; i < iterations; ++i)
        {
            Loot loot;
            GenerateLoot(loot, tab, *store, player, type, lootId);

            std::set<uint32> seenThisRun;

            for (LootItem const& li : loot.items)
            {
                itemStats[li.itemid].totalCount += li.count;
                if (seenThisRun.insert(li.itemid).second)
                    itemStats[li.itemid].timesDropped++;
            }

            for (LootItem const& li : loot.quest_items)
            {
                itemStats[li.itemid].totalCount += li.count;
                itemStats[li.itemid].questItem = true;
                if (seenThisRun.insert(li.itemid).second)
                    itemStats[li.itemid].timesDropped++;
            }

            totalGold += loot.gold;
        }

        handler->PSendSysMessage(LANG_DEBUG_LOOT_HEADER_MULTI,
            type, sourceName, lootId, iterations);

        if (itemStats.empty() && totalGold == 0)
        {
            handler->PSendSysMessage(LANG_DEBUG_LOOT_EMPTY);
            return true;
        }

        for (auto const& [itemId, stats] : itemStats)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
            std::string name = proto ? proto->Name1 : "Unknown";
            char const* qualityName = GetItemQualityName(proto ? proto->Quality : 0);
            uint32 dropPct = (stats.timesDropped * 10000) / iterations;

            if (stats.questItem)
                handler->PSendSysMessage(LANG_DEBUG_LOOT_ITEM_QUEST_MULTI,
                    itemId, stats.totalCount, name, qualityName,
                    stats.timesDropped, iterations, dropPct / 100, dropPct % 100);
            else
                handler->PSendSysMessage(LANG_DEBUG_LOOT_ITEM_MULTI,
                    itemId, stats.totalCount, name, qualityName,
                    stats.timesDropped, iterations, dropPct / 100, dropPct % 100);
        }

        if (totalGold > 0)
        {
            uint32 avgGold = static_cast<uint32>(totalGold / iterations);
            uint32 gold = avgGold / 10000;
            uint32 silver = (avgGold % 10000) / 100;
            uint32 copper = avgGold % 100;
            handler->PSendSysMessage(LANG_DEBUG_LOOT_GOLD_MULTI,
                avgGold, gold, silver, copper, iterations);
        }

        return true;
    }

    static bool HandleDebugFactionChangeCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTarget(handler);

        if (!playerTarget)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        ObjectGuid guid = playerTarget->GetGUID();
        std::string name = playerTarget->GetName();

        CharacterCacheEntry const* playerData = sCharacterCache->GetCharacterCacheByGuid(guid);
        if (!playerData)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        // Query at_login flags and money from the database (synchronous)
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHAR_AT_LOGIN_TITLES_MONEY);
        stmt->SetData(0, guid.GetCounter());
        PreparedQueryResult result = CharacterDatabase.Query(stmt);

        if (!result)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        Field* fields = result->Fetch();
        uint32 atLoginFlags = fields[0].Get<uint16>();
        uint32 money = fields[2].Get<uint32>();

        // Header
        handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_HEADER, name, guid.GetCounter());

        // AT_LOGIN flags
        bool hasFactionFlag = (atLoginFlags & AT_LOGIN_CHANGE_FACTION) != 0;
        bool hasRaceFlag = (atLoginFlags & AT_LOGIN_CHANGE_RACE) != 0;

        if (hasFactionFlag)
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_FLAG_FACTION);
        if (hasRaceFlag)
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_FLAG_RACE);
        if (!hasFactionFlag && !hasRaceFlag)
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_FLAG_NONE);

        // Faction-change-only checks (guild, arena captain, mail, auctions)
        if (hasFactionFlag)
        {
            // Guild check
            if (playerData->GuildId && !sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GUILD))
            {
                std::string guildName = sGuildMgr->GetGuildNameById(playerData->GuildId);
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_GUILD_FAIL, guildName);
            }
            else
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_GUILD_OK);

            // Arena team captain check
            if (sArenaTeamMgr->GetArenaTeamByCaptain(guid))
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_ARENA_CAPTAIN_FAIL);
            else
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_ARENA_CAPTAIN_OK);

            // Mail check
            if (playerData->MailCount)
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_MAIL_FAIL, playerData->MailCount);
            else
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_MAIL_OK);

            // Auction check - mirrors CharacterHandler.cpp logic
            // AH faction IDs: 0 = neutral, 12 = alliance, 29 = horde
            bool hasAuctions = false;
            for (uint8 i = 0; i < 2; ++i)
            {
                AuctionHouseObject* auctionHouse = sAuctionMgr->GetAuctionsMap(
                    i == 0 ? 0 : (((1 << (playerData->Race - 1)) & sRaceMgr->GetAllianceRaceMask()) ? 12 : 29));

                for (auto const& [auID, Aentry] : auctionHouse->GetAuctions())
                {
                    if (Aentry && (Aentry->owner == guid || Aentry->bidder == guid))
                    {
                        hasAuctions = true;
                        break;
                    }
                }

                if (hasAuctions)
                    break;
            }

            if (hasAuctions)
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_AUCTION_FAIL);
            else
                handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_AUCTION_OK);
        }
        else
        {
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_NA);
        }

        // Gold limit check
        uint32 maxMoney = sWorld->getIntConfig(CONFIG_CHANGE_FACTION_MAX_MONEY);
        if (maxMoney && money > maxMoney)
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_GOLD_FAIL, money, maxMoney);
        else if (maxMoney)
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_GOLD_OK, money, maxMoney);
        else
            handler->PSendSysMessage(LANG_DEBUG_FACTIONCHANGE_GOLD_NOLIMIT, money);

        return true;
    }

    // MergedWorlds worlds
    static bool HandleMWWorldItemCommand(ChatHandler* handler, uint32 itemEntry)
    {
        ItemTemplate const* itemTemplate = sObjectMgr->GetItemTemplate(itemEntry);
        if (!itemTemplate)
        {
            handler->PSendSysMessage("mwworld item {}: no such item template (by ID: world {} {})", itemEntry, uint32(MWWorlds::GetItemWorld(itemEntry)),
                MWWorlds::GetWorldName(MWWorlds::GetItemWorld(itemEntry)));
            return true;
        }
        handler->PSendSysMessage("mwworld item {} ({}): world {} {}", itemEntry, itemTemplate->Name1, uint32(itemTemplate->World), MWWorlds::GetWorldName(itemTemplate->World));
        return true;
    }

    static bool HandleMWWorldSpellCommand(ChatHandler* handler, uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
        {
            handler->PSendSysMessage("mwworld spell {}: no such spell (by ID: world {} {})", spellId, uint32(MWWorlds::GetSpellWorld(spellId)),
                MWWorlds::GetWorldName(MWWorlds::GetSpellWorld(spellId)));
            return true;
        }
        handler->PSendSysMessage("mwworld spell {} ({}): world {} {}", spellId, spellInfo->SpellName[0], uint32(spellInfo->World), MWWorlds::GetWorldName(spellInfo->World));
        return true;
    }

    static bool HandleMWWorldCountCommand(ChatHandler* handler)
    {
        std::array<uint32, MAX_MW_WORLDS> itemCounts = {};
        for (auto const& [entry, itemTemplate] : *sObjectMgr->GetItemTemplateStore())
            ++itemCounts[itemTemplate.World];
        std::array<uint32, MAX_MW_WORLDS> spellCounts = {};
        for (uint32 spellId = 0; spellId < sSpellMgr->GetSpellInfoStoreSize(); ++spellId)
            if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
                ++spellCounts[spellInfo->World];
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
            if (itemCounts[world] || spellCounts[world])
                handler->PSendSysMessage("mwworld world {} {}: {} item templates, {} spells", uint32(world), MWWorlds::GetWorldName(world), itemCounts[world], spellCounts[world]);
        return true;
    }

    // One sweep comparison: a module's old band test against the core's world (or against the module's live helper), ID by ID from 0 to lastID
    static void SendMWWorldSweepComparison(ChatHandler* handler, MWWorlds::SweepCheck const& check, bool isAgainstLive, uint32 lastID)
    {
        static constexpr size_t SWEEP_LISTED_MISMATCHES = 20;
        bool isItem = check.Kind == MW_WORLD_ID_KIND_ITEM_TEMPLATE;
        uint32 mismatchCount = 0;
        uint32 loadedCount = 0;
        uint32 loadedMismatchCount = 0;
        uint32 firstMismatchID = 0;
        uint32 lastMismatchID = 0;
        std::string listed;
        for (uint32 id = 0; id <= lastID; ++id)
        {
            bool oldAnswer = check.OldTest(id);
            bool newAnswer = isAgainstLive ? check.LiveTest(id) : (isItem ? MWWorlds::GetItemWorld(id) : MWWorlds::GetSpellWorld(id)) == check.World;
            bool isLoaded = isItem ? sObjectMgr->GetItemTemplate(id) != nullptr : sSpellMgr->GetSpellInfo(id) != nullptr;
            if (isLoaded)
                ++loadedCount;
            if (oldAnswer == newAnswer)
                continue;
            if (mismatchCount == 0)
                firstMismatchID = id;
            lastMismatchID = id;
            ++mismatchCount;
            if (isLoaded)
                ++loadedMismatchCount;
            if (mismatchCount <= SWEEP_LISTED_MISMATCHES)
                listed += Acore::StringFormat("{}{} (old {}, new {}{})", listed.empty() ? "" : ", ", id, oldAnswer ? 1 : 0, newAnswer ? 1 : 0, isLoaded ? ", loaded" : "");
        }
        std::string against = isAgainstLive ? std::string("live helper") : Acore::StringFormat("core world {} {}", uint32(check.World), MWWorlds::GetWorldName(check.World));
        if (mismatchCount == 0)
        {
            handler->PSendSysMessage("mwworld sweep {} {} | old vs {}: {} IDs 0-{} compared ({} loaded), 0 mismatches", isItem ? "item" : "spell", check.Name, against,
                lastID + 1, lastID, loadedCount);
            return;
        }
        handler->PSendSysMessage("mwworld sweep {} {} | old vs {}: {} IDs 0-{} compared ({} loaded), {} mismatches ({} loaded) between {} and {}; first {}: {}",
            isItem ? "item" : "spell", check.Name, against, lastID + 1, lastID, loadedCount, mismatchCount, loadedMismatchCount, firstMismatchID, lastMismatchID,
            std::min<uint32>(mismatchCount, SWEEP_LISTED_MISMATCHES), listed);
    }

    // The equivalence sweep (MW-DEV stage 1c): every module's pre-rewrite band test (MWWorlds::RegisterSweepCheck) against the core's world, and against
    // the module's helper as built now, for every ID to past the last band (so a band's edges are compared, not only the IDs in use); and the World
    // stamped on each loaded item template and spell against the core's answer by ID
    static bool HandleMWWorldSweepCommand(ChatHandler* handler)
    {
        static constexpr uint32 SWEEP_LAST_ITEM_ID = 1100000;   // Past every item band (E:\MW\SHARED.md section 5: M59's ends at 1039999)
        static constexpr uint32 SWEEP_LAST_SPELL_ID = 450000;   // Past every spell band (M59's ends at 429999)

        uint32 itemCount = 0;
        uint32 itemStampMismatchCount = 0;
        for (auto const& [entry, itemTemplate] : *sObjectMgr->GetItemTemplateStore())
        {
            ++itemCount;
            if (itemTemplate.World != MWWorlds::GetItemWorld(entry))
                ++itemStampMismatchCount;
        }
        uint32 spellCount = 0;
        uint32 spellStampMismatchCount = 0;
        for (uint32 spellId = 0; spellId < sSpellMgr->GetSpellInfoStoreSize(); ++spellId)
        {
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
            if (!spellInfo)
                continue;
            ++spellCount;
            if (spellInfo->World != MWWorlds::GetSpellWorld(spellId))
                ++spellStampMismatchCount;
        }
        handler->PSendSysMessage("mwworld sweep stamp: {} item templates, {} with a World unlike GetItemWorld; {} spells, {} with a World unlike GetSpellWorld", itemCount,
            itemStampMismatchCount, spellCount, spellStampMismatchCount);

        std::vector<MWWorlds::SweepCheck> const& checks = MWWorlds::GetSweepChecks();
        if (checks.empty())
            handler->PSendSysMessage("mwworld sweep: no module registered a check");
        for (MWWorlds::SweepCheck const& check : checks)
        {
            uint32 lastID = check.Kind == MW_WORLD_ID_KIND_ITEM_TEMPLATE ? SWEEP_LAST_ITEM_ID : SWEEP_LAST_SPELL_ID;
            SendMWWorldSweepComparison(handler, check, false, lastID);
            if (check.LiveTest)
                SendMWWorldSweepComparison(handler, check, true, lastID);
        }
        return true;
    }

    // MergedWorlds class system
    // TODO (Integrator, W2a review SW4): the older .mwclass/.mwinv subcommands that use this helper do not check the target's security
    // (HasLowerSecurity); the W2 subcommands do (GetMWInvW2Player).  Adding it here changes them all
    static Player* GetMWClassCommandPlayer(ChatHandler* handler, Optional<PlayerIdentifier>& playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return nullptr;
        }
        if (!player->GetClassSet().loaded)
        {
            handler->SendErrorMessage("mwclass: {} has no class set loaded", player->GetName());
            return nullptr;
        }
        return player;
    }

    static char const* GetMWClassRoleName(uint8 role)
    {
        static char const* const names[MAX_MW_ROLES] = { "unset", "Heavy", "Light", "Caster", "Support" };
        return role < MAX_MW_ROLES ? names[role] : "invalid";
    }

    static char const* GetMWClassAlignmentName(uint8 alignment)
    {
        static char const* const names[MAX_MW_ALIGNMENTS] = { "unset", "Good", "Neutral", "Evil" };
        return alignment < MAX_MW_ALIGNMENTS ? names[alignment] : "invalid";
    }

    // An unmarked class (unset: no Secondary) that is not active: whether a switch to it now would bring a pre-rewrite profile over
    static std::string GetMWClassImportStateText(Player* player, MWClassId cls, uint32 key)
    {
        bool pending = false;
        MWClassImport import;
        std::string refusal;
        if (!player->QueryClassImport(cls, key, pending, import, refusal))
            return "not marked (its state could not be read)";
        if (!pending)
            return "not marked, nothing to import";
        if (!refusal.empty())
            return Acore::StringFormat("awaiting import of {}, which would be refused: {}", import.source, refusal);
        return Acore::StringFormat("awaiting import of {} ({} spells, {} skills, {} action buttons, {} auras, {} worn item rows{})", import.source,
            uint32(import.spells.size()), uint32(import.skills.size()), uint32(import.actions.size()), uint32(import.auras.size()), uint32(import.items.size()),
            import.hasLevel ? Acore::StringFormat(", level {}", uint32(import.level)) : std::string());
    }

    // Stage 8 chunk 8.1: .mwequip info [player]: per class slot the class and its container, per group the choice (stored or derived) and the items in
    // the stock slot and the containers; the class sets in the database counted by class; the inbox; the flag
    static bool HandleMWEquipInfoCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::vector<std::string> lines;
        player->BuildClassEquipmentInfo(lines);
        for (std::string const& line : lines)
            handler->PSendSysMessage("{}", line);
        return true;
    }

    // Stage 8 chunk 8.1: .mwequip distribute [player]: the inbox (mw_character_combo_inventory) emptied into the class sets now, as a login does
    static bool HandleMWEquipDistributeCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::string outcome;
        bool const done = player->DistributeEquipInboxNow(outcome);
        if (!done)
        {
            handler->SendErrorMessage("mwequip distribute: {}: {}", player->GetName(), outcome);
            return false;
        }
        handler->PSendSysMessage("mwequip distribute: {}: {}", player->GetName(), outcome);
        return true;
    }

    // Stage 8 chunk 8.3: the stock refusal by name
    static std::string GetMWEquipResultName(InventoryResult result)
    {
        switch (result)
        {
            case EQUIP_ERR_OK:                                  return "EQUIP_ERR_OK";
            case EQUIP_ERR_CANT_EQUIP_LEVEL_I:                  return "EQUIP_ERR_CANT_EQUIP_LEVEL_I";
            case EQUIP_ERR_CANT_EQUIP_SKILL:                    return "EQUIP_ERR_CANT_EQUIP_SKILL";
            case EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT:              return "EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT";
            case EQUIP_ERR_BAG_FULL:                            return "EQUIP_ERR_BAG_FULL";
            case EQUIP_ERR_ITEMS_CANT_BE_SWAPPED:               return "EQUIP_ERR_ITEMS_CANT_BE_SWAPPED";
            case EQUIP_ERR_ITEM_NOT_FOUND:                      return "EQUIP_ERR_ITEM_NOT_FOUND";
            case EQUIP_ERR_ITEM_CANT_BE_EQUIPPED:               return "EQUIP_ERR_ITEM_CANT_BE_EQUIPPED";
            case EQUIP_ERR_CANT_DUAL_WIELD:                     return "EQUIP_ERR_CANT_DUAL_WIELD";
            case EQUIP_ERR_NO_REQUIRED_PROFICIENCY:             return "EQUIP_ERR_NO_REQUIRED_PROFICIENCY";
            case EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE:         return "EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE";
            case EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM:         return "EQUIP_ERR_YOU_CAN_NEVER_USE_THAT_ITEM";
            case EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED:           return "EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED";
            case EQUIP_ERR_INVENTORY_FULL:                      return "EQUIP_ERR_INVENTORY_FULL";
            case EQUIP_ERR_CANT_CARRY_MORE_OF_THIS:             return "EQUIP_ERR_CANT_CARRY_MORE_OF_THIS";
            case EQUIP_ERR_YOU_ARE_STUNNED:                     return "EQUIP_ERR_YOU_ARE_STUNNED";
            case EQUIP_ERR_YOU_ARE_DEAD:                        return "EQUIP_ERR_YOU_ARE_DEAD";
            case EQUIP_ERR_CANT_DO_RIGHT_NOW:                   return "EQUIP_ERR_CANT_DO_RIGHT_NOW";
            case EQUIP_ERR_NOT_IN_COMBAT:                       return "EQUIP_ERR_NOT_IN_COMBAT";
            case EQUIP_ERR_ALREADY_LOOTED:                      return "EQUIP_ERR_ALREADY_LOOTED";
            case EQUIP_ERR_DONT_OWN_THAT_ITEM:                  return "EQUIP_ERR_DONT_OWN_THAT_ITEM";
            case EQUIP_ERR_ITEM_UNIQUE_EQUIPABLE:               return "EQUIP_ERR_ITEM_UNIQUE_EQUIPABLE";
            case EQUIP_ERR_CANT_EQUIP_REPUTATION:               return "EQUIP_ERR_CANT_EQUIP_REPUTATION";
            case EQUIP_ERR_NOT_WHILE_DISARMED:                  return "EQUIP_ERR_NOT_WHILE_DISARMED";
            case EQUIP_ERR_NOT_DURING_ARENA_MATCH:              return "EQUIP_ERR_NOT_DURING_ARENA_MATCH";
            case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED: return "EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_COUNT_EXCEEDED";
            default:                                            return Acore::StringFormat("InventoryResult {}", uint32(result));
        }
    }

    static void SendMWEquipOutcome(ChatHandler* handler, std::string const& command, Player* player, InventoryResult result, std::string const& reason)
    {
        if (result == EQUIP_ERR_OK)
            handler->PSendSysMessage("mwequip {}: {}: done", command, player->GetName());
        else
            handler->PSendSysMessage("mwequip {}: {}: refused: {}{}", command, player->GetName(), GetMWEquipResultName(result), reason.empty() ? std::string() : " (" + reason + ")");
        std::vector<std::string> breaches;
        player->CheckClassEquipmentInvariant(breaches);
        handler->PSendSysMessage("mwequip {}: check: {} breaches", command, uint32(breaches.size()));
        for (std::string const& breach : breaches)
            handler->PSendSysMessage("  BREACH: {}", breach);
    }

    // Stage 8 chunk 8.3: .mwequip choose <group> <choice 0-3> [player]: Player::SetEquipmentChoice, as CMSG_MW_EQUIPMENT_CHOICE (0 no class, 1 the
    // Primary, 2 the Secondary, 3 the Bonus)
    static bool HandleMWEquipChooseCommand(ChatHandler* handler, uint8 group, uint8 choice, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::string reason;
        InventoryResult result = player->SetEquipmentChoice(group, choice, &reason);
        SendMWEquipOutcome(handler, Acore::StringFormat("choose {} {}", uint32(group), uint32(choice)), player, result, reason);
        return true;
    }

    // Stage 8 chunk 8.3: .mwequip wear <class 1-3> <bag> <slot> [player]: the item at the server's position (bag 255 is the backpack, slots 23 to 38, and
    // the stock slots 0 to 18; bags 19 to 22) into that class's place of a group it fits: a free place where the class is not the chosen one first,
    // else one where it is not (a swap), else the stock equip where it is.  Player::WearClassEquipmentItem, as a drag onto the class's slot
    static bool HandleMWEquipWearCommand(ChatHandler* handler, uint8 classNumber, uint8 bag, uint8 slot, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        Item* item = player->GetItemByPos(bag, slot);
        if (!item || classNumber < 1 || classNumber > MAX_MW_CLASS_SLOTS)
        {
            handler->SendErrorMessage("mwequip wear: {}: {}", player->GetName(), !item ? "no item at that bag and slot" : "the class is 1 (Primary), 2 (Secondary) or 3 (Bonus)");
            return false;
        }
        uint8 const classSlot = uint8(classNumber - 1);
        uint8 group = NULL_SLOT;
        for (uint8 pass = 0; pass < 3 && group == NULL_SLOT; ++pass)
        {
            for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT && group == NULL_SLOT; ++g)
            {
                // Stage 8 chunk 8.5b: Face (19) and Arms (20) take their own inventory type, R8a-5 Ammunition (21) an opted-in INVTYPE_AMMO; they have
                // no stock slot to ask FindEquipSlot about.  MW-DEV T1174-C (M1): the group is picked as an unnamed placement picks it, so an
                // instrument goes to a hand group here, never to the Instrument place (22): a drop on the place names it (.mwinv packet CMSG_SWAP_ITEM)
                bool const fits = g < EQUIPMENT_SLOT_END ? player->FindEquipSlot(item->GetTemplate(), g, true) == g
                    : (Player::GetAutoPlaceGroupMaskOfItem(item->GetTemplate()) & (1u << g)) != 0;
                if ((player->GetClassEquipmentGroupMask(classSlot) & (1u << g)) == 0 || !fits)
                    continue;
                bool const chosen = player->GetEquipmentChoice(g) == classSlot + 1;
                if ((pass == 0 && !chosen && !player->GetClassContainerItem(classSlot, g)) || (pass == 1 && !chosen) || pass == 2)
                    group = g;
            }
        }
        if (group == NULL_SLOT)
        {
            handler->PSendSysMessage("mwequip wear: {}: refused: {} (the {} class has no group the item fits)", player->GetName(), GetMWEquipResultName(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT),
                classNumber);
            return true;
        }
        std::string reason;
        InventoryResult result = player->WearClassEquipmentItem(classSlot, group, item, &reason);
        SendMWEquipOutcome(handler, Acore::StringFormat("wear {} {} {} (item {} entry {}, group {})", uint32(classNumber), uint32(bag), uint32(slot), item->GetGUID().GetCounter(),
            item->GetEntry(), uint32(group)), player, result, reason);
        return true;
    }

    // Stage 8 chunk 8.3: .mwequip takeoff <class 1-3> <group> [player]: that class's container item at the group to the first free place in the bags.
    // Player::TakeOffClassEquipmentItem, as a drag from the class's slot to the bags
    static bool HandleMWEquipTakeoffCommand(ChatHandler* handler, uint8 classNumber, uint8 group, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (classNumber < 1 || classNumber > MAX_MW_CLASS_SLOTS)
        {
            handler->SendErrorMessage("mwequip takeoff: the class is 1 (Primary), 2 (Secondary) or 3 (Bonus)");
            return false;
        }
        std::string reason;
        InventoryResult result = player->TakeOffClassEquipmentItem(uint8(classNumber - 1), group, NULL_BAG, NULL_SLOT, &reason);
        SendMWEquipOutcome(handler, Acore::StringFormat("takeoff {} {}", uint32(classNumber), uint32(group)), player, result, reason);
        return true;
    }

    // Stage 8 chunk 8.3: .mwequip move <class 1-3> <group> <to class 1-3> <to group> [player]: a container item to another class's place or another
    // group (a swap when that place holds an item).  Player::MoveClassEquipmentItem, as a drag between two class slots on the character page
    static bool HandleMWEquipMoveCommand(ChatHandler* handler, uint8 classNumber, uint8 group, uint8 toClassNumber, uint8 toGroup, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (classNumber < 1 || classNumber > MAX_MW_CLASS_SLOTS || toClassNumber < 1 || toClassNumber > MAX_MW_CLASS_SLOTS)
        {
            handler->SendErrorMessage("mwequip move: the class is 1 (Primary), 2 (Secondary) or 3 (Bonus)");
            return false;
        }
        std::string reason;
        InventoryResult result = player->MoveClassEquipmentItem(uint8(classNumber - 1), group, uint8(toClassNumber - 1), toGroup, &reason);
        SendMWEquipOutcome(handler, Acore::StringFormat("move {} {} {} {}", uint32(classNumber), uint32(group), uint32(toClassNumber), uint32(toGroup)), player, result, reason);
        return true;
    }

    // Stage 8 chunk 8.5b: .mwequip damage <class 1-3> <group> <points> [player]: Player::DurabilityPointsLoss on that class's item of the group (the stock
    // slot's when the class is the chosen one there and the group has one, else its container's); a negative number gives durability back (up to the
    // maximum).  0 durability is broken: the item's effects come off, and come back when it is mended (here, .repairitems or a vendor's repair all)
    static bool HandleMWEquipDamageCommand(ChatHandler* handler, uint8 classNumber, uint8 group, int32 points, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (classNumber < 1 || classNumber > MAX_MW_CLASS_SLOTS || group >= MW_EQUIP_GROUP_COUNT)
        {
            handler->SendErrorMessage("mwequip damage: the class is 1 (Primary), 2 (Secondary) or 3 (Bonus) and the group 0 to {}", uint32(MW_EQUIP_GROUP_COUNT - 1));
            return false;
        }
        uint8 const classSlot = uint8(classNumber - 1);
        Item* item = group < EQUIPMENT_SLOT_END && player->GetEquipmentChoice(group) == classNumber ? player->GetItemByPos(INVENTORY_SLOT_BAG_0, group)
            : player->GetClassContainerItem(classSlot, group);
        if (!item)
        {
            handler->SendErrorMessage("mwequip damage: {}: the class {} has no item at group {}", player->GetName(), uint32(classNumber), uint32(group));
            return false;
        }
        uint32 const before = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
        player->DurabilityPointsLoss(item, points);
        handler->PSendSysMessage("mwequip damage {} {} {}: {}: item {} (entry {}) durability {} -> {} of {}{}", uint32(classNumber), uint32(group), points, player->GetName(),
            item->GetGUID().GetCounter(), item->GetEntry(), before, item->GetUInt32Value(ITEM_FIELD_DURABILITY), item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY),
            group >= EQUIPMENT_SLOT_END ? (player->GetClassContainerItemInEffect(group) == item ? "; in effect" : "; not in effect") : "");
        std::vector<std::string> breaches;
        player->CheckClassEquipmentInvariant(breaches);
        handler->PSendSysMessage("mwequip damage: check: {} breaches", uint32(breaches.size()));
        for (std::string const& breach : breaches)
            handler->PSendSysMessage("  BREACH: {}", breach);
        return true;
    }

    // MW-DEV R8a-5 (W6, Lane RO need A3): .mwequip consume <group> <count> [player]: Player::ConsumeClassContainerItemInEffect, as a module's shot takes
    // its ammunition: up to count from the stack in effect at a group with no stock slot (19 to 22), destroyed at 0, no refill.  Test servers only
    // (MW.SelfTest.Enable = 1 at startup): it destroys items
    static bool HandleMWEquipConsumeCommand(ChatHandler* handler, uint8 group, uint32 count, Optional<PlayerIdentifier> playerTarget)
    {
        if (!sMWSelfTest->IsEnabled())
        {
            handler->SendErrorMessage("mwequip consume: off (MW.SelfTest.Enable = 0 at startup)");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (group < MW_EQUIP_GROUP_NO_STOCK_FIRST || group >= MW_EQUIP_GROUP_COUNT || count == 0)
        {
            handler->SendErrorMessage("mwequip consume: the group is {} to {} (a group with no stock slot) and the count at least 1", uint32(MW_EQUIP_GROUP_NO_STOCK_FIRST),
                uint32(MW_EQUIP_GROUP_COUNT - 1));
            return false;
        }
        Item* item = player->GetClassContainerItemInEffect(group);
        if (!item)
        {
            handler->PSendSysMessage("mwequip consume {} {}: {}: nothing is in effect at that group; 0 taken", uint32(group), count, player->GetName());
            return true;
        }
        uint32 const entry = item->GetEntry();
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        uint32 const before = item->GetCount();
        uint32 const taken = player->ConsumeClassContainerItemInEffect(group, count);
        Item* after = player->GetClassContainerItemInEffect(group);
        handler->PSendSysMessage("mwequip consume {} {}: {}: item {} (entry {}): {} taken of {}; {}", uint32(group), count, player->GetName(), itemGuid, entry, taken, before,
            after && after->GetGUID().GetCounter() == itemGuid ? Acore::StringFormat("{} left, in effect", after->GetCount()) : std::string("used up and destroyed"));
        std::vector<std::string> breaches;
        player->CheckClassEquipmentInvariant(breaches);
        handler->PSendSysMessage("mwequip consume: check: {} breaches", uint32(breaches.size()));
        for (std::string const& breach : breaches)
            handler->PSendSysMessage("  BREACH: {}", breach);
        return true;
    }

    // Stage 8 chunk 8.3: .mwequip check [player]: every breach of the invariant (the stock slots, the three containers, the choices)
    static bool HandleMWEquipCheckCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::vector<std::string> breaches;
        player->CheckClassEquipmentInvariant(breaches);
        std::string choices;
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
            choices += char('0' + player->GetEquipmentChoice(g));
        handler->PSendSysMessage("mwequip check: {}: {} breaches; choices {}", player->GetName(), uint32(breaches.size()), choices);
        for (std::string const& breach : breaches)
            handler->PSendSysMessage("  BREACH: {}", breach);
        return true;
    }

    // MW-DEV 67a: .mwequip sets [player]: the equipment sets as memory holds them, and the current choices for comparison
    static bool HandleMWEquipSetsCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::string choices;
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
            choices += char('0' + player->GetEquipmentChoice(g));
        uint32 count = 0;
        for (uint8 i = 0; i < MW_EQUIP_SETS_MAX; ++i)
        {
            MWEquipSet const* set = player->GetEquipSet(i);
            if (!set)
                continue;
            ++count;
            handler->PSendSysMessage("mwequip sets: {}: set {} \"{}\" icon {} saved as ({}, {}) / ({}, {}) choices {}{}", player->GetName(), uint32(i), set->name, set->icon,
                uint32(set->primaryWorld), set->primaryClassId, uint32(set->secondaryWorld), set->secondaryClassId, set->choices, [&]()
                {
                    // Lane Core N2 (67a review): only the named positions are compared ('-' is not named)
                    for (std::size_t g = 0; g < set->choices.size() && g < choices.size(); ++g)
                        if (set->choices[g] != MW_EQUIP_SET_NOT_NAMED && set->choices[g] != choices[g])
                            return "";
                    return " (all as now)";
                }());
        }
        handler->PSendSysMessage("mwequip sets: {}: {} sets; choices now {}; send hold {}", player->GetName(), count, choices, player->GetClassEquipmentSendHold());
        return true;
    }

    // MW-DEV 68a: .mwclass book [player]: SMSG_MW_CLASS_BOOK's content as text (the held classes with their flags, the saved pairs, the remembered sets,
    // the module's waiting identities), for the cases until the client reads 0x559 (68c)
    static bool HandleMWClassBookCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        MWClassBook book;
        player->BuildClassBook(book);
        uint8 const hereWorld = player->IsInWorld() ? MapWorlds::GetWorldOfMap(player->GetMapId()) : uint8(0);
        handler->PSendSysMessage("mwclass book: {}: request level {} (world {}); {} held, {} waiting", player->GetName(), uint32(sMWClassMgr->GetPlayerRequestLevel(hereWorld)),
            uint32(hereWorld), uint32(book.held.size()), uint32(book.waiting.size()));
        std::vector<MWClassRecordRow> const& records = player->GetClassRecords();
        for (std::size_t i = 0; i < book.held.size() && i < records.size(); ++i)
        {
            MWClassRecordRow const& row = records[i];
            std::string seat;
            for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
            {
                MWActiveClass const& active = slot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : slot == MW_CLASS_SLOT_SECONDARY ? player->GetSecondaryClass() : player->GetBonusClass();
                if (active.IsSet() && active.cls.world == row.world && active.key == row.key)
                    seat = slot == MW_CLASS_SLOT_PRIMARY ? " Primary" : slot == MW_CLASS_SLOT_SECONDARY ? " Secondary" : " Bonus";
            }
            handler->PSendSysMessage("mwclass book: held ({}, {}) key {} {} level {} peak {}{}{} stage {}", uint32(row.world), row.classId, row.key,
                sMWClassMgr->GetClassName(MWClassId(row.world, row.classId)), uint32(row.level), uint32(row.peakLevel), player->IsClassRecordDormant(row) ? " dormant" : "",
                seat, uint32(book.held[i].stage));
        }
        for (MWClassBook::SetAside const& entry : book.setAside)
            handler->PSendSysMessage("mwclass book: set aside ({}, {}) key {} {} level {} xp {}{}", uint32(entry.world), entry.classId, entry.key,
                sMWClassMgr->GetClassName(MWClassId(entry.world, entry.classId)), uint32(entry.level), entry.xp,
                player->GetBonusClass().IsSet() && player->GetBonusClass().cls == MWClassId(entry.world, entry.classId) ? " Bonus" : "");
        for (uint8 i = 0; i < MW_SAVED_PAIRS_MAX; ++i)
            if (MWSavedPair const* pair = player->GetSavedPair(i))
                handler->PSendSysMessage("mwclass book: pair {} \"{}\" {} / {}", uint32(i), pair->name, sMWClassMgr->GetClassName(pair->primary),
                    pair->secondary.IsSet() ? sMWClassMgr->GetClassName(pair->secondary) : std::string("none"));
        for (MWWorldSetRow const& row : player->GetClassWorldSets())
            handler->PSendSysMessage("mwclass book: remembered world {} plane {}: {} / {}", uint32(row.world), uint32(row.plane), sMWClassMgr->GetClassName(row.primary),
                row.secondary.IsSet() ? sMWClassMgr->GetClassName(row.secondary) : std::string("none"));
        for (MWClassBook::Waiting const& waiting : book.waiting)
            handler->PSendSysMessage("mwclass book: waiting \"{}\" job {} levels {}/{}", waiting.name, uint32(waiting.jobId), uint32(waiting.baseLevel), uint32(waiting.jobLevel));
        return true;
    }

    // Stage 9 chunk 9.1: .mwinv info [player]: the four inventories, which is selected, each one's class and items with their places; the rows of the
    // classes in no slot (stored: rows only)
    static bool HandleMWInvInfoCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::vector<std::string> lines;
        player->BuildCarriedInventoryInfo(lines);
        for (std::string const& line : lines)
            handler->PSendSysMessage("{}", line);
        return true;
    }

    static void SendMWInvCheck(ChatHandler* handler, Player* player, std::string const& command)
    {
        std::vector<std::string> breaches;
        player->CheckCarriedInventoryInvariant(breaches);
        uint32 unsaved = 0;
        player->ForEachCarriedItem(0x0F, [&unsaved](Item* item, uint8) { if (item->GetState() != ITEM_UNCHANGED) ++unsaved; });
        handler->PSendSysMessage("mwinv {}: {}: {} breaches ({} carried items with a change not saved yet, not compared with the rows)", command, player->GetName(),
            uint32(breaches.size()), unsaved);
        for (std::string const& breach : breaches)
            handler->PSendSysMessage("  BREACH: {}", breach);
        // Chunk 9.2a (T139 b): the places reserved for rows the loader left (not breaches: known, and kept unusable)
        std::vector<std::string> reserved;
        player->ListCarriedReservedPlaces(reserved);
        for (std::string const& line : reserved)
            handler->PSendSysMessage("  {}", line);
    }

    // Stage 9 chunk 9.2a: .mwinv count <item entry> [player]: what the server's counting and finding primitives answer for that entry (research 13 section
    // 6.2: all four inventories), and where the copies are by inventory; the free places (the stock count, and the count for an item of that entry)
    static bool HandleMWInvCountCommand(ChatHandler* handler, uint32 entry, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        uint32 perInventory[MW_CARRIED_INVENTORY_COUNT] = {};
        std::string places;
        player->ForEachCarriedItem(0x0F, [&](Item* item, uint8 inventory)
        {
            if (item->GetEntry() != entry)
                return;
            perInventory[inventory] += item->GetCount();
            places += Acore::StringFormat(" {}x{}@inv{}:{}/{}", item->GetGUID().GetCounter(), item->GetCount(), uint32(inventory), uint32(item->GetBagSlot()), uint32(item->GetSlot()));
        });
        Item* found = player->GetItemByEntry(entry);
        handler->PSendSysMessage("mwinv count {} ({}): {}: GetItemCount {} (with the bank {}), HasItemCount(1) {}, GetItemByEntry {}; by inventory: Shared {}, Primary's {}, "
            "Secondary's {}, Bonus's {} (selected {}); copies:{}", entry, proto ? proto->Name1 : std::string("?"), player->GetName(), player->GetItemCount(entry),
            player->GetItemCount(entry, true), player->HasItemCount(entry, 1) ? 1 : 0,
            found ? Acore::StringFormat("item {} at bag {} slot {}", found->GetGUID().GetCounter(), uint32(found->GetBagSlot()), uint32(found->GetSlot())) : std::string("none"),
            perInventory[0], perInventory[1], perInventory[2], perInventory[3], uint32(player->GetSelectedCarriedInventory()), places.empty() ? std::string(" none") : places);
        handler->PSendSysMessage("mwinv count {}: free places: GetFreeInventorySpace() {}, GetFreeInventorySpace(this item) {}; CanTakeMoreSimilarItems(1) {}", entry,
            player->GetFreeInventorySpace(), player->GetFreeInventorySpace(proto), proto ? uint32(player->CanTakeMoreSimilarItems(entry, 1)) : 0);
        return true;
    }

    // Stage 9 chunk 9.1: .mwinv check [player]: the invariants C1 to C6 (research 13 section 3.8) from memory, and against the rows for every item whose
    // state is saved (after a save every item is compared)
    static bool HandleMWInvCheckCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        SendMWInvCheck(handler, player, "check");
        return true;
    }

    // Stage 9 chunk 9.1: .mwinv put <bag> <slot> <inventory 0-3> [bag place 0-3, or 4 for none] [player]: the item at that server position (bag 255 slots 23
    // to 38 the backpack, bags 19 to 22 the stock bags' contents; a holder or held bag address 91 to 110 with its place, and a held bag itself as its
    // address with slot 255) to the first free place of the inventory (0 Shared, 1 the Primary's, 2 the Secondary's, 3 the Bonus's), or into the bag at
    // the bag place given.  Player::MoveItemToCarriedInventory: no rule but the world rule; the next save writes the move in one transaction
    static bool HandleMWInvPutCommand(ChatHandler* handler, uint8 bag, uint8 slot, uint8 inventory, Optional<uint8> bagPlace, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        Item* item = nullptr;
        uint8 heldInventory = 0;
        int8 heldPlace = -1;
        if (slot == NULL_SLOT && Player::GetCarriedAddressInfo(bag, heldInventory, heldPlace) && heldPlace >= 0)
            item = player->GetBagByPos(bag);
        else
            item = player->GetItemByPos(bag, slot);
        if (!item)
        {
            handler->SendErrorMessage("mwinv put: {}: no item at bag {} slot {}", player->GetName(), uint32(bag), uint32(slot));
            return false;
        }
        std::string reason;
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        uint32 const entry = item->GetEntry();
        bool const isBag = item->IsBag();
        InventoryResult result = player->MoveItemToCarriedInventory(item, inventory, bagPlace.value_or(MW_CARRIED_BAG_PLACES), &reason);
        if (result == EQUIP_ERR_OK)
        {
            // Chunk 9.2b: the move merges into stacks, and a new item merged whole is deleted at once: never read the pointer after the move (a bag never merges)
            Item* now = isBag ? item : player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
            if (now)
                handler->PSendSysMessage("mwinv put {} {} {}: {}: item {} (entry {}) is now at bag {} slot {} of inventory {} (written at the next save)", uint32(bag), uint32(slot), uint32(inventory),
                    player->GetName(), itemGuid, entry, uint32(now->GetBagSlot()), uint32(now->GetSlot()), uint32(inventory));
            else
                handler->PSendSysMessage("mwinv put {} {} {}: {}: item {} (entry {}) merged whole into a stack of inventory {} (written at the next save)", uint32(bag), uint32(slot),
                    uint32(inventory), player->GetName(), itemGuid, entry, uint32(inventory));
        }
        else
            handler->PSendSysMessage("mwinv put {} {} {}: {}: item {} (entry {}) refused: {} ({})", uint32(bag), uint32(slot), uint32(inventory), player->GetName(), itemGuid, entry,
                GetMWEquipResultName(result), reason);
        SendMWInvCheck(handler, player, "put");
        return true;
    }

    // The item at a server position for the .mwinv tools: bag 255 slots 23 to 38 the backpack, bags 19 to 22 the stock bags' contents, a holder or held
    // bag address 91 to 110 with its place, and a held bag itself as its address with slot 255
    static Item* GetMWInvItemAt(Player* player, uint8 bag, uint8 slot)
    {
        uint8 heldInventory = 0;
        int8 heldPlace = -1;
        if (slot == NULL_SLOT && Player::GetCarriedAddressInfo(bag, heldInventory, heldPlace) && heldPlace >= 0)
            return player->GetBagByPos(bag);
        return player->GetItemByPos(bag, slot);
    }

    // Stage 9 chunk 9.2b: .mwinv move <bag> <slot> <inventory 0-3> [player]: the move of an item to another inventory by hand (research 13 section 6.5,
    // D317), what CMSG_MW_INVENTORY_MOVE will do: Player::MoveItemToCarriedInventory, by the target inventory's own search (stacks first), the whole stack
    // or nothing, refused by the world rule (with the chat line to the player), a bag with items, the freeze...  Written at the next save
    static bool HandleMWInvMoveCommand(ChatHandler* handler, uint8 bag, uint8 slot, uint8 inventory, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        Item* item = GetMWInvItemAt(player, bag, slot);
        if (!item)
        {
            handler->SendErrorMessage("mwinv move: {}: no item at bag {} slot {}", player->GetName(), uint32(bag), uint32(slot));
            return false;
        }
        std::string reason;
        ObjectGuid::LowType const itemGuid = item->GetGUID().GetCounter();
        uint32 const entry = item->GetEntry();
        uint32 const itemCount = item->GetCount();
        bool const isBag = item->IsBag();
        InventoryResult result = player->MoveItemToCarriedInventory(item, inventory, MW_CARRIED_BAG_PLACES, &reason);
        if (result == EQUIP_ERR_OK)
        {
            // Where it is now.  Never the pointer after the move unless it is a bag (bags never merge): an item merged whole into a stack is retired, and one
            // that was never saved (ITEM_NEW) is deleted at once; its copies are listed by .mwinv count
            Item* now = isBag ? item : player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
            handler->PSendSysMessage("mwinv move {} {} {}: {}: item {} (entry {}) x{} {} (written at the next save)", uint32(bag), uint32(slot), uint32(inventory), player->GetName(),
                itemGuid, entry, itemCount, !now ? std::string("merged whole into a stack there") : Acore::StringFormat("is now at bag {} slot {} of inventory {}", uint32(now->GetBagSlot()),
                uint32(now->GetSlot()), uint32(inventory)));
        }
        else
            handler->PSendSysMessage("mwinv move {} {} {}: {}: item {} (entry {}) refused: {} ({})", uint32(bag), uint32(slot), uint32(inventory), player->GetName(), itemGuid, entry,
                GetMWEquipResultName(result), reason);
        SendMWInvCheck(handler, player, "move");
        return true;
    }

    // T172: .mwinv moveall <inventory 1-3> [world] [player]: the bulk move, what CMSG_MW_INVENTORY_MOVE_ALL does (Player::MoveWorldItemsToCarriedInventory):
    // the Shared inventory's items of the inventory's world go there, by the one-item move.  world: the world the request names (default the inventory's
    // own; another one is the stale request of a popup left open across a class switch, refused).  The counts and the item guids, moved and stayed
    static bool HandleMWInvMoveAllCommand(ChatHandler* handler, uint8 inventory, Optional<uint8> world, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        uint8 classWorld = 0;
        uint32 classKey = 0;
        player->GetCarriedInventoryClass(inventory, classWorld, classKey);
        Player::MWCarriedMoveAllCounts counts;
        std::string refusal;
        if (!player->MoveWorldItemsToCarriedInventory(inventory, world.value_or(classWorld), counts, &refusal))
        {
            handler->PSendSysMessage("mwinv moveall {}: {}: refused: {}; nothing moved", uint32(inventory), player->GetName(), refusal);
            return true;
        }
        auto guids = [](std::vector<ObjectGuid::LowType> const& list)
        {
            std::string text;
            for (ObjectGuid::LowType guid : list)
                text += Acore::StringFormat("{}{}", text.empty() ? "" : " ", guid);
            return list.empty() ? std::string() : " [" + text + "]";
        };
        handler->PSendSysMessage("mwinv moveall {}: {}: moved {}{}, stayed no room {}{}, in use {}{}, refundable {}{}, empty bags {}{} (written at the next save)", uint32(inventory),
            player->GetName(), counts.moved.size(), guids(counts.moved), counts.noRoom.size(), guids(counts.noRoom), counts.inUse.size(), guids(counts.inUse),
            counts.refundable.size(), guids(counts.refundable), counts.looseBags.size(), guids(counts.looseBags));
        SendMWInvCheck(handler, player, "moveall");
        return true;
    }

    // Stage 9 chunk 9.2b: .mwinv overflow <item entry> [count] [player]: what the store of "anywhere" would do with that many of the entry (research 13
    // section 6.1): the freeze and which test fired, the overflow order for the entry, CanStoreNewItem's answer and the places it chose, by inventory
    static bool HandleMWInvOverflowCommand(ChatHandler* handler, uint32 entry, Optional<uint32> count, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto)
        {
            handler->SendErrorMessage("mwinv overflow: no item template {}", entry);
            return false;
        }
        char const* which = nullptr;
        bool const borrowed = player->AreCarriedSlotsBorrowed(&which);
        uint8 const mask = player->GetCarriedOverflowMask(proto);
        std::string order;
        for (uint8 i = 0; i < MW_CARRIED_INVENTORY_COUNT; ++i)
        {
            if (!(mask & (1u << i)))
                continue;
            order += Acore::StringFormat("{}{} ({})", order.empty() ? "" : ", ", uint32(i), player->GetCarriedInventoryDisplayName(i));
        }
        ItemPosCountVec dest;
        uint32 noSpace = 0;
        InventoryResult result = player->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry, count.value_or(1), &noSpace);
        std::string places;
        for (ItemPosCount const& pos : dest)
        {
            uint8 inventory = 0;
            int8 bagPlace = -1;
            uint8 const posBag = uint8(pos.pos >> 8);
            std::string const of = Player::GetCarriedAddressInfo(posBag, inventory, bagPlace) ? Acore::StringFormat("inventory {}", uint32(inventory))
                : std::string("the stock slots");
            places += Acore::StringFormat(" {}/{}x{} ({})", uint32(posBag), uint32(pos.pos & 255), pos.count, of);
        }
        handler->PSendSysMessage("mwinv overflow {} x{} ({}, world {}): {}: frozen {} ({}); selected {} may hold it {}; overflow order: {}; CanStoreNewItem {} (not placed {}); places:{}",
            entry, count.value_or(1), proto->Name1, MWWorlds::GetWorldName(proto->World), player->GetName(), borrowed ? "yes" : "no", which ? which : "?",
            uint32(player->GetSelectedCarriedInventory()), player->CanInventoryHoldItem(player->GetSelectedCarriedInventory(), proto) ? "yes" : "no",
            order.empty() ? std::string("none") : order, GetMWEquipResultName(result), noSpace, places.empty() ? std::string(" none") : places);
        return true;
    }

    // Stage 9 chunk 9.2b: .mwinv trade <entry1> <count1> [entry2] [count2] [player]: the trade's test driven on one character (research 13 section 10.3,
    // 9.2b (e)): the items are made (new, as another character's would arrive), Player::CanStoreItems is asked for them together, and when it accepts,
    // each is stored the way WorldSession::moveItems does (CanStoreItem anywhere, then MoveItemToInventory), with a loud line if a store fails after the
    // test passed (the trade's hazard: an item in nobody's bags).  When it refuses, nothing is made
    static bool HandleMWInvTradeCommand(ChatHandler* handler, uint32 entry1, uint32 count1, Optional<uint32> entry2, Optional<uint32> count2, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        Item* items[2] = {};
        uint32 const entries[2] = { entry1, entry2.value_or(0) };
        uint32 const counts[2] = { count1, count2.value_or(1) };
        for (uint8 i = 0; i < 2; ++i)
        {
            if (!entries[i])
                continue;
            items[i] = Item::CreateItem(entries[i], counts[i], player);
            if (!items[i])
            {
                handler->SendErrorMessage("mwinv trade: item {} x{} could not be made", entries[i], counts[i]);
                delete items[0];
                return false;
            }
        }
        uint32 limitCategory = 0;
        InventoryResult test = player->CanStoreItems(items, 2, &limitCategory);
        handler->PSendSysMessage("mwinv trade: {}: CanStoreItems({} x{}{}) = {}", player->GetName(), entries[0], counts[0],
            entries[1] ? Acore::StringFormat(", {} x{}", entries[1], counts[1]) : std::string(), GetMWEquipResultName(test));
        for (uint8 i = 0; i < 2; ++i)
        {
            if (!items[i])
                continue;
            if (test != EQUIP_ERR_OK)
            {
                delete items[i];
                continue;
            }
            ItemPosCountVec dest;
            InventoryResult store = player->CanStoreItem(NULL_BAG, NULL_SLOT, dest, items[i], false);
            if (store != EQUIP_ERR_OK)
            {
                handler->PSendSysMessage("mwinv trade: STORE FAILED AFTER THE TEST PASSED: item {} x{}: {} (the trade's hazard)", entries[i], counts[i], GetMWEquipResultName(store));
                delete items[i];
                continue;
            }
            std::string places;
            for (ItemPosCount const& pos : dest)
                places += Acore::StringFormat(" {}/{}x{}", uint32(pos.pos >> 8), uint32(pos.pos & 255), pos.count);
            Item* stored = player->MoveItemToInventory(dest, items[i], true, false);
            handler->PSendSysMessage("mwinv trade: item {} x{} stored at{} (item {})", entries[i], counts[i], places, stored ? stored->GetGUID().GetCounter() : 0);
        }
        SendMWInvCheck(handler, player, "trade");
        return true;
    }

    // Stage 9 chunk 9.3: .mwinv select <0-3> [player]: the selection (research 13 sections 4.2 and 4.3, D325): Player::SelectCarriedInventory with every
    // refusal of the player's request (the one-a-second limit too); the inventory now selected, and the stock slots' items by guid
    static bool HandleMWInvSelectCommand(ChatHandler* handler, uint8 inventory, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        uint8 const before = player->GetSelectedCarriedInventory();
        std::string refusal;
        bool const selected = player->SelectCarriedInventory(inventory, &refusal);
        std::string stock;
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                stock += Acore::StringFormat(" {}:{}", uint32(slot), item->GetGUID().GetCounter());
        if (selected)
            handler->PSendSysMessage("mwinv select {}: {}: inventory {} selected (was {}); stock slots:{}", uint32(inventory), player->GetName(), uint32(player->GetSelectedCarriedInventory()),
                uint32(before), stock.empty() ? std::string(" none") : stock);
        else
            handler->PSendSysMessage("mwinv select {}: {}: refused: {}; inventory {} stays selected; stock slots:{}", uint32(inventory), player->GetName(), refusal,
                uint32(player->GetSelectedCarriedInventory()), stock.empty() ? std::string(" none") : stock);
        return true;
    }

    // CORE-QUEUE 8c (research 35 D1821): .mwinv progression [player]: the summary as Player::BuildProgressionSummary builds it now (modules' hook
    // included; nothing is sent), one line per class, and the seq of the last SMSG_MW_PROGRESSION_SUMMARY sent
    static bool HandleMWInvProgressionCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        MWProgressionSummary summary;
        player->BuildProgressionSummary(summary);
        handler->PSendSysMessage("mwinv progression: {}: last sent seq {}; metaFree {} metaFlags {}; {} classes", player->GetName(),
            player->GetProgressionSummarySeq(), uint32(summary.metaFree), uint32(summary.metaFlags), uint32(summary.classes.size()));
        for (MWProgressionClass const& row : summary.classes)
        {
            std::string systems;
            for (MWProgressionSystem const& system : row.systems)
                systems += Acore::StringFormat(" kind {} count {} flags {};", uint32(system.kind), uint32(system.count), uint32(system.flags));
            handler->PSendSysMessage("  world {} key {} slot {} level {} played {} xp {}/{} job {}/{} jobLevel {} systems:{}", uint32(row.world), row.classKey,
                uint32(row.slot), uint32(row.level), uint32(row.playedLevel), row.xp, row.xpForNext, row.jobXp, row.jobXpForNext, uint32(row.jobLevel),
                systems.empty() ? std::string(" none") : systems);
        }
        return true;
    }

    // CORE-QUEUE 8a (research 34 D1862): .mwinv resetcost <last cost in copper> <seconds since the last reset>: what Player::GetResetCostFor charges next
    // (the talent reset schedule, which mod-everquest's AA reset reuses with its own pair)
    static bool HandleMWInvResetCostCommand(ChatHandler* handler, uint32 lastCost, uint32 secondsAgo)
    {
        time_t const lastTime = GameTime::GetGameTime().count() - time_t(secondsAgo);
        handler->PSendSysMessage("mwinv resetcost: last {} copper, {} s ago: next {} copper", lastCost, secondsAgo, Player::GetResetCostFor(lastCost, lastTime));
        return true;
    }

    // Chunk W2a (design check M3): the W2 GM subcommands create items or money, or flush and read on the world thread; only on a server started with
    // MW.SelfTest.Enable = 1 (read once at startup, code default 0, 0 in every Live conf)
    // MW-DEV G-TOOLS (Lane Core ruling (b)): the rig's packet and no-save tools, refused unless MW.TestTools.Enable = 1 at startup (never on Live).
    // Shaped as IsMWInvW2Allowed; the W2, R8a-5 and consumecrash locks stay on MW.SelfTest.Enable (no double key)
    static bool IsMWTestToolAllowed(ChatHandler* handler, char const* what)
    {
        if (sMWSelfTest->IsTestToolsEnabled())
            return true;
        handler->SendErrorMessage("mwinv {}: off (MW.TestTools.Enable = 0 at startup)", what);
        return false;
    }

    static bool IsMWInvW2Allowed(ChatHandler* handler, char const* what)
    {
        if (sMWSelfTest->IsEnabled())
            return true;
        handler->SendErrorMessage("mwinv {}: off (MW.SelfTest.Enable = 0 at startup)", what);
        return false;
    }

    // Fix batch SW4: the W2 subcommands' target, refused for a character of a higher-security account (HasLowerSecurity sends its own line)
    static Player* GetMWInvW2Player(ChatHandler* handler, Optional<PlayerIdentifier>& playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player || handler->HasLowerSecurity(player, ObjectGuid::Empty))
            return nullptr;
        return player;
    }

    // Chunk W2a (W2.3, research 19 D666; design check S8): .mwinv store <inventory 0-3> <entry> [count] [bagPlace -1..3] [player]:
    // Player::StoreNewItemInCarriedInventory, a new item into that inventory by its own search (bagPlace -1, the default) or into an empty bag place.
    // Written at the next save.  The template's InventoryType, bonding and world are printed, and the item's bind state after the store.  The player is
    // given by NAME (fix batch N2): a bare number after the entry is the count
    static bool HandleMWInvStoreCommand(ChatHandler* handler, uint8 inventory, uint32 entry, Optional<uint32> count, Optional<int32> bagPlace, Optional<PlayerIdentifier> playerTarget)
    {
        if (!IsMWInvW2Allowed(handler, "store"))
            return false;
        Player* player = GetMWInvW2Player(handler, playerTarget);
        if (!player)
            return false;
        int32 const place = bagPlace.value_or(-1);
        if (place < -1 || place >= int32(MW_CARRIED_BAG_PLACES))
        {
            handler->SendErrorMessage("mwinv store: bag place {} is not -1 (the inventory's own search) or 0 to 3", place);
            return false;
        }
        uint32 const amount = count.value_or(1);
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        std::string const templateText = proto ? Acore::StringFormat("InventoryType {}, bonding {}, world {}, ContainerSlots {}", uint32(proto->InventoryType),
            uint32(proto->Bonding), uint32(proto->World), uint32(proto->ContainerSlots)) : std::string("no template");
        Item* stored = nullptr;
        std::string refusal;
        InventoryResult result = player->StoreNewItemInCarriedInventory(inventory, entry, amount, int8(place), &stored, &refusal);
        if (result == EQUIP_ERR_OK && stored)
            handler->PSendSysMessage("mwinv store {} {} x{} bag place {}: {}: item {} (entry {}, {}) is now at bag {} slot {} (count {}, bound {}); written at the next save",
                uint32(inventory), entry, amount, place, player->GetName(), stored->GetGUID().GetCounter(), entry, templateText, uint32(stored->GetBagSlot()),
                uint32(stored->GetSlot()), stored->GetCount(), stored->IsSoulBound() ? 1 : 0);
        else
            handler->PSendSysMessage("mwinv store {} {} x{} bag place {}: {}: refused: {} ({}); entry {}: {}", uint32(inventory), entry, amount, place, player->GetName(),
                GetMWEquipResultName(result), refusal, entry, templateText);
        SendMWInvCheck(handler, player, "store");
        return true;
    }

    // Chunk W2a (W2.7a): .mwinv rows <world> <classId> [player]: Player::ReadUnloadedClassInventoryRows, the rows of a class inventory that is not loaded
    // (a flush, then the dormant mail's strict read).  Writes nothing but the flush
    static bool HandleMWInvRowsCommand(ChatHandler* handler, uint8 world, uint16 classId, Optional<PlayerIdentifier> playerTarget)
    {
        if (!IsMWInvW2Allowed(handler, "rows"))
            return false;
        Player* player = GetMWInvW2Player(handler, playerTarget);
        if (!player)
            return false;
        MWClassId const cls(world, classId);
        uint32 key = 0;
        bool const keyKnown = player->GetClassInventoryKey(cls, key);
        uint8 const loadedIn = player->GetCarriedInventoryOfClass(cls);
        std::vector<MWClassInventoryRow> rows;
        std::string refusal;
        if (!player->ReadUnloadedClassInventoryRows(cls, rows, &refusal))
        {
            handler->PSendSysMessage("mwinv rows {} {}: {}: key {}{}, loaded in inventory {}: refused: {}", uint32(world), uint32(classId), player->GetName(), key,
                keyKnown ? "" : " (cannot be told)", uint32(loadedIn), refusal);
            return true;
        }
        handler->PSendSysMessage("mwinv rows {} {}: {}: key {}: {} rows", uint32(world), uint32(classId), player->GetName(), key, uint32(rows.size()));
        for (MWClassInventoryRow const& row : rows)
            handler->PSendSysMessage("  item {} (entry {}) bag {} slot {}", row.itemGuid, row.itemEntry, row.bagGuid, uint32(row.slot));
        return true;
    }

    // MW-DEV 21.1 (research 21 row 76): .mwcurrency [player]: the currency list built now (Player::BuildCurrencies: the core's gold and each module's
    // entries), and whether it is what was last sent (SMSG_MW_CURRENCIES 0x558).  Read only: nothing is marked or sent
    static bool HandleMWCurrencyCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        std::vector<MWCurrencyEntry> entries;
        player->BuildCurrencies(entries);
        std::vector<uint8> bytes = { uint8(MW_CURRENCIES_VERSION), uint8(MW_CURRENCIES_ENTRY_SIZE), uint8(entries.size()) };
        for (MWCurrencyEntry const& entry : entries)
        {
            uint8 const row[MW_CURRENCIES_ENTRY_SIZE] = { entry.world, entry.currency, entry.flags, uint8(entry.classId & 0xFF), uint8(entry.classId >> 8),
                uint8(entry.amount & 0xFF), uint8((entry.amount >> 8) & 0xFF), uint8((entry.amount >> 16) & 0xFF), uint8(entry.amount >> 24) };
            bytes.insert(bytes.end(), row, row + MW_CURRENCIES_ENTRY_SIZE);
        }
        handler->PSendSysMessage("mwcurrency {}: {} entries; sent {} this login; marked {}; equals the last sent: {}", player->GetName(), uint32(entries.size()),
            player->GetCurrenciesSentCount(), player->AreCurrenciesMarked() ? "yes" : "no", bytes == player->GetCurrenciesLastSent() ? "yes" : "no");
        for (MWCurrencyEntry const& entry : entries)
            handler->PSendSysMessage("  world {} currency {} flags {} class {} amount {}", uint32(entry.world), uint32(entry.currency), uint32(entry.flags),
                uint32(entry.classId), entry.amount);
        return true;
    }

    // Chunk W2a (W2.8, research 19 D585): .mwinv ownmoney <amount> [player]: Player::ModifyGameFormOwnMoney, the own money while a game form is on (refused
    // out of a form).  Memory only: .save writes it (characters.money is the own money while a form is on)
    static bool HandleMWInvOwnMoneyCommand(ChatHandler* handler, int32 amount, Optional<PlayerIdentifier> playerTarget)
    {
        if (!IsMWInvW2Allowed(handler, "ownmoney"))
            return false;
        Player* player = GetMWInvW2Player(handler, playerTarget);
        if (!player)
            return false;
        uint32 const ownBefore = player->GetCharacterOwnMoney();
        uint32 const unitBefore = player->GetMoney();
        bool const done = player->ModifyGameFormOwnMoney(amount);
        handler->PSendSysMessage("mwinv ownmoney {}: {}: {} (form world {}); own money {} -> {}, the unit's money {} -> {}", amount, player->GetName(),
            done ? "done" : "refused (no form on, below 0, above the maximum or the trial cap)", uint32(player->GetGameFormWorld()), ownBefore,
            player->GetCharacterOwnMoney(), unitBefore, player->GetMoney());
        return true;
    }

    // Chunk W2b (W2.4; design check M3): .mwinv adopttest <world> <classId> <spec>... [player]: the adoption by hand.  Each spec is one new item made
    // for the list: <entry> (no home place), <entry>@<slot> (bag 0, slot 19-22 a bag place or 23-38 the backpack) or <entry>:<i>:<slot> (in list item i,
    // a bag homed at 19-22, at that place in it).  The items are written to item_instance (owner the character, in no place: the shape of a module's
    // source rows), then Prepare, a transaction (the row lock, Append) committed and waited for, and Finish.  On a refusal or a failed commit the plan is
    // dropped and the new item_instance rows are deleted again.  A last word that does not start with a digit is the player's name
    static bool HandleMWInvAdoptTestCommand(ChatHandler* handler, uint8 world, uint16 classId, Tail specText)
    {
        if (!IsMWInvW2Allowed(handler, "adopttest"))
            return false;
        std::vector<std::string_view> words = Acore::Tokenize(specText, ' ', false);
        Optional<PlayerIdentifier> playerTarget;
        if (!words.empty() && !std::isdigit(static_cast<unsigned char>(words.back().front())))
        {
            Player* named = ObjectAccessor::FindPlayerByName(std::string(words.back()), true);
            if (named)
                playerTarget.emplace(*named);
            else
            {
                handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
                return false;
            }
            words.pop_back();
        }
        Player* player = GetMWInvW2Player(handler, playerTarget);
        if (!player)
            return false;
        if (words.empty())
        {
            handler->SendErrorMessage("mwinv adopttest: no item spec (<entry>, <entry>@<slot> or <entry>:<i>:<slot>)");
            return false;
        }

        struct Spec { uint32 entry = 0; int32 parent = -1; uint8 slot = 0; };
        std::vector<Spec> specs;
        for (std::string_view word : words)
        {
            Spec spec;
            std::vector<std::string_view> parts = Acore::Tokenize(word, ':', true);
            std::string_view entryPart = parts.empty() ? word : parts[0];
            Optional<uint32> slotValue;
            if (parts.size() == 1)
            {
                std::size_t const at = word.find('@');
                if (at != std::string_view::npos)
                {
                    entryPart = word.substr(0, at);
                    slotValue = Acore::StringTo<uint32>(word.substr(at + 1));
                    if (!slotValue || *slotValue < INVENTORY_SLOT_BAG_START || *slotValue >= INVENTORY_SLOT_ITEM_END)
                    {
                        handler->SendErrorMessage("mwinv adopttest: '{}': the slot after @ must be 19 to 38", word);
                        return false;
                    }
                }
            }
            else if (parts.size() == 3)
            {
                Optional<uint32> parent = Acore::StringTo<uint32>(parts[1]);
                slotValue = Acore::StringTo<uint32>(parts[2]);
                if (!parent || *parent >= specs.size() || !slotValue || *slotValue >= MAX_BAG_SIZE)
                {
                    handler->SendErrorMessage("mwinv adopttest: '{}': <entry>:<i>:<slot> needs an earlier list item i and a slot below {}", word, uint32(MAX_BAG_SIZE));
                    return false;
                }
                spec.parent = int32(*parent);
            }
            else
            {
                handler->SendErrorMessage("mwinv adopttest: '{}' is not <entry>, <entry>@<slot> or <entry>:<i>:<slot>", word);
                return false;
            }
            Optional<uint32> entry = Acore::StringTo<uint32>(entryPart);
            if (!entry || !sObjectMgr->GetItemTemplate(*entry))
            {
                handler->SendErrorMessage("mwinv adopttest: '{}': no item template", word);
                return false;
            }
            spec.entry = *entry;
            spec.slot = uint8(slotValue.value_or(0));
            specs.push_back(spec);
        }

        // The source rows: new items in item_instance, written and waited for, the objects deleted (Prepare loads its own)
        std::vector<ObjectGuid::LowType> guids;
        CharacterDatabaseTransaction makeTrans = CharacterDatabase.BeginTransaction();
        for (Spec const& spec : specs)
        {
            Item* item = Item::CreateItem(spec.entry, 1, player);
            if (!item)
            {
                handler->SendErrorMessage("mwinv adopttest: item {} cannot be created", spec.entry);
                return false;
            }
            item->SaveToDB(makeTrans);
            guids.push_back(item->GetGUID().GetCounter());
            delete item;
        }
        if (!CharacterDatabase.AsyncCommitTransaction(makeTrans).m_future.get())
        {
            handler->SendErrorMessage("mwinv adopttest: the new items' rows could not be written");
            return false;
        }
        auto dropRows = [&]()
        {
            CharacterDatabaseTransaction dropTrans = CharacterDatabase.BeginTransaction();
            for (ObjectGuid::LowType guid : guids)
            {
                CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_ITEM_INSTANCE);
                stmt->SetData(0, guid);
                dropTrans->Append(stmt);
            }
            bool const dropped = CharacterDatabase.AsyncCommitTransaction(dropTrans).m_future.get();
            handler->PSendSysMessage("mwinv adopttest: the {} new item_instance rows {}", uint32(guids.size()), dropped ? "were deleted again" : "could NOT be deleted");
        };

        std::vector<MWClassInventoryAdoptItem> list;
        std::string listText;
        for (std::size_t i = 0; i < specs.size(); ++i)
        {
            MWClassInventoryAdoptItem item;
            item.itemGuid = guids[i];
            item.bagGuid = specs[i].parent >= 0 ? guids[specs[i].parent] : 0;
            item.slot = specs[i].slot;
            list.push_back(item);
            listText += Acore::StringFormat(" {}(entry {}, home {}/{})", item.itemGuid, specs[i].entry, item.bagGuid, uint32(item.slot));
        }
        handler->PSendSysMessage("mwinv adopttest {} {}: {}: list:{}", uint32(world), uint32(classId), player->GetName(), listText);

        static char const* const refusalNames[] = { "OK", "WAIT", "UNSAVED", "ERROR" };
        static char const* const modeNames[] = { "NONE", "LOADED", "ROWS" };
        static char const* const outcomeNames[] = { "HOME", "MOVED", "MAILED" };
        MWClassId const cls(world, classId);
        MWClassInventoryAdoptPlan plan;
        std::string refusal;
        if (!player->PrepareAdoptClassInventoryItems(cls, list, plan, &refusal))
        {
            handler->PSendSysMessage("mwinv adopttest: Prepare refused: {}: {}", refusalNames[std::min<uint32>(plan.refusal, 3)], refusal);
            dropRows();
            SendMWInvCheck(handler, player, "adopttest");
            return true;
        }
        handler->PSendSysMessage("mwinv adopttest: Prepare OK: mode {}, key {}, inventory {}, {} mails", modeNames[std::min<uint32>(plan.mode, 2)], plan.key,
            uint32(plan.inventory), uint32(plan.mailIds.size()));
        for (MWClassInventoryAdoptPlaced const& placed : plan.placed)
            handler->PSendSysMessage("  item {} (entry {}): {} bag {} slot {}{}", placed.itemGuid, placed.itemEntry, outcomeNames[std::min<uint32>(placed.outcome, 2)],
                placed.bagGuid, uint32(placed.slot), placed.outcome == MW_ADOPT_MAILED ? Acore::StringFormat(" (mail {})", plan.mailIds[placed.mailIndex]) : std::string());
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->AppendCarriedRowLock(trans);
        player->AppendAdoptClassInventoryItems(plan, trans);
        if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
        {
            handler->PSendSysMessage("mwinv adopttest: the commit failed: the plan is dropped, nothing in memory changed");
            plan.Clear();
            dropRows();
            SendMWInvCheck(handler, player, "adopttest");
            return true;
        }
        player->FinishAdoptClassInventoryItems(plan);
        handler->PSendSysMessage("mwinv adopttest: committed and finished");
        SendMWInvCheck(handler, player, "adopttest");
        return true;
    }

    // Stage 9 chunk 9.1: .mwinv nosave [player]: this character is never saved again in this session, so a server stop (which saves every character) leaves
    // the database as the last save left it: a stand-in for a crash between a change and its save (research 13 section 10.3, 9.1 (c))
    static bool HandleMWInvNoSaveCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!IsMWTestToolAllowed(handler, "nosave"))
            return false;
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        player->SetSaveSuppressedForTest();
        handler->PSendSysMessage("mwinv nosave: {} is not saved again until it logs in again (a stand-in for a server crash)", player->GetName());
        return true;
    }

    // Stage 9 chunk 9.1: .mwinv packet <opcode> <hex bytes> [player]: one client packet of the item opcodes that name a place, queued on the character's
    // session as the client's would be (the real handler runs at the session's next update).  Research 13 section 10.3, 9.1 (h): every packet naming bag
    // bytes 91 to 110 must be refused with nothing changed
    static bool HandleMWInvPacketCommand(ChatHandler* handler, uint32 opcode, std::string hex, Optional<PlayerIdentifier> playerTarget)
    {
        if (!IsMWTestToolAllowed(handler, "packet"))
            return false;
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        static uint32 const allowed[] = { CMSG_USE_ITEM, CMSG_OPEN_ITEM, CMSG_READ_ITEM, CMSG_AUTOEQUIP_ITEM, CMSG_AUTOSTORE_BAG_ITEM, CMSG_SWAP_ITEM, CMSG_SWAP_INV_ITEM,
            CMSG_SPLIT_ITEM, CMSG_DESTROYITEM, CMSG_SET_TRADE_ITEM, CMSG_WRAP_ITEM, CMSG_AUTOSTORE_BANK_ITEM, CMSG_AUTOBANK_ITEM,
            CMSG_AUTOEQUIP_ITEM_SLOT,   // chunk 9.2a: the by-guid equip (an item GetItemByGuid finds in a held inventory)
            CMSG_MW_INVENTORY_SELECT, CMSG_MW_INVENTORY_MOVE,       // chunk 9.3: the two requests the client's selector will send (chunk 9.5)
            CMSG_MW_INVENTORY_MOVE_ALL,     // T172: the bulk move (two in a second, a stale world byte)
            CMSG_MW_EQ_AA_REQUEST, CMSG_MW_EQ_AA_APPLY,   // CORE-QUEUE 8a (research 34 D1640): the progression messages, as the AA screen will send them
            CMSG_MW_PROGRESSION_REQUEST,                  // CORE-QUEUE 8c (research 35 D1822): the summary request, as the Progression screen will send it
            CMSG_MW_EQUIP_SET,                            // MW-DEV 67a: the equipment set request, as C12's set bar will send it (67b, 67c)
            CMSG_MW_CLASS_PAIR, CMSG_MW_CLASS_SWITCH,     // MW-DEV 68a: the saved pair request and a pair for another place, as the class book will send them (68c, 68d)
            CMSG_ITEM_REFUND,       // chunk 9.8: a refund of an item the client will not refund (a banked one), the way a modified client would send it
            // Stage 10 chunk 10.11's fix batch: a battleground queue joined, its invitation answered and the battleground left, as the client's PvP
            // frame sends them (the border's queue proofs, D384), where its protected calls cannot be made from the test rig
            CMSG_BATTLEMASTER_JOIN, CMSG_BATTLEFIELD_PORT, CMSG_LEAVE_BATTLEFIELD };
        if (std::find(std::begin(allowed), std::end(allowed), opcode) == std::end(allowed))
        {
            handler->SendErrorMessage("mwinv packet: opcode 0x{:X} is not one of the item opcodes that name a place, a battleground queue's or a progression message", opcode);
            return false;
        }
        if (hex.size() % 2 != 0 || hex.size() > 512 || !player->GetSession() || !player->IsInWorld())
        {
            handler->SendErrorMessage("mwinv packet: an even number of hex digits (at most 256 bytes), for a character in the world");
            return false;
        }
        std::vector<uint8> bytes;
        for (std::size_t i = 0; i < hex.size(); i += 2)
        {
            Optional<uint32> value = Acore::StringTo<uint32>(hex.substr(i, 2), 16);
            if (!value)
            {
                handler->SendErrorMessage("mwinv packet: '{}' is not hex", hex.substr(i, 2));
                return false;
            }
            bytes.push_back(uint8(*value));
        }
        WorldPacket* packet = new WorldPacket(uint16(opcode), bytes.size());
        if (!bytes.empty())
            packet->append(bytes.data(), bytes.size());
        player->GetSession()->QueuePacket(packet);
        handler->PSendSysMessage("mwinv packet: opcode 0x{:X} with {} bytes queued on {}'s session", opcode, uint32(bytes.size()), player->GetName());
        return true;
    }

    // Stage 10 chunk 10.1: a class's line (mw_class_stage) as text: "0 Novice (0), 1 Swordman (1), ..., 5 Clown / Gypsy (4020, female 4021)"
    static std::string GetMWClassStagesText(MWClassId cls)
    {
        std::string text;
        for (MWClassStage const& stage : sMWClassMgr->GetClassStages(cls))
            text += Acore::StringFormat("{}{} {} ({}{})", text.empty() ? "" : ", ", uint32(stage.Step), stage.Name, stage.StageId,
                stage.StageIdFemale != 0 ? Acore::StringFormat(", female {}", stage.StageIdFemale) : std::string());
        return text.empty() ? std::string("none") : text;
    }

    // Stage 10 chunk 10.1: .mwclass registry [class]: the registry as the class switch engine sees it.  With no class, a line per world: its classes,
    // how many are offered (MWClassMgr::IsClassOffered) and why the others are not, its class handler, what the handler says of the classes' progress
    // and inventories, its lines and its game form handler.  With a class (a mw_class token of any world, else a name, the WoW class's first where
    // two worlds share one), that class's row, whether it is offered and why not, and its line.  Reads frozen startup data only
    static bool HandleMWClassRegistryCommand(ChatHandler* handler, Optional<std::string> className)
    {
        if (!className)
        {
            std::map<uint8, std::vector<MWClassId>> classesByWorld;
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                classesByWorld[cls.world].push_back(cls);
            handler->PSendSysMessage("mwclass registry: {} classes, {} class stage rows", uint32(sMWClassMgr->GetClassIds().size()), sMWClassMgr->GetClassStageRowCount());
            for (auto const& [world, classes] : classesByWorld)
            {
                uint32 offered = 0, owned = 0, noInventory = 0, withLine = 0;
                std::map<std::string, uint32> notOfferedReasons;
                for (MWClassId const& cls : classes)
                {
                    std::string const why = sMWClassMgr->GetClassNotOfferedReason(cls);
                    if (why.empty())
                        ++offered;
                    else
                        ++notOfferedReasons[why];
                    owned += sMWClassMgr->IsClassProgressOwnedByWorld(cls) ? 1 : 0;
                    noInventory += sMWClassMgr->DoesClassUseClassInventory(cls) ? 0 : 1;
                    withLine += sMWClassMgr->GetClassStages(cls).empty() ? 0 : 1;
                }
                std::string reasonText;
                for (auto const& [why, count] : notOfferedReasons)
                    reasonText += Acore::StringFormat("{}{} {}", reasonText.empty() ? "; not offered: " : ", ", count, why);
                MWClassWorldHandler const* worldHandler = sMWClassMgr->GetWorldHandler(world);
                MWGameFormHandler const* formHandler = sMWClassMgr->GetGameFormHandler(world);
                handler->PSendSysMessage("  world {} {}: {} classes, {} offered{}; class handler {}; {} owning their progress, {} with no class inventory, {} with a line; "
                    "game form handler {}", uint32(world), MWWorlds::GetWorldName(world), uint32(classes.size()), offered, reasonText,
                    worldHandler ? worldHandler->GetName() : "none", owned, noInventory, withLine, formHandler ? formHandler->GetName() : "none");
            }
            return true;
        }

        MWClassId target;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        {
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
            if (info && StringEqualI(*className, info->Token))
                target = cls;
        }
        if (!target.IsSet())
        {
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            {
                MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
                if (!info || !StringEqualI(*className, info->Name))
                    continue;
                if (!target.IsSet() || (target.world != MW_WORLD_AZEROTH && cls.world == MW_WORLD_AZEROTH))
                    target = cls;
            }
        }
        MWClassInfo const* info = target.IsSet() ? sMWClassMgr->GetClassInfo(target) : nullptr;
        if (!info)
        {
            handler->SendErrorMessage("mwclass registry: {} is not a class (a token such as RO_LORD_KNIGHT, Class_Blaster or EQ_MONK, or a name)", *className);
            return false;
        }
        std::string const notOffered = sMWClassMgr->GetClassNotOfferedReason(target);
        handler->PSendSysMessage("mwclass registry: {} ({}, {}) {} {}: flags {}, gender 0x{:X}, alignment 0x{:X}, role 0x{:X}, power 0x{:X}, max level {} (its own {}, world {}), "
            "stand-in {} (class byte {}), stat class {}", MWWorlds::GetWorldName(target.world), uint32(target.world), uint32(target.id), info->Token, info->Name, info->Flags,
            uint32(info->GenderMask), uint32(info->AlignmentMask), info->RoleMask, info->PowerMask, uint32(Player::GetClassMaxLevel(target)), uint32(info->MaxLevel),
            uint32(sMWClassMgr->GetWorldMaxLevel(target.world)), uint32(info->StandinWowClass), uint32(info->ClassByte), uint32(info->StatWowClass));
        handler->PSendSysMessage("  offered: {}; Primary gate {}; its world's handler: owns its progress {}, a class inventory {}; a new record starts at level {}",
            notOffered.empty() ? std::string("yes") : "NO, " + notOffered, sMWClassMgr->CanClassOfWorldBePrimary(target.world) ? "open" : "closed",
            sMWClassMgr->IsClassProgressOwnedByWorld(target) ? "yes" : "no", sMWClassMgr->DoesClassUseClassInventory(target) ? "yes" : "no",
            uint32(Player::GetNewClassStartLevel(target)));
        handler->PSendSysMessage("  line ({} steps): {}", uint32(sMWClassMgr->GetClassStages(target).size()), GetMWClassStagesText(target));
        return true;
    }

    // Research 37, retuned by feed50 (MWExperience.h): `.mwclass xp simulate <amount> [job] [classWorld classLevel]`: the Secondary's credit as
    // Player::AwardBodyExperience works it out (the same MWExperience::ComputeShare: SecondaryShare percent of the amount and of the job amount),
    // with the current MW.Experience.* keys.  Read by count: 1 amount; 2 amount job; 3 amount classWorld classLevel; 4 amount job classWorld
    // classLevel.  A class world other than 0 (WoW) and 5 (EverQuest) is read as one that owns its progress (base and job, no cap here: the
    // module caps).  The same-game rule (the award's world against the class's) is the entry's, not shown here.  Gives nothing
    static bool HandleMWClassXpSimulateCommand(ChatHandler* handler, uint32 amount, Optional<uint32> second, Optional<uint32> third,
        Optional<uint32> fourth)
    {
        uint32 job = 0;
        Optional<uint32> classWorld;
        Optional<uint32> classLevel;
        if (fourth)
        {
            job = second.value_or(0);
            classWorld = third;
            classLevel = fourth;
        }
        else if (third)
        {
            classWorld = second;
            classLevel = third;
        }
        else if (second)
            job = *second;

        if ((!amount && !job) || (classWorld && *classWorld >= MAX_MW_WORLDS) || (classWorld && (!classLevel || !*classLevel || *classLevel > 255)))
        {
            handler->SendErrorMessage("mwclass xp simulate: <amount> [job] [classWorld 0-{} classLevel 1-255] (amount or job above 0)",
                uint32(MAX_MW_WORLDS) - 1);
            return false;
        }
        MWXPConfig const& config = sMWExperience->GetConfig();
        handler->PSendSysMessage("mwclass xp simulate: amount {} job {}: SecondaryShare {}%, MaxLevelsPerAward {}, same game only (nothing is given; "
            "awards: {})", amount, job, config.secondaryShare, config.maxLevelsPerAward, sMWExperience->GateText());

        auto simulateOne = [&](bool owned, Optional<uint32> level, std::string const& who)
        {
            MWXPShareInput in;
            in.amount = double(amount);
            in.jobAmount = double(job);
            in.sharePct = config.secondaryShare;
            in.ownedProgress = owned;
            in.maxLevelsPerAward = config.maxLevelsPerAward;
            if (!owned && level)
            {
                // The class's bar; at its top (where the bar may be 0) the bar below, as the entry
                in.levelSpan = sObjectMgr->GetXPForLevel(uint8(std::min<uint32>(*level, 255)));
                if (!in.levelSpan && *level > 1)
                    in.levelSpan = sObjectMgr->GetXPForLevel(uint8(std::min<uint32>(*level - 1, 255)));
            }
            MWXPShareResult const result = MWExperience::ComputeShare(in);
            if (owned)
                handler->PSendSysMessage("  {}: credit {} base, {} job (uncapped: the module caps; at its max it takes 0)", who, result.base, result.job);
            else
                handler->PSendSysMessage("  {}: credit {}{} (a job amount never feeds it){}", who, result.base,
                    result.capped ? Acore::StringFormat(" (capped at {} of the bar {})", config.maxLevelsPerAward, in.levelSpan) : std::string(),
                    level ? Acore::StringFormat("; bar {}", in.levelSpan) : std::string(" (no level given: uncapped)"));
        };

        if (classWorld)
        {
            uint8 const earnerWorld = uint8(*classWorld);
            bool const owned = earnerWorld != MW_WORLD_AZEROTH && earnerWorld != MW_WORLD_NORRATH;
            simulateOne(owned, classLevel, Acore::StringFormat("Secondary of world {} ({}) at level {}", uint32(earnerWorld),
                MWWorlds::GetWorldName(earnerWorld), *classLevel));
        }
        else
        {
            simulateOne(false, Optional<uint32>(), "a WoW or EverQuest Secondary");
            simulateOne(true, Optional<uint32>(), "a Secondary whose world owns its progress (Ragnarok, City of Heroes)");
        }
        return true;
    }

    static bool HandleMWClassInfoCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        MWClassSet const& classSet = player->GetClassSet();
        handler->PSendSysMessage("mwclass {} ({}): roles {} {} (primary) and {} {} (secondary), alignment {} {}, class matrix {}, flags {}, active inventory {}, class byte {}",
            player->GetName(), player->GetGUID().GetCounter(), uint32(classSet.role), GetMWClassRoleName(classSet.role), uint32(classSet.secondaryRole),
            GetMWClassRoleName(classSet.secondaryRole), uint32(classSet.alignment), GetMWClassAlignmentName(classSet.alignment),
            player->HasClassMatrixAttributes() ? "in force" : "not in force (a role or the alignment is unset: the legacy rules apply)", classSet.flags,
            uint32(classSet.activeInventory), std::to_string(uint32(player->getClass())) + std::string(player->IsClassByteStandIn() ? " (a stand-in: not a class the character has)" : ""));
        static char const* const slotNames[MAX_MW_CLASS_SLOTS] = { "Primary", "Secondary", "Bonus" };
        for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        {
            MWActiveClass const& slot = classSet.slots[i];
            if (!slot.IsSet())
            {
                handler->PSendSysMessage("  {}: none", slotNames[i]);
                continue;
            }
            // Stage 3b-1: a slot's own level and the level it plays at (Player::GetClassRealLevel / GetClassEffectiveLevel)
            handler->PSendSysMessage("  {}: world {} {}, class {} {}, key {}, real level {}, effective level {}, xp {}, max level {}", slotNames[i], uint32(slot.cls.world),
                MWWorlds::GetWorldName(slot.cls.world), uint32(slot.cls.id), slot.info ? slot.info->Name : std::string("(not in mw_class)"), slot.key,
                uint32(player->GetClassRealLevel(i)), uint32(player->GetClassEffectiveLevel(i)), player->GetClassRealXP(i), uint32(Player::GetClassMaxLevel(slot.cls)));
            // Stage 10 chunk 10.1: the class's line, for a class that has one (a Ragnarok class; no line is printed for any other)
            if (!sMWClassMgr->GetClassStages(slot.cls).empty())
                handler->PSendSysMessage("    line: {}", GetMWClassStagesText(slot.cls));
        }
        // Stage 5 (chunk 5.3, D53): each active WoW class's talent points
        handler->PSendSysMessage("  talent points (active spec {} of {}): {}", uint32(player->GetActiveSpec()), uint32(player->GetSpecsCount()), GetMWClassTalentPointsText(player));
        handler->PSendSysMessage("  Primary's talent hold level {}{}; a new class starts at level {} (a Death Knight at {})", uint32(player->GetClassTalentHoldLevel()),
            (classSet.flags & MW_CHARACTER_FLAG_TALENT_HOLD_CARRIED) != 0 ? " (pre-rewrite hold carried over)" : " (pre-rewrite hold not carried over yet)",
            uint32(Player::GetNewClassStartLevel(MWClassId(MW_WORLD_AZEROTH, CLASS_WARRIOR))), uint32(Player::GetNewClassStartLevel(MWClassId(MW_WORLD_AZEROTH, CLASS_DEATH_KNIGHT))));
        handler->PSendSysMessage("  masks: WoW classes 0x{:X}, powers 0x{:X}, worlds 0x{:X}; mw_character_class rows: {}", classSet.activeWowClassMask,
            classSet.activePowerMask, classSet.activeWorldMask, uint32(classSet.records.size()));
        // Power step P4: the powers in play (a game identity form's mask replaces the classes'), the displayed power and the base mana
        handler->PSendSysMessage("  active powers 0x{:X} (form mask 0x{:X}), displayed power {} (default {}), base mana {}", player->GetActivePowerMask(),
            player->GetFormPowerMask(), uint32(player->getPowerType()), uint32(player->GetDefaultDisplayPower()), player->GetCreateMana());
        // Stage 10 chunk 10.2: the game form the core holds, beside the hook's answer (equal by construction), and the own values it keeps (the
        // regressions' filters skip this line: it names no level, slot or role)
        {
            uint8 const formWorld = player->GetGameFormWorld();
            MWGameFormOwnValues const& own = player->GetGameFormOwnValues();
            uint32 const endedAgo = player->GetGameFormEndedMSAgo();
            std::string powersText;
            for (uint32 i = 0; i < MW_STOCK_POWER_COUNT; ++i)
                powersText += Acore::StringFormat("{}{}", i == 0 ? "" : "/", own.powers[i]);
            handler->PSendSysMessage("  game form: {}; class abilities hook says {}; hold {}; last ended {}; own values kept: lv {}, xp {}, money {}, health {}, "
                "powers {}, power type {}", formWorld == MW_CLASS_WORLD_NONE ? std::string("none") : Acore::StringFormat("world {} {}", uint32(formWorld),
                MWWorlds::GetWorldName(formWorld)), sScriptMgr->OnPlayerCanUseClassAbilities(player) ? "usable (no form)" : "not usable (a form is on)",
                player->IsGameFormHeld() ? "on" : "off", endedAgo == 0xFFFFFFFF ? std::string("never") : Acore::StringFormat("{} ms ago", endedAgo),
                uint32(own.level), own.xp, own.money, own.health, powersText, uint32(own.powerType));
        }
        // Stage 3b-2: the world clamp of the Primary, and the play max of the world the character stands in (the regressions' filters skip this line:
        // it names no level)
        {
            uint8 const world = MapWorlds::GetWorldOfMap(player->GetMapId());
            uint8 const playMax = sMWClassMgr->GetWorldPlayMaxLevel(world);
            std::string const clampText = classSet.worldClampLevel != 0
                ? Acore::StringFormat("ON at {} (real {}) for world {}", uint32(classSet.worldClampLevel), uint32(classSet.ownLevel), uint32(classSet.worldClampWorld))
                : std::string("off");
            handler->PSendSysMessage("  world clamp: {}; map {} in world {} {}, play max {} ({})", clampText, player->GetMapId(), uint32(world),
                MWWorlds::GetWorldName(world), uint32(playMax), sMWClassMgr->GetWorldMaxLevelOverride(world) != 0 ? "the MW.World setting" :
                (playMax != 0 ? "mw_world" : "no limit"));
        }
        // Each row's import state (DESIGN.md B.0, stage 3a-3): native, imported, or not marked yet, and then whether switching to it would bring a
        // pre-rewrite profile over (blocking reads; nothing is written)
        std::vector<MWClassRecordRow> records = classSet.records;
        for (MWClassRecordRow const& row : records)
        {
            MWClassId cls(row.world, row.classId);
            bool active = false;
            for (MWActiveClass const& slot : classSet.slots)
                if (slot.IsSet() && slot.cls.world == row.world && slot.key == row.key)
                    active = true;
            std::string state;
            if ((row.flags & MW_CHARACTER_CLASS_FLAG_IMPORTED) != 0)
                state = "imported";
            else if ((row.flags & MW_CHARACTER_CLASS_FLAG_NATIVE) != 0)
                state = "native";
            else if (active)
                state = "not marked (active: its truth is the live tables)";
            else
                state = GetMWClassImportStateText(player, cls, row.key);
            // Stage 2c (D44): a held class the matrix closes is dormant (derived, never stored); the player's listings leave it out, GM tools mark it.
            // The Bonus is never put to the matrix (D43), so a dormant class can be the active Bonus; an active Primary or Secondary must never be
            bool const isBonus = classSet.slots[MW_CLASS_SLOT_BONUS].IsSet() && classSet.slots[MW_CLASS_SLOT_BONUS].cls == cls;
            bool activeChosen = false;
            for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
                if (classSet.slots[slot].IsSet() && classSet.slots[slot].cls.world == row.world && classSet.slots[slot].key == row.key)
                    activeChosen = true;
            std::string dormancy;
            if (player->IsClassRecordDormant(row))
                dormancy = Acore::StringFormat("; DORMANT (closed by the class matrix: {}){}", MWClassMgr::GetClassClosedReasonText(player->GetClassClosedReasons(cls)),
                    activeChosen ? " BUT ACTIVE AS PRIMARY OR SECONDARY (must not happen)" : (isBonus ? ", active as the Bonus (D43: the Bonus is never put to the matrix)" : ""));
            handler->PSendSysMessage("    ({}, {}) class {} {}, level {}, xp {}, flags {}, talent hold level {}: {}{}", uint32(row.world), row.key, uint32(row.classId),
                sMWClassMgr->GetClassName(cls), uint32(row.level), row.xp, row.flags, uint32(row.talentHoldLevel), state, dormancy);
        }
        std::string noSecondaryState;
        if ((classSet.flags & MW_CHARACTER_FLAG_NO_SECONDARY_MARKED) != 0)
            noSecondaryState = "marked";
        else if (!classSet.slots[MW_CLASS_SLOT_SECONDARY].IsSet())
            noSecondaryState = "not marked (active: its truth is the live tables)";
        else
            noSecondaryState = GetMWClassImportStateText(player, MWClassId(), 0);
        handler->PSendSysMessage("    no Secondary: {}", noSecondaryState);

        // What the world modules add (mod-everquest: its legacy secondary class beside the record's)
        for (MWClassMgr::InfoLineProvider provider : sMWClassMgr->GetInfoLineProviders())
        {
            std::vector<std::string> lines;
            provider(player, lines);
            for (std::string const& line : lines)
                handler->PSendSysMessage("  {}", line);
        }
        return true;
    }

    // MergedWorlds class ownership coverage (DESIGN.md appendix B.0): every spell and skill row of every character, live and parked by a world's
    // pre-rewrite tables, put in one bucket each.  An offline analysis of the characters database (synchronous queries, world thread): run it
    // from the console with nobody logged in
    enum MWClassCoverageBucket : uint8
    {
        MW_COVERAGE_CHARACTER_WIDE  = 0,    // Character-wide, and the legacy switch kept it too (MW_CHARACTER_WIDE_PRE_REWRITE_REASONS)
        MW_COVERAGE_CHARACTER_WIDE_NEW = 1, // Character-wide by a rule only the new engine has (languages, weapons, armor, generic, the Mounts and
                                            // Companions lines): the legacy switch parks it, the engine will leave it live
        MW_COVERAGE_WOW_CLASS       = 2,    // Owned by the character's WoW class
        MW_COVERAGE_HELD_CLASS      = 3,    // Owned by another class the character has (or the class the row is parked under)
        MW_COVERAGE_OTHER_CLASS     = 4,    // Owned only by classes the character does not have
        MW_COVERAGE_NOBODY          = 5,    // Owned by no class (it would stay live through a switch)
        MW_COVERAGE_UNKNOWN         = 6,    // No spell info / no skill line of that id
        MAX_MW_COVERAGE_BUCKETS     = 7
    };

    struct MWClassCoverageCharacter
    {
        MWClassId wowClass;
        std::vector<MWClassId> heldClasses;
    };

    struct MWClassCoverageListEntry
    {
        uint8 world = 0;
        std::set<uint32> guids;
        std::map<std::string, uint32> rowsBySource;
        uint32 rows = 0;
        uint32 reasons = 0;                     // MWCharacterWideReason bits, for the character-wide lists
    };

    struct MWClassCoverageTally
    {
        std::map<std::string, std::array<uint32, MAX_MW_COVERAGE_BUCKETS>> bySource;
        std::map<uint8, std::array<uint32, MAX_MW_COVERAGE_BUCKETS>> byWorld;
        std::map<uint8, std::map<uint32, uint32>> ownedRowsByWorldThenClass;   // Rows each class owns (MWClassId::Packed), by the row's world
        std::map<uint32, uint32> characterWideRowsByReason;                     // A row counts once for each of its reasons
        std::map<uint32, MWClassCoverageListEntry> nobody;                      // By spell or skill id
        std::map<uint32, MWClassCoverageListEntry> otherClass;
        std::map<uint32, MWClassCoverageListEntry> unknown;
        std::map<uint32, MWClassCoverageListEntry> newRuleOnly;                 // MW_COVERAGE_CHARACTER_WIDE_NEW
    };

    static char const* const* GetMWClassCoverageBucketNames()
    {
        static char const* const names[MAX_MW_COVERAGE_BUCKETS] = { "character-wide (legacy kept it too)", "character-wide (new rule only, legacy parks it)",
            "owned by its WoW class", "owned by another class it has", "owned only by a class it does not have", "owned by nobody", "unknown id" };
        return names;
    }

    static std::string GetMWClassCoverageClassName(MWClassId cls)
    {
        return Acore::StringFormat("{} {}", MWWorlds::GetWorldName(cls.world), sMWClassMgr->GetClassName(cls));
    }

    static std::string GetMWClassCoverageReasonNames(uint32 reasons)
    {
        static char const* const names[] = { "racial", "profession/riding", "module skill", "module spell", "mount", "companion", "language", "weapon", "armor", "generic" };
        std::string text;
        for (uint32 bit = 0; bit < std::size(names); ++bit)
        {
            if ((reasons & (1u << bit)) == 0)
                continue;
            if (!text.empty())
                text += ", ";
            text += names[bit];
        }
        return text;
    }

    static void TallyMWClassCoverageRow(MWClassCoverageTally& tally, std::string const& source, uint32 guid, uint32 id, uint8 world, bool known, uint32 characterWideReasons,
        std::vector<MWClassId> const& owners, MWClassCoverageCharacter const* character, MWClassId parkedClass)
    {
        uint8 bucket = MW_COVERAGE_NOBODY;
        if (!known)
            bucket = MW_COVERAGE_UNKNOWN;
        else if (characterWideReasons != 0)
            bucket = (characterWideReasons & MW_CHARACTER_WIDE_PRE_REWRITE_REASONS) != 0 ? MW_COVERAGE_CHARACTER_WIDE : MW_COVERAGE_CHARACTER_WIDE_NEW;
        else if (!owners.empty())
        {
            bucket = MW_COVERAGE_OTHER_CLASS;
            for (MWClassId const& owner : owners)
            {
                if (character && character->wowClass.IsSet() && owner == character->wowClass)
                {
                    bucket = MW_COVERAGE_WOW_CLASS;
                    break;
                }
                bool held = parkedClass.IsSet() && owner == parkedClass;
                if (character && std::find(character->heldClasses.begin(), character->heldClasses.end(), owner) != character->heldClasses.end())
                    held = true;
                if (held)
                    bucket = MW_COVERAGE_HELD_CLASS;
            }
        }

        if (tally.bySource.find(source) == tally.bySource.end())
            tally.bySource[source].fill(0);
        if (tally.byWorld.find(world) == tally.byWorld.end())
            tally.byWorld[world].fill(0);
        ++tally.bySource[source][bucket];
        ++tally.byWorld[world][bucket];

        if (bucket == MW_COVERAGE_CHARACTER_WIDE || bucket == MW_COVERAGE_CHARACTER_WIDE_NEW)
        {
            for (uint32 bit = 0; bit < 32; ++bit)
                if ((characterWideReasons & (1u << bit)) != 0)
                    ++tally.characterWideRowsByReason[1u << bit];
        }
        else
        {
            for (MWClassId const& owner : owners)
                ++tally.ownedRowsByWorldThenClass[world][owner.Packed()];
        }

        std::map<uint32, MWClassCoverageListEntry>* list = nullptr;
        if (bucket == MW_COVERAGE_NOBODY)
            list = &tally.nobody;
        else if (bucket == MW_COVERAGE_OTHER_CLASS)
            list = &tally.otherClass;
        else if (bucket == MW_COVERAGE_UNKNOWN)
            list = &tally.unknown;
        else if (bucket == MW_COVERAGE_CHARACTER_WIDE_NEW)
            list = &tally.newRuleOnly;
        if (list)
        {
            MWClassCoverageListEntry& entry = (*list)[id];
            entry.world = world;
            entry.reasons = characterWideReasons;
            entry.guids.insert(guid);
            ++entry.rowsBySource[source];
            ++entry.rows;
        }
    }

    static void SendMWClassCoverageTotals(ChatHandler* handler, char const* what, MWClassCoverageTally const& tally)
    {
        char const* const* bucketNames = GetMWClassCoverageBucketNames();
        for (auto const& sourcePair : tally.bySource)
        {
            uint32 total = 0;
            std::string line;
            for (uint8 bucket = 0; bucket < MAX_MW_COVERAGE_BUCKETS; ++bucket)
            {
                total += sourcePair.second[bucket];
                line += Acore::StringFormat("{}{} {}", bucket ? ", " : "", bucketNames[bucket], sourcePair.second[bucket]);
            }
            handler->PSendSysMessage("  {} {}: {} rows: {}", what, sourcePair.first, total, line);
        }
        for (auto const& worldPair : tally.byWorld)
        {
            uint32 total = 0;
            std::string line;
            for (uint8 bucket = 0; bucket < MAX_MW_COVERAGE_BUCKETS; ++bucket)
            {
                total += worldPair.second[bucket];
                line += Acore::StringFormat("{}{} {}", bucket ? ", " : "", bucketNames[bucket], worldPair.second[bucket]);
            }
            handler->PSendSysMessage("  {} of world {} {}: {} rows: {}", what, uint32(worldPair.first), MWWorlds::GetWorldName(worldPair.first), total, line);

            auto ownedItr = tally.ownedRowsByWorldThenClass.find(worldPair.first);
            if (ownedItr == tally.ownedRowsByWorldThenClass.end())
                continue;
            std::string ownedLine;
            for (auto const& classPair : ownedItr->second)
            {
                MWClassId cls(uint8(classPair.first >> 16), uint16(classPair.first & 0xFFFF));
                ownedLine += Acore::StringFormat("{}{} {}", ownedLine.empty() ? "" : ", ", GetMWClassCoverageClassName(cls), classPair.second);
            }
            handler->PSendSysMessage("    rows each class owns: {}", ownedLine);
        }
        std::string reasonLine;
        for (auto const& reasonPair : tally.characterWideRowsByReason)
            reasonLine += Acore::StringFormat("{}{} {}", reasonLine.empty() ? "" : ", ", GetMWClassCoverageReasonNames(reasonPair.first), reasonPair.second);
        handler->PSendSysMessage("  {} character-wide rows by reason: {}", what, reasonLine.empty() ? std::string("none") : reasonLine);
    }

    static std::vector<std::pair<uint32, MWClassCoverageListEntry const*>> SortMWClassCoverageList(std::map<uint32, MWClassCoverageListEntry> const& list)
    {
        std::vector<std::pair<uint32, MWClassCoverageListEntry const*>> sorted;
        for (auto const& entryPair : list)
            sorted.emplace_back(entryPair.first, &entryPair.second);
        std::sort(sorted.begin(), sorted.end(), [](std::pair<uint32, MWClassCoverageListEntry const*> const& left, std::pair<uint32, MWClassCoverageListEntry const*> const& right)
        {
            if (left.second->world != right.second->world)
                return left.second->world < right.second->world;
            if (left.second->guids.size() != right.second->guids.size())
                return left.second->guids.size() > right.second->guids.size();
            if (left.second->rows != right.second->rows)
                return left.second->rows > right.second->rows;
            return left.first < right.first;
        });
        return sorted;
    }

    static std::string GetMWClassCoverageRowText(MWClassCoverageListEntry const& entry)
    {
        std::string sources;
        for (auto const& sourcePair : entry.rowsBySource)
            sources += Acore::StringFormat("{}{} {}", sources.empty() ? "" : ", ", sourcePair.first, sourcePair.second);
        return Acore::StringFormat("{} characters, {} rows ({})", uint32(entry.guids.size()), entry.rows, sources);
    }

    static std::string GetMWClassCoverageSpellText(uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        std::string text = Acore::StringFormat("spell {} \"{}\"", spellId, spellInfo && spellInfo->SpellName[0] ? spellInfo->SpellName[0] : "?");
        std::string lines;
        SkillLineAbilityMapBounds bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        for (SkillLineAbilityMap::const_iterator itr = bounds.first; itr != bounds.second; ++itr)
        {
            SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(itr->second->SkillLine);
            lines += Acore::StringFormat("{}{} {} (category {}{})", lines.empty() ? "" : ", ", itr->second->SkillLine, skillLine ? skillLine->name[0] : "?",
                skillLine ? skillLine->categoryId : 0, itr->second->ClassMask ? Acore::StringFormat(", class mask {}", itr->second->ClassMask) : std::string());
        }
        text += Acore::StringFormat(" | lines: {}", lines.empty() ? std::string("none") : lines);
        if (GetTalentSpellCost(spellId) > 0)
            text += " | talent";
        return text;
    }

    static std::string GetMWClassCoverageSkillText(uint32 skillId)
    {
        SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(skillId);
        return Acore::StringFormat("skill {} \"{}\" (category {})", skillId, skillLine ? skillLine->name[0] : "?", skillLine ? skillLine->categoryId : 0);
    }

    static void WriteMWClassCoverageList(std::ofstream& file, char const* title, std::map<uint32, MWClassCoverageListEntry> const& list, bool spells, bool withOwners)
    {
        file << "\n== " << title << ": " << list.size() << " ids ==\n";
        for (auto const& entryPair : SortMWClassCoverageList(list))
        {
            std::string line = Acore::StringFormat("world {} {} | {} | {}", uint32(entryPair.second->world), MWWorlds::GetWorldName(entryPair.second->world),
                spells ? GetMWClassCoverageSpellText(entryPair.first) : GetMWClassCoverageSkillText(entryPair.first), GetMWClassCoverageRowText(*entryPair.second));
            if (withOwners)
            {
                std::vector<MWClassId> owners = spells ? sMWClassMgr->GetSpellOwners(entryPair.first) : sMWClassMgr->GetSkillOwners(entryPair.first);
                std::string ownerText;
                for (MWClassId const& owner : owners)
                    ownerText += Acore::StringFormat("{}{}", ownerText.empty() ? "" : ", ", GetMWClassCoverageClassName(owner));
                line += " | owners: " + ownerText;
            }
            if (entryPair.second->reasons != 0)
            {
                // What the world handlers would answer if character-wide did not win (MWClassMgr::ClassOwnsSpell answers no for these)
                std::string claimText;
                for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                {
                    MWClassWorldHandler const* worldHandler = sMWClassMgr->GetWorldHandler(cls.world);
                    if (worldHandler && (spells ? worldHandler->ClassOwnsSpell(cls.id, entryPair.first) : worldHandler->ClassOwnsSkill(cls.id, entryPair.first)))
                        claimText += Acore::StringFormat("{}{}", claimText.empty() ? "" : ", ", GetMWClassCoverageClassName(cls));
                }
                line += Acore::StringFormat(" | reasons: {} | handlers claim: {}", GetMWClassCoverageReasonNames(entryPair.second->reasons),
                    claimText.empty() ? std::string("none") : claimText);
            }
            file << line << "\n";
        }
    }

    static bool HandleMWClassCoverageCommand(ChatHandler* handler)
    {
        if (!sMWClassMgr->IsClassOwnershipBuilt())
        {
            handler->SendErrorMessage("mwclass coverage: class ownership is not built");
            return false;
        }

        // The worlds the registry has classes in, to find a Primary's Bonus with a Secondary of each
        std::set<uint8> classWorlds;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            classWorlds.insert(cls.world);

        // Every character: its WoW class (the class byte) and the classes it holds
        std::unordered_map<uint32, MWClassCoverageCharacter> characters;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, class FROM characters"))
        {
            do
            {
                Field* fields = result->Fetch();
                MWClassCoverageCharacter& character = characters[fields[0].Get<uint32>()];
                character.wowClass = MWClassId(MW_WORLD_AZEROTH, fields[1].Get<uint8>());
                character.heldClasses.push_back(character.wowClass);
            } while (result->NextRow());
        }
        // The class record (stage 2): its Primary and Secondary, and every class it has a row of
        std::map<std::tuple<uint32, uint8, uint32>, uint16> classIdByRecordKey;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, world, class_key, class_id FROM mw_character_class"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 guid = fields[0].Get<uint32>();
                MWClassId cls(fields[1].Get<uint8>(), fields[3].Get<uint16>());
                classIdByRecordKey[std::make_tuple(guid, cls.world, fields[2].Get<uint32>())] = cls.id;
                auto characterItr = characters.find(guid);
                if (characterItr != characters.end())
                    characterItr->second.heldClasses.push_back(cls);
            } while (result->NextRow());
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, primary_world, primary_key, secondary_world, secondary_key FROM mw_character"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 guid = fields[0].Get<uint32>();
                auto characterItr = characters.find(guid);
                if (characterItr == characters.end())
                    continue;
                for (uint8 slot = 0; slot < 2; ++slot)
                {
                    uint8 world = fields[1 + slot * 2].Get<uint8>();
                    uint32 key = fields[2 + slot * 2].Get<uint32>();
                    if (world == MW_CLASS_WORLD_NONE)
                        continue;
                    auto classIdItr = classIdByRecordKey.find(std::make_tuple(guid, world, key));
                    MWClassId cls(world, classIdItr != classIdByRecordKey.end() ? classIdItr->second : uint16(key));
                    characterItr->second.heldClasses.push_back(cls);
                    if (slot == 0)
                        characterItr->second.wowClass = world == MW_WORLD_AZEROTH ? cls : MWClassId();
                }
            } while (result->NextRow());
        }

        // What the world handlers add (mod-everquest: the legacy secondary class, and the parked legacy profiles' rows)
        MWClassCoverageInput input;
        for (uint32 world = 0; world < 256; ++world)
            if (MWClassWorldHandler const* worldHandler = sMWClassMgr->GetWorldHandler(uint8(world)))
                worldHandler->AddCoverageInput(input);
        for (auto const& guidPair : input.classesByGuid)
        {
            auto characterItr = characters.find(guidPair.first);
            if (characterItr != characters.end())
                characterItr->second.heldClasses.insert(characterItr->second.heldClasses.end(), guidPair.second.begin(), guidPair.second.end());
        }
        // The Bonus the character's WoW class gives with a Secondary of each world (Norrath: the legacy primary EQ class of the class map)
        for (auto& characterPair : characters)
        {
            if (!characterPair.second.wowClass.IsSet())
                continue;
            for (uint8 world : classWorlds)
            {
                MWClassId bonus = sMWClassMgr->GetBonusClass(characterPair.second.wowClass, MWClassId(world, 0));
                if (bonus.IsSet())
                    characterPair.second.heldClasses.push_back(bonus);
            }
        }

        // Live rows
        std::map<std::string, std::vector<MWClassCoverageRow>> spellRowsBySource = input.spellRowsBySource;
        std::map<std::string, std::vector<MWClassCoverageRow>> skillRowsBySource = input.skillRowsBySource;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, spell FROM character_spell"))
        {
            std::vector<MWClassCoverageRow>& rows = spellRowsBySource["character_spell"];
            do
            {
                MWClassCoverageRow row;
                row.guid = (*result)[0].Get<uint32>();
                row.id = (*result)[1].Get<uint32>();
                rows.push_back(row);
            } while (result->NextRow());
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, skill FROM character_skills"))
        {
            std::vector<MWClassCoverageRow>& rows = skillRowsBySource["character_skills"];
            do
            {
                MWClassCoverageRow row;
                row.guid = (*result)[0].Get<uint32>();
                row.id = (*result)[1].Get<uint16>();
                rows.push_back(row);
            } while (result->NextRow());
        }

        // A skill line's world: that of the first spell on it from another world than Azeroth (skills have no world of their own)
        std::unordered_map<uint32, uint8> skillWorlds;
        for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
        {
            SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
            if (!ability)
                continue;
            uint8 spellWorld = MWWorlds::GetSpellWorld(ability->Spell);
            uint8& skillWorld = skillWorlds[ability->SkillLine];
            if (skillWorld == MW_WORLD_AZEROTH && spellWorld != MW_WORLD_AZEROTH)
                skillWorld = spellWorld;
        }

        MWClassCoverageTally spellTally;
        std::unordered_map<uint32, std::vector<MWClassId>> spellOwners;
        for (auto const& sourcePair : spellRowsBySource)
        {
            for (MWClassCoverageRow const& row : sourcePair.second)
            {
                auto ownersItr = spellOwners.find(row.id);
                if (ownersItr == spellOwners.end())
                    ownersItr = spellOwners.emplace(row.id, sMWClassMgr->GetSpellOwners(row.id)).first;
                auto characterItr = characters.find(row.guid);
                TallyMWClassCoverageRow(spellTally, sourcePair.first, row.guid, row.id, MWWorlds::GetSpellWorld(row.id), sSpellMgr->GetSpellInfo(row.id) != nullptr,
                    sMWClassMgr->GetCharacterWideSpellReasons(row.id), ownersItr->second, characterItr != characters.end() ? &characterItr->second : nullptr, row.parkedClass);
            }
        }
        MWClassCoverageTally skillTally;
        for (auto const& sourcePair : skillRowsBySource)
        {
            for (MWClassCoverageRow const& row : sourcePair.second)
            {
                auto characterItr = characters.find(row.guid);
                auto skillWorldItr = skillWorlds.find(row.id);
                TallyMWClassCoverageRow(skillTally, sourcePair.first, row.guid, row.id, skillWorldItr != skillWorlds.end() ? skillWorldItr->second : uint8(MW_WORLD_AZEROTH),
                    sSkillLineStore.LookupEntry(row.id) != nullptr, sMWClassMgr->GetCharacterWideSkillReasons(row.id), sMWClassMgr->GetSkillOwners(row.id),
                    characterItr != characters.end() ? &characterItr->second : nullptr, row.parkedClass);
            }
        }

        handler->PSendSysMessage("mwclass coverage: {} characters", uint32(characters.size()));
        SendMWClassCoverageTotals(handler, "spells", spellTally);
        SendMWClassCoverageTotals(handler, "skills", skillTally);

        std::string path = sLog->GetLogsDir() + "mwclass_coverage.txt";
        std::ofstream file(path, std::ios::out | std::ios::trunc);
        if (!file.is_open())
        {
            handler->SendErrorMessage("mwclass coverage: cannot write {}", path);
            return false;
        }
        file << "MergedWorlds class ownership coverage (GM .mwclass coverage), " << characters.size() << " characters.\n"
            << "Each list: world, then by how many characters have the id, then rows.  \"rows\" counts live rows (character_spell, character_skills) and rows a world's\n"
            << "pre-rewrite tables park; a parked row counts the class it is parked under as held.  Owners are the classes whose world handler claims the id.\n";
        WriteMWClassCoverageList(file, "Spells owned by nobody (they would stay live through a switch)", spellTally.nobody, true, false);
        WriteMWClassCoverageList(file, "Spells owned only by a class the character does not have", spellTally.otherClass, true, true);
        WriteMWClassCoverageList(file, "Spell ids with no spell info", spellTally.unknown, true, false);
        WriteMWClassCoverageList(file, "Skill lines owned by nobody", skillTally.nobody, false, false);
        WriteMWClassCoverageList(file, "Skill lines owned only by a class the character does not have", skillTally.otherClass, false, true);
        WriteMWClassCoverageList(file, "Skill line ids with no SkillLine row", skillTally.unknown, false, false);
        WriteMWClassCoverageList(file, "Spells character-wide by a new rule only (the legacy switch parks them; the engine will leave them live)", spellTally.newRuleOnly, true, false);
        WriteMWClassCoverageList(file, "Skill lines character-wide by a new rule only (the legacy switch parks them; the engine will leave them live)", skillTally.newRuleOnly, false, false);
        file.close();
        handler->PSendSysMessage("mwclass coverage: lists written to {}", path);
        return true;
    }

    // Stage 2c (D44, D47): .mwclass role, alignment and attributes all go through Player::ChangeClassMatrixAttributes, the one entry point.  A change
    // that closes the active Primary or Secondary goes through with class switches (a closed Secondary dropped, a closed Primary to its fallback),
    // carried out at the target's next update; the values land with the last one.  This prints what was asked, what happens, and the values now
    static bool ApplyMWClassMatrixChange(ChatHandler* handler, char const* command, Player* player, uint8 primaryRole, uint8 secondaryRole, uint8 alignment)
    {
        std::string refusal;
        std::string outcome;
        if (!player->ChangeClassMatrixAttributes(primaryRole, secondaryRole, alignment, &refusal, &outcome))
        {
            handler->SendErrorMessage("mwclass {}: refused for {}: {}", command, player->GetName(), refusal);
            return false;
        }
        handler->PSendSysMessage("mwclass {}: {}: roles {} {} and {} {}, alignment {} {} asked: {}", command, player->GetName(), uint32(primaryRole), GetMWClassRoleName(primaryRole),
            uint32(secondaryRole), GetMWClassRoleName(secondaryRole), uint32(alignment), GetMWClassAlignmentName(alignment), outcome);
        handler->PSendSysMessage("mwclass {}: {} now has roles {} {} (primary) and {} {} (secondary), alignment {} {}{}", command, player->GetName(), uint32(player->GetRole()),
            GetMWClassRoleName(player->GetRole()), uint32(player->GetSecondaryRole()), GetMWClassRoleName(player->GetSecondaryRole()), uint32(player->GetAlignment()),
            GetMWClassAlignmentName(player->GetAlignment()), player->IsClassMatrixChangePending() ? " (the new values land with the class switch)" : "");
        return true;
    }

    // Stage 2b (D39): .mwclass role <primary> <secondary> [player]: both 0 (unset) or both set and different; the alignment stays
    static bool HandleMWClassRoleCommand(ChatHandler* handler, uint8 primaryRole, uint8 secondaryRole, Optional<PlayerIdentifier> playerTarget)
    {
        if (primaryRole >= MAX_MW_ROLES || secondaryRole >= MAX_MW_ROLES)
        {
            handler->SendErrorMessage("mwclass role <primary> <secondary>: 0 unset, 1 Heavy, 2 Light, 3 Caster, 4 Support (both set and different, or both 0)");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        return ApplyMWClassMatrixChange(handler, "role", player, primaryRole, secondaryRole, player->GetAlignment());
    }

    static bool HandleMWClassAlignmentCommand(ChatHandler* handler, uint8 alignment, Optional<PlayerIdentifier> playerTarget)
    {
        if (alignment >= MAX_MW_ALIGNMENTS)
        {
            handler->SendErrorMessage("mwclass alignment: 0 unset, 1 Good, 2 Neutral, 3 Evil");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        return ApplyMWClassMatrixChange(handler, "alignment", player, player->GetRole(), player->GetSecondaryRole(), alignment);
    }

    // Stage 2c: .mwclass attributes <primary role> <secondary role> <alignment> [player]: both roles and the alignment in one change (as an in-game
    // event would make it)
    static bool HandleMWClassAttributesCommand(ChatHandler* handler, uint8 primaryRole, uint8 secondaryRole, uint8 alignment, Optional<PlayerIdentifier> playerTarget)
    {
        if (primaryRole >= MAX_MW_ROLES || secondaryRole >= MAX_MW_ROLES || alignment >= MAX_MW_ALIGNMENTS)
        {
            handler->SendErrorMessage("mwclass attributes <primary role> <secondary role> <alignment>: roles 0 unset, 1 Heavy, 2 Light, 3 Caster, 4 Support (both set and different, or "
                "both 0); alignment 0 unset, 1 Good, 2 Neutral, 3 Evil");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        return ApplyMWClassMatrixChange(handler, "attributes", player, primaryRole, secondaryRole, alignment);
    }

    // Stage 2b (D41): .mwclass open [player]: every class of the registry, open or not to the character's gender, alignment and two roles as
    // they are now (MWClassMgr::IsClassOpenTo), with the reasons for a no.  The class switch engine asks this only when the two roles and the
    // alignment are all set; the first line says whether they are
    static bool HandleMWClassOpenCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        MWClassSet const& classSet = player->GetClassSet();
        uint8 const gender = player->GetNativeGender();
        handler->PSendSysMessage("mwclass open {} ({}): gender {}, alignment {}, roles {} and {}; the class switch engine {}", player->GetName(),
            player->GetGUID().GetCounter(), gender == GENDER_MALE ? "male" : (gender == GENDER_FEMALE ? "female" : "none"),
            GetMWClassAlignmentName(classSet.alignment), GetMWClassRoleName(classSet.role), GetMWClassRoleName(classSet.secondaryRole),
            player->HasClassMatrixAttributes() ? "asks this" : "does not ask this (a role or the alignment is unset)");
        uint32 openCount = 0;
        uint32 dormantCount = 0;
        uint32 offeredCount = 0;
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        {
            // Stage 10 chunk 10.1: only the classes a player could be offered (the Ragnarok and City of Heroes rows are not, while their worlds have no
            // class handler: .mwclass registry lists them)
            if (!sMWClassMgr->IsClassOffered(cls))
                continue;
            ++offeredCount;
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
            uint32 reasons = player->GetClassClosedReasons(cls);
            if (reasons == 0)
                ++openCount;
            // Stage 2c: the classes the character holds a record of (a WoW or EverQuest record's key is its class id), dormant when closed
            std::string held;
            for (MWClassRecordRow const& row : classSet.records)
            {
                if (row.world != cls.world || row.classId != cls.id)
                    continue;
                bool const dormant = player->IsClassRecordDormant(row);
                dormantCount += dormant ? 1 : 0;
                held = Acore::StringFormat(" [held, level {}{}]", uint32(row.level), dormant ? ", DORMANT" : "");
            }
            for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
                if (classSet.slots[slot].IsSet() && classSet.slots[slot].cls == cls)
                    held += slot == MW_CLASS_SLOT_PRIMARY ? " [Primary]" : (slot == MW_CLASS_SLOT_SECONDARY ? " [Secondary]" : " [Bonus]");
            handler->PSendSysMessage("  {} {} ({}, {}): {}{} [gender 0x{:X}, alignment 0x{:X}, role 0x{:X}]{}", MWWorlds::GetWorldName(cls.world),
                sMWClassMgr->GetClassName(cls), uint32(cls.world), uint32(cls.id), reasons == 0 ? "yes" : "no: ",
                MWClassMgr::GetClassClosedReasonText(reasons), uint32(info ? info->GenderMask : 0), uint32(info ? info->AlignmentMask : 0),
                info ? info->RoleMask : 0u, held);
        }
        handler->PSendSysMessage("mwclass open: {} of {} classes open; {} held classes dormant", openCount, offeredCount, dormantCount);
        // Stage 2c (D47): the class a change to these values would make the Primary if it closed the current one
        if (player->HasClassMatrixAttributes())
        {
            // Stage 5 (chunk 5.1, D61): a Secondary open under these values would be kept beside the fallback, so it is never picked
            MWActiveClass const& secondary = player->GetSecondaryClass();
            MWClassId fallback = player->FindFallbackPrimaryClass(classSet.role, classSet.secondaryRole, classSet.alignment,
                secondary.IsSet() && player->IsClassOpen(secondary.cls) ? secondary.cls : MWClassId());
            handler->PSendSysMessage("mwclass open: Primary fallback under these values: {}", fallback.IsSet() ? sMWClassMgr->GetClassName(fallback) : std::string("none"));
        }
        return true;
    }

    // MergedWorlds class system, stage 4 (chunk 4.2, D32): .mwclass primary <class> [player] changes an online character's Primary class through the
    // class switch engine, with the Secondary kept, no cast and no cooldown: the switch runs at the target's next update.  Stage 5b (chunk 5b.1,
    // research 10 section 7.4 item 8): <class> is read as .mwclass secondary reads it: a mw_class token of any world (EQ_MONK, PALADIN), else a class
    // name, the World of Warcraft class's first where two worlds share one (Paladin is WoW's; the EverQuest one by its token), else a WoW class id
    // (1 to 9, 11); case-insensitive; the key is the class id (D75).  The engine decides the rest: a class of a world the gate keeps closed is refused
    // (MWClassMgr::CanClassOfWorldBePrimary: Azeroth and, since chunk 5b.2, Norrath are open; since chunk 10.10 Midgard and Primal Earth too, their
    // handlers' CanBePrimary).  The Secondary is kept, so it is one change (.mwclass set changes both in one switch).  Every refusal reaches the target's chat from the engine;
    // this prints what it asked for and, when the target is not the GM's own character, the refusal
    static bool HandleMWClassPrimaryCommand(ChatHandler* handler, std::string className, Optional<PlayerIdentifier> playerTarget)
    {
        MWClassId target;
        bool const numeric = !className.empty() && std::all_of(className.begin(), className.end(), [](char c) { return c >= '0' && c <= '9'; });
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        {
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
            if (info && StringEqualI(className, info->Token))
                target = cls;
        }
        if (!target.IsSet() && numeric && className.size() <= 3)
        {
            uint32 const id = uint32(std::stoul(className));
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                if (cls.world == MW_WORLD_AZEROTH && cls.id == id)
                    target = cls;
        }
        if (!target.IsSet())
        {
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            {
                MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
                if (!info || !StringEqualI(className, info->Name))
                    continue;
                if (!target.IsSet() || (target.world != MW_WORLD_AZEROTH && cls.world == MW_WORLD_AZEROTH))
                    target = cls;
            }
        }
        if (!target.IsSet())
        {
            handler->SendErrorMessage("mwclass primary: {} is not a class (a token such as PALADIN or EQ_MONK, a name such as Paladin, or a World of Warcraft class id 1 to 9 or 11)", className);
            return false;
        }

        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        bool const isSelf = handler->GetSession() && handler->GetSession()->GetPlayer() == player;

        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        std::string const targetName = sMWClassMgr->GetClassName(target);
        if (primary.cls == target && primary.key == target.id)
        {
            std::string const text = Acore::StringFormat("Your Primary class is already |cff4CFF00{}|r.", targetName);
            if (!isSelf && player->GetSession())
                ChatHandler(player->GetSession()).SendSysMessage(text);
            handler->SendErrorMessage("mwclass primary: {}'s Primary class is already {}", player->GetName(), targetName);
            return false;
        }

        MWClassSwitchRequest request;
        request.primary = target;
        request.primaryKey = target.id;
        if (secondary.IsSet())
        {
            request.secondary = secondary.cls;
            request.secondaryKey = secondary.key;
        }
        handler->PSendSysMessage("mwclass primary: {} ({}): Primary {} to {} ({}, {}; class byte {}), Secondary {} kept", player->GetName(), player->GetGUID().GetCounter(),
            sMWClassMgr->GetClassName(primary.cls), targetName, MWWorlds::GetWorldName(target.world), uint32(target.id), uint32(sMWClassMgr->GetClassByte(target)),
            secondary.IsSet() ? sMWClassMgr->GetClassName(secondary.cls) : std::string("none"));

        std::string refusal;
        if (!player->BeginClassSwitch(request, 0, &refusal))
        {
            if (isSelf)
                handler->SetSentErrorMessage(true);
            else
                handler->SendErrorMessage("mwclass primary: refused: {}", refusal);
            return false;
        }
        handler->PSendSysMessage("mwclass primary: {} changes at its next update", player->GetName());
        return true;
    }

    // MergedWorlds class system, stage 5 (chunk 5.1; research 10 section 5.2 step 1): .mwclass secondary <class|none> [player] changes an online
    // character's Secondary through the class switch engine with the Primary kept, no cast and no cooldown: the switch runs at the target's next
    // update, as mod-everquest's .class change runs it once its cast landed (it builds the same request: the Primary as it is, the Secondary
    // (world, class id) with the class id as its key).  <class> is none, a mw_class token of any world (EQ_MONK, MAGE), else a class name, the
    // World of Warcraft class's first where two worlds share one (Warrior, Paladin, Rogue, Shaman and Druid are WoW's; the EverQuest ones by
    // their token), else a WoW class id; case-insensitive.  The engine decides the rest, as for .class change: an EverQuest class goes to
    // mod-everquest's Norrath handler (its secondary list while the roles and alignment are not all set, a legacy profile to bring over), and the
    // engine refuses the Primary's own class.  Since chunk 5.2 a WoW class may be the Secondary (Player::_CheckSecondaryClassRequest: not the Death
    // Knight until chunk 5.4; the class matrix decides for a character with roles and alignment set, and with them unset this command is the only
    // way to one, D68).  Every refusal reaches the target's chat from the engine; this
    // prints what it asked for and, when the target is not the GM's own character, the refusal.  The world thread (a command)
    static bool HandleMWClassSecondaryCommand(ChatHandler* handler, std::string className, Optional<PlayerIdentifier> playerTarget)
    {
        bool const none = StringEqualI(className, "none");
        MWClassId target;
        if (!none)
        {
            bool const numeric = !className.empty() && std::all_of(className.begin(), className.end(), [](char c) { return c >= '0' && c <= '9'; });
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            {
                MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
                if (info && StringEqualI(className, info->Token))
                    target = cls;
            }
            if (!target.IsSet() && numeric && className.size() <= 3)
            {
                uint32 const id = uint32(std::stoul(className));
                for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                    if (cls.world == MW_WORLD_AZEROTH && cls.id == id)
                        target = cls;
            }
            if (!target.IsSet())
            {
                for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                {
                    MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
                    if (!info || !StringEqualI(className, info->Name))
                        continue;
                    if (!target.IsSet() || (target.world != MW_WORLD_AZEROTH && cls.world == MW_WORLD_AZEROTH))
                        target = cls;
                }
            }
            if (!target.IsSet())
            {
                handler->SendErrorMessage("mwclass secondary: {} is not a class (none, a token such as EQ_MONK or MAGE, a name such as Bard, or a World of Warcraft class id)",
                    className);
                return false;
            }
        }

        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        bool const isSelf = handler->GetSession() && handler->GetSession()->GetPlayer() == player;

        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        MWClassSwitchRequest request;
        request.primary = primary.cls;
        request.primaryKey = primary.key;
        if (!none)
        {
            request.secondary = target;
            request.secondaryKey = target.id;
        }
        handler->PSendSysMessage("mwclass secondary: {} ({}): Secondary {} to {} ({}, {}), Primary {} kept", player->GetName(), player->GetGUID().GetCounter(),
            secondary.IsSet() ? sMWClassMgr->GetClassName(secondary.cls) : std::string("none"), none ? std::string("none") : sMWClassMgr->GetClassName(target),
            none ? std::string("-") : std::string(MWWorlds::GetWorldName(target.world)), none ? 0u : uint32(target.id), sMWClassMgr->GetClassName(primary.cls));

        std::string refusal;
        if (!player->BeginClassSwitch(request, 0, &refusal))
        {
            if (isSelf)
                handler->SetSentErrorMessage(true);
            else
                handler->SendErrorMessage("mwclass secondary: refused: {}", refusal);
            return false;
        }
        handler->PSendSysMessage("mwclass secondary: {} changes at its next update", player->GetName());
        return true;
    }

    // Stage 10 chunk 10.10: a class named as the class commands read one: a mw_class token of any world (RO_LORD_KNIGHT, EQ_BARD, WARRIOR), else a class
    // name (the World of Warcraft class's first where two worlds share one), else a World of Warcraft class id; case-insensitive.  Unset: no such class
    static MWClassId FindMWClassForCommand(std::string const& className)
    {
        MWClassId target;
        bool const numeric = !className.empty() && std::all_of(className.begin(), className.end(), [](char c) { return c >= '0' && c <= '9'; });
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        {
            MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
            if (info && StringEqualI(className, info->Token))
                target = cls;
        }
        if (!target.IsSet() && numeric && className.size() <= 3)
        {
            uint32 const id = uint32(std::stoul(className));
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                if (cls.world == MW_WORLD_AZEROTH && cls.id == id)
                    target = cls;
        }
        if (!target.IsSet())
        {
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
            {
                MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
                if (!info || !StringEqualI(className, info->Name))
                    continue;
                if (!target.IsSet() || (target.world != MW_WORLD_AZEROTH && cls.world == MW_WORLD_AZEROTH))
                    target = cls;
            }
        }
        return target;
    }

    // MergedWorlds class system, stage 10 chunk 10.10 (MWDevNotes research 15a sections 2.3 and 9.1): .mwclass set <primary> <secondary|none> [player] sets
    // an online character's Primary and Secondary in ONE switch of the class switch engine (a swap, or both new): a request flagged bothSlots (no cast, no
    // cooldown), at the target's next update.  Either slot may also stay as it is (then it is an ordinary one-slot change).  The engine decides the rest:
    // the gate, the place's class rule (stage 10 chunk 10.11, D386: no longer a border request, so a Ragnarok or City of Heroes Primary only on its own
    // world's maps; the Secondary lock of T211 was dropped 2026-12-15, Nathan D10), the matrix, IsClassOffered, the handlers' CanSwitch; a Secondary
    // entering beside a new Primary with a pre-rewrite profile waiting is refused.  The Secondary is required (none drops it), so a player name is never read as a class.
    // Every refusal reaches the target's chat from the engine; this prints what it asked for and, when the target is not the GM's own character, the
    // refusal.  The world thread (a command)
    static bool HandleMWClassSetCommand(ChatHandler* handler, std::string primaryName, std::string secondaryName, Optional<PlayerIdentifier> playerTarget)
    {
        return MWClassSetForCommand(handler, primaryName, secondaryName, playerTarget, false);
    }

    // Stage 10 chunk 10.11's fix batch, a test tool: .mwclass forceset <primary> <secondary|none> [player] is .mwclass set flagged a GM forceset
    // (MWClassSwitchRequest::ignorePlace).  Since gate plan C1 (2026-12-15) the engine still asks the place's class rule (mw_world_rule) of the classes
    // entering, so forceset seats only what the place's rule allows (with the shipped rows an RO class only on a Midgard map, a CoH class only on a
    // Primal Earth map); T211's Secondary lock is gone (Nathan D10), so in core the flag skips nothing.  mod-rowow reads it as "a GM forceset" (Lane RO G5: let
    // through on a Ragnarok map out of the form).  Everything else of the engine is asked as for .mwclass set
    static bool HandleMWClassForceSetCommand(ChatHandler* handler, std::string primaryName, std::string secondaryName, Optional<PlayerIdentifier> playerTarget)
    {
        return MWClassSetForCommand(handler, primaryName, secondaryName, playerTarget, true);
    }

    // Stage 10 chunk 10.11's fix batch, a test tool: .mwclass refusereentry [player]: the target's next delayed teleport is refused at its re-entry
    // (Player::Update's end), right after OnPlayerBeforeTeleport, as a module's or a map's own refusal would come.  The world thread (a command)
    static bool HandleMWClassRefuseReentryCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        player->SetDebugRefuseReentry(true);
        handler->PSendSysMessage("mwclass refusereentry: {} ({}): the next delayed teleport's re-entry is refused", player->GetName(), player->GetGUID().GetCounter());
        return true;
    }

    // Lane Core classset31 step D (D10 = A), a test tool: .mwclass request <primary> <secondary|none> [player] makes the target's OWN class switch request,
    // as its client's /class or class selector sends it (CMSG_MW_CLASS_SWITCH for the place stood on): WorldSession::HandleMWClassSwitchRequest, the
    // opcode's whole handling after its cooldown (no cooldown here).  So the setting of the world stood on (MW.ClassSwitch.PlayerRequests.<world>), the
    // roles and alignment, the place's class rule, the in-place flag (MWClassSwitchRequest::inPlace: set by that handler alone, on a Midgard or Primal
    // Earth map with the form on or wanted) and the class change cast (MW.ClassSwitch.PlayerRequestSpell) are exactly the player's.  none drops the
    // Secondary, as the client's request does.  Every refusal reaches the target's chat and the server.mwclass log.  The world thread (a command), as
    // the opcode (PROCESS_THREADUNSAFE)
    static bool HandleMWClassRequestCommand(ChatHandler* handler, std::string primaryName, std::string secondaryName, Optional<PlayerIdentifier> playerTarget)
    {
        MWClassId const newPrimary = FindMWClassForCommand(primaryName);
        bool const noSecondary = StringEqualI(secondaryName, "none");
        MWClassId const newSecondary = noSecondary ? MWClassId() : FindMWClassForCommand(secondaryName);
        if (!newPrimary.IsSet() || (!noSecondary && !newSecondary.IsSet()))
        {
            handler->SendErrorMessage("mwclass request: {} is not a class (a token such as RO_LORD_KNIGHT, EQ_BARD or WARRIOR, a name, or a World of Warcraft class id; "
                "the Secondary may be none)", !newPrimary.IsSet() ? primaryName : secondaryName);
            return false;
        }

        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (!player->GetSession() || !player->IsInWorld())
        {
            handler->SendErrorMessage("mwclass request: {} is not in the world", player->GetName());
            return false;
        }
        handler->PSendSysMessage("mwclass request: {} ({}) asks for Primary {} and Secondary {} as its own request (map {}, form of world {}; see the server.mwclass log "
            "for the in-place flag)", player->GetName(), player->GetGUID().GetCounter(), sMWClassMgr->GetClassName(newPrimary),
            newSecondary.IsSet() ? sMWClassMgr->GetClassName(newSecondary) : std::string("none"), player->GetMapId(), uint32(player->GetGameFormWorld()));
        player->GetSession()->HandleMWClassSwitchRequest(newPrimary.world, newPrimary.id, newSecondary.IsSet() ? newSecondary.world : uint8(MW_CLASS_WORLD_NONE),
            newSecondary.IsSet() ? newSecondary.id : uint16(0), uint8(MW_CLASS_LIST_PLACE_NONE), uint8(MW_CLASS_LIST_PLACE_NONE));
        return true;
    }

    static bool MWClassSetForCommand(ChatHandler* handler, std::string const& primaryName, std::string const& secondaryName, Optional<PlayerIdentifier>& playerTarget,
        bool ignorePlace)
    {
        MWClassId const newPrimary = FindMWClassForCommand(primaryName);
        bool const noSecondary = StringEqualI(secondaryName, "none");
        MWClassId const newSecondary = noSecondary ? MWClassId() : FindMWClassForCommand(secondaryName);
        if (!newPrimary.IsSet() || (!noSecondary && !newSecondary.IsSet()))
        {
            handler->SendErrorMessage("mwclass set: {} is not a class (a token such as RO_LORD_KNIGHT, EQ_BARD or WARRIOR, a name, or a World of Warcraft class id; the "
                "Secondary may be none)", !newPrimary.IsSet() ? primaryName : secondaryName);
            return false;
        }

        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        bool const isSelf = handler->GetSession() && handler->GetSession()->GetPlayer() == player;

        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        // A class's record key is its class id in every world (D75, D362); a class kept in its slot keeps its own
        MWClassSwitchRequest request;
        request.primary = newPrimary;
        request.primaryKey = (primary.IsSet() && primary.cls == newPrimary) ? primary.key : uint32(newPrimary.id);
        if (newSecondary.IsSet())
        {
            request.secondary = newSecondary;
            request.secondaryKey = (secondary.IsSet() && secondary.cls == newSecondary) ? secondary.key : uint32(newSecondary.id);
        }
        request.bothSlots = true;
        request.ignorePlace = ignorePlace;
        handler->PSendSysMessage("mwclass set: {} ({}): Primary {} to {} ({}, {}; class byte {}), Secondary {} to {} (one switch{})", player->GetName(),
            player->GetGUID().GetCounter(), sMWClassMgr->GetClassName(primary.cls), sMWClassMgr->GetClassName(newPrimary), MWWorlds::GetWorldName(newPrimary.world),
            uint32(newPrimary.id), uint32(sMWClassMgr->GetClassByte(newPrimary)), secondary.IsSet() ? sMWClassMgr->GetClassName(secondary.cls) : std::string("none"),
            newSecondary.IsSet() ? sMWClassMgr->GetClassName(newSecondary) : std::string("none"), ignorePlace ? "; GM forceset: the place's rule still applies" : "");

        std::string refusal;
        if (!player->BeginClassSwitch(request, 0, &refusal))
        {
            if (isSelf)
                handler->SetSentErrorMessage(true);
            else
                handler->SendErrorMessage("mwclass set: refused: {}", refusal);
            return false;
        }
        handler->PSendSysMessage("mwclass set: {} changes at its next update", player->GetName());
        return true;
    }

    // Stage 5 (chunk 5.3, D53; research 10 section 5.3 item 8): the free and spent talent points of each active WoW class, for .mwclass info and
    // .mwclass talent.  The player's own state, read on the world thread while the maps are not updating (a command)
    static std::string GetMWClassTalentPointsText(Player* player)
    {
        std::string text;
        static char const* const slotNames[MAX_MW_CLASS_SLOTS] = { "Primary", "Secondary", "Bonus" };
        for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
        {
            MWActiveClass const& active = slot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : player->GetSecondaryClass();
            if (!active.IsSet() || active.cls.world != MW_WORLD_AZEROTH)
                continue;
            text += Acore::StringFormat("{}{} {}: {} free, {} spent, {} allowed", text.empty() ? "" : "; ", slotNames[slot], sMWClassMgr->GetClassName(active.cls),
                player->GetClassFreeTalentPoints(slot), player->GetUsedTalentPoints(slot), player->CalculateTalentsPoints(slot));
        }
        return text.empty() ? std::string("no active World of Warcraft class") : text;
    }

    // MergedWorlds class system, stage 5 (chunk 5.3, research 10 section 5.3 item 8): .mwclass talent <talent id> [rank] [player] spends talent
    // points as the player would (Player::LearnTalent, not in command mode: the talent's class must be an active WoW class, the points are that
    // class's, the tier and dependency rules apply), so a WoW Secondary's points can be spent before the client's talent screen can show its
    // trees (chunk 5.5b).  <talent id> is a Talent.dbc id; [rank] is the rank to reach, 1 to 5 (left out: the next rank).  Prints the talent's
    // rank and each class's points before and after; the player gets the talents packet and, for the Secondary, the class set.  Online only.  The
    // world thread (a command)
    static bool HandleMWClassTalentCommand(ChatHandler* handler, uint32 talentId, Optional<uint8> rank, Optional<PlayerIdentifier> playerTarget)
    {
        TalentEntry const* talentInfo = sTalentStore.LookupEntry(talentId);
        TalentTabEntry const* talentTab = talentInfo ? sTalentTabStore.LookupEntry(talentInfo->TalentTab) : nullptr;
        if (!talentTab)
        {
            handler->SendErrorMessage("mwclass talent: {} is not a talent (a Talent.dbc id)", talentId);
            return false;
        }
        uint8 maxRank = 0;
        for (uint8 i = 0; i < MAX_TALENT_RANK; ++i)
            if (talentInfo->RankID[i])
                maxRank = i + 1;

        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        auto currentRank = [player, talentInfo]() -> uint8
        {
            for (uint8 i = MAX_TALENT_RANK; i > 0; --i)
                if (talentInfo->RankID[i - 1] && player->HasTalent(talentInfo->RankID[i - 1], player->GetActiveSpec()))
                    return i;
            return 0;
        };
        uint8 const before = currentRank();
        uint8 const wanted = rank ? *rank : uint8(before + 1);
        if (wanted == 0 || wanted > maxRank)
        {
            handler->SendErrorMessage("mwclass talent: talent {} has ranks 1 to {} ({} has rank {})", talentId, uint32(maxRank), player->GetName(), uint32(before));
            return false;
        }

        uint8 const slot = player->GetTalentClassSlot(talentInfo->TalentTab);
        std::string const pointsBefore = GetMWClassTalentPointsText(player);
        player->LearnTalent(talentId, wanted - 1);
        player->SendTalentsInfoData(false);
        uint8 const after = currentRank();
        handler->PSendSysMessage("mwclass talent: {} ({}): talent {} (tab {}, class mask {}, {}) rank {} to {}: {}", player->GetName(), player->GetGUID().GetCounter(), talentId,
            talentInfo->TalentTab, talentTab->ClassMask, slot == MW_CLASS_SLOT_PRIMARY ? "the Primary's" : (slot == MW_CLASS_SLOT_SECONDARY ? "the Secondary's" : "no active WoW class's"),
            uint32(before), uint32(wanted), after == wanted ? "learned" : Acore::StringFormat("NOT learned (rank {} stays)", uint32(after)));
        handler->PSendSysMessage("mwclass talent: points before: {}", pointsBefore);
        handler->PSendSysMessage("mwclass talent: points after:  {}", GetMWClassTalentPointsText(player));
        // Stage 6 chunk 6.4a: the build the points went into (the slot's live build), or why LearnTalent refused a Primary version in the Secondary slot
        // (it tells the player the same line)
        if (slot == MW_CLASS_SLOT_PRIMARY || slot == MW_CLASS_SLOT_SECONDARY)
        {
            std::string refusal;
            if (!player->CanChangeTalentsOfSlot(slot, &refusal))
                handler->PSendSysMessage("mwclass talent: refused: {}", refusal);
            else
                handler->PSendSysMessage("mwclass talent: build {}", player->GetLiveTalentBuildKey(slot).ToString());
        }
        if (after != wanted)
        {
            // LearnTalent says nothing when it refuses (no points of that class, a tier or a dependency not met): the lines above are the answer
            handler->SetSentErrorMessage(true);
            return false;
        }
        return true;
    }

    // MergedWorlds class system, stage 6 chunk 6.4c: a glyph page's sockets of the active spec, as .mwclass build and .mwclass glyph print them
    static std::string GetMWClassGlyphPageText(Player* player, uint8 slot, uint32 const (&glyphs)[MW_GLYPH_PAGE_SOCKETS], bool selected)
    {
        std::string text;
        uint8 const openMask = player->GetGlyphPageOpenMask(slot);
        for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
        {
            GlyphSlotEntry const* glyphSlotEntry = sGlyphSlotStore.LookupEntry(player->GetGlyphSlot(socket));
            text += Acore::StringFormat(" [{} {} {}:", uint32(socket), glyphSlotEntry && glyphSlotEntry->TypeFlags ? "minor" : "major", (openMask & (1u << socket)) ? "open" : "closed");
            if (!glyphs[socket])
            {
                text += " empty]";
                continue;
            }
            GlyphPropertiesEntry const* glyphEntry = sGlyphPropertiesStore.LookupEntry(glyphs[socket]);
            uint32 const spellId = glyphEntry ? glyphEntry->SpellId : 0;
            text += Acore::StringFormat(" glyph {} spell {}, {}, aura {}]", glyphs[socket], spellId,
                selected ? (player->GetGlyphInEffect(slot, socket) == glyphs[socket] ? "in effect" : "NOT in effect") : "not selected",
                spellId && player->HasAura(spellId) ? "on" : "off");
        }
        return text;
    }

    static void PrintMWClassGlyphPages(ChatHandler* handler, Player* player)
    {
        uint8 const spec = player->GetActiveSpec();
        if (player->HasGlyphPage(MW_CLASS_SLOT_PRIMARY))
        {
            uint32 glyphs[MW_GLYPH_PAGE_SOCKETS];
            for (uint8 socket = 0; socket < MW_GLYPH_PAGE_SOCKETS; ++socket)
                glyphs[socket] = player->GetPageGlyph(MW_CLASS_SLOT_PRIMARY, socket, int8(spec));
            handler->PSendSysMessage("  glyphs, Primary {}: the stock page (character_glyphs), changeable, level {}, open 0x{:02X} (PLAYER_GLYPHS_ENABLED 0x{:02X}), spec {}:{}",
                sMWClassMgr->GetClassName(player->GetPrimaryClass().cls), uint32(player->GetGlyphPageLevel(MW_CLASS_SLOT_PRIMARY)), uint32(player->GetGlyphPageOpenMask(MW_CLASS_SLOT_PRIMARY)),
                player->GetUInt32Value(PLAYER_GLYPHS_ENABLED), uint32(spec), GetMWClassGlyphPageText(player, MW_CLASS_SLOT_PRIMARY, glyphs, true));
        }
        else
            handler->PSendSysMessage("  glyphs, Primary: no page (not a World of Warcraft class)");
        if (!player->HasGlyphPage(MW_CLASS_SLOT_SECONDARY))
            return;
        uint8 const selectedVersion = player->GetSecondaryGlyphVersion();
        std::string refusal;
        bool const changeable = player->CanChangeGlyphsOfSlot(MW_CLASS_SLOT_SECONDARY, &refusal);
        for (uint8 version : { uint8(MW_BUILD_VERSION_PRIMARY), uint8(MW_BUILD_VERSION_SECONDARY) })
        {
            MWGlyphPage const& page = player->GetSecondaryGlyphPage(version);
            bool const selected = version == selectedVersion;
            handler->PSendSysMessage("  glyphs, Secondary {}: {} page {} ({}{}), level {}, open 0x{:02X}, spec {}:{}", sMWClassMgr->GetClassName(player->GetSecondaryClass().cls),
                version == MW_BUILD_VERSION_PRIMARY ? "Primary (own)" : "Secondary", page.key.ToString(), selected ? "SELECTED, " : "not selected",
                selected ? (changeable ? std::string("changeable") : "NOT changeable: " + refusal) : std::string(), uint32(player->GetGlyphPageLevel(MW_CLASS_SLOT_SECONDARY)),
                uint32(player->GetGlyphPageOpenMask(MW_CLASS_SLOT_SECONDARY)), uint32(spec), GetMWClassGlyphPageText(player, MW_CLASS_SLOT_SECONDARY, page.glyphs[spec < MW_GLYPH_PAGE_SPECS ? spec : 0], selected));
        }
    }

    // MergedWorlds class system, stage 6 chunk 6.4c (MWDevNotes research 11a 9.2): .mwclass glyph <primary|secondary> <socket 0 to 5> <glyph id | 0>
    // [player] applies (or with 0 removes) a glyph on that slot's selected page through Player::SetGlyphInSocket, the function the glyph cast and
    // CMSG_REMOVE_GLYPH use (the same checks and refusals; the Secondary's page is socket number 6 to 11 there).  Prints the refusal text, then the
    // pages.  Online only; the world thread while no map updates (a command)
    static bool HandleMWClassGlyphCommand(ChatHandler* handler, std::string slotName, uint32 socket, uint32 glyphId, Optional<PlayerIdentifier> playerTarget)
    {
        if ((slotName != "primary" && slotName != "secondary") || socket >= MW_GLYPH_PAGE_SOCKETS)
        {
            handler->SendErrorMessage("mwclass glyph <primary|secondary> <socket 0 to 5> <glyph id (GlyphProperties.dbc) | 0 to remove> [player]");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        uint32 const socketIndex = socket + (slotName == "secondary" ? MW_GLYPH_PAGE_SOCKETS : 0);
        std::string reason;
        SpellCastResult const result = player->SetGlyphInSocket(socketIndex, glyphId, nullptr, &reason);
        if (result != SPELL_CAST_OK)
        {
            // The player hears it as a refused cast or removal would make him hear it
            if (player->GetSession())
                ChatHandler(player->GetSession()).SendSysMessage(reason);
            handler->SendErrorMessage("mwclass glyph: {} ({}): {} socket {} (socket number {}) glyph {} refused (cast result {}): {}", player->GetName(), player->GetGUID().GetCounter(),
                slotName, socket, socketIndex, glyphId, uint32(result), reason);
            PrintMWClassGlyphPages(handler, player);
            return false;
        }
        handler->PSendSysMessage("mwclass glyph: {} ({}): {} socket {} (socket number {}) glyph {}: done{}", player->GetName(), player->GetGUID().GetCounter(), slotName, socket, socketIndex,
            glyphId, reason.empty() ? std::string() : " (" + reason + ")");
        PrintMWClassGlyphPages(handler, player);
        return true;
    }

    // MergedWorlds class system, stage 6 chunk 6.4a (MWDevNotes research 11a section 9.2): .mwclass build [talents|glyphs primary|secondary] [player].
    // With no argument it prints, for each active WoW class, the slot, both versions' keys, which is selected for talents and for glyphs, whether
    // its talents can be changed, the level that counts, allowance, spent, free, the other version's spent and free, the live talents with their
    // aura on or off, the pick order of the live builds in the active spec, the held talents (none before chunk 6.4b), and the bytes the builds
    // message carries.  With arguments it flips the Secondary's toggle as the client's CMSG_MW_CLASS_BUILD_SET would (Player::SetClassBuildVersion:
    // the same function and refusals).  Online only.  The world thread while no map updates (a command), like the client's request
    static bool HandleMWClassBuildCommand(ChatHandler* handler, Optional<std::string> first, Optional<std::string> second, Optional<std::string> third)
    {
        std::string kindName;
        std::string versionName;
        std::string playerName;
        if (first && (*first == "talents" || *first == "glyphs"))
        {
            kindName = *first;
            if (!second || (*second != "primary" && *second != "secondary"))
            {
                handler->SendErrorMessage("mwclass build: {} wants primary or secondary: .mwclass build {} primary|secondary [player]", kindName, kindName);
                return false;
            }
            versionName = *second;
            if (third)
                playerName = *third;
        }
        else if (first)
        {
            playerName = *first;
            if (second)
            {
                handler->SendErrorMessage("mwclass build: .mwclass build [talents|glyphs primary|secondary] [player]");
                return false;
            }
        }

        Optional<PlayerIdentifier> playerTarget;
        if (!playerName.empty())
        {
            Player* named = ObjectAccessor::FindPlayerByName(playerName, false);
            if (!named)
            {
                handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
                return false;
            }
            playerTarget = PlayerIdentifier(*named);
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        if (!kindName.empty())
        {
            uint8 const kind = kindName == "talents" ? uint8(MW_CLASS_BUILD_KIND_TALENTS) : uint8(MW_CLASS_BUILD_KIND_GLYPHS);
            uint8 const version = versionName == "primary" ? uint8(MW_BUILD_VERSION_PRIMARY) : uint8(MW_BUILD_VERSION_SECONDARY);
            std::string reason;
            uint32 const startMS = getMSTime();
            if (!player->SetClassBuildVersion(MW_CLASS_SLOT_SECONDARY, kind, version, reason))
            {
                // The player hears it as the client's request would make him hear it
                if (player->GetSession())
                    ChatHandler(player->GetSession()).SendSysMessage(reason);
                handler->SendErrorMessage("mwclass build: {} ({}): {} {} refused: {}", player->GetName(), player->GetGUID().GetCounter(), kindName, versionName, reason);
                return false;
            }
            handler->PSendSysMessage("mwclass build: {} ({}): {} flipped to the {} version in {} ms", player->GetName(), player->GetGUID().GetCounter(), kindName, versionName,
                getMSTimeDiff(startMS, getMSTime()));
        }

        static char const* const slotNames[MAX_MW_CLASS_SLOTS] = { "Primary", "Secondary", "Bonus" };
        handler->PSendSysMessage("mwclass build: {} ({}), active spec {} of {}", player->GetName(), player->GetGUID().GetCounter(), uint32(player->GetActiveSpec()),
            uint32(player->GetSpecsCount()));
        uint8 const specMask = player->GetActiveSpecMask();
        bool anyClass = false;
        for (uint8 slot : { uint8(MW_CLASS_SLOT_PRIMARY), uint8(MW_CLASS_SLOT_SECONDARY) })
        {
            MWBuildKey const live = player->GetLiveTalentBuildKey(slot);
            if (live.world == MW_CLASS_WORLD_NONE)
                continue;
            anyClass = true;
            MWActiveClass const& active = slot == MW_CLASS_SLOT_PRIMARY ? player->GetPrimaryClass() : player->GetSecondaryClass();
            std::string refusal;
            bool const changeable = player->CanChangeTalentsOfSlot(slot, &refusal);
            uint32 const allowance = player->CalculateTalentsPoints(slot);
            if (player->HasTwoTalentVersions(slot))
            {
                MWActiveClass const& primary = player->GetPrimaryClass();
                MWBuildKey const own(active.cls.world, active.key);
                MWBuildKey const under(active.cls.world, active.key, primary.cls.world, primary.key);
                MWBuildKey const other = player->GetOtherTalentBuildKey(slot);
                MWClassBuildRow const* row = player->GetClassBuildRow(active.cls.world, active.key, primary.cls.world, primary.key);
                uint32 const otherSpent = player->GetParkedBuildPoints(other, specMask);
                uint32 const otherFree = (other == under && allowance > otherSpent) ? allowance - otherSpent : 0;
                handler->PSendSysMessage("  {} {}: two versions: Primary version {}, Secondary version {}; toggle row {}: talents on the {} version ({}), glyphs on the {} version",
                    slotNames[slot], sMWClassMgr->GetClassName(active.cls), own.ToString(), under.ToString(),
                    row ? Acore::StringFormat("({}, {}; {}, {}) talent_version {} glyph_version {}", uint32(row->world), row->key, uint32(row->underWorld), row->underKey,
                        uint32(row->talentVersion), uint32(row->glyphVersion)) : std::string("none (its own build is live)"),
                    player->GetSecondaryTalentVersion() == MW_BUILD_VERSION_SECONDARY ? "Secondary" : "Primary", changeable ? "changeable" : "NOT changeable: " + refusal,
                    row && row->glyphVersion == MW_BUILD_VERSION_SECONDARY ? "Secondary" : "Primary");
                handler->PSendSysMessage("  {} {}: live {}, level {} (own {}, the Primary's talent level {}), allowance {}, spent {}, free {}; the other version {} spent {}, free {} if selected",
                    slotNames[slot], sMWClassMgr->GetClassName(active.cls), live.ToString(), uint32(player->GetTalentLevelForSlot(slot)), uint32(player->GetClassRealLevel(slot)),
                    uint32(player->GetTalentLevelForSlot(MW_CLASS_SLOT_PRIMARY)), allowance, player->GetUsedTalentPoints(slot), player->GetClassFreeTalentPoints(slot), other.ToString(),
                    otherSpent, otherFree);
            }
            else
                handler->PSendSysMessage("  {} {}: one version, live {} ({}), level {}, allowance {}, spent {}, free {}", slotNames[slot], sMWClassMgr->GetClassName(active.cls),
                    live.ToString(), changeable ? "changeable" : "NOT changeable: " + refusal, uint32(player->GetTalentLevelForSlot(slot)), allowance, player->GetUsedTalentPoints(slot),
                    player->GetClassFreeTalentPoints(slot));

            // The live talents of the class, each with its rank and whether its rank spell's aura is on (a passive talent's effect).  Stage 6 chunk
            // 6.4b: and the rank in effect (PlayerTalent::effectSpell) with whether that spell's aura is on
            std::string talentsText;
            for (PlayerTalentMap::value_type const& talent : player->GetTalentMap())
            {
                if (talent.second->State == PLAYERSPELL_REMOVED || player->GetTalentSpellClassSlot(talent.first) != slot)
                    continue;
                TalentSpellPos const* talentPos = GetTalentSpellPos(talent.first);
                uint32 const effectSpell = talent.second->effectSpell;
                TalentSpellPos const* effectPos = effectSpell ? GetTalentSpellPos(effectSpell) : nullptr;
                talentsText += Acore::StringFormat(" {} (talent {} rank {}, spec mask {}, aura {}; in effect: {})", talent.first, talentPos ? talentPos->talent_id : 0u,
                    talentPos ? talentPos->rank + 1 : 0u, uint32(talent.second->specMask), player->HasAura(talent.first) ? "on" : "off",
                    effectSpell == talent.first ? std::string("the same") : (effectSpell ? Acore::StringFormat("rank {} {} aura {}", effectPos ? effectPos->rank + 1 : 0u, effectSpell,
                        player->HasAura(effectSpell) ? "on" : "off") : std::string("none")));
            }
            handler->PSendSysMessage("    live talents:{}", talentsText.empty() ? std::string(" none") : talentsText);
            std::string picksText;
            for (MWPickList const& list : player->GetTalentPickLists())
            {
                if (list.build != live || list.spec != player->GetActiveSpec())
                    continue;
                for (MWPickRow const& pick : list.rows)
                    picksText += Acore::StringFormat(" {}:{}r{}@{}", pick.seq, pick.entry, uint32(pick.rank), uint32(pick.levelTaken));
            }
            handler->PSendSysMessage("    pick order (seq:talent r rank @ level taken):{}", picksText.empty() ? std::string(" none") : picksText);
            // Stage 6 chunk 6.4b: the held talents of the live build (the last pass), as the builds message carries them
            std::string heldText;
            for (MWHeldTalent const& held : player->GetHeldTalents(slot))
                heldText += Acore::StringFormat(" talent {} at effective rank {} of {}, its next rank at level {};", held.talentId, uint32(held.effectiveRank), uint32(held.realRank),
                    uint32(held.levelOfNextRank));
            handler->PSendSysMessage("    held talents:{}", heldText.empty() ? std::string(" none") : heldText);
        }
        if (!anyClass)
            handler->PSendSysMessage("  no active World of Warcraft class: no talent builds");

        // Stage 6 chunk 6.4c: the glyph pages.  The Primary slot's page, and both pages of a WoW Secondary (its own and its Secondary page under the
        // Primary), each with its key, whether it is the selected one and can be changed, its level and open sockets, and per socket of the active
        // spec the glyph, its type, open or closed, in effect or not and its aura on or off
        PrintMWClassGlyphPages(handler, player);

        std::string parkedText;
        for (MWParkedTalentRow const& row : player->GetParkedTalentRows())
            parkedText += Acore::StringFormat(" {}:{}/{}", row.build.ToString(), row.spell, uint32(row.specMask));
        handler->PSendSysMessage("  parked talent rows (copy):{}", parkedText.empty() ? std::string(" none") : parkedText);

        WorldPacket data(SMSG_MW_CLASS_BUILDS, 64);
        player->BuildClassBuildsPacket(data);
        std::string hex;
        for (std::size_t i = 0; i < data.size(); ++i)
            hex += Acore::StringFormat("{}{:02X}", i == 0 ? "" : " ", uint32(data.contents()[i]));
        handler->PSendSysMessage("  SMSG_MW_CLASS_BUILDS ({} bytes{}): {}", uint32(data.size()),
            player->HasTwoTalentVersions(MW_CLASS_SLOT_SECONDARY) || player->HasHeldTalents() ? "" : "; not sent to this character: no WoW class in its Secondary slot and nothing held", hex);
        return true;
    }

    // =================================================================================================================================================
    // MergedWorlds class system, stage 6 chunk 6.1 (MWDevNotes research 11 section 9, "Chunk 6.1's three GM commands"; D107): the class-spell registry
    // and the learned record seen from a character (.mwclass spells), over the whole characters database (.mwclass spellcoverage), and a class's own
    // level set (.mwclass level).  The first two only read; nothing in them changes a character
    // =================================================================================================================================================

    static char const* GetMWClassSlotName(uint8 slot)
    {
        static char const* const names[MAX_MW_CLASS_SLOTS] = { "Primary", "Secondary", "Bonus" };
        return slot < MAX_MW_CLASS_SLOTS ? names[slot] : "none";
    }

    static std::string GetMWClassSpellName(uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        return spellInfo && spellInfo->SpellName[0] ? std::string(spellInfo->SpellName[0]) : std::string("(no spell info)");
    }

    // "Paladin 15 (item), Shadow Knight 9 (item)", or "none"
    static std::string GetMWClassSpellRowsText(uint32 spellId)
    {
        std::vector<MWClassSpellLevel> const* rows = sMWClassMgr->GetClassSpellLevels(spellId);
        if (!rows)
            return "none";
        std::string text;
        for (MWClassSpellLevel const& row : *rows)
            text += Acore::StringFormat("{}{} {} {} ({})", text.empty() ? "" : ", ", MWWorlds::GetWorldName(row.cls.world), sMWClassMgr->GetClassName(row.cls), uint32(row.level),
                MWClassMgr::GetClassSpellLevelFlagsText(row.flags));
        return text;
    }

    // The classes that own a spell and have no level row for it (rule 2's refusal), "" when none
    static std::string GetMWClassSpellOwnersWithoutRowText(uint32 spellId)
    {
        std::string text;
        for (MWClassId const& owner : sMWClassMgr->GetSpellOwners(spellId))
            if (sMWClassMgr->GetClassSpellLevel(owner, spellId) == 0)
                text += (text.empty() ? "" : ", ") + Acore::StringFormat("{} {}", MWWorlds::GetWorldName(owner.world), sMWClassMgr->GetClassName(owner));
        return text;
    }

    // .mwclass spells [player]: every spell of the online character's spell map and of its learned record, with its level rows, whether it is gated (and
    // if not, why) and the state it has or would have under the gate (research 11 sections 3.3 and 3.4; chunk 6.2 turns the gate on, so in chunk 6.1
    // "would"): a gated spell in the spell map that an active class has a row for would be taken into the learned record at the first login and then
    // be unlocked or locked; one no active class has a row for stays a live row (the fourth case, D88).  Spells of the map with no level row are listed
    // by id at the end.  Read only.  The world thread while no map updates (a command)
    // MW-DEV 75a (PLAN-75a section 5, Rev 1 MF1): .mwclass spellowners [name], an online player.  Reads only: builds through CollectSpellOwners and the
    // shared serializer (the same bytes SendSpellOwners would send), and never sends nor touches the cache or the mark.  The world thread, maps idle
    static bool HandleMWClassSpellOwnersCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        std::vector<MWSpellOwnerEntry> entries;
        std::array<MWSeatedAbilities, MAX_MW_CLASS_SLOTS> seated;
        std::vector<MWSeatedElsewhereEntry> elsewhere;
        player->CollectSpellOwners(entries, elsewhere, &seated);
        WorldPacket data(SMSG_MW_SPELL_OWNERS, 4 + MW_SPELL_OWNERS_ENTRY_SIZE * entries.size() + 3 + MW_SPELL_OWNERS_ELSEWHERE_SIZE * elsewhere.size());
        uint32 const written = Player::SerializeSpellOwners(entries, elsewhere, data);
        std::vector<uint8> bytes(data.contents(), data.contents() + data.size());
        uint32 const hash = Player::GetSpellOwnersHash(bytes);

        std::string countText = Acore::StringFormat("{} entries", written);
        if (entries.size() > written)
            countText += Acore::StringFormat(" (of {}: cut at {}, {} dropped)", uint32(entries.size()), uint32(MW_SPELL_OWNERS_MAX_ENTRIES), uint32(entries.size()) - written);
        std::string sentText = "last sent none";
        if (player->WasSpellOwnersSent())
        {
            std::vector<uint8> const& last = player->GetLastSpellOwnersPacket();
            sentText = Acore::StringFormat("last sent {} bytes hash {:08X} ({})", uint32(last.size()), Player::GetSpellOwnersHash(last), last == bytes ? "same" : "differs");
        }
        handler->PSendSysMessage("mwclass spellowners {} ({}): v{}, {}, {} bytes, hash {:08X}; {}, sends {}, dirty {}", player->GetName(), player->GetGUID().GetCounter(),
            uint32(MW_SPELL_OWNERS_PACKET_VERSION), countText, uint32(bytes.size()), hash, sentText, player->GetSpellOwnersSendCount(),
            player->IsSpellOwnersDirty() ? "yes" : "no");

        // Up to 20 "id name" items of a list, then "+N more"
        auto listText = [](std::vector<std::string> const& items) -> std::string
        {
            std::string text;
            for (std::size_t i = 0; i < items.size() && i < 20; ++i)
                text += (i ? ", " : "") + items[i];
            if (items.size() > 20)
                text += Acore::StringFormat(", +{} more", uint32(items.size() - 20));
            return text;
        };

        MWClassSet const& classSet = player->GetClassSet();
        std::array<std::vector<std::string>, MAX_MW_CLASS_SLOTS> slotItems;
        std::vector<std::string> charWideItems;
        std::vector<std::string> severalItems;
        std::vector<std::string> noOwnerItems;
        std::vector<std::string> closedTravelItems;     // 75b-TRAVEL: the world teleports that are not usable now, with their travel byte
        for (MWSpellOwnerEntry const& entry : entries)
        {
            std::string const item = Acore::StringFormat("{} {}", entry.spellId, GetMWClassSpellName(entry.spellId));
            uint32 owners = 0;
            for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
                if (entry.ownerMask & (1u << slot))
                {
                    slotItems[slot].push_back(item);
                    ++owners;
                }
            if (entry.travel != 0)
                closedTravelItems.push_back(Acore::StringFormat("{} (travel {})", item, uint32(entry.travel)));
            if (entry.charWide != 0)
                charWideItems.push_back(item);
            else if (owners >= 2)
                severalItems.push_back(Acore::StringFormat("{} (mask {})", item, uint32(entry.ownerMask)));
            else if (owners == 0)
                noOwnerItems.push_back(Acore::StringFormat("{} (world {})", item, MWWorlds::GetWorldName(entry.world)));
        }

        // Each slot line counts the entries with its bit set
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        {
            MWActiveClass const& active = classSet.slots[slot];
            if (!active.IsSet())
            {
                handler->PSendSysMessage("  slot {} {}: none", uint32(slot) + 1, GetMWClassSlotName(slot));
                continue;
            }
            handler->PSendSysMessage("  slot {} {} {} {}: {} entries{}{}", uint32(slot) + 1, GetMWClassSlotName(slot), MWWorlds::GetWorldName(active.cls.world),
                sMWClassMgr->GetClassName(active.cls), uint32(slotItems[slot].size()), slotItems[slot].empty() ? "" : ": ", listText(slotItems[slot]));
        }
        handler->PSendSysMessage("  character-wide {}{}{}", uint32(charWideItems.size()), charWideItems.empty() ? "" : ": ", listText(charWideItems));
        handler->PSendSysMessage("  several slots {}{}{}", uint32(severalItems.size()), severalItems.empty() ? "" : ": ", listText(severalItems));
        handler->PSendSysMessage("  no seated owner {}{}{}", uint32(noOwnerItems.size()), noOwnerItems.empty() ? "" : ": ", listText(noOwnerItems));
        handler->PSendSysMessage("  travel closed {}{}{}", uint32(closedTravelItems.size()), closedTravelItems.empty() ? "" : ": ", listText(closedTravelItems));

        // The handlers' notUsable lists (GetSeatedAbilities), whole; on the wire (75e) without the ones that have an entry
        std::string elsewhereText;
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        {
            MWActiveClass const& active = classSet.slots[slot];
            if (!active.IsSet())
                continue;
            MWSeatedAbilities const& abilities = seated[slot];
            std::vector<std::string> items;
            for (std::size_t i = 0; i < abilities.notUsable.size(); ++i)
            {
                uint8 const reason = i < abilities.reason.size() ? abilities.reason[i] : 0;
                items.push_back(Acore::StringFormat("{} {} (reason {})", abilities.notUsable[i], GetMWClassSpellName(abilities.notUsable[i]),
                    reason == 1 ? "another world" : (reason == 2 ? "not the class in use" : "unknown")));
            }
            elsewhereText += Acore::StringFormat("{}slot {} {} {}: {}{}{}", elsewhereText.empty() ? "" : "; ", uint32(slot) + 1, MWWorlds::GetWorldName(active.cls.world),
                sMWClassMgr->GetClassName(active.cls), uint32(items.size()), items.empty() ? "" : ": ", listText(items));
        }
        handler->PSendSysMessage("  seated elsewhere (module, those with an entry not on the wire): {}", elsewhereText.empty() ? "no seated class" : elsewhereText);
        // MW-DEV 75e: the block after the entries, by slot, and what building the list costs
        std::array<uint32, MAX_MW_CLASS_SLOTS> elsewhereCounts = { };
        for (MWSeatedElsewhereEntry const& entry : elsewhere)
            ++elsewhereCounts[entry.slot];
        handler->PSendSysMessage("  not usable here, on the wire {}{}: slot 1 {}, slot 2 {}, slot 3 {}", uint32(std::min<std::size_t>(elsewhere.size(), MW_SPELL_OWNERS_MAX_ELSEWHERE)),
            elsewhere.size() > MW_SPELL_OWNERS_MAX_ELSEWHERE ? Acore::StringFormat(" (of {})", uint32(elsewhere.size())) : std::string(), elsewhereCounts[0], elsewhereCounts[1], elsewhereCounts[2]);
        uint32 const builds = player->GetSpellOwnersBuildCount();
        handler->PSendSysMessage("  built {} times, {} us in all, {} us on average, {} us at most", builds, player->GetSpellOwnersBuildTime(),
            builds ? player->GetSpellOwnersBuildTime() / builds : 0, player->GetSpellOwnersBuildTimeMax());
        return true;
    }

    static bool HandleMWClassSpellsCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (!sMWClassMgr->IsClassSpellLevelsBuilt())
        {
            handler->SendErrorMessage("mwclass spells: the class spell levels are not built");
            return false;
        }

        MWClassSet const& classSet = player->GetClassSet();
        std::string gateText;
        for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        {
            MWActiveClass const& slot = classSet.slots[i];
            if (!slot.IsSet())
                continue;
            MWClassRecordRow const* row = player->GetClassRecord(slot.cls.world, slot.key);
            gateText += Acore::StringFormat("{}{} {} {}: real {}, effective {}, record peak {}, talent hold {}, gate level {}", gateText.empty() ? "" : "; ", GetMWClassSlotName(i),
                MWWorlds::GetWorldName(slot.cls.world), sMWClassMgr->GetClassName(slot.cls), uint32(slot.realLevel), uint32(slot.level), row ? uint32(row->peakLevel) : 0u,
                i == MW_CLASS_SLOT_PRIMARY ? uint32(classSet.talentHoldLevel) : (row ? uint32(row->talentHoldLevel) : 0u), uint32(player->GetClassSpellGateLevel(i)));
        }

        // The map's spells and the learned record's, once each, in id order
        std::set<uint32> spellIds;
        for (auto const& spellPair : player->GetSpellMap())
            if (spellPair.second->State != PLAYERSPELL_REMOVED)
                spellIds.insert(spellPair.first);
        for (auto const& learnedPair : player->GetLearnedClassSpells())
            if (learnedPair.second.saveState != MW_LEARNED_SPELL_REMOVED)
                spellIds.insert(learnedPair.first);

        handler->PSendSysMessage("mwclass spells {} ({}): {}", player->GetName(), player->GetGUID().GetCounter(), gateText);
        uint32 withRows = 0;
        uint32 gated = 0;
        uint32 unlocked = 0;
        uint32 locked = 0;
        uint32 dormant = 0;
        uint32 fourthCase = 0;
        std::string lockedIds;
        std::vector<uint32> withoutRows;
        for (uint32 spellId : spellIds)
        {
            bool const learned = player->HasLearnedClassSpell(spellId);
            if (!sMWClassMgr->GetClassSpellLevels(spellId) && !learned)
            {
                withoutRows.push_back(spellId);
                continue;
            }
            ++withRows;
            PlayerSpellMap::const_iterator mapItr = player->GetSpellMap().find(spellId);
            bool const inMap = mapItr != player->GetSpellMap().end() && mapItr->second->State != PLAYERSPELL_REMOVED;
            std::string where;
            if (inMap)
                where = mapItr->second->State == PLAYERSPELL_TEMPORARY ? "in the spell map (temporary)" : "in the spell map";
            if (learned)
                where += (where.empty() ? "" : ", ") + std::string("learned");
            uint32 refusal = sMWClassMgr->GetClassSpellGateRefusal(spellId);
            std::string stateText;
            if (refusal != 0)
            {
                std::string owners = (refusal & MW_CLASS_SPELL_GATE_OWNER_WITHOUT_ROW) != 0 ? GetMWClassSpellOwnersWithoutRowText(spellId) : std::string();
                stateText = Acore::StringFormat("not gated ({}{}): as today", MWClassMgr::GetClassSpellGateRefusalText(refusal), owners.empty() ? "" : ": " + owners);
            }
            else
            {
                ++gated;
                MWClassSpellStateInfo state = player->GetClassSpellState(spellId);
                std::string classText = state.slot < MAX_MW_CLASS_SLOTS ? Acore::StringFormat("{} {}", GetMWClassSlotName(state.slot),
                    sMWClassMgr->GetClassName(classSet.slots[state.slot].cls)) : std::string();
                // Stage 6 chunk 6.2: the gate is on, so a learned spell's state is what it is; a live row an active class has a row for is taken into
                // the record at the next load or class set change
                char const* adoptText = (inMap && !learned) ? "taken into the learned record at the next load and " : "";
                char const* wouldText = learned ? "" : "would be ";
                char const* wouldLockedText = learned ? "" : "WOULD BE ";
                switch (state.state)
                {
                    case MW_CLASS_SPELL_UNLOCKED:
                        ++unlocked;
                        stateText = Acore::StringFormat("gated; {}{}unlocked ({} plays at {}, its row {})", wouldText, adoptText, classText, uint32(state.gateLevel), uint32(state.rowLevel));
                        break;
                    case MW_CLASS_SPELL_LOCKED:
                        ++locked;
                        lockedIds += Acore::StringFormat(" {}", spellId);
                        stateText = Acore::StringFormat("gated; {}{}LOCKED until {} level {} (plays at {})", wouldLockedText, adoptText, classText, uint32(state.rowLevel), uint32(state.gateLevel));
                        break;
                    default:
                        if (inMap && !learned)
                        {
                            ++fourthCase;
                            stateText = "gated; no active class has a level row: taken into the learned record at the next load and dormant (D225; was the fourth case, D88)";
                        }
                        else
                        {
                            ++dormant;
                            stateText = learned ? "gated; dormant (no active class has a level row)" : "gated; would be dormant (no active class has a level row)";
                        }
                        break;
                }
            }
            handler->PSendSysMessage("  {} {}: rows {}; {}; {}", spellId, GetMWClassSpellName(spellId), GetMWClassSpellRowsText(spellId), where, stateText);
        }
        for (size_t i = 0; i < withoutRows.size(); i += 25)
        {
            std::string idText;
            for (size_t j = i; j < withoutRows.size() && j < i + 25; ++j)
                idText += Acore::StringFormat(" {}", withoutRows[j]);
            handler->PSendSysMessage("  no level rows ({} of {}):{}", uint32(std::min<size_t>(i + 25, withoutRows.size())), uint32(withoutRows.size()), idText);
        }
        handler->PSendSysMessage("mwclass spells: {} spells ({} in the learned record); {} with level rows or learned, {} gated: {} unlocked, {} locked{}{}, {} dormant, "
            "{} live rows of no active class still to be taken in (D225); {} without level rows", uint32(spellIds.size()), uint32(player->GetLearnedClassSpells().size()), withRows, gated, unlocked, locked,
            lockedIds.empty() ? "" : " (", lockedIds.empty() ? std::string() : lockedIds.substr(1) + ")", dormant, fourthCase, uint32(withoutRows.size()));
        return true;
    }

    // .mwclass level <primary|secondary> <level> [player] (D107): a class's own level.  The Primary's goes through the stock level change, exactly as GM
    // .character level does it for an online character (GiveLevel, InitTalentForLevel, PLAYER_XP 0, the same line to the player; above the hard-coded
    // maximum it is held to it).  The Secondary's through Player::SetClassRealLevel: the record takes the level with no experience in it and the same
    // seam as GiveClassXP's level change follows (levels worked out again, the class set sent, the world handler told); a world module's own experience
    // pool (mod-everquest's, until 37-E4) is not touched.  Nothing is written now: the next save writes it.  Stage 10 chunk 10.10b: a Primary whose world owns its progress (a Ragnarok or
    // City of Heroes class) is set by its own game, as its Secondary would be (Player::SetClassRealLevel: the handler's SetClassLevelByCore, whose report
    // moves the record first and the character's own level after it, quietly), never by GiveLevel.  The world thread while no map updates (a command)
    static bool HandleMWClassLevelCommand(ChatHandler* handler, std::string slotName, int32 level, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (slotName == "primary")
        {
            if (level < 1)
            {
                handler->SendErrorMessage("mwclass level primary: the level must be 1 or more");
                return false;
            }
            MWActiveClass const& ownedPrimary = player->GetPrimaryClass();
            if (ownedPrimary.IsSet() && sMWClassMgr->IsClassProgressOwnedByWorld(ownedPrimary.cls))
            {
                uint8 const oldOwnedLevel = player->GetClassRealLevel(MW_CLASS_SLOT_PRIMARY);
                std::string refusal;
                if (!player->SetClassRealLevel(MW_CLASS_SLOT_PRIMARY, uint8(std::min<int32>(level, 255)), &refusal))
                {
                    handler->SendErrorMessage("mwclass level primary: {} ({}): refused: {}", player->GetName(), player->GetGUID().GetCounter(), refusal);
                    return false;
                }
                handler->PSendSysMessage("mwclass level: {} ({}): Primary {} level {} -> {} by its own game (the record first; real {}, effective {})", player->GetName(),
                    player->GetGUID().GetCounter(), sMWClassMgr->GetClassName(ownedPrimary.cls), uint32(oldOwnedLevel), uint32(player->GetClassRealLevel(MW_CLASS_SLOT_PRIMARY)),
                    uint32(player->GetClassRealLevel(MW_CLASS_SLOT_PRIMARY)), uint32(player->GetClassEffectiveLevel(MW_CLASS_SLOT_PRIMARY)));
                return true;
            }
            if (level > DEFAULT_MAX_LEVEL)
                level = DEFAULT_MAX_LEVEL;
            // Stage 3b-2: the real level for the text when the world clamp holds it lower (GiveLevel lifts the clamp first)
            uint8 const oldLevel = player->GetUnclampedLevel();
            player->GiveLevel(uint8(level));
            player->InitTalentForLevel();
            player->SetUInt32Value(PLAYER_XP, 0);
            if (handler->needReportToTarget(player))
            {
                if (oldLevel == level)
                    ChatHandler(player->GetSession()).PSendSysMessage(LANG_YOURS_LEVEL_PROGRESS_RESET, handler->GetNameLink());
                else if (oldLevel < level)
                    ChatHandler(player->GetSession()).PSendSysMessage(LANG_YOURS_LEVEL_UP, handler->GetNameLink(), level);
                else
                    ChatHandler(player->GetSession()).PSendSysMessage(LANG_YOURS_LEVEL_DOWN, handler->GetNameLink(), level);
            }
            handler->PSendSysMessage("mwclass level: {} ({}): Primary {} level {} -> {} (real {}, effective {}), experience 0", player->GetName(), player->GetGUID().GetCounter(),
                sMWClassMgr->GetClassName(player->GetPrimaryClass().cls), uint32(oldLevel), uint32(player->GetLevel()), uint32(player->GetClassRealLevel(MW_CLASS_SLOT_PRIMARY)),
                uint32(player->GetClassEffectiveLevel(MW_CLASS_SLOT_PRIMARY)));
            return true;
        }
        if (slotName == "secondary")
        {
            uint8 const oldLevel = player->GetClassRealLevel(MW_CLASS_SLOT_SECONDARY);
            uint32 const oldXP = player->GetClassRealXP(MW_CLASS_SLOT_SECONDARY);
            std::string refusal;
            // A level outside 0 to 255 is asked as 0, which the setter turns down with the class's own range
            uint8 const asked = (level < 0 || level > 255) ? uint8(0) : uint8(level);
            if (!player->SetClassRealLevel(MW_CLASS_SLOT_SECONDARY, asked, &refusal))
            {
                handler->SendErrorMessage("mwclass level secondary: refused for {}: {}", player->GetName(), refusal);
                return false;
            }
            MWActiveClass const& secondary = player->GetClassSet().slots[MW_CLASS_SLOT_SECONDARY];
            handler->PSendSysMessage("mwclass level: {} ({}): Secondary {} {} level {} -> {} (effective {}), experience {} -> {}", player->GetName(), player->GetGUID().GetCounter(),
                MWWorlds::GetWorldName(secondary.cls.world), sMWClassMgr->GetClassName(secondary.cls), uint32(oldLevel), uint32(player->GetClassRealLevel(MW_CLASS_SLOT_SECONDARY)),
                uint32(player->GetClassEffectiveLevel(MW_CLASS_SLOT_SECONDARY)), oldXP, player->GetClassRealXP(MW_CLASS_SLOT_SECONDARY));
            return true;
        }
        handler->SendErrorMessage("mwclass level <primary|secondary> <level> [player]");
        return false;
    }

    // .mwclass spellcoverage: what the gate would do to every character of the characters database (research 11 section 9), written to a file.
    // A model of each character (its classes and their levels as the database holds them; for a character with no class set yet, what the stage 2
    // bootstrap would make of it), never a login.  Synchronous reads on the world thread that runs the command, as .mwclass coverage
    struct MWSpellCoverageCharacter
    {
        std::string name;
        uint8 level = 0;
        bool hasClassSet = false;
        MWActiveClass slots[MAX_MW_CLASS_SLOTS];
        uint8 own[MAX_MW_CLASS_SLOTS] = { };        // A slot class's own level for the gate (no hold by the Primary)
        uint8 gate[MAX_MW_CLASS_SLOTS] = { };       // Its gate level (the Secondary held by the Primary's)
        std::map<uint32, uint8> ownByClass;         // Every held class's own level for the gate, by MWClassId::Packed
        std::map<uint32, uint32> recordFlagsByClass; // The class records' flags, by MWClassId::Packed
        uint8 legacySecondary = 0;                  // A character with no class set: its pre-rewrite current secondary EQ class
    };

    struct MWSpellCoverageSourceTally
    {
        uint32 rows = 0;            // Rows of spells with level rows
        uint32 gatedRows = 0;
        uint32 adopted = 0;         // Would go into the learned record (live: an active class has a row; parked: the row's class has one)
        uint32 unlocked = 0;
        uint32 locked = 0;
        uint32 dormant = 0;
        uint32 fourthCase = 0;      // Live rows no active class has a row for: adopted and dormant at once since chunk 6.5b (D225; they stayed live rows before, D88)
        uint32 notAdopted = 0;      // Parked rows whose class has no row for the spell (or no class): stay parked
    };

    static std::string GetMWSpellCoverageClassesText(MWSpellCoverageCharacter const& character)
    {
        std::string text;
        for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
        {
            if (!character.slots[i].IsSet())
                continue;
            text += Acore::StringFormat("{}{} {} {} own {} gate {}", text.empty() ? "" : ", ", GetMWClassSlotName(i), MWWorlds::GetWorldName(character.slots[i].cls.world),
                sMWClassMgr->GetClassName(character.slots[i].cls), uint32(character.own[i]), uint32(character.gate[i]));
        }
        return text;
    }

    // MergedWorlds class system, stage 6 chunk 6.5 (W7, TODO T66): .mwclass skills [player], read only.  Each skill line of an online character, in id
    // order: the TRAINED value (what character_skills holds), the value it shows (the update field's, what the client draws), the value every roll
    // counts (Player::GetSkillValue: the shown value with its bonuses), the maximum, the range type, and "held" when the level holds the line below
    // its trained value (a line that goes by level shows and counts at most its maximum).  The world thread or the console
    static bool HandleMWClassSkillsCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;

        static char const* const rangeNames[] = { "language", "level", "mono", "rank", "none" };   // SkillRangeType's order
        std::map<uint32, SkillStatusData const*> lines;
        for (auto const& skillPair : player->GetSkillStatusMap())
            if (skillPair.second.uState != SKILL_DELETED)
                lines[skillPair.first] = &skillPair.second;

        uint32 heldCount = 0;
        handler->PSendSysMessage("mwclass skills {} ({}): level {}, a level's maximum {}, {} skill lines (trained / shown / counted of maximum)", player->GetName(),
            player->GetGUID().GetCounter(), uint32(player->GetLevel()), uint32(player->GetMaxSkillValueForLevel()), uint32(lines.size()));
        for (auto const& linePair : lines)
        {
            uint32 const skillId = linePair.first;
            SkillLineEntry const* skillLine = sSkillLineStore.LookupEntry(skillId);
            SkillRaceClassInfoEntry const* rcEntry = player->GetSkillRaceClassInfoForClasses(skillId);
            uint32 const range = rcEntry ? uint32(GetSkillRangeType(rcEntry)) : uint32(SKILL_RANGE_NONE);
            uint16 const trained = player->GetSkillTrainedValue(skillId);
            uint16 const shown = player->GetPureSkillValue(skillId);
            uint16 const counted = player->GetSkillValue(skillId);
            uint16 const maxValue = player->GetPureMaxSkillValue(skillId);
            bool const levelRanged = player->IsSkillHeldToMax(skillId, maxValue);
            bool const held = shown < trained;
            if (held)
                ++heldCount;
            handler->PSendSysMessage("  {} {}: trained {}, shown {}, counted {}, max {}; range {}{}{}{}", skillId, skillLine ? skillLine->name[0] : "?", trained, shown, counted,
                maxValue, range < 5 ? rangeNames[range] : "?", levelRanged ? ", goes by level" : "", (rcEntry && (rcEntry->Flags & SKILL_FLAG_ALWAYS_MAX_VALUE)) ? ", always at its maximum" : "",
                held ? ", HELD by the level" : "");
        }
        handler->PSendSysMessage("mwclass skills: {} lines held below their trained value", heldCount);
        return true;
    }

    static bool HandleMWClassSpellCoverageCommand(ChatHandler* handler, Optional<std::string> pathArg)
    {
        if (!sMWClassMgr->IsClassSpellLevelsBuilt())
        {
            handler->SendErrorMessage("mwclass spellcoverage: the class spell levels are not built");
            return false;
        }

        // Characters, their class records and class sets
        std::map<uint32, MWSpellCoverageCharacter> characters;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, name, class, level FROM characters"))
        {
            do
            {
                Field* fields = result->Fetch();
                MWSpellCoverageCharacter& character = characters[fields[0].Get<uint32>()];
                character.name = fields[1].Get<std::string>();
                character.slots[MW_CLASS_SLOT_PRIMARY].cls = MWClassId(MW_WORLD_AZEROTH, fields[2].Get<uint8>());
                character.slots[MW_CLASS_SLOT_PRIMARY].key = fields[2].Get<uint8>();
                character.level = fields[3].Get<uint8>();
            } while (result->NextRow());
        }
        std::map<std::tuple<uint32, uint8, uint32>, uint16> classIdByRecordKey;
        std::map<std::tuple<uint32, uint8, uint32>, uint8> recordOwnLevel;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, world, class_key, class_id, level, talent_hold_level, peak_level, flags FROM mw_character_class"))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 guid = fields[0].Get<uint32>();
                MWClassId cls(fields[1].Get<uint8>(), fields[3].Get<uint16>());
                uint8 own = std::max({ fields[4].Get<uint8>(), fields[5].Get<uint8>(), fields[6].Get<uint8>() });
                classIdByRecordKey[std::make_tuple(guid, cls.world, fields[2].Get<uint32>())] = cls.id;
                recordOwnLevel[std::make_tuple(guid, cls.world, fields[2].Get<uint32>())] = own;
                auto characterItr = characters.find(guid);
                if (characterItr == characters.end())
                    continue;
                characterItr->second.ownByClass[cls.Packed()] = own;
                characterItr->second.recordFlagsByClass[cls.Packed()] = fields[7].Get<uint32>();
            } while (result->NextRow());
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, primary_world, primary_key, secondary_world, secondary_key FROM mw_character"))
        {
            do
            {
                Field* fields = result->Fetch();
                auto characterItr = characters.find(fields[0].Get<uint32>());
                if (characterItr == characters.end())
                    continue;
                MWSpellCoverageCharacter& character = characterItr->second;
                character.hasClassSet = true;
                for (uint8 slot = 0; slot < 2; ++slot)
                {
                    uint8 world = fields[1 + slot * 2].Get<uint8>();
                    uint32 key = fields[2 + slot * 2].Get<uint32>();
                    if (world == MW_CLASS_WORLD_NONE)
                    {
                        character.slots[slot] = MWActiveClass();
                        continue;
                    }
                    auto classIdItr = classIdByRecordKey.find(std::make_tuple(fields[0].Get<uint32>(), world, key));
                    character.slots[slot].cls = MWClassId(world, classIdItr != classIdByRecordKey.end() ? classIdItr->second : uint16(key));
                    character.slots[slot].key = key;
                }
            } while (result->NextRow());
        }

        // What the world handlers add: the pre-rewrite current secondary class, the parked profiles' rows, their levels and death holds
        MWClassCoverageInput input;
        for (uint32 world = 0; world < 256; ++world)
            if (MWClassWorldHandler const* worldHandler = sMWClassMgr->GetWorldHandler(uint8(world)))
                worldHandler->AddCoverageInput(input);
        for (auto const& guidPair : input.classesByGuid)
        {
            auto characterItr = characters.find(guidPair.first);
            if (characterItr == characters.end() || characterItr->second.hasClassSet || guidPair.second.empty())
                continue;
            // A character with no class set: the stage 2 bootstrap makes its pre-rewrite current secondary class the Secondary, at the character's level
            characterItr->second.slots[MW_CLASS_SLOT_SECONDARY].cls = guidPair.second.front();
            characterItr->second.slots[MW_CLASS_SLOT_SECONDARY].key = guidPair.second.front().id;
            characterItr->second.legacySecondary = uint8(guidPair.second.front().id);
        }

        // Each character's slots, own and gate levels (Player::GetClassSpellGateLevel's rule on the database's values)
        for (auto& characterPair : characters)
        {
            MWSpellCoverageCharacter& character = characterPair.second;
            uint32 const guid = characterPair.first;
            MWActiveClass& primary = character.slots[MW_CLASS_SLOT_PRIMARY];
            MWActiveClass& secondary = character.slots[MW_CLASS_SLOT_SECONDARY];
            MWClassId bonus = sMWClassMgr->GetBonusClass(primary.cls, secondary.cls);
            character.slots[MW_CLASS_SLOT_BONUS] = MWActiveClass();
            if (bonus.IsSet())
            {
                character.slots[MW_CLASS_SLOT_BONUS].cls = bonus;
                character.slots[MW_CLASS_SLOT_BONUS].key = bonus.id;
            }
            uint8 primaryOwn = character.level;
            if (character.hasClassSet)
            {
                auto recordItr = recordOwnLevel.find(std::make_tuple(guid, primary.cls.world, primary.key));
                if (recordItr != recordOwnLevel.end())
                    primaryOwn = std::max(primaryOwn, recordItr->second);
            }
            else
            {
                // The pre-rewrite death hold of the current profile is carried onto the Primary's record at the first login (stage 3b-1)
                auto holdItr = input.levelsByGuidClass.find(std::make_pair(guid, MWClassId(MW_WORLD_NORRATH, character.legacySecondary).Packed()));
                if (holdItr != input.levelsByGuidClass.end())
                    primaryOwn = std::max(primaryOwn, holdItr->second.holdLevel);
            }
            character.own[MW_CLASS_SLOT_PRIMARY] = primaryOwn;
            character.gate[MW_CLASS_SLOT_PRIMARY] = primaryOwn;
            if (secondary.IsSet())
            {
                uint8 secondaryOwn = character.level;
                if (character.hasClassSet)
                {
                    auto recordItr = recordOwnLevel.find(std::make_tuple(guid, secondary.cls.world, secondary.key));
                    secondaryOwn = recordItr != recordOwnLevel.end() ? recordItr->second : character.level;
                }
                character.own[MW_CLASS_SLOT_SECONDARY] = secondaryOwn;
                character.gate[MW_CLASS_SLOT_SECONDARY] = std::min(secondaryOwn, primaryOwn);
            }
            if (character.slots[MW_CLASS_SLOT_BONUS].IsSet())
            {
                character.own[MW_CLASS_SLOT_BONUS] = primaryOwn;
                character.gate[MW_CLASS_SLOT_BONUS] = primaryOwn;
            }
            for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
                if (character.slots[i].IsSet() && !character.hasClassSet)
                    character.ownByClass[character.slots[i].cls.Packed()] = character.own[i];
            // A pre-rewrite profile's own level (its level and death hold), for the classes not active
            if (!character.hasClassSet)
                for (auto const& levelPair : input.levelsByGuidClass)
                    if (levelPair.first.first == guid && levelPair.first.second != MWClassId(MW_WORLD_NORRATH, character.legacySecondary).Packed())
                        character.ownByClass[levelPair.first.second] = std::max(levelPair.second.level, levelPair.second.holdLevel);
        }

        // The rows: live, parked by the engine, parked by a world's pre-rewrite tables
        struct SpellRow
        {
            uint32 guid = 0;
            uint32 spell = 0;
            MWClassId parkedClass;
            bool parked = false;
        };
        std::map<std::string, std::vector<SpellRow>> rowsBySource;
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, spell FROM character_spell"))
        {
            do
            {
                SpellRow row;
                row.guid = (*result)[0].Get<uint32>();
                row.spell = (*result)[1].Get<uint32>();
                rowsBySource["character_spell"].push_back(row);
            } while (result->NextRow());
        }
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, world, class_key, spell FROM mw_character_class_spell"))
        {
            do
            {
                Field* fields = result->Fetch();
                SpellRow row;
                row.guid = fields[0].Get<uint32>();
                auto classIdItr = classIdByRecordKey.find(std::make_tuple(row.guid, fields[1].Get<uint8>(), fields[2].Get<uint32>()));
                row.parkedClass = MWClassId(fields[1].Get<uint8>(), classIdItr != classIdByRecordKey.end() ? classIdItr->second : uint16(fields[2].Get<uint32>()));
                row.spell = fields[3].Get<uint32>();
                row.parked = true;
                rowsBySource["mw_character_class_spell"].push_back(row);
            } while (result->NextRow());
        }
        for (auto const& sourcePair : input.spellRowsBySource)
        {
            for (MWClassCoverageRow const& inputRow : sourcePair.second)
            {
                SpellRow row;
                row.guid = inputRow.guid;
                row.spell = inputRow.id;
                row.parkedClass = inputRow.parkedClass;
                row.parked = true;
                rowsBySource[sourcePair.first].push_back(row);
            }
        }

        // Tally by world and source; the rows that would lock, and those that would lock even with one class at its own level
        std::map<uint8, std::map<std::string, MWSpellCoverageSourceTally>> tallies;
        std::vector<std::string> lockLines;
        std::vector<std::string> ownLevelLockLines;
        uint32 skippedImportedProfileRows = 0;
        for (auto const& sourcePair : rowsBySource)
        {
            bool const live = sourcePair.first == "character_spell";
            for (SpellRow const& row : sourcePair.second)
            {
                std::vector<MWClassSpellLevel> const* levelRows = sMWClassMgr->GetClassSpellLevels(row.spell);
                if (!levelRows)
                    continue;
                auto characterItr = characters.find(row.guid);
                if (characterItr == characters.end())
                    continue;
                MWSpellCoverageCharacter const& character = characterItr->second;
                // A pre-rewrite profile row of a class the engine already marked (native or imported) is never brought over again; of the current
                // secondary of a character with no class set, it is the live tables that hold that class
                if (row.parked && !live && sourcePair.first != "mw_character_class_spell" && row.parkedClass.IsSet())
                {
                    auto flagsItr = character.recordFlagsByClass.find(row.parkedClass.Packed());
                    bool marked = flagsItr != character.recordFlagsByClass.end() && (flagsItr->second & MW_CHARACTER_CLASS_FLAGS_MARKED) != 0;
                    bool currentLegacy = !character.hasClassSet && character.legacySecondary == row.parkedClass.id && row.parkedClass.world == MW_WORLD_NORRATH;
                    if (marked || currentLegacy)
                    {
                        ++skippedImportedProfileRows;
                        continue;
                    }
                }
                uint8 world = levelRows->front().cls.world;
                MWSpellCoverageSourceTally& tally = tallies[world][sourcePair.first];
                ++tally.rows;
                if (!sMWClassMgr->IsGatedSpell(row.spell))
                    continue;
                ++tally.gatedRows;

                // Adoption (research 11 sections 3.3 and 3.7)
                bool adopted = false;
                bool dormantLive = false;   // Stage 6 chunk 6.5b (D225): a live row no active class has a row for: adopted dormant, nothing to judge
                if (live)
                {
                    for (MWActiveClass const& slot : character.slots)
                        if (slot.IsSet() && sMWClassMgr->GetClassSpellLevel(slot.cls, row.spell) != 0)
                            adopted = true;
                    if (!adopted)
                    {
                        // Stage 6 chunk 6.5b (D225): adopted all the same, and dormant (no active class has a row); counted apart too
                        ++tally.fourthCase;
                        adopted = true;
                        dormantLive = true;
                    }
                }
                else
                {
                    adopted = row.parkedClass.IsSet() && sMWClassMgr->GetClassSpellLevel(row.parkedClass, row.spell) != 0;
                    if (!adopted)
                    {
                        ++tally.notAdopted;
                        continue;
                    }
                }
                ++tally.adopted;

                // The state with the character's classes at their gate levels
                uint8 state = MW_CLASS_SPELL_DORMANT;
                uint8 lockSlot = MAX_MW_CLASS_SLOTS;
                uint8 fewestMissing = 0;
                for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS && state != MW_CLASS_SPELL_UNLOCKED; ++i)
                {
                    if (!character.slots[i].IsSet())
                        continue;
                    uint8 rowLevel = sMWClassMgr->GetClassSpellLevel(character.slots[i].cls, row.spell);
                    if (rowLevel == 0)
                        continue;
                    if (character.gate[i] >= rowLevel)
                        state = MW_CLASS_SPELL_UNLOCKED;
                    else if (state != MW_CLASS_SPELL_LOCKED || rowLevel - character.gate[i] < fewestMissing)
                    {
                        state = MW_CLASS_SPELL_LOCKED;
                        lockSlot = i;
                        fewestMissing = rowLevel - character.gate[i];
                    }
                }
                if (state == MW_CLASS_SPELL_UNLOCKED)
                    ++tally.unlocked;
                else if (state == MW_CLASS_SPELL_DORMANT)
                    ++tally.dormant;
                else
                {
                    ++tally.locked;
                    lockLines.push_back(Acore::StringFormat("{} {} | {} | {} {} | locked until {} {} level {} (gate {}) | rows {} | classes: {}", row.guid, character.name,
                        sourcePair.first + (row.parkedClass.IsSet() ? " under " + sMWClassMgr->GetClassName(row.parkedClass) : std::string()), row.spell, GetMWClassSpellName(row.spell),
                        GetMWClassSlotName(lockSlot), sMWClassMgr->GetClassName(character.slots[lockSlot].cls), uint32(sMWClassMgr->GetClassSpellLevel(character.slots[lockSlot].cls, row.spell)),
                        uint32(character.gate[lockSlot]), GetMWClassSpellRowsText(row.spell), GetMWSpellCoverageClassesText(character)));
                }

                // One class at its own level: a live row judged by each active class with a row, alone and at its own level (no hold by the
                // Primary); a parked row by its own class at that class's own level.  None reaching its row: a registry error or a GM's gift.
                // Stage 6 chunk 6.5b (D225): a live row no active class has a row for is dormant, not a lock: not listed here
                if (dormantLive)
                    continue;
                std::string ownText;
                bool reached = false;
                bool judged = false;
                if (live)
                {
                    for (uint8 i = 0; i < MAX_MW_CLASS_SLOTS; ++i)
                    {
                        if (!character.slots[i].IsSet())
                            continue;
                        uint8 rowLevel = sMWClassMgr->GetClassSpellLevel(character.slots[i].cls, row.spell);
                        if (rowLevel == 0)
                            continue;
                        judged = true;
                        reached = reached || character.own[i] >= rowLevel;
                        ownText += Acore::StringFormat("{}{} {} own {} row {}", ownText.empty() ? "" : ", ", GetMWClassSlotName(i), sMWClassMgr->GetClassName(character.slots[i].cls),
                            uint32(character.own[i]), uint32(rowLevel));
                    }
                }
                else
                {
                    auto ownItr = character.ownByClass.find(row.parkedClass.Packed());
                    uint8 rowLevel = sMWClassMgr->GetClassSpellLevel(row.parkedClass, row.spell);
                    if (ownItr != character.ownByClass.end())
                    {
                        judged = true;
                        reached = ownItr->second >= rowLevel;
                        ownText = Acore::StringFormat("{} own {} row {}", sMWClassMgr->GetClassName(row.parkedClass), uint32(ownItr->second), uint32(rowLevel));
                    }
                    else
                        ownText = Acore::StringFormat("{} own level unknown, row {}", sMWClassMgr->GetClassName(row.parkedClass), uint32(rowLevel));
                }
                if (!reached)
                {
                    ownLevelLockLines.push_back(Acore::StringFormat("{} {} (level {}{}) | {} | {} {} | {}{} | rows {}", row.guid, character.name, uint32(character.level),
                        character.hasClassSet ? ", class set" : ", no class set yet", sourcePair.first + (row.parkedClass.IsSet() ? " under " + sMWClassMgr->GetClassName(row.parkedClass) : std::string()),
                        row.spell, GetMWClassSpellName(row.spell), ownText, judged ? "" : " (NOT JUDGED)", GetMWClassSpellRowsText(row.spell)));
                }
            }
        }

        std::string path = pathArg ? *pathArg : sLog->GetLogsDir() + "mwclass_spellcoverage.txt";
        std::ofstream file(path, std::ios::out | std::ios::trunc);
        if (!file.is_open())
        {
            handler->SendErrorMessage("mwclass spellcoverage: cannot write {}", path);
            return false;
        }

        MWClassSpellLevelTotals const& totals = sMWClassMgr->GetClassSpellLevelTotals();
        file << "MergedWorlds class spell coverage (GM .mwclass spellcoverage; stage 6 chunk 6.1, MWDevNotes research 11 section 9), " << characters.size() << " characters.\n"
            << "What the Norrath gate (chunk 6.2) would do to this characters database.  Nothing is gated in play yet.  A character with a class set is judged by its\n"
            << "mw_character and mw_character_class rows; one with none yet by what the stage 2 bootstrap would make of it: the class byte's WoW class as the Primary\n"
            << "at the character's level (raised by the death hold of its current pre-rewrite profile), the pre-rewrite current secondary EQ class as the Secondary\n"
            << "at the character's level, the Bonus from the bonus rules.  A class's OWN level for the gate is the highest of its level, peak_level and talent hold\n"
            << "level (W1); its GATE level is its own, the Secondary's held to the Primary's (Player::GetClassSpellGateLevel).  A pre-rewrite profile's own level\n"
            << "is its mod_everquest_characters level (or death hold).  Rows of a profile already brought over (its class marked native or imported), and of the\n"
            << "current secondary of a character with no class set (its truth is the live tables), are left out (" << skippedImportedProfileRows << " rows).\n\n";

        file << "== Registry totals\n";
        file << "registrations " << totals.registeredRows << " (" << totals.levelZeroRows << " at level 0, kept at 1; " << totals.refusedRegistrations << " refused); spells with rows "
            << totals.spells << "; gated " << totals.gatedSpells << "\n";
        for (auto const& worldPair : totals.rowsByWorld)
            file << "world " << uint32(worldPair.first) << " " << MWWorlds::GetWorldName(worldPair.first) << ": " << worldPair.second << " level rows, "
                << totals.spellsByWorld.at(worldPair.first) << " spells\n";
        for (auto const& flagPair : totals.rowsByFlag)
            file << "level rows with flag " << MWClassMgr::GetClassSpellLevelFlagsText(uint8(1u << flagPair.first)) << ": " << flagPair.second << "\n";
        for (auto const& reasonPair : totals.refusedByReason)
            file << "spells with rows not gated, " << MWClassMgr::GetClassSpellGateRefusalText(reasonPair.first) << ": " << reasonPair.second << "\n";

        // Every spell with rows that is not gated, by its full reason
        std::map<uint32, std::vector<uint32>> refusedByMask;
        std::vector<uint32> allFifteen;
        std::vector<std::string> stanceOrChain;
        for (auto const& spellPair : sMWClassMgr->GetAllClassSpellLevels())
        {
            uint32 refusal = sMWClassMgr->GetClassSpellGateRefusal(spellPair.first);
            if (refusal != 0)
            {
                refusedByMask[refusal].push_back(spellPair.first);
                continue;
            }
            // Gated spells whose rows name every class of their world (research 11 section 13 item 21)
            uint8 world = spellPair.second.front().cls.world;
            uint32 worldClasses = 0;
            for (MWClassId const& cls : sMWClassMgr->GetClassIds())
                if (cls.world == world)
                    ++worldClasses;
            if (spellPair.second.size() >= worldClasses)
                allFifteen.push_back(spellPair.first);
            // Gated spells that are a form's stance spell or in a rank chain (research 11 section 9)
            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellPair.first);
            bool stance = spellInfo && spellInfo->HasAura(SPELL_AURA_MOD_SHAPESHIFT);
            uint32 firstRank = sSpellMgr->GetFirstSpellInChain(spellPair.first);
            bool chain = firstRank != spellPair.first || sSpellMgr->GetNextSpellInChain(spellPair.first) != 0;
            if (stance || chain)
                stanceOrChain.push_back(Acore::StringFormat("{} {}: {}{}{} | rows {}", spellPair.first, GetMWClassSpellName(spellPair.first), stance ? "a form's stance spell" : "",
                    stance && chain ? ", " : "", chain ? Acore::StringFormat("rank {} of the chain of {}", uint32(sSpellMgr->GetSpellRank(spellPair.first)), firstRank) : std::string(),
                    GetMWClassSpellRowsText(spellPair.first)));
        }
        file << "\n== Spells with level rows that are NOT gated, by reason (" << (totals.spells - totals.gatedSpells) << " spells)\n";
        for (auto& maskPair : refusedByMask)
        {
            std::sort(maskPair.second.begin(), maskPair.second.end());
            file << "-- " << MWClassMgr::GetClassSpellGateRefusalText(maskPair.first) << ": " << maskPair.second.size() << " spells\n";
            for (uint32 spellId : maskPair.second)
            {
                std::string owners = (maskPair.first & MW_CLASS_SPELL_GATE_OWNER_WITHOUT_ROW) != 0 ? GetMWClassSpellOwnersWithoutRowText(spellId) : std::string();
                uint32 characterWide = sMWClassMgr->GetCharacterWideSpellReasons(spellId);
                file << spellId << " " << GetMWClassSpellName(spellId) << " | rows " << GetMWClassSpellRowsText(spellId)
                    << (owners.empty() ? std::string() : " | owners without a row: " + owners)
                    << (characterWide != 0 ? " | character-wide: " + GetMWClassCoverageReasonNames(characterWide) : std::string()) << "\n";
            }
        }
        std::sort(allFifteen.begin(), allFifteen.end());
        file << "\n== Gated spells whose rows name every class of their world (" << allFifteen.size() << ")\n";
        for (uint32 spellId : allFifteen)
            file << spellId << " " << GetMWClassSpellName(spellId) << " | rows " << GetMWClassSpellRowsText(spellId) << "\n";
        std::sort(stanceOrChain.begin(), stanceOrChain.end());
        file << "\n== Gated spells that are a form's stance spell or in a rank chain (" << stanceOrChain.size() << ")\n";
        for (std::string const& line : stanceOrChain)
            file << line << "\n";

        file << "\n== Rows by world and source: what the first login with the gate (or a profile's import) would do\n"
            << "rows: rows of spells with level rows; gated; adopted: into the learned record (every live row of a gated spell; a parked row its class has a\n"
            << "row for); of those unlocked / locked / dormant at the character's gate levels; fourth case: of the adopted, live rows of gated spells no active class\n"
            << "has a row for (dormant at once since chunk 6.5b, D225; they stayed live rows before, D88); not adopted: parked rows of gated spells their class has no\n"
            << "row for (stay parked)\n";
        for (auto const& worldPair : tallies)
        {
            for (auto const& sourcePair : worldPair.second)
            {
                MWSpellCoverageSourceTally const& tally = sourcePair.second;
                file << "world " << uint32(worldPair.first) << " " << MWWorlds::GetWorldName(worldPair.first) << " | " << sourcePair.first << ": rows " << tally.rows << ", gated "
                    << tally.gatedRows << ", adopted " << tally.adopted << " (unlocked " << tally.unlocked << ", locked " << tally.locked << ", dormant " << tally.dormant
                    << "), fourth case " << tally.fourthCase << ", not adopted " << tally.notAdopted << "\n";
            }
        }

        file << "\n== Adopted rows that would be LOCKED at the character's gate levels (" << lockLines.size() << ")\n";
        for (std::string const& line : lockLines)
            file << line << "\n";

        file << "\n== Rows that would lock on a character with one class at its own level (" << ownLevelLockLines.size() << ")\n"
            << "A live row: each active class with a level row for the spell, alone and at its OWN level (not held by the Primary); a parked row: its own class at\n"
            << "its own level.  Every line is a registry error or a GM's gift (or a level the database lost), to be explained before chunk 6.2 turns the gate on\n";
        for (std::string const& line : ownLevelLockLines)
            file << line << "\n";

        file << "\n== Characters (guid name level | classes)\n";
        for (auto const& characterPair : characters)
            file << characterPair.first << " " << characterPair.second.name << " " << uint32(characterPair.second.level) << (characterPair.second.hasClassSet ? " (class set)" : "")
                << " | " << GetMWSpellCoverageClassesText(characterPair.second) << "\n";
        file.close();

        handler->PSendSysMessage("mwclass spellcoverage: {} characters; {} spells with level rows, {} gated; {} adopted rows would be locked; {} rows would lock with one class at its own level",
            uint32(characters.size()), totals.spells, totals.gatedSpells, uint32(lockLines.size()), uint32(ownLevelLockLines.size()));
        handler->PSendSysMessage("mwclass spellcoverage: written to {}", path);
        return true;
    }

    // MergedWorlds power extension: .mwpower.  Values of an index from 7 are not saved (research 08 section 2.6), and nothing in the core
    // gives one a maximum yet, so what these set lasts until the next relog (or, for a stock index, until the core recomputes it).  Since power
    // step P4 a power no active class uses has no maximum (Player::GetActivePowerMask), so max refuses one (the client would show its bar)
    static Player* GetMWPowerCommandPlayer(ChatHandler* handler, Optional<PlayerIdentifier>& playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
        return player;
    }

    static bool CheckMWPowerIndex(ChatHandler* handler, uint32 index)
    {
        if (Unit::IsValidPowerIndex(Powers(index)))
            return true;
        handler->SendErrorMessage("mwpower: power index {} is not 0..{}", index, uint32(MAX_POWERS) - 1);
        return false;
    }

    static bool HandleMWPowerInfoCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        Player* player = GetMWPowerCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        handler->PSendSysMessage("mwpower {} ({}): displayed power {}, active power mask 0x{:X} (classes 0x{:X}, form mask 0x{:X})", player->GetName(),
            player->GetGUID().GetCounter(), uint32(player->getPowerType()), player->GetActivePowerMask(), player->GetClassSetPowerMask(),
            player->GetFormPowerMask());
        // Every power with a value or a maximum, and every power of the registry (MWPowerType.dbc) whatever its values
        for (uint32 i = 0; i < MAX_POWERS; ++i)
        {
            uint32 value = player->GetPower(Powers(i));
            uint32 maxValue = player->GetMaxPower(Powers(i));
            MWPowerTypeInfo const* info = MWPowers::GetInfo(Powers(i));
            if (info)
                handler->PSendSysMessage("  power {} {} ({}, world {} {}): {} / {}", i, info->Name, info->Token, uint32(info->World),
                    MWWorlds::GetWorldName(info->World), value, maxValue);
            else if (value != 0 || maxValue != 0)
                handler->PSendSysMessage("  power {}: {} / {}", i, value, maxValue);
        }
        return true;
    }

    static bool HandleMWPowerMaxCommand(ChatHandler* handler, uint32 index, uint32 value, Optional<PlayerIdentifier> playerTarget)
    {
        if (!CheckMWPowerIndex(handler, index))
            return false;
        Player* player = GetMWPowerCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        if (value != 0 && !player->HasActivePowerType(Powers(index)))
        {
            handler->SendErrorMessage("mwpower {}: power {} is not active (active power mask 0x{:X}), so its maximum stays 0", player->GetName(), index,
                player->GetActivePowerMask());
            return false;
        }
        player->SetMaxPower(Powers(index), value);
        handler->PSendSysMessage("mwpower {}: power {} is {} / {}", player->GetName(), index, player->GetPower(Powers(index)), player->GetMaxPower(Powers(index)));
        return true;
    }

    static bool HandleMWPowerSetCommand(ChatHandler* handler, uint32 index, uint32 value, Optional<PlayerIdentifier> playerTarget)
    {
        if (!CheckMWPowerIndex(handler, index))
            return false;
        Player* player = GetMWPowerCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        player->SetPower(Powers(index), value);     // At most the maximum
        handler->PSendSysMessage("mwpower {}: power {} is {} / {}", player->GetName(), index, player->GetPower(Powers(index)), player->GetMaxPower(Powers(index)));
        return true;
    }

    // Writes the displayed power alone (byte 3 of UNIT_FIELD_BYTES_0), not through Unit::setPowerType, whose stock cases reset rage's, energy's,
    // focus's and happiness's maximum and value
    static bool HandleMWPowerDisplayCommand(ChatHandler* handler, uint32 index, Optional<PlayerIdentifier> playerTarget)
    {
        if (!CheckMWPowerIndex(handler, index))
            return false;
        if (index == POWER_EXT_START)
        {
            handler->SendErrorMessage("mwpower: power index 7 is never assigned (the client's Lua reads 7 as the displayed power)");
            return false;
        }
        Player* player = GetMWPowerCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        player->SetByteValue(UNIT_FIELD_BYTES_0, 3, uint8(index));
        if (player->GetGroup())
            player->SetGroupUpdateFlag(GROUP_UPDATE_FLAG_POWER_TYPE | GROUP_UPDATE_FLAG_CUR_POWER | GROUP_UPDATE_FLAG_MAX_POWER);
        handler->PSendSysMessage("mwpower {}: displayed power {} ({} / {})", player->GetName(), uint32(player->getPowerType()),
            player->GetPower(player->getPowerType()), player->GetMaxPower(player->getPowerType()));
        return true;
    }

    // 8c1 (T391): .mwdebug nosavelogout: marks your own session so its next logout skips the save (SetLogoutWithoutSave)
    // 8c2 (T533): ".mwdebug nosavelogout kick" also kicks the session at once, from inside its own packet handling, so a rig can queue packets behind
    // the kick in the same client frame (a self .kick is refused) and see them dropped
    // MW-DEV 66d D9: .mwdebug consumecrash on|off: arms (or disarms) the abort of the next transmog consume after its item is destroyed and its
    // transaction built, before the commit.  The proof restarts the server and reads the database: the item row is there, no learned row
    static bool HandleMWDebugConsumeCrashCommand(ChatHandler* handler, std::string_view mode)
    {
        if (!sMWSelfTest->IsEnabled())
        {
            handler->SendErrorMessage("consumecrash: off (MW.SelfTest.Enable = 0 at startup)");
            return false;
        }
        if (mode != "on" && mode != "off")
        {
            handler->SendErrorMessage("consumecrash: on or off");
            return false;
        }
        MWAppearance::SetConsumeCrashArmed(mode == "on");
        handler->SendSysMessage(Acore::StringFormat("consumecrash: {}", MWAppearance::IsConsumeCrashArmed() ? "ARMED: the next consume aborts the server before its commit" : "off"));
        return true;
    }

    // MW-DEV 18.30c: the target of .mwplay: the account's session on this process (sWorldSessionMgr->FindSession), at the glue or in the world.
    // GM commands run on the world thread (the console, SOAP and an in-game GM's CMSG_MESSAGECHAT, PROCESS_THREADUNSAFE), the thread that writes
    // the set, so the session is read and written with no lock
    static WorldSession* GetMWPlayCommandSession(ChatHandler* handler, AccountIdentifier const& account, char const* what)
    {
        // Lane Core M1 (G-TOOLS ruling (b)): gated on MW.TestTools.Enable, the rig tools' key, not MW.SelfTest.Enable
        if (!sMWSelfTest->IsTestToolsEnabled())
        {
            handler->SendErrorMessage("mwplay {}: off (MW.TestTools.Enable = 0 at startup)", what);
            return nullptr;
        }
        if (handler->HasLowerSecurityAccount(nullptr, account.GetID(), true))
            return nullptr;
        WorldSession* session = sWorldSessionMgr->FindSession(account.GetID());
        if (!session)
            handler->SendErrorMessage("mwplay {}: account {} ({}) has no session on this server", what, account.GetID(), account.GetName());
        return session;
    }

    static std::string GetMWPlaySetText(WorldSession const* session)
    {
        Optional<uint16> const set = session->GetMWPlaySet();
        return Acore::StringFormat("{}; played 0x{:04X}", set ? Acore::StringFormat("set 0x{:04X}", *set) : std::string("no set: fallback"),
            session->GetMWPlayedMask());
    }

    // MW-DEV 18.30c (PLAN-1830c section 8, cases Y2-Y8): .mwplay inject <account> [hex]: the bytes of a play set block (u8 version, u8 N, N bytes;
    // MWCharEnum.h) given to the account's session as if its next list request had carried them after the magic: the same validation
    // (MWCharEnum::ReadPlaySetBlock) and the same store and lines (WorldSession::ApplyMWPlaySet, source ".mwplay inject").  No hex: no block (the
    // stored set is kept, as a list request without one).  Not taken while the session has a player loading or in the world (the set is frozen
    // then; review N2).  Nothing is sent to the client: its next list carries the answer
    static bool HandleMWPlayInjectCommand(ChatHandler* handler, AccountIdentifier account, Optional<std::string> hex)
    {
        WorldSession* session = GetMWPlayCommandSession(handler, account, "inject");
        if (!session)
            return false;
        if (session->GetPlayer() || session->PlayerLoading())
        {
            handler->SendErrorMessage("mwplay inject: account {} has a player loading or in the world; not taken, the set is frozen ({})", account.GetID(),
                GetMWPlaySetText(session));
            return false;
        }
        std::string const digits = hex ? *hex : std::string();
        if (digits.size() % 2 != 0 || digits.size() > 2 * 64)
        {
            handler->SendErrorMessage("mwplay inject: an even number of hex digits, at most 64 bytes");
            return false;
        }
        ByteBuffer bytes;
        for (std::size_t i = 0; i < digits.size(); i += 2)
        {
            Optional<uint32> value = Acore::StringTo<uint32>(digits.substr(i, 2), 16);
            if (!value)
            {
                handler->SendErrorMessage("mwplay inject: '{}' is not hex", digits.substr(i, 2));
                return false;
            }
            bytes << uint8(*value);
        }
        MWPlaySetBlock const block = MWCharEnum::ReadPlaySetBlock(bytes);
        bool const stored = session->ApplyMWPlaySet(block, ".mwplay inject");
        char const* outcome = "no block: the stored set is kept";
        if (block.Result == MWPlaySetRead::Malformed)
            outcome = "ignored, the stored set is kept";
        else if (block.Result == MWPlaySetRead::Set)
            outcome = stored ? "stored" : "not stored";
        handler->PSendSysMessage("mwplay inject: account {}: {} bytes: {}{}{} -> {}", account.GetID(), uint32(bytes.size()), outcome,
            block.Result == MWPlaySetRead::Malformed ? Acore::StringFormat(" ({})", block.Why) : std::string(),
            block.Result == MWPlaySetRead::Set ? Acore::StringFormat(" (v{} N {} sent 0x{:04X})", uint32(block.Version), uint32(block.Count), block.SentMask) : std::string(),
            GetMWPlaySetText(session));
        return true;
    }

    // MW-DEV 18.30c: .mwplay show <account>: the session's stored play set ("no set: fallback" when none) and its played worlds (PlaysWorld, worlds
    // 0-15 as a mask), at the glue or in the world.  Reads only
    static bool HandleMWPlayShowCommand(ChatHandler* handler, AccountIdentifier account)
    {
        WorldSession* session = GetMWPlayCommandSession(handler, account, "show");
        if (!session)
            return false;
        handler->PSendSysMessage("mwplay show: account {} ({}): {}{}", account.GetID(), account.GetName(), GetMWPlaySetText(session),
            session->GetPlayer() ? " (a player in the world: frozen)" : (session->PlayerLoading() ? " (a player loading: frozen)" : ""));
        return true;
    }

    static bool HandleMWDebugSpellPowerCommand(ChatHandler* handler, uint32 amount, Optional<PlayerIdentifier> who)
    {
        if (!who)
            who = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = who ? who->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage("spellpower: no player");
            return false;
        }
        handler->PSendSysMessage("spellpower: switch {}, level {} (Primary's own {}), {} spell power: damage {:.4f}%, healing {:.4f}%", player->UsesSpellPowerPercent() ? 1 : 0,
            player->GetLevel(), player->GetPrimaryClass().realLevel, amount, player->GetSpellPowerPercent(float(amount), false), player->GetSpellPowerPercent(float(amount), true));
        return true;
    }

    // .mwdebug spellnumbers <spell> [pet]: what 10,000 damage and healing become, before crits; the crit chance and what a crit makes of 10,000; the hit the
    // target's auras add; the threat of 10,000; cost, pushback and the weapon percentages.  Calls what a cast calls
    static bool HandleMWDebugSpellNumbersCommand(ChatHandler* handler, uint32 spellId, Optional<std::string_view> who)
    {
        Player* player = handler->GetSession()->GetPlayer();
        Unit* caster = who && *who == "pet" ? player->GetGuardianPet() : static_cast<Unit*>(player);
        Unit* victim = handler->getSelectedUnit();
        SpellInfo const* spellInfo = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!caster || !victim || (spellId && !spellInfo))
        {
            handler->SendErrorMessage("spellnumbers: {}", !caster ? "no pet" : !victim ? "no target" : "no such spell");
            return false;
        }

        uint32 constexpr Amount = 10000;
        if (!spellInfo)
        {
            uint32 const done = caster->MeleeDamageBonusDone(victim, Amount, BASE_ATTACK);
            handler->PSendSysMessage("spellnumbers: auto-attack of {}: weapon {:.4f}, done {}, taken {}, crit {:.2f}, threat {:.1f}", caster->GetName(),
                caster->GetPctModifierValue(UNIT_MOD_DAMAGE_MAINHAND, TOTAL_PCT), done, victim->MeleeDamageBonusTaken(caster, Amount, BASE_ATTACK),
                caster->GetUnitCriticalChance(BASE_ATTACK, victim), ThreatManager::CalculateModifiedThreat(float(Amount), caster, nullptr));
            return true;
        }

        bool const melee = spellInfo->DmgClass == SPELL_DAMAGE_CLASS_MELEE || spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED;
        WeaponAttackType const attackType = spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED ? RANGED_ATTACK : BASE_ATTACK;
        SpellSchoolMask const school = spellInfo->GetSchoolMask();
        uint32 const done = melee ? caster->MeleeDamageBonusDone(victim, Amount, attackType, spellInfo, school) : caster->SpellDamageBonusDone(victim, spellInfo, Amount, SPELL_DIRECT_DAMAGE, EFFECT_0);
        uint32 const taken = melee ? victim->MeleeDamageBonusTaken(caster, Amount, attackType, spellInfo, school) : victim->SpellDamageBonusTaken(caster, spellInfo, Amount, SPELL_DIRECT_DAMAGE);
        float const critDone = caster->SpellDoneCritChance(victim, spellInfo, school, attackType, false);
        bool const withoutTalents = MWTalents::DontCountFor(caster, spellInfo);
        handler->PSendSysMessage("spellnumbers: {} {} of {}: done {}, taken {}, critdone {:.2f}, crit {:.2f}, critdamage {}, healdone {}, healtaken {}, critheal {}", spellInfo->Id,
            spellInfo->SpellName[0], caster->GetName(), done, taken, critDone, victim->SpellTakenCritChance(caster, spellInfo, school, critDone, attackType, false),
            Unit::SpellCriticalDamageBonus(caster, spellInfo, Amount, victim), caster->SpellHealingBonusDone(victim, spellInfo, Amount, HEAL, EFFECT_0),
            victim->SpellHealingBonusTaken(caster, spellInfo, Amount, HEAL), Unit::SpellCriticalHealingBonus(caster, spellInfo, Amount, victim));
        handler->PSendSysMessage("spellnumbers2: hit {}, threat {:.1f}, cost {}, pushback {}, mainhand {:.4f}, offhand {:.4f}",
            victim->GetTotalAuraModifierByMiscMask(SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE, school, withoutTalents),
            ThreatManager::CalculateModifiedThreat(float(Amount), caster, spellInfo), spellInfo->CalcPowerCost(caster, school),
            caster->GetTotalAuraModifier(SPELL_AURA_REDUCE_PUSHBACK, MWTalents::DontCountFor(spellInfo)), caster->GetWeaponDamagePct(BASE_ATTACK, spellInfo),
            caster->GetWeaponDamagePct(OFF_ATTACK, spellInfo));
        return true;
    }

    static bool HandleMWDebugNoSaveLogoutCommand(ChatHandler* handler, Optional<std::string_view> mode)
    {
        WorldSession* session = handler->GetSession();
        if (!session || !session->GetPlayer())
        {
            handler->SendErrorMessage("nosavelogout: no player");
            return false;
        }
        bool const kick = mode && *mode == "kick";
        if (mode && !kick)
        {
            handler->SendErrorMessage("nosavelogout: the only option is \"kick\"");
            return false;
        }
        session->SetLogoutWithoutSave();
        handler->SendSysMessage("nosavelogout: your next logout will not save you");
        if (kick)
            session->KickPlayer("mwdebug nosavelogout kick");
        return true;
    }

    // 30-M2a-2 (R-M1, Lane Core's answer 5): .mwdebug progressfail <level> [player]: the path a module takes when its commit fails (mod-cityofheroes'
    // link and new hero, mod-rowow's fill and activation), driven by hand.  The Secondary must be a class whose world owns its progress (Ragnarok, City
    // of Heroes): SetClassProgress takes the report into a transaction of its own, which is never committed (dropped, as a failed commit leaves
    // nothing), then UndoClassProgress puts the record back.  Replies the record's level and peak before, while moved and after the undo: the peak
    // after must be the peak before (the W1 fix: the undo's rerun of the level seam raises no peak).  The level must be above the record's peak and
    // level (else the reply is PASS with or without the fix; refused); level 0 is always refused, after the gate (a probe that moves nothing).  From
    // the console or SOAP the player must be named.  No database write at all.  Lands before the W1 fix, so the fix's parent shows FAIL
    static bool HandleMWDebugProgressFailCommand(ChatHandler* handler, uint8 level, Optional<PlayerIdentifier> playerTarget)
    {
        if (!sMWSelfTest->IsEnabled())
        {
            handler->SendErrorMessage("progressfail: off (MW.SelfTest.Enable = 0 at startup)");
            return false;
        }
        Player* player = GetMWClassCommandPlayer(handler, playerTarget);
        if (!player)
            return false;
        MWActiveClass const& secondary = player->GetClassSet().slots[MW_CLASS_SLOT_SECONDARY];
        if (!secondary.IsSet() || !sMWClassMgr->IsClassProgressOwnedByWorld(secondary.cls))
        {
            handler->SendErrorMessage("progressfail: {}'s Secondary must be a class whose world owns its progress (Ragnarok, City of Heroes)", player->GetName());
            return false;
        }
        // A module never reports while its game form is on (mod-rowow's rules): nor does this hook, so no class set or spell state flickers in a form
        if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
        {
            handler->SendErrorMessage("progressfail: {} is in a game form; leave it first", player->GetName());
            return false;
        }
        MWClassRecordRow const* row = player->GetClassRecord(secondary.cls.world, secondary.key);
        if (!row)
        {
            handler->SendErrorMessage("progressfail: {}'s Secondary has no record yet", player->GetName());
            return false;
        }
        uint8 const levelBefore = row->level;
        uint8 const peakBefore = row->peakLevel;
        // Only a level above the peak exercises the undo's peak path (W1): at or below it the reply would say PASS with or without the fix
        if (level <= peakBefore || level <= levelBefore)
        {
            handler->SendErrorMessage("progressfail: the level must be above the peak {} and the level {} to exercise the undo's peak path (W1)",
                uint32(peakBefore), uint32(levelBefore));
            return false;
        }
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        if (!player->SetClassProgress(secondary.cls, level, row->xp, trans))
        {
            handler->SendErrorMessage("progressfail: SetClassProgress refused the report (the server log says why)");
            return false;
        }
        row = player->GetClassRecord(secondary.cls.world, secondary.key);
        uint8 const levelMoved = row ? row->level : 0;
        uint8 const peakMoved = row ? row->peakLevel : 0;
        trans = CharacterDatabaseTransaction(nullptr);     // the commit that never happens
        bool const undone = player->UndoClassProgress(secondary.cls);
        row = player->GetClassRecord(secondary.cls.world, secondary.key);
        uint8 const levelAfter = row ? row->level : 0;
        uint8 const peakAfter = row ? row->peakLevel : 0;
        handler->PSendSysMessage("progressfail {}: Secondary {} ({}, {}): level {} -> {} -> {}, peak {} -> {} -> {} ({}); undo {}: {}", player->GetName(),
            sMWClassMgr->GetClassName(secondary.cls), uint32(secondary.cls.world), secondary.key, uint32(levelBefore), uint32(levelMoved), uint32(levelAfter),
            uint32(peakBefore), uint32(peakMoved), uint32(peakAfter), "before, moved, after the undo", undone ? "done" : "refused",
            peakAfter == peakBefore && levelAfter == levelBefore ? "PASS (the record is as it was)" : "FAIL (the record is not as it was)");
        return true;
    }

    // Research 28 chunk 28.0: .mwdebug worldreload: a far teleport to the player's own spot on the same map (newInstance, so Player::TeleportTo takes
    // the far branch: SMSG_TRANSFER_PENDING, SMSG_NEW_WORLD, the worldport ack). Lane Two times the client's same-map reload (28.1) with it.
    static bool HandleMWDebugWorldReloadCommand(ChatHandler* handler)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!player || !player->IsInWorld() || !player->FindMap())
        {
            handler->SendErrorMessage("world reload: refused: not in the world");
            return false;
        }
        char const* refusal = nullptr;
        if (player->GetMap()->Instanceable())
            refusal = "on an instanceable map";
        else if (player->GetTransport())
            refusal = "on a transport";
        else if (player->GetVehicle())
            refusal = "in a vehicle";
        else if (player->IsInFlight())
            refusal = "in a taxi flight";
        else if (player->IsBeingTeleported())
            refusal = "already being teleported";
        if (refusal)
        {
            handler->SendErrorMessage("world reload: refused: {}", refusal);
            return false;
        }
        uint32 const mapId = player->GetMapId();
        float const x = player->GetPositionX();
        float const y = player->GetPositionY();
        float const z = player->GetPositionZ();
        float const o = player->GetOrientation();
        if (!player->TeleportTo(mapId, x, y, z, o, TELE_TO_GM_MODE, nullptr, true))
        {
            handler->SendErrorMessage("world reload: refused: the teleport failed");
            return false;
        }
        handler->PSendSysMessage("world reload: map {} at {} {} {}", mapId, x, y, z);
        return true;
    }

    // MergedWorlds world equipment
    static void SendWorldEquipResult(ChatHandler* handler, char const* what, InventoryResult result)
    {
        handler->PSendSysMessage("worldequip {}: {}", what, result == EQUIP_ERR_OK ? std::string("ok") : Acore::StringFormat("refused (InventoryResult {})", uint32(result)));
    }

    static void SendWorldEquipSet(ChatHandler* handler, Player* player, uint8 world, uint32 key, char const* label)
    {
        std::string line = Acore::StringFormat("  {} set {}:", label, key);
        for (uint8 slot = 0; slot < Player::GetWorldEquipmentSlotCount(world); ++slot)
        {
            Item* item = player->GetWorldEquipmentSetItem(world, key, slot);
            if (!item)
                continue;
            if (item->GetSlot() == NULL_SLOT)
                line += Acore::StringFormat(" [{}] {} (guid {}, put away)", slot, item->GetEntry(), item->GetGUID().GetCounter());
            else
                line += Acore::StringFormat(" [{}] {} (guid {}, bag {} slot {})", slot, item->GetEntry(), item->GetGUID().GetCounter(), item->GetBagSlot(), item->GetSlot());
        }
        handler->SendSysMessage(line);
    }

    static bool HandleDebugWorldEquipStatusCommand(ChatHandler* handler, uint8 world)
    {
        Player* player = handler->GetPlayer();
        handler->PSendSysMessage("worldequip world {}: {} slots, handler {}", world, Player::GetWorldEquipmentSlotCount(world), Player::GetWorldEquipmentHandler(world) ? "registered" : "none");
        uint32 key;
        if (player->GetWorldEquipmentSet(world, key))
            SendWorldEquipSet(handler, player, world, key, "in use");
        if (player->GetStagedWorldEquipmentSet(world, key))
            SendWorldEquipSet(handler, player, world, key, "staged");
        for (uint32 putAwayKey : player->GetWorldEquipmentSetKeys(world))
            SendWorldEquipSet(handler, player, world, putAwayKey, "put away");
        return true;
    }

    static bool HandleDebugWorldEquipActivateCommand(ChatHandler* handler, uint8 world, uint32 key)
    {
        SendWorldEquipResult(handler, "activate", handler->GetPlayer()->ActivateWorldEquipmentSet(world, key));
        return true;
    }

    static bool HandleDebugWorldEquipDeactivateCommand(ChatHandler* handler, uint8 world)
    {
        handler->GetPlayer()->DeactivateWorldEquipmentSet(world);
        SendWorldEquipResult(handler, "deactivate", EQUIP_ERR_OK);
        return true;
    }

    static bool HandleDebugWorldEquipStageCommand(ChatHandler* handler, uint8 world, uint32 key)
    {
        SendWorldEquipResult(handler, "stage", handler->GetPlayer()->StageWorldEquipmentSet(world, key));
        return true;
    }

    static bool HandleDebugWorldEquipUnstageCommand(ChatHandler* handler, uint8 world)
    {
        handler->GetPlayer()->UnstageWorldEquipmentSet(world);
        SendWorldEquipResult(handler, "unstage", EQUIP_ERR_OK);
        return true;
    }

    // A carried item (by guid) into the set in use; what is worn there goes to its place
    static bool HandleDebugWorldEquipWearCommand(ChatHandler* handler, uint8 world, uint8 slot, uint32 itemGuid)
    {
        Player* player = handler->GetPlayer();
        Item* item = player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
        SendWorldEquipResult(handler, "wear", item ? player->SwapWorldEquipmentItem(world, slot, item) : EQUIP_ERR_ITEM_NOT_FOUND);
        return true;
    }

    static bool HandleDebugWorldEquipTakeOffCommand(ChatHandler* handler, uint8 world, uint8 slot)
    {
        SendWorldEquipResult(handler, "takeoff", handler->GetPlayer()->TakeOffWorldEquipmentItem(world, slot));
        return true;
    }

    static bool HandleDebugWorldEquipMoveCommand(ChatHandler* handler, uint8 world, uint8 fromSlot, uint8 toSlot)
    {
        SendWorldEquipResult(handler, "move", handler->GetPlayer()->MoveWorldEquipmentItem(world, fromSlot, toSlot));
        return true;
    }

    // Out of the set in use and into a mail to the player, in one transaction
    static bool HandleDebugWorldEquipMailCommand(ChatHandler* handler, uint8 world, uint8 slot)
    {
        Player* player = handler->GetPlayer();
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        Item* item = player->RemoveWorldEquipmentItem(world, slot, trans);
        if (!item)
        {
            SendWorldEquipResult(handler, "mail", EQUIP_ERR_ITEM_NOT_FOUND);
            return true;
        }
        item->SaveToDB(trans);
        MailDraft("World equipment", "Mailed by .debug worldequip mail").AddItem(item).SendMailTo(trans, MailReceiver(player, player->GetGUID().GetCounter()), MailSender(player, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED);
        CharacterDatabase.CommitTransaction(trans);
        SendWorldEquipResult(handler, "mail", EQUIP_ERR_OK);
        return true;
    }

    static bool HandleDebugWorldEquipDestroyCommand(ChatHandler* handler, uint8 world, uint32 key)
    {
        handler->GetPlayer()->DestroyWorldEquipmentSet(world, key);
        SendWorldEquipResult(handler, "destroy", EQUIP_ERR_OK);
        return true;
    }

    // A new item made straight into a set (as a module's migration does)
    static bool HandleDebugWorldEquipPutCommand(ChatHandler* handler, uint8 world, uint32 key, uint8 slot, uint32 itemEntry)
    {
        Player* player = handler->GetPlayer();
        Item* item = Item::CreateItem(itemEntry, 1, player);
        if (!item)
        {
            SendWorldEquipResult(handler, "put", EQUIP_ERR_ITEM_NOT_FOUND);
            return true;
        }
        InventoryResult result = player->PutWorldEquipmentSetItem(world, key, slot, item);
        if (result != EQUIP_ERR_OK)
            delete item;
        SendWorldEquipResult(handler, "put", result);
        return true;
    }
};

// MergedWorlds world equipment: a test world (MergedWorlds.WorldEquipment.TestWorld, 0 for none) whose drags are all allowed, so the core's
// containers and the client's world container slots can be tested before a game's module uses them.  Never set on a live server
class WorldEquipmentTestHandler : public WorldEquipmentHandler
{
public:
    static bool GetBlockSet(Player* player, uint8 world, uint8 block, uint32& key)
    {
        return block == WORLD_CONTAINER_EQUIPMENT ? player->GetWorldEquipmentSet(world, key) : player->GetStagedWorldEquipmentSet(world, key);
    }

    InventoryResult OnClientWear(Player* player, uint8 world, uint8 block, uint8 slot, Item* item) override
    {
        uint32 key;
        return GetBlockSet(player, world, block, key) ? player->SwapWorldEquipmentSetItem(world, key, slot, item) : EQUIP_ERR_CANT_DO_RIGHT_NOW;
    }

    InventoryResult OnClientTakeOff(Player* player, uint8 world, uint8 block, uint8 slot, uint8 bag, uint8 bagSlot) override
    {
        uint32 key;
        if (!GetBlockSet(player, world, block, key))
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        // Dropped on a carried item: the two change places
        if (bagSlot != NULL_SLOT)
            if (Item* bagItem = player->GetItemByPos(bag, bagSlot))
                return player->SwapWorldEquipmentSetItem(world, key, slot, bagItem);
        return player->TakeOffWorldEquipmentSetItem(world, key, slot, bag, bagSlot);
    }

    InventoryResult OnClientMove(Player* player, uint8 world, uint8 fromBlock, uint8 fromSlot, uint8 toBlock, uint8 toSlot) override
    {
        uint32 fromKey;
        uint32 toKey;
        if (!GetBlockSet(player, world, fromBlock, fromKey) || !GetBlockSet(player, world, toBlock, toKey))
            return EQUIP_ERR_CANT_DO_RIGHT_NOW;
        return player->MoveWorldEquipmentSetItem(world, fromKey, fromSlot, toKey, toSlot);
    }
};

// CORE-QUEUE 8a (research 34 section 10, D1624, D1855): one INFO line per call of the three progression hooks, for the rig's proofs.  Registered only with
// MW.SelfTest.Enable = 1 at startup (never on Live), so it costs nothing elsewhere
class mw_progression_probe_playerscript : public PlayerScript
{
public:
    mw_progression_probe_playerscript() : PlayerScript("mw_progression_probe_playerscript",
        { PLAYERHOOK_ON_GIVE_XP_TO_PROGRESSION, PLAYERHOOK_ON_BEFORE_LOAD_ACTIONS, PLAYERHOOK_ON_PROGRESSION_PACKET, PLAYERHOOK_ON_PROGRESSION_SUMMARY }) { }

    void OnPlayerGiveXPToProgression(Player* player, uint8 slot, uint32 xp, Unit* victim) override
    {
        LOG_INFO("server.mwclass", "MWPROBE GiveXPToProgression guid {} level {} slot {} xp {} victim {}", player->GetGUID().GetCounter(), uint32(player->GetLevel()),
            uint32(slot), xp, victim ? victim->GetEntry() : 0);
    }

    void OnPlayerBeforeLoadActions(Player* player) override
    {
        LOG_INFO("server.mwclass", "MWPROBE BeforeLoadActions guid {} inworld {} primary {}:{}", player->GetGUID().GetCounter(), player->IsInWorld() ? 1 : 0,
            uint32(player->GetPrimaryClass().cls.world), uint32(player->GetPrimaryClass().cls.id));
    }

    // CORE-QUEUE 8c: one line per summary build (at most once a second, a 0x57D answer, .mwinv progression)
    void OnPlayerProgressionSummary(Player* player, MWProgressionSummary& summary) override
    {
        LOG_INFO("server.mwclass", "MWPROBE ProgressionSummary guid {} classes {} lastseq {}", player->GetGUID().GetCounter(), uint32(summary.classes.size()),
            player->GetProgressionSummarySeq());
    }

    void OnPlayerProgressionPacket(Player* player, WorldPacket& packet) override
    {
        LOG_INFO("server.mwclass", "MWPROBE ProgressionPacket guid {} opcode 0x{:X} size {} rpos {}", player->GetGUID().GetCounter(), uint32(packet.GetOpcode()),
            uint32(packet.size()), uint32(packet.rpos()));
    }
};

void AddSC_debug_commandscript()
{
    new debug_commandscript();

    if (sConfigMgr->GetOption<bool>("MW.SelfTest.Enable", false, false))
        new mw_progression_probe_playerscript();

    if (uint32 testWorld = sConfigMgr->GetOption<uint32>("MergedWorlds.WorldEquipment.TestWorld", 0, false))
    {
        static WorldEquipmentTestHandler testHandler;
        Player::RegisterWorldEquipment(uint8(testWorld), WORLD_CONTAINER_SIZE, &testHandler);
        LOG_WARN("server.loading", "MergedWorlds world equipment: test world {} is registered (MergedWorlds.WorldEquipment.TestWorld)", testWorld);
    }
}
