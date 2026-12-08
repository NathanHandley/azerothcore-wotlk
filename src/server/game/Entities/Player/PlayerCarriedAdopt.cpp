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

// MergedWorlds chunk W2a (research 19 section 5 row W2 as amended by R2.7, D588 step 2; the W2 contract, Lane RO's W3b-PLAN.md section 2 with addendum
// D1-D3; scratch\sW2 PLAN.md sections 2 and 9, DESIGN-CHECK.md's "Final W2a header").  A module's items into a class's carried inventory (the adoption,
// W2.4) and the rows of a class inventory that is not loaded (W2.7a).
//
// W2a declares the adoption with its final signatures (Player.h) and stubs it: Prepare refuses WAIT "the adoption is not built yet (W2b)" with an empty
// plan, so a caller keeps its flag and nothing is lost; Append and Finish refuse a plan Prepare did not accept (design check N3).  W2b implements the three
// bodies here, with file-local helpers only (design check S6: W2b adds no Player.h declaration).
//
// Threads: the player's own (mod-rowow calls from its session update: the world thread with the maps idle).  The flushes and reads block that thread.

#include "DatabaseEnv.h"
#include "Log.h"
#include "MWClasses.h"
#include "Player.h"
#include "PlayerClassInventoryRows.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldSession.h"

using MWClassInventoryRows::AppendSwitchRowLock;
using MWClassInventoryRows::ClassInventoryRow;
using MWClassInventoryRows::ReadClassInventoryRows;

// W2.4 (contract change 4): the switch's row lock, for a caller's transaction (first in it).  The same statement as every class switch transaction, so a
// caller's commit orders with the switch's and the dormant mail's
void Player::AppendCarriedRowLock(CharacterDatabaseTransaction trans) const
{
    AppendSwitchRowLock(trans, GetGUID().GetCounter());
}

// W2.4 step 1.  W2a: a stub.  W2b implements it (PLAN.md section 3.1: the checks, the mode LOADED or ROWS, the flush, the item reads, the compare
// with memory, the places, the objects loaded into the plan).  Until then every call is refused WAIT with nothing read or changed and the plan empty
bool Player::PrepareAdoptClassInventoryItems(MWClassId cls, std::vector<MWClassInventoryAdoptItem> const& items, MWClassInventoryAdoptPlan& plan, std::string* refusal)
{
    plan = MWClassInventoryAdoptPlan();
    plan.cls = cls;
    plan.refusal = MW_ADOPT_WAIT;
    plan.preparedAtMS = getMSTime();
    plan.className = sMWClassMgr->GetClassName(cls);
    std::string const text = "the adoption is not built yet (W2b)";
    LOG_INFO("server.mwclass", "Player::PrepareAdoptClassInventoryItems: player {} ({}): class ({}, {}) {} not adopted, nothing changed: {} ({} items listed)", GetName(),
        GetGUID().GetCounter(), uint32(cls.world), uint32(cls.id), plan.className, text, uint32(items.size()));
    if (refusal)
        *refusal = text;
    return false;
}

// W2.4 step 2.  Design check N3: a plan Prepare did not accept (refused, or never prepared) appends nothing, with one error line.  W2a: every plan is
// such a plan (the stub never accepts one); W2b writes the accepted plan's rows below the guard
void Player::AppendAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan, CharacterDatabaseTransaction /*trans*/)
{
    if (plan.refusal != MW_ADOPT_OK || plan.mode == MW_ADOPT_MODE_NONE)
    {
        LOG_ERROR("entities.player", "Player::AppendAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was not accepted by Prepare (refusal {}, mode {}); "
            "nothing appended", GetName(), GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className, uint32(plan.refusal), uint32(plan.mode));
        return;
    }
    // W2b: the rows of the placed items, the no-room mails.  Not reached in W2a
    LOG_ERROR("entities.player", "Player::AppendAdoptClassInventoryItems: player {} ({}): the adoption is not built yet (W2b); nothing appended", GetName(),
        GetGUID().GetCounter());
}

// W2.4 step 3.  Design check N3, as Append
void Player::FinishAdoptClassInventoryItems(MWClassInventoryAdoptPlan& plan)
{
    if (plan.refusal != MW_ADOPT_OK || plan.mode == MW_ADOPT_MODE_NONE)
    {
        LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): class ({}, {}) {}: the plan was not accepted by Prepare (refusal {}, mode {}); "
            "nothing done", GetName(), GetGUID().GetCounter(), uint32(plan.cls.world), uint32(plan.cls.id), plan.className, uint32(plan.refusal), uint32(plan.mode));
        return;
    }
    // W2b: LOADED: the objects to their places, the mails into memory; ROWS: the log line.  Not reached in W2a
    LOG_ERROR("entities.player", "Player::FinishAdoptClassInventoryItems: player {} ({}): the adoption is not built yet (W2b); nothing done", GetName(),
        GetGUID().GetCounter());
}

// W2.7a (the contract's reverse direction: mod-rowow's unlink, swap and reset).  The gate is "not loaded" (W2.2), never "not in a slot": an inventory can
// stay loaded under a class that left its slot.  The read is the dormant mail's strict one: one bad row refuses the class whole (a GM repairs the row)
bool Player::ReadUnloadedClassInventoryRows(MWClassId cls, std::vector<MWClassInventoryRow>& rows, std::string* refusal)
{
    rows.clear();
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    auto refuse = [&](std::string const& text)
    {
        LOG_INFO("server.mwclass", "Player::ReadUnloadedClassInventoryRows: player {} ({}): class ({}, {}) {}: not read: {}", GetName(), lowGuid, uint32(cls.world),
            uint32(cls.id), sMWClassMgr->GetClassName(cls), text);
        if (refusal)
            *refusal = text;
        rows.clear();
        return false;
    };

    // Fix batch SW2 (the gate of addendum C-3, W2.3's): in the world, not while loading, leaving or being teleported.  A class whose rows the login has
    // read but not yet loaded, or that logout has unloaded, would read as "not loaded"
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout())
        return refuse("the character is entering or leaving the world");
    if (IsBeingTeleported())
        return refuse("the character is being teleported");
    if (!m_mwClassSet.loaded || !cls.IsSet())
        return refuse("no class set");
    if (!sMWClassMgr->GetClassInfo(cls))
        return refuse("not a class of the registry");
    uint8 const inventory = GetCarriedInventoryOfClass(cls);
    if (inventory != MW_CARRIED_INVENTORY_COUNT)
        return refuse(Acore::StringFormat("the class inventory is loaded (inventory {})", uint32(inventory)));
    if (IsClassSwitchPending() || IsProfileSwapReloading())
        return refuse("a class switch is waiting or running");
    uint32 key = 0;
    if (!GetClassInventoryKey(cls, key))
        return refuse("its key cannot be told (two or more records of the class)");

    // Everything queued for the character before this is written (one CharacterDatabase worker: World.cpp refuses more)
    {
        CharacterDatabaseTransaction flushTrans = CharacterDatabase.BeginTransaction();
        AppendSwitchRowLock(flushTrans, lowGuid);
        CharacterDatabase.AsyncCommitTransaction(flushTrans).m_future.wait();
    }

    std::vector<ClassInventoryRow> read;
    std::string problem;
    if (!ReadClassInventoryRows(lowGuid, cls.world, key, read, problem))
        return refuse(problem);
    for (ClassInventoryRow const& row : read)
        if (_IsItemGuidLoadedAnywhere(row.item))
            return refuse(Acore::StringFormat("item {} is loaded in memory", row.item));

    rows.reserve(read.size());
    for (ClassInventoryRow const& row : read)
    {
        MWClassInventoryRow out;
        out.itemGuid = row.item;
        out.bagGuid = row.bag;
        out.slot = row.slot;
        out.itemEntry = row.entry;
        rows.push_back(out);
    }
    LOG_INFO("server.mwclass", "Player::ReadUnloadedClassInventoryRows: player {} ({}): class ({}, {}) {} key {}: {} rows read", GetName(), lowGuid, uint32(cls.world),
        uint32(cls.id), sMWClassMgr->GetClassName(cls), key, uint32(rows.size()));
    return true;
}

// W2.7a: the rows by item guid AND (guid, world, class_key), into the caller's transaction (its row lock first).  Nothing in memory: the inventory is
// not loaded.  A loaded inventory, or a key that cannot be told, appends nothing (one error line): its rows are written by the saves
void Player::AppendDeleteUnloadedClassInventoryRows(MWClassId cls, std::vector<ObjectGuid::LowType> const& itemGuids, CharacterDatabaseTransaction trans)
{
    ObjectGuid::LowType const lowGuid = GetGUID().GetCounter();
    // Fix batch SW2: ReadUnloadedClassInventoryRows' gate (C-3); out of it, nothing appended (one error line)
    if (!IsInWorld() || !GetSession() || GetSession()->PlayerLoading() || GetSession()->PlayerLogout() || IsBeingTeleported())
    {
        LOG_ERROR("entities.player", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}): the character is entering or leaving the world or "
            "being teleported; nothing appended", GetName(), lowGuid, uint32(cls.world), uint32(cls.id));
        return;
    }
    uint32 key = 0;
    uint8 const inventory = GetCarriedInventoryOfClass(cls);
    if (inventory != MW_CARRIED_INVENTORY_COUNT || !GetClassInventoryKey(cls, key))
    {
        LOG_ERROR("entities.player", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}): {}; nothing appended", GetName(), lowGuid,
            uint32(cls.world), uint32(cls.id), inventory != MW_CARRIED_INVENTORY_COUNT ? Acore::StringFormat("its inventory is loaded (inventory {})", uint32(inventory))
            : std::string("its key cannot be told"));
        return;
    }
    for (ObjectGuid::LowType itemGuid : itemGuids)
    {
        CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_MW_CLASS_INV_ITEM_OF_CLASS);
        stmt->SetData(0, lowGuid);
        stmt->SetData(1, cls.world);
        stmt->SetData(2, key);
        stmt->SetData(3, itemGuid);
        trans->Append(stmt);
    }
    LOG_INFO("server.mwclass", "Player::AppendDeleteUnloadedClassInventoryRows: player {} ({}): class ({}, {}) key {}: {} row deletes appended", GetName(), lowGuid,
        uint32(cls.world), uint32(cls.id), key, uint32(itemGuids.size()));
}
