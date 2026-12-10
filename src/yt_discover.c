/*
 * yt_discover.c - NotZilla 98: finds Invidious / Piped instances that work
 *
 * When every known instance refuses, a worker thread downloads the public
 * lists (api.invidious.io, piped-instances.kavin.rocks), keeps the HTTPS
 * instances with the API enabled that NotZilla does not know yet, and asks
 * each one for the trending list. The first ones that answer with JSON are
 * posted to the main window (WM_YT_FOUND, lParam = malloc'd "https://host"),
 * then one WM_YT_FOUND with lParam 0 marks the end.
 *
 * The UI thread prepares every net_request (clock + PRNG seed) before the
 * thread starts: the entropy pool is never touched from the worker.
 */
#include "app.h"
#include "compat.h"
#include "net_async.h"
#include "extractors.h"
#include <stdlib.h>
#include <string.h>

#define YD_LISTS   2
#define YD_TESTS   10                 /* candidates tried at most */
#define YD_FOUND   3                  /* stop after this many good ones */
#define YD_KNOWN   24

typedef struct {
    HWND          hwnd;
    volatile long cancel;
    net_request   req[YD_LISTS + YD_TESTS];
    char          known[YD_KNOWN][128];
    int           nknown;
    char          cand[YD_TESTS][128];
    int           ncand;
} yd_job;

static volatile LONG yd_running;
static volatile LONG yd_seq;          /* +1 each time yd_last changes */
static char yd_last[128];             /* the first instance of the last search that answered */
static yd_job *yd_cur;

typedef struct { char *d; size_t n, cap; } yd_buf;

static int yd_data(void *u, const char *d, size_t n)
{
    yd_buf *m = (yd_buf *)u;
    if (m->n + n + 1 > m->cap) {
        size_t nc = (m->n + n + 1) * 2;
        char *nd;
        if (nc > 1024u * 1024u) return 1;
        nd = (char *)realloc(m->d, nc);
        if (!nd) return 1;
        m->d = nd; m->cap = nc;
    }
    memcpy(m->d + m->n, d, n); m->n += n; m->d[m->n] = 0;
    return 0;
}

static char *yd_get(yd_job *j, net_request *r, const char *url, size_t cap, size_t *len)
{
    yd_buf m = { 0, 0, 0 };
    snprintf(r->url, sizeof r->url, "%s", url);
    r->accept = "application/json";
    r->max_bytes = cap;
    r->cancel = &j->cancel;
    r->on_header = NULL;
    r->on_data = yd_data;
    r->user = &m;
    if (net_fetch(r) != NET_OK || r->status != 200 || !m.d) { free(m.d); return NULL; }
    *len = m.n;
    return m.d;
}

static void yd_add(yd_job *j, const char *u, size_t n)
{
    char t[128];
    int i;
    if (n < 9 || n >= sizeof t || j->ncand >= YD_TESTS) return;
    memcpy(t, u, n); t[n] = 0;
    while (n > 8 && t[n - 1] == '/') t[--n] = 0;
    if (strncmp(t, "https://", 8) || strchr(t + 8, '"') || strchr(t + 8, '\\') || strchr(t + 8, ' ')) return;
    for (i = 0; i < j->nknown; i++) if (!strcmp(j->known[i], t)) return;
    for (i = 0; i < j->ncand; i++) if (!strcmp(j->cand[i], t)) return;
    snprintf(j->cand[j->ncand++], sizeof j->cand[0], "%s", t);
}

/* api.invidious.io: [["host",{..."api":true,"type":"https","uri":"https://host",...}],...] */
static void yd_parse_invidious(yd_job *j, const char *d, const char *e)
{
    const char *prev = d, *p = d;
    while ((p = strstr(p, "\"uri\"")) != NULL && p < e) {
        const char *q = p + 5, *a;
        int api = 0;
        for (a = prev; a < p; a++)                               /* this entry's fields */
            if (!strncmp(a, "\"api\"", 5)) {
                const char *v = a + 5;
                while (v < p && (*v == ' ' || *v == ':')) v++;
                api = !strncmp(v, "true", 4);
            }
        while (q < e && (*q == ' ' || *q == ':')) q++;
        if (api && *q == '"') {
            const char *s = q + 1, *t = memchr(s, '"', (size_t)(e - s));
            if (t) yd_add(j, s, (size_t)(t - s));
        }
        prev = p + 5;
        p += 5;
    }
}

/* piped-instances.kavin.rocks: [{"name":..,"api_url":"https://...",...},...] */
static void yd_parse_piped(yd_job *j, const char *d, const char *e)
{
    const char *p = d;
    while ((p = strstr(p, "\"api_url\"")) != NULL && p < e) {
        const char *q = p + 9;
        while (q < e && (*q == ' ' || *q == ':')) q++;
        if (*q == '"') {
            const char *s = q + 1, *t = memchr(s, '"', (size_t)(e - s));
            if (t) yd_add(j, s, (size_t)(t - s));
        }
        p += 9;
    }
}

static DWORD WINAPI yd_thread(void *arg)
{
    yd_job *j = (yd_job *)arg;
    char *d, url[300];
    size_t len, i;
    int found = 0, k;

    if ((d = yd_get(j, &j->req[0], "https://api.invidious.io/instances.json?sort_by=health", 512u * 1024u, &len)) != NULL) {
        yd_parse_invidious(j, d, d + len);
        free(d);
    }
    /* keep room for some Piped ones */
    if (j->ncand > YD_TESTS - 3) j->ncand = YD_TESTS - 3;
    if (!j->cancel && (d = yd_get(j, &j->req[1], "https://piped-instances.kavin.rocks/", 512u * 1024u, &len)) != NULL) {
        yd_parse_piped(j, d, d + len);
        free(d);
    }
    for (k = 0; k < j->ncand && !j->cancel && found < YD_FOUND; k++) {
        const char *b = j->cand[k];
        snprintf(url, sizeof url, ex_yt_is_piped(b) ? "%s/trending?region=IT" : "%s/api/v1/trending?region=IT", b);
        if ((d = yd_get(j, &j->req[YD_LISTS + k], url, 2u * 1024u * 1024u, &len)) != NULL) {
            for (i = 0; i < len && (d[i] == ' ' || d[i] == '\r' || d[i] == '\n' || d[i] == '\t'); i++) ;
            if (i < len && d[i] == '[' && len > 200) {          /* a real list of videos */
                char *s = (char *)malloc(strlen(b) + 1);
                if (s) { strcpy(s, b); PostMessageA(j->hwnd, WM_YT_FOUND, 0, (LPARAM)s); }
                if (!found++) { snprintf(yd_last, sizeof yd_last, "%s", b); InterlockedIncrement(&yd_seq); }
            }
            free(d);
        }
    }
    PostMessageA(j->hwnd, WM_YT_FOUND, 1, 0);
    InterlockedExchange(&yd_running, 0);
    return 0;
}

/* starts the search once at a time; 0 if already running or impossible */
int yt_discover_start(HWND notify)
{
    yd_job *j;
    HANDLE h;
    DWORD tid;
    int i;
    const char *s;
    if (InterlockedExchange(&yd_running, 1)) return 0;
    if (yd_cur) { free(yd_cur); yd_cur = NULL; }               /* the previous search has ended */
    j = (yd_job *)calloc(1, sizeof *j);
    if (!j) { InterlockedExchange(&yd_running, 0); return 0; }
    j->hwnd = notify;
    for (i = 0; i < YD_LISTS + YD_TESTS; i++) na_prepare(&j->req[i]);
    for (i = 0; (s = ex_yt_instance(i)) != NULL && j->nknown < YD_KNOWN; i++)
        snprintf(j->known[j->nknown++], sizeof j->known[0], "%s", s);
    h = CreateThread(NULL, 0, yd_thread, j, 0, &tid);         /* Win9x: tid must not be NULL */
    if (!h) { free(j); InterlockedExchange(&yd_running, 0); return 0; }
    CloseHandle(h);
    yd_cur = j;                                                 /* freed at exit (the thread may still run) */
    return 1;
}

int yt_discover_running(void) { return yd_running != 0; }
long yt_discover_seq(void) { return yd_seq; }

/* for the video thread: the instance found by the last search, if seq moved */
int yt_discover_result(long seq_before, char *out, size_t cap)
{
    if (yd_seq == seq_before || yd_running) return 0;
    snprintf(out, cap, "%s", yd_last);
    return out[0] != 0;
}

/* exit: stop the worker; the job is leaked if it is still stuck in DNS */
void yt_discover_shutdown(void)
{
    if (yd_cur) {
        int i;
        yd_cur->cancel = 1;
        for (i = 0; i < 20 && yd_running; i++) Sleep(50);
        if (!yd_running) free(yd_cur);
        yd_cur = NULL;
    }
}
