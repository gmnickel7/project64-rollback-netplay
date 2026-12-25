#pragma once
// The global high scores of one netplay match, as the netplay driver sees
// them: it owns the score reader, the copy of the boards and this match's
// own scores, and gives the driver two things: each finished minigame's
// RESULT, once, and the text to draw over the result screen.
// Free of emulator and network code so it can be unit tested (Netplay/Tests).
//
// It is switched on only for Minigame Master 64. Switched off, every call
// returns at once and nothing is read.
//
// How it stays correct with rollback (see also NetplayScoreReader.h):
//  - ObserveTick is called at every tick's safe point, live or re-run after
//    a rollback. It only reads memory and keeps a small sample per tick;
//    a re-run tick's sample replaces the one from the timeline thrown away.
//  - ConfirmThrough is called on live ticks with the newest tick whose
//    inputs are final for every player. The samples up to it are handed to
//    the reader in tick order, each tick once and never again. Only that
//    decides what a result is, so a predicted or re-run tick can never
//    raise or change one.
//  - Restart is called when this machine takes over a running game (a
//    player rejoining): the ticks before it were never seen here.
// It never writes to the game's memory and is not part of any snapshot or
// state hash.
//
// Threads: SetBoards, ClearBoards, SetPlayers, SetMatchId and TakeResult
// may be called from any thread. Everything else belongs to the emulation
// thread.
#include "NetplayScoreBoards.h"
#include "NetplayScoreOverlay.h"
#include "NetplayScoreReader.h"
#include <mutex>
#include <string>
#include <vector>

class CNetplayHighScores
{
public:
    // Receives log rows in the netplay log's form ("kind,tick,a,b,c,detail")
    typedef void (*LOG_FN)(void * Context, const std::string & Line);

    CNetplayHighScores();

    // Whether a game has boards, by the internal name in its ROM header
    // (trailing spaces ignored). Every version of Minigame Master 64 has
    // the same internal name, so all of them are in.
    static bool GameHasBoards(const std::string & RomInternalName);

    void SetActive(bool Active);
    bool Active() const
    {
        return m_Active;
    }
    // Verbose: also log every minigame load and unload and every change of
    // the final signal, not only results
    void SetLog(LOG_FN Log, void * Context, bool Verbose);

    // ---- Any thread ----
    // The newest copy of the global boards (lobby open, match start, after
    // a result was saved). Without one nothing is drawn.
    void SetBoards(const NetplayScores::BOARDS & Boards);
    void ClearBoards();
    // The match's nicknames by port, as typed; "" for a port that must not
    // get a row (no player, or a restricted name). ConnectedMask bit n =
    // port n is a player still in the game. BackTicks: the tick each port
    // came back on after dropping out, 0 = never left (null: nobody did);
    // see PlayersOfRound.
    void SetPlayers(const std::string Names[4], uint8_t ConnectedMask, const uint64_t BackTicks[4] = nullptr);
    void SetMatchId(const uint8_t MatchId[32]);
    // Each finished minigame's result comes out here once, oldest first
    bool TakeResult(NetplayScores::RESULT & Result);

    // ---- Emulation thread ----
    void ObserveTick(uint64_t Tick, const NetplayScores::RDRAM_VIEW & Ram);
    void ConfirmThrough(uint64_t Tick);
    void Restart();
    // The text for the frame about to be shown. Tick: that frame's tick.
    // Live: the game's memory as it is now (may be a predicted tick; only
    // used to take the list away sooner, never to decide a result), or
    // null. Ended: the session is over. True when Overlay differs from
    // what the last call gave, so the plugin only has to be told then.
    bool PresentFrame(uint64_t Tick, const NetplayScores::RDRAM_VIEW * Live, bool Ended, NETPLAY_OVERLAY & Overlay);

    const NetplayScores::READER_STATE & State() const
    {
        return m_Reader.State();
    }
    uint64_t ConfirmedTick() const
    {
        return m_Fed;
    }
    uint64_t Results() const
    {
        return m_Results;
    }

private:
    CNetplayHighScores(const CNetplayHighScores &);
    CNetplayHighScores & operator=(const CNetplayHighScores &);

    enum
    {
        RingSize = 256, // ticks of samples kept; the newest confirmed tick is never this far behind
    };
    struct SLOT
    {
        uint64_t Tick;
        NetplayScores::SAMPLE Sample;
    };

    void FeedTick(uint64_t Tick, const NetplayScores::SAMPLE & Sample);
    void Log(const char * Kind, uint64_t Tick, const std::string & Detail);

    bool m_Active;
    LOG_FN m_Log;
    void * m_LogContext;
    bool m_Verbose;

    // Emulation thread
    NetplayScores::CScoreReader m_Reader;
    std::vector<SLOT> m_Ring;
    bool m_FedAny;  // m_Fed is set
    uint64_t m_Fed; // newest tick handed to the reader
    uint64_t m_Results;
    uint16_t m_LoggedBoard;
    bool m_LoggedFinal;
    uint32_t m_KnownScoreTick; // the result the list is being shown for
    uint32_t m_KnownTick;      // presented tick on which it was first known
    NETPLAY_OVERLAY m_Shown;   // what the last PresentFrame gave

    // Shared with other threads
    std::mutex m_Lock;
    bool m_HaveBoards;
    NetplayScores::BOARDS m_Boards;
    std::string m_Names[4];
    uint8_t m_ConnectedMask;
    uint64_t m_BackTicks[4] = {0, 0, 0, 0};
    uint8_t m_MatchId[32];
    std::vector<NetplayScores::LOCAL_SCORE> m_Scores; // this match's, oldest first
    std::vector<NetplayScores::RESULT> m_Queue;
};
