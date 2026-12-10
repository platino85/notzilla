/*
 * net_tls.c - NotZilla 98: blocking HTTP(S) fetch with deadlines (see net_tls.h)
 */
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compat.h"
#include "net_tls.h"
#include "url.h"
#include "trust_anchors.h"
#include "../vendor/bearssl/inc/bearssl.h"

#define CONNECT_MS   10000
#define IDLE_MS      15000
#define TOTAL_MS     90000
#define SLICE_MS     250
#define MAX_REDIRECT 5
#define HDR_MAX      16384
#define USER_AGENT   "Mozilla/5.0 (compatible; NotZilla/0.2; Windows 98; Win98 SafeBrowser)"

/* ------------------------------------------------------------------ */
/* Socket layer                                                        */
/* ------------------------------------------------------------------ */
#ifdef _WIN32
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET

static struct {
    HMODULE dll;
    int ok;
    int (WINAPI *WSAStartup)(WORD, LPWSADATA);
    int (WINAPI *WSACleanup)(void);
    int (WINAPI *WSAGetLastError)(void);
    SOCKET (WINAPI *socket)(int, int, int);
    int (WINAPI *connect)(SOCKET, const struct sockaddr *, int);
    int (WINAPI *send)(SOCKET, const char *, int, int);
    int (WINAPI *recv)(SOCKET, char *, int, int);
    int (WINAPI *select)(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
    int (WINAPI *closesocket)(SOCKET);
    int (WINAPI *ioctlsocket)(SOCKET, long, u_long *);
    int (WINAPI *getsockopt)(SOCKET, int, int, char *, int *);
    struct hostent *(WINAPI *gethostbyname)(const char *);
} ws;

#define LOAD(name) (*(FARPROC *)&ws.name = GetProcAddress(ws.dll, #name)) != NULL

int net_init(void)
{
    WSADATA wd;
    ws.dll = LoadLibraryA("ws2_32.dll");             /* Win98 SE ships Winsock 2 */
    if (!ws.dll) return 0;
    if (!(LOAD(WSAStartup) && LOAD(WSACleanup) && LOAD(WSAGetLastError) && LOAD(socket) &&
          LOAD(connect) && LOAD(send) && LOAD(recv) && LOAD(select) && LOAD(closesocket) &&
          LOAD(ioctlsocket) && LOAD(getsockopt) && LOAD(gethostbyname))) return 0;
    ws.ok = ws.WSAStartup(MAKEWORD(2, 2), &wd) == 0;
    return ws.ok;
}

int net_available(void) { return ws.ok; }

void net_shutdown(void)
{
    if (ws.ok) ws.WSACleanup();
    if (ws.dll) FreeLibrary(ws.dll);
    memset(&ws, 0, sizeof ws);
}

static void s_close(sock_t s) { ws.closesocket(s); }
static int  s_would_block(void) { int e = ws.WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
static int  s_send(sock_t s, const void *b, size_t n) { return ws.send(s, (const char *)b, (int)n, 0); }
static int  s_recv(sock_t s, void *b, size_t n) { return ws.recv(s, (char *)b, (int)n, 0); }
static unsigned long ms_now(void) { return GetTickCount(); }
static int  s_nonblock(sock_t s) { u_long one = 1; return ws.ioctlsocket(s, FIONBIO, &one); }
static struct hostent *s_resolve(const char *h) { return ws.gethostbyname(h); }
static sock_t s_socket(void) { return ws.socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); }
static int  s_connect(sock_t s, struct sockaddr_in *a) { return ws.connect(s, (struct sockaddr *)a, sizeof *a); }
static int  s_select(sock_t s, int wr, int ms)
{
    fd_set set; struct timeval tv;
    set.fd_count = 1; set.fd_array[0] = s;                 /* no __WSAFDIsSet import */
    tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    return ws.select(0, wr ? NULL : &set, wr ? &set : NULL, NULL, &tv);
}
static int  s_sockerr(sock_t s) { int e = 0, l = sizeof e; ws.getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &l); return e; }
static unsigned short s_htons(unsigned short v) { return (unsigned short)((v >> 8) | (v << 8)); }
#else
typedef int sock_t;
#define BAD_SOCK (-1)
static int initialised;
int  net_init(void) { initialised = 1; return 1; }
int  net_available(void) { return initialised; }
void net_shutdown(void) { initialised = 0; }
static void s_close(sock_t s) { close(s); }
static int  s_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS; }
static int  s_send(sock_t s, const void *b, size_t n) { return (int)send(s, b, n, MSG_NOSIGNAL); }
static int  s_recv(sock_t s, void *b, size_t n) { return (int)recv(s, b, n, 0); }
static unsigned long ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
static int  s_nonblock(sock_t s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK); }
static struct hostent *s_resolve(const char *h) { return gethostbyname(h); }
static sock_t s_socket(void) { return socket(AF_INET, SOCK_STREAM, 0); }
static int  s_connect(sock_t s, struct sockaddr_in *a) { return connect(s, (struct sockaddr *)a, sizeof *a); }
static int  s_select(sock_t s, int wr, int ms)
{
    fd_set set; struct timeval tv;
    FD_ZERO(&set); FD_SET(s, &set);
    tv.tv_sec = ms / 1000; tv.tv_usec = (ms % 1000) * 1000;
    return select(s + 1, wr ? NULL : &set, wr ? &set : NULL, NULL, &tv);
}
static int  s_sockerr(sock_t s) { int e = 0; socklen_t l = sizeof e; getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l); return e; }
static unsigned short s_htons(unsigned short v) { return htons(v); }
#endif

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */
typedef struct {
    net_request *r;
    sock_t s;
    unsigned long start;
    int fail;                         /* NET_E_* reason of the last I/O failure */
    int tls;
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_sslio_context io;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
} conn;

static int cancelled(conn *c) { return c->r->cancel && *c->r->cancel; }

/* wait until readable/writable: 1 ready, -1 failure (c->fail says why) */
static int wait_io(conn *c, int wr, unsigned long limit_ms)
{
    unsigned long t0 = ms_now();
    for (;;) {
        int k;
        if (cancelled(c)) { c->fail = NET_E_CANCEL; return -1; }
        if (ms_now() - c->start > TOTAL_MS || ms_now() - t0 > limit_ms) { c->fail = NET_E_TIMEOUT; return -1; }
        k = s_select(c->s, wr, SLICE_MS);
        if (k > 0) return 1;
        if (k < 0) { c->fail = NET_E_IO; return -1; }
    }
}

static int raw_read(void *ctx, unsigned char *buf, size_t len)
{
    conn *c = (conn *)ctx;
    for (;;) {
        int n = s_recv(c->s, buf, len);
        if (n > 0) return n;
        if (n == 0) { c->fail = NET_E_IO; return -1; }          /* peer closed */
        if (!s_would_block()) { c->fail = NET_E_IO; return -1; }
        if (wait_io(c, 0, IDLE_MS) < 0) return -1;
    }
}

static int raw_write(void *ctx, const unsigned char *buf, size_t len)
{
    conn *c = (conn *)ctx;
    for (;;) {
        int n = s_send(c->s, buf, len);
        if (n > 0) return n;
        if (n < 0 && !s_would_block()) { c->fail = NET_E_IO; return -1; }
        if (wait_io(c, 1, IDLE_MS) < 0) return -1;
    }
}

static int c_read(conn *c, unsigned char *buf, size_t len)
{
    return c->tls ? br_sslio_read(&c->io, buf, len) : raw_read(c, buf, len);
}

static int c_write_all(conn *c, const char *buf, size_t len)
{
    if (c->tls) {
        if (br_sslio_write_all(&c->io, buf, len) < 0) return -1;
        return br_sslio_flush(&c->io);
    }
    while (len) {
        int n = raw_write(c, (const unsigned char *)buf, len);
        if (n < 0) return -1;
        buf += n; len -= (size_t)n;
    }
    return 0;
}

static const char *tls_error_text(int e)
{
    switch (e) {
    case BR_ERR_X509_EXPIRED:
        return "certificato scaduto o non ancora valido: controlla che data e ora di Windows siano corrette";
    case BR_ERR_X509_NOT_TRUSTED:
        return "certificato emesso da un'autorita' non presente nell'elenco integrato";
    case BR_ERR_X509_BAD_SERVER_NAME:
        return "il certificato non corrisponde al nome del sito";
    case BR_ERR_X509_TIME_UNKNOWN:
        return "ora di sistema non disponibile per verificare il certificato";
    case BR_ERR_BAD_VERSION: case BR_ERR_UNSUPPORTED_VERSION:
        return "il server non accetta TLS 1.2 (richiede solo TLS 1.3)";
    case BR_ERR_BAD_CIPHER_SUITE: case BR_ERR_NO_CLIENT_AUTH:
        return "nessun algoritmo di cifratura in comune con il server";
    case BR_ERR_LIMIT_EXCEEDED:
        return "certificato troppo grande o catena troppo lunga";
    default:
        return NULL;
    }
}

static void tls_describe(conn *c, char *out, size_t cap)
{
    br_ssl_session_parameters sp;
    const char *name = NULL;
    br_ssl_engine_get_session_parameters(&c->sc.eng, &sp);
    switch (sp.cipher_suite) {
    case BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256: name = "ECDHE-ECDSA AES-128-GCM"; break;
    case BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256:   name = "ECDHE-RSA AES-128-GCM"; break;
    case BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384: name = "ECDHE-ECDSA AES-256-GCM"; break;
    case BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384:   name = "ECDHE-RSA AES-256-GCM"; break;
    case BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256: name = "ECDHE-ECDSA ChaCha20"; break;
    case BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256:   name = "ECDHE-RSA ChaCha20"; break;
    }
    if (name) snprintf(out, cap, "TLS 1.2 %s (BearSSL)", name);
    else      snprintf(out, cap, "TLS 1.2 suite 0x%04X (BearSSL)", (unsigned)sp.cipher_suite);
}

static int fail(net_request *r, int code, const char *fmt, const char *arg)
{
    snprintf(r->error, sizeof r->error, fmt, arg ? arg : "");
    return code;
}

/* ------------------------------------------------------------------ */
/* HTTP                                                                */
/* ------------------------------------------------------------------ */
static int ci_prefix(const char *s, const char *p)
{
    for (; *p; s++, p++) {
        char a = *s, b = *p;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != b) return 0;
    }
    return 1;
}

/* header value (lowercase name), copied into out; 1 if present */
static int hdr_get(const char *hdr, const char *name, char *out, size_t cap)
{
    const char *p = hdr;
    size_t n = strlen(name);
    while ((p = strstr(p, "\r\n")) != NULL) {
        p += 2;
        if (ci_prefix(p, name) && p[n] == ':') {
            const char *v = p + n + 1, *e;
            size_t k;
            while (*v == ' ' || *v == '\t') v++;
            e = strstr(v, "\r\n");
            k = e ? (size_t)(e - v) : strlen(v);
            if (k >= cap) k = cap - 1;
            memcpy(out, v, k); out[k] = 0;
            return 1;
        }
    }
    return 0;
}

static int ci_contains(const char *h, const char *n)
{
    size_t k = strlen(n);
    for (; *h; h++) if (ci_prefix(h, n)) return 1;
    (void)k;
    return 0;
}

/* body delivery with cap */
static int deliver(net_request *r, const char *d, size_t n, size_t cap)
{
    if ((size_t)r->received + n > cap) { n = cap - (size_t)r->received; r->truncated = 1; }
    if (n && r->on_data && r->on_data(r->user, d, n)) return -1;
    r->received += (long)n;
    return r->truncated ? 1 : 0;
}

static int fetch_once(net_request *r, conn *c, const char *url, char *location, size_t loc_cap, int post)
{
    url_parts u;
    struct hostent *he;
    struct sockaddr_in sa;
    char *req = NULL, *hdr = NULL, val[256], portbuf[16];
    int hlen = 0, port, rc = NET_OK, chunked = 0, k, d = 0;
    long clen = -1;
    size_t cap = r->max_bytes ? r->max_bytes : 8u * 1024u * 1024u;
    unsigned char buf[4096];

    location[0] = 0;
    if (!url_parse(url, &u) || !u.host[0] || (strcmp(u.scheme, "http") && strcmp(u.scheme, "https")))
        return fail(r, NET_E_URL, "indirizzo non valido: %s", url);
    c->tls = !strcmp(u.scheme, "https");
    port = u.port ? u.port : (c->tls ? 443 : 80);

    he = s_resolve(u.host);
    if (!he || he->h_addrtype != AF_INET || !he->h_addr_list[0])
        return fail(r, NET_E_DNS, "impossibile trovare il server %s (DNS)", u.host);
    if (cancelled(c)) return fail(r, NET_E_CANCEL, "interrotto", NULL);

    c->s = s_socket();
    if (c->s == BAD_SOCK) return fail(r, NET_E_NOSOCK, "impossibile creare il socket", NULL);
    s_nonblock(c->s);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = s_htons((unsigned short)port);
    memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    if (s_connect(c->s, &sa) != 0) {
        if (!s_would_block()) return fail(r, NET_E_CONNECT, "connessione rifiutata da %s", u.host);
        if (wait_io(c, 1, CONNECT_MS) < 0)
            return fail(r, c->fail == NET_E_CANCEL ? NET_E_CANCEL : NET_E_TIMEOUT,
                        c->fail == NET_E_CANCEL ? "interrotto" : "il server %s non risponde (timeout)", u.host);
        if (s_sockerr(c->s) != 0) return fail(r, NET_E_CONNECT, "connessione rifiutata da %s", u.host);
    }

    if (c->tls) {
        size_t ntas;
        const br_x509_trust_anchor *tas = r->tas ? (const br_x509_trust_anchor *)r->tas : sb_trust_anchors(&ntas);
        if (r->tas) ntas = r->ntas;
        br_ssl_client_init_full(&c->sc, &c->xc, tas, ntas);
        br_ssl_engine_set_versions(&c->sc.eng, BR_TLS12, BR_TLS12);
        br_ssl_engine_set_buffer(&c->sc.eng, c->iobuf, sizeof c->iobuf, 1);
        br_x509_minimal_set_time(&c->xc, r->days, r->seconds);
        br_ssl_engine_inject_entropy(&c->sc.eng, r->seed, sizeof r->seed);
        if (!br_ssl_client_reset(&c->sc, u.host, 0)) return fail(r, NET_E_TLS, "errore di inizializzazione TLS", NULL);
        br_sslio_init(&c->io, &c->sc.eng, raw_read, c, raw_write, c);
    }

    req = (char *)malloc(URL_MAX + 1024);
    hdr = (char *)malloc(HDR_MAX + 1);
    if (!req || !hdr) { rc = fail(r, NET_E_NOMEM, "memoria insufficiente", NULL); goto out; }
    if (post) {
        char pl[96];
        snprintf(pl, sizeof pl, "%sContent-Length: %lu\r\n",
                 r->extra_headers && strstr(r->extra_headers, "Content-Type:") ? "" :
                 "Content-Type: application/x-www-form-urlencoded\r\n", (unsigned long)r->post_len);
        snprintf(val, sizeof val, "%s", pl);
    }
    k = snprintf(req, URL_MAX + 1024,
        "%s %s HTTP/1.1\r\nHost: %s%s%s\r\n%s"
        "Accept: %s\r\n"
        "Accept-Language: it-IT,it;q=0.9,en;q=0.6\r\nAccept-Encoding: identity\r\n"
        "Connection: close\r\n%s%s\r\n",
        post ? "POST" : "GET",
        u.path, u.host, u.port ? ":" : "", u.port ? (snprintf(portbuf, sizeof portbuf, "%d", u.port), portbuf) : "",
        r->extra_headers && strstr(r->extra_headers, "User-Agent:") ? "" : "User-Agent: " USER_AGENT "\r\n",
        r->accept ? r->accept : "text/html,application/xhtml+xml,application/xml;q=0.9,application/json;q=0.8,*/*;q=0.5",
        post ? val : "", r->extra_headers ? r->extra_headers : "");
    if (k < 0 || k >= URL_MAX + 1024) { rc = fail(r, NET_E_URL, "indirizzo troppo lungo", NULL); goto out; }
    if (c_write_all(c, req, (size_t)k) < 0) goto ioerr;
    if (post && r->post_len && c_write_all(c, r->post, r->post_len) < 0) goto ioerr;

    /* headers */
    for (;;) {
        char *end;
        int n;
        if (hlen >= HDR_MAX) { rc = fail(r, NET_E_HTTP, "intestazioni HTTP troppo lunghe", NULL); goto out; }
        n = c_read(c, (unsigned char *)hdr + hlen, (size_t)(HDR_MAX - hlen));
        if (n <= 0) goto ioerr;
        hlen += n; hdr[hlen] = 0;
        end = strstr(hdr, "\r\n\r\n");
        if (end) {
            int body_off = (int)(end - hdr) + 4;
            int st = 0;
            char ctype[128] = "";
            end[2] = 0;                                     /* keep the last "\r\n" for hdr_get */
            if (strncmp(hdr, "HTTP/1.", 7) || sscanf(hdr + 8, " %d", &st) != 1) {
                rc = fail(r, NET_E_HTTP, "risposta non HTTP dal server", NULL); goto out;
            }
            r->status = st;
            if (c->tls) tls_describe(c, r->tls_info, sizeof r->tls_info);
            else snprintf(r->tls_info, sizeof r->tls_info, "HTTP non cifrato");
            if (st >= 300 && st < 400 && st != 304 && hdr_get(hdr, "location", location, loc_cap)) goto out;
            if (hdr_get(hdr, "content-encoding", val, sizeof val) && !ci_contains(val, "identity")) {
                rc = fail(r, NET_E_HTTP, "il server ha inviato dati compressi (%s) non richiesti", val); goto out;
            }
            hdr_get(hdr, "content-type", ctype, sizeof ctype);
            if (!hdr_get(hdr, "content-disposition", r->disposition, sizeof r->disposition)) r->disposition[0] = 0;
            if (hdr_get(hdr, "content-length", val, sizeof val)) clen = atol(val);
            chunked = hdr_get(hdr, "transfer-encoding", val, sizeof val) && ci_contains(val, "chunked");
            if (r->on_header && r->on_header(r->user, st, url, ctype, chunked ? -1 : clen)) {
                rc = fail(r, NET_E_ABORT, "trasferimento annullato", NULL); goto out;
            }
            /* move body bytes already read to the front of hdr */
            hlen -= body_off;
            memmove(hdr, hdr + body_off, (size_t)hlen);
            break;
        }
    }

    /* body */
    if (!chunked) {
        long left = clen;
        if (hlen) {
            int take = (left >= 0 && hlen > left) ? (int)left : hlen;
            if ((d = deliver(r, hdr, (size_t)take, cap)) != 0) goto body_end;
            if (left >= 0) left -= take;
        }
        while (left != 0) {
            int n = c_read(c, buf, (left > 0 && left < (long)sizeof buf) ? (size_t)left : sizeof buf);
            if (n <= 0) {
                if (left < 0 && c->fail != NET_E_CANCEL && c->fail != NET_E_TIMEOUT) break;   /* EOF = end */
                goto ioerr;
            }
            if ((d = deliver(r, (char *)buf, (size_t)n, cap)) != 0) goto body_end;
            if (left > 0) left -= n;
        }
    } else {
        /* chunked: "<hex>[;ext]\r\n<data>\r\n" ... "0\r\n\r\n" */
        enum { CK_SIZE, CK_EXT, CK_LF, CK_DATA, CK_DATA_CR, CK_DATA_LF, CK_DONE } st = CK_SIZE;
        unsigned long need = 0;
        int have_digit = 0, pos = 0, avail = hlen;
        unsigned char *p = (unsigned char *)hdr;
        while (st != CK_DONE) {
            if (pos >= avail) {
                int n = c_read(c, buf, sizeof buf);
                if (n <= 0) goto ioerr;
                p = buf; avail = n; pos = 0;
            }
            switch (st) {
            case CK_SIZE: {
                int ch = p[pos], v = -1;
                if (ch >= '0' && ch <= '9') v = ch - '0';
                else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
                else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
                if (v >= 0) { need = need * 16 + (unsigned long)v; have_digit = 1; pos++; if (need > 0x7FFFFFF) goto badchunk; }
                else if (ch == ';' || ch == ' ' || ch == '\t') { st = CK_EXT; pos++; }
                else if (ch == '\r') { st = CK_LF; pos++; }
                else if (ch == '\n') { pos++; goto size_done; }
                else goto badchunk;
                break;
            }
            case CK_EXT:
                if (p[pos] == '\r') st = CK_LF;
                else if (p[pos] == '\n') { pos++; goto size_done; }
                pos++;
                break;
            case CK_LF:
                if (p[pos++] != '\n') goto badchunk;
            size_done:
                if (!have_digit) goto badchunk;
                if (need == 0) { st = CK_DONE; break; }
                st = CK_DATA;
                break;
            case CK_DATA: {
                int take = avail - pos;
                if ((unsigned long)take > need) take = (int)need;
                if ((d = deliver(r, (char *)p + pos, (size_t)take, cap)) != 0) goto body_end;
                pos += take; need -= (unsigned long)take;
                if (need == 0) st = CK_DATA_CR;
                break;
            }
            case CK_DATA_CR:
                if (p[pos] == '\r') { pos++; st = CK_DATA_LF; }
                else if (p[pos] == '\n') { pos++; st = CK_SIZE; have_digit = 0; }
                else goto badchunk;
                break;
            case CK_DATA_LF:
                if (p[pos++] != '\n') goto badchunk;
                st = CK_SIZE; have_digit = 0;
                break;
            case CK_DONE:
                break;
            }
        }
    }
body_end:
    if (d < 0) rc = fail(r, NET_E_ABORT, "trasferimento annullato", NULL);
    else if (cancelled(c)) rc = fail(r, NET_E_CANCEL, "interrotto", NULL);
    goto out;

badchunk:
    rc = fail(r, NET_E_HTTP, "codifica chunked non valida", NULL);
    goto out;

ioerr:
    if (c->fail == NET_E_CANCEL) rc = fail(r, NET_E_CANCEL, "interrotto", NULL);
    else if (c->fail == NET_E_TIMEOUT) rc = fail(r, NET_E_TIMEOUT, "il server %s ha smesso di rispondere (timeout)", u.host);
    else if (c->tls && br_ssl_engine_last_error(&c->sc.eng) != BR_ERR_OK) {
        int e = br_ssl_engine_last_error(&c->sc.eng);
        const char *t = tls_error_text(e);
        if (t) rc = fail(r, NET_E_TLS, "connessione sicura rifiutata: %s", t);
        else { char m[64]; snprintf(m, sizeof m, "codice BearSSL %d", e); rc = fail(r, NET_E_TLS, "errore TLS (%s)", m); }
    } else rc = fail(r, NET_E_IO, "connessione interrotta da %s", u.host);
out:
    free(req);
    free(hdr);
    if (c->s != BAD_SOCK) { s_close(c->s); c->s = BAD_SOCK; }
    return rc;
}

int net_fetch(net_request *r)
{
    conn *c;
    char cur[NET_URL_MAX], loc[NET_URL_MAX];
    int i, rc = NET_OK;

    r->status = 0; r->received = 0; r->truncated = 0; r->disposition[0] = 0;
    r->error[0] = 0; r->tls_info[0] = 0;
    snprintf(cur, sizeof cur, "%s", r->url);
    c = (conn *)malloc(sizeof(conn));                  /* ~35 KB, never on the stack */
    if (!c) return fail(r, NET_E_NOMEM, "memoria insufficiente", NULL);
    for (i = 0; i <= MAX_REDIRECT; i++) {
        memset(c, 0, offsetof(conn, sc));
        c->r = r; c->s = BAD_SOCK; c->start = ms_now();
        rc = fetch_once(r, c, cur, loc, sizeof loc, i == 0 && r->post != NULL);   /* redirect = GET */
        if (rc != NET_OK || !loc[0]) break;
        if (i == MAX_REDIRECT) { rc = fail(r, NET_E_HTTP, "troppi reindirizzamenti", NULL); break; }
        {
            char next[NET_URL_MAX];
            url_resolve(cur, loc, next, sizeof next);
            if (strncmp(next, "http://", 7) && strncmp(next, "https://", 8)) {
                rc = fail(r, NET_E_URL, "reindirizzamento verso un indirizzo non sicuro bloccato", NULL);
                break;
            }
            snprintf(cur, sizeof cur, "%s", next);
        }
    }
    snprintf(r->final_url, sizeof r->final_url, "%s", cur);
    free(c);
    return rc;
}

void net_time_from_unix(int64_t t, uint32_t *days, uint32_t *seconds)
{
    *days = (uint32_t)(t / 86400 + 719528);
    *seconds = (uint32_t)(t % 86400);
}
