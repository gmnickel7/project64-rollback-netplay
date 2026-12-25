// Replays recordings of the real game's memory through the score reader:
//   sh Source/Project64-core/N64System/Netplay/Tests/run_score_replay.sh TRACE...
// No recording is kept in the repository (they hold pieces of game data), so
// this is a tool for whoever has made some, not part of the usual tests.
//
// Recording: run the game in any emulator that gives you its RDRAM once per
// frame. Build this file as a library (the runner does it with RECORDER=FILE),
// load that and call, on the same thread:
//   score_trace_open("out.trace")
//   score_trace_tick(Rdram, Tick)   every frame, Tick counting up by one;
//                                   Rdram: 8 MB, 32-bit words in the PC's order
//   score_trace_close()
// A trace holds, for each tick, the 256-byte blocks the reader looks at that
// changed since the tick before, and what the reader saw at the time.
//
// Checked for every trace: the reader still sees the same thing on every
// tick, in both byte orders; scores do not move once a result was taken; the
// app's own class gives the same results when ticks are guessed wrong, rolled
// back and run again; a player who comes back in the middle of a round, or
// while its result is up, takes the same results as the others afterwards.
// The results are printed, to compare them with the screen.
#include "NetplayHighScores.h"
#include <algorithm>
#include <map>
#include <random>
#include <set>
#include <stdio.h>
#include <string.h>
#include <vector>

using namespace NetplayScores;

enum
{
    RamSize = 0x800000,
    BlockSize = 256,
};

// What the reader saw, in a fixed layout for the file
struct SEEN
{
    uint32_t Board, Mode, Final, ScoresValid, HumanValid, HumanMask, Load, Size, Score[4], Signal;
};
struct TRACE_RECORD // followed by Blocks x {uint32_t number, uint8_t data[BlockSize]}
{
    uint32_t Tick, Blocks;
    SEEN Seen;
};

static SEEN Look(const uint8_t * Ram, bool HostWords, SAMPLE & Sample)
{
    RDRAM_VIEW View = {Ram, RamSize, HostWords};
    ReadSample(View, Sample);
    SEEN Seen;
    memset(&Seen, 0, sizeof(Seen));
    Seen.Board = Sample.Board;
    Seen.Mode = Sample.Mode;
    Seen.Final = Sample.Final;
    Seen.ScoresValid = Sample.ScoresValid;
    Seen.HumanValid = Sample.HumanValid;
    Seen.HumanMask = Sample.HumanMask;
    Seen.Load = Sample.Load;
    Seen.Size = Sample.Size;
    memcpy(Seen.Score, Sample.Score, sizeof(Seen.Score));
    Seen.Signal = Sample.Signal;
    return Seen;
}

#ifdef SCORE_TRACE_RECORDER
// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

static FILE * g_Trace = nullptr;
static std::vector<uint8_t> g_Before;
static std::set<uint32_t> g_Known, g_Needed;

static void Need(uint32_t Address, uint32_t Size)
{
    uint32_t Offset = Address - 0x80000000u;
    if (Offset < RamSize && Offset + Size <= RamSize)
    {
        for (uint32_t Block = Offset / BlockSize; Block <= (Offset + Size - 1) / BlockSize; Block++)
        {
            g_Needed.insert(Block);
        }
    }
}

extern "C" int score_trace_open(const char * Path)
{
    g_Before.assign(RamSize, 0);
    g_Known.clear();
    g_Trace = fopen(Path, "wb");
    return g_Trace != nullptr ? 1 : 0;
}

extern "C" void score_trace_tick(const uint8_t * Ram, uint32_t Tick)
{
    if (g_Trace == nullptr)
    {
        return;
    }
    RDRAM_VIEW View = {Ram, RamSize, true};
    g_Needed.clear();
    for (uint32_t Table : {FragmentTableStadium1, FragmentTableStadium2})
    {
        Need(Table, 8 * FragmentTableEntries);
        for (uint32_t i = 0; i < FragmentTableEntries; i++)
        {
            uint32_t Load = 0;
            ReadU32(View, Table + 8 * i, Load);
            Need(Load + 8, 8); // the fragment's tag
        }
    }
    Need(HumanMaskStadium2 & ~3u, 4);
    uint32_t Load = 0, Size = 0;
    if (FragmentLive(View, FragmentTableStadium1, SharedFragmentStadium1, Load, Size))
    {
        Need(Load + ComFlagsStadium1, 8);
    }
    size_t Count = 0;
    const GAME_INFO * Games = GameTable(Count);
    for (size_t i = 0; i < Count; i++)
    {
        const GAME_INFO & Game = Games[i];
        if (!FragmentLive(View, Game.Mode == Mode_Stadium1 ? FragmentTableStadium1 : FragmentTableStadium2, Game.Fragment, Load, Size))
        {
            continue;
        }
        Need(Load + Game.Signal2Offset, 4);
        for (uint32_t Slot = 0; Slot < 4; Slot++)
        {
            Need((Load + Game.ScoreOffset + Game.Stride * Slot) & ~3u, 4);
            Need((Load + Game.SignalOffset + (Game.Rule == Final_AnyWinner ? Game.Stride * Slot : 0)) & ~3u, 4);
        }
    }
    std::vector<uint32_t> Changed;
    for (uint32_t Block : g_Needed)
    {
        if (g_Known.insert(Block).second || memcmp(&g_Before[Block * BlockSize], Ram + Block * BlockSize, BlockSize) != 0)
        {
            memcpy(&g_Before[Block * BlockSize], Ram + Block * BlockSize, BlockSize);
            Changed.push_back(Block);
        }
    }
    SAMPLE Sample;
    TRACE_RECORD Record = {Tick, (uint32_t)Changed.size(), Look(Ram, true, Sample)};
    fwrite(&Record, sizeof(Record), 1, g_Trace);
    for (uint32_t Block : Changed)
    {
        fwrite(&Block, 4, 1, g_Trace);
        fwrite(&g_Before[Block * BlockSize], BlockSize, 1, g_Trace);
    }
}

extern "C" void score_trace_close()
{
    if (g_Trace != nullptr)
    {
        fclose(g_Trace);
        g_Trace = nullptr;
    }
}

#else
// ---------------------------------------------------------------------------
// Replaying
// ---------------------------------------------------------------------------

struct TICK
{
    uint32_t Number;
    SEEN Seen;
    std::vector<uint32_t> Blocks;
    std::vector<uint8_t> Data;
};

static int g_Problems = 0;
#define EXPECT(Condition, ...)                 \
    do                                         \
    {                                          \
        if (!(Condition) && ++g_Problems < 20) \
        {                                      \
            printf("  PROBLEM ");              \
            printf(__VA_ARGS__);               \
            printf("\n");                      \
        }                                      \
    } while (0)

class CTrace
{
public:
    CTrace() :
        m_Ram(RamSize, 0)
    {
    }
    bool Load(const char * Path)
    {
        FILE * File = fopen(Path, "rb");
        if (File == nullptr)
        {
            return false;
        }
        TRACE_RECORD Record;
        bool Good = true;
        while (Good && fread(&Record, sizeof(Record), 1, File) == 1)
        {
            TICK Tick;
            Tick.Number = Record.Tick;
            Tick.Seen = Record.Seen;
            Good = Record.Blocks <= RamSize / BlockSize && (Ticks.empty() || Record.Tick == Ticks.back().Number + 1);
            Tick.Blocks.resize(Good ? Record.Blocks : 0);
            Tick.Data.resize(Tick.Blocks.size() * BlockSize);
            for (size_t i = 0; i < Tick.Blocks.size() && Good; i++)
            {
                Good = fread(&Tick.Blocks[i], 4, 1, File) == 1 && Tick.Blocks[i] < RamSize / BlockSize && fread(&Tick.Data[i * BlockSize], BlockSize, 1, File) == 1;
            }
            Ticks.push_back(std::move(Tick));
        }
        fclose(File);
        return Good && !Ticks.empty();
    }
    // Memory goes one tick forward, or back from it: what was there is kept
    // in the tick's place
    void Step(size_t Index)
    {
        TICK & Tick = Ticks[Index];
        for (size_t i = 0; i < Tick.Blocks.size(); i++)
        {
            uint8_t * Data = &Tick.Data[i * BlockSize];
            std::swap_ranges(Data, Data + BlockSize, &m_Ram[Tick.Blocks[i] * BlockSize]);
        }
    }
    void Rewind(size_t Count)
    {
        while (Count-- > 0)
        {
            Step(Count);
        }
    }
    uint8_t * Ram()
    {
        return m_Ram.data();
    }
    RDRAM_VIEW View() const
    {
        RDRAM_VIEW Now = {m_Ram.data(), RamSize, true};
        return Now;
    }

    std::vector<TICK> Ticks;

private:
    std::vector<uint8_t> m_Ram;
};

static bool Same(const RESULT & a, const RESULT & b)
{
    return a.Game == b.Game && a.Board == b.Board && a.Rules == b.Rules && a.ScoreTick == b.ScoreTick && a.RoundTicks == b.RoundTicks && a.HumanMask == b.HumanMask &&
           memcmp(a.Score, b.Score, sizeof(a.Score)) == 0;
}

static bool LongEnough(const RESULT & Result)
{
    return Result.RoundTicks >= FindBoard(Result.Game, Result.Board)->ShortestRound;
}

// The reader alone, tick by tick
static std::vector<RESULT> Plain(CTrace & Trace)
{
    std::vector<RESULT> Results;
    std::vector<uint8_t> Console(RamSize);
    CScoreReader Reader;
    uint32_t SignalSince = 0;
    bool WasFinal = false, Watching = false;
    for (size_t i = 0; i < Trace.Ticks.size(); i++)
    {
        const TICK & Tick = Trace.Ticks[i];
        Trace.Step(i);
        SAMPLE Sample, Other;
        SEEN Seen = Look(Trace.Ram(), true, Sample);
        EXPECT(memcmp(&Seen, &Tick.Seen, sizeof(Seen)) == 0, "tick %u: the reader sees something else than when this was recorded", Tick.Number);
        if (i % 997 == 0 || (Sample.Final && !WasFinal))
        {
            for (size_t b = 0; b < RamSize; b++)
            {
                Console[b] = Trace.Ram()[b ^ 3];
            }
            SEEN Plain = Look(Console.data(), false, Other);
            EXPECT(memcmp(&Seen, &Plain, sizeof(Seen)) == 0, "tick %u: a dump in the console's byte order reads differently", Tick.Number);
        }
        SignalSince = Sample.Final && !WasFinal ? Tick.Number : SignalSince;
        WasFinal = Sample.Final;
        RESULT Result;
        if (Reader.Feed(Tick.Number, Sample, Result))
        {
            Results.push_back(Result);
            Watching = true;
            printf("  result: tick %u board %u (%s) mask %X scores %u %u %u %u round %u ticks, signal since %u, valid=%d\n", Result.ScoreTick, Result.Board, FindGame(Result.Board)->Name,
                   Result.HumanMask, Result.Score[0], Result.Score[1], Result.Score[2], Result.Score[3], Result.RoundTicks, SignalSince, LongEnough(Result) ? 1 : 0);
        }
        else if (Watching && Sample.Final && Sample.Board == Results.back().Board)
        {
            if (memcmp(Sample.Score, Results.back().Score, sizeof(Sample.Score)) != 0)
            {
                EXPECT(false, "tick %u: scores changed while the result was up: %u %u %u %u", Tick.Number, Sample.Score[0], Sample.Score[1], Sample.Score[2], Sample.Score[3]);
                Watching = false;
            }
        }
        else
        {
            Watching = false;
        }
    }
    Trace.Rewind(Trace.Ticks.size());
    return Results;
}

// A look at a wrong guess of a tick: the final signal the other way round and
// other scores. Memory is put back afterwards.
static void ObserveWrong(CTrace & Trace, const TICK & Tick, CNetplayHighScores & Scores)
{
    const GAME_INFO & Game = *FindGame((uint16_t)Tick.Seen.Board);
    std::map<uint32_t, uint32_t> Before;
    auto Poke = [&](uint32_t Address, uint32_t Word) {
        uint8_t * At = Trace.Ram() + ((Address & ~3u) - 0x80000000u);
        uint32_t Old = 0;
        memcpy(&Old, At, 4);
        Before.insert(std::make_pair(Address & ~3u, Old));
        memcpy(At, &Word, 4);
    };
    if (Game.Rule == Final_AnyWinner)
    {
        Poke(Tick.Seen.Load + Game.SignalOffset, 0x00010001);
    }
    else
    {
        Poke(Tick.Seen.Load + Game.SignalOffset, Tick.Seen.Final != 0 ? 0 : Game.SignalValue);
        if (Game.Rule == Final_BothEqual)
        {
            Poke(Tick.Seen.Load + Game.Signal2Offset, Game.Signal2Value);
        }
    }
    for (uint32_t Slot = 0; Slot < 4; Slot++)
    {
        Poke(Tick.Seen.Load + Game.ScoreOffset + Game.Stride * Slot, 7);
    }
    Scores.ObserveTick(Tick.Number, Trace.View());
    for (const std::pair<const uint32_t, uint32_t> & Word : Before)
    {
        memcpy(Trace.Ram() + (Word.first - 0x80000000u), &Word.second, 4);
    }
}

// The app's class, driven like the netplay loop does it: ticks are guessed,
// some wrong, and confirmed up to Lag ticks later after a rollback
static void Rollbacks(CTrace & Trace, const std::vector<RESULT> & Expected, size_t Lag, unsigned Seed)
{
    std::mt19937 Random(Seed);
    CNetplayHighScores Scores;
    Scores.SetActive(true);
    std::vector<RESULT> Got;
    std::vector<uint8_t> Wrong(Trace.Ticks.size(), 0);
    size_t Confirmed = 0, Rewinds = 0, ReRun = 0;
    auto Observe = [&](size_t i, bool Guess) {
        Wrong[i] = Guess && Trace.Ticks[i].Seen.Board != 0 ? 1 : 0;
        if (Wrong[i] != 0)
        {
            ObserveWrong(Trace, Trace.Ticks[i], Scores);
        }
        else
        {
            Scores.ObserveTick(Trace.Ticks[i].Number, Trace.View());
        }
    };
    for (size_t Live = 0; Live < Trace.Ticks.size(); Live++)
    {
        bool Last = Live + 1 == Trace.Ticks.size();
        Trace.Step(Live);
        Observe(Live, Random() % 3 == 0);
        if (Live + 1 - Confirmed <= Lag && Random() % 4 != 0 && !Last)
        {
            continue;
        }
        // Inputs up to some tick are final now: go back to the first wrong
        // guess before it and run everything since again
        size_t To = Last ? Live + 1 : Confirmed + 1 + Random() % (Live + 1 - Confirmed);
        size_t First = Confirmed;
        while (First < To && Wrong[First] == 0)
        {
            First++;
        }
        if (First < To)
        {
            Rewinds++;
            for (size_t k = Live + 1; k-- > First;)
            {
                Trace.Step(k);
            }
            for (size_t k = First; k <= Live; k++)
            {
                Trace.Step(k);
                Observe(k, k >= To && Random() % 3 == 0);
                ReRun++;
            }
        }
        Confirmed = To;
        Scores.ConfirmThrough(Trace.Ticks[Confirmed - 1].Number);
        RESULT Result;
        while (Scores.TakeResult(Result))
        {
            Got.push_back(Result);
        }
    }
    Trace.Rewind(Trace.Ticks.size());
    size_t Right = 0;
    for (size_t i = 0; i < Expected.size() && i < Got.size(); i++)
    {
        Right += Same(Expected[i], Got[i]) ? 1 : 0;
    }
    EXPECT(Right == Expected.size() && Got.size() == Expected.size(), "rollback up to %zu ticks: %zu of %zu results the same, got %zu", Lag, Right, Expected.size(), Got.size());
    printf("  rollback up to %zu ticks: %zu rewinds, %zu ticks run again, %zu/%zu results the same\n", Lag, Rewinds, ReRun, Right, Expected.size());
}

// A player who takes over the running game at this tick of the first round
static void Rejoin(CTrace & Trace, const std::vector<RESULT> & Results, uint32_t FromTick, const char * When)
{
    CNetplayHighScores Scores;
    Scores.SetActive(true);
    std::vector<RESULT> Got, Expected;
    for (size_t i = 1; i < Results.size(); i++)
    {
        if (LongEnough(Results[i]))
        {
            Expected.push_back(Results[i]);
        }
    }
    for (size_t i = 0; i < Trace.Ticks.size(); i++)
    {
        const TICK & Tick = Trace.Ticks[i];
        Trace.Step(i);
        if (Tick.Number < FromTick)
        {
            continue;
        }
        if (Tick.Number == FromTick)
        {
            Scores.Restart();
        }
        Scores.ObserveTick(Tick.Number, Trace.View());
        Scores.ConfirmThrough(Tick.Number);
        RESULT Result;
        while (Scores.TakeResult(Result))
        {
            Got.push_back(Result);
        }
    }
    Trace.Rewind(Trace.Ticks.size());
    bool Right = Got.size() == Expected.size();
    for (size_t i = 0; i < Got.size() && Right; i++)
    {
        Right = Same(Got[i], Expected[i]);
    }
    EXPECT(Right, "rejoin %s: other results than the players who stayed", When);
    printf("  rejoin %s: %zu later result(s), the others have %zu\n", When, Got.size(), Expected.size());
}

int main(int argc, char ** argv)
{
    int Bad = 0;
    for (int a = 1; a < argc; a++)
    {
        CTrace Trace;
        g_Problems = 0;
        if (!Trace.Load(argv[a]))
        {
            printf("%s: not a whole trace\n", argv[a]);
            Bad++;
            continue;
        }
        printf("%s: %zu ticks\n", argv[a], Trace.Ticks.size());
        std::vector<RESULT> Results = Plain(Trace), Reported;
        for (size_t i = 0; i < Results.size(); i++)
        {
            if (LongEnough(Results[i]))
            {
                Reported.push_back(Results[i]);
            }
        }
        for (size_t Lag : {1, 8, 60})
        {
            Rollbacks(Trace, Reported, Lag, 1);
        }
        if (!Results.empty())
        {
            Rejoin(Trace, Results, Results[0].ScoreTick - Results[0].RoundTicks / 2, "in the middle of round 1");
            Rejoin(Trace, Results, Results[0].ScoreTick + 20, "on the result of round 1");
        }
        printf("  %s\n", g_Problems == 0 ? "OK" : "PROBLEMS");
        Bad += g_Problems == 0 ? 0 : 1;
    }
    printf("%d trace(s), %d with problems\n", argc - 1, Bad);
    return Bad == 0 && argc > 1 ? 0 : 1;
}
#endif
