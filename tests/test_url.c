/* Host-side tests for url.c */
#include "../src/url.h"
#include <stdio.h>
#include <string.h>
static int fails;
static void R(const char *b, const char *h, const char *want)
{
    char out[URL_MAX]; url_resolve(b, h, out, sizeof out);
    if (strcmp(out, want)) { printf("FAIL resolve(%s, %s) = %s (want %s)\n", b, h, out, want); fails++; }
}
static void U(const char *t, const char *want)
{
    char out[URL_MAX]; url_from_user(t, out, sizeof out);
    if (strcmp(out, want)) { printf("FAIL from_user(%s) = %s (want %s)\n", t, out, want); fails++; }
}
int main(void)
{
    char s[URL_MAX]; url_parts u;
    const char *b = "https://www.example.com/a/b/c.html?x=1#top";
    R(b, "d.html", "https://www.example.com/a/b/d.html");
    R(b, "../d.html", "https://www.example.com/a/d.html");
    R(b, "../../../d.html", "https://www.example.com/d.html");
    R(b, "./e/./f", "https://www.example.com/a/b/e/f");
    R(b, "/root?q=2", "https://www.example.com/root?q=2");
    R(b, "//cdn.example.org/x", "https://cdn.example.org/x");
    R(b, "#sez", "https://www.example.com/a/b/c.html?x=1#sez");
    R(b, "?y=2", "https://www.example.com/a/b/c.html?y=2");
    R(b, "http://other/", "http://other/");
    R(b, "dir/", "https://www.example.com/a/b/dir/");
    R("https://example.com", "x", "https://example.com/x");
    R("https://example.com:8443/a/", "b", "https://example.com:8443/a/b");
    R("file:///C:/pagine/index.html", "sub/a.html", "file:///C:/pagine/sub/a.html");
    U("example.com", "https://example.com/");
    U("http://x.org/a", "http://x.org/a");
    U("C:\\Documenti\\a.html", "file:///C:/Documenti/a.html");
    U("windows 98 driver", "http://frogfind.com/?q=windows+98+driver");
    U("retrocomputing", "http://frogfind.com/?q=retrocomputing");
    U("caff\xE8 \x80", "http://frogfind.com/?q=caff%C3%A8+%E2%82%AC");
    U("localhost:8080", "http://localhost:8080/");
    url_set_search_prefix("https://html.duckduckgo.com/html/?q=");
    U("windows 98 driver", "https://html.duckduckgo.com/html/?q=windows+98+driver");
    url_set_search_prefix("http://frogfind.com/?q=");
    url_to_local_path("file:///C:/Mie%20pagine/a.html", s, sizeof s);
    if (strcmp(s, "C:\\Mie pagine\\a.html")) { printf("FAIL local %s\n", s); fails++; }
    url_parse("https://evil.com@bank.it:444/x", &u);
    if (strcmp(u.host, "bank.it") || u.port != 444) { printf("FAIL parse host %s\n", u.host); fails++; }
    strcpy(s, "https://a.it/p?utm_source=x&id=5&fbclid=zz&utm_medium=y#f");
    url_strip_tracking(s);
    if (strcmp(s, "https://a.it/p?id=5#f")) { printf("FAIL strip %s\n", s); fails++; }
    strcpy(s, "https://a.it/p?utm_source=x"); url_strip_tracking(s);
    if (strcmp(s, "https://a.it/p")) { printf("FAIL strip2 %s\n", s); fails++; }
    strcpy(s, "https://duckduckgo.com/l/?uddg=https%3A%2F%2Fit.wikipedia.org%2Fwiki%2FWindows_98&rut=abc");
    if (!url_unwrap_redirect(s, sizeof s) || strcmp(s, "https://it.wikipedia.org/wiki/Windows_98")) { printf("FAIL uddg %s\n", s); fails++; }
    strcpy(s, "https://www.google.com/url?sa=t&q=http://x.it/a%3Fb%3D1&ved=1");
    if (!url_unwrap_redirect(s, sizeof s) || strcmp(s, "http://x.it/a?b=1")) { printf("FAIL gurl %s\n", s); fails++; }
    strcpy(s, "https://duckduckgo.com/l/?uddg=javascript%3Aalert(1)");
    if (url_unwrap_redirect(s, sizeof s)) { printf("FAIL uddg js\n"); fails++; }
    strcpy(s, "https://example.com/l/?uddg=https%3A%2F%2Fx.it");
    if (url_unwrap_redirect(s, sizeof s)) { printf("FAIL uddg host\n"); fails++; }
    printf("%s (%d failures)\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
