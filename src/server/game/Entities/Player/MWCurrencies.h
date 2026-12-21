/*
 * MergedWorlds: the currency list (MWDevNotes research 21 sections 3.1-3.3, D902-D904; MW-DEV farm item 21.1, Lane UI; Lane Core reviewed).
 * SMSG_MW_CURRENCIES (0x558) carries every world's currency of the character: the core adds Azeroth's gold first (the character's own money,
 * also while a game form shows the form's money), each world's module appends its own through PlayerScript::OnPlayerCollectWorldCurrencies.
 * Layout (version 1): u8 version, u8 entrySize (10), u8 count (0-64); per entry u8 world (MWWorld), u8 currency (the world's own number),
 * u8 flags, u16 classId, u32 amount.  A reader skips entry bytes past what it knows, so a later version adds fields at the end of an entry; new
 * message-wide fields go only after the entries.  Player::BuildCurrencies / SendCurrenciesIfChanged (PlayerCurrencies.cpp) write it.
 */

#ifndef MW_CURRENCIES_H
#define MW_CURRENCIES_H

#include "Define.h"

#define MW_CURRENCIES_VERSION       1
#define MW_CURRENCIES_ENTRY_SIZE    10      // world, currency, flags (u8 each), classId u16, amount u32 = 9 bytes, then 1 reserved byte (0)
#define MW_CURRENCIES_MAX           64      // entries a message carries at most; more are dropped (logged once a login)

// flags
#define MW_CURRENCY_FLAG_IN_MONEY_FIELD     0x01    // the amount is in the money field now: it pays at vendors here
#define MW_CURRENCY_FLAG_CLASS              0x02    // kept by a class (classId names it: a City of Heroes hero, a Ragnarok identity)
#define MW_CURRENCY_FLAG_ITEM_COUNT         0x04    // an item count, not money

// currency numbers, per world (research 21 3.1).  Modules own theirs; the core uses Azeroth's gold only
#define MW_CURRENCY_AZEROTH_GOLD            1       // copper; Norrath's coin is the same purse (D907)
#define MW_CURRENCY_MIDGARD_ZENY            1
#define MW_CURRENCY_PRIMAL_EARTH_INFLUENCE  1
#define MW_CURRENCY_PRIMAL_EARTH_INFAMY     2
#define MW_CURRENCY_PRIMAL_EARTH_INFORMATION 3

struct MWCurrencyEntry
{
    uint8 world = 0;        // MWWorld (MWWorlds.h)
    uint8 currency = 0;
    uint8 flags = 0;
    uint16 classId = 0;     // the MW class id that keeps it, with MW_CURRENCY_FLAG_CLASS; 0 for the character's own
    uint32 amount = 0;
};

#endif
