// Leaderboard soak test (Linux): the real server program, started and
// killed as a separate process, against real app-side clients
// (CScoreClient) over UDP on this PC. Thousands of random results from
// matches of 2, 3 and 4 players go in, and after every phase the boards the
// server sends out, what "--check-scores" prints and the journal file itself
// are compared with a second, independent scorer in this file. That scorer
// is written from the rules, not from the product's code: it has its own
// board table, SHA-256, journal reader and ranking.
//
// Run with run_score_soak_tests.sh next to this file, which also builds the
// programs named in the NETPLAY_SOAK_... variables read by main().
#include "NetplayMatch.h"
#include "NetplayScoreClient.h"
#include "NetplayScoreService.h"
#include "NetplayScoreWire.h"
#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <errno.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <random>
#include <set>
#include <signal.h>
#include <sstream>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace NetplayScores;

static int g_Failures = 0;
static int g_Checks = 0;

#define CHECK(Condition)                                            \
    do                                                              \
    {                                                               \
        g_Checks++;                                                 \
        if (!(Condition))                                           \
        {                                                           \
            printf("  FAILED line %d: %s\n", __LINE__, #Condition); \
            g_Failures++;                                           \
        }                                                           \
    } while (0)

// Set by the runner
static std::string g_ServerBin, g_NextServerBin, g_AsanServerBin, g_Shim, g_OpsDir, g_Root;
static int g_Results = 4000;
static int g_Crashes = 24;
static std::mt19937_64 g_Random(20261225);

static std::string Env(const char * Name, const char * Otherwise = "")
{
    const char * Value = getenv(Name);
    return Value != nullptr && Value[0] != 0 ? Value : Otherwise;
}

static uint32_t Pick(uint32_t Count) // 0 .. Count - 1
{
    return Count == 0 ? 0 : (uint32_t)(g_Random() % Count);
}
static bool Chance(uint32_t Percent)
{
    return Pick(100) < Percent;
}
static double RealMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static void SleepMs(int Ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(Ms));
}

// ---------------------------------------------------------------------------
// Files and commands
// ---------------------------------------------------------------------------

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
static bool Exists(const std::string & Path)
{
    struct stat Info;
    return stat(Path.c_str(), &Info) == 0;
}
// Exit code of a shell command; its output (both kinds) in Out
static int Shell(const std::string & Command, std::string * Out = nullptr)
{
    std::string Text;
    FILE * Pipe = popen((Command + " 2>&1").c_str(), "r");
    if (Pipe == nullptr)
    {
        return -1;
    }
    char Buffer[4096];
    size_t Got;
    while ((Got = fread(Buffer, 1, sizeof(Buffer), Pipe)) > 0)
    {
        Text.append(Buffer, Got);
    }
    int Status = pclose(Pipe);
    if (Out != nullptr)
    {
        *Out = Text;
    }
    return WIFEXITED(Status) ? WEXITSTATUS(Status) : -1;
}
static bool Has(const std::string & Text, const std::string & Part)
{
    return Text.find(Part) != std::string::npos;
}
// A new empty folder under the runner's scratch folder
static std::string NewDir(const std::string & Name)
{
    static int Number = 0;
    std::string Dir = g_Root + "/" + std::to_string(++Number) + "-" + Name;
    mkdir(Dir.c_str(), 0700);
    return Dir;
}
static void CopyDir(const std::string & From, const std::string & To)
{
    CHECK(Shell("cp -a '" + From + "/.' '" + To + "/'") == 0);
}

// ---------------------------------------------------------------------------
// The second scorer. Nothing in here calls the product's code.
// ---------------------------------------------------------------------------
namespace Ref
{
static void Sha256(const std::string & Data, uint8_t Out[32])
{
    // From the published description: the constants are the fractional parts
    // of the square and cube roots of the first primes, worked out here
    static uint32_t K[64], H0[8];
    if (K[0] == 0)
    {
        int Found = 0;
        for (int n = 2; Found < 64; n++)
        {
            bool Prime = true;
            for (int d = 2; d * d <= n; d++)
            {
                Prime = Prime && n % d != 0;
            }
            if (!Prime)
            {
                continue;
            }
            // floor(root * 2^32) by whole-number search, low 32 bits
            unsigned __int128 Lo = 0, Hi = (unsigned __int128)1 << 36;
            unsigned __int128 Target = (unsigned __int128)n << 64;
            while (Found < 8 && Hi - Lo > 1)
            {
                unsigned __int128 Mid = (Lo + Hi) / 2;
                (Mid * Mid <= Target ? Lo : Hi) = Mid;
            }
            if (Found < 8)
            {
                H0[Found] = (uint32_t)Lo;
            }
            Lo = 0;
            Hi = (unsigned __int128)1 << 36;
            Target = (unsigned __int128)n << 96;
            while (Hi - Lo > 1)
            {
                unsigned __int128 Mid = (Lo + Hi) / 2;
                (Mid * Mid * Mid <= Target ? Lo : Hi) = Mid;
            }
            K[Found++] = (uint32_t)Lo;
        }
    }
    std::string Text = Data;
    uint64_t Bits = (uint64_t)Data.size() * 8;
    Text += (char)0x80;
    while (Text.size() % 64 != 56)
    {
        Text += (char)0;
    }
    for (int i = 7; i >= 0; i--)
    {
        Text += (char)(uint8_t)(Bits >> (8 * i));
    }
    uint32_t H[8];
    memcpy(H, H0, sizeof(H));
    auto Turn = [](uint32_t v, int n) { return (v >> n) | (v << (32 - n)); };
    for (size_t At = 0; At < Text.size(); At += 64)
    {
        uint32_t W[64];
        for (int i = 0; i < 64; i++)
        {
            if (i < 16)
            {
                const uint8_t * p = (const uint8_t *)Text.data() + At + i * 4;
                W[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
            }
            else
            {
                uint32_t a = W[i - 15], b = W[i - 2];
                W[i] = W[i - 16] + (Turn(a, 7) ^ Turn(a, 18) ^ (a >> 3)) + W[i - 7] + (Turn(b, 17) ^ Turn(b, 19) ^ (b >> 10));
            }
        }
        uint32_t S[8];
        memcpy(S, H, sizeof(S));
        for (int i = 0; i < 64; i++)
        {
            uint32_t T1 = S[7] + (Turn(S[4], 6) ^ Turn(S[4], 11) ^ Turn(S[4], 25)) + ((S[4] & S[5]) ^ (~S[4] & S[6])) + K[i] + W[i];
            uint32_t T2 = (Turn(S[0], 2) ^ Turn(S[0], 13) ^ Turn(S[0], 22)) + ((S[0] & S[1]) ^ (S[0] & S[2]) ^ (S[1] & S[2]));
            for (int s = 7; s > 0; s--)
            {
                S[s] = S[s - 1];
            }
            S[4] += T1;
            S[0] = T1 + T2;
        }
        for (int i = 0; i < 8; i++)
        {
            H[i] += S[i];
        }
    }
    for (int i = 0; i < 32; i++)
    {
        Out[i] = (uint8_t)(H[i / 4] >> (24 - 8 * (i % 4)));
    }
}
static std::string Hex(const uint8_t * Data, size_t Size)
{
    std::string Text;
    for (size_t i = 0; i < Size; i++)
    {
        Text += "0123456789abcdef"[Data[i] >> 4];
        Text += "0123456789abcdef"[Data[i] & 15];
    }
    return Text;
}

struct LIMITS
{
    int Board;
    const char * Name;
    uint32_t Cap, Step, Seconds;
};
// From the design, typed in again. Board 11 exists only in the made-up
// "next version" of the server that the runner builds.
static const LIMITS g_Limits[] = {
    {1, "Gutsy Golbat", 99, 1, 45},
    {2, "Clear Cut Challenge", 100, 1, 45},
    {3, "Furret's Frolic", 99, 1, 45},
    {4, "Barrier Ball", 99, 1, 10},
    {5, "Egg Emergency", 200, 1, 45},
    {6, "Delibird's Delivery", 30000, 1, 45},
    {7, "Eager Eevee", 20000, 100, 45},
    {8, "Magikarp's Splash", 999, 1, 20},
    {9, "Sushi-Go-Round", 99990, 10, 45},
    {10, "Ekans' Hoop Hurl", 999, 1, 45},
    {11, "Soak Test Board", 500, 1, 30},
};
static const LIMITS * Limits(uint32_t Game, uint32_t Board, int Boards = 10)
{
    return Game == 1 && Board >= 1 && Board <= (uint32_t)Boards ? &g_Limits[Board - 1] : nullptr;
}

struct PLAYER
{
    int Port = 0; // 1..4
    bool Human = false;
    std::string Name;
    uint32_t Score = 0;
    std::string Source;
};
struct RECORD
{
    uint64_t Seq = 0, Time = 0;
    std::string Match; // 64 hex digits
    uint64_t Tick = 0, Game = 0, Board = 0, Rules = 0, Round = 0, Connected = 0, Human = 0, App = 0;
    std::string Rom;
    std::vector<PLAYER> Players;
};
static std::string KeyOf(const RECORD & Record)
{
    return Record.Match + "|" + std::to_string(Record.Tick);
}

// Reads a journal; every line must be whole and carry the right checksum.
// Lines starting with another letter than R are counted and passed over.
static bool ReadJournalText(const std::string & Text, std::vector<RECORD> & Out, std::string & Error, size_t * Others = nullptr)
{
    Out.clear();
    std::istringstream Lines(Text);
    std::string Line;
    if (!std::getline(Lines, Line) || Line != "RN64SCORES 1")
    {
        Error = "first line";
        return false;
    }
    if (Text[Text.size() - 1] != '\n')
    {
        Error = "no final line end";
        return false;
    }
    while (std::getline(Lines, Line))
    {
        uint8_t Hash[32];
        size_t Cut = Line.size() < 11 ? 0 : Line.size() - 11;
        Sha256(Line.substr(0, Cut), Hash);
        if (Line.substr(Cut) != " c=" + Hex(Hash, 4))
        {
            Error = "checksum of: " + Line;
            return false;
        }
        std::istringstream Words(Line.substr(0, Cut));
        std::string Word;
        Words >> Word;
        if (Word != "R")
        {
            if (Others != nullptr)
            {
                (*Others)++;
            }
            continue;
        }
        RECORD Record;
        while (Words >> Word)
        {
            size_t Eq = Word.find('=');
            std::string Name = Word.substr(0, Eq), Value = Word.substr(Eq + 1);
            std::map<std::string, uint64_t *> Numbers = {{"seq", &Record.Seq}, {"t", &Record.Time}, {"tick", &Record.Tick}, {"game", &Record.Game}, {"board", &Record.Board}, {"rules", &Record.Rules}, {"round", &Record.Round}, {"conn", &Record.Connected}, {"human", &Record.Human}, {"app", &Record.App}};
            if (Numbers.count(Name) != 0)
            {
                *Numbers[Name] = strtoull(Value.c_str(), nullptr, 10);
            }
            else if (Name == "match")
            {
                Record.Match = Value;
            }
            else if (Name == "rom")
            {
                Record.Rom = Value;
            }
            else if (Name.size() == 2 && (Name[0] == 'p' || Name[0] == 's'))
            {
                PLAYER Player;
                Player.Port = Name[1] - '0';
                Player.Human = Name[0] == 'p';
                if (Player.Human)
                {
                    size_t a = Value.find(':'), b = Value.rfind(':');
                    Player.Name = Value.substr(0, a);
                    Player.Score = (uint32_t)strtoul(Value.substr(a + 1, b - a - 1).c_str(), nullptr, 10);
                    Value = Value.substr(b + 1);
                }
                Player.Source = Value;
                Record.Players.push_back(Player);
            }
        }
        Out.push_back(Record);
    }
    return true;
}

struct REMOVALS
{
    std::set<uint64_t> Results;
    std::set<std::pair<uint64_t, int>> Entries;
    std::set<std::string> Sources;
};

struct PLACE
{
    std::string Name, Lower;
    uint32_t Score;
    uint64_t Seq, Time;
    std::string Coin; // SHA-256(match id, tick, port), compared as text
};
static bool Better(const PLACE & a, const PLACE & b)
{
    return a.Score != b.Score ? a.Score > b.Score : a.Seq != b.Seq ? a.Seq < b.Seq
                                                                   : a.Coin < b.Coin;
}
static std::string Lower(std::string Name)
{
    for (char & c : Name)
    {
        c = (char)tolower((unsigned char)c);
    }
    return Name;
}

// The whole ranking of one board, from nothing, the slow and simple way
static std::vector<PLACE> Rank(const std::vector<RECORD> & Records, uint32_t Board, const REMOVALS & Removed, int Boards = 10)
{
    const LIMITS * Limit = Limits(1, Board, Boards);
    std::vector<PLACE> All;
    for (const RECORD & Record : Records)
    {
        if (Limit == nullptr || Record.Game != 1 || Record.Board != Board || Record.Rules != 1 || Record.Round < Limit->Seconds * 60 || Removed.Results.count(Record.Seq) != 0)
        {
            continue;
        }
        for (const PLAYER & Player : Record.Players)
        {
            uint64_t Bit = 1ull << (Player.Port - 1);
            if (!Player.Human || (Record.Human & Bit) == 0 || (Record.Connected & Bit) == 0 || Player.Name == "-" || Player.Name == "CPU" ||
                Player.Score > Limit->Cap || Player.Score % Limit->Step != 0 || Removed.Entries.count(std::make_pair(Record.Seq, Player.Port)) != 0 ||
                Removed.Sources.count(Player.Source) != 0)
            {
                continue;
            }
            std::string Bytes;
            for (size_t i = 0; i < Record.Match.size(); i += 2)
            {
                Bytes += (char)strtoul(Record.Match.substr(i, 2).c_str(), nullptr, 16);
            }
            for (int i = 0; i < 4; i++)
            {
                Bytes += (char)(uint8_t)(Record.Tick >> (8 * i));
            }
            Bytes += (char)(Player.Port - 1);
            uint8_t Hash[32];
            Sha256(Bytes, Hash);
            All.push_back({Player.Name, Lower(Player.Name), Player.Score, Record.Seq, Record.Time, Hex(Hash, 8)});
        }
    }
    std::sort(All.begin(), All.end(), Better);
    std::vector<PLACE> Out;
    std::set<std::string> Used;
    for (const PLACE & Place : All)
    {
        if (Used.insert(Place.Lower).second)
        {
            Out.push_back(Place);
            if (Out.size() == 3)
            {
                break;
            }
        }
    }
    return Out;
}

// Seq of the last result that changed any top 3
static uint64_t Version(const std::vector<RECORD> & Records, const REMOVALS & Removed, int Boards = 10)
{
    // A result changed a top 3 exactly when the top 3 of everything up to it
    // differs from the top 3 without it. Searching from the newest back
    // stops at the first one that did.
    std::map<uint64_t, std::vector<RECORD>> ByBoard;
    for (const RECORD & Record : Records)
    {
        if (Limits((uint32_t)Record.Game, (uint32_t)Record.Board, Boards) != nullptr)
        {
            ByBoard[Record.Board].push_back(Record);
        }
    }
    uint64_t Last = 0;
    for (std::pair<const uint64_t, std::vector<RECORD>> & Item : ByBoard)
    {
        std::vector<RECORD> & List = Item.second;
        while (!List.empty() && List.back().Seq > Last)
        {
            uint64_t Seq = List.back().Seq;
            std::vector<PLACE> With = Rank(List, (uint32_t)Item.first, Removed, Boards);
            bool Shows = false;
            for (const PLACE & Place : With)
            {
                Shows = Shows || Place.Seq == Seq;
            }
            if (Shows)
            {
                Last = Seq;
                break;
            }
            List.pop_back();
        }
    }
    return Last;
}
} // namespace Ref

// ---------------------------------------------------------------------------
// The server process
// ---------------------------------------------------------------------------

// Same layout as in NetplayScoreSoakShim.cpp
struct SHIM_CONTROL
{
    volatile int64_t ClockOffsetMs;
    volatile int64_t SyncedSize;
    volatile int32_t FsyncDelayUs;
    volatile int32_t DiskLooksFull;
};

static uint16_t FreePort()
{
    CUdpSocket Socket;
    CHECK(Socket.Open(0));
    return Socket.LocalPort();
}

struct SERVER
{
    std::string Bin, Dir; // Dir empty: started without --data
    bool PortsAreHomes = true;
    NetAddress Address;
    pid_t Pid = 0;
    int Starts = 0;
    std::string LogBase, LogPath;
    SHIM_CONTROL * Control = nullptr;
    int64_t FileLimit = 0; // bytes; 0: none

    SERVER(const std::string & Program, const std::string & DataDir) :
        Bin(Program),
        Dir(DataDir)
    {
        Address.Ip = 0x7F000001;
        Address.Port = FreePort();
        std::string Own = NewDir("server");
        LogBase = Own + "/log";
        std::string Shared = Own + "/control";
        WriteFile(Shared, std::string(sizeof(SHIM_CONTROL), 0));
        int Fd = open(Shared.c_str(), O_RDWR);
        Control = (SHIM_CONTROL *)mmap(nullptr, sizeof(SHIM_CONTROL), PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
        close(Fd);
    }
    ~SERVER()
    {
        Stop(SIGKILL);
        munmap(Control, sizeof(SHIM_CONTROL));
    }
    std::string Log() const
    {
        return ReadFile(LogPath);
    }
    // True once it answers on its port
    bool Start()
    {
        LogPath = LogBase + "-" + std::to_string(++Starts) + ".txt";
        std::string Shared = LogBase.substr(0, LogBase.size() - 3) + "control";
        Pid = fork();
        if (Pid == 0)
        {
            int Out = open(LogPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            dup2(Out, 1);
            dup2(Out, 2);
            for (int Fd = 3; Fd < 1024; Fd++)
            {
                close(Fd);
            }
            setenv("LD_PRELOAD", g_Shim.c_str(), 1);
            setenv("NETPLAY_SOAK_CONTROL", Shared.c_str(), 1);
            // The clock part of the shim has to come before the memory checker's
            setenv("ASAN_OPTIONS", "verify_asan_link_order=0:exitcode=99", 1);
            setenv("UBSAN_OPTIONS", "halt_on_error=1:exitcode=99:print_stacktrace=1", 1);
            if (FileLimit > 0)
            {
                // A write past this size fails half way, like a disk that fills up
                struct rlimit Limit = {(rlim_t)FileLimit, (rlim_t)FileLimit};
                setrlimit(RLIMIT_FSIZE, &Limit);
                signal(SIGXFSZ, SIG_IGN);
            }
            std::string Port = std::to_string(Address.Port);
            std::vector<const char *> Args = {Bin.c_str(), Port.c_str()};
            if (!Dir.empty())
            {
                Args.push_back("--data");
                Args.push_back(Dir.c_str());
            }
            if (PortsAreHomes)
            {
                Args.push_back("--test-ports-as-homes");
            }
            Args.push_back(nullptr);
            execv(Bin.c_str(), (char * const *)Args.data());
            _exit(127);
        }
        double Until = RealMs() + 20000;
        while (RealMs() < Until)
        {
            if (Has(Log(), "\nLeaderboard "))
            {
                return true;
            }
            int Status = 0;
            if (waitpid(Pid, &Status, WNOHANG) == Pid)
            {
                Pid = 0;
                return false;
            }
            SleepMs(2);
        }
        return false;
    }
    // Exit status as waitpid gives it, -1 when it wasn't running
    int Stop(int Signal)
    {
        if (Pid <= 0)
        {
            return -1;
        }
        int Status = 0;
        kill(Pid, Signal);
        waitpid(Pid, &Status, 0);
        Pid = 0;
        return Status;
    }
    bool StopCleanly()
    {
        int Status = Stop(SIGTERM);
        return WIFEXITED(Status) && WEXITSTATUS(Status) == 0;
    }
    bool Alive()
    {
        return Pid > 0 && waitpid(Pid, nullptr, WNOHANG) == 0;
    }
    std::string Journal() const
    {
        return ReadFile(Dir + "/scores.journal");
    }
    bool WaitLog(const std::string & Text, int Ms = 5000) const
    {
        for (double Until = RealMs() + Ms; RealMs() < Until; SleepMs(5))
        {
            if (Has(Log(), Text))
            {
                return true;
            }
        }
        return false;
    }
    long MemoryKb() const
    {
        std::string Status = ReadFile("/proc/" + std::to_string(Pid) + "/status");
        size_t At = Status.find("VmRSS:");
        return At == std::string::npos ? 0 : atol(Status.c_str() + At + 6);
    }
};

// ---------------------------------------------------------------------------
// Players
// ---------------------------------------------------------------------------

// The clients' clock runs this many times faster than the real one, so a
// re-send after 10 seconds comes after half a second
static const int ClientSpeed = 20;
static uint64_t ClientMs()
{
    return 1000000 + (uint64_t)(RealMs() * ClientSpeed);
}

typedef std::shared_ptr<CScoreClient> CLIENT;
static CLIENT NewClient(const SERVER & Server)
{
    CLIENT Client(new CScoreClient);
    CHECK(Client->Open(Server.Address));
    return Client;
}

// A plain UDP socket at any 127.x.x.x address, for packets no client sends
// and for the rule about internet addresses with the test switch off
struct RAW
{
    int Fd;
    NetAddress Server;
    int MatchNumber = -1; // not -1: put in every packet instead of this build's matchmaking protocol number
    RAW(const SERVER & To, uint32_t Ip = 0x7F000001) :
        Server(To.Address)
    {
        Fd = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in Own;
        memset(&Own, 0, sizeof(Own));
        Own.sin_family = AF_INET;
        Own.sin_addr.s_addr = htonl(Ip);
        CHECK(bind(Fd, (sockaddr *)&Own, sizeof(Own)) == 0);
    }
    ~RAW()
    {
        close(Fd);
    }
    RAW(const RAW &) = delete;
    RAW & operator=(const RAW &) = delete;
    void Send(std::vector<uint8_t> Packet)
    {
        if (MatchNumber != -1)
        {
            Packet[1] = (uint8_t)MatchNumber;
            Packet[2] = (uint8_t)(MatchNumber >> 8);
        }
        sockaddr_in To;
        memset(&To, 0, sizeof(To));
        To.sin_family = AF_INET;
        To.sin_addr.s_addr = htonl(Server.Ip);
        To.sin_port = htons(Server.Port);
        sendto(Fd, Packet.data(), Packet.size(), 0, (sockaddr *)&To, sizeof(To));
    }
    bool Receive(std::vector<uint8_t> & Packet, int WaitMs)
    {
        pollfd Wait = {Fd, POLLIN, 0};
        if (poll(&Wait, 1, WaitMs) <= 0)
        {
            return false;
        }
        Packet.resize(2048);
        ssize_t Got = recv(Fd, Packet.data(), Packet.size(), 0);
        Packet.resize(Got > 0 ? (size_t)Got : 0);
        return Got > 0;
    }
    bool Ask(const std::vector<uint8_t> & Request, std::vector<uint8_t> & Answer, int WaitMs = 3000)
    {
        Send(Request);
        return Receive(Answer, WaitMs);
    }
    bool Ticket(TICKET & Out)
    {
        // A "saved" pushed for an earlier match may come first
        std::vector<uint8_t> Packet;
        EncodeTicketRequest(Packet);
        Send(Packet);
        uint8_t Reason = 0;
        uint16_t Valid = 0;
        while (Receive(Packet, 3000))
        {
            if (DecodeTicket(Packet.data(), Packet.size(), Reason, Out, Valid))
            {
                return Reason == Reason_None;
            }
        }
        return false;
    }
    // The server's answer to one report; Status 0 when there was none
    REPORT_ANSWER Report(const TICKET & Ticket, const REPORT & Report, int Port)
    {
        static uint32_t Nonce = 1000;
        Nonce++;
        REPORT Mine = Report;
        Mine.OwnPort = (uint8_t)Port;
        std::vector<uint8_t> Packet;
        EncodeReport(Packet, Ticket, Nonce, Mine);
        Send(Packet);
        REPORT_ANSWER Answer;
        while (Receive(Packet, 3000))
        {
            if (DecodeReportAnswer(Packet.data(), Packet.size(), Answer) && Answer.Nonce == Nonce)
            {
                return Answer;
            }
        }
        Answer.Status = 0;
        return Answer;
    }
    // Asks again until the result is on disk (or refused)
    REPORT_ANSWER Final(const TICKET & Ticket, const REPORT & Report, int Port)
    {
        REPORT_ANSWER Answer;
        for (int Try = 0; Try < 40; Try++)
        {
            Answer = this->Report(Ticket, Report, Port);
            if (Answer.Status != Answer_Waiting)
            {
                break;
            }
            SleepMs(20);
        }
        return Answer;
    }
};

// ---------------------------------------------------------------------------
// Made-up matches
// ---------------------------------------------------------------------------

// The game file ids of the three Minigame Master 64 versions, made the way
// CNetplayDriver::StartScoreServer does ("%08X%08X" of header words 4 and
// 5). The first two versions carry the same header checksums. The last id
// stands for a version that does not exist yet.
static const char * const g_Roms[] = {"9568FAB7465128B5", "9568FAB7465128B5", "96503BA24814B65B", "0F1E2D3C4B5A6978"};
static const uint32_t g_Apps[] = {0, 1, 2, 3, 7, 100, 65535, 65536, 2147483648u, 4294967295u};
static const char * const g_Names[] = {"Ana", "Ben", "Cyd", "Dee", "Eli", "Fay", "Gus", "Hal", "Ivy", "Jon", "Kim", "Lou", "Max", "Ned", "Oda", "Pia", "Quin", "Rex", "Sue", "Tom",
                                       "Player1234", "Player77", "Abcdefghijklmnop", "Zyxwvutsrqponmlk", "123456", "007", "Red", "Blue2", "Misty", "Brock99", "cpu", "Cpu2"};

static std::string RandomName()
{
    if (Chance(1))
    {
        return "CPU"; // never listed
    }
    if (Chance(5))
    {
        return "New" + std::to_string(Pick(100000));
    }
    std::string Name = g_Names[Pick(sizeof(g_Names) / sizeof(g_Names[0]))];
    if (Name != "cpu" && Chance(30))
    {
        for (char & c : Name)
        {
            c = (char)(Chance(50) ? toupper((unsigned char)c) : tolower((unsigned char)c));
        }
        if (Name == "CPU2")
        {
            Name = "Cpu2";
        }
    }
    return Name;
}

enum KIND
{
    Kind_Normal,
    Kind_Silent,      // one connected player never reports
    Kind_Differs,     // one player's report is different
    Kind_SameAddress, // every report from one address
    Kind_Forged,      // one player's report has a made-up or run-out ticket
    Kind_Replay,      // the report of an earlier match, sent again
    Kind_Count
};

struct PLAN
{
    KIND Kind = Kind_Normal;
    REPORT Report;
    int Odd = -1;           // the port that is silent, differs or forges
    REPORT OddReport;       // what it sends when it differs
    uint8_t Refused = 0;    // the reason expected, 0: none
    bool Stored = false;    // must be in the journal in the end
    bool Waits = false;     // must still be waiting for a report
    std::vector<int> Twice; // ports that report twice
    // While it runs
    struct SENT
    {
        CLIENT Client;
        uint32_t Handle;
        int Port;
    };
    std::vector<SENT> Sent;
};

static std::string KeyOf(const REPORT & Report)
{
    return Ref::Hex(Report.MatchId, 32) + "|" + std::to_string(Report.ScoreTick);
}

static uint8_t PortCount(uint8_t Mask)
{
    return (uint8_t)((Mask & 1) + ((Mask >> 1) & 1) + ((Mask >> 2) & 1) + ((Mask >> 3) & 1));
}

// The reason the rules give for refusing this report whoever sends it, 0 for none
static uint8_t Judge(const REPORT & Report, int Boards)
{
    for (int Port = 0; Port < 4; Port++)
    {
        const std::string & Name = Report.Name[Port];
        bool Clean = Name.size() >= 3 && Name.size() <= 16;
        for (char c : Name)
        {
            Clean = Clean && isalnum((unsigned char)c);
        }
        if (!Clean && ((Report.ConnectedMask >> Port) & 1 || !Name.empty()))
        {
            return 5;
        }
    }
    if (Report.HumanMask > 15 || Report.ConnectedMask > 15 || Report.Rom.find(' ') != std::string::npos)
    {
        return 5;
    }
    if (PortCount(Report.ConnectedMask) < 2)
    {
        return 6;
    }
    const Ref::LIMITS * Limit = Ref::Limits(Report.Game, Report.Board, Boards);
    if (Limit == nullptr || Report.Rules != 1)
    {
        return 0; // kept, not ranked
    }
    if (Report.RoundTicks < Limit->Seconds * 60)
    {
        return 8;
    }
    for (int Port = 0; Port < 4; Port++)
    {
        bool Counts = ((Report.ConnectedMask & Report.HumanMask) >> Port) & 1;
        if (Counts && (Report.Score[Port] > Limit->Cap || Report.Score[Port] % Limit->Step != 0))
        {
            return 7;
        }
    }
    return 0;
}

// Everything one data folder has been given, and what must be in its journal
struct WORLD
{
    int Boards = 10;                        // boards the server program knows
    std::map<std::string, REPORT> Expected; // must be stored
    std::set<std::string> Never;            // must not be
    std::vector<REPORT> Old;                // stored earlier, for replays
    std::vector<REPORT> OldRefused;         // discarded earlier in this server's run
    std::vector<Ref::RECORD> Records;       // the journal, as read last
    std::string Text;
    Ref::REMOVALS Removed;
    std::vector<Ref::PLACE> Top[12];
    double Progress = 0; // 0..1, scores rise with it
    size_t ByPlayers[5] = {0, 0, 0, 0, 0}, ByKind[Kind_Count] = {0}, ByReason[16] = {0}, Submitted = 0;
};

static uint32_t RandomScore(const WORLD & World, const Ref::LIMITS & Limit)
{
    const std::vector<Ref::PLACE> & Top = World.Top[Limit.Board];
    uint32_t Roll = Pick(100);
    if (Roll < 25 && !Top.empty())
    {
        return Top[Pick((uint32_t)Top.size())].Score; // a tie with a listed score
    }
    if (Roll < 32 && !Top.empty())
    {
        uint32_t Next = Top[Pick((uint32_t)Top.size())].Score + Limit.Step;
        return Next <= Limit.Cap ? Next : Limit.Cap;
    }
    if (Roll < 36)
    {
        return 0;
    }
    // At the cap: any time on some boards, near the end on the others, or
    // every board would be full of caps at once and nothing would move
    if (Roll < 38 && (World.Progress > 0.9 || Limit.Board == 2 || Limit.Board == 4))
    {
        return Limit.Cap;
    }
    double Ceiling = Limit.Cap * (0.1 + 0.85 * World.Progress * World.Progress);
    return Pick((uint32_t)(Ceiling / Limit.Step) + 1) * Limit.Step;
}

static REPORT RandomReport(const WORLD & World, int Connected = 0)
{
    REPORT Report;
    for (uint8_t & Byte : Report.MatchId)
    {
        Byte = (uint8_t)g_Random();
    }
    int Count = Connected != 0 ? Connected : 2 + (int)Pick(3);
    while (PortCount(Report.ConnectedMask) < Count)
    {
        Report.ConnectedMask = (uint8_t)(Report.ConnectedMask | (1 << Pick(4)));
    }
    // One to all of the connected players count as human to the game
    int Humans = 1 + (int)Pick((uint32_t)Count);
    while (PortCount(Report.HumanMask) < Humans)
    {
        Report.HumanMask = (uint8_t)(Report.HumanMask | ((1 << Pick(4)) & Report.ConnectedMask));
    }
    const Ref::LIMITS & Limit = Ref::g_Limits[Pick((uint32_t)World.Boards)];
    Report.Game = 1;
    Report.Board = (uint16_t)Limit.Board;
    Report.Rules = 1;
    Report.ScoreTick = 3000 + Pick(200000);
    Report.RoundTicks = Limit.Seconds * 60 + (Chance(10) ? 0 : Pick(3000));
    Report.CheckTick = Report.ScoreTick + Pick(30);
    Report.CheckHash = g_Random();
    Report.AppVersion = g_Apps[Pick(sizeof(g_Apps) / sizeof(g_Apps[0]))];
    Report.Rom = g_Roms[Pick(4)];
    for (int Port = 0; Port < 4; Port++)
    {
        bool Here = (Report.ConnectedMask >> Port) & 1, Human = (Report.HumanMask >> Port) & 1;
        Report.Name[Port] = Here ? RandomName() : "";
        // A computer player's number can be anything and is never listed
        Report.Score[Port] = Here && Human ? RandomScore(World, Limit) : (uint32_t)Pick(2 * Limit.Cap);
    }
    if (Chance(5))
    {
        // The game calls a port human that no player is connected on
        for (int Port = 0; Port < 4; Port++)
        {
            if (((Report.ConnectedMask >> Port) & 1) == 0)
            {
                Report.HumanMask = (uint8_t)(Report.HumanMask | (1 << Port));
                Report.Name[Port] = Chance(50) ? "Ghost" : "";
                Report.Score[Port] = Limit.Cap;
            }
        }
    }
    if (Chance(15))
    {
        // The same score for everybody: only the coin decides
        for (int Port = 1; Port < 4; Port++)
        {
            if ((Report.ConnectedMask & Report.HumanMask & 1) != 0)
            {
                Report.Score[Port] = Report.Score[0];
            }
        }
    }
    return Report;
}

static PLAN RandomPlan(const WORLD & World)
{
    PLAN Plan;
    Plan.Report = RandomReport(World);
    REPORT & Report = Plan.Report;
    const Ref::LIMITS & Limit = *Ref::Limits(1, Report.Board, World.Boards);
    std::vector<int> Ports;
    for (int Port = 0; Port < 4; Port++)
    {
        if ((Report.ConnectedMask >> Port) & 1)
        {
            Ports.push_back(Port);
        }
    }
    int First = Ports[Pick((uint32_t)Ports.size())];
    uint32_t Roll = Pick(1000);
    if (Roll < 40)
    {
        Report.HumanMask = (uint8_t)(Report.HumanMask | (1 << First));
        Report.Score[First] = Chance(50) ? Limit.Cap + Limit.Step : 4294967295u; // beyond the cap
    }
    else if (Roll < 70)
    {
        Report.HumanMask = (uint8_t)(Report.HumanMask | (1 << First));
        Report.Board = (uint16_t)(Chance(50) ? 7 : 9); // the two boards with a step
        Report.RoundTicks = 45 * 60;
        for (uint32_t & Score : Report.Score)
        {
            Score = 100;
        }
        Report.Score[First] = 105;
    }
    else if (Roll < 100)
    {
        Report.RoundTicks = Limit.Seconds * 60 - 1 - Pick(Limit.Seconds * 60 - 1); // too short
    }
    else if (Roll < 115)
    {
        Report.ConnectedMask = (uint8_t)(1 << First); // nobody to play with
    }
    else if (Roll < 130)
    {
        uint32_t What = Pick(3);
        (What == 0 ? Report.Name[First] : Report.Rom) = What == 1 ? "a b" : "Al-";
        if (What == 2)
        {
            Report.Rom = "";
            Report.HumanMask = 0x1F;
        }
    }
    else if (Roll < 160)
    {
        uint32_t What = Pick(3); // a board, game or rules version from the future
        Report.Board = What == 0 ? (uint16_t)(20 + Pick(1000)) : Report.Board;
        Report.Game = What == 1 ? 2 : 1;
        Report.Rules = What == 2 ? 2 : 1;
    }
    else if (Roll < 200)
    {
        Plan.Kind = Kind_Silent;
    }
    else if (Roll < 250)
    {
        Plan.Kind = Kind_Differs;
    }
    else if (Roll < 280)
    {
        Plan.Kind = Kind_SameAddress;
    }
    else if (Roll < 310)
    {
        Plan.Kind = Kind_Forged;
    }
    else if (Roll < 350 && !World.Old.empty())
    {
        Plan.Kind = Kind_Replay;
        bool Refused = !World.OldRefused.empty() && Chance(30);
        const std::vector<REPORT> & From = Refused ? World.OldRefused : World.Old;
        Report = From[Pick((uint32_t)From.size())];
        if (Refused)
        {
            Plan.Refused = 9;
        }
        else if (Chance(50))
        {
            for (uint32_t & Score : Report.Score)
            {
                Score = 0; // with other numbers: still changes nothing
            }
        }
        return Plan;
    }
    Plan.Refused = Judge(Report, World.Boards);
    if (Plan.Refused != 0)
    {
        Plan.Kind = Kind_Normal;
    }
    Plan.Odd = First;
    if (Plan.Kind == Kind_Differs)
    {
        Plan.Refused = 9;
        Plan.OddReport = Report;
        switch (Pick(6))
        {
        case 0: Plan.OddReport.CheckHash ^= 1; break;
        case 1: Plan.OddReport.AppVersion++; break;
        case 2: Plan.OddReport.Rom = "OTHER"; break;
        case 3: Plan.OddReport.Name[First] = "Someone"; break;
        case 4: Plan.OddReport.RoundTicks++; break;
        default: Plan.OddReport.Score[First] = Plan.OddReport.Score[First] == 0 ? Limit.Step : 0; break;
        }
    }
    else if (Plan.Kind == Kind_SameAddress)
    {
        Plan.Refused = 10;
    }
    Plan.Waits = Plan.Kind == Kind_Silent || Plan.Kind == Kind_Forged;
    Plan.Stored = Plan.Refused == 0 && !Plan.Waits;
    if (Plan.Stored && Chance(10))
    {
        Plan.Twice.push_back(Ports[0]);
    }
    return Plan;
}

// Every player of the match reports, each with a client of its own
static void SendPlan(const SERVER & Server, PLAN & Plan)
{
    CLIENT Shared = Plan.Kind == Kind_SameAddress ? NewClient(Server) : CLIENT();
    std::vector<int> Order;
    for (int Port = 0; Port < 4; Port++)
    {
        if ((Plan.Report.ConnectedMask >> Port) & 1)
        {
            Order.push_back(Port);
        }
    }
    std::shuffle(Order.begin(), Order.end(), g_Random);
    for (int Port : Order)
    {
        if (Port == Plan.Odd && Plan.Kind == Kind_Silent)
        {
            continue;
        }
        if (Port == Plan.Odd && Plan.Kind == Kind_Forged)
        {
            RAW Forger(Server);
            TICKET Ticket;
            CHECK(Forger.Ticket(Ticket));
            if (Chance(50))
            {
                Ticket.Mac[Pick(16)] ^= 0x10;
            }
            else
            {
                Ticket.Time -= 1 + Pick(2000); // another time than the one it was made for
            }
            REPORT_ANSWER Answer = Forger.Report(Ticket, Plan.Report, Port);
            CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
            continue;
        }
        REPORT Mine = Port == Plan.Odd && Plan.Kind == Kind_Differs ? Plan.OddReport : Plan.Report;
        Mine.OwnPort = (uint8_t)Port;
        CLIENT Client = Shared ? Shared : NewClient(Server);
        int Times = std::count(Plan.Twice.begin(), Plan.Twice.end(), Port) != 0 ? 2 : 1;
        for (int i = 0; i < Times; i++)
        {
            Plan.Sent.push_back({Client, Client->Submit(Mine), Port});
        }
    }
}

static void PollPlan(PLAN & Plan, uint64_t Now)
{
    for (PLAN::SENT & Sent : Plan.Sent)
    {
        Sent.Client->PollAt(Now);
    }
}

// True once every client of the match knows how it ended
static bool PlanOver(const PLAN & Plan)
{
    for (const PLAN::SENT & Sent : Plan.Sent)
    {
        CScoreClient::REPORT_STATUS Status = Sent.Client->ReportStatus(Sent.Handle);
        bool Over = Status.State == CScoreClient::Report_Saved || Status.State == CScoreClient::Report_Refused || Status.State == CScoreClient::Report_GaveUp;
        if (Plan.Waits)
        {
            // All that came are counted, the one missing is not
            Over = Over || (Status.State == CScoreClient::Report_Waiting && Status.Have == PortCount(Plan.Report.ConnectedMask) - 1);
        }
        if (!Over)
        {
            return false;
        }
    }
    return true;
}

static std::string Describe(const PLAN & Plan)
{
    std::string Text = "kind " + std::to_string((int)Plan.Kind) + ", board " + std::to_string(Plan.Report.Board) + ", connected " + std::to_string(Plan.Report.ConnectedMask) +
                       ", human " + std::to_string(Plan.Report.HumanMask) + ", expected reason " + std::to_string(Plan.Refused) + ", got";
    for (const PLAN::SENT & Sent : Plan.Sent)
    {
        CScoreClient::REPORT_STATUS Status = Sent.Client->ReportStatus(Sent.Handle);
        Text += " " + std::to_string((int)Status.State) + "/" + std::to_string(Status.Reason) + "/" + std::to_string(Status.Have);
    }
    return Text;
}

// The clients were told what the rules say, and "saved" came with proper rows
static void CheckPlan(const WORLD & World, const PLAN & Plan)
{
    bool Right = true;
    for (const PLAN::SENT & Sent : Plan.Sent)
    {
        CScoreClient::REPORT_STATUS Status = Sent.Client->ReportStatus(Sent.Handle);
        if (Plan.Refused != 0)
        {
            Right = Right && Status.State == CScoreClient::Report_Refused && Status.Reason == Plan.Refused;
        }
        else if (Plan.Waits)
        {
            Right = Right && Status.State == CScoreClient::Report_Waiting;
        }
        else
        {
            Right = Right && Status.State == CScoreClient::Report_Saved && Status.Board.Rows.size() <= 3;
            for (size_t i = 0; Right && i < Status.Board.Rows.size(); i++)
            {
                // Each row is a real entry of a stored result
                const ROW & Row = Status.Board.Rows[i];
                bool Real = false;
                std::vector<Ref::RECORD>::const_iterator At = std::lower_bound(World.Records.begin(), World.Records.end(), Row.Seq, [](const Ref::RECORD & Record, uint64_t Seq) { return Record.Seq < Seq; });
                if (At != World.Records.end() && At->Seq == Row.Seq && At->Board == Status.Board.Board)
                {
                    for (const Ref::PLAYER & Player : At->Players)
                    {
                        Real = Real || (Player.Human && Player.Name == Row.Name && Player.Score == Row.Score);
                    }
                }
                Right = Real && (i == 0 || Status.Board.Rows[i - 1].Score >= Row.Score);
            }
        }
    }
    g_Checks++;
    if (!Right)
    {
        g_Failures++;
        printf("  FAILED: a match ended otherwise than the rules say: %s\n", Describe(Plan).c_str());
    }
}

// ---------------------------------------------------------------------------
// Comparing with the second scorer
// ---------------------------------------------------------------------------

// The journal may only ever have grown, holds exactly the results it must
// (each once, with the reported content), and seq only goes up
static void ReadWorld(WORLD & World, const std::string & Dir, bool AllThere = true)
{
    std::string Text = ReadFile(Dir + "/scores.journal");
    CHECK(Text.compare(0, World.Text.size(), World.Text) == 0);
    std::string Error;
    bool Good = Ref::ReadJournalText(Text, World.Records, Error);
    CHECK(Good);
    if (!Good)
    {
        printf("  journal: %s\n", Error.c_str());
        return;
    }
    World.Text = Text;
    std::set<std::string> Seen;
    uint64_t LastSeq = 0;
    size_t Wrong = 0;
    for (const Ref::RECORD & Record : World.Records)
    {
        std::string Key = Ref::KeyOf(Record);
        std::map<std::string, REPORT>::const_iterator Want = World.Expected.find(Key);
        bool Right = Record.Seq > LastSeq && Seen.insert(Key).second && Want != World.Expected.end() && World.Never.count(Key) == 0;
        LastSeq = Record.Seq;
        if (Right)
        {
            const REPORT & Report = Want->second;
            Right = Record.Game == Report.Game && Record.Board == Report.Board && Record.Rules == Report.Rules && Record.Round == Report.RoundTicks && Record.Connected == Report.ConnectedMask &&
                    Record.Human == Report.HumanMask && Record.App == Report.AppVersion && Record.Rom == Report.Rom && Record.Players.size() == PortCount(Report.ConnectedMask);
            for (const Ref::PLAYER & Player : Record.Players)
            {
                int Port = Player.Port - 1;
                bool Human = (Report.HumanMask >> Port) & 1;
                Right = Right && ((Report.ConnectedMask >> Port) & 1) && Player.Human == Human &&
                        (!Human || (Player.Score == Report.Score[Port] && Player.Name == (Report.Name[Port] == "CPU" ? "-" : Report.Name[Port])));
            }
        }
        if (!Right && Wrong++ < 5)
        {
            printf("  journal line that should not be there or is wrong: seq %llu, match %s\n", (unsigned long long)Record.Seq, Key.c_str());
        }
    }
    CHECK(Wrong == 0);
    if (AllThere)
    {
        CHECK(Seen.size() == World.Expected.size());
    }
    for (int Board = 1; Board <= World.Boards; Board++)
    {
        World.Top[Board] = Ref::Rank(World.Records, (uint32_t)Board, World.Removed, World.Boards);
    }
}

static std::string PlacesText(const std::vector<Ref::PLACE> & Places)
{
    std::string Text;
    for (const Ref::PLACE & Place : Places)
    {
        Text += Place.Name + " " + std::to_string(Place.Score) + " seq " + std::to_string(Place.Seq) + " t " + std::to_string(Place.Time) + "; ";
    }
    return Text;
}
static std::string RowsText(const std::vector<ROW> & Rows)
{
    std::string Text;
    for (const ROW & Row : Rows)
    {
        Text += Row.Name + " " + std::to_string(Row.Score) + " seq " + std::to_string(Row.Seq) + " t " + std::to_string(Row.Time) + "; ";
    }
    return Text;
}

static bool FetchBoards(const SERVER & Server, BOARDS & Out)
{
    CLIENT Client = NewClient(Server);
    Client->RequestBoards(1);
    for (double Until = RealMs() + 15000; RealMs() < Until; SleepMs(1))
    {
        Client->PollAt(ClientMs());
        if (Client->BoardsState() != CScoreClient::Boards_Asking)
        {
            break;
        }
    }
    Out = Client->Boards();
    return Client->BoardsState() == CScoreClient::Boards_Ready;
}

// Boards from the server = the second scorer = what --check-scores prints
static void CompareWith(const WORLD & World, const SERVER & Server, const char * When)
{
    int Before = g_Failures;
    BOARDS Boards;
    CHECK(FetchBoards(Server, Boards));
    CHECK(Boards.Boards.size() == (size_t)World.Boards);
    CHECK(Boards.Version == Ref::Version(World.Records, World.Removed, World.Boards));
    std::string Printed;
    CHECK(Shell("'" + Server.Bin + "' --check-scores '" + Server.Dir + "'", &Printed) == 0);
    for (int Board = 1; Board <= World.Boards; Board++)
    {
        std::vector<Ref::PLACE> Want = Ref::Rank(World.Records, (uint32_t)Board, World.Removed, World.Boards);
        std::string Got = "no such board";
        for (const BOARD & Item : Boards.Boards)
        {
            if (Item.Board == Board)
            {
                Got = RowsText(Item.Rows);
            }
        }
        CHECK(Got == PlacesText(Want));
        if (Got != PlacesText(Want))
        {
            printf("  board %d: server %s\n           rules  %s\n", Board, Got.c_str(), PlacesText(Want).c_str());
        }
        std::string Line = "\n  1/" + std::to_string(Board) + " " + Ref::g_Limits[Board - 1].Name + ":";
        for (size_t i = 0; i < Want.size(); i++)
        {
            Line += (i == 0 ? " " : ", ") + Want[i].Name + " " + std::to_string(Want[i].Score);
        }
        CHECK(Has(Printed, Line + (Want.empty() ? " (empty)\n" : "\n")));
    }
    if (g_Failures != Before)
    {
        printf("  (while comparing %s)\n", When);
    }
}

static void Account(WORLD & World, const PLAN & Plan)
{
    World.Submitted++;
    World.ByPlayers[PortCount(Plan.Report.ConnectedMask)]++;
    World.ByKind[Plan.Kind]++;
    World.ByReason[Plan.Refused]++;
    std::string Key = KeyOf(Plan.Report);
    if (Plan.Stored)
    {
        World.Expected[Key] = Plan.Report;
        World.Old.push_back(Plan.Report);
    }
    else if (Plan.Kind != Kind_Replay)
    {
        World.Never.insert(Key);
        if (Plan.Kind == Kind_Differs)
        {
            World.OldRefused.push_back(Plan.Report);
        }
    }
}

// Sends the matches all at once and waits until every client has its answer.
// Between is called again and again meanwhile (to kill the server and so on).
static void RunPlans(const SERVER & Server, WORLD & World, std::vector<PLAN> & Plans, const std::function<void()> & Between = std::function<void()>(), int Apart = 0)
{
    size_t Sent = 0;
    double Until = RealMs() + 60000;
    double NextMs = RealMs();
    while (RealMs() < Until)
    {
        while (Sent < Plans.size() && RealMs() >= NextMs)
        {
            SendPlan(Server, Plans[Sent]);
            Account(World, Plans[Sent++]);
            NextMs += Apart;
        }
        if (Between)
        {
            Between();
        }
        bool Over = Sent == Plans.size();
        for (size_t i = 0; i < Sent; i++)
        {
            if (!PlanOver(Plans[i]))
            {
                PollPlan(Plans[i], ClientMs());
                Over = false;
            }
        }
        if (Over)
        {
            break;
        }
        SleepMs(1);
    }
    for (PLAN & Plan : Plans)
    {
        if (!PlanOver(Plan))
        {
            CHECK(!"a match never got its answer");
            printf("  %s\n", Describe(Plan).c_str());
        }
    }
}

// Good results only, one board or any
static std::vector<PLAN> GoodPlans(const WORLD & World, int Count, int Board = 0)
{
    std::vector<PLAN> Plans;
    while ((int)Plans.size() < Count)
    {
        PLAN Plan = RandomPlan(World);
        if (Plan.Stored && Plan.Kind == Kind_Normal && (Board == 0 || Plan.Report.Board == Board))
        {
            Plans.push_back(Plan);
        }
    }
    return Plans;
}

// A two-player exchange with the matchmaking half, as an app that has never
// heard of the leaderboard does it: register, look up, get introduced, and
// one packet each way through the relay
static bool Matchmake(const SERVER & Server)
{
    static uint32_t Home = 0x7F010001;
    RAW Host(Server, Home++), Joiner(Server, Home++);
    std::vector<uint8_t> Packet, Answer;
    std::string Print(64, 'a');
    {
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Register);
        w.U16(NetplayMatch::Version);
        w.Str("");
        w.Str(Print);
        w.Str("192.168.1.2:51064");
    }
    if (!Host.Ask(Packet, Answer) || Answer[0] != NetplayMatch::Pkt_Registered)
    {
        return false;
    }
    CNetReader r(Answer.data(), Answer.size());
    r.U8();
    r.U16();
    std::string Code = r.Str();
    Packet.clear();
    {
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Lookup);
        w.U16(NetplayMatch::Version);
        w.Str(Code);
        w.Str(Print);
        w.Str("192.168.1.3:51064");
    }
    if (!Joiner.Ask(Packet, Answer) || Answer[0] != NetplayMatch::Pkt_Found)
    {
        return false;
    }
    CNetReader f(Answer.data(), Answer.size());
    f.U8();
    f.U16();
    bool Same = f.Str() == Code;
    f.Str();
    f.Str();
    Same = Same && f.Str() == Print;
    uint32_t Token = f.U32();
    if (!Same || f.Bad() || !Host.Receive(Answer, 3000) || Answer[0] != NetplayMatch::Pkt_Incoming)
    {
        return false;
    }
    Packet.clear();
    {
        CNetWriter w(Packet);
        w.U8(NetplayMatch::Pkt_Relay);
        w.U16(NetplayMatch::Version);
        w.U32(Token);
        w.Str("hello");
    }
    Joiner.Send(Packet);
    if (!Host.Receive(Answer, 3000) || Answer != Packet)
    {
        return false;
    }
    Host.Send(Packet);
    return Joiner.Receive(Answer, 3000) && Answer == Packet;
}

// ---------------------------------------------------------------------------
// Phases
// ---------------------------------------------------------------------------

// A: one result after another. The second scorer works from what was sent,
// before it has seen the journal.
static void PhaseOneByOne()
{
    printf("A. One result at a time, the second scorer knowing only what was sent\n");
    WORLD World, Blind;
    SERVER Server(g_ServerBin, NewDir("one-by-one"));
    CHECK(Server.Start());
    for (int i = 0; i < 200; i++)
    {
        World.Progress = i / 200.0;
        std::vector<PLAN> Plans(1, RandomPlan(World));
        if (Plans[0].Waits)
        {
            continue;
        }
        RunPlans(Server, World, Plans);
        const REPORT & Report = Plans[0].Report;
        if (Plans[0].Stored)
        {
            Ref::RECORD Record;
            Record.Seq = Blind.Records.size() + 1;
            Record.Match = Ref::Hex(Report.MatchId, 32);
            Record.Tick = Report.ScoreTick;
            Record.Game = Report.Game;
            Record.Board = Report.Board;
            Record.Rules = Report.Rules;
            Record.Round = Report.RoundTicks;
            Record.Connected = Report.ConnectedMask;
            Record.Human = Report.HumanMask;
            for (int Port = 0; Port < 4; Port++)
            {
                if ((Report.ConnectedMask >> Port) & 1)
                {
                    Ref::PLAYER Player;
                    Player.Port = Port + 1;
                    Player.Human = (Report.HumanMask >> Port) & 1;
                    Player.Name = Report.Name[Port];
                    Player.Score = Report.Score[Port];
                    Record.Players.push_back(Player);
                }
            }
            Blind.Records.push_back(Record);
        }
        for (int Board = 1; Board <= 10; Board++)
        {
            World.Top[Board] = Ref::Rank(Blind.Records, (uint32_t)Board, World.Removed);
        }
        if (i % 10 != 9)
        {
            continue;
        }
        BOARDS Boards;
        CHECK(FetchBoards(Server, Boards) && Boards.Boards.size() == 10);
        for (size_t b = 0; b < Boards.Boards.size(); b++)
        {
            const std::vector<ROW> & Rows = Boards.Boards[b].Rows;
            const std::vector<Ref::PLACE> & Want = World.Top[b + 1];
            bool Same = Rows.size() == Want.size();
            for (size_t r = 0; Same && r < Rows.size(); r++)
            {
                Same = Rows[r].Name == Want[r].Name && Rows[r].Score == Want[r].Score && Rows[r].Seq == Want[r].Seq;
            }
            CHECK(Same);
        }
    }
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, "after the one-by-one phase");
    CHECK(Server.StopCleanly());
    printf("  %zu matches sent, %zu stored\n", World.Submitted, World.Records.size());
}

// B and D: the random matrix, with the server stopped or killed every few
// hundred results
static void PhaseMatrix(const std::string & Bin, int Count, WORLD & World, std::string & Dir)
{
    printf("B. %d random matches, with a restart every few hundred\n", Count);
    Dir = NewDir("matrix");
    SERVER Server(Bin, Dir);
    CHECK(Server.Start());
    int Batches = Count / 40, SinceRestart = 0, Terms = 0, Kills = 0;
    long FirstKb = Server.MemoryKb();
    for (int Batch = 0; Batch < Batches; Batch++)
    {
        World.Progress = Batch / (double)Batches;
        std::vector<PLAN> Plans;
        for (int i = 0; i < 40; i++)
        {
            Plans.push_back(RandomPlan(World));
        }
        RunPlans(Server, World, Plans);
        // Reading everything again each time gets slow in a long run
        bool Look = Batches <= 150 || Batch % (Batches / 150) == 0 || Batch == Batches - 1;
        if (Look)
        {
            ReadWorld(World, Dir);
            for (const PLAN & Plan : Plans)
            {
                CheckPlan(World, Plan);
            }
        }
        if (++SinceRestart < 10)
        {
            continue;
        }
        SinceRestart = 0;
        if (Look)
        {
            CompareWith(World, Server, "before a restart");
        }
        if ((Terms + Kills) % 3 == 2)
        {
            // Everybody has an answer, so nothing may be lost by a kill
            Server.Stop(SIGKILL);
            Kills++;
        }
        else
        {
            CHECK(Server.StopCleanly());
            Terms++;
        }
        // The discarded ones are forgotten with the old process; sending
        // them again would start over
        World.OldRefused.clear();
        CHECK(Server.Start());
        if (Look)
        {
            CompareWith(World, Server, "after a restart");
        }
    }
    ReadWorld(World, Dir);
    CompareWith(World, Server, "at the end of the matrix");
    CHECK(Matchmake(Server));
    long LastKb = Server.MemoryKb();
    CHECK(Server.StopCleanly());
    std::map<std::string, size_t> Apps, Roms;
    for (const Ref::RECORD & Record : World.Records)
    {
        Apps[std::to_string(Record.App)]++;
        Roms[Record.Rom]++;
    }
    CHECK(Apps.size() == 10 && Roms.size() >= 3);
    printf("  matches with 2 / 3 / 4 players: %zu / %zu / %zu (one player: %zu)\n", World.ByPlayers[2], World.ByPlayers[3], World.ByPlayers[4], World.ByPlayers[1]);
    printf("  silent player %zu, differing report %zu, one address %zu, bad ticket %zu, replays %zu\n", World.ByKind[Kind_Silent], World.ByKind[Kind_Differs], World.ByKind[Kind_SameAddress],
           World.ByKind[Kind_Forged], World.ByKind[Kind_Replay]);
    printf("  refused: bad field %zu, one player %zu, bad score %zu, short round %zu\n", World.ByReason[5], World.ByReason[6], World.ByReason[7], World.ByReason[8]);
    printf("  stored %zu, from %zu app versions and %zu game file ids; %d stops, %d kills; server memory %ld -> %ld KB\n", World.Records.size(), Apps.size(), Roms.size(), Terms, Kills,
           FirstKb, LastKb);
}

// C: every app version and game file lands on the one set of boards
static void PhaseVersions()
{
    printf("C. App versions, game file versions, old clients\n");
    WORLD World;
    SERVER Server(g_ServerBin, NewDir("versions"));
    CHECK(Server.Start());
    // On every board, each new app version and game file beats the one before by a step
    int Step = 0;
    for (uint32_t App : g_Apps)
    {
        for (const char * Rom : g_Roms)
        {
            Step++;
            std::vector<PLAN> Plans;
            for (int Board = 1; Board <= 10; Board++)
            {
                PLAN Plan;
                Plan.Report = RandomReport(World, 2 + Step % 3);
                Plan.Report.Board = (uint16_t)Board;
                Plan.Report.RoundTicks = 45 * 60;
                Plan.Report.AppVersion = App;
                Plan.Report.Rom = Rom;
                Plan.Report.HumanMask = Plan.Report.ConnectedMask;
                for (int Port = 0; Port < 4; Port++)
                {
                    bool Here = (Plan.Report.ConnectedMask >> Port) & 1;
                    Plan.Report.Name[Port] = Here ? "V" + std::to_string(Step) + "p" + std::to_string(Port) : "";
                    Plan.Report.Score[Port] = (uint32_t)Step * Ref::g_Limits[Board - 1].Step;
                }
                Plan.Stored = true;
                Plans.push_back(Plan);
            }
            RunPlans(Server, World, Plans);
            BOARDS Boards;
            CHECK(FetchBoards(Server, Boards) && Boards.Boards.size() == 10);
            for (const BOARD & Board : Boards.Boards)
            {
                CHECK(!Board.Rows.empty() && Board.Rows[0].Name.compare(0, 2 + (Step > 9), "V" + std::to_string(Step)) == 0);
            }
        }
    }
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, "after the version mix");
    printf("  %zu results from %zu app versions x %zu game files on ten boards\n", World.Records.size(), sizeof(g_Apps) / sizeof(g_Apps[0]), sizeof(g_Roms) / sizeof(g_Roms[0]));

    // Packets of another leaderboard version: told so on the ticket request,
    // otherwise no answer, and nothing stored
    RAW Other(Server);
    TICKET Ticket;
    CHECK(Other.Ticket(Ticket));
    std::vector<uint8_t> Packet, Answer;
    for (int Version : {0, 2, 255})
    {
        EncodeTicketRequest(Packet);
        Packet[4] = (uint8_t)Version;
        uint8_t Reason = 0;
        uint16_t Valid = 0;
        TICKET None;
        CHECK(Other.Ask(Packet, Answer) && DecodeTicket(Answer.data(), Answer.size(), Reason, None, Valid) && Reason == Reason_Version);
        EncodeBoardRequest(Packet, Ticket, 5, 1);
        Packet[4] = (uint8_t)Version;
        CHECK(!Other.Ask(Packet, Answer, 150));
        EncodeReport(Packet, Ticket, 5, RandomReport(World));
        Packet[4] = (uint8_t)Version;
        CHECK(!Other.Ask(Packet, Answer, 150));
    }
    CHECK(Matchmake(Server));

    // Apps with another matchmaking protocol number, older and newer than the
    // server's: the boards are for every app version, so they get a ticket
    // and the boards, and their reports are stored like anybody's. (The
    // matchmaking half still turns them away.)
    for (int Number : {NetplayMatch::Version - 1, NetplayMatch::Version + 1, 200})
    {
        static uint32_t Home = 0x7F020001;
        REPORT Report = GoodPlans(World, 1)[0].Report;
        World.Expected[KeyOf(Report)] = Report;
        for (int Round = 0; Round < 2; Round++)
        {
            for (int Port = 0; Port < 4; Port++)
            {
                if (((Report.ConnectedMask >> Port) & 1) == 0)
                {
                    continue;
                }
                RAW App(Server, Home + Port);
                App.MatchNumber = Number;
                TICKET Own;
                CHECK(App.Ticket(Own));
                // Everybody has reported by the second round: saved
                REPORT_ANSWER Said = Round == 0 ? App.Report(Own, Report, Port) : App.Final(Own, Report, Port);
                CHECK(Said.Status == Answer_Saved || (Round == 0 && Said.Status == Answer_Waiting));
                EncodeBoardRequest(Packet, Own, 5, 1);
                BOARDS Boards;
                uint32_t Nonce = 0;
                uint8_t Reason = 0;
                CHECK(App.Ask(Packet, Answer) && DecodeBoards(Answer.data(), Answer.size(), Nonce, Reason, Boards) && Reason == Reason_None && Boards.Boards.size() == 10);
            }
        }
        Home += 4;
        RAW Lobby(Server);
        Packet = {(uint8_t)NetplayMatch::Pkt_Register, (uint8_t)Number, 0, 0, 0};
        CHECK(Lobby.Ask(Packet, Answer) && Answer[0] == NetplayMatch::Pkt_Refused);
    }
    size_t Before = World.Records.size();
    ReadWorld(World, Server.Dir);
    CHECK(World.Records.size() == Before + 3);
    CompareWith(World, Server, "after reports from apps with another matchmaking number");
    CHECK(Server.StopCleanly());
}

// An app against a server without a leaderboard and against nothing at all.
// Started first and looked at last, because giving up takes a minute.
struct QUIET
{
    std::unique_ptr<SERVER> Server;
    std::unique_ptr<CUdpSocket> Hole; // open port that never answers
    CNetplayScoreService NoBoards, Nobody, Silent;
    double StartMs = 0, WorstCallMs = 0;

    void Call(const std::function<void()> & What)
    {
        double Before = RealMs();
        What();
        WorstCallMs = std::max(WorstCallMs, RealMs() - Before);
    }
    void Begin()
    {
        Server.reset(new SERVER(g_ServerBin, ""));
        CHECK(Server->Start());
        CHECK(Has(Server->Log(), "Leaderboard off"));
        CHECK(Matchmake(*Server));
        Hole.reset(new CUdpSocket);
        CHECK(Hole->Open(0));
        NetAddress None = {0x7F000001, FreePort()}, Deaf = {0x7F000001, Hole->LocalPort()};
        StartMs = RealMs();
        REPORT Report = RandomReport(WORLD());
        std::pair<CNetplayScoreService *, NetAddress> All[] = {{&NoBoards, Server->Address}, {&Nobody, None}, {&Silent, Deaf}};
        for (std::pair<CNetplayScoreService *, NetAddress> & Item : All)
        {
            CNetplayScoreService & Service = *Item.first;
            Call([&] { CHECK(Service.Start(Item.second)); });
            Call([&] { Service.RequestBoards(1); });
            Call([&] { CHECK(Service.Submit(Report) != 0); });
        }
    }
    void End()
    {
        printf("C2. An app against a server without a leaderboard, a closed port and a port that never answers\n");
        while (RealMs() - StartMs < 61500)
        {
            SleepMs(100);
        }
        for (CNetplayScoreService * Service : {&NoBoards, &Nobody, &Silent})
        {
            BOARDS Boards;
            uint32_t Serial = 0;
            std::vector<std::string> Log;
            Call([&] { CHECK(!Service->Boards(Boards, Serial)); });
            Call([&] { Log = Service->TakeLog(); });
            CHECK(!Log.empty() && Has(Log[0], "no leaderboard copy: the server did not answer"));
            // In a long run the report's ten minutes are over as well
            bool GaveUp = Log.size() == 2 && Has(Log[1], "no answer from the leaderboard, given up");
            CHECK(RealMs() - StartMs > 600500 ? GaveUp : Log.size() == 1 || GaveUp);
            CHECK(Service->Running());
            Call([&] { Service->Stop(); });
            CHECK(!Service->Running());
        }
        CHECK(WorstCallMs < 500);
        CHECK(Matchmake(*Server));
        CHECK(Server->StopCleanly());
        // The report itself gives up after ten minutes (on a fast clock)
        CScoreClient Client;
        CHECK(Client.Open(Server->Address));
        uint32_t Handle = Client.Submit(RandomReport(WORLD()));
        for (uint64_t Now = 1000; Now < 1000 + 599000; Now += 1000)
        {
            Client.PollAt(Now);
        }
        CHECK(Client.ReportStatus(Handle).State == CScoreClient::Report_Sending);
        Client.PollAt(1000 + 600001);
        CHECK(Client.ReportStatus(Handle).State == CScoreClient::Report_GaveUp);
        printf("  gave up quietly after a minute; slowest call into the service %.1f ms\n", WorstCallMs);
    }
};

// D: killed while results are on their way to disk, with or without a power
// cut (which also loses whatever was not flushed)
static void PhaseCrashes()
{
    printf("D. %d kills and stops while results are being written\n", g_Crashes);
    WORLD World;
    SERVER Server(g_ServerBin, NewDir("crashes"));
    CHECK(Server.Start());
    int PowerCuts = 0, CutLines = 0, StartKills = 0;
    size_t SavedAtKill = 0, OpenAtKill = 0;
    for (int Round = 0; Round < g_Crashes; Round++)
    {
        World.Progress = Round / (double)g_Crashes;
        Server.Control->FsyncDelayUs = Round % 3 == 0 ? 0 : (int32_t)(1000 + Pick(8000));
        std::vector<PLAN> Plans = GoodPlans(World, 40);
        double KillAt = RealMs() + 5 + Pick(120);
        bool Killed = false;
        std::function<void()> KillOnce = [&] {
            if (Killed || RealMs() < KillAt)
            {
                return;
            }
            Killed = true;
            // Now and then an ordinary stop, which writes what is queued
            Server.Stop(Round % 6 == 2 ? SIGTERM : SIGKILL);
            std::set<std::string> Told;
            for (const PLAN & Plan : Plans)
            {
                for (const PLAN::SENT & Sent : Plan.Sent)
                {
                    // Also what is still in the client's socket was said
                    Sent.Client->PollAt(ClientMs());
                    if (Sent.Client->ReportStatus(Sent.Handle).State == CScoreClient::Report_Saved)
                    {
                        Told.insert(KeyOf(Plan.Report));
                    }
                }
            }
            std::string Path = Server.Dir + "/scores.journal";
            std::string Text = ReadFile(Path);
            if (Round % 2 == 1)
            {
                // The power went: of what was not flushed, any part may be left
                PowerCuts++;
                size_t Synced = (size_t)Server.Control->SyncedSize;
                CHECK(Synced <= Text.size() && Synced > 0);
                Text.resize(Synced + Pick((uint32_t)(Text.size() - Synced + 1)));
                if (Chance(25))
                {
                    Text += std::string(Pick(400), 0); // or zeros that were never filled in
                }
                WriteFile(Path, Text);
            }
            CutLines += Text[Text.size() - 1] != '\n' ? 1 : 0;
            std::vector<Ref::RECORD> Left;
            std::string Error;
            CHECK(Ref::ReadJournalText(Text.substr(0, Text.rfind('\n') + 1), Left, Error));
            std::set<std::string> There;
            for (const Ref::RECORD & Record : Left)
            {
                There.insert(Ref::KeyOf(Record));
            }
            size_t Lost = 0;
            for (const std::string & Key : Told)
            {
                Lost += There.count(Key) == 0 ? 1 : 0;
            }
            CHECK(Lost == 0);
            SavedAtKill += Told.size();
            OpenAtKill += Plans.size() - Told.size();
            World.Text.clear();
            if (Round % 5 == 4)
            {
                // Killed again while it starts
                StartKills++;
                pid_t Again = fork();
                if (Again == 0)
                {
                    execl(Server.Bin.c_str(), Server.Bin.c_str(), std::to_string(Server.Address.Port).c_str(), "--data", Server.Dir.c_str(), (char *)nullptr);
                    _exit(127);
                }
                usleep(Pick(4000));
                kill(Again, SIGKILL);
                waitpid(Again, nullptr, 0);
            }
            CHECK(Server.Start());
            CHECK(Has(Server.Log(), "Leaderboard on"));
        };
        RunPlans(Server, World, Plans, KillOnce, Round % 4 == 0 ? 0 : 3);
        KillAt = 0; // everything was saved before its time came: killed now
        KillOnce();
        CHECK(Killed);
        ReadWorld(World, Server.Dir);
        CompareWith(World, Server, "after a crash");
    }
    CHECK(Server.StopCleanly());
    printf("  %zu results stored; at the kills %zu were already saved and %zu still open; none lost, none twice\n", World.Records.size(), SavedAtKill, OpenAtKill);
    printf("  %d of the kills were power cuts, %d left half a line, %d were followed by a kill during start\n", PowerCuts, CutLines, StartKills);
}

// One good result through real clients; what the first one was told
static CScoreClient::REPORT_STATUS TryOne(const SERVER & Server, const REPORT & Report)
{
    PLAN Plan;
    Plan.Report = Report;
    SendPlan(Server, Plan);
    for (double Until = RealMs() + 15000; RealMs() < Until && !PlanOver(Plan); SleepMs(1))
    {
        PollPlan(Plan, ClientMs());
    }
    return Plan.Sent[0].Client->ReportStatus(Plan.Sent[0].Handle);
}
static REPORT GoodReport(const WORLD & World)
{
    return GoodPlans(World, 1)[0].Report;
}

// Sends one good result that must be saved and be on the boards
static void CheckWorks(WORLD & World, const SERVER & Server, const char * When)
{
    std::vector<PLAN> Plans = GoodPlans(World, 3);
    RunPlans(Server, World, Plans);
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, When);
}

static void PhaseDamage(const WORLD & Base, const std::string & BaseDir)
{
    printf("D2. Damaged and missing files\n");
    size_t LastLine = Base.Text.rfind('\n', Base.Text.size() - 2) + 1;
    std::string Out;

    struct TAIL
    {
        const char * Name;
        std::string Text;
        bool LosesLast;
    };
    std::vector<TAIL> Tails = {
        {"last line cut in half", Base.Text.substr(0, LastLine + 100), true},
        {"last line without its line end", Base.Text.substr(0, Base.Text.size() - 1), true},
        {"garbage after the last line", Base.Text + std::string("\x00\xFF\x13garbage", 10), false},
        {"zeros after the last line", Base.Text + std::string(4096, 0), false},
    };
    for (const TAIL & Tail : Tails)
    {
        SERVER Server(g_ServerBin, NewDir("tail"));
        CopyDir(BaseDir, Server.Dir);
        WriteFile(Server.Dir + "/scores.journal", Tail.Text);
        CHECK(Shell("'" + g_ServerBin + "' --check-scores '" + Server.Dir + "'", &Out) == 0 && Has(Out, "last line is cut off"));
        CHECK(Server.Journal() == Tail.Text); // the check changes nothing
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard on"));
        CHECK(Server.WaitLog("last line was cut off"));
        WORLD World = Base;
        if (Tail.LosesLast)
        {
            World.Expected.erase(Ref::KeyOf(World.Records.back()));
            World.Text.resize(LastLine);
        }
        size_t Kept = LastLine;
        if (!Tail.LosesLast)
        {
            Kept = Base.Text.size();
        }
        CHECK(Shell("cat '" + Server.Dir + "'/scores.journal.cut-*", &Out) == 0 && Out == Tail.Text.substr(Kept));
        ReadWorld(World, Server.Dir);
        CompareWith(World, Server, Tail.Name);
        CheckWorks(World, Server, Tail.Name);
        CHECK(Server.StopCleanly());
    }

    // Real damage: nothing is written, and matchmaking goes on
    std::string Flipped = Base.Text, Early = Base.Text, Header = Base.Text, Future = Base.Text;
    size_t Middle = Base.Text.find(" p", Base.Text.size() / 2) + 4;
    Flipped[Middle] = (char)(Flipped[Middle] ^ 1);
    Header[2] = 'X';
    Future[11] = '9';
    Early.erase(Base.Text.size() / 3, 50);
    struct BROKEN
    {
        const char * Name;
        std::string Text;
        const char * Says;
        bool StillShown;
    };
    std::vector<BROKEN> Cases = {
        {"one changed letter in the middle", Flipped, "damaged", true},
        {"a piece missing in the middle", Early, "damaged", true},
        {"another first line", Header, "does not start with RN64SCORES", false},
        {"a file format from the future", Future, "format 9", false},
        {"garbage lines at the end", Base.Text + "garbage\nmore\n", "damaged", true},
    };
    for (const BROKEN & Case : Cases)
    {
        SERVER Server(g_ServerBin, NewDir("broken"));
        CopyDir(BaseDir, Server.Dir);
        WriteFile(Server.Dir + "/scores.journal", Case.Text);
        CHECK(Shell("'" + g_ServerBin + "' --check-scores '" + Server.Dir + "'", &Out) == 1 && Has(Out, "NOT READABLE") && Has(Out, Case.Says));
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard NOT on"));
        CHECK(Server.WaitLog(Case.Says));
        CScoreClient::REPORT_STATUS Status = TryOne(Server, GoodReport(Base));
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Unavailable);
        BOARDS Boards;
        CHECK(FetchBoards(Server, Boards) == Case.StillShown);
        CHECK(Matchmake(Server));
        CHECK(Server.StopCleanly());
        CHECK(Server.Journal() == Case.Text);
        // Mended by hand: everything is back
        WriteFile(Server.Dir + "/scores.journal", Base.Text);
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard on"));
        WORLD World = Base;
        CheckWorks(World, Server, Case.Name);
        CHECK(Server.StopCleanly());
    }

    {
        // A whole last line with a changed letter looks like a crash: it is
        // set aside, not deleted
        SERVER Server(g_ServerBin, NewDir("last-flipped"));
        CopyDir(BaseDir, Server.Dir);
        std::string Text = Base.Text;
        Text[LastLine + 60] = (char)(Text[LastLine + 60] ^ 1);
        WriteFile(Server.Dir + "/scores.journal", Text);
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard on"));
        CHECK(Server.Journal() == Base.Text.substr(0, LastLine));
        CHECK(Shell("cat '" + Server.Dir + "'/scores.journal.cut-*", &Out) == 0 && Out == Text.substr(LastLine));
        CHECK(Server.StopCleanly());
    }
    {
        // Journal gone, dated copies there: off, and no new empty journal
        SERVER Server(g_ServerBin, NewDir("missing"));
        CopyDir(BaseDir, Server.Dir);
        CHECK(Shell("cd '" + Server.Dir + "' && rm -rf backups && mkdir backups && gzip -c scores.journal > backups/scores-20261224.journal.gz && rm scores.journal") == 0);
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard NOT on") && Server.WaitLog("restore it"));
        CHECK(Matchmake(Server));
        CHECK(Server.StopCleanly());
        CHECK(!Exists(Server.Dir + "/scores.journal"));
    }
    {
        // The key is gone: a new one is made, old scores stay, players' tickets are renewed
        SERVER Server(g_ServerBin, NewDir("no-key"));
        CopyDir(BaseDir, Server.Dir);
        WORLD World = Base;
        CHECK(Server.Start());
        CLIENT Holder = NewClient(Server);
        Holder->RequestBoards(1);
        for (int i = 0; i < 5000 && Holder->BoardsState() != CScoreClient::Boards_Ready; i++, SleepMs(1))
        {
            Holder->PollAt(ClientMs());
        }
        CHECK(Server.StopCleanly());
        std::string OldKey = ReadFile(Server.Dir + "/ticket.key");
        unlink((Server.Dir + "/ticket.key").c_str());
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard on"));
        CHECK(ReadFile(Server.Dir + "/ticket.key").size() == 65 && ReadFile(Server.Dir + "/ticket.key") != OldKey);
        Holder->RequestBoards(1);
        for (int i = 0; i < 5000 && Holder->BoardsState() == CScoreClient::Boards_Asking; i++, SleepMs(1))
        {
            Holder->PollAt(ClientMs());
        }
        CHECK(Holder->BoardsState() == CScoreClient::Boards_Ready);
        CheckWorks(World, Server, "after the key was lost");
        CHECK(Server.StopCleanly());
        // A key file with nonsense in it is not replaced
        WriteFile(Server.Dir + "/ticket.key", "nonsense\n");
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard NOT on") && Server.WaitLog("ticket.key is not"));
        CHECK(ReadFile(Server.Dir + "/ticket.key") == "nonsense\n" && Server.Journal() == World.Text);
        CHECK(Server.StopCleanly());
    }
    {
        // Two servers on one folder: the second stays off and touches nothing
        SERVER First(g_ServerBin, NewDir("two-servers")), Second(g_ServerBin, First.Dir);
        CopyDir(BaseDir, First.Dir);
        WORLD World = Base;
        CHECK(First.Start() && Second.Start());
        CHECK(Has(Second.Log(), "Leaderboard NOT on") && Second.WaitLog("another server is already using"));
        CScoreClient::REPORT_STATUS Status = TryOne(Second, GoodReport(World));
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Unavailable);
        CHECK(Matchmake(Second));
        CheckWorks(World, First, "with a second server on the folder");
        // --check-scores next to a running server is fine
        CHECK(Shell("'" + g_ServerBin + "' --check-scores '" + First.Dir + "'") == 0);
        First.Stop(SIGKILL); // the lock goes with the process
        CHECK(Second.StopCleanly() && Second.Start() && Has(Second.Log(), "Leaderboard on"));
        CheckWorks(World, Second, "after the second server took over");
        CHECK(Second.StopCleanly());
    }
    printf("  %zu cut-off tails and %zu kinds of damage behaved as documented\n", Tails.size() + 1, Cases.size());
}

static void PhaseDisk(const WORLD & Base, const std::string & BaseDir)
{
    printf("D3. Full disk, failing writes, read-only disk\n");
    {
        SERVER Server(g_ServerBin, NewDir("low-disk"));
        CopyDir(BaseDir, Server.Dir);
        WORLD World = Base;
        CHECK(Server.Start());
        Server.Control->DiskLooksFull = 1;
        CScoreClient::REPORT_STATUS Status = TryOne(Server, GoodReport(World));
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Unavailable);
        CHECK(Server.WaitLog("LEADERBOARD NOT SAVING"));
        CHECK(Server.Journal() == World.Text && Matchmake(Server));
        CompareWith(World, Server, "with a full disk");
        Server.Control->DiskLooksFull = 0; // space again: goes on by itself
        CheckWorks(World, Server, "after the disk had room again");
        CHECK(Server.StopCleanly());
    }
    {
        // The write fails half way through a line
        SERVER Server(g_ServerBin, NewDir("write-fails"));
        CopyDir(BaseDir, Server.Dir);
        WORLD World = Base;
        Server.FileLimit = (int64_t)World.Text.size() + 120;
        CHECK(Server.Start());
        REPORT Report = GoodReport(World);
        CScoreClient::REPORT_STATUS Status = TryOne(Server, Report);
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Unavailable);
        CHECK(Server.WaitLog("LEADERBOARD READ-ONLY"));
        CHECK(Server.Journal() == World.Text); // the half line was taken back
        Status = TryOne(Server, GoodReport(World));
        CHECK(Status.State == CScoreClient::Report_Refused && Status.Reason == Reason_Unavailable);
        CompareWith(World, Server, "after a failed write");
        CHECK(Matchmake(Server));
        CHECK(Server.StopCleanly());
        CHECK(Server.Journal() == World.Text);
        Server.FileLimit = 0;
        CHECK(Server.Start());
        World.Expected[KeyOf(Report)] = Report;
        CHECK(TryOne(Server, Report).State == CScoreClient::Report_Saved);
        CheckWorks(World, Server, "after a restart with a working disk");
        CHECK(Server.StopCleanly());
    }
    std::string Mount = NewDir("small-disk");
    if (Shell("mount -t tmpfs -o size=2m tmpfs '" + Mount + "'") != 0)
    {
        printf("  (small and read-only disks left out: no right to mount)\n");
        return;
    }
    {
        SERVER Server(g_ServerBin, Mount);
        CHECK(Server.Start());
        CHECK(TryOne(Server, GoodReport(Base)).Reason == Reason_Unavailable && Server.WaitLog("less than 500 MB"));
        CHECK(Server.Journal() == "RN64SCORES 1\n" && Matchmake(Server));
        CHECK(Server.StopCleanly());
        WriteFile(Mount + "/scores.journal", Base.Text.substr(0, Base.Text.find('\n', 20000) + 1));
        std::string Text = ReadFile(Mount + "/scores.journal");
        CHECK(Shell("mount -o remount,ro '" + Mount + "'") == 0);
        CHECK(Server.Start() && Has(Server.Log(), "Leaderboard NOT on"));
        CHECK(Matchmake(Server) && TryOne(Server, GoodReport(Base)).Reason == Reason_Unavailable);
        CHECK(Shell("'" + g_ServerBin + "' --check-scores '" + Mount + "'") == 0);
        CHECK(Server.StopCleanly() && Server.Journal() == Text);
        CHECK(Shell("mount -o remount,rw '" + Mount + "' && dd if=/dev/zero of='" + Mount + "/filler' bs=4k") != 0);
        CHECK(Server.Start() && Server.Journal() == Text);
        CHECK(Server.StopCleanly());
    }
    CHECK(Shell("umount '" + Mount + "'") == 0);
}

// The clock: tickets running out, silent players, the hourly limit, and the
// two-address rule without the test switch
static void PhaseClock()
{
    printf("D4. Tickets, waiting times and limits on a moved clock; the real two-address rule\n");
    WORLD World;
    SERVER Server(g_ServerBin, NewDir("clock"));
    Server.PortsAreHomes = false;
    CHECK(Server.Start());
    CHECK(!Has(Server.Log(), "TEST MODE"));
    RAW A(Server, 0x7F000102), A2(Server, 0x7F000102), B(Server, 0x7F000103), C(Server, 0x7F000104), D(Server, 0x7F000104);
    TICKET Ta, Tb, Tc;
    CHECK(A.Ticket(Ta) && B.Ticket(Tb) && C.Ticket(Tc));
    auto Match = [&](int Players) {
        REPORT Report;
        do
        {
            Report = GoodReport(World);
        } while (Report.ConnectedMask != (1 << Players) - 1);
        return Report;
    };
    // Two homes, two, three and four players (two in one home)
    REPORT Two = Match(2), Three = Match(3), Four = Match(4);
    CHECK(A.Report(Ta, Two, 0).Status == Answer_Waiting);
    CHECK(B.Final(Tb, Two, 1).Status == Answer_Saved);
    A.Report(Ta, Three, 0);
    A2.Report(Ta, Three, 1); // a ticket holds for the address, whatever the port
    CHECK(B.Final(Tb, Three, 2).Status == Answer_Saved);
    A.Report(Ta, Four, 0);
    B.Report(Tb, Four, 1);
    C.Report(Tc, Four, 2);
    CHECK(D.Final(Tc, Four, 3).Status == Answer_Saved);
    for (const REPORT & Report : {Two, Three, Four})
    {
        World.Expected[KeyOf(Report)] = Report;
    }
    // One home only
    Four = Match(4);
    A.Report(Ta, Four, 0);
    A2.Report(Ta, Four, 1);
    A.Report(Ta, Four, 2);
    REPORT_ANSWER Answer = A2.Report(Ta, Four, 3);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_SameAddress);
    // Somebody else's ticket
    Answer = B.Report(Ta, Match(2), 1);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
    // A ticket lives 600 seconds, also across a restart
    Server.Control->ClockOffsetMs = 595000;
    CHECK(Server.StopCleanly() && Server.Start());
    Two = Match(2);
    CHECK(A.Report(Ta, Two, 0).Status == Answer_Waiting);
    Server.Control->ClockOffsetMs = 700000;
    Answer = B.Report(Tb, Two, 1);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
    CHECK(B.Ticket(Tb));
    CHECK(B.Final(Tb, Two, 1).Status == Answer_Saved);
    World.Expected[KeyOf(Two)] = Two;
    // The silent player: discarded after ten minutes, and stays so
    CHECK(A.Ticket(Ta));
    Two = Match(2);
    CHECK(A.Report(Ta, Two, 0).Status == Answer_Waiting);
    Server.Control->ClockOffsetMs += 601000;
    CHECK(Server.WaitLog("no report for port 2 within 10 minutes"));
    CHECK(A.Ticket(Ta) && B.Ticket(Tb));
    Answer = B.Report(Tb, Two, 1);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Silent);
    // 120 stored results an hour from one address. The clock goes on a
    // minute after every 15, for the limit on reports a minute.
    int Saved = 0;
    Server.Control->ClockOffsetMs += 3700000;
    CHECK(A.Ticket(Ta) && B.Ticket(Tb));
    for (int i = 0; i < 121; i++)
    {
        if (i % 15 == 14)
        {
            Server.Control->ClockOffsetMs += 61000;
        }
        Two = Match(2);
        A.Report(Ta, Two, 0);
        // One at a time to the disk: more than 16 unfinished results from
        // one address are put off ("busy")
        Answer = B.Final(Tb, Two, 1);
        if (Answer.Status == Answer_Saved)
        {
            World.Expected[KeyOf(Two)] = Two;
            Saved++;
        }
    }
    CHECK(Saved == 120 && Answer.Status == Answer_Refused && Answer.Reason == Reason_TooMany);
    Server.Control->ClockOffsetMs += 3600000;
    CHECK(A.Ticket(Ta) && B.Ticket(Tb));
    Two = Match(2);
    A.Report(Ta, Two, 0);
    CHECK(B.Final(Tb, Two, 1).Status == Answer_Saved);
    World.Expected[KeyOf(Two)] = Two;
    // The clock is set back a day: players get new tickets, order still by seq
    Server.Control->ClockOffsetMs -= 86400000;
    Answer = A.Report(Ta, Match(2), 0);
    CHECK(Answer.Status == Answer_Refused && Answer.Reason == Reason_Ticket);
    CHECK(A.Ticket(Ta) && B.Ticket(Tb));
    Two = Match(2);
    A.Report(Ta, Two, 0);
    CHECK(B.Final(Tb, Two, 1).Status == Answer_Saved);
    World.Expected[KeyOf(Two)] = Two;
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, "after the clock was moved about");
    CHECK(Server.StopCleanly());
    printf("  %zu results stored under the real two-address rule\n", World.Records.size());
}

static WORLD Known(const WORLD & From, int Boards)
{
    WORLD World = From;
    World.Boards = Boards;
    return World;
}

// E: the next version of the server (one more board, higher protocol
// numbers), then back to this one, then forward again
static void PhaseUpgrade(const WORLD & Base, const std::string & BaseDir)
{
    printf("E. This version, the next version with an eleventh board, and back\n");
    std::string Dir = NewDir("upgrade"), Out;
    CopyDir(BaseDir, Dir);
    WORLD World = Base;
    SERVER Now(g_ServerBin, Dir), Next(g_NextServerBin, Dir);

    // Newer apps can report the eleventh board before the server knows it
    CHECK(Now.Start());
    WORLD Eleven = Known(World, 11);
    std::vector<PLAN> Plans = GoodPlans(Eleven, 5, 11);
    RunPlans(Now, World, Plans);
    ReadWorld(World, Dir);
    CompareWith(World, Now, "with results for a board this version doesn't know");
    BOARDS Before, After;
    CHECK(FetchBoards(Now, Before));
    CHECK(Now.StopCleanly());

    CHECK(Shell("'" + g_NextServerBin + "' --check-scores '" + Dir + "'") == 0);
    CHECK(Next.Start() && Has(Next.Log(), "Leaderboard on"));
    CHECK(Next.Journal() == World.Text); // reading an old file doesn't rewrite it
    CHECK(FetchBoards(Next, After) && After.Boards.size() == 11);
    for (size_t i = 0; i < 10 && i < After.Boards.size(); i++)
    {
        CHECK(RowsText(After.Boards[i].Rows) == RowsText(Before.Boards[i].Rows));
    }
    CHECK(After.Boards.size() == 11 && After.Boards[10].Board == 11 && !After.Boards[10].Rows.empty());
    World = Known(World, 11);
    ReadWorld(World, Dir);
    CompareWith(World, Next, "right after the update");
    for (int i = 0; i < 4; i++)
    {
        Plans = GoodPlans(World, 25, i % 2 == 0 ? 0 : 11);
        RunPlans(Next, World, Plans);
    }
    ReadWorld(World, Dir);
    CompareWith(World, Next, "after the next version wrote results");
    CHECK(Next.StopCleanly());

    // The update is taken back
    std::string Written = World.Text;
    CHECK(Shell("'" + g_ServerBin + "' --check-scores '" + Dir + "'", &Out) == 0 && Has(Out, "for boards or rules versions this build does not rank"));
    CHECK(Now.Start() && Has(Now.Log(), "Leaderboard on"));
    World = Known(World, 10);
    ReadWorld(World, Dir);
    CHECK(World.Text == Written);
    CompareWith(World, Now, "after going back to this version");
    Eleven = Known(World, 11);
    Plans = GoodPlans(Eleven, 30);
    RunPlans(Now, World, Plans);
    ReadWorld(World, Dir);
    CompareWith(World, Now, "after this version wrote behind the next one");
    CHECK(Now.StopCleanly());

    // And forward again: the eleventh board lost nothing
    CHECK(Next.Start());
    World = Known(World, 11);
    ReadWorld(World, Dir);
    CompareWith(World, Next, "after the second update");
    size_t OnEleven = 0;
    for (const Ref::RECORD & Record : World.Records)
    {
        OnEleven += Record.Board == 11 ? 1 : 0;
    }
    CHECK(Next.StopCleanly());
    printf("  ten boards the same in both versions; %zu results on the eleventh survived going back and forth\n", OnEleven);

    // Records and fields only a later version writes
    auto Line = [](const std::string & Body) {
        uint8_t Hash[32];
        Ref::Sha256(Body, Hash);
        return Body + " c=" + Ref::Hex(Hash, 4) + "\n";
    };
    World = Known(World, 10);
    uint64_t Seq = World.Records.back().Seq;
    std::string Text = World.Text + Line("X seq=" + std::to_string(Seq + 1) + " note=later");
    REPORT Later = GoodReport(World);
    Ref::RECORD Copy = World.Records.back();
    std::string Body = "R seq=" + std::to_string(Seq + 2) + " t=" + std::to_string(Copy.Time) + " match=" + Ref::Hex(Later.MatchId, 32) + " tick=" + std::to_string(Later.ScoreTick) +
                       " game=1 board=3 rules=1 round=3000 ctick=5430 chash=0123456789abcdef conn=3 human=3 app=9 rom=NEW region=eu p1=Ana:99:00000001 p2=Ben:98:00000002 p5=Cyd:97:00000003 medal=gold";
    Text += Line(Body);
    WriteFile(Dir + "/scores.journal", Text);
    CHECK(Now.Start() && Has(Now.Log(), "Leaderboard on"));
    BOARDS Boards;
    CHECK(FetchBoards(Now, Boards) && Boards.Boards.size() == 10);
    CHECK(TryOne(Now, GoodReport(World)).State == CScoreClient::Report_Saved);
    CHECK(Now.StopCleanly());
    std::string Grown = Now.Journal();
    CHECK(Grown.compare(0, Text.size(), Text) == 0 && Has(Grown.substr(Text.size()), "R seq=" + std::to_string(Seq + 3) + " "));
}

// The updater and backup scripts with the real server programs. systemctl is
// a stand-in that passes SIGHUP on to the server whose process id is in a file.
struct OPS
{
    std::string Dir, Data, Env, PidFile;
    explicit OPS(const std::string & Name) :
        Dir(NewDir(Name))
    {
        for (const char * Sub : {"data", "etc", "state", "stub", "bin"})
        {
            mkdir((Dir + "/" + Sub).c_str(), 0700);
        }
        Data = Dir + "/data";
        PidFile = Dir + "/pid";
        WriteFile(Dir + "/stub/systemctl", "#!/bin/sh\necho \"$*\" >> '" + Dir + "/systemctl.log'\nPid=$(cat '" + PidFile + "' 2>/dev/null)\n[ -n \"$Pid\" ] || exit 3\ncase \"$1\" in kill) kill -HUP \"$Pid\" ;; esac\n");
        WriteFile(Dir + "/stub/backup", "#!/bin/sh\nexec sh '" + g_OpsDir + "/rollback-n64-backup.sh' \"$@\"\n");
        CHECK(Shell("chmod 755 '" + Dir + "/stub/systemctl' '" + Dir + "/stub/backup'") == 0);
        Env = "env PATH='" + Dir + "/stub':\"$PATH\" RN64_DIR='" + Dir + "/opt' RN64_DATA='" + Data + "' RN64_ETC='" + Dir + "/etc' RN64_STATE='" + Dir + "/state' RN64_SERVER='" + Dir +
              "/bin/server' RN64_BACKUP='" + Dir + "/stub/backup' ";
    }
    int Run(const std::string & Script, const std::string & Args, std::string * Out = nullptr)
    {
        return Shell(Env + "sh '" + g_OpsDir + "/rollback-n64-" + Script + ".sh' " + Args, Out);
    }
};

static void PhaseUpdater(const WORLD & Base, const std::string & BaseDir)
{
    printf("E2. The nightly updater with real server programs\n");
    OPS Ops("updater");
    CopyDir(BaseDir, Ops.Data);
    std::string Origin = Ops.Dir + "/origin", Out;
    // The new build is prepared already: "building" it is copying it
    CHECK(Shell("mkdir -p '" + Origin + "/Source/NetplayServer' '" + Ops.Dir + "/opt'") == 0);
    auto Publish = [&](const std::string & Program, const std::string & Note) {
        WriteFile(Origin + "/Source/NetplayServer/build.sh", "#!/bin/sh\n# " + Note + "\ncp '" + Program + "' \"$(dirname \"$0\")/netplay-server\"\n");
        CHECK(Shell("cd '" + Origin + "' && git init -q . && git add -A && git -c user.name=t -c user.email=t@example.invalid -c commit.gpgsign=false commit -q -m '" + Note + "'", &Out) == 0);
    };
    auto Installed = [&](const std::string & Program) { return Shell("cmp -s '" + Ops.Dir + "/bin/server' '" + Program + "'") == 0; };
    Publish(g_ServerBin, "one");
    CHECK(Shell("git clone -q '" + Origin + "' '" + Ops.Dir + "/opt/src'") == 0);
    CHECK(Ops.Run("update", "", &Out) == 0 && Installed(g_ServerBin));

    // The next version, but the journal is damaged: the old program stays
    std::string Damaged = Base.Text;
    size_t At = Damaged.find(" board=", Damaged.size() / 2);
    Damaged[At + 7] = Damaged[At + 7] == '9' ? '8' : '9';
    WriteFile(Ops.Data + "/scores.journal", Damaged);
    Publish(g_NextServerBin, "two");
    for (int i = 0; i < 2; i++)
    {
        CHECK(Ops.Run("update", "", &Out) == 0);
        CHECK(Has(Out, "held back") && Has(Out, "is damaged"));
        CHECK(Installed(g_ServerBin) && ReadFile(Ops.Data + "/scores.journal") == Damaged);
    }
    CHECK(!Has(ReadFile(Ops.Dir + "/systemctl.log"), "restart"));
    // Mended: the held update goes in by itself, after a dated copy
    WriteFile(Ops.Data + "/scores.journal", Base.Text);
    CHECK(Shell("rm -rf '" + Ops.Data + "/backups'") == 0);
    CHECK(Ops.Run("update", "", &Out) == 0 && Installed(g_NextServerBin));
    CHECK(Shell("gzip -dc '" + Ops.Data + "'/backups/scores-*.journal.gz", &Out) == 0 && Out == Base.Text);
    CHECK(ReadFile(Ops.Data + "/scores.journal") == Base.Text);
    // A program that crashes in the check is held back as well
    WriteFile(Ops.Dir + "/crasher", "#!/bin/sh\nkill -SEGV $$\n");
    CHECK(Shell("chmod 755 '" + Ops.Dir + "/crasher'") == 0);
    Publish(Ops.Dir + "/crasher", "three");
    CHECK(Ops.Run("update", "", &Out) == 0 && Has(Out, "held back") && Installed(g_NextServerBin));
    printf("  held back twice on a damaged file and once on a crashing build, installed once mended\n");
}

static void PhaseBackup(const WORLD & Base, const std::string & BaseDir)
{
    printf("F. Backup, removals, restore on a new machine\n");
    OPS Ops("backup");
    CopyDir(BaseDir, Ops.Data);
    std::string Out, Remote = Ops.Dir + "/remote.git";
    CHECK(Shell("git init -q --bare '" + Remote + "' && cp '" + g_ServerBin + "' '" + Ops.Dir + "/bin/server'") == 0);
    std::string Conf = "BACKUP_REPO=" + Remote + "\nBACKUP_NAME=backup-test\nBACKUP_EMAIL=backup-test@users.noreply.github.com\n";
    WriteFile(Ops.Dir + "/etc/backup.conf", Conf);
    WORLD World = Base;
    SERVER Server(g_ServerBin, Ops.Data);
    CHECK(Server.Start());
    WriteFile(Ops.PidFile, std::to_string(Server.Pid));
    CHECK(Ops.Run("backup", "test", &Out) == 0 && Has(Out, "SUCCESS"));
    CHECK(Shell("git --git-dir='" + Remote + "' show main:scores.journal", &Out) == 0 && Out == World.Text);

    // One whole result, one nickname everywhere (entry by entry), one source
    int Removed = 0;
    auto Void = [&](const std::string & Args) {
        size_t Reloads = 0;
        std::string Log = Server.Log();
        for (size_t At = Log.find("re-read moderation.txt"); At != std::string::npos; At = Log.find("re-read moderation.txt", At + 1))
        {
            Reloads++;
        }
        CHECK(Ops.Run("void", Args, &Out) == 0 && Has(Out, "the boards are updated"));
        Removed++;
        for (int i = 0; i < 1000; i++, SleepMs(2))
        {
            Log = Server.Log();
            size_t Now = 0;
            for (size_t At = Log.find("re-read moderation.txt"); At != std::string::npos; At = Log.find("re-read moderation.txt", At + 1))
            {
                Now++;
            }
            if (Now > Reloads)
            {
                return;
            }
        }
        CHECK(!"the server did not read moderation.txt again");
    };
    ReadWorld(World, Ops.Data);
    Ref::PLACE Best = World.Top[6][0];
    World.Removed.Results.insert(Best.Seq);
    Void("seq=" + std::to_string(Best.Seq));
    ReadWorld(World, Ops.Data);
    CompareWith(World, Server, "after one result was removed");
    std::string Nick = World.Top[1][0].Lower;
    for (int Again = 0; Again < 200; Again++)
    {
        // As the operator would: remove the entry that shows until none does
        const Ref::PLACE * Shown = nullptr;
        for (int Board = 1; Board <= 10; Board++)
        {
            for (const Ref::PLACE & Place : World.Top[Board])
            {
                Shown = Place.Lower == Nick ? &Place : Shown;
            }
        }
        if (Shown == nullptr)
        {
            break;
        }
        for (const Ref::RECORD & Record : World.Records)
        {
            for (const Ref::PLAYER & Player : Record.Players)
            {
                if (Record.Seq == Shown->Seq && Ref::Lower(Player.Name) == Nick)
                {
                    World.Removed.Entries.insert(std::make_pair(Record.Seq, Player.Port));
                    Void("seq=" + std::to_string(Record.Seq) + " port=" + std::to_string(Player.Port));
                }
            }
        }
        ReadWorld(World, Ops.Data);
    }
    CompareWith(World, Server, "after one nickname was removed");
    CHECK(!Has(PlacesText(World.Top[1]), Nick));
    std::string Source;
    Best = World.Top[9][0];
    for (const Ref::RECORD & Record : World.Records)
    {
        for (const Ref::PLAYER & Player : Record.Players)
        {
            Source = Record.Seq == Best.Seq && Player.Name == Best.Name ? Player.Source : Source;
        }
    }
    World.Removed.Sources.insert(Source);
    Void("src=" + Source);
    ReadWorld(World, Ops.Data);
    CompareWith(World, Server, "after one source was removed");
    // New results go on, removed ones stay away over a restart and a kill
    CheckWorks(World, Server, "results after removals");
    CHECK(Server.StopCleanly() && Server.Start());
    CompareWith(World, Server, "after a restart with removals");
    Server.Stop(SIGKILL);
    CHECK(Server.Start());
    CompareWith(World, Server, "after a kill with removals");
    WriteFile(Ops.PidFile, std::to_string(Server.Pid));
    CHECK(Ops.Run("backup", "nightly", &Out) == 0 && Has(Out, "Pushed"));
    // While results are being written, a backup holds whole lines only
    std::vector<PLAN> Plans = GoodPlans(World, 60);
    int Backups = 0;
    RunPlans(
        Server, World, Plans, [&] {
            if (Backups < 3)
            {
                Backups++;
                CHECK(Ops.Run("backup", "nightly", &Out) == 0);
                CHECK(Shell("git --git-dir='" + Remote + "' show main:scores.journal", &Out) == 0);
                std::vector<Ref::RECORD> Part;
                std::string Error;
                CHECK(Ref::ReadJournalText(Out, Part, Error));
            }
        },
        5);
    ReadWorld(World, Ops.Data);
    CHECK(Ops.Run("backup", "nightly", &Out) == 0);

    // The machine is gone. A new one has only the scripts, the repository
    // and an empty data folder.
    Server.Stop(SIGKILL);
    CHECK(Shell("rm -rf '" + Ops.Data + "'") == 0);
    OPS Fresh("fresh-machine");
    WriteFile(Fresh.Dir + "/etc/backup.conf", Conf);
    CHECK(Shell("cp '" + g_ServerBin + "' '" + Fresh.Dir + "/bin/server'") == 0);
    CHECK(Fresh.Run("backup", "restore", &Out) == 0 && Has(Out, "Restored"));
    CHECK(ReadFile(Fresh.Data + "/scores.journal") == World.Text && !Exists(Fresh.Data + "/ticket.key"));
    SERVER New(g_ServerBin, Fresh.Data);
    CHECK(New.Start() && Has(New.Log(), "Leaderboard on"));
    ReadWorld(World, Fresh.Data);
    CompareWith(World, New, "on the restored machine");
    CheckWorks(World, New, "new results on the restored machine");
    WriteFile(Fresh.PidFile, std::to_string(New.Pid));
    CHECK(Fresh.Run("backup", "nightly", &Out) == 0 && Has(Out, "Pushed"));
    CHECK(New.StopCleanly());
    // A restore from one of the dated copies, as the document describes it
    CHECK(Shell("cd '" + Fresh.Data + "' && gunzip -c backups/scores-*.journal.gz > scores.journal") == 0);
    CHECK(New.Start());
    CompareWith(World, New, "from the dated copy");
    CHECK(New.StopCleanly());
    printf("  %d removals; boards equal on the restored machine (%zu results)\n", Removed, World.Records.size());
}

// G: thirty apps at once, on a normal clock, then nonsense packets
static void PhaseLoad(const std::string & Bin, bool Checked)
{
    printf("G. 30 players at once%s\n", Checked ? ", server built with memory and undefined-behaviour checks" : "");
    WORLD World;
    SERVER Server(Bin, NewDir("load"));
    CHECK(Server.Start());
    double WorstBoards = 0, WorstSaved = 0, WorstMatch = 0;
    long Kb = 0;
    const int Rounds = 30;
    for (int Round = 0; Round < Rounds; Round++)
    {
        World.Progress = Round / (double)Rounds;
        std::vector<CLIENT> Clients;
        double Begin = RealMs();
        for (int i = 0; i < 30; i++)
        {
            Clients.push_back(NewClient(Server));
            Clients.back()->RequestBoards(1);
        }
        auto RunAll = [&](const std::function<bool()> & Over) {
            for (double Until = RealMs() + 10000; RealMs() < Until && !Over(); SleepMs(1))
            {
                for (CLIENT & Client : Clients)
                {
                    Client->Poll();
                }
            }
        };
        RunAll([&] {
            return std::all_of(Clients.begin(), Clients.end(), [](const CLIENT & Client) { return Client->BoardsState() == CScoreClient::Boards_Ready; });
        });
        for (CLIENT & Client : Clients)
        {
            CHECK(Client->BoardsState() == CScoreClient::Boards_Ready);
        }
        WorstBoards = std::max(WorstBoards, RealMs() - Begin);
        // Matches of 2, 3 and 4 until all thirty play
        std::vector<std::pair<CLIENT, uint32_t>> Handles;
        for (size_t At = 0; At < Clients.size();)
        {
            size_t Players = std::min<size_t>(2 + At % 3, Clients.size() - At);
            if (Clients.size() - At - Players == 1)
            {
                Players += Players < 4 ? 1 : -1;
            }
            PLAN Plan;
            do
            {
                Plan = GoodPlans(World, 1)[0];
            } while (PortCount(Plan.Report.ConnectedMask) != Players);
            Account(World, Plan);
            for (int Port = 0; Port < 4; Port++)
            {
                if ((Plan.Report.ConnectedMask >> Port) & 1)
                {
                    Plan.Report.OwnPort = (uint8_t)Port;
                    Handles.push_back(std::make_pair(Clients[At], Clients[At]->Submit(Plan.Report)));
                    At++;
                }
            }
        }
        Begin = RealMs();
        RunAll([&] {
            return std::all_of(Handles.begin(), Handles.end(), [](const std::pair<CLIENT, uint32_t> & Item) { return Item.first->ReportStatus(Item.second).State == CScoreClient::Report_Saved; });
        });
        for (std::pair<CLIENT, uint32_t> & Item : Handles)
        {
            CHECK(Item.first->ReportStatus(Item.second).State == CScoreClient::Report_Saved);
        }
        WorstSaved = std::max(WorstSaved, RealMs() - Begin);
        Begin = RealMs();
        CHECK(Matchmake(Server));
        WorstMatch = std::max(WorstMatch, RealMs() - Begin);
        if (Round == 4)
        {
            Kb = Server.MemoryKb();
        }
    }
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, "after 30 players at once");
    long Grown = Server.MemoryKb() - Kb;
    printf("  %d rounds; slowest: boards for all 30 %.0f ms, all 30 told \"saved\" %.0f ms, matchmaking %.0f ms; memory grew %ld KB\n", Rounds, WorstBoards, WorstSaved, WorstMatch, Grown);
    // The PC running this may be busy, so these are far above the usual
    CHECK(WorstBoards < 5000 && WorstSaved < 5000 && WorstMatch < 3000);
    CHECK(Checked || Grown < 4096);

    // Good packets with changed, missing and extra bytes, and plain noise
    RAW Noise(Server, 0x7F000009);
    TICKET Ticket;
    CHECK(Noise.Ticket(Ticket));
    std::vector<uint8_t> Packet, Answer;
    for (int i = 0; i < 20000; i++)
    {
        switch (Pick(4))
        {
        case 0: EncodeTicketRequest(Packet); break;
        case 1: EncodeBoardRequest(Packet, Ticket, i, (uint16_t)Pick(3)); break;
        case 2: EncodeReport(Packet, Ticket, i, RandomReport(World)); break;
        default:
            Packet.resize(3 + Pick(300));
            for (uint8_t & Byte : Packet)
            {
                Byte = (uint8_t)g_Random();
            }
            Packet[0] = NetplayMatch::Pkt_Scores;
            Packet[1] = NetplayMatch::Version;
            Packet[2] = 0;
            break;
        }
        for (uint32_t Change = Pick(4); Change > 0; Change--)
        {
            Packet[Pick((uint32_t)Packet.size())] = (uint8_t)g_Random();
        }
        Packet.resize(Chance(20) ? Pick(1400) : Packet.size());
        Noise.Send(Packet);
        if (i % 50 == 0)
        {
            while (Noise.Receive(Answer, 1))
            {
            }
        }
        if (i % 2000 == 0)
        {
            // Past the limit per minute. Nonsense still waiting in the server's
            // socket can use up the new minute too, so not only once.
            bool Fresh = false;
            for (int Try = 0; Try < 5 && !Fresh; Try++)
            {
                SleepMs(20);
                Server.Control->ClockOffsetMs += 61000;
                Fresh = Noise.Ticket(Ticket);
            }
            CHECK(Fresh);
        }
    }
    CHECK(Server.Alive());
    ReadWorld(World, Server.Dir);
    CompareWith(World, Server, "after 20000 nonsense packets");
    CHECK(Server.StopCleanly());
    std::string Log = Server.Log();
    CHECK(!Has(Log, "ERROR: ") && !Has(Log, "runtime error"));
    for (int Start = 1; Start <= Server.Starts; Start++)
    {
        CHECK(!Has(ReadFile(Server.LogBase + "-" + std::to_string(Start) + ".txt"), "127.0.0."));
    }
}

int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    g_ServerBin = Env("NETPLAY_SOAK_SERVER");
    g_NextServerBin = Env("NETPLAY_SOAK_NEXT");
    g_AsanServerBin = Env("NETPLAY_SOAK_ASAN");
    g_Shim = Env("NETPLAY_SOAK_SHIM");
    g_OpsDir = Env("NETPLAY_SOAK_OPS");
    g_Root = Env("NETPLAY_SOAK_DIR");
    g_Results = std::max(400, atoi(Env("SOAK_RESULTS", "4000").c_str()));
    g_Crashes = std::max(1, atoi(Env("SOAK_CRASHES", "24").c_str()));
    unsigned long long Seed = strtoull(Env("SOAK_SEED", "20261225").c_str(), nullptr, 10);
    g_Random.seed(Seed);
    // Phases to run by letter, all without an argument
    std::string Only = argc > 1 ? argv[1] : "ABCDEFG";
    if (g_ServerBin.empty() || g_NextServerBin.empty() || g_Shim.empty() || g_OpsDir.empty() || g_Root.empty())
    {
        fprintf(stderr, "Run this through run_score_soak_tests.sh\n");
        return 2;
    }
    uint8_t Hash[32];
    Ref::Sha256("abc", Hash);
    CHECK(Ref::Hex(Hash, 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    printf("Leaderboard soak test: %d matches, %d kills, seed %llu\n", g_Results, g_Crashes, Seed);

    double Began = RealMs(), Last = Began;
    auto Time = [&] {
        printf("  (%.0f s)\n", (RealMs() - Last) / 1000);
        Last = RealMs();
    };
    std::unique_ptr<QUIET> Quiet;
    if (Has(Only, "C"))
    {
        Quiet.reset(new QUIET);
        Quiet->Begin();
    }
    if (Has(Only, "A"))
    {
        PhaseOneByOne();
        Time();
    }
    WORLD World;
    std::string Dir;
    PhaseMatrix(g_ServerBin, Has(Only, "B") ? g_Results : 400, World, Dir);
    Time();
    // The next phases start from a copy of these results; a long run's whole
    // file would only slow them down
    if (g_Results > 6000)
    {
        World = WORLD();
        PhaseMatrix(g_ServerBin, 2000, World, Dir);
        Time();
    }
    if (Has(Only, "C"))
    {
        PhaseVersions();
        Time();
    }
    if (Has(Only, "D"))
    {
        PhaseCrashes();
        PhaseDamage(World, Dir);
        PhaseDisk(World, Dir);
        PhaseClock();
        Time();
    }
    if (Has(Only, "E"))
    {
        PhaseUpgrade(World, Dir);
        PhaseUpdater(World, Dir);
        Time();
    }
    if (Has(Only, "F"))
    {
        PhaseBackup(World, Dir);
        Time();
    }
    if (Has(Only, "G"))
    {
        PhaseLoad(g_ServerBin, false);
        if (!g_AsanServerBin.empty())
        {
            PhaseLoad(g_AsanServerBin, true);
            WORLD Checked;
            std::string CheckedDir;
            PhaseMatrix(g_AsanServerBin, 800, Checked, CheckedDir);
        }
        Time();
    }
    if (Quiet)
    {
        Quiet->End();
        Time();
    }
    printf("%d checks, %d failed, %.0f s\n", g_Checks, g_Failures, (RealMs() - Began) / 1000);
    return g_Failures == 0 ? 0 : 1;
}
