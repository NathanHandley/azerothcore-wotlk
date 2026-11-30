/*
 * MergedWorlds devops: commands for the world handoff spike (DevOpsNotes/plan.md, M0 S1).
 *
 *   .mwhandoff <account name> <IPv4 address> <port>     hand that account's session to the world server process at address:port
 *
 * Refused unless MW.Handoff.Enabled = 1 in this process.
 */

#include "AccountMgr.h"
#include "Chat.h"
#include "CommandScript.h"
#include "MWHandoff.h"
#include "RBAC.h"
#include <sstream>

using namespace Acore::ChatCommands;

class mwdevops_commandscript : public CommandScript
{
public:
    mwdevops_commandscript() : CommandScript("mwdevops_commandscript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable commandTable =
        {
            { "mwhandoff", HandleHandoffCommand, rbac::RBAC_PERM_COMMAND_SERVER_SHUTDOWN, Console::Yes }
        };
        return commandTable;
    }

    static bool HandleHandoffCommand(ChatHandler* handler, Tail args)
    {
        std::istringstream in{ std::string(args) };
        std::string accountName, address;
        uint32 port = 0;
        in >> accountName >> address >> port;
        if (accountName.empty() || address.empty() || !port || port > 65535)
        {
            handler->SendErrorMessage("Syntax: .mwhandoff <account name> <IPv4 address> <port>");
            return false;
        }

        uint32 accountId = AccountMgr::GetId(accountName);
        if (!accountId)
        {
            handler->SendErrorMessage("No account '{}'.", accountName);
            return false;
        }

        std::string error;
        if (!sMWHandoff->Begin(accountId, address, uint16(port), error))
        {
            handler->SendErrorMessage("Handoff not started: {}.", error);
            return false;
        }

        handler->PSendSysMessage("Handoff of account {} ({}) to {}:{} started.", accountName, accountId, address, port);
        return true;
    }
};

void AddSC_mwdevops_commandscript()
{
    new mwdevops_commandscript();
}
