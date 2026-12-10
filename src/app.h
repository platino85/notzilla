/*
 * app.h - NotZilla 98 (Win98 SafeBrowser engine): shared application state
 */
#ifndef SB_APP_H
#define SB_APP_H

#define WIN32_LEAN_AND_MEAN
#ifndef WINVER
#define WINVER 0x0400          /* Windows 95/98/NT4 API surface only */
#endif
#include <windows.h>
#include <commdlg.h>
#include "lang.h"
#include "compat.h"
#include "stream_parser.h"
#include "qr_render.h"
#include "url.h"
#include "image.h"

#define SB_APPNAME   "NotZilla 98"
#define SB_FULLNAME  "NotZilla 98 - Web Translator Edition"
#define SB_VERSION   "0.5"
#define SB_HOME      "about:home"
#define SB_HISTORY   32
/* YouTube instances: [Video] Ultima, Istanza, Riserva, Istanze (comma lists), then built-ins (extractors.c) */
#define WM_YT_FOUND     (WM_APP + 0x60)   /* lParam = malloc'd instance, or 0 + wParam 1 = search over */
#define WM_YT_DISCOVER  (WM_APP + 0x61)   /* from the video thread: please start the search */
#define SB_MAX_FAVS  64
#define SB_MAX_FOLDERS 16

/* Commands shared by toolbar, menus, links bar and sidebar */
enum {
    CMD_BACK = 100, CMD_FWD, CMD_STOP, CMD_RELOAD, CMD_HOME,
    CMD_SEARCH, CMD_FAVS, CMD_HISTORY, CMD_PRINT, CMD_QR,
    CMD_PONTE, CMD_DIETA, CMD_TESTO, CMD_ADBLOCK,            /* toolbar ends here */
    CMD_GO, CMD_OPEN, CMD_EXIT, CMD_COPYURL, CMD_SIDEBAR, CMD_LINKSBAR,
    CMD_ADDFAV, CMD_ABOUT, CMD_HELP, CMD_OPTIONS, CMD_INFO,
    CMD_ENGINE0, CMD_ENGINE1, CMD_ENGINE2, CMD_ENGINE3,
    CMD_IMAGES, CMD_SIZE0, CMD_SIZE1, CMD_SIZE2, CMD_SIZE3, CMD_SIZE4,
    CMD_DOWNLOAD, CMD_EXTRACTORS, CMD_COPY, CMD_SELALL, CMD_SAVEAS, CMD_CUT, CMD_PASTE, CMD_READLIST, CMD_READER, CMD_NEWTAB, CMD_CLOSETAB,
    CMD_LANG0, CMD_LANG1, CMD_LANG2, CMD_LANG3,                /* Strumenti > Lingua: LANG_IT.. */
    CMD_DLMGR,                                                /* Download window (Ctrl+J) */
    CMD_YTLOGIN,                                              /* Strumenti > Accesso a YouTube */
    CMD_JS0, CMD_JS1, CMD_JS2,                                /* [JS] Visualizza > JavaScript: off/auto/always */
    CMD_NEWS_BASE = 560,                                      /* + Notizie menu entry */
    CMD_FAV_BASE = 600,                                       /* + favourite index */
    CMD_FOLDER_BASE = 680,                                    /* + folder index (sidebar) */
    CMD_HIST_BASE = 700                                       /* + history index   */
};
enum { IDC_ADDR = 200, IDC_VIEW, IDC_STATUS, IDC_ENGINE, IDC_GOBTN, IDC_ADDRCB, IDC_TABS };
#define SB_MAX_TABS 12
#define TABS_H      26
/* sidebar "Centro NotZilla" tabs */
enum { SIDE_BOOKMARKS = 0, SIDE_EXTRACTORS, SIDE_HISTORY };

/* translation engines ("Motore") */
enum { ENGINE_MODERN = 0, ENGINE_HTML32, ENGINE_LYNX, ENGINE_PROXY };

/* pictures inside the page ("Moderno" engine), loaded after the text */
#define SB_MAX_PIMG   40
#define SB_PIMG_BUDGET (6u * 1024u * 1024u)       /* decoded bytes kept per page */
enum { PIMG_WAIT = 0, PIMG_LOADING, PIMG_OK, PIMG_FAIL };
typedef struct { uint16_t link; uint8_t state, want; sb_image img; } sb_pimg;

/* folder "" = top level (also shown on the Links bar) */
typedef struct { char folder[32]; char name[48]; char url[256]; } sb_fav;

typedef struct {
    HINSTANCE inst;
    HWND      main, addr, addr_cb, view, go_btn;   /* addr = edit inside the addr_cb combo */

    sp_parser      *parser;
    sp_boilerplate  bp;            /* cross-page header/menu dedup memory */

    char  url[URL_MAX];            /* page currently shown */
    char *hist[SB_HISTORY];
    int   hist_n, hist_pos;

    DWORD load_ms;
    char  conn_status[64];         /* "TLS 1.2 ..." / "Pagina locale" */
    int   loading, progress;       /* progress 0..100 */
    int   is_local;                /* about:/file: page */

    sb_image page_img;             /* YouTube thumbnail / image page (bits NULL = none) */

    int     show_qr;               /* draw page QR panel in the view */
    qr_code page_qr;
    char    qr_caption[128];

    /* NotZilla options (saved in NOTZILLA.INI) */
    int   opt_ponte, opt_dieta, opt_testo, opt_adblock, engine;
    int   side_visible, side_mode, links_visible;   /* side_mode = SIDE_* tab */
    char  ponte_host[128];
    sb_fav favs[SB_MAX_FAVS];
    int    nfavs;
    unsigned page_serial;          /* +1 for every new page (form controls are per page) */
    sb_pimg  pimg[SB_MAX_PIMG];
    int      npimg;
    size_t   pimg_bytes;
    int      opt_images;           /* 1 = load pictures, 0 = placeholders (click to load one) */
    int      text_size;            /* 0..4: Piccolissimo .. Molto grande (Moderno) */
    int      opt_reader;           /* Modalita' lettura: one calm column, no page colours */
    int      opt_js;               /* [JS] JavaScript: JS_OFF (default), JS_AUTO, JS_ALWAYS (js_page.h) */
} sb_app;

extern sb_app g_app;

/* main.c */
void app_navigate(const char *url, int add_history);
void app_follow_link(int link_id);
void app_back(void);
void app_forward(void);
void app_reload(void);
void app_stop(void);
void app_home(void);
void app_link_url(int link_id, char *out, size_t cap);   /* absolute URL of a link */
void app_post(const char *url, const char *body);         /* submit a POST form */
void app_copy_text(const char *text);                     /* CF_TEXT on the clipboard */
int  app_page_image(int link_id);   /* page picture index for a link id (registers it), -1 if none */
void app_load_image(int idx);       /* placeholder clicked: load this picture now */
void app_command(int cmd);                               /* every toolbar/menu command */
void app_net_message(WPARAM gen);                        /* WM_NET from the download thread */
void app_input_event(const MSG *m);                      /* entropy from keyboard/mouse */
void app_js_done(LPARAM lp);                             /* [JS] WM_NZJS_DONE from the script thread */

/* ui_win98.c: main window, menus, address row, page view, QR popup */
int  ui_init(HINSTANCE inst, int show);
void ui_shutdown(void);
void ui_page_changed(void);       /* new tokens: relayout + repaint + status */
void ui_relayout(void);           /* options changed: same tokens, new layout */
void ui_page_progress(void);      /* more tokens while loading: keep the scroll position */
void ui_update_status(void);
void ui_update_buttons(void);     /* toolbar/menu enabled + checked states */
void ui_show_qr_window(const char *url);
void ui_set_address(const char *url);
void ui_main_layout(void);
const char *ui_hover_url(void);
void ui_scroll_into_view(int doc_y, int h);
int  ui_copy_selection(void);          /* page selection -> clipboard; 0 if nothing selected */
void ui_select_all(void);

/* ui_forms.c: page forms as real controls */
void forms_layout_begin(void);
int  forms_place(uint32_t tok, int x, int y, int cx, int cy);
void forms_layout_end(HWND view, HFONT font, unsigned serial, int scroll_y, int view_h);
void forms_scroll(int scroll_y, int view_h);
int  forms_command(WPARAM wp, LPARAM lp);
void forms_destroy(void);
int  forms_has_focus(void);
int  forms_focus_first(int dir);
int  forms_select_width(HDC dc, const char *list);
void forms_submit_posted(void);
#define WM_FORM_SUBMIT (WM_APP + 0x50)        /* to the view: run a queued form submission */
size_t ui_layout_bytes(void);

/* ui_chrome.c: NotZilla toolbar, links bar, sidebar, status bar, throbber */
int  chrome_init(HINSTANCE inst);
void chrome_shutdown(void);
void chrome_create(HWND parent);
/* positions chrome windows + address-row controls, returns the view rect */
void chrome_layout(int cx, int cy, RECT *view);
void chrome_paint_bands(HDC dc);
int  chrome_hit_grip(int x, int y);   /* main-window client coords */  /* etched lines / band grips on the main window */
void chrome_refresh(void);        /* repaint toolbar, links, sidebar, status */
void chrome_set_loading(int on);
void chrome_draw_small(HDC dc, int icon, int x, int y);
enum { SI_PAGE, SI_GLOBE, SI_FOLDER, SI_FOLDER_OPEN, SI_LOCK, SI_BRIDGE, SI_COMPUTER, SI_STAR,
       SI_WIKI, SI_FROG, SI_68K, SI_OLDNET, SI_GNEWS, SI_REDDIT, SI_WEATHER, SI_YOUTUBE, SI_CONVERT };
int  chrome_url_icon(const char *url);    /* small icon for a site */

/* prefs.c */
void prefs_load(void);
void prefs_save(void);
/* video_win.c: NotZilla Video player (YouTube via Invidious / Piped) */
int  video_open(const char *url_or_id);   /* 0 if no video id in it */
void video_shutdown(void);
int  yt_discover_start(HWND notify);      /* background search for working instances */
int  yt_discover_running(void);
long yt_discover_seq(void);
int  yt_discover_result(long seq_before, char *out, size_t cap);
void yt_discover_shutdown(void);
const char *app_data_dir(void);          /* ends in '\\': exe folder or Documenti\\NotZilla98 */
void prefs_yt_instances(void);
int  prefs_lang_missing(void);           /* 1 = first start: ask the language */
int  ui_choose_language(HINSTANCE inst, int def);  /* first-start window */
void ui_language_changed(void);          /* rebuild menus and labels */
void tabs_relabel(void);           /* (re)load the instance list from the INI */
void prefs_yt_good(const char *inst);    /* this one works: [Video] Ultima= */
void app_yt_found(const char *inst, int over);
/* ui_tabs.c */
HWND tabs_create(HWND parent);
HWND tabs_window(void);
void tabs_notify(const NMHDR *n);
void tabs_new(void);
void tabs_close(int i);              /* -1 = current tab */
void tabs_next(int dir);
void tabs_set_title(const char *title);
void tabs_page_loaded(void);
void tabs_shutdown(void);
void tabs_open(const char *url, const char *label, int background); /* link in a new tab */
void tabs_reopen(void);              /* Ctrl+Shift+T */
void tabs_select_num(int n);         /* Ctrl+1..9 */
void tabs_loading(int on);
void app_new_window(const char *url); /* another notzilla98.exe on url */
void app_file_dialog(OPENFILENAMEA *of); /* zeroed, right size for Win9x / NT */
/* download.c */
void dl_offer(const char *url, const char *disposition, long size);  /* Save dialog, then download */
void dl_window_show(void);
int  dl_active(void);
void dl_shutdown(void);
/* yt_login.c: optional YouTube login with cookies.txt */
void yt_login_load(void);
int  yt_login_active(void);
void yt_login_headers(char *out, size_t cap, const char *origin);
void yt_login_dialog(HWND owner);
/* ddoverlay.c: DirectDraw YUY2 overlay for the video player */
int  dd_ov_open(HWND wnd, int w, int h, int disp_w, int disp_h);
int  dd_ov_active(void);
COLORREF dd_ov_key_rgb(void);
int  dd_ov_show(const unsigned char *yuy2, const RECT *cr);
void dd_ov_move(const RECT *cr);
void dd_ov_hide(void);
void dd_ov_close(void);
int  ui_get_scroll(void);
void ui_set_scroll(int y);
/* typed / visited addresses for the address bar (most recent first) */
#define SB_MRU 20
void prefs_mru_add(const char *url);
const char *prefs_mru(int i);          /* NULL past the end */
void prefs_add_fav(const char *name, const char *url);
/* distinct non-empty folder names in favourites order; returns count */
int  prefs_folders(const char *names[SB_MAX_FOLDERS]);
/* "Notizie" menu */
extern const sb_fav news_links[];
extern const int    n_news_links;
const char *prefs_path(void);

/* print.c */
void print_page(HWND owner);

#endif
