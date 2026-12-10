/*
 * main.c - NotZilla 98: entry point, navigation, history, page loading,
 * command dispatch for toolbar / menus / links bar / sidebar.
 *
 * Every page, including the built-in ones, goes through the same streaming
 * parser. Network pages come from net_async.c (worker thread running
 * net_tls.c: HTTP + BearSSL) chunk by chunk through WM_NET; the window stays
 * responsive and Stop works at any moment.
 */
#include "app.h"
#include "net_tls.h"
#include "net_async.h"
#include "extractors.h"
#include "js_page.h"                          /* [JS] optional JavaScript (QuickJS) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <commdlg.h>

sb_app g_app;

/* ------------------------------------------------------------------ */
/* Built-in pages                                                      */
/* ------------------------------------------------------------------ */
/* about:home, about:guida and the no-text page: lang_pages.c (four languages) */

/* home page: static text + the favourites, grouped by folder */
static void html_esc_cat(char *o, size_t cap, const char *t)
{
    size_t n = strlen(o);
    for (; *t && n + 7 < cap; t++) {
        const char *r = NULL;
        if (*t == '&') r = "&amp;"; else if (*t == '<') r = "&lt;"; else if (*t == '>') r = "&gt;"; else if (*t == '"') r = "&quot;";
        if (r) { strcpy(o + n, r); n += strlen(r); } else o[n++] = *t;
    }
    o[n] = 0;
}

static void fav_list_html(char *o, size_t cap, const char *folder)
{
    int i;
    strncat(o, "<ul>", cap - strlen(o) - 1);
    for (i = 0; i < g_app.nfavs; i++) {
        if (strcmp(g_app.favs[i].folder, folder)) continue;
        strncat(o, "<li><a href=\"", cap - strlen(o) - 1);
        html_esc_cat(o, cap, g_app.favs[i].url);
        strncat(o, "\">", cap - strlen(o) - 1);
        html_esc_cat(o, cap, g_app.favs[i].name);
        strncat(o, "</a></li>", cap - strlen(o) - 1);
    }
    strncat(o, "</ul>", cap - strlen(o) - 1);
}

static char *build_home(void)
{
    static char page[24576];
    const char *folders[SB_MAX_FOLDERS];
    const char *home_html = lang_page(PAGE_HOME);
    const char *mark = strstr(home_html, "<!--PREFERITI-->");
    int nf = prefs_folders(folders), f;
    size_t head = (size_t)(mark - home_html);
    memcpy(page, home_html, head);
    page[head] = 0;
    strncat(page, "<h2>", sizeof page - strlen(page) - 1);
    strncat(page, TH("Preferiti"), sizeof page - strlen(page) - 1);
    strncat(page, "</h2>", sizeof page - strlen(page) - 1);
    fav_list_html(page, sizeof page, "");
    for (f = 0; f < nf; f++) {
        strncat(page, "<h3>", sizeof page - strlen(page) - 1);
        html_esc_cat(page, sizeof page, folders[f]);
        strncat(page, "</h3>", sizeof page - strlen(page) - 1);
        fav_list_html(page, sizeof page, folders[f]);
    }
    strncat(page, mark + 16, sizeof page - strlen(page) - 1);
    return page;
}



static const char ponte_html[] =
    "<html><head><title>Ponte 2026</title></head><body><h1>Ponte Web</h1>"
    "<p>NotZilla 98 funziona da solo: la connessione HTTPS (TLS 1.2 con BearSSL) e la traduzione "
    "delle pagine avvengono interamente su questo PC, senza servizi esterni.</p>"
    "<p>Il <b>Ponte Web</b> &egrave; un'opzione per il futuro: un server di fiducia (per esempio un "
    "Raspberry Pi in casa) che scarica le pagine pi&ugrave; pesanti al posto di Windows 98 e le invia "
    "gi&agrave; ridotte. Si attiva scrivendo il suo indirizzo in NOTZILLA.INI, sezione [Ponte], chiave Host.</p>"
    "<p>Finch&eacute; il ponte non &egrave; configurato, il pulsante Ponte Web e il motore "
    "\"Proxy Remoto 256 Colori\" restano disattivati.</p>"
    "<p><a href=\"about:home\">Pagina iniziale</a></p></body></html>";

/* "Convertitore UTF-8": shows how UTF-8 text from the Web becomes Windows-1252 */
static const char utf8_html[] =
    "<html><head><title>Convertitore UTF-8</title></head><body><h1>Convertitore UTF-8 \xC2\xBB Windows-1252</h1>"
    "<p>Le pagine moderne arrivano in UTF-8; Windows 98 italiano disegna i caratteri con la tabella "
    "Windows-1252. NotZilla 98 converte ogni carattere mentre la pagina arriva, prima di mostrarla.</p>"
    "<h2>Prova</h2><ul>"
    "<li>Accenti: \xC3\xA0 \xC3\xA8 \xC3\xA9 \xC3\xAC \xC3\xB2 \xC3\xB9 \xC3\x80 \xC3\x88 \xC3\x89 (perch\xC3\xA9, citt\xC3\xA0, caff\xC3\xA8)</li>"
    "<li>Simboli: \xE2\x82\xAC euro, \xC2\xB0 gradi, \xC2\xA9 copyright, \xE2\x84\xA2 marchio</li>"
    "<li>Virgolette e trattini: \xE2\x80\x9C" "doppie\xE2\x80\x9D \xE2\x80\x98singole\xE2\x80\x99 \xC2\xAB" "caporali\xC2\xBB \xE2\x80\x93 \xE2\x80\x94 \xE2\x80\xA6</li>"
    "<li>Caratteri senza equivalente (diventano ?): \xE2\x86\x92 freccia, \xE2\x9C\x93 spunta, \xF0\x9F\x98\x80 emoji</li></ul>"
    "<p>Se qui sopra vedi lettere accentate corrette, la conversione funziona su questo PC.</p>"
    "<p><a href=\"about:home\">Pagina iniziale</a></p></body></html>";

static const char test_html[] =
    "<html><head><title>Prova parser</title><style>body{display:none}</style>"
    "<script>alert('questo non viene mai eseguito')</script></head><body>"
    "<nav><a href=\"about:home\">Home</a> | <a href=\"about:info\">Info</a> | <a href=\"about:test\">Prova</a></nav>"
    "<h1>Titolo H1</h1><h2>Titolo H2</h2><h3>Titolo H3</h3>"
    "<p>Testo con <b>grassetto</b>, entit&agrave; &amp; caratteri accentati: perch\xC3\xA9, citt\xC3\xA0, "
    "caff\xC3\xA8, \xE2\x82\xAC 10, \xE2\x80\x9C" "virgolette\xE2\x80\x9D e un <a href=\"about:home\">link alla home</a>.</p>"
    "<svg width=100><text>SVG scartato</text></svg><iframe src=\"https://ads.example\">iframe scartato</iframe>"
    "<img src=\"https://www.google-analytics.com/collect\" width=1 height=1 alt=\"tracker\">"
    "<img src=\"foto.jpg\" alt=\"Una foto (non scaricata)\">"
    "<ul><li>Primo punto<li>Secondo punto<ul><li>Annidato</li></ul></li><li>Terzo</li></ul>"
    "<p>Questo paragrafo &egrave; ripetuto tre volte nella pagina e viene deduplicato via hash FNV-1a.</p>"
    "<p>Questo paragrafo &egrave; ripetuto tre volte nella pagina e viene deduplicato via hash FNV-1a.</p>"
    "<p>Questo paragrafo &egrave; ripetuto tre volte nella pagina e viene deduplicato via hash FNV-1a.</p>"
    "<pre>codice  preformattato\n    con   spazi\n</pre><hr>"
    "<form action=\"/cerca\"><input name=q value=\"testo\"> <input type=password name=p> "
    "<input type=checkbox name=c> <input type=submit value=\"Invia\"></form>"
    "<p>Torna su questa pagina dal menu: la barra <i>nav</i> in alto verr&agrave; nascosta come blocco ripetuto.</p>"
    "</body></html>";

static void html_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in && o + 7 < cap; in++) {
        switch (*in) {
        case '<': memcpy(out + o, "&lt;", 4); o += 4; break;
        case '>': memcpy(out + o, "&gt;", 4); o += 4; break;
        case '&': memcpy(out + o, "&amp;", 5); o += 5; break;
        case '"': memcpy(out + o, "&quot;", 6); o += 6; break;
        default: out[o++] = *in;
        }
    }
    out[o] = 0;
}

/* ------------------------------------------------------------------ */
/* Loading                                                             */
/* ------------------------------------------------------------------ */
static void pimg_reset(void)
{
    int i;
    for (i = 0; i < g_app.npimg; i++) img_free(&g_app.pimg[i].img);
    g_app.npimg = 0;
    g_app.pimg_bytes = 0;
}

static void begin_page(const char *url, int cross_page_dedup)
{
    g_app.page_serial++;                   /* old form controls belong to the old page */
    pimg_reset();
    g_app.show_qr = 0;
    img_free(&g_app.page_img);
    sp_set_options(g_app.parser, g_app.opt_dieta, g_app.opt_adblock);
    sp_begin(g_app.parser, cross_page_dedup ? &g_app.bp : NULL, url_host_hash(url), 1);
}

static void feed_string(const char *html)
{
    sp_feed(g_app.parser, html, strlen(html));
    sp_end(g_app.parser);
}

static void set_page_qr(const char *url, const char *caption)
{
    g_app.show_qr = qr_make(&g_app.page_qr, url);
    snprintf(g_app.qr_caption, sizeof g_app.qr_caption, "%s", caption);
}

/* Page shown when content needs JavaScript to exist (React/Angular/...). */
static void show_spa_block(const char *url)
{
    static char html[6144];
    char esc[URL_MAX * 2];
    html_escape(url, esc, sizeof esc);
    snprintf(html, sizeof html, lang_page(PAGE_NOTEXT), esc);
    begin_page(url, 0);
    feed_string(html);
    set_page_qr(url, T("Inquadra con il telefono per aprire la pagina"));
}

static void show_error(const char *url, const char *title, const char *detail)
{
    static char html[6144];
    char esc[URL_MAX * 2], d[1024];
    html_escape(url, esc, sizeof esc);
    char t[300], addr[64], back[128];
    html_escape(TH(detail), d, sizeof d);
    html_escape(TH(title), t, sizeof t);
    snprintf(addr, sizeof addr, "%s", TH("Indirizzo"));
    snprintf(back, sizeof back, "%s", TH("Torna alla pagina iniziale"));
    snprintf(html, sizeof html,
        "<html><head><title>%s</title></head><body><h1>%s</h1><p>%s</p><p>%s: %s</p>"
        "<p><a href=\"about:home\">%s</a></p></body></html>",
        t, t, d, addr, esc, back);
    begin_page(url, 0);
    feed_string(html);
}

static int load_local_file(const char *url)
{
    char path[MAX_PATH * 2];
    static char buf[16384];
    HANDLE f;
    DWORD got;
    if (!url_to_local_path(url, path, sizeof path)) return 0;
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        show_error(url, T("File non trovato"), T("Impossibile aprire il file indicato sul disco."));
        return 1;
    }
    begin_page(url, 1);
    /* the same chunked path the network will use */
    while (ReadFile(f, buf, sizeof buf, &got, NULL) && got > 0)
        if (sp_feed(g_app.parser, buf, got) < 0) break;     /* memory limit reached */
    CloseHandle(f);
    sp_end(g_app.parser);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Network loading (asynchronous)                                      */
/* ------------------------------------------------------------------ */
enum { M_NONE, M_HTML, M_TEXT, M_BUFFER, M_IMAGE };
enum { J_PAGE, J_THUMB, J_IMG };

static struct {
    unsigned gen;              /* current download job (0 = none)              */
    int      job;              /* J_PAGE or J_THUMB                             */
    int      mode;             /* how the body is consumed                      */
    int      ex;               /* extractor                                     */
    int      fallback;         /* Reddit: already tried old.reddit.com          */
    int      shown;            /* progressive page already on screen            */
    int      status;
    long     clen;
    size_t   bytes;
    DWORD    t0, last_paint;
    ex_state x;
    char    *img;              /* image bytes being received                    */
    size_t   img_n;
    char     ctype[128];
    int      img_idx;          /* J_IMG: page picture being downloaded          */
    char    *raw;              /* first MB of an HTML page: text rescue for JS-only sites */
    size_t   raw_n, raw_cap;
} ld;

static void finish_load(void);
static char last_tls[64];                 /* shown on about:info */
static char *pending_post;                /* body of the next request (form POST), one-shot */

static int ci_has(const char *h, const char *n)
{
    size_t i, k = strlen(n);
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

static void ld_reset_buffers(void)
{
    ex_free(&ld.x);
    free(ld.img); ld.img = NULL; ld.img_n = 0;
    free(ld.raw); ld.raw = NULL; ld.raw_n = ld.raw_cap = 0;
    sp_set_raw_sink(g_app.parser, NULL, NULL);
}

/* JavaScript-only page: "Modalita' Lettura Testo" from the raw HTML, else the block page */
static void render_html(const char *html, size_t len, const char *url, int utf8);
#define RAW_MAX (1024u * 1024u)
static void raw_add(const char *d, size_t n)
{
    if (ld.raw_n + n > RAW_MAX) n = RAW_MAX - ld.raw_n;
    if (!n) return;
    if (ld.raw_n + n + 1 > ld.raw_cap) {
        size_t nc = ld.raw_cap ? ld.raw_cap * 2 : 131072;
        char *nb;
        while (nc < ld.raw_n + n + 1) nc *= 2;
        nb = (char *)realloc(ld.raw, nc);
        if (!nb) return;
        ld.raw = nb; ld.raw_cap = nc;
    }
    memcpy(ld.raw + ld.raw_n, d, n);
    ld.raw_n += n;
    ld.raw[ld.raw_n] = 0;
}

static void show_spa_rescue(const char *url)
{
    size_t len = 0;
    int utf8 = sp_is_utf8(g_app.parser);
    char *h;
    /* [JS] JavaScript on: run the page's scripts in the background, the text view stays until then */
    if (g_app.opt_js != JS_OFF && ld.raw && ld.raw_n && jsp_has_scripts(ld.raw, ld.raw_n))
        jsp_start(g_app.main, ld.raw, ld.raw_n, utf8, url, 1);
    h = ld.raw ? ex_text_rescue(ld.raw, ld.raw_n, url, &len) : NULL;
    free(ld.raw); ld.raw = NULL; ld.raw_n = ld.raw_cap = 0;
    if (!h) { show_spa_block(url); return; }
    render_html(h, len, url, utf8);
    free(h);
    set_page_qr(url, T("Inquadra con il telefono per la pagina completa"));
}


static int display_bpp(void)
{
    HDC dc = GetDC(NULL);
    int b = GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES);
    ReleaseDC(NULL, dc);
    return b;
}

/* Starts the download of a page; returns 0 if networking is missing (an
 * error page has been shown). */
static int yt_tries;            /* YouTube: instances tried for this page */
static int yt_wait_reload;      /* error page shown, the background search may fix it */
#define YT_MAX_TRIES 8

static int net_start_page(const char *url, int fallback);

/* this instance refused: the next one in the list (1 = started) */
static int yt_try_next(void)
{
    char alt[URL_MAX];
    if (yt_tries + 1 >= YT_MAX_TRIES || !ex_fallback_url(EX_YTAPI, g_app.url, alt, sizeof alt)) return 0;
    yt_tries++;
    if (!net_start_page(alt, 2)) return 1;
    {
        url_parts u;
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Provo l'istanza %s (%d)..."),
                 url_parse(alt, &u) ? u.host : "?", yt_tries + 1);
    }
    ui_update_status();
    return 1;
}

/* every instance refused: look for new ones in the background */
static void yt_give_up(void)
{
    yt_wait_reload = 1;
    yt_discover_start(g_app.main);
}

/* WM_YT_FOUND: a working instance (inst) or the end of the search (over) */
void app_yt_found(const char *inst, int over)
{
    if (inst && inst[0]) {
        int i;
        const char *s;
        ex_yt_add_instance(inst);
        for (i = 0; (s = ex_yt_instance(i)) != NULL; i++)
            if (!strcmp(s, inst)) { ex_yt_promote(i); break; }
        prefs_yt_good(inst);
        if (yt_wait_reload && extractor_for_url(g_app.url) == EX_YTAPI) {
            yt_wait_reload = 0;
            app_reload();
        }
        yt_wait_reload = 0;
    } else if (over && yt_wait_reload) {
        yt_wait_reload = 0;
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Nessuna nuova istanza YouTube trovata"));
        ui_update_status();
    }
}

static int net_start_page(const char *url, int fallback)
{
    char req[URL_MAX];
    size_t max;
    jsp_stop();                                  /* [JS] a new download: old scripts are abandoned */
    ld_reset_buffers();
    memset(&ld, 0, sizeof ld);
    ld.job = J_PAGE;
    ld.mode = M_NONE;
    ld.shown = 0;
    ld.fallback = fallback;
    if (!fallback) yt_tries = 0;
    ld.ex = fallback == 3 ? EX_YOUTUBE : fallback == 2 ? EX_YTAPI : fallback ? EX_GENERIC : extractor_for_url(url);
    ld.t0 = GetTickCount();
    if (fallback) snprintf(req, sizeof req, "%s", url);
    else ex_request_url(ld.ex, url, req, sizeof req);
    max = (ld.ex == EX_REDDIT || ld.ex == EX_FEED || ld.ex == EX_YTAPI || ld.ex == EX_YOUTUBE ||
           ld.ex == EX_PEERTUBE || ld.ex == EX_ARCHIVE) ? EX_MAX_BUFFER : 6u * 1024u * 1024u;
    if (pending_post) {                          /* form POST: sent as is, no extractor rewrite */
        ld.ex = EX_GENERIC;
        ld.gen = na_start_post(g_app.main, url, pending_post, 6u * 1024u * 1024u);
        free(pending_post); pending_post = NULL;
    } else
        ld.gen = na_start(g_app.main, req, ex_extra_headers(ld.ex, req), max);
    if (!ld.gen) {
        show_error(url, T("Rete non disponibile"),
                   T("Winsock 2 non risulta installato o non si avvia. Su Windows 98 SE e' incluso; "
                   "su Windows 95 serve l'aggiornamento \"Windows Sockets 2\" di Microsoft."));
        set_page_qr(url, T("Apri questa pagina sul telefono"));
        return 0;
    }
    snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Connessione in corso..."));
    ui_update_status();
    return 1;
}

static void start_thumbnail(const char *url)
{
    if (g_app.opt_testo || g_app.engine == ENGINE_LYNX || !*url) return;
    if (ld.job == J_IMG && ld.gen && ld.img_idx < g_app.npimg) g_app.pimg[ld.img_idx].state = PIMG_WAIT;
    ld.job = J_THUMB;
    ld.mode = M_IMAGE;
    ld.bytes = 0;
    ld.gen = na_start(g_app.main, url, NULL, IMG_MAX_INPUT);
}

/* text/plain: shown as preformatted text */
static void feed_text(const char *d, size_t n)
{
    char out[4096];
    size_t o = 0, i;
    for (i = 0; i < n; i++) {
        const char *r = NULL;
        if (d[i] == '<') r = "&lt;"; else if (d[i] == '>') r = "&gt;"; else if (d[i] == '&') r = "&amp;";
        if (o + 6 > sizeof out) { sp_feed(g_app.parser, out, o); o = 0; }
        if (r) { size_t k = strlen(r); memcpy(out + o, r, k); o += k; }
        else out[o++] = d[i];
    }
    if (o) sp_feed(g_app.parser, out, o);
}

static void show_unsupported(const char *url, const char *ctype)
{
    char d[400];
    snprintf(d, sizeof d, T("Il server ha inviato un file di tipo \"%s\", che NotZilla 98 non apre "
             "per sicurezza (solo pagine HTML, testo, feed e immagini JPEG/PNG). "
             "Puoi scaricarlo dal telefono con il QR Code."), *ctype ? ctype : T("sconosciuto"));
    show_error(url, T("Tipo di file non supportato"), d);
    set_page_qr(url, T("Apri o scarica dal telefono"));
}

/* a file that goes to the Download window instead of the page */
static void show_download_page(const char *url, const char *ctype)
{
    char d[400];
    snprintf(d, sizeof d, T("Questo indirizzo e' un file da scaricare (%s): scegli dove salvarlo. "
             "L'avanzamento e' nella finestra Download (Strumenti > Download, Ctrl+J)."), *ctype ? ctype : T("sconosciuto"));
    show_error(url, T("Download del file"), d);
}

/* the page now in the parser is complete: show it */
static void render_html(const char *html, size_t len, const char *url, int utf8)
{
    begin_page(url, 0);
    sp_begin(g_app.parser, NULL, url_host_hash(url), utf8);
    sp_feed(g_app.parser, html, len);
    sp_end(g_app.parser);
}

/* ---- pictures inside the page: one download at a time, after the text ---- */
static DWORD last_img_paint;

int app_page_image(int link_id)
{
    int i;
    for (i = 0; i < g_app.npimg; i++) if (g_app.pimg[i].link == link_id) return i;
    if (g_app.npimg >= SB_MAX_PIMG || link_id <= 0 || link_id > 65535) return -1;
    i = g_app.npimg++;
    memset(&g_app.pimg[i], 0, sizeof g_app.pimg[i]);
    g_app.pimg[i].link = (uint16_t)link_id;
    g_app.pimg[i].state = PIMG_WAIT;
    return i;
}

static int pic_max_width(void)
{
    RECT r;
    int w = 760;
    if (g_app.view && GetClientRect(g_app.view, &r)) w = r.right - 30;
    if (w < 64) w = 64;
    if (w > 1000) w = 1000;
    return w;
}

static void images_next(void)
{
    int i, waiting = 0, done = 0;
    if (ld.gen || g_app.loading || (g_app.engine != ENGINE_MODERN && !g_app.opt_reader) || g_app.opt_testo) return;
    for (i = 0; i < g_app.npimg; i++) {
        sb_pimg *p = &g_app.pimg[i];
        if (p->state == PIMG_LOADING) p->state = PIMG_WAIT;      /* its download was interrupted */
        if (p->state == PIMG_OK || p->state == PIMG_FAIL) done++;
    }
    for (i = 0; i < g_app.npimg; i++) {
        sb_pimg *p = &g_app.pimg[i];
        char url[URL_MAX];
        if (p->state != PIMG_WAIT || (!g_app.opt_images && !p->want)) continue;
        waiting++;
        app_link_url(p->link, url, sizeof url);
        if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) { p->state = PIMG_FAIL; continue; }
        if (g_app.pimg_bytes >= SB_PIMG_BUDGET) { p->state = PIMG_FAIL; continue; }
        ld.job = J_IMG;
        ld.mode = M_IMAGE;
        ld.img_idx = i;
        ld.bytes = 0;
        free(ld.img); ld.img = NULL; ld.img_n = 0;
        ld.gen = na_start_image(g_app.main, url, IMG_MAX_INPUT);
        if (!ld.gen) return;
        p->state = PIMG_LOADING;
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Immagini: %d di %d..."), done + 1, g_app.npimg);
        ui_update_status();
        return;
    }
    if (done && !waiting) ui_update_status();
}

static void image_done(int ok)
{
    int i = ld.img_idx;
    DWORD now = GetTickCount();
    if (i < g_app.npimg) {
        sb_pimg *p = &g_app.pimg[i];
        p->state = PIMG_FAIL;
        if (ok && ld.img) {
            sb_image im;
            if (img_decode_fit((const uint8_t *)ld.img, ld.img_n, display_bpp(), pic_max_width(), &im) == IMG_OK) {
                size_t bytes = (size_t)im.stride * (size_t)im.h;
                if (g_app.pimg_bytes + bytes <= SB_PIMG_BUDGET) {
                    p->img = im; p->state = PIMG_OK;
                    g_app.pimg_bytes += bytes;
                } else img_free(&im);
            }
        }
    }
    free(ld.img); ld.img = NULL; ld.img_n = 0;
    images_next();
    /* relayout now and then (every picture costs a full layout on a P2) */
    if (!ld.gen || now - last_img_paint > 600) { last_img_paint = now; ui_relayout(); }
    if (!ld.gen) snprintf(g_app.conn_status, sizeof g_app.conn_status, "%s", last_tls[0] ? last_tls : T("Pronto"));
    ui_update_status();
}

void app_load_image(int idx)
{
    if (idx < 0 || idx >= g_app.npimg) return;
    if (g_app.pimg[idx].state == PIMG_FAIL || g_app.pimg[idx].state == PIMG_OK) return;
    g_app.pimg[idx].want = 1;
    images_next();
}

static void on_header(const na_event *ev)
{
    const char *ct = ev->content_type;
    ld.status = ev->status;
    ld.clen = ev->content_length;
    snprintf(ld.ctype, sizeof ld.ctype, "%s", ct);

    if (ld.job == J_THUMB) {
        if (ev->status != 200 || !(ci_has(ct, "jpeg") || ci_has(ct, "png") || ci_has(ct, "jpg"))) {
            na_cancel(); ld.gen = 0;
            images_next();
        }
        return;
    }
    if (ld.job == J_IMG) {
        if (ev->status != 200 || !(ci_has(ct, "jpeg") || ci_has(ct, "png") || ci_has(ct, "jpg") || ci_has(ct, "gif"))) {
            na_cancel(); ld.gen = 0;
            if (ld.img_idx < g_app.npimg) g_app.pimg[ld.img_idx].state = PIMG_FAIL;
            free(ld.img); ld.img = NULL; ld.img_n = 0;
            images_next();
        }
        return;
    }
    /* Invidious / Piped instance refuses: the next one in the list */
    if (ld.ex == EX_YTAPI && (ev->status != 200 || ci_has(ct, "html"))) {
        if (yt_try_next()) return;              /* na_start() detaches this one */
        /* none left: the body becomes the error page (M_BUFFER) */
    }
    /* Reddit refuses anonymous JSON more and more: retry on old.reddit.com */
    if (ld.ex == EX_REDDIT && !ld.fallback && (ev->status >= 400 || ci_has(ct, "html"))) {
        char alt[URL_MAX];
        if (ex_fallback_url(EX_REDDIT, g_app.url, alt, sizeof alt)) {
            net_start_page(alt, 1);
            return;
        }
    }
    /* PeerTube / archive.org API refuses (not PeerTube after all, removed item...): the page itself */
    if ((ld.ex == EX_PEERTUBE || ld.ex == EX_ARCHIVE) && !ld.fallback && (ev->status >= 400 || ci_has(ct, "html"))) {
        char page[URL_MAX];
        snprintf(page, sizeof page, "%s", g_app.url);
        net_start_page(page, 1);
        return;
    }
    /* follow redirects in the address bar and history */
    if (ev->final_url[0] && strcmp(ev->final_url, g_app.url) && !ld.fallback && ld.ex != EX_REDDIT && ld.ex != EX_YTAPI && ld.ex != EX_YOUTUBE &&
        ld.ex != EX_PEERTUBE && ld.ex != EX_ARCHIVE) {
        snprintf(g_app.url, sizeof g_app.url, "%s", ev->final_url);
        if (g_app.hist_n && g_app.hist[g_app.hist_pos] && strlen(g_app.hist[g_app.hist_pos]) >= strlen(ev->final_url))
            strcpy(g_app.hist[g_app.hist_pos], ev->final_url);
        ui_set_address(g_app.url);
    }

    if (ex_buffers(ld.ex, ct) || (ld.ex == EX_GENERIC && ci_has(ct, "json") == 0 && ex_buffers(EX_FEED, ct))) {
        ld.mode = M_BUFFER;
        ex_begin(&ld.x, ld.ex == EX_YTAPI || ld.ex == EX_YOUTUBE || ld.ex == EX_PEERTUBE || ld.ex == EX_ARCHIVE ? ld.ex
                        : ld.ex == EX_REDDIT && ci_has(ct, "json") ? EX_REDDIT : EX_FEED, g_app.url);
    } else if (!*ct || ci_has(ct, "html")) {
        ld.mode = M_HTML;
        begin_page(g_app.url, 1);
        if (ci_has(ct, "charset=") && !ci_has(ct, "utf-8") && !ci_has(ct, "utf8"))
            sp_begin(g_app.parser, &g_app.bp, url_host_hash(g_app.url), 0);  /* Latin-1 / CP1252 */
        if (ld.ex == EX_YOUTUBE) {
            ex_begin(&ld.x, EX_YOUTUBE, g_app.url);
            sp_set_raw_sink(g_app.parser, ex_script_sink, &ld.x);
        }
    } else if (ci_has(ct, "text/plain")) {
        ld.mode = M_TEXT;
        begin_page(g_app.url, 0);
        if (ci_has(ct, "charset=") && !ci_has(ct, "utf-8"))
            sp_begin(g_app.parser, NULL, url_host_hash(g_app.url), 0);
        sp_feed(g_app.parser, "<pre>", 5);
    } else if (ci_has(ct, "image/jpeg") || ci_has(ct, "image/png") || ci_has(ct, "image/jpg")) {
        ld.mode = M_IMAGE;
    } else if (ev->status == 200 && ld.job == J_PAGE) {    /* zip, exe, pdf...: to disk */
        char u[URL_MAX];
        snprintf(u, sizeof u, "%s", ev->final_url[0] ? ev->final_url : g_app.url);
        na_cancel(); ld.gen = 0;
        show_download_page(u, ct);
        finish_load();
        dl_offer(u, ev->disposition, ev->content_length);
    } else {
        na_cancel(); ld.gen = 0;
        show_unsupported(g_app.url, ct);
        finish_load();
    }
}

static void on_data(const char *d, size_t n)
{
    DWORD now = GetTickCount();
    ld.bytes += n;
    if (ld.clen > 0) g_app.progress = (int)(ld.bytes * 100 / (size_t)ld.clen);
    else g_app.progress = (int)((ld.bytes / 8192) % 100);
    if (g_app.progress > 99) g_app.progress = 99;

    switch (ld.mode) {
    case M_HTML:
        if (ld.ex == EX_GENERIC) raw_add(d, n);
        if (sp_feed(g_app.parser, d, n) < 0) {                   /* page memory cap reached */
            na_cancel(); ld.gen = 0;
            sp_end(g_app.parser);
            finish_load();
            return;
        }
        /* React/Angular shell: stop downloading megabytes of script */
        if (ld.ex == EX_GENERIC && ld.bytes > 160u * 1024u && sp_looks_like_spa(g_app.parser)) {
            na_cancel(); ld.gen = 0;
            ld.shown = 0;                                     /* a new page: scroll to top */
            show_spa_rescue(g_app.url);
            finish_load();
            return;
        }
        if (ld.ex != EX_YOUTUBE && now - ld.last_paint > 700) {     /* progressive display */
            ld.last_paint = now;
            if (!ld.shown) { ld.shown = 1; ui_page_changed(); }
            else ui_page_progress();
        }
        break;
    case M_TEXT:
        feed_text(d, n);
        break;
    case M_BUFFER:
        ex_feed(&ld.x, d, n);
        break;
    case M_IMAGE:
        if (ld.img_n + n > IMG_MAX_INPUT) { na_cancel(); ld.gen = 0; free(ld.img); ld.img = NULL; ld.img_n = 0; return; }
        {
            char *nb = (char *)realloc(ld.img, ld.img_n + n);
            if (!nb) return;
            ld.img = nb;
            memcpy(ld.img + ld.img_n, d, n);
            ld.img_n += n;
        }
        break;
    }
    ui_update_status();
}

static void on_done(const na_event *ev)
{
    char *html;
    size_t len;
    ld.gen = 0;
    if (ev->tls_info[0]) {
        snprintf(g_app.conn_status, sizeof g_app.conn_status, "%s", ev->tls_info);
        snprintf(last_tls, sizeof last_tls, "%s", ev->tls_info);
    }

    if (ld.job == J_THUMB) {
        if (ev->result == NET_OK && ld.img && !g_app.opt_testo) {
            sb_image im;
            if (img_decode((const uint8_t *)ld.img, ld.img_n, display_bpp(), &im) == IMG_OK) {
                img_free(&g_app.page_img);
                g_app.page_img = im;
                ui_relayout();
            }
        }
        free(ld.img); ld.img = NULL; ld.img_n = 0;
        ui_update_status();
        images_next();
        return;
    }
    if (ld.job == J_IMG) {
        image_done(ev->result == NET_OK);
        return;
    }

    if (ev->result != NET_OK && ld.bytes == 0 && ld.ex == EX_YTAPI && ev->result != NET_E_CANCEL && yt_try_next()) return;
    if (ev->result != NET_OK && ld.bytes == 0 && ld.ex == EX_YOUTUBE && ev->result != NET_E_CANCEL) {
        ex_begin(&ld.x, EX_YOUTUBE, g_app.url);               /* the extractor decides: next feed, instances, error */
        ld.mode = M_BUFFER;
    }
    if (ev->result != NET_OK && ld.bytes == 0 && !(ld.mode == M_BUFFER && ld.ex == EX_YOUTUBE)) {
        char d[400];
        if (ld.ex == EX_YTAPI) yt_give_up();
        snprintf(d, sizeof d, "%s.%s", ev->error[0] ? ev->error : T("errore di rete"),
                 ev->result == NET_E_TLS ? T(" Se l'errore riguarda il certificato, controlla che data e ora "
                                           "di Windows siano corrette (pila della scheda madre).") : "");
        show_error(g_app.url, T("Impossibile aprire la pagina"), d);
        set_page_qr(g_app.url, T("Prova ad aprirla dal telefono"));
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Errore di rete"));
        ld_reset_buffers();
        finish_load();
        return;
    }

    switch (ld.mode) {
    case M_HTML:
        sp_end(g_app.parser);
        sp_set_raw_sink(g_app.parser, NULL, NULL);
        if (ld.ex == EX_YOUTUBE && (html = ex_finish(&ld.x, &len)) != NULL) {
            char thumb[256];
            render_html(html, len, g_app.url, ld.x.utf8);
            free(html);
            if (ld.x.qr_url[0]) set_page_qr(ld.x.qr_url, T("Inquadra per guardare il video sul telefono"));
            snprintf(thumb, sizeof thumb, "%s", ld.x.thumb_url);
            ex_free(&ld.x);
            finish_load();
            start_thumbnail(thumb);
            return;
        }
        if (sp_looks_like_spa(g_app.parser)) show_spa_rescue(g_app.url);
        else if (ld.raw && ld.raw_n && ld.ex == EX_GENERIC && !g_app.is_local &&           /* [JS] */
                 (g_app.opt_js == JS_ALWAYS || (g_app.opt_js == JS_AUTO && jsp_text_chars(ld.raw) < 300)) &&
                 jsp_has_scripts(ld.raw, ld.raw_n))
            jsp_start(g_app.main, ld.raw, ld.raw_n, sp_is_utf8(g_app.parser), g_app.url, 0);
        free(ld.raw); ld.raw = NULL; ld.raw_n = ld.raw_cap = 0;
        break;
    case M_TEXT:
        sp_feed(g_app.parser, "</pre>", 6);
        sp_end(g_app.parser);
        break;
    case M_BUFFER:
        html = ex_finish(&ld.x, &len);
        if (ld.x.kind == EX_YOUTUBE && !html) {                /* YouTube directly: more to fetch, or failed */
            char nx[URL_MAX];
            snprintf(nx, sizeof nx, "%s", ld.x.next_url);
            ex_free(&ld.x);
            if (nx[0] && net_start_page(nx, 3)) return;                     /* next feed / channel feed */
            if (ex_yt_api_url(g_app.url, 0, nx, sizeof nx)) {               /* last resort: an instance */
                yt_tries = 0;
                if (net_start_page(nx, 2)) {
                    snprintf(g_app.conn_status, sizeof g_app.conn_status, T("YouTube non risponde: provo un'istanza..."));
                    ui_update_status();
                }
                return;
            }
            show_error(g_app.url, T("YouTube non ha risposto"),
                       "La pagina di YouTube non conteneva dati leggibili (controllo dei consensi, pagina cambiata o rete).");
            set_page_qr(g_app.url, T("Apri questa pagina sul telefono"));
            break;
        }
        if (html && ld.x.kind == EX_YOUTUBE) {
            char thumb[256];
            render_html(html, len, g_app.url, ld.x.utf8);
            free(html);
            if (ld.x.qr_url[0]) set_page_qr(ld.x.qr_url, T("Inquadra per guardare il video sul telefono"));
            snprintf(thumb, sizeof thumb, "%s", ld.x.thumb_url);
            ex_free(&ld.x);
            finish_load();
            if (thumb[0]) start_thumbnail(thumb);
            return;
        }
        if (ld.x.kind == EX_PEERTUBE || ld.x.kind == EX_ARCHIVE) {   /* PeerTube, archive.org (JSON API) */
            char thumb[256];
            if (!html) {                                    /* not the expected JSON: the page itself */
                char page[URL_MAX];
                snprintf(page, sizeof page, "%s", g_app.url);
                ex_free(&ld.x);
                if (!ld.fallback && net_start_page(page, 1)) return;
                show_error(g_app.url, T("Contenuto non riconosciuto"), "La risposta del sito non era leggibile.");
                break;
            }
            render_html(html, len, g_app.url, ld.x.utf8);
            free(html);
            if (ld.x.qr_url[0]) set_page_qr(ld.x.qr_url, T("Inquadra per guardare il video sul telefono"));
            snprintf(thumb, sizeof thumb, "%s", ld.x.thumb_url);
            ex_free(&ld.x);
            finish_load();
            if (thumb[0]) start_thumbnail(thumb);
            return;
        }
        if (html && ld.x.kind == EX_YTAPI) {                 /* YouTube via Invidious / Piped */
            char thumb[256];
            int g = ex_yt_last_good();
            if (g < 0 && yt_try_next()) { free(html); ex_free(&ld.x); return; }   /* JSON error: next one */
            if (g < 0) yt_give_up();
            else {
                yt_wait_reload = 0;
                if (g > 0) { ex_yt_promote(g); prefs_yt_good(ex_yt_instance(0)); }
            }
            render_html(html, len, g_app.url, ld.x.utf8);
            free(html);
            if (ld.x.qr_url[0]) set_page_qr(ld.x.qr_url, T("Inquadra per guardare il video sul telefono"));
            snprintf(thumb, sizeof thumb, "%s", ld.x.thumb_url);
            ex_free(&ld.x);
            finish_load();
            if (thumb[0]) start_thumbnail(thumb);
            return;
        }
        if (html) {
            render_html(html, len, g_app.url, ld.x.utf8);
            free(html);
        } else {
            show_error(g_app.url, T("Contenuto non riconosciuto"),
                       "Il server ha risposto, ma il feed o i dati JSON non contengono elementi leggibili.");
            set_page_qr(g_app.url, T("Apri questa pagina sul telefono"));
        }
        break;
    case M_IMAGE: {
        sb_image im;
        int rc = ld.img ? img_decode((const uint8_t *)ld.img, ld.img_n, display_bpp(), &im) : IMG_E_TOOBIG_INPUT;
        char page[600];
        if (rc == IMG_OK) {
            snprintf(page, sizeof page, "<html><head><title>Immagine %dx%d</title></head><body>"
                     "<p>Immagine %d x %d pixel, %u KB (%s).</p></body></html>",
                     im.w, im.h, im.w, im.h, (unsigned)(ld.img_n / 1024), ld.ctype);
            begin_page(g_app.url, 0);
            sp_feed(g_app.parser, page, strlen(page));
            sp_end(g_app.parser);
            g_app.page_img = im;
        } else {
            snprintf(page, sizeof page, T("L'immagine non e' stata mostrata: %s."), img_error(rc));
            show_error(g_app.url, T("Immagine non visualizzabile"), page);
        }
        break;
    }
    default:
        break;
    }
    if (ev->result != NET_OK) {
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Pagina incompleta: %s"), ev->error);
    } else if (ev->truncated) {
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("%s (troncata)"), ev->tls_info);
    }
    ld_reset_buffers();
    finish_load();
}

void app_net_message(WPARAM gen)
{
    na_event ev;
    if (!na_take(gen, &ev)) return;               /* an old, cancelled job */
    if (ev.have_header) {
        unsigned g = ld.gen;
        on_header(&ev);
        if (ld.gen != g) { free(ev.data); return; } /* restarted, cancelled or finished */
    }
    if (ev.data) {
        unsigned g = ld.gen;
        on_data(ev.data, ev.len);
        free(ev.data);
        if (ld.gen != g) return;
    }
    if (ev.done) on_done(&ev);
}

void app_input_event(const MSG *m) { na_entropy_event(m); }

static void finish_load(void)
{
    g_app.load_ms = GetTickCount() - ld.t0;
    g_app.loading = 0;
    g_app.progress = 100;
    chrome_set_loading(0);
    if (!g_app.is_local) prefs_mru_add(g_app.url);
    tabs_set_title(sp_title(g_app.parser));
    if (ld.shown) {
        ld.shown = 0;
        ui_page_progress();
        ui_set_address(g_app.url);
        ui_update_buttons();
    } else {
        ui_page_changed();
    }
    tabs_page_loaded();
    if (jsp_busy()) {                      /* [JS] scripts still running: Stop stays enabled */
        g_app.loading = 1;
        chrome_set_loading(1);
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("JavaScript in esecuzione... (Esc per fermare)"));
        ui_update_buttons();
        ui_update_status();
        return;
    }
    images_next();
}

/* [JS] WM_NZJS_DONE: the scripts have finished (or hit a cap) */
void app_js_done(LPARAM lp)
{
    nzjs_stats st;
    size_t len = 0, chars;
    int spa = 0;
    char *h = jsp_take(lp, &len, &st, &spa);
    if (!h) return;                                     /* abandoned: Stop or another page */
    chars = jsp_text_chars(h);
    if (chars < 200 || (st.stopped && !spa)) {          /* nothing better than what is on screen */
        free(h);
        g_app.loading = 0;
        chrome_set_loading(0);
        if (st.stopped) snprintf(g_app.conn_status, sizeof g_app.conn_status, T("JavaScript fermato: pagina troppo pesante per questo PC"));
        else snprintf(g_app.conn_status, sizeof g_app.conn_status, T("JavaScript non ha aggiunto nulla alla pagina"));
        ui_update_buttons();
        ui_update_status();
        images_next();
        return;
    }
    ld.shown = 0;
    render_html(h, len, g_app.url, 1);
    free(h);
    snprintf(g_app.conn_status, sizeof g_app.conn_status, T("JavaScript eseguito: %u,%u s, %u KB"),
             st.ms_total / 1000, (st.ms_total % 1000) / 100, (unsigned)(st.peak_bytes >> 10));
    finish_load();
}

static void load_url(const char *url)
{
    DWORD t0 = GetTickCount();
    url_parts u;

    if (ld.gen) { na_cancel(); ld.gen = 0; }     /* drop any download still running */
    jsp_stop();                                  /* [JS] and the scripts of the old page */
    ld_reset_buffers();
    ld.shown = 0;
    g_app.loading = 1;
    g_app.progress = 0;
    chrome_set_loading(1);
    ui_update_buttons();
    snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Pagina locale (nessuna rete)"));
    url_parse(url, &u);
    g_app.is_local = !strcmp(u.scheme, "about") || !strcmp(u.scheme, "file");

    if (!strcmp(u.scheme, "about")) {
        static char info[4096];
        const char *html = build_home();
        int dedup = 0;
        if (!strcmp(u.path, "test")) {
            html = test_html; dedup = 1;                    /* nav is collapsed on reload */
        } else if (!strcmp(u.path, "guida")) {
            html = lang_page(PAGE_HELP);
        } else if (!strcmp(u.path, "ponte")) {
            html = ponte_html;
        } else if (!strcmp(u.path, "utf8")) {
            html = utf8_html;
        } else if (!strcmp(u.path, "info")) {
            snprintf(info, sizeof info,
                "<html><head><title>Informazioni</title></head><body><h1>NotZilla 98 " SB_VERSION "</h1>"
                "<p>Motore: Win98 SafeBrowser (parser a flusso zero-DOM). File impostazioni: %s</p>"
                "<h2>Politica di sicurezza</h2><ul>"
                "<li>Nessun JavaScript, ActiveX, plugin, MSHTML o componente di Internet Explorer.</li>"
                "<li>HTML letto a flusso: script, stili, SVG, iframe, oggetti e tracker vengono scartati "
                "mentre arrivano, senza mai costruire un DOM.</li>"
                "<li>Parametri di tracciamento (utm_*, fbclid, gclid) rimossi dai link.</li>"
                "<li>Immagini (solo JPEG/PNG) decodificate da stb_image con limiti rigidi: max 1 MB compresse, "
                "1024 pixel di lato, 4 MB di memoria.</li>"
                "<li>HTTPS tramite BearSSL 0.6 integrato (TLS 1.2, 120 autorit&agrave; di certificazione Mozilla), "
                "indipendente dalla crittografia di Windows 98. Connessione attuale: %s</li>"
                "<li>Rete in un thread separato: timeout di 10 s (connessione), 15 s (inattivit&agrave;), 90 s (totale); "
                "Ferma risponde entro un quarto di secondo.</li></ul>"
                "<h2>Limiti di memoria per pagina</h2><ul>"
                "<li>Token: %u (12 byte ciascuno)</li><li>Testo e link: %u KB</li>"
                "<li>Link indicizzati: %u</li><li>Memoria fissa del parser: %u KB</li></ul>"
                "<p><a href=\"about:home\">Pagina iniziale</a></p></body></html>",
                prefs_path(), last_tls[0] ? last_tls : T("nessuna finora"), SP_MAX_TOKENS, SP_MAX_TEXTPOOL / 1024, SP_MAX_LINKS, (unsigned)(sp_memory_reserved() / 1024));
            html = info;
        }
        begin_page(url, dedup);
        feed_string(html);
    } else if (!strcmp(u.scheme, "file")) {
        load_local_file(url);
        if (sp_looks_like_spa(g_app.parser)) show_spa_block(url);
    } else if (!strcmp(u.scheme, "http") || !strcmp(u.scheme, "https")) {
        if (net_start_page(url, 0)) return;         /* asynchronous: WM_NET finishes it */
    } else {
        show_error(url, T("Indirizzo non supportato"),
                   "Sono supportati solo http, https, file e about. Altri protocolli sono bloccati per sicurezza.");
    }

    g_app.load_ms = GetTickCount() - t0;
    g_app.loading = 0;
    g_app.progress = 100;
    chrome_set_loading(0);
    ui_page_changed();
}

/* ------------------------------------------------------------------ */
/* Navigation & history                                                */
/* ------------------------------------------------------------------ */
static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

void app_navigate(const char *url, int add_history)
{
    char clean[URL_MAX];
    if ((!strncmp(url, "nzvideo:", 8) || !strncmp(url, "yt:", 3) || !strncmp(url, "nzmp4:", 6)) && video_open(url)) return;
    snprintf(clean, sizeof clean, "%s", url);
    url_strip_tracking(clean);
    if (add_history) {
        int i;
        for (i = g_app.hist_pos + 1; i < g_app.hist_n; i++) { free(g_app.hist[i]); g_app.hist[i] = NULL; }
        g_app.hist_n = g_app.hist_n ? g_app.hist_pos + 1 : 0;
        if (g_app.hist_n == SB_HISTORY) {
            free(g_app.hist[0]);
            memmove(g_app.hist, g_app.hist + 1, (SB_HISTORY - 1) * sizeof(char *));
            g_app.hist_n--;
        }
        g_app.hist[g_app.hist_n] = dupstr(clean);
        g_app.hist_pos = g_app.hist_n++;
    }
    snprintf(g_app.url, sizeof g_app.url, "%s", clean);
    load_url(g_app.url);
}

void app_post(const char *url, const char *body)
{
    url_parts u;
    url_parse(url, &u);
    if (strcmp(u.scheme, "http") && strcmp(u.scheme, "https")) { app_navigate(url, 1); return; }
    free(pending_post);
    pending_post = dupstr(body);
    app_navigate(url, 1);
    free(pending_post); pending_post = NULL;      /* if load_url did not use it */
}

void app_link_url(int link_id, char *out, size_t cap)
{
    uint32_t n;
    const sp_link *l = sp_links(g_app.parser, &n);
    out[0] = 0;
    if (link_id < 1 || (uint32_t)link_id > n) return;
    url_resolve(g_app.url, sp_pool(g_app.parser) + l[link_id - 1].off, out, cap);
    url_unwrap_redirect(out, cap);          /* DDG / Google click-tracking redirects */
    url_strip_tracking(out);
}

void app_follow_link(int link_id)
{
    char url[URL_MAX];
    app_link_url(link_id, url, sizeof url);
    if (url[0]) app_navigate(url, 1);
}

/* "Apri in una nuova finestra": a second notzilla98.exe with the address */
void app_new_window(const char *url)
{
    char exe[MAX_PATH], cmd[MAX_PATH + URL_MAX + 8];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    if (!url || !*url || !GetModuleFileNameA(NULL, exe, sizeof exe)) return;
    if (strchr(url, '"')) return;                  /* would break the command line */
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s\"", exe, url);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void app_back(void)
{
    if (g_app.hist_pos > 0) { g_app.hist_pos--; app_navigate(g_app.hist[g_app.hist_pos], 0); }
}

void app_forward(void)
{
    if (g_app.hist_pos < g_app.hist_n - 1) { g_app.hist_pos++; app_navigate(g_app.hist[g_app.hist_pos], 0); }
}

void app_reload(void) { if (g_app.url[0]) load_url(g_app.url); }
void app_stop(void)
{
    int was_page = ld.gen && ld.job == J_PAGE;
    if (jsp_busy() && !ld.gen) {          /* [JS] Stop while scripts run: keep the page as it is */
        jsp_stop();
        g_app.loading = 0;
        chrome_set_loading(0);
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("JavaScript fermato dall'utente"));
        ui_update_buttons();
        ui_update_status();
        images_next();
        return;
    }
    jsp_stop();
    na_cancel();
    ld.gen = 0;
    if (was_page) {                       /* keep whatever has arrived so far */
        if (ld.mode == M_HTML || ld.mode == M_TEXT) sp_end(g_app.parser);
        else if (ld.mode == M_NONE) show_error(g_app.url, T("Caricamento interrotto"), T("Hai premuto Ferma prima che il server rispondesse."));
        sp_set_raw_sink(g_app.parser, NULL, NULL);
        ld_reset_buffers();
        snprintf(g_app.conn_status, sizeof g_app.conn_status, T("Interrotto dall'utente"));
        finish_load();
    } else {
        g_app.loading = 0; chrome_set_loading(0); ui_update_buttons();
    }
}
void app_home(void)   { app_navigate(SB_HOME, 1); }


/* ------------------------------------------------------------------ */
/* Commands (toolbar, menus, links bar, sidebar)                       */
/* ------------------------------------------------------------------ */
static int is_edit(HWND w)
{
    char cls[16];
    if (!w || !GetClassNameA(w, cls, sizeof cls)) return 0;
    return !lstrcmpiA(cls, "Edit");
}

/* Windows 10/11 keep the clipboard open for a moment (clipboard history,
 * cloud clipboard, other programs): OpenClipboard() then fails and the copy
 * was silently lost. Retry for about half a second. */
static int open_clipboard(void)
{
    int i;
    for (i = 0; i < 25; i++) {
        if (OpenClipboard(g_app.main)) return 1;
        Sleep(20);
    }
    return 0;
}

/* Windows 10/11 "compatibility mode: Windows 98" swaps the program's heap
 * calls for an emulated Win9x heap, whose handles the clipboard rejects
 * (SetClipboardData -> error 6). KernelBase.dll (Windows 7 and later only)
 * holds the real GlobalAlloc, outside the shims. */
typedef HGLOBAL (WINAPI *global_alloc_fn)(UINT, SIZE_T);
static int use_real_heap;

static HGLOBAL clip_alloc(size_t n)
{
    static global_alloc_fn real;
    static int looked;
    if (use_real_heap) {
        if (!looked) {
            HMODULE k = LoadLibraryA("kernelbase.dll");
            looked = 1;
            if (k) real = (global_alloc_fn)(void (*)(void))GetProcAddress(k, "GlobalAlloc");
        }
        if (real) return real(GMEM_MOVEABLE, n);
    }
    return GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, n);
}

static HGLOBAL global_copy(const void *data, size_t n)
{
    HGLOBAL h = clip_alloc(n);
    void *p;
    if (!h) return NULL;
    p = GlobalLock(h);
    if (!p) { GlobalFree(h); return NULL; }
    memcpy(p, data, n);
    GlobalUnlock(h);
    return h;
}

/* Plan B: let a hidden EDIT control do the copying, exactly as when copying
 * from the address bar (which works everywhere) */
static int copy_via_edit(const char *text)
{
    static HWND ed;
    size_t n = strlen(text);
    char *tmp = NULL;
    if (!ed) ed = CreateWindowExA(0, "EDIT", "", WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                  0, 0, 10, 10, g_app.main, NULL, g_app.inst, NULL);
    if (!ed) return 0;
    SendMessageA(ed, EM_LIMITTEXT, 0, 0);
    if (n > 60000) {                       /* Win9x multiline EDIT holds 64 KB at most */
        tmp = (char *)malloc(60001);
        if (!tmp) return 0;
        memcpy(tmp, text, 60000); tmp[60000] = 0;
        text = tmp;
    }
    SetWindowTextA(ed, text);
    free(tmp);
    {
        int tries, ok = 0;
        for (tries = 0; tries < 5 && !ok; tries++) {
            int i;
            /* the EDIT opens the clipboard once and gives up if it is busy: wait until it is free */
            for (i = 0; i < 25; i++) {
                if (OpenClipboard(ed)) { CloseClipboard(); break; }
                Sleep(20);
            }
            SendMessageA(ed, EM_SETSEL, 0, -1);
            SendMessageA(ed, WM_COPY, 0, 0);
            ok = IsClipboardFormatAvailable(CF_TEXT) && GetClipboardOwner() == ed;
        }
        SetWindowTextA(ed, "");
        return ok;
    }
}

void app_copy_text(const char *text)
{
    size_t n = strlen(text) + 1;
    HGLOBAL h;
    int ok = 0, step = 0;
    DWORD err = 0;
    if (open_clipboard()) {
        step = 1;
        if (EmptyClipboard()) {
            step = 2;
            if ((h = global_copy(text, n)) != NULL) {
                step = 3;
                if (SetClipboardData(CF_TEXT, h)) ok = 1;
                else {
                    err = GetLastError();
                    GlobalFree(h);
                    if (!use_real_heap) {                 /* compatibility layer: retry with the real heap */
                        use_real_heap = 1;
                        if ((h = global_copy(text, n)) != NULL) {
                            if (SetClipboardData(CF_TEXT, h)) ok = 1; else err = GetLastError();
                        }
                    }
                }
            } else err = GetLastError();
        } else err = GetLastError();
        if (ok && !(GetVersion() & 0x80000000u)) {
            /* NT (Win11): also the Unicode text, independent of the keyboard locale */
            int wn = MultiByteToWideChar(1252, 0, text, (int)n, NULL, 0);
            if (wn > 0) {
                WCHAR *w = (WCHAR *)malloc((size_t)wn * sizeof(WCHAR));
                if (w) {
                    MultiByteToWideChar(1252, 0, text, (int)n, w, wn);
                    if ((h = global_copy(w, (size_t)wn * sizeof(WCHAR))) != NULL && !SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
                    free(w);
                }
            }
        }
        CloseClipboard();
    } else err = GetLastError();
    if (ok) return;
    if (copy_via_edit(text)) return;
    {
        char msg[200];
        snprintf(msg, sizeof msg, "Copia non riuscita (passo %d, errore Windows %lu).\r\n\r\n"
                 "Su Windows 10/11 togli la \"Modalita' compatibilita'\" dalle Proprieta' di "
                 "notzilla98.exe: NotZilla funziona gia' su Windows 11 senza, e lo strato di "
                 "compatibilita' Windows 98 altera la memoria che serve agli Appunti.", step, (unsigned long)err);
        MessageBoxA(g_app.main, msg, SB_APPNAME, MB_OK | MB_ICONEXCLAMATION);
    }
}

/* Common file dialogs. Win9x wants the 4.0 structure size; NT gets the
 * full one. OFN_EXPLORER + OFN_NOCHANGEDIR, and COM initialised first on NT:
 * the Windows 10/11 dialog hosts shell extensions that expect it. */
static void file_dialog_prepare(OPENFILENAMEA *of)
{
    static int com_done;
    memset(of, 0, sizeof *of);
    if (GetVersion() & 0x80000000u) {
#ifdef OPENFILENAME_SIZE_VERSION_400A
        of->lStructSize = OPENFILENAME_SIZE_VERSION_400A;
#else
        of->lStructSize = 76;
#endif
    } else {
        of->lStructSize = sizeof *of;
        if (!com_done) {
            HMODULE ole = LoadLibraryA("ole32.dll");
            typedef long (WINAPI *coinit_fn)(void *);
            coinit_fn ci = ole ? (coinit_fn)(void (*)(void))GetProcAddress(ole, "CoInitialize") : NULL;
            if (ci) ci(NULL);
            com_done = 1;
        }
    }
    of->hwndOwner = g_app.main;
}

void app_file_dialog(OPENFILENAMEA *of) { file_dialog_prepare(of); }

static void open_file_dialog(void)
{
    OPENFILENAMEA of;
    char path[MAX_PATH] = "", url[URL_MAX];
    file_dialog_prepare(&of);
    of.lpstrFilter = "Pagine HTML (*.htm;*.html)\0*.htm;*.html\0File di testo (*.txt)\0*.txt\0Tutti i file (*.*)\0*.*\0";
    of.lpstrFile = path;
    of.nMaxFile = sizeof path;
    of.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameA(&of)) return;
    url_from_user(path, url, sizeof url);
    app_navigate(url, 1);
}

/* ---- page export: plain text (numbered links) or clean HTML ---- */
#define PUT(s, len) WriteFile(f, (s), (DWORD)(len), &wr, NULL)
#define PUTS(s) PUT(s, strlen(s))

static void export_text(HANDLE f)
{
    uint32_t n, nl, i;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    const sp_link *links = sp_links(g_app.parser, &nl);
    const char *pool = sp_pool(g_app.parser);
    DWORD wr;
    char line[URL_MAX + 32];
    int col = 0;
    snprintf(line, sizeof line, "%s\r\n%s\r\n\r\n", sp_title(g_app.parser), g_app.url);
    PUT(line, strlen(line));
    for (i = 0; i < n; i++) {
        switch (t[i].type) {
        case TOK_TEXT:
            PUT(pool + t[i].off, t[i].len); col = 1;
            break;
        case TOK_LINK_END: {
            uint32_t k = i;                          /* the link opened by the closest TOK_LINK_START */
            while (k > 0 && t[k].type != TOK_LINK_START) k--;
            if (t[k].type == TOK_LINK_START) { snprintf(line, sizeof line, " [%u]", (unsigned)t[k].aux); PUT(line, strlen(line)); }
            break;
        }
        case TOK_LIST_ITEM: PUT("\r\n  - ", 6); col = 1; break;
        case TOK_TD: if (col) PUT(" | ", 3); break;
        case TOK_HEADING: case TOK_PARA: case TOK_HR:
            PUT(col ? "\r\n\r\n" : "\r\n", col ? 4 : 2); col = 0; break;
        case TOK_BR: case TOK_BLOCK_END: case TOK_LIST_END: case TOK_TR: case TOK_TABLE_END:
            if (col) PUT("\r\n", 2);
            col = 0; break;
        default: break;
        }
    }
    if (nl) {
        PUT("\r\n\r\nCollegamenti:\r\n", 18);
        for (i = 0; i < nl; i++) {
            char abs[URL_MAX];
            url_resolve(g_app.url, pool + links[i].off, abs, sizeof abs);
            snprintf(line, sizeof line, "[%u] %s\r\n", (unsigned)(i + 1), abs);
            PUT(line, strlen(line));
        }
    }
}

static void put_esc(HANDLE f, const char *s, size_t n)
{
    char out[1024];
    size_t o = 0, i;
    DWORD wr;
    for (i = 0; i < n; i++) {
        const char *r = s[i] == '<' ? "&lt;" : s[i] == '>' ? "&gt;" : s[i] == '&' ? "&amp;" : s[i] == '"' ? "&quot;" : NULL;
        if (o + 8 > sizeof out) { PUT(out, o); o = 0; }
        if (r) { size_t k = strlen(r); memcpy(out + o, r, k); o += k; }
        else out[o++] = s[i];
    }
    if (o) PUT(out, o);
}

/* the page as NotZilla shows it, as simple HTML 3.2 (readable offline in
 * NotZilla itself or in any browser of the time) */
static void export_html(HANDLE f)
{
    uint32_t n, i;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    const char *pool = sp_pool(g_app.parser);
    const char *title = *sp_title(g_app.parser) ? sp_title(g_app.parser) : g_app.url;
    DWORD wr;
    char line[URL_MAX + 64];
    int heading = 0, in_link = 0, pre = 0;
    SYSTEMTIME st;
    GetLocalTime(&st);
    PUTS("<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=windows-1252\">\r\n<title>");
    put_esc(f, title, strlen(title));
    PUTS("</title></head><body>\r\n<p><small>Salvata con NotZilla 98 da <a href=\"");
    put_esc(f, g_app.url, strlen(g_app.url));
    PUT("\">", 2);
    put_esc(f, g_app.url, strlen(g_app.url));
    snprintf(line, sizeof line, "</a> il %02d/%02d/%04d alle %02d:%02d</small></p><hr>\r\n",
             st.wDay, st.wMonth, st.wYear, st.wHour, st.wMinute);
    PUT(line, strlen(line));
    for (i = 0; i < n; i++) {
        const sp_token *k = &t[i];
        switch (k->type) {
        case TOK_TEXT: put_esc(f, pool + k->off, k->len); break;
        case TOK_HEADING:
            heading = k->aux > 6 ? 6 : k->aux;
            snprintf(line, sizeof line, "\r\n<h%d>", heading); PUT(line, strlen(line));
            break;
        case TOK_BLOCK_END:
            if (heading) { snprintf(line, sizeof line, "</h%d>\r\n", heading); PUT(line, strlen(line)); heading = 0; }
            break;
        case TOK_PARA:      if (!heading) PUT(k->aux ? "\r\n<p>" : "\r\n<br>", k->aux ? 5 : 6); break;
        case TOK_BR:        PUT("<br>\r\n", 6); break;
        case TOK_HR:        PUT("\r\n<hr>\r\n", 8); break;
        case TOK_LIST_ITEM: PUT("\r\n<li>", 6); break;
        case TOK_LIST_END:  PUT("<br>\r\n", 6); break;
        case TOK_BOLD_ON:   PUT("<b>", 3); break;
        case TOK_BOLD_OFF:  PUT("</b>", 4); break;
        case TOK_PRE_ON:    PUT("\r\n<pre>", 7); pre = 1; break;
        case TOK_PRE_OFF:   if (pre) PUT("</pre>\r\n", 8); pre = 0; break;
        case TOK_LINK_START: {
            char abs[URL_MAX];
            app_link_url(k->aux, abs, sizeof abs);
            if (in_link) PUT("</a>", 4);
            PUT("<a href=\"", 9); put_esc(f, abs, strlen(abs)); PUT("\">", 2);
            in_link = 1;
            break;
        }
        case TOK_LINK_END:  if (in_link) PUT("</a>", 4); in_link = 0; break;
        case TOK_IMG:
            if (k->len) { PUT("[Immagine: ", 11); put_esc(f, pool + k->off, k->len); PUT("] ", 2); }
            break;
        case TOK_COLLAPSED: break;
        case TOK_TABLE:     PUTS("\r\n<table border=1 cellpadding=3 cellspacing=0>"); break;
        case TOK_TR:        PUTS("\r\n<tr>"); break;
        case TOK_TD:
            if (k->aux > 1) snprintf(line, sizeof line, "<td valign=top colspan=%u>", (unsigned)k->aux);
            else snprintf(line, sizeof line, "<td valign=top>");
            PUTS(line);
            break;
        case TOK_TABLE_END: PUTS("</table>\r\n"); break;
        default: break;
        }
    }
    if (in_link) PUT("</a>", 4);
    if (pre) PUT("</pre>", 6);
    PUT("\r\n</body></html>\r\n", 18);
}
#undef PUT
#undef PUTS

/* OFFLINE (the reading list) in the data folder: next to the program or in
 * Documenti\NotZilla98. C:\NOTZILLA98\OFFLINE is still used if it exists
 * (pages saved by older builds). */
static int offline_dir(char *dir, size_t cap)
{
    snprintf(dir, cap, "C:\\NOTZILLA98\\OFFLINE");
    if (GetFileAttributesA(dir) != 0xFFFFFFFFu) return 1;
    snprintf(dir, cap, "%sOFFLINE", app_data_dir());
    CreateDirectoryA(dir, NULL);
    return GetFileAttributesA(dir) != 0xFFFFFFFFu;
}

/* opens (creating it if needed) INDICE.HTM, positioned at the end */
static HANDLE open_index(const char *dir, char *idx, size_t cap)
{
    static const char head[] = "<html><head><title>Lista di lettura - NotZilla 98</title></head><body>"
        "<h1>Lista di lettura</h1><p>Pagine salvate con il pulsante Download: si leggono anche senza rete. "
        "I file sono in questa cartella e si possono copiare su un dischetto.</p>\r\n";
    HANDLE f;
    DWORD wr;
    int fresh;
    snprintf(idx, cap, "%s\\INDICE.HTM", dir);
    fresh = GetFileAttributesA(idx) == 0xFFFFFFFFu;
    f = CreateFileA(idx, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return f;
    SetFilePointer(f, 0, NULL, FILE_END);
    if (fresh) WriteFile(f, head, sizeof head - 1, &wr, NULL);
    return f;
}

static void reading_list_url(char *url, size_t cap)
{
    char dir[MAX_PATH], idx[MAX_PATH + 16];
    HANDLE f;
    url[0] = 0;
    if (!offline_dir(dir, sizeof dir)) return;
    f = open_index(dir, idx, sizeof idx);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    url_from_user(idx, url, cap);
}

/* toolbar "Download" / Ctrl+Shift+S: no dialog at all, straight into the
 * reading list with an 8.3 name, and a line added to INDICE.HTM */
static void save_offline(void)
{
    char dir[MAX_PATH], path[MAX_PATH + 16], idx[MAX_PATH + 16], line[URL_MAX + 600], esc[600];
    const char *title = *sp_title(g_app.parser) ? sp_title(g_app.parser) : g_app.url;
    HANDLE f;
    DWORD wr;
    int i;
    SYSTEMTIME st;
    if (!offline_dir(dir, sizeof dir)) {
        MessageBoxA(g_app.main, T("Impossibile creare la cartella OFFLINE (accanto al programma o in Documenti\\NotZilla98)."), SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }
    for (i = 1; i < 10000; i++) {
        snprintf(path, sizeof path, "%s\\P%04d.HTM", dir, i);
        if (GetFileAttributesA(path) == 0xFFFFFFFFu) break;
    }
    if (i == 10000) { MessageBoxA(g_app.main, T("La Lista di lettura e' piena (9999 pagine)."), SB_APPNAME, MB_ICONEXCLAMATION); return; }
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { MessageBoxA(g_app.main, T("Impossibile scrivere il file."), SB_APPNAME, MB_ICONEXCLAMATION); return; }
    export_html(f);
    CloseHandle(f);

    f = open_index(dir, idx, sizeof idx);
    if (f != INVALID_HANDLE_VALUE) {
        GetLocalTime(&st);
        html_escape(title, esc, sizeof esc);
        snprintf(line, sizeof line, "<p><a href=\"P%04d.HTM\">%s</a><br><small>%02d/%02d/%04d - ",
                 i, esc, st.wDay, st.wMonth, st.wYear);
        WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
        html_escape(g_app.url, esc, sizeof esc);
        snprintf(line, sizeof line, "%s</small></p>\r\n", esc);
        WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
        CloseHandle(f);
    }
    snprintf(line, sizeof line, T("Pagina salvata nella Lista di lettura:\n%s\n\n"
             "La ritrovi da Preferiti > Lista di lettura, anche senza rete."), path);
    MessageBoxA(g_app.main, line, SB_APPNAME, MB_ICONINFORMATION);
}

/* File > Salva con nome: HTML or text, user's choice of folder */
static void save_page_as(void)
{
    OPENFILENAMEA of;
    char path[MAX_PATH] = "PAGINA.HTM";
    HANDLE f;
    int as_text;
    file_dialog_prepare(&of);
    of.lpstrFilter = "Pagina HTML (*.htm)\0*.htm\0File di testo (*.txt)\0*.txt\0";
    of.nFilterIndex = 1;
    of.lpstrFile = path;
    of.nMaxFile = sizeof path;
    of.lpstrDefExt = "htm";
    of.lpstrTitle = "Salva pagina con nome";
    of.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameA(&of)) return;
    {
        size_t n = strlen(path);
        as_text = of.nFilterIndex == 2 || (n > 4 && !lstrcmpiA(path + n - 4, ".txt"));
    }
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        MessageBoxA(g_app.main, T("Impossibile scrivere il file."), SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }
    if (as_text) export_text(f); else export_html(f);
    CloseHandle(f);
}

static int ponte_required(void)
{
    if (g_app.ponte_host[0]) return 1;
    MessageBoxA(g_app.main,
        "Il Ponte Web non e' configurato.\n\n"
        "NotZilla 98 funziona gia' da solo (HTTPS e traduzione avvengono su questo PC).\n"
        "Per usare un server ponte, scrivi il suo indirizzo in NOTZILLA.INI:\n\n"
        "[Ponte]\nHost=nome-del-server:porta", "Ponte Web - " SB_APPNAME, MB_ICONINFORMATION);
    return 0;
}

static void side_show(int mode)
{
    if (g_app.side_visible && g_app.side_mode == mode) g_app.side_visible = 0;
    else { g_app.side_visible = 1; g_app.side_mode = mode; }
    ui_main_layout();
}

void app_command(int cmd)
{
    char buf[URL_MAX], url[URL_MAX];
    int save = 1;

    if (cmd >= CMD_FAV_BASE && cmd < CMD_FAV_BASE + g_app.nfavs) {
        app_navigate(g_app.favs[cmd - CMD_FAV_BASE].url, 1);
        return;
    }
    if (cmd >= CMD_NEWS_BASE && cmd < CMD_NEWS_BASE + n_news_links) {
        app_navigate(news_links[cmd - CMD_NEWS_BASE].url, 1);
        return;
    }
    if (cmd >= CMD_HIST_BASE && cmd < CMD_HIST_BASE + g_app.hist_n) {
        g_app.hist_pos = cmd - CMD_HIST_BASE;
        app_navigate(g_app.hist[g_app.hist_pos], 0);
        return;
    }
    switch (cmd) {
    case CMD_BACK:    app_back(); return;
    case CMD_FWD:     app_forward(); return;
    case CMD_STOP:    app_stop(); return;
    case CMD_RELOAD:  app_reload(); return;
    case CMD_HOME:    app_home(); return;
    case CMD_GO:
        GetWindowTextA(g_app.addr, buf, sizeof buf);
        url_from_user(buf, url, sizeof url);
        app_navigate(url, 1);
        return;
    case CMD_SEARCH:
        SetWindowTextA(g_app.addr, "");
        SetFocus(g_app.addr);
        return;
    case CMD_FAVS:       side_show(SIDE_BOOKMARKS); break;
    case CMD_EXTRACTORS: side_show(SIDE_EXTRACTORS); break;
    case CMD_HISTORY:    side_show(SIDE_HISTORY); break;
    case CMD_DOWNLOAD:   save_offline(); return;
    case CMD_SAVEAS:     save_page_as(); return;
    case CMD_READLIST: {
        char u[URL_MAX];
        reading_list_url(u, sizeof u);
        if (u[0]) app_navigate(u, 1);
        return;
    }
    case CMD_SIDEBAR:  g_app.side_visible = !g_app.side_visible; ui_main_layout(); break;
    case CMD_LINKSBAR: g_app.links_visible = !g_app.links_visible; ui_main_layout(); break;
    case CMD_PRINT:    print_page(g_app.main); return;
    case CMD_QR:       ui_show_qr_window(g_app.url); return;
    case CMD_PONTE:
        if (!g_app.opt_ponte && !ponte_required()) return;
        g_app.opt_ponte = !g_app.opt_ponte;
        if (!g_app.opt_ponte && g_app.engine == ENGINE_PROXY) g_app.engine = ENGINE_MODERN;
        break;
    case CMD_DIETA:    g_app.opt_dieta = !g_app.opt_dieta; prefs_save(); app_reload(); return;
    case CMD_ADBLOCK:  g_app.opt_adblock = !g_app.opt_adblock; prefs_save(); app_reload(); return;
    case CMD_TESTO:    g_app.opt_testo = !g_app.opt_testo; ui_relayout(); break;
    case CMD_LANG0: case CMD_LANG1: case CMD_LANG2: case CMD_LANG3:
        lang_set(cmd - CMD_LANG0);
        prefs_save();
        ui_language_changed();
        if (!strncmp(g_app.url, "about:", 6)) app_reload();
        return;
    case CMD_ENGINE0: case CMD_ENGINE1: case CMD_ENGINE2: case CMD_ENGINE3:
        if (cmd == CMD_ENGINE3 && !(g_app.opt_ponte || (ponte_required() && (g_app.opt_ponte = 1)))) {
            ui_update_buttons();                           /* put the combo back */
            return;
        }
        g_app.engine = cmd - CMD_ENGINE0;
        prefs_save();
        ui_relayout();
        images_next();                                     /* Moderno: pictures of this page */
        break;
    case CMD_NEWTAB:   tabs_new(); return;
    case CMD_DLMGR:    dl_window_show(); return;
    case CMD_YTLOGIN:  yt_login_dialog(g_app.main); return;
    case CMD_CLOSETAB: tabs_close(-1); return;
    case CMD_JS0: case CMD_JS1: case CMD_JS2:          /* [JS] */
        g_app.opt_js = cmd - CMD_JS0;
        prefs_save();
        if (g_app.opt_js == JS_OFF && jsp_busy()) app_stop();
        ui_update_buttons();
        return;
    case CMD_READER:
        g_app.opt_reader = !g_app.opt_reader;
        ui_relayout();
        images_next();
        break;
    case CMD_IMAGES:
        g_app.opt_images = !g_app.opt_images;
        prefs_save();
        ui_relayout();
        images_next();
        break;
    case CMD_SIZE0: case CMD_SIZE1: case CMD_SIZE2: case CMD_SIZE3: case CMD_SIZE4:
        g_app.text_size = cmd - CMD_SIZE0;
        prefs_save();
        ui_relayout();
        break;
    case CMD_OPEN:     open_file_dialog(); return;
    case CMD_EXIT:     DestroyWindow(g_app.main); return;
    case CMD_COPYURL:  app_copy_text(g_app.url); return;
    case CMD_CUT: case CMD_COPY: case CMD_PASTE: case CMD_SELALL: {
        HWND f = GetFocus();
        if (is_edit(f)) {                 /* address bar or a form field */
            if (cmd == CMD_SELALL) SendMessageA(f, EM_SETSEL, 0, -1);
            else SendMessageA(f, cmd == CMD_CUT ? WM_CUT : cmd == CMD_COPY ? WM_COPY : WM_PASTE, 0, 0);
        } else if (cmd == CMD_COPY) {
            if (!ui_copy_selection()) MessageBeep(MB_OK);
        } else if (cmd == CMD_SELALL) {
            ui_select_all();
        } else if (cmd == CMD_PASTE && IsClipboardFormatAvailable(CF_TEXT)) {
            /* the page itself takes no text: paste into the address bar, as Ctrl+L, Ctrl+V */
            SetFocus(g_app.addr);
            SendMessageA(g_app.addr, EM_SETSEL, 0, -1);
            SendMessageA(g_app.addr, WM_PASTE, 0, 0);
        } else MessageBeep(MB_OK);
        return;
    }
    case CMD_ADDFAV:
        prefs_add_fav(sp_title(g_app.parser), g_app.url);
        if (!g_app.side_visible) { g_app.side_visible = 1; g_app.side_mode = SIDE_BOOKMARKS; ui_main_layout(); }
        break;
    case CMD_HELP:     app_navigate("about:guida", 1); return;
    case CMD_INFO:     app_navigate("about:info", 1); return;
    case CMD_OPTIONS:
        snprintf(buf, sizeof buf,
            "Pagina iniziale: " SB_HOME "\nFile impostazioni: %s\n\nDieta Web: %s\nSolo Testo: %s\n"
            "AdBlock 98: %s\nPonte Web: %s\n\nCache su disco: nessuna (tutto resta in RAM).",
            prefs_path(), g_app.opt_dieta ? "attiva" : "no", g_app.opt_testo ? "attivo" : "no",
            g_app.opt_adblock ? "attivo" : "no", g_app.ponte_host[0] ? g_app.ponte_host : "non configurato");
        MessageBoxA(g_app.main, buf, T("Opzioni Internet"), MB_ICONINFORMATION);
        return;
    case CMD_ABOUT: {
        char about[1400], cap[80];
        snprintf(about, sizeof about,
            SB_FULLNAME "\n%s " SB_VERSION "\n\n%s\n\n%s\n%s\n\n%s\n"
            "BearSSL 0.6 (Thomas Pornin, MIT), QR Code generator (Nayuki, MIT),\n"
            "stb_image (%s), h264bsd + AAC PacketVideo\n(Android Open Source Project, Apache 2.0), "
            "OpenH264 (Cisco, BSD),\nminimp4 (CC0), QuickJS (Fabrice Bellard, MIT). %s: Mozilla (MPL 2.0).",
            T("Versione"),
            T("Traduce il Web moderno in pagine semplici e sicure per Windows 98 SE."),
            T("Ideato e sviluppato da Antonio Mazzariello."),
            T("Software libero e open source (licenza MIT). Licenze in LICENZE.TXT."),
            T("Componenti:"), T("pubblico dominio"), T("Certificati radice"));
        snprintf(cap, sizeof cap, "%s", T("&Informazioni su NotZilla 98"));
        { char *a = cap, *b = cap; for (; *a; a++) if (*a != '&') *b++ = *a; *b = 0; }
        MessageBoxA(g_app.main, about, cap, MB_ICONINFORMATION);
        return;
    }
    default:
        return;
    }
    if (save) prefs_save();
    ui_update_buttons();
}

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    MSG m;
    (void)prev;
    g_app.inst = inst;
    g_app.parser = sp_create();
    if (!g_app.parser) {
        MessageBoxA(NULL, T("Memoria insufficiente."), SB_APPNAME, MB_ICONSTOP);
        return 1;
    }
    na_init();
    prefs_load();
    yt_login_load();
    if (prefs_lang_missing()) {                 /* first start: which language? */
        lang_set(ui_choose_language(inst, lang_get()));
        prefs_save();
    }
    if (!ui_init(inst, show)) {
        MessageBoxA(NULL, T("Impossibile creare la finestra principale."), SB_APPNAME, MB_ICONSTOP);
        return 1;
    }

    if (cmd && *cmd) {                       /* sbrowser.exe C:\pagina.html  or  URL */
        char arg[URL_MAX], url[URL_MAX];
        size_t n;
        snprintf(arg, sizeof arg, "%s", cmd[0] == '"' ? cmd + 1 : cmd);
        n = strlen(arg);
        if (n && arg[n - 1] == '"') arg[n - 1] = 0;
        url_from_user(arg, url, sizeof url);
        app_navigate(url, 1);
    } else {
        app_home();
    }

    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        app_input_event(&m);
        if (m.message == WM_KEYDOWN) {
            int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (m.wParam == VK_F5) { app_reload(); continue; }
            if (m.wParam == VK_F1) { app_command(CMD_HELP); continue; }
            if (m.wParam == VK_F9) { app_command(CMD_READER); continue; }
            if (m.wParam == VK_ESCAPE && g_app.loading) { app_stop(); continue; }
            if (ctrl && m.wParam == 'O') { app_command(CMD_OPEN); continue; }
            if (ctrl && m.wParam == 'P') { app_command(CMD_PRINT); continue; }
            if (ctrl && m.wParam == 'T') { if (GetKeyState(VK_SHIFT) & 0x8000) tabs_reopen(); else tabs_new(); continue; }
            if (ctrl && m.wParam >= '1' && m.wParam <= '9' && !is_edit(GetFocus())) { tabs_select_num((int)(m.wParam - '0')); continue; }
            if (ctrl && (m.wParam == VK_PRIOR || m.wParam == VK_NEXT)) { tabs_next(m.wParam == VK_NEXT ? 1 : -1); continue; }
            if (ctrl && m.wParam == 'W') { tabs_close(-1); continue; }
            if (ctrl && m.wParam == VK_TAB) { tabs_next((GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1); continue; }
            if (ctrl && m.wParam == 'D') { app_command(CMD_ADDFAV); continue; }
            if (ctrl && m.wParam == 'J') { dl_window_show(); continue; }
            if (ctrl && m.wParam == 'S') { app_command((GetKeyState(VK_SHIFT) & 0x8000) ? CMD_DOWNLOAD : CMD_SAVEAS); continue; }
            /* Ctrl+A: Win9x edit fields do not select all by themselves */
            if (ctrl && m.wParam == 'A') { app_command(CMD_SELALL); continue; }
            if (ctrl && m.wParam == 'C' && !is_edit(GetFocus())) { app_command(CMD_COPY); continue; }
            if (ctrl && m.wParam == 'V' && !is_edit(GetFocus()) && !forms_has_focus()) { app_command(CMD_PASTE); continue; }
        }
        if (m.message == WM_SYSKEYDOWN && m.wParam == VK_HOME) { app_home(); continue; }
        if (m.message == WM_KEYDOWN && (m.wParam == VK_F6 ||
            (m.wParam == 'L' && (GetKeyState(VK_CONTROL) & 0x8000)))) {
            SetFocus(g_app.addr);
            SendMessageA(g_app.addr, EM_SETSEL, 0, -1);
            continue;
        }
        if (m.message == WM_SYSKEYDOWN && m.wParam == VK_LEFT)  { app_back(); continue; }
        if (m.message == WM_SYSKEYDOWN && m.wParam == VK_RIGHT) { app_forward(); continue; }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    dl_shutdown();
    video_shutdown();
    yt_discover_shutdown();
    na_shutdown();
    prefs_save();
    tabs_shutdown();
    ui_shutdown();
    sp_destroy(g_app.parser);
    return (int)m.wParam;
}
