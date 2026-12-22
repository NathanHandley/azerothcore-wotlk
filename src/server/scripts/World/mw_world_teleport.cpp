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

// MW-DEV 18.26 (MWWorldTeleport.h): the per-world teleport spells 86800-86899, their grant and their cast.  Code only: no spell_script_names row, which
// would log an ERROR at every start while the converter's rows, the core and the table are not all there.  Midgard's (200000) and Paragon City's (299900)
// keep their modules' scripts

#include "Chat.h"
#include "MWWorldTeleport.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"

class mw_world_teleport_spells : public AllSpellScript
{
public:
    mw_world_teleport_spells() : AllSpellScript("mw_world_teleport_spells", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST, ALLSPELLHOOK_ON_CAST }) { }

    // At the start of the cast and again at its end.  Combat, a mount, a flight, death and moving are the spell row's and the core's own refusals
    void OnSpellCheckCast(Spell* spell, bool /*strict*/, SpellCastResult& res) override
    {
        if (res != SPELL_CAST_OK || !MWWorldTeleport::IsCoreSpell(spell->GetSpellInfo()->Id))
            return;

        MWWorldTeleportRow const* row = MWWorldTeleport::Find(spell->GetSpellInfo()->Id);
        Player* player = spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (!row || !player)
            return;

        std::string line;
        res = MWWorldTeleport::CheckTravel(player, *row, line);
        // A dry check (the Ability Link's) asks for the answer alone
        if (res != SPELL_CAST_OK && !line.empty() && !spell->IsMWDryCheck())
            ChatHandler(player->GetSession()).SendSysMessage(line);
    }

    // The cast went through
    void OnSpellCast(Spell* /*spell*/, Unit* caster, SpellInfo const* spellInfo, bool /*skipCheck*/) override
    {
        if (!MWWorldTeleport::IsCoreSpell(spellInfo->Id))
            return;

        MWWorldTeleportRow const* row = MWWorldTeleport::Find(spellInfo->Id);
        Player* player = caster ? caster->ToPlayer() : nullptr;
        if (row && player && player->IsInWorld())
            MWWorldTeleport::Travel(player, *row);
    }
};

class mw_world_teleport_player : public PlayerScript
{
public:
    mw_world_teleport_player() : PlayerScript("mw_world_teleport_player", { PLAYERHOOK_ON_CLASS_SET_CHANGED, PLAYERHOOK_ON_BEFORE_LOAD_ACTIONS,
        PLAYERHOOK_ON_MAP_CHANGED }) { }

    // The login and a class switch's reload: after the spells and before the action buttons, so a button holding one of these loads.  The class set (the
    // alignment) is loaded by then.  No packet: the whole spell list follows
    void OnPlayerBeforeLoadActions(Player* player) override
    {
        MWWorldTeleport::SyncSpells(player, false);
    }

    // A changed alignment.  A load and a switch's reload go through the hook above
    void OnPlayerClassSetChanged(Player* player) override
    {
        if (player->IsInWorld() && !player->isBeingLoaded() && !player->IsProfileSwapReloading())
            MWWorldTeleport::SyncSpells(player, true);
    }

    // 75b-TRAVEL: the travel byte goes by the world stood in (GetTravelState), and two worlds can share one class set, so no switch would mark the list.
    // Built again at the next update, and sent only when it differs
    void OnPlayerMapChanged(Player* player) override
    {
        player->MarkSpellOwnersChanged();
    }
};

void AddSC_mw_world_teleport()
{
    new mw_world_teleport_spells();
    new mw_world_teleport_player();
}
