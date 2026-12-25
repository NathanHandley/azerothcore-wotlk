/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "PlayerDump.h"
#include "AccountMgr.h"
#include "CharacterCache.h"
#include "Common.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "World.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

 // static data
enum GuidType : uint8
{
    // 32 bit long guids
    GUID_TYPE_ACCOUNT,
    GUID_TYPE_CHAR,
    GUID_TYPE_PET,
    GUID_TYPE_MAIL,
    GUID_TYPE_ITEM,

    // 64 bit long guids
    GUID_TYPE_EQUIPMENT_SET,

    // special types
    GUID_TYPE_NULL, // set to null

    // MergedWorlds (O-295)
    GUID_TYPE_ZERO,     // set to 0: an id of a NOT NULL column that points outside the dump (mod-rowow's family ids)
    GUID_TYPE_MODULE_ID // a module's own id: a new one per (kind, old id) from PlayerScript::OnPlayerDumpAllocateModuleId; 0 stays 0
};

// for RAII
struct FileCloser
{
    void operator()(FILE* f) const
    {
        if (f)
            fclose(f);
    }
};
typedef std::unique_ptr<FILE, FileCloser> FileHandle;

inline FileHandle GetFileHandle(char const* path, char const* mode)
{
    return FileHandle(fopen(path, mode), FileCloser());
}

struct BaseTable
{
    char const* TableName;
    char const* PrimaryKey;
    char const* PlayerGuid;

    GuidType StoredType;
};

BaseTable const BaseTables[] =
{
    { "character_pet",           "id",      "owner",      GUID_TYPE_PET           },
    { "mail",                    "id",      "receiver",   GUID_TYPE_MAIL          },
    { "item_instance",           "guid",    "owner_guid", GUID_TYPE_ITEM          },

    { "character_equipmentsets", "setguid", "guid",       GUID_TYPE_EQUIPMENT_SET }
};

// MergedWorlds (O-295): a dependent column beyond those of the table's type
struct DumpColumn
{
    char const* Name;
    GuidType Type;
    char const* ModuleIdKind = nullptr; // GUID_TYPE_MODULE_ID: the id space; the same kind shares one old -> new map in every table and column
};

struct DumpTable
{
    char const* Name;
    DumpTableType Type;
    // MergedWorlds (CORE-QUEUE 8a): a module's table, created by the module's own SQL.  Absent from the characters database, it is left out of
    // dumps and loads (one INFO line at startup) instead of stopping the server
    bool ModuleTable = false;
    // MergedWorlds (O-295): the WHERE column, when not the type's own: DTT_CHAR_TABLE's character guid column (remapped as GUID_TYPE_CHAR),
    // DTT_MODULE_ID_TABLE's module id column (default `guid` for both)
    char const* KeyColumn = nullptr;
    // MergedWorlds (O-295): DTT_MODULE_ID_TABLE: the module id kind of KeyColumn; its rows are those of the kind's collected ids (ModuleIdSources,
    // then PlayerScript::OnPlayerDumpCollectModuleIds); the kind must be in ModuleIdKinds
    char const* KeyModuleIdKind = nullptr;
    // MergedWorlds (O-295): more dependent columns (MarkDependentColumn)
    std::vector<DumpColumn> Columns = {};
};

DumpTable const DumpTables[] =
{
    { "characters",                     DTT_CHARACTER    },
    { "character_account_data",         DTT_CHAR_TABLE   },
    { "character_achievement",          DTT_CHAR_TABLE   },
    { "character_achievement_progress", DTT_CHAR_TABLE   },
    { "character_action",               DTT_CHAR_TABLE   },
    { "character_aura",                 DTT_CHAR_TABLE   },
    { "character_declinedname",         DTT_CHAR_TABLE   },
    { "character_equipmentsets",        DTT_EQSET_TABLE  },
    { "character_glyphs",               DTT_CHAR_TABLE   },
    { "character_homebind",             DTT_CHAR_TABLE   },
    { "character_inventory",            DTT_INVENTORY    },
    { "character_world_item",           DTT_WORLD_ITEM   }, // MergedWorlds world equipment: its items come with item_instance (by owner)
    { "character_pet",                  DTT_PET          },
    { "character_pet_declinedname",     DTT_PET          },
    { "character_queststatus",          DTT_CHAR_TABLE   },
    { "character_queststatus_daily",    DTT_CHAR_TABLE   },
    { "character_queststatus_weekly",   DTT_CHAR_TABLE   },
    { "character_queststatus_monthly",  DTT_CHAR_TABLE   },
    { "character_queststatus_seasonal", DTT_CHAR_TABLE   },
    { "character_queststatus_rewarded", DTT_CHAR_TABLE   },
    { "character_reputation",           DTT_CHAR_TABLE   },
    { "character_skills",               DTT_CHAR_TABLE   },
    { "character_spell",                DTT_CHAR_TABLE   },
    { "character_spell_cooldown",       DTT_CHAR_TABLE   },
    { "character_talent",               DTT_CHAR_TABLE   },
    { "mw_character",                   DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class",             DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_spell",       DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_skill",       DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_talent",      DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_glyphs",      DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_queststatus", DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_class_queststatus_rewarded", DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_combo_action",      DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_combo_aura",        DTT_CHAR_TABLE   }, // MergedWorlds class system
    { "mw_character_power",             DTT_CHAR_TABLE   }, // MergedWorlds powers (step P7): parked stock power values
    { "mw_character_world_set",         DTT_CHAR_TABLE   }, // MergedWorlds class system (stage 10 chunk 10.11): the remembered class set of each place
    { "mw_character_service_pick",      DTT_CHAR_TABLE   }, // MW-DEV 18.27 1A: the character service picks, landed at the next login (1C)
    { "mw_character_meta",              DTT_CHAR_TABLE   }, // MergedWorlds Meta Progression (30-M2a): state
    { "mw_character_meta_combo",        DTT_CHAR_TABLE   }, // MergedWorlds Meta Progression (30-M2a): one row per class combination copy
    { "mw_character_meta_node",         DTT_CHAR_TABLE   }, // MergedWorlds Meta Progression (30-M2a): held nodes per copy and spec
    { "mw_character_meta_source",       DTT_CHAR_TABLE   }, // MergedWorlds Meta Progression (30-M2a, 30-M13): astral sources done
    { "mw_character_identity",          DTT_CHAR_TABLE   }, // MergedWorlds research 18 chunk 18.3: the identity of each world (gender, flags)
    { "mw_character_world_position",    DTT_CHAR_TABLE   }, // MergedWorlds research 18 chunk 18.14: the last position in each world
    { "mw_character_appearance_learned", DTT_CHAR_TABLE  }, // MW-DEV 66c (transmog): the learned appearances (item entries, not item guids)
    { "mw_character_appearance_applied", DTT_CHAR_TABLE  }, // MW-DEV 66c (transmog): the applied looks per world and slot (66e)
    { "mw_character_equip_set",         DTT_CHAR_TABLE   }, // MW-DEV 67a: the equipment sets (choices per group id)
    { "mw_character_saved_pair",        DTT_CHAR_TABLE   }, // MW-DEV 68a: the saved class pairs
    { "mw_character_apparition",        DTT_CHAR_TABLE   }, // MergedWorlds 29-L T2: the Identity Apparition settings (one row or none)
    { "mw_character_outfit",            DTT_CHAR_TABLE   }, // MW-DEV 66c (transmog): the outfits per world (66e-2); icon is an item entry
    { "mw_character_outfit_slot",       DTT_CHAR_TABLE   }, // MW-DEV 66c (transmog): the outfits' slots (66e-2)
    { "mw_character_class_build",       DTT_CHAR_TABLE   }, // MergedWorlds class system (stage 6 chunk 6.4a): talent and glyph version toggles
    { "mw_character_class_pick",        DTT_CHAR_TABLE   }, // MergedWorlds class system (stage 6 chunk 6.4a): the pick order of each talent build
    { "mw_character_learned_spell",     DTT_CHAR_TABLE   }, // MergedWorlds class system (stage 6 chunk 6.1): the gated spells learned at all
    { "mw_character_combo_inventory",   DTT_WORLD_ITEM   }, // MergedWorlds class system: parked worn items, remapped as character_world_item's; they come with item_instance (by owner)
    { "mw_character_combo_equip_choice", DTT_CHAR_TABLE  }, // MergedWorlds class system (stage 8 chunk 8.1): the equipment choice of each group, per pair
    { "mw_character_inventory",         DTT_INVENTORY    }, // MergedWorlds class system (stage 9 chunk 9.1): the classes' carried inventories; guid, bag and item remapped as character_inventory's, the items come with item_instance (by owner)
    { "mod_everquest_character_aa",      DTT_CHAR_TABLE, true }, // MergedWorlds EverQuest AA (research 34 section 9.1, 34-A1): mod-everquest's, per class record
    { "mod_everquest_character_aa_rank", DTT_CHAR_TABLE, true }, // MergedWorlds EverQuest AA (research 34 section 9.1, 34-A1): mod-everquest's, the ranks bought
    // MW-DEV F1 (PLAN-F1-EQPDUMP Rev 0): mod-everquest's other character tables.  mod-everquest has no id of its own: every table is keyed by the
    // character guid (and eqclass, spell, ...), so no module id kind.  Its two per-account tables (mod_everquest_account_settings,
    // custom_unlocked_appearances) stay with the account.  The tether instance ids are copied as characters.instance_id is (only ever compared with
    // the player's own destination instance); class aura caster and item guids are copied as character_aura's are
    { "mod_everquest_character_settings",        DTT_CHAR_TABLE, true, nullptr, nullptr, { { "mentorshipPetNumber", GUID_TYPE_PET } } }, // 0 = no mentorship pet
    { "mod_everquest_characters",                DTT_CHAR_TABLE, true },
    { "mod_everquest_character_adventurer_loss", DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_action",    DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_aura",      DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_glyphs",    DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_inventory", DTT_INVENTORY,  true }, // guid, bag and item as character_inventory's; the items come with item_instance (by owner)
    { "mod_everquest_character_class_queststatus", DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_queststatus_rewarded", DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_skills",    DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_spell",     DTT_CHAR_TABLE, true },
    { "mod_everquest_character_class_talent",    DTT_CHAR_TABLE, true },
    { "mod_everquest_character_death_talent_level", DTT_CHAR_TABLE, true },
    { "mod_everquest_character_item_enchant_memory", DTT_CHAR_TABLE, true }, // itemEntry is a template
    { "mod_everquest_character_light_source",    DTT_CHAR_TABLE, true },     // itemEntry is a template
    { "mod_everquest_pet_death_talent_level",    DTT_CHAR_TABLE, true, "owner", nullptr, { { "petNumber", GUID_TYPE_PET } } }, // petNumber shares character_pet.id's map
    // MergedWorlds (O-295): mod-rowow's character tables.  First those keyed by the character guid; an identity column is a module id of kind
    // "rowow_identity" (slot 1's identity id is the character guid, the others mod-rowow's own); mod_rowow_world_identity.identity is a world code
    { "mod_rowow_identity_character",         DTT_CHAR_TABLE, true },
    { "mod_rowow_identity_job_history",       DTT_CHAR_TABLE, true },
    { "mod_rowow_identity_slot",              DTT_CHAR_TABLE, true, nullptr, nullptr, { { "identity", GUID_TYPE_MODULE_ID, "rowow_identity" } } },
    { "mod_rowow_class_identity",             DTT_CHAR_TABLE, true, nullptr, nullptr, { { "identity", GUID_TYPE_MODULE_ID, "rowow_identity" } } },
    { "mod_rowow_world_identity",             DTT_CHAR_TABLE, true },
    { "mod_rowow_world_identity_mode",        DTT_CHAR_TABLE, true },
    { "mod_rowow_identity_carried_migration", DTT_CHAR_TABLE, true, nullptr, nullptr, { { "identity", GUID_TYPE_MODULE_ID, "rowow_identity" } } },
    { "mod_rowow_identity_placement",         DTT_CHAR_TABLE, true, nullptr, nullptr, { { "identity", GUID_TYPE_MODULE_ID, "rowow_identity" } } },
    { "mod_rowow_homunculus",                 DTT_CHAR_TABLE, true, "CharacterGUID" },
    { "mod_rowow_mercenary",                  DTT_CHAR_TABLE, true, "CharacterGUID" },
    { "mod_rowow_mercenary_owner",            DTT_CHAR_TABLE, true, "CharacterGUID" },
    // Selected by PetID (kind "rowow_pet", whose ids only mod-rowow's collector gives: the pets of the character's eggs and its hatched pets).
    // OwnerGUID is the IDENTITY that last tamed, saved or hatched the pet (Lane RO): an egg traded in still names the seller's identity, which the
    // load finds outside the dump's identity set (inDumpSet false) and mod-rowow adopts (T817).  The egg's enchant: OnPlayerDumpLoaded
    { "mod_rowow_pet",                        DTT_MODULE_ID_TABLE, true, "PetID",    "rowow_pet",      { { "OwnerGUID", GUID_TYPE_MODULE_ID, "rowow_identity" } } },
    // MergedWorlds (O-295): mod-rowow's tables keyed by an identity id.  Their items are the character's (owner_guid): they come with item_instance
    { "mod_rowow_identity",                   DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_action",            DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_cart",              DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_equipment",         DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity", { { "item_guid", GUID_TYPE_ITEM } } },
    { "mod_rowow_identity_family",            DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity",
        { { "partner_id", GUID_TYPE_ZERO }, { "father_id", GUID_TYPE_ZERO }, { "mother_id", GUID_TYPE_ZERO }, { "child_id", GUID_TYPE_ZERO } } },
    { "mod_rowow_identity_memo",              DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_quest",             DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_skill",             DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_status",            DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_tether",            DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_variable",          DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity" },
    { "mod_rowow_identity_stowed_item",       DTT_MODULE_ID_TABLE, true, nullptr,    "rowow_identity", { { "item_guid", GUID_TYPE_ITEM } } },
    { "mod_rowow_identity_carried_pending",   DTT_MODULE_ID_TABLE, true, "identity", "rowow_identity", { { "item", GUID_TYPE_ITEM } } },
    // MW-DEV COH-PDUMP (PLAN-COH-PDUMP Rev 0): mod-cityofheroes' character tables.  A hero id is a module id of kind "coh_hero": the character's
    // first hero is its guid, a later one is mod-cityofheroes' own (its counter, from 0x40000000, below 0x80000000).  First those keyed by the
    // character guid; a task force reward still owed gets a new row id (the task force id is kept: owed rewards are matched by it at login).
    // A task force's membership and the task force itself are not carried (a loaded character is on no team; PLAN Q2)
    { "mod_cityofheroes_character",           DTT_CHAR_TABLE, true, nullptr, nullptr, { { "hero_in_use", GUID_TYPE_MODULE_ID, "coh_hero" } } },
    { "mod_cityofheroes_character_money",     DTT_CHAR_TABLE, true },
    { "mod_cityofheroes_hero",                DTT_CHAR_TABLE, true, nullptr, nullptr, { { "hero_id", GUID_TYPE_MODULE_ID, "coh_hero" } } },
    { "mod_cityofheroes_identity_costume",    DTT_CHAR_TABLE, true },
    { "mod_cityofheroes_identity_pet",        DTT_CHAR_TABLE, true },
    { "mod_cityofheroes_mission_return",      DTT_CHAR_TABLE, true },
    { "mod_cityofheroes_taskforce_reward",    DTT_CHAR_TABLE, true, nullptr, nullptr, { { "id", GUID_TYPE_NULL } } },
    // MW-DEV COH-PDUMP: those keyed by a hero id (a story key too is a hero id here; a task force's key, from 0x80000000, is never collected)
    { "mod_cityofheroes_identity",            DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_action",     DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_badge",      DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_badge_stat", DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_boost",      DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_form",       DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_auto_power", DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_bar_power",  DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" }, // T1566
    { "mod_cityofheroes_identity_incarnate",  DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_power",      DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_power_cust", DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_reward_choice", DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_slot",       DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_identity_temp_power", DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_arc",           DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_clue",          DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_contact",       DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_issued",        DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_souvenir",      DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_task",          DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mod_cityofheroes_story_token",         DTT_MODULE_ID_TABLE, true, nullptr, "coh_hero" },
    { "mail",                           DTT_MAIL         },
    { "mail_items",                     DTT_MAIL_ITEM    }, // must be after mail
    { "pet_aura",                       DTT_PET_TABLE    }, // must be after character_pet
    { "pet_spell",                      DTT_PET_TABLE    }, // must be after character_pet
    { "pet_spell_cooldown",             DTT_PET_TABLE    }, // must be after character_pet
    { "item_instance",                  DTT_ITEM         }, // must be after character_inventory and mail_items
    { "character_gifts",                DTT_ITEM_GIFT    }  // must be after item_instance
};

uint32 const DUMP_TABLE_COUNT = std::extent<decltype(DumpTables)>::value;

// MergedWorlds (O-295 Rev 3): every module id kind, in the order a dump collects them: PlayerScript::OnPlayerDumpCollectModuleIds is asked once per
// kind in this order, after the ModuleIdSources pass, and sees the sets of the kinds before it complete (mod-rowow's pets come from its identities)
char const* const ModuleIdKinds[] =
{
    "rowow_identity",
    "rowow_pet",
    "coh_hero" // MW-DEV COH-PDUMP: mod-cityofheroes' hero ids
};

// MergedWorlds (O-295): where a dump finds a character's module ids of a kind, for the DTT_MODULE_ID_TABLE rows of that kind: the values of Column
// in the rows of Table (a DumpTables table) whose PlayerGuid column is the character's guid.  0 is never an id.  A source in an absent table gives none.
// A load reads the same sources from the dump's rows to tell the character's own ids from foreign ones (PlayerDumpIdMaps::DumpModuleIds)
struct ModuleIdSource
{
    char const* Kind;
    char const* Table;
    char const* Column;
    char const* PlayerGuid;
};

ModuleIdSource const ModuleIdSources[] =
{
    { "rowow_identity", "characters",                   "guid",     "guid" }, // slot 1's identity is the character guid
    { "rowow_identity", "mod_rowow_identity_slot",      "identity", "guid" },
    { "rowow_identity", "mod_rowow_class_identity",     "identity", "guid" },
    { "rowow_identity", "mod_rowow_identity_placement", "identity", "guid" },
    { "rowow_identity", "mod_rowow_identity_carried_migration", "identity", "guid" }, // a cut marker can name an identity no other source does
    { "coh_hero",       "characters",                   "guid",     "guid" }, // MW-DEV COH-PDUMP: the first hero is the character guid
    { "coh_hero",       "mod_cityofheroes_hero",        "hero_id",  "guid" }  // MW-DEV COH-PDUMP: and its later heroes
};

// helper class to dump sql queries to a printable string
class StringTransaction
{
public:
    StringTransaction() : _buf() { }

    void Append(char const* sql)
    {
        std::ostringstream oss;
        oss << sql << '\n';
        _buf += oss.str();
    }

    char const* GetBuffer() const
    {
        return _buf.c_str();
    }

private:
    std::string _buf;
};

// dynamic data, loaded at startup
struct TableField
{
    std::string FieldName;

    GuidType FieldGuidType = GUID_TYPE_ACCOUNT;
    bool IsDependentField = false;
    std::string ModuleIdKind; // MergedWorlds (O-295): GUID_TYPE_MODULE_ID's kind
};

struct TableStruct
{
    std::string TableName;
    std::string WhereFieldName;
    std::vector<TableField> TableFields;

    // for lookup
    std::unordered_map<std::string /*fieldName*/, int32 /*index*/> FieldIndices;

    // MergedWorlds (CORE-QUEUE 8a): a module table (DumpTable::ModuleTable) not in the database.  Kept in CharacterTables so its index still pairs
    // with DumpTables'; dumps write nothing of it and loads skip its lines
    bool Absent = false;
};

std::vector<TableStruct> CharacterTables;

inline bool StringsEqualCaseInsensitive(std::string const& left, std::string const& right)
{
    std::string upperLeftString = left;
    bool leftResult = Utf8ToUpperOnlyLatin(upperLeftString);
    ASSERT(leftResult);

    std::string upperRightString = right;
    bool rightResult = Utf8ToUpperOnlyLatin(upperRightString);
    ASSERT(rightResult);

    return upperLeftString == upperRightString;
}

inline auto FindColumnByName(TableStruct& tableStruct, std::string const& columnName) -> decltype(tableStruct.TableFields.begin())
{
    return std::find_if(tableStruct.TableFields.begin(), tableStruct.TableFields.end(), [columnName](TableField const& tableField) -> bool
    {
        return StringsEqualCaseInsensitive(tableField.FieldName, columnName);
    });
}

inline int32 GetColumnIndexByName(TableStruct const& tableStruct, std::string const& columnName)
{
    auto itr = tableStruct.FieldIndices.find(columnName);
    if (itr == tableStruct.FieldIndices.end())
        return -1;

    return itr->second;
}

inline void MarkDependentColumn(TableStruct& tableStruct, std::string const& columnName, GuidType dependentType, char const* moduleIdKind = nullptr)
{
    // MergedWorlds (O-295): a module id needs its kind
    if (dependentType == GUID_TYPE_MODULE_ID && (!moduleIdKind || !*moduleIdKind))
    {
        LOG_FATAL("server.loading", "Column `{}` in table `{}` marked as a module id without a kind, please check DumpTables", columnName, tableStruct.TableName);
        ABORT();
        return;
    }

    auto itr = FindColumnByName(tableStruct, columnName);
    if (itr == tableStruct.TableFields.end())
    {
        LOG_FATAL("server.loading", "Column `{}` declared in table `{}` marked as dependent but doesn't exist, PlayerDump will not work properly, please update table definitions",
            columnName, tableStruct.TableName);
        ABORT();
        return;
    }

    if (itr->IsDependentField)
    {
        LOG_FATAL("server.loading", "Attempt to mark column `{}` in table `{}` as dependent column but already marked! please check your code.",
            columnName, tableStruct.TableName);
        ABORT();
        return;
    }

    itr->IsDependentField = true;
    itr->FieldGuidType = dependentType;
    if (dependentType == GUID_TYPE_MODULE_ID)
        itr->ModuleIdKind = moduleIdKind;
}

inline void MarkWhereField(TableStruct& tableStruct, std::string const& whereField)
{
    ASSERT(tableStruct.WhereFieldName.empty());

    auto whereFieldItr = FindColumnByName(tableStruct, whereField);
    if (whereFieldItr == tableStruct.TableFields.end())
    {
        LOG_FATAL("server.loading", "Column name `{}` set as 'WHERE' column for table `{}` doesn't exist. PlayerDump won't work properly",
            whereField, tableStruct.TableName);
        ABORT();
        return;
    }

    tableStruct.WhereFieldName = whereField;
}

inline void AssertBaseTable(BaseTable const& baseTable)
{
    auto itr = std::find_if(CharacterTables.begin(), CharacterTables.end(), [baseTable](TableStruct const& tableStruct) -> bool
    {
        return StringsEqualCaseInsensitive(tableStruct.TableName, baseTable.TableName);
    });

    ASSERT(itr != CharacterTables.end());

    auto columnItr = FindColumnByName(*itr, baseTable.PrimaryKey);
    ASSERT(columnItr != itr->TableFields.end());

    columnItr = FindColumnByName(*itr, baseTable.PlayerGuid);
    ASSERT(columnItr != itr->TableFields.end());
}

void PlayerDump::InitializeTables()
{
    uint32 oldMSTime = getMSTime();

    for (DumpTable const& dumpTable : DumpTables)
    {
        TableStruct t;
        t.TableName = dumpTable.Name;

        // MergedWorlds (CORE-QUEUE 8a): a module table is looked up first, so a missing one is not a failed DESC (an SQL error) or the ASSERT below.
        // Looked up once, at startup: the module's SQL comes with the database updater, which runs before this; SQL applied by hand to a running
        // server is seen at the next start
        if (dumpTable.ModuleTable && !CharacterDatabase.Query("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = '{}'", dumpTable.Name))
        {
            LOG_INFO("server.loading", ">> PlayerDump: module table `{}` is not in the characters database: player dumps leave it out", dumpTable.Name);
            t.Absent = true;
            t.WhereFieldName = "guid";
            CharacterTables.emplace_back(std::move(t));
            continue;
        }

        QueryResult result = CharacterDatabase.Query("DESC {}", dumpTable.Name);
        // prepared statement is correct (checked at startup) so table must exist
        ASSERT(result);

        int32 i = 0;
        do
        {
            std::string columnName = (*result)[0].Get<std::string>();
            t.FieldIndices.emplace(columnName, i++);

            TableField f;
            f.FieldName = columnName;

            bool toUpperResult = Utf8ToUpperOnlyLatin(columnName);
            ASSERT(toUpperResult);

            t.TableFields.emplace_back(std::move(f));
        } while (result->NextRow());

        switch (dumpTable.Type)
        {
        case DTT_CHARACTER:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_CHAR);
            MarkDependentColumn(t, "account", GUID_TYPE_ACCOUNT);

            MarkDependentColumn(t, "deleteInfos_Account", GUID_TYPE_NULL);
            MarkDependentColumn(t, "deleteInfos_Name", GUID_TYPE_NULL);
            MarkDependentColumn(t, "deleteDate", GUID_TYPE_NULL);
            break;
        case DTT_CHAR_TABLE:
        {
            // MergedWorlds (O-295): a module table may name its character guid column
            char const* keyColumn = dumpTable.KeyColumn ? dumpTable.KeyColumn : "guid";
            MarkWhereField(t, keyColumn);

            MarkDependentColumn(t, keyColumn, GUID_TYPE_CHAR);
            break;
        }
        case DTT_EQSET_TABLE:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_CHAR);
            MarkDependentColumn(t, "setguid", GUID_TYPE_EQUIPMENT_SET);

            // item0 - item18
            for (uint32 j = 0; j < EQUIPMENT_SLOT_END; ++j)
            {
                std::string itColumn = Acore::StringFormat("item{}", j);
                MarkDependentColumn(t, itColumn, GUID_TYPE_ITEM);
            }
            break;
        case DTT_INVENTORY:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_CHAR);
            MarkDependentColumn(t, "bag", GUID_TYPE_ITEM);
            MarkDependentColumn(t, "item", GUID_TYPE_ITEM);
            break;
        case DTT_WORLD_ITEM:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_CHAR);
            MarkDependentColumn(t, "item", GUID_TYPE_ITEM);
            break;
        case DTT_MAIL:
            MarkWhereField(t, "receiver");

            MarkDependentColumn(t, "id", GUID_TYPE_MAIL);
            MarkDependentColumn(t, "receiver", GUID_TYPE_CHAR);
            break;
        case DTT_MAIL_ITEM:
            MarkWhereField(t, "mail_id");

            MarkDependentColumn(t, "mail_id", GUID_TYPE_MAIL);
            MarkDependentColumn(t, "item_guid", GUID_TYPE_ITEM);
            MarkDependentColumn(t, "receiver", GUID_TYPE_CHAR);
            break;
        case DTT_ITEM:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_ITEM);
            MarkDependentColumn(t, "owner_guid", GUID_TYPE_CHAR);
            break;
        case DTT_ITEM_GIFT:
            MarkWhereField(t, "item_guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_CHAR);
            MarkDependentColumn(t, "item_guid", GUID_TYPE_ITEM);
            break;
        case DTT_PET:
            MarkWhereField(t, "owner");

            MarkDependentColumn(t, "id", GUID_TYPE_PET);
            MarkDependentColumn(t, "owner", GUID_TYPE_CHAR);
            break;
        case DTT_PET_TABLE:
            MarkWhereField(t, "guid");

            MarkDependentColumn(t, "guid", GUID_TYPE_PET);
            break;
        case DTT_MODULE_ID_TABLE:
        {
            // MergedWorlds (O-295): keyed by a module's own id (MarkDependentColumn aborts without its kind)
            char const* keyColumn = dumpTable.KeyColumn ? dumpTable.KeyColumn : "guid";
            MarkWhereField(t, keyColumn);

            MarkDependentColumn(t, keyColumn, GUID_TYPE_MODULE_ID, dumpTable.KeyModuleIdKind);
            break;
        }
        default:
            LOG_FATAL("server.loading", "Wrong dump table type {}, probably added a new table type without updating code", uint32(dumpTable.Type));
            ABORT();
            return;
        }

        // MergedWorlds (O-295): the table's own dependent columns
        for (DumpColumn const& column : dumpTable.Columns)
            MarkDependentColumn(t, column.Name, column.Type, column.ModuleIdKind);

        CharacterTables.emplace_back(std::move(t));
    }

    // perform some sanity checks
    for (TableStruct const& tableStruct : CharacterTables)
    {
        if (tableStruct.WhereFieldName.empty())
        {
            LOG_FATAL("server.loading", "Table `{}` defined in player dump doesn't have a WHERE query field", tableStruct.TableName);
            ABORT();
        }
    }

    for (BaseTable const& baseTable : BaseTables)
        AssertBaseTable(baseTable);

    ASSERT(CharacterTables.size() == DUMP_TABLE_COUNT);

    // MergedWorlds (O-295): a module id source is a dumped table; its columns are checked when the table is in the database
    for (ModuleIdSource const& source : ModuleIdSources)
    {
        auto itr = std::find_if(CharacterTables.begin(), CharacterTables.end(), [&source](TableStruct const& tableStruct) -> bool
        {
            return StringsEqualCaseInsensitive(tableStruct.TableName, source.Table);
        });

        ASSERT(itr != CharacterTables.end());
        if (itr->Absent)
            continue;

        ASSERT(FindColumnByName(*itr, source.Column) != itr->TableFields.end());
        ASSERT(FindColumnByName(*itr, source.PlayerGuid) != itr->TableFields.end());
    }

    // MergedWorlds (O-295 Rev 3): every module id kind named anywhere is collected (ModuleIdKinds)
    auto isKnownModuleIdKind = [](char const* kind) -> bool
    {
        return kind && std::any_of(std::begin(ModuleIdKinds), std::end(ModuleIdKinds), [kind](char const* known) { return !strcmp(known, kind); });
    };
    for (ModuleIdSource const& source : ModuleIdSources)
        ASSERT(isKnownModuleIdKind(source.Kind));
    for (DumpTable const& dumpTable : DumpTables)
    {
        if (dumpTable.Type == DTT_MODULE_ID_TABLE)
            ASSERT(isKnownModuleIdKind(dumpTable.KeyModuleIdKind));
        for (DumpColumn const& column : dumpTable.Columns)
            if (column.Type == GUID_TYPE_MODULE_ID)
                ASSERT(isKnownModuleIdKind(column.ModuleIdKind));
    }

    LOG_INFO("server.loading", ">> Initialized Tables For PlayerDump in {} ms.", GetMSTimeDiffToNow(oldMSTime));
    LOG_INFO("server.loading", " ");
}

// Low level functions
inline bool FindColumn(TableStruct const& ts, std::string const& str, std::string const& column, std::string::size_type& s, std::string::size_type& e)
{
    int32 columnIndex = GetColumnIndexByName(ts, column);
    if (columnIndex == -1)
        return false;

    // array indices start at 0, compensate
    ++columnIndex;

    s = str.find("VALUES ('");
    if (s == std::string::npos)
        return false;
    s += 9;

    do
    {
        e = str.find('\'', s);
        if (e == std::string::npos)
            return false;
    } while (str[e - 1] == '\\');

    for (int32 i = 1; i < columnIndex; ++i)
    {
        do
        {
            // length of "', '"
            s = e + 4;
            e = str.find('\'', s);
            if (e == std::string::npos)
                return false;
        } while (str[e - 1] == '\\');
    }
    return true;
}

inline std::string GetTableName(std::string const& str)
{
    // length of "INSERT INTO `"
    static std::string::size_type const s = 13;
    std::string::size_type e = str.find('`', s);
    if (e == std::string::npos)
        return "";

    return str.substr(s, e - s);
}

inline bool ValidateFields(TableStruct const& ts, std::string const& str, std::size_t lineNumber)
{
    std::string::size_type s = str.find("` VALUES (");
    if (s != std::string::npos) // old dump format (no column names)
        return true;

    // new format has insert with columns, need validation else we risk executing an invalid query
    s = str.find("` (`");
    if (s == std::string::npos)
    {
        LOG_ERROR("misc", "LoadPlayerDump: (line {}) dump format not recognized.", lineNumber);
        return false;
    }
    s += 4;

    std::string::size_type valPos = str.find("VALUES ('");
    std::string::size_type e = str.find('`', s);
    if (e == std::string::npos || valPos == std::string::npos)
    {
        LOG_ERROR("misc", "LoadPlayerDump: (line {}) unexpected end of line", lineNumber);
        return false;
    }

    do
    {
        std::string column = str.substr(s, e - s);
        int32 columnIndex = GetColumnIndexByName(ts, column);
        if (columnIndex == -1)
        {
            LOG_ERROR("misc", "LoadPlayerDump: (line {}) unknown column name `{}` for table `{}`, aborting due to incompatible DB structure.", lineNumber, column, ts.TableName);
            return false;
        }

        // length of "`, `"
        s = e + 4;
        e = str.find('`', s);
    } while (e < valPos);

    return true;
}

inline bool ChangeColumn(TableStruct const& ts, std::string& str, std::string const& column, std::string const& with, bool allowZero = false)
{
    std::string::size_type s, e;
    if (!FindColumn(ts, str, column, s, e))
        return false;

    if (allowZero && str.substr(s, e - s) == "0")
        return true;                                        // not an error

    str.replace(s, e - s, with);
    return true;
}

inline std::string GetColumn(TableStruct const& ts, std::string& str, std::string const& column)
{
    std::string::size_type s, e;
    if (!FindColumn(ts, str, column, s, e))
        return "";

    return str.substr(s, e - s);
}

template <typename T, template<class, class, class...> class MapType, class... Rest>
inline T RegisterNewGuid(T oldGuid, MapType<T, T, Rest...>& guidMap, T guidOffset)
{
    auto itr = guidMap.find(oldGuid);
    if (itr != guidMap.end())
        return itr->second;

    T newguid = guidOffset + T(guidMap.size());
    guidMap.emplace(oldGuid, newguid);
    return newguid;
}

template <typename T, template<class, class, class...> class MapType, class... Rest>
inline bool ChangeGuid(TableStruct const& ts, std::string& str, std::string const& column, MapType<T, T, Rest...>& guidMap, T guidOffset, bool allowZero = false)
{
    T oldGuid(*Acore::StringTo<uint64>(GetColumn(ts, str, column)));
    if (allowZero && !oldGuid)
        return true;                                        // not an error

    std::string chritem;
    T newGuid = RegisterNewGuid(oldGuid, guidMap, guidOffset);
    chritem = std::to_string(newGuid);

    return ChangeColumn(ts, str, column, chritem, allowZero);
}

inline void AppendTableDump(StringTransaction& trans, TableStruct const& tableStruct, QueryResult result)
{
    if (!result)
        return;

    do
    {
        std::ostringstream ss;
        ss << "INSERT INTO `" << tableStruct.TableName << "` (";
        for (auto itr = tableStruct.TableFields.begin(); itr != tableStruct.TableFields.end();)
        {
            ss << '`' << itr->FieldName << '`';
            ++itr;

            if (itr != tableStruct.TableFields.end())
                ss << ", ";
        }
        ss << ") VALUES (";

        uint32 const fieldSize = uint32(tableStruct.TableFields.size());
        Field* fields = result->Fetch();

        for (uint32 i = 0; i < fieldSize;)
        {
            // MergedWorlds (O-295): only a NULL is written as NULL.  Stock wrote every empty string so, and a NOT NULL text column holding ''
            // (mod-rowow's names, reasons and enchantment texts) then failed the load's INSERT
            bool const isNull = fields[i].IsNull();
            std::string cString = fields[i].Get<std::string>();
            ++i;

            // null pointer -> we have null
            if (isNull)
                ss << "'NULL'";
            else
            {
                std::string s(cString);
                CharacterDatabase.EscapeString(s);
                ss << '\'' << s << '\'';
            }

            if (i != fieldSize)
                ss << ", ";
        }
        ss << ");";

        trans.Append(ss.str().c_str());
    } while (result->NextRow());
}

inline std::string GenerateWhereStr(std::string const& field, ObjectGuid::LowType guid)
{
    std::ostringstream whereStr;
    whereStr << field << " = '" << guid << '\'';
    return whereStr.str();
}

template <typename T, template<class, class...> class SetType, class... Rest>
inline std::string GenerateWhereStr(std::string const& field, SetType<T, Rest...> const& guidSet)
{
    std::ostringstream whereStr;
    whereStr << field << " IN ('";
    for (auto itr = guidSet.begin(); itr != guidSet.end();)
    {
        whereStr << *itr;
        ++itr;

        if (whereStr.str().size() > MAX_QUERY_LEN - 50)      // near to max query
            break;

        if (itr != guidSet.end())
            whereStr << "','";
    }
    whereStr << "')";
    return whereStr.str();
}

// Writing - High-level functions
void PlayerDumpWriter::PopulateGuids(ObjectGuid::LowType guid)
{
    for (BaseTable const& baseTable : BaseTables)
    {
        switch (baseTable.StoredType)
        {
        case GUID_TYPE_ITEM:
        case GUID_TYPE_MAIL:
        case GUID_TYPE_PET:
        case GUID_TYPE_EQUIPMENT_SET:
            break;
        default:
            continue; // MergedWorlds (O-295): not return, so the module id sources below still run
        }

        std::string whereStr = GenerateWhereStr(baseTable.PlayerGuid, guid);
        // MergedWorlds class system (chunk 4.5): a character's pets include those parked with a class it does not hold now (owner 0, mw_owner)
        if (baseTable.StoredType == GUID_TYPE_PET)
            whereStr = Acore::StringFormat("({} OR (owner = '0' AND mw_owner = '{}'))", whereStr, guid);
        QueryResult result = CharacterDatabase.Query("SELECT {} FROM {} WHERE {}", baseTable.PrimaryKey, baseTable.TableName, whereStr);
        if (!result)
            continue;

        do
        {
            switch (baseTable.StoredType)
            {
            case GUID_TYPE_ITEM:
                if (ObjectGuid::LowType itemLowGuid = (*result)[0].Get<uint32>())
                    _items.insert(itemLowGuid);
                break;
            case GUID_TYPE_MAIL:
                if (ObjectGuid::LowType mailLowGuid = (*result)[0].Get<uint32>())
                    _mails.insert(mailLowGuid);
                break;
            case GUID_TYPE_PET:
                if (ObjectGuid::LowType petLowGuid = (*result)[0].Get<uint32>())
                    _pets.insert(petLowGuid);
                break;
            case GUID_TYPE_EQUIPMENT_SET:
                if (uint64 eqSetId = (*result)[0].Get<uint64>())
                    _itemSets.insert(eqSetId);
                break;
            default:
                break;
            }
        } while (result->NextRow());
    }

    // MergedWorlds (O-295): the character's module ids, for the DTT_MODULE_ID_TABLE rows
    for (ModuleIdSource const& source : ModuleIdSources)
    {
        auto itr = std::find_if(CharacterTables.begin(), CharacterTables.end(), [&source](TableStruct const& tableStruct) -> bool
        {
            return StringsEqualCaseInsensitive(tableStruct.TableName, source.Table);
        });

        if (itr == CharacterTables.end() || itr->Absent)
            continue;

        QueryResult result = CharacterDatabase.Query("SELECT `{}` FROM `{}` WHERE {}", source.Column, source.Table, GenerateWhereStr(source.PlayerGuid, guid));
        if (!result)
            continue;

        do
        {
            if (uint32 moduleId = (*result)[0].Get<uint32>())
                _collected.ModuleIds[source.Kind].insert(moduleId);
        } while (result->NextRow());
    }

    // MergedWorlds (O-295 Rev 3): the modules add ids the sources cannot name (mod-rowow: the pets of the character's eggs, traded ones too), kind
    // by kind in ModuleIdKinds order, each seeing the sets before it
    _collected.CharGuid = guid;
    _collected.Items = _items;
    _collected.Pets = _pets;
    _collected.Mails = _mails;
    for (char const* kind : ModuleIdKinds)
    {
        std::set<uint32> ids;
        sScriptMgr->OnPlayerDumpCollectModuleIds(kind, guid, _collected, ids);
        ids.erase(0);
        if (!ids.empty())
            _collected.ModuleIds[kind].insert(ids.begin(), ids.end());
    }
}

bool PlayerDumpWriter::AppendTable(StringTransaction& trans, ObjectGuid::LowType guid, TableStruct const& tableStruct, DumpTable const& dumpTable)
{
    // MergedWorlds (CORE-QUEUE 8a): a module table this database lacks has nothing to dump
    if (tableStruct.Absent)
        return true;

    std::string whereStr;
    switch (dumpTable.Type)
    {
    case DTT_ITEM:
    case DTT_ITEM_GIFT:
        if (_items.empty())
            return true;

        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, _items);
        break;
    case DTT_PET_TABLE:
        if (_pets.empty())
            return true;

        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, _pets);
        break;
    case DTT_PET:
        // MergedWorlds class system (chunk 4.5): by the pets found above, so a pet parked with a class (owner 0) comes too
        if (_pets.empty())
            return true;

        whereStr = GenerateWhereStr("id", _pets);
        break;
    case DTT_MAIL_ITEM:
        if (_mails.empty())
            return true;

        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, _mails);
        break;
    case DTT_EQSET_TABLE:
        if (_itemSets.empty())
            return true;

        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, _itemSets);
        break;
    case DTT_MODULE_ID_TABLE:
    {
        // MergedWorlds (O-295): by the character's collected ids of the table's kind
        auto itr = _collected.ModuleIds.find(dumpTable.KeyModuleIdKind);
        if (itr == _collected.ModuleIds.end() || itr->second.empty())
            return true;

        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, itr->second);
        break;
    }
    default:
        // not set case, get single guid string
        whereStr = GenerateWhereStr(tableStruct.WhereFieldName, guid);
        break;
    }

    QueryResult result = CharacterDatabase.Query("SELECT * FROM {} WHERE {}", dumpTable.Name, whereStr);
    switch (dumpTable.Type)
    {
    case DTT_CHARACTER:
        if (result)
        {
            // characters.deleteInfos_Account - if filled error
            int32 index = GetColumnIndexByName(tableStruct, "deleteInfos_Account");
            ASSERT(index != -1); // checked at startup

            if ((*result)[index].Get<uint32>())
                return false;
        }
        break;
    default:
        break;
    }

    AppendTableDump(trans, tableStruct, result);
    return true;
}

bool PlayerDumpWriter::GetDump(ObjectGuid::LowType guid, std::string& dump)
{
    dump = "IMPORTANT NOTE: THIS DUMPFILE IS MADE FOR USE WITH THE 'PDUMP' COMMAND ONLY - EITHER THROUGH INGAME CHAT OR ON CONSOLE!\n";
    dump += "IMPORTANT NOTE: DO NOT apply it directly - it will irreversibly DAMAGE and CORRUPT your database! You have been warned!\n\n";

    StringTransaction trans;

    // collect guids
    PopulateGuids(guid);
    for (uint32 i = 0; i < DUMP_TABLE_COUNT; ++i)
        if (!AppendTable(trans, guid, CharacterTables[i], DumpTables[i]))
            return false;

    dump += trans.GetBuffer();

    /// @todo Add instance/group..
    /// @todo Add a dump level option to skip some non-important tables

    return true;
}

DumpReturn PlayerDumpWriter::WriteDumpToFile(std::string const& file, ObjectGuid::LowType guid)
{
    if (sWorld->getBoolConfig(CONFIG_PDUMP_NO_PATHS))
        if (strchr(file.c_str(), '\\') || strchr(file.c_str(), '/'))
            return DUMP_FILE_OPEN_ERROR;

    if (sWorld->getBoolConfig(CONFIG_PDUMP_NO_OVERWRITE))
    {
        // check if file exists already
        if (GetFileHandle(file.c_str(), "r"))
            return DUMP_FILE_OPEN_ERROR;
    }

    FileHandle fout = GetFileHandle(file.c_str(), "w");
    if (!fout)
        return DUMP_FILE_OPEN_ERROR;

    DumpReturn ret = DUMP_SUCCESS;
    std::string dump;
    if (!GetDump(guid, dump))
        ret = DUMP_CHARACTER_DELETED;

    fprintf(fout.get(), "%s", dump.c_str());
    return ret;
}

DumpReturn PlayerDumpWriter::WriteDumpToString(std::string& dump, ObjectGuid::LowType guid)
{
    DumpReturn ret = DUMP_SUCCESS;
    if (!GetDump(guid, dump))
        ret = DUMP_CHARACTER_DELETED;
    return ret;
}

// Reading - High-level functions
inline void FixNULLfields(std::string& line)
{
    static std::string const NullString("'NULL'");
    std::size_t pos = line.find(NullString);
    while (pos != std::string::npos)
    {
        line.replace(pos, NullString.length(), "NULL");
        pos = line.find(NullString);
    }
}

// MergedWorlds (O-295 Rev 3): the module ids a dump carries as its character's own, per kind: the values of the ModuleIdSources columns in the
// dump's rows of the source tables (character rows, so all the character's), plus the key column of every DTT_MODULE_ID_TABLE row of the kind (rows the
// dump selected by its collected set, which also brings in a collector's ids).  0 is never in.  Rows this cannot read (notes, unknown or absent
// tables, a broken line) are skipped here: the load loop reports them
inline void CollectDumpModuleIds(std::vector<std::string>& lines, std::map<std::string, std::set<uint32>>& dumpModuleIds)
{
    // The column by its database spelling (GetColumn's index is case sensitive; DumpTables and ModuleIdSources names were matched without case)
    auto addId = [&dumpModuleIds](char const* kind, TableStruct const& ts, std::string& line, std::string const& column)
    {
        auto fieldItr = std::find_if(ts.TableFields.begin(), ts.TableFields.end(), [&column](TableField const& tableField) -> bool
        {
            return StringsEqualCaseInsensitive(tableField.FieldName, column);
        });
        if (fieldItr == ts.TableFields.end())
            return;

        if (Optional<uint32> id = Acore::StringTo<uint32>(GetColumn(ts, line, fieldItr->FieldName)))
            if (*id)
                dumpModuleIds[kind].insert(*id);
    };

    for (std::string& line : lines)
    {
        std::size_t nw_pos = line.find_first_not_of(" \t\n\r\7");
        if (nw_pos == std::string::npos)
            continue;

        static std::string const SkippedLine = "IMPORTANT NOTE:";
        if (line.substr(nw_pos, SkippedLine.size()) == SkippedLine)
            continue;

        std::string tn = GetTableName(line);
        if (tn.empty())
            continue;

        uint32 i;
        for (i = 0; i < DUMP_TABLE_COUNT; ++i)
            if (tn == DumpTables[i].Name)
                break;

        if (i == DUMP_TABLE_COUNT || CharacterTables[i].Absent)
            continue;

        TableStruct const& ts = CharacterTables[i];
        for (ModuleIdSource const& source : ModuleIdSources)
            if (StringsEqualCaseInsensitive(ts.TableName, source.Table))
                addId(source.Kind, ts, line, source.Column);

        if (DumpTables[i].Type == DTT_MODULE_ID_TABLE)
            addId(DumpTables[i].KeyModuleIdKind, ts, line, ts.WhereFieldName);
    }
}

DumpReturn PlayerDumpReader::LoadDump(std::istream& input, uint32 account, std::string name, ObjectGuid::LowType guid)
{
    uint32 charcount = AccountMgr::GetCharactersCount(account);
    if (charcount >= 10)
        return DUMP_TOO_MANY_CHARS;

    std::string newguid, chraccount;

    // make sure the same guid doesn't already exist and is safe to use
    bool incHighest = true;
    if (guid && guid < sObjectMgr->GetGenerator<HighGuid::Player>().GetNextAfterMaxUsed())
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_GUID);
        stmt->SetData(0, guid);

        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
            guid = sObjectMgr->GetGenerator<HighGuid::Player>().GetNextAfterMaxUsed();                     // use first free if exists
        else
            incHighest = false;
    }
    else
        guid = sObjectMgr->GetGenerator<HighGuid::Player>().GetNextAfterMaxUsed();

    // normalize the name if specified and check if it exists
    if (!normalizePlayerName(name))
        name.clear();

    if (ObjectMgr::CheckPlayerName(name, true) == CHAR_NAME_SUCCESS)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CHECK_NAME);
        stmt->SetData(0, name);

        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
            name.clear();                                       // use the one from the dump
    }
    else
        name.clear();

    // name encoded or empty
    newguid = std::to_string(guid);
    chraccount = std::to_string(account);

    // MergedWorlds (O-295): the maps OnPlayerDumpLoaded is given
    PlayerDumpIdMaps idMaps;

    std::map<ObjectGuid::LowType, ObjectGuid::LowType>& items = idMaps.Items;
    ObjectGuid::LowType itemLowGuidOffset = sObjectMgr->GetGenerator<HighGuid::Item>().GetNextAfterMaxUsed();

    std::map<ObjectGuid::LowType, ObjectGuid::LowType> mails;
    ObjectGuid::LowType mailLowGuidOffset = sObjectMgr->_mailId;

    std::map<ObjectGuid::LowType, ObjectGuid::LowType>& petIds = idMaps.Pets;
    // MergedWorlds (chunk 4.5): _hiPetNumber is the last number given out (ObjectMgr::GeneratePetNumber pre-increments), so the first free one is
    // the next; stock started at it and a load after any pet was made in the session failed on a duplicate pet id
    ObjectGuid::LowType petLowGuidOffset = sObjectMgr->_hiPetNumber + 1;

    std::map<uint64, uint64> equipmentSetIds;
    uint64 equipmentSetGuidOffset = sObjectMgr->_equipmentSetGuid;

    std::string line;

    uint8 gender = GENDER_NONE;
    uint8 race = RACE_NONE;
    uint8 playerClass = CLASS_NONE;
    uint8 level = 1;

    // for logs
    std::size_t lineNumber = 0;
    // MergedWorlds (CORE-QUEUE 8a): rows skipped per absent module table, one WARN each at the end
    std::map<std::string, uint32> absentRows;
    // MergedWorlds (O-295): the characters row (the dump's first) gives the old character guid, which a module id allocator is told
    bool oldCharGuidRead = false;

    // MergedWorlds (O-295 Rev 3): the whole dump is read first, so the module ids it carries as the character's own are known before the first
    // row is remapped (a mod_rowow_pet row's owner comes before the identity rows)
    std::vector<std::string> lines;
    while (std::getline(input, line))
        lines.push_back(std::move(line));

    if (input.fail() && !input.eof())
        return DUMP_FILE_BROKEN;

    CollectDumpModuleIds(lines, idMaps.DumpModuleIds);

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    for (std::string& dumpLine : lines)
    {
        ++lineNumber;
        line = std::move(dumpLine);

        // skip empty strings
        std::size_t nw_pos = line.find_first_not_of(" \t\n\r\7");
        if (nw_pos == std::string::npos)
            continue;

        // skip the important notes
        static std::string const SkippedLine = "IMPORTANT NOTE:";
        if (line.substr(nw_pos, SkippedLine.size()) == SkippedLine)
            continue;

        // determine table name and load type
        std::string tn = GetTableName(line);
        if (tn.empty())
        {
            LOG_ERROR("misc", "LoadPlayerDump: (line {}) Can't extract table name!", lineNumber);
            return DUMP_FILE_BROKEN;
        }

        DumpTableType type = DTT_CHARACTER;
        uint32 i;
        for (i = 0; i < DUMP_TABLE_COUNT; ++i)
        {
            if (tn == DumpTables[i].Name)
            {
                type = DumpTables[i].Type;
                break;
            }
        }

        if (i == DUMP_TABLE_COUNT)
        {
            LOG_ERROR("misc", "LoadPlayerDump: (line {}) Unknown table: `{}`!", lineNumber, tn);
            return DUMP_FILE_BROKEN;
        }

        TableStruct const& ts = CharacterTables[i];

        // MergedWorlds (CORE-QUEUE 8a): rows of a module table this database lacks (a dump from a server with the module) are skipped
        if (ts.Absent)
        {
            ++absentRows[tn];
            continue;
        }

        if (!ValidateFields(ts, line, lineNumber))
            return DUMP_FILE_BROKEN;

        // MergedWorlds class system (chunk 4.5): a pet parked with a class (owner 0) stays parked, under the new character (mw_owner)
        bool const parkedPet = type == DTT_PET && tn == "character_pet" && GetColumn(ts, line, "owner") == "0";

        // MergedWorlds (O-295): the old character guid, before the remap below
        if (type == DTT_CHARACTER)
        {
            Optional<ObjectGuid::LowType> oldCharGuid = Acore::StringTo<ObjectGuid::LowType>(GetColumn(ts, line, "guid"));
            if (!oldCharGuid)
                return DUMP_FILE_BROKEN;

            idMaps.OldCharGuid = *oldCharGuid;
            oldCharGuidRead = true;
        }

        // per field guid offsetting
        for (TableField const& field : ts.TableFields)
        {
            if (!field.IsDependentField)
                continue;

            switch (field.FieldGuidType)
            {
            case GUID_TYPE_ACCOUNT:
                if (!ChangeColumn(ts, line, field.FieldName, chraccount))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_CHAR:
                if (!ChangeColumn(ts, line, field.FieldName, newguid))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_PET:
                // MW-DEV F1: 0 stays 0.  No stock pet column is ever 0 (character_pet.id is from GeneratePetNumber, which pre-increments, and the pet_*
                // tables copy it); a module pet column uses 0 for none (mod_everquest_character_settings.mentorshipPetNumber), which must not be given a
                // fresh pet number
                if (!ChangeGuid(ts, line, field.FieldName, petIds, petLowGuidOffset, true))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_MAIL:
                if (!ChangeGuid(ts, line, field.FieldName, mails, mailLowGuidOffset))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_ITEM:
                if (!ChangeGuid(ts, line, field.FieldName, items, itemLowGuidOffset, true))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_EQUIPMENT_SET:
                if (!ChangeGuid(ts, line, field.FieldName, equipmentSetIds, equipmentSetGuidOffset))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_NULL:
            {
                static std::string const NullString("NULL");
                if (!ChangeColumn(ts, line, field.FieldName, NullString))
                    return DUMP_FILE_BROKEN;
                break;
            }
            case GUID_TYPE_ZERO: // MergedWorlds (O-295)
                if (!ChangeColumn(ts, line, field.FieldName, "0"))
                    return DUMP_FILE_BROKEN;
                break;
            case GUID_TYPE_MODULE_ID: // MergedWorlds (O-295)
            {
                Optional<uint32> oldId = Acore::StringTo<uint32>(GetColumn(ts, line, field.FieldName));
                if (!oldId)
                    return DUMP_FILE_BROKEN;

                if (!*oldId)
                    break;                                  // none, stays 0

                if (!oldCharGuidRead)
                {
                    LOG_ERROR("server.pdump", "LoadPlayerDump: (line {}) module id in `{}`.`{}` before the characters row", lineNumber, ts.TableName, field.FieldName);
                    return DUMP_FILE_BROKEN;
                }

                // One new id per (kind, old id) in the whole load: the allocator is asked once for each (an adopted foreign id keeps its answer)
                auto key = std::make_pair(field.ModuleIdKind, *oldId);
                auto itr = idMaps.ModuleIds.find(key);
                if (itr == idMaps.ModuleIds.end())
                {
                    uint32 newId = 0;
                    bool const inDumpSet = idMaps.IsInDumpSet(field.ModuleIdKind, *oldId);
                    if (!sScriptMgr->OnPlayerDumpAllocateModuleId(field.ModuleIdKind, ts.TableName, field.FieldName, *oldId, idMaps.OldCharGuid, guid, inDumpSet,
                        newId) || !newId)
                    {
                        // No module answers (the table's module is not loaded): the old id would collide with the dumped character's own rows
                        LOG_ERROR("server.pdump", "LoadPlayerDump: (line {}) no module gave a new id of kind `{}` for `{}`.`{}` {}: is the module that owns the table loaded?",
                            lineNumber, field.ModuleIdKind, ts.TableName, field.FieldName, *oldId);
                        return DUMP_FILE_BROKEN;
                    }

                    itr = idMaps.ModuleIds.emplace(std::move(key), newId).first;
                }

                if (!ChangeColumn(ts, line, field.FieldName, std::to_string(itr->second)))
                    return DUMP_FILE_BROKEN;
                break;
            }
            }
        }

        if (type == DTT_PET && tn == "character_pet")
        {
            if (parkedPet && !ChangeColumn(ts, line, "owner", "0"))
                return DUMP_FILE_BROKEN;
            if (!ChangeColumn(ts, line, "mw_owner", newguid))
                return DUMP_FILE_BROKEN;
        }

        // extra modifications for other tables
        switch (type)
        {
        case DTT_CHARACTER:
        {
            race = *Acore::StringTo<uint32>(GetColumn(ts, line, "race"));
            playerClass = *Acore::StringTo<uint32>(GetColumn(ts, line, "class"));
            gender = *Acore::StringTo<uint32>(GetColumn(ts, line, "gender"));
            level = *Acore::StringTo<uint32>(GetColumn(ts, line, "level"));
            if (name.empty())
            {
                // generate a temporary name
                std::string guidPart = Acore::StringFormat("{:X}", guid);
                std::size_t maxCharsFromOriginalName = MAX_PLAYER_NAME - guidPart.length();

                name = GetColumn(ts, line, "name").substr(0, maxCharsFromOriginalName) + guidPart;

                // characters.at_login set to "rename on login"
                if (!ChangeColumn(ts, line, "name", name))
                    return DUMP_FILE_BROKEN;
                if (!ChangeColumn(ts, line, "at_login", "1"))
                    return DUMP_FILE_BROKEN;
            }
            else if (!ChangeColumn(ts, line, "name", name)) // characters.name
                return DUMP_FILE_BROKEN;
            break;
        }
        default:
            break;
        }

        FixNULLfields(line);

        trans->Append(line.c_str());
    }

    // Imported items and the character take guids from the generators' next values without going through their overflow check
    if (uint64(itemLowGuidOffset) + items.size() >= ObjectGuid::GetMaxCounter(HighGuid::Item) - 1)
    {
        LOG_ERROR("misc", "PlayerDump: importing {} items from next guid {} would overflow the item guid space", items.size(), itemLowGuidOffset);
        return DUMP_GUID_OVERFLOW;
    }

    if (incHighest && guid >= ObjectGuid::GetMaxCounter(HighGuid::Player) - 1)
    {
        LOG_ERROR("misc", "PlayerDump: importing a character with next guid {} would overflow the player guid space", guid);
        return DUMP_GUID_OVERFLOW;
    }

    // MergedWorlds (O-295): a module's last changes (mod-rowow's pet egg enchant), in the load's transaction after every row
    sScriptMgr->OnPlayerDumpLoaded(guid, idMaps, trans);

    CharacterDatabase.CommitTransaction(trans);

    for (auto const& [table, rows] : absentRows)
        LOG_WARN("server.pdump", "LoadPlayerDump: character {} loaded without its {} row(s) of `{}`: that module table is not in this database (its module's SQL has not run)",
            guid, rows, table);

    // in case of name conflict player has to rename at login anyway
    sCharacterCache->AddCharacterCacheEntry(ObjectGuid(HighGuid::Player, guid), account, name, gender, race, playerClass, level);

    sObjectMgr->GetGenerator<HighGuid::Item>().Set(sObjectMgr->GetGenerator<HighGuid::Item>().GetNextAfterMaxUsed() + items.size());
    sObjectMgr->_mailId += mails.size();
    sObjectMgr->_hiPetNumber += petIds.size();
    sObjectMgr->_equipmentSetGuid += equipmentSetIds.size();

    if (incHighest)
        sObjectMgr->GetGenerator<HighGuid::Player>().Generate();

    sWorld->UpdateRealmCharCount(account);

    return DUMP_SUCCESS;
}

DumpReturn PlayerDumpReader::LoadDumpFromString(std::string const& dump, uint32 account, std::string name, ObjectGuid::LowType guid)
{
    std::istringstream input(dump);
    return LoadDump(input, account, name, guid);
}

DumpReturn PlayerDumpReader::LoadDumpFromFile(std::string const& file, uint32 account, std::string name, ObjectGuid::LowType guid)
{
    std::ifstream input(file);
    if (!input)
        return DUMP_FILE_OPEN_ERROR;
    return LoadDump(input, account, name, guid);
}
