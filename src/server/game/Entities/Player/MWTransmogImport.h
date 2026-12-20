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

#ifndef _MW_TRANSMOG_IMPORT_H
#define _MW_TRANSMOG_IMPORT_H

#include "Define.h"
#include <string>

// MW-DEV 66j (G10, research 20.8 / T.5, PLAN-66j Rev 2): the one-time import of mod-transmog's three tables into the core transmog tables, at the
// world's start.  Off unless MW.Transmog.ImportLegacy = 1 (the release conf of the go-live realm only).  Realm-wide marker: the
// mw_release_marker row 'g10-transmog-import', written last; a restored pre-release backup has no row and imports again on purpose.
//  - source 2 (MW_APPEARANCE_SOURCE_IMPORTED): each character's own shown (custom_transmogrification.FakeEntry) and saved (sets) looks;
//  - source 8 (MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT): the account's union of the three sources, to every character of the account at the import
//    (soft-deleted ones too), after 2, by INSERT IGNORE (2 wins);
//  - applied looks of worn items: world 0, and world 5 where Norrath's handler draws the slot and the look;
//  - one world-0 outfit per set row (PresetID order, at most 20).
// Entries: remapped (120836 -> 119017; 120413, 120414 dropped), skipped with no template, a Midgard item (ItemTemplate::World, never a handler),
// or no look in any world.  Old tables are only read.  Every write is INSERT IGNORE, so a run cut short is re-run safely.  Synchronous, before
// the realm accepts logins: World::SetInitialWorldSettings, after the takeover (MW_STANDBY_DEFER "core: mod-transmog import")
namespace MWTransmogImport
{
    AC_GAME_API void Run();
    // .appearance importstatus: this process's run, as text (counts, times, or why it did nothing)
    AC_GAME_API std::string const& GetLastStatus();
}

#endif
