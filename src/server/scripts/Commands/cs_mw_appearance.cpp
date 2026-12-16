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

/*
 * MW-DEV 66c, core transmog (MWDevNotes research 20 Revision 1, chunk 20.2; the 66e design Rev 2 section 1): the .appearance GM table's learn half.
 * Each command acts on the selected player, or on you with no player selected.
 *
 *   .appearance learn <item>      learns the item's appearance (source GM: the chat line and SMSG_MW_TRANSMOG_LEARNED, as any learn); refused for
 *                                 an item with no look in any world or one already learned.  66c2 (O-328): one held as source 8 (the account
 *                                 import) is relabeled to GM instead, silently for the target (learned_at kept).  It takes no source: it never
 *                                 writes 2, 7 or 8
 *   .appearance list [count]      (read only: no security test against the target) the learned count, whether the first-login pass ran, and the newest learned appearances (default 20, at most 100)
 *   .appearance reset [pass]      forgets every learned appearance (memory and rows, at once); with "pass" the first-login pass runs again at the
 *                                 next login.  Refused while the character's save is refused (Player::GetSaveBlockReason)
 *
 * 66e adds apply, show, outfit and shownworld here.  The world thread while the maps are idle, as every player command.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "MWAppearance.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include <algorithm>
#include <vector>

using namespace Acore::ChatCommands;

class mw_appearance_commandscript : public CommandScript
{
public:
    mw_appearance_commandscript() : CommandScript("mw_appearance_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable appearanceCommandTable =
        {
            { "learn",  HandleLearnCommand,     SEC_GAMEMASTER, Console::No },
            { "list",   HandleListCommand,      SEC_GAMEMASTER, Console::No },
            { "reset",  HandleResetCommand,     SEC_GAMEMASTER, Console::No },
            { "consume", HandleConsumeCommand,  SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable commandTable =
        {
            { "appearance", appearanceCommandTable }
        };
        return commandTable;
    }

    static bool Fail(ChatHandler* handler, std::string const& text)
    {
        handler->SendSysMessage(text);
        handler->SetSentErrorMessage(true);
        return false;
    }

    static std::string LookText(ItemTemplate const* proto)
    {
        std::string text;
        for (uint8 world = 0; world < MAX_MW_WORLDS && proto; ++world)
        {
            MWAppearanceHandler const* appearanceHandler = MWAppearance::GetHandler(world);
            uint32 const slotMask = appearanceHandler ? appearanceHandler->GetItemSlotMask(proto) : 0;
            if (!slotMask)
                continue;
            std::string slots;
            for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
                if (slotMask & (1u << slot))
                    slots += (slots.empty() ? "" : " / ") + MWAppearance::GetSlotName(world, slot);
            text += Acore::StringFormat("{}{}, {}", text.empty() ? "" : "; ", slots, MWWorlds::GetWorldName(world));
        }
        return text.empty() ? std::string("no look in any world") : text;
    }

    static bool HandleLearnCommand(ChatHandler* handler, ItemTemplate const* proto)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance learn: select a player");
        // Review S3: a write to another player's collection needs a higher security than theirs (HasLowerSecurity sends its own line)
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return false;
        if (!proto)
            return Fail(handler, "appearance learn: no such item");
        if (MWAppearance::GetLookWorldMask(proto) == 0)
            return Fail(handler, Acore::StringFormat("appearance learn: item {} ({}) has no look in any world", proto->ItemId, proto->Name1));
        auto const held = target->GetLearnedAppearances().find(proto->ItemId);
        bool const heldAsImport = held != target->GetLearnedAppearances().end() && held->second.source == MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT;
        if (target->HasLearnedAppearance(proto->ItemId) && !heldAsImport)
            return Fail(handler, Acore::StringFormat("appearance learn: {} already has item {} ({})", target->GetName(), proto->ItemId, proto->Name1));
        if (heldAsImport)
        {
            // 66c2: LearnAppearance relabels it (false: nothing new); no chat line or 0x556 for the target
            target->LearnAppearance(proto->ItemId, MW_APPEARANCE_SOURCE_GM, true);
            auto const after = target->GetLearnedAppearances().find(proto->ItemId);
            if (after == target->GetLearnedAppearances().end() || after->second.source != MW_APPEARANCE_SOURCE_GM)
                return Fail(handler, Acore::StringFormat("appearance learn: {} could not relabel item {} ({})", target->GetName(), proto->ItemId, proto->Name1));
            // Review S3: under a save block the relabel waits in memory; say so instead of implying it was written
            char const* const blocked = target->GetSaveBlockReason();
            handler->SendSysMessage(Acore::StringFormat("appearance learn: {} already had item {} ({}) from the {}; relabeled to {} (learned at {} kept, nothing "
                "announced){}", target->GetName(), proto->ItemId, proto->Name1, MWAppearance::GetSourceName(MW_APPEARANCE_SOURCE_IMPORTED_ACCOUNT),
                MWAppearance::GetSourceName(MW_APPEARANCE_SOURCE_GM), after->second.learnedAt,
                blocked ? Acore::StringFormat("; not written yet: kept for the next allowed save ({})", blocked) : std::string()));
            return true;
        }
        if (!target->LearnAppearance(proto->ItemId, MW_APPEARANCE_SOURCE_GM, true))
            return Fail(handler, Acore::StringFormat("appearance learn: {} could not learn item {} (its learned appearances are not loaded)", target->GetName(),
                proto->ItemId));
        handler->SendSysMessage(Acore::StringFormat("appearance learn: {} learned item {} ({}): {}; {} learned in all", target->GetName(), proto->ItemId, proto->Name1,
            LookText(proto), target->GetLearnedAppearanceCount()));
        return true;
    }

    // MW-DEV 66d: .appearance consume <bag> <slot>: the Collect slot's consume (Player::ConsumeAppearanceItem, the path 0x557 takes) of the item at
    // (bag, slot) of your own bags, named by its own guid.  The player gets the same line as from the packet; the GM gets the reason
    static bool HandleConsumeCommand(ChatHandler* handler, uint8 bag, uint8 slot)
    {
        Player* player = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!player)
            return Fail(handler, "appearance consume: no player");
        Item* item = player->GetItemByPos(bag, slot);
        ObjectGuid const itemGuid = item ? item->GetGUID() : ObjectGuid::Empty;
        uint32 const entry = item ? item->GetEntry() : 0;
        uint32 const before = player->GetLearnedAppearanceCount();
        std::string refusal;
        if (!player->ConsumeAppearanceItem(bag, slot, itemGuid, &refusal))
            return Fail(handler, Acore::StringFormat("appearance consume: bag {} slot {}: refused: {}", uint32(bag), uint32(slot), refusal));
        handler->SendSysMessage(Acore::StringFormat("appearance consume: bag {} slot {}: item {} ({}): done; learned {} -> {}", uint32(bag), uint32(slot), entry,
            itemGuid.ToString(), before, player->GetLearnedAppearanceCount()));
        return true;
    }

    static bool HandleListCommand(ChatHandler* handler, Optional<uint32> count)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance list: select a player");
        uint32 const shown = std::min<uint32>(count.value_or(20), 100);

        std::vector<std::pair<uint32, MWLearnedAppearance>> rows(target->GetLearnedAppearances().begin(), target->GetLearnedAppearances().end());
        std::sort(rows.begin(), rows.end(), [](std::pair<uint32, MWLearnedAppearance> const& a, std::pair<uint32, MWLearnedAppearance> const& b)
        {
            return a.second.learnedAt != b.second.learnedAt ? a.second.learnedAt > b.second.learnedAt : a.first < b.first;
        });
        handler->SendSysMessage(Acore::StringFormat("appearance list: {} has {} learned appearances; first-login pass {}; the newest {}:", target->GetName(),
            uint32(rows.size()), target->AreAppearancesBuilt() ? "done" : "NOT done", std::min<uint32>(shown, uint32(rows.size()))));
        for (uint32 i = 0; i < rows.size() && i < shown; ++i)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(rows[i].first);
            handler->SendSysMessage(Acore::StringFormat("  {} {} (source {}, {}, learned at {}): {}", rows[i].first, proto ? proto->Name1 : std::string("<no template>"),
                uint32(rows[i].second.source), MWAppearance::GetSourceName(rows[i].second.source), rows[i].second.learnedAt, LookText(proto)));
        }
        return true;
    }

    static bool HandleResetCommand(ChatHandler* handler, Optional<std::string> what)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance reset: select a player");
        // Review S3: a write to another player's collection needs a higher security than theirs (HasLowerSecurity sends its own line)
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return false;
        bool const withPass = what && *what == "pass";
        if (what && !withPass)
            return Fail(handler, "appearance reset: the only option is \"pass\" (the first-login pass runs again at the next login)");
        std::string refusal;
        if (!target->ResetLearnedAppearances(withPass, refusal))
            return Fail(handler, Acore::StringFormat("appearance reset: {} not reset: {}", target->GetName(), refusal));
        handler->SendSysMessage(Acore::StringFormat("appearance reset: {} has no learned appearance now{}", target->GetName(),
            withPass ? "; the first-login pass runs again at its next login" : ""));
        return true;
    }
};

void AddSC_mw_appearance_commandscript()
{
    new mw_appearance_commandscript();
}
