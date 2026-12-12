/*
 * MergedWorlds class system: the selftest, phase 1.  See MWSelfTest.h, and scratch\lane\selftest\PLAN.md, DESIGN-CHECK.md and BUILD-NOTES.md.
 */

#include "MWSelfTest.h"
#include "AccountMgr.h"
#include "AreaDefines.h"
#include "Bag.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "MapMgr.h"
#include "MWClasses.h"
#include "MWExperience.h"
#include "MWHandoff.h"
#include "MWStandby.h"
#include "MWWorlds.h"
#include "MapWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "QueryResult.h"
#include "Realm.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <utility>
#if AC_PLATFORM == AC_PLATFORM_WINDOWS
#include <io.h>
#else
#include <unistd.h>
#endif

namespace
{
    // ---------------------------------------------------------------------------------------------------------------------------------------------
    // The row set: every characters-database table that holds rows of the test character or of its account, with the rows' WHERE.  {G} the
    // character's guid, {A} its account, {K} the guid plus its Ragnarok identity ids and City of Heroes hero ids (the module tables key their rows
    // by one of these in their guid column: an identity's id is its character's guid for slot 1 and 2147483648 and up for the others, a hero's id
    // 1073741824 and up, so no other character's rows match), {ITEMS} every item guid the character has anywhere, {MAILS} the ids of its mails,
    // {PETS} its pets' ids.  The id sets are taken at the capture and again at a restore, and the two are joined (DESIGN-CHECK M7, M8).
    // restore false: captured and compared at the end, never written (rows whose other half the server keeps in memory: an instance bind, a
    // guild, a group, an arena team, an auction; the run requires them unchanged).  A table of the characters database that is neither here nor
    // in GlobalTables refuses the run (M7: the scan fails, it does not warn).
    struct TableSpec
    {
        char const* name;
        char const* where;
        bool restore;
    };

    TableSpec const RowSet[] =
    {
        // core, by the character's guid
        { "characters",                                         "guid = {G}",                                       true  },
        { "character_account_data",                             "guid = {G}",                                       true  },
        { "character_achievement",                              "guid = {G}",                                       true  },
        { "character_achievement_offline_updates",              "guid = {G}",                                       true  },
        { "character_achievement_progress",                     "guid = {G}",                                       true  },
        { "character_action",                                   "guid = {G}",                                       true  },
        { "character_arena_stats",                              "guid = {G}",                                       true  },
        { "character_aura",                                     "guid = {G}",                                       true  },
        { "character_banned",                                   "guid = {G}",                                       true  },
        { "character_battleground_random",                      "guid = {G}",                                       true  },
        { "character_brew_of_the_month",                        "guid = {G}",                                       true  },
        { "character_declinedname",                             "guid = {G}",                                       true  },
        { "character_entry_point",                              "guid = {G}",                                       true  },
        { "character_equipmentsets",                            "guid = {G}",                                       true  },
        { "character_gifts",                                    "guid = {G}",                                       true  },
        { "character_glyphs",                                   "guid = {G}",                                       true  },
        { "character_homebind",                                 "guid = {G}",                                       true  },
        { "character_inventory",                                "guid = {G}",                                       true  },
        { "character_queststatus",                              "guid = {G}",                                       true  },
        { "character_queststatus_daily",                        "guid = {G}",                                       true  },
        { "character_queststatus_monthly",                      "guid = {G}",                                       true  },
        { "character_queststatus_rewarded",                     "guid = {G}",                                       true  },
        { "character_queststatus_seasonal",                     "guid = {G}",                                       true  },
        { "character_queststatus_weekly",                       "guid = {G}",                                       true  },
        { "character_reputation",                               "guid = {G}",                                       true  },
        { "character_settings",                                 "guid = {G}",                                       true  },
        { "character_skills",                                   "guid = {G}",                                       true  },
        { "character_social",                                   "guid = {G}",                                       true  },
        { "character_spell",                                    "guid = {G}",                                       true  },
        { "character_spell_cooldown",                           "guid = {G}",                                       true  },
        { "character_stats",                                    "guid = {G}",                                       true  },
        { "character_talent",                                   "guid = {G}",                                       true  },
        { "character_world_item",                               "guid = {G}",                                       true  },
        { "corpse",                                             "guid = {G}",                                       true  },
        { "mail_server_character",                              "guid = {G}",                                       true  },
        { "lfg_data",                                           "guid = {G}",                                       true  },
        { "battleground_deserters",                             "guid = {G}",                                       true  },
        { "guild_member_withdraw",                              "guid = {G}",                                       true  },
        { "recovery_item",                                      "Guid = {G}",                                       true  },
        { "quest_tracker",                                      "character_guid = {G}",                             true  },
        { "item_refund_instance",                               "player_guid = {G}",                                true  },
        { "character_pet",                                      "owner = {G}",                                      true  },
        { "character_pet_declinedname",                         "owner = {G}",                                      true  },
        { "pet_aura",                                           "guid IN ({PETS})",                                 true  },
        { "pet_spell",                                          "guid IN ({PETS})",                                 true  },
        { "pet_spell_cooldown",                                 "guid IN ({PETS})",                                 true  },
        { "item_instance",                                      "guid IN ({ITEMS}) OR owner_guid = {G}",            true  },
        { "item_loot_storage",                                  "containerGUID IN ({ITEMS})",                       true  },
        { "item_soulbound_trade_data",                          "itemGuid IN ({ITEMS})",                            true  },
        // the transmogrification module (custom_*): by the item's owner or guid, the presets by owner, the appearances by account
        { "custom_transmogrification",                          "GUID IN ({ITEMS}) OR Owner = {G}",                 true  },
        { "custom_transmogrification_sets",                     "Owner = {G}",                                      true  },
        { "custom_unlocked_appearances",                        "account_id = {A}",                                 true  },
        { "mail",                                               "id IN ({MAILS}) OR receiver = {G}",                true  },
        { "mail_items",                                         "mail_id IN ({MAILS}) OR receiver = {G}",           true  },
        // core, MergedWorlds
        { "mw_character",                                       "guid = {G}",                                       true  },
        { "mw_character_class",                                 "guid = {G}",                                       true  },
        { "mw_character_class_build",                           "guid = {G}",                                       true  },
        { "mw_character_class_glyphs",                          "guid = {G}",                                       true  },
        { "mw_character_class_pick",                            "guid = {G}",                                       true  },
        { "mw_character_class_queststatus",                     "guid = {G}",                                       true  },
        { "mw_character_class_queststatus_rewarded",            "guid = {G}",                                       true  },
        { "mw_character_class_skill",                           "guid = {G}",                                       true  },
        { "mw_character_class_spell",                           "guid = {G}",                                       true  },
        { "mw_character_class_talent",                          "guid = {G}",                                       true  },
        { "mw_character_combo_action",                          "guid = {G}",                                       true  },
        { "mw_character_combo_aura",                            "guid = {G}",                                       true  },
        { "mw_character_combo_equip_choice",                    "guid = {G}",                                       true  },
        { "mw_character_combo_inventory",                       "guid = {G}",                                       true  },
        { "mw_character_inventory",                             "guid = {G}",                                       true  },
        { "mw_character_learned_spell",                         "guid = {G}",                                       true  },
        { "mw_character_power",                                 "guid = {G}",                                       true  },
        { "mw_character_world_set",                             "guid = {G}",                                       true  },
        { "mw_character_meta",                                  "guid = {G}",                                       true  },
        { "mw_character_meta_combo",                            "guid = {G}",                                       true  },
        { "mw_character_meta_node",                             "guid = {G}",                                       true  },
        { "mw_character_meta_source",                           "guid = {G}",                                       true  },
        { "mw_character_identity",                              "guid = {G}",                                       true  },
        { "mw_character_world_position",                        "guid = {G}",                                       true  },
        { "mw_character_appearance_learned",                    "guid = {G}",                                       true  },   // MW-DEV 66c (transmog, M3)
        { "mw_character_appearance_applied",                    "guid = {G}",                                       true  },
        { "mw_character_outfit",                                "guid = {G}",                                       true  },
        { "mw_character_outfit_slot",                           "guid = {G}",                                       true  },
        // the account's (every character of it shares them; the run refuses an account that holds another character)
        { "account_bank",                                       "account = {A}",                                    true  },
        { "account_bank_item",                                  "account = {A}",                                    true  },
        { "account_data",                                       "accountId = {A}",                                  true  },
        { "account_tutorial",                                   "accountId = {A}",                                  true  },
        { "account_instance_times",                             "accountId = {A}",                                  true  },
        { "mod_everquest_account_settings",                     "accountid = {A}",                                  true  },
        { "mod_rowow_account_variable",                         "account = {A}",                                    true  },
        // compared, never written
        { "character_instance",                                 "guid = {G}",                                       false },
        { "guild_member",                                       "guid = {G}",                                       false },
        { "group_member",                                       "memberGuid = {G}",                                 false },
        { "arena_team_member",                                  "guid = {G}",                                       false },
        { "auctionhouse",                                       "itemowner = {G}",                                  false },
        { "petition",                                           "ownerguid = {G}",                                  false },
        { "petition_sign",                                      "playerguid = {G}",                                 false },
        // small modules
        { "mod_altexpboost_character_settings",                 "guid = {G}",                                       true  },
        { "mod_exp_rate_tuner_character_settings",              "guid = {G}",                                       true  },
        // mod-everquest (the legacy class profiles and the character's settings)
        { "mod_everquest_character_aa",                         "guid IN ({K})",                                    true  },
        { "mod_everquest_character_aa_rank",                    "guid IN ({K})",                                    true  },
        { "mod_everquest_character_adventurer_loss",            "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_action",               "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_aura",                 "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_glyphs",               "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_inventory",            "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_queststatus",          "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_queststatus_rewarded", "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_skills",               "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_spell",                "guid IN ({K})",                                    true  },
        { "mod_everquest_character_class_talent",               "guid IN ({K})",                                    true  },
        { "mod_everquest_character_death_talent_level",         "guid IN ({K})",                                    true  },
        { "mod_everquest_character_item_enchant_memory",        "guid IN ({K})",                                    true  },
        { "mod_everquest_character_light_source",               "guid IN ({K})",                                    true  },
        { "mod_everquest_character_settings",                   "guid IN ({K})",                                    true  },
        { "mod_everquest_characters",                           "guid IN ({K})",                                    true  },
        { "mod_everquest_pet_death_talent_level",               "owner IN ({K})",                                   true  },
        // mod-rowow (the character's identity slots and links by its guid; each identity's rows by the identity's id)
        { "mod_rowow_class_identity",                           "guid IN ({K})",                                    true  },
        { "mod_rowow_identity",                                 "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_action",                          "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_cart",                            "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_carried_migration",               "guid = {G}",                                       true  },
        { "mod_rowow_identity_carried_pending",                 "identity IN ({K})",                                true  },
        { "mod_rowow_identity_character",                       "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_equipment",                       "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_family",                          "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_job_history",                     "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_memo",                            "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_placement",                       "guid = {G}",                                       true  },
        { "mod_rowow_identity_quest",                           "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_skill",                           "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_slot",                            "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_status",                          "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_stowed_item",                     "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_tether",                          "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_variable",                        "guid IN ({K})",                                    true  },
        { "mod_rowow_identity_worn_migration",                  "guid = {G}",                                       true  },
        { "mod_rowow_world_identity",                           "guid IN ({K})",                                    true  },
        { "mod_rowow_world_identity_mode",                      "guid = {G}",                                       true  }, // merge round 8: 18.32 (mod-rowow 6480d8f), keyed by the character's guid
        { "mod_rowow_homunculus",                               "CharacterGUID IN ({K})",                           true  },
        { "mod_rowow_mercenary",                                "CharacterGUID IN ({K})",                           true  },
        { "mod_rowow_mercenary_owner",                          "CharacterGUID IN ({K})",                           true  },
        { "mod_rowow_pet",                                      "OwnerGUID IN ({K})",                               true  },
        // mod-cityofheroes (the character's row and hero links by its guid; each hero's rows by the hero id in their guid column)
        { "mod_cityofheroes_character",                         "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_character_money",                   "guid = {G}",                                       true  },   // 78a: the character's pools
        { "mod_cityofheroes_hero",                              "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity",                          "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_action",                   "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_badge",                    "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_badge_stat",               "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_boost",                    "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_costume",                  "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_form",                     "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_incarnate",                "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_pet",                      "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_power",                    "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_power_cust",               "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_reward_choice",            "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_slot",                     "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_identity_temp_power",               "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_mission_return",                    "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_arc",                         "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_clue",                        "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_contact",                     "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_issued",                      "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_souvenir",                    "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_task",                        "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_story_token",                       "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_taskforce_member",                  "guid IN ({K})",                                    true  },
        { "mod_cityofheroes_taskforce_reward",                  "guid IN ({K})",                                    true  },
    };

    // Tables of the characters database that hold no row of one character (the realm's, a log, or rows the run never touches and the row set
    // above requires unchanged through other tables)
    char const* const GlobalTables[] =
    {
        "active_arena_season", "addons", "arena_team", "banned_addons", "bugreport", "calendar_events", "calendar_invites", "channels",
        "channels_bans", "channels_rights", "character_inventory_slot_layout", "chat_filter", "creature_respawn", "game_event_condition_save",
        "game_event_save", "gameobject_respawn", "gm_subsurvey", "gm_survey", "gm_ticket", "groups", "guild", "guild_bank_eventlog",
        "guild_bank_item", "guild_bank_right", "guild_bank_tab", "guild_eventlog", "guild_rank", "instance", "instance_reset",
        "instance_saved_go_state_data", "lag_reports", "log_arena_fights", "log_arena_memberstats", "log_encounter", "log_money",
        "mail_server_template", "mail_server_template_conditions", "mail_server_template_items", "pool_quest_save", "profanity_name",
        "pvpstats_battlegrounds", "pvpstats_players", "reserved_name", "spam_reports", "updates", "updates_include", "warden_action",
        "world_state", "worldstates",
        // MergedWorlds devops (MWDevops: the release's own rows)
        "mw_handoff_spike", "mw_release_held", "mw_release_ids", "mw_release_owner",
        // modules: the realm's
        "mod_rowow_global_variable", "mod_rowow_map_layout", "mod_rowow_party", "mod_cityofheroes_taskforce",
    };

    // Where every item of the character may be, for the item set and for the place check (the place name; true: a place of acct.py's
    // "twice" count: an item in two of these is a breach)
    struct ItemPlaceQuery
    {
        char const* table;
        char const* place;
        char const* sql;
        bool exclusive;
    };

    ItemPlaceQuery const ItemPlaces[] =
    {
        { "character_inventory",                     "inv",     "SELECT item FROM character_inventory WHERE guid = {G}",                                  true  },
        { "character_world_item",                    "cwi",     "SELECT item FROM character_world_item WHERE guid = {G}",                                 true  },
        { "mw_character_inventory",                  "mci",     "SELECT item FROM mw_character_inventory WHERE guid = {G}",                               true  },
        { "mail_items",                              "mail",    "SELECT item_guid FROM mail_items WHERE mail_id IN ({MAILS}) OR receiver = {G}",          true  },
        { "mw_character_combo_inventory",            "combo",   "SELECT item FROM mw_character_combo_inventory WHERE guid = {G}",                         false },
        { "account_bank_item",                       "bank",    "SELECT item FROM account_bank_item WHERE account = {A}",                                 false },
        { "mod_everquest_character_class_inventory", "eqinv",   "SELECT item FROM mod_everquest_character_class_inventory WHERE guid IN ({K})",           false },
        { "mod_rowow_identity_stowed_item",          "stowed",  "SELECT item_guid FROM mod_rowow_identity_stowed_item WHERE guid IN ({K})",               false },
        { "mod_rowow_identity_carried_pending",      "pending", "SELECT item FROM mod_rowow_identity_carried_pending WHERE identity IN ({K})",           false },
        { "mod_rowow_identity_equipment",            "roequip", "SELECT item_guid FROM mod_rowow_identity_equipment WHERE guid IN ({K})",                 false },
        { "character_gifts",                         "gift",    "SELECT item_guid FROM character_gifts WHERE guid = {G}",                                 false },
    };

    // The labelled readings of the character's rows that the cases compare.  The formats are the rig helpers' (s86\lib.sh rec, s103\lib103.sh
    // recs, s17x\libc.sh rowsdig, s1010\lib1010.sh pc), so a value can be read against the rig's .out files; time-varying columns (totaltime,
    // leveltime, logout_time, rest_bonus, health, the item's played time) are not read
    std::pair<char const*, char const*> const DbLabels[] =
    {
        { "chr",        "SELECT CONCAT('class ', class, ' level ', level, ' xp ', xp, ' map ', map) FROM characters WHERE guid = {G}" },
        { "money",      "SELECT money FROM characters WHERE guid = {G}" },
        { "rec",        "SELECT CONCAT_WS('|', role, secondary_role, alignment, primary_world, primary_key, secondary_world, secondary_key) FROM mw_character WHERE guid = {G}" },
        { "mwflags",    "SELECT CONCAT('flags ', flags, ' active_inventory ', active_inventory) FROM mw_character WHERE guid = {G}" },
        { "classes",    "SELECT GROUP_CONCAT(CONCAT(world, ',', class_key, ' L', level) ORDER BY world, class_key SEPARATOR '; ') FROM mw_character_class WHERE guid = {G}" },
        { "classrows",  "SELECT GROUP_CONCAT(CONCAT(world, ',', class_key, ' id ', class_id, ' L', level, ' xp ', xp, ' peak ', peak_level, ' flags ', flags) ORDER BY world, class_key SEPARATOR '; ') FROM mw_character_class WHERE guid = {G}" },
        { "hold",       "SELECT GROUP_CONCAT(CONCAT(world, ',', class_key, ' hold ', talent_hold_level) ORDER BY world, class_key SEPARATOR '; ') FROM mw_character_class WHERE guid = {G}" },
        { "builds",     "SELECT GROUP_CONCAT(CONCAT(world, ',', class_key, ' under ', under_world, ',', under_key, ' t', talent_version, ' g', glyph_version) ORDER BY world, class_key, under_world, under_key SEPARATOR '; ') FROM mw_character_class_build WHERE guid = {G}" },
        { "ws",         "SELECT GROUP_CONCAT(CONCAT('(', world, ',', plane, ')=', primary_world, ',', primary_key, '/', secondary_world, ',', secondary_key) ORDER BY world, plane SEPARATOR ' ') FROM mw_character_world_set WHERE guid = {G}" },
        { "talent",     "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', spell, specMask))), 0)) FROM character_talent WHERE guid = {G}" },
        { "pick",       "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, class_key, under_world, under_key, spec, seq, kind, entry, p.rank, level_taken, level2_taken))), 0)) FROM mw_character_class_pick p WHERE guid = {G}" },
        { "learned",    "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', spell, learned_at, source))), 0)) FROM mw_character_learned_spell WHERE guid = {G}" },
        { "action",     "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', spec, button, action, type))), 0)) FROM character_action WHERE guid = {G}" },
        { "skillvalue", "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', skill, value))), 0)) FROM character_skills WHERE guid = {G}" },
        { "worn",       "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', slot, item))), 0)) FROM character_inventory WHERE guid = {G} AND bag = 0 AND slot < 19" },
        { "spell",      "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', spell, specMask))), 0)) FROM character_spell WHERE guid = {G}" },
        { "aura",       "SELECT CONCAT(COUNT(*), ':', IFNULL(GROUP_CONCAT(spell ORDER BY spell, effectMask), '-')) FROM character_aura WHERE guid = {G}" },
        { "mail",       "SELECT COUNT(*) FROM mail WHERE receiver = {G}" },
        { "mci",        "SELECT COUNT(*) FROM mw_character_inventory WHERE guid = {G}" },
        { "classspell", "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, class_key, spell, specMask))), 0)) FROM mw_character_class_spell WHERE guid = {G}" },
        { "classtalent","SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, class_key, spell, specMask))), 0)) FROM mw_character_class_talent WHERE guid = {G}" },
        { "classskill", "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, class_key, skill, value, max))), 0)) FROM mw_character_class_skill WHERE guid = {G}" },
        { "power",      "SELECT GROUP_CONCAT(CONCAT(power, '=', value) ORDER BY power SEPARATOR ' ') FROM mw_character_power WHERE guid = {G}" },
        { "items",      "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', guid, itemEntry, count))), 0)) FROM item_instance WHERE owner_guid = {G}" },
        { "inv",        "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', bag, slot, item))), 0)) FROM character_inventory WHERE guid = {G}" },
        { "cwi",        "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, kind, set_key, slot, item))), 0)) FROM character_world_item WHERE guid = {G}" },
        { "mcirows",    "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', world, class_key, bag, slot, item))), 0)) FROM mw_character_inventory WHERE guid = {G}" },
        { "combo",      "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', p_world, p_key, s_world, s_key, slot, item))), 0)) FROM mw_character_combo_inventory WHERE guid = {G}" },
        { "choice",     "SELECT CONCAT(COUNT(*), '/', IFNULL(BIT_XOR(CRC32(CONCAT_WS(',', p_world, p_key, s_world, s_key, slot, choice))), 0)) FROM mw_character_combo_equip_choice WHERE guid = {G}" },
    };

    // Rig baselines (BUILD-NOTES.md lists each with its file).  The start state of the c1 shape (merge2\new-c1.out:11) and of fixture_post_merge2
    // (s1010\t3a.out F0) is the same in these two readings
    char const* const RigRec0 = "0|0|0|0|1|5|8";
    char const* const RigClasses0 = "0,1 L30; 5,3 L30; 5,4 L10; 5,7 L45; 5,8 L30";
    // Lane RO R1 (mod-rowow, merge round 5): the relog in attr and in align places the character's Ragnarok
    // identity (the Novice) on a record: (1,4015) in attr, (1,4008) in align (E:\MW\mw-dev4\scratch\lane\R1-REPORT.md).
    char const* const RigClassesAttr = "0,1 L30; 1,4015 L1; 5,3 L30; 5,4 L10; 5,7 L45; 5,8 L30";
    char const* const RigClassesAlign = "0,1 L30; 1,4008 L1; 5,3 L30; 5,4 L10; 5,7 L45; 5,8 L30";
    char const* const RigClassRows0 = "0,1 id 1 L30 xp 0 peak 30 flags 1; 5,3 id 3 L30 xp 0 peak 0 flags 1; 5,4 id 4 L10 xp 0 peak 0 flags 0; "
        "5,7 id 7 L45 xp 0 peak 0 flags 3; 5,8 id 8 L30 xp 0 peak 30 flags 1";
    uint32 const C4Entry = 110451;          // s92a\coord\c4.sh: the Norrath "Cloth Shirt*"

    using State = std::vector<std::pair<std::string, std::string>>;

    struct IdSets
    {
        std::set<uint64> K;
        std::set<uint64> Items;
        std::set<uint64> Mails;
        std::set<uint64> Pets;

        void Merge(IdSets const& other)
        {
            K.insert(other.K.begin(), other.K.end());
            Items.insert(other.Items.begin(), other.Items.end());
            Mails.insert(other.Mails.begin(), other.Mails.end());
            Pets.insert(other.Pets.begin(), other.Pets.end());
        }
    };

    struct ColumnInfo
    {
        std::string name;
        std::string type;
    };
    using Schema = std::map<std::string, std::vector<ColumnInfo>>;

    struct TableRows
    {
        std::string name;
        bool restore = true;
        std::vector<std::string> columns;
        std::vector<std::string> types;         // information_schema DATA_TYPE, lower case
        std::vector<std::string> rows;          // sorted
    };

    struct Snapshot
    {
        uint32 run = 0;
        uint32 guid = 0;
        uint32 account = 0;
        std::string name;
        int32 accountOnline = -1;               // auth account.online at the capture; -1: not read
        std::string fingerprint;                // characters.creation_date at the capture (review S2): a re-created or re-imported character differs
        IdSets ids;
        std::vector<TableRows> tables;
    };

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return text;
    }

    std::string JoinIds(std::set<uint64> const& ids)
    {
        if (ids.empty())
            return "NULL";                      // IN (NULL) matches nothing
        std::string text;
        for (uint64 id : ids)
        {
            if (!text.empty())
                text += ',';
            text += std::to_string(id);
        }
        return text;
    }

    std::set<uint64> ParseIds(std::string const& text)
    {
        std::set<uint64> ids;
        std::stringstream in(text);
        std::string token;
        while (std::getline(in, token, ','))
            if (!token.empty() && token != "NULL")
                ids.insert(std::stoull(token));
        return ids;
    }

    void ReplaceAll(std::string& text, std::string const& what, std::string const& with)
    {
        for (std::size_t pos = text.find(what); pos != std::string::npos; pos = text.find(what, pos + with.size()))
            text.replace(pos, what.size(), with);
    }

    // Not Acore::StringFormat: the SQL keeps its own braces out of a format string
    std::string Expand(std::string text, uint32 guid, uint32 account, IdSets const* ids)
    {
        ReplaceAll(text, "{G}", std::to_string(guid));
        ReplaceAll(text, "{A}", std::to_string(account));
        if (ids)
        {
            std::set<uint64> k = ids->K;
            k.insert(guid);
            ReplaceAll(text, "{K}", JoinIds(k));
            ReplaceAll(text, "{ITEMS}", JoinIds(ids->Items));
            ReplaceAll(text, "{MAILS}", JoinIds(ids->Mails));
            ReplaceAll(text, "{PETS}", JoinIds(ids->Pets));
        }
        return text;
    }

    // Queries of QueryValue that returned no result at all.  Every reading is an aggregate or a lookup of the character's own row, so no result
    // means the query failed (a missing table, a typo): without this count a failed reading would read "-" before and after and compare equal
    uint32 ReadFailures = 0;
    std::string ReadFailureFirst;

    // One value: the first column of the first row, "-" for NULL or an empty value (no result: counted in ReadFailures)
    std::string QueryValue(std::string const& sql)
    {
        QueryResult result = CharacterDatabase.Query(sql);
        if (!result)
        {
            if (ReadFailures++ == 0)
                ReadFailureFirst = sql.substr(0, 200);
            return "-";
        }
        Field* fields = result->Fetch();
        if (fields[0].IsNull())
            return "-";
        std::string value = fields[0].Get<std::string>();
        return value.empty() ? "-" : value;
    }

    void QueryIdsInto(std::string const& sql, std::set<uint64>& into)
    {
        if (QueryResult result = CharacterDatabase.Query(sql))
        {
            do
            {
                Field* fields = result->Fetch();
                if (!fields[0].IsNull())
                    into.insert(fields[0].Get<uint64>());
            } while (result->NextRow());
        }
    }

    // The characters database's base tables and their columns, in column order.  Review M2: only truly generated columns are left out (MySQL
    // EXTRA "VIRTUAL GENERATED" / "STORED GENERATED", MariaDB "VIRTUAL" / "PERSISTENT" / "STORED", or any generation expression): they cannot be
    // written.  A column with an expression default (EXTRA "DEFAULT_GENERATED", as characters.creation_date DEFAULT CURRENT_TIMESTAMP) is an
    // ordinary stored column and is captured, restored and compared like any other
    bool IsGeneratedColumn(std::string const& extra, std::string const& expression)
    {
        if (!expression.empty())
            return true;
        if (extra.find("virtual generated") != std::string::npos || extra.find("stored generated") != std::string::npos)
            return true;
        return extra == "virtual" || extra == "persistent" || extra == "stored";
    }

    bool LoadSchema(Schema& schema, std::string& error)
    {
        schema.clear();
        QueryResult result = CharacterDatabase.Query("SELECT c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE, c.EXTRA, c.GENERATION_EXPRESSION FROM information_schema.COLUMNS c "
            "JOIN information_schema.TABLES t ON t.TABLE_SCHEMA = c.TABLE_SCHEMA AND t.TABLE_NAME = c.TABLE_NAME "
            "WHERE c.TABLE_SCHEMA = DATABASE() AND t.TABLE_TYPE = 'BASE TABLE' ORDER BY c.TABLE_NAME, c.ORDINAL_POSITION");
        if (!result)
        {
            error = "information_schema gave no column of the characters database";
            return false;
        }
        do
        {
            Field* fields = result->Fetch();
            std::string const extra = Lower(fields[3].IsNull() ? std::string() : fields[3].Get<std::string>());
            std::string const expression = fields[4].IsNull() ? std::string() : fields[4].Get<std::string>();
            if (IsGeneratedColumn(extra, expression))
                continue;
            schema[Lower(fields[0].Get<std::string>())].push_back({ fields[1].Get<std::string>(), Lower(fields[2].Get<std::string>()) });
        } while (result->NextRow());
        return true;
    }

    bool HasTable(Schema const& schema, char const* name)
    {
        return schema.count(name) != 0;
    }

    TableSpec const* FindSpec(std::string const& name)
    {
        for (TableSpec const& spec : RowSet)
            if (name == spec.name)
                return &spec;
        return nullptr;
    }

    // The tables of the database that are neither in the row set nor global (M7: the run refuses them)
    std::vector<std::string> UnknownTables(Schema const& schema)
    {
        std::set<std::string> known;
        for (TableSpec const& spec : RowSet)
            known.insert(spec.name);
        for (char const* name : GlobalTables)
            known.insert(name);
        // One-off repair tables left in a database by hand (no server code reads or writes them): never a row of a running character
        auto isRepairLeftover = [](std::string const& name)
        {
            return name.rfind("magefix2_", 0) == 0 || name.rfind("zzmagefix_", 0) == 0;
        };
        std::vector<std::string> unknown;
        for (auto const& [name, columns] : schema)
            if (!known.count(name) && !isRepairLeftover(name))
                unknown.push_back(name);
        return unknown;
    }

    void ComputeIds(Schema const& schema, uint32 guid, uint32 account, IdSets& ids)
    {
        ids = IdSets();
        ids.K.insert(guid);
        if (HasTable(schema, "mod_rowow_identity_slot"))
            QueryIdsInto(Acore::StringFormat("SELECT identity FROM mod_rowow_identity_slot WHERE guid = {}", guid), ids.K);
        if (HasTable(schema, "mod_rowow_class_identity"))
            QueryIdsInto(Acore::StringFormat("SELECT identity FROM mod_rowow_class_identity WHERE guid = {}", guid), ids.K);
        if (HasTable(schema, "mod_rowow_identity_placement")) // R1: an identity a GM unlinked is kept only here
            QueryIdsInto(Acore::StringFormat("SELECT identity FROM mod_rowow_identity_placement WHERE guid = {}", guid), ids.K);
        if (HasTable(schema, "mod_cityofheroes_hero"))
            QueryIdsInto(Acore::StringFormat("SELECT hero_id FROM mod_cityofheroes_hero WHERE guid = {}", guid), ids.K);
        QueryIdsInto(Acore::StringFormat("SELECT id FROM mail WHERE receiver = {}", guid), ids.Mails);
        QueryIdsInto(Acore::StringFormat("SELECT id FROM character_pet WHERE owner = {}", guid), ids.Pets);
        QueryIdsInto(Acore::StringFormat("SELECT guid FROM item_instance WHERE owner_guid = {}", guid), ids.Items);
        for (ItemPlaceQuery const& place : ItemPlaces)
            if (HasTable(schema, place.table))
                QueryIdsInto(Expand(place.sql, guid, account, &ids), ids.Items);
    }

    // A row as SQL values, built by the server: strings and binaries as hex literals (exact bytes, any character set), floats through a double
    // (MySQL prints a double in its shortest exact form, and a FLOAT widened to a double is exact, so the text identifies the stored value and
    // re-inserts it bit for bit), everything else QUOTE()d.  The same text is the capture, the INSERT and the digest.  No expression gives SQL
    // NULL, so CONCAT_WS drops no column
    std::string ColumnExpression(ColumnInfo const& column)
    {
        std::string const c = "`" + column.name + "`";
        static std::set<std::string> const hexTypes = { "char", "varchar", "tinytext", "text", "mediumtext", "longtext", "binary", "varbinary",
            "tinyblob", "blob", "mediumblob", "longblob" };
        if (hexTypes.count(column.type))
            return "IF(" + c + " IS NULL, 'NULL', CONCAT('X''', HEX(" + c + "), ''''))";
        if (column.type == "bit")
            return "IF(" + c + " IS NULL, 'NULL', CONCAT('0x', HEX(" + c + ")))";
        if (column.type == "float" || column.type == "double" || column.type == "real")
            return "IF(" + c + " IS NULL, 'NULL', QUOTE(" + c + " + 0e0))";
        return "QUOTE(" + c + ")";
    }

    // Review S1: a row is a comma list of the literals ColumnExpression builds, and nothing else: NULL, X'hex', 0xhex, or a QUOTE()d string
    // ('...' with backslash escapes; QUOTE writes a quote as \').  A statement, a function call or a comment is refused, so a marker is never
    // executed as SQL.  values: the literals, in column order
    bool SplitLiteralRow(std::string const& row, std::vector<std::string>& values)
    {
        values.clear();
        std::size_t const n = row.size();
        std::size_t i = 0;
        auto isHex = [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; };
        while (true)
        {
            std::size_t const start = i;
            if (row.compare(i, 4, "NULL") == 0)
                i += 4;
            else if (i + 1 < n && row[i] == 'X' && row[i + 1] == '\'')
            {
                i += 2;
                while (i < n && isHex(row[i]))
                    ++i;
                if (i >= n || row[i] != '\'')
                    return false;
                ++i;
            }
            else if (i + 1 < n && row[i] == '0' && row[i + 1] == 'x')
            {
                i += 2;
                std::size_t const digits = i;
                while (i < n && isHex(row[i]))
                    ++i;
                if (i == digits)
                    return false;
            }
            else if (i < n && row[i] == '\'')
            {
                ++i;
                while (i < n && row[i] != '\'')
                {
                    if (row[i] == '\\')
                    {
                        if (i + 1 >= n)
                            return false;
                        i += 2;
                    }
                    else
                        ++i;
                }
                if (i >= n)
                    return false;
                ++i;
            }
            else
                return false;
            values.push_back(row.substr(start, i - start));
            if (i == n)
                return true;
            if (row[i] != ',')
                return false;
            ++i;
        }
    }

    bool CaptureTable(Schema const& schema, TableSpec const& spec, uint32 guid, uint32 account, IdSets const& ids, TableRows& out)
    {
        auto itr = schema.find(spec.name);
        if (itr == schema.end())
            return false;
        out = TableRows();
        out.name = spec.name;
        out.restore = spec.restore;
        std::string select;
        for (ColumnInfo const& column : itr->second)
        {
            out.columns.push_back(column.name);
            out.types.push_back(column.type);
            if (!select.empty())
                select += ", ";
            select += ColumnExpression(column);
        }
        std::string const sql = "SELECT CONCAT_WS(',', " + select + ") FROM `" + out.name + "` WHERE " + Expand(spec.where, guid, account, &ids);
        if (QueryResult result = CharacterDatabase.Query(sql))
        {
            do
            {
                out.rows.push_back((*result)[0].Get<std::string>());
            } while (result->NextRow());
        }
        std::sort(out.rows.begin(), out.rows.end());
        return true;
    }

    // Separate autocommit reads, not one consistent snapshot: every caller runs it after a barrier, with the character offline
    void Capture(Schema const& schema, uint32 guid, uint32 account, IdSets const& ids, Snapshot& snap)
    {
        snap.tables.clear();
        snap.guid = guid;
        snap.account = account;
        snap.ids = ids;
        for (TableSpec const& spec : RowSet)
        {
            TableRows rows;
            if (CaptureTable(schema, spec, guid, account, ids, rows))
                snap.tables.push_back(std::move(rows));
        }
    }

    // Every row of the capture again, from the live rows (the id sets taken anew): the list of tables whose rows differ, empty when none
    std::string CompareWithLive(Schema const& schema, Snapshot const& snap)
    {
        IdSets live;
        ComputeIds(schema, snap.guid, snap.account, live);
        Snapshot now;
        Capture(schema, snap.guid, snap.account, live, now);
        std::map<std::string, TableRows const*> byName;
        for (TableRows const& table : now.tables)
            byName[table.name] = &table;
        std::string differences;
        uint32 tables = 0;
        bool neverWritten = false;
        for (TableRows const& table : snap.tables)
        {
            auto itr = byName.find(table.name);
            if (itr == byName.end())
            {
                differences += Acore::StringFormat("{}{} gone", differences.empty() ? "" : "; ", table.name);
                continue;
            }
            ++tables;
            if (itr->second->rows == table.rows)
                continue;
            std::vector<std::string> onlyBefore, onlyNow;
            std::set_difference(table.rows.begin(), table.rows.end(), itr->second->rows.begin(), itr->second->rows.end(), std::back_inserter(onlyBefore));
            std::set_difference(itr->second->rows.begin(), itr->second->rows.end(), table.rows.begin(), table.rows.end(), std::back_inserter(onlyNow));
            differences += Acore::StringFormat("{}{} ({} rows only in the capture, {} only now{})", differences.empty() ? "" : "; ", table.name,
                onlyBefore.size(), onlyNow.size(), table.restore ? "" : "; a table the run never writes");
            neverWritten = neverWritten || !table.restore;
        }
        if (differences.empty())
            return std::string();
        return Acore::StringFormat("{} (of {} tables){}", differences, tables, neverWritten ? ". A table the run never writes (guild, group, arena team, instance "
            "bind, auction, petition) changed: no restore can settle that; compare it by hand, fix the rows, then delete the marker" : "");
    }

    // Review S1, S7: the snapshot's tables are exactly the row set's tables of the live schema, each with its own restore flag, the same columns
    // and column types, and rows made only of literals
    bool ValidateSnapshot(Schema const& schema, Snapshot const& snap, std::string& error)
    {
        std::set<std::string> seen;
        std::vector<std::string> values;
        for (TableRows const& table : snap.tables)
        {
            TableSpec const* spec = FindSpec(table.name);
            if (!spec)
            {
                error = Acore::StringFormat("table {} of the snapshot is not in the row set", table.name);
                return false;
            }
            if (spec->restore != table.restore)
            {
                error = Acore::StringFormat("table {} of the snapshot has another restore flag than the row set's", table.name);
                return false;
            }
            if (!seen.insert(table.name).second)
            {
                error = Acore::StringFormat("table {} is twice in the snapshot", table.name);
                return false;
            }
            auto itr = schema.find(table.name);
            if (itr == schema.end())
            {
                error = Acore::StringFormat("table {} of the snapshot is gone", table.name);
                return false;
            }
            if (itr->second.size() != table.columns.size() || table.types.size() != table.columns.size())
            {
                error = Acore::StringFormat("table {} has other columns than at the capture", table.name);
                return false;
            }
            for (std::size_t i = 0; i < table.columns.size(); ++i)
            {
                if (itr->second[i].name != table.columns[i] || itr->second[i].type != table.types[i])
                {
                    error = Acore::StringFormat("table {} column {}: now `{}` {}, at the capture `{}` {}", table.name, i + 1, itr->second[i].name, itr->second[i].type,
                        table.columns[i], table.types[i]);
                    return false;
                }
            }
            for (std::string const& row : table.rows)
            {
                if (!SplitLiteralRow(row, values) || values.size() != table.columns.size())
                {
                    error = Acore::StringFormat("table {}: a row of the snapshot is not a list of {} literals", table.name, table.columns.size());
                    return false;
                }
            }
        }
        for (TableSpec const& spec : RowSet)
        {
            if (HasTable(schema, spec.name) && !seen.count(spec.name))
            {
                error = Acore::StringFormat("table {} exists now but is not in the snapshot (added since the capture): its rows could not be restored", spec.name);
                return false;
            }
        }
        return true;
    }

    // Review S3: no id the restore would delete and write back may belong to another character now
    std::string ForeignOwners(Schema const& schema, uint32 guid, IdSets const& ids)
    {
        std::string const g = std::to_string(guid);
        std::string const items = JoinIds(ids.Items);
        std::string const mails = JoinIds(ids.Mails);
        std::string const pets = JoinIds(ids.Pets);
        std::set<uint64> k = ids.K;
        k.insert(guid);
        std::string const keys = JoinIds(k);
        std::pair<char const*, std::string> const checks[] =
        {
            { "item_instance",            "SELECT COUNT(*) FROM item_instance WHERE guid IN (" + items + ") AND owner_guid NOT IN (0, " + g + ")" },
            { "character_inventory",      "SELECT COUNT(*) FROM character_inventory WHERE item IN (" + items + ") AND guid <> " + g },
            { "mail",                     "SELECT COUNT(*) FROM mail WHERE id IN (" + mails + ") AND receiver <> " + g },
            { "mail_items",               "SELECT COUNT(*) FROM mail_items WHERE (mail_id IN (" + mails + ") OR item_guid IN (" + items + ")) AND receiver <> " + g },
            { "character_pet",            "SELECT COUNT(*) FROM character_pet WHERE id IN (" + pets + ") AND owner <> " + g },
            { "mod_rowow_identity_slot",  "SELECT COUNT(*) FROM mod_rowow_identity_slot WHERE identity IN (" + keys + ") AND guid <> " + g },
            { "mod_rowow_class_identity", "SELECT COUNT(*) FROM mod_rowow_class_identity WHERE identity IN (" + keys + ") AND guid <> " + g },
            { "mod_rowow_identity_placement", "SELECT COUNT(*) FROM mod_rowow_identity_placement WHERE identity IN (" + keys + ") AND guid <> " + g },
            { "mod_cityofheroes_hero",    "SELECT COUNT(*) FROM mod_cityofheroes_hero WHERE hero_id IN (" + keys + ") AND guid <> " + g },
        };
        std::string found;
        for (auto const& [table, sql] : checks)
        {
            if (!HasTable(schema, table))
                continue;
            std::string const count = QueryValue(sql);
            if (count != "0")
                found += Acore::StringFormat("{}{} {}", found.empty() ? "" : ", ", table, count == "-" ? std::string("(the check failed)") : count);
        }
        return found;
    }

    // Review S1: every row the restore would insert matches its table's WHERE for this character (the literals as a derived table), so a
    // snapshot can only write rows the restore's own DELETE covers
    bool RowsMatchWhere(Snapshot const& snap, IdSets const& ids, std::string& error)
    {
        std::vector<std::string> values;
        for (TableRows const& table : snap.tables)
        {
            if (!table.restore || table.rows.empty())
                continue;
            TableSpec const* spec = FindSpec(table.name);
            std::string const where = Expand(spec->where, snap.guid, snap.account, &ids);
            uint64 matched = 0;
            std::string selects;
            uint32 chunkRows = 0;
            auto flush = [&]() -> bool
            {
                if (selects.empty())
                    return true;
                std::string const count = QueryValue("SELECT COUNT(*) FROM (" + selects + ") AS mwst WHERE " + where);
                selects.clear();
                chunkRows = 0;
                if (count == "-")
                    return false;
                matched += std::stoull(count);
                return true;
            };
            for (std::string const& row : table.rows)
            {
                SplitLiteralRow(row, values);
                std::string select = selects.empty() ? "SELECT " : " UNION ALL SELECT ";
                for (std::size_t i = 0; i < values.size(); ++i)
                    select += (i ? ", " : "") + values[i] + " AS `" + table.columns[i] + "`";
                selects += select;
                // at most 200 rows or 256 KB per derived table (a long UNION ALL can hit the parser's limits)
                if ((++chunkRows >= 200 || selects.size() > 256 * 1024) && !flush())
                    break;
            }
            if (!flush() || matched != table.rows.size())
            {
                error = Acore::StringFormat("table {}: {} of the snapshot's {} rows are this character's by the row set's WHERE: nothing restored", table.name, matched,
                    table.rows.size());
                return false;
            }
        }
        return true;
    }

    // The restore: one transaction, every DELETE first (the id sets of the capture joined with the live ones, so rows a case made go too), then
    // the captured rows.  Only tables of the snapshot are touched.  error: why it cannot be built (then nothing is sent)
    bool BuildRestore(Schema const& schema, Snapshot const& snap, CharacterDatabaseTransaction trans, std::string& error, uint32& statements)
    {
        statements = 0;
        if (!ValidateSnapshot(schema, snap, error))
            return false;
        IdSets ids = snap.ids;
        IdSets live;
        ComputeIds(schema, snap.guid, snap.account, live);
        ids.Merge(live);

        std::string const foreign = ForeignOwners(schema, snap.guid, ids);
        if (!foreign.empty())
        {
            error = "ids of the snapshot now belong to another character (" + foreign + "): nothing restored";
            return false;
        }
        if (!RowsMatchWhere(snap, ids, error))
            return false;

        for (TableRows const& table : snap.tables)
        {
            if (!table.restore)
                continue;
            trans->Append(std::string("DELETE FROM `") + table.name + "` WHERE " + Expand(FindSpec(table.name)->where, snap.guid, snap.account, &ids));
            ++statements;
        }

        for (TableRows const& table : snap.tables)
        {
            if (!table.restore || table.rows.empty())
                continue;
            std::string head = "INSERT INTO `" + table.name + "` (";
            for (std::size_t i = 0; i < table.columns.size(); ++i)
                head += (i ? ", `" : "`") + table.columns[i] + "`";
            head += ") VALUES ";
            std::string sql;
            for (std::string const& row : table.rows)
            {
                if (sql.empty())
                    sql = head;
                else
                    sql += ", ";
                sql += "(" + row + ")";
                if (sql.size() > 256 * 1024)
                {
                    trans->Append(sql);
                    ++statements;
                    sql.clear();
                }
            }
            if (!sql.empty())
            {
                trans->Append(sql);
                ++statements;
            }
        }
        return true;
    }

    // FNV-1a 64 of the marker's bytes before its end line: a marker cut short, or changed by hand, does not read
    uint64 MarkerHash(std::string_view data)
    {
        uint64 hash = 14695981039346656037ull;
        for (unsigned char c : data)
        {
            hash ^= c;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    // The marker file: built whole, written and flushed to the disk under a temporary name, then renamed, so a marker that exists is complete
    bool WriteSnapshotFile(Snapshot const& snap, std::string const& path, std::string& error)
    {
        std::string body = Acore::StringFormat("MWST-SNAPSHOT 2\nrun {}\nguid {}\nname {}\naccount {}\nonline {}\nfingerprint {}\n", snap.run, snap.guid, snap.name,
            snap.account, snap.accountOnline, snap.fingerprint);
        body += "ids K " + JoinIds(snap.ids.K) + "\n";
        body += "ids ITEMS " + JoinIds(snap.ids.Items) + "\n";
        body += "ids MAILS " + JoinIds(snap.ids.Mails) + "\n";
        body += "ids PETS " + JoinIds(snap.ids.Pets) + "\n";
        for (TableRows const& table : snap.tables)
        {
            body += Acore::StringFormat("table {} {} {}\n", table.name, table.restore ? 1 : 0, table.columns.size());
            for (std::size_t i = 0; i < table.columns.size(); ++i)
                body += "col " + table.columns[i] + " " + table.types[i] + "\n";
            body += Acore::StringFormat("rows {}\n", table.rows.size());
            for (std::string const& row : table.rows)
                body += Acore::StringFormat("row {}\n", row.size()) + row + "\n";
        }
        body += Acore::StringFormat("end-snapshot {:016x}\n", MarkerHash(body));

        std::string const temp = path + ".tmp";
        FILE* file = std::fopen(temp.c_str(), "wb");
        if (!file)
        {
            error = "cannot write " + temp;
            return false;
        }
        bool ok = std::fwrite(body.data(), 1, body.size(), file) == body.size();
        ok = ok && std::fflush(file) == 0;
#if AC_PLATFORM == AC_PLATFORM_WINDOWS
        ok = ok && _commit(_fileno(file)) == 0;
#else
        ok = ok && fsync(fileno(file)) == 0;
#endif
        ok = (std::fclose(file) == 0) && ok;
        if (!ok)
        {
            error = "cannot write " + temp + " whole";
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            return false;
        }
        std::error_code ec;
        std::filesystem::rename(temp, path, ec);
        if (ec)
        {
            error = "cannot rename " + temp + ": " + ec.message();
            return false;
        }
        return true;
    }

    // Review S1: strict.  The version, the hash of every byte, every line's shape; ValidateSnapshot and RowsMatchWhere check the content
    bool ReadSnapshotFile(std::string const& path, Snapshot& snap, std::string& error)
    {
        auto bad = [&error, &path](std::string const& what) { error = Acore::StringFormat("{}: {}", path, what); return false; };
        std::string data;
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return bad("cannot read it");
            std::ostringstream all;
            all << file.rdbuf();
            data = all.str();
        }
        std::size_t const end = data.rfind("end-snapshot ");
        if (end == std::string::npos || (end != 0 && data[end - 1] != '\n'))
            return bad("no end-snapshot line (cut short?)");
        std::string const tail = data.substr(end);
        if (tail != Acore::StringFormat("end-snapshot {:016x}\n", MarkerHash(std::string_view(data.data(), end))))
            return bad("its hash does not match its content (cut short or changed by hand): not applied");

        snap = Snapshot();
        std::istringstream in(data.substr(0, end));
        std::string line;
        if (!std::getline(in, line) || line != "MWST-SNAPSHOT 2")
            return bad("not a selftest snapshot of this version");
        TableRows* table = nullptr;
        std::size_t expectRows = 0;
        std::size_t expectColumns = 0;
        auto tableDone = [&]() { return table == nullptr || (table->rows.size() == expectRows && table->columns.size() == expectColumns); };
        while (std::getline(in, line))
        {
            std::size_t const space = line.find(' ');
            std::string const key = line.substr(0, space);
            std::string const rest = space == std::string::npos ? std::string() : line.substr(space + 1);
            try
            {
                if (key == "run" && !table)
                    snap.run = uint32(std::stoul(rest));
                else if (key == "guid" && !table)
                    snap.guid = uint32(std::stoul(rest));
                else if (key == "name" && !table)
                    snap.name = rest;
                else if (key == "account" && !table)
                    snap.account = uint32(std::stoul(rest));
                else if (key == "online" && !table)
                    snap.accountOnline = int32(std::stol(rest));
                else if (key == "fingerprint" && !table)
                    snap.fingerprint = rest;
                else if (key == "ids" && !table)
                {
                    std::size_t const sp = rest.find(' ');
                    std::string const set = rest.substr(0, sp);
                    std::set<uint64> ids = ParseIds(sp == std::string::npos ? std::string() : rest.substr(sp + 1));
                    if (set == "K")
                        snap.ids.K = ids;
                    else if (set == "ITEMS")
                        snap.ids.Items = ids;
                    else if (set == "MAILS")
                        snap.ids.Mails = ids;
                    else if (set == "PETS")
                        snap.ids.Pets = ids;
                    else
                        return bad("unknown id set " + set);
                }
                else if (key == "table")
                {
                    if (!tableDone())
                        return bad("a table's columns or rows are cut short");
                    std::istringstream parts(rest);
                    TableRows rows;
                    int restore = -1;
                    parts >> rows.name >> restore >> expectColumns;
                    if (rows.name.empty() || (restore != 0 && restore != 1) || !parts)
                        return bad("a table line does not read: " + line);
                    rows.restore = restore == 1;
                    snap.tables.push_back(std::move(rows));
                    table = &snap.tables.back();
                    expectRows = 0;
                }
                else if (key == "col" && table && table->rows.empty())
                {
                    std::size_t const sp = rest.find(' ');
                    if (sp == std::string::npos)
                        return bad("a column line has no type: " + line);
                    table->columns.push_back(rest.substr(0, sp));
                    table->types.push_back(rest.substr(sp + 1));
                }
                else if (key == "rows" && table)
                    expectRows = std::stoul(rest);
                else if (key == "row" && table)
                {
                    std::size_t const size = std::stoul(rest);
                    std::string row(size, '\0');
                    if (size && !in.read(&row[0], std::streamsize(size)))
                        return bad("a row is cut short");
                    if (in.get() != '\n')
                        return bad("a row does not end its line");
                    table->rows.push_back(std::move(row));
                }
                else
                    return bad("unexpected line: " + line.substr(0, 80));
            }
            catch (std::exception const&)
            {
                return bad("a number does not read: " + line.substr(0, 80));
            }
        }
        if (!tableDone())
            return bad("a table's columns or rows are cut short");
        if (!snap.guid || !snap.account || snap.name.empty())
            return bad("no guid, name or account");
        return true;
    }

    std::string FormatSeconds(uint32 ms)
    {
        return Acore::StringFormat("{}.{}", ms / 1000, (ms % 1000) / 100);
    }

    // The CliHandler's print callback: the command's output, line by line
    void CollectCliOutput(void* arg, std::string_view text)
    {
        std::string& buffer = *static_cast<std::string*>(arg);
        buffer.append(text.data(), text.size());
    }

    std::vector<std::string> SplitLines(std::string const& text)
    {
        std::vector<std::string> lines;
        std::string line;
        for (char c : text)
        {
            if (c == '\r')
                continue;
            if (c == '\n')
            {
                if (!line.empty())
                    lines.push_back(line);
                line.clear();
            }
            else
                line += c;
        }
        if (!line.empty())
            lines.push_back(line);
        return lines;
    }

    // MW-DEVOPS (DESIGN-CHECK M5): standby, sunset, the rollover window and the handoff spike all move or keep sessions by rules a headless
    // session breaks (MWRollover::Update treats every player whose session has no socket as lost and moves its account).  Rollover acts only in
    // sunset or beside an outgoing process, so refusing those (and the handoff) keeps it from ever reaching the test account; no change there
    std::string DevopsBlock()
    {
        if (sMWStandby->Deferring())
            return "this process is in standby (MW.Standby)";
        if (sMWStandby->Sunset() || sMWStandby->Outgoing())
            return "this process is in sunset or is the outgoing process of a rollover window (MW.Rollover)";
        if (sMWStandby->BesideOutgoing())
            return "an outgoing process of a rollover window still has players (MW.Rollover)";
        if (sMWHandoff->Enabled())
            return "MW.Handoff.Enabled is on";
        return std::string();
    }

    std::string Fingerprint(uint32 guid)
    {
        return QueryValue(Acore::StringFormat("SELECT CONCAT('creation_date ', creation_date) FROM characters WHERE guid = {}", guid));
    }

    std::string MarkerDir()
    {
        return sLog->GetLogsDir() + "mwselftest/";
    }

    std::string MarkerPath(uint32 guid)
    {
        return MarkerDir() + Acore::StringFormat("snapshot-{}.mwst", guid);       // not SQL: never source it
    }
}

// =================================================================================================================================================
// The runner: one run, a list of steps.  A step returns Done (the next one runs in the same update), Wait (it is called again at the next update,
// until its time is up) or Fail.  Everything on the world thread
// =================================================================================================================================================

class MWSelfTestRunner
{
public:
    enum class StepState : uint8 { Done, Wait, Fail };
    enum class Kind : uint8 { Begin, CaseBegin, CaseRestore, Normal, Cleanup, CaseEnd, RunRestore, RunLate, RunEnd };

    struct Step
    {
        std::string label;
        std::function<StepState()> fn;
        uint32 timeoutMs = 10000;
        int32 caseIndex = -1;
        Kind kind = Kind::Normal;
    };

    struct CaseDef
    {
        char const* name;
        char const* about;
        bool needsRigStart;                     // the start state must be the rig's (rec and classes of new-c1.out:11 / t3a.out F0)
        void (MWSelfTestRunner::*build)();
    };

    static std::vector<CaseDef> const& Cases()
    {
        static std::vector<CaseDef> const cases =
        {
            { "relog",      "login, logout, login, logout: the rows and the class set, records, levels, spells, powers, items, world sets the same each time",
                false, &MWSelfTestRunner::BuildRelog },
            { "attr",       "c1's shape: attributes 1 4 1, 2 4 1 (the Warrior closes, Paladin), relog, 1 4 1 (merge2\\new-c1.out)",
                true,  &MWSelfTestRunner::BuildAttr },
            { "align",      "c3's shape: attributes 1 4 1, alignment 3 (the Bard closes), relog, alignment 1, secondary EQ_BARD (merge2\\new-c3.out)",
                true,  &MWSelfTestRunner::BuildAlign },
            { "t1010.fail", "t3a: a planted build row fails the switch's transaction; nothing changes; the row gone, the switch goes through; back (s1010\\t3a.out)",
                true,  &MWSelfTestRunner::BuildFail },
            { "c4",         "c4's server half: 110451 into the Bard's inventory, +2, -2, relog, Secondary none and back (s92a\\coord\\c4.out)",
                true,  &MWSelfTestRunner::BuildC4 },
            // Chunk W2a (scratch\\sW2 PLAN.md section 7.1: S0, S1, S11, S12; W2b adds S2-S10)
            { "w2",         "W2a: the W2 seams read (S0), a new item into a named inventory (S1, W2.3), the rows of a class inventory not loaded (S11, W2.7a), own money out of a form (S12, W2.8); W2b: the adoption (S2-S10, W2.4)",
                true,  &MWSelfTestRunner::BuildW2 },
            // MW-DEV A1a (astral; scratch\lane\a1 PLAN.md section 4): headless only (no client has the twins' rows before Lane Two's A2)
            { "astral.spawn", "A1a + A1b: twin rows and data ids (10000 = Elwynn's twin); A1b: closed plane folds, .mwastral open 0 1 + access on, the resolver from the twin (keep plane, EXACT, battleground, own id), close refused on the twin, closed + folds after; the headless character onto 10000 at Goldshire (EXACT), the shared spawns loaded; on a scratch spawn of the case's own (memory only, no real spawn written): SaveToDB/DeleteFromDB refused on the twin (memory unchanged, no row), a physical-only mark refusing its load and its row, cleared and loading again, the respawn key's two creature_respawn rows; back to 0; the scratch rows gone on every path. The GM command paths (.npc add/delete/move/set model/info on 0 and 10000) are a1a-cases.sh's",
                false, &MWSelfTestRunner::BuildAstralSpawn },
            // Research 37 chunk 37-E1 (scratch\lane\e37 PLAN.md section 8): math only, no login
            { "xp-baseline", "37-E1: Azeroth's rows at rate 1 (95/195/330/525/530/535/570/920/930/975/980), the live snapshot (Azeroth = formula at Rate.XP.Kill with all 100 rows when it is > 0, Norrath = Azeroth's array and its own all 0, above 100 = row 100), RebuildWorld (Norrath: nothing swapped; Azeroth: a new snapshot, every world's rows and built flags unchanged), a memory fixture's override rows (a field of 0 not overridden) and filled base and job holes",
                false, &MWSelfTestRunner::BuildXPBaseline },
            { "xp-math",    "37-E1: the share math (MWExperience::ComputeShare): X1 475 +-10, X2 975 +-10, identity (1234 at baseline 930 back to 1234), min 1, holes, the half-level cap, Convert 0 (X11), an owned class's base and job (Lane RO answers 1, 2)",
                false, &MWSelfTestRunner::BuildXPMath },
            // Research 37 chunk 37-E3 (PLAN.md sections 5 and 8): xp-pairs and xp-cases are math (no login); xp-award logs the rig character in and
            // forces the gate for its own run only (MWExperience::ScopedForceForSelfTest), so it passes with any deployed MW.Experience.Enable
            { "xp-pairs",   "37-E3: spec 7's pairs on a memory fixture (Azeroth's formula at rate 1, Norrath reading it, hand rows for Midgard base and job and Primal Earth): every kill world x class world at L 30 and 45 (and 60 without City of Heroes), ten ordinary kills give the Secondary 0.5 x B_G(L) x 10 within one point per kill (Ragnarok's job too); WoW <-> EverQuest Primary rows exact",
                false, &MWSelfTestRunner::BuildXPPairs },
            { "xp-cases",   "37-E3: spec 7's further cases as math: X1, X2, X3 (group of two), X4 (quest at the max, money branch), X6 (at its top: the whole credit to the seam, capped on the bar below), X7 (clamp: L_b 20), X11 (Convert 0), X13 (rest is not in A); X5, X8-X10, X12, X14 are module rows (37-E4..E6), listed only",
                false, &MWSelfTestRunner::BuildXPCases },
            { "xp-award",   "37-E3: Player::AwardBodyExperience on the rig character (Primary Azeroth 1 L30, Secondary Norrath 8 L30): dark as deployed (when the deployed gate is shut: nothing, the amount back); gate forced for the case: the amount back with primaryTakes, 0 without, the Secondary record + the share each time (ComputeShare's credit), the Primary's level and PLAYER_XP untouched, the gate restored",
                true,  &MWSelfTestRunner::BuildXPAward },
        };
        return cases;
    }

    MWSelfTestRunner(MWSelfTestMgr& /*mgr*/, uint32 runId, MWSelfTestMgr::Target const& target, std::vector<CaseDef const*> cases, bool restoreOnly)
        : _runId(runId), _target(target), _cases(std::move(cases)), _restoreOnly(restoreOnly)
    {
        std::error_code ec;
        std::filesystem::create_directories(MarkerDir(), ec);
        _file = std::fopen((MarkerDir() + Acore::StringFormat("run-{}.txt", _runId)).c_str(), "wb");
        _runStartMs = getMSTime();
        _readFailures0 = ReadFailures;
        Build();
    }

    ~MWSelfTestRunner()
    {
        DropSession(false);
        if (_file)
            std::fclose(_file);
    }

    [[nodiscard]] bool Finished() const { return _finished; }
    [[nodiscard]] std::vector<std::string> const& Summary() const { return _summary; }
    [[nodiscard]] uint32 GetRunId() const { return _runId; }

    void RequestAbort(std::string const& why)
    {
        if (_abortReason.empty())
        {
            _abortReason = why;
            _abortPending = true;
        }
    }

    void StatusLines(std::vector<std::string>& out) const
    {
        Step const& step = _steps[std::min(_stepIdx, _steps.size() - 1)];
        out.push_back(Acore::StringFormat("mwclass selftest: run {} {}: {} s; case {} ({}), step {} of {}: {}{}", _runId, _restoreOnly ? "(restore only)" : "",
            FormatSeconds(getMSTimeDiff(_runStartMs, getMSTime())), _caseName.empty() ? "-" : _caseName, step.caseIndex, _stepIdx + 1, _steps.size(), step.label,
            _abortReason.empty() ? "" : "; aborting: " + _abortReason));
        out.push_back(Acore::StringFormat("mwclass selftest: so far: cases pass {} fail {}; checks pass {} fail {}", _casesPass, _casesFail, _checksPass, _checksFail));
    }

    // World shutdown (S9): no save, the marker stays, `.mwclass selftest restore` applies it
    void Shutdown()
    {
        Emit(Acore::StringFormat("MWST {} ABORT the world shuts down during the run; the character is logged out without a save{}", _runId,
            _snapshotTaken ? "; the marker " + MarkerPath(_target.guid) + " stays: `.mwclass selftest restore` applies it" : ""));
        DropSession(false);
        _finished = true;
    }

    void Update(uint32 diff)
    {
        if (_finished)
            return;

        // Run-level guards, each update (M5, and phase 1: nobody else in the world)
        if (_abortReason.empty())
        {
            std::string why = DevopsBlock();
            if (why.empty() && World::IsStopped())
                why = "the world is stopping";
            if (why.empty() && sWorldSessionMgr->GetActiveAndQueuedSessionCount() != 0)
                why = Acore::StringFormat("{} sessions are open (phase 1 runs with nobody else connected)", sWorldSessionMgr->GetActiveAndQueuedSessionCount());
            if (why.empty())
                why = OtherPlayerInWorld();
            if (!why.empty())
                RequestAbort(why);
        }

        // M3: KickPlayer on a headless session only marks it; nothing would ever reap it
        if (_session && _session->IsKicked())
        {
            Emit(Acore::StringFormat("MWST {} {} INFO the session was kicked (KickPlayer: a load or a switch could not go on); logged out without a save", _runId,
                _caseName.empty() ? "run" : _caseName));
            DropSession(false);
            RequestAbort("the session was kicked");
        }

        DriveSession(diff);

        for (uint32 n = 0; n < 64 && !_finished; ++n)
        {
            if (_abortPending)
                HandleAbort();
            if (_stepIdx >= _steps.size())
            {
                _finished = true;
                break;
            }
            Step& step = _steps[_stepIdx];
            if (!_stepStarted)
            {
                _stepStarted = true;
                _stepStartMs = getMSTime();
                _failDetail.clear();
            }
            StepState state = step.fn();
            if (state == StepState::Wait)
            {
                if (getMSTimeDiff(_stepStartMs, getMSTime()) <= step.timeoutMs)
                    break;
                state = StepState::Fail;
                _failDetail = Acore::StringFormat("timed out after {} s{}", FormatSeconds(step.timeoutMs), _failDetail.empty() ? "" : " (" + _failDetail + ")");
                _barrier.reset();
                _commit.reset();
            }
            if (state == StepState::Done)
            {
                Advance();
                continue;
            }
            OnStepFailed(step);
        }
    }

private:
    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Output
    // ------------------------------------------------------------------------------------------------------------------------------------------
    void Emit(std::string const& line)
    {
        LOG_INFO("server.mwselftest", "{}", line);
        if (_file)
        {
            std::fputs(line.c_str(), _file);
            std::fputc('\n', _file);
            std::fflush(_file);
        }
    }

    // A line for the run file only (the commands' output, the states read)
    void Detail(std::string const& line)
    {
        LOG_DEBUG("server.mwselftest", "{}", line);
        if (_file)
        {
            std::fputs(line.c_str(), _file);
            std::fputc('\n', _file);
            std::fflush(_file);
        }
    }

    void Record(std::string const& check, bool pass, std::string const& detail)
    {
        ++(pass ? _checksPass : _checksFail);
        if (!pass)
            _caseFailed = true;
        ++_caseChecks;
        Emit(Acore::StringFormat("MWST {} {}/{} {} {}", _runId, _caseName.empty() ? "run" : _caseName, check, pass ? "PASS" : "FAIL", detail));
    }

    void Info(std::string const& text)
    {
        Emit(Acore::StringFormat("MWST {} {} INFO {}", _runId, _caseName.empty() ? "run" : _caseName, text));
    }

    void Verdict(std::string const& name, bool pass, std::string const& detail)
    {
        ++(pass ? _casesPass : _casesFail);
        Emit(Acore::StringFormat("MWST {} {} {} {}", _runId, name, pass ? "PASS" : "FAIL", detail));
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // The step list
    // ------------------------------------------------------------------------------------------------------------------------------------------
    void Add(std::string label, std::function<StepState()> fn, uint32 timeoutMs = 10000)
    {
        Step step;
        step.label = std::move(label);
        step.fn = std::move(fn);
        step.timeoutMs = timeoutMs;
        step.caseIndex = _buildCase;
        step.kind = _buildKind;
        _steps.push_back(std::move(step));
    }

    void Build()
    {
        _buildCase = -1;
        _buildKind = Kind::Begin;
        Add("begin.guards", [this] { return StepGuards(); });
        Add("begin.schema", [this] { return StepSchema(); });
        AddBarrier("begin");                        // review M3: every save already queued (a logout's) is in before anything is read
        if (_restoreOnly)
            Add("begin.load", [this] { return StepLoadMarker(); });
        else
        {
            Add("begin.offline", [this] { return StepOffline(); }, 5000);
            Add("begin.snapshot", [this] { return StepSnapshot(); });
            Add("begin.state", [this] { return StepStartState(); });

            for (std::size_t i = 0; i < _cases.size(); ++i)
            {
                _buildCase = int32(i);
                _buildKind = Kind::CaseBegin;
                Add("case.begin", [this, i] { return StepCaseBegin(i); });
                if (i > 0)
                {
                    _buildKind = Kind::CaseRestore;
                    AddRestore("case.restore");
                }
                _buildKind = Kind::Normal;
                (this->*(_cases[i]->build))();
                _buildKind = Kind::Cleanup;
                Add("case.cleanup", [this] { return StepEnsureOffline(); }, 30000);
                AddBarrier("case.cleanup");
                _buildKind = Kind::CaseEnd;
                Add("case.end", [this] { return StepCaseEnd(); });
            }
        }
        _buildCase = -1;
        _buildKind = Kind::RunRestore;
        Add("restore.offline", [this] { return StepEnsureOffline(); }, 30000);
        AddRestore("restore");
        _buildKind = Kind::RunLate;
        Add("late.wait", [this] { return getMSTimeDiff(_stepStartMs, getMSTime()) >= 2000 ? StepState::Done : StepState::Wait; }, 5000);
        AddBarrier("late");
        Add("late.verify", [this] { return StepLateVerify(); }, 30000);
        _buildKind = Kind::RunEnd;
        Add("end", [this] { return StepEnd(); });
    }

    void Advance()
    {
        Kind const finished = _steps[_stepIdx].kind;
        ++_stepIdx;
        _stepStarted = false;
        if (_aborted && finished == Kind::CaseEnd)
            JumpTo(Kind::RunRestore, -1, true);
    }

    // fromCurrent: _stepIdx itself may be the target (after Advance moved onto it)
    void JumpTo(Kind kind, int32 caseIndex, bool fromCurrent = false)
    {
        for (std::size_t i = fromCurrent ? _stepIdx : _stepIdx + 1; i < _steps.size(); ++i)
        {
            if (_steps[i].kind == kind && (caseIndex < 0 || _steps[i].caseIndex == caseIndex))
            {
                _stepIdx = i;
                _stepStarted = false;
                _barrier.reset();
                _commit.reset();
                return;
            }
        }
        _stepIdx = _steps.size() - 1;               // the end step
        _stepStarted = false;
    }

    void HandleAbort()
    {
        _abortPending = false;
        _aborted = true;
        Step const& step = _steps[std::min(_stepIdx, _steps.size() - 1)];
        switch (step.kind)
        {
            case Kind::CaseBegin:
            case Kind::CaseRestore:
            case Kind::Normal:
                if (_caseName.empty() && step.caseIndex >= 0)
                {
                    _caseName = _cases[step.caseIndex]->name;
                    _caseFailed = false;
                    _caseChecks = 0;
                    _caseStartMs = getMSTime();
                }
                Record("abort", false, _abortReason);
                JumpTo(Kind::Cleanup, step.caseIndex);
                break;
            case Kind::Begin:
                Verdict("begin", false, "aborted: " + _abortReason);
                if (_snapshotTaken)
                    JumpTo(Kind::RunRestore, -1);
                else
                    JumpTo(Kind::RunEnd, -1);
                break;
            default:                                // cleanup, the restore and the end go on
                Info("abort asked (" + _abortReason + "); the restore goes on");
                break;
        }
    }

    void OnStepFailed(Step const& step)
    {
        std::string const detail = _failDetail.empty() ? std::string("failed") : _failDetail;
        switch (step.kind)
        {
            case Kind::Begin:
                Verdict("begin", false, step.label + ": " + detail);
                if (_snapshotTaken)
                    JumpTo(Kind::RunRestore, -1);
                else
                    JumpTo(Kind::RunEnd, -1);
                break;
            case Kind::CaseBegin:
            case Kind::Normal:
                Record(step.label, false, detail);
                JumpTo(Kind::Cleanup, step.caseIndex);
                break;
            case Kind::CaseRestore:
                // Review S6: no further case, but the run's own restore is still tried (the marker stays if that fails too)
                Record(step.label, false, detail);
                _aborted = true;
                _abortReason = _abortReason.empty() ? "a case restore failed" : _abortReason;
                StepCaseEnd();
                JumpTo(Kind::RunRestore, -1);
                break;
            case Kind::Cleanup:
                Record(step.label, false, detail);
                _aborted = true;
                _abortReason = _abortReason.empty() ? "a case could not be ended (" + detail + ")" : _abortReason;
                JumpTo(Kind::CaseEnd, step.caseIndex);
                break;
            case Kind::RunRestore:
            case Kind::RunLate:
                _restoreFailed = true;
                _restoreDetail = step.label + ": " + detail;
                JumpTo(Kind::RunEnd, -1);
                break;
            default:
                ++_stepIdx;
                _stepStarted = false;
                break;
        }
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // The headless session (DESIGN-CHECK M1, M2, M3)
    // ------------------------------------------------------------------------------------------------------------------------------------------
    bool EnsureSession(std::string& error)
    {
        if (_session)
            return true;
        std::string accountName;
        if (!AccountMgr::GetName(_target.account, accountName))
        {
            error = Acore::StringFormat("account {} has no name in the auth database", _target.account);
            return false;
        }
        // S6: the security of this realm's account_access row, as WorldSocket::HandleAuthSession takes it (mail expiry and the GM checks read it)
        _security = AccountMgr::GetSecurity(_target.account, int32(realm.Id.Realm));
        _session = new WorldSession(_target.account, std::move(accountName), 0, nullptr, AccountTypes(_security), EXPANSION_WRATH_OF_THE_LICH_KING, 0, LOCALE_enUS, 0,
            false, true, 0);
        _session->LoadPermissions();
        _clientReadyPending = false;
        return true;
    }

    void DropSession(bool save)
    {
        if (!_session)
            return;
        if (_session->GetPlayer())
            _session->LogoutPlayer(save);
        delete _session;
        _session = nullptr;
        _clientReadyPending = false;
    }

    Player* GetPlayer() const
    {
        return _session ? _session->GetPlayer() : nullptr;
    }

    // What a client and World::UpdateSessions do for a session, after the maps (M1: the real update, whose false, "no socket", is ignored;
    // M2: the far and near teleport acknowledgements and the client-ready answer)
    void DriveSession(uint32 diff)
    {
        if (!_session)
            return;
        WorldSessionFilter filter(_session);
        _session->Update(diff, filter);

        Player* player = _session->GetPlayer();
        if (!player || _session->PlayerLoading())
            return;
        if (player->IsBeingTeleportedFar())
        {
            // As WorldSession::LogoutPlayer and the offline-session takeover (CharacterHandler.cpp) answer one; the client's CMSG_SET_ACTIVE_MOVER
            // follows at the next update
            _session->HandleMoveWorldportAck();
            _clientReadyPending = true;
            return;
        }
        if (player->IsInWorld() && player->IsBeingTeleportedNear() && player->m_mover)
        {
            if (Player* mover = player->m_mover->ToPlayer())
            {
                WorldPacket ack(MSG_MOVE_TELEPORT_ACK, 20);
                ack << mover->GetPackGUID();
                ack << uint32(0);               // flags
                ack << uint32(0);               // time
                _session->HandleMoveTeleportAck(ack);
            }
        }
        if (_clientReadyPending && player->IsInWorld() && !player->IsBeingTeleported())
        {
            player->SetBorderClientReady();     // what CMSG_SET_ACTIVE_MOVER does (MovementHandler.cpp)
            _clientReadyPending = false;
        }
    }

    // Phase 1: nobody but the test character in the world, for the whole run
    std::string OtherPlayerInWorld() const
    {
        Player* own = GetPlayer();
        std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            if (player && player != own)
                return Acore::StringFormat("another player is in the world ({}, account {})", player->GetName(),
                    player->GetSession() ? player->GetSession()->GetAccountId() : 0u);
        return std::string();
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Readings
    // ------------------------------------------------------------------------------------------------------------------------------------------
    State DbState() const
    {
        State state;
        for (auto const& [label, sql] : DbLabels)
            state.emplace_back(label, QueryValue(Expand(sql, _target.guid, _target.account, nullptr)));
        return state;
    }

    std::string DbValue(std::string const& wanted) const
    {
        for (auto const& [label, sql] : DbLabels)
            if (wanted == label)
                return QueryValue(Expand(sql, _target.guid, _target.account, nullptr));
        return "?";
    }

    static std::string ClassText(MWActiveClass const& active)
    {
        if (!active.IsSet())
            return "none";
        return Acore::StringFormat("{},{} L{}/{}", uint32(active.cls.world), active.key, uint32(active.realLevel), uint32(active.level));
    }

    // The character in memory, in the database readings' formats where they have one (chr, rec, classes)
    State MemState(Player* player) const
    {
        State state;
        MWClassSet const& set = player->GetClassSet();
        MWActiveClass const& primary = player->GetPrimaryClass();
        MWActiveClass const& secondary = player->GetSecondaryClass();
        state.emplace_back("chr", Acore::StringFormat("class {} level {} xp {} map {}", uint32(player->getClass()), uint32(player->GetLevel()),
            player->GetUInt32Value(PLAYER_XP), player->GetMapId()));
        state.emplace_back("money", std::to_string(player->GetMoney()));
        state.emplace_back("rec", Acore::StringFormat("{}|{}|{}|{}|{}|{}|{}", uint32(set.role), uint32(set.secondaryRole), uint32(set.alignment),
            uint32(primary.IsSet() ? primary.cls.world : MW_CLASS_WORLD_NONE), primary.IsSet() ? primary.key : 0u,
            uint32(secondary.IsSet() ? secondary.cls.world : MW_CLASS_WORLD_NONE), secondary.IsSet() ? secondary.key : 0u));
        std::vector<MWClassRecordRow> records = set.records;
        std::sort(records.begin(), records.end(), [](MWClassRecordRow const& a, MWClassRecordRow const& b)
            { return a.world != b.world ? a.world < b.world : a.key < b.key; });
        std::string classes, recordText;
        for (MWClassRecordRow const& row : records)
        {
            classes += Acore::StringFormat("{}{},{} L{}", classes.empty() ? "" : "; ", uint32(row.world), row.key, uint32(row.level));
            recordText += Acore::StringFormat("{}{},{} id {} L{} xp {} flags {}", recordText.empty() ? "" : "; ", uint32(row.world), row.key, uint32(row.classId),
                uint32(row.level), row.xp, row.flags);
        }
        state.emplace_back("classes", classes.empty() ? "-" : classes);
        state.emplace_back("records", recordText.empty() ? "-" : recordText);
        state.emplace_back("slots", Acore::StringFormat("P {} / S {} / B {}", ClassText(primary), ClassText(secondary), ClassText(set.slots[MW_CLASS_SLOT_BONUS])));
        uint32 spells = 0;
        uint64 spellXor = 0;
        for (auto const& [spellId, spell] : player->GetSpellMap())
        {
            if (!spell || spell->State == PLAYERSPELL_REMOVED || !spell->Active)
                continue;
            ++spells;
            spellXor ^= (uint64(spellId) * 2654435761ull) ^ (uint64(spell->specMask) << 40);
        }
        state.emplace_back("spells", Acore::StringFormat("{}/{}", spells, spellXor));
        std::string powers;
        for (uint8 power = 0; power < MW_STOCK_POWER_COUNT; ++power)
            powers += Acore::StringFormat("{}{}={}", powers.empty() ? "" : " ", uint32(power), player->GetMaxPower(Powers(power)));
        state.emplace_back("maxpowers", powers);
        uint32 items = 0;
        uint64 itemXor = 0;
        player->ForEachCarriedItem(0x0F, [&items, &itemXor](Item* item, uint8 inventory)
        {
            ++items;
            itemXor ^= (uint64(item->GetGUID().GetCounter()) * 2654435761ull) ^ (uint64(item->GetCount()) << 48) ^ (uint64(inventory) << 56);
        });
        state.emplace_back("carried", Acore::StringFormat("{}/{}", items, itemXor));
        return state;
    }

    static std::string Value(State const& state, std::string const& label)
    {
        for (auto const& [l, v] : state)
            if (l == label)
                return v;
        return "?";
    }

    // labels: those to compare (empty: every label the two share)
    void CompareStates(std::string const& check, State const& a, State const& b, std::vector<std::string> const& labels, std::string const& source)
    {
        std::string differences;
        uint32 compared = 0;
        for (auto const& [label, valueA] : a)
        {
            if (!labels.empty() && std::find(labels.begin(), labels.end(), label) == labels.end())
                continue;
            std::string const valueB = Value(b, label);
            if (valueB == "?")
                continue;
            ++compared;
            if (valueA != valueB)
                differences += Acore::StringFormat("{}{}: {} -> {}", differences.empty() ? "" : "; ", label, valueA, valueB);
        }
        if (differences.empty())
            Record(check, true, Acore::StringFormat("{} readings equal{}", compared, source.empty() ? "" : " (" + source + ")"));
        else
            Record(check, false, differences + (source.empty() ? "" : " (" + source + ")"));
    }

    void DumpState(std::string const& key, State const& state)
    {
        std::string text;
        for (auto const& [label, value] : state)
            text += Acore::StringFormat(" {}={}", label, value);
        Detail(Acore::StringFormat("MWST {} {} STATE {}:{}", _runId, _caseName.empty() ? "run" : _caseName, key, text));
    }

    // Every item of the character and its places (acct.py's reading: owned by item_instance.owner_guid, placed by the place tables)
    struct ItemReading
    {
        std::set<uint64> owned;
        std::map<uint64, std::vector<std::string>> places;
    };

    ItemReading ReadItems() const
    {
        ItemReading reading;
        IdSets ids;
        ComputeIds(_schema, _target.guid, _target.account, ids);
        QueryIdsInto(Acore::StringFormat("SELECT guid FROM item_instance WHERE owner_guid = {}", _target.guid), reading.owned);
        for (ItemPlaceQuery const& place : ItemPlaces)
        {
            if (!HasTable(_schema, place.table))
                continue;
            // a list, not a set: an item twice in one table counts twice
            if (QueryResult result = CharacterDatabase.Query(Expand(place.sql, _target.guid, _target.account, &ids)))
            {
                do
                {
                    reading.places[(*result)[0].Get<uint64>()].push_back(place.place);
                } while (result->NextRow());
            }
        }
        return reading;
    }

    static bool IsExclusivePlace(std::string const& place)
    {
        for (ItemPlaceQuery const& query : ItemPlaces)
            if (place == query.place)
                return query.exclusive;
        return false;
    }

    // No item of the start lost, none that had a place left with none, none in two places (acct.py's "twice")
    void CheckItems(std::string const& check)
    {
        ItemReading const now = ReadItems();
        uint32 lost = 0, unplaced = 0, twice = 0;
        std::map<std::string, uint32> byPlace;
        std::string examples;
        for (uint64 item : _items0.owned)
        {
            if (!now.owned.count(item) && !now.places.count(item))
            {
                ++lost;
                if (examples.size() < 200)
                    examples += Acore::StringFormat(" lost {}", item);
            }
        }
        for (auto const& [item, places] : _items0.places)
        {
            if (!now.places.count(item) && now.owned.count(item))
            {
                ++unplaced;
                if (examples.size() < 200)
                    examples += Acore::StringFormat(" unplaced {}", item);
            }
        }
        uint32 nowhere = 0;
        for (uint64 item : now.owned)
            if (!now.places.count(item))
                ++nowhere;
        for (auto const& [item, places] : now.places)
        {
            uint32 exclusive = 0;
            for (std::string const& place : places)
            {
                ++byPlace[place];
                exclusive += IsExclusivePlace(place) ? 1 : 0;
            }
            if (exclusive > 1)
            {
                ++twice;
                if (examples.size() < 200)
                    examples += Acore::StringFormat(" twice {}", item);
            }
        }
        std::string placeText;
        for (auto const& [place, count] : byPlace)
            placeText += Acore::StringFormat("{} {}, ", place, count);
        Record(check, lost == 0 && unplaced == 0 && twice == 0, Acore::StringFormat("{} owned: {}nowhere {}; lost {}, unplaced {}, twice {}{}",
            uint32(now.owned.size()), placeText, nowhere, lost, unplaced, twice, examples));
    }

    // The mails a case made: from the character to itself, stationery 61, checked 4, 3650 days (merge2\new-c1.out:94-95)
    void CheckNewMails(std::string const& check, uint32 wantMails, uint32 wantItems, std::string const& note)
    {
        std::string const sql = Acore::StringFormat("SELECT m.id, m.sender, m.stationery, m.checked, CAST(ROUND((m.expire_time - m.deliver_time) / 86400) AS SIGNED), m.subject, "
            "(SELECT COUNT(*) FROM mail_items mi WHERE mi.mail_id = m.id) FROM mail m WHERE m.receiver = {} AND m.id NOT IN ({}) ORDER BY m.id",
            // not JoinIds: its "NULL" for no ids would make NOT IN (NULL) match nothing, so a new mail would never be seen (mail ids start at 1)
            _target.guid, _mails0.empty() ? std::string("0") : JoinIds(_mails0));
        uint32 count = 0, bad = 0;
        uint64 items = 0;
        std::string text;
        if (QueryResult result = CharacterDatabase.Query(sql))
        {
            do
            {
                Field* f = result->Fetch();
                ++count;
                items += f[6].Get<uint64>();
                bool const ok = f[1].Get<uint64>() == _target.guid && f[2].Get<uint32>() == 61 && f[3].Get<uint32>() == 4 && f[4].Get<int64>() == 3650;
                bad += ok ? 0 : 1;
                text += Acore::StringFormat("{}\"{}\" {} items (sender {}, stationery {}, checked {}, {} days){}", text.empty() ? "" : "; ", f[5].Get<std::string>(),
                    f[6].Get<uint64>(), f[1].Get<uint64>(), f[2].Get<uint32>(), f[3].Get<uint32>(), f[4].Get<int64>(), ok ? "" : " BAD");
            } while (result->NextRow());
        }
        Record(check, bad == 0 && count == wantMails && items == wantItems, Acore::StringFormat("{} new mails, {} items (want {}, {}; {}){}{}", count, items,
            wantMails, wantItems, note, text.empty() ? "" : ": ", text));
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Step builders
    // ------------------------------------------------------------------------------------------------------------------------------------------
    void AddBarrier(std::string const& tag)
    {
        Add(tag + ".barrier", [this] { return StepBarrier(); }, 20000);
    }

    void AddRestore(std::string const& tag)
    {
        AddBarrier(tag);
        Add(tag + ".commit", [this] { return StepRestoreCommit(); }, 60000);
        Add(tag + ".verify", [this] { return StepRestoreVerify(); }, 30000);
    }

    void AddLogin(std::string const& tag)
    {
        Add("login" + tag, [this] { return StepLoginQuery(); }, 20000);
        Add("login" + tag + ".wait", [this] { return StepLoginWait(); }, 30000);
        Add("login" + tag + ".ready", [this] { return _clientReadyPending ? StepState::Wait : StepState::Done; }, 5000);
        Add("login" + tag + ".settle", [this] { return StepLoginSettle(); }, 15000);
    }

    void AddLogout(std::string const& tag)
    {
        Add("logout" + tag, [this]
        {
            if (Player* player = GetPlayer())
            {
                (void)player;
                _session->LogoutPlayer(true);
            }
            return StepState::Done;
        });
        AddBarrier("logout" + tag);
    }

    void AddSave(std::string const& tag)
    {
        Add("save" + tag, [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            player->SaveToDB(false, false);         // S4: this character only, never .saveall
            return StepState::Done;
        });
        AddBarrier("save" + tag);
    }

    // A console command, as `mw gm` types it ({N}: the character's name).  expectOk: an error message from it fails the step
    void AddGm(std::string const& command, bool expectOk = true)
    {
        Add("gm " + command, [this, command, expectOk]
        {
            std::string text = command;
            ReplaceAll(text, "{N}", _target.name);
            std::vector<std::string> lines;
            bool const ok = RunGm(text, lines);
            if (!ok && expectOk)
            {
                _failDetail = Acore::StringFormat("refused: {}", lines.empty() ? std::string("no output") : lines.front());
                return StepState::Fail;
            }
            return StepState::Done;
        });
    }

    bool RunGm(std::string const& command, std::vector<std::string>& lines)
    {
        std::string output;
        CliHandler handler(&output, &CollectCliOutput);
        handler.ParseCommands(command);
        bool const ok = !handler.HasSentErrorMessage();
        lines = SplitLines(output);
        Detail(Acore::StringFormat("MWST {} {} GM > {}{}", _runId, _caseName, command, ok ? "" : "   (error)"));
        for (std::string const& line : lines)
            Detail("    " + line);
        return ok;
    }

    // The switch a command asked for has run on the map thread (and a change of roles or alignment landed with it)
    void AddWaitSwitch()
    {
        Add("switch", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            return player->IsClassSwitchPending() || player->IsClassMatrixChangePending() ? StepState::Wait : StepState::Done;
        }, 15000);
    }

    void AddCaptureDb(std::string const& key)
    {
        Add("read " + key, [this, key]
        {
            _states[key] = DbState();
            DumpState(key, _states[key]);
            return StepState::Done;
        });
    }

    void AddCaptureMem(std::string const& key)
    {
        Add("memory " + key, [this, key]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            _states[key] = MemState(player);
            DumpState(key, _states[key]);
            return StepState::Done;
        });
    }

    void AddCompare(std::string const& check, std::string const& a, std::string const& b, std::vector<std::string> labels = {}, std::string source = {})
    {
        Add("compare " + check, [this, check, a, b, labels, source]
        {
            CompareStates(check, _states[a], _states[b], labels, source);
            return StepState::Done;
        });
    }

    void AddExpectDb(std::string const& check, std::string const& label, std::string const& want, std::string const& source)
    {
        Add("expect " + check, [this, check, label, want, source]
        {
            std::string const got = DbValue(label);
            Record(check, got == want, got == want ? Acore::StringFormat("{} {} ({})", label, got, source)
                : Acore::StringFormat("{} want {} got {} ({})", label, want, got, source));
            return StepState::Done;
        });
    }

    void AddExpectMem(std::string const& check, std::string const& label, std::string const& want, std::string const& source)
    {
        Add("expect " + check, [this, check, label, want, source]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            std::string const got = Value(MemState(player), label);
            Record(check, got == want, got == want ? Acore::StringFormat("{} {} in memory ({})", label, got, source)
                : Acore::StringFormat("{} in memory want {} got {} ({})", label, want, got, source));
            return StepState::Done;
        });
    }

    void AddCheckItems(std::string const& check)
    {
        Add("items " + check, [this, check] { CheckItems(check); return StepState::Done; });
    }

    // wantMails/wantItems: the new mails and the items they carry, as the case expects them (the check fails on any other count)
    void AddCheckMails(std::string const& check, uint32 wantMails, uint32 wantItems, std::string const& note)
    {
        Add("mails " + check, [this, check, wantMails, wantItems, note] { CheckNewMails(check, wantMails, wantItems, note); return StepState::Done; });
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Run steps
    // ------------------------------------------------------------------------------------------------------------------------------------------
    StepState StepGuards()
    {
        std::string why = DevopsBlock();
        if (why.empty() && sWorldSessionMgr->GetActiveAndQueuedSessionCount() != 0)
            why = Acore::StringFormat("{} sessions are open (phase 1 runs with nobody else connected)", sWorldSessionMgr->GetActiveAndQueuedSessionCount());
        if (why.empty())
            why = OtherPlayerInWorld();
        if (why.empty() && sConfigMgr->GetOption<int32>("CharacterDatabase.WorkerThreads", 1, false) != 1)
            why = "CharacterDatabase.WorkerThreads is not 1 (the commit barrier needs one worker)";
        if (why.empty())
        {
            // M6: the allow list's name and account are the database's, or nothing runs
            QueryResult result = CharacterDatabase.Query(Acore::StringFormat("SELECT name, account, online FROM characters WHERE guid = {}", _target.guid));
            if (!result)
                why = Acore::StringFormat("no character {}", _target.guid);
            else
            {
                Field* f = result->Fetch();
                if (f[0].Get<std::string>() != _target.name || f[1].Get<uint32>() != _target.account)
                    why = Acore::StringFormat("character {} is {} on account {}, not {} on account {} as MW.SelfTest.Characters says", _target.guid,
                        f[0].Get<std::string>(), f[1].Get<uint32>(), _target.name, _target.account);
            }
        }
        if (why.empty())
        {
            // The account's own tables are in the row set: the account holds the test character alone
            if (QueryResult others = CharacterDatabase.Query(Acore::StringFormat("SELECT guid, name FROM characters WHERE account = {} AND guid <> {}",
                _target.account, _target.guid)))
                why = Acore::StringFormat("account {} also holds character {} ({}): its shared rows would be restored under it", _target.account,
                    (*others)[1].Get<std::string>(), (*others)[0].Get<uint32>());
        }
        if (why.empty() && !_restoreOnly)
        {
            // Review S2: a marker left by a run that did not end is never applied by a run (the rig may have re-imported a fixture since)
            std::error_code ec;
            if (std::filesystem::exists(MarkerPath(_target.guid), ec))
                why = Acore::StringFormat("a run did not end: {} is on disk. `.mwclass selftest restore` applies it; if the characters database was "
                    "re-imported since, delete the file instead", MarkerPath(_target.guid));
        }
        if (why.empty() && Player::IsAccountBankLogoutSavePending(_target.account))
            return StepState::Wait;
        if (!why.empty())
        {
            _failDetail = why;
            return StepState::Fail;
        }
        Info(Acore::StringFormat("character {} ({}) on account {}; cases: {}", _target.name, _target.guid, _target.account, CaseNames()));
        return StepState::Done;
    }

    std::string CaseNames() const
    {
        std::string names;
        for (CaseDef const* def : _cases)
            names += (names.empty() ? "" : ",") + std::string(def->name);
        return names.empty() ? "-" : names;
    }

    StepState StepSchema()
    {
        std::string error;
        if (!LoadSchema(_schema, error))
        {
            _failDetail = error;
            return StepState::Fail;
        }
        // DESIGN-CHECK M7: rows whose other half the server holds in memory are never restored, so the character must have none
        std::string held;
        for (TableSpec const& spec : RowSet)
        {
            if (spec.restore || !HasTable(_schema, spec.name))
                continue;
            std::string const count = QueryValue(std::string("SELECT COUNT(*) FROM `") + spec.name + "` WHERE " + Expand(spec.where, _target.guid, _target.account, nullptr));
            if (count != "0" && count != "-")
                held += Acore::StringFormat("{}{} {}", held.empty() ? "" : ", ", spec.name, count);
        }
        if (!held.empty())
        {
            _failDetail = "the character has rows the run never restores (a guild, group, arena team, instance bind, auction or petition): " + held;
            return StepState::Fail;
        }
        std::vector<std::string> unknown = UnknownTables(_schema);
        if (!unknown.empty())
        {
            std::string names;
            for (std::string const& name : unknown)
                names += (names.empty() ? "" : ", ") + name;
            _failDetail = Acore::StringFormat("{} tables of the characters database are neither in the row set nor global (MWSelfTest.cpp RowSet / GlobalTables): {}",
                unknown.size(), names);
            return StepState::Fail;
        }
        return StepState::Done;
    }

    // Review M3: after the barrier the character is offline in the rows (a logout's save sets characters.online = 0), so no save of it is
    // left in flight when the capture reads
    StepState StepOffline()
    {
        std::string const online = QueryValue(Acore::StringFormat("SELECT online FROM characters WHERE guid = {}", _target.guid));
        if (online != "0")
        {
            _failDetail = Acore::StringFormat("characters.online is {} for {} (a session still has it, or its logout save is not in)", online, _target.name);
            return StepState::Wait;
        }
        return StepState::Done;
    }

    StepState StepLoadMarker()
    {
        std::string const path = MarkerPath(_target.guid);
        std::string error;
        Snapshot snap;
        if (!ReadSnapshotFile(path, snap, error))
        {
            _failDetail = error;
            return StepState::Fail;
        }
        if (snap.guid != _target.guid || snap.account != _target.account || snap.name != _target.name)
        {
            _failDetail = Acore::StringFormat("{} is for {} ({}) on account {}, not the allow-listed character", path, snap.name, snap.guid, snap.account);
            return StepState::Fail;
        }
        // Review S2: the character the marker was taken from, not one re-created or re-imported since
        std::string const live = Fingerprint(_target.guid);
        if (snap.fingerprint != live)
        {
            _failDetail = Acore::StringFormat("{} was taken from {} ({}), the character now has {}: a re-created or re-imported character; not applied "
                "(delete the file if that is expected)", path, snap.name, snap.fingerprint, live);
            return StepState::Fail;
        }
        std::string error2;
        if (!ValidateSnapshot(_schema, snap, error2))
        {
            _failDetail = path + ": " + error2 + "; not applied";
            return StepState::Fail;
        }
        _snapshot = std::make_unique<Snapshot>(std::move(snap));
        _snapshotTaken = true;
        Info(Acore::StringFormat("restoring the marker of run {} ({})", _snapshot->run, path));
        return StepState::Done;
    }

    // S1: one capture per run, written and flushed before the first write
    StepState StepSnapshot()
    {
        auto snap = std::make_unique<Snapshot>();
        snap->run = _runId;
        snap->name = _target.name;
        snap->fingerprint = Fingerprint(_target.guid);
        if (QueryResult online = LoginDatabase.Query(Acore::StringFormat("SELECT online FROM account WHERE id = {}", _target.account)))
            snap->accountOnline = int32((*online)[0].Get<uint32>());
        IdSets ids;
        ComputeIds(_schema, _target.guid, _target.account, ids);
        Capture(_schema, _target.guid, _target.account, ids, *snap);
        std::string error;
        if (!WriteSnapshotFile(*snap, MarkerPath(_target.guid), error))
        {
            _failDetail = error;
            return StepState::Fail;
        }
        uint32 rows = 0;
        for (TableRows const& table : snap->tables)
            rows += uint32(table.rows.size());
        _snapshot = std::move(snap);
        _snapshotTaken = true;
        Info(Acore::StringFormat("snapshot: {} rows of {} tables ({} items, {} mails, {} pets, ids {}) in {}", rows, _snapshot->tables.size(), _snapshot->ids.Items.size(),
            _snapshot->ids.Mails.size(), _snapshot->ids.Pets.size(), JoinIds(_snapshot->ids.K), MarkerPath(_target.guid)));
        return StepState::Done;
    }

    StepState StepStartState()
    {
        _states["D0"] = DbState();
        DumpState("D0", _states["D0"]);
        _items0 = ReadItems();
        _mails0 = _snapshot->ids.Mails;
        Info(Acore::StringFormat("start: chr {} | rec {} | classes {}", Value(_states["D0"], "chr"), Value(_states["D0"], "rec"), Value(_states["D0"], "classes")));
        return StepState::Done;
    }

    StepState StepCaseBegin(std::size_t index)
    {
        CaseDef const& def = *_cases[index];
        _caseName = def.name;
        _caseFailed = false;
        _caseChecks = 0;
        _caseStartMs = getMSTime();
        Info(def.about);
        if (def.needsRigStart)
        {
            State const& d0 = _states["D0"];
            std::string const rec = Value(d0, "rec");
            std::string const classes = Value(d0, "classes");
            if (rec != RigRec0 || classes != RigClasses0)
            {
                _failDetail = Acore::StringFormat("precondition: the start state is not the rig's (want rec {} classes {}; got rec {} classes {}; merge2\\new-c1.out:11, "
                    "s1010\\t3a.out F0)", RigRec0, RigClasses0, rec, classes);
                return StepState::Fail;
            }
        }
        return StepState::Done;
    }

    StepState StepCaseEnd()
    {
        bool const pass = !_caseFailed;
        Verdict(_caseName, pass, Acore::StringFormat("checks={} time={}s", _caseChecks, FormatSeconds(getMSTimeDiff(_caseStartMs, getMSTime()))));
        _caseName.clear();
        return StepState::Done;
    }

    // Review M4, S4: a login still loading is waited out (or, after 20 s, dropped with the session, which drops its pending callback); the
    // character is logged out (an aborted case without a save: the restore follows) and the session is deleted, so nothing of it can write
    // after this step and the next login starts on a new session
    StepState StepEnsureOffline()
    {
        if (_session && _session->PlayerLoading() && getMSTimeDiff(_stepStartMs, getMSTime()) < 20000)
        {
            _failDetail = "a login is still loading";
            return StepState::Wait;
        }
        if (_session && !_session->PlayerLoading() && GetPlayer())
            _session->LogoutPlayer(!_aborted);
        DropSession(false);
        return StepState::Done;
    }

    // The commit barrier: an async transaction queued behind every earlier write (one worker thread), and the account bank's logout save in
    StepState StepBarrier()
    {
        if (!_barrier)
        {
            // The bank's logout save first (queued by LogoutPlayer, pending until its callback ran), then DO 0 behind everything else
            if (Player::IsAccountBankLogoutSavePending(_target.account))
            {
                _failDetail = "the account bank's logout save is still pending";
                return StepState::Wait;
            }
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            trans->Append("DO 0");                  // an empty transaction is never executed (ExecuteTransaction returns -1)
            _barrier.emplace(CharacterDatabase.AsyncCommitTransaction(trans));
            return StepState::Wait;
        }
        if (_barrier->m_future.valid())
        {
            if (_barrier->m_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return StepState::Wait;
            if (!_barrier->m_future.get())
            {
                _barrier.reset();
                _failDetail = "the barrier's transaction did not commit";
                return StepState::Fail;
            }
        }
        _barrier.reset();
        return StepState::Done;
    }

    StepState StepRestoreCommit()
    {
        if (_session)
        {
            _failDetail = "the runner's session still exists (a character in the world or loading)";
            return StepState::Fail;
        }
        if (!_snapshot)
        {
            _failDetail = "no snapshot";
            return StepState::Fail;
        }
        if (!_commit)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            std::string error;
            uint32 statements = 0;
            if (!BuildRestore(_schema, *_snapshot, trans, error, statements))
            {
                _failDetail = error;
                return StepState::Fail;
            }
            _commit.emplace(CharacterDatabase.AsyncCommitTransaction(trans));   // M8: its result is read, never DirectCommitTransaction
            return StepState::Wait;
        }
        if (_commit->m_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return StepState::Wait;
        bool const committed = _commit->m_future.get();
        _commit.reset();
        if (!committed)
        {
            _failDetail = "the restore's transaction did not commit (rolled back; the marker stays)";
            return StepState::Fail;
        }
        return StepState::Done;
    }

    StepState StepRestoreVerify()
    {
        std::string const differences = CompareWithLive(_schema, *_snapshot);
        if (!differences.empty())
        {
            _failDetail = "the rows differ from the snapshot: " + differences;
            return StepState::Fail;
        }
        RefreshCharacterCache();
        Detail(Acore::StringFormat("MWST {} {} restore: every row equal to the snapshot", _runId, _caseName.empty() ? "run" : _caseName));
        return StepState::Done;
    }

    // S3: writes queued after the restore's barrier (a late callback) would show here
    StepState StepLateVerify()
    {
        std::string const differences = CompareWithLive(_schema, *_snapshot);
        if (!differences.empty())
        {
            _failDetail = "rows moved after the restore: " + differences;
            return StepState::Fail;
        }
        return StepState::Done;
    }

    StepState StepEnd()
    {
        if (_session)
        {
            // Only reachable when no restore ran (a failure before the snapshot): restore.offline drops the session before every restore
            Info("the session still existed at the end; logged out without a save");
            DropSession(false);
        }
        std::string const path = MarkerPath(_target.guid);
        if (_snapshotTaken && _snapshot)
        {
            if (_restoreFailed)
                Verdict("restore", false, Acore::StringFormat("{}; the marker {} stays: `.mwclass selftest restore` applies it (a run refuses while it is there)",
                    _restoreDetail.empty() ? std::string("a restore failed") : _restoreDetail, path));
            else
            {
                RestoreAccountOnline(*_snapshot);
                std::error_code ec;
                std::filesystem::remove(path, ec);
                Verdict("restore", true, "every row of the character equal to the snapshot, again 2 s later; the marker removed");
            }
        }
        if (ReadFailures != _readFailures0)
            Verdict("readings", false, Acore::StringFormat("{} readings got no result (a failed query reads \"-\" and would compare equal); first: {}",
                ReadFailures - _readFailures0, ReadFailureFirst));
        else
            Info("readings: every query returned a result");
        uint32 const ms = getMSTimeDiff(_runStartMs, getMSTime());
        std::string const summary = Acore::StringFormat("MWST {} SUMMARY pass {} fail {} time {}", _runId, _casesPass, _casesFail, FormatSeconds(ms));
        Emit(Acore::StringFormat("MWST {} CHECKS pass {} fail {}{}", _runId, _checksPass, _checksFail, _abortReason.empty() ? "" : "; aborted: " + _abortReason));
        Emit(summary);
        _summary = { summary };
        _finished = true;
        return StepState::Done;
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Login and its settle
    // ------------------------------------------------------------------------------------------------------------------------------------------
    StepState StepLoginQuery()
    {
        std::string error;
        if (!EnsureSession(error))
        {
            _failDetail = error;
            return StepState::Fail;
        }
        if (_session->GetPlayer() || _session->PlayerLoading())
        {
            _failDetail = "the session already has a character";
            return StepState::Fail;
        }
        // What HandlePlayerLoginOpcode would have held the login for (the runner calls QueryPlayerLogin directly)
        if (Player::IsAccountBankLogoutSavePending(_target.account))
        {
            _failDetail = "the account bank's logout save is pending";
            return StepState::Wait;
        }
        std::string const other = OtherPlayerInWorld();
        if (!other.empty())
        {
            _failDetail = other;
            return StepState::Fail;
        }
        std::string const block = DevopsBlock();
        if (!block.empty())
        {
            _failDetail = block;
            return StepState::Fail;
        }
        QueryResult result = CharacterDatabase.Query(Acore::StringFormat("SELECT name, account FROM characters WHERE guid = {}", _target.guid));
        if (!result || (*result)[0].Get<std::string>() != _target.name || (*result)[1].Get<uint32>() != _target.account)
        {
            _failDetail = "the character's name or account is no longer the allow list's";
            return StepState::Fail;
        }
        _session->QueryPlayerLogin(ObjectGuid::Create<HighGuid::Player>(_target.guid));
        return StepState::Done;
    }

    StepState StepLoginWait()
    {
        Player* player = GetPlayer();
        if (!player || _session->PlayerLoading() || !player->IsInWorld())
        {
            _failDetail = "the login has not finished";
            return StepState::Wait;
        }
        _clientReadyPending = true;                 // after every login, not only a border (M2): the arrival check waits for it
        if (!_securityReported)
        {
            _securityReported = true;
            Info(Acore::StringFormat("session security={} (account_access of realm {}), map {}", _security, realm.Id.Realm, player->GetMapId()));
        }
        return StepState::Done;
    }

    // Phase 1 has no border: the set fits the place it logs in on and no switch is left pending (else the arrival repair is at work)
    StepState StepLoginSettle()
    {
        Player* player = GetPlayer();
        if (!player || !player->IsInWorld())
        {
            _failDetail = "not in the world";
            return StepState::Fail;
        }
        uint32 const mapId = player->GetMapId();
        if (player->IsClassSwitchPending() || player->IsBeingTeleported() ||
            !player->DoesClassSetFitPlace(MapWorlds::GetWorldOfMap(mapId), MapWorlds::GetPlaneOfMap(mapId)))
        {
            _failDetail = Acore::StringFormat("the class set does not fit map {} yet, or a switch or a teleport is pending", mapId);
            return StepState::Wait;
        }
        return StepState::Done;
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // After a restore
    // ------------------------------------------------------------------------------------------------------------------------------------------
    void RefreshCharacterCache()
    {
        // S5: what the restore changed under the cache (.character, .tele name and the mail list read it): the whole entry, re-read, and the
        // mail count recounted (the character has no guild: the held-rows guard)
        sCharacterCache->RefreshCacheEntry(_target.guid);
    }

    // S8: the login wrote account.online = 1 for a session that has no client; it goes back to what it was
    void RestoreAccountOnline(Snapshot const& snap)
    {
        if (snap.accountOnline >= 0)
            LoginDatabase.DirectExecute(Acore::StringFormat("UPDATE account SET online = {} WHERE id = {}", snap.accountOnline, snap.account));
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // The cases
    // ------------------------------------------------------------------------------------------------------------------------------------------

    // Research 37 chunk 37-E1 (PLAN.md section 8, Rev 1): the cross-world experience tables and the share math.  No login, no database read or
    // write, no award; the spec's numbers at rate 1 (MWExperience::AzerothRow takes the rate), so they pass whatever the deployed conf holds.
    // xp-baseline calls RebuildWorld for Azeroth (the formula again, same rate, same override rows: the same values in a new snapshot, one INFO
    // line); it never calls Build (that reads the database).  "No torn read while a rebuild swaps" is a review item (the snapshot is swapped
    // under MWExperience's reader mutex), not a case
    void RecordNear(std::string const& check, double got, double want, double tolerance, std::string const& note)
    {
        Record(check, std::fabs(got - want) <= tolerance, Acore::StringFormat("got {} want {} (+-{}): {}", got, want, tolerance, note));
    }

    void BuildXPBaseline()
    {
        Add("xp-baseline", [this]
        {
            // Azeroth's rows (spec 3.3's worked values, band 1-57 classic, 58-67 Outland, 68+ Northrend: D1934)
            struct { uint8 level; double want; } const azeroth[] =
                { { 10, 95 }, { 30, 195 }, { 57, 330 }, { 58, 525 }, { 59, 530 }, { 60, 535 }, { 67, 570 }, { 68, 920 }, { 70, 930 }, { 79, 975 }, { 80, 980 } };
            for (auto const& row : azeroth)
                RecordNear(Acore::StringFormat("azeroth.{}", uint32(row.level)), MWExperience::AzerothRow(row.level, 1.0f), row.want, 0.0, "BaseGain(L, L, band) x 1");
            RecordNear("azeroth.rate", MWExperience::AzerothRow(10, 2.0f), 190.0, 0.0, "x Rate.XP.Kill");
            RecordNear("azeroth.level0", MWExperience::AzerothRow(0, 1.0f), 0.0, 0.0, "level 0 has no row");

            // The live snapshot: Azeroth's built rows follow the formula at the running rate; Norrath reads Azeroth's rows (O-178); above 100 reads 100
            std::shared_ptr<MWXPTables const> tables = sMWExperience->GetTables();
            Record("live.built", tables && tables->built[MW_WORLD_AZEROTH] && tables->built[MW_WORLD_NORRATH], "the startup build swapped a snapshot in");
            if (tables)
            {
                float const rate = sWorld->getRate(RATE_XP_KILL);
                MWXPWorldRows const& azerothRows = tables->worlds[MW_WORLD_AZEROTH];
                MWXPWorldRows const& norrathRows = tables->worlds[MW_WORLD_NORRATH];
                uint32 formulaMismatch = 0, aliasMismatch = 0, builtRows = 0, overrideRows = 0, norrathOwn = 0;
                for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
                {
                    if (azerothRows.state[level] == MW_XP_ROW_BUILT)
                    {
                        ++builtRows;
                        if (std::fabs(azerothRows.base[level] - MWExperience::AzerothRow(level, rate)) > 1e-9)
                            ++formulaMismatch;
                    }
                    else if (azerothRows.state[level] == MW_XP_ROW_OVERRIDE)
                        ++overrideRows;
                    // Review S4: Norrath's reads against Azeroth's array itself (not through ReadRow on both sides), and Norrath's own array is never built
                    if (MWExperience::ReadRow(*tables, MW_WORLD_NORRATH, level, false) != azerothRows.base[level] ||
                        MWExperience::ReadRow(*tables, MW_WORLD_NORRATH, level, true) != azerothRows.job[level])
                        ++aliasMismatch;
                    if (norrathRows.base[level] != 0.0 || norrathRows.job[level] != 0.0 || norrathRows.state[level] != MW_XP_ROW_NONE)
                        ++norrathOwn;
                }
                // Rate.XP.Kill > 0: the formula gives every level 1-100 a row (built, or replaced by an override row); 0: none is built
                bool const rowCountOk = rate > 0.0f ? builtRows + overrideRows == MW_XP_MAX_LEVEL : builtRows == 0;
                Record("live.azeroth", formulaMismatch == 0 && rowCountOk, Acore::StringFormat("{} built rows + {} override rows (want {} at Rate.XP.Kill > 0, "
                    "no built row at 0), {} built rows differ from the formula at Rate.XP.Kill {}", builtRows, overrideRows, MW_XP_MAX_LEVEL, formulaMismatch, rate));
                Record("live.norrath", aliasMismatch == 0 && norrathOwn == 0 && tables->built[MW_WORLD_NORRATH] == tables->built[MW_WORLD_AZEROTH],
                    Acore::StringFormat("{} of 100 Norrath reads differ from Azeroth's array; {} of Norrath's own rows are not empty (want 0, 0: Norrath is "
                    "read through Azeroth's table, never built)", aliasMismatch, norrathOwn));
                Record("live.above100", MWExperience::ReadRow(*tables, MW_WORLD_AZEROTH, 150, false) == azerothRows.base[MW_XP_MAX_LEVEL]
                    && MWExperience::ReadRow(*tables, MW_WORLD_AZEROTH, 0, false) == 0.0, "level 150 reads row 100; level 0 reads 0");

                // RebuildWorld (review S4): Norrath swaps nothing; Azeroth swaps a new snapshot whose rows (the formula again at the same rate, the same
                // override rows) and every other world's rows and built flags equal the old one's
                auto sameRows = [](MWXPWorldRows const& a, MWXPWorldRows const& b)
                {
                    for (uint32 level = 0; level <= MW_XP_MAX_LEVEL; ++level)
                        if (a.base[level] != b.base[level] || a.job[level] != b.job[level] || a.state[level] != b.state[level])
                            return false;
                    return true;
                };
                sMWExperience->RebuildWorld(MW_WORLD_NORRATH, "selftest");
                bool const norrathKept = sMWExperience->GetTables() == tables;
                sMWExperience->RebuildWorld(MW_WORLD_AZEROTH, "selftest");
                std::shared_ptr<MWXPTables const> rebuilt = sMWExperience->GetTables();
                uint32 changedWorlds = 0;
                if (rebuilt)
                    for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
                        if (!sameRows(rebuilt->worlds[world], tables->worlds[world]) || rebuilt->built[world] != tables->built[world])
                            ++changedWorlds;
                Record("rebuild", norrathKept && rebuilt && rebuilt != tables && changedWorlds == 0, Acore::StringFormat("Norrath kept the snapshot {} "
                    "(want true); Azeroth swapped a new one {} (want true); {} worlds' rows or built flags changed (want 0)", norrathKept,
                    bool(rebuilt && rebuilt != tables), changedWorlds));
            }

            // A fixture in memory (review S2: a field of 0 is not overridden; job has its own anchors).  The handler gave 10 (base 100, no job) and
            // 20 (base 200, job 50), and 0 at 30 (no value).  Override rows: 15 base 180 only; 20 job 60 only; 12 job 6 only (a base hole);
            // 25 both 0 (sets nothing); 5 job 9 only (below the first base: stands for nothing)
            MWXPWorldRows fixture;
            fixture.base[10] = 100.0;
            fixture.state[10] = MW_XP_ROW_BUILT;
            fixture.base[20] = 200.0;
            fixture.job[20] = 50.0;
            fixture.state[20] = MW_XP_ROW_BUILT;
            fixture.state[30] = MW_XP_ROW_BUILT;
            std::vector<MWXPOverride> overrides(5);
            overrides[0].level = 15;
            overrides[0].base = 180.0;
            overrides[1].level = 20;
            overrides[1].job = 60.0;
            overrides[2].level = 12;
            overrides[2].job = 6.0;
            overrides[3].level = 25;
            overrides[4].level = 5;
            overrides[4].job = 9.0;
            MWXPWorldSummary const summary = MWExperience::FinishWorldRows(fixture, overrides);
            Record("fixture.summary", summary.built == 1 && summary.overrides == 3 && summary.ignored == 2 && summary.top == 20 && summary.filled.size() == 8
                && summary.unfilled.size() == 9, Acore::StringFormat("built {} (want 1: 20 replaced), overrides {} (3), set nothing {} (2: 25, 5), top {} (20), "
                "filled {} (8: 11-14, 16-19), no value {} (9: 1-9)", summary.built, summary.overrides, summary.ignored, uint32(summary.top),
                uint32(summary.filled.size()), uint32(summary.unfilled.size())));
            Record("fixture.override", fixture.base[15] == 180.0 && fixture.state[15] == MW_XP_ROW_OVERRIDE && fixture.base[20] == 200.0 && fixture.job[20] == 60.0
                && fixture.state[20] == MW_XP_ROW_OVERRIDE, "base-only row: its base; job-only row: its job, the built base kept");
            RecordNear("fixture.fill12", fixture.base[12], 132.0, 1e-9, "base on the line 10 (100) to 15 (180) under a job-only row");
            Record("fixture.job12", fixture.job[12] == 6.0 && fixture.state[12] == MW_XP_ROW_OVERRIDE, "the job-only row on a base hole keeps its job");
            RecordNear("fixture.fill17", fixture.base[17], 188.0, 1e-9, "base on the line 15 (180) to 20 (200)");
            RecordNear("fixture.fill17job", fixture.job[17], 39.75, 1e-9, "job on the job line 12 (6) to 20 (60)");
            RecordNear("fixture.job15", fixture.job[15], 26.25, 1e-9, "a base-only row's job is on the job line 12 (6) to 20 (60), not 0");
            Record("fixture.edges", fixture.state[13] == MW_XP_ROW_FILLED && fixture.job[10] == 0.0 && fixture.job[11] == 0.0 && fixture.base[5] == 0.0
                && fixture.job[5] == 0.0 && fixture.state[5] == MW_XP_ROW_NONE && fixture.base[25] == 0.0 && fixture.state[25] == MW_XP_ROW_NONE
                && fixture.base[30] == 0.0 && fixture.state[30] == MW_XP_ROW_NONE && fixture.base[22] == 0.0, "below the first row and above the top: 0 (no "
                "share, D1947); a row of two 0 sets nothing; a job-only row with no base stands for nothing; a handler's 0 is no value; job below its first "
                "anchor is 0");
            return StepState::Done;
        });
    }

    void BuildXPMath()
    {
        Add("xp-math", [this]
        {
            auto share = [](double amount, double bodyBaseline, double classBase, uint64 levelSpan)
            {
                MWXPShareInput in;
                in.amount = amount;
                in.bodyBaseline = bodyBaseline;
                in.classBase = classBase;
                in.sharePct = 50.0;
                in.levelSpan = levelSpan;
                in.maxLevelsPerAward = 0.5f;
                return in;
            };

            // X1: Primary 60 in Hellfire (535 a kill), Secondary 10 (bar 7600): ten kills = 475 +-10
            MWXPShareResult const x1 = MWExperience::ComputeShare(share(535.0, 535.0, 95.0, 7600));
            RecordNear("x1.ke", x1.ke, 1.0, 1e-9, "KE = A / B_W(L_b)");
            RecordNear("x1.ten", double(x1.base * 10), 475.0, 10.0, "ten even kills, Secondary 10");
            // X2: Primary 30 (195 a kill), Secondary 60 held: L_credit 30, ten kills = 975 +-10
            MWXPShareResult const x2 = MWExperience::ComputeShare(share(195.0, 195.0, 195.0, 290000));
            RecordNear("x2.ten", double(x2.base * 10), 975.0, 10.0, "ten even kills, Secondary 60 held at L_credit 30");
            // The identity (D1939; review S4: a case that can fail): a class reading the body's own table at the body's level, at 100%, uncapped,
            // takes exactly the amount, whatever the amount is against the baseline
            MWXPShareInput same = share(1234.0, 930.0, 930.0, 0);
            same.sharePct = 100.0;
            MWXPShareResult const identity = MWExperience::ComputeShare(same);
            Record("identity", identity.base == 1234 && std::fabs(identity.ke - 1234.0 / 930.0) <= 1e-12, Acore::StringFormat("credit {} KE {} (want 1234, "
                "1234/930): KE x B_W(L_b) = A", identity.base, identity.ke));
            // Rounding and holes (D1947)
            RecordNear("min1", double(MWExperience::ComputeShare(share(1.0, 95.0, 10.0, 7600)).base), 1.0, 0.0, "0.05 rounds up to the minimum 1");
            RecordNear("hole.class", double(MWExperience::ComputeShare(share(535.0, 535.0, 0.0, 7600)).base), 0.0, 0.0, "B_G(L_credit) 0: no share");
            RecordNear("hole.body", double(MWExperience::ComputeShare(share(535.0, 0.0, 95.0, 7600)).base), 0.0, 0.0, "B_W(L_b) 0: no share");
            // The half-level cap (MaxLevelsPerAward 0.5 of the class's bar); 0 = no cap
            MWXPShareResult const big = MWExperience::ComputeShare(share(100000.0, 95.0, 95.0, 7600));
            Record("cap", big.base == 3800 && big.capped, Acore::StringFormat("credit {} capped {} (want 3800, true)", big.base, big.capped));
            MWXPShareInput noCap = share(100000.0, 95.0, 95.0, 7600);
            noCap.maxLevelsPerAward = 0.0f;
            RecordNear("cap.off", double(MWExperience::ComputeShare(noCap).base), 50000.0, 0.0, "MaxLevelsPerAward 0: no cap");
            // X11: Convert = 0, SecondaryShare of the raw amount
            MWXPShareInput raw = share(535.0, 535.0, 95.0, 7600);
            raw.convert = false;
            RecordNear("x11", double(MWExperience::ComputeShare(raw).base), 268.0, 0.0, "50% of 535, rounded");
            // An owned class (Rev 1, Lane RO answer 1): base and job rounded apart, min 1 each when its table value is > 0; never capped here
            MWXPShareInput owned = share(100.0, 100.0, 80.0, 10);
            owned.classJob = 40.0;
            owned.ownedProgress = true;
            MWXPShareResult const ownedResult = MWExperience::ComputeShare(owned);
            Record("owned", ownedResult.base == 40 && ownedResult.job == 20 && !ownedResult.capped, Acore::StringFormat("base {} job {} (want 40, 20, no cap)",
                ownedResult.base, ownedResult.job));
            MWXPShareInput ownedSmall = owned;
            ownedSmall.amount = 1.0;
            ownedSmall.bodyBaseline = 1000.0;
            ownedSmall.classJob = 0.5;
            MWXPShareResult const ownedSmallResult = MWExperience::ComputeShare(ownedSmall);
            ownedSmall.classJob = 0.0;
            MWXPShareResult const ownedNoJob = MWExperience::ComputeShare(ownedSmall);
            Record("owned.min1", ownedSmallResult.base == 1 && ownedSmallResult.job == 1 && ownedNoJob.job == 0, Acore::StringFormat(
                "base {} job {} (want 1, 1); job {} with J 0 (want 0)", ownedSmallResult.base, ownedSmallResult.job, ownedNoJob.job));
            // Convert = 0 for an owned class (Rev 1, Lane RO answer 2): job = share x A x J / B
            MWXPShareInput ownedRaw = share(200.0, 100.0, 100.0, 0);
            ownedRaw.classJob = 50.0;
            ownedRaw.ownedProgress = true;
            ownedRaw.convert = false;
            MWXPShareResult const ownedRawResult = MWExperience::ComputeShare(ownedRaw);
            ownedRaw.classBase = 0.0;
            MWXPShareResult const ownedRawNoBase = MWExperience::ComputeShare(ownedRaw);
            Record("owned.x11", ownedRawResult.base == 100 && ownedRawResult.job == 50 && ownedRawNoBase.job == 0, Acore::StringFormat(
                "base {} job {} (want 100, 50); job {} with B 0 (want 0)", ownedRawResult.base, ownedRawResult.job, ownedRawNoBase.job));
            MWXPShareInput none = share(535.0, 535.0, 95.0, 7600);
            none.sharePct = 0.0;
            RecordNear("share0", double(MWExperience::ComputeShare(none).base), 0.0, 0.0, "SecondaryShare 0: nothing");
            Record("round", MWExperience::RoundCredit(2.5, false) == 3 && MWExperience::RoundCredit(0.4, true) == 1 && MWExperience::RoundCredit(0.4, false) == 0
                && MWExperience::RoundCredit(-1.0, true) == 0, "2.5 -> 3, 0.4 -> 1 (at least one) or 0, -1 -> 0");
            return StepState::Done;
        });
    }

    // Research 37 chunk 37-E3 (PLAN.md section 8): spec 7's pairs.  A memory fixture, so the case passes whatever the deployed rates and module
    // tables are: Azeroth's formula at rate 1 (Norrath reads it through MWExperience::ReadRow, O-178), and hand rows for Midgard (base and job) and
    // Primal Earth at the case's levels.  The share as Player::AwardBodyExperience works it (ReadRow at L_credit = min(L_c, L_b), ComputeShare, 50%)
    void BuildXPPairs()
    {
        Add("xp-pairs", [this]
        {
            MWXPTables fixture;
            for (uint8 level = 1; level <= MW_XP_MAX_LEVEL; ++level)
            {
                fixture.worlds[MW_WORLD_AZEROTH].base[level] = MWExperience::AzerothRow(level, 1.0f);
                fixture.worlds[MW_WORLD_AZEROTH].state[level] = MW_XP_ROW_BUILT;
            }
            // Hand rows (values not Ragnarok's or City of Heroes' real ones: E5/E6 build those; these only exercise the pairs)
            struct { uint8 level; double base; double job; } const midgard[] = { { 30, 500.0, 350.0 }, { 45, 1200.0, 900.0 }, { 60, 2600.0, 2000.0 } };
            for (auto const& row : midgard)
            {
                fixture.worlds[MW_WORLD_MIDGARD].base[row.level] = row.base;
                fixture.worlds[MW_WORLD_MIDGARD].job[row.level] = row.job;
                fixture.worlds[MW_WORLD_MIDGARD].state[row.level] = MW_XP_ROW_BUILT;
            }
            struct { uint8 level; double base; } const primalEarth[] = { { 30, 300.0 }, { 45, 650.0 } };
            for (auto const& row : primalEarth)
            {
                fixture.worlds[MW_WORLD_PRIMAL_EARTH].base[row.level] = row.base;
                fixture.worlds[MW_WORLD_PRIMAL_EARTH].state[row.level] = MW_XP_ROW_BUILT;
            }

            uint8 const worlds[] = { MW_WORLD_AZEROTH, MW_WORLD_NORRATH, MW_WORLD_MIDGARD, MW_WORLD_PRIMAL_EARTH };
            for (uint8 killWorld : worlds)
            {
                for (uint8 classWorld : worlds)
                {
                    bool const owned = classWorld == MW_WORLD_MIDGARD || classWorld == MW_WORLD_PRIMAL_EARTH;
                    bool const withCoH = killWorld == MW_WORLD_PRIMAL_EARTH || classWorld == MW_WORLD_PRIMAL_EARTH;
                    bool pass = true;
                    std::string detail;
                    // Review E2 N6: one award of two kills' worth (A = 2 x B_W(L), KE 2) wants 2 x 0.5 x B_G(L): the kill world's row is the divisor
                    bool passDouble = true;
                    std::string detailDouble;
                    for (uint8 level : { uint8(30), uint8(45), uint8(60) })
                    {
                        if (level == 60 && withCoH)
                            continue;
                        // One ordinary level-L kill in the kill world: A = B_W(L), KE 1; the Secondary of the class world at L (L_credit L)
                        double const amount = MWExperience::ReadRow(fixture, killWorld, level, false);
                        MWXPShareInput in;
                        in.amount = amount;
                        in.bodyBaseline = MWExperience::ReadRow(fixture, killWorld, level, false);
                        in.classBase = MWExperience::ReadRow(fixture, classWorld, level, false);
                        in.classJob = owned ? MWExperience::ReadRow(fixture, classWorld, level, true) : 0.0;
                        in.sharePct = 50.0;
                        in.ownedProgress = owned;
                        in.maxLevelsPerAward = 0.5f;
                        MWXPShareResult const one = MWExperience::ComputeShare(in);
                        double const wantBase = 0.5 * 10.0 * in.classBase;
                        double const wantJob = 0.5 * 10.0 * in.classJob;
                        bool const ok = amount > 0.0 && std::fabs(double(one.base * 10) - wantBase) <= 10.0 && std::fabs(double(one.job * 10) - wantJob) <= 10.0;
                        pass = pass && ok;
                        detail += Acore::StringFormat("{}L{}: 10 kills base {} (want {:.1f}), job {} (want {:.1f}){}", detail.empty() ? "" : "; ", uint32(level),
                            one.base * 10, wantBase, one.job * 10, wantJob, ok ? "" : " FAIL");
                        MWXPShareInput doubleIn = in;
                        doubleIn.amount = 2.0 * amount;
                        MWXPShareResult const two = MWExperience::ComputeShare(doubleIn);
                        double const wantBase2 = 2.0 * 0.5 * in.classBase;
                        double const wantJob2 = 2.0 * 0.5 * in.classJob;
                        bool const ok2 = amount > 0.0 && std::fabs(double(two.base) - wantBase2) <= 1.0 && std::fabs(double(two.job) - wantJob2) <= 1.0;
                        passDouble = passDouble && ok2;
                        detailDouble += Acore::StringFormat("{}L{}: A {:.1f} base {} (want {:.1f}), job {} (want {:.1f}){}", detailDouble.empty() ? "" : "; ",
                            uint32(level), doubleIn.amount, two.base, wantBase2, two.job, wantJob2, ok2 ? "" : " FAIL");
                        // The Primary rows (only WoW <-> EverQuest exist, D1939): 100% of one kill is the amount itself
                        if (!owned && (killWorld == MW_WORLD_AZEROTH || killWorld == MW_WORLD_NORRATH))
                        {
                            MWXPShareInput primaryIn = in;
                            primaryIn.sharePct = 100.0;
                            primaryIn.levelSpan = 0;
                            MWXPShareResult const primaryOne = MWExperience::ComputeShare(primaryIn);
                            bool const identity = double(primaryOne.base) == std::round(amount);
                            pass = pass && identity;
                            if (!identity)
                                detail += Acore::StringFormat(" primary {} (want {}) FAIL", primaryOne.base, amount);
                        }
                    }
                    Record(Acore::StringFormat("pair.{}.{}", uint32(killWorld), uint32(classWorld)), pass, Acore::StringFormat("kill world {} ({}), class "
                        "world {} ({}): {}", uint32(killWorld), MWWorlds::GetWorldName(killWorld), uint32(classWorld), MWWorlds::GetWorldName(classWorld), detail));
                    Record(Acore::StringFormat("pair.{}.{}.x2", uint32(killWorld), uint32(classWorld)), passDouble, Acore::StringFormat("kill world {}, class "
                        "world {}, one award of 2 x B_W(L): {}", uint32(killWorld), uint32(classWorld), detailDouble));
                }
            }
            return StepState::Done;
        });
    }

    // Research 37 chunk 37-E3: spec 7's further cases that are math (the stock rows at rate 1, so any deployed conf passes).  The rest are module rows
    void BuildXPCases()
    {
        Add("xp-cases", [this]
        {
            auto stock = [](double amount, uint8 bodyLevel, uint8 classLevel, uint64 levelSpan)
            {
                MWXPShareInput in;
                in.amount = amount;
                in.bodyBaseline = MWExperience::AzerothRow(bodyLevel, 1.0f);
                in.classBase = MWExperience::AzerothRow(std::min(classLevel, bodyLevel), 1.0f);
                in.sharePct = 50.0;
                in.levelSpan = levelSpan;
                in.maxLevelsPerAward = 0.5f;
                return in;
            };
            // X1: Primary 60 in Hellfire, Secondary 10 (bar 7600): ten even kills +475 (+-10)
            RecordNear("x1", double(MWExperience::ComputeShare(stock(535.0, 60, 10, 7600)).base * 10), 475.0, 10.0, "Primary 60, Secondary 10, ten kills");
            // X2: held: Primary 30, Secondary 60 (bar 290000): L_credit 30, +975 (+-10), no level
            RecordNear("x2", double(MWExperience::ComputeShare(stock(195.0, 30, 60, 290000)).base * 10), 975.0, 10.0, "Primary 30, Secondary 60 held");
            // X3: a group of two level-30s: each member's A is already half a kill (the group split), so each Secondary takes half of 97.5 a kill
            RecordNear("x3", double(MWExperience::ComputeShare(stock(97.5, 30, 30, 38800)).base * 10), 487.5, 10.0, "each member KE 0.5, ten kills");
            // X4: a quest at the server's max paid as money: the money branch's XP valued at L_b 80 (980 a kill): 9800 = KE 10; Secondary 30 (bar
            // 38800, cap 19400): 0.5 x 10 x 195 = 975
            MWXPShareResult const x4 = MWExperience::ComputeShare(stock(9800.0, 80, 30, 38800));
            Record("x4", x4.base == 975 && !x4.capped, Acore::StringFormat("credit {} capped {} (want 975, false)", x4.base, x4.capped));
            // X4 cap (S6 "half-level cap on a big quest"): 100000 at L_b 30 for a Secondary 30: capped at half its bar (19400)
            MWXPShareResult const x4cap = MWExperience::ComputeShare(stock(100000.0, 30, 30, 38800));
            Record("x4.cap", x4cap.base == 19400 && x4cap.capped, Acore::StringFormat("credit {} capped {} (want 19400, true)", x4cap.base, x4cap.capped));
            // X6: a Secondary at its top (80, where the bar may be 0): the cap uses the bar below (79: 1670800), so the credit (490 at KE 1) is never
            // capped to 0; GiveClassXP takes none of it and the whole credit is the top seam's rest (slot 1)
            MWXPShareInput x6in = stock(980.0, 80, 80, 0);
            x6in.levelSpan = 1670800;
            MWXPShareResult const x6 = MWExperience::ComputeShare(x6in);
            Record("x6", x6.base == 490 && !x6.capped, Acore::StringFormat("credit {} (want 490, uncapped on the bar below; ComputeShare only: GiveClassXP "
                "and the seam are the rig's p6 row)", x6.base));
            // X7: Primary clamped to 20 on Norrath (L_b = the play level 20; A = one level-20 kill, 145), Secondary 30: L_credit 20, ten kills 725
            RecordNear("x7", double(MWExperience::ComputeShare(stock(145.0, 20, 30, 38800)).base * 10), 725.0, 10.0, "L_b 20 (clamped), L_credit 20");
            // X11: Convert 0: 50% of the raw amount (535 -> 268)
            MWXPShareInput x11in = stock(535.0, 60, 10, 7600);
            x11in.convert = false;
            RecordNear("x11", double(MWExperience::ComputeShare(x11in).base), 268.0, 0.0, "Convert 0: 50% of the raw amount");
            // X13: rest is added by GiveXP after the entry, so A never holds it: the share of a rested kill is the share of the kill.  X1's input on
            // purpose (one kill): the argument is that A is the same, not new math
            RecordNear("x13", double(MWExperience::ComputeShare(stock(535.0, 60, 10, 7600)).base), 48.0, 0.0, "X1's input: the rested kill's A is the "
                "kill's (535)");
            Info("module rows, not math (their chunks prove them): X5 park would-be amount (37-E4), X8 mentorship veto (37-E4), X9 Ragnarok base 99 job "
                "(37-E6), X10 City of Heroes debt (37-E5), X12 pool row kept, no fill (37-E4), X14 Ragnarok GM exp and resurrection refund (37-E6)");
            return StepState::Done;
        });
    }

    // Research 37 chunk 37-E3: the entry itself on the rig character.  The gate is forced for this case only (and restored): the case passes with
    // any deployed MW.Experience.Enable.  Source QUEST with no victim (no loot-recipient guard), so nothing but the entry's own work is read
    void BuildXPAward()
    {
        AddLogin("0");
        Add("xp-award", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            MWActiveClass const secondary = player->GetSecondaryClass();
            bool const stockSecondary = secondary.IsSet() && !sMWClassMgr->IsClassProgressOwnedByWorld(secondary.cls);
            Record("pre.secondary", stockSecondary, Acore::StringFormat("Secondary ({}, {}) set {} on the stock curve (want both: the rig's Norrath 8)",
                uint32(secondary.cls.world), secondary.key, secondary.IsSet()));
            Record("pre.fit", player->DoesClassSetFitHere() && player->IsAlive(), "the set fits the place stood on and the character is alive");
            MWClassRecordRow const* record = player->GetClassRecord(secondary.cls.world, secondary.key);
            uint32 const bodyLevel = player->GetLevel();
            double const bodyBaseline = sMWExperience->GetBaseline(MW_WORLD_AZEROTH, bodyLevel);
            uint32 const amount = bodyBaseline > 0.0 ? uint32(std::llround(bodyBaseline)) : 0;
            Record("pre.baseline", record && amount > 0, Acore::StringFormat("record {}, B_W({}) {:.2f} (want a record and a row: Rate.XP.Kill > 0)",
                record ? "found" : "missing", bodyLevel, bodyBaseline));
            if (!stockSecondary || !record || !amount)
                return StepState::Done;

            uint8 const level0 = record->level;
            uint32 const xp0 = record->xp;
            uint32 const playerXP0 = player->GetUInt32Value(PLAYER_XP);
            uint8 const charLevel0 = player->GetLevel();
            bool const sharesBefore = sMWExperience->AreSharesOn();

            // 1. As deployed: with the gate shut the entry gives nothing and hands the amount back (trunk before 37-E4)
            if (!sharesBefore)
            {
                uint32 const back = player->AwardBodyExperience({ uint8(MW_WORLD_AZEROTH), bodyLevel, amount, uint8(XPSOURCE_QUEST), nullptr, true });
                record = player->GetClassRecord(secondary.cls.world, secondary.key);
                Record("dark", back == amount && record && record->level == level0 && record->xp == xp0, Acore::StringFormat("returned {} (want {}), "
                    "record level {} xp {} (want {} {}): {}", back, amount, record ? uint32(record->level) : 0, record ? record->xp : 0, uint32(level0), xp0,
                    sMWExperience->GateText()));
                // O-315 (T957/T958): with the gate shut the predicate is false and asks no hook, so a quest at the max pays gold as before
                bool const usableDark = player->HasUsableExperienceAtMax();
                Record("usable.dark", !usableDark, Acore::StringFormat("HasUsableExperienceAtMax {} (want 0: the gate is shut, {})", usableDark ? 1 : 0,
                    sMWExperience->GateText()));
            }
            else
                Info(Acore::StringFormat("the deployed gate is open ({}): the dark check is the rig's g0/g1 rows", sMWExperience->GateText()));

            // 2. The expected credit, worked as the entry works it (live tables, live config)
            std::shared_ptr<MWXPTables const> tables = sMWExperience->GetTables();
            MWXPConfig const config = sMWExperience->GetConfig();
            uint8 const classLevel = player->GetClassRealLevel(MW_CLASS_SLOT_SECONDARY);
            uint32 const creditLevel = std::min<uint32>(classLevel, bodyLevel);
            MWXPShareInput in;
            in.amount = double(amount);
            in.bodyBaseline = bodyBaseline;
            in.classBase = tables ? MWExperience::ReadRow(*tables, secondary.cls.world, creditLevel, false) : 0.0;
            in.sharePct = config.secondaryShare;
            in.convert = config.convert;
            in.maxLevelsPerAward = config.maxLevelsPerAward;
            in.levelSpan = sObjectMgr->GetXPForLevel(classLevel);
            if (!in.levelSpan && classLevel > 1)
                in.levelSpan = sObjectMgr->GetXPForLevel(uint8(classLevel - 1));
            uint64 const credit = MWExperience::ComputeShare(in).base;

            // 3. Forced on for two awards: primaryTakes true hands the amount back, false hands 0 back; the Secondary takes the credit each time
            uint32 backTakes = 0;
            uint32 backMoney = 0;
            bool usableForced = false;
            {
                MWExperience::ScopedForceForSelfTest force;
                backTakes = player->AwardBodyExperience({ uint8(MW_WORLD_AZEROTH), bodyLevel, amount, uint8(XPSOURCE_QUEST), nullptr, true });
                backMoney = player->AwardBodyExperience({ uint8(MW_WORLD_AZEROTH), bodyLevel, amount, uint8(XPSOURCE_QUEST), nullptr, false });
                usableForced = player->HasUsableExperienceAtMax();
            }
            // O-315 (T957/T958): the default.  With the gate forced on and NO module answering OnPlayerCanUseExperienceAtMax (trunk, and every
            // build before 37-E4) the predicate is false, so a quest at the max still pays gold.  37-E4 MUST change this row: mod-everquest answers
            // true for Rigcoh (a Norrath Secondary at L30, below its top), so E4 flips the want to 1 (the "usable" true path is E4's or a rig stub's)
            Record("usable.default", !usableForced, Acore::StringFormat("HasUsableExperienceAtMax {} with the gate forced on (want 0: no module answers "
                "OnPlayerCanUseExperienceAtMax before 37-E4)", usableForced ? 1 : 0));
            Record("return", backTakes == amount && backMoney == 0, Acore::StringFormat("primaryTakes: {} (want {}); money branch: {} (want 0)", backTakes,
                amount, backMoney));
            record = player->GetClassRecord(secondary.cls.world, secondary.key);
            uint32 const bar = sObjectMgr->GetXPForLevel(level0);
            bool const roomInBar = level0 < Player::GetClassMaxLevel(secondary.cls) && bar && uint64(xp0) + 2 * credit < bar;
            if (roomInBar)
                Record("credit", credit > 0 && record && record->level == level0 && uint64(record->xp) == uint64(xp0) + 2 * credit, Acore::StringFormat(
                    "record level {} xp {} (want {} {}: +2 x {} at KE {:.4f}, L_credit {})", record ? uint32(record->level) : 0, record ? record->xp : 0,
                    uint32(level0), uint64(xp0) + 2 * credit, credit, bodyBaseline > 0.0 ? double(amount) / bodyBaseline : 0.0, creditLevel));
            else
                Record("credit", credit > 0 && record && (record->level > level0 || record->xp != xp0), Acore::StringFormat("record level {} xp {} moved "
                    "from {} {} (two shares of {} cross a level or the top: only movement is checked)", record ? uint32(record->level) : 0,
                    record ? record->xp : 0, uint32(level0), xp0, credit));
            // 4. Review E2 S5, still forced: (a) PLAYER_FLAGS_NO_XP_GAIN: the entry's guard gives no share and still hands the amount back; the flag
            // is cleared again (left as found).  (b) An award whose credit is over MaxLevelsPerAward x the bar: the live cap takes exactly the cap
            {
                MWExperience::ScopedForceForSelfTest force;

                MWClassRecordRow const* before = player->GetClassRecord(secondary.cls.world, secondary.key);
                uint8 const levelA = before ? before->level : 0;
                uint32 const xpA = before ? before->xp : 0;
                bool const hadNoXP = player->HasPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
                if (!hadNoXP)
                    player->SetPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
                uint32 const backNoXP = player->AwardBodyExperience({ uint8(MW_WORLD_AZEROTH), bodyLevel, amount, uint8(XPSOURCE_QUEST), nullptr, true });
                if (!hadNoXP)
                    player->RemovePlayerFlag(PLAYER_FLAGS_NO_XP_GAIN);
                MWClassRecordRow const* after = player->GetClassRecord(secondary.cls.world, secondary.key);
                Record("noxp", backNoXP == amount && after && after->level == levelA && after->xp == xpA && player->HasPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN) == hadNoXP,
                    Acore::StringFormat("returned {} (want {}), record level {} xp {} (want {} {}: no share), flag {} after (want {})", backNoXP, amount,
                    after ? uint32(after->level) : 0, after ? after->xp : 0, uint32(levelA), xpA, player->HasPlayerFlag(PLAYER_FLAGS_NO_XP_GAIN) ? 1 : 0,
                    hadNoXP ? 1 : 0));

                // The cap, worked at the record's level now (the two awards above may have raised it)
                uint8 const levelB = player->GetClassRealLevel(MW_CLASS_SLOT_SECONDARY);
                uint32 const xpB = after ? after->xp : 0;
                MWXPShareInput capIn = in;
                capIn.classBase = tables ? MWExperience::ReadRow(*tables, secondary.cls.world, std::min<uint32>(levelB, bodyLevel), false) : 0.0;
                capIn.levelSpan = sObjectMgr->GetXPForLevel(levelB);
                uint64 const capLimit = uint64(double(capIn.levelSpan) * double(capIn.maxLevelsPerAward));
                if (levelB >= Player::GetClassMaxLevel(secondary.cls) || !capIn.levelSpan || !(capIn.maxLevelsPerAward > 0.0f) || !capLimit || !credit)
                    Info(Acore::StringFormat("cap row skipped: Secondary level {} bar {} MaxLevelsPerAward {:.2f} credit {} (needs a level below the top, a "
                        "bar and a cap)", uint32(levelB), capIn.levelSpan, capIn.maxLevelsPerAward, credit));
                else
                {
                    // Enough kills' worth that the uncapped credit is at least twice the cap (clamped to what an award can carry)
                    uint64 const times = capLimit * 2 / credit + 2;
                    uint32 const bigAmount = uint32(std::min<uint64>(uint64(amount) * times, std::numeric_limits<uint32>::max()));
                    capIn.amount = double(bigAmount);
                    MWXPShareResult const capShare = MWExperience::ComputeShare(capIn);
                    uint32 const backCap = player->AwardBodyExperience({ uint8(MW_WORLD_AZEROTH), bodyLevel, bigAmount, uint8(XPSOURCE_QUEST), nullptr, true });
                    MWClassRecordRow const* capped = player->GetClassRecord(secondary.cls.world, secondary.key);
                    bool const inBar = uint64(xpB) + capShare.base < capIn.levelSpan;
                    bool const moved = capped && (inBar ? (capped->level == levelB && uint64(capped->xp) == uint64(xpB) + capShare.base)
                        : (capped->level == levelB + 1));
                    Record("cap", capShare.capped && capShare.base == capLimit && backCap == bigAmount && moved, Acore::StringFormat("amount {} : credit {} "
                        "capped {} (want {} = {:.2f} x bar {}, true); returned {} (want {}); record level {} xp {} ({})", bigAmount, capShare.base,
                        capShare.capped, capLimit, capIn.maxLevelsPerAward, capIn.levelSpan, backCap, bigAmount, capped ? uint32(capped->level) : 0,
                        capped ? capped->xp : 0, inBar ? Acore::StringFormat("want {} {}", uint32(levelB), uint64(xpB) + capShare.base)
                        : Acore::StringFormat("want level {}: the capped credit crosses one level", uint32(levelB) + 1)));
                }
            }
            Record("primary", player->GetUInt32Value(PLAYER_XP) == playerXP0 && player->GetLevel() == charLevel0, Acore::StringFormat("PLAYER_XP {} level {} "
                "(want {} {}: the entry never pays the Primary)", player->GetUInt32Value(PLAYER_XP), uint32(player->GetLevel()), playerXP0, uint32(charLevel0)));
            Record("gate.restored", sMWExperience->AreSharesOn() == sharesBefore, Acore::StringFormat("after the case: {}", sMWExperience->GateText()));
            return StepState::Done;
        });
        AddLogout("0");
    }

    // Login and relog round trip
    void BuildRelog()
    {
        // A warm-up login first: the first save after a restore drops rows the server never saves (Aura::CanBeSaved: the fixture holds one),
        // as the rig's own readings always come after its login
        AddLogin("0");
        AddLogout("0");
        AddCaptureDb("R0");
        AddLogin("1");
        AddCaptureMem("M1");
        AddCompare("loaded", "R0", "M1", { "chr", "money", "rec", "classes" }, "the class set as loaded is the rows'");
        AddLogout("1");
        AddCaptureDb("R1");
        AddCompare("roundtrip1", "R0", "R1");
        AddLogin("2");
        AddCaptureMem("M2");
        AddCompare("memory", "M1", "M2");
        AddLogout("2");
        AddCaptureDb("R2");
        AddCompare("roundtrip2", "R1", "R2");
        AddCheckItems("items");
    }

    // c1's shape (merge2\new-c1.out): every expected value is that file's
    void BuildAttr()
    {
        AddLogin("1");
        AddGm(".mwclass attributes 1 4 1 {N}");
        AddWaitSwitch();
        AddExpectMem("A1.rec", "rec", "1|4|1|0|1|5|8", "new-c1.out:34-35, C1: set at once");
        AddGm(".mwclass attributes 2 4 1 {N}");
        AddWaitSwitch();
        AddExpectMem("A2.rec", "rec", "2|4|1|5|3|5|8", "new-c1.out:50,85, C2: the Warrior closes, Paladin");
        AddSave("A2");
        AddExpectDb("A2.dbrec", "rec", "2|4|1|5|3|5|8", "new-c1.out:85");
        AddExpectDb("A2.classes", "classes", RigClasses0, "new-c1.out:85");
        AddCheckMails("A2.mail", 1, 4, "the closed Azeroth Warrior's equipment, as new-c1.out:94; the rig's c1 seed s86_setup also mailed a Norrath Warrior's 2 items (:95)");
        AddCheckItems("A2.items");
        AddLogout("1");
        AddCaptureDb("A3");
        AddLogin("2");
        AddExpectMem("A3.rec", "rec", "2|4|1|5|3|5|8", "new-c1.out:85, kept by the relog");
        AddCaptureMem("A3m");
        AddCompare("A3.loaded", "A3", "A3m", { "chr", "money", "rec" }, "the relog loads what was saved");
        AddExpectMem("A3.classes", "classes", RigClassesAttr, "saved (A2.classes) + exactly R1's placement record 1,4015");
        AddGm(".mwclass attributes 1 4 1 {N}");
        AddWaitSwitch();
        AddExpectMem("A4.rec", "rec", "1|4|1|5|3|5|8", "new-c1.out:144-145, C4: set at once");
        AddLogout("2");
        AddExpectDb("A4.dbrec", "rec", "1|4|1|5|3|5|8", "new-c1.out:180");
        AddExpectDb("A4.classes", "classes", RigClassesAttr, "new-c1.out:180 + R1's placement record (R1-REPORT.md)");
        AddCheckMails("A4.mail", 1, 4, "still only A2's mail: C4 is set at once, nothing closes");
        AddCheckItems("A4.items");
    }

    // c3's D3 and D4 (merge2\new-c3.out:88-133)
    void BuildAlign()
    {
        AddLogin("1");
        AddGm(".mwclass attributes 1 4 1 {N}");
        AddWaitSwitch();
        AddExpectMem("L1.rec", "rec", "1|4|1|0|1|5|8", "new-c3.out:88-90: set at once");
        AddGm(".mwclass alignment 3 {N}");
        AddWaitSwitch();
        AddExpectMem("L2.rec", "rec", "1|4|3|0|1|255|0", "new-c3.out:91-96: the Secondary Bard closes and is dropped, its equipment mailed");
        AddSave("L2");
        AddExpectDb("L2.dbrec", "rec", "1|4|3|0|1|255|0", "new-c3.out:91-93");
        AddExpectDb("L2.classes", "classes", RigClasses0, "the records stay");
        AddCheckMails("L2.mail", 1, 1, "the closed Bard's worn item; the rig's c3 (new-c3.out:95-96, 102) mailed 7, its 6 put items with it (\"equipment and bags\")");
        AddCheckItems("L2.items");
        AddLogout("1");
        AddCaptureDb("L3");
        AddLogin("2");
        AddCaptureMem("L3m");
        AddCompare("L3.loaded", "L3", "L3m", { "chr", "money", "rec" }, "new-c3.out d3r: the relog loads what was saved");
        AddExpectMem("L3.classes", "classes", RigClassesAlign, "saved (L2.classes) + exactly R1's placement record 1,4008");
        AddGm(".mwclass alignment 1 {N}");
        AddWaitSwitch();
        AddExpectMem("L4.rec", "rec", "1|4|1|0|1|255|0", "new-c3.out:130-132: set at once, no Secondary");
        AddGm(".mwclass secondary EQ_BARD {N}");
        AddWaitSwitch();
        AddExpectMem("L5.rec", "rec", "1|4|1|0|1|5|8", "new-c3.out:133-135: the Bard taken back");
        AddLogout("2");
        AddExpectDb("L5.dbrec", "rec", "1|4|1|0|1|5|8", "new-c3.out:133-135");
        AddExpectDb("L5.classes", "classes", RigClassesAlign, "the records stay, with R1's placement record");
        AddCheckItems("L5.items");
    }

    // The readings t3a.sh takes (pc, recs, the class rows, rowsdig)
    static std::vector<std::string> T3aLabels()
    {
        return { "chr", "rec", "classrows", "talent", "pick", "learned", "action", "skillvalue", "worn", "spell", "aura", "mail", "mci" };
    }

    // t3a (s1010\t3a.sh, s1010\t3a.out): the switch's transaction 2 meets a planted mw_character_class_build row and does not commit
    void BuildFail()
    {
        // The warm-up login, as BuildRelog's
        AddLogin("0");
        AddLogout("0");
        AddLogin("1");
        AddBarrier("F0");
        AddExpectDb("F0.chr", "chr", "class 1 level 30 xp 0 map 839", "t3a.out F0");
        AddExpectDb("F0.classrows", "classrows", RigClassRows0, "t3a.out F0");
        AddCaptureDb("F0");
        Add("plant", [this]
        {
            // M6.4: the character's guid from the allow list, never a literal
            CharacterDatabase.DirectExecute(Acore::StringFormat("INSERT INTO mw_character_class_build (guid, world, class_key, under_world, under_key, talent_version, "
                "glyph_version) VALUES ({}, 0, 1, 5, 8, 1, 1)", _target.guid));
            if (QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_class_build WHERE guid = {} AND world = 0 AND class_key = 1 AND under_world = 5 "
                "AND under_key = 8", _target.guid)) != "1")
            {
                _failDetail = "the planted row is not there";
                return StepState::Fail;
            }
            return StepState::Done;
        });
        AddGm(".mwclass set EQ_BARD WARRIOR {N}");
        AddWaitSwitch();
        AddExpectMem("F1.rec", "rec", "0|0|0|0|1|5|8", "t3a.out F1: the switch did not commit (1062 on mw_character_class_build)");
        Add("unplant", [this]
        {
            CharacterDatabase.DirectExecute(Acore::StringFormat("DELETE FROM mw_character_class_build WHERE guid = {} AND world = 0 AND class_key = 1 AND "
                "under_world = 5 AND under_key = 8", _target.guid));
            return StepState::Done;
        });
        AddBarrier("F1");
        AddCaptureDb("F1");
        AddCompare("F1.all", "F0", "F1", {}, "every reading, wider than t3a");
        AddCompare("F1.unchanged", "F0", "F1", T3aLabels(), "t3a.out F1: every row digest as at F0; its 'class digests: 2 differing lines' are the two header lines");
        AddLogout("1");
        AddLogin("2");
        AddCaptureDb("F1r");
        AddCompare("F1r.unchanged", "F0", "F1r", T3aLabels(), "t3a.out F1r");
        AddCompare("F1r.all", "F0", "F1r", {}, "every reading, wider than t3a");
        AddGm(".mwclass set EQ_BARD WARRIOR {N}");
        AddWaitSwitch();
        AddExpectMem("F2.rec", "rec", "0|0|0|5|8|0|1", "t3a.out F2: Bard and Warrior");
        AddSave("F2");
        AddExpectDb("F2.chr", "chr", "class 4 level 30 xp 0 map 839", "t3a.out F2");
        AddExpectDb("F2.dbrec", "rec", "0|0|0|5|8|0|1", "t3a.out F2");
        AddExpectDb("F2.classrows", "classrows", RigClassRows0, "t3a.out F2");
        AddLogout("2");
        AddLogin("3");
        AddExpectMem("F2r.rec", "rec", "0|0|0|5|8|0|1", "t3a.out F2r");
        AddGm(".mwclass set WARRIOR EQ_BARD {N}");
        AddWaitSwitch();
        AddExpectMem("F3.rec", "rec", "0|0|0|0|1|5|8", "t3a.out F3");
        AddLogout("3");
        AddExpectDb("F3.chr", "chr", "class 1 level 30 xp 0 map 839", "t3a.out F3");
        AddExpectDb("F3.dbrec", "rec", "0|0|0|0|1|5|8", "t3a.out F3");
        AddExpectDb("F3.classrows", "classrows", RigClassRows0, "t3a.out F3");
        AddCheckItems("F3.items");
    }

    // The counts of one entry as .mwinv count prints them (s92a\coord\c4.out)
    std::string CountText(Player* player, uint32 entry) const
    {
        uint32 perInventory[4] = {};
        player->ForEachCarriedItem(0x0F, [&perInventory, entry](Item* item, uint8 inventory)
        {
            if (item->GetEntry() == entry && inventory < 4)
                perInventory[inventory] += item->GetCount();
        });
        return Acore::StringFormat("GetItemCount {}; Shared {}, Primary's {}, Secondary's {}, Bonus's {}", player->GetItemCount(entry), perInventory[0],
            perInventory[1], perInventory[2], perInventory[3]);
    }

    void AddExpectCount(std::string const& check, std::string const& want, std::string const& source)
    {
        Add("expect " + check, [this, check, want, source]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            std::string const got = CountText(player, C4Entry);
            Record(check, got == want, got == want ? Acore::StringFormat("{} ({})", got, source) : Acore::StringFormat("want {} got {} ({})", want, got, source));
            return StepState::Done;
        });
    }

    // The Bard's rows of the entry (s91\lib91.sh mrows, without the item guid)
    void AddExpectBardRows(std::string const& check, std::string const& want, std::string const& source)
    {
        Add("expect " + check, [this, check, want, source]
        {
            std::string const got = QueryValue(Acore::StringFormat("SELECT GROUP_CONCAT(CONCAT(m.world, ',', m.class_key, ' bag ', m.bag, ' slot ', m.slot, ': ', "
                "IFNULL(ii.itemEntry, 'NONE')) ORDER BY m.world, m.class_key, m.bag, m.slot SEPARATOR ' | ') FROM mw_character_inventory m LEFT JOIN item_instance ii "
                "ON ii.guid = m.item WHERE m.guid = {} AND ii.itemEntry = {}", _target.guid, C4Entry));
            Record(check, got == want, got == want ? Acore::StringFormat("{} ({})", got, source) : Acore::StringFormat("want {} got {} ({})", want, got, source));
            return StepState::Done;
        });
    }

    // c4's server half (s92a\coord\c4.sh): the client's GetItemCount stays on the rig
    void BuildC4()
    {
        AddLogin("1");
        Add("D0", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            uint32 perInventory[4] = {};
            player->ForEachCarriedItem(0x0F, [&perInventory](Item* item, uint8 inventory)
            {
                if (item->GetEntry() == C4Entry && inventory < 4)
                    perInventory[inventory] += item->GetCount();
            });
            uint32 const total = perInventory[0] + perInventory[1] + perInventory[2] + perInventory[3];
            if (total > 1 || total != perInventory[0])
            {
                _failDetail = Acore::StringFormat("precondition: {} copies of {} (c4 needs at most one, in the Shared inventory): {}", total, C4Entry, CountText(player, C4Entry));
                return StepState::Fail;
            }
            if (total == 0)
            {
                // fixture_post_s85c had one in the backpack (c4.out:10); this fixture has none, so one is added first (the restore takes it back)
                if (!player->AddItem(C4Entry, 1))
                {
                    _failDetail = "the first copy could not be added";
                    return StepState::Fail;
                }
                Info(Acore::StringFormat("no {} at the start: one added, as fixture_post_s85c has it (c4.out:10)", C4Entry));
            }
            Record("D0.count", CountText(player, C4Entry) == "GetItemCount 1; Shared 1, Primary's 0, Secondary's 0, Bonus's 0",
                CountText(player, C4Entry) + " (c4.out:10)");
            return StepState::Done;
        });
        Add("put", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            Item* item = player->GetItemByEntry(C4Entry);
            if (!item)
            {
                _failDetail = "no copy to put";
                return StepState::Fail;
            }
            std::vector<std::string> lines;
            if (!RunGm(Acore::StringFormat(".mwinv put {} {} 2 {}", uint32(item->GetBagSlot()), uint32(item->GetSlot()), _target.name), lines))
            {
                _failDetail = lines.empty() ? std::string("refused") : lines.front();
                return StepState::Fail;
            }
            return StepState::Done;
        });
        Add("add2", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            if (!player->AddItem(C4Entry, 2))           // what .additem 110451 2 stores
            {
                _failDetail = "AddItem refused";
                return StepState::Fail;
            }
            return StepState::Done;
        });
        AddExpectCount("D1.count", "GetItemCount 3; Shared 2, Primary's 0, Secondary's 1, Bonus's 0", "c4.out:17");
        AddSave("D1");
        AddExpectBardRows("D1.mrows", "5,8 bag 0 slot 23: 110451", "c4.out:18");
        Add("destroy2", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            player->DestroyItemCount(C4Entry, 2, true, false);           // what .additem 110451 -2 calls
            return StepState::Done;
        });
        AddExpectCount("D2.count", "GetItemCount 1; Shared 0, Primary's 0, Secondary's 1, Bonus's 0", "c4.out:27");
        AddSave("D2");
        AddExpectBardRows("D2.mrows", "5,8 bag 0 slot 23: 110451", "c4.out:28");
        AddLogout("1");
        AddLogin("2");
        AddExpectCount("D3.count", "GetItemCount 1; Shared 0, Primary's 0, Secondary's 1, Bonus's 0", "c4.out:38");
        AddGm(".mwclass secondary none {N}");
        AddWaitSwitch();
        AddExpectCount("D3none.count", "GetItemCount 0; Shared 0, Primary's 0, Secondary's 0, Bonus's 0", "c4.out:43");
        AddBarrier("D3none");
        AddExpectBardRows("D3none.mrows", "5,8 bag 0 slot 23: 110451", "c4.out:44: the Bard's inventory is rows only");
        AddGm(".mwclass secondary EQ_BARD {N}");
        AddWaitSwitch();
        AddExpectCount("D3back.count", "GetItemCount 1; Shared 0, Primary's 0, Secondary's 1, Bonus's 0", "c4.out:48");
        AddLogout("2");
        AddExpectBardRows("D3back.mrows", "5,8 bag 0 slot 23: 110451", "c4.out:49");
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Chunk W2a: case w2 (scratch\sW2 PLAN.md section 7.1 steps S0, S1, S11, S12; DESIGN-CHECK.md S8).  The rig's start (fixture_post_merge2): Shared
    // selected, Primary Azeroth Warrior (inventory 1), Secondary Norrath Bard (inventory 2), records of Norrath 3, 4 and 7 not seated, no class inventory
    // rows.  Every item it makes is the character's, so the case restore takes it back (item_instance by owner, mw_character_inventory, character_inventory)
    // ------------------------------------------------------------------------------------------------------------------------------------------
    struct W2State
    {
        uint32 norrathItem = 0;
        uint32 norrathBag = 0;
        uint32 azerothItem = 0;
        uint8 bardBagPlace = MW_CARRIED_BAG_PLACES;         // the held bag place S1 used
        uint8 sharedBagPlace = MW_CARRIED_BAG_PLACES;       // the stock bag place S1 used (design check M1's selected branch), COUNT: none was free
        ObjectGuid::LowType heldItem = 0;
        uint8 heldItemSlot = 0;                             // its place in the Bard's holder
        ObjectGuid::LowType heldBag = 0;
        ObjectGuid::LowType sharedItem = 0;
        ObjectGuid::LowType sharedBag = 0;
        std::vector<ObjectGuid::LowType> planted;           // S11: bag, two items in it, one backpack item
    };
    W2State _w2;

    static MWClassId W2Warrior() { return MWClassId(MW_WORLD_AZEROTH, 1); }
    static MWClassId W2Bard() { return MWClassId(MW_WORLD_NORRATH, 8); }
    static MWClassId W2Norrath7() { return MWClassId(MW_WORLD_NORRATH, 7); }

    // A template with nothing that could refuse a plain store (no limit, duration, quest, loot or lock)
    static bool W2PlainTemplate(ItemTemplate const& proto)
    {
        return proto.MaxCount <= 0 && proto.ItemLimitCategory == 0 && proto.Duration == 0 && proto.StartQuest == 0 && proto.Bonding != BIND_QUEST_ITEM &&
            !proto.HasFlag(ITEM_FLAG_HAS_LOOT) && proto.LockID == 0 && proto.Stackable != 0 && proto.ItemSet == 0;
    }

    // The lowest entry that passes (the same entry on every start of the same world database)
    static uint32 W2PickEntry(std::function<bool(ItemTemplate const&)> const& test)
    {
        uint32 best = 0;
        for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
            if ((best == 0 || entry < best) && test(proto))
                best = entry;
        return best;
    }

    static std::string W2TemplateText(uint32 entry)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto)
            return Acore::StringFormat("{} (no template)", entry);
        return Acore::StringFormat("{} \"{}\" (world {}, class {}, InventoryType {}, ContainerSlots {}, bonding {})", entry, proto->Name1, uint32(proto->World),
            proto->Class, proto->InventoryType, proto->ContainerSlots, proto->Bonding);
    }

    // The carried inventory (0-3) an item of the character is in, by guid; 255: none
    static uint8 W2InventoryOf(Player* player, ObjectGuid::LowType itemGuid, Item** found = nullptr)
    {
        uint8 where = 255;
        player->ForEachCarriedItem(0x0F, [&](Item* item, uint8 inventory)
        {
            if (item->GetGUID().GetCounter() == itemGuid)
            {
                where = inventory;
                if (found)
                    *found = item;
            }
        });
        return where;
    }

    // One W2.3 call with its result in the run file
    InventoryResult W2Store(Player* player, uint8 inventory, uint32 entry, uint32 count, int8 bagPlace, Item** stored, std::string& refusal)
    {
        refusal.clear();
        InventoryResult const result = player->StoreNewItemInCarriedInventory(inventory, entry, count, bagPlace, stored, &refusal);
        Detail(Acore::StringFormat("MWST {} {} W2.3 store inventory {} entry {} x{} bag place {}: result {}{}{}", _runId, _caseName, uint32(inventory), entry, count,
            int32(bagPlace), uint32(result), refusal.empty() ? "" : ": ", refusal));
        return result;
    }

    template<class F> void AddW2Step(std::string const& label, F&& body)
    {
        Add(label, [this, body]() mutable
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            return body(player);
        });
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    // Chunk W2b: the adoption's steps (PLAN.md section 7.1 S2-S10 with DESIGN-CHECK.md M5, M6, M7, S7, S8b; departures in HANDOFF-W2b.md section 2)
    // ------------------------------------------------------------------------------------------------------------------------------------------
    struct W2bState
    {
        uint32 plainItem = 0;                               // S6: a Norrath item that does not stack (one place each)
        std::vector<ObjectGuid::LowType> s2;                // S2's three rows on Norrath 7: bag at bag place 0, an item in it, an item at backpack place 0
        std::map<ObjectGuid::LowType, uint8> adopted;       // every LOADED item placed (not mailed): its inventory, read again after the relog
        uint8 s5BagPlace = MW_CARRIED_BAG_PLACES;
        uint32 s6Mail = 0;
        std::vector<ObjectGuid::LowType> s6Mailed;
        std::vector<ObjectGuid::LowType> carry;             // from a step to its read after the save (S8, S8b)
        ObjectGuid::LowType m4Bag = 0;                      // S9b: the pre-existing held bag marked CHANGED, its text, the item adopted into it
        std::string m4Text;
        ObjectGuid::LowType m4Item = 0;
        uint8 m4Slot = 0;
    };
    W2bState _w2b;

    // New items in item_instance, the character's, in no place (the shape of a module's source rows): written and waited for, the objects deleted
    bool W2bMake(Player* player, std::vector<uint32> const& entries, std::vector<ObjectGuid::LowType>& guids)
    {
        guids.clear();
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        for (uint32 entry : entries)
        {
            Item* item = sObjectMgr->GetItemTemplate(entry) ? Item::CreateItem(entry, 1, player) : nullptr;
            if (!item)
                return false;
            item->SaveToDB(trans);
            guids.push_back(item->GetGUID().GetCounter());
            delete item;
        }
        bool const done = CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
        Detail(Acore::StringFormat("MWST {} {} W2b made {} source items: {}", _runId, _caseName, uint32(guids.size()), done ? JoinLow(guids) : std::string("the commit FAILED")));
        return done;
    }

    // The item_instance rows of refused lists deleted again, read back (true: none is left)
    bool W2bUnmake(std::vector<ObjectGuid::LowType> const& guids)
    {
        if (guids.empty())
            return true;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        trans->Append(Acore::StringFormat("DELETE FROM item_instance WHERE owner_guid = {} AND guid IN ({})", _target.guid, JoinLow(guids)));
        CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
        return QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE guid IN ({})", JoinLow(guids))) == "0";
    }

    static std::string JoinLow(std::vector<ObjectGuid::LowType> const& guids)
    {
        std::string text;
        for (ObjectGuid::LowType guid : guids)
            text += (text.empty() ? "" : ", ") + std::to_string(guid);
        return text.empty() ? std::string("0") : text;
    }

    // The database rows an adoption may write: the class inventory rows, the stock rows, the mails and their items (the character's)
    std::string W2bDbDigest()
    {
        return QueryValue(Acore::StringFormat("SELECT CONCAT((SELECT COUNT(*) FROM mw_character_inventory WHERE guid = {0}), '/', (SELECT IFNULL(SUM(CRC32(CONCAT(item, '.', world, "
            "'.', class_key, '.', bag, '.', slot))), 0) FROM mw_character_inventory WHERE guid = {0}), '/', (SELECT IFNULL(SUM(CRC32(CONCAT(item, '.', bag, '.', slot))), 0) "
            "FROM character_inventory WHERE guid = {0}), '/', (SELECT COUNT(*) FROM mail WHERE receiver = {0}), '/', (SELECT COUNT(*) FROM mail_items WHERE receiver = {0}))",
            _target.guid));
    }

    // Every carried item in memory (guid, inventory, place, count, state) and the mails in memory
    static std::string W2bMemDigest(Player* player)
    {
        std::set<std::string> items;
        player->ForEachCarriedItem(0x0F, [&](Item* item, uint8 inventory)
        {
            items.insert(Acore::StringFormat("{}:{}:{}:{}:{}:{}", item->GetGUID().GetCounter(), uint32(inventory), uint32(item->GetBagSlot()), uint32(item->GetSlot()),
                item->GetCount(), uint32(item->GetState())));
        });
        std::string text = Acore::StringFormat("{} items, {} mails:", uint32(items.size()), player->GetMailSize());
        for (std::string const& item : items)
            text += " " + item;
        return text;
    }

    static std::string W2bPlacedText(std::vector<MWClassInventoryAdoptPlaced> const& placed)
    {
        static char const* const names[] = { "HOME", "MOVED", "MAILED" };
        std::string text;
        for (MWClassInventoryAdoptPlaced const& p : placed)
            text += Acore::StringFormat("{}{} {} {}/{}", text.empty() ? "" : "; ", p.itemGuid, names[std::min<uint32>(p.outcome, 2)], p.bagGuid, uint32(p.slot));
        return text.empty() ? std::string("none") : text;
    }

    struct W2bRun
    {
        bool prepared = false;
        bool committed = false;
        MWClassInventoryAdoptRefusal refusal = MW_ADOPT_OK;
        MWClassInventoryAdoptMode mode = MW_ADOPT_MODE_NONE;
        std::string text;
        std::vector<MWClassInventoryAdoptPlaced> placed;
        std::vector<uint32> mailIds;
    };

    // One adoption in the caller's shape (PLAN.md section 3.4): Prepare; a transaction with the row lock first, Append, committed and waited for; Finish
    // only on true, else the plan dropped.  beforeAppend runs between Prepare and the transaction (S7's plant)
    W2bRun W2bAdopt(Player* player, MWClassId cls, std::vector<MWClassInventoryAdoptItem> const& list, std::function<void()> const& beforeAppend = nullptr)
    {
        static char const* const refusals[] = { "OK", "WAIT", "UNSAVED", "ERROR" };
        static char const* const modes[] = { "NONE", "LOADED", "ROWS" };
        W2bRun run;
        MWClassInventoryAdoptPlan plan;
        run.prepared = player->PrepareAdoptClassInventoryItems(cls, list, plan, &run.text);
        run.refusal = plan.refusal;
        run.mode = plan.mode;
        run.placed = plan.placed;
        run.mailIds = plan.mailIds;
        if (run.prepared)
        {
            if (beforeAppend)
                beforeAppend();
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            player->AppendCarriedRowLock(trans);
            player->AppendAdoptClassInventoryItems(plan, trans);
            run.committed = CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
            if (run.committed)
                player->FinishAdoptClassInventoryItems(plan);
            else
                plan.Clear();
        }
        Detail(Acore::StringFormat("MWST {} {} W2b adopt class ({}, {}) {} items: Prepare {} {} mode {}{}{}; commit {}; placed: {}; mails {}", _runId, _caseName,
            uint32(cls.world), uint32(cls.id), uint32(list.size()), run.prepared ? "true" : "false", refusals[std::min<uint32>(run.refusal, 3)],
            modes[std::min<uint32>(run.mode, 2)], run.text.empty() ? "" : ": ", run.text, run.prepared ? (run.committed ? "true" : "FALSE") : "-",
            W2bPlacedText(run.placed), uint32(run.mailIds.size())));
        return run;
    }

    static MWClassInventoryAdoptItem W2bItem(ObjectGuid::LowType guid, ObjectGuid::LowType bagGuid, uint8 slot)
    {
        MWClassInventoryAdoptItem item;
        item.itemGuid = guid;
        item.bagGuid = bagGuid;
        item.slot = slot;
        return item;
    }

    // The free places of a held inventory's holder (its backpack), as mw_character_inventory slots 23-38: no item, not reserved
    static std::vector<uint8> W2bFreeBackpack(Player* player, uint8 inventory)
    {
        std::vector<uint8> free;
        for (uint8 k = 0; k < MW_CARRIED_HOLDER_SIZE; ++k)
        {
            uint8 const slot = uint8(INVENTORY_SLOT_ITEM_START + k);
            bool const occupied = player->GetSelectedCarriedInventory() == inventory ? player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) != nullptr :
                player->GetItemByPos(Player::GetCarriedHolderAddress(inventory), k) != nullptr;
            if (!occupied && !player->IsCarriedPlaceReserved(inventory, 0, slot))
                free.push_back(slot);
        }
        return free;
    }

    static std::string W2bBreaches(Player* player)
    {
        std::vector<std::string> breaches;
        player->CheckCarriedInventoryInvariant(breaches);
        std::string text;
        for (std::string const& breach : breaches)
            text += (text.empty() ? "" : "; ") + breach;
        return text;
    }

    // The mw_character_inventory place of each item, "guid@bag:slot" (none: no row)
    std::string W2bRows(std::vector<ObjectGuid::LowType> const& guids)
    {
        return QueryValue(Acore::StringFormat("SELECT GROUP_CONCAT(CONCAT(item, '@', world, ',', class_key, ':', bag, ':', slot) ORDER BY item SEPARATOR ' ') FROM "
            "mw_character_inventory WHERE guid = {} AND item IN ({})", _target.guid, JoinLow(guids)));
    }

    // SelectCarriedInventory, waiting out its one-second rule
    void AddW2bSelect(std::string const& label, uint8 inventory)
    {
        AddW2Step(label, [this, label, inventory](Player* player)
        {
            std::string refusal;
            if (player->SelectCarriedInventory(inventory, &refusal))
            {
                Info(Acore::StringFormat("{}: inventory {} selected", label, uint32(inventory)));
                return StepState::Done;
            }
            if (refusal.find("second") != std::string::npos)
                return StepState::Wait;
            _failDetail = Acore::StringFormat("SelectCarriedInventory({}) refused: {}", uint32(inventory), refusal);
            return StepState::Fail;
        });
    }

    // MW-DEV A1a (astral; PLAN.md section 4, A1a): the spawn safety on Elwynn's twin (map 10000), headless.  Review M1: no real world spawn is
    // saved, deleted or marked.  The guards, the exclusion writer and the respawn key are exercised on a scratch spawn the case makes in memory
    // only (a new spawn id, a copy of a shared Goldshire creature's data on map 0, in no grid cell, so no map loads it on its own).  The pass
    // path writes no creature row; every row it does write (the scratch guid's exclusion and respawn rows) and any row a regressed guard would
    // write are removed by astral.cleanup, a Cleanup step that every failure and abort path of the case also runs.  The twin Map lives until
    // the server stops (frround's trap)
    struct AstralState
    {
        uint32 sharedSpawn = 0;                 // a shared creature the twin loaded: its entry and place are copied, nothing of it is written
        uint32 scratchSpawn = 0;                // the case's own spawn id (0 until made); astral.cleanup removes everything keyed by it
        bool cleanupQueued = false;
        bool planeOpened = false;               // MW-DEV A1b: the case opened world 0's astral plane; astral.cleanup closes it on every path
    };
    AstralState _astral;
    std::optional<TransactionCallback> _worldBarrier;   // a world database barrier (StepBarrier orders the characters database only)

    static constexpr uint32 AstralTwinMap = MAP_EASTERN_KINGDOMS + MAP_ASTRAL_ID_OFFSET;
    static constexpr uint32 AstralCleanupWaitMs = 10000;

    // Every world statement queued before it has run (the world pool has one async worker: WorldDatabase.WorkerThreads = 1)
    StepState StepWorldBarrier()
    {
        if (!_worldBarrier)
        {
            WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
            trans->Append("DO 0");              // an empty transaction is never executed
            _worldBarrier.emplace(WorldDatabase.AsyncCommitTransaction(trans));
            return StepState::Wait;
        }
        if (_worldBarrier->m_future.valid())
        {
            if (_worldBarrier->m_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return StepState::Wait;
            if (!_worldBarrier->m_future.get())
            {
                _worldBarrier.reset();
                _failDetail = "the world barrier's transaction did not commit";
                return StepState::Fail;
            }
        }
        _worldBarrier.reset();
        return StepState::Done;
    }

    void AddWorldBarrier(std::string const& tag)
    {
        Add(tag + ".wbarrier", [this] { return StepWorldBarrier(); }, 20000);
    }

    std::string AstralScratchRows(char const* table, char const* where)
    {
        return QueryWorldCount(Acore::StringFormat("SELECT COUNT(*) FROM `{}` WHERE {} = {}", table, where, _astral.scratchSpawn));
    }

    void AddAstralTravel(std::string const& tag, uint32 mapId)
    {
        Add("astral." + tag, [this, mapId]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            // MW-DEV A1b: EXACT (the way back to 0 from the twin would otherwise keep the plane: the resolver)
            bool const ok = player->TeleportTo(mapId, -9449.0f, 64.0f, 56.5f, 0.0f, TELE_TO_EXACT_MAP);
            Record("astral." + std::to_string(mapId) + ".teleport", ok, ok ? "TeleportTo accepted (headless)" : "TeleportTo refused");
            return ok ? StepState::Done : StepState::Fail;
        });
        Add("astral." + tag + ".wait", [this, mapId]
        {
            Player* player = GetPlayer();
            if (!player || !player->IsInWorld() || player->IsBeingTeleported() || player->GetMapId() != mapId)
                return StepState::Wait;
            Record("astral." + std::to_string(mapId) + ".arrived", true, Acore::StringFormat("on map {} ({} {} {})", player->GetMapId(), player->GetPositionX(),
                player->GetPositionY(), player->GetPositionZ()));
            return StepState::Done;
        }, 30000);
    }

    // The scratch spawn loaded on the twin as a copy no map holds (LoadFromDB: not added to the map); nullptr when the load is refused
    Creature* AstralLoadScratchCopy(Map* map)
    {
        Creature* copy = new Creature();
        if (!copy->LoadFromDB(_astral.scratchSpawn, map, true))
        {
            delete copy;
            return nullptr;
        }
        return copy;
    }

    static void AstralDropCopy(Creature* copy)
    {
        copy->CleanupsBeforeDelete();
        delete copy;
    }

    void BuildAstralSpawn()
    {
        // D1: the twin rows and the data id (no Map needed)
        Add("astral.data", [this]
        {
            _astral = AstralState();
            _worldBarrier.reset();
            MapEntry const* twin = sMapStore.LookupEntry(AstralTwinMap);
            MapEntry const* physical = sMapStore.LookupEntry(MAP_EASTERN_KINGDOMS);
            bool const rowOk = twin && physical && twin->MapID == AstralTwinMap && twin->map_type == physical->map_type
                && std::string(twin->name[0] ? twin->name[0] : "").find(" (Astral)") != std::string::npos;
            Record("astral.data.row", rowOk, rowOk ? Acore::StringFormat("Map.dbc {}: {}", AstralTwinMap, twin->name[0]) : "no twin row (or not a copy)");
            bool const idsOk = MapWorlds::GetDataMapId(AstralTwinMap) == MAP_EASTERN_KINGDOMS && MapWorlds::GetPlaneOfMap(AstralTwinMap) == MAP_PLANE_ASTRAL
                && MapWorlds::GetMapOfPlane(MAP_EASTERN_KINGDOMS, MAP_PLANE_ASTRAL) == AstralTwinMap && MapWorlds::GetWorldOfMap(AstralTwinMap) == MapWorlds::GetWorldOfMap(MAP_EASTERN_KINGDOMS)
                && !MapWorlds::IsPlaneOpen(MapWorlds::GetWorldOfMap(AstralTwinMap), MAP_PLANE_ASTRAL);
            Record("astral.data.ids", idsOk, "data id 0, plane 1, twin of 0 is 10000, same world, plane closed");
            // Review nit 7: a physical map that HAS a regular MapDifficulty row, so the check cannot pass on two nullptrs. Map 0 has one in
            // 3.3.5's MapDifficulty.dbc (row 1) and is the twin actually made (10000); else the first physical map with a row. a1/r1: map 0 was
            // found but 0 doubled as "none found", so both lookups were skipped; found is its own flag now
            bool diffFound = GetMapDifficultyData(MAP_EASTERN_KINGDOMS, REGULAR_DIFFICULTY) != nullptr;
            uint32 diffMap = MAP_EASTERN_KINGDOMS;
            for (uint32 i = 0; !diffFound && i < MAP_ASTRAL_ID_OFFSET && i < sMapStore.GetNumRows(); ++i)
            {
                if (sMapStore.LookupEntry(i) && GetMapDifficultyData(i, REGULAR_DIFFICULTY))
                {
                    diffMap = i;
                    diffFound = true;
                }
            }
            uint32 const diffTwin = MapWorlds::GetMapOfPlane(diffMap, MAP_PLANE_ASTRAL);
            MapDifficulty const* physicalDiff = diffFound ? GetMapDifficultyData(diffMap, REGULAR_DIFFICULTY) : nullptr;
            MapDifficulty const* twinDiff = diffFound ? GetMapDifficultyData(diffTwin, REGULAR_DIFFICULTY) : nullptr;
            bool const diffOk = physicalDiff && twinDiff == physicalDiff;
            Record("astral.data.difficulty", diffOk, Acore::StringFormat("map {} and its twin {}: the same regular difficulty row ({})", diffMap, diffTwin,
                !physicalDiff ? "no physical map has one" : !twinDiff ? "the twin has none" : twinDiff == physicalDiff ? "found, shared" : "the twin's differs"));
            return StepState::Done;
        });

        AddLogin("1");
        // MW-DEV A1b: the A1a headless exemption is gone; the case opens world 0's astral plane and gives the character access (the GM commands),
        // and undoes both; astral.cleanup force-closes the plane on every path
        Add("astral.open", [this]
        {
            Player* player = GetPlayer();
            if (!player)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            // Closed and folding before the open (B0): an astral id folds to its physical map, EXACT or not
            uint32 options = TELE_TO_EXACT_MAP;
            uint32 const folded = player->ResolveTravelMap(AstralTwinMap, options);
            Record("astral.travel.closed.fold", !MapWorlds::IsPlaneOpen(0, MAP_PLANE_ASTRAL) && folded == MAP_EASTERN_KINGDOMS,
                Acore::StringFormat("plane {}: {} resolves to {} (want closed, 0)", MapWorlds::IsPlaneOpen(0, MAP_PLANE_ASTRAL) ? "open" : "closed", AstralTwinMap, folded));
            // Review M2 (UNTIL A2): the client guard is on and does not apply to this headless character (an open plane reaches no client)
            Record("astral.travel.guard", !player->IsAstralClientGuarded(), Acore::StringFormat("MW.Astral.RealClientGuard {}; this "
                "headless character {}", MWAstralClientGuard() ? "on" : "OFF", player->IsAstralClientGuarded() ? "is guarded" : "is not guarded"));
            _astral.planeOpened = true;
            std::vector<std::string> lines;
            bool const opened = RunGm(".mwastral open 0 1", lines);
            bool const access = RunGm(Acore::StringFormat(".mwastral access {} on", _target.name), lines);
            Record("astral.travel.open", opened && access && MapWorlds::IsPlaneOpen(0, MAP_PLANE_ASTRAL) && player->HasAstralAccess(),
                Acore::StringFormat("open {} access {}; session security {}", opened ? "ok" : "refused", access ? "ok" : "refused", uint32(player->GetSession()->GetSecurity())));
            return opened && access ? StepState::Done : StepState::Fail;
        });
        AddAstralTravel("go", AstralTwinMap);
        // MW-DEV A1b (PLAN.md A1b T2, T3, Rev 1 item 2): the resolver from the twin, pure (nothing moves); T10: the plane cannot close under the character
        Add("astral.travel.resolve", [this]
        {
            Player* player = GetPlayer();
            if (!player || player->GetMapId() != AstralTwinMap)
            {
                _failDetail = "not on the twin";
                return StepState::Fail;
            }
            uint32 plain = 0, exact = TELE_TO_EXACT_MAP, bg = 0, twin = 0;
            uint32 const keep = player->ResolveTravelMap(MAP_EASTERN_KINGDOMS, plain);
            uint32 const stay = player->ResolveTravelMap(MAP_EASTERN_KINGDOMS, exact);
            uint32 const wsg = player->ResolveTravelMap(489, bg);
            uint32 const own = player->ResolveTravelMap(AstralTwinMap, twin);
            Record("astral.travel.keep", keep == AstralTwinMap && (plain & TELE_TO_EXACT_MAP), Acore::StringFormat("0 from the twin -> {} (want {}, EXACT added: {})", keep,
                AstralTwinMap, (plain & TELE_TO_EXACT_MAP) ? "yes" : "no"));
            Record("astral.travel.exact", stay == MAP_EASTERN_KINGDOMS, Acore::StringFormat("0 EXACT from the twin -> {} (want 0)", stay));
            Record("astral.travel.bg", wsg == 489 && !(bg & TELE_TO_EXACT_MAP), Acore::StringFormat("489 from the twin -> {} (want 489, unchanged)", wsg));
            Record("astral.travel.own", own == AstralTwinMap && !(twin & TELE_TO_EXACT_MAP), Acore::StringFormat("{} -> {} (unchanged)", AstralTwinMap, own));
            std::vector<std::string> lines;
            bool const closed = RunGm(".mwastral open 0 0", lines);
            Record("astral.travel.close.refused", !closed && MapWorlds::IsPlaneOpen(0, MAP_PLANE_ASTRAL),
                closed ? "the plane closed under the character" : "refused while the character is on 10000");
            return StepState::Done;
        });

        // S1: the twin loaded the physical spawns around Goldshire; one shared creature is picked (read only: its data is copied below)
        Add("astral.shared", [this]
        {
            Player* player = GetPlayer();
            Map* map = player ? player->GetMap() : nullptr;
            if (!map || !map->IsAstral())
            {
                _failDetail = "not on the twin";
                return StepState::Fail;
            }
            uint32 shared = 0;
            for (auto const& [spawnId, creature] : map->GetCreatureBySpawnIdStore())
            {
                if (!creature->IsSharedSpawn())
                    continue;
                ++shared;
                CreatureData const* data = sObjectMgr->GetCreatureData(spawnId);
                if (!_astral.sharedSpawn && data && !data->poolId && creature->IsAlive())
                    _astral.sharedSpawn = spawnId;
            }
            Record("astral.shared.loaded", shared > 0 && _astral.sharedSpawn, Acore::StringFormat("{} shared creatures on map {}; picked spawn {}", shared, map->GetId(), _astral.sharedSpawn));
            Record("astral.respawn.key", map->GetRespawnInstanceId() == MAP_ASTRAL_RESPAWN_INSTANCE_ID,
                Acore::StringFormat("respawn instanceId {} (want 2147483647)", map->GetRespawnInstanceId()));
            if (Map* physical = sMapMgr->FindBaseNonInstanceMap(MAP_EASTERN_KINGDOMS))
                Record("astral.respawn.key.physical", physical->GetRespawnInstanceId() == 0, Acore::StringFormat("map 0 respawn instanceId {}", physical->GetRespawnInstanceId()));
            return _astral.sharedSpawn ? StepState::Done : StepState::Fail;
        });

        // S2 (review M1): the scratch spawn, in memory only: a new spawn id (never a row of the world database), shared (not physical-only), in
        // no grid cell.  Its id is kept before anything else, so astral.cleanup removes it on every path
        Add("astral.scratch", [this]
        {
            CreatureData const* source = sObjectMgr->GetCreatureData(_astral.sharedSpawn);
            if (!source)
            {
                _failDetail = "the picked spawn has no data";
                return StepState::Fail;
            }
            ObjectGuid::LowType const scratch = sObjectMgr->GenerateCreatureSpawnId();
            std::string const rowsBefore = QueryWorldCount(Acore::StringFormat("SELECT COUNT(*) FROM `creature` WHERE `guid` = {}", scratch));
            if (sObjectMgr->GetCreatureData(scratch) || rowsBefore != "0")
            {
                _failDetail = Acore::StringFormat("the new spawn id {} is in use ({} rows); nothing written", scratch, rowsBefore);
                return StepState::Fail;
            }
            _astral.scratchSpawn = scratch;
            CreatureData& data = sObjectMgr->NewOrExistCreatureData(scratch);
            data.spawnId = scratch;
            data.id = source->id;
            data.mapid = MAP_EASTERN_KINGDOMS;
            data.phaseMask = source->phaseMask;
            data.spawnMask = 1;
            data.posX = source->posX;
            data.posY = source->posY;
            data.posZ = source->posZ;
            data.orientation = source->orientation;
            data.equipmentId = 0;
            data.spawntimesecs = 300;
            data.wander_distance = 0.0f;
            data.currentwaypoint = 0;
            data.curhealth = source->curhealth;
            data.curmana = source->curmana;
            data.movementType = IDLE_MOTION_TYPE;
            data.npcflag = source->npcflag;
            data.unit_flags = source->unit_flags;
            data.dynamicflags = source->dynamicflags;
            data.ScriptId = source->ScriptId;
            data.astralExcluded = false;        // NewOrExistCreatureData marks a new id physical-only; the scratch spawn is shared
            Info(Acore::StringFormat("scratch spawn {} (entry {}, a copy of spawn {}, map 0, memory only)", scratch, data.id, _astral.sharedSpawn));
            return StepState::Done;
        });

        // S3: the guards: SaveToDB and DeleteFromDB of the scratch spawn's twin copy are refused (memory unchanged, no creature row written)
        Add("astral.guard", [this]
        {
            Player* player = GetPlayer();
            Map* map = player ? player->GetMap() : nullptr;
            if (!map || !map->IsAstral())
            {
                _failDetail = "not on the twin";
                return StepState::Fail;
            }
            Creature* copy = AstralLoadScratchCopy(map);
            if (!copy)
            {
                _failDetail = Acore::StringFormat("the scratch spawn {} did not load on the twin", _astral.scratchSpawn);
                return StepState::Fail;
            }
            bool const shared = copy->IsSharedSpawn();
            copy->SaveToDB();
            copy->DeleteFromDB();
            AstralDropCopy(copy);
            Record("astral.guard.shared", shared, shared ? "the twin copy is a shared spawn" : "the twin copy is not seen as shared");
            CreatureData const* data = sObjectMgr->GetCreatureData(_astral.scratchSpawn);
            bool const memOk = data && data->mapid == MAP_EASTERN_KINGDOMS;
            Record("astral.guard.memory", memOk, memOk ? "spawn data still on map 0" : "spawn data moved or deleted");
            return StepState::Done;
        });
        AddWorldBarrier("astral.guard");
        Add("astral.guard.row", [this]
        {
            std::string const rows = AstralScratchRows("creature", "`guid`");
            Record("astral.guard.row", rows == "0", Acore::StringFormat("{} creature rows for the scratch spawn (want 0: SaveToDB wrote nothing)", rows));
            return StepState::Done;
        });

        // S4: a physical-only mark (the writer's row and the flag) refuses the load on the twin; cleared, the spawn loads again.  Scratch spawn only
        Add("astral.exclude", [this]
        {
            Player* player = GetPlayer();
            Map* map = player ? player->GetMap() : nullptr;
            if (!map || !sObjectMgr->GetCreatureData(_astral.scratchSpawn))
            {
                _failDetail = "not in the world, or the scratch spawn's data is gone";
                return StepState::Fail;
            }
            sObjectMgr->SetSpawnAstralExcluded(SPAWN_TYPE_CREATURE, _astral.scratchSpawn, true, "MWSelfTest astral.spawn scratch");
            Creature* copy = AstralLoadScratchCopy(map);
            bool const loaded = copy != nullptr;
            if (copy)
                AstralDropCopy(copy);
            Record("astral.exclude.load", !loaded, loaded ? "a physical-only spawn loaded on the twin" : "a physical-only spawn is refused on the twin");
            return StepState::Done;
        });
        AddWorldBarrier("astral.exclude");
        Add("astral.exclude.row", [this]
        {
            std::string const rows = QueryWorldCount(Acore::StringFormat("SELECT COUNT(*) FROM `mw_spawn_astral_exclude` WHERE `type` = 0 AND `guid` = {}", _astral.scratchSpawn));
            Record("astral.exclude.row", rows == "1", Acore::StringFormat("{} exclusion rows for the scratch spawn (want 1)", rows));
            return StepState::Done;
        });
        Add("astral.exclude.clear", [this]
        {
            Player* player = GetPlayer();
            Map* map = player ? player->GetMap() : nullptr;
            if (!map)
            {
                _failDetail = "not in the world";
                return StepState::Fail;
            }
            sObjectMgr->SetSpawnAstralExcluded(SPAWN_TYPE_CREATURE, _astral.scratchSpawn, false);
            CreatureData const* data = sObjectMgr->GetCreatureData(_astral.scratchSpawn);
            Record("astral.exclude.cleared", data && !data->astralExcluded, "the mark undone in memory");
            Creature* copy = AstralLoadScratchCopy(map);
            bool const loaded = copy != nullptr;
            if (copy)
                AstralDropCopy(copy);
            Record("astral.exclude.reload", loaded, loaded ? "shared again, the spawn loads on the twin" : "the cleared spawn is still refused");
            return StepState::Done;
        });
        AddWorldBarrier("astral.exclude.clear");
        Add("astral.exclude.row.gone", [this]
        {
            std::string const rows = QueryWorldCount(Acore::StringFormat("SELECT COUNT(*) FROM `mw_spawn_astral_exclude` WHERE `type` = 0 AND `guid` = {}", _astral.scratchSpawn));
            Record("astral.exclude.row.gone", rows == "0", Acore::StringFormat("{} exclusion rows for the scratch spawn (want 0)", rows));
            return StepState::Done;
        });

        // S5 (review S4): the respawn key in the database: one guid's respawn time saved on map 0 and on its twin gives two rows, (0, 0) and
        // (10000, 2147483647); removed on both, none.  Scratch spawn only (its respawn is an hour away: nothing respawns it meanwhile)
        Add("astral.respawn", [this]
        {
            Player* player = GetPlayer();
            Map* twin = player ? player->GetMap() : nullptr;
            Map* physical = sMapMgr->FindBaseNonInstanceMap(MAP_EASTERN_KINGDOMS);
            if (!twin || !twin->IsAstral() || !physical)
            {
                _failDetail = "not on the twin, or map 0 is not up";
                return StepState::Fail;
            }
            time_t physicalTime = std::time(nullptr) + 3600;
            time_t twinTime = physicalTime;
            physical->SaveCreatureRespawnTime(_astral.scratchSpawn, physicalTime);
            twin->SaveCreatureRespawnTime(_astral.scratchSpawn, twinTime);
            return StepState::Done;
        });
        AddBarrier("astral.respawn");
        Add("astral.respawn.rows", [this]
        {
            std::string const rows = QueryValue(Acore::StringFormat("SELECT IFNULL(GROUP_CONCAT(CONCAT(`mapId`, ':', `instanceId`) ORDER BY `mapId` SEPARATOR ','), '') "
                "FROM `creature_respawn` WHERE `guid` = {}", _astral.scratchSpawn));
            Record("astral.respawn.rows", rows == "0:0,10000:2147483647", Acore::StringFormat("creature_respawn rows (map:instanceId) '{}' (want 0:0,10000:2147483647)", rows));
            Player* player = GetPlayer();
            if (Map* twin = player ? player->GetMap() : nullptr)
                twin->RemoveCreatureRespawnTime(_astral.scratchSpawn);
            if (Map* physical = sMapMgr->FindBaseNonInstanceMap(MAP_EASTERN_KINGDOMS))
                physical->RemoveCreatureRespawnTime(_astral.scratchSpawn);
            return StepState::Done;
        });
        AddBarrier("astral.respawn.clear");
        Add("astral.respawn.cleared", [this]
        {
            std::string const rows = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM `creature_respawn` WHERE `guid` = {}", _astral.scratchSpawn));
            Record("astral.respawn.cleared", rows == "0", Acore::StringFormat("{} creature_respawn rows left (want 0: each map removed its own key)", rows));
            return StepState::Done;
        });

        AddAstralTravel("back", MAP_EASTERN_KINGDOMS);
        // MW-DEV A1b: the plane closes once nobody is on it; the access bit off (the account's security may still give access: told)
        Add("astral.close", [this]
        {
            Player* player = GetPlayer();
            std::vector<std::string> lines;
            bool const closed = RunGm(".mwastral open 0 0", lines);
            bool const access = RunGm(Acore::StringFormat(".mwastral access {} off", _target.name), lines);
            if (closed)
                _astral.planeOpened = false;
            uint32 options = 0;
            uint32 const folded = player ? player->ResolveTravelMap(AstralTwinMap, options) : 0;
            Record("astral.travel.closed", closed && access && !MapWorlds::IsPlaneOpen(0, MAP_PLANE_ASTRAL) && folded == MAP_EASTERN_KINGDOMS,
                Acore::StringFormat("close {} access off {}; {} resolves to {} (want 0); access still {} (account security)", closed ? "ok" : "refused",
                    access ? "ok" : "refused", AstralTwinMap, folded, player && player->HasAstralAccess() ? "on" : "off"));
            return StepState::Done;
        });
        AddLogout("1");
        Add("astral.saved", [this]
        {
            std::string const map = QueryValue(Acore::StringFormat("SELECT `map` FROM `characters` WHERE `guid` = {}", _target.guid));
            Record("astral.saved.map", map == "0", Acore::StringFormat("characters.map {} (want 0: never left saved on a twin)", map));
            return StepState::Done;
        });

        // Cleanup (review M1): the scratch spawn on every path, failures and aborts included (a failed or aborted step of this case jumps to the
        // first Cleanup step).  Needs no player.  Its deletes are queued behind any write a regressed guard queued, then read back until gone; it
        // never fails (a Cleanup step that fails would skip the case's logout): a row left is a FAIL check naming it
        _buildKind = Kind::Cleanup;
        Add("astral.cleanup", [this]
        {
            // MW-DEV A1b: world 0's astral plane closed on every path (frround restores the characters database, not the world's).  A forced close:
            // the command refuses while the character is still on the twin
            if (_astral.planeOpened)
            {
                _astral.planeOpened = false;
                MapWorlds::SetAstralOpen(0, false);
                WorldDatabase.Execute("DELETE FROM `mw_world_astral` WHERE `world` = 0");
                Info("astral.cleanup: world 0's astral plane force-closed (mw_world_astral row deleted)");
            }
            if (!_astral.scratchSpawn)
                return StepState::Done;
            ObjectGuid::LowType const scratch = _astral.scratchSpawn;
            if (!_astral.cleanupQueued)
            {
                _astral.cleanupQueued = true;
                if (Map* physical = sMapMgr->FindBaseNonInstanceMap(MAP_EASTERN_KINGDOMS))
                    physical->RemoveCreatureRespawnTime(scratch);
                if (Map* twin = sMapMgr->FindBaseNonInstanceMap(AstralTwinMap))
                    twin->RemoveCreatureRespawnTime(scratch);
                if (sObjectMgr->GetCreatureData(scratch))
                    sObjectMgr->DeleteCreatureData(scratch);
                WorldDatabase.Execute("DELETE FROM `creature` WHERE `guid` = {}", scratch);
                WorldDatabase.Execute("DELETE FROM `mw_spawn_astral_exclude` WHERE `type` = 0 AND `guid` = {}", scratch);
                CharacterDatabase.Execute("DELETE FROM `creature_respawn` WHERE `guid` = {}", scratch);
            }
            std::string const creatureRows = AstralScratchRows("creature", "`guid`");
            std::string const excludeRows = QueryWorldCount(Acore::StringFormat("SELECT COUNT(*) FROM `mw_spawn_astral_exclude` WHERE `type` = 0 AND `guid` = {}", scratch));
            std::string const respawnRows = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM `creature_respawn` WHERE `guid` = {}", scratch));
            bool const gone = creatureRows == "0" && excludeRows == "0" && respawnRows == "0" && !sObjectMgr->GetCreatureData(scratch);
            if (!gone && getMSTimeDiff(_stepStartMs, getMSTime()) < AstralCleanupWaitMs)
                return StepState::Wait;
            Record("astral.cleanup.gone", gone, Acore::StringFormat("scratch spawn {}: creature rows {}, exclusion rows {}, creature_respawn rows {}, data {} (want 0, 0, 0, none)",
                scratch, creatureRows, excludeRows, respawnRows, sObjectMgr->GetCreatureData(scratch) ? "left" : "none"));
            _astral.scratchSpawn = 0;
            return StepState::Done;
        }, AstralCleanupWaitMs + 20000);
    }

    std::string QueryWorldCount(std::string const& sql)
    {
        if (QueryResult result = WorldDatabase.Query(sql))
            return std::to_string(result->Fetch()[0].Get<uint64>());
        return "0";
    }

    void BuildW2()
    {
        AddLogin("1");
        // S0 [W2a]: the readings, with nothing called that writes (W2.1, W2.2, the key, the form handlers' default)
        AddW2Step("S0", [this](Player* player)
        {
            _w2 = W2State();
            // FC1 r1 (MW-DEV5 full world): the lowest passing entry was 85045 "Shackle key" (bind on pickup, stack 1); storing it binds it and a stack of 1
            // cannot merge, so 7 checks failed.  The item must stay unbound and stack
            _w2.norrathItem = W2PickEntry([](ItemTemplate const& p) { return p.World == MW_WORLD_NORRATH && W2PlainTemplate(p) && p.InventoryType == INVTYPE_NON_EQUIP &&
                p.Class != ITEM_CLASS_CONTAINER && p.Class != ITEM_CLASS_QUEST && p.Bonding == NO_BIND && p.Stackable > 1; });
            _w2.norrathBag = W2PickEntry([](ItemTemplate const& p) { return p.World == MW_WORLD_NORRATH && W2PlainTemplate(p) && p.InventoryType == INVTYPE_BAG &&
                p.Class == ITEM_CLASS_CONTAINER && p.ContainerSlots >= 2 && p.BagFamily == 0 && p.Bonding == NO_BIND; });
            _w2.azerothItem = W2PickEntry([](ItemTemplate const& p) { return p.World == MW_WORLD_AZEROTH && W2PlainTemplate(p) && p.InventoryType == INVTYPE_NON_EQUIP &&
                p.Class != ITEM_CLASS_CONTAINER && p.Class != ITEM_CLASS_QUEST && p.Bonding == NO_BIND; });
            Info(Acore::StringFormat("entries (design check S8): Norrath item {}; Norrath bag {}; Azeroth item {}", W2TemplateText(_w2.norrathItem),
                W2TemplateText(_w2.norrathBag), W2TemplateText(_w2.azerothItem)));
            if (!_w2.norrathItem || !_w2.norrathBag || !_w2.azerothItem)
            {
                _failDetail = "precondition: no template for one of the three entries";
                return StepState::Fail;
            }
            uint32 keyW = 0, keyB = 0, key7 = 0;
            bool const toldW = player->GetClassInventoryKey(W2Warrior(), keyW);
            bool const toldB = player->GetClassInventoryKey(W2Bard(), keyB);
            bool const told7 = player->GetClassInventoryKey(W2Norrath7(), key7);
            std::string const got = Acore::StringFormat("inventory Warrior {} Bard {} Norrath7 {}; key Warrior {}{} Bard {}{} Norrath7 {}{}",
                uint32(player->GetCarriedInventoryOfClass(W2Warrior())), uint32(player->GetCarriedInventoryOfClass(W2Bard())),
                uint32(player->GetCarriedInventoryOfClass(W2Norrath7())), keyW, toldW ? "" : "?", keyB, toldB ? "" : "?", key7, told7 ? "" : "?");
            std::string const want = "inventory Warrior 1 Bard 2 Norrath7 4; key Warrior 1 Bard 8 Norrath7 7";
            Record("S0.classes", got == want, got == want ? got : Acore::StringFormat("want {} got {}", want, got));
            char const* which = nullptr;
            bool const borrowed = player->AreCarriedSlotsBorrowed(&which);
            Record("S0.borrowed", !borrowed, Acore::StringFormat("AreCarriedSlotsBorrowed {} ({})", borrowed ? "yes" : "no", which ? which : "?"));
            // Merge round 8 (Lane RO F-6): since W3b phase B (mod-rowow 654ebc2) the Ragnarok form (world 1, as WORLD_BANK_RAGNAROK) no longer borrows
            // the carried slots (PlayerCarriedInventory.cpp, G2/W2a); every other form keeps the W2.1 default, true.  Each world's want and got is recorded
            std::string forms;
            bool allAsWanted = true;
            for (uint32 world = 0; world < 256; ++world)
            {
                if (MWGameFormHandler const* form = sMWClassMgr->GetGameFormHandler(uint8(world)))
                {
                    bool const want = world != 1;
                    bool const got = form->BorrowsCarriedSlots();
                    forms += Acore::StringFormat("{}world {} {} borrows want {} got {}", forms.empty() ? "" : "; ", world, form->GetName(), want ? "yes" : "no",
                        got ? "yes" : "no");
                    allAsWanted = allAsWanted && got == want;
                }
            }
            Record("S0.forms", allAsWanted, Acore::StringFormat("each game form handler's BorrowsCarriedSlots: false for the Ragnarok form (world 1, W3b), true for every other (W2.1 default): {}",
                forms.empty() ? "none registered" : forms));
            Record("S0.selected", player->GetSelectedCarriedInventory() == MW_CARRIED_INVENTORY_SHARED && player->GetGameFormWorld() == MW_CLASS_WORLD_NONE,
                Acore::StringFormat("selected inventory {} (want 0, Shared), form world {} (want 255, none)", uint32(player->GetSelectedCarriedInventory()),
                    uint32(player->GetGameFormWorld())));
            return StepState::Done;
        });

        // S1 [W2a]: W2.3 into the Bard's held inventory, the world rule, a held bag place, a plain item at a bag place, Shared (and its stock bag place)
        AddW2Step("S1a.held", [this](Player* player)
        {
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 2, _w2.norrathItem, 1, -1, &stored, refusal);
            Item* found = nullptr;
            uint8 const inventory = stored ? W2InventoryOf(player, stored->GetGUID().GetCounter(), &found) : 255;
            bool const pass = result == EQUIP_ERR_OK && stored && inventory == 2 && !player->IsHeldCarriedBag(stored) && found != nullptr;
            if (stored)
            {
                _w2.heldItem = stored->GetGUID().GetCounter();
                _w2.heldItemSlot = stored->GetSlot();
            }
            Record("S1a.held", pass, Acore::StringFormat("result {} ({}); item {} in inventory {} (want 2, the Bard's holder) at holder place {}", uint32(result), refusal,
                _w2.heldItem, uint32(inventory), uint32(_w2.heldItemSlot)));
            return StepState::Done;
        });
        AddW2Step("S1b.worldrule", [this](Player* player)
        {
            uint32 const before = player->GetItemCount(_w2.azerothItem, true);
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 2, _w2.azerothItem, 1, -1, &stored, refusal);
            uint32 const after = player->GetItemCount(_w2.azerothItem, true);
            bool const pass = result == EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG && !stored && refusal.rfind("the world rule: ", 0) == 0 && before == after;
            Record("S1b.worldrule", pass, Acore::StringFormat("result {} (want {}): {}; count {} -> {} (nothing created)", uint32(result),
                uint32(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG), refusal, before, after));
            return StepState::Done;
        });
        AddW2Step("S1c.heldbag", [this](Player* player)
        {
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && _w2.bardBagPlace == MW_CARRIED_BAG_PLACES; ++n)
                if (!player->GetBagByPos(Player::GetCarriedBagAddress(2, n)) && !player->IsCarriedPlaceReserved(2, 0, uint8(INVENTORY_SLOT_BAG_START + n)))
                    _w2.bardBagPlace = n;
            if (_w2.bardBagPlace == MW_CARRIED_BAG_PLACES)
            {
                _failDetail = "precondition: the Bard's inventory has no free bag place";
                return StepState::Fail;
            }
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 2, _w2.norrathBag, 1, int8(_w2.bardBagPlace), &stored, refusal);
            uint8 inventory = 255, place = 255;
            bool const held = stored && player->IsHeldCarriedBag(stored, &inventory, &place);
            if (stored)
                _w2.heldBag = stored->GetGUID().GetCounter();
            Record("S1c.heldbag", result == EQUIP_ERR_OK && held && inventory == 2 && place == _w2.bardBagPlace,
                Acore::StringFormat("result {} ({}); bag {} held: {} in inventory {} at bag place {} (want 2, {}); bound {}", uint32(result), refusal, _w2.heldBag,
                    held ? "yes" : "no", uint32(inventory), uint32(place), uint32(_w2.bardBagPlace), stored && stored->IsSoulBound() ? 1 : 0));
            return StepState::Done;
        });
        AddW2Step("S1d.notabag", [this](Player* player)
        {
            uint32 const before = player->GetItemCount(_w2.norrathItem, true);
            Item* stored = nullptr;
            std::string refusal;
            uint8 const place = _w2.bardBagPlace == 0 ? 1 : 0;
            InventoryResult const result = W2Store(player, 2, _w2.norrathItem, 1, int8(place), &stored, refusal);
            uint32 const after = player->GetItemCount(_w2.norrathItem, true);
            Record("S1d.notabag", result == EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT && refusal == "not a bag" && !stored && before == after,
                Acore::StringFormat("result {} (want {}): {} (want \"not a bag\"); count {} -> {}", uint32(result), uint32(EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT), refusal,
                    before, after));
            return StepState::Done;
        });
        AddW2Step("S1e.shared", [this](Player* player)
        {
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 0, _w2.norrathItem, 1, -1, &stored, refusal);
            uint8 const inventory = stored ? W2InventoryOf(player, stored->GetGUID().GetCounter()) : 255;
            if (stored)
                _w2.sharedItem = stored->GetGUID().GetCounter();
            Record("S1e.shared", result == EQUIP_ERR_OK && inventory == 0, Acore::StringFormat("result {} ({}); item {} in inventory {} (want 0, Shared: the stock slots)",
                uint32(result), refusal, _w2.sharedItem, uint32(inventory)));
            return StepState::Done;
        });
        AddW2Step("S1f.sharedbag", [this](Player* player)
        {
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && _w2.sharedBagPlace == MW_CARRIED_BAG_PLACES; ++n)
                if (!player->GetItemByPos(INVENTORY_SLOT_BAG_0, uint8(INVENTORY_SLOT_BAG_START + n)) &&
                    !player->IsCarriedPlaceReserved(player->GetSelectedCarriedInventory(), 0, uint8(INVENTORY_SLOT_BAG_START + n)))   // Fix batch N8
                    _w2.sharedBagPlace = n;
            if (_w2.sharedBagPlace == MW_CARRIED_BAG_PLACES)
            {
                Info("no free stock bag place in the Shared inventory: W2.3's selected bag place (design check M1) is by reading only in this run");
                return StepState::Done;
            }
            uint8 const slot = uint8(INVENTORY_SLOT_BAG_START + _w2.sharedBagPlace);
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 0, _w2.norrathBag, 1, int8(_w2.sharedBagPlace), &stored, refusal);
            if (stored)
                _w2.sharedBag = stored->GetGUID().GetCounter();
            bool const placed = stored && player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) == stored && stored->ToBag();
            Record("S1f.sharedbag", result == EQUIP_ERR_OK && placed, Acore::StringFormat("result {} ({}); bag {} at stock bag slot {}: {}; bound {}", uint32(result), refusal,
                _w2.sharedBag, uint32(slot), placed ? "yes" : "no", stored && stored->IsSoulBound() ? 1 : 0));
            return StepState::Done;
        });
        AddSave("S1");
        AddW2Step("S1.rows", [this](Player* /*player*/)
        {
            std::string const got = QueryValue(Acore::StringFormat("SELECT GROUP_CONCAT(CONCAT(world, ',', class_key, ' bag ', bag, ' slot ', slot, ': ', item) ORDER BY slot "
                "SEPARATOR ' | ') FROM mw_character_inventory WHERE guid = {} AND item IN ({}, {})", _target.guid, _w2.heldItem, _w2.heldBag));
            std::string const want = Acore::StringFormat("5,8 bag 0 slot {}: {} | 5,8 bag 0 slot {}: {}", uint32(INVENTORY_SLOT_BAG_START + _w2.bardBagPlace), _w2.heldBag,
                uint32(INVENTORY_SLOT_ITEM_START + _w2.heldItemSlot), _w2.heldItem);
            Record("S1.mrows", got == want, got == want ? got : Acore::StringFormat("want {} got {}", want, got));
            uint32 const sharedWant = _w2.sharedBag ? 2 : 1;
            std::string const shared = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM character_inventory WHERE guid = {} AND item IN ({}, {})", _target.guid,
                _w2.sharedItem, _w2.sharedBag ? _w2.sharedBag : _w2.sharedItem));
            Record("S1.srows", shared == std::to_string(sharedWant), Acore::StringFormat("character_inventory rows of the Shared items: {} (want {})", shared, sharedWant));
            return StepState::Done;
        });
        AddLogout("S1");
        AddLogin("S1r");
        AddW2Step("S1r", [this](Player* player)
        {
            Item* heldItem = nullptr;
            uint8 const heldItemInventory = W2InventoryOf(player, _w2.heldItem, &heldItem);
            Item* heldBag = nullptr;
            W2InventoryOf(player, _w2.heldBag, &heldBag);
            uint8 bagInventory = 255, bagPlace = 255;
            bool const bagHeld = heldBag && player->IsHeldCarriedBag(heldBag, &bagInventory, &bagPlace);
            uint8 const sharedInventory = W2InventoryOf(player, _w2.sharedItem);
            bool sharedBagOk = true;
            if (_w2.sharedBag)
            {
                Item* bag = player->GetItemByPos(INVENTORY_SLOT_BAG_0, uint8(INVENTORY_SLOT_BAG_START + _w2.sharedBagPlace));
                sharedBagOk = bag && bag->GetGUID().GetCounter() == _w2.sharedBag;
            }
            bool const pass = heldItemInventory == 2 && heldItem && heldItem->GetSlot() == _w2.heldItemSlot && bagHeld && bagInventory == 2 &&
                bagPlace == _w2.bardBagPlace && sharedInventory == 0 && sharedBagOk;
            Record("S1r.places", pass, Acore::StringFormat("after the relog: item {} in inventory {} at holder place {} (want 2, {}); bag {} held {} in inventory {} at bag place {} "
                "(want 2, {}); Shared item {} in inventory {}; Shared bag {}: {}", _w2.heldItem, uint32(heldItemInventory), heldItem ? uint32(heldItem->GetSlot()) : 255u,
                uint32(_w2.heldItemSlot), _w2.heldBag, bagHeld ? "yes" : "no", uint32(bagInventory), uint32(bagPlace), uint32(_w2.bardBagPlace), _w2.sharedItem,
                uint32(sharedInventory), _w2.sharedBag, sharedBagOk ? "in place" : "MISSING"));
            return StepState::Done;
        });

        // S11 [W2a]: W2.7a on Norrath 7 (a record, in no slot): four rows planted by SQL (there is no pending source before W3b), read, refused for the
        // loaded Bard, then the rows and their items deleted in one waited transaction (the caller's shape) and read back
        AddW2Step("S11.plant", [this](Player* /*player*/)
        {
            std::string const before = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_inventory WHERE guid = {} AND world = 5 AND class_key = 7", _target.guid));
            if (before != "0")
            {
                _failDetail = Acore::StringFormat("precondition: Norrath 7 has {} carried inventory rows (want 0)", before);
                return StepState::Fail;
            }
            _w2.planted.clear();
            for (uint8 i = 0; i < 4; ++i)
                _w2.planted.push_back(sObjectMgr->GetGenerator<HighGuid::Item>().Generate());       // never a literal: no clash with an item made later
            std::string enchantments;
            for (uint32 i = 0; i < uint32(MAX_ENCHANTMENT_SLOT) * uint32(MAX_ENCHANTMENT_OFFSET); ++i)
                enchantments += "0 ";
            std::string values;
            for (uint8 i = 0; i < 4; ++i)
                values += Acore::StringFormat("{}({}, {}, {}, 0, 0, 1, 0, '0 0 0 0 0 ', 0, '{}', 0, 0, 0, '')", i ? ", " : "", _w2.planted[i],
                    i == 0 ? _w2.norrathBag : _w2.norrathItem, _target.guid, enchantments);
            CharacterDatabase.DirectExecute("INSERT INTO item_instance (guid, itemEntry, owner_guid, creatorGuid, giftCreatorGuid, count, duration, charges, flags, "
                "enchantments, randomPropertyId, durability, playedTime, text) VALUES " + values);
            CharacterDatabase.DirectExecute(Acore::StringFormat("INSERT INTO mw_character_inventory (guid, world, class_key, bag, slot, item) VALUES ({0}, 5, 7, 0, 19, {1}), "
                "({0}, 5, 7, {1}, 0, {2}), ({0}, 5, 7, {1}, 1, {3}), ({0}, 5, 7, 0, 23, {4})", _target.guid, _w2.planted[0], _w2.planted[1], _w2.planted[2], _w2.planted[3]));
            std::string const ids = Acore::StringFormat("{}, {}, {}, {}", _w2.planted[0], _w2.planted[1], _w2.planted[2], _w2.planted[3]);
            std::string const items = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE owner_guid = {} AND guid IN ({})", _target.guid, ids));
            std::string const rows = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_inventory WHERE guid = {} AND world = 5 AND class_key = 7", _target.guid));
            if (items != "4" || rows != "4")
            {
                _failDetail = Acore::StringFormat("the plant reads back {} item_instance rows and {} carried inventory rows (want 4, 4)", items, rows);
                return StepState::Fail;
            }
            Info(Acore::StringFormat("planted for Norrath 7: bag {} at bag place 0, items {} and {} in it, item {} at backpack place 0", _w2.planted[0], _w2.planted[1],
                _w2.planted[2], _w2.planted[3]));
            return StepState::Done;
        });
        AddW2Step("S11.read", [this](Player* player)
        {
            std::vector<MWClassInventoryRow> rows;
            std::string refusal;
            bool const read = player->ReadUnloadedClassInventoryRows(W2Norrath7(), rows, &refusal);
            std::set<std::string> got;
            for (MWClassInventoryRow const& row : rows)
                got.insert(Acore::StringFormat("{}@{}:{}#{}", row.itemGuid, row.bagGuid, uint32(row.slot), row.itemEntry));
            std::set<std::string> const want = { Acore::StringFormat("{}@0:19#{}", _w2.planted[0], _w2.norrathBag),
                Acore::StringFormat("{}@{}:0#{}", _w2.planted[1], _w2.planted[0], _w2.norrathItem), Acore::StringFormat("{}@{}:1#{}", _w2.planted[2], _w2.planted[0], _w2.norrathItem),
                Acore::StringFormat("{}@0:23#{}", _w2.planted[3], _w2.norrathItem) };
            std::string text;
            for (std::string const& row : got)
                text += (text.empty() ? "" : " ") + row;
            Record("S11.read", read && got == want, Acore::StringFormat("read {} ({}): {} rows: {}", read ? "yes" : "no", refusal, uint32(rows.size()), text));
            return StepState::Done;
        });
        AddW2Step("S11.loaded", [this](Player* player)
        {
            std::vector<MWClassInventoryRow> rows;
            std::string refusal;
            bool const read = player->ReadUnloadedClassInventoryRows(W2Bard(), rows, &refusal);
            Record("S11.loaded", !read && rows.empty() && refusal == "the class inventory is loaded (inventory 2)", Acore::StringFormat("the Bard: read {}: {}",
                read ? "yes" : "no", refusal));
            return StepState::Done;
        });
        AddW2Step("S11.delete", [this](Player* player)
        {
            std::string const ids = Acore::StringFormat("{}, {}, {}, {}", _w2.planted[0], _w2.planted[1], _w2.planted[2], _w2.planted[3]);
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            player->AppendCarriedRowLock(trans);
            player->AppendDeleteUnloadedClassInventoryRows(W2Norrath7(), _w2.planted, trans);
            trans->Append(Acore::StringFormat("DELETE FROM item_instance WHERE owner_guid = {} AND guid IN ({})", _target.guid, ids));
            bool const committed = CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
            std::string const items = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE guid IN ({})", ids));
            std::string const rows = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_inventory WHERE guid = {} AND world = 5 AND class_key = 7", _target.guid));
            std::vector<MWClassInventoryRow> after;
            std::string refusal;
            bool const read = player->ReadUnloadedClassInventoryRows(W2Norrath7(), after, &refusal);
            Record("S11.delete", committed && items == "0" && rows == "0" && read && after.empty(), Acore::StringFormat("commit {}; item_instance rows {} and carried inventory rows {} "
                "(want 0, 0); read again: {} rows ({})", committed ? "true" : "false", items, rows, uint32(after.size()), read ? "read" : refusal));
            return StepState::Done;
        });

        // S12 [W2a]: W2.8 with no form on: refused, nothing changed
        AddW2Step("S12", [this](Player* player)
        {
            uint32 const money = player->GetMoney();
            uint32 const own = player->GetCharacterOwnMoney();
            bool const done = player->ModifyGameFormOwnMoney(100);
            bool const pass = !done && player->GetGameFormWorld() == MW_CLASS_WORLD_NONE && player->GetMoney() == money && player->GetCharacterOwnMoney() == own && own == money;
            Record("S12.ownmoney", pass, Acore::StringFormat("ModifyGameFormOwnMoney(100) with no form: {} (want refused); money {} -> {}, own {} -> {}", done ? "done" : "refused",
                money, player->GetMoney(), own, player->GetCharacterOwnMoney()));
            return StepState::Done;
        });

        // S2 [W2b]: ROWS on Norrath 7 (a record, in no slot): a bag at bag place 0, an item in it, an item at backpack place 0; nothing in memory changes
        AddW2Step("S2.rows", [this](Player* player)
        {
            _w2b = W2bState();
            _w2b.plainItem = W2PickEntry([](ItemTemplate const& p) { return p.World == MW_WORLD_NORRATH && W2PlainTemplate(p) && p.Stackable == 1 && p.Bonding == NO_BIND &&
                p.InventoryType == INVTYPE_NON_EQUIP && p.Class != ITEM_CLASS_CONTAINER && p.Class != ITEM_CLASS_QUEST; });
            Info(Acore::StringFormat("W2b entries: a Norrath item that does not stack {}", W2TemplateText(_w2b.plainItem)));
            std::string const memBefore = W2bMemDigest(player);
            if (!W2bMake(player, { _w2.norrathBag, _w2.norrathItem, _w2.norrathItem }, _w2b.s2))
            {
                _failDetail = "precondition: the source items cannot be written";
                return StepState::Fail;
            }
            std::vector<ObjectGuid::LowType> const& g = _w2b.s2;
            W2bRun const run = W2bAdopt(player, W2Norrath7(), { W2bItem(g[0], 0, 19), W2bItem(g[1], g[0], 0), W2bItem(g[2], 0, 23) });
            std::vector<MWClassInventoryRow> rows;
            std::string refusal;
            bool const read = player->ReadUnloadedClassInventoryRows(W2Norrath7(), rows, &refusal);
            std::set<std::string> got;
            for (MWClassInventoryRow const& row : rows)
                got.insert(Acore::StringFormat("{}@{}:{}", row.itemGuid, row.bagGuid, uint32(row.slot)));
            std::set<std::string> const want = { Acore::StringFormat("{}@0:19", g[0]), Acore::StringFormat("{}@{}:0", g[1], g[0]), Acore::StringFormat("{}@0:23", g[2]) };
            bool const memSame = W2bMemDigest(player) == memBefore;
            Record("S2.rows", run.prepared && run.committed && run.mode == MW_ADOPT_MODE_ROWS && read && got == want && memSame, Acore::StringFormat("Prepare {} mode {} "
                "commit {}; placed {}; Norrath 7 read {} ({}): {} rows (want the 3 planned); memory {}", run.prepared ? "OK" : run.text, uint32(run.mode),
                run.committed ? "true" : "false", W2bPlacedText(run.placed), read ? "yes" : "no", refusal, uint32(rows.size()), memSame ? "unchanged" : "CHANGED"));
            return StepState::Done;
        });

        // S3 [W2b]: ROWS refuses a taken home and a list item with no home (WAIT), nothing written; the source rows deleted again and read back
        AddW2Step("S3.rowswait", [this](Player* player)
        {
            std::vector<ObjectGuid::LowType> made;
            if (!W2bMake(player, { _w2.norrathItem, _w2.norrathItem }, made))
            {
                _failDetail = "precondition: the source items cannot be written";
                return StepState::Fail;
            }
            std::string const dbBefore = W2bDbDigest();
            std::string const memBefore = W2bMemDigest(player);
            W2bRun const taken = W2bAdopt(player, W2Norrath7(), { W2bItem(made[0], 0, 23) });
            W2bRun const noHome = W2bAdopt(player, W2Norrath7(), { W2bItem(made[1], 0, 0) });
            bool const same = W2bDbDigest() == dbBefore && W2bMemDigest(player) == memBefore;
            bool const unmade = W2bUnmake(made);
            Record("S3.rowswait", !taken.prepared && taken.refusal == MW_ADOPT_WAIT && taken.text.rfind("places taken: ", 0) == 0 && !noHome.prepared &&
                noHome.refusal == MW_ADOPT_WAIT && same && unmade, Acore::StringFormat("taken home: {} {}; no home: {} {}; database and memory {}; source rows {}",
                uint32(taken.refusal), taken.text, uint32(noHome.refusal), noHome.text, same ? "unchanged" : "CHANGED", unmade ? "deleted again" : "NOT deleted"));
            return StepState::Done;
        });

        // S4 [W2b]: LOADED into the Bard's HELD inventory: A at its free home (HOME), B homed at S1's item's place (MOVED to the first free place), C with no
        // home (MOVED); every object UNCHANGED (design check M4) and the invariant holds
        AddW2Step("S4.held", [this](Player* player)
        {
            std::vector<uint8> const free = W2bFreeBackpack(player, 2);
            if (free.size() < 3)
            {
                _failDetail = Acore::StringFormat("precondition: the Bard's backpack has {} free places (want 3)", uint32(free.size()));
                return StepState::Fail;
            }
            std::vector<ObjectGuid::LowType> g;
            if (!W2bMake(player, { _w2.norrathItem, _w2.norrathItem, _w2.norrathItem }, g))
            {
                _failDetail = "precondition: the source items cannot be written";
                return StepState::Fail;
            }
            uint8 const heldSlot = uint8(INVENTORY_SLOT_ITEM_START + _w2.heldItemSlot);
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, free[1]), W2bItem(g[1], 0, heldSlot), W2bItem(g[2], 0, 0) });
            std::string places;
            bool placesOk = run.prepared && run.committed && run.mode == MW_ADOPT_MODE_LOADED && run.placed.size() == 3;
            uint8 const wantSlot[3] = { free[1], free[0], free[2] };
            MWClassInventoryAdoptOutcome const wantOutcome[3] = { MW_ADOPT_HOME, MW_ADOPT_MOVED, MW_ADOPT_MOVED };
            for (uint8 i = 0; i < 3; ++i)
            {
                Item* item = nullptr;
                uint8 const inventory = W2InventoryOf(player, g[i], &item);
                bool const ok = placesOk && run.placed[i].outcome == wantOutcome[i] && run.placed[i].bagGuid == 0 && run.placed[i].slot == wantSlot[i] && inventory == 2 &&
                    item && uint32(item->GetSlot()) + INVENTORY_SLOT_ITEM_START == wantSlot[i] && item->GetState() == ITEM_UNCHANGED;
                placesOk = placesOk && ok;
                places += Acore::StringFormat("{}{} in inventory {} at {} state {} (want slot {}){}", i ? "; " : "", g[i], uint32(inventory),
                    item ? uint32(item->GetSlot()) + INVENTORY_SLOT_ITEM_START : 0u, item ? uint32(item->GetState()) : 255u, uint32(wantSlot[i]), ok ? "" : " BAD");
                _w2b.adopted[g[i]] = 2;
            }
            std::string const breaches = W2bBreaches(player);
            Record("S4.held", placesOk && breaches.empty(), Acore::StringFormat("Prepare {}; placed {}; {}; invariant {}", run.prepared ? "OK" : run.text,
                W2bPlacedText(run.placed), places, breaches.empty() ? "holds" : breaches));
            return StepState::Done;
        });
        AddSave("S4");
        AddW2Step("S4.rows", [this](Player* player)
        {
            std::vector<MWClassInventoryRow> rows;
            std::string refusal;
            std::vector<std::string> bad;
            for (auto const& [guid, inventory] : _w2b.adopted)
            {
                Item* item = nullptr;
                W2InventoryOf(player, guid, &item);
                std::string const want = item ? Acore::StringFormat("{}@5,8:0:{}", guid, uint32(item->GetSlot()) + INVENTORY_SLOT_ITEM_START) : std::string("?");
                std::string const got = W2bRows({ guid });
                if (got != want)
                    bad.push_back(Acore::StringFormat("want {} got {}", want, got));
            }
            std::string text;
            for (std::string const& b : bad)
                text += (text.empty() ? "" : "; ") + b;
            Record("S4.rows", bad.empty(), bad.empty() ? Acore::StringFormat("{} rows as placed, after the save", uint32(_w2b.adopted.size())) : text);
            return StepState::Done;
        });

        // S5 [W2b]: LOADED into the SELECTED Bard: a bag at a free stock bag place (design check M1: its effects on, as the exchange puts them on), an item in
        // it, an item with no home; then Shared selected again
        AddW2bSelect("S5.select2", 2);
        AddW2Step("S5.selected", [this](Player* player)
        {
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && _w2b.s5BagPlace == MW_CARRIED_BAG_PLACES; ++n)
                if (!player->GetItemByPos(INVENTORY_SLOT_BAG_0, uint8(INVENTORY_SLOT_BAG_START + n)) && !player->IsCarriedPlaceReserved(2, 0, uint8(INVENTORY_SLOT_BAG_START + n)))
                    _w2b.s5BagPlace = n;
            if (_w2b.s5BagPlace == MW_CARRIED_BAG_PLACES)
            {
                _failDetail = "precondition: the selected Bard has no free bag place";
                return StepState::Fail;
            }
            std::vector<ObjectGuid::LowType> g;
            if (!W2bMake(player, { _w2.norrathBag, _w2.norrathItem, _w2.norrathItem }, g))
            {
                _failDetail = "precondition: the source items cannot be written";
                return StepState::Fail;
            }
            uint8 const bagSlot = uint8(INVENTORY_SLOT_BAG_START + _w2b.s5BagPlace);
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, bagSlot), W2bItem(g[1], g[0], 0), W2bItem(g[2], 0, 0) });
            Item* bag = player->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot);
            Item* inBag = player->GetItemByPos(bagSlot, 0);
            Item* third = nullptr;
            uint8 const thirdInventory = W2InventoryOf(player, g[2], &third);
            bool const bagOk = bag && bag->GetGUID().GetCounter() == g[0] && bag->ToBag() && bag->GetState() == ITEM_UNCHANGED;
            bool const inBagOk = inBag && inBag->GetGUID().GetCounter() == g[1] && inBag->GetState() == ITEM_UNCHANGED;
            bool const thirdOk = third && thirdInventory == 2 && run.placed.size() == 3 && run.placed[2].outcome == MW_ADOPT_MOVED && third->GetState() == ITEM_UNCHANGED;
            std::string const breaches = W2bBreaches(player);
            for (ObjectGuid::LowType guid : g)
                _w2b.adopted[guid] = 2;
            Record("S5.selected", run.prepared && run.committed && run.mode == MW_ADOPT_MODE_LOADED && bagOk && inBagOk && thirdOk && breaches.empty(),
                Acore::StringFormat("Prepare {}; placed {}; bag at stock slot {}: {}; its place 0: {}; the item with no home in inventory {}{}; invariant {}",
                    run.prepared ? "OK" : run.text, W2bPlacedText(run.placed), uint32(bagSlot), bagOk ? "the bag, UNCHANGED" : "BAD", inBagOk ? "the item" : "BAD",
                    uint32(thirdInventory), thirdOk ? "" : " BAD", breaches.empty() ? "holds" : breaches));
            return StepState::Done;
        });
        AddW2bSelect("S5.select0", MW_CARRIED_INVENTORY_SHARED);

        // S7 [W2b] (PLAN.md S7, design check M6): a commit that fails (a row planted at the planned place between Prepare and the transaction: error 1062 in
        // the server log, EXPECTED) drops the plan with nothing in memory changed; the plant deleted and read back in the same step; then the adoption again
        AddW2Step("S7.commitfails", [this](Player* player)
        {
            std::vector<uint8> const free = W2bFreeBackpack(player, 2);
            std::vector<ObjectGuid::LowType> g;
            if (free.empty() || !W2bMake(player, { _w2.norrathItem }, g))
            {
                _failDetail = "precondition: no free Bard backpack place, or the source item cannot be written";
                return StepState::Fail;
            }
            std::string const dbBefore = W2bDbDigest();
            std::string const memBefore = W2bMemDigest(player);
            ObjectGuid::LowType const plantGuid = sObjectMgr->GetGenerator<HighGuid::Item>().Generate();
            std::string planted = "-";
            W2bRun const failed = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, free[0]) }, [&]
            {
                CharacterDatabase.DirectExecute(Acore::StringFormat("INSERT INTO mw_character_inventory (guid, world, class_key, bag, slot, item) VALUES ({}, 5, 8, 0, {}, {})",
                    _target.guid, uint32(free[0]), plantGuid));
                planted = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_inventory WHERE item = {}", plantGuid));
            });
            bool const memSame = W2bMemDigest(player) == memBefore;
            CharacterDatabase.DirectExecute(Acore::StringFormat("DELETE FROM mw_character_inventory WHERE guid = {} AND item = {}", _target.guid, plantGuid));
            std::string const unplanted = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM mw_character_inventory WHERE item = {}", plantGuid));
            bool const dbSame = W2bDbDigest() == dbBefore;
            W2bRun const again = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, free[0]) });
            Item* item = nullptr;
            uint8 const inventory = W2InventoryOf(player, g[0], &item);
            _w2b.adopted[g[0]] = 2;
            Record("S7.commitfails", failed.prepared && !failed.committed && planted == "1" && unplanted == "0" && memSame && dbSame && again.prepared && again.committed &&
                inventory == 2 && item && item->GetState() == ITEM_UNCHANGED, Acore::StringFormat("first: Prepare {}, plant (row of item {} at 5,8 bag 0 slot {}) read back {} "
                "(want 1), commit {} (want false); memory {}; plant deleted, read back {} (want 0); database {}; again: Prepare {}, commit {}; item {} in inventory {}",
                failed.prepared ? "OK" : failed.text, plantGuid, uint32(free[0]), planted, failed.committed ? "true" : "false", memSame ? "unchanged" : "CHANGED", unplanted, dbSame ? "unchanged" : "CHANGED", again.prepared ? "OK" : again.text,
                again.committed ? "true" : "false", g[0], uint32(inventory)));
            return StepState::Done;
        });

        // S8 [W2b]: UNSAVED: a new place in the Bard not saved yet (W2.3 of an item that does not stack, so it cannot merge) makes memory and the rows
        // differ; nothing changes; after the save, Prepare again is OK
        AddW2Step("S8.unsaved", [this](Player* player)
        {
            Item* stored = nullptr;
            std::string storeRefusal;
            InventoryResult const result = _w2b.plainItem ? W2Store(player, 2, _w2b.plainItem, 1, -1, &stored, storeRefusal) : EQUIP_ERR_ITEM_NOT_FOUND;
            std::vector<ObjectGuid::LowType> g;
            if (result != EQUIP_ERR_OK || !stored || !W2bMake(player, { _w2.norrathItem }, g))
            {
                _failDetail = Acore::StringFormat("precondition: the unsaved store into the Bard: result {} ({}), or the source item cannot be written", uint32(result),
                    storeRefusal);
                return StepState::Fail;
            }
            _w2b.adopted[stored->GetGUID().GetCounter()] = 2;
            _w2b.carry = g;
            std::string const dbBefore = W2bDbDigest();
            std::string const memBefore = W2bMemDigest(player);
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, 0) });
            bool const same = W2bDbDigest() == dbBefore && W2bMemDigest(player) == memBefore;
            Record("S8.unsaved", !run.prepared && run.refusal == MW_ADOPT_UNSAVED && same, Acore::StringFormat("after a move not saved: refusal {} (want {} UNSAVED): {}; database "
                "and memory {}", uint32(run.refusal), uint32(MW_ADOPT_UNSAVED), run.text, same ? "unchanged" : "CHANGED"));
            return StepState::Done;
        });
        AddSave("S8");
        AddW2Step("S8.saved", [this](Player* player)
        {
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(_w2b.carry[0], 0, 0) });
            uint8 const inventory = W2InventoryOf(player, _w2b.carry[0]);
            _w2b.adopted[_w2b.carry[0]] = 2;
            Record("S8.saved", run.prepared && run.committed && inventory == 2, Acore::StringFormat("after the save: Prepare {}, commit {}; item {} in inventory {}",
                run.prepared ? "OK" : run.text, run.committed ? "true" : "false", _w2b.carry[0], uint32(inventory)));
            _w2b.carry.clear();
            return StepState::Done;
        });

        // S8b [W2b] (design check S8b): W2.3 merges into a stack (the item CHANGED in place, its row unchanged): not UNSAVED; the adoption, the save, the rows
        AddW2Step("S8b.merge", [this](Player* player)
        {
            std::string const memBefore = W2bMemDigest(player);
            Item* stored = nullptr;
            std::string refusal;
            InventoryResult const result = W2Store(player, 2, _w2.norrathItem, 1, -1, &stored, refusal);
            ObjectGuid::LowType const storedGuid = stored ? stored->GetGUID().GetCounter() : 0;
            bool const merged = result == EQUIP_ERR_OK && stored && memBefore.find(Acore::StringFormat(" {}:2:", storedGuid)) != std::string::npos && stored->GetCount() > 1 &&
                stored->GetState() == ITEM_CHANGED;
            std::vector<ObjectGuid::LowType> g;
            if (!W2bMake(player, { _w2.norrathItem }, g))
            {
                _failDetail = "precondition: the source item cannot be written";
                return StepState::Fail;
            }
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, 0) });
            _w2b.adopted[g[0]] = 2;
            _w2b.carry = { storedGuid, g[0] };
            Record("S8b.merge", merged && run.prepared && run.committed, Acore::StringFormat("W2.3: result {} ({}), item {} count {} state {} ({}); the adoption: Prepare {}, "
                "commit {}, placed {}", uint32(result), refusal, storedGuid, stored ? stored->GetCount() : 0, stored ? uint32(stored->GetState()) : 255u,
                merged ? "merged into a stack it had, CHANGED" : "NOT a merge", run.prepared ? "OK" : run.text, run.committed ? "true" : "false", W2bPlacedText(run.placed)));
            return StepState::Done;
        });
        AddSave("S8b");
        AddW2Step("S8b.rows", [this](Player* player)
        {
            Item* stack = nullptr;
            Item* adopted = nullptr;
            W2InventoryOf(player, _w2b.carry[0], &stack);
            W2InventoryOf(player, _w2b.carry[1], &adopted);
            std::string const count = QueryValue(Acore::StringFormat("SELECT count FROM item_instance WHERE guid = {}", _w2b.carry[0]));
            std::string const want = adopted ? Acore::StringFormat("{}@5,8:0:{}", _w2b.carry[1], uint32(adopted->GetSlot()) + INVENTORY_SLOT_ITEM_START) : std::string("?");
            std::string const got = W2bRows({ _w2b.carry[1] });
            Record("S8b.rows", stack && count == std::to_string(stack->GetCount()) && got == want, Acore::StringFormat("the stack's saved count {} (memory {}); the adopted "
                "item's row {} (want {})", count, stack ? stack->GetCount() : 0, got, want));
            _w2b.carry.clear();
            return StepState::Done;
        });

        // S9 [W2b] (D2): two list items name one home: LOADED, the first HOME and the second MOVED; ROWS, WAIT "items N and M name one home"
        AddW2Step("S9.onehome", [this](Player* player)
        {
            std::vector<uint8> const free = W2bFreeBackpack(player, 2);
            std::vector<ObjectGuid::LowType> g, r;
            if (free.size() < 2 || !W2bMake(player, { _w2.norrathItem, _w2.norrathItem }, g) || !W2bMake(player, { _w2.norrathItem, _w2.norrathItem }, r))
            {
                _failDetail = "precondition: fewer than 2 free Bard backpack places, or the source items cannot be written";
                return StepState::Fail;
            }
            W2bRun const loaded = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, free[1]), W2bItem(g[1], 0, free[1]) });
            bool const loadedOk = loaded.prepared && loaded.committed && loaded.placed.size() == 2 && loaded.placed[0].outcome == MW_ADOPT_HOME &&
                loaded.placed[0].slot == free[1] && loaded.placed[1].outcome == MW_ADOPT_MOVED && loaded.placed[1].slot == free[0];
            _w2b.adopted[g[0]] = 2;
            _w2b.adopted[g[1]] = 2;
            std::string const dbBefore = W2bDbDigest();
            W2bRun const rows = W2bAdopt(player, W2Norrath7(), { W2bItem(r[0], 0, 24), W2bItem(r[1], 0, 24) });
            bool const rowsOk = !rows.prepared && rows.refusal == MW_ADOPT_WAIT && rows.text.find("name one home") != std::string::npos && W2bDbDigest() == dbBefore;
            bool const unmade = W2bUnmake(r);
            Record("S9.onehome", loadedOk && rowsOk && unmade, Acore::StringFormat("LOADED: placed {} (want HOME at {}, MOVED to {}); ROWS: refusal {}: {} (database {}); "
                "source rows {}", W2bPlacedText(loaded.placed), uint32(free[1]), uint32(free[0]), uint32(rows.refusal), rows.text, rowsOk ? "unchanged" : "?",
                unmade ? "deleted again" : "NOT deleted"));
            return StepState::Done;
        });

        // S9b [W2b] (review W2b SHOULD 1, design check M4's prior-state branch): S1's held bag (the first bag the first-free search reaches) changed and not
        // saved (its text, ITEM_CHANGED), then items with no home: the backpack's free places first, the last into that bag.  After Finish the bag is still
        // CHANGED and queued (not reset to UNCHANGED); after the save its text and the item's row are in the database; after the relog (W2b.relog) both
        AddW2Step("S9b.m4", [this](Player* player)
        {
            Bag* bag = nullptr;
            uint8 bagPlace = MW_CARRIED_BAG_PLACES;
            for (uint8 n = 0; n < MW_CARRIED_BAG_PLACES && !bag; ++n)
            {
                if (Bag* candidate = player->GetBagByPos(Player::GetCarriedBagAddress(2, n)))
                {
                    bag = candidate;
                    bagPlace = n;
                }
            }
            if (!bag || bag->GetGUID().GetCounter() != _w2.heldBag)
            {
                _failDetail = Acore::StringFormat("precondition: the Bard's first held bag is {} at bag place {} (want S1's bag {})", bag ? bag->GetGUID().GetCounter() : 0,
                    uint32(bagPlace), _w2.heldBag);
                return StepState::Fail;
            }
            uint8 freeInBag = MAX_BAG_SIZE;
            for (uint32 j = 0; j < bag->GetBagSize() && freeInBag == MAX_BAG_SIZE; ++j)
                if (!bag->GetItemByPos(uint8(j)) && !player->IsCarriedPlaceReserved(2, _w2.heldBag, uint8(j)))
                    freeInBag = uint8(j);
            std::size_t const backpackFree = W2bFreeBackpack(player, 2).size();
            std::vector<uint32> entries(backpackFree + 1, _w2.norrathItem);
            std::vector<ObjectGuid::LowType> g;
            if (freeInBag == MAX_BAG_SIZE || !W2bMake(player, entries, g))
            {
                _failDetail = "precondition: S1's bag has no free place, or the source items cannot be written";
                return StepState::Fail;
            }
            _w2b.m4Bag = _w2.heldBag;
            _w2b.m4Text = Acore::StringFormat("W2b M4 run {}", _runId);
            bag->SetText(_w2b.m4Text);
            bag->SetState(ITEM_CHANGED, player);
            bool const markedQueued = bag->GetState() == ITEM_CHANGED && bag->IsInUpdateQueue();
            std::vector<MWClassInventoryAdoptItem> list;
            for (ObjectGuid::LowType guid : g)
                list.push_back(W2bItem(guid, 0, 0));
            W2bRun const run = W2bAdopt(player, W2Bard(), list);
            _w2b.m4Item = g.back();
            _w2b.m4Slot = freeInBag;
            for (ObjectGuid::LowType guid : g)
                _w2b.adopted[guid] = 2;
            bool const lastInBag = run.placed.size() == g.size() && run.placed.back().outcome == MW_ADOPT_MOVED && run.placed.back().bagGuid == _w2.heldBag &&
                run.placed.back().slot == freeInBag;
            Item* inBag = bag->GetItemByPos(freeInBag);
            bool const stored = inBag && inBag->GetGUID().GetCounter() == _w2b.m4Item && inBag->GetState() == ITEM_UNCHANGED;
            bool const bagQueued = bag->GetState() == ITEM_CHANGED && bag->IsInUpdateQueue();
            Record("S9b.m4", markedQueued && run.prepared && run.committed && lastInBag && stored && bagQueued, Acore::StringFormat("bag {} at held bag place {} marked "
                "CHANGED ({}); {} items with no home ({} backpack places free): Prepare {}, commit {}, placed {}; item {} in the bag at place {}: {}; the bag after "
                "Finish: state {} queued {} (want {} queued: the prior CHANGED kept, design check M4)", _w2.heldBag, uint32(bagPlace), markedQueued ? "queued" : "NOT queued",
                uint32(g.size()), uint32(backpackFree), run.prepared ? "OK" : run.text, run.committed ? "true" : "false", W2bPlacedText(run.placed), _w2b.m4Item,
                uint32(freeInBag), stored ? "there, UNCHANGED" : "BAD", uint32(bag->GetState()), bag->IsInUpdateQueue() ? "yes" : "no", uint32(ITEM_CHANGED)));
            return StepState::Done;
        });
        AddSave("S9b");
        AddW2Step("S9b.rows", [this](Player* /*player*/)
        {
            std::string const text = QueryValue(Acore::StringFormat("SELECT text FROM item_instance WHERE guid = {}", _w2b.m4Bag));
            std::string const got = W2bRows({ _w2b.m4Item });
            std::string const want = Acore::StringFormat("{}@5,8:{}:{}", _w2b.m4Item, _w2b.m4Bag, uint32(_w2b.m4Slot));
            Record("S9b.rows", text == _w2b.m4Text && got == want, Acore::StringFormat("after the save: the bag's text \"{}\" (want \"{}\"); the item's row {} (want {})",
                text, _w2b.m4Text, got, want));
            return StepState::Done;
        });

        // S6 [W2b] (moved after S9: a full Bard would make the earlier steps mail): the Bard filled by W2.3, then two items with no home: MAILED, one mail
        // (from the character to itself, GM stationery, copied, 3650 days), its items in memory; item_instance's owner stays the character
        AddW2Step("S6.fill", [this](Player* player)
        {
            if (!_w2b.plainItem)
            {
                _failDetail = "precondition: no Norrath item that does not stack";
                return StepState::Fail;
            }
            uint32 filled = 0;
            InventoryResult result = EQUIP_ERR_OK;
            std::string refusal;
            for (uint32 i = 0; i < 200 && result == EQUIP_ERR_OK; ++i)
            {
                Item* stored = nullptr;
                refusal.clear();
                result = player->StoreNewItemInCarriedInventory(2, _w2b.plainItem, 1, -1, &stored, &refusal);
                filled += result == EQUIP_ERR_OK ? 1 : 0;
            }
            Info(Acore::StringFormat("S6: the Bard filled with {} items of {} (the last store: result {}, {})", filled, _w2b.plainItem, uint32(result), refusal));
            if (filled == 0 || result == EQUIP_ERR_OK)
            {
                _failDetail = Acore::StringFormat("precondition: the Bard is not full (last store result {}: {})", uint32(result), refusal);
                return StepState::Fail;
            }
            return StepState::Done;
        });
        AddSave("S6");                                      // the fill written: else Prepare's compare would refuse UNSAVED
        AddW2Step("S6.mailed", [this](Player* player)
        {
            std::vector<ObjectGuid::LowType> g;
            if (!W2bMake(player, { _w2.norrathItem, _w2.norrathItem }, g))
            {
                _failDetail = "precondition: the source items cannot be written";
                return StepState::Fail;
            }
            W2bRun const run = W2bAdopt(player, W2Bard(), { W2bItem(g[0], 0, 0), W2bItem(g[1], 0, 0) });
            bool const mailed = run.prepared && run.committed && run.mailIds.size() == 1 && run.placed.size() == 2 && run.placed[0].outcome == MW_ADOPT_MAILED &&
                run.placed[1].outcome == MW_ADOPT_MAILED;
            _w2b.s6Mail = run.mailIds.empty() ? 0 : run.mailIds[0];
            _w2b.s6Mailed = g;
            std::string const mailItems = QueryValue(Acore::StringFormat("SELECT GROUP_CONCAT(item_guid ORDER BY item_guid) FROM mail_items WHERE mail_id = {} AND receiver = {}",
                _w2b.s6Mail, _target.guid));
            std::string const owners = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE owner_guid = {} AND guid IN ({})", _target.guid, JoinLow(g)));
            bool const inMemory = player->GetMail(_w2b.s6Mail) && player->GetMItem(g[0]) && player->GetMItem(g[1]);
            Record("S6.mailed", mailed && mailItems == Acore::StringFormat("{},{}", std::min(g[0], g[1]), std::max(g[0], g[1])) && owners == "2" && inMemory, Acore::StringFormat("Prepare {}, commit {}, "
                "placed {}, mail {}; mail_items {} (want {}); owner the character: {} of 2; mail and items in memory: {}", run.prepared ? "OK" : run.text,
                run.committed ? "true" : "false", W2bPlacedText(run.placed), _w2b.s6Mail, mailItems, JoinLow(g), owners, inMemory ? "yes" : "NO"));
            return StepState::Done;
        });
        AddCheckMails("S6.mails", 1, 2, "W2b S6: the adoption's no-room mail");

        // S10 [W2b]: ERROR refusals, nothing written and nothing in memory changed: an item of another character (planted and deleted again in the same step,
        // design check M7), an item of the character's stock rows, a guid listed twice, a guid that does not exist
        AddW2Step("S10.errors", [this](Player* player)
        {
            std::string const other = QueryValue(Acore::StringFormat("SELECT MAX(guid) FROM characters WHERE guid <> {}", _target.guid));
            uint64 const foreignOwner = other == "-" ? uint64(_target.guid) + 1000000 : std::stoull(other);
            ObjectGuid::LowType const foreign = sObjectMgr->GetGenerator<HighGuid::Item>().Generate();
            std::string enchantments;
            for (uint32 i = 0; i < uint32(MAX_ENCHANTMENT_SLOT) * uint32(MAX_ENCHANTMENT_OFFSET); ++i)
                enchantments += "0 ";
            CharacterDatabase.DirectExecute(Acore::StringFormat("INSERT INTO item_instance (guid, itemEntry, owner_guid, creatorGuid, giftCreatorGuid, count, duration, charges, "
                "flags, enchantments, randomPropertyId, durability, playedTime, text) VALUES ({}, {}, {}, 0, 0, 1, 0, '0 0 0 0 0 ', 0, '{}', 0, 0, 0, '')", foreign,
                _w2.norrathItem, foreignOwner, enchantments));
            std::string const planted = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE guid = {} AND owner_guid = {}", foreign, foreignOwner));
            std::string const stockText = QueryValue(Acore::StringFormat("SELECT MIN(item) FROM character_inventory WHERE guid = {}", _target.guid));
            ObjectGuid::LowType const stock = stockText == "-" ? 0 : ObjectGuid::LowType(std::stoull(stockText));
            std::vector<ObjectGuid::LowType> twice;
            bool const made = W2bMake(player, { _w2.norrathItem }, twice);
            ObjectGuid::LowType const missing = sObjectMgr->GetGenerator<HighGuid::Item>().Generate();
            std::string const dbBefore = W2bDbDigest();
            std::string const memBefore = W2bMemDigest(player);
            W2bRun const a = W2bAdopt(player, W2Bard(), { W2bItem(foreign, 0, 0) });
            W2bRun const b = W2bAdopt(player, W2Bard(), { W2bItem(stock, 0, 0) });
            W2bRun const c = W2bAdopt(player, W2Bard(), { W2bItem(made ? twice[0] : 0, 0, 0), W2bItem(made ? twice[0] : 0, 0, 0) });
            W2bRun const d = W2bAdopt(player, W2Bard(), { W2bItem(missing, 0, 0) });
            bool const same = W2bDbDigest() == dbBefore && W2bMemDigest(player) == memBefore;
            CharacterDatabase.DirectExecute(Acore::StringFormat("DELETE FROM item_instance WHERE guid = {} AND owner_guid = {}", foreign, foreignOwner));
            std::string const unplanted = QueryValue(Acore::StringFormat("SELECT COUNT(*) FROM item_instance WHERE guid = {}", foreign));
            bool const unmade = W2bUnmake(twice);
            auto isError = [](W2bRun const& run) { return !run.prepared && run.refusal == MW_ADOPT_ERROR; };
            Record("S10.errors", planted == "1" && stock && made && isError(a) && isError(b) && isError(c) && isError(d) && same && unplanted == "0" && unmade,
                Acore::StringFormat("another character's item {} (owner {}, planted {}): {}; stock item {}: {}; listed twice {}: {}; missing {}: {}; database and memory {}; "
                "the plant read back {} (want 0), the source row {}", foreign, foreignOwner, planted, a.text, stock, b.text, made ? twice[0] : 0, c.text, missing, d.text,
                same ? "unchanged" : "CHANGED", unplanted, unmade ? "deleted again" : "NOT deleted"));
            return StepState::Done;
        });

        // The relog: every LOADED item placed is in its inventory again, the invariant holds, S6's mail and its items load
        AddSave("W2b");
        AddLogout("W2b");
        AddLogin("W2br");
        AddW2Step("W2b.relog", [this](Player* player)
        {
            std::string bad;
            for (auto const& [guid, inventory] : _w2b.adopted)
            {
                uint8 const now = W2InventoryOf(player, guid);
                if (now != inventory)
                    bad += Acore::StringFormat(" {} in {} (want {})", guid, uint32(now), uint32(inventory));
            }
            Mail* mail = player->GetMail(_w2b.s6Mail);
            bool const mailOk = mail && _w2b.s6Mailed.size() == 2 && player->GetMItem(_w2b.s6Mailed[0]) && player->GetMItem(_w2b.s6Mailed[1]) && mail->items.size() == 2;
            Item* m4Bag = nullptr;
            W2InventoryOf(player, _w2b.m4Bag, &m4Bag);
            Item* m4Item = m4Bag && m4Bag->ToBag() ? m4Bag->ToBag()->GetItemByPos(_w2b.m4Slot) : nullptr;
            bool const m4Ok = m4Bag && m4Bag->GetText() == _w2b.m4Text && m4Item && m4Item->GetGUID().GetCounter() == _w2b.m4Item;
            std::string const breaches = W2bBreaches(player);
            Record("W2b.relog", bad.empty() && mailOk && m4Ok && breaches.empty(), Acore::StringFormat("{} adopted items in their inventories{}; mail {}: {}; S9b: bag "
                "{} text \"{}\", item {} at its place {}: {}; invariant {}", uint32(_w2b.adopted.size()), bad.empty() ? "" : ": BAD" + bad, _w2b.s6Mail,
                mailOk ? "loaded with its 2 items" : "NOT loaded as sent", _w2b.m4Bag, m4Bag ? m4Bag->GetText() : std::string("-"), _w2b.m4Item, uint32(_w2b.m4Slot),
                m4Ok ? "both kept" : "BAD", breaches.empty() ? "holds" : breaches));
            return StepState::Done;
        });
        AddLogout("2");
        AddCheckItems("W2.items");
    }

    // ------------------------------------------------------------------------------------------------------------------------------------------
    uint32 _runId;
    MWSelfTestMgr::Target _target;
    std::vector<CaseDef const*> _cases;
    bool _restoreOnly;

    std::vector<Step> _steps;
    std::size_t _stepIdx = 0;
    bool _stepStarted = false;
    uint32 _stepStartMs = 0;
    std::string _failDetail;
    int32 _buildCase = -1;
    Kind _buildKind = Kind::Begin;

    WorldSession* _session = nullptr;
    uint32 _security = 0;
    bool _securityReported = false;
    bool _clientReadyPending = false;

    Schema _schema;
    std::unique_ptr<Snapshot> _snapshot;
    bool _snapshotTaken = false;
    bool _restoreFailed = false;
    std::string _restoreDetail;
    std::optional<TransactionCallback> _barrier;
    std::optional<TransactionCallback> _commit;

    std::map<std::string, State> _states;
    ItemReading _items0;
    std::set<uint64> _mails0;

    std::string _caseName;
    bool _caseFailed = false;
    uint32 _caseChecks = 0;
    uint32 _caseStartMs = 0;
    uint32 _casesPass = 0;
    uint32 _casesFail = 0;
    uint32 _checksPass = 0;
    uint32 _checksFail = 0;

    std::string _abortReason;
    bool _abortPending = false;
    bool _aborted = false;
    bool _finished = false;
    uint32 _runStartMs = 0;
    uint32 _readFailures0 = 0;
    FILE* _file = nullptr;
    std::vector<std::string> _summary;
};

// =================================================================================================================================================
// The manager
// =================================================================================================================================================

MWSelfTestMgr::MWSelfTestMgr() = default;
MWSelfTestMgr::~MWSelfTestMgr() = default;

MWSelfTestMgr* MWSelfTestMgr::instance()
{
    static MWSelfTestMgr mgr;
    return &mgr;
}

void MWSelfTestMgr::LoadConfig()
{
    _enabled = sConfigMgr->GetOption<bool>("MW.SelfTest.Enable", false, false);
    _configError.clear();
    _target = Target();
    std::string const list = sConfigMgr->GetOption<std::string>("MW.SelfTest.Characters", "", false);
    std::vector<std::string> triples;
    std::string token;
    for (char c : list)
    {
        if (c == ',' || c == ' ' || c == '\t' || c == ';')
        {
            if (!token.empty())
                triples.push_back(token);
            token.clear();
        }
        else
            token += c;
    }
    if (!token.empty())
        triples.push_back(token);

    if (triples.size() != 1)
        _configError = Acore::StringFormat("MW.SelfTest.Characters must name exactly one guid:name:account (phase 1); it names {}", triples.size());
    else
    {
        std::string const& triple = triples.front();
        std::size_t const a = triple.find(':');
        std::size_t const b = a == std::string::npos ? std::string::npos : triple.find(':', a + 1);
        try
        {
            if (a == std::string::npos || b == std::string::npos || triple.find(':', b + 1) != std::string::npos)
                throw std::invalid_argument("shape");
            _target.guid = uint32(std::stoul(triple.substr(0, a)));
            _target.name = triple.substr(a + 1, b - a - 1);
            _target.account = uint32(std::stoul(triple.substr(b + 1)));
            if (!_target.guid || !_target.account || _target.name.empty())
                throw std::invalid_argument("empty");
        }
        catch (std::exception const&)
        {
            _target = Target();
            _configError = Acore::StringFormat("MW.SelfTest.Characters: \"{}\" is not guid:name:account", triple);
        }
    }

    if (_enabled)
        LOG_INFO("server.mwselftest", "MWSelfTest: enabled (console and SOAP only){}", _configError.empty()
            ? Acore::StringFormat("; the character {} ({}) on account {}", _target.name, _target.guid, _target.account) : "; but " + _configError);
}

void MWSelfTestMgr::ListCases(std::vector<std::string>& out) const
{
    for (MWSelfTestRunner::CaseDef const& def : MWSelfTestRunner::Cases())
        out.push_back(Acore::StringFormat("  {}: {}", def.name, def.about));
    out.push_back("  all: every case above, in this order");
}

bool MWSelfTestMgr::StartRun(std::string const& what, std::vector<std::string>& out)
{
    if (!_enabled)
    {
        out.push_back("mwclass selftest: off (MW.SelfTest.Enable = 0 at startup)");
        return false;
    }
    if (!_configError.empty())
    {
        out.push_back("mwclass selftest: " + _configError);
        return false;
    }
    if (_runner)
    {
        out.push_back(Acore::StringFormat("mwclass selftest: run {} is still going (status, abort)", _runner->GetRunId()));
        return false;
    }
    std::vector<MWSelfTestRunner::CaseDef const*> cases;
    for (MWSelfTestRunner::CaseDef const& def : MWSelfTestRunner::Cases())
        if (what == "all" || what == def.name)
            cases.push_back(&def);
    if (cases.empty())
    {
        out.push_back(Acore::StringFormat("mwclass selftest: no case {} (list)", what));
        return false;
    }
    std::string const block = DevopsBlock();
    if (!block.empty())
    {
        out.push_back("mwclass selftest: refused: " + block);
        return false;
    }
    std::error_code ec;
    if (std::filesystem::exists(MarkerPath(_target.guid), ec))
    {
        out.push_back("mwclass selftest: refused: a run did not end: " + MarkerPath(_target.guid) + " is on disk. `.mwclass selftest restore` applies it; "
            "if the characters database was re-imported since, delete the file instead");
        return false;
    }
    if (sWorldSessionMgr->GetActiveAndQueuedSessionCount() != 0)
    {
        out.push_back(Acore::StringFormat("mwclass selftest: refused: {} sessions are open (phase 1 runs with nobody else connected)",
            sWorldSessionMgr->GetActiveAndQueuedSessionCount()));
        return false;
    }

    uint32 const runId = std::max<uint32>(_nextRunId, uint32(std::time(nullptr)));
    _nextRunId = runId + 1;
    _heldAccount = _target.account;             // logins on the account are refused from here until the runner is gone
    _runner = std::make_unique<MWSelfTestRunner>(*this, runId, _target, std::move(cases), false);
    out.push_back(Acore::StringFormat("mwclass selftest: run {} started ({}): MWST {} lines in Server.log (server.mwselftest) and {}run-{}.txt", runId, what, runId,
        MarkerDir(), runId));
    return true;
}

bool MWSelfTestMgr::StartRestore(std::vector<std::string>& out)
{
    if (!_enabled || !_configError.empty())
    {
        out.push_back("mwclass selftest: " + (_enabled ? _configError : std::string("off (MW.SelfTest.Enable = 0 at startup)")));
        return false;
    }
    if (_runner)
    {
        out.push_back(Acore::StringFormat("mwclass selftest: run {} is still going", _runner->GetRunId()));
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::exists(MarkerPath(_target.guid), ec))
    {
        out.push_back("mwclass selftest: no marker " + MarkerPath(_target.guid) + ": nothing to restore");
        return false;
    }
    std::string const block = DevopsBlock();
    if (!block.empty())
    {
        out.push_back("mwclass selftest: refused: " + block);
        return false;
    }
    if (sWorldSessionMgr->GetActiveAndQueuedSessionCount() != 0)
    {
        out.push_back(Acore::StringFormat("mwclass selftest: refused: {} sessions are open (phase 1 runs with nobody else connected)",
            sWorldSessionMgr->GetActiveAndQueuedSessionCount()));
        return false;
    }
    uint32 const runId = std::max<uint32>(_nextRunId, uint32(std::time(nullptr)));
    _nextRunId = runId + 1;
    _heldAccount = _target.account;
    _runner = std::make_unique<MWSelfTestRunner>(*this, runId, _target, std::vector<MWSelfTestRunner::CaseDef const*>(), true);
    out.push_back(Acore::StringFormat("mwclass selftest: run {}: restoring {}", runId, MarkerPath(_target.guid)));
    return true;
}

void MWSelfTestMgr::Status(std::vector<std::string>& out) const
{
    if (!_enabled)
    {
        out.push_back("mwclass selftest: off (MW.SelfTest.Enable = 0 at startup)");
        return;
    }
    if (!_configError.empty())
        out.push_back("mwclass selftest: " + _configError);
    if (_runner)
        _runner->StatusLines(out);
    else
        out.push_back("mwclass selftest: idle");
    for (std::string const& line : _lastSummary)
        out.push_back("mwclass selftest: last: " + line);
    std::error_code ec;
    if (_target.guid && std::filesystem::exists(MarkerPath(_target.guid), ec))
        out.push_back("mwclass selftest: a marker is on disk: " + MarkerPath(_target.guid) + (_runner ? "" : " (`.mwclass selftest restore` applies it; a run refuses while it is there)"));
}

bool MWSelfTestMgr::Abort(std::vector<std::string>& out)
{
    if (!_runner)
    {
        out.push_back("mwclass selftest: no run going");
        return false;
    }
    _runner->RequestAbort("abort asked from the console");
    out.push_back(Acore::StringFormat("mwclass selftest: run {}: aborting (the character is logged out without a save, then restored)", _runner->GetRunId()));
    return true;
}

void MWSelfTestMgr::OnStartup()
{
    // Nothing is written here (a standby process must not write, and the rig may have restored a fixture since the crash): only an explicit
    // `.mwclass selftest restore` applies a marker, and a run refuses while one is there
    std::error_code ec;
    if (_target.guid && std::filesystem::exists(MarkerPath(_target.guid), ec))
        LOG_WARN("server.mwselftest", "MWSelfTest: a run did not end: {} is on disk; `.mwclass selftest restore` applies it, and every run refuses until then. "
            "If the characters database was restored from a backup since, delete the file instead.", MarkerPath(_target.guid));
}

void MWSelfTestMgr::Update(uint32 diff)
{
    if (!_runner)
        return;
    _runner->Update(diff);
    if (_runner->Finished())
    {
        _lastSummary = _runner->Summary();
        _runner.reset();
        _heldAccount = 0;
    }
}

void MWSelfTestMgr::OnShutdown()
{
    if (!_runner)
        return;
    _runner->Shutdown();
    _runner.reset();
    _heldAccount = 0;
}

bool MWSelfTestMgr::RefusesLogin(uint32 accountId) const
{
    uint32 const held = _heldAccount.load();
    return held != 0 && held == accountId;
}
