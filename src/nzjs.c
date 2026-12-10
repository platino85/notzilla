/* NotZilla 98 - motore JavaScript opzionale (prototipo), sopra QuickJS (MIT).
 * Vedi nzjs.h. C99, nessuna API post-Win98, nessun thread proprio: va chiamato dal
 * thread di caricamento pagina; lo Stop arriva tramite nzjs_limits.stop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nzjs.h"
#include "quickjs.h"
#include "domlite_js.h"

#ifdef _WIN32
#include <windows.h>
static unsigned now_ms(void) { return (unsigned)GetTickCount(); }
#else
#include <sys/time.h>
static unsigned now_ms(void) { struct timeval tv; gettimeofday(&tv, 0); return (unsigned)(tv.tv_sec * 1000u + tv.tv_usec / 1000u); }
#endif

typedef struct ctxdata {
    const nzjs_limits *lim;
    nzjs_fetch_fn fetch; nzjs_log_fn log; void *user;
    nzjs_stats *st;
    unsigned t0;
    size_t cur, peak;
    int over_mem;
} ctxdata;

/* --- allocatore con contatore: misura il picco e fa rispettare il tetto --- */
typedef struct { size_t n; double align; } hdr_t;
static void *a_malloc(JSMallocState *s, size_t n) {
    ctxdata *d = (ctxdata *)s->opaque; hdr_t *h;
    if (d->cur + n > d->lim->max_bytes) { d->over_mem = 1; return NULL; }
    h = (hdr_t *)malloc(sizeof(hdr_t) + n); if (!h) return NULL;
    h->n = n; d->cur += n; if (d->cur > d->peak) d->peak = d->cur; return h + 1;
}
static void a_free(JSMallocState *s, void *p)
{
    ctxdata *d = (ctxdata *)s->opaque; hdr_t *h;
    if (!p) return;
    h = ((hdr_t *)p) - 1; d->cur -= h->n; free(h);
}
static void *a_realloc(JSMallocState *s, void *p, size_t n) {
    ctxdata *d = (ctxdata *)s->opaque; hdr_t *h; size_t old;
    if (!p) return a_malloc(s, n);
    if (n == 0) { a_free(s, p); return NULL; }
    h = ((hdr_t *)p) - 1; old = h->n;
    if (d->cur - old + n > d->lim->max_bytes) { d->over_mem = 1; return NULL; }
    h = (hdr_t *)realloc(h, sizeof(hdr_t) + n); if (!h) return NULL;
    d->cur = d->cur - old + n; h->n = n; if (d->cur > d->peak) d->peak = d->cur; return h + 1;
}
static size_t a_usable(const void *p) { return p ? (((const hdr_t *)p) - 1)->n : 0; }
static const JSMallocFunctions mf = { a_malloc, a_free, a_realloc, a_usable };

/* --- interruzione: Stop dell'utente o tempo scaduto --- */
static int interrupt_cb(JSRuntime *rt, void *opaque) {
    ctxdata *d = (ctxdata *)opaque;
    if (d->lim->stop && *d->lim->stop) { strcpy(d->st->reason, "fermato dall'utente (Stop)"); d->st->stopped = 1; return 1; }
    if (now_ms() - d->t0 > d->lim->max_ms) { sprintf(d->st->reason, "tempo massimo superato (%u ms)", d->lim->max_ms); d->st->stopped = 1; return 1; }
    return 0;
}

static ctxdata *getd(JSContext *ctx) { return (ctxdata *)JS_GetContextOpaque(ctx); }

static void log_exception(JSContext *ctx) {
    ctxdata *d = getd(ctx); JSValue e = JS_GetException(ctx), stk;
    const char *s = JS_ToCString(ctx, e), *t = NULL; char buf[600];
    stk = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "stack") : JS_UNDEFINED;
    if (!JS_IsUndefined(stk)) t = JS_ToCString(ctx, stk);
    sprintf(buf, "[eccezione] %.250s %.300s", s ? s : "?", t ? t : "");
    if (d->log) d->log(d->user, buf);
    if (t) JS_FreeCString(ctx, t);
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, stk); JS_FreeValue(ctx, e);
}

/* __nz.log(s) */
static JSValue h_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    ctxdata *d = getd(ctx); const char *s = argc ? JS_ToCString(ctx, argv[0]) : NULL;
    if (s) { if (d->log) d->log(d->user, s); JS_FreeCString(ctx, s); }
    return JS_UNDEFINED;
}
/* __nz.fetch(url, method) -> stringa | null */
static JSValue h_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    ctxdata *d = getd(ctx); const char *u, *m; char *body; size_t n = 0; JSValue r;
    if (argc < 1) return JS_NULL;
    if (d->st->fetches >= d->lim->max_fetches) { if (d->log) d->log(d->user, "[rete] tetto richieste raggiunto"); return JS_NULL; }
    u = JS_ToCString(ctx, argv[0]); m = argc > 1 ? JS_ToCString(ctx, argv[1]) : NULL;
    d->st->fetches++;
    body = d->fetch ? d->fetch(d->user, u, m ? m : "GET", d->lim->max_fetch_bytes, &n) : NULL;
    if (body) { r = JS_NewStringLen(ctx, body, n); free(body); } else r = JS_NULL;
    JS_FreeCString(ctx, u); if (m) JS_FreeCString(ctx, m);
    return r;
}
/* __nz.evalScript(code, nome): esegue uno script della pagina nello scope globale */
static JSValue h_eval(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    size_t n; const char *code, *name; JSValue v;
    if (argc < 2) return JS_UNDEFINED;
    code = JS_ToCStringLen(ctx, &n, argv[0]); name = JS_ToCString(ctx, argv[1]);
    v = JS_Eval(ctx, code, n, name ? name : "script", JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(ctx, code); if (name) JS_FreeCString(ctx, name);
    return v; /* l'eccezione, se c'è, risale al try/catch di domlite */
}

void nzjs_default_limits(nzjs_limits *l) {
    l->max_ms = 8000; l->max_bytes = 16u << 20; l->max_timers = 300; l->max_virtual_ms = 10000;
    l->max_fetches = 24; l->max_fetch_bytes = 2u << 20; l->stop = NULL;
}

static int run_pending(JSRuntime *rt) {
    JSContext *c; int r, n = 0;
    while ((r = JS_ExecutePendingJob(rt, &c)) != 0) { if (r < 0) log_exception(c); if (++n > 100000) break; }
    return n;
}

char *nzjs_render(const char *html, size_t html_len, const char *url,
                  const nzjs_limits *lim, nzjs_fetch_fn fetch, nzjs_log_fn log, void *user,
                  nzjs_stats *st)
{
    ctxdata d; JSRuntime *rt; JSContext *ctx; JSValue g, nz, v, fn, args[2]; char *out = NULL; unsigned t_scripts;
    memset(&d, 0, sizeof d); memset(st, 0, sizeof *st);
    d.lim = lim; d.fetch = fetch; d.log = log; d.user = user; d.st = st; d.t0 = now_ms();
    rt = JS_NewRuntime2(&mf, &d); if (!rt) return NULL;
    JS_SetMaxStackSize(rt, 256 * 1024);       /* lo stack dei thread Win98 è piccolo */
    JS_SetGCThreshold(rt, 1u << 20);          /* GC più frequente: RAM bassa sui P2 */
    JS_SetInterruptHandler(rt, interrupt_cb, &d);
    ctx = JS_NewContext(rt); if (!ctx) { JS_FreeRuntime(rt); return NULL; }
    JS_SetContextOpaque(ctx, &d);

    g = JS_GetGlobalObject(ctx);
    nz = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, nz, "log", JS_NewCFunction(ctx, h_log, "log", 1));
    JS_SetPropertyStr(ctx, nz, "fetch", JS_NewCFunction(ctx, h_fetch, "fetch", 2));
    JS_SetPropertyStr(ctx, nz, "evalScript", JS_NewCFunction(ctx, h_eval, "evalScript", 2));
    JS_SetPropertyStr(ctx, g, "__nz", nz);

    v = JS_Eval(ctx, domlite_js, domlite_js_len, "domlite.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) { log_exception(ctx); goto done; }
    JS_FreeValue(ctx, v);

    /* 1) parsing + script in ordine + DOMContentLoaded/load */
    fn = JS_GetPropertyStr(ctx, g, "__nzLoad");
    args[0] = JS_NewStringLen(ctx, html, html_len); args[1] = JS_NewString(ctx, url);
    v = JS_Call(ctx, fn, g, 2, args);
    if (JS_IsException(v)) log_exception(ctx);
    JS_FreeValue(ctx, v); JS_FreeValue(ctx, fn); JS_FreeValue(ctx, args[0]); JS_FreeValue(ctx, args[1]);
    t_scripts = now_ms() - d.t0;

    /* 2) promesse e timer (tempo virtuale) finché c'è lavoro e restano margini */
    fn = JS_GetPropertyStr(ctx, g, "__nzTick");
    for (;;) {
        JSValue a[2]; int more;
        run_pending(rt);
        if (st->stopped) break;
        a[0] = JS_NewInt32(ctx, (int)lim->max_virtual_ms); a[1] = JS_NewInt32(ctx, (int)lim->max_timers);
        v = JS_Call(ctx, fn, g, 2, a);
        if (JS_IsException(v)) { log_exception(ctx); break; }
        more = JS_ToBool(ctx, v); JS_FreeValue(ctx, v);
        if (!more) { run_pending(rt); break; }
        st->timers_run++;
    }
    JS_FreeValue(ctx, fn);

    /* 3) istantanea: anche dopo Stop o tetto (si toglie il flag per poter serializzare) */
    {
        int was_stopped = st->stopped; char reason[96]; unsigned saved_max;
        memcpy(reason, st->reason, sizeof reason);
        st->stopped = 0;
        if (lim->stop && *lim->stop) { st->stopped = 1; goto done; }   /* Stop dell'utente: niente istantanea, la pagina e' gia' stata abbandonata */
        saved_max = d.t0; d.t0 = now_ms();    /* nuova finestra di tempo solo per la serializzazione */
        fn = JS_GetPropertyStr(ctx, g, "__nzSnapshot");
        v = JS_Call(ctx, fn, g, 0, NULL);
        if (JS_IsException(v)) log_exception(ctx);
        else { size_t n; const char *s = JS_ToCStringLen(ctx, &n, v); if (s) { out = (char *)malloc(n + 1); if (out) { memcpy(out, s, n); out[n] = 0; } JS_FreeCString(ctx, s); } }
        JS_FreeValue(ctx, v); JS_FreeValue(ctx, fn);
        d.t0 = saved_max; st->stopped = was_stopped; memcpy(st->reason, reason, sizeof reason);
    }
    st->ms_scripts = t_scripts;
done:
    if (d.over_mem && !st->stopped) { st->stopped = 1; sprintf(st->reason, "memoria massima superata (%u KB)", (unsigned)(lim->max_bytes >> 10)); }
    JS_FreeValue(ctx, g);
    JS_FreeContext(ctx); JS_FreeRuntime(rt);
    st->ms_total = now_ms() - d.t0; st->peak_bytes = d.peak;
    return out;
}
