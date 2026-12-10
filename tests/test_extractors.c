/* test_extractors.c - host tests for json.c and extractors.c */
#include "../src/json.h"
#include "../src/extractors.h"
#include "../src/stream_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define HAS(s, n) CHECK((s) && strstr((s), (n)))
#define HASNT(s, n) CHECK(!(s) || !strstr((s), (n)))

static void test_json(void)
{
    const char *j = "{ \"a\": 1, \"b\": {\"c\": [10, \"x\\u00e8\\ud83d\\ude00\", {\"d\": true}]},"
                    " \"t\": {\"runs\": [{\"text\": \"Ciao \"}, {\"text\": \"mondo\"}]}, \"s\": {\"simpleText\": \"S\"} }";
    const char *e = j + strlen(j), *v;
    char o[64];
    CHECK(js_scalar(js_get(j, e, "a"), e, o, sizeof o) == 1 && !strcmp(o, "1"));
    v = js_path(j, e, "b.c");
    CHECK(v && *v == '[');
    CHECK(js_scalar(js_at(v, e, 0), e, o, sizeof o) == 2 && !strcmp(o, "10"));
    CHECK(js_str(js_at(v, e, 1), e, o, sizeof o) == 7 && !strcmp(o, "x\xc3\xa8\xf0\x9f\x98\x80"));
    CHECK(js_scalar(js_get(js_at(v, e, 2), e, "d"), e, o, sizeof o) == 4);
    CHECK(js_at(v, e, 3) == NULL);
    CHECK(js_text(js_get(j, e, "t"), e, o, sizeof o) == 10 && !strcmp(o, "Ciao mondo"));
    CHECK(js_text(js_get(j, e, "s"), e, o, sizeof o) == 1);
    CHECK(js_get(j, e, "zz") == NULL);
    CHECK(js_find(j, e, "d") != NULL);
    CHECK(js_text(NULL, e, o, sizeof o) < 0);
    CHECK(js_get(NULL, e, "a") == NULL);
    /* truncated / hostile input never reads past e */
    {
        size_t n;
        for (n = 0; n < strlen(j); n++) {
            char *c = (char *)malloc(n ? n : 1);
            memcpy(c, j, n);
            js_path(c, c + n, "b.c");
            js_text(js_get(c, c + n, "t"), c + n, o, sizeof o);
            js_skip(c, c + n);
            js_find(c, c + n, "text");
            free(c);
        }
    }
    {   /* deep nesting is refused, not recursed */
        static char deep[4000];
        memset(deep, '[', 2000);
        CHECK(js_skip(deep, deep + 2000) == NULL);
    }
    /* small output buffers */
    CHECK(js_str("\"abcdef\"", "\"abcdef\"" + 8, o, 4) == 3 && !strcmp(o, "abc"));
}

static char *run(int kind, const char *url, const char *body, int via_parser, ex_state *x, size_t *len)
{
    ex_begin(x, kind, url);
    if (via_parser) {
        sp_parser *p = sp_create();
        sp_begin(p, NULL, 0, 1);
        sp_set_raw_sink(p, ex_script_sink, x);
        /* feed in odd-sized chunks to exercise the streaming capture */
        {
            size_t i, n = strlen(body);
            for (i = 0; i < n; i += 7) sp_feed(p, body + i, n - i < 7 ? n - i : 7);
        }
        sp_end(p);
        sp_destroy(p);
    } else {
        size_t i, n = strlen(body);
        for (i = 0; i < n; i += 5) ex_feed(x, body + i, n - i < 5 ? n - i : 5);
    }
    return ex_finish(x, len);
}

static void test_classify(void)
{
    char o[512];
    CHECK(extractor_for_url("https://www.youtube.com/watch?v=abc") == EX_YOUTUBE);
    CHECK(extractor_for_url("https://youtu.be/abcdefghijk") == EX_YOUTUBE);
    CHECK(extractor_for_url("https://notyoutube.com/") == EX_GENERIC);
    CHECK(extractor_for_url("https://www.reddit.com/r/windows98/") == EX_REDDIT);
    CHECK(extractor_for_url("https://old.reddit.com/r/windows98/") == EX_GENERIC);
    CHECK(extractor_for_url("https://news.google.com/rss?hl=it") == EX_FEED);
    CHECK(extractor_for_url("https://html.duckduckgo.com/html/") == EX_DDG);
    ex_request_url(EX_YOUTUBE, "https://youtu.be/dQw4w9WgXcQ?t=3", o, sizeof o);
    CHECK(!strcmp(o, "https://m.youtube.com/watch?v=dQw4w9WgXcQ"));
    CHECK(strstr(ex_extra_headers(EX_YOUTUBE, o), "Mobile Safari") != NULL);
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/shorts/dQw4w9WgXcQ", o, sizeof o);
    CHECK(!strcmp(o, "https://m.youtube.com/watch?v=dQw4w9WgXcQ"));
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/channel/UCLx053rWZxCiYWsBETgdKrQ/videos", o, sizeof o);
    CHECK(!strcmp(o, "https://www.youtube.com/feeds/videos.xml?channel_id=UCLx053rWZxCiYWsBETgdKrQ"));
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/user/pippo", o, sizeof o);
    CHECK(!strcmp(o, "https://www.youtube.com/feeds/videos.xml?user=pippo"));
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/playlist?list=PL123", o, sizeof o);
    CHECK(!strcmp(o, "https://www.youtube.com/feeds/videos.xml?playlist_id=PL123"));
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/@LGR/videos", o, sizeof o);
    CHECK(!strcmp(o, "https://www.youtube.com/@LGR"));
    CHECK(strstr(ex_extra_headers(EX_YOUTUBE, o), "Windows NT") != NULL);
    ex_request_url(EX_YOUTUBE, "https://www.youtube.com/", o, sizeof o);
    CHECK(!strncmp(o, "https://www.youtube.com/feeds/videos.xml?channel_id=UC", 54));
    ex_request_url(EX_GENERIC, "https://it.wikipedia.org/wiki/Windows_98", o, sizeof o);
    CHECK(!strcmp(o, "https://it.m.wikipedia.org/wiki/Windows_98"));
    ex_request_url(EX_GENERIC, "https://it.m.wikipedia.org/wiki/Windows_98", o, sizeof o);
    CHECK(!strcmp(o, "https://it.m.wikipedia.org/wiki/Windows_98"));
    ex_request_url(EX_GENERIC, "https://web.archive.org/web/19961022174605/http://www.cocacola.com/", o, sizeof o);
    CHECK(!strcmp(o, "https://web.archive.org/web/19961022174605if_/http://www.cocacola.com/"));
    ex_request_url(EX_GENERIC, "https://web.archive.org/web/19961022174605if_/http://www.cocacola.com/", o, sizeof o);
    CHECK(!strcmp(o, "https://web.archive.org/web/19961022174605if_/http://www.cocacola.com/"));
    ex_request_url(EX_GENERIC, "https://www.wikipedia.org/", o, sizeof o);
    CHECK(!strcmp(o, "https://www.wikipedia.org/"));
    ex_request_url(EX_REDDIT, "https://www.reddit.com/r/windows98/", o, sizeof o);
    CHECK(!strcmp(o, "https://www.reddit.com/r/windows98.json?raw_json=1"));
    ex_request_url(EX_REDDIT, "https://www.reddit.com/r/windows98/.json", o, sizeof o);
    CHECK(!strcmp(o, "https://www.reddit.com/r/windows98/.json"));
    ex_request_url(EX_REDDIT, "https://www.reddit.com/r/w/?after=t3_x", o, sizeof o);
    CHECK(!strcmp(o, "https://www.reddit.com/r/w.json?raw_json=1&after=t3_x"));
    CHECK(ex_fallback_url(EX_REDDIT, "https://www.reddit.com/r/windows98/", o, sizeof o) && !strcmp(o, "https://old.reddit.com/r/windows98/"));
    CHECK(ex_buffers(EX_FEED, "application/rss+xml; charset=UTF-8"));
    CHECK(ex_buffers(EX_REDDIT, "application/json"));
    CHECK(!ex_buffers(EX_GENERIC, "text/html"));
    CHECK(!ex_buffers(EX_GENERIC, "application/xhtml+xml"));
}

static const char yt_watch[] =
    "<html><head><title>x</title><script>var a=1;</script></head><body><p>JS richiesto</p>"
    "<script nonce=\"q\">var ytInitialData = {\"contents\":{\"twoColumnWatchNextResults\":{\"results\":{\"results\":{\"contents\":["
    "{\"videoPrimaryInfoRenderer\":{\"title\":{\"runs\":[{\"text\":\"Win98 <b>restauro</b> & test\"}]},"
    "\"viewCount\":{\"videoViewCountRenderer\":{\"viewCount\":{\"simpleText\":\"12.345 visualizzazioni\"}}},"
    "\"dateText\":{\"simpleText\":\"1 gen 2025\"}}},"
    "{\"videoSecondaryInfoRenderer\":{\"owner\":{\"videoOwnerRenderer\":{\"title\":{\"runs\":[{\"text\":\"RetroCanale\"}]},"
    "\"subscriberCountText\":{\"simpleText\":\"10K iscritti\"}}},"
    "\"attributedDescription\":{\"content\":\"Riga uno\\nRiga due \\u00e0\"}}}]}},"
    "\"secondaryResults\":{\"secondaryResults\":{\"results\":["
    "{\"compactVideoRenderer\":{\"videoId\":\"AAAAAAAAAAA\",\"title\":{\"simpleText\":\"Correlato uno\"},"
    "\"longBylineText\":{\"runs\":[{\"text\":\"Altro\"}]},\"viewCountText\":{\"simpleText\":\"5 visualizzazioni\"},"
    "\"lengthText\":{\"simpleText\":\"3:00\"}}},"
    "{\"compactVideoRenderer\":{\"videoId\":\"AAAAAAAAAAA\",\"title\":{\"simpleText\":\"Duplicato\"}}},"
    "{\"lockupViewModel\":{\"contentId\":\"BBBBBBBBBBB\",\"contentType\":\"LOCKUP_CONTENT_TYPE_VIDEO\","
    "\"metadata\":{\"lockupMetadataViewModel\":{\"title\":{\"content\":\"Correlato due\"},"
    "\"metadata\":{\"contentMetadataViewModel\":{\"metadataRows\":[{\"metadataParts\":[{\"text\":{\"content\":\"Canale2\"}}]},"
    "{\"metadataParts\":[{\"text\":{\"content\":\"1 mln\"}},{\"text\":{\"content\":\"2 anni fa\"}}]}]}}}}}},"
    "{\"lockupViewModel\":{\"contentId\":\"PLxxxxxxxxx\",\"contentType\":\"LOCKUP_CONTENT_TYPE_PLAYLIST\"}}"
    "]}}}},\"currentVideoEndpoint\":{\"watchEndpoint\":{\"videoId\":\"dQw4w9WgXcQ\"}}};</script>"
    "<script>var after=1;</script></body></html>";

static const char yt_search[] =
    "<script>window[\"ytInitialData\"] = {\"x\":[{\"videoRenderer\":{\"videoId\":\"CCCCCCCCCCC\","
    "\"title\":{\"runs\":[{\"text\":\"Risultato\"}]},\"ownerText\":{\"runs\":[{\"text\":\"Chi\"}]}}},"
    "{\"videoRenderer\":{\"videoId\":\"bad id!\",\"title\":{\"runs\":[{\"text\":\"Cattivo\"}]}}}]};</script>";

static void test_youtube(void)
{
    ex_state x; size_t n; char *h;
    memset(&x, 0, sizeof x);
    h = run(EX_YOUTUBE, "https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=1", yt_watch, 1, &x, &n);
    HAS(h, "<h1>Win98 &lt;b&gt;restauro&lt;/b&gt; &amp; test</h1>");
    HAS(h, "RetroCanale"); HAS(h, "10K iscritti"); HAS(h, "12.345 visualizzazioni"); HAS(h, "1 gen 2025");
    HAS(h, "Riga uno<br>Riga due \xc3\xa0");
    HAS(h, "watch?v=AAAAAAAAAAA\">Correlato uno</a><br>Altro &middot; 5 visualizzazioni - 3:00");
    HASNT(h, "Duplicato");
    HAS(h, "watch?v=BBBBBBBBBBB\">Correlato due</a>");
    HAS(h, "Canale2 - 1 mln - 2 anni fa");
    HASNT(h, "PLxxxx");
    CHECK(!strcmp(x.thumb_url, "https://i.ytimg.com/vi/dQw4w9WgXcQ/mqdefault.jpg"));
    CHECK(!strcmp(x.qr_url, "https://youtu.be/dQw4w9WgXcQ"));
    CHECK(h && strlen(h) == n);
    if (getenv("SHOW")) puts(h);
    free(h); ex_free(&x);

    h = run(EX_YOUTUBE, "https://www.youtube.com/results?search_query=win+98", yt_search, 1, &x, &n);
    HAS(h, "Risultati per: <b>win 98</b>");
    HAS(h, "watch?v=CCCCCCCCCCC\">Risultato</a><br>Chi");
    HASNT(h, "Cattivo");
    CHECK(!x.thumb_url[0]);
    free(h); ex_free(&x);

    h = run(EX_YOUTUBE, "https://www.youtube.com/", "<html><body>nulla</body></html>", 1, &x, &n);
    CHECK(h == NULL);
    ex_free(&x);
}

static const char yt_mobile[] =
    "<html><head><title>Titolo - YouTube</title>"
    "<meta property=\"og:title\" content=\"Restauro &amp; prova Win98\">"
    "<meta property=\"og:image\" content=\"https://i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg\">"
    "<meta property=\"og:description\" content=\"Breve\">"
    "<meta itemprop=\"datePublished\" content=\"2025-03-04T10:00:00-08:00\"></head><body>"
    "<script>var ytInitialPlayerResponse = {\"videoDetails\":{\"videoId\":\"dQw4w9WgXcQ\",\"title\":\"T\","
    "\"shortDescription\":\"Descrizione lunga\\nseconda riga\",\"author\":\"RetroCanale\",\"viewCount\":\"12345\"}};</script>"
    "<script>var ytInitialData = '\\x7b\\x22contents\\x22:\\x7b\\x22videoWithContextRenderer\\x22:\\x7b\\x22videoId\\x22:"
    "\\x22EEEEEEEEEEE\\x22,\\x22headline\\x22:\\x7b\\x22runs\\x22:[\\x7b\\x22text\\x22:\\x22Correlato \\\\u00e8\\x22\\x7d]\\x7d\\x7d\\x7d\\x7d';</script>"
    "</body></html>";

static const char yt_feed[] =
    "<?xml version=\"1.0\"?><feed xmlns:yt=\"x\" xmlns:media=\"y\"><title>LGR</title>"
    "<entry><yt:videoId>FFFFFFFFFFF</yt:videoId><title>Vecchio PC</title><author><name>LGR</name></author>"
    "<published>2025-01-02T00:00:00+00:00</published><media:group><media:community>"
    "<media:statistics views=\"9876\"/></media:community></media:group></entry>"
    "<entry><yt:videoId>GGGGGGGGGGG</yt:videoId><title>Altro &amp; ancora</title><author><name>LGR</name></author>"
    "<published>2025-02-02T00:00:00+00:00</published></entry></feed>";

static void test_youtube_direct(void)
{
    ex_state x; size_t n; char *h;
    memset(&x, 0, sizeof x);
    h = run(EX_YOUTUBE, "https://www.youtube.com/watch?v=dQw4w9WgXcQ", yt_mobile, 0, &x, &n);
    HAS(h, "<h1>Restauro &amp; prova Win98</h1>");
    HAS(h, "<b>RetroCanale</b>"); HAS(h, "12.345 visualizzazioni"); HAS(h, "04/03/2025");
    HAS(h, "Descrizione lunga<br>seconda riga");
    HAS(h, "nzvideo:dQw4w9WgXcQ");
    HAS(h, "watch?v=EEEEEEEEEEE\">Correlato \xc3\xa8</a>");
    CHECK(!strcmp(x.thumb_url, "https://i.ytimg.com/vi/dQw4w9WgXcQ/mqdefault.jpg"));
    CHECK(!strcmp(x.qr_url, "https://youtu.be/dQw4w9WgXcQ"));
    if (getenv("SHOW")) puts(h ? h : "(null)");
    free(h); ex_free(&x);

    h = run(EX_YOUTUBE, "https://www.youtube.com/channel/UCLx053rWZxCiYWsBETgdKrQ", yt_feed, 0, &x, &n);
    HAS(h, "<h1>LGR</h1>");
    HAS(h, "watch?v=FFFFFFFFFFF\">Vecchio PC</a>");
    HAS(h, "02/01/2025"); HAS(h, "9.876 visualizzazioni"); HAS(h, "nzvideo:GGGGGGGGGGG");
    HAS(h, "Altro &amp; ancora");
    HAS(h, "UCLx053rWZxCiYWsBETgdKrQ");
    free(h); ex_free(&x);

    /* @handle: the page gives the id, then the feed is requested */
    h = run(EX_YOUTUBE, "https://www.youtube.com/@LGR", "<html><link rel=\"alternate\" type=\"application/rss+xml\" "
            "href=\"https://www.youtube.com/feeds/videos.xml?channel_id=UCLx053rWZxCiYWsBETgdKrQ\"></html>", 0, &x, &n);
    CHECK(h == NULL);
    CHECK(!strcmp(x.next_url, "https://www.youtube.com/feeds/videos.xml?channel_id=UCLx053rWZxCiYWsBETgdKrQ"));
    ex_free(&x);

    /* home: two channels, one request each, merged newest first */
    {
        char o[512];
        ex_set_yt_channels("UCLx053rWZxCiYWsBETgdKrQ, UC8uT9cgJorJPWu7ITLGo9Ww");
        ex_request_url(EX_YOUTUBE, "https://www.youtube.com/", o, sizeof o);
        h = run(EX_YOUTUBE, "https://www.youtube.com/", yt_feed, 0, &x, &n);
        CHECK(h == NULL && strstr(x.next_url, "UC8uT9cgJorJPWu7ITLGo9Ww"));
        ex_free(&x);
        ex_begin(&x, EX_YOUTUBE, "https://www.youtube.com/");     /* second feed failed: empty */
        h = ex_finish(&x, &n);
        HAS(h, "Ultimi video dei tuoi canali");
        CHECK(h && strstr(h, "GGGGGGGGGGG") && strstr(h, "FFFFFFFFFFF") && strstr(h, "GGGGGGGGGGG") < strstr(h, "FFFFFFFFFFF"));
        free(h); ex_free(&x);
        ex_set_yt_channels(NULL);
    }
}

static void test_rescue(void)
{
    static const char spa[] =
        "<html><head><title>Notizie SPA</title><meta name=\"description\" content=\"Il sito delle notizie\">"
        "<script type=\"application/ld+json\">{\"headline\":\"Titolo dell'articolo principale\",\"articleBody\":\"Corpo dell'articolo, abbastanza lungo.\"}</script>"
        "<script>window.x='<p>non questo</p>';</script><style>p{}</style></head><body><div id=root></div>"
        "<noscript><h2>Senza JS</h2><p>Paragrafo <b>uno</b> &egrave; qui</p><ul><li>Voce lista</li><li><a href=\"/a\">Link A</a></li></ul>"
        "<a href=\"javascript:x()\">no</a><a href=\"https://e.com/b\">Link B</a><a href=\"https://e.com/b\">Link B</a></noscript></body></html>";
    size_t n; char *h = ex_text_rescue(spa, strlen(spa), "https://e.com/", &n);
    HAS(h, "<h1>Notizie SPA</h1>");
    HAS(h, "Il sito delle notizie");
    HAS(h, "Titolo dell'articolo principale");
    HAS(h, "Corpo dell'articolo");
    HAS(h, "<h2>Senza JS</h2>");
    HAS(h, "Paragrafo uno \xc3\xa8 qui");
    HAS(h, "Voce lista");
    HAS(h, "href=\"/a\">Link A</a>");
    HAS(h, "href=\"https://e.com/b\">Link B</a>");
    HASNT(h, "non questo"); HASNT(h, "javascript:");
    CHECK(h && strstr(h, "Link B") && !strstr(strstr(h, "Link B") + 1, "Link B"));
    if (getenv("SHOW")) puts(h ? h : "(null)");
    free(h);
    h = ex_text_rescue("<html><script>x</script></html>", 30, "https://e.com/", &n);
    CHECK(h == NULL);
    {   /* every prefix: no crash */
        size_t L = strlen(spa), k;
        for (k = 1; k < L; k++) { char *c = (char *)malloc(k + 1); memcpy(c, spa, k); c[k] = 0; free(ex_text_rescue(c, k, "https://e.com/", &n)); free(c); }
    }
}

static const char rd_thread[] =
    "[{\"kind\":\"Listing\",\"data\":{\"children\":[{\"kind\":\"t3\",\"data\":{\"title\":\"Il mio 486 <funziona>\","
    "\"author\":\"pippo\",\"score\":42,\"num_comments\":3,\"subreddit_name_prefixed\":\"r/windows98\","
    "\"selftext\":\"Testo\\ncon a capo\",\"url\":\"https://www.reddit.com/r/windows98/comments/x/\"}}]}},"
    "{\"kind\":\"Listing\",\"data\":{\"children\":["
    "{\"kind\":\"t1\",\"data\":{\"author\":\"a1\",\"score\":5,\"body\":\"Primo\",\"replies\":{\"kind\":\"Listing\",\"data\":{\"children\":["
    "{\"kind\":\"t1\",\"data\":{\"author\":\"a2\",\"score\":-1,\"body\":\"Risposta\",\"replies\":\"\"}}]}}}},"
    "{\"kind\":\"more\",\"data\":{\"count\":7,\"children\":[\"x\"]}}]}}]";

static const char rd_list[] =
    "{\"kind\":\"Listing\",\"data\":{\"after\":\"t3_abc\",\"children\":["
    "{\"kind\":\"t3\",\"data\":{\"title\":\"Post A\",\"author\":\"u1\",\"score\":10,\"num_comments\":2,"
    "\"subreddit_name_prefixed\":\"r/vintagecomputing\",\"permalink\":\"/r/vintagecomputing/comments/a/post_a/\",\"domain\":\"self.vintagecomputing\"}},"
    "{\"kind\":\"t3\",\"data\":{\"title\":\"Post B\",\"author\":\"u2\",\"score\":3,\"num_comments\":0,"
    "\"subreddit_name_prefixed\":\"r/vintagecomputing\",\"permalink\":\"/r/vintagecomputing/comments/b/post_b/\",\"domain\":\"i.redd.it\"}}]}}";

static void test_reddit(void)
{
    ex_state x; size_t n; char *h;
    memset(&x, 0, sizeof x);
    h = run(EX_REDDIT, "https://www.reddit.com/r/windows98/comments/x/il_mio_486.json?raw_json=1", rd_thread, 0, &x, &n);
    HAS(h, "<h1>Il mio 486 &lt;funziona&gt;</h1>");
    HAS(h, "r/windows98 &middot; u/pippo &middot; 42 punti &middot; 3 commenti");
    HAS(h, "Testo<br>con a capo");
    HAS(h, "<li><b>u/a1</b> (5 punti)<br>Primo<ul><li><b>u/a2</b> (-1 punti)<br>Risposta</li></ul></li>");
    HAS(h, "altri 7 commenti");
    HAS(h, "https://old.reddit.com/r/windows98/comments/x/il_mio_486");
    HASNT(h, "Link:");
    if (getenv("SHOW")) puts(h);
    free(h); ex_free(&x);

    h = run(EX_REDDIT, "https://www.reddit.com/r/vintagecomputing/.json", rd_list, 0, &x, &n);
    HAS(h, "<h1>r/vintagecomputing</h1>");
    HAS(h, "<a href=\"https://www.reddit.com/r/vintagecomputing/comments/a/post_a/\">Post A</a>");
    HAS(h, "i.redd.it");
    HAS(h, "https://www.reddit.com/r/vintagecomputing/?after=t3_abc");
    free(h); ex_free(&x);

    h = run(EX_REDDIT, "https://www.reddit.com/r/x/.json", "{\"error\": 403}", 0, &x, &n);
    CHECK(h == NULL);
    ex_free(&x);
}

static const char rss[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?><rss version=\"2.0\"><channel><title>Google News - Italia</title>"
    "<link>https://news.google.com</link>"
    "<item><title>Notizia uno &amp; due - La Fonte</title><link>https://news.google.com/rss/articles/ABC?oc=5</link>"
    "<pubDate>Wed, 09 Dec 2026 10:00:00 GMT</pubDate>"
    "<description>&lt;a href=\"https://x\"&gt;Notizia uno &amp;amp; due - La Fonte&lt;/a&gt;&amp;nbsp;&lt;font&gt;La Fonte&lt;/font&gt;</description>"
    "<source url=\"https://www.lafonte.it\">La Fonte</source></item>"
    "<item><title><![CDATA[Titolo <con> CDATA]]></title><link>https://example.com/2</link>"
    "<description><![CDATA[<p>Riassunto <b>breve</b> &egrave; qui</p>]]></description></item>"
    "</channel></rss>";

static const char atom[] =
    "<?xml version=\"1.0\"?><feed xmlns=\"http://www.w3.org/2005/Atom\"><title type=\"text\">Blog Atom</title>"
    "<entry><title>Voce A</title><link rel=\"replies\" href=\"https://e.com/a#c\"/><link rel=\"alternate\" href=\"https://e.com/a\"/>"
    "<updated>2026-12-01T00:00:00Z</updated><summary>Sommario A</summary></entry>"
    "<entry><title>Voce B</title><link href=\"https://e.com/b\"/><content type=\"html\">&lt;p&gt;Corpo B&lt;/p&gt;</content></entry></feed>";

static void test_feed(void)
{
    ex_state x; size_t n; char *h;
    memset(&x, 0, sizeof x);
    h = run(EX_FEED, "https://news.google.com/rss?hl=it", rss, 0, &x, &n);
    HAS(h, "<title>Google News - Italia</title>");
    HAS(h, "<h3><a href=\"https://news.google.com/rss/articles/ABC?oc=5\">Notizia uno &amp; due - La Fonte</a></h3>");
    HAS(h, "La Fonte &middot; Wed, 09 Dec 2026 10:00:00 GMT");
    HAS(h, "<a href=\"https://www.lafonte.it\">sito della fonte</a>");
    HAS(h, "Titolo &lt;con&gt; CDATA");
    HAS(h, "<p>Riassunto breve \xc3\xa8 qui</p>");
    HASNT(h, "Notizia uno &amp; due - La Fonte La Fonte</p>");
    if (getenv("SHOW")) puts(h);
    free(h); ex_free(&x);

    h = run(EX_FEED, "https://e.com/atom.xml", atom, 0, &x, &n);
    HAS(h, "<h1>Blog Atom</h1>");
    HAS(h, "<a href=\"https://e.com/a\">Voce A</a>");
    HAS(h, "2026-12-01T00:00:00Z");
    HAS(h, "Sommario A");
    HAS(h, "<a href=\"https://e.com/b\">Voce B</a>");
    HAS(h, "<p>Corpo B</p>");
    free(h); ex_free(&x);

    h = run(EX_FEED, "https://e.com/l1.rss", "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><rss><channel><title>Citt\xe0</title>"
            "<item><title>Perch\xe9 &egrave;</title><link>https://e.com/x</link></item></channel></rss>", 0, &x, &n);
    HAS(h, "<h1>Citt\xc3\xa0</h1>");
    HAS(h, ">Perch\xc3\xa9 \xc3\xa8</a>");
    CHECK(x.utf8 == 1);
    free(h); ex_free(&x);

    h = run(EX_FEED, "https://e.com/feed", "<html><body>non un feed</body></html>", 0, &x, &n);
    CHECK(h == NULL);
    ex_free(&x);
}

static void test_fuzz(void)
{
    /* every prefix of every sample must be handled without crashing (ASan) */
    const char *s[] = { yt_watch, rd_thread, rd_list, rss, atom };
    int k[] = { EX_YOUTUBE, EX_REDDIT, EX_REDDIT, EX_FEED, EX_FEED };
    int i;
    for (i = 0; i < 5; i++) {
        size_t n, L = strlen(s[i]);
        for (n = 1; n < L; n += (i == 0 ? 3 : 1)) {
            ex_state x; size_t len; char *h, *c = (char *)malloc(n + 1);
            memcpy(c, s[i], n); c[n] = 0;
            memset(&x, 0, sizeof x);
            h = run(k[i], "https://www.youtube.com/watch?v=dQw4w9WgXcQ", c, k[i] == EX_YOUTUBE, &x, &len);
            free(h); ex_free(&x); free(c);
        }
    }
}

int main(void)
{
    test_json();
    test_classify();
    test_youtube();
    test_youtube_direct();
    test_rescue();
    test_reddit();
    test_feed();
    test_fuzz();
    if (fails) { printf("test_extractors: %d FAILED\n", fails); return 1; }
    printf("test_extractors: all OK\n");
    return 0;
}
