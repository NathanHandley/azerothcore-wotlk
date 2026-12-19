/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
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

// MergedWorlds core transmog (MWDevNotes research 20 Revision 1; the 66e design E:\MW\mw-dev4\scratch\lane\66e-DESIGN.md Rev 2, sections 2 and
// 5.1-5.2; built by chunk 66c): the world appearance handler (E15), its registry, the stock-slot handler the core ships, and the value types that
// 66c, 66d and 66e share.  Light on purpose: Player.h includes it.  A look slot is an EQUIPMENT_SLOT_* in every world (E8).

#ifndef _MW_APPEARANCE_H
#define _MW_APPEARANCE_H

#include "Define.h"
#include <string>

class ByteBuffer;
class Item;
class Player;
struct ItemTemplate;

#define MW_APPEARANCE_SLOTS                 19                   // EQUIPMENT_SLOT_END (static_assert in MWAppearance.cpp): a look slot is an EQUIPMENT_SLOT_* (E8)
#define MW_OUTFITS_PER_WORLD                20                   // Q15
#define MW_OUTFIT_NAME_MAX                  31                   // Q15 (letters; the column is VARCHAR(31) utf8mb4)
#define MW_OUTFIT_INDEX_FIRST_FREE          255                  // 0x554's index: the lowest free one (66e design 7.2)
#define MW_TRANSMOG_LIST_PAGE_MAX           60                   // 0x551 mode 0's count (7.2)
#define MW_TRANSMOG_LIST_SEARCH_MAX         40                   // 0x551 mode 0's search, characters (7.2); a longer one is cut
#define MW_TRANSMOG_LIST_MORE_MAX           4                    // 0x552's more names per folded row (E7, D807)
#define MW_TRANSMOG_STATUS_MAX              32                   // 0x551 mode 1's n (E20)
#define MW_LOOK_KEY_ROBE                    0x80000000u          // the default key's robe bit (E4)
#define MW_APPEARANCE_ALL_SLOTS             ((1u << MW_APPEARANCE_SLOTS) - 1)
// MW-DEV 66e-1 (E16, D805): the slots whose look needs a worn item to show (main hand, off hand, ranged); every other look slot shows with nothing worn
#define MW_LOOK_WEAPON_SLOTS                ((1u << 15) | (1u << 16) | (1u << 17))
#define MW_TRANSMOG_STATE_RESYNC_MS         250                  // E23, Rev 2 S3: at most one 0x550 per 250 ms window after a dropped or refused request
// MW-DEV 66i-Q1 (round 36): a GetPreviewValue answer meaning "this world's body draws nothing in this slot for this item" (0 still means "use Item.dbc").
// Sent only in 0x550's worn rows: an applied or outfit row answered with it is sent as 0, with an ERROR line (applied looks are offered looks)
#define MW_TRANSMOG_PREVIEW_NONE            0xFFFFFFFFu

// MW-DEV 66e-1 (66e design Rev 2 S2, R11): the visible fields follow a shown Midgard identity (E13).  If P19 finds the client hangs a WoW item model on the
// sprite from those fields, set this to false: the fields then carry Azeroth's looks under a sprite (Rev 0), with no other change
constexpr bool MW_LOOK_FIELDS_FOLLOW_MIDGARD = true;

// MW-DEV 66e-1 (Lane Core's ruling on E13 vs P8; D711): Player::GetLookFieldWorld's answer while a world with no transmog BY DESIGN is shown (Primal Earth,
// the hero's costume only): the visible fields carry the worn items with no look of any world, and no viewer is given another world's look (nothing
// to swap: 18.32b's "hide" must not paint Azeroth's applied looks on a hero).  Midgard with mod-rowow off is not this: it stays Azeroth (E13)
#define MW_LOOK_FIELD_WORLD_NONE            0xFF

// mw_character_appearance_learned.source (E2; research 20 section 5)
enum MWAppearanceSource : uint8
{
    MW_APPEARANCE_SOURCE_BOUND              = 0,    // the item became untradable while the character held it (D801)
    MW_APPEARANCE_SOURCE_QUEST              = 1,    // a reward of a quest it completed, chosen or not (D709)
    MW_APPEARANCE_SOURCE_IMPORTED           = 2,    // shown or saved in mod-transmog (D808; 66j)
    MW_APPEARANCE_SOURCE_QUEST_HISTORY      = 3,    // a reward of a quest rewarded before the go-live (the first-login pass, D803)
    MW_APPEARANCE_SOURCE_OWNED_AT_GOLIVE    = 4,    // a bound item owned at the go-live (the first-login pass, D803)
    MW_APPEARANCE_SOURCE_CONSUMED           = 5,    // consumed (66d)
    MW_APPEARANCE_SOURCE_GM                 = 6,    // .appearance learn
    // 7 is reserved and never written: it was "worn costume piece at the conversion" (D723, void)
    // MW-DEV 66c2 (G10, O-328 "b", amending D808): an entry of the account's mod-transmog collection, copied once at the go-live to every character
    // of the account that existed at the import.  Written only by 66j's one-time import, never by 66c code.  A character's own source always wins:
    // an own learn (MWAppearance::IsOwnSource) of an entry held as 8 replaces the source silently and keeps learned_at; 8 never replaces anything.
    // Every reader treats 8 as learned
    MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT   = 8,
    MAX_MW_APPEARANCE_SOURCES               = 9
};

// One learned appearance in memory (66c): the row's columns other than the key
struct MWLearnedAppearance
{
    uint32 learnedAt = 0;               // unix time; the list's "newest first"
    uint8 source = MW_APPEARANCE_SOURCE_BOUND;
};

struct MWAppliedLook                                             // (66g A4b)
{
    uint32 item = 0;                    // item_template entry; 0 with hidden
    bool hidden = false;                // D804: draw nothing in this slot
    bool IsSet() const { return item != 0 || hidden; }
};

enum MWLookOp : uint8                                            // one slot's change, 0x553 and the GM tool
{
    MW_LOOK_OP_SET      = 0,            // show item
    MW_LOOK_OP_CLEAR    = 1,            // the worn item again (the row goes)
    MW_LOOK_OP_HIDE     = 2             // D804
};
struct MWLookChange { uint8 slot = 0; uint8 op = MW_LOOK_OP_CLEAR; uint32 item = 0; };

enum MWLookChangeCause : uint8                                   // for the hook and the log
{
    MW_LOOK_CAUSE_APPLY = 0, MW_LOOK_CAUSE_OUTFIT = 1, MW_LOOK_CAUSE_GM = 2
};

// MW-DEV 66e-2 (66e design 7.2 E21, D707; PLAN-66e2 D4-D6): one saved outfit of one world.  slots[s] is the look of a slot the outfit NAMES (namedMask
// bit s: set or hidden); every other slot of the world's slot mask is cleared when the outfit is worn (D707)
struct MWOutfit
{
    uint8 world = 0;
    uint8 index = 0;                    // 0 .. MW_OUTFITS_PER_WORLD - 1
    std::string name;                   // 1-31 characters (Q15), unique per world without case
    uint32 icon = 0;                    // an item entry; 0: the first named slot's
    MWAppliedLook slots[MW_APPEARANCE_SLOTS];
    uint32 namedMask = 0;
};

enum MWOutfitUseSource : uint8                                   // 0x555's source (E21)
{
    MW_OUTFIT_SOURCE_WINDOW = 0,        // the window, any world's tab (D810): an apply
    MW_OUTFIT_SOURCE_ACTION = 1         // an action button or macro: refused for a world that is not the shown one
};

// Research 20 (D806, D807, D801; 66e design E15): what a world's transmog is.  One per world, registered with MWAppearance::RegisterHandler from
// OnAfterConfigLoad (or the core's own startup for Azeroth) and never replaced.  A world with no handler has no transmog: no slots, nothing offered,
// every request for it refused (Primal Earth, D711; a world whose module is off).  Unless said otherwise a function is a pure lookup over data the
// handler builds once at startup and never changes after: any thread, no lock.  slot is an EQUIPMENT_SLOT_* (E8)
class AC_GAME_API MWAppearanceHandler
{
public:
    virtual ~MWAppearanceHandler() = default;

    virtual char const* GetName() const = 0;
    // The look slots this world has, bit s = EQUIPMENT_SLOT s.  A constant
    virtual uint32 GetSlotMask() const = 0;
    // The slots of this world the template can be drawn in (a subset of GetSlotMask); 0: no look in this world.  The only "can it draw here"
    // test the core makes (D725): no class, armor type, weapon type, level or quality test
    virtual uint32 GetItemSlotMask(ItemTemplate const* proto) const = 0;
    // Two templates with the same key in the same slot draw the same (E4).  Asked only for a slot in GetItemSlotMask(proto).  Default: E4's Azeroth key
    // (DisplayInfoID, with MW_LOOK_KEY_ROBE set for INVTYPE_ROBE)
    virtual uint32 GetLookKey(ItemTemplate const* proto, uint8 slot) const;
    // The other slots this look draws over when applied in slot (a multi-position headgear: D706); never slot itself.  Default 0
    virtual uint32 GetCoveredSlotMask(ItemTemplate const* /*proto*/, uint8 /*slot*/) const { return 0; }
    // Whether this character may apply the look now, and see it offered: Midgard's weapon look only where the job has a sprite for the type (D807,
    // Q21).  Asked by the apply, the outfit use and the list.  The player's own thread; memory only.  Default true
    virtual bool IsLookOfferedTo(Player const* /*player*/, ItemTemplate const* /*proto*/, uint8 /*slot*/) const { return true; }
    // D801: the item is untradable by its own world's rules (mod-rowow: the RO NoTrade family), so it is learned when stored.  Asked only of the
    // handler of the item's own world (ItemTemplate::World), by 66c's store and first-login pass and 66d's test.  The player's thread; memory only.
    // Default false (the WoW binding flags decide)
    virtual bool IsUntradable(Item const* /*item*/) const { return false; }
    // The slot's name in the chat line and the list ("Upper Headgear").  nullptr: the stock slot name.  A constant
    virtual char const* GetSlotName(uint8 /*slot*/) const { return nullptr; }
    // 66b P7/P8 (E19): what a client cell needs to preview this look on this world's body.  0: none (the client uses Item.dbc).  The player's
    // thread; memory only.  66i-Q1: also asked for the WORN item of each of the world's look slots (0x550 v2's worn rows), where the item may be one
    // the world never offers as a look; MW_TRANSMOG_PREVIEW_NONE there means this body draws nothing for it (allowed in worn rows only)
    virtual uint32 GetPreviewValue(Player const* /*player*/, ItemTemplate const* /*proto*/, uint8 /*slot*/) const { return 0; }
    // E19: the body this world's previews dress.  Appended to 0x550 as a length-prefixed blob, at most 32 bytes (more is cut and logged).  Nothing:
    // the client shows "Shown when you are in <world>" (D815 step 3).  The player's thread; memory only
    virtual void BuildPreviewBody(Player const* /*player*/, ByteBuffer& /*out*/) const { }

    // The applied looks of this world changed for this character (E17; 66e calls it: see the design's 5.1 for when, and when never).  Memory only: no
    // database, no class switch, no MWAppearance or ApplyLooks call
    virtual void OnAppliedLooksChanged(Player* /*player*/, uint32 /*changedSlots*/, uint8 /*cause*/) { }
};

// Research 20 section 3.1 (D704, D806; 66e design 5.2): the stock inventory-type table.  Types 29, 31 and anything above 28 are never looks; a
// two-handed look is not offered for the off hand; a Midgard-world item is never a stock-slot look (Q-L6).  With offersForeignArmor false, an item of
// another world is offered only in the hand slots (D806: no WoW armor on Norrath; weapons and held items still are).  The key is E4's; no preview
class AC_GAME_API MWStockSlotAppearanceHandler : public MWAppearanceHandler
{
public:
    MWStockSlotAppearanceHandler(uint8 world, uint32 slotMask, bool offersForeignArmor);

    char const* GetName() const override;
    uint32 GetSlotMask() const override { return _slotMask; }
    uint32 GetItemSlotMask(ItemTemplate const* proto) const override;

    [[nodiscard]] uint8 GetWorld() const { return _world; }

private:
    uint8 _world;
    uint32 _slotMask;
    bool _offersForeignArmor;
};

// D801's delay (66c review S1): a scope in which the core binds an item first and sets its loot-trade or refund flag after (StoreNewItem, the
// vendor's purchase).  Every Player::LearnBoundAppearance inside it only notes the item's guid; when the last such scope of the player ends, each
// noted item is found again by guid (an item destroyed or moved away meanwhile is simply not found) and judged against its flags as they are then.
// Released on every path out of the scope.  The player's own thread
class AC_GAME_API MWBoundLearnHold
{
public:
    explicit MWBoundLearnHold(Player* player);
    ~MWBoundLearnHold();
    MWBoundLearnHold(MWBoundLearnHold const&) = delete;
    MWBoundLearnHold& operator=(MWBoundLearnHold const&) = delete;

private:
    Player* _player;
};

namespace MWAppearance
{
    // MW-DEV 66d D9 (rig only): .mwdebug consumecrash arms the next consume to abort the process after the item is destroyed and the transaction is
    // built, before the commit (the crash test of research 20.10).  Armed only on a self-test server (the command checks MW.SelfTest.Enable)
    void SetConsumeCrashArmed(bool armed);
    bool IsConsumeCrashArmed();
    // Startup only, before any session exists (OnAfterConfigLoad; a config reload calls it again with the same pointer: a no-op).  A second,
    // different handler for a world is refused with an error line, and so is any handler for Primal Earth (D711).  Read only after: any thread.
    // World 0 (Azeroth) is the core's own and always registered
    AC_GAME_API void RegisterHandler(uint8 world, MWAppearanceHandler* handler);
    AC_GAME_API MWAppearanceHandler* GetHandler(uint8 world);                 // nullptr: no transmog in this world
    AC_GAME_API uint32 GetLookWorldMask(ItemTemplate const* proto);           // bit w: a look in world w (some handler's GetItemSlotMask != 0)
    AC_GAME_API std::string GetSlotName(uint8 world, uint8 slot);             // the handler's, else the stock name ("Chest")
    // MW-DEV 66e-1 (PLAN-66e1 D5, ADD 3; rig only): on a self-test server (MW.SelfTest.Enable = 1 at startup), stock-slot stand-in handlers for Midgard
    // (slots 0, 1, 2, 14, 15, 16) and Norrath (D705's 11 slots) where no module registered one, so the core's apply, shown world and per-viewer look can
    // be proven with mod-rowow and mod-everquest's handlers not built yet.  Each never offers a poor-quality item (P6's IsLookOfferedTo row), logs
    // its OnAppliedLooksChanged calls (P10's counter) and is named in
    // one INFO line at registration.  Called once at startup (World::SetInitialWorldSettings), after every module's OnAfterConfigLoad, so a real
    // handler always wins and none is ever refused; a config reload never calls it again.  selfTest false: nothing registered, one INFO line says so
    AC_GAME_API void RegisterSelfTestStandIns(bool selfTest);
    // The OnAppliedLooksChanged calls the stand-ins counted (P10), for .appearance show; 0 on a server without them
    AC_GAME_API uint32 GetStandInHookCalls(uint8 world);
    // 66c2: the source's name for logs and .appearance list ("bound", ..., "reserved" for 7, "account import" for 8; "unknown" past MAX)
    AC_GAME_API char const* GetSourceName(uint8 source);
    // 66c2 (O-328): a character's own learn, the sources 66c and 66d write as a learn (0, 1, 3, 4, 5, 6); only these replace a held 8.  Not 2
    // (66j's import), 7 (reserved) or 8
    inline bool IsOwnSource(uint8 source)
    {
        return source < MAX_MW_APPEARANCE_SOURCES && source != MW_APPEARANCE_SOURCE_IMPORTED && source != 7 && source != MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT;
    }
    // The look index's key (66e design 2.3): (world << 40) | (slot << 32) | lookKey
    inline uint64 MakeLookIndexKey(uint8 world, uint8 slot, uint32 lookKey) { return (uint64(world) << 40) | (uint64(slot) << 32) | uint64(lookKey); }
}

#endif
