/*
 * download.c - Download manager (Strumenti > Download, Ctrl+J)
 *
 * Files the browser does not show (zip, exe, pdf, ...) are saved to disk:
 * the user picks folder and name in the standard Save dialog (the last
 * folder is remembered in NOTZILLA.INI [Download] Cartella), then one
 * worker thread per file (at most DL_RUN at once, the rest wait) writes
 * NAME.part and renames it when complete. A failed or stopped download
 * can be resumed with "Riprova": if the server accepts Range, it goes on
 * from the bytes already on disk. The window shows name, progress bar,
 * size, speed and state; nothing in it needs comctl32.
 *
 * Win98 notes: plain CreateFileA/WriteFile/MoveFileA; CreateThread gets
 * a real thread-id pointer; na_prepare() (entropy) runs on the UI thread.
 */
#include "app.h"
#include "net_async.h"
#include <stdlib.h>
#include <string.h>

#define DL_MAX   16
#define DL_RUN   3
#define ROW_H    44
#define DL_CAP   0x7FFFFFF0u                 /* 2 GB: the most a long counts */

enum { S_WAIT, S_RUN, S_DONE, S_ERR, S_STOP };

typedef struct {
    int            used, state;
    char           url[URL_MAX];
    char           path[MAX_PATH];           /* final file */
    char           part[MAX_PATH + 8];       /* while downloading */
    char           name[MAX_PATH];
    volatile long  got, total, cancel;       /* total -1 = unknown */
    long           base;                     /* bytes already on disk when resumed */
    char           error[200];
    HANDLE         th, file;
    net_request    req;
    char           range[64];
    DWORD          t0, last_t;
    long           last_got, speed;          /* bytes per second */
} dl_t;

static dl_t   dls[DL_MAX];
static HWND   dl_wnd, btn_stop, btn_retry, btn_folder, btn_clear;
static int    sel = -1, top;
static char   last_dir[MAX_PATH];

/* ------------------------------------------------------------------ */
/* Names                                                               */
/* ------------------------------------------------------------------ */
static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* %xx decoding, then characters Windows refuses in a file name -> '_' */
static void clean_name(const char *in, size_t n, char *out, size_t cap)
{
    size_t i, o = 0;
    for (i = 0; i < n && in[i] && o + 1 < cap; i++) {
        int c = (unsigned char)in[i];
        if (c == '%' && i + 2 < n && hexv(in[i + 1]) >= 0 && hexv(in[i + 2]) >= 0) {
            c = hexv(in[i + 1]) * 16 + hexv(in[i + 2]);
            i += 2;
        }
        if (c < 32 || strchr("\\/:*?\"<>|", c)) c = '_';
        out[o++] = (char)c;
    }
    out[o] = 0;
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;   /* Windows drops them */
}

/* filename from Content-Disposition, else from the last segment of the URL */
static void guess_name(const char *url, const char *disp, char *out, size_t cap)
{
    const char *p;
    out[0] = 0;
    if (disp && (p = strstr(disp, "filename=")) != NULL) {
        const char *e;
        p += 9;
        if (*p == '"') { p++; e = strchr(p, '"'); }
        else { e = p; while (*e && *e != ';') e++; }
        if (!e) e = p + strlen(p);
        clean_name(p, (size_t)(e - p), out, cap);
    }
    if (!out[0]) {
        const char *s = url, *q, *slash;
        if ((q = strstr(s, "://")) != NULL) s = q + 3;
        q = s + strcspn(s, "?#");
        slash = s;
        for (p = s; p < q; p++) if (*p == '/') slash = p + 1;
        if (slash > s && slash < q) clean_name(slash, (size_t)(q - slash), out, cap);
    }
    if (!out[0]) sb_snprintf(out, cap, "download.bin");
}

static void fmt_size(long n, char *out, size_t cap)
{
    if (n < 0) sb_snprintf(out, cap, "?");
    else if (n < 1024) sb_snprintf(out, cap, "%ld byte", n);
    else if (n < 1024L * 1024) sb_snprintf(out, cap, "%ld KB", n / 1024);
    else sb_snprintf(out, cap, "%ld.%ld MB", n / (1024L * 1024), (n % (1024L * 1024)) * 10 / (1024L * 1024));
}

/* ------------------------------------------------------------------ */
/* Worker thread                                                       */
/* ------------------------------------------------------------------ */
static int w_header(void *u, int status, const char *final_url, const char *ct, long len)
{
    dl_t *d = (dl_t *)u;
    (void)final_url; (void)ct;
    if (status != 200 && status != 206) {
        sb_snprintf(d->error, sizeof d->error, T("il server ha risposto %d"), status);
        return 1;
    }
    if (status == 200 && d->base) {                   /* no Range support: from the start */
        d->base = 0;
        SetFilePointer(d->file, 0, NULL, FILE_BEGIN);
        SetEndOfFile(d->file);
    }
    InterlockedExchange(&d->total, len >= 0 ? d->base + len : -1);
    return 0;
}

static int w_data(void *u, const char *p, size_t n)
{
    dl_t *d = (dl_t *)u;
    DWORD wr = 0;
    if (!WriteFile(d->file, p, (DWORD)n, &wr, NULL) || wr != n) {
        sb_snprintf(d->error, sizeof d->error, T("impossibile scrivere sul disco (pieno?)"));
        return 1;
    }
    InterlockedExchange(&d->got, d->base + (long)d->req.received + (long)n);
    return d->cancel != 0;
}

static DWORD WINAPI worker(LPVOID arg)
{
    dl_t *d = (dl_t *)arg;
    int rc;
    d->error[0] = 0;
    d->file = CreateFileA(d->part, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (d->file == INVALID_HANDLE_VALUE) {
        sb_snprintf(d->error, sizeof d->error, T("impossibile creare il file"));
        d->state = S_ERR;
        return 0;
    }
    d->base = (long)GetFileSize(d->file, NULL);
    if (d->base < 0 || d->base == (long)INVALID_FILE_SIZE) d->base = 0;
    SetFilePointer(d->file, 0, NULL, FILE_END);
    d->range[0] = 0;
    if (d->base > 0) sb_snprintf(d->range, sizeof d->range, "Range: bytes=%ld-\r\n", d->base);
    InterlockedExchange(&d->got, d->base);
    sb_snprintf(d->req.url, sizeof d->req.url, "%s", d->url);
    d->req.extra_headers = d->range[0] ? d->range : NULL;
    d->req.accept = "*/*";
    d->req.post = NULL; d->req.post_len = 0;
    d->req.max_bytes = DL_CAP;
    d->req.cancel = &d->cancel;
    d->req.on_header = w_header;
    d->req.on_data = w_data;
    d->req.user = d;
    rc = net_fetch(&d->req);
    CloseHandle(d->file);
    d->file = INVALID_HANDLE_VALUE;
    if (d->cancel) { d->state = S_STOP; return 0; }
    if (rc != NET_OK || d->error[0] || d->req.truncated ||
        (d->total > 0 && d->got < d->total)) {
        if (!d->error[0]) sb_snprintf(d->error, sizeof d->error, "%s", d->req.error[0] ? d->req.error : T("trasferimento interrotto"));
        d->state = S_ERR;
        return 0;
    }
    DeleteFileA(d->path);                                  /* the user already said "overwrite" */
    if (!MoveFileA(d->part, d->path)) {
        sb_snprintf(d->error, sizeof d->error, T("impossibile rinominare %s"), d->part);
        d->state = S_ERR;
        return 0;
    }
    d->state = S_DONE;
    return 0;
}

static void start_waiting(void)
{
    int i, running = 0;
    for (i = 0; i < DL_MAX; i++) if (dls[i].used && dls[i].state == S_RUN) running++;
    for (i = 0; i < DL_MAX && running < DL_RUN; i++) {
        dl_t *d = &dls[i];
        DWORD tid;
        if (!d->used || d->state != S_WAIT) continue;
        if (d->th) { CloseHandle(d->th); d->th = NULL; }
        memset(&d->req, 0, sizeof d->req);
        na_prepare(&d->req);                               /* UI thread: clock + entropy */
        d->cancel = 0;
        d->got = 0; d->total = -1; d->speed = 0; d->last_got = 0;
        d->t0 = d->last_t = GetTickCount();
        d->state = S_RUN;
        d->th = CreateThread(NULL, 0, worker, d, 0, &tid);
        if (!d->th) { d->state = S_ERR; sb_snprintf(d->error, sizeof d->error, T("memoria insufficiente")); continue; }
        running++;
    }
}

/* ------------------------------------------------------------------ */
/* Window                                                              */
/* ------------------------------------------------------------------ */
enum { B_STOP = 1, B_RETRY, B_FOLDER, B_CLEAR };

static int count(void)
{
    int i, n = 0;
    for (i = 0; i < DL_MAX; i++) if (dls[i].used) n++;
    return n;
}

/* the k-th used slot (rows are in slot order) */
static int slot_of_row(int k)
{
    int i;
    for (i = 0; i < DL_MAX; i++) if (dls[i].used && k-- == 0) return i;
    return -1;
}

static void update_buttons(void)
{
    dl_t *d = sel >= 0 ? &dls[sel] : NULL;
    if (!dl_wnd) return;
    EnableWindow(btn_stop, d && (d->state == S_RUN || d->state == S_WAIT));
    EnableWindow(btn_retry, d && (d->state == S_ERR || d->state == S_STOP));
    EnableWindow(btn_folder, d != NULL);
}

static void paint_rows(HDC dc, const RECT *area)
{
    int k, i, y = area->top;
    HGDIOBJ of = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    HBRUSH bar = CreateSolidBrush(RGB(0, 0, 128));
    HBRUSH barok = CreateSolidBrush(RGB(0, 128, 0));
    HBRUSH barbad = CreateSolidBrush(RGB(128, 0, 0));
    FillRect(dc, area, (HBRUSH)GetStockObject(WHITE_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    if (!count()) {
        RECT t = *area;
        SetTextColor(dc, RGB(96, 96, 96));
        DrawTextA(dc, T("Nessun download. Clicca un collegamento a un file (.zip, .exe, ...) o usa il tasto destro: Salva collegamento con nome."),
                  -1, &t, DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
    for (k = top; (i = slot_of_row(k)) >= 0 && y < area->bottom; k++, y += ROW_H) {
        dl_t *d = &dls[i];
        RECT r, pb, t;
        char a[40], b[40], line[300];
        long got = d->got, tot = d->total;
        SetRect(&r, area->left, y, area->right, y + ROW_H);
        if (i == sel) FillRect(dc, &r, GetSysColorBrush(COLOR_HIGHLIGHT));
        SetTextColor(dc, i == sel ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(0, 0, 0));
        SetRect(&t, r.left + 6, y + 3, r.right - 6, y + 17);
        DrawTextA(dc, d->name, -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        /* progress bar */
        SetRect(&pb, r.left + 6, y + 19, r.right - 6, y + 27);
        FrameRect(dc, &pb, (HBRUSH)GetStockObject(GRAY_BRUSH));
        InflateRect(&pb, -1, -1);
        FillRect(dc, &pb, (HBRUSH)GetStockObject(LTGRAY_BRUSH));
        if (d->state == S_DONE) FillRect(dc, &pb, barok);
        else if (tot > 0) {
            RECT f = pb;
            f.right = f.left + (int)((double)(pb.right - pb.left) * (double)got / (double)tot);
            if (f.right > pb.right) f.right = pb.right;
            FillRect(dc, &f, d->state == S_ERR || d->state == S_STOP ? barbad : bar);
        }
        fmt_size(got, a, sizeof a);
        fmt_size(tot, b, sizeof b);
        switch (d->state) {
        case S_WAIT: sb_snprintf(line, sizeof line, T("In attesa...")); break;
        case S_RUN:
            if (tot > 0) {
                char sp[40];
                long eta = d->speed > 0 ? (tot - got) / d->speed : -1;
                fmt_size(d->speed, sp, sizeof sp);
                if (eta >= 0) sb_snprintf(line, sizeof line, T("%s di %s - %s/s - mancano %ld:%02ld"), a, b, sp, eta / 60, eta % 60);
                else sb_snprintf(line, sizeof line, T("%s di %s"), a, b);
            } else sb_snprintf(line, sizeof line, T("%s scaricati"), a);
            break;
        case S_DONE: sb_snprintf(line, sizeof line, T("Completato: %s - %s"), a, d->path); break;
        case S_STOP: sb_snprintf(line, sizeof line, T("Fermato a %s (Riprova per continuare)"), a); break;
        default:     sb_snprintf(line, sizeof line, T("Errore: %s"), d->error); break;
        }
        SetRect(&t, r.left + 6, y + 28, r.right - 6, y + ROW_H - 1);
        DrawTextA(dc, line, -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(dc, of);
    DeleteObject(bar); DeleteObject(barok); DeleteObject(barbad);
}

static void list_rect(HWND w, RECT *r)
{
    GetClientRect(w, r);
    r->left += 6; r->top += 6; r->right -= 6; r->bottom -= 40;
}

static void layout(HWND w)
{
    RECT rc;
    int y, bw = 120;
    GetClientRect(w, &rc);
    y = rc.bottom - 32;
    MoveWindow(btn_stop, 6, y, 90, 24, TRUE);
    MoveWindow(btn_retry, 102, y, 90, 24, TRUE);
    MoveWindow(btn_folder, 198, y, bw, 24, TRUE);
    MoveWindow(btn_clear, rc.right - 6 - bw, y, bw, 24, TRUE);
}

static void open_folder(const dl_t *d)
{
    char cmd[MAX_PATH * 2 + 32], win[MAX_PATH];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    if (!GetWindowsDirectoryA(win, sizeof win)) return;
    if (d->state == S_DONE) sb_snprintf(cmd, sizeof cmd, "\"%s\\explorer.exe\" /select,\"%s\"", win, d->path);
    else {
        char dir[MAX_PATH], *s;
        sb_snprintf(dir, sizeof dir, "%s", d->path);
        s = strrchr(dir, '\\');
        if (s) *s = 0;
        sb_snprintf(cmd, sizeof cmd, "\"%s\\explorer.exe\" \"%s\"", win, dir);
    }
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static void clear_finished(void)
{
    int i;
    for (i = 0; i < DL_MAX; i++) {
        dl_t *d = &dls[i];
        if (!d->used || d->state == S_RUN || d->state == S_WAIT) continue;
        if (d->th) { CloseHandle(d->th); d->th = NULL; }
        if (d->state != S_DONE) DeleteFileA(d->part);    /* nobody will resume it */
        d->used = 0;
    }
    sel = -1; top = 0;
}

static LRESULT CALLBACK dl_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        btn_stop = CreateWindowA("BUTTON", T("&Ferma"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, w, (HMENU)B_STOP, g_app.inst, NULL);
        btn_retry = CreateWindowA("BUTTON", T("&Riprova"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, w, (HMENU)B_RETRY, g_app.inst, NULL);
        btn_folder = CreateWindowA("BUTTON", T("Apri &cartella"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, w, (HMENU)B_FOLDER, g_app.inst, NULL);
        btn_clear = CreateWindowA("BUTTON", T("&Pulisci elenco"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, w, (HMENU)B_CLEAR, g_app.inst, NULL);
        SendMessageA(btn_stop, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(btn_retry, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(btn_folder, WM_SETFONT, (WPARAM)f, 0);
        SendMessageA(btn_clear, WM_SETFONT, (WPARAM)f, 0);
        SetTimer(w, 1, 500, NULL);
        return 0;
    }
    case WM_SIZE:
        layout(w);
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_TIMER: {
        int i;
        DWORD now = GetTickCount();
        for (i = 0; i < DL_MAX; i++) {
            dl_t *d = &dls[i];
            if (!d->used || d->state != S_RUN) continue;
            if (now - d->last_t >= 1000) {                 /* speed over the last second or so */
                long g = d->got;
                d->speed = (long)((double)(g - d->last_got) * 1000.0 / (double)(now - d->last_t));
                if (d->speed < 0) d->speed = 0;
                d->last_got = g; d->last_t = now;
            }
            if (d->th && WaitForSingleObject(d->th, 0) == WAIT_OBJECT_0) { CloseHandle(d->th); d->th = NULL; }
        }
        start_waiting();
        update_buttons();
        {
            RECT r;
            list_rect(w, &r);
            InvalidateRect(w, &r, FALSE);
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps), mem;
        RECT r, full;
        HBITMAP bm = NULL;
        list_rect(w, &r);
        GetClientRect(w, &full);
        FillRect(dc, &full, GetSysColorBrush(COLOR_3DFACE));
        mem = CreateCompatibleDC(dc);
        if (mem) bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
        if (bm) {
            HGDIOBJ ob = SelectObject(mem, bm);
            paint_rows(mem, &r);
            BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, mem, r.left, r.top, SRCCOPY);
            SelectObject(mem, ob);
            DeleteObject(bm);
        } else paint_rows(dc, &r);
        if (mem) DeleteDC(mem);
        InflateRect(&r, 1, 1);
        DrawEdge(dc, &r, EDGE_SUNKEN, BF_RECT);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        RECT r;
        int y = (short)HIWORD(lp);
        list_rect(w, &r);
        if (y >= r.top && y < r.bottom) {
            sel = slot_of_row(top + (y - r.top) / ROW_H);
            update_buttons();
            InvalidateRect(w, NULL, FALSE);
            if (msg == WM_LBUTTONDBLCLK && sel >= 0) open_folder(&dls[sel]);
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        top += (short)HIWORD(wp) > 0 ? -1 : 1;
        if (top > count() - 1) top = count() - 1;
        if (top < 0) top = 0;
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_COMMAND:
        if (sel >= 0 && LOWORD(wp) == B_STOP) {
            dl_t *d = &dls[sel];
            if (d->state == S_WAIT) d->state = S_STOP;
            else InterlockedExchange(&d->cancel, 1);
        } else if (sel >= 0 && LOWORD(wp) == B_RETRY) {
            dls[sel].state = S_WAIT;
            dls[sel].error[0] = 0;
            start_waiting();
        } else if (sel >= 0 && LOWORD(wp) == B_FOLDER) open_folder(&dls[sel]);
        else if (LOWORD(wp) == B_CLEAR) clear_finished();
        update_buttons();
        InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = 470;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = 200;
        return 0;
    case WM_CLOSE:
        ShowWindow(w, SW_HIDE);                           /* downloads go on */
        return 0;
    case WM_DESTROY:
        KillTimer(w, 1);
        dl_wnd = NULL;
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

void dl_window_show(void)
{
    if (!dl_wnd) {
        WNDCLASSA wc;
        RECT mr;
        memset(&wc, 0, sizeof wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = dl_proc;
        wc.hInstance = g_app.inst;
        wc.hIcon = LoadIconA(g_app.inst, MAKEINTRESOURCEA(1));
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = "NZDownloads";
        RegisterClassA(&wc);
        GetWindowRect(g_app.main, &mr);
        dl_wnd = CreateWindowExA(WS_EX_TOOLWINDOW, "NZDownloads", T("Download - NotZilla 98"),
                                 WS_OVERLAPPEDWINDOW, mr.left + 60, mr.top + 80, 520, 300,
                                 g_app.main, NULL, g_app.inst, NULL);
        if (!dl_wnd) return;
    }
    ShowWindow(dl_wnd, SW_SHOWNORMAL);
    SetForegroundWindow(dl_wnd);
    update_buttons();
}

/* ------------------------------------------------------------------ */
/* Starting a download                                                 */
/* ------------------------------------------------------------------ */
static void load_dir(void)
{
    if (last_dir[0]) return;
    GetPrivateProfileStringA("Download", "Cartella", "", last_dir, sizeof last_dir, prefs_path());
    if (!last_dir[0] || GetFileAttributesA(last_dir) == INVALID_FILE_ATTRIBUTES) {
        sb_snprintf(last_dir, sizeof last_dir, "%sDOWNLOAD", app_data_dir());
        CreateDirectoryA(last_dir, NULL);
    }
}

/* ask where to save url (Save dialog), then queue it; size = -1 if unknown */
void dl_offer(const char *url, const char *disposition, long size)
{
    OPENFILENAMEA of;
    char path[MAX_PATH], name[MAX_PATH], title[200], sz[40], *s;
    int i, slot = -1;
    if (!url || !*url) return;
    for (i = 0; i < DL_MAX && slot < 0; i++) if (!dls[i].used) slot = i;
    if (slot < 0) {
        MessageBoxA(g_app.main, T("Troppi download nell'elenco: usa Pulisci elenco nella finestra Download."), SB_APPNAME, MB_ICONINFORMATION);
        dl_window_show();
        return;
    }
    load_dir();
    guess_name(url, disposition, name, sizeof name);
    sb_snprintf(path, sizeof path, "%s", name);
    fmt_size(size, sz, sizeof sz);
    sb_snprintf(title, sizeof title, size >= 0 ? T("Salva il file (%s)") : T("Salva il file"), sz);
    app_file_dialog(&of);
    of.lpstrFilter = "Tutti i file (*.*)\0*.*\0";
    of.lpstrFile = path;
    of.nMaxFile = sizeof path;
    of.lpstrInitialDir = last_dir;
    of.lpstrTitle = title;
    of.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameA(&of)) return;
    sb_snprintf(last_dir, sizeof last_dir, "%s", path);
    s = strrchr(last_dir, '\\');
    if (s) *s = 0;
    WritePrivateProfileStringA("Download", "Cartella", last_dir, prefs_path());

    memset(&dls[slot], 0, sizeof dls[slot]);
    dls[slot].used = 1;
    dls[slot].state = S_WAIT;
    dls[slot].total = size >= 0 ? size : -1;
    dls[slot].file = INVALID_HANDLE_VALUE;
    sb_snprintf(dls[slot].url, sizeof dls[slot].url, "%s", url);
    sb_snprintf(dls[slot].path, sizeof dls[slot].path, "%s", path);
    sb_snprintf(dls[slot].part, sizeof dls[slot].part, "%s.part", path);
    s = strrchr(path, '\\');
    sb_snprintf(dls[slot].name, sizeof dls[slot].name, "%s", s ? s + 1 : path);
    DeleteFileA(dls[slot].part);                          /* a fresh start */
    sel = slot;
    dl_window_show();
    start_waiting();
}

int dl_active(void)
{
    int i, n = 0;
    for (i = 0; i < DL_MAX; i++) if (dls[i].used && (dls[i].state == S_RUN || dls[i].state == S_WAIT)) n++;
    return n;
}

/* closing the browser: stop everything, leave .part files for nobody */
void dl_shutdown(void)
{
    int i;
    for (i = 0; i < DL_MAX; i++) if (dls[i].used) InterlockedExchange(&dls[i].cancel, 1);
    for (i = 0; i < DL_MAX; i++) {
        dl_t *d = &dls[i];
        if (!d->used) continue;
        if (d->th) {
            WaitForSingleObject(d->th, 3000);
            CloseHandle(d->th);
            d->th = NULL;
        }
        if (d->state != S_DONE) DeleteFileA(d->part);
    }
    if (dl_wnd) DestroyWindow(dl_wnd);
}
