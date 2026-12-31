// nx2_fps: the frame rate and the resolution for overlays (Nintendo Switch 2), shared by the NX ports.
// SPDX-License-Identifier: MIT
//
// Lite Salt counts a game's pictures and sizes and leaves them in the game's memory, where overlays read them through
// kaiHEN. It does not run in homebrew: a port writes the same two blocks (the frame rate's version 2, the resolutions'
// version 4) into a page of its own data, and overlays that also look into homebrew find them at the start of it.
// Compiled only for the Switch 2 build (__SWITCH2__).
#pragma once

#if defined(__SWITCH2__)

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What the game draws at, and what it shows
void nx2FpsSetResolution(uint32_t width, uint32_t height, uint32_t out_width, uint32_t out_height);
// A picture was shown, or count of them with generated ones
void nx2FpsFrame(uint32_t count);
// The game has ended: overlays show nothing until the next picture.
void nx2FpsStop(void);

#ifdef __cplusplus
}
#endif

#endif // __SWITCH2__
