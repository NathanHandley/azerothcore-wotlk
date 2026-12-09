/*
 * MergedWorlds 29-E1 (research 29): the Ability Link, server half.  Design: MWAbilityLink.h; plan E:\MW\mw-dev\scratch\s29e1\PLAN.md (binding),
 * PLAN-DRAFT.md sections 4-7, DESIGN-CHECK.md.
 *
 * Threads.  0x562, the .mwlink commands and the config reload run on the world thread; 0x561, the spell hooks, the player hooks and the
 * m_Events lambdas run on the player's map thread.  These are sequential phases of the world loop (sessions, then maps), as for the stock
 * action-button opcode, so the per-player state in Player::CustomData needs no lock.  The settings are atomics (map threads read them at every
 * press while the world thread writes them).
 *
 * The apparition is never held as a pointer: its guid is looked up on the player's map each time.  Its summon is TEMPSUMMON_TIMED_DESPAWN with
 * a backstop of the life left + ExitFadeMs + 5000 ms (TempSummon's own timer, refreshed whenever the life moves), so a missed removal hook
 * cannot leak it.  Every lambda checks a token or serial before acting, so a stale one does nothing.
 */

#include "MWAbilityLink.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "GameTime.h"
#include "Log.h"
#include "MWClasses.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Spell.h"
#include "SpellAuras.h"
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

namespace
{
    char const* const STATE_KEY = "MWAbilityLink";
    char const* const LOG_NAME = "server.mwlink";

    constexpr uint32 INTENT_FRESH_MS = 1000;        // spec 3.4 step 2: an intent is taken only by a cast within 1 s
    constexpr uint32 ARM_FRESH_MS = 30000;          // .mwlink arm: the rig presses through Lua some seconds after the command
    constexpr uint32 SET_RATE_MS = 100;             // 0x562: one per 100 ms (global per player in 29-E1, PLAN.md departures)
    constexpr uint32 EXPIRY_GRACE_MS = 500;         // PLAN.md S1: the final 0x564 when a joint cast is not completed by joint + 500 ms
    constexpr uint32 EXPIRY_RECHECK_MS = 250;       // ... re-checked while the trigger is still casting (pushback)
    constexpr uint32 BACKSTOP_EXTRA_MS = 5000;      // PLAN.md: the summon's backstop is the life + 5000 ms
    constexpr uint32 APPARITION_CLONE_SPELL = 45204; // Mirror Image's "Clone Me!": SPELL_AURA_CLONE_CASTER, the plain mirror look
    constexpr uint32 APPARITION_FACTION = 35;       // friendly to all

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
        { "ApparitionEntry",                160000, 160000, 160099,  false, -1,    "creature entry (band 160000-160099)" },
        { "Apparition.Mode",                0,      0,      1,       false, -1,    "0 beside the player, 1 over the player (the client draws it)" },
        { "Apparition.Distance",            1.5,    0,      10,      true,  -1,    "yards from the player (beside)" },
        { "Apparition.Angle",               90,     -180,   180,     true,  -1,    "degrees from the player's facing, + = the player's left (beside)" },
        { "Apparition.ScalePct",            100,    50,     150,     false, -1,    "% of the player's scale (server, seen by all)" },
        { "Apparition.OpacityPct",          80,     0,      100,     false, -1,    "% (client, from 0x566)" },
        { "Apparition.EntryKit",            0,      0,      1000000, false, -1,    "SpellVisualKit id played at the summon, 0 none" },
        { "Apparition.ExitKit",             0,      0,      1000000, false, -1,    "SpellVisualKit id played at the leave, 0 none" },
        { "Apparition.EntryKitDelayMs",     200,    0,      2000,    false, 65535, "ms after the summon the server plays EntryKit; 65535 = the server plays none, 0x566 carries it for the client" },
        { "Apparition.EntryFadeMs",         250,    0,      5000,    false, -1,    "ms (client fade in, from 0x566)" },
        { "Apparition.ExitFadeMs",          400,    0,      5000,    false, -1,    "ms (client fade out; the server despawns after it)" },
        { "Apparition.Linger",              0,      0,      10000,   false, -1,    "ms after max(joint cast end, GCD end)" },
        { "Apparition.FaceTarget",          1,      0,      1,       false, -1,    "0/1: the apparition faces the target" },
        { "Apparition.MirrorWeapons",       1,      0,      1,       false, -1,    "0/1: the apparition shows the player's weapons" },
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
        uint32 activeSerial = 0;                    // bumped at every new or ended record: the expiry lambda's key

        // The link cooldown (not saved, Q11)
        uint64 cooldownUntilMs = 0;
        uint32 cooldownTotalMs = 0;

        uint64 lastSetMs = 0;                       // 0x562 rate limit
        uint8 lastResult = MWAbilityLink::RESULT_NONE;
        uint32 lastTrigger = 0;
        uint32 lastPartner = 0;
        std::string lastWhy;

        // The apparition
        ObjectGuid apparitionGuid;
        uint32 apparitionGeneration = 0;            // bumped at each summon, re-use and removal; informative (the lambdas key on the guid or a token)
        uint64 apparitionPressMs = 0;
        uint8 apparitionMode = 0;
        uint32 apparitionShown = 0;
        uint32 apparitionTrigger = 0;
        uint32 apparitionJointMs = 0;
        bool leavePending = false;
        uint32 leaveToken = 0;
        uint64 leaveAtMs = 0;

        bool castingPartner = false;                // inside the nested partner CastSpell (a belt: PlayerCaster already skips the triggered partner)
    };

    uint64 NowMs()
    {
        return uint64(GameTime::GetGameTimeMS().count());
    }

    LinkState* FindState(Player const* player)
    {
        return player->CustomData.Get<LinkState>(STATE_KEY);
    }

    LinkState* GetState(Player* player)
    {
        return player->CustomData.GetDefault<LinkState>(STATE_KEY);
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

    // Spec 3.4 step 6: cost(T) + cost(P) where both pay the same power, else each its own.  triggerPaid: at the finish T's cost is already taken
    // (Spell.cpp TakePower before OnSpellCast), so only P's is checked.  P's cost has no Spell, so the OnSpellCalcPowerCost hook is not run for it
    // (only mod-cityofheroes overrides it; no 29-E1 pair is a City of Heroes power)
    bool HasCosts(Player* player, SpellInfo const* trigger, Spell* triggerSpell, SpellInfo const* partner, bool triggerPaid, std::string& why)
    {
        Powers const partnerPower = player->GetSpellPowerType(partner);
        int32 const partnerCost = std::max(0, partner->CalcPowerCost(player, partner->GetSchoolMask()));
        if (!triggerPaid)
        {
            Powers const triggerPower = player->GetSpellPowerType(trigger);
            // The trigger's own Spell already holds its cost (Spell::prepare, before the cast-time hook); recalculating it with the Spell could
            // consume a spell mod charge a second time
            int32 const triggerCost = std::max(0, triggerSpell ? triggerSpell->GetPowerCost() : trigger->CalcPowerCost(player, trigger->GetSchoolMask()));
            if (triggerPower == partnerPower)
            {
                if (CurrentPower(player, partnerPower) < uint32(triggerCost + partnerCost))
                {
                    why = Acore::StringFormat("not enough for both costs ({} + {} of power {}, have {})", triggerCost, partnerCost, int32(partnerPower),
                        CurrentPower(player, partnerPower));
                    return false;
                }
                return true;
            }
            if (CurrentPower(player, triggerPower) < uint32(triggerCost))
            {
                why = Acore::StringFormat("not enough for the trigger's cost ({} of power {})", triggerCost, int32(triggerPower));
                return false;
            }
        }
        if (CurrentPower(player, partnerPower) < uint32(partnerCost))
        {
            why = Acore::StringFormat("not enough for the partner's cost ({} of power {}, have {})", partnerCost, int32(partnerPower),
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
        uint32 const entryKitForClient = entryKitDelay == MWAbilityLink::ENTRY_KIT_DELAY_CLIENT ?
            uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_KIT)) : 0;

        // 39 bytes through the joint-kind byte, 53 with the 29-E1 tail (PLAN.md contract 8)
        WorldPacket data(SMSG_MW_APPARITION, 53);
        data << uint8(1);                                                           // version
        data << uint8(kind);                                                        // 1 appear, 2 leave, 3 partner cast now
        data << uint64(player->GetGUID().GetRawValue());                            // owner
        data << uint64(apparition.GetRawValue());                                   // apparition
        data << uint8(st->apparitionMode);                                          // mode (as summoned)
        data << uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_OPACITY_PCT));   // opacity %
        data << uint8(0);                                                           // entry flare (named flares: 29-L3 full)
        data << uint8(0);                                                           // exit flare
        data << uint32(shownSpell);
        data << uint32(trigger);
        data << uint32(jointMs);
        data << uint32(shownMs);
        data << uint8(0);                                                           // joint kind (Revision 1; 0 = a cast pair)
        data << uint16(MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_FADE_MS));
        data << uint16(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS));
        data << uint16(MWAbilityLink::GetInt(MWAbilityLink::SETTING_SCALE_PCT) * 10); // scale x 1000 of the player's scale (informative)
        data << uint32(entryKitForClient);
        data << uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_KIT));      // informative: the server plays it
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
            if (uint32 kit = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_KIT)))
                creature->SendPlaySpellVisual(kit);
            creature->DespawnOrUnsummon(Milliseconds(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS)));
        }
        LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) leaves: {}{}", guid.ToString(), player->GetName(), player->GetGUID().GetCounter(), reason,
            creature ? "" : " (not found on the map)");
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
        // The joint cast is still running (a pushback can carry it past the projected end): wait for its end
        if (st->activeValid && st->activeAnnounced && st->activeResult == MWAbilityLink::RESULT_LINKED)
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

    void SetupApparition(Player* player, TempSummon* summon)
    {
        // Not targetable, never in combat (the template has the same flags; set again in case the row was edited)
        summon->SetReactState(REACT_PASSIVE);
        summon->SetFaction(APPARITION_FACTION);
        summon->SetImmuneToAll(true);
        summon->SetUnitFlag(UnitFlags(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_PACIFIED));

        // The plain mirror look: the clone aura first, because it sets the display and with it the scale back to 1 (design check S3b).
        // Unit::AddAura tests spell immunity; the template sets no CreatureImmunitiesId (design check S3a)
        if (Aura* aura = player->AddAura(APPARITION_CLONE_SPELL, summon))
        {
            if (aura->GetMaxDuration() > 0)
            {
                aura->SetMaxDuration(-1);
                aura->SetDuration(-1);
            }
        }
        else
            LOG_WARN(LOG_NAME, "Apparition {} of {}: the mirror aura {} did not apply; it shows its template display", summon->GetGUID().ToString(),
                player->GetName(), APPARITION_CLONE_SPELL);

        summon->SetObjectScale(player->GetObjectScale() * float(MWAbilityLink::GetInt(MWAbilityLink::SETTING_SCALE_PCT)) / 100.0f);

        if (MWAbilityLink::GetInt(MWAbilityLink::SETTING_MIRROR_WEAPONS))
            for (uint32 slot = 0; slot < 3; ++slot)
                summon->SetVirtualItem(slot, player->GetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENTRYID + (EQUIPMENT_SLOT_MAINHAND + slot) * 2));
    }

    void PlaceApparition(Player* player, Creature* creature)
    {
        creature->GetMotionMaster()->Clear();
        if (MWAbilityLink::GetInt(MWAbilityLink::SETTING_MODE) == 1)
            creature->GetMotionMaster()->MoveFollow(player, 0.0f, 0.0f);
        else
            creature->GetMotionMaster()->MoveFollow(player, MWAbilityLink::GetFloat(MWAbilityLink::SETTING_DISTANCE),
                MWAbilityLink::GetFloat(MWAbilityLink::SETTING_ANGLE) * float(M_PI) / 180.0f);
    }

    // Summons the apparition, or re-uses the one still up (no second entry kit), and sends 0x566 kind 1.  lifeMs: the projected life, for the backstop
    Creature* SummonOrReuse(Player* player, LinkState* st, uint32 shownSpell, uint32 trigger, uint32 jointMs, uint32 shownMs, uint64 lifeMs, Unit* target)
    {
        uint32 const entry = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_APPARITION_ENTRY));
        if (!sObjectMgr->GetCreatureTemplate(entry))
        {
            LOG_ERROR(LOG_NAME, "Apparition entry {} has no creature_template row (world SQL of 29-E1 not applied?): no apparition", entry);
            return nullptr;
        }
        if (!player->IsInWorld() || !player->FindMap())
            return nullptr;

        uint32 const backstop = uint32(std::min<uint64>(lifeMs, 600000)) + uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_EXIT_FADE_MS)) +
            BACKSTOP_EXTRA_MS;
        Creature* creature = FindApparition(player, st);
        bool fresh = false;
        if (!creature)
        {
            uint8 const mode = uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_MODE));
            Position pos = mode == 1 ? player->GetPosition() : player->GetNearPosition(MWAbilityLink::GetFloat(MWAbilityLink::SETTING_DISTANCE),
                MWAbilityLink::GetFloat(MWAbilityLink::SETTING_ANGLE) * float(M_PI) / 180.0f);
            pos.SetOrientation(player->GetOrientation());
            TempSummon* summon = player->SummonCreature(entry, pos, TEMPSUMMON_TIMED_DESPAWN, backstop);
            if (!summon)
            {
                LOG_ERROR(LOG_NAME, "Apparition entry {} for {} ({}): SummonCreature failed", entry, player->GetName(), player->GetGUID().GetCounter());
                return nullptr;
            }
            SetupApparition(player, summon);
            creature = summon;
            fresh = true;
            st->apparitionGuid = summon->GetGUID();
            st->leavePending = false;
            ++st->leaveToken;
        }
        else if (TempSummon* summon = creature->ToTempSummon())
            summon->SetTimer(backstop);

        ++st->apparitionGeneration;
        st->apparitionPressMs = NowMs();
        st->apparitionMode = uint8(MWAbilityLink::GetInt(MWAbilityLink::SETTING_MODE));
        st->apparitionShown = shownSpell;
        st->apparitionTrigger = trigger;
        st->apparitionJointMs = jointMs;

        PlaceApparition(player, creature);
        creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_CAST_EMOTE_STATE)));
        if (target && target != player && MWAbilityLink::GetInt(MWAbilityLink::SETTING_FACE_TARGET))
            creature->SetFacingToObject(target);

        // 0x566 kind 1 may reach a client before the creature's create block (it goes out with the map's visibility pass); the client holds it by guid
        SendApparition(player, st, MWAbilityLink::APPARITION_APPEAR, creature->GetGUID(), shownSpell, trigger, jointMs, shownMs);

        // The entry kit: a SMSG_PLAY_SPELL_VISUAL for a guid the client does not know yet is dropped, so the server plays it EntryKitDelayMs after
        // the summon (0 = at once, to show the drop on a stock client; 65535 = never, the client plays it from 0x566)
        uint32 const entryKit = uint32(MWAbilityLink::GetInt(MWAbilityLink::SETTING_ENTRY_KIT));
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

        LOG_INFO(LOG_NAME, "Apparition {} of {} ({}) {}: shown {} trigger {} joint {} ms, mode {}, scale {}%, backstop {} ms", creature->GetGUID().ToString(),
            player->GetName(), player->GetGUID().GetCounter(), fresh ? "summoned" : "re-used", shownSpell, trigger, jointMs, uint32(st->apparitionMode),
            MWAbilityLink::GetInt(MWAbilityLink::SETTING_SCALE_PCT), backstop);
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
        MWAbilityLink::SendLinkState(player, MWAbilityLink::STATE_PRESS, code, st->activeCastCount, st->activeTrigger, st->activePartner, st->activeJointMs);
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} -> {} ends with code {} ({}): {}", player->GetName(), player->GetGUID().GetCounter(), st->activeTrigger,
            st->activePartner, uint32(code), MWAbilityLink::ResultName(code), why);
        DebugChat(player, Acore::StringFormat("{} + {}: code {} ({}): {}", SpellLabel(st->activeTrigger), SpellLabel(st->activePartner), uint32(code),
            MWAbilityLink::ResultName(code), why));

        if (Creature* creature = FindApparition(player, st))
            creature->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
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

    // Spec 3.4's order, steps 1-7 (step 8, the dry CheckCast, waits for 29-L2).  Returns the code; why for a go-alone
    uint8 Decide(Player* player, Spell* spell, uint32 partner, int32 castTime, std::string& why)
    {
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
        if (castTime <= 0)
        {
            why = "the trigger is instant now (instants: not in 29-E1)";
            return MWAbilityLink::RESULT_NOT_LINKABLE;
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
        // The 29-E1 gate admits only one-enemy pairs, so the trigger's unit target must be one the partner may attack
        Unit* target = spell->m_targets.GetUnitTarget();
        if (!target || !target->IsAlive() || target == player || !player->IsValidAttackTarget(target, partnerInfo))
        {
            why = "the target is not an enemy the partner can take";
            return MWAbilityLink::RESULT_KIND;
        }
        if (!InPartnerRange(player, target, partnerInfo, why))
            return MWAbilityLink::RESULT_RANGE_OR_SIGHT;
        if (!HasCosts(player, trigger, spell, partnerInfo, false, why))
            return MWAbilityLink::RESULT_COSTS;
        if (player->isMoving())
        {
            why = "moving";
            return MWAbilityLink::RESULT_MOVING;
        }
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
    // Spec 3.2 rule 4: a spell whose effects give two kinds takes its first effect's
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
        default:                     return "none";
    }
}

uint8 MWAbilityLink::GetOwnerWorld(Player const* player, uint32 spellId)
{
    MWActiveClass const* slots[3] = { &player->GetPrimaryClass(), &player->GetSecondaryClass(), &player->GetBonusClass() };
    for (MWActiveClass const* slot : slots)
        if (slot->IsSet() && sMWClassMgr->ClassOwnsSpell(slot->cls, spellId))
            return slot->cls.world;
    return MW_CLASS_WORLD_NONE;
}

bool MWAbilityLink::IsExcludedSpell(SpellInfo const* spellInfo, std::string& why)
{
    std::string const label = SpellLabel(spellInfo->Id);
    if (spellInfo->IsPassive())
        why = label + " is passive";
    else if (spellInfo->IsChanneled())
        why = label + " is channelled (joint channels: 29-L2b)";
    else if (spellInfo->IsAutoRepeatRangedSpell() || spellInfo->HasAttribute(SPELL_ATTR2_AUTO_REPEAT))
        why = label + " is an auto-repeat shot";
    else if (spellInfo->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING) || spellInfo->HasAttribute(SPELL_ATTR0_ON_NEXT_SWING_NO_DAMAGE))
        why = label + " goes on the next swing";
    else if (spellInfo->HasAura(SPELL_AURA_MOUNTED))
        why = label + " is a mount";
    else if (spellInfo->GetExplicitTargetMask() & TARGET_FLAG_ITEM_MASK)
        why = label + " needs an item target (a tradeskill or enchant)";
    else
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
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
                    return true;
                default:
                    break;
            }
        }
        return false;
    }
    return true;
}

// The 29-E1 gate (PLAN-DRAFT 4.4): cast + cast, one enemy, nothing channelled.  A separate function, deleted by 29-L2
bool MWAbilityLink::PassesE1Gate(SpellInfo const* trigger, SpellInfo const* partner, std::string& why)
{
    for (SpellInfo const* spellInfo : { trigger, partner })
    {
        if (!spellInfo->CastTimeEntry || spellInfo->CastTimeEntry->CastTime <= 0)
        {
            why = SpellLabel(spellInfo->Id) + " is instant (instant pairs: not in 29-E1)";
            return false;
        }
        if (spellInfo->IsChanneled())
        {
            why = SpellLabel(spellInfo->Id) + " is channelled (not in 29-E1)";
            return false;
        }
        TargetKind const kind = GetTargetKind(spellInfo);
        if (kind != KIND_ENEMY)
        {
            why = Acore::StringFormat("{} is kind {}: only one-enemy pairs are in 29-E1", SpellLabel(spellInfo->Id), TargetKindName(kind));
            return false;
        }
    }
    return true;
}

bool MWAbilityLink::CheckPair(Player* player, uint32 trigger, uint32 partner, bool atPress, std::string& why)
{
    SpellInfo const* triggerInfo = sSpellMgr->GetSpellInfo(trigger);
    SpellInfo const* partnerInfo = sSpellMgr->GetSpellInfo(partner);
    if (!triggerInfo)
    {
        why = Acore::StringFormat("there is no trigger spell {}", trigger);
        return false;
    }
    if (!partnerInfo)
    {
        why = Acore::StringFormat("there is no partner spell {}", partner);
        return false;
    }
    if (trigger == partner)
    {
        why = "a spell never links with itself";
        return false;
    }

    // Spec 3.2 rule 1 for a set (a locked or dormant learned spell may hold a link); at the press the partner must be castable now, because the
    // partner's CastSpell skips the opcode's knowledge test (design check M3)
    if (atPress)
    {
        if (!player->HasActiveSpell(partner))
        {
            why = SpellLabel(partner) + " is not castable now (not learned, or locked or dormant)";
            return false;
        }
    }
    else
    {
        for (uint32 spellId : { trigger, partner })
            if (!player->HasSpell(spellId) && !player->HasLearnedClassSpell(spellId))
            {
                why = SpellLabel(spellId) + " is not a spell you know";
                return false;
            }
    }

    if (IsExcludedSpell(triggerInfo, why) || IsExcludedSpell(partnerInfo, why))
        return false;

    uint8 const triggerWorld = GetOwnerWorld(player, trigger);
    uint8 const partnerWorld = GetOwnerWorld(player, partner);
    if (triggerWorld == MW_CLASS_WORLD_NONE || partnerWorld == MW_CLASS_WORLD_NONE)
    {
        why = SpellLabel(triggerWorld == MW_CLASS_WORLD_NONE ? trigger : partner) + " is not a spell of your seated classes (Primary, Secondary, Bonus)";
        return false;
    }
    if (triggerWorld == partnerWorld)
    {
        why = Acore::StringFormat("both spells are of world {}: two classes of one world never link (D1203)", uint32(triggerWorld));
        return false;
    }

    TargetKind const triggerKind = GetTargetKind(triggerInfo);
    TargetKind const partnerKind = GetTargetKind(partnerInfo);
    if (triggerKind == KIND_NONE || partnerKind == KIND_NONE)
    {
        why = SpellLabel(triggerKind == KIND_NONE ? trigger : partner) + " has no linkable target kind";
        return false;
    }
    if (triggerKind != partnerKind)
    {
        why = Acore::StringFormat("other target kinds: {} vs {}", TargetKindName(triggerKind), TargetKindName(partnerKind));
        return false;
    }

    if (player->GetGameFormWorld() != MW_CLASS_WORLD_NONE)
    {
        why = "a game form is on";
        return false;
    }

    return PassesE1Gate(triggerInfo, partnerInfo, why);
}

// ====================================================================== bars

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
        if (st->lastSetMs && now - st->lastSetMs < SET_RATE_MS)
        {
            why = SET_REFUSED_TOO_FAST;
            return false;
        }
        st->lastSetMs = now;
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

void MWAbilityLink::SendLinkState(Player* player, uint8 kind, uint8 result, uint8 castCount, uint32 trigger, uint32 partner, uint32 jointMs)
{
    if (!player || !IsEnabled())
        return;

    LinkState const* st = FindState(player);
    uint64 const now = NowMs();
    uint32 const cooldownLeft = st && st->cooldownUntilMs > now ? uint32(st->cooldownUntilMs - now) : 0;
    uint32 const cooldownTotal = st && st->cooldownTotalMs ? st->cooldownTotalMs : uint32(GetInt(SETTING_COOLDOWN));

    // 30 bytes (PLAN.md contract 8)
    WorldPacket data(SMSG_MW_ABILITY_LINK_STATE, 30);
    data << uint8(1);                               // version
    data << uint8(kind);                            // 1 login, 2 press result, 3 cooldown reset
    data << uint32(cooldownLeft);
    data << uint32(cooldownTotal);
    data << uint8(castCount);
    data << uint32(trigger);
    data << uint32(partner);
    data << uint8(result);
    data << uint32(jointMs);
    data << uint8(GetInt(SETTING_MODE));
    data << uint8(0);                               // entry flare (named flares: 29-L3 full)
    data << uint8(0);                               // exit flare
    data << uint8(GetInt(SETTING_SCALE_PCT));
    data << uint8(GetInt(SETTING_OPACITY_PCT));
    data << uint8(0);                               // joint kind (Revision 1; 0 = a cast pair)
    if (data.size() != 30)
        LOG_ERROR(LOG_NAME, "SMSG_MW_ABILITY_LINK_STATE built with {} bytes, not 30", data.size());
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
        why = "a macro or CastLinkedSpellByName source (not in 29-E1)";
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
    uint8 const result = Decide(player, spell, partner, castTime, why);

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
    ++st->activeSerial;
    st->lastWhy = why;

    if (result == RESULT_LINKED)
    {
        int32 const partnerTime = int32(sSpellMgr->GetSpellInfo(partner)->CalcCastTime(player));
        int32 const triggerTime = castTime;
        castTime = (triggerTime + partnerTime) / 2;
        st->activeJointMs = uint32(castTime);
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} linked: trigger {} ms, partner {} ms, joint {} ms", player->GetName(), player->GetGUID().GetCounter(),
            triggerInfo->Id, partner, triggerTime, partnerTime, castTime);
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
    st->activeAnnounced = true;
    st->lastResult = st->activeResult;
    st->lastTrigger = st->activeTrigger;
    st->lastPartner = st->activePartner;
    SendLinkState(player, STATE_PRESS, st->activeResult, st->activeCastCount, st->activeTrigger, st->activePartner, st->activeJointMs);

    if (st->activeResult != RESULT_LINKED)
    {
        DebugChat(player, Acore::StringFormat("{} goes alone, code {} ({}): {}", SpellLabel(st->activeTrigger), uint32(st->activeResult),
            ResultName(st->activeResult), st->lastWhy));
        st->activeValid = false;
        ++st->activeSerial;
        return;
    }

    // The apparition: life from the press until max(press + MinFormTime, max(joint end, GCD end) + Linger)
    SpellInfo const* triggerInfo = spell->GetSpellInfo();
    uint64 const press = st->activePressMs;
    uint64 const castEnd = press + std::max<uint64>(st->activeJointMs, triggerInfo->StartRecoveryTime);
    uint64 const leaveAt = std::max<uint64>(press + uint64(GetInt(SETTING_MIN_FORM_TIME)), castEnd + uint64(GetInt(SETTING_LINGER)));
    Unit* target = ObjectAccessor::GetUnit(*player, st->activeTarget);
    uint64 const now = NowMs();
    if (SummonOrReuse(player, st, st->activePartner, st->activeTrigger, st->activeJointMs, st->activeJointMs, (leaveAt > now ? leaveAt - now : 0) + 1000, target))
        ScheduleLeave(player, st, leaveAt);

    // Design check S1: the final step when neither the cast nor the cancel hook takes the record (the trigger failed at its finish)
    uint32 const serial = st->activeSerial;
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

    if (!st->activeAnnounced || st->activeResult != RESULT_LINKED)
    {
        // Cast inside its own prepare (a module set the time to 0 after the decision): nothing was announced, so the trigger simply went alone
        LOG_INFO(LOG_NAME, "Press of {} ({}): {} cast before its start was announced: goes alone", player->GetName(), player->GetGUID().GetCounter(),
            st->activeTrigger);
        st->activeValid = false;
        ++st->activeSerial;
        return;
    }

    // The record ends here, before the nested cast (whose own hooks fire inside it)
    uint8 const castCount = st->activeCastCount;
    uint32 const trigger = st->activeTrigger;
    uint32 const partner = st->activePartner;
    uint32 const jointMs = st->activeJointMs;
    uint32 const triggerMs = st->activeTriggerMs;
    uint64 const press = st->activePressMs;
    ObjectGuid const targetGuid = st->activeTarget;
    st->activeValid = false;
    ++st->activeSerial;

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
    else if (!HasCosts(player, spell->GetSpellInfo(), spell, partnerInfo, true, why))
        ok = false;

    Creature* apparition = FindApparition(player, st);
    uint8 code = RESULT_PARTNER_FAILED;
    if (ok)
    {
        if (apparition)
            SendApparition(player, st, APPARITION_PARTNER_CAST, apparition->GetGUID(), partner, trigger, jointMs, 0);

        st->castingPartner = true;
        SpellCastResult const castResult = player->CastSpell(target, partner,
            TriggerCastFlags(TRIGGERED_IGNORE_GCD | TRIGGERED_IGNORE_CAST_IN_PROGRESS | TRIGGERED_CAST_DIRECTLY));
        st->castingPartner = false;

        if (castResult == SPELL_CAST_OK)
        {
            code = RESULT_WENT;
            uint32 const cooldown = uint32(GetInt(SETTING_COOLDOWN));
            st->cooldownTotalMs = cooldown;
            st->cooldownUntilMs = NowMs() + cooldown;
        }
        else
            why = Acore::StringFormat("the partner's cast did not go (SpellCastResult {})", uint32(castResult));
    }

    // Review S3 (decided by the Integrator 2026-12-09): a trigger cast at the joint time that was shorter than its own has used the link, so the
    // link cooldown starts even when the partner is refused or fails here (no free haste from a refused partner)
    if (code != RESULT_WENT && jointMs < triggerMs)
    {
        uint32 const cooldown = uint32(GetInt(SETTING_COOLDOWN));
        st->cooldownTotalMs = cooldown;
        st->cooldownUntilMs = NowMs() + cooldown;
        why += Acore::StringFormat(" (the trigger was shortened {} -> {} ms: the link cooldown starts)", triggerMs, jointMs);
    }

    // Review S4: the nested cast ran arbitrary spell and script code; the target is looked up again by guid
    target = ObjectAccessor::GetUnit(*player, targetGuid);

    st->lastResult = code;
    st->lastWhy = why;
    SendLinkState(player, STATE_PRESS, code, castCount, trigger, partner, jointMs);
    LOG_INFO(LOG_NAME, "Press of {} ({}): {} + {} at the finish: code {} ({}){}{}", player->GetName(), player->GetGUID().GetCounter(), trigger, partner,
        uint32(code), ResultName(code), why.empty() ? "" : ": ", why);
    if (code != RESULT_WENT)
        DebugChat(player, Acore::StringFormat("{} went alone at the finish, code {}: {}", SpellLabel(trigger), uint32(code), why));

    // The apparition casts with the player, then stays until max(press + MinFormTime, max(now, GCD end) + Linger)
    apparition = FindApparition(player, st);
    if (apparition)
    {
        apparition->SetUInt32Value(UNIT_NPC_EMOTESTATE, 0);
        if (code == RESULT_WENT)
        {
            if (target && GetInt(SETTING_FACE_TARGET))
                apparition->SetFacingToObject(target);
            if (uint32 emote = uint32(GetInt(SETTING_CAST_EMOTE)))
                apparition->HandleEmoteCommand(emote);
        }
    }
    uint64 const now = NowMs();
    uint64 const gcdEnd = press + spell->GetSpellInfo()->StartRecoveryTime;
    uint64 leaveAt = std::max<uint64>(press + uint64(GetInt(SETTING_MIN_FORM_TIME)), std::max(now, gcdEnd) + uint64(GetInt(SETTING_LINGER)));
    if (code != RESULT_WENT)
        leaveAt = std::max<uint64>(press + uint64(GetInt(SETTING_MIN_FORM_TIME)), now);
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

bool MWAbilityLink::Preview(Player* player, uint32 ms, std::string& why)
{
    if (!player->IsInWorld() || !player->FindMap())
    {
        why = "not in the world";
        return false;
    }
    LinkState* st = GetState(player);
    if (st->activeValid && st->activeAnnounced && st->activeResult == RESULT_LINKED)
    {
        why = "a joint cast is running";
        return false;
    }
    ms = std::clamp<uint32>(ms, 500, 60000);
    Unit* target = player->GetSelectedUnit();
    Creature* apparition = SummonOrReuse(player, st, 0, 0, 0, ms, ms + 1000, target);
    if (!apparition)
    {
        why = "the apparition could not be summoned (see server.mwlink)";
        return false;
    }
    ScheduleLeave(player, st, NowMs() + ms);

    // The one-shot cast emote half way, as a joint cast would play it when the partner goes
    if (uint32 emote = uint32(GetInt(SETTING_CAST_EMOTE)))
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
            SendLinkState(player, STATE_PRESS, RESULT_INTERRUPTED, st->activeCastCount, st->activeTrigger, st->activePartner, st->activeJointMs);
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
    ++st->apparitionGeneration;
    st->leavePending = false;
    ++st->leaveToken;
}

void MWAbilityLink::OnLogin(Player* player)
{
    // 0x564 kind 1 after the bars and their 0x563 (result 0 carries nothing at a login)
    SendLinkState(player, STATE_LOGIN, 0, 0, 0, 0, 0);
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
        lines.push_back(Acore::StringFormat("  joint cast: {} + {}, joint {} ms, {} ms since the press, code {}", st->activeTrigger, st->activePartner,
            st->activeJointMs, now - std::min(now, st->activePressMs), uint32(st->activeResult)));
    if (!st->apparitionGuid.IsEmpty())
        lines.push_back(Acore::StringFormat("  apparition {} (mode {}), leaves in {} ms", st->apparitionGuid.ToString(), uint32(st->apparitionMode),
            st->leavePending && st->leaveAtMs > now ? st->leaveAtMs - now : 0));
    else
        lines.push_back("  no apparition up");
    return lines;
}
