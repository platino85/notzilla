/*
 * url.h - Win98 SafeBrowser: minimal URL handling (portable C99)
 */
#ifndef SB_URL_H
#define SB_URL_H

#include <stddef.h>
#include <stdint.h>

#define URL_MAX 2048

typedef struct {
    char scheme[16];     /* "https", "http", "file", "about" (lowercase) */
    char host[256];      /* lowercase, no port */
    int  port;           /* 0 = default */
    char path[URL_MAX];  /* path + query, starts with '/' (or about: text) */
} url_parts;

int      url_parse(const char *url, url_parts *u);              /* 1 ok */
/* typed text -> absolute URL ("example.com" -> "https://example.com/") */
void     url_from_user(const char *typed, char *out, size_t cap);
void     url_set_search_prefix(const char *prefix);   /* default http://frogfind.com/?q= */
/* resolve href against base (RFC 3986 subset); returns 1 ok */
int      url_resolve(const char *base, const char *href, char *out, size_t cap);
/* file:///C:/dir/a.html -> C:\dir\a.html ; returns 1 if it was a file URL */
int      url_to_local_path(const char *url, char *out, size_t cap);
uint32_t url_host_hash(const char *url);
/* drop utm_*, fbclid, gclid tracking parameters in place */
void     url_strip_tracking(char *url);
/* DDG /l/?uddg= and Google /url?q= click redirects -> real target; 1 if changed */
int      url_unwrap_redirect(char *url, size_t cap);

#endif
