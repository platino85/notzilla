/*
 * extractors.h - NotZilla 98: site-specific translators (portable C99)
 *
 * Each extractor turns a hostile, JavaScript-heavy page into a small,
 * well-formed HTML 3.2 document that is then fed to the normal streaming
 * parser (so the output gets the same escaping, CP1252 conversion and
 * memory limits as any other page):
 *   EX_YOUTUBE - reads the ytInitialData JSON from the raw <script> stream
 *                (via the parser's raw sink): title, channel, views, date,
 *                description, related videos, video id; search results.
 *                The UI then downloads i.ytimg.com/vi/<id>/mqdefault.jpg and
 *                shows it next to a QR code for youtu.be/<id>.
 *   EX_REDDIT  - asks for the .json form of the URL and prints the post and
 *                the comment tree as nested lists (fallback: old.reddit.com).
 *   EX_FEED    - RSS 2.0 / Atom (Google News and any /rss or /feed URL):
 *                title, source, date, plain-text summary.
 *   EX_PEERTUBE- PeerTube through its JSON API (any instance: /w/<id>,
 *                /videos/watch/<id>, channels, playlists; Sepia Search):
 *                lists, video page, MP4 files, "nzmp4:" link for the player.
 *   EX_ARCHIVE - archive.org items (/metadata/<id>) and search
 *                (advancedsearch.php): files, the smallest H.264 MP4.
 * Input buffers are capped (EX_MAX_BUFFER); a truncated document just
 * yields fewer items.
 */
#ifndef SB_EXTRACTORS_H
#define SB_EXTRACTORS_H

#include <stddef.h>

enum { EX_GENERIC = 0, EX_YOUTUBE, EX_REDDIT, EX_FEED, EX_DDG, EX_YTAPI, EX_PEERTUBE, EX_ARCHIVE };
#define EX_MAX_BUFFER (2u * 1024u * 1024u)

typedef struct {
    int    kind;
    char   url[2048];
    char  *buf;                 /* captured JSON / XML */
    size_t n, cap;
    int    overflow;
    /* YouTube script capture state */
    int    yt_capturing, yt_done;
    char   yt_head[256];
    size_t yt_headn;
    /* results of ex_finish() */
    char   title[256];
    char   thumb_url[256];      /* image to show at the top, or "" */
    char   qr_url[256];         /* QR to show, or "" */
    int    utf8;                /* encoding of the produced HTML */
    char   next_url[512];       /* ex_finish() == NULL + this: fetch it next, same page (YouTube) */
} ex_state;

int         extractor_for_url(const char *url);
const char *extractor_name(int ex);
/* URL actually requested (Reddit: .json?raw_json=1) */
void        ex_request_url(int kind, const char *url, char *out, size_t cap);
/* extra request headers (YouTube: consent cookie) or NULL */
void ex_set_yt_cookie(const char *cookie);   /* youtube.com login cookies, NULL = none */
const char *ex_extra_headers(int kind, const char *request_url);
/* Reddit fallback when the JSON API refuses: old.reddit.com HTML */
int         ex_fallback_url(int kind, const char *url, char *out, size_t cap);
/* should this response be buffered for an extractor (instead of streamed)? */
int         ex_buffers(int kind, const char *content_type);

void  ex_begin(ex_state *x, int kind, const char *url);
void  ex_feed(ex_state *x, const char *data, size_t n);
/* parser raw sink: data == NULL marks the start of a new <script> */
void  ex_script_sink(void *x, const char *data, size_t n);
/* returns a malloc'd HTML document (caller frees) or NULL if nothing found */
char *ex_finish(ex_state *x, size_t *len);
void  ex_free(ex_state *x);

/* YouTube pages through Invidious / Piped: instances from [Video] Istanza / Riserva */
void  ex_set_yt_instances(const char *list);       /* comma separated, then the built-in ones */
int   ex_yt_add_instance(const char *url);         /* 1 if new */
const char *ex_yt_instance(int i);                /* NULL past the end */
void  ex_yt_promote(int i);                       /* answered: first from now on */
int   ex_yt_is_piped(const char *inst);
int   ex_yt_last_good(void);                      /* instance of the last good page, -1 = none */
/* API URL for a youtube.com / youtu.be address on instance 0 or 1; 0 if unset */
int   ex_yt_api_url(const char *url, int which, char *out, size_t cap);

/* YouTube directly: pages, channels (RSS), home = feeds of [YouTube] Canali */
void  ex_set_yt_direct(int on);
void  ex_set_yt_channels(const char *list);       /* "UC..,UC.." ; NULL/empty = built-in */
/* JavaScript-only page: text of title/h1-h4/p/li/a + JSON-LD as HTML 3.2; NULL if too little */
char *ex_text_rescue(const char *html, size_t n, const char *url, size_t *len);

#endif
