/*
 * MergedWorlds 29-E1 (research 29, the Ability Link; MWDevNotes\research\29-ability-link-spec.md, plan E:\MW\mw-dev\scratch\s29e1\PLAN.md):
 * the first Ability Link pair end to end, server half.
 *
 *   - 29-L1 slice: an action button's partner spell (ActionButton::linkSpell, character_action.link_spell), 0x562 CMSG_MW_ACTION_LINK_SET,
 *     0x563 SMSG_MW_ACTION_LINKS after every SMSG_ACTION_BUTTONS.
 *   - 29-L2 slice: 0x561 CMSG_MW_LINK_CAST_INTENT, the press decision (spec 3.4 steps 1-7), the joint cast time (the average), the partner cast
 *     as the player when the trigger goes off, the link cooldown, 0x564 SMSG_MW_ABILITY_LINK_STATE.
 *   - 29-L3 slice: the Identity Apparition (creature 160000): summon, placement, lifetime, entry and exit kits, 0x566 SMSG_MW_APPARITION, the
 *     world settings MW.AbilityLink.* (.reload config, .mwlink tune).
 *   - 29-E2c (s29e1b PLAN.md 2.1-2.3): the apparition wears the partner world's identity (no clone aura 45204: the display and
 *     UNIT_FLAG2_MIRROR_IMAGE are field writes, MWClassWorldHandler::ApparitionDisplay or the WoW native look), is dressed before it is added to
 *     the map, faces the target from its create and follows only after the partner's cast, answers CMSG_GET_MIRRORIMAGE_DATA itself
 *     (BuildApparitionMirrorData), and stays Apparition.ReleaseHoldMs after the partner's cast for its release animation.
 *   - 29-L T2 (E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 1a; mw-dev2 scratch\lane\29L\BRIEF-T1-T3.md section 6): the per-character apparition
 *     settings (mw_character_apparition, login query 69; no row: the world settings Apparition.Mode/ScalePct/OpacityPct and flares 1/1), 0x565
 *     CMSG_MW_APPARITION_SETTINGS (save: clamped, rate-limited, written at once, echoed in 0x564 kind 4; preview: the packet's values for 2 s, out
 *     of combat, out of a game form, no joint cast, once per 5 s).
 *   - 29-L T3: the five named entry and exit flares (D1229, their kits in PlayerAbilityLink.cpp; .mwlink flares), melee placement beside the
 *     target (D1227), the area target search's guard (D1224, IsApparitionEntry in Spell.cpp's WorldObjectSpellTargetCheck), removal when a game
 *     form starts (Player::BeginGameForm).
 *   - 29-L C1 (E:\MW\mw-dev\scratch\lane\29L\PLAN-29L.md Rev 2: 2.1, 2.9, 2.10, 2.11): the pair rule.  The 29-E1 gate (PassesE1Gate) and kind
 *     equality are gone; IsUtilitySpell (decisive or plain utility effects, or MWLinkExclusion.dbc by id) refuses as REASON_UTILITY inside
 *     IsExcludedSpell; a first-effect target type with no target mode refuses as NO_KIND, named; the Reason numbers and keys are the client
 *     mirror's (WorldClient\MWAbilityLink_Scripts.cpp); .mwlink utility <world> (the census) and .mwlink kinds <spell> [partner].
 *   - 29-L C2 (PLAN-29L Rev 2: 2.3, 2.8 Q-R3/Q-R4/Q-R6/Q-R7): timing and cost.  PlanTiming blends a pair whose two spells cost the same power
 *     (joint (T + P) / 2, a surcharge up to 1.5 x the larger cost, checked at the press and the finish, taken at the finish) or aligns it (joint
 *     max(T, P), the partner starts J - P after the press); an instant pair goes at once.  The partner's start (StartPartner) summons the
 *     apparition; 0x564 result 16 and a 9-byte tail (timing, start delay, surcharge).
 *   - 29-L C3 (PLAN-29L Rev 2: 2.2, 2.4, 2.5, 2.8 Q-R2): target modes and the two per-link settings.  A link carries a target mode and flags
 *     (ActionButton::linkMode / linkFlags, character_action.link_mode / link_flags; 0x562 and 0x563 tails); the press checks that a unit valid for
 *     the mode exists (Prevent Cast refuses the trigger in the CheckCast hook, code 15; Ignore goes alone, code 13), the partner's start picks
 *     the target (Self, Same Target, the HP modes, Focus from 0x561's tail, Follow the Trigger) and runs the crowd-control test (Skip on CC,
 *     code 14; MWClassWorldHandler::IsBreakableControl is the world seam).  The offering rule (GetOfferedModes) is the client mirror's too.
 *   - 29-L C4 (D1216, spec 3.5; BRIEF-C4C5C7 C4): the joint cast's interrupts.  ShouldInterruptJointCast is asked beside each stock test of the
 *     trigger's own InterruptFlags (movement in Spell::update, the damage abort in Unit::DealDamage for a hit and for a fully absorbed one, an
 *     interrupt effect in Spell::EffectInterruptCast): the partner's flags count too.  Movement follows the two spells (Nathan 2026-12-21): it stops
 *     the joint cast, and keeps a press made while moving from linking, only when either spell has the movement flag and a cast time of its own
 *     above 0.  An instant never stops on movement alone, so its flag counts for nothing: IsStretchedInstant takes an instant trigger's out of the
 *     stock tests while it is cast for the joint time.  C4b: a module's own movement rule counts as the flag
 *     (MWClassWorldHandler::IsCastStoppedByMovement; mod-everquest's .eqmovecast).
 *     A silence (AuraEffect::HandleAuraModSilence, by PreventionType) stops it when either spell is a SILENCE spell.
 *     The interrupt itself is the stock cancel of the trigger, so OnCancel ends the press as before (result 11, nothing paid, no link cooldown).
 *   - 29-L C5 (D1217, D1248 (5); BRIEF-C4C5C7 C5): pushback and the lock-out.  A hit moves the joint cast when either spell takes pushback, by the
 *     larger of the two spells' own delays (OnJointPushback, from Spell::Delayed; the gate in Unit::DealDamage), counted and sent once, for the
 *     trigger; an aligned partner's start follows by itself (its start tick reads the trigger's time left).  An interrupt effect locks both
 *     spells' schools, each only when that spell can be silenced.
 *   - 29-L C8 (D1219-D1223, spec 3.7; PLAN-C8 Rev 1): the look at a Link Trigger.  The player shows the trigger's identity, through the one
 *     MWIdentityLookProvider (MWIdentityLook.h, mod-rowow), and the apparition the pair's other one, so one identity never shows twice.  A held
 *     look is left alone (a physical battleground or arena, a game form, a shapeshift's own model, and what the provider holds); the apparition then
 *     shows the identity the player isn't showing.  The look returns when the apparition is gone, never before the later of the cast's and the
 *     GCD's end nor MinFormTime after the press.  No provider: no look change, the apparition wears the partner's identity.
 *
 * Kept out of Player.h on purpose: the per-player state lives in Player::CustomData (key "MWAbilityLink"), nothing of it is saved but the link
 * on the button.  The spell hooks, the player hooks and the .mwlink GM table are in scripts/Commands/cs_mwlink.cpp; the opcode handlers in
 * Handlers/AbilityLinkHandler.cpp.  Logger: server.mwlink.
 *   - 29-L C7 (T326 a; PLAN-29L R3, R4; BRIEF-C4C5C7 C7): a continuous bard song links to any ability, as the partner only.
 *     MWClassWorldHandler::IsLinkFreeSpell names the songs (Norrath: PERIODIC_DUMMY types 9-14).  A song partner is always Self, its own cast time
 *     is left out (joint = the trigger's time, it goes at the finish, never a blend), and until then the cast is the trigger's own: the C4 and C5
 *     seams leave it alone.  A song as the trigger is refused (SONG_TRIGGER).
 *   - 29-L C6 (PLAN-C6; spec 3.4 step 8): the press's last step asks the partner's own CheckCast (Spell::MWDryCheckCast, on the press-time pick, with
 *     the flags of its real cast), before the trigger's cast time is changed.  A partner that could not be cast now goes alone at the press: code 8,
 *     or code 4 when only its power or runes lack; nothing is paid, no link cooldown, whatever the link's settings.  DryCheckPartner, .mwlink kinds
 *     <spell> <partner> dry.
 */

#ifndef MW_ABILITY_LINK_H
#define MW_ABILITY_LINK_H

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "ObjectGuid.h"
#include "SpellDefines.h"
#include "UnitDefines.h"
#include <string>
#include <vector>

class Creature;
class MWIdentityLookProvider;       // MWIdentityLook.h (29-L C8)
class Player;
class Spell;
class SpellInfo;
class Unit;
class WorldPacket;
struct Position;
enum SpellCastResult : uint8;      // SharedDefines.h (29-L C3: OnCheckCast)
enum WeaponAttackType : uint8;

namespace MWAssault
{
    struct SetNumbers;
}

namespace MWAbilityLink
{
    // Ability Link buttons are the stock bar buttons 0-119 (spec section 5); 120-143 are never linked
    constexpr uint8 MAX_LINK_BUTTON = 120;
    constexpr uint8 LINK_SOURCE_MACRO = 0xFE;      // 0x561 source of a macro or CastLinkedSpellByName (29-L T4): no button, no stored link
    // MergedWorlds 29-L C6: the partner's cast flags, one constant for its cast (OnCast) and its dry check at the press, so a hook that reads the flags
    // (Spell::IsTriggered) answers the same in both
    constexpr TriggerCastFlags PARTNER_CAST_FLAGS = TriggerCastFlags(TRIGGERED_IGNORE_GCD | TRIGGERED_IGNORE_CAST_IN_PROGRESS | TRIGGERED_CAST_DIRECTLY);
    // SetLink's reason for a 0x562 refused by the token bucket (29-E2b: 8 sets, then one per 125 ms): DEBUG log only, no chat line, and no 0x563 at
    // once; SetLink marks one 0x563 owed, sent with the next handled set's echo or from the player's update once a token is back
    constexpr char const* SET_REFUSED_TOO_FAST = "too fast (8 link changes, then one per 125 ms)";

    // 0x564 result codes (spec section 5)
    enum Result : uint8
    {
        RESULT_LINKED           = 0,    // decided: joint cast
        RESULT_LINK_COOLDOWN    = 1,
        RESULT_PARTNER_COOLING  = 2,
        RESULT_RANGE_OR_SIGHT   = 3,    // 29-L C3: the one unit of Same Target or Focus, or a Place partner's spot, out of range or sight (Ignore)
        RESULT_COSTS            = 4,
        RESULT_KIND             = 5,    // 29-E1's one-enemy shape: not sent since 29-L C3 (the target modes replace it); kept for its number
        RESULT_MOVING           = 6,
        RESULT_NOT_LINKABLE     = 7,    // the pair now, a locked partner, the cast-time cheat
        RESULT_PARTNER_REFUSED  = 8,    // 29-L C6: the partner's own CheckCast, asked at the press (DryCheckPartner), says no
        RESULT_LINK_OFF         = 9,
        RESULT_PARTNER_FAILED   = 10,   // the partner failed at the finish, or the trigger never finished (the expiry step)
        RESULT_INTERRUPTED      = 11,
        RESULT_WENT             = 12,
        // MergedWorlds 29-L C3 (PLAN-29L 2.4, 2.5): 13 and 14 go alone (the trigger alone, no link cooldown; at the press, or ending the record at
        // the partner's start); 15 refuses the press (Prevent Cast: the trigger's cast fails, neither casts; no record, kind 2 at once)
        RESULT_SKIPPED_NO_TARGET = 13,  // no unit valid for the link's target mode (If no target: Ignore Triggered), or none at the partner's start
        RESULT_SKIPPED_CONTROL  = 14,   // Skip on crowd control: the partner would break a crowd-control aura on its target
        RESULT_REFUSED_NO_TARGET = 15,  // If no target: Prevent Cast, and no unit valid for the mode at the press
        // MergedWorlds 29-L C2: 16, an aligned partner started after the press (kind 2, mid-cast; the tail's delay)
        RESULT_PARTNER_STARTED  = 16,
        RESULT_NONE             = 0xFF
    };

    // 0x564 kinds and 0x566 kinds
    enum StateKind : uint8 { STATE_LOGIN = 1, STATE_PRESS = 2, STATE_COOLDOWN_RESET = 3, STATE_SETTINGS_SAVED = 4 };    // 4: 29-L T2
    enum ApparitionKind : uint8 { APPARITION_APPEAR = 1, APPARITION_LEAVE = 2, APPARITION_PARTNER_CAST = 3 };

    // Spec 3.2's target kinds (MWLinkTargetKind, one function for every rule)
    enum TargetKind : uint8
    {
        KIND_NONE   = 0,
        KIND_ENEMY  = 1,
        KIND_FRIEND = 2,
        KIND_SELF   = 3,
        KIND_PLACE  = 4,
        KIND_AROUND = 5,
        KIND_CONE   = 6
    };

    // MergedWorlds 29-L C3 (PLAN-29L 2.2): a link's target mode.  Stored in character_action.link_mode and carried by 0x562 and 0x563: the numbers
    // are wire and storage values, final once landed (appends only).  0 is the pair's default (every row from before 29-L C3, a 0x562 without its
    // tail, PLAN-29L 2.12's macro press), resolved by GetDefaultMode at each use; a stored mode the pair does not offer is read as 0
    enum TargetMode : uint8
    {
        MODE_DEFAULT                  = 0,
        MODE_SELF                     = 1,
        MODE_SAME_TARGET              = 2,
        MODE_PLAYER_HIGHEST_MAX_HP    = 3,
        MODE_PLAYER_LOWEST_CURRENT_HP = 4,
        MODE_FOCUS                    = 5,
        MODE_ENEMY_LOWEST_CURRENT_HP  = 6,
        MODE_ENEMY_HIGHEST_MAX_HP     = 7,
        MODE_FOLLOW_TRIGGER           = 8,
        MODE_COUNT
    };
    // MergedWorlds 29-L C3 (PLAN-29L 2.4): the two per-link check settings, character_action.link_flags (0: Ignore Triggered, no CC skip)
    enum LinkFlag : uint8
    {
        LINK_FLAG_PREVENT_CAST  = 0x01,     // If no target: Prevent Cast (clear: Ignore Triggered)
        LINK_FLAG_SKIP_ON_CC    = 0x02,     // Skip on crowd control
        LINK_FLAGS_KNOWN        = 0x03
    };
    // MergedWorlds 29-L C3 (PLAN-29L 2.2's rows): a spell's side, from KindFromExplicitMask and, for a plain UNIT mask, its effects'
    // signs.  The client mirror computes the same from Spell.dbc (its own KindFromExplicitMask, IsPositiveEffect)
    enum LinkSide : uint8
    {
        SIDE_NONE   = 0,                    // KIND_NONE: no target mode
        SIDE_SELF   = 1,                    // KIND_SELF (most songs)
        SIDE_FRIEND = 2,                    // KIND_FRIEND: ALLY, PARTY, RAID, a plain UNIT with every effect positive
        SIDE_ENEMY  = 3,                    // KIND_ENEMY: ENEMY, a plain UNIT with every effect negative
        SIDE_TWO    = 4,                    // a plain UNIT mask whose effects are of both signs
        SIDE_FOLLOW = 5                     // KIND_PLACE, KIND_AROUND, KIND_CONE: Follow the Trigger
    };
    LinkSide GetLinkSide(SpellInfo const* spellInfo);
    // MergedWorlds 29-L C7 (PLAN-29L R3, R4; T326 a): a song (MWClassWorldHandler::IsLinkFreeSpell).  As the partner it is always Self, needs no
    // target kind and its cast time is left out; the joint cast is then the trigger's own cast (its interrupts, its pushback, its school).  As the
    // trigger it is refused (REASON_SONG_TRIGGER)
    bool IsLinkFree(SpellInfo const* spellInfo);
    // The side of a spell as the partner: SIDE_SELF for a song, else GetLinkSide
    LinkSide GetPartnerSide(SpellInfo const* partner);
    // The offering rule (PLAN-29L 2.2's table), on the two spells only, so the client mirror computes the same set (T6b):
    //   partner SELF:   Self.  Default Self
    //   partner FRIEND: Self (unless the partner has SPELL_ATTR1_EXCLUDE_CASTER), Same Target (when the trigger's side is FRIEND or TWO), Player
    //                   Highest Max HP, Player Lowest Current HP, Focus.  Default Same Target, else Self, else Player Lowest Current HP
    //   partner ENEMY:  Same Target (when the trigger's side is ENEMY or TWO), Focus, Enemy Lowest Current HP, Enemy Highest Max HP.  Default Same
    //                   Target, else Enemy Lowest Current HP
    //   partner TWO:    the FRIEND and the ENEMY lists (Same Target when the trigger's side is FRIEND, ENEMY or TWO).  Default Same Target, else
    //                   Self, else Player Lowest Current HP
    //   partner FOLLOW: Follow the Trigger.  Default Follow
    //   partner NONE:   nothing (CheckPair refuses it as NO_KIND)
    // Returns the bit set (1 << mode); bit 0 (MODE_DEFAULT) is set whenever any mode is offered
    uint32 GetOfferedModes(SpellInfo const* trigger, SpellInfo const* partner);
    TargetMode GetDefaultMode(SpellInfo const* trigger, SpellInfo const* partner);
    // The mode a press uses: stored when the pair offers it and it is not MODE_DEFAULT, else GetDefaultMode
    TargetMode ResolveMode(SpellInfo const* trigger, SpellInfo const* partner, uint8 stored);
    char const* TargetModeName(uint8 mode);
    // "Same Target 2, Focus 5, ...; default Same Target 2" (.mwlink kinds, the logs)
    std::string DescribeOffer(SpellInfo const* trigger, SpellInfo const* partner);
    // MergedWorlds 29-L C3 (PLAN-29L 2.4): the core crowd-control test.  True when target has an aura with a control mechanic (POLYMORPH, SAPPED,
    // SLEEP, FEAR, HORROR, BANISH, CHARM) whose AuraInterruptFlags include TAKE_DAMAGE or DIRECT_DAMAGE; auraId: the first such aura's spell.  The
    // caller asks it only when the partner's effect on that target is negative; IsBreakableControl adds the world handlers' seam
    bool HasBreakableControlAura(Unit const* target, uint32* auraId = nullptr);
    // The core test, then MWClassWorldHandler::IsBreakableControl of every registered world handler (MWClassMgr::IsBreakableControl)
    bool IsBreakableControl(Unit const* target, SpellInfo const* partnerSpell, std::string* what = nullptr);

    // MergedWorlds 29-L C1 (PLAN-29L 2.9): why a pair does not link, numbered and keyed as the client mirror's Reason (MWAbilityLink_Scripts.cpp
    // REASON_*, REASON_KEYS), so the server and the client name the same first reason.  Appends only: a key keeps its number.  OTHER_KIND, INSTANT
    // and KIND_NOT_YET are retired (kind equality and the 29-E1 gate are gone) and never returned
    enum Reason : uint8
    {
        REASON_NONE = 0,
        REASON_NO_SPELL,
        REASON_SELF_LINK,
        REASON_NOT_KNOWN,
        REASON_PASSIVE,
        REASON_CHANNEL,
        REASON_AUTO_REPEAT,
        REASON_NEXT_SWING,
        REASON_MOUNT,
        REASON_ITEM_TARGET,
        REASON_TRADESKILL,
        REASON_NOT_SEATED,
        REASON_SAME_WORLD,
        REASON_NO_KIND,                                 // "<spell> has no target mode for target type N" (the trigger's first)
        REASON_OTHER_KIND,                              // retired by 29-L C1 (kind equality gone): never returned
        REASON_GAME_FORM,
        REASON_INSTANT,                                 // retired by 29-L C1 (the 29-E1 gate gone): never returned
        REASON_KIND_NOT_YET,                            // retired by 29-L C1 (the 29-E1 gate gone): never returned
        REASON_NOT_WOW_EQ,                              // Nathan 2026-12-15: only a WoW (world 0) and an EverQuest (world 5) ability link
        REASON_UTILITY,                                 // 29-L C1: non-combat utility (IsUtilitySpell)
        REASON_SONG_TRIGGER,                            // 29-L C7 (R3): a song as the trigger
        REASON_COUNT
    };
    static_assert(REASON_NOT_WOW_EQ == 18 && REASON_UTILITY == 19 && REASON_SONG_TRIGGER == 20 && REASON_COUNT == 21, "29-L C1: the client mirror's reason numbers");
    // The client's REASON_KEYS ("" for NONE, "UTILITY", ...)
    char const* ReasonKey(Reason reason);

    // MergedWorlds 29-L C1 (PLAN-29L 2.11): which half of the utility rule a spell meets.  DECISIVE: any effect is a TELEPORT_UNITS with TargetA or
    // TargetB TARGET_DEST_DB or TARGET_DEST_HOME, a BIND, a SUMMON_PLAYER, a RESURRECT, RESURRECT_NEW or SELF_RESURRECT.  PLAIN: at least one
    // non-empty effect, and every non-empty effect an APPLY_AURA of TRACK_CREATURES, TRACK_RESOURCES or TRACK_STEALTHED, an OPEN_LOCK, SKINNING,
    // DISENCHANT, PROSPECTING or MILLING (DUMMY and SCRIPT_EFFECT block).  TRANS_DOOR is in neither (Hunter traps use it): portals and rituals come
    // by id (MWLinkExclusion.dbc, PLAN-29L 2.10)
    enum UtilityRule : uint8
    {
        UTILITY_NONE     = 0,
        UTILITY_DECISIVE = 1,
        UTILITY_PLAIN    = 2
    };
    UtilityRule GetUtilityRule(SpellInfo const* spellInfo);
    // MWLinkExclusion.dbc holds the spell (optional file: missing = empty).  reason: the row's Reason (1 portal, 2 summoning ritual, 3 scripted
    // teleport, 4 other utility, ruled)
    bool IsUtilitySpellId(uint32 spellId, uint32* reason = nullptr);
    // The client's IsUtilitySpell: on the id list, or the effect rule says DECISIVE or PLAIN
    bool IsUtilitySpell(SpellInfo const* spellInfo);
    // 29-L 2.2b: what the player gives the spell, from its explicit mask: "an item", "a corpse", "a unit" ...  Named in NO_KIND's text
    char const* TargetNeedName(SpellInfo const* spellInfo);

    // The world settings (worldserver.conf MW.AbilityLink.<name>); read at startup and at .reload config, overridden live by .mwlink tune
    enum Setting : uint8
    {
        SETTING_ENABLE = 0,
        SETTING_COOLDOWN,
        SETTING_MIN_FORM_TIME,
        SETTING_APPARITION_ENTRY,
        SETTING_MODE,
        SETTING_DISTANCE,
        SETTING_ANGLE,
        SETTING_SCALE_PCT,
        SETTING_OPACITY_PCT,
        SETTING_ENTRY_KIT,
        SETTING_EXIT_KIT,
        SETTING_ENTRY_KIT_DELAY_MS,
        SETTING_ENTRY_FADE_MS,
        SETTING_EXIT_FADE_MS,
        SETTING_LINGER,
        SETTING_RELEASE_HOLD_MS,                        // 29-E2c: keep SETTINGS[] (PlayerAbilityLink.cpp) in this order
        SETTING_FACE_TARGET,
        SETTING_MIRROR_WEAPONS,
        SETTING_CAST_EMOTE_STATE,
        SETTING_CAST_EMOTE,
        SETTING_DEBUG_CHAT,
        SETTING_COUNT
    };

    constexpr int32 ENTRY_KIT_DELAY_CLIENT = 65535;     // EntryKitDelayMs: the server sends no entry kit, 0x566 carries it for the client

    // The apparition entry band (MW.AbilityLink.ApparitionEntry's range; SHARED.md's 160000-160099).  29-L T3 (D1224, Q9): no creature flag, the band
    // is the apparition's identity.  IsApparitionEntry runs on map threads for every area, cone, nearby and chain target candidate: a plain compare
    constexpr uint32 APPARITION_ENTRY_FIRST = 160000;
    constexpr uint32 APPARITION_ENTRY_LAST = 160099;
    inline bool IsApparitionEntry(uint32 entry)
    {
        return entry >= APPARITION_ENTRY_FIRST && entry <= APPARITION_ENTRY_LAST;
    }
    // The guard's hit counter (a relaxed atomic, counted only on a hit; read by .mwlink info)
    void CountAreaGuardHit();
    uint32 GetAreaGuardHits();

    // MergedWorlds 29-L T2: the Identity Apparition settings of one character (mw_character_apparition), or the world settings when it has no row
    // (mode Apparition.Mode, flares 1/1, Apparition.ScalePct, Apparition.OpacityPct, read at each use so .mwlink tune still moves them, Q7)
    struct ApparitionValues
    {
        uint8 mode = 0;             // 0 beside the player, 1 over the player
        uint8 entryFlare = 1;       // 1-5 (spec D1229; 29-L T3's kits)
        uint8 exitFlare = 1;        // 1-5
        uint8 scalePct = 100;       // 50-150, step 5
        uint8 opacityPct = 80;      // 0-100
    };
    constexpr uint8 FLARE_FIRST = 1;
    constexpr uint8 FLARE_LAST = 5;
    constexpr uint32 SETTINGS_PREVIEW_MS = 2000;       // 0x565 preview: the apparition shows the packet's values this long (spec 3.9)
    constexpr uint32 SETTINGS_PREVIEW_RATE_MS = 5000;  // ... at most once per 5 s (Q6: "too soon (5 s)")
    // 0x565 save refused by its token bucket (the 0x562 numbers, its own bucket: 8 saves, then one per 125 ms; Q4): DEBUG only, no echo
    constexpr char const* SAVE_REFUSED_TOO_FAST = "too fast (8 saves, then one per 125 ms)";

    // Settings
    void LoadSettings(bool reload);
    int32 GetInt(Setting setting);
    float GetFloat(Setting setting);
    bool IsEnabled();
    // .mwlink tune: one "MW.AbilityLink.<name> = <value>" line per setting (the running values), and a live override.  Returns false with the
    // reason in reply when the key or value is refused
    std::vector<std::string> DescribeSettings();
    bool TuneSetting(std::string const& key, std::string const& value, std::string& reply);

    // Rules (spec 3.2, 3.3; PLAN-29L 2.1 and 2.9: the 29-E1 gate and kind equality are gone since 29-L C1)
    // 29-L 2.2b (PLAN-29L 2.16): the explicit target mask as a target kind (KIND_NONE: an item, gameobject or corpse, which has no target mode).
    // Channels get a kind too: IsExcludedSpell refuses them first (REASON_CHANNEL)
    TargetKind KindFromExplicitMask(SpellInfo const* spellInfo);
    char const* TargetKindName(TargetKind kind);
    char const* ResultName(uint8 result);
    // The world of the first seated class (Primary, Secondary, Bonus) that owns the spell; MW_CLASS_WORLD_NONE for none
    uint8 GetOwnerWorld(Player const* player, uint32 spellId);
    // reason (29-L C1): the client's key for the refusal (PASSIVE ... TRADESKILL, UTILITY), REASON_NONE when not excluded
    bool IsExcludedSpell(SpellInfo const* spellInfo, std::string& why, Reason* reason = nullptr);
    // atPress: the partner must be castable now (HasActiveSpell, design check M3); otherwise known or learned-and-locked is enough (spec 3.2
    // rule 1).  Returns false with a one-line reason; reason (29-L C1) the client's key for it
    bool CheckPair(Player* player, uint32 trigger, uint32 partner, bool atPress, std::string& why, Reason* reason = nullptr);
    // 29-L C1 (PLAN-29L 2.10): .mwlink utility <world>, the census of the world's class spells: (a) the effect rule's decisive and plain hits and
    // the borderline spells it keeps, (b) every TRANS_DOOR spell with its gameobject's type, (c) DUMMY or SCRIPT_EFFECT-only spells whose name,
    // script or EverQuest dummy type is a teleport, bind or tracking, (d) the proposed MWLinkExclusion.dbc rows, (e) the spells with no target mode
    std::vector<std::string> UtilityCensus(uint8 world);
    // 29-L 2.2b (T6c's parity sweep): .mwlink utility <world> kinds, every class spell of the world as "<id>:<Reason>.<LinkSide>.<TargetKind>", numbers,
    // KIND_LIST_PER_LINE to a line after "k ".  Reason: why the spell alone never links (IsExcludedSpell, then NO_KIND), 0 when it can
    std::vector<std::string> KindList(uint8 world);
    // 29-L C7: .mwlink utility <world> songs, the ids of the world's class spells that are songs (IsLinkFree), in the same form after "s "
    std::vector<std::string> SongList(uint8 world);

    // MergedWorlds 29-L C2 (PLAN-29L 2.3, 2.8): a press's timing and cost.  An instant counts as 0 ms.
    //   - BLEND: both spells have a power cost above 0 of the same power type (any type, Q-R3; health is not a power, so a health cost never
    //     blends), and not both instant.  Joint = (T + P) / 2 (whole ms, rounded down).  Surcharge = max(0, ceil(1.5 x max(cT, cP)) - (cT + cP)),
    //     of that power: checked at the press (cT + cP + surcharge) and at the finish (cP + surcharge), taken at the finish just before the
    //     partner's cast (Q-R4).  The partner starts at the press.
    //   - ALIGN: otherwise.  Joint = max(T, P); the partner starts J - P after the press (an instant partner: at the finish), no surcharge.
    //   - INSTANT_PAIR: both instant (Q-R7): joint 0, the partner goes right after the trigger, each pays its own cost, no blend
    enum TimingMode : uint8
    {
        TIMING_NONE         = 0,                        // not a linked press (or no plan yet)
        TIMING_BLEND        = 1,
        TIMING_ALIGN        = 2,
        TIMING_INSTANT_PAIR = 3
    };
    struct Timing
    {
        uint8 mode = TIMING_NONE;
        uint32 triggerMs = 0;       // the trigger's own cast time at the press (0: instant)
        uint32 partnerMs = 0;       // the partner's cast time for the player at the press (0: instant)
        uint32 jointMs = 0;
        uint32 startDelayMs = 0;    // the partner's start after the press: 0 for BLEND and INSTANT_PAIR, J - P for ALIGN
        uint32 triggerPower = 0;    // Powers, as Unit::GetSpellPowerType gives it (POWER_HEALTH 0xFFFFFFFE included; shown as -2)
        uint32 partnerPower = 0;
        uint32 triggerCost = 0;
        uint32 partnerCost = 0;
        uint32 surcharge = 0;       // BLEND only, of partnerPower (= triggerPower)
    };
    // The rule above, on numbers only (negative times and costs count as 0)
    // partnerLinkFree (29-L C7): a song partner, whose time counts as 0 and which never blends: it goes when the trigger finishes
    Timing PlanTiming(int32 triggerMs, int32 partnerMs, uint32 triggerPower, int32 triggerCost, uint32 partnerPower, int32 partnerCost,
        bool partnerLinkFree);
    // The plan for a press now without the trigger's Spell (.mwlink kinds): both costs from SpellInfo::CalcPowerCost, both times from CalcCastTime
    Timing PlanTimingNow(Player* player, SpellInfo const* trigger, SpellInfo const* partner);
    char const* TimingName(uint8 mode);
    // "blend: trigger 3000 ms, partner 1500 ms, joint 2250 ms, partner start +0 ms; costs 95 + 33 of power 0 / 0, surcharge 15" (logs, .mwlink kinds)
    std::string DescribeTiming(Timing const& timing);

    // Bars (29-L1 slice).  SetLink runs 0x562's rules; fromClient adds the token bucket (29-E2b).  The caller sends the chat line and 0x563.
    // SendActionLinks pays an echo owed for a set refused for rate.  MergedWorlds 29-L C3 (PLAN-29L 2.5): mode and flags are the link's target
    // mode and settings (0x562's tail; 0 and 0 without it): a mode the pair does not offer, or an unknown flag bit, refuses the set; an unlink
    // stores 0 and 0.  0x563 carries them in a tail after the list
    bool SetLink(Player* player, uint8 button, uint32 trigger, uint32 partner, bool fromClient, std::string& why, uint8 mode = MODE_DEFAULT,
        uint8 flags = 0);
    void SendActionLinks(Player const* player);
    // 29-L C2: timing (a press's plan) fills the 9-byte tail (timing mode, the partner's start delay, the surcharge); null: zeros
    void SendLinkState(Player* player, uint8 kind, uint8 result, uint8 castCount, uint32 trigger, uint32 partner, uint32 jointMs,
        Timing const* timing = nullptr);

    // The press (29-L2 slice).  StoreIntent is 0x561 (armed = .mwlink arm: any cast count, 30 s).  MergedWorlds 29-L C3 (Q-R2): focus is 0x561's
    // tail (the client's focus when the link's mode is Focus, else empty), read at the press.  29-L T4 (PLAN-29L 2.12): button LINK_SOURCE_MACRO
    // (0x561's 0xFE, .mwlink macro) needs a castable trigger and a partner, no button; CheckPair at the press, the pair's default mode, flags 0
    bool StoreIntent(Player* player, uint8 castCount, uint32 trigger, uint32 partner, uint8 button, bool armed, std::string& why,
        ObjectGuid focus = ObjectGuid::Empty);
    // MergedWorlds 29-L C3 (PLAN-29L 2.4): the press's Prevent Cast refusal, from the CheckCast hook (strict, before the cast-time hook): a press
    // whose link has Prevent Cast and no unit valid for its mode fails with SPELL_FAILED_NO_VALID_TARGETS and 0x564 code 15
    // MergedWorlds T1314: with the Meta Keystone Identity Symbiosis (77) it refuses first, and with or without a press intent: GetSymbiosisLock
    void OnCheckCast(Spell* spell, bool strict, SpellCastResult& res);
    // MergedWorlds T1314, Identity Symbiosis: with classes of WoW and of EverQuest seated and no game form on, an ability of either world that could be
    // linked (not excluded by IsExcludedSpell, and with a target mode, or a song) is locked while it is in no link, and one that is in a link, as its first
    // or its second ability on any action button, while the link cooldown runs.  isLinkedPress: this press carries a link itself (a macro's has no
    // button).  cooldownLeftMs: for SYMBIOSIS_COOLDOWN.  The client grays the buttons by the same rule (MWAbilityLinkButtons.lua)
    enum SymbiosisLock : uint8
    {
        SYMBIOSIS_FREE      = 0,
        SYMBIOSIS_UNLINKED  = 1,
        SYMBIOSIS_COOLDOWN  = 2
    };
    SymbiosisLock GetSymbiosisLock(Player* player, SpellInfo const* spellInfo, bool isLinkedPress, uint32& cooldownLeftMs);
    // MergedWorlds 29-L C6 (spec 3.4 step 8): the partner's CheckCast now, cast by player as OnCast casts it (PARTNER_CAST_FLAGS; at dest when not null, else
    // on target), with no side effect (Spell::MWDryCheckCast).  custom: the custom error (SpellCustomErrors)
    SpellCastResult DryCheckPartner(Player* player, SpellInfo const* partner, Unit* target, Position const* dest, uint32& custom);
    // MergedWorlds T1310 (Nathan 2026-12-22): the side of the target a spell has to be cast from.  A link's partner that needs one has it from its
    // apparition, wherever the player stands; every other cast is judged by the player's own place
    enum CastSide : uint8
    {
        CAST_SIDE_ANY       = 0,
        CAST_SIDE_BEHIND    = 1,        // SPELL_ATTR0_CU_REQ_CASTER_BEHIND_TARGET (Backstab), or SetModuleCastSide
        CAST_SIDE_FRONT     = 2         // SPELL_ATTR0_CU_REQ_TARGET_FACING_CASTER (Gouge)
    };
    CastSide GetCastSide(SpellInfo const* spellInfo);
    // A module that checks a spell's side itself, with the core's attribute taken off (mod-everquest: Piercing Backstab).  At startup only
    AC_GAME_API void SetModuleCastSide(uint32 spellId, CastSide side);
    // True while spellId is being cast by caster as a link's partner: its dry check at the press, or its cast at the finish (PartnerCastScope).  A proc
    // or another spell that goes off inside that cast has its own id: false.  Cheap for every other cast (one thread local)
    AC_GAME_API bool IsPartnerCast(Unit const* caster, uint32 spellId);
    // Where a cast comes from, the one answer for the "from behind" and "target must face you" checks, and the parry, block and riposte rolls: is
    // attacker in the front half of target for spellId.  The real places, but for a link's partner that needs a side: that side
    AC_GAME_API bool IsAttackerInFront(Unit const* target, Unit const* attacker, uint32 spellId);
    // Spell::CheckCast's form step: a link's partner that can be cast without a form may be cast in any form, which stays on.  A spell that needs a form
    // or stance keeps its refusal, and the stealth test is asked after this one
    bool IgnoresForm(Unit const* caster, SpellInfo const* spellInfo);

    void OnCalcCastTime(Spell* spell, int32& castTime);
    void OnPrepare(Spell* spell);
    void OnCancel(Spell* spell);
    void OnCast(Spell* spell);

    // MergedWorlds 29-L C4 (D1216).  The partner's SpellInfo when spell is a player's announced, linked joint cast still being cast (the trigger's own
    // Spell of the press: activeSpell, its id and cast count, RESULT_LINKED); null for every other spell.  The caster's own map thread; memory only.
    // partnerCastMs (C4b): the partner's own cast time from the press's plan (0: an instant or a song, which moving or jumping never stops)
    SpellInfo const* GetJointPartner(Spell const* spell, uint32* partnerCastMs = nullptr);
    // True when spell is such a joint cast and the partner's InterruptFlags have interruptFlag (one SPELL_INTERRUPT_FLAG_*); for MOVEMENT the partner
    // must have a cast time of its own too.  Only ever adds: the caller ORs it with the trigger's own test, so any other spell keeps the stock rule.
    // The name is binding (PLAN-29L 2.15: the release gate looks for it here and in Spell.cpp)
    bool ShouldInterruptJointCast(Spell const* spell, uint32 interruptFlag);
    // True when spell is a linked trigger, instant by itself, that is cast for the joint time.  Its own movement flag (Ice Lance and Arcane Explosion
    // have it) then means nothing, as when it is cast alone: the partner decides.  From the cast-time hook on, so Spell::prepare may ask it before
    // the press is announced
    bool IsStretchedInstant(Spell const* spell);
    // MergedWorlds T1310 B: the same trigger, for a module's cast hook (mod-everquest's Battlemage cooldown): instant by itself at its press and cast for the
    // joint time.  Stays true to the end of that cast, also when the link's own hook ran first or the partner was left out on the way
    AC_GAME_API bool WasInstantAtPress(Spell const* spell);
    // MergedWorlds 29-L C5 (D1217).  From Spell::Delayed, once the trigger's own delay is known (0: it takes none, for no
    // SPELL_INTERRUPT_FLAG_PUSH_BACK, SPELL_ATTR6_NO_PUSHBACK or a full reduction): for a linked joint cast delayMs becomes the larger of the
    // trigger's delay and the partner's, worked out the same way from its own flag, attribute and modifiers, so neither spell shields the other.
    // Any other spell: delayMs is left alone.  The name is binding (PLAN-29L 2.15)
    void OnJointPushback(Spell* spell, int32& delayMs);
    void ResetCooldown(Player* player);

    // The apparition (29-L3 slice)
    // 29-L T3: placeSpell (.mwlink preview <ms> <spell>, 0 none) places it as that spell's partner would stand (a melee one: beside the selection)
    bool Preview(Player* player, uint32 ms, uint32 placeSpell, std::string& why);
    // 29-L T3: .mwlink flares, one line per flare (name, kit, source) and the world keys that override them
    std::vector<std::string> DescribeFlares();

    // 29-L T2: the apparition settings.  Clamp, never refuse: mode above 1 -> 0; flares to 1-5; scale to 50-150, then to the nearest step of 5 (52 -> 50,
    // 53 -> 55); opacity to 0-100
    ApparitionValues ClampApparitionValues(uint8 mode, uint8 entryFlare, uint8 exitFlare, uint8 scalePct, uint8 opacityPct);
    // The character's row (login query 69; null or empty: no row, the world settings)
    void LoadApparitionRow(Player* player, PreparedQueryResult result);
    // The row if the character has one, else the world settings now; fromRow says which
    ApparitionValues GetApparitionValues(Player const* player, bool* fromRow = nullptr);
    // 0x565 action 0: writes the row at once (REPLACE, its own async write), keeps it, sends 0x564 kind 4.  False with SAVE_REFUSED_TOO_FAST
    bool SaveApparitionSettings(Player* player, ApparitionValues const& values, std::string& why);
    // 0x565 action 1: the apparition with these values for SETTINGS_PREVIEW_MS, nothing saved.  False with the refusal reason (Q6's words)
    bool PreviewApparitionSettings(Player* player, ApparitionValues const& values, std::string& why);
    // MergedWorlds 29-L C8: the look provider (one; a second is refused with an error line), registered from OnAfterConfigLoad, before
    // FreezeLookProvider (World::SetInitialWorldSettings, beside the module guardians' freeze).  owner: the module's name, for the log
    bool RegisterLookProvider(MWIdentityLookProvider* provider, char const* owner);
    void FreezeLookProvider();

    // Logout, death, class switch, a map change: the apparition goes at once and the press state is cleared; 29-L C8: so does an assumed look
    void RemoveNow(Player* player, char const* reason);
    void OnMapChanged(Player* player);
    void OnLogin(Player* player);
    // 29-E2c, CMSG_GET_MIRRORIMAGE_DATA (WorldSession::HandleMirrorImageDataRequest, world thread, maps idle): true with the whole
    // SMSG_MIRRORIMAGE_DATA in data when creature is a live apparition (an entry of the 160000-160099 band whose summoner's state names its guid):
    // the partner world's look (MWClassWorldHandler::BuildApparitionMirrorData) or the WoW look.  False: not an apparition, the stock code goes on
    bool BuildApparitionMirrorData(Creature const* creature, WorldPacket& data);

    // MergedWorlds T1310 C (MWAssault.h).  ShowAssault: the one apparition comes for this Assault, or takes it on when it is up, and stays for ms at least; a
    // linked Assault's is up already.  form: the Druid's, chosen with the look.  Null: none of its own (links off, no summon, or the Assault is the
    // first spell of a link, whose second one the apparition shows): the hits come without it
    Creature* ShowAssault(Player* player, uint32 spellId, Unit* target, uint32 ms, ShapeshiftForm& form);
    // One swing: a melee one jumps after a target that moved away, then it plays the hand's swing.  Null once it has taken on another ability
    Creature* SwingAssault(Player* player, uint32 spellId, Unit* target, MWAssault::SetNumbers const& numbers, WeaponAttackType attType);
    // The Assault ended before its time: its apparition goes too
    void EndAssault(Player* player, uint32 spellId);

    // .mwlink info
    std::vector<std::string> DescribePlayer(Player* player);
}

#endif
