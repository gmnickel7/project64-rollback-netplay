#pragma once

// Where every letter of the netplay high-score text goes. Plain C++ with no GL and no plugin headers, so
// the same code runs inside GLideN64 and in the Linux test tool (test/overlay_dump.cpp), which is how the
// layout is checked without a Windows PC.

#include <stddef.h>
#include <stdint.h>
#include <vector>

#include "../../Project64-plugin-spec/NetplayOverlay.h"

namespace NetplayOverlayLayout
{

// One letter: a rectangle of the game picture and the piece of the sheet texture that goes on it
struct QUAD
{
    float X0, Y0, X1, Y1; // Pixels of the game picture, origin at its top left corner, Y down
    float U0, V0, U1, V1; // Texels of the sheet texture (see BuildTexture), origin top left
};

// Letters that are drawn in one go with one colour
struct BATCH
{
    float Red, Green, Blue; // 0..1, not multiplied by Alpha
    float Alpha;            // 0..1, already includes the overlay's Opacity
    std::vector<QUAD> Quads;
};

struct DRAWLIST
{
    int Level;                  // Which sheet to use: index into NetplayOverlayFont::g_Levels
    std::vector<BATCH> Batches; // In drawing order: all outlines first, then the letters, then their lower shade
    // Outer edge of everything drawn, outlines included, on the 640x480 grid (for the tests).
    // BoundsNoTag leaves out the NEW! tag, which hangs outside the block on purpose.
    float Bounds[4];
    float BoundsNoTag[4];
};

// Lays the overlay out for a game picture of PictureWidth x PictureHeight pixels.
// Returns false, with nothing in List, when there is nothing to draw (hidden, fully transparent, no size).
// MaxLevel is the finest sheet the caller can use (the plugin lowers it if the graphics card cannot hold
// the biggest texture).
bool Build(const NETPLAY_OVERLAY & Overlay, int PictureWidth, int PictureHeight, int MaxLevel, DRAWLIST & List);

// The sheet a picture of that size is drawn with: the smallest one that is at least as fine as the
// picture, but never finer than MaxLevel
int PickLevel(int PictureWidth, int PictureHeight, int MaxLevel);

// Unpacks sheet Level into the texture the plugin uploads: one byte per texel, Width x Height, three
// copies of the sheet stacked top to bottom (outline, letter, letter fading in towards the baseline).
// Values are already adjusted for the brightening that GLideN64's text shader applies (see the .cpp).
bool BuildTexture(int Level, std::vector<uint8_t> & Texels, int & Width, int & Height);

// The run-length unpacker on its own (exposed for the tests). False if the data does not fit Size exactly.
bool UnpackSheet(const unsigned char * Packed, int PackedSize, std::vector<uint8_t> & Out, size_t Size);

} // namespace NetplayOverlayLayout
