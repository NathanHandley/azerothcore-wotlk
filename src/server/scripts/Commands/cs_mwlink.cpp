/*
 * MergedWorlds 29-E1 (research 29 section 3.11): the .mwlink GM table, and the core scripts that drive the Ability Link (MWAbilityLink.h).
 *
 *   .mwlink info                     your links per button, the link cooldown, the last press, the apparition, your seated classes (or the
 *                                    selected player's)
 *   .mwlink set <button> <partner> [mode] [flags]
 *                                    links the spell on stock action button <button> (0-119; the Lua slot minus 1) with <partner> (0 unlinks),
 *                                    by 0x562's rules; 0x563 follows.  29-L C3: mode is the target mode (0 the pair's default, 1 Self, 2 Same
 *                                    Target, 3 Player Highest Max HP, 4 Player Lowest Current HP, 5 Focus, 6 Enemy Lowest Current HP, 7 Enemy
 *                                    Highest Max HP, 8 Follow the Trigger; one the pair offers), flags bit 0 Prevent Cast, bit 1 Skip on CC
 *   .mwlink clear [button]           unlinks one button, or every button
 *   .mwlink kinds <spell> [partner]  target kind, cast time, range, power, owner and why it is (not) linkable, with the client's reason key;
 *                                    29-L C1: the utility rule's half, a TRANS_DOOR's gameobject type, and with a partner the pair at a set for you
 *                                    (CheckPair, atPress false) (console too, the pair in game only); 29-L C2: the pair's timing at a press
 *                                    now (blend, align or instant pair; joint time, the partner's start, the surcharge); 29-L C3: the pair's target
 *                                    modes (the offering rule) and its default
 *   .mwlink kinds <spell> <partner> dry
 *                                    29-L C6: one line: the partner's own CheckCast now on your selection (you when none, or when it is a Self,
 *                                    Around or Cone spell; a Place spell at its position), as the press's step 8 asks it and with no side effect;
 *                                    the pair rule is not asked, so any spell can be tried (in game only)
 *   .mwlink utility <world>          29-L C1 (PLAN-29L 2.10): the census of the world's class spells: the utility rule's decisive, plain and
 *                                    borderline spells, TRANS_DOOR, scripted teleports, the proposed MWLinkExclusion.dbc rows, no target mode
 *                                    (console too)
 *   .mwlink cooldown reset           ends your link cooldown (0x564 kind 3)
 *   .mwlink arm <button> [focus]     the next cast of that button's spell within 30 s is a linked press, as if the client had sent 0x561 (the
 *                                    stock rig client sends none); 29-L C3: "focus" sends your selection now as 0x561's focus (Q-R2)
 *   .mwlink macro <trigger> <partner>
 *                                    29-L T4: the next cast of <trigger> within 30 s is a linked press with <partner>, as if a /castlink macro had
 *                                    sent 0x561 with source 0xFE: no button, the pair's default target mode, flags 0
 *   .mwlink tune [key [value]]       lists the running MW.AbilityLink.* values as conf lines, or sets one live and prints the conf line to keep
 *                                    it (lost at a restart or a .reload config) (console too)
 *   .mwlink preview [ms] [spell]     the apparition beside you for ms (default 3000) with your settings, without a cast; 29-L T3: placed as
 *                                    <spell>'s partner would stand (a melee one: beside the selected unit)
 *   .mwlink flares                   29-L T3: the five entry and five exit flares, their kits, and the world keys that override them (console too)
 *
 * The scripts: OnAfterConfigLoad reads the settings (startup and .reload config); the spell hooks run the press (calc cast time, prepare, cancel,
 * cast); the player hooks remove the apparition at logout, death, a class switch and a map change, and send 0x564 kind 1 at login.
 * The help text is a `command` row (data/sql/updates/pending_db_world, re-runnable).
 */

#include "Chat.h"
#include "CommandScript.h"
#include "MWAbilityLink.h"
#include "MWClasses.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include <algorithm>
#include "WorldSession.h"

using namespace Acore::ChatCommands;

class mwlink_commandscript : public CommandScript
{
public:
    mwlink_commandscript() : CommandScript("mwlink_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable mwLinkCooldownTable =
        {
            { "reset",      HandleCooldownResetCommand, SEC_GAMEMASTER, Console::No  },
        };
        static ChatCommandTable mwLinkCommandTable =
        {
            { "info",       HandleInfoCommand,          SEC_GAMEMASTER, Console::No  },
            { "set",        HandleSetCommand,           SEC_GAMEMASTER, Console::No  },
            { "clear",      HandleClearCommand,         SEC_GAMEMASTER, Console::No  },
            { "kinds",      HandleKindsCommand,         SEC_GAMEMASTER, Console::Yes },
            { "cooldown",   mwLinkCooldownTable },
            { "arm",        HandleArmCommand,           SEC_GAMEMASTER, Console::No  },
            { "macro",      HandleMacroCommand,         SEC_GAMEMASTER, Console::No  },   // 29-L T4
            { "tune",       HandleTuneCommand,          SEC_GAMEMASTER, Console::Yes },
            { "preview",    HandlePreviewCommand,       SEC_GAMEMASTER, Console::No  },
            { "flares",     HandleFlaresCommand,        SEC_GAMEMASTER, Console::Yes },   // 29-L T3
            { "utility",    HandleUtilityCommand,       SEC_GAMEMASTER, Console::Yes },   // 29-L C1
        };
        static ChatCommandTable commandTable =
        {
            { "mwlink",     mwLinkCommandTable },
        };
        return commandTable;
    }

    static Player* SessionPlayer(ChatHandler* handler)
    {
        WorldSession* session = handler->GetSession();
        return session ? session->GetPlayer() : nullptr;
    }

    static bool Fail(ChatHandler* handler, std::string const& text)
    {
        handler->SendSysMessage(text);
        handler->SetSentErrorMessage(true);
        return false;
    }

    static bool HandleInfoCommand(ChatHandler* handler)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "No player.");
        for (std::string const& line : MWAbilityLink::DescribePlayer(target))
            handler->SendSysMessage(line);
        return true;
    }

    // 29-L C3 (PLAN-29L 2.2, 2.4): mode and flags as 0x562's tail (the rig's lever until the client sends them, T6b)
    static bool HandleSetCommand(ChatHandler* handler, uint8 button, uint32 partner, Optional<uint8> mode, Optional<uint8> flags)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        ActionButton const* actionButton = player->GetActionButton(button);
        uint32 const trigger = actionButton && actionButton->GetType() == ACTION_BUTTON_SPELL ? actionButton->GetAction() : 0;
        std::string why;
        bool const done = MWAbilityLink::SetLink(player, button, trigger, partner, false, why, mode.value_or(MWAbilityLink::MODE_DEFAULT),
            flags.value_or(0));
        if (player->GetGameFormWorld() == MW_CLASS_WORLD_NONE)     // a form bar shows no links (review S1)
            MWAbilityLink::SendActionLinks(player);
        if (!done)
            return Fail(handler, "Ability Link refused: " + why);
        if (partner)
            handler->SendSysMessage(Acore::StringFormat("Button {} (action slot {}): {} is linked with {}, target mode {} ({}), flags {}. Press it to cast both (the stock client: .mwlink arm {} first).",
                uint32(button), uint32(button) + 1, trigger, partner, uint32(mode.value_or(0)), MWAbilityLink::TargetModeName(mode.value_or(0)),
                uint32(flags.value_or(0)), uint32(button)));
        else
            handler->SendSysMessage(Acore::StringFormat("Button {} unlinked.", uint32(button)));
        return true;
    }

    static bool HandleClearCommand(ChatHandler* handler, Optional<uint8> button)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        std::vector<uint8> linked;
        for (auto const& [slot, actionButton] : player->GetActionButtons())
            if (actionButton.uState != ACTIONBUTTON_DELETED && actionButton.linkSpell && (!button || *button == slot))
                linked.push_back(slot);
        for (uint8 slot : linked)
            player->SetActionButtonLink(slot, 0);
        if (player->GetGameFormWorld() == MW_CLASS_WORLD_NONE)     // a form bar shows no links (review S1)
            MWAbilityLink::SendActionLinks(player);
        handler->SendSysMessage(Acore::StringFormat("{} link(s) cleared.", linked.size()));
        return true;
    }

    // 29-L C6: .mwlink kinds <spell> <partner> dry, one line
    static bool DryCheck(ChatHandler* handler, Player* player, uint32 partner)
    {
        if (!player)
            return Fail(handler, "In game only: the check is your character's cast on your selection.");
        SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(partner);
        if (!partnerInfo)
            return Fail(handler, Acore::StringFormat("No spell {}.", partner));

        MWAbilityLink::LinkSide const side = MWAbilityLink::GetPartnerSide(partnerInfo);
        bool const place = MWAbilityLink::KindFromExplicitMask(partnerInfo) == MWAbilityLink::KIND_PLACE;
        Unit* target = player->GetSelectedUnit();
        if (!target || side == MWAbilityLink::SIDE_SELF || (side == MWAbilityLink::SIDE_FOLLOW && !place))
            target = player;
        Position const dest = target->GetPosition();
        uint32 custom = 0;
        SpellCastResult const result = MWAbilityLink::DryCheckPartner(player, partnerInfo, target, place ? &dest : nullptr, custom);
        handler->SendSysMessage(Acore::StringFormat("Dry check of {} on {}{}: SpellCastResult {} ({}), custom {}", partner, place ? "the place of " : "",
            target == player ? std::string("you") : target->GetName(), uint32(result), result == SPELL_CAST_OK ? "passes" : "turned down", custom));
        return true;
    }

    static bool HandleKindsCommand(ChatHandler* handler, uint32 spellId, Optional<uint32> partner, Optional<std::string> word)
    {
        if (word && (!partner || *word != "dry"))
            return Fail(handler, "Syntax: .mwlink kinds <spell> [partner] [dry]");
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            return Fail(handler, Acore::StringFormat("No spell {}.", spellId));

        Player* player = SessionPlayer(handler);
        if (word)
            return DryCheck(handler, player, *partner);
        char const* name = spellInfo->SpellName[0] ? spellInfo->SpellName[0] : "?";
        int32 const baseCast = spellInfo->CastTimeEntry ? spellInfo->CastTimeEntry->CastTime : 0;
        handler->SendSysMessage(Acore::StringFormat("Spell {} '{}': kind {}; cast {} ms (base){}", spellId, name,
            MWAbilityLink::TargetKindName(MWAbilityLink::KindFromExplicitMask(spellInfo)), baseCast,
            player ? Acore::StringFormat(", {} ms for you now", spellInfo->CalcCastTime(player)) : std::string()));
        handler->SendSysMessage(Acore::StringFormat("  range {:.1f} - {:.1f} yd (hostile, base){}; power type {} cost {} (+{}% of base); GCD {} ms; cooldown {} ms, category {} ({} ms)",
            spellInfo->GetMinRange(false), spellInfo->GetMaxRange(false), player ? Acore::StringFormat(", {:.1f} yd for you", spellInfo->GetMaxRange(false, player)) : std::string(),
            spellInfo->PowerType, player ? spellInfo->CalcPowerCost(player, spellInfo->GetSchoolMask()) : int32(spellInfo->ManaCost), spellInfo->ManaCostPercentage,
            spellInfo->StartRecoveryTime, spellInfo->RecoveryTime, spellInfo->GetCategory(), spellInfo->CategoryRecoveryTime));
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& effect = spellInfo->Effects[i];
            if (!effect.IsEffect())
                continue;
            // 29-L C1: the aura and misc value (the utility rule reads them), and a TRANS_DOOR's gameobject type (PLAN-29L 2.10 b)
            std::string door;
            if (effect.Effect == SPELL_EFFECT_TRANS_DOOR)
            {
                GameObjectTemplate const* go = sObjectMgr->GetGameObjectTemplate(uint32(effect.MiscValue));
                door = go ? Acore::StringFormat("; gameobject '{}' type {}", go->name, go->type) : std::string("; no gameobject template");
            }
            handler->SendSysMessage(Acore::StringFormat("  effect {}: {} targets {} / {} aura {} misc {}{}", uint32(i), uint32(effect.Effect),
                uint32(effect.TargetA.GetTarget()), uint32(effect.TargetB.GetTarget()), uint32(effect.ApplyAuraName), effect.MiscValue, door));
        }

        // 29-L C1 (PLAN-29L 2.1, 2.9): no 29-E1 gate; excluded (the utility rule among them), no target mode, or linkable as either side
        std::string why;
        MWAbilityLink::Reason reason = MWAbilityLink::REASON_NONE;
        MWAbilityLink::TargetKind const kind = MWAbilityLink::KindFromExplicitMask(spellInfo);
        if (MWAbilityLink::IsExcludedSpell(spellInfo, why, &reason))
            handler->SendSysMessage(Acore::StringFormat("  never linkable: {} [{}]", why, MWAbilityLink::ReasonKey(reason)));
        else if (kind == MWAbilityLink::KIND_NONE)
            handler->SendSysMessage(Acore::StringFormat("  never linkable: {} '{}' has no target mode: it needs {} [{}]", spellId, name,
                MWAbilityLink::TargetNeedName(spellInfo), MWAbilityLink::ReasonKey(MWAbilityLink::REASON_NO_KIND)));
        else
            handler->SendSysMessage(Acore::StringFormat("  linkable as either side: target kind {} (29-L C1: instants and every kind with a target mode link)",
                MWAbilityLink::TargetKindName(kind)));
        uint32 idReason = 0;
        bool const byId = MWAbilityLink::IsUtilitySpellId(spellId, &idReason);
        MWAbilityLink::UtilityRule const rule = MWAbilityLink::GetUtilityRule(spellInfo);
        handler->SendSysMessage(Acore::StringFormat("  utility rule: effects {}; MWLinkExclusion.dbc {}",
            rule == MWAbilityLink::UTILITY_DECISIVE ? "decisive" : rule == MWAbilityLink::UTILITY_PLAIN ? "plain" : "no",
            byId ? Acore::StringFormat("reason {}", idReason) : std::string("no")));

        if (MWAbilityLink::IsLinkFree(spellInfo))       // 29-L C7
            handler->SendSysMessage("  a song: links only as the partner, on yourself, its cast time left out");

        if (player)
        {
            uint8 const world = MWAbilityLink::GetOwnerWorld(player, spellId);
            handler->SendSysMessage(Acore::StringFormat("  for you: owner world {}; known {}, castable now {}, learned class spell {}",
                world == MW_CLASS_WORLD_NONE ? std::string("none (not a spell of your seated classes)") : std::to_string(world),
                player->HasSpell(spellId) ? "yes" : "no", player->HasActiveSpell(spellId) ? "yes" : "no",
                player->HasLearnedClassSpell(spellId) ? "yes" : "no"));
        }

        // 29-L C1: the pair at a set (0x562's rule, CheckPair atPress false), with the client's reason key
        if (partner)
        {
            if (!player)
                handler->SendSysMessage("  pair: in game only (the rule reads your seated classes)");
            else if (MWAbilityLink::CheckPair(player, spellId, *partner, false, why, &reason))
                handler->SendSysMessage(Acore::StringFormat("  pair {} + {} at a set: linkable", spellId, *partner));
            else
                handler->SendSysMessage(Acore::StringFormat("  pair {} + {} at a set: not linkable: {} [{}]", spellId, *partner, why,
                    MWAbilityLink::ReasonKey(reason)));
            // MergedWorlds 29-L C2 (PLAN-29L 2.3): the timing a press now would plan (both costs from CalcPowerCost: a press reads the trigger's own
            // Spell, which a module cost hook or a worn focus may lower)
            SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(*partner);
            if (player && partnerInfo)
                handler->SendSysMessage(Acore::StringFormat("  pair {} + {} timing at a press now: {}", spellId, *partner,
                    MWAbilityLink::DescribeTiming(MWAbilityLink::PlanTimingNow(player, spellInfo, partnerInfo))));
            // MergedWorlds 29-L C3 (PLAN-29L 2.2): the offering rule (spells only: console too)
            if (partnerInfo)
                handler->SendSysMessage(Acore::StringFormat("  pair {} + {} target modes: {}", spellId, *partner,
                    MWAbilityLink::DescribeOffer(spellInfo, partnerInfo)));
        }
        return true;
    }

    // 29-L C1 (PLAN-29L 2.10): the utility census of one world's class spells (worlds 0 and 5 link; any world may be read); "kinds" (29-L 2.2b):
    // each class spell's reason, side and kind as numbers, for the parity sweep against the client
    static bool HandleUtilityCommand(ChatHandler* handler, uint8 world, Optional<std::string> list)
    {
        if (list && *list != "kinds" && *list != "songs")
            return Fail(handler, "Syntax: .mwlink utility <world> [kinds|songs]");
        for (std::string const& line : !list ? MWAbilityLink::UtilityCensus(world) : *list == "kinds" ? MWAbilityLink::KindList(world) :
            MWAbilityLink::SongList(world))
            handler->SendSysMessage(line);
        return true;
    }

    static bool HandleCooldownResetCommand(ChatHandler* handler)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        MWAbilityLink::ResetCooldown(player);
        handler->SendSysMessage("Link cooldown reset.");
        return true;
    }

    // 29-L C3 (Q-R2): "focus" puts your selection now in the intent as 0x561's focus guid (the rig's lever until the client sends it, T6b)
    static bool HandleArmCommand(ChatHandler* handler, uint8 button, Optional<std::string> focusWord)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        ActionButton const* actionButton = player->GetActionButton(button);
        if (!actionButton || actionButton->GetType() != ACTION_BUTTON_SPELL || !actionButton->linkSpell)
            return Fail(handler, Acore::StringFormat("Button {} holds no linked spell (.mwlink info).", uint32(button)));
        ObjectGuid focus;
        if (focusWord)
        {
            if (*focusWord != "focus")
                return Fail(handler, "Syntax: .mwlink arm <button> [focus]");
            focus = player->GetTarget();
            if (focus.IsEmpty())
                return Fail(handler, "Not armed: select the focus unit first.");
        }
        std::string why;
        if (!MWAbilityLink::StoreIntent(player, 0, actionButton->GetAction(), actionButton->linkSpell, button, true, why, focus))
            return Fail(handler, "Not armed: " + why);
        handler->SendSysMessage(Acore::StringFormat("Armed: your next cast of {} within 30 s is a linked press with {}, focus {} (any other cast drops it).",
            actionButton->GetAction(), actionButton->linkSpell, focus.IsEmpty() ? std::string("none") : Acore::StringFormat("{} ({})",
            focus.ToString(), focus.GetCounter())));
        return true;
    }

    // 29-L T4 (PLAN-29L 2.12): 0x561's macro source through StoreIntent, as the packet; the pair is judged at the press, not here
    static bool HandleMacroCommand(ChatHandler* handler, uint32 trigger, uint32 partner)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        std::string why;
        if (!MWAbilityLink::StoreIntent(player, 0, trigger, partner, MWAbilityLink::LINK_SOURCE_MACRO, true, why))
            return Fail(handler, "Not armed: " + why);
        handler->SendSysMessage(Acore::StringFormat("Armed: your next cast of {} within 30 s is a linked press with {}, focus none (any other cast drops it).",
            trigger, partner));
        return true;
    }

    static bool HandleTuneCommand(ChatHandler* handler, Optional<std::string> key, Optional<std::string> value)
    {
        if (!key || !value)
        {
            handler->SendSysMessage("Running Ability Link values (paste a line into worldserver.conf, then .reload config, to keep a change):");
            for (std::string const& line : MWAbilityLink::DescribeSettings())
                if (!key || line.find(*key) != std::string::npos)
                    handler->SendSysMessage("  " + line);
            handler->SendSysMessage("Change one now: .mwlink tune <key> <value>, e.g. .mwlink tune Apparition.Distance 3");
            return true;
        }
        std::string reply;
        if (!MWAbilityLink::TuneSetting(*key, *value, reply))
            return Fail(handler, "Not changed: " + reply);
        handler->SendSysMessage("Set " + reply + " for the next Link Trigger. It is lost at a restart or .reload config; to keep it, put this line in the env's worldserver.conf, then .reload config:");
        handler->SendSysMessage(reply);
        return true;
    }

    static bool HandlePreviewCommand(ChatHandler* handler, Optional<uint32> ms, Optional<uint32> spell)
    {
        Player* player = SessionPlayer(handler);
        if (!player)
            return false;
        if (spell && *spell && !sSpellMgr->GetSpellInfo(*spell))
            return Fail(handler, Acore::StringFormat("No spell {}.", *spell));
        std::string why;
        if (!MWAbilityLink::Preview(player, ms.value_or(3000), spell.value_or(0), why))
            return Fail(handler, "No preview: " + why);
        handler->SendSysMessage(Acore::StringFormat("Apparition preview for {} ms{}.", std::clamp<uint32>(ms.value_or(3000), 500, 60000),
            spell && *spell ? Acore::StringFormat(", placed as {}'s partner", *spell) : std::string()));
        return true;
    }

    // 29-L T3 (D1229): the flares and their kits
    static bool HandleFlaresCommand(ChatHandler* handler)
    {
        handler->SendSysMessage("Identity Apparition flares (0x565 entry/exit 1-5; the kit is played on the apparition, SMSG_PLAY_SPELL_VISUAL):");
        for (std::string const& line : MWAbilityLink::DescribeFlares())
            handler->SendSysMessage(line);
        if (Player* player = SessionPlayer(handler))
        {
            bool fromRow = false;
            MWAbilityLink::ApparitionValues const values = MWAbilityLink::GetApparitionValues(player, &fromRow);
            handler->SendSysMessage(Acore::StringFormat("  yours: entry E{} exit X{} ({})", uint32(values.entryFlare), uint32(values.exitFlare),
                fromRow ? "your saved settings" : "no saved settings: the defaults"));
        }
        return true;
    }
};

// The settings: at startup and at every .reload config (World::LoadConfigSettings -> OnAfterConfigLoad)
class mwlink_worldscript : public WorldScript
{
public:
    mwlink_worldscript() : WorldScript("mwlink_worldscript", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool reload) override
    {
        MWAbilityLink::LoadSettings(reload);
    }
};

// The press: OnSpellCalcCastTime decides and sets the joint time; OnSpellPrepare announces it (0x564) and summons the apparition; OnSpellCastCancel
// ends it (code 11); OnSpellCast casts the partner as the player (code 12 or 10).  Each ignores triggered casts and the player's other casts.
// MergedWorlds 29-L C3 (PLAN-29L 2.4): OnSpellCheckCast refuses a Prevent Cast press with no unit valid for its mode (code 15), before the
// cast-time hook; it returns at once for any cast without a matching intent
class mwlink_allspellscript : public AllSpellScript
{
public:
    mwlink_allspellscript() : AllSpellScript("mwlink_allspellscript",
        { ALLSPELLHOOK_ON_SPELL_CHECK_CAST, ALLSPELLHOOK_ON_CALC_CAST_TIME, ALLSPELLHOOK_ON_PREPARE, ALLSPELLHOOK_ON_CAST_CANCEL, ALLSPELLHOOK_ON_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool strict, SpellCastResult& res) override
    {
        MWAbilityLink::OnCheckCast(spell, strict, res);
    }

    void OnSpellCalcCastTime(Spell* spell, int32& castTime) override
    {
        MWAbilityLink::OnCalcCastTime(spell, castTime);
    }

    void OnSpellPrepare(Spell* spell, Unit* /*caster*/, SpellInfo const* /*spellInfo*/) override
    {
        MWAbilityLink::OnPrepare(spell);
    }

    void OnSpellCastCancel(Spell* spell, Unit* /*caster*/, SpellInfo const* /*spellInfo*/, bool /*bySelf*/) override
    {
        MWAbilityLink::OnCancel(spell);
    }

    void OnSpellCast(Spell* spell, Unit* /*caster*/, SpellInfo const* /*spellInfo*/, bool /*skipCheck*/) override
    {
        MWAbilityLink::OnCast(spell);
    }
};

// The apparition goes at once at logout (OnPlayerBeforeLogout: OnPlayerLogout is skipped on the MW-DEVOPS handoff path, design check S5), death,
// a class switch and a far teleport (only a change of map: Blink and Charge keep it, S4); 0x564 kind 1 at login.  29-L T3: and when a game form
// starts (no player hook for it: Player::BeginGameForm calls MWAbilityLink::RemoveNow itself)
class mwlink_playerscript : public PlayerScript
{
public:
    mwlink_playerscript() : PlayerScript("mwlink_playerscript",
        { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_BEFORE_LOGOUT, PLAYERHOOK_ON_PLAYER_JUST_DIED, PLAYERHOOK_ON_CLASS_SET_CHANGED, PLAYERHOOK_ON_BEFORE_TELEPORT,
          PLAYERHOOK_ON_MAP_CHANGED }) { }

    void OnPlayerLogin(Player* player) override
    {
        MWAbilityLink::OnLogin(player);
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        MWAbilityLink::RemoveNow(player, "logout");
    }

    void OnPlayerJustDied(Player* player) override
    {
        MWAbilityLink::RemoveNow(player, "death");
    }

    // Also fires from mod-everquest's login setter before the player is in the world (design check S11)
    void OnPlayerClassSetChanged(Player* player) override
    {
        if (player->IsInWorld())
            MWAbilityLink::RemoveNow(player, "class switch");
    }

    bool OnPlayerBeforeTeleport(Player* player, uint32 mapid, float /*x*/, float /*y*/, float /*z*/, float /*orientation*/, uint32 /*options*/,
        Unit* /*target*/) override
    {
        if (player->IsInWorld() && mapid != player->GetMapId())
            MWAbilityLink::RemoveNow(player, "map change");
        return true;
    }

    void OnPlayerMapChanged(Player* player) override
    {
        MWAbilityLink::OnMapChanged(player);
    }
};

void AddSC_mwlink_commandscript()
{
    new mwlink_commandscript();
    new mwlink_worldscript();
    new mwlink_allspellscript();
    new mwlink_playerscript();
}
