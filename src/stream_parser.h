/*
 * stream_parser.h - Win98 SafeBrowser
 *
 * Streaming "zero-DOM" HTML lexer. Bytes go in (any chunk size, straight
 * from the socket); a flat list of inert tokens comes out. No tree is ever
 * built. Script/style/svg/iframe/... are discarded as they stream past.
 *
 * Pure C99, no Win32 dependency: it is unit-tested on the build host.
 */
#ifndef SB_STREAM_PARSER_H
#define SB_STREAM_PARSER_H

#include <stddef.h>
#include <stdint.h>

/* ---- Hard memory limits (whole page must fit in ~2-4 MB) -------------- */
#define SP_MAX_TOKENS      65536u              /* 12 B each  = 768 KB  */
#define SP_MAX_TEXTPOOL    (1536u * 1024u)     /* text + hrefs = 1.5 MB */
#define SP_MAX_LINKS       8192u               /* 8 B each   = 64 KB   */
#define SP_HASHSET_SIZE    8192u               /* power of 2, 32 KB    */
#define SP_MAX_TEXT_RUN    2048u               /* flush text every 2 KB */
#define SP_MAX_ATTR_VALUE  2048u
#define SP_MAX_ATTRS       16u
#define SP_MAX_CSS_SOURCE  (32u * 1024u)       /* <style> text kept per block */
#define SP_CSS_SLOTS       1024u               /* simple-selector rules      */

/* ---- Token types ------------------------------------------------------ */
typedef enum {
    TOK_NONE = 0,
    TOK_TEXT,          /* off/len -> CP1252 text                         */
    TOK_HEADING,       /* aux = level 1..6; followed by TEXT, closed by BLOCK_END */
    TOK_PARA,          /* start of a paragraph-like block                 */
    TOK_BLOCK_END,     /* end of heading / paragraph / list item          */
    TOK_BR,            /* forced line break                               */
    TOK_HR,            /* horizontal rule                                 */
    TOK_LIST_ITEM,     /* aux = nesting depth                             */
    TOK_LINK_START,    /* aux = link id, hash = FNV-1a(href)              */
    TOK_LINK_END,
    TOK_BOLD_ON,
    TOK_BOLD_OFF,
    TOK_PRE_ON,
    TOK_PRE_OFF,
    TOK_IMG,           /* off/len -> alt text, aux = link id of src (0 = none) */
    TOK_FORM,          /* aux = link id of action, flags = SPF_POST      */
    TOK_FORM_END,
    TOK_INPUT,         /* aux = input kind, off/len -> "name\0value"     */
    TOK_COLLAPSED,     /* aux = number of repeated blocks hidden here     */
    TOK_LIST_END,      /* aux = list depth after the closing </ul>/</ol>  */
    /* "Moderno" engine: presentation and tables (ignored by the text engines) */
    TOK_STYLE,         /* push: aux = stack slot, flags = SPS_*, off = fg|align, len = bg|SPS2_* */
    TOK_STYLE_END,     /* pop back to stack slot aux                       */
    TOK_TABLE,         /* aux = border | pad<<4 | spacing<<9, flags = SPT_*, off = bg, len = width */
    TOK_TR,            /* off = bg                                         */
    TOK_TD,            /* aux = colspan, flags = SPC_*, off = bg, len = width */
    TOK_TABLE_END,
    TOK__COUNT
} sp_toktype;

/* TOK_INPUT kinds */
enum { SPI_TEXT = 1, SPI_PASSWORD, SPI_SUBMIT, SPI_HIDDEN, SPI_CHECKBOX,
       SPI_RADIO, SPI_SEARCH, SPI_TEXTAREA, SPI_SELECT, SPI_OTHER, SPI_BUTTON };
/* TOK_INPUT pool data: "name\0value\0label" (CP1252). SPI_SELECT value is the
 * option list: entries separated by '\n', each "<0|1 selected>value\tlabel".
 * SPI_BUTTON = inert button (type=button/reset/file, or outside a form). */

/* TOK_STYLE flags */
#define SPS_BOLD    0x01
#define SPS_ITALIC  0x02
#define SPS_UNDER   0x04
#define SPS_STRIKE  0x08
#define SPS_MONO    0x10
#define SPS_SMALL   0x20
#define SPS_BIG     0x40
#define SPS_SANS    0x80
/* colours: 0x00RRGGBB with SP_COLOR_SET; TOK_STYLE off bits 25-26 = align */
#define SP_COLOR_SET   0x01000000u
#define SP_COLOR_RGB(c) ((c) & 0x00FFFFFFu)
#define SPS_ALIGN(off) (((off) >> 25) & 3u)    /* 0 inherit, 1 left, 2 center, 3 right */
#define SPS2_SERIF     0x02000000u             /* TOK_STYLE len: serif family */
#define SPS2_NOBOLD    0x04000000u             /* font-weight: normal */
#define SPS2_NOITALIC  0x08000000u
#define SPS2_NOUNDER   0x10000000u             /* text-decoration: none */
/* TOK_TABLE flags / TOK_TD flags; widths: bit 31 = percent, low 16 = value */
#define SPT_ALIGN_MASK 0x03                    /* table itself: 2 center, 3 right */
#define SPT_RULES      0x04                    /* wikitable / infobox: draw cell borders */
#define SPC_TH         0x01
#define SPC_ALIGN(f)   (((f) >> 1) & 3u)
#define SPC_VALIGN(f)  (((f) >> 3) & 3u)      /* 0 middle (default), 1 top, 2 middle, 3 bottom */
#define SP_WIDTH_PCT   0x80000000u

/* token flags */
#define SPF_POST     0x01   /* TOK_FORM: method=post */
#define SPF_TRACKER  0x02   /* TOK_IMG/LINK: matched tracker blocklist */
#define SPF_CHECKED  0x04   /* TOK_INPUT checkbox/radio: checked */
#define SPF_DISABLED 0x08   /* TOK_INPUT: disabled (shown, never submitted) */

typedef struct {
    uint8_t  type;      /* sp_toktype */
    uint8_t  flags;
    uint16_t aux;       /* level / link id / count / input kind */
    uint32_t off;       /* offset into text pool */
    uint32_t len;       /* bytes in text pool */
    /* hash is kept only for links (in sp_link) to keep tokens at 12 bytes */
} sp_token;

typedef struct {
    uint32_t off;       /* href in text pool (raw bytes, NUL terminated) */
    uint32_t hash;      /* FNV-1a 32 of href */
} sp_link;

/* ---- Statistics (status bar + SPA detection) -------------------------- */
typedef struct {
    uint32_t bytes_in;
    uint32_t bytes_skipped;      /* script/style/svg/... bytes discarded */
    uint32_t script_blocks;
    uint32_t text_bytes;         /* visible text emitted */
    uint32_t links;
    uint32_t images;             /* <img> kept */
    uint32_t links_dup;          /* links already seen on this page */
    uint32_t blocks_dedup;       /* repeated blocks removed */
    uint32_t trackers_blocked;
    uint32_t spa_markers;        /* id="root"/"app", __NEXT_DATA__, ng-version ... */
    uint32_t truncated;          /* 1 if a memory limit was hit */
} sp_stats;

/* Called with raw bytes of skipped <script> blocks (for extractors such as
 * the YouTube ytInitialData scanner). Called with data == NULL, len 0 at the
 * start of every script. May be NULL. */
typedef void (*sp_raw_sink)(void *user, const char *data, size_t len);

typedef struct sp_parser sp_parser;

/* Boilerplate memory shared across pages of the same site: block hashes of
 * header/nav/footer seen on the previous page are collapsed on the next. */
typedef struct {
    uint32_t slots[SP_HASHSET_SIZE];
    uint32_t count;
    uint32_t host_hash;
} sp_boilerplate;

sp_parser  *sp_create(void);
void        sp_destroy(sp_parser *p);
/* Reset for a new page. bp may be NULL (no cross-page dedup).
 * host_hash identifies the site (FNV of host name); bp is cleared if the
 * site changes. utf8: 1 if the source is UTF-8 (default), 0 for CP1252/latin1 */
void        sp_begin(sp_parser *p, sp_boilerplate *bp, uint32_t host_hash, int utf8);
void        sp_set_raw_sink(sp_parser *p, sp_raw_sink fn, void *user);
/* Options kept across pages: dedup = "Dieta Web" (hide repeated blocks),
 * block_trackers = "AdBlock 98". Both default to 1. */
void        sp_set_options(sp_parser *p, int dedup, int block_trackers);
/* Feed any number of bytes. Returns 0 normally, -1 once limits are hit. */
int         sp_feed(sp_parser *p, const char *data, size_t len);
void        sp_end(sp_parser *p);

/* Results (valid until next sp_begin) */
const sp_token *sp_tokens(const sp_parser *p, uint32_t *count);
const char     *sp_pool(const sp_parser *p);
const sp_link  *sp_links(const sp_parser *p, uint32_t *count);
const char     *sp_title(const sp_parser *p);
const sp_stats *sp_get_stats(const sp_parser *p);
size_t          sp_memory_used(const sp_parser *p);   /* bytes actually in use */
size_t          sp_memory_reserved(void);             /* fixed footprint */
int             sp_looks_like_spa(const sp_parser *p);
int             sp_is_utf8(const sp_parser *p);      /* source charset after <meta> */
/* <body bgcolor/text/link> or body{} CSS: SP_COLOR_SET | 0xRRGGBB, or 0 */
void            sp_page_colors(const sp_parser *p, uint32_t *bg, uint32_t *fg, uint32_t *link);
/* TOK_IMG: width/height attributes (0 = unknown), stored just before the alt text */
void            sp_img_size(const char *pool, const sp_token *t, int *w, int *h);

/* ---- Hashing ---------------------------------------------------------- */
#define FNV32_OFFSET 2166136261u
#define FNV32_PRIME  16777619u
static inline uint32_t fnv1a32_step(uint32_t h, uint8_t b) { return (h ^ b) * FNV32_PRIME; }
uint32_t fnv1a32(const void *data, size_t len);
uint32_t fnv1a32_str(const char *s);
uint64_t fnv1a64(const void *data, size_t len);

/* UTF-8 code point -> Windows-1252 byte ('?' if not representable) */
unsigned char sp_cp_to_cp1252(uint32_t cp);

#endif
