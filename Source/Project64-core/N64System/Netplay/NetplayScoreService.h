#pragma once
// The app's one connection to the leaderboard, shared by the lobby and the
// game: a CScoreClient (NetplayScoreClient.h) polled from a small thread of
// its own, so fetching the boards and reporting a finished minigame never
// waits on the emulation or the window thread, and a report keeps being
// re-sent after the game that made it has closed.
//
// Everything here may be called from any thread. Nothing blocks.
#include "NetplayScoreClient.h"
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class CNetplayScoreService
{
public:
    CNetplayScoreService();
    ~CNetplayScoreService();

    // The one the app uses
    static CNetplayScoreService & Instance();

    // Points the service at a connect-code server and starts its thread.
    // Calling again with the same server changes nothing; with another one,
    // whatever was outstanding is dropped. False when no UDP port could be
    // opened.
    bool Start(const NetAddress & Server);
    // Stops the thread; reports still on their way are given up
    void Stop();
    bool Running() const;

    // Asks the server for a game's boards (again: a fresh copy)
    void RequestBoards(uint16_t Game);
    // The newest copy, when there is one. Serial goes up with every change,
    // so a caller can tell whether it has seen this copy.
    bool Boards(NetplayScores::BOARDS & Out, uint32_t & Serial);
    uint32_t BoardsSerial();

    // Starts reporting a finished minigame; 0 when the service isn't running
    uint32_t Submit(const NetplayScores::REPORT & Report);

    // What happened since the last call, as rows for the netplay log
    // ("kind,tick,a,b,c,detail"): boards arriving, each report's first
    // answer and its end (saved, refused, given up)
    std::vector<std::string> TakeLog();

private:
    CNetplayScoreService(const CNetplayScoreService &);
    CNetplayScoreService & operator=(const CNetplayScoreService &);

    struct WATCH
    {
        uint32_t Handle;
        uint32_t ScoreTick;
        uint16_t Board;
        CScoreClient::REPORT_STATE Last;
    };

    void StopLocked(); // m_StartLock held
    void Run();
    void Watch(); // m_Lock held

    std::mutex m_StartLock; // held for the whole of Start and Stop
    std::mutex m_Lock;      // the client and everything below
    CScoreClient m_Client;
    NetAddress m_Server;
    std::thread m_Thread;
    std::atomic<bool> m_Stop;
    std::atomic<bool> m_Running;
    std::vector<WATCH> m_Watched;
    std::vector<std::string> m_Log;
    CScoreClient::BOARDS_STATE m_LastBoardsState;
    uint32_t m_LastBoardsSerial;
};
