#include "NetplayScoreStore.h"
#include "NetplayScoreBoards.h"
#include "NetplaySha256.h"
#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <random>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

namespace NetplayScores
{
static const char JournalName[] = "scores.journal";
static const char JournalHeader[] = "RN64SCORES 1\n";

// ---- Small text helpers ----

static bool ParseNumber(const std::string & Text, uint64_t Max, uint64_t & Out)
{
    if (Text.empty() || Text.size() > 20)
    {
        return false;
    }
    uint64_t Value = 0;
    for (size_t i = 0; i < Text.size(); i++)
    {
        if (Text[i] < '0' || Text[i] > '9')
        {
            return false;
        }
        uint64_t Digit = (uint64_t)(Text[i] - '0');
        if (Value > (UINT64_MAX - Digit) / 10)
        {
            return false;
        }
        Value = Value * 10 + Digit;
    }
    Out = Value;
    return Value <= Max;
}

static int HexDigit(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    return -1;
}

// Exactly Size bytes as hex
static bool ParseHexBytes(const std::string & Text, uint8_t * Out, size_t Size)
{
    if (Text.size() != Size * 2)
    {
        return false;
    }
    for (size_t i = 0; i < Size; i++)
    {
        int Hi = HexDigit(Text[i * 2]), Lo = HexDigit(Text[i * 2 + 1]);
        if (Hi < 0 || Lo < 0)
        {
            return false;
        }
        Out[i] = (uint8_t)(Hi * 16 + Lo);
    }
    return true;
}

static bool ParseHex32(const std::string & Text, uint32_t & Out)
{
    uint8_t Bytes[4];
    if (!ParseHexBytes(Text, Bytes, 4))
    {
        return false;
    }
    Out = ((uint32_t)Bytes[0] << 24) | ((uint32_t)Bytes[1] << 16) | ((uint32_t)Bytes[2] << 8) | Bytes[3];
    return true;
}

static std::string Hex32(uint32_t Value)
{
    uint8_t Bytes[4] = {(uint8_t)(Value >> 24), (uint8_t)(Value >> 16), (uint8_t)(Value >> 8), (uint8_t)Value};
    return CNetSha256::Hex(Bytes, 4);
}

static std::vector<std::string> SplitWords(const std::string & Line)
{
    std::vector<std::string> Words;
    size_t At = 0;
    while (At < Line.size())
    {
        size_t End = Line.find(' ', At);
        if (End == std::string::npos)
        {
            End = Line.size();
        }
        if (End > At)
        {
            Words.push_back(Line.substr(At, End - At));
        }
        At = End + 1;
    }
    return Words;
}

static std::string LineChecksum(const std::string & Body)
{
    uint8_t Hash[CNetSha256::HashSize];
    CNetSha256::Hash(Body.data(), Body.size(), Hash);
    return CNetSha256::Hex(Hash, 4);
}

std::string AddLineChecksum(const std::string & Body)
{
    return Body + " c=" + LineChecksum(Body);
}

// ---- Record lines ----

std::string FormatResultLine(const STORED_RESULT & Result)
{
    std::string Line = "R seq=" + std::to_string(Result.Seq) + " t=" + std::to_string(Result.Time) + " match=" + CNetSha256::Hex(Result.MatchId, 32) +
                       " tick=" + std::to_string(Result.ScoreTick) + " game=" + std::to_string(Result.Game) + " board=" + std::to_string(Result.Board) +
                       " rules=" + std::to_string(Result.Rules) + " round=" + std::to_string(Result.RoundTicks) + " ctick=" + std::to_string(Result.CheckTick);
    uint8_t Hash[8];
    for (int i = 0; i < 8; i++)
    {
        Hash[i] = (uint8_t)(Result.CheckHash >> (56 - 8 * i));
    }
    Line += " chash=" + CNetSha256::Hex(Hash, 8) + " conn=" + std::to_string(Result.ConnectedMask) + " human=" + std::to_string(Result.HumanMask) +
            " app=" + std::to_string(Result.AppVersion);
    if (!Result.Rom.empty())
    {
        Line += " rom=" + Result.Rom;
    }
    std::vector<STORED_PLAYER> Players = Result.Players;
    std::sort(Players.begin(), Players.end(), [](const STORED_PLAYER & a, const STORED_PLAYER & b) { return a.Port < b.Port; });
    for (size_t i = 0; i < Players.size(); i++)
    {
        const STORED_PLAYER & Player = Players[i];
        std::string Port = std::to_string(Player.Port + 1);
        if (Player.Human)
        {
            Line += " p" + Port + "=" + Player.Name + ":" + std::to_string(Player.Score) + ":" + Hex32(Player.Source);
        }
        else
        {
            Line += " s" + Port + "=" + Hex32(Player.Source);
        }
    }
    return AddLineChecksum(Line);
}

static bool StoredNameOk(const std::string & Name)
{
    if (Name == "-")
    {
        return true;
    }
    if (Name.empty() || Name.size() > MaxNameLength)
    {
        return false;
    }
    for (size_t i = 0; i < Name.size(); i++)
    {
        char c = Name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
        {
            return false;
        }
    }
    return true;
}

LINE_KIND ParseJournalLine(const std::string & Line, STORED_RESULT & Result, uint64_t & Seq, std::string & Error)
{
    Seq = 0;
    if (Line.find_first_not_of(' ') == std::string::npos)
    {
        return Line_Blank;
    }
    // The checksum is the last field and covers everything before it
    size_t Check = Line.rfind(" c=");
    if (Check == std::string::npos || Line.size() - Check != 3 + 8 || LineChecksum(Line.substr(0, Check)) != Line.substr(Check + 3))
    {
        Error = "bad checksum";
        return Line_Bad;
    }
    std::vector<std::string> Words = SplitWords(Line.substr(0, Check));
    if (Words.empty())
    {
        Error = "empty record";
        return Line_Bad;
    }
    bool IsResult = Words[0] == "R";
    Result = STORED_RESULT();
    bool HaveSeq = false, HaveMatch = false, HaveTick = false, HaveGame = false, HaveBoard = false;
    for (size_t i = 1; i < Words.size(); i++)
    {
        size_t Eq = Words[i].find('=');
        if (Eq == std::string::npos)
        {
            continue; // not a field; kept in the file, skipped here
        }
        std::string Key = Words[i].substr(0, Eq), Value = Words[i].substr(Eq + 1);
        uint64_t Number = 0;
        bool Ok = true;
        if (Key == "seq")
        {
            Ok = ParseNumber(Value, UINT64_MAX, Number) && Number != 0;
            Result.Seq = Seq = Number;
            HaveSeq = Ok;
        }
        else if (!IsResult)
        {
            continue;
        }
        else if (Key == "t")
        {
            Ok = ParseNumber(Value, UINT32_MAX, Number);
            Result.Time = (uint32_t)Number;
        }
        else if (Key == "match")
        {
            Ok = HaveMatch = ParseHexBytes(Value, Result.MatchId, 32);
        }
        else if (Key == "tick")
        {
            Ok = HaveTick = ParseNumber(Value, UINT32_MAX, Number);
            Result.ScoreTick = (uint32_t)Number;
        }
        else if (Key == "game")
        {
            Ok = HaveGame = ParseNumber(Value, UINT16_MAX, Number);
            Result.Game = (uint16_t)Number;
        }
        else if (Key == "board")
        {
            Ok = HaveBoard = ParseNumber(Value, UINT16_MAX, Number);
            Result.Board = (uint16_t)Number;
        }
        else if (Key == "rules")
        {
            Ok = ParseNumber(Value, UINT16_MAX, Number);
            Result.Rules = (uint16_t)Number;
        }
        else if (Key == "round")
        {
            Ok = ParseNumber(Value, UINT32_MAX, Number);
            Result.RoundTicks = (uint32_t)Number;
        }
        else if (Key == "ctick")
        {
            Ok = ParseNumber(Value, UINT32_MAX, Number);
            Result.CheckTick = (uint32_t)Number;
        }
        else if (Key == "chash")
        {
            uint8_t Hash[8];
            Ok = ParseHexBytes(Value, Hash, 8);
            for (int b = 0; Ok && b < 8; b++)
            {
                Result.CheckHash = (Result.CheckHash << 8) | Hash[b];
            }
        }
        else if (Key == "conn")
        {
            Ok = ParseNumber(Value, 15, Number);
            Result.ConnectedMask = (uint8_t)Number;
        }
        else if (Key == "human")
        {
            Ok = ParseNumber(Value, 15, Number);
            Result.HumanMask = (uint8_t)Number;
        }
        else if (Key == "app")
        {
            Ok = ParseNumber(Value, UINT32_MAX, Number);
            Result.AppVersion = (uint32_t)Number;
        }
        else if (Key == "rom")
        {
            Result.Rom = Value;
        }
        else if (Key.size() == 2 && (Key[0] == 'p' || Key[0] == 's') && Key[1] >= '1' && Key[1] <= '4')
        {
            STORED_PLAYER Player;
            Player.Port = (uint8_t)(Key[1] - '1');
            Player.Human = Key[0] == 'p';
            if (Player.Human)
            {
                size_t First = Value.find(':'), Second = Value.rfind(':');
                Ok = First != std::string::npos && Second != First;
                if (Ok)
                {
                    Player.Name = Value.substr(0, First);
                    Ok = StoredNameOk(Player.Name) && ParseNumber(Value.substr(First + 1, Second - First - 1), UINT32_MAX, Number) &&
                         ParseHex32(Value.substr(Second + 1), Player.Source);
                    Player.Score = (uint32_t)Number;
                }
            }
            else
            {
                Ok = ParseHex32(Value, Player.Source);
            }
            Result.Players.push_back(Player);
        }
        // Any other key belongs to a newer build: skipped
        if (!Ok)
        {
            Error = "field " + Key + " can't be read";
            return Line_Bad;
        }
    }
    if (!IsResult)
    {
        return Line_Skipped;
    }
    if (!HaveSeq || !HaveMatch || !HaveTick || !HaveGame || !HaveBoard)
    {
        Error = "a result line lacks seq, match, tick, game or board";
        return Line_Bad;
    }
    return Line_Result;
}

// ---- Moderation ----

void ParseModeration(const std::string & Text, MODERATION & Out)
{
    size_t At = 0, LineNumber = 0;
    while (At < Text.size())
    {
        size_t End = Text.find('\n', At);
        if (End == std::string::npos)
        {
            End = Text.size();
        }
        std::string Line = Text.substr(At, End - At);
        At = End + 1;
        LineNumber++;
        size_t Comment = Line.find('#');
        if (Comment != std::string::npos)
        {
            Line.resize(Comment);
        }
        std::replace(Line.begin(), Line.end(), '\t', ' ');
        std::replace(Line.begin(), Line.end(), '\r', ' ');
        std::vector<std::string> Words = SplitWords(Line);
        if (Words.empty())
        {
            continue;
        }
        bool Ok = Words[0] == "void" && Words.size() >= 2;
        bool HaveSeq = false, HavePort = false, HaveSource = false;
        uint64_t Seq = 0, Port = 0;
        uint32_t Source = 0;
        for (size_t i = 1; Ok && i < Words.size(); i++)
        {
            if (Words[i].compare(0, 4, "seq=") == 0 && !HaveSeq)
            {
                Ok = HaveSeq = ParseNumber(Words[i].substr(4), UINT64_MAX, Seq) && Seq != 0;
            }
            else if (Words[i].compare(0, 5, "port=") == 0 && !HavePort)
            {
                Ok = HavePort = ParseNumber(Words[i].substr(5), 4, Port) && Port >= 1;
            }
            else if (Words[i].compare(0, 4, "src=") == 0 && !HaveSource)
            {
                Ok = HaveSource = ParseHex32(Words[i].substr(4), Source);
            }
            else
            {
                Ok = false;
            }
        }
        // Either one result (or one player's entry in it), or one source
        Ok = Ok && (HaveSeq != HaveSource) && (!HavePort || HaveSeq);
        if (!Ok)
        {
            Out.Warnings.push_back("moderation.txt line " + std::to_string(LineNumber) + " was not understood and is ignored");
            continue;
        }
        if (HaveSource)
        {
            Out.Sources.insert(Source);
        }
        else
        {
            Out.Entries.insert(std::make_pair(Seq, HavePort ? (int)Port - 1 : -1));
        }
    }
}

static bool ReadWholeFile(const std::string & Path, std::string & Out, bool & Exists)
{
    Out.clear();
    FILE * File = fopen(Path.c_str(), "rb");
    if (File == nullptr)
    {
        Exists = errno != ENOENT;
        return false;
    }
    Exists = true;
    char Buffer[65536];
    size_t Got;
    while ((Got = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
    {
        Out.append(Buffer, Got);
    }
    bool Ok = ferror(File) == 0;
    fclose(File);
    return Ok;
}

bool LoadModeration(const std::string & Dir, MODERATION & Out)
{
    Out = MODERATION();
    std::string Text;
    bool Exists = false;
    if (!ReadWholeFile(Dir + "/moderation.txt", Text, Exists))
    {
        return !Exists;
    }
    ParseModeration(Text, Out);
    return true;
}

// ---- Reading the journal ----

void ReadJournal(const std::string & Path, JOURNAL_READ & Out)
{
    Out = JOURNAL_READ();
    std::string Text;
    if (!ReadWholeFile(Path, Text, Out.Exists))
    {
        Out.Problem = Out.Exists ? "the journal can't be read (" + std::string(strerror(errno)) + ")" : "there is no journal";
        return;
    }
    const std::string Header(JournalHeader);
    size_t HeaderEnd = Text.find('\n');
    if (HeaderEnd == std::string::npos)
    {
        // Empty, or cut off while its very first line was written
        if (Header.compare(0, Text.size(), Text) == 0)
        {
            Out.Readable = true;
            Out.CutTail = Text;
            return;
        }
        Out.Problem = "the journal does not start with RN64SCORES";
        return;
    }
    std::string First = Text.substr(0, HeaderEnd);
    uint64_t Format = 0;
    if (First.compare(0, 11, "RN64SCORES ") != 0 || !ParseNumber(First.substr(11), 1000000, Format))
    {
        Out.Problem = "the journal does not start with RN64SCORES";
        return;
    }
    if (Format != JournalFormat)
    {
        Out.Problem = "the journal is format " + std::to_string(Format) + "; this server reads format " + std::to_string((int)JournalFormat);
        return;
    }

    size_t At = HeaderEnd + 1, LineNumber = 1;
    size_t FirstBadAt = 0, FirstBadLine = 0, BadLines = 0, ResultsAtFirstBad = 0, SkippedAtFirstBad = 0;
    uint64_t SeqAtFirstBad = 0;
    bool GoodAfterBad = false;
    std::string FirstError;
    while (At < Text.size())
    {
        size_t End = Text.find('\n', At);
        LineNumber++;
        if (End == std::string::npos)
        {
            // No line end: the write was cut off. Never a stored result,
            // because players are told "saved" only after the whole line
            // and its line end are on disk.
            if (BadLines == 0)
            {
                FirstBadAt = At;
                FirstBadLine = LineNumber;
                ResultsAtFirstBad = Out.Results.size();
                SkippedAtFirstBad = Out.Skipped;
                SeqAtFirstBad = Out.LastSeq;
                FirstError = "cut off";
            }
            BadLines++;
            break;
        }
        STORED_RESULT Result;
        uint64_t Seq = 0;
        std::string Error;
        LINE_KIND Kind = ParseJournalLine(Text.substr(At, End - At), Result, Seq, Error);
        if (Kind == Line_Bad)
        {
            if (BadLines == 0)
            {
                FirstBadAt = At;
                FirstBadLine = LineNumber;
                ResultsAtFirstBad = Out.Results.size();
                SkippedAtFirstBad = Out.Skipped;
                SeqAtFirstBad = Out.LastSeq;
                FirstError = Error;
            }
            BadLines++;
        }
        else if (Kind != Line_Blank)
        {
            GoodAfterBad = GoodAfterBad || BadLines != 0;
            if (Kind == Line_Result)
            {
                Out.Results.push_back(Result);
            }
            else
            {
                Out.Skipped++;
            }
            if (Seq > Out.LastSeq)
            {
                Out.LastSeq = Seq;
            }
        }
        At = End + 1;
    }
    Out.GoodBytes = Text.size();
    if (BadLines == 0)
    {
        Out.Readable = true;
        return;
    }
    if (!GoodAfterBad && BadLines == 1)
    {
        // Only the very last line is damaged: what a crash in the middle
        // of a write leaves behind. It is the cut-off tail. (More than one
        // bad line is real damage: results players were told are saved.)
        Out.Readable = true;
        Out.GoodBytes = FirstBadAt;
        Out.CutTail = Text.substr(FirstBadAt);
        Out.Results.resize(ResultsAtFirstBad);
        Out.Skipped = SkippedAtFirstBad;
        Out.LastSeq = SeqAtFirstBad;
        return;
    }
    Out.BadLines = BadLines;
    Out.FirstBadLine = FirstBadLine;
    Out.Problem = "line " + std::to_string(FirstBadLine) + " of the journal is damaged (" + FirstError + ")" +
                  (BadLines > 1 ? ", and " + std::to_string(BadLines - 1) + " more" : std::string());
}

// ---- The store ----

static bool WriteAll(int Fd, const void * Data, size_t Size)
{
    const char * p = (const char *)Data;
    while (Size > 0)
    {
        ssize_t Wrote = write(Fd, p, Size);
        if (Wrote < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        p += Wrote;
        Size -= (size_t)Wrote;
    }
    return true;
}

static void SyncFolder(const std::string & Dir)
{
    // So a file that was just made is still there after a power cut
    int Fd = open(Dir.c_str(), O_RDONLY);
    if (Fd >= 0)
    {
        fsync(Fd);
        close(Fd);
    }
}

static bool BackupsPresent(const std::string & Dir)
{
    DIR * Folder = opendir((Dir + "/backups").c_str());
    if (Folder == nullptr)
    {
        return false;
    }
    bool Found = false;
    const std::string Tail = ".journal.gz";
    while (struct dirent * Item = readdir(Folder))
    {
        std::string Name = Item->d_name;
        if (Name.compare(0, 7, "scores-") == 0 && Name.size() > Tail.size() && Name.compare(Name.size() - Tail.size(), Tail.size(), Tail) == 0)
        {
            Found = true;
            break;
        }
    }
    closedir(Folder);
    return Found;
}

CScoreStore::CScoreStore() :
    m_State(State_Off),
    m_HasKey(false),
    m_LockFd(-1),
    m_JournalFd(-1),
    m_NextSeq(1),
    m_Stop(false),
    m_Paused(false),
    m_Busy(false),
    m_MinFreeBytes(500ull * 1024 * 1024)
{
    memset(m_Key, 0, sizeof(m_Key));
}

CScoreStore::~CScoreStore()
{
    Close();
}

bool CScoreStore::LoadKey()
{
    std::string Path = m_Dir + "/ticket.key";
    std::string Text;
    bool Exists = false;
    if (ReadWholeFile(Path, Text, Exists))
    {
        while (!Text.empty() && (Text[Text.size() - 1] == '\n' || Text[Text.size() - 1] == '\r' || Text[Text.size() - 1] == ' '))
        {
            Text.resize(Text.size() - 1);
        }
        if (!ParseHexBytes(Text, m_Key, KeySize))
        {
            // Never replaced by itself: a new key would change every
            // source scramble, and "void src=" lines would stop matching
            m_Problem = "ticket.key is not 64 hex digits";
            return false;
        }
        return true;
    }
    if (Exists)
    {
        m_Problem = "ticket.key can't be read (" + std::string(strerror(errno)) + ")";
        return false;
    }
    std::random_device Random; // the system's secure random source
    for (size_t i = 0; i < KeySize; i++)
    {
        m_Key[i] = (uint8_t)Random();
    }
    // Written under another name and renamed, so a crash half way can't
    // leave an empty key file that every later start would trip over
    std::string Temp = Path + ".new";
    unlink(Temp.c_str());
    int Fd = open(Temp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    std::string Line = CNetSha256::Hex(m_Key, KeySize) + "\n";
    bool Written = Fd >= 0 && WriteAll(Fd, Line.data(), Line.size()) && fsync(Fd) == 0;
    if (Fd >= 0)
    {
        close(Fd);
    }
    if (!Written || rename(Temp.c_str(), Path.c_str()) != 0)
    {
        m_Problem = "ticket.key can't be written (" + std::string(strerror(errno)) + ")";
        unlink(Temp.c_str());
        return false;
    }
    SyncFolder(m_Dir);
    m_Log.push_back("leaderboard: made a new ticket.key");
    return true;
}

bool CScoreStore::Open(const std::string & Dir)
{
    Close();
    m_Dir = Dir;
    m_State = State_Off;
    m_Problem.clear();
    m_Results.clear();
    m_NextSeq = 1;
    m_HasKey = false;
    mkdir(Dir.c_str(), 0750); // usually made by the service definition already

    m_LockFd = open((Dir + "/scores.lock").c_str(), O_RDWR | O_CREAT, 0600);
    if (m_LockFd < 0)
    {
        m_Problem = "the data folder " + Dir + " can't be written (" + strerror(errno) + ")";
        return false;
    }
    if (flock(m_LockFd, LOCK_EX | LOCK_NB) != 0)
    {
        m_Problem = "another server is already using the data folder " + Dir;
        close(m_LockFd);
        m_LockFd = -1;
        return false;
    }
    if (!LoadKey())
    {
        return false;
    }
    m_HasKey = true;

    std::string Path = Dir + "/" + JournalName;
    JOURNAL_READ Read;
    ReadJournal(Path, Read);
    if (Read.Exists && !Read.Readable)
    {
        m_Problem = Read.Problem;
        if (Read.BadLines == 0)
        {
            return false; // not a journal this build reads at all
        }
        // Damaged in the middle: what can be read is shown, nothing is written
        m_Results.swap(Read.Results);
        m_State = State_ReadOnly;
        return false;
    }
    bool Fresh = !Read.Exists || Read.GoodBytes == 0;
    if (Fresh && BackupsPresent(Dir))
    {
        // An empty start here would be a silent reset to zero
        m_Problem = "scores.journal is missing but " + Dir + "/backups holds an older one; restore it (or move the backups away) and restart";
        return false;
    }
    if (!Fresh && !Read.CutTail.empty())
    {
        // Copied aside first, then trimmed
        char Stamp[32];
        time_t Now = time(nullptr);
        struct tm Utc;
        gmtime_r(&Now, &Utc);
        strftime(Stamp, sizeof(Stamp), "%Y%m%d-%H%M%S", &Utc);
        std::string Aside;
        int Fd = -1;
        for (int Try = 0; Try < 100 && Fd < 0; Try++)
        {
            Aside = Path + ".cut-" + Stamp + (Try == 0 ? std::string() : "-" + std::to_string(Try));
            Fd = open(Aside.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        }
        bool Copied = Fd >= 0 && WriteAll(Fd, Read.CutTail.data(), Read.CutTail.size()) && fsync(Fd) == 0;
        if (Fd >= 0)
        {
            close(Fd);
        }
        if (!Copied || truncate(Path.c_str(), (off_t)Read.GoodBytes) != 0)
        {
            m_Problem = "the journal's cut-off last line could not be set aside (" + std::string(strerror(errno)) + ")";
            m_Results.swap(Read.Results);
            m_State = State_ReadOnly;
            return false;
        }
        m_Log.push_back("leaderboard: the journal's last line was cut off (a crash or power loss); copied " + std::to_string(Read.CutTail.size()) +
                        " bytes to " + Aside + " and trimmed the journal");
    }
    m_JournalFd = open(Path.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0640);
    if (m_JournalFd < 0)
    {
        m_Problem = "the journal can't be opened for writing (" + std::string(strerror(errno)) + ")";
        m_Results.swap(Read.Results);
        m_State = Read.Exists ? State_ReadOnly : State_Off;
        return false;
    }
    if (Fresh)
    {
        if (ftruncate(m_JournalFd, 0) != 0 || !WriteAll(m_JournalFd, JournalHeader, strlen(JournalHeader)))
        {
            m_Problem = "the journal can't be started (" + std::string(strerror(errno)) + ")";
            close(m_JournalFd);
            m_JournalFd = -1;
            return false;
        }
        m_Log.push_back("leaderboard: started a new, empty journal in " + Dir);
    }
    fsync(m_JournalFd);
    SyncFolder(Dir);
    m_Results.swap(Read.Results);
    m_NextSeq = Read.LastSeq + 1;
    m_State = State_On;
    m_Stop = false;
    m_Writer = std::thread(&CScoreStore::WriterLoop, this);
    return true;
}

void CScoreStore::Close()
{
    if (m_Writer.joinable())
    {
        {
            std::lock_guard<std::mutex> Lock(m_Mutex);
            m_Stop = true;
            m_Paused = false;
        }
        m_Wake.notify_all();
        m_Writer.join();
        std::vector<DONE> Done;
        TakeDone(Done);
    }
    if (m_JournalFd >= 0)
    {
        close(m_JournalFd);
        m_JournalFd = -1;
    }
    if (m_LockFd >= 0)
    {
        close(m_LockFd); // lets go of the lock
        m_LockFd = -1;
    }
    if (m_State == State_On)
    {
        m_State = State_ReadOnly;
    }
}

uint64_t CScoreStore::Append(STORED_RESULT & Result)
{
    if (m_State != State_On)
    {
        return 0;
    }
    Result.Seq = m_NextSeq++;
    WORK Work;
    Work.Result = Result;
    Work.Line = FormatResultLine(Result) + "\n";
    {
        std::lock_guard<std::mutex> Lock(m_Mutex);
        m_Queue.push_back(Work);
    }
    m_Wake.notify_all();
    return Result.Seq;
}

size_t CScoreStore::Queued() const
{
    std::lock_guard<std::mutex> Lock(m_Mutex);
    return m_Queue.size() + (m_Busy ? 1 : 0);
}

void CScoreStore::TakeDone(std::vector<DONE> & Out)
{
    std::deque<FINISHED> Finished;
    {
        std::lock_guard<std::mutex> Lock(m_Mutex);
        Finished.swap(m_Finished);
    }
    for (size_t i = 0; i < Finished.size(); i++)
    {
        DONE Done;
        Done.Seq = Finished[i].Result.Seq;
        Done.Ok = Finished[i].Ok;
        Done.Error = Finished[i].Error;
        if (Done.Ok)
        {
            m_Results.push_back(Finished[i].Result);
        }
        else if (Finished[i].DiskLow)
        {
            m_Log.push_back("LEADERBOARD NOT SAVING: " + Done.Error);
        }
        else if (m_State == State_On)
        {
            m_State = State_ReadOnly;
            m_Problem = Done.Error;
            m_Log.push_back("LEADERBOARD READ-ONLY: " + Done.Error + ". Nothing more is written until the server is restarted.");
        }
        Out.push_back(Done);
    }
}

void CScoreStore::TakeLog(std::vector<std::string> & Out)
{
    Out.insert(Out.end(), m_Log.begin(), m_Log.end());
    m_Log.clear();
}

void CScoreStore::SetMinFreeBytes(uint64_t Bytes)
{
    std::lock_guard<std::mutex> Lock(m_Mutex);
    m_MinFreeBytes = Bytes;
}

void CScoreStore::SetWriterPausedForTest(bool Paused)
{
    {
        std::lock_guard<std::mutex> Lock(m_Mutex);
        m_Paused = Paused;
    }
    m_Wake.notify_all();
}

bool CScoreStore::WriteLine(const std::string & Line, std::string & Error, bool & DiskLow)
{
    uint64_t MinFree;
    {
        std::lock_guard<std::mutex> Lock(m_Mutex);
        MinFree = m_MinFreeBytes;
    }
    struct statvfs Disk;
    if (MinFree != 0 && statvfs(m_Dir.c_str(), &Disk) == 0 && (uint64_t)Disk.f_bavail * (uint64_t)Disk.f_frsize < MinFree)
    {
        DiskLow = true;
        Error = "less than " + std::to_string(MinFree / (1024 * 1024)) + " MB of disk is free";
        return false;
    }
    struct stat Before;
    bool HaveSize = fstat(m_JournalFd, &Before) == 0;
    if (WriteAll(m_JournalFd, Line.data(), Line.size()) && fsync(m_JournalFd) == 0)
    {
        return true;
    }
    Error = "writing the journal failed (" + std::string(strerror(errno)) + ")";
    // Take back a half-written line, so the file stays whole lines only
    if (HaveSize && ftruncate(m_JournalFd, Before.st_size) == 0)
    {
        fsync(m_JournalFd);
    }
    return false;
}

void CScoreStore::WriterLoop()
{
    bool Failed = false;
    for (;;)
    {
        WORK Work;
        {
            std::unique_lock<std::mutex> Lock(m_Mutex);
            m_Busy = false;
            m_Wake.wait(Lock, [this] { return m_Stop || (!m_Paused && !m_Queue.empty()); });
            if (m_Queue.empty())
            {
                return; // stopping, and everything queued is written
            }
            Work = m_Queue.front();
            m_Queue.pop_front();
            m_Busy = true;
        }
        FINISHED Finished;
        Finished.Result = Work.Result;
        Finished.DiskLow = false;
        if (Failed)
        {
            // After a failed write nothing more goes into the file
            Finished.Ok = false;
            Finished.Error = "the journal is read-only after a failed write";
        }
        else
        {
            Finished.Ok = WriteLine(Work.Line, Finished.Error, Finished.DiskLow);
            Failed = !Finished.Ok && !Finished.DiskLow;
        }
        std::lock_guard<std::mutex> Lock(m_Mutex);
        m_Finished.push_back(Finished);
    }
}
} // namespace NetplayScores
