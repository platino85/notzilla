/*
 * net_async.h - NotZilla 98: runs net_fetch() in a worker thread
 *
 * The UI thread never touches a socket. A download runs in its own thread
 * (CreateThread: kernel32, Win95+) and hands bytes to the UI through a
 * small shared buffer guarded by a critical section. The worker posts one
 * WM_NET message whenever the buffer goes from empty to non-empty (never
 * a flood of messages: the Win9x message queue is small), and waits when
 * the UI has not drained 512 KB yet (back-pressure, bounded RAM).
 *
 * Stop: na_cancel() sets the job's cancel flag (net_fetch notices within
 * 250 ms) and detaches the job at once, so the window is free immediately
 * even if the worker is still stuck in a DNS lookup; a detached worker
 * frees its own job when it ends and its messages are ignored (the job
 * generation number no longer matches).
 *
 * Entropy for BearSSL's PRNG: SHA-256 pool fed with the high-resolution
 * counters, RDTSC, process/thread ids, memory status, cursor position,
 * every keyboard/mouse message the UI sees (na_entropy_event) and, when the
 * Win98 CryptoAPI is present (advapi32, loaded at run time), CryptGenRandom.
 */
#ifndef SB_NET_ASYNC_H
#define SB_NET_ASYNC_H

#include <windows.h>
#include <stddef.h>

#define WM_NET (WM_APP + 0x41)          /* wParam = job generation */

typedef struct {
    int    have_header;                 /* header fields valid */
    int    status;
    char   final_url[2048];
    char   content_type[128];
    char   disposition[200];            /* Content-Disposition (attachment; filename=...) */
    long   content_length;
    char  *data;                        /* bytes drained by na_take(); malloc'd, caller frees */
    size_t len;
    int    done;                        /* transfer over (result valid) */
    int    result;                      /* NET_OK or NET_E_* */
    int    truncated;
    char   tls_info[64];
    char   error[200];
} na_event;

int      na_init(void);                                     /* 1 if networking works */
void     na_shutdown(void);
/* start a download; cancels/detaches the previous one; returns its generation */
unsigned na_start(HWND notify, const char *url, const char *extra_headers, size_t max_bytes);
/* same, as an HTML form POST (application/x-www-form-urlencoded body) */
unsigned na_start_post(HWND notify, const char *url, const char *body, size_t max_bytes);
/* a picture: Accept limited to the formats NotZilla decodes */
unsigned na_start_image(HWND notify, const char *url, size_t max_bytes);
#include "net_tls.h"
void     na_prepare(net_request *r);                        /* days/seconds/seed for net_fetch() */
void     na_cancel(void);                                   /* Stop */
int      na_busy(void);
/* on WM_NET: if wParam is the current generation, fill ev and return 1 */
int      na_take(WPARAM gen, na_event *ev);
/* feed a UI message into the entropy pool (call from the message loop) */
void     na_entropy_event(const MSG *m);

#endif
