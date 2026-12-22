#pragma once
// Where the connect-code server keeps the leaderboard on disk (server only;
// POSIX file calls, the app never builds this file).
//
// DIR/scores.journal   append-only text. The first line names the format
//                      ("RN64SCORES 1"). Every other line is one record of
//                      key=value fields and ends in c=XXXXXXXX, the first 8
//                      hex digits of the SHA-256 of the line before " c=".
//                      An R line is one agreed result:
//   R seq=7 t=1766400000 match=<64 hex> tick=5400 game=1 board=3 rules=1
//     round=3000 ctick=5430 chash=<16 hex> conn=7 human=3 app=2 rom=MGM64
//     p1=Ana:100:ab12cd34 p2=Ben:90:ef567890 s3=ab12cd34 c=1a2b3c4d
//                      (one line in the file). seq only goes up and decides
//                      which score is older. pN is a human player's entry on
//                      controller port N (1 to 4): name, score and a keyed
//                      scramble of the address the report came from, never
//                      the address. A name of "-" is one the name filter
//                      refused. sN is the scramble for a connected player
//                      whose slot the game played itself. Lines are only
//                      ever added. Keys and record letters this build does
//                      not know are skipped, so an older build can read a
//                      newer file.
// DIR/moderation.txt   removals, written by the operator, never by the
//                      server: "void seq=7", "void seq=7 port=2",
//                      "void src=ab12cd34". # starts a comment.
// DIR/ticket.key       64 hex digits: the secret behind tickets and the
//                      address scramble. Made on first start. Not backed up.
// DIR/scores.lock      held while a server runs, so two servers never write
//                      one journal.
//
// A crash can only cut the last line: on start a cut-off last line is
// copied to DIR/scores.journal.cut-<time> and trimmed. A bad checksum
// anywhere else makes the store read-only, so a damaged file is never
// written to. When the journal is missing but DIR/backups holds a
// scores-*.journal.gz, the store stays off instead of starting empty.
//
// Disk writes and fsync run on a small writer thread, so the server's main
// loop (which also relays game packets) never waits on the disk.
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <stdint.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace NetplayScores
{
enum
{
    JournalFormat = 1,
    KeySize = 32,
};

struct STORED_PLAYER
{
    uint8_t Port = 0; // 0..3 (written as 1..4)
    bool Human = false;
    std::string Name; // "-" when the name filter refused it; empty when not human
    uint32_t Score = 0;
    uint32_t Source = 0; // keyed scramble of the reporting address
};

struct STORED_RESULT
{
    uint64_t Seq = 0;
    uint32_t Time = 0; // seconds since 1970 when it was stored
    uint8_t MatchId[32] = {0};
    uint32_t ScoreTick = 0;
    uint16_t Game = 0, Board = 0, Rules = 0;
    uint32_t RoundTicks = 0, CheckTick = 0;
    uint64_t CheckHash = 0;
    uint8_t ConnectedMask = 0, HumanMask = 0;
    uint32_t AppVersion = 0;
    std::string Rom;
    std::vector<STORED_PLAYER> Players; // every connected port
};

// The record line for a result, checksum included, no line end
std::string FormatResultLine(const STORED_RESULT & Result);
// Adds " c=XXXXXXXX" to a record
std::string AddLineChecksum(const std::string & Body);

enum LINE_KIND
{
    Line_Blank,
    Line_Result,  // an R line; Result is filled in
    Line_Skipped, // a good line with a record letter this build doesn't know
    Line_Bad,     // bad checksum, or an R line with a broken field; Error says which
};
// Seq is the line's seq field when it has one (also for skipped records)
LINE_KIND ParseJournalLine(const std::string & Line, STORED_RESULT & Result, uint64_t & Seq, std::string & Error);

struct MODERATION
{
    // Port -1 voids the whole result
    std::set<std::pair<uint64_t, int>> Entries;
    std::set<uint32_t> Sources;
    std::vector<std::string> Warnings; // lines that were not understood

    bool IsVoid(uint64_t Seq, int Port, uint32_t Source) const
    {
        return Entries.count(std::make_pair(Seq, -1)) != 0 || Entries.count(std::make_pair(Seq, Port)) != 0 || Sources.count(Source) != 0;
    }
};
void ParseModeration(const std::string & Text, MODERATION & Out);
// A missing file is no removals. False when the file exists but can't be read.
bool LoadModeration(const std::string & Dir, MODERATION & Out);

// What reading a journal found
struct JOURNAL_READ
{
    bool Exists = false;
    bool Readable = false;  // the header is one this build reads and no line is damaged (a cut-off last line aside)
    std::string Problem;    // why not, in plain words
    std::vector<STORED_RESULT> Results;
    uint64_t LastSeq = 0;
    size_t Skipped = 0;     // good lines of unknown record kinds
    size_t BadLines = 0;
    size_t FirstBadLine = 0; // line number, from 1
    size_t GoodBytes = 0;    // where a cut-off last line starts (the file's size when there is none)
    std::string CutTail;     // the cut-off last line, if any
};
// Reads without changing anything
void ReadJournal(const std::string & Path, JOURNAL_READ & Out);

class CScoreStore
{
public:
    enum STATE
    {
        State_Off,      // nothing is served and nothing is written
        State_ReadOnly, // boards are served, reports are refused
        State_On,
    };
    struct DONE
    {
        uint64_t Seq;
        bool Ok;
        std::string Error;
    };

    CScoreStore();
    ~CScoreStore();

    // Takes the lock, loads or makes the key, reads the journal (trimming a
    // cut-off last line) and starts the writer. False when the store ends
    // up off; State() and Problem() say more.
    bool Open(const std::string & Dir);
    // Writes what is queued, then stops the writer and lets go of the lock
    void Close();

    STATE State() const
    {
        return m_State;
    }
    const std::string & Problem() const
    {
        return m_Problem;
    }
    const std::string & Dir() const
    {
        return m_Dir;
    }
    bool HasKey() const
    {
        return m_HasKey;
    }
    const uint8_t * Key() const
    {
        return m_Key;
    }
    // Every result on disk, oldest first (results still in the writer's
    // queue are not in here yet)
    const std::vector<STORED_RESULT> & Results() const
    {
        return m_Results;
    }

    // Gives the result the next seq and queues its line for the writer.
    // Returns the seq, or 0 when the store is not writable.
    uint64_t Append(STORED_RESULT & Result);
    // Writes that finished since the last call, in order. A result that was
    // written is in Results() from now on. A failed write makes the store
    // read-only (except when only the free-disk limit refused it).
    void TakeDone(std::vector<DONE> & Out);
    size_t Queued() const;
    // Lines for the server's log
    void TakeLog(std::vector<std::string> & Out);

    // Writing stops when the disk has less free space than this (500 MB)
    void SetMinFreeBytes(uint64_t Bytes);
    // For tests: holds the writer back so "not saved before the flush" can be seen
    void SetWriterPausedForTest(bool Paused);

private:
    CScoreStore(const CScoreStore &);
    CScoreStore & operator=(const CScoreStore &);

    struct WORK
    {
        STORED_RESULT Result;
        std::string Line;
    };

    bool LoadKey();
    void WriterLoop();
    bool WriteLine(const std::string & Line, std::string & Error, bool & DiskLow);

    std::string m_Dir, m_Problem;
    STATE m_State;
    bool m_HasKey;
    uint8_t m_Key[KeySize];
    int m_LockFd, m_JournalFd;
    uint64_t m_NextSeq;
    std::vector<STORED_RESULT> m_Results;
    std::vector<std::string> m_Log;

    // Shared with the writer thread, under m_Mutex
    mutable std::mutex m_Mutex;
    std::condition_variable m_Wake;
    std::deque<WORK> m_Queue;
    struct FINISHED
    {
        STORED_RESULT Result;
        bool Ok, DiskLow;
        std::string Error;
    };
    std::deque<FINISHED> m_Finished;
    bool m_Stop, m_Paused, m_Busy;
    uint64_t m_MinFreeBytes;
    std::thread m_Writer;
};
} // namespace NetplayScores
