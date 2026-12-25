#pragma once
// Reads the minigame scores of Minigame Master 64 out of the running game's
// memory, for the global high-score boards. Free of emulator and network
// code so it can be unit tested (Netplay/Tests).
//
// Nothing here writes to the game's memory, and nothing here is part of a
// snapshot or of the state hash: it only looks.
//
// Two steps, because of rollback:
//  1. ReadSample looks at RDRAM as it is right now and boils it down to a
//     small SAMPLE: which scored minigame is loaded, whether its result is
//     final, the four scores and which slots the game says are human. It
//     keeps no history, so it may be called on any tick, also on a predicted
//     one or on a tick being re-run after a rollback (the newest sample of a
//     tick replaces the older one).
//  2. CScoreReader::Feed takes the samples of confirmed ticks only (ticks
//     whose inputs are final for every player and that are never re-run),
//     one per tick, in tick order. It decides when a result counts and
//     raises it exactly once per round. Every player's PC feeds it the same
//     samples for the same ticks, so every PC raises the same result with
//     the same tick.
//
// How the game is laid out (measured; see the score memory map in the
// design notes): minigame code and data are "fragments" loaded on the heap.
// The engine keeps two fixed tables of {load address, size} per fragment
// id, one for the Pokemon Stadium 2 minigames and one for the Pokemon
// Stadium 1 minigames. While a Stadium 1 game runs the Stadium 2 table has
// no live entry and the reverse, and the ids of the two overlap, so the
// engine mode is worked out first. A field's address is the fragment's load
// address plus a fixed offset. All values are big-endian.
#include "NetplayScoreBoards.h"
#include <stddef.h>
#include <stdint.h>

namespace NetplayScores
{
// A read-only look at the console's memory (RDRAM).
// HostWords true: Project64's layout, where RDRAM is kept as 32-bit words in
// the PC's own byte order, so the byte the game sees at address A sits at
// A ^ 3 on a little-endian PC and a 16-bit value at A ^ 2. The accessors
// below read whole words and take the bytes out of them, which gives the
// same answer on any PC.
// HostWords false: a plain dump, bytes in the console's (big-endian) order.
struct RDRAM_VIEW
{
    const uint8_t * Data;
    uint32_t Size; // bytes
    bool HostWords;
};

// Address: the game's own (KSEG0, 0x80000000 + RDRAM offset). False when
// the address is outside RDRAM or not a multiple of the value's size.
bool ReadU32(const RDRAM_VIEW & Ram, uint32_t Address, uint32_t & Value);
bool ReadU16(const RDRAM_VIEW & Ram, uint32_t Address, uint16_t & Value);
bool ReadU8(const RDRAM_VIEW & Ram, uint32_t Address, uint8_t & Value);

enum ENGINE_MODE
{
    Mode_None = 0, // no minigame fragment loaded, or the tables disagree
    Mode_Stadium2 = 1,
    Mode_Stadium1 = 2,
};

enum SCORE_TYPE
{
    Score_U32,
    Score_S32, // a negative value is not a score
    Score_S16, // the same
};

enum FINAL_RULE
{
    Final_Equals,    // u32 at SignalOffset == SignalValue
    Final_BothEqual, // that, and u32 at Signal2Offset == Signal2Value
    Final_AnyWinner, // s16 at SignalOffset + Stride * slot == SignalValue for any slot
};

// Fixed addresses in the game's engine
const uint32_t FragmentTableStadium2 = 0x800CC630u; // {u32 load address, u32 size} per fragment id
const uint32_t FragmentTableStadium1 = 0x800A58F0u;
const uint32_t HumanMaskStadium2 = 0x8012B362u; // byte, bit n = slot n is human (not valid in Stadium 1 mode)
const uint32_t MaxFragmentSize = 0x200000u;

enum
{
    FirstFragmentId = 0x810,
    FragmentTableEntries = 0x100,   // ids looked at for the engine-mode test
    SharedFragmentStadium1 = 0x878, // loaded in every Stadium 1 minigame
    ComFlagsStadium1 = 0xFA30,      // in that fragment: s16[4], 0 = human, 1 = COM
    // A result counts once its final signal has held, with the same scores,
    // on this many confirmed ticks in a row
    DefaultHoldTicks = 2,
    // Magikarp's Splash: fish already in the air when time runs out still
    // score for a few ticks after the "time up" state appears (seen up to
    // 4 ticks later on all three game versions), so wait well past that
    MagikarpHoldTicks = 20,
    // After a result: this many confirmed ticks without the final signal
    // mean the result screen is gone although the minigame is still loaded
    ResultGoneTicks = 2,
};

// One scored minigame
struct GAME_INFO
{
    uint16_t Board; // board id from the shared table (NetplayScoreBoards)
    const char * Name;
    ENGINE_MODE Mode;
    uint16_t Fragment;
    // The size the engine's table must give for this fragment. 0 = NOT
    // CHECKED: the sizes were not recorded when the memory map was measured.
    // (The reader logs the size it sees, so they can be filled in.)
    uint32_t ExpectedSize;
    uint32_t ScoreOffset; // slot p at ScoreOffset + Stride * p
    SCORE_TYPE ScoreType;
    uint32_t Stride;
    FINAL_RULE Rule;
    uint32_t SignalOffset, SignalValue;
    uint32_t Signal2Offset, Signal2Value;
    uint32_t HoldTicks;
    // The game's "Play again / Play a different game / Quit" box: u32 at
    // BoxOffset == BoxValue while it is open. BoxOffset 0 = NOT KNOWN (no
    // game's signal has been found yet); then ResultBoxOpen is always false.
    uint32_t BoxOffset, BoxValue;
};

const GAME_INFO * GameTable(size_t & Count);
const GAME_INFO * FindGame(uint16_t Board);

// Whether the fragment table entry of an id is live: a load address inside
// RDRAM, a sane size, and the text "FRAGMENT" at load + 8
bool FragmentLive(const RDRAM_VIEW & Ram, uint32_t Table, uint16_t Fragment, uint32_t & Load, uint32_t & Size);
// The engine mode, from how many entries of each table are live
ENGINE_MODE EngineMode(const RDRAM_VIEW & Ram, uint16_t * LiveStadium2 = nullptr, uint16_t * LiveStadium1 = nullptr);

// What one look at memory found
struct SAMPLE
{
    uint16_t Board = 0;       // the scored minigame whose fragment is live, 0 = none
    uint8_t Mode = Mode_None; // ENGINE_MODE
    bool Final = false;       // the game's "result is final" signal holds
    bool ScoresValid = false; // all four scores read and none negative
    bool HumanValid = false;  // the human/COM flags read and make sense
    uint8_t HumanMask = 0;    // bit n = slot n is human
    uint32_t Load = 0;        // the fragment's load address
    uint32_t Size = 0;        // its size from the engine's table
    uint32_t Score[4] = {0, 0, 0, 0};
    uint32_t Signal = 0; // the raw final-signal value (for logs)
};

void ReadSample(const RDRAM_VIEW & Ram, SAMPLE & Sample);

// For the display, which looks at the game as it is on screen right now
// (a predicted tick): is this board's fragment still loaded at Load
bool FragmentStillLive(const RDRAM_VIEW & Ram, uint16_t Board, uint32_t Load);
// Is the game's "Play again..." box open (false while no signal is known)
bool ResultBoxOpen(const RDRAM_VIEW & Ram, uint16_t Board, uint32_t Load);

// What the display needs to know, as of the newest confirmed tick
struct READER_STATE
{
    uint16_t Board = 0;        // scored minigame loaded now, 0 = none
    bool FragmentLive = false; // its fragment is loaded
    uint32_t LoadAddress = 0;
    uint32_t RoundStartTick = 0; // first tick the fragment was seen live
    bool ResultShowing = false;  // this round's result was taken and its screen is still up
    uint32_t FinalTick = 0;      // first tick of the final signal that led to the result
    RESULT Result;               // the result (valid while ResultShowing)
};

class CScoreReader
{
public:
    CScoreReader();

    // Forget everything. MidGame: the ticks before the next one were never
    // seen (a player who rejoined a running game); a minigame already
    // loaded at the next tick is then left alone until it unloads or its
    // result has come and gone ("Play again"), because its round start is
    // not known and every PC must report the same.
    void Reset(bool MidGame);

    // The sample of the next confirmed tick. Ticks must come in order, one
    // each; a tick that does not follow the last one counts as a new start
    // (Reset(true)). True when a result was taken on this tick: Result is
    // filled in, once per round.
    bool Feed(uint32_t Tick, const SAMPLE & Sample, RESULT & Result);

    const READER_STATE & State() const
    {
        return m_State;
    }
    // The round in progress is being left alone (see Reset)
    bool SkippingRound() const
    {
        return m_Skip;
    }

private:
    void Unload();

    READER_STATE m_State;
    bool m_Started; // any tick fed since the last Reset
    bool m_MidGame; // the next fed tick may fall into a running round
    uint32_t m_LastTick;
    bool m_Skip;
    bool m_Latched;      // this round's result was taken (skipped round: came and was not reported)
    uint32_t m_Run;      // confirmed ticks in a row with the final signal and the same values
    uint32_t m_RunStart; // first tick of that run
    uint32_t m_Gone;     // after the result: ticks in a row without the final signal
    SAMPLE m_Last;
};
} // namespace NetplayScores
