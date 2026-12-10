/*
 * ui_win98.c - NotZilla 98: main window, menus, address row, page view
 *
 * The page view is a custom "SBView" child that lays out the token list
 * with GDI text calls (word wrap via GetTextExtentExPointA), double
 * buffered through one cached back buffer. The browser chrome (toolbar,
 * links bar, sidebar, status bar) lives in ui_chrome.c. Only Win95-era
 * ANSI APIs are used; no comctl32, no OLE, no MSHTML.
 */
#include "app.h"
#include "js_page.h"
#include "net_async.h"
#include "image.h"
#include "ui_res.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#define SB_IDC_HAND MAKEINTRESOURCE(32649)   /* IDC_HAND: Win98+, absent on 95 */

#define MARGIN    10
#define QR_MODULE 3
#define MAX_RUNS  120000

/* ------------------------------------------------------------------ */
/* Fonts                                                               */
/* ------------------------------------------------------------------ */
enum { F_BODY, F_BOLD, F_H1, F_H2, F_H3, F_MONO, F_NOTE, F_COUNT };
static HFONT fonts[F_COUNT][2];          /* [font][underline] */
static int   font_h[F_COUNT];
static HFONT ui_font;

static void create_fonts(void)
{
    static const struct { int h, w, it; const char *face; } spec[F_COUNT] = {
        { -13, FW_NORMAL, 0, "MS Sans Serif" }, { -13, FW_BOLD, 0, "MS Sans Serif" },
        { -26, FW_BOLD, 0, "Arial" },           { -20, FW_BOLD, 0, "Arial" },
        { -16, FW_BOLD, 0, "Arial" },           { -13, FW_NORMAL, 0, "Courier New" },
        { -11, FW_NORMAL, 1, "MS Sans Serif" } };
    HDC dc = GetDC(NULL);
    int i, u;
    for (i = 0; i < F_COUNT; i++) {
        TEXTMETRICA tm;
        for (u = 0; u < 2; u++)
            fonts[i][u] = CreateFontA(spec[i].h, 0, 0, 0, spec[i].w, (DWORD)spec[i].it, (DWORD)u, 0,
                                      ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, spec[i].face);
        SelectObject(dc, fonts[i][0]);
        GetTextMetricsA(dc, &tm);
        font_h[i] = tm.tmHeight + tm.tmExternalLeading + 2;
    }
    ReleaseDC(NULL, dc);
    ui_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);   /* MS Sans Serif 8 on Win98 */
}

/* ------------------------------------------------------------------ */
/* Layout: tokens -> positioned runs                                   */
/* ------------------------------------------------------------------ */
enum { RK_TEXT, RK_HR, RK_IMG, RK_FIELD, RK_BUTTON, RK_CHECK, RK_NOTE,
       RK_BOX,      /* table / cell: bg fill, RF_BORDER frame               */
       RK_RULE,     /* thin coloured line (under h1/h2)                      */
       RK_PIC };    /* picture: len = page image index, s = alt text         */
#define RF_BORDER 0x01
#define RF_ALIGNED 0x02   /* already shifted for line alignment */

typedef struct {
    const char *s;           /* text (pool or generated buffer) */
    int32_t  y;
    int16_t  x;
    uint16_t len, w, h;
    uint8_t  font, kind;     /* classic: F_* * 2 + underline; Moderno: font cache index */
    uint8_t  brk;            /* before this run: 0 same line, 1 wrapped, 2 new line, 3 new paragraph, 4 next cell */
    uint8_t  flags;
    uint16_t link;
    uint32_t fg, bg;         /* SP_COLOR_SET | rgb, 0 = default / none */
} run_t;

static run_t *runs;
static int    nruns, cap_runs, runs_truncated;
static int   *order;                 /* run indices sorted by y (tables lay out out of order) */
static int    cap_order, max_run_h;
static int    modern;                /* the last layout used the Moderno engine */
static char   genbuf[64 * 1024];
static int    ngen;
static int    doc_h, scroll_y, view_w, view_h, hover_link;

/* layout cursor */
static struct { int x, y, left, right, line_h, last_gap, brk, align, line_first, base; HDC dc; } L;

static const char *gen_str(const char *s, int n)
{
    char *d;
    if (ngen + n + 1 > (int)sizeof genbuf) return "";
    d = genbuf + ngen;
    memcpy(d, s, (size_t)n); d[n] = 0;
    ngen += n + 1;
    return d;
}

static run_t *add_run(int kind, int font, const char *s, int len, int w, int h, int link)
{
    run_t *r;
    if (nruns >= cap_runs) {
        int nc = cap_runs ? cap_runs * 2 : 4096;
        run_t *nr;
        if (nc > MAX_RUNS) nc = MAX_RUNS;
        if (nruns >= nc) { runs_truncated = 1; return NULL; }
        nr = (run_t *)realloc(runs, (size_t)nc * sizeof(run_t));
        if (!nr) { runs_truncated = 1; return NULL; }
        runs = nr; cap_runs = nc;
    }
    r = &runs[nruns++];
    r->s = s; r->len = (uint16_t)len; r->x = (int16_t)L.x; r->y = L.y;
    r->w = (uint16_t)(w < 0 ? 0 : w > 65535 ? 65535 : w); r->h = (uint16_t)(h < 0 ? 0 : h > 65535 ? 65535 : h);
    r->font = (uint8_t)font; r->kind = (uint8_t)kind; r->link = (uint16_t)link;
    r->brk = (uint8_t)L.brk; L.brk = 0;
    r->flags = 0; r->fg = 0; r->bg = 0;
    if (h > max_run_h) max_run_h = h;
    if (h > L.line_h) L.line_h = h;
    L.x += w;
    L.last_gap = 0;
    return r;
}

/* end of a line: smaller items sit on the bottom of the line, then the
 * whole line moves for center / right alignment */
static void finish_line(void)
{
    int i, dx = 0;
    if (L.align == 2) dx = (L.right - L.x) / 2;
    else if (L.align == 3) dx = L.right - L.x;
    if (dx < 0) dx = 0;
    for (i = L.line_first; i < nruns; i++) {
        run_t *r = &runs[i];
        if (r->kind == RK_BOX || r->y != L.y) continue;
        if (r->h < L.line_h && r->kind != RK_HR && r->kind != RK_RULE) r->y += L.line_h - r->h;
        r->x = (int16_t)(r->x + dx);
    }
}

static void newline(void)
{
    if (L.x > L.left || L.line_h) {
        finish_line();
        L.y += L.line_h ? L.line_h : font_h[F_BODY];
        if (L.brk < 2) L.brk = 2;
    }
    L.x = L.left; L.line_h = 0;
    L.line_first = nruns;
}

static void wrap_line(void)                 /* soft line break inside a paragraph */
{
    int had = L.brk;
    newline();
    if (L.brk == 2 && had < 2) L.brk = 1;
}

static void gap(int px)
{
    newline();
    if (!L.last_gap && L.y > MARGIN) { L.y += px; L.brk = 3; }
    L.last_gap = 1;
}

/* font of a run: classic F_* * 2 + underline, or (Moderno) a font cache
 * index; 0x80 marks a classic font used by the Moderno engine (forms) */
#define FC_MAX 48
typedef struct { HFONT f; int16_t px; uint8_t fam, bold, it, under, strike; int h, avgw; } fcache_t;
static fcache_t fc[FC_MAX];
static int      nfc;

static HFONT hfont_of(int font)
{
    if (modern && !(font & 0x80) && font < nfc) return fc[font].f;
    font &= 0x7F;
    return fonts[font >> 1][font & 1];
}

static int fheight_of(int font)
{
    if (modern && !(font & 0x80) && font < nfc) return fc[font].h;
    return font_h[(font & 0x7F) >> 1];
}

static int text_w(int font, const char *s, int n)
{
    SIZE sz;
    SelectObject(L.dc, hfont_of(font));
    GetTextExtentPoint32A(L.dc, s, n, &sz);
    return sz.cx;
}

/* word-wrapped text placement */
static void place_text(const char *s, int n, int font, int link, int kind, int pre)
{
    int fh = fheight_of(font);
    SelectObject(L.dc, hfont_of(font));
    while (n > 0) {
        int fit = 0, k, avail;
        SIZE sz;
        if (pre) {                                   /* honour newlines */
            const char *nl = (const char *)memchr(s, '\n', (size_t)n);
            if (nl == s) { newline(); if (!L.line_h) L.y += 0; L.line_h = fh; newline(); s++; n--; continue; }
            k = nl ? (int)(nl - s) : n;
        } else {
            if (L.x == L.left) while (n > 0 && *s == ' ') { s++; n--; }
            if (n <= 0) break;
            k = n;
        }
        avail = L.right - L.x;
        if (avail < 1) avail = 1;
        GetTextExtentExPointA(L.dc, s, k, avail, &fit, NULL, &sz);
        if (fit >= k) {
            if (!add_run(kind, font, s, k, sz.cx, fh, link)) return;
            s += k; n -= k;
            continue;
        }
        if (!pre) {
            int brk = fit;
            while (brk > 0 && s[brk] != ' ') brk--;
            if (brk > 0) {
                if (!add_run(kind, font, s, brk, text_w(font, s, brk), fh, link)) return;
                wrap_line();
                s += brk; n -= brk;
                continue;
            }
            if (L.x > L.left) { wrap_line(); continue; }
        }
        if (fit < 1) fit = 1;                         /* hard break */
        if (!add_run(kind, font, s, fit, text_w(font, s, fit), fh, link)) return;
        wrap_line();
        s += fit; n -= fit;
    }
}

static run_t *place_box(int kind, int font, const char *s, int w, int h, int link)
{
    run_t *r;
    if (L.x + w > L.right && L.x > L.left) newline();
    r = add_run(kind, font, s, (int)strlen(s), w, h, link);
    L.x += 6;
    return r;
}

/* form fields: placed after layout, when lines and table cells have
 * reached their final position */
static struct { uint32_t tok; int run; } fpl[64];
static int nfpl;
static void form_at(uint32_t tok, const run_t *r)
{
    if (r && nfpl < 64) { fpl[nfpl].tok = tok; fpl[nfpl].run = (int)(r - runs); nfpl++; }
}

static void layout_classic(HDC dc)
{
    uint32_t n, i;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    const char *pool = sp_pool(g_app.parser);
    int heading = 0, bold = 0, pre = 0, link = 0, qr_px = 0;
    int lynx = g_app.engine == ENGINE_LYNX;              /* everything in Courier New */
    int no_images = g_app.opt_testo || lynx;
    char tmp[600];

    nruns = 0; ngen = 0; runs_truncated = 0;
    nfpl = 0;
    memset(&L, 0, sizeof L);
    L.dc = dc;
    L.left = L.x = MARGIN; L.y = MARGIN;
    L.right = view_w - MARGIN - GetSystemMetrics(SM_CXVSCROLL) / 4;
    if (g_app.show_qr) {
        qr_px = qr_pixel_size(&g_app.page_qr, QR_MODULE);
        L.right -= qr_px + MARGIN;
    }
    if (L.right < L.left + 80) L.right = L.left + 80;
    if (g_app.page_img.bits && !no_images) L.y += g_app.page_img.h + 10;   /* picture on top */

    for (i = 0; i < n && !runs_truncated; i++) {
        const sp_token *k = &t[i];
        int font = ((pre || lynx) ? F_MONO : heading == 1 ? F_H1 : heading == 2 ? F_H2 :
                    heading ? F_H3 : bold ? F_BOLD : F_BODY) * 2 + (link ? 1 : 0);
        switch (k->type) {
        case TOK_TEXT:
            place_text(pool + k->off, (int)k->len, font, link, RK_TEXT, pre);
            break;
        case TOK_HEADING:
            gap(heading ? 4 : 12); heading = k->aux; bold = 0; L.left = MARGIN; L.x = L.left;
            break;
        case TOK_BLOCK_END:
            if (heading) { newline(); L.y += 4; L.last_gap = 1; }
            else newline();
            heading = 0; bold = 0;
            break;
        case TOK_PARA:
            if (k->aux) gap(8); else newline();
            break;
        case TOK_BR:
            if (L.x == L.left && !L.line_h) L.y += font_h[F_BODY];
            newline();
            break;
        case TOK_HR:
            gap(4); add_run(RK_HR, 0, "", 0, L.right - L.left, 8, 0); newline(); L.last_gap = 1;
            break;
        case TOK_LIST_ITEM: {
            int d = k->aux > 6 ? 6 : (k->aux < 1 ? 1 : k->aux);
            newline();
            L.left = MARGIN + d * 20; L.x = L.left - 12;
            add_run(RK_TEXT, F_BODY * 2, d & 1 ? "\x95" : "-", 1, 12, font_h[F_BODY], 0);
            break;
        }
        case TOK_LIST_END:
            newline();
            L.left = MARGIN + (k->aux > 6 ? 6 : k->aux) * 20; L.x = L.left;
            if (!k->aux) gap(4);
            break;
        case TOK_LINK_START: link = k->aux; break;
        case TOK_LINK_END:   link = 0; break;
        case TOK_BOLD_ON:    bold = 1; break;
        case TOK_BOLD_OFF:   bold = 0; break;
        case TOK_PRE_ON:     gap(6); pre = 1; break;
        case TOK_PRE_OFF:    newline(); pre = 0; break;
        case TOK_IMG: {
            int len;
            const char *s;
            int w;
            if (no_images || !k->len) break;
            len = snprintf(tmp, sizeof tmp, T("[Immagine: %.*s]"), (int)(k->len > 500 ? 500 : k->len), pool + k->off);
            s = gen_str(tmp, len);
            w = text_w(F_NOTE * 2, s, len) + 8;
            if (w > L.right - L.left) w = L.right - L.left;
            place_box(RK_IMG, F_NOTE * 2, s, w, font_h[F_NOTE] + 4, link);
            break;
        }
        case TOK_TABLE: case TOK_TABLE_END: gap(6); break;
        case TOK_TR: case TOK_TD: newline(); break;
        case TOK_FORM:     gap(6); break;
        case TOK_FORM_END: newline(); break;
        case TOK_INPUT: {
            const char *name = pool + k->off, *val = name + strlen(name) + 1;
            const char *lab = ((uint32_t)(val + strlen(val) + 1 - name) <= k->len) ? val + strlen(val) + 1 : "";
            int h = font_h[F_BODY] + 8, avail = L.right - L.left;
            run_t *r = NULL;
            switch (k->aux) {
            case SPI_HIDDEN: break;
            case SPI_SUBMIT: case SPI_BUTTON: {
                const char *s = *lab ? lab : *val ? val : k->aux == SPI_SUBMIT ? "Invia" : "Pulsante";
                int w = text_w(F_BODY * 2, s, (int)strlen(s)) + 24;
                if (w < 64) w = 64;
                r = place_box(RK_BUTTON, F_BODY * 2, s, w > avail ? avail : w, h, 0);
                break;
            }
            case SPI_CHECKBOX: case SPI_RADIO:
                r = place_box(RK_CHECK, F_BODY * 2, "", 16, 16, 0);
                break;
            case SPI_SELECT: {
                int w;
                SelectObject(L.dc, fonts[F_BODY][0]);
                w = forms_select_width(L.dc, val);
                r = place_box(RK_FIELD, F_BODY * 2, "", w > avail ? avail : w, h, 0);
                break;
            }
            case SPI_TEXTAREA:
                r = place_box(RK_FIELD, F_BODY * 2, "", avail < 400 ? avail : 400, font_h[F_BODY] * 5 + 8, 0);
                break;
            default:
                r = place_box(RK_FIELD, F_BODY * 2, k->aux == SPI_PASSWORD ? "" : gen_str(val, (int)strlen(val)),
                              avail < 260 ? avail : 260, h, 0);
                break;
            }
            form_at(i, r);
            break;
        }
        case TOK_COLLAPSED: {
            int len = snprintf(tmp, sizeof tmp, k->aux == 1 ? T("[ 1 blocco ripetuto (menu, intestazioni) nascosto ]") :
                               T("[ %u blocchi ripetuti (menu, intestazioni) nascosti ]"), k->aux);
            newline();
            place_text(gen_str(tmp, len), len, F_NOTE * 2, 0, RK_NOTE, 0);
            newline();
            break;
        }
        }
    }
    if (runs_truncated) {
        newline();
        place_text(T("[Pagina troppo lunga: visualizzazione troncata]"), 47, F_NOTE * 2, 0, RK_NOTE, 0);
    }
    newline();
    doc_h = L.y + MARGIN;
    if (g_app.show_qr && doc_h < qr_px + 80) doc_h = qr_px + 80;
    if (g_app.page_img.bits && !no_images && doc_h < g_app.page_img.h + 2 * MARGIN) doc_h = g_app.page_img.h + 2 * MARGIN;
}

/* ================================================================== */
/* "Moderno" layout: CSS colours and fonts, real tables, pictures      */
/* ================================================================== */
/* font cache: family x pixel size x bold x italic x underline x strike */
static const char *const fam_face[3] = { "Times New Roman", "Arial", "Courier New" };
static const int base_px[5] = { 12, 14, 16, 18, 21 };          /* Dimensione testo */

static void fc_free(void)
{
    int i;
    for (i = 0; i < nfc; i++) if (fc[i].f) DeleteObject(fc[i].f);
    nfc = 0;
}

static int font_get(HDC dc, int fam, int px, int bold, int it, int under, int strike)
{
    int i;
    TEXTMETRICA tm;
    HGDIOBJ old;
    fcache_t *f;
    if (px < 9) px = 9;
    if (px > 48) px = 48;
    for (i = 0; i < nfc; i++)
        if (fc[i].px == px && fc[i].fam == fam && fc[i].bold == bold && fc[i].it == it &&
            fc[i].under == under && fc[i].strike == strike) return i;
    if (nfc >= FC_MAX) return 0;                    /* cache full: body font (GDI heap is small on 9x) */
    f = &fc[nfc];
    f->f = CreateFontA(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, (DWORD)it, (DWORD)under, (DWORD)strike,
                       ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                       fam == 2 ? (FIXED_PITCH | FF_MODERN) : fam == 1 ? (VARIABLE_PITCH | FF_SWISS) : (VARIABLE_PITCH | FF_ROMAN),
                       fam_face[fam]);
    if (!f->f) return 0;
    old = SelectObject(dc, f->f);
    GetTextMetricsA(dc, &tm);
    SelectObject(dc, old);
    f->px = (int16_t)px; f->fam = (uint8_t)fam; f->bold = (uint8_t)bold; f->it = (uint8_t)it;
    f->under = (uint8_t)under; f->strike = (uint8_t)strike;
    f->h = tm.tmHeight + tm.tmExternalLeading + 1;
    f->avgw = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 7;
    return nfc++;
}

/* computed style while walking the tokens */
typedef struct {
    uint32_t fg, bg;          /* SP_COLOR_SET|rgb or 0 */
    uint8_t  set, clr;        /* SPS_* on / forced off */
    int8_t   size;            /* steps of SMALL/BIG */
    uint8_t  fam;             /* 0 default, 1 serif, 2 sans, 3 mono */
    uint8_t  align;
    uint8_t  fg_depth;        /* style depth that set fg (links keep their colour from outside) */
} mstyle;

typedef struct {
    mstyle   cur, stk[34];
    int      depth, bold_n, heading, link, link_depth, pre, list_depth;
    uint32_t ctx_bg;          /* background behind the current box (for the contrast check) */
} mstate;

static mstate M;
static uint32_t pg_bg, pg_fg, pg_link;
static uint32_t *tmatch;       /* TOK_TABLE index -> its TOK_TABLE_END */
static uint32_t  cap_tmatch;
static uint32_t  ntok_all;
static const sp_token *TK;
static const char *POOL;

static void ms_apply(const sp_token *k)
{
    int slot = k->aux;
    if (k->type == TOK_STYLE) {
        mstyle *c = &M.cur;
        uint8_t fl = k->flags;
        uint32_t len = k->len;
        if (slot > 33) slot = 33;
        M.stk[slot] = M.cur;
        M.depth = slot + 1;
        if (fl & (SPS_MONO | SPS_SANS)) c->fam = (fl & SPS_MONO) ? 3 : 2;
        else if (len & SPS2_SERIF) c->fam = 1;
        if (fl & SPS_SMALL) c->size--;
        if (fl & SPS_BIG) c->size++;
        if (c->size < -3) c->size = -3;
        if (c->size > 4) c->size = 4;
        c->set |= fl & (SPS_BOLD | SPS_ITALIC | SPS_UNDER | SPS_STRIKE);
        if (len & SPS2_NOBOLD)   { c->set &= (uint8_t)~SPS_BOLD;   c->clr |= SPS_BOLD; }
        if (len & SPS2_NOITALIC) { c->set &= (uint8_t)~SPS_ITALIC; c->clr |= SPS_ITALIC; }
        if (len & SPS2_NOUNDER)  { c->set &= (uint8_t)~SPS_UNDER;  c->clr |= SPS_UNDER; }
        if (fl & SPS_BOLD) c->clr &= (uint8_t)~SPS_BOLD;
        if (fl & SPS_ITALIC) c->clr &= (uint8_t)~SPS_ITALIC;
        if (fl & SPS_UNDER) c->clr &= (uint8_t)~SPS_UNDER;
        if (g_app.opt_reader) { c->fam = 0; return; }       /* only bold / italic / size survive */
        if (k->off & SP_COLOR_SET) { c->fg = k->off & 0x01FFFFFFu; c->fg_depth = (uint8_t)(slot + 1); }
        if (len & SP_COLOR_SET) c->bg = len & 0x01FFFFFFu;
        if (SPS_ALIGN(k->off)) c->align = (uint8_t)SPS_ALIGN(k->off);
    } else if (k->type == TOK_STYLE_END) {
        if (slot < M.depth) { M.cur = M.stk[slot]; M.depth = slot; }   /* stale pops are ignored */
    }
}

static int font_px(void)
{
    static const int hmul[7] = { 100, 200, 150, 125, 110, 100, 90 };
    int px = base_px[g_app.text_size < 0 || g_app.text_size > 4 ? 2 : g_app.text_size];
    int s = M.cur.size;
    if (M.heading) px = px * hmul[M.heading > 6 ? 6 : M.heading] / 100;
    while (s < 0) { px = px * 85 / 100; s++; }
    while (s > 0) { px = px * 6 / 5; s--; }
    return px;
}

static int cur_font(void)
{
    int fam = (M.pre || M.cur.fam == 3) ? 2 : M.cur.fam == 2 ? 1 : 0;
    int bold = M.heading || M.bold_n > 0 || (M.cur.set & SPS_BOLD);
    int it = (M.cur.set & SPS_ITALIC) != 0;
    int under = (M.cur.set & SPS_UNDER) || (M.link && !(M.cur.clr & SPS_UNDER));
    if (M.heading && M.heading <= 2 && M.cur.fam == 0) fam = 0;       /* Wikipedia-like serif titles */
    return font_get(L.dc, fam, font_px(), bold, it, under, (M.cur.set & SPS_STRIKE) != 0);
}

static int luma(uint32_t c) { return (int)((((c >> 16) & 255) * 299 + ((c >> 8) & 255) * 587 + (c & 255) * 114) / 1000); }

/* final text colour: CSS colour unless it would be unreadable on what is behind it */
static uint32_t text_color(void)
{
    uint32_t behind = M.cur.bg ? M.cur.bg : M.ctx_bg;
    uint32_t c, light = luma(behind) > 128;
    if (M.link) c = (M.cur.fg && M.cur.fg_depth > M.link_depth) ? M.cur.fg : (pg_link ? pg_link : (SP_COLOR_SET | 0x0645AD));
    else c = M.cur.fg ? M.cur.fg : (pg_fg ? pg_fg : SP_COLOR_SET);
    if (abs(luma(c) - luma(behind)) < 70) {
        if (M.link) c = light ? (SP_COLOR_SET | 0x0000CC) : (SP_COLOR_SET | 0x99CCFF);
        else c = light ? SP_COLOR_SET : (SP_COLOR_SET | 0xFFFFFF);
        if (abs(luma(c) - luma(behind)) < 70) c = light ? SP_COLOR_SET : (SP_COLOR_SET | 0xFFFFFF);
    }
    return c;
}

/* text placement shared by both engines; fh/font from the active engine */
static void m_text(const char *s, int n)
{
    int f = cur_font(), first = nruns, i;
    uint32_t col = text_color(), bg = M.cur.bg;
    place_text(s, n, f, M.link, RK_TEXT, M.pre);
    for (i = first; i < nruns; i++) { runs[i].fg = col; runs[i].bg = bg; }
}

static void m_note(const char *s, int n)
{
    int f = font_get(L.dc, 1, base_px[g_app.text_size] * 85 / 100, 0, 1, 0, 0), first = nruns, i;
    newline();
    place_text(s, n, f, 0, RK_NOTE, 0);
    for (i = first; i < nruns; i++) runs[i].fg = SP_COLOR_SET | 0x808080;
    newline();
}

/* ---- pictures ---- */
static void pic_box_size(int idx, const sp_token *k, int avail, int *w, int *h)
{
    int aw, ah;
    sp_img_size(POOL, k, &aw, &ah);
    if (idx >= 0 && g_app.pimg[idx].state == PIMG_OK) { aw = g_app.pimg[idx].img.w; ah = g_app.pimg[idx].img.h; }
    if (aw > 0 && ah > 0) {
        if (aw > avail) { ah = (int)((long)ah * avail / aw); aw = avail; }
        if (ah < 1) ah = 1;
        *w = aw; *h = ah;
        return;
    }
    *w = aw > 0 ? (aw > avail ? avail : aw) : 0;
    *h = ah > 0 ? ah : 0;
}

static void m_picture(const sp_token *k)
{
    int idx = -1, w, h, avail = L.right - L.left, pf = 0;
    char tmp[300];
    const char *alt;
    run_t *r;
    if (avail < 16) avail = 16;
    if (k->aux && !g_app.opt_testo) idx = app_page_image(k->aux);
    pic_box_size(idx, k, avail, &w, &h);
    if (idx >= 0 && g_app.pimg[idx].state == PIMG_OK) {
        alt = "";
    } else {                                      /* placeholder: "[Immagine: alt]" */
        int n = snprintf(tmp, sizeof tmp, k->len ? "[%.*s]" : "[Immagine]", (int)(k->len > 200 ? 200 : k->len), POOL + k->off);
        int f = font_get(L.dc, 1, base_px[g_app.text_size] * 85 / 100, 0, 0, 0, 0);
        int tw = text_w(f, tmp, n) + 10, th = fc[f].h + 6;
        alt = gen_str(tmp, n);
        pf = f;
        if (w < tw && (!w || w < 24)) w = tw;
        if (w > avail) w = avail;
        if (h < th) h = th;
        if (h > 400) h = 400;
        if (!k->len && idx >= 0 && g_app.opt_images && g_app.pimg[idx].state != PIMG_FAIL && (!w || w < 24)) { w = 24; h = 24; }
        if (!k->len && idx < 0) return;                 /* no picture, no text: nothing to show */
    }
    if (L.x + w > L.right && L.x > L.left) wrap_line();
    r = add_run(RK_PIC, 0, alt, idx < 0 ? 0 : idx, w, h, M.link);
    if (r) { r->len = (uint16_t)(idx < 0 ? 0xFFFF : idx); r->font = (uint8_t)pf; r->fg = M.link ? (SP_COLOR_SET | 0x0000CC) : 0; }
    L.x += 3;
}

/* ---- tables ---- */
typedef struct {
    uint32_t t0, t1;            /* content tokens [t0, t1) */
    uint16_t row, col, span;
    uint8_t  flags;
    uint32_t bg, width;
    int      min, max, x, w, h, r0, r1, box;
} tcell;

typedef struct {
    uint32_t tok, end, caption0, caption1;
    tcell   *c;
    int      nc, nrows, ncols;
    int      colmin[32], colmax[32], colw[32];
    uint32_t rowbg[256];
    int      border, pad, spacing, rules, align;
    uint32_t bg, width;
} ttable;

static void layout_tokens(uint32_t i0, uint32_t i1);
static void measure_tokens(uint32_t i0, uint32_t i1, int *mn, int *mx);

/* rows and cells of the table at token ti (nested tables skipped) */
static int table_scan(uint32_t ti, ttable *T)
{
    uint32_t i, end = tmatch[ti];
    int row = -1, col = 0, cap = 0;
    tcell *cur = NULL;
    memset(T, 0, sizeof *T);
    T->tok = ti; T->end = end;
    T->border = TK[ti].aux & 15; T->pad = (TK[ti].aux >> 4) & 31; T->spacing = (TK[ti].aux >> 9) & 31;
    T->rules = (TK[ti].flags & SPT_RULES) != 0; T->align = TK[ti].flags & SPT_ALIGN_MASK;
    T->bg = TK[ti].off; T->width = TK[ti].len;
    T->caption0 = ti + 1; T->caption1 = ti + 1;
    for (i = ti + 1; i < end; i++) {
        const sp_token *k = &TK[i];
        if (k->type == TOK_TABLE) { i = tmatch[i]; continue; }
        if (k->type == TOK_TR) {
            if (cur) { cur->t1 = i; cur = NULL; }
            if (row < 0) T->caption1 = i;
            if (row < 255) row++;
            col = 0;
            T->rowbg[row] = k->off;
            continue;
        }
        if (k->type == TOK_TD) {
            if (cur) cur->t1 = i;
            if (row < 0) { T->caption1 = i; row = 0; }
            if (T->nc >= cap) {
                tcell *nc;
                cap = cap ? cap * 2 : 16;
                if (cap > 4096) { cap = 4096; if (T->nc >= cap) break; }
                nc = (tcell *)realloc(T->c, (size_t)cap * sizeof(tcell));
                if (!nc) break;
                T->c = nc;
            }
            cur = &T->c[T->nc++];
            memset(cur, 0, sizeof *cur);
            cur->t0 = i + 1; cur->t1 = end;
            cur->row = (uint16_t)row; cur->col = (uint16_t)(col > 31 ? 31 : col);
            cur->span = (uint16_t)(k->aux < 1 ? 1 : k->aux);
            if (cur->col + cur->span > 32) cur->span = (uint16_t)(32 - cur->col);
            cur->flags = k->flags; cur->bg = k->off ? k->off : T->rowbg[row]; cur->width = k->len;
            col += cur->span;
            if (col > T->ncols) T->ncols = col > 32 ? 32 : col;
        }
    }
    if (cur) cur->t1 = end;
    T->nrows = row + 1;
    return T->nc > 0;
}

static int cell_frame(const ttable *T) { return T->pad + (T->rules ? 1 : 0); }

static void table_columns(ttable *T)
{
    int i, j;
    for (j = 0; j < T->ncols; j++) { T->colmin[j] = 0; T->colmax[j] = 0; }
    for (i = 0; i < T->nc; i++) {                       /* single-column cells first */
        tcell *c = &T->c[i];
        int fr = 2 * cell_frame(T);
        if (c->span != 1) continue;
        if (c->width && !(c->width & SP_WIDTH_PCT) && (int)c->width > c->max - fr) c->max = (int)c->width + fr;
        if (c->min + fr > T->colmin[c->col]) T->colmin[c->col] = c->min + fr;
        if (c->max + fr > T->colmax[c->col]) T->colmax[c->col] = c->max + fr;
    }
    for (i = 0; i < T->nc; i++) {                       /* spanning cells spread what is missing */
        tcell *c = &T->c[i];
        int fr = 2 * cell_frame(T), smin = 0, smax = 0, k;
        if (c->span == 1) continue;
        for (k = 0; k < c->span; k++) { smin += T->colmin[c->col + k]; smax += T->colmax[c->col + k]; }
        smin += (c->span - 1) * T->spacing; smax += (c->span - 1) * T->spacing;
        if (c->min + fr > smin) for (k = 0; k < c->span; k++) T->colmin[c->col + k] += (c->min + fr - smin) / c->span + 1;
        if (c->max + fr > smax) for (k = 0; k < c->span; k++) T->colmax[c->col + k] += (c->max + fr - smax) / c->span + 1;
    }
    for (j = 0; j < T->ncols; j++) if (T->colmax[j] < T->colmin[j]) T->colmax[j] = T->colmin[j];
}

static int table_extra(const ttable *T) { return (T->ncols + 1) * T->spacing + 2 * T->border; }

/* min / max width of a whole table (for the cell that contains it) */
static void measure_table(uint32_t ti, int *mn, int *mx)
{
    ttable T;
    mstate save = M;
    int i, j, smin = 0, smax = 0;
    uint32_t k, prev = ti + 1;
    *mn = *mx = 0;
    if (!table_scan(ti, &T)) { free(T.c); return; }
    for (i = 0; i < T.nc; i++) {
        for (k = prev; k < T.c[i].t0; k++) if (TK[k].type == TOK_STYLE || TK[k].type == TOK_STYLE_END) ms_apply(&TK[k]);
        measure_tokens(T.c[i].t0, T.c[i].t1, &T.c[i].min, &T.c[i].max);
        prev = T.c[i].t1;
    }
    M = save;
    table_columns(&T);
    for (j = 0; j < T.ncols; j++) { smin += T.colmin[j]; smax += T.colmax[j]; }
    *mn = smin + table_extra(&T);
    *mx = smax + table_extra(&T);
    if (T.width && !(T.width & SP_WIDTH_PCT) && (int)T.width > *mx) *mx = (int)T.width;
    free(T.c);
}

/* width of content: longest unbreakable piece / one-line width */
static void measure_tokens(uint32_t i0, uint32_t i1, int *mn, int *mx)
{
    uint32_t i;
    int line = 0, indent = 0;
    *mn = *mx = 0;
#define MBREAK() do { if (line + indent > *mx) *mx = line + indent; line = 0; } while (0)
    for (i = i0; i < i1 && i < ntok_all; i++) {
        const sp_token *k = &TK[i];
        switch (k->type) {
        case TOK_STYLE: case TOK_STYLE_END: ms_apply(k); break;
        case TOK_BOLD_ON: M.bold_n++; break;
        case TOK_BOLD_OFF: if (M.bold_n) M.bold_n--; break;
        case TOK_LINK_START: M.link = k->aux; break;
        case TOK_LINK_END: M.link = 0; break;
        case TOK_HEADING: MBREAK(); M.heading = k->aux; break;
        case TOK_BLOCK_END: MBREAK(); M.heading = 0; break;
        case TOK_PRE_ON: MBREAK(); M.pre = 1; break;
        case TOK_PRE_OFF: MBREAK(); M.pre = 0; break;
        case TOK_LIST_ITEM: MBREAK(); indent = (k->aux > 6 ? 6 : k->aux) * 24; break;
        case TOK_LIST_END: MBREAK(); indent = (k->aux > 6 ? 6 : k->aux) * 24; break;
        case TOK_PARA: case TOK_BR: case TOK_HR: case TOK_FORM: case TOK_FORM_END: case TOK_COLLAPSED: MBREAK(); break;
        case TOK_TEXT: {
            int f = cur_font(), w, word = 0, best = 0;
            uint32_t j;
            const char *s = POOL + k->off;
            if (M.pre) {                                     /* lines of preformatted text */
                uint32_t a = 0;
                for (j = 0; j <= k->len; j++)
                    if (j == k->len || s[j] == '\n') {
                        int lw = j > a ? text_w(f, s + a, (int)(j - a)) : 0;
                        line += lw;
                        if (line + indent > *mn) *mn = line + indent;
                        if (j < k->len) MBREAK();
                        a = j + 1;
                    }
                break;
            }
            w = text_w(f, s, (int)(k->len > 2000 ? 2000 : k->len));
            line += w;
            for (j = 0; j < k->len; j++) {
                if (s[j] == ' ') { if (word > best) best = word; word = 0; } else word++;
            }
            if (word > best) best = word;
            w = best * fc[f].avgw * 11 / 10 + indent;
            if (w > *mn) *mn = w;
            break;
        }
        case TOK_IMG: {
            int idx = (k->aux && !g_app.opt_testo) ? app_page_image(k->aux) : -1, w, h;
            pic_box_size(idx, k, 4000, &w, &h);
            if (!w) w = k->len ? 80 : 24;
            if (w > 600) w = 600;                       /* pictures shrink with the column */
            if (w > *mn) *mn = w > 200 ? 200 : w;
            line += w + 3;
            break;
        }
        case TOK_INPUT: {
            int w = k->aux == SPI_HIDDEN ? 0 : (k->aux == SPI_CHECKBOX || k->aux == SPI_RADIO) ? 22 : 140;
            line += w;
            if (w > *mn) *mn = w;
            break;
        }
        case TOK_TABLE: {
            int a, b;
            MBREAK();
            measure_table(i, &a, &b);
            if (a + indent > *mn) *mn = a + indent;
            if (b + indent > *mx) *mx = b + indent;
            i = tmatch[i];
            break;
        }
        default: break;
        }
    }
    MBREAK();
#undef MBREAK
    if (*mn > *mx) *mx = *mn;
}

static void layout_table(uint32_t ti)
{
    ttable T;
    mstate save = M;
    int i, j, avail, want, smin = 0, smax = 0, tw, x0, y0, row, nrow_cells;
    int table_box = -1;
    uint32_t k, prev;
    int save_left = L.left, save_right = L.right, save_base = L.base, save_align = L.align;
    uint32_t save_ctx = M.ctx_bg;

    newline();
    if (!table_scan(ti, &T)) { free(T.c); return; }
    if (T.caption1 > T.caption0) {                          /* <caption> / stray text above the grid */
        layout_tokens(T.caption0, T.caption1);
        newline();
    }
    /* measure */
    prev = T.caption1;
    for (i = 0; i < T.nc; i++) {
        for (k = prev; k < T.c[i].t0; k++) if (TK[k].type == TOK_STYLE || TK[k].type == TOK_STYLE_END) ms_apply(&TK[k]);
        measure_tokens(T.c[i].t0, T.c[i].t1, &T.c[i].min, &T.c[i].max);
        prev = T.c[i].t1;
    }
    M = save;
    table_columns(&T);
    for (j = 0; j < T.ncols; j++) { smin += T.colmin[j]; smax += T.colmax[j]; }
    avail = L.right - L.left - table_extra(&T);
    if (avail < 20) avail = 20;
    want = 0;
    if (T.width & SP_WIDTH_PCT) want = avail * (int)(T.width & 0xFFFF) / 100;
    else if (T.width) want = (int)T.width - table_extra(&T);
    if (want > avail) want = avail;
    /* column widths: max if it fits, min if nothing fits, else in between */
    if (smax <= avail && (!want || want <= smax)) for (j = 0; j < T.ncols; j++) T.colw[j] = T.colmax[j];
    else if (smax <= avail || (want && smax <= want)) {
        int extra = (want ? want : smax) - smax;
        for (j = 0; j < T.ncols; j++) T.colw[j] = T.colmax[j] + (smax ? (int)((long)extra * T.colmax[j] / smax) : extra / T.ncols);
    } else if (smin >= avail) for (j = 0; j < T.ncols; j++) T.colw[j] = T.colmin[j];
    else {
        int room = avail - smin, d = smax - smin;
        for (j = 0; j < T.ncols; j++) T.colw[j] = T.colmin[j] + (d ? (int)((long)room * (T.colmax[j] - T.colmin[j]) / d) : 0);
    }
    tw = table_extra(&T);
    for (j = 0; j < T.ncols; j++) tw += T.colw[j];
    x0 = L.left;
    if (T.align == 2 && tw < L.right - L.left) x0 += (L.right - L.left - tw) / 2;
    else if (T.align == 3 && tw < L.right - L.left) x0 = L.right - tw;
    y0 = L.y;

    if (T.bg || T.border) {                                  /* the table frame */
        run_t *r;
        L.x = x0;
        r = add_run(RK_BOX, 0, "", 0, tw, 1, 0);
        if (r) { r->bg = T.bg; r->flags = T.border ? RF_BORDER : 0; table_box = nruns - 1; }
        L.line_h = 0;
    }
    if (T.bg) M.ctx_bg = T.bg;

    /* rows */
    L.y = y0 + T.border + T.spacing;
    prev = T.caption1;
    i = 0;
    for (row = 0; row < T.nrows && i <= T.nc; row++) {
        int row_y = L.y, row_h = 0, first = i;
        nrow_cells = 0;
        for (; i < T.nc && T.c[i].row == row; i++) {
            tcell *c = &T.c[i];
            int cx = x0 + T.border + T.spacing, fr = cell_frame(&T), boxi = -1;
            run_t *r;
            for (j = 0; j < c->col; j++) cx += T.colw[j] + T.spacing;
            c->w = 0;
            for (j = 0; j < c->span; j++) c->w += T.colw[c->col + j];
            c->w += (c->span - 1) * T.spacing;
            c->x = cx;
            for (k = prev; k < c->t0; k++) if (TK[k].type == TOK_STYLE || TK[k].type == TOK_STYLE_END) ms_apply(&TK[k]);
            /* cell box first: painted under the text */
            L.x = cx; L.y = row_y;
            if (c->bg || T.rules) {
                r = add_run(RK_BOX, 0, "", 0, c->w, 1, 0);
                if (r) { r->bg = c->bg; r->flags = T.rules ? RF_BORDER : 0; boxi = nruns - 1; }
            }
            c->r0 = nruns;
            L.left = L.base = cx + fr; L.right = cx + c->w - fr;
            if (L.right < L.left + 4) L.right = L.left + 4;
            L.x = L.left; L.y = row_y + fr; L.line_h = 0; L.last_gap = 1; L.line_first = nruns;
            L.align = SPC_ALIGN(c->flags);
            L.brk = nrow_cells ? 4 : 2;
            M.ctx_bg = c->bg ? c->bg : (T.bg ? T.bg : save_ctx);
            layout_tokens(c->t0, c->t1);
            newline();
            c->h = L.y - row_y + fr;
            c->r1 = nruns;
            c->box = boxi;
            if (c->h > row_h) row_h = c->h;
            prev = c->t1;
            nrow_cells++;
            M.heading = 0; M.link = 0; M.pre = 0;
        }
        if (!nrow_cells) { if (i >= T.nc) break; continue; }
        for (j = first; j < i; j++) {                          /* box heights + vertical alignment */
            tcell *c = &T.c[j];
            int dy = 0, va = SPC_VALIGN(c->flags), r;
            if (va == 0 || va == 2) dy = (row_h - c->h) / 2;
            else if (va == 3) dy = row_h - c->h;
            if (c->box >= 0) runs[c->box].h = (uint16_t)(row_h > 65535 ? 65535 : row_h);
            if (dy) for (r = c->r0; r < c->r1; r++) runs[r].y += dy;
        }
        L.y = row_y + row_h + T.spacing;
    }
    L.y += T.border;
    if (table_box >= 0) runs[table_box].h = (uint16_t)(L.y - y0 > 65535 ? 65535 : L.y - y0);
    L.left = save_left; L.right = save_right; L.base = save_base; L.align = save_align;
    L.x = L.left; L.line_h = 0; L.line_first = nruns; L.last_gap = 0; L.brk = 2;
    if (L.y - y0 > max_run_h) max_run_h = L.y - y0;
    M = save;
    M.ctx_bg = save_ctx;
    free(T.c);
}

/* Modalita' lettura: a list that is mostly links (a menu) starting at
 * TOK_LIST_ITEM i: index of its TOK_LIST_END, 0 if it is real content */
static uint32_t menu_list_end(uint32_t i)
{
    uint32_t j;
    int d = TK[i].aux, items = 0, link = 0;
    long in_link = 0, total = 0;
    for (j = i; j < ntok_all && j < i + 4000; j++) {
        const sp_token *k = &TK[j];
        if (k->type == TOK_LIST_END && (int)k->aux < d) break;
        if (k->type == TOK_LIST_ITEM && (int)k->aux == d) items++;
        else if (k->type == TOK_LINK_START) link = 1;
        else if (k->type == TOK_LINK_END) link = 0;
        else if (k->type == TOK_TEXT) { total += k->len; if (link) in_link += k->len; }
        else if (k->type == TOK_TABLE || k->type == TOK_HEADING || k->type == TOK_INPUT) return 0;
    }
    if (j >= ntok_all || j >= i + 4000) return 0;
    if (items >= 3 && total && in_link * 10 >= total * 8) return j;
    return 0;
}

static void layout_tokens(uint32_t i0, uint32_t i1)
{
    uint32_t i;
    char tmp[300];
    int gp = base_px[g_app.text_size] * 2 / 3;
    for (i = i0; i < i1 && i < ntok_all && !runs_truncated; i++) {
        const sp_token *k = &TK[i];
        switch (k->type) {
        case TOK_STYLE: case TOK_STYLE_END:
            ms_apply(k);
            if (L.x == L.left) L.align = M.cur.align;
            break;
        case TOK_TEXT:
            if (L.x == L.left && !L.line_h) L.align = M.cur.align;
            m_text(POOL + k->off, (int)k->len);
            break;
        case TOK_HEADING: {
            static const int before[7] = { 0, 18, 16, 12, 10, 8, 8 };
            gap(before[k->aux > 6 ? 6 : k->aux] * base_px[g_app.text_size] / 16);
            M.heading = k->aux;
            L.align = M.cur.align;
            break;
        }
        case TOK_BLOCK_END:
            if (M.heading) {
                int h = M.heading;
                newline();
                if (h <= 2) {                                   /* rule under h1/h2, as on Wikipedia */
                    run_t *r;
                    L.y += 2;
                    r = add_run(RK_RULE, 0, "", 0, L.right - L.left, 1, 0);
                    if (r) r->fg = SP_COLOR_SET | 0xA2A9B1;
                    L.line_h = 1;
                    newline();
                }
                L.y += 4; L.last_gap = 1;
            } else newline();
            M.heading = 0;
            break;
        case TOK_PARA:
            if (k->aux) gap(gp); else newline();
            L.align = M.cur.align;
            break;
        case TOK_BR:
            if (L.x == L.left && !L.line_h) L.y += fc[cur_font()].h;
            newline();
            break;
        case TOK_HR:
            gap(4); add_run(RK_HR, 0, "", 0, L.right - L.left, 8, 0); newline(); L.last_gap = 1;
            break;
        case TOK_LIST_ITEM: {
            int d = k->aux > 6 ? 6 : (k->aux < 1 ? 1 : k->aux), f;
            run_t *r;
            if (g_app.opt_reader && k->aux > M.list_depth) {   /* a new (sub)list starts */
                uint32_t e = menu_list_end(i);           /* lettura: skip menus (lists of links) */
                if (e) { i = e; M.list_depth = TK[e].aux; break; }
            }
            M.list_depth = k->aux;
            newline();
            L.left = L.base + d * 24; L.x = L.left - 14;
            f = cur_font();
            r = add_run(RK_TEXT, f, d & 1 ? "\x95" : "-", 1, 14, fc[f].h, 0);
            if (r) r->fg = text_color();
            L.align = 0;
            break;
        }
        case TOK_LIST_END:
            M.list_depth = k->aux;
            newline();
            L.left = L.base + (k->aux > 6 ? 6 : k->aux) * 24; L.x = L.left;
            if (!k->aux) gap(gp / 2);
            break;
        case TOK_LINK_START: M.link = k->aux; M.link_depth = M.depth; break;
        case TOK_LINK_END:   M.link = 0; break;
        case TOK_BOLD_ON:    M.bold_n++; break;
        case TOK_BOLD_OFF:   if (M.bold_n) M.bold_n--; break;
        case TOK_PRE_ON:     gap(6); M.pre = 1; break;
        case TOK_PRE_OFF:    newline(); M.pre = 0; break;
        case TOK_IMG:        m_picture(k); break;
        case TOK_FORM:       gap(6); break;
        case TOK_FORM_END:   newline(); break;
        case TOK_TABLE:
            if (g_app.opt_reader) { newline(); break; }   /* lettura: cells one after the other */
            layout_table(i);
            i = tmatch[i];                       /* continue after TOK_TABLE_END */
            break;
        case TOK_TR: case TOK_TABLE_END:
            newline();
            break;
        case TOK_TD:
            if (L.x > L.left) { m_text(" ", 1); }
            break;
        case TOK_INPUT: {
            const char *name = POOL + k->off, *val = name + strlen(name) + 1;
            const char *lab = ((uint32_t)(val + strlen(val) + 1 - name) <= k->len) ? val + strlen(val) + 1 : "";
            int h = font_h[F_BODY] + 8, avail = L.right - L.left;
            run_t *r = NULL;
            switch (k->aux) {
            case SPI_HIDDEN: break;
            case SPI_SUBMIT: case SPI_BUTTON: {
                const char *s = *lab ? lab : *val ? val : k->aux == SPI_SUBMIT ? "Invia" : "Pulsante";
                int w = text_w(F_BODY * 2 + 0x80, s, (int)strlen(s)) + 24;
                if (w < 64) w = 64;
                r = place_box(RK_BUTTON, F_BODY * 2 + 0x80, s, w > avail ? avail : w, h, 0);
                break;
            }
            case SPI_CHECKBOX: case SPI_RADIO:
                r = place_box(RK_CHECK, F_BODY * 2 + 0x80, "", 16, 16, 0);
                break;
            case SPI_SELECT: {
                int w;
                SelectObject(L.dc, fonts[F_BODY][0]);
                w = forms_select_width(L.dc, val);
                r = place_box(RK_FIELD, F_BODY * 2 + 0x80, "", w > avail ? avail : w, h, 0);
                break;
            }
            case SPI_TEXTAREA:
                r = place_box(RK_FIELD, F_BODY * 2 + 0x80, "", avail < 400 ? avail : 400, font_h[F_BODY] * 5 + 8, 0);
                break;
            default:
                r = place_box(RK_FIELD, F_BODY * 2 + 0x80, "", avail < 260 ? avail : 260, h, 0);
                break;
            }
            form_at(i, r);
            break;
        }
        case TOK_COLLAPSED: {
            int len = snprintf(tmp, sizeof tmp, k->aux == 1 ? T("[ 1 blocco ripetuto (menu, intestazioni) nascosto ]") :
                               T("[ %u blocchi ripetuti (menu, intestazioni) nascosti ]"), k->aux);
            m_note(gen_str(tmp, len), len);
            break;
        }
        default: break;
        }
    }
}

static void layout_modern(HDC dc)
{
    uint32_t n, i, st[64];
    int sp = 0, qr_px = 0;
    TK = sp_tokens(g_app.parser, &n);
    POOL = sp_pool(g_app.parser);
    ntok_all = n;
    {                                   /* fonts of another text size are not needed any more */
        static int last_size = -1;
        if (nfc > 32 || last_size != g_app.text_size) { fc_free(); last_size = g_app.text_size; }
    }
    /* TOK_TABLE -> matching TOK_TABLE_END (end of tokens if the page is cut) */
    if (n > cap_tmatch) {
        uint32_t *nm = (uint32_t *)realloc(tmatch, (size_t)n * sizeof(uint32_t));
        if (!nm) { modern = 0; return; }
        tmatch = nm; cap_tmatch = n;
    }
    for (i = 0; i < n; i++) {
        if (TK[i].type == TOK_TABLE) { if (sp < 64) st[sp] = i; sp++; tmatch[i] = n; }
        else if (TK[i].type == TOK_TABLE_END && sp > 0) { sp--; if (sp < 64) tmatch[st[sp]] = i; }
    }
    sp_page_colors(g_app.parser, &pg_bg, &pg_fg, &pg_link);
    if (!pg_bg || g_app.opt_reader) pg_bg = SP_COLOR_SET | 0xFFFFFF;
    if (g_app.opt_reader) { pg_fg = SP_COLOR_SET | 0x202020; pg_link = SP_COLOR_SET | 0x0645AD; }
    memset(&M, 0, sizeof M);
    M.ctx_bg = pg_bg;

    nruns = 0; ngen = 0; runs_truncated = 0; max_run_h = 0;
    nfpl = 0;
    memset(&L, 0, sizeof L);
    L.dc = dc;
    L.left = L.x = L.base = MARGIN; L.y = MARGIN;
    L.right = view_w - MARGIN - GetSystemMetrics(SM_CXVSCROLL) / 4;
    if (g_app.show_qr) {
        qr_px = qr_pixel_size(&g_app.page_qr, QR_MODULE);
        L.right -= qr_px + MARGIN;
    }
    if (L.right < L.left + 80) L.right = L.left + 80;
    if (g_app.opt_reader) {                       /* one centred column, about 70 characters */
        int col = base_px[g_app.text_size] * 40;
        if (L.right - L.left > col) { L.left = L.x = L.base = L.left + (L.right - L.left - col) / 2; L.right = L.left + col; }
        L.y += 8;
    }
    if (g_app.page_img.bits && !g_app.opt_testo) L.y += g_app.page_img.h + 10;
    cur_font();                                   /* fc[0] = body font, the fallback */
    layout_tokens(0, n);
    if (runs_truncated) {
        static const char msg[] = "[Pagina troppo lunga: visualizzazione troncata]";
        runs_truncated = 0;
        nruns = nruns > 8 ? nruns - 8 : 0;
        m_note(msg, (int)sizeof msg - 1);
        runs_truncated = 1;
    }
    newline();
    doc_h = L.y + MARGIN;
    if (g_app.show_qr && doc_h < qr_px + 80) doc_h = qr_px + 80;
    if (g_app.page_img.bits && !g_app.opt_testo && doc_h < g_app.page_img.h + 2 * MARGIN) doc_h = g_app.page_img.h + 2 * MARGIN;
}

static int cmp_order(const void *a, const void *b)
{
    int i = *(const int *)a, j = *(const int *)b;
    if (runs[i].y != runs[j].y) return runs[i].y < runs[j].y ? -1 : 1;
    return i - j;
}

static void layout_doc(HDC dc)
{
    int i, sorted = 1;
    max_run_h = 0;
    modern = g_app.engine == ENGINE_MODERN || (g_app.opt_reader && g_app.engine != ENGINE_PROXY);
    if (modern) layout_modern(dc);
    if (!modern) layout_classic(dc);
    forms_layout_begin();
    for (i = 0; i < nfpl; i++)
        if (fpl[i].run < nruns) {
            const run_t *r = &runs[fpl[i].run];
            forms_place(fpl[i].tok, r->x, r->y, r->w, r->h);
        }
    if (nruns > cap_order) {
        int *no = (int *)realloc(order, (size_t)nruns * sizeof(int));
        if (no) { order = no; cap_order = nruns; }
    }
    if (!order || cap_order < nruns) { free(order); order = NULL; cap_order = 0; return; }
    for (i = 0; i < nruns; i++) {
        order[i] = i;
        if (i && runs[i].y < runs[i - 1].y) sorted = 0;
    }
    if (!sorted) qsort(order, (size_t)nruns, sizeof(int), cmp_order);
}

#define ORD(k) (order ? order[k] : (k))

/* ------------------------------------------------------------------ */
/* View window                                                         */
/* ------------------------------------------------------------------ */
static void update_scrollbar(void)
{
    SCROLLINFO si;
    int max_scroll = doc_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    if (scroll_y > max_scroll) scroll_y = max_scroll;
    if (scroll_y < 0) scroll_y = 0;
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0; si.nMax = doc_h > 0 ? doc_h - 1 : 0;
    si.nPage = (UINT)view_h; si.nPos = scroll_y;
    SetScrollInfo(g_app.view, SB_VERT, &si, TRUE);
}

static void scroll_to(int y)
{
    int old = scroll_y;
    scroll_y = y;
    update_scrollbar();
    if (scroll_y != old) {
        forms_scroll(scroll_y, view_h);
        InvalidateRect(g_app.view, NULL, FALSE);
    }
}

void ui_scroll_into_view(int doc_y, int h)
{
    if (doc_y < scroll_y) scroll_to(doc_y - 20);
    else if (doc_y + h > scroll_y + view_h) scroll_to(doc_y + h - view_h + 20);
}

/* text selection state (see below) */
static struct {
    int a_run, a_ch, b_run, b_ch;   /* anchor and moving end (run index, char offset) */
    int dragging, moved, down_x, down_y, down_link;
    unsigned serial;
} S;

static char hover_url[URL_MAX];

/* keyboard focus on a link (Tab / Shift+Tab, Enter opens it) */
static int focus_run = -1, focus_link;

static int selectable(const run_t *r) { return r->kind == RK_TEXT || r->kind == RK_NOTE; }

static void sel_clear(void) { S.a_run = S.b_run = S.a_ch = S.b_ch = 0; }
static int  sel_empty(void) { return S.a_run == S.b_run && S.a_ch == S.b_ch; }

static void relayout(void)
{
    HDC dc = GetDC(g_app.view);
    HGDIOBJ oldf = SelectObject(dc, fonts[F_BODY][0]);
    layout_doc(dc);
    if (S.serial != g_app.page_serial) { S.serial = g_app.page_serial; sel_clear(); S.dragging = 0; focus_link = 0; }
    focus_run = -1;
    if (focus_link) {                               /* same link, new position */
        int i;
        for (i = 0; i < nruns; i++) if (runs[i].link == focus_link) { focus_run = i; break; }
        if (focus_run < 0) focus_link = 0;
    }
    if (S.a_run >= nruns || S.b_run >= nruns) sel_clear();
    SelectObject(dc, oldf);                 /* never release a DC holding our font */
    ReleaseDC(g_app.view, dc);
    update_scrollbar();
    forms_layout_end(g_app.view, fonts[F_BODY][0], g_app.page_serial, scroll_y, view_h);
    InvalidateRect(g_app.view, NULL, FALSE);
}

/* first position in order[] that can reach the top of the view */
static int first_visible_run(void)
{
    int lo = 0, hi = nruns, reach = (max_run_h > 64 ? max_run_h : 64);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (runs[ORD(mid)].y + reach < scroll_y) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/* ------------------------------------------------------------------ */
/* Text selection (mouse drag, double click, Ctrl+A, Ctrl+C)           */
/* ------------------------------------------------------------------ */

static void sel_order(int *r0, int *c0, int *r1, int *c1)
{
    if (S.a_run < S.b_run || (S.a_run == S.b_run && S.a_ch <= S.b_ch)) {
        *r0 = S.a_run; *c0 = S.a_ch; *r1 = S.b_run; *c1 = S.b_ch;
    } else {
        *r0 = S.b_run; *c0 = S.b_ch; *r1 = S.a_run; *c1 = S.a_ch;
    }
}

/* selected part [s0,s1) of run i; 0 if none */
static int sel_in_run(int i, int *s0, int *s1)
{
    int r0, c0, r1, c1;
    if (sel_empty()) return 0;
    sel_order(&r0, &c0, &r1, &c1);
    if (i < r0 || i > r1) return 0;
    *s0 = i == r0 ? c0 : 0;
    *s1 = i == r1 ? c1 : runs[i].len;
    if (*s1 > runs[i].len) *s1 = runs[i].len;
    return *s1 > *s0;
}

static int char_at(HDC dc, const run_t *r, int px)
{
    int fit = 0, k;
    SIZE sz;
    if (px <= 0 || !r->len) return 0;
    if (px >= r->w) return r->len;
    SelectObject(dc, hfont_of(r->font));
    GetTextExtentExPointA(dc, r->s, r->len, px, &fit, NULL, &sz);
    k = fit;
    if (k < r->len) {                           /* nearest boundary */
        SIZE a, b;
        GetTextExtentPoint32A(dc, r->s, k, &a);
        GetTextExtentPoint32A(dc, r->s, k + 1, &b);
        if (px - a.cx > b.cx - px) k++;
    }
    return k;
}

static int first_visible_run(void);

/* document position under the mouse (view coordinates) */
static void hit_char(int mx, int my, int *run, int *ch)
{
    int k, y = my + scroll_y, best = -1, bestd = 0x7FFFFFFF, after = -1;
    HDC dc;
    *run = 0; *ch = 0;
    if (!nruns) return;
    if (y < 0) return;
    for (k = first_visible_run(); k < nruns; k++) {
        int i = ORD(k), d;
        const run_t *r = &runs[i];
        if (!selectable(r)) continue;
        if (r->y > y) { if (after < 0 || i < after) after = i; if (r->y > y + max_run_h + 64) break; continue; }
        if (y >= r->y + r->h) continue;
        d = mx < r->x ? r->x - mx : mx >= r->x + r->w ? mx - (r->x + r->w) + 1 : 0;
        if (d < bestd || (d == bestd && i < best)) { bestd = d; best = i; }
    }
    if (best < 0) {
        if (after >= 0) { *run = after; *ch = 0; }
        else { *run = nruns - 1; *ch = runs[nruns - 1].len; }
        return;
    }
    if (mx < runs[best].x) { *run = best; *ch = 0; return; }
    if (mx >= runs[best].x + runs[best].w) { *run = best; *ch = runs[best].len; return; }
    dc = GetDC(g_app.view);
    *run = best; *ch = char_at(dc, &runs[best], mx - runs[best].x);
    ReleaseDC(g_app.view, dc);
}

static void select_word(int run, int ch)
{
    const run_t *r = &runs[run];
    int a = ch, b = ch;
    if (!selectable(r)) return;
    while (a > 0 && r->s[a - 1] != ' ') a--;
    while (b < r->len && r->s[b] != ' ') b++;
    S.a_run = S.b_run = run; S.a_ch = a; S.b_ch = b;
}

void ui_select_all(void)
{
    if (!nruns) return;
    S.a_run = 0; S.a_ch = 0; S.b_run = nruns - 1; S.b_ch = runs[nruns - 1].len;
    InvalidateRect(g_app.view, NULL, FALSE);
}

int ui_copy_selection(void)
{
    int r0, c0, r1, c1, i, any = 0;
    size_t cap = 0, o = 0;
    char *buf;
    if (sel_empty() || !nruns) return 0;
    sel_order(&r0, &c0, &r1, &c1);
    if (r1 >= nruns) { r1 = nruns - 1; c1 = runs[r1].len; }
    for (i = r0; i <= r1; i++) cap += (selectable(&runs[i]) ? runs[i].len : 0) + 4;
    if (cap > 2u * 1024u * 1024u) cap = 2u * 1024u * 1024u;
    buf = (char *)malloc(cap + 1);
    if (!buf) return 0;
    for (i = r0; i <= r1; i++) {
        const run_t *r = &runs[i];
        int s0, s1;
        if (any && r->brk) {
            const char *sep = r->brk == 1 ? " " : r->brk == 2 ? "\r\n" : r->brk == 4 ? "\t" : "\r\n\r\n";
            size_t k = strlen(sep);
            if (o + k > cap) break;
            memcpy(buf + o, sep, k); o += k;
        }
        if (!selectable(r) || !sel_in_run(i, &s0, &s1)) continue;
        if (o + (size_t)(s1 - s0) > cap) break;
        memcpy(buf + o, r->s + s0, (size_t)(s1 - s0)); o += (size_t)(s1 - s0);
        any = 1;
    }
    buf[o] = 0;
    if (any) app_copy_text(buf);
    free(buf);
    return any;
}

static HPALETTE app_pal;                 /* 6x6x6 cube, only on <= 256 colours */

/* page colour (SP_COLOR_SET | rgb) -> COLORREF, palette-relative on 256 colours */
static COLORREF cref(uint32_t c)
{
    COLORREF k = RGB((c >> 16) & 255, (c >> 8) & 255, c & 255);
    return app_pal ? (k | 0x02000000) : k;
}

static void fill_color(HDC dc, const RECT *b, uint32_t c)
{
    HBRUSH br = CreateSolidBrush(cref(c));
    if (br) { FillRect(dc, b, br); DeleteObject(br); }
}

static void paint_view(HDC dc, const RECT *rc)
{
    int k, x, y;
    HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
    HGDIOBJ oldf;
    if (modern && pg_bg && (pg_bg & 0xFFFFFF) != 0xFFFFFF) fill_color(dc, rc, pg_bg);
    else FillRect(dc, rc, white);
    SetBkMode(dc, TRANSPARENT);
    oldf = SelectObject(dc, fonts[F_BODY][0]);

    for (k = first_visible_run(); k < nruns; k++) {
        int i = ORD(k);
        const run_t *r = &runs[i];
        RECT b;
        y = r->y - scroll_y;
        if (y > rc->bottom) break;
        if (y + r->h < rc->top) continue;
        x = r->x;
        SetRect(&b, x, y, x + r->w, y + r->h);
        SelectObject(dc, hfont_of(r->font));
        switch (r->kind) {
        case RK_TEXT:
        case RK_NOTE: {
            int s0, s1;
            COLORREF c;
            if (r->bg) fill_color(dc, &b, r->bg);
            if (r->link && r->link == hover_link) c = RGB(204, 0, 0);
            else if (r->fg) c = cref(r->fg);
            else c = r->kind == RK_NOTE ? RGB(128, 128, 128) : r->link ? RGB(0, 0, 204) : RGB(0, 0, 0);
            SetTextColor(dc, c);
            TextOutA(dc, x, y, r->s, r->len);
            if (sel_in_run(i, &s0, &s1)) {               /* highlighted part on top */
                SIZE a, e;
                RECT h;
                GetTextExtentPoint32A(dc, r->s, s0, &a);
                GetTextExtentPoint32A(dc, r->s, s1, &e);
                SetRect(&h, x + a.cx, y, x + e.cx, y + r->h);
                FillRect(dc, &h, GetSysColorBrush(COLOR_HIGHLIGHT));
                SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
                TextOutA(dc, x + a.cx, y, r->s + s0, s1 - s0);
            }
            break;
        }
        case RK_HR:
            b.top += 3; b.bottom = b.top + 2;
            DrawEdge(dc, &b, EDGE_ETCHED, BF_TOP);
            break;
        case RK_RULE:
            fill_color(dc, &b, r->fg ? r->fg : (SP_COLOR_SET | 0xA2A9B1));
            break;
        case RK_BOX:
            if (r->bg) fill_color(dc, &b, r->bg);
            if (r->flags & RF_BORDER) {
                HBRUSH br = CreateSolidBrush(cref(SP_COLOR_SET | 0xA2A9B1));
                if (br) { FrameRect(dc, &b, br); DeleteObject(br); }
            }
            break;
        case RK_PIC: {
            const sb_pimg *p = r->len < g_app.npimg ? &g_app.pimg[r->len] : NULL;
            if (p && p->state == PIMG_OK && p->img.bits) {
                img_draw_scaled(dc, x, y, r->w, r->h, &p->img);
                if (r->link == hover_link && r->link) {
                    HBRUSH br = CreateSolidBrush(RGB(204, 0, 0));
                    if (br) { FrameRect(dc, &b, br); DeleteObject(br); }
                }
            } else {                                     /* placeholder: click to load */
                RECT t = b;
                const char *s = r->s;
                FillRect(dc, &b, (HBRUSH)GetStockObject(LTGRAY_BRUSH));
                DrawEdge(dc, &b, BDR_SUNKENOUTER, BF_RECT);
                if (p && p->state == PIMG_LOADING) s = "[Caricamento...]";
                else if (p && p->state == PIMG_FAIL && !*s) s = "[x]";
                SetTextColor(dc, r->link ? RGB(0, 0, 204) : RGB(64, 64, 64));
                t.left += 4; t.top += 2; t.right -= 2;
                DrawTextA(dc, s, -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
            break;
        }
        case RK_IMG:
            FillRect(dc, &b, (HBRUSH)GetStockObject(LTGRAY_BRUSH));
            DrawEdge(dc, &b, BDR_SUNKENOUTER, BF_RECT);
            SetTextColor(dc, r->link ? RGB(0, 0, 204) : RGB(64, 64, 64));
            b.left += 4; b.top += 2;
            DrawTextA(dc, r->s, r->len, &b, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            break;
        case RK_FIELD:
            FillRect(dc, &b, white);
            DrawEdge(dc, &b, EDGE_SUNKEN, BF_RECT);
            SetTextColor(dc, RGB(0, 0, 0));
            b.left += 4; b.right -= 4;
            DrawTextA(dc, r->s, r->len, &b, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            break;
        case RK_BUTTON:
            FillRect(dc, &b, GetSysColorBrush(COLOR_BTNFACE));
            DrawEdge(dc, &b, EDGE_RAISED, BF_RECT);
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            DrawTextA(dc, r->s, r->len, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            break;
        case RK_CHECK:
            FillRect(dc, &b, white);
            DrawEdge(dc, &b, EDGE_SUNKEN, BF_RECT);
            break;
        }
    }

    if (focus_link && focus_run >= 0) {                  /* dotted rectangle, as in IE */
        for (k = focus_run; k < nruns && k < focus_run + 400; k++) {
            const run_t *r = &runs[k];
            RECT b;
            if (r->link != focus_link) { if (r->link) break; continue; }
            if (!r->w) continue;
            SetRect(&b, r->x - 1, r->y - scroll_y, r->x + r->w + 1, r->y - scroll_y + r->h);
            SetTextColor(dc, RGB(0, 0, 0)); SetBkColor(dc, RGB(255, 255, 255));
            DrawFocusRect(dc, &b);
        }
    }

    if (g_app.page_img.bits && !g_app.opt_testo && g_app.engine != ENGINE_LYNX) {
        RECT b;
        y = MARGIN - scroll_y;
        if (y + g_app.page_img.h >= rc->top && y <= rc->bottom) {
            img_draw(dc, MARGIN, y, &g_app.page_img);
            SetRect(&b, MARGIN - 1, y - 1, MARGIN + g_app.page_img.w + 1, y + g_app.page_img.h + 1);
            FrameRect(dc, &b, (HBRUSH)GetStockObject(GRAY_BRUSH));
        }
    }
    if (g_app.show_qr && g_app.page_qr.size) {
        int px = qr_pixel_size(&g_app.page_qr, QR_MODULE);
        RECT cap, b;
        x = view_w - px - MARGIN - GetSystemMetrics(SM_CXVSCROLL) / 4;
        y = MARGIN - scroll_y;
        qr_draw(dc, x, y, QR_MODULE, &g_app.page_qr);
        SetRect(&b, x - 1, y - 1, x + px + 1, y + px + 1);
        FrameRect(dc, &b, (HBRUSH)GetStockObject(GRAY_BRUSH));
        SetRect(&cap, x, y + px + 4, x + px, y + px + 60);
        SelectObject(dc, fonts[F_NOTE][0]);
        SetTextColor(dc, RGB(64, 64, 64));
        DrawTextA(dc, g_app.qr_caption, -1, &cap, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
    SelectObject(dc, oldf);
}

static int hit_link(int mx, int my)
{
    int k, y = my + scroll_y;
    for (k = first_visible_run(); k < nruns; k++) {
        const run_t *r = &runs[ORD(k)];
        if (r->y > y) break;
        if (r->link && mx >= r->x && mx < r->x + r->w && y >= r->y && y < r->y + r->h)
            return r->link;
    }
    return 0;
}

/* the visible text of link l (for the label of a tab opened in background) */
static void link_label(int l, char *out, size_t cap)
{
    int k;
    size_t n = 0;
    out[0] = 0;
    for (k = 0; k < nruns && n + 2 < cap; k++) {
        const run_t *r = &runs[k];
        size_t i;
        if (r->link != l || !r->s || (r->kind != RK_TEXT && r->kind != RK_PIC)) continue;
        if (r->kind == RK_PIC && n) continue;
        if (n && out[n - 1] != ' ') out[n++] = ' ';
        for (i = 0; i < r->len && r->s[i] && n + 1 < cap; i++) out[n++] = r->s[i];
        out[n] = 0;
        if (n > 80) break;
    }
}

/* link l in a new tab (background = stay on this page) */
static void open_link_tab(int l, int background)
{
    char url[URL_MAX], lab[96];
    app_link_url(l, url, sizeof url);
    if (!url[0]) return;
    link_label(l, lab, sizeof lab);
    tabs_open(url, lab, background);
}

/* picture placeholder under the mouse that is not loaded yet: page image index, else -1 */
static int hit_pic(int mx, int my)
{
    int k, y = my + scroll_y;
    for (k = first_visible_run(); k < nruns; k++) {
        const run_t *r = &runs[ORD(k)];
        if (r->y > y) break;
        if (r->kind == RK_PIC && r->len < g_app.npimg && mx >= r->x && mx < r->x + r->w && y >= r->y && y < r->y + r->h)
            return g_app.pimg[r->len].state == PIMG_OK ? -1 : r->len;
    }
    return -1;
}

/* move the keyboard focus to the next / previous link; 0 = none left */
static int link_step(int dir)
{
    int i = focus_run, cur = focus_run >= 0 ? focus_link : 0;
    if (!nruns) return 0;
    if (i < 0) i = dir > 0 ? -1 : nruns;
    for (i += dir; i >= 0 && i < nruns; i += dir) {
        if (!runs[i].link || runs[i].link == cur || !runs[i].w) continue;
        if (dir < 0) while (i > 0 && runs[i - 1].link == runs[i].link) i--;
        focus_run = i; focus_link = runs[i].link;
        ui_scroll_into_view(runs[i].y, runs[i].h);
        hover_link = 0;
        app_link_url(focus_link, hover_url, sizeof hover_url);
        ui_update_status();
        InvalidateRect(g_app.view, NULL, FALSE);
        return 1;
    }
    if (focus_link) { focus_link = 0; focus_run = -1; hover_url[0] = 0; ui_update_status(); InvalidateRect(g_app.view, NULL, FALSE); }
    return 0;
}

static int hit_qr(int mx, int my)
{
    int px, x;
    if (!g_app.show_qr || !g_app.page_qr.size) return 0;
    px = qr_pixel_size(&g_app.page_qr, QR_MODULE);
    x = view_w - px - MARGIN - GetSystemMetrics(SM_CXVSCROLL) / 4;
    my += scroll_y;
    return mx >= x && mx < x + px && my >= MARGIN && my < MARGIN + px;
}


/* One cached back buffer, recreated only on resize: allocating a screen-size
 * bitmap on every WM_PAINT fragments the small Win9x GDI heap. */
static HDC      back_dc;
static HBITMAP  back_bmp;
static HGDIOBJ  back_old;
static int      back_w, back_h;
static void back_free(void)
{
    if (back_dc) { SelectObject(back_dc, back_old); DeleteDC(back_dc); back_dc = NULL; }
    if (back_bmp) { DeleteObject(back_bmp); back_bmp = NULL; }
    back_w = back_h = 0;
}

static HDC back_get(HDC screen, int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (back_dc && w <= back_w && h <= back_h) return back_dc;
    back_free();
    back_dc = CreateCompatibleDC(screen);
    back_bmp = CreateCompatibleBitmap(screen, w, h);
    if (!back_dc || !back_bmp) { back_free(); return NULL; }
    back_old = SelectObject(back_dc, back_bmp);
    back_w = w; back_h = h;
    return back_dc;
}

static LRESULT CALLBACK view_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        view_w = LOWORD(lp); view_h = HIWORD(lp);
        if (g_app.parser) relayout();
        return 0;
    case WM_ERASEBKGND:
        return 1;                                      /* double buffered */
    case WM_DESTROY:
        forms_destroy();
        back_free();
        return 0;
    case WM_COMMAND:
        if (forms_command(wp, lp)) return 0;
        break;
    case WM_FORM_SUBMIT:
        forms_submit_posted();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT rc;
        HDC mem;
        HPALETTE op1 = NULL, op2 = NULL;
        GetClientRect(w, &rc);
        if (app_pal) { op1 = SelectPalette(dc, app_pal, FALSE); RealizePalette(dc); }
        mem = back_get(dc, rc.right, rc.bottom);
        if (mem) {
            if (app_pal) { op2 = SelectPalette(mem, app_pal, FALSE); RealizePalette(mem); }
            paint_view(mem, &rc);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            if (op2) SelectPalette(mem, op2, FALSE);
        } else {
            paint_view(dc, &rc);                       /* low memory: draw directly */
        }
        if (op1) SelectPalette(dc, op1, FALSE);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        SCROLLINFO si;
        int line = font_h[F_BODY] * 2;
        si.cbSize = sizeof si; si.fMask = SIF_ALL;
        GetScrollInfo(w, SB_VERT, &si);
        switch (LOWORD(wp)) {
        case SB_LINEUP:     scroll_to(scroll_y - line); break;
        case SB_LINEDOWN:   scroll_to(scroll_y + line); break;
        case SB_PAGEUP:     scroll_to(scroll_y - view_h + line); break;
        case SB_PAGEDOWN:   scroll_to(scroll_y + view_h - line); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: scroll_to(si.nTrackPos); break;
        case SB_TOP:        scroll_to(0); break;
        case SB_BOTTOM:     scroll_to(doc_h); break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        scroll_to(scroll_y - (short)HIWORD(wp) / 120 * font_h[F_BODY] * 3);
        return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP:    scroll_to(scroll_y - font_h[F_BODY] * 2); break;
        case VK_DOWN:  scroll_to(scroll_y + font_h[F_BODY] * 2); break;
        case VK_PRIOR: scroll_to(scroll_y - view_h + 20); break;
        case VK_NEXT: case VK_SPACE: scroll_to(scroll_y + view_h - 20); break;
        case VK_HOME:  scroll_to(0); break;
        case VK_END:   scroll_to(doc_h); break;
        case VK_BACK:  app_back(); break;
        case VK_TAB: {
            int dir = (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1;
            if (!link_step(dir)) forms_focus_first(dir);
            break;
        }
        case VK_RETURN:
            if (focus_link) app_follow_link(focus_link);
            break;
        }
        return 0;
    case WM_LBUTTONDOWN: {
        int mx = (short)LOWORD(lp), my = (short)HIWORD(lp), r, c, had = !sel_empty();
        SetFocus(w);
        SetCapture(w);
        hit_char(mx, my, &r, &c);
        if (wp & MK_SHIFT) { S.b_run = r; S.b_ch = c; }        /* extend */
        else { S.a_run = S.b_run = r; S.a_ch = S.b_ch = c; }
        S.dragging = 1; S.moved = 0; S.down_x = mx; S.down_y = my;
        S.down_link = hit_link(mx, my);
        if (had || (wp & MK_SHIFT)) InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int r, c;
        hit_char((short)LOWORD(lp), (short)HIWORD(lp), &r, &c);
        if (nruns) select_word(r, c);
        S.moved = 1;                                           /* not a link click */
        InvalidateRect(w, NULL, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        S.dragging = 0;
        return 0;
    case WM_MOUSEMOVE: {
        int l;
        if (S.dragging && (wp & MK_LBUTTON)) {
            int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
            if (abs(mx - S.down_x) > 3 || abs(my - S.down_y) > 3) S.moved = 1;
            if (S.moved) {
                if (my < 0) scroll_to(scroll_y - font_h[F_BODY]);           /* drag past the edge */
                else if (my > view_h) scroll_to(scroll_y + font_h[F_BODY]);
                hit_char(mx, my, &S.b_run, &S.b_ch);
                InvalidateRect(w, NULL, FALSE);
                return 0;
            }
        }
        l = hit_link((short)LOWORD(lp), (short)HIWORD(lp));
        if (l != hover_link) {
            hover_link = l;
            if (l) app_link_url(l, hover_url, sizeof hover_url); else hover_url[0] = 0;
            InvalidateRect(w, NULL, FALSE);
            ui_update_status();
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            HCURSOR c = NULL;
            if (g_app.loading) c = LoadCursor(NULL, IDC_APPSTARTING);
            else if (hover_link) c = LoadCursor(NULL, SB_IDC_HAND);
            else {
                DWORD mp = GetMessagePos();
                POINT pt;
                pt.x = (short)LOWORD(mp); pt.y = (short)HIWORD(mp);
                ScreenToClient(w, &pt);
                if (hit_pic(pt.x, pt.y) >= 0) c = LoadCursor(NULL, SB_IDC_HAND);
            }
            SetCursor(c ? c : LoadCursor(NULL, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP: {
        int mx = (short)LOWORD(lp), my = (short)HIWORD(lp), l, was = S.dragging;
        S.dragging = 0;
        if (GetCapture() == w) ReleaseCapture();
        if (!was || S.moved) return 0;                 /* a selection drag, not a click */
        if ((wp & MK_CONTROL) && (l = hit_link(mx, my)) != 0 && l == S.down_link) {
            open_link_tab(l, !(wp & MK_SHIFT));          /* Ctrl+click: background, Ctrl+Shift: in front */
            return 0;
        }
        if (!sel_empty() && !(wp & MK_SHIFT)) { sel_clear(); InvalidateRect(w, NULL, FALSE); }
        if (wp & MK_SHIFT) return 0;
        l = hit_link(mx, my);
        if (l && l == S.down_link) { app_follow_link(l); return 0; }
        if (!l && (l = hit_pic(mx, my)) >= 0) { app_load_image(l); return 0; }
        if (hit_qr(mx, my)) ui_show_qr_window(g_app.url);
        return 0;
    }
    case WM_MBUTTONDOWN:
        S.down_link = hit_link((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_MBUTTONUP: {                               /* middle click: link in a background tab */
        int l = hit_link((short)LOWORD(lp), (short)HIWORD(lp));
        if (l && l == S.down_link) open_link_tab(l, !(wp & MK_SHIFT));
        return 0;
    }
    case WM_RBUTTONUP: {                               /* context menu, as in Firefox */
        POINT pt;
        HMENU m = CreatePopupMenu();
        int l = hit_link((short)LOWORD(lp), (short)HIWORD(lp)), cmd;
        int pic = hit_pic((short)LOWORD(lp), (short)HIWORD(lp));
        char url[URL_MAX];
        pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
        if (pic >= 0) {
            AppendMenuA(m, MF_STRING, 4, T("&Mostra immagine"));
            AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        }
        if (l) {
            AppendMenuA(m, MF_STRING, 1, T("&Apri collegamento"));
            AppendMenuA(m, MF_STRING, 5, T("Apri in una nuova &scheda"));
            AppendMenuA(m, MF_STRING, 6, T("Apri in una scheda in &background"));
            AppendMenuA(m, MF_STRING, 7, T("Apri in una nuova &finestra"));
            AppendMenuA(m, MF_SEPARATOR, 0, NULL);
            AppendMenuA(m, MF_STRING, 8, T("Salva collegamento con &nome..."));
            AppendMenuA(m, MF_STRING, 2, T("Copia &indirizzo collegamento"));
            AppendMenuA(m, MF_STRING, 3, T("Codice &QR del collegamento"));
            AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        }
        AppendMenuA(m, MF_STRING | (sel_empty() ? MF_GRAYED : 0), CMD_COPY, T("&Copia\tCtrl+C"));
        AppendMenuA(m, MF_STRING, CMD_SELALL, T("Seleziona &tutto\tCtrl+A"));
        AppendMenuA(m, MF_STRING | (IsClipboardFormatAvailable(CF_TEXT) ? 0 : MF_GRAYED), CMD_PASTE,
                    T("&Incolla nella barra degli indirizzi\tCtrl+V"));
        AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        AppendMenuA(m, MF_STRING | (g_app.hist_pos > 0 ? 0 : MF_GRAYED), CMD_BACK, T("I&ndietro"));
        AppendMenuA(m, MF_STRING | (g_app.hist_pos < g_app.hist_n - 1 ? 0 : MF_GRAYED), CMD_FWD, T("A&vanti"));
        AppendMenuA(m, MF_STRING, CMD_RELOAD, T("&Ricarica"));
        AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        AppendMenuA(m, MF_STRING, CMD_DOWNLOAD, T("&Salva pagina nella Lista di lettura"));
        AppendMenuA(m, MF_STRING, CMD_PRINT, T("S&tampa..."));
        ClientToScreen(w, &pt);
        cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN, pt.x, pt.y, 0, w, NULL);
        DestroyMenu(m);
        if (cmd == 4) app_load_image(pic);
        else if (cmd == 5 || cmd == 6) open_link_tab(l, cmd == 6);
        else if (cmd >= 1 && cmd <= 8) {
            app_link_url(l, url, sizeof url);
            if (cmd == 1 && url[0]) app_navigate(url, 1);
            else if (cmd == 7) app_new_window(url);
            else if (cmd == 8 && url[0]) dl_offer(url, NULL, -1);
            else if (cmd == 2) app_copy_text(url);
            else if (url[0]) ui_show_qr_window(url);
        } else if (cmd) app_command(cmd);
        return 0;
    }
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* QR popup                                                            */
/* ------------------------------------------------------------------ */
static qr_code popup_qr;
static char    popup_url[URL_MAX];
#define POPUP_MODULE 6

static LRESULT CALLBACK qr_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT rc, t;
        int px = qr_pixel_size(&popup_qr, POPUP_MODULE);
        GetClientRect(w, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
        qr_draw(dc, (rc.right - px) / 2, 8, POPUP_MODULE, &popup_qr);
        {
            HGDIOBJ oldf = SelectObject(dc, ui_font);
            SetBkMode(dc, TRANSPARENT);
            SetRect(&t, 10, px + 14, rc.right - 10, rc.bottom - 4);
            DrawTextA(dc, popup_url, -1, &t, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            SelectObject(dc, oldf);
        }
        EndPaint(w, &ps);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_SPACE) DestroyWindow(w);
        return 0;
    case WM_LBUTTONUP:
        DestroyWindow(w);
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

void ui_show_qr_window(const char *url)
{
    RECT r, mr;
    int px, cw, ch;
    HWND w;
    snprintf(popup_url, sizeof popup_url, "%s", url);
    if (!qr_make(&popup_qr, popup_url)) {
        MessageBoxA(g_app.main, T("Indirizzo troppo lungo per un QR Code leggibile."), SB_APPNAME, MB_ICONINFORMATION);
        return;
    }
    px = qr_pixel_size(&popup_qr, POPUP_MODULE);
    cw = px + 40; if (cw < 320) cw = 320;
    ch = px + 70;
    SetRect(&r, 0, 0, cw, ch);
    AdjustWindowRect(&r, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE);
    GetWindowRect(g_app.main, &mr);
    w = CreateWindowA("SBQr", T("QR Code - apri sul telefono"), WS_POPUP | WS_CAPTION | WS_SYSMENU,
                      mr.left + ((mr.right - mr.left) - (r.right - r.left)) / 2,
                      mr.top + ((mr.bottom - mr.top) - (r.bottom - r.top)) / 2,
                      r.right - r.left, r.bottom - r.top, g_app.main, NULL, g_app.inst, NULL);
    if (w) { ShowWindow(w, SW_SHOW); SetFocus(w); }
}

/* ------------------------------------------------------------------ */
/* Menus                                                               */
/* ------------------------------------------------------------------ */
static HMENU menu_bar, menu_favs;
static HICON small_icon;

/* '&' in a menu text is a mnemonic: "Notizie & Ricerca" must be doubled */
static const char *menu_label(const char *s)
{
    static char b[8][100];
    static int k;
    char *o = b[k = (k + 1) & 7];
    size_t n = 0;
    for (; *s && n + 2 < sizeof b[0]; s++) { if (*s == '&') o[n++] = '&'; o[n++] = *s; }
    o[n] = 0;
    return o;
}

static HMENU build_menus(void)
{
    HMENU bar = CreateMenu(), m, sub;
    int i;
    char label[100];

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_NEWTAB, T("&Nuova scheda\tCtrl+T"));
    AppendMenuA(m, MF_STRING, CMD_CLOSETAB, T("C&hiudi scheda\tCtrl+W"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_OPEN, T("&Apri file...\tCtrl+O"));
    AppendMenuA(m, MF_STRING, CMD_SAVEAS, T("&Salva con nome (HTML o testo)...\tCtrl+S"));
    AppendMenuA(m, MF_STRING, CMD_DOWNLOAD, T("Salva nella &Lista di lettura\tCtrl+Maiusc+S"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_PRINT, T("S&tampa...\tCtrl+P"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_EXIT, T("&Chiudi"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("&File"));

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_CUT, T("&Taglia\tCtrl+X"));
    AppendMenuA(m, MF_STRING, CMD_COPY, T("&Copia\tCtrl+C"));
    AppendMenuA(m, MF_STRING, CMD_PASTE, T("&Incolla\tCtrl+V"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_SELALL, T("Seleziona t&utto\tCtrl+A"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_COPYURL, T("Copia in&dirizzo della pagina"));
    AppendMenuA(m, MF_STRING, CMD_QR, T("Codice &QR della pagina"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("&Modifica"));

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_SIDEBAR, T("&Centro NotZilla"));
    AppendMenuA(m, MF_STRING, CMD_LINKSBAR, T("Barra &Links"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_FAVS, T("&Segnalibri"));
    AppendMenuA(m, MF_STRING, CMD_EXTRACTORS, T("&Estrattori"));
    AppendMenuA(m, MF_STRING, CMD_HISTORY, T("C&ronologia"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    sub = CreatePopupMenu();
    AppendMenuA(sub, MF_STRING, CMD_ENGINE0, T("&Moderno (colori, tabelle, immagini)"));
    AppendMenuA(sub, MF_STRING, CMD_ENGINE1, T("&Classico HTML 3.2"));
    AppendMenuA(sub, MF_STRING, CMD_ENGINE2, T("Solo &Testo / Lynx Mode"));
    AppendMenuA(sub, MF_STRING, CMD_ENGINE3, T("&Proxy Remoto 256 Colori"));
    AppendMenuA(m, MF_POPUP, (UINT_PTR)sub, T("&Motore di traduzione"));
    sub = CreatePopupMenu();
    AppendMenuA(sub, MF_STRING, CMD_SIZE4, T("Molto &grande"));
    AppendMenuA(sub, MF_STRING, CMD_SIZE3, T("&Grande"));
    AppendMenuA(sub, MF_STRING, CMD_SIZE2, T("&Medio"));
    AppendMenuA(sub, MF_STRING, CMD_SIZE1, T("&Piccolo"));
    AppendMenuA(sub, MF_STRING, CMD_SIZE0, T("Mo&lto piccolo"));
    AppendMenuA(m, MF_POPUP, (UINT_PTR)sub, T("&Dimensione testo"));
    AppendMenuA(m, MF_STRING, CMD_IMAGES, T("Mostra imma&gini"));
    AppendMenuA(m, MF_STRING, CMD_READER, T("Modalit\xE0 &lettura\tF9"));
    sub = CreatePopupMenu();                                       /* [JS] */
    AppendMenuA(sub, MF_STRING, CMD_JS0, T("&Spento (consigliato)"));
    AppendMenuA(sub, MF_STRING, CMD_JS1, T("Solo pagine &vuote senza JavaScript"));
    AppendMenuA(sub, MF_STRING, CMD_JS2, T("Su &tutte le pagine (lento)"));
    AppendMenuA(m, MF_POPUP, (UINT_PTR)sub, T("&JavaScript"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_RELOAD, T("R&icarica\tF5"));
    AppendMenuA(m, MF_STRING, CMD_STOP, T("&Ferma\tEsc"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("&Visualizza"));

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_BACK, T("&Indietro\tAlt+Freccia sinistra"));
    AppendMenuA(m, MF_STRING, CMD_FWD, T("&Avanti\tAlt+Freccia destra"));
    AppendMenuA(m, MF_STRING, CMD_HOME, T("Pagina &iniziale\tAlt+Home"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_SEARCH, T("&Cerca nel Web\tCtrl+L"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("V&ai"));

    menu_favs = CreatePopupMenu();
    AppendMenuA(menu_favs, MF_STRING, CMD_ADDFAV, T("&Aggiungi ai Preferiti...\tCtrl+D"));
    AppendMenuA(menu_favs, MF_STRING, CMD_FAVS, T("&Organizza Preferiti"));
    AppendMenuA(menu_favs, MF_STRING, CMD_READLIST, T("&Lista di lettura (offline)"));
    AppendMenuA(menu_favs, MF_SEPARATOR, 0, NULL);
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)menu_favs, T("&Preferiti"));

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_PONTE, T("&Diretto / Ponte Web"));
    AppendMenuA(m, MF_STRING, CMD_DIETA, T("Dieta &Web (blocchi ripetuti)"));
    AppendMenuA(m, MF_STRING, CMD_TESTO, T("&Solo Testo (niente immagini)"));
    AppendMenuA(m, MF_STRING, CMD_ADBLOCK, "&AdBlock 98");
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_INFO, T("&Informazioni pagina e memoria"));
    AppendMenuA(m, MF_STRING, CMD_DLMGR, T("&Download\tCtrl+J"));
    AppendMenuA(m, MF_STRING, CMD_YTLOGIN, T("Accesso a &YouTube (cookie)..."));
    AppendMenuA(m, MF_STRING, CMD_OPTIONS, T("&Opzioni Internet..."));
    sub = CreatePopupMenu();
    AppendMenuA(sub, MF_STRING, CMD_LANG0, "&Italiano");
    AppendMenuA(sub, MF_STRING, CMD_LANG1, "&English");
    AppendMenuA(sub, MF_STRING, CMD_LANG2, "&Deutsch");
    AppendMenuA(sub, MF_STRING, CMD_LANG3, "E&spa\xF1ol");
    AppendMenuA(m, MF_POPUP, (UINT_PTR)sub, T("&Lingua / Language"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("&Strumenti"));

    m = CreatePopupMenu();
    for (i = 0; i < n_news_links; i++) {
        snprintf(label, sizeof label, "%s", menu_label(news_links[i].name));
        AppendMenuA(m, MF_STRING, (UINT)(CMD_NEWS_BASE + i), label);
    }
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("&Notizie"));

    m = CreatePopupMenu();
    AppendMenuA(m, MF_STRING, CMD_HELP, T("&Guida in linea\tF1"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, CMD_ABOUT, T("&Informazioni su NotZilla 98"));
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)m, T("A&iuto"));
    return bar;
}

static void check(HMENU m, int cmd, int on)
{
    CheckMenuItem(m, (UINT)cmd, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
}

static void update_menus(HMENU popup)
{
    int i, n;
    check(menu_bar, CMD_SIDEBAR, g_app.side_visible);
    check(menu_bar, CMD_LINKSBAR, g_app.links_visible);
    check(menu_bar, CMD_FAVS, g_app.side_visible && g_app.side_mode == SIDE_BOOKMARKS);
    check(menu_bar, CMD_EXTRACTORS, g_app.side_visible && g_app.side_mode == SIDE_EXTRACTORS);
    check(menu_bar, CMD_HISTORY, g_app.side_visible && g_app.side_mode == SIDE_HISTORY);
    EnableMenuItem(menu_bar, CMD_BACK, MF_BYCOMMAND | (g_app.hist_pos > 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu_bar, CMD_FWD, MF_BYCOMMAND | (g_app.hist_pos < g_app.hist_n - 1 ? MF_ENABLED : MF_GRAYED));
    check(menu_bar, CMD_PONTE, g_app.opt_ponte);
    check(menu_bar, CMD_DIETA, g_app.opt_dieta);
    check(menu_bar, CMD_TESTO, g_app.opt_testo);
    check(menu_bar, CMD_ADBLOCK, g_app.opt_adblock);
    CheckMenuRadioItem(menu_bar, CMD_ENGINE0, CMD_ENGINE3, CMD_ENGINE0 + g_app.engine, MF_BYCOMMAND);
    CheckMenuRadioItem(menu_bar, CMD_SIZE0, CMD_SIZE4, CMD_SIZE0 + g_app.text_size, MF_BYCOMMAND);
    CheckMenuRadioItem(menu_bar, CMD_LANG0, CMD_LANG3, CMD_LANG0 + lang_get(), MF_BYCOMMAND);
    check(menu_bar, CMD_IMAGES, g_app.opt_images);
    check(menu_bar, CMD_YTLOGIN, yt_login_active());
    check(menu_bar, CMD_READER, g_app.opt_reader);
    check(menu_bar, CMD_JS0, g_app.opt_js == 0);                   /* [JS] */
    check(menu_bar, CMD_JS1, g_app.opt_js == 1);
    check(menu_bar, CMD_JS2, g_app.opt_js == 2);
    EnableMenuItem(menu_bar, CMD_PASTE, MF_BYCOMMAND | (IsClipboardFormatAvailable(CF_TEXT) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu_bar, CMD_STOP, MF_BYCOMMAND | (g_app.loading ? MF_ENABLED : MF_GRAYED));
    if (popup == menu_favs) {                         /* rebuild the favourites list */
        const char *folders[SB_MAX_FOLDERS];
        int nf, f;
        n = GetMenuItemCount(menu_favs);
        /* DeleteMenu also destroys the folder submenus (no USER handle leak) */
        for (i = n - 1; i >= 4; i--) DeleteMenu(menu_favs, (UINT)i, MF_BYPOSITION);
        nf = prefs_folders(folders);
        for (f = 0; f < nf; f++) {                    /* folders first, as in IE */
            HMENU sub = CreatePopupMenu();
            for (i = 0; i < g_app.nfavs; i++)
                if (!strcmp(g_app.favs[i].folder, folders[f]))
                    AppendMenuA(sub, MF_STRING, (UINT)(CMD_FAV_BASE + i), menu_label(g_app.favs[i].name));
            AppendMenuA(menu_favs, MF_POPUP, (UINT_PTR)sub, menu_label(folders[f]));
        }
        for (i = 0; i < g_app.nfavs; i++)
            if (!g_app.favs[i].folder[0])
                AppendMenuA(menu_favs, MF_STRING, (UINT)(CMD_FAV_BASE + i), menu_label(g_app.favs[i].name));
    }
}

/* ------------------------------------------------------------------ */
/* Main window                                                         */
/* ------------------------------------------------------------------ */
static WNDPROC addr_oldproc;

/* ---- address bar: suggestions from typed addresses, favourites, history ---- */
static int ac_dropped, ac_quiet, ac_picked;

/* "https://www.x.org/a" -> "x.org/a" */
static const char *strip_url(const char *u)
{
    if (!strncmp(u, "http://", 7)) u += 7;
    else if (!strncmp(u, "https://", 8)) u += 8;
    if (!strnicmp(u, "www.", 4)) u += 4;
    return u;
}

/* 2 = typed text starts the address, 1 = it starts a part of the host name, 0 = no match */
static int ac_match(const char *cand, const char *typed, int n)
{
    const char *p = strip_url(cand), *q;
    if (!strnicmp(cand, typed, (size_t)n) || !strnicmp(p, typed, (size_t)n)) return 2;
    for (q = p; *q && *q != '/' && *q != '?'; q++)
        if (*q == '.' && !strnicmp(q + 1, typed, (size_t)n)) return 1;
    return 0;
}

static void ac_hide(void)
{
    if (!ac_dropped) return;
    ac_quiet = 1;
    SendMessageA(g_app.addr_cb, CB_SHOWDROPDOWN, FALSE, 0);
    ac_quiet = 0;
    ac_dropped = 0;
}

static void addr_suggest(int complete)
{
    char cur[URL_MAX], done[URL_MAX];
    const char *cand[SB_MRU + SB_MAX_FAVS + SB_HISTORY], *list[10], *best = NULL;
    int nc = 0, nl = 0, i, j, n;
    DWORD s0 = 0, s1 = 0;
    GetWindowTextA(g_app.addr, cur, sizeof cur);
    n = (int)strlen(cur);
    SendMessageA(g_app.addr, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1);
    if (n < 2 || (int)s1 != n || strchr(cur, ' ')) { ac_hide(); return; }
    for (i = 0; i < SB_MRU && prefs_mru(i); i++) cand[nc++] = prefs_mru(i);
    for (i = 0; i < g_app.nfavs; i++) cand[nc++] = g_app.favs[i].url;
    for (i = g_app.hist_n - 1; i >= 0; i--) if (g_app.hist[i]) cand[nc++] = g_app.hist[i];
    for (i = 0; i < nc && nl < 10; i++) {
        int m = ac_match(cand[i], cur, n), dup = 0;
        if (!m) continue;
        for (j = 0; j < nl; j++) if (!strcmp(list[j], cand[i])) dup = 1;
        if (dup) continue;
        list[nl++] = cand[i];
        if (m == 2 && !best) best = cand[i];
    }
    /* inline completion, as in IE 5: the host (or the whole address once a '/' is typed) */
    done[0] = 0;
    if (complete && best) {
        const char *p = !strnicmp(best, cur, (size_t)n) ? best : strip_url(best);
        const char *e = p + n;
        if (!strchr(cur, '/')) { while (*e && *e != '/' && *e != '?') e++; if (*e == '/') e++; }
        else e = p + strlen(p);
        if (e > p + n && (size_t)(e - p) < sizeof done) {
            memcpy(done, cur, (size_t)n);
            memcpy(done + n, p + n, (size_t)(e - p - n));
            done[e - p] = 0;
        }
    }
    ac_quiet = 1;
    SendMessageA(g_app.addr_cb, CB_RESETCONTENT, 0, 0);
    for (i = 0; i < nl; i++) SendMessageA(g_app.addr_cb, CB_ADDSTRING, 0, (LPARAM)list[i]);
    if (nl && !ac_dropped) {
        SendMessageA(g_app.addr_cb, CB_SHOWDROPDOWN, TRUE, 0);
        ac_dropped = 1;
        SetCursor(LoadCursor(NULL, IDC_ARROW));    /* dropping the list hides the mouse pointer */
    } else if (!nl) ac_hide();
    ac_quiet = 0;
    SetWindowTextA(g_app.addr, done[0] ? done : cur);
    SendMessageA(g_app.addr, EM_SETSEL, (WPARAM)n, (LPARAM)-1);
}

static LRESULT CALLBACK addr_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT r;
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { ac_hide(); app_command(CMD_GO); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && ac_dropped) { ac_hide(); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == '\n' || wp == 27)) return 0;   /* no beep */
    if (msg == WM_KILLFOCUS) ac_dropped = 0;
    r = CallWindowProcA(addr_oldproc, w, msg, wp, lp);
    if (msg == WM_CHAR && !(GetKeyState(VK_CONTROL) & 0x8000)) {
        if (wp >= 32) addr_suggest(1);
        else if (wp == 8) addr_suggest(0);
    }
    return r;
}

void ui_main_layout(void)
{
    RECT rc, v;
    if (!g_app.main) return;
    GetClientRect(g_app.main, &rc);
    chrome_layout(rc.right, rc.bottom, &v);
    MoveWindow(g_app.view, v.left, v.top, v.right - v.left, v.bottom - v.top, TRUE);
    InvalidateRect(g_app.main, NULL, TRUE);
}

static LRESULT CALLBACK main_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NET:
        app_net_message(wp);
        return 0;
    case WM_YT_DISCOVER:
        yt_discover_start(w);
        return 0;
    case WM_NZJS_DONE:                                     /* [JS] js_page.c */
        app_js_done(lp);
        return 0;
    case WM_YT_FOUND:                                      /* yt_discover.c */
        app_yt_found((const char *)lp, (int)wp);
        free((void *)lp);
        return 0;
    case WM_APP + 0x42: {                                  /* address drop-down closed */
        int sel = (int)SendMessageA(g_app.addr_cb, CB_GETCURSEL, 0, 0);
        char pick[URL_MAX];
        if (sel != CB_ERR && SendMessageA(g_app.addr_cb, CB_GETLBTEXTLEN, (WPARAM)sel, 0) < (LRESULT)sizeof pick) {
            SendMessageA(g_app.addr_cb, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)pick);
            SendMessageA(g_app.addr_cb, CB_SETCURSEL, (WPARAM)-1, 0);
            SetWindowTextA(g_app.addr, pick);
            if (strcmp(pick, g_app.url)) app_navigate(pick, 1);
        }
        return 0;
    }
    case WM_CREATE: {
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        g_app.main = w;
        chrome_create(w);
        tabs_create(w);
        g_app.addr_cb = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                                        CBS_DROPDOWN | CBS_AUTOHSCROLL, 0, 0, 10, 240, w, (HMENU)IDC_ADDRCB,
                                        g_app.inst, NULL);
        SendMessageA(g_app.addr_cb, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(g_app.addr_cb, CB_LIMITTEXT, URL_MAX - 1, 0);
        g_app.addr = GetWindow(g_app.addr_cb, GW_CHILD);            /* the combo's edit field */
        if (!g_app.addr) g_app.addr = g_app.addr_cb;
        addr_oldproc = (WNDPROC)(LONG_PTR)SetWindowLongA(g_app.addr, GWL_WNDPROC, (LONG)(LONG_PTR)addr_proc);
        g_app.go_btn = CreateWindowA("BUTTON", T("VAI!"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                     0, 0, 10, 10, w, (HMENU)IDC_GOBTN, g_app.inst, NULL);
        SendMessageA(g_app.go_btn, WM_SETFONT, (WPARAM)f, 0);
        g_app.view = CreateWindowExA(WS_EX_CLIENTEDGE, "SBView", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
                                     0, 0, 10, 10, w, (HMENU)IDC_VIEW, g_app.inst, NULL);
        return 0;
    }
    case WM_SIZE:
        ui_main_layout();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = 560;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = 320;
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        chrome_paint_bands(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT r = DefWindowProcA(w, msg, wp, lp);
        if (r == HTCLIENT) {
            POINT pt;
            pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
            ScreenToClient(w, &pt);
            if (chrome_hit_grip(pt.x, pt.y)) return HTBOTTOMRIGHT;
        }
        return r;
    }
    case WM_INITMENUPOPUP:
        update_menus((HMENU)wp);
        return 0;
    case WM_NOTIFY:
        tabs_notify((const NMHDR *)lp);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_ADDRCB) {
            if (ac_quiet) return 0;                         /* our own suggestion list */
            if (HIWORD(wp) == CBN_SELENDOK) ac_picked = 1;
            if (HIWORD(wp) == CBN_SELENDCANCEL) ac_picked = 0;
            if (HIWORD(wp) == CBN_DROPDOWN && ac_dropped) return 0;
            if (HIWORD(wp) == CBN_CLOSEUP && ac_dropped) {   /* suggestions: only a click opens one */
                ac_dropped = 0;
                if (ac_picked) PostMessageA(w, WM_APP + 0x42, 0, 0);
                ac_picked = 0;
                return 0;
            }
            if (HIWORD(wp) == CBN_DROPDOWN) {                /* history as the drop-down list */
                int i;
                char cur[URL_MAX];
                GetWindowTextA(g_app.addr, cur, sizeof cur);
                SendMessageA(g_app.addr_cb, CB_RESETCONTENT, 0, 0);
                for (i = 0; i < SB_MRU && prefs_mru(i); i++)     /* last 20 addresses */
                    SendMessageA(g_app.addr_cb, CB_ADDSTRING, 0, (LPARAM)prefs_mru(i));
                if (!prefs_mru(0))
                    for (i = g_app.hist_n - 1; i >= 0; i--)
                        if (g_app.hist[i]) SendMessageA(g_app.addr_cb, CB_ADDSTRING, 0, (LPARAM)g_app.hist[i]);
                SetWindowTextA(g_app.addr, cur);
            } else if (HIWORD(wp) == CBN_CLOSEUP) {
                PostMessageA(w, WM_APP + 0x42, 0, 0);       /* selection settles after close-up */
            }
            return 0;
        }
        if (LOWORD(wp) == IDC_GOBTN) { app_command(CMD_GO); return 0; }
        if (LOWORD(wp) == IDC_ADDR) return 0;
        if (HIWORD(wp) == 0 || HIWORD(wp) == 1) app_command(LOWORD(wp));   /* menu / accelerator */
        return 0;
    case WM_MOUSEWHEEL:
        return SendMessageA(g_app.view, msg, wp, lp);
    case WM_QUERYNEWPALETTE:                           /* 256-colour displays */
    case WM_PALETTECHANGED:
        if (!app_pal || (msg == WM_PALETTECHANGED && (HWND)wp == w)) break;
        {
            HDC dc = GetDC(w);
            HPALETTE op = SelectPalette(dc, app_pal, FALSE);
            UINT changed = RealizePalette(dc);
            SelectPalette(dc, op, FALSE);
            ReleaseDC(w, dc);
            if (changed) InvalidateRect(g_app.view, NULL, FALSE);
            return changed ? TRUE : FALSE;
        }
    case WM_ACTIVATE: {                                /* give the focus back where it was */
        static HWND last_focus;
        if (LOWORD(wp) == WA_INACTIVE) { last_focus = GetFocus(); return 0; }
        if (last_focus && IsWindow(last_focus) && IsChild(w, last_focus) && IsWindowVisible(last_focus))
            SetFocus(last_focus);
        else SetFocus(g_app.view);
        return 0;
    }
    case WM_CLOSE:
        if (dl_active() && MessageBoxA(w, T("Ci sono download in corso: chiudendo NotZilla 98 si interrompono. Uscire comunque?"),
                                       SB_APPNAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */

/* Release every GDI object we created (fonts, palette, icon, back buffer,
 * chrome bitmaps). Called once at exit; nothing is created per page. */
void ui_shutdown(void)
{
    int i, u;
    back_free();
    chrome_shutdown();
    fc_free();
    for (i = 0; i < F_COUNT; i++)
        for (u = 0; u < 2; u++)
            if (fonts[i][u]) { DeleteObject(fonts[i][u]); fonts[i][u] = NULL; }
    if (app_pal) { DeleteObject(app_pal); app_pal = NULL; }
    if (small_icon) { DestroyIcon(small_icon); small_icon = NULL; }
    free(runs); runs = NULL; nruns = cap_runs = 0;
}

int ui_init(HINSTANCE inst, int show)
{
    WNDCLASSA wc;
    WNDCLASSEXA wcx;
    RECT work;
    int ww, wh;
    HWND w;
    create_fonts();
    app_pal = img_create_palette();
    if (!chrome_init(inst)) return 0;

    /* main class: 32x32 icon for Alt+Tab, 16x16 for title bar and taskbar,
     * both taken from the multi-format resource (16 and 256 colours) */
    memset(&wcx, 0, sizeof wcx);
    wcx.cbSize = sizeof wcx;
    wcx.hInstance = inst;
    wcx.hCursor = LoadCursor(NULL, IDC_ARROW);
    wcx.lpfnWndProc = main_proc;
    wcx.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wcx.hIcon = LoadIconA(inst, MAKEINTRESOURCE(IDI_APP));
    wcx.hIconSm = (HICON)LoadImageA(inst, MAKEINTRESOURCE(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcx.lpszClassName = "NZMain";
    if (!RegisterClassExA(&wcx)) return 0;
    small_icon = wcx.hIconSm;

    memset(&wc, 0, sizeof wc);
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpfnWndProc = view_proc;
    wc.style = CS_DBLCLKS;
    wc.lpszClassName = "SBView";
    if (!RegisterClassA(&wc)) return 0;

    wc.lpfnWndProc = qr_proc;
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = "SBQr";
    if (!RegisterClassA(&wc)) return 0;

    /* fit an 800x600 desktop minus the taskbar */
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    ww = work.right - work.left; if (ww > 800) ww = 800;
    wh = work.bottom - work.top; if (wh > 600) wh = 600;
    menu_bar = build_menus();
    w = CreateWindowA("NZMain", SB_FULLNAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                      work.left, work.top, ww, wh, NULL, menu_bar, inst, NULL);
    if (!w) return 0;
    ShowWindow(w, show);
    UpdateWindow(w);
    return 1;
}

void ui_set_address(const char *url)
{
    SetWindowTextA(g_app.addr, url);
}

void ui_update_buttons(void)
{
    chrome_refresh();
}

void ui_update_status(void)
{
    chrome_refresh();
}

const char *ui_hover_url(void) { return hover_url; }
size_t ui_layout_bytes(void) { return (size_t)cap_runs * sizeof(run_t); }

void ui_page_progress(void)
{
    char title[300];
    const char *t = sp_title(g_app.parser);
    relayout();                               /* scroll position is kept */
    if (*t) {
        snprintf(title, sizeof title, "%s - " SB_APPNAME, t);
        SetWindowTextA(g_app.main, title);
    }
    chrome_refresh();
}

void ui_relayout(void)
{
    relayout();
    chrome_refresh();
}

int ui_get_scroll(void) { return scroll_y; }
void ui_set_scroll(int y) { scroll_to(y); }

void ui_page_changed(void)
{
    char title[300];
    const char *t = sp_title(g_app.parser);
    hover_link = 0; hover_url[0] = 0;
    scroll_y = 0;
    relayout();
    if (*t) snprintf(title, sizeof title, "%s - " SB_APPNAME, t);
    else    snprintf(title, sizeof title, "%s", SB_FULLNAME);
    SetWindowTextA(g_app.main, title);
    ui_set_address(g_app.url);
    ui_update_buttons();
}

/* ------------------------------------------------------------------ */
/* Language                                                            */
/* ------------------------------------------------------------------ */
void ui_language_changed(void)
{
    HMENU old = menu_bar;
    RECT r;
    menu_bar = build_menus();
    SetMenu(g_app.main, menu_bar);
    if (old) DestroyMenu(old);
    if (g_app.go_btn) SetWindowTextA(g_app.go_btn, T("VAI!"));
    tabs_relabel();
    GetClientRect(g_app.main, &r);                 /* toolbar widths depend on the labels */
    SendMessageA(g_app.main, WM_SIZE, SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
    RedrawWindow(g_app.main, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

/* first start: four big buttons, the one of the Windows language has the focus */
static int lang_choice = -1;

static LRESULT CALLBACK lang_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) >= 1 && LOWORD(wp) <= LANG_COUNT) { lang_choice = LOWORD(wp) - 1; DestroyWindow(w); }
        return 0;
    case WM_CLOSE:
        DestroyWindow(w);
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

int ui_choose_language(HINSTANCE inst, int def)
{
    static const char *const names[LANG_COUNT] = { "Italiano", "English", "Deutsch", "Espa\xF1ol" };
    WNDCLASSA wc;
    HWND w, b[LANG_COUNT], t;
    HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    RECT work;
    MSG m;
    int i, ww = 300, wh = 230;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = lang_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(IDI_APP));
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "NZLang";
    RegisterClassA(&wc);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    w = CreateWindowA("NZLang", "NotZilla 98", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                      work.left + (work.right - work.left - ww) / 2, work.top + (work.bottom - work.top - wh) / 2,
                      ww, wh, NULL, NULL, inst, NULL);
    if (!w) return def;
    t = CreateWindowA("STATIC", "Scegli la lingua / Choose your language\r\nSprache w\xE4hlen / Elige el idioma",
                      WS_CHILD | WS_VISIBLE | SS_CENTER, 10, 10, ww - 26, 34, w, NULL, inst, NULL);
    SendMessageA(t, WM_SETFONT, (WPARAM)f, 0);
    for (i = 0; i < LANG_COUNT; i++) {
        b[i] = CreateWindowA("BUTTON", names[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             (i == def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                             60, 52 + i * 34, ww - 126, 28, w, (HMENU)(INT_PTR)(i + 1), inst, NULL);
        SendMessageA(b[i], WM_SETFONT, (WPARAM)f, 0);
    }
    SetFocus(b[def >= 0 && def < LANG_COUNT ? def : 0]);
    lang_choice = -1;
    while (IsWindow(w) && GetMessageA(&m, NULL, 0, 0) > 0)
        if (!IsDialogMessageA(w, &m)) { TranslateMessage(&m); DispatchMessageA(&m); }
    return lang_choice >= 0 ? lang_choice : def;
}
