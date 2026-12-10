/*
 * ui_forms.c - NotZilla 98: page forms with real Win32 controls
 *
 * The layout reserves a box for every <input>, <select>, <textarea> and
 * <button>; here each box becomes a standard EDIT / BUTTON / COMBOBOX child
 * of the page view (Win95 USER controls: typing, caret, clipboard, Ctrl+C/V,
 * right-click menu all come for free). At most FORMS_MAX controls per page
 * (the Win9x USER heap is small); further fields stay painted only.
 *
 * Controls survive the progressive relayouts while a page is loading (they
 * are matched by token index), so typing is never lost. Submitting builds an
 * application/x-www-form-urlencoded string from the tokens of the form
 * (hidden fields included) and the current control values, converted to
 * UTF-8 when the page is UTF-8. GET navigates, POST goes through app_post().
 * Nothing is ever submitted by itself: only Enter in a field or a click.
 */
#include "app.h"
#include "url.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#define FORMS_MAX 64
#define BODY_MAX  (8 * 1024)

typedef struct {
    HWND     w;
    uint32_t tok, off;           /* token index + pool offset (identity check) */
    int      kind;               /* SPI_* */
    int      x, y, cx, cy;       /* document coordinates */
    int      placed;
    WNDPROC  old;
} fctl;

static fctl     ctl[FORMS_MAX];
static int      nctl;
static struct { uint32_t tok; int x, y, cx, cy; } place[FORMS_MAX];
static int      nplace;
static unsigned last_serial = 0xFFFFFFFFu;
static int      cur_scroll, cur_view_h;
static HWND     view_w;

/* ------------------------------------------------------------------ */
static const char *tok_name(const sp_token *t) { return sp_pool(g_app.parser) + t->off; }
static const char *tok_value(const sp_token *t) { const char *n = tok_name(t); return n + strlen(n) + 1; }
static const char *tok_label(const sp_token *t)
{
    const char *v = tok_value(t), *l = v + strlen(v) + 1;
    return (uint32_t)(l - tok_name(t)) <= t->len ? l : "";
}

static const sp_token *token_at(uint32_t i)
{
    uint32_t n;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    return i < n ? &t[i] : NULL;
}

static int find_ctl(HWND w)
{
    int i;
    for (i = 0; i < nctl; i++) if (ctl[i].w == w) return i;
    return -1;
}

static int find_tok(uint32_t tok)
{
    int i;
    for (i = 0; i < nctl; i++) if (ctl[i].tok == tok) return i;
    return -1;
}

/* option i of a <select> list: "<sel>value\tlabel\n..." */
static int option_get(const char *list, int idx, char *val, size_t vcap, char *lab, size_t lcap, int *selected)
{
    int i = 0;
    const char *p = list;
    while (*p) {
        const char *e = strchr(p, '\n'), *tab;
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (i == idx) {
            tab = (const char *)memchr(p, '\t', n);
            if (!tab || n < 1) return 0;
            if (selected) *selected = p[0] == '1';
            if (val) { size_t k = (size_t)(tab - p - 1); if (k >= vcap) k = vcap - 1; memcpy(val, p + 1, k); val[k] = 0; }
            if (lab) { size_t k = n - (size_t)(tab + 1 - p); if (k >= lcap) k = lcap - 1; memcpy(lab, tab + 1, k); lab[k] = 0; }
            return 1;
        }
        i++;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int forms_select_width(HDC dc, const char *list)
{
    char lab[100];
    int i, w = 60;
    for (i = 0; i < 100 && option_get(list, i, NULL, 0, lab, sizeof lab, NULL); i++) {
        SIZE sz;
        GetTextExtentPoint32A(dc, lab, (int)strlen(lab), &sz);
        if (sz.cx > w) w = sz.cx;
    }
    w += GetSystemMetrics(SM_CXVSCROLL) + 12;
    return w > 320 ? 320 : w;
}

/* ------------------------------------------------------------------ */
/* Keyboard inside a control: Enter submits, Tab moves between fields  */
/* ------------------------------------------------------------------ */
static void submit(int ci, int by_button);

/* Submitting replaces the page and destroys the controls: never do it
 * inside the control's own message handler, post it to the view first. */
static struct { uint32_t tok; int by_button; unsigned serial; int pending; } later;

static void submit_later(int ci, int by_button)
{
    later.tok = ctl[ci].tok; later.by_button = by_button;
    later.serial = last_serial; later.pending = 1;
    PostMessageA(view_w, WM_FORM_SUBMIT, 0, 0);
}

void forms_submit_posted(void)
{
    int ci;
    if (!later.pending) return;
    later.pending = 0;
    if (later.serial != last_serial || (ci = find_tok(later.tok)) < 0) return;   /* page changed meanwhile */
    submit(ci, later.by_button);
}

static void focus_step(int ci, int dir)
{
    int i, k;
    for (k = 1; k <= nctl; k++) {
        i = (ci + dir * k + nctl * 2) % nctl;
        if (IsWindowEnabled(ctl[i].w)) { SetFocus(ctl[i].w); return; }
    }
}

static LRESULT CALLBACK ctl_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    int ci = find_ctl(w);
    WNDPROC old;
    if (ci < 0) return DefWindowProcA(w, msg, wp, lp);
    old = ctl[ci].old;
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_TAB) { focus_step(ci, (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1); return 0; }
        if (wp == VK_RETURN) {
            if (ctl[ci].kind == SPI_TEXTAREA) break;
            if (ctl[ci].kind == SPI_SUBMIT) { submit_later(ci, 1); return 0; }
            if (ctl[ci].kind == SPI_SELECT && SendMessageA(w, CB_GETDROPPEDSTATE, 0, 0)) break;
            submit_later(ci, 0);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == '\t') return 0;
        if ((wp == '\r' || wp == '\n') && ctl[ci].kind != SPI_TEXTAREA) return 0;   /* no beep */
        break;
    case WM_SETFOCUS:
        ui_scroll_into_view(ctl[ci].y, ctl[ci].cy);
        break;
    case WM_MOUSEWHEEL:
        if (ctl[ci].kind != SPI_TEXTAREA && ctl[ci].kind != SPI_SELECT)
            return SendMessageA(view_w, msg, wp, lp);
        break;
    }
    return CallWindowProcA(old, w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Layout hooks                                                        */
/* ------------------------------------------------------------------ */
void forms_layout_begin(void) { nplace = 0; }

int forms_place(uint32_t tok, int x, int y, int cx, int cy)
{
    if (nplace >= FORMS_MAX) return 0;
    place[nplace].tok = tok; place[nplace].x = x; place[nplace].y = y;
    place[nplace].cx = cx; place[nplace].cy = cy;
    nplace++;
    return 1;
}

static void destroy_ctl(int i)
{
    if (ctl[i].w) {
        if (GetFocus() == ctl[i].w) SetFocus(view_w);
        DestroyWindow(ctl[i].w);
    }
    ctl[i].w = NULL;
}

void forms_destroy(void)
{
    int i;
    for (i = 0; i < nctl; i++) destroy_ctl(i);
    nctl = 0;
}

static HWND create_ctl(HWND view, HFONT font, const sp_token *t, int x, int y, int cx, int cy)
{
    const char *cls = "EDIT", *text = tok_value(t);
    DWORD st = WS_CHILD | WS_TABSTOP, ex = 0;
    HWND w;
    int extra_h = 0;
    switch (t->aux) {
    case SPI_PASSWORD: st |= ES_PASSWORD | ES_AUTOHSCROLL; ex = WS_EX_CLIENTEDGE; break;
    case SPI_TEXTAREA: st |= ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | WS_VSCROLL; ex = WS_EX_CLIENTEDGE; break;
    case SPI_SUBMIT: case SPI_BUTTON:
        cls = "BUTTON"; st |= BS_PUSHBUTTON;
        text = *tok_label(t) ? tok_label(t) : *text ? text : (t->aux == SPI_SUBMIT ? "Invia" : "Pulsante");
        break;
    case SPI_CHECKBOX: cls = "BUTTON"; st |= BS_AUTOCHECKBOX; text = ""; break;
    case SPI_RADIO:    cls = "BUTTON"; st |= BS_RADIOBUTTON; text = ""; break;
    case SPI_SELECT:   cls = "COMBOBOX"; st |= CBS_DROPDOWNLIST | WS_VSCROLL; text = ""; extra_h = 200; break;
    default:           st |= ES_AUTOHSCROLL; ex = WS_EX_CLIENTEDGE; break;
    }
    w = CreateWindowExA(ex, cls, text, st, x, y, cx, cy + extra_h, view, (HMENU)3000, g_app.inst, NULL);
    if (!w) return NULL;
    SendMessageA(w, WM_SETFONT, (WPARAM)font, 0);
    if (!strcmp(cls, "EDIT")) SendMessageA(w, EM_LIMITTEXT, t->aux == SPI_TEXTAREA ? 4000 : 500, 0);
    if ((t->aux == SPI_CHECKBOX || t->aux == SPI_RADIO) && (t->flags & SPF_CHECKED))
        SendMessageA(w, BM_SETCHECK, BST_CHECKED, 0);
    if (t->aux == SPI_SELECT) {
        char lab[100];
        int i, sel = 0, s;
        for (i = 0; i < 100 && option_get(text = tok_value(t), i, NULL, 0, lab, sizeof lab, &s); i++) {
            SendMessageA(w, CB_ADDSTRING, 0, (LPARAM)lab);
            if (s) sel = i;
        }
        SendMessageA(w, CB_SETCURSEL, (WPARAM)sel, 0);
    }
    if ((t->flags & SPF_DISABLED) || t->aux == SPI_BUTTON) EnableWindow(w, FALSE);
    return w;
}

void forms_scroll(int scroll_y, int view_h)
{
    int i;
    cur_scroll = scroll_y; cur_view_h = view_h;
    for (i = 0; i < nctl; i++) {
        int sy = ctl[i].y - scroll_y;
        int vis = sy + ctl[i].cy > 0 && sy < view_h;
        int extra = ctl[i].kind == SPI_SELECT ? 200 : 0;
        SetWindowPos(ctl[i].w, NULL, ctl[i].x, sy, ctl[i].cx, ctl[i].cy + extra,
                     SWP_NOZORDER | SWP_NOACTIVATE | (vis ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
}

void forms_layout_end(HWND view, HFONT font, unsigned serial, int scroll_y, int view_h)
{
    int i, j;
    view_w = view;
    if (serial != last_serial) { forms_destroy(); last_serial = serial; }
    for (i = 0; i < nctl; i++) ctl[i].placed = 0;
    for (j = 0; j < nplace; j++) {
        const sp_token *t = token_at(place[j].tok);
        if (!t || t->type != TOK_INPUT) continue;
        i = find_tok(place[j].tok);
        if (i >= 0 && (ctl[i].off != t->off || ctl[i].kind != t->aux)) { destroy_ctl(i); ctl[i].tok = 0xFFFFFFFFu; i = -1; }
        if (i < 0) {
            HWND w;
            if (nctl >= FORMS_MAX) continue;
            w = create_ctl(view, font, t, place[j].x, place[j].y - scroll_y, place[j].cx, place[j].cy);
            if (!w) continue;
            i = nctl++;
            ctl[i].w = w; ctl[i].tok = place[j].tok; ctl[i].off = t->off; ctl[i].kind = t->aux;
            ctl[i].old = (WNDPROC)(LONG_PTR)SetWindowLongA(w, GWL_WNDPROC, (LONG)(LONG_PTR)ctl_proc);
        }
        ctl[i].x = place[j].x; ctl[i].y = place[j].y; ctl[i].cx = place[j].cx; ctl[i].cy = place[j].cy;
        ctl[i].placed = 1;
    }
    for (i = j = 0; i < nctl; i++) {              /* drop controls whose token vanished */
        if (!ctl[i].placed) { destroy_ctl(i); continue; }
        ctl[j++] = ctl[i];
    }
    nctl = j;
    forms_scroll(scroll_y, view_h);
}

int forms_has_focus(void)
{
    HWND f = GetFocus();
    return f && find_ctl(f) >= 0;
}

/* Tab pressed in the page view: first (or last) field */
int forms_focus_first(int dir)
{
    if (!nctl) return 0;
    focus_step(dir > 0 ? nctl - 1 : 0, dir);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Submission                                                          */
/* ------------------------------------------------------------------ */
static const unsigned short cp1252_hi[32] = {
    0x20AC,0x81,0x201A,0x192,0x201E,0x2026,0x2020,0x2021,0x2C6,0x2030,0x160,0x2039,0x152,0x8D,0x17D,0x8F,
    0x90,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x2DC,0x2122,0x161,0x203A,0x153,0x9D,0x17E,0x178 };

static char  body[BODY_MAX];
static size_t nbody;
static int   body_full;

static void put_byte_enc(unsigned char c)
{
    static const char hex[] = "0123456789ABCDEF";
    if (nbody + 4 >= sizeof body) { body_full = 1; return; }
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '*') body[nbody++] = (char)c;
    else if (c == ' ') body[nbody++] = '+';
    else { body[nbody++] = '%'; body[nbody++] = hex[c >> 4]; body[nbody++] = hex[c & 15]; }
    body[nbody] = 0;
}

static void put_enc(const char *s, int utf8)
{
    for (; *s; s++) {
        unsigned c = (unsigned char)*s;
        if (c < 0x80 || !utf8) { put_byte_enc((unsigned char)c); continue; }
        if (c < 0xA0) c = cp1252_hi[c - 0x80];
        if (c < 0x800) { put_byte_enc((unsigned char)(0xC0 | (c >> 6))); put_byte_enc((unsigned char)(0x80 | (c & 63))); }
        else {
            put_byte_enc((unsigned char)(0xE0 | (c >> 12)));
            put_byte_enc((unsigned char)(0x80 | ((c >> 6) & 63)));
            put_byte_enc((unsigned char)(0x80 | (c & 63)));
        }
    }
}

static void put_pair(const char *name, const char *val, int utf8)
{
    if (nbody && nbody + 1 < sizeof body) body[nbody++] = '&';
    put_enc(name, utf8);
    if (nbody + 1 < sizeof body) body[nbody++] = '=';
    body[nbody] = 0;
    put_enc(val, utf8);
}

/* index of the TOK_FORM that encloses token i, or -1 */
static long form_of(uint32_t i)
{
    uint32_t n;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    while (i-- > 0) {
        if (t[i].type == TOK_FORM) return (long)i;
        if (t[i].type == TOK_FORM_END) return -1;
    }
    return -1;
}

static void submit(int ci, int by_button)
{
    uint32_t n, i;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    long f = form_of(ctl[ci].tok);
    int utf8 = sp_is_utf8(g_app.parser), has_password = 0, post;
    char action[URL_MAX], url[URL_MAX], *q;
    uint32_t nl;
    const sp_link *links = sp_links(g_app.parser, &nl);

    if (f < 0) { MessageBeep(MB_OK); return; }   /* field outside any form */
    nbody = 0; body[0] = 0; body_full = 0;
    for (i = (uint32_t)f + 1; i < n && t[i].type != TOK_FORM_END && t[i].type != TOK_FORM; i++) {
        const sp_token *k = &t[i];
        const char *name, *val;
        int c;
        char buf[4001];
        if (k->type != TOK_INPUT) continue;
        name = tok_name(k); val = tok_value(k);
        if (!*name || (k->flags & SPF_DISABLED)) continue;
        c = find_tok(i);
        switch (k->aux) {
        case SPI_HIDDEN:
            put_pair(name, val, utf8);
            break;
        case SPI_CHECKBOX: case SPI_RADIO:
            if (c >= 0 ? SendMessageA(ctl[c].w, BM_GETCHECK, 0, 0) == BST_CHECKED : (k->flags & SPF_CHECKED) != 0)
                put_pair(name, val, utf8);
            break;
        case SPI_SELECT: {
            int idx = -1, s, j;
            if (c >= 0) idx = (int)SendMessageA(ctl[c].w, CB_GETCURSEL, 0, 0);
            if (idx < 0) for (j = 0, idx = 0; option_get(val, j, NULL, 0, NULL, 0, &s); j++) if (s) { idx = j; break; }
            if (option_get(val, idx, buf, sizeof buf, NULL, 0, NULL)) put_pair(name, buf, utf8);
            break;
        }
        case SPI_SUBMIT:
            if (by_button && c == ci) put_pair(name, val, utf8);
            break;
        case SPI_BUTTON:
            break;
        default:                                      /* text, search, password, textarea */
            if (c >= 0) { GetWindowTextA(ctl[c].w, buf, sizeof buf); val = buf; }
            if (k->aux == SPI_PASSWORD && *val) has_password = 1;
            put_pair(name, val, utf8);
            break;
        }
    }
    if (body_full) {
        MessageBoxA(g_app.main, T("Il modulo contiene troppi dati per essere inviato."), SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }

    /* action URL: empty = this page */
    action[0] = 0;
    if (t[f].aux >= 1 && t[f].aux <= nl && sp_pool(g_app.parser)[links[t[f].aux - 1].off])
        app_link_url(t[f].aux, action, sizeof action);
    if (!action[0]) snprintf(action, sizeof action, "%s", g_app.url);
    if (strncmp(action, "http://", 7) && strncmp(action, "https://", 8) && strncmp(action, "about:", 6)) {
        MessageBoxA(g_app.main, T("Questo modulo invia i dati a un indirizzo non supportato."), SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }
    if (has_password && !strncmp(action, "http://", 7) &&
        MessageBoxA(g_app.main, T("Questo modulo invia una password SENZA cifratura (http://).\n"
                    "Chiunque sulla rete potrebbe leggerla. Inviare comunque?"),
                    SB_APPNAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;

    post = (t[f].flags & SPF_POST) != 0;
    if ((q = strchr(action, '#')) != NULL) *q = 0;
    if (post) {
        app_post(action, body);
        return;
    }
    if ((q = strchr(action, '?')) != NULL) *q = 0;      /* GET replaces the query */
    if (strlen(action) + 1 + nbody >= sizeof url) {
        MessageBoxA(g_app.main, T("Il modulo contiene troppi dati per essere inviato."), SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }
    snprintf(url, sizeof url, "%s?%s", action, body);
    app_navigate(url, 1);
}

/* WM_COMMAND from a child control of the view; 1 if handled */
int forms_command(WPARAM wp, LPARAM lp)
{
    int ci = find_ctl((HWND)lp), i;
    long f;
    if (ci < 0) return 0;
    if (HIWORD(wp) != BN_CLICKED) return 1;
    if (ctl[ci].kind == SPI_SUBMIT) { submit_later(ci, 1); return 1; }
    if (ctl[ci].kind == SPI_RADIO) {                  /* one choice per name in the form */
        const sp_token *me = token_at(ctl[ci].tok);
        f = form_of(ctl[ci].tok);
        for (i = 0; i < nctl && me; i++) {
            const sp_token *o = token_at(ctl[i].tok);
            if (ctl[i].kind != SPI_RADIO || !o) continue;
            if (form_of(ctl[i].tok) != f || strcmp(tok_name(o), tok_name(me))) continue;
            SendMessageA(ctl[i].w, BM_SETCHECK, i == ci ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    }
    return 1;
}
