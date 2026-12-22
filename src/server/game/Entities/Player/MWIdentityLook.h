/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MW_IDENTITY_LOOK_H
#define MW_IDENTITY_LOOK_H

#include "Define.h"
#include <string>

class Player;

// MergedWorlds 29-L C8 (D1219-D1223, spec 3.7; PLAN-C8 Rev 1): the one module that owns the player's shown identity answers here (mod-rowow).  The
// Ability Link asks it at a Link Trigger to show the trigger's identity while the apparition shows the pair's other one.  Registered with
// MWAbilityLink::RegisterLookProvider from OnAfterConfigLoad.  Every call: the player's own map thread, the player in the world; no database read.
// It may be made inside Spell::prepare, so the module adds and removes no aura here: it marks the change and makes it in the player's update
class MWIdentityLookProvider
{
public:
    virtual ~MWIdentityLookProvider() = default;

    // True while the look can't become world's identity (MW_WORLD_*) now.  shownWorld is then the world of the identity the held look shows,
    // MW_CLASS_WORLD_NONE for neither (a guise, a polymorph); why is for the log.  False: both are left alone.  Changes nothing
    virtual bool IsLookHeld(Player* player, uint8 world, uint8& shownWorld, std::string& why) const = 0;
    // Show world's identity in place of the character's pick, until Restore.  Asked only after IsLookHeld answered false.  The pick is neither changed
    // nor saved.  backstopMs: the module ends it by itself this long from now, should Restore never come.  Asked again with the same world, only the
    // backstop moves
    virtual void ShowIdentity(Player* player, uint8 world, uint32 backstopMs) = 0;
    // Back to the pick.  Harmless when nothing is assumed
    virtual void Restore(Player* player) = 0;
};

#endif
