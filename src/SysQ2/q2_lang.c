/* SPDX-License-Identifier: GPL-2.0-or-later
 * See q2_lang.h. tools/langpack.py describes the .q2l format. */
#include "q2_lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { FILE_MAX = 768 * 1024, HEAD = 8, TEXT = 8, SIZE = 12, GLYPH = 12, SPEC_MAX = 8 };

typedef struct {
    unsigned char *d;
    unsigned n, texts, sizes;
} Pack;
static Pack ascii, words;

static unsigned u16(const Pack *p, unsigned at) { return p->d[at] | (unsigned)p->d[at + 1] << 8; }
static unsigned u32(const Pack *p, unsigned at) { return u16(p, at) | u16(p, at + 2) << 16; }
static unsigned size_at(const Pack *p, unsigned i) { return HEAD + p->texts * TEXT + i * SIZE; }
static const char *text_at(const Pack *p, unsigned i, unsigned which) {
    return (const char *)p->d + u32(p, HEAD + i * TEXT + which * 4);
}

static void drop(Pack *p) {
    free(p->d);
    memset(p, 0, sizeof *p);
}

/* Every offset is checked once here, so drawing needs no checks. */
static int sound(Pack *p) {
    if (p->n < HEAD || memcmp(p->d, "Q2L2", 4)) return 0;
    p->texts = u16(p, 4), p->sizes = p->d[6];
    if (!p->sizes || HEAD + p->texts * TEXT + p->sizes * SIZE > p->n) return 0;
    for (unsigned i = 0; i < p->texts * 2; ++i) {
        unsigned at = u32(p, HEAD + i * 4);
        if (at >= p->n || !memchr(p->d + at, 0, p->n - at)) return 0;
    }
    for (unsigned i = 1; i < p->texts; ++i)
        if (strcmp(text_at(p, i - 1, 0), text_at(p, i, 0)) >= 0) return 0;
    for (unsigned i = 0; i < p->sizes; ++i) {
        unsigned at = size_at(p, i), count = u16(p, at + 4), glyphs = u32(p, at + 8);
        if (i && p->d[at] >= p->d[at - SIZE]) return 0; /* largest first */
        if (glyphs > p->n || count > (p->n - glyphs) / GLYPH) return 0;
        for (unsigned g = 0; g < count; ++g) {
            unsigned rec = glyphs + g * GLYPH, pixels = u32(p, rec + 8);
            unsigned bytes = (p->d[rec + 2] * p->d[rec + 3] + 1u) / 2;
            if (pixels > p->n || bytes > p->n - pixels) return 0;
        }
    }
    return 1;
}

static int load(Pack *p, const char *dir, const char *name) {
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/%s.q2l", dir, name);
    FILE *f = n > 0 && n < (int)sizeof path ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (size > 0 && size <= FILE_MAX && !fseek(f, 0, SEEK_SET) && (p->d = malloc((size_t)size))) {
        p->n = (unsigned)size;
        if (fread(p->d, 1, p->n, f) != p->n || !sound(p)) drop(p);
    }
    fclose(f);
    return p->d != NULL;
}

static char *trim(char *s) {
    s += strspn(s, " \t");
    size_t n = strlen(s);
    while (n && strchr(" \t\r\n", s[n - 1])) s[--n] = 0;
    return s;
}

/* LANG under [Q2POD]: letters and '_', 2 to 11 of them, so never a path. */
static int language(const char *data_dir, char code[12]) {
    char line[512];
    snprintf(line, sizeof line, "%s/config.ini", data_dir);
    FILE *f = fopen(line, "r");
    if (!f) return 0;
    int section = 0, found = 0;
    while (!found && fgets(line, sizeof line, f)) {
        char *s = trim(line), *value;
        if (*s == '[') { section = !strcmp(s, "[Q2POD]"); continue; }
        if (!section || !(value = strchr(s, '='))) continue;
        *value++ = 0;
        if (strcmp(trim(s), "LANG")) continue;
        value = trim(value);
        size_t n = strlen(value);
        found = n >= 2 && n <= 11 &&
                strspn(value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_") == n;
        if (!found) break;
        memcpy(code, value, n + 1);
    }
    fclose(f);
    return found;
}

int q2l_init(const char *data_dir, const char *lang_dir) {
    char code[12], path[512];
    drop(&words);
    drop(&ascii);
    if (!language(data_dir, code)) return 0;
    int n = snprintf(path, sizeof path, "%s/q2-lang-%s.tsv", data_dir, code);
    if (n < 0 || n >= (int)sizeof path || access(path, R_OK)) return 0;
    if (load(&words, lang_dir, code) && load(&ascii, lang_dir, "ascii") && words.sizes == ascii.sizes) {
        unsigned i = 0;
        while (i < words.sizes && u16(&ascii, size_at(&ascii, i) + 4) == 95 &&
               !memcmp(words.d + size_at(&words, i), ascii.d + size_at(&ascii, i), 4)) ++i;
        if (i == words.sizes) return 1;
    }
    drop(&words);
    drop(&ascii);
    return 0;
}

int q2l_init_app(void) {
    char dir[768];
    const char *data = getenv("Q2_LANG_DATA");
    ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 8);
    if (n <= 0) return 0;
    dir[n] = 0;
    char *slash = strrchr(dir, '/');
    if (!slash) return 0;
    strcpy(slash, "/lang");
    return q2l_init(data && *data ? data : "/mnt/data", dir);
}

int q2l_on(void) { return words.d != NULL; }

const char *q2l_text(const char *english) {
    unsigned low = 0, high = words.texts;
    while (low < high) {
        unsigned middle = (low + high) / 2;
        int order = strcmp(english, text_at(&words, middle, 0));
        if (!order) return text_at(&words, middle, 1);
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return english;
}

/* A format's conversions, each at the argument it reads ("%2$d" is the second's). -1 for one this
 * doesn't know, too many, or a mix of numbered and not, which printf can't read either. */
typedef struct { const char *s; size_t n; } Spec;
static int specs(const char *s, Spec out[SPEC_MAX]) {
    int count = 0, numbered = -1;
    memset(out, 0, SPEC_MAX * sizeof *out);
    while ((s = strchr(s, '%'))) {
        if (*++s == '%') { ++s; continue; }
        size_t digits = strspn(s, "0123456789");
        int here = digits && s[digits] == '$', at = count;
        if (numbered >= 0 && numbered != here) return -1;
        numbered = here;
        if (here) {
            if (digits != 1 || *s < '1' || *s > '0' + SPEC_MAX) return -1;
            at = *s - '1';
            s += 2;
        }
        size_t n = strspn(s, "-+ #0123456789.hlzjt");
        if (!s[n] || !strchr("diouxXeEfFgGaAcsp", s[n]) || at >= SPEC_MAX || out[at].s) return -1;
        out[at] = (Spec){s, n + 1};
        s += n + 1;
        ++count;
    }
    for (int i = 0; i < count; ++i)
        if (!out[i].s) return -1;
    return count;
}

const char *q2l_format(const char *english) {
    const char *text = q2l_text(english);
    if (text == english) return english;
    Spec a[SPEC_MAX], b[SPEC_MAX];
    int n = specs(english, a);
    if (n < 0 || specs(text, b) != n) return english;
    for (int i = 0; i < n; ++i)
        if (a[i].n != b[i].n || memcmp(a[i].s, b[i].s, a[i].n)) return english;
    return text;
}

static unsigned next_code(const char **text) {
    const unsigned char *p = (const unsigned char *)*text;
    unsigned c = *p++;
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (more) c &= 0x3fu >> more;
    while (more-- && (*p & 0xc0) == 0x80) c = c << 6 | (*p++ & 0x3fu);
    *text = (const char *)p;
    return c;
}

static unsigned index_of(int size) {
    unsigned i = 0;
    while (i + 1 < words.sizes && words.d[size_at(&words, i)] > size) ++i;
    return i;
}

/* A letter's record, its file in *from; '?' for one there's no picture of. */
static unsigned glyph(unsigned i, unsigned code, const Pack **from) {
    unsigned at = size_at(&words, i), low = 0, high = u16(&words, at + 4), first = u32(&words, at + 8);
    if (code >= 127)
        while (low < high) {
            unsigned middle = (low + high) / 2, rec = first + middle * GLYPH, here = u16(&words, rec);
            if (here == code) { *from = &words; return rec; }
            if (here < code) low = middle + 1;
            else high = middle;
        }
    *from = &ascii;
    return u32(&ascii, size_at(&ascii, i) + 8) + ((code < 32 || code > 126 ? '?' : code) - 32) * GLYPH;
}

static int width_at(const char *text, unsigned i) {
    int width = 0;
    const Pack *p;
    while (*text) {
        unsigned rec = glyph(i, next_code(&text), &p);
        width += p->d[rec + 6];
    }
    return width;
}

int q2l_width(const char *text, int size) { return q2l_on() ? width_at(text, index_of(size)) : 0; }

int q2l_fit(const char *text, int size, int width) {
    if (!q2l_on()) return size;
    unsigned i = index_of(size);
    while (i + 1 < words.sizes && width_at(text, i) > width) ++i;
    return words.d[size_at(&words, i)];
}

int q2l_draw(const char *text, int size, int slot, int x, int y, int right, q2l_put put, void *context) {
    if (!q2l_on()) return x;
    const unsigned i = index_of(size);
    const unsigned char *own = words.d + size_at(&words, i), *line = words.d + size_at(&words, index_of(slot));
    y += line[1] - line[2] / 2 - (own[1] - own[2] / 2);
    while (*text) {
        const Pack *p;
        unsigned rec = glyph(i, next_code(&text), &p);
        const unsigned char *g = p->d + rec, *pixels = p->d + u32(p, rec + 8);
        const unsigned w = g[2], h = g[3];
        if (x + g[6] > right) break;
        for (unsigned k = 0, row = 0; row < h; ++row)
            for (unsigned col = 0; col < w; ++col, ++k) {
                unsigned a = pixels[k / 2] >> (k % 2 * 4) & 15u;
                if (a) put(context, x + (signed char)g[4] + (int)col, y + (signed char)g[5] + (int)row, a * 17);
            }
        x += g[6];
    }
    return x;
}
