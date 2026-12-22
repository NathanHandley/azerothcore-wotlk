/*
 * MergedWorlds bodies and lent classes (research 31 Revision 2a; chunk 31-B22): GM tools for the state of each seated class.
 *
 *   .mwb atwork [player]    each seated class's state, one line each, every line starting "mwb atwork" so the rig can grep it.  A lent Secondary
 *                           (Player::IsClassLent: a Secondary of the Primary's world that its handler lends) reads "lent", any other "not lent".
 *                           31-B0 later adds its at-work state to the same lines and replaces the last one
 *   .mwb charmspells        (MW-DEV CORE-QUEUE 8m-A) the targeted charmed creature's spell list (MWCharmSpells.h): one line per entry, each
 *                           starting "mwb charmspells", with its source, floor, autocast state, bar slot and running cooldown, then the bar, the
 *                           totals and whether its own AI authors the charm
 *
 * Read-only, so no HasLowerSecurity test (as .mwclass info and .mwpet list).  From chat it runs in the world session update, from the console
 * after the maps have updated, so it may read a player on another map as long as it writes nothing.  The help text is a `command` table row
 * (SQL, not in this chunk), so until it lands the startup logs "Table `command` is missing help text" for it, as for the other MergedWorlds commands
 */

#include "CharmInfo.h"
#include "Chat.h"
#include "Creature.h"
#include "CommandScript.h"
#include "Language.h"
#include "MWCharmSpells.h"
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
            { "atwork",         HandleMWBAtWorkCommand,                rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::Yes },
            { "charmspells",    HandleMWBCharmSpellsCommand,           rbac::RBAC_PERM_COMMAND_DEBUG_INFO,     Console::No  }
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

    static char const* CharmSpellSourceName(MWCharmSpellSource source)
    {
        switch (source)
        {
            case MW_CHARM_SPELL_AUTHORED:
                return "authored";
            case MW_CHARM_SPELL_MODULE:
                return "module";
            case MW_CHARM_SPELL_DEFAULT:
                return "default";
        }
        return "?";
    }

    static char const* CharmSpellStateName(uint8 state)
    {
        switch (state)
        {
            case ACT_ENABLED:
                return "autocast on";
            case ACT_DISABLED:
                return "autocast off";
            case ACT_PASSIVE:
                return "no autocast";
        }
        return "-";
    }

    // Read-only, the GM's selection on the GM's own map (the session update)
    static bool HandleMWBCharmSpellsCommand(ChatHandler* handler)
    {
        Creature* creature = handler->getSelectedCreature();
        if (!creature)
        {
            handler->SendErrorMessage(LANG_SELECT_CREATURE);
            return false;
        }
        CharmInfo* charmInfo = creature->GetCharmInfo();
        if (!creature->IsCharmed() || !charmInfo)
        {
            handler->PSendSysMessage("mwb charmspells {} (entry {}): not charmed", creature->GetGUID().ToString(), creature->GetEntry());
            return true;
        }

        uint32 counts[3] = { 0, 0, 0 };
        for (MWCharmSpell const& entry : charmInfo->GetMWCharmSpells())
        {
            int32 barSlot = -1;
            for (uint8 slot = ACTION_BAR_INDEX_START; slot < ACTION_BAR_INDEX_END; ++slot)
            {
                UnitActionBarEntry const* barEntry = charmInfo->GetActionBarEntry(slot);
                if (barEntry->IsActionBarForSpell() && barEntry->GetAction() == entry.SpellId)
                {
                    barSlot = slot;
                    break;
                }
            }
            if (entry.Source <= MW_CHARM_SPELL_DEFAULT)
                ++counts[entry.Source];
            handler->PSendSysMessage("mwb charmspells {} {}: floor {} ms, {}{}, bar {}, data {}, cd {} ms", entry.SpellId, CharmSpellSourceName(entry.Source),
                entry.CooldownFloorMs, entry.IsListed() ? CharmSpellStateName(entry.State) : "stock", entry.Passive ? ", passive" : "",
                barSlot < 0 ? std::string("-") : std::to_string(barSlot), entry.ModuleData, creature->GetSpellCooldown(entry.SpellId));
        }

        std::string bar;
        for (uint8 slot = ACTION_BAR_INDEX_START; slot < ACTION_BAR_INDEX_END; ++slot)
        {
            UnitActionBarEntry const* barEntry = charmInfo->GetActionBarEntry(slot);
            bar += Acore::StringFormat("{}{}:{:02X}", slot ? " " : "", barEntry->GetAction(), uint32(barEntry->GetType()));
        }
        handler->PSendSysMessage("mwb charmspells bar {}", bar);
        uint8 const world = MapWorlds::GetWorldOfMap(creature->GetMapId());
        handler->PSendSysMessage("mwb charmspells {} (entry {}) {} by {}: {} authored, {} module, {} default; world {} switch {}; charm authored {}",
            creature->GetGUID().ToString(), creature->GetEntry(), creature->isPossessed() ? "possessed" : "charmed", creature->GetCharmerGUID().ToString(),
            counts[0], counts[1], counts[2], uint32(world), MWCharmSpells::IsEnabledForWorld(world) ? 1 : 0,
            MWCharmSpells::IsCharmAuthored(creature) ? "yes" : "no");
        return true;
    }
};

void AddSC_mwb_commandscript()
{
    new mwb_commandscript();
}
