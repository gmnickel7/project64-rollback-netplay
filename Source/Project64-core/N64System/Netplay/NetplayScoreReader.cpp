#include "stdafx.h"

#include "NetplayScoreReader.h"
#include <string.h>

namespace NetplayScores
{
namespace
{
// The ten scored minigames. Offsets, types and final signals are from the
// score memory map (measured in a lab on release 08fef6c; Furret's Frolic
// and Sushi-Go-Round were also checked in a real netplay match).
//
// "Banner state" (Golbat, Barrier Ball, Egg Emergency, Delibird, Eevee) is
// 0 while playing, 1 at FINISH and 3 once the winner banner is up; the
// scores have stopped changing by then.
//
// Furret's Frolic: its state value cycles 0..10 during play and passes
// through 8, so 8 alone means nothing. The result counts when the state
// STAYS 8 with the frames-left timer at 0, for ten confirmed ticks.
//
// Clear Cut Challenge: both the state and the round counter must be 5.
// Sushi-Go-Round: state 6 (5 = the bill is still counting up, 7 = fading).
// Ekans' Hoop Hurl: the result is final once any player is marked winner.
const GAME_INFO g_Games[] = {
    // board, name, mode, fragment, size, score offset, type, stride, rule, signal, value, signal 2, value 2, hold, box, box value
    {1, "Gutsy Golbat", Mode_Stadium2, 0x861, 0, 0x13B0C, Score_U32, 0x2C, Final_Equals, 0x14464, 3, 0, 0, DefaultHoldTicks, 0, 0},
    {2, "Clear Cut Challenge", Mode_Stadium2, 0x865, 0, 0x116B0, Score_U32, 0x98, Final_BothEqual, 0xC624, 5, 0xC5E0, 5, DefaultHoldTicks, 0, 0},
    {3, "Furret's Frolic", Mode_Stadium2, 0x862, 0, 0x81D60, Score_U32, 0x18, Final_BothEqual, 0x81D50, 8, 0x81D4C, 0, 10, 0, 0},
    {4, "Barrier Ball", Mode_Stadium2, 0x863, 0, 0x7334, Score_U32, 0x4C, Final_Equals, 0x7694, 3, 0, 0, DefaultHoldTicks, 0, 0},
    {5, "Egg Emergency", Mode_Stadium2, 0x868, 0, 0x2EE2C, Score_U32, 0x124, Final_Equals, 0x8528, 3, 0, 0, DefaultHoldTicks, 0, 0},
    {6, "Delibird's Delivery", Mode_Stadium2, 0x86A, 0, 0x444A4, Score_U32, 4, Final_Equals, 0xF958, 3, 0, 0, DefaultHoldTicks, 0, 0},
    {7, "Eager Eevee", Mode_Stadium2, 0x86B, 0, 0x17BF4, Score_U32, 4, Final_Equals, 0xE118, 3, 0, 0, DefaultHoldTicks, 0, 0},
    {8, "Magikarp's Splash", Mode_Stadium1, 0x860, 0, 0x3700, Score_U32, 0x170, Final_Equals, 0x2F48, 3, 0, 0, MagikarpHoldTicks, 0, 0},
    {9, "Sushi-Go-Round", Mode_Stadium1, 0x868, 0, 0x7570, Score_S32, 0x3B8, Final_Equals, 0x750C, 6, 0, 0, DefaultHoldTicks, 0, 0},
    {10, "Ekans' Hoop Hurl", Mode_Stadium1, 0x86C, 0, 0x117D2, Score_S16, 0x2B4, Final_AnyWinner, 0x117D8, 1, 0, 0, DefaultHoldTicks, 0, 0},
};

bool Offset(const RDRAM_VIEW & Ram, uint32_t Address, uint32_t Bytes, uint32_t & At)
{
    if (Ram.Data == nullptr || Address < 0x80000000u || (Address & (Bytes - 1)) != 0)
    {
        return false;
    }
    At = Address - 0x80000000u;
    return At < Ram.Size && Ram.Size - At >= Bytes;
}

// The 32-bit word that holds Address, as the game would read it
bool WordAt(const RDRAM_VIEW & Ram, uint32_t Address, uint32_t & Word)
{
    uint32_t At = 0;
    if (!Offset(Ram, Address & ~3u, 4, At))
    {
        return false;
    }
    if (Ram.HostWords)
    {
        memcpy(&Word, Ram.Data + At, 4);
    }
    else
    {
        const uint8_t * p = Ram.Data + At;
        Word = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    return true;
}

uint32_t TableOf(ENGINE_MODE Mode)
{
    return Mode == Mode_Stadium1 ? FragmentTableStadium1 : FragmentTableStadium2;
}

bool SameValues(const SAMPLE & a, const SAMPLE & b)
{
    return a.Board == b.Board && a.Load == b.Load && a.HumanMask == b.HumanMask && memcmp(a.Score, b.Score, sizeof(a.Score)) == 0;
}
} // namespace

bool ReadU32(const RDRAM_VIEW & Ram, uint32_t Address, uint32_t & Value)
{
    return (Address & 3) == 0 && WordAt(Ram, Address, Value);
}

bool ReadU16(const RDRAM_VIEW & Ram, uint32_t Address, uint16_t & Value)
{
    uint32_t Word = 0;
    if ((Address & 1) != 0 || !WordAt(Ram, Address, Word))
    {
        return false;
    }
    // Big-endian: the half at the lower address is the upper half of the word
    Value = (uint16_t)(Word >> ((Address & 2) != 0 ? 0 : 16));
    return true;
}

bool ReadU8(const RDRAM_VIEW & Ram, uint32_t Address, uint8_t & Value)
{
    uint32_t Word = 0;
    if (!WordAt(Ram, Address, Word))
    {
        return false;
    }
    Value = (uint8_t)(Word >> (8 * (3 - (Address & 3))));
    return true;
}

const GAME_INFO * GameTable(size_t & Count)
{
    Count = sizeof(g_Games) / sizeof(g_Games[0]);
    return g_Games;
}

const GAME_INFO * FindGame(uint16_t Board)
{
    for (size_t i = 0; i < sizeof(g_Games) / sizeof(g_Games[0]); i++)
    {
        if (g_Games[i].Board == Board)
        {
            return &g_Games[i];
        }
    }
    return nullptr;
}

bool FragmentLive(const RDRAM_VIEW & Ram, uint32_t Table, uint16_t Fragment, uint32_t & Load, uint32_t & Size)
{
    if (Fragment < FirstFragmentId)
    {
        return false;
    }
    uint32_t Entry = Table + 8 * (uint32_t)(Fragment - FirstFragmentId);
    uint32_t Tag1 = 0, Tag2 = 0;
    if (!ReadU32(Ram, Entry, Load) || !ReadU32(Ram, Entry + 4, Size))
    {
        return false;
    }
    // A table entry can hold a pointer that only looks right while its game
    // is not running, so the tag at the address is what counts
    if (Load <= 0x80000000u || (Load & 3) != 0 || Size == 0 || Size >= MaxFragmentSize)
    {
        return false;
    }
    return ReadU32(Ram, Load + 8, Tag1) && ReadU32(Ram, Load + 12, Tag2) && Tag1 == 0x46524147u && Tag2 == 0x4D454E54u; // "FRAGMENT"
}

ENGINE_MODE EngineMode(const RDRAM_VIEW & Ram, uint16_t * LiveStadium2, uint16_t * LiveStadium1)
{
    int Live2 = 0, Live1 = 0;
    uint32_t Load = 0, Size = 0;
    for (int i = 0; i < (int)FragmentTableEntries; i++)
    {
        uint16_t Id = (uint16_t)(FirstFragmentId + i);
        Live2 += FragmentLive(Ram, FragmentTableStadium2, Id, Load, Size) ? 1 : 0;
        Live1 += FragmentLive(Ram, FragmentTableStadium1, Id, Load, Size) ? 1 : 0;
    }
    if (LiveStadium2 != nullptr)
    {
        *LiveStadium2 = (uint16_t)Live2;
    }
    if (LiveStadium1 != nullptr)
    {
        *LiveStadium1 = (uint16_t)Live1;
    }
    // Live entries in both tables at once were never seen: trust neither
    if (Live2 != 0 && Live1 == 0)
    {
        return Mode_Stadium2;
    }
    if (Live1 != 0 && Live2 == 0)
    {
        return Mode_Stadium1;
    }
    return Mode_None;
}

void ReadSample(const RDRAM_VIEW & Ram, SAMPLE & Sample)
{
    Sample = SAMPLE();
    ENGINE_MODE Mode = EngineMode(Ram);
    Sample.Mode = (uint8_t)Mode;
    if (Mode == Mode_None)
    {
        return;
    }
    // Which scored minigame is loaded: exactly one, or none
    const GAME_INFO * Game = nullptr;
    uint32_t Load = 0, Size = 0;
    for (size_t i = 0; i < sizeof(g_Games) / sizeof(g_Games[0]); i++)
    {
        uint32_t ThisLoad = 0, ThisSize = 0;
        if (g_Games[i].Mode != Mode || !FragmentLive(Ram, TableOf(Mode), g_Games[i].Fragment, ThisLoad, ThisSize))
        {
            continue;
        }
        if (g_Games[i].ExpectedSize != 0 && ThisSize != g_Games[i].ExpectedSize)
        {
            continue;
        }
        if (Game != nullptr)
        {
            return; // two at once: not a state the game is known to be in
        }
        Game = &g_Games[i];
        Load = ThisLoad;
        Size = ThisSize;
    }
    if (Game == nullptr)
    {
        return;
    }
    Sample.Board = Game->Board;
    Sample.Load = Load;
    Sample.Size = Size;

    // The final signal
    uint32_t Value = 0, Value2 = 0;
    uint16_t Flag = 0;
    switch (Game->Rule)
    {
    case Final_Equals:
        Sample.Final = ReadU32(Ram, Load + Game->SignalOffset, Value) && Value == Game->SignalValue;
        Sample.Signal = Value;
        break;
    case Final_BothEqual:
        Sample.Final = ReadU32(Ram, Load + Game->SignalOffset, Value) && Value == Game->SignalValue && ReadU32(Ram, Load + Game->Signal2Offset, Value2) && Value2 == Game->Signal2Value;
        Sample.Signal = Value;
        break;
    case Final_AnyWinner:
        for (uint32_t Slot = 0; Slot < 4; Slot++)
        {
            if (ReadU16(Ram, Load + Game->SignalOffset + Game->Stride * Slot, Flag) && Flag == Game->SignalValue)
            {
                Sample.Final = true;
                Sample.Signal |= 1u << Slot;
            }
        }
        break;
    }

    // The four scores
    Sample.ScoresValid = true;
    for (uint32_t Slot = 0; Slot < 4; Slot++)
    {
        uint32_t Address = Load + Game->ScoreOffset + Game->Stride * Slot;
        if (Game->ScoreType == Score_S16)
        {
            uint16_t Half = 0;
            Sample.ScoresValid = Sample.ScoresValid && ReadU16(Ram, Address, Half) && (Half & 0x8000) == 0;
            Sample.Score[Slot] = Half;
        }
        else
        {
            uint32_t Word = 0;
            Sample.ScoresValid = Sample.ScoresValid && ReadU32(Ram, Address, Word) && (Game->ScoreType != Score_S32 || (Word & 0x80000000u) == 0);
            Sample.Score[Slot] = Word;
        }
    }

    // Human or COM per slot. The Stadium 2 mask byte is overwritten about
    // 45 frames after a Stadium 1 game is chosen, so Stadium 1 games use
    // the COM flags in their shared fragment instead.
    if (Mode == Mode_Stadium2)
    {
        uint8_t Mask = 0;
        Sample.HumanValid = ReadU8(Ram, HumanMaskStadium2, Mask) && Mask != 0 && (Mask & 0xF0) == 0;
        Sample.HumanMask = Mask;
    }
    else
    {
        uint32_t Shared = 0, SharedSize = 0;
        Sample.HumanValid = FragmentLive(Ram, FragmentTableStadium1, SharedFragmentStadium1, Shared, SharedSize);
        for (uint32_t Slot = 0; Slot < 4 && Sample.HumanValid; Slot++)
        {
            uint16_t Com = 0;
            Sample.HumanValid = ReadU16(Ram, Shared + (uint32_t)ComFlagsStadium1 + 2 * Slot, Com) && Com <= 1;
            if (Sample.HumanValid && Com == 0)
            {
                Sample.HumanMask = (uint8_t)(Sample.HumanMask | (1u << Slot));
            }
        }
        Sample.HumanValid = Sample.HumanValid && Sample.HumanMask != 0;
    }
    if (!Sample.HumanValid)
    {
        Sample.HumanMask = 0;
    }
}

bool FragmentStillLive(const RDRAM_VIEW & Ram, uint16_t Board, uint32_t Load)
{
    const GAME_INFO * Game = FindGame(Board);
    uint32_t Now = 0, Size = 0;
    return Game != nullptr && EngineMode(Ram) == Game->Mode && FragmentLive(Ram, TableOf(Game->Mode), Game->Fragment, Now, Size) && Now == Load;
}

bool ResultBoxOpen(const RDRAM_VIEW & Ram, uint16_t Board, uint32_t Load)
{
    const GAME_INFO * Game = FindGame(Board);
    uint32_t Value = 0;
    return Game != nullptr && Game->BoxOffset != 0 && ReadU32(Ram, Load + Game->BoxOffset, Value) && Value == Game->BoxValue;
}

CScoreReader::CScoreReader()
{
    Reset(false);
}

void CScoreReader::Reset(bool MidGame)
{
    m_State = READER_STATE();
    m_Started = false;
    m_MidGame = MidGame;
    m_LastTick = 0;
    m_Skip = false;
    m_Latched = false;
    m_Run = 0;
    m_RunStart = 0;
    m_Gone = 0;
    m_Last = SAMPLE();
}

void CScoreReader::Unload()
{
    m_State = READER_STATE();
    m_Skip = false;
    m_Latched = false;
    m_Run = 0;
    m_Gone = 0;
}

bool CScoreReader::Feed(uint32_t Tick, const SAMPLE & Sample, RESULT & Result)
{
    if (m_Started && Tick != m_LastTick + 1)
    {
        // Ticks were missed: whatever is loaded now, its history is unknown
        Reset(true);
    }
    bool First = !m_Started;
    m_Started = true;
    m_LastTick = Tick;

    bool Live = Sample.Board != 0;
    if (m_State.FragmentLive && (!Live || Sample.Board != m_State.Board || Sample.Load != m_State.LoadAddress))
    {
        Unload(); // the round is over: ready for the next one
    }
    if (Live && !m_State.FragmentLive)
    {
        m_State.FragmentLive = true;
        m_State.Board = Sample.Board;
        m_State.LoadAddress = Sample.Load;
        m_State.RoundStartTick = Tick;
        // Loaded before the first tick this reader saw of a running game
        m_Skip = First && m_MidGame;
    }
    if (!m_State.FragmentLive)
    {
        return false;
    }

    if (m_Latched)
    {
        // The result screen. If the final signal goes away while the
        // minigame stays loaded (the same game started again), the result
        // is no longer on screen and a new round starts here.
        m_Gone = Sample.Final ? 0 : m_Gone + 1;
        if (m_Gone >= (uint32_t)ResultGoneTicks)
        {
            m_Latched = false;
            m_Skip = false; // seen from its start, like on every other PC
            m_Run = 0;
            m_Gone = 0;
            m_State.ResultShowing = false;
            m_State.RoundStartTick = Tick;
        }
        return false;
    }

    // Trust a result only when the final signal holds and the four scores
    // and the human flags are the same on confirmed ticks in a row
    bool Good = Sample.Final && Sample.ScoresValid && Sample.HumanValid;
    if (Good && m_Run != 0 && SameValues(Sample, m_Last))
    {
        m_Run += 1;
    }
    else if (Good)
    {
        m_Run = 1;
        m_RunStart = Tick;
    }
    else
    {
        m_Run = 0;
    }
    m_Last = Sample;
    const GAME_INFO * Game = FindGame(Sample.Board);
    if (Game == nullptr || m_Run < Game->HoldTicks || m_Run < (uint32_t)DefaultHoldTicks)
    {
        return false;
    }
    if (m_Skip)
    {
        // The result of the round that was already running: not reported,
        // but followed like any other, because some minigames stay loaded
        // when the players pick "Play again". The next round then starts on
        // the same tick here as on the PCs that took this result.
        m_Latched = true;
        m_Gone = 0;
        return false;
    }

    const BOARD_INFO * Info = FindBoard(Game_MinigameMaster64, Sample.Board);
    Result = RESULT();
    Result.Game = Game_MinigameMaster64;
    Result.Board = Sample.Board;
    Result.Rules = Info != nullptr ? Info->Rules : 0;
    Result.ScoreTick = Tick;
    Result.RoundTicks = Tick - m_State.RoundStartTick;
    Result.HumanMask = Sample.HumanMask;
    memcpy(Result.Score, Sample.Score, sizeof(Result.Score));
    m_Latched = true;
    m_Gone = 0;
    m_State.ResultShowing = true;
    m_State.FinalTick = m_RunStart;
    m_State.Result = Result;
    return true;
}
} // namespace NetplayScores
