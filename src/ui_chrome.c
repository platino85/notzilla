/*
 * ui_chrome.c - NotZilla 98: browser chrome drawn with plain GDI
 *
 * Layout follows Antonio's reference screenshot (Dec 2026), top to bottom:
 *   menu bar (native) / toolbar with 32x32 icons, labels and the
 *   T-rex-and-globe "N98" throbber / Links bar / "Indirizzo:" combo + VAI!
 *   / "Centro NotZilla" sidebar (tabs Segnalibri, Estrattori, Cronologia)
 *   beside the page / 4-pane status bar (TLS, progress, Ponte, CPU).
 * Everything fits 800x600 (4:3) and 640x480 degrades by hiding buttons.
 *
 * No comctl32: every control here is a small custom window class, so the
 * look is identical on Win95/98/ME whatever the installed IE version.
 * Bitmaps use only the 16 VGA colours; transparency uses the classic
 * AND-mask / OR-colour technique (TransparentBlt is not used: msimg32.dll
 * leaks on Win98). All GDI objects are created once in chrome_init() and
 * deleted in chrome_shutdown().
 */
#include "app.h"
#include "ui_res.h"
#include "extractors.h"
#include <stdio.h>
#include <string.h>

#define TB_H         62
#define ADDR_H       28
#define LINKS_H      24
#define STATUS_H     22
#define SIDE_W       220
#define GRIP_W       9
#define ICON         32
#define SMALL        16
#define THROB_W      88
#define THROB_H      52
#define THROB_FRAMES 4
#define DROP_W       11
#define KEYCOLOR     RGB(255, 0, 255)

static HBITMAP bm_tb, bm_tb_mask, bm_small, bm_small_mask, bm_throb, bm_pattern;
static HBRUSH  br_checked;
static HDC     art_dc;
static HGDIOBJ art_old;
static HFONT   ui_font, ui_bold;
static HWND    tb_wnd, links_wnd, side_wnd, side_sb, status_wnd;
static int     throb_frame;
static RECT    grip_rc;              /* size grip in main-window client coords */
static char    cpu_name[48];

/* ------------------------------------------------------------------ */
/* Bitmap helpers                                                      */
/* ------------------------------------------------------------------ */
static HBITMAP make_mask(HBITMAP color)
{
    BITMAP bm;
    HDC sdc = GetDC(NULL), cdc = CreateCompatibleDC(sdc), mdc = CreateCompatibleDC(sdc);
    HBITMAP mask;
    HGDIOBJ oc, om;
    GetObjectA(color, sizeof bm, &bm);
    mask = CreateBitmap(bm.bmWidth, bm.bmHeight, 1, 1, NULL);
    oc = SelectObject(cdc, color);
    om = SelectObject(mdc, mask);
    SetBkColor(cdc, KEYCOLOR);                         /* key -> 1, rest -> 0 */
    BitBlt(mdc, 0, 0, bm.bmWidth, bm.bmHeight, cdc, 0, 0, SRCCOPY);
    SetBkColor(cdc, RGB(0, 0, 0));                     /* turn key pixels black */
    SetTextColor(cdc, RGB(255, 255, 255));
    BitBlt(cdc, 0, 0, bm.bmWidth, bm.bmHeight, mdc, 0, 0, SRCAND);
    SelectObject(cdc, oc); SelectObject(mdc, om);
    DeleteDC(cdc); DeleteDC(mdc); ReleaseDC(NULL, sdc);
    return mask;
}

static void draw_masked(HDC dc, int x, int y, int w, int h, HBITMAP color, HBITMAP mask, int sx, int sy)
{
    COLORREF obk = SetBkColor(dc, RGB(255, 255, 255)), otx = SetTextColor(dc, RGB(0, 0, 0));
    HGDIOBJ old = SelectObject(art_dc, mask);
    BitBlt(dc, x, y, w, h, art_dc, sx, sy, SRCAND);
    SelectObject(art_dc, color);
    BitBlt(dc, x, y, w, h, art_dc, sx, sy, SRCPAINT);
    SelectObject(art_dc, old);
    SetBkColor(dc, obk); SetTextColor(dc, otx);
}

void chrome_draw_small(HDC dc, int icon, int x, int y)
{
    if (bm_small) draw_masked(dc, x, y, SMALL, SMALL, bm_small, bm_small_mask, icon * SMALL, 0);
}

static void draw_text_disabled(HDC dc, const char *s, RECT *r, UINT fmt)
{
    RECT r2 = *r;
    OffsetRect(&r2, 1, 1);
    SetTextColor(dc, GetSysColor(COLOR_BTNHIGHLIGHT));
    DrawTextA(dc, s, -1, &r2, fmt);
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    DrawTextA(dc, s, -1, r, fmt);
}

static int text_width(HDC dc, const char *s)
{
    SIZE sz;
    GetTextExtentPoint32A(dc, s, (int)strlen(s), &sz);
    return sz.cx;
}

/* ------------------------------------------------------------------ */
/* Site icons                                                          */
/* ------------------------------------------------------------------ */
int chrome_url_icon(const char *url)
{
    if (!strncmp(url, "about:ponte", 11)) return SI_BRIDGE;
    if (!strncmp(url, "about:utf8", 10))  return SI_CONVERT;
    if (!strncmp(url, "about:", 6) || !strncmp(url, "file:", 5)) return SI_PAGE;
    if (strstr(url, "wikipedia.org"))  return SI_WIKI;
    if (strstr(url, "frogfind.com"))   return SI_FROG;
    if (strstr(url, "68k.news"))       return SI_68K;
    if (strstr(url, "theoldnet.com"))  return SI_OLDNET;
    if (strstr(url, "news.google."))   return SI_GNEWS;
    if (strstr(url, "reddit.com"))     return SI_REDDIT;
    if (strstr(url, "wttr.in"))        return SI_WEATHER;
    if (strstr(url, "youtube.com") || strstr(url, "youtu.be")) return SI_YOUTUBE;
    return SI_GLOBE;
}

/* '&' is a mnemonic prefix in menus */
static void menu_text(char *o, size_t cap, const char *s)
{
    size_t n = 0;
    for (; *s && n + 3 < cap; s++) { if (*s == '&') o[n++] = '&'; o[n++] = *s; }
    o[n] = 0;
}

/* ------------------------------------------------------------------ */
/* CPU name for the status bar (CPUID exists on every Pentium)          */
/* ------------------------------------------------------------------ */
static void detect_cpu(void)
{
    unsigned long f1, f2;
    unsigned int a, b, c, d, fam, model;
    char vendor[13];
    __asm__ __volatile__(
        "pushfl\n\tpopl %0\n\tmovl %0, %1\n\txorl $0x200000, %0\n\t"
        "pushl %0\n\tpopfl\n\tpushfl\n\tpopl %0\n\tpushl %1\n\tpopfl"
        : "=&r"(f1), "=&r"(f2));
    if (!((f1 ^ f2) & 0x200000)) { strcpy(cpu_name, "i486"); return; }   /* no CPUID */
    a = 0;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    memcpy(vendor, &b, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4); vendor[12] = 0;
    a = 1;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    fam = (a >> 8) & 15;
    model = (a >> 4) & 15;
    if (fam == 6 || fam == 15) model |= ((a >> 16) & 15) << 4;
    if (!strcmp(vendor, "GenuineIntel") && fam == 6) {
        if (model == 3 || model == 5 || model == 6) strcpy(cpu_name, "Pentium II");
        else if (model == 7 || model == 8 || model == 10 || model == 11) strcpy(cpu_name, "Pentium III");
        else if (model == 1) strcpy(cpu_name, "Pentium Pro");
        else strcpy(cpu_name, "i686");
    } else if (!strcmp(vendor, "GenuineIntel") && fam == 5) strcpy(cpu_name, "Pentium");
    else if (!strcmp(vendor, "AuthenticAMD") && fam == 5) strcpy(cpu_name, "AMD K5/K6");
    else if (!strcmp(vendor, "AuthenticAMD") && fam == 6) strcpy(cpu_name, "AMD Athlon");
    else if (fam == 5) strcpy(cpu_name, "i586");
    else strcpy(cpu_name, "i686");
}

/* ------------------------------------------------------------------ */
/* Command state                                                       */
/* ------------------------------------------------------------------ */
static int cmd_enabled(int cmd)
{
    switch (cmd) {
    case CMD_BACK:  return g_app.hist_pos > 0;
    case CMD_FWD:   return g_app.hist_pos < g_app.hist_n - 1;
    case CMD_STOP:  return g_app.loading;
    }
    return 1;
}

static int cmd_checked(int cmd)
{
    switch (cmd) {
    case CMD_FAVS:    return g_app.side_visible && g_app.side_mode == SIDE_BOOKMARKS;
    case CMD_PONTE:   return g_app.opt_ponte;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Toolbar                                                             */
/* ------------------------------------------------------------------ */
typedef struct { int cmd, icon, drop; const char *label; } tb_button;
static const tb_button buttons[] = {
    { CMD_BACK, 0, 1, "Indietro" }, { CMD_FWD, 1, 1, "Avanti" }, { CMD_STOP, 2, 0, "Ferma" },
    { CMD_RELOAD, 3, 0, "Ricarica" }, { CMD_HOME, 4, 0, "Home" }, { 0, 0, 0, NULL },
    { CMD_PONTE, 5, 0, "Diretto / Ponte" }, { CMD_QR, 6, 0, "Codice QR" }, { 0, 0, 0, NULL },
    { CMD_FAVS, 7, 0, "Preferiti" }, { CMD_PRINT, 8, 0, "Stampa" }, { CMD_DLMGR, 9, 0, "Download" } };
#define NBUTTONS ((int)(sizeof buttons / sizeof buttons[0]))
static RECT btn_rc[NBUTTONS];
static int  btn_visible[NBUTTONS];
static int  tb_hover = -1, tb_pressed = -1;
static RECT throb_rc;

static void tb_layout(int cx)
{
    HDC dc = GetDC(tb_wnd);
    HGDIOBJ of = SelectObject(dc, ui_font);
    int i, x = 2, limit = cx - THROB_W - 12;
    for (i = 0; i < NBUTTONS; i++) {
        int w = buttons[i].label ? text_width(dc, T(buttons[i].label)) + 10 : 8;
        if (buttons[i].label && w < ICON + 16) w = ICON + 16;
        if (buttons[i].drop) w += DROP_W;
        SetRect(&btn_rc[i], x, 2, x + w, TB_H - 4);
        btn_visible[i] = x + w <= limit;
        x += w + (buttons[i].label ? 1 : 0);
    }
    SetRect(&throb_rc, cx - THROB_W - 6, (TB_H - THROB_H) / 2 - 3, cx - 2, (TB_H - THROB_H) / 2 + THROB_H + 1);
    SelectObject(dc, of);
    ReleaseDC(tb_wnd, dc);
}

static int tb_hit(int x, int y)
{
    POINT pt; int i;
    pt.x = x; pt.y = y;
    for (i = 0; i < NBUTTONS; i++)
        if (buttons[i].label && btn_visible[i] && PtInRect(&btn_rc[i], pt)) return i;
    return -1;
}

static int tb_on_drop(int i, int x)
{
    return i >= 0 && buttons[i].drop && x >= btn_rc[i].right - DROP_W;
}

static void tb_paint(HDC dc, RECT *rc)
{
    int i;
    HGDIOBJ of = SelectObject(dc, ui_font);
    FillRect(dc, rc, GetSysColorBrush(COLOR_BTNFACE));
    SetBkMode(dc, TRANSPARENT);
    for (i = 0; i < NBUTTONS; i++) {
        const tb_button *b = &buttons[i];
        RECT r = btn_rc[i], t, face;
        int en, ck, down, ix, iy;
        if (!btn_visible[i]) continue;
        if (!b->label) {                                   /* separator */
            RECT s = r;
            s.left += 3; s.right = s.left + 2; s.top += 3; s.bottom -= 3;
            DrawEdge(dc, &s, EDGE_ETCHED, BF_LEFT);
            continue;
        }
        en = cmd_enabled(b->cmd);
        ck = cmd_checked(b->cmd);
        face = r;
        if (b->drop) face.right -= DROP_W;
        down = ck || (en && tb_pressed == i && tb_hover == i);
        if (ck) {
            RECT in = r;
            InflateRect(&in, -1, -1);
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            SetTextColor(dc, GetSysColor(COLOR_BTNHIGHLIGHT));
            FillRect(dc, &in, br_checked);                 /* classic dithered "pressed" face */
            SetBkMode(dc, TRANSPARENT);
        }
        if (down) DrawEdge(dc, &face, BDR_SUNKENOUTER, BF_RECT);
        else if (en && tb_hover == i) {
            DrawEdge(dc, &face, BDR_RAISEDINNER, BF_RECT);
            if (b->drop) {
                RECT dr = r;
                dr.left = face.right;
                DrawEdge(dc, &dr, BDR_RAISEDINNER, BF_RECT);
            }
        }
        if (b->drop) {                                     /* small down arrow */
            int ax = r.right - DROP_W + 3, ay = r.top + 4 + ICON / 2 - 1, k;
            HPEN pen = (HPEN)GetStockObject(en ? BLACK_PEN : WHITE_PEN);
            HGDIOBJ op = SelectObject(dc, pen);
            for (k = 0; k < 3; k++) {
                MoveToEx(dc, ax + k, ay + k, NULL);
                LineTo(dc, ax + 5 - k, ay + k);
            }
            SelectObject(dc, op);
        }
        ix = (face.left + face.right - ICON) / 2 + (down ? 1 : 0);
        iy = r.top + 3 + (down ? 1 : 0);
        draw_masked(dc, ix, iy, ICON, ICON, bm_tb, bm_tb_mask, b->icon * ICON, en ? 0 : ICON);
        SetRect(&t, r.left, iy + ICON + 2, r.right + (down ? 1 : 0), r.bottom);
        if (en) {
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            DrawTextA(dc, T(b->label), -1, &t, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            draw_text_disabled(dc, T(b->label), &t, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    /* throbber: T-rex breathing fire on the globe, "N98" */
    {
        RECT f = throb_rc;
        DrawEdge(dc, &f, EDGE_SUNKEN, BF_RECT);
        SelectObject(art_dc, bm_throb);
        BitBlt(dc, f.left + 2, f.top + 2, THROB_W, THROB_H, art_dc, throb_frame * THROB_W, 0, SRCCOPY);
        SelectObject(art_dc, bm_small);                    /* never leave bm_throb selected */
    }
    SelectObject(dc, of);
}

static void tb_check_leave(HWND w)
{
    POINT pt;
    GetCursorPos(&pt);
    if (WindowFromPoint(pt) != w) {
        KillTimer(w, 2);
        if (tb_hover != -1) { tb_hover = -1; InvalidateRect(w, NULL, FALSE); }
    }
}

/* Back / Forward drop-down: the session history, IE style */
static void history_menu(HWND w, int i)
{
    HMENU m = CreatePopupMenu();
    POINT pt;
    int k, n = 0, cmd;
    char label[120];
    if (!m) return;
    if (buttons[i].cmd == CMD_BACK) {
        for (k = g_app.hist_pos - 1; k >= 0 && n < 12; k--, n++) {
            menu_text(label, sizeof label, g_app.hist[k]);
            AppendMenuA(m, MF_STRING, (UINT)(CMD_HIST_BASE + k), label);
        }
    } else {
        for (k = g_app.hist_pos + 1; k < g_app.hist_n && n < 12; k++, n++) {
            menu_text(label, sizeof label, g_app.hist[k]);
            AppendMenuA(m, MF_STRING, (UINT)(CMD_HIST_BASE + k), label);
        }
    }
    pt.x = btn_rc[i].left; pt.y = btn_rc[i].bottom;
    ClientToScreen(w, &pt);
    cmd = n ? (int)TrackPopupMenu(m, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_LEFTBUTTON,
                                  pt.x, pt.y, 0, w, NULL) : 0;
    DestroyMenu(m);
    if (cmd) app_command(cmd);
}

static LRESULT CALLBACK tb_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        tb_layout(LOWORD(lp));
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem;
        RECT rc;
        HBITMAP bmp;
        GetClientRect(w, &rc);
        mem = CreateCompatibleDC(dc);                       /* small: 62 px high */
        bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        if (mem && bmp) {
            HGDIOBJ ob = SelectObject(mem, bmp);
            tb_paint(mem, &rc);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, ob);
        } else tb_paint(dc, &rc);
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int h = tb_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (h != tb_hover) {
            tb_hover = h;
            InvalidateRect(w, NULL, FALSE);
            if (h >= 0) SetTimer(w, 2, 100, NULL);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {                                      /* throbber */
            throb_frame = 1 + throb_frame % (THROB_FRAMES - 1);
            InvalidateRect(w, &throb_rc, FALSE);
        } else if (wp == 2 && tb_pressed < 0) tb_check_leave(w);
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt;
        int h;
        pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
        if (PtInRect(&throb_rc, pt)) { app_command(CMD_ABOUT); return 0; }
        h = tb_hit(pt.x, pt.y);
        if (h >= 0 && tb_on_drop(h, pt.x) && cmd_enabled(buttons[h].cmd)) { history_menu(w, h); return 0; }
        tb_pressed = h;
        if (tb_pressed >= 0) { SetCapture(w); InvalidateRect(w, NULL, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int h = tb_hit((short)LOWORD(lp), (short)HIWORD(lp)), p = tb_pressed;
        tb_pressed = -1;
        ReleaseCapture();
        InvalidateRect(w, NULL, FALSE);
        if (p >= 0 && h == p && cmd_enabled(buttons[p].cmd)) app_command(buttons[p].cmd);
        tb_check_leave(w);
        return 0;
    }
    }
    return DefWindowProcA(w, msg, wp, lp);
}

void chrome_set_loading(int on)
{
    tabs_loading(on);
    if (!tb_wnd) return;
    if (on) { throb_frame = 1; SetTimer(tb_wnd, 1, 140, NULL); }
    else { KillTimer(tb_wnd, 1); throb_frame = 0; }
    InvalidateRect(tb_wnd, NULL, FALSE);
    if (status_wnd) InvalidateRect(status_wnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ */
/* Links bar: the top-level favourites                                 */
/* ------------------------------------------------------------------ */
static RECT link_rc[SB_MAX_FAVS];
static int  link_hover = -1;

static void links_paint(HDC dc, RECT *rc)
{
    int i, x;
    RECT r;
    HGDIOBJ of = SelectObject(dc, ui_font);
    FillRect(dc, rc, GetSysColorBrush(COLOR_BTNFACE));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    x = 2;
    for (i = 0; i < g_app.nfavs && i < SB_MAX_FAVS; i++) {
        int w = SMALL + 6 + text_width(dc, g_app.favs[i].name) + 8;
        if (g_app.favs[i].folder[0]) { SetRectEmpty(&link_rc[i]); continue; }   /* only top level */
        SetRect(&link_rc[i], x, 1, x + w, rc->bottom - 1);
        if (x + w > rc->right) { SetRectEmpty(&link_rc[i]); continue; }
        if (i == link_hover) DrawEdge(dc, &link_rc[i], BDR_RAISEDINNER, BF_RECT);
        chrome_draw_small(dc, chrome_url_icon(g_app.favs[i].url), x + 4, (rc->bottom - SMALL) / 2);
        r = link_rc[i]; r.left += SMALL + 8;
        DrawTextA(dc, g_app.favs[i].name, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        x += w + 4;
    }
    SelectObject(dc, of);
}

static int links_hit(int x, int y)
{
    POINT pt; int i;
    pt.x = x; pt.y = y;
    for (i = 0; i < g_app.nfavs; i++) if (PtInRect(&link_rc[i], pt)) return i;
    return -1;
}

static LRESULT CALLBACK links_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT rc;
        GetClientRect(w, &rc);
        links_paint(dc, &rc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int h = links_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (h != link_hover) {
            link_hover = h;
            InvalidateRect(w, NULL, TRUE);
            if (h >= 0) SetTimer(w, 2, 100, NULL);
        }
        return 0;
    }
    case WM_TIMER: {
        POINT pt;
        GetCursorPos(&pt);
        if (WindowFromPoint(pt) != w) { KillTimer(w, 2); link_hover = -1; InvalidateRect(w, NULL, TRUE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (link_hover >= 0) { SetCursor(LoadCursor(NULL, MAKEINTRESOURCE(32649))); return TRUE; }
        break;
    case WM_LBUTTONUP: {
        int h = links_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (h >= 0) app_command(CMD_FAV_BASE + h);
        return 0;
    }
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Sidebar "Centro NotZilla": tabs Segnalibri / Estrattori / Cronologia  */
/* ------------------------------------------------------------------ */
#define SIDE_TITLE_H 20
#define TAB_H        20
#define ROW_H        18
#define MAX_ROWS     96
#define SB_W         16

typedef struct {
    int level, icon, check, cmd, bold, last, folder;   /* folder: index+1 for a +/- row */
    int open, cont;                                    /* cont: parent line continues   */
    char text[160];
} side_row;
static unsigned side_closed_mask;          /* folders the user closed (default: all open) */
static side_row rows[MAX_ROWS];
static int      nrows, side_hover = -1, side_top;
static RECT     side_close_rc, side_list_rc, tab_rc[3];
static const char *const tab_names[3] = { "Segnalibri", "Estrattori", "Cronologia" };

static side_row *row_add(int level, int icon, int check, int cmd, const char *text)
{
    side_row *r;
    if (nrows >= MAX_ROWS) return &rows[MAX_ROWS - 1];
    r = &rows[nrows++];
    memset(r, 0, sizeof *r);
    r->level = level; r->icon = icon; r->check = check; r->cmd = cmd;
    snprintf(r->text, sizeof r->text, "%s", text);
    return r;
}

/* tree folder with its children; fidx = folder bit, members by folder name */
static void tree_folder(int fidx, const char *name, const char *folder, int is_last)
{
    int i, open = !((side_closed_mask >> fidx) & 1);
    side_row *fr = row_add(0, open ? SI_FOLDER_OPEN : SI_FOLDER, -1, CMD_FOLDER_BASE + fidx, name), *last = NULL;
    fr->folder = fidx + 1; fr->open = open; fr->last = is_last;
    if (!open) return;
    for (i = 0; i < g_app.nfavs; i++)
        if (!strcmp(g_app.favs[i].folder, folder)) {
            last = row_add(1, chrome_url_icon(g_app.favs[i].url), -1, CMD_FAV_BASE + i, g_app.favs[i].name);
            last->cont = !is_last;
        }
    if (last) last->last = 1;
}

static int fav_index(const char *url)
{
    int i;
    for (i = 0; i < g_app.nfavs; i++) if (!strcmp(g_app.favs[i].url, url)) return CMD_FAV_BASE + i;
    return 0;
}

static void side_build(void)
{
    char t[160];
    int i;
    nrows = 0;
    if (g_app.side_mode == SIDE_BOOKMARKS) {
        const char *folders[SB_MAX_FOLDERS];
        int nf = prefs_folders(folders), f, ntop = 0;
        for (i = 0; i < g_app.nfavs; i++) if (!g_app.favs[i].folder[0]) ntop++;
        for (f = 0; f < nf; f++) tree_folder(f, folders[f], folders[f], f == nf - 1 && !ntop);
        if (ntop) tree_folder(SB_MAX_FOLDERS - 1, T("Barra Links"), "", 1);
    } else if (g_app.side_mode == SIDE_EXTRACTORS) {
        static const struct { int ex, icon; const char *label, *url; } exs[] = {
            { EX_YOUTUBE, SI_YOUTUBE, "YouTube (Miniature + QR)", "https://www.youtube.com/results?search_query=windows+98" },
            { EX_REDDIT,  SI_REDDIT,  "Reddit JSON (.json)",      "https://www.reddit.com/r/windows98/.json" },
            { EX_FEED,    SI_GNEWS,   "Feed RSS / Atom (Google News)", "https://news.google.com/rss?hl=it&gl=IT&ceid=IT:it" },
            { EX_DDG,     SI_GLOBE,   "DuckDuckGo HTML",          "https://html.duckduckgo.com/html/" },
            { EX_PEERTUBE, SI_GLOBE,  "PeerTube (Sepia Search)",  "https://sepiasearch.org/" },
            { EX_ARCHIVE, SI_GLOBE,   "archive.org (video e file)", "https://archive.org/" },
            { EX_GENERIC, SI_PAGE,    "Generico (parser a flusso)", NULL } };
        const int nex = (int)(sizeof exs / sizeof exs[0]);
        const sp_stats *s = sp_get_stats(g_app.parser);
        int cur = g_app.is_local ? -1 : extractor_for_url(g_app.url);
        side_row *r;
        r = row_add(0, SI_FOLDER_OPEN, -1, 0, T("Estrattori integrati"));
        r->open = 1;
        for (i = 0; i < nex; i++) {
            r = row_add(1, exs[i].icon, -1, exs[i].url ? fav_index(exs[i].url) : 0, T(exs[i].label));
            r->bold = (exs[i].ex == cur); r->cont = 1; r->last = (i == nex - 1);
        }
        r = row_add(0, SI_FOLDER_OPEN, -1, 0, "Traduzione"); r->open = 1;
        snprintf(t, sizeof t, T("Dieta Web: %u blocchi ripetuti"), s->blocks_dedup);
        row_add(1, -1, g_app.opt_dieta, CMD_DIETA, g_app.opt_dieta ? t : T("Dieta Web: disattivata"))->cont = 1;
        row_add(1, -1, g_app.opt_testo, CMD_TESTO, g_app.opt_testo ? T("Solo Testo: immagini nascoste") : T("Solo Testo: no"))->cont = 1;
        snprintf(t, sizeof t, T("AdBlock 98: %u tracker bloccati"), s->trackers_blocked);
        row_add(1, -1, g_app.opt_adblock, CMD_ADBLOCK, g_app.opt_adblock ? t : T("AdBlock 98: disattivato"))->cont = 1;
        if (g_app.ponte_host[0]) snprintf(t, sizeof t, T("Ponte Web: %s"), g_app.ponte_host);
        else snprintf(t, sizeof t, T("Ponte Web: non configurato"));
        row_add(1, -1, g_app.opt_ponte, CMD_PONTE, t)->cont = 1;
        r = row_add(1, -1, 2, 0, T("JavaScript: rimosso, mai eseguito")); r->cont = 1; r->last = 1;
        r = row_add(0, SI_FOLDER_OPEN, -1, 0, T("Questa pagina")); r->open = 1; r->last = 1;
        row_add(1, g_app.is_local ? SI_COMPUTER : SI_LOCK, -1, 0, g_app.conn_status);
        snprintf(t, sizeof t, T("Link: %u (%u doppi)"), s->links, s->links_dup);
        row_add(1, SI_PAGE, -1, 0, t);
        snprintf(t, sizeof t, T("RAM pagina: %u KB"), (unsigned)((sp_memory_used(g_app.parser) + ui_layout_bytes()) / 1024));
        row_add(1, SI_COMPUTER, -1, CMD_INFO, t)->last = 1;
    } else {
        side_row *r = row_add(0, SI_FOLDER_OPEN, -1, 0, T("Oggi (questa sessione)"));
        r->open = 1; r->last = 1;
        for (i = g_app.hist_n - 1; i >= 0; i--) {
            const char *u = g_app.hist[i];
            const char *p = strstr(u, "://");
            r = row_add(1, chrome_url_icon(u), -1, CMD_HIST_BASE + i, p ? p + 3 : u);
            r->bold = (i == g_app.hist_pos);
            r->last = (i == 0);
        }
    }
}

static void dotted_h(HDC dc, int x0, int x1, int y)
{
    for (; x0 <= x1; x0 += 2) SetPixel(dc, x0, y, RGB(128, 128, 128));
}

static void dotted_v(HDC dc, int x, int y0, int y1)
{
    for (; y0 <= y1; y0 += 2) SetPixel(dc, x, y0, RGB(128, 128, 128));
}

static int side_visible_rows(void)
{
    int n = (side_list_rc.bottom - side_list_rc.top - 6) / ROW_H;
    return n > 0 ? n : 1;
}

static void side_update_scroll(void)
{
    SCROLLINFO si;
    int vis = side_visible_rows();
    if (side_top > nrows - vis) side_top = nrows - vis;
    if (side_top < 0) side_top = 0;
    if (!side_sb) return;
    if (nrows <= vis) { if (IsWindowVisible(side_sb)) ShowWindow(side_sb, SW_HIDE); return; }
    {
        static RECT last;                     /* only move when it changes: called from WM_PAINT */
        RECT want;
        SetRect(&want, side_list_rc.right - 2 - SB_W, side_list_rc.top + 2, side_list_rc.right - 2, side_list_rc.bottom - 2);
        if (!EqualRect(&want, &last)) {
            last = want;
            MoveWindow(side_sb, want.left, want.top, SB_W, want.bottom - want.top, FALSE);
        }
    }
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0; si.nMax = nrows - 1; si.nPage = (UINT)vis; si.nPos = side_top;
    SetScrollInfo(side_sb, SB_CTL, &si, TRUE);
    if (!IsWindowVisible(side_sb)) ShowWindow(side_sb, SW_SHOWNA);
}

static void side_paint(HDC dc, RECT *rc)
{
    RECT t, l, panel;
    int i, y, x, right;
    HGDIOBJ of = SelectObject(dc, ui_font);
    FillRect(dc, rc, GetSysColorBrush(COLOR_BTNFACE));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));

    /* title "Centro NotZilla" + close box */
    SetRect(&t, 4, 0, rc->right - 22, SIDE_TITLE_H);
    DrawTextA(dc, T("Centro NotZilla"), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SetRect(&side_close_rc, rc->right - 20, 3, rc->right - 4, 17);
    DrawFrameControl(dc, &side_close_rc, DFC_CAPTION, DFCS_CAPTIONCLOSE);

    /* tab control */
    SetRect(&panel, 0, SIDE_TITLE_H + 2 + TAB_H, rc->right, rc->bottom);
    DrawEdge(dc, &panel, EDGE_RAISED, BF_RECT);
    x = 2;
    for (i = 0; i < 3; i++) {
        int w = text_width(dc, T(tab_names[i])) + 12, sel = (i == g_app.side_mode);
        RECT r;
        SetRect(&r, x, SIDE_TITLE_H + 4, x + w, SIDE_TITLE_H + 2 + TAB_H + 1);
        tab_rc[i] = r;
        if (sel) { r.top -= 2; r.left -= 2; r.right += 2; r.bottom += 1; }
        FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
        DrawEdge(dc, &r, EDGE_RAISED, BF_LEFT | BF_TOP | BF_RIGHT | BF_SOFT);
        SelectObject(dc, sel ? ui_bold : ui_font);
        DrawTextA(dc, T(tab_names[i]), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        x += w;
    }
    SelectObject(dc, ui_font);

    /* white tree panel */
    SetRect(&side_list_rc, 5, panel.top + 5, rc->right - 5, rc->bottom - 5);
    DrawEdge(dc, &side_list_rc, EDGE_SUNKEN, BF_RECT);
    l = side_list_rc; InflateRect(&l, -2, -2);
    FillRect(dc, &l, (HBRUSH)GetStockObject(WHITE_BRUSH));
    side_build();
    side_update_scroll();
    right = l.right - ((side_sb && IsWindowVisible(side_sb)) ? SB_W : 0);
    IntersectClipRect(dc, l.left, l.top, right, l.bottom);

    y = l.top + 3;
    for (i = side_top; i < nrows && y < l.bottom; i++, y += ROW_H) {
        const side_row *r = &rows[i];
        int rx = l.left + 18 + r->level * 18, cy = y + ROW_H / 2;
        RECT tr;
        if (r->level == 0) {                               /* root line + [-]/[+] box */
            int bx = l.left + 6;
            if (i > 0) dotted_v(dc, bx + 4, y, cy - 5);
            if (!r->last) dotted_v(dc, bx + 4, cy + 5, y + ROW_H);
            dotted_h(dc, bx + 9, rx - 2, cy);
            if (r->folder || r->open) {
                RECT box;
                SetRect(&box, bx, cy - 4, bx + 9, cy + 5);
                FillRect(dc, &box, (HBRUSH)GetStockObject(WHITE_BRUSH));
                FrameRect(dc, &box, (HBRUSH)GetStockObject(GRAY_BRUSH));
                MoveToEx(dc, bx + 2, cy, NULL); LineTo(dc, bx + 7, cy);
                if (!r->open) { MoveToEx(dc, bx + 4, cy - 2, NULL); LineTo(dc, bx + 4, cy + 3); }
            }
        } else {
            int px = l.left + 10;                          /* parent's vertical line */
            if (r->cont) dotted_v(dc, px, y, y + ROW_H);
            dotted_v(dc, rx - 9, y, r->last ? cy : y + ROW_H);
            dotted_h(dc, rx - 9, rx - 2, cy);
        }
        if (r->check >= 0) {
            RECT cb;
            SetRect(&cb, rx, y + 2, rx + 13, y + 15);
            DrawFrameControl(dc, &cb, DFC_BUTTON, DFCS_BUTTONCHECK | DFCS_FLAT |
                             (r->check ? DFCS_CHECKED : 0) | (r->check == 2 ? DFCS_INACTIVE : 0));
            rx += 17;
        } else if (r->icon >= 0) {
            chrome_draw_small(dc, r->icon, rx, y + 1);
            rx += 19;
        }
        SetRect(&tr, rx, y, right - 2, y + ROW_H);
        SelectObject(dc, r->bold ? ui_bold : ui_font);
        SetTextColor(dc, (i == side_hover && r->cmd) ? RGB(0, 0, 204) : RGB(0, 0, 0));
        DrawTextA(dc, r->text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectClipRgn(dc, NULL);
    SelectObject(dc, of);
}

static int side_hit(int x, int y)
{
    int i;
    if (y < side_list_rc.top + 5 || y >= side_list_rc.bottom - 2 || x < side_list_rc.left) return -1;
    i = side_top + (y - side_list_rc.top - 5) / ROW_H;
    if (i < 0 || i >= nrows) return -1;
    return (rows[i].cmd || rows[i].folder) ? i : -1;
}

static void side_scroll(HWND w, int top)
{
    side_top = top;
    side_update_scroll();
    InvalidateRect(w, &side_list_rc, FALSE);
}

static LRESULT CALLBACK side_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        side_sb = CreateWindowA("SCROLLBAR", "", WS_CHILD | SBS_VERT, 0, 0, SB_W, 10, w, NULL, g_app.inst, NULL);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem;
        RECT rc;
        HBITMAP bmp;
        GetClientRect(w, &rc);
        mem = CreateCompatibleDC(dc);                       /* no flicker while hovering */
        bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        if (mem && bmp) {
            HGDIOBJ ob = SelectObject(mem, bmp);
            side_paint(mem, &rc);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, ob);
        } else side_paint(dc, &rc);
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_VSCROLL: {
        int top = side_top, vis = side_visible_rows();
        switch (LOWORD(wp)) {
        case SB_LINEUP:   top--; break;
        case SB_LINEDOWN: top++; break;
        case SB_PAGEUP:   top -= vis; break;
        case SB_PAGEDOWN: top += vis; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: top = (short)HIWORD(wp); break;
        default: return 0;
        }
        side_scroll(w, top);
        return 0;
    }
    case WM_MOUSEWHEEL:
        side_scroll(w, side_top - (short)HIWORD(wp) / 40);
        return 0;
    case WM_MOUSEMOVE: {
        int h = side_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (h != side_hover) {
            side_hover = h;
            InvalidateRect(w, &side_list_rc, FALSE);
            if (h >= 0) SetTimer(w, 2, 100, NULL);
        }
        return 0;
    }
    case WM_TIMER: {
        POINT pt;
        GetCursorPos(&pt);
        if (WindowFromPoint(pt) != w) { KillTimer(w, 2); side_hover = -1; InvalidateRect(w, &side_list_rc, FALSE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (side_hover >= 0 && rows[side_hover].cmd && !rows[side_hover].folder) {
            SetCursor(LoadCursor(NULL, MAKEINTRESOURCE(32649)));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP: {
        POINT pt;
        int h, i;
        pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
        if (PtInRect(&side_close_rc, pt)) { app_command(CMD_SIDEBAR); return 0; }
        for (i = 0; i < 3; i++)
            if (PtInRect(&tab_rc[i], pt)) {
                g_app.side_mode = i; side_top = 0;
                InvalidateRect(w, NULL, FALSE);
                chrome_refresh();
                return 0;
            }
        h = side_hit(pt.x, pt.y);
        if (h >= 0 && rows[h].folder) {
            side_closed_mask ^= 1u << (rows[h].folder - 1);
            InvalidateRect(w, NULL, FALSE);
            return 0;
        }
        if (h >= 0) app_command(rows[h].cmd);
        return 0;
    }
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Status bar: TLS | progress | Ponte Web | CPU                        */
/* ------------------------------------------------------------------ */
static void status_paint(HDC dc, RECT *rc)
{
    char txt[4][300];
    const sp_stats *s = sp_get_stats(g_app.parser);
    int i, x, zoomed = IsZoomed(g_app.main), avail, w[4];
    HGDIOBJ of = SelectObject(dc, ui_font);
    const char *hover = ui_hover_url();
    int https = !strncmp(g_app.url, "https:", 6);
    int tls_ok = https && !strncmp(g_app.conn_status, "TLS 1.2", 7);
    COLORREF col0 = GetSysColor(COLOR_BTNTEXT);
    int icon0;

    FillRect(dc, rc, GetSysColorBrush(COLOR_BTNFACE));
    SetBkMode(dc, TRANSPARENT);

    if (g_app.is_local)  { icon0 = SI_COMPUTER; snprintf(txt[0], sizeof txt[0], T("Pagina locale (sicura)")); }
    else if (tls_ok)     { icon0 = SI_LOCK; col0 = RGB(0, 128, 0); snprintf(txt[0], sizeof txt[0], "TLS 1.2 OK (BearSSL 0.6)"); }
    else if (https)      { icon0 = SI_LOCK; snprintf(txt[0], sizeof txt[0], "%s", g_app.conn_status); }
    else                 { icon0 = SI_PAGE; snprintf(txt[0], sizeof txt[0], g_app.loading ? "%s" : T("HTTP non cifrato"),
                                                     g_app.conn_status); }
    if (hover && *hover)    snprintf(txt[1], sizeof txt[1], "%s", hover);
    else if (g_app.loading) snprintf(txt[1], sizeof txt[1], T("Caricamento... %d%%"), g_app.progress);
    else snprintf(txt[1], sizeof txt[1], T("Completato (%u KB) in %lu,%lu s - %u bloccati"),
                  s->bytes_in / 1024, (unsigned long)(g_app.load_ms / 1000), (unsigned long)(g_app.load_ms % 1000 / 100),
                  s->trackers_blocked + s->blocks_dedup);
    if (g_app.opt_ponte) snprintf(txt[2], sizeof txt[2], T("Ponte Web: Attivo (%s)"), g_app.ponte_host);
    else                 snprintf(txt[2], sizeof txt[2], T("Ponte Web: Disattivato (Diretto)"));
    snprintf(txt[3], sizeof txt[3], "CPU: %s - 32-bit Win32", cpu_name);

    avail = rc->right - (zoomed ? 4 : 18);
    w[0] = avail * 26 / 100; w[1] = avail * 34 / 100; w[2] = avail * 22 / 100;
    w[3] = avail - w[0] - w[1] - w[2];
    x = 2;
    for (i = 0; i < 4; i++) {
        RECT p, t;
        SetRect(&p, x, 2, x + w[i] - 2, rc->bottom);
        DrawEdge(dc, &p, BDR_SUNKENOUTER, BF_RECT);
        t = p; t.left += 3; t.right -= 2;
        SetTextColor(dc, i == 0 ? col0 : GetSysColor(COLOR_BTNTEXT));
        if (i == 0) {
            chrome_draw_small(dc, icon0, t.left, (p.top + p.bottom - SMALL) / 2);
            t.left += SMALL + 4;
        } else if (i == 1 && g_app.loading && !(hover && *hover)) {   /* progress blocks */
            RECT bar, blk;
            int k, n = g_app.progress * 10 / 100;
            SetRect(&bar, t.left, p.top + 3, t.left + 74, p.bottom - 3);
            DrawEdge(dc, &bar, BDR_SUNKENOUTER, BF_RECT);
            for (k = 0; k < n; k++) {
                SetRect(&blk, bar.left + 2 + k * 7, bar.top + 2, bar.left + 8 + k * 7, bar.bottom - 2);
                FillRect(dc, &blk, GetSysColorBrush(COLOR_HIGHLIGHT));
            }
            t.left = bar.right + 6;
        }
        DrawTextA(dc, txt[i], -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        x += w[i];
    }
    if (!zoomed) {
        RECT g;
        SetRect(&g, rc->right - 14, rc->bottom - 14, rc->right, rc->bottom);
        DrawFrameControl(dc, &g, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
    }
    SelectObject(dc, of);
}

static LRESULT CALLBACK status_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT rc;
        GetClientRect(w, &rc);
        status_paint(dc, &rc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_NCHITTEST: {                                   /* let the main window see the grip */
        POINT pt;
        pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
        ScreenToClient(g_app.main, &pt);
        if (PtInRect(&grip_rc, pt)) return HTTRANSPARENT;
        break;
    }
    }
    return DefWindowProcA(w, msg, wp, lp);
}

/* ------------------------------------------------------------------ */
/* Layout of the whole main window                                     */
/* ------------------------------------------------------------------ */
static int addr_label_w, addr_y;

void chrome_layout(int cx, int cy, RECT *view)
{
    int y = 0, ay, go_w = 54, cbx;
    HDC dc = GetDC(g_app.main);
    HGDIOBJ of = SelectObject(dc, ui_font);
    addr_label_w = text_width(dc, T("Indirizzo:"));
    SelectObject(dc, of);
    ReleaseDC(g_app.main, dc);

    MoveWindow(tb_wnd, GRIP_W, y + 1, cx - GRIP_W - 2, TB_H - 2, TRUE);
    y += TB_H + 2;

    if (g_app.links_visible) {
        ShowWindow(links_wnd, SW_SHOWNA);
        MoveWindow(links_wnd, GRIP_W, y + 1, cx - GRIP_W - 2, LINKS_H - 2, TRUE);
        y += LINKS_H + 2;
    } else ShowWindow(links_wnd, SW_HIDE);

    addr_y = y;
    ay = y + (ADDR_H - 22) / 2;
    cbx = GRIP_W + addr_label_w + 8;
    MoveWindow(g_app.go_btn, cx - 4 - go_w, ay, go_w, 22, TRUE);
    MoveWindow(g_app.addr_cb, cbx, ay, cx - 4 - go_w - 6 - cbx, 240, TRUE);
    y += ADDR_H + 2;
    if (tabs_window()) {                                   /* schede */
        MoveWindow(tabs_window(), 2, y, cx - 4, TABS_H, TRUE);
        y += TABS_H;
    }

    MoveWindow(status_wnd, 0, cy - STATUS_H, cx, STATUS_H, TRUE);
    SetRect(&grip_rc, cx - 16, cy - 16, cx, cy);

    if (g_app.side_visible) {
        int sw = cx >= 760 ? SIDE_W : cx * 28 / 100;       /* 640x480: narrower */
        ShowWindow(side_wnd, SW_SHOWNA);
        MoveWindow(side_wnd, 2, y + 2, sw, cy - STATUS_H - y - 4, TRUE);
        SetRect(view, sw + 6, y + 2, cx - 2, cy - STATUS_H - 2);
    } else {
        ShowWindow(side_wnd, SW_HIDE);
        SetRect(view, 2, y + 2, cx - 2, cy - STATUS_H - 2);
    }
}

static void band(HDC dc, int y, int h, int cx)
{
    RECT g, e;
    SetRect(&g, 3, y + 3, 6, y + h - 3);                   /* rebar-style grip */
    DrawEdge(dc, &g, BDR_RAISEDINNER, BF_RECT);
    SetRect(&e, 0, y + h, cx, y + h + 2);
    DrawEdge(dc, &e, EDGE_ETCHED, BF_TOP);
}

void chrome_paint_bands(HDC dc)
{
    RECT rc, t;
    int y = 0;
    HGDIOBJ of = SelectObject(dc, ui_font);
    GetClientRect(g_app.main, &rc);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    band(dc, y, TB_H, rc.right);
    y += TB_H + 2;
    if (g_app.links_visible) { band(dc, y, LINKS_H, rc.right); y += LINKS_H + 2; }
    band(dc, y, ADDR_H, rc.right);
    SetRect(&t, GRIP_W + 2, y, GRIP_W + addr_label_w + 6, y + ADDR_H);
    DrawTextA(dc, T("Indirizzo:"), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
}

int chrome_hit_grip(int x, int y)
{
    POINT pt;
    pt.x = x; pt.y = y;
    return !IsZoomed(g_app.main) && PtInRect(&grip_rc, pt);
}

void chrome_refresh(void)
{
    if (tb_wnd) InvalidateRect(tb_wnd, NULL, FALSE);
    if (links_wnd) InvalidateRect(links_wnd, NULL, TRUE);
    if (side_wnd) InvalidateRect(side_wnd, NULL, FALSE);
    if (status_wnd) InvalidateRect(status_wnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ */
/* Init / shutdown                                                     */
/* ------------------------------------------------------------------ */
static int reg(HINSTANCE inst, const char *name, WNDPROC fn)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.hInstance = inst;
    wc.lpfnWndProc = fn;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = name;
    return RegisterClassA(&wc) != 0;
}

int chrome_init(HINSTANCE inst)
{
    static const WORD pattern[8] = { 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA };
    LOGFONTA lf;
    HDC sdc;

    bm_tb    = (HBITMAP)LoadImageA(inst, MAKEINTRESOURCE(IDB_TOOLBAR), IMAGE_BITMAP, 0, 0, 0);
    bm_small = (HBITMAP)LoadImageA(inst, MAKEINTRESOURCE(IDB_SMALL), IMAGE_BITMAP, 0, 0, 0);
    bm_throb = (HBITMAP)LoadImageA(inst, MAKEINTRESOURCE(IDB_THROBBER), IMAGE_BITMAP, 0, 0, 0);
    if (!bm_tb || !bm_small || !bm_throb) return 0;
    bm_tb_mask = make_mask(bm_tb);
    bm_small_mask = make_mask(bm_small);
    sdc = GetDC(NULL);
    art_dc = CreateCompatibleDC(sdc);
    ReleaseDC(NULL, sdc);
    art_old = SelectObject(art_dc, bm_small);

    bm_pattern = CreateBitmap(8, 8, 1, 1, pattern);
    br_checked = CreatePatternBrush(bm_pattern);

    ui_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    GetObjectA(ui_font, sizeof lf, &lf);
    lf.lfWeight = FW_BOLD;
    ui_bold = CreateFontIndirectA(&lf);
    detect_cpu();

    return reg(inst, "NZToolbar", tb_proc) && reg(inst, "NZLinks", links_proc) &&
           reg(inst, "NZSide", side_proc) && reg(inst, "NZStatus", status_proc);
}

void chrome_create(HWND parent)
{
    HINSTANCE inst = g_app.inst;
    tb_wnd     = CreateWindowA("NZToolbar", "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, parent, NULL, inst, NULL);
    links_wnd  = CreateWindowA("NZLinks", "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, parent, NULL, inst, NULL);
    side_wnd   = CreateWindowA("NZSide", "", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10, parent, NULL, inst, NULL);
    status_wnd = CreateWindowA("NZStatus", "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, parent, (HMENU)IDC_STATUS, inst, NULL);
}

void chrome_shutdown(void)
{
    if (art_dc) { SelectObject(art_dc, art_old); DeleteDC(art_dc); art_dc = NULL; }
    if (bm_tb) DeleteObject(bm_tb);
    if (bm_tb_mask) DeleteObject(bm_tb_mask);
    if (bm_small) DeleteObject(bm_small);
    if (bm_small_mask) DeleteObject(bm_small_mask);
    if (bm_throb) DeleteObject(bm_throb);
    if (br_checked) DeleteObject(br_checked);
    if (bm_pattern) DeleteObject(bm_pattern);
    if (ui_bold) DeleteObject(ui_bold);
    bm_tb = bm_tb_mask = bm_small = bm_small_mask = bm_throb = bm_pattern = NULL;
    br_checked = NULL; ui_bold = NULL;
}
