#pragma once
// Turns what the score reader knows and the copy of the global boards into
// the few lines of text the video plugin draws over a minigame's result
// screen (NETPLAY_OVERLAY). Free of emulator and network code so it can be
// unit tested (Netplay/Tests).
//
// The list is plain text on the game picture: a small "WORLD BEST" heading
// and up to three places. Scores made in this match are merged in by the
// server's own ranking rules (MergeLocal), so a new record shows at once,
// marked as new. It appears 15 game ticks after the result is final, fades
// in over 10 ticks, and goes when the minigame unloads. Time is counted in
// game ticks, never by the clock, so every player sees it at the same
// point of the game.
#include "NetplayScoreBoards.h"
#include "NetplayScoreReader.h"
#include <Project64-plugin-spec/NetplayOverlay.h>
#include <string>
#include <vector>

namespace NetplayScores
{
enum
{
    OverlayAppearTicks = 15, // after the first tick of the final result
    OverlayFadeTicks = 10,
    OverlayPulseTicks = 60, // one beat of the NEW! tag
    OverlayLayoutBlock = 0, // heading and rows stacked
    OverlayLayoutLine = 1,  // heading, then the places side by side
};

// Where a board's list goes on its game's result screen (640x480 grid)
struct OVERLAY_PLACE
{
    uint16_t Board;
    int32_t CentreX, CentreY;
    uint32_t Layout;
    const char * Unit; // shown after the score in smaller letters, may be ""
};

const OVERLAY_PLACE * FindPlace(uint16_t Board);

// One score a player of this match made
struct LOCAL_SCORE
{
    uint16_t Board = 0;
    std::string Name;
    uint32_t Score = 0;
    uint64_t TieKey = 0;
    // It made the top 3 when it was merged (kept, so the row still counts
    // as new once the server's own copy of the board contains it)
    bool Record = false;
};

// An overlay that draws nothing
void HiddenOverlay(NETPLAY_OVERLAY & Overlay);

// Who a finished round counts for. ConnectedMask bit n = port n is in the
// game when the result is taken; BackTicks: the tick each port came back on
// after dropping out, 0 = never left. A player who came back after the
// round had started sits it out: that machine did not see all of it. The
// tick is the host's, so every machine works out the same players.
uint8_t PlayersOfRound(const RESULT & Result, uint8_t ConnectedMask, const uint64_t BackTicks[4]);

// Adds this match's entries for a result: one per slot that the game marks
// human, that belongs to a connected player (ConnectedMask bit n = port n)
// and has a valid nickname. COM slots are skipped. Nothing is added for a
// result the board's limits rule out (impossible score, round too short):
// the server would refuse it too.
void AddLocalScores(const RESULT & Result, const std::string Names[4], uint8_t ConnectedMask, const uint8_t MatchId[32], std::vector<LOCAL_SCORE> & Scores);

// The rows to show for a board: the copy (null: no row known) with this
// match's scores merged in, in the order they were made. Rows from this
// match come out with IsNew set; Record is updated on the entries.
BOARD MergeMatchScores(const BOARD * Copy, uint16_t Board, std::vector<LOCAL_SCORE> & Scores);

// Boards: the copy of the global boards, null when there is none (then
// nothing is drawn). State: the reader's, as of the newest confirmed tick.
// KnownTick: the presented tick on which the result was first known here
// (the fade never starts before it). PresentTick: the tick of the frame
// about to be shown. Hide: something on screen says the list must go (the
// minigame is unloading, or the game's own "Play again" box is open).
void BuildOverlay(const BOARDS * Boards, const READER_STATE & State, std::vector<LOCAL_SCORE> & Scores, uint32_t KnownTick, uint32_t PresentTick, bool Hide, NETPLAY_OVERLAY & Overlay);
} // namespace NetplayScores
