/*
 * MergedWorlds devops: world handoff, spike S1 (DevOpsNotes/plan.md, M0).
 *
 * Moves a live session from this world server process to another one on the same databases, using the client's own redirect opcodes
 * (0x50D connect-to, 0x50F/0x510 suspend and its acknowledgement, 0x511 resume, 0x512 continued session).  The client's names and numbers
 * are the wire truth (client Net/Types.h); the core's enum names 0x511 SMSG_FORCE_SEND_QUEUED_PACKETS and 0x512 CMSG_REDIRECTION_AUTH_PROOF.
 *
 * This is spike code.  It is off unless MW.Handoff.Enabled = 1, and with the key off no path here is reached.  What it does not do, and
 * the product must (plan 6.3, 6.4): standby mode for the incoming process, a handoff record written in the save's transaction, the
 * outgoing process skipping its logout side effects through module hooks, an abort path, and a direct channel between the two processes
 * in place of polling a table.
 */

#ifndef MW_HANDOFF_H
#define MW_HANDOFF_H

#include "Common.h"
#include "DatabaseEnvFwd.h"
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class WorldSession;
class WorldSocket;

class AC_GAME_API MWHandoffMgr
{
public:
    static MWHandoffMgr* instance();

    bool Enabled();
    void Update();                                                                  // world thread, once per World::Update

    // This process hands a session away
    bool Begin(uint32 accountId, std::string const& address, uint16 port, std::string& error);
    void RememberClientDataVersion(uint32 accountId, uint32 clientDataVersion);     // socket thread
    void OnSuspendAck(uint32 accountId, uint32 serial);                             // socket thread
    void OnRedirectFailed(uint32 accountId, uint32 key);                            // socket thread

    // This process takes a session over
    struct Incoming
    {
        std::shared_ptr<WorldSocket> Socket;
        uint32 AccountId = 0;
        std::string AccountName;
        uint32 AccountFlags = 0;
        uint8 Security = 0;
        uint8 Expansion = 0;
        int64 MuteTime = 0;
        uint8 Locale = 0;
        uint32 Recruiter = 0;
        bool IsRecruiter = false;
        uint32 TotalTime = 0;
        // filled from the record
        uint32 Guid = 0;
        bool EnumAnnounced = false;                     // the client announced it reads the MW character-list block (Lane Two's 18.15)
        uint32 Map = 0;
        float X = 0.f, Y = 0.f, Z = 0.f, O = 0.f;
        uint8 Phase = 0;
        uint32 NextPollMS = 0;
        uint32 StartMS = 0;
    };
    void AddIncoming(Incoming&& incoming);                                          // socket thread
    bool IsContinuedSession(WorldSession const* session);
    void OnContinuedSessionReady(WorldSession* session);
    void OnWorldportAck(uint32 accountId);                                          // socket thread

    static uint64 NowMS();

private:
    struct Outgoing
    {
        uint32 Key = 0;
        uint32 Serial = 0;
        uint8 Phase = 0;
        uint32 NextPollMS = 0;
        uint32 StartMS = 0;
    };
    struct Event
    {
        uint8 Type;
        uint32 AccountId;
        uint32 Value;
    };

    void Initialize();
    void UpdateOutgoing(uint32 accountId, Outgoing& out, uint32 nowMS, bool& done);
    void UpdateIncoming(Incoming& in, uint32 nowMS, bool& done);
    void Stamp(uint32 accountId, char const* column);

    bool _initialized = false;
    bool _enabled = false;
    std::mutex _lock;                                   // guards what the socket threads touch: _events, _newIncoming, _clientDataVersions
    std::vector<Event> _events;
    std::vector<Incoming> _newIncoming;
    std::map<uint32, uint32> _clientDataVersions;
    std::map<uint32, Outgoing> _outgoing;               // world thread only, as everything below
    std::vector<Incoming> _incoming;
    std::map<uint32, Incoming> _continued;
};

#define sMWHandoff MWHandoffMgr::instance()

#endif
