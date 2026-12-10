/* Host-side test for qr_render.c: prints the QR as text; scan it with a
 * phone pointed at the terminal, or run with --png to verify with zbarimg. */
#include "../src/qr_render.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static qr_code qr;
    const char *url = argc > 1 ? argv[1] : "https://www.youtube.com/watch?v=dQw4w9WgXcQ";
    int x, y, fails = 0;
    static char longurl[3000];

    if (!qr_make(&qr, url)) { printf("encode failed\n"); return 1; }
    printf("size %d modules, %d px at 4 px/module, fit(240)=%d\n",
           qr.size, qr_pixel_size(&qr, 4), qr_fit_module(&qr, 240));
    /* PBM output for decoding check */
    if (argc > 2) {
        FILE *f = fopen(argv[2], "wb"); int s = qr.size + 8, sc = 8, i, j;
        fprintf(f, "P1\n%d %d\n", s * sc, s * sc);
        for (y = 0; y < s * sc; y++) { for (x = 0; x < s * sc; x++) {
            i = x / sc - 4; j = y / sc - 4;
            fputs((i >= 0 && j >= 0 && i < qr.size && j < qr.size && qr_module(&qr, i, j)) ? "1" : "0", f); }
            fputc('\n', f); }
        fclose(f);
    }
    for (y = -1; y < qr.size + 1; y += 2) {
        for (x = -1; x < qr.size + 1; x++) {
            int t = (y >= 0) && qr_module(&qr, x, y), b = (y + 1 < qr.size) && qr_module(&qr, x, y + 1);
            fputs(t && b ? " " : t ? "\xE2\x96\x84" : b ? "\xE2\x96\x80" : "\xE2\x96\x88", stdout);
        }
        putchar('\n');
    }
    /* too-long input must fail cleanly, not overflow */
    memset(longurl, 'a', sizeof longurl - 1);
    if (qr_make(&qr, longurl)) { printf("FAIL: oversize accepted\n"); fails++; }
    if (qr.size != 0) fails++;
    printf("%s\n", fails ? "FAILED" : "ALL OK");
    return fails;
}
