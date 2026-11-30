/* SPDX-License-Identifier: GPL-2.0-or-later
 * LD_PRELOAD for running the real player (not Q2N64_HEADLESS) without a Q2, after
 * Q2-ClassiCube's test/fbshim.c: /dev/fb0 becomes a memory file shaped like the Q2's panel
 * (320 x 375 portrait, 32 bpp, red at bit 16, two pages). Each FBIOPAN_DISPLAY is a frame;
 * with FB_DUMP=dir, every FB_DUMP_EVERY-th (default 30) shown page is written there as
 * fbNNNNN.ppm, turned back to the 375 x 320 landscape view. As on the Q2's display controller,
 * the top byte is alpha: a pixel with 0 there shows black. At exit FB_FINAL, if set, gets
 * "pans N yoffset N".
 *
 *   qemu-mipsel -E LD_PRELOAD=build/q2/fbshim.so ... dist/.n64/q2-n64
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define W 320 /* panel, portrait */
#define H 375
static int fbfd = -1;
static unsigned yoff, pans;
static unsigned char *mem;

static int make_fd(void) {
    int fd = (int)syscall(SYS_memfd_create, "fb0", 0);
    if (fd < 0 || ftruncate(fd, W * 4 * H * 2)) return -1;
    return fd;
}

int open(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int mode = va_arg(ap, int);
    va_end(ap);
    if (!strcmp(path, "/dev/fb0")) return fbfd = make_fd();
    int (*real)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
    return real(path, flags, mode);
}

int open64(const char *path, int flags, ...) {
    va_list ap;
    va_start(ap, flags);
    int mode = va_arg(ap, int);
    va_end(ap);
    if (!strcmp(path, "/dev/fb0")) return fbfd = make_fd();
    int (*real)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open64");
    return real(path, flags, mode);
}

void *mmap(void *a, size_t n, int prot, int fl, int fd, off_t off) {
    void *(*real)(void *, size_t, int, int, int, off_t) =
        (void *(*)(void *, size_t, int, int, int, off_t))dlsym(RTLD_NEXT, "mmap");
    void *p = real(a, n, prot, fl, fd, off);
    if (fd == fbfd && fd >= 0) mem = p;
    return p;
}

static void final(void) {
    const char *f = getenv("FB_FINAL");
    FILE *o = f ? fopen(f, "w") : NULL;
    if (o) fprintf(o, "pans %u yoffset %u\n", pans, yoff), fclose(o);
}

static void dump(void) {
    const char *dir = getenv("FB_DUMP");
    const char *every_s = getenv("FB_DUMP_EVERY");
    unsigned every = every_s ? (unsigned)atoi(every_s) : 30;
    if (!dir || !mem || !every || pans % every) return;
    char path[512];
    snprintf(path, sizeof path, "%s/fb%05u.ppm", dir, pans);
    FILE *o = fopen(path, "wb");
    if (!o) return;
    /* The landscape view (375 x 320): view (x, y) is panel row x, column 319 - y. */
    fprintf(o, "P6\n%d %d\n255\n", H, W);
    const unsigned *page = (const unsigned *)mem + yoff * W;
    for (int y = 0; y < W; ++y)
        for (int x = 0; x < H; ++x) {
            unsigned c = page[x * W + (W - 1 - y)];
            if (!(c >> 24)) c = 0;
            unsigned char rgb[3] = {(unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c};
            fwrite(rgb, 1, 3, o);
        }
    fclose(o);
}

int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd != fbfd || fd < 0) {
        int (*real)(int, unsigned long, ...) = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
        return real(fd, req, arg);
    }
    if (req == FBIOGET_VSCREENINFO) {
        struct fb_var_screeninfo *v = arg;
        memset(v, 0, sizeof *v);
        v->xres = W; v->yres = H; v->xres_virtual = W; v->yres_virtual = 2 * H;
        v->yoffset = yoff; v->bits_per_pixel = 32;
        v->red.offset = 16; v->red.length = 8;
        v->green.offset = 8; v->green.length = 8;
        v->blue.offset = 0; v->blue.length = 8;
        return 0;
    }
    if (req == FBIOGET_FSCREENINFO) {
        struct fb_fix_screeninfo *f = arg;
        memset(f, 0, sizeof *f);
        f->line_length = W * 4;
        f->smem_len = W * 4 * H * 2;
        return 0;
    }
    if (req == FBIOPAN_DISPLAY) {
        const struct fb_var_screeninfo *v = arg;
        yoff = v->yoffset;
        ++pans;
        dump();
        static int registered;
        if (!registered) registered = 1, atexit(final);
        return 0;
    }
    return 0;
}
