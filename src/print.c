/*
 * print.c - NotZilla 98: print the current page as plain formatted text
 *
 * Uses only the Win95 print path: PrintDlgA (comdlg32) -> StartDocA ->
 * DrawTextA per paragraph with manual page breaks. Fonts are created for
 * the printer resolution and deleted at the end.
 */
#include "app.h"
#include <commdlg.h>
#include <stdio.h>
#include <string.h>

#define PARA_MAX 8192

typedef struct {
    HDC dc; int x, y, w, bottom, page, lh;
    HFONT body, head, small;
} pr_ctx;

static void pr_footer(pr_ctx *p)
{
    char foot[64];
    RECT r;
    HGDIOBJ of = SelectObject(p->dc, p->small);
    snprintf(foot, sizeof foot, T("NotZilla 98 - pagina %d"), p->page);
    SetRect(&r, p->x, p->bottom + p->lh / 2, p->x + p->w, p->bottom + p->lh * 2);
    DrawTextA(p->dc, foot, -1, &r, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(p->dc, of);
}

static void pr_newpage(pr_ctx *p)
{
    pr_footer(p);
    EndPage(p->dc);
    StartPage(p->dc);
    p->page++;
    p->y = p->lh * 2;
}

static void pr_para(pr_ctx *p, const char *s, int n, HFONT f, int gap)
{
    RECT r;
    int h;
    HGDIOBJ of;
    while (n > 0 && *s == ' ') { s++; n--; }
    if (n <= 0) return;
    of = SelectObject(p->dc, f);
    SetRect(&r, p->x, 0, p->x + p->w, 0);
    h = DrawTextA(p->dc, s, n, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (p->y + h > p->bottom && p->y > p->lh * 2) pr_newpage(p);
    SetRect(&r, p->x, p->y, p->x + p->w, p->y + h);
    DrawTextA(p->dc, s, n, &r, DT_WORDBREAK | DT_NOPREFIX);
    p->y += h + gap;
    SelectObject(p->dc, of);
}

void print_page(HWND owner)
{
    static char para[PARA_MAX];
    PRINTDLGA pd;
    DOCINFOA di;
    pr_ctx p;
    uint32_t n, i;
    const sp_token *t = sp_tokens(g_app.parser, &n);
    const char *pool = sp_pool(g_app.parser);
    int np = 0, dpi, heading = 0;

    memset(&pd, 0, sizeof pd);
    pd.lStructSize = sizeof pd;
    pd.hwndOwner = owner;
    pd.Flags = PD_RETURNDC | PD_NOPAGENUMS | PD_NOSELECTION;
    if (!PrintDlgA(&pd) || !pd.hDC) return;

    memset(&p, 0, sizeof p);
    p.dc = pd.hDC;
    dpi = GetDeviceCaps(p.dc, LOGPIXELSY);
    p.body  = CreateFontA(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_ROMAN, "Times New Roman");
    p.head  = CreateFontA(-MulDiv(14, dpi, 72), 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "Arial");
    p.small = CreateFontA(-MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, FF_SWISS, "Arial");
    p.lh = MulDiv(12, dpi, 72);
    p.x = GetDeviceCaps(p.dc, LOGPIXELSX) * 2 / 3;                 /* ~1.7 cm margins */
    p.w = GetDeviceCaps(p.dc, HORZRES) - 2 * p.x;
    p.bottom = GetDeviceCaps(p.dc, VERTRES) - p.lh * 3;
    p.y = p.lh * 2;
    p.page = 1;

    memset(&di, 0, sizeof di);
    di.cbSize = sizeof di;
    di.lpszDocName = *sp_title(g_app.parser) ? sp_title(g_app.parser) : g_app.url;
    if (StartDocA(p.dc, &di) > 0) {
        StartPage(p.dc);
        pr_para(&p, g_app.url, (int)strlen(g_app.url), p.small, p.lh);
        for (i = 0; i <= n; i++) {
            int type = i < n ? t[i].type : TOK_PARA;
            if (type == TOK_TEXT) {
                uint32_t k = t[i].len;
                if (np + (int)k >= PARA_MAX) k = (uint32_t)(PARA_MAX - np - 1);
                memcpy(para + np, pool + t[i].off, k); np += (int)k;
            } else if (type == TOK_IMG && !g_app.opt_testo && t[i].len) {
                int k = snprintf(para + np, (size_t)(PARA_MAX - np), "[Immagine: %.*s] ", (int)t[i].len, pool + t[i].off);
                if (k > 0) np += k;
                if (np > PARA_MAX - 1) np = PARA_MAX - 1;
            } else if (type == TOK_LIST_ITEM) {
                pr_para(&p, para, np, heading ? p.head : p.body, p.lh / 4); np = 0;
                para[np++] = '\x95'; para[np++] = ' ';
            } else if (type == TOK_PARA || type == TOK_HEADING || type == TOK_BLOCK_END ||
                       type == TOK_BR || type == TOK_HR || type == TOK_LIST_END || type == TOK_TR ||
                       type == TOK_TD || type == TOK_TABLE || type == TOK_TABLE_END) {
                pr_para(&p, para, np, heading ? p.head : p.body, heading ? p.lh / 2 : p.lh / 3);
                np = 0;
                if (type == TOK_HEADING) heading = 1;
                else if (type == TOK_BLOCK_END) heading = 0;
            }
        }
        pr_footer(&p);
        EndPage(p.dc);
        EndDoc(p.dc);
    }
    DeleteObject(p.body); DeleteObject(p.head); DeleteObject(p.small);
    DeleteDC(p.dc);
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
}
