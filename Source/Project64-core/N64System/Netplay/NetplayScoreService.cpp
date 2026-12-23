#include "stdafx.h"

#include "NetplayScoreService.h"
#include <chrono>
#include <stdio.h>

namespace
{
std::string Row(const char * Kind, unsigned Tick, unsigned A, unsigned B, const std::string & Detail)
{
    char Head[96];
    snprintf(Head, sizeof(Head), "%s,%u,%u,%u,,", Kind, Tick, A, B);
    return Head + Detail;
}
} // namespace

CNetplayScoreService::CNetplayScoreService() :
    m_Stop(false),
    m_Running(false),
    m_LastBoardsState(CScoreClient::Boards_Idle),
    m_LastBoardsSerial(0)
{
}

CNetplayScoreService::~CNetplayScoreService()
{
    Stop();
}

CNetplayScoreService & CNetplayScoreService::Instance()
{
    static CNetplayScoreService Service;
    return Service;
}

bool CNetplayScoreService::Start(const NetAddress & Server)
{
    // The lobby (window thread) and the game (emulation thread) may both
    // call this: one at a time
    std::lock_guard<std::mutex> StartGuard(m_StartLock);
    {
        std::lock_guard<std::mutex> Guard(m_Lock);
        if (m_Running && m_Server.Ip == Server.Ip && m_Server.Port == Server.Port)
        {
            return true;
        }
    }
    StopLocked();
    std::lock_guard<std::mutex> Guard(m_Lock);
    if (!m_Client.Open(Server))
    {
        m_Log.push_back(Row("score-server", 0, 0, 0, "could not open a port for the leaderboard: " + m_Client.LastError()));
        return false;
    }
    m_Server = Server;
    m_Watched.clear();
    m_LastBoardsState = CScoreClient::Boards_Idle;
    m_LastBoardsSerial = m_Client.BoardsSerial();
    m_Stop = false;
    m_Running = true;
    m_Thread = std::thread(&CNetplayScoreService::Run, this);
    return true;
}

void CNetplayScoreService::Stop()
{
    std::lock_guard<std::mutex> StartGuard(m_StartLock);
    StopLocked();
}

void CNetplayScoreService::StopLocked()
{
    m_Stop = true;
    if (m_Thread.joinable())
    {
        m_Thread.join();
    }
    std::lock_guard<std::mutex> Guard(m_Lock);
    if (m_Running)
    {
        m_Client.Close();
        m_Running = false;
    }
}

bool CNetplayScoreService::Running() const
{
    return m_Running;
}

void CNetplayScoreService::Run()
{
    while (!m_Stop)
    {
        {
            std::lock_guard<std::mutex> Guard(m_Lock);
            m_Client.Poll();
            Watch();
        }
        // The server answers within a ping; 20 ms keeps the first report of
        // a result well inside the second after it
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void CNetplayScoreService::Watch()
{
    CScoreClient::BOARDS_STATE State = m_Client.BoardsState();
    uint32_t Serial = m_Client.BoardsSerial();
    if (Serial != m_LastBoardsSerial)
    {
        const NetplayScores::BOARDS & Boards = m_Client.Boards();
        size_t Rows = 0;
        for (size_t i = 0; i < Boards.Boards.size(); i++)
        {
            Rows += Boards.Boards[i].Rows.size();
        }
        m_Log.push_back(Row("score-boards", 0, (unsigned)Boards.Boards.size(), (unsigned)Rows, "boards / rows: leaderboard copy arrived"));
        m_LastBoardsSerial = Serial;
    }
    if (State != m_LastBoardsState)
    {
        if (State == CScoreClient::Boards_Failed)
        {
            uint8_t Reason = m_Client.BoardsReason();
            m_Log.push_back(Row("score-boards", 0, 0, Reason, std::string("no leaderboard copy: ") + (Reason != 0 ? NetplayScores::ReasonText(Reason) : "the server did not answer")));
        }
        m_LastBoardsState = State;
    }
    for (size_t i = 0; i < m_Watched.size();)
    {
        WATCH & Item = m_Watched[i];
        CScoreClient::REPORT_STATUS Status = m_Client.ReportStatus(Item.Handle);
        if (Status.State == Item.Last)
        {
            i++;
            continue;
        }
        Item.Last = Status.State;
        bool Over = true;
        switch (Status.State)
        {
        case CScoreClient::Report_Waiting:
            m_Log.push_back(Row("score-report", Item.ScoreTick, Item.Board, Status.Have, "board / reports the server has: waiting for the other players' reports"));
            Over = false;
            break;
        case CScoreClient::Report_Saved:
            m_Log.push_back(Row("score-report", Item.ScoreTick, Item.Board, 0, "board: saved by the leaderboard"));
            break;
        case CScoreClient::Report_Refused:
            m_Log.push_back(Row("score-report", Item.ScoreTick, Item.Board, Status.Reason, std::string("board / reason: not saved. ") + NetplayScores::ReasonText(Status.Reason)));
            break;
        case CScoreClient::Report_GaveUp:
            m_Log.push_back(Row("score-report", Item.ScoreTick, Item.Board, 0, "board: no answer from the leaderboard, given up"));
            break;
        case CScoreClient::Report_Unknown:
            break;
        default:
            Over = false;
            break;
        }
        if (Over)
        {
            m_Watched.erase(m_Watched.begin() + i);
        }
        else
        {
            i++;
        }
    }
}

void CNetplayScoreService::RequestBoards(uint16_t Game)
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    if (m_Running)
    {
        m_Client.RequestBoards(Game);
        m_LastBoardsState = CScoreClient::Boards_Asking;
    }
}

bool CNetplayScoreService::Boards(NetplayScores::BOARDS & Out, uint32_t & Serial)
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    Serial = m_Client.BoardsSerial();
    if (!m_Running || m_Client.Boards().Game == 0)
    {
        return false;
    }
    Out = m_Client.Boards();
    return true;
}

uint32_t CNetplayScoreService::BoardsSerial()
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    return m_Client.BoardsSerial();
}

uint32_t CNetplayScoreService::Submit(const NetplayScores::REPORT & Report)
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    if (!m_Running)
    {
        return 0;
    }
    WATCH Item;
    Item.Handle = m_Client.Submit(Report);
    Item.ScoreTick = Report.ScoreTick;
    Item.Board = Report.Board;
    Item.Last = CScoreClient::Report_Sending;
    m_Watched.push_back(Item);
    return Item.Handle;
}

std::vector<std::string> CNetplayScoreService::TakeLog()
{
    std::lock_guard<std::mutex> Guard(m_Lock);
    std::vector<std::string> Out;
    Out.swap(m_Log);
    return Out;
}
