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
/* A game is starting: the covers held go, their memory back to the system. */
void cover_release(void);
/* What Cover Flow shows for a game: given its artwork as read (art false: none, the pixels a
 * plain cartridge), fill out (COVER_SIZE square at most) and its size; a size of 0 shows the
 * artwork as it is. Setting it clears the covers held. Used to show each game as a cartridge
 * with its cover as the label. cover_image still gives the artwork. */
typedef void (*CoverDresser)(const uint32_t *art, unsigned width, unsigned height, bool has_art,
                             const char *name, uint32_t *out, unsigned *out_width, unsigned *out_height);
void cover_set_dresser(CoverDresser fn);
void cover_cache_open(const char *data_dir);
void cover_cache_clear(void);
void cover_prefetch(const char *directory, const char *fallback, const char *name);
void cover_draw(uint32_t *canvas, const char *directory, const char *fallback, const char *name,
                float distance, int offset_y);
bool cover_hit(const char *directory, const char *fallback, const char *name, float distance, int x, int y);
bool cover_badge_position(const char *directory, const char *fallback, const char *name,
                          float distance, int size, int *x, int *y);
/* The decoded artwork (at most COVER_SIZE square, ARGB), undressed. Returns false when the game
 * has none and pixels is the plain cartridge drawing. */
bool cover_image(const char *directory, const char *fallback, const char *name,
                 const uint32_t **pixels, unsigned *width, unsigned *height);
/* Where Cover Flow draws the selected cover (distance 0), as shown (dressed), in the 375x320 view. */
void cover_centre_rect(const char *directory, const char *fallback, const char *name,
                       int *x, int *y, int *width, int *height);
/* Any picture through the covers' reader and its card cache: a PNG or JPEG at path, its largest
 * side made COVER_SIZE, into pixels (COVER_SIZE * COVER_SIZE, ARGB). The title bar's image. */
bool cover_read_image(const char *path, uint32_t *pixels, unsigned *width, unsigned *height);

#ifdef __cplusplus
}
#endif
#endif
