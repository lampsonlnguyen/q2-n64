/* SPDX-License-Identifier: GPL-2.0-or-later
 * Every compiled language loads as on the Q2, and a damaged file is refused or drawn without
 * reading outside it: cc -fsanitize=address,undefined tests/lang_check.c src/SysQ2/q2_lang.c && ./a.out lang */
#include "q2_lang.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static char data[] = "/tmp/q2-lang-XXXXXX";
static unsigned long ink;

static void put(void *context, int x, int y, unsigned alpha) {
    (void)context; (void)x; (void)y;
    CHECK(alpha >= 17 && alpha <= 255);
    ++ink;
}
static void file(const char *name, const void *bytes, size_t n) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s", data, name);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(bytes, 1, n, f) == n && !fclose(f));
}
static void config(const char *text) { file("config.ini", text, strlen(text)); }
static size_t slurp(const char *dir, const char *name, unsigned char **out) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    CHECK(f && !fseek(f, 0, SEEK_END));
    long n = ftell(f);
    CHECK(n > 0 && (*out = malloc((size_t)n)) && !fseek(f, 0, SEEK_SET));
    CHECK(fread(*out, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    return (size_t)n;
}
static void use(const char *text) {
    int size = q2l_fit(q2l_format(text), 16, 150);
    q2l_draw(q2l_text(text), size, 16, 0, 0, 375, put, NULL);
}

int main(int argc, char **argv) {
    CHECK(argc == 2 && mkdtemp(data));
    const char *lang = argv[1];
    char ini[64], name[64], line[1024], path[512];

    /* The languages, and an English text of each from vi.tsv. */
    file("q2-lang-vi.tsv", "#", 1);
    config("[SYSSET]\r\nLANG=de\r\n[Q2POD]\r\n LANG = vi \r\n");
    CHECK(q2l_init(data, lang) && q2l_on());
    CHECK(!strcmp(q2l_text("no such text"), "no such text"));
    static char texts[512][256];
    int count = 0;
    snprintf(path, sizeof path, "%s/vi.tsv", lang);
    FILE *f = fopen(path, "r");
    CHECK(f && fgets(line, sizeof line, f));
    while (count < 512 && fgets(line, sizeof line, f)) {   /* by hand: scanf skips a text's leading spaces */
        char *english = strchr(line, '\t'), *end = english ? strchr(++english, '\t') : NULL;
        if (!end || (size_t)(end - english) >= sizeof *texts) continue;
        *end = 0;
        strcpy(texts[count++], english);
    }
    fclose(f);
    CHECK(count);

    DIR *dir = opendir(lang);
    CHECK(dir);
    int languages = 0;
    for (struct dirent *e; (e = readdir(dir));) {
        char *dot = strstr(e->d_name, ".tsv");
        if (!dot || dot - e->d_name > 11) continue;
        snprintf(name, sizeof name, "q2-lang-%.*s.tsv", (int)(dot - e->d_name), e->d_name);
        file(name, "#", 1);
        snprintf(ini, sizeof ini, "[Q2POD]\nLANG=%.*s\n", (int)(dot - e->d_name), e->d_name);
        config(ini);
        CHECK(q2l_init(data, lang));
        for (int i = 0; i < count; ++i) {
            const char *t = q2l_text(texts[i]);
            CHECK(t != texts[i] && *t);
            /* A line with other conversions would come back English here. */
            CHECK(!strchr(texts[i], '%') || q2l_format(texts[i]) == t);
            ink = 0;
            CHECK(q2l_width(t, 24) > 0);
            q2l_draw(t, 24, 24, 0, 0, 100000, put, NULL);
            CHECK(ink);
        }
        ++languages;
        snprintf(path, sizeof path, "%s/%s", data, name);
        CHECK(!unlink(path));
        CHECK(!q2l_init(data, lang) && !q2l_on());   /* the firmware's copy is gone: English */
    }
    closedir(dir);
    CHECK(languages > 1);

    /* English: no key, an empty key, a code that isn't one, a language there's no file for. */
    file("q2-lang-xx.tsv", "#", 1);
    static const char *const english[] = {"", "[Q2POD]\nLANG=\n", "[Q2POD]\nLANG=../vi\n", "[SYSSET]\nLANG=xx\n",
                                          "[Q2POD]\nLANG=xx\n", "[Q2POD]\nLANGUAGE=vi\n"};
    for (unsigned i = 0; i < sizeof english / sizeof *english; ++i) {
        config(english[i]);
        CHECK(!q2l_init(data, lang));
        CHECK(q2l_text(texts[0]) == texts[0] && q2l_format(texts[0]) == texts[0]);
    }

    /* Damage: a Thai file with bytes changed or its end missing. */
    unsigned char *good, *letters, *bad;
    size_t n = slurp(lang, "th.q2l", &good), m = slurp(lang, "ascii.q2l", &letters);
    CHECK((bad = malloc(n)));
    file("ascii.q2l", letters, m);
    config("[Q2POD]\nLANG=xx\n");
    srand(1);
    for (int round = 0; round < 1500; ++round) {
        memcpy(bad, good, n);
        for (int k = 0; k < 4; ++k) bad[(size_t)rand() % (round % 2 ? 2500 : n)] = (unsigned char)rand();
        file("xx.q2l", bad, round % 3 ? n : (size_t)rand() % n + 1);
        q2l_init(data, data);
        for (int i = 0; i < count; ++i) use(texts[i]);
    }
    /* A file that asks printf for other arguments is never used as a format. */
    for (int i = 0; i < count; ++i) {
        if (!strstr(texts[i], "%d")) continue;
        memcpy(bad, good, n);
        for (size_t at = 0; at + 1 < n; ++at)
            if (bad[at] == '%' && bad[at + 1] == 'd' && at > 8 && memcmp(bad + at, "%d%%", 4)) bad[at + 1] = 'n';
        for (size_t at = 0; at + 1 < n; ++at)   /* the English side as it was, so the text is found */
            if (good[at] == '%' && good[at + 1] == 'd') {
                size_t start = at;
                while (start && good[start - 1]) --start;
                for (int k = 0; k < count; ++k)
                    if (!strcmp((char *)good + start, texts[k])) memcpy(bad + start, good + start, strlen(texts[k]));
            }
        file("xx.q2l", bad, n);
        if (q2l_init(data, data)) CHECK(q2l_format(texts[i]) == texts[i]);
        break;
    }
    static const char *const left[] = {"config.ini", "q2-lang-xx.tsv", "ascii.q2l", "xx.q2l"};
    for (unsigned i = 0; i < 4; ++i) snprintf(path, sizeof path, "%s/%s", data, left[i]), unlink(path);
    rmdir(data);
    free(good), free(letters), free(bad);
    q2l_init("/nonexistent", lang);
    printf("lang_check: %d languages, %d texts\n", languages, count);
    return 0;
}
