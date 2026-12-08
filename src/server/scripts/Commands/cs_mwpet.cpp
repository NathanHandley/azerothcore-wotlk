/*
 * MergedWorlds class pets (chunk 24-P1, D996; MWDevNotes research 24 section 3.5): GM tools for the pets of a character, for the rig and support.
 *
 *   .mwpet list [player]    the pet that is out and every pet in the character's pet stable (current, stabled, out of slot), one line each with
 *                           its continuation, key=value so the rig can read it; name= is last on its line (a pet name can have spaces)
 *
 * Read-only.  From chat it runs in the world session update (CMSG_MESSAGECHAT is PROCESS_THREADUNSAFE), from the console in ProcessCliCommands
 * after the maps have updated, so it may read a player on another map as long as it writes nothing: a row's owning class is resolved into locals
 * (Pet::ResolveMWClassOwner), never onto the pet, and nothing is saved.  Pets parked by a class switch (owner 0, mw_owner) are not listed: they
 * need a database read (mw db covers them; chunk P3 may add them).  .mwpet focus is chunk P3's: it writes, so it needs a HasLowerSecurity test
 * this read-only list does without.  The help text is a `command` table row (SQL, not in this chunk), so until it lands the startup logs
 * "Table `command` is missing help text" for it, as for the other MergedWorlds commands
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Language.h"
#include "MWClasses.h"
#include "ObjectMgr.h"
#include "Pet.h"
#include "Player.h"
#include "RBAC.h"
#include <iterator>

using namespace Acore::ChatCommands;

class mwpet_commandscript : public CommandScript
{
public:
    mwpet_commandscript() : CommandScript("mwpet_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable mwPetCommandTable =
        {
            { "list",           HandleMWPetListCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes}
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
        handler->PSendSysMessage("      seat={} slot={} focused=no permanent=- petnumberfield=- classresolved={}", GetSeatText(player, world, key),
            slot, resolved);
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

        uint32 listed = 0;
        bool liveIsCurrent = false;
        if (pet)
        {
            uint32 const petNumber = pet->GetCharmInfo() ? pet->GetCharmInfo()->GetPetNumber() : 0;
            liveIsCurrent = petStable && petStable->CurrentPet && petStable->CurrentPet->PetNumber == petNumber;
            uint8 const world = pet->GetMWClassWorld();
            uint32 const key = pet->GetMWClassKey();
            // row: the stamp is what the stable (the row as last saved or loaded) holds; now: resolved since (at the summon or the load), not
            // saved yet
            char const* resolved = world == MW_CLASS_WORLD_NONE ? "none" :
                (liveIsCurrent && petStable->CurrentPet->MWWorld == world && petStable->CurrentPet->MWClassKey == key) ? "row" : "now";
            uint32 const ctype = pet->GetCreatureTemplate()->type;
            handler->PSendSysMessage("  pet n={} guid={} entry={} pettype={} huntermask={} ctype={} {} spell={} bucket={} name={}", petNumber,
                pet->GetGUID().GetCounter(), pet->GetEntry(), GetPetTypeText(pet->getPetType()),
                pet->HasUnitTypeMask(UNIT_MASK_HUNTER_PET) ? "yes" : "no", ctype, GetCreatureTypeName(ctype),
                pet->GetUInt32Value(UNIT_CREATED_BY_SPELL), GetBucketText(player, world, key), pet->GetName());
            handler->PSendSysMessage("      seat={} slot={} focused=yes permanent={} petnumberfield={} classresolved={}",
                GetSeatText(player, world, key), liveIsCurrent ? "0" : "-", pet->IsPermanentPetFor(player) ? "yes" : "no",
                pet->GetUInt32Value(UNIT_FIELD_PETNUMBER), resolved);
            ++listed;
        }

        if (petStable)
        {
            if (petStable->CurrentPet && !liveIsCurrent)
            {
                SendStableRow(handler, player, *petStable->CurrentPet, uint32(PET_SAVE_AS_CURRENT));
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
};

void AddSC_mwpet_commandscript()
{
    new mwpet_commandscript();
}
