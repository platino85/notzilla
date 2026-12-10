/* js_page.c - NotZilla 98: optional JavaScript for a page. See js_page.h.
 * Win98: CreateThread with a non-NULL thread id, no post-Win98 APIs; the
 * network goes through net_fetch() (BearSSL) with the job's stop flag as the
 * cancel flag, so Stop also ends a download within a quarter of a second. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "js_page.h"
#include "net_async.h"
#include "net_tls.h"
#include "app.h"
#include "compat.h"

struct jsp_job {
    volatile long stop;
    HWND          hwnd;
    char         *html;      /* UTF-8 */
    size_t        len;
    char          url[NET_URL_MAX];
    int           spa;
    nzjs_limits   lim;
    net_request   proto;     /* time + entropy, filled on the UI thread (na_prepare) */
    unsigned      nfetch;
    char         *out;       /* result */
    size_t        out_len;
    nzjs_stats    st;
};

static jsp_job *cur;         /* the job of the page on screen, NULL = none */

/* ---- helpers ---- */
static int ci_eq(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (x != y) return 0;
    }
    return 1;
}

int jsp_has_scripts(const char *h, size_t n)
{
    size_t i;
    for (i = 0; i + 8 < n; i++)
        if (h[i] == '<' && ci_eq(h + i + 1, "script", 6)) {
            size_t k = i + 7;
            while (k < n && h[k] != '>') k++;
            if (k >= n) return 1;
            /* <script src=...> or an inline body longer than a few characters */
            if (ci_eq(h + i + 7, " src", 4) || memchr(h + i, '=', k - i) ) {
                size_t j = i;
                for (; j + 4 < k; j++) if (ci_eq(h + j, "src=", 4)) return 1;
                /* type="application/ld+json" and similar data blocks are not scripts */
                for (j = i; j + 5 < k; j++) if (ci_eq(h + j, "json", 4) || ci_eq(h + j, "templ", 5)) goto next;
            }
            {
                size_t e = k + 1, body = 0;
                while (e + 9 < n && !(h[e] == '<' && h[e + 1] == '/' && ci_eq(h + e + 2, "script", 6))) {
                    if ((unsigned char)h[e] > ' ') body++;
                    e++;
                }
                if (body > 20) return 1;
            }
        next: ;
        }
    return 0;
}

size_t jsp_text_chars(const char *h)
{
    size_t n = 0;
    const char *p = h, *b = strstr(h, "<body");
    if (!b) b = strstr(h, "<BODY");
    if (b) p = b;
    while (*p) {
        if (*p == '<') {
            if (ci_eq(p + 1, "script", 6) || ci_eq(p + 1, "style", 5) || ci_eq(p + 1, "noscript", 8)) {
                const char *tag = ci_eq(p + 1, "script", 6) ? "</script" : ci_eq(p + 1, "style", 5) ? "</style" : "</noscript";
                size_t tl = strlen(tag);
                p++;
                while (*p && !ci_eq(p, tag, tl)) p++;
                continue;
            }
            while (*p && *p != '>') p++;
            if (*p) p++;
            continue;
        }
        if ((unsigned char)*p > ' ') n++;
        p++;
    }
    return n;
}

/* CP1252 -> UTF-8 (QuickJS strings are UTF-8) */
static const unsigned short cp1252_hi[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };
static char *to_utf8(const char *s, size_t n, size_t *out_n)
{
    char *o = (char *)malloc(n * 3 + 1), *q = o;
    size_t i;
    if (!o) return NULL;
    for (i = 0; i < n; i++) {
        unsigned c = (unsigned char)s[i];
        if (c >= 0x80 && c < 0xA0) c = cp1252_hi[c - 0x80];
        if (c < 0x80) *q++ = (char)c;
        else if (c < 0x800) { *q++ = (char)(0xC0 | (c >> 6)); *q++ = (char)(0x80 | (c & 63)); }
        else { *q++ = (char)(0xE0 | (c >> 12)); *q++ = (char)(0x80 | ((c >> 6) & 63)); *q++ = (char)(0x80 | (c & 63)); }
    }
    *q = 0;
    *out_n = (size_t)(q - o);
    return o;
}

/* ---- network for the scripts ---- */
/* trackers and ads: never worth a P2's time */
static int blocked_host(const char *url)
{
    static const char *const bad[] = { "googletagmanager.", "google-analytics.", "doubleclick.", "googlesyndication.",
        "googleadservices.", "facebook.net", "connect.facebook", "hotjar.", "scorecardresearch.", "criteo.", "taboola.",
        "outbrain.", "amazon-adsystem.", "adnxs.", "quantserve.", "chartbeat.", "newrelic.", "nr-data.", "clarity.ms",
        "cookiebot.", "onetrust.", "cookielaw.", "iubenda.", "recaptcha", "hcaptcha.", "challenges.cloudflare", NULL };
    int i;
    for (i = 0; bad[i]; i++) if (strstr(url, bad[i])) return 1;
    return 0;
}

typedef struct { char *b; size_t n, cap, max; int status; } fbuf;
static int f_header(void *u, int status, const char *final_url, const char *ct, long clen)
{
    fbuf *f = (fbuf *)u;
    f->status = status;
    return status < 200 || status >= 300;          /* errors: stop at once */
}
static int f_data(void *u, const char *d, size_t n)
{
    fbuf *f = (fbuf *)u;
    if (f->n + n > f->max) return 1;
    if (f->n + n + 1 > f->cap) {
        size_t nc = f->cap ? f->cap * 2 : 32768;
        char *nb;
        while (nc < f->n + n + 1) nc *= 2;
        nb = (char *)realloc(f->b, nc);
        if (!nb) return 1;
        f->b = nb; f->cap = nc;
    }
    memcpy(f->b + f->n, d, n);
    f->n += n;
    f->b[f->n] = 0;
    return 0;
}

static char *job_fetch(void *user, const char *url, const char *method, size_t max_bytes, size_t *out_len)
{
    jsp_job *j = (jsp_job *)user;
    net_request *r;
    fbuf f;
    int rc;
    if (j->stop || blocked_host(url)) return NULL;
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return NULL;
    if (strlen(url) >= NET_URL_MAX) return NULL;
    r = (net_request *)malloc(sizeof *r);
    if (!r) return NULL;
    memcpy(r, &j->proto, sizeof *r);
    r->seed[0] ^= (unsigned char)(++j->nfetch);    /* a different PRNG seed for every connection */
    r->seed[1] ^= (unsigned char)(j->nfetch >> 8);
    r->seed[2] ^= (unsigned char)GetTickCount();
    strcpy(r->url, url);
    r->accept = "*/*";
    r->max_bytes = max_bytes;
    r->cancel = &j->stop;
    memset(&f, 0, sizeof f);
    f.max = max_bytes;
    r->on_header = f_header;
    r->on_data = f_data;
    r->user = &f;
    rc = net_fetch(r);
    free(r);
    if (rc < 0 || f.status < 200 || f.status >= 300 || !f.b) { free(f.b); return NULL; }
    *out_len = f.n;
    return f.b;
}

static void job_log(void *user, const char *msg)
{
#ifdef SB_DEBUG_JS
    OutputDebugStringA(msg);
#endif
    (void)user; (void)msg;
}

static DWORD WINAPI job_thread(LPVOID p)
{
    jsp_job *j = (jsp_job *)p;
    j->out = nzjs_render(j->html, j->len, j->url, &j->lim, job_fetch, job_log, j, &j->st);
    if (j->out) j->out_len = strlen(j->out);
    free(j->html); j->html = NULL;
    if (!PostMessageA(j->hwnd, WM_NZJS_DONE, 0, (LPARAM)j)) {   /* window gone: nobody will take it */
        free(j->out);
        free(j);
    }
    return 0;
}

int jsp_start(HWND notify, const char *html, size_t len, int utf8, const char *url, int spa)
{
    jsp_job *j;
    HANDLE th;
    DWORD tid;
    UINT secs, mb;
    jsp_stop();
    if (!html || !len || !net_available()) return 0;
    j = (jsp_job *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->html = utf8 ? (char *)malloc(len + 1) : to_utf8(html, len, &j->len);
    if (!j->html) { free(j); return 0; }
    if (utf8) { memcpy(j->html, html, len); j->html[len] = 0; j->len = len; }
    snprintf(j->url, sizeof j->url, "%s", url);
    j->hwnd = notify;
    j->spa = spa;
    nzjs_default_limits(&j->lim);
    /* [JavaScript] TempoMax= seconds per page, MemoriaMB= engine memory (NOTZILLA.INI) */
    secs = GetPrivateProfileIntA("JavaScript", "TempoMax", 15, prefs_path());
    mb   = GetPrivateProfileIntA("JavaScript", "MemoriaMB", 16, prefs_path());
    if (secs < 2) secs = 2;
    if (secs > 120) secs = 120;
    if (mb < 4) mb = 4;
    if (mb > 64) mb = 64;
    j->lim.max_ms = secs * 1000u;
    j->lim.max_bytes = (size_t)mb << 20;
    j->lim.stop = &j->stop;
    na_prepare(&j->proto);                 /* UI thread only: entropy + clock */
    th = CreateThread(NULL, 1024 * 1024, job_thread, j, CREATE_SUSPENDED, &tid);
    if (!th) { free(j->html); free(j); return 0; }
    SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL);   /* the window stays responsive */
    cur = j;
    ResumeThread(th);
    CloseHandle(th);
    return 1;
}

void jsp_stop(void)
{
    if (cur) { InterlockedExchange((LONG *)&cur->stop, 1); cur = NULL; }
}

int jsp_busy(void) { return cur != NULL; }

char *jsp_take(LPARAM lp, size_t *len, nzjs_stats *st, int *spa)
{
    jsp_job *j = (jsp_job *)lp;
    char *out = NULL;
    if (!j) return NULL;
    if (j == cur && !j->stop) {
        out = j->out; j->out = NULL;
        *len = j->out_len;
        *st = j->st;
        *spa = j->spa;
    }
    if (j == cur) cur = NULL;
    free(j->out);
    free(j);
    return out;
}
