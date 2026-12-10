/*
 * net_tls.h - NotZilla 98: HTTP/1.1 client over sockets + BearSSL (TLS 1.2)
 *
 * net_fetch() is a blocking call meant to run in a worker thread (see
 * net_async.c). It never blocks without a deadline:
 *   - non-blocking connect() + select(): 10 s;
 *   - every recv/send waits through select() in 250 ms slices, so the
 *     cancel flag (Stop button) is honoured within a quarter of a second;
 *   - 15 s without any byte = timeout; 90 s total = timeout;
 *   - max 5 redirects, max_bytes per response, gzip refused
 *     (Accept-Encoding: identity) so bytes flow straight to the parser.
 * TLS: BearSSL client, TLS 1.2 only, SNI, built-in Mozilla root list,
 * certificate time from the caller (Windows clock), entropy from the
 * caller. BearSSL implements TLS 1.0-1.2; it does not implement TLS 1.3.
 *
 * The core is portable (Winsock 2 loaded at run time on Windows, BSD
 * sockets elsewhere) so it is unit-tested on the build host against a
 * local TLS server.
 */
#ifndef SB_NET_TLS_H
#define SB_NET_TLS_H

#include <stddef.h>
#include <stdint.h>

#define NET_URL_MAX 2048

/* return nonzero from a callback to abort the transfer */
typedef int (*net_on_header)(void *user, int status, const char *final_url,
                             const char *content_type, long content_length);
typedef int (*net_on_data)(void *user, const char *data, size_t len);

typedef struct {
    /* in */
    char            url[NET_URL_MAX];
    const char     *extra_headers;      /* e.g. "Cookie: SOCS=CAI\r\n" or NULL */
    const char     *post;               /* form body (x-www-form-urlencoded) or NULL = GET */
    const char     *accept;             /* Accept: value, NULL = pages */
    size_t          post_len;
    size_t          max_bytes;          /* body cap; 0 = 8 MB */
    volatile long  *cancel;             /* nonzero = stop as soon as possible */
    uint32_t        days, seconds;      /* now: days since 1 Jan 0 AD, seconds in day (UTC) */
    unsigned char   seed[32];           /* entropy for BearSSL's PRNG */
    const void     *tas;                /* br_x509_trust_anchor[]; NULL = built-in list */
    size_t          ntas;
    net_on_header   on_header;
    net_on_data     on_data;
    void           *user;
    /* out */
    int             status;             /* final HTTP status */
    long            received;           /* body bytes delivered */
    int             truncated;          /* max_bytes reached */
    char            final_url[NET_URL_MAX];
    char            tls_info[64];       /* "TLS 1.2 ECDHE-RSA AES-128-GCM" or "HTTP non cifrato" */
    char            error[200];         /* Italian message when net_fetch() < 0 */
    char            disposition[200];   /* Content-Disposition of the final answer, "" = none */
} net_request;

enum { NET_OK = 0, NET_E_URL = -1, NET_E_DNS = -2, NET_E_CONNECT = -3, NET_E_TIMEOUT = -4,
       NET_E_TLS = -5, NET_E_HTTP = -6, NET_E_CANCEL = -7, NET_E_IO = -8, NET_E_NOMEM = -9,
       NET_E_ABORT = -10, NET_E_NOSOCK = -11 };

int  net_init(void);          /* load Winsock 2; 1 if networking is available */
int  net_available(void);
void net_shutdown(void);
int  net_fetch(net_request *r);

/* helpers shared with the tests */
void net_time_from_unix(int64_t t, uint32_t *days, uint32_t *seconds);

#endif
