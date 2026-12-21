/*
 * MergedWorlds 29-E1 (research 29): the Ability Link, server half.  Design: MWAbilityLink.h; plan E:\MW\mw-dev\scratch\s29e1\PLAN.md (binding),
 * PLAN-DRAFT.md sections 4-7, DESIGN-CHECK.md.
 *
 * Threads.  0x562, the .mwlink commands and the config reload run on the world thread; 0x561, the spell hooks, the player hooks and the
 * m_Events lambdas run on the player's map thread.  These are sequential phases of the world loop (sessions, then maps), as for the stock
 * action-button opcode, so the per-player state in Player::CustomData needs no lock.  The settings are atomics (map threads read them at every
 * press while the world thread writes them).
 *
 * 29-E2b: 0x562 goes through a token bucket (8 sets, then one per 125 ms) kept in the same CustomData state; a set refused for rate is not dropped
 * silently any more: it owes the client one coalesced 0x563 (see LinkState::echoOwed).
 *
 * 29-E2c (s29e1b PLAN.md 2.1-2.3, Lane Core review R1-R4): the apparition wears the look of the world that owns the partner, dressed by field
 * writes before AddToMap (a private copy of Map::SummonCreature, SummonApparition below), so the create block every client gets already carries
 * the final display, mirror flag and scale.  It answers CMSG_GET_MIRRORIMAGE_DATA itself (BuildApparitionMirrorData) and stays ReleaseHoldMs
 * after the partner's cast.
 *
 * The apparition is never held as a pointer: its guid is looked up on the player's map each time.  Its summon is TEMPSUMMON_TIMED_DESPAWN with
 * a backstop of the life left + ExitFadeMs + 5000 ms (TempSummon's own timer, refreshed whenever the life moves), so a missed removal hook
 * cannot leak it.  Every lambda checks a token or serial before acting, so a stale one does nothing.
 *
 * MergedWorlds 29-L T2 (PLAN-29L Rev 1a; BRIEF-T1-T3 section 6): the per-character apparition settings.  The row (login query 69, or 0x565's save)
 * lives in LinkState; a character without one reads the world settings at each use.  The apparition keeps the values it was summoned with
 * (apparitionValues: the row, the world settings, or a 0x565 preview's own), so its 0x566 kinds 1-3 agree and a preview's values never leak.
 *
 * MergedWorlds 29-L T3: the flares' kits (FLARES below; the world keys Apparition.EntryKit/ExitKit override them when not 0, Q7), melee placement
 * (MeleeSpot), the area guard's counter, and .mwlink flares.  The guard itself is in Spell.cpp, the form removal in PlayerClassSet.cpp.
 *
 * MergedWorlds 29-L C2 (PLAN-29L Rev 2: 2.3, 2.8): timing and cost (PlanTiming: blend, align, instant pair), the surcharge (Decide and OnCast),
 * and the partner's start (StartPartner, which now summons the apparition).  An aligned partner's delayed start is one more player m_Events
 * lambda (StartTick), keyed on activeSerial like ExpiryTick: it runs on the player's map thread in WorldObject::Update, before the same update's
 * spells (Unit::Update), is killed with the player's events at logout (Unit::CleanupBeforeRemoveFromMap), and does nothing after an interrupt,
 * a failure, a map change or a new press (each bumps the serial).  A pushback is read from the trigger's own Spell (GetCastTimeRemaining).
 */

#include "MWAbilityLink.h"
#include "Chat.h"
#include "Config.h"
#include "CellImpl.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWMeta.h"
#include "MWWorlds.h"
#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>

namespace
{
    char const* const STATE_KEY = "MWAbilityLink";
    char const* const LOG_NAME = "server.mwlink";

    constexpr uint32 INTENT_FRESH_MS = 1000;        // spec 3.4 step 2: an intent is taken only by a cast within 1 s
    constexpr uint32 ARM_FRESH_MS = 30000;          // .mwlink arm: the rig presses through Lua some seconds after the command
    // 29-E2b (s29e1b PLAN.md 2.4.4, Lane Core review R5): 0x562's token bucket, per player.  A burst of SET_BUCKET_TOKENS sets goes through (a
    // drag that swaps two linked buttons, "Put on the bar" right after another set), then one per SET_REFILL_MS
    constexpr uint32 SET_BUCKET_TOKENS = 8;
    constexpr uint32 SET_REFILL_MS = 125;
    constexpr uint32 EXPIRY_GRACE_MS = 500;         // PLAN.md S1: the final 0x564 when a joint cast is not completed by joint + 500 ms
    constexpr uint32 EXPIRY_RECHECK_MS = 250;       // ... re-checked while the trigger is still casting (pushback)
    constexpr uint32 BACKSTOP_EXTRA_MS = 5000;      // PLAN.md: the summon's backstop is the life + 5000 ms
    constexpr uint8 LOOK_WORN_ITEMS = 0xFF;         // 29-E2c: no seated class owns the shown spell: the look's items are the worn ones
    constexpr uint32 APPARITION_FACTION = 35;       // friendly to all
    // 29-L T3 (D1227, Q8): a melee partner (DmgClass MELEE, a SPELL_RANGE_MELEE range row, or a range above 0 and at most MELEE_RANGE_YD) stands
    // at the target's combat reach +
    // MELEE_SPOT_EXTRA_YD, 45 degrees off the target-to-player line; refused (beside the player instead) when the spot is more than
    // MELEE_SPOT_MAX_DZ off the target's height or out of sight of the target or the player
    constexpr float MELEE_RANGE_YD = 5.0f;
    constexpr float MELEE_SPOT_EXTRA_YD = 1.0f;
    constexpr float MELEE_SPOT_MAX_DZ = 3.0f;
    constexpr float MELEE_SPOT_MIN_YD = 0.5f;      // a collision at once leaves the spot on the target: refused

    // 29-L T3 (D1229, GAP N4): the flares, index 1-5.  Kits read from the env's deployed DBC (Build\bin\RelWithDebInfo\data\dbc, Spell.dbc
    // SpellVisual field, SpellVisual.dbc precast/cast/impact kits; 2026-12-19).  Which kit looks right on a creature is not confirmed (Nathan's eyes)
    struct FlareDef
    {
        char const* name;
        uint32 kit;             // SpellVisualKit id, 0 none (the client's fade only)
        char const* source;
    };
    constexpr FlareDef ENTRY_FLARES[MWAbilityLink::FLARE_LAST + 1] =
    {
        { "none",         0,     "" },          // index 0: padding, unreachable after the 1-5 clamp (D1229; review N3)
        { "Flash",        267,   "Blink 1953, visual 263's cast kit" },
        { "Shadow step",  10123, "36563, visual 8262's cast kit" },
        { "Mirror",       420,   "Mirror Image 36847 (the creature version), visual 2046's impact kit; the player's 55342 and 58831-58836 have no visual" },
        { "Holy light",   154,   "Holy Light 635, visual 2936's impact kit" },
        { "Arcane burst", 1004,  "Arcane Explosion 1449, visual 965's cast kit" },
    };
    constexpr FlareDef EXIT_FLARES[MWAbilityLink::FLARE_LAST + 1] =
    {
        { "none",         0,     "" },          // index 0: padding, unreachable after the 1-5 clamp (D1229; review N3)
        { "Fade",         0,     "the client's fade only (ExitFadeMs), no kit" },
        { "Flash",        267,   "Blink 1953, visual 263's cast kit" },
        { "Smoke",        404,   "Vanish 1856, visual 255's cast kit" },
        { "Shadow step",  10123, "36563, visual 8262's cast kit" },
        { "Arcane burst", 1004,  "Arcane Explosion 1449, visual 965's cast kit" },
    };

    // D1224's guard hits (Spell.cpp), every player's, since the start
    std::atomic<uint32> AreaGuardHits{0};

    // ------------------------------------------------------------------ settings

    struct SettingDef
    {
        char const* name;       // after "MW.AbilityLink."
        double def;
        double min;
        double max;
        bool isFloat;
        double special;         // a value accepted outside min..max (EntryKitDelayMs 65535), -1 none
        char const* unit;
    };

    SettingDef const SETTINGS[MWAbilityLink::SETTING_COUNT] =
    {
        { "Enable",                         1,      0,      1,       false, -1,    "0 off (every press goes alone, no 0x563/0x564/0x566), 1 on" },
        { "Cooldown",                       10000,  0,      600000,  false, -1,    "ms, the link cooldown after a joint cast went" },
        { "MinFormTime",                    2000,   0,      30000,   false, -1,    "ms, the apparition's shortest life from the press" },
        { "ApparitionEntry",                MWAbilityLink::APPARITION_ENTRY_FIRST, MWAbilityLink::APPARITION_ENTRY_FIRST, MWAbilityLink::APPARITION_ENTRY_LAST, false, -1,
                                            "creature entry (band 160000-160099)" },
        { "Apparition.Mode",                0,      0,      1,       false, -1,    "0 beside the player, 1 over the player (the client draws it)" },
        { "Apparition.Distance",            1.5,    0,      10,      true,  -1,    "yards from the player (beside)" },
        { "Apparition.Angle",               90,     -180,   180,     true,  -1,    "degrees from the player's facing, + = the player's left (beside)" },
        { "Apparition.ScalePct",            100,    50,     150,     false, -1,    "% of the look's own scale (server, seen by all)" },
        { "Apparition.OpacityPct",          80,     0,      100,     false, -1,    "% (client, from 0x566)" },
        { "Apparition.EntryKit",            0,      0,      1000000, false, -1,    "SpellVisualKit id played at the summon instead of the entry flare's (29-L T3), 0 the flare's" },
        { "Apparition.ExitKit",             0,      0,      1000000, false, -1,    "SpellVisualKit id played at the leave instead of the exit flare's (29-L T3), 0 the flare's" },
        { "Apparition.EntryKitDelayMs",     200,    0,      2000,    false, 65535, "ms after the summon the server plays EntryKit; 65535 = the server plays none, 0x566 carries it for the client" },
        { "Apparition.EntryFadeMs",         250,    0,      5000,    false, -1,    "ms (client fade in, from 0x566)" },
        { "Apparition.ExitFadeMs",          400,    0,      5000,    false, -1,    "ms (client fade out; the server despawns after it)" },
        { "Apparition.Linger",              0,      0,      10000,   false, -1,    "ms after max(joint cast end, GCD end)" },
        { "Apparition.ReleaseHoldMs",       4500,   0,      5000,    false, -1,    "ms the apparition stays after the partner's cast (the client leaves on its own watch first; a stock client sees it until about hold + ExitFadeMs)" },
        { "Apparition.FaceTarget",          1,      0,      1,       false, -1,    "0/1: the apparition faces the target" },
        { "Apparition.MirrorWeapons",       1,      0,      1,       false, -1,    "0/1: the apparition shows the weapons of the class whose look it wears" },
        { "Apparition.CastEmoteState",      0,      0,      1000,    false, -1,    "emote state held during the joint cast, 0 off (Lane Two's client draws the pre-cast)" },
        { "Apparition.CastEmote",           0,      0,      1000,    false, -1,    "one-shot emote when the partner goes, 0 off" },
        { "DebugChat",                      0,      0,      1,       false, -1,    "0/1: one chat line per press that goes alone, and per finish" },
    };

    struct SettingStore
    {
        std::atomic<double> values[MWAbilityLink::SETTING_COUNT];
        SettingStore()
        {
            for (uint32 i = 0; i < MWAbilityLink::SETTING_COUNT; ++i)
                values[i].store(SETTINGS[i].def);
        }
    };

    SettingStore& Store()
    {
        static SettingStore store;
        return store;
    }

    std::string FullKey(uint32 index)
    {
        return std::string("MW.AbilityLink.") + SETTINGS[index].name;
    }

    std::string FormatValue(uint32 index, double value)
    {
        if (SETTINGS[index].isFloat)
            return Acore::StringFormat("{}", float(value));
        return Acore::StringFormat("{}", int64(std::llround(value)));
    }

    bool InRange(uint32 index, double value)
    {
        SettingDef const& def = SETTINGS[index];
        if (def.special >= 0 && value == def.special)
            return true;
        return value >= def.min && value <= def.max;
    }

    // ------------------------------------------------------------------ per-player state

    struct LinkState : public DataMap::Base
    {
        // The pending intent (0x561, or .mwlink arm)
        bool intentValid = false;
        bool intentArmed = false;
        uint8 intentCastCount = 0;
        uint32 intentTrigger = 0;
        uint32 intentPartner = 0;
        uint8 intentButton = 0;
        uint64 intentMs = 0;

        // The press decided in OnSpellCalcCastTime; with result 0, the joint cast until the trigger goes, is cancelled or expires
        bool activeValid = false;
        bool activeAnnounced = false;               // OnSpellPrepare ran: 0x564 was sent
        Spell const* activeSpell = nullptr;         // the trigger's Spell, for identity only: never dereferenced
        uint8 activeCastCount = 0;
        uint32 activeTrigger = 0;
        uint32 activePartner = 0;
        uint8 activeButton = 0;
        uint8 activeResult = MWAbilityLink::RESULT_NONE;
        uint32 activeJointMs = 0;
        uint32 activeTriggerMs = 0;                 // the trigger's own cast time at the press (review S3)
        uint64 activePressMs = 0;
        ObjectGuid activeTarget;
        uint32 activeSerial = 0;                    // bumped at every new or ended record: the expiry and start lambdas' key
        // MergedWorlds 29-L C2 (PLAN-29L 2.3): the press's plan (Decide; mode TIMING_NONE when it went alone before the plan), and whether the
        // partner has started (StartPartner: the apparition is summoned there; 29-L C3 picks the target there)
        MWAbilityLink::Timing activeTiming;
        bool activePartnerStarted = false;

        // The link cooldown (not saved, Q11)
        uint64 cooldownUntilMs = 0;
        uint32 cooldownTotalMs = 0;

        // 0x562's token bucket (29-E2b).  A set refused for rate owes the client one 0x563 (echoOwed): it goes out with the next handled set's echo,
        // or from the player's update (m_Events) once a token is back, or with the form-end resend while a game form is on.  Every 0x563 pays it
        uint32 setTokens = SET_BUCKET_TOKENS;
        uint64 setRefillMs = 0;                     // the time the tokens were last counted up to (whole SET_REFILL_MS steps)
        bool echoOwed = false;
        bool echoEventPending = false;              // one m_Events lambda at most
        uint8 lastResult = MWAbilityLink::RESULT_NONE;
        uint32 lastTrigger = 0;
        uint32 lastPartner = 0;
        std::string lastWhy;

        // The apparition
        ObjectGuid apparitionGuid;
        uint32 apparitionGeneration = 0;            // bumped at each summon, re-use and removal; informative (the lambdas key on the guid or a token)
        uint64 apparitionPressMs = 0;
        MWAbilityLink::ApparitionValues apparitionValues;   // 29-L T2: the values it was summoned with (mode, flares, scale, opacity)
        float apparitionLookScale = 1.0f;           // 29-L T2: the look's own scale (DressApparition), times apparitionValues.scalePct
        bool apparitionMelee = false;               // 29-L T3: placed beside apparitionPlaceTarget (a melee partner), not beside the player
        ObjectGuid apparitionPlaceTarget;
        uint32 apparitionShown = 0;
        uint32 apparitionTrigger = 0;
        uint32 apparitionJointMs = 0;
        // 29-E2c: the look it wears: the world and class slot that own the shown spell, and whether that world's handler gave the display
        uint8 apparitionWorld = MW_CLASS_WORLD_NONE;
        uint8 apparitionClassSlot = LOOK_WORN_ITEMS;
        bool apparitionLookFromHandler = false;
        uint32 apparitionDisplay = 0;
        uint32 apparitionDressSerial = 0;           // bumped at each dress: the delayed re-dress push's key (review S2)
        // Review N10: the apparition that left (kind 2 sent, despawned ExitFadeMs later) is still answered for its fade.  If a new one is summoned
        // within those 400 ms, the leaving one is answered with the new look; its display differs, so the client drops it (harmless)
        ObjectGuid leavingGuid;
        bool leavePending = false;
        uint32 leaveToken = 0;
        uint64 leaveAtMs = 0;

        bool castingPartner = false;                // inside the nested partner CastSpell (a belt: PlayerCaster already skips the triggered partner)

        // 29-L T2: the character's mw_character_apparition row (login query 69, 0x565 save); settingsRow false: the world settings at each use (Q7)
        bool settingsRow = false;
        MWAbilityLink::ApparitionValues settings;
        uint32 saveTokens = SET_BUCKET_TOKENS;      // 0x565 save's own token bucket, the 0x562 numbers (Q4)
        uint64 saveRefillMs = 0;
        uint64 lastPreviewMs = 0;                   // the last accepted 0x565 preview (0: none), once per SETTINGS_PREVIEW_RATE_MS
    };

    uint64 NowMs()
    {
        return uint64(GameTime::GetGameTimeMS().count());
    }

    // MergedWorlds Meta Progression (30-M3b-core, read site 50; AbilityLinkCooldownSec): the link cooldown a joint cast starts, MW.AbilityLink.Cooldown
    // plus the player's total in seconds (a negative total shortens it: Identity Sync -1 s each, Identity Symbiosis -6 s), never below 0.  Every form
    // (the Ability Link is the core's)
    uint32 GetLinkCooldownMs(Player const* player)
    {
        int64 cooldown = MWAbilityLink::GetInt(MWAbilityLink::SETTING_COOLDOWN);
        if (float const metaBonus = player->GetMetaBonus(MW_META_STAT_ABILITY_LINK_COOLDOWN_SEC))
            cooldown += int64(std::lround(double(metaBonus) * 1000.0));
        return uint32(std::max<int64>(cooldown, 0));
    }

    LinkState* FindState(Player const* player)
    {
        return player->CustomData.Get<LinkState>(STATE_KEY);
    }

    LinkState* GetState(Player* player)
    {
        return player->CustomData.GetDefault<LinkState>(STATE_KEY);
    }

    // 29-L T2: the row's values, or the world settings now (no row: mode, scale and opacity from MW.AbilityLink.Apparition.*, flares 1/1)
    MWAbilityLink::ApparitionValues CurrentValues(LinkState const* st)
    {
        if (st && st->settingsRow)
            return st->settings;
        MWAbilityLink::ApparitionValues values;
        values.mode = uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_MODE));
        values.scalePct = uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_SCALE_PCT));
        values.opacityPct = uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_OPACITY_PCT));
        return values;
    }

    // 29-L T3: the kits of the summoned values' flares; the world keys Apparition.EntryKit / ExitKit win when not 0 (Q7: the rig's override)
    uint32 EntryKit(LinkState const* st)
    {
        if (uint32 const kit = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_KIT)))
            return kit;
        return ENTRY_FLARES[std::clamp<uint8>(st->apparitionValues.entryFlare, MWAbilityLink::FLARE_FIRST, MWAbilityLink::FLARE_LAST)].kit;
    }

    uint32 ExitKit(LinkState const* st)
    {
        if (uint32 const kit = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_KIT)))
            return kit;
        return EXIT_FLARES[std::clamp<uint8>(st->apparitionValues.exitFlare, MWAbilityLink::FLARE_FIRST, MWAbilityLink::FLARE_LAST)].kit;
    }

    // 29-L T3 (D1227, Q8): does this partner fight in melee
    bool IsMeleePlacement(uint32 spellId)
    {
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info)
            return false;
        if (info->DmgClass == SPELL_DAMAGE_CLASS_MELEE)
            return true;
        // Lane Core (29-L departure 5): a stock melee range row counts whatever its max is
        if (info->RangeEntry && (info->RangeEntry->Flags & SPELL_RANGE_MELEE))
            return true;
        float const range = info->GetMaxRange(false);
        return range > 0.0f && range <= MELEE_RANGE_YD;
    }

    // 29-L T3 (D1227, Q8 with Lane Core's correction): beside the target on the player's side, at its combat reach + 1 yd, 45 degrees off the
    // target-to-player line (the angle from the target toward the player, never a fixed one).  Lane Core (departure 4): the point comes from
    // MovePositionToFirstCollision from the target, which stops at the first vmap or object collision and puts it on the ground, so it is never
    // inside geometry or under the floor; then the sight check (from the target and from the player) and the height check, and a spot the
    // collision left on the target is refused too.  False: beside the player as before.  Threads (review N1, Lane RO's check): the cast path and
    // the 0x565 preview (a THREADSAFE opcode) run on the player's map thread, and 0x565 out of a map is refused; only .mwlink preview (chat) runs
    // on the world thread, while no map updates (World::UpdateSessions before sMapMgr->Update)
    bool MeleeSpot(Player* player, Unit* target, Position& pos)
    {
        if (!target->IsInWorld() || !target->IsAlive() || target->GetMap() != player->GetMap())
            return false;
        pos = target->GetPosition();
        // MovePositionToFirstCollision adds the target's orientation to the angle: the relative angle to the player + 45 degrees
        target->MovePositionToFirstCollision(pos, target->GetCombatReach() + MELEE_SPOT_EXTRA_YD, target->GetRelativeAngle(player) + float(M_PI) / 4.0f);
        if (target->GetExactDist2d(pos.GetPositionX(), pos.GetPositionY()) < MELEE_SPOT_MIN_YD ||
            std::fabs(pos.GetPositionZ() - target->GetPositionZ()) > MELEE_SPOT_MAX_DZ ||
            !target->IsWithinLOS(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ()) ||
            !player->IsWithinLOS(pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ()))
        {
            LOG_DEBUG(LOG_NAME, "Apparition of {}: the melee spot beside {} ({:.2f} {:.2f} {:.2f}) is out of sight or off the floor: beside the player",
                player->GetName(), target->GetGUID().ToString(), pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ());
            return false;
        }
        pos.SetOrientation(pos.GetAngle(target));
        return true;
    }

    Player* PlayerCaster(Spell* spell)
    {
        if (!spell || spell->IsTriggered())
            return nullptr;
        WorldObject* caster = spell->GetCaster();
        return caster ? caster->ToPlayer() : nullptr;
    }

    std::string SpellLabel(uint32 spellId)
    {
        if (!spellId)
            return "0";
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        char const* name = info ? info->SpellName[0] : nullptr;
        return Acore::StringFormat("{} '{}'", spellId, name ? name : "?");
    }

    void DebugChat(Player* player, std::string const& text)
    {
        if (MWAbilityLink::GetInt(MWAbilityLink::SETTING_DEBUG_CHAT) && player->GetSession())
            ChatHandler(player->GetSession()).SendSysMessage("[Ability Link] " + text);
    }

    uint32 CurrentPower(Player const* player, Powers power)
    {
        if (power == POWER_HEALTH)
            return player->GetHealth();
        if (uint32(power) >= MAX_POWERS)
            return 0;
        return player->GetPower(power);
    }

    // Range and sight of the partner from the player (spec 3.4 step 5): the partner's own range with the player's range spell mods and the MW range
    // hooks (SpellInfo::GetMaxRange), checked as Spell::CheckRange checks a ranged spell (combat reach), plus the minimum range and line of sight
    bool InPartnerRange(Player* player, Unit* target, SpellInfo const* partner, std::string& why)
    {
        float const maxRange = partner->GetMaxRange(false, player);
        if (maxRange > 0.0f && !player->IsWithinCombatRange(target, maxRange))
        {
            why = Acore::StringFormat("the target is out of the partner's range ({:.1f} yd)", maxRange);
            return false;
        }
        float const minRange = partner->GetMinRange(false);
        if (minRange > 0.0f && player->IsWithinCombatRange(target, minRange))
        {
            why = Acore::StringFormat("the target is inside the partner's minimum range ({:.1f} yd)", minRange);
            return false;
        }
        if (!player->IsWithinLOSInMap(target))
        {
            why = "the target is not in sight";
            return false;
        }
        return true;
    }

    // MergedWorlds 29-L C2: a power's name in the cost texts ("not enough mana for the link")
    std::string PowerLabel(uint32 power)
    {
        if (power == uint32(POWER_HEALTH))
            return "health";
        switch (power)
        {
            case POWER_MANA:        return "mana";
            case POWER_RAGE:        return "rage";
            case POWER_FOCUS:       return "focus";
            case POWER_ENERGY:      return "energy";
            case POWER_RUNIC_POWER: return "runic power";
            default:                return Acore::StringFormat("power {}", int32(power));
        }
    }

    // Spec 3.4 step 6: cost(T) + cost(P) where both pay the same power, else each its own.  triggerPaid: at the finish T's cost is already taken
    // (Spell.cpp TakePower before OnSpellCast), so only P's is checked.  P's cost has no Spell, so the OnSpellCalcPowerCost hook is not run for it
    // (only mod-cityofheroes overrides it; no 29-E1 pair is a City of Heroes power).  MergedWorlds 29-L C2 (PLAN-29L 2.3, Q-R4): the costs are
    // the press's plan (Decide: the trigger's from its own Spell, the partner's from CalcPowerCost), and a blended pair's surcharge rides on the
    // shared power: cT + cP + surcharge at the press, cP + surcharge at the finish
    bool HasCosts(Player* player, MWAbilityLink::Timing const& timing, bool triggerPaid, std::string& why)
    {
        Powers const partnerPower = Powers(timing.partnerPower);
        uint32 const partnerNeed = timing.partnerCost + timing.surcharge;
        if (!triggerPaid)
        {
            Powers const triggerPower = Powers(timing.triggerPower);
            if (triggerPower == partnerPower)
            {
                uint32 const have = CurrentPower(player, partnerPower);
                if (have < timing.triggerCost + partnerNeed)
                {
                    if (timing.surcharge && have >= timing.triggerCost + timing.partnerCost)
                        why = Acore::StringFormat("not enough {} for the link ({} + {} + surcharge {}, have {})", PowerLabel(timing.partnerPower),
                            timing.triggerCost, timing.partnerCost, timing.surcharge, have);
                    else
                        why = Acore::StringFormat("not enough for both costs ({} + {}{} of power {}, have {})", timing.triggerCost, timing.partnerCost,
                            timing.surcharge ? Acore::StringFormat(" + surcharge {}", timing.surcharge) : std::string(), int32(timing.partnerPower), have);
                    return false;
                }
                return true;
            }
            if (CurrentPower(player, triggerPower) < timing.triggerCost)
            {
                why = Acore::StringFormat("not enough for the trigger's cost ({} of power {})", timing.triggerCost, int32(timing.triggerPower));
                return false;
            }
        }
        if (CurrentPower(player, partnerPower) < partnerNeed)
        {
            if (timing.surcharge && CurrentPower(player, partnerPower) >= timing.partnerCost)
                why = Acore::StringFormat("not enough {} for the link ({} + surcharge {}, have {})", PowerLabel(timing.partnerPower), timing.partnerCost,
                    timing.surcharge, CurrentPower(player, partnerPower));
            else
                why = Acore::StringFormat("not enough for the partner's cost ({} of power {}, have {})", timing.partnerCost, int32(timing.partnerPower),
                    CurrentPower(player, partnerPower));
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------ packets

    void SendApparition(Player* player, LinkState const* st, uint8 kind, ObjectGuid apparition, uint32 shownSpell, uint32 trigger, uint32 jointMs,
        uint32 shownMs)
    {
        if (!MWAbilityLink::IsEnabled())
            return;

        int32 const entryKitDelay = MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_KIT_DELAY_MS);
        // PLAN.md contract 5: the entry kit rides in 0x566 only when the server plays none (EntryKitDelayMs = 65535), never both
        uint32 const entryKitForClient = entryKitDelay == MWAbilityLink::ENTRY_KIT_DELAY_CLIENT ? EntryKit(st) : 0;    // 29-L T3: the flare's

        // 39 bytes through the joint-kind byte, 53 with the 29-E1 tail (PLAN.md contract 8)
        WorldPacket data(SMSG_MW_APPARITION, 53);
        data << uint8(1);                                                           // version
        data << uint8(kind);                                                        // 1 appear, 2 leave, 3 partner cast now
        data << uint64(player->GetGUID().GetRawValue());                            // owner
        data << uint64(apparition.GetRawValue());                                   // apparition
        data << uint8(st->apparitionValues.mode);                                   // mode (as summoned; 29-L T2: the row, the world's or a preview's)
        data << uint8(st->apparitionValues.opacityPct);                             // opacity % (as summoned)
        data << uint8(st->apparitionValues.entryFlare);                             // entry flare 1-5 (as summoned)
        data << uint8(st->apparitionValues.exitFlare);                              // exit flare 1-5 (as summoned)
        data << uint32(shownSpell);
        data << uint32(trigger);
        data << uint32(jointMs);
        data << uint32(shownMs);
        data << uint8(0);                                                           // joint kind (Revision 1; 0 = a cast pair)
        data << uint16(MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_FADE_MS));
        data << uint16(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS));
        data << uint16(st->apparitionValues.scalePct * 10);                         // scale x 1000 of the player's scale (informative; as summoned)
        data << uint32(entryKitForClient);
        data << uint32(ExitKit(st));                                                // informative: the server plays it (29-L T3: the flare's)
        if (data.size() != 53)
            LOG_ERROR(LOG_NAME, "SMSG_MW_APPARITION built with {} bytes, not 53", data.size());
        player->SendMessageToSet(&data, true);
    }

    // ------------------------------------------------------------------ the apparition

    Creature* FindApparition(Player* player, LinkState const* st)
    {
        if (st->apparitionGuid.IsEmpty() || !player->IsInWorld() || !player->FindMap())
            return nullptr;
        Creature* creature = ObjectAccessor::GetCreature(*player, st->apparitionGuid);
        if (!creature || !creature->IsInWorld())
            return nullptr;
        return creature;
    }

    void RefreshBackstop(Player* player, LinkState const* st, uint64 lifeLeftMs)
    {
        if (Creature* creature = FindApparition(player, st))
            if (TempSummon* summon = creature->ToTempSummon())
                summon->SetTimer(uint32(std::min<uint64>(lifeLeftMs, 600000)) + uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS)) +
                    BACKSTOP_EXTRA_MS);
    }

    void Leave(Player* player, LinkState* st, char const* reason)
    {
        ObjectGuid const guid = st->apparitionGuid;
        Creature* creature = FindApparition(player, st);
        if (!guid.IsEmpty())
            SendApparition(player, st, MWAbilityLink::APPARITION_LEAVE, guid, st->apparitionShown, st->apparitionTrigger, st->apparitionJointMs, 0);
        if (creature)
        {
            creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
            if (uint32 kit = ExitKit(st))                   // 29-L T3: the exit flare's kit (X1 Fade: none)
                creature->SendPlaySpellVisual(kit);
            creature->DespawnOrUnsummon(Milliseconds(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS)));
        }
        LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) leaves: {}{}", guid.ToString(), player->GetName(), player->GetGUID().GetCounter(), reason,
            creature ? "" : " (not found on the map)");
        st->leavingGuid = creature ? guid : ObjectGuid::Empty;
        st->apparitionGuid.Clear();
        ++st->apparitionGeneration;
        st->leavePending = false;
        ++st->leaveToken;
    }

    void LeaveTick(Player* player, uint32 token);

    void AddLeaveEvent(Player* player, uint32 token, uint64 delayMs)
    {
        player->m_Events.AddEventAtOffset([player, token]() { LeaveTick(player, token); }, Milliseconds(std::max<uint64>(delayMs, 1)));
    }

    void LeaveTick(Player* player, uint32 token)
    {
        if (!player->IsInWorld() || !player->FindMap())
            return;
        LinkState* st = FindState(player);
        if (!st || !st->leavePending || token != st->leaveToken)
            return;
        uint64 const now = NowMs();
        // The joint cast is still running (a pushback can carry it past the projected end): wait for its end.  MergedWorlds 29-L C2: only once its
        // partner has started; before that the apparition up is the last press's, and it leaves on its own time (the start re-uses it if still up)
        if (st->activeValid && st->activeAnnounced && st->activeResult == MWAbilityLink::RESULT_LINKED && st->activePartnerStarted)
        {
            RefreshBackstop(player, st, EXPIRY_RECHECK_MS * 4);
            AddLeaveEvent(player, token, EXPIRY_RECHECK_MS);
            return;
        }
        if (now < st->leaveAtMs)
        {
            AddLeaveEvent(player, token, st->leaveAtMs - now);
            return;
        }
        Leave(player, st, "its time is up");
    }

    // The apparition leaves at leaveAtMs (or later while a joint cast runs).  Moving it later needs no new event: the pending one re-adds itself
    void ScheduleLeave(Player* player, LinkState* st, uint64 leaveAtMs)
    {
        if (st->apparitionGuid.IsEmpty())
            return;
        uint64 const now = NowMs();
        leaveAtMs = std::max(leaveAtMs, now);
        bool const earlier = !st->leavePending || leaveAtMs < st->leaveAtMs;
        st->leaveAtMs = leaveAtMs;
        RefreshBackstop(player, st, leaveAtMs - now);
        if (earlier)
        {
            st->leavePending = true;
            AddLeaveEvent(player, ++st->leaveToken, leaveAtMs - now);
        }
    }

    // 29-E2c (PLAN.md 2.1, Q7): the world and class slot whose look the apparition wears: the first seated class (Primary, Secondary, Bonus) that
    // owns the shown spell, the same walk as MWAbilityLink::GetOwnerWorld; a preview (shownSpell 0) shows the Primary's.  None: no world, and the
    // worn items
    void GetLookOwner(Player const* player, uint32 shownSpell, uint8& world, uint8& classSlot)
    {
        world = MW_CLASS_WORLD_NONE;
        classSlot = LOOK_WORN_ITEMS;
        MWActiveClass const* slots[MAX_MW_CLASS_SLOTS] = { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() };
        for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
        {
            MWActiveClass const* active = slots[slot];
            if (!active->IsSet())
                continue;
            if (shownSpell ? sMWClassMgr->ClassOwnsSpell(active->cls, shownSpell) : slot == MW_CLASS_SLOT_PRIMARY)
            {
                world = active->cls.world;
                classSlot = slot;
                return;
            }
        }
    }

    // Review M1: the character's own WoW model, from ChrRaces for its REAL race and native gender, as Player::InitDisplayIds derives it.  Never
    // the live UNIT_FIELD_NATIVEDISPLAYID: mod-cityofheroes (the hero body, also out of a form) and mod-cfbg (a fake race's morph) write it.
    // The live field only when ChrRaces has no model
    uint32 GetWoWLookDisplay(Player const* player)
    {
        ChrRacesEntry const* race = sChrRacesStore.LookupEntry(player->getRace(true));
        uint32 const display = race ? (player->GetNativeGender() == GENDER_FEMALE ? race->model_f : race->model_m) : 0;
        return display ? display : player->GetNativeDisplayId();
    }

    // 29-E2c: the look as plain field writes, safe before AddToMap (PLAN.md 2.1, 2.2 S1; no clone aura 45204 any more).  The partner world's
    // handler gives the display (MWClassWorldHandler::ApparitionDisplay, never asked for Azeroth, review R1); otherwise the character's own WoW
    // model (GetWoWLookDisplay).  The scale is the look's, times ScalePct.
    // Review S3: the look is decided once, here, on the map thread: the handler's look is taken only when it ALSO builds the mirror data now
    // (asked once with a scratch packet, the creature already holding its guid and the handler's display); otherwise the whole WoW look, display
    // and bytes, never a mix.
    // Review N4: field writes, not Creature::SetDisplayId, on purpose: no gender byte from the model info (the client takes the gender from the
    // mirror data), no OnDisplayIdChange (mod-everquest's works on players only), and the scale is set right after
    void DressApparition(Player* player, Creature* creature, LinkState* st, uint8 world, uint8 classSlot)
    {
        uint32 display = 0;
        float scale = 1.0f;
        bool fromHandler = false;
        if (world != MW_CLASS_WORLD_NONE && world != MW_WORLD_AZEROTH)
        {
            if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(world))
            {
                if (handler->ApparitionDisplay(player, classSlot, display, scale))
                {
                    if (display && sCreatureDisplayInfoStore.LookupEntry(display) && scale > 0.0f)
                    {
                        creature->SetUInt32Value(UNIT_FIELD_DISPLAYID, display);
                        WorldPacket probe(SMSG_MIRRORIMAGE_DATA, 68);
                        if (handler->BuildApparitionMirrorData(player, creature, classSlot, probe))
                            fromHandler = true;
                        else
                            LOG_DEBUG(LOG_NAME, "Apparition {} of {}: world {} ({}) gave display {} but no mirror data: the whole WoW look instead",
                                creature->GetGUID().ToString(), player->GetName(), uint32(world), handler->GetName(), display);
                    }
                    else
                        LOG_DEBUG(LOG_NAME, "Apparition of {}: world {} ({}) gave display {} scale {}, not a usable display: the WoW look instead",
                            player->GetName(), uint32(world), handler->GetName(), display, scale);
                }
            }
        }
        if (!fromHandler)
        {
            display = GetWoWLookDisplay(player);
            scale = 1.0f;
        }

        creature->SetUInt32Value(UNIT_FIELD_DISPLAYID, display);
        creature->SetNativeDisplayId(display);
        creature->SetUnitFlag2(UNIT_FLAG2_MIRROR_IMAGE);     // every client asks for SMSG_MIRRORIMAGE_DATA (BuildApparitionMirrorData answers)
        // 29-L T2: times the summoned values' scale % (SummonOrReuse sets apparitionValues before the dress)
        creature->SetObjectScale(scale * float(st->apparitionValues.scalePct) / 100.0f);
        st->apparitionLookScale = scale;

        // The weapons: the class's own (spec D1226), as virtual items
        for (uint8 slot = 0; slot < 3; ++slot)
        {
            uint32 entry = 0;
            if (MWAbilityLink::GetInt(MWAbilityLink::SETTING_MIRROR_WEAPONS))
                if (Item const* item = player->GetClassLookItem(classSlot, uint8(EQUIPMENT_SLOT_MAINHAND + slot)))
                    entry = item->GetEntry();
            creature->SetVirtualItem(slot, entry);
        }

        st->apparitionWorld = world;
        st->apparitionClassSlot = classSlot;
        st->apparitionLookFromHandler = fromHandler;
        st->apparitionDisplay = display;
        ++st->apparitionDressSerial;
    }

    // Not targetable, never in combat (the template has the same flags; set again in case the row was edited), then the look.  Field and flag
    // writes only: it runs before AddToMap (nothing here sends a packet, moves, or needs the map)
    void SetupApparition(Player* player, TempSummon* summon, LinkState* st, uint8 world, uint8 classSlot)
    {
        summon->SetReactState(REACT_PASSIVE);
        summon->SetFaction(APPARITION_FACTION);
        summon->SetImmuneToAll(true);
        summon->SetUnitFlag(UnitFlags(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_PACIFIED));
        summon->SetUInt32Value(UNIT_NPC_EMOTESTATE, uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_CAST_EMOTE_STATE)));
        DressApparition(player, summon, st, world, classSlot);
    }

    // Review R3 (PLAN.md 2.2 S1): Map::SummonCreature (Object.cpp:2248-2357, which points back here) with WorldObject::SummonCreature's type (Object.cpp:2455-2467), copied
    // so the apparition is dressed BEFORE AddToMap.  AddToMap sends the create to every client in view at once (Map.cpp:351,
    // TempSummon::UpdateObjectVisibilityOnCreate), so whatever is set after it reaches them as a second update and a model swap (PLAN.md 1.3
    // step 3).  The copy keeps only the branch the apparition takes (no SummonPropertiesEntry: UNIT_MASK_SUMMON, no vehicle, no spell); every
    // mirrored statement names its source line.  Re-check it when Map::SummonCreature changes
    TempSummon* SummonApparition(Player* player, LinkState* st, uint32 entry, Position const& pos, uint32 duration, uint8 world, uint8 classSlot)
    {
        Map* map = player->GetMap();
        // Object.cpp:2299-2301: phase = summoner->GetPhaseMask()
        uint32 const phase = player->GetPhaseMask();
        // Object.cpp:2306-2307: case UNIT_MASK_SUMMON: new TempSummon(properties, summoner->GetGUID()); properties is null (Object.cpp:2459)
        TempSummon* summon = new TempSummon(nullptr, player->GetGUID());
        // Object.cpp:2325: EnsureGridLoaded(Cell(x, y)), private to Map; Map::LoadGrid(x, y) is its public wrapper (Map.cpp:217-220)
        map->LoadGrid(pos.GetPositionX(), pos.GetPositionY());
        // Object.cpp:2326-2330: Create(GenerateLowGuid<HighGuid::Unit>(), map, phase, entry, vehId 0, x, y, z, o), delete on failure.  The
        // orientation is the create position's (it already faces the target, S2)
        if (!summon->Create(map->GenerateLowGuid<HighGuid::Unit>(), map, phase, entry, 0, pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ(),
            pos.GetOrientation()))
        {
            delete summon;
            return nullptr;
        }
        // Object.cpp:2332: UNIT_CREATED_BY_SPELL = spellId (0: WorldObject::SummonCreature passes none, Object.cpp:2459)
        summon->SetUInt32Value(UNIT_CREATED_BY_SPELL, 0);
        // Object.cpp:2334
        summon->SetHomePosition(pos);
        // Object.cpp:2336
        summon->InitStats(duration);
        // Object.cpp:2338 (visibleBySummonerOnly false, WorldObject::SummonCreature's default)
        summon->SetVisibleBySummonerOnly(false);
        // Object.cpp:2461: WorldObject::SummonCreature sets the type after the add; a plain field, set before it here
        summon->SetTempSummonType(TEMPSUMMON_TIMED_DESPAWN);

        // Not in the stock code: the dress, before the add (order InitStats -> SetupApparition -> AddToMap -> InitSummon, review R3)
        SetupApparition(player, summon, st, world, classSlot);

        // Object.cpp:2340-2342: the transport test, with the player as the summoner
        bool const summonerHasTransport = player->GetTransport() != nullptr;
        bool const summonerIsVehicle = player->IsVehicle();
        bool const checkTransport = summon->GetOwnerGUID().IsPlayer() || (summonerHasTransport && !summonerIsVehicle);
        // Object.cpp:2343-2347
        if (!map->AddToMap(summon->ToCreature(), checkTransport))
        {
            delete summon;
            return nullptr;
        }
        // Object.cpp:2349
        summon->InitSummon();
        // Object.cpp:2351-2354: MoveInLineOfSight for nearby players and creatures
        Acore::AIRelocationNotifier notifier(*summon, true);
        Cell::VisitObjects(summon, notifier, map->GetVisibilityRange());
        return summon;
    }

    // 29-E2c: SMSG_MIRRORIMAGE_DATA for a live apparition.  The partner world's handler builds it when it gave the display; otherwise the WoW look
    // (the stock handler's layout, SpellHandler.cpp, with the character's native race and gender and the class's own items)
    void BuildMirrorData(Player* player, Creature const* apparition, LinkState const* st, WorldPacket& data)
    {
        data.Initialize(SMSG_MIRRORIMAGE_DATA, 68);
        if (st->apparitionLookFromHandler && st->apparitionWorld != MW_CLASS_WORLD_NONE)
        {
            if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(st->apparitionWorld))
            {
                if (handler->BuildApparitionMirrorData(player, apparition, st->apparitionClassSlot, data))
                    return;
                // A false may leave part of a body: start again
                data.Initialize(SMSG_MIRRORIMAGE_DATA, 68);
                LOG_DEBUG(LOG_NAME, "Apparition {} of {}: world {} ({}) gave mirror data at the dress but not now: the WoW bytes with its display {}",
                    apparition->GetGUID().ToString(), player->GetName(), uint32(st->apparitionWorld), handler->GetName(), apparition->GetDisplayId());
            }
        }

        data << apparition->GetGUID();
        data << uint32(apparition->GetDisplayId());                // the field the client compares (it drops data for another display)
        data << uint8(player->getRace(true));                      // the character's own race, not a form's
        data << uint8(player->GetNativeGender());
        data << uint8(player->getClass());
        data << uint8(player->GetByteValue(PLAYER_BYTES, 0));      // skin
        data << uint8(player->GetByteValue(PLAYER_BYTES, 1));      // face
        data << uint8(player->GetByteValue(PLAYER_BYTES, 2));      // hair
        data << uint8(player->GetByteValue(PLAYER_BYTES, 3));      // hair color
        data << uint8(player->GetByteValue(PLAYER_BYTES_2, 0));    // facial hair
        data << uint32(player->GetGuildId());

        // The stock handler's 11 slots, in its order; the items the class shows (hide-helm and hide-cloak inside GetClassLookItem)
        static uint8 const itemSlots[] =
        {
            EQUIPMENT_SLOT_HEAD, EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_BODY, EQUIPMENT_SLOT_CHEST, EQUIPMENT_SLOT_WAIST, EQUIPMENT_SLOT_LEGS,
            EQUIPMENT_SLOT_FEET, EQUIPMENT_SLOT_WRISTS, EQUIPMENT_SLOT_HANDS, EQUIPMENT_SLOT_BACK, EQUIPMENT_SLOT_TABARD
        };
        for (uint8 slot : itemSlots)
        {
            uint32 displayInfoId = 0;
            if (Item const* item = player->GetClassLookItem(st->apparitionClassSlot, slot))
            {
                displayInfoId = item->GetTemplate()->DisplayInfoID;
                sScriptMgr->OnGlobalMirrorImageDisplayItem(item, displayInfoId);
            }
            data << uint32(displayInfoId);
        }
    }

    // S3: the data once to the set right after the create (a client whose model is not loaded yet drops it and asks itself: only a head start)
    void PushMirrorData(Player* player, Creature* creature, LinkState const* st)
    {
        WorldPacket data;
        BuildMirrorData(player, creature, st, data);
        creature->SendMessageToSet(&data, false);
    }

    // Review S2: after a re-dress of a creature already in the world, the new UNIT_FIELD_DISPLAYID reaches the clients only with the map's
    // SendObjectUpdates at the end of this Map::Update (sessions, players' m_Events, creatures, then the send); data sent before it names a display
    // the client does not show yet, and is dropped.  So the push waits for the player's update to run twice: the first fire re-arms, the second
    // runs in the next Map::Update, after that send.  Keyed on the guid and the dress serial: a newer dress or another apparition cancels it
    void PushMirrorDataLater(Player* player, LinkState const* st, ObjectGuid guid, bool rearm)
    {
        uint32 const serial = st->apparitionDressSerial;
        player->m_Events.AddEventAtOffset([player, guid, serial, rearm]()
        {
            if (!player->IsInWorld() || !player->FindMap())
                return;
            LinkState const* state = FindState(player);
            if (!state || state->apparitionGuid != guid || state->apparitionDressSerial != serial)
                return;
            if (rearm)
            {
                PushMirrorDataLater(player, state, guid, false);
                return;
            }
            if (Creature* creature = ObjectAccessor::GetCreature(*player, guid))
                PushMirrorData(player, creature, state);
        }, Milliseconds(1));
    }

    void PlaceApparition(Player* player, LinkState const* st, Creature* creature)
    {
        creature->GetMotionMaster()->Clear();
        if (st->apparitionValues.mode == 1)                 // 29-L T2: the summoned values' mode
            creature->GetMotionMaster()->MoveFollow(player, 0.0f, 0.0f);
        else
            creature->GetMotionMaster()->MoveFollow(player, MWAbilityLink::GetFloat(MWAbilityLink::SETTING_DISTANCE),
                MWAbilityLink::GetFloat(MWAbilityLink::SETTING_ANGLE) * float(M_PI) / 180.0f);
    }

    // Summons the apparition, or re-uses the one still up (no second entry kit), and sends 0x566 kind 1.  lifeMs: the projected life, for the backstop.
    // 29-E2c S2: for a press (shownSpell set) it faces the target and does not follow yet: the follow starts only when the press ends without a
    // release (FinishActive, or OnCast before kind 3); after kind 3 it stands still until it leaves (rig defect D1).  A preview keeps 29-E1's
    // order (follow, then face).  29-L T2: values are the ones it shows (mode, flares, scale, opacity): the row or the world's for a press, the
    // packet's for a 0x565 preview; kept in apparitionValues for its life.  29-L T3: placeSpell decides the placement (the partner for a press;
    // .mwlink preview's spell, else 0): a melee one in beside mode with a live unit target stands beside the target (MeleeSpot), facing it, and does
    // not follow while the press runs.  Contract with 29-L C3: target stays the last parameter (null: Place/Self/Around, beside the player)
    Creature* SummonOrReuse(Player* player, LinkState* st, uint32 shownSpell, uint32 trigger, uint32 jointMs, uint32 shownMs, uint64 lifeMs,
        MWAbilityLink::ApparitionValues const& values, uint32 placeSpell, Unit* target)
    {
        uint32 const entry = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_APPARITION_ENTRY));
        if (!sObjectMgr->GetCreatureTemplate(entry))
        {
            LOG_ERROR(LOG_NAME, "Apparition entry {} has no creature_template row (world SQL of 29-E1 not applied?): no apparition", entry);
            return nullptr;
        }
        if (!player->IsInWorld() || !player->FindMap())
            return nullptr;

        uint8 world = MW_CLASS_WORLD_NONE;
        uint8 classSlot = LOOK_WORN_ITEMS;
        GetLookOwner(player, shownSpell, world, classSlot);
        bool const faceTarget = target && target != player && MWAbilityLink::GetInt(MWAbilityLink::SETTING_FACE_TARGET);

        uint32 const backstop = uint32(std::min<uint64>(lifeMs, 600000)) + uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS)) +
            BACKSTOP_EXTRA_MS;
        Creature* creature = FindApparition(player, st);
        bool fresh = false;
        bool redressed = false;
        uint8 const oldScalePct = st->apparitionValues.scalePct;
        st->apparitionValues = values;                      // 29-L T2: before the dress, which reads the scale

        // 29-L T3 (D1227): the melee spot
        Position meleePos;
        bool const melee = values.mode == 0 && target && target != player && IsMeleePlacement(placeSpell) && MeleeSpot(player, target, meleePos);
        st->apparitionMelee = melee;
        st->apparitionPlaceTarget = melee ? target->GetGUID() : ObjectGuid::Empty;

        if (!creature)
        {
            uint8 const mode = values.mode;
            Position pos = melee ? meleePos : mode == 1 ? player->GetPosition() : player->GetNearPosition(
                MWAbilityLink::GetFloat(MWAbilityLink::SETTING_DISTANCE), MWAbilityLink::GetFloat(MWAbilityLink::SETTING_ANGLE) * float(M_PI) / 180.0f);
            // S2: the create position already faces the target (no facing spline after the add); the melee spot always does
            if (!melee)
                pos.SetOrientation(faceTarget ? pos.GetAngle(target) : player->GetOrientation());
            TempSummon* summon = SummonApparition(player, st, entry, pos, backstop, world, classSlot);
            if (!summon)
            {
                LOG_ERROR(LOG_NAME, "Apparition entry {} for {} ({}): the summon failed", entry, player->GetName(), player->GetGUID().GetCounter());
                return nullptr;
            }
            creature = summon;
            fresh = true;
            st->apparitionGuid = summon->GetGUID();
            st->leavePending = false;
            ++st->leaveToken;
            PushMirrorData(player, creature, st);
        }
        else
        {
            if (TempSummon* summon = creature->ToTempSummon())
                summon->SetTimer(backstop);
            // Review R4: a re-used apparition's leave starts over; the caller schedules the new one (the pending lambda's token no longer matches)
            st->leavePending = false;
            st->leaveAtMs = 0;
            ++st->leaveToken;
            // PLAN.md 2.1: re-dressed when the shown world or class slot changed
            if (world != st->apparitionWorld || classSlot != st->apparitionClassSlot)
            {
                DressApparition(player, creature, st, world, classSlot);
                PushMirrorDataLater(player, st, creature->GetGUID(), true);
                redressed = true;
            }
            // 29-L T2: a re-used apparition takes the new values' scale (the dress sets it only when the look changes)
            else if (oldScalePct != values.scalePct)
                creature->SetObjectScale(st->apparitionLookScale * float(values.scalePct) / 100.0f);
        }

        ++st->apparitionGeneration;
        st->apparitionPressMs = NowMs();
        st->apparitionShown = shownSpell;
        st->apparitionTrigger = trigger;
        st->apparitionJointMs = jointMs;

        if (melee)
        {
            // 29-L T3: at the melee spot, no follow (a preview too).  A fresh one was created there; a re-used one walks there, ending faced to the target
            creature->GetMotionMaster()->Clear();
            if (!fresh)
                creature->GetMotionMaster()->MovePoint(0, meleePos.GetPositionX(), meleePos.GetPositionY(), meleePos.GetPositionZ(), FORCED_MOVEMENT_NONE,
                    0.0f, meleePos.GetOrientation());
        }
        else if (!shownSpell)
        {
            // A preview: 29-E1's order
            PlaceApparition(player, st, creature);
            if (faceTarget)
                creature->SetFacingToObject(target);
        }
        else if (!fresh)
        {
            // A re-used apparition stops its follow of the last press and turns to the target (it stands still: SetFacingToObject sends a facing only then)
            creature->GetMotionMaster()->Clear();
            if (faceTarget)
                creature->SetFacingToObject(target);
        }
        if (!fresh)
            creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_CAST_EMOTE_STATE)));

        // 0x566 kind 1 may reach a client before the creature's create block (it goes out with the map's visibility pass); the client holds it by guid
        SendApparition(player, st, MWAbilityLink::APPARITION_APPEAR, creature->GetGUID(), shownSpell, trigger, jointMs, shownMs);

        // The entry kit: a SMSG_PLAY_SPELL_VISUAL for a guid the client does not know yet is dropped, so the server plays it EntryKitDelayMs after
        // the summon (0 = at once, to show the drop on a stock client; 65535 = never, the client plays it from 0x566)
        uint32 const entryKit = EntryKit(st);              // 29-L T3: the entry flare's kit, or the world key's when not 0
        int32 const entryKitDelay = MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_KIT_DELAY_MS);
        if (fresh && entryKit && entryKitDelay != MWAbilityLink::ENTRY_KIT_DELAY_CLIENT)
        {
            if (entryKitDelay == 0)
                creature->SendPlaySpellVisual(entryKit);
            else
            {
                ObjectGuid const guid = creature->GetGUID();
                player->m_Events.AddEventAtOffset([player, guid, entryKit]()
                {
                    if (!player->IsInWorld() || !player->FindMap())
                        return;
                    LinkState const* state = FindState(player);
                    if (!state || state->apparitionGuid != guid)
                        return;
                    if (Creature* apparition = ObjectAccessor::GetCreature(*player, guid))
                        apparition->SendPlaySpellVisual(entryKit);
                }, Milliseconds(entryKitDelay));
            }
        }

        // 29-L T3: the line names the flares' kits (F1) and the placement (M1)
        LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) {}: shown {} trigger {} joint {} ms, mode {}, scale {}%, backstop {} ms; look world {} slot {} display {} ({}); "
            "entry flare {} kit {}{}, exit flare {} kit {}; placed {}",
            creature->GetGUID().ToString(), player->GetName(), player->GetGUID().GetCounter(), fresh ? "summoned" : (redressed ? "re-used, re-dressed" : "re-used"),
            shownSpell, trigger, jointMs, uint32(st->apparitionValues.mode), uint32(st->apparitionValues.scalePct), backstop,
            uint32(st->apparitionWorld), uint32(st->apparitionClassSlot), st->apparitionDisplay, st->apparitionLookFromHandler ? "its world's" : "the WoW look",
            uint32(st->apparitionValues.entryFlare), entryKit, fresh ? (entryKitDelay == MWAbilityLink::ENTRY_KIT_DELAY_CLIENT ? " (the client plays it)" : "") : " (re-used: not played)",
            uint32(st->apparitionValues.exitFlare), ExitKit(st), melee ? Acore::StringFormat("beside the target {} (melee partner {})", target->GetGUID().ToString(),
            placeSpell) : (values.mode == 1 ? std::string("over the player") : std::string("beside the player")));
        return creature;
    }

    // ------------------------------------------------------------------ the press

    // Ends the press record.  Only an announced joint cast (0x564 result 0 sent) gets a final 0x564 with the code; the apparition then stops its
    // emote and leaves at the minimum time (spec: the minimum still holds)
    void FinishActive(Player* player, LinkState* st, uint8 code, std::string const& why)
    {
        if (!st->activeValid)
            return;
        bool const wasLinked = st->activeAnnounced && st->activeResult == MWAbilityLink::RESULT_LINKED;
        st->activeValid = false;
        ++st->activeSerial;
        if (!wasLinked)
            return;

        st->lastResult = code;
        st->lastWhy = why;
        MWAbilityLink::SendLinkState(player, MWAbilityLink::STATE_PRESS, code, st->activeCastCount, st->activeTrigger, st->activePartner, st->activeJointMs,
            &st->activeTiming);
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} -> {} ends with code {} ({}): {}{}", player->GetName(), player->GetGUID().GetCounter(), st->activeTrigger,
            st->activePartner, uint32(code), MWAbilityLink::ResultName(code), why, st->activePartnerStarted ? "" : " (before the partner's start)");
        DebugChat(player, Acore::StringFormat("{} + {}: code {} ({}): {}", SpellLabel(st->activeTrigger), SpellLabel(st->activePartner), uint32(code),
            MWAbilityLink::ResultName(code), why));

        // MergedWorlds 29-L C2: before the partner's start this press has no apparition (one still up is the last press's, leaving on its own time)
        if (!st->activePartnerStarted)
            return;
        if (Creature* creature = FindApparition(player, st))
        {
            creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
            // 29-E2c S2: the press ended without the partner's cast (interrupted or failed): the player may move again, so the follow starts now
            PlaceApparition(player, st, creature);
        }
        ScheduleLeave(player, st, std::max<uint64>(st->activePressMs + uint64(MWAbilityLink::GetInt(MWAbilityLink::SETTING_MIN_FORM_TIME)), NowMs()));
    }

    // A record whose trigger is no longer the player's current cast (its prepare failed after the decision, or it failed at its finish)
    void DropStaleActive(Player* player, LinkState* st)
    {
        if (!st->activeValid)
            return;
        Spell const* current = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (current && current == st->activeSpell && current->GetSpellInfo()->Id == st->activeTrigger)
            return;
        FinishActive(player, st, MWAbilityLink::RESULT_PARTNER_FAILED, "the trigger did not finish (it did not pass its own checks at the end)");
    }

    void ExpiryTick(Player* player, uint32 serial)
    {
        if (!player->IsInWorld() || !player->FindMap())
            return;
        LinkState* st = FindState(player);
        if (!st || !st->activeValid || st->activeSerial != serial)
            return;
        Spell const* current = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (current && current == st->activeSpell && current->GetSpellInfo()->Id == st->activeTrigger)
        {
            // Still casting (pushback): look again
            player->m_Events.AddEventAtOffset([player, serial]() { ExpiryTick(player, serial); }, Milliseconds(EXPIRY_RECHECK_MS));
            return;
        }
        FinishActive(player, st, MWAbilityLink::RESULT_PARTNER_FAILED, "the trigger did not finish (its target died or was lost, or it did not pass its own checks)");
    }

    // MergedWorlds 29-L C2 (PLAN-29L 2.3): the joint cast is announced (0x564 result 0 with the plan's tail).  OnPrepare for a cast; OnCast for an
    // instant pair, whose trigger is cast inside its own prepare (Spell.cpp cast(true) before OnSpellPrepare)
    void AnnouncePress(Player* player, LinkState* st)
    {
        st->activeAnnounced = true;
        st->lastResult = st->activeResult;
        st->lastTrigger = st->activeTrigger;
        st->lastPartner = st->activePartner;
        MWAbilityLink::SendLinkState(player, MWAbilityLink::STATE_PRESS, st->activeResult, st->activeCastCount, st->activeTrigger, st->activePartner,
            st->activeJointMs, &st->activeTiming);
    }

    // MergedWorlds 29-L C2 (PLAN-29L 2.3, Nathan's (a)): the partner starts.  Once per press (activePartnerStarted), from the first of: OnPrepare (a
    // blended pair, or an aligned one with no delay), StartTick (an aligned delay), OnCast (an aligned instant partner, the instant pair, or a
    // tick not yet run at the finish).  leftMs: the joint cast's time left (the trigger's GetCastTimeRemaining, 0 at the finish), the apparition's
    // shown ms, so the client's pre-cast ends with the cast.  The apparition is summoned and placed here (the SummonOrReuse call site moved from
    // OnPrepare; T3's internals unchanged).  29-L C3 adds the target pick and the crowd-control check here
    void StartPartner(Player* player, LinkState* st, uint32 leftMs, char const* from)
    {
        if (st->activePartnerStarted)
            return;
        st->activePartnerStarted = true;
        uint64 const now = NowMs();
        uint64 const press = st->activePressMs;
        MWAbilityLink::Timing const& timing = st->activeTiming;

        // The apparition: life from the press until max(press + MinFormTime, max(joint end, GCD end) + Linger), as at 29-E1's press
        SpellInfo const* triggerInfo = sSpellMgr->GetSpellInfo(st->activeTrigger);
        uint64 const castEnd = press + std::max<uint64>(st->activeJointMs, triggerInfo ? triggerInfo->StartRecoveryTime : 0);
        uint64 const leaveAt = std::max<uint64>(press + uint64(MWAbilityLink::GetInt(MWAbilityLink::SETTING_MIN_FORM_TIME)),
            castEnd + uint64(MWAbilityLink::GetInt(MWAbilityLink::SETTING_LINGER)));
        Unit* target = ObjectAccessor::GetUnit(*player, st->activeTarget);
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {}: the partner starts at +{} ms ({}, from {}; planned +{} ms, {} ms of the joint cast left)",
            player->GetName(), player->GetGUID().GetCounter(), st->activeTrigger, st->activePartner, now - std::min(now, press),
            MWAbilityLink::TimingName(timing.mode), from, timing.startDelayMs, leftMs);
        if (SummonOrReuse(player, st, st->activePartner, st->activeTrigger, st->activeJointMs, leftMs, (leaveAt > now ? leaveAt - now : 0) + 1000,
            CurrentValues(st), st->activePartner, target))
            ScheduleLeave(player, st, leaveAt);

        // 0x564 result 16 to the owner: an aligned partner that starts after the press (PLAN-29L 2.5, "with its delay": the tail)
        if (timing.mode == MWAbilityLink::TIMING_ALIGN && timing.startDelayMs > 0)
            MWAbilityLink::SendLinkState(player, MWAbilityLink::STATE_PRESS, MWAbilityLink::RESULT_PARTNER_STARTED, st->activeCastCount, st->activeTrigger,
                st->activePartner, st->activeJointMs, &timing);
    }

    // MergedWorlds 29-L C2: an aligned partner's start, J - P after the press.  Keyed on the serial (FinishActive, RemoveNow and OnMapChanged bump
    // it: an interrupt, a failure, logout, a map change or a new press leave nothing to do).  A pushback moves the finish later, so the start is
    // the trigger's time left against the partner's time, read from the trigger's own Spell each time, as ExpiryTick does
    void StartTick(Player* player, uint32 serial)
    {
        if (!player->IsInWorld() || !player->FindMap())
            return;
        LinkState* st = FindState(player);
        if (!st || !st->activeValid || st->activeSerial != serial || !st->activeAnnounced || st->activeResult != MWAbilityLink::RESULT_LINKED ||
            st->activePartnerStarted)
            return;
        Spell* current = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!current || current != st->activeSpell || current->GetSpellInfo()->Id != st->activeTrigger)
            return;                                 // the trigger is no longer cast: the cancel, cast or expiry step ends the record
        int32 const left = std::max(current->GetCastTimeRemaining(), 0);
        if (uint32(left) > st->activeTiming.partnerMs)
        {
            // Pushed back (or the tick came early): look again when the partner's own time is what is left
            player->m_Events.AddEventAtOffset([player, serial]() { StartTick(player, serial); },
                Milliseconds(std::max<uint32>(uint32(left) - st->activeTiming.partnerMs, 1)));
            return;
        }
        StartPartner(player, st, uint32(left), "the start tick");
    }

    // Spec 3.4's order, steps 1-7 (step 8, the dry CheckCast, waits for 29-L2).  Returns the code; why for a go-alone.  MergedWorlds 29-L C2
    // (PLAN-29L 2.3): timing is the press's plan (PlanTiming), filled once the pair has passed the target and range steps; the cost step checks
    // it (the surcharge included, Q-R4) and the moving step applies only when its joint time is above 0 (an instant pair goes while moving)
    uint8 Decide(Player* player, Spell* spell, uint32 partner, int32 castTime, MWAbilityLink::Timing& timing, std::string& why)
    {
        timing = MWAbilityLink::Timing();
        SpellInfo const* trigger = spell->GetSpellInfo();
        SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(partner);
        if (!MWAbilityLink::CheckPair(player, trigger->Id, partner, true, why))
            return MWAbilityLink::RESULT_NOT_LINKABLE;
        if (!MWAbilityLink::IsEnabled())
        {
            why = "Ability Links are off (MW.AbilityLink.Enable = 0)";
            return MWAbilityLink::RESULT_LINK_OFF;
        }
        // Design check S6: with the GM cast-time cheat the trigger casts inside prepare, before its start is announced
        if (player->GetCommandStatus(CHEAT_CASTTIME))
        {
            why = "the GM cast-time cheat is on (.cheat casttime off)";
            return MWAbilityLink::RESULT_NOT_LINKABLE;
        }
        // MergedWorlds 29-L C1 (PLAN-29L 2.6): the set takes every kind with a target mode, but until 29-L C3 (target modes) the press keeps
        // 29-E1's one-enemy shape, so another pair goes alone.  The partner's half is this kind test; the trigger's half is the unit-target check
        // below (a friendly, self or ground trigger has no unit target, or one the partner can't attack: RESULT_KIND).  C3 replaces both halves.
        // (29-L C2 removed the instant tests: instants are timed by PlanTiming)
        if (MWAbilityLink::GetTargetKind(partnerInfo) != MWAbilityLink::KIND_ENEMY)
        {
            why = Acore::StringFormat("the partner is kind {} (target modes: 29-L C3)", MWAbilityLink::TargetKindName(MWAbilityLink::GetTargetKind(partnerInfo)));
            return MWAbilityLink::RESULT_KIND;
        }

        LinkState const* st = FindState(player);
        uint64 const now = NowMs();
        if (st && st->cooldownUntilMs > now)
        {
            why = Acore::StringFormat("the link cooldown has {} ms left", st->cooldownUntilMs - now);
            return MWAbilityLink::RESULT_LINK_COOLDOWN;
        }
        if (player->HasSpellCooldown(partner))
        {
            why = Acore::StringFormat("the partner is cooling down ({} ms left)", player->GetSpellCooldownDelay(partner));
            return MWAbilityLink::RESULT_PARTNER_COOLING;
        }
        // 29-E1's one-enemy shape, the trigger's half (kept until 29-L C3, with the partner kind test above): the trigger's unit target must be
        // one the partner may attack
        Unit* target = spell->m_targets.GetUnitTarget();
        if (!target || !target->IsAlive() || target == player || !player->IsValidAttackTarget(target, partnerInfo))
        {
            why = "the target is not an enemy the partner can take";
            return MWAbilityLink::RESULT_KIND;
        }
        if (!InPartnerRange(player, target, partnerInfo, why))
            return MWAbilityLink::RESULT_RANGE_OR_SIGHT;

        // MergedWorlds 29-L C2: the plan.  The trigger's time is the one this hook was given (its mods applied), its cost its own Spell's (Spell::
        // prepare, before the cast-time hook; recalculating it with the Spell could consume a spell mod charge a second time); the partner has no
        // Spell, so its time and cost come from SpellInfo for the player now
        int32 const triggerCost = std::max(0, spell->GetPowerCost());
        int32 const partnerCost = std::max(0, partnerInfo->CalcPowerCost(player, partnerInfo->GetSchoolMask()));
        MWAbilityLink::Timing const plan = MWAbilityLink::PlanTiming(castTime, int32(partnerInfo->CalcCastTime(player)),
            uint32(player->GetSpellPowerType(trigger)), triggerCost, uint32(player->GetSpellPowerType(partnerInfo)), partnerCost);
        if (!HasCosts(player, plan, false, why))
            return MWAbilityLink::RESULT_COSTS;
        if (plan.jointMs > 0 && player->isMoving())
        {
            why = "moving";
            return MWAbilityLink::RESULT_MOVING;
        }
        timing = plan;
        return MWAbilityLink::RESULT_LINKED;
    }
}

// ====================================================================== Player

bool Player::SetActionButtonLink(uint8 button, uint32 partner)
{
    ActionButtonList::iterator itr = m_actionButtons.find(button);
    if (itr == m_actionButtons.end() || itr->second.uState == ACTIONBUTTON_DELETED)
        return false;
    itr->second.SetLinkSpell(partner);
    return true;
}

// ====================================================================== settings

void MWAbilityLink::LoadSettings(bool reload)
{
    SettingStore& store = Store();
    std::string summary;
    for (uint32 i = 0; i < SETTING_COUNT; ++i)
    {
        SettingDef const& def = SETTINGS[i];
        std::string const key = FullKey(i);
        double value = def.isFloat ? double(sConfigMgr->GetOption<float>(key, float(def.def), false)) :
            double(sConfigMgr->GetOption<int32>(key, int32(def.def), false));
        if (!InRange(i, value))
        {
            double const clamped = std::clamp(value, def.min, def.max);
            LOG_ERROR("server.loading", "{} = {} is outside {} - {}: read as {}", key, FormatValue(i, value), FormatValue(i, def.min),
                FormatValue(i, def.max), FormatValue(i, clamped));
            value = clamped;
        }
        store.values[i].store(value);
        if (!summary.empty())
            summary += ", ";
        summary += Acore::StringFormat("{} {}", def.name, FormatValue(i, value));
    }
    LOG_INFO("server.loading", "MW.AbilityLink ({}): {}", reload ? "reload" : "startup", summary);
}

int32 MWAbilityLink::GetInt(Setting setting)
{
    return int32(std::llround(Store().values[setting].load()));
}

float MWAbilityLink::GetFloat(Setting setting)
{
    return float(Store().values[setting].load());
}

bool MWAbilityLink::IsEnabled()
{
    return GetInt(SETTING_ENABLE) != 0;
}

std::vector<std::string> MWAbilityLink::DescribeSettings()
{
    std::vector<std::string> lines;
    for (uint32 i = 0; i < SETTING_COUNT; ++i)
        lines.push_back(Acore::StringFormat("{} = {}    # {}", FullKey(i), FormatValue(i, Store().values[i].load()), SETTINGS[i].unit));
    return lines;
}

bool MWAbilityLink::TuneSetting(std::string const& key, std::string const& value, std::string& reply)
{
    std::string name = key;
    std::string const prefix = "MW.AbilityLink.";
    if (name.size() > prefix.size() && std::equal(prefix.begin(), prefix.end(), name.begin(),
        [](char a, char b) { return std::tolower(uint8(a)) == std::tolower(uint8(b)); }))
        name = name.substr(prefix.size());

    for (uint32 i = 0; i < SETTING_COUNT; ++i)
    {
        std::string const known = SETTINGS[i].name;
        if (known.size() != name.size() || !std::equal(known.begin(), known.end(), name.begin(),
            [](char a, char b) { return std::tolower(uint8(a)) == std::tolower(uint8(b)); }))
            continue;

        char* end = nullptr;
        double parsed = std::strtod(value.c_str(), &end);
        if (value.empty() || !end || *end != '\0' || !std::isfinite(parsed))
        {
            reply = Acore::StringFormat("'{}' is not a number", value);
            return false;
        }
        if (!SETTINGS[i].isFloat)
            parsed = double(std::llround(parsed));
        if (!InRange(i, parsed))
        {
            reply = Acore::StringFormat("{} must be {} - {}{}", FullKey(i), FormatValue(i, SETTINGS[i].min), FormatValue(i, SETTINGS[i].max),
                SETTINGS[i].special >= 0 ? Acore::StringFormat(" or {}", FormatValue(i, SETTINGS[i].special)) : std::string());
            return false;
        }
        Store().values[i].store(parsed);
        LOG_INFO(LOG_NAME, ".mwlink tune: {} = {} (running value)", FullKey(i), FormatValue(i, parsed));
        reply = Acore::StringFormat("{} = {}", FullKey(i), FormatValue(i, parsed));
        return true;
    }
    reply = Acore::StringFormat("no setting '{}' (.mwlink tune lists them)", key);
    return false;
}

// ====================================================================== rules

MWAbilityLink::TargetKind MWAbilityLink::GetTargetKind(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return KIND_NONE;
    // Spec 3.2 rule 4: a spell whose effects give two kinds takes its first effect's.  MergedWorlds 29-L C1 (PLAN-29L 2.9): this is the target-type
    // to target-mode map, unchanged and the client's (GetTargetKind); KIND_NONE is a type with no mode (CheckPair's NO_KIND, the type named)
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spellInfo->Effects[i];
        if (!effect.IsEffect())
            continue;
        switch (effect.TargetA.GetTarget())
        {
            case TARGET_UNIT_TARGET_ENEMY:
                return KIND_ENEMY;
            case TARGET_UNIT_TARGET_ANY:
                return spellInfo->IsPositive() ? KIND_FRIEND : KIND_ENEMY;
            case TARGET_UNIT_TARGET_ALLY:
            case TARGET_UNIT_TARGET_PARTY:
            case TARGET_UNIT_TARGET_RAID:
                return KIND_FRIEND;
            case TARGET_UNIT_CASTER:
                return KIND_SELF;
            case TARGET_DEST_DEST:
                return KIND_PLACE;
            case TARGET_SRC_CASTER:
                return KIND_AROUND;
            case TARGET_UNIT_CONE_ENEMY_24:
            case TARGET_UNIT_CONE_ALLY:
            case TARGET_UNIT_CONE_ENTRY:
            case TARGET_UNIT_CONE_ENEMY_104:
                return KIND_CONE;
            default:
                return KIND_NONE;
        }
    }
    return KIND_NONE;
}

char const* MWAbilityLink::TargetKindName(TargetKind kind)
{
    switch (kind)
    {
        case KIND_ENEMY:  return "Enemy (one enemy)";
        case KIND_FRIEND: return "Friend (one friend)";
        case KIND_SELF:   return "Self (yourself)";
        case KIND_PLACE:  return "Place (a place you pick)";
        case KIND_AROUND: return "Around (an area around you)";
        case KIND_CONE:   return "Cone (in front of you)";
        default:          return "none (not linkable)";
    }
}

char const* MWAbilityLink::ResultName(uint8 result)
{
    switch (result)
    {
        case RESULT_LINKED:          return "linked";
        case RESULT_LINK_COOLDOWN:   return "link cooldown";
        case RESULT_PARTNER_COOLING: return "partner cooling";
        case RESULT_RANGE_OR_SIGHT:  return "range or sight";
        case RESULT_COSTS:           return "costs";
        case RESULT_KIND:            return "target kind";
        case RESULT_MOVING:          return "moving";
        case RESULT_NOT_LINKABLE:    return "not linkable now";
        case RESULT_PARTNER_REFUSED: return "partner turned down";
        case RESULT_LINK_OFF:        return "link off";
        case RESULT_PARTNER_FAILED:  return "partner not cast at the finish";
        case RESULT_INTERRUPTED:     return "joint cast interrupted";
        case RESULT_WENT:            return "went";
        case RESULT_PARTNER_STARTED: return "partner started";     // 29-L C2
        default:                     return "none";
    }
}

// ====================================================================== 29-L C2: timing and cost (PLAN-29L 2.3)

MWAbilityLink::Timing MWAbilityLink::PlanTiming(int32 triggerMs, int32 partnerMs, uint32 triggerPower, int32 triggerCost, uint32 partnerPower,
    int32 partnerCost)
{
    Timing timing;
    timing.triggerMs = uint32(std::max(triggerMs, 0));
    timing.partnerMs = uint32(std::max(partnerMs, 0));
    timing.triggerPower = triggerPower;
    timing.partnerPower = partnerPower;
    timing.triggerCost = uint32(std::max(triggerCost, 0));
    timing.partnerCost = uint32(std::max(partnerCost, 0));

    // Q-R7: two instants go at once, each with its own cost
    if (!timing.triggerMs && !timing.partnerMs)
    {
        timing.mode = TIMING_INSTANT_PAIR;
        return timing;
    }
    // Q-R3: the same power type, any type; a spell with no cost never blends.  Health is not a power (Unit::GetSpellPowerType's POWER_HEALTH)
    if (timing.triggerCost && timing.partnerCost && triggerPower == partnerPower && triggerPower != uint32(POWER_HEALTH))
    {
        timing.mode = TIMING_BLEND;
        timing.jointMs = (timing.triggerMs + timing.partnerMs) / 2;
        // "At least 1.5 x the larger cost": ceil(1.5 x max) = (3 x max + 1) / 2 in whole points
        uint32 const larger = std::max(timing.triggerCost, timing.partnerCost);
        uint64 const minTotal = (uint64(larger) * 3 + 1) / 2;
        uint64 const sum = uint64(timing.triggerCost) + timing.partnerCost;
        timing.surcharge = minTotal > sum ? uint32(minTotal - sum) : 0;
        return timing;
    }
    timing.mode = TIMING_ALIGN;
    timing.jointMs = std::max(timing.triggerMs, timing.partnerMs);
    timing.startDelayMs = timing.jointMs - timing.partnerMs;
    return timing;
}

MWAbilityLink::Timing MWAbilityLink::PlanTimingNow(Player* player, SpellInfo const* trigger, SpellInfo const* partner)
{
    return PlanTiming(int32(trigger->CalcCastTime(player)), int32(partner->CalcCastTime(player)), uint32(player->GetSpellPowerType(trigger)),
        trigger->CalcPowerCost(player, trigger->GetSchoolMask()), uint32(player->GetSpellPowerType(partner)),
        partner->CalcPowerCost(player, partner->GetSchoolMask()));
}

char const* MWAbilityLink::TimingName(uint8 mode)
{
    switch (mode)
    {
        case TIMING_BLEND:        return "blend";
        case TIMING_ALIGN:        return "align";
        case TIMING_INSTANT_PAIR: return "instant pair";
        default:                  return "none";
    }
}

std::string MWAbilityLink::DescribeTiming(Timing const& timing)
{
    return Acore::StringFormat("{}: trigger {} ms, partner {} ms, joint {} ms, partner start +{} ms; costs {} + {} of power {} / {}, surcharge {}",
        TimingName(timing.mode), timing.triggerMs, timing.partnerMs, timing.jointMs, timing.startDelayMs, timing.triggerCost, timing.partnerCost,
        int32(timing.triggerPower), int32(timing.partnerPower), timing.surcharge);
}

uint8 MWAbilityLink::GetOwnerWorld(Player const* player, uint32 spellId)
{
    MWActiveClass const* slots[3] = { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() };
    for (MWActiveClass const* slot : slots)
        if (slot->IsSet() && sMWClassMgr->ClassOwnsSpell(slot->cls, spellId))
            return slot->cls.world;
    return MW_CLASS_WORLD_NONE;
}

// MergedWorlds 29-L C1 (PLAN-29L 2.9): the client's REASON_KEYS, in the enum's order
char const* MWAbilityLink::ReasonKey(Reason reason)
{
    static char const* const keys[REASON_COUNT] = { "", "NO_SPELL", "SELF_LINK", "NOT_KNOWN", "PASSIVE", "CHANNEL", "AUTO_REPEAT", "NEXT_SWING",
        "MOUNT", "ITEM_TARGET", "TRADESKILL", "NOT_SEATED", "SAME_WORLD", "NO_KIND", "OTHER_KIND", "GAME_FORM", "INSTANT", "KIND_NOT_YET", "NOT_WOW_EQ",
        "UTILITY" };
    return keys[reason < REASON_COUNT ? reason : REASON_NONE];
}

namespace
{
    // MergedWorlds 29-L C1 (PLAN-29L 2.11): one effect of the decisive set (no combat spell carries one, so one is enough): a teleport to a fixed
    // place (TELEPORT_UNITS with TargetA or TargetB TARGET_DEST_DB or TARGET_DEST_HOME), BIND, SUMMON_PLAYER, a resurrection (Nathan, Q-R1).
    // The client's IsDecisiveUtilityEffect
    bool IsDecisiveUtilityEffect(SpellEffectInfo const& effect)
    {
        switch (effect.Effect)
        {
            case SPELL_EFFECT_TELEPORT_UNITS:
                return effect.TargetA.GetTarget() == TARGET_DEST_HOME || effect.TargetA.GetTarget() == TARGET_DEST_DB ||
                    effect.TargetB.GetTarget() == TARGET_DEST_HOME || effect.TargetB.GetTarget() == TARGET_DEST_DB;
            case SPELL_EFFECT_BIND:
            case SPELL_EFFECT_SUMMON_PLAYER:
            case SPELL_EFFECT_RESURRECT:
            case SPELL_EFFECT_RESURRECT_NEW:
            case SPELL_EFFECT_SELF_RESURRECT:
                return true;
            default:
                return false;
        }
    }

    // One effect of the plain set (every non-empty effect must be in it): the TRACK_* auras (APPLY_AURA only; detection auras are buffs, never
    // utility), OPEN_LOCK, SKINNING, DISENCHANT, PROSPECTING, MILLING.  The client's IsPlainUtilityEffect
    bool IsPlainUtilityEffect(SpellEffectInfo const& effect)
    {
        switch (effect.Effect)
        {
            case SPELL_EFFECT_APPLY_AURA:
                return effect.ApplyAuraName == SPELL_AURA_TRACK_CREATURES || effect.ApplyAuraName == SPELL_AURA_TRACK_RESOURCES ||
                    effect.ApplyAuraName == SPELL_AURA_TRACK_STEALTHED;
            case SPELL_EFFECT_OPEN_LOCK:
            case SPELL_EFFECT_SKINNING:
            case SPELL_EFFECT_DISENCHANT:
            case SPELL_EFFECT_PROSPECTING:
            case SPELL_EFFECT_MILLING:
                return true;
            default:
                return false;
        }
    }
}

MWAbilityLink::UtilityRule MWAbilityLink::GetUtilityRule(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return UTILITY_NONE;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (spellInfo->Effects[i].IsEffect() && IsDecisiveUtilityEffect(spellInfo->Effects[i]))
            return UTILITY_DECISIVE;

    bool any = false;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spellInfo->Effects[i];
        if (!effect.IsEffect())
            continue;
        if (!IsPlainUtilityEffect(effect))
            return UTILITY_NONE;
        any = true;
    }
    return any ? UTILITY_PLAIN : UTILITY_NONE;
}

bool MWAbilityLink::IsUtilitySpellId(uint32 spellId, uint32* reason)
{
    MWLinkExclusionEntry const* entry = spellId ? sMWLinkExclusionStore.LookupEntry(spellId) : nullptr;
    if (reason)
        *reason = entry ? entry->Reason : 0;
    return entry != nullptr;
}

// The client's IsUtilitySpell, in its order: the id list first, then the decisive effects, then the plain set
bool MWAbilityLink::IsUtilitySpell(SpellInfo const* spellInfo)
{
    return spellInfo && (IsUtilitySpellId(spellInfo->Id) || GetUtilityRule(spellInfo) != UTILITY_NONE);
}

uint32 MWAbilityLink::FirstTargetA(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return 0;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (spellInfo->Effects[i].IsEffect())
            return uint32(spellInfo->Effects[i].TargetA.GetTarget());
    return 0;
}

bool MWAbilityLink::IsExcludedSpell(SpellInfo const* spellInfo, std::string& why, Reason* reason)
{
    std::string const label = SpellLabel(spellInfo->Id);
    Reason found = REASON_NONE;
    if (spellInfo->IsPassive())
    {
        why = label + " is passive";
        found = REASON_PASSIVE;
    }
    else if (spellInfo->IsChanneled())
    {
        why = label + " is channelled (joint channels: 29-L2b)";
        found = REASON_CHANNEL;
    }
    else if (spellInfo->IsAutoRepeatRangedSpell() || spellInfo->HasAttribute(SPELL_ATTR2_AUTO_REPEAT))
    {
        why = label + " is an auto-repeat shot";
        found = REASON_AUTO_REPEAT;
    }
    else if (spellInfo->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING) || spellInfo->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING_NO_DAMAGE))
    {
        why = label + " goes on the next swing";
        found = REASON_NEXT_SWING;
    }
    else if (spellInfo->HasAura(SPELL_AURA_MOUNTED))
    {
        why = label + " is a mount";
        found = REASON_MOUNT;
    }
    else if (spellInfo->GetExplicitTargetMask() & TARGET_FLAG_ITEM_MASK)
    {
        why = label + " needs an item target (a tradeskill or enchant)";
        found = REASON_ITEM_TARGET;
    }
    else
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS && found == REASON_NONE; ++i)
        {
            switch (spellInfo->Effects[i].Effect)
            {
                case SPELL_EFFECT_ENCHANT_ITEM:
                case SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY:
                case SPELL_EFFECT_ENCHANT_ITEM_PRISMATIC:
                case SPELL_EFFECT_TRADE_SKILL:
                case SPELL_EFFECT_CREATE_ITEM:
                case SPELL_EFFECT_CREATE_ITEM_2:
                    why = label + " is a tradeskill or enchant";
                    found = REASON_TRADESKILL;
                    break;
                default:
                    break;
            }
        }

        // MergedWorlds 29-L C1 (PLAN-29L 2.9, 2.10, 2.11): the utility rule, after the tradeskill block (CREATE_ITEM, conjured food included, keeps
        // TRADESKILL).  The id list first, as the client's IsUtilitySpell; the texts hold the client's UTILITY text (2.10's own for an id)
        if (found == REASON_NONE)
        {
            if (IsUtilitySpellId(spellInfo->Id))
            {
                why = label + " is a teleport or other non-combat utility (excluded by id)";
                found = REASON_UTILITY;
            }
            else if (GetUtilityRule(spellInfo) != UTILITY_NONE)
            {
                why = label + " is a utility spell (travel, tracking, gathering or resurrection)";
                found = REASON_UTILITY;
            }
        }
    }
    if (reason)
        *reason = found;
    return found != REASON_NONE;
}

// MergedWorlds 29-L C1 (PLAN-29L 2.1, 2.9): the 29-E1 gate (PassesE1Gate: cast + cast, one enemy) and kind equality are gone: instants and every
// kind with a target mode link.  The client mirror (MWAbilityLink_Scripts.cpp CheckPair) follows this order, so both name the same first reason
bool MWAbilityLink::CheckPair(Player* player, uint32 trigger, uint32 partner, bool atPress, std::string& why, Reason* reason)
{
    auto refuse = [reason](Reason r)
    {
        if (reason)
            *reason = r;
        return false;
    };
    if (reason)
        *reason = REASON_NONE;

    SpellInfo const* triggerInfo = sSpellMgr->GetSpellInfo(trigger);
    SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(partner);
    if (!triggerInfo)
    {
        why = Acore::StringFormat("there is no trigger spell {}", trigger);
        return refuse(REASON_NO_SPELL);
    }
    if (!partnerInfo)
    {
        why = Acore::StringFormat("there is no partner spell {}", partner);
        return refuse(REASON_NO_SPELL);
    }
    if (trigger == partner)
    {
        why = "a spell never links with itself";
        return refuse(REASON_SELF_LINK);
    }

    // Spec 3.2 rule 1 for a set (a locked or dormant learned spell may hold a link); at the press the partner must be castable now, because the
    // partner's CastSpell skips the opcode's knowledge test (design check M3)
    if (atPress)
    {
        if (!player->HasActiveSpell(partner))
        {
            why = SpellLabel(partner) + " is not castable now (not learned, or locked or dormant)";
            return refuse(REASON_NOT_KNOWN);
        }
    }
    else
    {
        for (uint32 spellId : { trigger, partner })
            if (!player->HasSpell(spellId) && !player->HasLearnedClassSpell(spellId))
            {
                why = SpellLabel(spellId) + " is not a spell you know";
                return refuse(REASON_NOT_KNOWN);
            }
    }

    Reason excluded = REASON_NONE;
    if (IsExcludedSpell(triggerInfo, why, &excluded) || IsExcludedSpell(partnerInfo, why, &excluded))
        return refuse(excluded);

    uint8 const triggerWorld = GetOwnerWorld(player, trigger);
    uint8 const partnerWorld = GetOwnerWorld(player, partner);
    if (triggerWorld == MW_CLASS_WORLD_NONE || partnerWorld == MW_CLASS_WORLD_NONE)
    {
        why = SpellLabel(triggerWorld == MW_CLASS_WORLD_NONE ? trigger : partner) + " is not a spell of your seated classes (Primary, Secondary, Bonus)";
        return refuse(REASON_NOT_SEATED);
    }
    if (triggerWorld == partnerWorld)
    {
        why = Acore::StringFormat("both spells are of world {}: two classes of one world never link (D1203)", uint32(triggerWorld));
        return refuse(REASON_SAME_WORLD);
    }
    // MergedWorlds (Lane Core, round 31; Nathan 2026-12-15, astral descope): only a WoW (world 0) and an EverQuest (world 5) ability link;
    // Ragnarok and City of Heroes abilities never do. Lane Two's client mirrors this as REASON_NOT_WOW_EQ (no wire change).
    if (!((triggerWorld == MW_WORLD_AZEROTH && partnerWorld == MW_WORLD_NORRATH) || (triggerWorld == MW_WORLD_NORRATH && partnerWorld == MW_WORLD_AZEROTH)))
    {
        why = "only WoW and EverQuest abilities link (Nathan 2026-12-15)";
        return refuse(REASON_NOT_WOW_EQ);
    }

    // MergedWorlds 29-L C1 (PLAN-29L 2.9, 2.11): the target-mode map (GetTargetKind, the first effect's TargetA).  A target type with no mode refuses,
    // named, the trigger's first; kind equality is gone (REASON_OTHER_KIND retired)
    TargetKind const triggerKind = GetTargetKind(triggerInfo);
    TargetKind const partnerKind = GetTargetKind(partnerInfo);
    if (triggerKind == KIND_NONE || partnerKind == KIND_NONE)
    {
        SpellInfo const* named = triggerKind == KIND_NONE ? triggerInfo : partnerInfo;
        why = Acore::StringFormat("{} has no target mode for target type {}", SpellLabel(named->Id), FirstTargetA(named));
        return refuse(REASON_NO_KIND);
    }

    if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
    {
        why = "a game form is on";
        return refuse(REASON_GAME_FORM);
    }
    return true;
}

// ====================================================================== the utility census (29-L C1)

namespace
{
    // MergedWorlds 29-L C1 (PLAN-29L 2.10 c): the EverQuest DUMMY types the converter gives Norrath's travel, bind and tracking spells (converter
    // Spells\Types\SpellDummyType.cs, the values of mod-everquest's EverQuest.h), with the MWLinkExclusion.dbc Reason the census proposes.  Read
    // by the census only, never by the rule: the rule sees DUMMY as "not utility" (2.11), and the id list carries what the Integrator rules
    struct CensusDummyType
    {
        int32 type;
        uint32 reason;
        char const* name;
    };
    constexpr CensusDummyType CENSUS_EQ_DUMMY_TYPES[] =
    {
        { 1, 4, "BindSelf" }, { 2, 4, "BindAny" }, { 3, 3, "Gate" }, { 16, 4, "Forage" }, { 18, 3, "Succor" }, { 19, 4, "Track" },
        { 20, 2, "SummonPC" }, { 23, 3, "HearthstoneTether" }, { 26, 4, "TrueNorth" }, { 31, 3, "TranslocateToBind" },
    };
    // Words of a teleport in a spell's name (at a word's start) or script name (anywhere): PLAN-29L 2.10 c's Gate, ports, Translocate, Evacuate
    constexpr char const* CENSUS_TELEPORT_WORDS[] = { "gate", "portal", "teleport", "translocat", "evacuat", "succor", "recall", "hearth" };
    constexpr size_t CENSUS_NO_MODE_IDS = 12;   // (e) lists this many spell ids per target type, then the count

    std::string CensusLower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](char c) { return char(std::tolower(uint8(c))); });
        return text;
    }

    bool CensusWordStart(std::string const& lowerText, char const* word)
    {
        for (size_t at = lowerText.find(word); at != std::string::npos; at = lowerText.find(word, at + 1))
            if (at == 0 || !std::isalpha(uint8(lowerText[at - 1])))
                return true;
        return false;
    }

    char const* CensusEffectName(uint32 effect)
    {
        switch (effect)
        {
            case SPELL_EFFECT_DUMMY:            return "DUMMY";
            case SPELL_EFFECT_TELEPORT_UNITS:   return "TELEPORT_UNITS";
            case SPELL_EFFECT_APPLY_AURA:       return "APPLY_AURA";
            case SPELL_EFFECT_BIND:             return "BIND";
            case SPELL_EFFECT_RESURRECT:        return "RESURRECT";
            case SPELL_EFFECT_OPEN_LOCK:        return "OPEN_LOCK";
            case SPELL_EFFECT_TRANS_DOOR:       return "TRANS_DOOR";
            case SPELL_EFFECT_SCRIPT_EFFECT:    return "SCRIPT_EFFECT";
            case SPELL_EFFECT_SUMMON_PLAYER:    return "SUMMON_PLAYER";
            case SPELL_EFFECT_SELF_RESURRECT:   return "SELF_RESURRECT";
            case SPELL_EFFECT_SKINNING:         return "SKINNING";
            case SPELL_EFFECT_DISENCHANT:       return "DISENCHANT";
            case SPELL_EFFECT_RESURRECT_NEW:    return "RESURRECT_NEW";
            case SPELL_EFFECT_PROSPECTING:      return "PROSPECTING";
            case SPELL_EFFECT_MILLING:          return "MILLING";
            default:                            return "effect";
        }
    }

    // "1:TELEPORT_UNITS(5) A1 B17", "0:APPLY_AURA(6) aura 45 A1 B0", "0:DUMMY(3) misc 3 A1 B0"
    std::string CensusEffect(uint8 index, SpellEffectInfo const& effect)
    {
        std::string text = Acore::StringFormat("{}:{}({})", uint32(index), CensusEffectName(effect.Effect), uint32(effect.Effect));
        if (effect.Effect == SPELL_EFFECT_APPLY_AURA)
            text += Acore::StringFormat(" aura {}", uint32(effect.ApplyAuraName));
        if (effect.Effect == SPELL_EFFECT_DUMMY || effect.Effect == SPELL_EFFECT_SCRIPT_EFFECT || effect.Effect == SPELL_EFFECT_TRANS_DOOR)
            text += Acore::StringFormat(" misc {}", effect.MiscValue);
        return text + Acore::StringFormat(" A{} B{}", uint32(effect.TargetA.GetTarget()), uint32(effect.TargetB.GetTarget()));
    }
}

std::vector<std::string> MWAbilityLink::UtilityCensus(uint8 world)
{
    std::vector<std::string> lines;
    std::vector<MWClassId> classes;
    std::string classNames;
    for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        if (cls.world == world)
        {
            classes.push_back(cls);
            classNames += (classNames.empty() ? "" : ", ") + sMWClassMgr->GetClassName(cls);
        }

    std::vector<std::string> sectionA;
    std::vector<std::string> sectionB;
    std::vector<std::string> sectionC;
    std::vector<std::string> onList;
    std::map<uint32, std::pair<uint32, std::string>> proposed;         // spell -> (Reason, where from); the first section to propose wins
    std::map<uint32, std::vector<uint32>> noMode;                       // first TargetA -> spells
    uint32 classSpells = 0, decisive = 0, plain = 0, kept = 0, portals = 0, rituals = 0, traps = 0, otherDoors = 0, noModeCount = 0;

    for (uint32 id = 1; id < sSpellMgr->GetSpellInfoStoreSize(); ++id)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(id);
        if (!info || std::none_of(classes.begin(), classes.end(), [id](MWClassId const& cls) { return sMWClassMgr->ClassOwnsSpell(cls, id); }))
            continue;
        ++classSpells;

        std::string const label = SpellLabel(id);
        std::string why;
        Reason excluded = REASON_NONE;
        IsExcludedSpell(info, why, &excluded);
        // What decides the spell now: linkable as a side, or the first exclusion's key (an earlier one, ITEM_TARGET or TRADESKILL, pre-empts UTILITY)
        std::string const verdict = excluded == REASON_NONE ? std::string("linkable") : std::string(ReasonKey(excluded));
        uint32 idReason = 0;
        if (IsUtilitySpellId(id, &idReason))
            onList.push_back(Acore::StringFormat("id {}: MWLinkExclusion.dbc reason {} -> {}", label, idReason, verdict));

        std::string effects;
        bool hasTeleport = false;
        bool hasPlainEffect = false;
        bool hasScripted = false;
        bool onlyScripted = true;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& effect = info->Effects[i];
            if (!effect.IsEffect())
                continue;
            effects += (effects.empty() ? "" : ", ") + CensusEffect(i, effect);
            hasTeleport = hasTeleport || effect.Effect == SPELL_EFFECT_TELEPORT_UNITS;
            hasPlainEffect = hasPlainEffect || IsPlainUtilityEffect(effect);
            bool const scripted = effect.Effect == SPELL_EFFECT_DUMMY || effect.Effect == SPELL_EFFECT_SCRIPT_EFFECT;
            hasScripted = hasScripted || scripted;
            onlyScripted = onlyScripted && scripted;
        }

        // (a) the effect rule (2.11): decisive and plain hits apart, and the borderline spells it keeps
        UtilityRule const rule = GetUtilityRule(info);
        if (rule == UTILITY_DECISIVE)
        {
            ++decisive;
            sectionA.push_back(Acore::StringFormat("a-decisive {}: {} -> {}", label, effects, verdict));
        }
        else if (rule == UTILITY_PLAIN)
        {
            ++plain;
            sectionA.push_back(Acore::StringFormat("a-plain {}: {} -> {}", label, effects, verdict));
        }
        else if ((hasTeleport || hasPlainEffect) && excluded == REASON_NONE)
        {
            ++kept;
            sectionA.push_back(Acore::StringFormat("a-kept {}: {} -> {}", label, effects, verdict));
        }

        // (b) every TRANS_DOOR, with its gameobject's type: SPELLCASTER a portal (Reason 1), SUMMONING_RITUAL a ritual (2), TRAP stays linkable
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& effect = info->Effects[i];
            if (effect.Effect != SPELL_EFFECT_TRANS_DOOR)
                continue;
            uint32 const entry = uint32(effect.MiscValue);
            GameObjectTemplate const* go = entry ? sObjectMgr->GetGameObjectTemplate(entry) : nullptr;
            uint32 reason = 0;
            char const* what = "no gameobject template: for a ruling";
            if (go && go->type == GAMEOBJECT_TYPE_SPELLCASTER)
            {
                ++portals;
                reason = 1;
                what = "SPELLCASTER: a portal";
            }
            else if (go && go->type == GAMEOBJECT_TYPE_SUMMONING_RITUAL)
            {
                ++rituals;
                reason = 2;
                what = "SUMMONING_RITUAL: a ritual";
            }
            else if (go && go->type == GAMEOBJECT_TYPE_TRAP)
            {
                ++traps;
                what = "TRAP: stays linkable";
            }
            else
            {
                ++otherDoors;
                if (go)
                    what = "another type: for a ruling";
            }
            sectionB.push_back(Acore::StringFormat("b {}: effect {} gameobject {} '{}' type {} ({}) -> {}", label, uint32(i), entry, go ? go->name : "?",
                go ? go->type : 0, what, verdict));
            if (reason && excluded == REASON_NONE)
                proposed.emplace(id, std::make_pair(reason, std::string("b: TRANS_DOOR ") + what));
        }

        // (c) DUMMY or SCRIPT_EFFECT teleports the effect rule cannot see: a name or script that reads as one, or an EverQuest dummy type.  Any spell
        // with a DUMMY or SCRIPT_EFFECT and no decisive effect is read (wider than 2.10's "DUMMY-only"; "only" says whether every effect is one)
        if (hasScripted && rule != UTILITY_DECISIVE)
        {
            std::string matched;
            uint32 reason = 0;
            std::string const name = CensusLower(info->SpellName[0] ? info->SpellName[0] : "");
            for (char const* word : CENSUS_TELEPORT_WORDS)
                if (CensusWordStart(name, word))
                {
                    matched = Acore::StringFormat("name '{}'", word);
                    reason = 3;
                    break;
                }
            SpellScriptsBounds const bounds = sObjectMgr->GetSpellScriptsBounds(id);
            for (auto itr = bounds.first; itr != bounds.second && matched.empty(); ++itr)
            {
                std::string const script = CensusLower(sObjectMgr->GetScriptName(itr->second));
                for (char const* word : CENSUS_TELEPORT_WORDS)
                    if (script.find(word) != std::string::npos)
                    {
                        matched = "script " + script;
                        reason = 3;
                        break;
                    }
            }
            if (world == MW_WORLD_NORRATH)
                for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
                {
                    SpellEffectInfo const& effect = info->Effects[i];
                    if (effect.Effect != SPELL_EFFECT_DUMMY)
                        continue;
                    for (CensusDummyType const& type : CENSUS_EQ_DUMMY_TYPES)
                        if (effect.MiscValue == type.type)
                        {
                            matched += Acore::StringFormat("{}EverQuest dummy type {} ({})", matched.empty() ? "" : "; ", type.type, type.name);
                            reason = type.reason;       // the dummy type is the surer sign: its Reason wins over a name's
                        }
                }
            if (!matched.empty())
            {
                sectionC.push_back(Acore::StringFormat("c {}: {}; only DUMMY/SCRIPT_EFFECT {}; {} -> {}", label, matched, onlyScripted ? "yes" : "no", effects,
                    verdict));
                if (excluded == REASON_NONE)
                    proposed.emplace(id, std::make_pair(reason, "c: " + matched));
            }
        }

        // (e) the target types with no target mode (NO_KIND), for spells nothing else excludes
        if (excluded == REASON_NONE && GetTargetKind(info) == KIND_NONE)
        {
            ++noModeCount;
            noMode[FirstTargetA(info)].push_back(id);
        }
    }

    std::string const totals = Acore::StringFormat("MWLink utility census world {} totals: class {} decisive {} plain {} kept {} transdoor {} portal {} ritual {} "
        "trap {} otherdoor {} scripted {} proposed {} nomode {} byid {}", uint32(world), classSpells, decisive, plain, kept, portals + rituals + traps + otherDoors,
        portals, rituals, traps, otherDoors, uint32(sectionC.size()), uint32(proposed.size()), noModeCount, uint32(onList.size()));

    lines.push_back(Acore::StringFormat("MWLink utility census, world {} ({}): {} class spells of {} classes ({})", uint32(world), MWWorlds::GetWorldName(world),
        classSpells, uint32(classes.size()), classNames.empty() ? std::string("none") : classNames));
    lines.push_back(Acore::StringFormat("(a) the effect rule (PLAN-29L 2.11): {} decisive, {} plain; {} borderline kept (a TELEPORT_UNITS elsewhere, or a plain effect beside another)",
        decisive, plain, kept));
    lines.insert(lines.end(), sectionA.begin(), sectionA.end());
    lines.push_back(Acore::StringFormat("(b) TRANS_DOOR: {} ({} portal, {} ritual, {} trap, {} other)", portals + rituals + traps + otherDoors, portals, rituals,
        traps, otherDoors));
    lines.insert(lines.end(), sectionB.begin(), sectionB.end());
    lines.push_back(Acore::StringFormat("(c) DUMMY or SCRIPT_EFFECT teleports, binds and tracking (name, script or EverQuest dummy type): {}", uint32(sectionC.size())));
    lines.insert(lines.end(), sectionC.begin(), sectionC.end());
    lines.push_back(Acore::StringFormat("(d) proposed MWLinkExclusion.dbc rows (converter MWLinkExclusionDBC.AddRows), spells nothing excludes yet: {}",
        uint32(proposed.size())));
    for (auto const& [spellId, row] : proposed)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        lines.push_back(Acore::StringFormat("d AddRow({}, {}); // {} ({})", spellId, row.first, info && info->SpellName[0] ? info->SpellName[0] : "?", row.second));
    }
    lines.push_back(Acore::StringFormat("(e) no target mode (NO_KIND), spells nothing else excludes: {} in {} target types", noModeCount, uint32(noMode.size())));
    for (auto const& [targetType, spells] : noMode)
    {
        std::string ids;
        for (size_t i = 0; i < spells.size() && i < CENSUS_NO_MODE_IDS; ++i)
            ids += (ids.empty() ? "" : " ") + std::to_string(spells[i]);
        lines.push_back(Acore::StringFormat("e type {}: {} spell(s): {}{}", targetType, uint32(spells.size()), ids, spells.size() > CENSUS_NO_MODE_IDS ? " ..." : ""));
    }
    lines.push_back(Acore::StringFormat("(id) on MWLinkExclusion.dbc now: {}", uint32(onList.size())));
    lines.insert(lines.end(), onList.begin(), onList.end());
    lines.push_back(totals);
    LOG_INFO(LOG_NAME, "{}", totals);
    return lines;
}

// ====================================================================== bars

namespace
{
    // Adds the tokens of the whole SET_REFILL_MS steps since refillMs; a remainder carries over to the next count.  29-L T2: one bucket's fields, so
    // 0x565's save bucket (saveTokens, saveRefillMs) shares the code and the numbers of 0x562's (setTokens, setRefillMs)
    void RefillTokens(uint32& tokens, uint64& refillMs, uint64 now)
    {
        if (tokens >= SET_BUCKET_TOKENS || now < refillMs)
        {
            tokens = std::min(tokens, SET_BUCKET_TOKENS);
            refillMs = now;
            return;
        }
        uint64 const steps = (now - refillMs) / SET_REFILL_MS;
        tokens = uint32(std::min<uint64>(SET_BUCKET_TOKENS, tokens + steps));
        if (tokens >= SET_BUCKET_TOKENS)
            refillMs = now;
        else
            refillMs += steps * SET_REFILL_MS;
    }

    // The owed echo from the player's update, once a token is back.  Not while a game form is on (its bar holds no links, review S1): the debt stays
    // and the form-end resend (SendActionButtons -> SendActionLinks) pays it
    void EchoOwedTick(Player* player)
    {
        LinkState* st = FindState(player);
        if (!st)
            return;
        st->echoEventPending = false;               // review N1: first, so a later refusal can always schedule again
        if (!player->IsInWorld() || !st->echoOwed)
            return;
        if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
        {
            LOG_DEBUG(LOG_NAME, "0x563 owed to {} ({}): a game form is on, it rides the form-end resend", player->GetName(), player->GetGUID().GetCounter());
            return;
        }
        LOG_DEBUG(LOG_NAME, "0x563 owed to {} ({}): sent from the update (a token is back)", player->GetName(), player->GetGUID().GetCounter());
        MWAbilityLink::SendActionLinks(player);
    }

    // A set refused for rate: one echo is owed; the update sends it when the next token is back, unless a handled set's echo pays it first
    void OweEcho(Player* player, LinkState* st, uint64 now)
    {
        st->echoOwed = true;
        if (st->echoEventPending)
            return;
        st->echoEventPending = true;
        uint64 const delay = st->setRefillMs + SET_REFILL_MS > now ? st->setRefillMs + SET_REFILL_MS - now : 1;
        player->m_Events.AddEventAtOffset([player]() { EchoOwedTick(player); }, Milliseconds(delay));
    }
}

bool MWAbilityLink::SetLink(Player* player, uint8 button, uint32 trigger, uint32 partner, bool fromClient, std::string& why)
{
    if (!IsEnabled())
    {
        why = "Ability Links are off (MW.AbilityLink.Enable = 0)";
        return false;
    }
    LinkState* st = GetState(player);
    uint64 const now = NowMs();
    if (fromClient)
    {
        RefillTokens(st->setTokens, st->setRefillMs, now);
        if (!st->setTokens)
        {
            OweEcho(player, st, now);
            why = SET_REFUSED_TOO_FAST;
            return false;
        }
        --st->setTokens;
    }
    if (button >= MAX_LINK_BUTTON)
    {
        why = Acore::StringFormat("button {} is not 0-119", uint32(button));
        return false;
    }
    if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
    {
        why = "a game form is on: its bar holds no links";
        return false;
    }
    ActionButton const* actionButton = player->GetActionButton(button);
    if (!actionButton || actionButton->GetType() != ACTION_BUTTON_SPELL || actionButton->GetAction() != trigger || !trigger)
    {
        why = Acore::StringFormat("button {} does not hold the spell {}", uint32(button), SpellLabel(trigger));
        return false;
    }
    if (partner && !CheckPair(player, trigger, partner, false, why))
        return false;

    if (!player->SetActionButtonLink(button, partner))
    {
        why = Acore::StringFormat("button {} is empty", uint32(button));
        return false;
    }
    LOG_INFO(LOG_NAME, "Link on {} ({}) button {}: {} -> {}", player->GetName(), player->GetGUID().GetCounter(), uint32(button), trigger, partner);
    return true;
}

void MWAbilityLink::SendActionLinks(Player const* player)
{
    if (!player || !IsEnabled())
        return;

    // 29-E2b: this 0x563 carries the whole state, so it pays an echo owed for a set refused for rate
    if (LinkState* st = FindState(player))
        st->echoOwed = false;

    std::vector<std::pair<uint8, uint32>> links;
    for (auto const& [button, actionButton] : player->GetActionButtons())
        if (button < MAX_LINK_BUTTON && actionButton.uState != ACTIONBUTTON_DELETED && actionButton.linkSpell &&
            actionButton.GetType() == ACTION_BUTTON_SPELL)
            links.emplace_back(button, actionButton.linkSpell);

    WorldPacket data(SMSG_MW_ACTION_LINKS, 3 + 5 * links.size());
    data << uint8(1);                               // version
    data << uint8(player->GetActiveSpec());
    data << uint8(links.size());                    // at most 120
    for (auto const& [button, partner] : links)
        data << uint8(button) << uint32(partner);
    player->SendDirectMessage(&data);
}

void MWAbilityLink::SendLinkState(Player* player, uint8 kind, uint8 result, uint8 castCount, uint32 trigger, uint32 partner, uint32 jointMs,
    Timing const* timing)
{
    if (!player || !IsEnabled())
        return;

    LinkState const* st = FindState(player);
    uint64 const now = NowMs();
    uint32 const cooldownLeft = st && st->cooldownUntilMs > now ? uint32(st->cooldownUntilMs - now) : 0;
    uint32 const cooldownTotal = st && st->cooldownTotalMs ? st->cooldownTotalMs : GetLinkCooldownMs(player);

    // 30 bytes (PLAN.md contract 8), 39 with 29-L C2's tail (an append: a reader of 30 leaves it unread)
    WorldPacket data(SMSG_MW_ABILITY_LINK_STATE, 39);
    data << uint8(1);                               // version
    data << uint8(kind);                            // 1 login, 2 press result, 3 cooldown reset, 4 settings saved (29-L T2)
    data << uint32(cooldownLeft);
    data << uint32(cooldownTotal);
    data << uint8(castCount);
    data << uint32(trigger);
    data << uint32(partner);
    data << uint8(result);
    data << uint32(jointMs);
    // 29-L T2: the character's settings (the row, or the world settings when it has none); kind 4 echoes a save
    ApparitionValues const values = CurrentValues(st);
    data << uint8(values.mode);
    data << uint8(values.entryFlare);
    data << uint8(values.exitFlare);
    data << uint8(values.scalePct);
    data << uint8(values.opacityPct);
    data << uint8(0);                               // joint kind (Revision 1; 0 = a cast pair)
    // MergedWorlds 29-L C2 (PLAN-29L 2.3, 2.5): the press's plan; zeros for kinds 1, 3, 4 and a press that went alone before the plan
    data << uint8(timing ? timing->mode : TIMING_NONE);         // 0 none, 1 blend, 2 align, 3 instant pair
    data << uint32(timing ? timing->startDelayMs : 0);         // the partner's start after the press (align: J - P)
    data << uint32(timing ? timing->surcharge : 0);            // the blend's surcharge, of the partner's power
    if (data.size() != 39)
        LOG_ERROR(LOG_NAME, "SMSG_MW_ABILITY_LINK_STATE built with {} bytes, not 39", data.size());
    player->SendDirectMessage(&data);
}

// ====================================================================== the press

bool MWAbilityLink::StoreIntent(Player* player, uint8 castCount, uint32 trigger, uint32 partner, uint8 button, bool armed, std::string& why)
{
    if (!IsEnabled())
    {
        why = "Ability Links are off";
        return false;
    }
    if (button == LINK_SOURCE_MACRO)
    {
        why = "a macro or CastLinkedSpellByName source (macro presses: 29-L T4)";
        return false;
    }
    if (button >= MAX_LINK_BUTTON)
    {
        why = Acore::StringFormat("source {} is not a button 0-119", uint32(button));
        return false;
    }
    ActionButton const* actionButton = player->GetActionButton(button);
    if (!actionButton || actionButton->GetType() != ACTION_BUTTON_SPELL || actionButton->GetAction() != trigger || !partner ||
        actionButton->linkSpell != partner)
    {
        why = Acore::StringFormat("button {} does not hold {} linked with {}", uint32(button), trigger, partner);
        return false;
    }

    LinkState* st = GetState(player);
    st->intentValid = true;
    st->intentArmed = armed;
    st->intentCastCount = castCount;
    st->intentTrigger = trigger;
    st->intentPartner = partner;
    st->intentButton = button;
    st->intentMs = NowMs();
    LOG_DEBUG(LOG_NAME, "Intent of {} ({}): {} cast count {} trigger {} partner {} button {}", player->GetName(), player->GetGUID().GetCounter(),
        armed ? "armed (.mwlink arm, any cast count, 30 s)" : "0x561", uint32(castCount), trigger, partner, uint32(button));
    return true;
}

void MWAbilityLink::OnCalcCastTime(Spell* spell, int32& castTime)
{
    Player* player = PlayerCaster(spell);
    if (!player)
        return;
    LinkState* st = FindState(player);
    if (!st)
        return;

    // A record whose trigger is no longer cast ends here; one still casting is kept (an off-GCD cast beside it does not end it)
    DropStaleActive(player, st);

    if (!st->intentValid)
        return;

    // Spec 3.4 step 2: the intent is taken by this cast or dropped, whatever the outcome
    st->intentValid = false;
    uint64 const now = NowMs();
    uint64 const age = now - std::min(now, st->intentMs);
    SpellInfo const* triggerInfo = spell->GetSpellInfo();
    if (triggerInfo->Id != st->intentTrigger || (!st->intentArmed && spell->m_cast_count != st->intentCastCount) ||
        age > (st->intentArmed ? ARM_FRESH_MS : INTENT_FRESH_MS))
    {
        LOG_INFO(LOG_NAME, "Intent of {} ({}) dropped by cast {} count {} ({} ms old; intent {} count {})", player->GetName(), player->GetGUID().GetCounter(),
            triggerInfo->Id, uint32(spell->m_cast_count), age, st->intentTrigger, uint32(st->intentCastCount));
        return;
    }

    // A new press while an earlier joint cast is still current: the new cast interrupts it, so the earlier one ends here
    if (st->activeValid)
        FinishActive(player, st, RESULT_INTERRUPTED, "a new press replaced it");

    uint32 const partner = st->intentPartner;
    std::string why;
    Timing timing;
    uint8 const result = Decide(player, spell, partner, castTime, timing, why);

    st->activeValid = true;
    st->activeAnnounced = false;
    st->activeSpell = spell;
    st->activeCastCount = spell->m_cast_count;
    st->activeTrigger = triggerInfo->Id;
    st->activePartner = partner;
    st->activeButton = st->intentButton;
    st->activeResult = result;
    st->activePressMs = now;
    st->activeTarget = spell->m_targets.GetUnitTargetGUID();
    st->activeJointMs = 0;
    st->activeTriggerMs = uint32(std::max(castTime, 0));
    st->activeTiming = timing;
    st->activePartnerStarted = false;
    ++st->activeSerial;
    st->lastWhy = why;

    if (result == RESULT_LINKED)
    {
        // MergedWorlds 29-L C2 (PLAN-29L 2.3): the trigger's cast time becomes the plan's joint time (a blend: the average; an align: the longer, so
        // an instant trigger becomes a J-long cast that lets the instant go at the end; an instant pair: 0, the trigger is cast inside its prepare)
        castTime = int32(timing.jointMs);
        st->activeJointMs = timing.jointMs;
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} linked, {}; {} now {}", player->GetName(), player->GetGUID().GetCounter(), triggerInfo->Id, partner,
            DescribeTiming(timing), PowerLabel(timing.triggerPower), CurrentPower(player, Powers(timing.triggerPower)));
    }
    else
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} goes alone, code {} ({}): {}", player->GetName(), player->GetGUID().GetCounter(), triggerInfo->Id,
            partner, uint32(result), ResultName(result), why);
}

void MWAbilityLink::OnPrepare(Spell* spell)
{
    Player* player = PlayerCaster(spell);
    if (!player)
        return;
    LinkState* st = FindState(player);
    if (!st || st->castingPartner || !st->activeValid || st->activeAnnounced || st->activeSpell != spell ||
        spell->GetSpellInfo()->Id != st->activeTrigger)
        return;

    // The prepare went through: its SMSG_SPELL_START (with the joint time) is out.  0x564 follows it (PLAN-DRAFT 4.5 step 2b, an accepted departure)
    AnnouncePress(player, st);

    if (st->activeResult != RESULT_LINKED)
    {
        DebugChat(player, Acore::StringFormat("{} goes alone, code {} ({}): {}", SpellLabel(st->activeTrigger), uint32(st->activeResult),
            ResultName(st->activeResult), st->lastWhy));
        st->activeValid = false;
        ++st->activeSerial;
        return;
    }

    // MergedWorlds 29-L C2 (PLAN-29L 2.3): the partner's start, which summons the apparition (29-E1 did it here, at the press).  A blended pair
    // and an aligned one with no delay start now; an aligned delay starts on StartTick; an aligned instant partner (delay = joint) starts at the
    // finish, in OnCast, so its start never races the trigger's own end
    Timing const& timing = st->activeTiming;
    uint32 const serial = st->activeSerial;
    if (timing.mode != TIMING_ALIGN || timing.startDelayMs == 0)
        StartPartner(player, st, st->activeJointMs, "the press");
    else if (timing.startDelayMs < st->activeJointMs)
        player->m_Events.AddEventAtOffset([player, serial]() { StartTick(player, serial); }, Milliseconds(timing.startDelayMs));
    else
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {}: the instant partner starts at the finish (+{} ms)", player->GetName(), player->GetGUID().GetCounter(),
            st->activeTrigger, st->activePartner, timing.startDelayMs);

    // Design check S1: the final step when neither the cast nor the cancel hook takes the record (the trigger failed at its finish)
    player->m_Events.AddEventAtOffset([player, serial]() { ExpiryTick(player, serial); }, Milliseconds(st->activeJointMs + EXPIRY_GRACE_MS));
}

void MWAbilityLink::OnCancel(Spell* spell)
{
    Player* player = PlayerCaster(spell);
    if (!player)
        return;
    LinkState* st = FindState(player);
    if (!st || st->castingPartner || !st->activeValid || st->activeSpell != spell || spell->GetSpellInfo()->Id != st->activeTrigger ||
        spell->m_cast_count != st->activeCastCount)
        return;
    // Lane Two rig 2026-12-09: stock Spell::update cancels a cast whose unit target is gone (despawned, or out of the world); that is the
    // trigger failing for its target, code 10 like the expiry step, not an interrupt
    if (!spell->m_targets.GetUnitTargetGUID().IsEmpty())
    {
        Unit* target = spell->m_targets.GetUnitTarget();
        if (!target || !target->IsInWorld() || !target->IsAlive())
        {
            FinishActive(player, st, RESULT_PARTNER_FAILED, "the trigger did not finish (its target died or was lost)");
            return;
        }
    }
    // Spec 3.5: an interrupt stops both, nothing of the partner is paid, the link cooldown does not start
    FinishActive(player, st, RESULT_INTERRUPTED, "the joint cast was interrupted");
}

void MWAbilityLink::OnCast(Spell* spell)
{
    Player* player = PlayerCaster(spell);
    if (!player)
        return;
    LinkState* st = FindState(player);
    if (!st || st->castingPartner || !st->activeValid || st->activeSpell != spell || spell->GetSpellInfo()->Id != st->activeTrigger ||
        spell->m_cast_count != st->activeCastCount)
        return;

    // MergedWorlds 29-L C2 (PLAN-29L 2.3, Q-R7): an instant pair's trigger is cast inside its own prepare, before OnSpellPrepare: the press is
    // announced here and its partner goes right after it
    if (!st->activeAnnounced && st->activeResult == RESULT_LINKED && st->activeTiming.mode == TIMING_INSTANT_PAIR)
        AnnouncePress(player, st);

    if (!st->activeAnnounced || st->activeResult != RESULT_LINKED)
    {
        // Cast inside its own prepare (a module set the time to 0 after the decision): nothing was announced, so the trigger simply went alone
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} cast before its start was announced: goes alone", player->GetName(), player->GetGUID().GetCounter(),
            st->activeTrigger);
        st->activeValid = false;
        ++st->activeSerial;
        return;
    }

    // MergedWorlds 29-L C2: the partner's start, if it has not run (an aligned instant partner, the instant pair, or a start tick not yet run)
    StartPartner(player, st, 0, "the finish");

    // The record ends here, before the nested cast (whose own hooks fire inside it)
    uint8 const castCount = st->activeCastCount;
    uint32 const trigger = st->activeTrigger;
    uint32 const partner = st->activePartner;
    uint32 const jointMs = st->activeJointMs;
    uint32 const triggerMs = st->activeTriggerMs;
    uint64 const press = st->activePressMs;
    ObjectGuid const targetGuid = st->activeTarget;
    Timing const timing = st->activeTiming;
    st->activeValid = false;
    ++st->activeSerial;
    // 29-L C2: the partner's power before its share (the trigger's cost is already taken: Spell.cpp TakePower before OnSpellCast)
    Powers const partnerPower = Powers(timing.partnerPower);
    uint32 const powerBefore = CurrentPower(player, partnerPower);

    SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(partner);
    Unit* target = ObjectAccessor::GetUnit(*player, targetGuid);
    std::string why;
    bool ok = true;
    // Spec 3.5 finish: the partner's target, range and power again; design check M3: the partner still castable (a lock or class switch can land
    // between the press and here)
    if (!partnerInfo || !player->HasActiveSpell(partner))
    {
        why = SpellLabel(partner) + " is no longer castable (unlearned, locked or dormant)";
        ok = false;
    }
    else if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
    {
        why = "a game form is on";
        ok = false;
    }
    else if (!target || !target->IsAlive() || !player->IsValidAttackTarget(target, partnerInfo))
    {
        why = "the target is gone, dead or no longer an enemy";
        ok = false;
    }
    else if (!InPartnerRange(player, target, partnerInfo, why))
        ok = false;
    else if (!HasCosts(player, timing, true, why))
        ok = false;

    Creature* apparition = FindApparition(player, st);
    uint8 code = RESULT_PARTNER_FAILED;
    bool releaseSent = false;       // 0x566 kind 3: the clients play the release animation from here
    uint32 surchargeTaken = 0;      // 29-L C2: what this finish took beyond the two spells' own costs
    if (ok)
    {
        if (apparition)
        {
            SendApparition(player, st, APPARITION_PARTNER_CAST, apparition->GetGUID(), partner, trigger, jointMs, 0);
            releaseSent = true;
        }

        // MergedWorlds 29-L C2 (PLAN-29L 2.3, Q-R4): a blended pair's surcharge is taken just before the partner's cast (HasCosts above checked
        // cP + surcharge); the partner then pays its own cost in its cast
        if (timing.surcharge)
        {
            player->ModifyPower(partnerPower, -int32(timing.surcharge));
            surchargeTaken = timing.surcharge;
        }

        st->castingPartner = true;
        SpellCastResult const castResult = player->CastSpell(target, partner,
            TriggerCastFlags(TRIGGERED_IGNORE_GCD | TRIGGERED_IGNORE_CAST_IN_PROGRESS | TRIGGERED_CAST_DIRECTLY));
        st->castingPartner = false;

        if (castResult == SPELL_CAST_OK)
        {
            code = RESULT_WENT;
            uint32 const cooldown = GetLinkCooldownMs(player);
            st->cooldownTotalMs = cooldown;
            st->cooldownUntilMs = NowMs() + cooldown;
        }
        else
        {
            why = Acore::StringFormat("the partner's cast did not go (SpellCastResult {})", uint32(castResult));
            // 29-L C2 (C2-NOTES Q3): a partner that did not go after the surcharge was taken gives it back, unless the trigger was shortened
            // (Q-R6 below keeps it as part of the whole total)
            if (surchargeTaken && jointMs >= triggerMs)
            {
                player->ModifyPower(partnerPower, int32(surchargeTaken));
                why += Acore::StringFormat(" (surcharge {} given back)", surchargeTaken);
                surchargeTaken = 0;
            }
        }
    }

    // Review S3 (decided by the Integrator 2026-12-09): a trigger cast at the joint time that was shorter than its own has used the link, so the
    // link cooldown starts even when the partner is refused or fails here (no free haste from a refused partner).  29-L C2: only a blend shortens
    // a trigger (an align never does: J = max(T, P))
    if (code != RESULT_WENT && jointMs < triggerMs)
    {
        uint32 const cooldown = GetLinkCooldownMs(player);
        st->cooldownTotalMs = cooldown;
        st->cooldownUntilMs = NowMs() + cooldown;
        why += Acore::StringFormat(" (the trigger was shortened {} -> {} ms: the link cooldown starts)", triggerMs, jointMs);
        // MergedWorlds 29-L C2 (PLAN-29L 2.8 Q-R6): ... and the whole blended total is paid, whether or not the partner went: the partner's share and
        // the surcharge not yet taken, at most what the player has (a shortfall is logged, never owed)
        if (timing.mode == TIMING_BLEND)
        {
            uint32 const owed = timing.partnerCost + (timing.surcharge - surchargeTaken);
            uint32 const have = CurrentPower(player, partnerPower);
            uint32 const take = std::min(owed, have);
            if (take)
                player->ModifyPower(partnerPower, -int32(take));
            surchargeTaken += take;
            why += Acore::StringFormat(" (Q-R6: the blended total is paid: {} more {}{})", take, PowerLabel(timing.partnerPower),
                take < owed ? Acore::StringFormat(", {} short", owed - take) : std::string());
        }
    }

    // Review S4: the nested cast ran arbitrary spell and script code; the target is looked up again by guid
    target = ObjectAccessor::GetUnit(*player, targetGuid);

    st->lastResult = code;
    st->lastWhy = why;
    SendLinkState(player, STATE_PRESS, code, castCount, trigger, partner, jointMs, &timing);
    LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} at the finish: code {} ({}){}{}", player->GetName(), player->GetGUID().GetCounter(), trigger, partner,
        uint32(code), ResultName(code), why.empty() ? "" : ": ", why);
    // 29-L C2: the costs at the finish, for the proof (the partner's power before its share and after everything: cP + surcharge when it went)
    LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} costs at the finish: {}; {} before {} after {}, extra taken {}", player->GetName(),
        player->GetGUID().GetCounter(), trigger, partner, DescribeTiming(timing), PowerLabel(timing.partnerPower), powerBefore,
        CurrentPower(player, partnerPower), surchargeTaken);
    if (code != RESULT_WENT)
        DebugChat(player, Acore::StringFormat("{} went alone at the finish, code {}: {}", SpellLabel(trigger), uint32(code), why));

    // The apparition casts with the player, then stays until max(press + MinFormTime, max(now, GCD end) + Linger, now + ReleaseHoldMs)
    apparition = FindApparition(player, st);
    if (apparition)
    {
        apparition->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
        if (code == RESULT_WENT)
            if (uint32 emote = uint32(GetInt(SETTING_CAST_EMOTE)))
                apparition->HandleEmoteCommand(emote);
        if (releaseSent)
        {
            // 29-E2c rig defect D1 (deploy13 RESULTS.md): once kind 3 is out the apparition neither moves nor turns until it leaves, so the clients
            // play the release (cast kit anim 53) in place.  A follow or a facing spline here made it run (anim 5) and shuffle (anim 11) instead,
            // and the client's watch left after 300 ms without 53.  It already faces the target from its create (S2) or its re-use; any motion
            // still running is stopped.  Nothing else moves it during the hold: no follow was started (S2), the owner's movement reaches it only
            // through a follow, the leave and the push lambdas move nothing, and a re-dress happens only in a new press's SummonOrReuse, whose own
            // placement then applies
            apparition->GetMotionMaster()->Clear();
            apparition->StopMoving();
        }
        else
            // No release (the partner was refused before kind 3): the press is over, the player may move: follow
            PlaceApparition(player, st, apparition);
    }
    uint64 const now = NowMs();
    uint64 const gcdEnd = press + spell->GetSpellInfo()->StartRecoveryTime;
    uint64 leaveAt = std::max<uint64>(press + uint64(GetInt(SETTING_MIN_FORM_TIME)), std::max(now, gcdEnd) + uint64(GetInt(SETTING_LINGER)));
    if (code != RESULT_WENT)
        leaveAt = std::max<uint64>(press + uint64(GetInt(SETTING_MIN_FORM_TIME)), now);
    // 29-E2c (PLAN.md 2.3, review R4): after kind 3 the server keeps the apparition ReleaseHoldMs (0-5000) for its release animation; Lane Two's
    // client leaves on its own watch before that, and kind 2 and the despawn go out at the end of the hold.  Keyed on kind 3 having gone, not on
    // code 12: a partner refused by CastSpell after kind 3 (code 10) still had its release played.  Logout, death, a class switch and a map change
    // still remove it at once (RemoveNow)
    if (releaseSent)
        leaveAt = std::max<uint64>(leaveAt, now + uint64(GetInt(SETTING_RELEASE_HOLD_MS)));
    ScheduleLeave(player, st, leaveAt);
}

void MWAbilityLink::ResetCooldown(Player* player)
{
    LinkState* st = GetState(player);
    st->cooldownUntilMs = 0;
    SendLinkState(player, STATE_COOLDOWN_RESET, st->lastResult == RESULT_NONE ? 0 : st->lastResult, 0, 0, 0, 0);
    LOG_INFO(LOG_NAME, "Link cooldown of {} ({}) reset", player->GetName(), player->GetGUID().GetCounter());
}

// ====================================================================== the apparition

namespace
{
    // .mwlink preview (values null: the character's settings, CurrentValues) and 29-L T2's 0x565 preview (the packet's values, for this preview only)
    bool PreviewWith(Player* player, uint32 ms, MWAbilityLink::ApparitionValues const* values, uint32 placeSpell, std::string& why)
    {
        if (!player->IsInWorld() || !player->FindMap())
        {
            why = "not in the world";
            return false;
        }
        // Review S1: a dead player (corpse or ghost) summons no living-looking copy that everyone around sees
        if (!player->IsAlive())
        {
            why = "dead";
            return false;
        }
        LinkState* st = GetState(player);
        if (st->activeValid && st->activeAnnounced && st->activeResult == MWAbilityLink::RESULT_LINKED)
        {
            why = "a joint cast is running";
            return false;
        }
        ms = std::clamp<uint32>(ms, 500, 60000);
        Unit* target = player->GetSelectedUnit();
        Creature* apparition = SummonOrReuse(player, st, 0, 0, 0, ms, ms + 1000, values ? *values : CurrentValues(st), placeSpell, target);
        if (!apparition)
        {
            why = "the apparition could not be summoned (see server.mwlink)";
            return false;
        }
        ScheduleLeave(player, st, NowMs() + ms);

        // The one-shot cast emote half way, as a joint cast would play it when the partner goes
        if (uint32 emote = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_CAST_EMOTE)))
        {
            ObjectGuid const guid = apparition->GetGUID();
            player->m_Events.AddEventAtOffset([player, guid, emote]()
            {
                if (!player->IsInWorld() || !player->FindMap())
                    return;
                LinkState const* state = FindState(player);
                if (!state || state->apparitionGuid != guid)
                    return;
                if (Creature* creature = ObjectAccessor::GetCreature(*player, guid))
                {
                    creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
                    creature->HandleEmoteCommand(emote);
                }
            }, Milliseconds(ms / 2));
        }
        return true;
    }
}

bool MWAbilityLink::Preview(Player* player, uint32 ms, uint32 placeSpell, std::string& why)
{
    return PreviewWith(player, ms, nullptr, placeSpell, why);
}

std::vector<std::string> MWAbilityLink::DescribeFlares()
{
    std::vector<std::string> lines;
    for (uint8 i = FLARE_FIRST; i <= FLARE_LAST; ++i)
        lines.push_back(Acore::StringFormat("  entry E{} {}: kit {} ({})", uint32(i), ENTRY_FLARES[i].name, ENTRY_FLARES[i].kit, ENTRY_FLARES[i].source));
    for (uint8 i = FLARE_FIRST; i <= FLARE_LAST; ++i)
        lines.push_back(Acore::StringFormat("  exit X{} {}: kit {} ({})", uint32(i), EXIT_FLARES[i].name, EXIT_FLARES[i].kit, EXIT_FLARES[i].source));
    int32 const entryKey = GetInt(SETTING_ENTRY_KIT);
    int32 const exitKey = GetInt(SETTING_EXIT_KIT);
    lines.push_back(Acore::StringFormat("  world keys: Apparition.EntryKit {}{}, Apparition.ExitKit {}{}; Apparition.EntryKitDelayMs {}", entryKey,
        entryKey ? " (overrides every entry flare)" : " (the flare's)", exitKey, exitKey ? " (overrides every exit flare)" : " (the flare's)",
        GetInt(SETTING_ENTRY_KIT_DELAY_MS)));
    return lines;
}

void MWAbilityLink::CountAreaGuardHit()
{
    AreaGuardHits.fetch_add(1, std::memory_order_relaxed);
}

uint32 MWAbilityLink::GetAreaGuardHits()
{
    return AreaGuardHits.load(std::memory_order_relaxed);
}

// ====================================================================== 29-L T2: the apparition settings

MWAbilityLink::ApparitionValues MWAbilityLink::ClampApparitionValues(uint8 mode, uint8 entryFlare, uint8 exitFlare, uint8 scalePct, uint8 opacityPct)
{
    ApparitionValues values;
    values.mode = mode > 1 ? 0 : mode;
    values.entryFlare = std::clamp<uint8>(entryFlare, FLARE_FIRST, FLARE_LAST);
    values.exitFlare = std::clamp<uint8>(exitFlare, FLARE_FIRST, FLARE_LAST);
    // 50-150, then the nearest step of 5 (a remainder of 3 or 4 rounds up): 52 -> 50, 53 -> 55; 148 -> 150 stays inside the range
    uint32 const scale = std::clamp<uint32>(scalePct, 50, 150);
    values.scalePct = uint8((scale + 2) / 5 * 5);
    values.opacityPct = std::min<uint8>(opacityPct, 100);
    return values;
}

void MWAbilityLink::LoadApparitionRow(Player* player, PreparedQueryResult result)
{
    if (!player || !result)
        return;
    Field* fields = result->Fetch();
    LinkState* st = GetState(player);
    // A row written by hand is clamped as 0x565 would clamp it
    st->settings = ClampApparitionValues(fields[0].Get<uint8>(), fields[1].Get<uint8>(), fields[2].Get<uint8>(), fields[3].Get<uint8>(),
        fields[4].Get<uint8>());
    st->settingsRow = true;
    LOG_DEBUG(LOG_NAME, "Apparition settings of {} ({}) loaded: mode {} entry flare {} exit flare {} scale {}% opacity {}%", player->GetName(),
        player->GetGUID().GetCounter(), uint32(st->settings.mode), uint32(st->settings.entryFlare), uint32(st->settings.exitFlare),
        uint32(st->settings.scalePct), uint32(st->settings.opacityPct));
}

MWAbilityLink::ApparitionValues MWAbilityLink::GetApparitionValues(Player const* player, bool* fromRow)
{
    LinkState const* st = player ? FindState(player) : nullptr;
    if (fromRow)
        *fromRow = st && st->settingsRow;
    return CurrentValues(st);
}

bool MWAbilityLink::SaveApparitionSettings(Player* player, ApparitionValues const& values, std::string& why)
{
    LinkState* st = GetState(player);
    RefillTokens(st->saveTokens, st->saveRefillMs, NowMs());
    if (!st->saveTokens)
    {
        why = SAVE_REFUSED_TOO_FAST;
        return false;
    }
    --st->saveTokens;

    // Its own async write at once (as SetWorldIdentity), not with the character's save
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_APPARITION);
    stmt->SetData(0, player->GetGUID().GetCounter());
    stmt->SetData(1, values.mode);
    stmt->SetData(2, values.entryFlare);
    stmt->SetData(3, values.exitFlare);
    stmt->SetData(4, values.scalePct);
    stmt->SetData(5, values.opacityPct);
    CharacterDatabase.Execute(stmt);

    st->settings = values;
    st->settingsRow = true;
    LOG_INFO(LOG_NAME, "Apparition settings of {} ({}) saved: mode {} entry flare {} exit flare {} scale {}% opacity {}%", player->GetName(),
        player->GetGUID().GetCounter(), uint32(values.mode), uint32(values.entryFlare), uint32(values.exitFlare), uint32(values.scalePct),
        uint32(values.opacityPct));
    SendLinkState(player, STATE_SETTINGS_SAVED, 0, 0, 0, 0, 0);
    return true;
}

bool MWAbilityLink::PreviewApparitionSettings(Player* player, ApparitionValues const& values, std::string& why)
{
    LinkState const* st = FindState(player);
    uint64 const now = NowMs();
    // Q6's words, in its order
    if (player->IsInCombat())
        why = "in combat";
    else if (!player->IsAlive())                            // review S1: right after "in combat" in Q6's list
        why = "dead";
    else if (st && st->lastPreviewMs && now < st->lastPreviewMs + SETTINGS_PREVIEW_RATE_MS)
        why = "too soon (5 s)";
    else if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
        why = "in a game form";
    else if (st && st->activeValid && st->activeAnnounced && st->activeResult == RESULT_LINKED)
        why = "a joint cast is running";
    if (!why.empty())
    {
        LOG_INFO(LOG_NAME, "0x565 preview of {} ({}) refused: {}", player->GetName(), player->GetGUID().GetCounter(), why);
        return false;
    }
    if (!PreviewWith(player, SETTINGS_PREVIEW_MS, &values, 0, why))
    {
        LOG_INFO(LOG_NAME, "0x565 preview of {} ({}) refused: {}", player->GetName(), player->GetGUID().GetCounter(), why);
        return false;
    }
    GetState(player)->lastPreviewMs = now;
    LOG_INFO(LOG_NAME, "0x565 preview of {} ({}): mode {} entry flare {} exit flare {} scale {}% opacity {}% for {} ms (not saved)", player->GetName(),
        player->GetGUID().GetCounter(), uint32(values.mode), uint32(values.entryFlare), uint32(values.exitFlare), uint32(values.scalePct),
        uint32(values.opacityPct), SETTINGS_PREVIEW_MS);
    return true;
}

void MWAbilityLink::RemoveNow(Player* player, char const* reason)
{
    LinkState* st = FindState(player);
    if (!st)
        return;
    st->intentValid = false;
    if (st->activeValid)
    {
        bool const wasLinked = st->activeAnnounced && st->activeResult == RESULT_LINKED;
        if (wasLinked)
            SendLinkState(player, STATE_PRESS, RESULT_INTERRUPTED, st->activeCastCount, st->activeTrigger, st->activePartner, st->activeJointMs,
                &st->activeTiming);
        st->activeValid = false;
        ++st->activeSerial;
    }
    if (st->apparitionGuid.IsEmpty())
        return;

    ObjectGuid const guid = st->apparitionGuid;
    Creature* creature = FindApparition(player, st);
    SendApparition(player, st, APPARITION_LEAVE, guid, st->apparitionShown, st->apparitionTrigger, st->apparitionJointMs, 0);
    if (creature)
        creature->DespawnOrUnsummon(0ms);
    LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) removed at once: {}{}", guid.ToString(), player->GetName(), player->GetGUID().GetCounter(), reason,
        creature ? "" : " (not found on the map; its backstop removes it)");
    st->apparitionGuid.Clear();
    st->leavingGuid.Clear();
    ++st->apparitionGeneration;
    st->leavePending = false;
    ++st->leaveToken;
}

void MWAbilityLink::OnMapChanged(Player* player)
{
    // The creature stayed on the old map (OnPlayerBeforeTeleport removes it before a far teleport; a missed one ends on its backstop)
    LinkState* st = FindState(player);
    if (!st)
        return;
    st->intentValid = false;
    st->activeValid = false;
    ++st->activeSerial;
    if (!st->apparitionGuid.IsEmpty())
        LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) forgotten at a map change", st->apparitionGuid.ToString(), player->GetName(),
            player->GetGUID().GetCounter());
    st->apparitionGuid.Clear();
    st->leavingGuid.Clear();
    ++st->apparitionGeneration;
    st->leavePending = false;
    ++st->leaveToken;
}

void MWAbilityLink::OnLogin(Player* player)
{
    // 0x564 kind 1 after the bars and their 0x563 (result 0 carries nothing at a login)
    SendLinkState(player, STATE_LOGIN, 0, 0, 0, 0, 0);
}

// Review R2: no guid -> owner index.  The entry band first (cheap), then the summoner, confirmed by the summoner's own state naming this guid
bool MWAbilityLink::BuildApparitionMirrorData(Creature const* creature, WorldPacket& data)
{
    if (!creature || !IsApparitionEntry(creature->GetEntry()))
        return false;
    TempSummon const* summon = creature->ToTempSummon();
    if (!summon)
        return false;
    Player* owner = ObjectAccessor::FindPlayer(summon->GetSummonerGUID());
    // Review N2: creature low guids are per map, so an orphan left on the owner's old map (OnMapChanged forgets it; its backstop removes it) could
    // share its guid with the owner's new apparition: only one on the owner's map is answered
    if (!owner || owner->FindMap() != creature->FindMap())
        return false;
    LinkState const* st = FindState(owner);
    if (!st || (st->apparitionGuid != creature->GetGUID() && st->leavingGuid != creature->GetGUID()))
        return false;
    BuildMirrorData(owner, creature, st, data);
    return true;
}

// ====================================================================== .mwlink info

std::vector<std::string> MWAbilityLink::DescribePlayer(Player* player)
{
    std::vector<std::string> lines;
    LinkState const* st = FindState(player);
    uint64 const now = NowMs();

    auto classLine = [](char const* name, MWActiveClass const& slot)
    {
        if (!slot.IsSet())
            return Acore::StringFormat("{} none", name);
        return Acore::StringFormat("{} world {} class {} ({}) level {}", name, uint32(slot.cls.world), uint32(slot.cls.id),
            slot.info ? slot.info->Name : std::string("?"), uint32(slot.level));
    };
    lines.push_back(Acore::StringFormat("Ability Links of {}: MW.AbilityLink.Enable {}, spec {}, game form world {}", player->GetName(),
        GetInt(SETTING_ENABLE), uint32(player->GetActiveSpec()), uint32(player->GetGameFormWorld())));
    lines.push_back(classLine("Primary", player->GetPrimaryClass()) + "; " + classLine("Secondary", player->GetSecondaryClass()) + "; " +
        classLine("Bonus", player->GetBonusClass()));

    uint32 count = 0;
    for (auto const& [button, actionButton] : player->GetActionButtons())
    {
        if (actionButton.uState == ACTIONBUTTON_DELETED || !actionButton.linkSpell)
            continue;
        ++count;
        lines.push_back(Acore::StringFormat("  button {} (action slot {}): {} -> {}; owner worlds {} / {}; partner castable now: {}", uint32(button),
            uint32(button) + 1, SpellLabel(actionButton.GetAction()), SpellLabel(actionButton.linkSpell),
            uint32(GetOwnerWorld(player, actionButton.GetAction())), uint32(GetOwnerWorld(player, actionButton.linkSpell)),
            player->HasActiveSpell(actionButton.linkSpell) ? "yes" : "no"));
    }
    if (!count)
        lines.push_back("  no linked buttons (.mwlink set <button> <partner>)");

    // 29-L T2: the character's apparition settings (before the no-state return: a character without a row or a press still has them)
    ApparitionValues const settings = CurrentValues(st);
    lines.push_back(Acore::StringFormat("  apparition settings: mode {} entry flare {} exit flare {} scale {}% opacity {}% ({})", uint32(settings.mode),
        uint32(settings.entryFlare), uint32(settings.exitFlare), uint32(settings.scalePct), uint32(settings.opacityPct),
        st && st->settingsRow ? "the character's row" : "no row: the world settings"));
    // 29-L T3 (D1224): the area target search's guard, every player's apparitions since the start
    lines.push_back(Acore::StringFormat("  area guard hits: {} (apparitions kept out of area, cone, nearby and chain target searches)", GetAreaGuardHits()));

    if (!st)
    {
        lines.push_back("  no press yet this session");
        return lines;
    }
    lines.push_back(Acore::StringFormat("  link cooldown: {} ms left of {}", st->cooldownUntilMs > now ? st->cooldownUntilMs - now : 0,
        st->cooldownTotalMs ? st->cooldownTotalMs : uint32(GetInt(SETTING_COOLDOWN))));
    if (st->lastResult != RESULT_NONE)
        lines.push_back(Acore::StringFormat("  last press: {} + {}: code {} ({}){}{}", SpellLabel(st->lastTrigger), SpellLabel(st->lastPartner),
            uint32(st->lastResult), ResultName(st->lastResult), st->lastWhy.empty() ? "" : ": ", st->lastWhy));
    if (st->intentValid)
        lines.push_back(Acore::StringFormat("  pending intent: {} -> {} button {}, {} ({} ms old)", st->intentTrigger, st->intentPartner,
            uint32(st->intentButton), st->intentArmed ? "armed by .mwlink arm (any cast count, 30 s)" : Acore::StringFormat("cast count {}",
            uint32(st->intentCastCount)), now - std::min(now, st->intentMs)));
    if (st->activeValid)
        lines.push_back(Acore::StringFormat("  joint cast: {} + {}, joint {} ms, {} ms since the press, code {}; {}; partner {}", st->activeTrigger,
            st->activePartner, st->activeJointMs, now - std::min(now, st->activePressMs), uint32(st->activeResult), DescribeTiming(st->activeTiming),
            st->activePartnerStarted ? "started" : "not started yet"));    // 29-L C2
    if (!st->apparitionGuid.IsEmpty())
    {
        lines.push_back(Acore::StringFormat("  apparition {} (mode {}, scale {}%, opacity {}%, flares {}/{} as summoned), leaves in {} ms",
            st->apparitionGuid.ToString(), uint32(st->apparitionValues.mode), uint32(st->apparitionValues.scalePct), uint32(st->apparitionValues.opacityPct),
            uint32(st->apparitionValues.entryFlare), uint32(st->apparitionValues.exitFlare), st->leavePending && st->leaveAtMs > now ? st->leaveAtMs - now : 0));
        // 29-E2c, the rig's identity rows (P-I1..P-I4): the look, and the SMSG_MIRRORIMAGE_DATA every client gets, field by field
        lines.push_back(Acore::StringFormat("  look: world {} class slot {} display {} (race model {}, native {}, shown now {}) from {}",
            uint32(st->apparitionWorld), uint32(st->apparitionClassSlot), st->apparitionDisplay, GetWoWLookDisplay(player), player->GetNativeDisplayId(),
            player->GetDisplayId(), st->apparitionLookFromHandler ? "its world's handler" : "the WoW look"));
        if (Creature* creature = FindApparition(player, st))
        {
            // 29-L T3 (M1): where it stands, the ground there, and its distances
            float const x = creature->GetPositionX();
            float const y = creature->GetPositionY();
            float const z = creature->GetPositionZ();
            std::string place = st->apparitionValues.mode == 1 ? "over the player" : "beside the player";
            if (st->apparitionMelee)
            {
                Unit* placeTarget = ObjectAccessor::GetUnit(*player, st->apparitionPlaceTarget);
                place = placeTarget ? Acore::StringFormat("beside the target {} (melee): {:.2f} yd from it, the target {:.2f} yd from you",
                    st->apparitionPlaceTarget.ToString(), creature->GetExactDist2d(placeTarget), placeTarget->GetExactDist2d(player)) :
                    Acore::StringFormat("beside the target {} (melee; the target is gone)", st->apparitionPlaceTarget.ToString());
            }
            lines.push_back(Acore::StringFormat("  position x {:.2f} y {:.2f} z {:.2f} (ground {:.2f}); {:.2f} yd from you; placed {}", x, y, z,
                creature->GetMapHeight(x, y, z), creature->GetExactDist2d(player), place));
            WorldPacket data;
            BuildMirrorData(player, creature, st, data);
            if (data.size() == 68)
            {
                uint64 guid = 0;
                uint32 display = 0;
                uint32 guild = 0;
                uint8 bytes[8] = { };
                data >> guid >> display;
                for (uint8& b : bytes)
                    data >> b;
                data >> guild;
                std::string items;
                for (uint8 i = 0; i < 11; ++i)
                {
                    uint32 item = 0;
                    data >> item;
                    items += Acore::StringFormat("{}{}", i ? " " : "", item);
                }
                lines.push_back(Acore::StringFormat("  mirror: display {} race {} gender {} class {} skin {} face {} hair {} haircolor {} facial {}; items {}",
                    display, uint32(bytes[0]), uint32(bytes[1]), uint32(bytes[2]), uint32(bytes[3]), uint32(bytes[4]), uint32(bytes[5]), uint32(bytes[6]),
                    uint32(bytes[7]), items));
            }
            else
                lines.push_back(Acore::StringFormat("  mirror: {} bytes (not the 68 of the stock layout)", data.size()));
        }
    }
    else
        lines.push_back("  no apparition up");
    return lines;
}
