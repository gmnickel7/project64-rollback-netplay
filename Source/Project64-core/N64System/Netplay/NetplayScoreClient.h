#pragma once
// The app's side of the leaderboard: fetches the boards of a game and
// reports finished minigames to the connect-code server, re-sending until
// the server says "saved" or "refused". No thread of its own and nothing
// blocks: call Poll() often (every frame or every few milliseconds) from
// one thread, and read the results whenever convenient. It uses a UDP port
// of its own, so the netplay link's packets are never mixed with these.
//
// A report is sent at once, again after 1, 2, 4 and 8 seconds, then every
// 10 seconds for up to 10 minutes. The ticket every request needs is
// fetched and renewed here (when it runs out, or when the server says it
// was made for another address).
#include "NetplayScoreBoards.h"
#include "NetplayScoreWire.h"
#include "NetplaySocket.h"
#include <stdint.h>
#include <vector>

class CScoreClient
{
public:
    enum REPORT_STATE
    {
        Report_Unknown, // no such handle (never given out, or long finished and forgotten)
        Report_Sending, // no answer from the server yet
        Report_Waiting, // the server has it and waits for the other players' reports
        Report_Saved,   // stored; Board holds the minigame's new top rows
        Report_Refused, // the server said no; Reason says why (NetplayScores::RefuseReason)
        Report_GaveUp,  // no "saved" or "refused" within 10 minutes, or the client is closed
    };
    struct REPORT_STATUS
    {
        REPORT_STATE State = Report_Unknown;
        uint8_t Have = 0, Need = 0; // while waiting: reports the server has, of how many
        uint8_t Reason = 0;
        NetplayScores::BOARD Board;
    };
    enum BOARDS_STATE
    {
        Boards_Idle,   // never asked
        Boards_Asking, // a request is on its way (Boards() still holds the last copy)
        Boards_Ready,  // Boards() is the server's answer
        Boards_Failed, // no answer in time, or the server said no (BoardsReason)
    };
    enum
    {
        GiveUpReportMs = 600000,
        GiveUpBoardsMs = 60000,
        MaxReports = 64, // remembered at once; the oldest finished ones are forgotten first
    };

    CScoreClient();
    ~CScoreClient();

    // Opens a UDP port and remembers the server. False when no port could
    // be opened (LastError). Opening again drops everything outstanding.
    bool Open(const NetAddress & Server);
    void Close();
    bool IsOpen() const;
    const std::string & LastError() const;

    // Sends and receives whatever is due. Never waits.
    void Poll();
    // The same with the caller's clock (milliseconds, any start), for tests
    void PollAt(uint64_t NowMs);

    // Asks for the top 3 of every minigame of a game. Asking again while a
    // request is under way starts over.
    void RequestBoards(uint16_t Game);
    BOARDS_STATE BoardsState() const;
    uint8_t BoardsReason() const;
    // The newest copy: the server's answer, updated with the board that
    // comes back with each saved report. Game is 0 until a first copy arrives.
    const NetplayScores::BOARDS & Boards() const;
    // Goes up every time Boards() changes
    uint32_t BoardsSerial() const;
    // Takes over a copy from elsewhere (another player in the lobby holds a
    // newer one) when its Version is higher than the one held
    bool AdoptBoards(const NetplayScores::BOARDS & Boards);

    // Starts reporting one finished minigame. Returns a handle for
    // ReportStatus (never 0).
    uint32_t Submit(const NetplayScores::REPORT & Report);
    REPORT_STATUS ReportStatus(uint32_t Handle) const;
    // Reports still being sent
    size_t ActiveReports() const;

    // The wait before re-send number Attempt (1 is the first re-send)
    static uint32_t ResendDelayMs(uint32_t Attempt);

private:
    CScoreClient(const CScoreClient &);
    CScoreClient & operator=(const CScoreClient &);

    struct PENDING_REPORT
    {
        uint32_t Handle = 0;
        uint32_t Nonce = 0;
        NetplayScores::REPORT Report;
        REPORT_STATUS Status;
        uint64_t StartMs = 0, NextSendMs = 0;
        uint32_t Sends = 0;
        bool Started = false;
        bool QuickAsk = false;
    };

    static bool Active(const PENDING_REPORT & Report);
    void Receive(uint64_t Now);
    void OnPacket(const uint8_t * Data, size_t Size, uint64_t Now);
    void DropTicket(uint64_t Now);
    void FailAll(uint8_t Reason);
    bool NeedTicket() const;
    uint32_t NewNonce();

    CUdpSocket m_Socket;
    NetAddress m_Server;
    uint64_t m_NowMs;
    uint32_t m_NextNonce, m_NextHandle;

    bool m_HaveTicket;
    NetplayScores::TICKET m_Ticket;
    uint64_t m_TicketUntilMs; // on this PC's clock
    uint64_t m_TicketAskAtMs;
    uint32_t m_TicketAsks;
    uint64_t m_TicketDroppedMs;

    BOARDS_STATE m_BoardsState;
    uint8_t m_BoardsReason;
    uint16_t m_BoardsGame;
    uint32_t m_BoardsNonce;
    bool m_BoardsStarted;
    uint64_t m_BoardsStartMs, m_BoardsNextSendMs;
    uint32_t m_BoardsSends;
    NetplayScores::BOARDS m_Boards;
    uint32_t m_BoardsSerial;

    std::vector<PENDING_REPORT> m_Reports;
};
