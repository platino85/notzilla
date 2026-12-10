/* js_page.h - NotZilla 98: optional JavaScript for a page (QuickJS + domlite, see nzjs.h).
 *
 * The page is shown first as usual (or in Text Reading Mode). If JavaScript is on,
 * jsp_start() runs the page's scripts in a worker thread at lower priority, with
 * caps on time, memory, timers and requests. When it is done the thread posts
 * WM_NZJS_DONE (lParam = job) and the UI shows the resulting HTML in place of
 * the first view. jsp_stop() (Stop button, new page, new tab) abandons the job at
 * once: the UI does not wait for the thread, whose late result is thrown away. */
#ifndef SB_JS_PAGE_H
#define SB_JS_PAGE_H

#include <windows.h>
#include <stddef.h>
#include "nzjs.h"

#define WM_NZJS_DONE (WM_APP + 0x62)          /* lParam = jsp_job*, always pass it to jsp_take() */

enum { JS_OFF = 0, JS_AUTO = 1, JS_ALWAYS = 2 };   /* [Opzioni] JavaScript= in NOTZILLA.INI */

typedef struct jsp_job jsp_job;

/* 1 if the HTML has at least one <script> worth running */
int   jsp_has_scripts(const char *html, size_t len);
/* copies html (CP1252 if utf8 == 0) and starts the worker; 1 = started */
int   jsp_start(HWND notify, const char *html, size_t len, int utf8, const char *url, int spa);
void  jsp_stop(void);                       /* abandon the current job at once */
int   jsp_busy(void);                       /* a job is running for the current page */
/* on WM_NZJS_DONE: frees the job. Returns the UTF-8 HTML to show (malloc'd) or NULL
 * if the job was abandoned or produced nothing useful; *st gets the figures and
 * *spa the flag given to jsp_start. */
char *jsp_take(LPARAM lp, size_t *len, nzjs_stats *st, int *spa);
/* visible text characters in an HTML snapshot (to tell an empty shell from a page) */
size_t jsp_text_chars(const char *html);

#endif
