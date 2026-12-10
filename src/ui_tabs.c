/*
 * ui_tabs.c - schede (tabs), a Firefox-style tab strip drawn by hand
 *
 * Own window class (no SysTabControl32), so it looks the same on Win98 and
 * Win11: each tab has a page icon (a small spinner while it loads), the
 * title, and its own close box; the active tab is white, bold, with a navy
 * stripe on top, joined to the page below; "+" sits after the last tab.
 * Mouse: click = select, middle click or the "x" = close, drag = move the
 * tab, double click on the empty strip = new tab, right click = menu.
 *
 * Only the active tab keeps a parsed page in memory: a background tab keeps
 * its history and scroll position and is loaded when it is selected (a
 * Pentium II with 32-64 MB cannot hold a dozen parsed pages plus pictures).
 * Links opened "in background" therefore cost only their address.
 */
#include "app.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *hist[SB_HISTORY];
    int   hist_n, hist_pos, scroll;
    char  title[96];
    int   fresh;                 /* opened in background, never shown yet */
} tab_t;

#define TAB_MAXW   190
#define TAB_MINW   34
#define PLUS_W     26
#define CLOSED_MAX 8
#define T_SPIN     1
#define T_LEAVE    2

static tab_t   tabs[SB_MAX_TABS];
static int     ntabs = 1, cur;
static HWND    tab_wnd;
static HFONT   f_norm, f_bold;
static int     restore_y = -1;
static int     hover = -1, hover_x = 0, hover_plus = 0, press_x = -1;
static int     drag = -1, drag_x0, dragging;
static int     spin, spin_on;
static char   *closed[CLOSED_MAX];
static int     nclosed;

static char *dup_s(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void free_hist(char **h, int n)
{
    int k;
    for (k = 0; k < n && k < SB_HISTORY; k++) { free(h[k]); h[k] = NULL; }
}

/* address shown by tab i (the live one is in g_app) */
static const char *tab_url(int i)
{
    if (i == cur) return g_app.url;
    if (tabs[i].hist_n > 0 && tabs[i].hist[tabs[i].hist_pos]) return tabs[i].hist[tabs[i].hist_pos];
    return "";
}

/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */
static int tab_w(void)
{
    RECT rc;
    int w;
    GetClientRect(tab_wnd, &rc);
    w = (rc.right - 4 - PLUS_W - 4) / (ntabs ? ntabs : 1);
    if (w > TAB_MAXW) w = TAB_MAXW;
    if (w < TAB_MINW) w = TAB_MINW;
    return w;
}

static void tab_rect(int i, RECT *r)
{
    int w = tab_w();
    r->left = 2 + i * w; r->right = r->left + w - 1;
    r->top = 3; r->bottom = TABS_H;
}

static void plus_rect(RECT *r)
{
    int w = tab_w();
    r->left = 2 + ntabs * w + 3; r->right = r->left + PLUS_W - 4;
    r->top = 6; r->bottom = TABS_H - 3;
}

static int has_x(const RECT *t) { return t->right - t->left > 50; }

static void close_rect(const RECT *t, RECT *c)
{
    c->right = t->right - 4; c->left = c->right - 13;
    c->top = (t->top + t->bottom) / 2 - 6; c->bottom = c->top + 13;
}

/* tab index under (x, y), -1 = none; *on_close = over its "x" */
static int hit(int x, int y, int *on_close)
{
    RECT r, c;
    int i;
    POINT p;
    p.x = x; p.y = y;
    if (on_close) *on_close = 0;
    for (i = 0; i < ntabs; i++) {
        tab_rect(i, &r);
        if (PtInRect(&r, p)) {
            close_rect(&r, &c);
            if (on_close && has_x(&r) && PtInRect(&c, p)) *on_close = 1;
            return i;
        }
    }
    return -1;
}

static int hit_plus(int x, int y)
{
    RECT r;
    POINT p;
    p.x = x; p.y = y;
    plus_rect(&r);
    return PtInRect(&r, p);
}

/* ------------------------------------------------------------------ */
/* Painting (only VGA / system-palette colours: fine in 16 and 256)    */
/* ------------------------------------------------------------------ */
static void line(HDC dc, int x0, int y0, int x1, int y1)
{
    MoveToEx(dc, x0, y0, NULL);
    LineTo(dc, x1, y1);
}

static void fill(HDC dc, int l, int t, int r, int b, COLORREF c)
{
    RECT d;
    HBRUSH br = CreateSolidBrush(c);
    SetRect(&d, l, t, r, b);
    FillRect(dc, &d, br);
    DeleteObject(br);
}

/* small page glyph (16x16 cell at x, y) or the loading spinner */
static void draw_icon(HDC dc, int x, int y, int loading, int dim)
{
    HPEN p;
    HGDIOBJ op;
    if (loading) {
        static const int dx[8] = { 0, 4, 6, 4, 0, -4, -6, -4 };
        static const int dy[8] = { -6, -4, 0, 4, 6, 4, 0, -4 };
        int k;
        for (k = 0; k < 8; k++) {
            int age = (spin - k + 8) % 8;
            COLORREF c = age == 0 ? RGB(0, 0, 128) : age < 3 ? RGB(0, 0, 255) : RGB(192, 192, 192);
            fill(dc, x + 7 + dx[k] - 1, y + 7 + dy[k] - 1, x + 7 + dx[k] + 2, y + 7 + dy[k] + 2, c);
        }
        return;
    }
    fill(dc, x + 3, y + 1, x + 13, y + 15, RGB(255, 255, 255));
    p = CreatePen(PS_SOLID, 1, dim ? RGB(128, 128, 128) : RGB(0, 0, 0));
    op = SelectObject(dc, p);
    line(dc, x + 3, y + 1, x + 10, y + 1);              /* outline, folded corner */
    line(dc, x + 10, y + 1, x + 13, y + 4);
    line(dc, x + 13, y + 4, x + 13, y + 15);
    line(dc, x + 13, y + 15, x + 3, y + 15);
    line(dc, x + 3, y + 15, x + 3, y + 1);
    line(dc, x + 10, y + 1, x + 10, y + 4);
    line(dc, x + 10, y + 4, x + 13, y + 4);
    SelectObject(dc, op);
    DeleteObject(p);
    p = CreatePen(PS_SOLID, 1, dim ? RGB(192, 192, 192) : RGB(0, 0, 128));
    op = SelectObject(dc, p);
    line(dc, x + 5, y + 6, x + 11, y + 6);              /* text lines */
    line(dc, x + 5, y + 8, x + 11, y + 8);
    line(dc, x + 5, y + 10, x + 11, y + 10);
    line(dc, x + 5, y + 12, x + 9, y + 12);
    SelectObject(dc, op);
    DeleteObject(p);
}

static void draw_x(HDC dc, const RECT *c, int hot, int pressed)
{
    HPEN p;
    HGDIOBJ op;
    int cx = (c->left + c->right) / 2, cy = (c->top + c->bottom) / 2;
    if (hot) fill(dc, c->left, c->top, c->right, c->bottom, pressed ? RGB(128, 0, 0) : RGB(192, 0, 0));
    p = CreatePen(PS_SOLID, 1, hot ? RGB(255, 255, 255) : RGB(64, 64, 64));
    op = SelectObject(dc, p);
    line(dc, cx - 3, cy - 3, cx + 4, cy + 4);
    line(dc, cx - 2, cy - 3, cx + 4, cy + 3);
    line(dc, cx + 3, cy - 3, cx - 4, cy + 4);
    line(dc, cx + 2, cy - 3, cx - 4, cy + 3);
    SelectObject(dc, op);
    DeleteObject(p);
}

static void paint(HDC dc, const RECT *all)
{
    HPEN shadow = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DSHADOW));
    HPEN dark = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DDKSHADOW));
    HPEN light = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DHILIGHT));
    HPEN thick = CreatePen(PS_SOLID, 2, RGB(0, 0, 0));
    HBRUSH strip = CreateSolidBrush(RGB(128, 128, 128));
    HBRUSH face = GetSysColorBrush(COLOR_3DFACE);
    HBRUSH hotb = CreateSolidBrush(RGB(224, 224, 224));
    HGDIOBJ op, of;
    RECT r, c;
    int i;

    FillRect(dc, all, strip);
    op = SelectObject(dc, shadow);
    of = SelectObject(dc, f_norm);
    SetBkMode(dc, TRANSPARENT);

    for (i = 0; i < ntabs; i++) {
        int act = i == cur, hot = i == hover && !act;
        RECT t;
        const char *title = tabs[i].title[0] ? tabs[i].title : T("Nuova scheda");
        tab_rect(i, &r);
        if (!act) { r.top += 2; r.bottom -= 1; }
        FillRect(dc, &r, act ? (HBRUSH)GetStockObject(WHITE_BRUSH) : hot ? hotb : face);
        SelectObject(dc, act ? dark : shadow);
        line(dc, r.left, r.bottom, r.left, r.top);
        line(dc, r.left, r.top, r.right, r.top);
        line(dc, r.right, r.top, r.right, r.bottom);
        if (act) {
            fill(dc, r.left + 1, r.top + 1, r.right, r.top + 4, RGB(0, 0, 128));   /* navy stripe */
        } else {
            SelectObject(dc, light);
            line(dc, r.left + 1, r.bottom - 1, r.left + 1, r.top + 1);
            line(dc, r.left + 1, r.top + 1, r.right - 1, r.top + 1);
        }
        draw_icon(dc, r.left + 4, (r.top + r.bottom) / 2 - 7 + (act ? 1 : 0), act && g_app.loading, tabs[i].fresh);
        t = r;
        t.left += 22;
        t.right -= has_x(&r) ? 20 : 2;
        if (act) t.top += 3;
        SelectObject(dc, act ? f_bold : f_norm);
        SetTextColor(dc, tabs[i].fresh ? RGB(0, 0, 128) : RGB(0, 0, 0));
        if (t.right > t.left)
            DrawTextA(dc, title, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | DT_LEFT);
        if (has_x(&r)) {
            close_rect(&r, &c);
            if (act) OffsetRect(&c, 0, 1);
            draw_x(dc, &c, i == hover && hover_x, press_x == i);
        }
    }
    /* "+" button */
    plus_rect(&r);
    FillRect(dc, &r, hover_plus ? hotb : face);
    SelectObject(dc, light);
    line(dc, r.left, r.bottom - 1, r.left, r.top);
    line(dc, r.left, r.top, r.right - 1, r.top);
    SelectObject(dc, dark);
    line(dc, r.right - 1, r.top, r.right - 1, r.bottom - 1);
    line(dc, r.right - 1, r.bottom - 1, r.left, r.bottom - 1);
    {
        int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        SelectObject(dc, thick);
        line(dc, cx - 4, cy, cx + 5, cy);
        line(dc, cx, cy - 4, cx, cy + 5);
    }
    /* the line the tabs stand on, open under the active tab */
    SelectObject(dc, dark);
    tab_rect(cur, &c);
    line(dc, all->left, all->bottom - 1, c.left, all->bottom - 1);
    line(dc, c.right + 1, all->bottom - 1, all->right, all->bottom - 1);

    SelectObject(dc, op);
    SelectObject(dc, of);
    DeleteObject(shadow); DeleteObject(dark); DeleteObject(light); DeleteObject(thick);
    DeleteObject(strip); DeleteObject(hotb);
}

static void redraw(void) { if (tab_wnd) InvalidateRect(tab_wnd, NULL, FALSE); }

/* ------------------------------------------------------------------ */
/* Tab switching                                                       */
/* ------------------------------------------------------------------ */
static void save_cur(void)
{
    tab_t *t = &tabs[cur];
    memcpy(t->hist, g_app.hist, sizeof t->hist);
    t->hist_n = g_app.hist_n; t->hist_pos = g_app.hist_pos;
    t->scroll = ui_get_scroll();
}

/* give g_app back the history of the current tab (undo save_cur) */
static void unsave_cur(void)
{
    tab_t *t = &tabs[cur];
    memcpy(g_app.hist, t->hist, sizeof g_app.hist);
    g_app.hist_n = t->hist_n; g_app.hist_pos = t->hist_pos;
    memset(t->hist, 0, sizeof t->hist);
}

/* make tab i the live one (its history goes into g_app) and show its page */
static void load_tab(int i)
{
    tab_t *t = &tabs[i];
    cur = i;
    t->fresh = 0;
    unsave_cur();
    redraw();
    if (g_app.hist_n > 0 && g_app.hist[g_app.hist_pos]) {
        restore_y = t->scroll;
        app_navigate(g_app.hist[g_app.hist_pos], 0);
    } else {
        restore_y = -1;
        app_home();
    }
    ui_update_buttons();
}

void tabs_select(int i)
{
    if (i < 0 || i >= ntabs || i == cur) return;
    save_cur();
    load_tab(i);
}

static int room(void)
{
    char m[220];
    if (ntabs < SB_MAX_TABS) return 1;
    sb_snprintf(m, sizeof m, T("Al massimo %d schede aperte: chiudine una (Ctrl+W) per aprirne un'altra."), SB_MAX_TABS);
    MessageBoxA(g_app.main, m, SB_APPNAME, MB_OK | MB_ICONINFORMATION);
    return 0;
}

/* make an empty slot at position pos (tabs after it move right) */
static void open_slot(int pos)
{
    int k;
    for (k = ntabs; k > pos; k--) tabs[k] = tabs[k - 1];
    memset(&tabs[pos], 0, sizeof tabs[pos]);
    ntabs++;
    if (cur >= pos) cur++;
}

void tabs_new(void)
{
    if (!tab_wnd || !room()) return;
    save_cur();
    open_slot(ntabs);
    load_tab(ntabs - 1);
}

/* a label for a page not loaded yet: the link text, else host/path */
static void guess_title(char *out, size_t cap, const char *url, const char *label)
{
    const char *h;
    while (label && (*label == ' ' || *label == '\t')) label++;
    if (label && *label) { sb_snprintf(out, cap, "%s", label); return; }
    h = strstr(url, "://");
    h = h ? h + 3 : url;
    if (!strncmp(h, "www.", 4)) h += 4;
    sb_snprintf(out, cap, "%s", h);
}

/* open url in a new tab right after the current one (as Firefox does);
   background = keep the current page in front, load it when selected */
void tabs_open(const char *url, const char *label, int background)
{
    int pos;
    char *u;
    if (!url || !*url) return;
    if (!tab_wnd) { app_navigate(url, 1); return; }
    if (!room()) return;
    u = dup_s(url);
    if (!u) return;
    save_cur();
    pos = cur + 1;
    while (pos < ntabs && tabs[pos].fresh) pos++;      /* after the ones opened before */
    open_slot(pos);
    tabs[pos].hist[0] = u;
    tabs[pos].hist_n = 1;
    guess_title(tabs[pos].title, sizeof tabs[pos].title, url, label);
    if (background) {
        tabs[pos].fresh = 1;
        unsave_cur();
        redraw();
    } else {
        load_tab(pos);
    }
}

static void remember_closed(const char *url)
{
    if (!url || !*url || !strncmp(url, "about:", 6)) return;
    if (nclosed == CLOSED_MAX) {
        free(closed[0]);
        memmove(closed, closed + 1, (CLOSED_MAX - 1) * sizeof *closed);
        nclosed--;
    }
    closed[nclosed] = dup_s(url);
    if (closed[nclosed]) nclosed++;
}

void tabs_close(int i)
{
    int k;
    if (!tab_wnd) return;
    if (i < 0) i = cur;
    if (i >= ntabs) return;
    remember_closed(tab_url(i));
    if (ntabs == 1) {                                  /* last tab: start again from home */
        free_hist(g_app.hist, g_app.hist_n);
        g_app.hist_n = g_app.hist_pos = 0;
        tabs[0].title[0] = 0;
        restore_y = -1;
        redraw();
        app_home();
        return;
    }
    if (i == cur) { free_hist(g_app.hist, g_app.hist_n); g_app.hist_n = g_app.hist_pos = 0; }
    else free_hist(tabs[i].hist, tabs[i].hist_n);
    for (k = i; k < ntabs - 1; k++) tabs[k] = tabs[k + 1];
    memset(&tabs[ntabs - 1], 0, sizeof tabs[0]);
    ntabs--;
    hover = -1;
    if (i == cur) load_tab(i < ntabs ? i : ntabs - 1);
    else {
        if (i < cur) cur--;
        redraw();
    }
}

void tabs_reopen(void)
{
    char *u;
    if (!nclosed || !tab_wnd || ntabs >= SB_MAX_TABS) { if (nclosed) room(); return; }
    u = closed[--nclosed];
    closed[nclosed] = NULL;
    tabs_open(u, NULL, 0);
    free(u);
}

void tabs_next(int dir)
{
    if (ntabs > 1) tabs_select((cur + dir + ntabs) % ntabs);
}

/* Ctrl+1..8 = that tab, Ctrl+9 = the last one */
void tabs_select_num(int n)
{
    if (n == 9) n = ntabs;
    if (n >= 1 && n <= ntabs) tabs_select(n - 1);
}

void tabs_set_title(const char *title)
{
    if (!tab_wnd) return;
    sb_snprintf(tabs[cur].title, sizeof tabs[cur].title, "%s", title && *title ? title : g_app.url);
    redraw();
}

/* after a page of a tab that was in the background has loaded */
void tabs_page_loaded(void)
{
    if (restore_y > 0) ui_set_scroll(restore_y);
    restore_y = -1;
}

/* the active tab started / stopped loading: spinner instead of the page icon */
void tabs_loading(int on)
{
    if (!tab_wnd) return;
    if (on && !spin_on) { SetTimer(tab_wnd, T_SPIN, 120, NULL); spin_on = 1; }
    if (!on && spin_on) { KillTimer(tab_wnd, T_SPIN); spin_on = 0; }
    redraw();
}

/* move tab a to position b */
static void move_tab(int a, int b)
{
    tab_t t;
    int k;
    if (a == b || a < 0 || b < 0 || a >= ntabs || b >= ntabs) return;
    t = tabs[a];
    if (a < b) for (k = a; k < b; k++) tabs[k] = tabs[k + 1];
    else for (k = a; k > b; k--) tabs[k] = tabs[k - 1];
    tabs[b] = t;
    if (cur == a) cur = b;
    else if (a < cur && b >= cur) cur--;
    else if (a > cur && b <= cur) cur++;
}

/* ------------------------------------------------------------------ */
/* Right-click menu on a tab                                           */
/* ------------------------------------------------------------------ */
enum { TM_NEW = 1, TM_RELOAD, TM_DUP, TM_COPY, TM_CLOSE, TM_OTHERS, TM_RIGHT, TM_REOPEN };

static void tab_menu(HWND w, int i, int x, int y)
{
    HMENU m = CreatePopupMenu();
    POINT pt;
    int cmd, k;
    char url[URL_MAX], title[96];
    UINT on = i >= 0 ? 0 : MF_GRAYED;
    if (!m) return;
    AppendMenuA(m, MF_STRING, TM_NEW, T("&Nuova scheda\tCtrl+T"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | on, TM_RELOAD, T("&Ricarica scheda"));
    AppendMenuA(m, MF_STRING | on, TM_DUP, T("&Duplica scheda"));
    AppendMenuA(m, MF_STRING | on, TM_COPY, T("Copia &indirizzo"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | on, TM_CLOSE, T("C&hiudi scheda\tCtrl+W"));
    AppendMenuA(m, MF_STRING | (i >= 0 && ntabs > 1 ? 0 : MF_GRAYED), TM_OTHERS, T("Chiudi le &altre schede"));
    AppendMenuA(m, MF_STRING | (i >= 0 && i < ntabs - 1 ? 0 : MF_GRAYED), TM_RIGHT, T("Chiudi le schede a &destra"));
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | (nclosed ? 0 : MF_GRAYED), TM_REOPEN, T("Riapri scheda &chiusa\tCtrl+Maiusc+T"));
    pt.x = x; pt.y = y;
    ClientToScreen(w, &pt);
    cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN, pt.x, pt.y, 0, w, NULL);
    DestroyMenu(m);
    url[0] = title[0] = 0;
    if (i >= 0 && i < ntabs) {
        sb_snprintf(url, sizeof url, "%s", tab_url(i));
        sb_snprintf(title, sizeof title, "%s", tabs[i].title);
    }
    switch (cmd) {
    case TM_NEW:    tabs_new(); break;
    case TM_RELOAD: if (i == cur) app_reload(); else tabs_select(i); break;
    case TM_DUP:    if (url[0]) { tabs_select(i); tabs_open(url, title, 0); } break;
    case TM_COPY:   if (url[0]) app_copy_text(url); break;
    case TM_CLOSE:  tabs_close(i); break;
    case TM_OTHERS:
        tabs_select(i);
        for (k = ntabs - 1; k > i; k--) tabs_close(k);
        for (k = i - 1; k >= 0; k--) tabs_close(k);
        break;
    case TM_RIGHT:  for (k = ntabs - 1; k > i; k--) tabs_close(k); break;
    case TM_REOPEN: tabs_reopen(); break;
    }
}

/* ------------------------------------------------------------------ */
/* Window procedure                                                    */
/* ------------------------------------------------------------------ */
static void check_leave(HWND w)
{
    POINT pt;
    GetCursorPos(&pt);
    if (WindowFromPoint(pt) != w && GetCapture() != w) {
        KillTimer(w, T_LEAVE);
        if (hover != -1 || hover_plus) { hover = -1; hover_x = 0; hover_plus = 0; redraw(); }
    }
}

static LRESULT CALLBACK strip_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), onx, i;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem;
        RECT rc;
        HBITMAP bm = NULL;
        GetClientRect(w, &rc);
        mem = CreateCompatibleDC(dc);
        if (mem) bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        if (bm) {                                        /* no flicker while it spins */
            HGDIOBJ ob = SelectObject(mem, bm);
            paint(mem, &rc);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, ob);
            DeleteObject(bm);
        } else {
            paint(dc, &rc);
        }
        if (mem) DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        redraw();
        return 0;
    case WM_TIMER:
        if (wp == T_LEAVE) { check_leave(w); return 0; }
        spin = (spin + 1) % 8;
        if (!g_app.loading) { KillTimer(w, T_SPIN); spin_on = 0; }
        redraw();
        return 0;
    case WM_MOUSEMOVE: {
        int h = hit(x, y, &onx), hp = hit_plus(x, y);
        if (drag >= 0 && (wp & MK_LBUTTON)) {
            if (abs(x - drag_x0) > 6) dragging = 1;
            if (dragging && h >= 0 && h != drag) { move_tab(drag, h); drag = h; redraw(); }
        }
        if (h != hover || onx != hover_x || hp != hover_plus) {
            hover = h; hover_x = onx; hover_plus = hp;
            redraw();
            SetTimer(w, T_LEAVE, 100, NULL);
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
        i = hit(x, y, &onx);
        if (i >= 0 && onx) { press_x = i; SetCapture(w); redraw(); return 0; }
        if (i >= 0) {
            SetCapture(w);
            tabs_select(i);
            drag = cur; drag_x0 = x; dragging = 0;
        }
        return 0;
    case WM_LBUTTONUP: {
        int was = press_x;
        press_x = -1; drag = -1; dragging = 0;
        if (GetCapture() == w) ReleaseCapture();
        i = hit(x, y, &onx);
        if (was >= 0) { if (i == was && onx) tabs_close(i); else redraw(); return 0; }
        if (hit_plus(x, y)) tabs_new();
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        if (hit(x, y, NULL) < 0 && !hit_plus(x, y)) tabs_new();
        return 0;
    case WM_MBUTTONUP:
        i = hit(x, y, NULL);
        if (i >= 0) tabs_close(i);
        else if (!hit_plus(x, y)) tabs_new();
        return 0;
    case WM_RBUTTONUP:
        tab_menu(w, hit(x, y, NULL), x, y);
        return 0;
    case WM_CAPTURECHANGED:
        drag = -1; dragging = 0;
        if (press_x >= 0) { press_x = -1; redraw(); }
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

HWND tabs_create(HWND parent)
{
    WNDCLASSA wc;
    LOGFONTA lf;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = strip_proc;
    wc.hInstance = g_app.inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "NZTabStrip";
    RegisterClassA(&wc);
    tab_wnd = CreateWindowExA(0, "NZTabStrip", "", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, 10, TABS_H, parent, (HMENU)IDC_TABS, g_app.inst, NULL);
    if (!tab_wnd) return NULL;
    f_norm = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (GetObjectA(f_norm, sizeof lf, &lf)) {
        lf.lfWeight = FW_BOLD;
        f_bold = CreateFontIndirectA(&lf);
    }
    if (!f_bold) f_bold = f_norm;
    return tab_wnd;
}

HWND tabs_window(void) { return tab_wnd; }

/* the language changed: "Nuova scheda" labels */
void tabs_relabel(void) { redraw(); }

/* kept for the WM_NOTIFY path of the old SysTabControl32 strip */
void tabs_notify(const NMHDR *n) { (void)n; }

void tabs_shutdown(void)
{
    int i;
    for (i = 0; i < ntabs; i++) if (i != cur) free_hist(tabs[i].hist, tabs[i].hist_n);
    for (i = 0; i < nclosed; i++) free(closed[i]);
    nclosed = 0;
    if (f_bold && f_bold != f_norm) DeleteObject(f_bold);
    f_bold = NULL;
}
