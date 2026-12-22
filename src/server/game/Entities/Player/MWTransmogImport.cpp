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

// MW-DEV 66j: the mod-transmog import (MWTransmogImport.h; PLAN-66j Rev 2; G10 PLAN section 2).  A one-time start-up migration over tables whose
// size and presence vary by realm, with IN lists built per batch: plain statements, not prepared ones (as the other start-up passes over MW tables)

#include "MWTransmogImport.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Util.h"
#include <algorithm>
#include <ctime>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr char const* MARKER_NAME = "g10-transmog-import";
    constexpr uint32 BATCH_ACCOUNTS = 100;
    constexpr uint32 VALID_INSERT_CHUNK = 1000;
    constexpr uint32 MAX_IMPORT_OUTFITS = 20;
    constexpr uint32 MAX_OUTFIT_NAME_LETTERS = 31;
    constexpr uint32 FAKE_ENTRY_HIDDEN = 1;            // mod-transmog: entry 1 = the slot is hidden
    constexpr uint32 TIME_LIMIT_MS = 10 * 60 * 1000;   // G10 2.3: the hard limit (an ERROR line; the import still completes)

    std::string s_lastStatus = "66j import: not run in this process";

    enum SkipReason : uint8
    {
        SKIP_REMAP_DROP = 0,    // 120413, 120414 (research 20 2.3 row 8)
        SKIP_NO_TEMPLATE,
        SKIP_MIDGARD,           // ItemTemplate::World == Midgard (Lane Core: no mod-rowow dependency)
        SKIP_NO_LOOK,           // GetLookWorldMask == 0
        MAX_SKIP_REASONS
    };

    char const* const SKIP_NAMES[MAX_SKIP_REASONS] = { "remap-drop", "no-template", "midgard", "no-look" };

    struct SetPair
    {
        uint8 slot;
        uint32 entry;           // the old entry; FAKE_ENTRY_HIDDEN = hidden
    };

    struct SetRow
    {
        uint32 owner;
        uint8 presetId;
        std::string name;
        std::vector<SetPair> pairs;
        uint32 parseDrops = 0;
    };

    struct CharacterTotals
    {
        uint32 account = 0;
        uint32 learned[MAX_MW_APPEARANCE_SOURCES] = { };
        uint32 applied = 0;
        uint32 outfits = 0;
        uint32 outfitSlots = 0;
    };

    struct Totals
    {
        uint32 entriesSeen = 0;
        uint32 entriesValid = 0;
        uint32 entriesRemapped = 0;
        uint32 skips[MAX_SKIP_REASONS] = { };
        uint32 accounts = 0;
        uint32 accountsNoCharacters = 0;
        uint32 accountEntriesLost = 0;          // Q18: unlock rows of accounts with no character at the import
        uint32 charactersReceiving = 0;
        uint32 softDeletedReceiving = 0;
        uint32 orphanShownRows = 0;             // custom_transmogrification rows of a hard-deleted owner
        uint32 orphanSetRows = 0;
        uint64 learned[MAX_MW_APPEARANCE_SOURCES] = { };
        uint64 applied = 0;
        uint64 outfits = 0;
        uint64 outfitSlots = 0;
        uint32 outfitsKept = 0;                 // the index was already taken in world 0
        uint32 outfitsOverCap = 0;
        uint32 pairsSlotDropped = 0;
        uint32 pairsInvalidDropped = 0;
        uint32 pairsParseDropped = 0;
        uint32 appliedSlotRejects = 0;          // worn, but Azeroth's handler has no look for it in that slot: learned only
        uint32 appliedInvalid = 0;              // worn, but the entry is skipped
        uint32 appliedNorrath = 0;              // of `applied`, the world-5 rows offered
    };

    bool TableExists(char const* table)
    {
        QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = '{}'", table);
        return result && result->Fetch()[0].Get<uint64>() > 0;
    }

    uint64 CountRows(char const* table)
    {
        QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM `{}`", table);
        return result ? result->Fetch()[0].Get<uint64>() : 0;
    }

    template <typename T>
    std::string JoinList(T const& values)
    {
        std::ostringstream out;
        bool first = true;

        for (auto const& value : values)
        {
            if (!first)
                out << ',';

            out << value;
            first = false;
        }

        return out.str();
    }

    // "slot entry slot entry " (EQUIPMENT_SLOT_*, entry 1 = hidden), any whitespace; a pair that is not two numbers or has a slot past 18 is dropped
    void ParseSetData(std::string const& text, SetRow& row)
    {
        std::istringstream in(text);
        std::vector<std::string> words;
        std::string word;

        while (in >> word)
            words.push_back(word);

        if (words.size() % 2)
        {
            ++row.parseDrops;
            words.pop_back();
        }

        for (std::size_t i = 0; i + 1 < words.size(); i += 2)
        {
            Optional<uint32> slot = Acore::StringTo<uint32>(words[i]);
            Optional<uint32> entry = Acore::StringTo<uint32>(words[i + 1]);

            if (!slot || !entry || *slot >= EQUIPMENT_SLOT_END || !*entry)
            {
                ++row.parseDrops;
                continue;
            }

            row.pairs.push_back({ uint8(*slot), *entry });
        }
    }

    // Trimmed, cut to 31 letters (UTF-8 safe); empty -> "Set N"; made unique without case among `taken` by " (2)", " (3)"...
    std::string MakeOutfitName(std::string const& raw, uint32 rank, std::vector<std::wstring>& taken)
    {
        std::wstring name;

        if (!Utf8toWStr(raw, name))
            name.clear();

        std::size_t const first = name.find_first_not_of(L" \t\r\n");
        std::size_t const last = name.find_last_not_of(L" \t\r\n");
        name = first == std::wstring::npos ? std::wstring() : name.substr(first, last - first + 1);

        if (name.empty())
        {
            std::string fallback = Acore::StringFormat("Set {}", rank + 1);
            Utf8toWStr(fallback, name);
        }

        if (name.size() > MAX_OUTFIT_NAME_LETTERS)
            name.resize(MAX_OUTFIT_NAME_LETTERS);

        auto isTaken = [&taken](std::wstring candidate)
        {
            wstrToLower(candidate);
            return std::find(taken.begin(), taken.end(), candidate) != taken.end();
        };

        std::wstring result = name;

        for (uint32 n = 2; isTaken(result); ++n)
        {
            std::wstring suffix;
            Utf8toWStr(Acore::StringFormat(" ({})", n), suffix);
            std::wstring base = name;

            if (base.size() + suffix.size() > MAX_OUTFIT_NAME_LETTERS)
                base.resize(MAX_OUTFIT_NAME_LETTERS - suffix.size());

            result = base + suffix;
        }

        std::wstring lower = result;
        wstrToLower(lower);
        taken.push_back(lower);
        std::string utf8;
        WStrToUtf8(result, utf8);
        return utf8;
    }

    std::map<uint32, uint32> CountByGuid(char const* table, std::string const& guidList, char const* where = "")
    {
        std::map<uint32, uint32> counts;

        if (QueryResult result = CharacterDatabase.Query("SELECT guid, COUNT(*) FROM `{}` WHERE guid IN ({}){} GROUP BY guid", table, guidList, where))
        {
            do
            {
                Field* fields = result->Fetch();
                counts[fields[0].Get<uint32>()] = uint32(fields[1].Get<uint64>());
            } while (result->NextRow());
        }

        return counts;
    }

    // One batch's INSERT IGNORE rows, appended to the transaction in statements of at most 500 rows
    void AppendRows(CharacterDatabaseTransaction& trans, std::string const& head, std::vector<std::string> const& rows)
    {
        for (std::size_t i = 0; i < rows.size(); i += 500)
        {
            std::string sql = head;

            for (std::size_t j = i; j < rows.size() && j < i + 500; ++j)
            {
                if (j > i)
                    sql += ',';

                sql += rows[j];
            }

            trans->Append(sql);
        }
    }
}

std::string const& MWTransmogImport::GetLastStatus()
{
    return s_lastStatus;
}

void MWTransmogImport::Run()
{
    uint32 const startMs = getMSTime();

    if (!sConfigMgr->GetOption<bool>("MW.Transmog.ImportLegacy", false, false))
    {
        s_lastStatus = "66j import: off (MW.Transmog.ImportLegacy = 0)";
        LOG_INFO("server.loading", "MW transmog import (66j): off (MW.Transmog.ImportLegacy = 0)");
        return;
    }

    for (char const* table : { "mw_release_marker", "mw_g10_import_valid", "mw_g10_import_set_entry" })
    {
        if (!TableExists(table))
        {
            s_lastStatus = Acore::StringFormat("66j import: not run, table {} missing (the characters update rev_1797800000100000000 not applied)", table);
            LOG_ERROR("server.loading", "MW transmog import (66j): {} is missing: the characters update rev_1797800000100000000 was not applied; nothing imported", table);
            return;
        }
    }

    if (QueryResult marker = CharacterDatabase.Query("SELECT applied_at FROM mw_release_marker WHERE name = '{}'", MARKER_NAME))
    {
        uint32 const appliedAt = marker->Fetch()[0].Get<uint32>();
        s_lastStatus = Acore::StringFormat("66j import: already imported at {} (marker {})", appliedAt, MARKER_NAME);
        LOG_INFO("server.loading", "MW transmog import (66j): already imported at {} (mw_release_marker '{}'); nothing to do", appliedAt, MARKER_NAME);
        return;
    }

    bool const hasUnlocks = TableExists("custom_unlocked_appearances");
    bool const hasShown = TableExists("custom_transmogrification");
    bool const hasSets = TableExists("custom_transmogrification_sets");
    uint64 const unlockRows = hasUnlocks ? CountRows("custom_unlocked_appearances") : 0;
    uint64 const shownRows = hasShown ? CountRows("custom_transmogrification") : 0;
    uint64 const setRows = hasSets ? CountRows("custom_transmogrification_sets") : 0;
    uint32 const importTime = uint32(time(nullptr));

    auto writeMarker = [importTime]()
    {
        CharacterDatabase.DirectExecute("INSERT IGNORE INTO mw_release_marker (name, applied_at) VALUES ('{}', {})", MARKER_NAME, importTime);
    };

    if (!unlockRows && !shownRows && !setRows)
    {
        writeMarker();
        s_lastStatus = Acore::StringFormat("66j import: nothing to import (tables present: unlocks {}, shown {}, sets {}); marker written",
            hasUnlocks, hasShown, hasSets);
        LOG_INFO("server.loading", "MW transmog import (66j): nothing to import (mod-transmog tables present: unlocks {}, shown {}, sets {}, all empty or absent); marker written",
            hasUnlocks, hasShown, hasSets);
        return;
    }

    LOG_INFO("server.loading", "MW transmog import (66j): starting: {} unlock rows, {} shown rows, {} set rows", unlockRows, shownRows, setRows);
    CharacterDatabase.DirectExecute("DELETE FROM mw_g10_import_valid");
    CharacterDatabase.DirectExecute("DELETE FROM mw_g10_import_set_entry");

    Totals totals;

    // ---- the set rows, parsed once (small: Live keeps at most 10 per character) ----
    std::vector<SetRow> sets;
    std::unordered_map<uint32, std::vector<std::size_t>> setsByOwner;
    std::set<std::pair<uint32, uint32>> setEntries;     // (account, old entry)

    if (hasSets && setRows)
    {
        if (QueryResult result = CharacterDatabase.Query("SELECT s.Owner, s.PresetID, s.SetName, s.SetData, c.guid, c.account, c.deleteInfos_Account "
            "FROM custom_transmogrification_sets s LEFT JOIN characters c ON c.guid = s.Owner ORDER BY s.Owner, s.PresetID"))
        {
            do
            {
                Field* fields = result->Fetch();

                if (fields[4].IsNull())
                {
                    ++totals.orphanSetRows;
                    continue;
                }

                SetRow row;
                row.owner = fields[0].Get<uint32>();
                row.presetId = fields[1].Get<uint8>();
                row.name = fields[2].IsNull() ? std::string() : fields[2].Get<std::string>();
                ParseSetData(fields[3].IsNull() ? std::string() : fields[3].Get<std::string>(), row);
                uint32 const account = fields[5].Get<uint32>() ? fields[5].Get<uint32>() : (fields[6].IsNull() ? 0 : fields[6].Get<uint32>());

                for (SetPair const& pair : row.pairs)
                    if (pair.entry != FAKE_ENTRY_HIDDEN && account)
                        setEntries.insert({ account, pair.entry });

                setsByOwner[row.owner].push_back(sets.size());
                sets.push_back(std::move(row));
            } while (result->NextRow());
        }
    }

    // ---- validation, once per distinct entry ----
    std::set<uint32> distinctEntries;

    if (hasUnlocks && unlockRows)
        if (QueryResult result = CharacterDatabase.Query("SELECT DISTINCT item_template_id FROM custom_unlocked_appearances"))
            do
                distinctEntries.insert(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());

    if (hasShown && shownRows)
        if (QueryResult result = CharacterDatabase.Query("SELECT DISTINCT FakeEntry FROM custom_transmogrification WHERE FakeEntry <> {}", FAKE_ENTRY_HIDDEN))
            do
                distinctEntries.insert(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());

    for (auto const& [account, entry] : setEntries)
        distinctEntries.insert(entry);

    std::unordered_map<uint32, uint32> valid;           // old -> new
    std::vector<std::string> validRows;

    for (uint32 oldEntry : distinctEntries)
    {
        ++totals.entriesSeen;
        uint32 newEntry = oldEntry;

        if (oldEntry == 120413 || oldEntry == 120414)
        {
            ++totals.skips[SKIP_REMAP_DROP];
            continue;
        }

        if (oldEntry == 120836)
        {
            newEntry = 119017;
            ++totals.entriesRemapped;
        }

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(newEntry);

        if (!proto)
            ++totals.skips[SKIP_NO_TEMPLATE];
        else if (proto->World == MW_WORLD_MIDGARD)
            ++totals.skips[SKIP_MIDGARD];
        else if (!MWAppearance::GetLookWorldMask(proto))
            ++totals.skips[SKIP_NO_LOOK];
        else
        {
            valid[oldEntry] = newEntry;
            validRows.push_back(Acore::StringFormat("({},{})", oldEntry, newEntry));
            ++totals.entriesValid;
        }
    }

    for (std::size_t i = 0; i < validRows.size(); i += VALID_INSERT_CHUNK)
    {
        std::string sql = "INSERT IGNORE INTO mw_g10_import_valid (old_entry, new_entry) VALUES ";

        for (std::size_t j = i; j < validRows.size() && j < i + VALID_INSERT_CHUNK; ++j)
            sql += (j > i ? "," : "") + validRows[j];

        CharacterDatabase.DirectExecute(sql);
    }

    {
        std::vector<std::string> rows;

        for (auto const& [account, entry] : setEntries)
            rows.push_back(Acore::StringFormat("({},{})", account, entry));

        for (std::size_t i = 0; i < rows.size(); i += VALID_INSERT_CHUNK)
        {
            std::string sql = "INSERT IGNORE INTO mw_g10_import_set_entry (account, entry) VALUES ";

            for (std::size_t j = i; j < rows.size() && j < i + VALID_INSERT_CHUNK; ++j)
                sql += (j > i ? "," : "") + rows[j];

            CharacterDatabase.DirectExecute(sql);
        }
    }

    uint32 const validateMs = GetMSTimeDiffToNow(startMs);
    LOG_INFO("server.loading", "MW transmog import (66j): validated {} distinct entries in {} ms: {} usable ({} remapped), left out {} {}, {} {}, {} {}, {} {}",
        totals.entriesSeen, validateMs, totals.entriesValid, totals.entriesRemapped, totals.skips[SKIP_REMAP_DROP], SKIP_NAMES[SKIP_REMAP_DROP],
        totals.skips[SKIP_NO_TEMPLATE], SKIP_NAMES[SKIP_NO_TEMPLATE], totals.skips[SKIP_MIDGARD], SKIP_NAMES[SKIP_MIDGARD],
        totals.skips[SKIP_NO_LOOK], SKIP_NAMES[SKIP_NO_LOOK]);

    // ---- the batch universe: every account of the three sources (an owner's account, or its deleteInfos_Account when soft-deleted) ----
    std::vector<std::string> universeParts;

    if (hasUnlocks && unlockRows)
        universeParts.push_back("SELECT account_id AS acc FROM custom_unlocked_appearances");

    if (hasShown && shownRows)
        universeParts.push_back("SELECT IF(c.account <> 0, c.account, c.deleteInfos_Account) AS acc FROM custom_transmogrification t JOIN characters c ON c.guid = t.Owner");

    if (hasSets && setRows)
        universeParts.push_back("SELECT IF(c.account <> 0, c.account, c.deleteInfos_Account) AS acc FROM custom_transmogrification_sets s JOIN characters c ON c.guid = s.Owner");

    std::vector<uint32> accounts;

    {
        std::string sql;

        for (std::size_t i = 0; i < universeParts.size(); ++i)
            sql += (i ? " UNION " : "") + universeParts[i];

        if (QueryResult result = CharacterDatabase.Query("SELECT acc FROM ({}) u WHERE acc IS NOT NULL AND acc <> 0 ORDER BY acc", sql))
            do
                accounts.push_back(result->Fetch()[0].Get<uint32>());
            while (result->NextRow());
    }

    totals.accounts = uint32(accounts.size());

    if (hasShown && shownRows)
        if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM custom_transmogrification t LEFT JOIN characters c ON c.guid = t.Owner WHERE c.guid IS NULL"))
            totals.orphanShownRows = uint32(result->Fetch()[0].Get<uint64>());

    MWAppearanceHandler const* azeroth = MWAppearance::GetHandler(MW_WORLD_AZEROTH);
    MWAppearanceHandler const* norrath = MWAppearance::GetHandler(MW_WORLD_NORRATH);
    uint32 const norrathSlots = norrath ? norrath->GetSlotMask() : 0;

    // ---- batches of 100 accounts, one transaction each; 2 before 8 ----
    for (std::size_t first = 0; first < accounts.size(); first += BATCH_ACCOUNTS)
    {
        std::vector<uint32> batch(accounts.begin() + first, accounts.begin() + std::min<std::size_t>(first + BATCH_ACCOUNTS, accounts.size()));
        std::string const accountList = JoinList(batch);
        std::map<uint32, CharacterTotals> characters;   // guid -> totals
        std::set<uint32> softDeleted;
        std::set<uint32> accountsWithCharacters;

        if (QueryResult result = CharacterDatabase.Query("SELECT guid, account, deleteInfos_Account FROM characters WHERE account IN ({}) "
            "OR (account = 0 AND deleteInfos_Account IN ({}))", accountList, accountList))
        {
            do
            {
                Field* fields = result->Fetch();
                uint32 const guid = fields[0].Get<uint32>();
                uint32 const live = fields[1].Get<uint32>();
                uint32 const account = live ? live : fields[2].Get<uint32>();
                characters[guid].account = account;
                accountsWithCharacters.insert(account);

                if (!live)
                    softDeleted.insert(guid);
            } while (result->NextRow());
        }

        for (uint32 account : batch)
        {
            if (accountsWithCharacters.count(account))
                continue;

            ++totals.accountsNoCharacters;
            uint32 lost = 0;

            if (hasUnlocks && unlockRows)
                if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM custom_unlocked_appearances WHERE account_id = {}", account))
                    lost = uint32(result->Fetch()[0].Get<uint64>());

            totals.accountEntriesLost += lost;
            LOG_INFO("server.loading", "MW transmog import (66j): account {} has no character: its {} unlock rows go to no one (Q18)", account, lost);
        }

        if (characters.empty())
            continue;

        std::vector<uint32> guids;

        for (auto const& [guid, info] : characters)
            guids.push_back(guid);

        std::string const guidList = JoinList(guids);
        std::map<uint32, uint32> const appliedBefore = CountByGuid("mw_character_appearance_applied", guidList);
        std::map<uint32, uint32> const outfitsBefore = CountByGuid("mw_character_outfit", guidList);
        std::map<uint32, uint32> const slotsBefore = CountByGuid("mw_character_outfit_slot", guidList);

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();

        // 1. source 2: the shown looks
        if (hasShown && shownRows)
            trans->Append(Acore::StringFormat("INSERT IGNORE INTO mw_character_appearance_learned (guid, item, learned_at, source) SELECT DISTINCT t.Owner, v.new_entry, {}, {} "
                "FROM custom_transmogrification t JOIN mw_g10_import_valid v ON v.old_entry = t.FakeEntry WHERE t.Owner IN ({})",
                importTime, uint32(MW_APPEARANCE_SOURCE_IMPORTED), guidList));

        // 2. the saved sets: world-0 outfits, their slots, and source 2 for each real entry (of a set over the cap or with its number taken too)
        {
            std::map<uint32, std::set<uint8>> takenIndex;
            std::map<uint32, std::vector<std::wstring>> takenNames;

            if (QueryResult result = CharacterDatabase.Query("SELECT guid, outfit, name FROM mw_character_outfit WHERE world = {} AND guid IN ({})", uint32(MW_WORLD_AZEROTH), guidList))
            {
                do
                {
                    Field* fields = result->Fetch();
                    takenIndex[fields[0].Get<uint32>()].insert(fields[1].Get<uint8>());
                    std::wstring name;

                    if (Utf8toWStr(fields[2].Get<std::string>(), name))
                    {
                        wstrToLower(name);
                        takenNames[fields[0].Get<uint32>()].push_back(name);
                    }
                } while (result->NextRow());
            }

            std::vector<std::string> outfitRows;
            std::vector<std::string> slotRows;
            std::vector<std::string> learnedRows;

            for (uint32 guid : guids)
            {
                auto itr = setsByOwner.find(guid);

                if (itr == setsByOwner.end())
                    continue;

                uint32 rank = 0;

                for (std::size_t index : itr->second)
                {
                    SetRow const& row = sets[index];
                    totals.pairsParseDropped += row.parseDrops;

                    // 66j-F1: the set's looks are the owner's own (2) also when the set itself makes no outfit below
                    for (SetPair const& pair : row.pairs)
                    {
                        auto validItr = pair.entry == FAKE_ENTRY_HIDDEN ? valid.end() : valid.find(pair.entry);

                        if (validItr != valid.end())
                            learnedRows.push_back(Acore::StringFormat("({},{},{},{})", guid, validItr->second, importTime, uint32(MW_APPEARANCE_SOURCE_IMPORTED)));
                    }

                    if (rank >= MAX_IMPORT_OUTFITS)
                    {
                        ++totals.outfitsOverCap;
                        continue;
                    }

                    uint32 const outfit = rank++;

                    if (takenIndex[guid].count(uint8(outfit)))
                    {
                        ++totals.outfitsKept;
                        continue;
                    }

                    std::string name = MakeOutfitName(row.name, outfit, takenNames[guid]);
                    CharacterDatabase.EscapeString(name);
                    outfitRows.push_back(Acore::StringFormat("({},{},{},'{}',0)", guid, uint32(MW_WORLD_AZEROTH), outfit, name));

                    for (SetPair const& pair : row.pairs)
                    {
                        if (pair.entry == FAKE_ENTRY_HIDDEN)
                        {
                            slotRows.push_back(Acore::StringFormat("({},{},{},{},0,1)", guid, uint32(MW_WORLD_AZEROTH), outfit, uint32(pair.slot)));
                            continue;
                        }

                        auto validItr = valid.find(pair.entry);

                        if (validItr == valid.end())
                        {
                            ++totals.pairsInvalidDropped;
                            continue;
                        }

                        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(validItr->second);

                        if (!azeroth || !proto || !(azeroth->GetItemSlotMask(proto) & (1u << pair.slot)))
                        {
                            ++totals.pairsSlotDropped;
                            continue;
                        }

                        slotRows.push_back(Acore::StringFormat("({},{},{},{},{},0)", guid, uint32(MW_WORLD_AZEROTH), outfit, uint32(pair.slot), validItr->second));
                    }
                }
            }

            AppendRows(trans, "INSERT IGNORE INTO mw_character_appearance_learned (guid, item, learned_at, source) VALUES ", learnedRows);
            AppendRows(trans, "INSERT IGNORE INTO mw_character_outfit (guid, world, outfit, name, icon) VALUES ", outfitRows);
            AppendRows(trans, "INSERT IGNORE INTO mw_character_outfit_slot (guid, world, outfit, slot, item, hidden) VALUES ", slotRows);
        }

        // 3. the applied looks of worn items (bag 0, slots 0-18): world 0, and world 5 where Norrath draws the slot and the look; a slot already
        // set is never overwritten (INSERT IGNORE on the key guid, world, slot)
        if (hasShown && shownRows)
        {
            std::vector<std::string> appliedRows;

            if (QueryResult result = CharacterDatabase.Query("SELECT t.Owner, t.FakeEntry, ci.slot FROM custom_transmogrification t "
                "JOIN character_inventory ci ON ci.item = t.GUID AND ci.guid = t.Owner AND ci.bag = 0 AND ci.slot < {} WHERE t.Owner IN ({})",
                uint32(EQUIPMENT_SLOT_END), guidList))
            {
                do
                {
                    Field* fields = result->Fetch();
                    uint32 const guid = fields[0].Get<uint32>();
                    uint32 const fakeEntry = fields[1].Get<uint32>();
                    uint8 const slot = fields[2].Get<uint8>();
                    uint32 const bit = 1u << slot;

                    if (fakeEntry == FAKE_ENTRY_HIDDEN)
                    {
                        if (azeroth && (azeroth->GetSlotMask() & bit))
                            appliedRows.push_back(Acore::StringFormat("({},{},{},0,1)", guid, uint32(MW_WORLD_AZEROTH), uint32(slot)));

                        if (norrathSlots & bit)
                        {
                            appliedRows.push_back(Acore::StringFormat("({},{},{},0,1)", guid, uint32(MW_WORLD_NORRATH), uint32(slot)));
                            ++totals.appliedNorrath;
                        }

                        continue;
                    }

                    auto validItr = valid.find(fakeEntry);

                    if (validItr == valid.end())
                    {
                        ++totals.appliedInvalid;
                        continue;
                    }

                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(validItr->second);

                    if (azeroth && proto && (azeroth->GetItemSlotMask(proto) & bit))
                        appliedRows.push_back(Acore::StringFormat("({},{},{},{},0)", guid, uint32(MW_WORLD_AZEROTH), uint32(slot), validItr->second));
                    else
                        ++totals.appliedSlotRejects;

                    if (norrath && proto && (norrathSlots & bit) && (norrath->GetItemSlotMask(proto) & bit))
                    {
                        appliedRows.push_back(Acore::StringFormat("({},{},{},{},0)", guid, uint32(MW_WORLD_NORRATH), uint32(slot), validItr->second));
                        ++totals.appliedNorrath;
                    }
                } while (result->NextRow());
            }

            AppendRows(trans, "INSERT IGNORE INTO mw_character_appearance_applied (guid, world, slot, item, hidden) VALUES ", appliedRows);
        }

        // 4. source 8: the account's union, to every character of the account (live, then soft-deleted), after 2 (INSERT IGNORE keeps 2)
        {
            std::vector<std::string> unionParts;

            if (hasUnlocks && unlockRows)
                unionParts.push_back(Acore::StringFormat("SELECT account_id AS acc, item_template_id AS e FROM custom_unlocked_appearances WHERE account_id IN ({})", accountList));

            if (hasShown && shownRows)
                unionParts.push_back(Acore::StringFormat("SELECT IF(c2.account <> 0, c2.account, c2.deleteInfos_Account) AS acc, t.FakeEntry AS e FROM custom_transmogrification t "
                    "JOIN characters c2 ON c2.guid = t.Owner WHERE c2.guid IN ({})", guidList));

            if (!setEntries.empty())
                unionParts.push_back(Acore::StringFormat("SELECT account AS acc, entry AS e FROM mw_g10_import_set_entry WHERE account IN ({})", accountList));

            if (!unionParts.empty())
            {
                std::string unionSql;

                for (std::size_t i = 0; i < unionParts.size(); ++i)
                    unionSql += (i ? " UNION " : "") + unionParts[i];

                trans->Append(Acore::StringFormat("INSERT IGNORE INTO mw_character_appearance_learned (guid, item, learned_at, source) SELECT c.guid, v.new_entry, {}, {} "
                    "FROM ({}) u JOIN mw_g10_import_valid v ON v.old_entry = u.e JOIN characters c ON c.account = u.acc",
                    importTime, uint32(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT), unionSql));
                trans->Append(Acore::StringFormat("INSERT IGNORE INTO mw_character_appearance_learned (guid, item, learned_at, source) SELECT c.guid, v.new_entry, {}, {} "
                    "FROM ({}) u JOIN mw_g10_import_valid v ON v.old_entry = u.e JOIN characters c ON c.account = 0 AND c.deleteInfos_Account = u.acc",
                    importTime, uint32(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT), unionSql));
            }
        }

        CharacterDatabase.DirectCommitTransaction(trans);

        // ---- the counts, measured after the commit ----
        if (QueryResult result = CharacterDatabase.Query("SELECT guid, source, COUNT(*) FROM mw_character_appearance_learned WHERE learned_at = {} AND guid IN ({}) GROUP BY guid, source",
            importTime, guidList))
        {
            do
            {
                Field* fields = result->Fetch();
                uint8 const source = fields[1].Get<uint8>();

                if (source < MAX_MW_APPEARANCE_SOURCES)
                    characters[fields[0].Get<uint32>()].learned[source] += uint32(fields[2].Get<uint64>());
            } while (result->NextRow());
        }

        std::map<uint32, uint32> const appliedAfter = CountByGuid("mw_character_appearance_applied", guidList);
        std::map<uint32, uint32> const outfitsAfter = CountByGuid("mw_character_outfit", guidList);
        std::map<uint32, uint32> const slotsAfter = CountByGuid("mw_character_outfit_slot", guidList);

        auto diff = [](std::map<uint32, uint32> const& before, std::map<uint32, uint32> const& after, uint32 guid)
        {
            auto b = before.find(guid);
            auto a = after.find(guid);
            uint32 const was = b == before.end() ? 0 : b->second;
            uint32 const now = a == after.end() ? 0 : a->second;
            return now > was ? now - was : 0;
        };

        for (auto& [guid, info] : characters)
        {
            info.applied = diff(appliedBefore, appliedAfter, guid);
            info.outfits = diff(outfitsBefore, outfitsAfter, guid);
            info.outfitSlots = diff(slotsBefore, slotsAfter, guid);
            uint32 learnedAll = 0;

            for (uint8 source = 0; source < MAX_MW_APPEARANCE_SOURCES; ++source)
            {
                learnedAll += info.learned[source];
                totals.learned[source] += info.learned[source];
            }

            totals.applied += info.applied;
            totals.outfits += info.outfits;
            totals.outfitSlots += info.outfitSlots;

            if (!learnedAll && !info.applied && !info.outfits)
                continue;

            ++totals.charactersReceiving;
            bool const deleted = softDeleted.count(guid) > 0;

            if (deleted)
                ++totals.softDeletedReceiving;

            LOG_INFO("server.loading", "MW transmog import (66j): character {} (account {}{}): {} imported (2), {} account import (8), {} applied, {} outfits ({} slots)",
                guid, info.account, deleted ? ", soft-deleted" : "", info.learned[MW_APPEARANCE_SOURCE_IMPORTED], info.learned[MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT],
                info.applied, info.outfits, info.outfitSlots);
        }
    }

    writeMarker();
    CharacterDatabase.DirectExecute("DELETE FROM mw_g10_import_valid");
    CharacterDatabase.DirectExecute("DELETE FROM mw_g10_import_set_entry");

    uint32 const totalMs = GetMSTimeDiffToNow(startMs);
    s_lastStatus = Acore::StringFormat("66j import: done in {} ms at {}: accounts {} ({} with no character, {} unlock rows lost), characters receiving {} ({} soft-deleted); "
        "learned 2={} 8={}; applied {} ({} Norrath); outfits {} ({} slots); entries {} usable {} remapped {}; left out remap-drop {} no-template {} midgard {} no-look {}; "
        "orphan shown {} sets {}; outfits kept {} over-cap {}; pairs dropped slot {} unusable {} parse {}; worn rejects slot {} unusable {}",
        totalMs, importTime, totals.accounts, totals.accountsNoCharacters, totals.accountEntriesLost, totals.charactersReceiving, totals.softDeletedReceiving,
        totals.learned[MW_APPEARANCE_SOURCE_IMPORTED], totals.learned[MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT], totals.applied, totals.appliedNorrath,
        totals.outfits, totals.outfitSlots, totals.entriesSeen, totals.entriesValid, totals.entriesRemapped, totals.skips[SKIP_REMAP_DROP],
        totals.skips[SKIP_NO_TEMPLATE], totals.skips[SKIP_MIDGARD], totals.skips[SKIP_NO_LOOK], totals.orphanShownRows, totals.orphanSetRows,
        totals.outfitsKept, totals.outfitsOverCap, totals.pairsSlotDropped, totals.pairsInvalidDropped, totals.pairsParseDropped,
        totals.appliedSlotRejects, totals.appliedInvalid);
    LOG_INFO("server.loading", "MW transmog import (66j): {}", s_lastStatus);

    if (totalMs > TIME_LIMIT_MS)
        LOG_ERROR("server.loading", "MW transmog import (66j): took {} ms, over the 10-minute limit (G10 2.3): batch it smaller before the next realm", totalMs);
}
