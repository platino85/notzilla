/*
 * lang.c - NotZilla 98: translation lookup (hash of the Italian text)
 */
#include "lang.h"
#include <string.h>
#include <stddef.h>

#include "lang_table.h"

#define NTAB  ((int)(sizeof lang_table / sizeof lang_table[0]))
#define HSIZE 1024                       /* power of two, > 2 * NTAB */

static int   cur;
static short slot[HSIZE];                /* index + 1, 0 = empty */
static int   built;

static unsigned fnv(const char *s)
{
    unsigned h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static void build(void)
{
    int i;
    for (i = 0; i < NTAB; i++) {
        unsigned h = fnv(lang_table[i].it) & (HSIZE - 1);
        while (slot[h]) h = (h + 1) & (HSIZE - 1);
        slot[h] = (short)(i + 1);
    }
    built = 1;
}

void lang_set(int l) { cur = (l >= 0 && l < LANG_COUNT) ? l : LANG_IT; }
int  lang_get(void) { return cur; }

const char *lang_code(int l)
{
    static const char *const c[LANG_COUNT] = { "it", "en", "de", "es" };
    return c[(l >= 0 && l < LANG_COUNT) ? l : 0];
}

int lang_from_code(const char *s)
{
    int i;
    if (!s) return -1;
    for (i = 0; i < LANG_COUNT; i++)
        if ((s[0] | 32) == lang_code(i)[0] && (s[1] | 32) == lang_code(i)[1]) return i;
    return -1;
}

const char *T(const char *it)
{
    unsigned h;
    if (!it || cur == LANG_IT) return it;
    if (!built) build();
    h = fnv(it) & (HSIZE - 1);
    while (slot[h]) {
        const lang_entry *e = &lang_table[slot[h] - 1];
        if (!strcmp(e->it, it)) return e->t[cur - 1] ? e->t[cur - 1] : it;
        h = (h + 1) & (HSIZE - 1);
    }
    return it;
}

/* Windows-1252 -> UTF-8 (0x80-0x9F through the CP1252 table) */
const char *TH(const char *it)
{
    static const unsigned short hi[32] = {
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };
    static char buf[8][1024];
    static int k;
    const unsigned char *s = (const unsigned char *)T(it);
    char *o;
    size_t n = 0;
    if (!s) return it;
    {   /* pure ASCII: no copy */
        const unsigned char *q = s;
        while (*q && *q < 0x80) q++;
        if (!*q) return (const char *)s;
    }
    o = buf[k = (k + 1) & 7];
    for (; *s && n + 4 < sizeof buf[0]; s++) {
        unsigned cp = *s >= 0x80 && *s < 0xA0 ? hi[*s - 0x80] : *s;
        if (cp < 0x80) o[n++] = (char)cp;
        else if (cp < 0x800) { o[n++] = (char)(0xC0 | (cp >> 6)); o[n++] = (char)(0x80 | (cp & 0x3F)); }
        else { o[n++] = (char)(0xE0 | (cp >> 12)); o[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[n++] = (char)(0x80 | (cp & 0x3F)); }
    }
    o[n] = 0;
    return o;
}
