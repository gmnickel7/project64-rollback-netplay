// Leaderboard tests: SHA-256, the board table and ranking rules, the
// packets, the journal on disk (restart, crash, damage, newer files),
// moderation, every rule a result must pass on the server, tickets across
// a restart, the app-side client's re-send schedule, and whole exchanges
// between a real connect-code server on a loopback port and several
// clients. Run with run_score_tests.sh next to this file.
//
// Loopback clients all share 127.0.0.1, and a match whose players share
// one internet address does not count. The end-to-end tests therefore
// switch on CScoreServer::SetPortsAreHomesForTest, which makes each UDP
// port its own "home"; the rule itself is tested with made-up addresses
// and once end to end with the switch off.
#include "NetplayMatch.h"
#include "NetplayNameFilter.h"
#include "NetplayScoreBoards.h"
#include "NetplayScoreClient.h"
#include "NetplayScoreServer.h"
#include "NetplayScoreService.h"
#include "NetplayScoreStore.h"
#include "NetplayScoreWire.h"
#include "NetplaySha256.h"
#include <chrono>
#include <fstream>
#include <sstream>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace NetplayScores;

static int g_Failures = 0;

#define CHECK(Condition)                                            \
    do                                                              \
    {                                                               \
        if (!(Condition))                                           \
        {                                                           \
            printf("  FAILED line %d: %s\n", __LINE__, #Condition); \
            g_Failures++;                                           \
        }                                                           \
    } while (0)

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static std::string TempDir()
{
    char Template[] = "/tmp/rn64scoresXXXXXX";
    char * Made = mkdtemp(Template);
    return Made != nullptr ? Made : "/tmp/rn64scores-failed";
}

static void RemoveDir(const std::string & Dir)
{
    if (Dir.compare(0, 15, "/tmp/rn64scores") == 0)
    {
        std::string Command = "rm -rf '" + Dir + "'";
        if (system(Command.c_str()) != 0)
        {
            printf("  (could not remove %s)\n", Dir.c_str());
        }
    }
}

static std::string ReadFile(const std::string & Path)
{
    std::ifstream File(Path.c_str(), std::ios::binary);
    std::stringstream Text;
    Text << File.rdbuf();
    return Text.str();
}

static void WriteFile(const std::string & Path, const std::string & Text)
{
    std::ofstream File(Path.c_str(), std::ios::binary | std::ios::trunc);
    File << Text;
}

static bool FileExists(const std::string & Path)
{
    struct stat Info;
    return stat(Path.c_str(), &Info) == 0;
}

static size_t CountLines(const std::string & Text, const std::string & Start)
{
    size_t Count = 0, At = 0;
    while (At < Text.size())
    {
        size_t End = Text.find('\n', At);
        if (End == std::string::npos)
        {
            End = Text.size();
        }
        Count += Text.compare(At, Start.size(), Start) == 0 ? 1 : 0;
        At = End + 1;
    }
    return Count;
}

static std::string HexOf(const uint8_t * Hash)
{
    return CNetSha256::Hex(Hash, 32);
}

static std::string RowsText(const BOARD & Board)
{
    std::string Text;
    for (size_t i = 0; i < Board.Rows.size(); i++)
    {
        Text += (i == 0 ? "" : ", ") + Board.Rows[i].Name + " " + std::to_string(Board.Rows[i].Score);
    }
    return Text;
}

static NetAddress Addr(uint32_t Ip, uint16_t Port = 4000)
{
    NetAddress Address;
    Address.Ip = Ip;
    Address.Port = Port;
    return Address;
}

// Four made-up homes on the internet
static const uint32_t HomeA = 0x0B000001, HomeB = 0x0B000002, HomeC = 0x0B000003, HomeD = 0x0B000004;
static const uint64_t T0 = 1800000000000ull; // a fixed "now" for the server's clock

// A two-player result on Gutsy Golbat, ports 1 and 2, both human
static REPORT MakeReport(uint8_t MatchByte, uint32_t Tick = 5400)
{
    REPORT Report;
    memset(Report.MatchId, MatchByte, sizeof(Report.MatchId));
    Report.Game = 1;
    Report.Board = 1;
    Report.Rules = 1;
    Report.ScoreTick = Tick;
    Report.RoundTicks = 3000;
    Report.CheckTick = Tick + 30;
    Report.CheckHash = 0x1122334455667788ull;
    Report.ConnectedMask = 0x3;
    Report.HumanMask = 0x3;
    Report.AppVersion = 2;
    Report.Rom = "MGM64-1.0";
    Report.Name[0] = "Ana";
    Report.Name[1] = "Ben";
    Report.Score[0] = 10;
    Report.Score[1] = 7;
    return Report;
}

// A CScoreServer driven directly, with the clock in the test's hands
struct TEST_SERVER
{
    CScoreServer Server;
    std::string Dir;
    uint64_t Now;
    std::vector<MATCH_SCORE_SEND> Sent;
    std::vector<std::string> Log;
    uint32_t Nonce;
    bool OwnsDir;

    explicit TEST_SERVER(const std::string & UseDir = std::string(), bool Open = true) :
        Dir(UseDir.empty() ? TempDir() : UseDir),
        Now(T0),
        Nonce(100),
        OwnsDir(UseDir.empty())
    {
        Server.SetClockForTest(Now);
        if (Open)
        {
            Server.Open(Dir);
        }
    }
    ~TEST_SERVER()
    {
        Server.Close();
        if (OwnsDir)
        {
            RemoveDir(Dir);
        }
    }
    void Advance(uint64_t Ms)
    {
        Now += Ms;
        Server.SetClockForTest(Now);
    }
    void Poll()
    {
        Server.PollScores(Sent, Log);
    }
    // Waits for the writer thread, then lets the server see what it wrote
    void Flush()
    {
        for (int i = 0; i < 5000 && Server.Store().Queued() != 0; i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Poll();
    }
    bool Ticket(const NetAddress & From, TICKET & Out, uint8_t * Reason = nullptr)
    {
        std::vector<uint8_t> Packet, Reply;
        EncodeTicketRequest(Packet);
        Server.HandleScorePacket(From, Packet.data(), Packet.size(), Reply);
        uint8_t Why = 0xFF;
        uint16_t Valid = 0;
        bool Ok = !Reply.empty() && DecodeTicket(Reply.data(), Reply.size(), Why, Out, Valid);
        if (Reason != nullptr)
        {
            *Reason = Why;
        }
        return Ok && Why == Reason_None;
    }
    REPORT_ANSWER ReportWith(const NetAddress & From, const TICKET & Ticket, REPORT Report, int Port)
    {
        Report.OwnPort = (uint8_t)Port;
        std::vector<uint8_t> Packet, Reply;
        EncodeReport(Packet, Ticket, ++Nonce, Report);
        Server.HandleScorePacket(From, Packet.data(), Packet.size(), Reply);
        REPORT_ANSWER Answer;
        if (Reply.empty() || !DecodeReportAnswer(Reply.data(), Reply.size(), Answer) || Answer.Nonce != Nonce)
        {
            Answer = REPORT_ANSWER();
            Answer.Status = 0xFF; // no usable answer
        }
        return Answer;
    }
    // Gets a ticket first, like the app does
    REPORT_ANSWER Report(const NetAddress & From, const REPORT & Report, int Port)
    {
        TICKET Ticket = Server.MakeTicket(From);
        return ReportWith(From, Ticket, Report, Port);
    }
    // Both players of a two-player result report, and it is flushed
    REPORT_ANSWER Play(const REPORT & Result, uint32_t Home1 = HomeA, uint32_t Home2 = HomeB)
    {
        Report(Addr(Home1), Result, 0);
        Report(Addr(Home2), Result, 1);
        Flush();
        return Report(Addr(Home1), Result, 0);
    }
    std::string Journal() const
    {
        return ReadFile(Dir + "/scores.journal");
    }
    bool Logged(const std::string & Part) const
    {
        for (size_t i = 0; i < Log.size(); i++)
        {
            if (Log[i].find(Part) != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }
    BOARD Board(uint16_t Id) const
    {
        BOARDS All = Server.Boards(1);
        for (size_t i = 0; i < All.Boards.size(); i++)
        {
            if (All.Boards[i].Board == Id)
            {
                return All.Boards[i];
            }
        }
        return BOARD();
    }
};

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

static void TestSha()
{
    printf("SHA-256 and HMAC: standard vectors\n");
    uint8_t Hash[32];
    CNetSha256::Hash("", 0, Hash);
    CHECK(HexOf(Hash) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CNetSha256::Hash("abc", 3, Hash);
    CHECK(HexOf(Hash) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char * Long = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CNetSha256::Hash(Long, strlen(Long), Hash);
    CHECK(HexOf(Hash) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // A million letters, fed in uneven pieces
    CNetSha256 Sha;
    std::string Piece(977, 'a');
    size_t Left = 1000000;
    while (Left > 0)
    {
        size_t Take = Left < Piece.size() ? Left : Piece.size();
        Sha.Update(Piece.data(), Take);
        Left -= Take;
    }
    Sha.Final(Hash);
    CHECK(HexOf(Hash) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // RFC 4231 cases 1, 2 and 6
    uint8_t Key1[20];
    memset(Key1, 0x0b, sizeof(Key1));
    CNetSha256::Hmac(Key1, sizeof(Key1), "Hi There", 8, Hash);
    CHECK(HexOf(Hash) == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    const char * Text2 = "what do ya want for nothing?";
    CNetSha256::Hmac("Jefe", 4, Text2, strlen(Text2), Hash);
    CHECK(HexOf(Hash) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    uint8_t Key6[131];
    memset(Key6, 0xaa, sizeof(Key6));
    const char * Text6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    CNetSha256::Hmac(Key6, sizeof(Key6), Text6, strlen(Text6), Hash);
    CHECK(HexOf(Hash) == "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    uint8_t a[4] = {1, 2, 3, 4}, b[4] = {1, 2, 3, 5};
    CHECK(CNetSha256::SameBytes(a, a, 4) && !CNetSha256::SameBytes(a, b, 4));
}

// ---------------------------------------------------------------------------
// Board table, ranking, local merge
// ---------------------------------------------------------------------------

static void TestTable()
{
    printf("Board table: ids, limits, possible scores\n");
    size_t Count = 0;
    const BOARD_INFO * Table = BoardTable(Count);
    CHECK(Count == 10);
    static const uint32_t Caps[10] = {99, 100, 99, 99, 200, 30000, 20000, 999, 99990, 999};
    static const uint32_t Steps[10] = {1, 1, 1, 1, 1, 1, 100, 1, 10, 1};
    for (size_t i = 0; i < Count && i < 10; i++)
    {
        CHECK(Table[i].Game == 1 && Table[i].Board == i + 1 && Table[i].Rules == 1 && Table[i].HigherIsBetter);
        CHECK(Table[i].Lowest == 0 && Table[i].Cap == Caps[i] && Table[i].Step == Steps[i]);
        CHECK(Table[i].ShortestRound == (i == 7 ? 20u : (i == 3 ? 10u : 45u)) * 60u);
        CHECK(FindBoard(1, (uint16_t)(i + 1)) == &Table[i]);
    }
    CHECK(std::string(FindBoard(1, 1)->Name) == "Gutsy Golbat" && std::string(FindBoard(1, 10)->Name) == "Ekans' Hoop Hurl");
    CHECK(FindBoard(1, 11) == nullptr && FindBoard(2, 1) == nullptr && FindBoard(1, 0) == nullptr);
    CHECK(KnownGame(1) && !KnownGame(2));
    const BOARD_INFO & Eevee = *FindBoard(1, 7);
    CHECK(ScorePossible(Eevee, 0) && ScorePossible(Eevee, 3400) && ScorePossible(Eevee, 20000));
    CHECK(!ScorePossible(Eevee, 3450) && !ScorePossible(Eevee, 20100));
    const BOARD_INFO & Sushi = *FindBoard(1, 9);
    CHECK(ScorePossible(Sushi, 5220) && !ScorePossible(Sushi, 5225) && !ScorePossible(Sushi, 100000));
    CHECK(ScorePossible(*FindBoard(1, 2), 100) && !ScorePossible(*FindBoard(1, 2), 101));

    CHECK(ValidNickname("Ana") && ValidNickname("Player1234") && ValidNickname("ABCDEFGHIJKLMNOP"));
    CHECK(!ValidNickname("Al") && !ValidNickname("ABCDEFGHIJKLMNOPQ") && !ValidNickname("An a") && !ValidNickname("Ana:1") && !ValidNickname("") && !ValidNickname("Ana\n"));
    CHECK(LowerName("AnA9") == "ana9");

    // The match id and the tie key are fixed formulas both sides compute
    uint8_t Id[32], Id2[32];
    MatchId("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 0x01020304, Id);
    MatchId("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 0x01020305, Id2);
    CHECK(memcmp(Id, Id2, 32) != 0);
    uint8_t Zero[32] = {0};
    // SHA-256 of 32 zero bytes, tick 1 (01 00 00 00) and port 2
    uint8_t Input[37] = {0};
    Input[32] = 1;
    Input[36] = 2;
    uint8_t Hash[32];
    CNetSha256::Hash(Input, sizeof(Input), Hash);
    uint64_t Expect = 0;
    for (int i = 0; i < 8; i++)
    {
        Expect = (Expect << 8) | Hash[i];
    }
    CHECK(TieKey(Zero, 1, 2) == Expect);
    CHECK(TieKey(Zero, 1, 2) != TieKey(Zero, 1, 3) && TieKey(Zero, 1, 2) != TieKey(Zero, 2, 2));
}

static ENTRY MakeEntry(const char * Name, uint32_t Score, uint64_t Seq, uint64_t Tie = 0)
{
    ENTRY Entry;
    Entry.Name = Name;
    Entry.Score = Score;
    Entry.Seq = Seq;
    Entry.TieKey = Tie;
    return Entry;
}

static bool NotCy(const std::string & Name)
{
    return Name != "Cy";
}

static void TestRanking()
{
    printf("Ranking: the worked week, ties, one place per nickname\n");
    // The table in the design: Monday to Saturday
    CBoardRank Rank(true);
    std::vector<ROW> Rows;
    BOARD Board;
    CHECK(Rank.Add(MakeEntry("Ana", 100, 1)));
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ana 100");
    CHECK(Rank.Add(MakeEntry("Ben", 100, 2)));
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ana 100, Ben 100");
    CHECK(Rank.Add(MakeEntry("Cy", 100, 3)));
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ana 100, Ben 100, Cy 100");
    CHECK(!Rank.Add(MakeEntry("Dee", 100, 4))); // ties but is newest: 4th, not shown
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ana 100, Ben 100, Cy 100");
    CHECK(Rank.Add(MakeEntry("Eli", 101, 5)));
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Eli 101, Ana 100, Ben 100");
    CHECK(!Rank.Add(MakeEntry("Ana", 100, 6))); // Ana keeps the Monday entry and its place
    Rank.Top(Board.Rows);
    CHECK(RowsText(Board) == "Eli 101, Ana 100, Ben 100");
    CHECK(Board.Rows[1].Seq == 1);
    CHECK(Rank.Names() == 5);
    Rank.Top(Board.Rows, 5);
    CHECK(RowsText(Board) == "Eli 101, Ana 100, Ben 100, Cy 100, Dee 100");

    // The same week all at once, in any order
    std::vector<ENTRY> Week;
    Week.push_back(MakeEntry("Ana", 100, 6));
    Week.push_back(MakeEntry("Eli", 101, 5));
    Week.push_back(MakeEntry("Dee", 100, 4));
    Week.push_back(MakeEntry("Cy", 100, 3));
    Week.push_back(MakeEntry("Ben", 100, 2));
    Week.push_back(MakeEntry("Ana", 100, 1));
    CHECK(RowsText(RankBoard(1, 1, true, Week, nullptr)) == "Eli 101, Ana 100, Ben 100");
    // A hidden name: the next entry moves up
    Week.erase(Week.begin() + 1); // without Eli
    CHECK(RowsText(RankBoard(1, 1, true, Week, nullptr)) == "Ana 100, Ben 100, Cy 100");
    CHECK(RowsText(RankBoard(1, 1, true, Week, NotCy)) == "Ana 100, Ben 100, Dee 100");

    // One place per nickname, capitals ignored, best score, name as typed then
    CBoardRank One(true);
    One.Add(MakeEntry("Ana", 50, 1));
    One.Add(MakeEntry("Ben", 60, 2));
    CHECK(!One.Add(MakeEntry("ANA", 40, 3))); // worse
    CHECK(!One.Add(MakeEntry("ana", 50, 4))); // equal, later
    One.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ben 60, Ana 50");
    CHECK(One.Add(MakeEntry("aNa", 70, 5))); // better: replaces, and takes first place
    One.Top(Board.Rows);
    CHECK(RowsText(Board) == "aNa 70, Ben 60");
    CHECK(One.Names() == 2);
    // A better score that does not reach the top 3 changes nothing shown
    CBoardRank Deep(true);
    Deep.Add(MakeEntry("Ana", 90, 1));
    Deep.Add(MakeEntry("Ben", 80, 2));
    Deep.Add(MakeEntry("Cy", 70, 3));
    Deep.Add(MakeEntry("Dee", 10, 4));
    CHECK(!Deep.Add(MakeEntry("Dee", 20, 5)));
    CHECK(Deep.Add(MakeEntry("Dee", 75, 6)));
    Deep.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ana 90, Ben 80, Dee 75");

    // Same result (same seq), same score: the lower tie key first, whatever the port
    CBoardRank Tie(true);
    Tie.Add(MakeEntry("Ana", 30, 9, 500));
    Tie.Add(MakeEntry("Ben", 30, 9, 400));
    Tie.Add(MakeEntry("Cy", 30, 8, 900)); // an older result still ranks above both
    Tie.Top(Board.Rows);
    CHECK(RowsText(Board) == "Cy 30, Ben 30, Ana 30");

    // Lower is better (boards scored by time)
    CBoardRank Low(false);
    Low.Add(MakeEntry("Ana", 300, 1));
    Low.Add(MakeEntry("Ben", 250, 2));
    Low.Add(MakeEntry("Cy", 300, 3));
    CHECK(!Low.Add(MakeEntry("Ana", 320, 4)));
    Low.Top(Board.Rows);
    CHECK(RowsText(Board) == "Ben 250, Ana 300, Cy 300");
    CHECK(Low.Add(MakeEntry("Cy", 100, 5)));
    Low.Top(Board.Rows);
    CHECK(RowsText(Board) == "Cy 100, Ben 250, Ana 300");
}

static BOARD ServerBoard(const char * n1, uint32_t s1, const char * n2 = nullptr, uint32_t s2 = 0, const char * n3 = nullptr, uint32_t s3 = 0)
{
    BOARD Board;
    Board.Board = 1;
    Board.Rules = 1;
    const char * Names[3] = {n1, n2, n3};
    uint32_t Scores[3] = {s1, s2, s3};
    for (int i = 0; i < 3 && Names[i] != nullptr; i++)
    {
        ROW Row;
        Row.Name = Names[i];
        Row.Score = Scores[i];
        Row.Seq = (uint64_t)(i + 1);
        Board.Rows.push_back(Row);
    }
    return Board;
}

static void TestMergeLocal()
{
    printf("Local merge: the app's copy of the server's rules\n");
    BOARD Empty;
    Empty.Board = 1;
    CHECK(MergeLocal(Empty, "Ana", 5, 1) == 0 && RowsText(Empty) == "Ana 5" && Empty.Rows[0].IsNew && Empty.Rows[0].TieKey == 1);

    // A new score must strictly beat a row to pass it
    BOARD Board = ServerBoard("Ana", 100, "Ben", 100, "Cy", 100);
    CHECK(MergeLocal(Board, "Dee", 100, 7) == -1 && RowsText(Board) == "Ana 100, Ben 100, Cy 100");
    CHECK(MergeLocal(Board, "Eli", 101, 7) == 0 && RowsText(Board) == "Eli 101, Ana 100, Ben 100");
    CHECK(Board.Rows[0].IsNew && !Board.Rows[1].IsNew);
    // A nickname's tie or worse score leaves its older row
    CHECK(MergeLocal(Board, "ana", 100, 7) == -1 && MergeLocal(Board, "ANA", 99, 7) == -1 && RowsText(Board) == "Eli 101, Ana 100, Ben 100");
    // A better one replaces it
    CHECK(MergeLocal(Board, "ana", 150, 7) == 0 && RowsText(Board) == "ana 150, Eli 101, Ben 100");
    CHECK(Board.Rows.size() == 3);

    // A tie lands below the older row but above worse ones
    Board = ServerBoard("Ana", 100, "Ben", 90);
    CHECK(MergeLocal(Board, "Cy", 100, 7) == 1 && RowsText(Board) == "Ana 100, Cy 100, Ben 90");
    Board = ServerBoard("Ana", 100, "Ben", 90);
    CHECK(MergeLocal(Board, "Cy", 80, 7) == 2 && RowsText(Board) == "Ana 100, Ben 90, Cy 80");
    Board = ServerBoard("Ana", 100, "Ben", 90, "Cy", 80);
    CHECK(MergeLocal(Board, "Dee", 70, 7) == -1 && Board.Rows.size() == 3);

    // Two players of this match with the same score: tie key decides, in either merge order
    Board = ServerBoard("Ana", 100);
    CHECK(MergeLocal(Board, "Ben", 100, 900) == 1);
    CHECK(MergeLocal(Board, "Cy", 100, 300) == 1);
    CHECK(RowsText(Board) == "Ana 100, Cy 100, Ben 100");
    Board = ServerBoard("Ana", 100);
    CHECK(MergeLocal(Board, "Cy", 100, 300) == 1);
    CHECK(MergeLocal(Board, "Ben", 100, 900) == 2);
    CHECK(RowsText(Board) == "Ana 100, Cy 100, Ben 100");

    // Lower is better
    Board = ServerBoard("Ana", 100, "Ben", 200);
    CHECK(MergeLocal(Board, "Cy", 150, 1, false) == 1 && RowsText(Board) == "Ana 100, Cy 150, Ben 200");
    CHECK(MergeLocal(Board, "Ben", 250, 1, false) == -1 && MergeLocal(Board, "Ben", 50, 1, false) == 0);
    CHECK(RowsText(Board) == "Ben 50, Ana 100, Cy 150");
}

// ---------------------------------------------------------------------------
// Packets
// ---------------------------------------------------------------------------

static BOARDS FullBoards()
{
    BOARDS Boards;
    Boards.Game = 1;
    Boards.Version = 0x0102030405060708ull;
    for (uint16_t b = 1; b <= 10; b++)
    {
        BOARD Board;
        Board.Board = b;
        Board.Rules = 1;
        for (int r = 0; r < 3; r++)
        {
            ROW Row;
            Row.Name = std::string(16, (char)('A' + r));
            Row.Score = 99990 - (uint32_t)r;
            Row.Seq = 1000 + (uint64_t)(b * 3 + r);
            Row.Time = 1766400000u + (uint32_t)r;
            Board.Rows.push_back(Row);
        }
        Boards.Boards.push_back(Board);
    }
    return Boards;
}

static void TestWire()
{
    printf("Packets: round trips, sizes, malformed input\n");
    std::vector<uint8_t> Packet;
    TICKET Ticket, GotTicket;
    Ticket.Time = 0x65432100;
    for (int i = 0; i < TicketMacSize; i++)
    {
        Ticket.Mac[i] = (uint8_t)(i * 7 + 1);
    }

    EncodeTicketRequest(Packet);
    CHECK(Packet.size() == TicketRequestSize && Packet[0] == 0x3B && NetplayMatch::IsMatchPacket(Packet.data(), Packet.size()));
    CHECK(DecodeTicketRequest(Packet.data(), Packet.size()));
    CHECK(!DecodeTicketRequest(Packet.data(), Packet.size() - 1)); // not padded: no answer
    CHECK(PacketSubType(Packet.data(), Packet.size()) == Sub_TicketRequest && PacketScoreVersion(Packet.data(), Packet.size()) == ScoreVersion);

    uint8_t Reason = 0xEE;
    uint16_t Valid = 0;
    EncodeTicket(Packet, Reason_None, Ticket);
    CHECK(Packet.size() <= TicketRequestSize); // the answer is never larger than the request
    CHECK(DecodeTicket(Packet.data(), Packet.size(), Reason, GotTicket, Valid));
    CHECK(Reason == Reason_None && Valid == 600 && GotTicket.Time == Ticket.Time && memcmp(GotTicket.Mac, Ticket.Mac, TicketMacSize) == 0);
    for (size_t Cut = 0; Cut < Packet.size(); Cut++)
    {
        CHECK(!DecodeTicket(Packet.data(), Cut, Reason, GotTicket, Valid));
    }

    // A report with everything at its largest stays under 400 bytes
    REPORT Report = MakeReport(0xAB);
    Report.ConnectedMask = Report.HumanMask = 0xF;
    Report.Rom = std::string(MaxRomLength, 'r');
    for (int i = 0; i < 4; i++)
    {
        Report.Name[i] = std::string(16, (char)('a' + i));
        Report.Score[i] = 0xFFFFFF00u + (uint32_t)i;
    }
    Report.OwnPort = 3;
    EncodeReport(Packet, Ticket, 0xCAFE0001, Report);
    CHECK(Packet.size() < 400);
    REPORT Got;
    uint32_t Nonce = 0;
    CHECK(DecodeReport(Packet.data(), Packet.size(), GotTicket, Nonce, Got));
    CHECK(Nonce == 0xCAFE0001 && GotTicket.Time == Ticket.Time && memcmp(GotTicket.Mac, Ticket.Mac, TicketMacSize) == 0);
    CHECK(memcmp(Got.MatchId, Report.MatchId, 32) == 0 && Got.Game == 1 && Got.Board == 1 && Got.Rules == 1 && Got.ScoreTick == Report.ScoreTick);
    CHECK(Got.RoundTicks == 3000 && Got.CheckTick == Report.CheckTick && Got.CheckHash == Report.CheckHash && Got.ConnectedMask == 0xF && Got.HumanMask == 0xF);
    CHECK(Got.AppVersion == 2 && Got.Rom == Report.Rom && Got.OwnPort == 3);
    for (int i = 0; i < 4; i++)
    {
        CHECK(Got.Name[i] == Report.Name[i] && Got.Score[i] == Report.Score[i]);
    }
    for (size_t Cut = 0; Cut < Packet.size(); Cut++)
    {
        CHECK(!DecodeReport(Packet.data(), Cut, GotTicket, Nonce, Got));
    }
    // The shared part leaves out the sender's port and nothing else
    std::vector<uint8_t> Shared1, Shared2;
    EncodeShared(Report, Shared1);
    Report.OwnPort = 0;
    EncodeShared(Report, Shared2);
    CHECK(Shared1 == Shared2);
    Report.Score[2]++;
    Shared2.clear();
    EncodeShared(Report, Shared2);
    CHECK(Shared1 != Shared2);
    // A name longer than a nickname can be is refused at the door
    REPORT LongName = MakeReport(1);
    LongName.Name[0] = std::string(17, 'a');
    EncodeReport(Packet, Ticket, 1, LongName);
    CHECK(!DecodeReport(Packet.data(), Packet.size(), GotTicket, Nonce, Got));
    // Wrong sub-type, wrong leaderboard version
    EncodeReport(Packet, Ticket, 1, MakeReport(1));
    std::vector<uint8_t> Bad = Packet;
    Bad[3] = Sub_BoardRequest;
    CHECK(!DecodeReport(Bad.data(), Bad.size(), GotTicket, Nonce, Got));
    Bad = Packet;
    Bad[4] = ScoreVersion + 1;
    CHECK(!DecodeReport(Bad.data(), Bad.size(), GotTicket, Nonce, Got));
    Bad = Packet;
    Bad[1] = 9; // another matchmaking version: fine, the boards are for every app version
    CHECK(DecodeReport(Bad.data(), Bad.size(), GotTicket, Nonce, Got) && Got.Name[0] == MakeReport(1).Name[0]);
    Bad = Packet;
    Bad[0] = 0x3A;
    CHECK(!DecodeReport(Bad.data(), Bad.size(), GotTicket, Nonce, Got) && PacketSubType(Bad.data(), Bad.size()) == 0);

    // Report answers
    REPORT_ANSWER Answer, GotAnswer;
    Answer.Nonce = 77;
    Answer.Status = Answer_Waiting;
    Answer.Have = 1;
    Answer.Need = 3;
    EncodeReportAnswer(Packet, Answer);
    CHECK(DecodeReportAnswer(Packet.data(), Packet.size(), GotAnswer) && GotAnswer.Nonce == 77 && GotAnswer.Status == Answer_Waiting && GotAnswer.Have == 1 && GotAnswer.Need == 3);
    Answer.Status = Answer_Refused;
    Answer.Reason = Reason_Conflict;
    EncodeReportAnswer(Packet, Answer);
    CHECK(DecodeReportAnswer(Packet.data(), Packet.size(), GotAnswer) && GotAnswer.Status == Answer_Refused && GotAnswer.Reason == Reason_Conflict);
    Answer.Status = Answer_Saved;
    Answer.Reason = 0;
    Answer.Game = 1;
    Answer.Version = 4242;
    Answer.Board = FullBoards().Boards[2];
    EncodeReportAnswer(Packet, Answer);
    CHECK(DecodeReportAnswer(Packet.data(), Packet.size(), GotAnswer));
    CHECK(GotAnswer.Status == Answer_Saved && GotAnswer.Game == 1 && GotAnswer.Version == 4242 && GotAnswer.Board.Board == 3 && GotAnswer.Board.Rows.size() == 3);
    CHECK(GotAnswer.Board.Rows[1].Name == Answer.Board.Rows[1].Name && GotAnswer.Board.Rows[1].Score == Answer.Board.Rows[1].Score &&
          GotAnswer.Board.Rows[1].Seq == Answer.Board.Rows[1].Seq && GotAnswer.Board.Rows[1].Time == Answer.Board.Rows[1].Time);
    for (size_t Cut = 0; Cut < Packet.size(); Cut++)
    {
        CHECK(!DecodeReportAnswer(Packet.data(), Cut, GotAnswer));
    }
    Bad = Packet;
    Bad[HeaderSize + 4] = 9; // no such status
    CHECK(!DecodeReportAnswer(Bad.data(), Bad.size(), GotAnswer));

    // Board request and boards
    uint16_t Game = 0;
    EncodeBoardRequest(Packet, Ticket, 55, 1);
    size_t RequestSize = Packet.size();
    CHECK(DecodeBoardRequest(Packet.data(), Packet.size(), GotTicket, Nonce, Game) && Nonce == 55 && Game == 1 && GotTicket.Time == Ticket.Time);
    for (size_t Cut = 0; Cut < Packet.size(); Cut++)
    {
        CHECK(!DecodeBoardRequest(Packet.data(), Cut, GotTicket, Nonce, Game));
    }
    BOARDS Boards = FullBoards(), GotBoards;
    EncodeBoards(Packet, 55, Reason_None, Boards);
    printf("  full boards answer: %u bytes; largest report: under 400\n", (unsigned)Packet.size());
    CHECK(Packet.size() <= MaxBoardsPacket && Packet.size() > 900);
    CHECK(DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards));
    CHECK(Nonce == 55 && Reason == Reason_None && GotBoards.Game == 1 && GotBoards.Version == Boards.Version && GotBoards.Boards.size() == 10);
    CHECK(GotBoards.Boards[9].Board == 10 && GotBoards.Boards[9].Rows.size() == 3 && GotBoards.Boards[9].Rows[2].Seq == Boards.Boards[9].Rows[2].Seq);
    for (size_t Cut = 0; Cut < Packet.size(); Cut += 7)
    {
        CHECK(!DecodeBoards(Packet.data(), Cut, Nonce, Reason, GotBoards));
    }
    // A refusal is no larger than the request it answers
    BOARDS None;
    None.Game = 1;
    EncodeBoards(Packet, 55, Reason_Ticket, None);
    CHECK(Packet.size() <= RequestSize);
    CHECK(DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards) && Reason == Reason_Ticket && GotBoards.Boards.empty());
    // More boards than fit one datagram: the tail is left out, the packet stays whole
    BOARDS Many = FullBoards();
    for (uint16_t b = 11; b <= 40; b++)
    {
        Many.Boards.push_back(Many.Boards[0]);
        Many.Boards.back().Board = b;
    }
    EncodeBoards(Packet, 1, Reason_None, Many);
    CHECK(Packet.size() <= MaxBoardsPacket);
    CHECK(DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards) && GotBoards.Boards.size() >= 10 && GotBoards.Boards.size() < 40);
    // Rows with a name that could not be a nickname, or more rows than a board has
    BOARDS Odd;
    Odd.Game = 1;
    Odd.Boards.push_back(FullBoards().Boards[0]);
    Odd.Boards[0].Rows[0].Name = "A b";
    EncodeBoards(Packet, 1, Reason_None, Odd);
    CHECK(!DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards));
    Odd.Boards[0].Rows[0].Name = "Ana";
    EncodeBoards(Packet, 1, Reason_None, Odd);
    CHECK(DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards));
    Packet[HeaderSize + 4 + 1 + 2 + 8 + 1 + 4] = 4; // the row count of the first board
    CHECK(!DecodeBoards(Packet.data(), Packet.size(), Nonce, Reason, GotBoards));

    // Random bytes never crash a decoder
    uint32_t Seed = 12345;
    for (int Round = 0; Round < 20000; Round++)
    {
        uint8_t Junk[300];
        Seed = Seed * 1664525u + 1013904223u;
        size_t Size = Seed % sizeof(Junk);
        for (size_t i = 0; i < Size; i++)
        {
            Seed = Seed * 1664525u + 1013904223u;
            Junk[i] = (uint8_t)(Seed >> 24);
        }
        if (Size >= HeaderSize)
        {
            Junk[0] = 0x3B;
            Junk[1] = 1;
            Junk[2] = 0;
            Junk[3] = (uint8_t)(1 + Round % 6);
            Junk[4] = ScoreVersion;
        }
        DecodeTicket(Junk, Size, Reason, GotTicket, Valid);
        DecodeReport(Junk, Size, GotTicket, Nonce, Got);
        DecodeReportAnswer(Junk, Size, GotAnswer);
        DecodeBoardRequest(Junk, Size, GotTicket, Nonce, Game);
        DecodeBoards(Junk, Size, Nonce, Reason, GotBoards);
    }
    CHECK(std::string(ReasonText(Reason_SameAddress)).find("one internet address") != std::string::npos && std::string(ReasonText(Reason_None)).empty());
}

// ---------------------------------------------------------------------------
// The journal on disk
// ---------------------------------------------------------------------------

static STORED_RESULT MakeStored(uint8_t MatchByte, const char * n1, uint32_t s1, const char * n2, uint32_t s2, uint16_t Board = 1)
{
    STORED_RESULT Result;
    Result.Time = 1766400000u + MatchByte;
    memset(Result.MatchId, MatchByte, 32);
    Result.ScoreTick = 5400;
    Result.Game = 1;
    Result.Board = Board;
    Result.Rules = 1;
    Result.RoundTicks = 3000;
    Result.CheckTick = 5430;
    Result.CheckHash = 0xA1B2C3D4E5F60718ull;
    Result.ConnectedMask = 3;
    Result.HumanMask = 3;
    Result.AppVersion = 2;
    Result.Rom = "MGM64-1.0";
    STORED_PLAYER Player;
    Player.Human = true;
    Player.Port = 0;
    Player.Name = n1;
    Player.Score = s1;
    Player.Source = 0xab12cd34;
    Result.Players.push_back(Player);
    Player.Port = 1;
    Player.Name = n2;
    Player.Score = s2;
    Player.Source = 0xef567890;
    Result.Players.push_back(Player);
    return Result;
}

static bool WaitWritten(CScoreStore & Store, std::vector<CScoreStore::DONE> & Done, size_t Want)
{
    for (int i = 0; i < 5000 && Done.size() < Want; i++)
    {
        Store.TakeDone(Done);
        if (Done.size() < Want)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return Done.size() >= Want;
}

static void TestJournalLines()
{
    printf("Journal lines: format, checksum, fields this build doesn't know\n");
    STORED_RESULT Result = MakeStored(0x11, "Ana", 100, "Ben", 90);
    Result.Seq = 7;
    Result.ConnectedMask = 7;
    STORED_PLAYER Watcher;
    Watcher.Port = 2;
    Watcher.Source = 0xab12cd34;
    Result.Players.push_back(Watcher);
    std::string Line = FormatResultLine(Result);
    CHECK(Line.compare(0, 8, "R seq=7 ") == 0);
    CHECK(Line.find(" match=1111111111111111111111111111111111111111111111111111111111111111 ") != std::string::npos);
    CHECK(Line.find(" p1=Ana:100:ab12cd34 p2=Ben:90:ef567890 s3=ab12cd34 c=") != std::string::npos);
    CHECK(Line.find(" chash=a1b2c3d4e5f60718 ") != std::string::npos && Line.find('\n') == std::string::npos);

    STORED_RESULT Got;
    uint64_t Seq = 0;
    std::string Error;
    CHECK(ParseJournalLine(Line, Got, Seq, Error) == Line_Result);
    CHECK(Seq == 7 && Got.Seq == 7 && Got.Time == Result.Time && memcmp(Got.MatchId, Result.MatchId, 32) == 0 && Got.ScoreTick == 5400);
    CHECK(Got.Game == 1 && Got.Board == 1 && Got.Rules == 1 && Got.RoundTicks == 3000 && Got.CheckTick == 5430 && Got.CheckHash == Result.CheckHash);
    CHECK(Got.ConnectedMask == 7 && Got.HumanMask == 3 && Got.AppVersion == 2 && Got.Rom == "MGM64-1.0" && Got.Players.size() == 3);
    CHECK(Got.Players[0].Human && Got.Players[0].Name == "Ana" && Got.Players[0].Score == 100 && Got.Players[0].Source == 0xab12cd34 && Got.Players[0].Port == 0);
    CHECK(!Got.Players[2].Human && Got.Players[2].Port == 2 && Got.Players[2].Source == 0xab12cd34);
    CHECK(FormatResultLine(Got) == Line);

    // Any changed character breaks the checksum
    for (size_t i = 0; i < Line.size(); i += 3)
    {
        std::string Damaged = Line;
        Damaged[i] = Damaged[i] == 'x' ? 'y' : 'x';
        CHECK(ParseJournalLine(Damaged, Got, Seq, Error) == Line_Bad);
    }
    CHECK(ParseJournalLine(Line.substr(0, Line.size() - 1), Got, Seq, Error) == Line_Bad);
    CHECK(ParseJournalLine("", Got, Seq, Error) == Line_Blank && ParseJournalLine("  ", Got, Seq, Error) == Line_Blank);
    // A key from a newer build is skipped; the rest of the line still counts
    std::string Newer = AddLineChecksum("R seq=8 t=5 match=" + std::string(64, 'a') + " tick=9 game=1 board=2 rules=1 mood=happy conn=3 human=1 p1=Ana:5:00000001 q9=zz");
    CHECK(ParseJournalLine(Newer, Got, Seq, Error) == Line_Result && Got.Board == 2 && Got.Players.size() == 1 && Seq == 8);
    // A record letter from a newer build is skipped, and its seq still counts
    CHECK(ParseJournalLine(AddLineChecksum("N seq=12 note=hello"), Got, Seq, Error) == Line_Skipped && Seq == 12);
    CHECK(ParseJournalLine(AddLineChecksum("ZZ whatever"), Got, Seq, Error) == Line_Skipped && Seq == 0);
    // A good checksum does not excuse a result line with a broken field
    CHECK(ParseJournalLine(AddLineChecksum("R seq=8 match=" + std::string(64, 'a') + " tick=9 game=1"), Got, Seq, Error) == Line_Bad);
    CHECK(ParseJournalLine(AddLineChecksum("R seq=8 match=" + std::string(64, 'a') + " tick=x game=1 board=1"), Got, Seq, Error) == Line_Bad);
    CHECK(ParseJournalLine(AddLineChecksum("R seq=8 match=" + std::string(64, 'a') + " tick=1 game=1 board=1 p1=A:b:00000001"), Got, Seq, Error) == Line_Bad);
    CHECK(ParseJournalLine(AddLineChecksum("R seq=8 match=" + std::string(64, 'a') + " tick=1 game=1 board=1 p1=A%:1:00000001"), Got, Seq, Error) == Line_Bad);
    CHECK(ParseJournalLine(AddLineChecksum("R seq=99999999999999999999999 match=" + std::string(64, 'a') + " tick=1 game=1 board=1"), Got, Seq, Error) == Line_Bad);
}

static void TestJournalStore()
{
    printf("Journal: write, restart, lock, crash, damage, missing file\n");
    std::string Dir = TempDir();
    std::string Path = Dir + "/scores.journal";
    std::vector<CScoreStore::DONE> Done;
    std::vector<std::string> Log;
    uint8_t Key[KeySize];
    {
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.State() == CScoreStore::State_On);
        CHECK(ReadFile(Path) == "RN64SCORES 1\n");
        CHECK(Store.HasKey() && ReadFile(Dir + "/ticket.key").size() == 65);
        struct stat Info;
        CHECK(stat((Dir + "/ticket.key").c_str(), &Info) == 0 && (Info.st_mode & 0077) == 0); // the service user only
        memcpy(Key, Store.Key(), KeySize);

        // A second server on the same folder stays off and touches nothing
        CScoreStore Second;
        CHECK(!Second.Open(Dir) && Second.State() == CScoreStore::State_Off && Second.Problem().find("another server") != std::string::npos);
        STORED_RESULT Refused = MakeStored(0x55, "Ana", 1, "Ben", 2);
        CHECK(Second.Append(Refused) == 0);

        // Not in Results (so never "saved") until the writer has flushed it
        Store.SetWriterPausedForTest(true);
        STORED_RESULT First = MakeStored(0x01, "Ana", 100, "Ben", 90);
        CHECK(Store.Append(First) == 1 && First.Seq == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        Store.TakeDone(Done);
        CHECK(Done.empty() && Store.Results().empty() && Store.Queued() == 1 && ReadFile(Path) == "RN64SCORES 1\n");
        Store.SetWriterPausedForTest(false);
        CHECK(WaitWritten(Store, Done, 1) && Done[0].Ok && Done[0].Seq == 1);
        CHECK(Store.Results().size() == 1 && Store.Results()[0].Seq == 1);
        CHECK(ReadFile(Path) == "RN64SCORES 1\n" + FormatResultLine(First) + "\n");

        STORED_RESULT Next = MakeStored(0x02, "Cyd", 80, "Dee", 70);
        CHECK(Store.Append(Next) == 2);
        // Closing writes what is still queued
        Store.Close();
        CHECK(Store.Results().size() == 2);
        // With the first server gone the folder is free again
        CHECK(Second.Open(Dir) && Second.Results().size() == 2);
        CHECK(memcmp(Second.Key(), Key, KeySize) == 0); // the key is kept, never made anew
    }

    // Restart: everything is read back, and seq carries on
    {
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.Results().size() == 2 && Store.Results()[1].Players[0].Name == "Cyd");
        STORED_RESULT Third = MakeStored(0x03, "Eli", 60, "Ana", 50);
        CHECK(Store.Append(Third) == 3);
        Done.clear();
        CHECK(WaitWritten(Store, Done, 1) && Done[0].Ok);
    }
    std::string Good = ReadFile(Path);
    CHECK(CountLines(Good, "R ") == 3);

    // Power loss in the middle of a write: half a line at the end
    {
        std::string HalfLine = FormatResultLine(MakeStored(0x04, "Ana", 1, "Ben", 2)).substr(0, 70);
        WriteFile(Path, Good + HalfLine);
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.State() == CScoreStore::State_On && Store.Results().size() == 3);
        CHECK(ReadFile(Path) == Good); // trimmed back to whole lines
        Store.TakeLog(Log);
        std::string Aside;
        for (size_t i = 0; i < Log.size(); i++)
        {
            size_t At = Log[i].find(Path + ".cut-");
            if (At != std::string::npos)
            {
                Aside = Log[i].substr(At, Log[i].find(' ', At) - At);
            }
        }
        CHECK(!Aside.empty() && ReadFile(Aside) == HalfLine); // and the cut-off piece is kept
        // The next result gets the next seq and a whole line of its own
        STORED_RESULT Fourth = MakeStored(0x05, "Dee", 40, "Cyd", 30);
        CHECK(Store.Append(Fourth) == 4);
        Done.clear();
        CHECK(WaitWritten(Store, Done, 1) && Done[0].Ok);
    }
    Good = ReadFile(Path);
    CHECK(CountLines(Good, "R ") == 4);
    // The same with a whole last line of rubbish (a block the disk never filled in)
    {
        WriteFile(Path, Good + std::string(100, '\0') + "\n");
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.Results().size() == 4 && ReadFile(Path) == Good);
    }
    // A line whose write stopped right before its line end was never "saved": also set aside
    {
        WriteFile(Path, Good + FormatResultLine(MakeStored(0x06, "Ana", 1, "Ben", 2)));
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.Results().size() == 4 && ReadFile(Path) == Good);
    }

    // A bad checksum anywhere else: read-only, loud, and the file is left alone
    {
        std::string Damaged = Good;
        size_t At = Damaged.find("p1=Ana:100");
        CHECK(At != std::string::npos);
        Damaged.replace(At, 10, "p1=Ana:999");
        WriteFile(Path, Damaged);
        CScoreStore Store;
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_ReadOnly);
        CHECK(Store.Problem().find("line 2") != std::string::npos && Store.Problem().find("damaged") != std::string::npos);
        CHECK(Store.Results().size() == 3); // the lines that can be trusted
        STORED_RESULT More = MakeStored(0x07, "Ana", 1, "Ben", 2);
        CHECK(Store.Append(More) == 0);
        Store.Close();
        CHECK(ReadFile(Path) == Damaged);
        JOURNAL_READ Read;
        ReadJournal(Path, Read);
        CHECK(Read.Exists && !Read.Readable && Read.BadLines == 1 && Read.FirstBadLine == 2);
        std::string Summary;
        CHECK(CheckScores(Dir, Summary) == 1 && Summary.find("NOT READABLE") != std::string::npos);
        // Damage in the middle plus a cut-off end is still damage in the middle
        WriteFile(Path, Damaged + "R seq=9 half");
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_ReadOnly && ReadFile(Path) == Damaged + "R seq=9 half");
    }
    // Two damaged whole lines at the end are damage, not a cut-off tail:
    // players were told those results are saved, so nothing is trimmed
    {
        std::string Damaged = Good;
        size_t Last = Damaged.rfind("\nR ");
        size_t Before = Damaged.rfind("\nR ", Last - 1);
        CHECK(Last != std::string::npos && Before != std::string::npos);
        Damaged[Last + 8] ^= 1;
        Damaged[Before + 8] ^= 1;
        WriteFile(Path, Damaged);
        CScoreStore Store;
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_ReadOnly && ReadFile(Path) == Damaged);
    }
    WriteFile(Path, Good);

    // A file from a newer build: unknown keys and record kinds are kept and skipped
    {
        std::string Newer = Good + AddLineChecksum("N seq=40 note=a-newer-build-wrote-this") + "\n" +
                            AddLineChecksum("R seq=41 t=9 match=" + std::string(64, 'b') + " tick=77 game=1 board=1 rules=1 conn=3 human=3 weather=rain p1=Flo:95:00000001 p2=Gus:3:00000002") + "\n";
        WriteFile(Path, Newer);
        CScoreStore Store;
        CHECK(Store.Open(Dir) && Store.Results().size() == 5 && Store.Results()[4].Players[0].Name == "Flo");
        STORED_RESULT After = MakeStored(0x08, "Ana", 1, "Ben", 2);
        CHECK(Store.Append(After) == 42); // after the highest seq of any record
        Done.clear();
        CHECK(WaitWritten(Store, Done, 1) && Done[0].Ok);
        Store.Close();
        std::string Now = ReadFile(Path);
        CHECK(Now.compare(0, Newer.size(), Newer) == 0 && Now.find("note=a-newer-build-wrote-this") != std::string::npos); // nothing rewritten
        std::string Summary;
        CHECK(CheckScores(Dir, Summary) == 0 && Summary.find("6 results") != std::string::npos && Summary.find("1 records of kinds this build skips") != std::string::npos);
    }

    // A format this build does not read: off, untouched
    {
        std::string Future = "RN64SCORES 2\nwhatever comes next\n";
        WriteFile(Path, Future);
        CScoreStore Store;
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_Off && Store.Problem().find("format 2") != std::string::npos);
        Store.Close();
        CHECK(ReadFile(Path) == Future);
        std::string Summary;
        CHECK(CheckScores(Dir, Summary) == 1);
        WriteFile(Path, "something else entirely\n");
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_Off);
        Store.Close();
        CHECK(ReadFile(Path) == "something else entirely\n");
    }

    // Disk nearly full: the write is refused, the store stays usable
    {
        WriteFile(Path, Good);
        CScoreStore Store;
        CHECK(Store.Open(Dir));
        Store.SetMinFreeBytes(UINT64_MAX);
        STORED_RESULT Result = MakeStored(0x09, "Ana", 1, "Ben", 2);
        CHECK(Store.Append(Result) == 5);
        Done.clear();
        CHECK(WaitWritten(Store, Done, 1) && !Done[0].Ok && Done[0].Error.find("free") != std::string::npos);
        CHECK(Store.State() == CScoreStore::State_On && ReadFile(Path) == Good && Store.Results().size() == 4);
        Store.SetMinFreeBytes(1);
        STORED_RESULT Again = MakeStored(0x0A, "Ana", 1, "Ben", 2);
        CHECK(Store.Append(Again) == 6);
        Done.clear();
        CHECK(WaitWritten(Store, Done, 1) && Done[0].Ok);
    }

    // The journal is gone but backups exist: stay off, never start empty
    {
        unlink(Path.c_str());
        mkdir((Dir + "/backups").c_str(), 0700);
        WriteFile(Dir + "/backups/scores-20261220.journal.gz", "x");
        CScoreStore Store;
        CHECK(!Store.Open(Dir) && Store.State() == CScoreStore::State_Off && Store.Problem().find("backups") != std::string::npos);
        CHECK(!FileExists(Path));
        CHECK(Store.HasKey()); // tickets still work, so apps hear "unavailable"
        Store.Close();
        // The same for an empty file left by a mistake
        WriteFile(Path, "");
        CHECK(!Store.Open(Dir) && ReadFile(Path).empty());
        Store.Close();
        unlink(Path.c_str());
        // Other files in backups don't count
        unlink((Dir + "/backups/scores-20261220.journal.gz").c_str());
        WriteFile(Dir + "/backups/readme.txt", "x");
        CHECK(Store.Open(Dir) && ReadFile(Path) == "RN64SCORES 1\n");
        Store.Close();
    }
    // Cut off while the very first line was written: started again
    {
        WriteFile(Path, "RN64SC");
        CScoreStore Store;
        CHECK(Store.Open(Dir) && ReadFile(Path) == "RN64SCORES 1\n");
    }
    // A key file that is not a key is never replaced
    {
        std::string KeyText = ReadFile(Dir + "/ticket.key");
        WriteFile(Dir + "/ticket.key", "not a key\n");
        CScoreStore Store;
        CHECK(!Store.Open(Dir) && !Store.HasKey() && ReadFile(Dir + "/ticket.key") == "not a key\n");
        WriteFile(Dir + "/ticket.key", KeyText);
    }
    // No journal yet: the check passes (an update is never blocked by a fresh install)
    {
        std::string Fresh = TempDir(), Summary;
        CHECK(CheckScores(Fresh, Summary) == 0 && !FileExists(Fresh + "/scores.journal") && !FileExists(Fresh + "/scores.lock") && !FileExists(Fresh + "/ticket.key"));
        RemoveDir(Fresh);
    }
    RemoveDir(Dir);
}

// The sample journal kept in the repository, one per format version. A
// build that can no longer read it must fail here.
static void WriteSample(const std::string & Path)
{
    std::string Text = "RN64SCORES 1\n";
    struct DAY
    {
        const char * Name1;
        uint32_t Score1;
        const char * Name2;
        uint32_t Score2;
    };
    // The worked week from the design on board 3, each winner with a partner
    static const DAY Week[] = {{"Ana", 90, "Flo", 1}, {"Ben", 90, "Flo", 2}, {"Cyd", 90, "Gus", 1}, {"Dee", 90, "Gus", 2}, {"Eli", 91, "Flo", 3}, {"Ana", 90, "Gus", 3}};
    uint64_t Seq = 0;
    for (size_t i = 0; i < sizeof(Week) / sizeof(Week[0]); i++)
    {
        STORED_RESULT Result = MakeStored((uint8_t)(0x10 + i), Week[i].Name1, Week[i].Score1, Week[i].Name2, Week[i].Score2, 3);
        Result.Seq = ++Seq;
        Text += FormatResultLine(Result) + "\n";
    }
    // A three-player result with a refused name and a slot the game played itself
    STORED_RESULT Mixed = MakeStored(0x20, "Hal", 12, "-", 50, 1);
    Mixed.Seq = ++Seq;
    Mixed.ConnectedMask = 7;
    STORED_PLAYER Watcher;
    Watcher.Port = 2;
    Watcher.Source = 0x0badf00d;
    Mixed.Players.push_back(Watcher);
    Text += FormatResultLine(Mixed) + "\n";
    // A board and a rules version this build does not rank
    STORED_RESULT Unknown = MakeStored(0x21, "Ana", 5, "Ben", 6, 99);
    Unknown.Seq = ++Seq;
    Text += FormatResultLine(Unknown) + "\n";
    STORED_RESULT OldRules = MakeStored(0x22, "Ana", 55, "Ben", 66, 1);
    OldRules.Seq = ++Seq;
    OldRules.Rules = 0;
    Text += FormatResultLine(OldRules) + "\n";
    // What a newer build might add
    Text += AddLineChecksum("N seq=" + std::to_string(++Seq) + " note=record-kind-from-a-newer-build") + "\n";
    Text += AddLineChecksum("R seq=" + std::to_string(++Seq) + " t=1766400100 match=" + std::string(64, 'c') +
                            " tick=9000 game=1 board=8 rules=1 round=1300 ctick=9030 chash=0000000000000001 conn=3 human=3 app=3 rom=MGM64-1.1 region=eu p1=Ivy:18:ab12cd34 p2=Jon:18:ef567890 extra") +
            "\n";
    WriteFile(Path, Text);
}

static void TestSampleJournal()
{
    printf("Sample journal: format 1 as kept in the repository\n");
    const char * Samples = getenv("NETPLAY_SCORE_SAMPLES");
    if (Samples == nullptr)
    {
        printf("  FAILED: NETPLAY_SCORE_SAMPLES is not set (run through run_score_tests.sh)\n");
        g_Failures++;
        return;
    }
    std::string Path = std::string(Samples) + "/scores-format1.journal";
    JOURNAL_READ Read;
    ReadJournal(Path, Read);
    CHECK(Read.Exists && Read.Readable && Read.CutTail.empty());
    CHECK(Read.Results.size() == 10 && Read.Skipped == 1 && Read.LastSeq == 11);
    MODERATION None;
    CBoardSet Boards;
    for (size_t i = 0; i < Read.Results.size(); i++)
    {
        Boards.Apply(Read.Results[i], None);
    }
    CHECK(RowsText(Boards.Board(1, 3)) == "Eli 91, Ana 90, Ben 90");
    CHECK(RowsText(Boards.Board(1, 1)) == "Hal 12"); // the refused name and the old rules version are not shown
    CHECK(Boards.Board(1, 99).Rows.empty());
    // Same score in the same result: ordered by the tie key, the same on every start
    BOARD Splash = Boards.Board(1, 8);
    uint8_t Match[32];
    memset(Match, 0xcc, 32);
    bool IvyFirst = TieKey(Match, 9000, 0) < TieKey(Match, 9000, 1);
    CHECK(RowsText(Splash) == (IvyFirst ? "Ivy 18, Jon 18" : "Jon 18, Ivy 18"));
    CHECK(Boards.Version(1) == 11);
    // The file itself is what this build writes for the same data
    std::string Dir = TempDir();
    WriteSample(Dir + "/again.journal");
    CHECK(ReadFile(Dir + "/again.journal") == ReadFile(Path));
    // And a server started on a copy of it carries on after it
    WriteFile(Dir + "/scores.journal", ReadFile(Path));
    {
        TEST_SERVER Server(Dir);
        CHECK(Server.Server.Store().State() == CScoreStore::State_On);
        CHECK(RowsText(Server.Board(3)) == "Eli 91, Ana 90, Ben 90");
        REPORT_ANSWER Answer = Server.Play(MakeReport(0x77));
        CHECK(Answer.Status == Answer_Saved && Server.Server.Store().Results().back().Seq == 12);
    }
    RemoveDir(Dir);
}

// ---------------------------------------------------------------------------
// Moderation
// ---------------------------------------------------------------------------

static void TestModeration()
{
    printf("Moderation: void one result, one entry, one source\n");
    MODERATION Parsed;
    ParseModeration("# removals\n"
                    "void seq=1042 port=1\n"
                    "void seq=7   # the whole result\n"
                    "\n"
                    "void src=ab12cd34\r\n"
                    "void seq=5 port=9\n"
                    "void\n"
                    "void src=xyz\n"
                    "void seq=3 src=ab12cd34\n"
                    "remove seq=3\n"
                    "void port=2\n",
                    Parsed);
    CHECK(Parsed.Entries.size() == 2 && Parsed.Sources.size() == 1 && Parsed.Warnings.size() == 6);
    CHECK(Parsed.IsVoid(1042, 0, 1) && !Parsed.IsVoid(1042, 1, 1) && Parsed.IsVoid(7, 0, 1) && Parsed.IsVoid(7, 3, 1));
    CHECK(Parsed.IsVoid(1, 0, 0xab12cd34) && !Parsed.IsVoid(1, 0, 0xab12cd35));
    CHECK(Parsed.Warnings[0].find("line 6") != std::string::npos);

    TEST_SERVER Server;
    REPORT First = MakeReport(1); // Ana 10, Ben 7, from homes A and B
    CHECK(Server.Play(First).Status == Answer_Saved);
    REPORT Second = MakeReport(2);
    Second.Name[0] = "Cyd";
    Second.Name[1] = "Dee";
    Second.Score[0] = 9;
    Second.Score[1] = 8;
    CHECK(Server.Play(Second, HomeC, HomeD).Status == Answer_Saved);
    CHECK(RowsText(Server.Board(1)) == "Ana 10, Cyd 9, Dee 8");
    uint64_t Version = Server.Server.Boards(1).Version;
    CHECK(Version == 2);
    std::string Before = Server.Journal();

    // One player's entry
    WriteFile(Server.Dir + "/moderation.txt", "void seq=1 port=1\n");
    Server.Server.ReloadModeration();
    CHECK(RowsText(Server.Board(1)) == "Cyd 9, Dee 8, Ben 7");
    // The whole result
    WriteFile(Server.Dir + "/moderation.txt", "void seq=2\n");
    Server.Server.ReloadModeration();
    CHECK(RowsText(Server.Board(1)) == "Ana 10, Ben 7");
    // Everything from one source, by the scramble in the journal
    char Source[16];
    snprintf(Source, sizeof(Source), "%08x", (unsigned)Server.Server.Scramble(Addr(HomeD)));
    CHECK(Before.find(std::string("p2=Dee:8:") + Source) != std::string::npos);
    WriteFile(Server.Dir + "/moderation.txt", std::string("void src=") + Source + "\nnonsense here\n");
    Server.Server.ReloadModeration();
    CHECK(RowsText(Server.Board(1)) == "Ana 10, Cyd 9, Ben 7");
    Server.Poll();
    CHECK(Server.Logged("re-read moderation.txt") && Server.Logged("line 2 was not understood"));
    // A voided source's later results are hidden too, as soon as they are stored
    REPORT Third = MakeReport(3);
    Third.Name[0] = "Eli";
    Third.Name[1] = "Dee";
    Third.Score[0] = 3;
    Third.Score[1] = 50;
    CHECK(Server.Play(Third, HomeA, HomeD).Status == Answer_Saved);
    CHECK(RowsText(Server.Board(1)) == "Ana 10, Cyd 9, Ben 7");
    // Nothing was ever taken out of the journal, and the address never went in
    CHECK(Server.Journal().compare(0, Before.size(), Before) == 0 && CountLines(Server.Journal(), "R ") == 3);
    CHECK(Server.Journal().find("11.0.0") == std::string::npos && Server.Journal().find("0b0000") == std::string::npos);
    // Removing the file brings everything back
    unlink((Server.Dir + "/moderation.txt").c_str());
    Server.Server.ReloadModeration();
    CHECK(RowsText(Server.Board(1)) == "Dee 50, Ana 10, Cyd 9");
}

// ---------------------------------------------------------------------------
// The rules a result must pass
// ---------------------------------------------------------------------------

static void TestAgreement()
{
    printf("Agreement: everyone reports the same thing, from two addresses\n");
    TEST_SERVER Server;
    REPORT Result = MakeReport(1);

    // Two players, two homes
    REPORT_ANSWER Answer = Server.Report(Addr(HomeA), Result, 0);
    CHECK(Answer.Status == Answer_Waiting && Answer.Have == 1 && Answer.Need == 2);
    Answer = Server.Report(Addr(HomeA), Result, 0); // a repeat counts once
    CHECK(Answer.Status == Answer_Waiting && Answer.Have == 1 && Answer.Need == 2);
    CHECK(CountLines(Server.Journal(), "R ") == 0 && Server.Board(1).Rows.empty());
    Server.Server.Store().SetWriterPausedForTest(true);
    Answer = Server.Report(Addr(HomeB, 4100), Result, 1);
    CHECK(Answer.Status == Answer_Waiting && Answer.Have == 2 && Answer.Need == 2);
    // Agreed but not on disk yet: nobody hears "saved", no board shows it
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Server.Poll();
    CHECK(Server.Sent.empty() && Server.Board(1).Rows.empty());
    CHECK(Server.Report(Addr(HomeA), Result, 0).Status == Answer_Waiting);
    Server.Server.Store().SetWriterPausedForTest(false);
    Server.Flush();
    // Flushed: both players are told at once, with the new top rows
    CHECK(Server.Sent.size() == 2);
    if (Server.Sent.size() == 2)
    {
        REPORT_ANSWER Pushed;
        CHECK(Server.Sent[0].To == Addr(HomeA) && Server.Sent[1].To == Addr(HomeB, 4100));
        CHECK(DecodeReportAnswer(Server.Sent[1].Packet.data(), Server.Sent[1].Packet.size(), Pushed) && Pushed.Status == Answer_Saved && RowsText(Pushed.Board) == "Ana 10, Ben 7");
    }
    Answer = Server.Report(Addr(HomeA), Result, 0);
    CHECK(Answer.Status == Answer_Saved && Answer.Game == 1 && Answer.Version == 1 && Answer.Board.Board == 1 && RowsText(Answer.Board) == "Ana 10, Ben 7");
    CHECK(Answer.Board.Rows[0].Seq == 1 && Answer.Board.Rows[0].Time == T0 / 1000);
    CHECK(CountLines(Server.Journal(), "R ") == 1 && Server.Server.PendingCount() == 0);
    CHECK(Server.Logged("changed the top 3 of Gutsy Golbat") && Server.Logged("Ana 10 from source"));

    // Replays do nothing, from anyone, however often
    CHECK(Server.Report(Addr(HomeB), Result, 1).Status == Answer_Saved);
    CHECK(Server.Report(Addr(HomeC), Result, 0).Status == Answer_Saved);
    REPORT Twisted = Result;
    Twisted.Score[0] = 99; // same match and tick, another score: still the stored one
    Answer = Server.Report(Addr(HomeC), Twisted, 0);
    CHECK(Answer.Status == Answer_Saved && RowsText(Answer.Board) == "Ana 10, Ben 7");
    Server.Flush();
    CHECK(CountLines(Server.Journal(), "R ") == 1);
    // The same match a round later is a new result
    REPORT Later = MakeReport(1, 12000);
    Later.Score[1] = 11;
    CHECK(Server.Play(Later).Status == Answer_Saved);
    CHECK(RowsText(Server.Board(1)) == "Ben 11, Ana 10" && CountLines(Server.Journal(), "R ") == 2);

    // Three players: two of three is not enough
    REPORT Three = MakeReport(2);
    Three.ConnectedMask = Three.HumanMask = 0x7;
    Three.Name[2] = "Cyd";
    Three.Score[2] = 20;
    CHECK(Server.Report(Addr(HomeA), Three, 0).Have == 1);
    Answer = Server.Report(Addr(HomeB), Three, 1);
    CHECK(Answer.Status == Answer_Waiting && Answer.Have == 2 && Answer.Need == 3);
    Server.Advance(599000);
    Server.Poll();
    CHECK(Server.Report(Addr(HomeB), Three, 1).Status == Answer_Waiting);
    // Ten minutes after the first report the result is discarded, and the log says who was silent
    Server.Advance(2000);
    Server.Poll();
    Answer = Server.Report(Addr(HomeC), Three, 2);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Silent);
    CHECK(Server.Logged("no report for port 3 within 10 minutes"));
    CHECK(CountLines(Server.Journal(), "R ") == 2);
    // ...and forgotten ten minutes later
    Server.Advance(601000);
    Server.Poll();
    CHECK(Server.Server.PendingCount() == 0);
    // All three: stored
    REPORT Three2 = Three;
    Three2.ScoreTick = 9000;
    Server.Report(Addr(HomeA), Three2, 0);
    Server.Report(Addr(HomeC), Three2, 2);
    CHECK(Server.Report(Addr(HomeB), Three2, 1).Have == 3);
    Server.Flush();
    CHECK(Server.Report(Addr(HomeB), Three2, 1).Status == Answer_Saved && RowsText(Server.Board(1)) == "Cyd 20, Ben 11, Ana 10");

    // A report that differs in any field discards the result and is logged
    static const char * const Fields[] = {"score", "name", "round", "check hash", "check tick", "human", "rom", "app", "rules", "board", "game", "other port's score"};
    for (int Field = 0; Field < 12; Field++)
    {
        REPORT Mine = MakeReport((uint8_t)(0x30 + Field));
        REPORT Theirs = Mine;
        switch (Field)
        {
        case 0: Theirs.Score[1] = 8; break;
        case 1: Theirs.Name[0] = "Anna"; break;
        case 2: Theirs.RoundTicks++; break;
        case 3: Theirs.CheckHash ^= 1; break;
        case 4: Theirs.CheckTick++; break;
        case 5: Theirs.HumanMask = 1; break;
        case 6: Theirs.Rom = "MGM64-1.1"; break;
        case 7: Theirs.AppVersion++; break;
        case 8: Theirs.Rules = 2; break;
        case 9: Theirs.Board = 3; break;
        case 10: Theirs.Game = 2; break;
        case 11: Theirs.Score[3] = 1; break; // a port nobody is on still has to match
        }
        Server.Log.clear();
        CHECK(Server.Report(Addr(HomeA), Mine, 0).Status == Answer_Waiting);
        Answer = Server.Report(Addr(HomeB), Theirs, 1);
        if (Answer.Status != Answer_Refused || Answer.Reason != Reason_Conflict)
        {
            printf("  FAILED: a different %s was not a conflict\n", Fields[Field]);
            g_Failures++;
        }
        Server.Poll();
        CHECK(Server.Logged("CONFLICT") && Server.Logged("port 2 from source") && Server.Logged("port 1 from source"));
        // Final for everyone, also for the player who was right
        Answer = Server.Report(Addr(HomeA), Mine, 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Conflict);
        Answer = Server.Report(Addr(HomeB), Mine, 1);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Conflict);
    }
    Server.Flush();
    CHECK(CountLines(Server.Journal(), "R ") == 3);
    // The number of connected players is part of what must agree
    REPORT Mask = MakeReport(0x40);
    REPORT Mask3 = Mask;
    Mask3.ConnectedMask = 7;
    Mask3.Name[2] = "Cyd";
    Server.Report(Addr(HomeA), Mask, 0);
    CHECK(Server.Report(Addr(HomeB), Mask3, 1).Reason == Reason_Conflict);
}

static void TestAddressRule()
{
    printf("Agreement: one internet address can't agree with itself\n");
    TEST_SERVER Server;
    // Two PCs in one home (two ports of one address): does not count
    REPORT Result = MakeReport(1);
    CHECK(Server.Report(Addr(HomeA, 4000), Result, 0).Status == Answer_Waiting);
    REPORT_ANSWER Answer = Server.Report(Addr(HomeA, 4001), Result, 1);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_SameAddress);
    Server.Flush();
    CHECK(CountLines(Server.Journal(), "R ") == 0 && Server.Logged("does not count") && Server.Board(1).Rows.empty());
    CHECK(Server.Report(Addr(HomeA, 4000), Result, 0).Reason == Reason_SameAddress);
    // One PC that sends both players' reports: the same
    REPORT Alone = MakeReport(2);
    Server.Report(Addr(HomeB), Alone, 0);
    CHECK(Server.Report(Addr(HomeB), Alone, 1).Reason == Reason_SameAddress);
    // Three players, two of them in one home, the third elsewhere: counts
    REPORT Three = MakeReport(3);
    Three.ConnectedMask = Three.HumanMask = 7;
    Three.Name[2] = "Cyd";
    Three.Score[2] = 3;
    Server.Report(Addr(HomeA, 4000), Three, 0);
    Server.Report(Addr(HomeA, 4001), Three, 1);
    Server.Report(Addr(HomeB), Three, 2);
    Server.Flush();
    CHECK(Server.Report(Addr(HomeB), Three, 2).Status == Answer_Saved);
    // Ana and Ben play from the same home: the same scramble; Cy's differs
    char SourceA[16], SourceB[16];
    snprintf(SourceA, sizeof(SourceA), "%08x", (unsigned)Server.Server.Scramble(Addr(HomeA, 1)));
    snprintf(SourceB, sizeof(SourceB), "%08x", (unsigned)Server.Server.Scramble(Addr(HomeB, 2)));
    CHECK(std::string(SourceA) != SourceB);
    CHECK(Server.Journal().find(std::string("p1=Ana:10:") + SourceA + " p2=Ben:7:" + SourceA + " p3=Cyd:3:" + SourceB) != std::string::npos);
    // One player alone
    REPORT Solo = MakeReport(4);
    Solo.ConnectedMask = 1;
    Answer = Server.Report(Addr(HomeA), Solo, 0);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_OnePlayer);
    CHECK(Server.Server.PendingCount() == 2); // only the two refused results are remembered
}

static void TestTickets()
{
    printf("Tickets: tied to the address, 10 minutes, survive a restart\n");
    std::string Dir = TempDir();
    REPORT Result = MakeReport(1);
    TICKET TicketA, TicketB;
    {
        TEST_SERVER Server(Dir);
        CHECK(Server.Ticket(Addr(HomeA), TicketA) && TicketA.Time == T0 / 1000);
        CHECK(Server.Ticket(Addr(HomeB), TicketB));
        CHECK(memcmp(TicketA.Mac, TicketB.Mac, TicketMacSize) != 0);
        // The right ticket, from another port of the same address
        CHECK(Server.ReportWith(Addr(HomeA, 9999), TicketA, Result, 0).Status == Answer_Waiting);
        // Someone else's ticket, a made-up one, none at all
        REPORT_ANSWER Answer = Server.ReportWith(Addr(HomeC), TicketA, Result, 1);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
        TICKET Forged = TicketB;
        Forged.Mac[5] ^= 1;
        CHECK(Server.ReportWith(Addr(HomeB), Forged, Result, 1).Reason == Reason_Ticket);
        Forged = TicketB;
        Forged.Time++;
        CHECK(Server.ReportWith(Addr(HomeB), Forged, Result, 1).Reason == Reason_Ticket);
        CHECK(Server.ReportWith(Addr(HomeB), TICKET(), Result, 1).Reason == Reason_Ticket);
        CHECK(Server.Report(Addr(HomeA), Result, 0).Have == 1); // none of those counted as a report
        // Valid for ten minutes, not a second longer
        Server.Advance(600000);
        CHECK(Server.ReportWith(Addr(HomeB), TicketB, Result, 1).Status == Answer_Waiting);
        Server.Flush();
        REPORT Next = MakeReport(2);
        Server.Advance(1000);
        Answer = Server.ReportWith(Addr(HomeB), TicketB, Next, 1);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
        // A ticket from the future (the clock was set back) is no good either
        TICKET Future = Server.Server.MakeTicket(Addr(HomeB));
        Server.Advance(-60000);
        CHECK(Server.ReportWith(Addr(HomeB), Future, Next, 1).Reason == Reason_Ticket);
        Server.Advance(60000);

        // Board requests need one too, and a refusal is small
        std::vector<uint8_t> Packet, Reply;
        uint32_t Nonce = 0;
        uint8_t Reason = 0;
        BOARDS Boards;
        EncodeBoardRequest(Packet, TicketA, 5, 1); // run out by now
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        CHECK(Reply.size() <= Packet.size() && DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == Reason_Ticket && Boards.Boards.empty());
        EncodeBoardRequest(Packet, Server.Server.MakeTicket(Addr(HomeA)), 6, 1);
        Server.Server.HandleScorePacket(Addr(HomeB), Packet.data(), Packet.size(), Reply); // from the wrong address
        CHECK(DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == Reason_Ticket);
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        CHECK(DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == Reason_None && Nonce == 6 && Boards.Boards.size() == 10);
        CHECK(Boards.Game == 1 && Boards.Version == 1 && RowsText(Boards.Boards[0]) == "Ana 10, Ben 7" && Boards.Boards[1].Rows.empty() && Boards.Boards[9].Board == 10);
        // A game this build does not know has no boards
        EncodeBoardRequest(Packet, Server.Server.MakeTicket(Addr(HomeA)), 7, 2);
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        CHECK(DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == Reason_None && Boards.Game == 2 && Boards.Boards.empty());

        // Half a ticket request gets no answer; another leaderboard version is told so
        EncodeTicketRequest(Packet);
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), 20, Reply);
        CHECK(Reply.empty());
        Packet[4] = ScoreVersion + 1;
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        CHECK(Reply.size() > 5 && Reply[4] == ScoreVersion && Reply[5] == Reason_Version);

        // A fresh pair of tickets for the restart
        Server.Advance(5000);
        CHECK(Server.Ticket(Addr(HomeA), TicketA) && Server.Ticket(Addr(HomeB), TicketB));
        REPORT Half = MakeReport(3);
        CHECK(Server.ReportWith(Addr(HomeA), TicketA, Half, 0).Status == Answer_Waiting);
    }
    {
        // The server restarts. Results waiting for agreement were in memory
        // only, but the same tickets still verify, so the apps' re-sends
        // complete the result.
        TEST_SERVER Server(Dir);
        Server.Advance(600000 + 1000 + 5000 + 30000);
        REPORT Half = MakeReport(3);
        Half.Score[0] = 12;
        REPORT_ANSWER Answer = Server.ReportWith(Addr(HomeB), TicketB, Half, 1);
        CHECK(Answer.Status == Answer_Waiting && Answer.Have == 1);
        Answer = Server.ReportWith(Addr(HomeA), TicketA, Half, 0);
        CHECK(Answer.Status == Answer_Waiting && Answer.Have == 2);
        Server.Flush();
        Answer = Server.ReportWith(Addr(HomeA), TicketA, Half, 0);
        CHECK(Answer.Status == Answer_Saved && RowsText(Answer.Board) == "Ana 12, Ben 7");
        // What was stored before the restart is still stored once
        CHECK(Server.ReportWith(Addr(HomeA), TicketA, MakeReport(1), 0).Status == Answer_Saved);
        Server.Flush();
        CHECK(CountLines(Server.Journal(), "R ") == 2);
    }
    {
        // Another data folder has another key: the old tickets are worthless there
        TEST_SERVER Other;
        Other.Advance(600000 + 1000 + 5000 + 30000);
        CHECK(Other.ReportWith(Addr(HomeA), TicketA, MakeReport(9), 0).Reason == Reason_Ticket);
    }
    RemoveDir(Dir);
}

static void TestScoreRules()
{
    printf("Possible scores, human and connected ports, names, unknown boards\n");
    TEST_SERVER Server;
    REPORT_ANSWER Answer;

    // Above the cap, off the step, round too short: refused at once, nothing kept
    REPORT Over = MakeReport(1);
    Over.Score[1] = 100; // Gutsy Golbat's cap is 99
    Answer = Server.Report(Addr(HomeA), Over, 0);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_BadScore);
    REPORT Step = MakeReport(2);
    Step.Board = 7;
    Step.Score[0] = 3400;
    Step.Score[1] = 3450; // Eager Eevee counts in hundreds
    CHECK(Server.Report(Addr(HomeA), Step, 0).Reason == Reason_BadScore);
    REPORT Short = MakeReport(3);
    Short.RoundTicks = 45 * 60 - 1;
    CHECK(Server.Report(Addr(HomeA), Short, 0).Reason == Reason_ShortRound);
    Short.Board = 8; // Magikarp's Splash allows 20 seconds
    Short.RoundTicks = 20 * 60;
    CHECK(Server.Report(Addr(HomeA), Short, 0).Status == Answer_Waiting);
    Short.ScoreTick++;
    Short.RoundTicks = 20 * 60 - 1;
    CHECK(Server.Report(Addr(HomeA), Short, 0).Reason == Reason_ShortRound);
    CHECK(Server.Server.PendingCount() == 1);
    // Barrier Ball can be over quickly: 20 seconds count, 5 do not
    TEST_SERVER QuickServer;
    REPORT Quick = MakeReport(30);
    Quick.Board = 4;
    Quick.Score[0] = 5;
    Quick.Score[1] = 1;
    Quick.RoundTicks = 5 * 60;
    CHECK(QuickServer.Report(Addr(HomeA), Quick, 0).Reason == Reason_ShortRound);
    Quick.RoundTicks = 20 * 60;
    CHECK(QuickServer.Play(Quick).Status == Answer_Saved && RowsText(QuickServer.Board(4)) == "Ana 5, Ben 1");
    // At the cap exactly is fine
    REPORT AtCap = MakeReport(4);
    AtCap.Score[0] = 99;
    AtCap.Score[1] = 0;
    CHECK(Server.Play(AtCap).Status == Answer_Saved && RowsText(Server.Board(1)) == "Ana 99, Ben 0");

    // Only ports that are human AND connected get an entry. Port 3 is a
    // computer player with a huge score, port 4 is marked human by the game
    // but nobody is connected on it.
    REPORT Cpu = MakeReport(5);
    Cpu.Board = 2;
    Cpu.HumanMask = 0xB;
    Cpu.Name[2] = "CPU";
    Cpu.Score[2] = 5000;
    Cpu.Name[3] = "Zed";
    Cpu.Score[3] = 5000;
    CHECK(Server.Play(Cpu).Status == Answer_Saved && RowsText(Server.Board(2)) == "Ana 10, Ben 7");
    // A connected player whose slot the game plays itself reports too, and gets no entry
    REPORT Auto = MakeReport(6);
    Auto.Board = 3;
    Auto.ConnectedMask = 7;
    Auto.HumanMask = 3;
    Auto.Name[2] = "Cyd";
    Auto.Score[2] = 98;
    Server.Report(Addr(HomeA), Auto, 0);
    CHECK(Server.Report(Addr(HomeB), Auto, 1).Have == 2);
    Server.Report(Addr(HomeC), Auto, 2);
    Server.Flush();
    CHECK(Server.Report(Addr(HomeC), Auto, 2).Status == Answer_Saved && RowsText(Server.Board(3)) == "Ana 10, Ben 7");
    CHECK(Server.Journal().find(" p2=Ben:7:") != std::string::npos && Server.Journal().find(" s3=") != std::string::npos && Server.Journal().find("Cyd") == std::string::npos);

    // A restricted nickname gets no entry and is not written down; the others still count
    CHECK(NetplayNameFilter::Check("CPU") == NetplayNameFilter::Name_Cpu && !NameAllowed("CPU") && NameAllowed("Cpu") && NameAllowed("CPU2"));
    REPORT Named = MakeReport(7);
    Named.Board = 4;
    Named.Name[1] = "CPU";
    Named.Score[1] = 50;
    Answer = Server.Play(Named);
    CHECK(Answer.Status == Answer_Saved && RowsText(Answer.Board) == "Ana 10");
    CHECK(Server.Journal().find(" board=4 ") != std::string::npos && Server.Journal().find("p2=-:50:") != std::string::npos && Server.Journal().find("CPU") == std::string::npos);

    // Fields with characters or values that are not allowed never reach the file
    struct BAD
    {
        const char * What;
        REPORT Report;
        int Port;
    };
    std::vector<BAD> Bads;
    BAD Bad = {"name with a space", MakeReport(8), 0};
    Bad.Report.Name[1] = "Be n";
    Bads.push_back(Bad);
    Bad = {"name with a line end", MakeReport(8), 0};
    Bad.Report.Name[0] = "Ana\nR";
    Bads.push_back(Bad);
    Bad = {"short name", MakeReport(8), 0};
    Bad.Report.Name[1] = "Al";
    Bads.push_back(Bad);
    Bad = {"no name for a connected port", MakeReport(8), 0};
    Bad.Report.Name[1] = "";
    Bads.push_back(Bad);
    Bad = {"odd name on an empty port", MakeReport(8), 0};
    Bad.Report.Name[3] = "a=b";
    Bads.push_back(Bad);
    Bad = {"rom id with a space", MakeReport(8), 0};
    Bad.Report.Rom = "MGM 64";
    Bads.push_back(Bad);
    Bad = {"sender's port not connected", MakeReport(8), 2};
    Bads.push_back(Bad);
    Bad = {"port number out of range", MakeReport(8), 4};
    Bads.push_back(Bad);
    Bad = {"five ports", MakeReport(8), 0};
    Bad.Report.ConnectedMask = 0x13;
    Bads.push_back(Bad);
    Bad = {"game 0", MakeReport(8), 0};
    Bad.Report.Game = 0;
    Bads.push_back(Bad);
    Bad = {"board 0", MakeReport(8), 0};
    Bad.Report.Board = 0;
    Bads.push_back(Bad);
    for (size_t i = 0; i < Bads.size(); i++)
    {
        Answer = Server.Report(Addr(HomeA), Bads[i].Report, Bads[i].Port);
        if (Answer.Status != Answer_Refused || Answer.Reason != Reason_BadField)
        {
            printf("  FAILED: %s was not refused\n", Bads[i].What);
            g_Failures++;
        }
    }
    CHECK(Server.Server.PendingCount() == 1);

    // A minigame or game this build does not know yet: stored, not ranked,
    // and no limits to hold it to
    size_t Lines = CountLines(Server.Journal(), "R ");
    REPORT NewBoard = MakeReport(9);
    NewBoard.Board = 11;
    NewBoard.Score[0] = 123456;
    NewBoard.RoundTicks = 5;
    Answer = Server.Play(NewBoard);
    CHECK(Answer.Status == Answer_Saved && Answer.Board.Board == 11 && Answer.Board.Rows.empty());
    REPORT NewGame = MakeReport(10);
    NewGame.Game = 2;
    CHECK(Server.Play(NewGame).Status == Answer_Saved);
    // A newer rules version of a known board: the same
    REPORT NewRules = MakeReport(11);
    NewRules.Rules = 2;
    NewRules.Score[0] = 98;
    CHECK(Server.Play(NewRules).Status == Answer_Saved);
    CHECK(CountLines(Server.Journal(), "R ") == Lines + 3 && Server.Journal().find(" board=11 ") != std::string::npos);
    CHECK(RowsText(Server.Board(1)) == "Ana 99, Ben 0" && Server.Server.Boards(1).Boards.size() == 10 && Server.Server.Boards(2).Boards.empty());
    uint64_t Version = Server.Server.Boards(1).Version;
    // The board version is the seq of the last result that changed a top 3
    REPORT Low = MakeReport(12);
    Low.Name[0] = "Cyd";
    Low.Name[1] = "Dee";
    Low.Score[0] = 5;
    Low.Score[1] = 4;
    CHECK(Server.Play(Low).Status == Answer_Saved && Server.Server.Boards(1).Version > Version);
    Version = Server.Server.Boards(1).Version;
    REPORT Lower = MakeReport(13);
    Lower.Name[0] = "Eli";
    Lower.Name[1] = "Flo";
    Lower.Score[0] = 2;
    Lower.Score[1] = 1;
    CHECK(Server.Play(Lower).Status == Answer_Saved && Server.Server.Boards(1).Version == Version);
    CHECK(RowsText(Server.Board(1)) == "Ana 99, Cyd 5, Dee 4");

    // Same score in the same match: the tie key decides, and decides the same after a restart
    REPORT Tie = MakeReport(14);
    Tie.Board = 5;
    Tie.Score[0] = Tie.Score[1] = 58;
    CHECK(Server.Play(Tie).Status == Answer_Saved);
    bool AnaFirst = TieKey(Tie.MatchId, Tie.ScoreTick, 0) < TieKey(Tie.MatchId, Tie.ScoreTick, 1);
    std::string Expect = AnaFirst ? "Ana 58, Ben 58" : "Ben 58, Ana 58";
    CHECK(RowsText(Server.Board(5)) == Expect);
    BOARDS Before = Server.Server.Boards(1);
    Server.Server.Close();
    TEST_SERVER Again(Server.Dir);
    BOARDS After = Again.Server.Boards(1);
    CHECK(RowsText(Again.Board(5)) == Expect && After.Version == Before.Version && After.Boards.size() == Before.Boards.size());
    for (size_t i = 0; i < After.Boards.size() && i < Before.Boards.size(); i++)
    {
        CHECK(RowsText(After.Boards[i]) == RowsText(Before.Boards[i]));
    }
    // And what was stored before the restart can't be stored twice after it
    CHECK(Again.Report(Addr(HomeA), Tie, 0).Status == Answer_Saved);
    Again.Flush();
    CHECK(Again.Journal() == Server.Journal());
}

static void TestLimits()
{
    printf("Limits per address, and a leaderboard that is switched off\n");
    {
        TEST_SERVER Server;
        TICKET Ticket;
        uint8_t Reason = 0;
        // 30 tickets a minute
        for (int i = 0; i < 30; i++)
        {
            CHECK(Server.Ticket(Addr(HomeA), Ticket));
        }
        CHECK(!Server.Ticket(Addr(HomeA), Ticket, &Reason) && Reason == Reason_Busy);
        CHECK(Server.Ticket(Addr(HomeB), Ticket)); // another address is not affected
        // Past the limit the server goes quiet instead of answering a flood
        std::vector<uint8_t> Packet, Reply;
        EncodeTicketRequest(Packet);
        for (int i = 0; i < 10; i++)
        {
            Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        }
        CHECK(Reply.empty());
        Server.Poll();
        CHECK(Server.Logged("too many ticket requests"));
        Server.Advance(61000);
        CHECK(Server.Ticket(Addr(HomeA), Ticket));

        // 60 reports a minute
        REPORT Result = MakeReport(1);
        for (int i = 0; i < 60; i++)
        {
            CHECK(Server.Report(Addr(HomeA), Result, 0).Status == Answer_Waiting);
        }
        REPORT_ANSWER Answer = Server.Report(Addr(HomeA), Result, 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Busy);
        // Reports with a bad ticket (a forged sender) don't use up the real player's limit
        for (int i = 0; i < 100; i++)
        {
            CHECK(Server.ReportWith(Addr(HomeC), TICKET(), Result, 0).Reason == Reason_Ticket);
        }
        CHECK(Server.Report(Addr(HomeC), MakeReport(2), 0).Status == Answer_Waiting);
        Server.Advance(61000);
        CHECK(Server.Report(Addr(HomeA), Result, 0).Status == Answer_Waiting);

        // 16 results waiting per address
        for (int i = 0; i < 15; i++) // match 1 is waiting already
        {
            CHECK(Server.Report(Addr(HomeA), MakeReport((uint8_t)(0x40 + i)), 0).Status == Answer_Waiting);
        }
        Answer = Server.Report(Addr(HomeA), MakeReport(0x60), 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Busy);
        // Joining a result someone else started is not held back by that
        CHECK(Server.Report(Addr(HomeA), MakeReport(2), 1).Status == Answer_Waiting);
        Server.Flush();
        // 60 board requests a minute
        TICKET Fresh = Server.Server.MakeTicket(Addr(HomeD));
        EncodeBoardRequest(Packet, Fresh, 1, 1);
        uint32_t Nonce = 0;
        BOARDS Boards;
        for (int i = 0; i < 61; i++)
        {
            Server.Server.HandleScorePacket(Addr(HomeD), Packet.data(), Packet.size(), Reply);
            CHECK(DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == (i < 60 ? Reason_None : Reason_Busy));
        }
    }
    {
        // 2,048 results waiting in all
        TEST_SERVER Server;
        for (uint32_t i = 0; i < 2048; i++)
        {
            REPORT Result = MakeReport(1, 1000 + i);
            Server.Advance(10);
            CHECK(Server.Report(Addr(0x0C000000 + i / 16), Result, 0).Status == Answer_Waiting);
        }
        CHECK(Server.Server.PendingCount() == 2048);
        REPORT_ANSWER Answer = Server.Report(Addr(HomeA), MakeReport(2), 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Busy);
        Server.Advance(1300000); // all discarded and forgotten
        Server.Poll();
        Server.Advance(1300000);
        Server.Poll();
        CHECK(Server.Server.PendingCount() == 0);
        CHECK(Server.Report(Addr(HomeA), MakeReport(2), 0).Status == Answer_Waiting);
    }
    {
        // 120 stored results an hour per address
        TEST_SERVER Server;
        REPORT_ANSWER Answer;
        auto Start = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < 120; i++)
        {
            REPORT Result = MakeReport(3, 1000 + i);
            Server.Advance(2100); // slow enough for the reports-per-minute limit
            Server.Report(Addr(HomeA), Result, 0);
            Server.Report(Addr(i % 2 == 0 ? HomeB : HomeC), Result, 1);
            Server.Flush();
        }
        CHECK(CountLines(Server.Journal(), "R ") == 120);
        printf("  120 results agreed, written and flushed to disk: %.1f ms each on this machine\n",
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count() / 120);
        REPORT More = MakeReport(3, 5000);
        Server.Advance(2100);
        Server.Report(Addr(HomeA), More, 0);
        Answer = Server.Report(Addr(HomeD), More, 1);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_TooMany);
        Server.Flush();
        CHECK(CountLines(Server.Journal(), "R ") == 120 && Server.Logged("stored results this hour"));
        // Other homes carry on, and so does this one an hour later
        REPORT Others = MakeReport(4);
        CHECK(Server.Play(Others, HomeB, HomeD).Status == Answer_Saved);
        Server.Advance(3600000);
        REPORT Later = MakeReport(3, 6000);
        CHECK(Server.Play(Later, HomeA, HomeD).Status == Answer_Saved);
    }
    {
        // Damaged journal: boards are still shown, reports hear "unavailable"
        TEST_SERVER Server;
        CHECK(Server.Play(MakeReport(1)).Status == Answer_Saved);
        REPORT Second = MakeReport(2);
        Second.Score[0] = 20;
        CHECK(Server.Play(Second).Status == Answer_Saved);
        Server.Server.Close();
        std::string Text = Server.Journal();
        size_t At = Text.find("p1=Ana:10:");
        Text.replace(At, 10, "p1=Ana:11:");
        WriteFile(Server.Dir + "/scores.journal", Text);
        TEST_SERVER Damaged(Server.Dir);
        Damaged.Poll();
        CHECK(Damaged.Logged("LEADERBOARD READ-ONLY") && Damaged.Logged("line 2"));
        CHECK(RowsText(Damaged.Board(1)) == "Ana 20, Ben 7");
        REPORT_ANSWER Answer = Damaged.Report(Addr(HomeA), MakeReport(3), 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Unavailable);
        CHECK(Damaged.Report(Addr(HomeA), Second, 0).Status == Answer_Saved); // what is stored is still acknowledged
        Damaged.Server.Close();
        CHECK(Damaged.Journal() == Text);
    }
    {
        // Journal missing with backups present: off. Tickets are still
        // given so the app hears why; boards and reports are unavailable.
        std::string Dir = TempDir();
        mkdir((Dir + "/backups").c_str(), 0700);
        WriteFile(Dir + "/backups/scores-20261221.journal.gz", "x");
        TEST_SERVER Server(Dir);
        Server.Poll();
        CHECK(Server.Logged("LEADERBOARD OFF") && Server.Logged("backups"));
        TICKET Ticket;
        CHECK(Server.Ticket(Addr(HomeA), Ticket));
        REPORT_ANSWER Answer = Server.ReportWith(Addr(HomeA), Ticket, MakeReport(1), 0);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Unavailable);
        std::vector<uint8_t> Packet, Reply;
        EncodeBoardRequest(Packet, Ticket, 1, 1);
        Server.Server.HandleScorePacket(Addr(HomeA), Packet.data(), Packet.size(), Reply);
        uint32_t Nonce = 0;
        uint8_t Reason = 0;
        BOARDS Boards;
        CHECK(DecodeBoards(Reply.data(), Reply.size(), Nonce, Reason, Boards) && Reason == Reason_Unavailable);
        CHECK(!FileExists(Dir + "/scores.journal"));
        Server.Server.Close();
        RemoveDir(Dir);
    }
    {
        // Disk nearly full: the agreed result is refused, nothing is written, later ones work again
        TEST_SERVER Server;
        Server.Server.Store().SetMinFreeBytes(UINT64_MAX);
        REPORT Result = MakeReport(1);
        REPORT_ANSWER Answer = Server.Play(Result);
        CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Unavailable);
        CHECK(Server.Sent.empty() && CountLines(Server.Journal(), "R ") == 0 && Server.Logged("LEADERBOARD NOT SAVING"));
        Server.Server.Store().SetMinFreeBytes(500ull * 1024 * 1024);
        CHECK(Server.Play(MakeReport(2)).Status == Answer_Saved);
    }
}

// ---------------------------------------------------------------------------
// The app-side client against a scripted server
// ---------------------------------------------------------------------------

// Stands in for the server on a loopback port: records what arrives and
// answers what the test tells it to
struct SCRIPT_SERVER
{
    CUdpSocket Socket;
    NetAddress Address, Client;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> Got; // time, packet

    SCRIPT_SERVER()
    {
        Socket.Open(0);
        Address.Ip = 0x7F000001;
        Address.Port = Socket.LocalPort();
    }
    void Receive(uint64_t Now)
    {
        uint8_t Buffer[1500];
        int Size;
        while ((Size = Socket.RecvFrom(Client, Buffer, sizeof(Buffer))) >= 0)
        {
            Got.push_back(std::make_pair(Now, std::vector<uint8_t>(Buffer, Buffer + Size)));
        }
    }
    void Send(const std::vector<uint8_t> & Packet)
    {
        Socket.SendTo(Client, Packet.data(), Packet.size());
    }
    size_t Count(uint8_t Sub) const
    {
        size_t Count = 0;
        for (size_t i = 0; i < Got.size(); i++)
        {
            Count += PacketSubType(Got[i].second.data(), Got[i].second.size()) == Sub ? 1 : 0;
        }
        return Count;
    }
    std::vector<uint64_t> Times(uint8_t Sub) const
    {
        std::vector<uint64_t> Times;
        for (size_t i = 0; i < Got.size(); i++)
        {
            if (PacketSubType(Got[i].second.data(), Got[i].second.size()) == Sub)
            {
                Times.push_back(Got[i].first);
            }
        }
        return Times;
    }
};

// One step of made-up time: the client polls, the packets cross the loopback, the server reads
static void Step(CScoreClient & Client, SCRIPT_SERVER & Server, uint64_t Now)
{
    Client.PollAt(Now);
    for (int i = 0; i < 3; i++)
    {
        std::this_thread::sleep_for(std::chrono::microseconds(300));
        Server.Receive(Now);
    }
}

static void Deliver(CScoreClient & Client, uint64_t Now)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Client.PollAt(Now);
}

static void TestClientSchedule()
{
    printf("Client: re-send schedule, ticket renewal, giving up\n");
    CHECK(CScoreClient::ResendDelayMs(1) == 1000 && CScoreClient::ResendDelayMs(2) == 2000 && CScoreClient::ResendDelayMs(3) == 4000 &&
          CScoreClient::ResendDelayMs(4) == 8000 && CScoreClient::ResendDelayMs(5) == 10000 && CScoreClient::ResendDelayMs(50) == 10000);
    std::vector<uint8_t> Packet;
    TICKET Ticket;
    Ticket.Time = 1;
    {
        SCRIPT_SERVER Server;
        CScoreClient Client;
        CHECK(Client.ReportStatus(1).State == CScoreClient::Report_Unknown);
        // Not open: nothing can be sent
        uint32_t Dead = Client.Submit(MakeReport(1));
        CHECK(Client.ReportStatus(Dead).State == CScoreClient::Report_GaveUp);
        CHECK(Client.Open(Server.Address) && Client.IsOpen());
        uint64_t Now = 5000000; // any start
        uint32_t Handle = Client.Submit(MakeReport(1));
        CHECK(Handle != 0 && Handle != Dead && Client.ReportStatus(Handle).State == CScoreClient::Report_Sending && Client.ActiveReports() == 1);
        // First a ticket is asked for, on the same schedule, and no report goes out without one
        for (uint64_t t = 0; t <= 16000; t += 100)
        {
            Step(Client, Server, Now + t);
        }
        std::vector<uint64_t> Asked = Server.Times(Sub_TicketRequest);
        CHECK(Asked.size() == 5 && Server.Count(Sub_Report) == 0);
        if (Asked.size() == 5)
        {
            CHECK(Asked[0] == Now && Asked[1] == Now + 1000 && Asked[2] == Now + 3000 && Asked[3] == Now + 7000 && Asked[4] == Now + 15000);
        }
        // The ticket arrives: the report goes out at once, then after 1, 2, 4, 8 s, then every 10 s
        Now += 16000;
        Server.Got.clear();
        EncodeTicket(Packet, Reason_None, Ticket);
        Server.Send(Packet);
        Deliver(Client, Now);
        for (uint64_t t = 0; t <= 46000; t += 100)
        {
            Step(Client, Server, Now + t);
        }
        std::vector<uint64_t> Sent = Server.Times(Sub_Report);
        CHECK(Sent.size() == 8 && Server.Count(Sub_TicketRequest) == 0);
        if (Sent.size() == 8)
        {
            static const uint64_t Expect[8] = {0, 1000, 3000, 7000, 15000, 25000, 35000, 45000};
            for (int i = 0; i < 8; i++)
            {
                CHECK(Sent[i] == Now + Expect[i]);
            }
            // Each is the whole report with the ticket
            REPORT Got;
            TICKET GotTicket;
            uint32_t Nonce = 0;
            CHECK(DecodeReport(Server.Got.back().second.data(), Server.Got.back().second.size(), GotTicket, Nonce, Got));
            CHECK(GotTicket.Time == 1 && Got.Name[0] == "Ana" && Got.Score[0] == 10);
        }
        // "Waiting 1 of 2" changes the status, not the schedule
        REPORT Got;
        TICKET GotTicket;
        REPORT_ANSWER Answer;
        DecodeReport(Server.Got.back().second.data(), Server.Got.back().second.size(), GotTicket, Answer.Nonce, Got);
        Answer.Status = Answer_Waiting;
        Answer.Have = 1;
        Answer.Need = 2;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Now += 46000;
        Deliver(Client, Now);
        CScoreClient::REPORT_STATUS Status = Client.ReportStatus(Handle);
        CHECK(Status.State == CScoreClient::Report_Waiting && Status.Have == 1 && Status.Need == 2);
        // The ticket runs out after its 10 minutes less a minute: a new one is fetched before the next report
        Server.Got.clear();
        for (uint64_t t = 0; t <= 500000; t += 1000)
        {
            Step(Client, Server, Now + t);
        }
        CHECK(Server.Count(Sub_TicketRequest) >= 1);
        std::vector<uint64_t> Renew = Server.Times(Sub_TicketRequest);
        CHECK(!Renew.empty() && Renew[0] >= Now - 46000 + 540000 - 1000 && Renew[0] <= Now - 46000 + 540000 + 1000);
        size_t ReportsBefore = Server.Count(Sub_Report);
        // No ticket: reports stop
        Now += 500000;
        Step(Client, Server, Now + 20000);
        CHECK(Server.Count(Sub_Report) == ReportsBefore);
        // Ten minutes after the first try the client gives up
        Step(Client, Server, Now + 60000);
        CHECK(Client.ReportStatus(Handle).State == CScoreClient::Report_GaveUp && Client.ActiveReports() == 0);
        Server.Got.clear();
        Step(Client, Server, Now + 200000);
        CHECK(Server.Got.empty()); // and goes quiet
    }
    {
        // Answers: saved, refused, a ticket the server no longer takes, busy
        SCRIPT_SERVER Server;
        CScoreClient Client;
        Client.Open(Server.Address);
        uint64_t Now = 1000;
        uint32_t First = Client.Submit(MakeReport(1));
        uint32_t Second = Client.Submit(MakeReport(2));
        Step(Client, Server, Now);
        EncodeTicket(Packet, Reason_None, Ticket);
        Server.Send(Packet);
        Deliver(Client, Now);
        Step(Client, Server, Now);
        CHECK(Server.Count(Sub_Report) == 2);
        REPORT Got;
        TICKET GotTicket;
        uint32_t Nonce1 = 0, Nonce2 = 0;
        CHECK(Server.Got.size() == 3);
        DecodeReport(Server.Got[1].second.data(), Server.Got[1].second.size(), GotTicket, Nonce1, Got);
        DecodeReport(Server.Got[2].second.data(), Server.Got[2].second.size(), GotTicket, Nonce2, Got);
        CHECK(Nonce1 != Nonce2);
        // "Ticket no good" (the address changed): a fresh ticket, then the report again right away
        REPORT_ANSWER Answer;
        Answer.Nonce = Nonce1;
        Answer.Status = Answer_Refused;
        Answer.Reason = Reason_Ticket;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Server.Got.clear();
        Deliver(Client, Now + 100);
        Step(Client, Server, Now + 100);
        CHECK(Server.Count(Sub_TicketRequest) == 1 && Server.Count(Sub_Report) == 0);
        CHECK(Client.ReportStatus(First).State == CScoreClient::Report_Sending);
        TICKET Ticket2;
        Ticket2.Time = 2;
        EncodeTicket(Packet, Reason_None, Ticket2);
        Server.Send(Packet);
        Server.Got.clear();
        Deliver(Client, Now + 200);
        Step(Client, Server, Now + 200);
        CHECK(Server.Count(Sub_Report) == 1);
        if (Server.Count(Sub_Report) == 1)
        {
            uint32_t Nonce = 0;
            DecodeReport(Server.Got[0].second.data(), Server.Got[0].second.size(), GotTicket, Nonce, Got);
            CHECK(Nonce == Nonce1 && GotTicket.Time == 2);
        }
        // Busy: keep going on the schedule
        Answer.Reason = Reason_Busy;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Deliver(Client, Now + 300);
        CHECK(Client.ReportStatus(First).State == CScoreClient::Report_Sending);
        // Everyone has reported: one quick extra ask instead of waiting out the schedule
        Answer.Status = Answer_Waiting;
        Answer.Reason = 0;
        Answer.Have = Answer.Need = 2;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Server.Got.clear();
        Deliver(Client, Now + 300);
        Step(Client, Server, Now + 500);
        CHECK(Server.Count(Sub_Report) == 0);
        Step(Client, Server, Now + 600);
        CHECK(Server.Count(Sub_Report) == 1);
        // Saved: done, with the board; nothing more is sent for it
        Answer.Status = Answer_Saved;
        Answer.Game = 1;
        Answer.Version = 9;
        Answer.Board = ServerBoard("Ana", 10, "Ben", 7);
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Deliver(Client, Now + 700);
        CScoreClient::REPORT_STATUS Status = Client.ReportStatus(First);
        CHECK(Status.State == CScoreClient::Report_Saved && RowsText(Status.Board) == "Ana 10, Ben 7");
        // An answer with a nonce nobody is waiting on changes nothing
        Answer.Nonce = Nonce2 + 1000;
        Answer.Status = Answer_Refused;
        Answer.Reason = Reason_Conflict;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Deliver(Client, Now + 800);
        CHECK(Client.ReportStatus(Second).State == CScoreClient::Report_Sending);
        // Refused for good
        Answer.Nonce = Nonce2;
        EncodeReportAnswer(Packet, Answer);
        Server.Send(Packet);
        Deliver(Client, Now + 900);
        Status = Client.ReportStatus(Second);
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Conflict && Client.ActiveReports() == 0);
        Server.Got.clear();
        Step(Client, Server, Now + 100000);
        CHECK(Server.Got.empty());
        // Packets from anywhere but the server are ignored
        uint32_t Third = Client.Submit(MakeReport(3));
        Step(Client, Server, Now + 100100);
        uint32_t Nonce3 = 0;
        CHECK(Server.Got.size() == 1 && DecodeReport(Server.Got[0].second.data(), Server.Got[0].second.size(), GotTicket, Nonce3, Got));
        CUdpSocket Stranger;
        Stranger.Open(0);
        Answer.Nonce = Nonce3;
        EncodeReportAnswer(Packet, Answer);
        Stranger.SendTo(Server.Client, Packet.data(), Packet.size());
        Deliver(Client, Now + 100200);
        CHECK(Client.ReportStatus(Third).State == CScoreClient::Report_Sending);
        // A server of another leaderboard version: everything outstanding ends with that reason
        EncodeTicket(Packet, Reason_Version, TICKET());
        Packet[4] = ScoreVersion + 1;
        Server.Send(Packet);
        Deliver(Client, Now + 100300);
        Status = Client.ReportStatus(Third);
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Version);
    }
    {
        // Boards: asked with a ticket, re-sent, given up after a minute; "unavailable" ends it at once
        SCRIPT_SERVER Server;
        CScoreClient Client;
        Client.Open(Server.Address);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Idle && Client.Boards().Game == 0 && Client.BoardsSerial() == 0);
        Client.RequestBoards(1);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Asking);
        uint64_t Now = 777;
        Step(Client, Server, Now);
        EncodeTicket(Packet, Reason_None, Ticket);
        Server.Send(Packet);
        Deliver(Client, Now);
        Server.Got.clear();
        for (uint64_t t = 0; t <= 59900; t += 100)
        {
            Step(Client, Server, Now + t);
        }
        std::vector<uint64_t> Sent = Server.Times(Sub_BoardRequest);
        CHECK(Sent.size() == 9 && Client.BoardsState() == CScoreClient::Boards_Asking);
        if (Sent.size() >= 5)
        {
            CHECK(Sent[0] == Now && Sent[1] == Now + 1000 && Sent[2] == Now + 3000 && Sent[3] == Now + 7000 && Sent[4] == Now + 15000);
        }
        Step(Client, Server, Now + 60000);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Failed && Client.BoardsReason() == Reason_None);
        // Asked again; this time the server says the leaderboard is off
        Client.RequestBoards(1);
        Server.Got.clear();
        Step(Client, Server, Now + 61000);
        uint32_t Nonce = 0;
        uint16_t Game = 0;
        TICKET GotTicket;
        CHECK(Server.Got.size() == 1 && DecodeBoardRequest(Server.Got[0].second.data(), Server.Got[0].second.size(), GotTicket, Nonce, Game) && Game == 1);
        BOARDS None;
        None.Game = 1;
        EncodeBoards(Packet, Nonce, Reason_Unavailable, None);
        Server.Send(Packet);
        Deliver(Client, Now + 61100);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Failed && Client.BoardsReason() == Reason_Unavailable && Client.BoardsSerial() == 0);
        // And once more, answered
        Client.RequestBoards(1);
        Server.Got.clear();
        Step(Client, Server, Now + 62000);
        DecodeBoardRequest(Server.Got[0].second.data(), Server.Got[0].second.size(), GotTicket, Nonce, Game);
        BOARDS Full = FullBoards();
        EncodeBoards(Packet, Nonce + 1, Reason_None, Full); // an answer to some other request
        Server.Send(Packet);
        Deliver(Client, Now + 62100);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Asking);
        EncodeBoards(Packet, Nonce, Reason_None, Full);
        Server.Send(Packet);
        Deliver(Client, Now + 62200);
        CHECK(Client.BoardsState() == CScoreClient::Boards_Ready && Client.BoardsSerial() == 1 && Client.Boards().Boards.size() == 10 && Client.Boards().Version == Full.Version);
        // A copy from another player is taken only when it is newer
        BOARDS Older = Full;
        Older.Version--;
        CHECK(!Client.AdoptBoards(Older) && !Client.AdoptBoards(Full));
        BOARDS Newer = Full;
        Newer.Version++;
        Newer.Boards[0].Rows[0].Name = "Zed";
        CHECK(Client.AdoptBoards(Newer) && Client.BoardsSerial() == 2 && Client.Boards().Boards[0].Rows[0].Name == "Zed");
        // Closing ends what is outstanding
        uint32_t Handle = Client.Submit(MakeReport(1));
        Client.Close();
        CHECK(Client.ReportStatus(Handle).State == CScoreClient::Report_GaveUp && !Client.IsOpen());
        // The newest copy is kept for the panel
        CHECK(Client.Boards().Boards.size() == 10);
    }
    {
        // More reports than are remembered: the oldest finished ones are forgotten
        CScoreClient Client;
        uint32_t First = Client.Submit(MakeReport(1));
        uint32_t Last = 0;
        for (int i = 0; i < CScoreClient::MaxReports; i++)
        {
            Last = Client.Submit(MakeReport(2));
        }
        CHECK(Client.ReportStatus(First).State == CScoreClient::Report_Unknown && Client.ReportStatus(Last).State == CScoreClient::Report_GaveUp);
    }
}

// ---------------------------------------------------------------------------
// End to end: a real connect-code server on a loopback port
// ---------------------------------------------------------------------------

struct LIVE_SERVER
{
    CMatchServer Match;
    CScoreServer Scores;
    NetAddress Address;
    std::vector<std::string> Log;

    LIVE_SERVER(const std::string & Dir, bool PortsAreHomes)
    {
        Scores.SetPortsAreHomesForTest(PortsAreHomes);
        if (!Dir.empty())
        {
            Scores.Open(Dir);
            Match.SetScores(&Scores);
        }
        Match.Open(0);
        Address.Ip = 0x7F000001;
        Address.Port = Match.LocalPort();
    }
    void Poll()
    {
        Match.Poll(0);
        std::vector<std::string> Lines = Match.TakeLog();
        Log.insert(Log.end(), Lines.begin(), Lines.end());
    }
    bool Logged(const std::string & Part) const
    {
        for (size_t i = 0; i < Log.size(); i++)
        {
            if (Log[i].find(Part) != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }
};

// Runs server and clients on the real clock until Done says so (or 5 seconds pass)
template <typename DONE>
static bool RunUntil(LIVE_SERVER & Server, std::vector<CScoreClient *> Clients, DONE Done)
{
    for (int i = 0; i < 5000; i++)
    {
        Server.Poll();
        for (size_t c = 0; c < Clients.size(); c++)
        {
            Clients[c]->Poll();
        }
        if (Done())
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

static const BOARD * FindBoardIn(const BOARDS & Boards, uint16_t Id)
{
    for (size_t i = 0; i < Boards.Boards.size(); i++)
    {
        if (Boards.Boards[i].Board == Id)
        {
            return &Boards.Boards[i];
        }
    }
    return nullptr;
}

// The app's service: the same client, polled from its own thread
static void TestService()
{
    printf("Service: two players' services report through their own threads\n");
    std::string Dir = TempDir();
    LIVE_SERVER Server(Dir, true);
    CNetplayScoreService Ana, Ben;
    CHECK(!Ana.Running() && Ana.Submit(MakeReport(0x11)) == 0);
    CHECK(Ana.Start(Server.Address) && Ben.Start(Server.Address));
    CHECK(Ana.Start(Server.Address)); // again: nothing changes
    uint32_t SerialBefore = Ana.BoardsSerial();
    Ana.RequestBoards(1);
    Ben.RequestBoards(1);
    NetplayScores::BOARDS Boards;
    uint32_t Serial = 0;
    bool Got = false;
    for (int i = 0; i < 5000 && !Got; i++)
    {
        Server.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Got = Ana.Boards(Boards, Serial) && Ben.BoardsSerial() != 0;
    }
    CHECK(Got && Serial != SerialBefore && Boards.Game == 1 && Boards.Boards.size() == 10);

    REPORT Result = MakeReport(0x6B);
    Result.Board = 7;
    Result.ConnectedMask = Result.HumanMask = 0x3;
    Result.Score[0] = 3400;
    Result.Score[1] = 1200;
    REPORT Mine = Result;
    Mine.OwnPort = 0;
    CHECK(Ana.Submit(Mine) != 0);
    Mine.OwnPort = 1;
    CHECK(Ben.Submit(Mine) != 0);
    bool Saved = false;
    std::vector<std::string> Lines;
    for (int i = 0; i < 5000 && !Saved; i++)
    {
        Server.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::vector<std::string> More = Ana.TakeLog();
        Lines.insert(Lines.end(), More.begin(), More.end());
        for (size_t n = 0; n < More.size(); n++)
        {
            Saved = Saved || More[n].find("saved by the leaderboard") != std::string::npos;
        }
    }
    CHECK(Saved);
    // The saved board came back with the answer: the copy now holds the row
    for (int i = 0; i < 200; i++)
    {
        Server.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(Ana.Boards(Boards, Serial));
    const BOARD * Eevee = FindBoardIn(Boards, 7);
    CHECK(Eevee != nullptr && !Eevee->Rows.empty() && Eevee->Rows[0].Score == 3400);
    Ana.Stop();
    Ben.Stop();
    CHECK(!Ana.Running() && Ana.Submit(Mine) == 0);
}

static void TestEndToEnd()
{
    printf("End to end: three clients, a real server on a loopback port, a restart\n");
    std::string Dir = TempDir();
    REPORT Result = MakeReport(0x5A);
    Result.Board = 9;
    Result.ConnectedMask = Result.HumanMask = 0x7;
    Result.Name[2] = "Cyd";
    Result.Score[0] = 5220;
    Result.Score[1] = 300;
    Result.Score[2] = 5220;
    {
        LIVE_SERVER Server(Dir, true);
        CScoreClient Ana, Ben, Cy;
        CHECK(Ana.Open(Server.Address) && Ben.Open(Server.Address) && Cy.Open(Server.Address));
        std::vector<CScoreClient *> All;
        All.push_back(&Ana);
        All.push_back(&Ben);
        All.push_back(&Cy);

        // Lobby opens: everyone fetches the (empty) boards
        Ana.RequestBoards(1);
        Ben.RequestBoards(1);
        Cy.RequestBoards(1);
        CHECK(RunUntil(Server, All, [&] { return Ana.BoardsState() == CScoreClient::Boards_Ready && Ben.BoardsState() == CScoreClient::Boards_Ready && Cy.BoardsState() == CScoreClient::Boards_Ready; }));
        CHECK(Ana.Boards().Game == 1 && Ana.Boards().Boards.size() == 10 && Ana.Boards().Version == 0);
        CHECK(FindBoardIn(Ana.Boards(), 9) != nullptr && FindBoardIn(Ana.Boards(), 9)->Rows.empty());

        // A round ends. Two of three report: waiting, nothing stored.
        REPORT Mine = Result;
        Mine.OwnPort = 0;
        uint32_t HandleAna = Ana.Submit(Mine);
        Mine.OwnPort = 1;
        uint32_t HandleBen = Ben.Submit(Mine);
        CHECK(RunUntil(Server, All, [&] { return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Waiting && Ben.ReportStatus(HandleBen).Have == 2; }));
        CHECK(Ben.ReportStatus(HandleBen).Need == 3 && Server.Scores.Store().Results().empty());
        // The third report arrives: all three hear "saved" without waiting for their next re-send
        Mine.OwnPort = 2;
        uint32_t HandleCy = Cy.Submit(Mine);
        auto Start = std::chrono::steady_clock::now();
        CHECK(RunUntil(Server, All, [&] {
            return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Saved && Ben.ReportStatus(HandleBen).State == CScoreClient::Report_Saved &&
                   Cy.ReportStatus(HandleCy).State == CScoreClient::Report_Saved;
        }));
        long long TookMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
        printf("  all three clients heard \"saved\" %lld ms after the last report\n", TookMs);
        CHECK(TookMs < 900); // pushed by the server, not picked up by a re-send a second later
        bool AnaFirst = TieKey(Result.MatchId, Result.ScoreTick, 0) < TieKey(Result.MatchId, Result.ScoreTick, 2);
        std::string Expect = AnaFirst ? "Ana 5220, Cyd 5220, Ben 300" : "Cyd 5220, Ana 5220, Ben 300";
        CHECK(RowsText(Cy.ReportStatus(HandleCy).Board) == Expect);
        // Each client's copy of the boards now has the new rows, without asking again
        CHECK(FindBoardIn(Ben.Boards(), 9) != nullptr && RowsText(*FindBoardIn(Ben.Boards(), 9)) == Expect && Ben.Boards().Version == 1 && Ben.BoardsSerial() == 2);
        // The app's own instant merge gives the same order the server did
        BOARD Local;
        Local.Board = 9;
        for (uint8_t Port = 0; Port < 3; Port++)
        {
            MergeLocal(Local, Result.Name[Port], Result.Score[Port], TieKey(Result.MatchId, Result.ScoreTick, Port));
        }
        CHECK(RowsText(Local) == Expect);
        CHECK(CountLines(ReadFile(Dir + "/scores.journal"), "R ") == 1 && Server.Logged("changed the top 3 of Sushi-Go-Round"));

        // Matchmaking next to it is untouched: a packet of an old kind still gets its usual answer
        CUdpSocket Player;
        Player.Open(0);
        std::vector<uint8_t> Packet;
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Lookup);
        w.U16(NetplayMatch::Version);
        w.Str("ABCD-1234");
        w.Str(std::string(64, 'f'));
        w.Str("");
        Player.SendTo(Server.Address, Packet.data(), Packet.size());
        uint8_t Buffer[1500];
        NetAddress From;
        int Got = -1;
        for (int i = 0; i < 2000 && Got < 0; i++)
        {
            Server.Poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Got = Player.RecvFrom(From, Buffer, sizeof(Buffer));
        }
        CHECK(Got > 0 && Buffer[0] == NetplayMatch::Pkt_NotFound);

        // The server restarts in the middle of the next result
        Result.ScoreTick = 20000;
        Result.Score[1] = 9000;
        Mine = Result;
        Mine.OwnPort = 0;
        HandleAna = Ana.Submit(Mine);
        CHECK(RunUntil(Server, All, [&] { return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Waiting; }));
        // (the clients keep their sockets, tickets and reports; the server below is a new one on the same port)
        uint16_t Port = Server.Address.Port;
        Server.Scores.Close();
        Server.Match.SetScores(nullptr);
        // A server without a leaderboard ignores the packets, as it always did
        CScoreClient Late;
        Late.Open(Server.Address);
        Late.RequestBoards(1);
        std::vector<CScoreClient *> JustLate(1, &Late);
        for (int i = 0; i < 100; i++)
        {
            Server.Poll();
            Late.Poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(Late.BoardsState() == CScoreClient::Boards_Asking);
        // Back on with the same data folder
        CHECK(Server.Scores.Open(Dir));
        Server.Match.SetScores(&Server.Scores);
        CHECK(Server.Address.Port == Port && RowsText(Server.Scores.Boards(1).Boards[8]) == Expect);
        Mine.OwnPort = 1;
        HandleBen = Ben.Submit(Mine);
        Mine.OwnPort = 2;
        HandleCy = Cy.Submit(Mine);
        // Ana's report was lost with the old server's memory; her client's
        // re-send (with the ticket it already had) completes the result
        CHECK(RunUntil(Server, All, [&] {
            return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Saved && Ben.ReportStatus(HandleBen).State == CScoreClient::Report_Saved &&
                   Cy.ReportStatus(HandleCy).State == CScoreClient::Report_Saved;
        }));
        CHECK(RowsText(Ana.ReportStatus(HandleAna).Board) == "Ben 9000, " + Expect.substr(0, Expect.find(", Ben")));
        // Someone who joins later sees the same boards
        CHECK(RunUntil(Server, JustLate, [&] { return Late.BoardsState() == CScoreClient::Boards_Ready; }));
        CHECK(FindBoardIn(Late.Boards(), 9) != nullptr && RowsText(*FindBoardIn(Late.Boards(), 9)) == RowsText(Ana.ReportStatus(HandleAna).Board) && Late.Boards().Version == 2);
        CHECK(Ana.ActiveReports() == 0 && Ben.ActiveReports() == 0 && Cy.ActiveReports() == 0);
    }
    {
        // The real rule on a real socket: both clients are 127.0.0.1, so their match does not count
        LIVE_SERVER Server(Dir, false);
        CScoreClient Ana, Ben;
        Ana.Open(Server.Address);
        Ben.Open(Server.Address);
        std::vector<CScoreClient *> Both;
        Both.push_back(&Ana);
        Both.push_back(&Ben);
        REPORT Mine = MakeReport(0x5B);
        Mine.OwnPort = 0;
        uint32_t HandleAna = Ana.Submit(Mine);
        Mine.OwnPort = 1;
        uint32_t HandleBen = Ben.Submit(Mine);
        CHECK(RunUntil(Server, Both, [&] { return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Refused && Ben.ReportStatus(HandleBen).State == CScoreClient::Report_Refused; }));
        CHECK(Ana.ReportStatus(HandleAna).Reason == Reason_SameAddress && Ben.ReportStatus(HandleBen).Reason == Reason_SameAddress);
        CHECK(CountLines(ReadFile(Dir + "/scores.journal"), "R ") == 2);
        // A conflict, end to end
        Mine = MakeReport(0x5C);
        Server.Scores.SetPortsAreHomesForTest(true);
        Mine.OwnPort = 0;
        HandleAna = Ana.Submit(Mine);
        CHECK(RunUntil(Server, Both, [&] { return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Waiting; }));
        Mine.OwnPort = 1;
        Mine.Score[1] = 99;
        HandleBen = Ben.Submit(Mine);
        CHECK(RunUntil(Server, Both, [&] { return Ben.ReportStatus(HandleBen).State == CScoreClient::Report_Refused; }));
        CHECK(Ben.ReportStatus(HandleBen).Reason == Reason_Conflict && Server.Logged("CONFLICT"));
        // Ana hears it at her next re-send, a second after her first
        CHECK(RunUntil(Server, Both, [&] { return Ana.ReportStatus(HandleAna).State == CScoreClient::Report_Refused; }));
        CHECK(Ana.ReportStatus(HandleAna).Reason == Reason_Conflict);
        // The log never shows an address
        for (size_t i = 0; i < Server.Log.size(); i++)
        {
            CHECK(Server.Log[i].find("127.0.0.1") == std::string::npos);
        }
    }
    RemoveDir(Dir);
}

int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 2 && strcmp(argv[1], "make-sample") == 0)
    {
        WriteSample(argv[2]);
        printf("Wrote %s\n", argv[2]);
        return 0;
    }
    TestSha();
    TestTable();
    TestRanking();
    TestMergeLocal();
    TestWire();
    TestJournalLines();
    TestJournalStore();
    TestSampleJournal();
    TestModeration();
    TestAgreement();
    TestAddressRule();
    TestTickets();
    TestScoreRules();
    TestLimits();
    TestClientSchedule();
    TestEndToEnd();
    TestService();
    printf(g_Failures == 0 ? "All leaderboard tests passed\n" : "%d leaderboard check(s) FAILED\n", g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
