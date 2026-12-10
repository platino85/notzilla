/*
 * stream_parser.c - Win98 SafeBrowser
 *
 * Byte-at-a-time HTML state machine. Design rules:
 *   - all memory is allocated once in sp_create(); nothing grows per page;
 *   - nothing from the network is ever executed or interpreted beyond
 *     tag names, a whitelist of attributes and character entities;
 *   - text is converted to Windows-1252 (the ANSI code page of an Italian
 *     or Western Win98) so GDI *A functions can draw it directly;
 *   - every finished "block" is hashed with FNV-1a: repeated blocks on the
 *     page and header/nav/footer blocks already seen on the previous page of
 *     the same site are rolled back and replaced by one TOK_COLLAPSED.
 */
#include "stream_parser.h"
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Hashing                                                             */
/* ------------------------------------------------------------------ */
uint32_t fnv1a32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = FNV32_OFFSET;
    while (len--) h = fnv1a32_step(h, *p++);
    return h;
}

uint32_t fnv1a32_str(const char *s)
{
    uint32_t h = FNV32_OFFSET;
    while (*s) h = fnv1a32_step(h, (uint8_t)*s++);
    return h;
}

uint64_t fnv1a64(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ull;
    while (len--) { h ^= *p++; h *= 1099511628211ull; }
    return h;
}

/* open addressing set of non-zero 32-bit hashes; returns 1 if inserted,
 * 0 if already present, -1 if the set is (75%) full */
static int hs_insert(uint32_t *slots, uint32_t *count, uint32_t h)
{
    uint32_t i, mask = SP_HASHSET_SIZE - 1;
    if (h == 0) h = 1;
    for (i = h & mask;; i = (i + 1) & mask) {
        if (slots[i] == h) return 0;
        if (slots[i] == 0) {
            if (*count >= (SP_HASHSET_SIZE / 4) * 3) return -1;
            slots[i] = h; (*count)++;
            return 1;
        }
    }
}

static int hs_has(const uint32_t *slots, uint32_t h)
{
    uint32_t i, mask = SP_HASHSET_SIZE - 1;
    if (h == 0) h = 1;
    for (i = h & mask;; i = (i + 1) & mask) {
        if (slots[i] == h) return 1;
        if (slots[i] == 0) return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Unicode -> CP1252                                                   */
/* ------------------------------------------------------------------ */
static const uint16_t cp1252_hi[32] = {   /* 0x80..0x9F */
    0x20AC,0,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0,0x017D,0,
    0,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0,0x017E,0x0178 };

unsigned char sp_cp_to_cp1252(uint32_t cp)
{
    int i;
    if (cp < 0x80) return (unsigned char)cp;
    if (cp >= 0xA0 && cp <= 0xFF) return (unsigned char)cp;
    for (i = 0; i < 32; i++)
        if (cp1252_hi[i] == cp) return (unsigned char)(0x80 + i);
    switch (cp) {                         /* friendly fallbacks */
    case 0x2010: case 0x2011: case 0x2012: case 0x2212: return '-';
    case 0x2032: return '\''; case 0x2033: return '"';
    case 0x00A0: case 0x2002: case 0x2003: case 0x2009: case 0x200A: case 0x202F: return ' ';
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: return 0;   /* drop */
    }
    return '?';
}

/* ------------------------------------------------------------------ */
/* Parser state                                                        */
/* ------------------------------------------------------------------ */
enum {
    S_TEXT, S_ENTITY, S_TAG_OPEN, S_TAG_NAME, S_ATTR_WAIT, S_ATTR_NAME,
    S_ATTR_AFTER_NAME, S_ATTR_EQ, S_VAL_Q, S_VAL_UQ, S_BANG, S_BANG_DASH,
    S_COMMENT, S_DECL, S_RAW, S_RAW_ENDTAG, S_DONE
};

typedef struct { char name[16]; uint32_t voff, vlen; } sp_attr;

/* computed presentation of one element (only what NotZilla draws) */
typedef struct {
    uint8_t  set, clr;           /* SPS_* bits switched on / off            */
    uint8_t  align, hidden;      /* align 0 inherit, 1 left, 2 center, 3 right */
    uint32_t fg, bg;             /* SP_COLOR_SET | rgb, 0 = inherit         */
    uint32_t fam;                /* SPS2_* bits                              */
} sp_style;
typedef struct { uint32_t h; sp_style s; } css_rule;

#define STYLE_STACK 32
#define TABLE_STACK 8

#define ATTRSTORE 6144u

struct sp_parser {
    sp_token *tok;  uint32_t ntok;
    char     *pool; uint32_t npool;
    sp_link  *links; uint32_t nlinks;
    uint32_t  page_links[SP_HASHSET_SIZE];  uint32_t n_page_links;
    uint32_t  page_blocks[SP_HASHSET_SIZE]; uint32_t n_page_blocks;
    sp_boilerplate *bp;
    uint32_t  bp_next[SP_HASHSET_SIZE];     uint32_t n_bp_next;

    int state, utf8;
    uint32_t u8_cp; int u8_need;

    char text[SP_MAX_TEXT_RUN]; uint32_t ntext;
    int at_line_start;

    char tagname[16]; int ntag, closing, selfclose, tag_overflow;
    char attrname[16]; int nattrname;
    char attrval[SP_MAX_ATTR_VALUE]; uint32_t nattrval; char quote;
    sp_attr attrs[SP_MAX_ATTRS]; int nattrs;
    char attrstore[ATTRSTORE]; uint32_t nattrstore;

    char ent[12]; int nent; int ret_state;

    char rawname[16]; int rawlen, rawmatch, raw_to_sink;
    char skipname[16]; int skipdepth;
    int dashes;

    int pre, in_title, in_link, list_depth, boiler_depth, in_form;
    char title[256]; int ntitle, title_space;

    uint32_t blk_tok, blk_pool, blk_link;

    sp_raw_sink sink; void *sink_user;
    int opt_dedup, opt_trackers;
    sp_stats st;

    /* presentation ("Moderno" engine) */
    struct { char name[12]; uint16_t same; } sstack[STYLE_STACK]; int nss;
    struct { int nss, tbl_nss, row_nss, in_row; uint8_t tr_align, tr_valign; } tstack[TABLE_STACK];
    int tdepth, tflat;
    char     *css_src; uint32_t ncss_src; int capture_css;
    css_rule *css; uint32_t ncss;
    uint32_t  page_bg, page_fg, page_link;
    int       last_sp, ending;

    /* forms: <select> options and <button> labels are captured, not shown */
    int       in_select, in_option, in_button, opt_selected, nopts, btn_kind, btn_flags;
    char      cap[96]; int ncap;
    char      optval[128];
    char      selname[64];
    char      sel[2048]; uint32_t nsel;
    char      btn_name[64], btn_val[128];
};

/* ------------------------------------------------------------------ */
/* Allocation                                                          */
/* ------------------------------------------------------------------ */
sp_parser *sp_create(void)
{
    sp_parser *p = (sp_parser *)calloc(1, sizeof(sp_parser));
    if (!p) return NULL;
    p->tok   = (sp_token *)malloc(SP_MAX_TOKENS * sizeof(sp_token));
    p->pool  = (char *)malloc(SP_MAX_TEXTPOOL);
    p->links = (sp_link *)malloc(SP_MAX_LINKS * sizeof(sp_link));
    p->css_src = (char *)malloc(SP_MAX_CSS_SOURCE);
    p->css = (css_rule *)malloc(SP_CSS_SLOTS * sizeof(css_rule));
    if (!p->tok || !p->pool || !p->links || !p->css_src || !p->css) { sp_destroy(p); return NULL; }
    p->opt_dedup = 1; p->opt_trackers = 1;
    sp_begin(p, NULL, 0, 1);
    return p;
}

void sp_destroy(sp_parser *p)
{
    if (!p) return;
    free(p->tok); free(p->pool); free(p->links); free(p->css_src); free(p->css); free(p);
}

size_t sp_memory_reserved(void)
{
    return sizeof(sp_parser) + SP_MAX_TOKENS * sizeof(sp_token) +
           SP_MAX_TEXTPOOL + SP_MAX_LINKS * sizeof(sp_link) +
           SP_MAX_CSS_SOURCE + SP_CSS_SLOTS * sizeof(css_rule);
}

size_t sp_memory_used(const sp_parser *p)
{
    return sizeof(sp_parser) + p->ntok * sizeof(sp_token) + p->npool +
           p->nlinks * sizeof(sp_link);
}

void sp_set_options(sp_parser *p, int dedup, int block_trackers)
{
    p->opt_dedup = dedup; p->opt_trackers = block_trackers;
}

void sp_set_raw_sink(sp_parser *p, sp_raw_sink fn, void *user)
{
    p->sink = fn; p->sink_user = user;
}

void sp_begin(sp_parser *p, sp_boilerplate *bp, uint32_t host_hash, int utf8)
{
    sp_raw_sink sink = p->sink; void *su = p->sink_user;
    int od = p->opt_dedup, ot = p->opt_trackers;
    sp_token *t = p->tok; char *pool = p->pool; sp_link *l = p->links;
    char *cs = p->css_src; css_rule *cr = p->css;
    memset(p, 0, sizeof(*p));
    p->tok = t; p->pool = pool; p->links = l;
    p->css_src = cs; p->css = cr;
    memset(p->css, 0, SP_CSS_SLOTS * sizeof(css_rule));
    p->sink = sink; p->sink_user = su;
    p->opt_dedup = od; p->opt_trackers = ot;
    p->utf8 = utf8;
    p->at_line_start = 1;
    p->state = S_TEXT;
    p->bp = bp;
    if (bp && bp->host_hash != host_hash) {
        memset(bp->slots, 0, sizeof(bp->slots));
        bp->count = 0; bp->host_hash = host_hash;
    }
    p->pool[0] = 0; p->npool = 1;    /* offset 0 = empty string */
}

/* ------------------------------------------------------------------ */
/* Output helpers                                                      */
/* ------------------------------------------------------------------ */
static void hit_limit(sp_parser *p) { p->st.truncated = 1; p->state = S_DONE; }

static int pool_add(sp_parser *p, const char *s, uint32_t len, uint32_t *off)
{
    if (p->npool + len + 1 > SP_MAX_TEXTPOOL) { hit_limit(p); return 0; }
    *off = p->npool;
    memcpy(p->pool + p->npool, s, len);
    p->pool[p->npool + len] = 0;
    p->npool += len + 1;
    return 1;
}

static sp_token *emit(sp_parser *p, int type, int aux)
{
    sp_token *t;
    if (p->state == S_DONE && !p->ending) return NULL;
    if (p->ntok >= (p->ending ? SP_MAX_TOKENS : SP_MAX_TOKENS - 64u)) { hit_limit(p); return NULL; }
    if (type == TOK_IMG || type == TOK_INPUT) p->last_sp = 0;
    t = &p->tok[p->ntok++];
    t->type = (uint8_t)type; t->flags = 0; t->aux = (uint16_t)aux;
    t->off = 0; t->len = 0;
    return t;
}

static int is_line_start_tok(int type)
{
    return type == TOK_PARA || type == TOK_HEADING || type == TOK_BLOCK_END ||
           type == TOK_BR || type == TOK_LIST_ITEM || type == TOK_HR ||
           type == TOK_COLLAPSED || type == TOK_FORM || type == TOK_FORM_END ||
           type == TOK_LIST_END || type == TOK_TABLE || type == TOK_TR || type == TOK_TD ||
           type == TOK_TABLE_END;
}

static void flush_text(sp_parser *p)
{
    uint32_t off; sp_token *t;
    uint32_t n = p->ntext;
    p->ntext = 0;
    if (n == 0) return;
    if (n == 1 && p->text[0] == ' ' && p->at_line_start) return;
    if (!pool_add(p, p->text, n, &off)) return;
    t = emit(p, TOK_TEXT, 0);
    if (!t) return;
    t->off = off; t->len = n;
    p->st.text_bytes += n;
    p->at_line_start = 0;
    p->last_sp = p->text[n - 1] == ' ';
}

static sp_token *emit_struct(sp_parser *p, int type, int aux)
{
    sp_token *t;
    flush_text(p);
    t = emit(p, type, aux);
    if (t && is_line_start_tok(type)) p->at_line_start = 1;
    return t;
}

/* add href/src to link table; returns link id (1-based) or 0 */
static int add_link(sp_parser *p, const char *href, uint32_t len, int count_stats)
{
    uint32_t off, h;
    if (p->nlinks >= SP_MAX_LINKS) return 0;
    if (!pool_add(p, href, len, &off)) return 0;
    h = fnv1a32(href, len);
    p->links[p->nlinks].off = off;
    p->links[p->nlinks].hash = h;
    p->nlinks++;
    if (count_stats) {
        p->st.links++;
        if (hs_insert(p->page_links, &p->n_page_links, h) == 0) p->st.links_dup++;
    }
    return (int)p->nlinks;
}

/* ------------------------------------------------------------------ */
/* Block hashing / dedup                                               */
/* ------------------------------------------------------------------ */
static void block_boundary(sp_parser *p)
{
    uint32_t i, h = FNV32_OFFSET, content = 0;
    int dup = 0;
    flush_text(p);
    if (p->in_link || p->state == S_DONE) return;  /* a link stays in one block */
    for (i = p->blk_tok; i < p->ntok; i++) {
        const sp_token *t = &p->tok[i];
        const uint8_t *s = NULL; uint32_t n = 0, k;
        h = fnv1a32_step(h, t->type);
        if (t->type == TOK_TEXT || t->type == TOK_IMG) { s = (const uint8_t *)p->pool + t->off; n = t->len; }
        else if (t->type == TOK_LINK_START && t->aux) {
            s = (const uint8_t *)p->pool + p->links[t->aux - 1].off;
            n = (uint32_t)strlen((const char *)s);
        }
        for (k = 0; k < n; k++) if (s[k] != ' ') h = fnv1a32_step(h, s[k]);
        content += n;
    }
    if (content >= 8) {
        if (p->boiler_depth > 0)
            hs_insert(p->bp_next, &p->n_bp_next, h);
        if (!p->opt_dedup)
            ;                                          /* Dieta Web off */
        else if (p->bp && p->bp->count && hs_has(p->bp->slots, h))
            dup = 1;                                   /* seen on previous page */
        else if (hs_insert(p->page_blocks, &p->n_page_blocks, h) == 0 && content >= 40)
            dup = 1;                                   /* repeated on this page */
    }
    if (dup)                                           /* never roll back table structure */
        for (i = p->blk_tok; i < p->ntok; i++)
            if (p->tok[i].type >= TOK_TABLE && p->tok[i].type <= TOK_TABLE_END) { dup = 0; break; }
    if (dup) {
        /* the block goes, its style push/pop tokens stay (keeps the stack balanced) */
        sp_token keep[48];
        uint32_t nk = 0, j;
        for (i = p->blk_tok; i < p->ntok; i++)
            if (p->tok[i].type == TOK_STYLE || p->tok[i].type == TOK_STYLE_END) {
                if (nk == 48) { nk = 999; break; }
                keep[nk++] = p->tok[i];
            }
        if (nk <= 48) {
            p->ntok = p->blk_tok; p->npool = p->blk_pool; p->nlinks = p->blk_link;
            p->st.blocks_dedup++;
            j = p->ntok;
            while (j > 0 && (p->tok[j - 1].type == TOK_STYLE || p->tok[j - 1].type == TOK_STYLE_END)) j--;
            if (j > 0 && p->tok[j - 1].type == TOK_COLLAPSED)
                p->tok[j - 1].aux++;
            else
                emit(p, TOK_COLLAPSED, 1);
            for (j = 0; j < nk; j++) {
                sp_token *k = emit(p, keep[j].type, keep[j].aux);
                if (k) *k = keep[j];
            }
            p->at_line_start = 1;
        }
    }
    p->blk_tok = p->ntok; p->blk_pool = p->npool; p->blk_link = p->nlinks;
}

/* ------------------------------------------------------------------ */
/* Text input                                                          */
/* ------------------------------------------------------------------ */
static void text_cp(sp_parser *p, uint32_t cp)
{
    unsigned char c;
    int space = (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == 0xA0);

    if (p->skipdepth) return;
    if (p->in_option || p->in_button) {                 /* option / button label */
        if (space) { if (p->ncap && p->cap[p->ncap - 1] != ' ') p->cap[p->ncap++] = ' '; }
        else if ((c = sp_cp_to_cp1252(cp)) >= 32 && p->ncap < (int)sizeof(p->cap) - 2) p->cap[p->ncap++] = (char)c;
        if (p->ncap >= (int)sizeof(p->cap) - 1) p->ncap = (int)sizeof(p->cap) - 2;
        return;
    }
    if (p->in_select) return;                           /* stray text inside <select> */
    if (p->in_title) {
        if (space) { p->title_space = 1; return; }
        c = sp_cp_to_cp1252(cp);
        if (!c || p->ntitle >= (int)sizeof(p->title) - 2) return;
        if (p->title_space && p->ntitle) p->title[p->ntitle++] = ' ';
        p->title_space = 0;
        p->title[p->ntitle++] = (char)c;
        return;
    }
    if (space && !p->pre) {
        if (p->ntext == 0 ? (p->at_line_start || p->last_sp) : p->text[p->ntext - 1] == ' ') return;
        c = ' ';
    } else if (cp == '\r') {
        return;
    } else {
        c = sp_cp_to_cp1252(cp);
        if (!c) return;
    }
    if (c < 32 && c != '\n' && c != '\t') c = ' ';
    p->text[p->ntext++] = (char)c;
    if (p->ntext >= SP_MAX_TEXT_RUN) flush_text(p);
}

/* raw byte of visible text (handles UTF-8 decoding) */
static void text_byte(sp_parser *p, unsigned char b)
{
    if (!p->utf8 || b < 0x80) {
        p->u8_need = 0;
        text_cp(p, b);
        return;
    }
    if (b >= 0xC0) {                         /* lead byte */
        if (b >= 0xF0)      { p->u8_cp = b & 0x07; p->u8_need = 3; }
        else if (b >= 0xE0) { p->u8_cp = b & 0x0F; p->u8_need = 2; }
        else                { p->u8_cp = b & 0x1F; p->u8_need = 1; }
        return;
    }
    if (p->u8_need == 0) { text_cp(p, '?'); return; }   /* stray continuation */
    p->u8_cp = (p->u8_cp << 6) | (b & 0x3F);
    if (--p->u8_need == 0) text_cp(p, p->u8_cp);
}

/* ------------------------------------------------------------------ */
/* Entities                                                            */
/* ------------------------------------------------------------------ */
static const struct { const char *n; uint16_t cp; } entities[] = {
    {"amp",'&'},{"lt",'<'},{"gt",'>'},{"quot",'"'},{"apos",'\''},{"nbsp",0xA0},
    {"copy",0xA9},{"reg",0xAE},{"trade",0x2122},{"hellip",0x2026},{"mdash",0x2014},
    {"ndash",0x2013},{"laquo",0xAB},{"raquo",0xBB},{"lsquo",0x2018},{"rsquo",0x2019},
    {"ldquo",0x201C},{"rdquo",0x201D},{"bull",0x2022},{"middot",0xB7},{"euro",0x20AC},
    {"deg",0xB0},{"times",0xD7},{"agrave",0xE0},{"aacute",0xE1},{"egrave",0xE8},
    {"eacute",0xE9},{"igrave",0xEC},{"iacute",0xED},{"ograve",0xF2},{"oacute",0xF3},
    {"ugrave",0xF9},{"uacute",0xFA},{"Agrave",0xC0},{"Egrave",0xC8},{"Eacute",0xC9},
    {"Igrave",0xCC},{"Ograve",0xD2},{"Ugrave",0xD9},{"ccedil",0xE7},{"ntilde",0xF1},
    {"uuml",0xFC},{"ouml",0xF6},{"auml",0xE4},{"szlig",0xDF},{"iexcl",0xA1},
    {"iquest",0xBF},{"sect",0xA7},{"para",0xB6},{"pound",0xA3},{"yen",0xA5},{"cent",0xA2},
    {NULL,0}
};

/* returns code point or 0 if unknown */
static uint32_t entity_decode(const char *e, int n)
{
    int i; uint32_t v = 0;
    if (n >= 2 && e[0] == '#') {
        if (e[1] == 'x' || e[1] == 'X') {
            for (i = 2; i < n; i++) {
                char c = e[i]; v <<= 4;
                if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
                else return 0;
                if (v > 0x10FFFF) return 0;
            }
        } else {
            for (i = 1; i < n; i++) {
                if (e[i] < '0' || e[i] > '9') return 0;
                v = v * 10 + (uint32_t)(e[i] - '0');
                if (v > 0x10FFFF) return 0;
            }
        }
        if (v == 0 || (v >= 0xD800 && v <= 0xDFFF)) return 0xFFFD;
        if (v >= 0x80 && v <= 0x9F) v = cp1252_hi[v - 0x80] ? cp1252_hi[v - 0x80] : '?';
        return v;
    }
    for (i = 0; entities[i].n; i++)
        if ((int)strlen(entities[i].n) == n && memcmp(entities[i].n, e, (size_t)n) == 0)
            return entities[i].cp;
    return 0;
}

static int put_utf8(char *o, uint32_t cp)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) { o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        o[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

/* decode entities in an attribute value in place (output never longer:
 * the shortest entity "&#9;" is 4 bytes, the longest UTF-8 seq is 4) */
static uint32_t attr_decode_entities(char *s, uint32_t n)
{
    uint32_t i = 0, o = 0;
    while (i < n) {
        if (s[i] == '&') {
            uint32_t j = i + 1;
            while (j < n && j - i < 11 && s[j] != ';' && s[j] != '&') j++;
            if (j < n && s[j] == ';') {
                uint32_t cp = entity_decode(s + i + 1, (int)(j - i - 1));
                if (cp) {   /* output is never longer than the entity text */
                    o += (uint32_t)put_utf8(s + o, cp);
                    i = j + 1;
                    continue;
                }
            }
        }
        s[o++] = s[i++];
    }
    return o;
}

/* convert a UTF-8 (or CP1252) attribute value to CP1252 in place */
static uint32_t to_cp1252_inplace(sp_parser *p, char *s, uint32_t n)
{
    uint32_t i = 0, o = 0, cp; int need = 0;
    if (!p->utf8) return n;
    for (i = 0; i < n; i++) {
        unsigned char b = (unsigned char)s[i];
        if (b < 0x80) { need = 0; s[o++] = (char)b; continue; }
        if (b >= 0xC0) { need = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1;
                         cp = b & (b >= 0xF0 ? 0x07 : b >= 0xE0 ? 0x0F : 0x1F); continue; }
        if (!need) { s[o++] = '?'; continue; }
        cp = (cp << 6) | (b & 0x3F);
        if (--need == 0) { unsigned char c = sp_cp_to_cp1252(cp); if (c) s[o++] = (char)c; }
    }
    return o;
}

/* ------------------------------------------------------------------ */
/* Attributes                                                          */
/* ------------------------------------------------------------------ */
static const char *const keep_attrs[] = {
    "href","src","alt","type","name","value","action","method","width","height",
    "id","role","hidden","aria-hidden","style","charset","content","ng-version",
    "data-reactroot","placeholder","class","bgcolor","color","align","valign","border",
    "colspan","face","size","data-src","srcset","cellpadding","cellspacing","text","link",
    "selected","checked","disabled","media", NULL
};

static void attr_store(sp_parser *p)
{
    int i;
    p->attrname[p->nattrname] = 0;
    if (p->nattrname == 0 || p->nattrs >= (int)SP_MAX_ATTRS) goto out;
    for (i = 0; keep_attrs[i]; i++) if (!strcmp(keep_attrs[i], p->attrname)) break;
    if (!keep_attrs[i]) goto out;
    for (i = 0; i < p->nattrs; i++) if (!strcmp(p->attrs[i].name, p->attrname)) goto out;
    if (p->nattrstore + p->nattrval + 1 > ATTRSTORE) goto out;
    {
        sp_attr *a = &p->attrs[p->nattrs++];
        char *dst = p->attrstore + p->nattrstore;
        uint32_t n;
        strcpy(a->name, p->attrname);
        memcpy(dst, p->attrval, p->nattrval);
        n = attr_decode_entities(dst, p->nattrval);
        dst[n] = 0;
        a->voff = p->nattrstore; a->vlen = n;
        p->nattrstore += n + 1;
    }
out:
    p->nattrname = 0; p->nattrval = 0;
}

static const char *attr_get(sp_parser *p, const char *name, uint32_t *len)
{
    int i;
    for (i = 0; i < p->nattrs; i++)
        if (!strcmp(p->attrs[i].name, name)) {
            if (len) *len = p->attrs[i].vlen;
            return p->attrstore + p->attrs[i].voff;
        }
    if (len) *len = 0;
    return NULL;
}

static int ci_contains(const char *hay, const char *needle)
{
    size_t i, j, n = strlen(needle);
    if (!hay) return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; j < n; j++) {
            char c = hay[i + j];
            if (c >= 'A' && c <= 'Z') c += 32;
            if (c != needle[j]) break;
        }
        if (j == n) return 1;
    }
    return 0;
}

static const char *const tracker_hosts[] = {
    "doubleclick.net","google-analytics.com","googletagmanager.com","googlesyndication.com",
    "facebook.com/tr","facebook.net","scorecardresearch.com","quantserve.com","adservice.",
    "criteo.","taboola.com","outbrain.com","hotjar.com","amazon-adsystem.com","adnxs.com",
    "/pixel.","/beacon", "mc.yandex.", NULL
};

static int is_tracker_list(const char *url)
{
    int i;
    if (!url) return 0;
    for (i = 0; tracker_hosts[i]; i++) if (ci_contains(url, tracker_hosts[i])) return 1;
    return 0;
}

#define is_tracker(u) (p->opt_trackers && is_tracker_list(u))

/* ------------------------------------------------------------------ */
/* Tag handling                                                        */
/* ------------------------------------------------------------------ */
static int lower_c(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int tag_in(const char *t, const char *const *list)
{
    for (; *list; list++) if (!strcmp(t, *list)) return 1;
    return 0;
}

static const char *const raw_tags[]  = { "script","style","textarea","xmp","plaintext", NULL };
static const char *const skip_tags[] = { "svg","iframe","object","canvas","video","audio","template",
                                         "math","noembed","frameset","map","dialog","head_junk", NULL };
static const char *const void_tags[] = { "area","base","br","col","embed","hr","img","input","link",
                                         "meta","param","source","track","wbr", NULL };
static const char *const para_tags[] = { "p","blockquote","dd","dt","figcaption","address","summary",
                                         "caption", NULL };
static const char *const div_tags[]  = { "div","section","article","main","table","tr","td","th",
                                         "tbody","thead","tfoot","dl","fieldset","details","figure",
                                         "center","label", NULL };
static const char *const boiler_tags[] = { "nav","header","footer","aside", NULL };

static void begin_skip(sp_parser *p, const char *name)
{
    flush_text(p);
    strcpy(p->skipname, name);
    p->skipdepth = 1;
}

static void begin_raw(sp_parser *p, const char *name, int to_sink)
{
    flush_text(p);
    strcpy(p->rawname, name);
    p->rawlen = (int)strlen(name);
    p->rawmatch = 0;
    p->raw_to_sink = to_sink;
    p->state = S_RAW;
    if (to_sink && p->sink) p->sink(p->sink_user, NULL, 0);     /* "new script" marker */
}

static int input_kind(const char *t)
{
    if (!t || !*t || ci_contains(t, "text") || ci_contains(t, "email") || ci_contains(t, "url") ||
        ci_contains(t, "tel") || ci_contains(t, "number")) return SPI_TEXT;
    if (ci_contains(t, "password")) return SPI_PASSWORD;
    if (ci_contains(t, "submit") || ci_contains(t, "image")) return SPI_SUBMIT;
    if (ci_contains(t, "hidden")) return SPI_HIDDEN;
    if (ci_contains(t, "checkbox")) return SPI_CHECKBOX;
    if (ci_contains(t, "radio")) return SPI_RADIO;
    if (ci_contains(t, "search")) return SPI_SEARCH;
    if (ci_contains(t, "button") || ci_contains(t, "reset") || ci_contains(t, "file")) return SPI_BUTTON;
    return SPI_OTHER;
}

/* value_cp1252: value already converted (select option lists) */
static void emit_input(sp_parser *p, int kind, const char *name, const char *value,
                       const char *label, int flags, int value_cp1252)
{
    static char buf[2600];
    uint32_t nn, nv, nl, off, maxv = kind == SPI_SELECT ? 2048u : 300u;
    sp_token *t;
    nn = name ? (uint32_t)strlen(name) : 0; if (nn > 200) nn = 200;
    nv = value ? (uint32_t)strlen(value) : 0; if (nv > maxv) nv = maxv;
    nl = label ? (uint32_t)strlen(label) : 0; if (nl > 90) nl = 90;
    if (name) memcpy(buf, name, nn);
    buf[nn] = 0;
    nn = to_cp1252_inplace(p, buf, nn);
    buf[nn] = 0;
    if (value) memcpy(buf + nn + 1, value, nv);
    if (!value_cp1252) nv = to_cp1252_inplace(p, buf + nn + 1, nv);
    buf[nn + 1 + nv] = 0;
    if (label) memcpy(buf + nn + nv + 2, label, nl);       /* labels are captured as CP1252 */
    if (!pool_add(p, buf, nn + nv + 2 + nl, &off)) return;
    t = emit_struct(p, TOK_INPUT, kind);
    if (t) { t->off = off; t->len = nn + nv + 2 + nl; t->flags = (uint8_t)flags; }
}

/* ---- <select>/<option> and <button> ---- */
static void str_copy(char *d, size_t cap, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > cap - 1) n = cap - 1;
    if (n) memcpy(d, s, n);
    d[n] = 0;
}

static void option_finish(sp_parser *p)
{
    char lab[100]; int n = p->ncap, s0;
    uint32_t nv, room;
    if (!p->in_option) return;
    p->in_option = 0;
    while (n && p->cap[n - 1] == ' ') n--;
    s0 = (n && p->cap[0] == ' ') ? 1 : 0;
    memcpy(lab, p->cap + s0, (size_t)(n - s0)); lab[n - s0] = 0;
    p->ncap = 0;
    if (p->nopts >= 100) return;
    if (p->opt_selected & 2) str_copy(p->optval, sizeof p->optval, lab);   /* no value= */
    if (!p->optval[0] && !lab[0]) return;
    nv = (uint32_t)strlen(p->optval);
    room = sizeof(p->sel) - 1 - p->nsel;
    if (nv + strlen(lab) + 4 > room) return;
    if (p->nopts) p->sel[p->nsel++] = '\n';
    p->sel[p->nsel++] = (p->opt_selected & 1) ? '1' : '0';
    memcpy(p->sel + p->nsel, p->optval, nv); p->nsel += nv;
    p->sel[p->nsel++] = '\t';
    memcpy(p->sel + p->nsel, lab, strlen(lab)); p->nsel += (uint32_t)strlen(lab);
    p->sel[p->nsel] = 0;
    p->nopts++;
}

static void option_start(sp_parser *p)
{
    uint32_t n;
    const char *v = attr_get(p, "value", &n);
    option_finish(p);
    p->in_option = 1; p->ncap = 0;
    p->opt_selected = attr_get(p, "selected", NULL) != NULL;
    p->optval[0] = 0;
    if (v) {
        if (n > sizeof(p->optval) - 1) n = sizeof(p->optval) - 1;
        memcpy(p->optval, v, n);
        n = to_cp1252_inplace(p, p->optval, n);
        p->optval[n] = 0;
        { uint32_t i; for (i = 0; i < n; i++) if (p->optval[i] == '\n' || p->optval[i] == '\t') p->optval[i] = ' '; }
    } else {
        p->optval[0] = 0;              /* value = label, filled at the end */
    }
    if (!v) p->opt_selected |= 2;      /* bit 1: no value attribute */
}

static void select_finish(sp_parser *p)
{
    option_finish(p);
    p->in_select = 0;
    emit_input(p, SPI_SELECT, p->selname, p->sel, "", p->btn_flags, 1);
}

static void button_finish(sp_parser *p)
{
    char lab[100]; int n = p->ncap, s0;
    p->in_button = 0;
    while (n && p->cap[n - 1] == ' ') n--;
    s0 = (n && p->cap[0] == ' ') ? 1 : 0;
    memcpy(lab, p->cap + s0, (size_t)(n - s0)); lab[n - s0] = 0;
    p->ncap = 0;
    emit_input(p, p->btn_kind, p->btn_name, p->btn_val, lab, p->btn_flags, 0);
}


/* ------------------------------------------------------------------ */
/* Presentation: colours, a safe CSS subset, computed element style    */
/* ------------------------------------------------------------------ */
static const struct { const char *n; uint32_t rgb; } named_colors[] = {
    {"black",0x000000},{"white",0xFFFFFF},{"red",0xFF0000},{"green",0x008000},{"blue",0x0000FF},
    {"yellow",0xFFFF00},{"gray",0x808080},{"grey",0x808080},{"silver",0xC0C0C0},{"maroon",0x800000},
    {"navy",0x000080},{"purple",0x800080},{"teal",0x008080},{"olive",0x808000},{"lime",0x00FF00},
    {"aqua",0x00FFFF},{"cyan",0x00FFFF},{"fuchsia",0xFF00FF},{"magenta",0xFF00FF},{"orange",0xFFA500},
    {"darkred",0x8B0000},{"darkblue",0x00008B},{"darkgreen",0x006400},{"darkgray",0xA9A9A9},
    {"darkgrey",0xA9A9A9},{"lightgray",0xD3D3D3},{"lightgrey",0xD3D3D3},{"whitesmoke",0xF5F5F5},
    {"gainsboro",0xDCDCDC},{"brown",0xA52A2A},{"crimson",0xDC143C},{"gold",0xFFD700},{"pink",0xFFC0CB},
    {"beige",0xF5F5DC},{"ivory",0xFFFFF0},{"lightyellow",0xFFFFE0},{"lightblue",0xADD8E6},
    {"skyblue",0x87CEEB},{"steelblue",0x4682B4},{"royalblue",0x4169E1},{"dimgray",0x696969},
    {"dimgrey",0x696969},{"slategray",0x708090},{"darkorange",0xFF8C00},{"indigo",0x4B0082},
    {"lavender",0xE6E6FA},{"linen",0xFAF0E6},{"snow",0xFFFAFA},{"mintcream",0xF5FFFA},
    {"aliceblue",0xF0F8FF},{"honeydew",0xF0FFF0},{"seashell",0xFFF5EE},{"tomato",0xFF6347},
    {"coral",0xFF7F50},{"firebrick",0xB22222},{"forestgreen",0x228B22},{"seagreen",0x2E8B57},
    {"midnightblue",0x191970},{"darkslategray",0x2F4F4F},{"darkslategrey",0x2F4F4F},
    {NULL,0}
};

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

static int ci_eqn(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; i++) if (!b[i] || lower_c(a[i]) != b[i]) return 0;
    return b[n] == 0;
}

/* "#rgb", "#rrggbb", "rgb(r,g,b)", "rgba(...)", names; bare "rrggbb" only
 * for HTML attributes. Returns SP_COLOR_SET|rgb, or 0 (unknown/transparent) */
static uint32_t parse_color(const char *s, size_t n, int attr)
{
    size_t i;
    while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (n && *s == '#') { s++; n--; }
    else if (n >= 4 && (ci_eqn(s, 4, "rgb(") || (n >= 5 && ci_eqn(s, 5, "rgba(")))) {
        int v[4] = { 0, 0, 0, 255 }, k = 0, pct;
        i = s[3] == '(' ? 4 : 5;
        while (i < n && k < 4) {
            int val = 0, dig = 0;
            while (i < n && (s[i] == ' ' || s[i] == ',' || s[i] == '/')) i++;
            while (i < n && s[i] >= '0' && s[i] <= '9') { val = val * 10 + (s[i] - '0'); i++; dig = 1; if (val > 100000) val = 100000; }
            if (k == 3 && i < n && s[i] == '.') {        /* alpha 0.x */
                i++; val = (i < n && s[i] >= '0' && s[i] <= '9') ? (s[i] - '0') * 25 : 0; dig = 1;
            }
            while (i < n && s[i] >= '0' && s[i] <= '9') i++;
            if (i < n && s[i] == '.') { i++; while (i < n && s[i] >= '0' && s[i] <= '9') i++; }
            pct = i < n && s[i] == '%';
            if (pct) { i++; val = val * 255 / 100; }
            if (!dig) break;
            v[k++] = val > 255 ? 255 : val;
        }
        if (k < 3 || v[3] < 128) return 0;             /* mostly transparent: ignore */
        return SP_COLOR_SET | ((uint32_t)v[0] << 16) | ((uint32_t)v[1] << 8) | (uint32_t)v[2];
    } else {
        int j;
        for (j = 0; named_colors[j].n; j++)
            if (ci_eqn(s, n, named_colors[j].n)) return SP_COLOR_SET | named_colors[j].rgb;
        if (!attr) return 0;
    }
    for (i = 0; i < n; i++) if (hexv((unsigned char)s[i]) < 0) return 0;
    if (n == 3 || n == 4)
        return SP_COLOR_SET | (uint32_t)(hexv(s[0]) * 17) << 16 | (uint32_t)(hexv(s[1]) * 17) << 8 | (uint32_t)(hexv(s[2]) * 17);
    if (n == 6 || n == 8)
        return SP_COLOR_SET | (uint32_t)(hexv(s[0]) * 16 + hexv(s[1])) << 16 |
               (uint32_t)(hexv(s[2]) * 16 + hexv(s[3])) << 8 | (uint32_t)(hexv(s[4]) * 16 + hexv(s[5]));
    return 0;
}

static int style_has(const sp_style *st)
{
    return st->set || st->clr || st->fg || st->bg || st->align || st->fam || st->hidden;
}

/* later rules override earlier ones */
static void style_merge(sp_style *d, const sp_style *s)
{
    uint8_t fam = SPS_MONO | SPS_SANS;
    if ((s->set & fam) || (s->fam & SPS2_SERIF)) { d->set &= (uint8_t)~fam; d->fam &= ~SPS2_SERIF; }
    if (s->set & (SPS_SMALL | SPS_BIG)) d->set &= (uint8_t)~(SPS_SMALL | SPS_BIG);
    d->set = (uint8_t)((d->set & ~s->clr) | s->set);
    d->clr = (uint8_t)((d->clr & ~s->set) | s->clr);
    if (s->fg) d->fg = s->fg;
    if (s->bg) d->bg = s->bg;
    if (s->align) d->align = s->align;
    d->fam |= s->fam;
    if (s->hidden) d->hidden = s->hidden;
}

static int val_is(const char *v, size_t n, const char *w) { return ci_eqn(v, n, w); }

static int val_has(const char *v, size_t n, const char *w)
{
    size_t k = strlen(w), i, j;
    for (i = 0; i + k <= n; i++) {
        for (j = 0; j < k; j++) if (lower_c(v[i + j]) != w[j]) break;
        if (j == k) return 1;
    }
    return 0;
}

static void apply_family(sp_style *st, const char *v, size_t n)
{
    size_t e = 0;
    while (e < n && v[e] != ',') e++;                  /* first family only */
    if (val_has(v, e, "mono") || val_has(v, e, "courier") || val_has(v, e, "consolas") || val_has(v, e, "menlo"))
        st->set |= SPS_MONO;
    else if (val_has(v, e, "sans") || val_has(v, e, "arial") || val_has(v, e, "helvetica") ||
             val_has(v, e, "verdana") || val_has(v, e, "tahoma") || val_has(v, e, "segoe") ||
             val_has(v, e, "roboto") || val_has(v, e, "system-ui") || val_has(v, e, "-apple-system"))
        st->set |= SPS_SANS;
    else if (val_has(v, e, "serif") || val_has(v, e, "times") || val_has(v, e, "georgia") || val_has(v, e, "garamond"))
        st->fam |= SPS2_SERIF;
}

static void apply_size(sp_style *st, const char *v, size_t n)
{
    double x = 0; int unit = 0; size_t i = 0;     /* unit: 1 px, 2 em/rem, 3 %, 4 pt */
    if (val_has(v, n, "small") || val_has(v, n, "smaller")) { st->set |= SPS_SMALL; return; }
    if (val_has(v, n, "large") || val_has(v, n, "larger")) { st->set |= SPS_BIG; return; }
    while (i < n && v[i] >= '0' && v[i] <= '9') x = x * 10 + (v[i++] - '0');
    if (i < n && v[i] == '.') { double f = 0.1; i++; while (i < n && v[i] >= '0' && v[i] <= '9') { x += (v[i++] - '0') * f; f /= 10; } }
    if (i + 1 < n && lower_c(v[i]) == 'p' && lower_c(v[i + 1]) == 'x') unit = 1;
    else if (i + 1 < n && (lower_c(v[i]) == 'e' || lower_c(v[i]) == 'r')) unit = 2;
    else if (i < n && v[i] == '%') unit = 3;
    else if (i + 1 < n && lower_c(v[i]) == 'p' && lower_c(v[i + 1]) == 't') unit = 4;
    if (unit == 1 || unit == 4) { if (unit == 4) x = x * 4 / 3; if (x && x < 13.5) st->set |= SPS_SMALL; else if (x > 18.5) st->set |= SPS_BIG; }
    else if (unit == 2) { if (x && x < 0.9) st->set |= SPS_SMALL; else if (x > 1.17) st->set |= SPS_BIG; }
    else if (unit == 3) { if (x && x < 90) st->set |= SPS_SMALL; else if (x > 117) st->set |= SPS_BIG; }
}

/* "prop: value; prop: value" -> style (unknown properties ignored) */
static void parse_decls(const char *s, size_t n, sp_style *st)
{
    size_t i = 0;
    while (i < n) {
        size_t p0, p1, v0, v1;
        while (i < n && (s[i] == ' ' || s[i] == ';' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        p0 = i;
        while (i < n && s[i] != ':' && s[i] != ';') i++;
        p1 = i;
        if (i >= n || s[i] != ':') continue;
        i++;
        v0 = i;
        while (i < n && s[i] != ';') {
            if (s[i] == '(') { while (i < n && s[i] != ')') i++; }   /* url(a;b), rgb(...) */
            if (i < n) i++;
        }
        v1 = i;
        while (p1 > p0 && (s[p1 - 1] == ' ' || s[p1 - 1] == '\t')) p1--;
        while (v0 < v1 && (s[v0] == ' ' || s[v0] == '\t' || s[v0] == '\n')) v0++;
        while (v1 > v0 && (s[v1 - 1] == ' ' || s[v1 - 1] == '\t' || s[v1 - 1] == '\n' || s[v1 - 1] == '\r')) v1--;
        if (v1 - v0 >= 10 && ci_eqn(s + v1 - 10, 10, "!important")) { v1 -= 10; while (v1 > v0 && s[v1 - 1] == ' ') v1--; }
        {
            const char *pn = s + p0, *v = s + v0;
            size_t pl = p1 - p0, vl = v1 - v0;
            if (ci_eqn(pn, pl, "display")) { if (val_is(v, vl, "none")) st->hidden = 1; }
            else if (ci_eqn(pn, pl, "visibility")) { if (val_is(v, vl, "hidden") || val_is(v, vl, "collapse")) st->hidden = 1; }
            else if (ci_eqn(pn, pl, "color")) { uint32_t c = parse_color(v, vl, 0); if (c) st->fg = c; }
            else if (ci_eqn(pn, pl, "background-color")) { uint32_t c = parse_color(v, vl, 0); if (c) st->bg = c; }
            else if (ci_eqn(pn, pl, "background")) {             /* first word that is a colour */
                size_t a = 0;
                while (a < vl) {
                    size_t b = a;
                    if (v[a] == '(') { while (b < vl && v[b] != ')') b++; a = b + 1; continue; }
                    while (b < vl && v[b] != ' ' && v[b] != '(') b++;
                    if (b < vl && v[b] == '(') { while (b < vl && v[b] != ')') b++; if (b < vl) b++; }
                    if (b > a) { uint32_t c = parse_color(v + a, b - a, 0); if (c) { st->bg = c; break; } }
                    a = b + 1;
                }
            }
            else if (ci_eqn(pn, pl, "font-weight")) {
                if (val_is(v, vl, "bold") || val_is(v, vl, "bolder") || (vl == 3 && v[0] >= '6' && v[0] <= '9'))
                    { st->set |= SPS_BOLD; st->clr &= (uint8_t)~SPS_BOLD; }
                else if (val_is(v, vl, "normal") || val_is(v, vl, "lighter") || (vl == 3 && v[0] >= '1' && v[0] <= '4'))
                    { st->clr |= SPS_BOLD; st->set &= (uint8_t)~SPS_BOLD; }
            }
            else if (ci_eqn(pn, pl, "font-style")) {
                if (val_has(v, vl, "italic") || val_has(v, vl, "oblique")) { st->set |= SPS_ITALIC; st->clr &= (uint8_t)~SPS_ITALIC; }
                else if (val_is(v, vl, "normal")) { st->clr |= SPS_ITALIC; st->set &= (uint8_t)~SPS_ITALIC; }
            }
            else if (ci_eqn(pn, pl, "text-decoration") || ci_eqn(pn, pl, "text-decoration-line")) {
                if (val_has(v, vl, "underline")) { st->set |= SPS_UNDER; st->clr &= (uint8_t)~SPS_UNDER; }
                if (val_has(v, vl, "line-through")) st->set |= SPS_STRIKE;
                if (val_is(v, vl, "none")) { st->clr |= SPS_UNDER; st->set &= (uint8_t)~(SPS_UNDER | SPS_STRIKE); }
            }
            else if (ci_eqn(pn, pl, "text-align")) {
                if (val_is(v, vl, "center")) st->align = 2;
                else if (val_is(v, vl, "right") || val_is(v, vl, "end")) st->align = 3;
                else if (val_is(v, vl, "left") || val_is(v, vl, "start") || val_is(v, vl, "justify")) st->align = 1;
            }
            else if (ci_eqn(pn, pl, "font-family")) apply_family(st, v, vl);
            else if (ci_eqn(pn, pl, "font-size")) apply_size(st, v, vl);
            else if (ci_eqn(pn, pl, "font")) {
                if (val_has(v, vl, "bold")) st->set |= SPS_BOLD;
                if (val_has(v, vl, "italic")) st->set |= SPS_ITALIC;
                if (val_has(v, vl, "monospace") || val_has(v, vl, "courier")) st->set |= SPS_MONO;
            }
        }
    }
}

/* ---- simple-selector rule table: "tag", ".cls", "tag.cls", "#id" ---- */
static uint32_t sel_hash(const char *tag, size_t tn, char sep, const char *name, size_t nn)
{
    uint32_t h = FNV32_OFFSET;
    size_t i;
    for (i = 0; i < tn; i++) h = fnv1a32_step(h, (uint8_t)lower_c(tag[i]));
    if (sep) {
        h = fnv1a32_step(h, (uint8_t)sep);
        for (i = 0; i < nn; i++) h = fnv1a32_step(h, (uint8_t)name[i]);
    }
    return h ? h : 1;
}

static css_rule *css_slot(sp_parser *p, uint32_t h, int create)
{
    uint32_t i = h & (SP_CSS_SLOTS - 1), k;
    for (k = 0; k < SP_CSS_SLOTS; k++, i = (i + 1) & (SP_CSS_SLOTS - 1)) {
        if (p->css[i].h == h) return &p->css[i];
        if (!p->css[i].h) {
            if (!create || p->ncss >= SP_CSS_SLOTS * 3 / 4) return NULL;
            p->css[i].h = h; memset(&p->css[i].s, 0, sizeof p->css[i].s);
            p->ncss++;
            return &p->css[i];
        }
    }
    return NULL;
}

static int sel_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

/* one selector of a comma list. Accepted: compound = [tag][.cls | #id];
 * descendant selectors keep only their last compound when it has a class
 * or id, and then never hide anything (too loose to trust display:none). */
static void css_add_selector(sp_parser *p, const char *s, size_t n, const sp_style *st)
{
    size_t i, last = 0, t0, t1, n0, n1;
    char sep = 0;
    int descendant = 0;
    sp_style use = *st;
    css_rule *r;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r')) n--;
    while (n && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) { s++; n--; }
    if (!n) return;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (c == ' ' || c == '>' || c == '\t' || c == '\n' || c == '\r') { descendant = 1; last = i + 1; continue; }
        if (!sel_char(c) && c != '.' && c != '#') return;      /* :hover, [attr], *, ~, + ... */
    }
    while (last < n && (s[last] == ' ' || s[last] == '>')) last++;
    t0 = last; t1 = t0;
    while (t1 < n && sel_char((unsigned char)s[t1])) t1++;
    n0 = n1 = t1;
    if (t1 < n) {
        sep = s[t1];
        n0 = t1 + 1; n1 = n0;
        while (n1 < n && sel_char((unsigned char)s[n1])) n1++;
        if (n1 != n || n1 == n0) return;                         /* a.b.c, a#b.c: not supported */
    } else if (t1 != n) return;
    if (descendant) { if (!sep) return; use.hidden = 0; }
    if (sep == '#') { t1 = t0; }                                  /* tag#id: keyed by id only */
    if (t1 > t0 && ci_eqn(s + t0, t1 - t0, "html")) return;      /* never style or hide html */
    if (!sep && t1 > t0 && ci_eqn(s + t0, t1 - t0, "body")) use.hidden = 0;
    r = css_slot(p, sel_hash(s + t0, t1 - t0, sep, s + n0, n1 - n0), 1);
    if (r) style_merge(&r->s, &use);
}

static void css_parse_sheet(sp_parser *p, const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t sel0, sel1, d0, d1;
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '}')) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {                 /* comment */
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i += 2; continue;
        }
        if (i + 3 < n && s[i] == '<' && s[i + 1] == '!') { i += 4; continue; }   /* <!-- --> */
        if (i + 2 < n && s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') { i += 3; continue; }
        if (i < n && s[i] == '@') {                                        /* @media, @font-face...: skip */
            int depth = 0;
            while (i < n) {
                if (s[i] == ';' && !depth) { i++; break; }
                if (s[i] == '{') depth++;
                else if (s[i] == '}') { if (--depth <= 0) { i++; break; } }
                i++;
            }
            continue;
        }
        sel0 = i;
        while (i < n && s[i] != '{' && s[i] != '}') i++;
        if (i >= n || s[i] != '{') { i++; continue; }
        sel1 = i++;
        d0 = i;
        while (i < n && s[i] != '}') i++;
        d1 = i;
        if (i < n) i++;
        {
            sp_style st;
            size_t a = sel0, b;
            memset(&st, 0, sizeof st);
            parse_decls(s + d0, d1 - d0, &st);
            if (!style_has(&st)) continue;
            while (a < sel1) {
                b = a;
                while (b < sel1 && s[b] != ',') b++;
                css_add_selector(p, s + a, b - a, &st);
                a = b + 1;
            }
        }
    }
}

static void css_capture(sp_parser *p, const char *d, size_t n)
{
    size_t room = SP_MAX_CSS_SOURCE - p->ncss_src;
    if (n > room) n = room;
    memcpy(p->css_src + p->ncss_src, d, n);
    p->ncss_src += (uint32_t)n;
}

static void css_lookup(sp_parser *p, uint32_t h, sp_style *st)
{
    css_rule *r;
    if (!p->ncss) return;
    r = css_slot(p, h, 0);
    if (r) style_merge(st, &r->s);
}

static const char *const inline_tags[] = { "span","a","b","strong","i","em","code","kbd","samp","tt","font",
    "u","s","small","big","sub","sup","abbr","cite","label","var","del","ins","q","mark","strike","dfn","time", NULL };
static const char *const align_tags[] = { "p","div","h1","h2","h3","h4","h5","h6","center","blockquote",
    "li","dd","dt","caption","section","article","header","footer","main","figcaption", NULL };

/* style of the element whose tag/attributes were just read */
static void compute_style(sp_parser *p, sp_style *st, int keep_bg)
{
    const char *t = p->tagname, *v;
    uint32_t n;
    memset(st, 0, sizeof *st);
    /* inherent presentation */
    if (!strcmp(t, "i") || !strcmp(t, "em") || !strcmp(t, "cite") || !strcmp(t, "var") || !strcmp(t, "dfn") ||
        !strcmp(t, "address")) st->set |= SPS_ITALIC;
    else if (!strcmp(t, "u") || !strcmp(t, "ins")) st->set |= SPS_UNDER;
    else if (!strcmp(t, "s") || !strcmp(t, "del") || !strcmp(t, "strike")) st->set |= SPS_STRIKE;
    else if (!strcmp(t, "code") || !strcmp(t, "kbd") || !strcmp(t, "tt") || !strcmp(t, "samp")) st->set |= SPS_MONO;
    else if (!strcmp(t, "small") || !strcmp(t, "sub") || !strcmp(t, "sup")) st->set |= SPS_SMALL;
    else if (!strcmp(t, "big")) st->set |= SPS_BIG;
    else if (!strcmp(t, "mark")) st->bg = SP_COLOR_SET | 0xFFFF00;
    else if (!strcmp(t, "center")) st->align = 2;
    else if (!strcmp(t, "th")) st->set |= SPS_BOLD;
    else if (!strcmp(t, "font")) {
        if ((v = attr_get(p, "color", &n)) != NULL) st->fg = parse_color(v, n, 1);
        if ((v = attr_get(p, "face", &n)) != NULL) apply_family(st, v, n);
        if ((v = attr_get(p, "size", NULL)) != NULL) {
            int sz = atoi(v[0] == '+' || v[0] == '-' ? v + 1 : v);
            if (v[0] == '+') { if (sz > 0) st->set |= SPS_BIG; }
            else if (v[0] == '-') { if (sz > 0) st->set |= SPS_SMALL; }
            else if (sz && sz <= 2) st->set |= SPS_SMALL;
            else if (sz >= 5) st->set |= SPS_BIG;
        }
    }
    if (tag_in(t, align_tags) && (v = attr_get(p, "align", &n)) != NULL) {
        if (val_is(v, n, "center") || val_is(v, n, "middle")) st->align = 2;
        else if (val_is(v, n, "right")) st->align = 3;
        else if (val_is(v, n, "left") || val_is(v, n, "justify")) st->align = 1;
    }
    /* stylesheet rules, by specificity: tag < .class < tag.class < #id */
    if (p->ncss) {
        size_t tl = strlen(t);
        const char *cls = attr_get(p, "class", &n);
        css_lookup(p, sel_hash(t, tl, 0, NULL, 0), st);
        if (cls) {
            uint32_t a = 0, b, k = 0;
            while (a < n && k < 6) {
                while (a < n && (cls[a] == ' ' || cls[a] == '\t' || cls[a] == '\n')) a++;
                b = a;
                while (b < n && cls[b] != ' ' && cls[b] != '\t' && cls[b] != '\n') b++;
                if (b > a) {
                    css_lookup(p, sel_hash("", 0, '.', cls + a, b - a), st);
                    css_lookup(p, sel_hash(t, tl, '.', cls + a, b - a), st);
                    k++;
                }
                a = b;
            }
        }
        if ((v = attr_get(p, "id", &n)) != NULL && n) css_lookup(p, sel_hash("", 0, '#', v, n), st);
    }
    if ((v = attr_get(p, "style", &n)) != NULL) {
        sp_style in;
        memset(&in, 0, sizeof in);
        parse_decls(v, n, &in);
        style_merge(st, &in);
    }
    /* background is drawn only behind inline text (block boxes are not painted) */
    if (st->bg && !keep_bg && !tag_in(t, inline_tags)) st->bg = 0;
    if (!tag_in(t, align_tags) && strcmp(t, "td") && strcmp(t, "th") && strcmp(t, "table")) st->align = 0;
}

/* ---- the TOK_STYLE stack ---- */
static void style_pop_to(sp_parser *p, int slot)
{
    sp_token *tk;
    if (slot < 0) slot = 0;
    if (p->nss <= slot) return;
    p->nss = slot;
    tk = emit_struct(p, TOK_STYLE_END, slot);
    (void)tk;
}

static void style_push(sp_parser *p, const char *name, const sp_style *st)
{
    sp_token *tk;
    if (p->nss >= STYLE_STACK) return;
    tk = emit_struct(p, TOK_STYLE, p->nss);
    if (!tk) return;
    tk->flags = st->set;
    tk->off = (st->fg & 0x01FFFFFFu) | ((uint32_t)(st->align & 3) << 25);
    tk->len = (st->bg & 0x01FFFFFFu) | (st->fam & SPS2_SERIF) |
              ((st->clr & SPS_BOLD) ? SPS2_NOBOLD : 0) | ((st->clr & SPS_ITALIC) ? SPS2_NOITALIC : 0) |
              ((st->clr & SPS_UNDER) ? SPS2_NOUNDER : 0);
    str_copy(p->sstack[p->nss].name, sizeof p->sstack[p->nss].name, name);
    p->sstack[p->nss].same = 0;
    p->nss++;
}

/* nearest open slot for a tag name (searching from the top), -1 if none */
static int style_find(sp_parser *p, const char *name, int floor)
{
    int i;
    for (i = p->nss - 1; i >= floor; i--)
        if (!strcmp(p->sstack[i].name, name)) return i;
    return -1;
}

static int table_floor(sp_parser *p)
{
    return p->tdepth ? p->tstack[p->tdepth - 1].nss : 0;
}

static void spa_check(sp_parser *p)
{
    const char *id = attr_get(p, "id", NULL);
    if (id && (!strcmp(id, "root") || !strcmp(id, "app") || !strcmp(id, "__next") ||
               !strcmp(id, "___gatsby") || !strcmp(id, "__nuxt") || !strcmp(id, "__NEXT_DATA__")))
        p->st.spa_markers++;
    if (attr_get(p, "ng-version", NULL) || attr_get(p, "data-reactroot", NULL)) p->st.spa_markers++;
    if (!strcmp(p->tagname, "app-root")) p->st.spa_markers++;
}

static int is_hidden(sp_parser *p)
{
    const char *ah = attr_get(p, "aria-hidden", NULL);
    const char *st = attr_get(p, "style", NULL);
    if (attr_get(p, "hidden", NULL)) return 1;
    if (ah && !strcmp(ah, "true")) return 1;
    if (st && (ci_contains(st, "display:none") || ci_contains(st, "display: none") ||
               ci_contains(st, "visibility:hidden"))) return 1;
    return 0;
}


/* ---- tables ("Moderno" engine; the text engines see line breaks) ---- */
static const char *const nostyle_tags[] = { "html","head","title","select","option","optgroup","button", NULL };
static const char *const block_tags[] = { "div","p","ul","ol","table","pre","hr","h1","h2","h3","h4","h5","h6",
    "blockquote","section","article","form","dl","center","address","figure","header","footer","nav","aside", NULL };

static uint32_t parse_width(const char *v)
{
    int x;
    if (!v) return 0;
    x = atoi(v);
    if (x <= 0) return 0;
    if (strchr(v, '%')) return SP_WIDTH_PCT | (uint32_t)(x > 100 ? 100 : x);
    return (uint32_t)(x > 4096 ? 4096 : x);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int align_attr(sp_parser *p, const char *name)
{
    uint32_t n;
    const char *v = attr_get(p, name, &n);
    if (!v) return 0;
    if (val_is(v, n, "center") || val_is(v, n, "middle")) return 2;
    if (val_is(v, n, "right") || val_is(v, n, "bottom")) return 3;
    if (val_is(v, n, "left") || val_is(v, n, "top") || val_is(v, n, "baseline") || val_is(v, n, "justify")) return 1;
    return 0;
}

static void push_inherit(sp_parser *p, const char *name, const sp_style *st)
{
    sp_style s2 = *st;
    s2.bg = 0; s2.align = 0; s2.hidden = 0;
    if (style_has(&s2)) style_push(p, name, &s2);
}

static void table_open(sp_parser *p, const sp_style *st)
{
    const char *v, *cls = attr_get(p, "class", NULL);
    uint32_t n;
    int border = 0, pad = 2, spacing = 2, fl = 0, al;
    sp_token *tk;
    if ((v = attr_get(p, "border", &n)) != NULL) border = n ? clampi(atoi(v), 0, 15) : 1;
    if ((v = attr_get(p, "cellpadding", NULL)) != NULL) pad = clampi(atoi(v), 0, 31);
    if ((v = attr_get(p, "cellspacing", NULL)) != NULL) spacing = clampi(atoi(v), 0, 31);
    if (ci_contains(cls, "wikitable") || ci_contains(cls, "infobox") || ci_contains(cls, "table-bordered")) {
        if (!border) border = 1;
        spacing = 0; pad = 4;
    }
    if (border) fl |= SPT_RULES;
    al = align_attr(p, "align");
    if (al >= 2) fl |= al;
    block_boundary(p);
    p->tstack[p->tdepth].nss = p->nss;
    p->tstack[p->tdepth].in_row = 0;
    p->tstack[p->tdepth].tr_align = p->tstack[p->tdepth].tr_valign = 0;
    tk = emit_struct(p, TOK_TABLE, border | (pad << 4) | (spacing << 9));
    if (tk) { tk->flags = (uint8_t)fl; tk->off = st->bg; tk->len = parse_width(attr_get(p, "width", NULL)); }
    p->tdepth++;
    block_boundary(p);
    push_inherit(p, "table", st);
    p->tstack[p->tdepth - 1].tbl_nss = p->tstack[p->tdepth - 1].row_nss = p->nss;
}

static void row_open(sp_parser *p, uint32_t bg, int align, int valign, const sp_style *st)
{
    sp_token *tk;
    int d = p->tdepth - 1;
    style_pop_to(p, p->tstack[d].tbl_nss);
    block_boundary(p);
    tk = emit_struct(p, TOK_TR, 0);
    if (tk) tk->off = bg;
    block_boundary(p);
    p->tstack[d].tr_align = (uint8_t)align;
    p->tstack[d].tr_valign = (uint8_t)valign;
    if (st) push_inherit(p, "tr", st);
    p->tstack[d].row_nss = p->nss;
    p->tstack[d].in_row = 1;
}

static void cell_open(sp_parser *p, int th, const sp_style *st)
{
    sp_token *tk;
    int d = p->tdepth - 1, al, va;
    const char *v;
    if (!p->tstack[d].in_row) row_open(p, 0, 0, 0, NULL);
    style_pop_to(p, p->tstack[d].row_nss);
    block_boundary(p);
    al = align_attr(p, "align");
    if (!al) al = st->align;
    if (!al) al = p->tstack[d].tr_align;
    if (!al && th) al = 2;
    va = align_attr(p, "valign");
    if (!va) va = p->tstack[d].tr_valign;
    v = attr_get(p, "colspan", NULL);
    tk = emit_struct(p, TOK_TD, v ? clampi(atoi(v), 1, 32) : 1);
    if (tk) {
        tk->flags = (uint8_t)((th ? SPC_TH : 0) | (al << 1) | (va << 3));
        tk->off = st->bg;
        tk->len = parse_width(attr_get(p, "width", NULL));
    }
    block_boundary(p);
    push_inherit(p, th ? "th" : "td", st);
}

static void table_close_one(sp_parser *p)
{
    style_pop_to(p, p->tstack[p->tdepth - 1].nss);
    block_boundary(p);
    emit_struct(p, TOK_TABLE_END, 0);
    p->tdepth--;
    block_boundary(p);
}

/* table structure on open; 1 if the tag was consumed */
static int table_tag(sp_parser *p, const char *t, const sp_style *st)
{
    if (!strcmp(t, "table")) {
        if (p->tflat || p->tdepth >= TABLE_STACK) { p->tflat++; return 0; }   /* too deep: plain blocks */
        table_open(p, st);
        return 1;
    }
    if (!p->tdepth || p->tflat) return 0;
    if (!strcmp(t, "tr")) { row_open(p, st->bg, align_attr(p, "align"), align_attr(p, "valign"), st); return 1; }
    if (!strcmp(t, "td")) { cell_open(p, 0, st); return 1; }
    if (!strcmp(t, "th")) { cell_open(p, 1, st); return 1; }
    if (!strcmp(t, "tbody") || !strcmp(t, "thead") || !strcmp(t, "tfoot") || !strcmp(t, "colgroup") || !strcmp(t, "col"))
        return 1;
    return 0;
}

static int table_close(sp_parser *p, const char *t)
{
    int d;
    if (p->tflat) {
        if (!strcmp(t, "table")) { p->tflat--; block_boundary(p); return 1; }
        return 0;
    }
    if (!p->tdepth) return 0;
    d = p->tdepth - 1;
    if (!strcmp(t, "td") || !strcmp(t, "th")) { style_pop_to(p, p->tstack[d].row_nss); block_boundary(p); return 1; }
    if (!strcmp(t, "tr")) { style_pop_to(p, p->tstack[d].tbl_nss); block_boundary(p); p->tstack[d].in_row = 0; return 1; }
    if (!strcmp(t, "table")) { table_close_one(p); return 1; }
    if (!strcmp(t, "tbody") || !strcmp(t, "thead") || !strcmp(t, "tfoot") || !strcmp(t, "colgroup")) return 1;
    return 0;
}

static void body_open(sp_parser *p, sp_style *st)
{
    const char *v;
    uint32_t n;
    sp_style a;
    if ((v = attr_get(p, "bgcolor", &n)) != NULL) p->page_bg = parse_color(v, n, 1);
    if ((v = attr_get(p, "text", &n)) != NULL) p->page_fg = parse_color(v, n, 1);
    if ((v = attr_get(p, "link", &n)) != NULL) p->page_link = parse_color(v, n, 1);
    if (st->bg) p->page_bg = st->bg;
    if (st->fg) p->page_fg = st->fg;
    memset(&a, 0, sizeof a);
    css_lookup(p, sel_hash("a", 1, 0, NULL, 0), &a);
    if (a.fg) p->page_link = a.fg;
    st->bg = 0;
    if (style_has(st) && !p->nss) style_push(p, "body", st);
}

static void tag_open_core(sp_parser *p);

static void tag_open(sp_parser *p)
{
    const char *t = p->tagname;
    sp_style st;
    int is_void, has = 0, floor;

    spa_check(p);

    if (p->skipdepth) {                    /* inside a discarded subtree */
        if (!strcmp(t, p->skipname) && !p->selfclose) p->skipdepth++;
        else if (!strcmp(t, "script") || !strcmp(t, "style")) begin_raw(p, t, 0);
        return;
    }
    if (tag_in(t, raw_tags)) {
        if (!strcmp(t, "textarea")) {
            emit_input(p, SPI_TEXTAREA, attr_get(p, "name", NULL), "", "",
                       attr_get(p, "disabled", NULL) ? SPF_DISABLED : 0, 0);
            begin_raw(p, t, 0);
        } else {
            const char *m = attr_get(p, "media", NULL);
            if (!strcmp(t, "script")) p->st.script_blocks++;
            begin_raw(p, t, !strcmp(t, "script"));
            if (!strcmp(t, "style") && (!m || ci_contains(m, "screen") || ci_contains(m, "all"))) {
                p->capture_css = 1; p->ncss_src = 0;
            }
        }
        return;
    }
    if (p->in_select) {                    /* only <option> matters in a list */
        if (!strcmp(t, "option")) option_start(p);
        return;
    }
    if (p->in_button) return;              /* button label: text only */
    if (tag_in(t, skip_tags)) {
        if (!p->selfclose) begin_skip(p, t);
        return;
    }
    is_void = tag_in(t, void_tags) || p->selfclose;
    if (!is_void && is_hidden(p)) { begin_skip(p, t); return; }
    memset(&st, 0, sizeof st);
    if (!is_void && !tag_in(t, nostyle_tags)) {
        int keep_bg = !strcmp(t, "body") || !strcmp(t, "table") || !strcmp(t, "tr") || !strcmp(t, "td") || !strcmp(t, "th");
        compute_style(p, &st, keep_bg);
        if (st.hidden && strcmp(t, "body")) { begin_skip(p, t); return; }   /* display:none from CSS */
        has = style_has(&st);
    }
    /* implicit end tags (<p>...<p>, <li>...<li>, <p>...<div>) */
    floor = table_floor(p);
    if (p->nss > floor && !p->sstack[p->nss - 1].same) {
        const char *top = p->sstack[p->nss - 1].name;
        if (!strcmp(top, t) && (!strcmp(t, "p") || !strcmp(t, "li") || !strcmp(t, "a") || !strcmp(t, "dt") || !strcmp(t, "dd")))
            style_pop_to(p, p->nss - 1);
        else if (!strcmp(top, "p") && tag_in(t, block_tags))
            style_pop_to(p, p->nss - 1);
    }
    if (table_tag(p, t, &st)) return;
    if (!strcmp(t, "body")) { body_open(p, &st); return; }
    tag_open_core(p);
    if (is_void || p->state == S_RAW || p->skipdepth || p->in_select || p->in_button) return;
    if (has) style_push(p, t, &st);
    else {
        int k = style_find(p, t, table_floor(p));
        if (k >= 0) p->sstack[k].same++;   /* unstyled twin: its end tag must not pop the slot */
    }
}

static void tag_open_core(sp_parser *p)
{
    const char *t = p->tagname;
    const char *v;

    if (!strcmp(t, "title")) { flush_text(p); p->in_title = 1; return; }
    if (!strcmp(t, "meta")) {
        v = attr_get(p, "charset", NULL);
        if (!v) { v = attr_get(p, "content", NULL); if (v && !ci_contains(v, "charset=")) v = NULL; }
        if (v) p->utf8 = ci_contains(v, "utf-8") || ci_contains(v, "utf8");
        return;
    }
    if (!strcmp(t, "a")) {
        uint32_t len; int id;
        v = attr_get(p, "href", &len);
        if (!v || !len || ci_contains(v, "javascript:")) return;
        if (is_tracker(v)) { p->st.trackers_blocked++; return; }
        if (p->in_link) emit_struct(p, TOK_LINK_END, 0);
        flush_text(p);
        id = add_link(p, v, len, 1);
        if (id) { emit_struct(p, TOK_LINK_START, id); p->in_link = 1; }
        return;
    }
    if (!strcmp(t, "img")) {
        uint32_t len, vlen = 0; int id = 0, iw, ih; sp_token *tk;
        const char *w = attr_get(p, "width", NULL), *h = attr_get(p, "height", NULL);
        const char *alt = attr_get(p, "alt", &len);
        char buf[300];
        v = attr_get(p, "src", NULL);
        /* lazy-loading pages keep the real picture in data-src / srcset */
        if (!v || !*v || !strncmp(v, "data:", 5)) {
            const char *ds = attr_get(p, "data-src", NULL);
            if (ds && *ds && strncmp(ds, "data:", 5)) v = ds;
            else if ((ds = attr_get(p, "srcset", NULL)) != NULL && strncmp(ds, "data:", 5)) {
                while (*ds == ' ') ds++;
                v = ds;
                while (ds[vlen] && ds[vlen] != ' ' && ds[vlen] != ',') vlen++;
            } else v = NULL;
        }
        if (v && !vlen) vlen = (uint32_t)strlen(v);
        iw = w ? atoi(w) : 0; ih = h ? atoi(h) : 0;
        if (w && strchr(w, '%')) iw = 0;
        if (h && strchr(h, '%')) ih = 0;
        if (is_tracker(v) || (p->opt_trackers && w && h && iw <= 1 && ih <= 1)) { p->st.trackers_blocked++; return; }
        if (!v && (!alt || !len)) return;
        if (v && vlen) id = add_link(p, v, vlen, 0);
        if (iw < 0 || iw > 4096) iw = 0;
        if (ih < 0 || ih > 4096) ih = 0;
        if (!alt) len = 0;
        if (len > sizeof buf - 8) len = sizeof buf - 8;
        buf[0] = (char)(iw & 255); buf[1] = (char)(iw >> 8);
        buf[2] = (char)(ih & 255); buf[3] = (char)(ih >> 8);
        if (len) memcpy(buf + 4, alt, len);
        len = to_cp1252_inplace(p, buf + 4, len);
        {
            uint32_t off;
            if (!pool_add(p, buf, len + 4, &off)) return;
            p->st.images++;
            tk = emit_struct(p, TOK_IMG, id);
            if (tk) { tk->off = off + 4; tk->len = len; }
        }
        return;
    }
    if (!strcmp(t, "br")) { emit_struct(p, TOK_BR, 0); return; }
    if (!strcmp(t, "hr")) { block_boundary(p); emit_struct(p, TOK_HR, 0); return; }
    if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
        block_boundary(p); emit_struct(p, TOK_HEADING, t[1] - '0'); return;
    }
    if (tag_in(t, para_tags)) { block_boundary(p); emit_struct(p, TOK_PARA, 1); return; }
    if (tag_in(t, boiler_tags)) { block_boundary(p); p->boiler_depth++; return; }
    if (tag_in(t, div_tags)) { block_boundary(p); emit_struct(p, TOK_PARA, 0); return; }
    if (!strcmp(t, "ul") || !strcmp(t, "ol")) { block_boundary(p); p->list_depth++; return; }
    if (!strcmp(t, "li")) { block_boundary(p); emit_struct(p, TOK_LIST_ITEM, p->list_depth); return; }
    if (!strcmp(t, "b") || !strcmp(t, "strong")) { emit_struct(p, TOK_BOLD_ON, 0); return; }
    if (!strcmp(t, "pre")) { block_boundary(p); emit_struct(p, TOK_PRE_ON, 0); p->pre = 1; return; }
    if (!strcmp(t, "form")) {
        uint32_t len; int id = 0; sp_token *tk; const char *m;
        block_boundary(p);
        v = attr_get(p, "action", &len);
        id = add_link(p, v ? v : "", v ? len : 0, 0);
        tk = emit_struct(p, TOK_FORM, id);
        m = attr_get(p, "method", NULL);
        if (tk && m && ci_contains(m, "post")) tk->flags |= SPF_POST;
        p->in_form = 1;
        return;
    }
    if (!strcmp(t, "input")) {
        const char *ty = attr_get(p, "type", NULL), *val = attr_get(p, "value", NULL);
        const char *ph = attr_get(p, "placeholder", NULL);
        int kind = input_kind(ty), fl = 0;
        if (attr_get(p, "checked", NULL)) fl |= SPF_CHECKED;
        if (attr_get(p, "disabled", NULL)) fl |= SPF_DISABLED;
        if (kind == SPI_SUBMIT && !p->in_form) kind = SPI_BUTTON;
        if (kind == SPI_BUTTON && ty && ci_contains(ty, "file")) { val = "Sfoglia..."; fl |= SPF_DISABLED; }
        if ((kind == SPI_CHECKBOX || kind == SPI_RADIO) && !val) val = "on";
        emit_input(p, kind, attr_get(p, "name", NULL), val ? val : "",
                   (kind == SPI_TEXT || kind == SPI_SEARCH || kind == SPI_OTHER) ? ph : NULL, fl, 0);
        return;
    }
    if (!strcmp(t, "select")) {
        uint32_t n;
        const char *nm = attr_get(p, "name", &n);
        if (n > sizeof(p->selname) - 1) n = sizeof(p->selname) - 1;
        memcpy(p->selname, nm ? nm : "", nm ? n : 0); p->selname[nm ? n : 0] = 0;
        p->btn_flags = attr_get(p, "disabled", NULL) ? SPF_DISABLED : 0;
        p->in_select = 1; p->in_option = 0; p->nopts = 0; p->nsel = 0; p->sel[0] = 0;
        return;
    }
    if (!strcmp(t, "button")) {
        const char *ty = attr_get(p, "type", NULL), *nm = attr_get(p, "name", NULL), *va = attr_get(p, "value", NULL);
        p->btn_kind = (p->in_form && (!ty || ci_contains(ty, "submit"))) ? SPI_SUBMIT : SPI_BUTTON;
        p->btn_flags = attr_get(p, "disabled", NULL) ? SPF_DISABLED : 0;
        str_copy(p->btn_name, sizeof p->btn_name, nm);
        str_copy(p->btn_val, sizeof p->btn_val, va);
        p->in_button = 1; p->ncap = 0;
        return;
    }
}

static void tag_close(sp_parser *p)
{
    const char *t = p->tagname;

    if (p->skipdepth) {
        if (!strcmp(t, p->skipname) && --p->skipdepth == 0) p->skipname[0] = 0;
        return;
    }
    if (p->in_select) {
        if (!strcmp(t, "option")) option_finish(p);
        else if (!strcmp(t, "select")) select_finish(p);
        return;
    }
    if (p->in_button) {
        if (!strcmp(t, "button")) button_finish(p);
        return;
    }
    if (!strcmp(t, "style")) {
        if (p->capture_css) css_parse_sheet(p, p->css_src, p->ncss_src);
        p->capture_css = 0; p->ncss_src = 0;
        return;
    }
    if (table_close(p, t)) return;
    {
        int k = style_find(p, t, table_floor(p));
        if (k >= 0) {
            if (p->sstack[k].same) p->sstack[k].same--;
            else style_pop_to(p, k);
        }
    }
    if (!strcmp(t, "title")) { p->in_title = 0; return; }
    if (!strcmp(t, "a")) {
        if (p->in_link) { emit_struct(p, TOK_LINK_END, 0); p->in_link = 0; }
        return;
    }
    if ((t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) || tag_in(t, para_tags)) {
        emit_struct(p, TOK_BLOCK_END, 0); block_boundary(p); return;
    }
    if (tag_in(t, boiler_tags)) {
        block_boundary(p);
        if (p->boiler_depth) p->boiler_depth--;
        return;
    }
    if (tag_in(t, div_tags) || !strcmp(t, "li")) { block_boundary(p); return; }
    if (!strcmp(t, "ul") || !strcmp(t, "ol")) {
        block_boundary(p);
        if (p->list_depth) p->list_depth--;
        emit_struct(p, TOK_LIST_END, p->list_depth);
        block_boundary(p);          /* keep LIST_END out of any deduplicated block */
        return;
    }
    if (!strcmp(t, "b") || !strcmp(t, "strong")) { emit_struct(p, TOK_BOLD_OFF, 0); return; }
    if (!strcmp(t, "pre")) { emit_struct(p, TOK_PRE_OFF, 0); p->pre = 0; block_boundary(p); return; }
    if (!strcmp(t, "form")) { block_boundary(p); emit_struct(p, TOK_FORM_END, 0); p->in_form = 0; return; }
}

static void tag_finish(sp_parser *p)
{
    p->state = S_TEXT;
    p->tagname[p->ntag] = 0;
    if (p->nattrname) attr_store(p);
    if (p->ntag == 0 || p->tag_overflow) return;
    if (p->closing) tag_close(p);
    else            tag_open(p);
    /* tag_open may have switched to S_RAW */
}

/* ------------------------------------------------------------------ */
/* Main state machine                                                  */
/* ------------------------------------------------------------------ */
static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static void tag_reset(sp_parser *p)
{
    p->ntag = 0; p->closing = 0; p->selfclose = 0; p->tag_overflow = 0;
    p->nattrs = 0; p->nattrstore = 0; p->nattrname = 0; p->nattrval = 0;
}

int sp_feed(sp_parser *p, const char *data, size_t len)
{
    size_t i = 0;
    p->st.bytes_in += (uint32_t)len;

    while (i < len) {
        int c = (unsigned char)data[i];

        switch (p->state) {
        case S_DONE:
            return -1;

        case S_TEXT:
            if (p->skipdepth) {                       /* fast path: discard */
                const char *lt = (const char *)memchr(data + i, '<', len - i);
                size_t n = lt ? (size_t)(lt - (data + i)) : len - i;
                p->st.bytes_skipped += (uint32_t)n;
                i += n;
                if (!lt) continue;
                c = '<';
            }
            if (c == '<') { p->state = S_TAG_OPEN; tag_reset(p); }
            else if (c == '&') { p->nent = 0; p->state = S_ENTITY; }
            else text_byte(p, (unsigned char)c);
            i++;
            break;

        case S_ENTITY:
            if ((is_alpha(c) || (c >= '0' && c <= '9') || c == '#') && p->nent < 10) {
                p->ent[p->nent++] = (char)c; i++;
            } else {
                uint32_t cp = (c == ';') ? entity_decode(p->ent, p->nent) : 0;
                if (cp) { text_cp(p, cp); i++; }
                else {                                 /* not an entity: literal text */
                    int k;
                    text_cp(p, '&');
                    for (k = 0; k < p->nent; k++) text_cp(p, (unsigned char)p->ent[k]);
                }
                p->state = S_TEXT;                     /* reprocess c if not consumed */
            }
            break;

        case S_TAG_OPEN:
            if (c == '!') { p->state = S_BANG; i++; }
            else if (c == '?') { p->state = S_DECL; i++; }
            else if (c == '/') { p->closing = 1; i++; }
            else if (is_alpha(c)) { p->state = S_TAG_NAME; }
            else {                                     /* "a < b": literal '<' */
                text_cp(p, '<');
                if (p->closing) text_cp(p, '/');
                p->state = S_TEXT;
            }
            break;

        case S_TAG_NAME:
            if (is_ws(c)) p->state = S_ATTR_WAIT;
            else if (c == '>') tag_finish(p);
            else if (c == '/') p->selfclose = 1;
            else if (p->ntag < 15) p->tagname[p->ntag++] = (char)lower(c);
            else p->tag_overflow = 1;
            i++;
            break;

        case S_ATTR_WAIT:
            if (c == '>') tag_finish(p);
            else if (c == '/') p->selfclose = 1;
            else if (!is_ws(c)) {
                p->selfclose = 0;
                p->nattrname = 0; p->nattrval = 0;
                p->attrname[p->nattrname++] = (char)lower(c);
                p->state = S_ATTR_NAME;
            }
            i++;
            break;

        case S_ATTR_NAME:
            if (c == '=') { p->state = S_ATTR_EQ; i++; }
            else if (is_ws(c)) { p->state = S_ATTR_AFTER_NAME; i++; }
            else if (c == '>' || c == '/') { attr_store(p); p->state = S_ATTR_WAIT; }
            else { if (p->nattrname < 15) p->attrname[p->nattrname++] = (char)lower(c); i++; }
            break;

        case S_ATTR_AFTER_NAME:
            if (is_ws(c)) i++;
            else if (c == '=') { p->state = S_ATTR_EQ; i++; }
            else { attr_store(p); p->state = S_ATTR_WAIT; }
            break;

        case S_ATTR_EQ:
            if (is_ws(c)) i++;
            else if (c == '"' || c == '\'') { p->quote = (char)c; p->state = S_VAL_Q; i++; }
            else if (c == '>') { attr_store(p); p->state = S_ATTR_WAIT; }
            else p->state = S_VAL_UQ;
            break;

        case S_VAL_Q: {
            const char *q = (const char *)memchr(data + i, p->quote, len - i);
            size_t n = q ? (size_t)(q - (data + i)) : len - i, room = SP_MAX_ATTR_VALUE - 1 - p->nattrval;
            memcpy(p->attrval + p->nattrval, data + i, n < room ? n : room);
            p->nattrval += (uint32_t)(n < room ? n : room);
            i += n;
            if (q) { attr_store(p); p->state = S_ATTR_WAIT; i++; }
            break;
        }

        case S_VAL_UQ:
            if (is_ws(c)) { attr_store(p); p->state = S_ATTR_WAIT; i++; }
            else if (c == '>') { attr_store(p); p->state = S_ATTR_WAIT; }
            else { if (p->nattrval < SP_MAX_ATTR_VALUE - 1) p->attrval[p->nattrval++] = (char)c; i++; }
            break;

        case S_BANG:
            if (c == '-') { p->state = S_BANG_DASH; i++; }
            else p->state = S_DECL;
            break;

        case S_BANG_DASH:
            if (c == '-') { p->state = S_COMMENT; p->dashes = 0; i++; }
            else p->state = S_DECL;
            break;

        case S_COMMENT:
            if (c == '-') p->dashes++;
            else if (c == '>' && p->dashes >= 2) p->state = S_TEXT;
            else p->dashes = 0;
            i++;
            break;

        case S_DECL:
            if (c == '>') p->state = S_TEXT;
            i++;
            break;

        case S_RAW:
            /* inside <script>/<style>/...: look for "</name" */
            if (p->rawmatch == 0) {
                const char *lt = (const char *)memchr(data + i, '<', len - i);
                size_t n = lt ? (size_t)(lt - (data + i)) : len - i;
                if (n) {
                    if (p->raw_to_sink && p->sink) p->sink(p->sink_user, data + i, n);
                    if (p->capture_css) css_capture(p, data + i, n);
                    p->st.bytes_skipped += (uint32_t)n;
                    i += n;
                }
                if (!lt) break;
                p->rawmatch = 1; i++;
                break;
            }
            {
                int want = (p->rawmatch == 1) ? '/' : (unsigned char)p->rawname[p->rawmatch - 2];
                if (p->rawmatch == p->rawlen + 2) {          /* full "</name" seen */
                    if (is_ws(c) || c == '>' || c == '/') {
                        tag_reset(p); p->closing = 1;
                        strcpy(p->tagname, p->rawname); p->ntag = p->rawlen;
                        p->rawmatch = 0;
                        p->state = S_RAW_ENDTAG;
                        break;                                /* reprocess c */
                    }
                } else if (lower(c) == want) { p->rawmatch++; i++; break; }
                /* mismatch: the partial match was content */
                if ((p->raw_to_sink && p->sink) || p->capture_css) {
                    char tmp[20]; int k, n = 0;
                    tmp[n++] = '<';
                    for (k = 1; k < p->rawmatch; k++) tmp[n++] = (k == 1) ? '/' : p->rawname[k - 2];
                    if (p->raw_to_sink && p->sink) p->sink(p->sink_user, tmp, (size_t)n);
                    if (p->capture_css) css_capture(p, tmp, (size_t)n);
                }
                p->st.bytes_skipped += (uint32_t)p->rawmatch;
                p->rawmatch = 0;                              /* reprocess c */
            }
            break;

        case S_RAW_ENDTAG:
            if (c == '>') { p->state = S_TEXT; tag_close(p); }
            i++;
            break;
        }
    }
    return p->state == S_DONE ? -1 : 0;
}

void sp_end(sp_parser *p)
{
    p->ending = 1;                               /* token reserve: always close what is open */
    if (p->state != S_DONE) {
        if (p->in_select) select_finish(p);
        if (p->in_button) button_finish(p);
    }
    if (p->in_link) { emit_struct(p, TOK_LINK_END, 0); p->in_link = 0; }
    while (p->tdepth) table_close_one(p);
    p->tflat = 0;
    style_pop_to(p, 0);
    block_boundary(p);
    p->ending = 0;
    p->title[p->ntitle] = 0;
    if (p->bp && p->n_bp_next) {                 /* remember this page's boilerplate */
        memcpy(p->bp->slots, p->bp_next, sizeof(p->bp_next));
        p->bp->count = p->n_bp_next;
    }
}

/* ------------------------------------------------------------------ */
/* Accessors                                                           */
/* ------------------------------------------------------------------ */
const sp_token *sp_tokens(const sp_parser *p, uint32_t *count) { *count = p->ntok; return p->tok; }
const char     *sp_pool(const sp_parser *p) { return p->pool; }
const sp_link  *sp_links(const sp_parser *p, uint32_t *count) { *count = p->nlinks; return p->links; }
const char     *sp_title(const sp_parser *p) { return p->title; }
const sp_stats *sp_get_stats(const sp_parser *p) { return &p->st; }

int sp_looks_like_spa(const sp_parser *p)
{
    const sp_stats *s = &p->st;
    /* old sites made of pictures and links (1996 home pages, image maps) are not SPAs */
    int visible = s->links >= 3 || s->images >= 2;
    if (s->text_bytes < 64 && s->script_blocks > 0 && !visible) return 1;          /* nothing but scripts */
    if (s->text_bytes < 300 && s->spa_markers > 0 && s->links < 10 && s->images < 4) return 1;
    if (s->spa_markers > 0 && s->text_bytes < 1500 && s->links < 20 && s->bytes_skipped > 20u * s->text_bytes) return 1;
    return 0;
}

int sp_is_utf8(const sp_parser *p) { return p->utf8; }

void sp_page_colors(const sp_parser *p, uint32_t *bg, uint32_t *fg, uint32_t *link)
{
    if (bg) *bg = p->page_bg;
    if (fg) *fg = p->page_fg;
    if (link) *link = p->page_link;
}

void sp_img_size(const char *pool, const sp_token *t, int *w, int *h)
{
    const unsigned char *b;
    *w = *h = 0;
    if (t->type != TOK_IMG || t->off < 5) return;
    b = (const unsigned char *)pool + t->off - 4;
    *w = b[0] | (b[1] << 8);
    *h = b[2] | (b[3] << 8);
}
