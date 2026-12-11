/*
 * MergedWorlds Meta Progression (research 30 R2 section 9; plan E:\MW\mw-dev\scratch\s30m\PLAN.md), chunk M1-core: the .mwmeta GM table's grid half.
 *
 *   .mwmeta check                 reads the six grid tables again into a grid of its own, validates it and reports (the summary, every error,
 *                                 the notes, and per stat the sum over every node beside its cap).  The running grid is never replaced: a
 *                                 restart loads a fixed grid
 *   .mwmeta grid [node]           the running grid's summary and whether Meta Progression is on; with a node id, that node
 *   .mwmeta tune [key [value]]    lists the running MW.Meta.* values as conf lines, or sets one live and prints the conf line to keep
 *   .mwmeta state                 (30-M2a) the selected player's (or your) Meta state: roles, live copy and its start nodes, every copy and layout
 *   .mwmeta layout [spec]         (30-M2a) the live copy's held nodes in a spec (default its active one)
 *   .mwmeta grant <points> [note] (30-M2a-2, spec 5.6) test_points up (every copy counts them while MW.Meta.TestGrants is 1); only while it is 1
 *   .mwmeta revoke <points>       (30-M2a-2) test_points down, never below 0; only while MW.Meta.TestGrants is 1
 *   .mwmeta peak <primary|secondary> <level>   (30-M2a-2, a proof tool added to spec 8.5) raises a class's peak_level (never lowers it, at most the
 *                                 class's max level), so the W1 spell gate and Meta Points follow; only while MW.Meta.TestGrants is 1
 *   .mwmeta recompute [announce]  (30-M2a-2) works the live copy's points out now; replies to the GM only, unless announce (then a rise is told
 *                                 to the player too)
 *
 * The rest of the player half (learn, spec switch...) comes with M2b.  check, grid and tune read only the immutable grid and the setting atomics, so the
 * console may run them at any time; the player commands run on the world thread while the maps are idle (part 1's rule).
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWMetaMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "WorldSession.h"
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
            { "state",      HandleStateCommand,     SEC_GAMEMASTER, Console::No },
            { "layout",     HandleLayoutCommand,    SEC_GAMEMASTER, Console::No },
            { "grant",      HandleGrantCommand,     SEC_GAMEMASTER, Console::No },
            { "revoke",     HandleRevokeCommand,    SEC_GAMEMASTER, Console::No },
            { "peak",       HandlePeakCommand,      SEC_GAMEMASTER, Console::No },
            { "recompute",  HandleRecomputeCommand, SEC_GAMEMASTER, Console::No },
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
        std::string neighbors;
        for (uint16 next : node->neighbors)
            neighbors += (neighbors.empty() ? "" : ", ") + std::to_string(next);
        handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} neighbors: {}", node->id, neighbors.empty() ? std::string("none") : neighbors));
        if (node->exclusiveGroup)
        {
            auto itr = grid.groups.find(node->exclusiveGroup);
            if (itr != grid.groups.end())
                handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} group {}: at most {} held{}", node->id, itr->first, itr->second.maxHeld,
                    itr->second.hasRow ? "" : " (no mw_meta_group row: the default)"));
        }
        return true;
    }

    static std::string HeldText(std::map<uint16, MWMetaHeldNode> const& held)
    {
        std::string text;
        for (auto const& [node, heldNode] : held)
            text += (text.empty() ? "" : " ") + std::to_string(node);
        return text.empty() ? std::string("-") : text;
    }

    static bool HandleStateCommand(ChatHandler* handler)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (!player)
            return Fail(handler, "mwmeta state: select a player");
        MWMetaState const* state = player->GetMetaState();
        if (!state || !state->loaded)
            return Fail(handler, Acore::StringFormat("mwmeta state {}: no Meta state loaded", player->GetName()));
        MWMetaCombo const live = player->GetMetaLiveCombo();
        std::vector<uint16> starts;
        player->GetMetaLiveStarts(starts);
        std::string startText;
        for (uint16 id : starts)
            startText += (startText.empty() ? "" : " ") + std::to_string(id);
        auto liveItr = state->copies.find(live);
        uint8 const activeSpec = liveItr != state->copies.end() ? liveItr->second.activeSpec : 1;
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {}: Meta Progression {}; roles {} {} (seen {} {}); live {} ({} {} {} {}), spec {}, spent {}; start nodes {}",
            player->GetName(), sMWMetaMgr->IsEnabled() ? "on" : "off", player->HasClassMatrixAttributes() ? player->GetRole() : 0,
            player->HasClassMatrixAttributes() ? player->GetSecondaryRole() : 0, state->seenRole, state->seenSecondaryRole, player->GetMetaComboText(live),
            live.aWorld, live.aKey, live.bWorld, live.bKey, activeSpec, player->GetMetaSpent(live, activeSpec), startText.empty() ? std::string("none") : startText));
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {}: row {}, grid_version {} (loaded grid v{}), state_seq {}, astral {}, test {}, sources done {}, refunded this login {}, {} copies",
            player->GetName(), state->hasRow ? "yes" : "no", state->gridVersion, sMWMetaMgr->GetGrid().version, state->stateSeq, state->astralEarned, state->testPoints,
            state->sourcesDone.size(), state->refundedThisLogin, state->copies.size()));
        // 30-M2a-2: the live copy's points as worked out now (read only: the stored earned is raised by the update or .mwmeta recompute)
        if (live.IsSet())
        {
            MWMetaPoints points;
            player->GetMetaPoints(live, points);
            std::string halves;
            for (uint8 i = 0; i < 2; ++i)
            {
                uint8 const world = i == 0 ? live.aWorld : live.bWorld;
                uint32 const key = i == 0 ? live.aKey : live.bKey;
                if (world == MW_META_COMBO_WORLD_NONE)
                    continue;
                MWClassRecordRow const* row = player->GetClassRecord(world, key);
                halves += Acore::StringFormat("{}{} ({} {}) {} half {} ({}/{})", halves.empty() ? "" : ", ", RecordName(player, world, key), world, key,
                    row ? Acore::StringFormat("level {} peak {}", row->level, row->peakLevel) : std::string("no record"), points.half[i], points.num[i], points.den[i]);
            }
            handler->SendSysMessage(Acore::StringFormat("mwmeta state {} points: live {}: {}; computed {} of {}, earned {}; astral {}; test {} ({}); total {}, spent {}, free {}; "
                "points dirty {}, write pending {}{}", player->GetName(), player->GetMetaComboText(live), halves, points.computed, points.levelMax, points.storedEarned,
                points.astral, points.test, points.testCounted ? "counted" : "not counted: MW.Meta.TestGrants 0", points.total, points.spent, points.free,
                state->pointsDirty ? "yes" : "no", state->writePending ? "yes" : "no", state->peakWritePending ? " (with the peaks)" : ""));
        }
        for (auto const& [combo, copy] : state->copies)
        {
            MWMetaPoints points;
            player->GetMetaPoints(combo, points);
            // halves known (memory only, never saved): a state rebuilt from the rows has none, so it tells a kept state from a reloaded one
            handler->SendSysMessage(Acore::StringFormat("mwmeta state copy {} ({} {} {} {}){}: row {}, earned {}, computed {}, halves known {} ({} {}), spec {}, spent {} / {}, "
                "spec 1 [{}], spec 2 [{}]", player->GetMetaComboText(combo), combo.aWorld, combo.aKey, combo.bWorld, combo.bKey, combo == live ? " LIVE" : "",
                copy.hasRow ? "yes" : "no", copy.earned, points.computed, copy.halvesKnown ? "yes" : "no", copy.lastHalf[0], copy.lastHalf[1], copy.activeSpec,
                player->GetMetaSpent(combo, 1), player->GetMetaSpent(combo, 2), HeldText(copy.held[0]), HeldText(copy.held[1])));
        }
        return true;
    }

    static std::string RecordName(Player const* player, uint8 world, uint32 key)
    {
        uint16 classId = uint16(key);
        if (MWClassRecordRow const* row = player->GetClassRecord(world, key))
            classId = row->classId;
        if (MWClassInfo const* info = sMWClassMgr->GetClassInfo(MWClassId(world, classId)))
            return info->Name;
        return "?";
    }

    // 30-M2a-2: the player a points command acts on (the selected one or yourself) with its Meta state loaded, or nullptr after the reply
    static Player* GetMetaPlayer(ChatHandler* handler, char const* what)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (!player)
        {
            Fail(handler, Acore::StringFormat("mwmeta {}: select a player", what));
            return nullptr;
        }
        MWMetaState const* state = player->GetMetaState();
        if (!state || !state->loaded)
        {
            Fail(handler, Acore::StringFormat("mwmeta {} {}: no Meta state loaded", what, player->GetName()));
            return nullptr;
        }
        return player;
    }

    static std::string WriteText(Player const* player)
    {
        if (char const* block = player->GetMetaWriteBlock())
            return Acore::StringFormat("not written: {}", block);
        return "written at the next update";
    }

    // Spec 5.6: grants and revokes only while MW.Meta.TestGrants is 1, with its exact refusal (checked first, N8); then Meta on
    static bool ChangeTestPoints(ChatHandler* handler, char const* what, int32 delta, std::string const& note)
    {
        if (sMWMetaMgr->GetInt(MWMetaMgr::SETTING_TEST_GRANTS) == 0)
            return Fail(handler, "Meta Point grants are for test realms only.");
        if (!sMWMetaMgr->IsEnabled())
            return Fail(handler, Acore::StringFormat("mwmeta {}: Meta Progression is off; nothing changed", what));
        Player* player = GetMetaPlayer(handler, what);
        if (!player)
            return false;
        uint16 oldPoints = 0;
        uint16 newPoints = 0;
        player->AddMetaTestPoints(delta, oldPoints, newPoints);
        MWMetaPoints points;
        player->GetMetaPoints(player->GetMetaLiveCombo(), points);
        LOG_INFO("server.mwmeta", ".mwmeta {}: {} ({}) test points {} -> {} by {}{}", what, player->GetName(), player->GetGUID().GetCounter(), oldPoints, newPoints,
            handler->GetSession() ? handler->GetSession()->GetPlayerName() : std::string("the console"), note.empty() ? std::string() : " (note: " + note + ")");
        handler->SendSysMessage(Acore::StringFormat("mwmeta {} {}: test points {} -> {} (every copy counts them while MW.Meta.TestGrants is 1); live total {}, free {}; {}",
            what, player->GetName(), oldPoints, newPoints, points.total, points.free, newPoints == oldPoints ? std::string("nothing to write") : WriteText(player)));
        return true;
    }

    static bool HandleGrantCommand(ChatHandler* handler, uint32 amount, Tail note)
    {
        if (amount < 1 || amount > 1000)
            return Fail(handler, "mwmeta grant: points must be 1-1000");
        return ChangeTestPoints(handler, "grant", int32(amount), std::string(note));
    }

    static bool HandleRevokeCommand(ChatHandler* handler, uint32 amount)
    {
        if (amount < 1 || amount > 1000)
            return Fail(handler, "mwmeta revoke: points must be 1-1000");
        return ChangeTestPoints(handler, "revoke", -int32(amount), std::string());
    }

    static bool HandlePeakCommand(ChatHandler* handler, std::string slotName, uint32 level)
    {
        uint8 slot = MAX_MW_CLASS_SLOTS;
        if (slotName == "primary")
            slot = MW_CLASS_SLOT_PRIMARY;
        else if (slotName == "secondary")
            slot = MW_CLASS_SLOT_SECONDARY;
        else
            return Fail(handler, "mwmeta peak: primary or secondary");
        if (level < 1 || level > 255)
            return Fail(handler, "mwmeta peak: the level must be 1-255");
        if (sMWMetaMgr->GetInt(MWMetaMgr::SETTING_TEST_GRANTS) == 0)
            return Fail(handler, "mwmeta peak: for test realms only (MW.Meta.TestGrants 1): the peak never comes down");
        if (!sMWMetaMgr->IsEnabled())
            return Fail(handler, "mwmeta peak: Meta Progression is off; nothing changed");
        Player* player = GetMetaPlayer(handler, "peak");
        if (!player)
            return false;
        MWActiveClass const& active = player->GetClassSet().slots[slot];
        uint8 oldPeak = 0;
        std::string refusal;
        if (!player->RaiseClassPeakForMetaTest(slot, uint8(level), oldPeak, refusal))
            return Fail(handler, "mwmeta peak: " + refusal);
        std::string const className = active.IsSet() ? sMWClassMgr->GetClassName(active.cls) : std::string("?");
        if (oldPeak == level)
        {
            handler->SendSysMessage(Acore::StringFormat("mwmeta peak {}: {}'s peak level is already {}; nothing changed", player->GetName(), className, uint32(oldPeak)));
            return true;
        }
        handler->SendSysMessage(Acore::StringFormat("mwmeta peak {}: {} ({} {}) peak level {} -> {}; Meta Points follow at the next update; the peak is {}",
            player->GetName(), className, active.cls.world, active.key, uint32(oldPeak), level, WriteText(player)));
        return true;
    }

    static bool HandleRecomputeCommand(ChatHandler* handler, Optional<std::string> announceWord)
    {
        bool const announce = announceWord.has_value();
        if (announce && *announceWord != "announce")
            return Fail(handler, "mwmeta recompute: the only option is 'announce' (the player is told of a rise too)");
        if (!sMWMetaMgr->IsEnabled())
            return Fail(handler, "mwmeta recompute: Meta Progression is off; nothing changed");
        Player* player = GetMetaPlayer(handler, "recompute");
        if (!player)
            return false;
        MWMetaCombo const live = player->GetMetaLiveCombo();
        if (!live.IsSet())
            return Fail(handler, Acore::StringFormat("mwmeta recompute {}: no live class pair", player->GetName()));
        uint16 oldEarned = 0;
        uint16 newEarned = 0;
        if (!player->RecomputeMetaPointsNow(announce, oldEarned, newEarned))
        {
            handler->SendSysMessage(Acore::StringFormat("mwmeta recompute {}: loading, in a class switch's reload or out of the world: worked out at the next update",
                player->GetName()));
            return true;
        }
        MWMetaPoints points;
        player->GetMetaPoints(live, points);
        handler->SendSysMessage(Acore::StringFormat("mwmeta recompute {}: {}: computed {}, earned {} -> {}; {}{}", player->GetName(), player->GetMetaComboText(live),
            points.computed, oldEarned, newEarned, newEarned == oldEarned ? std::string("nothing to write") : WriteText(player),
            newEarned != oldEarned ? (announce ? "; the player was told" : "; the player was not told (add announce)") : ""));
        return true;
    }

    static bool HandleLayoutCommand(ChatHandler* handler, Optional<uint8> spec)
    {
        Player* player = handler->getSelectedPlayerOrSelf();
        if (!player)
            return Fail(handler, "mwmeta layout: select a player");
        MWMetaState const* state = player->GetMetaState();
        if (!state || !state->loaded)
            return Fail(handler, Acore::StringFormat("mwmeta layout {}: no Meta state loaded", player->GetName()));
        MWMetaCombo const live = player->GetMetaLiveCombo();
        auto itr = state->copies.find(live);
        if (itr == state->copies.end())
            return Fail(handler, Acore::StringFormat("mwmeta layout {}: the live copy {} has nothing yet", player->GetName(), player->GetMetaComboText(live)));
        uint8 const which = spec.value_or(itr->second.activeSpec);
        if (which < 1 || which > MW_META_SPEC_COUNT)
            return Fail(handler, "mwmeta layout: spec 1 or 2");
        MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
        handler->SendSysMessage(Acore::StringFormat("mwmeta layout {} {} spec {}{}: {} nodes, {} spent", player->GetName(), player->GetMetaComboText(live), which,
            which == itr->second.activeSpec ? " (active)" : "", itr->second.held[which - 1].size(), player->GetMetaSpent(live, which)));
        for (auto const& [node, heldNode] : itr->second.held[which - 1])
        {
            MWMetaNode const* info = grid.GetNode(node);
            handler->SendSysMessage(Acore::StringFormat("mwmeta layout node {} '{}' kind {} cost {} seq {}", node, info ? info->name : std::string("(not in the grid)"),
                info ? info->kind : 0, info ? info->cost : 0, heldNode.seq));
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
        // 30-M2a-2 (review N14): metaFree in every online player's Progression summary follows a running value (Enable, TestGrants, the points);
        // only a flag each (the world thread, maps idle).  Their earned follows at their next level change or a .mwmeta recompute
        for (auto const& [guid, online] : ObjectAccessor::GetPlayers())
            if (online)
                online->MarkProgressionSummaryDirty();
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
