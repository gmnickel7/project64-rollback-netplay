// Whole netplay matches with high scores, end to end: two to four players
// over a simulated bad network, a made-up console whose memory looks like
// Minigame Master 64's, the app's own score code on every player's side and
// a real leaderboard server on this PC.
//
// What is real: the netplay session, link, inputs and rollback loop, the
// score reader and CNetplayHighScores, the score service and client (UDP on
// this PC), the connect-code server with its leaderboard and journal, and
// the glue between them: run_score_match_tests.sh cuts the "Global high
// scores" functions out of NetplayDriver.cpp and this file compiles them
// as they are (NetplayDriverScores.inc).
//
// What is made up: the console. CSimConsole keeps its whole state in a
// piece of RDRAM laid out like the game's (fragment tables, fragment tags,
// scores, final signals, human flags, at the addresses in the score memory
// map). Every score, and the tick a round ends on, depends on every
// player's buttons, so a wrong guess about anyone's buttons gives wrong
// scores until the rollback has put them right. The addresses are written
// down a second time here on purpose instead of using the reader's table.
//
// What the scores must be is worked out by running the console once more,
// alone and without any network, with the buttons the players really
// pressed.
//
// The buttons and the pattern of lost and late packets are the same on
// every run; how the players' programs fall against each other in time is
// not, so the number of rollbacks differs a little from run to run. The
// scores must not.
#include "NetplayHighScores.h"
#include "NetplayLoop.h"
#include "NetplayMatch.h"
#include "NetplayScoreServer.h"
#include "NetplayScoreService.h"
#include "NetplayScoreWire.h"
#include "NetplaySession.h"
#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace NetplayScores;

static std::atomic<int> g_Failures(0);

#define CHECK(Condition)                                            \
    do                                                              \
    {                                                               \
        if (!(Condition))                                           \
        {                                                           \
            printf("  FAILED line %d: %s\n", __LINE__, #Condition); \
            g_Failures++;                                           \
        }                                                           \
    } while (0)

static uint64_t Mix(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

// ---------------------------------------------------------------------------
// The players' buttons: a fixed function of the player and the tick, never 0
// ---------------------------------------------------------------------------

enum STYLE
{
    Style_Player, // buttons and stick change every few ticks
    Style_Masher, // everything changes on every tick: every guess is wrong
};

static uint32_t PadAt(uint32_t Seed, STYLE Style, uint64_t Tick)
{
    uint64_t Buttons = Mix(Seed * 7919ull + Tick / (Style == Style_Masher ? 1 : 5 + Seed % 3));
    uint64_t Stick = Mix(Seed * 104729ull + 1 + Tick / (Style == Style_Masher ? 1 : 4));
    return (uint32_t)((Buttons & 0x7FFF) | (Stick & 0xFFFF0000) | 0x00010000);
}

// ---------------------------------------------------------------------------
// The console
// ---------------------------------------------------------------------------

// From the score memory map, not from NetplayScoreReader.cpp
struct LAYOUT
{
    uint16_t Board; // 0: a minigame without a board
    const char * Name;
    bool Stadium1;
    uint32_t Id, Score, Stride;
    bool Half; // 16-bit scores
    uint32_t Signal, Playing, Finish, Final;
    uint32_t Signal2;
    uint32_t HoldTicks; // confirmed ticks in a row before the reader takes it
    uint32_t Cap, Step;
    uint32_t Shortest; // ticks
};
static const LAYOUT g_Layout[] = {
    {0, "Pichu's Power Plant", false, 0x864, 0, 0, false, 0x100, 0, 1, 3, 0, 2, 0, 1, 0},
    {1, "Gutsy Golbat", false, 0x861, 0x13B0C, 0x2C, false, 0x14464, 0, 1, 3, 0, 2, 99, 1, 2700},
    {2, "Clear Cut Challenge", false, 0x865, 0x116B0, 0x98, false, 0xC624, 0, 4, 5, 0xC5E0, 2, 100, 1, 2700},
    {3, "Furret's Frolic", false, 0x862, 0x81D60, 0x18, false, 0x81D50, 0, 9, 8, 0x81D4C, 10, 99, 1, 2700},
    {4, "Barrier Ball", false, 0x863, 0x7334, 0x4C, false, 0x7694, 0, 1, 3, 0, 2, 99, 1, 600},
    {5, "Egg Emergency", false, 0x868, 0x2EE2C, 0x124, false, 0x8528, 0, 1, 3, 0, 2, 200, 1, 2700},
    {6, "Delibird's Delivery", false, 0x86A, 0x444A4, 4, false, 0xF958, 0, 1, 3, 0, 2, 30000, 1, 2700},
    {7, "Eager Eevee", false, 0x86B, 0x17BF4, 4, false, 0xE118, 0, 1, 3, 0, 2, 20000, 100, 2700},
    {8, "Magikarp's Splash", true, 0x860, 0x3700, 0x170, false, 0x2F48, 1, 2, 3, 0, 20, 999, 1, 1200},
    {9, "Sushi-Go-Round", true, 0x868, 0x7570, 0x3B8, false, 0x750C, 3, 5, 6, 0, 2, 99990, 10, 2700},
    {10, "Ekans' Hoop Hurl", true, 0x86C, 0x117D2, 0x2B4, true, 0x117D8, 0, 0, 1, 0, 2, 999, 1, 2700},
};
static const LAYOUT & Layout(uint16_t Board)
{
    return g_Layout[Board];
}

// One minigame of a match's program
struct ROUND
{
    uint16_t Board;     // 0: one without scores
    uint32_t PlayTicks; // from loading to FINISH; the scores become final 20 to 60 ticks later
    uint8_t Humans;     // the slots the game marks as human
    bool OverCap;       // the first human ends above the highest possible score
    bool Again;         // "Play again": starts without the minigame being loaded anew
};

class CSimConsole
{
public:
    enum
    {
        RamSize = 0x800000,
        Program = 0x80050000, // the console's own variables
        Scribble = 32,        // words that change all the time, for the state check
        MenuFrames = 40,
        ResultFrames = 60,
    };
    enum PHASE
    {
        Phase_Menu = 0,
        Phase_Play = 1,
        Phase_Finish = 2,
        Phase_Result = 3,
        Phase_Over = 4, // every round was played: the menu, for good
    };
    enum VARIABLE
    {
        Var_Phase,
        Var_Timer,
        Var_Round,
        Var_Odd,
        Var_RandomHigh,
        Var_RandomLow,
        Var_Scribble,
        Var_Count = Var_Scribble + Scribble,
    };

    explicit CSimConsole(const std::vector<ROUND> & Rounds) :
        m_Rounds(Rounds),
        m_Ram((uint8_t *)calloc(RamSize, 1)),
        m_BadWrites(0),
        m_PadRead(false)
    {
        memset(m_Pads, 0, sizeof(m_Pads));
        // Every word a match can ever change: what a snapshot holds
        for (uint32_t i = 0; i < Var_Count; i++)
        {
            m_Words.push_back(Program + 4 * i);
        }
        m_Words.push_back(0x8012B360); // selected minigame and human mask
        AddFragment(true, 0x878, SharedLoad);
        m_Words.push_back(SharedLoad + 0xFA30);
        m_Words.push_back(SharedLoad + 0xFA34);
        for (size_t i = 0; i < m_Rounds.size(); i++)
        {
            const LAYOUT & Game = Layout(m_Rounds[i].Board);
            uint32_t Load = LoadAddress(i);
            AddFragment(Game.Stadium1, Game.Id, Load);
            m_Words.push_back((Load + Game.Signal) & ~3u);
            m_Words.push_back(Load + Game.Signal2);
            for (uint32_t Slot = 0; Slot < 4 && Game.Board != 0; Slot++)
            {
                m_Words.push_back((Load + Game.Score + Game.Stride * Slot) & ~3u);
                if (Game.Half)
                {
                    m_Words.push_back(Load + Game.Signal + Game.Stride * Slot);
                }
            }
        }
        m_Words.push_back(0x800A5BB0); // see Boot
        m_Words.push_back(0x800A5BB4);
        std::sort(m_Words.begin(), m_Words.end());
        m_Words.erase(std::unique(m_Words.begin(), m_Words.end()), m_Words.end());
        // As on the real console after start-up: a Stadium 1 table entry
        // (Sushi's) that only looks like a loaded minigame
        Write(0x800A5BB0, 0x80234560);
        Write(0x800A5BB4, 0x8000);
        SetVar(Var_RandomHigh, 0x1234);
        SetVar(Var_RandomLow, 0x5678);
    }
    ~CSimConsole()
    {
        free(m_Ram);
    }

    const uint8_t * Rdram() const
    {
        return m_Ram;
    }
    void SetPads(const uint32_t Pads[4])
    {
        memcpy(m_Pads, Pads, sizeof(m_Pads));
    }
    const uint32_t * Pads() const
    {
        return m_Pads;
    }
    bool TakePadRead()
    {
        bool Read = m_PadRead;
        m_PadRead = false;
        return Read;
    }
    uint32_t Var(uint32_t Index) const
    {
        return Read(Program + 4 * Index);
    }
    uint32_t BadWrites() const
    {
        return m_BadWrites;
    }
    // The game's own idea of a slot's score
    uint32_t Score(uint32_t Slot) const
    {
        const LAYOUT & Game = Layout(m_Rounds[Var(Var_Round)].Board);
        uint32_t Address = LoadAddress(Var(Var_Round)) + Game.Score + Game.Stride * Slot;
        uint32_t Word = Read(Address & ~3u);
        return !Game.Half ? Word : ((Address & 2) != 0 ? Word & 0xFFFF : Word >> 16);
    }

    // Snapshot: the pads the console holds, then every word that can change
    void Save(std::vector<uint8_t> & Data) const
    {
        Data.resize(sizeof(m_Pads) + 4 * m_Words.size());
        memcpy(Data.data(), m_Pads, sizeof(m_Pads));
        for (size_t i = 0; i < m_Words.size(); i++)
        {
            memcpy(&Data[sizeof(m_Pads) + 4 * i], m_Ram + (m_Words[i] - 0x80000000u), 4);
        }
    }
    bool Load(const std::vector<uint8_t> & Data)
    {
        if (Data.size() < sizeof(m_Pads) + 4 * m_Words.size())
        {
            return false;
        }
        memcpy(m_Pads, Data.data(), sizeof(m_Pads));
        for (size_t i = 0; i < m_Words.size(); i++)
        {
            memcpy(m_Ram + (m_Words[i] - 0x80000000u), &Data[sizeof(m_Pads) + 4 * i], 4);
        }
        return true;
    }
    size_t SnapshotSize() const
    {
        return sizeof(m_Pads) + 4 * m_Words.size();
    }

    // One tick's work. The game runs at 30 frames a second: it reads the
    // pads and moves on every other tick.
    void Work()
    {
        SetVar(Var_Odd, Var(Var_Odd) ^ 1);
        if (Var(Var_Odd) == 0)
        {
            return;
        }
        m_PadRead = true;
        uint64_t Random = ((uint64_t)Var(Var_RandomHigh) << 32) | Var(Var_RandomLow);
        for (int Port = 0; Port < 4; Port++)
        {
            Random = Mix(Random + 0x9E3779B97F4A7C15ull * (Port + 1) + m_Pads[Port]);
        }
        SetVar(Var_RandomHigh, (uint32_t)(Random >> 32));
        SetVar(Var_RandomLow, (uint32_t)Random);
        uint32_t At = Var_Scribble + (uint32_t)(Random >> 7) % Scribble;
        SetVar(At, Var(At) + (uint32_t)(Random >> 20));

        uint32_t Timer = Var(Var_Timer) + 1;
        SetVar(Var_Timer, Timer);
        uint32_t Round = Var(Var_Round);
        switch (Var(Var_Phase))
        {
        case Phase_Menu:
            if (Round >= m_Rounds.size())
            {
                SetPhase(Phase_Over);
            }
            else if (Timer >= MenuFrames + (Random & 7))
            {
                LoadRound(Round);
                SetPhase(Phase_Play);
            }
            break;
        case Phase_Play:
            Play(Round, Timer, Random, false);
            if (Timer * 2 >= m_Rounds[Round].PlayTicks)
            {
                SetPhase(Phase_Finish);
                Signal(Round, Layout(m_Rounds[Round].Board).Finish, 1);
            }
            break;
        case Phase_Finish:
            // The last hits still count, and when the scores become final
            // hangs on everyone's buttons too
            Play(Round, Timer, Random, true);
            if (Timer >= 10 && ((Random >> 40) % 5 == 0 || Timer >= 30))
            {
                Finish(Round);
                SetPhase(Phase_Result);
            }
            break;
        case Phase_Result:
            if (Layout(m_Rounds[Round].Board).Board == 8 && Timer <= 2 && !m_Rounds[Round].OverCap)
            {
                Play(Round, Timer, Random, true); // fish still in the air score up to 4 ticks late
            }
            if (Timer >= ResultFrames + (Random & 7))
            {
                SetVar(Var_Round, Round + 1);
                if (Round + 1 < m_Rounds.size() && m_Rounds[Round + 1].Again)
                {
                    StartRound(Round + 1);
                    SetPhase(Phase_Play);
                }
                else
                {
                    Unload(Round);
                    SetPhase(Phase_Menu);
                }
            }
            break;
        default:
            break;
        }
    }

private:
    CSimConsole(const CSimConsole &);
    CSimConsole & operator=(const CSimConsole &);

    static const uint32_t SharedLoad = 0x80114C10;

    // The heap: another place for every round, except when played again
    uint32_t LoadAddress(size_t Round) const
    {
        while (Round > 0 && m_Rounds[Round].Again)
        {
            Round--;
        }
        return 0x80200000u + (uint32_t)(Round % 3) * 0x90010u;
    }
    static uint32_t TableEntry(bool Stadium1, uint32_t Id)
    {
        return (Stadium1 ? 0x800A58F0u : 0x800CC630u) + 8 * (Id - 0x810);
    }
    void AddFragment(bool Stadium1, uint32_t Id, uint32_t Load)
    {
        m_Words.push_back(TableEntry(Stadium1, Id));
        m_Words.push_back(TableEntry(Stadium1, Id) + 4);
        m_Words.push_back(Load + 8);
        m_Words.push_back(Load + 12);
    }
    void LoadFragment(bool Stadium1, uint32_t Id, uint32_t Load, uint32_t Size)
    {
        Write(TableEntry(Stadium1, Id), Load);
        Write(TableEntry(Stadium1, Id) + 4, Size);
        Write(Load + 8, 0x46524147);  // "FRAG"
        Write(Load + 12, 0x4D454E54); // "MENT"
    }

    // As Project64 keeps RDRAM: 32-bit words in the PC's byte order
    uint32_t Read(uint32_t Address) const
    {
        uint32_t Word = 0;
        memcpy(&Word, m_Ram + (Address - 0x80000000u), 4);
        return Word;
    }
    void Write(uint32_t Address, uint32_t Word)
    {
        if (!std::binary_search(m_Words.begin(), m_Words.end(), Address))
        {
            m_BadWrites += 1; // a mistake in this test: the word is in no snapshot
            return;
        }
        memcpy(m_Ram + (Address - 0x80000000u), &Word, 4);
    }
    void WriteHalf(uint32_t Address, uint32_t Half)
    {
        uint32_t Word = Read(Address & ~3u);
        Word = (Address & 2) != 0 ? (Word & 0xFFFF0000u) | (Half & 0xFFFF) : (Word & 0xFFFF) | (Half << 16);
        Write(Address & ~3u, Word);
    }
    void SetVar(uint32_t Index, uint32_t Value)
    {
        Write(Program + 4 * Index, Value);
    }
    void SetPhase(PHASE Phase)
    {
        SetVar(Var_Phase, Phase);
        SetVar(Var_Timer, 0);
    }

    void LoadRound(uint32_t Round)
    {
        const LAYOUT & Game = Layout(m_Rounds[Round].Board);
        uint32_t Load = LoadAddress(Round);
        LoadFragment(Game.Stadium1, Game.Id, Load, 0x82000);
        if (Game.Stadium1)
        {
            // The Stadium 2 human mask is overwritten in these games: the
            // flags in the shared fragment count (0 human, 1 COM)
            Write(0x8012B360, 0xA7A7A7A7);
            LoadFragment(true, 0x878, SharedLoad, 0x10000);
        }
        else
        {
            Write(0x8012B360, ((uint32_t)m_Rounds[Round].Humans << 8) | (Game.Id & 0xFF));
        }
        StartRound(Round);
    }
    void StartRound(uint32_t Round)
    {
        const LAYOUT & Game = Layout(m_Rounds[Round].Board);
        for (uint32_t Slot = 0; Slot < 4; Slot++)
        {
            if (Game.Stadium1)
            {
                WriteHalf(SharedLoad + 0xFA30 + 2 * Slot, (m_Rounds[Round].Humans >> Slot) & 1 ? 0 : 1);
            }
            SetScore(Round, Slot, 0);
            if (Game.Half)
            {
                WriteHalf(LoadAddress(Round) + Game.Signal + Game.Stride * Slot, 0);
            }
        }
        Signal(Round, Game.Playing, 1);
    }
    void Unload(uint32_t Round)
    {
        const LAYOUT & Game = Layout(m_Rounds[Round].Board);
        // The table entries go; the tags and the old scores stay in memory
        Write(TableEntry(Game.Stadium1, Game.Id), 0);
        Write(TableEntry(Game.Stadium1, Game.Id) + 4, 0);
        if (Game.Stadium1)
        {
            Write(TableEntry(true, 0x878), 0);
            Write(TableEntry(true, 0x878) + 4, 0);
        }
    }
    void SetScore(uint32_t Round, uint32_t Slot, uint32_t Value)
    {
        const LAYOUT & Game = Layout(m_Rounds[Round].Board);
        if (Game.Board == 0)
        {
            return;
        }
        uint32_t Address = LoadAddress(Round) + Game.Score + Game.Stride * Slot;
        if (Game.Half)
        {
            WriteHalf(Address, Value);
        }
        else
        {
            Write(Address, Value);
        }
    }
    void Signal(uint32_t Round, uint32_t Value, uint32_t Value2)
    {
        const LAYOUT & Game = Layout(m_Rounds[Round].Board);
        if (Game.Half)
        {
            return; // a winner mark per slot instead (Finish)
        }
        Write(LoadAddress(Round) + Game.Signal, Value);
        if (Game.Signal2 != 0)
        {
            Write(LoadAddress(Round) + Game.Signal2, Value2);
        }
    }
    void Play(uint32_t Round, uint32_t Timer, uint64_t Random, bool LastHits)
    {
        const ROUND & Plan = m_Rounds[Round];
        const LAYOUT & Game = Layout(Plan.Board);
        if (Game.Board == 0)
        {
            return;
        }
        // About half the highest score over a round
        uint32_t Frames = Plan.PlayTicks / 2;
        uint32_t Gain = Game.Step * (std::max)(1u, Game.Cap / Game.Step / 2 * 4 / Frames);
        uint32_t Chance = (uint32_t)((uint64_t)65536 * (Game.Cap / 2) / Gain / Frames);
        for (uint32_t Slot = 0; Slot < 4; Slot++)
        {
            uint64_t Luck = Mix(Random + Slot * 77 + m_Pads[Slot]);
            if ((Luck & 0xFFFF) >= (LastHits ? 0x6000 : Chance))
            {
                continue;
            }
            uint32_t Now = Score(Slot);
            // Now and then points are lost again (Golbat's hearts)
            Now = (Luck >> 16) % 8 == 0 ? (Now >= Game.Step ? Now - Game.Step : 0) : Now + Gain;
            SetScore(Round, Slot, (std::min)(Now, Game.Cap));
        }
        if (LastHits)
        {
            return;
        }
        // Furret and Clear Cut: the state passes through its final value
        // during play, only the second value tells
        if (Game.Board == 3)
        {
            Signal(Round, Timer % 11, Frames > Timer ? Frames - Timer : 1);
        }
        else if (Game.Board == 2)
        {
            uint32_t Part = 1 + Timer * 5 / (Frames + 1);
            Signal(Round, Part < 5 ? 1 + Timer / 20 % 5 : 1 + Timer / 20 % 4, Part);
        }
    }
    void Finish(uint32_t Round)
    {
        const ROUND & Plan = m_Rounds[Round];
        const LAYOUT & Game = Layout(Plan.Board);
        if (Plan.OverCap)
        {
            uint32_t First = 0;
            while (((Plan.Humans >> First) & 1) == 0)
            {
                First++;
            }
            SetScore(Round, First, Game.Cap + Game.Step);
        }
        if (Game.Half)
        {
            uint32_t Best = 0;
            for (uint32_t Slot = 1; Slot < 4; Slot++)
            {
                Best = Score(Slot) > Score(Best) ? Slot : Best;
            }
            WriteHalf(LoadAddress(Round) + Game.Signal + Game.Stride * Best, 1);
        }
        Signal(Round, Game.Final, Game.Board == 2 ? 5 : 0);
    }

    std::vector<ROUND> m_Rounds;
    uint8_t * m_Ram;
    std::vector<uint32_t> m_Words; // addresses, in order
    uint32_t m_BadWrites;
    uint32_t m_Pads[4];
    bool m_PadRead;
};

// ---------------------------------------------------------------------------
// What must come out: the console alone, with the buttons really pressed
// ---------------------------------------------------------------------------

struct EXPECTED
{
    size_t Round; // in the match's program
    uint16_t Board;
    uint32_t LoadTick, ScoreTick, RoundTicks;
    uint8_t Humans;
    uint32_t Score[4];
};

typedef std::function<void(uint64_t Tick, uint32_t Pads[4])> PADS_FN;

static std::vector<EXPECTED> RunAlone(const std::vector<ROUND> & Rounds, uint64_t Ticks, PADS_FN Pads)
{
    CSimConsole Console(Rounds);
    std::vector<EXPECTED> Out;
    uint32_t Start = 0, FirstFinal = 0, FirstGone = 0;
    uint32_t Before[4] = {0, 0, 0, 0};
    for (uint64_t Tick = 1; Tick <= Ticks; Tick++)
    {
        uint32_t Words[4] = {0, 0, 0, 0};
        Pads(Tick, Words);
        Console.SetPads(Words);
        // The reader looks before the tick's work, like the app
        uint32_t Phase = Console.Var(CSimConsole::Var_Phase), Round = Console.Var(CSimConsole::Var_Round);
        bool Loaded = Phase != CSimConsole::Phase_Menu && Phase != CSimConsole::Phase_Over;
        if (!Loaded)
        {
            Start = FirstFinal = FirstGone = 0;
        }
        else if (Phase == CSimConsole::Phase_Result)
        {
            const LAYOUT & Game = Layout(Rounds[Round].Board);
            // The scores must hold still for a while: a late point starts it over
            uint32_t Now[4] = {0, 0, 0, 0};
            for (uint32_t Slot = 0; Slot < 4 && Game.Board != 0; Slot++)
            {
                Now[Slot] = Console.Score(Slot);
            }
            if (FirstFinal == 0 || (memcmp(Now, Before, sizeof(Now)) != 0 && Tick < FirstFinal + Game.HoldTicks))
            {
                FirstFinal = (uint32_t)Tick;
            }
            memcpy(Before, Now, sizeof(Now));
            FirstGone = 0;
            if (Game.Board != 0 && Tick == FirstFinal + Game.HoldTicks - 1)
            {
                EXPECTED Result;
                Result.Round = Round;
                Result.Board = Game.Board;
                Result.LoadTick = Start;
                Result.ScoreTick = (uint32_t)Tick;
                Result.RoundTicks = (uint32_t)Tick - Start;
                Result.Humans = Rounds[Round].Humans;
                for (uint32_t Slot = 0; Slot < 4; Slot++)
                {
                    Result.Score[Slot] = Console.Score(Slot);
                }
                Out.push_back(Result);
            }
        }
        else if (FirstFinal != 0)
        {
            // Played again: the new round starts once the result has been
            // gone for two ticks
            FirstGone = FirstGone == 0 ? (uint32_t)Tick : FirstGone;
            if (Tick == FirstGone + 1)
            {
                Start = (uint32_t)Tick;
                FirstFinal = 0;
                FirstGone = 0;
            }
        }
        else if (Start == 0)
        {
            Start = (uint32_t)Tick;
        }
        Console.Work();
    }
    CHECK(Console.BadWrites() == 0);
    return Out;
}

// ---------------------------------------------------------------------------
// The app around the console, with NetplayDriver.cpp's own score functions
// ---------------------------------------------------------------------------

static std::string stdstr_f(const char * Format, ...)
{
    char Text[600];
    va_list Args;
    va_start(Args, Format);
    vsnprintf(Text, sizeof(Text), Format, Args);
    va_end(Args);
    return Text;
}

// The leaderboard service of the player whose thread this is. (In the app
// there is one per PC; here every player is a thread.) Keeps what was sent.
class CPlayerService :
    public CNetplayScoreService
{
public:
    static CPlayerService & Instance()
    {
        return *Mine();
    }
    static CPlayerService *& Mine()
    {
        static thread_local CPlayerService * Service = nullptr;
        return Service;
    }
    uint32_t Submit(const REPORT & Report)
    {
        Sent.push_back(Report);
        return CNetplayScoreService::Submit(Report);
    }
    std::vector<REPORT> Sent;
};

struct ROM_HEADER
{
    uint32_t Words[16];
    const uint8_t * GetRomAddress() const
    {
        return (const uint8_t *)Words;
    }
    uint32_t GetRomSize() const
    {
        return sizeof(Words);
    }
};
static thread_local const ROM_HEADER * g_Rom = nullptr;
static thread_local uint32_t t_AppVersion = 0;

struct MEMORY
{
    const uint8_t * Ram;
    const uint8_t * Rdram() const
    {
        return Ram;
    }
    uint32_t RdramSize() const
    {
        return CSimConsole::RamSize;
    }
};
struct SYSTEM
{
    MEMORY m_MMU_VM;
};

// The members of CNetplayDriver that its score functions use
class CNetplayDriver :
    public INetplayMachine
{
public:
    CNetplayDriver() :
        m_ScoreBoardsSerial(0),
        m_ScoreServer(false)
    {
        memset(m_ScoreMatchId, 0, sizeof(m_ScoreMatchId));
    }
    void TickObserved(uint64_t Tick) override;
    void TicksConfirmed(uint64_t Tick) override;

protected:
    SYSTEM m_System;
    std::shared_ptr<CNetplaySession> m_Session;
    std::unique_ptr<CNetplayLoop> m_Loop;
    CNetplayHighScores m_HighScores;
    static void ScoreLogLine(void * Context, const std::string & Line);
    void OnScoreResult(const NetplayScores::RESULT & Result);
    struct SCORE_RESULT
    {
        NetplayScores::RESULT Result;
        uint8_t Connected;
    };
    std::vector<SCORE_RESULT> m_ScoreResults;
    uint32_t m_ScoreBoardsSerial;
    bool m_ScoreServer;
    uint8_t m_ScoreMatchId[32];
    std::string m_ScoreRom;
    void ScoreBackTicks(uint64_t BackTicks[4]) const;
    void StartScoreServer();
    void PumpScoreServer();
};

// The app's version is a constant there; here each player can have its own
#define CNetplayScoreService CPlayerService
#define ProtocolVersion ProtocolVersion * 0 + t_AppVersion
#include "NetplayDriverScores.inc"
#undef ProtocolVersion
#undef CNetplayScoreService

// ---------------------------------------------------------------------------
// The leaderboard server
// ---------------------------------------------------------------------------

struct SERVER
{
    std::string Dir;
    std::unique_ptr<CMatchServer> Match;
    std::unique_ptr<CScoreServer> Scores;
    NetAddress Address;
    std::vector<std::string> Log;
    std::mutex Lock;
    std::atomic<bool> Stop;
    std::thread Thread;

    explicit SERVER(bool PortsAreHomes = true) :
        Stop(false)
    {
        char Name[] = "/tmp/score-match-XXXXXX";
        Dir = mkdtemp(Name);
        Open(PortsAreHomes);
    }
    ~SERVER()
    {
        Close();
        DIR * d = opendir(Dir.c_str());
        for (dirent * e = d != nullptr ? readdir(d) : nullptr; e != nullptr; e = readdir(d))
        {
            unlink((Dir + "/" + e->d_name).c_str());
        }
        if (d != nullptr)
        {
            closedir(d);
        }
        rmdir(Dir.c_str());
    }
    void Open(bool PortsAreHomes)
    {
        Match.reset(new CMatchServer);
        Scores.reset(new CScoreServer);
        Scores->SetPortsAreHomesForTest(PortsAreHomes);
        CHECK(Scores->Open(Dir));
        Match->SetScores(Scores.get());
        CHECK(Match->Open(0));
        Address.Ip = 0x7F000001;
        Address.Port = Match->LocalPort();
        Stop = false;
        Thread = std::thread([this]() {
            while (!Stop)
            {
                {
                    std::lock_guard<std::mutex> Guard(Lock);
                    Match->Poll(0);
                    std::vector<std::string> Lines = Match->TakeLog();
                    Log.insert(Log.end(), Lines.begin(), Lines.end());
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    void Close()
    {
        Stop = true;
        if (Thread.joinable())
        {
            Thread.join();
        }
        if (Match)
        {
            Match->SetScores(nullptr);
        }
        Scores.reset();
        Match.reset();
    }
    // Stops and starts again with what is on disk
    void Restart()
    {
        Close();
        Open(true);
    }
    // The server's clock is moved on (real programs would wait 10 minutes)
    void SkipTime(uint64_t Ms)
    {
        {
            std::lock_guard<std::mutex> Guard(Lock);
            Scores->SetClockForTest((uint64_t)time(nullptr) * 1000 + Ms);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::vector<STORED_RESULT> Results()
    {
        std::lock_guard<std::mutex> Guard(Lock);
        return Scores->Store().Results();
    }
    size_t Pending()
    {
        std::lock_guard<std::mutex> Guard(Lock);
        return Scores->PendingCount();
    }
    BOARDS Boards()
    {
        std::lock_guard<std::mutex> Guard(Lock);
        return Scores->Boards(Game_MinigameMaster64);
    }
    size_t Logged(const char * Part)
    {
        std::lock_guard<std::mutex> Guard(Lock);
        size_t Count = 0;
        for (size_t i = 0; i < Log.size(); i++)
        {
            Count += Log[i].find(Part) != std::string::npos ? 1 : 0;
        }
        return Count;
    }
};

static std::string RowsText(const BOARDS & Boards, uint16_t Board)
{
    std::string Text;
    for (size_t i = 0; i < Boards.Boards.size(); i++)
    {
        for (size_t r = 0; r < Boards.Boards[i].Rows.size() && Boards.Boards[i].Board == Board; r++)
        {
            Text += (r != 0 ? ", " : "") + Boards.Boards[i].Rows[r].Name + " " + std::to_string(Boards.Boards[i].Rows[r].Score);
        }
    }
    return Text;
}

// The boards as they must be, worked out the plain way: every score that
// counts goes into one list in the order the server got them
struct TRUE_BOARDS
{
    struct ENTRY
    {
        std::string Name, Lower;
        uint32_t Score;
        size_t Order;
        uint64_t Tie;
    };
    std::map<uint16_t, std::vector<ENTRY>> Lists;
    size_t Results = 0;

    void Add(const REPORT & Report)
    {
        Results++;
        for (int Port = 0; Port < 4; Port++)
        {
            if (((Report.HumanMask & Report.ConnectedMask) >> Port & 1) == 0)
            {
                continue;
            }
            ENTRY Entry;
            Entry.Name = Entry.Lower = Report.Name[Port];
            for (size_t i = 0; i < Entry.Lower.size(); i++)
            {
                Entry.Lower[i] = (char)tolower(Entry.Lower[i]);
            }
            Entry.Score = Report.Score[Port];
            Entry.Order = Results;
            Entry.Tie = TieKey(Report.MatchId, Report.ScoreTick, (uint8_t)Port);
            Lists[Report.Board].push_back(Entry);
        }
    }
    std::string Rows(uint16_t Board) const
    {
        std::map<uint16_t, std::vector<ENTRY>>::const_iterator Found = Lists.find(Board);
        if (Found == Lists.end())
        {
            return "";
        }
        std::vector<ENTRY> List = Found->second;
        std::sort(List.begin(), List.end(), [](const ENTRY & a, const ENTRY & b) {
            return a.Score != b.Score ? a.Score > b.Score : (a.Order != b.Order ? a.Order < b.Order : a.Tie < b.Tie);
        });
        std::set<std::string> Seen;
        std::string Text;
        for (size_t i = 0; i < List.size() && Seen.size() < 3; i++)
        {
            if (Seen.insert(List[i].Lower).second)
            {
                Text += (Text.empty() ? "" : ", ") + List[i].Name + " " + std::to_string(List[i].Score);
            }
        }
        return Text;
    }
};

static void CheckBoards(const BOARDS & Boards, const TRUE_BOARDS & Truth, const char * Whose, bool Print)
{
    for (uint16_t Board = 1; Board <= 10; Board++)
    {
        std::string Got = RowsText(Boards, Board), Want = Truth.Rows(Board);
        CHECK(Got == Want);
        if (Got != Want)
        {
            printf("  %s, %s: got \"%s\", must be \"%s\"\n", Whose, Layout(Board).Name, Got.c_str(), Want.c_str());
        }
        else if (Print && !Got.empty())
        {
            printf("  board %s: %s\n", Layout(Board).Name, Got.c_str());
        }
    }
}

// ---------------------------------------------------------------------------
// A match
// ---------------------------------------------------------------------------

enum QUIT
{
    Quit_No,
    Quit_Leaves, // the proper way
    Quit_Dies,   // the PC goes off: silence
};

struct PLAYER_PLAN
{
    std::string Name;
    double LagMs = 0, JitterMs = 0, LossPercent = 0;            // into this player
    double SpikeEverySec = 0, SpikeHoldMs = 0, SpikeDropMs = 0; // packets stop, then some are lost
    STYLE Style = Style_Player;
    uint32_t AppVersion = 2;
    uint32_t Rom1 = 0x11112222, Rom2 = 0x33334444;
    uint64_t QuitTick = 0;
    QUIT Quit = Quit_No;
    uint64_t FreezeTick = 0; // the PC freezes for FreezeMs at this tick
    int FreezeMs = 0;
};
struct RETURN_PLAN
{
    int Port;
    uint64_t HostTick; // the player starts knocking once the host is here
    int LoadMs;        // how long that PC takes to load the game
};
struct MATCH_PLAN
{
    uint32_t Delay = 2;
    std::vector<ROUND> Rounds;
    std::vector<PLAYER_PLAN> Players;
    std::vector<RETURN_PLAN> Returns;
    bool RealTime = false;
    bool ByAddress = false;    // no connect-code server is set on the host's side: joined by address
    bool TypedAddress = false; // the host has a connect code, the others typed the address all the same
    uint64_t Ticks = 0;        // 0: until 2 s after the last result
    uint32_t Seed = 1;         // the players' buttons
};

struct MATCH;

// One player's program: the console, the netplay loop and the score code
class CPlayer :
    public CNetplayDriver
{
public:
    CPlayer(MATCH & Match, int Port, bool Returned, int LoadMs);
    void Play();

    // INetplayMachine
    bool SaveState(std::vector<uint8_t> & Data) override
    {
        m_Console.Save(Data);
        return true;
    }
    bool LoadState(const std::vector<uint8_t> & Data) override
    {
        return m_Console.Load(Data);
    }
    uint64_t HashState(const std::vector<uint8_t> & Data) override
    {
        // Like Project64: not the pads the console holds
        return CNetplaySession::HashBytes(Data.data() + 16, Data.size() - 16);
    }
    uint32_t ReadLocalController() override;
    void SetTickInputs(const uint32_t Buttons[4]) override
    {
        m_Console.SetPads(Buttons);
    }
    int TakePadRead() override
    {
        return m_Console.TakePadRead() ? 1 : 0;
    }
    bool ExportState(const std::vector<uint8_t> & Snapshot, std::vector<uint8_t> & Data, uint32_t & Extra) override
    {
        Data = Snapshot;
        Data.resize(Data.size() + 100000, 0x5A);
        Extra = 4;
        return true;
    }
    bool ImportState(const std::vector<uint8_t> & Data, uint32_t Extra) override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(m_LoadMs));
        if (Extra != 4 || Data.size() != m_Console.SnapshotSize() + 100000 || !m_Console.Load(Data))
        {
            return false;
        }
        m_HighScores.Restart(); // as CNetplayDriver::ImportState ends
        return true;
    }
    void TickObserved(uint64_t Tick) override
    {
        CNetplayDriver::TickObserved(Tick);
        // For the test's own count: results seen that turned out wrong
        RDRAM_VIEW Ram = {m_Console.Rdram(), CSimConsole::RamSize, true};
        SAMPLE Now;
        ReadSample(Ram, Now);
        std::map<uint64_t, SAMPLE>::iterator Before = m_Finals.find(Tick);
        if (Before != m_Finals.end() && Before->second.Final && (!Now.Final || memcmp(Before->second.Score, Now.Score, sizeof(Now.Score)) != 0))
        {
            WrongFinals += 1;
        }
        if (Now.Final)
        {
            m_Finals[Tick] = Now;
        }
        else if (Before != m_Finals.end())
        {
            m_Finals.erase(Before);
        }
    }
    bool StopRequested() override;
    void ShowStatus(const std::string & /*Text*/) override
    {
    }
    void SessionEnded(const std::string & Text) override
    {
        EndText = Text;
    }
    void LogLine(const std::string & Line) override;

    std::shared_ptr<CNetplaySession> & Session()
    {
        return m_Session;
    }

    MATCH & m_Match;
    const int m_Port;
    const bool m_Returned;
    const int m_LoadMs;
    CSimConsole m_Console;
    std::map<uint64_t, SAMPLE> m_Finals;
    ROM_HEADER m_Rom;

    // For the checks afterwards
    CPlayerService Service;
    std::string EndText;
    std::vector<std::string> Lines;                 // the netplay log
    std::map<uint64_t, std::vector<uint32_t>> Pads; // tick -> what the game read, on the ticks it read the pads
    uint64_t Reached = 0, Rollbacks = 0, ReRun = 0, MaxDepth = 0, WrongFinals = 0, HashesMatched = 0, FirstTick = 0, Confirmed = 0;
    uint64_t BackTick[4] = {0, 0, 0, 0}; // when each player came back, as this machine was told
    bool Quitted = false, Finished = false;
};

struct MATCH
{
    MATCH_PLAN Plan;
    SERVER & Server;
    std::vector<std::unique_ptr<CPlayer>> Players; // by port, then those who came back
    std::atomic<int> Done;
    int DoneNeeded = 0;
    std::string Code; // the connect code
    std::atomic<uint64_t> HostTick;
    std::vector<EXPECTED> Guess;    // with everyone playing to the end
    std::vector<EXPECTED> Expected; // with the buttons really used
    std::vector<REPORT> Truth;      // the host's reports
    bool Ran = false;

    MATCH(const MATCH_PLAN & ThePlan, SERVER & TheServer) :
        Plan(ThePlan),
        Server(TheServer),
        Done(0),
        HostTick(0)
    {
        Guess = Foresee(Plan);
        if (Plan.Ticks == 0)
        {
            Plan.Ticks = Guess.empty() ? 1000 : Guess.back().ScoreTick + 120;
        }
    }

    // The match with nobody going away (to plan a drop around a result)
    static std::vector<EXPECTED> Foresee(const MATCH_PLAN & Plan)
    {
        uint64_t Longest = 400;
        for (size_t i = 0; i < Plan.Rounds.size(); i++)
        {
            Longest += Plan.Rounds[i].PlayTicks + 400;
        }
        return RunAlone(Plan.Rounds, Longest, [&](uint64_t Tick, uint32_t Pads[4]) {
            for (size_t p = 0; p < Plan.Players.size(); p++)
            {
                Pads[p] = Input(Plan, (int)p, Tick);
            }
        });
    }
    static uint32_t Input(const MATCH_PLAN & Plan, int Port, uint64_t Tick)
    {
        // The first ticks have no input on any side
        uint64_t Blank = (std::max)(Plan.Delay, 2u);
        return Tick <= Blank ? 0 : PadAt(Plan.Seed * 16 + Port, Plan.Players[Port].Style, Tick - Plan.Delay);
    }

    bool Connect();
    std::shared_ptr<CNetplaySession> ComeBack(const std::vector<uint8_t> & Token);
    void Run();
    void Check();
    void Print() const;
    // True when every player listed sent the report for that round, all the
    // same and as the console alone says
    bool Agreed(size_t Result, const std::vector<int> & Who, uint8_t Connected);
};

CPlayer::CPlayer(MATCH & Match, int Port, bool Returned, int LoadMs) :
    m_Match(Match),
    m_Port(Port),
    m_Returned(Returned),
    m_LoadMs(LoadMs),
    m_Console(Match.Plan.Rounds)
{
    memset(&m_Rom, 0, sizeof(m_Rom));
    m_Rom.Words[4] = Match.Plan.Players[Port].Rom1;
    m_Rom.Words[5] = Match.Plan.Players[Port].Rom2;
    m_System.m_MMU_VM.Ram = m_Console.Rdram();
}

bool CPlayer::StopRequested()
{
    // Everyone has played to the end: don't wait for a player who has
    // already stopped
    return Finished && m_Match.Done >= m_Match.DoneNeeded;
}

uint32_t CPlayer::ReadLocalController()
{
    return PadAt(m_Match.Plan.Seed * 16 + m_Port, m_Match.Plan.Players[m_Port].Style, m_Loop->Tick());
}

void CPlayer::LogLine(const std::string & Line)
{
    unsigned long long Now = 0, To = 0, Depth = 0;
    if (sscanf(Line.c_str(), "rollback,%llu,%llu,%llu,", &Now, &To, &Depth) == 3)
    {
        MaxDepth = (std::max)(MaxDepth, (uint64_t)Depth);
    }
    else
    {
        Lines.push_back(Line);
    }
    if (getenv("SCORE_MATCH_VERBOSE") != nullptr)
    {
        printf("    [%d%s] %s\n", m_Port + 1, m_Returned ? " back" : "", Line.c_str());
    }
}

void CPlayer::Play()
{
    const PLAYER_PLAN & Me = m_Match.Plan.Players[m_Port];
    CPlayerService::Mine() = &Service;
    g_Rom = &m_Rom;
    t_AppVersion = Me.AppVersion;

    // From CNetplayDriver's constructor
    std::string Names[4];
    uint8_t Connected = 0;
    for (int Port = 0; Port < m_Session->Players() && Port < 4; Port++)
    {
        Names[Port] = m_Session->PlayerName(Port);
        Connected |= (uint8_t)(1u << Port);
    }
    m_HighScores.SetLog(&CNetplayDriver::ScoreLogLine, this, true);
    m_HighScores.SetPlayers(Names, Connected);
    m_HighScores.SetActive(true);
    bool HasServer = !m_Match.Plan.ByAddress || m_Port != 0;
    if ((m_Match.Plan.ByAddress || m_Match.Plan.TypedAddress) && HasServer)
    {
        // No server in the link then: the service the lobby started is used
        CHECK(Service.Start(m_Match.Server.Address));
    }
    StartScoreServer();
    CHECK(m_ScoreServer == HasServer);
    m_Loop.reset(new CNetplayLoop(*this, m_Session));
    m_Loop->SetUnpaced(!m_Match.Plan.RealTime);

    const uint64_t Ticks = m_Match.Plan.Ticks;
    bool Froze = false;
    while (!m_Loop->Ended())
    {
        // What Project64 does around the hooks for one tick
        uint32_t Buttons[4];
        m_Loop->OnTickStart(Buttons);
        m_Console.SetPads(Buttons);
        m_Loop->OnTickEnd();
        uint64_t Tick = m_Loop->Tick();
        FirstTick = FirstTick == 0 ? Tick : FirstTick;
        for (int Port = 0; Port < 4; Port++)
        {
            BackTick[Port] = m_Loop->PlayerBackTick(Port);
        }
        // A returned player is out until the host says from which tick on
        CHECK(!m_Returned || m_Loop->Ended() || ((m_Loop->ConnectedMask() >> m_Port) & 1) == (BackTick[m_Port] != 0 ? 1 : 0) || Tick < 2);
        m_Console.Work();
        if (m_Console.Var(CSimConsole::Var_Odd) != 0)
        {
            Pads[Tick].assign(m_Console.Pads(), m_Console.Pads() + 4);
        }

        uint64_t Live = m_Loop->LiveTick();
        if (m_Port == 0)
        {
            m_Match.HostTick = Live;
        }
        if (!m_Returned && Me.FreezeTick != 0 && !Froze && Live >= Me.FreezeTick)
        {
            Froze = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(Me.FreezeMs));
        }
        if (!m_Returned && Me.Quit != Quit_No && Live >= Me.QuitTick && Tick == Live)
        {
            Quitted = true;
            Reached = Live;
            if (Me.Quit == Quit_Leaves)
            {
                m_Loop->EndSession("left", "left the game");
            }
            else
            {
                m_Session->Link().SetMute(true);
            }
            break;
        }
        // Whoever is done plays on until everyone is, so the slower ones
        // still get the last inputs
        if (!Finished && Live >= Ticks)
        {
            Finished = true;
            Reached = Live;
            m_Match.Done += 1;
        }
        if (Finished && (m_Match.Done >= m_Match.DoneNeeded || Live > Ticks + 3000))
        {
            break;
        }
    }
    Reached = Reached == 0 ? m_Loop->LiveTick() : Reached;
    Rollbacks = m_Loop->Rollbacks();
    ReRun = m_Loop->RollbackTicks();
    HashesMatched = m_Loop->HashesMatched();
    Confirmed = (std::min)(m_Loop->ConfirmedTick(), m_Loop->Tick());
    // Stay reachable a little, so the others can finish their last ticks
    std::this_thread::sleep_for(std::chrono::milliseconds(Quitted ? 50 : 300));
}

static bool WaitEvent(CNetplaySession & Session, CNetplaySession::EventKind Kind, CNetplaySession::Event & Out)
{
    double End = CNetplayLink::NowUs() + 15000000;
    while (CNetplayLink::NowUs() < End)
    {
        while (Session.PollEvent(Out))
        {
            if (Out.Kind == Kind)
            {
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

bool MATCH::Connect()
{
    int Count = (int)Plan.Players.size();
    for (int p = 0; p < Count; p++)
    {
        Players.emplace_back(new CPlayer(*this, p, false, 0));
        Players[p]->Session().reset(new CNetplaySession(p == 0 ? CNetplaySession::Role_Host : CNetplaySession::Role_Joiner));
    }
    CNetplaySession & Host = *Players[0]->Session();
    if (!(Plan.ByAddress ? Host.Host(0) : Host.HostWithCode(0, Server.Address)))
    {
        return false;
    }
    for (int i = 0; i < 500 && !Plan.ByAddress && Code.empty(); i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Code = Host.Link().ConnectCode();
    }
    NetplayPeerInfo Info;
    Info.Nickname = Plan.Players[0].Name;
    Host.SendInfo(Info);
    NetAddress Address;
    NetParseAddress("127.0.0.1", Host.Link().LocalPort(), Address);
    CNetplaySession::Event e;
    for (int p = 1; p < Count; p++)
    {
        CNetplaySession & Joiner = *Players[p]->Session();
        Info.Nickname = Plan.Players[p].Name;
        if (!(Plan.ByAddress || Plan.TypedAddress ? Joiner.Join(Address) : Joiner.Link().JoinWithCode(Server.Address, Code)) || !WaitEvent(Joiner, CNetplaySession::Ev_Connected, e) || !WaitEvent(Host, CNetplaySession::Ev_Connected, e))
        {
            return false;
        }
        Joiner.SendInfo(Info);
        if (!WaitEvent(Host, CNetplaySession::Ev_PeerInfo, e) || !WaitEvent(Joiner, CNetplaySession::Ev_PeerInfo, e))
        {
            return false;
        }
        Joiner.SendReady(true);
        if (!WaitEvent(Host, CNetplaySession::Ev_PeerReady, e) || !e.Flag)
        {
            return false;
        }
    }
    // Everyone's list has everyone on it before the start
    for (int p = 1; p < Count; p++)
    {
        double End = CNetplayLink::NowUs() + 5000000;
        while ((int)Players[p]->Session()->Roster().size() != Count && CNetplayLink::NowUs() < End)
        {
            while (Players[p]->Session()->PollEvent(e))
            {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    Host.SendStart(Plan.Delay);
    for (int p = 1; p < Count; p++)
    {
        if (!WaitEvent(*Players[p]->Session(), CNetplaySession::Ev_Start, e) || Players[p]->Session()->Players() != Count || Players[p]->Session()->LocalPort() != p)
        {
            return false;
        }
    }
    // The network goes bad from here on
    for (int p = 0; p < Count; p++)
    {
        const PLAYER_PLAN & Player = Plan.Players[p];
        CNetplayLink & Link = Players[p]->Session()->Link();
        Link.SetSimulation(Player.LagMs, Player.JitterMs, Player.LossPercent);
        Link.SetSpikes(Player.SpikeEverySec, Player.SpikeHoldMs, Player.SpikeDropMs);
    }
    return true;
}

// A dropped player knocks until the host lets the player's token in
std::shared_ptr<CNetplaySession> MATCH::ComeBack(const std::vector<uint8_t> & Token)
{
    NetAddress Address;
    NetParseAddress("127.0.0.1", Players[0]->Session()->Link().LocalPort(), Address);
    std::vector<std::shared_ptr<CNetplaySession>> Tried;
    for (int Try = 0; Try < 40; Try++)
    {
        std::shared_ptr<CNetplaySession> Back(new CNetplaySession(CNetplaySession::Role_Joiner));
        Back->SetRejoin(Token, 0, 0);
        if (!(Plan.ByAddress ? Back->Join(Address) : Back->Link().JoinWithCode(Server.Address, Code)))
        {
            break;
        }
        CNetplaySession::Event e;
        double End = CNetplayLink::NowUs() + 8000000;
        bool Closed = false;
        while (CNetplayLink::NowUs() < End && !Closed)
        {
            while (Back->PollEvent(e))
            {
                if (e.Kind == CNetplaySession::Ev_Start && e.Flag)
                {
                    return Back;
                }
                Closed = Closed || e.Kind == CNetplaySession::Ev_Closed;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        Tried.push_back(Back);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    return std::shared_ptr<CNetplaySession>();
}

void MATCH::Run()
{
    if (!Connect())
    {
        printf("  the players did not connect\n");
        CHECK(!"connect");
        return;
    }
    std::vector<std::vector<uint8_t>> Tokens;
    for (size_t p = 0; p < Plan.Players.size(); p++)
    {
        DoneNeeded += Plan.Players[p].Quit == Quit_No ? 1 : 0;
        Tokens.push_back(Players[p]->Session()->RejoinToken());
    }
    DoneNeeded += (int)Plan.Returns.size();
    for (size_t r = 0; r < Plan.Returns.size(); r++)
    {
        Players.emplace_back(new CPlayer(*this, Plan.Returns[r].Port, true, Plan.Returns[r].LoadMs));
    }
    std::vector<std::thread> Threads;
    for (size_t p = 0; p < Plan.Players.size(); p++)
    {
        Threads.emplace_back([this, p]() { Players[p]->Play(); });
    }
    for (size_t r = 0; r < Plan.Returns.size(); r++)
    {
        Threads.emplace_back([this, r, &Tokens]() {
            const RETURN_PLAN & Return = Plan.Returns[r];
            while (HostTick < Return.HostTick)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CPlayer & Player = *Players[Plan.Players.size() + r];
            Player.Session() = ComeBack(Tokens[Return.Port]);
            CHECK(Player.Session() != nullptr);
            if (Player.Session() == nullptr)
            {
                Done += 1; // nobody waits for a player who never came
                return;
            }
            Player.Play();
        });
    }
    for (size_t i = 0; i < Threads.size(); i++)
    {
        Threads[i].join();
    }
    Ran = true;

    // The buttons the host's game read. Every one must be what that player
    // pressed, or 0 where the player was away.
    // (Up to the last tick whose buttons are final: past it are guesses.)
    const std::map<uint64_t, std::vector<uint32_t>> & Read = Players[0]->Pads;
    uint64_t Known = (std::min)(Plan.Ticks, Players[0]->Confirmed);
    uint64_t Wrong = 0;
    for (std::map<uint64_t, std::vector<uint32_t>>::const_iterator i = Read.begin(); i != Read.end() && i->first <= Known; ++i)
    {
        for (size_t p = 0; p < 4; p++)
        {
            uint32_t True = p < Plan.Players.size() ? Input(Plan, (int)p, i->first) : 0;
            bool MayBeAway = p < Plan.Players.size() && (Plan.Players[p].Quit != Quit_No || Plan.Players[p].FreezeMs != 0);
            Wrong += i->second[p] == True || (MayBeAway && i->second[p] == 0) ? 0 : 1;
        }
    }
    CHECK(Wrong == 0);
    Expected = RunAlone(Plan.Rounds, Known, [&](uint64_t Tick, uint32_t Pads[4]) {
        std::map<uint64_t, std::vector<uint32_t>>::const_iterator Found = Read.find(Tick);
        if (Found != Read.end())
        {
            memcpy(Pads, Found->second.data(), 16);
        }
    });
    Truth = Players[0]->Service.Sent;

    // Give the last answers a moment to arrive
    for (int i = 0; i < 300 && Server.Pending() != 0; i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (size_t p = 0; p < Players.size(); p++)
    {
        std::vector<std::string> Lines = Players[p]->Service.TakeLog();
        Players[p]->Lines.insert(Players[p]->Lines.end(), Lines.begin(), Lines.end());
        CHECK(Players[p]->m_Console.BadWrites() == 0);
    }
    Print();
}

void MATCH::Print() const
{
    for (size_t p = 0; p < Players.size(); p++)
    {
        const CPlayer & Player = *Players[p];
        printf("  player %d (%s)%s: ticks %llu to %llu, %llu rollbacks, deepest %llu, %llu ticks run again, %llu wrong results seen and undone, %llu state checks matched, %zu report(s)%s%s\n",
               Player.m_Port + 1, Plan.Players[Player.m_Port].Name.c_str(), Player.m_Returned ? " back" : "", (unsigned long long)Player.FirstTick, (unsigned long long)Player.Reached,
               (unsigned long long)Player.Rollbacks, (unsigned long long)Player.MaxDepth, (unsigned long long)Player.ReRun, (unsigned long long)Player.WrongFinals,
               (unsigned long long)Player.HashesMatched, Player.Service.Sent.size(), Player.EndText.empty() ? "" : "; ended: ", Player.EndText.c_str());
    }
    for (size_t i = 0; i < Expected.size(); i++)
    {
        const EXPECTED & e = Expected[i];
        printf("  result %zu: %s at tick %u, round of %u ticks, humans %X, scores %u %u %u %u\n", i + 1, Layout(e.Board).Name, e.ScoreTick, e.RoundTicks, e.Humans, e.Score[0], e.Score[1],
               e.Score[2], e.Score[3]);
    }
}

bool MATCH::Agreed(size_t Result, const std::vector<int> & Who, uint8_t Connected)
{
    if (Result >= Expected.size())
    {
        return false;
    }
    const EXPECTED & e = Expected[Result];
    std::vector<uint8_t> First;
    bool All = true;
    for (size_t w = 0; w < Who.size(); w++)
    {
        const std::vector<REPORT> & Sent = Players[Who[w]]->Service.Sent;
        size_t Times = 0;
        for (size_t i = 0; i < Sent.size(); i++)
        {
            const REPORT & r = Sent[i];
            if (r.ScoreTick != e.ScoreTick)
            {
                continue;
            }
            Times++;
            bool Right = r.Game == 1 && r.Board == e.Board && r.RoundTicks == e.RoundTicks && r.HumanMask == e.Humans && memcmp(r.Score, e.Score, sizeof(e.Score)) == 0 &&
                         r.ConnectedMask == Connected && r.OwnPort == Players[Who[w]]->m_Port && r.CheckTick >= r.ScoreTick && r.CheckTick < r.ScoreTick + 30 && r.CheckTick % 30 == 0;
            std::vector<uint8_t> Shared;
            EncodeShared(r, Shared);
            First = First.empty() ? Shared : First;
            if (!Right || Shared != First || getenv("SCORE_MATCH_VERBOSE") != nullptr)
            {
                printf("  player %d's report for tick %u: match %02X%02X board %u round %u humans %X connected %X check %u %016llX version %u game file %s names %s/%s/%s/%s scores %u %u %u %u%s\n",
                       Players[Who[w]]->m_Port + 1, r.ScoreTick, r.MatchId[0], r.MatchId[1], r.Board, r.RoundTicks, r.HumanMask, r.ConnectedMask, r.CheckTick, (unsigned long long)r.CheckHash,
                       r.AppVersion, r.Rom.c_str(), r.Name[0].c_str(), r.Name[1].c_str(), r.Name[2].c_str(), r.Name[3].c_str(), r.Score[0], r.Score[1], r.Score[2], r.Score[3],
                       Shared != First ? " (differs from the first)" : "");
                All = All && Right && Shared == First;
            }
        }
        if (Times != 1)
        {
            printf("  player %d sent %zu reports for result %zu (tick %u)\n", Players[Who[w]]->m_Port + 1, Times, Result + 1, e.ScoreTick);
            All = false;
        }
    }
    return All;
}

static size_t CountLines(const CPlayer & Player, const char * Kind, const char * Part)
{
    size_t Count = 0;
    for (size_t i = 0; i < Player.Lines.size(); i++)
    {
        Count += Player.Lines[i].compare(0, strlen(Kind), Kind) == 0 && Player.Lines[i].find(Part) != std::string::npos ? 1 : 0;
    }
    return Count;
}

// Nobody ever reported anything but what the console alone gives
static void CheckNoWrongReport(MATCH & Match)
{
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        const std::vector<REPORT> & Sent = Match.Players[p]->Service.Sent;
        for (size_t i = 0; i < Sent.size(); i++)
        {
            bool Found = false;
            for (size_t e = 0; e < Match.Expected.size(); e++)
            {
                const EXPECTED & x = Match.Expected[e];
                Found = Found || (x.ScoreTick == Sent[i].ScoreTick && x.Board == Sent[i].Board && x.RoundTicks == Sent[i].RoundTicks && x.Humans == Sent[i].HumanMask &&
                                  memcmp(x.Score, Sent[i].Score, sizeof(x.Score)) == 0);
            }
            CHECK(Found);
        }
    }
}

// The server holds exactly the results in Truth, once each, and its boards
// and the copy every player has are what they must be
static void CheckStored(SERVER & Server, const TRUE_BOARDS & Truth, MATCH * Last)
{
    std::vector<STORED_RESULT> Stored = Server.Results();
    CHECK(Stored.size() == Truth.Results);
    std::set<std::string> Keys;
    for (size_t i = 0; i < Stored.size(); i++)
    {
        Keys.insert(std::string((const char *)Stored[i].MatchId, 32) + std::to_string(Stored[i].ScoreTick));
    }
    CHECK(Keys.size() == Stored.size());
    CheckBoards(Server.Boards(), Truth, "server", true);
    for (size_t p = 0; Last != nullptr && p < Last->Players.size(); p++)
    {
        BOARDS Copy;
        uint32_t Serial = 0;
        if (!Last->Players[p]->Quitted && Last->Players[p]->Service.Boards(Copy, Serial))
        {
            CheckBoards(Copy, Truth, "a player's copy", false);
        }
    }
}

// The usual end: everyone played to the end and every reportable result was
// reported by all, stored once and shown right
static void CheckWholeMatch(MATCH & Match, TRUE_BOARDS & Truth, size_t Results)
{
    if (!Match.Ran)
    {
        return;
    }
    std::vector<int> Everyone;
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        Everyone.push_back((int)p);
        // (ending after the last tick is only the others having stopped)
        CHECK(Match.Players[p]->EndText.empty() || Match.Players[p]->Reached >= Match.Plan.Ticks);
        CHECK(Match.Players[p]->HashesMatched > 0);
        CHECK(Match.Players[p]->Service.Sent.size() == Results);
        CHECK(CountLines(*Match.Players[p], "score-report,", "saved by the leaderboard") == Results);
    }
    CHECK(Match.Expected.size() == Results);
    // Nobody went away: the results are the ones worked out beforehand
    CHECK(Match.Guess.size() == Match.Expected.size());
    for (size_t i = 0; i < Match.Expected.size() && i < Match.Guess.size(); i++)
    {
        CHECK(Match.Guess[i].ScoreTick == Match.Expected[i].ScoreTick && memcmp(Match.Guess[i].Score, Match.Expected[i].Score, 16) == 0);
        CHECK(Match.Agreed(i, Everyone, (uint8_t)((1u << Match.Players.size()) - 1)));
    }
    CheckNoWrongReport(Match);
    for (size_t i = 0; i < Match.Truth.size(); i++)
    {
        Truth.Add(Match.Truth[i]);
    }
    CheckStored(Match.Server, Truth, &Match);
}

// ---------------------------------------------------------------------------
// The cases
// ---------------------------------------------------------------------------

static MATCH_PLAN Plan(int Players, uint32_t Delay, double LagMs, double JitterMs, double LossPercent, const std::vector<ROUND> & Rounds)
{
    static const char * const Names[4] = {"Ana", "Ben", "Cleo", "Dan"};
    MATCH_PLAN Out;
    Out.Delay = Delay;
    Out.Rounds = Rounds;
    for (int p = 0; p < Players; p++)
    {
        PLAYER_PLAN Player;
        Player.Name = Names[p];
        Player.LagMs = LagMs;
        Player.JitterMs = JitterMs;
        Player.LossPercent = LossPercent;
        Out.Players.push_back(Player);
    }
    return Out;
}

static uint64_t TotalRollbacks(const MATCH & Match)
{
    uint64_t Total = 0;
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        Total += Match.Players[p]->Rollbacks;
    }
    return Total;
}
static uint64_t Deepest(const MATCH & Match)
{
    uint64_t Most = 0;
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        Most = (std::max)(Most, Match.Players[p]->MaxDepth);
    }
    return Most;
}
static uint64_t WrongFinals(const MATCH & Match)
{
    uint64_t Total = 0;
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        Total += Match.Players[p]->WrongFinals;
    }
    return Total;
}

static void SimpleCase(const MATCH_PLAN & ThePlan, size_t Results, bool Laggy)
{
    SERVER Server;
    MATCH Match(ThePlan, Server);
    Match.Run();
    TRUE_BOARDS Truth;
    CheckWholeMatch(Match, Truth, Results);
    if (Laggy)
    {
        CHECK(TotalRollbacks(Match) > 100);
        CHECK(Deepest(Match) >= 5);
        // The point of it all: final results were seen on guessed ticks,
        // turned out wrong and were never reported
        CHECK(WrongFinals(Match) > 0);
    }
}

static void TwoClean()
{
    SimpleCase(Plan(2, 2, 1, 0, 0, {{3, 2750, 0x3, false, false}, {0, 500, 0x3, false, false}, {8, 1250, 0x3, false, false}}), 2, false);
}
static void ThreeClean()
{
    SimpleCase(Plan(3, 2, 1, 0, 0, {{8, 1250, 0x7, false, false}, {1, 2750, 0x7, false, false}}), 2, false);
}
static void FourClean()
{
    SimpleCase(Plan(4, 2, 1, 0, 0, {{9, 2750, 0xF, false, false}, {0, 500, 0xF, false, false}, {4, 2750, 0xF, false, false}}), 2, false);
}
static void TwoLag()
{
    SimpleCase(Plan(2, 2, 100, 8, 3, {{8, 1250, 0x3, false, false}, {1, 2750, 0x3, false, false}}), 2, true);
}
static void ThreeLag()
{
    SimpleCase(Plan(3, 2, 50, 8, 3, {{3, 2750, 0x7, false, false}, {8, 1250, 0x7, false, false}}), 2, true);
}
static void FourLag()
{
    SimpleCase(Plan(4, 2, 50, 8, 3, {{8, 1250, 0xF, false, false}, {0, 400, 0xF, false, false}, {1, 2750, 0xF, false, false}}), 2, true);
}
static void HeavyCase(int Players)
{
    uint8_t All = (uint8_t)((1u << Players) - 1);
    // No input delay, everyone mashing: every guess is wrong. Jitter above
    // the lag puts packets out of order.
    MATCH_PLAN p = Plan(Players, 0, 45, 60, 12, {{8, 1250, All, false, false}, {8, 1250, All, false, true}});
    for (size_t i = 0; i < p.Players.size(); i++)
    {
        p.Players[i].Style = Style_Masher;
        p.Players[i].SpikeEverySec = 5;
        p.Players[i].SpikeHoldMs = 250;
        p.Players[i].SpikeDropMs = 100;
    }
    SimpleCase(p, 2, true);
}
static void TwoHeavy()
{
    HeavyCase(2);
}
static void FourHeavy()
{
    HeavyCase(4);
}

// Computer slots, and a slot the game calls human that no player is on
static void Humans()
{
    SERVER Server;
    MATCH Match(Plan(3, 2, 10, 5, 1, {{8, 1250, 0x5, false, false}, {8, 1250, 0xF, false, true}, {3, 2750, 0x5, false, false}}), Server);
    Match.Run();
    TRUE_BOARDS Truth;
    CheckWholeMatch(Match, Truth, 3);
    std::vector<STORED_RESULT> Stored = Server.Results();
    for (size_t i = 0; i < Stored.size(); i++)
    {
        CHECK(Stored[i].Players.size() == 3); // the fourth port has no player
        for (size_t p = 0; p < Stored[i].Players.size(); p++)
        {
            CHECK(Stored[i].Players[p].Human == ((Stored[i].HumanMask >> Stored[i].Players[p].Port) & 1));
        }
    }
    // Ben was a computer player in Furret's Frolic
    CHECK(RowsText(Server.Boards(), 3).find("Ben") == std::string::npos);
    CHECK(!RowsText(Server.Boards(), 3).empty());
}

// Every scored minigame once
static void AllGames()
{
    std::vector<ROUND> Rounds;
    for (uint16_t Board = 1; Board <= 10; Board++)
    {
        Rounds.push_back({Board, Layout(Board).Shortest + 50, 0x3, false, false});
    }
    SimpleCase(Plan(2, 2, 3, 2, 1, Rounds), 10, false);
}

// Matches of different app versions and game files into the same boards,
// the same nicknames again, and the server started anew in between
static void Versions()
{
    SERVER Server;
    TRUE_BOARDS Truth;
    struct ONE
    {
        uint32_t App, Rom1, Rom2;
        const char * Names[3];
        int Players;
    };
    const ONE Matches[] = {
        {2, 0xAAAA0001, 0x00000001, {"Ana", "Ben", ""}, 2},
        {3, 0xBBBB0002, 0x00000002, {"ana", "Cleo", ""}, 2},   // the same nickname, other capitals
        {3, 0xAAAA0001, 0x00000001, {"Ben", "BEN", "Ana"}, 3}, // one nickname twice in a match
        {7, 0xCCCC0003, 0x00000003, {"Dan", "Ana", ""}, 2},
    };
    std::set<std::string> MatchIds;
    for (size_t m = 0; m < sizeof(Matches) / sizeof(Matches[0]); m++)
    {
        const ONE & One = Matches[m];
        MATCH_PLAN p = Plan(One.Players, 2, 2, 1, 0, {{8, 1250, (uint8_t)((1u << One.Players) - 1), false, false}});
        p.Seed = (uint32_t)m + 10;
        for (int i = 0; i < One.Players; i++)
        {
            p.Players[i].Name = One.Names[i];
            p.Players[i].AppVersion = One.App;
            p.Players[i].Rom1 = One.Rom1;
            p.Players[i].Rom2 = One.Rom2;
        }
        printf("  match %zu: app version %u, game file %08X%08X\n", m + 1, One.App, One.Rom1, One.Rom2);
        MATCH Match(p, Server);
        Match.Run();
        CheckWholeMatch(Match, Truth, 1);
        std::vector<STORED_RESULT> Stored = Server.Results();
        CHECK(Stored.size() == m + 1);
        if (Stored.size() == m + 1)
        {
            CHECK(Stored[m].AppVersion == One.App);
            CHECK(Stored[m].Rom == stdstr_f("%08X%08X", One.Rom1, One.Rom2));
            MatchIds.insert(std::string((const char *)Stored[m].MatchId, 32));
        }
        if (m == 1)
        {
            Server.Restart();
            CheckStored(Server, Truth, nullptr);
        }
    }
    CHECK(MatchIds.size() == 4);
    Server.Restart();
    CheckStored(Server, Truth, nullptr);
}

// Players of one match with different app versions or game files. The lobby
// does not allow it; should it happen, nothing is stored.
static void MixedVersions()
{
    for (int Kind = 0; Kind < 2; Kind++)
    {
        printf("  %s\n", Kind == 0 ? "one player has another app version" : "one player has another game file");
        SERVER Server;
        MATCH_PLAN p = Plan(3, 2, 2, 1, 0, {{8, 1250, 0x7, false, false}});
        p.Players[2].AppVersion = Kind == 0 ? 3 : 2;
        p.Players[1].Rom1 = Kind == 1 ? 0x99999999 : p.Players[1].Rom1;
        MATCH Match(p, Server);
        Match.Run();
        CHECK(Match.Expected.size() == 1);
        CheckNoWrongReport(Match);
        for (size_t i = 0; i < Match.Players.size(); i++)
        {
            CHECK(Match.Players[i]->Service.Sent.size() == 1);
            CHECK(CountLines(*Match.Players[i], "score-report,", "saved by the leaderboard") == 0);
        }
        CHECK(Server.Logged("CONFLICT") == 1);
        CheckStored(Server, TRUE_BOARDS(), nullptr);
    }
}

// Results the leaderboard must not take
static void Refused()
{
    SERVER Server;
    // Above the highest score; too short; then one that counts
    MATCH Match(Plan(2, 2, 5, 3, 1, {{8, 1250, 0x3, true, false}, {8, 600, 0x3, false, false}, {8, 1250, 0x3, false, false}}), Server);
    Match.Run();
    CHECK(Match.Expected.size() == 3);
    if (Match.Expected.size() != 3)
    {
        return;
    }
    CHECK(Match.Expected[0].Score[0] == 1000);
    CHECK(Match.Expected[1].RoundTicks < 1200);
    CheckNoWrongReport(Match);
    TRUE_BOARDS Truth;
    for (size_t p = 0; p < 2; p++)
    {
        CPlayer & Player = *Match.Players[p];
        CHECK(Player.Service.Sent.size() == 2); // the short round is not even sent
        CHECK(CountLines(Player, "score-latch,", "NOT reported: round too short") == 1);
        CHECK(CountLines(Player, "score-report,", "score out of range") == 1);
        CHECK(CountLines(Player, "score-report,", "saved by the leaderboard") == 1);
    }
    if (Match.Truth.size() == 2)
    {
        Truth.Add(Match.Truth[1]);
        // An app that sends the short round all the same
        for (size_t p = 0; p < 2; p++)
        {
            REPORT Short = Match.Players[p]->Service.Sent[1];
            Short.ScoreTick = Match.Expected[1].ScoreTick;
            Short.RoundTicks = Match.Expected[1].RoundTicks;
            Match.Players[p]->Service.Submit(Short);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        for (size_t p = 0; p < 2; p++)
        {
            std::vector<std::string> Lines = Match.Players[p]->Service.TakeLog();
            Match.Players[p]->Lines.insert(Match.Players[p]->Lines.end(), Lines.begin(), Lines.end());
            CHECK(CountLines(*Match.Players[p], "score-report,", "round too short") == 1);
        }
    }
    CheckStored(Server, Truth, &Match);
}

// Every player behind one internet address: refused
static void OneAddress()
{
    SERVER Server(false);
    MATCH Match(Plan(3, 2, 2, 1, 0, {{8, 1250, 0x7, false, false}}), Server);
    Match.Run();
    CHECK(Match.Expected.size() == 1);
    CHECK(Match.Agreed(0, {0, 1, 2}, 7));
    for (size_t p = 0; p < Match.Players.size(); p++)
    {
        CHECK(CountLines(*Match.Players[p], "score-report,", "shares one internet address") == 1);
    }
    CheckStored(Server, TRUE_BOARDS(), nullptr);
}

// A player goes in the middle of a round: the others' scores count, the
// player who went gets no row
static void DropMidRound(QUIT Kind)
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 20, 5, 1, {{8, 1500, 0xF, false, false}, {8, 1250, 0xF, false, false}});
    p.RealTime = true;
    p.Players[2].Quit = Kind;
    p.Players[2].QuitTick = 500;
    MATCH Match(p, Server);
    Match.Run();
    CHECK(Match.Expected.size() == 2);
    CheckNoWrongReport(Match);
    CHECK(Match.Players[2]->Service.Sent.empty());
    TRUE_BOARDS Truth;
    for (size_t i = 0; i < 2; i++)
    {
        CHECK(Match.Agreed(i, {0, 1, 3}, 0xB));
    }
    for (size_t i = 0; i < Match.Truth.size(); i++)
    {
        Truth.Add(Match.Truth[i]);
    }
    CheckStored(Server, Truth, &Match);
    CHECK(Truth.Results == 2);
    CHECK(RowsText(Server.Boards(), 8).find("Cleo") == std::string::npos);
}
static void DropLeaves()
{
    DropMidRound(Quit_Leaves);
}
static void DropDies()
{
    DropMidRound(Quit_Dies);
}

// A player leaves within a moment of the result, a few ticks earlier or
// later each time. A result may be lost this way (known limit), but nothing
// wrong is ever stored, and the next round counts again.
static void DropAtResult()
{
    int Stored = 0, Tries = 0;
    for (int Offset = -6; Offset <= 36; Offset += 6)
    {
        SERVER Server;
        MATCH_PLAN p = Plan(3, 2, 15, 4, 1, {{8, 1250, 0x7, false, false}, {8, 1250, 0x7, false, false}});
        p.Players[2].Quit = Quit_Leaves;
        p.Players[2].QuitTick = (uint64_t)((int)MATCH::Foresee(p)[0].ScoreTick + Offset);
        MATCH Match(p, Server);
        Match.Run();
        CHECK(Match.Expected.size() == 2);
        if (Match.Expected.size() != 2)
        {
            continue;
        }
        CheckNoWrongReport(Match);
        CHECK(Match.Agreed(1, {0, 1}, 0x3));
        // Whatever is still waiting is given up
        size_t Waiting = Server.Pending();
        Server.SkipTime(601000);
        std::vector<STORED_RESULT> Results = Server.Results();
        bool FirstStored = Results.size() == 2;
        Tries++;
        Stored += FirstStored ? 1 : 0;
        printf("  left at tick %+d from the result: %s\n", Offset,
               FirstStored ? "stored" : (Server.Logged("CONFLICT") != 0 ? "lost, the reports differ" : (Waiting != 0 ? "lost, a report never came" : "lost")));
        TRUE_BOARDS Truth;
        for (size_t i = 0; i < Match.Truth.size(); i++)
        {
            if (FirstStored || Match.Truth[i].ScoreTick != Match.Expected[0].ScoreTick)
            {
                Truth.Add(Match.Truth[i]);
            }
        }
        CheckStored(Server, Truth, nullptr);
    }
    printf("  %d of %d results stored although a player left around that moment\n", Stored, Tries);
}

// A player's PC dies two seconds before the result: for 5 s everyone still
// counts that player as playing, so the result waits for a report that never
// comes and is thrown away. The next round counts again.
static void DiesBeforeResult()
{
    SERVER Server;
    MATCH_PLAN p = Plan(3, 2, 15, 4, 1, {{8, 1250, 0x7, false, false}, {8, 1250, 0x7, false, false}});
    p.RealTime = true;
    p.Players[2].Quit = Quit_Dies;
    p.Players[2].QuitTick = MATCH::Foresee(p)[0].ScoreTick - 120;
    MATCH Match(p, Server);
    Match.Run();
    CHECK(Match.Expected.size() == 2);
    CheckNoWrongReport(Match);
    CHECK(Match.Agreed(0, {0, 1}, 0x7));
    CHECK(Match.Agreed(1, {0, 1}, 0x3));
    CHECK(Server.Pending() == 1);
    CHECK(Server.Results().size() == 1);
    Server.SkipTime(601000);
    CHECK(Server.Logged("no report for port 3") == 1);
    TRUE_BOARDS Truth;
    if (Match.Truth.size() == 2)
    {
        Truth.Add(Match.Truth[1]);
    }
    CheckStored(Server, Truth, nullptr);
}

// A player's PC freezes for 2 s just before the result: the round ends for
// the others while that player is far behind and catches up afterwards
static void FarBehind()
{
    SERVER Server;
    MATCH_PLAN p = Plan(3, 2, 20, 5, 1, {{8, 1250, 0x7, false, false}, {8, 1250, 0x7, false, false}});
    p.RealTime = true;
    p.Players[1].FreezeTick = MATCH::Foresee(p)[0].ScoreTick - 60;
    p.Players[1].FreezeMs = 2000;
    MATCH Match(p, Server);
    Match.Run();
    CHECK(Match.Expected.size() == 2);
    CheckNoWrongReport(Match);
    CHECK(CountLines(*Match.Players[0], "fill,", "") == 1);
    CHECK(CountLines(*Match.Players[1], "catchup,", "") >= 1);
    TRUE_BOARDS Truth;
    for (size_t i = 0; i < 2; i++)
    {
        CHECK(Match.Agreed(i, {0, 1, 2}, 0x7));
    }
    for (size_t i = 0; i < Match.Truth.size(); i++)
    {
        Truth.Add(Match.Truth[i]);
    }
    CHECK(Truth.Results == 2);
    CheckStored(Server, Truth, &Match);
}

// Every result of a match in which players went and came back: whoever the
// host lists for it (ConnectedMask) reported exactly the same, nobody else
// reported it, and it is stored unless nobody but the host was in it.
// Returns the host's masks, in order.
static std::vector<uint8_t> CheckEveryResult(MATCH & Match, TRUE_BOARDS & Truth)
{
    std::vector<uint8_t> Masks;
    CheckNoWrongReport(Match);
    // Everybody has the same tick for each return (a player who came back
    // later may not have heard of an earlier one)
    for (size_t r = Match.Plan.Players.size(); r < Match.Players.size(); r++)
    {
        int Port = Match.Players[r]->m_Port;
        uint64_t Tick = Match.Players[0]->BackTick[Port];
        printf("  player %d is back from tick %llu on\n", Port + 1, (unsigned long long)Tick);
        CHECK(Tick > Match.Players[r]->FirstTick);
        for (size_t p = 0; p < Match.Players.size(); p++)
        {
            const CPlayer & Player = *Match.Players[p];
            CHECK(Player.BackTick[Port] == Tick || Player.Quitted || (Player.m_Returned && p != r && Player.BackTick[Port] == 0));
        }
    }
    CHECK(Match.Truth.size() == Match.Expected.size());
    for (size_t i = 0; i < Match.Truth.size() && i < Match.Expected.size(); i++)
    {
        const REPORT & Report = Match.Truth[i];
        std::vector<int> Who;
        for (size_t p = 0; p < Match.Players.size(); p++)
        {
            bool In = ((Report.ConnectedMask >> Match.Players[p]->m_Port) & 1) != 0 && (!Match.Players[p]->Quitted || Match.Players[p]->Reached > Report.CheckTick);
            size_t Sent = 0;
            for (size_t r = 0; r < Match.Players[p]->Service.Sent.size(); r++)
            {
                Sent += Match.Players[p]->Service.Sent[r].ScoreTick == Report.ScoreTick ? 1 : 0;
            }
            if (In)
            {
                Who.push_back((int)p);
            }
            else
            {
                CHECK(Sent == 0);
            }
        }
        CHECK(Match.Agreed(i, Who, Report.ConnectedMask));
        if ((Report.ConnectedMask & (Report.ConnectedMask - 1)) != 0)
        {
            Truth.Add(Report);
        }
        Masks.push_back(Report.ConnectedMask);
        printf("  result %zu counts for ports %X\n", i + 1, Report.ConnectedMask);
    }
    CHECK(Match.Server.Pending() == 0);
    CheckStored(Match.Server, Truth, &Match);
    return Masks;
}

// Four rounds: a player's PC dies in the first, the player comes back in the
// middle of the third. The first three count for the other three (the
// returned player never saw the third start, so it is out of that one for
// everybody). The fourth counts for all four.
static void Rejoin()
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 15, 4, 1, {{8, 1250, 0xF, false, false}, {8, 1250, 0xF, false, false}, {8, 1500, 0xF, false, false}, {8, 1250, 0xF, false, false}});
    p.RealTime = true;
    p.Players[2].Quit = Quit_Dies;
    p.Players[2].QuitTick = 200;
    p.Returns.push_back({2, MATCH::Foresee(p)[1].ScoreTick + 500, 300});
    MATCH Match(p, Server);
    Match.Run();
    CHECK(Match.Expected.size() == 4);
    if (Match.Expected.size() != 4)
    {
        return;
    }
    CPlayer & Back = *Match.Players[4];
    CHECK(Back.FirstTick > Match.Expected[2].LoadTick && Back.FirstTick < Match.Expected[2].ScoreTick);
    TRUE_BOARDS Truth;
    CHECK(CheckEveryResult(Match, Truth) == std::vector<uint8_t>({0xB, 0xB, 0xB, 0xF}));
    CHECK(Truth.Results == 4 && Back.Service.Sent.size() == 1);
}

// The same with a minigame that stays loaded when the players pick "Play
// again" (the Pokemon Stadium 2 ones): the returned player counts again from
// the next round, although the minigame was never unloaded
static void RejoinPlayAgain()
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 15, 4, 1, {{4, 1800, 0xF, false, false}, {4, 1200, 0xF, false, true}, {4, 700, 0xF, false, true}});
    p.RealTime = true;
    p.Players[2].Quit = Quit_Dies;
    p.Players[2].QuitTick = 200;
    p.Returns.push_back({2, 900, 300});
    MATCH Match(p, Server);
    Match.Run();
    CHECK(Match.Expected.size() == 3);
    if (Match.Expected.size() != 3)
    {
        return;
    }
    CPlayer & Back = *Match.Players[4];
    CHECK(Back.FirstTick > Match.Expected[0].LoadTick && Back.FirstTick < Match.Expected[0].ScoreTick);
    TRUE_BOARDS Truth;
    CHECK(CheckEveryResult(Match, Truth) == std::vector<uint8_t>({0xB, 0xF, 0xF}));
    CHECK(Truth.Results == 3 && Back.Service.Sent.size() == 2);
}

// A player comes back within moments of the next round's start, a little
// earlier or later each time. The players hear of the return at different
// moments; still they all have to agree whether that round counts for the
// returned player, and it is never lost.
static void RejoinAtRoundStart()
{
    std::vector<std::thread> Threads;
    std::atomic<int> In(0), Out(0);
    for (int Try = 0; Try < 6; Try++)
    {
        Threads.emplace_back([Try, &In, &Out]() {
            SERVER Server;
            MATCH_PLAN p = Plan(4, 2, 60, 20, 2, {{4, 700, 0xF, false, false}, {4, 700, 0xF, false, Try % 2 == 1}, {4, 700, 0xF, false, false}});
            p.RealTime = true;
            p.Players[2].Quit = Quit_Leaves;
            p.Players[2].QuitTick = 100;
            // Coming back takes a second or two all told
            p.Returns.push_back({2, MATCH::Foresee(p)[1].LoadTick - 190 + 30 * (uint64_t)Try, 100});
            MATCH Match(p, Server);
            Match.Run();
            TRUE_BOARDS Truth;
            std::vector<uint8_t> Masks = CheckEveryResult(Match, Truth);
            CHECK(Masks.size() == 3 && Truth.Results == 3);
            if (Masks.size() == 3)
            {
                CHECK(Masks[0] == 0xB && Masks[2] == 0xF);
                (Masks[1] == 0xF ? In : Out)++;
            }
        });
    }
    for (size_t i = 0; i < Threads.size(); i++)
    {
        Threads[i].join();
    }
    printf("  the round counted for the returned player %d times and without that player %d times\n", (int)In, (int)Out);
}

// Four players; one leaves for good, another one's PC dies and that player
// comes back in the middle of the first round. It counts for the two who
// played it all, the next one for the three who are there.
static void RejoinOneGone()
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 15, 4, 1, {{8, 1250, 0xF, false, false}, {8, 1250, 0xF, false, false}});
    p.RealTime = true;
    p.Players[1].Quit = Quit_Leaves;
    p.Players[1].QuitTick = 300;
    p.Players[2].Quit = Quit_Dies;
    p.Players[2].QuitTick = 200;
    p.Returns.push_back({2, 800, 100});
    MATCH Match(p, Server);
    Match.Run();
    TRUE_BOARDS Truth;
    CHECK(CheckEveryResult(Match, Truth) == std::vector<uint8_t>({0x9, 0xD}));
    CHECK(Truth.Results == 2 && Match.Players[4]->Service.Sent.size() == 1);
}

// Two players leave and both come back, one of them on a PC that needs very
// long to load. The first one back must know that the other is still out.
static void RejoinTwo()
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 15, 4, 1, {{4, 700, 0xF, false, false}, {4, 700, 0xF, false, false}, {4, 700, 0xF, false, false}, {4, 1500, 0xF, false, false}});
    p.RealTime = true;
    p.Players[1].Quit = Quit_Leaves;
    p.Players[1].QuitTick = 100;
    p.Players[2].Quit = Quit_Leaves;
    p.Players[2].QuitTick = 150;
    p.Returns.push_back({1, 460, 1500});
    p.Returns.push_back({2, 300, 26000});
    MATCH Match(p, Server);
    Match.Run();
    TRUE_BOARDS Truth;
    std::vector<uint8_t> Masks = CheckEveryResult(Match, Truth);
    CHECK(Masks.size() == 4 && Masks[0] == 0x9 && Masks[1] == 0xB && Masks[3] == 0xF);
    CHECK(Truth.Results == 4);
}

// The result comes while a dropped player is loading the game to come back.
// That player is out of it, and out of the round after it too when that
// started before the player was back in play.
static void RejoinDuringResult()
{
    SERVER Server;
    MATCH_PLAN p = Plan(4, 2, 15, 4, 1, {{8, 1500, 0xF, false, false}, {8, 1250, 0xF, false, false}, {8, 1250, 0xF, false, false}});
    p.RealTime = true;
    p.Players[2].Quit = Quit_Dies;
    p.Players[2].QuitTick = 200;
    p.Returns.push_back({2, MATCH::Foresee(p)[0].ScoreTick - 150, 8000});
    MATCH Match(p, Server);
    Match.Run();
    TRUE_BOARDS Truth;
    CHECK(CheckEveryResult(Match, Truth) == std::vector<uint8_t>({0xB, 0xB, 0xF}));
    CPlayer & Back = *Match.Players[4];
    CHECK(Truth.Results == 3 && Back.Service.Sent.size() == 1);
    // The returned player's game ran the whole second round, partly to catch
    // up, and its reader took the result: not sent, like everyone expects
    CHECK(CountLines(Back, "score-report,", "came back in the middle of the round") == 1);
}

// Three players; one comes back in the middle of a round and the other
// joiner leaves in it: only the host played it all. One report is not
// enough, so nothing is stored. The next round counts for the two.
static void RejoinOneReporter()
{
    SERVER Server;
    MATCH_PLAN p = Plan(3, 2, 15, 4, 1, {{4, 1500, 0x7, false, false}, {4, 700, 0x7, false, false}});
    p.RealTime = true;
    p.Players[2].Quit = Quit_Leaves;
    p.Players[2].QuitTick = 100;
    p.Players[1].Quit = Quit_Leaves;
    p.Players[1].QuitTick = 1100;
    p.Returns.push_back({2, 300, 300});
    MATCH Match(p, Server);
    Match.Run();
    TRUE_BOARDS Truth;
    CHECK(CheckEveryResult(Match, Truth) == std::vector<uint8_t>({0x1, 0x5}));
    CHECK(Truth.Results == 1);
    CHECK(CountLines(*Match.Players[0], "score-report,", "saved by the leaderboard") == 1);
}

// Two players: when one PC dies the match is over (nobody can come back into
// it), and the round in progress is neither reported nor stored
static void TwoDies()
{
    SERVER Server;
    MATCH_PLAN p = Plan(2, 2, 15, 4, 1, {{8, 1250, 0x3, false, false}});
    p.RealTime = true;
    p.Players[1].Quit = Quit_Dies;
    p.Players[1].QuitTick = 600;
    MATCH Match(p, Server);
    Match.Run();
    CHECK(!Match.Players[0]->EndText.empty());
    CHECK(Match.Expected.empty() && Match.Players[0]->Service.Sent.empty() && Match.Players[1]->Service.Sent.empty());
    CHECK(Server.Pending() == 0);
    CheckStored(Server, TRUE_BOARDS(), nullptr);
}

// Joining with the host's address.
static void ByAddress()
{
    // The host has no connect-code server set. The app then has no
    // leaderboard to talk to, so the host reports nothing. As intended, no
    // such match is ever stored, whatever the others have set.
    {
        printf("  the host has no connect-code server\n");
        SERVER Server;
        MATCH_PLAN p = Plan(3, 2, 2, 1, 0, {{8, 1250, 0x7, false, false}});
        p.ByAddress = true;
        MATCH Match(p, Server);
        Match.Run();
        CHECK(Match.Expected.size() == 1);
        CheckNoWrongReport(Match);
        CHECK(Match.Players[0]->Service.Sent.empty());
        CHECK(CountLines(*Match.Players[0], "score-server,", "no connect-code server") == 1);
        for (size_t i = 0; i < Match.Players.size(); i++)
        {
            CHECK(CountLines(*Match.Players[i], "score-report,", "saved by the leaderboard") == 0);
        }
        Server.SkipTime(601000);
        CheckStored(Server, TRUE_BOARDS(), nullptr);
    }
    // The host has a connect code and the others typed the address: the same
    // match for everybody, so it counts
    {
        printf("  the host has a connect code, the others typed the address\n");
        SERVER Server;
        MATCH_PLAN p = Plan(3, 2, 2, 1, 0, {{8, 1250, 0x7, false, false}});
        p.TypedAddress = true;
        MATCH Match(p, Server);
        Match.Run();
        TRUE_BOARDS Truth;
        CheckWholeMatch(Match, Truth, 1);
    }
}

struct CASE
{
    const char * Name;
    void (*Run)();
    const char * What;
};
static const CASE g_Cases[] = {
    // The slow ones first: they run side by side
    {"rejoin", &Rejoin, "4 players, one PC dies, comes back in a later round"},
    {"drop-at-result", &DropAtResult, "3 players, one leaves around the moment of the result (8 matches)"},
    {"two-lag", &TwoLag, "2 players, 100 ms each way and 3% loss"},
    {"four-lag", &FourLag, "4 players, 50 ms each way (100 ms ping) and 3% loss"},
    {"three-lag", &ThreeLag, "3 players, 50 ms each way (100 ms ping) and 3% loss"},
    {"all-games", &AllGames, "2 players, all ten scored minigames in one match"},
    {"rejoin-during-result", &RejoinDuringResult, "4 players, the result comes while one is loading to come back"},
    {"rejoin-one-gone", &RejoinOneGone, "4 players, one left for good, another one comes back"},
    {"rejoin-play-again", &RejoinPlayAgain, "4 players, one comes back into a minigame that is played again and again"},
    {"rejoin-at-start", &RejoinAtRoundStart, "4 players, one comes back around the start of a round (6 matches)"},
    {"rejoin-two", &RejoinTwo, "4 players, two leave and come back, one of them takes 26 s to load"},
    {"rejoin-one-reporter", &RejoinOneReporter, "3 players, one comes back and the other joiner leaves in the same round"},
    {"two-dies", &TwoDies, "2 players, one PC dies mid-round"},
    {"drop-leaves", &DropLeaves, "4 players, one leaves mid-round"},
    {"drop-dies", &DropDies, "4 players, one PC dies mid-round"},
    {"dies-before-result", &DiesBeforeResult, "3 players, one PC dies 2 s before the result"},
    {"far-behind", &FarBehind, "3 players, one PC frozen for 2 s while the round ends"},
    {"two-clean", &TwoClean, "2 players, clean network: Furret's Frolic, a minigame without scores, Magikarp's Splash"},
    {"three-clean", &ThreeClean, "3 players, clean network: Magikarp's Splash, Gutsy Golbat"},
    {"four-clean", &FourClean, "4 players, clean network: Sushi-Go-Round, a minigame without scores, Barrier Ball"},
    {"two-heavy", &TwoHeavy, "2 players mashing, no input delay, 45-105 ms out of order, 12% loss, hiccups"},
    {"four-heavy", &FourHeavy, "4 players mashing, no input delay, 45-105 ms out of order, 12% loss, hiccups"},
    {"humans", &Humans, "3 players, computer slots and a human slot nobody plays"},
    {"versions", &Versions, "4 matches of 3 app versions and 3 game files, same nicknames, server restarts"},
    {"mixed-versions", &MixedVersions, "players of one match with different app versions or game files"},
    {"refused", &Refused, "score above the limit, round too short, then a good one"},
    {"one-address", &OneAddress, "3 players behind one internet address"},
    {"by-address", &ByAddress, "3 players who joined with the host's address, without and with a connect code"},
};

int main(int argc, char ** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && strcmp(argv[1], "list") == 0)
    {
        for (size_t i = 0; i < sizeof(g_Cases) / sizeof(g_Cases[0]); i++)
        {
            printf("%-22s %s\n", g_Cases[i].Name, g_Cases[i].What);
        }
        return 0;
    }
    bool Any = false;
    for (size_t i = 0; i < sizeof(g_Cases) / sizeof(g_Cases[0]); i++)
    {
        if (argc > 1 && strcmp(argv[1], g_Cases[i].Name) != 0)
        {
            continue;
        }
        Any = true;
        printf("%s: %s\n", g_Cases[i].Name, g_Cases[i].What);
        g_Cases[i].Run();
    }
    if (!Any)
    {
        printf("no such case: %s\n", argv[1]);
        return 2;
    }
    if (g_Failures != 0)
    {
        printf("  %d check(s) FAILED\n", (int)g_Failures);
    }
    return g_Failures == 0 ? 0 : 1;
}
