/*
 * json.c - NotZilla 98 (see json.h)
 */
#include "json.h"
#include <string.h>

#define JS_MAX_DEPTH 128

const char *js_ws(const char *p, const char *e)
{
    while (p && p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *skip_string(const char *p, const char *e)
{
    /* p at opening quote */
    for (p++; p < e; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '"') return p + 1;
    }
    return NULL;
}

const char *js_skip(const char *p, const char *e)
{
    int depth = 0;
    p = js_ws(p, e);
    if (!p || p >= e) return NULL;
    if (*p == '"') return skip_string(p, e);
    if (*p != '{' && *p != '[') {                       /* number / true / false / null */
        while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
        return p;
    }
    for (; p < e; p++) {
        if (*p == '"') { p = skip_string(p, e); if (!p) return NULL; p--; continue; }
        if (*p == '{' || *p == '[') { if (++depth > JS_MAX_DEPTH) return NULL; }
        else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
    }
    return NULL;
}

const char *js_get(const char *obj, const char *e, const char *key)
{
    size_t kl = strlen(key);
    const char *p = js_ws(obj, e);
    if (!p || p >= e || *p != '{') return NULL;
    p++;
    for (;;) {
        const char *ks, *ke;
        p = js_ws(p, e);
        if (!p || p >= e || *p == '}') return NULL;
        if (*p != '"') return NULL;
        ks = p + 1;
        ke = skip_string(p, e);
        if (!ke) return NULL;
        p = js_ws(ke, e);
        if (!p || p >= e || *p != ':') return NULL;
        p = js_ws(p + 1, e);
        if ((size_t)(ke - 1 - ks) == kl && !memcmp(ks, key, kl)) return p;
        p = js_skip(p, e);
        p = js_ws(p, e);
        if (!p || p >= e) return NULL;
        if (*p == ',') p++;
        else if (*p == '}') return NULL;
        else return NULL;
    }
}

const char *js_at(const char *arr, const char *e, int i)
{
    const char *p = js_ws(arr, e);
    if (!p || p >= e || *p != '[') return NULL;
    p = js_ws(p + 1, e);
    if (!p || p >= e || *p == ']') return NULL;
    while (i-- > 0) {
        p = js_ws(js_skip(p, e), e);
        if (!p || p >= e || *p != ',') return NULL;
        p = js_ws(p + 1, e);
    }
    return p;
}

const char *js_find(const char *p, const char *e, const char *key)
{
    size_t kl = strlen(key);
    while (p && p + kl + 3 <= e) {
        const char *q = (const char *)memchr(p, '"', (size_t)(e - p));
        if (!q || q + kl + 2 > e) return NULL;
        if (!memcmp(q + 1, key, kl) && q[kl + 1] == '"') {
            const char *v = js_ws(q + kl + 2, e);
            if (v && v < e && *v == ':') return js_ws(v + 1, e);
        }
        p = q + 1;
    }
    return NULL;
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int put_utf8(char *o, size_t cap, size_t n, unsigned long cp)
{
    char b[4]; int k, l;
    if (cp < 0x80) { b[0] = (char)cp; l = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); l = 2; }
    else if (cp < 0x10000) { b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); l = 3; }
    else { b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); l = 4; }
    if (n + (size_t)l >= cap) return 0;
    for (k = 0; k < l; k++) o[n + k] = b[k];
    return l;
}

int js_str(const char *p, const char *e, char *out, size_t cap)
{
    size_t n = 0;
    p = js_ws(p, e);
    if (!p || p >= e || *p != '"' || cap == 0) return -1;
    for (p++; p < e && *p != '"'; p++) {
        unsigned long cp;
        if (*p != '\\') {
            if (n + 1 < cap) out[n++] = *p;
            continue;
        }
        if (++p >= e) break;
        switch (*p) {
        case 'n': cp = '\n'; break;
        case 't': cp = ' '; break;
        case 'r': cp = 0; break;
        case 'b': case 'f': cp = 0; break;
        case 'u': {
            int i, v; cp = 0;
            if (p + 4 >= e) return -1;
            for (i = 1; i <= 4; i++) { if ((v = hexv(p[i])) < 0) return -1; cp = cp * 16 + (unsigned long)v; }
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 < e && p[1] == '\\' && p[2] == 'u') {
                unsigned long lo = 0;
                for (i = 3; i <= 6; i++) { if ((v = hexv(p[i])) < 0) { lo = 0; break; } lo = lo * 16 + (unsigned long)v; }
                if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
            }
            if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
            break;
        }
        default: cp = (unsigned char)*p; break;          /* \" \\ \/ */
        }
        if (cp) n += (size_t)put_utf8(out, cap, n, cp);
    }
    out[n] = 0;
    return (int)n;
}

int js_text(const char *p, const char *e, char *out, size_t cap)
{
    const char *v, *runs;
    int i;
    size_t n = 0;
    if (!p || cap == 0) return -1;
    p = js_ws(p, e);
    if (!p || p >= e) return -1;
    if (*p == '"') return js_str(p, e, out, cap);
    if (*p != '{') return -1;
    if ((v = js_get(p, e, "simpleText")) != NULL) return js_str(v, e, out, cap);
    if ((v = js_get(p, e, "content")) != NULL) return js_str(v, e, out, cap);
    if ((runs = js_get(p, e, "runs")) == NULL) return -1;
    out[0] = 0;
    for (i = 0; i < 64 && (v = js_at(runs, e, i)) != NULL; i++) {
        const char *t = js_get(v, e, "text");
        int k;
        if (!t) continue;
        k = js_str(t, e, out + n, cap - n);
        if (k > 0) n += (size_t)k;
    }
    return (int)n;
}

int js_scalar(const char *p, const char *e, char *out, size_t cap)
{
    const char *q;
    size_t n;
    p = js_ws(p, e);
    if (!p || p >= e || cap == 0) return -1;
    if (*p == '"') return js_str(p, e, out, cap);
    q = js_skip(p, e);
    if (!q || *p == '{' || *p == '[') return -1;
    n = (size_t)(q - p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n); out[n] = 0;
    return (int)n;
}

const char *js_path(const char *obj, const char *e, const char *path)
{
    char key[64];
    while (obj && *path) {
        size_t k = 0;
        while (*path && *path != '.' && k + 1 < sizeof key) key[k++] = *path++;
        key[k] = 0;
        if (*path == '.') path++;
        obj = js_get(obj, e, key);
    }
    return obj;
}
