/*
 * net_async.c - NotZilla 98: download worker thread (see net_async.h)
 */
#include <winsock2.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "compat.h"
#include "net_async.h"
#include "net_tls.h"
#include "../vendor/bearssl/inc/bearssl.h"

#define PENDING_MAX (512u * 1024u)       /* UI not draining: worker waits */

typedef struct job {
    LONG              refs;              /* worker + UI */
    unsigned          gen;
    HWND              hwnd;
    volatile long     cancel;
    CRITICAL_SECTION  cs;
    net_request       req;
    char             *buf;
    size_t            n, cap;
    int               hdr_ready, hdr_taken, done, posted;
    int               status, rc;
    long              clen;
    char              final_url[NET_URL_MAX];
    char              ctype[128];
    char              disp[200];
    char              extra[512];
    char             *post;
} job;

static job      *cur;                    /* the job the UI is listening to */
static unsigned  next_gen = 1;
static int       net_ok;

/* ------------------------------------------------------------------ */
/* Entropy pool                                                        */
/* ------------------------------------------------------------------ */
static unsigned char    pool[32];
static unsigned long    pool_count;
static CRITICAL_SECTION pool_cs;

static void pool_add(const void *data, size_t len)
{
    br_sha256_context h;
    EnterCriticalSection(&pool_cs);
    br_sha256_init(&h);
    br_sha256_update(&h, pool, sizeof pool);
    br_sha256_update(&h, &pool_count, sizeof pool_count);
    br_sha256_update(&h, data, len);
    br_sha256_out(&h, pool);
    pool_count++;
    LeaveCriticalSection(&pool_cs);
}

static void pool_add_system(void)
{
    struct {
        LARGE_INTEGER qpc, qpf;
        DWORD tick, pid, tid;
        SYSTEMTIME st;
        MEMORYSTATUS ms;
        POINT cur;
        void *heap_probe;
    } s;
    memset(&s, 0, sizeof s);
    QueryPerformanceCounter(&s.qpc);
    QueryPerformanceFrequency(&s.qpf);
    s.tick = GetTickCount();
    s.pid = GetCurrentProcessId();
    s.tid = GetCurrentThreadId();
    GetSystemTime(&s.st);
    s.ms.dwLength = sizeof s.ms;
    GlobalMemoryStatus(&s.ms);
    GetCursorPos(&s.cur);
    s.heap_probe = malloc(1);
    free(s.heap_probe);
    pool_add(&s, sizeof s);
}

/* CryptoAPI ships with Win98 SE (and IE 4+); loaded at run time so the
 * .exe still starts on a system without it. */
static void pool_add_cryptoapi(void)
{
    typedef BOOL (WINAPI *acq_t)(ULONG_PTR *, LPCSTR, LPCSTR, DWORD, DWORD);
    typedef BOOL (WINAPI *gen_t)(ULONG_PTR, DWORD, BYTE *);
    typedef BOOL (WINAPI *rel_t)(ULONG_PTR, DWORD);
    HMODULE adv = LoadLibraryA("ADVAPI32.DLL");
    acq_t acq; gen_t gen; rel_t rel;
    ULONG_PTR prov = 0;
    BYTE rnd[32];
    if (!adv) return;
    acq = (acq_t)GetProcAddress(adv, "CryptAcquireContextA");
    gen = (gen_t)GetProcAddress(adv, "CryptGenRandom");
    rel = (rel_t)GetProcAddress(adv, "CryptReleaseContext");
    /* PROV_RSA_FULL = 1, CRYPT_VERIFYCONTEXT = 0xF0000000 */
    if (acq && gen && rel && acq(&prov, NULL, NULL, 1, 0xF0000000u)) {
        if (gen(prov, sizeof rnd, rnd)) pool_add(rnd, sizeof rnd);
        rel(prov, 0);
        SecureZeroMemory(rnd, sizeof rnd);
    }
    FreeLibrary(adv);
}

static void pool_seed(unsigned char out[32])
{
    br_sha256_context h;
    static const char tag[] = "NotZilla98 seed";
    pool_add_system();
    EnterCriticalSection(&pool_cs);
    br_sha256_init(&h);
    br_sha256_update(&h, pool, sizeof pool);
    br_sha256_update(&h, tag, sizeof tag);
    br_sha256_out(&h, out);
    pool_count++;
    LeaveCriticalSection(&pool_cs);
    pool_add(out, 32);                   /* forward secrecy: the pool moves on */
}

void na_entropy_event(const MSG *m)
{
    struct { UINT msg; WPARAM wp; LPARAM lp; DWORD time; POINT pt; LARGE_INTEGER qpc; } e;
    switch (m->message) {
    case WM_KEYDOWN: case WM_CHAR: case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:
    case WM_MOUSEMOVE: case WM_MOUSEWHEEL: case WM_VSCROLL:
        break;
    default:
        return;
    }
    /* mouse moves are frequent: sample one in eight */
    if (m->message == WM_MOUSEMOVE && (m->time & 7)) return;
    e.msg = m->message; e.wp = m->wParam; e.lp = m->lParam; e.time = m->time; e.pt = m->pt;
    QueryPerformanceCounter(&e.qpc);
    pool_add(&e, sizeof e);
}

/* ------------------------------------------------------------------ */
/* Clock: Windows UTC -> BearSSL days since 1 Jan 0 AD                  */
/* ------------------------------------------------------------------ */
static void now_bearssl(uint32_t *days, uint32_t *secs)
{
    SYSTEMTIME st;
    FILETIME ft;
    ULARGE_INTEGER t;
    unsigned long long s;
    GetSystemTime(&st);
    SystemTimeToFileTime(&st, &ft);
    t.LowPart = ft.dwLowDateTime; t.HighPart = ft.dwHighDateTime;
    s = t.QuadPart / 10000000ull;                      /* seconds since 1601 */
    *days = (uint32_t)(s / 86400u + 584754u);          /* 1 Jan 1601 = day 584754 */
    *secs = (uint32_t)(s % 86400u);
}

/* ------------------------------------------------------------------ */
/* Worker                                                              */
/* ------------------------------------------------------------------ */
static void job_release(job *j)
{
    if (InterlockedDecrement(&j->refs) == 0) {   /* Win95 returns the sign only: == 0 is exact */
        DeleteCriticalSection(&j->cs);
        free(j->buf);
        if (j->post) { SecureZeroMemory(j->post, j->req.post_len); free(j->post); }   /* may hold a password */
        SecureZeroMemory(j->req.seed, sizeof j->req.seed);
        free(j);
    }
}

static void notify(job *j)               /* called with j->cs held */
{
    if (!j->posted) {
        j->posted = 1;
        PostMessageA(j->hwnd, WM_NET, (WPARAM)j->gen, 0);
    }
}

static int on_header(void *user, int status, const char *final_url, const char *ctype, long clen)
{
    job *j = (job *)user;
    EnterCriticalSection(&j->cs);
    j->status = status;
    j->clen = clen;
    snprintf(j->final_url, sizeof j->final_url, "%s", final_url ? final_url : "");
    snprintf(j->ctype, sizeof j->ctype, "%s", ctype ? ctype : "");
    snprintf(j->disp, sizeof j->disp, "%s", j->req.disposition);
    j->hdr_ready = 1;
    notify(j);
    LeaveCriticalSection(&j->cs);
    return j->cancel ? 1 : 0;
}

static int on_data(void *user, const char *data, size_t len)
{
    job *j = (job *)user;
    EnterCriticalSection(&j->cs);
    while (j->n + len > PENDING_MAX && !j->cancel) {    /* back-pressure */
        LeaveCriticalSection(&j->cs);
        Sleep(20);
        EnterCriticalSection(&j->cs);
    }
    if (j->cancel) { LeaveCriticalSection(&j->cs); return 1; }
    if (j->n + len > j->cap) {
        size_t nc = j->cap ? j->cap : 16384;
        char *nb;
        while (nc < j->n + len) nc *= 2;
        nb = (char *)realloc(j->buf, nc);
        if (!nb) { LeaveCriticalSection(&j->cs); return 1; }
        j->buf = nb; j->cap = nc;
    }
    memcpy(j->buf + j->n, data, len);
    j->n += len;
    notify(j);
    LeaveCriticalSection(&j->cs);
    return 0;
}

static DWORD WINAPI worker(LPVOID arg)
{
    job *j = (job *)arg;
    int rc = net_fetch(&j->req);
    EnterCriticalSection(&j->cs);
    j->rc = rc;                          /* other outputs are in j->req */
    j->done = 1;
    notify(j);
    LeaveCriticalSection(&j->cs);
    job_release(j);
    return 0;
}

/* ------------------------------------------------------------------ */
/* UI side                                                             */
/* ------------------------------------------------------------------ */
int na_init(void)
{
    InitializeCriticalSection(&pool_cs);
    pool_add_system();
    pool_add_cryptoapi();
    net_ok = net_init();
    return net_ok;
}

void na_shutdown(void)
{
    na_cancel();
    /* detached workers end on their own within a quarter of a second
     * (or when a DNS lookup returns); ExitProcess then reclaims them */
    if (net_ok) net_shutdown();
    DeleteCriticalSection(&pool_cs);
}

void na_cancel(void)
{
    job *j = cur;
    if (!j) return;
    cur = NULL;
    InterlockedExchange((LONG *)&j->cancel, 1);
    job_release(j);
}

int na_busy(void) { return cur != NULL; }

static unsigned start_job(HWND hwnd, const char *url, const char *extra, const char *post, size_t max_bytes);

unsigned na_start(HWND hwnd, const char *url, const char *extra, size_t max_bytes)
{
    return start_job(hwnd, url, extra, NULL, max_bytes);
}

unsigned na_start_post(HWND hwnd, const char *url, const char *body, size_t max_bytes)
{
    return start_job(hwnd, url, NULL, body ? body : "", max_bytes);
}

static int next_is_image;

unsigned na_start_image(HWND hwnd, const char *url, size_t max_bytes)
{
    unsigned g;
    next_is_image = 1;
    g = start_job(hwnd, url, NULL, NULL, max_bytes);
    next_is_image = 0;
    return g;
}

/* clock + PRNG seed for a request made on another thread (video player) */
void na_prepare(net_request *r)
{
    now_bearssl(&r->days, &r->seconds);
    pool_seed(r->seed);
}

static unsigned start_job(HWND hwnd, const char *url, const char *extra, const char *post, size_t max_bytes)
{
    job *j;
    HANDLE th;
    DWORD tid;
    na_cancel();
    if (!net_ok) return 0;
    j = (job *)calloc(1, sizeof *j);
    if (!j) return 0;
    InitializeCriticalSection(&j->cs);
    j->refs = 2;
    j->gen = next_gen++;
    if (!next_gen) next_gen = 1;
    j->hwnd = hwnd;
    snprintf(j->req.url, sizeof j->req.url, "%s", url);
    if (extra) { snprintf(j->extra, sizeof j->extra, "%s", extra); j->req.extra_headers = j->extra; }
    if (post) {
        size_t n = strlen(post);
        j->post = (char *)malloc(n + 1);
        if (!j->post) { DeleteCriticalSection(&j->cs); free(j); return 0; }
        memcpy(j->post, post, n + 1);
        j->req.post = j->post; j->req.post_len = n;
    }
    j->req.max_bytes = max_bytes;
    if (next_is_image) j->req.accept = "image/jpeg,image/png,image/gif;q=0.9,*/*;q=0.1";
    j->req.cancel = &j->cancel;
    now_bearssl(&j->req.days, &j->req.seconds);
    pool_seed(j->req.seed);
    j->req.on_header = on_header;
    j->req.on_data = on_data;
    j->req.user = j;
    /* Win9x: lpThreadId must not be NULL */
    th = CreateThread(NULL, 0, worker, j, 0, &tid);
    if (!th) {
        DeleteCriticalSection(&j->cs);
        free(j->post);
        free(j);
        return 0;
    }
    CloseHandle(th);
    cur = j;
    return j->gen;
}

int na_take(WPARAM gen, na_event *ev)
{
    job *j = cur;
    memset(ev, 0, sizeof *ev);
    if (!j || j->gen != (unsigned)gen) return 0;
    EnterCriticalSection(&j->cs);
    if (j->hdr_ready && !j->hdr_taken) {
        j->hdr_taken = 1;
        ev->have_header = 1;
        ev->status = j->status;
        ev->content_length = j->clen;
        snprintf(ev->final_url, sizeof ev->final_url, "%s", j->final_url);
        snprintf(ev->content_type, sizeof ev->content_type, "%s", j->ctype);
        snprintf(ev->disposition, sizeof ev->disposition, "%s", j->disp);
    }
    if (j->n) {
        ev->data = j->buf; ev->len = j->n;
        j->buf = NULL; j->n = j->cap = 0;
    }
    if (j->done) {
        ev->done = 1;
        ev->result = j->rc;
        ev->truncated = j->req.truncated;
        ev->status = j->req.status;
        snprintf(ev->tls_info, sizeof ev->tls_info, "%s", j->req.tls_info);
        snprintf(ev->error, sizeof ev->error, "%s", j->req.error);
    }
    j->posted = 0;
    LeaveCriticalSection(&j->cs);
    if (ev->done) { cur = NULL; job_release(j); }
    return 1;
}
