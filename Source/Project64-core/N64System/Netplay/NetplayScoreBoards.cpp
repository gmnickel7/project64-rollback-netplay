#include "stdafx.h"

#include "NetplayScoreBoards.h"
#include "NetplaySha256.h"

namespace NetplayScores
{
// Limits are loose starting values measured in a handful of test rounds;
// they live only here, so tightening one needs no change to stored data.
// Delibird's Delivery's step was not measured, so it is 1.
// Barrier Ball ends as soon as one player has 5 points (seen after 37 s
// with random inputs), so its shortest round is far below the others.
static const BOARD_INFO g_Boards[] = {
    {Game_MinigameMaster64, 1, "Gutsy Golbat", 1, true, 0, 99, 1, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 2, "Clear Cut Challenge", 1, true, 0, 100, 1, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 3, "Furret's Frolic", 1, true, 0, 99, 1, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 4, "Barrier Ball", 1, true, 0, 99, 1, 10 * TicksPerSecond},
    {Game_MinigameMaster64, 5, "Egg Emergency", 1, true, 0, 200, 1, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 6, "Delibird's Delivery", 1, true, 0, 30000, 1, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 7, "Eager Eevee", 1, true, 0, 20000, 100, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 8, "Magikarp's Splash", 1, true, 0, 999, 1, 20 * TicksPerSecond},
    {Game_MinigameMaster64, 9, "Sushi-Go-Round", 1, true, 0, 99990, 10, 45 * TicksPerSecond},
    {Game_MinigameMaster64, 10, "Ekans' Hoop Hurl", 1, true, 0, 999, 1, 45 * TicksPerSecond},
};

const BOARD_INFO * BoardTable(size_t & Count)
{
    Count = sizeof(g_Boards) / sizeof(g_Boards[0]);
    return g_Boards;
}

const BOARD_INFO * FindBoard(uint16_t Game, uint16_t Board)
{
    for (size_t i = 0; i < sizeof(g_Boards) / sizeof(g_Boards[0]); i++)
    {
        if (g_Boards[i].Game == Game && g_Boards[i].Board == Board)
        {
            return &g_Boards[i];
        }
    }
    return nullptr;
}

bool KnownGame(uint16_t Game)
{
    for (size_t i = 0; i < sizeof(g_Boards) / sizeof(g_Boards[0]); i++)
    {
        if (g_Boards[i].Game == Game)
        {
            return true;
        }
    }
    return false;
}

bool ScorePossible(const BOARD_INFO & Info, uint32_t Score)
{
    return Score >= Info.Lowest && Score <= Info.Cap && (Info.Step <= 1 || Score % Info.Step == 0);
}

bool ValidNickname(const std::string & Name)
{
    if (Name.size() < MinNameLength || Name.size() > MaxNameLength)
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

std::string LowerName(const std::string & Name)
{
    std::string Lower = Name;
    for (size_t i = 0; i < Lower.size(); i++)
    {
        if (Lower[i] >= 'A' && Lower[i] <= 'Z')
        {
            Lower[i] = (char)(Lower[i] - 'A' + 'a');
        }
    }
    return Lower;
}

void MatchId(const std::string & HostFingerprint, uint32_t Seed, uint8_t Out[32])
{
    uint8_t SeedBytes[4] = {(uint8_t)Seed, (uint8_t)(Seed >> 8), (uint8_t)(Seed >> 16), (uint8_t)(Seed >> 24)};
    CNetSha256 Sha;
    Sha.Update(HostFingerprint.data(), HostFingerprint.size());
    Sha.Update(SeedBytes, sizeof(SeedBytes));
    Sha.Final(Out);
}

uint64_t TieKey(const uint8_t MatchId[32], uint32_t ScoreTick, uint8_t Port)
{
    uint8_t Tail[5] = {(uint8_t)ScoreTick, (uint8_t)(ScoreTick >> 8), (uint8_t)(ScoreTick >> 16), (uint8_t)(ScoreTick >> 24), Port};
    uint8_t Hash[CNetSha256::HashSize];
    CNetSha256 Sha;
    Sha.Update(MatchId, 32);
    Sha.Update(Tail, sizeof(Tail));
    Sha.Final(Hash);
    uint64_t Key = 0;
    for (int i = 0; i < 8; i++)
    {
        Key = (Key << 8) | Hash[i];
    }
    return Key;
}

static bool ScoreBeats(uint32_t a, uint32_t b, bool HigherIsBetter)
{
    return HigherIsBetter ? a > b : a < b;
}

int MergeLocal(BOARD & Board, const std::string & Name, uint32_t Score, uint64_t TieKey)
{
    const BOARD_INFO * Info = FindBoard(Game_MinigameMaster64, Board.Board);
    return MergeLocal(Board, Name, Score, TieKey, Info == nullptr || Info->HigherIsBetter);
}

int MergeLocal(BOARD & Board, const std::string & Name, uint32_t Score, uint64_t TieKey, bool HigherIsBetter)
{
    std::string Lower = LowerName(Name);
    for (size_t i = 0; i < Board.Rows.size(); i++)
    {
        if (LowerName(Board.Rows[i].Name) != Lower)
        {
            continue;
        }
        if (!ScoreBeats(Score, Board.Rows[i].Score, HigherIsBetter))
        {
            return -1; // a tie or worse leaves this nickname's older row
        }
        Board.Rows.erase(Board.Rows.begin() + i);
        break;
    }
    // Below every row with a better score, below every older row with the
    // same score, and among this match's rows with the same score by TieKey
    size_t At = 0;
    while (At < Board.Rows.size())
    {
        const ROW & Row = Board.Rows[At];
        bool Above = ScoreBeats(Row.Score, Score, HigherIsBetter) || (Row.Score == Score && (!Row.IsNew || Row.TieKey <= TieKey));
        if (!Above)
        {
            break;
        }
        At++;
    }
    if (At >= MaxRows)
    {
        return -1;
    }
    ROW Row;
    Row.Name = Name;
    Row.Score = Score;
    Row.IsNew = true;
    Row.TieKey = TieKey;
    Board.Rows.insert(Board.Rows.begin() + At, Row);
    if (Board.Rows.size() > MaxRows)
    {
        Board.Rows.resize(MaxRows);
    }
    return (int)At;
}

CBoardRank::CBoardRank(bool HigherIsBetter) :
    m_Higher(HigherIsBetter),
    m_Order(ORDER{HigherIsBetter})
{
}

bool CBoardRank::ORDER::operator()(const KEY & a, const KEY & b) const
{
    if (a.Score != b.Score)
    {
        return Higher ? a.Score > b.Score : a.Score < b.Score;
    }
    if (a.Seq != b.Seq)
    {
        return a.Seq < b.Seq;
    }
    if (a.TieKey != b.TieKey)
    {
        return a.TieKey < b.TieKey;
    }
    return a.Lower < b.Lower;
}

CBoardRank::KEY CBoardRank::KeyOf(const ENTRY & Entry)
{
    KEY Key;
    Key.Score = Entry.Score;
    Key.Seq = Entry.Seq;
    Key.TieKey = Entry.TieKey;
    Key.Lower = LowerName(Entry.Name);
    return Key;
}

bool CBoardRank::Add(const ENTRY & Entry)
{
    KEY Key = KeyOf(Entry);
    std::map<std::string, ENTRY>::iterator Have = m_Best.find(Key.Lower);
    if (Have != m_Best.end())
    {
        // Results arrive in seq order, so an equal score here is a later
        // one and never displaces the older entry
        if (!m_Order.key_comp()(Key, KeyOf(Have->second)))
        {
            return false;
        }
        m_Order.erase(KeyOf(Have->second));
        Have->second = Entry;
    }
    else
    {
        m_Best[Key.Lower] = Entry;
    }
    std::set<KEY, ORDER>::iterator At = m_Order.insert(Key).first;
    size_t Place = 0;
    for (std::set<KEY, ORDER>::iterator i = m_Order.begin(); i != At && Place < MaxRows; ++i)
    {
        Place++;
    }
    return Place < MaxRows;
}

void CBoardRank::Top(std::vector<ROW> & Out, size_t Max) const
{
    Out.clear();
    for (std::set<KEY, ORDER>::const_iterator i = m_Order.begin(); i != m_Order.end() && Out.size() < Max; ++i)
    {
        const ENTRY & Entry = m_Best.find(i->Lower)->second;
        ROW Row;
        Row.Name = Entry.Name;
        Row.Score = Entry.Score;
        Row.Seq = Entry.Seq;
        Row.TieKey = Entry.TieKey;
        Row.Time = Entry.Time;
        Out.push_back(Row);
    }
}

size_t CBoardRank::Names() const
{
    return m_Best.size();
}

void CBoardRank::Clear()
{
    m_Best.clear();
    m_Order.clear();
}

BOARD RankBoard(uint16_t Board, uint16_t Rules, bool HigherIsBetter, const std::vector<ENTRY> & Entries, bool (*Allowed)(const std::string & Name))
{
    CBoardRank Rank(HigherIsBetter);
    for (size_t i = 0; i < Entries.size(); i++)
    {
        if (Allowed == nullptr || Allowed(Entries[i].Name))
        {
            Rank.Add(Entries[i]);
        }
    }
    BOARD Out;
    Out.Board = Board;
    Out.Rules = Rules;
    Rank.Top(Out.Rows);
    return Out;
}
} // namespace NetplayScores
