#include "stdafx.h"

#include "NetplayScoreOverlay.h"
#include <stdio.h>
#include <string.h>

namespace NetplayScores
{
namespace
{
// Placement per board, from the display design (owner decisions,
// 2026-12-22): the centre of the text block, picked per game so it sits in
// a free part of that game's result screen. Two crowded screens use the
// one-line layout. Only the two games that show "Points" themselves get a
// unit.
const OVERLAY_PLACE g_Places[] = {
    {1, 320, 330, OverlayLayoutBlock, ""},       // Gutsy Golbat
    {2, 320, 270, OverlayLayoutBlock, ""},       // Clear Cut Challenge
    {3, 320, 330, OverlayLayoutBlock, ""},       // Furret's Frolic
    {4, 320, 330, OverlayLayoutBlock, ""},       // Barrier Ball
    {5, 320, 295, OverlayLayoutBlock, ""},       // Egg Emergency
    {6, 320, 444, OverlayLayoutLine, "Points"},  // Delibird's Delivery
    {7, 320, 290, OverlayLayoutBlock, "Points"}, // Eager Eevee
    {8, 320, 365, OverlayLayoutBlock, ""},       // Magikarp's Splash
    {9, 320, 322, OverlayLayoutLine, ""},        // Sushi-Go-Round
    {10, 320, 343, OverlayLayoutBlock, ""},      // Ekans' Hoop Hurl
};

void CopyText(char * To, size_t Size, const char * From)
{
    size_t Length = strlen(From);
    if (Length >= Size)
    {
        Length = Size - 1;
    }
    memcpy(To, From, Length);
    memset(To + Length, 0, Size - Length);
}
} // namespace

const OVERLAY_PLACE * FindPlace(uint16_t Board)
{
    for (size_t i = 0; i < sizeof(g_Places) / sizeof(g_Places[0]); i++)
    {
        if (g_Places[i].Board == Board)
        {
            return &g_Places[i];
        }
    }
    return nullptr;
}

void HiddenOverlay(NETPLAY_OVERLAY & Overlay)
{
    memset(&Overlay, 0, sizeof(Overlay));
    Overlay.Size = sizeof(Overlay);
}

uint8_t PlayersOfRound(const RESULT & Result, uint8_t ConnectedMask, const uint64_t BackTicks[4])
{
    uint64_t RoundStart = Result.ScoreTick >= Result.RoundTicks ? (uint64_t)(Result.ScoreTick - Result.RoundTicks) : 0;
    for (int Port = 0; Port < 4; Port++)
    {
        if (BackTicks[Port] > RoundStart)
        {
            ConnectedMask &= (uint8_t) ~(1u << Port);
        }
    }
    return ConnectedMask;
}

void AddLocalScores(const RESULT & Result, const std::string Names[4], uint8_t ConnectedMask, const uint8_t MatchId[32], std::vector<LOCAL_SCORE> & Scores)
{
    const BOARD_INFO * Info = FindBoard(Result.Game, Result.Board);
    if (Info == nullptr || Result.Rules != Info->Rules || Result.RoundTicks < Info->ShortestRound)
    {
        return;
    }
    for (uint8_t Port = 0; Port < 4; Port++)
    {
        uint32_t Bit = 1u << Port;
        if ((Result.HumanMask & Bit) == 0 || (ConnectedMask & Bit) == 0 || !ValidNickname(Names[Port]) || !ScorePossible(*Info, Result.Score[Port]))
        {
            continue;
        }
        LOCAL_SCORE Entry;
        Entry.Board = Result.Board;
        Entry.Name = Names[Port];
        Entry.Score = Result.Score[Port];
        Entry.TieKey = TieKey(MatchId, Result.ScoreTick, Port);
        Scores.push_back(Entry);
    }
}

BOARD MergeMatchScores(const BOARD * Copy, uint16_t Board, std::vector<LOCAL_SCORE> & Scores)
{
    BOARD Merged;
    if (Copy != nullptr)
    {
        Merged = *Copy;
    }
    Merged.Board = Board;
    if (Merged.Rows.size() > MaxRows)
    {
        Merged.Rows.resize(MaxRows);
    }
    for (size_t i = 0; i < Merged.Rows.size(); i++)
    {
        Merged.Rows[i].IsNew = false; // the merge takes IsNew to mean "from this match"
    }
    for (size_t i = 0; i < Scores.size(); i++)
    {
        if (Scores[i].Board == Board && MergeLocal(Merged, Scores[i].Name, Scores[i].Score, Scores[i].TieKey) >= 0)
        {
            Scores[i].Record = true;
        }
    }
    // Once the server has stored this match's result, its copy of the board
    // holds the row already and the merge leaves it alone: it is still this
    // match's record
    for (size_t r = 0; r < Merged.Rows.size(); r++)
    {
        std::string Lower = LowerName(Merged.Rows[r].Name);
        for (size_t i = 0; i < Scores.size() && !Merged.Rows[r].IsNew; i++)
        {
            Merged.Rows[r].IsNew = Scores[i].Board == Board && Scores[i].Record && Scores[i].Score == Merged.Rows[r].Score && LowerName(Scores[i].Name) == Lower;
        }
    }
    return Merged;
}

void BuildOverlay(const BOARDS * Boards, const READER_STATE & State, std::vector<LOCAL_SCORE> & Scores, uint32_t KnownTick, uint32_t PresentTick, bool Hide, NETPLAY_OVERLAY & Overlay)
{
    HiddenOverlay(Overlay);
    const OVERLAY_PLACE * Place = FindPlace(State.Board);
    if (Boards == nullptr || Hide || !State.FragmentLive || !State.ResultShowing || Place == nullptr)
    {
        return;
    }
    uint32_t Appear = State.FinalTick + OverlayAppearTicks;
    if (Appear < KnownTick)
    {
        Appear = KnownTick;
    }
    if (PresentTick < Appear)
    {
        return;
    }
    const BOARD * Copy = nullptr;
    for (size_t i = 0; i < Boards->Boards.size(); i++)
    {
        if (Boards->Boards[i].Board == State.Board)
        {
            Copy = &Boards->Boards[i];
        }
    }
    BOARD Merged = MergeMatchScores(Copy, State.Board, Scores);

    uint32_t Shown = PresentTick - Appear + 1; // ticks the list has been up, this one included
    Overlay.Visible = 1;
    Overlay.Layout = Place->Layout;
    Overlay.CentreX = Place->CentreX;
    Overlay.CentreY = Place->CentreY;
    Overlay.Opacity = Shown >= (uint32_t)OverlayFadeTicks ? 255 : Shown * 255 / OverlayFadeTicks;
    Overlay.Pulse = (PresentTick % OverlayPulseTicks) * 256 / OverlayPulseTicks;
    CopyText(Overlay.Heading, sizeof(Overlay.Heading), "WORLD BEST");
    CopyText(Overlay.EmptyText, sizeof(Overlay.EmptyText), "No scores yet");
    Overlay.RowCount = Merged.Rows.size() < 3 ? (uint32_t)Merged.Rows.size() : 3;
    for (size_t i = 0; i < Merged.Rows.size() && i < 3; i++)
    {
        char Score[16];
        snprintf(Score, sizeof(Score), "%u", (unsigned)Merged.Rows[i].Score);
        CopyText(Overlay.Rows[i].Name, sizeof(Overlay.Rows[i].Name), Merged.Rows[i].Name.c_str()); // exactly as typed
        CopyText(Overlay.Rows[i].Score, sizeof(Overlay.Rows[i].Score), Score);
        CopyText(Overlay.Rows[i].Unit, sizeof(Overlay.Rows[i].Unit), Place->Unit);
        Overlay.Rows[i].IsNew = Merged.Rows[i].IsNew ? 1 : 0;
    }
}
} // namespace NetplayScores
