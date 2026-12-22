/*
 * MergedWorlds: the currency list, SMSG_MW_CURRENCIES 0x558 (research 21 3.1-3.3, D902-D904; MW-DEV 21.1).  MWCurrencies.h has the layout.
 * The list is built only after a change mark (MarkCurrenciesChanged: SetMoney, the game form's begin and end, SendClassSet, a map change, the own
 * money's writer, a module's own amount) at the player's next Update, and sent only when its bytes differ from the last sent.  The player's own
 * thread (its map thread): the collect hook runs there and reads the player's own state only.
 */

#include "Log.h"
#include "MWCurrencies.h"
#include "ObjectMgr.h"
#include "MWWorlds.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <unordered_set>

namespace
{
    // MW-DEV 78b: written on the world thread before Freeze only, then read only
    std::unordered_set<uint32> _currencyItems;
    bool _currencyItemsFrozen = false;
}

void MWCurrencyItems::Register(uint32 itemEntry, char const* owner)
{
    if (_currencyItemsFrozen)
    {
        LOG_ERROR("server.loading", "MWCurrencyItems: item {} from {} registered after the startup check: ignored (register from OnWorldDataLoaded)", itemEntry,
            owner ? owner : "?");
        return;
    }
    if (itemEntry == 0)
    {
        LOG_ERROR("server.loading", "MWCurrencyItems: item 0 from {}: ignored", owner ? owner : "?");
        return;
    }
    _currencyItems.insert(itemEntry);
    LOG_DEBUG("server.loading", "MWCurrencyItems: item {} registered by {}", itemEntry, owner ? owner : "?");
}

void MWCurrencyItems::Freeze()
{
    for (auto itr = _currencyItems.begin(); itr != _currencyItems.end();)
    {
        if (!sObjectMgr->GetItemTemplate(*itr))
        {
            LOG_ERROR("server.loading", "MWCurrencyItems: item {} has no item_template row: dropped", *itr);
            itr = _currencyItems.erase(itr);
        }
        else
            ++itr;
    }
    _currencyItemsFrozen = true;
    LOG_INFO("server.loading", ">> {} MergedWorlds currency item(s)", uint32(_currencyItems.size()));
}

bool MWCurrencyItems::IsCurrencyItem(uint32 itemEntry)
{
    return !_currencyItems.empty() && _currencyItems.count(itemEntry) != 0;
}

void Player::BuildCurrencies(std::vector<MWCurrencyEntry>& entries)
{
    entries.clear();
    // Azeroth's gold, always first: the character's own money (GetCharacterOwnMoney, the save's predicate), in the money field only out of a form
    // and outside the form's put back window
    MWCurrencyEntry gold;
    gold.world = MW_WORLD_AZEROTH;
    gold.currency = MW_CURRENCY_AZEROTH_GOLD;
    gold.amount = GetCharacterOwnMoney();
    if (m_mwGameFormWorld == MW_CLASS_WORLD_NONE && m_mwGameFormLevelPutBack == 0)
        gold.flags = MW_CURRENCY_FLAG_IN_MONEY_FIELD;
    entries.push_back(gold);

    sScriptMgr->OnPlayerCollectWorldCurrencies(this, entries);

    // D905, the play filter: once 18.30c gives the session its play set (WorldSession::PlaysWorld, MW-DEV farm item 6, Lane Two), drop here the
    // entries of a world the client does not play.  Until then every entry is sent; a world the character has not set up has no entry anyway

    if (entries.size() > MW_CURRENCIES_MAX)
    {
        if (!m_mwCurrenciesOverLogged)
        {
            LOG_ERROR("server.mwclass", "Player::BuildCurrencies: player {} ({}): {} currency entries, the message carries {}; the rest are dropped", GetName(),
                GetGUID().GetCounter(), uint32(entries.size()), uint32(MW_CURRENCIES_MAX));
            m_mwCurrenciesOverLogged = true;
        }
        entries.resize(MW_CURRENCIES_MAX);
    }
}

void Player::SendCurrenciesIfChanged()
{
    std::vector<MWCurrencyEntry> entries;
    entries.reserve(8);
    BuildCurrencies(entries);

    WorldPacket data(SMSG_MW_CURRENCIES, 3 + entries.size() * MW_CURRENCIES_ENTRY_SIZE);
    data << uint8(MW_CURRENCIES_VERSION);
    data << uint8(MW_CURRENCIES_ENTRY_SIZE);
    data << uint8(entries.size());
    for (MWCurrencyEntry const& entry : entries)
    {
        data << uint8(entry.world);
        data << uint8(entry.currency);
        data << uint8(entry.flags);
        data << uint16(entry.classId);
        data << uint32(entry.amount);
        data << uint8(0); // reserved: the spec's fields are 9 bytes and its entry size is 10 (round 21.1 proof)
    }

    if (m_mwCurrenciesSent && data.size() == m_mwCurrenciesLastSent.size() && std::equal(m_mwCurrenciesLastSent.begin(), m_mwCurrenciesLastSent.end(), data.contents()))
        return;
    if (m_mwCurrenciesLastSent.capacity() < 3 + MW_CURRENCIES_MAX * MW_CURRENCIES_ENTRY_SIZE)
        m_mwCurrenciesLastSent.reserve(3 + MW_CURRENCIES_MAX * MW_CURRENCIES_ENTRY_SIZE);
    m_mwCurrenciesLastSent.assign(data.contents(), data.contents() + data.size());
    m_mwCurrenciesSent = true;
    ++m_mwCurrenciesSentCount;
    SendDirectMessage(&data);
}
