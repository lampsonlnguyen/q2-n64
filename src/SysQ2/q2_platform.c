/* SPDX-License-Identifier: GPL-2.0-or-later
 * Q2 display, input and audio. The framebuffer rotation, double-buffered pan, ALSA
 * queue and Q2 Pod input socket follow Pocket Boy's src/platform.c
 * (github.com/SlayTheEarth/q2-boy); the controller feed is Q2 Devices'
 * /tmp/q2-devices.pad protocol (github.com/DiamondBond/q2-devices, README).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "q2_platform.h"
#include "q2_alsa.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define PAD_SOCKET "/tmp/q2-devices.pad"
#define ADDON_SEEN "/tmp/q2-addon.seen"

volatile sig_atomic_t q2_quitting;

static int fb = -1, sock = -1, pad_sock = -1, back, stride, original_y, headless;
static int stop_pipe[2] = {-1, -1};
static volatile sig_atomic_t signal_writer = -1;
static struct fb_var_screeninfo video;
static size_t map_size;
static uint32_t *map;
static uint32_t canvas[Q2_WIDTH * Q2_HEIGHT];
static char input_path[108];
static Q2Pad pad;
static uint64_t last_seen_touch;
static unsigned frame_number;

uint64_t q2_clock_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

static void request_quit(int sig) {
    (void)sig;
    int saved_errno = errno;
    q2_quitting = 1;
    if (signal_writer >= 0) (void)!write(signal_writer, "q", 1);
    errno = saved_errno;
}

/* ---- audio ------------------------------------------------------------ */
#ifdef Q2_HOST
/* Host test builds run headless, without ALSA. */
int snd_pcm_open(snd_pcm_t **p, const char *n, int s, int m) { (void)p; (void)n; (void)s; (void)m; return -1; }
int snd_pcm_set_params(snd_pcm_t *p, int f, int a, unsigned c, unsigned r, int s, unsigned l) {
    (void)p; (void)f; (void)a; (void)c; (void)r; (void)s; (void)l; return -1; }
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n) { (void)p; (void)b; return (snd_pcm_sframes_t)n; }
int snd_pcm_recover(snd_pcm_t *p, int e, int s) { (void)p; (void)s; return e; }
int snd_pcm_drop(snd_pcm_t *p) { (void)p; return 0; }
int snd_pcm_prepare(snd_pcm_t *p) { (void)p; return 0; }
int snd_pcm_close(snd_pcm_t *p) { (void)p; return 0; }
#endif
static snd_pcm_t *pcm;
static char audio_device[64] = "plughw:0,0";
static int soft_volume = 100, jack;
static unsigned sample_rate = 44100; /* the rate written (the game's) */
static unsigned device_rate;          /* the PCM's: a standard rate, resampled to */
static uint32_t resample_pos;          /* 16.16, from the previous source frame */
static int resample_prev[2];
#define PCM_QUEUE 8192
static int16_t audio_queue[PCM_QUEUE][2];
static unsigned audio_underruns;   /* the device ran dry: a gap in the sound (for the log) */
static unsigned audio_dropped;     /* frames dropped from a full queue: a skip (for the log) */
static unsigned audio_head, audio_count;

static void dac(unsigned long request, int value) {
    int fd = open("/dev/shanling_dac", O_RDWR | O_CLOEXEC);
    if (fd >= 0) { ioctl(fd, request, &value); close(fd); }
}

int q2_audio_open(void) {
    if (pcm || headless) return pcm != NULL;
    const char *device = audio_device;
    char usb[32] = "plughw:1,0";
    if (!strcmp(device, "usb")) {
        FILE *cards = fopen("/proc/asound/cards", "r");
        if (cards) {
            char row[256];
            int n;
            while (fgets(row, sizeof row, cards)) {
                if (strstr(row, "USB-Audio") && sscanf(row, "%d", &n) == 1) {
                    snprintf(usb, sizeof usb, "plughw:%d,0", n);
                    break;
                }
            }
            fclose(cards);
        }
        device = usb;
    }
    jack = !strcmp(device, "plughw:0,0");
    setenv("LIBASOUND_THREAD_SAFE", "0", 1);
    /* The PCM runs at a standard rate and games' own rates (Mario Kart 64's 26,807 Hz, which the
     * Q2's ALSA refuses: "Unable to get period size") are resampled to it in q2_audio_write. */
    static const unsigned rates[] = {48000, 44100, 32000};
    for (int i = 0; i < (jack ? 20 : 35) && !q2_quitting; ++i) {
        for (unsigned r = 0; r < sizeof rates / sizeof rates[0]; ++r) {
            if (snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) != 0) break;
            if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2,
                                   rates[r], 1, 160000) == 0) {
                device_rate = rates[r];
                resample_pos = 0;
                if (jack) { dac(0xc0044d1bu, 0); dac(0xc0044d1fu, 0); }
                fprintf(stderr, "[q2-n64] sound: %s at %u Hz\n", device, device_rate);
                return 1;
            }
            snd_pcm_close(pcm);
            pcm = NULL;
        }
        usleep(100000);
    }
    fprintf(stderr, "ALSA open failed for %s\n", device);
    return 0;
}

static void audio_release(void) {
    audio_head = audio_count = 0;
    if (!pcm) return;
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
    pcm = NULL;
    if (jack) dac(0xc0044d1fu, 1);
}

/* A game's own rate: what it writes is resampled to the PCM's (q2_audio_open). */
void q2_audio_set_rate(unsigned rate) {
    if (rate < 4000 || rate > 96000 || rate == sample_rate) return;
    sample_rate = rate;
    resample_pos = 0;
    fprintf(stderr, "[q2-n64] game sound at %u Hz\n", rate);
}

void q2_audio_reset(void) {
    audio_head = audio_count = 0;
    if (pcm) { snd_pcm_drop(pcm); snd_pcm_prepare(pcm); }
}

unsigned q2_audio_queued(void) { return audio_count; }
void q2_audio_stats(unsigned *underruns, unsigned *dropped) {
    *underruns = audio_underruns;
    *dropped = audio_dropped;
}

/* Frames at the written (game's) rate that fit in the queue now. */
unsigned q2_audio_room(void) {
    if (!pcm || !device_rate) return 0;
    return (unsigned)((uint64_t)(PCM_QUEUE - audio_count) * sample_rate / device_rate);
}

void q2_audio_service(void) {
    while (pcm && audio_count) {
        unsigned span = PCM_QUEUE - audio_head;
        unsigned count = audio_count < span ? audio_count : span;
        snd_pcm_sframes_t written = snd_pcm_writei(pcm, audio_queue[audio_head], count);
        if (written == -EPIPE || written == -ESTRPIPE) {
            ++audio_underruns;
            written = snd_pcm_recover(pcm, (int)written, 1);
            if (!written) written = snd_pcm_writei(pcm, audio_queue[audio_head], count);
        }
        if (!written || written == -EAGAIN || written == -EINTR) return;
        if (written < 0) { audio_head = audio_count = 0; return; }
        audio_head = (audio_head + (unsigned)written) % PCM_QUEUE;
        audio_count -= (unsigned)written;
    }
}

static void queue_frame(int l, int r) {
    if (audio_count == PCM_QUEUE) { /* full: drop the oldest rather than block the emulator */
        audio_head = (audio_head + 1) % PCM_QUEUE;
        --audio_count;
        ++audio_dropped;
    }
    unsigned tail = (audio_head + audio_count) % PCM_QUEUE;
    audio_queue[tail][0] = (int16_t)(l * soft_volume / 100);
    audio_queue[tail][1] = (int16_t)(r * soft_volume / 100);
    ++audio_count;
}

/* Linear resampling from sample_rate to device_rate, continuous across calls. */
static void write_frames(const int16_t *samples, unsigned frames, int n64_order) {
    if (!pcm || !device_rate) return;
    q2_audio_service();
    const uint32_t step = (uint32_t)(((uint64_t)sample_rate << 16) / device_rate);
    for (unsigned i = 0; i < frames; ++i) {
        /* N64 audio buffers hold each stereo pair right channel first in memory
         * (16-bit words swapped by the 32-bit RDRAM layout). */
        const int l = n64_order ? samples[2 * i + 1] : samples[2 * i];
        const int r = n64_order ? samples[2 * i] : samples[2 * i + 1];
        while (resample_pos < 65536) {
            const int f = (int)resample_pos;
            queue_frame(resample_prev[0] + (((l - resample_prev[0]) * f) >> 16),
                        resample_prev[1] + (((r - resample_prev[1]) * f) >> 16));
            resample_pos += step;
        }
        resample_pos -= 65536;
        resample_prev[0] = l;
        resample_prev[1] = r;
    }
    q2_audio_service();
}

void q2_audio_write(const int16_t *samples, unsigned frames) { write_frames(samples, frames, 1); }
void q2_audio_write_lr(const int16_t *samples, unsigned frames) { write_frames(samples, frames, 0); }

/* ---- display ---------------------------------------------------------- */
uint32_t *q2_canvas(void) { return canvas; }
int q2_platform_headless(void) { return headless; }

static void rotate_frame(uint32_t *page, int pitch, const uint32_t *pixels) {
    const int tile = 8;
    for (int left = 0; left < Q2_WIDTH; left += tile) {
        int right = left + tile < Q2_WIDTH ? left + tile : Q2_WIDTH;
        for (int top = 0; top < Q2_HEIGHT; top += tile) {
            for (int x = left; x < right; ++x) {
                uint32_t *dest = page + x * pitch + Q2_HEIGHT - 1 - top;
                const uint32_t *src = pixels + top * Q2_WIDTH + x;
                /* The X2000's display controller reads the top byte as alpha: 0 shows black.
                 * Pocket Boy's and Q2-PSXEmu's pixels all carry 0xff there; ours get it here. */
                for (int y = 0; y < tile && top + y < Q2_HEIGHT; ++y) dest[-y] = src[y * Q2_WIDTH] | 0xff000000u;
            }
        }
    }
}

/* Headless runs (tests, qemu) can dump frames as PPM: Q2N64_DUMP=dir, every Nth frame. */
static void dump_frame(void) {
    const char *dir = getenv("Q2N64_DUMP");
    if (!dir) return;
    const char *every_s = getenv("Q2N64_DUMP_EVERY");
    unsigned every = every_s ? (unsigned)atoi(every_s) : 30;
    if (!every || frame_number % every) return;
    char path[512];
    snprintf(path, sizeof path, "%s/frame%05u.ppm", dir, frame_number);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", Q2_WIDTH, Q2_HEIGHT);
    for (int i = 0; i < Q2_WIDTH * Q2_HEIGHT; ++i) {
        unsigned char rgb[3] = {(unsigned char)(canvas[i] >> 16), (unsigned char)(canvas[i] >> 8),
                                (unsigned char)canvas[i]};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

/* Page flips, for the log (q2_present_stats): how many, how many failed and why, the slowest. */
static unsigned pans, pan_failures, last_pan_errno, slowest_pan_us;

void q2_present(void) {
    ++frame_number;
    if (headless) { dump_frame(); return; }
    uint32_t *page = map + back * stride;
    rotate_frame(page, stride, canvas);
    video.yoffset = (unsigned)back;
    const uint64_t before = q2_clock_ns();
    if (!ioctl(fb, FBIOPAN_DISPLAY, &video)) back = back ? 0 : Q2_WIDTH;
    else { ++pan_failures; last_pan_errno = (unsigned)errno; }
    const unsigned us = (unsigned)((q2_clock_ns() - before) / 1000);
    if (us > slowest_pan_us) slowest_pan_us = us;
    ++pans;
}

void q2_present_stats(char *out, unsigned size) {
    struct fb_var_screeninfo now;
    int shown = -1;
    if (fb >= 0 && !ioctl(fb, FBIOGET_VSCREENINFO, &now)) shown = (int)now.yoffset;
    snprintf(out, size, "presents %u, flips failed %u (errno %u), slowest flip %u us, page shown %d, next %d",
             pans, pan_failures, last_pan_errno, slowest_pan_us, shown, back);
    slowest_pan_us = 0;
}

/* ---- input ------------------------------------------------------------ */
static int bind_dgram(const char *path) {
    struct sockaddr_un address;
    memset(&address, 0, sizeof address);
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path, sizeof address.sun_path, "%s", path);
    int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s < 0) return -1;
    unlink(path);
    if (bind(s, (struct sockaddr *)&address, sizeof address)) { close(s); return -1; }
    return s;
}

static int parse_pad(const char *line) {
    unsigned b;
    int lx, ly, rx, ry, lt, rt;
    if (sscanf(line, "p %x %d %d %d %d %d %d", &b, &lx, &ly, &rx, &ry, &lt, &rt) != 7) return 0;
    pad.buttons = b;
    pad.lx = lx; pad.ly = ly; pad.rx = rx; pad.ry = ry; pad.lt = lt; pad.rt = rt;
    /* Devices sends exactly "p 0 0 0 0 0 0 0" when the controller disconnects; a
     * connected pad's sticks are never all at exact zero. */
    pad.connected = b || lx || ly || rx || ry || lt || rt;
    pad.last_ns = q2_clock_ns();
    return 1;
}

const Q2Pad *q2_pad(void) { return &pad; }

void q2_touch_activity(void) {
    uint64_t now = q2_clock_ns();
    if (now - last_seen_touch < 2000000000ull) return;
    last_seen_touch = now;
    int fd = open(ADDON_SEEN, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
    utimensat(AT_FDCWD, ADDON_SEEN, NULL, 0);
}

int q2_event(Q2Event *e) {
    char buffer[128];
    ssize_t n;
    if (pad_sock >= 0 && (n = recv(pad_sock, buffer, sizeof buffer - 1, MSG_DONTWAIT)) > 0) {
        buffer[n] = 0;
        memset(e, 0, sizeof *e);
        if (parse_pad(buffer)) e->kind = 'p';
        return 1;
    }
    n = sock < 0 ? -1 : recv(sock, buffer, sizeof buffer - 1, MSG_DONTWAIT);
    if (n < 1) return 0;
    buffer[n] = 0;
    memset(e, 0, sizeof *e);
    if (buffer[0] == 'w' && sscanf(buffer + 1, "%d", &e->x) == 1) e->kind = 'w';
    else if ((buffer[0] == 'k' || buffer[0] == 't') &&
             sscanf(buffer + 1, " %c %d %d", &e->action, &e->x, &e->y) >= 2)
        e->kind = buffer[0];
    return 1;
}

void q2_wait(uint64_t deadline) {
    if (q2_quitting) return;
    struct pollfd input[] = {{sock, POLLIN, 0}, {pad_sock, POLLIN, 0}, {stop_pipe[0], POLLIN, 0}};
    struct timespec timeout, *limit = NULL;
    if (deadline != UINT64_MAX) {
        uint64_t now = q2_clock_ns();
        if (now >= deadline) return;
        uint64_t delay = deadline - now;
        timeout.tv_sec = (time_t)(delay / 1000000000ull);
        timeout.tv_nsec = (long)(delay % 1000000000ull);
        limit = &timeout;
    }
    (void)ppoll(input, sizeof input / sizeof input[0], limit, NULL);
}

int q2_platform_open(const char *app_id, const char *device, const char *volume) {
    if (pipe2(stop_pipe, O_NONBLOCK | O_CLOEXEC)) return 0;
    signal_writer = stop_pipe[1];
    signal(SIGTERM, request_quit);
    signal(SIGINT, request_quit);
    signal(SIGPIPE, SIG_IGN);
    if (device && *device) snprintf(audio_device, sizeof audio_device, "%s", device);
    if (volume && *volume && *volume != 'h') {
        int v = atoi(volume);
        if (v >= 0 && v <= 100) soft_volume = v;
    }

    headless = getenv("Q2N64_HEADLESS") != NULL;
    if (!headless) {
        struct fb_fix_screeninfo fixed;
        fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
        if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &video) || ioctl(fb, FBIOGET_FSCREENINFO, &fixed)) {
            fprintf(stderr, "No Q2 framebuffer (/dev/fb0: %s); set Q2N64_HEADLESS=1 to run without a display\n", strerror(errno));
            return 0;
        }
        original_y = (int)video.yoffset;
        back = original_y ? 0 : Q2_WIDTH;
        stride = (int)fixed.line_length / 4;
        if (video.xres != Q2_HEIGHT || video.yres != Q2_WIDTH || video.yres_virtual < 2 * Q2_WIDTH ||
            video.bits_per_pixel != 32 || stride < Q2_HEIGHT ||
            (size_t)2 * Q2_WIDTH * (size_t)stride * 4 > fixed.smem_len) {
            fprintf(stderr, "Unexpected framebuffer layout: %ux%u, virtual %ux%u, %u bpp, line %u, memory %u\n",
                    video.xres, video.yres, video.xres_virtual, video.yres_virtual, video.bits_per_pixel,
                    fixed.line_length, fixed.smem_len);
            return 0;
        }
        fprintf(stderr, "[q2-n64] panel %ux%u, virtual %ux%u, offset %u, %u bpp (r %u g %u b %u), line %u, memory %u, page %d first\n",
                video.xres, video.yres, video.xres_virtual, video.yres_virtual, video.yoffset, video.bits_per_pixel,
                video.red.offset, video.green.offset, video.blue.offset, fixed.line_length, fixed.smem_len, back);
        map_size = fixed.smem_len;
        map = mmap(NULL, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0);
        if (map == MAP_FAILED) { fprintf(stderr, "mmap of /dev/fb0 failed: %s\n", strerror(errno)); map = NULL; return 0; }
    }
    snprintf(input_path, sizeof input_path, "/tmp/q2-%s.input.sock", app_id);
    sock = bind_dgram(headless && getenv("Q2N64_INPUT") ? getenv("Q2N64_INPUT") : input_path);
    if (!headless || getenv("Q2N64_PAD")) pad_sock = bind_dgram(headless && getenv("Q2N64_PAD") ? getenv("Q2N64_PAD") : PAD_SOCKET);
    return 1;
}

void q2_platform_close(void) {
    audio_release();
    if (sock >= 0) { close(sock); unlink(input_path); sock = -1; }
    if (pad_sock >= 0) { close(pad_sock); unlink(PAD_SOCKET); pad_sock = -1; }
    if (stop_pipe[1] >= 0) {
        signal_writer = -1;
        close(stop_pipe[1]);
        close(stop_pipe[0]);
        stop_pipe[0] = stop_pipe[1] = -1;
    }
    if (map) {
        video.yoffset = (unsigned)original_y;
        ioctl(fb, FBIOPAN_DISPLAY, &video);
        munmap(map, map_size);
        map = NULL;
    }
    if (fb >= 0) { close(fb); fb = -1; }
}
