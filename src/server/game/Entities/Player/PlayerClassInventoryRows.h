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

// MergedWorlds chunk W2a (research 19 section 5 row W2; scratch\sW2 PLAN.md section 4): the class switch's carried inventory row helpers, out of
// PlayerClassSwitch.cpp's anonymous namespace (their bodies unchanged and still there) so that PlayerCarriedAdopt.cpp (W2.4, W2.7a) reads and locks
// exactly as the dormant mail does.  Internal to the game library: not for modules (they use Player::ReadUnloadedClassInventoryRows and
// Player::AppendCarriedRowLock)

#ifndef MW_PLAYER_CLASS_INVENTORY_ROWS_H
#define MW_PLAYER_CLASS_INVENTORY_ROWS_H

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "ObjectGuid.h"
#include <string>
#include <vector>

namespace MWClassInventoryRows
{
    // Stage 9 chunk 9.6 (research 13 section 7.3): one carried inventory row of a class in no slot, as the dormant mail reads it
    struct ClassInventoryRow
    {
        uint32 bag = 0;         // 0, or the item guid of the bag it is in
        uint8 slot = 0;         // bag 0: 19 to 22 a bag place, 23 to 38 a backpack place; else the place in the bag
        uint32 item = 0;
        uint32 entry = 0;
    };

    std::string DescribeClassInventoryPlace(uint32 bag, uint8 slot);
    // Every carried inventory row of the class (CHAR_SEL_MW_CLASS_INV_CHECK), each checked (the item exists, is the character's, is nowhere else; the
    // inventory's own rules).  False with the first problem (the class is refused whole); rows in the read's order.  A blocking read
    bool ReadClassInventoryRows(ObjectGuid::LowType lowGuid, uint8 world, uint32 key, std::vector<ClassInventoryRow>& rows, std::string& problem);
    // CHAR_UPD_MW_CLASS_SWITCH_ROW_LOCK into trans
    void AppendSwitchRowLock(CharacterDatabaseTransaction trans, ObjectGuid::LowType lowGuid);
}

#endif
