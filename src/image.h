/*
 * image.h - Win98 SafeBrowser: sandboxed image decoding (stb_image)
 *
 * Hard limits so a hostile or huge image can never exhaust a 32 MB PC:
 *   - compressed input  <= IMG_MAX_INPUT bytes (rejected before decoding)
 *   - width/height      <= IMG_MAX_SIDE, and w*h*3 <= IMG_MAX_PIXEL_BYTES
 *     (checked from the header with stbi_info before any pixel is decoded)
 *   - every stb_image allocation goes through a budgeted allocator: the
 *     decoder fails cleanly if its peak memory would exceed IMG_MAX_HEAP.
 * Only JPEG, PNG and GIF (first frame) are compiled in; no HDR, no stdio,
 * no SIMD (SSE2 would crash a Pentium), no thread-local storage.
 *
 * Output is a bottom-up DIB ready for SetDIBitsToDevice: 24 bpp on
 * high/true-colour displays, or 8 bpp ordered-dithered to a fixed 6x6x6
 * colour cube on 256-colour displays (the same palette is realised in the
 * view, so colours map exactly and images never come out black/inverted).
 */
#ifndef SB_IMAGE_H
#define SB_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#define IMG_MAX_INPUT        (1024u * 1024u)        /* 1 MB compressed      */
#define IMG_MAX_SIDE         2048
#define IMG_MAX_PIXEL_BYTES  (4u * 1024u * 1024u)    /* 4 MB decompressed RGB (e.g. 1280x1024) */
#define IMG_MAX_HEAP         (9u * 1024u * 1024u)    /* decoder peak budget (freed at once)   */

typedef struct {
    int      w, h;
    int      bpp;          /* 24 or 8 */
    int      stride;       /* bytes per DIB row (multiple of 4) */
    uint8_t *bits;         /* bottom-up rows: BGR (24) or palette index (8) */
} sb_image;

/* Decode JPEG/PNG. Returns 0 on success, negative reason otherwise. */
enum { IMG_OK = 0, IMG_E_TOOBIG_INPUT = -1, IMG_E_FORMAT = -2, IMG_E_TOOBIG_PIXELS = -3,
       IMG_E_NOMEM = -4, IMG_E_DECODE = -5 };
int  img_decode(const uint8_t *data, size_t len, int display_bpp, sb_image *out);
/* same, shrunk (area average) to at most max_w pixels wide; 0 = no limit */
int  img_decode_fit(const uint8_t *data, size_t len, int display_bpp, int max_w, sb_image *out);
void img_free(sb_image *img);
const char *img_error(int code);

/* 6x6x6 cube used for 8-bit displays: index = r*36 + g*6 + b, levels 0,51,..255 */
#define IMG_CUBE_COLORS 216
void img_cube_rgb(int index, uint8_t *r, uint8_t *g, uint8_t *b);

#ifdef _WIN32
#include <windows.h>
HPALETTE img_create_palette(void);          /* NULL if display > 8 bpp */
void     img_draw(HDC dc, int x, int y, const sb_image *img);
void     img_draw_scaled(HDC dc, int x, int y, int w, int h, const sb_image *img);
#endif

#endif
