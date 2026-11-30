/* SPDX-License-Identifier: GPL-2.0-or-later
 * Q2 display, input and audio for the N64 player. The display, ALSA and GPIO code
 * follows Pocket Boy's platform layer (github.com/SlayTheEarth/q2-boy, src/platform.c).
 */
#ifndef Q2N64_PLATFORM_H
#define Q2N64_PLATFORM_H
#include <signal.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define Q2_WIDTH 375   /* logical landscape view; the panel is 320x375 portrait */
#define Q2_HEIGHT 320
#define Q2_RGB(x) ((uint32_t)(x))

/* Q2 Pod card-app key codes (q2-pod docs/internals.md). */
enum { Q2_KEY_RETURN = 170, Q2_KEY_PLAY = 171, Q2_KEY_CENTRE = 218,
       Q2_KEY_PREVIOUS = 222, Q2_KEY_NEXT = 223 };

/* kind: 'k' key (action 'd'/'u', x = code), 't' touch (action 'd'/'m'/'u', x, y in the
 * 375x320 view), 'w' wheel (x = travel, 200 per turn, anticlockwise positive),
 * 'p' controller report from Q2 Devices (pad fields below), 'r' resync. */
typedef struct {
    char kind, action;
    int x, y;
} Q2Event;

/* Q2 Devices (DiamondBond/q2-devices) controller state. */
enum { PAD_A = 0x1, PAD_B = 0x2, PAD_X = 0x4, PAD_Y = 0x8, PAD_LB = 0x10, PAD_RB = 0x20,
       PAD_VIEW = 0x40, PAD_MENU = 0x80, PAD_XBOX = 0x100, PAD_LS = 0x200, PAD_RS = 0x400,
       PAD_UP = 0x800, PAD_DOWN = 0x1000, PAD_LEFT = 0x2000, PAD_RIGHT = 0x4000 };
typedef struct {
    unsigned buttons;
    int lx, ly, rx, ry; /* -32768..32767, y rising down */
    int lt, rt;         /* 0..1023 */
    int connected;      /* a report other than the disconnect line has arrived */
    uint64_t last_ns;
} Q2Pad;

extern volatile sig_atomic_t q2_quitting;

/* device/volume: the ALSA device and volume Q2 Pod passes a q2app with audio=1. */
int q2_platform_open(const char *app_id, const char *device, const char *volume);
void q2_platform_close(void);
int q2_platform_headless(void);

int q2_event(Q2Event *event);              /* 1 while events are pending */
void q2_wait(uint64_t deadline_ns);        /* sleeps until input or the deadline */
const Q2Pad *q2_pad(void);
/* Q2 Pod's idle timer only sees its own input; this keeps a game alive while the
 * player uses a controller or the touch screen (Q2 Devices does the same). */
void q2_touch_activity(void);

uint32_t *q2_canvas(void);                 /* 375x320 XRGB8888 */
void q2_present(void);
void q2_present_stats(char *out, unsigned size);   /* for the log; resets the slowest flip */

void q2_audio_set_rate(unsigned rate);
void q2_audio_write(const int16_t *samples, unsigned frames);     /* N64 order: R, L in memory */
void q2_audio_write_lr(const int16_t *samples, unsigned frames);  /* ordinary L, R */
void q2_audio_service(void);
void q2_audio_reset(void);
unsigned q2_audio_queued(void);
/* Gaps so far, for the log: times the device ran dry, and frames dropped from a full queue. */
void q2_audio_stats(unsigned *underruns, unsigned *dropped);
unsigned q2_audio_room(void);   /* frames at the written rate that fit in the queue now */
int q2_audio_open(void);

uint64_t q2_clock_ns(void);

#ifdef __cplusplus
}
#endif
#endif
