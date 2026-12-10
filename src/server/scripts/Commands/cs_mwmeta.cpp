/*
 * MergedWorlds Meta Progression (research 30 R2 section 9; plan E:\MW\mw-dev\scratch\s30m\PLAN.md), chunk M1-core: the .mwmeta GM table's grid half.
 *
 *   .mwmeta check                 reads the six grid tables again into a grid of its own, validates it and reports (the summary, every error,
 *                                 the notes, and per stat the sum over every node beside its cap).  The running grid is never replaced: a
 *                                 restart loads a fixed grid
 *   .mwmeta grid [node]           the running grid's summary and whether Meta Progression is on; with a node id, that node
 *   .mwmeta tune [key [value]]    lists the running MW.Meta.* values as conf lines, or sets one live and prints the conf line to keep
 *
 * The player half (state, layout, learn, spec, grant...) comes with M2a and M2b.  Reads only the immutable grid and the setting atomics, so the
 * console may run it at any time.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "MWMetaMgr.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include <map>

using namespace Acore::ChatCommands;

class mwmeta_commandscript : public CommandScript
{
public:
    mwmeta_commandscript() : CommandScript("mwmeta_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable mwmetaCommandTable =
        {
            { "check",      HandleCheckCommand,     SEC_GAMEMASTER, Console::Yes },
            { "grid",       HandleGridCommand,      SEC_GAMEMASTER, Console::Yes },
            { "tune",       HandleTuneCommand,      SEC_GAMEMASTER, Console::Yes },
        };
        static ChatCommandTable commandTable =
        {
            { "mwmeta",     mwmetaCommandTable }
        };
        return commandTable;
    }

    static bool Fail(ChatHandler* handler, std::string const& text)
    {
        handler->SendSysMessage(text);
        handler->SetSentErrorMessage(true);
        return false;
    }

    static void SendGridLines(ChatHandler* handler, MWMetaGrid const& grid, bool withSums)
    {
        handler->SendSysMessage("mwmeta check: " + grid.Summary());
        uint32 shown = 0;
        for (std::string const& error : grid.errors)
        {
            if (++shown > 25)
            {
                handler->SendSysMessage(Acore::StringFormat("mwmeta check: ... and {} more errors (the server log has them at the next restart)", grid.errors.size() - 25));
                break;
            }
            handler->SendSysMessage("mwmeta check error: " + error);
        }
        for (std::string const& note : grid.notes)
            handler->SendSysMessage("mwmeta check note: " + note);
        if (!withSums || !grid.present)
            return;

        // The highest total per stat, as an upper bound: every node's effects summed (no path or points limit), beside the stat's cap
        std::map<uint8, float> sums;
        for (auto const& [id, node] : grid.nodes)
            for (MWMetaEffect const& effect : node.effects)
                sums[effect.stat] += effect.value;
        for (auto const& [stat, sum] : sums)
        {
            MWMetaStatInfo const* info = GetMWMetaStatInfo(stat);
            std::string capText = "no cap";
            auto itr = grid.caps.find(stat);
            if (itr != grid.caps.end())
                capText = Acore::StringFormat("cap {} .. {}", itr->second.hasMin ? Acore::StringFormat("{}", itr->second.minTotal) : std::string("-"),
                    itr->second.hasMax ? Acore::StringFormat("{}", itr->second.maxTotal) : std::string("-"));
            handler->SendSysMessage(Acore::StringFormat("mwmeta check stat {} {}: every node {}; {}", stat, info ? info->name : "?", sum, capText));
        }
    }

    static bool HandleCheckCommand(ChatHandler* handler)
    {
        MWMetaGrid grid;
        grid.LoadFromDB();
        grid.Validate();
        SendGridLines(handler, grid, true);
        MWMetaGrid const& running = sMWMetaMgr->GetGrid();
        handler->SendSysMessage(Acore::StringFormat("mwmeta check: the running grid is v{} ({}); the tables now hold v{}. A restart loads the tables.",
            running.version, running.present ? (running.IsValid() ? "valid" : "with errors") : "no grid", grid.version));
        return true;
    }

    static bool HandleGridCommand(ChatHandler* handler, Optional<uint16> nodeId)
    {
        MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
        if (!nodeId)
        {
            handler->SendSysMessage(Acore::StringFormat("mwmeta grid: Meta Progression is {} (MW.Meta.Enable {}, the grid {})",
                sMWMetaMgr->IsEnabled() ? "on" : "off", sMWMetaMgr->GetInt(MWMetaMgr::SETTING_ENABLE),
                grid.present ? (grid.IsValid() ? "valid" : "has errors") : "absent"));
            handler->SendSysMessage("mwmeta grid: " + grid.Summary());
            std::string starts;
            for (uint16 id : grid.starts)
                if (MWMetaNode const* node = grid.GetNode(id))
                    starts += Acore::StringFormat("{}{} (role {}, {} {})", starts.empty() ? "" : ", ", id, node->startRole, node->x, node->y);
            if (!starts.empty())
                handler->SendSysMessage("mwmeta grid starts: " + starts);
            handler->SendSysMessage("mwmeta grid top levels: " + sMWMetaMgr->DescribeTopLevels());
            return true;
        }

        MWMetaNode const* node = grid.GetNode(*nodeId);
        if (!node)
            return Fail(handler, Acore::StringFormat("mwmeta grid: no node {} in the running grid", *nodeId));
        handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} '{}': kind {}{}, cell ({}, {}), start_role {}, world_tag {}, group {}, cost {}, icon '{}'",
            node->id, node->name, node->kind, node->IsStart() ? " (start)" : "", node->x, node->y, node->startRole, node->worldTag, node->exclusiveGroup,
            node->cost, node->icon));
        for (MWMetaEffect const& effect : node->effects)
        {
            MWMetaStatInfo const* info = GetMWMetaStatInfo(effect.stat);
            handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} effect: stat {} {} {}{}", node->id, effect.stat, info ? info->name : "?",
                effect.value, (effect.flags & MW_META_EFFECT_OUT_OF_COMBAT) ? " (out of combat)" : ""));
        }
        std::string neighbours;
        for (uint16 next : node->neighbours)
            neighbours += (neighbours.empty() ? "" : ", ") + std::to_string(next);
        handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} neighbours: {}", node->id, neighbours.empty() ? std::string("none") : neighbours));
        if (node->exclusiveGroup)
        {
            auto itr = grid.groups.find(node->exclusiveGroup);
            if (itr != grid.groups.end())
                handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} group {}: at most {} held{}", node->id, itr->first, itr->second.maxHeld,
                    itr->second.hasRow ? "" : " (no mw_meta_group row: the default)"));
        }
        return true;
    }

    static bool HandleTuneCommand(ChatHandler* handler, Optional<std::string> key, Optional<std::string> value)
    {
        if (!key || !value)
        {
            handler->SendSysMessage("Running Meta Progression values (paste a line into worldserver.conf, then .reload config, to keep a change):");
            for (std::string const& line : sMWMetaMgr->DescribeSettings())
                if (!key || line.find(*key) != std::string::npos)
                    handler->SendSysMessage("  " + line);
            handler->SendSysMessage("Change one now: .mwmeta tune <key> <value>, e.g. .mwmeta tune PointsPerClass 10 or .mwmeta tune TopLevel.5 60");
            return true;
        }
        std::string reply;
        if (!sMWMetaMgr->TuneSetting(*key, *value, reply))
            return Fail(handler, "Not changed: " + reply);
        handler->SendSysMessage("Set " + reply + ". It is lost at a restart or .reload config; to keep it, put this line in the env's worldserver.conf:");
        handler->SendSysMessage(reply);
        return true;
    }
};

// The settings: at startup and at every .reload config (World::LoadConfigSettings -> OnAfterConfigLoad)
class mwmeta_worldscript : public WorldScript
{
public:
    mwmeta_worldscript() : WorldScript("mwmeta_worldscript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool reload) override
    {
        sMWMetaMgr->LoadSettings(reload);
    }
};

void AddSC_mwmeta_commandscript()
{
    new mwmeta_commandscript();
    new mwmeta_worldscript();
}
