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

#include "Chat.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "LFGMgr.h"
#include "Log.h"
#include "MWClasses.h"
#include "MWWorlds.h"
#include "Player.h"
#include "QueryHolder.h"
#include "QueryResult.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "WorldSession.h"
#include <set>

// MergedWorlds class switch engine (MWDevNotes\DESIGN.md section 5, appendix B.3 with B.0's rules).  A character's classes change in the world,
// with no relog, on the live profile swap of PlayerStorage.cpp: the switch is asked for (BeginClassSwitch: checks, then the player's own
// cast), then carried out at the player's next update once the cast went through (_PerformClassSwitch):
//
//   1. the checks again (the character's state, then the world handlers' CanSwitch for every class leaving or entering a slot)
//   2. a flush: an empty transaction holding the character's row lock, waited for, so everything queued for the character is written
//   3. reads, before anything changes: each entering class's record state (new or not), the old and new combinations' parked worn items
//   4. the leaving classes end what they were doing (OnClassDeactivated), and PrepareForProfileSwap (casts, pet, totems, windows)
//   5. transaction 1: the character saved as a logout saves it (waited for)
//   6. transaction 2 (waited for): the import marks, the record (mw_character, the new class's mw_character_class row), each leaving class's
//      owned spells and skills parked, each entering class's put back, the combination's action bars, auras and worn items swapped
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
// never moves.  Stage 3a-2 changes the Secondary only, so the Primary's level, spells, talents, glyphs, quests and pets never move, and the
// Bonus's rows move only when the derived Bonus changes.
//
// Items (DESIGN.md I3, B.1; research 01 section 3d): a mw_character_combo_inventory row means the item is NOT live.  Before anything is parked
// every combo row of an item that is live is deleted; the parking and the restore are plain inserts (never INSERT IGNORE), so a conflict
// fails the switch instead of losing an item; the restored rows are deleted once their items are live; a restored item that cannot be worn
// is mailed by _LoadProfileSwapItems (logged with the reason), except that its required level is not checked (B.0).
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
        ChatHandler(player->GetSession()).SendSysMessage(text);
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

    // Every world with a class in either set gets its handler's OnClassSwitchEnded once
    void NotifyClassSwitchEnded(Player* player, std::vector<SwitchClass> const& oldSet, std::vector<SwitchClass> const& newSet, uint8 outcome)
    {
        std::set<uint8> worlds;
        for (SwitchClass const& cls : oldSet)
            worlds.insert(cls.cls.world);
        for (SwitchClass const& cls : newSet)
            worlds.insert(cls.cls.world);
        for (uint8 world : worlds)
            if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(world))
                handler->OnClassSwitchEnded(player, outcome);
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

    // One parked worn item row of a combination (CHAR_SEL_MW_COMBO_INVENTORY_CHECK)
    struct SwitchComboItem
    {
        uint8 slot = 0;
        ObjectGuid::LowType item = 0;
        bool exists = false;            // An item_instance row
        ObjectGuid::LowType ownerGuid = 0;
        uint32 itemEntry = 0;
        bool isLive = false;            // A character_inventory row
        ObjectGuid::LowType liveGuid = 0;
        uint32 liveBag = 0;
        uint8 liveSlot = 0;
    };

    std::vector<SwitchComboItem> ReadSwitchComboItems(ObjectGuid::LowType lowGuid, SwitchCombo const& combo)
    {
        std::vector<SwitchComboItem> items;
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_MW_COMBO_INVENTORY_CHECK);
        BindSwitchCombo(stmt, 0, lowGuid, combo);
        if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
        {
            do
            {
                Field* fields = result->Fetch();
                SwitchComboItem item;
                item.slot = fields[0].Get<uint8>();
                item.item = fields[1].Get<uint32>();
                item.exists = !fields[2].IsNull();
                item.ownerGuid = fields[2].Get<uint32>();
                item.itemEntry = fields[3].Get<uint32>();
                item.isLive = !fields[4].IsNull();
                item.liveGuid = fields[4].Get<uint32>();
                item.liveBag = fields[5].Get<uint32>();
                item.liveSlot = fields[6].Get<uint8>();
                items.push_back(item);
            } while (result->NextRow());
        }
        return items;
    }

    void AppendSwitchRowLock(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK);
        stmt->SetData(0, lowGuid);
        trans->Append(stmt);
    }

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
}

bool Player::CanSwitchClassesNow(std::string& reason) const
{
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
    else if (InBattleground() || InBattlegroundQueue())
        reason = "You cannot change your class while in a battleground or in the queue for one.";
    // A game identity form (RO, CoH) wears and uses the other game's things, which the switch would park as the class's
    else if (!sScriptMgr->OnPlayerCanUseClassAbilities(const_cast<Player*>(this)))
        reason = "You cannot change your class while you are in another world's form.";
    else
    {
        // Queues are matched on level and role.  A group the dungeon finder already made is left alone
        lfg::LfgState lfgState = sLFGMgr->GetState(GetGUID());
        if (lfgState == lfg::LFG_STATE_ROLECHECK || lfgState == lfg::LFG_STATE_QUEUED || lfgState == lfg::LFG_STATE_PROPOSAL)
            reason = "You cannot change your class while in the dungeon finder queue.";
        else
            return true;
    }
    return false;
}

// The character's state, then the world handlers: each class leaving or entering a slot is put to the handler of its world (and of the other
// side's, when that is another world)
bool Player::_CanSwitchClassSet(MWClassSwitchRequest const& request, std::string& reason)
{
    if (!CanSwitchClassesNow(reason))
        return false;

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
        if (IsSameClass(from, to))
            continue;

        std::set<uint8> worlds;
        if (from.cls.IsSet())
            worlds.insert(from.cls.world);
        if (to.cls.IsSet())
            worlds.insert(to.cls.world);
        for (uint8 world : worlds)
        {
            MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(world);
            if (handler && !handler->CanSwitch(this, from.cls, to.cls, reason))
            {
                if (reason.empty())
                    reason = "You cannot change to that class right now.";
                return false;
            }
        }
    }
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

bool Player::BeginClassSwitch(MWClassSwitchRequest const& request, uint32 castSpellId)
{
    if (!m_mwClassSet.loaded)
    {
        LOG_INFO("server.mwclass", "Player::BeginClassSwitch: player {} ({}) has no class set loaded", GetName(), GetGUID().ToString());
        SendSwitchMessage(this, "Your classes cannot be changed right now.");
        return false;
    }

    MWActiveClass const& primary = GetPrimaryClass();
    MWActiveClass const& secondary = GetSecondaryClass();
    if (request.primary != primary.cls || request.primaryKey != primary.key)
    {
        // Stage 4 switches the Primary
        SendSwitchMessage(this, "Your Primary class cannot be changed.");
        return false;
    }

    std::string targetName = GetSwitchClassText(request.secondary);
    bool isCurrent = request.secondary.IsSet()
        ? (secondary.IsSet() && secondary.cls == request.secondary && secondary.key == request.secondaryKey)
        : !secondary.IsSet();
    if (isCurrent)
    {
        // Picking the class held calls off a change under way
        if (m_mwClassSwitch.pending)
            CancelClassSwitch(true, Acore::StringFormat("You stop changing class, and your Secondary class remains |cff4CFF00{}|r.", targetName));
        else
            SendSwitchMessage(this, Acore::StringFormat("Your Secondary class is already |cff4CFF00{}|r.", targetName));
        return false;
    }

    // Picking the class already being changed to leaves its cast running
    if (m_mwClassSwitch.pending && m_mwClassSwitch.request.secondary == request.secondary && m_mwClassSwitch.request.secondaryKey == request.secondaryKey)
    {
        SendSwitchMessage(this, Acore::StringFormat("You are already changing your Secondary class to |cff4CFF00{}|r.", targetName));
        return false;
    }

    if (castSpellId != 0 && !sSpellMgr->GetSpellInfo(castSpellId))
    {
        LOG_ERROR("entities.player", "Player::BeginClassSwitch: the class change spell {} does not exist, so player {} ({}) cannot change class", castSpellId, GetName(), GetGUID().ToString());
        SendSwitchMessage(this, "Class changes are not available right now.");
        return false;
    }

    std::string reason;
    if (!_CanSwitchClassSet(request, reason))
    {
        SendSwitchMessage(this, reason);
        return false;
    }

    // One change at a time: a new pick replaces the one being cast
    if (m_mwClassSwitch.pending)
        CancelClassSwitch(true, "");

    m_mwClassSwitch = MWClassSwitchState();
    m_mwClassSwitch.pending = true;
    m_mwClassSwitch.castSpellId = castSpellId;
    m_mwClassSwitch.request = request;

    // The cast is the player's own, so it can be refused, pushed back or interrupted like any other
    if (castSpellId != 0)
    {
        SpellCastResult castResult = CastSpell(this, castSpellId, false);
        if (castResult != SPELL_CAST_OK)
        {
            m_mwClassSwitch = MWClassSwitchState();
            LOG_INFO("server.mwclass", "Player::BeginClassSwitch: player {} ({}) could not start the class change cast {} to {}: cast result {}", GetName(), GetGUID().ToString(),
                castSpellId, targetName, uint32(castResult));
            SendSwitchMessage(this, GetSwitchCastFailureText(castResult));
            return false;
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
        NotifyClassSwitchEnded(this, oldSet, requestSet, MW_CLASS_SWITCH_CALLED_OFF);
    }
}

void Player::OnClassSwitchCastLanded(uint32 spellId)
{
    if (m_mwClassSwitch.pending && m_mwClassSwitch.castSpellId != 0 && m_mwClassSwitch.castSpellId == spellId)
        m_mwClassSwitch.castLanded = true;
}

void Player::_UpdateClassSwitch()
{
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

void Player::_PerformClassSwitch()
{
    MWClassSwitchRequest request = m_mwClassSwitch.request;
    m_mwClassSwitch = MWClassSwitchState();

    ObjectGuid::LowType lowGuid = GetGUID().GetCounter();
    MWActiveClass const oldPrimary = GetPrimaryClass();
    MWActiveClass const oldSecondary = GetSecondaryClass();
    std::vector<SwitchClass> oldSet = GetSwitchSet(oldPrimary.cls, oldPrimary.key, oldSecondary.cls, oldSecondary.key);
    std::vector<SwitchClass> newSet = GetSwitchSet(request.primary, request.primaryKey, request.secondary, request.secondaryKey);
    std::string fromName = GetSwitchClassText(oldSecondary.cls);
    std::string toName = GetSwitchClassText(request.secondary);

    // Things can have changed in the moment since the cast finished
    std::string reason;
    if (request.primary != oldPrimary.cls || request.primaryKey != oldPrimary.key)
        reason = "Your Primary class cannot be changed.";
    if (!reason.empty() || !_CanSwitchClassSet(request, reason))
    {
        SendSwitchMessage(this, reason);
        NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF);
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
    std::vector<MWClassId> newClasses;
    for (SwitchClass const& cls : newSet)
        newClasses.push_back(cls.cls);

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

    // 3. Reads, before anything changes.  A class never played under the class system starts as new (the handlers have refused one that has
    // pre-rewrite data still to bring over)
    for (SwitchClass& cls : entering)
    {
        MWClassRecordState state;
        if (!QueryClassRecordState(cls.cls, cls.key, state))
        {
            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not read the record state of class ({}, {}) for player {} ({}); the switch to {} was not made",
                uint32(cls.cls.world), cls.key, GetName(), lowGuid, toName);
            SendSwitchMessage(this, "Your classes could not be changed right now.");
            NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF);
            return;
        }
        cls.firstTime = state.IsNew();
    }

    std::unordered_set<ObjectGuid::LowType> levelExemptItemGuids;
    if (comboChanges)
    {
        // The outgoing combination is active, so it can hold no parked row of an item that is not live (a live one's row is deleted below)
        for (SwitchComboItem const& item : ReadSwitchComboItems(lowGuid, oldCombo))
        {
            if (item.isLive && item.liveGuid == lowGuid)
            {
                LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) has a stale parked row of combination {} for item {} (slot {}), which is live (bag {}, slot {}); the row is dropped",
                    GetName(), lowGuid, oldCombo.ToString(), item.item, uint32(item.slot), item.liveBag, uint32(item.liveSlot));
                continue;
            }
            LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has a parked row of its active combination {} for item {} (entry {}, slot {}, owner {}) that is not in this character's slots; "
                "the switch to {} was refused so the item stays where it is", GetName(), lowGuid, oldCombo.ToString(), item.item, item.itemEntry, uint32(item.slot), item.ownerGuid, toName);
            SendSwitchMessage(this, "Your classes cannot be changed: some of your stored gear needs a game master's attention (it is safe and has been logged).");
            NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF);
            return;
        }

        // The incoming combination's gear has to be this character's and not live anywhere
        for (SwitchComboItem const& item : ReadSwitchComboItems(lowGuid, newCombo))
        {
            if (item.isLive && item.liveGuid == lowGuid)
            {
                LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) has a stale parked row of combination {} for item {} (slot {}), which is live (owner {}, bag {}, slot {}); "
                    "the row is dropped and the item stays where it is", GetName(), lowGuid, newCombo.ToString(), item.item, uint32(item.slot), item.liveGuid, item.liveBag, uint32(item.liveSlot));
                continue;
            }
            // One in another character's slots is refused too: its row cannot be dropped as stale (the item is not this character's to
            // judge), and the plain insert below would fail on it
            if (!item.exists || item.ownerGuid != lowGuid || item.isLive)
            {
                LOG_ERROR("entities.player", "Player::_PerformClassSwitch: player {} ({}) has a parked row of combination {} for item {} (slot {}) that {}; the switch to {} was refused",
                    GetName(), lowGuid, newCombo.ToString(), item.item, uint32(item.slot),
                    !item.exists ? std::string("does not exist") : item.isLive ? Acore::StringFormat("is in the slots of character {}", item.liveGuid) :
                    Acore::StringFormat("belongs to character {}", item.ownerGuid), toName);
                SendSwitchMessage(this, "Your classes cannot be changed: some of your stored gear needs a game master's attention (it is safe and has been logged).");
                NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_CALLED_OFF);
                return;
            }
            levelExemptItemGuids.insert(item.item);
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
    std::string keptAuraList;
    for (uint32 spellId : keepableAuraSpellIds)
    {
        if (!keptAuraList.empty())
            keptAuraList += ",";
        keptAuraList += std::to_string(spellId);
    }

    // 4. What the outgoing classes were doing ends here, as it would at a logout
    for (SwitchClass const& cls : leaving)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
            handler->OnClassDeactivated(this, cls.slot, cls.cls);
    PrepareForProfileSwap();

    // 5. and 6. The character as it stands is saved first, in a transaction of its own, as the logout save always was: a switch that then
    // fails takes nothing the character earned with it.  Waiting on it also waits out everything queued ahead (the pet's own save among
    // them).  Transaction 2 then reads the character tables as its statements run
    bool committed = false;
    if (!IsBeingTeleported())
    {
        CharacterDatabaseTransaction saveTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(saveTrans, lowGuid);
        SaveToDB(saveTrans, false, true);
        if (CharacterDatabase.AsyncCommitTransaction(saveTrans).m_future.get())
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            AppendSwitchRowLock(trans, lowGuid);

            // The import marks (DESIGN.md B.0): the Primary and the outgoing Secondary hold their truth in the live tables, and a class
            // activated for the first time in the new tables
            AppendClassFlags(trans, lowGuid, oldPrimary.cls.world, oldPrimary.key, MW_CHARACTER_CLASS_FLAG_NATIVE);
            if (oldSecondary.IsSet())
                AppendClassFlags(trans, lowGuid, oldSecondary.cls.world, oldSecondary.key, MW_CHARACTER_CLASS_FLAG_NATIVE);

            // The record: mw_character names the new Secondary, which gets its row (its values those `characters` holds now, the row left
            // as it is if there) and, the first time, its mark
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UPS_MW_CHARACTER);
            stmt->SetData(0, lowGuid);
            stmt->SetData(1, m_mwClassSet.role);
            stmt->SetData(2, m_mwClassSet.alignment);
            stmt->SetData(3, request.primary.world);
            stmt->SetData(4, request.primaryKey);
            stmt->SetData(5, request.secondary.IsSet() ? request.secondary.world : uint8(MW_CLASS_WORLD_NONE));
            stmt->SetData(6, request.secondary.IsSet() ? request.secondaryKey : 0u);
            stmt->SetData(7, m_mwClassSet.activeInventory);
            stmt->SetData(8, m_mwClassSet.flags);
            trans->Append(stmt);
            if (request.secondary.IsSet())
            {
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CHARACTER_CLASS_FROM_CHARACTER);
                stmt->SetData(0, request.secondary.world);
                stmt->SetData(1, request.secondaryKey);
                stmt->SetData(2, request.secondary.id);
                stmt->SetData(3, uint32(GameTime::GetGameTime().count()));
                stmt->SetData(4, lowGuid);
                trans->Append(stmt);
            }
            for (SwitchClass const& cls : entering)
                if (cls.firstTime && cls.slot != MW_CLASS_SLOT_BONUS)
                    AppendClassFlags(trans, lowGuid, cls.cls.world, cls.key, MW_CHARACTER_CLASS_FLAG_NATIVE);

            // Each leaving class parks the spells and skills it owns: a copy of the live row, taken out of the live table when no class of
            // the new set owns it
            for (SwitchClass const& cls : leaving)
            {
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SPELLS_OF_CLASS, lowGuid, cls);
                for (PlayerSpellMap::const_iterator itr = m_spells.begin(); itr != m_spells.end(); ++itr)
                {
                    if (itr->second->State == PLAYERSPELL_REMOVED || !sMWClassMgr->ClassOwnsSpell(cls.cls, itr->first))
                        continue;
                    stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_CLASS_SPELL_FROM_LIVE);
                    stmt->SetData(0, cls.cls.world);
                    stmt->SetData(1, cls.key);
                    stmt->SetData(2, lowGuid);
                    stmt->SetData(3, itr->first);
                    trans->Append(stmt);
                    if (sMWClassMgr->GetOwnersAmong(newClasses, itr->first).empty())
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SPELL);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, itr->first);
                        trans->Append(stmt);
                    }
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
                    {
                        stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_SKILL);
                        stmt->SetData(0, lowGuid);
                        stmt->SetData(1, uint16(itr->first));
                        trans->Append(stmt);
                    }
                }
            }

            // Each entering class's parked spells and skills come back, and its parked rows are emptied
            for (SwitchClass const& cls : entering)
            {
                AppendClassStatement(trans, CHAR_INS_MW_LIVE_SPELLS_FROM_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SPELLS_OF_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_INS_MW_LIVE_SKILLS_FROM_CLASS, lowGuid, cls);
                AppendClassStatement(trans, CHAR_DEL_MW_CLASS_SKILLS_OF_CLASS, lowGuid, cls);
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

                // Its auras, remaining time frozen while parked; the kept ones stay on, an item's come back with the item
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, lowGuid, oldCombo);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_AURAS_FROM_LIVE);
                index = 0;
                stmt->SetData(index++, oldCombo.primaryWorld);
                stmt->SetData(index++, oldCombo.primaryKey);
                stmt->SetData(index++, oldCombo.secondaryWorld);
                stmt->SetData(index++, oldCombo.secondaryKey);
                stmt->SetData(index++, lowGuid);
                stmt->SetData(index++, keptAuraList);
                trans->Append(stmt);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_AURAS_NOT_KEPT);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, keptAuraList);
                trans->Append(stmt);
                AppendComboStatement(trans, CHAR_INS_MW_LIVE_AURAS_FROM_COMBO, lowGuid, newCombo);
                AppendComboStatement(trans, CHAR_DEL_MW_COMBO_AURAS_OF_COMBO, lowGuid, newCombo);

                // Its worn items.  A combo row of a live item goes first; then the outgoing gear is parked and taken off, the incoming put on
                // (plain inserts: a conflict fails the switch), and its rows deleted now their items are live
                AppendGuidStatement(trans, CHAR_DEL_MW_COMBO_INVENTORY_OF_LIVE_ITEMS, lowGuid);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_MW_COMBO_INVENTORY_FROM_LIVE);
                index = 0;
                stmt->SetData(index++, oldCombo.primaryWorld);
                stmt->SetData(index++, oldCombo.primaryKey);
                stmt->SetData(index++, oldCombo.secondaryWorld);
                stmt->SetData(index++, oldCombo.secondaryKey);
                stmt->SetData(index++, lowGuid);
                stmt->SetData(index++, uint8(EQUIPMENT_SLOT_END));
                stmt->SetData(index++, uint8(LIGHT_SOURCE_SLOT));
                trans->Append(stmt);
                stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_LIVE_WORN_ITEMS);
                stmt->SetData(0, lowGuid);
                stmt->SetData(1, uint8(EQUIPMENT_SLOT_END));
                stmt->SetData(2, uint8(LIGHT_SOURCE_SLOT));
                trans->Append(stmt);
                AppendComboStatement(trans, CHAR_INS_MW_LIVE_WORN_ITEMS_FROM_COMBO, lowGuid, newCombo);
                AppendGuidStatement(trans, CHAR_DEL_MW_COMBO_INVENTORY_OF_LIVE_ITEMS, lowGuid);
            }

            committed = CharacterDatabase.AsyncCommitTransaction(trans).m_future.get();
        }
    }

    if (!committed)
    {
        // The switch did not reach the database, so the character carries on as it was, with what was ended for the change started again
        LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not commit the switch of player {} ({}) from Secondary {} to {}", GetName(), lowGuid, fromName, toName);
        NotifyClassSwitchEnded(this, oldSet, oldSet, MW_CLASS_SWITCH_NOT_COMMITTED);
        LoadPet();
        SendSwitchMessage(this, "Your classes could not be changed right now.");
        return;
    }
    uint32 switchCommittedMS = getMSTime();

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
            row.level = m_mwClassSet.ownLevel;
            row.xp = GetUInt32Value(PLAYER_XP);
            row.flags = firstTime ? uint32(MW_CHARACTER_CLASS_FLAG_NATIVE) : 0u;
            m_mwClassSet.records.push_back(row);
        }
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].cls = request.secondary;
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY].key = request.secondaryKey;
    }
    else
        m_mwClassSet.slots[MW_CLASS_SLOT_SECONDARY] = MWActiveClass();
    _RecomputeClassSet();
    m_mwClassSet.dirty = false;

    // Read back what a login would read
    std::shared_ptr<CharacterDatabaseQueryHolder> holder = CreateProfileSwapQueryHolder(GetGUID());
    CharacterDatabase.DelayQueryHolder(holder).m_future.wait();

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

    if (!ReloadProfileFromDB(*holder, keptAuraSpellIds, &levelExemptItemGuids))
    {
        // This object still holds the old classes while the database holds the new.  ReloadProfileFromDB stopped it saving; a relog loads the
        // new classes
        LOG_ERROR("entities.player", "Player::_PerformClassSwitch: could not load the switch of player {} ({}) from Secondary {} to {}, so the player was disconnected to pick it up at login",
            GetName(), lowGuid, fromName, toName);
        GetSession()->KickPlayer("MergedWorlds class switch could not be loaded");
        return;
    }

    // 8. The entering classes start, the world modules do their share of a login, and the client is told
    for (SwitchClass const& cls : entering)
        if (MWClassWorldHandler* handler = sMWClassMgr->GetWorldHandler(cls.cls.world))
            handler->OnClassActivated(this, cls.slot, cls.cls, cls.firstTime);
    NotifyClassSwitchEnded(this, oldSet, newSet, MW_CLASS_SWITCH_SWITCHED);
    FinishProfileSwap();

    SendClassSet();
    sScriptMgr->OnPlayerClassSetChanged(this);
    SendSwitchMessage(this, Acore::StringFormat("Your Secondary class is now |cff4CFF00{}|r.", toName));

    // The map this character is on waits while this runs
    LOG_INFO("server.mwclass", "Player::_PerformClassSwitch: player {} ({}) switched Secondary {} to {} in {} ms ({} ms of it saving and switching in the database); {} classes parked, {} activated{}",
        GetName(), lowGuid, fromName, toName, getMSTimeDiff(switchStartMS, getMSTime()), getMSTimeDiff(switchStartMS, switchCommittedMS), uint32(leaving.size()), uint32(entering.size()),
        comboChanges ? Acore::StringFormat(", combination {} to {} ({} worn items restored)", oldCombo.ToString(), newCombo.ToString(), uint32(levelExemptItemGuids.size())) : std::string());
}
