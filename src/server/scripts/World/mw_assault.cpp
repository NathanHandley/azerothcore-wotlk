/*
 * MergedWorlds T1310 C (Nathan 2026-12-22): the hooks of the Assault abilities (game/Entities/Player/MWAssault.h).  Found by the world table, not by
 * spell_script_names, so a server without the converter's rows starts without a line about them
 */

#include "MWAssault.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"

class mw_assault_spells : public AllSpellScript
{
public:
    mw_assault_spells() : AllSpellScript("mw_assault_spells", { ALLSPELLHOOK_ON_SPELL_CHECK_CAST, ALLSPELLHOOK_ON_CAST }) { }

    void OnSpellCheckCast(Spell* spell, bool /*strict*/, SpellCastResult& res) override
    {
        if (res != SPELL_CAST_OK)
            return;
        MWAssault::Row const* row = MWAssault::Find(spell->GetSpellInfo()->Id);
        Player const* player = row && spell->GetCaster() ? spell->GetCaster()->ToPlayer() : nullptr;
        if (player)
            res = MWAssault::CheckCast(player, *row);
    }

    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* spellInfo, bool /*skipCheck*/) override
    {
        MWAssault::Row const* row = MWAssault::Find(spellInfo->Id);
        Player* player = row && caster ? caster->ToPlayer() : nullptr;
        if (player)
            MWAssault::Start(player, *row, spellInfo, spell->m_targets.GetUnitTarget());
    }
};

class mw_assault_player : public PlayerScript
{
public:
    mw_assault_player() : PlayerScript("mw_assault_player", { PLAYERHOOK_ON_CLASS_SET_CHANGED, PLAYERHOOK_ON_BEFORE_LOAD_ACTIONS, PLAYERHOOK_ON_LEVEL_CHANGED }) { }

    // As mw_world_teleport_player: after the spells and before the action buttons, so a button holding one loads; the whole spell list follows
    void OnPlayerBeforeLoadActions(Player* player) override
    {
        MWAssault::SyncSpells(player, false);
    }

    void OnPlayerClassSetChanged(Player* player) override
    {
        Sync(player);
    }

    void OnPlayerLevelChanged(Player* player, uint8 /*oldLevel*/) override
    {
        Sync(player);
    }

private:
    static void Sync(Player* player)
    {
        if (player->IsInWorld() && !player->isBeingLoaded() && !player->IsProfileSwapReloading())
            MWAssault::SyncSpells(player, true);
    }
};

void AddSC_mw_assault()
{
    new mw_assault_spells();
    new mw_assault_player();
}
