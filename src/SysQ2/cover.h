// SPDX-License-Identifier: GPL-2.0-or-later
// Cover Flow covers (from Pocket Boy, src/cover.h). name is the ROM's file name: its artwork is
// <directory>/<stem>.png|.jpg|.jpeg, else the same in fallback (may be NULL).
#ifndef Q2N64_COVER_H
#define Q2N64_COVER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COVER_SIZE 160
#define COVER_DRAG_PIXELS 90
#define COVER_REACH 3.5f

void cover_clear(void);
void cover_cache_open(const char *data_dir);
void cover_cache_clear(void);
void cover_prefetch(const char *directory, const char *fallback, const char *name);
void cover_draw(uint32_t *canvas, const char *directory, const char *fallback, const char *name,
                float distance, int offset_y);
bool cover_hit(const char *directory, const char *fallback, const char *name, float distance, int x, int y);
bool cover_badge_position(const char *directory, const char *fallback, const char *name,
                          float distance, int size, int *x, int *y);

#ifdef __cplusplus
}
#endif
#endif
