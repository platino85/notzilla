/* Host-side tests for image.c: limits, decode, 24/8 bpp conversion */
#include "../src/image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static uint8_t *slurp(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb"); uint8_t *b; long l;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    b = (uint8_t *)malloc((size_t)l); *n = fread(b, 1, (size_t)l, f); fclose(f); return b;
}
int main(int argc, char **argv)
{
    sb_image im; size_t n; uint8_t *d; int r;
    if (argc < 4) { printf("usage: test_image ok.jpg ok.png huge.png\n"); return 2; }
    d = slurp(argv[1], &n);
    r = img_decode(d, n, 24, &im); CHECK(r == 0 && im.w == 320 && im.h == 180 && im.bpp == 24);
    /* top-left pixel of the test image is pure red: last DIB row, BGR */
    if (!r) { uint8_t *p = im.bits + (size_t)(im.h - 1) * im.stride; CHECK(p[2] > 200 && p[1] < 60 && p[0] < 60); }
    img_free(&im);
    r = img_decode(d, n, 8, &im); CHECK(r == 0 && im.bpp == 8 && im.stride % 4 == 0);
    if (!r) { uint8_t *p = im.bits + (size_t)(im.h - 1) * im.stride; CHECK(p[0] == 5 * 36); } /* red in the cube */
    img_free(&im);
    CHECK(img_decode(d, 40, 24, &im) < 0);                    /* truncated */
    CHECK(img_decode(d, IMG_MAX_INPUT + 1, 24, &im) == IMG_E_TOOBIG_INPUT);
    free(d);
    d = slurp(argv[2], &n); r = img_decode(d, n, 24, &im); CHECK(r == 0); img_free(&im); free(d);
    d = slurp(argv[3], &n); r = img_decode(d, n, 24, &im);
    printf("huge: %s\n", img_error(r)); CHECK(r == IMG_E_TOOBIG_PIXELS); free(d);
    CHECK(img_decode((const uint8_t *)"not an image at all", 19, 24, &im) == IMG_E_FORMAT);
    d = slurp(argv[1], &n);                                       /* shrink to a column */
    r = img_decode_fit(d, n, 24, 100, &im);
    CHECK(r == 0 && im.w == 100 && im.h == 56);
    if (!r) { uint8_t *p = im.bits + (size_t)(im.h - 1) * im.stride; CHECK(p[2] > 150 && p[0] < 100); }
    img_free(&im);
    r = img_decode_fit(d, n, 8, 1000, &im); CHECK(r == 0 && im.w == 320);   /* never enlarged */
    img_free(&im); free(d);
    if (argc > 4) {                                               /* GIF, first frame */
        d = slurp(argv[4], &n); r = img_decode(d, n, 24, &im);
        CHECK(r == 0 && im.w == 40 && im.h == 20);
        if (!r) { uint8_t *p = im.bits + (size_t)(im.h - 1) * im.stride; CHECK(p[2] > 200 && p[0] < 60); }
        img_free(&im); free(d);
    }
    printf("%s (%d failures)\n", fails ? "FAILED" : "ALL OK", fails);
    return fails != 0;
}
