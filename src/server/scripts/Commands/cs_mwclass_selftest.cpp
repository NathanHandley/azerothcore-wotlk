/*
 * MergedWorlds class system: the selftest's console command (scratch\lane\selftest\PLAN.md, DESIGN-CHECK.md; phase 1).
 *
 *   .mwclass selftest list                   the cases
 *   .mwclass selftest run <case|all>         start a run (MWST lines in Server.log, logger server.mwselftest)
 *   .mwclass selftest status                 what the run is doing, the last summary, a marker on disk
 *   .mwclass selftest abort                  log the character out without a save, restore, end
 *   .mwclass selftest restore                restore a marker a run left (a crash), with nothing else
 *
 * Console and SOAP only: every subcommand refuses when it comes from a player's chat, whatever the player's security.  With
 * MW.SelfTest.Enable = 0 at startup the command is the only thing registered, and it refuses.
 */

#include "Chat.h"
#include "CommandScript.h"
#include "MWSelfTest.h"
#include "Opcodes.h"
#include "RBAC.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

namespace
{
    // Console and SOAP have no session; a player's chat has one
    bool FromConsole(ChatHandler* handler)
    {
        if (handler->GetSession())
        {
            handler->SendErrorMessage("mwclass selftest: console and SOAP only.");
            return false;
        }
        return true;
    }

    void PrintLines(ChatHandler* handler, std::vector<std::string> const& lines)
    {
        for (std::string const& line : lines)
            handler->SendSysMessage(line);
    }
}

class mwclass_selftest_commandscript : public CommandScript
{
public:
    mwclass_selftest_commandscript() : CommandScript("mwclass_selftest_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable selftestTable =
        {
            { "list",    HandleList,    rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes },
            { "run",     HandleRun,     rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes },
            { "status",  HandleStatus,  rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes },
            { "abort",   HandleAbort,   rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes },
            { "restore", HandleRestore, rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes },
        };
        // Merged into cs_debug.cpp's mwclass table by the command tree (a name of two words is a path)
        static ChatCommandTable commandTable =
        {
            { "mwclass selftest", selftestTable },
        };
        return commandTable;
    }

    static bool HandleList(ChatHandler* handler)
    {
        if (!FromConsole(handler))
            return false;
        std::vector<std::string> lines;
        lines.push_back(sMWSelfTest->IsEnabled() ? "mwclass selftest: cases" : "mwclass selftest: off (MW.SelfTest.Enable = 0 at startup); the cases would be");
        sMWSelfTest->ListCases(lines);
        PrintLines(handler, lines);
        return true;
    }

    static bool HandleRun(ChatHandler* handler, Tail what)
    {
        if (!FromConsole(handler))
            return false;
        std::string name(what);
        while (!name.empty() && name.back() == ' ')
            name.pop_back();
        if (name.empty())
        {
            handler->SendErrorMessage("Syntax: .mwclass selftest run <case|all> (.mwclass selftest list)");
            return false;
        }
        std::vector<std::string> lines;
        bool const ok = sMWSelfTest->StartRun(name, lines);
        if (!ok)
        {
            for (std::string const& line : lines)
                handler->SendErrorMessage(line, false);
            return false;
        }
        PrintLines(handler, lines);
        return true;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        if (!FromConsole(handler))
            return false;
        std::vector<std::string> lines;
        sMWSelfTest->Status(lines);
        PrintLines(handler, lines);
        return true;
    }

    static bool HandleAbort(ChatHandler* handler)
    {
        if (!FromConsole(handler))
            return false;
        std::vector<std::string> lines;
        bool const ok = sMWSelfTest->Abort(lines);
        PrintLines(handler, lines);
        return ok;
    }

    static bool HandleRestore(ChatHandler* handler)
    {
        if (!FromConsole(handler))
            return false;
        std::vector<std::string> lines;
        bool const ok = sMWSelfTest->StartRestore(lines);
        if (!ok)
        {
            for (std::string const& line : lines)
                handler->SendErrorMessage(line, false);
            return false;
        }
        PrintLines(handler, lines);
        return true;
    }
};

// The runner's tick, after the maps (World::Update calls OnWorldUpdate once the map threads are joined)
class mwclass_selftest_worldscript : public WorldScript
{
public:
    mwclass_selftest_worldscript() : WorldScript("mwclass_selftest_worldscript", { WORLDHOOK_ON_UPDATE, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_SHUTDOWN }) { }

    void OnStartup() override { sMWSelfTest->OnStartup(); }
    void OnUpdate(uint32 diff) override { sMWSelfTest->Update(diff); }
    void OnShutdown() override { sMWSelfTest->OnShutdown(); }
};

// DESIGN-CHECK M4, review M5: while a run holds the account, every character-list operation of a client on it (the list, create, delete,
// rename, customize, the faction and race changes, declined names, the login) is refused before its handler runs.  The run itself also aborts
// as soon as any session exists (phase 1), so this only covers the ticks in between
class mwclass_selftest_serverscript : public ServerScript
{
public:
    mwclass_selftest_serverscript() : ServerScript("mwclass_selftest_serverscript", { SERVERHOOK_CAN_PACKET_RECEIVE }) { }

    static bool IsCharacterListOpcode(uint16 opcode)
    {
        switch (opcode)
        {
            case CMSG_CHAR_ENUM:
            case CMSG_CHAR_CREATE:
            case CMSG_CHAR_DELETE:
            case CMSG_CHAR_RENAME:
            case CMSG_CHAR_CUSTOMIZE:
            case CMSG_CHAR_FACTION_CHANGE:
            case CMSG_CHAR_RACE_CHANGE:
            case CMSG_SET_PLAYER_DECLINED_NAMES:
            case CMSG_PLAYER_LOGIN:
            case MSG_MW_LOGIN_IDENTITY:     // MW-DEV 18.19a
                return true;
            default:
                return false;
        }
    }

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        uint16 const opcode = packet.GetOpcode();
        if (!session || !IsCharacterListOpcode(opcode))
            return true;
        if (!sMWSelfTest->RefusesLogin(session->GetAccountId()))
            return true;
        if (opcode == CMSG_PLAYER_LOGIN)
            session->SendCharLoginFailed(LoginFailureReason::Failed);
        return false;
    }
};

void AddSC_mwclass_selftest_commandscript()
{
    // Startup only: the configuration is read here once (it is loaded before the scripts), never again
    sMWSelfTest->LoadConfig();
    new mwclass_selftest_commandscript();
    if (sMWSelfTest->IsEnabled())
    {
        new mwclass_selftest_worldscript();
        new mwclass_selftest_serverscript();
    }
}
