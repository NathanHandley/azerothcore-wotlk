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
 * MW-DEV 66e-1 (66e design 7.3; PLAN-66e1 D5):
 *   .appearance apply <world> <slot> <item>|hide|clear   one change through Player::ApplyLooks (cause GM: the same validation, hook and 0x550 as 0x553)
 *   .appearance show [world]      (read only) the applied rows, covered mask, shown world, field world, and the stand-ins' hook calls
 *   .appearance shownworld <world>    rig only: Player::SetShownIdentityWorld (a module's next refresh overwrites it).  Refused unless
 *                                 MW.SelfTest.Enable was 1 at startup (Rev 2 M4)
 *   .appearance viewerworld <world>|off   rig only, same gate: the selected player, as a VIEWER, answers GetViewerLookWorld with world (PLAN-66e1 D5);
 *                                 for updates built after it (a re-create shows it in full)
 * MW-DEV 66e-2 (66e design 7.3; PLAN-66e2 D8), cause GM (the same validation as 0x554/0x555; a refusal answers the GM, not the target):
 *   .appearance outfit list <world>                   the target's outfits of that world (index, name, icon, named slots)
 *   .appearance outfit use <world> <index>            wears it (source 0, the window's: any world)
 *   .appearance outfit delete <world> <index>         deletes it
 *   .appearance outfit save <world> <index>|new <name>  saves the target's applied rows of that world as an outfit (hidden slots kept); refused for
 *                                                     a world with no transmog
 * The world thread while the maps are idle, as every player command.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "MWAppearance.h"
#include "MWSelfTest.h"
#include "MWTransmogImport.h"
#include "MWWorlds.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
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
        static ChatCommandTable appearanceOutfitCommandTable =
        {
            { "list",   HandleOutfitListCommand,   SEC_GAMEMASTER, Console::No },
            { "use",    HandleOutfitUseCommand,    SEC_GAMEMASTER, Console::No },
            { "delete", HandleOutfitDeleteCommand, SEC_GAMEMASTER, Console::No },
            { "save",   HandleOutfitSaveCommand,   SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable appearanceCommandTable =
        {
            { "learn",  HandleLearnCommand,     SEC_GAMEMASTER, Console::No },
            { "list",   HandleListCommand,      SEC_GAMEMASTER, Console::No },
            { "reset",  HandleResetCommand,     SEC_GAMEMASTER, Console::No },
            { "consume", HandleConsumeCommand,  SEC_GAMEMASTER, Console::No },
            { "apply",  HandleApplyCommand,     SEC_GAMEMASTER, Console::No },
            { "show",   HandleShowCommand,      SEC_GAMEMASTER, Console::No },
            { "shownworld", HandleShownWorldCommand, SEC_GAMEMASTER, Console::No },
            { "viewerworld", HandleViewerWorldCommand, SEC_GAMEMASTER, Console::No },
            { "importstatus", HandleImportStatusCommand, SEC_GAMEMASTER, Console::Yes },
            { "outfit", appearanceOutfitCommandTable },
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

    // MW-DEV 66e-1: a field world for the GM lines ("none": MW_LOOK_FIELD_WORLD_NONE, Primal Earth shown)
    static std::string FieldWorldText(uint8 world)
    {
        return world == MW_LOOK_FIELD_WORLD_NONE ? std::string("none") : Acore::StringFormat("{}", uint32(world));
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

    // MW-DEV 66e-1: .appearance apply <world> <slot> <item>|hide|clear: one change, all the 0x553 rules (cause GM)
    static bool HandleApplyCommand(ChatHandler* handler, uint8 world, uint8 slot, std::string what)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance apply: select a player");
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return false;
        MWLookChange change;
        change.slot = slot;
        if (what == "hide")
            change.op = MW_LOOK_OP_HIDE;
        else if (what == "clear")
            change.op = MW_LOOK_OP_CLEAR;
        else
        {
            Optional<uint32> item = Acore::StringTo<uint32>(what);
            if (!item || !*item)
                return Fail(handler, "appearance apply: the last word is an item id, hide or clear");
            change.op = MW_LOOK_OP_SET;
            change.item = *item;
        }
        std::string refusal;
        if (!target->ApplyLooks(world, { change }, MW_LOOK_CAUSE_GM, &refusal))
            return Fail(handler, Acore::StringFormat("appearance apply: {} world {} slot {} {}: refused: {}", target->GetName(), uint32(world), uint32(slot), what, refusal));
        uint32 entry = 0;
        uint16 permEnchant = 0;
        uint16 tempEnchant = 0;
        target->GetWorldLookEntry(world, slot, entry, permEnchant, tempEnchant);
        handler->SendSysMessage(Acore::StringFormat("appearance apply: {} world {} slot {} {}: done; world {}'s look there is item {} (enchants {} {}); field world {}",
            target->GetName(), uint32(world), uint32(slot), what, uint32(world), entry, permEnchant, tempEnchant, FieldWorldText(target->GetLookFieldWorld())));
        return true;
    }

    // MW-DEV 66e-2: the target of an outfit command: the selected player or you, in the world, not of a higher security
    static Player* OutfitTarget(ChatHandler* handler, char const* what)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target || !target->IsInWorld())
        {
            Fail(handler, Acore::StringFormat("appearance outfit {}: select a player in the world", what));
            return nullptr;
        }
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return nullptr;
        return target;
    }

    static std::string OutfitSlotsText(MWOutfit const& outfit)
    {
        std::string text;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
            if (outfit.namedMask & (1u << slot))
                text += outfit.slots[slot].hidden ? Acore::StringFormat(" {}=hide", uint32(slot)) : Acore::StringFormat(" {}={}", uint32(slot), outfit.slots[slot].item);
        return text.empty() ? std::string(" none") : text;
    }

    // MW-DEV 66e-2: .appearance outfit list <world> (read only)
    static bool HandleOutfitListCommand(ChatHandler* handler, uint8 world)
    {
        Player* target = OutfitTarget(handler, "list");
        if (!target)
            return false;
        uint32 count = 0;
        for (MWOutfit const& outfit : target->GetOutfits())
        {
            if (outfit.world != world)
                continue;
            ++count;
            handler->SendSysMessage(Acore::StringFormat("  outfit {} '{}' icon {}: slots{}", uint32(outfit.index), outfit.name, outfit.icon, OutfitSlotsText(outfit)));
        }
        handler->SendSysMessage(Acore::StringFormat("appearance outfit list: {} world {}: {} outfits", target->GetName(), uint32(world), count));
        return true;
    }

    // MW-DEV 66e-2: .appearance outfit use <world> <index> (source 0)
    static bool HandleOutfitUseCommand(ChatHandler* handler, uint8 world, uint8 index)
    {
        Player* target = OutfitTarget(handler, "use");
        if (!target)
            return false;
        std::string refusal;
        if (!target->UseOutfit(world, index, MW_OUTFIT_SOURCE_WINDOW, MW_LOOK_CAUSE_GM, &refusal))
            return Fail(handler, Acore::StringFormat("appearance outfit use: {} world {} index {}: refused: {}", target->GetName(), uint32(world), uint32(index), refusal));
        handler->SendSysMessage(Acore::StringFormat("appearance outfit use: {} world {} index {}: done; field world {}", target->GetName(), uint32(world),
            uint32(index), FieldWorldText(target->GetLookFieldWorld())));
        return true;
    }

    // MW-DEV 66e-2: .appearance outfit delete <world> <index>
    static bool HandleOutfitDeleteCommand(ChatHandler* handler, uint8 world, uint8 index)
    {
        Player* target = OutfitTarget(handler, "delete");
        if (!target)
            return false;
        std::string refusal;
        if (!target->DeleteOutfit(world, index, MW_LOOK_CAUSE_GM, &refusal))
            return Fail(handler, Acore::StringFormat("appearance outfit delete: {} world {} index {}: refused: {}", target->GetName(), uint32(world), uint32(index), refusal));
        handler->SendSysMessage(Acore::StringFormat("appearance outfit delete: {} world {} index {}: done", target->GetName(), uint32(world), uint32(index)));
        return true;
    }

    // MW-DEV 66e-2 (PLAN-66e2 D8, Lane Core's note): .appearance outfit save <world> <index>|new <name>: the target's applied rows of that world
    static bool HandleOutfitSaveCommand(ChatHandler* handler, uint8 world, std::string index, Tail name)
    {
        Player* target = OutfitTarget(handler, "save");
        if (!target)
            return false;
        if (world >= MAX_MW_WORLDS || !MWAppearance::GetHandler(world))
            return Fail(handler, Acore::StringFormat("appearance outfit save: world {} has no transmog", uint32(world)));
        uint8 at = MW_OUTFIT_INDEX_FIRST_FREE;
        if (index != "new")
        {
            Optional<uint8> number = Acore::StringTo<uint8>(index);
            if (!number)
                return Fail(handler, "appearance outfit save: the index is a number or new");
            at = *number;
        }
        std::vector<MWLookChange> slots;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            MWAppliedLook const look = target->GetAppliedLook(world, slot);
            if (!look.IsSet())
                continue;
            MWLookChange change;
            change.slot = slot;
            change.op = look.hidden ? MW_LOOK_OP_HIDE : MW_LOOK_OP_SET;
            change.item = look.hidden ? 0 : look.item;
            slots.push_back(change);
        }
        std::string refusal;
        uint8 saved = 0;
        if (!target->SaveOutfit(world, at, std::string(name), 0, slots, MW_LOOK_CAUSE_GM, &refusal, &saved))
            return Fail(handler, Acore::StringFormat("appearance outfit save: {} world {} index {}: refused: {}", target->GetName(), uint32(world), index, refusal));
        handler->SendSysMessage(Acore::StringFormat("appearance outfit save: {} world {}: saved as index {} with {} named slots", target->GetName(), uint32(world),
            uint32(saved), uint32(slots.size())));
        return true;
    }

    // MW-DEV 66e-1: .appearance show [world]: read only
    // MW-DEV 66j: this process's mod-transmog import (its counts, or why it did nothing) and the realm's marker row
    static bool HandleImportStatusCommand(ChatHandler* handler)
    {
        handler->PSendSysMessage("{}", MWTransmogImport::GetLastStatus());

        if (QueryResult marker = CharacterDatabase.Query("SELECT applied_at FROM mw_release_marker WHERE name = 'g10-transmog-import'"))
            handler->PSendSysMessage("appearance importstatus: marker g10-transmog-import applied_at {}", marker->Fetch()[0].Get<uint32>());
        else
            handler->PSendSysMessage("appearance importstatus: marker g10-transmog-import absent");

        return true;
    }

    static bool HandleShowCommand(ChatHandler* handler, Optional<uint8> onlyWorld)
    {
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance show: select a player");
        handler->SendSysMessage(Acore::StringFormat("appearance show: {}: shown world {}, field world {}; viewer answer {}", target->GetName(),
            uint32(target->GetShownIdentityWorld()), FieldWorldText(target->GetLookFieldWorld()),
            target->GetSelfTestViewerLookWorld() < MAX_MW_WORLDS ? Acore::StringFormat("{}", uint32(target->GetSelfTestViewerLookWorld())) : std::string("off")));
        // The stored visible fields (entry/perm/temp per filled slot) and, for P20, what Azeroth's look would put there (GetWorldLookEntry(0, ...))
        std::string fields;
        std::string azeroth;
        for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
        {
            uint32 const entry = target->GetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENTRYID + slot * 2);
            uint32 const enchants = target->GetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENCHANTMENT + slot * 2);
            if (entry || enchants)
                fields += Acore::StringFormat(" {}={}/{}/{}", uint32(slot), entry, enchants & 0xFFFF, enchants >> 16);
            uint32 lookEntry = 0;
            uint16 permEnchant = 0;
            uint16 tempEnchant = 0;
            target->GetWorldLookEntry(MW_WORLD_AZEROTH, slot, lookEntry, permEnchant, tempEnchant);
            if (lookEntry || permEnchant || tempEnchant)
                azeroth += Acore::StringFormat(" {}={}/{}/{}", uint32(slot), lookEntry, permEnchant, tempEnchant);
        }
        handler->SendSysMessage(Acore::StringFormat("  fields:{}", fields.empty() ? std::string(" none") : fields));
        handler->SendSysMessage(Acore::StringFormat("  azeroth look:{}", azeroth.empty() ? std::string(" none") : azeroth));
        for (uint8 world = 0; world < MAX_MW_WORLDS; ++world)
        {
            if (onlyWorld && *onlyWorld != world)
                continue;
            MWAppearanceHandler const* appearanceHandler = MWAppearance::GetHandler(world);
            std::string rows;
            for (uint8 slot = 0; slot < MW_APPEARANCE_SLOTS; ++slot)
            {
                MWAppliedLook const look = target->GetAppliedLook(world, slot);
                if (look.IsSet())
                    rows += Acore::StringFormat(" {}={}", uint32(slot), look.hidden ? std::string("hidden") : Acore::StringFormat("{}", look.item));
            }
            if (!appearanceHandler && rows.empty())
                continue;
            handler->SendSysMessage(Acore::StringFormat("  world {} ({}): handler {}, slots 0x{:05X}, covered 0x{:05X}, stand-in hook calls {}; applied:{}", uint32(world),
                MWWorlds::GetWorldName(world), appearanceHandler ? appearanceHandler->GetName() : "none", appearanceHandler ? appearanceHandler->GetSlotMask() : 0u,
                target->GetCoveredLookSlots(world), MWAppearance::GetStandInHookCalls(world), rows.empty() ? std::string(" none") : rows));
        }
        return true;
    }

    // MW-DEV 66e-1 (Rev 2 M4): .appearance shownworld <world>: rig only
    static bool HandleShownWorldCommand(ChatHandler* handler, uint8 world)
    {
        if (!sMWSelfTest->IsEnabled())
            return Fail(handler, "Only on a self-test server.");
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance shownworld: select a player");
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return false;
        if (world >= MAX_MW_WORLDS)
            return Fail(handler, Acore::StringFormat("appearance shownworld: {} is not a world", uint32(world)));
        uint8 const before = target->GetLookFieldWorld();
        target->SetShownIdentityWorld(world);
        handler->SendSysMessage(Acore::StringFormat("appearance shownworld: {} shows world {}; field world {} -> {}", target->GetName(), uint32(world), FieldWorldText(before),
            FieldWorldText(target->GetLookFieldWorld())));
        return true;
    }

    // MW-DEV 66e-1 (PLAN-66e1 D5): .appearance viewerworld <world>|off: rig only; the selected player as a viewer
    static bool HandleViewerWorldCommand(ChatHandler* handler, std::string what)
    {
        if (!sMWSelfTest->IsEnabled())
            return Fail(handler, "Only on a self-test server.");
        Player* target = handler->getSelectedPlayerOrSelf();
        if (!target)
            return Fail(handler, "appearance viewerworld: select a player");
        if (target != handler->GetSession()->GetPlayer() && handler->HasLowerSecurity(target, ObjectGuid::Empty))
            return false;
        uint8 world = MAX_MW_WORLDS;
        if (what != "off")
        {
            Optional<uint8> parsed = Acore::StringTo<uint8>(what);
            if (!parsed || *parsed >= MAX_MW_WORLDS)
                return Fail(handler, "appearance viewerworld: a world number or off");
            world = *parsed;
        }
        target->SetSelfTestViewerLookWorld(world);
        handler->SendSysMessage(Acore::StringFormat("appearance viewerworld: {} as a viewer answers {} (for updates built from now on)", target->GetName(),
            world < MAX_MW_WORLDS ? Acore::StringFormat("world {}", uint32(world)) : std::string("off")));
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
