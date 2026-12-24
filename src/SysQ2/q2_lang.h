/* SPDX-License-Identifier: GPL-2.0-or-later
 * q2_lang.h: an app's text in the language Q2 Pod is set to, with the glyphs it needs.
 *
 * Q2 Pod's language is LANG under [Q2POD] in /mnt/data/config.ini, and it counts only while the
 * firmware's own copy of it, /mnt/data/q2-lang-<code>.tsv, is there (Q2 Pod's docs/internals.md,
 * Languages). Anything else is English. The app has no language setting of its own.
 *
 * The texts are lang/<code>.q2l beside the program, compiled from lang/<code>.tsv by
 * tools/langpack.py, and lang/ascii.q2l has the letters every language shares. No file, a damaged
 * file or a text it lacks: English, drawn as it always was. */
#ifndef Q2_LANG_H
#define Q2_LANG_H

#ifdef __cplusplus
extern "C" {
#endif

/* data_dir: "/mnt/data". lang_dir: "<app folder>/lang". True with a language, false for English. */
int q2l_init(const char *data_dir, const char *lang_dir);
/* The usual call: Q2_LANG_DATA (for tests) or /mnt/data, and lang/ beside the running program. */
int q2l_init_app(void);
int q2l_on(void);

/* A text's translation, or the text itself: English, a text the file lacks, a game's name. */
const char *q2l_text(const char *english) __attribute__((format_arg(1)));
/* The same for a printf format. A line whose conversions aren't exactly the English's is never
 * used, whatever the file on the card says. */
const char *q2l_format(const char *english) __attribute__((format_arg(1)));

/* Sizes go by the app's own names for them (16, 20, 24...). All of these are for q2l_on() only. */
int q2l_width(const char *text, int size);
/* The largest size, at most size, at which text fits width; the smallest there is when none does. */
int q2l_fit(const char *text, int size, int width);
/* Calls put for each pixel with ink, alpha 17-255. x, y: where the app draws its own text of size
 * slot; a smaller size is centred on that line. Stops before the first letter that passes right.
 * Returns the x after the text. */
typedef void (*q2l_put)(void *context, int x, int y, unsigned alpha);
int q2l_draw(const char *text, int size, int slot, int x, int y, int right, q2l_put put, void *context);

#ifdef __cplusplus
}
#endif
#endif
