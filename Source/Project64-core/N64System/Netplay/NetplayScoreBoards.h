#pragma once
// The global high-score boards: which minigames have one, what a possible
// score looks like, and how entries are ranked. One table and one set of
// rules shared by the app and the connect-code server, so both always agree
// on what a board is and on who is first.
//
// Ranking: best score first, then the order the server stored the results
// (its seq counter, never a clock), so a later tie always lands below the
// earlier score. Each nickname holds one place per board (compared without
// regard to capitals) with its best score. Two players with the same score
// in the same match are ordered by a hash of the match, so the host's port
// gets no edge.
//
// Board ids are fixed for good: never reused, never renumbered. A board's
// rules version goes up whenever the way its score is read changes; only
// entries with the current rules version are shown.
#include <map>
#include <set>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace NetplayScores
{
enum
{
    Game_MinigameMaster64 = 1, // every version of it shares these boards
    MaxRows = 3,               // places shown per board
    MinNameLength = 3,         // nickname limits, as in the netplay settings
    MaxNameLength = 16,
    TicksPerSecond = 60, // netplay ticks are VI frames (NTSC)
};

// One row of the shared table
struct BOARD_INFO
{
    uint16_t Game;
    uint16_t Board;
    const char * Name;
    uint16_t Rules;      // current rules version
    bool HigherIsBetter; // false for boards scored by time
    uint32_t Lowest;     // lowest and highest possible score
    uint32_t Cap;
    uint32_t Step;          // every score is a multiple of this
    uint32_t ShortestRound; // in ticks, from the round's start to the score tick
};

// The whole table, in board order
const BOARD_INFO * BoardTable(size_t & Count);
// Null for a game or board this build doesn't know
const BOARD_INFO * FindBoard(uint16_t Game, uint16_t Board);
bool KnownGame(uint16_t Game);
// Inside the board's limits: lowest, cap and step
bool ScorePossible(const BOARD_INFO & Info, uint32_t Score);
// 3 to 16 letters and digits (the netplay nickname rule; the restricted-name
// filter is separate)
bool ValidNickname(const std::string & Name);
// ASCII lower case, the form nicknames are compared in
std::string LowerName(const std::string & Name);

// One finished scored minigame, read from game memory on a confirmed tick
struct RESULT
{
    uint16_t Game = 0;                // 1
    uint16_t Board = 0;               // 1..10
    uint16_t Rules = 0;               // rules version of that board
    uint32_t ScoreTick = 0;           // netplay tick the final scores were latched on
    uint32_t RoundTicks = 0;          // ticks from the round's start to ScoreTick (60 per second)
    uint8_t HumanMask = 0;            // bit n = the game marks slot n as human
    uint32_t Score[4] = {0, 0, 0, 0}; // per slot (controller port)
};

// One place on a board. IsNew and TieKey are for rows the app merged in
// itself from the match being played; Time is when the server stored the
// row (seconds since 1970, 0 for a locally merged row).
struct ROW
{
    std::string Name;
    uint32_t Score = 0;
    uint64_t Seq = 0;
    bool IsNew = false;
    uint64_t TieKey = 0;
    uint32_t Time = 0;
};

// At most MaxRows rows, best first
struct BOARD
{
    uint16_t Board = 0;
    uint16_t Rules = 0;
    std::vector<ROW> Rows;
};

// Version is the server seq of the last result that changed any board
struct BOARDS
{
    uint16_t Game = 0;
    uint64_t Version = 0;
    std::vector<BOARD> Boards;
};

// The id every PC in a match works out by itself: SHA-256 of the host's
// certificate fingerprint (as text) and the start seed (little-endian)
void MatchId(const std::string & HostFingerprint, uint32_t Seed, uint8_t Out[32]);

// Same-match tie order: first 8 bytes (big-endian) of
// SHA-256(MatchId[32] | ScoreTick LE32 | Port u8); lowest first.
uint64_t TieKey(const uint8_t MatchId[32], uint32_t ScoreTick, uint8_t Port);

// Local merge by the server's rules: better score first; a tie ranks below
// every older row; one row per nickname compared ignoring ASCII case (a
// better score replaces that nickname's row, a tie or worse leaves the older
// row); rows added by this match with equal score are ordered by TieKey,
// lowest first. Returns the new row's index (0..2) or -1 if it is not in
// the top 3. The first form takes the direction from the table (game 1).
int MergeLocal(BOARD & Board, const std::string & Name, uint32_t Score, uint64_t TieKey);
int MergeLocal(BOARD & Board, const std::string & Name, uint32_t Score, uint64_t TieKey, bool HigherIsBetter);

// One stored score, as the server ranks it
struct ENTRY
{
    std::string Name; // as typed at the time
    uint32_t Score = 0;
    uint64_t Seq = 0;    // the server's counter for the result it came from
    uint64_t TieKey = 0; // orders equal scores from the same result
    uint32_t Time = 0;
};

// The ranking of one board, kept up to date as entries are added. Callers
// add only entries that may be shown (current rules version, allowed name,
// not voided).
class CBoardRank
{
public:
    explicit CBoardRank(bool HigherIsBetter = true);

    // True when the top rows changed. An entry for a nickname that already
    // has an equal or better one changes nothing.
    bool Add(const ENTRY & Entry);
    // Best first, at most Max rows
    void Top(std::vector<ROW> & Out, size_t Max = MaxRows) const;
    size_t Names() const;
    void Clear();

private:
    struct KEY
    {
        uint32_t Score;
        uint64_t Seq, TieKey;
        std::string Lower;
    };
    struct ORDER
    {
        bool Higher;
        bool operator()(const KEY & a, const KEY & b) const;
    };
    static KEY KeyOf(const ENTRY & Entry);

    bool m_Higher;
    std::map<std::string, ENTRY> m_Best; // by lower-case nickname
    std::set<KEY, ORDER> m_Order;
};

// Ranks a whole list at once (any order). Allowed is the name check: an
// entry whose name fails it is hidden and the next one moves up; null
// allows every name.
BOARD RankBoard(uint16_t Board, uint16_t Rules, bool HigherIsBetter, const std::vector<ENTRY> & Entries, bool (*Allowed)(const std::string & Name));
} // namespace NetplayScores
