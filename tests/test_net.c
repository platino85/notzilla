/* Host test for net_tls.c against tests/tls_server.py (make test-net) */
#include "../src/net_tls.h"
#include "../vendor/bearssl/inc/bearssl.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern const br_x509_trust_anchor TEST_TAs[1];
static int fails, port;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

typedef struct { char body[400000]; size_t n; int hdr_status; char ctype[128]; long clen; } sink;
static int on_h(void *u, int st, const char *url, const char *ct, long cl)
{ sink *s = (sink *)u; (void)url; s->hdr_status = st; snprintf(s->ctype, sizeof s->ctype, "%s", ct); s->clen = cl; return 0; }
static int on_d(void *u, const char *d, size_t n)
{ sink *s = (sink *)u; if (s->n + n < sizeof s->body) memcpy(s->body + s->n, d, n); s->n += n; return 0; }

static int get(const char *path, sink *s, int test_ca, int64_t now, volatile long *cancel, net_request *r)
{
    int i;
    memset(r, 0, sizeof *r); memset(s, 0, sizeof *s);
    snprintf(r->url, sizeof r->url, "https://localhost:%d%s", port, path);
    net_time_from_unix(now, &r->days, &r->seconds);
    for (i = 0; i < 32; i++) r->seed[i] = (unsigned char)rand();
    if (test_ca) { r->tas = TEST_TAs; r->ntas = 1; }
    r->on_header = on_h; r->on_data = on_d; r->user = s; r->cancel = cancel;
    return net_fetch(r);
}

static volatile long cancel_flag;
static void *canceller(void *a) { (void)a; usleep(700000); cancel_flag = 1; return NULL; }

int main(int argc, char **argv)
{
    static sink s; static net_request r;
    int rc; time_t now = time(NULL);
    port = argc > 1 ? atoi(argv[1]) : 8443;
    net_init();

    rc = get("/plain", &s, 1, now, NULL, &r);
    printf("plain: rc=%d st=%d '%s' tls='%s' err='%s'\n", rc, r.status, s.ctype, r.tls_info, r.error);
    CHECK(rc == 0 && r.status == 200 && s.clen == (long)s.n && strstr(s.body, "Caff\xC3\xA8") && strstr(r.tls_info, "TLS 1.2"));

    rc = get("/chunked", &s, 1, now, NULL, &r);
    printf("chunked: rc=%d n=%zu err='%s'\n", rc, s.n, r.error);
    CHECK(rc == 0 && s.n == 6 + 10 + 4 + 5000 && !memcmp(s.body, "<p>uno</p><p>due</p>", 20));

    rc = get("/redir", &s, 1, now, NULL, &r);
    printf("redir: rc=%d final=%s\n", rc, r.final_url);
    CHECK(rc == 0 && r.status == 200 && strstr(r.final_url, "/plain"));

    {   /* form POST, then POST answered by 303 (followed with GET) */
        static const char body[] = "q=caff%C3%A8+latte&x=1";
        memset(&r, 0, sizeof r); memset(&s, 0, sizeof s);
        snprintf(r.url, sizeof r.url, "https://localhost:%d/post", port);
        net_time_from_unix(now, &r.days, &r.seconds);
        r.tas = TEST_TAs; r.ntas = 1; r.on_header = on_h; r.on_data = on_d; r.user = &s;
        r.post = body; r.post_len = strlen(body);
        rc = net_fetch(&r);
        s.body[s.n < sizeof s.body ? s.n : 0] = 0;
        printf("post: rc=%d '%s'\n", rc, s.body);
        CHECK(rc == 0 && !strcmp(s.body, "POST application/x-www-form-urlencoded [q=caff%C3%A8+latte&x=1]"));
        memset(&s, 0, sizeof s);
        snprintf(r.url, sizeof r.url, "https://localhost:%d/postredir", port);
        rc = net_fetch(&r);
        printf("post+303: rc=%d st=%d final=%s\n", rc, r.status, r.final_url);
        CHECK(rc == 0 && r.status == 200 && strstr(r.final_url, "/plain") && strstr(s.body, "Caff"));
    }

    rc = get("/big", &s, 1, now, NULL, &r);
    printf("big (until close): rc=%d n=%zu err='%s'\n", rc, s.n, r.error);
    CHECK(rc == 0 && s.n == 300000);

    r.max_bytes = 0;
    {   /* body cap */
        memset(&r, 0, sizeof r);
        {   /* form POST, then POST answered by 303 (followed with GET) */
        static const char body[] = "q=caff%C3%A8+latte&x=1";
        memset(&r, 0, sizeof r); memset(&s, 0, sizeof s);
        snprintf(r.url, sizeof r.url, "https://localhost:%d/post", port);
        net_time_from_unix(now, &r.days, &r.seconds);
        r.tas = TEST_TAs; r.ntas = 1; r.on_header = on_h; r.on_data = on_d; r.user = &s;
        r.post = body; r.post_len = strlen(body);
        rc = net_fetch(&r);
        s.body[s.n < sizeof s.body ? s.n : 0] = 0;
        printf("post: rc=%d '%s'\n", rc, s.body);
        CHECK(rc == 0 && !strcmp(s.body, "POST application/x-www-form-urlencoded [q=caff%C3%A8+latte&x=1]"));
        memset(&s, 0, sizeof s);
        snprintf(r.url, sizeof r.url, "https://localhost:%d/postredir", port);
        rc = net_fetch(&r);
        printf("post+303: rc=%d st=%d final=%s\n", rc, r.status, r.final_url);
        CHECK(rc == 0 && r.status == 200 && strstr(r.final_url, "/plain") && strstr(s.body, "Caff"));
    }

    rc = get("/big", &s, 1, now, NULL, &r);
    }

    rc = get("/gzip", &s, 1, now, NULL, &r);
    printf("gzip: rc=%d err='%s'\n", rc, r.error);
    CHECK(rc == NET_E_HTTP);

    rc = get("/plain", &s, 0, now, NULL, &r);              /* built-in roots: test CA unknown */
    printf("untrusted: rc=%d err='%s'\n", rc, r.error);
    CHECK(rc == NET_E_TLS && strstr(r.error, "autorita'"));

    rc = get("/plain", &s, 1, 631152000, NULL, &r);        /* clock set to 1990 */
    printf("bad clock: rc=%d err='%s'\n", rc, r.error);
    CHECK(rc == NET_E_TLS && strstr(r.error, "data e ora"));

    {
        pthread_t th; struct timespec t0, t1; double el;
        cancel_flag = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        pthread_create(&th, NULL, canceller, NULL);
        rc = get("/slow", &s, 1, now, &cancel_flag, &r);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        pthread_join(th, NULL);
        el = (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        printf("cancel: rc=%d after %.2fs err='%s'\n", rc, el, r.error);
        CHECK(rc == NET_E_CANCEL && el < 1.5);
    }

    memset(&r, 0, sizeof r);
    snprintf(r.url, sizeof r.url, "https://localhost:1/");
    rc = net_fetch(&r);
    printf("refused: rc=%d err='%s'\n", rc, r.error);
    CHECK(rc == NET_E_CONNECT);

    printf("%s (%d failures)\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
