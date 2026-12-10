/*
 * url.c - Win98 SafeBrowser
 */
#include "url.h"
#include "compat.h"
#include "stream_parser.h"   /* fnv1a32 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static void copy(char *dst, size_t cap, const char *src, size_t n)
{
    if (cap == 0) return;
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* length of "scheme:" prefix (excluding ':'), 0 if none */
static size_t scheme_len(const char *s)
{
    size_t i = 0;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return 0;
    while (s[i] && (((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z') || (s[i] >= '0' && s[i] <= '9') ||
                    s[i] == '+' || s[i] == '-' || s[i] == '.')) i++;
    return (s[i] == ':' && i > 1 && i < 16) ? i : 0;   /* i>1: "C:\x" is a drive */
}

int url_parse(const char *url, url_parts *u)
{
    size_t n = scheme_len(url), i;
    const char *p, *hs, *he;
    memset(u, 0, sizeof(*u));
    if (!n) return 0;
    for (i = 0; i < n; i++) u->scheme[i] = (char)lc(url[i]);
    p = url + n + 1;
    if (p[0] != '/' || p[1] != '/') {             /* about:xxx, mailto:..., data:... */
        copy(u->path, sizeof u->path, p, strlen(p));
        return 1;
    }
    hs = p + 2;
    he = hs;
    while (*he && *he != '/' && *he != '?' && *he != '#') he++;
    {   /* strip userinfo (never sent anywhere: avoids "user@host" phishing) */
        const char *at = hs, *last = NULL;
        for (; at < he; at++) if (*at == '@') last = at;
        if (last) hs = last + 1;
    }
    {
        const char *colon = NULL, *q;
        for (q = hs; q < he; q++) if (*q == ':') colon = q;
        if (colon) { u->port = atoi(colon + 1); copy(u->host, sizeof u->host, hs, (size_t)(colon - hs)); }
        else copy(u->host, sizeof u->host, hs, (size_t)(he - hs));
    }
    for (i = 0; u->host[i]; i++) u->host[i] = (char)lc(u->host[i]);
    if (*he == '/') copy(u->path, sizeof u->path, he, strlen(he));
    else { u->path[0] = '/'; copy(u->path + 1, sizeof u->path - 1, he, strlen(he)); }
    return 1;
}

/* address-bar search: FrogFind by default (made for old browsers) */
static char search_prefix[200] = "http://frogfind.com/?q=";

void url_set_search_prefix(const char *prefix)
{
    if (prefix && *prefix) snprintf(search_prefix, sizeof search_prefix, "%s", prefix);
}

static const unsigned short cp1252_80[32] = {
    0x20AC,0x81,0x201A,0x192,0x201E,0x2026,0x2020,0x2021,0x2C6,0x2030,0x160,0x2039,0x152,0x8D,0x17D,0x8F,
    0x90,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x2DC,0x2122,0x161,0x203A,0x153,0x9D,0x17E,0x178 };

void url_from_user(const char *typed, char *out, size_t cap)
{
    while (*typed == ' ' || *typed == '\t') typed++;
    if (((typed[0] | 32) >= 'a' && (typed[0] | 32) <= 'z') && typed[1] == ':' &&
        (typed[2] == '\\' || typed[2] == '/')) {           /* C:\dir\file.html */
        size_t i, o;
        copy(out, cap, "file:///", 8);
        for (i = 0, o = 8; typed[i] && o + 1 < cap; i++, o++)
            out[o] = typed[i] == '\\' ? '/' : typed[i];
        out[o] = 0;
        return;
    }
    if (!strncmp(typed, "localhost", 9) && (!typed[9] || typed[9] == ':' || typed[9] == '/'))
        snprintf(out, cap, "http://%s", typed);
    else if (scheme_len(typed)) { copy(out, cap, typed, strlen(typed)); }
    else if (strchr(typed, '.') && !strchr(typed, ' ') && typed[strlen(typed) - 1] != '.')
        snprintf(out, cap, "https://%s", typed);
    else {                                                   /* search words, UTF-8 encoded */
        size_t i, o = (size_t)snprintf(out, cap, "%s", search_prefix);
        size_t n = strlen(typed);
        while (n && (typed[n - 1] == ' ' || typed[n - 1] == '\t')) n--;
        if (o >= cap) o = cap - 1;
        for (i = 0; i < n && o + 10 < cap; i++) {
            unsigned c = (unsigned char)typed[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_')
                out[o++] = (char)c;
            else if (c == ' ') out[o++] = '+';
            else if (c < 0x80) o += (size_t)sprintf(out + o, "%%%02X", c);
            else {
                if (c < 0xA0) c = cp1252_80[c - 0x80];
                if (c < 0x800) o += (size_t)sprintf(out + o, "%%%02X%%%02X", 0xC0 | (c >> 6), 0x80 | (c & 63));
                else o += (size_t)sprintf(out + o, "%%%02X%%%02X%%%02X", 0xE0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
            }
        }
        out[o] = 0;
        return;
    }
    {   /* ensure a path */
        url_parts u;
        if (url_parse(out, &u) && u.host[0] && !strstr(out + strlen(u.scheme) + 3, "/") &&
            strlen(out) + 1 < cap) strcat(out, "/");
    }
}

/* remove "." and ".." segments in place (path starts with '/') */
static void normalize_path(char *path)
{
    char *q = strpbrk(path, "?#"), tail[URL_MAX];
    char *out = path, *seg = path;
    if (q) { copy(tail, sizeof tail, q, strlen(q)); *q = 0; } else tail[0] = 0;
    while (*seg) {
        char *end;
        while (*seg == '/') seg++;
        end = strchr(seg, '/');
        { size_t n = end ? (size_t)(end - seg) : strlen(seg);
          if (n == 1 && seg[0] == '.') { if (!end) { *out++ = '/'; } }
          else if (n == 2 && seg[0] == '.' && seg[1] == '.') {
              while (out > path && *--out != '/') ;
              if (!end) *out++ = '/';
          } else if (n || !end) {
              *out++ = '/';
              memmove(out, seg, n); out += n;
          }
          if (!end) break;
          seg = end; }
    }
    if (out == path) *out++ = '/';
    *out = 0;
    strcat(path, tail);
}

int url_resolve(const char *base, const char *href, char *out, size_t cap)
{
    url_parts b;
    char tmp[URL_MAX * 2];
    while (*href == ' ' || *href == '\t' || *href == '\n' || *href == '\r') href++;
    if (scheme_len(href)) { copy(out, cap, href, strlen(href)); return 1; }
    if (!url_parse(base, &b)) { copy(out, cap, href, strlen(href)); return 0; }
    if (href[0] == '/' && href[1] == '/') { snprintf(out, cap, "%s:%s", b.scheme, href); return 1; }
    if (!b.host[0] && strcmp(b.scheme, "file")) { copy(out, cap, href, strlen(href)); return 0; }

    if (href[0] == '/') {
        copy(tmp, sizeof tmp, href, strlen(href));
    } else if (href[0] == '#' || href[0] == '?' || href[0] == 0) {
        char *cut;
        copy(tmp, sizeof tmp, b.path, strlen(b.path));
        cut = strpbrk(tmp, href[0] == '?' ? "?#" : "#");
        if (cut) *cut = 0;
        strncat(tmp, href, sizeof tmp - strlen(tmp) - 1);
    } else {
        char *slash, *q;
        copy(tmp, sizeof tmp, b.path, strlen(b.path));
        q = strpbrk(tmp, "?#"); if (q) *q = 0;
        slash = strrchr(tmp, '/');
        if (slash) slash[1] = 0; else strcpy(tmp, "/");
        strncat(tmp, href, sizeof tmp - strlen(tmp) - 1);
    }
    normalize_path(tmp);
    if (b.port) snprintf(out, cap, "%s://%s:%d%s", b.scheme, b.host, b.port, tmp);
    else        snprintf(out, cap, "%s://%s%s", b.scheme, b.host, tmp);
    return 1;
}

int url_to_local_path(const char *url, char *out, size_t cap)
{
    size_t i, o = 0;
    const char *p;
    if (strncmp(url, "file:", 5) != 0 && strncmp(url, "FILE:", 5) != 0) return 0;
    p = url + 5;
    while (*p == '/') p++;
    for (i = 0; p[i] && p[i] != '?' && p[i] != '#' && o + 1 < cap; i++) {
        if (p[i] == '%' && p[i + 1] && p[i + 2]) {
            char hx[3] = { p[i + 1], p[i + 2], 0 };
            out[o++] = (char)strtol(hx, NULL, 16); i += 2;
        } else out[o++] = p[i] == '/' ? '\\' : p[i];
    }
    out[o] = 0;
    return 1;
}

uint32_t url_host_hash(const char *url)
{
    url_parts u;
    const char *h;
    if (!url_parse(url, &u)) return 0;
    h = u.host;
    if (!strncmp(h, "www.", 4)) h += 4;
    return fnv1a32_str(h);
}

void url_strip_tracking(char *url)
{
    char *q = strchr(url, '?'), *src, *dst, *hash;
    char frag[URL_MAX];
    if (!q) return;
    hash = strchr(q, '#');
    if (hash) { copy(frag, sizeof frag, hash, strlen(hash)); *hash = 0; } else frag[0] = 0;
    src = dst = q + 1;
    while (*src) {
        char *amp = strchr(src, '&');
        size_t n = amp ? (size_t)(amp - src) : strlen(src);
        int drop = !strncmp(src, "utm_", 4) || !strncmp(src, "fbclid=", 7) ||
                   !strncmp(src, "gclid=", 6) || !strncmp(src, "mc_eid=", 7) || !strncmp(src, "igshid=", 7);
        if (!drop) {
            if (dst != q + 1) *dst++ = '&';
            memmove(dst, src, n); dst += n;
        }
        src += n; if (*src == '&') src++;
    }
    *dst = 0;
    if (dst == q + 1) *q = 0;
    strcat(url, frag);
}

/* Search-engine click redirects: duckduckgo.com/l/?uddg=<target>,
 * google.xx/url?q=<target> (or url=). Replaces url with the decoded target
 * when it is an absolute http(s) URL; returns 1 if it did. */
int url_unwrap_redirect(char *url, size_t cap)
{
    url_parts u;
    const char *name = NULL, *p;
    char out[URL_MAX];
    size_t k = 0;
    if (!url_parse(url, &u)) return 0;
    {
        size_t h = strlen(u.host);
        int ddg = (h >= 14 && !strcmp(u.host + h - 14, "duckduckgo.com"));
        int ggl = !strncmp(u.host, "www.google.", 11) || !strncmp(u.host, "google.", 7);
        if (ddg && !strncmp(u.path, "/l/", 3)) name = "uddg=";
        else if (ggl && !strncmp(u.path, "/url?", 5)) name = "q=";
        else return 0;
    }
    p = strchr(u.path, '?');
    while (p) {
        p++;
        if (!strncmp(p, name, strlen(name)) || (name[0] == 'q' && !strncmp(p, "url=", 4))) break;
        p = strchr(p, '&');
    }
    if (!p) return 0;
    p = strchr(p, '=') + 1;
    for (; *p && *p != '&' && k + 1 < sizeof out; p++) {
        int hi, lo;
        if (*p == '%' && p[1] && p[2]) {
            hi = p[1] <= '9' ? p[1] - '0' : (p[1] | 32) - 'a' + 10;
            lo = p[2] <= '9' ? p[2] - '0' : (p[2] | 32) - 'a' + 10;
            if (hi >= 0 && hi < 16 && lo >= 0 && lo < 16) { out[k++] = (char)(hi * 16 + lo); p += 2; continue; }
        }
        out[k++] = (*p == '+') ? ' ' : *p;
    }
    out[k] = 0;
    if (strncmp(out, "http://", 7) && strncmp(out, "https://", 8)) return 0;
    if (strchr(out, ' ') || strchr(out, '\r') || strchr(out, '\n')) return 0;
    copy(url, cap, out, k);
    return 1;
}
