#include "NetplayScoreServer.h"
#include "NetplayNameFilter.h"
#include "NetplaySha256.h"
#include <chrono>
#include <stdio.h>
#include <string.h>

using namespace NetplayScores;

// ---- Boards from stored results ----

bool NetplayScores::NameAllowed(const std::string & Name)
{
    return ValidNickname(Name) && NetplayNameFilter::Check(Name) == NetplayNameFilter::Name_Ok;
}

void CBoardSet::Clear()
{
    m_Ranks.clear();
    m_Versions.clear();
}

bool CBoardSet::Apply(const STORED_RESULT & Result, const MODERATION & Moderation)
{
    // Unknown boards and other rules versions stay in the journal, unranked
    const BOARD_INFO * Info = FindBoard(Result.Game, Result.Board);
    if (Info == nullptr || Result.Rules != Info->Rules)
    {
        return false;
    }
    std::pair<uint16_t, uint16_t> Key(Result.Game, Result.Board);
    std::map<std::pair<uint16_t, uint16_t>, CBoardRank>::iterator Rank = m_Ranks.find(Key);
    if (Rank == m_Ranks.end())
    {
        Rank = m_Ranks.insert(std::make_pair(Key, CBoardRank(Info->HigherIsBetter))).first;
    }
    bool Changed = false;
    for (size_t i = 0; i < Result.Players.size(); i++)
    {
        const STORED_PLAYER & Player = Result.Players[i];
        // Human and connected only; the name is checked with this build's
        // filter every time, so a word added later hides old entries
        if (!Player.Human || (Result.HumanMask & Result.ConnectedMask & (1 << Player.Port)) == 0 || !NameAllowed(Player.Name) ||
            !ScorePossible(*Info, Player.Score) || Result.RoundTicks < Info->ShortestRound || Moderation.IsVoid(Result.Seq, Player.Port, Player.Source))
        {
            continue;
        }
        ENTRY Entry;
        Entry.Name = Player.Name;
        Entry.Score = Player.Score;
        Entry.Seq = Result.Seq;
        Entry.TieKey = TieKey(Result.MatchId, Result.ScoreTick, Player.Port);
        Entry.Time = Result.Time;
        Changed = Rank->second.Add(Entry) || Changed;
    }
    if (Changed)
    {
        m_Versions[Result.Game] = Result.Seq;
    }
    return Changed;
}

BOARD CBoardSet::Board(uint16_t Game, uint16_t Board) const
{
    BOARD Out;
    Out.Board = Board;
    const BOARD_INFO * Info = FindBoard(Game, Board);
    Out.Rules = Info != nullptr ? Info->Rules : 0;
    std::map<std::pair<uint16_t, uint16_t>, CBoardRank>::const_iterator Rank = m_Ranks.find(std::make_pair(Game, Board));
    if (Rank != m_Ranks.end())
    {
        Rank->second.Top(Out.Rows);
    }
    return Out;
}

uint64_t CBoardSet::Version(uint16_t Game) const
{
    std::map<uint16_t, uint64_t>::const_iterator Found = m_Versions.find(Game);
    return Found != m_Versions.end() ? Found->second : 0;
}

BOARDS CBoardSet::Boards(uint16_t Game) const
{
    BOARDS Out;
    Out.Game = Game;
    Out.Version = Version(Game);
    size_t Count = 0;
    const BOARD_INFO * Table = BoardTable(Count);
    for (size_t i = 0; i < Count; i++)
    {
        if (Table[i].Game == Game)
        {
            Out.Boards.push_back(Board(Game, Table[i].Board));
        }
    }
    return Out;
}

int NetplayScores::CheckScores(const std::string & Dir, std::string & Summary)
{
    JOURNAL_READ Read;
    ReadJournal(Dir + "/scores.journal", Read);
    if (!Read.Exists)
    {
        Summary = "No journal in " + Dir + " yet: nothing this build could fail to read.\n";
        return 0;
    }
    if (!Read.Readable)
    {
        Summary = "NOT READABLE: " + Read.Problem + "\n";
        return 1;
    }
    MODERATION Moderation;
    if (!LoadModeration(Dir, Moderation))
    {
        Summary = "NOT READABLE: moderation.txt exists but can't be read\n";
        return 1;
    }
    CBoardSet Boards;
    size_t Unranked = 0;
    for (size_t i = 0; i < Read.Results.size(); i++)
    {
        const BOARD_INFO * Info = FindBoard(Read.Results[i].Game, Read.Results[i].Board);
        Unranked += Info == nullptr || Info->Rules != Read.Results[i].Rules ? 1 : 0;
        Boards.Apply(Read.Results[i], Moderation);
    }
    Summary = "Journal readable: " + std::to_string(Read.Results.size()) + " results, last seq " + std::to_string(Read.LastSeq) + ", " +
              std::to_string(Unranked) + " for boards or rules versions this build does not rank, " + std::to_string(Read.Skipped) +
              " records of kinds this build skips.\n";
    if (!Read.CutTail.empty())
    {
        Summary += "The last line is cut off (" + std::to_string(Read.CutTail.size()) + " bytes); the server sets it aside and trims it when it starts.\n";
    }
    Summary += "Moderation: " + std::to_string(Moderation.Entries.size()) + " voided results or entries, " + std::to_string(Moderation.Sources.size()) +
               " voided sources.\n";
    for (size_t i = 0; i < Moderation.Warnings.size(); i++)
    {
        Summary += "  " + Moderation.Warnings[i] + "\n";
    }
    size_t Count = 0;
    const BOARD_INFO * Table = BoardTable(Count);
    for (size_t i = 0; i < Count; i++)
    {
        BOARD Board = Boards.Board(Table[i].Game, Table[i].Board);
        Summary += "  " + std::to_string(Table[i].Game) + "/" + std::to_string(Table[i].Board) + " " + Table[i].Name + ":";
        for (size_t r = 0; r < Board.Rows.size(); r++)
        {
            Summary += std::string(r == 0 ? " " : ", ") + Board.Rows[r].Name + " " + std::to_string(Board.Rows[r].Score);
        }
        Summary += Board.Rows.empty() ? " (empty)\n" : "\n";
    }
    return 0;
}

// ---- The server ----

static std::string ResultKey(const uint8_t MatchId[32], uint32_t ScoreTick)
{
    std::string Key((const char *)MatchId, 32);
    for (int i = 0; i < 4; i++)
    {
        Key += (char)(uint8_t)(ScoreTick >> (8 * i));
    }
    return Key;
}

static std::string Hex32(uint32_t Value)
{
    char Text[16];
    snprintf(Text, sizeof(Text), "%08x", (unsigned)Value);
    return Text;
}

// Enough of a match id to find its lines in the log and the journal
static std::string ShortMatch(const REPORT & Report)
{
    return CNetSha256::Hex(Report.MatchId, 6) + " tick " + std::to_string(Report.ScoreTick);
}

static int CountBits(uint8_t Mask)
{
    int Count = 0;
    for (int i = 0; i < 8; i++)
    {
        Count += (Mask >> i) & 1;
    }
    return Count;
}

CScoreServer::CScoreServer() :
    m_LastSweepMs(0),
    m_TestClockMs(0),
    m_PortsAreHomes(false),
    m_DiskLowLogged(false)
{
}

CScoreServer::~CScoreServer()
{
    Close();
}

bool CScoreServer::Open(const std::string & Dir)
{
    m_Pending.clear();
    m_Writing.clear();
    m_Seen.clear();
    m_Problem.clear();
    bool On = m_Store.Open(Dir);
    m_Store.TakeLog(m_Log);
    if (!On)
    {
        m_Problem = m_Store.Problem();
        m_Log.push_back(std::string(m_Store.State() == CScoreStore::State_ReadOnly ? "LEADERBOARD READ-ONLY" : "LEADERBOARD OFF") + ": " + m_Problem +
                        ". Matchmaking is not affected.");
    }
    if (!LoadModeration(Dir, m_Moderation))
    {
        m_Log.push_back("leaderboard: moderation.txt can't be read; no removals are applied");
    }
    for (size_t i = 0; i < m_Moderation.Warnings.size(); i++)
    {
        m_Log.push_back("leaderboard: " + m_Moderation.Warnings[i]);
    }
    const std::vector<STORED_RESULT> & Results = m_Store.Results();
    for (size_t i = 0; i < Results.size(); i++)
    {
        m_Seen[ResultKey(Results[i].MatchId, Results[i].ScoreTick)] = std::make_pair(Results[i].Game, Results[i].Board);
    }
    Rebuild();
    if (On)
    {
        m_Log.push_back("leaderboard on: " + std::to_string(Results.size()) + " stored results in " + Dir);
    }
    return On;
}

void CScoreServer::Close()
{
    m_Store.Close();
}

const std::string & CScoreServer::Problem() const
{
    return m_Problem;
}

void CScoreServer::Rebuild()
{
    m_Boards.Clear();
    const std::vector<STORED_RESULT> & Results = m_Store.Results();
    for (size_t i = 0; i < Results.size(); i++)
    {
        m_Boards.Apply(Results[i], m_Moderation);
    }
}

void CScoreServer::ReloadModeration()
{
    MODERATION Fresh;
    if (!LoadModeration(m_Store.Dir(), Fresh))
    {
        m_Log.push_back("leaderboard: moderation.txt can't be read; keeping the removals already in force");
        return;
    }
    m_Moderation = Fresh;
    for (size_t i = 0; i < m_Moderation.Warnings.size(); i++)
    {
        m_Log.push_back("leaderboard: " + m_Moderation.Warnings[i]);
    }
    Rebuild();
    m_Log.push_back("leaderboard: re-read moderation.txt (" + std::to_string(m_Moderation.Entries.size()) + " voided results or entries, " +
                    std::to_string(m_Moderation.Sources.size()) + " voided sources) and worked the boards out again");
}

BOARDS CScoreServer::Boards(uint16_t Game) const
{
    return m_Boards.Boards(Game);
}

size_t CScoreServer::PendingCount() const
{
    return m_Pending.size();
}

CScoreStore & CScoreServer::Store()
{
    return m_Store;
}

void CScoreServer::SetPortsAreHomesForTest(bool On)
{
    m_PortsAreHomes = On;
}

void CScoreServer::SetClockForTest(uint64_t Now)
{
    m_TestClockMs = Now;
}

uint64_t CScoreServer::NowMs() const
{
    if (m_TestClockMs != 0)
    {
        return m_TestClockMs;
    }
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

uint32_t CScoreServer::HomeOf(const NetAddress & From) const
{
    // A home is an internet address: the port is left out, because a
    // router may give one player a new port at any time
    return m_PortsAreHomes ? From.Ip ^ ((uint32_t)From.Port << 8) ^ 0x51000000u : From.Ip;
}

static void KeyedHash(const uint8_t * Key, const char * Purpose, uint32_t a, uint32_t b, uint8_t Out[CNetSha256::HashSize])
{
    // The purpose keeps a ticket from ever doubling as a source scramble
    uint8_t Data[32];
    size_t Len = strlen(Purpose);
    memcpy(Data, Purpose, Len);
    for (int i = 0; i < 4; i++)
    {
        Data[Len + i] = (uint8_t)(a >> (8 * i));
        Data[Len + 4 + i] = (uint8_t)(b >> (8 * i));
    }
    CNetSha256::Hmac(Key, KeySize, Data, Len + 8, Out);
}

uint32_t CScoreServer::ScrambleHome(uint32_t Home) const
{
    uint8_t Hash[CNetSha256::HashSize];
    KeyedHash(m_Store.Key(), "RN64 source", Home, 0, Hash);
    return ((uint32_t)Hash[0] << 24) | ((uint32_t)Hash[1] << 16) | ((uint32_t)Hash[2] << 8) | Hash[3];
}

uint32_t CScoreServer::Scramble(const NetAddress & From) const
{
    return ScrambleHome(HomeOf(From));
}

TICKET CScoreServer::TicketFor(uint32_t Home, uint32_t Time) const
{
    TICKET Ticket;
    Ticket.Time = Time;
    uint8_t Hash[CNetSha256::HashSize];
    KeyedHash(m_Store.Key(), "RN64 ticket", Home, Time, Hash);
    memcpy(Ticket.Mac, Hash, TicketMacSize);
    return Ticket;
}

TICKET CScoreServer::MakeTicket(const NetAddress & For) const
{
    return TicketFor(HomeOf(For), (uint32_t)(NowMs() / 1000));
}

bool CScoreServer::TicketValid(const TICKET & Ticket, uint32_t Home, uint64_t Now) const
{
    // Nothing is kept per ticket: it is worked out again from the key, so
    // tickets still verify after a restart
    uint64_t NowSeconds = Now / 1000;
    if (Ticket.Time > NowSeconds + 5 || (Ticket.Time <= NowSeconds && NowSeconds - Ticket.Time > TicketValidSeconds))
    {
        return false; // from the future (the clock was set back) or run out
    }
    TICKET Right = TicketFor(Home, Ticket.Time);
    return CNetSha256::SameBytes(Right.Mac, Ticket.Mac, TicketMacSize);
}

bool CScoreServer::OverLimit(const RATE & Rate, uint32_t Limit, uint64_t WindowMs, uint64_t Now)
{
    return Rate.Count >= Limit && Now - Rate.WindowStartMs <= WindowMs;
}

bool CScoreServer::Allow(RATE & Rate, uint32_t Limit, uint64_t WindowMs, uint64_t Now)
{
    if (Rate.Count == 0 || Now < Rate.WindowStartMs || Now - Rate.WindowStartMs > WindowMs)
    {
        Rate.WindowStartMs = Now;
        Rate.Count = 0;
    }
    Rate.Count++;
    return Rate.Count <= Limit;
}

CScoreServer::RATES * CScoreServer::RatesFor(uint32_t Home)
{
    std::map<uint32_t, RATES>::iterator Found = m_Rates.find(Home);
    if (Found != m_Rates.end())
    {
        return &Found->second;
    }
    if (m_Rates.size() >= MaxScoreAddresses)
    {
        return nullptr;
    }
    return &m_Rates[Home];
}

void CScoreServer::FillSaved(REPORT_ANSWER & Answer, uint16_t Game, uint16_t Board) const
{
    Answer.Status = Answer_Saved;
    Answer.Reason = Reason_None;
    Answer.Game = Game;
    Answer.Version = m_Boards.Version(Game);
    Answer.Board = m_Boards.Board(Game, Board);
}

void CScoreServer::HandleScorePacket(const NetAddress & From, const uint8_t * Data, size_t Size, std::vector<uint8_t> & Reply)
{
    Reply.clear();
    uint8_t Sub = PacketSubType(Data, Size);
    if (Sub == 0)
    {
        return;
    }
    uint64_t Now = NowMs();
    uint32_t Home = HomeOf(From);
    if (PacketScoreVersion(Data, Size) != ScoreVersion)
    {
        // Every exchange starts with a ticket request, so that is where an
        // app of another leaderboard version hears about it
        RATES * Rates = Size >= TicketRequestSize && Sub == Sub_TicketRequest ? RatesFor(Home) : nullptr;
        if (Rates != nullptr && Allow(Rates->Tickets, TicketsPerMinute, 60000, Now))
        {
            EncodeTicket(Reply, Reason_Version, TICKET());
        }
        return;
    }
    bool HasKey = m_Store.HasKey();

    if (Sub == Sub_TicketRequest)
    {
        if (!DecodeTicketRequest(Data, Size))
        {
            return;
        }
        // A flood of made-up sender addresses can fill the table. A new
        // address is then answered without being counted (the answer is
        // smaller than the request, so nothing is gained by asking), rather
        // than locking every new player out.
        RATE Uncounted;
        std::map<uint32_t, RATE>::iterator Known = m_TicketRates.find(Home);
        RATE * TicketRate = Known != m_TicketRates.end() ? &Known->second : (m_TicketRates.size() < MaxScoreAddresses ? &m_TicketRates[Home] : &Uncounted);
        if (!Allow(*TicketRate, TicketsPerMinute, 60000, Now))
        {
            if (TicketRate->Count == TicketsPerMinute + 1)
            {
                m_Log.push_back("leaderboard: too many ticket requests from source " + (HasKey ? Hex32(ScrambleHome(Home)) : std::string("?")) + "; refused for a minute");
            }
            // Answered a few times so the app backs off, then silence
            if (TicketRate->Count <= TicketsPerMinute + 5)
            {
                EncodeTicket(Reply, Reason_Busy, TICKET());
            }
            return;
        }
        if (!HasKey)
        {
            EncodeTicket(Reply, Reason_Unavailable, TICKET());
            return;
        }
        EncodeTicket(Reply, Reason_None, TicketFor(Home, (uint32_t)(Now / 1000)));
        return;
    }

    if (Sub == Sub_Report)
    {
        TICKET Ticket;
        REPORT Report;
        REPORT_ANSWER Answer;
        if (!DecodeReport(Data, Size, Ticket, Answer.Nonce, Report))
        {
            return;
        }
        Answer.Status = Answer_Refused;
        // The ticket comes first: packets with a forged sender address fail
        // here and so can't use up the real player's limits
        if (!HasKey)
        {
            Answer.Reason = Reason_Unavailable;
        }
        else if (!TicketValid(Ticket, Home, Now))
        {
            Answer.Reason = Reason_Ticket;
        }
        else
        {
            RATES * Rates = RatesFor(Home);
            if (Rates == nullptr || !Allow(Rates->Reports, ReportsPerMinute, 60000, Now))
            {
                if (Rates != nullptr && Rates->Reports.Count == ReportsPerMinute + 1)
                {
                    m_Log.push_back("leaderboard: too many reports from source " + Hex32(ScrambleHome(Home)) + "; refused for a minute");
                }
                Answer.Reason = Reason_Busy;
            }
            else
            {
                HandleReport(From, Home, Answer.Nonce, Report, Now, Answer);
            }
        }
        EncodeReportAnswer(Reply, Answer);
        return;
    }

    if (Sub == Sub_BoardRequest)
    {
        TICKET Ticket;
        uint32_t Nonce = 0;
        uint16_t Game = 0;
        if (!DecodeBoardRequest(Data, Size, Ticket, Nonce, Game))
        {
            return;
        }
        BOARDS Empty;
        Empty.Game = Game;
        if (!HasKey || m_Store.State() == CScoreStore::State_Off)
        {
            EncodeBoards(Reply, Nonce, Reason_Unavailable, Empty);
            return;
        }
        // Without a valid ticket the answer is as small as the request, so
        // the server can't be used to throw large answers at a forged address
        if (!TicketValid(Ticket, Home, Now))
        {
            EncodeBoards(Reply, Nonce, Reason_Ticket, Empty);
            return;
        }
        RATES * Rates = RatesFor(Home);
        if (Rates == nullptr || !Allow(Rates->Boards, BoardRequestsPerMinute, 60000, Now))
        {
            EncodeBoards(Reply, Nonce, Reason_Busy, Empty);
            return;
        }
        EncodeBoards(Reply, Nonce, Reason_None, m_Boards.Boards(Game));
        return;
    }
}

std::string CScoreServer::Sources(const PENDING & Pending, int ExceptPort) const
{
    std::string Text;
    for (int Port = 0; Port < 4; Port++)
    {
        if ((Pending.HaveMask & (1 << Port)) != 0 && Port != ExceptPort)
        {
            Text += std::string(Text.empty() ? "" : ", ") + "port " + std::to_string(Port + 1) + " from source " + Hex32(ScrambleHome(Pending.Home[Port]));
        }
    }
    return Text.empty() ? "nobody" : Text;
}

void CScoreServer::RefusePending(PENDING & Pending, uint8_t Reason, uint64_t Now)
{
    Pending.State = Pending_Refused;
    Pending.Reason = Reason;
    // Kept as long as an app keeps re-sending, so every player hears why
    Pending.ExpireMs = Now + AgreementMs;
    if ((Reason == Reason_Conflict || Reason == Reason_SameAddress || Reason == Reason_Silent) && m_Dead.size() < MaxDead)
    {
        // Discarded for good: the same match and tick can't be tried again
        // with other numbers once this refusal is forgotten
        m_Dead[ResultKey(Pending.Report.MatchId, Pending.Report.ScoreTick)] = std::make_pair(Now + (uint64_t)DeadMs, Reason);
    }
}

void CScoreServer::HandleReport(const NetAddress & From, uint32_t Home, uint32_t Nonce, const REPORT & Report, uint64_t Now, REPORT_ANSWER & Answer)
{
    Answer.Status = Answer_Refused;
    // Every field is checked before anything is kept or written
    bool FieldsOk = Report.OwnPort < 4 && Report.ConnectedMask <= 15 && Report.HumanMask <= 15 && (Report.ConnectedMask & (1 << Report.OwnPort)) != 0 &&
                    Report.Game != 0 && Report.Board != 0 && ValidRom(Report.Rom);
    for (int Port = 0; FieldsOk && Port < 4; Port++)
    {
        bool Connected = (Report.ConnectedMask & (1 << Port)) != 0;
        FieldsOk = Connected ? ValidNickname(Report.Name[Port]) : (Report.Name[Port].empty() || ValidNickname(Report.Name[Port]));
    }
    if (!FieldsOk)
    {
        Answer.Reason = Reason_BadField;
        return;
    }
    std::string Key = ResultKey(Report.MatchId, Report.ScoreTick);
    std::map<std::string, std::pair<uint16_t, uint16_t>>::const_iterator Seen = m_Seen.find(Key);
    if (Seen != m_Seen.end())
    {
        // Stored already: a repeat or a replay changes nothing
        FillSaved(Answer, Seen->second.first, Seen->second.second);
        return;
    }
    std::map<std::string, std::pair<uint64_t, uint8_t>>::const_iterator Dead = m_Dead.find(Key);
    if (Dead != m_Dead.end() && Now < Dead->second.first)
    {
        Answer.Reason = Dead->second.second;
        return;
    }
    if (m_Store.State() != CScoreStore::State_On)
    {
        Answer.Reason = Reason_Unavailable;
        return;
    }
    int Need = CountBits(Report.ConnectedMask);
    if (Need < 2)
    {
        Answer.Reason = Reason_OnePlayer;
        return;
    }
    const BOARD_INFO * Info = FindBoard(Report.Game, Report.Board);
    if (Info != nullptr && Report.Rules == Info->Rules)
    {
        if (Report.RoundTicks < Info->ShortestRound)
        {
            Answer.Reason = Reason_ShortRound;
            return;
        }
        for (int Port = 0; Port < 4; Port++)
        {
            if ((Report.ConnectedMask & Report.HumanMask & (1 << Port)) != 0 && !ScorePossible(*Info, Report.Score[Port]))
            {
                Answer.Reason = Reason_BadScore;
                return;
            }
        }
    }

    std::vector<uint8_t> Shared;
    EncodeShared(Report, Shared);
    std::map<std::string, PENDING>::iterator Found = m_Pending.find(Key);
    if (Found == m_Pending.end())
    {
        size_t FromHere = 0;
        for (std::map<std::string, PENDING>::const_iterator i = m_Pending.begin(); i != m_Pending.end(); ++i)
        {
            FromHere += i->second.Creator == Home ? 1 : 0;
        }
        if (m_Pending.size() >= MaxPending || FromHere >= MaxPendingPerAddress)
        {
            Answer.Reason = Reason_Busy;
            return;
        }
        PENDING & Fresh = m_Pending[Key];
        Fresh.Shared = Shared;
        Fresh.Report = Report;
        Fresh.Creator = Home;
        Fresh.FirstMs = Now;
        Fresh.ExpireMs = Now + AgreementMs;
        Found = m_Pending.find(Key);
    }
    PENDING & Pending = Found->second;
    if (Pending.State == Pending_Refused)
    {
        Answer.Reason = Pending.Reason;
        return;
    }
    if (Pending.State == Pending_Waiting && Pending.Shared != Shared)
    {
        m_Log.push_back("leaderboard: CONFLICT on match " + ShortMatch(Report) + ": the report for port " + std::to_string(Report.OwnPort + 1) + " from source " +
                        Hex32(ScrambleHome(Home)) + " differs from the report of " + Sources(Pending, -1) + "; the result is discarded");
        RefusePending(Pending, Reason_Conflict, Now);
        Answer.Reason = Reason_Conflict;
        return;
    }
    if (Pending.State == Pending_Waiting || Pending.Shared == Shared)
    {
        // Where to send "saved"; for a result already on its way to disk
        // only that is taken from a late repeat
        Pending.From[Report.OwnPort] = From;
        Pending.Nonce[Report.OwnPort] = Nonce;
    }
    if (Pending.State == Pending_Waiting)
    {
        Pending.HaveMask = (uint8_t)(Pending.HaveMask | (1 << Report.OwnPort));
        Pending.Home[Report.OwnPort] = Home;
        if (Pending.HaveMask == Report.ConnectedMask)
        {
            Complete(Key, Pending, Now);
            if (Pending.State == Pending_Refused)
            {
                Answer.Reason = Pending.Reason;
                return;
            }
        }
    }
    Answer.Status = Answer_Waiting;
    Answer.Reason = Reason_None;
    Answer.Have = (uint8_t)CountBits(Pending.HaveMask);
    Answer.Need = (uint8_t)Need;
}

void CScoreServer::Complete(const std::string & Key, PENDING & Pending, uint64_t Now)
{
    const REPORT & Report = Pending.Report;
    std::set<uint32_t> Homes;
    for (int Port = 0; Port < 4; Port++)
    {
        if ((Report.ConnectedMask & (1 << Port)) != 0)
        {
            Homes.insert(Pending.Home[Port]);
        }
    }
    if (Homes.size() < 2)
    {
        m_Log.push_back("leaderboard: match " + ShortMatch(Report) + " does not count: every report came from one internet address (source " +
                        Hex32(ScrambleHome(*Homes.begin())) + ")");
        RefusePending(Pending, Reason_SameAddress, Now);
        return;
    }
    for (std::set<uint32_t>::const_iterator i = Homes.begin(); i != Homes.end(); ++i)
    {
        RATES * Rates = RatesFor(*i);
        if (Rates == nullptr || OverLimit(Rates->Stored, StoredPerHour, 3600000, Now))
        {
            m_Log.push_back("leaderboard: match " + ShortMatch(Report) + " refused: source " + Hex32(ScrambleHome(*i)) + " already has " +
                            std::to_string((int)StoredPerHour) + " stored results this hour");
            RefusePending(Pending, Reason_TooMany, Now);
            return;
        }
    }
    for (std::set<uint32_t>::const_iterator i = Homes.begin(); i != Homes.end(); ++i)
    {
        Allow(RatesFor(*i)->Stored, StoredPerHour, 3600000, Now);
    }
    STORED_RESULT Result;
    Result.Time = (uint32_t)(Now / 1000);
    memcpy(Result.MatchId, Report.MatchId, sizeof(Result.MatchId));
    Result.ScoreTick = Report.ScoreTick;
    Result.Game = Report.Game;
    Result.Board = Report.Board;
    Result.Rules = Report.Rules;
    Result.RoundTicks = Report.RoundTicks;
    Result.CheckTick = Report.CheckTick;
    Result.CheckHash = Report.CheckHash;
    Result.ConnectedMask = Report.ConnectedMask;
    Result.HumanMask = Report.HumanMask;
    Result.AppVersion = Report.AppVersion;
    Result.Rom = Report.Rom;
    for (int Port = 0; Port < 4; Port++)
    {
        if ((Report.ConnectedMask & (1 << Port)) == 0)
        {
            continue;
        }
        STORED_PLAYER Player;
        Player.Port = (uint8_t)Port;
        Player.Human = (Report.HumanMask & (1 << Port)) != 0;
        if (Player.Human)
        {
            // A refused name is not written anywhere; the score and source
            // stay for the record
            Player.Name = NameAllowed(Report.Name[Port]) ? Report.Name[Port] : "-";
            Player.Score = Report.Score[Port];
        }
        Player.Source = ScrambleHome(Pending.Home[Port]);
        Result.Players.push_back(Player);
    }
    uint64_t Seq = m_Store.Append(Result);
    if (Seq == 0)
    {
        RefusePending(Pending, Reason_Unavailable, Now);
        return;
    }
    Pending.State = Pending_Writing;
    Pending.Seq = Seq;
    m_Writing[Seq] = Key;
}

void CScoreServer::Sweep(uint64_t Now)
{
    for (std::map<std::string, PENDING>::iterator i = m_Pending.begin(); i != m_Pending.end();)
    {
        PENDING & Pending = i->second;
        if (Pending.State == Pending_Writing || Now < Pending.ExpireMs)
        {
            ++i;
            continue;
        }
        if (Pending.State == Pending_Refused)
        {
            i = m_Pending.erase(i);
            continue;
        }
        // All must agree (the owner decided 2026-12-22): a connected player
        // who never reports discards the result
        std::string Silent;
        for (int Port = 0; Port < 4; Port++)
        {
            if ((Pending.Report.ConnectedMask & ~Pending.HaveMask & (1 << Port)) != 0)
            {
                Silent += std::string(Silent.empty() ? "" : ", ") + std::to_string(Port + 1);
            }
        }
        m_Log.push_back("leaderboard: discarded match " + ShortMatch(Pending.Report) + ": no report for port " + Silent + " within 10 minutes (reported: " +
                        Sources(Pending, -1) + ")");
        RefusePending(Pending, Reason_Silent, Now);
        ++i;
    }
    for (std::map<uint32_t, RATE>::iterator i = m_TicketRates.begin(); i != m_TicketRates.end();)
    {
        i = Now - i->second.WindowStartMs > 60000 ? m_TicketRates.erase(i) : ++i;
    }
    for (std::map<std::string, std::pair<uint64_t, uint8_t>>::iterator i = m_Dead.begin(); i != m_Dead.end();)
    {
        i = Now >= i->second.first ? m_Dead.erase(i) : ++i;
    }
    for (std::map<uint32_t, RATES>::iterator i = m_Rates.begin(); i != m_Rates.end();)
    {
        const RATES & Rates = i->second;
        bool Quiet = Now - Rates.Reports.WindowStartMs > 60000 && Now - Rates.Boards.WindowStartMs > 60000 &&
                     Now - Rates.Stored.WindowStartMs > 3600000;
        i = Quiet ? m_Rates.erase(i) : ++i;
    }
}

void CScoreServer::PollScores(std::vector<MATCH_SCORE_SEND> & Send, std::vector<std::string> & Log)
{
    uint64_t Now = NowMs();
    std::vector<CScoreStore::DONE> Done;
    m_Store.TakeDone(Done);
    for (size_t d = 0; d < Done.size(); d++)
    {
        std::map<uint64_t, std::string>::iterator Writing = m_Writing.find(Done[d].Seq);
        if (Writing == m_Writing.end())
        {
            continue;
        }
        std::string Key = Writing->second;
        m_Writing.erase(Writing);
        std::map<std::string, PENDING>::iterator Found = m_Pending.find(Key);
        if (Found == m_Pending.end())
        {
            continue;
        }
        PENDING & Pending = Found->second;
        if (!Done[d].Ok)
        {
            RefusePending(Pending, Reason_Unavailable, Now);
            continue;
        }
        // On disk and flushed: only now does it count and get announced
        const STORED_RESULT * Stored = nullptr;
        const std::vector<STORED_RESULT> & All = m_Store.Results();
        for (size_t i = All.size(); i > 0 && Stored == nullptr; i--)
        {
            if (All[i - 1].Seq == Done[d].Seq)
            {
                Stored = &All[i - 1];
            }
        }
        if (Stored == nullptr)
        {
            continue;
        }
        m_Seen[Key] = std::make_pair(Stored->Game, Stored->Board);
        if (m_Boards.Apply(*Stored, m_Moderation))
        {
            std::string Who;
            for (size_t i = 0; i < Stored->Players.size(); i++)
            {
                if (Stored->Players[i].Human)
                {
                    Who += std::string(Who.empty() ? "" : ", ") + Stored->Players[i].Name + " " + std::to_string(Stored->Players[i].Score) + " from source " +
                           Hex32(Stored->Players[i].Source);
                }
            }
            const BOARD_INFO * Info = FindBoard(Stored->Game, Stored->Board);
            m_Log.push_back("leaderboard: result seq=" + std::to_string(Stored->Seq) + " changed the top 3 of " + (Info != nullptr ? Info->Name : "a board") + " (" + Who + ")");
        }
        REPORT_ANSWER Answer;
        FillSaved(Answer, Stored->Game, Stored->Board);
        for (int Port = 0; Port < 4; Port++)
        {
            if ((Pending.HaveMask & (1 << Port)) != 0 && Pending.From[Port].Valid())
            {
                // Each went through the ticket check, so these are real addresses
                MATCH_SCORE_SEND Out;
                Out.To = Pending.From[Port];
                Answer.Nonce = Pending.Nonce[Port];
                EncodeReportAnswer(Out.Packet, Answer);
                Send.push_back(Out);
            }
        }
        m_Pending.erase(Found);
    }
    if (Now < m_LastSweepMs || Now - m_LastSweepMs >= 1000)
    {
        m_LastSweepMs = Now;
        Sweep(Now);
    }
    m_Store.TakeLog(m_Log);
    Log.insert(Log.end(), m_Log.begin(), m_Log.end());
    m_Log.clear();
}
