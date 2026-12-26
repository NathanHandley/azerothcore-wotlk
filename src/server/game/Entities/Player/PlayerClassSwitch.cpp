/*
 * Author: Nathan Handley (nathanhandley@protonmail.com)
 * Copyright (c) 2026 Nathan Handley + Automation
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "AreaDefines.h"
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "Bag.h"
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundQueue.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "Guild.h"
#include "Item.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Mail.h"
#include "MailMgr.h"
#include "Map.h"
#include "MapWorlds.h"
#include "MWClasses.h"
#include "MWCreateBlock.h"
#include "MWModuleGuardians.h"
#include "MWSelfTest.h"
#include "MWWorlds.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerClassInventoryRows.h"
#include "QueryHolder.h"
#include "QueryResult.h"
#include "ReputationMgr.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "UpdateData.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <set>

// Chunk W2a: the carried inventory row helpers are in a named namespace (PlayerClassInventoryRows.h), shared with PlayerCarriedAdopt.cpp
using MWClassInventoryRows::AppendSwitchRowLock;
using MWClassInventoryRows::ClassInventoryRow;
using MWClassInventoryRows::DescribeClassInventoryPlace;
using MWClassInventoryRows::ReadClassInventoryRows;

// MergedWorlds class switch engine (MWDevNotes\DESIGN.md section 5, appendix B.3 with B.0's rules).  A character's classes change in the world,
// with no relog, on the live profile swap of PlayerStorage.cpp: the switch is asked for (BeginClassSwitch: checks, then the player's own
// cast), then carried out at the player's next update once the cast went through (_PerformClassSwitch):
//
//   1. the checks again (the character's state, then the world handlers' CanSwitch for every class leaving or entering a slot)
//   2. a flush: an empty transaction holding the character's row lock, waited for, so everything queued for the character is written
//   3. reads, before anything changes: each entering class's record state (new or not), the old and new combinations' parked worn items, and
//      for a Secondary entering with no import mark and no row in a new table (or no Secondary, unmarked) its world's pre-rewrite profile
//      (MWClassWorldHandler::PrepareClassImport) with each of its worn items checked (stage 3a-3, the legacy import)
//   4. the leaving classes end what they were doing (OnClassDeactivated; on a Primary change, from stage 4, every handler's
//      OnPrimaryClassChanging too), and PrepareForProfileSwap (casts, the pet saved as current, windows; the totems, guardians and other
//      summons a class of the new set made stay, the rest end, chunk 4.5)
//   5. transaction 1: the character saved as a logout saves it (waited for)
//   6. transaction 2 (waited for): the import marks, the record (mw_character, the new class's mw_character_class row), each leaving class's
//      owned spells and skills parked, an imported profile written as the entering class's parked rows and the new combination's (with the
//      profile's level and the imported mark), each entering class's put back, the stock powers parked and given back (power step P7, below),
//      the combination's action bars, auras and worn items swapped, each leaving class's pets parked and each entering class's put back
//      (chunk 4.5: PlanSwitchPets, after transaction 1, says which and where)
//   7. the record in memory, then the rows read back as a login reads them and ReloadProfileFromDB
//   8. the entering classes start (OnClassActivated), the world handlers finish (OnClassSwitchEnded), FinishProfileSwap, the class set sent
//
// If transaction 1 or 2 does not commit, nothing changed: what step 4 ended is started again and the pet comes back.  If the reload fails
// after transaction 2 committed, the character never saves again (ReloadProfileFromDB blocks it) and is kicked, so its next login loads what
// the database holds.  The live tables then hold exactly what a relog loads (DESIGN.md principle 3), which the stock login path relies on.
//
// Ownership (DESIGN.md 4.2 invariant I2, B.0 ruling 1): parking a class copies every live spell and skill row it owns into its parked table
// and takes out of the live table those no class of the NEW set owns; activating a class puts its parked rows back (a row that stayed live
// keeps its value, a skill keeps the better of the two) and empties its parked table.  A row no class owns, or one that is character-wide,
// never moves.  A Secondary change (stage 3a-2) leaves the Primary's level, spells, talents, glyphs, quests and pets where they are, and the
// Bonus's rows move only when the derived Bonus changes.  Talents (stage 5 chunk 5.3, D53): every WoW class leaving any slot parks its own talent
// rows (a talent is its tab's class's) and every WoW class entering one puts its parked rows back, so a class that stays keeps its talents live.
// Talent builds (stage 6 chunk 6.4a, MWDevNotes research 11a 1.4): a WoW class in the Secondary slot has two builds beside its Primary (its own,
// and its Secondary version under that Primary), so the rule is by build key: each class's live build key is worked out with the old Primary and
// with the new one; a class whose key does not change is not touched, every other old build parks under its key, every other new build comes
// live, and a new pair's toggle row is made; rows already parked under a key about to be parked into refuse the switch before anything changes.
// Pets (chunk 4.5, every slot): each pet belongs to the class stamped on its row, and a leaving class's are parked in place (owner 0, mw_owner
// the character), an entering class's come back (PlanSwitchPets).
//
// Both slots in one switch (stage 10 chunk 10.10, MWDevNotes research 15a sections 2.2 and 2.3, D375): a request flagged bothSlots (the player's
// request at MW.ClassSwitch.PlayerRequests 2, GM .mwclass set; chunk 10.11's border) changes the Primary and the Secondary together, a swap included,
// as ONE switch: everything below is worked out from the two sets compared by class, so a Primary change carries a Secondary change with it.  A class
// that moves between the two slots (a swap) is in both sets: it neither leaves nor enters, so nothing of it is parked or restored and its rows stay
// live; its talent build is re-keyed by its new slot (the build plan below), and its world's handler hears it in its new slot (step 8).  Each
// of the two may bring its pre-rewrite profile (MW-DEV 18.27 old profiles; until then only a Secondary entering under the current Primary could).
//
// A Primary change (stage 4 chunk 4.2, MWDevNotes research 09): a WoW class to another WoW class with the Secondary kept; to and from the Death
// Knight since chunk 4.4 (its runes are set up again in the reload, step 9c; not in Acherus, D30); beside a WoW Secondary since stage 5 chunk 5.3.
// Transaction 2 also parks the outgoing Primary's whole glyph, quest log and quest history tables and puts the incoming one's back (its talents
// move by class, as every WoW class's do, stage 5 chunk 5.3), parks any live row the new class byte would not load (the validity check), and
// last changes the class column with the incoming Primary's record (level, experience, rest, talent reset, active spec).  The reload takes the
// class byte from the row; after it the class set is worked out again with the new byte and
// level, level-ranged skills are held to the new level, the health share is kept, quest item counts follow the bags; the Azeroth handler gives
// a class's first-time start; the character cache, guild, arena teams and dungeon finder are told; the player gets its own field update before
// the class-dependent packets, and the others in sight, the group and the guild an SMSG_INVALIDATE_PLAYER.
//
// Items: equipment per class (stage 8 chunk 8.1, MWDevNotes research 12 section 5.3; PlayerClassEquipment.cpp).  Worn gear belongs to its CLASS, no
// longer to the pair.  Step 3 reads each entering class's set (its character_world_item kind 1 rows), each checked as the import checks an item (it
// exists, is this character's and is in no slot, bag, mail, inbox, bank or auction: a bad row refuses the switch and is named in the log, TODO T63
// point 4), and the new pair's stored choice rows; the new pair's choices are worked out from them before anything changes.  Transaction 2 parks
// every live worn row (bag 0, slots 0 to 18) as a kind 1 row of the class its group's choice names, puts the new pair's chosen rows live and writes the
// new pair's choice rows: every one a plain INSERT ... SELECT and a DELETE, so a conflict fails the switch rather than losing or doubling an item.
// No combination row is read or deleted any more (TODO T63 point 5: CHAR_DEL_MW_COMBO_INVENTORY_OF_LIVE_ITEMS is gone); mw_character_combo_inventory is
// the inbox, which the legacy import still writes and the reload empties into class sets.  The light source slot (237) is the character's and never
// moves (D148).  The reload destroys the class container objects and loads them again; an item that cannot go back on goes to its class's
// container, never to the mail (D150).  A switch mails nothing; the inbox's distribution can, as the last resort when the bags are full.
//
// Powers (power step P7, TODO T49; mw_character_power): a stock power (index 0 to 6, never the runes) is the character's, one value per power.
// A stock power the switch takes out of the classes' power mask (Player::GetClassesPowerMask of the old set and of the new; never the active
// mask, which a game identity form replaces) parks the value it had when the switch began; one the switch brings into the mask with a parked
// value gets that value written into its characters.powerN column in transaction 2, so the reload puts it back as a login would (not above the
// new maximum), and its parked row is deleted.  A power in the mask before and after keeps its live value; one that comes in with nothing
// parked starts at 0 and fills by its own rules, as before P7.  MWClassSet::parkedPowerMask/parkedPowers follow the database once it committed.
//
// Dormant classes (stage 2c, D44, D47; Player::ChangeClassMatrixAttributes): a change of roles or alignment that closes an active class needs a
// switch of the system's own (MWClassSwitchRequest::matrixChange: no cast, never replaced by another pick, no world module's legacy class list).  A
// closed Secondary is dropped; a closed Primary switches to FindFallbackPrimaryClass's class, the Secondary kept when it stays open; when both close
// the Secondary is dropped first and, once that switch went through, the end of _PerformClassSwitch starts the Primary's (_ContinueClassMatrixChange,
// carried out at the next update), since a switch makes one change.  The new values ride on the LAST switch: its transaction 2 writes them into
// mw_character with its classes, memory takes them with its classes (step 7), and its matrix test judges every class of the new Primary and
// Secondary by them (_CheckClassMatrixSwitch).  So the database never holds the new values with a closed class active: a crash or a failed commit
// leaves the old values with the old classes or, between two switches, with the Secondary dropped, which the old values allow too.  A class left
// out is dormant: nothing of it moves beyond what any switch parks, and it comes back as it was when a later change opens it and it is switched to
// again.  Its equipment set is mailed when the change is final (stage 8 chunk 8.6, MailClassEquipment); it comes back with an empty set.
//
// Threads: BeginClassSwitch runs from a command (the world thread, while no map updates) or the player's map thread; OnClassSwitchCastLanded
// from Spell::cast and the rest from Player::Update, both on the player's map thread.  The state they share is the Player's own and the two
// threads never run at once for it.  The waits on the database block the player's map, as the pre-rewrite switch's did; the time is logged

namespace
{
    // A class in a slot, as the engine compares the set before and after
    struct SwitchClass
    {
        uint8 slot = 0;
        MWClassId cls;
        uint32 key = 0;
        bool firstTime = false;     // Entering classes: never played under the class system (MWClassRecordState::IsNew)
    };

    bool IsSameClass(SwitchClass const& left, SwitchClass const& right)
    {
        return left.cls == right.cls && left.key == right.key;
    }

    bool SetHasClass(std::vector<SwitchClass> const& classes, SwitchClass const& cls)
    {
        for (SwitchClass const& other : classes)
            if (IsSameClass(other, cls))
                return true;
        return false;
    }

    std::vector<SwitchClass> GetSwitchSet(MWClassId primary, uint32 primaryKey, MWClassId secondary, uint32 secondaryKey)
    {
        std::vector<SwitchClass> classes;
        SwitchClass primarySlot;
        primarySlot.slot = MW_CLASS_SLOT_PRIMARY;
        primarySlot.cls = primary;
        primarySlot.key = primaryKey;
        classes.push_back(primarySlot);
        if (secondary.IsSet())
        {
            SwitchClass secondarySlot;
            secondarySlot.slot = MW_CLASS_SLOT_SECONDARY;
            secondarySlot.cls = secondary;
            secondarySlot.key = secondaryKey;
            classes.push_back(secondarySlot);
        }
        // The Bonus has no record of its own (D5): its key is its class id
        MWClassId bonus = sMWClassMgr->GetBonusClass(primary, secondary);
        if (bonus.IsSet())
        {
            SwitchClass bonusSlot;
            bonusSlot.slot = MW_CLASS_SLOT_BONUS;
            bonusSlot.cls = bonus;
            bonusSlot.key = bonus.id;
            classes.push_back(bonusSlot);
        }
        return classes;
    }

    std::string GetSwitchClassText(MWClassId cls)
    {
        if (!cls.IsSet())
            return "none";
        return sMWClassMgr->GetClassName(cls);
    }

    void SendSwitchMessage(Player* player, std::string const& text)
    {
        if (text.empty() || !player->GetSession() || player->GetSession()->PlayerLogout())
            return;
        player->NoteClassSwitchLine(text);              // MW-DEV 68a S1: 0x55A's text if the switch is called off
        // Stage 10 chunk 10.11's fix batch (N1, N5): a border's switch tells each line once since the border began
        if (!player->ShouldTellSwitchLine(text))
            return;
        ChatHandler(player->GetSession()).SendSysMessage(text);
    }

    // Stage 10 chunk 10.11's fix batch: while a border's switch runs (the departure's, the arrival repair's), its chat lines are told once each
    // (Player::ShouldTellSwitchLine)
    class BorderChatQuietScope
    {
    public:
        BorderChatQuietScope(Player* player, bool quiet) : _player(player), _wasQuiet(player->IsBorderChatQuiet())
        {
            if (quiet)
                _player->SetBorderChatQuiet(true);
        }
        ~BorderChatQuietScope() { _player->SetBorderChatQuiet(_wasQuiet); }
        BorderChatQuietScope(BorderChatQuietScope const&) = delete;
        BorderChatQuietScope& operator=(BorderChatQuietScope const&) = delete;

    private:
        Player* _player;
        bool _wasQuiet;
    };

    // Stage 2b and 2c: the names of the roles and alignments, for messages and the log
    char const* GetMatrixRoleText(uint8 role)
    {
        static char const* const roleNames[MAX_MW_ROLES] = { "unset", "Heavy", "Light", "Caster", "Support" };
        return role < MAX_MW_ROLES ? roleNames[role] : "invalid";
    }

    char const* GetMatrixAlignmentText(uint8 alignment)
    {
        static char const* const alignmentNames[MAX_MW_ALIGNMENTS] = { "unset", "Good", "Neutral", "Evil" };
        return alignment < MAX_MW_ALIGNMENTS ? alignmentNames[alignment] : "invalid";
    }

    std::string GetMatrixValuesText(uint8 role, uint8 secondaryRole, uint8 alignment)
    {
        return Acore::StringFormat("roles {} and {}, alignment {}", GetMatrixRoleText(role), GetMatrixRoleText(secondaryRole), GetMatrixAlignmentText(alignment));
    }

    // Stage 2c: the classes the character holds a record of that are dormant now (Player::IsClassRecordDormant), for the log and GM output
    std::string GetDormantClassesText(Player const* player)
    {
        std::string text;
        for (MWClassRecordRow const& row : player->GetClassSet().records)
            if (player->IsClassRecordDormant(row))
                text += Acore::StringFormat("{}{} (world {}, level {})", text.empty() ? "" : ", ", sMWClassMgr->GetClassName(MWClassId(row.world, row.classId)), uint32(row.world),
                    uint32(row.level));
        return text.empty() ? std::string("none") : text;
    }

    std::string GetSwitchCastFailureText(SpellCastResult result)
    {
        switch (result)
        {
            case SPELL_FAILED_NOT_READY:
                return "You cannot change your class again yet: the class change is still cooling down.";
            case SPELL_FAILED_SPELL_IN_PROGRESS:
                return "You cannot change your class while you are casting something else.";
            case SPELL_FAILED_MOVING:
                return "You cannot change your class while moving.";
            case SPELL_FAILED_NOT_MOUNTED:
            case SPELL_FAILED_NOT_SHAPESHIFT:
                return "You cannot change your class while mounted or shapeshifted.";
            default:
                return Acore::StringFormat("Your class change could not start (cast result {}).", uint32(result));
        }
    }

    // Every world with a class in either set gets its handler's OnClassSwitchEnded once.  A switch that changes (or was to change) the Primary
    // tells every registered handler (stage 4, step 0b): a world module derives state from the Primary whatever classes of its world are held
    void NotifyClassSwitchEnded(Player* player, std::vector<SwitchClass> const& oldSet, std::vector<SwitchClass> const& newSet, uint8 outcome, bool primaryChanges)
    {
        player->OnClassSwitchEnded(outcome == MW_CLASS_SWITCH_CALLED_OFF);   // MW-DEV 68a S1: a player's own switch called off gets 0x55A result 1
        std::set<uint8> worlds;
        if (primaryChanges)
        {
            for (uint32 world = 0; world < 256; ++world)
                if (sMWClassMgr->GetWorldHandler(uint8(world)))
                    worlds.insert(uint8(world));
        }
        else
        {
            for (SwitchClass const& cls : oldSet)
                worlds.insert(cls.cls.world);
            for (SwitchClass const& cls : newSet)
                worlds.insert(cls.cls.world);
        }
        for (uint8 world : worlds)
            if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(world))
                handler->OnClassSwitchEnded(player, outcome);
    }

    bool RequestChangesPrimary(MWClassSwitchRequest const& request, MWActiveClass const& primary)
    {
        return request.primary != primary.cls || request.primaryKey != primary.key;
    }

    // The combination of a set: its Primary and Secondary (255, 0 for none)
    struct SwitchCombo
    {
        uint8 primaryWorld = MW_CLASS_WORLD_NONE;
        uint32 primaryKey = 0;
        uint8 secondaryWorld = MW_CLASS_WORLD_NONE;
        uint32 secondaryKey = 0;

        bool operator==(SwitchCombo const& other) const
        {
            return primaryWorld == other.primaryWorld && primaryKey == other.primaryKey && secondaryWorld == other.secondaryWorld && secondaryKey == other.secondaryKey;
        }
        std::string ToString() const
        {
            return Acore::StringFormat("({}, {}, {}, {})", uint32(primaryWorld), primaryKey, uint32(secondaryWorld), secondaryKey);
        }
    };

    // MW-DEV 18.27 old profiles: where an item of a profile that has no worn slot of its own starts in its pair's inbox (mw_character_combo_inventory.slot, a
    // byte): past every equipment group, so the reload finds no class place for it and sends it to the bags, else the mail
    constexpr uint32 MW_IMPORT_UNWORN_PLACE = 200;

    // MW-DEV 18.27 old profiles: a pre-rewrite profile a switch brings over: the class (unset: no Secondary), the pair it was made in, and what passed the
    // checks (written in transaction 2)
    struct SwitchImport
    {
        MWClassId cls;
        uint32 key = 0;
        SwitchCombo pair;
        MWClassImport rows;
        uint32 storedItems = 0;
        uint32 skippedItems = 0;
        uint32 learnedSpells = 0;       // Of its spells, those written into the learned record
    };

    // Binds guid, then the combination, from the given index
    uint8 BindSwitchCombo(CharacterDatabasePreparedStatement* stmt, uint8 index, ObjectGuid::LowType lowGuid, SwitchCombo const& combo)
    {
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, combo.primaryWorld);
        stmt->SetData(index++, combo.primaryKey);
        stmt->SetData(index++, combo.secondaryWorld);
        stmt->SetData(index++, combo.secondaryKey);
        return index;
    }

    // Stage 8 chunk 8.1 (research 12 section 5.3 step 3 a): one kind 1 row of an entering class, with where else its item is
    // (CHAR_SEL_MW_CLASS_EQUIP_CHECK).  problem is empty for a row whose item exists, is this character's and is nowhere else
    struct SwitchClassEquipRow
    {
        uint8 group = 0;
        ObjectGuid::LowType item = 0;
        uint32 itemEntry = 0;
        std::string problem;
    };

    // False when the read failed
    bool ReadSwitchClassEquipRows(ObjectGuid::LowType lowGuid, uint8 world, uint32 key, std::vector<SwitchClassEquipRow>& rows)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_CHECK);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, world);
        stmt->SetData(2, key);
        PreparedQueryResult result = CharacterDatabase.Query(stmt);
        if (!result)
            return true;    // no row: an empty set (a failed read and an empty result look the same here; the transaction's plain inserts still guard)
        do
        {
            Field* fields = result->Fetch();
            SwitchClassEquipRow row;
            row.group = fields[0].Get<uint8>();
            row.item = fields[1].Get<uint32>();
            if (fields[2].IsNull())
                row.problem = "does not exist";
            else
            {
                row.itemEntry = uint32(fields[3].Get<uint64>());
                uint64 const owner = fields[2].Get<uint64>();
                if (owner != lowGuid)
                    row.problem = Acore::StringFormat("belongs to character {}", owner);
                else if (!fields[4].IsNull())
                    row.problem = Acore::StringFormat("is in the slots or bags of character {}", fields[4].Get<uint64>());
                else if (!fields[10].IsNull())  // Stage 9 chunk 9.1: a class's carried inventory
                    row.problem = Acore::StringFormat("is in a class's carried inventory (mw_character_inventory) of character {}", fields[10].Get<uint64>());
                else if (!fields[5].IsNull())
                    row.problem = Acore::StringFormat("is in a mail to character {}", fields[5].Get<uint64>());
                else if (!fields[6].IsNull())
                    row.problem = Acore::StringFormat("is in the inbox (mw_character_combo_inventory) of character {}", fields[6].Get<uint64>());
                else if (!fields[7].IsNull())
                    row.problem = Acore::StringFormat("is in the bank of account {}", fields[7].Get<uint64>());
                else if (!fields[8].IsNull())
                    row.problem = Acore::StringFormat("is in the bank of guild {}", fields[8].Get<uint64>());
                else if (!fields[9].IsNull())
                    row.problem = Acore::StringFormat("is in auction {}", fields[9].Get<uint64>());
            }
            if (row.group >= MW_EQUIP_GROUP_COUNT && row.problem.empty())
                row.problem = Acore::StringFormat("is at group {}, which does not exist", uint32(row.group));
            rows.push_back(row);
        } while (result->NextRow());
        return true;
    }
}

// Chunk W2a (research 19 section 5 row W2): out of the anonymous namespace, bodies unchanged (the struct is in PlayerClassInventoryRows.h)
namespace MWClassInventoryRows
{
    std::string DescribeClassInventoryPlace(uint32 bag, uint8 slot)
    {
        if (bag)
            return Acore::StringFormat("bag {} place {}", bag, uint32(slot));
        if (slot >= INVENTORY_SLOT_BAG_START && slot < INVENTORY_SLOT_BAG_END)
            return Acore::StringFormat("bag place {}", uint32(slot - INVENTORY_SLOT_BAG_START));
        if (slot >= INVENTORY_SLOT_ITEM_START && slot < INVENTORY_SLOT_ITEM_END)
            return Acore::StringFormat("backpack place {}", uint32(slot - INVENTORY_SLOT_ITEM_START));
        return Acore::StringFormat("bag 0 slot {}", uint32(slot));
    }

    // Every carried inventory row of the class (CHAR_SEL_MW_CLASS_INV_CHECK), each checked as a kind 1 row is (the item exists, is the character's and is
    // nowhere else: stock rows, world item rows of any kind, a mail, the inbox, a bank, an auction), plus the inventory's own rules: a place that is a
    // carried place, a bag place holding a bag, a row in a bag only when that bag is a bag place row of the same class and only within its size, one row
    // a place, and no row of anything else inside one of its items.  False with the first problem (the class is refused whole); rows in the read's order
    bool ReadClassInventoryRows(ObjectGuid::LowType lowGuid, uint8 world, uint32 key, std::vector<ClassInventoryRow>& rows, std::string& problem)
    {
        rows.clear();
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_INV_CHECK);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, world);
        stmt->SetData(2, key);
        PreparedQueryResult result = CharacterDatabase.Query(stmt);
        if (!result)
            return true;    // no row: an empty inventory (a failed read and an empty result look the same here; the transaction's INSERT ... SELECT still guards)
        std::set<std::pair<uint32, uint8>> places;
        std::map<uint32, uint32> bagSizes;      // a bag place row's item: its size
        do
        {
            Field* fields = result->Fetch();
            ClassInventoryRow row;
            row.bag = uint32(fields[0].Get<uint64>());
            row.slot = uint8(fields[1].Get<uint64>());
            row.item = uint32(fields[2].Get<uint64>());
            std::string const what = Acore::StringFormat("the carried inventory row at {} for item {}", DescribeClassInventoryPlace(row.bag, row.slot), row.item);
            if (fields[3].IsNull())
            {
                problem = what + " does not exist";
                return false;
            }
            row.entry = uint32(fields[4].Get<uint64>());
            uint64 const owner = fields[3].Get<uint64>();
            if (owner != lowGuid)
                problem = Acore::StringFormat("{} (entry {}) belongs to character {}", what, row.entry, owner);
            else if (!fields[5].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in the slots or bags of character {}", what, row.entry, fields[5].Get<uint64>());
            else if (!fields[6].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in a world item row (character_world_item) of character {}", what, row.entry, fields[6].Get<uint64>());
            else if (!fields[7].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in a mail to character {}", what, row.entry, fields[7].Get<uint64>());
            else if (!fields[8].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in the inbox (mw_character_combo_inventory) of character {}", what, row.entry, fields[8].Get<uint64>());
            else if (!fields[9].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in the bank of account {}", what, row.entry, fields[9].Get<uint64>());
            else if (!fields[10].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in the bank of guild {}", what, row.entry, fields[10].Get<uint64>());
            else if (!fields[11].IsNull())
                problem = Acore::StringFormat("{} (entry {}) is in auction {}", what, row.entry, fields[11].Get<uint64>());
            else if (fields[12].Get<uint64>() || fields[13].Get<uint64>() || fields[14].Get<uint64>())
                problem = Acore::StringFormat("{} (entry {}) is named as their bag by {} stock rows, {} account bank rows and {} rows of another carried inventory", what, row.entry,
                    fields[12].Get<uint64>(), fields[13].Get<uint64>(), fields[14].Get<uint64>());
            if (!problem.empty())
                return false;

            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(row.entry);
            if (!proto)
                problem = Acore::StringFormat("{} (entry {}) has no item template", what, row.entry);
            else if (!places.insert(std::make_pair(row.bag, row.slot)).second)
                problem = Acore::StringFormat("{} (entry {}) is a second row at that place", what, row.entry);
            else if (!row.bag)
            {
                if (row.slot >= INVENTORY_SLOT_BAG_START && row.slot < INVENTORY_SLOT_BAG_END)
                {
                    if (proto->InventoryType != INVTYPE_BAG)
                        problem = Acore::StringFormat("{} (entry {}) is at a bag place but is not a bag", what, row.entry);
                    else
                        bagSizes[row.item] = proto->ContainerSlots;
                }
                else if (row.slot < INVENTORY_SLOT_ITEM_START || row.slot >= INVENTORY_SLOT_ITEM_END)
                    problem = Acore::StringFormat("{} (entry {}) is at no carried place", what, row.entry);
            }
            else if (!fields[15].Get<uint64>())
                problem = Acore::StringFormat("{} (entry {}) is in a bag that is no bag place row of the same class", what, row.entry);
            if (!problem.empty())
                return false;
            rows.push_back(row);
        } while (result->NextRow());

        // A row in a bag within the bag's size (the bag place rows come first in the read: bag 0)
        for (ClassInventoryRow const& row : rows)
        {
            if (!row.bag)
                continue;
            auto sizeItr = bagSizes.find(row.bag);
            if (sizeItr == bagSizes.end() || row.slot >= sizeItr->second)
            {
                problem = Acore::StringFormat("the carried inventory row at {} for item {} (entry {}) is past the bag's {} places", DescribeClassInventoryPlace(row.bag, row.slot),
                    row.item, row.entry, sizeItr == bagSizes.end() ? 0 : sizeItr->second);
                return false;
            }
        }
        return true;
    }
}

namespace
{
    // Stage 8 chunk 8.6: one item a class left a switch with, added to that class's entry
    void AddClassDroppedItem(std::vector<MWClassDroppedItems>& list, uint8 world, uint32 key, uint32 item)
    {
        for (MWClassDroppedItems& entry : list)
        {
            if (entry.world == world && entry.key == key)
            {
                entry.items.push_back(item);
                return;
            }
        }
        MWClassDroppedItems entry;
        entry.world = world;
        entry.key = key;
        entry.items.push_back(item);
        list.push_back(entry);
    }
}

// Chunk W2a: out of the anonymous namespace, body unchanged (PlayerClassInventoryRows.h; Player::AppendCarriedRowLock, PlayerCarriedAdopt.cpp)
namespace MWClassInventoryRows
{
    void AppendSwitchRowLock(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    }
}

namespace
{
    void AppendClassFlags(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid, uint8 world, uint32 key, uint32 flags)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_FLAGS);
        stmt->SetData(0, flags);
        stmt->SetData(1, lowGuid);
        stmt->SetData(2, world);
        stmt->SetData(3, key);
        trans->Append(stmt);
    }

    void AppendClassStatement(CharacterDatabaseTransaction trans, CharacterDatabaseStatements statement, ObjectGuid::LowType lowGuid, SwitchClass const& cls)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, cls.cls.world);
        stmt->SetData(2, cls.key);
        trans->Append(stmt);
    }

    void AppendComboStatement(CharacterDatabaseTransaction trans, CharacterDatabaseStatements statement, ObjectGuid::LowType lowGuid, SwitchCombo const& combo)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        BindSwitchCombo(stmt, 0, lowGuid, combo);
        trans->Append(stmt);
    }

    void AppendGuidStatement(CharacterDatabaseTransaction trans, CharacterDatabaseStatements statement, ObjectGuid::LowType lowGuid)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    }

    // Stage 4 (chunk 4.2): the tables a Primary WoW class change moves whole (spec section 3.1, D6).  Binds: delOfClass and liveFromClass
    // (guid, world, key), classFromLive (world, key, guid), deleteLive (guid).  Stage 5 (chunk 5.3, D53): character_talent is no longer one of
    // them (a WoW Secondary's talents are live beside the Primary's): talents move by build (stage 6 chunk 6.4a: ParkSwitchBuild and
    // RestoreSwitchBuild).  Glyphs stay here: the Primary slot's page is the live table, parked and restored whole under the class's OWN key (255, 0)
    // by the three glyph statements (since chunk 6.4a), so its Secondary pages never move with it; a WoW Secondary's pages are used where they rest
    // (stage 6 chunk 6.4c, research 11a 6.1), and a Secondary change moves no glyph row
    struct PrimaryClassTable
    {
        CharacterDatabaseStatements delOfClass;
        CharacterDatabaseStatements classFromLive;
        CharacterDatabaseStatements deleteLive;
        CharacterDatabaseStatements liveFromClass;
    };

    PrimaryClassTable const PrimaryClassTables[] =
    {
        { CHAR_DEL_MW_CLASS_GLYPHS_OF_CLASS, CHAR_INS_MW_CLASS_GLYPHS_FROM_LIVE, CHAR_DEL_MW_LIVE_GLYPHS, CHAR_INS_MW_LIVE_GLYPHS_FROM_CLASS },
        { CHAR_DEL_MW_CLASS_QUESTS_OF_CLASS, CHAR_INS_MW_CLASS_QUESTS_FROM_LIVE, CHAR_DEL_MW_LIVE_QUESTS, CHAR_INS_MW_LIVE_QUESTS_FROM_CLASS },
        { CHAR_DEL_MW_CLASS_QUESTS_REWARDED_OF_CLASS, CHAR_INS_MW_CLASS_QUESTS_REWARDED_FROM_LIVE, CHAR_DEL_MW_LIVE_QUESTS_REWARDED, CHAR_INS_MW_LIVE_QUESTS_REWARDED_FROM_CLASS }
    };

    // Stage 6 (chunk 6.4a, MWDevNotes research 11a 1.4): a talent build the switch moves.  The class (a WoW class in the Primary or Secondary slot;
    // the Bonus never is one, D62) and the key of its live build: its own (255, 0) in the Primary slot; in the Secondary slot its own or its
    // Secondary version under the Primary beside it, by the pair's toggle.  newPair: the pair has no toggle row yet, and transaction 2 makes it
    // with firstTalentVersion and firstGlyphVersion (research 11a 1.3)
    struct SwitchTalentBuild
    {
        uint8 slot = 0;
        uint16 classId = 0;
        MWBuildKey build;
        bool newPair = false;
        uint8 firstTalentVersion = MW_BUILD_VERSION_PRIMARY;
        uint8 firstGlyphVersion = MW_BUILD_VERSION_PRIMARY;
    };

    bool IsSwitchTalentClass(SwitchClass const& cls)
    {
        return cls.cls.world == MW_WORLD_AZEROTH && cls.slot != MW_CLASS_SLOT_BONUS && cls.cls.id > 0 && cls.cls.id <= 32;
    }

    bool HasSwitchTalentBuild(std::vector<SwitchTalentBuild> const& builds, SwitchTalentBuild const& build)
    {
        for (SwitchTalentBuild const& other : builds)
            if (other.classId == build.classId && other.build == build.build)
                return true;
        return false;
    }

    bool IsTalentOfClass(uint32 spellId, uint16 classId)
    {
        TalentSpellPos const* talentPos = GetTalentSpellPos(spellId);
        TalentEntry const* talentInfo = talentPos ? sTalentStore.LookupEntry(talentPos->talent_id) : nullptr;
        TalentTabEntry const* talentTab = talentInfo ? sTalentTabStore.LookupEntry(talentInfo->TalentTab) : nullptr;
        return talentTab && classId > 0 && classId <= 32 && (talentTab->ClassMask & (1u << (classId - 1))) != 0;
    }

    // Stage 5 (chunk 5.3, D53): a talent is its tab's class's (TalentTab.ClassMask: one class per tab; asked of the tab and not of the ownership
    // classifier, which could also name a class whose skill line teaches the same spell).  Each live talent of the class is copied (its row as
    // transaction 1 has just saved it, spec mask and all) and taken out of the live table.  Stage 6 (chunk 6.4a): under the build's key, and
    // nothing is deleted first: the engine refused the switch before anything changed when rows were already under that key (a build is in one
    // place, so they would be a wrong label), and the plain insert would fail the transaction on a duplicate.  Memory is read, never changed: a
    // switch that does not commit leaves it as it was
    void ParkSwitchBuild(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid, SwitchTalentBuild const& build, PlayerTalentMap const& talents, uint32& parked)
    {
        for (PlayerTalentMap::const_iterator itr = talents.begin(); itr != talents.end(); ++itr)
        {
            if (itr->second->State == PLAYERSPELL_REMOVED || itr->second->State == PLAYERSPELL_TEMPORARY || !IsTalentOfClass(itr->first, build.classId))
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_BUILD_TALENT_FROM_LIVE);
            stmt->SetData(0, build.build.world);
            stmt->SetData(1, build.build.key);
            stmt->SetData(2, build.build.underWorld);
            stmt->SetData(3, build.build.underKey);
            stmt->SetData(4, lowGuid);
            stmt->SetData(5, itr->first);
            trans->Append(stmt);
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_TALENT);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, itr->first);
            trans->Append(stmt);
            ++parked;
        }
    }

    // An entering build's rows come live (plain inserts: a conflict means a row is out of place, and the switch fails rather than lose either copy)
    // and are deleted from the parked table: the build's key only, never the class's other builds
    void RestoreSwitchBuild(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid, SwitchTalentBuild const& build)
    {
        for (CharacterDatabaseStatements statement : { CHAR_INS_MW_LIVE_TALENTS_FROM_BUILD, CHAR_DEL_MW_CLASS_TALENTS_OF_BUILD })
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, build.build.world);
            stmt->SetData(2, build.build.key);
            stmt->SetData(3, build.build.underWorld);
            stmt->SetData(4, build.build.underKey);
            trans->Append(stmt);
        }
    }

    void AppendClassKeyStatement(CharacterDatabaseTransaction trans, CharacterDatabaseStatements statement, ObjectGuid::LowType lowGuid, uint8 world, uint32 key)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, world);
        stmt->SetData(2, key);
        trans->Append(stmt);
    }

    void AppendClassFromLiveStatement(CharacterDatabaseTransaction trans, CharacterDatabaseStatements statement, ObjectGuid::LowType lowGuid, uint8 world, uint32 key)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(statement);
        stmt->SetData(0, world);
        stmt->SetData(1, key);
        stmt->SetData(2, lowGuid);
        trans->Append(stmt);
    }

    // Stage 4 chunk 4.5 (spec section 9 "Chunk 4.5 in detail", DESIGN.md B.0 ruling 5): pets leave and return with the class that owns them, for
    // every slot.  A pet belongs to the class stamped on its row (character_pet.mw_world, mw_class_key; Pet::_ResolveMWClassOwner stamps it at its
    // first save).  A parked pet has owner 0 and mw_owner the character, so the stock reads by owner (the stable, the character list, the pet
    // commands) pass it by.  A switch only ever updates pet rows (owner, slot, stamp), never deletes one.  One pet row as transaction 1 left it
    struct SwitchPet
    {
        uint32 id = 0;
        bool live = false;              // owner is the character (else parked: owner 0, mw_owner the character)
        uint8 slot = 0;
        uint8 type = 0;
        uint32 createdBySpell = 0;
        uint32 entry = 0;               // Chunk 24-P1b (TODO T312): the creature entry, for MWClassMgr::GetPetOwnerClass
        uint8 world = MW_CLASS_WORLD_NONE;
        uint32 key = 0;
        bool stamp = false;             // Live with no class yet; world and key are the one worked out now
        bool parks = false;             // Live, of a class the new set does not hold
        bool returns = false;           // Parked, of a class the new set holds
        uint8 newSlot = 0;              // Where a returning pet goes
    };

    struct SwitchPetPlan
    {
        std::vector<SwitchPet> pets;
        std::vector<std::pair<uint8, uint32>> parkClasses;
        std::vector<std::pair<uint8, uint32>> restoreClasses;
    };

    int32 FindSwitchClass(std::vector<SwitchClass> const& classes, uint8 world, uint32 key)
    {
        for (std::size_t i = 0; i < classes.size(); ++i)
            if (classes[i].cls.world == world && classes[i].key == key)
                return int32(i);
        return -1;
    }

    void AddSwitchPetClass(std::vector<std::pair<uint8, uint32>>& classes, uint8 world, uint32 key)
    {
        for (std::pair<uint8, uint32> const& cls : classes)
            if (cls.first == world && cls.second == key)
                return;
        classes.emplace_back(world, key);
    }

    // Reads every pet of the character (after transaction 1, so the pet that was out is saved as current) and works out what transaction 2 does
    // with them.  A live pet with no class yet takes Pet::_ResolveMWClassOwner's answer for the OLD set (the first active class that owns the spell
    // that made it; a tamed pet with none goes to an active WoW Hunter; else, chunk 24-P1b, the seated class a world module names for it); one no
    // class claims stays with the character.  Every live pet of a class the new set does not hold is parked (a leaving class's, and one left with
    // the character before chunk 4.5 by a class it no longer holds, TODO T31);
    // every parked pet of a class the new set holds comes back.  Places: one current pet (one that stays keeps slot 0, else the first returning
    // class's, in the order Primary, Secondary, Bonus; any other returning current pet goes out of slot, 100), one pet per stable slot (a returning
    // stabled pet whose slot is taken goes to a free one, else out of slot), and at most one hunter pet current or out of slot, as the stock save
    // keeps it (Pet::SavePetToDB deletes any other).  False, with reason set, when a returning hunter pet has no place (nothing has been written
    // then; the caller treats it as a switch that did not commit).  A read that returns nothing is taken as no pets
    bool PlanSwitchPets(Player* player, ObjectGuid::LowType lowGuid, std::vector<SwitchClass> const& oldSet, std::vector<SwitchClass> const& newSet,
        SwitchPetPlan& plan, std::string& reason)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_SWITCH_PETS);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, lowGuid);
        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            do
            {
                Field* fields = result->Fetch();
                SwitchPet pet;
                pet.id = fields[0].Get<uint32>();
                pet.live = fields[1].Get<uint32>() == lowGuid;
                pet.slot = fields[2].Get<uint8>();
                pet.type = fields[3].Get<uint8>();
                pet.createdBySpell = fields[4].Get<uint32>();
                pet.world = fields[5].Get<uint8>();
                pet.key = fields[6].Get<uint32>();
                pet.entry = fields[7].Get<uint32>();
                pet.newSlot = pet.slot;
                plan.pets.push_back(pet);
            } while (result->NextRow());
        }

        // The same rule as Pet::ResolveMWClassOwner (chunk 24-P1's static, with 24-P1b's third step; chunk P3 may call it here): keep the two in step
        MWClassSet const& classSet = player->GetClassSet();
        for (SwitchPet& pet : plan.pets)
        {
            if (!pet.live || pet.world != MW_CLASS_WORLD_NONE || !classSet.loaded)
                continue;
            for (MWActiveClass const& slot : classSet.slots)
            {
                if (slot.IsSet() && pet.createdBySpell != 0 && sMWClassMgr->ClassOwnsSpell(slot.cls, pet.createdBySpell))
                {
                    pet.world = slot.cls.world;
                    pet.key = slot.key;
                    pet.stamp = true;
                    break;
                }
            }
            if (!pet.stamp && pet.type == HUNTER_PET && player->HasActiveWowClass(CLASS_HUNTER))
            {
                pet.world = MW_WORLD_AZEROTH;
                pet.key = CLASS_HUNTER;
                pet.stamp = true;
            }
            // Chunk 24-P1b (TODO T312): the rule's third step, a world module's answer for a class seated now (the slot gives the key)
            if (!pet.stamp)
            {
                MWClassId const named = sMWClassMgr->GetPetOwnerClass(player, pet.createdBySpell, pet.entry);
                for (MWActiveClass const& slot : classSet.slots)
                {
                    if (named.IsSet() && slot.IsSet() && slot.cls == named)
                    {
                        pet.world = slot.cls.world;
                        pet.key = slot.key;
                        pet.stamp = true;
                        break;
                    }
                }
            }
            // 24-P3c (r24p3c-c3t F-f): the rule's last step, a triggered pet summon's own family (the Death Knight's ghoul)
            if (!pet.stamp)
                pet.stamp = Pet::ResolveOwnerBySpellFamily(player, pet.createdBySpell, pet.world, pet.key);
            if (!pet.stamp)
                LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): pet {} (spell {}) belongs to no class of the character and stays with it",
                    player->GetName(), lowGuid, pet.id, pet.createdBySpell);
        }

        // What stays live, and its places
        bool currentTaken = false;
        std::set<uint8> stableTaken;
        uint32 looseHunterPets = 0;     // Hunter pets current or out of slot
        for (SwitchPet& pet : plan.pets)
        {
            if (!pet.live)
            {
                pet.returns = pet.world != MW_CLASS_WORLD_NONE && FindSwitchClass(newSet, pet.world, pet.key) >= 0;
                if (pet.returns)
                    AddSwitchPetClass(plan.restoreClasses, pet.world, pet.key);
                continue;
            }
            if (pet.world != MW_CLASS_WORLD_NONE && FindSwitchClass(newSet, pet.world, pet.key) < 0)
            {
                pet.parks = true;
                AddSwitchPetClass(plan.parkClasses, pet.world, pet.key);
                if (FindSwitchClass(oldSet, pet.world, pet.key) < 0)
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): pet {} of class ({}, {}), which the character does not hold, is parked with it",
                        player->GetName(), lowGuid, pet.id, uint32(pet.world), pet.key);
                continue;
            }
            if (pet.slot == PET_SAVE_AS_CURRENT)
                currentTaken = true;
            else if (pet.slot >= PET_SAVE_FIRST_STABLE_SLOT && pet.slot <= PET_SAVE_LAST_STABLE_SLOT)
                stableTaken.insert(pet.slot);
            if (pet.type == HUNTER_PET && (pet.slot == PET_SAVE_AS_CURRENT || pet.slot > PET_SAVE_LAST_STABLE_SLOT))
                ++looseHunterPets;
        }

        // The returning pets, by their class's place in the new set (Primary, Secondary, Bonus), then by slot
        std::vector<SwitchPet*> returning;
        for (SwitchPet& pet : plan.pets)
            if (pet.returns)
                returning.push_back(&pet);
        std::stable_sort(returning.begin(), returning.end(), [&newSet](SwitchPet const* left, SwitchPet const* right)
        {
            int32 leftIndex = FindSwitchClass(newSet, left->world, left->key);
            int32 rightIndex = FindSwitchClass(newSet, right->world, right->key);
            if (leftIndex != rightIndex)
                return leftIndex < rightIndex;
            if (left->slot != right->slot)
                return left->slot < right->slot;
            return left->id < right->id;
        });

        PetStable const* stable = player->GetPetStable();
        uint8 const maxStabled = stable ? uint8(std::min<uint32>(stable->MaxStabledPets, MAX_PET_STABLES)) : 0;
        auto freeStableSlot = [&stableTaken, maxStabled]() -> uint8
        {
            for (uint8 slot = PET_SAVE_FIRST_STABLE_SLOT; slot <= maxStabled; ++slot)
                if (stableTaken.count(slot) == 0)
                    return slot;
            return 0;
        };
        for (SwitchPet* pet : returning)
        {
            uint8 slot = pet->slot;
            if (slot == PET_SAVE_AS_CURRENT)
            {
                // MergedWorlds 24-P3b (Rev 1 B.3, S4): with class pets on, a second returning current pet comes back out, held (slot 101)
                if (currentTaken)
                    slot = Player::IsClassPetsEnabled() ? uint8(PET_SAVE_AS_CLASS_CURRENT) : uint8(PET_SAVE_NOT_IN_SLOT);
            }
            else if (slot >= PET_SAVE_FIRST_STABLE_SLOT && slot <= PET_SAVE_LAST_STABLE_SLOT && stableTaken.count(slot) != 0)
            {
                uint8 freeSlot = freeStableSlot();
                slot = freeSlot ? freeSlot : uint8(PET_SAVE_NOT_IN_SLOT);
            }
            if (pet->type == HUNTER_PET && (slot == PET_SAVE_AS_CURRENT || slot > PET_SAVE_LAST_STABLE_SLOT))
            {
                if (looseHunterPets != 0)
                {
                    uint8 freeSlot = freeStableSlot();
                    if (!freeSlot)
                    {
                        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) was refused the switch: hunter pet {} of class ({}, {}) would come back beside another hunter pet "
                            "that is current or out of its slot, with no free stable slot", player->GetName(), lowGuid, pet->id, uint32(pet->world), pet->key);
                        reason = "Your classes cannot be changed: a pet that would come back has no free place beside your other hunter pet. Put a pet in the stable first.";
                        return false;
                    }
                    slot = freeSlot;
                }
                else
                    ++looseHunterPets;
            }
            if (slot == PET_SAVE_AS_CURRENT)
                currentTaken = true;
            else if (slot >= PET_SAVE_FIRST_STABLE_SLOT && slot <= PET_SAVE_LAST_STABLE_SLOT)
                stableTaken.insert(slot);
            pet->newSlot = slot;
            if (slot != pet->slot)
                LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): returning pet {} of class ({}, {}) goes from slot {} to slot {} (its place is taken)",
                    player->GetName(), lowGuid, pet->id, uint32(pet->world), pet->key, uint32(pet->slot), uint32(slot));
        }
        return true;
    }

    // Transaction 2's pet statements (step 7 item 11): stamps, then the parking, then the places of the returning pets, then their return
    void AppendSwitchPetStatements(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid, SwitchPetPlan const& plan)
    {
        for (SwitchPet const& pet : plan.pets)
        {
            if (!pet.stamp)
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_PET_STAMP);
            stmt->SetData(0, pet.world);
            stmt->SetData(1, pet.key);
            stmt->SetData(2, pet.id);
            stmt->SetData(3, lowGuid);
            trans->Append(stmt);
        }
        for (std::pair<uint8, uint32> const& cls : plan.parkClasses)
            AppendClassKeyStatement(trans, CHAR_UPD_MW_PETS_PARK, lowGuid, cls.first, cls.second);
        for (SwitchPet const& pet : plan.pets)
        {
            if (!pet.returns || pet.newSlot == pet.slot)
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_PARKED_PET_SLOT);
            stmt->SetData(0, pet.newSlot);
            stmt->SetData(1, pet.id);
            stmt->SetData(2, lowGuid);
            trans->Append(stmt);
        }
        for (std::pair<uint8, uint32> const& cls : plan.restoreClasses)
            AppendClassKeyStatement(trans, CHAR_UPD_MW_PETS_RESTORE, lowGuid, cls.first, cls.second);
    }

    // Brief point 3: a summon that is not the pet (a guardian, a totem, a companion) stays through a switch when a class of the new set owns the
    // spell that made it, or when it is a character-wide spell (a companion) no leaving class owns.  Every other one ends, as at a logout: one
    // whose spell no class owns cannot be told apart from a class's, since a class's summon is often made by a triggered spell no class learns
    // (Raise Dead 46584 makes its ghoul with a second spell its own effects name: the guardian's, or with Master of Ghouls the pet's), and an
    // item's guardian ended at every switch before chunk 4.5 too
    bool SummonStaysThroughSwitch(uint32 spellId, std::vector<SwitchClass> const& leaving, std::vector<MWClassId> const& newClasses)
    {
        if (spellId == 0)
            return false;
        if (!sMWClassMgr->GetOwnersAmong(newClasses, spellId).empty())
            return true;
        for (SwitchClass const& cls : leaving)
            if (sMWClassMgr->ClassOwnsSpell(cls.cls, spellId))
                return false;
        return sMWClassMgr->IsCharacterWideSpell(spellId);
    }

    char const* GetSwitchSlotText(bool primary)
    {
        return primary ? "Primary" : "Secondary";
    }

    // The legacy import's worn item check (stage 3a-3; CHAR_SEL_MW_IMPORT_ITEM_CHECK, a blocking read).  An item a pre-rewrite profile names can be
    // brought over only if it exists, is this character's and is nowhere else (DESIGN.md I3: an item is in exactly one place).  False when the
    // read failed.  Otherwise reason is empty for an item that passes, and ownLive says it failed only for being in this character's own slots or
    // bags already (the profile's row is stale, nothing is wrong)
    // MW-DEV 18.27 old profiles: the rig's reads that fail (MW.TestTools.ImportReadFail: 1 the profile, 2 its worn items), only with MW.TestTools.Enable
    bool IsImportReadFailedByTest(uint32 what)
    {
        return sMWSelfTest->IsTestToolsEnabled() && sConfigMgr->GetOption<uint32>("MW.TestTools.ImportReadFail", 0, false) == what;
    }

    bool CheckImportItem(ObjectGuid::LowType lowGuid, uint32 itemGuid, uint32& itemEntry, std::string& reason, bool& ownLive)
    {
        itemEntry = 0;
        reason.clear();
        ownLive = false;
        if (IsImportReadFailedByTest(2))
            return false;

        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_IMPORT_ITEM_CHECK);
        for (uint8 i = 0; i < 10; ++i)     // Stage 9 chunk 9.1: the tenth, a class's carried inventory
            stmt->SetData(i, itemGuid);
        PreparedQueryResult result = CharacterDatabase.Query(stmt);
        if (!result)
            return false;

        Field* fields = result->Fetch();
        if (fields[0].IsNull())
        {
            reason = "does not exist";
            return true;
        }
        uint64 owner = fields[0].Get<uint64>();
        itemEntry = uint32(fields[1].Get<uint64>());
        if (owner != lowGuid)
            reason = Acore::StringFormat("belongs to character {}", owner);
        else if (!fields[2].IsNull())
        {
            ownLive = fields[2].Get<uint64>() == lowGuid;
            reason = ownLive ? std::string("is already in this character's slots or bags") : Acore::StringFormat("is in the slots or bags of character {}", fields[2].Get<uint64>());
        }
        else if (!fields[9].IsNull())
        {
            // Stage 9 chunk 9.1: a class's carried inventory is the character's bags too (the profile's row is stale when it is this character's)
            ownLive = fields[9].Get<uint64>() == lowGuid;
            reason = ownLive ? std::string("is already in this character's carried inventory of a class") : Acore::StringFormat("is in a class's carried inventory of character {}", fields[9].Get<uint64>());
        }
        else if (!fields[3].IsNull())
            reason = Acore::StringFormat("is in a world container of character {}", fields[3].Get<uint64>());
        else if (!fields[4].IsNull())
            reason = Acore::StringFormat("is in a class combination's stored gear of character {}", fields[4].Get<uint64>());
        else if (!fields[5].IsNull())
            reason = Acore::StringFormat("is in a mail to character {}", fields[5].Get<uint64>());
        else if (!fields[6].IsNull())
            reason = Acore::StringFormat("is in the bank of account {}", fields[6].Get<uint64>());
        else if (!fields[7].IsNull())
            reason = Acore::StringFormat("is in the bank of guild {}", fields[7].Get<uint64>());
        else if (!fields[8].IsNull())
            reason = Acore::StringFormat("is in auction {}", fields[8].Get<uint64>());
        return true;
    }
}

bool Player::IsInPlaceFormHere() const
{
    return m_mwGameFormWorld != MW_CLASS_WORLD_NONE && IsInWorld() && m_mwGameFormWorld == MapWorlds::GetWorldOfMap(GetMapId());
}

bool Player::CanSwitchClassesNow(std::string& reason, bool border, bool inPlace) const
{
    // Lane Core classset31 step D (D10 = A): an in-place request (MWClassSwitchRequest::inPlace) is asked in the form of the map stood on: its form test
    // and the form's borrowed slots are passed, nothing else.  Any other form state (another world's form, a module's own "cannot use abilities" state
    // with no form) refuses as before
    bool const formHere = inPlace && IsInPlaceFormHere();
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLogout())
        reason = "You cannot change your class right now.";
    else if (!IsAlive())
        reason = "You cannot change your class while dead.";
    else if (IsInCombat())
        reason = "You cannot change your class while in combat.";
    else if (IsInFlight())
        reason = "You cannot change your class while on a flight path.";
    else if (IsCharmed() || GetVehicle())
        reason = "You cannot change your class while something else has control of your character.";
    else if (duel)
        reason = "You cannot change your class during a duel.";
    // Stage 10 chunk 10.11's fix batch (research 15a sections 2.4 and 6.4, D384): a border request passes the battleground and queue tests (the
    // invitation's own teleport is the usual border; a queue still held after another border is left, Player::LeaveQueuesAfterBorder)
    else if (!border && (InBattleground() || InBattlegroundQueue()))
        reason = "You cannot change your class while in a battleground or in the queue for one.";
    // A game identity form (RO, CoH) wears and uses the other game's things, which the switch would park as the class's
    else if (!formHere && !sScriptMgr->OnPlayerCanUseClassAbilities(const_cast<Player*>(this)))
        reason = "You cannot change your class while you are in another world's form.";
    // Stage 9 chunk 9.3 (research 13 sections 4.5 and 7.1, D311): nor while a game module has its own set in the stock carried slots, which the form
    // hook above does not see out of a form (mod-rowow's Ragnarok page viewed: its registered test).  Since chunk W1 (T127) a Midgard item in the bags
    // alone no longer refuses a class change
    else if (formHere ? AreCarriedSlotsBorrowedApartFromForm() : AreCarriedSlotsBorrowed())
        reason = "You cannot change your class while another world's set is in your bags.";
    else
    {
        // Queues are matched on level and role.  A group the dungeon finder already made is left alone
        lfg::LfgState lfgState = sLFGMgr->GetState(GetGUID());
        if (!border && (lfgState == lfg::LFG_STATE_ROLECHECK || lfgState == lfg::LFG_STATE_QUEUED || lfgState == lfg::LFG_STATE_PROPOSAL))
            reason = "You cannot change your class while in the dungeon finder queue.";
        else
            return true;
    }
    return false;
}

// The character's state, then the world handlers: each class leaving or entering a slot is put to the handler of its world (and of the other
// side's, when that is another world), with the slot and the whole request.  When the request changes the Primary, the Secondary it keeps is
// put to its world's handler too (from == to): it may not go with the new Primary (stage 4, step 0a, D16)
bool Player::_CanSwitchClassSet(MWClassSwitchRequest const& request, std::string& reason)
{
    if (!CanSwitchClassesNow(reason, request.border, request.inPlace))
        return false;
    if (!_CheckClassMatrixSwitch(request, reason))
        return false;

    bool const primaryChanges = RequestChangesPrimary(request, GetPrimaryClass());
    std::vector<SwitchClass> oldSet = GetSwitchSet(GetPrimaryClass().cls, GetPrimaryClass().key, GetSecondaryClass().cls, GetSecondaryClass().key);
    std::vector<SwitchClass> newSet = GetSwitchSet(request.primary, request.primaryKey, request.secondary, request.secondaryKey);
    for (uint8 slot = 0; slot < MAX_MW_CLASS_SLOTS; ++slot)
    {
        SwitchClass from;
        SwitchClass to;
        for (SwitchClass const& cls : oldSet)
            if (cls.slot == slot)
                from = cls;
        for (SwitchClass const& cls : newSet)
            if (cls.slot == slot)
                to = cls;
        if (IsSameClass(from, to) && !(primaryChanges && slot == MW_CLASS_SLOT_SECONDARY && from.cls.IsSet()))
            continue;

        std::set<uint8> worlds;
        if (from.cls.IsSet())
            worlds.insert(from.cls.world);
        if (to.cls.IsSet())
            worlds.insert(to.cls.world);
        for (uint8 world : worlds)
        {
            MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(world);
            if (handler && !handler->CanSwitch(this, slot, from.cls, to.cls, request, reason))
            {
                if (reason.empty())
                    reason = "You cannot change to that class right now.";
                return false;
            }
        }
    }
    return true;
}

// Stage 2b (D41, D42): the class matrix, for a character whose two roles and alignment are all set (one with any unset keeps the rules it had,
// and for one with them set the world modules skip their legacy class lists).  Each class entering the Primary or the Secondary slot must be open
// to the character; a class kept in its slot is open already (a change of roles or alignment that would close it switches it out, stage 2c) and
// the Bonus is derived, never tested (D43).  Stage 2c: a switch that lands new roles and alignment (a change of them) is judged by those, and
// every class of its new Primary and Secondary is tested, the kept ones too: the one switch that writes the new values never writes them with a
// closed class active.  The engine's own limits stay where they are: a class the matrix opens may still be one a slot cannot take yet, and that
// refusal comes from _CheckPrimaryClassRequest or the world handlers.  Startup data and the player's own set: its own thread
bool Player::_CheckClassMatrixSwitch(MWClassSwitchRequest const& request, std::string& reason) const
{
    if (!HasClassMatrixAttributes(request))
        return true;

    MWClassSet const& classSet = m_mwClassSet;
    uint8 const role = request.landsMatrixValues ? request.role : classSet.role;
    uint8 const secondaryRole = request.landsMatrixValues ? request.secondaryRole : classSet.secondaryRole;
    uint8 const alignment = request.landsMatrixValues ? request.alignment : classSet.alignment;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();

    struct Entering { MWClassId cls; char const* slotName; };
    std::vector<Entering> entering;
    if (request.landsMatrixValues || request.primary != primary.cls || request.primaryKey != primary.key)
        entering.push_back({ request.primary, "Primary" });
    if (request.secondary.IsSet() && (request.landsMatrixValues || !secondary.IsSet() || request.secondary != secondary.cls || request.secondaryKey != secondary.key))
        entering.push_back({ request.secondary, "Secondary" });

    for (Entering const& cls : entering)
    {
        uint32 reasons = GetClassClosedReasons(cls.cls, request);
        if (reasons == 0)
            continue;

        std::vector<std::string> parts;
        if (reasons & MW_CLASS_CLOSED_UNKNOWN)
            parts.push_back("is not a class you can take");
        if (reasons & MW_CLASS_CLOSED_GENDER)
            parts.push_back("is not open to your gender");
        if (reasons & MW_CLASS_CLOSED_ALIGNMENT)
            parts.push_back(Acore::StringFormat("is not open to your alignment ({})", GetMatrixAlignmentText(alignment)));
        if (reasons & MW_CLASS_CLOSED_ROLE)
            parts.push_back(Acore::StringFormat("is not open to your roles ({} and {})", GetMatrixRoleText(role), GetMatrixRoleText(secondaryRole)));
        std::string text;
        for (size_t i = 0; i < parts.size(); ++i)
            text += (i == 0 ? "" : (i + 1 == parts.size() ? " and " : ", ")) + parts[i];
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your {} class: it {}.", GetSwitchClassText(cls.cls), cls.slotName, text);
        return false;
    }
    return true;
}

// Stage 4 (chunk 4.2, spec section 5 step 1): a request that changes the Primary, validated before anything else, at the request and again
// before it is carried out.  The class byte is only ever written from a class that passed this (and the reload checks the row again, step 9a).
// Stage 5b (chunk 5b.1, research 10 section 7.4 item 4): a Primary of any world the gate opens and that has a class handler (_CheckPrimaryClassCandidate).
// MW-DEV 18.27 old profiles: one with a pre-rewrite profile waiting is let through, the switch brings the profile over (_PerformClassSwitch)
bool Player::_CheckPrimaryClassRequest(MWClassSwitchRequest const& request, std::string& reason)
{
    MWActiveClass const& secondary = GetSecondaryClass();

    // A class's record key is its class id in every world (D75, D362)
    if (request.primaryKey != request.primary.id)
    {
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Primary class.", GetSwitchClassText(request.primary));
        return false;
    }
    if (!_CheckPrimaryClassCandidate(request.primary, reason))
        return false;
    // Stage 10 chunk 10.11 (research 15a section 4, D386; TODO T232 a): a class is the Primary only where the place's class rule (mw_world_rule) lets it
    // be, whoever asks (a GM's .mwclass primary and .mwclass set included, and since gate plan C1 (2026-12-15) GM .mwclass forceset too: ignorePlace
    // no longer skips it); the place is a border's destination, else the map stood on
    uint8 placeWorld = MW_CLASS_WORLD_NONE;
    uint8 placePlane = 0;
    _GetSwitchPlace(request, placeWorld, placePlane);
    if (!sMWClassMgr->CanClassBeInSlotAt(request.primary, MW_CLASS_SLOT_PRIMARY, placeWorld, placePlane))
    {
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Primary class in {}.", GetSwitchClassText(request.primary), MWWorlds::GetWorldName(placeWorld));
        return false;
    }

    // One change at a time, unless the request is flagged bothSlots or border (stage 10 chunk 10.10; research 15a section 2.3, D375)
    bool const sameSecondary = request.secondary.IsSet()
        ? (secondary.IsSet() && secondary.cls == request.secondary && secondary.key == request.secondaryKey)
        : !secondary.IsSet();
    if (!sameSecondary && !request.bothSlots && !request.border)
    {
        reason = "Change one class at a time: your Primary class or your Secondary class.";
        return false;
    }
    // Stage 5 (chunk 5.3, research 10 section 5.3 item 6): a Primary change beside a WoW Secondary is allowed (chunk 5.2 refused it): talents are
    // parked by class, so the outgoing Primary parks its own talents and the kept Secondary's stay live.  The kept Secondary itself is still put
    // to _CheckSecondaryClassRequest (not the Primary's class) and to its world's handler (_CanSwitchClassSet).  Chunk 5.4: a kept Death Knight
    // Secondary is allowed beside any Primary change; the reload sets its runes up again with the new class byte (InitRunes)

    // Pets move with their class since chunk 4.5 (_PerformClassSwitch, PlanSwitchPets): a character with a pet can change its Primary
    return true;
}

// Stage 5 (chunk 5.1, D61; research 10 section 5.1 step 6): every request, a GM's, a player's or the system's own (stage 2c), at the request and
// again before it is carried out.  (1) A class sits in one slot only: its parked rows, record and pets are keyed by the class, not by the slot, so
// the same class in both slots would park and restore against itself; it moves between slots in two switches.  (2) Stage 5 (chunk 5.2, research 10
// section 5.2 step 2): a WoW class may be the Secondary when the engine and the loaders can index it: a playable class with a ChrClasses row and a
// mw_class row, create info for the character's native and current race (LearnDefaultSkills reads it at every load), and a record key equal to
// its class id (a WoW class's record is keyed by its id).  Whether the class may go with the character's roles and alignment is the class
// matrix's (_CheckClassMatrixSwitch, when they are all set); with them unset no rule exists for a WoW Secondary and the GM command is the only way
// to one (D68).  No request a character with one WoW class makes is refused here: its Secondary is an EverQuest class or none.  (3) Stage 5 (chunk
// 5.4, research 10 section 5.4 item 5, D60): the Death Knight may be the Secondary (chunk 5.2 refused it): every Player has a runes block (D52)
// and HasRunes() follows the class set, so it has runes and runic power (its mw_class power mask) and none of the Death Knight's character
// rules, which are the real Primary's (Player::IsClass, CLASS_CONTEXT_INIT, TELEPORT, GRAVEYARD, TALENT_POINT_CALC, SKILL, QUEST).  D30 extended:
// no Death Knight enters or leaves the Secondary slot on map 609 (Acherus), as none enters or leaves the Primary slot there
// (_CheckPrimaryClassCandidate), and Player::TeleportTo lets no character with a Death Knight Secondary onto it, so the start zone's scripts
// never meet a Death Knight that is not the character's Primary.  A Secondary the request keeps is not a change, so a Primary change beside a
// kept Death Knight Secondary is not refused by it (the character cannot be on map 609 then).  No GM exemption, as for the Primary.  Reads the
// request, the registry and startup data; the player's thread
bool Player::_CheckSecondaryClassRequest(MWClassSwitchRequest const& request, std::string& reason) const
{
    MWClassId const deathKnight(MW_WORLD_AZEROTH, CLASS_DEATH_KNIGHT);
    MWActiveClass const& currentSecondary = GetSecondaryClass();
    bool const secondaryKept = request.secondary.IsSet() ? (currentSecondary.IsSet() && currentSecondary.cls == request.secondary)
        : !currentSecondary.IsSet();
    if (!secondaryKept && GetMapId() == MAP_EBON_HOLD && ((request.secondary.IsSet() && request.secondary == deathKnight)
        || (currentSecondary.IsSet() && currentSecondary.cls == deathKnight)))
    {
        reason = "Your Secondary class cannot be changed to or from Death Knight in Acherus: The Ebon Hold.";
        return false;
    }

    if (!request.secondary.IsSet())
        return true;
    if (request.primary.IsSet() && request.secondary == request.primary)
    {
        reason = "A class cannot be both your Primary and your Secondary class.";
        return false;
    }
    // Stage 10 chunk 10.1 (research 15 section 2.5): a class enters the slot only if it is offered (a world with a class handler, not flagged off).
    // Without it a Ragnarok or City of Heroes row would pass: no handler of its world is there to refuse it in _CanSwitchClassSet.  A Secondary the
    // request keeps is not entering and is never refused here
    if (!secondaryKept && !sMWClassMgr->IsClassOffered(request.secondary))
    {
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Secondary class: it is not a class you can take yet.", GetSwitchClassText(request.secondary));
        return false;
    }
    // Stage 10 chunk 10.11 (TODO T232 a, D386): a class entering the Secondary slot, whoever asks (GM .mwclass forceset included since gate plan C1,
    // 2026-12-15: MWClassSwitchRequest::ignorePlace no longer skips it), only where the place's class rule lets it be the Secondary (a border's
    // destination, else the map stood on).  A Secondary the request keeps is not judged.  The T211 Secondary lock of Midgard and Primal Earth, once asked
    // first here, was dropped 2026-12-15 (Nathan D10)
    if (!secondaryKept)
    {
        uint8 placeWorld = MW_CLASS_WORLD_NONE;
        uint8 placePlane = 0;
        _GetSwitchPlace(request, placeWorld, placePlane);
        if (!sMWClassMgr->CanClassBeInSlotAt(request.secondary, MW_CLASS_SLOT_SECONDARY, placeWorld, placePlane))
        {
            reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Secondary class in {}.", GetSwitchClassText(request.secondary), MWWorlds::GetWorldName(placeWorld));
            return false;
        }
    }
    if (request.secondary.world == MW_WORLD_AZEROTH)
    {
        uint16 const classId = request.secondary.id;
        std::string const targetName = GetSwitchClassText(request.secondary);
        bool const playable = classId != 0 && classId < 32 && (CLASSMASK_ALL_PLAYABLE & (1u << (classId - 1))) != 0;
        if (!playable || !sChrClassesStore.LookupEntry(classId) || !sMWClassMgr->GetClassInfo(request.secondary) || request.secondaryKey != classId)
        {
            reason = "That is not a class your Secondary class can be changed to.";
            return false;
        }
        if (!sObjectMgr->GetPlayerInfo(getRace(true), classId) || !sObjectMgr->GetPlayerInfo(getRace(), classId))
        {
            reason = Acore::StringFormat("Your race cannot be a |cff4CFF00{}|r.", targetName);
            return false;
        }
    }
    return true;
}

// Stage 2c: the part of _CheckPrimaryClassRequest about the class alone (the Primary fallback, FindFallbackPrimaryClass, asks it of every
// candidate): whether the engine can seat it as this character's Primary today.  Stage 5b (chunk 5b.1, research 10 section 7.4 item 4): a class of
// any world that THE GATE opens (MWClassMgr::CanClassOfWorldBePrimary, asked of the current Primary's world and of the new one's (since stage 10 chunk
// 10.10 also Midgard and Primal Earth, whose handlers say CanBePrimary; the place a class may be the Primary in is chunk 10.11's): closed for every
// world but Azeroth until chunk 5b.2, which opened Norrath) and that has a world handler; every test made on the class id before is made on the class byte it gives
// (MWClassMgr::GetClassByte: the id of a WoW class, the stand-in of another world's).  For a WoW class the byte is its id, so each test is the one
// it was.  Registry rows, startup data and the player's own set: the player's thread
bool Player::_CheckPrimaryClassCandidate(MWClassId cls, std::string& reason) const
{
    MWActiveClass const& primary = GetPrimaryClass();
    std::string const targetName = GetSwitchClassText(cls);

    // The gate, and the key: a class's record key is its class id in every world (D75, D362)
    if (!sMWClassMgr->CanClassOfWorldBePrimary(primary.cls.world) || primary.key != primary.cls.id || !sMWClassMgr->CanClassOfWorldBePrimary(cls.world)
        || !sMWClassMgr->GetWorldHandler(cls.world))
    {
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Primary class.", targetName);
        return false;
    }
    // Stage 10 chunk 10.1: the class must be offered too (a class flagged off in a world the gate opens; the fallback asks this of every class)
    if (!sMWClassMgr->IsClassOffered(cls))
    {
        reason = Acore::StringFormat("|cffFF0000{}|r cannot be your Primary class: it is not a class you can take yet.", targetName);
        return false;
    }

    // The client crashes on a class byte with no ChrClasses.dbc row, and the power mask comes from mw_class.  The registry checked the stand-in
    // at load (0: none valid)
    uint8 const classByte = sMWClassMgr->GetClassByte(cls);
    bool const playable = classByte != 0 && classByte < 32 && (CLASSMASK_ALL_PLAYABLE & (1u << (classByte - 1))) != 0;
    if (!playable || !sChrClassesStore.LookupEntry(classByte) || !sMWClassMgr->GetClassInfo(cls))
    {
        reason = "That is not a class your Primary class can be changed to.";
        return false;
    }

    // Chunk 4.4 (spec section 6, D30): the Death Knight's start zone keeps a Death Knight in it until it learns Death Gate (teleport, summon and
    // queue locks, talent points counted by the map), and those locks assume the class, so no change to or from Death Knight there.  The heroic
    // class creation limits are not applied (D28: the only trigger is a GM command).  Stage 5b: a REAL Death Knight (a Shadow Knight's stand-in
    // byte is the Death Knight's, D73, and none of those locks applies to it)
    MWClassId const deathKnight(MW_WORLD_AZEROTH, CLASS_DEATH_KNIGHT);
    if ((cls == deathKnight || primary.cls == deathKnight) && GetMapId() == MAP_EBON_HOLD)
    {
        reason = "Your Primary class cannot be changed to or from Death Knight in Acherus: The Ebon Hold.";
        return false;
    }

    // Dereferenced unchecked by the loaders (LoadFromDB's position fallback, LearnDefaultSkills, LearnCustomSpells)
    if (!sObjectMgr->GetPlayerInfo(getRace(true), classByte) || !sObjectMgr->GetPlayerInfo(getRace(), classByte))
    {
        reason = Acore::StringFormat("Your race cannot be a |cff4CFF00{}|r.", targetName);
        return false;
    }

    // A class with no level stats would load with no health.  The level it will have: its record's, else the start level
    uint8 level = GetNewClassStartLevel(cls);
    if (MWClassRecordRow const* row = GetClassRecord(cls.world, cls.id))
        level = std::max<uint8>(row->level, 1);
    PlayerClassLevelInfo levelInfo;
    sObjectMgr->GetPlayerClassLevelInfo(classByte, level, &levelInfo);
    if (levelInfo.basehealth == 0)
    {
        LOG_ERROR("entities.player", "Player::_CheckPrimaryClassCandidate: class {} has no base health at level {} (player_class_stats), so player {} ({}) cannot take {} as Primary",
            uint32(classByte), uint32(level), GetName(), GetGUID().GetCounter(), targetName);
        reason = Acore::StringFormat("|cff4CFF00{}|r cannot be your Primary class right now.", targetName);
        return false;
    }
    return true;
}

// MW-DEV 18.27 old profiles (Player.h).  The switch reads the profile again and checks its items; what fails there is remembered for this border
bool Player::_IsClassImportReadable(MWClassId cls, uint32 key)
{
    if (std::find(m_mwBorderImportUnread.begin(), m_mwBorderImportUnread.end(), cls) != m_mwBorderImportUnread.end())
        return false;
    bool pending = false;
    MWClassImport import;
    std::string refusal;
    if (!QueryClassImport(cls, key, pending, import, refusal))
    {
        LOG_ERROR("entities.player", "Player::_IsClassImportReadable: could not read whether class ({}, {}) of player {} ({}) has a pre-rewrite profile waiting; it is not seated at this border",
            uint32(cls.world), key, GetName(), GetGUID().GetCounter());
        return false;
    }
    return !pending || refusal.empty();
}

// Stage 4 (chunk 4.2, spec section 5 step 2): the character's state, for a Primary change only (a Secondary change keeps CanSwitchClassesNow's
// rules).  The level and role change under a group and an instance (D31); a resurrection offer and a pending instance bind refer to the old state
bool Player::_CanChangePrimaryClassNow(std::string& reason, bool border) const
{
    // Stage 10 chunk 10.11's fix batch (research 15a section 2.4, D384): not for a border request, at the departure (the character leaves that map in
    // the same call) and in the arrival repair (a character unfit inside an instance is worse than a level that changes under its group)
    if (!border && GetMap() && GetMap()->Instanceable())
        reason = "You cannot change your Primary class inside a dungeon, raid, battleground or arena.";
    // T1584: the core remembers an offered resurrection until the next death, a refusal or the login, also after it was accepted: it only counts
    // while the character is down
    else if (!IsAlive() && isResurrectRequested())
        reason = "You cannot change your Primary class while a resurrection is offered to you.";
    else if (HasPendingBind())
        reason = "You cannot change your Primary class while you are being saved to an instance.";
    else
        return true;
    return false;
}

// Stage 2c (D47; U1 still to be confirmed by Nathan: "the first available primary in the list").  The ONE ordering function of the Primary
// fallback: two passes over the registry's order (world, then class id: MWClassMgr::GetClassIds), first the classes the character holds a record of
// (nobody lands in a new level 1 class while an open one it has played is there), then the others; the first class open under the given values
// that the engine can seat as Primary today (_CheckPrimaryClassCandidate) is the one.  The current Primary is never its own fallback.  Stage 5
// (chunk 5.1, D61, D82): nor is the class of the Secondary the change keeps (keptSecondary): the request would be refused (_CheckSecondaryClassRequest)
// and the whole change called off.  Stage 5b (chunk 5b.2): with Norrath open, a kept EverQuest Secondary would pass the candidate test, so this is
// what keeps the fallback off it.
// Startup data and the player's own records: the thread that runs the player
MWClassId Player::FindFallbackPrimaryClass(uint8 primaryRole, uint8 secondaryRole, uint8 alignment, MWClassId keptSecondary)
{
    MWActiveClass const& primary = GetPrimaryClass();
    uint32 const placeMapId = GetMapId();
    uint8 const placeWorld = MapWorlds::GetWorldOfMap(placeMapId);
    uint8 const placePlane = MapWorlds::GetPlaneOfMap(placeMapId);
    MWWorldRule placeRule;
    bool const hasPlaceRule = sMWClassMgr->GetWorldRule(placeWorld, placePlane, placeRule);
    for (bool held : { true, false })
    {
        for (MWClassId const& cls : sMWClassMgr->GetClassIds())
        {
            if (cls == primary.cls)
                continue;
            if (keptSecondary.IsSet() && cls == keptSecondary)
                continue;
            // Stage 10 chunk 10.10: the gate opens Midgard and Primal Earth to an explicit pick only.  Stage 10 chunk 10.11 (research 15a section 4's
            // last row): the place stood on judges the class (mw_world_rule); a place with no rule keeps 10.10's test (Azeroth and Norrath only), so
            // the registry's order (a held Ragnarok record before any Norrath class) never seats one where no rule says it may be
            if (hasPlaceRule ? !sMWClassMgr->CanClassBeInSlotAt(cls, MW_CLASS_SLOT_PRIMARY, placeWorld, placePlane) : !MWClassMgr::CanClassOfWorldBePrimaryByDefault(cls.world))
                continue;
            // A class's record key is its class id (D75, D362)
            if ((GetClassRecord(cls.world, cls.id) != nullptr) != held)
                continue;
            if (sMWClassMgr->GetClassClosedReasons(cls, GetIdentityGender(cls.world), alignment, primaryRole, secondaryRole) != 0)   // Research 18 chunk 18.3: the class's world's gender
                continue;
            std::string reason;
            if (!_CheckPrimaryClassCandidate(cls, reason))
                continue;
            return cls;
        }
    }
    return MWClassId();
}

// Stage 2c (D44, D47; DESIGN.md section 9): a change of a character's roles or alignment, the one entry point (GM .mwclass role, alignment and
// attributes; later an in-game event).  Dormancy is derived, never stored (Player::IsClassRecordDormant): a class the character holds a record of is
// dormant while its roles and alignment are all set and the class is not open to it; every row of it stays as it is, so it comes back as it was when
// a later change opens it.  What the new values close of the active Primary and Secondary decides what happens (none closes while any of the three
// is unset: the matrix is then not in force; the Bonus is never put to it, D43):
//   - nothing: the values are set at once, as stage 2b did;
//   - the Secondary: a switch to no Secondary, which lands the values;
//   - the Primary: a switch to the fallback Primary (FindFallbackPrimaryClass), the Secondary kept (it is open), which lands the values;
//   - both: the Secondary is dropped first and the Primary falls back in a second switch, which lands the values.  The engine makes one change per
//     switch (_CheckPrimaryClassRequest), so the end of the first switch starts the second (_ContinueClassMatrixChange).
// The switches are the system's (MWClassSwitchRequest::matrixChange): no cast, no cooldown, no world module's legacy class list.  The whole change is
// refused, and nothing changes, when another class change is under way, when a switch it needs cannot run now (CanSwitchClassesNow, and for a
// Primary fallback _CanChangePrimaryClassNow: combat, death, a flight, a duel, a battleground or its queue, the dungeon finder queue, another world's
// form, an instance map, a resurrection offered, an instance bind pending), or when no class would be open as the Primary.
//
// TODO (stage 2c, in-game events): a change that cannot switch now is refused.  An in-game event that must not fail (a quest reward, a scripted
// NPC) would need it deferred instead: the wanted values kept on the character and saved (a logout must not lose them; the values themselves are
// NOT applied meanwhile, since they would close an active class), retried from Player::Update once CanSwitchClassesNow (and, for a Primary
// fallback, _CanChangePrimaryClassNow) passes, the player told that it waits, and a later change replacing a waiting one.  Not built.
//
// Stage 8 chunk 8.6 (D44, D48, D49; research 12 section 8; TODO T79 a): once the change is final (here at once when no switch is needed, else at the
// end of the switch that lands the values), every class with an equipment set that the values close and that is in no slot has its set mailed,
// whichever slot it had, the Bonus's included (_MailClosedClassEquipment, MailClassEquipment; the owner's rule of 2026-12-04: the Bonus is always
// assumed open, so it is no special case).  Not mailed: a class still active (only a Bonus the data closes: logged), its bag inventory (stage 9), its
// spells, pets, the shared bags, the banks and the light source slot.  A class closed while the character is offline, or by a change of the matrix
// DATA, is not acted on then (TODO T79 c): its rows stay until the next change of roles or alignment, which mails them.
//
// The thread that runs the player: a GM command's (the world thread while the maps are not updating), an event's (the player's map thread)
bool Player::ChangeClassMatrixAttributes(uint8 primaryRole, uint8 secondaryRole, uint8 alignment, std::string* refusal, std::string* outcome, uint8 servicePick)
{
    auto refuse = [refusal](std::string const& text)
    {
        if (refusal)
            *refusal = text;
        return false;
    };

    if (!m_mwClassSet.loaded)
        return refuse("Your roles and alignment cannot be changed right now.");
    if (primaryRole >= MAX_MW_ROLES || secondaryRole >= MAX_MW_ROLES)
        return refuse("That is not a role.");
    if (alignment >= MAX_MW_ALIGNMENTS)
        return refuse("That is not an alignment.");
    if ((primaryRole == MW_ROLE_UNSET) != (secondaryRole == MW_ROLE_UNSET))
        return refuse("A character has two roles or none: set both, or unset both.");
    if (primaryRole != MW_ROLE_UNSET && primaryRole == secondaryRole)
        return refuse("Your primary and secondary roles must be different.");
    if (IsClassMatrixChangePending())
        return refuse("A change of your roles or alignment is already under way.");
    // MW-DEV 18.27 1C (review N1): the character service's picks land first
    if (servicePick == MW_SERVICE_PICK_NONE && HasPendingServicePicks())
        return refuse("Your roles and alignment cannot change until your character service choices are applied.");

    MWClassSet& classSet = m_mwClassSet;
    if (classSet.role == primaryRole && classSet.secondaryRole == secondaryRole && classSet.alignment == alignment)
    {
        // MW-DEV 18.27 1C (M1): the service landing's extras and the pick rows' delete still commit, in their one transaction
        if (servicePick != MW_SERVICE_PICK_NONE)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            _AppendServicePickLanding(trans, servicePick);
            CharacterDatabase.CommitTransaction(trans);
            _OnServicePickLanded(servicePick, servicePick == MW_SERVICE_PICK_LAND ? "matrix-only (the values were already the picks')" : "give-up (the values were already the picks')",
                GetMatrixValuesText(primaryRole, secondaryRole, alignment));
        }
        if (outcome)
            *outcome = "nothing to change";
        return true;
    }

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    std::string const fromText = GetMatrixValuesText(classSet.role, classSet.secondaryRole, classSet.alignment);
    std::string const toText = GetMatrixValuesText(primaryRole, secondaryRole, alignment);
    bool const inForce = primaryRole != MW_ROLE_UNSET && secondaryRole != MW_ROLE_UNSET && alignment != MW_ALIGNMENT_UNSET;
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    // Research 18 chunk 18.3 (R.6.2): each class is judged by its own world's gender
    uint32 const primaryReasons = inForce ? sMWClassMgr->GetClassClosedReasons(primary.cls, GetIdentityGender(primary.cls.world), alignment, primaryRole, secondaryRole) : 0;
    uint32 const secondaryReasons = (inForce && secondary.IsSet()) ? sMWClassMgr->GetClassClosedReasons(secondary.cls, GetIdentityGender(secondary.cls.world), alignment, primaryRole,
        secondaryRole) : 0;

    if (primaryReasons == 0 && secondaryReasons == 0)
    {
        classSet.role = primaryRole;
        classSet.secondaryRole = secondaryRole;
        classSet.alignment = alignment;
        _OnClassSetChanged();
        // MW-DEV 18.27 1C (M1): for the service landing the values are saved now, in one transaction with the landing's extras and the pick rows' delete
        if (servicePick != MW_SERVICE_PICK_NONE)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            SaveToDB(trans, false, false);
            _AppendServicePickLanding(trans, servicePick);
            CharacterDatabase.CommitTransaction(trans);
            _OnServicePickLanded(servicePick, servicePick == MW_SERVICE_PICK_LAND ? "matrix-only" : "give-up (no active class closes)", toText);
        }
        std::string const dormant = GetDormantClassesText(this);
        LOG_INFO("server.mwclass", "Player::ChangeClassMatrixAttributes: player {} ({}) {} to {}: no active class closes, the values are set; dormant classes now: {}", GetName(),
            lowGuid, fromText, toText, dormant);
        if (outcome)
            *outcome = Acore::StringFormat("set at once (no active class closes); dormant classes now: {}", dormant);
        // Stage 8 chunk 8.6: no switch, so the change is final now; a class it closed that the character holds but has not active is mailed at once
        _MailClosedClassEquipment(std::vector<MWClassDroppedItems>());
        return true;
    }

    // A class switch is needed.  Every check that can be made now is made now, so a refusal changes nothing
    std::string reason;
    if (m_mwClassSwitch.pending)
        return refuse("Your roles and alignment cannot change while you are changing class.");
    bool const serviceBorder = _IsServicePickBorder(servicePick);   // 1C-H (Lane Core M1)
    if (!CanSwitchClassesNow(reason, serviceBorder) || (primaryReasons != 0 && !_CanChangePrimaryClassNow(reason, serviceBorder)))
        return refuse(Acore::StringFormat("That change of roles or alignment closes a class you have, and your classes cannot change now. {}", reason));
    MWClassId fallback;
    if (primaryReasons != 0)
    {
        // Stage 5 (chunk 5.1, D61): a Secondary that stays open is kept beside the fallback, so its class is not a candidate (one that closes is
        // dropped by the first of two switches, and _ContinueClassMatrixChange works the fallback out again then)
        fallback = FindFallbackPrimaryClass(primaryRole, secondaryRole, alignment, secondaryReasons == 0 && secondary.IsSet() ? secondary.cls : MWClassId());
        if (!fallback.IsSet())
            return refuse(Acore::StringFormat("That change of roles or alignment closes your Primary class |cffFF0000{}|r, and no class would be open to you as your Primary.",
                GetSwitchClassText(primary.cls)));
    }

    MWClassSwitchRequest request;
    request.matrixChange = true;
    request.role = primaryRole;
    request.secondaryRole = secondaryRole;
    request.alignment = alignment;
    request.servicePick = servicePick;      // MW-DEV 18.27 1C: appended by the switch that lands the values
    request.border = serviceBorder;         // 1C-H (Lane Core M1): the modules refuse any other change on their own maps
    std::string plan;
    std::string fallbackText;
    if (fallback.IsSet())
    {
        MWClassRecordRow const* fallbackRecord = GetClassRecord(fallback.world, fallback.id);
        fallbackText = Acore::StringFormat("{} ({})", GetSwitchClassText(fallback),
            fallbackRecord ? Acore::StringFormat("held, level {}", uint32(fallbackRecord->level)) : std::string("not held: a first visit"));
    }
    if (secondaryReasons != 0)
    {
        request.primary = primary.cls;
        request.primaryKey = primary.key;
        request.landsMatrixValues = primaryReasons == 0;
        request.primaryFallbackFollows = primaryReasons != 0;
        plan = Acore::StringFormat("the Secondary {} closes ({}) and is dropped", GetSwitchClassText(secondary.cls), MWClassMgr::GetClassClosedReasonText(secondaryReasons));
        if (primaryReasons != 0)
            plan += Acore::StringFormat(" (switch 1 of 2), then the Primary {} closes ({}) and falls back to {} (switch 2 of 2, which lands the values)",
                GetSwitchClassText(primary.cls), MWClassMgr::GetClassClosedReasonText(primaryReasons), fallbackText);
        else
            plan += ", which lands the values";
    }
    else
    {
        request.primary = fallback;
        request.primaryKey = fallback.id;
        if (secondary.IsSet())
        {
            request.secondary = secondary.cls;
            request.secondaryKey = secondary.key;
        }
        request.landsMatrixValues = true;
        plan = Acore::StringFormat("the Primary {} closes ({}) and falls back to {}, the Secondary {} kept, which lands the values", GetSwitchClassText(primary.cls),
            MWClassMgr::GetClassClosedReasonText(primaryReasons), fallbackText, GetSwitchClassText(secondary.cls));
    }

    std::string switchRefusal;
    if (!BeginClassSwitch(request, 0, &switchRefusal))
    {
        LOG_INFO("server.mwclass", "Player::ChangeClassMatrixAttributes: player {} ({}) {} to {}: {}; refused: {}", GetName(), lowGuid, fromText, toText, plan, switchRefusal);
        return refuse(switchRefusal);
    }
    LOG_INFO("server.mwclass", "Player::ChangeClassMatrixAttributes: player {} ({}) {} to {}: {}; the switch runs at the next update", GetName(), lowGuid, fromText, toText, plan);
    if (secondaryReasons != 0)
        SendSwitchMessage(this, Acore::StringFormat("Your Secondary class |cffFF0000{}|r is not open to your new roles or alignment. It is set aside as it is, and comes back if a later change opens it.",
            GetSwitchClassText(secondary.cls)));
    if (primaryReasons != 0)
        SendSwitchMessage(this, Acore::StringFormat("Your Primary class |cffFF0000{}|r is not open to your new roles or alignment. It is set aside as it is, and your Primary class becomes |cff4CFF00{}|r.",
            GetSwitchClassText(primary.cls), GetSwitchClassText(fallback)));
    if (outcome)
        *outcome = plan + "; at the next update";
    return true;
}

// Stage 2c: the first of the two switches of a change of roles or alignment (the Secondary dropped) went through, at the end of _PerformClassSwitch
// on the player's map thread.  The database holds that switch's classes with the old values, which allow them (the Primary is still open to the old
// values: it was active under them), so a crash here leaves a consistent character.  The second switch, the Primary to its fallback worked out again
// now, is asked for here and carried out at the next update; it lands the values.  If it cannot start, the change stops here: the old values stay,
// with the Secondary dropped, and the player is told
void Player::_ContinueClassMatrixChange(MWClassSwitchRequest const& done)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    LOG_INFO("server.mwclass", "Player::_ContinueClassMatrixChange: player {} ({}): switch 1 of 2 went through; between the two: Primary {}, Secondary {}, {} (the old values); switch 2 moves the Primary to its fallback and lands {}",
        GetName(), lowGuid, GetSwitchClassText(primary.cls), GetSwitchClassText(secondary.cls), GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment),
        GetMatrixValuesText(done.role, done.secondaryRole, done.alignment));

    std::string reason;
    // The Secondary is kept by switch 2 when there still is one (stage 5 chunk 5.1, D61: never its own Primary)
    MWClassId const fallback = FindFallbackPrimaryClass(done.role, done.secondaryRole, done.alignment, secondary.IsSet() ? secondary.cls : MWClassId());
    if (fallback.IsSet())
    {
        MWClassSwitchRequest next;
        next.primary = fallback;
        next.primaryKey = fallback.id;
        if (secondary.IsSet())
        {
            next.secondary = secondary.cls;
            next.secondaryKey = secondary.key;
        }
        next.matrixChange = true;
        next.landsMatrixValues = true;
        next.role = done.role;
        next.secondaryRole = done.secondaryRole;
        next.alignment = done.alignment;
        // Stage 8 chunk 8.6: what switch 1 dropped, for the mail at the end of switch 2
        next.matrixDroppedItems = done.matrixDroppedItems;
        next.servicePick = done.servicePick;    // MW-DEV 18.27 1C: switch 2 lands the values, so it carries the service landing
        next.border = _IsServicePickBorder(done.servicePick);   // 1C-H (Lane Core M1), as switch 1
        if (BeginClassSwitch(next, 0, &reason))
        {
            LOG_INFO("server.mwclass", "Player::_ContinueClassMatrixChange: player {} ({}): switch 2 of 2 asked for: Primary {} to {}, at the next update", GetName(), lowGuid,
                GetSwitchClassText(primary.cls), GetSwitchClassText(fallback));
            return;
        }
    }
    else
        reason = "No class would be open to you as your Primary.";
    LOG_INFO("server.mwclass", "Player::_ContinueClassMatrixChange: player {} ({}): switch 2 of 2 could not start ({}); the change stops: the old values stay, with the Secondary dropped",
        GetName(), lowGuid, reason);
    SendSwitchMessage(this, "Your roles and alignment could not change, and stay as they were (your Secondary class was dropped).");
}

// Stage 8 chunk 8.6 (research 12 section 8; D44, D48, D49; TODO T79 a; the owner's rule of 2026-12-04: "The 'bonus class' will always safely be assumed
// to be an otherwise eligible secondary or primary class", so the Bonus is no special case): a change of roles or alignment is final.  Called once per
// change: by ChangeClassMatrixAttributes when no switch is needed (the values were just set), else at the end of the switch that landed the values (memory
// and the database hold them and the new classes; that switch's transaction 2 was waited for).  The candidates are every class with an equipment set:
// those with kind 1 rows (one read, after a flush) and those that left one of the change's switches with items (dropped, from memory, so a read that
// missed a write cannot hide one).  Each is mailed (MailClassEquipment) when the values now close it and it is in no slot, whatever slot it had: the
// Primary, the Secondary, the Bonus or none (a class held as the Bonus has no record, D5, and is mailed the same).  A class the values leave open is never
// mailed (its rows stay, as any held class's).  A class the values close that is still active cannot be mailed (what is worn stays worn): only the Bonus
// can be one, which breaks the owner's assumption; it is named in one server.mwclass line and nothing of it moves.  A class closed earlier and still
// closed (a mail refused then, a server stop between a switch and its mail, a matrix DATA change, TODO T79 c) is mailed by the next change too.
// Stage 9 chunk 9.6 (research 13 section 7.3): the candidates also include every class with carried inventory rows (mw_character_inventory), and what a
// class left a switch with includes its carried inventory's items (unloaded by the switch's reload); MailClassEquipment mails a class's bags with its set
void Player::_MailClosedClassEquipment(std::vector<MWClassDroppedItems> const& dropped)
{
    if (!m_mwClassSet.loaded || !HasClassMatrixAttributes())
        return;

    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    std::string const valuesText = GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment);

    // The candidates: (world, key) of every class with kind 1 rows, then every class that left a switch of the change with items
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    std::vector<std::pair<uint8, uint32>> candidates;
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_COUNTS);
    stmt->SetData(0, lowGuid);
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            candidates.emplace_back(fields[0].Get<uint8>(), fields[1].Get<uint32>());
        } while (result->NextRow());
    }
    for (MWClassDroppedItems const& entry : dropped)
        if (!entry.items.empty() && std::find(candidates.begin(), candidates.end(), std::make_pair(entry.world, entry.key)) == candidates.end())
            candidates.emplace_back(entry.world, entry.key);
    // Stage 9 chunk 9.6 (research 13 section 7.3): and every class with carried inventory rows (its bags go with its set, in the same mails)
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_INV_COUNTS);
    stmt->SetData(0, lowGuid);
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            std::pair<uint8, uint32> const candidate(fields[0].Get<uint8>(), fields[1].Get<uint32>());
            if (std::find(candidates.begin(), candidates.end(), candidate) == candidates.end())
                candidates.push_back(candidate);
        } while (result->NextRow());
    }

    std::string mailedText;
    std::string keptText;
    // A class the values close that is still active (only the Bonus can be one), whether or not it has rows: named, nothing of it moves
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
    {
        MWActiveClass const& slot = m_mwClassSet.slots[n];
        if (!slot.IsSet() || IsClassOpen(slot.cls))
            continue;
        MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(slot.cls.world);
        std::string const name = worldInfo ? Acore::StringFormat("{} {}", worldInfo->Name, sMWClassMgr->GetClassName(slot.cls)) : sMWClassMgr->GetClassName(slot.cls);
        LOG_INFO("server.mwclass", "Player::_MailClosedClassEquipment: player {} ({}): class ({}, {}) {} is closed by {} but still active in class slot {} (the Bonus is assumed "
            "always open to a character, the owner's rule of 2026-12-04; this data does not hold to it); nothing of it is mailed, its set stays where it is", GetName(), lowGuid,
            uint32(slot.cls.world), slot.key, name, valuesText, uint32(n + 1));
        keptText += Acore::StringFormat("{}{} ({}, {}): closed but active in class slot {}, not mailed", keptText.empty() ? "" : "; ", name, uint32(slot.cls.world), slot.key,
            uint32(n + 1));
    }
    for (std::pair<uint8, uint32> const& candidate : candidates)
    {
        // The class: its record's id, else (a class only ever held as the Bonus) its key, which is the class id for every world with groups (WoW, Norrath)
        MWClassRecordRow const* record = GetClassRecord(candidate.first, candidate.second);
        MWClassId const cls(candidate.first, record ? record->classId : uint16(candidate.second));
        MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(cls.world);
        std::string const name = worldInfo ? Acore::StringFormat("{} {}", worldInfo->Name, sMWClassMgr->GetClassName(cls)) : sMWClassMgr->GetClassName(cls);
        uint32 const closedReasons = GetClassClosedReasons(cls);
        if (!closedReasons)
        {
            keptText += Acore::StringFormat("{}{} ({}, {}): open, its set stays", keptText.empty() ? "" : "; ", name, uint32(cls.world), candidate.second);
            continue;
        }
        // Mailed only when the roles or the alignment close it.  Never a class the registry does not know (its world's module not loaded at this start, or a
        // key that is no class id): its set would go into a mail that is deleted with its items.  Nor one that only its gender closes: no change of
        // roles or alignment did that, and none opens it again (the owner to decide what happens to such a set)
        if ((closedReasons & MW_CLASS_CLOSED_UNKNOWN) || !(closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)))
        {
            keptText += Acore::StringFormat("{}{} ({}, {}): closed by {} only, not by the roles or the alignment: its set stays", keptText.empty() ? "" : "; ", name,
                uint32(cls.world), candidate.second, MWClassMgr::GetClassClosedReasonText(closedReasons));
            continue;
        }
        int8 activeSlot = -1;
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls && m_mwClassSet.slots[n].key == candidate.second)
                activeSlot = int8(n);
        if (activeSlot >= 0)
            continue;   // Named above
        std::vector<uint32> const* expected = nullptr;
        for (MWClassDroppedItems const& entry : dropped)
            if (entry.world == candidate.first && entry.key == candidate.second)
                expected = &entry.items;
        uint32 mailed = 0;
        std::string refusal;
        if (MailClassEquipment(cls, candidate.second, expected, &mailed, &refusal))
            mailedText += Acore::StringFormat("{}{} ({}, {}): {} items", mailedText.empty() ? "" : "; ", name, uint32(cls.world), candidate.second, mailed);
        else
            keptText += Acore::StringFormat("{}{} ({}, {}): NOT mailed ({}), its rows stay", keptText.empty() ? "" : "; ", name, uint32(cls.world), candidate.second, refusal);
    }
    LOG_INFO("server.mwclass", "Player::_MailClosedClassEquipment: player {} ({}) under {}: mailed: {}; not mailed: {}", GetName(), lowGuid, valuesText,
        mailedText.empty() ? std::string("none") : mailedText, keptText.empty() ? std::string("none") : keptText);

    // MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3, R8): a class with no equipment group (its world's handler gives it none: a
    // Ragnarok class, whose worn things are its game character's) has no kind 1 rows of the engine's; since chunk W2a (W2.5, D589) whether or not it
    // has a carried class inventory, whose rows the candidates above have already mailed.  Each such class the character holds a record of, that the
    // values close by the roles or the alignment (the test above: never one the registry does not know, never one only its gender closes) and that is in
    // no slot, is handed to its world's handler (OnClassClosed), which mails its
    // things by the same mail (PrepareClassModuleMail) by its own rules.  Asked again at every later change while it stays closed, as the engine's
    // candidates are.  A line only when a class was handed, so a character with none logs exactly what it logged before.  The City of Heroes classes have
    // no class container either: one of them closed and in no slot is handed too (its handler keeps the default OnClassClosed, which does nothing) and is
    // named in that line.  A class held only as the Bonus has no record (D5) and is never handed: no bonus rule names a world without class containers
    std::string handedText;
    for (MWClassRecordRow const& record : m_mwClassSet.records)
    {
        MWClassId const cls(record.world, record.classId);
        MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(record.world);
        // Chunk W2a (W2.5, research 19 D589): no equipment group is the one condition; a class with a carried class inventory is handed too (its rows
        // were mailed by the candidates above, CHAR_SEL_MW_CLASS_INV_COUNTS).  (Ragnarok has one since W3b, City of Heroes
        // since T1412)
        if (!handler || GetHandlerEquipmentGroupMask(handler, cls.id) != 0)     // R8a-5 review: the one read of a handler's groups
            continue;
        uint32 const closedReasons = GetClassClosedReasons(cls);
        if (!closedReasons || (closedReasons & MW_CLASS_CLOSED_UNKNOWN) || !(closedReasons & (MW_CLASS_CLOSED_ALIGNMENT | MW_CLASS_CLOSED_ROLE)))
            continue;
        bool active = false;
        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
            if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls)
                active = true;
        if (active)
            continue;   // What is active is never mailed (named above when the values close it)
        MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(cls.world);
        std::string const name = worldInfo ? Acore::StringFormat("{} {}", worldInfo->Name, sMWClassMgr->GetClassName(cls)) : sMWClassMgr->GetClassName(cls);
        handedText += Acore::StringFormat("{}{} ({}, {}) closed by {}", handedText.empty() ? "" : "; ", name, uint32(cls.world), record.key,
            MWClassMgr::GetClassClosedReasonText(closedReasons));
        handler->OnClassClosed(this, cls);
    }
    if (!handedText.empty())
        LOG_INFO("server.mwclass", "Player::_MailClosedClassEquipment: player {} ({}) under {}: classes with no class container handed to their world's module (OnClassClosed): {}",
            GetName(), lowGuid, valuesText, handedText);
}

// Stage 8 chunk 8.6 (research 12 section 8): one class's whole equipment set into the mail.  The order of what happens, and why it is safe:
//   1. a flush: the switch's row lock in a transaction of its own, waited for, so a write queued for the character before it has landed;
//   2. the reads, blocking: the class's rows, each checked as the switch checks a class's rows (the item exists, is the character's, and is in no
//      slot, bag, mail, inbox, bank or auction), then the same rows with the item columns.  Refused with nothing changed: a bad row, the two reads
//      disagreeing, an item loaded anywhere in memory (an active class's items are; a dropped class's were destroyed by the switch's reload, and the
//      effects of its Face and Arms items taken off before that: the record of items in effect is checked to hold none of them), and, when expected
//      is given, a read that does not hold every item the class left its switch with (the read can never stand in for a write it missed);
//   3. ONE transaction, waited for: the mails, then per item its mail_items row taken FROM its class row (INSERT ... SELECT, so an item is mailed only
//      from the row that is deleted beside it: never doubled) and that row deleted by its item guid (never "every row of the class"), then the choice
//      rows of every pair the class is in (the class cannot be in the current pair: refused above), so a pair it comes back to derives them again;
//   4. memory only once it committed: the mails and their items, as a login loads a mailed item.  If the commit fails, nothing changed and the rows
//      stay: the class keeps its set as rows, as before this chunk.
// The server stopping at any point leaves the items either as the class's rows or in the mails, never both and never neither (one transaction).  The
// mail is the item error mail (MailDraft::SendMailTo is not used: it puts the mail into memory before the commit): sent by the character to itself,
// the game master stationery, MAIL_CHECK_MASK_COPIED, a life of ten years (the owner's answer Z6 of 2026-12-04: the dormant mail does not expire)
// (MailMgr::ReturnOrDeleteOldMails never returns the game master stationery).  item_instance is not written by the mail: the owner stays the character (only the stock fix-ups of Item::LoadFromDB may write an item's own row when it
// is loaded for the plan, outside the transaction: a soulbound flag on a template that does not bind, a durability above the maximum, a duration the
// template does not have).
// Stage 8 chunk 8.7: the body is PrepareClassEquipmentMail (steps 1 and 2), AppendClassEquipmentMail (step 3's statements) and FinishClassEquipmentMail
// (step 4), which mod-everquest's Adventurer restore also calls with a filter (the items that are not EverQuest's) and a receiver (the game master), in
// its own transaction with the character's live items.  This function's behaviour, texts and log lines are as chunk 8.6 built them for a class with no
// carried inventory rows.  Stage 9 chunk 9.6 (research 13 section 7.3): it asks for the class's carried inventory too (spec.withInventory): its rows are
// read and checked in step 2 with the set's, and taken in step 3's transaction by their own INSERT ... SELECT and delete, each item its own mail item
// after the set's: the backpack, then each bag's contents followed by the bag (a bag is "not empty" in the database only through rows that name it,
// and the same transaction deletes them all, so each bag is empty in its mail)
bool Player::MailClassEquipment(MWClassId cls, uint32 key, std::vector<uint32> const* expected, uint32* mailedItems, std::string* refusal)
{
    if (mailedItems)
        *mailedItems = 0;
    MWClassEquipmentMailSpec spec;
    spec.classLeaves = true;
    spec.withInventory = true;
    MWClassEquipmentMailPlan plan;
    if (!PrepareClassEquipmentMail(cls, key, spec, expected, plan, refusal))
        return false;
    if (plan.items.empty())
        return true;

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    AppendSwitchRowLock(trans, GetGUID().GetCounter());
    AppendClassEquipmentMail(plan, trans);
    if (!CharacterDatabase.AsyncCommitTransaction(trans).m_future.get())
    {
        LOG_ERROR("entities.player", "Player::MailClassEquipment: player {} ({}): the set of class ({}, {}) {} was not mailed and nothing changed: {}", GetName(),
            GetGUID().GetCounter(), uint32(cls.world), key, plan.className, "the mail's transaction did not commit");
        if (refusal)
            *refusal = "the mail's transaction did not commit";
        return false;   // the plan's destructor deletes the loaded items
    }
    if (mailedItems)
        *mailedItems = uint32(plan.items.size());
    FinishClassEquipmentMail(plan);
    return true;
}

// Stage 8 chunk 8.7: steps 1 and 2 above, for the items spec.filter takes (every item without one).  Every row of the class is read and checked whatever
// the filter: a class whose set the server cannot read whole is refused whole
bool Player::PrepareClassEquipmentMail(MWClassId cls, uint32 key, MWClassEquipmentMailSpec const& spec, std::vector<uint32> const* expected, MWClassEquipmentMailPlan& plan,
    std::string* refusal)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    plan = MWClassEquipmentMailPlan();
    plan.cls = cls;
    plan.key = key;
    plan.spec = spec;
    MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(cls.world);
    std::string const className = worldInfo ? Acore::StringFormat("{} {}", worldInfo->Name, sMWClassMgr->GetClassName(cls)) : sMWClassMgr->GetClassName(cls);
    plan.className = className;
    auto refuse = [&](std::string const& text)
    {
        LOG_ERROR("entities.player", "{}: player {} ({}): the set of class ({}, {}) {} was not mailed and nothing changed: {}", spec.logName, GetName(), lowGuid,
            uint32(cls.world), key, className, text);
        if (refusal)
            *refusal = text;
        plan.Clear();
        return false;
    };

    if (!m_mwClassSet.loaded || !cls.IsSet())
        return refuse("no class set");
    if (!sMWClassMgr->GetClassInfo(cls))
        return refuse("not a class of the registry");
    // T1412 (the way back): an active class's items are in memory, but a class whose world's handler gives it neither a carried class inventory nor an
    // equipment group has none there: rows it has are from a time when it had one (City of Heroes with its setting off), and no login loads them.  Those
    // may be mailed.  Not while an inventory is loaded for it all the same (nothing of the class may be in memory)
    bool const hasNothingInMemory = !sMWClassMgr->DoesClassUseClassInventory(cls) && !GetHandlerEquipmentGroupMask(sMWClassMgr->GetWorldHandler(cls.world), cls.id);
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (!hasNothingInMemory && m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls && m_mwClassSet.slots[n].key == key)
            return refuse(Acore::StringFormat("the class is active (class slot {})", uint32(n + 1)));
    if (hasNothingInMemory)
        for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT; ++i)
            if (m_mwInventories[i].loaded && m_mwInventories[i].world == cls.world && m_mwInventories[i].key == key)
                return refuse(Acore::StringFormat("its carried inventory is loaded (inventory {})", uint32(i)));

    // 1. Everything queued for the character before this is written
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }

    // 2. The reads
    std::vector<SwitchClassEquipRow> rows;
    ReadSwitchClassEquipRows(lowGuid, cls.world, key, rows);
    std::set<uint32> rowItems;
    for (SwitchClassEquipRow const& row : rows)
    {
        if (!row.problem.empty())
            return refuse(Acore::StringFormat("the row at group {} for item {} (entry {}) {}", uint32(row.group), row.item, row.itemEntry, row.problem));
        rowItems.insert(row.item);
    }

    // Stage 9 chunk 9.6 (research 13 section 7.3): the class's carried inventory rows, read and checked as the kind 1 rows are (and by the inventory's
    // own rules), all before any item is loaded.  Only when the caller asks for them (the dormant mail; since chunk 9.7 the Adventurer restore too, with
    // its filter: every row read and checked whatever is taken); otherwise they are never read
    std::vector<ClassInventoryRow> inventoryRows;
    std::set<uint32> inventoryRowItems;
    if (spec.withInventory)
    {
        std::string problem;
        if (!ReadClassInventoryRows(lowGuid, cls.world, key, inventoryRows, problem))
            return refuse(problem);
        for (ClassInventoryRow const& row : inventoryRows)
        {
            if (rowItems.count(row.item))
                return refuse(Acore::StringFormat("item {} has a kind 1 row and a carried inventory row", row.item));
            inventoryRowItems.insert(row.item);
        }
    }

    if (expected)
    {
        std::string missing;
        uint32 found = 0;
        for (uint32 item : *expected)
        {
            if (rowItems.count(item) || inventoryRowItems.count(item))
                ++found;
            else
                missing += Acore::StringFormat("{}{}", missing.empty() ? "" : " ", item);
        }
        if (!missing.empty())
            return refuse(Acore::StringFormat("its rows hold {} of the {} items it left its class switch with (missing: {})", found, uint32(expected->size()), missing));
        plan.expectedText = Acore::StringFormat("{}", uint32(expected->size()));
    }
    plan.rowCount = uint32(rowItems.size());
    plan.inventoryRowCount = uint32(inventoryRows.size());
    if (rows.empty() && inventoryRows.empty())
        return true;
    for (uint32 item : rowItems)
        if (_IsItemGuidLoadedAnywhere(item))
            return refuse(Acore::StringFormat("item {} is loaded in memory", item));
    for (uint32 item : inventoryRowItems)
        if (_IsItemGuidLoadedAnywhere(item))
            return refuse(Acore::StringFormat("item {} of the carried inventory is loaded in memory", item));
    for (uint8 i = 0; i < MW_EQUIP_GROUP_NO_STOCK_COUNT; ++i)
        if (m_mwClassItemInEffect[i] && (rowItems.count(m_mwClassItemInEffect[i]->GetGUID().GetCounter()) ||
            inventoryRowItems.count(m_mwClassItemInEffect[i]->GetGUID().GetCounter())))
            return refuse(Acore::StringFormat("item {} is in effect", m_mwClassItemInEffect[i]->GetGUID().GetCounter()));

    // Stage 9 chunk 9.6: the carried inventory in the mails' order (the backpack, then each bag place's bag's contents followed by the bag), and its item
    // read checked against the first read, still before any item is loaded
    std::vector<ClassInventoryRow const*> inventoryOrder;
    std::map<uint32, Field*> inventoryFields;
    PreparedQueryResult inventoryResult;
    if (!inventoryRows.empty())
    {
        for (ClassInventoryRow const& row : inventoryRows)
            if (!row.bag && row.slot >= INVENTORY_SLOT_ITEM_START && row.slot < INVENTORY_SLOT_ITEM_END)
                inventoryOrder.push_back(&row);
        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        {
            for (ClassInventoryRow const& bagRow : inventoryRows)
            {
                if (bagRow.bag || bagRow.slot != bagSlot)
                    continue;
                for (ClassInventoryRow const& row : inventoryRows)
                    if (row.bag == bagRow.item)
                        inventoryOrder.push_back(&row);
                inventoryOrder.push_back(&bagRow);
            }
        }
        if (inventoryOrder.size() != inventoryRows.size())
            return refuse(Acore::StringFormat("the carried inventory's {} rows give {} mail items", uint32(inventoryRows.size()), uint32(inventoryOrder.size())));

        CharacterDatabasePreparedStatement* inventoryStmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_INV_ITEMS_OF_CLASS);
        inventoryStmt->SetData(0, lowGuid);
        inventoryStmt->SetData(1, cls.world);
        inventoryStmt->SetData(2, key);
        inventoryResult = CharacterDatabase.Query(inventoryStmt);
        if (inventoryResult)
        {
            do
            {
                Field* fields = inventoryResult->Fetch();
                uint32 const itemGuid = fields[13].Get<uint32>();
                uint32 const itemEntry = fields[14].Get<uint32>();
                if (!inventoryRowItems.count(itemGuid) || !sObjectMgr->GetItemTemplate(itemEntry) || inventoryFields.count(itemGuid))
                    return refuse(Acore::StringFormat("carried inventory item {} (entry {}) {}", itemGuid, itemEntry, !inventoryRowItems.count(itemGuid) ? "was not in the first read" :
                        (inventoryFields.count(itemGuid) ? "was read twice" : "has no template")));
                inventoryFields[itemGuid] = fields;
            } while (inventoryResult->NextRow());
        }
        if (inventoryFields.size() != inventoryRows.size())
            return refuse(Acore::StringFormat("the item read found {} of its {} carried inventory rows", uint32(inventoryFields.size()), uint32(inventoryRows.size())));
    }

    // Stage 9 chunk 9.7 (research 13 section 7.4 step 2): what is taken of the carried inventory, decided for every row before any item is loaded, by the
    // item read's entries.  An item is taken when the filter takes its entry; a bag (a row at a bag place) only when the filter takes the bag AND every
    // row inside it is taken.  A bag that is not taken stays as its row with the items the filter left in it (a taken item's row inside it is deleted as
    // any other); one the filter named is listed in plan.keptBags.  Without a filter every row is taken (chunk 9.6's dormant mail, unchanged)
    std::set<uint32> inventoryTaken;
    std::map<uint32, ClassInventoryRow const*> inventoryBagRows;     // a bag place row's item: that row
    auto inventoryEntry = [&inventoryFields](uint32 item) -> uint32
    {
        auto fieldsItr = inventoryFields.find(item);
        return fieldsItr != inventoryFields.end() ? fieldsItr->second[14].Get<uint32>() : 0;
    };
    for (ClassInventoryRow const& row : inventoryRows)
        if (!row.bag && row.slot >= INVENTORY_SLOT_BAG_START && row.slot < INVENTORY_SLOT_BAG_END)
            inventoryBagRows[row.item] = &row;
    for (ClassInventoryRow const& row : inventoryRows)
        if (!inventoryBagRows.count(row.item) && (!spec.filter || spec.filter(inventoryEntry(row.item))))
            inventoryTaken.insert(row.item);
    for (ClassInventoryRow const* bagRow : inventoryOrder)
    {
        if (!inventoryBagRows.count(bagRow->item))
            continue;
        uint32 itemsLeft = 0;
        for (ClassInventoryRow const& row : inventoryRows)
            if (row.bag == bagRow->item && !inventoryTaken.count(row.item))
                ++itemsLeft;
        bool const named = !spec.filter || spec.filter(inventoryEntry(bagRow->item));
        if (named && !itemsLeft)
            inventoryTaken.insert(bagRow->item);
        else if (named)
        {
            MWClassMailKeptBag kept;
            kept.item = bagRow->item;
            kept.entry = inventoryEntry(bagRow->item);
            kept.slot = bagRow->slot;
            kept.itemsLeft = itemsLeft;
            plan.keptBags.push_back(kept);
        }
    }
    if (!spec.filter && inventoryTaken.size() != inventoryRows.size())
        return refuse(Acore::StringFormat("with no filter {} of the carried inventory's {} rows are taken", uint32(inventoryTaken.size()), uint32(inventoryRows.size())));

    uint32 seen = 0;
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_ITEMS_OF_CLASS);
    stmt->SetData(0, lowGuid);
    stmt->SetData(1, cls.world);
    stmt->SetData(2, key);
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const group = fields[11].Get<uint8>();
            uint32 const itemGuid = fields[12].Get<uint32>();
            uint32 const itemEntry = fields[13].Get<uint32>();
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
            if (!rowItems.count(itemGuid) || !proto)
                return refuse(Acore::StringFormat("item {} (entry {}) {}", itemGuid, itemEntry, proto ? "was not in the first read" : "has no template"));
            ++seen;
            if (spec.filter && !spec.filter(itemEntry))
                continue;
            Item* item = NewItemOrBag(proto);
            if (!item->LoadFromDB(itemGuid, GetGUID(), fields, itemEntry))
            {
                delete item;
                return refuse(Acore::StringFormat("item {} (entry {}) could not be loaded", itemGuid, itemEntry));
            }
            plan.items.emplace_back(item, group);
            MWClassMailItemSource source;
            source.table = MW_CLASS_MAIL_FROM_EQUIPMENT;
            source.slot = group;
            plan.sources.push_back(source);
        } while (result->NextRow());
    }
    if (seen != rowItems.size())
        return refuse(Acore::StringFormat("the item read found {} of its {} rows", seen, uint32(rowItems.size())));

    // Stage 9 chunk 9.6: the carried inventory's items after the set's, in the order worked out above (every row was read and checked).  Chunk 9.7: only
    // the rows taken (all of them without a filter)
    for (ClassInventoryRow const* row : inventoryOrder)
    {
        if (!inventoryTaken.count(row->item))
            continue;
        Field* fields = inventoryFields[row->item];
        uint32 const itemEntry = fields[14].Get<uint32>();     // the item read's (checked above to have a template)
        Item* item = NewItemOrBag(sObjectMgr->GetItemTemplate(itemEntry));
        if (!item->LoadFromDB(row->item, GetGUID(), fields, itemEntry))
        {
            delete item;
            return refuse(Acore::StringFormat("carried inventory item {} (entry {}) could not be loaded", row->item, itemEntry));
        }
        plan.items.emplace_back(item, row->slot);
        MWClassMailItemSource source;
        source.table = MW_CLASS_MAIL_FROM_INVENTORY;
        source.bag = row->bag;
        source.slot = row->slot;
        if (row->bag)
        {
            // Chunk 9.7: the bag it is in, so a mail's text can name it (checked by the read to be a bag place row of this class)
            auto bagItr = inventoryBagRows.find(row->bag);
            if (bagItr == inventoryBagRows.end())
                return refuse(Acore::StringFormat("carried inventory item {} is in bag {}, which is no bag place row of the class", row->item, row->bag));
            source.bagEntry = inventoryEntry(row->bag);
            source.bagSlot = bagItr->second->slot;
        }
        plan.sources.push_back(source);
        ++plan.inventoryItems;
    }
    if (plan.sources.size() != plan.items.size())
        return refuse(Acore::StringFormat("the plan has {} items but {} sources", uint32(plan.items.size()), uint32(plan.sources.size())));
    if (plan.items.empty())
        return true;

    // The mails: at most 12 items each, their ids, texts and times fixed now (an id a dropped plan does not use is simply not used)
    uint32 const itemCount = uint32(plan.items.size());
    uint32 const mailCount = (itemCount + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS;
    plan.mailIds.assign(mailCount, 0);
    for (uint32& mailId : plan.mailIds)
        mailId = sObjectMgr->GenerateMailID();
    plan.deliverTime = GameTime::GetGameTime().count();
    // The dormant mail (the class leaves the character) does not expire (the owner, 2026-12-04, his answer Z6: one class's inventory can be many mails,
    // the mailbox shows fifty, and an expired mail is deleted with its items).  The mail system has no "never", so its life is ten years.  Any other
    // caller: its own days, else the item error mail's 30 (90 on a game master's account)
    // MW-DEV 18.27 1B: a kept mail by IsMWKeptMail (Mail.h), which this life, the GM stationery, MAIL_CHECK_MASK_COPIED and the self-sender make; keep them in step
    uint32 const dormantMailLifeDays = 3650;
    uint32 const expireDays = spec.expireDays ? spec.expireDays : (spec.classLeaves ? dormantMailLifeDays : (GetSession() && GetSession()->GetSecurity() ? 90 : 30));
    plan.expireTime = plan.deliverTime + expireDays * DAY;
    plan.subjects.assign(mailCount, std::string());
    plan.bodies.assign(mailCount, std::string());
    // Stage 9 chunk 9.6: a class that had carried inventory rows: "equipment and bags" (a class with none keeps chunk 8.6's texts)
    bool const withBags = plan.inventoryRowCount != 0;
    std::string const mailBody = withBags
        ? Acore::StringFormat("Your {} is not open to your new roles or alignment, so it has been set aside, and these are the equipment and the bags it had. "
            "If a later change opens it again, it comes back without them. This mail does not expire.", className)
        : Acore::StringFormat("Your {} is not open to your new roles or alignment, so it has been set aside, and this is the equipment it had. "
            "If a later change opens it again, it comes back without it. This mail does not expire.", className);
    for (uint32 m = 0; m < mailCount; ++m)
    {
        if (spec.text)
        {
            std::vector<MWClassEquipmentMailItem> mailItems;
            for (uint32 i = m * MAX_MAIL_ITEMS; i < itemCount && i < (m + 1) * MAX_MAIL_ITEMS; ++i)
            {
                MWClassEquipmentMailItem entry;
                entry.item = plan.items[i].first->GetGUID().GetCounter();
                entry.entry = plan.items[i].first->GetEntry();
                entry.group = plan.items[i].second;
                if (i < plan.sources.size())
                    entry.source = plan.sources[i];     // chunk 9.7: where it was
                mailItems.push_back(entry);
            }
            spec.text(m, mailCount, mailItems, plan.subjects[m], plan.bodies[m]);
        }
        else
        {
            std::string const what = withBags ? "equipment and bags" : "equipment";
            plan.subjects[m] = mailCount > 1 ? Acore::StringFormat("Your {}'s {} ({} of {})", className, what, m + 1, mailCount) : Acore::StringFormat("Your {}'s {}", className, what);
            plan.bodies[m] = mailBody;
        }
    }
    return true;
}

// Stage 8 chunk 8.7: step 3's statements into the caller's transaction (the caller locks the character's row first and waits for the commit)
void Player::AppendClassEquipmentMail(MWClassEquipmentMailPlan& plan, CharacterDatabaseTransaction trans)
{
    if (plan.items.empty())
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    ObjectGuid::LowType const receiver = plan.spec.receiver ? plan.spec.receiver : lowGuid;
    uint32 const itemCount = uint32(plan.items.size());
    uint32 const mailCount = uint32(plan.mailIds.size());
    CharacterDatabasePreparedStatement* stmt = nullptr;
    for (uint32 m = 0; m < mailCount; ++m)
    {
        uint8 index = 0;
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL);
        stmt->SetData(index, plan.mailIds[m]);
        stmt->SetData(++index, uint8(MAIL_NORMAL));
        stmt->SetData(++index, int8(MAIL_STATIONERY_GM));
        stmt->SetData(++index, uint16(0));
        stmt->SetData(++index, lowGuid);
        stmt->SetData(++index, receiver);
        stmt->SetData(++index, plan.subjects[m]);
        stmt->SetData(++index, plan.bodies[m]);
        stmt->SetData(++index, true);
        stmt->SetData(++index, uint32(plan.expireTime));
        stmt->SetData(++index, uint32(plan.deliverTime));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint8(MAIL_CHECK_MASK_COPIED));
        trans->Append(stmt);
    }
    for (uint32 i = 0; i < itemCount; ++i)
    {
        uint32 const itemGuid = plan.items[i].first->GetGUID().GetCounter();
        uint32 const mailId = plan.mailIds[i / MAX_MAIL_ITEMS];
        // Stage 9 chunk 9.6: the row each item was read from says which table it is taken from (never inferred here)
        bool const fromInventory = i < plan.sources.size() && plan.sources[i].table == MW_CLASS_MAIL_FROM_INVENTORY;
        stmt = CharacterDatabase.GetPreparedStatement(fromInventory ? CHAR_INS_MW_MAIL_ITEM_FROM_CLASS_INV : CHAR_INS_MW_MAIL_ITEM_FROM_CLASS_EQUIP);
        stmt->SetData(0, mailId);
        stmt->SetData(1, receiver);
        stmt->SetData(2, lowGuid);
        stmt->SetData(3, plan.cls.world);
        stmt->SetData(4, plan.key);
        stmt->SetData(5, itemGuid);
        trans->Append(stmt);
        if (receiver != lowGuid)
        {
            stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_MAILED_CLASS_ITEM_OWNER);
            stmt->SetData(0, receiver);
            stmt->SetData(1, itemGuid);
            stmt->SetData(2, mailId);
            stmt->SetData(3, lowGuid);
            trans->Append(stmt);
        }
        stmt = CharacterDatabase.GetPreparedStatement(fromInventory ? CHAR_DEL_MW_CLASS_INV_ITEM_OF_CLASS : CHAR_DEL_MW_CLASS_EQUIP_ITEM_OF_CLASS);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, plan.cls.world);
        stmt->SetData(2, plan.key);
        stmt->SetData(3, itemGuid);
        trans->Append(stmt);
    }
    if (plan.spec.classLeaves)
    {
        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_EQUIP_CHOICES_OF_CLASS);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, plan.cls.world);
        stmt->SetData(2, plan.key);
        stmt->SetData(3, plan.cls.world);
        stmt->SetData(4, plan.key);
        trans->Append(stmt);
    }
    plan.appended = true;
}

// Stage 8 chunk 8.7: step 4, once the caller's transaction committed: memory takes what the database holds now
void Player::FinishClassEquipmentMail(MWClassEquipmentMailPlan& plan)
{
    if (plan.items.empty() || !plan.appended)
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    ObjectGuid::LowType const receiver = plan.spec.receiver ? plan.spec.receiver : lowGuid;
    // The receiver's memory: the character's own, or another character's that is online (it reads the mails from the database at its next login otherwise)
    Player* receiverPlayer = receiver == lowGuid ? this : ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(receiver));
    uint32 const itemCount = uint32(plan.items.size());
    uint32 const mailCount = uint32(plan.mailIds.size());
    std::string itemText;
    for (uint32 i = 0; i < itemCount; ++i)
    {
        // Stage 9 chunk 9.6: a carried inventory item is named by its place (a set's by its group, as before)
        if (i < plan.sources.size() && plan.sources[i].table == MW_CLASS_MAIL_FROM_MODULE)
            itemText += Acore::StringFormat("{}{} (entry {}, the module's {} {}/{}, mail {})", itemText.empty() ? "" : ", ", plan.items[i].first->GetGUID().GetCounter(),
                plan.items[i].first->GetEntry(), plan.sources[i].moduleCarried ? "carried" : "worn", plan.sources[i].bag, uint32(plan.sources[i].slot), plan.mailIds[i / MAX_MAIL_ITEMS]);
        else if (i < plan.sources.size() && plan.sources[i].table == MW_CLASS_MAIL_FROM_INVENTORY)
            itemText += Acore::StringFormat("{}{} (entry {}, carried {}, mail {})", itemText.empty() ? "" : ", ", plan.items[i].first->GetGUID().GetCounter(),
                plan.items[i].first->GetEntry(), DescribeClassInventoryPlace(plan.sources[i].bag, plan.sources[i].slot), plan.mailIds[i / MAX_MAIL_ITEMS]);
        else
            itemText += Acore::StringFormat("{}{} (entry {}, group {}, mail {})", itemText.empty() ? "" : ", ", plan.items[i].first->GetGUID().GetCounter(),
                plan.items[i].first->GetEntry(), uint32(plan.items[i].second), plan.mailIds[i / MAX_MAIL_ITEMS]);
    }
    for (uint32 m = 0; m < mailCount; ++m)
    {
        Mail* mail = new Mail;
        mail->messageID = plan.mailIds[m];
        mail->mailTemplateId = 0;
        mail->subject = plan.subjects[m];
        mail->body = plan.bodies[m];
        mail->money = 0;
        mail->COD = 0;
        mail->messageType = MAIL_NORMAL;
        mail->stationery = MAIL_STATIONERY_GM;
        mail->sender = lowGuid;
        mail->receiver = receiver;
        mail->expire_time = plan.expireTime;
        mail->deliver_time = plan.deliverTime;
        mail->checked = MAIL_CHECK_MASK_COPIED;
        mail->state = MAIL_STATE_UNCHANGED;
        for (uint32 i = m * MAX_MAIL_ITEMS; i < itemCount && i < (m + 1) * MAX_MAIL_ITEMS; ++i)
        {
            Item* item = plan.items[i].first;
            if (receiver != lowGuid)
                item->SetOwnerGUID(ObjectGuid::Create<HighGuid::Player>(receiver));
            mail->AddItem(item->GetGUID().GetCounter(), item->GetEntry());
            if (receiverPlayer)
                receiverPlayer->AddMItem(item);
            else
                delete item;
            plan.items[i].first = nullptr;
        }
        sMailMgr->OnMailSent(receiver);
        if (receiverPlayer)
        {
            receiverPlayer->AddMail(mail);
            if (receiverPlayer->IsInWorld())
                receiverPlayer->AddNewMailDeliverTime(plan.deliverTime);
        }
        else
            delete mail;
    }
    // The items are the mails' (or deleted with an offline receiver's copy): the plan holds none now
    std::vector<std::pair<Item*, uint8>> taken;
    taken.swap(plan.items);

    if (plan.fromModule)
    {
        // MW-DEV stage 10 chunk 10.5: a world's module's things of the class (PrepareClassModuleMail): its own line, the dormant mail's chat line
        LOG_INFO("server.mwclass", "Player::FinishClassEquipmentMail: player {} ({}): the things its world's module kept for class ({}, {}) {} are mailed: {} items ({} worn, {} "
            "carried) in {} mails, taken from the module's rows in one transaction; items: {}", GetName(), lowGuid, uint32(plan.cls.world), plan.key, plan.className, itemCount,
            itemCount - plan.inventoryItems, plan.inventoryItems, mailCount, itemText);
        if (IsInWorld())
            SendSwitchMessage(this, plan.inventoryItems != 0
                ? Acore::StringFormat("Your |cffFF0000{}|r is set aside, and its equipment and bags ({} items) have been mailed to you. The mail does not expire.", plan.className,
                    itemCount)
                : Acore::StringFormat("Your |cffFF0000{}|r is set aside, and its equipment ({} items) has been mailed to you. The mail does not expire.", plan.className,
                    itemCount));
    }
    else if (plan.spec.classLeaves && plan.inventoryRowCount != 0)
    {
        // Stage 9 chunk 9.6: the set and the bags
        LOG_INFO("server.mwclass", "Player::MailClassEquipment: player {} ({}): the set and the carried inventory of class ({}, {}) {} are mailed: {} items ({} of the set, {} of the "
            "carried inventory, contents before their bag) in {} mails, their rows and the choice rows of its pairs deleted; {} of them checked against what it left its class "
            "switch with; items in effect: none of them; items: {}", GetName(), lowGuid, uint32(plan.cls.world), plan.key, plan.className, itemCount,
            itemCount - plan.inventoryItems, plan.inventoryItems, mailCount, plan.expectedText, itemText);
        if (IsInWorld())
            SendSwitchMessage(this, Acore::StringFormat("Your |cffFF0000{}|r is set aside, and its equipment and bags ({} items) have been mailed to you. The mail "
                "does not expire.", plan.className, itemCount));
    }
    else if (plan.spec.classLeaves)
    {
        LOG_INFO("server.mwclass", "Player::MailClassEquipment: player {} ({}): the set of class ({}, {}) {} is mailed: {} items in {} mails, its rows and the choice rows of its pairs "
            "deleted; {} of them checked against what it left its class switch with; items in effect: none of them; items: {}", GetName(), lowGuid, uint32(plan.cls.world), plan.key,
            plan.className, itemCount, mailCount, plan.expectedText, itemText);
        if (IsInWorld())
            SendSwitchMessage(this, Acore::StringFormat("Your |cffFF0000{}|r is set aside, and its equipment ({} items) has been mailed to you. The mail "
                "does not expire.", plan.className, itemCount));
    }
    else if (plan.inventoryRowCount != 0)
    {
        // Stage 9 chunk 9.7: some of the set and of the carried inventory (the restore's filter), and the bags that stayed although the filter named them
        std::string keptText;
        for (MWClassMailKeptBag const& kept : plan.keptBags)
            keptText += Acore::StringFormat("{}{} (entry {}, {}, {} items left in it)", keptText.empty() ? "" : ", ", kept.item, kept.entry,
                DescribeClassInventoryPlace(0, kept.slot), kept.itemsLeft);
        LOG_INFO("server.mwclass", "{}: player {} ({}): {} of the items of class ({}, {}) {} are mailed to character {} in {} mails ({} of its {} set rows, {} of its {} carried "
            "inventory rows, contents before their bag), their rows deleted, the class's choice rows kept; bags kept as rows with items left in them: {}; items in effect: none "
            "of them; items: {}", plan.spec.logName, GetName(), lowGuid, itemCount, uint32(plan.cls.world), plan.key, plan.className, receiver, mailCount,
            itemCount - plan.inventoryItems, plan.rowCount, plan.inventoryItems, plan.inventoryRowCount, keptText.empty() ? std::string("none") : keptText, itemText);
    }
    else
        LOG_INFO("server.mwclass", "{}: player {} ({}): {} of the {} items of class ({}, {}) {} are mailed to character {} in {} mails, their rows deleted, the class's choice rows "
            "kept; items in effect: none of them; items: {}", plan.spec.logName, GetName(), lowGuid, itemCount, plan.rowCount, uint32(plan.cls.world), plan.key, plan.className,
            receiver, mailCount, itemText);
}

// MW-DEV stage 10 chunk 10.5 (MWDevNotes research 15 section 5.3; Player.h): the dormant mail's plan for the things a world's module keeps for a class
// with no class container.  The mails, their ids, times and texts are MailClassEquipment's (PrepareClassEquipmentMail's last part, the same texts),
// for the module's items in the module's order.  Nothing is read or loaded here: the module checked its items against its rows
bool Player::PrepareClassModuleMail(MWClassId cls, std::vector<MWClassModuleMailItem> const& items, MWClassEquipmentMailPlan& plan, std::string* refusal)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    plan = MWClassEquipmentMailPlan();
    plan.ownsItems = false;     // the module's objects, never deleted by the plan
    plan.fromModule = true;
    plan.cls = cls;
    plan.key = cls.id;
    plan.spec.classLeaves = true;
    plan.spec.logName = "Player::PrepareClassModuleMail";
    MWWorldInfo const* worldInfo = sMWClassMgr->GetWorldInfo(cls.world);
    std::string const className = worldInfo ? Acore::StringFormat("{} {}", worldInfo->Name, sMWClassMgr->GetClassName(cls)) : sMWClassMgr->GetClassName(cls);
    plan.className = className;
    auto refuse = [&](std::string const& text)
    {
        LOG_ERROR("entities.player", "Player::PrepareClassModuleMail: player {} ({}): the things its world's module keeps for class ({}, {}) {} were not mailed and nothing "
            "changed: {}", GetName(), lowGuid, uint32(cls.world), cls.id, className, text);
        if (refusal)
            *refusal = text;
        plan.Clear();
        return false;
    };

    if (!m_mwClassSet.loaded || !cls.IsSet())
        return refuse("no class set");
    if (!sMWClassMgr->GetClassInfo(cls))
        return refuse("not a class of the registry");
    for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
        if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls == cls)
            return refuse(Acore::StringFormat("the class is active (class slot {})", uint32(n + 1)));
    std::set<Item const*> seen;
    for (MWClassModuleMailItem const& entry : items)
    {
        if (!entry.item)
            return refuse("an empty item");
        if (!seen.insert(entry.item).second)
            return refuse(Acore::StringFormat("item {} is listed twice", entry.item->GetGUID().GetCounter()));
        if (entry.item->GetOwnerGUID() != GetGUID())
            return refuse(Acore::StringFormat("item {} is another character's", entry.item->GetGUID().GetCounter()));
        if (entry.item->IsNotEmptyBag())
            return refuse(Acore::StringFormat("bag {} has something in it", entry.item->GetGUID().GetCounter()));
    }
    for (MWClassModuleMailItem const& entry : items)
    {
        plan.items.emplace_back(entry.item, entry.slot);
        MWClassMailItemSource source;
        source.table = MW_CLASS_MAIL_FROM_MODULE;
        source.bag = entry.bag;
        source.slot = entry.slot;
        source.moduleCarried = entry.carried;
        plan.sources.push_back(source);
        if (entry.carried)
            ++plan.inventoryItems;
    }
    plan.rowCount = uint32(plan.items.size()) - plan.inventoryItems;
    plan.inventoryRowCount = plan.inventoryItems;
    plan.expectedText = "the module's";
    if (plan.items.empty())
        return true;

    // The mails as the dormant mail's (PrepareClassEquipmentMail): twelve items each, ten years, the same subjects and bodies
    uint32 const itemCount = uint32(plan.items.size());
    uint32 const mailCount = (itemCount + MAX_MAIL_ITEMS - 1) / MAX_MAIL_ITEMS;
    plan.mailIds.assign(mailCount, 0);
    for (uint32& mailId : plan.mailIds)
        mailId = sObjectMgr->GenerateMailID();
    plan.deliverTime = GameTime::GetGameTime().count();
    // MW-DEV 18.27 1B: a kept mail by IsMWKeptMail (Mail.h), which this life, the GM stationery, MAIL_CHECK_MASK_COPIED and the self-sender make; keep them in step
    uint32 const dormantMailLifeDays = 3650;
    plan.expireTime = plan.deliverTime + dormantMailLifeDays * DAY;
    plan.subjects.assign(mailCount, std::string());
    plan.bodies.assign(mailCount, std::string());
    bool const withBags = plan.inventoryItems != 0;
    std::string const mailBody = withBags
        ? Acore::StringFormat("Your {} is not open to your new roles or alignment, so it has been set aside, and these are the equipment and the bags it had. "
            "If a later change opens it again, it comes back without them. This mail does not expire.", className)
        : Acore::StringFormat("Your {} is not open to your new roles or alignment, so it has been set aside, and this is the equipment it had. "
            "If a later change opens it again, it comes back without it. This mail does not expire.", className);
    std::string const what = withBags ? "equipment and bags" : "equipment";
    for (uint32 m = 0; m < mailCount; ++m)
    {
        plan.subjects[m] = mailCount > 1 ? Acore::StringFormat("Your {}'s {} ({} of {})", className, what, m + 1, mailCount) : Acore::StringFormat("Your {}'s {}", className, what);
        plan.bodies[m] = mailBody;
    }
    return true;
}

// MW-DEV stage 10 chunk 10.5: the mail rows of a module's plan into the module's transaction (AppendClassEquipmentMail's mail rows; the items' rows are the
// module's)
void Player::AppendClassModuleMailRows(MWClassEquipmentMailPlan& plan, CharacterDatabaseTransaction trans)
{
    if (plan.items.empty() || !plan.fromModule)
        return;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    for (uint32 m = 0; m < uint32(plan.mailIds.size()); ++m)
    {
        uint8 index = 0;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MAIL);
        stmt->SetData(index, plan.mailIds[m]);
        stmt->SetData(++index, uint8(MAIL_NORMAL));
        stmt->SetData(++index, int8(MAIL_STATIONERY_GM));
        stmt->SetData(++index, uint16(0));
        stmt->SetData(++index, lowGuid);
        stmt->SetData(++index, lowGuid);
        stmt->SetData(++index, plan.subjects[m]);
        stmt->SetData(++index, plan.bodies[m]);
        stmt->SetData(++index, true);
        stmt->SetData(++index, uint32(plan.expireTime));
        stmt->SetData(++index, uint32(plan.deliverTime));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint32(0));
        stmt->SetData(++index, uint8(MAIL_CHECK_MASK_COPIED));
        trans->Append(stmt);
    }
    plan.appended = true;
}

uint32 Player::GetClassModuleMailId(MWClassEquipmentMailPlan const& plan, uint32 itemIndex)
{
    return itemIndex / MAX_MAIL_ITEMS < plan.mailIds.size() ? plan.mailIds[itemIndex / MAX_MAIL_ITEMS] : 0;
}

// Stage 8 chunk 8.7 (Player.h): the classes with kind 1 rows that are in no class slot, and the inbox's rows
bool Player::QueryStoredClassEquipment(std::vector<std::pair<uint8, uint32>>& classes, uint32& inboxRows)
{
    classes.clear();
    inboxRows = 0;
    if (!m_mwClassSet.loaded)
        return false;
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_EQUIP_COUNTS);
    stmt->SetData(0, lowGuid);
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            uint8 const world = fields[0].Get<uint8>();
            uint32 const key = fields[1].Get<uint32>();
            bool active = false;
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
                if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls.world == world && m_mwClassSet.slots[n].key == key)
                    active = true;
            if (!active)
                classes.emplace_back(world, key);
        } while (result->NextRow());
    }
    // Stage 9 chunk 9.6 (research 13 section 7.2): the classes in no slot with carried inventory rows too, each class once
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_INV_COUNTS);
    stmt->SetData(0, lowGuid);
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            std::pair<uint8, uint32> const stored(fields[0].Get<uint8>(), fields[1].Get<uint32>());
            bool active = false;
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS; ++n)
                if (m_mwClassSet.slots[n].IsSet() && m_mwClassSet.slots[n].cls.world == stored.first && m_mwClassSet.slots[n].key == stored.second)
                    active = true;
            if (!active && std::find(classes.begin(), classes.end(), stored) == classes.end())
                classes.push_back(stored);
        } while (result->NextRow());
    }
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_INBOX_COUNT);
    stmt->SetData(0, lowGuid);
    PreparedQueryResult inbox = CharacterDatabase.Query(stmt);
    if (!inbox)
        return false;
    inboxRows = uint32(inbox->Fetch()[0].Get<uint64>());
    return true;
}

bool Player::QueryClassRecordState(MWClassId cls, uint32 key, MWClassRecordState& state) const
{
    state = MWClassRecordState();
    if (!cls.IsSet())
        return false;

    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_RECORD_STATE);
    uint8 index = 0;
    for (uint8 i = 0; i < 8; ++i)
    {
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, cls.world);
        stmt->SetData(index++, key);
    }
    for (uint8 i = 0; i < 3; ++i)
    {
        stmt->SetData(index++, lowGuid);
        stmt->SetData(index++, cls.world);
        stmt->SetData(index++, key);
        stmt->SetData(index++, cls.world);
        stmt->SetData(index++, key);
    }
    PreparedQueryResult result = CharacterDatabase.Query(stmt);
    if (!result)
        return false;

    Field* fields = result->Fetch();
    state.hasRecord = fields[0].Get<uint64>() != 0;
    state.flags = uint32(fields[1].Get<uint64>());
    state.parkedRows = uint32(fields[2].Get<uint64>());
    state.comboRows = uint32(fields[3].Get<uint64>());
    return true;
}

// DESIGN.md B.0's import marks: a class is brought over only when it has no mark (MWClassRecordState::CanStillImport), and then only if its world holds a
// pre-rewrite profile of it, or worn items stored for it.  Having no Secondary has no record: its mark is mw_character.flags' NO_SECONDARY_MARKED.  When the
// profile's pair (the Primary it was made beside, the class) has rows already, those are the truth for its action bars and auras, and the profile's are left
// out.  Its worn items are never left out: the mark would leave them where nobody can reach them
bool Player::QueryClassImport(MWClassId cls, uint32 key, bool& pending, MWClassImport& import, std::string& refusal)
{
    pending = false;
    import = MWClassImport();
    refusal.clear();
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    if (IsImportReadFailedByTest(1))
        return false;

    if (cls.IsSet())
    {
        // MW-DEV 18.27 old profiles: a class seated in either slot is played from its live rows.  The old system left a copy of a class behind when it was taken up
        // again, so one may lie there that is older than what the character has now
        if (cls == primary.cls || (secondary.IsSet() && cls == secondary.cls))
            return true;
        MWClassRecordState state;
        if (!QueryClassRecordState(cls, key, state))
            return false;
        if (!state.CanStillImport())
            return true;
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.world))
            pending = handler->PrepareClassImport(this, primary.cls, cls, import, refusal);
    }
    else
    {
        if ((m_mwClassSet.flags & MW_CHARACTER_FLAG_NO_SECONDARY_MARKED) != 0)
            return true;
        for (uint32 world = 0; world < 256 && !pending; ++world)
            if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(uint8(world)))
                pending = handler->PrepareClassImport(this, primary.cls, MWClassId(), import, refusal);
    }
    if (!pending)
        return true;
    SwitchCombo combo;
    combo.primaryWorld = import.pairPrimary.IsSet() ? import.pairPrimary.world : primary.cls.world;
    combo.primaryKey = import.pairPrimary.IsSet() ? uint32(import.pairPrimary.id) : primary.key;
    if (cls.IsSet())
    {
        combo.secondaryWorld = cls.world;
        combo.secondaryKey = key;
    }
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_COMBO_ROW_COUNT);
    uint8 index = 0;
    for (uint8 i = 0; i < 3; ++i)
        index = BindSwitchCombo(stmt, index, GetGUID().GetCounter(), combo);
    PreparedQueryResult result = CharacterDatabase.Query(stmt);
    if (!result)
        return false;
    if (result->Fetch()[0].Get<uint64>() != 0)
    {
        import.pairHasRows = true;
        import.actions.clear();
        import.auras.clear();
        // Having no Secondary brings nothing but its pair's things
        if (!cls.IsSet() && import.items.empty())
        {
            pending = false;
            import = MWClassImport();
            refusal.clear();
        }
    }
    return true;
}

bool Player::BeginClassSwitch(MWClassSwitchRequest const& request, uint32 castSpellId, std::string* refusal)
{
    // Every refusal reaches the player's chat, and the caller's text when it asked for it (a GM command)
    auto refuse = [this, refusal](std::string const& text)
    {
        if (refusal)
            *refusal = text;
        SendSwitchMessage(this, text);
        return false;
    };

    if (!m_mwClassSet.loaded)
    {
        LOG_INFO("server.mwclass", "Player::BeginClassSwitch: player {} ({}) has no class set loaded", GetName(), GetGUID().ToString());
        return refuse("Your classes cannot be changed right now.");
    }

    // Stage 2c: the switch a change of roles or alignment needs is the system's: no other pick replaces it or calls it off (it runs at the next
    // update, so this lasts a moment)
    if (m_mwClassSwitch.pending && m_mwClassSwitch.request.matrixChange)
        return refuse("Your classes are being changed for your new roles or alignment. Try again in a moment.");
    // MW-DEV 18.27 1C (review N1): while the character service's picks wait to land, only their landing switches (the player's request, GM .mwclass
    // set and the border wait; the arrival flow lands the picks first)
    if (request.servicePick == MW_SERVICE_PICK_NONE && HasPendingServicePicks())
        return refuse("Your classes cannot change until your character service choices are applied.");

    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    // Stage 4 (chunk 4.2): the Primary changes, the Secondary is kept (one change at a time, checked below)
    bool const primaryChanges = RequestChangesPrimary(request, primary);

    std::string targetName = GetSwitchClassText(primaryChanges ? request.primary : request.secondary);
    // Stage 10 chunk 10.10: a request that changes both slots (bothSlots; _CheckPrimaryClassRequest refuses it unflagged) names both
    bool const bothChange = primaryChanges && (request.secondary.IsSet()
        ? (!secondary.IsSet() || secondary.cls != request.secondary || secondary.key != request.secondaryKey)
        : secondary.IsSet());
    if (bothChange)
        targetName = Acore::StringFormat("{} and {}", GetSwitchClassText(request.primary), GetSwitchClassText(request.secondary));
    bool isCurrent = !primaryChanges && (request.secondary.IsSet()
        ? (secondary.IsSet() && secondary.cls == request.secondary && secondary.key == request.secondaryKey)
        : !secondary.IsSet());
    if (isCurrent)
    {
        // Picking the classes held calls off a change under way
        std::string text;
        if (m_mwClassSwitch.pending && RequestChangesPrimary(m_mwClassSwitch.request, primary))
            text = Acore::StringFormat("You stop changing class, and your Primary class remains |cff4CFF00{}|r.", GetSwitchClassText(primary.cls));
        else if (m_mwClassSwitch.pending)
            text = Acore::StringFormat("You stop changing class, and your Secondary class remains |cff4CFF00{}|r.", targetName);
        else
            return refuse(Acore::StringFormat("Your Secondary class is already |cff4CFF00{}|r.", targetName));
        if (refusal)
            *refusal = text;
        CancelClassSwitch(true, text);
        return false;
    }

    // Picking the change already under way leaves its cast running
    MWClassSwitchRequest const& pendingRequest = m_mwClassSwitch.request;
    if (m_mwClassSwitch.pending && pendingRequest.primary == request.primary && pendingRequest.primaryKey == request.primaryKey
        && pendingRequest.secondary == request.secondary && pendingRequest.secondaryKey == request.secondaryKey)
        return refuse(Acore::StringFormat("You are already changing your {} to |cff4CFF00{}|r.", bothChange ? "Primary and Secondary classes" :
            (primaryChanges ? "Primary class" : "Secondary class"), targetName));

    if (castSpellId != 0 && !sSpellMgr->GetSpellInfo(castSpellId))
    {
        LOG_ERROR("entities.player", "Player::BeginClassSwitch: the class change spell {} does not exist, so player {} ({}) cannot change class", castSpellId, GetName(), GetGUID().ToString());
        return refuse("Class changes are not available right now.");
    }

    std::string reason;
    if (primaryChanges && (!_CheckPrimaryClassRequest(request, reason) || !_CanChangePrimaryClassNow(reason, request.border)))
        return refuse(reason);
    if (!_CheckSecondaryClassRequest(request, reason))
        return refuse(reason);
    if (!_CanSwitchClassSet(request, reason))
        return refuse(reason);

    // One change at a time: a new pick replaces the one being cast
    if (m_mwClassSwitch.pending)
        CancelClassSwitch(true, "");

    m_mwClassSwitch = MWClassSwitchState();
    m_mwClassSwitch.pending = true;
    m_mwClassSwitch.castSpellId = castSpellId;
    m_mwClassSwitch.request = request;
    m_mwSwitchFromPlayer = request.fromPlayer;      // MW-DEV 68a S1
    m_mwSwitchLastLine.clear();

    // MergedWorlds Meta Progression (30-M2b-core, research 30 section 4.4): a class switch starting cancels a Meta spec switch under way; here, before
    // this switch's own cast, so the cast interrupted is the spec switch's.  Every start passes here, the border's too (_CrossBorder begins and
    // performs in one call, so Player::Update's check alone would miss it).  If this switch's own cast then fails below, the Meta switch stays
    // cancelled: the player did start a class switch (review N3)
    CancelMetaSpecSwitch("a class switch started");

    // The cast is the player's own, so it can be refused, pushed back or interrupted like any other
    if (castSpellId != 0)
    {
        SpellCastResult castResult = CastSpell(this, castSpellId, false);
        if (castResult != SPELL_CAST_OK)
        {
            m_mwClassSwitch = MWClassSwitchState();
            // MW-DEV 68a (Lane Core nit, owed before 68c): this refusal ends no switch (no NotifyClassSwitchEnded), so the player's flag set above
            // goes with it; today the next BeginClassSwitch overwrites it before any end, so nothing could read it stale, but nothing should rely on that
            m_mwSwitchFromPlayer = false;
            // Round 33: the reason first (errgate's kind holds it; the cast result's number alone is masked to N); the old text follows unchanged
            LOG_INFO("server.mwclass", "Player::BeginClassSwitch cast failed ({}): player {} ({}) could not start the class change cast {} to {}: cast result {}",
                GetSwitchCastFailureText(castResult), GetName(), GetGUID().ToString(), castSpellId, targetName, uint32(castResult));
            return refuse(GetSwitchCastFailureText(castResult));
        }
    }
    return true;
}

void Player::CancelClassSwitch(bool interruptCast, std::string const& message)
{
    if (!m_mwClassSwitch.pending)
        return;

    MWClassSwitchState cancelled = m_mwClassSwitch;
    m_mwClassSwitch = MWClassSwitchState();

    if (interruptCast && cancelled.castSpellId != 0)
    {
        Spell* spell = GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (spell && spell->m_spellInfo->Id == cancelled.castSpellId && spell->getState() != SPELL_STATE_FINISHED)
            InterruptSpell(CURRENT_GENERIC_SPELL, false, false, true);
    }

    SendSwitchMessage(this, message);

    // The world modules' class pages show the class being changed to
    if (GetSession() && !GetSession()->PlayerLogout())
    {
        std::vector<SwitchClass> oldSet = GetSwitchSet(GetPrimaryClass().cls, GetPrimaryClass().key, GetSecondaryClass().cls, GetSecondaryClass().key);
        std::vector<SwitchClass> requestSet = GetSwitchSet(cancelled.request.primary, cancelled.request.primaryKey, cancelled.request.secondary, cancelled.request.secondaryKey);
        NotifyClassSwitchEnded(this, oldSet, requestSet, MW_CLASS_SWITCH_CALLED_OFF, RequestChangesPrimary(cancelled.request, GetPrimaryClass()));
    }
}

void Player::OnClassSwitchCastLanded(uint32 spellId)
{
    // MergedWorlds Meta Progression (30-M2b-core): the Meta spec switch's own cast (MW.Meta.SpecSwitchSpell) lands the same way (PlayerMeta.cpp)
    OnMetaSpecSwitchCastLanded(spellId);

    if (m_mwClassSwitch.pending && m_mwClassSwitch.castSpellId != 0 && m_mwClassSwitch.castSpellId == spellId)
        m_mwClassSwitch.castLanded = true;
}

void Player::_UpdateClassSwitch()
{
    // Stage 9 chunk 9.3 (research 13 section 9.2): SMSG_MW_INVENTORY again when a bag entered or left a bag place of any inventory
    _UpdateCarriedInventoryMessage();

    // Stage 8 chunk 8.1: what a login's equipment placement had to tell the player (the login cannot send chat before the character is in the world)
    if (!m_mwEquipChatLines.empty() && IsInWorld() && GetSession() && !GetSession()->PlayerLoading())
    {
        std::vector<std::string> lines;
        lines.swap(m_mwEquipChatLines);
        for (std::string const& line : lines)
            SendSwitchMessage(this, line);
    }

    if (!m_mwClassSwitch.pending)
        return;

    if (m_mwClassSwitch.castLanded || m_mwClassSwitch.castSpellId == 0)
    {
        _PerformClassSwitch();
        return;
    }

    // The cast ended some other way (moved, struck, cancelled), so nothing changes
    Spell* spell = GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!spell || spell->m_spellInfo->Id != m_mwClassSwitch.castSpellId || spell->getState() == SPELL_STATE_FINISHED)
        CancelClassSwitch(false, "Your class change was interrupted, and your classes are as they were.");
}

// Lane Core classset31 step D (D10 = A; design scratch\lane\descope\d10-inplace-design.md section 3.2 step 3b-c): the in-place change's leave, at the
// commit (_PerformClassSwitch, the player's map thread, Player::Update).  The hold first, as LeaveGameFormForTransfer: each module's leave on its own
// map puts the form straight back on unless the hold is set (mod-rowow LeaveROForm -> CompleteROFormChange, mod-cityofheroes' leave).  Then the return
// mark, then the handler's whole leave, then the put back level cleared (the clamp's lift comes right after this call; see LeaveGameFormForTransfer).
// The caller releases the hold when the switch ends; the mark stays until the form is on again (_UpdateInPlaceFormReturn)
bool Player::_LeaveGameFormInPlace()
{
    uint8 const world = m_mwGameFormWorld;
    MWGameFormHandler* handler = world != MW_CLASS_WORLD_NONE ? sMWClassMgr->GetGameFormHandler(world) : nullptr;
    if (!handler)
    {
        LOG_ERROR("server.mwclass", "Player::_LeaveGameFormInPlace: player {} ({}) on map {}: the form of world {} has no handler; the in-place change is called off",
            GetName(), GetGUID().GetCounter(), GetMapId(), uint32(world));
        return false;
    }
    m_mwGameFormHeld = true;
    m_mwInPlaceFormWorld = world;
    m_mwInPlaceFormMap = GetMapId();
    m_mwInPlaceFormSinceMS = getMSTime();
    m_mwInPlaceFormRetryTimer = 0;
    m_mwInPlaceFormLate = false;
    LOG_INFO("server.mwclass", "Player::_LeaveGameFormInPlace: player {} ({}) leaves the form of world {} ({}) on map {} for an in-place class change; it comes back at a later update",
        GetName(), GetGUID().GetCounter(), uint32(world), handler->GetName(), GetMapId());
    handler->LeaveGameFormNow(this);
    m_mwGameFormLevelPutBack = 0;
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE)
    {
        LOG_ERROR("server.mwclass", "Player::_LeaveGameFormInPlace: player {} ({}): the form of world {} is still on after its handler's leave; the in-place change is called off",
            GetName(), GetGUID().GetCounter(), uint32(m_mwGameFormWorld));
        return false;
    }
    return true;
}

void Player::_ClearInPlaceFormReturn()
{
    m_mwInPlaceFormWorld = MW_CLASS_WORLD_NONE;
    m_mwInPlaceFormMap = 0;
    m_mwInPlaceFormSinceMS = 0;
    m_mwInPlaceFormRetryTimer = 0;
    m_mwInPlaceFormLate = false;
}

// Lane Core classset31 step D (D10 = A, design section 3.2 step 5): the return mark, from Player::Update (beside the hold's net, before the class
// switch's own update, so never in the update of the commit itself: sessions update before maps, World::Update, so the module's identity or hero swap
// of the session update comes first).  Only while no switch is pending.  It never moves the player:
//  - the form is on (the module's own entry, mod-rowow's Midgard entry at its identity swap): the mark is cleared;
//  - not in the world, teleporting, loading, logging out, a profile-swap reload, the transfer hold: wait (a near teleport on the same map keeps it);
//  - another map than the one the form was left on (after a far teleport): cleared, the arrival's rules take over (a logout drops it with the Player);
//  - the map no longer wants the form (WantsGameForm false: mod-rowow's GM .ro form off hold, a module turned off): cleared, the form stays off;
//  - else the handler's EnterGameFormNow, every second until the form is on (a module whose identity or hero is not ready defers its own entry:
//    mod-rowow IsFormEntryPending; mod-cityofheroes needs the same guard), with one ERROR line after 30 seconds.  The world clamp waits for it
//    (_UpdateWorldLevelClamp) until then, so the form takes the real level as its own, as at an arrival
void Player::_UpdateInPlaceFormReturn(uint32 diff)
{
    uint8 const world = m_mwInPlaceFormWorld;
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateInPlaceFormReturn: player {} ({}) on map {}: the form of world {} is on again after the in-place change ({} ms)", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(m_mwGameFormWorld), getMSTimeDiff(m_mwInPlaceFormSinceMS, getMSTime()));
        _ClearInPlaceFormReturn();
        return;
    }
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsProfileSwapReloading() ||
        IsClassSwitchPending() || m_mwGameFormHeld)
        return;
    if (GetMapId() != m_mwInPlaceFormMap)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateInPlaceFormReturn: player {} ({}) is on map {}, not map {} where the form of world {} was left: the arrival decides the form",
            GetName(), GetGUID().GetCounter(), GetMapId(), m_mwInPlaceFormMap, uint32(world));
        _ClearInPlaceFormReturn();
        return;
    }
    if (m_mwInPlaceFormRetryTimer > diff)
    {
        m_mwInPlaceFormRetryTimer -= diff;
        return;
    }
    m_mwInPlaceFormRetryTimer = 1000;

    MWGameFormHandler* handler = sMWClassMgr->GetGameFormHandler(world);
    if (!handler || !handler->WantsGameForm(this, GetMapId()))
    {
        LOG_INFO("server.mwclass", "Player::_UpdateInPlaceFormReturn: player {} ({}) on map {}: the form of world {} is not wanted here now{}; it stays off", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(world), handler ? "" : " (no handler)");
        _ClearInPlaceFormReturn();
        return;
    }
    handler->EnterGameFormNow(this);
    if (m_mwGameFormWorld != MW_CLASS_WORLD_NONE)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateInPlaceFormReturn: player {} ({}) on map {}: the form of world {} ({}) is put back on after the in-place change ({} ms)", GetName(),
            GetGUID().GetCounter(), GetMapId(), uint32(world), handler->GetName(), getMSTimeDiff(m_mwInPlaceFormSinceMS, getMSTime()));
        _ClearInPlaceFormReturn();
        return;
    }
    if (!m_mwInPlaceFormLate && getMSTimeDiff(m_mwInPlaceFormSinceMS, getMSTime()) >= 30000)
    {
        m_mwInPlaceFormLate = true;
        LOG_ERROR("server.mwclass", "Player::_UpdateInPlaceFormReturn: player {} ({}) on map {}: the form of world {} ({}) is still off 30 seconds after the in-place change; "
            "its entry is tried again every second", GetName(), GetGUID().GetCounter(), GetMapId(), uint32(world), handler->GetName());
    }
}

void Player::_PerformClassSwitch()
{
    // Lane Core classset31 step D (D10 = A, design section 3.2 step 3b): the transfer hold an in-place change sets before it leaves the form lasts for
    // THIS call only, released on every exit below (a local class has the member function's access).  Armed only by _LeaveGameFormInPlace's own
    // setting of it (a hold that was already on, a border's from LeaveGameFormForTransfer before _CrossBorder, is never touched).  Kept apart from the
    // return mark: a hold left past this call would refuse the module's own entry at the session update (BeginGameForm) and be ended by
    // _UpdateGameFormHold as a transfer that did not happen
    struct InPlaceHoldRelease
    {
        Player* player;
        bool armed = false;
        ~InPlaceHoldRelease()
        {
            if (armed)
                player->m_mwGameFormHeld = false;
        }
    } inPlaceHold { this };

    // Stage 3b-2: the switch saves the outgoing Primary at the unit's level and lands the incoming one's: the world clamp is lifted first, so every
    // level it reads is real (the next update holds the new Primary down if the world clamps it; a switch called off is held down again the same way).
    // Lane Core classset31 step D (D10): an in-place change with its form on lifts it only after the form's leave (as TeleportTo does): never while a
    // form is on, the clamp's invariant, so its refusal in the form below leaves the clamp as it was
    bool const leavesFormInPlace = m_mwClassSwitch.request.inPlace && m_mwGameFormWorld != MW_CLASS_WORLD_NONE;
    if (!leavesFormInPlace && IsWorldLevelClamped())
        LiftWorldLevelClamp();

    MWClassSwitchRequest request = m_mwClassSwitch.request;
    m_mwClassSwitch = MWClassSwitchState();
    BorderChatQuietScope const borderChat(this, request.border);

    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    MWActiveClass const oldPrimary = GetPrimaryClass();
    MWActiveClass const oldSecondary = GetSecondaryClass();
    std::vector<SwitchClass> oldSet = GetSwitchSet(oldPrimary.cls, oldPrimary.key, oldSecondary.cls, oldSecondary.key);
    std::vector<SwitchClass> newSet = GetSwitchSet(request.primary, request.primaryKey, request.secondary, request.secondaryKey);
    // Stage 4: everything a Primary change adds hangs on this, so a Secondary change runs exactly what it ran before.  One change at a time: a
    // Primary change keeps the Secondary (_CheckPrimaryClassRequest), unless the request is flagged bothSlots (stage 10 chunk 10.10): then the
    // Secondary changes with it, and every step below that a Primary change runs also carries the Secondary's change (they follow the two sets)
    bool const primaryChanges = RequestChangesPrimary(request, oldPrimary);
    char const* slotName = GetSwitchSlotText(primaryChanges);
    std::string fromName = GetSwitchClassText(primaryChanges ? oldPrimary.cls : oldSecondary.cls);
    std::string toName = GetSwitchClassText(primaryChanges ? request.primary : request.secondary);
    // Stage 10 chunk 10.10: a request flagged bothSlots that changes both (the checks below refuse any other request that would): the log and the chat
    // name both.  Everything else below follows the two sets, whatever the number of slots that change
    bool const secondaryChanges = request.secondary.IsSet()
        ? (!oldSecondary.IsSet() || oldSecondary.cls != request.secondary || oldSecondary.key != request.secondaryKey)
        : oldSecondary.IsSet();
    bool const bothChange = primaryChanges && secondaryChanges;
    if (bothChange)
    {
        slotName = "Primary and Secondary";
        fromName = Acore::StringFormat("{} and {}", GetSwitchClassText(oldPrimary.cls), GetSwitchClassText(oldSecondary.cls));
        toName = Acore::StringFormat("{} and {}", GetSwitchClassText(request.primary), GetSwitchClassText(request.secondary));
    }

    // Things can have changed in the moment since the cast finished (a GM command's switch has no cast and runs at the next update)
    std::string reason;
    auto stillAllowed = [&]()
    {
        bool allowed = true;
        if (primaryChanges)
            allowed = _CheckPrimaryClassRequest(request, reason) && _CanChangePrimaryClassNow(reason, request.border);
        if (allowed)
            allowed = _CheckSecondaryClassRequest(request, reason);
        return allowed && _CanSwitchClassSet(request, reason);
    };
    auto callOff = [&]()
    {
        SendSwitchMessage(this, reason);
        // Stage 2c: a change of roles or alignment stops with its switch: the values never land (between two switches, the Secondary stays dropped)
        if (request.matrixChange)
        {
            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the switch for a change of roles or alignment to {} was called off ({}); the values stay {}", GetName(),
                lowGuid, GetMatrixValuesText(request.role, request.secondaryRole, request.alignment), reason,
                GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment));
            SendSwitchMessage(this, "Your roles and alignment stay as they were.");
        }
        NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF, primaryChanges);
    };

    // Lane Core classset31 step D (D10 = A, design section 3.2 step 3): the in-place change with its form on.
    //  a. The same re-check, IN the form (CanSwitchClassesNow's in-place skips; the modules' in-place clauses): a refusal (a mob aggroed during the
    //     cast) calls the switch off with the form never left.  Nor while a spell is being carried out (the leave moves bags and unlearns the form's
    //     spells; LeaveGameFormForTransfer's rule): Player::Update runs none, so this is a net only.
    //  b, c. The hold (released when this call ends, inPlaceHold), the return mark, the handler's leave (_LeaveGameFormInPlace).  From here EVERY exit
    //     of this switch (called off, not committed, done) leaves the mark set: the form comes back on at a later Player::Update with whatever class
    //     is seated then (_UpdateInPlaceFormReturn).  A form still on after the leave calls the switch off.
    //  d. The world clamp is lifted (as TeleportTo does, after the form's leave).
    //  e. The re-check again and the rest of the engine as for any switch, with the character as itself.
    if (leavesFormInPlace)
    {
        bool inForm = stillAllowed();
        if (inForm)
            for (uint8 i = 0; i < CURRENT_MAX_SPELL && inForm; ++i)
                if (Spell const* spell = GetCurrentSpell(CurrentSpellTypes(i)); spell && !spell->IsInterruptable())
                {
                    reason = "You cannot change your class right now.";
                    inForm = false;
                }
        if (!inForm)
        {
            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the in-place change of {} {} to {} is called off in the form of world {}, which stays on ({})",
                GetName(), lowGuid, slotName, fromName, toName, uint32(m_mwGameFormWorld), reason);
            callOff();
            return;
        }
        bool const holdWasOn = m_mwGameFormHeld;
        bool const left = _LeaveGameFormInPlace();
        inPlaceHold.armed = !holdWasOn && m_mwGameFormHeld;
        if (!left)
        {
            reason = "Your classes could not be changed right now.";
            callOff();
            return;
        }
        if (IsWorldLevelClamped())
            LiftWorldLevelClamp();
    }

    if (!stillAllowed())
    {
        callOff();
        return;
    }

    std::vector<SwitchClass> leaving;
    for (SwitchClass const& cls : oldSet)
        if (!SetHasClass(newSet, cls))
            leaving.push_back(cls);
    std::vector<SwitchClass> entering;
    for (SwitchClass const& cls : newSet)
        if (!SetHasClass(oldSet, cls))
            entering.push_back(cls);
    // Stage 5b (chunk 5b.2, decision D134): a class moving from the Bonus slot into the Primary slot (.mwclass primary eq_warrior from a WoW Warrior with
    // a Norrath Secondary, whose Bonus is the EverQuest Warrior) is in both sets, so the comparison above sees it neither leave nor enter.  It ENTERS the
    // Primary slot, as any class taken as Primary does: its record is made (below, at the start level when it has none: the Bonus has no record of its
    // own, D5), it gets its import mark and its world's OnClassActivated for the Primary slot, first time when it never had a record.  It leaves
    // nothing: what it owns as the Bonus stays live (its parked tables are empty while it is active, so its restore below moves nothing).  The reverse,
    // a Primary that becomes the Bonus, stays active with its rows and its record and needs nothing: it plays at the Primary's level, as every Bonus does
    // (_RecomputeClassLevels)
    if (primaryChanges)
        for (SwitchClass const& cls : newSet)
            if (cls.slot == MW_CLASS_SLOT_PRIMARY)
                for (SwitchClass const& old : oldSet)
                    if (old.slot == MW_CLASS_SLOT_BONUS && IsSameClass(old, cls))
                        entering.push_back(cls);
    std::vector<MWClassId> newClasses;
    for (SwitchClass const& cls : newSet)
        newClasses.push_back(cls.cls);

    // Power step P7: which stock powers leave the classes' mask (their values are parked), come into it with a parked value (it comes back), or
    // stay in it with a parked value left from a change made outside the engine (a GM setter; that value is dropped: a row exists only while its
    // power is outside the mask).  The values are the ones the powers have now, before anything of the switch runs
    uint32 const oldPowerMask = GetClassSetPowerMask();
    uint32 const newPowerMask = GetClassesPowerMask(newClasses);
    uint32 powerValues[MW_STOCK_POWER_COUNT] = { };
    uint32 parkingPowerMask = 0;
    uint32 restoringPowerMask = 0;
    uint32 droppingPowerMask = 0;
    for (uint8 i = 0; i < MW_STOCK_POWER_COUNT; ++i)
    {
        if (i == POWER_RUNE)
            continue;
        uint32 const bit = 1u << i;
        powerValues[i] = GetPower(Powers(i));
        if ((oldPowerMask & bit) != 0 && (newPowerMask & bit) == 0)
            parkingPowerMask |= bit;
        else if ((newPowerMask & bit) != 0 && (m_mwClassSet.parkedPowerMask & bit) != 0)
        {
            if ((oldPowerMask & bit) == 0)
                restoringPowerMask |= bit;
            else
                droppingPowerMask |= bit;
        }
    }

    SwitchCombo oldCombo;
    oldCombo.primaryWorld = oldPrimary.cls.world;
    oldCombo.primaryKey = oldPrimary.key;
    oldCombo.secondaryWorld = oldSecondary.IsSet() ? oldSecondary.cls.world : uint8(MW_CLASS_WORLD_NONE);
    oldCombo.secondaryKey = oldSecondary.IsSet() ? oldSecondary.key : 0;
    SwitchCombo newCombo;
    newCombo.primaryWorld = request.primary.world;
    newCombo.primaryKey = request.primaryKey;
    newCombo.secondaryWorld = request.secondary.IsSet() ? request.secondary.world : uint8(MW_CLASS_WORLD_NONE);
    newCombo.secondaryKey = request.secondary.IsSet() ? request.secondaryKey : 0;
    bool comboChanges = !(oldCombo == newCombo);

    // 2. Everything already queued for this character is written before anything is read (the row lock waits out an earlier transaction)
    uint32 switchStartMS = getMSTime();
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }
    uint32 const flushDoneMS = getMSTime();

    // 3. Reads, before anything changes.  A class never played under the class system starts as new, unless its world holds a pre-rewrite
    // profile of it to bring over (below)
    for (SwitchClass& cls : entering)
    {
        MWClassRecordState state;
        if (!QueryClassRecordState(cls.cls, cls.key, state))
        {
            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not read the record state of class ({}, {}) for player {} ({}); the switch to {} was not made",
                uint32(cls.cls.world), cls.key, GetName(), lowGuid, toName);
            SendSwitchMessage(this, "Your classes could not be changed right now.");
            NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF, primaryChanges);
            return;
        }
        cls.firstTime = state.IsNew();
        // Stage 5b (chunk 5b.2, D78, D134): a class of another world entering the Primary slot starts for the first time when it has no record and no mark.
        // Rows it has parked from a time as the Bonus (which has no record, D5) do not make it a class that was played: it gets its start and its
        // native mark as the Bonus moving into the Primary slot does.  A WoW class entering the Primary slot keeps the rule above (it is never a Bonus)
        if (cls.slot == MW_CLASS_SLOT_PRIMARY && cls.cls.world != MW_WORLD_AZEROTH)
            cls.firstTime = !state.hasRecord && (state.flags & MW_CHARACTER_CLASS_FLAGS_MARKED) == 0;
    }

    // Stage 6 (chunk 6.4a, MWDevNotes research 11a 1.3 and 1.4): the talent builds.  Each WoW class of the old set has the key of its live build
    // worked out with the old Primary, each of the new set with the new Primary; a pair with no toggle row gets its first state (the Primary
    // version when the class's own build has any talent in any spec, else the Secondary version; for glyphs the same by its own page), made in
    // transaction 2.  A class whose key is the same before and after is not touched; every other old build parks its live rows under its key and
    // every other new build comes live.  So a kept Secondary is re-keyed when the Primary changes, unless it stays on its own build.  The parked
    // rows are read here, before anything changes: rows already under a key about to be parked into mean a wrong label, and the switch is refused
    // with nothing changed (research 11a 1.4, risk 1).  The class lists and the toggles are in memory (login and the last reload read them)
    std::vector<SwitchTalentBuild> oldTalentBuilds;
    std::vector<SwitchTalentBuild> newTalentBuilds;
    std::vector<SwitchTalentBuild> talentParks;
    std::vector<SwitchTalentBuild> talentRestores;
    {
        SwitchTalentBuild const* oldSecondaryBuild = nullptr;
        for (SwitchClass const& cls : oldSet)
        {
            if (!IsSwitchTalentClass(cls))
                continue;
            SwitchTalentBuild build;
            build.slot = cls.slot;
            build.classId = cls.cls.id;
            build.build = MWBuildKey(cls.cls.world, cls.key);
            if (cls.slot == MW_CLASS_SLOT_SECONDARY)
            {
                MWClassBuildRow const* row = GetClassBuildRow(cls.cls.world, cls.key, oldPrimary.cls.world, oldPrimary.key);
                if (row && row->talentVersion == MW_BUILD_VERSION_SECONDARY)
                    build.build = MWBuildKey(cls.cls.world, cls.key, oldPrimary.cls.world, oldPrimary.key);
            }
            oldTalentBuilds.push_back(build);
        }
        for (SwitchTalentBuild const& build : oldTalentBuilds)
            if (build.slot == MW_CLASS_SLOT_SECONDARY)
                oldSecondaryBuild = &build;

        std::vector<SwitchClass> newTalentClasses;
        for (SwitchClass const& cls : newSet)
            if (IsSwitchTalentClass(cls))
                newTalentClasses.push_back(cls);
        bool sameTalentClasses = !primaryChanges && newTalentClasses.size() == oldTalentBuilds.size();
        for (std::size_t i = 0; sameTalentClasses && i < newTalentClasses.size(); ++i)
            sameTalentClasses = newTalentClasses[i].slot == oldTalentBuilds[i].slot && newTalentClasses[i].cls.id == oldTalentBuilds[i].classId;

        // The parked rows (only when the talent classes or the Primary change: a Secondary change between two classes of other worlds moves none)
        std::vector<MWParkedTalentRow> parkedRows;
        if (!sameTalentClasses)
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_TALENTS_PARKED);
            stmt->SetData(0, lowGuid);
            if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
            {
                do
                {
                    Field* fields = result->Fetch();
                    MWParkedTalentRow row;
                    row.build = MWBuildKey(fields[0].Get<uint8>(), fields[1].Get<uint32>(), fields[2].Get<uint8>(), fields[3].Get<uint32>());
                    row.spell = fields[4].Get<uint32>();
                    row.specMask = fields[5].Get<uint8>();
                    parkedRows.push_back(row);
                } while (result->NextRow());
            }
        }

        for (SwitchClass const& cls : newTalentClasses)
        {
            SwitchTalentBuild build;
            build.slot = cls.slot;
            build.classId = cls.cls.id;
            build.build = MWBuildKey(cls.cls.world, cls.key);
            if (cls.slot == MW_CLASS_SLOT_SECONDARY)
            {
                MWClassBuildRow const* row = GetClassBuildRow(cls.cls.world, cls.key, request.primary.world, request.primaryKey);
                if (row)
                {
                    if (row->talentVersion == MW_BUILD_VERSION_SECONDARY)
                        build.build = MWBuildKey(cls.cls.world, cls.key, request.primary.world, request.primaryKey);
                }
                else if (oldSecondaryBuild && !primaryChanges && oldSecondaryBuild->classId == cls.cls.id)
                    build.build = oldSecondaryBuild->build;     // The same pair as before (from before 6.4a, no row): as it was
                else
                {
                    // A new pair.  Its class's own build is live when it is in the old set on its own key (memory, saved by transaction 1 below
                    // as it is now), else it rests under (class; 255, 0)
                    bool ownLive = false;
                    for (SwitchTalentBuild const& old : oldTalentBuilds)
                        if (old.classId == cls.cls.id && old.build.IsOwn())
                            ownLive = true;
                    bool ownHasTalents = false;
                    if (ownLive)
                    {
                        for (PlayerTalentMap::const_iterator itr = m_talents.begin(); itr != m_talents.end() && !ownHasTalents; ++itr)
                            if (itr->second->State != PLAYERSPELL_REMOVED && itr->second->State != PLAYERSPELL_TEMPORARY && itr->second->specMask != 0 && IsTalentOfClass(itr->first, cls.cls.id))
                                ownHasTalents = true;
                    }
                    else
                    {
                        MWBuildKey const own(cls.cls.world, cls.key);
                        for (MWParkedTalentRow const& parkedRow : parkedRows)
                            if (parkedRow.build == own && parkedRow.specMask != 0)
                                ownHasTalents = true;
                    }
                    // Stage 6 chunk 6.4c (TODO T97 e): its own glyph page is live (m_Glyphs, character_glyphs) when it is the old Primary, which
                    // transaction 1 below saves as memory holds it: read from memory, every spec; else it rests under (class; 255, 0).  The page of
                    // the old Secondary is never live (its pages are used where they rest)
                    bool ownHasGlyphs = false;
                    if (oldPrimary.cls == cls.cls && oldPrimary.key == cls.key)
                    {
                        for (uint8 spec = 0; spec < GetSpecsCount() && spec < MAX_TALENT_SPECS && !ownHasGlyphs; ++spec)
                            for (uint8 socket = 0; socket < MAX_GLYPH_SLOT_INDEX && !ownHasGlyphs; ++socket)
                                ownHasGlyphs = GetPageGlyph(MW_CLASS_SLOT_PRIMARY, socket, int8(spec)) != 0;
                    }
                    else
                    {
                        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_CLASS_OWN_GLYPHS_COUNT);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, cls.cls.world);
                        stmt->SetData(2, cls.key);
                        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
                            ownHasGlyphs = result->Fetch()[0].Get<uint64>() != 0;
                    }
                    build.newPair = true;
                    build.firstTalentVersion = ownHasTalents ? MW_BUILD_VERSION_PRIMARY : MW_BUILD_VERSION_SECONDARY;
                    build.firstGlyphVersion = ownHasGlyphs ? MW_BUILD_VERSION_PRIMARY : MW_BUILD_VERSION_SECONDARY;
                    if (build.firstTalentVersion == MW_BUILD_VERSION_SECONDARY)
                        build.build = MWBuildKey(cls.cls.world, cls.key, request.primary.world, request.primaryKey);
                }
            }
            newTalentBuilds.push_back(build);
        }

        for (SwitchTalentBuild const& build : oldTalentBuilds)
            if (!HasSwitchTalentBuild(newTalentBuilds, build))
                talentParks.push_back(build);
        for (SwitchTalentBuild const& build : newTalentBuilds)
            if (!HasSwitchTalentBuild(oldTalentBuilds, build))
                talentRestores.push_back(build);

        // The fail-safe: no row may already rest under a key a build is about to be parked into
        for (SwitchTalentBuild const& build : talentParks)
        {
            uint32 misplaced = 0;
            for (MWParkedTalentRow const& parkedRow : parkedRows)
                if (parkedRow.build == build.build)
                    ++misplaced;
            if (misplaced == 0)
                continue;
            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has {} talent rows parked under {}, the key its live talents of class {} are to be parked into; "
                "the switch to {} was refused and nothing changed", GetName(), lowGuid, misplaced, build.build.ToString(), uint32(build.classId), toName);
            SendSwitchMessage(this, "Your classes cannot be changed: some of your stored talents need a game master's attention (they are safe and have been logged).");
            NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF, primaryChanges);
            return;
        }
    }

    // Stage 4 (step 4): the incoming Primary's level, experience and talent hold level, from its record (loaded at login; an inactive class's row
    // cannot have changed since), else a new class's start (D23); and the health share the character keeps (D20)
    uint8 newPrimaryLevel = 0;
    uint8 newPrimaryHoldLevel = 0;
    bool newPrimaryFirstTime = false;
    float const healthShare = GetHealthPct();
    if (primaryChanges)
    {
        newPrimaryLevel = GetNewClassStartLevel(request.primary);
        if (MWClassRecordRow const* row = GetClassRecord(request.primary.world, request.primaryKey))
        {
            newPrimaryLevel = std::max<uint8>(row->level, 1);
            newPrimaryHoldLevel = row->talentHoldLevel;
        }
        for (SwitchClass const& cls : entering)
            if (cls.slot == MW_CLASS_SLOT_PRIMARY)
                newPrimaryFirstTime = cls.firstTime;
    }

    // Stage 8 chunk 8.1 (research 12 section 5.3 step 3): the worn items.  (a) Each entering class's set, every row checked; one whose item is missing,
    // another character's or somewhere else refuses the switch with nothing changed, and the row is named in the log (TODO T63 point 4).  (b) The new
    // pair's stored choices.  From them the new pair's choices: a stored one that is valid (its class slot is filled in the new set and that class has
    // the group), else the first class slot in the order Primary, Secondary, Bonus whose class has an item for the group (rule 2), else the first whose
    // class has the group (rule 3), else none.  A staying class's items are memory's (transaction 1 below saves them as they are); an entering class's
    // are its rows
    uint8 newEquipChoice[MW_EQUIP_GROUP_COUNT] = { };
    uint32 newEquipGroups = 0;              // The groups the new set's classes have: the choice rows written for the new pair
    uint32 classItemsParked = 0;
    uint32 classItemsPutLive = 0;
    // Stage 8 chunk 8.6: every worn item transaction 2 parks, with the class it parks it with (memory's, before anything changes)
    std::vector<MWClassDroppedItems> parkedWornItems;
    if (comboChanges)
    {
        std::map<std::pair<uint8, uint32>, uint32> enteringItemGroups;     // (world, key) of an entering class -> the groups it has an item in
        for (SwitchClass const& cls : entering)
        {
            std::vector<SwitchClassEquipRow> rows;
            ReadSwitchClassEquipRows(lowGuid, cls.cls.world, cls.key, rows);
            for (SwitchClassEquipRow const& row : rows)
            {
                if (!row.problem.empty())
                {
                    LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has a class set row of class ({}, {}) at group {} for item {} (entry {}) that {}; the switch to {} was "
                        "refused and nothing changed", GetName(), lowGuid, uint32(cls.cls.world), cls.key, uint32(row.group), row.item, row.itemEntry, row.problem, toName);
                    SendSwitchMessage(this, "Your classes cannot be changed: some of your stored gear needs a game master's attention (it is safe and has been logged).");
                    NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF, primaryChanges);
                    return;
                }
                enteringItemGroups[{ cls.cls.world, cls.key }] |= 1u << row.group;
            }
        }

        uint32 groupMaskOf[MAX_MW_CLASS_SLOTS] = { };
        SwitchClass const* newSlotClass[MAX_MW_CLASS_SLOTS] = { };
        for (SwitchClass const& cls : newSet)
        {
            if (cls.slot >= MAX_MW_CLASS_SLOTS)
                continue;
            newSlotClass[cls.slot] = &cls;
            MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(cls.cls.world);
            groupMaskOf[cls.slot] = GetHandlerEquipmentGroupMask(handler, cls.cls.id);   // R8a-5 review: group 21 only for an opted-in world
            newEquipGroups |= groupMaskOf[cls.slot];
        }
        // Whether the class in new slot n has an item for group g
        auto newClassHasItem = [&](uint8 n, uint8 g) -> bool
        {
            SwitchClass const* cls = newSlotClass[n];
            if (!cls)
                return false;
            auto entered = enteringItemGroups.find({ cls->cls.world, cls->key });
            if (entered != enteringItemGroups.end() && (entered->second & (1u << g)) != 0)
                return true;
            for (SwitchClass const& old : oldSet)
            {
                if (!IsSameClass(old, *cls) || old.slot >= MAX_MW_CLASS_SLOTS)
                    continue;
                if (GetClassContainerItem(old.slot, g))
                    return true;
                if (g < EQUIPMENT_SLOT_END && m_items[g] && m_mwClassSet.equipChoice[g] == old.slot + 1)
                    return true;
            }
            return false;
        };

        uint8 storedChoice[MW_EQUIP_GROUP_COUNT] = { };
        uint32 storedMask = 0;
        {
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_EQUIP_CHOICES_OF_PAIR);
            BindSwitchCombo(stmt, 0, lowGuid, newCombo);
            if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
            {
                do
                {
                    Field* fields = result->Fetch();
                    uint8 const g = fields[0].Get<uint8>();
                    if (g >= MW_EQUIP_GROUP_COUNT)
                        continue;
                    storedChoice[g] = fields[1].Get<uint8>();
                    storedMask |= 1u << g;
                } while (result->NextRow());
            }
        }
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
        {
            uint8 const stored = storedChoice[g];
            if ((storedMask & (1u << g)) != 0 && (stored == MW_EQUIP_CHOICE_NONE || (stored <= MAX_MW_CLASS_SLOTS && (groupMaskOf[stored - 1] & (1u << g)) != 0)))
            {
                newEquipChoice[g] = stored;
                continue;
            }
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && newEquipChoice[g] == MW_EQUIP_CHOICE_NONE; ++n)
                if ((groupMaskOf[n] & (1u << g)) != 0 && newClassHasItem(n, g))
                    newEquipChoice[g] = uint8(n + 1);
            for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && newEquipChoice[g] == MW_EQUIP_CHOICE_NONE; ++n)
                if ((groupMaskOf[n] & (1u << g)) != 0)
                    newEquipChoice[g] = uint8(n + 1);
        }
    }

    // The auras that stay on through a switch, as the world modules name them
    std::unordered_set<uint32> keepableAuraSpellIds;
    for (uint32 world = 0; world < 256; ++world)
        if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(uint8(world)))
            handler->AddClassSwitchKeptAuras(keepableAuraSpellIds);

    // A form or stance is its class's state, not the combination's: one whose spell stays the character's through the switch stays on (a
    // Warrior's stance through a change of Secondary), as the spell itself does below
    for (AuraEffect const* effect : GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
    {
        uint32 formSpellId = effect->GetId();
        bool leavesWithItsClass = false;
        for (SwitchClass const& cls : leaving)
            if (sMWClassMgr->ClassOwnsSpell(cls.cls, formSpellId))
                leavesWithItsClass = true;
        if (!leavesWithItsClass || !sMWClassMgr->GetOwnersAmong(newClasses, formSpellId).empty())
            keepableAuraSpellIds.insert(formSpellId);
    }
    // Stage 6 chunk 6.5 (D105, research 11 section 5 item 2): the auras a module derives from what the character has (its class auras) are no
    // combination's state: never parked, never restored (a row parked before is dropped when its combination is entered), taken off in memory with
    // the rest (they are not kept), and put back by their module when the switch ends.  A spell also named as kept stays kept
    std::unordered_set<uint32> derivedAuraSpellIds;
    for (uint32 world = 0; world < 256; ++world)
        if (MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(uint8(world)))
            handler->AddClassSwitchDerivedAuras(derivedAuraSpellIds);

    // Stage 6 chunk 6.5b (D222, TODO T110 b; the owner: "they should sticky to the primary"): the penalties of MW.ClassSwitch.PrimaryKeptAuras (not one
    // kept through everything, not one a module derives) stay with the Primary.  A switch that keeps the Primary keeps them on, as a kept aura, time
    // running.  A switch that changes the Primary parks them with the outgoing Primary ALONE (mw_character_combo_aura, s_world 255 and s_key
    // MW_COMBO_PRIMARY_ALONE_KEY), never with the pair, remaining time frozen, and gives the incoming Primary its own back, whatever the Secondary
    std::unordered_set<uint32> primaryKeptAuraSpellIds;
    for (uint32 spellId : sMWClassMgr->GetConfigPrimaryKeptAuraSpellIds())
        if (keepableAuraSpellIds.count(spellId) == 0 && derivedAuraSpellIds.count(spellId) == 0)
            primaryKeptAuraSpellIds.insert(spellId);
    if (!primaryChanges)
    {
        keepableAuraSpellIds.insert(primaryKeptAuraSpellIds.begin(), primaryKeptAuraSpellIds.end());
        primaryKeptAuraSpellIds.clear();
    }
    std::string primaryKeptAuraList;
    for (uint32 spellId : primaryKeptAuraSpellIds)
    {
        if (!primaryKeptAuraList.empty())
            primaryKeptAuraList += ",";
        primaryKeptAuraList += std::to_string(spellId);
    }

    std::string keptAuraList;
    for (uint32 spellId : keepableAuraSpellIds)
    {
        if (!keptAuraList.empty())
            keptAuraList += ",";
        keptAuraList += std::to_string(spellId);
    }
    std::string derivedAuraList;
    for (uint32 spellId : derivedAuraSpellIds)
    {
        if (keepableAuraSpellIds.count(spellId) != 0)
            continue;
        if (!derivedAuraList.empty())
            derivedAuraList += ",";
        derivedAuraList += std::to_string(spellId);
    }
    // What the pair's park leaves out: the kept auras (they stay live), the derived ones (they are no combination's) and, at a Primary change, the
    // Primary's penalties (parked with the Primary alone)
    std::string unparkedAuraList = keptAuraList;
    for (std::string const* list : { &derivedAuraList, &primaryKeptAuraList })
        if (!list->empty())
            unparkedAuraList += (unparkedAuraList.empty() ? "" : ",") + *list;

    // The legacy import (stage 3a-3, DESIGN.md B.0 and B.4; MW-DEV 18.27 old profiles, PLAN-1827-OLD): a class entering the Primary or the Secondary slot
    // whose world holds a pre-rewrite profile that may still be brought over (Player::QueryClassImport), and no Secondary with one, in every switch: a
    // normal one, both slots, a border, the character service's landing.  It is brought over in transaction 2, before the restore that puts it live, and
    // read and checked here, before anything is ended or written; what fails a check is skipped and logged.  A profile has two parts.  The class's (level,
    // experience, spells, skills) go to the class, under any Primary.  The pair's (action bars, auras, worn items) go to the rows of the pair it was
    // made in: live now when that is the new pair, else when the pair is next played (the worn items: the reload sorts the inbox into class sets).
    // Each profile's data stays apart (imports).  A class seated in either slot before the switch is never brought over: its live rows are the truth.  One
    // that was the Bonus is, as long as it has no record: its live rows are joined, not replaced
    std::vector<SwitchImport> imports;
    bool const noSecondaryOpen = (m_mwClassSet.flags & MW_CHARACTER_FLAG_NO_SECONDARY_MARKED) == 0 && (!oldSecondary.IsSet() || !request.secondary.IsSet());
    // Having no Secondary gets its import mark when a switch leaves it (its truth is the live tables) or enters it (imported now, or nothing to
    // import), so its pre-rewrite profile is brought over at most once (TODO T32)
    bool markNoSecondary = noSecondaryOpen;
    {
        std::vector<std::pair<MWClassId, uint32>> candidates;
        if (primaryChanges)
            candidates.emplace_back(request.primary, request.primaryKey);
        if (secondaryChanges && request.secondary.IsSet())
            candidates.emplace_back(request.secondary, request.secondaryKey);
        if (noSecondaryOpen)
            candidates.emplace_back(MWClassId(), 0u);

        // A plain border never stops for a profile that cannot be read: the class is left out of this border's set (_CrossBorder and the arrival repair
        // build the request again without it), and "no Secondary" is entered with its profile left waiting, unmarked.  Any other switch is called off, and
        // the character service's landing is tried again
        bool const plainBorder = request.border && request.servicePick == MW_SERVICE_PICK_NONE;
        auto notRead = [&](MWClassId cls, std::string const& text)
        {
            if (plainBorder)
                m_mwBorderImportUnread.push_back(cls);
            else
                SendSwitchMessage(this, text);
            NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF, primaryChanges);
        };

        std::unordered_set<uint32> seenItems;       // Over every profile of this switch
        for (auto const& [cls, key] : candidates)
        {
            std::string const className = cls.IsSet() ? GetSwitchClassText(cls) : std::string("no Secondary");
            bool pending = false;
            MWClassImport import;
            std::string refusal;
            if (!QueryClassImport(cls, key, pending, import, refusal))
            {
                LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not read whether {} of player {} ({}) has a pre-rewrite profile to bring over; {}", className, GetName(),
                    lowGuid, plainBorder && !cls.IsSet() ? "it stays waiting" : "the switch was not made");
                if (plainBorder && !cls.IsSet())
                {
                    markNoSecondary = false;
                    continue;
                }
                notRead(cls, "Your classes could not be changed right now.");
                return;
            }
            if (!pending)
                continue;
            if (!refusal.empty())
            {
                LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the pre-rewrite profile of {} ({}) cannot be brought over: {}; {}", GetName(), lowGuid, className,
                    import.source, refusal, plainBorder && !cls.IsSet() ? "it stays waiting" : "the switch was not made");
                if (plainBorder && !cls.IsSet())
                {
                    markNoSecondary = false;
                    continue;
                }
                notRead(cls, refusal);
                return;
            }

            SwitchImport imported;
            imported.cls = cls;
            imported.key = key;
            MWClassId const pairPrimary = import.pairPrimary.IsSet() ? import.pairPrimary : oldPrimary.cls;
            imported.pair.primaryWorld = pairPrimary.world;
            imported.pair.primaryKey = pairPrimary.id;
            if (cls.IsSet())
            {
                imported.pair.secondaryWorld = cls.world;
                imported.pair.secondaryKey = key;
            }
            // Leaving no Secondary beside the profile's own Primary: the live rows are what it became since, and the mark alone is set, but for worn items
            // still stored (they would be out of reach)
            if (!cls.IsSet() && imported.pair == oldCombo)
            {
                if (import.items.empty())
                    continue;
                import.actions.clear();
                import.auras.clear();
            }
            bool const pairIsLive = imported.pair == newCombo;
            imported.storedItems = uint32(import.items.size());
            imported.rows.source = import.source;
            imported.rows.itemsOnly = import.itemsOnly;
            imported.rows.pairHasRows = import.pairHasRows;
            imported.rows.pairPrimary = pairPrimary;
            imported.rows.hasLevel = import.hasLevel && cls.IsSet();
            imported.rows.level = std::max<uint8>(import.level, 1);
            imported.rows.xp = import.xp;

            // Spells and skills: the class's own only (the handler's answer, checked again), and nothing the login would refuse
            uint8 const newClassByte = sMWClassMgr->GetClassByte(request.primary);
            std::unordered_set<uint32> importedSpellIds;
            for (MWClassImportSpell const& row : import.spells)
            {
                if (!cls.IsSet() || !sMWClassMgr->ClassOwnsSpell(cls, row.spell) || !sSpellMgr->GetSpellInfo(row.spell))
                {
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: spell {} is not brought over (not a spell of the class, or no such spell)",
                        GetName(), lowGuid, import.source, row.spell);
                    continue;
                }
                if (importedSpellIds.insert(row.spell).second)
                    imported.rows.spells.push_back(row);
            }
            for (MWClassImportSkill const& row : import.skills)
            {
                if (!cls.IsSet() || !sMWClassMgr->ClassOwnsSkill(cls, row.skill) || !GetSkillRaceClassInfoForClasses(row.skill, getRace(), newClassByte, newClasses))
                {
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: skill {} is not brought over (not a skill of the class, or not one this race and class byte can hold)",
                        GetName(), lowGuid, import.source, row.skill);
                    continue;
                }
                imported.rows.skills.push_back(row);
            }

            // Action bars: a button the login would refuse is left out (the loader logs every button it cannot place, a spell the character does
            // not know among them).  For the pair that is live after the switch, the spells known then are those that stay live through it and the
            // imported ones.  For another pair nobody knows yet what the character will have when it is played: a button is left out only when its spell
            // does not exist or belongs to classes none of which is in that pair (its Bonus included)
            std::vector<MWClassId> pairClasses;
            for (SwitchClass const& pairClass : GetSwitchSet(pairPrimary, pairPrimary.id, cls, key))
                pairClasses.push_back(pairClass.cls);
            // MW-DEV 18.27 old profiles: a spell one of the new classes is taught by its module from level 1, whatever the race and WoW class, and that no level
            // row gates (Crouch 86948, Slotshift Transform 86949): the module teaches it in the reload, before the bar loads, so its button stays even when
            // the character has no such class now.  Asked of the level rows: these spells are character-wide, so GetOwnersAmong names no class for them
            auto taughtFromTheStart = [&newClasses](uint32 spellId) -> bool
            {
                std::vector<MWClassSpellLevel> const* levelRows = sMWClassMgr->GetClassSpellLevels(spellId);
                if (!levelRows || sMWClassMgr->IsGatedSpell(spellId))
                    return false;
                for (MWClassSpellLevel const& levelRow : *levelRows)
                    if (levelRow.level <= 1 && (levelRow.flags & MW_CLASS_SPELL_LEVEL_AUTO) != 0 && (levelRow.flags & MW_CLASS_SPELL_LEVEL_CONDITIONAL) == 0
                        && std::find(newClasses.begin(), newClasses.end(), levelRow.cls) != newClasses.end())
                        return true;
                return false;
            };
            for (MWClassImportAction const& row : import.actions)
            {
                char const* leftOut = nullptr;
                if (row.button >= MAX_ACTION_BUTTONS || row.action >= MAX_ACTION_BUTTON_ACTION_VALUE)
                    leftOut = "no such button or action";
                else if (row.type == ACTION_BUTTON_SPELL && !sSpellMgr->GetSpellInfo(row.action))
                    leftOut = "no such spell";
                else if (row.type == ACTION_BUTTON_SPELL && pairIsLive && importedSpellIds.count(row.action) == 0)
                {
                    if (!HasSpell(row.action) && !taughtFromTheStart(row.action))
                        leftOut = "the character will not have the spell";
                    for (SwitchClass const& old : leaving)
                        if (!leftOut && sMWClassMgr->ClassOwnsSpell(old.cls, row.action) && sMWClassMgr->GetOwnersAmong(newClasses, row.action).empty())
                            leftOut = "the spell leaves with its class";
                }
                else if (row.type == ACTION_BUTTON_SPELL && !pairIsLive && sMWClassMgr->GetOwnersAmong(pairClasses, row.action).empty() && !sMWClassMgr->GetSpellOwners(row.action).empty())
                    leftOut = "a spell no class of its pair can have";
                else if (row.type == ACTION_BUTTON_ITEM && !sObjectMgr->GetItemTemplate(row.action))
                    leftOut = "no such item";
                if (leftOut)
                {
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: action button {} (spec {}, action {}, type {}) is left out: {}",
                        GetName(), lowGuid, import.source, uint32(row.button), uint32(row.spec), row.action, uint32(row.type), leftOut);
                    continue;
                }
                imported.rows.actions.push_back(row);
            }

            // Auras: as the park takes them (none an item cast, none that stays through a switch), and none of a spell that does not exist
            for (MWClassImportAura const& row : import.auras)
            {
                if (row.itemGuid != 0 || keepableAuraSpellIds.count(row.spell) != 0 || !sSpellMgr->GetSpellInfo(row.spell))
                {
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: aura {} (item {}) is not brought over (an item's, one that stays through a switch, or no such spell)",
                        GetName(), lowGuid, import.source, row.spell, row.itemGuid);
                    continue;
                }
                imported.rows.auras.push_back(row);
            }

            // Worn items: each has to be this character's and nowhere else.  One that fails is skipped and stays where it is (it is somewhere else, or not this
            // character's).  One that has no worn slot of its own in the pair's inbox (a row that was not worn, a slot taken) gets a place past the worn ones,
            // which the reload sends to the bags, else the mail: no item is left behind
            bool itemsRead = true;
            std::set<uint8> seenSlots;
            if (import.pairHasRows && !import.items.empty())
            {
                CharacterDatabasePreparedStatement* slotStmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_COMBO_INVENTORY_SLOTS);
                BindSwitchCombo(slotStmt, 0, lowGuid, imported.pair);
                if (PreparedQueryResult slotResult = CharacterDatabase.Query(slotStmt))
                    do
                        seenSlots.insert(slotResult->Fetch()[0].Get<uint8>());
                    while (slotResult->NextRow());
            }
            for (MWClassImportItem const& row : import.items)
            {
                uint32 itemEntry = 0;
                std::string itemReason;
                bool ownLive = false;
                if (!seenItems.insert(row.item).second)
                    itemReason = "is named twice by the profiles";
                else if (!CheckImportItem(lowGuid, row.item, itemEntry, itemReason, ownLive))
                {
                    LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not check item {} of the pre-rewrite profile ({}) of player {} ({}); {}",
                        row.item, import.source, GetName(), lowGuid, plainBorder && !cls.IsSet() ? "it stays waiting" : "the switch was not made");
                    itemsRead = false;
                    break;
                }
                // Chunk W2a (W2.7): an item the SQL found in no core place may be held by a module (mod-rowow from W3b: a pending or stowed row); then it is
                // skipped.  Fix batch SW1: an expected state, not a data fault (as ownLive), so its line is INFO whatever the slot
                bool heldByModule = false;
                if (itemReason.empty())
                {
                    std::string where;
                    if (sMWClassMgr->IsItemHeldByModule(lowGuid, row.item, where))
                    {
                        itemReason = "is held by a module (" + where + ")";
                        heldByModule = true;
                    }
                }
                if (itemReason.empty())
                {
                    MWClassImportItem placed = row;
                    bool const worn = row.bag == 0 && (row.slot < EQUIPMENT_SLOT_END || row.slot == LIGHT_SOURCE_SLOT);
                    if (!worn || !seenSlots.insert(row.slot).second)
                    {
                        uint32 place = MW_IMPORT_UNWORN_PLACE;
                        while (place <= 255 && (place == LIGHT_SOURCE_SLOT || seenSlots.count(uint8(place)) != 0))
                            ++place;
                        if (place > 255)
                        {
                            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}): import of {}: no place is left for item {} (entry {}); the switch was not made",
                                GetName(), lowGuid, import.source, row.item, itemEntry);
                            itemsRead = false;
                            break;
                        }
                        seenSlots.insert(uint8(place));
                        placed.bag = 0;
                        placed.slot = uint8(place);
                        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: item {} (entry {}, bag {}, slot {}) has no worn slot of its own there and goes to the bags or the mail",
                            GetName(), lowGuid, import.source, row.item, itemEntry, row.bag, uint32(row.slot));
                    }
                    imported.rows.items.push_back(placed);
                    continue;
                }

                ++imported.skippedItems;
                if (ownLive || heldByModule)
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): import of {}: item {} (entry {}, slot {}) is skipped: it {}; it stays where it is",
                        GetName(), lowGuid, import.source, row.item, itemEntry, uint32(row.slot), itemReason);
                else
                    LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}): import of {}: item {} (entry {}, slot {}) is skipped: it {}; it stays where it is",
                        GetName(), lowGuid, import.source, row.item, itemEntry, uint32(row.slot), itemReason);
            }
            if (!itemsRead)
            {
                if (plainBorder && !cls.IsSet())
                {
                    markNoSecondary = false;
                    continue;
                }
                notRead(cls, "Your classes could not be changed right now.");
                return;
            }

            // A class brought over is not new: no native mark, no start items.  A Primary starts at the profile's level.  Items stored for a class that was
            // never played do not make it one that was
            for (SwitchClass& entered : entering)
                if (cls.IsSet() && !import.itemsOnly && entered.cls == cls && entered.key == key)
                    entered.firstTime = false;
            if (primaryChanges && !import.itemsOnly && cls == request.primary)
            {
                newPrimaryFirstTime = false;
                if (imported.rows.hasLevel)
                    newPrimaryLevel = imported.rows.level;
            }
            imports.push_back(std::move(imported));
        }
    }

    uint32 newCharacterFlags = m_mwClassSet.flags;
    if (markNoSecondary)
        newCharacterFlags |= MW_CHARACTER_FLAG_NO_SECONDARY_MARKED;

    // 4. What the outgoing classes were doing ends here, as it would at a logout
    for (SwitchClass const& cls : leaving)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
            handler->OnClassDeactivated(this, cls.slot, cls.cls);
    // A Primary change is heard by every registered handler, whatever worlds the two sets hold (stage 4, step 0b)
    if (primaryChanges)
        for (uint32 world = 0; world < 256; ++world)
            if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(uint8(world)))
                handler->OnPrimaryClassChanging(this, oldPrimary.cls, request.primary);
    // Chunk 4.5 (brief point 3): the summons other than the pet that a class of the new set made stay; the rest end with PrepareForProfileSwap.
    // The pet always goes (saved as current; the reload needs none out) and comes back with FinishProfileSwap when its class stays
    GuidUnorderedSet keptSummons;
    {
        GuidUnorderedSet judgedSummons;     // A totem is in its summon slot and among the controlled units
        // MergedWorlds 24-P3b (r24p3b-b5, S1/S5): with class pets on, a guardian pet in the pet slot (a Spirit Wolf, a Water Elemental: no Pet)
        // is judged by its spell below as any other summon; only a Pet there is skipped (as before, and as stock when they are off)
        ObjectGuid const petGuid = (IsClassPetsEnabled() && GetGuardianPet() && !GetGuardianPet()->IsPet()) ? ObjectGuid::Empty : GetPetGUID();
        auto judgeSummon = [&](Unit* summon)
        {
            if (!summon || summon->GetGUID() == petGuid || !summon->IsSummon() || summon->GetOwnerGUID() != GetGUID() || summon->GetCharmerGUID() == GetGUID())
                return;
            // MergedWorlds 24-P3b (Rev 1 B.2, S1): a class pet is never kept; PrepareForProfileSwap saves every one (focused at slot 0, held at 101)
            // and LoadPet brings back those whose class is seated.  A guardian pet (no Pet) is still judged by its spell
            if (IsClassPetsEnabled() && summon->IsPet())
                return;
            if (!judgedSummons.insert(summon->GetGUID()).second)
                return;
            // MergedWorlds (MW-DEV CORE-QUEUE 8k C1; MWModuleGuardians.h): a module guardian whose row keeps it through a switch stays; its module
            // ends it in OnClassDeactivated / OnPrimaryClassChanging (above) when the class that commands it leaves, and one its module already
            // unsummoned there is not judged.  Any other module guardian has spell 0 (a module summon sets no UNIT_CREATED_BY_SPELL): it ends, as before
            uint8 const guardianWorld = MWModuleGuardians::GetWorld(summon);
            bool const moduleGuardian = guardianWorld != MW_MODULE_GUARDIAN_NO_WORLD;
            if (moduleGuardian && summon->ToTempSummon()->GetSummonType() == TEMPSUMMON_DESPAWNED)
                return;
            uint32 spellId = summon->GetUInt32Value(UNIT_CREATED_BY_SPELL);
            bool stays = (moduleGuardian && (MWModuleGuardians::GetFlags(summon) & MW_MODULE_GUARDIAN_KEEP_THROUGH_SWITCH)) ||
                SummonStaysThroughSwitch(spellId, leaving, newClasses);
            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): summon {} (entry {}, spell {}) {} the switch to {}{}", GetName(), lowGuid,
                summon->GetGUID().GetCounter(), summon->GetEntry(), spellId, stays ? "stays through" : "ends with", toName,
                moduleGuardian ? Acore::StringFormat(" (module guardian of world {})", uint32(guardianWorld)) : std::string());
            if (stays)
                keptSummons.insert(summon->GetGUID());
        };
        for (uint8 i = 0; i < MAX_SUMMON_SLOT; ++i)
            if (i != SUMMON_SLOT_PET && m_SummonSlot[i])
                judgeSummon(GetMap()->GetCreature(m_SummonSlot[i]));
        for (Unit* controlled : m_Controlled)
            judgeSummon(controlled);
    }
    PrepareForProfileSwap(&keptSummons);

    // Stage 9 chunk 9.3 (research 13 section 7.1 step 1, D312): before the save, the class of the selected inventory is noted and the Shared inventory
    // selected (PrepareForProfileSwap has closed the trade, the loot and the casts; no refusal test, nothing sent).  From here to the end of the switch
    // Shared is the selected one, so the reload unloads only holders and held bags, and transaction 2 writes active_inventory 0.  If Shared cannot be
    // selected (logged), the switch does not go on: nothing is saved and the character carries on as it was
    uint8 const carriedSelectedBefore = m_mwSelectedInventory;
    uint8 carriedSelectedWorld = 0;
    uint32 carriedSelectedKey = 0;
    bool carriedSharedSelected = false;
    bool carriedReady = true;
    if (carriedSelectedBefore != MW_CARRIED_INVENTORY_SHARED)
    {
        GetCarriedInventoryClass(carriedSelectedBefore, carriedSelectedWorld, carriedSelectedKey);
        carriedSharedSelected = _ExchangeCarriedInventory(MW_CARRIED_INVENTORY_SHARED, true, "a class switch, step 1");
        carriedReady = carriedSharedSelected;
    }

    // 5. and 6. The character as it stands is saved first, in a transaction of its own, as the logout save always was: a switch that then
    // fails takes nothing the character earned with it.  Waiting on it also waits out everything queued ahead (the pet's own save among
    // them).  Transaction 2 then reads the character tables as its statements run
    bool committed = false;
    // Stage 10 chunk 10.11: the row of the place a border leaves, when the set left fits it (never a set that does not fit its place)
    MWWorldSetRow leftRow;
    bool writeLeftRow = false;
    if (request.border && request.leftWorld != MW_CLASS_WORLD_NONE &&
        DoesClassPairFitPlace(oldPrimary.cls, oldSecondary.IsSet() ? oldSecondary.cls : MWClassId(), request.leftWorld, request.leftPlane))
    {
        writeLeftRow = true;
        leftRow.world = request.leftWorld;
        leftRow.plane = request.leftPlane;
        leftRow.primary = oldPrimary.cls;
        leftRow.primaryKey = oldPrimary.key;
        if (oldSecondary.IsSet())
        {
            leftRow.secondary = oldSecondary.cls;
            leftRow.secondaryKey = oldSecondary.key;
        }
    }
    // Stage 10 chunk 10.11's fix batch (N9): the set a border's switch replaces is remembered, in this transaction, for every place (world, physical
    // plane, with a class rule) where it fits and that has no remembered set yet, so the first trip back gives the character its own pair (a character
    // saved before chunk 10.11, a production character saved in a form, has no rows: step (c) would seat the first allowed class).  An existing row is never
    // overwritten (in memory: GetWorldSetRow; in the database: INSERT IGNORE).  The astral planes need none: step (b) falls back to the world's other plane.
    // Never for Midgard or Primal Earth from a WoW or EverQuest pair (their masks), so those worlds stay empty until stood on: the first visit (step (c))
    // MW-DEV 18.27 1C-H: not for the character service's landing: nothing is left, and the set replaced is the one the reset took away
    std::vector<MWWorldSetRow> keptRows;
    if (request.border && request.servicePick == MW_SERVICE_PICK_NONE)
    {
        MWClassId const oldSecondaryClass = oldSecondary.IsSet() ? oldSecondary.cls : MWClassId();
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        {
            uint8 const plane = MAP_PLANE_PHYSICAL;
            // Lane Core classset31 step C (first-visit design 4.4): one row per setup key.  Norrath (5) is Azeroth's key (0): it is skipped, and the
            // left row is compared by its key (a border leaving Norrath writes key 0's left row)
            if (MWWorlds::SetupKey(world) != world)
                continue;
            MWWorldRule rule;
            if (!sMWClassMgr->GetWorldRule(world, plane, rule) || (writeLeftRow && MWWorlds::SetupKey(leftRow.world) == world && leftRow.plane == plane) ||
                GetWorldSetRow(world, plane) || !DoesClassPairFitPlace(oldPrimary.cls, oldSecondaryClass, world, plane))
                continue;
            MWWorldSetRow row;
            row.world = world;
            row.plane = plane;
            row.primary = oldPrimary.cls;
            row.primaryKey = oldPrimary.key;
            if (oldSecondary.IsSet())
            {
                row.secondary = oldSecondary.cls;
                row.secondaryKey = oldSecondary.key;
            }
            keptRows.push_back(row);
        }
    }
    std::vector<uint32> importedLearnedSpells;     // Stage 6 chunk 6.2: the import's gated spells, written into the learned record by transaction 2
    uint32 talentRowsParked = 0;
    SwitchPetPlan petPlan;
    std::string petRefusal;
    // Stage 10 chunk 10.11's fix batch (N7): each database wait of the switch is timed, and logged after the reload
    uint32 saveStartMS = 0;
    uint32 saveBuiltMS = 0;
    uint32 saveDoneMS = 0;
    uint32 petsPlannedMS = 0;
    uint32 trans2StartMS = 0;
    uint32 trans2DoneMS = 0;
    if (!IsBeingTeleported() && carriedReady)
    {
        CharacterDatabaseTransaction saveTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(saveTrans, lowGuid);
        saveStartMS = getMSTime();
        SaveToDB(saveTrans, false, true);
        saveBuiltMS = getMSTime();
        // Chunk 4.5: the pets are read once the pet that was out is saved (transaction 1 waited it out), and what happens to them worked out
        bool const saveCommitted = CharacterDatabase.AsyncCommitTransaction(saveTrans).m_future.get();
        saveDoneMS = getMSTime();
        bool const petsPlanned = saveCommitted && PlanSwitchPets(this, lowGuid, oldSet, newSet, petPlan, petRefusal);
        petsPlannedMS = getMSTime();
        if (petsPlanned)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            AppendSwitchRowLock(trans, lowGuid);

            // The import marks (DESIGN.md B.0): the Primary and the outgoing Secondary hold their truth in the live tables, and a class
            // activated for the first time in the new tables
            AppendClassFlags(trans, lowGuid, oldPrimary.cls.world, oldPrimary.key, MW_CHARACTER_CLASS_FLAG_NATIVE);
            if (oldSecondary.IsSet())
                AppendClassFlags(trans, lowGuid, oldSecondary.cls.world, oldSecondary.key, MW_CHARACTER_CLASS_FLAG_NATIVE);

            // The record: mw_character names the new Secondary, which gets its row (stage 3b-1: a class never held starts at the start level
            // with no experience, an imported one then takes its profile's below; the row left as it is if there) and, the first time, its mark
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CHARACTER);
            stmt->SetData(0, lowGuid);
            // Stage 2c: the last switch of a change of roles or alignment writes the new values with its classes
            stmt->SetData(1, request.landsMatrixValues ? request.role : m_mwClassSet.role);
            stmt->SetData(2, request.landsMatrixValues ? request.alignment : m_mwClassSet.alignment);
            stmt->SetData(3, request.primary.world);
            stmt->SetData(4, request.primaryKey);
            stmt->SetData(5, request.secondary.IsSet() ? request.secondary.world : uint8(MW_CLASS_WORLD_NONE));
            stmt->SetData(6, request.secondary.IsSet() ? request.secondaryKey : 0u);
            stmt->SetData(7, m_mwClassSet.activeInventory);
            stmt->SetData(8, newCharacterFlags);
            stmt->SetData(9, request.landsMatrixValues ? request.secondaryRole : m_mwClassSet.secondaryRole);
            trans->Append(stmt);
            if (request.secondary.IsSet())
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, request.secondary.world);
                stmt->SetData(2, request.secondaryKey);
                stmt->SetData(3, request.secondary.id);
                stmt->SetData(4, GetNewClassStartLevel(request.secondary));
                stmt->SetData(5, uint32(GameTime::GetGameTime().count()));
                trans->Append(stmt);
            }
            // Stage 4 (step 7 item 3): the incoming Primary's record, at its start level when it has none (left as it is when it has one).  The
            // class column's update at the end of this transaction joins on it
            if (primaryChanges)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, request.primary.world);
                stmt->SetData(2, request.primaryKey);
                stmt->SetData(3, request.primary.id);
                stmt->SetData(4, newPrimaryLevel);
                stmt->SetData(5, uint32(GameTime::GetGameTime().count()));
                trans->Append(stmt);
            }
            for (SwitchClass const& cls : entering)
                if (cls.firstTime && cls.slot != MW_CLASS_SLOT_BONUS)
                    AppendClassFlags(trans, lowGuid, cls.cls.world, cls.key, MW_CHARACTER_CLASS_FLAG_NATIVE);

            // Each leaving class parks the spells and skills it owns: a copy of the live row, taken out of the live table when no class of
            // the new set owns it.  The live rows are taken out only once every leaving class has copied its own: two leaving classes can
            // both own a row (Lay on Hands, a WoW Paladin's and an EverQuest Paladin's; a Secondary and the Bonus that leaves with it), and a
            // delete between the two copies would leave the second class without its copy.  The restore takes two parked copies of a row (a
            // spell's spec masks are joined, a skill keeps the greater value)
            std::set<uint32> deferredSpellDeletes;
            std::set<uint32> deferredSkillDeletes;
            for (SwitchClass const& cls : leaving)
            {
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SPELLS_OF_CLASS, lowGuid, cls);
                for (PlayerSpellMap::const_iterator itr = m_spells.begin(); itr != m_spells.end(); ++itr)
                {
                    if (itr->second->State == PLAYERSPELL_REMOVED || !sMWClassMgr->ClassOwnsSpell(cls.cls, itr->first))
                        continue;
                    // Stage 6 chunk 6.2 (research 11 section 3.3): a learned class spell is the character's, in the learned record; it has no live
                    // row to park and nothing of it moves (its state follows the new set at the reload)
                    if (HasLearnedClassSpell(itr->first))
                        continue;
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SPELL_FROM_LIVE);
                    stmt->SetData(0, cls.cls.world);
                    stmt->SetData(1, cls.key);
                    stmt->SetData(2, lowGuid);
                    stmt->SetData(3, itr->first);
                    trans->Append(stmt);
                    if (sMWClassMgr->GetOwnersAmong(newClasses, itr->first).empty())
                        deferredSpellDeletes.insert(itr->first);
                }

                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SKILLS_OF_CLASS, lowGuid, cls);
                for (SkillStatusMap::const_iterator itr = mSkillStatus.begin(); itr != mSkillStatus.end(); ++itr)
                {
                    if (itr->second.uState == SKILL_DELETED || !sMWClassMgr->ClassOwnsSkill(cls.cls, itr->first))
                        continue;
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SKILL_FROM_LIVE);
                    stmt->SetData(0, cls.cls.world);
                    stmt->SetData(1, cls.key);
                    stmt->SetData(2, lowGuid);
                    stmt->SetData(3, uint16(itr->first));
                    trans->Append(stmt);
                    if (sMWClassMgr->GetSkillOwnersAmong(newClasses, itr->first).empty())
                        deferredSkillDeletes.insert(itr->first);
                }
            }
            // Stage 5 (chunk 5.3, D53): talents park by class, in either slot.  Stage 6 (chunk 6.4a): by BUILD: each build that stops being live
            // parks its rows under its key (talentParks, worked out in step 3); a class whose build stays live (the Primary beside a Secondary
            // change, a kept Secondary on its own build beside a Primary change) keeps its talents live
            for (SwitchTalentBuild const& build : talentParks)
                ParkSwitchBuild(trans, lowGuid, build, m_talents, talentRowsParked);

            for (uint32 spellId : deferredSpellDeletes)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SPELL);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, spellId);
                trans->Append(stmt);
            }
            for (uint32 skillId : deferredSkillDeletes)
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SKILL);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, uint16(skillId));
                trans->Append(stmt);
            }

            if (primaryChanges)
            {
                // Stage 4 (step 4, the validity check): a row that stays live but is not valid for the new class byte would be deleted by the
                // reload's loaders (_LoadSkills marks it deleted, _LoadSpells deletes it at once).  It is taken as the outgoing Primary's: parked
                // under it (unless it parked a copy above already) and taken out of the live table, so it comes back with that class and nothing
                // is ever deleted.  Memory equals the database here (transaction 1 has just saved it)
                // Stage 5b (chunk 5b.1): the class byte the new Primary gives (its stand-in for a class of another world)
                uint8 const newClassByte = sMWClassMgr->GetClassByte(request.primary);
                SwitchClass outgoingPrimary;
                outgoingPrimary.slot = MW_CLASS_SLOT_PRIMARY;
                outgoingPrimary.cls = oldPrimary.cls;
                outgoingPrimary.key = oldPrimary.key;
                for (PlayerSpellMap::const_iterator itr = m_spells.begin(); itr != m_spells.end(); ++itr)
                {
                    if (itr->second->State == PLAYERSPELL_REMOVED || itr->second->State == PLAYERSPELL_TEMPORARY)
                        continue;
                    bool takenOut = false;
                    for (SwitchClass const& cls : leaving)
                        if (sMWClassMgr->ClassOwnsSpell(cls.cls, itr->first) && sMWClassMgr->GetOwnersAmong(newClasses, itr->first).empty())
                            takenOut = true;
                    if (takenOut || IsSpellSkillValidFor(itr->first, getRace(), newClassByte, newClasses))
                        continue;
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): spell {} is not valid for class {} and stays with Primary {} (parked under it)",
                        GetName(), lowGuid, itr->first, toName, fromName);
                    if (!sMWClassMgr->ClassOwnsSpell(outgoingPrimary.cls, itr->first))
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SPELL_FROM_LIVE);
                        stmt->SetData(0, outgoingPrimary.cls.world);
                        stmt->SetData(1, outgoingPrimary.key);
                        stmt->SetData(2, lowGuid);
                        stmt->SetData(3, itr->first);
                        trans->Append(stmt);
                    }
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SPELL);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, itr->first);
                    trans->Append(stmt);
                }
                for (SkillStatusMap::const_iterator itr = mSkillStatus.begin(); itr != mSkillStatus.end(); ++itr)
                {
                    if (itr->second.uState == SKILL_DELETED)
                        continue;
                    bool takenOut = false;
                    for (SwitchClass const& cls : leaving)
                        if (sMWClassMgr->ClassOwnsSkill(cls.cls, itr->first) && sMWClassMgr->GetSkillOwnersAmong(newClasses, itr->first).empty())
                            takenOut = true;
                    if (takenOut || GetSkillRaceClassInfoForClasses(itr->first, getRace(), newClassByte, newClasses))
                        continue;
                    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): skill {} is not valid for class {} and stays with Primary {} (parked under it)",
                        GetName(), lowGuid, itr->first, toName, fromName);
                    // A skill the outgoing Primary owns was parked by it above, even when it stays live for a class of the new set
                    if (!sMWClassMgr->ClassOwnsSkill(outgoingPrimary.cls, itr->first))
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SKILL_FROM_LIVE);
                        stmt->SetData(0, outgoingPrimary.cls.world);
                        stmt->SetData(1, outgoingPrimary.key);
                        stmt->SetData(2, lowGuid);
                        stmt->SetData(3, uint16(itr->first));
                        trans->Append(stmt);
                    }
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SKILL);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, uint16(itr->first));
                    trans->Append(stmt);
                }

                // Stage 4 (step 7 item 5): the outgoing Primary's glyphs, quest log and quest history, the whole live tables (every row is the
                // Primary's, D6, D59), its old parked rows deleted first so none can collide.  Its talents were parked by class above (chunk 5.3)
                for (PrimaryClassTable const& table : PrimaryClassTables)
                {
                    AppendClassKeyStatement(trans, table.delOfClass, lowGuid, oldPrimary.cls.world, oldPrimary.key);
                    AppendClassFromLiveStatement(trans, table.classFromLive, lowGuid, oldPrimary.cls.world, oldPrimary.key);
                    AppendGuidStatement(trans, table.deleteLive, lowGuid);
                }
            }

            // The legacy import: each profile becomes its class's parked rows and its pair's, so the restore below puts them live as it would any parked
            // class or pair.  The class's row (made above if missing) takes the profile's level and experience and the imported mark, before the class
            // column's update at the end of this transaction reads it
            for (SwitchImport& imported : imports)
            {
                if (imported.cls.IsSet())
                {
                    if (imported.rows.hasLevel)
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_CLASS_IMPORT_LEVEL);
                        stmt->SetData(0, imported.rows.level);
                        stmt->SetData(1, imported.rows.xp);
                        stmt->SetData(2, lowGuid);
                        stmt->SetData(3, imported.cls.world);
                        stmt->SetData(4, imported.key);
                        trans->Append(stmt);
                    }
                    AppendClassFlags(trans, lowGuid, imported.cls.world, imported.key, imported.rows.itemsOnly ? MW_CHARACTER_CLASS_FLAG_NATIVE : MW_CHARACTER_CLASS_FLAG_IMPORTED);
                    for (MWClassImportSpell const& row : imported.rows.spells)
                    {
                        // Stage 6 chunk 6.2 (research 11 section 3.7): a gated spell the imported class has a level row for goes into the learned
                        // record (source 3), not to a parked row; memory takes it once this transaction has committed (importedLearnedSpells)
                        if (sMWClassMgr->IsGatedSpell(row.spell) && sMWClassMgr->GetClassSpellLevel(imported.cls, row.spell) != 0)
                        {
                            stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_LEARNED_SPELL);
                            stmt->SetData(0, lowGuid);
                            stmt->SetData(1, row.spell);
                            stmt->SetData(2, uint32(GameTime::GetGameTime().count()));
                            stmt->SetData(3, uint8(MW_LEARNED_SPELL_SOURCE_PROFILE));
                            trans->Append(stmt);
                            importedLearnedSpells.push_back(row.spell);
                            ++imported.learnedSpells;
                            continue;
                        }
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SPELL);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, imported.cls.world);
                        stmt->SetData(2, imported.key);
                        stmt->SetData(3, row.spell);
                        stmt->SetData(4, row.specMask);
                        trans->Append(stmt);
                    }
                    for (MWClassImportSkill const& row : imported.rows.skills)
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SKILL);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, imported.cls.world);
                        stmt->SetData(2, imported.key);
                        stmt->SetData(3, row.skill);
                        stmt->SetData(4, row.value);
                        stmt->SetData(5, row.max);
                        trans->Append(stmt);
                    }
                }
                for (MWClassImportAction const& row : imported.rows.actions)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_ACTION);
                    uint8 index = BindSwitchCombo(stmt, 0, lowGuid, imported.pair);
                    stmt->SetData(index++, row.spec);
                    stmt->SetData(index++, row.button);
                    stmt->SetData(index++, row.action);
                    stmt->SetData(index++, row.type);
                    trans->Append(stmt);
                }
                for (MWClassImportAura const& row : imported.rows.auras)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_AURA);
                    uint8 index = BindSwitchCombo(stmt, 0, lowGuid, imported.pair);
                    stmt->SetData(index++, row.casterGuid);
                    stmt->SetData(index++, row.itemGuid);
                    stmt->SetData(index++, row.spell);
                    stmt->SetData(index++, row.effectMask);
                    stmt->SetData(index++, row.recalculateMask);
                    stmt->SetData(index++, row.stackCount);
                    for (int32 amount : row.amount)
                        stmt->SetData(index++, amount);
                    for (int32 baseAmount : row.baseAmount)
                        stmt->SetData(index++, baseAmount);
                    stmt->SetData(index++, row.maxDuration);
                    stmt->SetData(index++, row.remainTime);
                    stmt->SetData(index++, row.remainCharges);
                    trans->Append(stmt);
                }
                // Plain inserts: an item already somewhere else fails the switch rather than being in two places.  Stage 8 chunk 8.1 (D152): the worn
                // rows go into the INBOX under their pair; the reload below empties it into class sets (PlayerClassEquipment.cpp)
                for (MWClassImportItem const& row : imported.rows.items)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_INVENTORY_ITEM);
                    uint8 index = BindSwitchCombo(stmt, 0, lowGuid, imported.pair);
                    stmt->SetData(index++, row.slot);
                    stmt->SetData(index++, row.item);
                    trans->Append(stmt);
                }
            }

            // Each entering class's parked spells and skills come back, and its parked rows are emptied (MW-DEV 18.27 old profiles: also those of a class
            // brought over that was the Bonus and is the Secondary now: it is in both sets, so it does not count as entering)
            std::vector<SwitchClass> restoring = entering;
            for (SwitchImport const& imported : imports)
                if (imported.cls.IsSet() && !std::any_of(entering.begin(), entering.end(), [&](SwitchClass const& cls) { return cls.cls == imported.cls && cls.key == imported.key; }))
                {
                    SwitchClass cls;
                    cls.slot = MW_CLASS_SLOT_SECONDARY;
                    cls.cls = imported.cls;
                    cls.key = imported.key;
                    restoring.push_back(cls);
                }
            for (SwitchClass const& cls : restoring)
            {
                AppendClassStatement(trans, CHAR_INS_MW_LIVE_SPELLS_FROM_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SPELLS_OF_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_INS_MW_LIVE_SKILLS_FROM_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SKILLS_OF_CLASS, lowGuid, cls);
            }
            // Stage 6 chunk 6.5b (D221, TODO T110 a): the trained value of Defense, Unarmed and the weapon lines is the character's.  Parking stays as it
            // is (each leaving class keeps its copy, nothing is deleted or written lower); a live row of such a line, staying or put back just above, is
            // raised to the greatest value any parked row of it holds, so the new set starts from what the character has trained.  A line the reload
            // then creates for the first time starts from the same rows (Player::_LoadParkedSkillBest, SetSkill), and so does a login
            if (!sMWClassMgr->GetCharacterTrainedSkillList().empty())
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_LIVE_SKILLS_TO_PARKED_BEST);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, sMWClassMgr->GetCharacterTrainedSkillList());
                stmt->SetData(2, lowGuid);
                trans->Append(stmt);
            }
            // Stage 5 (chunk 5.3, D53): talents come back by class.  Stage 6 (chunk 6.4a): by BUILD: each build that becomes live (talentRestores)
            // has the rows of its key put back and deleted from the parked table, never the class's other builds (plain inserts: the live rows of
            // its class were parked just above or were none, so a conflict means a row is out of place, and the switch fails rather than lose
            // either copy).  Then the toggle row of each new pair, with its first state
            for (SwitchTalentBuild const& build : talentRestores)
                RestoreSwitchBuild(trans, lowGuid, build);
            for (SwitchTalentBuild const& build : newTalentBuilds)
            {
                if (!build.newPair)
                    continue;
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_BUILD);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, build.build.world);
                stmt->SetData(2, build.build.key);
                stmt->SetData(3, request.primary.world);
                stmt->SetData(4, request.primaryKey);
                stmt->SetData(5, build.firstTalentVersion);
                stmt->SetData(6, build.firstGlyphVersion);
                trans->Append(stmt);
            }

            // Stage 4 (step 7 item 8): the incoming Primary's glyphs, quest log and quest history back into the live tables, emptied just above
            // (plain inserts: a conflict means something is wrong and fails the switch), and its parked rows deleted (its talents came back by
            // class, above)
            if (primaryChanges)
            {
                for (PrimaryClassTable const& table : PrimaryClassTables)
                {
                    AppendClassKeyStatement(trans, table.liveFromClass, lowGuid, request.primary.world, request.primaryKey);
                    AppendClassKeyStatement(trans, table.delOfClass, lowGuid, request.primary.world, request.primaryKey);
                }
            }

            // Power step P7: a stock power leaving the classes' mask parks its value; one coming back has its parked value written into its
            // characters.powerN column (the reload below reads it, clamped to the new maximum) and its row deleted, as is a stale row
            for (uint8 i = 0; i < MW_STOCK_POWER_COUNT; ++i)
            {
                uint32 const bit = 1u << i;
                if ((parkingPowerMask & bit) != 0)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_MW_CHARACTER_POWER);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, i);
                    stmt->SetData(2, powerValues[i]);
                    trans->Append(stmt);
                }
                if ((restoringPowerMask & bit) != 0)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_POWER_RESTORE);
                    uint8 index = 0;
                    for (uint8 column = 0; column < MW_STOCK_POWER_COUNT; ++column)
                    {
                        stmt->SetData(index++, i);
                        stmt->SetData(index++, m_mwClassSet.parkedPowers[i]);
                    }
                    stmt->SetData(index++, lowGuid);
                    trans->Append(stmt);
                }
                if (((restoringPowerMask | droppingPowerMask) & bit) != 0)
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CHARACTER_POWER);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, i);
                    trans->Append(stmt);
                }
            }

            if (comboChanges)
            {
                // The combination's action bars
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_ACTIONS_OF_COMBO, lowGuid, oldCombo);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_ACTIONS_FROM_LIVE);
                uint8 index = 0;
                stmt->SetData(index++, oldCombo.primaryWorld);
                stmt->SetData(index++, oldCombo.primaryKey);
                stmt->SetData(index++, oldCombo.secondaryWorld);
                stmt->SetData(index++, oldCombo.secondaryKey);
                stmt->SetData(index++, lowGuid);
                trans->Append(stmt);
                AppendGuidStatement(trans, CHAR_DEL_MW_LIVE_ACTIONS, lowGuid);
                AppendComboStatement(trans, CHAR_INS_MW_LIVE_ACTIONS_FROM_COMBO, lowGuid, newCombo);
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_ACTIONS_OF_COMBO, lowGuid, newCombo);

                // Its auras, remaining time frozen while parked; the kept ones stay on, an item's come back with the item.  Stage 6 chunk 6.5 (D105):
                // the derived ones are neither parked nor restored, and a row of one parked before goes with the incoming combination's rows
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, lowGuid, oldCombo);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_AURAS_FROM_LIVE);
                index = 0;
                stmt->SetData(index++, oldCombo.primaryWorld);
                stmt->SetData(index++, oldCombo.primaryKey);
                stmt->SetData(index++, oldCombo.secondaryWorld);
                stmt->SetData(index++, oldCombo.secondaryKey);
                stmt->SetData(index++, lowGuid);
                stmt->SetData(index++, unparkedAuraList);
                trans->Append(stmt);
                // Stage 6 chunk 6.5b (D222): at a Primary change the Primary's penalties are parked with the outgoing Primary alone (the live delete
                // below takes them off: they are not on the kept list), and the incoming Primary's own come back first, whatever the Secondary (a pair's
                // row of one parked before this chunk then yields to it, or comes back with its pair: the restore keeps the live row on a duplicate)
                if (primaryChanges)
                {
                    SwitchCombo oldPrimaryAlone;
                    oldPrimaryAlone.primaryWorld = oldCombo.primaryWorld;
                    oldPrimaryAlone.primaryKey = oldCombo.primaryKey;
                    oldPrimaryAlone.secondaryWorld = MW_CLASS_WORLD_NONE;
                    oldPrimaryAlone.secondaryKey = MW_COMBO_PRIMARY_ALONE_KEY;
                    if (!primaryKeptAuraList.empty())
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_PRIMARY_AURAS_FROM_LIVE);
                        index = 0;
                        stmt->SetData(index++, oldPrimaryAlone.primaryWorld);
                        stmt->SetData(index++, oldPrimaryAlone.primaryKey);
                        stmt->SetData(index++, oldPrimaryAlone.secondaryWorld);
                        stmt->SetData(index++, oldPrimaryAlone.secondaryKey);
                        stmt->SetData(index++, lowGuid);
                        stmt->SetData(index++, primaryKeptAuraList);
                        trans->Append(stmt);
                    }
                    SwitchCombo newPrimaryAlone = oldPrimaryAlone;
                    newPrimaryAlone.primaryWorld = newCombo.primaryWorld;
                    newPrimaryAlone.primaryKey = newCombo.primaryKey;
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_AURAS_NOT_KEPT);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, keptAuraList);
                    trans->Append(stmt);
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_LIVE_AURAS_FROM_COMBO);
                    index = BindSwitchCombo(stmt, 0, lowGuid, newPrimaryAlone);
                    stmt->SetData(index++, derivedAuraList);
                    trans->Append(stmt);
                    AppendComboStatement(trans, CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, lowGuid, newPrimaryAlone);
                }
                else
                {
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_AURAS_NOT_KEPT);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, keptAuraList);
                    trans->Append(stmt);
                }
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_LIVE_AURAS_FROM_COMBO);
                index = BindSwitchCombo(stmt, 0, lowGuid, newCombo);
                stmt->SetData(index++, derivedAuraList);
                trans->Append(stmt);
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, lowGuid, newCombo);

                // Stage 8 chunk 8.1 (research 12 section 5.3): the worn items, by class.  1. Every live worn row (bag 0, slot 0 to 18; transaction 1
                // saved memory, so the rows are memory's) is parked as a kind 1 row of the class its group's choice names, and taken out of the live
                // table.  2. The new pair's chosen rows are put live and taken out of the class sets.  3. The new pair's choice rows.  A class that
                // stays has its items parked and put back within this transaction.  Plain INSERT ... SELECT and DELETE: a row already at a class's
                // group (two items for one place) fails the whole switch, nothing changed.  The light source slot is never touched (D148)
                for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
                {
                    Item* worn = m_items[g];
                    if (!worn)
                        continue;
                    uint8 ownerWorld = MW_CLASS_WORLD_NONE;
                    uint32 ownerKey = 0;
                    uint8 const choice = m_mwClassSet.equipChoice[g];
                    if (choice != MW_EQUIP_CHOICE_NONE && choice <= MAX_MW_CLASS_SLOTS && m_mwClassSet.slots[choice - 1].IsSet())
                    {
                        ownerWorld = m_mwClassSet.slots[choice - 1].cls.world;
                        ownerKey = m_mwClassSet.slots[choice - 1].key;
                    }
                    else
                    {
                        // No owner named (an item of a world with no class handler, or one worn before the class set was known): the first class of
                        // its world, else the Primary
                        ItemTemplate const* proto = worn->GetTemplate();
                        for (uint8 n = 0; n < MAX_MW_CLASS_SLOTS && ownerWorld == MW_CLASS_WORLD_NONE; ++n)
                        {
                            if (m_mwClassSet.slots[n].IsSet() && proto && m_mwClassSet.slots[n].cls.world == proto->World)
                            {
                                ownerWorld = m_mwClassSet.slots[n].cls.world;
                                ownerKey = m_mwClassSet.slots[n].key;
                            }
                        }
                        if (ownerWorld == MW_CLASS_WORLD_NONE)
                        {
                            ownerWorld = oldPrimary.cls.world;
                            ownerKey = oldPrimary.key;
                        }
                        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): item {} (entry {}) in stock slot {} has no owner by its group's choice ({}); it is parked "
                            "with class ({}, {})", GetName(), lowGuid, worn->GetGUID().GetCounter(), worn->GetEntry(), uint32(g), uint32(choice), uint32(ownerWorld), ownerKey);
                    }
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_EQUIP_FROM_LIVE);
                    stmt->SetData(0, ownerWorld);
                    stmt->SetData(1, ownerKey);
                    stmt->SetData(2, lowGuid);
                    stmt->SetData(3, g);
                    trans->Append(stmt);
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_WORN_ITEM);
                    stmt->SetData(0, lowGuid);
                    stmt->SetData(1, g);
                    trans->Append(stmt);
                    ++classItemsParked;
                    AddClassDroppedItem(parkedWornItems, ownerWorld, ownerKey, worn->GetGUID().GetCounter());
                }
                for (uint8 g = 0; g < EQUIPMENT_SLOT_END; ++g)
                {
                    uint8 const choice = newEquipChoice[g];
                    if (choice == MW_EQUIP_CHOICE_NONE)
                        continue;
                    SwitchClass const* owner = nullptr;
                    for (SwitchClass const& cls : newSet)
                        if (cls.slot == choice - 1)
                            owner = &cls;
                    if (!owner)
                        continue;
                    for (CharacterDatabaseStatements statement : { CHAR_INS_MW_LIVE_WORN_FROM_CLASS_EQUIP, CHAR_DEL_MW_CLASS_EQUIP_ROW })
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(statement);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, owner->cls.world);
                        stmt->SetData(2, owner->key);
                        stmt->SetData(3, g);
                        trans->Append(stmt);
                    }
                    ++classItemsPutLive;
                }
                AppendComboStatement(trans, CHAR_DEL_MW_EQUIP_CHOICES_OF_PAIR, lowGuid, newCombo);
                for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
                {
                    if ((newEquipGroups & (1u << g)) == 0)
                        continue;
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_EQUIP_CHOICE);
                    index = BindSwitchCombo(stmt, 0, lowGuid, newCombo);
                    stmt->SetData(index++, g);
                    stmt->SetData(index++, newEquipChoice[g]);
                    stmt->SetData(index++, uint8(MW_EQUIP_CHOICE_KEEP));    // T1330: the pair starts from the player's own choices (the select)
                    trans->Append(stmt);
                }
            }

            // Chunk 4.5 (step 7 item 11): pets leave and return with their class, for every slot (PlanSwitchPets)
            AppendSwitchPetStatements(trans, lowGuid, petPlan);

            // Stage 10 chunk 10.11 (research 15a section 3.1, 15b section 2.3): a border remembers the set left for the place left, in this transaction,
            // so a crash after it finds the old place's row (the arrival repair's step (b) then gives the old pair back exactly)
            if (writeLeftRow)
                _AppendWorldSetRow(trans, leftRow);
            for (MWWorldSetRow const& row : keptRows)
                _AppendWorldSetRow(trans, row, true);

            // Stage 4 (step 7 item 12), last: the class column, with the incoming Primary's level, experience, rest, time at level, talent reset
            // cost and time and active spec from its record (made above if missing).  This is the statement that changes the class, in the same
            // transaction as every row above, so a login never finds a class whose rows are another's (spec 2.6)
            if (primaryChanges)
            {
                // Stage 5b (chunk 5b.1): the class column takes the byte the new Primary gives, never its class id
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CHARACTER_PRIMARY_FROM_RECORD);
                stmt->SetData(0, request.primary.world);
                stmt->SetData(1, request.primaryKey);
                stmt->SetData(2, sMWClassMgr->GetClassByte(request.primary));
                stmt->SetData(3, lowGuid);
                trans->Append(stmt);
            }

            // MW-DEV 18.27 1C (M1): the service landing's extras and the pick rows' delete, in this transaction, on the switch that lands the values
            if (request.servicePick != MW_SERVICE_PICK_NONE && request.landsMatrixValues)
                _AppendServicePickLanding(trans, request.servicePick);

            trans2StartMS = getMSTime();
            committed = CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
            trans2DoneMS = getMSTime();
        }
    }

    if (!committed)
    {
        // Stage 9 chunk 9.3 (research 13 section 7.1 step 7): nothing was unloaded, so the selection of step 1 is put back (active_inventory with it, for
        // the next save: transaction 1 may have written 0)
        if (carriedSharedSelected && _ExchangeCarriedInventory(carriedSelectedBefore, true, "a class switch that did not commit, step 7"))
            SendCarriedInventories();

        // The switch did not reach the database, so the character carries on as it was, with what was ended for the change started again.  A
        // returning pet with no place (PlanSwitchPets, logged there) refuses it the same way, once transaction 1 saved the character
        if (petRefusal.empty())
            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not commit the switch of player {} ({}) from {} {} to {} (class byte {}, runes block {})", GetName(), lowGuid,
                slotName, fromName, toName, uint32(getClass()), HasRunes() ? "yes" : "no");
        NotifyClassSwitchEnded(this, oldSet, oldSet, MW_CLASS_SWITCH_NOT_COMMITTED, primaryChanges);
        LoadPet();
        SendSwitchMessage(this, petRefusal.empty() ? std::string("Your classes could not be changed right now.") : petRefusal);
        // Stage 2c: a change of roles or alignment stops with it: the values were to be written by the transaction that did not commit
        if (request.matrixChange)
        {
            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the switch for a change of roles or alignment to {} did not commit; the values stay {}", GetName(),
                lowGuid, GetMatrixValuesText(request.role, request.secondaryRole, request.alignment), GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment));
            SendSwitchMessage(this, "Your roles and alignment stay as they were.");
        }
        return;
    }
    uint32 switchCommittedMS = getMSTime();
    if (request.servicePick != MW_SERVICE_PICK_NONE && request.landsMatrixValues)
        _OnServicePickLanded(request.servicePick, request.servicePick == MW_SERVICE_PICK_LAND ? "a class switch" : "give-up (the fallback switch)",
            GetMatrixValuesText(request.role, request.secondaryRole, request.alignment));
    if (writeLeftRow)
        _SetWorldSetRow(leftRow);
    if (!keptRows.empty())
    {
        std::string keptText;
        for (MWWorldSetRow const& row : keptRows)
        {
            _SetWorldSetRow(row);
            keptText += Acore::StringFormat(" ({}, {})", uint32(row.world), uint32(row.plane));
        }
        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the set it replaces, Primary {}, Secondary {}, is remembered for the places that had none:{}",
            GetName(), lowGuid, GetSwitchClassText(oldPrimary.cls), oldSecondary.IsSet() ? GetSwitchClassText(oldSecondary.cls) : std::string("none"), keptText);
    }

    // Stage 8 chunk 8.6 (the coordinator's point 2 b): a change of roles or alignment keeps, from MEMORY, what each class leaving the set left with: its
    // worn items as transaction 2 parked them, and its container's items (the class set is still the old one here, and the reload has not run).  The
    // mail at the end of the change mails a closed class only when its rows hold every one of them, so it never acts on a read that missed a write
    if (request.matrixChange)
    {
        for (SwitchClass const& cls : leaving)
        {
            if (cls.slot >= MAX_MW_CLASS_SLOTS)
                continue;
            for (MWClassDroppedItems const& parked : parkedWornItems)
                if (parked.world == cls.cls.world && parked.key == cls.key)
                    for (uint32 item : parked.items)
                        AddClassDroppedItem(request.matrixDroppedItems, cls.cls.world, cls.key, item);
            for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
                if (Item* held = GetClassContainerItem(cls.slot, g))
                    AddClassDroppedItem(request.matrixDroppedItems, cls.cls.world, cls.key, held->GetGUID().GetCounter());
            // Stage 9 chunk 9.6 (research 13 section 7.3): and its carried inventory, which the reload unloads (step 1 selected Shared, so it is held;
            // transaction 1 saved it): the inventory of its old slot, when that inventory is loaded for this class
            uint8 const inventory = uint8(cls.slot + 1);
            uint8 inventoryWorld = 0;
            uint32 inventoryKey = 0;
            if (GetCarriedInventoryClass(inventory, inventoryWorld, inventoryKey) && inventoryWorld == cls.cls.world && inventoryKey == cls.key)
                ForEachCarriedItem(uint8(1u << inventory), [&](Item* item, uint8)
                {
                    AddClassDroppedItem(request.matrixDroppedItems, cls.cls.world, cls.key, item->GetGUID().GetCounter());
                });
        }
    }

    // Stage 6 chunk 6.2: the learned rows the import wrote are in memory from here (the reload keeps the record as memory has it)
    for (uint32 spellId : importedLearnedSpells)
    {
        auto learnedItr = m_mwLearnedSpells.find(spellId);
        if (learnedItr != m_mwLearnedSpells.end())
        {
            if (learnedItr->second.saveState == MW_LEARNED_SPELL_REMOVED)
                learnedItr->second.saveState = MW_LEARNED_SPELL_UNCHANGED;
            continue;
        }
        MWLearnedClassSpell row;
        row.learnedAt = uint32(GameTime::GetGameTime().count());
        row.source = MW_LEARNED_SPELL_SOURCE_PROFILE;
        row.saveState = MW_LEARNED_SPELL_UNCHANGED;
        m_mwLearnedSpells[spellId] = row;
    }

    // Spec section 10 risk 6: a spec change's action bar read still in flight is for the bars this switch has just replaced (Player::ActivateSpec
    // drops its result when this has changed).  Raised for every switch that committed, Secondary changes included
    ++m_mwClassSwitchSerial;

    // Stage 4 (step 5, placed after the commit so a switch that does not commit leaves everything as it was): the auras this character holds on
    // other units through its single-target list end, as a spec change ends them; an item's stays
    if (primaryChanges)
    {
        AuraList& singleCastAuras = GetSingleCastAuras();
        for (AuraList::iterator itr = singleCastAuras.begin(); itr != singleCastAuras.end();)
        {
            Aura* aura = *itr;
            if (aura->GetOwner() != this && !aura->GetCastItemGUID() && !aura->IsRemoved())
            {
                aura->Remove();
                itr = singleCastAuras.begin();
            }
            else
                ++itr;
        }
    }

    // Power step P7: memory takes the parked values transaction 2 wrote and deleted
    uint32 restoredPowerValues[MW_STOCK_POWER_COUNT] = { };
    for (uint8 i = 0; i < MW_STOCK_POWER_COUNT; ++i)
    {
        uint32 const bit = 1u << i;
        if ((parkingPowerMask & bit) != 0)
        {
            m_mwClassSet.parkedPowerMask |= bit;
            m_mwClassSet.parkedPowers[i] = powerValues[i];
        }
        else if (((restoringPowerMask | droppingPowerMask) & bit) != 0)
        {
            restoredPowerValues[i] = m_mwClassSet.parkedPowers[i];
            m_mwClassSet.parkedPowerMask &= ~bit;
            m_mwClassSet.parkedPowers[i] = 0;
        }
    }

    // 7. The database holds the new set from here on, and so does everything that asks which classes the character has (a world module's
    // load hooks run during the reload below).  Memory takes what transaction 2 wrote, so nothing is written again
    for (MWClassRecordRow& row : m_mwClassSet.records)
    {
        if ((row.world == oldPrimary.cls.world && row.key == oldPrimary.key) || (oldSecondary.IsSet() && row.world == oldSecondary.cls.world && row.key == oldSecondary.key))
            row.flags |= MW_CHARACTER_CLASS_FLAG_NATIVE;
    }
    if (request.secondary.IsSet())
    {
        bool firstTime = false;
        for (SwitchClass const& cls : entering)
            if (cls.slot == MW_CLASS_SLOT_SECONDARY)
                firstTime = cls.firstTime;
        bool known = false;
        for (MWClassRecordRow& row : m_mwClassSet.records)
        {
            if (row.world == request.secondary.world && row.key == request.secondaryKey)
            {
                row.classId = request.secondary.id;
                if (firstTime)
                    row.flags |= MW_CHARACTER_CLASS_FLAG_NATIVE;
                known = true;
            }
        }
        if (!known)
        {
            MWClassRecordRow row;
            row.world = request.secondary.world;
            row.key = request.secondaryKey;
            row.classId = request.secondary.id;
            row.level = GetNewClassStartLevel(request.secondary);
            row.xp = 0;
            row.flags = firstTime ? uint32(MW_CHARACTER_CLASS_FLAG_NATIVE) : 0u;
            m_mwClassSet.records.push_back(row);
        }
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].cls = request.secondary;
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].key = request.secondaryKey;
    }
    else
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY] = MWActiveClass();
    // Stage 4 (step 8): the incoming Primary's record row (as transaction 2 made it when missing), the slot, and its own talent hold level, which
    // the outgoing Primary's save has just written onto its own row (spec 2.5).  The class byte and the level are still the old ones until the
    // reload below (spec 2.3: _RecomputeClassSet runs again after it)
    if (primaryChanges)
    {
        bool known = false;
        for (MWClassRecordRow& row : m_mwClassSet.records)
        {
            if (row.world == request.primary.world && row.key == request.primaryKey)
            {
                row.classId = request.primary.id;
                if (newPrimaryFirstTime)
                    row.flags |= MW_CHARACTER_CLASS_FLAG_NATIVE;
                known = true;
            }
        }
        if (!known)
        {
            MWClassRecordRow row;
            row.world = request.primary.world;
            row.key = request.primaryKey;
            row.classId = request.primary.id;
            row.level = newPrimaryLevel;
            row.xp = 0;
            row.flags = newPrimaryFirstTime ? uint32(MW_CHARACTER_CLASS_FLAG_NATIVE) : 0u;
            row.talentHoldLevel = 0;
            m_mwClassSet.records.push_back(row);
        }
        m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].cls = request.primary;
        m_mwClassSet.slots[MW_CLASS_SLOT_PRIMARY].key = request.primaryKey;
        m_mwClassSet.talentHoldLevel = newPrimaryHoldLevel;
    }
    // The classes brought over: the mark, and the profile's level and experience, as transaction 2 wrote them (either slot)
    for (SwitchImport const& imported : imports)
    {
        if (!imported.cls.IsSet())
            continue;
        for (MWClassRecordRow& row : m_mwClassSet.records)
        {
            if (row.world != imported.cls.world || row.key != imported.key)
                continue;
            row.flags |= imported.rows.itemsOnly ? MW_CHARACTER_CLASS_FLAG_NATIVE : MW_CHARACTER_CLASS_FLAG_IMPORTED;
            if (imported.rows.hasLevel)
            {
                row.level = imported.rows.level;
                row.xp = imported.rows.xp;
            }
        }
    }
    m_mwClassSet.flags = newCharacterFlags;
    // Stage 8 chunk 8.1: the new pair's choices, as transaction 2 wrote them (the reload below judges each worn item by them)
    if (comboChanges)
    {
        for (uint8 g = 0; g < MW_EQUIP_GROUP_COUNT; ++g)
            m_mwClassSet.equipChoice[g] = newEquipChoice[g];
        m_mwClassSet.equipOwnChoice.fill(MW_EQUIP_CHOICE_KEEP); // T1330
        m_mwClassSet.equipChoiceStoredMask = newEquipGroups;
        m_mwClassSet.equipChoiceDirty = false;
    }
    // Stage 2c: the values transaction 2 wrote, taken with the classes (and before the reload, whose module load hooks may ask the matrix)
    if (request.landsMatrixValues)
    {
        m_mwClassSet.role = request.role;
        m_mwClassSet.secondaryRole = request.secondaryRole;
        m_mwClassSet.alignment = request.alignment;
    }
    _RecomputeClassSet();
    m_mwClassSet.dirty = false;
    // 30-M3a-core (plan B3 "switch, memory"): the new pair's Meta vector, in memory, so the reload's OnPlayerBeforeLoadActions and UpdateAllStats read it
    // (a role the switch lands counts as the reset at the tail will leave it); the speeds and OnPlayerMetaBonusChanged at the tail below
    RecomputeMetaBonus(request.border ? "a border, before its reload" : "a class switch, before its reload", true);
    if (GetClassSetPowerMask() != newPowerMask)
        LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has power mask 0x{:X} after the switch to {}, where 0x{:X} was worked out before it; stock powers were parked and given back by the latter",
            GetName(), lowGuid, GetClassSetPowerMask(), toName, newPowerMask);

    // Read back what a login would read
    uint32 const holderStartMS = getMSTime();
    std::shared_ptr<CharacterDatabaseQueryHolder> holder = CreateProfileSwapQueryHolder(GetGUID(), primaryChanges);
    CharacterDatabase.DelayQueryHolder(holder).m_future.wait();
    uint32 const holderDoneMS = getMSTime();

    // The auras that stayed are the kept ones the save really wrote, since one that cannot be saved would not survive a relog either
    std::unordered_set<uint32> keptAuraSpellIds;
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_SAVED_AURA_SPELLS);
        stmt->SetData(0, lowGuid);
        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            do
            {
                uint32 savedSpellId = result->Fetch()[0].Get<uint32>();
                if (keepableAuraSpellIds.count(savedSpellId) != 0)
                    keptAuraSpellIds.insert(savedSpellId);
            } while (result->NextRow());
        }
    }

    uint32 const aurasDoneMS = getMSTime();
    uint8 const levelBeforeReload = GetLevel();
    bool reloaded = ReloadProfileFromDB(*holder, keptAuraSpellIds);
    uint32 const reloadDoneMS = getMSTime();

    // Stage 4 (step 10 item 1): the reload took the class byte from the row; anything else means this object and the database disagree, which is
    // handled as a reload that failed (no save from now on, a disconnect, and the login loads the database's class)
    // Stage 5b (chunk 5b.1): the byte the new Primary gives (MWClassMgr::GetClassByte), and with it whether it stands in
    if (reloaded && primaryChanges && (getClass() != sMWClassMgr->GetClassByte(request.primary) || IsClassByteStandIn() != (request.primary.world != MW_WORLD_AZEROTH)))
    {
        LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has class byte {} (stand-in {}) after the reload, where the switch wrote {}", GetName(), lowGuid,
            uint32(getClass()), IsClassByteStandIn() ? "yes" : "no", uint32(sMWClassMgr->GetClassByte(request.primary)));
        _profileSwapSaveBlocked = true;
        reloaded = false;
    }
    if (!reloaded)
    {
        // This object still holds the old classes while the database holds the new.  ReloadProfileFromDB stopped it saving; a relog loads the
        // new classes
        LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not load the switch of player {} ({}) from {} {} to {}, so the player was disconnected to pick it up at login",
            GetName(), lowGuid, slotName, fromName, toName);
        GetSession()->KickPlayer("MergedWorlds class switch could not be loaded");
        return;
    }

    // Stage 9 chunk 9.3 (research 13 section 7.1 step 5, D310): the class whose inventory was selected before the switch has it selected again when it is
    // in a class slot of the new set (the slot's number may differ); otherwise Shared stays selected.  Before the class set and SMSG_MW_INVENTORY go to
    // the client (Player::SendClassSet below)
    if (carriedSharedSelected)
    {
        uint8 reselect = MW_CARRIED_INVENTORY_SHARED;
        for (uint8 i = 1; i < MW_CARRIED_INVENTORY_COUNT && reselect == MW_CARRIED_INVENTORY_SHARED; ++i)
        {
            uint8 world = 0;
            uint32 key = 0;
            if (GetCarriedInventoryClass(i, world, key) && world == carriedSelectedWorld && key == carriedSelectedKey)
                reselect = i;
        }
        if (reselect != MW_CARRIED_INVENTORY_SHARED)
            _ExchangeCarriedInventory(reselect, true, "a class switch, step 5");
        else
            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): the inventory of class ({}, {}) was selected and its class left the set; Shared stays selected",
                GetName(), lowGuid, uint32(carriedSelectedWorld), carriedSelectedKey);
    }

    if (primaryChanges)
    {
        // Stage 4 (step 10 item 2): levels, base mana, every maximum, mana regeneration and the displayed power again, now with the new class
        // byte, level and auras (spec 2.3: the run before the reload had the old byte and level)
        _RecomputeClassSet();

        // Step 10 item 3 (D34 as built): a skill whose range goes by level has the new level's maximum, as a login gives it (_LoadSkills),
        // also one the reload's spells taught after the skills were loaded (a spell's line is learned at 1/1 in the reload, at 1/level max at a
        // login).  The value is kept, also above the maximum, as the stock core keeps it when a level goes down (Player::UpdateCombatSkills
        // says so) and as a login loads it: cutting it here lost for good what a class that stays (the Secondary) had trained, since only a
        // leaving class has a parked copy to get it back from.  It cannot rise while it is at or above the maximum (Player::UpdateSkillPro).
        // Stage 6 chunk 6.5 (W7): the kept value is the TRAINED value (SkillStatusData::trained, what the rows hold); the line shows and counts the
        // lower of it and the maximum.  Then the level's own rules once more (UpdateSkillsForLevel: a line always at its maximum)
        uint32 const levelSkillMax = GetMaxSkillValueForLevel();
        for (SkillStatusMap::iterator itr = mSkillStatus.begin(); itr != mSkillStatus.end(); ++itr)
        {
            if (itr->second.uState == SKILL_DELETED)
                continue;
            SkillRaceClassInfoEntry const* rcEntry = GetSkillRaceClassInfoForClasses(itr->first);
            if (!rcEntry || GetSkillRangeType(rcEntry) != SKILL_RANGE_LEVEL)
                continue;
            uint32 const valueIndex = PLAYER_SKILL_VALUE_INDEX(itr->second.pos);
            uint32 const data = GetUInt32Value(valueIndex);
            if (SKILL_MAX(data) == levelSkillMax)
                continue;
            // Stage 6 chunk 6.5 (W7): the trained value is kept and the field shows the lower of it and the new maximum
            _SetSkillValueField(itr->second, itr->first, itr->second.trained, uint16(levelSkillMax));
            if (itr->second.uState != SKILL_NEW)
                itr->second.uState = SKILL_CHANGED;
        }
        UpdateSkillsForLevel();
        // Stage 6 chunk 6.5 (W7): Defense may now show another value than the reload's stats were worked out with (dodge, parry, block)
        UpdateDefenseBonusesMod();

        // Step 10 item 4 (D20): the health share the character had before the switch, never a refill
        SetHealth(std::max<uint32>(1, uint32(float(GetMaxHealth()) * healthShare / 100.0f)));

        // Step 10 item 5: a quest log parked for a while was saved with the item counts of its time, and the bags are the character's.  Each item
        // objective is counted again (as AddQuest does), and a quest whose counts changed is put to complete or incomplete by what it now needs
        // (CanCompleteQuest only answers for an incomplete quest, so it is asked with a copy marked incomplete).  Stage 9 chunk 9.1: the loop is
        // Player::_RecountQuestItemObjectives, unchanged
        _RecountQuestItemObjectives("");
    }
    // Stage 9 chunk 9.1 (research 13 section 7.1 step 6): a class inventory with items in it went or came in the reload, and the stored counts only
    // ever change by increments, so they are counted again on this switch too
    else if (m_mwCarriedReloadMovedItems)
        _RecountQuestItemObjectives(" (a class inventory went or came)");

    // Power step P7: what was parked and given back (the reload put a given-back value on, not above the new maximum)
    if ((parkingPowerMask | restoringPowerMask | droppingPowerMask) != 0)
    {
        std::string powerText;
        for (uint8 i = 0; i < MW_STOCK_POWER_COUNT; ++i)
        {
            uint32 const bit = 1u << i;
            if ((parkingPowerMask & bit) != 0)
                powerText += Acore::StringFormat(" power {} parked at {};", uint32(i), powerValues[i]);
            if ((restoringPowerMask & bit) != 0)
                powerText += Acore::StringFormat(" power {} given back {} (now {} of {});", uint32(i), restoredPowerValues[i], GetPower(Powers(i)), GetMaxPower(Powers(i)));
            if ((droppingPowerMask & bit) != 0)
                powerText += Acore::StringFormat(" power {} stayed in the classes' mask, so its parked value {} is dropped;", uint32(i), restoredPowerValues[i]);
        }
        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) class power mask 0x{:X} to 0x{:X}:{}", GetName(), lowGuid, oldPowerMask, newPowerMask, powerText);
    }

    // 8. The entering classes start, the world modules do their share of a login, and the client is told.  A WoW class entering the Primary
    // or (stage 5 chunk 5.2) the Secondary slot gets its start (the Azeroth handler: Player::ApplyWowClassStart)
    for (SwitchClass const& cls : entering)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
            handler->OnClassActivated(this, cls.slot, cls.cls, cls.firstTime);
    // Stage 10 chunk 10.10: a class that moved between the Primary and the Secondary slot (a swap) is in both sets, so it neither left nor entered
    // above and nothing of it was parked or put back.  Its world's handler still hears it in its NEW slot, as a class taken into that slot that is not
    // new (never first-time things): a module that keeps state by slot follows it (mod-cityofheroes' hero in use, mod-rowow's identity in use and its
    // link's text; mod-everquest's controller cache; the Azeroth handler's create buttons for a pair that came with none, D21).  The Bonus moving into
    // the Primary slot is an entering class (D134, above)
    if (bothChange)
        for (SwitchClass const& cls : newSet)
            if (cls.slot != MW_CLASS_SLOT_BONUS)
                for (SwitchClass const& old : oldSet)
                    if (old.slot != MW_CLASS_SLOT_BONUS && old.slot != cls.slot && IsSameClass(old, cls))
                        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
                        {
                            LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): {} moved from class slot {} to {} (its rows stay live; its handler hears it in its "
                                "new slot)", GetName(), lowGuid, GetSwitchClassText(cls.cls), uint32(old.slot + 1), uint32(cls.slot + 1));
                            handler->OnClassActivated(this, cls.slot, cls.cls, false);
                        }
    NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_SWITCHED, primaryChanges);

    if (primaryChanges)
    {
        // Stage 4 (step 11): the copies of the class others hold (spec 0g).  One-byte writes, as the level's own updates make them from map threads
        sCharacterCache->UpdateCharacterClass(GetGUID(), getClass());
        if (Guild* guild = GetGuild())
            guild->UpdateMemberData(this, GUILD_MEMBER_DATA_CLASS, getClass());
        for (uint8 slot = 0; slot < MAX_ARENA_SLOT; ++slot)
            if (uint32 arenaTeamId = GetArenaTeamId(slot))
                if (ArenaTeam* arenaTeam = sArenaTeamMgr->GetArenaTeamById(arenaTeamId))
                    arenaTeam->UpdateMemberClass(GetGUID(), getClass());

        // What GiveLevel does for a level change and the reload does not.  OnPlayerLevelChanged is not fired (a module would take it as a level
        // gained, mod-everquest's adventurer check): its one core consumer, the dungeon finder's locked list, is rebuilt here, and since the
        // class's quest history came with it (the list also follows rewarded quests) that is done on every Primary change, as a login does
        if (sLFGMgr->isOptionEnabled(lfg::LFG_OPTION_ENABLE_DUNGEON_FINDER | lfg::LFG_OPTION_ENABLE_RAID_BROWSER | lfg::LFG_OPTION_ENABLE_SEASONAL_BOSSES))
            sLFGMgr->InitializeLockedDungeons(this, GetGroup());
        if (GetLevel() != levelBeforeReload)
            UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_REACH_LEVEL);

        // Step 12 item 1: the player's own field changes now (class byte, level, power type, maxima, skills), before the packets that depend on
        // them (spec 8.4).  Building it does not clear the change mask, so everyone else, and this client again, get the fields with the tick's
        // own update.  The values update cache is dropped before and after: the end-of-tick update would otherwise reuse this buffer and miss
        // whatever changes after it this tick
        InvalidateValuesUpdateCache();
        UpdateData selfUpdate;
        BuildValuesUpdateBlockForPlayer(&selfUpdate, this);
        WorldPacket selfPacket;
        if (selfUpdate.BuildPacket(selfPacket))
            SendDirectMessage(&selfPacket);
        InvalidateValuesUpdateCache();

        // Step 12 item 2: the class set before the spells, as the login sends it
        SendClassSet();
    }

    FinishProfileSwap();

    SendClassSet();
    // Stage 6 (chunk 6.4a): the talent builds after the class set (to a character with a WoW class in the Secondary slot, or one that had one)
    SendClassBuilds(true);
    if (primaryChanges)
    {
        // Step 12: what the login sends for reputation (the base standings and default flags of a class-masked faction follow the class byte) and,
        // to others, that the character's cached name record (which holds its class) is stale: its group, its guild and the players in sight.
        // Never the global session list from this map thread
        GetReputationMgr().SendInitialReputations();
        GetReputationMgr().SendForceReactions();

        // Chunk 4.4: no SMSG_RESYNC_RUNES (spec section 6 asked for one).  A login sends none either: the client starts its runes ready and of
        // their base types, as the new block is.  The 3.3.5 client takes a resync as "each rune last used 10 seconds ago" (CGRuneInfo::ResyncRunes)
        // and only a spell's rune list clears that, so after a resync GetRuneCooldown never reads ready and the first rune spent shows no cooldown
        // while the server holds it for 10 seconds (seen on the rig).  Runes a Death Knight spent shortly before leaving recharge on the client
        // within 10 seconds of its return (the client's own tick, Unit_C.cpp), while the server's new block has them ready at once

        WorldPacket invalidate(SMSG_INVALIDATE_PLAYER, 8);
        invalidate << GetGUID();
        SendMessageToSet(&invalidate, false);
        if (Group* group = GetGroup())
            group->BroadcastPacket(&invalidate, false, -1, GetGUID());
        if (Guild* guild = GetGuild())
        {
            auto sendInvalidate = [&invalidate](Player* member) { member->SendDirectMessage(&invalidate); };
            guild->BroadcastWorker(sendInvalidate, this);
        }

        // T1654: the player's own client holds that record too (GetPlayerInfoByGUID, chat's class colours, and the craft window's skill line: a
        // Warlock become a Death Knight pressed Runeforging and nothing opened until the next login).  It gets the new record itself, not the
        // invalidate: that only drops the old one, and the craft window reads the record without asking for a missing one
        GetSession()->SendNameQueryOpcode(GetGUID());
    }
    // 31-B22: a lent change at the switch's tail (after FinishProfileSwap, SendClassSet, SendClassBuilds; the success path only)
    _NotifyClassLentChanges(request.border ? "a border" : "a class switch", false);
    // 30-M2a: the live copy follows the new pair; a role the switch landed resets (the state was kept through the reload)
    OnMetaLiveLayoutMaybeChanged(request.border ? "a border" : "a class switch", false);
    // 30-M3a-core (plan B3 "switch, announce"; spec 4.5): the vector again after the role reset above, then applied (the stats, the speeds and
    // OnPlayerMetaBonusChanged) when it differs from what the stats last saw, the compute before the reload included
    RecomputeMetaBonus(request.border ? "a border" : "a class switch");
    sScriptMgr->OnPlayerClassSetChanged(this);
    // MW-DEV 75a (PLAN-75a section 3 item 3): the spell owners' list for the new set, after the spell list (FinishProfileSwap) and 0x540, forced
    SendSpellOwners(true, "switch");
    // MW-DEV 18.27 1C-H (Lane Core S1): the character service's landing enters no place and rests no class: the ordinary lines
    if (request.border && request.servicePick == MW_SERVICE_PICK_NONE)
    {
        // Stage 10 chunk 10.11 (research 15b sections 2.4 and 5.2): a border says what the character enters as, and names the classes that rest (held, not
        // closed: nothing of theirs is mailed or dropped)
        std::string const placeName = MWWorlds::GetWorldName(request.placeWorld);
        if (primaryChanges)
        {
            uint8 level = GetLevel();
            if (MWClassRecordRow const* row = GetClassRecord(request.primary.world, request.primaryKey))
                level = std::max<uint8>(row->level, 1);
            SendSwitchMessage(this, Acore::StringFormat("You enter {} as |cff4CFF00{}|r, level {}{}.", placeName, GetSwitchClassText(request.primary), uint32(level),
                request.secondary.IsSet() ? Acore::StringFormat(", with |cff4CFF00{}|r as your Secondary class", GetSwitchClassText(request.secondary)) : std::string()));
        }
        else if (request.secondary.IsSet())
            SendSwitchMessage(this, Acore::StringFormat("Your Secondary class is now |cff4CFF00{}|r.", GetSwitchClassText(request.secondary)));
        std::string resting;
        uint32 restingCount = 0;
        for (SwitchClass const& cls : leaving)
        {
            if (cls.slot == MW_CLASS_SLOT_BONUS || !cls.cls.IsSet())
                continue;
            resting += (resting.empty() ? "" : " and ") + GetSwitchClassText(cls.cls);
            ++restingCount;
        }
        if (restingCount != 0)
            SendSwitchMessage(this, primaryChanges ? Acore::StringFormat("Your {} {} until you return.", resting, restingCount == 1 ? "rests" : "rest")
                : Acore::StringFormat("Your {} {} while you are in {}.", resting, restingCount == 1 ? "rests" : "rest", placeName));
    }
    else if (bothChange)
        SendSwitchMessage(this, Acore::StringFormat("Your Primary class is now |cff4CFF00{}|r, and your Secondary class {}.", GetSwitchClassText(request.primary),
            request.secondary.IsSet() ? Acore::StringFormat("|cff4CFF00{}|r", GetSwitchClassText(request.secondary)) : std::string("none")));
    else
        SendSwitchMessage(this, Acore::StringFormat("Your {} class is now |cff4CFF00{}|r.", slotName, toName));
    uint32 importSkippedItems = 0;
    for (SwitchImport const& imported : imports)
    {
        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) imported {} as {} {}: {} spells ({} of them into the learned record), {} skills, {} action buttons, {} auras, {} worn items ({} of {} rows skipped){}; "
            "its bars, auras and items are pair {}'s{}{}",
            GetName(), lowGuid, imported.rows.source, primaryChanges && imported.cls == request.primary ? "Primary" : "Secondary", GetSwitchClassText(imported.cls), uint32(imported.rows.spells.size()),
            imported.learnedSpells, uint32(imported.rows.skills.size()), uint32(imported.rows.actions.size()), uint32(imported.rows.auras.size()),
            uint32(imported.rows.items.size()), imported.skippedItems, imported.storedItems,
            imported.rows.hasLevel ? Acore::StringFormat(", level {} and {} xp", uint32(imported.rows.level), imported.rows.xp) : std::string(),
            imported.pair.ToString(), imported.pair == newCombo ? ", live now" : "", imported.rows.pairHasRows ? "; that pair had rows, so its bars and auras were left out" : "");
        importSkippedItems += imported.skippedItems;
    }
    if (!imports.empty())
        SendSwitchMessage(this, imports.size() == 1 ? "What you had stored for this class from before has been brought over." : "What you had stored for these classes from before has been brought over.");
    if (importSkippedItems != 0)
        SendSwitchMessage(this, Acore::StringFormat("{} of the stored items could not be brought over; they are safe where they are, and a game master can see why in the log.", importSkippedItems));

    // The map this character is on waits while this runs
    uint32 petsStamped = 0;
    uint32 petsParked = 0;
    uint32 petsReturned = 0;
    for (SwitchPet const& pet : petPlan.pets)
    {
        petsStamped += pet.stamp ? 1 : 0;
        petsParked += pet.parks ? 1 : 0;
        petsReturned += pet.returns ? 1 : 0;
    }
    std::string talentBuildText;
    for (SwitchTalentBuild const& build : talentParks)
        talentBuildText += Acore::StringFormat(" parked {};", build.build.ToString());
    for (SwitchTalentBuild const& build : talentRestores)
        talentBuildText += Acore::StringFormat(" live {}{};", build.build.ToString(), build.newPair ? Acore::StringFormat(" (new pair, talent version {}, glyph version {})",
            uint32(build.firstTalentVersion), uint32(build.firstGlyphVersion)) : std::string());
    for (SwitchTalentBuild const& build : newTalentBuilds)
        if (build.newPair && HasSwitchTalentBuild(oldTalentBuilds, build))
            talentBuildText += Acore::StringFormat(" kept {} (new pair, talent version {}, glyph version {});", build.build.ToString(), uint32(build.firstTalentVersion), uint32(build.firstGlyphVersion));
    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) switched {} {} to {} in {} ms ({} ms of it saving and switching in the database); {} classes parked, {} activated; "
        "{} talent rows parked (talent builds:{}); pets: {} rows, {} stamped, {} parked, {} returned{}{}",
        GetName(), lowGuid, slotName, fromName, toName, getMSTimeDiff(switchStartMS, getMSTime()), getMSTimeDiff(switchStartMS, switchCommittedMS), uint32(leaving.size()), uint32(entering.size()),
        talentRowsParked, talentBuildText.empty() ? std::string(" none moved") : talentBuildText,
        uint32(petPlan.pets.size()), petsStamped, petsParked, petsReturned,
        comboChanges ? Acore::StringFormat(", combination {} to {} ({} worn items parked with their classes, {} groups taken from the new pair's class sets)", oldCombo.ToString(), newCombo.ToString(), classItemsParked,
            classItemsPutLive) : std::string(),
        primaryChanges ? Acore::StringFormat("; class byte {}{}, runes block {}, level {} to {}", uint32(getClass()), IsClassByteStandIn() ? " (a stand-in)" : "",
            HasRunes() ? "yes" : "no", uint32(levelBeforeReload), uint32(GetLevel())) : std::string());
    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) switch's waits{}: flush {} ms, reads {} ms, save built {} ms, transaction 1 {} ms, pets "
        "planned {} ms, transaction 2 built {} ms and committed {} ms, reload's queries {} ms, saved auras {} ms, reload {} ms, after it {} ms", GetName(), lowGuid,
        request.border ? " (a border's)" : "", getMSTimeDiff(switchStartMS, flushDoneMS), getMSTimeDiff(flushDoneMS, saveStartMS), getMSTimeDiff(saveStartMS, saveBuiltMS),
        getMSTimeDiff(saveBuiltMS, saveDoneMS), getMSTimeDiff(saveDoneMS, petsPlannedMS), getMSTimeDiff(petsPlannedMS, trans2StartMS), getMSTimeDiff(trans2StartMS, trans2DoneMS),
        getMSTimeDiff(holderStartMS, holderDoneMS), getMSTimeDiff(holderDoneMS, aurasDoneMS), getMSTimeDiff(aurasDoneMS, reloadDoneMS), getMSTimeDiff(reloadDoneMS, getMSTime()));

    // MW-DEV T318 a: the seated classes changed, so a world-class trainer in view may show or hide its trainer flag for this player now
    RefreshVisibleTrainerFlags();

    // Stage 2c: a change of roles or alignment: the values this switch landed, or the second switch it needs
    if (request.landsMatrixValues)
    {
        LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}): {} landed with this switch (a change of roles or alignment); dormant classes now: {}", GetName(),
            lowGuid, GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment), GetDormantClassesText(this));
        SendSwitchMessage(this, Acore::StringFormat("Your roles are now {} and {}, and your alignment {}.", GetMatrixRoleText(m_mwClassSet.role),
            GetMatrixRoleText(m_mwClassSet.secondaryRole), GetMatrixAlignmentText(m_mwClassSet.alignment)));
        // Stage 8 chunk 8.6: the change is final now; every class it closed has its set as rows (this switch's transaction 2 parked what it wore, and
        // waited), and those sets are mailed
        _MailClosedClassEquipment(request.matrixDroppedItems);
    }
    else if (request.primaryFallbackFollows)
        _ContinueClassMatrixChange(request);
}

// Stage 4 (chunk 4.2, spec section 4, step 11): a WoW class entering the Primary slot, after the switch's reload (the class byte is the class's).
// Called by the Azeroth handler's OnClassActivated on the player's map thread; the reload is over, so these are ordinary in-world item and spell
// operations.  The first time (no mark, no parked row, no combination row): the class's start outfit, as Player::Create gives it from
// CharStartOutfit.dbc and playercreateinfo_item (each item equipped if it can be, else put in the bags, else mailed, never dropped; no voucher,
// money or hearthstone: D25), and its playercreateinfo_cast_spell spells, triggered (D24).  Whenever the new combination came with no action
// button at all (a pair never played): the class's playercreateinfo_action buttons (D21)
// Stage 4 (chunk 4.2) for the Primary; stage 5 (chunk 5.2; the owner, 2026-12-02: a WoW Secondary taken for the first time gets its start outfit)
// for the Secondary, with the same code: the class is the slot's (for the Primary, the class byte's), every lookup is by (native race, that class).
// firstTime is the class's first time under the class system in any slot (MWClassRecordState::IsNew: no record and nothing parked), so a class
// gets its outfit once, in the slot it first enters: one first taken as Secondary gets none when it later becomes Primary, and one that was a
// Primary gets none as Secondary.  The create buttons go to a combination that came with no action button at all (D21), whichever slot changed
void Player::ApplyWowClassStart(MWClassId cls, uint8 slot, bool firstTime)
{
    char const* slotName = slot == MW_CLASS_SLOT_PRIMARY ? "Primary" : "Secondary";
    bool const valid = cls.world == MW_WORLD_AZEROTH && cls.id > 0 && (slot == MW_CLASS_SLOT_PRIMARY
        ? cls.id == getClass()
        : (slot == MW_CLASS_SLOT_SECONDARY && GetSecondaryClass().IsSet() && GetSecondaryClass().cls == cls));
    if (!valid)
    {
        LOG_ERROR("entities.player", "Player::ApplyWowClassStart: player {} ({}) is class {} and does not have ({}, {}) as its {}; nothing is given", GetName(), GetGUID().GetCounter(),
            uint32(getClass()), uint32(cls.world), uint32(cls.id), slotName);
        return;
    }
    uint8 const classId = uint8(cls.id);
    PlayerInfo const* info = sObjectMgr->GetPlayerInfo(getRace(true), classId);
    if (!info)
    {
        LOG_ERROR("entities.player", "Player::ApplyWowClassStart: no playercreateinfo for race {} class {} (player {}); nothing is given", uint32(getRace(true)),
            uint32(classId), GetName());
        return;
    }

    if (firstTime)
    {
        // The outfit, as Player::Create lists it (food and drink counts as there)
        std::vector<std::pair<uint32, uint32>> outfit;
        if (CharStartOutfitEntry const* outfitEntry = GetCharStartOutfitEntry(getRace(true), classId, GetNativeGender()))
        {
            for (int32 j = 0; j < MAX_OUTFIT_ITEMS; ++j)
            {
                if (outfitEntry->ItemId[j] <= 0)
                    continue;
                uint32 itemId = uint32(outfitEntry->ItemId[j]);
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
                if (!proto)
                    continue;
                uint32 count = proto->BuyCount;
                if (proto->Class == ITEM_CLASS_CONSUMABLE && proto->SubClass == ITEM_SUBCLASS_FOOD)
                {
                    switch (proto->Spells[0].SpellCategory)
                    {
                        case SPELL_CATEGORY_FOOD:
                            count = 4;
                            break;
                        case SPELL_CATEGORY_DRINK:
                            count = 2;
                            break;
                    }
                    if (proto->GetMaxStackSize() < count)
                        count = proto->GetMaxStackSize();
                }
                outfit.emplace_back(itemId, std::max<uint32>(count, 1));
            }
        }
        for (PlayerCreateInfoItem const& createItem : info->item)
            if (sObjectMgr->GetItemTemplate(createItem.item_id))
                outfit.emplace_back(createItem.item_id, std::max<uint32>(createItem.item_amount, 1));

        auto equipNew = [this](uint32 itemId, uint32& left)
        {
            while (left > 0)
            {
                uint16 dest;
                InventoryResult const equipResult = CanEquipNewItem(NULL_SLOT, dest, itemId, false);
                _ClearClassRefusalText();               // R8a-2 review: the answer is not sent, so no kept class refusal text outlives it
                if (equipResult != EQUIP_ERR_OK)
                    return;
                EquipNewItem(dest, itemId, true);
                AutoUnequipOffhandIfNeed();
                --left;
            }
        };

        // Stage 8 chunk 8.1 (research 12 section 5.3): a wearable start item is the class's own.  One that cannot be equipped (another class is the
        // chosen one in its group) goes into the class's container at a group it fits where the class is not the chosen one, while that place is
        // free; the bags and the mail come after.  Created there as a new item, so the next save writes its kind 1 row.
        // MW-DEV T919: a start stack keeps its amount.  Only the Ammunition place (group 21, no stock slot: its stack is topped up and used up in place,
        // _TopUpClassContainerStack, ConsumeClassContainerItemInEffect) holds a stack, so it takes as much of it as one item holds; a place of a stock
        // group (or Face, Arms) holds one, as a stock equipment slot does, so a stackable item with more than one left skips it and the whole stack
        // goes to the bags.  A non-stackable item, or a stackable one with one left, is placed as before (one per free place)
        uint32 inContainer = 0;
        auto intoClassContainer = [this, slot, &inContainer](uint32 itemId, uint32& left)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
            if (!proto || !IsItemJudgedByClass(proto) || CanClassWearItem(slot, proto, true) != EQUIP_ERR_OK)
                return;
            uint32 const maxStack = std::max<uint32>(proto->GetMaxStackSize(), 1);
            uint32 const fitting = GetAutoPlaceGroupMaskOfItem(proto) & GetClassEquipmentGroupMask(slot);    // T1174-C (M1): never the Instrument place
            for (uint8 group = 0; group < MW_EQUIP_GROUP_COUNT && left > 0; ++group)
            {
                if ((fitting & (1u << group)) == 0 || GetClassContainerItem(slot, group) || GetEquipmentChoice(group) == slot + 1)
                    continue;
                uint32 count = 1;
                if (maxStack > 1)
                {
                    if (group == MW_EQUIP_GROUP_AMMO)
                        count = std::min(left, maxStack);
                    else if (left > 1)
                        continue;                       // a stack is not split over places that hold one: the bags take it whole
                }
                Item* item = Item::CreateItem(itemId, count, this);
                if (!item)
                    return;
                count = item->GetCount();               // CreateItem cuts to the item's maximum stack (count is already at most that)
                _StoreInClassContainer(slot, group, item, true);
                if (GetClassContainerItem(slot, group) != item)
                {
                    LOG_ERROR("entities.player", "Player::ApplyWowClassStart: could not put start item {} (x{}) into the class container of player {} ({}); it goes to the bags",
                        itemId, count, GetName(), GetGUID().GetCounter());
                    delete item;
                    return;
                }
                inContainer += count;
                left -= count;
            }
        };

        // Equipped first, all of it, then a second pass equips what needed another item on first (an off-hand after the main hand), else the
        // class's container (stage 8), else the bags take it, else the mail
        uint32 equipped = 0;
        uint32 stored = 0;
        std::vector<std::pair<uint32, uint32>> leftOver;
        for (std::pair<uint32, uint32> const& entry : outfit)
        {
            uint32 left = entry.second;
            equipNew(entry.first, left);
            equipped += entry.second - left;
            if (left > 0)
                leftOver.emplace_back(entry.first, left);
        }
        std::vector<std::pair<uint32, uint32>> toMail;
        std::vector<uint32> storedAmmo;                 // T1015: the ammunition this start put in the bags, in the order it was stored
        for (std::pair<uint32, uint32> const& entry : leftOver)
        {
            uint32 left = entry.second;
            equipNew(entry.first, left);
            equipped += entry.second - left;
            if (left > 0)
                intoClassContainer(entry.first, left);
            if (left > 0)
            {
                ItemPosCountVec dest;
                if (CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry.first, left) == EQUIP_ERR_OK && StoreNewItem(dest, entry.first, true))
                {
                    stored += left;
                    left = 0;
                    if (ItemTemplate const* storedProto = sObjectMgr->GetItemTemplate(entry.first))
                        if (storedProto->InventoryType == INVTYPE_AMMO)
                            storedAmmo.push_back(entry.first);
                }
            }
            // MW-DEV T919: one mailed item per maximum stack (Item::CreateItem cuts a larger count to one stack, and the rest was lost)
            if (left > 0)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry.first);
                uint32 const maxStack = proto ? std::max<uint32>(proto->GetMaxStackSize(), 1) : left;
                while (left > 0)
                {
                    uint32 const part = std::min(left, maxStack);
                    toMail.emplace_back(entry.first, part);
                    left -= part;
                }
            }
        }

        uint32 mailed = 0;
        if (!toMail.empty())
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            std::size_t next = 0;
            while (next < toMail.size())
            {
                MailDraft draft("Your class's starting equipment", "Your bags were too full for some of the equipment your new class starts with, so it was sent here.");
                for (uint8 i = 0; next < toMail.size() && i < MAX_MAIL_ITEMS; ++next, ++i)
                {
                    if (Item* item = Item::CreateItem(toMail[next].first, toMail[next].second, this))
                    {
                        item->SaveToDB(trans);
                        draft.AddItem(item);
                        mailed += toMail[next].second;
                    }
                    else
                        LOG_ERROR("entities.player", "Player::ApplyWowClassStart: could not create start item {} (x{}) for player {} ({})", toMail[next].first,
                            toMail[next].second, GetName(), GetGUID().GetCounter());
                }
                draft.SendMailTo(trans, MailReceiver(this), MailSender(this, MAIL_STATIONERY_GM), MAIL_CHECK_MASK_COPIED, 0, MW_KEPT_MAIL_LIFE_DAYS); // MergedWorlds T1369: ten years
            }
            CharacterDatabase.CommitTransaction(trans);
        }

        // MW-DEV T919 (T1015, the Integrator's option b): the start selects its ammunition, as stock Player::Create's second pass does (Player.cpp:
        // 788-791: each start item that CanUseAmmo accepts is set in turn, so the last one stored wins), but only when none is selected: an existing
        // PLAYER_AMMO_ID is never replaced.  Only from what this start put in the bags (not the container, not the mail), Primary or Secondary
        // alike.  CanUseAmmo is asked first so a refusal is a debug line, not SetAmmo's equip error packet.  Here the class is seated and the
        // reload done (_PerformClassSwitch step 8), so SetAmmo's field write and _ApplyAmmoBonuses (ranged damage) work on the new stats
        // T1020 (review SHOULD): a stale selection (ammunition the player holds none of: sold, destroyed or used up; stock clears the field only
        // when a shot finds none, Spell.cpp) counts as none, so a new hunter is not left with an empty quiver selected.  Ammunition the player
        // holds is never replaced.  HasItemCount without the bank: what a shot could use
        uint32 const currentAmmo = GetUInt32Value(PLAYER_AMMO_ID);
        bool const ammoSelected = currentAmmo != 0 && HasItemCount(currentAmmo, 1);
        if (currentAmmo != 0 && !ammoSelected && !storedAmmo.empty())
            LOG_DEBUG("server.mwclass", "Player::ApplyWowClassStart: player {} ({}): selected ammunition {} is held by none of its items: treated as none",
                GetName(), GetGUID().GetCounter(), currentAmmo);
        uint32 ammoToSelect = 0;
        if (!storedAmmo.empty() && !ammoSelected)
        {
            for (uint32 ammoId : storedAmmo)
            {
                InventoryResult const ammoResult = CanUseAmmo(ammoId);
                if (ammoResult == EQUIP_ERR_OK)
                    ammoToSelect = ammoId;
                else
                    LOG_DEBUG("server.mwclass", "Player::ApplyWowClassStart: player {} ({}): start ammunition {} not selected (CanUseAmmo {})", GetName(),
                        GetGUID().GetCounter(), ammoId, uint32(ammoResult));
            }
            if (ammoToSelect)
            {
                SetAmmo(ammoToSelect);
                LOG_INFO("server.mwclass", "Player::ApplyWowClassStart: player {} ({}): start ammunition {} selected as its {} (PLAYER_AMMO_ID now {})", GetName(),
                    GetGUID().GetCounter(), ammoToSelect, slotName, GetUInt32Value(PLAYER_AMMO_ID));
            }
        }
        else if (!storedAmmo.empty())
            LOG_DEBUG("server.mwclass", "Player::ApplyWowClassStart: player {} ({}): ammunition {} already selected; the start's is not", GetName(),
                GetGUID().GetCounter(), GetUInt32Value(PLAYER_AMMO_ID));

        // The spells a character of the class is created with cast on it (a Warrior's Battle Stance)
        for (uint32 spellId : info->castSpells)
            CastSpell(this, spellId, true);

        LOG_INFO("server.mwclass", "Player::ApplyWowClassStart: player {} ({}) took on class {} for the first time, as its {}: start outfit of {} items ({} equipped, {} in its class container, {} in the bags, {} mailed), {} create spells cast",
            GetName(), GetGUID().GetCounter(), uint32(classId), slotName, uint32(outfit.size()), equipped, inContainer, stored, mailed, uint32(info->castSpells.size()));
    }

    bool hasButton = false;
    for (ActionButtonList::const_iterator itr = m_actionButtons.begin(); itr != m_actionButtons.end(); ++itr)
        if (itr->second.uState != ACTIONBUTTON_DELETED)
            hasButton = true;
    if (!hasButton)
    {
        uint32 added = 0;
        for (PlayerCreateInfoAction const& action : info->action)
            if (addActionButton(action.button, action.action, action.type))
                ++added;
        LOG_INFO("server.mwclass", "Player::ApplyWowClassStart: player {} ({}) had no action button for this class combination and got class {}'s {} create buttons ({} listed; it entered as the {})",
            GetName(), GetGUID().GetCounter(), uint32(classId), added, uint32(info->action.size()), slotName);
    }
}

// =====================================================================================================================================================
// MergedWorlds class system, stage 10 chunk 10.11: the border (MWDevNotes research 15a sections 1.3, 2.3 to 2.5 and 3.1, as research 15b sections 2.1 to
// 2.5 amend them; research 18's combined plan row 15).  A place is a world and a plane (MapWorlds::GetWorldOfMap, GetPlaneOfMap); its class rule is
// mw_world_rule (MWClassMgr::CanClassBeInSlotAt).  A far teleport to a map whose place the Primary and the Secondary do not fit is a border: the set
// changes in ONE switch of the engine (a request flagged border: no cast, both slots) on the old map, before the transfer, and the arrival meets a set
// that fits (the game forms' arrival hooks put the form on as before).  The pieces, and the thread each runs on:
//   - ResolveBorderSet and its helpers: memory only (the class set, the records, the remembered sets, the registry, a world handler's
//     CanSeatClassOnMap and GetFirstClassFor), const.  Whatever thread runs the player: its map thread, or the world
//     thread while the maps are idle (a command, the queue managers through GetLevelForMap).
//   - _PrepareBorderDeparture: inside Player::TeleportTo, on the thread that called it.  The first pass refuses (the character stays: no Primary can be
//     seated, or a queue the switch cannot leave from a map thread) or puts the teleport on the stock delayed path, so the switch never runs inside a
//     spell, a command or Unit::Update; a teleport that can neither wait nor be refused crosses with the set as it is.
//   - _CrossBorder: the delayed teleport's re-entry at the end of Player::Update (m_mwTeleportReentry), on the old map's thread, after the form's leave
//     and before the character leaves the map.  The switch is the engine's own (_PerformClassSwitch: its save, its transaction 2 with the remembered set
//     of the place left, its reload).  Whatever happens, the transfer goes on: a switch refused or not committed crosses with the set as it is.
//   - _UpdateBorderArrival: the arrival repair, in Player::Update on the new map's thread, at the first updates after any arrival (a login included:
//     a crash between the switch's commit and the transfer's save relogs on the old map with the new set, and is repaired there).  While the set does
//     not fit, it asks the engine for a border switch every 5 seconds once the character can switch (alive, out of combat ...); after its switch the
//     map's form goes on.  Nothing is written while the set does not fit its place.
// =====================================================================================================================================================

void Player::_LoadClassWorldSets(PreparedQueryResult result)
{
    m_mwClassSet.worldSets.clear();
    if (!result)
        return;
    std::vector<MWWorldSetRow> foldedRows;
    do
    {
        Field* fields = result->Fetch();
        MWWorldSetRow row;
        row.world = fields[0].Get<uint8>();
        row.plane = fields[1].Get<uint8>();
        row.primaryKey = fields[3].Get<uint32>();
        row.primary = MWClassId(fields[2].Get<uint8>(), uint16(row.primaryKey));
        uint8 const secondaryWorld = fields[4].Get<uint8>();
        if (secondaryWorld != MW_CLASS_WORLD_NONE)
        {
            row.secondaryKey = fields[5].Get<uint32>();
            row.secondary = MWClassId(secondaryWorld, uint16(row.secondaryKey));
        }
        // A row naming a class the registry does not know stays in the table, unread (nothing could be seated from it)
        if (!sMWClassMgr->GetClassInfo(row.primary) || (row.secondary.IsSet() && !sMWClassMgr->GetClassInfo(row.secondary)))
        {
            LOG_INFO("server.mwclass", "Player::_LoadClassWorldSets: player {} ({}): the remembered set of place ({}, {}) names a class the registry does not know; it is not used",
                GetName(), GetGUID().GetCounter(), uint32(row.world), uint32(row.plane));
            continue;
        }
        // Lane Core classset31 step C (first-visit design 4.4, O-291): Azeroth and Norrath keep one setup, under key 0 (MWWorlds::SetupKey).  A
        // Norrath row (5, p) is kept aside and folded below, so the result does not depend on the order the rows come in
        if (MWWorlds::SetupKey(row.world) != row.world)
        {
            foldedRows.push_back(row);
            continue;
        }
        m_mwClassSet.worldSets.push_back(row);
    } while (result->NextRow());

    // A (5, p) row (written before step C; dev data only, nothing live, no migration) is used as (0, p) only when the character has no (0, p) row;
    // otherwise it is ignored (it stays in the table, unread, and the key's own row wins).  The next write of the key writes (0, p)
    for (MWWorldSetRow row : foldedRows)
    {
        uint8 const rawWorld = row.world;
        row.world = MWWorlds::SetupKey(rawWorld);
        if (GetWorldSetRow(row.world, row.plane))
        {
            LOG_INFO("server.mwclass", "Player::_LoadClassWorldSets: player {} ({}): the remembered set of place ({}, {}) is ignored: setup key {} has its own row",
                GetName(), GetGUID().GetCounter(), uint32(rawWorld), uint32(row.plane), uint32(row.world));
            continue;
        }
        LOG_INFO("server.mwclass", "Player::_LoadClassWorldSets: player {} ({}): the remembered set of place ({}, {}) is used as setup key ({}, {})",
            GetName(), GetGUID().GetCounter(), uint32(rawWorld), uint32(row.plane), uint32(row.world), uint32(row.plane));
        m_mwClassSet.worldSets.push_back(row);
    }
}

// Lane Core classset31 step C (first-visit design 4.4): every reader and writer of the remembered sets goes by the setup key (MWWorlds::SetupKey):
// world 5 is read and written as world 0, so Azeroth and Norrath share one setup.  Memory only ever holds key worlds
MWWorldSetRow const* Player::GetWorldSetRow(uint8 world, uint8 plane) const
{
    uint8 const key = MWWorlds::SetupKey(world);
    for (MWWorldSetRow const& row : m_mwClassSet.worldSets)
        if (row.world == key && row.plane == plane)
            return &row;
    return nullptr;
}

void Player::_SetWorldSetRow(MWWorldSetRow const& row)
{
    MWWorldSetRow keyed = row;
    keyed.world = MWWorlds::SetupKey(row.world);
    for (MWWorldSetRow& kept : m_mwClassSet.worldSets)
    {
        if (kept.world == keyed.world && kept.plane == keyed.plane)
        {
            kept = keyed;
            return;
        }
    }
    m_mwClassSet.worldSets.push_back(keyed);
}

void Player::_AppendWorldSetRow(CharacterDatabaseTransaction trans, MWWorldSetRow const& row, bool keepExisting) const
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(keepExisting ? CHAR_INS_MW_CHARACTER_WORLD_SET_KEEP : CHAR_REP_MW_CHARACTER_WORLD_SET);
    stmt->SetData(0, GetGUID().GetCounter());
    stmt->SetData(1, MWWorlds::SetupKey(row.world));    // Step C: the setup key (world 5 is written as 0)
    stmt->SetData(2, row.plane);
    stmt->SetData(3, row.primary.world);
    stmt->SetData(4, row.primaryKey);
    stmt->SetData(5, row.secondary.IsSet() ? row.secondary.world : uint8(MW_CLASS_WORLD_NONE));
    stmt->SetData(6, row.secondary.IsSet() ? row.secondaryKey : 0u);
    stmt->SetData(7, uint32(GameTime::GetGameTime().count()));
    trans->Append(stmt);
}

bool Player::DoesClassPairFitPlace(MWClassId primary, MWClassId secondary, uint8 world, uint8 plane)
{
    return sMWClassMgr->CanClassBeInSlotAt(primary, MW_CLASS_SLOT_PRIMARY, world, plane) &&
        (!secondary.IsSet() || sMWClassMgr->CanClassBeInSlotAt(secondary, MW_CLASS_SLOT_SECONDARY, world, plane));
}

bool Player::DoesClassSetFitPlace(uint8 world, uint8 plane) const
{
    if (!m_mwClassSet.loaded)
        return true;
    MWActiveClass const& secondary = GetSecondaryClass();
    return DoesClassPairFitPlace(GetPrimaryClass().cls, secondary.IsSet() ? secondary.cls : MWClassId(), world, plane);
}

void Player::_GetSwitchPlace(MWClassSwitchRequest const& request, uint8& world, uint8& plane) const
{
    if (request.placeWorld != MW_CLASS_WORLD_NONE)
    {
        world = request.placeWorld;
        plane = request.placePlane;
        return;
    }
    uint32 const mapId = GetMapId();
    world = MapWorlds::GetWorldOfMap(mapId);
    plane = MapWorlds::GetPlaneOfMap(mapId);
}

// Research 15a section 1.3's "can be seated", in memory: offered, the place's rule for the slot, the class matrix when it is in force (D42), the engine's
// own tests of a Primary (_CheckPrimaryClassCandidate) or of a Secondary beside other (_CheckSecondaryClassRequest, judged at this place).  Not asked here: a waiting import (a blocking read: the border's builder asks it) and the world
// handlers' CanSwitch (they take the player's busy states: the switch asks them, and a refusal crosses the border with the set as it is)
bool Player::_CanSeatClassAt(MWClassId cls, uint8 slot, uint8 world, uint8 plane, MWClassId other) const
{
    if (!cls.IsSet() || !sMWClassMgr->GetClassInfo(cls) || !sMWClassMgr->IsClassOffered(cls))
        return false;
    if (!sMWClassMgr->CanClassBeInSlotAt(cls, slot, world, plane))
        return false;
    if (HasClassMatrixAttributes() && GetClassClosedReasons(cls) != 0)
        return false;
    std::string reason;
    if (slot == MW_CLASS_SLOT_PRIMARY)
        return _CheckPrimaryClassCandidate(cls, reason);
    MWClassSwitchRequest request;
    request.primary = other;
    request.primaryKey = other.id;
    request.secondary = cls;
    request.secondaryKey = cls.id;
    request.placeWorld = world;
    request.placePlane = plane;
    return _CheckSecondaryClassRequest(request, reason);
}

// Research 15b's Fill(D, p): the remembered Secondary of the place when it is set, is not p, fits the place and can be seated beside p; else none
MWClassId Player::_FillBorderSecondary(uint8 world, uint8 plane, MWClassId primary) const
{
    MWWorldSetRow const* row = GetWorldSetRow(world, plane);
    if (row && row->secondary.IsSet() && row->secondary != primary && _CanSeatClassAt(row->secondary, MW_CLASS_SLOT_SECONDARY, world, plane, primary))
        return row->secondary;
    return MWClassId();
}

// Step (c)'s Primary.  Lane Core classset31 step C (first-visit design 4.1, Nathan DIRECTION.md:3016 and D9 = A, 2026-12-15): the first ALLOWED
// Primary of the place, in the class selector's order.  Allowed (usable): not the current Primary, not skipped, _CanSeatClassAt (offered, the place's
// Primary mask, the matrix, the engine's candidate tests), then the world handler's CanSeatClassOnMap for the destination map (last).  First:
//   1. D9: a class picked on the creation screen (a record flagged MW_CHARACTER_CLASS_FLAG_CREATE_PICK), when allowed; several (not made by
//      creation today: one held class per world): the first of them in list order;
//   2. else the world handlers' GetFirstClassFor (Integrator ruling 2026-12-15, step C amendment: mod-rowow's Live-era player lands on their own
//      deepest RO character, not a new Novice), by world id over the place's Primary mask (a place with no rule: its own world), when allowed; a
//      refused or unset answer falls through;
//   3. else mw_class.list_order (0 after the others; ties keep the registry's order, GetClassIds).
// No longer asked (step C): the held records by level.  The seat takes the class's record as it is, else a new one at GetNewClassStartLevel (1 for every class whose world owns its progress): no level is
// ever lowered
MWClassId Player::_FindFirstAllowedPrimary(uint8 world, uint8 plane, uint32 mapId, std::vector<MWClassId> const* skipped, MWClassId* seatRefused) const
{
    MWClassId const current = GetPrimaryClass().cls;
    auto usable = [&](MWClassId cls)
    {
        if (!cls.IsSet() || cls == current)
            return false;
        if (skipped && std::find(skipped->begin(), skipped->end(), cls) != skipped->end())
            return false;
        if (!_CanSeatClassAt(cls, MW_CLASS_SLOT_PRIMARY, world, plane, MWClassId()))
            return false;
        // Stage 10 chunk 10.12's fix batch (review M2, S3): the world handler's word on the destination map, last (the cheaper tests first)
        if (!_CanSeatPrimaryOnMap(cls, mapId))
        {
            if (seatRefused && !seatRefused->IsSet())
                *seatRefused = cls;
            return false;
        }
        return true;
    };
    auto orderOf = [](MWClassId cls)
    {
        MWClassInfo const* info = sMWClassMgr->GetClassInfo(cls);
        return (info && info->ListOrder != 0) ? uint32(info->ListOrder) : 0x10000u;
    };

    // 1. D9: the creation pick (the place's mask decides which world's; usable() asks it)
    MWClassId picked;
    uint32 pickedOrder = 0;
    for (MWClassRecordRow const& row : m_mwClassSet.records)
    {
        if ((row.flags & MW_CHARACTER_CLASS_FLAG_CREATE_PICK) == 0)
            continue;
        MWClassId const cls(row.world, uint16(row.key));
        uint32 const order = orderOf(cls);
        if ((!picked.IsSet() || order < pickedOrder) && usable(cls))
        {
            picked = cls;
            pickedOrder = order;
        }
    }
    if (picked.IsSet())
        return picked;

    // 2. The world handlers' own class for the character, called as before step C (round/30's _FindFirstBorderPrimary): each world the place's
    // Primary mask holds (no rule: the place's own world), the answer taken only when it is of that world and usable()
    MWWorldRule rule;
    bool const hasRule = sMWClassMgr->GetWorldRule(world, plane, rule);
    for (uint8 classWorld = 0; classWorld < 32; ++classWorld)
    {
        if (hasRule ? (rule.PrimaryWorldMask & (1u << classWorld)) == 0 : classWorld != world)
            continue;
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(classWorld))
        {
            MWClassId const cls = handler->GetFirstClassFor(this);
            if (cls.world == classWorld && usable(cls))
                return cls;
        }
    }

    // 3. The list's order
    MWClassId listed;
    uint32 listedOrder = 0;
    for (MWClassId const& cls : sMWClassMgr->GetClassIds())
    {
        uint32 const order = orderOf(cls);
        if ((!listed.IsSet() || order < listedOrder) && usable(cls))
        {
            listed = cls;
            listedOrder = order;
        }
    }
    return listed;
}

// Stage 10 chunk 10.12's fix batch (review M2, S3).  Memory only (the handlers' answers are)
bool Player::_CanSeatPrimaryOnMap(MWClassId cls, uint32 mapId, std::string* reason) const
{
    MWClassWorldHandler const* handler = sMWClassMgr->GetWorldHandler(cls.world);
    if (!handler)
        return true;
    std::string text;
    bool const seated = handler->CanSeatClassOnMap(this, cls, MW_CLASS_SLOT_PRIMARY, mapId, text);
    if (reason)
        *reason = text;
    return seated;
}

uint8 Player::ResolveBorderSet(uint8 world, uint8 plane, uint32 mapId, MWBorderResolution& out, std::vector<MWClassId> const* skipped) const
{
    out = MWBorderResolution();
    MWClassId const p = GetPrimaryClass().cls;
    MWClassId const s = GetSecondaryClass().IsSet() ? GetSecondaryClass().cls : MWClassId();
    auto done = [&out](uint8 step, MWClassId primary, MWClassId secondary)
    {
        out.step = step;
        out.primary = primary;
        out.secondary = secondary;
        return step;
    };
    auto isSkipped = [skipped](MWClassId cls) { return skipped && std::find(skipped->begin(), skipped->end(), cls) != skipped->end(); };
    // Stage 10 chunk 10.12's fix batch (review M2, S1, S3): a candidate that would become the Primary is asked of its world handler for the destination
    // map last; a refusal passes it over (the first one kept).  Steps 0 and S keep the Primary and never ask
    auto seatsOnMap = [this, mapId, &out](MWClassId cls)
    {
        if (_CanSeatPrimaryOnMap(cls, mapId))
            return true;
        if (!out.seatRefused.IsSet())
            out.seatRefused = cls;
        return false;
    };

    // Step 0: the set fits (a character with no set loaded is never judged)
    if (!m_mwClassSet.loaded || DoesClassPairFitPlace(p, s, world, plane))
        return done(MW_BORDER_STEP_FITS, p, s);
    // Step S: the Primary fits, the Secondary does not: the Primary, the level and the quest log stay
    if (sMWClassMgr->CanClassBeInSlotAt(p, MW_CLASS_SLOT_PRIMARY, world, plane))
        return done(MW_BORDER_STEP_SECONDARY, p, _FillBorderSecondary(world, plane, p));
    // (a) ASTRAL ONLY (Lane Core classset31 step C, first-visit design 4.1 item 3; the astral planes are closed): the Secondary can be the Primary here:
    // the old Primary is its Secondary if the place allows it, else Fill.  A physical place never swaps: on the physical masks a pair that fits any
    // physical place has its Secondary of its Primary's setup.  A mixed pair (a WoW Primary with a Ragnarok Secondary: only a GM forceset before gate
    // plan C1, or dev data) now goes to steps (b) and (c) like any other: the first visit seats the first allowed Primary with no Secondary
    if (plane == MAP_PLANE_ASTRAL && s.IsSet() && !isSkipped(s) && _CanSeatClassAt(s, MW_CLASS_SLOT_PRIMARY, world, plane, MWClassId()) && seatsOnMap(s))
        return done(MW_BORDER_STEP_SWAP, s, _CanSeatClassAt(p, MW_CLASS_SLOT_SECONDARY, world, plane, s) ? p : _FillBorderSecondary(world, plane, s));
    // (b) The remembered set of the place (its setup key's: Azeroth and Norrath share one, GetWorldSetRow), else of the same world's other plane (that
    // fallback only matters while an astral plane is open: the physical row is the one ever written for a physical place)
    MWWorldSetRow const* row = GetWorldSetRow(world, plane);
    if (!row)
        row = GetWorldSetRow(world, plane == MAP_PLANE_PHYSICAL ? uint8(MAP_PLANE_ASTRAL) : uint8(MAP_PLANE_PHYSICAL));
    if (row && !isSkipped(row->primary) && _CanSeatClassAt(row->primary, MW_CLASS_SLOT_PRIMARY, world, plane, MWClassId()) && seatsOnMap(row->primary))
    {
        MWClassId secondary;
        if (row->secondary.IsSet() && row->secondary != row->primary && _CanSeatClassAt(row->secondary, MW_CLASS_SLOT_SECONDARY, world, plane, row->primary))
            secondary = row->secondary;
        return done(MW_BORDER_STEP_REMEMBERED, row->primary, secondary);
    }
    // (c) The first visit (no remembered set for the setup key), or a repair (the remembered Primary can no longer be seated): the first allowed Primary
    // (_FindFirstAllowedPrimary: the creation pick, else the handler's GetFirstClassFor, else the list's order), at its record's level (a new record: GetNewClassStartLevel), with NO
    // Secondary (Lane Core classset31 step C, Nathan DIRECTION.md:3016).  The old Primary as the Secondary is kept for an astral place only (closed)
    MWClassId const first = _FindFirstAllowedPrimary(world, plane, mapId, skipped, &out.seatRefused);
    if (first.IsSet())
        return done(MW_BORDER_STEP_FIRST, first, plane == MAP_PLANE_ASTRAL && _CanSeatClassAt(p, MW_CLASS_SLOT_SECONDARY, world, plane, first) ? p : MWClassId());
    // (d) Nothing can be the Primary here
    return done(MW_BORDER_STEP_NONE, MWClassId(), MWClassId());
}

// The border request for a place, from the resolver.  A class with a pre-rewrite profile waiting is seated as any other and brings it along (MW-DEV 18.27
// old profiles; before it research 15a section 2.3 passed it over).  One whose profile cannot be read (_IsClassImportReadable, blocking reads on the player's
// thread) is passed over as the Primary (the resolver asked again without it) or left out as the Secondary (one chat line): a read that fails never stops a
// journey, and the profile stays waiting
// False: no switch to make (the set fits, or nothing can be seated); why says which
bool Player::_BuildBorderRequest(uint8 world, uint8 plane, uint32 mapId, uint8 leftWorld, uint8 leftPlane, MWClassSwitchRequest& request, std::string& why,
    bool* nothingResolves, MWClassId* seatRefused)
{
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    std::vector<MWClassId> skipped = m_mwBorderImportUnread;
    MWBorderResolution resolution;
    bool anyReadFailed = !skipped.empty();
    if (nothingResolves)
        *nothingResolves = false;
    if (seatRefused)
        *seatRefused = MWClassId();
    for (uint32 tries = 0; ; ++tries)
    {
        uint8 const step = ResolveBorderSet(world, plane, mapId, resolution, &skipped);
        if (seatRefused && !seatRefused->IsSet())
            *seatRefused = resolution.seatRefused;
        if (step == MW_BORDER_STEP_FITS)
        {
            why = "the set fits";
            return false;
        }
        if (step == MW_BORDER_STEP_NONE || tries >= 32)
        {
            why = "no class can be the Primary there";
            // Stage 10 chunk 10.12: lasting only when no candidate was passed over for a read that failed (that one may answer at the next try)
            if (nothingResolves && step == MW_BORDER_STEP_NONE && !anyReadFailed)
                *nothingResolves = true;
            return false;
        }
        if (resolution.primary == primary.cls || resolution.primary.world == MW_WORLD_AZEROTH)
            break;
        if (_IsClassImportReadable(resolution.primary, resolution.primary.id))
            break;
        anyReadFailed = true;
        LOG_INFO("server.mwclass", "Player::_BuildBorderRequest: player {} ({}): {} is passed over as the Primary for ({}, {}) (its import could not be read)", GetName(),
            GetGUID().GetCounter(), GetSwitchClassText(resolution.primary), uint32(world), uint32(plane));
        skipped.push_back(resolution.primary);
    }

    MWClassId newSecondary = resolution.secondary;
    bool const secondaryKept = newSecondary.IsSet() && secondary.IsSet() && secondary.cls == newSecondary;
    if (newSecondary.IsSet() && !secondaryKept && newSecondary != primary.cls)
    {
        if (!_IsClassImportReadable(newSecondary, newSecondary.id))
        {
            LOG_INFO("server.mwclass", "Player::_BuildBorderRequest: player {} ({}): {} is left out as the Secondary for ({}, {}) (its import could not be read)", GetName(),
                GetGUID().GetCounter(), GetSwitchClassText(newSecondary), uint32(world), uint32(plane));
            SendSwitchMessage(this, Acore::StringFormat("|cff4CFF00{}|r is not your Secondary class here yet: what you have for it from before could not be read. It is safe; try again later.",
                GetSwitchClassText(newSecondary)));
            newSecondary = MWClassId();
        }
    }

    request = MWClassSwitchRequest();
    request.primary = resolution.primary;
    request.primaryKey = resolution.primary == primary.cls ? primary.key : uint32(resolution.primary.id);
    if (newSecondary.IsSet())
    {
        request.secondary = newSecondary;
        request.secondaryKey = secondaryKept ? secondary.key : (newSecondary == primary.cls ? primary.key : uint32(newSecondary.id));
    }
    request.bothSlots = true;
    request.border = true;
    request.placeWorld = world;
    request.placePlane = plane;
    request.leftWorld = leftWorld;
    request.leftPlane = leftPlane;
    why = Acore::StringFormat("step {}", uint32(resolution.step));
    return true;
}

// Player::m_mwBorderClientWaitMS once the arrival repair has waited for the client (Player::_UpdateBorderArrival)
static constexpr uint32 MW_BORDER_CLIENT_SETTLED = 0xFFFFFFFFu;

// Research 15a section 2.4, steps 1 and 2 (Player::TeleportTo's far branch, after every stock refusal, the delayed-teleport block and the trade's
// cancel; before the form's leave).  The thread that called TeleportTo
uint8 Player::_PrepareBorderDeparture(WorldLocation const& destination, uint32 options, uint8 world, uint8 plane)
{
    uint32 const mapId = GetMapId();
    uint8 const hereWorld = MapWorlds::GetWorldOfMap(mapId);
    uint8 const herePlane = MapWorlds::GetPlaneOfMap(mapId);

    // Open check 624: a transport's passengers (TELE_TO_NOT_LEAVE_TRANSPORT), a map's unload (TELE_TO_MW_BORDER_NOW) and a teleport while the session
    // logs out (a battleground's leave: no update follows to re-enter) can neither wait nor be refused
    bool const loggingOut = GetSession() && GetSession()->PlayerLogout();
    if ((options & (TELE_TO_NOT_LEAVE_TRANSPORT | TELE_TO_MW_BORDER_NOW)) != 0 || loggingOut)
    {
        m_mwBorderLeftWorld = hereWorld;
        m_mwBorderLeftPlane = herePlane;
        m_mwBorderLeaveQueues = true;
        LOG_INFO("server.mwclass", "Player::_PrepareBorderDeparture: player {} ({}) on map {} crosses to map {} (world {}, plane {}) with its set as it is: the teleport does not "
            "wait (options 0x{:X}{}); the arrival repair changes it there", GetName(), GetGUID().GetCounter(), mapId, destination.GetMapId(), uint32(world), uint32(plane), options,
            loggingOut ? ", logging out" : "");
        return MW_BORDER_DEPARTURE_UNFIT;
    }

    std::string const placeName = MWWorlds::GetWorldName(world);
    char const* refusal = nullptr;
    std::string text;
    std::string seatText;   // TODO T315 (24-P1b): the refused candidate's reason, for the refusal's log line too
    MWBorderResolution resolution;
    if (ResolveBorderSet(world, plane, destination.GetMapId(), resolution) == MW_BORDER_STEP_NONE)
    {
        // Stage 10 chunk 10.11's fix batch (research 15a section 2.4 step 2a, review S6): refused only when the character can stay, its set fitting the
        // map it is on and that map no instance, battleground or arena; otherwise it crosses with its set as it is (a battleground's or dungeon's way
        // out, TeleportToEntryPoint, never meets a refusal), and the arrival repair waits there
        if ((GetMap() && GetMap()->Instanceable()) || !DoesClassSetFitPlace(hereWorld, herePlane))
        {
            m_mwBorderLeftWorld = hereWorld;
            m_mwBorderLeftPlane = herePlane;
            m_mwBorderLeaveQueues = true;
            LOG_INFO("server.mwclass", "Player::_PrepareBorderDeparture: player {} ({}) on map {} crosses to map {} (world {}, plane {}) with its set as it is: no class of "
                "the character can be the Primary there (step d), and it cannot stay on this map ({})", GetName(), GetGUID().GetCounter(), mapId, destination.GetMapId(),
                uint32(world), uint32(plane), (GetMap() && GetMap()->Instanceable()) ? "an instance, battleground or arena" : "its set does not fit it either");
            return MW_BORDER_DEPARTURE_UNFIT;
        }
        refusal = "no class of the character can be the Primary there (step d)";
        text = Acore::StringFormat("None of your classes can be played in {} yet, so you cannot go there.", placeName);
        // Stage 10 chunk 10.12's fix batch (review N1): a candidate its world handler would not seat there says why instead
        if (resolution.seatRefused.IsSet() && !_CanSeatPrimaryOnMap(resolution.seatRefused, destination.GetMapId(), &seatText) && !seatText.empty())
            text = Acore::StringFormat("{} So you cannot go to {} yet.", seatText, placeName);
    }
    // Stage 10 chunk 10.11's fix batch (research 15a sections 2.4 and 6.4, D384): a queue no longer refuses a border.  The invitation's own teleport (a
    // battleground's, an arena's, the dungeon finder's, in and out) is the usual border; a queue still held when another border is crossed is left on
    // the world thread (Player::LeaveQueuesAfterBorder, marked where the crossing is decided below)
    if (refusal)
    {
        // TODO T315 (folded into 24-P1b): the line names the class its world handler would not seat there and why, as _MoveUnfitHome's does
        LOG_INFO("server.mwclass", "Player::_PrepareBorderDeparture: player {} ({}) on map {} is not let to map {} (world {}, plane {}): {}{} ({})", GetName(),
            GetGUID().GetCounter(), mapId, destination.GetMapId(), uint32(world), uint32(plane), refusal, resolution.seatRefused.IsSet() ?
            Acore::StringFormat("; {} passed over: {}", GetSwitchClassText(resolution.seatRefused), seatText) : std::string(),
            m_mwTeleportReentry ? "at the delayed teleport's re-entry" : "at the teleport's first pass");
        if (GetSession())
            ChatHandler(GetSession()).SendSysMessage(text);
        SendTransferAborted(destination.GetMapId(), TRANSFER_ABORT_MAP_NOT_ALLOWED);
        // A teleport the stock delayed path brought back (asked for inside a spell, as .ro enter's) had its far flag set: cleared, as the stock
        // refusals after it leave it
        if (m_mwTeleportReentry)
            SetSemaphoreTeleportFar(0);
        return MW_BORDER_DEPARTURE_REFUSED;
    }

    // The re-entry of the delayed teleport (Player::Update's end; this border's own delay or the stock one of a teleport asked for inside a spell):
    // the switch runs after the form's leave (_CrossBorder)
    if (m_mwTeleportReentry)
    {
        LOG_INFO("server.mwclass", "Player::_PrepareBorderDeparture: player {} ({}) on map {} (world {}, plane {}) to map {} (world {}, plane {}) is a border (step {}: Primary {}, "
            "Secondary {}); the switch runs now, at the re-entry", GetName(), GetGUID().GetCounter(), mapId, uint32(hereWorld), uint32(herePlane), destination.GetMapId(),
            uint32(world), uint32(plane), uint32(resolution.step), GetSwitchClassText(resolution.primary), GetSwitchClassText(resolution.secondary));
        m_mwBorderLeaveQueues = true;
        return MW_BORDER_DEPARTURE_SWITCH;
    }

    // Step 2b: the stock delayed path, so the switch runs at the end of Player::Update, outside any spell, command or Unit::Update
    _StoreDelayedTeleport(destination, options);
    LOG_INFO("server.mwclass", "Player::_PrepareBorderDeparture: player {} ({}) on map {} (world {}, plane {}) to map {} (world {}, plane {}) is a border (step {}: Primary {}, Secondary {}); "
        "the switch waits for the end of the update", GetName(), GetGUID().GetCounter(), mapId, uint32(hereWorld), uint32(herePlane), destination.GetMapId(), uint32(world), uint32(plane),
        uint32(resolution.step), GetSwitchClassText(resolution.primary), GetSwitchClassText(resolution.secondary));
    return MW_BORDER_DEPARTURE_DELAYED;
}

// Research 15a section 2.4 step 5, at the re-entry (Player::Update's end, the old map's thread), after the form's leave.  Never refuses the transfer
void Player::_CrossBorder(uint8 world, uint8 plane, uint32 destinationMapId)
{
    uint32 const startMS = getMSTime();
    uint32 const mapId = GetMapId();
    uint8 const hereWorld = MapWorlds::GetWorldOfMap(mapId);
    uint8 const herePlane = MapWorlds::GetPlaneOfMap(mapId);
    std::string const placeName = MWWorlds::GetWorldName(world);
    m_mwBorderLeftWorld = hereWorld;
    m_mwBorderLeftPlane = herePlane;
    m_mwBorderStartMS = startMS;
    m_mwBorderTold.clear(); // Stage 10 chunk 10.11's fix batch: a new border tells its lines afresh (ShouldTellSwitchLine)
    m_mwBorderImportUnread.clear();     // MW-DEV 18.27 old profiles: and asks for every class's old profile afresh

    std::string outcome;
    MWClassSwitchRequest request;
    if (m_mwClassSwitch.pending && m_mwClassSwitch.request.matrixChange)
        outcome = "a change of roles or alignment is under way";
    else
    {
        // A class change being cast is called off: the border's switch replaces it
        if (m_mwClassSwitch.pending)
            CancelClassSwitch(true, Acore::StringFormat("Your class change is called off: you are travelling to {}.", placeName));
        // The far branch stops combat right after this anyway; first here, so the switch can run.  The delayed path's far flag is cleared so the engine's
        // own tests and its save run (it is set again when the transfer goes on)
        CombatStop();
        SetSemaphoreTeleportFar(0);
        // Lane Core C4 step C (DESIGN-C4.md Rev 1): leaving for another world, the Shared items the destination's world keeps out of the Shared bags
        // go to their world's bank tab or the "Kept in" mail, BEFORE the switch, on the old map after the form's leave and the cancel of a class
        // change being cast (TakeCarriedItem refuses while one waits): the bank moves are memory, written by the switch's transaction 1 (or the next
        // save if the switch does not run); each mail is committed and waited for here.  Whatever the switch then does, the transfer goes on.  What
        // this cannot move (a class change of roles still under way, the account bank still loading, an item in use) is the arrival's
        if (world != hereWorld)
            _MoveKeptWorldItems(world, "departure");
        // MW-DEV 18.27 old profiles: a switch called off because a class's old profile could not be read or checked (m_mwBorderImportUnread grew) is built again
        // without that class, now, so the character still arrives with a set that fits.  At most both classes, twice over
        for (uint8 tries = 0; tries < 4; ++tries)
        {
            std::size_t const unreadBefore = m_mwBorderImportUnread.size();
            outcome.clear();
            std::string why;
            if (!_BuildBorderRequest(world, plane, destinationMapId, hereWorld, herePlane, request, why))
                outcome = why;
            else
            {
                // Its chat lines are told once each, through its arrival repair (ShouldTellSwitchLine)
                BorderChatQuietScope const borderChat(this, true);
                std::string refusal;
                if (!BeginClassSwitch(request, 0, &refusal))
                    outcome = Acore::StringFormat("the engine said no: {}", refusal);
                else
                    _PerformClassSwitch();
            }
            if (m_mwBorderImportUnread.size() == unreadBefore)
                break;
        }
    }

    bool const fits = DoesClassSetFitPlace(world, plane);
    if (fits)
        m_mwBorderLeftWorld = MW_CLASS_WORLD_NONE;
    else if (outcome.empty())
        outcome = "the switch did not go through";
    LOG_INFO("server.mwclass", "Player::_CrossBorder: player {} ({}) leaves map {} (world {}, plane {}) for world {}, plane {}: {} in {} ms (the form's leave before it {} ms)", GetName(), GetGUID().GetCounter(), mapId,
        uint32(hereWorld), uint32(herePlane), uint32(world), uint32(plane), fits ? Acore::StringFormat("Primary {}, Secondary {}", GetSwitchClassText(GetPrimaryClass().cls),
        GetSecondaryClass().IsSet() ? GetSwitchClassText(GetSecondaryClass().cls) : std::string("none")) : Acore::StringFormat("crosses with its set as it is ({})", outcome),
        getMSTimeDiff(startMS, getMSTime()), m_mwBorderFormLeaveMS);
    if (!fits)
        SendSwitchMessage(this, Acore::StringFormat("You travel to {} as you are: your classes change there as soon as they can.", placeName));
}

// The arrival repair (research 15a section 2.5, 10.12's first version): Player::Update on the new map's thread, before the switch engine's update.
// Stage 10 chunk 10.11's fix batch: a border request's tests (CanSwitchClassesNow and _CanChangePrimaryClassNow with border: no battleground, queue or
// instance test) are asked silently first, the lasting refusals among them (a resurrection offered, a pending bind) only logged (N5); a switch the
// engine takes runs right after this, in the same update (_UpdateClassSwitch), and one that then gives up (parked talents, a stored gear row, no place
// for a pet ...) is tried again after 5 seconds, 30 seconds, 2 minutes, then every 10 minutes (N1); the engine's chat lines are told once each since
// the border began (ShouldTellSwitchLine)
void Player::_UpdateBorderArrival(uint32 diff)
{
    if (!m_mwClassSet.loaded)
    {
        m_mwBorderArrivalCheck = false;
        return;
    }
    if (!IsInWorld() || IsBeingTeleported() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsProfileSwapReloading() ||
        IsClassSwitchPending())
        return;

    // The set is looked at every update (memory only), so a switch that went through has the map's form go on at once, whatever the retry timer
    uint32 const mapId = GetMapId();
    uint8 const world = MapWorlds::GetWorldOfMap(mapId);
    uint8 const plane = MapWorlds::GetPlaneOfMap(mapId);
    // MW-DEV 18.27 1C (BUILD-PLAN-1C, MF3): the character service's picks land on this flow, whatever the place's fit, with its client wait and timers
    if (!m_mwServicePicks.empty())
    {
        _UpdateServicePickLanding(diff, world, plane, mapId);
        return;
    }
    if (DoesClassSetFitPlace(world, plane))
    {
        // The repair's switch went through: the map's form goes on now (the arrival hooks met a set that did not fit and left the character as itself)
        if (m_mwBorderRepaired)
        {
            MWGameFormHandler* handler = sMWClassMgr->GetGameFormHandler(world);
            bool const wanted = handler && GetGameFormWorld() == MW_CLASS_WORLD_NONE && handler->WantsGameForm(this, mapId);
            LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}) on map {}: the set fits after the repair{}", GetName(), GetGUID().GetCounter(), mapId,
                wanted ? "; the map's form goes on" : "");
            if (wanted)
                handler->EnterGameFormNow(this);
        }
        m_mwBorderRepaired = false;
        m_mwBorderArrivalCheck = false;
        m_mwBorderImportUnread.clear();
        m_mwBorderHome = MW_BORDER_HOME_NONE;
        m_mwBorderHomeRaceStart = false;
        m_mwBorderHomeText.clear();
        m_mwBorderLeftWorld = MW_CLASS_WORLD_NONE;
        m_mwBorderWait.clear();
        m_mwBorderAttempts = 0;
        m_mwBorderRetryTimer = 0;
        return;
    }
    if (m_mwBorderRetryTimer > diff)
    {
        m_mwBorderRetryTimer -= diff;
        return;
    }
    m_mwBorderRetryTimer = 0;

    // Not before the client has set its player up after the arrival (SetBorderClientReady), and 3 seconds more: the switch's spell list and action
    // bars would reach a client still setting it up, which drops the buttons of spells it does not know yet and has the server delete them; and
    // the client's answers to what the arrival sent come in first (a Ragnarok form saved on a map outside Midgard is undone at the login with the
    // character's own action bars, which the client answers by clearing every empty button: answers that came after the repair's switch deleted
    // the restored buttons, research run scratch\s1011\t5b).  It goes on without the client after 30 seconds (a session with no client)
    if (m_mwBorderClientWaitMS != MW_BORDER_CLIENT_SETTLED)
    {
        if (!m_mwBorderClientReady)
        {
            m_mwBorderClientWaitMS += diff;
            if (m_mwBorderClientWaitMS < 30000)
                return;
            m_mwBorderClientReady = true;
            LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}) on map {}: the client did not say it set its player up within 30 seconds; the repair goes on",
                GetName(), GetGUID().GetCounter(), mapId);
        }
        m_mwBorderClientWaitMS = MW_BORDER_CLIENT_SETTLED;
        m_mwBorderRetryTimer = 3000;
        return;
    }

    // Not now: looked at again in 5 seconds (memory tests only while the character cannot switch: dead, in combat ...).  Each new reason is logged once
    // and told to nobody: a test that fails here would only fail again in the engine
    m_mwBorderRetryTimer = 5000;
    std::string reason;
    MWClassSwitchRequest request;
    // Stage 10 chunk 10.12's fix batch (review S5): a wait past the builder (its blocking reads, the registry's walk) is looked at again later each time,
    // as the engine's tries below: 5 seconds, 30 seconds, 2 minutes, then every 10 minutes (counted from this arrival)
    static constexpr uint32 MW_BORDER_REPAIR_BACKOFF_MS[] = { 5000, 30000, 120000, 600000 };
    static constexpr uint8 MW_BORDER_REPAIR_BACKOFF_LAST = 3;
    auto backOff = [this]()
    {
        m_mwBorderRetryTimer = MW_BORDER_REPAIR_BACKOFF_MS[std::min<uint8>(m_mwBorderAttempts, MW_BORDER_REPAIR_BACKOFF_LAST)];
        if (m_mwBorderAttempts < 255)
            ++m_mwBorderAttempts;
    };
    // Stage 10 chunk 10.12 (research 15a section 1.3 step (d), research 15b's read at ~356) and its fix batch (review M2): only with the character able
    // to switch, a lasting "nothing can be seated here" (no candidate left, the world handlers' CanSeatClassOnMap refusals among them: the resolver passes
    // those over) moves it to its homebind or its race's start
    bool const canSwitch = CanSwitchClassesNow(reason, true);
    bool nothingResolves = false;
    MWClassId seatRefused;
    bool const built = canSwitch && _BuildBorderRequest(world, plane, mapId, m_mwBorderLeftWorld, m_mwBorderLeftPlane, request, reason, &nothingResolves, &seatRefused);
    if (canSwitch && !built && nothingResolves)
    {
        _MoveUnfitHome(world, plane, reason, seatRefused);
        if (m_mwBorderHome == MW_BORDER_HOME_STORED)
            return;
        backOff();
        return;
    }
    if (built && (!RequestChangesPrimary(request, GetPrimaryClass()) || _CanChangePrimaryClassNow(reason, true)))
    {
        // The engine is asked: whether it refuses now or gives up in its switch, the next try waits longer each time (each try saves the character
        // and waits on the database)
        backOff();
        std::string refusal;
        bool begun = false;
        {
            BorderChatQuietScope const borderChat(this, true);
            begun = BeginClassSwitch(request, 0, &refusal);
        }
        if (begun)
        {
            LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}) on map {} (world {}, plane {}): the set does not fit; the repair switches to Primary {}, Secondary {} ({}{}; "
                "{}; try {}, the next in {} s if the set still does not fit)", GetName(), GetGUID().GetCounter(), mapId, uint32(world), uint32(plane), GetSwitchClassText(request.primary),
                GetSwitchClassText(request.secondary), reason, seatRefused.IsSet() ? Acore::StringFormat(", {} passed over: its world does not seat it on this map",
                GetSwitchClassText(seatRefused)) : std::string(), m_mwBorderLeftWorld != MW_CLASS_WORLD_NONE ? Acore::StringFormat("the place left ({}, {}) remembered",
                uint32(m_mwBorderLeftWorld), uint32(m_mwBorderLeftPlane)) : std::string("no place left known"), uint32(m_mwBorderAttempts), m_mwBorderRetryTimer / 1000);
            m_mwBorderRepaired = true;
            m_mwBorderLeaveQueues = true; // the level changes: a queue still held is left (LeaveQueuesAfterBorder)
            m_mwBorderWait.clear();
            return;
        }
        reason = Acore::StringFormat("the engine said no: {}", refusal);
    }
    else if (canSwitch)
        backOff();
    if (reason != m_mwBorderWait)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}) on map {} (world {}, plane {}): the set does not fit; the repair waits ({}; looked at again in {} s)",
            GetName(), GetGUID().GetCounter(), mapId, uint32(world), uint32(plane), reason, m_mwBorderRetryTimer / 1000);
        m_mwBorderWait = reason;
    }
}

// Stage 10 chunk 10.12 (research 15a section 1.3 step (d), 1.5) and its fix batch (review S2, N1): the arrival repair found nothing that can be seated
// on the place stood on, a lasting answer.  The character goes to its homebind when its Primary may be the Primary there, else to its race's start
// (LoadFromDB's last fallback); a homebind the re-entry refused is followed by the race's start, once.  By the stock delayed teleport (the end of this
// Player::Update: the border hook there switches the set if it does not fit the destination either, or the character crosses as it is and the repair
// looks again there).  The text is told when the re-entry takes the teleport (_OnUnfitHomeReentry).  A delayed teleport already stored is never
// overwritten: the repair waits for it.  Once since the set last fitted: after that it waits, with one log line.  The player's own thread
void Player::_MoveUnfitHome(uint8 world, uint8 plane, std::string const& why, MWClassId seatRefused)
{
    // MW-DEV 18.19b2 (PLAN Rev 1 S8): during a login by world identity, step (d) sends the character back to where it logged out (S*), not home
    if (m_mwLoginIdentityTick && _LoginIdentityTakesUnfitHome(why))
        return;
    uint32 const mapId = GetMapId();
    std::string wait;
    if (HasDelayedTeleport())
        wait = Acore::StringFormat("nothing can be seated here ({}); a teleport is already on its way", why);
    else if (m_mwBorderHome == MW_BORDER_HOME_DONE)
        wait = Acore::StringFormat("nothing can be seated here ({}) and the character was already moved, or both moves were turned away", why);
    if (!wait.empty())
    {
        if (wait != m_mwBorderWait)
        {
            LOG_INFO("server.mwclass", "Player::_MoveUnfitHome: player {} ({}) on map {} (world {}, plane {}): {}; the repair waits", GetName(), GetGUID().GetCounter(), mapId,
                uint32(world), uint32(plane), wait);
            m_mwBorderWait = wait;
        }
        return;
    }

    std::string const placeName = MWWorlds::GetWorldName(world);
    // Review N1: a class its world handler would not seat here says why (its text), else none of the classes can be played here
    std::string cause = Acore::StringFormat("None of your classes can be played in {} yet, so", placeName);
    std::string seatText;
    if (seatRefused.IsSet() && !_CanSeatPrimaryOnMap(seatRefused, mapId, &seatText) && !seatText.empty())
        cause = seatText + " So";

    // MW-DEV A1b (plan A1b item 6, Rev 1 nit 16; review S2): the home (a physical id) is resolved once here, as a hearth keeps the plane, and
    // the fit is judged on the map it resolves to (class rules are per world and plane).  Stored with TELE_TO_EXACT_MAP below, so the re-entry
    // does not change it and its compare with m_mwBorderHomeMap holds
    uint32 homeResolveOptions = 0;
    uint32 const homeMap = ResolveTravelMap(m_homebindMapId, homeResolveOptions);
    WorldLocation destination(homeMap, m_homebindX, m_homebindY, m_homebindZ, GetOrientation());
    char const* where = "its homebind";
    std::string text = Acore::StringFormat("{} you have been returned to your home.", cause);
    MWClassId const primary = GetPrimaryClass().cls;
    bool const homeTakesPrimary = sMWClassMgr->CanClassBeInSlotAt(primary, MW_CLASS_SLOT_PRIMARY, MapWorlds::GetWorldOfMap(homeMap),
        MapWorlds::GetPlaneOfMap(homeMap));
    if (m_mwBorderHomeRaceStart || !homeTakesPrimary)
    {
        PlayerInfo const* info = sObjectMgr->GetPlayerInfo(getRace(true), getClass());
        if (info)
        {
            // Review S2: the race's start on the traveller's plane only when the set fits there, else its physical map (the place before A1b),
            // so a stricter astral rule cannot send it back and forth
            uint32 startResolveOptions = 0;
            uint32 startMap = ResolveTravelMap(info->mapId, startResolveOptions);
            if (startMap != info->mapId && !sMWClassMgr->CanClassBeInSlotAt(primary, MW_CLASS_SLOT_PRIMARY, MapWorlds::GetWorldOfMap(startMap),
                MapWorlds::GetPlaneOfMap(startMap)))
                startMap = info->mapId;
            destination = WorldLocation(startMap, info->positionX, info->positionY, info->positionZ, info->orientation);
            where = "its race's start";
            text = Acore::StringFormat("{} you have been returned to where your journey began.", cause);
        }
        else
            where = "its homebind (its race's start is not known)";
        m_mwBorderHomeRaceStart = true;
    }
    uint32 homeOptions = TELE_TO_EXACT_MAP;
    m_mwBorderHome = MW_BORDER_HOME_STORED;
    m_mwBorderHomeMap = destination.GetMapId();
    m_mwBorderHomeFromMap = mapId;
    m_mwBorderHomeText = text;
    m_mwBorderWait.clear();
    LOG_INFO("server.mwclass", "Player::_MoveUnfitHome: player {} ({}) on map {} (world {}, plane {}): the set does not fit and nothing can be seated here ({}{}): it goes to {}, "
        "map {} (step d)", GetName(), GetGUID().GetCounter(), mapId, uint32(world), uint32(plane), why, seatRefused.IsSet() ? Acore::StringFormat("; {} passed over: {}",
        GetSwitchClassText(seatRefused), seatText) : std::string(), where, destination.GetMapId());
    _StoreDelayedTeleport(destination, homeOptions);
}

// Stage 10 chunk 10.12's fix batch (review S2): Player::Update's re-entry of the teleport _MoveUnfitHome stored.  taken (TeleportTo went on): the text
// now, and no second move until the set fits.  Turned away: the race's start next (the repair's next look), or, when that was the one turned away, the
// repair waits.  The player's own thread
void Player::_OnUnfitHomeReentry(bool taken)
{
    if (taken)
    {
        m_mwBorderHome = MW_BORDER_HOME_DONE;
        LOG_INFO("server.mwclass", "Player::_OnUnfitHomeReentry: player {} ({}) on map {}: the move to map {} is under way", GetName(), GetGUID().GetCounter(), GetMapId(),
            m_mwBorderHomeMap);
        if (GetSession() && !m_mwBorderHomeText.empty())
            ChatHandler(GetSession()).SendSysMessage(m_mwBorderHomeText);
        m_mwBorderHomeText.clear();
        return;
    }
    bool const raceStartLeft = !m_mwBorderHomeRaceStart;
    m_mwBorderHome = raceStartLeft ? MW_BORDER_HOME_NONE : MW_BORDER_HOME_DONE;
    m_mwBorderHomeRaceStart = true;
    m_mwBorderHomeText.clear();
    m_mwBorderRetryTimer = 5000;
    LOG_INFO("server.mwclass", "Player::_OnUnfitHomeReentry: player {} ({}) on map {}: the move to map {} was turned away; {}", GetName(), GetGUID().GetCounter(), GetMapId(),
        m_mwBorderHomeMap, raceStartLeft ? "its race's start is tried next" : "the repair waits");
}

// Stage 10 chunk 10.12's fix batch (review N5): the stock delayed path, as a teleport asked for inside Unit::Update (Player::Update's end re-enters
// TeleportTo outside every spell, command and update step).  The player's own thread
void Player::_StoreDelayedTeleport(WorldLocation const& destination, uint32 options)
{
    SetHasDelayedTeleport(true);
    SetSemaphoreTeleportFar(GameTime::GetGameTime().count());
    teleportStore_dest = destination;
    teleportStore_options = options;
}

bool Player::DoesClassSetFitHere() const
{
    if (!m_mwBorderArrivalCheck || !m_mwClassSet.loaded)
        return true;
    uint32 const mapId = GetMapId();
    return DoesClassSetFitPlace(MapWorlds::GetWorldOfMap(mapId), MapWorlds::GetPlaneOfMap(mapId));
}

// Stage 10 chunk 10.11's fix batch (N1, N5).  The player's own thread
bool Player::ShouldTellSwitchLine(std::string const& text)
{
    if (!m_mwBorderChatQuiet)
        return true;
    return m_mwBorderTold.insert(text).second;
}

// Stage 10 chunk 10.11's fix batch (D384, research 15a sections 2.4 and 6.4).  The world thread, while the maps are idle (WorldSession::Update's
// thread-unsafe part), after a border marked it on its map's thread (m_mwBorderLeaveQueues): the battleground and dungeon finder managers are the world
// thread's.  As the stock leave of a queue (WorldSession::HandleBattleFieldPortOpcode's, the logout's): the queue's row, the character's slot, the
// client's status; the dungeon finder by LFGMgr::LeaveLfg.  The queue of the battleground or arena the character is entering or is in stays (its
// invitation's teleport was the border; Battleground::RemovePlayerAtLeave removes it when it leaves)
void Player::LeaveQueuesAfterBorder()
{
    m_mwBorderLeaveQueues = false;
    std::string left;
    std::string kept;
    uint32 const battlegroundId = GetBattlegroundId();
    for (uint8 queueSlot = 0; queueSlot < PLAYER_MAX_BATTLEGROUND_QUEUES; ++queueSlot)
    {
        BattlegroundQueueTypeId const queueTypeId = GetBattlegroundQueueTypeId(queueSlot);
        if (queueTypeId == BATTLEGROUND_QUEUE_NONE)
            continue;
        if (battlegroundId != 0 && _BgBattlegroundQueueID[queueSlot].invitedToInstance == battlegroundId)
        {
            kept += Acore::StringFormat("{} battleground queue {} (slot {}, its battleground {})", kept.empty() ? "" : ",", uint32(queueTypeId), uint32(queueSlot), battlegroundId);
            continue;
        }
        WorldPacket data;
        sBattlegroundMgr->BuildBattlegroundStatusPacket(&data, nullptr, queueSlot, STATUS_NONE, 0, 0, 0, TEAM_NEUTRAL);
        SendDirectMessage(&data);
        RemoveBattlegroundQueueId(queueTypeId);
        sBattlegroundMgr->GetBattlegroundQueue(queueTypeId).RemovePlayer(GetGUID(), true);
        left += Acore::StringFormat("{} battleground queue {} (slot {})", left.empty() ? "" : ",", uint32(queueTypeId), uint32(queueSlot));
    }
    lfg::LfgState const lfgState = sLFGMgr->GetState(GetGUID());
    if (lfgState == lfg::LFG_STATE_ROLECHECK || lfgState == lfg::LFG_STATE_QUEUED || lfgState == lfg::LFG_STATE_PROPOSAL)
    {
        sLFGMgr->LeaveLfg(GetGUID());
        left += Acore::StringFormat("{} dungeon finder (state {})", left.empty() ? "" : ",", uint32(lfgState));
    }
    LOG_INFO("server.mwclass", "Player::LeaveQueuesAfterBorder: player {} ({}) on map {}: left{}; kept{}", GetName(), GetGUID().GetCounter(), GetMapId(),
        left.empty() ? std::string(" none") : left, kept.empty() ? std::string(" none") : kept);
    if (!left.empty() && GetSession())
        ChatHandler(GetSession()).SendSysMessage("You left the battleground, arena and dungeon finder queues you were in: your classes changed at the border, and your level and role with them.");
}

// MW-DEV 18.27 1C (PLAN-1827-1 Rev 1 4.2 with MF2 and MF3; BUILD-PLAN-1C, Lane Core APPROVED with M1, N1-N3): the character service's picks
// (mw_character_service_pick, written by WorldSession's Full reset apply) land at the next login, on the arrival flow.  Read here at login
void Player::_LoadServicePicks(PreparedQueryResult result)
{
    m_mwServicePicks.clear();
    m_mwServicePickFirstTryMS = 0;
    m_mwServicePickLastRefusal.clear();
    m_mwServicePickGiveUpRefusedMS = 0;
    if (!result)
        return;
    do
    {
        Field* fields = result->Fetch();
        MWServicePick pick;
        pick.world = fields[0].Get<uint8>();
        pick.classId = fields[1].Get<uint16>();
        pick.slot = fields[2].Get<uint8>();
        pick.role = fields[3].Get<uint8>();
        pick.secondaryRole = fields[4].Get<uint8>();
        pick.alignment = fields[5].Get<uint8>();
        m_mwServicePicks.push_back(pick);
    } while (result->NextRow());
    LOG_INFO("server.mwclass", "Player::_LoadServicePicks: player {} ({}) has {} character service picks to land at its arrival", GetName(), GetGUID().GetCounter(),
        uint32(m_mwServicePicks.size()));
}

// MW-DEV 18.27 1C-H: slot 1, or a Midgard or Primal Earth class's only slot: its place's Primary
static bool IsServicePickPrimary(MWServicePick const& pick)
{
    return pick.slot == MW_CREATE_SLOT_PRIMARY || pick.slot == MW_CREATE_SLOT_HELD;
}

// A class's record key: its held record's, else its class id
static uint32 GetServicePickKey(MWClassSet const& classSet, MWClassId cls)
{
    for (MWClassRecordRow const& row : classSet.records)
        if (row.world == cls.world && row.classId == cls.id)
            return row.key;
    return cls.id;
}

bool Player::_IsServicePickBorder(uint8 servicePick) const
{
    return servicePick != MW_SERVICE_PICK_NONE && MWWorlds::SetupKey(MapWorlds::GetWorldOfMap(GetMapId())) != MW_WORLD_AZEROTH;
}

void Player::_ReleaseServicePickForm()
{
    if (sMWClassMgr->GetGameFormHandler(MapWorlds::GetWorldOfMap(GetMapId())))
        m_mwBorderRepaired = true;
}

// MW-DEV 18.27 1C: one step of the landing, from _UpdateBorderArrival while picks wait.  The same client wait as the arrival repair, then:
//  - permanent (the landing's own pre-checks, Lane Core Q-C2): a pick's class unknown to the registry, its world not loaded, or closed under the new
//    values; or the session's ladder past one hour (review N2: per session; the picks stay for the next login).  It gives up (MF2): the values land
//    with the stock fallback (ChangeClassMatrixAttributes), one WARN line quoting the reason and the last refusal, the pick rows deleted with them;
//  - else the place stood on's picks (slot 1 the Primary, 2 the Secondary, of the place's setup key) are seated by one switch that lands the values
//    (matrixChange, landsMatrixValues, bothSlots), or, when the pair already is the picks or the place has none, the values land matrix-only.  The
//    landing's extras (held records, the other places' remembered sets) and the delete ride the same transaction (M1).  Engine and module refusals
//    are transient: the border's ladder (5 s, 30 s, 2 min, then 10 min)
// 1C-H: in Midgard and Primal Earth the place's pick is its slot 3 one (IsServicePickPrimary), the map's form waits for the landing (BeginGameForm), and
// the switch runs as a border's, the only change their modules let through there.  A character that cannot change now (dead, in combat ...) is looked at
// every 5 seconds, as the arrival repair does: only a refusal of the engine climbs the ladder (Lane Core M2)
void Player::_UpdateServicePickLanding(uint32 diff, uint8 world, uint8 plane, uint32 mapId)
{
    if (m_mwBorderRetryTimer > diff)
    {
        m_mwBorderRetryTimer -= diff;
        return;
    }
    m_mwBorderRetryTimer = 0;
    if (m_mwBorderClientWaitMS != MW_BORDER_CLIENT_SETTLED)
    {
        if (!m_mwBorderClientReady)
        {
            m_mwBorderClientWaitMS += diff;
            if (m_mwBorderClientWaitMS < 30000)
                return;
            m_mwBorderClientReady = true;
        }
        m_mwBorderClientWaitMS = MW_BORDER_CLIENT_SETTLED;
        m_mwBorderRetryTimer = 3000;
        return;
    }

    static constexpr uint32 MW_SERVICE_PICK_BACKOFF_MS[] = { 5000, 30000, 120000, 600000 };
    auto backOff = [this](std::string const& why)
    {
        m_mwBorderRetryTimer = MW_SERVICE_PICK_BACKOFF_MS[std::min<uint8>(m_mwBorderAttempts, 3)];
        if (m_mwBorderAttempts < 255)
            ++m_mwBorderAttempts;
        if (why != m_mwServicePickLastRefusal)
            LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}): the service pick waits ({}; looked at again in {} s)", GetName(),
                GetGUID().GetCounter(), why, m_mwBorderRetryTimer / 1000);
        m_mwServicePickLastRefusal = why;
    };
    // 1C-H (Lane Core M2): the character cannot change now: looked at again in 5 seconds, each new reason logged once, the ladder left as it is
    auto notNow = [this](std::string const& why)
    {
        m_mwBorderRetryTimer = 5000;
        if (why != m_mwServicePickLastRefusal)
            LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}): the service pick waits ({}; looked at again every 5 s)", GetName(),
                GetGUID().GetCounter(), why);
        m_mwServicePickLastRefusal = why;
    };
    if (!m_mwServicePickFirstTryMS)
        m_mwServicePickFirstTryMS = std::max<uint32>(getMSTime(), 1);

    MWServicePick const values = m_mwServicePicks.front();
    std::string const valuesText = GetMatrixValuesText(values.role, values.secondaryRole, values.alignment);
    // A refused change of values: the character's state (short waits) or the engine (the ladder).  The Primary's own tests only when the values close it,
    // as ChangeClassMatrixAttributes asks them
    auto valuesRefused = [&](uint8 servicePick, std::string const& why)
    {
        std::string state;
        bool const border = _IsServicePickBorder(servicePick);
        MWActiveClass const& seated = GetPrimaryClass();
        bool const primaryCloses = seated.IsSet() && sMWClassMgr->GetClassClosedReasons(seated.cls, GetIdentityGender(seated.cls.world), values.alignment,
            values.role, values.secondaryRole) != 0;
        if (CanSwitchClassesNow(state, border) && (!primaryCloses || _CanChangePrimaryClassNow(state, border)))
            backOff(why);
        else
            notNow(why);
    };

    // The landing's own pre-checks: a lasting answer gives up at once
    std::string permanent;
    for (MWServicePick const& pick : m_mwServicePicks)
    {
        MWClassId const cls(pick.world, pick.classId);
        if (!sMWClassMgr->GetClassInfo(cls))
            permanent = Acore::StringFormat("class ({}, {}) is not in the class registry", uint32(pick.world), uint32(pick.classId));
        else if (!sMWClassMgr->GetWorldHandler(pick.world))
            permanent = Acore::StringFormat("class ({}, {}): its world is not loaded", uint32(pick.world), uint32(pick.classId));
        else if (uint32 const reasons = sMWClassMgr->GetClassClosedReasons(cls, GetIdentityGender(pick.world), values.alignment, values.role, values.secondaryRole))
            permanent = Acore::StringFormat("class ({}, {}) is closed under the new values ({})", uint32(pick.world), uint32(pick.classId),
                MWClassMgr::GetClassClosedReasonText(reasons));
        if (!permanent.empty())
            break;
    }
    if (permanent.empty() && getMSTimeDiff(m_mwServicePickFirstTryMS, getMSTime()) > 3600000)
        permanent = Acore::StringFormat("the tries ran past one hour this session (the last refusal: {})", m_mwServicePickLastRefusal);
    if (!permanent.empty())
    {
        // Lane Core M2: the give-up itself can have no way through.  When the new values close the Primary and no class would be open as the
        // Primary (FindFallbackPrimaryClass, as ChangeClassMatrixAttributes asks it), or after give-ups refused for over one hour of the session
        // (M3), the picks end:
        // their rows are deleted in their own transaction, the old values and pair stay (a consistent state), one ERROR line gives both reasons.
        // Without this the rows would wait forever and N1 would refuse every switch and change of values
        std::string terminal;
        MWActiveClass const& seatedPrimary = GetPrimaryClass();
        MWActiveClass const& seatedSecondary = GetSecondaryClass();
        uint32 const primaryReasons = seatedPrimary.IsSet() ? sMWClassMgr->GetClassClosedReasons(seatedPrimary.cls, GetIdentityGender(seatedPrimary.cls.world),
            values.alignment, values.role, values.secondaryRole) : 0;
        if (primaryReasons)
        {
            uint32 const secondaryReasons = seatedSecondary.IsSet() ? sMWClassMgr->GetClassClosedReasons(seatedSecondary.cls,
                GetIdentityGender(seatedSecondary.cls.world), values.alignment, values.role, values.secondaryRole) : 0;
            if (!FindFallbackPrimaryClass(values.role, values.secondaryRole, values.alignment, secondaryReasons == 0 && seatedSecondary.IsSet() ? seatedSecondary.cls
                : MWClassId()).IsSet())
                terminal = Acore::StringFormat("the values close the Primary {} ({}) and no class would be open as the Primary", GetSwitchClassText(seatedPrimary.cls),
                    MWClassMgr::GetClassClosedReasonText(primaryReasons));
        }
        if (terminal.empty())
        {
            std::string refusal, outcome;
            if (ChangeClassMatrixAttributes(values.role, values.secondaryRole, values.alignment, &refusal, &outcome, MW_SERVICE_PICK_GIVE_UP))
            {
                LOG_WARN("server.mwclass", "character service: player {} ({}): the service picks could not land ({}); the values {} land with the fallback pair ({})",
                    GetName(), GetGUID().GetCounter(), permanent, valuesText, outcome);
                return;
            }
            // Lane Core M3: most refusals pass (combat, a switch under way), so only an hour of them in the session ends the picks, as the
            // landing's own cap
            if (!m_mwServicePickGiveUpRefusedMS)
                m_mwServicePickGiveUpRefusedMS = std::max<uint32>(getMSTime(), 1);
            if (getMSTimeDiff(m_mwServicePickGiveUpRefusedMS, getMSTime()) <= 3600000)
            {
                valuesRefused(MW_SERVICE_PICK_GIVE_UP, Acore::StringFormat("the give-up ({}) was refused: {}", permanent, refusal));
                return;
            }
            terminal = Acore::StringFormat("the give-up was refused for over one hour this session (the last: {})", refusal);
        }
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_SERVICE_PICKS);
        stmt->SetData(0, GetGUID().GetCounter());
        trans->Append(stmt);
        CharacterDatabase.CommitTransaction(trans);
        LOG_ERROR("server.mwclass", "character service: player {} ({}): the service picks are dropped: they could not land ({}) and could not be given up ({}); the "
            "values {} are not applied, the classes and values stay as they were ({})", GetName(), GetGUID().GetCounter(), permanent, terminal, valuesText,
            GetMatrixValuesText(m_mwClassSet.role, m_mwClassSet.secondaryRole, m_mwClassSet.alignment));
        _ReleaseServicePickForm();
        m_mwServicePicks.clear();
        m_mwServicePickRows.clear();
        m_mwServicePickRecords.clear();
        m_mwServicePickFirstTryMS = 0;
        m_mwServicePickLastRefusal.clear();
        m_mwServicePickGiveUpRefusedMS = 0;
        m_mwBorderAttempts = 0;
        m_mwBorderRetryTimer = 0;
        return;
    }

    std::string reason;
    if (!CanSwitchClassesNow(reason, true))
    {
        notNow(reason);
        return;
    }

    // The place stood on's picks
    uint8 const placeKey = MWWorlds::SetupKey(world);
    MWServicePick const* primaryPick = nullptr;
    MWServicePick const* secondaryPick = nullptr;
    for (MWServicePick const& pick : m_mwServicePicks)
        if (MWWorlds::SetupKey(pick.world) == placeKey)
        {
            if (IsServicePickPrimary(pick))
                primaryPick = &pick;
            else if (pick.slot == MW_CREATE_SLOT_SECONDARY)
                secondaryPick = &pick;
        }
    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    MWClassId const primaryCls = primaryPick ? MWClassId(primaryPick->world, primaryPick->classId) : MWClassId();
    MWClassId const secondaryCls = secondaryPick ? MWClassId(secondaryPick->world, secondaryPick->classId) : MWClassId();
    // 1C-H: a slot 3 pick says nothing of a Secondary, so one seated beside the picked Primary stays
    bool const seated = primaryPick && primary.cls == primaryCls && (primaryPick->slot == MW_CREATE_SLOT_HELD ||
        (secondaryPick ? (secondary.IsSet() && secondary.cls == secondaryCls) : !secondary.IsSet()));

    if (!primaryPick || seated)
    {
        std::string refusal, outcome;
        if (ChangeClassMatrixAttributes(values.role, values.secondaryRole, values.alignment, &refusal, &outcome, MW_SERVICE_PICK_LAND))
            return;
        valuesRefused(MW_SERVICE_PICK_LAND, Acore::StringFormat("the values were refused: {}", refusal));
        return;
    }

    MWClassSwitchRequest request;
    request.primary = primaryCls;
    request.primaryKey = GetServicePickKey(m_mwClassSet, primaryCls);
    if (secondaryPick)
    {
        request.secondary = secondaryCls;
        request.secondaryKey = GetServicePickKey(m_mwClassSet, secondaryCls);
    }
    request.matrixChange = true;
    request.landsMatrixValues = true;
    request.bothSlots = true;
    request.role = values.role;
    request.secondaryRole = values.secondaryRole;
    request.alignment = values.alignment;
    request.placeWorld = world;
    request.placePlane = plane;
    request.servicePick = MW_SERVICE_PICK_LAND;
    request.border = _IsServicePickBorder(MW_SERVICE_PICK_LAND);
    if (RequestChangesPrimary(request, primary) && !_CanChangePrimaryClassNow(reason, true))
    {
        notNow(reason);
        return;
    }
    std::string refusal;
    bool begun = false;
    {
        BorderChatQuietScope const borderChat(this, true);
        begun = BeginClassSwitch(request, 0, &refusal);
    }
    if (begun)
    {
        LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}) on map {}: the service pick lands by a class switch: Primary {}, Secondary {}, values {}",
            GetName(), GetGUID().GetCounter(), mapId, GetSwitchClassText(primaryCls), secondaryPick ? GetSwitchClassText(secondaryCls) : std::string("none"), valuesText);
        m_mwBorderRetryTimer = MW_SERVICE_PICK_BACKOFF_MS[std::min<uint8>(m_mwBorderAttempts, 3)];
        if (m_mwBorderAttempts < 255)
            ++m_mwBorderAttempts;
        return;
    }
    backOff(Acore::StringFormat("the engine said no: {}", refusal));
}

// MW-DEV 18.27 1C (M1): the landing's extras, in the transaction that lands the values (a switch's transaction 2, or ChangeClassMatrixAttributes's):
// MW_SERVICE_PICK_LAND writes a record for each picked class not held (as InitClassSetAtCreate's new records), and each place not stood on gets its
// picks as its remembered set (mw_character_world_set, the physical plane; the border seats it on arrival).  Both modes delete the pick rows.  What is
// written is kept for _OnServicePickLanded, which takes it into memory after the commit.
// 1C-H: a slot 3 pick (worlds 1 and 2) is its world's Primary there too; a row that already has that Primary is left as it is, its Secondary with it.
// Its new record is NATIVE, as creation's held one; slots 1 and 2 get no mark (their first activation gives the start outfit or items and marks them).
// An EverQuest Primary that goes to a remembered set gets no record: the arrival's switch makes it, since a class with one is no first time (F2)
void Player::_AppendServicePickLanding(CharacterDatabaseTransaction trans, uint8 servicePick)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    m_mwServicePickRows.clear();
    m_mwServicePickRecords.clear();
    if (servicePick == MW_SERVICE_PICK_LAND)
    {
        uint32 const createdAt = uint32(GameTime::GetGameTime().count());   // as PlayerClassSet.cpp's GetClassRecordCreationTime
        uint8 const placeKey = MWWorlds::SetupKey(MapWorlds::GetWorldOfMap(GetMapId()));
        for (MWServicePick const& pick : m_mwServicePicks)
        {
            MWClassId const cls(pick.world, pick.classId);
            bool held = false;
            for (MWClassRecordRow const& row : m_mwClassSet.records)
                if (row.world == cls.world && row.classId == cls.id)
                    held = true;
            if (held || (pick.slot == MW_CREATE_SLOT_PRIMARY && cls.world != MW_WORLD_AZEROTH && MWWorlds::SetupKey(cls.world) != placeKey))
                continue;
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_NEW);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, cls.world);
            stmt->SetData(2, uint32(cls.id));
            stmt->SetData(3, cls.id);
            stmt->SetData(4, GetNewClassStartLevel(cls));
            stmt->SetData(5, createdAt);
            trans->Append(stmt);
            if (pick.slot == MW_CREATE_SLOT_HELD)
                AppendClassFlags(trans, lowGuid, cls.world, cls.id, MW_CHARACTER_CLASS_FLAG_NATIVE);
            MWActiveClass slot;
            slot.cls = cls;
            slot.key = cls.id;
            m_mwServicePickRecords.push_back(slot);
        }
        std::vector<uint8> keys;
        for (MWServicePick const& pick : m_mwServicePicks)
        {
            uint8 const key = MWWorlds::SetupKey(pick.world);
            if (key != placeKey && std::find(keys.begin(), keys.end(), key) == keys.end())
                keys.push_back(key);
        }
        for (uint8 key : keys)
        {
            MWWorldSetRow row;
            row.world = key;
            row.plane = MAP_PLANE_PHYSICAL;
            bool heldSlot = false;
            for (MWServicePick const& pick : m_mwServicePicks)
            {
                if (MWWorlds::SetupKey(pick.world) != key)
                    continue;
                MWClassId const cls(pick.world, pick.classId);
                if (IsServicePickPrimary(pick))
                {
                    row.primary = cls;
                    row.primaryKey = GetServicePickKey(m_mwClassSet, cls);
                    heldSlot = pick.slot == MW_CREATE_SLOT_HELD;
                }
                else if (pick.slot == MW_CREATE_SLOT_SECONDARY)
                {
                    row.secondary = cls;
                    row.secondaryKey = GetServicePickKey(m_mwClassSet, cls);
                }
            }
            if (!row.primary.IsSet())
                continue;
            if (MWWorldSetRow const* stored = heldSlot ? GetWorldSetRow(key, MAP_PLANE_PHYSICAL) : nullptr)
                if (stored->primary == row.primary && stored->primaryKey == row.primaryKey)
                    continue;   // the class was kept: the row, its Secondary with it, stays
            _AppendWorldSetRow(trans, row);
            m_mwServicePickRows.push_back(row);
        }
    }
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_SERVICE_PICKS);
    stmt->SetData(0, lowGuid);
    trans->Append(stmt);
}

// MW-DEV 18.27 1C: the landing's transaction committed (or, matrix-only, was queued with the save): memory takes the records and the remembered
// sets, the picks are gone, and one line names the path taken (review N3)
void Player::_OnServicePickLanded(uint8 servicePick, char const* path, std::string const& valuesText)
{
    std::string rowsText;
    for (MWWorldSetRow const& row : m_mwServicePickRows)
    {
        _SetWorldSetRow(row);
        rowsText += Acore::StringFormat(" ({}: {}{})", uint32(row.world), GetSwitchClassText(row.primary), row.secondary.IsSet() ? " + " + GetSwitchClassText(row.secondary) : "");
    }
    std::string recordsText;
    for (MWActiveClass const& slot : m_mwServicePickRecords)
    {
        // A record made here is of a class the character never had: at its start level, as the transaction wrote it.  _GetOrAddClassRecord would take
        // it for a class of the old character at the login that makes the class set (no mw_character row yet) and give it the character's level
        bool const isNewRecord = !GetClassRecord(slot.cls.world, slot.key);
        MWClassRecordRow& record = _GetOrAddClassRecord(slot);
        if (isNewRecord)
        {
            record.level = GetNewClassStartLevel(slot.cls);
            record.xp = 0;
        }
        for (MWServicePick const& pick : m_mwServicePicks)
            if (pick.slot == MW_CREATE_SLOT_HELD && MWClassId(pick.world, pick.classId) == slot.cls)
                record.flags |= MW_CHARACTER_CLASS_FLAG_NATIVE;     // as the transaction wrote it
        recordsText += " " + GetSwitchClassText(slot.cls);
    }
    LOG_INFO("server.mwclass", "Player::_UpdateBorderArrival: player {} ({}): the service picks {} by {}; values {}; records made:{}; remembered sets:{}", GetName(),
        GetGUID().GetCounter(), servicePick == MW_SERVICE_PICK_LAND ? "landed" : "were given up", path, valuesText, recordsText.empty() ? " none" : recordsText, rowsText.empty() ? " none" : rowsText);
    _ReleaseServicePickForm();
    m_mwServicePicks.clear();
    m_mwServicePickRows.clear();
    m_mwServicePickRecords.clear();
    m_mwServicePickFirstTryMS = 0;
    m_mwServicePickLastRefusal.clear();
    m_mwServicePickGiveUpRefusedMS = 0;
    m_mwBorderAttempts = 0;
    m_mwBorderRetryTimer = 0;
}
