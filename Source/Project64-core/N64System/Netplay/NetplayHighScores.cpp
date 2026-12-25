#include "stdafx.h"

#include "NetplayHighScores.h"
#include <stdio.h>
#include <string.h>

using namespace NetplayScores;

CNetplayHighScores::CNetplayHighScores() :
    m_Active(false),
    m_Log(nullptr),
    m_LogContext(nullptr),
    m_Verbose(false),
    m_FedAny(false),
    m_Fed(0),
    m_Results(0),
    m_LoggedBoard(0),
    m_LoggedFinal(false),
    m_KnownScoreTick(0),
    m_KnownTick(0),
    m_HaveBoards(false),
    m_ConnectedMask(0)
{
    memset(m_MatchId, 0, sizeof(m_MatchId));
    HiddenOverlay(m_Shown);
}

bool CNetplayHighScores::GameHasBoards(const std::string & RomInternalName)
{
    size_t Length = RomInternalName.size();
    while (Length > 0 && RomInternalName[Length - 1] == ' ')
    {
        Length--;
    }
    return Length == 18 && RomInternalName.compare(0, Length, "MINIGAME MASTER 64") == 0;
}

void CNetplayHighScores::SetActive(bool Active)
{
    m_Active = Active;
    if (Active && m_Ring.empty())
    {
        SLOT Empty;
        Empty.Tick = UINT64_MAX;
        m_Ring.assign(RingSize, Empty);
    }
}

void CNetplayHighScores::SetLog(LOG_FN Log, void * Context, bool Verbose)
{
    m_Log = Log;
    m_LogContext = Context;
    m_Verbose = Verbose;
}

void CNetplayHighScores::Log(const char * Kind, uint64_t Tick, const std::string & Detail)
{
    if (m_Log != nullptr)
    {
        m_Log(m_LogContext, std::string(Kind) + "," + std::to_string(Tick) + "," + Detail);
    }
}

void CNetplayHighScores::SetBoards(const BOARDS & Boards)
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    m_Boards = Boards;
    m_HaveBoards = true;
}

void CNetplayHighScores::ClearBoards()
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    m_Boards = BOARDS();
    m_HaveBoards = false;
}

void CNetplayHighScores::SetPlayers(const std::string Names[4], uint8_t ConnectedMask, const uint64_t BackTicks[4])
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    for (int Port = 0; Port < 4; Port++)
    {
        m_Names[Port] = Names[Port];
        m_BackTicks[Port] = BackTicks != nullptr ? BackTicks[Port] : 0;
    }
    m_ConnectedMask = ConnectedMask;
}

void CNetplayHighScores::SetMatchId(const uint8_t MatchId[32])
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    memcpy(m_MatchId, MatchId, sizeof(m_MatchId));
}

bool CNetplayHighScores::TakeResult(RESULT & Result)
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    if (m_Queue.empty())
    {
        return false;
    }
    Result = m_Queue.front();
    m_Queue.erase(m_Queue.begin());
    return true;
}

void CNetplayHighScores::ObserveTick(uint64_t Tick, const RDRAM_VIEW & Ram)
{
    if (!m_Active)
    {
        return;
    }
    SLOT & Slot = m_Ring[Tick % RingSize];
    Slot.Tick = Tick;
    ReadSample(Ram, Slot.Sample);
}

void CNetplayHighScores::Restart()
{
    if (!m_Active)
    {
        return;
    }
    for (size_t i = 0; i < m_Ring.size(); i++)
    {
        m_Ring[i].Tick = UINT64_MAX;
    }
    m_FedAny = false;
    m_Fed = 0;
    m_Reader.Reset(true);
    m_LoggedBoard = 0;
    m_LoggedFinal = false;
    Log("score-restart", 0, ",,,this machine took over a running game: a minigame already under way is not reported");
}

void CNetplayHighScores::ConfirmThrough(uint64_t Tick)
{
    if (!m_Active)
    {
        return;
    }
    if (!m_FedAny)
    {
        // Start at the oldest tick there is a sample of. The game's first
        // tick when the match starts here; later when a running game was
        // taken over, and then a minigame already loaded is left alone
        // (the reader was reset with MidGame).
        uint64_t Oldest = UINT64_MAX;
        for (size_t i = 0; i < m_Ring.size(); i++)
        {
            Oldest = m_Ring[i].Tick < Oldest ? m_Ring[i].Tick : Oldest;
        }
        if (Oldest == UINT64_MAX || Oldest > Tick)
        {
            return;
        }
        m_FedAny = true;
        m_Fed = Oldest - 1;
    }
    if (Tick > m_Fed + RingSize)
    {
        m_Fed = Tick - RingSize; // older samples are gone; the reader sees the jump and starts over
    }
    while (m_Fed < Tick)
    {
        m_Fed += 1;
        const SLOT & Slot = m_Ring[m_Fed % RingSize];
        if (Slot.Tick == m_Fed)
        {
            FeedTick(m_Fed, Slot.Sample);
        }
        // A tick with no sample is simply not fed: the reader sees the gap
        // at the next one and starts over, leaving a running round alone
    }
}

void CNetplayHighScores::FeedTick(uint64_t Tick, const SAMPLE & Sample)
{
    RESULT Result;
    bool Latched = m_Reader.Feed((uint32_t)Tick, Sample, Result);
    if (m_Verbose)
    {
        char Text[160];
        if (Sample.Board != m_LoggedBoard)
        {
            const GAME_INFO * Game = FindGame(Sample.Board != 0 ? Sample.Board : m_LoggedBoard);
            snprintf(Text, sizeof(Text), "%u,%X,%X,%s %s (board / load address / size from the game's table; mode %u)%s", (unsigned)Sample.Board, (unsigned)Sample.Load, (unsigned)Sample.Size,
                     Game != nullptr ? Game->Name : "?", Sample.Board != 0 ? "loaded" : "unloaded", (unsigned)Sample.Mode, m_Reader.SkippingRound() ? ", left alone: already running when this machine joined" : "");
            Log(Sample.Board != 0 ? "score-game" : "score-unload", Tick, Text);
            m_LoggedBoard = Sample.Board;
            m_LoggedFinal = false;
        }
        if (Sample.Board != 0 && Sample.Final != m_LoggedFinal)
        {
            snprintf(Text, sizeof(Text), "%u,%u,%02X,final signal %s (board / raw signal / human mask) scores %u %u %u %u%s%s", (unsigned)Sample.Board, (unsigned)Sample.Signal, (unsigned)Sample.HumanMask,
                     Sample.Final ? "on" : "off", (unsigned)Sample.Score[0], (unsigned)Sample.Score[1], (unsigned)Sample.Score[2], (unsigned)Sample.Score[3], Sample.ScoresValid ? "" : ", scores not valid",
                     Sample.HumanValid ? "" : ", human flags not valid");
            Log("score-final", Tick, Text);
            m_LoggedFinal = Sample.Final;
        }
    }
    if (!Latched)
    {
        return;
    }
    m_Results += 1;
    const BOARD_INFO * Info = FindBoard(Result.Game, Result.Board);
    // A round shorter than the board allows is not a round (the final
    // signal coming back on a result screen): the server would refuse it
    // from every player alike, so it is not handed on
    bool TooShort = Info == nullptr || Result.RoundTicks < Info->ShortestRound;
    size_t Before = 0, After = 0;
    {
        std::lock_guard<std::mutex> Guard(m_Lock);
        Before = m_Scores.size();
        AddLocalScores(Result, m_Names, PlayersOfRound(Result, m_ConnectedMask, m_BackTicks), m_MatchId, m_Scores);
        After = m_Scores.size();
        if (!TooShort)
        {
            m_Queue.push_back(Result);
        }
    }
    char Text[200];
    snprintf(Text, sizeof(Text), "%u,%u,%02X,%s: scores %u %u %u %u (board / round ticks / human mask), %u for the list%s", (unsigned)Result.Board, (unsigned)Result.RoundTicks, (unsigned)Result.HumanMask,
             Info != nullptr ? Info->Name : "?", (unsigned)Result.Score[0], (unsigned)Result.Score[1], (unsigned)Result.Score[2], (unsigned)Result.Score[3], (unsigned)(After - Before),
             TooShort ? ", NOT reported: round too short" : "");
    Log("score-latch", Tick, Text);
}

bool CNetplayHighScores::PresentFrame(uint64_t Tick, const RDRAM_VIEW * Live, bool Ended, NETPLAY_OVERLAY & Overlay)
{
    HiddenOverlay(Overlay);
    if (m_Active && !Ended)
    {
        const READER_STATE & State = m_Reader.State();
        if (State.ResultShowing)
        {
            if (m_KnownScoreTick != State.Result.ScoreTick || m_KnownTick == 0)
            {
                m_KnownScoreTick = State.Result.ScoreTick;
                m_KnownTick = (uint32_t)Tick;
            }
            // What is on screen now can be a few ticks ahead of the newest
            // confirmed tick: take the list away as soon as the minigame is
            // seen unloading there, or its "Play again" box opening
            bool Hide = Live != nullptr && (!FragmentStillLive(*Live, State.Board, State.LoadAddress) || ResultBoxOpen(*Live, State.Board, State.LoadAddress));
            std::lock_guard<std::mutex> Guard(m_Lock);
            BuildOverlay(m_HaveBoards ? &m_Boards : nullptr, State, m_Scores, m_KnownTick, (uint32_t)Tick, Hide, Overlay);
        }
        else
        {
            m_KnownTick = 0;
        }
    }
    if (memcmp(&Overlay, &m_Shown, sizeof(Overlay)) == 0)
    {
        return false;
    }
    m_Shown = Overlay;
    return true;
}
