/*
 * video_win.c - NotZilla Video: YouTube player window for Windows 98 SE
 *
 *  1. The video id goes to an Invidious (/api/v1/videos/<id>?local=true)
 *     or Piped (/streams/<id>) instance set in NOTZILLA.INI [Video]; never
 *     to youtube.com. The answer gives the itag 18 stream (360p MP4,
 *     H.264 Baseline + AAC), proxied by the instance.
 *  2. Thread "download": HTTPS (BearSSL) -> %TEMP%\NZVxxxx.MP4.
 *     Thread "decode": reads that file as it grows (video_core.c) and
 *     writes ready-to-draw frames to NZVxxxx.FRM (w*h bytes each, palette
 *     indices) and 22050 Hz mono PCM to NZVxxxx.WAV.
 *  3. The window plays from those files: waveOut for the sound (its clock
 *     drives the pictures), ONE fixed frame buffer + BITMAPINFO drawn with
 *     StretchDIBits (no GDI object per frame). Playback starts after a
 *     buffer; "Pre-caricamento" also waits until the decoder can no longer
 *     be overtaken on a slow CPU.
 *  4. All three files are deleted when the video is closed or stopped
 *     (and left-overs of a crash at the next start).
 */
#include "app.h"
#include "net_tls.h"
#include "net_async.h"
#include "video_core.h"
#include "extractors.h"
#include "ui_res.h"
#include <mmsystem.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define VW_CLASS   "NotZillaVideo"
#define DISP_W     480
#define DISP_H     360
#define AUD_BUFS   4
#define AUD_CHUNK  (VC_AUDIO_RATE / 2)            /* 0.5 s per waveOut buffer */
#define TIMER_ID   1

enum { IDV_PLAY = 300, IDV_STOP, IDV_RES, IDV_COL, IDV_FPS, IDV_BUF, IDV_APPLY };
enum { ST_IDLE, ST_FETCH, ST_BUFFER, ST_PLAY, ST_PAUSE, ST_REBUFFER, ST_END, ST_ERROR };

static const int res_w[4] = { 120, 160, 240, 320 }, res_h[4] = { 90, 120, 180, 240 };
static const int fps_v[4] = { 6, 10, 12, 15 };

/* ---- settings ([Video] in NOTZILLA.INI) ---- */
static int  opt_res = 1, opt_col = 2, opt_fps = 2, opt_buf = 1;
static char yt_client_ver[32] = "1.65.10";            /* [Video] ClientVersion (InnerTube ANDROID_VR) */

/* ---- shared with the worker threads ---- */
typedef struct {
    char            id[16];
    char            title[200];
    char            stream[2048];
    char            mp4_path[MAX_PATH], frm_path[MAX_PATH], wav_path[MAX_PATH];
    int             w, h, mode, fps;
    volatile LONG   cancel;
    volatile LONG   dl_bytes, dl_total, dl_done, dl_failed;   /* download */
    volatile LONG   frames, samples, dec_done, dec_failed;    /* decode */
    volatile LONG   media_ms, wall_ms;                         /* decoder speed */
    volatile LONG   duration_ms, has_audio, ready;             /* after the header */
    char            error[400];
    char            direct_err[400];                       /* why YouTube direct failed */
    double          dur_hint;                              /* nzmp4: duration from the web page */
    int             chunked;                               /* googlevideo: &range= pieces */
    HANDLE          log;                                   /* NZVIDEO.LOG: every attempt */
    char            inst[24][128];                         /* copied from the list at start */
    int             ninst;
    char            trying[160];                           /* status while looking for the stream */
    net_request     req_api, req_vid;
    HANDLE          th_main, th_dl;
    HANDLE          dl_file, frm_out, wav_out;      /* owned by the worker threads */
} vsess;

static vsess   *V;                     /* current session, NULL = none */
static HWND     vw, b_play, b_stop, c_res, c_col, c_fps, c_buf, b_apply;
static int      state;
static uint8_t *pix;                   /* the one frame buffer */
static struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bmi;
static HPALETTE vpal;
static int      ov_failed;                 /* overlay asked for but not available */
static HANDLE   rd_frm, rd_wav;
static int      shown_k = -1;
/* audio */
static HWAVEOUT wo;
static WAVEHDR  wh[AUD_BUFS];
static char    *abuf[AUD_BUFS];
static LONG     aud_next;              /* next sample to queue */
static double   base_t;                /* media time at the last waveOutReset / start */
static DWORD    tick0, paused_at;      /* clock without audio */
static char     status[200];
static char     cur_id[16], cur_title[200];
/* nzmp4:URL#t=title&d=seconds - any MP4 (PeerTube, archive.org): no stream search */
#define MP4_ID "MP4"
static char     cur_mp4[2048], cur_mp4_title[200];
static double   cur_mp4_dur;

static void utf8_to_1252(const char *in, char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t o = 0;
    while (*p && o + 1 < cap) {
        uint32_t c = *p++;
        if (c >= 0xC0) {
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            c &= 0x3F >> extra;
            while (extra-- && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 0x3F);
        }
        c = sp_cp_to_cp1252(c);
        out[o++] = (char)(c ? c : '?');
    }
    out[o] = 0;
}

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */
static void load_opts(void)
{
    const char *ini = prefs_path();
    opt_res = (int)GetPrivateProfileIntA("Video", "Risoluzione", 1, ini);
    opt_col = (int)GetPrivateProfileIntA("Video", "Colori", 2, ini);
    opt_fps = (int)GetPrivateProfileIntA("Video", "FPS", 2, ini);
    opt_buf = (int)GetPrivateProfileIntA("Video", "Buffering", 1, ini);
    if (opt_res < 0 || opt_res > 3) opt_res = 1;
    if (opt_col < 0 || opt_col > 3) opt_col = 2;
    if (opt_fps < 0 || opt_fps > 3) opt_fps = 2;
    if (opt_buf < 0 || opt_buf > 1) opt_buf = 1;
    GetPrivateProfileStringA("Video", "ClientVersion", "1.65.10", yt_client_ver, sizeof yt_client_ver, ini);
}

static void save_opts(void)
{
    const char *ini = prefs_path();
    char b[8];
    snprintf(b, sizeof b, "%d", opt_res); WritePrivateProfileStringA("Video", "Risoluzione", b, ini);
    snprintf(b, sizeof b, "%d", opt_col); WritePrivateProfileStringA("Video", "Colori", b, ini);
    snprintf(b, sizeof b, "%d", opt_fps); WritePrivateProfileStringA("Video", "FPS", b, ini);
    snprintf(b, sizeof b, "%d", opt_buf); WritePrivateProfileStringA("Video", "Buffering", b, ini);
}

/* ------------------------------------------------------------------ */
/* Temp files                                                          */
/* ------------------------------------------------------------------ */
static void temp_dir(char *out, size_t cap)
{
    DWORD n = GetTempPathA((DWORD)cap, out);
    if (!n || n >= cap) snprintf(out, cap, "C:\\");
    else if (out[n - 1] != '\\') snprintf(out + n, cap - n, "\\");
}

/* NZV*.MP4/FRM/WAV left behind by a crash */
static void clean_leftovers(void)
{
    char dir[MAX_PATH], pat[MAX_PATH], f[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    temp_dir(dir, sizeof dir);
    snprintf(pat, sizeof pat, "%sNZV*.*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        snprintf(f, sizeof f, "%s%s", dir, fd.cFileName);
        DeleteFileA(f);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* ------------------------------------------------------------------ */
/* Worker threads                                                      */
/* ------------------------------------------------------------------ */
typedef struct { char *d; size_t n, cap; } membuf;

/* NZVIDEO.LOG next to NOTZILLA.INI: what each source answered (for bug reports) */
static void vlog(vsess *s, const char *what, const char *res)
{
    char line[1300];
    DWORD wr;
    SYSTEMTIME t;
    if (!s->log || s->log == INVALID_HANDLE_VALUE) return;
    GetLocalTime(&t);
    snprintf(line, sizeof line, "%02d:%02d:%02d %s %s -> %s\r\n", t.wHour, t.wMinute, t.wSecond, s->id, what, res);
    WriteFile(s->log, line, (DWORD)strlen(line), &wr, NULL);
}

static int api_data(void *u, const char *d, size_t n)
{
    membuf *m = (membuf *)u;
    if (m->n + n + 1 > m->cap) {
        size_t nc = (m->n + n + 1) * 2;
        char *nd;
        if (nc > 2u * 1024u * 1024u) return 1;
        nd = (char *)realloc(m->d, nc);
        if (!nd) return 1;
        m->d = nd; m->cap = nc;
    }
    memcpy(m->d + m->n, d, n); m->n += n; m->d[m->n] = 0;
    return 0;
}

/* is the video really there? headers only, then hang up */
typedef struct { int res; char ct[64], fin[160], body[120]; size_t nb; } probe_t;

static int probe_hdr(void *u, int status, const char *final_url, const char *ct, long len)
{
    probe_t *p = (probe_t *)u;
    (void)len;
    snprintf(p->ct, sizeof p->ct, "%s", ct ? ct : "");
    snprintf(p->fin, sizeof p->fin, "%s", final_url ? final_url : "");
    p->res = (status == 200 || status == 206) && (!ct || !*ct || strstr(ct, "video") || strstr(ct, "octet")) ? 1 : -status;
    return p->res == 1;                          /* not a video: read a little of the body for the log */
}
static int probe_data(void *u, const char *d, size_t n)
{
    probe_t *p = (probe_t *)u;
    size_t i;
    for (i = 0; i < n && p->nb + 1 < sizeof p->body; i++) {
        char c = d[i];
        p->body[p->nb++] = (c == '\r' || c == '\n' || c == '\t' || (unsigned char)c < 32) ? ' ' : c;
    }
    p->body[p->nb] = 0;
    return p->nb + 1 >= sizeof p->body;
}

static int probe_stream(vsess *s, const char *url)
{
    net_request *r = &s->req_api;
    probe_t p;
    memset(&p, 0, sizeof p);
    r->seed[29] ^= (unsigned char)GetTickCount();
    snprintf(r->url, sizeof r->url, "%s", url);
    r->accept = "video/mp4,*/*;q=0.5";
    r->max_bytes = 4096;
    r->cancel = &s->cancel;
    r->on_header = probe_hdr;
    r->on_data = probe_data;
    r->user = &p;
    net_fetch(r);
    if (p.res < 0) {
        char d[400];
        snprintf(s->error, sizeof s->error, "%.120s: il video risponde %d (flusso bloccato dall'istanza o da YouTube)", url, -p.res);
        snprintf(d, sizeof d, "risposta %d, tipo \"%s\", finale %s, inizio: %s", -p.res, p.ct, p.fin, p.body);
        vlog(s, "  dettaglio", d);
    } else if (p.res == 0 && r->error[0]) snprintf(s->error, sizeof s->error, "video: %s", r->error);
    return p.res == 1;
}

/* ask one instance; 1 = stream URL found */
static int ask_instance(vsess *s, const char *inst)
{
    membuf m = { 0, 0, 0 };
    net_request *r = &s->req_api;
    char base[256];
    size_t n;
    int ok = 0, piped;
    if (!inst[0]) return 0;
    s->req_api.seed[31] ^= (unsigned char)(GetTickCount() ^ (DWORD)strlen(inst));     /* new TLS randoms per try */
    s->req_api.seed[30] ^= (unsigned char)(GetTickCount() >> 8);
    snprintf(base, sizeof base, "%s", inst);
    n = strlen(base);
    while (n && base[n - 1] == '/') base[--n] = 0;
    piped = strstr(base, "piped") != NULL;
    if (piped) snprintf(r->url, sizeof r->url, "%s/streams/%s", base, s->id);
    else snprintf(r->url, sizeof r->url, "%s/api/v1/videos/%s?local=true&fields=title,formatStreams", base, s->id);
    r->accept = "application/json";
    r->max_bytes = 2u * 1024u * 1024u;
    r->cancel = &s->cancel;
    r->on_header = NULL;
    r->on_data = api_data;
    r->user = &m;
    r->post = NULL; r->post_len = 0; r->extra_headers = NULL;
    if (net_fetch(r) == NET_OK && r->status == 200 && m.d)
        ok = yt_pick_stream(m.d, m.n, base, s->stream, sizeof s->stream, s->title, sizeof s->title);
    free(m.d); m.d = NULL;
    if (s->cancel) return 0;
    if (!ok) {
        char st[16];
        snprintf(st, sizeof st, "HTTP %d", r->status);
        vlog(s, base, r->error[0] ? r->error : r->status != 200 ? st : "senza itag 18");
        if (r->error[0]) snprintf(s->error, sizeof s->error, "%s: %s", base, r->error);
        else if (r->status != 200) snprintf(s->error, sizeof s->error, T("%s ha risposto %d (istanza bloccata o video non disponibile)"), base, r->status);
        else snprintf(s->error, sizeof s->error, T("%s: nessun flusso 360p MP4 (itag 18) per questo video"), base);
    }
    if (ok && !probe_stream(s, s->stream)) ok = 0;
    if (!ok && !piped && !s->cancel) {          /* Invidious' own proxy for itag 18, even if not listed */
        char alt[400], keep[200];
        snprintf(keep, sizeof keep, "%s", s->error);
        snprintf(alt, sizeof alt, "%s/latest_version?id=%s&itag=18&local=true", base, s->id);
        if (probe_stream(s, alt)) { snprintf(s->stream, sizeof s->stream, "%s", alt); vlog(s, alt, "OK"); return 1; }
        vlog(s, alt, s->error);
        if (keep[0]) snprintf(s->error, sizeof s->error, "%s", keep);
        return 0;
    }
    return ok;
}

/* ---- direct: YouTube's player API (InnerTube) ----
 * No JavaScript and no signature deciphering: these clients get plain
 * stream URLs. YouTube may answer LOGIN_REQUIRED ("confirm you're not a
 * bot") to an anonymous request: a visitorData taken from an ordinary
 * m.youtube.com page makes the request look like a normal visit, then
 * the clients are tried in order (Antonio, Dec 10). */
typedef struct { const char *name, *ver; int num; const char *ua, *extra; int auth; const char *ctx; } yt_client;
static char direct_headers[7000];            /* headers of the player request (login cookies included) */
static char video_headers[700];              /* the same client, without login: for googlevideo */
static int  direct_won;                      /* direct worked last time: try it first */

static void client_list(yt_client *c, int *n)
{
    static char vr_ua[200];
    int k = 0;
    memset(c, 0, 5 * sizeof *c);
    if (yt_login_active()) {
        /* signed in (Strumenti > Accesso a YouTube): the TV client with the
           account's cookies, as yt-dlp does with --cookies */
        c[0].name = "TVHTML5"; c[0].ver = "5.20260707"; c[0].num = 7;
        c[0].ua = "Mozilla/5.0 (ChromiumStylePlatform) Cobalt/Version";
        c[0].extra = ""; c[0].auth = 1;
        k = 1;
        c++;
    }
    /* VISIONOS first: the client yt-dlp uses by default without a JS
       runtime (yt-dlp master, Dec 2026); ANDROID_VR 1.65.10 has been
       answered LOGIN_REQUIRED / 403 since Aug 2026 but is kept as a reserve */
    c[0].name = "VISIONOS"; c[0].ver = "1.02"; c[0].num = 101;
    c[0].ua = "Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";
    c[0].extra = ",\"deviceMake\":\"Apple\",\"deviceModel\":\"RealityDevice17,1\","
                 "\"osName\":\"visionOS\",\"osVersion\":\"26.5.23O471\"";
    snprintf(vr_ua, sizeof vr_ua, "com.google.android.apps.youtube.vr.oculus/%s (Linux; U; Android 12L; "
             "eureka-user Build/SQ3A.220605.009.A1) gzip", yt_client_ver);
    /* TVHTML5_SIMPLY_EMBEDDED_PLAYER 2.0 was tried (Dec 10): YouTube answers
       "non più supportato", so it is not in the list */
    c[1].name = "ANDROID_VR"; c[1].ver = yt_client_ver; c[1].num = 28; c[1].ua = vr_ua;
    c[1].extra = ",\"deviceMake\":\"Oculus\",\"deviceModel\":\"Quest 3\",\"androidSdkVersion\":32,"
                 "\"osName\":\"Android\",\"osVersion\":\"12L\"";
    *n = 2 + k;
}

/* visitorData from an ordinary page visit (m.youtube.com/watch) */
static void get_visitor(vsess *s, char *out, size_t cap)
{
    static const char *const marks[] = { "\"visitorData\":\"", "\"VISITOR_DATA\":\"", "visitorData\\x22:\\x22", "VISITOR_DATA\\x22:\\x22" };
    membuf m = { 0, 0, 0 };
    net_request *r = &s->req_api;
    size_t i;
    out[0] = 0;
    r->seed[26] ^= (unsigned char)GetTickCount();
    snprintf(r->url, sizeof r->url, "https://m.youtube.com/watch?v=%s", s->id);
    r->accept = NULL;
    r->post = NULL; r->post_len = 0;
    r->extra_headers = "User-Agent: Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) "
                       "Chrome/124.0.0.0 Mobile Safari/537.36\r\nCookie: SOCS=CAI; CONSENT=YES+1\r\n";
    r->max_bytes = 2u * 1024u * 1024u;
    r->cancel = &s->cancel;
    r->on_header = NULL;
    r->on_data = api_data;
    r->user = &m;
    net_fetch(r);
    r->extra_headers = NULL;
    for (i = 0; m.d && i < sizeof marks / sizeof marks[0] && !out[0]; i++) {
        const char *p = strstr(m.d, marks[i]);
        if (p) {
            size_t k = 0;
            p += strlen(marks[i]);
            while (p[k] && p[k] != '"' && p[k] != '\\' && k + 1 < cap) { out[k] = p[k]; k++; }
            out[k] = 0;
        }
    }
    free(m.d);
    vlog(s, "visitorData", out[0] ? out : "non trovato");
}

static int ask_client(vsess *s, const yt_client *c, const char *visitor, char *err, size_t ecap)
{
    membuf m = { 0, 0, 0 };
    net_request *r = &s->req_api;
    char body[900], vh[200], what[64];
    int ok = 0;
    vh[0] = 0;
    if (visitor[0]) snprintf(vh, sizeof vh, "X-Goog-Visitor-Id: %s\r\n", visitor);
    snprintf(video_headers, sizeof video_headers, "User-Agent: %s\r\n", c->ua);
    {
        char login[6500];
        login[0] = 0;
        if (c->auth) yt_login_headers(login, sizeof login, "https://www.youtube.com");
        snprintf(direct_headers, sizeof direct_headers,
                 "User-Agent: %s\r\nContent-Type: application/json\r\nX-YouTube-Client-Name: %d\r\n"
                 "X-YouTube-Client-Version: %s\r\nOrigin: https://www.youtube.com\r\n%s%s%s", c->ua, c->num, c->ver,
                 c->ctx ? "Referer: https://www.youtube.com/\r\n" : "", vh, login);
    }
    snprintf(body, sizeof body,
             "{\"context\":{\"client\":{\"clientName\":\"%s\",\"clientVersion\":\"%s\"%s,\"hl\":\"%s\",\"gl\":\"IT\"%s%s%s}%s},"
             "\"videoId\":\"%s\",\"contentCheckOk\":true,\"racyCheckOk\":true}",
             c->name, c->ver, c->extra, lang_code(lang_get()),
             visitor[0] ? ",\"visitorData\":\"" : "", visitor, visitor[0] ? "\"" : "", c->ctx ? c->ctx : "", s->id);
    r->seed[28] ^= (unsigned char)(GetTickCount() + c->num);
    snprintf(r->url, sizeof r->url, "https://www.youtube.com/youtubei/v1/player?prettyPrint=false");
    r->accept = "application/json";
    r->post = body; r->post_len = strlen(body);
    r->extra_headers = direct_headers;
    r->max_bytes = 2u * 1024u * 1024u;
    r->cancel = &s->cancel;
    r->on_header = NULL;
    r->on_data = api_data;
    r->user = &m;
    err[0] = 0;
    if (net_fetch(r) == NET_OK && r->status == 200 && m.d)
        ok = yt_pick_innertube(m.d, m.n, s->stream, sizeof s->stream, s->title, sizeof s->title, err, ecap);
    else if (!s->cancel)
        snprintf(err, ecap, "HTTP %d %s", r->status, r->error);
    if (!ok && r->status == 200 && m.d && !strstr(err, "LOGIN_REQUIRED")) {
        char sum[900], what[64];
        yt_innertube_summary(m.d, m.n, sum, sizeof sum);
        snprintf(what, sizeof what, "  formati %s", c->name);
        vlog(s, what, sum);
    }
    free(m.d);
    r->post = NULL; r->post_len = 0;
    if (ok) {
        ok = probe_stream(s, s->stream);             /* same client headers for the video */
        if (!ok) snprintf(err, ecap, "%.180s", s->error);
    }
    r->extra_headers = NULL;
    snprintf(what, sizeof what, "player %s %s", c->name, c->ver);
    vlog(s, what, ok ? "OK" : err);
    return ok;
}

static int ask_direct(vsess *s)
{
    yt_client cl[5];
    char visitor[160], err[200], all[400];
    int n, i;
    size_t k;
    client_list(cl, &n);
    get_visitor(s, visitor, sizeof visitor);
    all[0] = 0;
    for (i = 0; i <= n && !s->cancel; i++) {
        /* last round: the first client again without visitorData */
        const yt_client *c = &cl[i < n ? i : 0];
        if (i == n && !visitor[0]) break;
        if (ask_client(s, c, i < n ? visitor : "", err, sizeof err)) {
            s->req_vid.extra_headers = video_headers;
            direct_won = 1;
            return 1;
        }
        k = strlen(all);
        if (k < sizeof all - 8 && (i < n))
            snprintf(all + k, sizeof all - k, "%s%s: %.120s", k ? "\n" : "", c->name, err);
    }
    direct_won = 0;
    if (!s->cancel) {
        snprintf(s->error, sizeof s->error, T("YouTube diretto: %.330s"), all[0] ? all : T("risposta non valida"));
        snprintf(s->direct_err, sizeof s->direct_err, "%s", s->error);
    }
    return 0;
}

/* every instance in order; if none works, a search for new ones (yt_discover.c) */
static int find_stream(vsess *s)
{
    int i;
    char first_err[200], got[128];
    long seq;
    DWORD t0;
    first_err[0] = 0;
    if (direct_won && !s->cancel) {
        snprintf(s->trying, sizeof s->trying, T("Chiedo il video direttamente a YouTube..."));
        if (ask_direct(s)) return 1;
    }
    for (i = 0; i < s->ninst && !s->cancel; i++) {
        if (i == 6 && !direct_won) {                            /* enough instances: YouTube directly */
            snprintf(s->trying, sizeof s->trying, T("Le istanze non rispondono: chiedo il video direttamente a YouTube..."));
            if (ask_direct(s)) return 1;
            if (!s->cancel) snprintf(first_err + strlen(first_err), sizeof first_err - strlen(first_err), " / %s", s->error);
        }
        const char *h = strncmp(s->inst[i], "https://", 8) ? s->inst[i] : s->inst[i] + 8;
        snprintf(s->trying, sizeof s->trying, T("Provo l'istanza %s (%d di %d)..."), h, i + 1, s->ninst);
        if (ask_instance(s, s->inst[i])) {
            if (i > 0) {                                        /* the UI thread promotes it and saves Ultima */
                char *c = (char *)malloc(strlen(s->inst[i]) + 1);
                if (c) { strcpy(c, s->inst[i]); if (!PostMessageA(g_app.main, WM_YT_FOUND, 0, (LPARAM)c)) free(c); }
            }
            return 1;
        }
        if (!first_err[0]) snprintf(first_err, sizeof first_err, "%s", s->error);
    }
    if (s->cancel) return 0;
    if (s->ninst <= 6 && !direct_won) {
        snprintf(s->trying, sizeof s->trying, T("Le istanze non rispondono: chiedo il video direttamente a YouTube..."));
        if (ask_direct(s)) return 1;
        if (!s->cancel) snprintf(first_err + strlen(first_err), sizeof first_err - strlen(first_err), " / %s", s->error);
    }
    if (s->cancel) return 0;
    /* none: ask the UI thread to search the public lists, wait for the result */
    snprintf(s->trying, sizeof s->trying, T("Nessuna istanza risponde: cerco istanze nuove in Internet..."));
    seq = yt_discover_seq();
    PostMessageA(g_app.main, WM_YT_DISCOVER, 0, 0);
    t0 = GetTickCount();
    while (!s->cancel && !yt_discover_running() && GetTickCount() - t0 < 3000) Sleep(100);
    while (!s->cancel && yt_discover_running() && GetTickCount() - t0 < 180000) Sleep(200);
    if (!s->cancel && yt_discover_result(seq, got, sizeof got)) {
        snprintf(s->trying, sizeof s->trying, T("Provo l'istanza nuova %s..."), got + 8);
        if (ask_instance(s, got)) return 1;
    }
    if (!s->cancel) {
        if (s->direct_err[0]) snprintf(s->error, sizeof s->error, "%s", s->direct_err);
        else snprintf(s->error, sizeof s->error, T("nessuna fonte ha dato il video: %.170s"), first_err);
        vlog(s, "FINE", s->error);
    }
    return 0;
}

static int dl_header(void *u, int status, const char *final_url, const char *ct, long len)
{
    vsess *s = (vsess *)u;
    if (status != 200 && status != 206) {
        if (!s->error[0]) snprintf(s->error, sizeof s->error, "download del video: il server risponde %d", status);
        return 1;
    }
    if (!s->chunked) InterlockedExchange(&s->dl_total, len > 0 ? len : -1);
    return 0;
}

static int dl_data(void *u, const char *d, size_t n)
{
    vsess *s = (vsess *)u;
    DWORD wr;
    if (s->cancel) return 1;
    if (!WriteFile(s->dl_file, d, (DWORD)n, &wr, NULL) || wr != n) {
        snprintf(s->error, sizeof s->error, T("disco pieno: impossibile scrivere il video in TEMP"));
        return 1;
    }
    InterlockedExchangeAdd(&s->dl_bytes, (LONG)n);
    return 0;
}

static DWORD WINAPI download_thread(void *arg)
{
    vsess *s = (vsess *)arg;
    net_request *r = &s->req_vid;
    int rc;
    const char *cl = strstr(s->stream, "clen=");
    long total = cl ? atol(cl + 5) : 0;
    r->accept = "video/mp4,*/*;q=0.5";
    r->cancel = &s->cancel;
    r->on_header = dl_header;
    r->on_data = dl_data;
    r->user = s;
    if (strstr(s->stream, "googlevideo.com") && total > 0) {
        /* YouTube's servers slow down or cut long single requests: 4 MB pieces (&range=), like yt-dlp */
        const long piece = 4L * 1024 * 1024;
        long off = 0;
        s->chunked = 1;
        InterlockedExchange(&s->dl_total, total);
        rc = NET_OK;
        while (off < total && !s->cancel) {
            long before = s->dl_bytes, end = off + piece - 1;
            if (end >= total) end = total - 1;
            snprintf(r->url, sizeof r->url, "%s&range=%ld-%ld", s->stream, off, end);
            r->max_bytes = (size_t)piece + 1024;
            r->seed[27] ^= (unsigned char)(off >> 12);
            rc = net_fetch(r);
            if (rc != NET_OK) break;
            if (s->dl_bytes == before) { rc = NET_E_HTTP; break; }
            off += s->dl_bytes - before;
        }
    } else {
        snprintf(r->url, sizeof r->url, "%s", s->stream);
        r->max_bytes = 600u * 1024u * 1024u;
        rc = net_fetch(r);
    }
    if (rc != NET_OK && !s->cancel) {
        if (!s->error[0]) snprintf(s->error, sizeof s->error, "download del video: %s", r->error[0] ? r->error : "interrotto");
        InterlockedExchange(&s->dl_failed, 1);
    }
    if (s->dl_total <= 0) InterlockedExchange(&s->dl_total, s->dl_bytes);
    InterlockedExchange(&s->dl_done, 1);
    return 0;
}

/* reader for the demuxer: waits for the bytes to arrive, 64 KB read-ahead */
typedef struct { vsess *s; HANDLE f; int64_t c_off; DWORD c_len; char c[65536]; } mp4_reader;

static int wait_bytes(vsess *s, int64_t end)
{
    while (!s->cancel) {
        if ((int64_t)s->dl_bytes >= end) return 1;
        if (s->dl_done) return (int64_t)s->dl_bytes >= end;
        Sleep(40);
    }
    return 0;
}

static int file_read(HANDLE f, int64_t off, void *buf, DWORD n)
{
    DWORD rd = 0;
    if (SetFilePointer(f, (LONG)off, NULL, FILE_BEGIN) == 0xFFFFFFFF && GetLastError() != NO_ERROR) return 0;
    return ReadFile(f, buf, n, &rd, NULL) && rd == n;
}

static int mp4_read(int64_t off, void *buf, size_t size, void *tok)
{
    mp4_reader *m = (mp4_reader *)tok;
    if (off < 0 || off > 0x7FFFFFFF) return 1;
    if (off >= m->c_off && off + (int64_t)size <= m->c_off + m->c_len) {
        memcpy(buf, m->c + (off - m->c_off), size);
        return 0;
    }
    if (!wait_bytes(m->s, off + (int64_t)size)) return 1;
    if (size >= sizeof m->c) return file_read(m->f, off, buf, (DWORD)size) ? 0 : 1;
    {
        int64_t avail = (int64_t)m->s->dl_bytes - off;
        DWORD n = (DWORD)(avail > (int64_t)sizeof m->c ? (int64_t)sizeof m->c : avail);
        if (n < size) n = (DWORD)size;
        if (!file_read(m->f, off, m->c, n)) { m->c_len = 0; return 1; }
        m->c_off = off; m->c_len = n;
        memcpy(buf, m->c, size);
    }
    return 0;
}

static int sink_frame(void *u, const uint8_t *p, unsigned k)
{
    vsess *s = (vsess *)u;
    DWORD wr, n = (DWORD)(s->w * s->h * VC_BPP(s->mode));
    if (s->cancel) return 1;
    if (!WriteFile(s->frm_out, p, n, &wr, NULL) || wr != n) {
        snprintf(s->error, sizeof s->error, T("disco pieno: impossibile salvare i fotogrammi in TEMP"));
        return 1;
    }
    InterlockedExchange(&s->frames, (LONG)k + 1);
    return 0;
}

static int sink_audio(void *u, const int16_t *pcm, unsigned n)
{
    vsess *s = (vsess *)u;
    DWORD wr;
    if (s->cancel) return 1;
    if (!WriteFile(s->wav_out, pcm, n * 2, &wr, NULL) || wr != n * 2) {
        snprintf(s->error, sizeof s->error, T("disco pieno: impossibile salvare l'audio in TEMP"));
        return 1;
    }
    InterlockedExchangeAdd(&s->samples, (LONG)n);
    return 0;
}

static void wav_header(HANDLE f, DWORD data_bytes)
{
    unsigned char h[44];
    DWORD wr, rate = VC_AUDIO_RATE, v;
    memcpy(h, "RIFF", 4); v = 36 + data_bytes; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8); v = 16; memcpy(h + 16, &v, 4);
    h[20] = 1; h[21] = 0; h[22] = 1; h[23] = 0;                       /* PCM, mono */
    memcpy(h + 24, &rate, 4); v = rate * 2; memcpy(h + 28, &v, 4);
    h[32] = 2; h[33] = 0; h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4); memcpy(h + 40, &data_bytes, 4);
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    WriteFile(f, h, 44, &wr, NULL);
}

static int disk_free_mb(const char *dir)
{
    char root[4];
    DWORD spc, bps, fc, tc;
    root[0] = dir[0]; root[1] = ':'; root[2] = '\\'; root[3] = 0;
    if (!GetDiskFreeSpaceA(root, &spc, &bps, &fc, &tc)) return 100000;
    return (int)((double)fc * spc * bps / (1024.0 * 1024.0));
}

static DWORD WINAPI main_thread(void *arg)
{
    vsess *s = (vsess *)arg;
    mp4_reader *rdr = NULL;
    vc_session *vc = NULL;
    vc_params p;
    vc_info info;
    DWORD tid, t0;
    int r;

    /* 1. which stream (a direct MP4 link already has it) */
    if (s->stream[0]) vlog(s, "MP4", s->stream);
    else if (!find_stream(s)) goto fail;
    if (s->cancel) goto out;
    s->error[0] = 0;

    /* 2. download in the background */
    s->dl_file = CreateFileA(s->mp4_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (s->dl_file == INVALID_HANDLE_VALUE) { snprintf(s->error, sizeof s->error, T("impossibile creare %s"), s->mp4_path); goto fail; }
    s->th_dl = CreateThread(NULL, 0, download_thread, s, 0, &tid);
    if (!s->th_dl) { snprintf(s->error, sizeof s->error, T("impossibile avviare il download")); goto fail; }

    /* 3. decode as the file grows */
    rdr = (mp4_reader *)calloc(1, sizeof *rdr);
    if (!rdr) goto fail;
    rdr->s = s;
    rdr->f = CreateFileA(s->mp4_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    s->frm_out = CreateFileA(s->frm_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    s->wav_out = CreateFileA(s->wav_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (rdr->f == INVALID_HANDLE_VALUE || s->frm_out == INVALID_HANDLE_VALUE || s->wav_out == INVALID_HANDLE_VALUE) {
        snprintf(s->error, sizeof s->error, T("impossibile creare i file temporanei in TEMP"));
        goto fail;
    }
    wav_header(s->wav_out, 0);
    while (!s->cancel && s->dl_total == 0 && !s->dl_done) Sleep(40);       /* size from the header */
    if (s->cancel) goto out;
    if (s->dl_total < 0) while (!s->cancel && !s->dl_done) Sleep(100);     /* no Content-Length: wait */
    if (s->dl_failed && s->dl_bytes < 1024) goto fail;
    memset(&p, 0, sizeof p);
    p.out_w = s->w; p.out_h = s->h; p.mode = s->mode; p.fps = s->fps;
    p.read = mp4_read; p.read_token = rdr;
    p.frame = sink_frame; p.audio = sink_audio; p.user = s;
    p.file_size = s->dl_total > 0 ? s->dl_total : s->dl_bytes;
    p.duration_hint = s->dur_hint;
    vc = vc_open(&p, &info);
    if (!vc) { if (!s->cancel) snprintf(s->error, sizeof s->error, "%s", info.error); goto fail; }
    InterlockedExchange(&s->duration_ms, (LONG)(info.duration * 1000.0));
    InterlockedExchange(&s->has_audio, info.has_audio);
    {   /* frames + sound + the MP4 itself must fit on the disk */
        char dir[MAX_PATH];
        double need = info.duration * ((double)s->fps * s->w * s->h * VC_BPP(s->mode) + VC_AUDIO_RATE * 2.0) / (1024.0 * 1024.0) + 20;
        temp_dir(dir, sizeof dir);
        if (need > disk_free_mb(dir)) {
            snprintf(s->error, sizeof s->error, T("spazio insufficiente in TEMP: servono circa %d MB (prova una risoluzione piu' bassa)"), (int)need);
            goto fail;
        }
    }
    InterlockedExchange(&s->ready, 1);
    t0 = GetTickCount();
    while ((r = vc_step(vc, &info)) == 1 && !s->cancel) {
        InterlockedExchange(&s->media_ms, (LONG)(info.media_time * 1000.0));
        InterlockedExchange(&s->wall_ms, (LONG)(GetTickCount() - t0));
    }
    if (r < 0 && !s->cancel) {
        /* a cut download ends the video where it stopped, it is not an error */
        if (!s->dl_failed && !s->error[0]) snprintf(s->error, sizeof s->error, "%s", info.error);
        if (!s->frames) goto fail;
    }
    wav_header(s->wav_out, (DWORD)s->samples * 2);
    InterlockedExchange(&s->dec_done, 1);
    goto out;
fail:
    InterlockedExchange(&s->dec_failed, 1);
    InterlockedExchange(&s->dec_done, 1);
out:
    vc_close(vc);
    if (rdr) { if (rdr->f && rdr->f != INVALID_HANDLE_VALUE) CloseHandle(rdr->f); free(rdr); }
    if (s->th_dl) {
        if (s->dec_failed) InterlockedExchange(&s->cancel, 1);   /* nothing to play: stop downloading */
        WaitForSingleObject(s->th_dl, INFINITE);
        CloseHandle(s->th_dl); s->th_dl = NULL;
    }
    if (s->dl_file && s->dl_file != INVALID_HANDLE_VALUE) { CloseHandle(s->dl_file); }
    s->dl_file = NULL;
    if (s->frm_out && s->frm_out != INVALID_HANDLE_VALUE) CloseHandle(s->frm_out);
    if (s->wav_out && s->wav_out != INVALID_HANDLE_VALUE) CloseHandle(s->wav_out);
    s->frm_out = s->wav_out = NULL;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Playback                                                            */
/* ------------------------------------------------------------------ */
static void audio_close(void)
{
    int i;
    if (!wo) return;
    waveOutReset(wo);
    for (i = 0; i < AUD_BUFS; i++) if (wh[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, &wh[i], sizeof wh[i]);
    waveOutClose(wo);
    wo = NULL;
}

static int audio_open(void)
{
    WAVEFORMATEX wf;
    int i;
    memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 1; wf.nSamplesPerSec = VC_AUDIO_RATE;
    wf.wBitsPerSample = 16; wf.nBlockAlign = 2; wf.nAvgBytesPerSec = VC_AUDIO_RATE * 2;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { wo = NULL; return 0; }
    for (i = 0; i < AUD_BUFS; i++) {
        memset(&wh[i], 0, sizeof wh[i]);
        wh[i].lpData = abuf[i]; wh[i].dwBufferLength = AUD_CHUNK * 2;
        waveOutPrepareHeader(wo, &wh[i], sizeof wh[i]);
        wh[i].dwFlags |= WHDR_DONE;                    /* free to fill */
    }
    return 1;
}

/* seconds of media played */
static double clock_now(void)
{
    if (wo) {
        MMTIME mt;
        mt.wType = TIME_SAMPLES;
        if (waveOutGetPosition(wo, &mt, sizeof mt) == MMSYSERR_NOERROR) {
            if (mt.wType == TIME_SAMPLES) return base_t + (double)mt.u.sample / VC_AUDIO_RATE;
            if (mt.wType == TIME_BYTES) return base_t + (double)mt.u.cb / (2.0 * VC_AUDIO_RATE);
            if (mt.wType == TIME_MS) return base_t + (double)mt.u.ms / 1000.0;
        }
    }
    if (state == ST_PLAY) return base_t + (double)(GetTickCount() - tick0) / 1000.0;
    return base_t + (double)(paused_at - tick0) / 1000.0;
}

static double buffered_to(void)             /* media time ready on disk */
{
    double v = (double)V->frames / V->fps;
    if (V->has_audio) { double a = (double)V->samples / VC_AUDIO_RATE; if (a < v) v = a; }
    return v;
}

/* queue the sound that is ready; 0 = ran out (re-buffer) */
static int audio_feed(void)
{
    int i, queued = 0;
    if (!wo) return 1;
    for (i = 0; i < AUD_BUFS; i++) {
        LONG have = V->samples - aud_next, n;
        DWORD rd = 0;
        if (!(wh[i].dwFlags & WHDR_DONE)) { queued++; continue; }
        if (have <= 0) continue;
        if (have < AUD_CHUNK && !V->dec_done) continue;         /* wait for a full chunk */
        n = have > AUD_CHUNK ? AUD_CHUNK : have;
        if (SetFilePointer(rd_wav, 44 + aud_next * 2, NULL, FILE_BEGIN) == 0xFFFFFFFF) continue;
        if (!ReadFile(rd_wav, abuf[i], (DWORD)n * 2, &rd, NULL) || rd != (DWORD)n * 2) continue;
        wh[i].dwBufferLength = (DWORD)n * 2;
        wh[i].dwFlags &= ~WHDR_DONE;
        if (waveOutWrite(wo, &wh[i], sizeof wh[i]) == MMSYSERR_NOERROR) { aud_next += n; queued++; }
        else wh[i].dwFlags |= WHDR_DONE;
    }
    return queued > 0;
}

static void show_frame(int k)
{
    DWORD rd = 0, n;
    if (k == shown_k || !V || k < 0 || k >= V->frames) return;
    n = (DWORD)(V->w * V->h * VC_BPP(V->mode));
    if (SetFilePointer(rd_frm, (LONG)((DWORD)k * n), NULL, FILE_BEGIN) == 0xFFFFFFFF) return;
    if (!ReadFile(rd_frm, pix, n, &rd, NULL) || rd != n) return;
    if (V->mode == VC_MODE_YUY2) {                         /* the video card draws it */
        RECT r;
        int first = shown_k < 0;
        SetRect(&r, 8, 8, 8 + DISP_W, 8 + DISP_H);
        shown_k = k;
        dd_ov_show(pix, &r);
        if (first) InvalidateRect(vw, &r, FALSE);          /* paint the colour key once */
        return;
    }
    shown_k = k;
    InvalidateRect(vw, NULL, FALSE);
}

static void seek_to(double t)
{
    double max = buffered_to() - 0.5;
    if (!V || !V->ready) return;
    if (t > max) t = max;
    if (t < 0) t = 0;
    if (wo) waveOutReset(wo);                         /* buffers come back with WHDR_DONE */
    base_t = t;
    aud_next = (LONG)(t * VC_AUDIO_RATE);
    tick0 = paused_at = GetTickCount();
    if (state == ST_END) { state = ST_PLAY; SetWindowTextA(b_play, T("Pausa")); }
    if (state == ST_PAUSE && wo) waveOutPause(wo);
    shown_k = -1;
    show_frame((int)(t * V->fps));
}

static void start_playing(void)
{
    if (V->has_audio && !wo && !audio_open()) InterlockedExchange(&V->has_audio, 0);   /* no sound card: silent */
    if (!rd_frm) rd_frm = CreateFileA(V->frm_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (!rd_wav && V->has_audio) rd_wav = CreateFileA(V->wav_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (rd_frm == INVALID_HANDLE_VALUE) rd_frm = NULL;
    if (rd_wav == INVALID_HANDLE_VALUE) rd_wav = NULL;
    if (!rd_frm) { state = ST_ERROR; snprintf(status, sizeof status, T("Errore: fotogrammi non leggibili")); return; }
    if (V->has_audio && !rd_wav) { audio_close(); InterlockedExchange(&V->has_audio, 0); }
    tick0 = GetTickCount();
    state = ST_PLAY;
    if (wo) waveOutRestart(wo);
    audio_feed();
    SetWindowTextA(b_play, T("Pausa"));
}

/* enough buffered to start (or go on) without stopping again? */
static int can_start(void)
{
    double have = buffered_to() - clock_now(), dur = V->duration_ms / 1000.0, need;
    if (V->dec_done) return V->frames > 0;
    if (!V->ready) return 0;
    if (opt_buf == 0) return have >= 1.5;                       /* Streaming diretto */
    need = 4.0;                                                  /* Pre-caricamento */
    if (V->wall_ms > 2000 && V->media_ms > 0 && dur > 0) {
        /* decoder slower than real time: wait until it cannot be overtaken */
        double speed = (double)V->media_ms / (double)V->wall_ms;
        double rest = dur - buffered_to();
        if (speed < 1.05) { double extra = rest * (1.0 - speed / 1.05); if (extra > need) need = extra; }
    }
    return have >= need;
}

static void stop_session(void);

static void tick(void)
{
    double t;
    int k;
    if (!V) return;
    if (V->dec_failed && V->frames == 0) {
        if (state != ST_ERROR) {
            state = ST_ERROR;
            char box[500];
            snprintf(status, sizeof status, T("Errore: %s"), V->error[0] ? V->error : T("video non disponibile"));
            snprintf(box, sizeof box, "%s\r\n\r\n%s %sNZVIDEO.LOG", status, T("Dettagli:"), app_data_dir());
            MessageBoxA(vw, box, "NotZilla Video", MB_OK | MB_ICONEXCLAMATION);
        }
        return;
    }
    if (V->title[0] && !cur_title[0]) {                 /* UTF-8 title -> CP1252 window caption */
        char t[260];
        utf8_to_1252(V->title, cur_title, sizeof cur_title);
        snprintf(t, sizeof t, "NotZilla Video - %s", cur_title);
        SetWindowTextA(vw, t);
    }
    switch (state) {
    case ST_FETCH: case ST_BUFFER:
        if (V->ready) state = ST_BUFFER;
        if (can_start()) start_playing();
        break;
    case ST_REBUFFER:
        if (can_start()) { state = ST_PLAY; tick0 = GetTickCount() - (DWORD)((clock_now() - base_t) * 1000.0); if (wo) waveOutRestart(wo); }
        break;
    case ST_PLAY:
        if (!audio_feed() && wo && !V->dec_done) {              /* sound ran out: wait for the decoder */
            waveOutPause(wo); state = ST_REBUFFER; break;
        }
        t = clock_now();
        k = (int)(t * V->fps);
        if (k >= V->frames) {
            if (V->dec_done) {
                if (!wo || V->samples <= aud_next) { state = ST_END; SetWindowTextA(b_play, T("Riproduci")); }
            } else if (!wo) { paused_at = GetTickCount(); state = ST_REBUFFER; }
            k = V->frames - 1;
        }
        show_frame(k);
        break;
    default: break;
    }
    {   /* status line */
        double dur = V->duration_ms / 1000.0, now = state >= ST_PLAY ? clock_now() : 0;
        const char *what = state == ST_FETCH ? (V->trying[0] ? V->trying : T("Contatto l'istanza...")) : state == ST_BUFFER ? T("Riempio il buffer...") :
                           state == ST_REBUFFER ? T("Attendo il decodificatore...") : state == ST_PAUSE ? T("In pausa") :
                           state == ST_END ? T("Fine") : state == ST_ERROR ? T("Errore") : T("In riproduzione");
        char st2[200];
        snprintf(st2, sizeof st2, T("%s  %d:%02d / %d:%02d   pronto %d s   scaricato %ld KB%s"),
                 what, (int)now / 60, (int)now % 60, (int)dur / 60, (int)dur % 60, (int)buffered_to(),
                 (long)(V->dl_bytes / 1024), V->dl_done ? "" : "...");
        if (state != ST_ERROR && strcmp(st2, status)) {
            RECT r;
            snprintf(status, sizeof status, "%s", st2);
            SetRect(&r, 0, DISP_H + 8, DISP_W + 16, DISP_H + 44);
            InvalidateRect(vw, &r, FALSE);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Session start / stop                                                */
/* ------------------------------------------------------------------ */
static void stop_session(void)
{
    vsess *s = V;
    KillTimer(vw, TIMER_ID);
    audio_close();
    if (rd_frm) { CloseHandle(rd_frm); rd_frm = NULL; }
    if (rd_wav) { CloseHandle(rd_wav); rd_wav = NULL; }
    V = NULL;
    state = ST_IDLE;
    shown_k = -1;
    dd_ov_close();
    if (!s) return;
    InterlockedExchange(&s->cancel, 1);
    if (s->th_main) {
        /* the threads notice 'cancel' within a socket timeout; never leave them running on freed memory */
        if (WaitForSingleObject(s->th_main, 15000) == WAIT_TIMEOUT) return;   /* leak s rather than crash */
        CloseHandle(s->th_main);
    }
    DeleteFileA(s->mp4_path); DeleteFileA(s->frm_path); DeleteFileA(s->wav_path);
    if (s->log && s->log != INVALID_HANDLE_VALUE) CloseHandle(s->log);
    free(s);
}

static void build_palette(int mode)
{
    uint8_t rgb[256][3];
    int i;
    vc_palette(mode, rgb);
    memset(&bmi, 0, sizeof bmi);
    bmi.h.biSize = sizeof bmi.h;
    bmi.h.biPlanes = 1; bmi.h.biBitCount = 8; bmi.h.biCompression = BI_RGB;
    bmi.h.biClrUsed = 256;
    for (i = 0; i < 256; i++) { bmi.pal[i].rgbRed = rgb[i][0]; bmi.pal[i].rgbGreen = rgb[i][1]; bmi.pal[i].rgbBlue = rgb[i][2]; }
}

static void start_session(const char *id)
{
    vsess *s;
    char dir[MAX_PATH];
    DWORD tid;
    unsigned tag = (unsigned)(GetTickCount() & 0xFFFF);
    stop_session();
    s = (vsess *)calloc(1, sizeof *s);
    if (!s) return;
    snprintf(s->id, sizeof s->id, "%s", id);
    if (!strcmp(id, MP4_ID)) {
        snprintf(s->stream, sizeof s->stream, "%s", cur_mp4);
        snprintf(s->title, sizeof s->title, "%s", cur_mp4_title);
        s->dur_hint = cur_mp4_dur;
    }
    s->w = res_w[opt_res]; s->h = res_h[opt_res]; s->mode = opt_col; s->fps = fps_v[opt_fps];
    if (s->mode == VC_MODE_YUY2 && !dd_ov_open(vw, s->w, s->h, DISP_W, DISP_H)) {
        s->mode = VC_MODE_CUBE;                             /* no overlay on this card: GDI */
        ov_failed = 1;
        if (c_col) SendMessageA(c_col, CB_SETCURSEL, VC_MODE_CUBE, 0);
    } else ov_failed = 0;
    temp_dir(dir, sizeof dir);
    snprintf(s->mp4_path, sizeof s->mp4_path, "%sNZV%04X.MP4", dir, tag);
    snprintf(s->frm_path, sizeof s->frm_path, "%sNZV%04X.FRM", dir, tag);
    snprintf(s->wav_path, sizeof s->wav_path, "%sNZV%04X.WAV", dir, tag);
    na_prepare(&s->req_api);
    na_prepare(&s->req_vid);
    {
        char lp[MAX_PATH];
        snprintf(lp, sizeof lp, "%sNZVIDEO.LOG", app_data_dir());
        s->log = CreateFileA(lp, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (s->log != INVALID_HANDLE_VALUE) {
            if (GetFileSize(s->log, NULL) > 64u * 1024u) SetEndOfFile(s->log);      /* keep it small */
            SetFilePointer(s->log, 0, NULL, FILE_END);
        }
    }
    {
        const char *in;
        while (s->ninst < 24 && (in = ex_yt_instance(s->ninst)) != NULL)
            snprintf(s->inst[s->ninst], sizeof s->inst[0], "%s", in), s->ninst++;
    }
    free(pix);
    pix = (uint8_t *)calloc(1, (size_t)s->w * s->h * VC_BPP(s->mode));
    if (!pix) { free(s); return; }
    build_palette(s->mode);
    bmi.h.biWidth = s->w; bmi.h.biHeight = -s->h;              /* top-down rows */
    s->th_main = CreateThread(NULL, 0, main_thread, s, 0, &tid);
    if (!s->th_main) { free(s); return; }
    V = s;
    state = ST_FETCH;
    base_t = 0; aud_next = 0;
    snprintf(status, sizeof status, "%s", ov_failed ? T("Overlay DirectDraw non disponibile su questa scheda video: uso 256 colori.")
                                                       : s->stream[0] ? T("Scarico il video...") : T("Contatto l'istanza..."));
    SetWindowTextA(b_play, T("Pausa"));
    SetTimer(vw, TIMER_ID, 40, NULL);
    InvalidateRect(vw, NULL, TRUE);
}

/* ------------------------------------------------------------------ */
/* Window                                                              */
/* ------------------------------------------------------------------ */

static HWND combo(HWND p, int id, int x, int y, int w, const char *const *items, int n, int sel)
{
    HWND c = CreateWindowA("COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                           x, y, w, 200, p, (HMENU)(INT_PTR)id, g_app.inst, NULL);
    int i;
    SendMessageA(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    for (i = 0; i < n; i++) SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)items[i]);
    SendMessageA(c, CB_SETCURSEL, (WPARAM)sel, 0);
    return c;
}

static HWND button(HWND p, int id, const char *t, int x, int y, int w)
{
    HWND b = CreateWindowA("BUTTON", t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                           x, y, w, 23, p, (HMENU)(INT_PTR)id, g_app.inst, NULL);
    SendMessageA(b, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    return b;
}

static void paint(HDC dc)
{
    RECT r;
    HGDIOBJ of;
    HPALETTE op = NULL;
    SetRect(&r, 8, 8, 8 + DISP_W, 8 + DISP_H);
    if (vpal) { op = SelectPalette(dc, vpal, FALSE); RealizePalette(dc); }
    if (V && V->mode == VC_MODE_YUY2 && shown_k >= 0 && dd_ov_active()) {
        HBRUSH kb = CreateSolidBrush(dd_ov_key_rgb());          /* the overlay shows through this colour */
        FillRect(dc, &r, kb);
        DeleteObject(kb);
    } else if (V && shown_k >= 0 && pix && V->mode != VC_MODE_YUY2) {
        SetStretchBltMode(dc, COLORONCOLOR);                   /* nearest neighbour: sharp pixels */
        StretchDIBits(dc, 8, 8, DISP_W, DISP_H, 0, 0, V->w, V->h, pix, (BITMAPINFO *)&bmi, DIB_RGB_COLORS, SRCCOPY);
    } else {
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    }
    if (op) SelectPalette(dc, op, FALSE);
    /* progress: decoded (grey) and played (blue) */
    SetRect(&r, 8, DISP_H + 12, 8 + DISP_W, DISP_H + 20);
    DrawEdge(dc, &r, BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
    if (V && V->duration_ms > 0) {
        double dur = V->duration_ms / 1000.0;
        RECT b = r;
        b.right = r.left + (int)((r.right - r.left) * (buffered_to() / dur > 1 ? 1 : buffered_to() / dur));
        FillRect(dc, &b, GetSysColorBrush(COLOR_BTNSHADOW));
        if (state >= ST_PLAY) {
            double t = clock_now() / dur;
            b.right = r.left + (int)((r.right - r.left) * (t > 1 ? 1 : t));
            FillRect(dc, &b, GetSysColorBrush(COLOR_HIGHLIGHT));
        }
    }
    SetRect(&r, 8, DISP_H + 24, 8 + DISP_W, DISP_H + 42);
    FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
    of = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    DrawTextA(dc, status, -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

static void read_combos(void)
{
    opt_res = (int)SendMessageA(c_res, CB_GETCURSEL, 0, 0);
    opt_col = (int)SendMessageA(c_col, CB_GETCURSEL, 0, 0);
    opt_fps = (int)SendMessageA(c_fps, CB_GETCURSEL, 0, 0);
    opt_buf = (int)SendMessageA(c_buf, CB_GETCURSEL, 0, 0);
    if (opt_res < 0) opt_res = 1;
    if (opt_col < 0) opt_col = 2;
    if (opt_fps < 0) opt_fps = 2;
    if (opt_buf < 0) opt_buf = 1;
    save_opts();
}

static LRESULT CALLBACK vw_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        static const char *const rs[] = { "120x90", "160x120", "240x180", "320x240" };
        static const char *const cs[] = { "1 bit B/N retinato", "256 grigi", "256 colori", "Overlay YUV (DirectDraw)" };
        static const char *const fs[] = { "6 FPS", "10 FPS", "12 FPS", "15 FPS" };
        static const char *const bs[] = { "Streaming diretto", "Pre-caricamento" };
        int y = DISP_H + 48;
        b_play = button(w, IDV_PLAY, T("Pausa"), 8, y, 76);
        b_stop = button(w, IDV_STOP, "Stop", 88, y, 60);
        c_res = combo(w, IDV_RES, 156, y + 1, 70, rs, 4, opt_res);
        c_col = combo(w, IDV_COL, 230, y + 1, 112, cs, 4, opt_col);
        c_fps = combo(w, IDV_FPS, 346, y + 1, 62, fs, 4, opt_fps);
        y += 28;
        c_buf = combo(w, IDV_BUF, 156, y + 1, 120, bs, 2, opt_buf);
        b_apply = button(w, IDV_APPLY, T("Applica (riavvia)"), 282, y, 126);
        vpal = img_create_palette();                        /* NULL on high colour screens */
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_TIMER:
        tick();
        if (V && state >= ST_PLAY) {                    /* only the progress bar */
            RECT r;
            SetRect(&r, 8, DISP_H + 12, 8 + DISP_W, DISP_H + 20);
            InvalidateRect(w, &r, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {                              /* click on the bar: jump (within what is decoded) */
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (V && V->duration_ms > 0 && state >= ST_PLAY && y >= DISP_H + 8 && y < DISP_H + 24 && x >= 8 && x < 8 + DISP_W)
            seek_to((double)(x - 8) / DISP_W * (V->duration_ms / 1000.0));
        return 0;
    }
    case WM_MOVE: case WM_SIZE: {                      /* the overlay follows the window */
        RECT r;
        SetRect(&r, 8, 8, 8 + DISP_W, 8 + DISP_H);
        if (msg == WM_SIZE && wp == SIZE_MINIMIZED) dd_ov_hide();
        else dd_ov_move(&r);
        break;
    }
    case WM_QUERYNEWPALETTE: case WM_PALETTECHANGED:
        if (vpal && !(msg == WM_PALETTECHANGED && (HWND)wp == w)) {
            HDC dc = GetDC(w);
            HPALETTE op = SelectPalette(dc, vpal, FALSE);
            RealizePalette(dc);
            SelectPalette(dc, op, FALSE);
            ReleaseDC(w, dc);
            InvalidateRect(w, NULL, FALSE);
            return TRUE;
        }
        break;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDV_PLAY:
            if (!V || state == ST_END) { if (cur_id[0]) start_session(cur_id); }
            else if (state == ST_PLAY || state == ST_REBUFFER) {
                state = ST_PAUSE; paused_at = GetTickCount();
                if (wo) waveOutPause(wo);
                SetWindowTextA(b_play, T("Riproduci"));
            } else if (state == ST_PAUSE) {
                state = ST_PLAY; tick0 += GetTickCount() - paused_at;
                if (wo) waveOutRestart(wo);
                SetWindowTextA(b_play, T("Pausa"));
            }
            return 0;
        case IDV_STOP:
            stop_session();
            snprintf(status, sizeof status, T("Fermato: file temporanei cancellati. Riproduci per ricominciare."));
            SetWindowTextA(b_play, T("Riproduci"));
            InvalidateRect(w, NULL, FALSE);
            return 0;
        case IDV_APPLY:
            read_combos();
            if (cur_id[0]) start_session(cur_id);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wp == VK_SPACE) SendMessageA(w, WM_COMMAND, IDV_PLAY, 0);
        else if (wp == VK_ESCAPE) DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        stop_session();
        if (vpal) { DeleteObject(vpal); vpal = NULL; }
        free(pix); pix = NULL;
        vw = NULL;
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */
/* "%xx" and "+" -> bytes (the title in an nzmp4: link) */
static void pct_decode(const char *in, size_t n, char *out, size_t cap)
{
    size_t i, o = 0;
    for (i = 0; i < n && in[i] && o + 1 < cap; i++) {
        if (in[i] == '%' && i + 2 < n && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char h[3] = { in[i + 1], in[i + 2], 0 };
            out[o++] = (char)strtol(h, NULL, 16); i += 2;
        } else out[o++] = in[i] == '+' ? ' ' : in[i];
    }
    out[o] = 0;
}

int video_open(const char *url_or_id)
{
    static int registered, cleaned;
    char id[16], title[300];
    int i;
    if (!strncmp(url_or_id, "nzmp4:", 6)) {             /* a plain MP4 file (PeerTube, archive.org) */
        const char *u = url_or_id + 6, *h = strchr(u, '#'), *t, *d;
        size_t n = h ? (size_t)(h - u) : strlen(u);
        if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return 0;
        if (n >= sizeof cur_mp4) return 0;
        memcpy(cur_mp4, u, n); cur_mp4[n] = 0;
        cur_mp4_title[0] = 0; cur_mp4_dur = 0;
        if (h && (t = strstr(h, "t=")) != NULL) pct_decode(t + 2, strcspn(t + 2, "&"), cur_mp4_title, sizeof cur_mp4_title);
        if (h && (d = strstr(h, "&d=")) != NULL) cur_mp4_dur = atof(d + 3);
        if (!cur_mp4_title[0]) {                         /* file name */
            const char *sl = strrchr(cur_mp4, '/');
            pct_decode(sl ? sl + 1 : cur_mp4, strcspn(sl ? sl + 1 : cur_mp4, "?"), cur_mp4_title, sizeof cur_mp4_title);
        }
        snprintf(id, sizeof id, "%s", MP4_ID);
    } else if (!yt_video_id(url_or_id, id)) return 0;
    if (!cleaned) { clean_leftovers(); cleaned = 1; }
    load_opts();
    for (i = 0; i < AUD_BUFS; i++)
        if (!abuf[i] && !(abuf[i] = (char *)malloc(AUD_CHUNK * 2))) return 0;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = vw_proc; wc.hInstance = g_app.inst; wc.lpszClassName = VW_CLASS;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hIcon = LoadIconA(g_app.inst, MAKEINTRESOURCE(IDI_APP));
        if (!RegisterClassA(&wc)) return 0;
        registered = 1;
    }
    snprintf(cur_id, sizeof cur_id, "%s", id);
    snprintf(title, sizeof title, "NotZilla Video - %s", strcmp(id, MP4_ID) ? id : "MP4");
    if (!vw) {
        RECT r;
        SetRect(&r, 0, 0, DISP_W + 16, DISP_H + 112);
        AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
        vw = CreateWindowA(VW_CLASS, title, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                           NULL, NULL, g_app.inst, NULL);
        if (!vw) return 0;
        ShowWindow(vw, SW_SHOWNORMAL);
    } else {
        SetWindowTextA(vw, title);
        SetForegroundWindow(vw);
    }
    cur_title[0] = 0;
    start_session(id);
    return 1;
}

void video_shutdown(void)
{
    int i;
    if (vw) DestroyWindow(vw);
    stop_session();
    for (i = 0; i < AUD_BUFS; i++) { free(abuf[i]); abuf[i] = NULL; }
}
