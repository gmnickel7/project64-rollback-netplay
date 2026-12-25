// Tests for the high-score reader, the result-screen list and their owner
// (NetplayScoreReader, NetplayScoreOverlay, NetplayHighScores). No emulator:
// the "game" is a made-up RDRAM image laid out like Minigame Master 64's.
//   sh Source/Project64-core/N64System/Netplay/Tests/run_score_reader_tests.sh
#include "NetplayScoreReader.h"
#include "NetplayHighScores.h"
#include "NetplayScoreBoards.h"
#include "NetplayScoreOverlay.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace NetplayScores;

static int g_Checks = 0, g_Failed = 0;
#define CHECK(Condition)                                                  \
    do                                                                    \
    {                                                                     \
        g_Checks += 1;                                                    \
        if (!(Condition))                                                 \
        {                                                                 \
            g_Failed += 1;                                                \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #Condition); \
        }                                                                 \
    } while (0)

// ---------------------------------------------------------------------------
// A made-up console memory, kept the way Project64 keeps RDRAM: 32-bit words
// in the PC's byte order. The writers below use the well-known rule for a
// little-endian PC on purpose (byte at address ^ 3) instead of the reader's
// own accessors, so the two are checked against each other.
// ---------------------------------------------------------------------------
struct IMAGE
{
    std::vector<uint8_t> Bytes;

    IMAGE() :
        Bytes(0x800000, 0)
    {
    }
    RDRAM_VIEW View() const
    {
        RDRAM_VIEW Ram = {Bytes.data(), (uint32_t)Bytes.size(), true};
        return Ram;
    }
    void W8(uint32_t Address, uint8_t Value)
    {
        Bytes[(Address - 0x80000000u) ^ 3] = Value;
    }
    void W16(uint32_t Address, uint16_t Value)
    {
        W8(Address, (uint8_t)(Value >> 8));
        W8(Address + 1, (uint8_t)Value);
    }
    void W32(uint32_t Address, uint32_t Value)
    {
        W16(Address, (uint16_t)(Value >> 16));
        W16(Address + 2, (uint16_t)Value);
    }
    // The engine's fragment table entry and the fragment's "FRAGMENT" tag
    void Load(uint32_t Table, uint16_t Id, uint32_t Address, uint32_t Size)
    {
        W32(Table + 8 * (Id - 0x810u), Address);
        W32(Table + 8 * (Id - 0x810u) + 4, Size);
        W32(Address + 8, 0x46524147);
        W32(Address + 12, 0x4D454E54);
    }
    void Unload(uint32_t Table, uint16_t Id)
    {
        uint32_t Address = 0;
        ReadU32(View(), Table + 8 * (Id - 0x810u), Address);
        W32(Table + 8 * (Id - 0x810u), 0);
        W32(Table + 8 * (Id - 0x810u) + 4, 0);
        if (Address != 0)
        {
            W32(Address + 8, 0);
            W32(Address + 12, 0);
        }
    }
};

static const uint32_t S2 = FragmentTableStadium2, S1 = FragmentTableStadium1;
static const uint32_t GameAt = 0x80200000u;   // where the tests load a game's fragment
static const uint32_t SharedAt = 0x80114C10u; // the Stadium 1 shared fragment (as measured)
static const uint32_t OtherAt = 0x80300000u;  // some other fragment of the same mode

static void SetScores(IMAGE & Ram, uint16_t Board, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const GAME_INFO * Game = FindGame(Board);
    uint32_t Values[4] = {a, b, c, d};
    for (uint32_t Slot = 0; Slot < 4; Slot++)
    {
        uint32_t Address = GameAt + Game->ScoreOffset + Game->Stride * Slot;
        if (Game->ScoreType == Score_S16)
        {
            Ram.W16(Address, (uint16_t)Values[Slot]);
        }
        else
        {
            Ram.W32(Address, Values[Slot]);
        }
    }
}

static void SetComFlags(IMAGE & Ram, uint16_t a, uint16_t b, uint16_t c, uint16_t d)
{
    uint16_t Flags[4] = {a, b, c, d};
    for (uint32_t Slot = 0; Slot < 4; Slot++)
    {
        Ram.W16(SharedAt + 0xFA30 + 2 * Slot, Flags[Slot]);
    }
}

// Feeds one tick straight to a reader; counts results
struct FEEDER
{
    CScoreReader Reader;
    uint32_t Tick = 0;
    int Results = 0;
    RESULT Last;

    bool Step(const IMAGE & Ram)
    {
        SAMPLE Sample;
        ReadSample(Ram.View(), Sample);
        RESULT Result;
        Tick += 1;
        if (Reader.Feed(Tick, Sample, Result))
        {
            Results += 1;
            Last = Result;
            return true;
        }
        return false;
    }
    void Run(const IMAGE & Ram, uint32_t Ticks)
    {
        for (uint32_t i = 0; i < Ticks; i++)
        {
            Step(Ram);
        }
    }
};

// ---------------------------------------------------------------------------

static void TestAccessors()
{
    IMAGE Ram;
    Ram.W32(0x80001000, 0x11223344);
    Ram.W8(0x80001004, 0xAB);
    Ram.W8(0x80001007, 0xCD);
    Ram.W16(0x8000100A, 0xBEEF);
    uint32_t Word = 0;
    uint16_t Half = 0;
    uint8_t Byte = 0;
    CHECK(ReadU32(Ram.View(), 0x80001000, Word) && Word == 0x11223344);
    CHECK(ReadU8(Ram.View(), 0x80001000, Byte) && Byte == 0x11);
    CHECK(ReadU8(Ram.View(), 0x80001001, Byte) && Byte == 0x22);
    CHECK(ReadU8(Ram.View(), 0x80001002, Byte) && Byte == 0x33);
    CHECK(ReadU8(Ram.View(), 0x80001003, Byte) && Byte == 0x44);
    CHECK(ReadU16(Ram.View(), 0x80001000, Half) && Half == 0x1122);
    CHECK(ReadU16(Ram.View(), 0x80001002, Half) && Half == 0x3344);
    CHECK(ReadU8(Ram.View(), 0x80001004, Byte) && Byte == 0xAB);
    CHECK(ReadU8(Ram.View(), 0x80001007, Byte) && Byte == 0xCD);
    CHECK(ReadU32(Ram.View(), 0x80001004, Word) && Word == 0xAB0000CD);
    CHECK(ReadU16(Ram.View(), 0x8000100A, Half) && Half == 0xBEEF);
    CHECK(ReadU32(Ram.View(), 0x80001008, Word) && Word == 0x0000BEEF);
    // The raw layout is what Project64 has: the game's byte 0 of a word is
    // the PC's byte 3
    CHECK(Ram.Bytes[0x1000] == 0x44 && Ram.Bytes[0x1003] == 0x11);
    // Bad addresses
    CHECK(!ReadU32(Ram.View(), 0x80001002, Word)); // not a multiple of 4
    CHECK(!ReadU16(Ram.View(), 0x80001001, Half));
    CHECK(!ReadU32(Ram.View(), 0x80800000, Word)); // past the end
    CHECK(!ReadU8(Ram.View(), 0x80800000, Byte));
    CHECK(!ReadU32(Ram.View(), 0x00001000, Word)); // not a KSEG0 address
    CHECK(ReadU32(Ram.View(), 0x807FFFFC, Word));
    CHECK(ReadU8(Ram.View(), 0x807FFFFF, Byte));
    RDRAM_VIEW None = {nullptr, 0, true};
    CHECK(!ReadU32(None, 0x80000000, Word));

    // A plain big-endian dump reads the same
    uint8_t Dump[8] = {0x11, 0x22, 0x33, 0x44, 0xAB, 0x00, 0xBE, 0xEF};
    RDRAM_VIEW Plain = {Dump, sizeof(Dump), false};
    CHECK(ReadU32(Plain, 0x80000000, Word) && Word == 0x11223344);
    CHECK(ReadU8(Plain, 0x80000004, Byte) && Byte == 0xAB);
    CHECK(ReadU16(Plain, 0x80000006, Half) && Half == 0xBEEF);
    CHECK(ReadU16(Plain, 0x80000002, Half) && Half == 0x3344);
}

static void TestTable()
{
    // The table agrees with the shared board table, one row per board
    size_t Count = 0, Boards = 0;
    const GAME_INFO * Games = GameTable(Count);
    BoardTable(Boards);
    CHECK(Count == 10 && Boards == 10);
    for (size_t i = 0; i < Count; i++)
    {
        const BOARD_INFO * Info = FindBoard(Game_MinigameMaster64, Games[i].Board);
        CHECK(Info != nullptr && std::string(Info->Name) == Games[i].Name);
        CHECK(FindGame(Games[i].Board) == &Games[i]);
        CHECK(FindPlace(Games[i].Board) != nullptr);
        CHECK(Games[i].HoldTicks == (Games[i].Board == 3 ? 10u : (Games[i].Board == 8 ? 20u : 2u)));
        CHECK(Games[i].ExpectedSize == 0); // sizes not known yet: NOT checked (see the header)
        CHECK(Games[i].BoxOffset == 0);    // "Play again" box signal not known yet
    }
    CHECK(FindGame(0) == nullptr && FindGame(11) == nullptr);
}

// Gutsy Golbat (Stadium 2 mode): play, FINISH, result, unload, and again
static void TestGolbatRound()
{
    IMAGE Ram;
    FEEDER Feed;
    const GAME_INFO * Game = FindGame(1);
    Feed.Run(Ram, 99); // menus: nothing loaded
    CHECK(Feed.Reader.State().Board == 0 && !Feed.Reader.State().FragmentLive);

    Ram.W8(HumanMaskStadium2, 0x05);
    Ram.W8(HumanMaskStadium2 + 1, 0);     // the selected game index next to it
    Ram.Load(S2, 0x840, OtherAt, 0x1000); // some other Stadium 2 fragment
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    Feed.Step(Ram); // tick 100: first seen live
    CHECK(Feed.Reader.State().Board == 1 && Feed.Reader.State().FragmentLive && Feed.Reader.State().RoundStartTick == 100);
    CHECK(Feed.Reader.State().LoadAddress == GameAt);
    // Play: the hearts change every tick, no final signal
    for (uint32_t i = 0; i < 2800; i++)
    {
        SetScores(Ram, 1, i % 12, 3, i % 7, 9);
        Feed.Step(Ram);
    }
    CHECK(Feed.Results == 0 && !Feed.Reader.State().ResultShowing);
    // FINISH (banner state 1): hearts can still drop
    Ram.W32(GameAt + Game->SignalOffset, 1);
    SetScores(Ram, 1, 11, 3, 6, 9);
    Feed.Run(Ram, 20);
    SetScores(Ram, 1, 10, 3, 6, 9);
    Feed.Run(Ram, 15);
    CHECK(Feed.Results == 0);
    // The winner banner (state 3)
    Ram.W32(GameAt + Game->SignalOffset, 3);
    uint32_t FinalTick = Feed.Tick + 1;
    CHECK(!Feed.Step(Ram)); // one read is not enough
    CHECK(Feed.Step(Ram));  // the second, identical one is
    CHECK(Feed.Results == 1);
    CHECK(Feed.Last.Game == 1 && Feed.Last.Board == 1 && Feed.Last.Rules == 1);
    CHECK(Feed.Last.ScoreTick == FinalTick + 1 && Feed.Last.RoundTicks == FinalTick + 1 - 100);
    CHECK(Feed.Last.HumanMask == 0x05);
    CHECK(Feed.Last.Score[0] == 10 && Feed.Last.Score[1] == 3 && Feed.Last.Score[2] == 6 && Feed.Last.Score[3] == 9);
    CHECK(Feed.Reader.State().ResultShowing && Feed.Reader.State().FinalTick == FinalTick);
    CHECK(Feed.Reader.State().Result.ScoreTick == Feed.Last.ScoreTick);
    // The result screen waits for a button: never a second result, even if
    // a value twitches
    Feed.Run(Ram, 1000);
    SetScores(Ram, 1, 10, 3, 6, 8);
    Feed.Run(Ram, 50);
    CHECK(Feed.Results == 1 && Feed.Reader.State().ResultShowing);
    // The minigame unloads: gone, and ready for the next round
    Ram.Unload(S2, Game->Fragment);
    Feed.Step(Ram);
    CHECK(!Feed.Reader.State().ResultShowing && !Feed.Reader.State().FragmentLive && Feed.Reader.State().Board == 0);
    Feed.Run(Ram, 200);
    CHECK(Feed.Results == 1);
    // Next round (the old values are still in memory, the banner too)
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    uint32_t Start = Feed.Tick + 1;
    Feed.Step(Ram);
    Feed.Step(Ram);
    CHECK(Feed.Results == 2 && Feed.Last.RoundTicks == 1 && Feed.Last.ScoreTick == Start + 1);
}

// Furret's Frolic: the state passes through 8 during play
static void TestFurretFlicker()
{
    IMAGE Ram;
    FEEDER Feed;
    const GAME_INFO * Game = FindGame(3);
    CHECK(Game->HoldTicks == 10);
    Ram.W8(HumanMaskStadium2, 0x0F);
    Ram.Load(S2, Game->Fragment, GameAt, 0x90000);
    SetScores(Ram, 3, 11, 1, 1, 5);
    Ram.W32(GameAt + Game->Signal2Offset, 1800); // frames left
    // The state cycles 0..10, staying on each value for a few ticks, with
    // steady scores: 8 comes by again and again
    for (uint32_t i = 0; i < 3000; i++)
    {
        Ram.W32(GameAt + Game->SignalOffset, (i / 6) % 11);
        Ram.W32(GameAt + Game->Signal2Offset, 1800 - i / 2);
        Feed.Step(Ram);
    }
    CHECK(Feed.Results == 0);
    // Even a long stay at 8 while time is left
    Ram.W32(GameAt + Game->SignalOffset, 8);
    Ram.W32(GameAt + Game->Signal2Offset, 5);
    Feed.Run(Ram, 60);
    CHECK(Feed.Results == 0);
    // Time is up, but the state still moves through 8 for a moment
    Ram.W32(GameAt + Game->Signal2Offset, 0);
    Feed.Run(Ram, 9);
    Ram.W32(GameAt + Game->SignalOffset, 9);
    Feed.Run(Ram, 3);
    CHECK(Feed.Results == 0);
    // The result: stays 8
    Ram.W32(GameAt + Game->SignalOffset, 8);
    uint32_t FinalTick = Feed.Tick + 1;
    Feed.Run(Ram, 9);
    CHECK(Feed.Results == 0);
    CHECK(Feed.Step(Ram));
    CHECK(Feed.Last.Board == 3 && Feed.Last.ScoreTick == FinalTick + 9 && Feed.Last.HumanMask == 0x0F);
    CHECK(Feed.Last.Score[0] == 11 && Feed.Last.Score[1] == 1 && Feed.Last.Score[2] == 1 && Feed.Last.Score[3] == 5);
    CHECK(Feed.Reader.State().FinalTick == FinalTick);
    Feed.Run(Ram, 500);
    CHECK(Feed.Results == 1);
}

// Scores still moving while the final signal is up, and broken values
static void TestValidation()
{
    IMAGE Ram;
    FEEDER Feed;
    const GAME_INFO * Game = FindGame(4); // Barrier Ball
    Ram.W8(HumanMaskStadium2, 0x03);
    Ram.Load(S2, Game->Fragment, GameAt, 0x10000);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    for (uint32_t i = 0; i < 30; i++)
    {
        SetScores(Ram, 4, i, 2, 3, 4);
        Feed.Step(Ram);
    }
    CHECK(Feed.Results == 0);
    Feed.Step(Ram);
    CHECK(Feed.Results == 1 && Feed.Last.Score[0] == 29);

    // No human at all, or bits above the four slots: not trusted
    IMAGE Ram2;
    FEEDER Feed2;
    Ram2.Load(S2, Game->Fragment, GameAt, 0x10000);
    Ram2.W32(GameAt + Game->SignalOffset, 3);
    Ram2.W8(HumanMaskStadium2, 0x00);
    Feed2.Run(Ram2, 20);
    Ram2.W8(HumanMaskStadium2, 0x35);
    Feed2.Run(Ram2, 20);
    CHECK(Feed2.Results == 0);
    // The mask changing between the two reads
    Ram2.W8(HumanMaskStadium2, 0x05);
    Feed2.Step(Ram2);
    Ram2.W8(HumanMaskStadium2, 0x07);
    Feed2.Step(Ram2);
    CHECK(Feed2.Results == 0);
    Feed2.Step(Ram2);
    CHECK(Feed2.Results == 1 && Feed2.Last.HumanMask == 0x07);
}

// Table pointers that only look right
static void TestStalePointers()
{
    const GAME_INFO * Egg = FindGame(5);
    // A pointer and size in the table, the final signal and scores in
    // memory, but no "FRAGMENT" tag there: the game is not loaded
    {
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u), GameAt);
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u) + 4, 0x40000);
        Ram.W32(GameAt + Egg->SignalOffset, 3);
        SetScores(Ram, 5, 40, 41, 42, 43);
        Feed.Run(Ram, 50);
        CHECK(Feed.Results == 0 && Feed.Reader.State().Board == 0);
        // Wrong tag text
        Ram.W32(GameAt + 8, 0x46524147);
        Ram.W32(GameAt + 12, 0x4D454E55);
        Feed.Run(Ram, 50);
        CHECK(Feed.Results == 0);
        // Pointers that cannot be: outside RDRAM, odd, zero size, huge size
        Ram.W32(GameAt + 12, 0x4D454E54);
        Feed.Run(Ram, 3);
        CHECK(Feed.Results == 1); // (the tag was the only thing missing)
        uint32_t Load = 0, Size = 0;
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u), 0x80900000);
        CHECK(!FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size));
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u), 0x00200000);
        CHECK(!FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size));
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u), GameAt + 2);
        CHECK(!FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size));
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u), GameAt);
        CHECK(FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size) && Load == GameAt && Size == 0x40000);
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u) + 4, 0);
        CHECK(!FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size));
        Ram.W32(S2 + 8 * (Egg->Fragment - 0x810u) + 4, 0x200000);
        CHECK(!FragmentLive(Ram.View(), S2, Egg->Fragment, Load, Size));
        CHECK(!FragmentLive(Ram.View(), S2, 0x80F, Load, Size));
    }
    // The Stadium 1 table's entry 0x868 holds a pointer at boot (seen in
    // Project64): without the tag it does not count, and Egg Emergency
    // (also 0x868, Stadium 2 table) is read normally
    {
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.W32(S1 + 8 * (0x868 - 0x810u), 0x80250000);
        Ram.W32(S1 + 8 * (0x868 - 0x810u) + 4, 0x9000);
        Ram.Load(S2, Egg->Fragment, GameAt, 0x40000);
        Ram.W32(GameAt + Egg->SignalOffset, 3);
        SetScores(Ram, 5, 40, 41, 42, 43);
        CHECK(EngineMode(Ram.View()) == Mode_Stadium2);
        Feed.Run(Ram, 2);
        CHECK(Feed.Results == 1 && Feed.Last.Board == 5 && Feed.Last.Score[3] == 43);
    }
    // Live fragments in both tables at once (never seen): trust neither
    {
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.Load(S1, 0x868, 0x80250000, 0x9000);
        Ram.Load(S2, Egg->Fragment, GameAt, 0x40000);
        Ram.W32(GameAt + Egg->SignalOffset, 3);
        SetScores(Ram, 5, 40, 41, 42, 43);
        uint16_t Live2 = 0, Live1 = 0;
        CHECK(EngineMode(Ram.View(), &Live2, &Live1) == Mode_None && Live2 == 1 && Live1 == 1);
        Feed.Run(Ram, 50);
        CHECK(Feed.Results == 0 && Feed.Reader.State().Board == 0);
    }
    // Two scored games loaded at once (never seen): neither
    {
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.Load(S2, Egg->Fragment, GameAt, 0x40000);
        Ram.Load(S2, FindGame(1)->Fragment, OtherAt, 0x30000);
        Ram.W32(GameAt + Egg->SignalOffset, 3);
        Feed.Run(Ram, 50);
        CHECK(Feed.Results == 0 && Feed.Reader.State().Board == 0);
    }
}

// Fragment id 0x868 is Egg Emergency in Stadium 2 mode and Sushi-Go-Round
// in Stadium 1 mode; the Stadium 2 mask byte is rubbish in Stadium 1 mode
static void TestSushiAndModeOverlap()
{
    const GAME_INFO * Sushi = FindGame(9);
    const GAME_INFO * Egg = FindGame(5);
    CHECK(Sushi->Fragment == 0x868 && Egg->Fragment == 0x868);
    IMAGE Ram;
    FEEDER Feed;
    Ram.W8(HumanMaskStadium2, 0xFF); // overwritten by the game in this mode
    Ram.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
    Ram.Load(S1, Sushi->Fragment, GameAt, 0x9000);
    SetComFlags(Ram, 0, 1, 0, 1);
    // What Egg Emergency would read at this address says "final": ignored
    Ram.W32(GameAt + Egg->SignalOffset, 3);
    CHECK(EngineMode(Ram.View()) == Mode_Stadium1);
    for (uint32_t i = 0; i < 2900; i++)
    {
        SetScores(Ram, 9, i * 10, 40, 80, 120);
        Ram.W32(GameAt + Sushi->SignalOffset, i % 5);
        Feed.Step(Ram);
    }
    CHECK(Feed.Results == 0 && Feed.Reader.State().Board == 9);
    // 5: the bill counts up. 6: final.
    SetScores(Ram, 9, 890, 2690, 4100, 1370);
    Ram.W32(GameAt + Sushi->SignalOffset, 5);
    Feed.Run(Ram, 100);
    CHECK(Feed.Results == 0);
    Ram.W32(GameAt + Sushi->SignalOffset, 6);
    Feed.Run(Ram, 2);
    CHECK(Feed.Results == 1 && Feed.Last.Board == 9 && Feed.Last.HumanMask == 0x05);
    CHECK(Feed.Last.Score[0] == 890 && Feed.Last.Score[1] == 2690 && Feed.Last.Score[2] == 4100 && Feed.Last.Score[3] == 1370);
    // 7: fading out, with the fragment still loaded: the result is off the
    // screen
    Ram.W32(GameAt + Sushi->SignalOffset, 7);
    Feed.Run(Ram, 2);
    CHECK(!Feed.Reader.State().ResultShowing && Feed.Reader.State().FragmentLive);
    Ram.Unload(S1, Sushi->Fragment);
    Ram.Unload(S1, SharedFragmentStadium1);
    Feed.Run(Ram, 10);
    CHECK(Feed.Results == 1 && Feed.Reader.State().Board == 0);

    // The same id in Stadium 2 mode is Egg Emergency
    Ram.W8(HumanMaskStadium2, 0x03);
    Ram.Load(S2, Egg->Fragment, GameAt, 0x40000);
    SetScores(Ram, 5, 21, 22, 23, 24);
    CHECK(EngineMode(Ram.View()) == Mode_Stadium2);
    Feed.Run(Ram, 2);
    CHECK(Feed.Results == 2 && Feed.Last.Board == 5 && Feed.Last.HumanMask == 0x03 && Feed.Last.Score[0] == 21);

    // Stadium 1 mode, broken values: a negative bill, a COM flag that is
    // neither 0 nor 1, no shared fragment, nobody human
    IMAGE Bad;
    FEEDER BadFeed;
    Bad.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
    Bad.Load(S1, Sushi->Fragment, GameAt, 0x9000);
    Bad.W32(GameAt + Sushi->SignalOffset, 6);
    SetComFlags(Bad, 0, 1, 0, 1);
    SetScores(Bad, 9, 890, 0xFFFFFFF6u, 4100, 1370);
    BadFeed.Run(Bad, 20);
    SetScores(Bad, 9, 890, 2690, 4100, 1370);
    SetComFlags(Bad, 0, 2, 0, 1);
    BadFeed.Run(Bad, 20);
    SetComFlags(Bad, 1, 1, 1, 1);
    BadFeed.Run(Bad, 20);
    SetComFlags(Bad, 0, 0, 0, 0);
    Bad.Unload(S1, SharedFragmentStadium1);
    Bad.Load(S1, 0x870, OtherAt, 0x1000); // (the mode stays Stadium 1)
    BadFeed.Run(Bad, 20);
    CHECK(BadFeed.Results == 0 && BadFeed.Reader.State().Board == 9);
    Bad.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
    BadFeed.Run(Bad, 2);
    CHECK(BadFeed.Results == 1 && BadFeed.Last.HumanMask == 0x0F);
}

static void TestEkansMagikarpClearCut()
{
    // Ekans' Hoop Hurl: 16-bit scores, final once anybody is marked winner
    {
        const GAME_INFO * Game = FindGame(10);
        IMAGE Ram;
        FEEDER Feed;
        Ram.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
        Ram.Load(S1, Game->Fragment, GameAt, 0x14000);
        SetComFlags(Ram, 0, 0, 1, 1);
        SetScores(Ram, 10, 120, 300, 45, 999);
        // Neighbours of the 16-bit fields must not leak in
        Ram.W16(GameAt + Game->ScoreOffset - 2, 0x7777);
        Ram.W16(GameAt + Game->ScoreOffset + 2, 0x6666);
        Feed.Run(Ram, 100);
        CHECK(Feed.Results == 0);
        Ram.W16(GameAt + Game->SignalOffset + Game->Stride * 3, 1); // slot 4 wins
        Feed.Run(Ram, 2);
        CHECK(Feed.Results == 1 && Feed.Last.Board == 10 && Feed.Last.HumanMask == 0x03);
        CHECK(Feed.Last.Score[0] == 120 && Feed.Last.Score[1] == 300 && Feed.Last.Score[2] == 45 && Feed.Last.Score[3] == 999);
        // A negative 16-bit score is not a score
        IMAGE Bad;
        FEEDER BadFeed;
        Bad.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
        Bad.Load(S1, Game->Fragment, GameAt, 0x14000);
        SetComFlags(Bad, 0, 0, 1, 1);
        SetScores(Bad, 10, 120, 0xFFFF, 45, 999);
        Bad.W16(GameAt + Game->SignalOffset, 1);
        BadFeed.Run(Bad, 20);
        CHECK(BadFeed.Results == 0);
    }
    // Magikarp's Splash
    {
        const GAME_INFO * Game = FindGame(8);
        IMAGE Ram;
        FEEDER Feed;
        Ram.Load(S1, SharedFragmentStadium1, SharedAt, 0x12000);
        Ram.Load(S1, Game->Fragment, GameAt, 0x5000);
        SetComFlags(Ram, 0, 1, 0, 1);
        SetScores(Ram, 8, 55, 31, 48, 17);
        Ram.W32(GameAt + Game->SignalOffset, 2);
        Feed.Run(Ram, 100);
        CHECK(Feed.Results == 0);
        // Time is up, but fish in the air still score 1 to 4 ticks later
        // (seen in the real game): the result is the score they end on
        Ram.W32(GameAt + Game->SignalOffset, 3);
        Feed.Run(Ram, 1);
        SetScores(Ram, 8, 55, 32, 48, 17);
        Feed.Run(Ram, 3);
        SetScores(Ram, 8, 55, 32, 49, 17);
        uint32_t Settled = Feed.Tick + 1;
        Feed.Run(Ram, 19);
        CHECK(Feed.Results == 0);
        Feed.Run(Ram, 1);
        CHECK(Feed.Results == 1 && Feed.Last.Board == 8 && Feed.Last.HumanMask == 0x05);
        CHECK(Feed.Last.Score[0] == 55 && Feed.Last.Score[1] == 32 && Feed.Last.Score[2] == 49 && Feed.Last.Score[3] == 17);
        CHECK(Feed.Last.ScoreTick == Settled + 19 && Feed.Last.RoundTicks == Feed.Last.ScoreTick - 1);
        Feed.Run(Ram, 60);
        CHECK(Feed.Results == 1);
    }
    // Clear Cut Challenge: state 5 and round counter 5, both
    {
        const GAME_INFO * Game = FindGame(2);
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.Load(S2, Game->Fragment, GameAt, 0x20000);
        SetScores(Ram, 2, 4, 14, 13, 3);
        Ram.W32(GameAt + Game->SignalOffset, 5);
        Ram.W32(GameAt + Game->Signal2Offset, 3);
        Feed.Run(Ram, 50);
        Ram.W32(GameAt + Game->SignalOffset, 2);
        Ram.W32(GameAt + Game->Signal2Offset, 5);
        Feed.Run(Ram, 50);
        CHECK(Feed.Results == 0);
        Ram.W32(GameAt + Game->SignalOffset, 5);
        Feed.Run(Ram, 2);
        CHECK(Feed.Results == 1 && Feed.Last.Board == 2 && Feed.Last.Score[1] == 14);
    }
    // The other Stadium 2 games, one tick of play and the result each
    static const uint16_t Rest[] = {6, 7};
    for (size_t i = 0; i < sizeof(Rest) / sizeof(Rest[0]); i++)
    {
        const GAME_INFO * Game = FindGame(Rest[i]);
        IMAGE Ram;
        FEEDER Feed;
        Ram.W8(HumanMaskStadium2, 0x09);
        Ram.Load(S2, Game->Fragment, GameAt, 0x50000);
        SetScores(Ram, Rest[i], 1300, 900, 20000, 0);
        Ram.W32(GameAt + Game->SignalOffset, 1);
        Feed.Run(Ram, 30);
        CHECK(Feed.Results == 0);
        Ram.W32(GameAt + Game->SignalOffset, 3);
        Feed.Run(Ram, 2);
        CHECK(Feed.Results == 1 && Feed.Last.Board == Rest[i] && Feed.Last.HumanMask == 0x09 && Feed.Last.Score[0] == 1300 && Feed.Last.Score[2] == 20000);
    }
}

// A reader that starts in the middle of a game, and gaps in the ticks
static void TestMidGameAndGaps()
{
    const GAME_INFO * Game = FindGame(1);
    IMAGE Ram;
    Ram.W8(HumanMaskStadium2, 0x0F);
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    SetScores(Ram, 1, 1, 2, 3, 4);

    FEEDER Feed;
    Feed.Reader.Reset(true);
    Feed.Tick = 5000;
    Feed.Run(Ram, 100);
    CHECK(Feed.Results == 0 && Feed.Reader.SkippingRound()); // round start unknown: left alone
    CHECK(!Feed.Reader.State().ResultShowing);
    Ram.Unload(S2, Game->Fragment);
    Feed.Run(Ram, 10);
    CHECK(!Feed.Reader.SkippingRound());
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    Feed.Run(Ram, 2);
    CHECK(Feed.Results == 1); // the next round counts

    // A jump in the tick numbers is a new start too
    FEEDER Gap;
    Ram.W32(GameAt + Game->SignalOffset, 0);
    Gap.Run(Ram, 50);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    Gap.Tick += 7; // ticks missed
    Gap.Run(Ram, 50);
    CHECK(Gap.Results == 0 && Gap.Reader.SkippingRound());

    // Reset(true) with nothing loaded at the next tick: the first round is
    // a whole one
    IMAGE Empty;
    FEEDER Fresh;
    Fresh.Reader.Reset(true);
    Fresh.Run(Empty, 5);
    Fresh.Run(Ram, 2);
    CHECK(Fresh.Results == 1);
}

// A player who came back in the middle of a round, in a minigame that stays
// loaded for "Play again": that round is left alone, and from the next one on
// this reader says the same as the one that saw everything
static void TestSkipEndsWithTheRound()
{
    const GAME_INFO * Game = FindGame(7);
    // Where the second reader starts: during play, during the first tick of
    // the result, on the result screen, on its last tick, just after it
    static const uint32_t Joins[] = {1500, 3001, 3100, 3300, 3301, 3302};
    for (size_t j = 0; j < sizeof(Joins) / sizeof(Joins[0]); j++)
    {
        IMAGE Ram;
        Ram.W8(HumanMaskStadium2, 0x0F);
        Ram.Load(S2, Game->Fragment, GameAt, 0x20000);
        FEEDER Whole, Back;
        Back.Reader.Reset(true);
        std::vector<RESULT> All, Late;
        for (uint32_t Tick = 1; Tick <= 4 * 3300; Tick++)
        {
            uint32_t Round = (Tick - 1) / 3300, At = (Tick - 1) % 3300; // 3000 ticks of play, 300 of result
            SetScores(Ram, 7, 100 * (Round + 1), 200, 300, 100 * (At < 3000 ? At / 100 : 40));
            // For one tick in play the signal reads as final: the reader
            // that saw it all waits for a second one and so must this one
            Ram.W32(GameAt + Game->SignalOffset, At >= 3000 || At == 2000 ? 3 : 1);
            if (Whole.Step(Ram))
            {
                All.push_back(Whole.Last);
            }
            Back.Tick = Tick - 1;
            if (Tick >= Joins[j] && Back.Step(Ram))
            {
                Late.push_back(Back.Last);
            }
            CHECK(Tick < Joins[j] || Tick > 3300 || (Back.Reader.SkippingRound() && !Back.Reader.State().ResultShowing));
        }
        CHECK(All.size() == 4);
        // Joined on the last tick of a result or later: the round it missed
        // the start of is the second
        size_t Missed = Joins[j] >= 3300 ? 2 : 1;
        CHECK(Late.size() == 4 - Missed);
        for (size_t i = 0; i < Late.size() && i + Missed < All.size(); i++)
        {
            const RESULT & a = Late[i];
            const RESULT & b = All[i + Missed];
            CHECK(a.ScoreTick == b.ScoreTick && a.RoundTicks == b.RoundTicks && a.HumanMask == b.HumanMask && memcmp(a.Score, b.Score, sizeof(a.Score)) == 0);
        }
    }
}

// Who a round counts for when somebody came back
static void TestPlayersOfRound()
{
    RESULT Result;
    Result.ScoreTick = 9000;
    Result.RoundTicks = 3000; // started on tick 6000
    const uint64_t Nobody[4] = {0, 0, 0, 0};
    CHECK(PlayersOfRound(Result, 0x0F, Nobody) == 0x0F && PlayersOfRound(Result, 0x05, Nobody) == 0x05);
    const uint64_t Back[4] = {0, 6001, 6000, 8999};
    CHECK(PlayersOfRound(Result, 0x0F, Back) == 0x05); // port 3 was back when it started
    const uint64_t After[4] = {0, 9500, 0, 0};         // back after the result: not in it either
    CHECK(PlayersOfRound(Result, 0x0F, After) == 0x0D);
}

// Barrier Ball ends as soon as somebody has 5 points: a round of 20 s
// counts, one of 5 s does not
static void TestQuickBarrierBall()
{
    const GAME_INFO * Game = FindGame(4);
    for (int Seconds : {20, 5})
    {
        IMAGE Ram;
        Ram.W8(HumanMaskStadium2, 0x03);
        Ram.Load(S2, Game->Fragment, GameAt, 0x10000);
        SetScores(Ram, 4, 5, 1, 0, 0);
        CNetplayHighScores Scores;
        Scores.SetActive(true);
        uint64_t Ticks = (uint64_t)Seconds * 60;
        for (uint64_t Tick = 1; Tick <= Ticks + 10; Tick++)
        {
            Ram.W32(GameAt + Game->SignalOffset, Tick > Ticks ? 3 : 1);
            Scores.ObserveTick(Tick, Ram.View());
            Scores.ConfirmThrough(Tick);
        }
        RESULT Result;
        CHECK(Scores.Results() == 1);
        CHECK(Scores.TakeResult(Result) == (Seconds == 20));
        CHECK(Seconds != 20 || (Result.Board == 4 && Result.Score[0] == 5 && Result.RoundTicks == 1201));
    }
}

// The same game started again without the fragment unloading
static void TestPlayAgainWithoutUnload()
{
    const GAME_INFO * Game = FindGame(7);
    IMAGE Ram;
    FEEDER Feed;
    Ram.W8(HumanMaskStadium2, 0x0F);
    Ram.Load(S2, Game->Fragment, GameAt, 0x20000);
    SetScores(Ram, 7, 100, 200, 300, 400);
    Feed.Run(Ram, 3000);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    Feed.Run(Ram, 300);
    CHECK(Feed.Results == 1);
    // One tick without the signal is not the end of the result screen
    Ram.W32(GameAt + Game->SignalOffset, 0);
    Feed.Step(Ram);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    Feed.Run(Ram, 5);
    CHECK(Feed.Results == 1 && Feed.Reader.State().ResultShowing);
    // Two are: a new round starts there
    Ram.W32(GameAt + Game->SignalOffset, 0);
    Feed.Step(Ram);
    CHECK(Feed.Reader.State().ResultShowing);
    Feed.Step(Ram);
    CHECK(!Feed.Reader.State().ResultShowing && Feed.Reader.State().FragmentLive);
    uint32_t Start = Feed.Tick;
    CHECK(Feed.Reader.State().RoundStartTick == Start);
    SetScores(Ram, 7, 500, 600, 700, 800);
    Feed.Run(Ram, 2999);
    Ram.W32(GameAt + Game->SignalOffset, 3);
    Feed.Run(Ram, 2);
    CHECK(Feed.Results == 2 && Feed.Last.Score[0] == 500 && Feed.Last.RoundTicks == Feed.Last.ScoreTick - Start);
}

// ---------------------------------------------------------------------------
// The list on the result screen
// ---------------------------------------------------------------------------

static BOARDS MakeBoards(uint16_t Board, const char * const * Names, const uint32_t * Scores, size_t Rows)
{
    BOARDS Boards;
    Boards.Game = Game_MinigameMaster64;
    Boards.Version = 7;
    BOARD One;
    One.Board = Board;
    One.Rules = 1;
    for (size_t i = 0; i < Rows; i++)
    {
        ROW Row;
        Row.Name = Names[i];
        Row.Score = Scores[i];
        Row.Seq = i + 1;
        One.Rows.push_back(Row);
    }
    Boards.Boards.push_back(One);
    return Boards;
}

static READER_STATE ShowingState(uint16_t Board, uint32_t FinalTick)
{
    READER_STATE State;
    State.Board = Board;
    State.FragmentLive = true;
    State.LoadAddress = GameAt;
    State.RoundStartTick = FinalTick - 3000;
    State.ResultShowing = true;
    State.FinalTick = FinalTick;
    State.Result.Game = 1;
    State.Result.Board = Board;
    State.Result.Rules = 1;
    State.Result.ScoreTick = FinalTick + 1;
    State.Result.RoundTicks = 3001;
    return State;
}

static void TestOverlayTimingAndRows()
{
    static const char * const Names[3] = {"Ana", "Ben", "cleo99"};
    static const uint32_t Scores[3] = {1300, 900, 400};
    std::vector<LOCAL_SCORE> None;
    NETPLAY_OVERLAY Overlay;

    // Nothing drawn without a copy of the boards
    READER_STATE State = ShowingState(7, 1000);
    BuildOverlay(nullptr, State, None, 0, 1100, false, Overlay);
    CHECK(Overlay.Size == sizeof(NETPLAY_OVERLAY) && Overlay.Visible == 0 && Overlay.RowCount == 0 && Overlay.Heading[0] == '\0');

    // Appears 15 ticks after the final result, fades in over 10
    BOARDS Boards = MakeBoards(7, Names, Scores, 3);
    BuildOverlay(&Boards, State, None, 0, 1014, false, Overlay);
    CHECK(Overlay.Visible == 0);
    BuildOverlay(&Boards, State, None, 0, 1015, false, Overlay);
    CHECK(Overlay.Visible == 1 && Overlay.Opacity == 25);
    BuildOverlay(&Boards, State, None, 0, 1019, false, Overlay);
    CHECK(Overlay.Visible == 1 && Overlay.Opacity == 127);
    BuildOverlay(&Boards, State, None, 0, 1023, false, Overlay);
    CHECK(Overlay.Opacity == 229);
    BuildOverlay(&Boards, State, None, 0, 1024, false, Overlay);
    CHECK(Overlay.Opacity == 255);
    BuildOverlay(&Boards, State, None, 0, 5000, false, Overlay);
    CHECK(Overlay.Visible == 1 && Overlay.Opacity == 255);
    // The whole struct for Eager Eevee, three rows
    CHECK(Overlay.Size == sizeof(NETPLAY_OVERLAY) && Overlay.Layout == 0 && Overlay.CentreX == 320 && Overlay.CentreY == 290);
    CHECK(strcmp(Overlay.Heading, "WORLD BEST") == 0 && strcmp(Overlay.EmptyText, "No scores yet") == 0);
    CHECK(Overlay.RowCount == 3);
    CHECK(strcmp(Overlay.Rows[0].Name, "Ana") == 0 && strcmp(Overlay.Rows[0].Score, "1300") == 0 && strcmp(Overlay.Rows[0].Unit, "Points") == 0 && Overlay.Rows[0].IsNew == 0);
    CHECK(strcmp(Overlay.Rows[1].Name, "Ben") == 0 && strcmp(Overlay.Rows[1].Score, "900") == 0);
    CHECK(strcmp(Overlay.Rows[2].Name, "cleo99") == 0 && strcmp(Overlay.Rows[2].Score, "400") == 0 && Overlay.Rows[2].IsNew == 0);
    // The pulse counts game ticks: one beat per 60
    BuildOverlay(&Boards, State, None, 0, 1200, false, Overlay);
    CHECK(Overlay.Pulse == 0);
    BuildOverlay(&Boards, State, None, 0, 1230, false, Overlay);
    CHECK(Overlay.Pulse == 128);
    BuildOverlay(&Boards, State, None, 0, 1259, false, Overlay);
    CHECK(Overlay.Pulse == 251);
    // The result was only known here on tick 1040: the fade starts there
    BuildOverlay(&Boards, State, None, 1040, 1039, false, Overlay);
    CHECK(Overlay.Visible == 0);
    BuildOverlay(&Boards, State, None, 1040, 1040, false, Overlay);
    CHECK(Overlay.Visible == 1 && Overlay.Opacity == 25);
    BuildOverlay(&Boards, State, None, 1040, 1049, false, Overlay);
    CHECK(Overlay.Opacity == 255);
    // Hidden: told to, minigame unloaded, result gone, or a board with no place
    BuildOverlay(&Boards, State, None, 0, 1100, true, Overlay);
    CHECK(Overlay.Visible == 0);
    READER_STATE Gone = State;
    Gone.FragmentLive = false;
    BuildOverlay(&Boards, Gone, None, 0, 1100, false, Overlay);
    CHECK(Overlay.Visible == 0);
    Gone = State;
    Gone.ResultShowing = false;
    BuildOverlay(&Boards, Gone, None, 0, 1100, false, Overlay);
    CHECK(Overlay.Visible == 0);
    Gone = State;
    Gone.Board = 11;
    BuildOverlay(&Boards, Gone, None, 0, 1100, false, Overlay);
    CHECK(Overlay.Visible == 0);

    // Fewer rows: only those that exist. None: heading and "No scores yet".
    for (size_t Rows = 0; Rows <= 2; Rows++)
    {
        BOARDS Few = MakeBoards(1, Names, Scores, Rows);
        READER_STATE Golbat = ShowingState(1, 1000);
        BuildOverlay(&Few, Golbat, None, 0, 1100, false, Overlay);
        CHECK(Overlay.Visible == 1 && Overlay.RowCount == Rows && Overlay.CentreX == 320 && Overlay.CentreY == 330 && Overlay.Layout == 0);
        CHECK(strcmp(Overlay.Heading, "WORLD BEST") == 0 && strcmp(Overlay.EmptyText, "No scores yet") == 0);
        CHECK(Overlay.Rows[Rows].Name[0] == '\0' && Overlay.Rows[Rows].Score[0] == '\0');
        CHECK(Rows == 0 || (strcmp(Overlay.Rows[0].Name, "Ana") == 0 && Overlay.Rows[0].Unit[0] == '\0')); // no unit on this board
    }
    // A copy that has no entry for this board at all: an empty board
    BOARDS Other = MakeBoards(2, Names, Scores, 3);
    READER_STATE Golbat = ShowingState(1, 1000);
    BuildOverlay(&Other, Golbat, None, 0, 1100, false, Overlay);
    CHECK(Overlay.Visible == 1 && Overlay.RowCount == 0);

    // Placement and layout per board, from the display design
    static const int Place[10][4] = {{1, 320, 330, 0}, {2, 320, 270, 0}, {3, 320, 330, 0}, {4, 320, 330, 0}, {5, 320, 295, 0}, {6, 320, 444, 1}, {7, 320, 290, 0}, {8, 320, 365, 0}, {9, 320, 322, 1}, {10, 320, 343, 0}};
    for (int i = 0; i < 10; i++)
    {
        BOARDS One = MakeBoards((uint16_t)Place[i][0], Names, Scores, 1);
        READER_STATE Any = ShowingState((uint16_t)Place[i][0], 1000);
        BuildOverlay(&One, Any, None, 0, 1100, false, Overlay);
        CHECK(Overlay.Visible == 1 && Overlay.CentreX == Place[i][1] && Overlay.CentreY == Place[i][2] && (int)Overlay.Layout == Place[i][3]);
        bool Points = Place[i][0] == 6 || Place[i][0] == 7; // Delibird and Eevee
        CHECK(strcmp(Overlay.Rows[0].Unit, Points ? "Points" : "") == 0);
    }

    // The longest name there can be fits, exactly as typed
    static const char * const Long[1] = {"AbcdefghIJKLMNOP"};
    BOARDS LongBoard = MakeBoards(1, Long, Scores, 1);
    BuildOverlay(&LongBoard, Golbat, None, 0, 1100, false, Overlay);
    CHECK(strcmp(Overlay.Rows[0].Name, "AbcdefghIJKLMNOP") == 0);
}

static void TestOverlayMerge()
{
    static const char * const Names[3] = {"Ana", "Ben", "Cleo"};
    static const uint32_t Scores[3] = {50, 40, 30};
    uint8_t MatchId[32];
    memset(MatchId, 0x5A, sizeof(MatchId));
    const std::string Players[4] = {"Dana", "eli", "", "Player 4"};
    NETPLAY_OVERLAY Overlay;

    RESULT Result;
    Result.Game = 1;
    Result.Board = 1;
    Result.Rules = 1;
    Result.ScoreTick = 9001;
    Result.RoundTicks = 3000;
    Result.HumanMask = 0x0B; // slots 1, 2 and 4 human, slot 3 COM
    Result.Score[0] = 45;
    Result.Score[1] = 60;
    Result.Score[2] = 99;
    Result.Score[3] = 70;
    READER_STATE State = ShowingState(1, 9000);
    State.Result = Result;

    // Port 1 and 2 are named players; port 3 is a COM with the best score;
    // port 4 has no valid nickname
    std::vector<LOCAL_SCORE> Local;
    AddLocalScores(Result, Players, 0x0F, MatchId, Local);
    CHECK(Local.size() == 2 && Local[0].Name == "Dana" && Local[0].Score == 45 && Local[1].Name == "eli" && Local[1].Score == 60);
    CHECK(Local[0].TieKey == TieKey(MatchId, 9001, 0) && Local[1].TieKey == TieKey(MatchId, 9001, 1));
    BOARDS Boards = MakeBoards(1, Names, Scores, 3);
    BuildOverlay(&Boards, State, Local, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 3);
    CHECK(strcmp(Overlay.Rows[0].Name, "eli") == 0 && strcmp(Overlay.Rows[0].Score, "60") == 0 && Overlay.Rows[0].IsNew == 1);
    CHECK(strcmp(Overlay.Rows[1].Name, "Ana") == 0 && Overlay.Rows[1].IsNew == 0);
    CHECK(strcmp(Overlay.Rows[2].Name, "Dana") == 0 && strcmp(Overlay.Rows[2].Score, "45") == 0 && Overlay.Rows[2].IsNew == 1);
    CHECK(Local[0].Record && Local[1].Record);
    CHECK(Boards.Boards[0].Rows.size() == 3 && Boards.Boards[0].Rows[0].Name == "Ana"); // the copy itself is left alone

    // A player the netplay session dropped gets no row, a COM never does
    std::vector<LOCAL_SCORE> Dropped;
    AddLocalScores(Result, Players, 0x01, MatchId, Dropped);
    CHECK(Dropped.size() == 1 && Dropped[0].Name == "Dana");
    const std::string ComNamed[4] = {"Dana", "eli", "Fay", "Gus"};
    std::vector<LOCAL_SCORE> Com;
    AddLocalScores(Result, ComNamed, 0x0F, MatchId, Com);
    CHECK(Com.size() == 3 && Com[2].Name == "Gus"); // slot 3 (COM, 99) is not there

    // Empty board plus this match: one or two rows
    BOARDS Empty = MakeBoards(1, Names, Scores, 0);
    std::vector<LOCAL_SCORE> Two;
    AddLocalScores(Result, Players, 0x0F, MatchId, Two);
    BuildOverlay(&Empty, State, Two, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 2 && strcmp(Overlay.Rows[0].Name, "eli") == 0 && strcmp(Overlay.Rows[1].Name, "Dana") == 0 && Overlay.Rows[0].IsNew == 1 && Overlay.Rows[1].IsNew == 1);
    std::vector<LOCAL_SCORE> One;
    AddLocalScores(Result, Players, 0x02, MatchId, One);
    BuildOverlay(&Empty, State, One, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 1 && strcmp(Overlay.Rows[0].Name, "eli") == 0);

    // Not good enough for the top 3: the board is shown unchanged
    RESULT Low = Result;
    Low.Score[0] = 5;
    Low.Score[1] = 30; // ties Cleo: below the older row, so not in
    std::vector<LOCAL_SCORE> Poor;
    AddLocalScores(Low, Players, 0x0F, MatchId, Poor);
    BuildOverlay(&Boards, State, Poor, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 3 && strcmp(Overlay.Rows[0].Name, "Ana") == 0 && strcmp(Overlay.Rows[2].Name, "Cleo") == 0);
    CHECK(Overlay.Rows[0].IsNew == 0 && Overlay.Rows[1].IsNew == 0 && Overlay.Rows[2].IsNew == 0);
    CHECK(!Poor[0].Record && !Poor[1].Record);

    // One row per nickname, capitals ignored: a better score replaces it
    const std::string Same[4] = {"ANA", "ben", "", ""};
    RESULT Better = Result;
    Better.HumanMask = 0x03;
    Better.Score[0] = 55; // beats Ana's 50
    Better.Score[1] = 40; // ties Ben's own 40: his older row stays
    std::vector<LOCAL_SCORE> Again;
    AddLocalScores(Better, Same, 0x0F, MatchId, Again);
    BuildOverlay(&Boards, State, Again, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 3 && strcmp(Overlay.Rows[0].Name, "ANA") == 0 && strcmp(Overlay.Rows[0].Score, "55") == 0 && Overlay.Rows[0].IsNew == 1);
    CHECK(strcmp(Overlay.Rows[1].Name, "Ben") == 0 && Overlay.Rows[1].IsNew == 0 && strcmp(Overlay.Rows[2].Name, "Cleo") == 0);

    // Results the board's limits rule out add nothing: a round too short,
    // an impossible score, an unknown board, another rules version
    std::vector<LOCAL_SCORE> Out;
    RESULT Short = Result;
    Short.RoundTicks = 2699;
    AddLocalScores(Short, Players, 0x0F, MatchId, Out);
    RESULT Odd = Result;
    Odd.Score[0] = 100;
    Odd.Score[1] = 4000000000u;
    AddLocalScores(Odd, Players, 0x0F, MatchId, Out);
    RESULT Unknown = Result;
    Unknown.Board = 11;
    AddLocalScores(Unknown, Players, 0x0F, MatchId, Out);
    RESULT Rules = Result;
    Rules.Rules = 2;
    AddLocalScores(Rules, Players, 0x0F, MatchId, Out);
    CHECK(Out.empty());

    // Once the server's copy contains this match's record, the row is
    // still marked as new
    static const char * const After[3] = {"eli", "Ana", "Dana"};
    static const uint32_t AfterScores[3] = {60, 50, 45};
    BOARDS Saved = MakeBoards(1, After, AfterScores, 3);
    BuildOverlay(&Saved, State, Local, 0, 9100, false, Overlay);
    CHECK(Overlay.RowCount == 3 && Overlay.Rows[0].IsNew == 1 && Overlay.Rows[1].IsNew == 0 && Overlay.Rows[2].IsNew == 1);
    // But an equal older row of somebody who did not set a record this
    // match is not
    BuildOverlay(&Saved, State, Poor, 0, 9100, false, Overlay);
    CHECK(Overlay.Rows[0].IsNew == 0 && Overlay.Rows[1].IsNew == 0 && Overlay.Rows[2].IsNew == 0);

    // Two players of this match with the same score: ordered by the tie
    // key, not by port
    RESULT Tie = Result;
    Tie.Score[0] = 77;
    Tie.Score[1] = 77;
    std::vector<LOCAL_SCORE> Tied;
    AddLocalScores(Tie, Players, 0x03, MatchId, Tied);
    BuildOverlay(&Empty, State, Tied, 0, 9100, false, Overlay);
    bool DanaFirst = TieKey(MatchId, 9001, 0) < TieKey(MatchId, 9001, 1);
    CHECK(Overlay.RowCount == 2 && strcmp(Overlay.Rows[0].Name, DanaFirst ? "Dana" : "eli") == 0 && strcmp(Overlay.Rows[1].Name, DanaFirst ? "eli" : "Dana") == 0);
}

// ---------------------------------------------------------------------------
// The owner, driven the way the netplay loop drives it
// ---------------------------------------------------------------------------

static std::vector<std::string> g_Log;
static void LogLine(void *, const std::string & Line)
{
    g_Log.push_back(Line);
}

static int CountLog(const char * Kind)
{
    int Count = 0;
    for (size_t i = 0; i < g_Log.size(); i++)
    {
        Count += g_Log[i].compare(0, strlen(Kind), Kind) == 0 ? 1 : 0;
    }
    return Count;
}

static void TestOwnerRollback()
{
    CHECK(CNetplayHighScores::GameHasBoards("MINIGAME MASTER 64"));
    CHECK(CNetplayHighScores::GameHasBoards("MINIGAME MASTER 64  "));
    CHECK(!CNetplayHighScores::GameHasBoards("POKEMON STADIUM 2"));
    CHECK(!CNetplayHighScores::GameHasBoards("MINIGAME MASTER 6"));
    CHECK(!CNetplayHighScores::GameHasBoards("MINIGAME MASTER 644"));
    CHECK(!CNetplayHighScores::GameHasBoards(""));

    const GAME_INFO * Game = FindGame(1);
    const std::string Players[4] = {"Dana", "Eli", "", ""};
    uint8_t MatchId[32];
    memset(MatchId, 1, sizeof(MatchId));
    static const char * const Names[3] = {"Ana", "Ben", "Cleo"};
    static const uint32_t Scores[3] = {50, 40, 30};
    RESULT Result;
    NETPLAY_OVERLAY Overlay;

    // Switched off (any other game): nothing happens at all
    {
        CNetplayHighScores Off;
        IMAGE Ram;
        Ram.W8(HumanMaskStadium2, 0x03);
        Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
        Ram.W32(GameAt + Game->SignalOffset, 3);
        for (uint64_t Tick = 1; Tick <= 100; Tick++)
        {
            Off.ObserveTick(Tick, Ram.View());
            Off.ConfirmThrough(Tick);
            RDRAM_VIEW Live = Ram.View();
            CHECK(!Off.PresentFrame(Tick, &Live, false, Overlay) && Overlay.Visible == 0);
        }
        Off.Restart();
        CHECK(!Off.TakeResult(Result) && Off.Results() == 0 && Off.ConfirmedTick() == 0);
    }

    g_Log.clear();
    CNetplayHighScores Scores1;
    Scores1.SetLog(&LogLine, nullptr, true);
    Scores1.SetPlayers(Players, 0x03);
    Scores1.SetMatchId(MatchId);
    Scores1.SetActive(true);
    IMAGE Ram;
    Ram.W8(HumanMaskStadium2, 0x03);
    uint64_t Tick = 0;
    // Live ticks run 5 ahead of the confirmed ones, as with a slow link
    for (Tick = 1; Tick <= 50; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick > 5 ? Tick - 5 : 0);
    }
    CHECK(Scores1.ConfirmedTick() == 45);
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    SetScores(Ram, 1, 20, 30, 40, 50);
    for (; Tick <= 3000; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick - 5);
    }
    CHECK(Scores1.State().Board == 1 && Scores1.State().RoundStartTick == 51);

    // A wrong guess: on the predicted timeline the round ends at tick 3001
    // with other scores. Ticks 3001..3004 run on that guess (confirmed
    // stays at 2999), then the real input arrives, the game is rolled back
    // and the ticks re-run: the round is still on.
    IMAGE Guess = Ram;
    Guess.W32(GameAt + Game->SignalOffset, 3);
    SetScores(Guess, 1, 99, 98, 97, 96);
    for (Tick = 3001; Tick <= 3004; Tick++)
    {
        Scores1.ObserveTick(Tick, Guess.View());
        Scores1.ConfirmThrough(2999);
    }
    RDRAM_VIEW GuessView = Guess.View();
    CHECK(!Scores1.PresentFrame(3004, &GuessView, false, Overlay) && Overlay.Visible == 0);
    CHECK(Scores1.Results() == 0 && !Scores1.TakeResult(Result));
    for (Tick = 3000; Tick <= 3004; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View()); // re-run after the rollback: no confirm while re-running
    }
    Scores1.ConfirmThrough(3004);
    CHECK(Scores1.Results() == 0 && !Scores1.TakeResult(Result) && Scores1.ConfirmedTick() == 3004);

    // The real end: final from tick 3101. Confirmed trails by 5, and the
    // same tick is confirmed again and again while nothing new arrives.
    Ram.W32(GameAt + Game->SignalOffset, 3);
    for (Tick = 3005; Tick <= 3100; Tick++)
    {
        IMAGE & Now = Ram;
        if (Tick == 3005)
        {
            Now.W32(GameAt + Game->SignalOffset, 0);
        }
        Scores1.ObserveTick(Tick, Now.View());
        Scores1.ConfirmThrough(Tick - 5);
    }
    Ram.W32(GameAt + Game->SignalOffset, 3);
    for (Tick = 3101; Tick <= 3106; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick - 5);
        Scores1.ConfirmThrough(Tick - 5);
    }
    CHECK(Scores1.Results() == 0); // tick 3101 is confirmed, 3102 not yet
    Scores1.ObserveTick(3107, Ram.View());
    Scores1.ConfirmThrough(3102);
    CHECK(Scores1.Results() == 1);
    Scores1.ConfirmThrough(3102);
    Scores1.ConfirmThrough(3000); // never goes back
    CHECK(Scores1.Results() == 1 && Scores1.ConfirmedTick() == 3102);
    CHECK(Scores1.TakeResult(Result) && !Scores1.TakeResult(Result));
    CHECK(Result.Board == 1 && Result.ScoreTick == 3102 && Result.RoundTicks == 3102 - 51 && Result.HumanMask == 0x03);
    CHECK(Result.Score[0] == 20 && Result.Score[1] == 30 && Result.Score[2] == 40 && Result.Score[3] == 50);
    CHECK(CountLog("score-latch,3102,1,3051,03,") == 1 && CountLog("score-game,51,1,80200000,30000,") == 1 && CountLog("score-final,") >= 1);

    // The list: no copy of the boards yet, so nothing
    RDRAM_VIEW Live = Ram.View();
    CHECK(!Scores1.PresentFrame(3107, &Live, false, Overlay) && Overlay.Visible == 0);
    Scores1.SetBoards(MakeBoards(1, Names, Scores, 3));
    // First known on presented tick 3108, final since 3101: up from 3116
    CHECK(!Scores1.PresentFrame(3108, &Live, false, Overlay));
    CHECK(!Scores1.PresentFrame(3115, &Live, false, Overlay) && Overlay.Visible == 0);
    CHECK(Scores1.PresentFrame(3116, &Live, false, Overlay) && Overlay.Visible == 1 && Overlay.Opacity == 25);
    CHECK(Overlay.RowCount == 3 && strcmp(Overlay.Rows[0].Name, "Ana") == 0 && strcmp(Overlay.Rows[1].Name, "Ben") == 0);
    CHECK(strcmp(Overlay.Rows[2].Name, "Cleo") == 0); // Eli's 30 ties Cleo's older 30
    CHECK(Scores1.PresentFrame(3125, &Live, false, Overlay) && Overlay.Opacity == 255);
    CHECK(!Scores1.PresentFrame(3125, &Live, false, Overlay)); // unchanged: the plugin is not told again
    CHECK(Overlay.Visible == 1);
    // A better copy arrives while it is up
    static const uint32_t Lower[3] = {25, 15, 5};
    Scores1.SetBoards(MakeBoards(1, Names, Lower, 3));
    CHECK(Scores1.PresentFrame(3125, &Live, false, Overlay) && Overlay.RowCount == 3);
    CHECK(strcmp(Overlay.Rows[0].Name, "Eli") == 0 && strcmp(Overlay.Rows[0].Score, "30") == 0 && Overlay.Rows[0].IsNew == 1);
    CHECK(strcmp(Overlay.Rows[1].Name, "Ana") == 0 && Overlay.Rows[1].IsNew == 0);
    CHECK(strcmp(Overlay.Rows[2].Name, "Dana") == 0 && strcmp(Overlay.Rows[2].Score, "20") == 0 && Overlay.Rows[2].IsNew == 1);
    // On screen (a predicted tick) the minigame is already unloading: the
    // list goes at once, before the confirmed ticks catch up
    IMAGE Leaving = Ram;
    Leaving.Unload(S2, Game->Fragment);
    RDRAM_VIEW LeavingView = Leaving.View();
    CHECK(Scores1.PresentFrame(3130, &LeavingView, false, Overlay) && Overlay.Visible == 0);
    CHECK(Scores1.State().ResultShowing);                                             // (as far as the confirmed ticks know, still up)
    CHECK(Scores1.PresentFrame(3131, &Live, false, Overlay) && Overlay.Visible == 1); // that guess was rolled back
    // The session ends: hidden
    CHECK(Scores1.PresentFrame(3132, &Live, true, Overlay) && Overlay.Visible == 0);
    CHECK(!Scores1.PresentFrame(3133, &Live, true, Overlay));
    CHECK(Scores1.PresentFrame(3134, &Live, false, Overlay) && Overlay.Visible == 1);
    // No copy any more: nothing
    Scores1.ClearBoards();
    CHECK(Scores1.PresentFrame(3135, &Live, false, Overlay) && Overlay.Visible == 0);
    Scores1.SetBoards(MakeBoards(1, Names, Lower, 3));

    // The confirmed unload
    Ram.Unload(S2, Game->Fragment);
    for (Tick = 3108; Tick <= 3200; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick - 5);
    }
    Live = Ram.View();
    Scores1.PresentFrame(3200, &Live, false, Overlay);
    CHECK(Overlay.Visible == 0 && !Scores1.State().ResultShowing && Scores1.Results() == 1);

    // The same board again later in the match: this match's earlier scores
    // are still on the list, and a too-short round is not reported
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    SetScores(Ram, 1, 22, 10, 40, 50);
    for (; Tick <= 3300; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick);
    }
    CHECK(Scores1.Results() == 2 && !Scores1.TakeResult(Result)); // latched, but the round was 1 tick long
    CHECK(CountLog("score-latch,") == 2);
    Ram.Unload(S2, Game->Fragment);
    Scores1.ObserveTick(Tick, Ram.View());
    Scores1.ConfirmThrough(Tick);
    Tick++;
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    Ram.W32(GameAt + Game->SignalOffset, 0);
    uint64_t Start = Tick;
    for (; Tick < Start + 2800; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick);
    }
    Ram.W32(GameAt + Game->SignalOffset, 3);
    for (uint64_t End = Tick + 40; Tick < End; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick);
    }
    CHECK(Scores1.Results() == 3 && Scores1.TakeResult(Result) && Result.Score[0] == 22 && Result.RoundTicks == 2801);
    Live = Ram.View();
    CHECK(Scores1.PresentFrame(Tick, &Live, false, Overlay) && Overlay.Visible == 1 && Overlay.RowCount == 3);
    CHECK(strcmp(Overlay.Rows[0].Name, "Eli") == 0 && strcmp(Overlay.Rows[0].Score, "30") == 0 && Overlay.Rows[0].IsNew == 1); // from the first round
    CHECK(strcmp(Overlay.Rows[1].Name, "Ana") == 0 && strcmp(Overlay.Rows[2].Name, "Dana") == 0 && strcmp(Overlay.Rows[2].Score, "22") == 0);

    // This machine takes over a running game (a rejoin) in the middle of a
    // result screen: that round is not reported and not shown
    Scores1.Restart();
    for (Tick = 20000; Tick < 20100; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick - 3);
    }
    CHECK(Scores1.Results() == 3 && !Scores1.TakeResult(Result) && !Scores1.State().ResultShowing);
    CHECK(Scores1.PresentFrame(Tick, &Live, false, Overlay) && Overlay.Visible == 0);
    // The next whole round is
    Ram.Unload(S2, Game->Fragment);
    Scores1.ObserveTick(Tick, Ram.View());
    Scores1.ConfirmThrough(Tick);
    Tick++;
    Ram.Load(S2, Game->Fragment, GameAt, 0x30000);
    for (uint64_t End = Tick + 10; Tick < End; Tick++)
    {
        Scores1.ObserveTick(Tick, Ram.View());
        Scores1.ConfirmThrough(Tick);
    }
    CHECK(Scores1.Results() == 4);

    // A player who came back in the middle of a round gets no row for it
    {
        CNetplayHighScores Rejoined;
        Rejoined.SetActive(true);
        Rejoined.SetBoards(MakeBoards(1, Names, Scores, 0));
        const uint64_t Back[4] = {0, 1500, 0, 0};
        Rejoined.SetPlayers(Players, 0x03, Back);
        IMAGE Round;
        Round.W8(HumanMaskStadium2, 0x03);
        Round.Load(S2, Game->Fragment, GameAt, 0x30000);
        SetScores(Round, 1, 20, 30, 0, 0);
        for (uint64_t t = 1; t <= 3100; t++)
        {
            Round.W32(GameAt + Game->SignalOffset, t > 3000 ? 3 : 0);
            Rejoined.ObserveTick(t, Round.View());
            Rejoined.ConfirmThrough(t);
            Live = Round.View();
            Rejoined.PresentFrame(t, &Live, false, Overlay);
        }
        CHECK(Rejoined.Results() == 1 && Overlay.Visible == 1 && Overlay.RowCount == 1 && strcmp(Overlay.Rows[0].Name, "Dana") == 0);
    }

    // Ticks with no sample (should never happen): the reader starts over
    // instead of guessing
    CNetplayHighScores Holes;
    Holes.SetActive(true);
    IMAGE Ram2;
    Ram2.W8(HumanMaskStadium2, 0x03);
    Ram2.Load(S2, Game->Fragment, GameAt, 0x30000);
    Ram2.W32(GameAt + Game->SignalOffset, 3);
    Holes.ObserveTick(1, IMAGE().View());
    Holes.ObserveTick(2, Ram2.View());
    Holes.ObserveTick(4, Ram2.View());
    Holes.ObserveTick(5, Ram2.View());
    Holes.ConfirmThrough(5);
    CHECK(Holes.Results() == 0 && Holes.ConfirmedTick() == 5);
    // A jump of more ticks than are kept
    for (Tick = 1000; Tick < 1010; Tick++)
    {
        Holes.ObserveTick(Tick, Ram2.View());
    }
    Holes.ConfirmThrough(1009);
    CHECK(Holes.Results() == 0 && Holes.ConfirmedTick() == 1009);
}

int main()
{
    // The test image writers assume a little-endian PC (as Project64 does)
    const uint32_t One = 1;
    if (*(const uint8_t *)&One != 1)
    {
        printf("These tests need a little-endian machine\n");
        return 1;
    }
    TestAccessors();
    TestTable();
    TestGolbatRound();
    TestFurretFlicker();
    TestValidation();
    TestStalePointers();
    TestSushiAndModeOverlap();
    TestEkansMagikarpClearCut();
    TestMidGameAndGaps();
    TestPlayAgainWithoutUnload();
    TestSkipEndsWithTheRound();
    TestPlayersOfRound();
    TestQuickBarrierBall();
    TestOverlayTimingAndRows();
    TestOverlayMerge();
    TestOwnerRollback();
    printf("%d checks, %d failed\n", g_Checks, g_Failed);
    return g_Failed == 0 ? 0 : 1;
}
