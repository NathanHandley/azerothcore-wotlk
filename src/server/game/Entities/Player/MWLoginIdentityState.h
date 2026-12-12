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

#ifndef _MW_LOGIN_IDENTITY_STATE_H
#define _MW_LOGIN_IDENTITY_STATE_H

#include "Define.h"
#include "MWClasses.h"
#include "Position.h"
#include <string>

// MW-DEV 18.19b (research 18 chunk 18.19; MWDevNotes PLAN s1815 Rev 1 C1, C6 rows b1 and b2; Nathan O-291): what a login by world identity keeps
// on its Player, from LoadFromDB's position override (PlayerLoginIdentity.cpp) to the seat.  The player's own thread (the world thread during the
// load)

constexpr uint8 MW_LOGIN_IDENTITY_PLAIN = 0xFF;     // No identity login: the requested world before LoadFromDB, or none was asked
// MW-DEV 18.19b2 (PLAN Rev 1 S8, S10)
constexpr uint32 MW_LOGIN_IDENTITY_CAP_MS           = 30000;    // Not seated this long after the client is ready: back to S*
constexpr uint32 MW_LOGIN_IDENTITY_CLIENT_WAIT_MS   = 30000;    // The client never says it is ready: the cap starts anyway (the repair's own wait)
constexpr uint32 MW_LOGIN_IDENTITY_REFUSAL_MS       = 2000;     // The ward's refusal line at most this often (a held key repeats the opcode)
constexpr float MW_LOGIN_IDENTITY_CORRECTIVE_YARDS  = 5.0f;     // A seated module's spot this far away (or on another map of the world): teleport

enum MWLoginIdentityStage : uint8
{
    MW_LOGIN_IDENTITY_STAGE_NONE        = 0,    // A plain login (no request, the saved world, its Azeroth/Norrath sibling, or a refused re-check)
    MW_LOGIN_IDENTITY_STAGE_ARMED       = 1,    // The override moved the character to another world's spot; the seat is not settled yet
    MW_LOGIN_IDENTITY_STAGE_RETURNING   = 2,    // Sent back to the saved spot S* (the final-map check, the 30 s cap or step (d)); the ward stays
    MW_LOGIN_IDENTITY_STAGE_SETTLED     = 3     // Seated in the world entered (the ward is off, OnPlayerLoginIdentitySeated ran)
};

struct MWLoginIdentityState
{
    uint8 requestedWorld = MW_LOGIN_IDENTITY_PLAIN;     // Handed over by the LoginQueryHolder before LoadFromDB; taken by the override
    uint8 world = MW_LOGIN_IDENTITY_PLAIN;              // The identity the character logged in as (also a plain sibling login's); PLAIN: none,
                                                        // and again after a refusal or a return to S* (18.19 review S5)
    uint8 askedWorld = MW_LOGIN_IDENTITY_PLAIN;         // The world asked for, kept for the logs and the player's lines after a refusal
    uint8 savedWorld = MW_LOGIN_IDENTITY_PLAIN;         // The world of S* (the plain login's world, as the character list names it)
    uint8 placeWorld = MW_LOGIN_IDENTITY_PLAIN;         // The world of the spot entered (Azeroth/Norrath: the world of the row taken)
    uint8 stage = MW_LOGIN_IDENTITY_STAGE_NONE;
    char const* source = "";                            // "row", "go-back trigger", "start:<step>", for the log

    // S*, the corrected saved spot (PLAN Rev 1 M4): the battleground entry point, a flight's last node, else the saved position
    WorldLocation savedSpot;
    uint16 savedZone = 0;                               // S*'s zone, worked out once on the world thread by the override (18.19 review M1)
    // Where a return to S* goes (18.19 review S3): S* itself, or for S* inside a dungeon or raid its go-back trigger (else the homebind), as the
    // login does for a stored row.  S* stays the row written
    WorldLocation returnSpot;
    bool returnExact = false;                           // MW-DEV A1b: returnSpot is S* (or its go-back trigger), travelled to by its true id; not the homebind
    // The first save writes S*'s position row and S's pair (PLAN I5, M2b), from what was captured after OnPlayerLoadFromDB (the class set and
    // the modules' data are loaded there; the repair has not switched yet)
    bool savedSpotWrite = false;
    bool savedCaptured = false;
    uint8 savedSub = 0;
    bool hasSavedPair = false;
    MWWorldSetRow savedPair;

    std::string pendingLine;                            // Told at the first update in the world (a refused re-check, a fallback)
    bool returnPending = false;                         // Send the character to S* by the stock delayed teleport at the first update in the world
    bool returnStored = false;                          // ... stored: the return is over once no teleport is stored or under way
    bool movedOutAtLogin = false;                       // The stock login moved it on at once (AddPlayerToMap refused): its next arrival goes to S*

    // 18.19b2: the login ward (Player::m_mwLoginWard is its one hot-path bool), from the arrival to the seat, the cap's return, or logout
    bool arrived = false;                               // The login's own arrival happened (SendInitialPacketsAfterAddToMap)
    uint32 wardFlagsAdded = 0;                          // The unit flags the ward set (a flag the character already had stays when it comes off)
    bool clientReady = false;                           // The client set its player up (CMSG_SET_ACTIVE_MOVER), or the wait for it ran out
    uint32 clientWaitMS = 0;
    uint32 capMS = 0;                                   // Time not seated since the client was ready
    uint32 lastRefusalMS = 0;                           // getMSTime of the last refusal line (0: none yet)
    // The map stood on's world and plane, worked out when the map changes (GetWorldOfMap takes a lock: never every tick; review N6)
    uint32 cachedMapId = MAPID_INVALID;
    uint8 cachedMapWorld = 0;
    uint8 cachedMapPlane = 0;
};

#endif
