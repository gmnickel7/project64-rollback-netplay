#pragma once

// Letter sheet of the netplay high-score text. The tables themselves are in NetplayOverlayFontData.cpp,
// which font/make_font_sheet.py writes; this header only describes them. No GL, no plugin headers: the
// Linux test tool includes it as well.

#include <stdint.h>

namespace NetplayOverlayFont
{

// Letter sizes in the sheet. Keep in step with SIZES in font/make_font_sheet.py.
enum
{
    SIZE_SCORE = 0,      // 22: score in the block layout
    SIZE_ROW = 1,        // 18: rank and nickname in the block layout
    SIZE_LINE_SCORE = 2, // 16: score and unit in the line layout, "No scores yet"
    SIZE_HEADING = 3,    // 14: heading of the block layout
    SIZE_SMALL = 4,      // 13: units in the block layout, heading and nicknames in the line layout
    SIZE_TAG = 5,        // 9: the NEW! tag (only the letters N, E, W and !)
    SIZE_COUNT = 6,
};

// The sheet exists at three scales so the plugin can pick the one nearest to the size of the game picture
enum
{
    LEVEL_COUNT = 3,
};

// Measurements of one letter size, in pixels of the 640x480 grid
struct SIZE_METRICS
{
    float Size;
    float Ascent;
    float Descent;
    float CapHeight;     // Height of a capital letter above the baseline
    float Advance[128];  // How far the pen moves after each character; 0 = not in the sheet
};

// Where one letter sits in a sheet, in texels of that sheet
struct GLYPH
{
    uint16_t X, Y, W, H; // Its picture (W == 0: nothing to draw, for example a space)
    int16_t BearX;       // From the pen to the left edge of the picture
    int16_t BearY;       // From the baseline to the top edge of the picture (negative = above)
};

struct LEVEL
{
    int Scale;                    // Sheet texels per grid pixel: 1, 2 or 4
    int Width, Height;
    int PackedSize;
    const unsigned char * Packed; // Run-length packed, see NetplayOverlayLayout::UnpackSheet
    const GLYPH (*Glyphs)[128];   // [SIZE_COUNT][128]
};

extern const SIZE_METRICS g_Sizes[SIZE_COUNT];
extern const LEVEL g_Levels[LEVEL_COUNT];

} // namespace NetplayOverlayFont
