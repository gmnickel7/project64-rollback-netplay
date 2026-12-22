#include "stdafx.h"

#include "NetplayScoreClient.h"
#include <chrono>
#include <random>

using namespace NetplayScores;

CScoreClient::CScoreClient() :
    m_NowMs(0),
    m_NextNonce(1),
    m_NextHandle(1),
    m_HaveTicket(false),
    m_TicketUntilMs(0),
    m_TicketAskAtMs(0),
    m_TicketAsks(0),
    m_TicketDroppedMs(0),
    m_BoardsState(Boards_Idle),
    m_BoardsReason(Reason_None),
    m_BoardsGame(0),
    m_BoardsNonce(0),
    m_BoardsStarted(false),
    m_BoardsStartMs(0),
    m_BoardsNextSendMs(0),
    m_BoardsSends(0),
    m_BoardsSerial(0)
{
    // Nonces only pair answers with requests; they start somewhere random so
    // an answer to an earlier run of the app is not taken for a new one
    std::random_device Random;
    m_NextNonce = (uint32_t)Random();
}

CScoreClient::~CScoreClient()
{
    Close();
}

bool CScoreClient::Open(const NetAddress & Server)
{
    Close();
    m_Server = Server;
    return m_Socket.Open(0);
}

void CScoreClient::Close()
{
    m_Socket.Close();
    m_HaveTicket = false;
    m_TicketAskAtMs = 0;
    m_TicketAsks = 0;
    m_TicketDroppedMs = 0;
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        if (Active(m_Reports[i]))
        {
            m_Reports[i].Status.State = Report_GaveUp;
        }
    }
    if (m_BoardsState == Boards_Asking)
    {
        m_BoardsState = Boards_Failed;
        m_BoardsReason = Reason_None;
    }
}

bool CScoreClient::IsOpen() const
{
    return m_Socket.IsOpen();
}

const std::string & CScoreClient::LastError() const
{
    return m_Socket.LastError();
}

uint32_t CScoreClient::ResendDelayMs(uint32_t Attempt)
{
    // 1, 2, 4, 8 seconds, then every 10
    return Attempt >= 1 && Attempt <= 4 ? 1000u << (Attempt - 1) : 10000u;
}

bool CScoreClient::Active(const PENDING_REPORT & Report)
{
    return Report.Status.State == Report_Sending || Report.Status.State == Report_Waiting;
}

uint32_t CScoreClient::NewNonce()
{
    m_NextNonce++;
    if (m_NextNonce == 0)
    {
        m_NextNonce = 1;
    }
    return m_NextNonce;
}

size_t CScoreClient::ActiveReports() const
{
    size_t Count = 0;
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        Count += Active(m_Reports[i]) ? 1 : 0;
    }
    return Count;
}

bool CScoreClient::NeedTicket() const
{
    return m_BoardsState == Boards_Asking || ActiveReports() != 0;
}

void CScoreClient::RequestBoards(uint16_t Game)
{
    m_BoardsGame = Game;
    m_BoardsReason = Reason_None;
    if (!IsOpen())
    {
        m_BoardsState = Boards_Failed;
        return;
    }
    m_BoardsState = Boards_Asking;
    m_BoardsNonce = NewNonce();
    m_BoardsStarted = false; // its clock starts at the next Poll
    m_BoardsNextSendMs = 0;
    m_BoardsSends = 0;
}

CScoreClient::BOARDS_STATE CScoreClient::BoardsState() const
{
    return m_BoardsState;
}

uint8_t CScoreClient::BoardsReason() const
{
    return m_BoardsReason;
}

const BOARDS & CScoreClient::Boards() const
{
    return m_Boards;
}

uint32_t CScoreClient::BoardsSerial() const
{
    return m_BoardsSerial;
}

bool CScoreClient::AdoptBoards(const BOARDS & Boards)
{
    if (Boards.Game == 0 || (m_Boards.Game == Boards.Game && Boards.Version <= m_Boards.Version))
    {
        return false;
    }
    m_Boards = Boards;
    m_BoardsSerial++;
    return true;
}

uint32_t CScoreClient::Submit(const REPORT & Report)
{
    // Room for the new one: the oldest finished report goes first, and when
    // every one is still being sent, the oldest of those
    if (m_Reports.size() >= MaxReports)
    {
        size_t Drop = 0;
        for (size_t i = 0; i < m_Reports.size(); i++)
        {
            if (!Active(m_Reports[i]))
            {
                Drop = i;
                break;
            }
        }
        m_Reports.erase(m_Reports.begin() + Drop);
    }
    PENDING_REPORT Item;
    Item.Handle = m_NextHandle++;
    if (m_NextHandle == 0)
    {
        m_NextHandle = 1;
    }
    Item.Nonce = NewNonce();
    Item.Report = Report;
    Item.Status.State = IsOpen() ? Report_Sending : Report_GaveUp;
    Item.NextSendMs = 0; // sent at the next Poll, where its clock starts too
    m_Reports.push_back(Item);
    return Item.Handle;
}

CScoreClient::REPORT_STATUS CScoreClient::ReportStatus(uint32_t Handle) const
{
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        if (m_Reports[i].Handle == Handle)
        {
            return m_Reports[i].Status;
        }
    }
    return REPORT_STATUS();
}

void CScoreClient::Poll()
{
    PollAt((uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

void CScoreClient::DropTicket(uint64_t Now)
{
    if (m_HaveTicket)
    {
        m_HaveTicket = false;
        // At once, unless a ticket was dropped moments ago: a server that
        // refuses every ticket must not be asked in a tight loop
        m_TicketAskAtMs = m_TicketDroppedMs != 0 && Now < m_TicketDroppedMs + 5000 ? m_TicketDroppedMs + 5000 : Now;
        m_TicketDroppedMs = Now;
        m_TicketAsks = 0;
    }
}

void CScoreClient::FailAll(uint8_t Reason)
{
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        if (Active(m_Reports[i]))
        {
            m_Reports[i].Status.State = Report_Refused;
            m_Reports[i].Status.Reason = Reason;
        }
    }
    if (m_BoardsState == Boards_Asking)
    {
        m_BoardsState = Boards_Failed;
        m_BoardsReason = Reason;
    }
}

void CScoreClient::OnPacket(const uint8_t * Data, size_t Size, uint64_t Now)
{
    if (!IsScorePacket(Data, Size))
    {
        return;
    }
    if (PacketScoreVersion(Data, Size) != ScoreVersion)
    {
        // A server with another leaderboard version: nothing here will work
        FailAll(Reason_Version);
        return;
    }
    uint8_t Sub = PacketSubType(Data, Size);
    if (Sub == Sub_Ticket)
    {
        uint8_t Reason = 0;
        TICKET Ticket;
        uint16_t ValidSeconds = 0;
        if (!DecodeTicket(Data, Size, Reason, Ticket, ValidSeconds))
        {
            return;
        }
        if (Reason == Reason_Busy)
        {
            return; // asked again on the usual schedule
        }
        if (Reason != Reason_None)
        {
            FailAll(Reason);
            return;
        }
        m_HaveTicket = true;
        m_Ticket = Ticket;
        // Renewed a minute early, so a request never travels with a ticket
        // that runs out on the way
        uint32_t ValidMs = ValidSeconds > 120 ? (uint32_t)(ValidSeconds - 60) * 1000 : (uint32_t)ValidSeconds * 500;
        m_TicketUntilMs = Now + ValidMs;
        m_TicketAsks = 0;
        return;
    }
    if (Sub == Sub_ReportAnswer)
    {
        REPORT_ANSWER Answer;
        if (!DecodeReportAnswer(Data, Size, Answer))
        {
            return;
        }
        for (size_t i = 0; i < m_Reports.size(); i++)
        {
            PENDING_REPORT & Item = m_Reports[i];
            if (Item.Nonce != Answer.Nonce || !Active(Item))
            {
                continue;
            }
            if (Answer.Status == Answer_Waiting)
            {
                Item.Status.State = Report_Waiting;
                Item.Status.Have = Answer.Have;
                Item.Status.Need = Answer.Need;
                if (Answer.Have >= Answer.Need && !Item.QuickAsk)
                {
                    // Everyone has reported and the result is on its way to
                    // disk: ask once more shortly instead of seconds later
                    Item.QuickAsk = true;
                    if (Item.NextSendMs > Now + 300)
                    {
                        Item.NextSendMs = Now + 300;
                    }
                }
            }
            else if (Answer.Status == Answer_Saved)
            {
                Item.Status.State = Report_Saved;
                Item.Status.Reason = Reason_None;
                Item.Status.Board = Answer.Board;
                if (m_Boards.Game == Answer.Game)
                {
                    bool Placed = false;
                    for (size_t b = 0; b < m_Boards.Boards.size(); b++)
                    {
                        if (m_Boards.Boards[b].Board == Answer.Board.Board)
                        {
                            m_Boards.Boards[b] = Answer.Board;
                            Placed = true;
                        }
                    }
                    if (!Placed)
                    {
                        m_Boards.Boards.push_back(Answer.Board);
                    }
                    if (Answer.Version > m_Boards.Version)
                    {
                        m_Boards.Version = Answer.Version;
                    }
                    m_BoardsSerial++;
                }
            }
            else if (Answer.Reason == Reason_Ticket)
            {
                // Run out, or this PC's internet address changed: a fresh
                // ticket, then the report goes out again at once
                DropTicket(Now);
                Item.NextSendMs = Now;
            }
            else if (Answer.Reason != Reason_Busy)
            {
                Item.Status.State = Report_Refused;
                Item.Status.Reason = Answer.Reason;
            }
            return;
        }
        return;
    }
    if (Sub == Sub_Boards)
    {
        uint32_t Nonce = 0;
        uint8_t Reason = 0;
        BOARDS Boards;
        if (!DecodeBoards(Data, Size, Nonce, Reason, Boards) || m_BoardsState != Boards_Asking || Nonce != m_BoardsNonce)
        {
            return;
        }
        if (Reason == Reason_Ticket)
        {
            DropTicket(Now);
            m_BoardsNextSendMs = Now;
        }
        else if (Reason == Reason_None && Boards.Game == m_BoardsGame)
        {
            m_Boards = Boards;
            m_BoardsSerial++;
            m_BoardsState = Boards_Ready;
        }
        else if (Reason != Reason_Busy)
        {
            m_BoardsState = Boards_Failed;
            m_BoardsReason = Reason;
        }
    }
}

void CScoreClient::Receive(uint64_t Now)
{
    uint8_t Buffer[1500];
    NetAddress From;
    int Got;
    while ((Got = m_Socket.RecvFrom(From, Buffer, sizeof(Buffer))) >= 0)
    {
        if (From == m_Server)
        {
            OnPacket(Buffer, (size_t)Got, Now);
        }
    }
}

void CScoreClient::PollAt(uint64_t Now)
{
    m_NowMs = Now;
    if (!IsOpen())
    {
        return;
    }
    Receive(Now);

    // Give up on what has taken too long
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        PENDING_REPORT & Item = m_Reports[i];
        if (!Item.Started)
        {
            Item.Started = true;
            Item.StartMs = Now;
        }
        if (Active(Item) && Now - Item.StartMs >= GiveUpReportMs)
        {
            Item.Status.State = Report_GaveUp;
        }
    }
    if (m_BoardsState == Boards_Asking && !m_BoardsStarted)
    {
        m_BoardsStarted = true;
        m_BoardsStartMs = Now;
    }
    if (m_BoardsState == Boards_Asking && Now - m_BoardsStartMs >= GiveUpBoardsMs)
    {
        m_BoardsState = Boards_Failed;
        m_BoardsReason = Reason_None;
    }
    if (!NeedTicket())
    {
        return;
    }

    std::vector<uint8_t> Packet;
    if (m_HaveTicket && Now >= m_TicketUntilMs)
    {
        DropTicket(Now);
    }
    if (!m_HaveTicket)
    {
        if (Now >= m_TicketAskAtMs)
        {
            EncodeTicketRequest(Packet);
            m_Socket.SendTo(m_Server, Packet.data(), Packet.size());
            m_TicketAsks++;
            m_TicketAskAtMs = Now + ResendDelayMs(m_TicketAsks);
        }
        // The clocks of work that has not been sent yet start with the ticket
        return;
    }
    if (m_BoardsState == Boards_Asking && Now >= m_BoardsNextSendMs)
    {
        EncodeBoardRequest(Packet, m_Ticket, m_BoardsNonce, m_BoardsGame);
        m_Socket.SendTo(m_Server, Packet.data(), Packet.size());
        m_BoardsSends++;
        m_BoardsNextSendMs = Now + ResendDelayMs(m_BoardsSends);
    }
    for (size_t i = 0; i < m_Reports.size(); i++)
    {
        PENDING_REPORT & Item = m_Reports[i];
        if (!Active(Item) || Now < Item.NextSendMs)
        {
            continue;
        }
        EncodeReport(Packet, m_Ticket, Item.Nonce, Item.Report);
        m_Socket.SendTo(m_Server, Packet.data(), Packet.size());
        Item.Sends++;
        Item.NextSendMs = Now + ResendDelayMs(Item.Sends);
    }
}
