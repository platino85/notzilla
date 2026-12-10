/*
 * extractors.c - NotZilla 98: YouTube, Reddit and RSS/Atom translators
 */
#include "extractors.h"
#include "json.h"
#include "url.h"
#include "compat.h"
#include "lang.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define OUT_MAX   (1536u * 1024u)   /* produced HTML cap */
#define MAX_ITEMS 60

/* ------------------------------------------------------------------ */
/* Classification                                                      */
/* ------------------------------------------------------------------ */
#define YT_MAX_INST 24
static char yt_inst[YT_MAX_INST][128];   /* Invidious / Piped instances, best first */
static int  yt_ninst;
static int  yt_cur;                    /* instance of the last request built */
static int  yt_direct = 1;             /* YouTube pages fetched directly (default) */

static int  pt_kind(const char *url, char *host, size_t hcap, char *arg, size_t acap);
static int  pt_request_url(const char *url, char *out, size_t cap);
static int  ia_kind(const char *url, char *arg, size_t acap);
static int  ia_request_url(const char *url, char *out, size_t cap);

static int host_is(const char *host, const char *dom)
{
    size_t h = strlen(host), d = strlen(dom);
    if (h == d) return !strcmp(host, dom);
    return h > d && host[h - d - 1] == '.' && !strcmp(host + h - d, dom);
}

int extractor_for_url(const char *url)
{
    url_parts u;
    if (!url_parse(url, &u)) return EX_GENERIC;
    if (host_is(u.host, "youtube.com") || host_is(u.host, "youtu.be")) return yt_direct || !yt_ninst ? EX_YOUTUBE : EX_YTAPI;
    if (host_is(u.host, "reddit.com") && strcmp(u.host, "old.reddit.com")) return EX_REDDIT;
    if (host_is(u.host, "duckduckgo.com")) return EX_DDG;
    {
        char h[256], a[600];
        if (ia_kind(url, a, sizeof a)) return EX_ARCHIVE;
        if (pt_kind(url, h, sizeof h, a, sizeof a)) return EX_PEERTUBE;
    }
    if (strstr(u.path, "/rss") || strstr(u.path, "/feed") || strstr(u.path, ".xml") ||
        strstr(u.path, ".rss") || strstr(u.path, "atom")) return EX_FEED;
    return EX_GENERIC;
}

const char *extractor_name(int ex)
{
    switch (ex) {
    case EX_YOUTUBE: return "YouTube diretto (meta og:, feed RSS, miniatura + QR)";
    case EX_YTAPI:   return "YouTube via Invidious/Piped (JSON)";
    case EX_REDDIT:  return "Reddit (.json, commenti in testo)";
    case EX_FEED:    return "Feed RSS/Atom";
    case EX_DDG:     return "DuckDuckGo HTML";
    case EX_PEERTUBE: return "PeerTube (API JSON, Sepia Search)";
    case EX_ARCHIVE: return "archive.org (metadati JSON)";
    default:         return "Generico (parser a flusso)";
    }
}

static void yt_direct_url(const char *url, char *out, size_t cap);

/* it.wikipedia.org -> it.m.wikipedia.org (official mobile version: light, no JS needed) */
static int wiki_mobile(const char *host, char *out, size_t cap, const char *path)
{
    static const char *const doms[] = { "wikipedia.org", "wiktionary.org", "wikiquote.org", "wikibooks.org",
                                        "wikisource.org", "wikivoyage.org", "wikinews.org", NULL };
    const char *dot = strchr(host, '.');
    int i;
    if (!dot) return 0;
    for (i = 0; doms[i]; i++)
        if (!strcmp(dot + 1, doms[i]) && strncmp(host, "www.", 4) && (size_t)(dot - host) <= 12) {
            snprintf(out, cap, "https://%.*s.m.%s%s", (int)(dot - host), host, doms[i], path[0] ? path : "/");
            return 1;
        }
    return 0;
}

void ex_request_url(int kind, const char *url, char *out, size_t cap)
{
    url_parts u;
    snprintf(out, cap, "%s", url);
    if (kind == EX_YTAPI && ex_yt_api_url(url, 0, out, cap)) return;
    if (kind == EX_YOUTUBE) { yt_direct_url(url, out, cap); return; }
    if (kind == EX_PEERTUBE && pt_request_url(url, out, cap)) return;
    if (kind == EX_ARCHIVE && ia_request_url(url, out, cap)) return;
    if (url_parse(url, &u) && wiki_mobile(u.host, out, cap, u.path)) return;
    /* Wayback Machine: the archived page without the toolbar frame (links stay inside the archive) */
    if (url_parse(url, &u) && !strcmp(u.host, "web.archive.org") && !strncmp(u.path, "/web/", 5)) {
        const char *ts = u.path + 5;
        size_t k = strspn(ts, "0123456789");
        if (k >= 4 && ts[k] == '/')
            snprintf(out, cap, "https://web.archive.org/web/%.*sif_%s", (int)k, ts, ts + k);
        return;
    }
    if (kind == EX_REDDIT && url_parse(url, &u)) {
        char path[2048], *q;
        const char *qs = strchr(u.path, '?');
        size_t n;
        snprintf(path, sizeof path, "%s", u.path);
        q = strpbrk(path, "?#");
        if (q) *q = 0;
        n = strlen(path);
        while (n > 1 && path[n - 1] == '/') path[--n] = 0;
        if (n < 5 || strcmp(path + n - 5, ".json"))
            snprintf(out, cap, "https://www.reddit.com%s.json?raw_json=1%s%s", strcmp(path, "/") ? path : "",
                     qs ? "&" : "", qs ? qs + 1 : "");
    }
}

#define UA_MOBILE_  "User-Agent: Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) " \
                    "Chrome/124.0.0.0 Mobile Safari/537.36\r\n"
#define UA_DESKTOP_ "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) " \
                    "Chrome/124.0.0.0 Safari/537.36\r\n"
/* login cookies for youtube.com (yt_login.c), NULL = anonymous */
static const char *yt_cookie;
void ex_set_yt_cookie(const char *c) { yt_cookie = c && *c ? c : NULL; }

const char *ex_extra_headers(int kind, const char *url)
{
    /* YouTube: a normal browser (mobile for videos: lighter page), and
     * skip the EU cookie-consent interstitial (consent.youtube.com) */
    if (kind == EX_YOUTUBE) {
        url_parts u;
        int mobile = url && url_parse(url, &u) && !strcmp(u.host, "m.youtube.com");
        static char h[7000];
        if (!yt_cookie)
            return mobile ? UA_MOBILE_ "Cookie: SOCS=CAI; CONSENT=YES+1\r\n" : UA_DESKTOP_ "Cookie: SOCS=CAI; CONSENT=YES+1\r\n";
        snprintf(h, sizeof h, "%sCookie: SOCS=CAI; %s\r\n", mobile ? UA_MOBILE_ : UA_DESKTOP_, yt_cookie);
        return h;
    }
    return NULL;
}

int ex_fallback_url(int kind, const char *url, char *out, size_t cap)
{
    url_parts u;
    if (kind == EX_YTAPI) return ex_yt_api_url(url, yt_cur + 1, out, cap);
    if (kind != EX_REDDIT || !url_parse(url, &u)) return 0;
    snprintf(out, cap, "https://old.reddit.com%s", u.path);
    return 1;
}

static int ci_has(const char *h, const char *n)
{
    size_t i, k = strlen(n);
    if (!h) return 0;
    for (; *h; h++) {
        for (i = 0; i < k; i++) {
            char c = h[i];
            if (c >= 'A' && c <= 'Z') c += 32;
            if (c != n[i]) break;
        }
        if (i == k) return 1;
    }
    return 0;
}

int ex_buffers(int kind, const char *ct)
{
    if (ci_has(ct, "rss") || ci_has(ct, "atom") || (ci_has(ct, "xml") && !ci_has(ct, "xhtml"))) return 1;
    if (kind == EX_REDDIT && ci_has(ct, "json")) return 1;
    if (kind == EX_YTAPI || kind == EX_YOUTUBE || kind == EX_PEERTUBE || kind == EX_ARCHIVE) return 1;
    if (kind == EX_FEED && !ci_has(ct, "html")) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Capture                                                             */
/* ------------------------------------------------------------------ */
static void cap_add(ex_state *x, const char *d, size_t n)
{
    if (x->overflow) return;
    if (x->n + n + 1 > x->cap) {
        size_t nc = x->cap ? x->cap * 2 : 65536;
        char *nb;
        while (nc < x->n + n + 1) nc *= 2;
        if (nc > EX_MAX_BUFFER) nc = EX_MAX_BUFFER;
        if (x->n + n + 1 > nc) { x->overflow = 1; n = nc - x->n - 1; }
        nb = (char *)realloc(x->buf, nc);
        if (!nb) { x->overflow = 1; return; }
        x->buf = nb; x->cap = nc;
    }
    memcpy(x->buf + x->n, d, n);
    x->n += n;
    x->buf[x->n] = 0;
}

void ex_begin(ex_state *x, int kind, const char *url)
{
    char *b = x->buf;
    free(b);
    memset(x, 0, sizeof *x);
    x->kind = kind;
    x->utf8 = 1;
    snprintf(x->url, sizeof x->url, "%s", url);
}

void ex_free(ex_state *x)
{
    free(x->buf);
    x->buf = NULL; x->n = x->cap = 0;
}

void ex_feed(ex_state *x, const char *data, size_t n) { cap_add(x, data, n); }

void ex_script_sink(void *xv, const char *d, size_t n)
{
    ex_state *x = (ex_state *)xv;
    if (!d) {                                              /* a new script starts */
        if (x->yt_capturing) { x->yt_capturing = 0; x->yt_done = 1; }
        x->yt_headn = 0;
        return;
    }
    if (x->yt_done) return;
    if (x->yt_capturing) { cap_add(x, d, n); return; }
    /* look for the marker in the first bytes of each script */
    if (x->yt_headn < sizeof x->yt_head - 1) {
        size_t k = n;
        if (k > sizeof x->yt_head - 1 - x->yt_headn) k = sizeof x->yt_head - 1 - x->yt_headn;
        memcpy(x->yt_head + x->yt_headn, d, k);
        x->yt_headn += k;
        x->yt_head[x->yt_headn] = 0;
        if (strstr(x->yt_head, "ytInitialData")) {
            x->yt_capturing = 1;
            cap_add(x, x->yt_head, x->yt_headn);
            if (n > k) cap_add(x, d + k, n - k);
        }
    }
}

/* ------------------------------------------------------------------ */
/* HTML output buffer                                                  */
/* ------------------------------------------------------------------ */
typedef struct { char *s; size_t n, cap; int full; } sbuf;

static void sb_add_n(sbuf *b, const char *s, size_t n)
{
    if (b->full) return;
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 16384;
        char *ns;
        while (nc < b->n + n + 1) nc *= 2;
        if (nc > OUT_MAX) { b->full = 1; return; }
        ns = (char *)realloc(b->s, nc);
        if (!ns) { b->full = 1; return; }
        b->s = ns; b->cap = nc;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void sb_add(sbuf *b, const char *s) { sb_add_n(b, s, strlen(s)); }
/* open + translated text (UTF-8) + close */
static void sb_tr(sbuf *b, const char *open, const char *it, const char *close)
{
    sb_add(b, open); sb_add(b, TH(it)); sb_add(b, close);
}

/* escaped text; nl = 1: newlines become <br> */
static void sb_esc(sbuf *b, const char *s, int nl)
{
    for (; *s; s++) {
        switch (*s) {
        case '<': sb_add_n(b, "&lt;", 4); break;
        case '>': sb_add_n(b, "&gt;", 4); break;
        case '&': sb_add_n(b, "&amp;", 5); break;
        case '"': sb_add_n(b, "&quot;", 6); break;
        case '\n': if (nl) sb_add_n(b, "<br>", 4); else sb_add_n(b, " ", 1); break;
        default: sb_add_n(b, s, 1);
        }
    }
}

static void sb_printf(sbuf *b, const char *fmt, const char *a)
{
    char tmp[512];
    snprintf(tmp, sizeof tmp, fmt, a);
    sb_add(b, tmp);
}

/* <a href="url">text</a> with both parts escaped */
static void sb_link(sbuf *b, const char *url, const char *text)
{
    sb_add(b, "<a href=\""); sb_esc(b, url, 0); sb_add(b, "\">");
    sb_esc(b, *text ? text : url, 0); sb_add(b, "</a>");
}

static void utf8_truncate(char *s, size_t max)
{
    size_t n = strlen(s);
    if (n <= max) return;
    while (max > 0 && ((unsigned char)s[max] & 0xC0) == 0x80) max--;   /* don't cut a character */
    s[max] = 0;
    strcat(s, "...");
}

/* ------------------------------------------------------------------ */
/* YouTube                                                             */
/* ------------------------------------------------------------------ */
typedef struct { char id[16]; } yt_id;

static int seen_id(yt_id *ids, int *n, const char *id)
{
    int i;
    for (i = 0; i < *n; i++) if (!strcmp(ids[i].id, id)) return 1;
    if (*n < MAX_ITEMS * 2) snprintf(ids[(*n)++].id, sizeof ids[0].id, "%s", id);
    return 0;
}

static int valid_id(const char *id)
{
    size_t i, n = strlen(id);
    if (n < 6 || n > 15) return 0;
    for (i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
    }
    return 1;
}

static void url_param(const char *url, const char *name, char *out, size_t cap)
{
    const char *q = strchr(url, '?');
    size_t nl = strlen(name);
    out[0] = 0;
    while (q) {
        q++;
        if (!strncmp(q, name, nl) && q[nl] == '=') {
            size_t k = strcspn(q + nl + 1, "&#");
            if (k >= cap) k = cap - 1;
            memcpy(out, q + nl + 1, k); out[k] = 0;
            return;
        }
        q = strchr(q, '&');
    }
}

/* one list entry; returns 1 if added */
static int yt_item(sbuf *b, yt_id *ids, int *nids, const char *id, const char *title,
                   const char *by, const char *meta)
{
    char url[96];
    if (!valid_id(id) || !*title || seen_id(ids, nids, id)) return 0;
    snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", id);
    sb_add(b, "<li>");
    sb_link(b, url, title);
    if (*by || *meta) {
        sb_add(b, "<br>");
        if (*by) { sb_esc(b, by, 0); if (*meta) sb_add(b, " &middot; "); }
        sb_esc(b, meta, 0);
    }
    sb_add(b, "</li>");
    return 1;
}

static int yt_lists(sbuf *b, const char *s, const char *e, yt_id *ids, int *nids)
{
    const char *p;
    char id[64], title[600], by[200], m1[100], m2[100], m3[100], meta[400];
    int count = 0;

    /* classic renderers: search results (videoRenderer) and related (compactVideoRenderer) */
    static const char *const keys[] = { "videoRenderer", "compactVideoRenderer", "gridVideoRenderer", "videoWithContextRenderer", NULL };
    int k;
    for (k = 0; keys[k]; k++) {
        for (p = s; count < MAX_ITEMS && (p = js_find(p, e, keys[k])) != NULL; p++) {
            const char *v;
            id[0] = title[0] = by[0] = m1[0] = m2[0] = m3[0] = 0;
            if ((v = js_get(p, e, "videoId")) == NULL || js_str(v, e, id, sizeof id) < 0) continue;
            if (js_text(js_get(p, e, "title"), e, title, sizeof title) < 0) js_text(js_get(p, e, "headline"), e, title, sizeof title);
            if (js_text(js_get(p, e, "ownerText"), e, by, sizeof by) < 0)
                if (js_text(js_get(p, e, "longBylineText"), e, by, sizeof by) < 0)
                    js_text(js_get(p, e, "shortBylineText"), e, by, sizeof by);
            if (js_text(js_get(p, e, "shortViewCountText"), e, m1, sizeof m1) < 0)
                js_text(js_get(p, e, "viewCountText"), e, m1, sizeof m1);
            js_text(js_get(p, e, "lengthText"), e, m2, sizeof m2);
            js_text(js_get(p, e, "publishedTimeText"), e, m3, sizeof m3);
            snprintf(meta, sizeof meta, "%s%s%s%s%s", m1, (*m1 && *m2) ? " - " : "", m2,
                     ((*m1 || *m2) && *m3) ? " - " : "", m3);
            count += yt_item(b, ids, nids, id, title, by, meta);
        }
    }
    /* 2024+ layout: lockupViewModel */
    for (p = s; count < MAX_ITEMS && (p = js_find(p, e, "lockupViewModel")) != NULL; p++) {
        const char *v, *md, *mend, *q;
        int parts = 0;
        id[0] = title[0] = meta[0] = 0;
        if ((v = js_get(p, e, "contentId")) == NULL || js_str(v, e, id, sizeof id) < 0) continue;
        if ((v = js_get(p, e, "contentType")) != NULL) {
            char ct[64];
            js_str(v, e, ct, sizeof ct);
            if (!strstr(ct, "VIDEO")) continue;
        }
        md = js_path(p, e, "metadata.lockupMetadataViewModel");
        if (!md) continue;
        js_text(js_get(md, e, "title"), e, title, sizeof title);
        if ((v = js_get(md, e, "metadata")) != NULL && (mend = js_skip(v, e)) != NULL) {
            for (q = v; parts < 4 && (q = js_find(q, mend, "content")) != NULL; q++) {
                char t[160];
                if (js_str(q, mend, t, sizeof t) > 0 && !strstr(meta, t)) {
                    if (*meta) strncat(meta, " - ", sizeof meta - strlen(meta) - 1);
                    strncat(meta, t, sizeof meta - strlen(meta) - 1);
                    parts++;
                }
            }
        }
        count += yt_item(b, ids, nids, id, title, "", meta);
    }
    return count;
}

static char *yt_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    yt_id ids[MAX_ITEMS * 2];
    int nids = 0, items;
    const char *s, *e, *v, *vp, *vs;
    char id[64] = "", title[600] = "", chan[200] = "", subs[100] = "", views[100] = "", date[100] = "";
    char *desc;

    if (!x->buf || !(s = strstr(x->buf, "ytInitialData"))) return NULL;
    s = strchr(s, '{');
    if (!s) return NULL;
    e = x->buf + x->n;
    desc = (char *)malloc(8192);
    if (!desc) return NULL;
    desc[0] = 0;

    url_param(x->url, "v", id, sizeof id);
    if (!*id && (v = js_find(s, e, "currentVideoEndpoint")) != NULL)
        js_str(js_path(v, e, "watchEndpoint.videoId"), e, id, sizeof id);

    if ((vp = js_find(s, e, "videoPrimaryInfoRenderer")) != NULL) {
        js_text(js_get(vp, e, "title"), e, title, sizeof title);
        if (js_text(js_path(vp, e, "viewCount.videoViewCountRenderer.viewCount"), e, views, sizeof views) < 0)
            js_text(js_path(vp, e, "viewCount.videoViewCountRenderer.shortViewCount"), e, views, sizeof views);
        js_text(js_get(vp, e, "dateText"), e, date, sizeof date);
    }
    if ((vs = js_find(s, e, "videoSecondaryInfoRenderer")) != NULL) {
        js_text(js_path(vs, e, "owner.videoOwnerRenderer.title"), e, chan, sizeof chan);
        js_text(js_path(vs, e, "owner.videoOwnerRenderer.subscriberCountText"), e, subs, sizeof subs);
        if (js_text(js_get(vs, e, "attributedDescription"), e, desc, 8192) < 0)
            js_text(js_get(vs, e, "description"), e, desc, 8192);
    }

    if (vp && *title && valid_id(id)) {                           /* watch page */
        snprintf(x->title, sizeof x->title, "%s", title);
        sb_add(&b, "<html><head><title>"); sb_esc(&b, title, 0); sb_add(&b, " - YouTube</title></head><body>");
        sb_add(&b, "<h1>"); sb_esc(&b, title, 0); sb_add(&b, "</h1><p><b>");
        sb_esc(&b, *chan ? chan : "Canale sconosciuto", 0); sb_add(&b, "</b>");
        if (*subs) { sb_add(&b, " ("); sb_esc(&b, subs, 0); sb_add(&b, ")"); }
        if (*views) { sb_add(&b, " &middot; "); sb_esc(&b, views, 0); }
        if (*date) { sb_add(&b, " &middot; "); sb_esc(&b, date, 0); }
        sb_add(&b, "</p><p><a href=\"nzvideo:");
        sb_esc(&b, id, 0);
        sb_tr(&b, "\"><b>", "&gt;&gt; Guarda il video qui (NotZilla Video)", "</b></a></p>");
        sb_tr(&b, "<p>", "Oppure inquadra il QR Code per guardarlo sul telefono. ID video: ", "<b>");
        sb_esc(&b, id, 0); sb_add(&b, "</b></p>");
        if (*desc) {
            utf8_truncate(desc, 4000);
            sb_tr(&b, "<h2>", "Descrizione", "</h2><p>"); sb_esc(&b, desc, 1); sb_add(&b, "</p>");
        }
        seen_id(ids, &nids, id);
        sb_tr(&b, "<h2>", "Video correlati", "</h2><ul>");
        items = yt_lists(&b, s, e, ids, &nids);
        if (!items) sb_add(&b, "<li>Nessun video correlato trovato.</li>");
        sb_add(&b, "</ul></body></html>");
        snprintf(x->thumb_url, sizeof x->thumb_url, "https://i.ytimg.com/vi/%s/mqdefault.jpg", id);
        snprintf(x->qr_url, sizeof x->qr_url, "https://youtu.be/%s", id);
    } else {                                                       /* search, channel, home */
        char q[300] = "";
        url_param(x->url, "search_query", q, sizeof q);
        sb_add(&b, "<html><head><title>YouTube</title></head><body><h1>YouTube</h1>");
        if (*q) {
            size_t i;
            for (i = 0; q[i]; i++) if (q[i] == '+') q[i] = ' ';
            sb_add(&b, "<p>Risultati per: <b>"); sb_esc(&b, q, 0); sb_add(&b, "</b></p>");
        }
        sb_add(&b, "<ul>");
        items = yt_lists(&b, s, e, ids, &nids);
        sb_add(&b, "</ul><p>Apri un video per vederne i dettagli, la miniatura e il QR Code.</p></body></html>");
        if (!items) { free(b.s); free(desc); return NULL; }
    }
    free(desc);
    *len = b.n;
    return b.s;
}

/* ------------------------------------------------------------------ */
/* Reddit                                                              */
/* ------------------------------------------------------------------ */
typedef struct { const char *e; sbuf *b; int count; char thread_url[512]; } rd_ctx;

static void rd_get(const char *obj, const char *e, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    js_scalar(js_get(obj, e, key), e, out, cap);
}

static void rd_comments(rd_ctx *c, const char *children, int depth)
{
    const char *el, *e = c->e;
    int i;
    char *body;
    if (!children || depth > 10) return;
    body = (char *)malloc(20000);
    if (!body) return;
    sb_add(c->b, "<ul>");
    for (i = 0; c->count < 500 && (el = js_at(children, e, i)) != NULL; i++) {
        char kind[8], author[64], score[24], cnt[16];
        const char *d = js_get(el, e, "data"), *rep;
        rd_get(el, e, "kind", kind, sizeof kind);
        if (!d) continue;
        if (!strcmp(kind, "more")) {
            rd_get(d, e, "count", cnt, sizeof cnt);
            if (atoi(cnt) > 0) {
                sb_add(c->b, "<li><i>");
                sb_printf(c->b, "altri %s commenti: ", cnt);
                sb_link(c->b, c->thread_url, "apri su old.reddit.com");
                sb_add(c->b, "</i></li>");
            }
            continue;
        }
        if (strcmp(kind, "t1")) continue;
        rd_get(d, e, "author", author, sizeof author);
        rd_get(d, e, "score", score, sizeof score);
        body[0] = 0;
        js_str(js_get(d, e, "body"), e, body, 20000);
        utf8_truncate(body, 6000);
        sb_add(c->b, "<li><b>u/"); sb_esc(c->b, author, 0); sb_add(c->b, "</b> (");
        sb_esc(c->b, score, 0); sb_add(c->b, " punti)<br>");
        sb_esc(c->b, body, 1);
        c->count++;
        rep = js_get(d, e, "replies");
        if (rep && *js_ws(rep, e) == '{') rd_comments(c, js_path(rep, e, "data.children"), depth + 1);
        sb_add(c->b, "</li>");
    }
    sb_add(c->b, "</ul>");
    free(body);
}

static char *rd_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    rd_ctx c;
    const char *s = x->buf, *e, *root, *ch, *el;
    char *text;
    char title[600], author[64], score[24], ncom[24], sub[128], link[1024], perma[700], domain[128], after[64];
    int i, n = 0;
    url_parts u;

    if (!s) return NULL;
    e = s + x->n;
    root = js_ws(s, e);
    if (!root || root >= e || (*root != '[' && *root != '{')) return NULL;
    text = (char *)malloc(40000);
    if (!text) return NULL;
    memset(&c, 0, sizeof c);
    c.e = e; c.b = &b;
    if (url_parse(x->url, &u)) {
        char path[700];
        snprintf(path, sizeof path, "%s", u.path);
        if (strstr(path, ".json")) *strstr(path, ".json") = 0;
        snprintf(c.thread_url, sizeof c.thread_url, "https://old.reddit.com%s", path);
    }

    if (*root == '[') {                                            /* post + comments */
        const char *post = js_path(js_at(root, e, 0), e, "data.children");
        const char *d = js_get(js_at(post, e, 0), e, "data");
        if (!d) { free(text); return NULL; }
        rd_get(d, e, "title", title, sizeof title);
        rd_get(d, e, "author", author, sizeof author);
        rd_get(d, e, "score", score, sizeof score);
        rd_get(d, e, "num_comments", ncom, sizeof ncom);
        rd_get(d, e, "subreddit_name_prefixed", sub, sizeof sub);
        rd_get(d, e, "url", link, sizeof link);
        text[0] = 0;
        js_str(js_get(d, e, "selftext"), e, text, 40000);
        utf8_truncate(text, 30000);
        snprintf(x->title, sizeof x->title, "%s", title);
        sb_add(&b, "<html><head><title>"); sb_esc(&b, title, 0); sb_add(&b, " - Reddit</title></head><body>");
        sb_add(&b, "<h1>"); sb_esc(&b, title, 0); sb_add(&b, "</h1><p>");
        sb_esc(&b, sub, 0); sb_add(&b, " &middot; u/"); sb_esc(&b, author, 0);
        sb_add(&b, " &middot; "); sb_esc(&b, score, 0); sb_add(&b, TH(" punti &middot; "));
        sb_esc(&b, ncom, 0); sb_tr(&b, "", " commenti", "</p>");
        if (*text) { sb_add(&b, "<p>"); sb_esc(&b, text, 1); sb_add(&b, "</p>"); }
        if (*link && !strstr(link, "reddit.com/r/")) { sb_add(&b, "<p>Link: "); sb_link(&b, link, link); sb_add(&b, "</p>"); }
        sb_tr(&b, "<h2>", "Commenti", "</h2>");
        rd_comments(&c, js_path(js_at(root, e, 1), e, "data.children"), 0);
        if (!c.count) sb_tr(&b, "<p>", "Nessun commento.", "</p>");
        sb_add(&b, "</body></html>");
    } else {                                                       /* listing */
        ch = js_path(root, e, "data.children");
        if (!ch) { free(text); return NULL; }
        sb_add(&b, "<html><head><title>Reddit</title></head><body>");
        for (i = 0; i < 100 && (el = js_at(ch, e, i)) != NULL; i++) {
            char kind[8];
            const char *d = js_get(el, e, "data");
            rd_get(el, e, "kind", kind, sizeof kind);
            if (!d || strcmp(kind, "t3")) continue;
            rd_get(d, e, "title", title, sizeof title);
            rd_get(d, e, "author", author, sizeof author);
            rd_get(d, e, "score", score, sizeof score);
            rd_get(d, e, "num_comments", ncom, sizeof ncom);
            rd_get(d, e, "subreddit_name_prefixed", sub, sizeof sub);
            rd_get(d, e, "permalink", perma, sizeof perma);
            rd_get(d, e, "domain", domain, sizeof domain);
            if (n == 0) {
                snprintf(x->title, sizeof x->title, "%s", sub);
                sb_add(&b, "<h1>"); sb_esc(&b, sub, 0); sb_add(&b, "</h1><ul>");
            }
            snprintf(link, sizeof link, "https://www.reddit.com%s", perma);
            sb_add(&b, "<li>"); sb_link(&b, link, title); sb_add(&b, "<br>u/");
            sb_esc(&b, author, 0); sb_add(&b, " &middot; "); sb_esc(&b, score, 0);
            sb_add(&b, TH(" punti &middot; ")); sb_esc(&b, ncom, 0); sb_tr(&b, "", " commenti", " &middot; ");
            sb_esc(&b, domain, 0); sb_add(&b, "</li>");
            n++;
        }
        if (!n) { free(b.s); free(text); return NULL; }
        sb_add(&b, "</ul>");
        rd_get(js_get(root, e, "data"), e, "after", after, sizeof after);
        if (*after && strcmp(after, "null") && url_parse(x->url, &u)) {
            char path[700];
            snprintf(path, sizeof path, "%s", u.path);
            if (strstr(path, ".json")) *strstr(path, ".json") = 0;
            snprintf(link, sizeof link, "https://www.reddit.com%s?after=%s", path, after);
            sb_add(&b, "<p>"); sb_link(&b, link, "Pagina successiva >>"); sb_add(&b, "</p>");
        }
        sb_add(&b, "</body></html>");
    }
    free(text);
    *len = b.n;
    return b.s;
}

/* ------------------------------------------------------------------ */
/* RSS / Atom                                                          */
/* ------------------------------------------------------------------ */
static const char *find_tag(const char *p, const char *e, const char *name)
{
    size_t n = strlen(name);
    while (p && p < e) {
        const char *q = (const char *)memchr(p, '<', (size_t)(e - p));
        if (!q || q + n + 1 >= e) return NULL;
        if (!strncmp(q + 1, name, n) && (q[n + 1] == '>' || q[n + 1] == ' ' || q[n + 1] == '/' ||
                                         q[n + 1] == '\n' || q[n + 1] == '\t' || q[n + 1] == '\r'))
            return q;
        p = q + 1;
    }
    return NULL;
}

/* decode XML/HTML entities into UTF-8, in place */
static void xml_unescape(char *s)
{
    char *o = s;
    while (*s) {
        if (*s == '&') {
            char *semi = strchr(s, ';');
            unsigned long cp = 0;
            if (semi && semi - s < 10) {
                if (!strncmp(s, "&lt;", 4)) cp = '<';
                else if (!strncmp(s, "&gt;", 4)) cp = '>';
                else if (!strncmp(s, "&amp;", 5)) cp = '&';
                else if (!strncmp(s, "&quot;", 6)) cp = '"';
                else if (!strncmp(s, "&apos;", 6)) cp = '\'';
                else if (!strncmp(s, "&nbsp;", 6)) cp = ' ';
                else if (s[1] != '#') {
                    static const struct { const char *n; unsigned short cp; } ent[] = {
                        {"agrave",0xE0},{"aacute",0xE1},{"egrave",0xE8},{"eacute",0xE9},{"igrave",0xEC},
                        {"iacute",0xED},{"ograve",0xF2},{"oacute",0xF3},{"ugrave",0xF9},{"uacute",0xFA},
                        {"Agrave",0xC0},{"Egrave",0xC8},{"Eacute",0xC9},{"Igrave",0xCC},{"Ograve",0xD2},
                        {"Ugrave",0xD9},{"ccedil",0xE7},{"ntilde",0xF1},{"auml",0xE4},{"ouml",0xF6},
                        {"uuml",0xFC},{"szlig",0xDF},{"laquo",0xAB},{"raquo",0xBB},{"deg",0xB0},
                        {"copy",0xA9},{"reg",0xAE},{"middot",0xB7},{"lsquo",0x2018},{"rsquo",0x2019},
                        {"ldquo",0x201C},{"rdquo",0x201D},{"hellip",0x2026},{"ndash",0x2013},
                        {"mdash",0x2014},{"euro",0x20AC},{"bull",0x2022},{"trade",0x2122}
                    };
                    size_t i, l = (size_t)(semi - s - 1);
                    for (i = 0; i < sizeof ent / sizeof ent[0]; i++)
                        if (strlen(ent[i].n) == l && !strncmp(s + 1, ent[i].n, l)) { cp = ent[i].cp; break; }
                }
                else if (s[1] == '#') cp = (s[2] == 'x' || s[2] == 'X') ? strtoul(s + 3, NULL, 16) : strtoul(s + 2, NULL, 10);
                if (cp && cp < 0x110000) {
                    if (cp < 0x80) *o++ = (char)cp;
                    else if (cp < 0x800) { *o++ = (char)(0xC0 | (cp >> 6)); *o++ = (char)(0x80 | (cp & 0x3F)); }
                    else if (cp < 0x10000) { *o++ = (char)(0xE0 | (cp >> 12)); *o++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *o++ = (char)(0x80 | (cp & 0x3F)); }
                    else { *o++ = (char)(0xF0 | (cp >> 18)); *o++ = (char)(0x80 | ((cp >> 12) & 0x3F)); *o++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *o++ = (char)(0x80 | (cp & 0x3F)); }
                    s = semi + 1;
                    continue;
                }
            }
        }
        *o++ = *s++;
    }
    *o = 0;
}

/* remove tags, collapse whitespace, in place */
static void strip_tags(char *s)
{
    char *o = s, *start = s;
    int in = 0, sp = 1;
    for (; *s; s++) {
        if (*s == '<') { in = 1; continue; }
        if (in) { if (*s == '>') { in = 0; if (!sp) { *o++ = ' '; sp = 1; } } continue; }
        if (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') { if (!sp) { *o++ = ' '; sp = 1; } continue; }
        *o++ = *s; sp = 0;
    }
    while (o > start && o[-1] == ' ') o--;
    *o = 0;
}

/* text content of <name>..</name> inside [p,e): CDATA aware, unescaped */
static int xml_child(const char *p, const char *e, const char *name, char *out, size_t cap, const char **attrs)
{
    const char *t = find_tag(p, e, name), *gt, *end;
    char close[40];
    size_t n;
    out[0] = 0;
    if (attrs) *attrs = NULL;
    if (!t) return 0;
    gt = (const char *)memchr(t, '>', (size_t)(e - t));
    if (!gt) return 0;
    if (attrs) *attrs = t;
    if (gt[-1] == '/') return 1;                                  /* <link href=".."/> */
    snprintf(close, sizeof close, "</%s", name);
    end = gt + 1;
    {
        const char *c = strstr(end, close);
        if (!c || c > e) return 0;
        end = c;
    }
    gt++;
    while (gt < end && (*gt == ' ' || *gt == '\n' || *gt == '\r' || *gt == '\t')) gt++;
    if (end - gt >= 9 && !strncmp(gt, "<![CDATA[", 9)) {
        const char *ce = strstr(gt, "]]>");
        gt += 9;
        if (ce && ce < end) end = ce;
        n = (size_t)(end - gt); if (n >= cap) n = cap - 1;
        memcpy(out, gt, n); out[n] = 0;
        return 2;                                                 /* CDATA: literal text */
    }
    n = (size_t)(end - gt); if (n >= cap) n = cap - 1;
    memcpy(out, gt, n); out[n] = 0;
    xml_unescape(out);
    return 1;
}

static void xml_attr(const char *tag, const char *e, const char *name, char *out, size_t cap)
{
    const char *gt = (const char *)memchr(tag, '>', (size_t)(e - tag)), *p;
    size_t n = strlen(name);
    out[0] = 0;
    if (!gt) return;
    for (p = tag + 1; p + n + 2 < gt; p++) {
        if ((p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\t') && !strncmp(p, name, n) && p[n] == '=' &&
            (p[n + 1] == '"' || p[n + 1] == '\'')) {
            const char *v = p + n + 2, *q = (const char *)memchr(v, p[n + 1], (size_t)(gt - v));
            size_t k;
            if (!q) return;
            k = (size_t)(q - v); if (k >= cap) k = cap - 1;
            memcpy(out, v, k); out[k] = 0;
            xml_unescape(out);
            return;
        }
    }
}

static char *feed_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    const char *s = x->buf, *e, *it, *first;
    char chan[300], *title, *summary, link[1024], date[100], source[200], srcurl[512];
    int atom, n = 0;

    if (!s) return NULL;
    e = s + x->n;
    if (strstr(s, "encoding=\"ISO-8859") || strstr(s, "encoding=\"iso-8859") ||
        strstr(s, "encoding=\"windows-1252") || strstr(s, "encoding='ISO-8859")) {
        /* re-encode Latin-1 to UTF-8 so entities and text share one encoding */
        size_t i, k = 0;
        char *u = (char *)malloc(x->n * 2 + 1);
        if (!u) return NULL;
        for (i = 0; i < x->n; i++) {
            unsigned char c = (unsigned char)x->buf[i];
            if (c < 0x80) u[k++] = (char)c;
            else { u[k++] = (char)(0xC0 | (c >> 6)); u[k++] = (char)(0x80 | (c & 0x3F)); }
        }
        u[k] = 0;
        free(x->buf);
        x->buf = u; x->n = k; x->cap = x->n * 2 + 1;
        s = x->buf;
        e = s + x->n;
    }
    first = find_tag(s, e, "item");
    atom = 0;
    if (!first) { first = find_tag(s, e, "entry"); atom = 1; }
    if (!first) return NULL;
    title = (char *)malloc(2000);
    summary = (char *)malloc(20000);
    if (!title || !summary) { free(title); free(summary); return NULL; }

    xml_child(s, first, "title", chan, sizeof chan, NULL);
    strip_tags(chan);
    snprintf(x->title, sizeof x->title, "%s", *chan ? chan : "Notizie");
    sb_add(&b, "<html><head><title>"); sb_esc(&b, x->title, 0); sb_add(&b, "</title></head><body><h1>");
    sb_esc(&b, x->title, 0); sb_add(&b, "</h1>");

    for (it = first; it && n < 100; it = find_tag(it + 1, e, atom ? "entry" : "item")) {
        const char *ie = strstr(it, atom ? "</entry>" : "</item>"), *lt, *st;
        if (!ie || ie > e) ie = e;
        if (xml_child(it, ie, "title", title, 2000, NULL) != 2) strip_tags(title);
        else xml_unescape(title);
        /* link: <link>url</link> (RSS) or <link href=".." rel="alternate"/> (Atom) */
        link[0] = 0;
        for (lt = it; (lt = find_tag(lt, ie, "link")) != NULL; lt++) {
            char rel[32];
            xml_attr(lt, ie, "rel", rel, sizeof rel);
            xml_attr(lt, ie, "href", link, sizeof link);
            if (!*link) xml_child(lt, ie, "link", link, sizeof link, NULL);
            if (*link && (!*rel || !strcmp(rel, "alternate"))) break;
        }
        if (!*link) xml_child(it, ie, "guid", link, sizeof link, NULL);
        if (!xml_child(it, ie, "pubDate", date, sizeof date, NULL) &&
            !xml_child(it, ie, "published", date, sizeof date, NULL) &&
            !xml_child(it, ie, "updated", date, sizeof date, NULL))
            xml_child(it, ie, "dc:date", date, sizeof date, NULL);
        xml_child(it, ie, "source", source, sizeof source, &st);
        srcurl[0] = 0;
        if (st) xml_attr(st, ie, "url", srcurl, sizeof srcurl);
        if (!xml_child(it, ie, "description", summary, 20000, NULL) &&
            !xml_child(it, ie, "summary", summary, 20000, NULL))
            xml_child(it, ie, "content", summary, 20000, NULL);
        xml_unescape(summary);                     /* escaped HTML inside the XML text */
        strip_tags(summary);
        if (*title && strstr(summary, title) == summary) summary[0] = 0;   /* Google News repeats it */
        utf8_truncate(summary, 500);
        if (!*title) continue;

        sb_add(&b, "<h3>");
        if (*link) sb_link(&b, link, title); else sb_esc(&b, title, 0);
        sb_add(&b, "</h3>");
        if (*source || *date || *srcurl) {
            sb_add(&b, "<p><i>");
            if (*source) { sb_esc(&b, source, 0); if (*date) sb_add(&b, " &middot; "); }
            sb_esc(&b, date, 0);
            sb_add(&b, "</i>");
            if (*srcurl) { sb_add(&b, " ("); sb_link(&b, srcurl, "sito della fonte"); sb_add(&b, ")"); }
            sb_add(&b, "</p>");
        }
        if (*summary) { sb_add(&b, "<p>"); sb_esc(&b, summary, 0); sb_add(&b, "</p>"); }
        n++;
    }
    free(title); free(summary);
    if (!n) { free(b.s); return NULL; }
    sb_add(&b, "</body></html>");
    *len = b.n;
    return b.s;
}


/* ------------------------------------------------------------------ */
/* YouTube through Invidious / Piped (JSON API, no youtube.com)        */
/* ------------------------------------------------------------------ */


/* add one instance ("https://host", no trailing slash); 1 if new */
int ex_yt_add_instance(const char *u)
{
    char t[128];
    size_t n;
    int i;
    while (u && (*u == ' ' || *u == '\t')) u++;
    if (!u || strncmp(u, "https://", 8) || yt_ninst >= YT_MAX_INST) return 0;
    snprintf(t, sizeof t, "%s", u);
    n = strcspn(t, " ,;\t\r\n");
    t[n] = 0;
    while (n > 8 && t[n - 1] == '/') t[--n] = 0;
    if (n <= 8) return 0;
    for (i = 0; i < yt_ninst; i++) if (!strcmp(yt_inst[i], t)) return 0;
    snprintf(yt_inst[yt_ninst++], sizeof yt_inst[0], "%s", t);
    return 1;
}

/* list: the given ones (comma separated, in order), then the built-in ones */
void ex_set_yt_instances(const char *list)
{
    static const char *const builtin[] = {
        "https://invidious.nerdvpn.de", "https://invidious.tiekoetter.com", "https://yt.chocolatemoo53.com",
        "https://inv.nadeko.net", "https://pipedapi.kavin.rocks", "https://api.piped.private.coffee"
    };
    size_t i;
    yt_ninst = 0;
    while (list && *list) {
        ex_yt_add_instance(list);
        list += strcspn(list, ",;");
        if (*list) list++;
    }
    for (i = 0; i < sizeof builtin / sizeof builtin[0]; i++) ex_yt_add_instance(builtin[i]);
}

const char *ex_yt_instance(int i) { return i >= 0 && i < yt_ninst ? yt_inst[i] : NULL; }

/* this one answered: try it first from now on */
void ex_yt_promote(int i)
{
    char t[128];
    if (i <= 0 || i >= yt_ninst) return;
    snprintf(t, sizeof t, "%s", yt_inst[i]);
    memmove(yt_inst[1], yt_inst[0], (size_t)i * sizeof yt_inst[0]);
    snprintf(yt_inst[0], sizeof yt_inst[0], "%s", t);
}

int ex_yt_is_piped(const char *inst) { return inst && strstr(inst, "piped") != NULL; }

static void inst_base(int i, char *out, size_t cap)
{
    snprintf(out, cap, "%s", ex_yt_instance(i) ? ex_yt_instance(i) : "");
}

static int yt_piped(int i) { return ex_yt_is_piped(ex_yt_instance(i)); }
static int yt_good = -1;                /* instance whose answer became a page */
int ex_yt_last_good(void) { int g = yt_good; yt_good = -1; return g; }

/* kind of YouTube page: 'v' video (id), 's' search (q, URL-encoded), 't' home/trending */
static int yt_page(const char *url, char *arg, size_t cap)
{
    url_parts u;
    const char *p;
    arg[0] = 0;
    if (!url_parse(url, &u)) return 't';
    if (!strcmp(u.host, "youtu.be") && strlen(u.path) > 1) {
        size_t k = strcspn(u.path + 1, "?&#/");
        if (k >= cap) k = cap - 1;
        memcpy(arg, u.path + 1, k); arg[k] = 0;
        return valid_id(arg) ? 'v' : 't';
    }
    url_param(url, "v", arg, cap);
    if (valid_id(arg)) return 'v';
    if ((p = strstr(u.path, "/shorts/")) != NULL || (p = strstr(u.path, "/embed/")) != NULL || (p = strstr(u.path, "/live/")) != NULL) {
        const char *q = strchr(p + 1, '/') + 1;
        size_t k = strcspn(q, "?&#/");
        if (k >= cap) k = cap - 1;
        memcpy(arg, q, k); arg[k] = 0;
        if (valid_id(arg)) return 'v';
    }
    url_param(url, "search_query", arg, cap);
    if (!arg[0]) url_param(url, "q", arg, cap);
    if (arg[0]) return 's';
    if (!strncmp(u.path, "/@", 2) || !strncmp(u.path, "/c/", 3) || !strncmp(u.path, "/user/", 6)) {
        /* channel: its name as a search (handles need an extra API round trip) */
        const char *q = u.path + (u.path[1] == '@' ? 2 : u.path[1] == 'c' ? 3 : 6);
        size_t k = strcspn(q, "?&#/");
        if (k >= cap) k = cap - 1;
        memcpy(arg, q, k); arg[k] = 0;
        if (arg[0]) return 's';
    }
    return 't';
}

/* API request for a YouTube URL on instance which (0/1); 0 if not configured */
int ex_yt_api_url(const char *url, int which, char *out, size_t cap)
{
    char base[256], arg[600];
    int kind = yt_page(url, arg, sizeof arg), piped = yt_piped(which);
    inst_base(which, base, sizeof base);
    if (!base[0]) return 0;
    yt_cur = which;
    if (kind == 'v')
        snprintf(out, cap, piped ? "%s/streams/%s" : "%s/api/v1/videos/%s?fields=title,videoId,author,viewCount,"
                 "publishedText,lengthSeconds,description,recommendedVideos", base, arg);
    else if (kind == 's')
        snprintf(out, cap, piped ? "%s/search?q=%s&filter=videos" : "%s/api/v1/search?q=%s&type=video", base, arg);
    else
        snprintf(out, cap, piped ? "%s/trending?region=IT" : "%s/api/v1/trending?region=IT", base);
    return 1;
}

static void js_get_str(const char *o, const char *e, const char *key, char *out, size_t cap)
{
    const char *v = js_get(o, e, key);
    out[0] = 0;
    if (v) js_scalar(v, e, out, cap);
    if (!strcmp(out, "null")) out[0] = 0;
}

static void fmt_duration(long s, char *out, size_t cap)
{
    if (s <= 0) { out[0] = 0; return; }
    if (s >= 3600) snprintf(out, cap, "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(out, cap, "%ld:%02ld", s / 60, s % 60);
}

static void fmt_views(const char *num, char *out, size_t cap)
{
    char d[32];
    size_t n = 0, i, o = 0;
    out[0] = 0;
    for (i = 0; num[i] && n < sizeof d - 1; i++) if (num[i] >= '0' && num[i] <= '9') d[n++] = num[i]; else if (num[i] != '.' && num[i] != ',') break;
    d[n] = 0;
    if (!n || num[i]) { snprintf(out, cap, "%s", num); return; }     /* already text ("1,2 Mln di visualizzazioni") */
    for (i = 0; i < n && o + 2 < cap; i++) {
        out[o++] = d[i];
        if ((n - i - 1) % 3 == 0 && i + 1 < n) out[o++] = '.';
    }
    snprintf(out + o, cap - o, "%s", TH(" visualizzazioni"));
}

static void yta_thumb(const char *id, const char *size, char *out, size_t cap)
{
    char base[256];
    inst_base(yt_cur, base, sizeof base);
    if (!yt_piped(yt_cur) && base[0]) snprintf(out, cap, "%s/vi/%s/%s.jpg", base, id, size);   /* proxied by Invidious */
    else snprintf(out, cap, "https://i.ytimg.com/vi/%s/%s.jpg", id, size);
}

static void yta_form(sbuf *b, const char *q)
{
    sb_add(b, "<form action=\"https://www.youtube.com/results\" method=\"get\"><p>");
    sb_add(b, TH("Cerca su YouTube: "));
    sb_add(b, ""
              "<input type=\"text\" name=\"search_query\" size=\"36\" value=\"");
    sb_esc(b, q, 0);
    sb_tr(b, "\"> <input type=\"submit\" value=\"", "Cerca", "\"></p></form>");
}

/* one video of a list (Invidious and Piped field names) */
static int yta_item(sbuf *b, const char *o, const char *e, yt_id *ids, int *nids)
{
    char id[64], title[600], by[200], tmp[100], dur[32], views[100], when[100], url[160], thumb[300];
    long secs;
    js_get_str(o, e, "type", tmp, sizeof tmp);
    if (tmp[0] && strcmp(tmp, "video") && strcmp(tmp, "stream")) return 0;      /* channels, playlists */
    js_get_str(o, e, "videoId", id, sizeof id);
    if (!id[0]) {                                                              /* Piped: "/watch?v=ID" */
        js_get_str(o, e, "url", url, sizeof url);
        url_param(url, "v", id, sizeof id);
    }
    js_get_str(o, e, "title", title, sizeof title);
    if (!valid_id(id) || !title[0] || seen_id(ids, nids, id)) return 0;
    js_get_str(o, e, "author", by, sizeof by);
    if (!by[0]) js_get_str(o, e, "uploaderName", by, sizeof by);
    js_get_str(o, e, "lengthSeconds", tmp, sizeof tmp);
    if (!tmp[0]) js_get_str(o, e, "duration", tmp, sizeof tmp);
    secs = atol(tmp);
    fmt_duration(secs, dur, sizeof dur);
    js_get_str(o, e, "viewCountText", tmp, sizeof tmp);
    if (!tmp[0]) js_get_str(o, e, "viewCount", tmp, sizeof tmp);
    if (!tmp[0]) js_get_str(o, e, "views", tmp, sizeof tmp);
    if (tmp[0] == '-') tmp[0] = 0;
    fmt_views(tmp, views, sizeof views);
    js_get_str(o, e, "publishedText", when, sizeof when);
    if (!when[0]) js_get_str(o, e, "uploadedDate", when, sizeof when);
    snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", id);
    yta_thumb(id, "default", thumb, sizeof thumb);
    sb_add(b, "<table cellpadding=\"3\" cellspacing=\"0\"><tr><td valign=\"top\" width=\"124\"><a href=\"");
    sb_esc(b, url, 0);
    sb_add(b, "\"><img src=\""); sb_esc(b, thumb, 0);
    sb_add(b, "\" width=\"120\" height=\"90\" alt=\"\"></a></td><td valign=\"top\"><a href=\"");
    sb_esc(b, url, 0); sb_add(b, "\"><b>"); sb_esc(b, title, 0); sb_add(b, "</b></a><br><small>");
    if (by[0]) sb_esc(b, by, 0);
    if (dur[0]) { sb_add(b, " &middot; "); sb_add(b, dur); }
    if (views[0]) { sb_add(b, " &middot; "); sb_esc(b, views, 0); }
    if (when[0]) { sb_add(b, " &middot; "); sb_esc(b, when, 0); }
    sb_add(b, "</small><br><a href=\"nzvideo:"); sb_add(b, id);
    sb_tr(b, "\">&gt;&gt; ", "Guarda qui", "</a></td></tr></table>");
    return 1;
}

static int yta_list(sbuf *b, const char *arr, const char *e, yt_id *ids, int *nids)
{
    const char *el;
    int i, n = 0;
    for (i = 0; (el = js_at(arr, e, i)) != NULL && n < MAX_ITEMS; i++)
        if (*js_ws(el, e) == '{') n += yta_item(b, el, e, ids, nids);
    return n;
}

/* Piped descriptions are HTML: keep the line breaks, drop the tags */
static void html_to_text(char *s)
{
    char *r = s, *w = s;
    while (*r) {
        if (*r == '<') {
            if (!strncmp(r, "<br", 3) || !strncmp(r, "</p", 3)) *w++ = '\n';
            while (*r && *r != '>') r++;
            if (*r) r++;
            continue;
        }
        if (*r == '&') {
            static const struct { const char *e; char c; } ent[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&#39;", '\'' } };
            size_t k;
            for (k = 0; k < sizeof ent / sizeof ent[0]; k++)
                if (!strncmp(r, ent[k].e, strlen(ent[k].e))) { *w++ = ent[k].c; r += strlen(ent[k].e); break; }
            if (k < sizeof ent / sizeof ent[0]) continue;
        }
        *w++ = *r++;
    }
    *w = 0;
}

static char *yta_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    yt_id ids[MAX_ITEMS * 2];
    int nids = 0, items = 0, kind;
    const char *e = x->buf + x->n, *r = js_ws(x->buf, e), *arr;
    char arg[600], q[600], err[400];
    kind = yt_page(x->url, arg, sizeof arg);
    x->utf8 = 1;
    if (r && r < e && *r == '{') {
        js_get_str(r, e, "error", err, sizeof err);
        if (!err[0]) js_get_str(r, e, "message", err, sizeof err);
    } else err[0] = 0;

    if (r && r < e && *r == '{' && kind == 'v' && !err[0]) {                      /* video page */
        char title[600], by[200], tmp[100], views[100], when[100], dur[32];
        char *desc = (char *)malloc(8192);
        if (!desc) return NULL;
        js_get_str(r, e, "title", title, sizeof title);
        js_get_str(r, e, "author", by, sizeof by);
        if (!by[0]) js_get_str(r, e, "uploader", by, sizeof by);
        js_get_str(r, e, "viewCount", tmp, sizeof tmp);
        if (!tmp[0]) js_get_str(r, e, "views", tmp, sizeof tmp);
        fmt_views(tmp, views, sizeof views);
        js_get_str(r, e, "publishedText", when, sizeof when);
        if (!when[0]) js_get_str(r, e, "uploadDate", when, sizeof when);
        js_get_str(r, e, "lengthSeconds", tmp, sizeof tmp);
        if (!tmp[0]) js_get_str(r, e, "duration", tmp, sizeof tmp);
        fmt_duration(atol(tmp), dur, sizeof dur);
        js_get_str(r, e, "description", desc, 8192);
        html_to_text(desc);
        utf8_truncate(desc, 4000);
        if (!title[0]) snprintf(title, sizeof title, "Video %s", arg);
        snprintf(x->title, sizeof x->title, "%s", title);
        sb_add(&b, "<html><head><title>"); sb_esc(&b, title, 0); sb_add(&b, " - YouTube</title></head><body>");
        yta_form(&b, "");
        sb_add(&b, "<h1>"); sb_esc(&b, title, 0); sb_add(&b, "</h1><p><b>");
        sb_esc(&b, by[0] ? by : "Canale sconosciuto", 0); sb_add(&b, "</b>");
        if (dur[0]) { sb_add(&b, " &middot; "); sb_add(&b, dur); }
        if (views[0]) { sb_add(&b, " &middot; "); sb_esc(&b, views, 0); }
        if (when[0]) { sb_add(&b, " &middot; "); sb_esc(&b, when, 0); }
        sb_add(&b, "</p><p><a href=\"nzvideo:"); sb_add(&b, arg);
        sb_tr(&b, "\"><b>", "&gt;&gt; Guarda il video qui (NotZilla Video)", "</b></a></p>");
        if (desc[0]) { sb_tr(&b, "<h2>", "Descrizione", "</h2><p>"); sb_esc(&b, desc, 1); sb_add(&b, "</p>"); }
        free(desc);
        seen_id(ids, &nids, arg);
        sb_tr(&b, "<h2>", "Video correlati", "</h2>");
        if ((arr = js_get(r, e, "recommendedVideos")) != NULL || (arr = js_get(r, e, "relatedStreams")) != NULL)
            items = yta_list(&b, arr, e, ids, &nids);
        if (!items) sb_add(&b, "<p>Nessun video correlato.</p>");
        sb_add(&b, "</body></html>");
        yta_thumb(arg, "mqdefault", x->thumb_url, sizeof x->thumb_url);
        yt_good = yt_cur;
        snprintf(x->qr_url, sizeof x->qr_url, "https://youtu.be/%s", arg);
    } else if (r && r < e && (*r == '[' || (*r == '{' && (arr = js_get(r, e, "items")) != NULL)) && !err[0]) {
        const char *list = *r == '[' ? r : js_get(r, e, "items");
        q[0] = 0;
        if (kind == 's') {                                       /* "a+b%C3%A8" -> "a b" + UTF-8 */
            size_t i, o = 0;
            for (i = 0; arg[i] && o + 1 < sizeof q; i++) {
                if (arg[i] == '+') q[o++] = ' ';
                else if (arg[i] == '%' && arg[i + 1] && arg[i + 2]) {
                    char h[3] = { arg[i + 1], arg[i + 2], 0 };
                    q[o++] = (char)strtol(h, NULL, 16); i += 2;
                } else q[o++] = arg[i];
            }
            q[o] = 0;
        }
        snprintf(x->title, sizeof x->title, "%s", kind == 's' ? "Ricerca YouTube" : "YouTube - Di tendenza");
        sb_add(&b, "<html><head><title>"); sb_esc(&b, x->title, 0); sb_add(&b, "</title></head><body><h1>");
        sb_add(&b, kind == 's' ? "Risultati per &quot;" : "YouTube: di tendenza in Italia");
        if (kind == 's') { sb_esc(&b, q, 0); sb_add(&b, "&quot;"); }
        sb_add(&b, "</h1>");
        yta_form(&b, q);
        items = yta_list(&b, list, e, ids, &nids);
        if (!items) sb_add(&b, "<p>Nessun video trovato.</p>");
        yt_good = yt_cur;
        sb_add(&b, "<p><small>Elenco fornito dall'istanza ");
        { char base[256]; inst_base(yt_cur, base, sizeof base); sb_esc(&b, base, 0); }
        sb_add(&b, " (Invidious/Piped): youtube.com non viene contattato.</small></p></body></html>");
    } else {                                                     /* error or not JSON */
        char base[256];
        inst_base(yt_cur, base, sizeof base);
        snprintf(x->title, sizeof x->title, "YouTube non disponibile");
        sb_add(&b, "<html><head><title>YouTube non disponibile</title></head><body><h1>L'istanza non ha risposto</h1><p>");
        sb_esc(&b, base, 0);
        sb_add(&b, err[0] ? " dice: " : " non ha restituito dati validi (bloccata, sovraccarica o chiusa).");
        if (err[0]) sb_esc(&b, err, 0);
        sb_add(&b, "</p><p><b>Ho provato le istanze conosciute, una dopo l'altra.</b> NotZilla ora scarica in sottofondo "
                   "l'elenco aggiornato (api.invidious.io e Piped) e prova le istanze nuove: se ne trova una che "
                   "risponde, questa pagina si ricarica da sola.</p><p>Puoi anche mettere un'istanza che sai "
                   "funzionare in NOTZILLA.INI, sezione <b>[Video]</b>, chiave <b>Istanza=</b> (anche piu' di una, "
                   "separate da virgole). Elenco: docs.invidious.io/instances</p>");
        if (kind == 'v') {
            sb_add(&b, "<p><a href=\"nzvideo:"); sb_add(&b, arg);
            sb_add(&b, "\">&gt;&gt; Prova comunque a guardare il video</a></p>");
            snprintf(x->qr_url, sizeof x->qr_url, "https://youtu.be/%s", arg);
        }
        yta_form(&b, "");
        sb_add(&b, "</body></html>");
    }
    if (b.full) { free(b.s); return NULL; }
    *len = b.n;
    return b.s;
}


/* ------------------------------------------------------------------ */
/* YouTube, directly (no instance): og: meta, ytInitialData, RSS feeds */
/* ------------------------------------------------------------------ */
#define YT_MAX_HOME 12

/* yt_direct: 0 = pages through Invidious/Piped ([YouTube] Pagine=istanze) */
static char yt_home[YT_MAX_HOME][40];          /* channel ids for the home page */
static int  yt_nhome = -1;                     /* -1 = built-in list */
static int  yt_home_step;

void ex_set_yt_direct(int on) { yt_direct = on; }

/* [YouTube] Canali=UC...,UC... (home page feeds) */
void ex_set_yt_channels(const char *list)
{
    static const char *const def[] = {           /* retro computing + YouTube itself */
        "UCLx053rWZxCiYWsBETgdKrQ",                /* LGR */
        "UC8uT9cgJorJPWu7ITLGo9Ww",                /* The 8-Bit Guy */
        "UCsXVk37bltHxD1rDPwtNM8Q",                /* Kurzgesagt */
        "UCBR8-60-B28hp2BmDPdntcQ"                 /* YouTube */
    };
    size_t i;
    yt_nhome = 0;
    while (list && *list && yt_nhome < YT_MAX_HOME) {
        size_t n;
        while (*list == ' ' || *list == ',' || *list == ';') list++;
        n = strcspn(list, " ,;\r\n\t");
        if (n == 24 && !strncmp(list, "UC", 2)) {
            memcpy(yt_home[yt_nhome], list, n); yt_home[yt_nhome][n] = 0;
            yt_nhome++;
        }
        list += n;
    }
    if (!yt_nhome)
        for (i = 0; i < sizeof def / sizeof def[0]; i++) snprintf(yt_home[yt_nhome++], sizeof yt_home[0], "%s", def[i]);
}

static void yt_home_feed(int i, char *out, size_t cap)
{
    if (yt_nhome < 0) ex_set_yt_channels(NULL);
    snprintf(out, cap, "https://www.youtube.com/feeds/videos.xml?channel_id=%s", i < yt_nhome ? yt_home[i] : "");
}

static void copy_seg(const char *s, char *out, size_t cap, const char *stop)
{
    size_t k = strcspn(s, stop);
    if (k >= cap) k = cap - 1;
    memcpy(out, s, k); out[k] = 0;
}

/* what a YouTube URL is: 'v' video, 's' search, 'C' channel id, 'U' user,
 * 'P' playlist, 'H' @handle or /c/name (needs the page to find the id),
 * 'h' home and anything else */
static int yt_kind(const char *url, char *arg, size_t cap)
{
    url_parts u;
    const char *p;
    static const char *const vp[] = { "/shorts/", "/live/", "/embed/", "/v/", "/watch/" };
    size_t i;
    arg[0] = 0;
    if (!url_parse(url, &u)) return 'h';
    p = u.path;
    if (!strcmp(u.host, "youtu.be")) {
        copy_seg(p + 1, arg, cap, "?&#/");
        return valid_id(arg) ? 'v' : 'h';
    }
    url_param(url, "v", arg, cap);
    if (valid_id(arg) && strncmp(p, "/feeds", 6)) return 'v';
    for (i = 0; i < sizeof vp / sizeof vp[0]; i++)
        if (!strncmp(p, vp[i], strlen(vp[i]))) {
            copy_seg(p + strlen(vp[i]), arg, cap, "?&#/");
            if (valid_id(arg)) return 'v';
        }
    if (!strncmp(p, "/results", 8)) {
        url_param(url, "search_query", arg, cap);
        if (!arg[0]) url_param(url, "q", arg, cap);
        return arg[0] ? 's' : 'h';
    }
    if (!strncmp(p, "/feeds/", 7)) {
        url_param(url, "channel_id", arg, cap); if (arg[0]) return 'C';
        url_param(url, "user", arg, cap);       if (arg[0]) return 'U';
        url_param(url, "playlist_id", arg, cap); if (arg[0]) return 'P';
        return 'h';
    }
    if (!strncmp(p, "/channel/UC", 11)) { copy_seg(p + 9, arg, cap, "?&#/"); return 'C'; }
    if (!strncmp(p, "/user/", 6)) { copy_seg(p + 6, arg, cap, "?&#/"); return arg[0] ? 'U' : 'h'; }
    if (!strncmp(p, "/playlist", 9)) { url_param(url, "list", arg, cap); return arg[0] ? 'P' : 'h'; }
    if (!strncmp(p, "/@", 2)) { copy_seg(p + 1, arg, cap, "?&#/"); return arg[1] ? 'H' : 'h'; }
    if (!strncmp(p, "/c/", 3)) { copy_seg(p + 1, arg, cap, "?&#"); return arg[2] ? 'H' : 'h'; }
    return 'h';
}

/* request for a YouTube URL when nothing else (instances) is involved */
static void yt_direct_url(const char *url, char *out, size_t cap)
{
    char arg[600];
    switch (yt_kind(url, arg, sizeof arg)) {
    case 'v': snprintf(out, cap, "https://m.youtube.com/watch?v=%s", arg); break;
    case 's': snprintf(out, cap, "https://www.youtube.com/results?search_query=%s", arg); break;
    case 'C': snprintf(out, cap, "https://www.youtube.com/feeds/videos.xml?channel_id=%s", arg); break;
    case 'U': snprintf(out, cap, "https://www.youtube.com/feeds/videos.xml?user=%s", arg); break;
    case 'P': snprintf(out, cap, "https://www.youtube.com/feeds/videos.xml?playlist_id=%s", arg); break;
    case 'H': snprintf(out, cap, "https://www.youtube.com/%s", arg); break;
    default:  yt_home_step = 0; yt_home_feed(0, out, cap); break;
    }
}

/* <meta property|name|itemprop="key" content="..."> anywhere in [s,e) */
static int html_meta(const char *s, const char *e, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    out[0] = 0;
    while (s && s < e) {
        const char *t = strstr(s, "<meta"), *gt, *a;
        if (!t || t >= e) return 0;
        gt = (const char *)memchr(t, '>', (size_t)(e - t));
        if (!gt) return 0;
        for (a = t; a + kl + 2 < gt; a++)
            if ((a[0] == '"' || a[0] == '\'') && !strncmp(a + 1, key, kl) && a[kl + 1] == a[0] &&
                a > t + 1 && a[-1] == '=') {
                xml_attr(t, e, "content", out, cap);
                if (out[0]) return 1;
            }
        s = gt;
    }
    return 0;
}

/* ytInitialData as plain JSON: in place on desktop pages, a JS string with
 * \xHH escapes on m.youtube.com (decoded into a new buffer "ytInitialData={..}") */
static char *yt_decode_initial(const char *s, const char *e, size_t *n)
{
    const char *p = s, *q = s;
    char *o, *w;
    while ((p = strstr(p, "ytInitialData")) != NULL && p < e) {
        q = p + 13;
        while (q < e && (*q == ' ' || *q == '=' || *q == ']' || *q == '"')) q++;
        if (q < e && *q == '\'') break;
        p = q;
    }
    if (!p || p >= e) return NULL;
    q++;
    o = (char *)malloc((size_t)(e - q) + 32);
    if (!o) return NULL;
    strcpy(o, "ytInitialData = ");
    w = o + strlen(o);
    while (q < e && *q != '\'') {
        if (*q == '\\' && q + 1 < e) {
            char c = q[1];
            if (c == 'x' && q + 3 < e) {
                char h[3] = { q[2], q[3], 0 };
                *w++ = (char)strtol(h, NULL, 16); q += 4; continue;
            }
            if (c == '\'' || c == '"' || c == '/') { *w++ = c; q += 2; continue; }
            if (c == '\\') { *w++ = '\\'; q += 2; continue; }
            *w++ = *q++; *w++ = *q++;              /* \n à ...: valid in JSON as they are */
            continue;
        }
        *w++ = *q++;
    }
    *w = 0;
    *n = (size_t)(w - o);
    return o;
}

/* "YYYY-MM-DDThh:mm..." -> "DD/MM/YYYY" */
static void fmt_iso_date(const char *iso, char *out, size_t cap)
{
    if (strlen(iso) >= 10 && iso[4] == '-' && iso[7] == '-')
        snprintf(out, cap, "%.2s/%.2s/%.4s", iso + 8, iso + 5, iso);
    else snprintf(out, cap, "%s", iso);
}

static void yt_li(sbuf *b, const char *id, const char *title, const char *by, const char *date, const char *views)
{
    char url[96], d[32];
    snprintf(url, sizeof url, "https://www.youtube.com/watch?v=%s", id);
    sb_add(b, "<li>"); sb_link(b, url, title); sb_add(b, "<br>");
    if (*by) { sb_esc(b, by, 0); sb_add(b, " &middot; "); }
    if (*date) { fmt_iso_date(date, d, sizeof d); sb_esc(b, d, 0); sb_add(b, " &middot; "); }
    if (*views && strcmp(views, "0")) { char v[64]; fmt_views(views, v, sizeof v); sb_esc(b, v, 0); sb_add(b, " &middot; "); }
    sb_add(b, "<a href=\"nzvideo:"); sb_add(b, id); sb_tr(b, "\">", "Guarda qui", "</a></li>");
}

/* entries of a YouTube Atom feed */
typedef struct { char date[32], id[16], title[300], by[100], views[24]; } yt_entry;

static int yt_feed_entries(const char *s, const char *e, yt_entry *out, int max, char *chan, size_t ccap)
{
    const char *p = s, *first = find_tag(s, e, "entry");
    int n = 0;
    if (chan) {
        chan[0] = 0;
        if (first) {
            char *t = (char *)malloc((size_t)(first - s) + 1);
            if (t) {
                memcpy(t, s, (size_t)(first - s)); t[first - s] = 0;
                xml_child(t, t + (first - s), "title", chan, ccap, NULL);
                free(t);
            }
        } else xml_child(s, e, "title", chan, ccap, NULL);
    }
    while (n < max && (p = find_tag(p, e, "entry")) != NULL) {
        const char *ee = strstr(p, "</entry>"), *st;
        yt_entry *x = &out[n];
        char tmp[64];
        if (!ee || ee > e) ee = e;
        memset(x, 0, sizeof *x);
        xml_child(p, ee, "yt:videoId", tmp, sizeof tmp, NULL);
        snprintf(x->id, sizeof x->id, "%s", tmp);
        xml_child(p, ee, "title", x->title, sizeof x->title, NULL);
        xml_child(p, ee, "name", x->by, sizeof x->by, NULL);
        xml_child(p, ee, "published", x->date, sizeof x->date, NULL);
        if ((st = find_tag(p, ee, "media:statistics")) != NULL) xml_attr(st, ee, "views", x->views, sizeof x->views);
        if (valid_id(x->id) && x->title[0]) n++;
        p = ee;
    }
    return n;
}

/* one channel / user / playlist: its RSS feed */
static char *yt_feed_page(ex_state *x, size_t *len, int kind, const char *arg)
{
    sbuf b = { 0 };
    yt_entry *it = (yt_entry *)malloc(sizeof *it * 30);
    char chan[300];
    int n, i;
    if (!it) return NULL;
    n = yt_feed_entries(x->buf, x->buf + x->n, it, 30, chan, sizeof chan);
    if (!n && !chan[0]) { free(it); return NULL; }
    snprintf(x->title, sizeof x->title, "%s - YouTube", chan[0] ? chan : "Canale");
    sb_add(&b, "<html><head><title>"); sb_esc(&b, x->title, 0); sb_add(&b, "</title></head><body><h1>");
    sb_esc(&b, chan[0] ? chan : "Canale YouTube", 0);
    sb_tr(&b, "</h1><p><small>", "Ultimi video dal feed RSS di YouTube (nessun JavaScript).", "</small></p>");
    yta_form(&b, "");
    sb_add(&b, "<ul>");
    for (i = 0; i < n; i++) yt_li(&b, it[i].id, it[i].title, kind == 'P' ? it[i].by : "", it[i].date, it[i].views);
    sb_add(&b, "</ul>");
    if (!n) sb_tr(&b, "<p>", "Nessun video nel feed.", "</p>");
    if (kind == 'C' && arg[0]) {
        sb_add(&b, "<p><small>Per vedere questo canale nella pagina iniziale di YouTube in NotZilla, aggiungi <b>");
        sb_esc(&b, arg, 0);
        sb_add(&b, "</b> a NOTZILLA.INI, sezione [YouTube], chiave Canali= (separati da virgole).</small></p>");
    }
    sb_add(&b, "</body></html>");
    if (n) snprintf(x->thumb_url, sizeof x->thumb_url, "https://i.ytimg.com/vi/%s/mqdefault.jpg", it[0].id);
    snprintf(x->qr_url, sizeof x->qr_url, "%s", x->url);
    free(it);
    *len = b.n;
    return b.s;
}

/* home: the feeds of [YouTube] Canali, one request each, newest first */
#define YT_HOME_ITEMS 96
static yt_entry yt_home_it[YT_HOME_ITEMS];
static int      yt_home_n;

static int cmp_entry_date(const void *a, const void *b)
{
    return strcmp(((const yt_entry *)b)->date, ((const yt_entry *)a)->date);
}

static char *yt_home_page(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    int i;
    if (yt_nhome < 0) ex_set_yt_channels(NULL);
    if (yt_home_step == 0) yt_home_n = 0;
    if (x->buf && x->n) {
        int room = YT_HOME_ITEMS - yt_home_n;
        if (room > 10) room = 10;                               /* the newest 10 of each channel */
        if (room > 0) yt_home_n += yt_feed_entries(x->buf, x->buf + x->n, yt_home_it + yt_home_n, room, NULL, 0);
    }
    if (++yt_home_step < yt_nhome) {                             /* the next channel */
        yt_home_feed(yt_home_step, x->next_url, sizeof x->next_url);
        return NULL;
    }
    qsort(yt_home_it, (size_t)yt_home_n, sizeof yt_home_it[0], cmp_entry_date);
    snprintf(x->title, sizeof x->title, "YouTube - NotZilla 98");
    sb_add(&b, "<html><head><title>YouTube - NotZilla 98</title></head><body><h1>YouTube</h1>");
    yta_form(&b, "");
    sb_tr(&b, "<h2>", "Ultimi video dei tuoi canali", "</h2><ul>");
    for (i = 0; i < yt_home_n; i++) yt_li(&b, yt_home_it[i].id, yt_home_it[i].title, yt_home_it[i].by, yt_home_it[i].date, yt_home_it[i].views);
    sb_add(&b, "</ul>");
    if (!yt_home_n) sb_add(&b, "<p>Nessun feed ha risposto. Controlla la connessione o i canali in NOTZILLA.INI.</p>");
    sb_add(&b, "<p><small>Letti dai feed RSS di YouTube, senza JavaScript. I canali si scelgono in NOTZILLA.INI, "
               "sezione [YouTube], chiave Canali= (id che iniziano con UC, separati da virgole); l'id compare "
               "in fondo alla pagina di ogni canale aperta con NotZilla.</small></p></body></html>");
    if (yt_home_n) snprintf(x->thumb_url, sizeof x->thumb_url, "https://i.ytimg.com/vi/%s/mqdefault.jpg", yt_home_it[0].id);
    *len = b.n;
    return b.s;
}

/* @handle page: find the channel id, then ask for its feed */
static int yt_find_channel_id(const char *s, const char *e, char *out, size_t cap)
{
    static const char *const marks[] = { "videos.xml?channel_id=", "\"externalId\":\"", "/channel/UC",
                                         "\"channelId\":\"", "\"browseId\":\"", "channelId\\x22:\\x22", "browseId\\x22:\\x22" };
    size_t i;
    for (i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        const char *p = s;
        while ((p = strstr(p, marks[i])) != NULL && p < e) {
            const char *v = p + strlen(marks[i]);
            if (marks[i][1] == 'c' && marks[i][0] == '/') v -= 2;         /* "/channel/UC": keep "UC" */
            if (v + 24 <= e && v[0] == 'U' && v[1] == 'C') {
                size_t k;
                for (k = 2; k < 24; k++) {
                    char c = v[k];
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) break;
                }
                if (k == 24 && cap > 24) { memcpy(out, v, 24); out[24] = 0; return 1; }
            }
            p = v;
        }
    }
    return 0;
}

/* video page from the <meta> tags (+ ytInitialPlayerResponse / related if readable) */
static char *yt_og_page(ex_state *x, size_t *len, const char *id, const char *js, size_t jsn)
{
    sbuf b = { 0 };
    const char *s = x->buf, *e = x->buf + x->n, *v;
    char title[600], img[400], by[200], views[64], date[64], vtxt[100], d[32];
    char *desc = (char *)malloc(8192);
    yt_id ids[MAX_ITEMS * 2];
    int nids = 0, items = 0;
    if (!desc) return NULL;
    html_meta(s, e, "og:title", title, sizeof title);
    if (!title[0]) html_meta(s, e, "title", title, sizeof title);
    if (!title[0] && (v = js_find(s, e, "videoDetails")) != NULL) js_str(js_get(v, e, "title"), e, title, sizeof title);
    if (!title[0]) { free(desc); return NULL; }
    desc[0] = 0;
    if ((v = js_find(s, e, "shortDescription")) != NULL) js_str(v, e, desc, 8192);          /* full text */
    if (!desc[0]) html_meta(s, e, "og:description", desc, 8192);
    if (!desc[0]) html_meta(s, e, "description", desc, 8192);
    html_meta(s, e, "og:image", img, sizeof img);
    by[0] = views[0] = date[0] = 0;
    if ((v = js_find(s, e, "videoDetails")) != NULL) {
        js_str(js_get(v, e, "author"), e, by, sizeof by);
        js_str(js_get(v, e, "viewCount"), e, views, sizeof views);
    }
    if (!by[0]) {
        const char *a = strstr(s, "itemprop=\"author\"");
        if (a && a < e) { const char *l = strstr(a, "itemprop=\"name\""); if (l && l < e && l - a < 400) {
            const char *t = l; while (t > s && *t != '<') t--; xml_attr(t, e, "content", by, sizeof by); } }
    }
    if (!views[0]) html_meta(s, e, "interactionCount", views, sizeof views);
    if (!html_meta(s, e, "datePublished", date, sizeof date)) html_meta(s, e, "uploadDate", date, sizeof date);
    if ((v = js_find(s, e, "publishDate")) != NULL && !date[0]) js_str(v, e, date, sizeof date);

    snprintf(x->title, sizeof x->title, "%s", title);
    sb_add(&b, "<html><head><title>"); sb_esc(&b, title, 0); sb_add(&b, " - YouTube</title></head><body><h1>");
    sb_esc(&b, title, 0); sb_add(&b, "</h1><p><b>"); sb_esc(&b, by[0] ? by : "YouTube", 0); sb_add(&b, "</b>");
    if (views[0]) { fmt_views(views, vtxt, sizeof vtxt); sb_add(&b, " &middot; "); sb_esc(&b, vtxt, 0); }
    if (date[0]) { fmt_iso_date(date, d, sizeof d); sb_add(&b, " &middot; "); sb_esc(&b, d, 0); }
    sb_add(&b, "</p><p><a href=\"nzvideo:"); sb_add(&b, id);
    sb_tr(&b, "\"><b>", "&gt;&gt; Guarda il video qui (NotZilla Video)", "</b></a></p>");
    sb_tr(&b, "<p>", "Oppure inquadra il QR Code per guardarlo sul telefono. ID video: ", "<b>");
    sb_add(&b, id); sb_add(&b, "</b></p>");
    if (desc[0]) { utf8_truncate(desc, 4000); sb_tr(&b, "<h2>", "Descrizione", "</h2><p>"); sb_esc(&b, desc, 1); sb_add(&b, "</p>"); }
    seen_id(ids, &nids, id);
    if (js) {
        sbuf r = { 0 };
        items = yt_lists(&r, js, js + jsn, ids, &nids);
        if (items) { sb_tr(&b, "<h2>", "Video correlati", "</h2><ul>"); sb_add_n(&b, r.s, r.n); sb_add(&b, "</ul>"); }
        free(r.s);
    }
    yta_form(&b, "");
    sb_add(&b, "</body></html>");
    free(desc);
    /* thumbnail: the og:image, in the light 320x180 size */
    if (img[0] && strstr(img, "ytimg.com/vi")) {
        char *q = strstr(img, "default");
        while (q && q > img && q[-1] != '/') q--;
        if (q && strlen(q) < 40) { *q = 0; strncat(img, "mqdefault.jpg", sizeof img - strlen(img) - 1); }
        if (!strncmp(img, "http://", 7)) memmove(img + 8, img + 7, strlen(img + 7) + 1), memcpy(img, "https://", 8);
        snprintf(x->thumb_url, sizeof x->thumb_url, "%s", img);
    } else snprintf(x->thumb_url, sizeof x->thumb_url, "https://i.ytimg.com/vi/%s/mqdefault.jpg", id);
    snprintf(x->qr_url, sizeof x->qr_url, "https://youtu.be/%s", id);
    *len = b.n;
    return b.s;
}

static char *yt_direct_build(ex_state *x, size_t *len)
{
    char arg[600], *js, *r = NULL;
    size_t jsn = 0;
    int k = yt_kind(x->url, arg, sizeof arg);
    x->next_url[0] = 0;
    if (k == 'h') return yt_home_page(x, len);
    if (!x->buf || !x->n) return NULL;
    if (strstr(x->buf, "<feed") && (k == 'C' || k == 'U' || k == 'P' || k == 'H')) return yt_feed_page(x, len, k, arg);
    if (k == 'C' || k == 'U' || k == 'P') return NULL;            /* feed refused */
    if (k == 'H') {
        char id[32];
        if (yt_find_channel_id(x->buf, x->buf + x->n, id, sizeof id))
            snprintf(x->next_url, sizeof x->next_url, "https://www.youtube.com/feeds/videos.xml?channel_id=%s", id);
        return NULL;
    }
    js = yt_decode_initial(x->buf, x->buf + x->n, &jsn);
    if (k == 'v') {
        const char *src = js ? js : x->buf;
        size_t srcn = js ? jsn : x->n;
        if (js_find(src, src + srcn, "videoPrimaryInfoRenderer")) {       /* desktop data: richest page */
            char *ob = x->buf; size_t on = x->n;
            if (js) { x->buf = js; x->n = jsn; }
            r = yt_build(x, len);
            if (js) { x->buf = ob; x->n = on; }
        }
        if (!r) {
            const char *d = js ? js : strstr(x->buf, "ytInitialData");
            r = yt_og_page(x, len, arg, d, d ? (js ? jsn : (size_t)(x->buf + x->n - d)) : 0);
        }
    } else {                                                             /* search */
        char *ob = x->buf; size_t on = x->n;
        if (js) { x->buf = js; x->n = jsn; }
        r = yt_build(x, len);
        if (js) { x->buf = ob; x->n = on; }
    }
    free(js);
    return r;
}

/* ------------------------------------------------------------------ */
/* Emergency text extraction for JavaScript-only pages                 */
/* ------------------------------------------------------------------ */
static int tag_is(const char *t, const char *e, const char *name)
{
    size_t n = strlen(name), i;
    if (t + n + 1 >= e) return 0;
    for (i = 0; i < n; i++) {
        char c = t[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != name[i]) return 0;
    }
    return t[n] == '>' || t[n] == ' ' || t[n] == '/' || t[n] == '\n' || t[n] == '\t' || t[n] == '\r';
}

/* text up to the closing tag of `name`, tags stripped, entities decoded */
static const char *grab_text(const char *p, const char *e, const char *name, char *out, size_t cap)
{
    size_t o = 0, nl = strlen(name);
    int sp = 0;
    while (p < e) {
        if (*p == '<') {
            if (p + 1 < e && p[1] == '/' && tag_is(p + 2, e, name)) break;
            if (tag_is(p + 1, e, "script") || tag_is(p + 1, e, "style")) {      /* skip */
                const char *c = p + 1;
                const char *end = strstr(c, tag_is(p + 1, e, "script") ? "</script" : "</style");
                if (!end || end > e) end = e;
                p = end;
                continue;
            }
            /* block-level openers end the text too (missing </p>) */
            if (nl == 1 && (tag_is(p + 1, e, "p") || tag_is(p + 1, e, "div") || tag_is(p + 1, e, "h1") ||
                            tag_is(p + 1, e, "h2") || tag_is(p + 1, e, "ul"))) break;
            while (p < e && *p != '>') p++;
            if (o && !sp && o + 1 < cap) { out[o++] = ' '; sp = 1; }
            p++;
            continue;
        }
        if (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') {
            if (o && !sp && o + 1 < cap) { out[o++] = ' '; sp = 1; }
        } else if (o + 1 < cap) { out[o++] = *p; sp = 0; }
        p++;
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
    xml_unescape(out);
    return p;
}

static unsigned str_hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

char *ex_text_rescue(const char *html, size_t n, const char *url, size_t *len)
{
    static const char *const blocks[] = { "h1", "h2", "h3", "h4", "p", "li", "blockquote", "dd", "figcaption", "pre", NULL };
    const char *p = html, *e = html + n;
    sbuf b = { 0 }, links = { 0 };
    char *t = (char *)malloc(16384), title[512], desc[1024];
    unsigned seen[600];
    int nseen = 0, nblocks = 0, nlinks = 0, chars = 0;
    if (!t || !html) { free(t); return NULL; }
    title[0] = desc[0] = 0;
    {   /* <title> and the description meta */
        const char *tt = html;
        while ((tt = (const char *)memchr(tt, '<', (size_t)(e - tt))) != NULL && !tag_is(tt + 1, e, "title")) tt++;
        if (tt) { const char *gt = memchr(tt, '>', (size_t)(e - tt)); if (gt) grab_text(gt + 1, e, "title", title, sizeof title); }
        if (!html_meta(html, e, "og:title", t, 512) || !t[0]) t[0] = 0;
        if (!title[0] && t[0]) snprintf(title, sizeof title, "%s", t);
        if (!html_meta(html, e, "og:description", desc, sizeof desc)) html_meta(html, e, "description", desc, sizeof desc);
    }
    sb_add(&b, "<html><head><title>");
    sb_esc(&b, title[0] ? title : "Pagina", 0);
    sb_tr(&b, "</title></head><body><p><small><b>", "Modalit&agrave; Lettura Testo", "</b>");
    sb_tr(&b, "", ": questo sito costruisce la pagina con JavaScript, che NotZilla non esegue. Questo &egrave; il testo trovato nel codice della pagina.", "</small></p>");
    if (title[0]) { sb_add(&b, "<h1>"); sb_esc(&b, title, 0); sb_add(&b, "</h1>"); seen[nseen++] = str_hash(title); }
    if (desc[0]) { sb_add(&b, "<p><i>"); sb_esc(&b, desc, 0); sb_add(&b, "</i></p>"); seen[nseen++] = str_hash(desc); chars += (int)strlen(desc); }

    while (p < e && b.n < 400u * 1024u) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(e - p));
        int k;
        if (!lt) break;
        p = lt + 1;
        if (tag_is(p, e, "script")) {
            const char *gt = memchr(p, '>', (size_t)(e - p)), *end = strstr(p, "</script");
            if (!end || end > e) end = e;
            /* JSON-LD: headline / description / articleBody */
            if (gt && end > gt && (size_t)(gt - p) < 400) {
                char head[400];
                memcpy(head, p, (size_t)(gt - p)); head[gt - p] = 0;
                if (strstr(head, "ld+json")) {
                    static const char *const keys[] = { "headline", "articleBody", "description", "text", NULL };
                    int j;
                    for (j = 0; keys[j]; j++) {
                        const char *v = js_find(gt + 1, end, keys[j]);
                        if (v && *v == '"' && js_str(v, end, t, 16384) > 20) {
                            unsigned h = str_hash(t);
                            int s2, dup = 0;
                            for (s2 = 0; s2 < nseen; s2++) if (seen[s2] == h) dup = 1;
                            if (dup) continue;
                            if (nseen < 600) seen[nseen++] = h;
                            utf8_truncate(t, 12000);
                            sb_add(&b, j == 0 ? "<h2>" : "<p>"); sb_esc(&b, t, 1); sb_add(&b, j == 0 ? "</h2>" : "</p>");
                            chars += (int)strlen(t); nblocks++;
                        }
                    }
                }
            }
            p = end;
            continue;
        }
        if (tag_is(p, e, "style") || tag_is(p, e, "svg") || tag_is(p, e, "template")) {
            const char *end = strstr(p, tag_is(p, e, "style") ? "</style" : tag_is(p, e, "svg") ? "</svg" : "</template");
            p = end && end < e ? end : e;
            continue;
        }
        if (tag_is(p, e, "a") && nlinks < 150) {
            char href[600];
            const char *gt = memchr(p, '>', (size_t)(e - p));
            if (!gt) break;
            xml_attr(lt, e, "href", href, sizeof href);
            grab_text(gt + 1, e, "a", t, 300);
            if (href[0] && href[0] != '#' && strncmp(href, "javascript:", 11) && strlen(t) >= 2) {
                unsigned h = str_hash(href) ^ 0x5bd1e995u;
                int s2, dup = 0;
                for (s2 = 0; s2 < nseen; s2++) if (seen[s2] == h) dup = 1;
                if (!dup) {
                    if (nseen < 600) seen[nseen++] = h;
                    sb_add(&links, "<li>"); sb_link(&links, href, t); sb_add(&links, "</li>");
                    nlinks++;
                }
            }
            continue;
        }
        for (k = 0; blocks[k]; k++) if (tag_is(p, e, blocks[k])) break;
        if (blocks[k]) {
            const char *gt = memchr(p, '>', (size_t)(e - p));
            size_t tl;
            if (!gt) break;
            if (k >= 4 && k != 5) {                                   /* p, blockquote, ...: text */
            }
            grab_text(gt + 1, e, blocks[k], t, 16384);
            tl = strlen(t);
            if (tl >= (k < 4 ? 2u : 3u)) {
                unsigned h = str_hash(t);
                int s2, dup = 0;
                for (s2 = 0; s2 < nseen; s2++) if (seen[s2] == h) dup = 1;
                if (!dup) {
                    if (nseen < 600) seen[nseen++] = h;
                    utf8_truncate(t, 8000);
                    if (k < 4) { char o[8]; snprintf(o, sizeof o, "<h%d>", k + 1 < 2 ? 2 : k + 1); sb_add(&b, o); }
                    else sb_add(&b, k == 5 ? "<p>&middot; " : "<p>");
                    sb_esc(&b, t, 0);
                    if (k < 4) { char o[8]; snprintf(o, sizeof o, "</h%d>", k + 1 < 2 ? 2 : k + 1); sb_add(&b, o); }
                    else sb_add(&b, "</p>");
                    chars += (int)tl; nblocks++;
                }
            }
            /* li / p may contain links: keep scanning inside */
            p = gt + 1;
        }
    }
    free(t);
    if (chars < 40 && nlinks < 3) { free(b.s); free(links.s); return NULL; }
    if (nlinks) { sb_tr(&b, "<h2>", "Collegamenti nella pagina", "</h2><ul>"); sb_add_n(&b, links.s, links.n); sb_add(&b, "</ul>"); }
    free(links.s);
    sb_tr(&b, "<p><small>", "Indirizzo originale: ", ""); sb_esc(&b, url, 0); sb_add(&b, "</small></p></body></html>");
    *len = b.n;
    return b.s;
}


/* ------------------------------------------------------------------ */
/* PeerTube (any instance, Sepia Search) and archive.org: JSON APIs     */
/* ------------------------------------------------------------------ */
#define PT_MAX_HOSTS 48
static char pt_hosts[PT_MAX_HOSTS][80] = { "framatube.org", "peertube.uno", "video.linux.it" };
static int  pt_nhosts = 3, pt_next = 3;

static int pt_known(const char *h)
{
    int i;
    for (i = 0; i < pt_nhosts; i++) if (!strcmp(pt_hosts[i], h)) return 1;
    return 0;
}

/* a PeerTube video seen in a list: its host is a PeerTube instance */
static void pt_remember(const char *url)
{
    url_parts u;
    if (!url_parse(url, &u) || !u.host[0] || strlen(u.host) >= sizeof pt_hosts[0] || pt_known(u.host)) return;
    if (pt_next >= PT_MAX_HOSTS) pt_next = 3;                 /* keep the built-in ones */
    snprintf(pt_hosts[pt_next++], sizeof pt_hosts[0], "%s", u.host);
    if (pt_nhosts < pt_next) pt_nhosts = pt_next;
}

/* shortUUID (base58, 20-22 characters) or a UUID */
static int pt_id_ok(const char *p, size_t n)
{
    size_t i;
    if (n == 36) {
        for (i = 0; i < n; i++)
            if ((i == 8 || i == 13 || i == 18 || i == 23) ? p[i] != '-' : !isxdigit((unsigned char)p[i])) return 0;
        return 1;
    }
    if (n < 20 || n > 22) return 0;
    for (i = 0; i < n; i++) if (!isalnum((unsigned char)p[i])) return 0;
    return 1;
}

static int pt_name_ok(const char *p, size_t n)
{
    size_t i;
    if (!n || n > 120) return 0;
    for (i = 0; i < n; i++)
        if (!isalnum((unsigned char)p[i]) && !strchr("_.-@", p[i])) return 0;
    return 1;
}

/* S = Sepia Search, v = video, p = playlist, c = channel, a = account,
 * s = search on an instance, h = an instance's recent videos; 0 = not PeerTube */
static int pt_kind(const char *url, char *host, size_t hcap, char *arg, size_t acap)
{
    url_parts u;
    const char *p;
    size_t n;
    arg[0] = 0;
    if (!url_parse(url, &u) || (strcmp(u.scheme, "https") && strcmp(u.scheme, "http"))) return 0;
    snprintf(host, hcap, "%s", u.host);
    if (!strcmp(u.host, "search.joinpeertube.org") || !strcmp(u.host, "sepiasearch.org")) {
        url_param(url, "search", arg, acap);
        return 'S';
    }
    p = u.path;
    if (!strncmp(p, "/w/p/", 5) || !strncmp(p, "/videos/watch/playlist/", 23)) {
        p += p[1] == 'w' ? 5 : 23;
        n = strcspn(p, "/?#");
        if (!pt_id_ok(p, n) || n >= acap) return 0;
        memcpy(arg, p, n); arg[n] = 0;
        return 'p';
    }
    if (!strncmp(p, "/videos/watch/", 14) || !strncmp(p, "/w/", 3)) {
        p += p[1] == 'w' ? 3 : 14;
        n = strcspn(p, "/?#");
        if (!pt_id_ok(p, n) || n >= acap) return 0;
        memcpy(arg, p, n); arg[n] = 0;
        return 'v';
    }
    if (!strncmp(p, "/video-channels/", 16) || (pt_known(u.host) && !strncmp(p, "/c/", 3))) {
        p += p[1] == 'c' ? 3 : 16;
        n = strcspn(p, "/?#");
        if (!pt_name_ok(p, n) || n >= acap) return 0;
        memcpy(arg, p, n); arg[n] = 0;
        return 'c';
    }
    if (!pt_known(u.host)) return 0;
    if (!strncmp(p, "/a/", 3) || !strncmp(p, "/accounts/", 10)) {
        p += p[1] == 'a' && p[2] == '/' ? 3 : 10;
        n = strcspn(p, "/?#");
        if (!pt_name_ok(p, n) || n >= acap) return 0;
        memcpy(arg, p, n); arg[n] = 0;
        return 'a';
    }
    if (!strncmp(p, "/search", 7)) { url_param(url, "search", arg, acap); return 's'; }
    if (!strcmp(p, "/") || !strncmp(p, "/home", 5) || !strncmp(p, "/videos/", 8)) return 'h';
    return 0;
}

static int pt_request_url(const char *url, char *out, size_t cap)
{
    char host[256], arg[600];
    switch (pt_kind(url, host, sizeof host, arg, sizeof arg)) {
    case 'S':
        if (arg[0]) snprintf(out, cap, "https://%s/api/v1/search/videos?search=%s&count=30&nsfw=false", host, arg);
        else snprintf(out, cap, "https://%s/api/v1/search/videos?count=30&sort=-publishedAt&nsfw=false", host);
        return 1;
    case 'v': snprintf(out, cap, "https://%s/api/v1/videos/%s", host, arg); return 1;
    case 'p': snprintf(out, cap, "https://%s/api/v1/video-playlists/%s/videos?count=50", host, arg); return 1;
    case 'c': snprintf(out, cap, "https://%s/api/v1/video-channels/%s/videos?count=30&sort=-publishedAt", host, arg); return 1;
    case 'a': snprintf(out, cap, "https://%s/api/v1/accounts/%s/videos?count=30&sort=-publishedAt", host, arg); return 1;
    case 's': snprintf(out, cap, "https://%s/api/v1/search/videos?search=%s&count=30", host, arg); return 1;
    case 'h': snprintf(out, cap, "https://%s/api/v1/videos?count=30&sort=-publishedAt&isLocal=true", host); return 1;
    }
    return 0;
}

/* "abc%20d+e" -> "abc d e" (search words shown on the page) */
static void q_decode(const char *in, char *out, size_t cap)
{
    size_t i, o = 0;
    for (i = 0; in[i] && o + 1 < cap; i++) {
        if (in[i] == '+') out[o++] = ' ';
        else if (in[i] == '%' && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char h[3] = { in[i + 1], in[i + 2], 0 };
            out[o++] = (char)strtol(h, NULL, 16); i += 2;
        } else out[o++] = in[i];
    }
    out[o] = 0;
}

/* percent-encode for a URL path or query (keeps / when path) */
static void pct_encode(const char *in, char *out, size_t cap, int path)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c) || strchr("-_.~", c) || (path && c == '/')) out[o++] = (char)c;
        else { out[o++] = '%'; out[o++] = hex[c >> 4]; out[o++] = hex[c & 15]; }
    }
    out[o] = 0;
}

static int ends_ci(const char *s, const char *suf)
{
    size_t n = strlen(s), k = strlen(suf), i;
    if (n < k) return 0;
    for (i = 0; i < k; i++) if (tolower((unsigned char)s[n - k + i]) != suf[i]) return 0;
    return 1;
}

static void js_path_str(const char *o, const char *e, const char *path, char *out, size_t cap)
{
    const char *v = js_path(o, e, path);
    out[0] = 0;
    if (v) js_scalar(v, e, out, cap);
    if (!strcmp(out, "null")) out[0] = 0;
}

static void pt_form(sbuf *b, const char *q)
{
    sb_add(b, "<form action=\"https://sepiasearch.org/search\" method=\"get\"><p>");
    sb_add(b, TH("Cerca video su PeerTube: "));
    sb_add(b, "<input type=\"text\" name=\"search\" size=\"32\" value=\"");
    sb_esc(b, q, 0);
    sb_tr(b, "\"> <input type=\"submit\" value=\"", "Cerca", "\"></p></form>");
}

/* one video of a PeerTube list (search, channel, instance) */
static int pt_item(sbuf *b, const char *o, const char *e, const char *apihost, int sepia)
{
    char name[600], url[600], uuid[64], tmp[64], dur[32], views[64], when[40], by[200], tp[400], thumb[700];
    url_parts u;
    js_get_str(o, e, "name", name, sizeof name);
    js_get_str(o, e, "url", url, sizeof url);
    js_get_str(o, e, "uuid", uuid, sizeof uuid);
    if (!name[0]) return 0;
    if (!url[0] && uuid[0]) snprintf(url, sizeof url, "https://%s/videos/watch/%s", apihost, uuid);
    if (strncmp(url, "https://", 8) && strncmp(url, "http://", 7)) return 0;
    pt_remember(url);
    js_get_str(o, e, "duration", tmp, sizeof tmp);
    fmt_duration(atol(tmp), dur, sizeof dur);
    js_get_str(o, e, "views", tmp, sizeof tmp);
    if (tmp[0]) fmt_views(tmp, views, sizeof views); else views[0] = 0;
    js_get_str(o, e, "publishedAt", tmp, sizeof tmp);
    fmt_iso_date(tmp, when, sizeof when);
    js_path_str(o, e, "channel.displayName", by, sizeof by);
    if (!by[0]) js_path_str(o, e, "account.displayName", by, sizeof by);
    /* thumbnail: a JPEG/PNG only (stb_image has no WebP) */
    thumb[0] = 0;
    js_get_str(o, e, "thumbnailPath", tp, sizeof tp);
    if (tp[0] == '/' && (ends_ci(tp, ".jpg") || ends_ci(tp, ".jpeg") || ends_ci(tp, ".png")))
        snprintf(thumb, sizeof thumb, "https://%s%s", sepia && url_parse(url, &u) ? u.host : apihost, tp);
    sb_add(b, "<table cellpadding=\"3\" cellspacing=\"0\"><tr><td valign=\"top\" width=\"124\">");
    if (thumb[0]) {
        sb_add(b, "<a href=\""); sb_esc(b, url, 0); sb_add(b, "\"><img src=\""); sb_esc(b, thumb, 0);
        sb_add(b, "\" width=\"120\" height=\"68\" alt=\"\"></a>");
    }
    sb_add(b, "</td><td valign=\"top\"><a href=\""); sb_esc(b, url, 0); sb_add(b, "\"><b>"); sb_esc(b, name, 0);
    sb_add(b, "</b></a><br><small>");
    if (by[0]) sb_esc(b, by, 0);
    if (dur[0]) { sb_add(b, " &middot; "); sb_add(b, dur); }
    if (views[0]) { sb_add(b, " &middot; "); sb_esc(b, views, 0); }
    if (when[0]) { sb_add(b, " &middot; "); sb_esc(b, when, 0); }
    if (url_parse(url, &u)) { sb_add(b, " &middot; "); sb_esc(b, u.host, 0); }
    sb_add(b, "</small></td></tr></table>");
    return 1;
}

typedef struct { char url[600], dl[600]; long res; double size; int audio, video, hls; } pt_file;

static int pt_files(const char *arr, const char *e, pt_file *f, int n, int max, int hls)
{
    const char *el;
    int i;
    char tmp[64];
    for (i = 0; arr && (el = js_at(arr, e, i)) != NULL && n < max; i++) {
        pt_file *x = &f[n];
        if (*js_ws(el, e) != '{') continue;
        memset(x, 0, sizeof *x);
        js_get_str(el, e, "fileUrl", x->url, sizeof x->url);
        js_get_str(el, e, "fileDownloadUrl", x->dl, sizeof x->dl);
        if (strncmp(x->url, "https://", 8) && strncmp(x->url, "http://", 7)) continue;
        js_path_str(el, e, "resolution.id", tmp, sizeof tmp);
        x->res = atol(tmp);
        js_get_str(el, e, "size", tmp, sizeof tmp);
        x->size = atof(tmp);
        js_get_str(el, e, "hasAudio", tmp, sizeof tmp);
        x->audio = strcmp(tmp, "false") != 0;
        js_get_str(el, e, "hasVideo", tmp, sizeof tmp);
        x->video = tmp[0] ? strcmp(tmp, "false") != 0 : x->res > 0;
        x->hls = hls;
        n++;
    }
    return n;
}

/* the file the player gets: video with sound, small (240p-360p for a Pentium II), plain MP4 first */
static long pt_score(const pt_file *f)
{
    long s = f->res >= 240 ? f->res : 2000 - f->res;
    if (!f->audio) s += 100000;
    return s * 2 + f->hls;
}

static void nzmp4_link(sbuf *b, const char *url, const char *title, double secs, const char *label)
{
    char t[700], h[2400];
    pct_encode(title, t, sizeof t, 0);
    snprintf(h, sizeof h, "nzmp4:%s#t=%s&d=%.0f", url, t, secs);
    sb_add(b, "<p><a href=\""); sb_esc(b, h, 0); sb_add(b, "\"><b>&gt;&gt; ");
    sb_add(b, TH(label)); sb_add(b, "</b></a>");
}

static char *pt_video_page(ex_state *x, sbuf *b, const char *r, const char *e, const char *host)
{
    char name[600], url[600], by[200], chan_url[600], acc[200], tmp[64], dur[32], views[64], when[40], prev[400];
    pt_file *fl = (pt_file *)malloc(24 * sizeof *fl);
    char *desc = (char *)malloc(8192);
    const char *sp, *el;
    int nf = 0, i, best = -1;
    double secs;
    if (!fl || !desc) { free(fl); free(desc); return NULL; }
    js_get_str(r, e, "name", name, sizeof name);
    js_get_str(r, e, "url", url, sizeof url);
    js_path_str(r, e, "channel.displayName", by, sizeof by);
    js_path_str(r, e, "channel.url", chan_url, sizeof chan_url);
    js_path_str(r, e, "account.displayName", acc, sizeof acc);
    js_get_str(r, e, "duration", tmp, sizeof tmp);
    secs = atof(tmp);
    fmt_duration((long)secs, dur, sizeof dur);
    js_get_str(r, e, "views", tmp, sizeof tmp);
    if (tmp[0]) fmt_views(tmp, views, sizeof views); else views[0] = 0;
    js_get_str(r, e, "publishedAt", tmp, sizeof tmp);
    fmt_iso_date(tmp, when, sizeof when);
    js_get_str(r, e, "description", desc, 8192);
    if (!desc[0]) js_get_str(r, e, "truncatedDescription", desc, 8192);
    utf8_truncate(desc, 4000);
    js_get_str(r, e, "previewPath", prev, sizeof prev);
    if (!url[0]) snprintf(url, sizeof url, "%s", x->url);
    pt_remember(url);
    nf = pt_files(js_get(r, e, "files"), e, fl, 0, 24, 0);
    if ((sp = js_get(r, e, "streamingPlaylists")) != NULL)
        for (i = 0; (el = js_at(sp, e, i)) != NULL && nf < 24; i++)
            if (*js_ws(el, e) == '{') nf = pt_files(js_get(el, e, "files"), e, fl, nf, 24, 1);
    for (i = 0; i < nf; i++)
        if (fl[i].video && (best < 0 || pt_score(&fl[i]) < pt_score(&fl[best]))) best = i;

    snprintf(x->title, sizeof x->title, "%s", name[0] ? name : "PeerTube");
    sb_add(b, "<html><head><title>"); sb_esc(b, x->title, 0); sb_add(b, " - PeerTube</title></head><body>");
    pt_form(b, "");
    sb_add(b, "<h1>"); sb_esc(b, x->title, 0); sb_add(b, "</h1><p>");
    if (by[0] && chan_url[0]) { sb_add(b, "<b>"); sb_link(b, chan_url, by); sb_add(b, "</b>"); }
    else if (by[0] || acc[0]) { sb_add(b, "<b>"); sb_esc(b, by[0] ? by : acc, 0); sb_add(b, "</b>"); }
    if (dur[0]) { sb_add(b, " &middot; "); sb_add(b, dur); }
    if (views[0]) { sb_add(b, " &middot; "); sb_esc(b, views, 0); }
    if (when[0]) { sb_add(b, " &middot; "); sb_esc(b, when, 0); }
    sb_add(b, "</p>");
    if (best >= 0) {
        nzmp4_link(b, fl[best].url, x->title, secs, "Guarda il video qui (NotZilla Video)");
        snprintf(tmp, sizeof tmp, " (%ldp", fl[best].res); sb_add(b, tmp);
        if (fl[best].size > 0) { snprintf(tmp, sizeof tmp, ", %.1f MB", fl[best].size / 1048576.0); sb_add(b, tmp); }
        sb_add(b, ")");
        if (!fl[best].audio) sb_tr(b, "<br><small>", "Senza audio: questa istanza tiene l'audio in un file separato.", "</small>");
        sb_add(b, "</p>");
    } else
        sb_tr(b, "<p><b>", "Nessun file video scaricabile (diretta, video privato o istanza che non li offre).", "</b></p>");
    if (nf) {
        sb_tr(b, "<p>", "Scarica il file MP4:", "");
        for (i = 0; i < nf; i++) {
            char label[64];
            if (fl[i].res > 0) snprintf(label, sizeof label, "%ldp%s", fl[i].res, fl[i].hls ? " (HLS)" : "");
            else snprintf(label, sizeof label, "%s", TH("solo audio"));
            sb_add(b, i ? " &middot; " : " ");
            sb_link(b, fl[i].dl[0] ? fl[i].dl : fl[i].url, label);
            if (fl[i].size > 0) { snprintf(tmp, sizeof tmp, " (%.1f MB)", fl[i].size / 1048576.0); sb_add(b, tmp); }
        }
        sb_add(b, "</p>");
    }
    if (desc[0]) { sb_tr(b, "<h2>", "Descrizione", "</h2><p>"); sb_esc(b, desc, 1); sb_add(b, "</p>"); }
    sb_tr(b, "<p><small>", "Pagina originale: ", ""); sb_link(b, url, url); sb_add(b, "</small></p></body></html>");
    if (prev[0] == '/') snprintf(x->thumb_url, sizeof x->thumb_url, "https://%s%s", host, prev);
    snprintf(x->qr_url, sizeof x->qr_url, "%s", url);
    free(fl); free(desc);
    return b->s;
}

static char *pt_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    const char *e = x->buf + x->n, *r = js_ws(x->buf, e), *arr, *el;
    char host[256], arg[600], q[600], err[300];
    int kind = pt_kind(x->url, host, sizeof host, arg, sizeof arg), i, items = 0;
    x->utf8 = 1;
    err[0] = 0;
    if (!r || r >= e || *r != '{') return NULL;
    js_get_str(r, e, "error", err, sizeof err);
    if (!err[0]) js_get_str(r, e, "detail", err, sizeof err);
    if (kind == 'v' && !err[0] && js_get(r, e, "name")) {
        if (!pt_video_page(x, &b, r, e, host)) return NULL;
    } else if ((arr = js_get(r, e, "data")) != NULL && *js_ws(arr, e) == '[') {
        const char *what = kind == 'S' || kind == 's' ? "Ricerca PeerTube" : kind == 'c' ? "Canale PeerTube"
                         : kind == 'a' ? "Account PeerTube" : kind == 'p' ? "Playlist PeerTube" : "Video recenti";
        q[0] = 0;
        if (kind == 'S' || kind == 's') q_decode(arg, q, sizeof q);
        snprintf(x->title, sizeof x->title, "%s", TH(what));
        sb_add(&b, "<html><head><title>"); sb_esc(&b, x->title, 0); sb_add(&b, "</title></head><body><h1>");
        sb_esc(&b, x->title, 0);
        if ((kind == 'S' || kind == 's') && q[0]) { sb_add(&b, ": &quot;"); sb_esc(&b, q, 0); sb_add(&b, "&quot;"); }
        else if (kind != 'S') { sb_add(&b, " &middot; "); sb_esc(&b, kind == 'c' || kind == 'a' ? arg : host, 0); }
        sb_add(&b, "</h1>");
        pt_form(&b, q);
        for (i = 0; (el = js_at(arr, e, i)) != NULL && items < MAX_ITEMS; i++) {
            const char *v = el;
            if (*js_ws(el, e) != '{') continue;
            if (kind == 'p' && js_get(el, e, "video")) v = js_get(el, e, "video");     /* playlist element */
            items += pt_item(&b, v, e, host, kind == 'S');
        }
        if (!items) sb_tr(&b, "<p>", "Nessun video trovato.", "</p>");
        sb_add(&b, "<p><small>");
        sb_add(&b, TH(kind == 'S' ? "Risultati da Sepia Search (motore di ricerca PeerTube di Framasoft)." : "Elenco fornito dall'istanza PeerTube."));
        sb_add(&b, "</small></p></body></html>");
    } else {
        snprintf(x->title, sizeof x->title, "PeerTube");
        sb_add(&b, "<html><head><title>PeerTube</title></head><body><h1>");
        sb_add(&b, TH("PeerTube non ha risposto"));
        sb_add(&b, "</h1><p>"); sb_esc(&b, host, 0);
        if (err[0]) { sb_add(&b, ": "); sb_esc(&b, err, 0); }
        sb_add(&b, "</p>");
        pt_form(&b, "");
        sb_add(&b, "</body></html>");
    }
    if (b.full) { free(b.s); return NULL; }
    *len = b.n;
    return b.s;
}

/* ---- archive.org ---- */
/* D = item (details), Q = search, H = home; 0 = not handled */
static int ia_kind(const char *url, char *arg, size_t acap)
{
    url_parts u;
    const char *p;
    size_t n;
    arg[0] = 0;
    if (!url_parse(url, &u) || (strcmp(u.host, "archive.org") && strcmp(u.host, "www.archive.org"))) return 0;
    p = u.path;
    if (!strncmp(p, "/details/", 9)) {
        p += 9;
        n = strcspn(p, "/?#");
        if (!n || n >= acap) return 0;
        memcpy(arg, p, n); arg[n] = 0;
        return 'D';
    }
    if (!strncmp(p, "/search", 7)) { url_param(url, "query", arg, acap); return 'Q'; }
    if (!strcmp(p, "/") || !p[0]) return 'H';
    return 0;
}

#define IA_FIELDS "&fl%5B%5D=identifier&fl%5B%5D=title&fl%5B%5D=mediatype&fl%5B%5D=creator&fl%5B%5D=year&fl%5B%5D=downloads&output=json"
static int ia_request_url(const char *url, char *out, size_t cap)
{
    char arg[600];
    switch (ia_kind(url, arg, sizeof arg)) {
    case 'D': snprintf(out, cap, "https://archive.org/metadata/%s", arg); return 1;
    case 'Q': snprintf(out, cap, "https://archive.org/advancedsearch.php?q=%s&rows=50%s", arg[0] ? arg : "mediatype%3Amovies", IA_FIELDS); return 1;
    case 'H': snprintf(out, cap, "https://archive.org/advancedsearch.php?q=mediatype%%3Amovies&sort%%5B%%5D=week+desc&rows=40%s", IA_FIELDS); return 1;
    }
    return 0;
}

/* string, number, or the first element of an array */
static void ia_field(const char *o, const char *e, const char *key, char *out, size_t cap)
{
    const char *v = js_get(o, e, key);
    out[0] = 0;
    if (v && *js_ws(v, e) == '[') v = js_at(v, e, 0);
    if (v) js_scalar(v, e, out, cap);
    if (!strcmp(out, "null")) out[0] = 0;
}

static void ia_form(sbuf *b, const char *q)
{
    sb_add(b, "<form action=\"https://archive.org/search\" method=\"get\"><p>");
    sb_add(b, TH("Cerca su archive.org: "));
    sb_add(b, "<input type=\"text\" name=\"query\" size=\"32\" value=\"");
    sb_esc(b, q, 0);
    sb_tr(b, "\"> <input type=\"submit\" value=\"", "Cerca", "\"></p></form>");
}

static const char *ia_media(const char *m)
{
    static const struct { const char *k, *it; } t[] = {
        { "movies", "video" }, { "audio", "audio" }, { "texts", "testi" }, { "image", "immagini" },
        { "software", "software" }, { "collection", "raccolta" }, { "etree", "concerti" }, { "data", "dati" } };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(m, t[i].k)) return TH(t[i].it);
    return m;
}

static double ia_length(const char *s)
{
    double v = 0;
    const char *c;
    if (!s[0]) return 0;
    if (!strchr(s, ':')) return atof(s);
    for (c = s; *c; c = strchr(c, ':') ? strchr(c, ':') + 1 : c + strlen(c)) v = v * 60 + atof(c);
    return v;
}

static char *ia_item_page(ex_state *x, sbuf *b, const char *r, const char *e, const char *id)
{
    const char *md = js_get(r, e, "metadata"), *files = js_get(r, e, "files"), *el;
    char title[600], creator[300], date[64], media[64], name[600], fmt[80], src[40], tmp[64], enc[1200], u[1500], len[40];
    char *desc = (char *)malloc(8192);
    int i, best = -1, shown = 0, best_h264 = 0;
    double best_size = 0, best_len = 0;
    char best_url[1500];
    if (!desc) return NULL;
    if (!md) { free(desc); return NULL; }
    ia_field(md, e, "title", title, sizeof title);
    ia_field(md, e, "creator", creator, sizeof creator);
    ia_field(md, e, "date", date, sizeof date);
    ia_field(md, e, "mediatype", media, sizeof media);
    ia_field(md, e, "description", desc, 8192);
    html_to_text(desc);
    utf8_truncate(desc, 4000);
    snprintf(x->title, sizeof x->title, "%s", title[0] ? title : id);
    sb_add(b, "<html><head><title>"); sb_esc(b, x->title, 0); sb_add(b, " - archive.org</title></head><body>");
    ia_form(b, "");
    sb_add(b, "<h1>"); sb_esc(b, x->title, 0); sb_add(b, "</h1><p>");
    if (creator[0]) { sb_add(b, "<b>"); sb_esc(b, creator, 0); sb_add(b, "</b> &middot; "); }
    if (date[0]) { sb_esc(b, date, 0); sb_add(b, " &middot; "); }
    sb_esc(b, ia_media(media), 0);
    sb_add(b, "</p>");
    /* the video for the player: the smallest H.264 MP4 (derivatives first; "512Kb MPEG4" is MPEG-4 part 2) */
    best_url[0] = 0;
    for (i = 0; files && (el = js_at(files, e, i)) != NULL; i++) {
        double size;
        int h264;
        if (*js_ws(el, e) != '{') continue;
        js_get_str(el, e, "name", name, sizeof name);
        js_get_str(el, e, "format", fmt, sizeof fmt);
        if (!ends_ci(name, ".mp4") || strstr(fmt, "512Kb")) continue;
        js_get_str(el, e, "size", tmp, sizeof tmp);
        size = atof(tmp);
        h264 = strstr(fmt, "h.264") != NULL || strstr(fmt, "H.264") != NULL;
        if (best < 0 || h264 > best_h264 || (h264 == best_h264 && size > 0 && size < best_size)) {
            best = i; best_h264 = h264; best_size = size;
            js_get_str(el, e, "length", len, sizeof len);
            best_len = ia_length(len);
            pct_encode(name, enc, sizeof enc, 1);
            snprintf(best_url, sizeof best_url, "https://archive.org/download/%s/%s", id, enc);
        }
    }
    if (best >= 0) {
        nzmp4_link(b, best_url, x->title, best_len, "Guarda il video qui (NotZilla Video)");
        if (best_size > 0) { snprintf(tmp, sizeof tmp, " (%.1f MB)", best_size / 1048576.0); sb_add(b, tmp); }
        sb_add(b, "</p>");
    }
    if (!strcmp(media, "collection")) {
        snprintf(u, sizeof u, "https://archive.org/search?query=collection%%3A%s", id);
        sb_add(b, "<p><b>"); sb_link(b, u, TH("Contenuti della raccolta")); sb_add(b, "</b></p>");
    }
    if (desc[0]) { sb_tr(b, "<h2>", "Descrizione", "</h2><p>"); sb_esc(b, desc, 1); sb_add(b, "</p>"); }
    /* the files (no metadata / thumbnails) */
    for (i = 0; files && (el = js_at(files, e, i)) != NULL && shown < 60; i++) {
        if (*js_ws(el, e) != '{') continue;
        js_get_str(el, e, "name", name, sizeof name);
        js_get_str(el, e, "format", fmt, sizeof fmt);
        js_get_str(el, e, "source", src, sizeof src);
        if (!name[0] || !strcmp(src, "metadata") || !strcmp(fmt, "Metadata") || !strcmp(fmt, "Thumbnail") || !strcmp(fmt, "Item Tile") ||
            !strcmp(fmt, "Spectrogram") || ends_ci(name, ".torrent")) continue;
        if (!shown++) sb_tr(b, "<h2>", "File", "</h2><ul>");
        pct_encode(name, enc, sizeof enc, 1);
        snprintf(u, sizeof u, "https://archive.org/download/%s/%s", id, enc);
        sb_add(b, "<li>"); sb_link(b, u, name);
        js_get_str(el, e, "size", tmp, sizeof tmp);
        sb_add(b, " <small>("); sb_esc(b, fmt, 0);
        if (atof(tmp) > 0) { snprintf(tmp, sizeof tmp, ", %.1f MB", atof(tmp) / 1048576.0); sb_add(b, tmp); }
        sb_add(b, ")</small></li>");
    }
    if (shown) sb_add(b, "</ul>");
    snprintf(u, sizeof u, "https://archive.org/details/%s", id);
    sb_tr(b, "<p><small>", "Pagina originale: ", ""); sb_link(b, u, u); sb_add(b, "</small></p></body></html>");
    snprintf(x->thumb_url, sizeof x->thumb_url, "https://archive.org/services/img/%s", id);
    snprintf(x->qr_url, sizeof x->qr_url, "%s", u);
    free(desc);
    return b->s;
}

static char *ia_build(ex_state *x, size_t *len)
{
    sbuf b = { 0 };
    const char *e = x->buf + x->n, *r = js_ws(x->buf, e), *docs, *el;
    char arg[600], q[600];
    int kind = ia_kind(x->url, arg, sizeof arg), i, items = 0;
    x->utf8 = 1;
    if (!r || r >= e || *r != '{') return NULL;
    if (kind == 'D') {
        if (!js_get(r, e, "metadata")) {                 /* {} = no such item */
            snprintf(x->title, sizeof x->title, "archive.org");
            sb_add(&b, "<html><head><title>archive.org</title></head><body><h1>");
            sb_add(&b, TH("Elemento non trovato su archive.org"));
            sb_add(&b, "</h1>");
            ia_form(&b, "");
            sb_add(&b, "</body></html>");
        } else if (!ia_item_page(x, &b, r, e, arg)) { free(b.s); return NULL; }
    } else if ((docs = js_path(r, e, "response.docs")) != NULL) {
        q_decode(arg, q, sizeof q);
        snprintf(x->title, sizeof x->title, "%s", kind == 'H' ? TH("archive.org: i video piu' visti della settimana") : TH("Ricerca archive.org"));
        sb_add(&b, "<html><head><title>"); sb_esc(&b, x->title, 0); sb_add(&b, "</title></head><body><h1>");
        sb_esc(&b, x->title, 0);
        if (q[0]) { sb_add(&b, ": &quot;"); sb_esc(&b, q, 0); sb_add(&b, "&quot;"); }
        sb_add(&b, "</h1>");
        ia_form(&b, q);
        if (kind == 'Q' && q[0] && !strstr(q, "mediatype")) {
            char u[900], qe[700];
            pct_encode(q, qe, sizeof qe, 0);
            snprintf(u, sizeof u, "https://archive.org/search?query=%s+AND+mediatype%%3Amovies", qe);
            sb_add(&b, "<p>"); sb_link(&b, u, TH("Mostra solo i video")); sb_add(&b, "</p>");
        }
        for (i = 0; (el = js_at(docs, e, i)) != NULL && items < MAX_ITEMS; i++) {
            char id[200], title[600], media[64], creator[300], year[16], dl[32], u[400], img[400];
            if (*js_ws(el, e) != '{') continue;
            ia_field(el, e, "identifier", id, sizeof id);
            if (!id[0]) continue;
            ia_field(el, e, "title", title, sizeof title);
            ia_field(el, e, "mediatype", media, sizeof media);
            ia_field(el, e, "creator", creator, sizeof creator);
            ia_field(el, e, "year", year, sizeof year);
            ia_field(el, e, "downloads", dl, sizeof dl);
            snprintf(u, sizeof u, "https://archive.org/details/%s", id);
            snprintf(img, sizeof img, "https://archive.org/services/img/%s", id);
            sb_add(&b, "<table cellpadding=\"3\" cellspacing=\"0\"><tr><td valign=\"top\" width=\"84\"><a href=\"");
            sb_esc(&b, u, 0); sb_add(&b, "\"><img src=\""); sb_esc(&b, img, 0);
            sb_add(&b, "\" width=\"80\" height=\"60\" alt=\"\"></a></td><td valign=\"top\"><a href=\"");
            sb_esc(&b, u, 0); sb_add(&b, "\"><b>"); sb_esc(&b, title[0] ? title : id, 0); sb_add(&b, "</b></a><br><small>");
            sb_esc(&b, ia_media(media), 0);
            if (creator[0]) { sb_add(&b, " &middot; "); sb_esc(&b, creator, 0); }
            if (year[0]) { sb_add(&b, " &middot; "); sb_esc(&b, year, 0); }
            if (dl[0]) { char v[64]; fmt_views(dl, v, sizeof v); (void)v; sb_add(&b, " &middot; "); sb_esc(&b, dl, 0); sb_add(&b, TH(" download")); }
            sb_add(&b, "</small></td></tr></table>");
            items++;
        }
        if (!items) sb_tr(&b, "<p>", "Nessun risultato.", "</p>");
        sb_add(&b, "</body></html>");
    } else return NULL;
    if (b.full) { free(b.s); return NULL; }
    *len = b.n;
    return b.s;
}

/* ------------------------------------------------------------------ */
char *ex_finish(ex_state *x, size_t *len)
{
    char *r = NULL;
    *len = 0;
    x->title[0] = x->thumb_url[0] = x->qr_url[0] = 0;
    x->next_url[0] = 0;
    if (x->kind == EX_YOUTUBE) return yt_direct_build(x, len);
    if (!x->buf || !x->n) return NULL;
    else if (x->kind == EX_YTAPI) r = yta_build(x, len);
    else if (x->kind == EX_PEERTUBE) r = pt_build(x, len);
    else if (x->kind == EX_ARCHIVE) r = ia_build(x, len);
    else if (x->kind == EX_REDDIT && (*js_ws(x->buf, x->buf + x->n) == '[' || *js_ws(x->buf, x->buf + x->n) == '{'))
        r = rd_build(x, len);
    else r = feed_build(x, len);
    return r;
}
