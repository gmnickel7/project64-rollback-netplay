#pragma once

// GLideN64 side of the netplay high-score text (see Source/Project64-plugin-spec/NetplayOverlay.h).
//
// GLideN64's own source is a stock git submodule and stays that way. These two functions are called from
// a copy of its GraphicsDrawer.cpp that the build makes with two extra lines (apply_hook.ps1, run as the
// pre-build step of GLideN64.vcxproj); everything else lives in this folder.

namespace NetplayOverlayGL
{

// Called on every presented frame, after the game picture is on the back buffer and before the buffers
// are swapped. Does nothing at all while no overlay is showing.
void Draw();

// Called when GLideN64 throws away its GL objects (window resize, full screen switch, ROM close)
void Destroy();

// Defined only in the hooked copy of GraphicsDrawer.cpp. NetplayOverlayGL.cpp calls it, so a build that
// compiles the stock file instead (which would export NetplayOverlay but never draw) fails at link time.
bool HooksCompiledIn();

} // namespace NetplayOverlayGL
