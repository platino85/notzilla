/* Host-side unit tests for stream_parser.c (build: make test) */
#include "../src/stream_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *tname[] = { "NONE","TEXT","HEADING","PARA","BLOCK_END","BR","HR","LI",
    "LINK","/LINK","B","/B","PRE","/PRE","IMG","FORM","/FORM","INPUT","COLLAPSED","/LIST",
    "S","/S","TABLE","TR","TD","/TABLE" };

/* serialise tokens to a string for comparisons */
static void dump(sp_parser *p, char *out, size_t cap)
{
    uint32_t n, nl, i; size_t o = 0;
    const sp_token *t = sp_tokens(p, &n);
    const sp_link *l = sp_links(p, &nl);
    const char *pool = sp_pool(p);
    out[0] = 0;
    for (i = 0; i < n && o + 300 < cap; i++) {
        o += (size_t)sprintf(out + o, "[%s", tname[t[i].type]);
        if (t[i].type == TOK_TEXT || t[i].type == TOK_IMG)
            o += (size_t)sprintf(out + o, " '%.*s'", (int)t[i].len, pool + t[i].off);
        else if (t[i].type == TOK_LINK_START)
            o += (size_t)sprintf(out + o, " %s", pool + l[t[i].aux - 1].off);
        else if (t[i].type == TOK_INPUT)
            o += (size_t)sprintf(out + o, " %d %s='%s'", t[i].aux, pool + t[i].off,
                                 pool + t[i].off + strlen(pool + t[i].off) + 1);
        else if (t[i].aux)
            o += (size_t)sprintf(out + o, " %d", t[i].aux);
        o += (size_t)sprintf(out + o, "]");
    }
}

static void parse_chunked(sp_parser *p, const char *html, size_t chunk, sp_boilerplate *bp)
{
    size_t n = strlen(html), i;
    sp_begin(p, bp, 42, 1);
    for (i = 0; i < n; i += chunk) sp_feed(p, html + i, (n - i < chunk) ? n - i : chunk);
    sp_end(p);
}

static char sinkbuf[4096]; static size_t nsink;
static void sink(void *u, const char *d, size_t n)
{
    (void)u;
    if (!d) return;                                   /* script start marker */
    if (nsink + n < sizeof sinkbuf) { memcpy(sinkbuf + nsink, d, n); nsink += n; }
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb"); char *b; long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    b = (char *)malloc((size_t)n + 1);
    *len = fread(b, 1, (size_t)n, f); b[*len] = 0; fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    static char a[65536], b[65536];
    sp_parser *p = sp_create();
    size_t chunks[] = { 1, 2, 3, 7, 64, 100000 };
    unsigned k;

    const char *doc =
        "<!DOCTYPE html><html><head><title>Ciao &amp; benvenuti</title>"
        "<meta charset=\"utf-8\"><style>body{color:red} a<b {}</style>"
        "<script>var s = \"</scr\" + \"ipt>\"; if (a<b) x();</script></head><body>"
        "<!-- commento -- con > dentro -->"
        "<h1>Titolo   principale</h1>"
        "<p>Perch\xC3\xA9 caff\xC3\xA8 &egrave; buono &#8364; 5 &lt;3 &bogus; AT&T</p>"
        "<a href=\"/news?id=1&amp;x=2\">Notizia <b>uno</b></a>"
        "<svg><g><svg></svg><text>NO</text></g></svg>"
        "<iframe src=x>NO</iframe><div hidden>NO</div><span style=\"display:none\">NO</span>"
        "<img src=\"https://www.google-analytics.com/c.gif\" alt=\"NO\">"
        "<img src=\"/pic.png\" alt=\"Foto gatto\" width=300 height=200>"
        "<ul><li>Uno<li>Due</ul>"
        "<form action=\"/search\" method=\"get\"><input type=\"text\" name=\"q\" value=\"x\">"
        "<input type=submit value=Cerca></form>"
        "<a href=\"javascript:void(0)\">js</a>"
        "</body></html>";

    /* 1. chunk-size independence: the core streaming property */
    parse_chunked(p, doc, 100000, NULL);
    dump(p, a, sizeof a);
    printf("tokens: %s\n\ntitle: '%s'\n", a, sp_title(p));
    for (k = 0; k < sizeof chunks / sizeof chunks[0]; k++) {
        parse_chunked(p, doc, chunks[k], NULL);
        dump(p, b, sizeof b);
        if (strcmp(a, b)) printf("chunk %u differs:\n%s\n", (unsigned)chunks[k], b);
        CHECK(strcmp(a, b) == 0);
    }
    CHECK(strcmp(sp_title(p), "Ciao & benvenuti") == 0);
    CHECK(strstr(a, "NO") == NULL);                      /* svg/iframe/hidden/tracker gone */
    CHECK(strstr(a, "color") == NULL && strstr(a, "x()") == NULL);
    CHECK(strstr(a, "Perch\xE9 caff\xE8 \xE8 buono \x80 5 <3 &bogus; AT&T") != NULL);
    CHECK(strstr(a, "[LINK /news?id=1&x=2][TEXT 'Notizia '][B][TEXT 'uno'][/B][/LINK]") != NULL);
    CHECK(strstr(a, "[IMG 'Foto gatto']") != NULL);
    CHECK(strstr(a, "[INPUT 1 q='x']") != NULL && strstr(a, "[INPUT 3 ='Cerca']") != NULL);
    CHECK(strstr(a, "js") == NULL || strstr(a, "LINK javascript") == NULL);
    CHECK(sp_get_stats(p)->trackers_blocked == 1);
    CHECK(sp_get_stats(p)->script_blocks == 1);

    /* 2. raw sink receives script bytes intact, even across chunk splits */
    {
        const char *yt = "<html><script>var ytInitialData = {\"a\":\"</b>\"};</script><p>x</p>";
        nsink = 0; sp_set_raw_sink(p, sink, NULL);
        parse_chunked(p, yt, 3, NULL);
        sinkbuf[nsink] = 0;
        printf("sink: '%s'\n", sinkbuf);
        CHECK(strcmp(sinkbuf, "var ytInitialData = {\"a\":\"</b>\"};") == 0);
        sp_set_raw_sink(p, NULL, NULL);
    }

    /* 3. in-page dedup of repeated long blocks */
    {
        const char *rep = "<p>Questo paragrafo e' ripetuto identico piu' volte nella pagina.</p>"
                          "<p>Questo paragrafo e' ripetuto identico piu' volte nella pagina.</p>"
                          "<p>Questo paragrafo e' ripetuto identico piu' volte nella pagina.</p><p>Fine</p>";
        parse_chunked(p, rep, 5, NULL);
        dump(p, a, sizeof a);
        printf("dedup: %s\n", a);
        CHECK(sp_get_stats(p)->blocks_dedup == 2);
        CHECK(strstr(a, "[COLLAPSED 2]") != NULL);
    }

    /* 4. cross-page boilerplate: nav seen on page 1 is collapsed on page 2 */
    {
        static sp_boilerplate bp;
        const char *p1 = "<nav><a href=/>Home</a> <a href=/chi>Chi siamo</a></nav><p>Articolo uno</p>";
        const char *p2 = "<nav><a href=/>Home</a> <a href=/chi>Chi siamo</a></nav><p>Articolo due</p>";
        parse_chunked(p, p1, 4, &bp);
        CHECK(sp_get_stats(p)->blocks_dedup == 0);
        parse_chunked(p, p2, 4, &bp);
        dump(p, a, sizeof a);
        printf("page2: %s\n", a);
        CHECK(sp_get_stats(p)->blocks_dedup >= 1 && strstr(a, "Chi siamo") == NULL);
        CHECK(strstr(a, "Articolo due") != NULL);
    }

    /* 4b. options: Dieta Web off keeps repeats, AdBlock off keeps tracker images */
    {
        const char *rep = "<p>Questo paragrafo e' ripetuto identico piu' volte nella pagina.</p>"
                          "<p>Questo paragrafo e' ripetuto identico piu' volte nella pagina.</p>"
                          "<img src=\"https://www.google-analytics.com/c.gif\" alt=\"pixel\">";
        sp_set_options(p, 0, 0);
        parse_chunked(p, rep, 5, NULL);
        CHECK(sp_get_stats(p)->blocks_dedup == 0 && sp_get_stats(p)->trackers_blocked == 0);
        sp_set_options(p, 1, 1);
        parse_chunked(p, rep, 5, NULL);
        CHECK(sp_get_stats(p)->blocks_dedup == 1 && sp_get_stats(p)->trackers_blocked == 1);
    }

    /* 5. SPA detection */
    {
        parse_chunked(p, "<html><body><div id=\"root\"></div><script src=/main.js></script></body></html>", 9, NULL);
        CHECK(sp_looks_like_spa(p));
        parse_chunked(p, doc, 9, NULL);
        CHECK(!sp_looks_like_spa(p));
    }

    /* 6. optional: parse a real file given on the command line */
    if (argc > 1) {
        size_t n; char *f = slurp(argv[1], &n);
        if (f) {
            const sp_stats *s;
            sp_begin(p, NULL, 0, 1);
            sp_feed(p, f, n); sp_end(p);
            s = sp_get_stats(p);
            { uint32_t nt; sp_tokens(p, &nt);
            printf("\n%s: %u bytes in, %u skipped, %u text, %u tokens, %u links (%u dup), "
                   "%u dedup blocks, %u trackers, spa=%d, mem used %u KB / reserved %u KB, title '%s'\n",
                   argv[1], s->bytes_in, s->bytes_skipped, s->text_bytes, nt, s->links, s->links_dup,
                   s->blocks_dedup, s->trackers_blocked, sp_looks_like_spa(p),
                   (unsigned)(sp_memory_used(p) / 1024), (unsigned)(sp_memory_reserved() / 1024), sp_title(p)); }
            free(f);
        }
    }

    {   /* forms: select options, button labels, checked flags, inert buttons */
        static const char *fhtml =
            "<form action=\"/s\" method=post><input type=checkbox name=c checked>"
            "<select name=lang><option value=it>Italiano<option selected>English</option>"
            "<optgroup label=x><option value=\"de\"> Deutsch </option></optgroup></select>"
            "<button name=go value=1>Cerca <b>ora</b></button><input type=button value=JS>"
            "<input type=text name=q placeholder=\"Cerca...\" disabled></form>"
            "<button>Fuori</button><p>dopo</p>";
        uint32_t n, i; const sp_token *t; const char *pool;
        int seen = 0;
        parse_chunked(p, fhtml, 3, NULL);
        t = sp_tokens(p, &n); pool = sp_pool(p);
        for (i = 0; i < n; i++) {
            const char *nm = pool + t[i].off, *v = nm + strlen(nm) + 1, *lab = v + strlen(v) + 1;
            if (t[i].type != TOK_INPUT) continue;
            if (t[i].aux == SPI_CHECKBOX) { CHECK(!strcmp(nm, "c") && !strcmp(v, "on") && (t[i].flags & SPF_CHECKED)); seen |= 1; }
            if (t[i].aux == SPI_SELECT) { CHECK(!strcmp(nm, "lang") && !strcmp(v, "0it\tItaliano\n1English\tEnglish\n0de\tDeutsch")); seen |= 2; }
            if (t[i].aux == SPI_SUBMIT) { CHECK(!strcmp(nm, "go") && !strcmp(v, "1") && !strcmp(lab, "Cerca ora")); seen |= 4; }
            if (t[i].aux == SPI_BUTTON && !strcmp(v, "JS")) seen |= 8;
            if (t[i].aux == SPI_BUTTON && !strcmp(lab, "Fuori")) seen |= 16;
            if (t[i].aux == SPI_TEXT) { CHECK(!strcmp(nm, "q") && !strcmp(lab, "Cerca...") && (t[i].flags & SPF_DISABLED)); seen |= 32; }
        }
        dump(p, a, sizeof a);
        printf("forms: %s\n", a);
        CHECK(seen == 63);
        CHECK(strstr(a, "[TEXT 'dopo']") != NULL && strstr(a, "[TEXT ' Deutsch") == NULL && strstr(a, "[TEXT 'Deutsch") == NULL && strstr(a, "[TEXT 'ora']") == NULL);
    }
    {   /* images: size prefix, lazy data-src, srcset, no alt */
        static const char *ihtml =
            "<img src=\"/a.png\" width=120 height=80 alt=\"Uno\">"
            "<img src=\"data:image/gif;base64,R0l\" data-src=\"/lazy.jpg\">"
            "<img srcset=\"/s1.jpg 1x, /s2.jpg 2x\" alt=\"\">";
        uint32_t n, i, nl; const sp_token *t; const sp_link *l; const char *pool; int w, h, k = 0;
        parse_chunked(p, ihtml, 5, NULL);
        t = sp_tokens(p, &n); l = sp_links(p, &nl); pool = sp_pool(p);
        for (i = 0; i < n; i++) {
            if (t[i].type != TOK_IMG) continue;
            sp_img_size(pool, &t[i], &w, &h);
            if (k == 0) CHECK(w == 120 && h == 80 && t[i].len == 3 && !memcmp(pool + t[i].off, "Uno", 3) && !strcmp(pool + l[t[i].aux - 1].off, "/a.png"));
            if (k == 1) CHECK(w == 0 && h == 0 && t[i].len == 0 && !strcmp(pool + l[t[i].aux - 1].off, "/lazy.jpg"));
            if (k == 2) CHECK(t[i].aux && !strcmp(pool + l[t[i].aux - 1].off, "/s1.jpg"));
            k++;
        }
        CHECK(k == 3);
    }

    {   /* Moderno: CSS subset, style stack, tables */
        static const char *mhtml =
            "<html><head><style>/* c */ @media print { .x{color:red} } .red{color:#f00} p.note{font-style:italic}"
            "#top{text-align:center} .hide{display:none} .mw .infobox{background:#f8f9fa;display:none}"
            "a:hover{color:red} td.num{text-align:right;background-color:rgb(255,255,0)}</style></head>"
            "<body bgcolor=\"#FFFFEE\" text=black link=\"#0000CC\">"
            "<div id=top><span class=red>rosso</span></div>"
            "<div class=hide>NASCOSTO</div><div class=\"infobox\">visibile</div>"
            "<p class=note>corsivo<p>normale <i>it <b>bi</i> b?</b>"
            "<div class=red><div>interno</div>ancora rosso</div>fuori"
            "<table border=1 cellpadding=3 width=\"80%\"><tr bgcolor=\"#ccc\"><th>A<th colspan=2>B"
            "<tr><td class=num>1<td valign=top>x<table><tr><td>nested</table><td>y</table>"
            "<font color=green size=2>verde</font><mark>giallo</mark>";
        size_t ch[] = { 1, 3, 17, 100000 };
        unsigned c;
        for (c = 0; c < 4; c++) {
            uint32_t n, i, bg, fg, lk; const sp_token *t; const char *pool;
            int depth = 0, bad = 0, tables = 0, maxt = 0, tds = 0, red_text = 0, hidden = 0, ital = 0, rightnum = 0;
            uint32_t cur_fg[40] = {0}; int fgd = 0;
            parse_chunked(p, mhtml, ch[c], NULL);
            t = sp_tokens(p, &n); pool = sp_pool(p);
            for (i = 0; i < n; i++) {
                if (t[i].type == TOK_STYLE) {
                    if (t[i].aux != depth) bad++;
                    cur_fg[depth + 1] = (t[i].off & SP_COLOR_SET) ? SP_COLOR_RGB(t[i].off) : cur_fg[depth];
                    if (t[i].flags & SPS_ITALIC) ital++;
                    depth = t[i].aux + 1; fgd = depth;
                } else if (t[i].type == TOK_STYLE_END) {
                    if (t[i].aux >= depth) bad++;
                    depth = t[i].aux; fgd = depth;
                } else if (t[i].type == TOK_TABLE) { tables++; if (tables > maxt) maxt = tables; }
                else if (t[i].type == TOK_TABLE_END) tables--;
                else if (t[i].type == TOK_TD) {
                    tds++;
                    if (SPC_ALIGN(t[i].flags) == 3 && t[i].off == (SP_COLOR_SET | 0xFFFF00)) rightnum = 1;
                } else if (t[i].type == TOK_TEXT) {
                    if (t[i].len >= 5 && !memcmp(pool + t[i].off, "NASCO", 5)) hidden = 1;
                    if ((t[i].len >= 5 && !memcmp(pool + t[i].off, "rosso", 5)) ||
                        (t[i].len >= 6 && !memcmp(pool + t[i].off, "ancora", 6)))
                        red_text += cur_fg[fgd] == 0xFF0000;
                    if (t[i].len >= 5 && !memcmp(pool + t[i].off, "fuori", 5)) CHECK(depth == 0);
                }
            }
            sp_page_colors(p, &bg, &fg, &lk);
            if (c == 0) { dump(p, a, sizeof a); printf("moderno: %.900s\n", a); }
            CHECK(bad == 0 && depth == 0 && tables == 0 && maxt == 2);
            CHECK(tds == 6);
            CHECK(red_text == 2);
            CHECK(!hidden && ital >= 2 && rightnum);
            CHECK(bg == (SP_COLOR_SET | 0xFFFFEE) && fg == SP_COLOR_SET && lk == (SP_COLOR_SET | 0x0000CC));
            {   /* "visibile": descendant rule may colour but never hide */
                int vis = 0;
                for (i = 0; i < n; i++) if (t[i].type == TOK_TEXT && t[i].len >= 8 && !memcmp(pool + t[i].off, "visibile", 8)) vis = 1;
                CHECK(vis);
            }
        }
    }
    {   /* dedup rollback keeps style pushes/pops balanced; truncated tables are closed */
        static char big[200000];
        size_t o = 0; int k;
        uint32_t n, i; const sp_token *t; int depth = 0, bad = 0, tb = 0;
        o += (size_t)sprintf(big + o, "<style>.c{color:blue}</style>");
        for (k = 0; k < 6; k++)
            o += (size_t)sprintf(big + o, "<div><p><span class=c>Questo blocco ripetuto contiene abbastanza testo per la deduplica</span></p></div>");
        o += (size_t)sprintf(big + o, "<table><tr><td><span class=c>aperta");
        parse_chunked(p, big, 7, NULL);
        t = sp_tokens(p, &n);
        for (i = 0; i < n; i++) {
            if (t[i].type == TOK_STYLE) { if (t[i].aux != depth) bad++; depth = t[i].aux + 1; }
            else if (t[i].type == TOK_STYLE_END) { if (t[i].aux >= depth) bad++; depth = t[i].aux; }
            else if (t[i].type == TOK_TABLE) tb++;
            else if (t[i].type == TOK_TABLE_END) tb--;
        }
        CHECK(sp_get_stats(p)->blocks_dedup >= 4 && bad == 0 && depth == 0 && tb == 0);
    }

    sp_destroy(p);
    printf("\n%s (%d failures)\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
