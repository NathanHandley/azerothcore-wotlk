/*
 * MergedWorlds bodies and lent classes (research 31 Revision 2a; chunk 31-B22): GM tools for the state of each seated class.
 *
 *   .mwb atwork [player]    each seated class's state, one line each, every line starting "mwb atwork" so the rig can grep it.  A lent Secondary
 *                           (Player::IsClassLent: a Secondary of the Primary's world that its handler lends) reads "lent", any other "not lent".
 *                           31-B0 later adds its at-work state to the same lines and replaces the last one
 *
 * Read-only, so no HasLowerSecurity test (as .mwclass info and .mwpet list).  From chat it runs in the world session update, from the console
 * after the maps have updated, so it may read a player on another map as long as it writes nothing.  The help text is a `command` table row
 * (SQL, not in this chunk), so until it lands the startup logs "Table `command` is missing help text" for it, as for the other MergedWorlds commands
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Language.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "Player.h"
#include "RBAC.h"

using namespace Acore::ChatCommands;

class mwb_commandscript : public CommandScript
{
public:
    mwb_commandscript() : CommandScript("mwb_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable mwbCommandTable =
        {
            { "atwork",         HandleMWBAtWorkCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes }
        };
        static ChatCommandTable commandTable =
        {
            { "mwb",            mwbCommandTable }
        };
        return commandTable;
    }

    static std::string ClassToken(MWActiveClass const& slot)
    {
        if (!slot.IsSet())
            return "none";
        if (slot.info)
            return slot.info->Token;
        return std::to_string(slot.cls.world) + "/" + std::to_string(slot.cls.id);
    }

    static bool HandleMWBAtWorkCommand(ChatHandler* handler, Optional<PlayerIdentifier> playerTarget)
    {
        if (!playerTarget)
            playerTarget = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = playerTarget ? playerTarget->GetConnectedPlayer() : nullptr;
        if (!player)
        {
            handler->SendErrorMessage(LANG_PLAYER_NOT_FOUND);
            return false;
        }
        if (!player->GetClassSet().loaded)
        {
            handler->SendErrorMessage("mwb atwork: {} ({}) has no class set loaded", player->GetName(), player->GetGUID().GetCounter());
            return false;
        }

        uint32 const mapId = player->GetMapId();
        uint8 const world = MapWorlds::GetWorldOfMap(mapId);
        uint8 const form = player->GetGameFormWorld();
        handler->PSendSysMessage("mwb atwork {} ({}): map {} world {} ({}) plane {}, form {}{}", player->GetName(), player->GetGUID().GetCounter(), mapId,
            uint32(world), MWWorlds::GetWorldName(world), uint32(MapWorlds::GetPlaneOfMap(mapId)),
            form == MW_CLASS_WORLD_NONE ? std::string("none") : std::to_string(form), player->IsInWorld() ? "" : " (not in the world)");

        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        MWActiveClass const& bonus = player->GetBonusClass();
        if (primary.IsSet())
            handler->PSendSysMessage("mwb atwork Primary {} ({}): body", ClassToken(primary), MWWorlds::GetWorldName(primary.cls.world));
        else
            handler->PSendSysMessage("mwb atwork Primary none");
        if (secondary.IsSet())
            handler->PSendSysMessage("mwb atwork Secondary {} ({}): {}", ClassToken(secondary), MWWorlds::GetWorldName(secondary.cls.world),
                player->IsClassLent(MW_CLASS_SLOT_SECONDARY) ? "lent" : "not lent");
        else
            handler->PSendSysMessage("mwb atwork Secondary none: not lent");
        handler->PSendSysMessage("mwb atwork Bonus {}: not lent", ClassToken(bonus));
        handler->PSendSysMessage("mwb atwork at work: not built (31-B0)");
        return true;
    }
};

void AddSC_mwb_commandscript()
{
    new mwb_commandscript();
}
