// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef Q2N64_INTRO_H
#define Q2N64_INTRO_H

// Plays a Q2V1 boot intro (tools/make-intro.py) on the Q2's screen and audio; any press
// skips it. Returns false if the file is missing or isn't an intro.
bool Q2_PlayIntro(const char *path);

#endif
