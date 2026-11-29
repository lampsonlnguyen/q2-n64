// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SYSQ2_Q2FRONTEND_H_
#define SYSQ2_Q2FRONTEND_H_

#include "Base/Types.h"

// Shows the software frame (XRGB8888, w x h) on the Q2's screen.
void Q2_ShowFrame(const u32 *pixels, int w, int h);
// Once per N64 frame (each new VI origin): input, the player's menu, quitting.
void Q2_EndOfFrame(bool drawn);
// Controller 1 as the game reads it.
void Q2_GetN64Pad(u16 *buttons, s8 *stick_x, s8 *stick_y);

#endif
