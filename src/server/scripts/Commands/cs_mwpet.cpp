/*
 * MergedWorlds class pets (chunk 24-P1, D996; MWDevNotes research 24 section 3.5): GM tools for the pets of a character, for the rig and support.
 *
 *   .mwpet list [player]    the pet that is out and every pet in the character's pet stable (current, stabled, out of slot), one line each with
 *                           its continuation, key=value so the rig can read it; name= is last on its line (a pet name can have spaces).
 *                           24-P3a: also every held class pet out (focused=no held=yes), the held rows not out (slot 101), and a "classpets"
 *                           line: the gate, the focused bucket, the pending handover and the four temporary-unsummon entries.
 *                           24-P3c: each live pet's second line ends with alive=, hp=<cur>/<max>, react= and victim= (the rig's F-a, F-c)
 *   .mwpet focus <n>        24-P3c (BUILD-PLAN-24P3c D.4): the n-th entry (1-based) of the 0x568 list as it is now gets the focus, through the
 *                           same function as 0x569 CMSG_MW_PET_FOCUS (Player::RequestClassPetFocus: refused for a module guardian, while a
 *                           charm holds the bar, for the focused pet); no token bucket.  The GM's own character, in game.  It writes
 *   .mwpet wire [player]    24-P3c (D.4): the 0x568 SMSG_MW_CLASS_PETS list built now, its bytes in hex (header, then one line per entry) and
 *                           decoded, with how many were sent this login and whether these bytes are the last sent (same=1).  Read only: the
 *                           rig's test vector for the client reader (Lane UI, 24-P4)
 *   .mwpet follow [player]  24-P8a: the owner's movement (speed type, speed, rates) and every creature it controls (class pets, guardians,
 *                           module guardians, a charm, the critter): its follow (follower=1 when it keeps up: MWFollow::IsFollower), distance
 *                           to the owner and to its follow spot, angle, run rate, spline velocity, leash and relaunch counts; key=value,
 *                           read-only as .mwpet list
 *
 * MergedWorlds module guardians (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h), the rig-only test consumer, in-game only, only with
 * MW.ModuleGuardian.TestConsumer = 1 at startup (else nothing of it is registered and the commands refuse):
 *
 *   .mwpet guardian summon <entry> [count] [death|switch]   count (1-10, default 1) guardians of a creature entry on the code-only test row 6998
 *                           (death, the default: kept on owner death) or 6999 (switch: kept through a class switch), test world 254, passive,
 *                           with the test bar (Attack, Follow, Stay; Firebolt 3110; the first ground spell with AttributesEx4 0x20; the three
 *                           reactions)
 *   .mwpet guardian frame <n>                  the pet frame and bar to the n-th guardian of .mwpet guardian list (MWModuleGuardians::TakeFrame)
 *   .mwpet guardian list                       the frame holder and every test guardian, one line each, key=value
 *   .mwpet guardian clear                      unsummons every test guardian
 *
 * The test PlayerScript answers OnPlayerBeforePetCommand for world 254 only: one "MWGUARDIAN hook" INFO line (server.mwpet) per call, then
 * Attack, Follow, Stay, Dismiss and Stop Attack go to every test guardian, a reaction sets the bar's shown stance (the react state stays
 * passive), a pet spell from CMSG_PET_ACTION is refused (EndPetCast, SPELL_FAILED_BAD_TARGETS) and one from CMSG_PET_CAST_SPELL is ended
 * with EndPetCast(SPELL_CAST_OK); the autocast toggle is only logged.  These write (they summon and command), unlike .mwpet list.
 *
 * .mwpet list is read-only.  From chat it runs in the world session update (CMSG_MESSAGECHAT is PROCESS_THREADUNSAFE), from the console in ProcessCliCommands
 * after the maps have updated, so it may read a player on another map as long as it writes nothing: a row's owning class is resolved into locals
 * (Pet::ResolveMWClassOwner), never onto the pet, and nothing is saved.  Pets parked by a class switch (owner 0, mw_owner) are not listed: they
 * need a database read (mw db covers them; chunk P3 may add them).  .mwpet focus is chunk P3's: it writes, so it needs a HasLowerSecurity test
 * this read-only list does without.  The help text is a `command` table row (SQL, not in this chunk), so until it lands the startup logs
 * "Table `command` is missing help text" for it, as for the other MergedWorlds commands
 */

#include "CharmInfo.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "CreatureAI.h"
#include "Language.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWFollow.h"
#include "MWModuleGuardians.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerScript.h"
#include "RBAC.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TargetedMovementGenerator.h"
#include "TemporarySummon.h"
#include "WorldPacket.h"
#include "WorldScript.h"
#include <algorithm>
#include <iterator>
#include <vector>

// MergedWorlds module guardians' rig-only test consumer (MW-DEV CORE-QUEUE 8k C1)
namespace
{
    // Code-only summon-properties rows (E:\MW\SHARED.md section 5: 6998-6999 are the core's test rows, never in a DBC or a database): category
    // ally, faction 0, type pet, slot 0, flags 512.  The bad one is 6999 made category pet, which the row check drops (proof P1)
    SummonPropertiesEntry const MWTestGuardianDeathRow  = { 6998, uint32(SUMMON_CATEGORY_ALLY), 0, uint32(SUMMON_TYPE_PET), 0, 512 };
    SummonPropertiesEntry const MWTestGuardianSwitchRow = { 6999, uint32(SUMMON_CATEGORY_ALLY), 0, uint32(SUMMON_TYPE_PET), 0, 512 };
    SummonPropertiesEntry const MWTestGuardianBadRow    = { 6999, uint32(SUMMON_CATEGORY_PET),  0, uint32(SUMMON_TYPE_PET), 0, 512 };

    constexpr uint32 MW_TEST_GUARDIAN_UNIT_SPELL = 3110;   // Firebolt (Rank 1): an ordinary pet spell, sent as CMSG_PET_ACTION
    constexpr uint32 MW_TEST_GUARDIAN_MAX_COUNT = 10;

    bool MWTestGuardiansOn = false;                         // MW.ModuleGuardian.TestConsumer at startup

    // The first spell (lowest id) a pet bar sends as CMSG_PET_CAST_SPELL with a ground destination: AttributesEx4 0x20, an explicit destination,
    // not passive, no reagent.  0 when none (proof P5 then moves to CoH-H1's Goto).  Found once, at the first summon
    uint32 GetTestGroundSpell()
    {
        static uint32 const spellId = []()
        {
            for (uint32 id = 1; id < sSpellMgr->GetSpellInfoStoreSize(); ++id)
            {
                SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(id);
                if (!spellInfo || spellInfo->IsPassive() || !spellInfo->HasAttribute(SPELL_ATTR4_ALLOW_CLIENT_TARGETING) ||
                    !(spellInfo->GetExplicitTargetMask() & TARGET_FLAG_DEST_LOCATION) || spellInfo->Reagent[0] > 0)
                    continue;
                return id;
            }
            return 0u;
        }();
        return spellId;
    }

    void FillTestBar(Guardian* guardian)
    {
        CharmInfo* charmInfo = guardian->GetCharmInfo();
        if (!charmInfo)
            return;
        charmInfo->InitPetActionBar();
        if (sSpellMgr->GetSpellInfo(MW_TEST_GUARDIAN_UNIT_SPELL))
            charmInfo->SetActionBar(ACTION_BAR_INDEX_PET_SPELL_START, MW_TEST_GUARDIAN_UNIT_SPELL, ACT_DISABLED);
        if (uint32 groundSpell = GetTestGroundSpell())
            charmInfo->SetActionBar(ACTION_BAR_INDEX_PET_SPELL_START + 1, groundSpell, ACT_DISABLED);
    }

    // The bar again when a test guardian holds the frame (the summon sent the creature's own bar before FillTestBar)
    void ResendTestBar(Player* player)
    {
        if (player->GetCharmGUID())
            return;
        if (Unit* holder = ObjectAccessor::GetUnit(*player, player->GetMinionGUID()))
            if (MWModuleGuardians::GetWorld(holder) == MW_MODULE_GUARDIAN_TEST_WORLD)
                player->CharmSpellInitialize();
    }

    // The orders as stock HandlePetActionHelper gives them, CharmInfo flags included: an unscripted entry runs PetAI (PetAI::Permissible takes a
    // controllable guardian of a player), which attacks while passive only when IsCommandAttack and returns by the command state
    void TestFollow(Guardian* guardian, Player* player)
    {
        guardian->AttackStop();
        guardian->InterruptNonMeleeSpells(false);
        guardian->ClearInPetCombat();
        guardian->GetMotionMaster()->MoveFollow(player, PET_FOLLOW_DIST, guardian->GetFollowAngle());
        if (CharmInfo* charmInfo = guardian->GetCharmInfo())
        {
            charmInfo->SetCommandState(COMMAND_FOLLOW);
            charmInfo->SetIsCommandAttack(false);
            charmInfo->SetIsAtStay(false);
            charmInfo->SetIsReturning(true);
            charmInfo->SetIsCommandFollow(true);
            charmInfo->SetIsFollowing(false);
            charmInfo->RemoveStayPosition();
            charmInfo->SetForcedSpell(0);
            charmInfo->SetForcedTargetGUID();
        }
    }

    void TestStay(Guardian* guardian)
    {
        guardian->StopMovingOnCurrentPos();
        guardian->GetMotionMaster()->Clear(false);
        guardian->GetMotionMaster()->MoveIdle();
        if (CharmInfo* charmInfo = guardian->GetCharmInfo())
        {
            charmInfo->SetCommandState(COMMAND_STAY);
            charmInfo->SetIsCommandAttack(false);
            charmInfo->SetIsCommandFollow(false);
            charmInfo->SetIsFollowing(false);
            charmInfo->SetIsReturning(false);
            charmInfo->SetIsAtStay(true);
            charmInfo->SaveStayPosition(false);
            charmInfo->SetForcedSpell(0);
            charmInfo->SetForcedTargetGUID();
        }
    }

    void TestAttack(Guardian* guardian, Unit* victim)
    {
        CharmInfo* charmInfo = guardian->GetCharmInfo();
        if (!charmInfo || !guardian->IsAIEnabled || !guardian->AI())
            return;
        guardian->ClearUnitState(UNIT_STATE_FOLLOW);
        guardian->AttackStop();
        charmInfo->SetIsCommandAttack(true);
        charmInfo->SetIsAtStay(false);
        charmInfo->SetIsFollowing(false);
        charmInfo->SetIsCommandFollow(false);
        charmInfo->SetIsReturning(false);
        guardian->AI()->AttackStart(victim);
    }

    std::vector<Guardian*> GetTestGuardians(Player* player)
    {
        std::vector<Guardian*> guardians;
        MWModuleGuardians::ForEachOwned(player, MW_MODULE_GUARDIAN_TEST_WORLD, [&guardians](Guardian* guardian) { guardians.push_back(guardian); });
        return guardians;
    }
}

// Registers the test rows from OnAfterConfigLoad as a module does.  It calls on a reload too, on purpose: .reload config then shows the
// registry ignoring a late call (DEBUG for the same row, proof P1 / review R4)
class mw_guardian_test_worldscript : public WorldScript
{
public:
    mw_guardian_test_worldscript() : WorldScript("mw_guardian_test_worldscript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        MWModuleGuardians::RegisterTestEntry(&MWTestGuardianBadRow, MW_MODULE_GUARDIAN_TEST_WORLD, MW_MODULE_GUARDIAN_KEEP_THROUGH_SWITCH);
        // MergedWorlds 24-P3c (G, 8k C2; Lane Core Q-M): 6998 is also listed in 0x568 (kind 2); 6999 is not, so the rig sees both kinds
        MWModuleGuardians::RegisterTestEntry(&MWTestGuardianDeathRow, MW_MODULE_GUARDIAN_TEST_WORLD,
            MW_MODULE_GUARDIAN_KEEP_ON_OWNER_DEATH | MW_MODULE_GUARDIAN_LISTED);
        MWModuleGuardians::RegisterTestEntry(&MWTestGuardianSwitchRow, MW_MODULE_GUARDIAN_TEST_WORLD, MW_MODULE_GUARDIAN_KEEP_THROUGH_SWITCH);
    }
};

// The test module's answer to the pet-command hook, for world 254's guardians only
class mw_guardian_test_playerscript : public PlayerScript
{
public:
    mw_guardian_test_playerscript() : PlayerScript("mw_guardian_test_playerscript", { PLAYERHOOK_ON_BEFORE_PET_COMMAND }) { }

    bool OnPlayerBeforePetCommand(Player* player, Unit* pet, uint8 flag, uint32 actionOrSpell, ObjectGuid target, Position const* dest) override
    {
        if (MWModuleGuardians::GetWorld(pet) != MW_MODULE_GUARDIAN_TEST_WORLD)
            return false;

        bool const castSpell = MWModuleGuardians::IsPetCastInFlight(player);
        char const* site = flag == MW_PET_COMMAND_STOP_ATTACK ? "stopattack" :
            (flag == MW_PET_COMMAND_AUTOCAST_ON || flag == MW_PET_COMMAND_AUTOCAST_OFF) ? "autocast" : castSpell ? "castspell" : "action";
        LOG_INFO("server.mwpet", "MWGUARDIAN hook player {} ({}) pet {} (entry {}, row {}) site {} flag 0x{:02X} action {} target {} dest {}", player->GetName(),
            player->GetGUID().GetCounter(), pet->GetGUID().GetCounter(), pet->GetEntry(), pet->ToTempSummon()->m_Properties->Id, site, uint32(flag),
            actionOrSpell, target ? target.ToString() : std::string("-"),
            dest ? Acore::StringFormat("{:.2f} {:.2f} {:.2f}", dest->GetPositionX(), dest->GetPositionY(), dest->GetPositionZ()) : std::string("-"));

        std::vector<Guardian*> const guardians = GetTestGuardians(player);
        switch (flag)
        {
            case ACT_COMMAND:
                switch (actionOrSpell)
                {
                    case COMMAND_FOLLOW:
                        for (Guardian* guardian : guardians)
                            if (guardian->IsAlive())
                                TestFollow(guardian, player);
                        break;
                    case COMMAND_STAY:
                        for (Guardian* guardian : guardians)
                            if (guardian->IsAlive())
                                TestStay(guardian);
                        break;
                    case COMMAND_ATTACK:
                    {
                        Unit* victim = target ? ObjectAccessor::GetUnit(*player, target) : nullptr;
                        if (!victim || !player->IsValidAttackTarget(victim))
                        {
                            LOG_INFO("server.mwpet", "MWGUARDIAN attack refused: no valid target");
                            break;
                        }
                        for (Guardian* guardian : guardians)
                            if (guardian->IsAlive())
                                TestAttack(guardian, victim);
                        break;
                    }
                    case COMMAND_ABANDON:
                        for (Guardian* guardian : guardians)
                            guardian->UnSummon();
                        break;
                    default:
                        break;
                }
                break;
            case ACT_REACTION:
                if (actionOrSpell <= REACT_AGGRESSIVE)
                {
                    for (Guardian* guardian : guardians)
                        if (CharmInfo* charmInfo = guardian->GetCharmInfo())
                            charmInfo->SetShownReactState(ReactStates(actionOrSpell));
                    ResendTestBar(player);
                }
                break;
            case ACT_ENABLED:
            case ACT_DISABLED:
            case ACT_PASSIVE:
                // P3: a refused ordinary spell frees its button at once; P6: a ground spell accepted without a real cast ends the pending cast
                MWModuleGuardians::EndPetCast(player, pet, actionOrSpell, castSpell ? SPELL_CAST_OK : SPELL_FAILED_BAD_TARGETS);
                break;
            case MW_PET_COMMAND_STOP_ATTACK:    // as stock HandlePetStopAttack
                for (Guardian* guardian : guardians)
                {
                    guardian->AttackStop();
                    guardian->ClearInPetCombat();
                }
                break;
            default:    // the autocast toggle: logged only, as both consumers
                break;
        }
        return true;
    }
};

using namespace Acore::ChatCommands;

class mwpet_commandscript : public CommandScript
{
public:
    mwpet_commandscript() : CommandScript("mwpet_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        // MW-DEV CORE-QUEUE 8k C1: the module guardians' rig-only test consumer (MW.ModuleGuardian.TestConsumer)
        static ChatCommandTable mwPetGuardianCommandTable =
        {
            { "summon",         HandleMWPetGuardianSummonCommand,      rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No},
            { "frame",          HandleMWPetGuardianFrameCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No},
            { "list",           HandleMWPetGuardianListCommand,        rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No},
            { "clear",          HandleMWPetGuardianClearCommand,       rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No}
        };
        static ChatCommandTable mwPetCommandTable =
        {
            { "list",           HandleMWPetListCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "focus",          HandleMWPetFocusCommand,               rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No},   // MergedWorlds 24-P3c
            { "wire",           HandleMWPetWireCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},  // MergedWorlds 24-P3c
            { "follow",         HandleMWPetFollowCommand,              rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes},
            { "guardian",       mwPetGuardianCommandTable }
        };
        static ChatCommandTable commandTable =
        {
            { "mwpet",          mwPetCommandTable }
        };
        return commandTable;
    }

    static char const* GetPetTypeText(PetType type)
    {
        switch (type)
        {
            case SUMMON_PET: return "SUMMON";
            case HUNTER_PET: return "HUNTER";
            default:         return "NONE";
        }
    }

    static char const* GetCreatureTypeName(uint32 type)
    {
        static char const* const names[] = { "None", "Beast", "Dragonkin", "Demon", "Elemental", "Giant", "Undead", "Humanoid", "Critter",
            "Mechanical", "NotSpecified", "Totem", "NonCombatPet", "GasCloud" };
        return type < std::size(names) ? names[type] : "Unknown";
    }

    // The seat of (world, key) in the class set: "Primary", "Secondary", "Bonus", or "none" when it is not seated
    static char const* GetSeatText(Player const* player, uint8 world, uint32 key)
    {
        static char const* const seats[MAX_MW_CLASS_SLOTS] = { "Primary", "Secondary", "Bonus" };
        if (world == MW_CLASS_WORLD_NONE)
            return "none";
        MWClassSet const& classSet = player->GetClassSet();
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
            if (classSet.slots[slot].IsSet() && classSet.slots[slot].cls.world == world && classSet.slots[slot].key == key)
                return seats[slot];
        return "none";
    }

    // "world:key Name" for an owning class, "none" for none.  The class is found by its seat, else by the character's record of that key, else
    // (WoW and EverQuest, whose key is the class id) by the key itself
    static std::string GetBucketText(Player const* player, uint8 world, uint32 key)
    {
        if (world == MW_CLASS_WORLD_NONE)
            return "none";
        MWClassSet const& classSet = player->GetClassSet();
        MWClassId cls;
        for (MWActiveClass const& slot : classSet.slots)
            if (slot.IsSet() && slot.cls.world == world && slot.key == key)
                cls = slot.cls;
        if (!cls.IsSet())
            for (MWClassRecordRow const& row : classSet.records)
                if (row.world == world && row.key == key)
                    cls = MWClassId(world, row.classId);
        if (!cls.IsSet() && key <= 0xFFFF)
            cls = MWClassId(world, uint16(key));
        return Acore::StringFormat("{}:{} {}", uint32(world), key, sMWClassMgr->GetClassName(cls));
    }

    // One pet of the stable that is not out (slot: 0 current, 1-5 stabled, 100 out of slot)
    static void SendStableRow(ChatHandler* handler, Player const* player, PetStable::PetInfo const& info, uint32 slot)
    {
        uint8 world = info.MWWorld;
        uint32 key = info.MWClassKey;
        char const* resolved = "row";
        if (world == MW_CLASS_WORLD_NONE)
        {
            Pet::ResolveMWClassOwner(player, info.CreatedBySpellId, info.CreatureId, info.Type, world, key);     // 24-P1b (T312): with the entry
            resolved = world == MW_CLASS_WORLD_NONE ? "none" : "now";
        }
        CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(info.CreatureId);
        std::string ctype = "-";
        if (creatureTemplate)
            ctype = Acore::StringFormat("{} {}", uint32(creatureTemplate->type), GetCreatureTypeName(creatureTemplate->type));
        handler->PSendSysMessage("  pet n={} guid=- entry={} pettype={} huntermask=- ctype={} spell={} bucket={} name={}", info.PetNumber,
            info.CreatureId, GetPetTypeText(info.Type), ctype, info.CreatedBySpellId, GetBucketText(player, world, key), info.Name);
        handler->PSendSysMessage("      seat={} slot={} focused=no permanent=- petnumberfield=- classresolved={} held=-{}", GetSeatText(player, world, key),
            slot, resolved, info.WasCurrent ? " wascurrent=1" : "");
    }

    // MergedWorlds 24-P3a: a live class pet's two lines (the focused one, or a held one)
    static void SendLivePetRows(ChatHandler* handler, Player* player, Pet* pet, PetStable const* petStable, bool focused, bool& liveIsCurrent)
    {
        uint32 const petNumber = pet->GetCharmInfo() ? pet->GetCharmInfo()->GetPetNumber() : 0;
        PetStable::PetInfo const* row = nullptr;
        char const* slotText = "-";
        if (petStable && petStable->CurrentPet && petStable->CurrentPet->PetNumber == petNumber)
        {
            row = &petStable->CurrentPet.value();
            slotText = "0";
            if (focused)
                liveIsCurrent = true;
        }
        else if (petStable)
        {
            for (PetStable::PetInfo const& info : petStable->ClassPets)
                if (info.PetNumber == petNumber)
                {
                    row = &info;
                    slotText = "101";
                }
        }
        uint8 const world = pet->GetMWClassWorld();
        uint32 const key = pet->GetMWClassKey();
        // row: the stamp is what the stable (the row as last saved or loaded) holds; now: resolved since (at the summon or the load), not
        // saved yet
        char const* resolved = world == MW_CLASS_WORLD_NONE ? "none" : (row && row->MWWorld == world && row->MWClassKey == key) ? "row" : "now";
        uint32 const ctype = pet->GetCreatureTemplate()->type;
        handler->PSendSysMessage("  pet n={} guid={} entry={} pettype={} huntermask={} ctype={} {} spell={} bucket={} name={}", petNumber,
            pet->GetGUID().GetCounter(), pet->GetEntry(), GetPetTypeText(pet->getPetType()),
            pet->HasUnitTypeMask(UNIT_MASK_HUNTER_PET) ? "yes" : "no", ctype, GetCreatureTypeName(ctype),
            pet->GetUInt32Value(UNIT_CREATED_BY_SPELL), GetBucketText(player, world, key), pet->GetName());
        // 24-P3c: alive=, hp=, react= and victim= (the low guid of the unit it attacks, - none) last (the P3a / P3b parsers read key=value in
        // any order)
        Unit* const victim = pet->GetVictim();
        handler->PSendSysMessage("      seat={} slot={} focused={} permanent={} petnumberfield={} classresolved={} held={} petbucket={} alive={} hp={}/{} react={} victim={}",
            GetSeatText(player, world, key), slotText, focused ? "yes" : "no", pet->IsPermanentPetFor(player) ? "yes" : "no",
            pet->GetUInt32Value(UNIT_FIELD_PETNUMBER), resolved, pet->IsMWHeld() ? "yes" : "no", uint32(player->BucketForMinion(pet)),
            pet->IsAlive() ? 1 : 0, pet->GetHealth(), pet->GetMaxHealth(), uint32(pet->GetReactState()),
            victim ? std::to_string(victim->GetGUID().GetCounter()) : std::string("-"));
    }

    static bool HandleMWPetListCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        // Design check S3: Player::GetPet asks the map before its own in-world test, and IsPermanentPetFor asks the module's class hook, which
        // calls GetPet; a player still loading or in a far teleport has no live fields to show
        bool const inWorld = player->IsInWorld();
        Pet* pet = inWorld ? player->GetPet() : nullptr;
        PetStable const* petStable = player->GetPetStable();

        handler->PSendSysMessage("mwpet {} ({}): out={} lastpetspell={} lastpetnumber={} tempunsummoned={}{}{}", player->GetName(),
            player->GetGUID().GetCounter(), inWorld ? (pet ? "1" : "0") : "-", player->GetLastPetSpell(), player->GetLastPetNumber(),
            player->GetTemporaryUnsummonedPetNumber(), inWorld ? "" : " notinworld", petStable ? "" : " nostable");

        // MergedWorlds 24-P3a: the gate, the focused bucket, the pending handover, the four temporary-unsummon entries (bucket:number/spell)
        std::string temp;
        for (uint8 bucket = 0; bucket < MAX_MW_PET_BUCKETS; ++bucket)
        {
            Player::MWTempUnsummonedPet const& entry = player->GetTempUnsummonedPet(bucket);
            temp += Acore::StringFormat(" temp{}={}/{}", uint32(bucket), entry.petNumber, entry.spellId);
        }
        handler->PSendSysMessage("  classpets enable={} focusedbucket={} handover={} live={} frame={}{}", Player::IsClassPetsEnabled() ? 1 : 0,
            uint32(player->GetFocusedPetBucket()), player->IsClassPetHandoverPending() ? 1 : 0, inWorld ? uint32(player->GetClassPets().size()) : 0,
            player->GetMinionGUID().GetCounter(), temp);

        uint32 listed = 0;
        bool liveIsCurrent = false;
        std::vector<uint32> liveNumbers;
        if (pet)
        {
            SendLivePetRows(handler, player, pet, petStable, true, liveIsCurrent);
            liveNumbers.push_back(pet->GetCharmInfo() ? pet->GetCharmInfo()->GetPetNumber() : 0);
            ++listed;
        }
        // MergedWorlds 24-P3a: the held class pets out
        if (inWorld)
        {
            for (Pet* classPet : player->GetClassPets())
            {
                if (classPet == pet)
                    continue;
                bool unused = false;
                SendLivePetRows(handler, player, classPet, petStable, false, unused);
                liveNumbers.push_back(classPet->GetCharmInfo() ? classPet->GetCharmInfo()->GetPetNumber() : 0);
                ++listed;
            }
        }

        if (petStable)
        {
            if (petStable->CurrentPet && !liveIsCurrent)
            {
                SendStableRow(handler, player, *petStable->CurrentPet, uint32(PET_SAVE_AS_CURRENT));
                ++listed;
            }
            // MergedWorlds 24-P3a: the held rows not out (slot 101; a second slot-0 row waiting for LoadPet shows wascurrent=1)
            for (PetStable::PetInfo const& info : petStable->ClassPets)
            {
                if (std::find(liveNumbers.begin(), liveNumbers.end(), info.PetNumber) != liveNumbers.end())
                    continue;
                SendStableRow(handler, player, info, uint32(PET_SAVE_AS_CLASS_CURRENT));
                ++listed;
            }
            for (uint32 i = 0; i < petStable->StabledPets.size(); ++i)
            {
                if (petStable->StabledPets[i])
                {
                    SendStableRow(handler, player, *petStable->StabledPets[i], uint32(PET_SAVE_FIRST_STABLE_SLOT) + i);
                    ++listed;
                }
            }
            for (PetStable::PetInfo const& info : petStable->UnslottedPets)
            {
                SendStableRow(handler, player, info, uint32(PET_SAVE_NOT_IN_SLOT));
                ++listed;
            }
        }

        handler->PSendSysMessage("mwpet {}: {} pet(s) listed", player->GetName(), listed);
        return true;
    }

    // MergedWorlds 24-P8a: the speed type names of .mwpet follow (UnitMoveType order)
    static char const* GetSpeedTypeText(UnitMoveType type)
    {
        static char const* const names[MAX_MOVE_TYPE] = { "walk", "run", "runback", "swim", "swimback", "turn", "flight", "flightback", "pitch" };
        return uint32(type) < MAX_MOVE_TYPE ? names[type] : "unknown";
    }

    // MergedWorlds 24-P8a: what a controlled creature is to its player
    static char const* GetFollowKindText(Player const* player, Creature const* unit)
    {
        if (unit->GetGUID() == player->GetCritterGUID())
            return "critter";
        if (unit->GetGUID() == player->GetCharmGUID())
            return "charm";
        if (unit->IsPet())
            return unit->GetGUID() == player->GetPetGUID() ? "pet" : (player->IsClassPet(unit->GetGUID()) ? "heldpet" : "otherpet");
        if (MWModuleGuardians::IsModuleGuardian(unit))
            return "moduleguardian";
        if (unit->IsGuardian())
            return unit->IsControllableGuardian() ? "guardian" : "guardiannobar";
        return "minion";
    }

    // MergedWorlds 24-P8a (plan G): one owner line, one line per creature in the player's m_Controlled (and its critter), one tail line.  Read
    // from chat in the world session update or from the console after the maps updated (both while every map is idle); writes nothing
    static bool HandleMWPetFollowCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        if (!player->IsInWorld())
        {
            handler->PSendSysMessage("mwpetfollow {} ({}): notinworld", player->GetName(), player->GetGUID().GetCounter());
            return true;
        }

        UnitMoveType const speedType = player->m_movementInfo.GetSpeedType();
        bool const moving = player->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_FORWARD | MOVEMENTFLAG_BACKWARD | MOVEMENTFLAG_STRAFE_LEFT |
            MOVEMENTFLAG_STRAFE_RIGHT);
        handler->PSendSysMessage("mwpetfollow {} ({}): keepup={} classpets={} map={} x={:.2f} y={:.2f} z={:.2f} o={:.2f} stype={} speed={:.2f} "
            "rate={:.3f} runrate={:.3f} moving={} flying={} combat={}", player->GetName(), player->GetGUID().GetCounter(),
            MWFollow::IsEnabled() ? 1 : 0, Player::IsClassPetsEnabled() ? 1 : 0, player->GetMapId(), player->GetPositionX(), player->GetPositionY(),
            player->GetPositionZ(), player->GetOrientation(), GetSpeedTypeText(speedType), player->GetSpeed(speedType),
            player->GetSpeedRate(speedType), player->GetSpeedRate(MOVE_RUN), moving ? 1 : 0, player->IsFlying() ? 1 : 0,
            player->IsInCombat() ? 1 : 0);

        std::vector<ObjectGuid> guids;
        for (Unit* unit : player->m_Controlled)
            guids.push_back(unit->GetGUID());
        if (ObjectGuid const critter = player->GetCritterGUID())
            if (std::find(guids.begin(), guids.end(), critter) == guids.end())
                guids.push_back(critter);

        uint32 shown = 0;
        uint32 followers = 0;
        for (ObjectGuid const& guid : guids)
        {
            Unit* unit = ObjectAccessor::GetUnit(*player, guid);
            Creature* creature = unit ? unit->ToCreature() : nullptr;
            if (!creature)
                continue;

            // Its follow: the top generator when that is a follow (target, range); the spot is the owner's position at the unit's follow angle
            // and the generator's distance (combat reach + range), without the collision cut
            MotionMaster const* motionMaster = creature->GetMotionMaster();
            FollowMovementGenerator<Creature> const* follow = motionMaster->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE ?
                static_cast<FollowMovementGenerator<Creature> const*>(motionMaster->top()) : nullptr;
            float const range = follow ? follow->GetFollowRange() : PET_FOLLOW_DIST;
            float const angle = Position::NormalizeOrientation(creature->GetFollowAngle());
            float const spotDistance = creature->GetCombatReach() + range;
            float const spotX = player->GetPositionX() + std::cos(player->GetOrientation() + angle) * spotDistance;
            float const spotY = player->GetPositionY() + std::sin(player->GetOrientation() + angle) * spotDistance;
            bool const isFollower = MWFollow::IsFollower(creature, player);
            MWFollow::FollowStats const stats = MWFollow::GetStats(creature);

            handler->PSendSysMessage("  follow guid={} entry={} kind={} follower={} motion={} target={} d={:.2f} dz={:.2f} spotd={:.2f} ang={:.2f} "
                "range={:.2f} rate={:.3f} trate={:.3f} v={:.2f} fly={} jump=- leash={} relaunch={} combat={} alive={}", creature->GetGUID().GetCounter(),
                creature->GetEntry(), GetFollowKindText(player, creature), isFollower ? 1 : 0, uint32(motionMaster->GetCurrentMovementGeneratorType()),
                follow && follow->GetTarget() ? follow->GetTarget()->GetGUID().GetCounter() : 0,
                creature->GetExactDist2d(player->GetPositionX(), player->GetPositionY()), creature->GetPositionZ() - player->GetPositionZ(),
                creature->GetExactDist2d(spotX, spotY), angle, range, creature->GetSpeedRate(MOVE_RUN), creature->GetSpeedRate(speedType),
                creature->movespline->Finalized() ? 0.0f : creature->movespline->Velocity(), creature->IsFlying() ? 1 : 0, stats.leashes,
                stats.relaunches, creature->IsInCombat() ? 1 : 0, creature->IsAlive() ? 1 : 0);
            ++shown;
            if (isFollower)
                ++followers;
        }

        handler->PSendSysMessage("mwpetfollow {}: {} unit(s), {} follower(s)", player->GetName(), shown, followers);
        return true;
    }

    // MergedWorlds 24-P3c (D.4): the flag names of a 0x568 entry
    static std::string GetClassPetsFlagsText(uint8 flags)
    {
        std::string text;
        if (flags & MW_CLASS_PETS_FLAG_FOCUSED)
            text += " focused";
        if (flags & MW_CLASS_PETS_FLAG_HELD)
            text += " held";
        if (flags & MW_CLASS_PETS_FLAG_DEAD)
            text += " dead";
        if (flags & MW_CLASS_PETS_FLAG_PERMANENT)
            text += " permanent";
        if (flags & MW_CLASS_PETS_FLAG_TEMPORARY)
            text += " temporary";
        return text.empty() ? std::string("none") : text.substr(1);
    }

    static std::string HexBytes(uint8 const* bytes, size_t count)
    {
        std::string text;
        for (size_t i = 0; i < count; ++i)
            text += Acore::StringFormat("{}{:02X}", i ? " " : "", uint32(bytes[i]));
        return text;
    }

    // MergedWorlds 24-P3c (D.4): .mwpet focus <n>.  The world session update (chat is THREADUNSAFE): the world thread while every map is idle
    // (THREAD R-T1 as amended)
    static bool HandleMWPetFocusCommand(ChatHandler* handler, uint32 index)
    {
        Player* player = handler->GetSession()->GetPlayer();
        std::vector<Player::MWClassPetWireEntry> entries;
        player->BuildClassPetsEntries(entries);
        if (index < 1 || index > entries.size())
        {
            // Not a position in the list: the same answer as 0x569 with a guid that is no class pet
            MWClassPetFocusResult const result = player->RequestClassPetFocus(ObjectGuid::Empty);
            handler->PSendSysMessage("mwpet focus n={} guid=-: {} (the list has {} entries)", index, Player::GetClassPetFocusResultText(result), entries.size());
            return false;
        }

        Player::MWClassPetWireEntry const& entry = entries[index - 1];
        MWClassPetFocusResult const result = player->RequestClassPetFocus(entry.guid);
        if (result != MW_CLASS_PET_FOCUS_OK)
            player->MarkClassPetsDirty(true);   // as a refused 0x569: the client's view resyncs
        handler->PSendSysMessage("mwpet focus n={} guid={} kind={}: {}", index, entry.guid.GetCounter(), uint32(entry.kind),
            Player::GetClassPetFocusResultText(result));
        return result == MW_CLASS_PET_FOCUS_OK;
    }

    // MergedWorlds 24-P3c (D.4): .mwpet wire [player].  Read only (the .mwpet list rule above)
    static bool HandleMWPetWireCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }

        std::vector<Player::MWClassPetWireEntry> entries;
        player->BuildClassPetsEntries(entries);
        WorldPacket data(SMSG_MW_CLASS_PETS, 3 + entries.size() * MW_CLASS_PETS_ENTRY_SIZE);
        Player::BuildClassPetsPacket(data, entries);
        std::vector<uint8> const& lastSent = player->GetClassPetsLastSent();
        bool const same = player->GetClassPetsSentCount() && lastSent.size() == data.size() &&
            std::equal(lastSent.begin(), lastSent.end(), data.contents());

        handler->PSendSysMessage("mwpet wire {} ({}): enable={} bytes={} count={} sent={} same={}{}", player->GetName(), player->GetGUID().GetCounter(),
            Player::IsClassPetsEnabled() ? 1 : 0, data.size(), entries.size(), player->GetClassPetsSentCount(), same ? 1 : 0,
            player->IsInWorld() ? "" : " notinworld");
        handler->PSendSysMessage("  head {}", HexBytes(data.contents(), 3));
        for (size_t i = 0; i < entries.size(); ++i)
        {
            Player::MWClassPetWireEntry const& entry = entries[i];
            handler->PSendSysMessage("  e{} {}", i + 1, HexBytes(data.contents() + 3 + i * MW_CLASS_PETS_ENTRY_SIZE, MW_CLASS_PETS_ENTRY_SIZE));
            handler->PSendSysMessage("  n={} guid={} kind={} flags=0x{:02X} ({}) seat={} world={} key={} entry={}", i + 1, entry.guid.GetCounter(),
                uint32(entry.kind), uint32(entry.flags), GetClassPetsFlagsText(entry.flags), uint32(entry.seat), uint32(entry.world), entry.classKey,
                entry.entry);
        }
        handler->PSendSysMessage("mwpet wire {}: {} entries", player->GetName(), entries.size());
        return true;
    }

    // MW-DEV CORE-QUEUE 8k C1: the module guardians' test consumer.  The commands run in the world session update (chat is THREADUNSAFE)
    static bool CheckTestGuardians(ChatHandler* handler)
    {
        if (MWTestGuardiansOn)
            return true;
        handler->SendErrorMessage("mwpet guardian: off (MW.ModuleGuardian.TestConsumer = 0 at startup)");
        return false;
    }

    static bool HandleMWPetGuardianSummonCommand(ChatHandler* handler, uint32 entry, Optional<uint32> count, Optional<std::string> row)
    {
        if (!CheckTestGuardians(handler))
            return false;

        Player* player = handler->GetSession()->GetPlayer();
        if (!sObjectMgr->GetCreatureTemplate(entry))
        {
            handler->SendErrorMessage("mwpet guardian: no creature template {}", entry);
            return false;
        }

        SummonPropertiesEntry const* properties = &MWTestGuardianDeathRow;
        if (row && *row == "switch")
            properties = &MWTestGuardianSwitchRow;
        else if (row && *row != "death")
        {
            handler->SendErrorMessage("mwpet guardian: row is death (6998) or switch (6999)");
            return false;
        }

        uint32 const wanted = std::min(std::max(count.value_or(1), 1u), MW_TEST_GUARDIAN_MAX_COUNT);
        uint32 summoned = 0;
        for (uint32 i = 0; i < wanted; ++i)
        {
            Position const pos = player->GetNearPosition(3.0f, float(2 * M_PI) * i / wanted);
            TempSummon* summon = player->SummonCreature(entry, pos, TEMPSUMMON_CORPSE_DESPAWN, 0, 0, properties);
            if (!summon)
                break;
            if (!summon->IsGuardian() || !MWModuleGuardians::IsOwnedBy(summon, player))
            {
                handler->PSendSysMessage("mwpet guardian: summon {} is not a module guardian of {}: unsummoned", summon->GetGUID().GetCounter(), player->GetName());
                summon->UnSummon();
                break;
            }
            Guardian* guardian = static_cast<Guardian*>(summon);
            guardian->SetReactState(REACT_PASSIVE);
            FillTestBar(guardian);
            guardian->GetMotionMaster()->MoveFollow(player, PET_FOLLOW_DIST, guardian->GetFollowAngle());
            ++summoned;
        }
        ResendTestBar(player);

        handler->PSendSysMessage("mwpet guardian: {} of {} guardian(s) of entry {} summoned on row {} (unit spell {}, ground spell {})", summoned, wanted, entry,
            properties->Id, MW_TEST_GUARDIAN_UNIT_SPELL, GetTestGroundSpell());
        return summoned > 0;
    }

    static bool HandleMWPetGuardianFrameCommand(ChatHandler* handler, uint32 index)
    {
        if (!CheckTestGuardians(handler))
            return false;

        Player* player = handler->GetSession()->GetPlayer();
        std::vector<Guardian*> const guardians = GetTestGuardians(player);
        if (index < 1 || index > guardians.size())
        {
            handler->SendErrorMessage("mwpet guardian: n is 1-{} (.mwpet guardian list)", guardians.size());
            return false;
        }

        Guardian* guardian = guardians[index - 1];
        bool const taken = MWModuleGuardians::TakeFrame(player, guardian);
        handler->PSendSysMessage("mwpet guardian: frame to n={} guid={}: {}", index, guardian->GetGUID().GetCounter(), taken ? "taken" : "refused");
        return taken;
    }

    static bool HandleMWPetGuardianListCommand(ChatHandler* handler)
    {
        if (!CheckTestGuardians(handler))
            return false;

        Player* player = handler->GetSession()->GetPlayer();
        ObjectGuid const frameGuid = player->GetMinionGUID();
        Unit* holder = frameGuid ? ObjectAccessor::GetUnit(*player, frameGuid) : nullptr;
        char const* holderKind = !frameGuid ? "none" : !holder ? "unknown" : holder->IsPet() ? "classpet" :
            MWModuleGuardians::IsModuleGuardian(holder) ? "moduleguardian" : "other";
        handler->PSendSysMessage("mwpet guardian {} ({}): frame={} holder={} charm={} petslot={} getpet={}", player->GetName(), player->GetGUID().GetCounter(),
            frameGuid.GetCounter(), holderKind, player->GetCharmGUID().GetCounter(), player->GetPetGUID().GetCounter(), player->GetPet() ? "yes" : "no");

        std::vector<Guardian*> const guardians = GetTestGuardians(player);
        for (uint32 i = 0; i < guardians.size(); ++i)
        {
            Guardian* guardian = guardians[i];
            CharmInfo const* charmInfo = guardian->GetCharmInfo();
            handler->PSendSysMessage("  n={} guid={} entry={} row={} flags=0x{:X} alive={} react={} shown={} frame={}", i + 1, guardian->GetGUID().GetCounter(),
                guardian->GetEntry(), guardian->m_Properties->Id, MWModuleGuardians::GetFlags(guardian), guardian->IsAlive() ? 1 : 0,
                uint32(guardian->GetReactState()), charmInfo && charmInfo->HasShownReactState() ? int32(charmInfo->GetShownReactState()) : -1,
                guardian->GetGUID() == frameGuid ? "yes" : "no");
        }
        handler->PSendSysMessage("mwpet guardian {}: {} guardian(s)", player->GetName(), guardians.size());
        return true;
    }

    static bool HandleMWPetGuardianClearCommand(ChatHandler* handler)
    {
        if (!CheckTestGuardians(handler))
            return false;

        Player* player = handler->GetSession()->GetPlayer();
        std::vector<Guardian*> const guardians = GetTestGuardians(player);
        for (Guardian* guardian : guardians)
            guardian->UnSummon();
        handler->PSendSysMessage("mwpet guardian {}: {} guardian(s) unsummoned", player->GetName(), guardians.size());
        return true;
    }
};

void AddSC_mwpet_commandscript()
{
    new mwpet_commandscript();

    // MW-DEV CORE-QUEUE 8k C1: the module guardians' test consumer, rig only (read once at startup, code default 0)
    MWTestGuardiansOn = sConfigMgr->GetOption<bool>("MW.ModuleGuardian.TestConsumer", false, false);
    if (MWTestGuardiansOn)
    {
        new mw_guardian_test_worldscript();
        new mw_guardian_test_playerscript();
        LOG_WARN("server.loading", "MergedWorlds module guardians: the rig-only test consumer is on (MW.ModuleGuardian.TestConsumer = 1)");
    }
}
