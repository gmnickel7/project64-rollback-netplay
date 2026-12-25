#pragma once
// The leaderboard half of the connect-code server (server only): hands out
// tickets, collects each player's report of a finished minigame, stores a
// result once every connected player has reported the same thing, and
// answers "top 3 of every minigame" requests. Plugged into CMatchServer
// through IMatchScores when the server is started with a data folder.
//
// Rules a result must pass before it is stored:
//  - every report carries a ticket made for the address it came from in the
//    last 10 minutes, so a forged sender address gets nowhere;
//  - at least two players were connected, and every one of them reported;
//  - the shared part of every report (all but the sender's own port and
//    ticket) is the same byte for byte; any difference discards the result;
//  - the reports came from at least two internet addresses: a match whose
//    players all share one address does not count (the owner decided
//    2026-12-22), because two copies on one connection are how one person
//    would make up a score;
//  - a known board's scores are inside its cap and step and the round was
//    not shorter than the board allows; a game or board this build does not
//    know is stored anyway and ranked once a later build knows it;
//  - only ports the game marks human and that are connected get an entry; a
//    nickname the name filter refuses gets none, the others still count;
//  - a match id and score tick are stored once, so replays do nothing;
//  - if a connected player has not reported 10 minutes after the first
//    report, the result is discarded.
// Conflicts, discarded results and new top-3 entries go to the server log
// with scrambled sources, never addresses.
#include "NetplayMatch.h"
#include "NetplayScoreBoards.h"
#include "NetplayScoreStore.h"
#include "NetplayScoreWire.h"
#include <map>
#include <set>
#include <string>
#include <vector>

namespace NetplayScores
{
enum
{
    TicketsPerMinute = 30,
    ReportsPerMinute = 60,
    BoardRequestsPerMinute = 60,
    StoredPerHour = 120,
    MaxPending = 2048,
    MaxPendingPerAddress = 16,
    AgreementMs = 600000, // how long the other players have to report
    MaxScoreAddresses = 65536,
    DeadMs = 86400000, // how long a discarded result stays discarded
    MaxDead = 65536,
};

// The boards worked out from stored results and the moderation file
class CBoardSet
{
public:
    void Clear();
    // Adds one result's entries; true when a top 3 changed
    bool Apply(const STORED_RESULT & Result, const MODERATION & Moderation);
    BOARDS Boards(uint16_t Game) const;
    BOARD Board(uint16_t Game, uint16_t Board) const;
    uint64_t Version(uint16_t Game) const;

private:
    std::map<std::pair<uint16_t, uint16_t>, CBoardRank> m_Ranks;
    std::map<uint16_t, uint64_t> m_Versions;
};

// True for a nickname that may appear on a board with this build's rules
bool NameAllowed(const std::string & Name);

// For "netplay-server --check-scores DIR": reads the journal and the
// moderation file without opening anything for writing and without the
// lock. Returns 0 when this build can read them (a journal that does not
// exist yet counts as readable), 1 when not. Summary is for the console.
int CheckScores(const std::string & Dir, std::string & Summary);
} // namespace NetplayScores

class CScoreServer : public IMatchScores
{
public:
    CScoreServer();
    ~CScoreServer();

    // True when the leaderboard is fully on. When false, Problem() says
    // why; tickets may still be answered so apps hear "unavailable"
    // instead of nothing.
    bool Open(const std::string & Dir);
    void Close();
    const std::string & Problem() const;
    // Re-reads moderation.txt and works the boards out again (SIGHUP)
    void ReloadModeration();

    // IMatchScores
    void HandleScorePacket(const NetAddress & From, const uint8_t * Data, size_t Size, std::vector<uint8_t> & Reply) override;
    void PollScores(std::vector<MATCH_SCORE_SEND> & Send, std::vector<std::string> & Log) override;

    NetplayScores::BOARDS Boards(uint16_t Game) const;
    size_t PendingCount() const;
    NetplayScores::CScoreStore & Store();
    // The scramble a source address is stored under ("void src=" takes it as 8 hex digits)
    uint32_t Scramble(const NetAddress & From) const;
    NetplayScores::TICKET MakeTicket(const NetAddress & For) const;

    // Loopback tests have every player on 127.0.0.1. With this on, each UDP
    // port counts as its own internet address (tickets, limits, the
    // two-address rule and the source scramble). Never for a real server.
    void SetPortsAreHomesForTest(bool On);
    // 0 goes back to the real clock (milliseconds since 1970)
    void SetClockForTest(uint64_t NowMs);

private:
    CScoreServer(const CScoreServer &);
    CScoreServer & operator=(const CScoreServer &);

    struct RATE
    {
        uint64_t WindowStartMs = 0;
        uint32_t Count = 0;
    };
    struct RATES
    {
        RATE Tickets, Reports, Boards, Stored;
    };
    enum PENDING_STATE
    {
        Pending_Waiting, // for the other players' reports
        Pending_Writing, // agreed, on its way to disk
        Pending_Refused, // kept for a while so late reports hear why
    };
    struct PENDING
    {
        std::vector<uint8_t> Shared;
        NetplayScores::REPORT Report;
        PENDING_STATE State = Pending_Waiting;
        uint8_t Reason = 0;
        uint8_t HaveMask = 0;
        uint32_t Home[4] = {0, 0, 0, 0};
        NetAddress From[4]; // where to send "saved"
        uint32_t Nonce[4] = {0, 0, 0, 0};
        uint32_t Creator = 0;
        uint64_t FirstMs = 0, ExpireMs = 0;
        uint64_t Seq = 0;
    };

    uint64_t NowMs() const;
    uint32_t HomeOf(const NetAddress & From) const;
    uint32_t ScrambleHome(uint32_t Home) const;
    NetplayScores::TICKET TicketFor(uint32_t Home, uint32_t Time) const;
    bool TicketValid(const NetplayScores::TICKET & Ticket, uint32_t Home, uint64_t Now) const;
    RATES * RatesFor(uint32_t Home);
    static bool Allow(RATE & Rate, uint32_t Limit, uint64_t WindowMs, uint64_t Now);
    static bool OverLimit(const RATE & Rate, uint32_t Limit, uint64_t WindowMs, uint64_t Now);
    void HandleReport(const NetAddress & From, uint32_t Home, uint32_t Nonce, const NetplayScores::REPORT & Report, uint64_t Now, NetplayScores::REPORT_ANSWER & Answer);
    void Complete(const std::string & Key, PENDING & Pending, uint64_t Now);
    void RefusePending(PENDING & Pending, uint8_t Reason, uint64_t Now);
    void FillSaved(NetplayScores::REPORT_ANSWER & Answer, uint16_t Game, uint16_t Board) const;
    void Rebuild();
    void Sweep(uint64_t Now);
    std::string Sources(const PENDING & Pending, int ExceptPort) const;

    NetplayScores::CScoreStore m_Store;
    NetplayScores::MODERATION m_Moderation;
    NetplayScores::CBoardSet m_Boards;
    std::string m_Problem;
    // Match id + score tick of every stored result, with its game and board
    std::map<std::string, std::pair<uint16_t, uint16_t>> m_Seen;
    std::map<std::string, PENDING> m_Pending;
    std::map<uint64_t, std::string> m_Writing; // seq to key
    std::map<uint32_t, RATES> m_Rates;
    // Ticket requests are counted apart from the rest: they come before an
    // address has proved itself, so made-up sender addresses can fill this
    // table but never the one above (which only takes addresses that
    // showed a valid ticket)
    std::map<uint32_t, RATE> m_TicketRates;
    // Results that were discarded (conflict, one address, a silent player)
    // stay discarded for a day, also after the refusal itself is forgotten:
    // key, {forget at, reason}
    std::map<std::string, std::pair<uint64_t, uint8_t>> m_Dead;
    std::vector<std::string> m_Log;
    uint64_t m_LastSweepMs;
    uint64_t m_TestClockMs;
    bool m_PortsAreHomes;
    bool m_DiskLowLogged;
};
