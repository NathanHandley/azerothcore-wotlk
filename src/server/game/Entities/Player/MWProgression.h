/*
 * MergedWorlds: the Progression summary (MWDevNotes research 35 section 4.2, D1821-D1824; CORE-QUEUE 8c, 35-C1 with O-179's class experience).
 * SMSG_MW_PROGRESSION_SUMMARY (0x57C) carries, for each class the character has, the numbers the Progression screen's rail and the class
 * experience bars show without opening a system: points to spend per system, and progress to the next level.  The core fills kinds 1-3 and
 * the experience of stock-curve classes; modules add their kinds, rows and fields through PlayerScript::OnPlayerProgressionSummary.
 * The frozen layout: MW-DEV scratch\s8c\LAYOUT-0x57C-v1.md (Player::BuildProgressionSummaryPacket writes it).
 */

#ifndef MW_PROGRESSION_H
#define MW_PROGRESSION_H

#include "Define.h"
#include <vector>

#define MW_PROGRESSION_SUMMARY_VERSION      1
#define MW_PROGRESSION_META_NOT_READY       0xFFFF  // metaFree while Meta is not ready (off, no or a broken grid, roles unset, no live pair); metaFlags 1 can edit (30-M4)
#define MW_PROGRESSION_SEND_INTERVAL_MS     1000    // at most one summary a second (D1821), and one answered request a second (D1822)

// The row's slot byte: the WIRE numbering, not the core's MWClassSlot (0 Primary, 1 Secondary, 2 Bonus) that 8a's seam passes
enum MWProgressionSlot : uint8
{
    MW_PROGRESSION_SLOT_PRIMARY     = 1,
    MW_PROGRESSION_SLOT_SECONDARY   = 2,
    MW_PROGRESSION_SLOT_BONUS       = 3,
    MW_PROGRESSION_SLOT_DORMANT     = 4
};

// The system's kind byte (D1807; E:\MW\SHARED.md: a later world takes the next number)
enum MWProgressionKind : uint8
{
    MW_PROGRESSION_KIND_TALENTS         = 1,    // core: a WoW slot's free talent points
    MW_PROGRESSION_KIND_PET_TALENTS     = 2,    // core: the hunter pet's free talent points, on its owning class's row
    MW_PROGRESSION_KIND_GLYPHS          = 3,    // core: empty open glyph sockets of the slot's selected page (never added to the total)
    MW_PROGRESSION_KIND_EVERQUEST_AA    = 4,    // mod-everquest (research 34, 34-A3)
    MW_PROGRESSION_KIND_RAGNAROK_SKILLS = 5,    // mod-rowow (35-R1)
    MW_PROGRESSION_KIND_COH_POWERS      = 6     // mod-cityofheroes (35-H1)
};

enum MWProgressionFlags : uint8
{
    MW_PROGRESSION_FLAG_CAN_SPEND       = 0x01, // the player can spend it now
    MW_PROGRESSION_FLAG_READ_ONLY       = 0x02, // shown, never spent here (a dormant record).  T708: not a Bonus's AA any more (O-079: the Bonus earns and spends AA like a Secondary)
    MW_PROGRESSION_FLAG_TRAINER_ONLY    = 0x04, // spent at a trainer only (City of Heroes)
    MW_PROGRESSION_FLAG_ADDS_TO_TOTAL   = 0x08  // a green badge: added to the rail's total and the micro button (D1805)
};

struct MWProgressionSystem
{
    uint8 kind = 0;
    uint16 count = 0;
    uint8 flags = 0;
};

struct MWProgressionClass
{
    uint8 world = 0;
    uint32 classKey = 0;
    uint8 slot = 0;                 // MWProgressionSlot (wire numbering)
    uint8 level = 0;                // the class's own (real) level
    uint8 playedLevel = 0;          // the level it plays at now
    // O-179 (TODO T356): progress to the next level, 0/0 at the class's top and for the Bonus.  A class whose world owns its progress (Ragnarok,
    // City of Heroes) gets its record's xp and xpForNext 0 from the core: its module fills both (Ragnarok: base experience)
    uint32 xp = 0;
    uint32 xpForNext = 0;
    uint32 jobXp = 0;               // Ragnarok job experience (mod-rowow), 0 elsewhere
    uint32 jobXpForNext = 0;
    uint8 jobLevel = 0;             // Ragnarok job level (mod-rowow), 0 elsewhere
    std::vector<MWProgressionSystem> systems;

    // The system of this kind, added (count 0, flags 0) when the row has none
    MWProgressionSystem& GetOrAddSystem(uint8 kind)
    {
        for (MWProgressionSystem& system : systems)
            if (system.kind == kind)
                return system;
        systems.push_back(MWProgressionSystem());
        systems.back().kind = kind;
        return systems.back();
    }
};

struct MWProgressionSummary
{
    uint16 metaFree = MW_PROGRESSION_META_NOT_READY;
    uint8 metaFlags = 0;
    std::vector<MWProgressionClass> classes;    // seated classes in slot order, then rows modules add (dormant records)

    // The row of this class, or nullptr.  A pointer into classes: adding a row may move the others
    MWProgressionClass* FindClass(uint8 world, uint32 classKey)
    {
        for (MWProgressionClass& row : classes)
            if (row.world == world && row.classKey == classKey)
                return &row;
        return nullptr;
    }
};

#endif
