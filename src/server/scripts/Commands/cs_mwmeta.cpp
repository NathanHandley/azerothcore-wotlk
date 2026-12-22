/*
 * MergedWorlds Meta Progression (research 30 R2 section 9; plan E:\MW\mw-dev\scratch\s30m\PLAN.md), chunk M1-core: the .mwmeta GM table's grid half.
 *
 *   .mwmeta check                 reads the six grid tables again into a grid of its own, validates it and reports (the summary, every error,
 *                                 the notes, and per stat the sum over every node beside its cap).  The running grid is never replaced: a
 *                                 restart loads a fixed grid
 *   .mwmeta grid [node]           the running grid's summary and whether Meta Progression is on; with a node id, that node
 *   .mwmeta tune [key [value]]    lists the running MW.Meta.* values as conf lines, or sets one live and prints the conf line to keep
 *   .mwmeta state                 (30-M2a) the selected player's (or your) Meta state: roles, live copy and its start nodes, every copy and layout;
 *                                 30-M3a-core: the bonus vector (every total that is not 0, "(cap)" where a cap clamped it) and what it was built with
 *   .mwmeta layout [spec]         (30-M2a) the live copy's held nodes in a spec (default its active one)
 *   .mwmeta grant <points> [note] (30-M2a-2, spec 5.6) test_points up (every copy counts them while MW.Meta.TestGrants is 1); only while it is 1
 *   .mwmeta revoke <points>       (30-M2a-2) test_points down, never below 0; only while MW.Meta.TestGrants is 1
 *   .mwmeta peak <primary|secondary> <level>   (30-M2a-2, a proof tool added to spec 8.5) raises a class's peak_level (never lowers it, at most the
 *                                 class's max level), so the W1 spell gate and (the Primary's only, 2026-12-15) Meta Points follow; only while
 *                                 MW.Meta.TestGrants is 1
 *   .mwmeta recompute [announce]  (30-M2a-2) works the live copy's points out now; replies to the GM only, unless announce (then a rise is told
 *                                 to the player too).  30-M3a-core: then the bonus vector too (applied at once on a change, in the world)
 *
 *   .mwmeta learn <node...> [-node...] [seq=<n>] [grid=<v>]   (30-M2b-core, spec 8.5) one apply (op 0) on the live layout, checked as the player's would
 *                                 be (Player::ApplyMetaSet): the nodes named are bought, the ones named with a minus refunded, all as one set (D1308's
 *                                 "refund A and buy B").  seq and grid: what the set is staged against (default: the state and grid now; a proof of 6, 7)
 *   .mwmeta unlearn <node...> [seq=<n>] [grid=<v>]   the same, every node named refunded
 *   .mwmeta reset [seq=<n>] [grid=<v>]   (30-M2b-core) op 1: every held node of the live layout refunded, the starts kept
 *   .mwmeta spec <1|2>            (30-M2b-core) the live copy's active spec at once: no cast, no combat or place check (a proof tool, spec 8.5)
 *   .mwmeta specswitch <1|2|cancel> [seq=<n>] [grid=<v>]   (30-M2b-core) op 2 (the switch with its timer or spell, checked as the player's) or op 3
 *
 *   .mwmeta send state            (30-M4, spec 8.1) builds SMSG_MW_META_STATE for the selected player (or you), sends it to that client, and replies
 *                                 its byte count, an FNV-1a 32 digest of its body and its first bytes in hex
 *   .mwmeta send grid <part> [page|all] [spec]   (30-M4, spec 8.2) the same for SMSG_MW_META_GRID: part 0 nodes, 1 edges, 2 strings, 4 astral pins,
 *                                 5 stat texts, 6 node texts (30-M4b; one page, default 0, or all), or 3 a view of the live copy's layout in a spec
 *                                 (default its active one).  Wire version 3 (30-M4b).  A last word "hex" (30-M4b, for Lane UI's readers) also prints
 *                                 every byte of each message in hex (96 bytes a line) and logs it whole at INFO (server.mwmeta): .mwmeta send state hex
 *   .mwmeta packet <request|apply> <hex>   (30-M4) feeds the bytes (the body after the opcode, up to 2048) to the selected player's (or your)
 *                                 session as CMSG_MW_META_REQUEST (0x56C) or CMSG_MW_META_APPLY (0x56D), through the real handler: its windows, its
 *                                 checks, its answer to that client (state, pages, chat line).  Replies lastResult and the states sent before and after.
 *                                 30-M4b: both messages start with version 3 (`.mwmeta packet request 03 00` asks for the state)
 *   .mwmeta link <node>           (30-M4b, plan metagrid 7) the chat link of a node of the running grid, |Hmwmeta:<node>:<grid version>|h[<name>]|h, as
 *                                 a link and as raw text (pipes doubled).  Console too: it reads only the immutable grid
 *   .mwmeta source [<id> clear] [player]   (T1290) the Meta Points of progress achievements (mw_meta_point_source) of the selected player (or you, or
 *                                 the player named; console too): each source, paid (when, how many points) or not.  <id> clear, a test tool, takes a
 *                                 paid one back: its row goes at once, and the next check pays it again while its level holds and MW.Meta.SourcePoints
 *                                 is 1.  The achievement stays
 *   .mwmeta resetall [confirm]    (T1192) every character's Meta layouts reset, every class pair and both specs, the points refunded (the starts
 *                                 stay); administrator (3), console and SOAP too.  Alone: a dry run (the database's node rows and the online players'
 *                                 nodes; nothing changed).  confirm: online players in memory, then every node row of every character deleted in one
 *                                 async transaction on the characters queue (state_seq raised, a login notice set).  Refused while a login is under
 *                                 way, in a rollover window and in cluster mode.  Allowed while Meta Progression is off (told at a login with it on)
 *
 * check, grid and tune read only the immutable grid and the setting atomics, so the console may run them at any time; the player commands run on the
 * world thread while the maps are idle (part 1's rule).  learn, unlearn, reset and specswitch honor MW.Meta.ApplyIntervalMs like the player's ops
 * (.mwmeta tune ApplyIntervalMs 0 for a quick rig).  An op a GM runs on another player uses that player's rate window, so the player's own next op
 * may answer 8 (busy) right after it (review N7).
 */

#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWMetaMgr.h"
#include "MWStandby.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "QueryResult.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TC9Sidecar.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "Spell.h"
#include "SpellInfo.h"
#include <atomic>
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
            { "learn",      HandleLearnCommand,     SEC_GAMEMASTER, Console::No },
            { "unlearn",    HandleUnlearnCommand,   SEC_GAMEMASTER, Console::No },
            { "reset",      HandleResetCommand,     SEC_GAMEMASTER, Console::No },
            { "spec",       HandleSpecCommand,      SEC_GAMEMASTER, Console::No },
            { "specswitch", HandleSpecSwitchCommand, SEC_GAMEMASTER, Console::No },
            { "send",       HandleSendCommand,      SEC_GAMEMASTER, Console::No },
            { "packet",     HandlePacketCommand,    SEC_GAMEMASTER, Console::No },
            { "link",       HandleLinkCommand,      SEC_GAMEMASTER, Console::Yes },
            { "mech",       HandleMechCommand,      SEC_GAMEMASTER, Console::Yes },
            { "source",     HandleSourceCommand,    SEC_GAMEMASTER, Console::Yes },
            { "resetall",   HandleResetAllCommand,  SEC_ADMINISTRATOR, Console::Yes },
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
        handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} '{}': kind {}{}, at ({}, {}), start_role {}, world_tag {}, group {}, cost {}, role_mask {}, band {}, icon '{}'",
            node->id, node->name, node->kind, node->IsStart() ? " (start)" : "", node->x, node->y, node->startRole, node->worldTag, node->exclusiveGroup,
            node->cost, node->roleMask, node->band, node->icon));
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
        // 30-M4b: its edges' drawing and its text lines
        std::string shapes;
        for (MWMetaEdge const& edge : grid.edges)
            if (edge.a == node->id || edge.b == node->id)
                shapes += Acore::StringFormat("{}{}-{} shape {}{}", shapes.empty() ? "" : ", ", edge.a, edge.b, edge.shape,
                    edge.shape == MW_META_EDGE_SHAPE_ARC_CENTER ? Acore::StringFormat(" about ({}, {})", edge.cx, edge.cy) : std::string());
        if (!shapes.empty())
            handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} edges: {}", node->id, shapes));
        for (MWMetaNodeText const& text : grid.nodeTexts)
            if (text.node == node->id)
                handler->SendSysMessage(Acore::StringFormat("mwmeta grid node {} text {} (worlds 0x{:04X}): {}", node->id, text.idx, text.worlds, text.text));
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
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {}: row {}, grid_version {} (loaded grid v{}), state_seq {}, astral {} (not counted), test {}, point sources done {}, refunded this login {}, {} copies",
            player->GetName(), state->hasRow ? "yes" : "no", state->gridVersion, sMWMetaMgr->GetGrid().version, state->stateSeq, state->astralEarned, state->testPoints,
            state->sourcesDone.size(), state->refundedThisLogin, state->copies.size()));
        // 30-M2b-core: the last op's outcome (spec 8.1 lastResult) and the spec switch under way
        std::string switchText = "none";
        if (player->IsMetaSpecSwitching())
            switchText = Acore::StringFormat("to spec {} of {}, {} ms left ({})", state->specSwitch.spec, player->GetMetaComboText(state->specSwitch.combo),
                player->GetMetaSpecSwitchMsLeft(), state->specSwitch.spellId ? Acore::StringFormat("spell {}{}", state->specSwitch.spellId,
                state->specSwitch.castLanded ? ", landed" : "") : std::string("timer"));
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {}: last result {} ({}); spec switch {}; states sent {}{}; editable {}", player->GetName(),
            uint32(state->lastResult), GetMWMetaResultText(state->lastResult), switchText, state->stateSends, state->stateSendPending ? " (one pending)" : "",
            player->IsMetaEditable() ? "yes" : "no"));
        // 30-M3a-core: the bonus vector as the read sites see it, what it was built with, and whether the stats have seen it
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {} bonus: [{}]; built in combat {}, out-of-combat effects {}, PvP scale {}; {}; computes {}, applies {}{}",
            player->GetName(), GetMWMetaBonusText(player->GetMetaBonusVector(), state->bonusCappedMask), state->bonusBuiltInCombat ? "yes" : "no",
            state->bonusHasOutOfCombat ? "yes" : "no", state->bonusBuiltScale, state->bonusUnapplied ? "NOT applied yet" : "applied", state->bonusComputes,
            state->bonusApplies, state->bonusDirty ? "; dirty (worked out at the next update)" : ""));
        // The numbers read sites 1, 2 and 10 feed, as the stats hold them now (for the proofs: compare with and without a node)
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {} numbers: max health {}, max mana {}, run rate {}, swim rate {}, mounted {}, in a vehicle {}, in combat {}",
            player->GetName(), player->GetMaxHealth(), player->GetMaxPower(POWER_MANA), player->GetSpeedRate(MOVE_RUN), player->GetSpeedRate(MOVE_SWIM),
            player->IsMounted() ? "yes" : "no", player->GetVehicle() ? "yes" : "no", player->IsInCombat() ? "yes" : "no"));
        // 30-M3b-core: the stored numbers the new sites feed (7 crit, 43 hit, 8 attack timers, 10 flight), the regen tick and the pool maximums of
        // site 2's other branches (for the proofs; the per-hit sites are measured in combat)
        handler->SendSysMessage(Acore::StringFormat("mwmeta state {} numbers2: flight rate {}, melee crit {}, ranged crit {}, spell crit {}, melee hit {}, ranged hit {}, "
            "spell hit {}, attack time {} {} {}, attack speed on the timers {}, rage max {}, energy max {}, runic max {}, SP max {}, endurance max {}, tick {}{}",
            player->GetName(), player->GetSpeedRate(MOVE_FLIGHT), player->GetFloatValue(PLAYER_CRIT_PERCENTAGE), player->GetFloatValue(PLAYER_RANGED_CRIT_PERCENTAGE),
            player->GetFloatValue(PLAYER_SPELL_CRIT_PERCENTAGE1 + SPELL_SCHOOL_FIRE), player->m_modMeleeHitChance, player->m_modRangedHitChance,
            player->m_modSpellHitChance, player->GetAttackTime(BASE_ATTACK), player->GetAttackTime(OFF_ATTACK), player->GetAttackTime(RANGED_ATTACK),
            state->attackSpeedApplied, player->GetMaxPower(POWER_RAGE), player->GetMaxPower(POWER_ENERGY), player->GetMaxPower(POWER_RUNIC_POWER),
            player->GetMaxPower(POWER_RO_SP), player->GetMaxPower(POWER_COH_ENDURANCE), state->bonusHasTick ? "on" : "off",
            state->bonusFormRefresh ? "; a form refresh pending" : ""));
        if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
            handler->SendSysMessage(Acore::StringFormat("mwmeta state {} bonus: a game form of world {} is on: the sites inside math its engine replaces (3-9, 41-43) "
                "skip the vector; site 1 reads only the stats of that world's set (1 and 32 not in the Ragnarok or City of Heroes form, 33 only in the City of "
                "Heroes form); 2 and 34-38 by pool, 10, 17, 39, 40, 45-50 read it, 11 and 12 unless the form regenerates by its own rules", player->GetName(), uint32(player->GetGameFormWorld())));
        // 30-M2a-2: the live copy's points as worked out now (read only: the stored earned is raised by the update or .mwmeta recompute).  Since
        // 2026-12-15 only the Primary (the combo's a record) earns: "half H (U/T)" is its points over its level-ups gained / to the top; the
        // Secondary is named with "no points"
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
                std::string const levelText = row ? Acore::StringFormat("level {} peak {}", row->level, row->peakLevel) : std::string("no record");
                if (i == 0)
                    halves += Acore::StringFormat("Primary {} ({} {}) {} half {} ({}/{})", RecordName(player, world, key), world, key, levelText,
                        points.half[0], points.num[0], points.den[0]);
                else
                    halves += Acore::StringFormat(", Secondary {} ({} {}) {} no points", RecordName(player, world, key), world, key, levelText);
            }
            handler->SendSysMessage(Acore::StringFormat("mwmeta state {} points: live {}: {}; computed {} of {}, earned {}; astral {} (not counted); test {} ({}); total {}, spent {}, free {}; "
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

    // T1290.  The world thread while the maps are idle (a command): the player's state may be read and changed
    static bool HandleSourceCommand(ChatHandler* handler, Optional<uint16> id, Optional<EXACT_SEQUENCE("clear")> clear, Optional<PlayerIdentifier> target)
    {
        if (id && !clear)
            return Fail(handler, "Syntax: .mwmeta source [<id> clear] [player]");
        if (!target)
            target = PlayerIdentifier::FromTargetOrSelf(handler);
        Player* player = target ? target->GetConnectedPlayer() : nullptr;
        if (!player)
            return Fail(handler, "mwmeta source: select or name a player who is online");
        MWMetaState const* state = player->GetMetaState();
        if (!state || !state->loaded)
            return Fail(handler, Acore::StringFormat("mwmeta source {}: no Meta state loaded", player->GetName()));
        if (id)
        {
            if (!player->ClearMetaSource(*id))
                return Fail(handler, Acore::StringFormat("mwmeta source {}: source {} is not paid", player->GetName(), *id));
            handler->SendSysMessage(Acore::StringFormat("mwmeta source {}: source {} taken back", player->GetName(), *id));
            return true;
        }
        std::map<uint16, MWMetaPointSource> sources = sMWMetaMgr->GetPointSources();
        for (auto const& [paidId, paid] : state->sourcesDone)
            if (!sources.count(paidId))
                sources[paidId].name = "not in mw_meta_point_source";
        uint32 paidPoints = 0;
        for (auto const& [sourceId, paid] : state->sourcesDone)
            paidPoints += paid.points;
        handler->SendSysMessage(Acore::StringFormat("mwmeta source {}: {} of {} sources paid, {} points; MW.Meta.SourcePoints {}", player->GetName(),
            state->sourcesDone.size(), sources.size(), paidPoints, sMWMetaMgr->GetInt(MWMetaMgr::SETTING_SOURCE_POINTS)));
        for (auto const& [sourceId, source] : sources)
        {
            auto itr = state->sourcesDone.find(sourceId);
            std::string const paidText = itr != state->sourcesDone.end() ? Acore::StringFormat("PAID {} on map {} at {}{}", uint32(itr->second.points), itr->second.map,
                itr->second.doneAt, itr->second.dirty ? " (row not written yet)" : "") : std::string("not paid");
            handler->SendSysMessage(Acore::StringFormat("mwmeta source {} id {}: world {} level {}, {} points, achievement {}{} ({}): {}", player->GetName(), sourceId,
                uint32(source.world), uint32(source.classLevel), uint32(source.points), source.achievement,
                source.achievement != 0 && player->HasAchieved(source.achievement) ? " done" : "", source.name, paidText));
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
        // Since 2026-12-15 only the Primary's peak moves Meta Points; a Secondary's still raises its spell gate (W1)
        handler->SendSysMessage(Acore::StringFormat("mwmeta peak {}: {} ({} {}) peak level {} -> {}; {}; the peak is {}",
            player->GetName(), className, active.cls.world, active.key, uint32(oldPeak), level,
            slot == MW_CLASS_SLOT_PRIMARY ? "Meta Points follow at the next update" : "a Secondary gives no Meta Points (only its spell gate follows)",
            WriteText(player)));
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
        // 30-M3a-core: the bonus vector from the live layout as it is now
        MWMetaState const* state = player->GetMetaState();
        uint32 const appliesBefore = state ? state->bonusApplies : 0;
        bool const changed = player->RecomputeMetaBonus("a GM recompute");
        bool const applied = state && state->bonusApplies != appliesBefore;     // review N8: an unchanged but unapplied vector is applied too
        handler->SendSysMessage(Acore::StringFormat("mwmeta recompute {} bonus: [{}]; {}{}", player->GetName(), GetMWMetaBonusText(player->GetMetaBonusVector(),
            state ? state->bonusCappedMask : MWMetaStatMask()), changed ? "changed" : "unchanged", applied ? ", applied (stats, speeds, OnPlayerMetaBonusChanged)" : ""));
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

    // ================================================================== 30-M2b-core: the apply engine's commands

    // What a learn, unlearn, reset or specswitch names: node ids (a leading minus: a refund in learn), seq=<n> and grid=<v> (what the op is staged
    // against; default the state and grid now), and plain words (specswitch's 1, 2 or cancel)
    struct MetaOpArgs
    {
        std::vector<uint16> adds;
        std::vector<uint16> removes;
        Optional<uint32> seq;
        Optional<uint32> grid;
        std::vector<std::string> words;
    };

    // nodes: 0 none allowed (a word instead), 1 learn (a minus refunds), 2 unlearn (every node refunded)
    static bool ParseMetaArgs(ChatHandler* handler, char const* what, std::string_view text, uint8 nodes, MetaOpArgs& args)
    {
        for (std::string_view token : Acore::Tokenize(text, ' ', false))
        {
            if (token.substr(0, 4) == "seq=" || token.substr(0, 5) == "grid=")
            {
                bool const isSeq = token[0] == 's';
                Optional<uint32> value = Acore::StringTo<uint32>(token.substr(isSeq ? 4 : 5));
                if (!value)
                    return Fail(handler, Acore::StringFormat("mwmeta {}: '{}' is not {}=<number>", what, token, isSeq ? "seq" : "grid"));
                (isSeq ? args.seq : args.grid) = value;
                continue;
            }
            if (nodes == 0)
            {
                args.words.emplace_back(token);
                continue;
            }
            bool const minus = !token.empty() && token[0] == '-';
            Optional<uint16> node = Acore::StringTo<uint16>(minus ? token.substr(1) : token);
            if (!node || *node == 0)
                return Fail(handler, Acore::StringFormat("mwmeta {}: '{}' is not a node id (1-65535){}", what, token, nodes == 1 ? ", -<id> to refund" : ""));
            if (nodes == 2 || minus)
                args.removes.push_back(*node);
            else
                args.adds.push_back(*node);
        }
        return true;
    }

    static std::string GmName(ChatHandler* handler)
    {
        return handler->GetSession() ? "GM " + handler->GetSession()->GetPlayerName() : std::string("the console");
    }

    // One reply after an op: its result, then the live layout as it stands
    static bool ReplyMetaOp(ChatHandler* handler, Player* player, char const* what, uint8 result, std::string const& detail, bool wrote)
    {
        MWMetaState const* state = player->GetMetaState();
        MWMetaCombo const live = player->GetMetaLiveCombo();
        std::string layout = "no live class pair";
        if (state && live.IsSet())
        {
            MWMetaPoints points;
            player->GetMetaPoints(live, points);
            auto itr = state->copies.find(live);
            uint8 const spec = itr != state->copies.end() ? itr->second.activeSpec : 1;
            layout = Acore::StringFormat("live {} spec {} [{}], spent {} of {}, free {}; state {}", player->GetMetaComboText(live), spec,
                itr != state->copies.end() ? HeldText(itr->second.held[spec - 1]) : std::string("-"), points.spent, points.total, points.free, state->stateSeq);
        }
        handler->SendSysMessage(Acore::StringFormat("mwmeta {} {}: {} {} ({}): {}; {}{}", what, player->GetName(), result == MW_META_RESULT_OK ? "done" : "refused",
            uint32(result), GetMWMetaResultText(result), detail, layout, result != MW_META_RESULT_OK ? "; nothing changed" : (wrote ? "; " + WriteText(player) : std::string())));
        if (result != MW_META_RESULT_OK)
        {
            handler->SetSentErrorMessage(true);
            return false;
        }
        return true;
    }

    static bool HandleSetCommand(ChatHandler* handler, char const* what, std::string_view text, uint8 nodes)
    {
        MetaOpArgs args;
        if (!ParseMetaArgs(handler, what, text, nodes, args))
            return false;
        if (args.adds.empty() && args.removes.empty())
            return Fail(handler, nodes == 1 ? "mwmeta learn: name a node (and -<node> to refund one in the same set)" : "mwmeta unlearn: name a node");
        Player* player = GetMetaPlayer(handler, what);
        if (!player)
            return false;
        MWMetaState const* state = player->GetMetaState();
        std::string detail;
        uint8 const result = player->ApplyMetaSet(args.adds, args.removes, args.seq.value_or(state->stateSeq), args.grid.value_or(sMWMetaMgr->GetGrid().version),
            GmName(handler), detail);
        return ReplyMetaOp(handler, player, what, result, detail, true);
    }

    static bool HandleLearnCommand(ChatHandler* handler, Tail text)
    {
        return HandleSetCommand(handler, "learn", text, 1);
    }

    static bool HandleUnlearnCommand(ChatHandler* handler, Tail text)
    {
        return HandleSetCommand(handler, "unlearn", text, 2);
    }

    static bool HandleResetCommand(ChatHandler* handler, Tail text)
    {
        MetaOpArgs args;
        if (!ParseMetaArgs(handler, "reset", text, 0, args))
            return false;
        if (!args.words.empty())
            return Fail(handler, "mwmeta reset: only seq=<n> and grid=<v> may follow");
        Player* player = GetMetaPlayer(handler, "reset");
        if (!player)
            return false;
        MWMetaState const* state = player->GetMetaState();
        std::string detail;
        uint8 const result = player->ResetMetaLayout(args.seq.value_or(state->stateSeq), args.grid.value_or(sMWMetaMgr->GetGrid().version), GmName(handler), detail);
        return ReplyMetaOp(handler, player, "reset", result, detail, true);
    }

    static bool HandleSpecCommand(ChatHandler* handler, uint32 spec)
    {
        Player* player = GetMetaPlayer(handler, "spec");
        if (!player)
            return false;
        std::string detail;
        bool changed = false;
        if (!player->SetMetaSpecNow(uint8(std::min<uint32>(spec, 255)), GmName(handler), detail, changed))
            return Fail(handler, Acore::StringFormat("mwmeta spec {}: {}", player->GetName(), detail));
        // Review N5: "written at the next update" only when the spec changed
        return ReplyMetaOp(handler, player, "spec", MW_META_RESULT_OK, detail, changed);
    }

    static bool HandleSpecSwitchCommand(ChatHandler* handler, Tail text)
    {
        MetaOpArgs args;
        if (!ParseMetaArgs(handler, "specswitch", text, 0, args))
            return false;
        if (args.words.size() != 1)
            return Fail(handler, "mwmeta specswitch: 1, 2 or cancel");
        Player* player = GetMetaPlayer(handler, "specswitch");
        if (!player)
            return false;
        std::string const& word = args.words.front();
        if (word == "cancel")
        {
            // Op 3: lastResult 11 when a switch was under way; with none, nothing to cancel and nothing changes
            if (!player->CancelMetaSpecSwitch("op 3 (.mwmeta specswitch cancel)"))
                return Fail(handler, Acore::StringFormat("mwmeta specswitch {}: no spec switch under way; nothing changed", player->GetName()));
            uint8 const result = player->GetMetaState()->lastResult;
            handler->SendSysMessage(Acore::StringFormat("mwmeta specswitch {}: cancelled, lastResult {} ({}); nothing changed", player->GetName(), uint32(result),
                GetMWMetaResultText(result)));
            return true;
        }
        Optional<uint32> spec = Acore::StringTo<uint32>(word);
        if (!spec || *spec > 255)
            return Fail(handler, "mwmeta specswitch: 1, 2 or cancel");
        MWMetaState const* state = player->GetMetaState();
        std::string detail;
        uint8 const result = player->StartMetaSpecSwitch(uint8(*spec), args.seq.value_or(state->stateSeq), args.grid.value_or(sMWMetaMgr->GetGrid().version),
            GmName(handler), detail);
        return ReplyMetaOp(handler, player, "specswitch", result, detail, false);
    }

    // 30-M2b-core (review S4, spec 4.2): a running value may have lowered a total (MW.Meta.TestGrants 0 leaves the test points uncounted), so the
    // live layout is checked against free below 0 at the player's next update (Player::_UpdateMetaPoints, then _ResetMetaIfOverspent).  writePending
    // runs that update without a recompute (N14: earned is never raised by a tune) and writes only what is dirty: nothing, unless the check reset.
    // The world thread while the maps are idle (a command, .reload config)
    static void MarkOverspentCheck(Player* player)
    {
        if (MWMetaState* state = player->GetMetaState())
            if (state->loaded)
            {
                state->writePending = true;
                // 30-M3a-core: a running value may change the bonus vector (MW.Meta.Enable, MW.Meta.PvPScale); worked out at the player's next update
                state->bonusDirty = true;
                // 30-M4: and the state (flags, maxEarnable, the caps); pushed at the next update only while Meta Progression is on
                state->stateSendPending = true;
            }
    }

    // ================================================================== 30-M4: the wire's commands

    // FNV-1a 32 over a message's body (the bytes after the opcode): a proof compares it with the digest of the bytes it expects
    static uint32 MetaDigest(WorldPacket const& data)
    {
        uint32 hash = 2166136261u;
        if (data.size())
        {
            uint8 const* bytes = data.contents();
            for (std::size_t i = 0; i < data.size(); ++i)
            {
                hash ^= bytes[i];
                hash *= 16777619u;
            }
        }
        return hash;
    }

    static std::string MetaHexHead(WorldPacket const& data, std::size_t max)
    {
        static char const* const digits = "0123456789abcdef";
        std::string text;
        std::size_t const shown = std::min(data.size(), max);
        if (shown)
        {
            uint8 const* bytes = data.contents();
            for (std::size_t i = 0; i < shown; ++i)
            {
                text += digits[bytes[i] >> 4];
                text += digits[bytes[i] & 0x0F];
            }
        }
        if (data.size() > max)
            text += "...";
        return text.empty() ? std::string("-") : text;
    }

    static void ReplyMetaSent(ChatHandler* handler, Player* player, char const* what, WorldPacket const& data, bool hex = false)
    {
        handler->SendSysMessage(Acore::StringFormat("mwmeta send {}: {}, {} bytes, digest {:08X}; {}", player->GetName(), what, data.size(), MetaDigest(data),
            MetaHexHead(data, 48)));
        if (!hex)
            return;
        // 30-M4b: the whole body (after the opcode) in hex, for a reader's test vector: 96 bytes a chat line, the whole of it in one log line
        std::string const all = MetaHexHead(data, data.size());
        for (std::size_t offset = 0; offset < all.size(); offset += 192)
            handler->SendSysMessage(Acore::StringFormat("mwmeta send hex +{}: {}", offset / 2, all.substr(offset, 192)));
        LOG_INFO("server.mwmeta", ".mwmeta send {} hex: {}, {} bytes, digest {:08X}: {}", player->GetName(), what, data.size(), MetaDigest(data), all);
    }

    static bool HandleSendCommand(ChatHandler* handler, Tail text)
    {
        std::vector<std::string_view> words = Acore::Tokenize(text, ' ', false);
        // 30-M4b: a last word "hex" prints every byte (ReplyMetaSent)
        bool const hex = words.size() > 1 && words.back() == "hex";
        if (hex)
            words.pop_back();
        if (words.empty() || (words[0] != "state" && words[0] != "grid"))
            return Fail(handler, "mwmeta send: state [hex], or grid <part 0-6> [page|all] [spec] [hex]");
        Player* player = handler->getSelectedPlayerOrSelf();
        if (!player || !player->GetSession())
            return Fail(handler, "mwmeta send: select a player");

        if (words[0] == "state")
        {
            if (words.size() != 1)
                return Fail(handler, "mwmeta send state: nothing may follow");
            WorldPacket data(SMSG_MW_META_STATE, 128);
            player->BuildMetaStatePacket(data);
            player->SendDirectMessage(&data);
            ReplyMetaSent(handler, player, "SMSG_MW_META_STATE (0x56A)", data, hex);
            return true;
        }

        Optional<uint32> part = words.size() > 1 ? Acore::StringTo<uint32>(words[1]) : Optional<uint32>();
        if (!part || *part >= MW_META_GRID_PART_COUNT)
            return Fail(handler, "mwmeta send grid: a part 0-6 (0 nodes, 1 edges, 2 strings, 3 a view of the live layout, 4 astral pins, 5 stat texts, 6 node texts)");
        if (*part == MW_META_GRID_PART_VIEW)
        {
            if (words.size() > 3)
                return Fail(handler, "mwmeta send grid 3 [spec]");
            MWMetaState const* state = player->GetMetaState();
            if (!state || !state->loaded)
                return Fail(handler, Acore::StringFormat("mwmeta send grid 3 {}: no Meta state loaded", player->GetName()));
            MWMetaCombo const live = player->GetMetaLiveCombo();
            auto itr = state->copies.find(live);
            if (itr == state->copies.end())
                return Fail(handler, Acore::StringFormat("mwmeta send grid 3 {}: the live copy has no rows", player->GetName()));
            Optional<uint32> spec = words.size() > 2 ? Acore::StringTo<uint32>(words[2]) : Optional<uint32>(itr->second.activeSpec);
            if (!spec || *spec < 1 || *spec > MW_META_SPEC_COUNT)
                return Fail(handler, "mwmeta send grid 3: spec 1 or 2");
            WorldPacket data(SMSG_MW_META_GRID, 64);
            if (!player->BuildMetaViewPacket(live, uint8(*spec), data))
                return Fail(handler, "mwmeta send grid 3: no such copy or spec");
            player->SendDirectMessage(&data);
            ReplyMetaSent(handler, player, Acore::StringFormat("SMSG_MW_META_GRID (0x56B) part 3, {} spec {}", player->GetMetaComboText(live), *spec).c_str(), data, hex);
            return true;
        }

        if (words.size() > 3)
            return Fail(handler, "mwmeta send grid <part> [page|all]");
        // Review N8: a grid with errors is never sent (the client's promise: no shape > 2, no page of a broken grid); .mwmeta check shows it
        if (!sMWMetaMgr->IsGridValid())
            return Fail(handler, "mwmeta send grid: the running grid is absent or has errors (.mwmeta check); its pages are not sent");
        std::vector<WorldPacket> const& pages = sMWMetaMgr->GetGridPages(uint8(*part));     // review S3: the pages built at startup
        bool const all = words.size() > 2 && words[2] == "all";
        Optional<uint32> page = (words.size() > 2 && !all) ? Acore::StringTo<uint32>(words[2]) : Optional<uint32>(0);
        if (!page || *page >= pages.size())
            return Fail(handler, Acore::StringFormat("mwmeta send grid {}: the part has {} pages (0-{}), or all", *part, pages.size(), pages.empty() ? 0 : pages.size() - 1));
        std::size_t const first = all ? 0 : *page;
        std::size_t const last = all ? pages.size() : *page + 1;
        for (std::size_t i = first; i < last; ++i)
        {
            WorldPacket const& data = pages[i];
            player->SendDirectMessage(&data);
            // Bytes 6-9 of a page: its index and the part's total (after version, gridVersion, part)
            ReplyMetaSent(handler, player, Acore::StringFormat("SMSG_MW_META_GRID (0x56B) part {} page {} of {} (index {}, total {})", *part, i, pages.size(),
                data.read<uint16>(6), data.read<uint16>(8)).c_str(), data, hex);
        }
        return true;
    }

    static bool HandlePacketCommand(ChatHandler* handler, std::string kind, Tail hex)
    {
        if (kind != "request" && kind != "apply")
            return Fail(handler, "mwmeta packet: request or apply, then the bytes in hex (spaces allowed)");
        std::vector<uint8> bytes;
        uint8 high = 0;
        bool half = false;
        for (char c : std::string_view(hex))
        {
            if (c == ' ')
                continue;
            uint8 nibble = 0;
            if (c >= '0' && c <= '9')
                nibble = uint8(c - '0');
            else if (c >= 'a' && c <= 'f')
                nibble = uint8(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                nibble = uint8(c - 'A' + 10);
            else
                return Fail(handler, Acore::StringFormat("mwmeta packet: '{}' is not a hex digit", c));
            if (half)
            {
                bytes.push_back(uint8(high << 4 | nibble));
                if (bytes.size() > 2048)
                    return Fail(handler, "mwmeta packet: at most 2048 bytes");
            }
            else
                high = nibble;
            half = !half;
        }
        if (half)
            return Fail(handler, "mwmeta packet: an odd number of hex digits");
        Player* player = handler->getSelectedPlayerOrSelf();
        if (!player || !player->GetSession())
            return Fail(handler, "mwmeta packet: select a player");
        WorldSession* session = player->GetSession();
        MWMetaState const* state = player->GetMetaState();
        uint32 const sendsBefore = state ? state->stateSends : 0;

        bool const apply = kind == "apply";
        WorldPacket packet(apply ? CMSG_MW_META_APPLY : CMSG_MW_META_REQUEST, bytes.size());
        if (!bytes.empty())
            packet.append(bytes.data(), bytes.size());
        LOG_INFO("server.mwmeta", ".mwmeta packet: {} bytes as {} to the session of {} ({}) by {}", bytes.size(), apply ? "0x56D" : "0x56C", player->GetName(),
            player->GetGUID().GetCounter(), GmName(handler));
        if (apply)
            session->HandleMWMetaApplyOpcode(packet);
        else
            session->HandleMWMetaRequestOpcode(packet);

        state = player->GetMetaState();
        handler->SendSysMessage(Acore::StringFormat("mwmeta packet {}: {} bytes through the {} handler; lastResult {} ({}); states sent {} -> {}{}", player->GetName(),
            bytes.size(), apply ? "0x56D" : "0x56C", state ? uint32(state->lastResult) : 0u, state ? GetMWMetaResultText(state->lastResult) : "no Meta state",
            sendsBefore, state ? state->stateSends : 0u, (state && state->stateSendPending) ? "; one owed at the next update" : ""));
        return true;
    }

    // 30-M4b (plan metagrid 7): a node's chat link as the server accepts it (Hyperlinks.cpp, LinkTags::mwmeta): the running grid's version, the node's
    // name as the text; the color is free (this one is the Meta window's suggestion, not checked)
    static bool HandleLinkCommand(ChatHandler* handler, uint16 nodeId)
    {
        MWMetaGrid const& grid = sMWMetaMgr->GetGrid();
        if (!grid.present)
            return Fail(handler, "mwmeta link: no grid is loaded");
        MWMetaNode const* node = grid.GetNode(nodeId);
        if (!node)
            return Fail(handler, Acore::StringFormat("mwmeta link: no node {} in the running grid v{}", nodeId, grid.version));
        std::string const link = Acore::StringFormat("|cff66bbff|Hmwmeta:{}:{}|h[{}]|h|r", node->id, grid.version, node->name);
        std::string raw;
        for (char c : link)
        {
            raw += c;
            if (c == '|')
                raw += '|';
        }
        handler->SendSysMessage(Acore::StringFormat("mwmeta link {} (grid v{}{}): {}", node->id, grid.version,
            node->name.find('|') != std::string::npos ? "; its name holds '|': the link can never validate" : "", link));
        handler->SendSysMessage("mwmeta link raw: " + raw);
        return true;
    }

    // ================================================================== T1192: .mwmeta resetall

    // Every held node row of every character in the database now: one sync read on the world thread (an administrator's command, review N1).  Writes
    // still queued are not in it.  COUNT(CASE ...) rather than SUM(spec = 1): a BIGINT, never NULL (SUM is a DECIMAL, and NULL over no rows)
    struct MetaNodeRowCounts
    {
        uint64 characters = 0;
        uint64 pairs = 0;
        uint64 nodes = 0;
        uint64 spec1 = 0;
        uint64 spec2 = 0;
    };

    static MetaNodeRowCounts CountMetaNodeRows()
    {
        MetaNodeRowCounts counts;
        if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(DISTINCT guid), COUNT(DISTINCT guid, a_world, a_key, b_world, b_key), COUNT(*), "
            "COUNT(CASE WHEN spec = 1 THEN 1 END), COUNT(CASE WHEN spec = 2 THEN 1 END) FROM mw_character_meta_node"))
        {
            Field* fields = result->Fetch();
            counts.characters = fields[0].Get<uint64>();
            counts.pairs = fields[1].Get<uint64>();
            counts.nodes = fields[2].Get<uint64>();
            counts.spec1 = fields[3].Get<uint64>();
            counts.spec2 = fields[4].Get<uint64>();
        }
        return counts;
    }

    // The online players' held nodes as memory holds them (the world thread, maps idle): the players holding any, their nodes, the layouts not empty
    static void CountOnlineMetaNodes(uint32& players, uint32& nodes, uint32& layouts)
    {
        players = 0;
        nodes = 0;
        layouts = 0;
        for (auto const& [guid, online] : ObjectAccessor::GetPlayers())
        {
            MWMetaState const* state = online ? online->GetMetaState() : nullptr;
            if (!state || !state->loaded)
                continue;
            uint32 held = 0;
            for (auto const& [combo, copy] : state->copies)
                for (uint8 spec = 0; spec < MW_META_SPEC_COUNT; ++spec)
                    if (!copy.held[spec].empty())
                    {
                        held += uint32(copy.held[spec].size());
                        ++layouts;
                    }
            if (held)
            {
                ++players;
                nodes += held;
            }
        }
    }

    // T1192 (the owner's ruling 2026-12-13: a rebalance refunds by this command, never by itself; plan lane\t1192\PLAN-T1192.md with Lane Core's
    // review): every character's Meta layouts reset, every copy and both specs, the points refunded; the starts stay (never stored).  No word: the
    // dry run, counts only.  confirm: the online characters in memory (Player::ResetAllMetaLayoutsByGM: no gate, no rate stamp, marks only), then
    // ONE async transaction on the single ordered characters queue (CharacterDatabase.WorkerThreads 1): state_seq raised and the login notice bit
    // set on the rows of every character that has node rows, then every node row deleted.  Every save queued before it runs first and loses; every
    // save after it comes from memory already emptied (wipeAllNodes, no layout dirty).  Never a sync execute: it would pass a logout save still
    // queued.  Refused, nothing changed, in a rollover window or in cluster mode (another process holds players and saves on this database) and
    // while a login is under way (its query holder may have read the old rows before the delete, and its player is not online yet).  Allowed while
    // Meta Progression is off (review ruling 6): the database is right from the transaction alone; the players are told at a login with it on
    static bool HandleResetAllCommand(ChatHandler* handler, Optional<std::string> word)
    {
        bool const confirm = word && *word == "confirm";
        if (word && !confirm)
            return Fail(handler, "mwmeta resetall: no word for the dry run (the counts only), or confirm to reset every character's Meta Progression; nothing changed");
        if (sMWStandby->Sunset() || sMWStandby->Outgoing() || sMWStandby->BesideOutgoing() || sMWStandby->Deferring() || sToCloud9Sidecar->ClusterModeEnabled())
            return Fail(handler, "mwmeta resetall: refused during a rollover window or in cluster mode (another process holds players); nothing changed");
        uint32 loginsUnderWay = 0;
        for (auto const& [accountId, session] : sWorldSessionMgr->GetAllSessions())
            if (session && session->PlayerLoading() && !session->GetPlayer())
                ++loginsUnderWay;
        if (loginsUnderWay)
            return Fail(handler, Acore::StringFormat("mwmeta resetall: {} character login{} under way; run it again in a moment; nothing changed", loginsUnderWay,
                loginsUnderWay == 1 ? "" : "s"));

        MetaNodeRowCounts const rows = CountMetaNodeRows();
        bool const enabled = sMWMetaMgr->IsEnabled();
        if (!confirm)
        {
            uint32 players = 0;
            uint32 nodes = 0;
            uint32 layouts = 0;
            CountOnlineMetaNodes(players, nodes, layouts);
            handler->SendSysMessage(Acore::StringFormat("mwmeta resetall (dry run): the database now holds {} held nodes (spec 1: {}, spec 2: {}) of {} characters in {} "
                "class pairs; {} players online hold {} nodes in {} layouts. {}. Nothing changed; .mwmeta resetall confirm resets them all.", rows.nodes, rows.spec1,
                rows.spec2, rows.characters, rows.pairs, players, nodes, layouts, enabled ? "Meta Progression is on" :
                "Meta Progression is off: players are told when it is on again"));
            return true;
        }

        // The online pass first (memory only; each player's own next update writes, after the transaction below), then the transaction
        std::string const who = GmName(handler);
        uint32 players = 0;
        uint32 nodes = 0;
        uint32 layouts = 0;
        for (auto const& [guid, online] : ObjectAccessor::GetPlayers())
        {
            uint32 freed = 0;
            uint32 emptied = 0;
            if (online && online->ResetAllMetaLayoutsByGM(who, freed, emptied))
            {
                ++players;
                nodes += freed;
                layouts += emptied;
            }
        }
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        trans->Append("UPDATE mw_character_meta m JOIN (SELECT DISTINCT guid FROM mw_character_meta_node) n ON n.guid = m.guid "
            "SET m.state_seq = m.state_seq + 1, m.flags = m.flags | {}", MW_META_ROW_FLAG_RESET_NOTICE);
        trans->Append("DELETE FROM mw_character_meta_node");
        CharacterDatabase.CommitTransaction(trans);

        LOG_INFO("server.mwmeta", ".mwmeta resetall by {}: {} online players reset in memory ({} nodes, {} layouts); the database held {} node rows (spec 1: {}, "
            "spec 2: {}) of {} characters in {} class pairs, every node row queued for delete in one transaction with state_seq raised and the login notice set; "
            "Meta Progression {}", who, players, nodes, layouts, rows.nodes, rows.spec1, rows.spec2, rows.characters, rows.pairs, enabled ? "on" : "off");
        handler->SendSysMessage(Acore::StringFormat("mwmeta resetall by {}: {} online players reset in memory ({} nodes, {} layouts; {}); the database held {} node "
            "rows of {} characters ({} class pairs): every node row is queued for delete in one transaction, after every save queued before it, with state_seq "
            "raised and a login notice set for those characters. Starts, earned, test and astral points, sources and active specs untouched.{}", who, players,
            nodes, layouts, enabled ? "told now" : "told at a login with Meta Progression on", rows.nodes, rows.characters, rows.pairs,
            enabled ? "" : " Meta Progression is off: players are told when it is on again."));
        return true;
    }

    // MW-DEV 36-X4 (round 36), the rig's view of the keystone hooks (no player-facing change):
    //   .mwmeta mech                          the MWMetaMechanics registry: filled or not, its params and spell count
    //   .mwmeta mech set <stat> <name> <v>    | spell <spellId> <stat> | clear   rig-only writes; send them through the console or SOAP (the world thread,
    //                                           maps idle: the registry's rule), never from a player's chat while maps run
    //   .mwmeta mech runefree <name> on|off   the core test hook: that player's rune costs are skipped (OnSpellIgnoreRuneCost); off: stock
    //   .mwmeta mech pet                      Player::IsModulePet for your selected creature (false with no module answering)
    static bool HandleMechCommand(ChatHandler* handler, Optional<std::string> what, Optional<std::string> a, Optional<std::string> b, Optional<std::string> c)
    {
        std::string const w = what ? *what : "list";
        if (w == "list")
        {
            handler->SendSysMessage(Acore::StringFormat("Meta mechanics registry: {}, {} params, {} mechanic spells", MWMetaMechanics::IsFilled() ? "filled" : "empty",
                MWMetaMechanics::GetParamCount(), MWMetaMechanics::GetSpellCount()));
            MWMetaMechanics::ForEachParam([handler](uint8 stat, std::string const& name, int32 value)
            {
                handler->SendSysMessage(Acore::StringFormat("  stat {} {} = {}", uint32(stat), name, value));
            });
            return true;
        }
        if (w == "clear")
        {
            MWMetaMechanics::Clear();
            handler->SendSysMessage("Meta mechanics registry cleared");
            return true;
        }
        if (w == "set" && a && b && c)
        {
            Optional<uint8> stat = Acore::StringTo<uint8>(*a);
            Optional<int32> value = Acore::StringTo<int32>(*c);
            if (!stat || !value)
                return Fail(handler, "Usage: .mwmeta mech set <stat> <name> <value>");
            MWMetaMechanics::SetParam(*stat, *b, *value);
            handler->SendSysMessage(Acore::StringFormat("Meta mechanics: stat {} {} = {} (read back {})", uint32(*stat), *b, *value,
                MWMetaMechanics::GetMechanicParam(*stat, *b, -1)));
            return true;
        }
        if (w == "spell" && a && b)
        {
            Optional<uint32> spellId = Acore::StringTo<uint32>(*a);
            Optional<uint8> stat = Acore::StringTo<uint8>(*b);
            if (!spellId || !stat)
                return Fail(handler, "Usage: .mwmeta mech spell <spellId> <stat>");
            MWMetaMechanics::AddMechanicSpell(*spellId, *stat);
            handler->SendSysMessage(Acore::StringFormat("Meta mechanics: spell {} is a mechanic spell: {}, stat {}", *spellId,
                MWMetaMechanics::IsMechanicSpell(*spellId) ? "yes" : "no", uint32(MWMetaMechanics::GetMechanicSpellStat(*spellId))));
            return true;
        }
        if (w == "runefree" && a && b)
        {
            Player* target = ObjectAccessor::FindPlayerByName(*a, false);
            if (!target)
                return Fail(handler, "No online player " + *a);
            bool const on = *b == "on";
            s_mechTestRuneFreeGuid.store(on ? target->GetGUID().GetRawValue() : 0);
            handler->SendSysMessage(Acore::StringFormat("Meta mechanics test: {}'s rune costs {}", target->GetName(), on ? "skipped (OnSpellIgnoreRuneCost)" : "stock"));
            LOG_INFO("server.mwmeta", "mwmeta mech: the core test rune-cost hook is {} for {} ({})", on ? "on" : "off", target->GetName(), target->GetGUID().ToString());
            return true;
        }
        if (w == "pet")
        {
            Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
            Creature* creature = handler->getSelectedCreature();
            if (!player || !creature)
                return Fail(handler, "Select a creature in game");
            handler->SendSysMessage(Acore::StringFormat("Player::IsModulePet({} {}): {}", creature->GetEntry(), creature->GetName(), player->IsModulePet(creature) ? "true" : "false"));
            return true;
        }
        return Fail(handler, "Usage: .mwmeta mech [list | set <stat> <name> <value> | spell <spellId> <stat> | clear | runefree <name> on|off | pet]");
    }

public:
    // 36-X4: the player whose rune costs the core test hook skips (0: none); written by the command, read in casts on map threads
    static std::atomic<uint64> s_mechTestRuneFreeGuid;

private:
    static bool HandleTuneCommand(ChatHandler* handler, Optional<std::string> key, Optional<std::string> value)
    {
        if (!key || !value)
        {
            handler->SendSysMessage("Running Meta Progression values (paste a line into worldserver.conf, then .reload config, to keep a change):");
            for (std::string const& line : sMWMetaMgr->DescribeSettings())
                if (!key || line.find(*key) != std::string::npos)
                    handler->SendSysMessage("  " + line);
            handler->SendSysMessage("Change one now: .mwmeta tune <key> <value>, e.g. .mwmeta tune MaxPoints 40 or .mwmeta tune TopLevel.5 60");
            return true;
        }
        std::string reply;
        if (!sMWMetaMgr->TuneSetting(*key, *value, reply))
            return Fail(handler, "Not changed: " + reply);
        // 30-M2a-2 (review N14): metaFree in every online player's Progression summary follows a running value (Enable, TestGrants, the points);
        // only a flag each (the world thread, maps idle).  Their earned follows at their next level change or a .mwmeta recompute
        for (auto const& [guid, online] : ObjectAccessor::GetPlayers())
            if (online)
            {
                online->MarkProgressionSummaryDirty();
                MarkOverspentCheck(online);
            }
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
        // 30-M2b-core (review S4): a reloaded MW.Meta.TestGrants 0 may leave a live layout over its points; checked at each player's next update
        if (reload)
            for (auto const& [guid, online] : ObjectAccessor::GetPlayers())
                if (online)
                {
                    mwmeta_commandscript::MarkOverspentCheck(online);
                    // 30-M4 (review N10): 0x57C's metaFree and metaFlags follow MW.Meta.Enable and TestGrants, as after a tune
                    online->MarkProgressionSummaryDirty();
                }
    }
};

std::atomic<uint64> mwmeta_commandscript::s_mechTestRuneFreeGuid{ 0 };

// MW-DEV 36-X4: the core's test reader of OnSpellIgnoreRuneCost (.mwmeta mech runefree): only for the one player the command named; nobody by default
class mwmeta_mech_test_allspellscript : public AllSpellScript
{
public:
    mwmeta_mech_test_allspellscript() : AllSpellScript("mwmeta_mech_test_allspellscript", { ALLSPELLHOOK_ON_SPELL_IGNORE_RUNE_COST }) { }

    void OnSpellIgnoreRuneCost(Spell* spell, bool& ignore) override
    {
        uint64 const guid = mwmeta_commandscript::s_mechTestRuneFreeGuid.load();
        if (guid && spell->GetCaster() && spell->GetCaster()->GetGUID().GetRawValue() == guid)
        {
            ignore = true;
            LOG_INFO("server.mwmeta", "mwmeta mech: test rune-cost skip for spell {} ({})", spell->GetSpellInfo()->Id, spell->GetCaster()->GetName());
        }
    }
};

void AddSC_mwmeta_commandscript()
{
    new mwmeta_commandscript();
    new mwmeta_worldscript();
    new mwmeta_mech_test_allspellscript();
}
