#pragma once

// Optional video plugin export used by the netplay build: a few lines of text (the global high scores)
// that the plugin draws over the game picture on every presented frame. Plain C, no dependencies beyond
// stdint. A plugin without this export simply has the feature off.

#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct
{
    uint32_t Size;    // sizeof(NETPLAY_OVERLAY), for versioning
    uint32_t Visible; // 0 = draw nothing
    uint32_t Layout;  // 0 = block (heading + rows stacked), 1 = line (heading, then places side by side, name over score)
    int32_t CentreX, CentreY; // Centre of the whole text block on a 640x480 grid mapped onto the game picture
    uint32_t Opacity;  // 0..255 (fade in)
    uint32_t Pulse;    // 0..255, phase for the pulsing NEW! tag (caller counts game ticks)
    uint32_t RowCount; // 0..3; 0 = draw Heading and EmptyText only
    char Heading[32];   // "WORLD BEST"
    char EmptyText[32]; // "No scores yet"
    struct
    {
        char Name[20];
        char Score[16];
        char Unit[12]; // May be ""
        uint32_t IsNew;
    } Rows[3]; // Rank is index + 1
} NETPLAY_OVERLAY;

// The plugin copies the struct; NULL or Visible == 0 hides the text. Whatever was set last is drawn on
// every presented frame until it is replaced. May be called from any thread.
//
//   void CALL NetplayOverlay(const NETPLAY_OVERLAY * Overlay);

#if defined(__cplusplus)
}
#endif
