/*
 * image.c - Win98 SafeBrowser (see image.h)
 */
#include "image.h"
#include <stdlib.h>
#include <string.h>

/* ---- budgeted allocator for stb_image ------------------------------ */
static size_t heap_used;
static int    heap_failed;

static void *img_malloc(size_t n)
{
    size_t *p;
    if (n > IMG_MAX_HEAP || heap_used + n > IMG_MAX_HEAP) { heap_failed = 1; return NULL; }
    p = (size_t *)malloc(n + sizeof(size_t) * 2);       /* keep 8-byte alignment */
    if (!p) { heap_failed = 1; return NULL; }
    p[0] = n; heap_used += n;
    return p + 2;
}

static void img_free_mem(void *q)
{
    size_t *p;
    if (!q) return;
    p = (size_t *)q - 2;
    heap_used -= p[0];
    free(p);
}

static void *img_realloc(void *q, size_t n)
{
    void *r;
    size_t old;
    if (!q) return img_malloc(n);
    old = ((size_t *)q)[-2];
    r = img_malloc(n);
    if (!r) return NULL;
    memcpy(r, q, old < n ? old : n);
    img_free_mem(q);
    return r;
}

#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_FAILURE_STRINGS
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_MAX_DIMENSIONS 32768        /* real limit is enforced by img_decode */
#define STBI_MALLOC(n)        img_malloc(n)
#define STBI_REALLOC(p, n)    img_realloc(p, n)
#define STBI_FREE(p)          img_free_mem(p)
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wunused-value"
#endif
#include "../vendor/stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* ---- conversion ---------------------------------------------------- */
static const uint8_t bayer4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

void img_cube_rgb(int i, uint8_t *r, uint8_t *g, uint8_t *b)
{
    *r = (uint8_t)((i / 36) * 51); *g = (uint8_t)(((i / 6) % 6) * 51); *b = (uint8_t)((i % 6) * 51);
}

/* 0..255 -> cube level 0..5 with ordered dithering */
static int dither_level(int v, int t)
{
    int lv = v / 51, rem = v - lv * 51;              /* rem in 0..50 */
    if (lv < 5 && rem * 16 > t * 51 + 25) lv++;
    return lv;
}

/* area-average shrink of an RGB buffer (integer maths only: no FPU work per pixel) */
static uint8_t *shrink_rgb(const uint8_t *src, int w, int h, int nw, int nh)
{
    uint8_t *dst = (uint8_t *)malloc((size_t)nw * (size_t)nh * 3u);
    int x, y;
    if (!dst) return NULL;
    for (y = 0; y < nh; y++) {
        int y0 = (int)((long)y * h / nh), y1 = (int)((long)(y + 1) * h / nh);
        if (y1 <= y0) y1 = y0 + 1;
        for (x = 0; x < nw; x++) {
            int x0 = (int)((long)x * w / nw), x1 = (int)((long)(x + 1) * w / nw), sx, sy;
            unsigned long r = 0, g = 0, b = 0, n = 0;
            if (x1 <= x0) x1 = x0 + 1;
            for (sy = y0; sy < y1; sy++) {
                const uint8_t *p = src + ((size_t)sy * (size_t)w + (size_t)x0) * 3u;
                for (sx = x0; sx < x1; sx++, p += 3) { r += p[0]; g += p[1]; b += p[2]; n++; }
            }
            dst[((size_t)y * nw + x) * 3] = (uint8_t)(r / n);
            dst[((size_t)y * nw + x) * 3 + 1] = (uint8_t)(g / n);
            dst[((size_t)y * nw + x) * 3 + 2] = (uint8_t)(b / n);
        }
    }
    return dst;
}

int img_decode(const uint8_t *data, size_t len, int display_bpp, sb_image *out)
{
    return img_decode_fit(data, len, display_bpp, 0, out);
}

int img_decode_fit(const uint8_t *data, size_t len, int display_bpp, int max_w, sb_image *out)
{
    int w, h, comp, x, y, shrunk = 0;
    uint8_t *rgb;
    memset(out, 0, sizeof(*out));
    if (len > IMG_MAX_INPUT || len > 0x7FFFFFFF) return IMG_E_TOOBIG_INPUT;
    if (!stbi_info_from_memory(data, (int)len, &w, &h, &comp)) return IMG_E_FORMAT;
    if (w <= 0 || h <= 0 || w > IMG_MAX_SIDE || h > IMG_MAX_SIDE ||
        (size_t)w * (size_t)h * 3u > IMG_MAX_PIXEL_BYTES) return IMG_E_TOOBIG_PIXELS;

    heap_used = 0; heap_failed = 0;
    rgb = stbi_load_from_memory(data, (int)len, &w, &h, &comp, 3);
    if (!rgb) return heap_failed ? IMG_E_NOMEM : IMG_E_DECODE;
    if (max_w > 0 && w > max_w) {
        int nh = (int)((long)h * max_w / w);
        uint8_t *small;
        if (nh < 1) nh = 1;
        small = shrink_rgb(rgb, w, h, max_w, nh);
        stbi_image_free(rgb);
        if (!small) return IMG_E_NOMEM;
        out->w = w = max_w; out->h = h = nh;
        out->bpp = display_bpp <= 8 ? 8 : 24;
        out->stride = ((w * out->bpp / 8) + 3) & ~3;
        out->bits = (uint8_t *)malloc((size_t)out->stride * (size_t)h);
        if (!out->bits) { free(small); return IMG_E_NOMEM; }
        rgb = small; shrunk = 1;
        goto convert;
    }

    out->w = w; out->h = h;
    out->bpp = display_bpp <= 8 ? 8 : 24;
    out->stride = ((w * out->bpp / 8) + 3) & ~3;
    out->bits = (uint8_t *)malloc((size_t)out->stride * (size_t)h);
    if (!out->bits) { stbi_image_free(rgb); return IMG_E_NOMEM; }

convert:
    for (y = 0; y < h; y++) {
        const uint8_t *s = rgb + (size_t)y * (size_t)w * 3u;
        uint8_t *d = out->bits + (size_t)(h - 1 - y) * (size_t)out->stride;   /* bottom-up */
        if (out->bpp == 24) {
            for (x = 0; x < w; x++, s += 3) { d[x * 3] = s[2]; d[x * 3 + 1] = s[1]; d[x * 3 + 2] = s[0]; }
        } else {
            for (x = 0; x < w; x++, s += 3) {
                int t = bayer4[y & 3][x & 3];
                d[x] = (uint8_t)(dither_level(s[0], t) * 36 + dither_level(s[1], t) * 6 + dither_level(s[2], t));
            }
        }
    }
    if (shrunk) free(rgb);                 /* our malloc'd copy */
    else stbi_image_free(rgb);
    return IMG_OK;
}

void img_free(sb_image *img)
{
    free(img->bits);
    memset(img, 0, sizeof(*img));
}

const char *img_error(int code)
{
    switch (code) {
    case IMG_OK:              return "ok";
    case IMG_E_TOOBIG_INPUT:  return "file immagine troppo grande";
    case IMG_E_FORMAT:        return "formato non supportato (solo JPEG e PNG)";
    case IMG_E_TOOBIG_PIXELS: return "risoluzione troppo alta";
    case IMG_E_NOMEM:         return "limite di memoria per le immagini superato";
    default:                  return "immagine danneggiata";
    }
}

#ifdef _WIN32
HPALETTE img_create_palette(void)
{
    struct { WORD ver, n; PALETTEENTRY e[IMG_CUBE_COLORS]; } lp;
    HDC dc = GetDC(NULL);
    int bits = GetDeviceCaps(dc, BITSPIXEL) * GetDeviceCaps(dc, PLANES), i;
    ReleaseDC(NULL, dc);
    if (bits > 8) return NULL;
    lp.ver = 0x300; lp.n = IMG_CUBE_COLORS;
    for (i = 0; i < IMG_CUBE_COLORS; i++) {
        img_cube_rgb(i, &lp.e[i].peRed, &lp.e[i].peGreen, &lp.e[i].peBlue);
        lp.e[i].peFlags = 0;
    }
    return CreatePalette((LOGPALETTE *)&lp);
}

void img_draw(HDC dc, int x, int y, const sb_image *img)
{
    struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bi;
    int i;
    if (!img->bits) return;
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof(BITMAPINFOHEADER);
    bi.h.biWidth = img->w; bi.h.biHeight = img->h;           /* positive = bottom-up */
    bi.h.biPlanes = 1; bi.h.biBitCount = (WORD)img->bpp; bi.h.biCompression = BI_RGB;
    if (img->bpp == 8) {
        bi.h.biClrUsed = IMG_CUBE_COLORS;
        for (i = 0; i < IMG_CUBE_COLORS; i++)
            img_cube_rgb(i, &bi.pal[i].rgbRed, &bi.pal[i].rgbGreen, &bi.pal[i].rgbBlue);
    }
    SetDIBitsToDevice(dc, x, y, (DWORD)img->w, (DWORD)img->h, 0, 0, 0, (UINT)img->h,
                      img->bits, (BITMAPINFO *)&bi, DIB_RGB_COLORS);
}

void img_draw_scaled(HDC dc, int x, int y, int w, int h, const sb_image *img)
{
    struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bi;
    int i, old;
    if (!img->bits) return;
    if (w == img->w && h == img->h) { img_draw(dc, x, y, img); return; }
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof(BITMAPINFOHEADER);
    bi.h.biWidth = img->w; bi.h.biHeight = img->h;
    bi.h.biPlanes = 1; bi.h.biBitCount = (WORD)img->bpp; bi.h.biCompression = BI_RGB;
    if (img->bpp == 8) {
        bi.h.biClrUsed = IMG_CUBE_COLORS;
        for (i = 0; i < IMG_CUBE_COLORS; i++)
            img_cube_rgb(i, &bi.pal[i].rgbRed, &bi.pal[i].rgbGreen, &bi.pal[i].rgbBlue);
    }
    old = SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, x, y, w, h, 0, 0, img->w, img->h, img->bits, (BITMAPINFO *)&bi, DIB_RGB_COLORS, SRCCOPY);
    SetStretchBltMode(dc, old);
}
#endif
