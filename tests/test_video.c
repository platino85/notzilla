/* test_video.c - host tests for the NotZilla Video pipeline (video_core.c) */
#include "../src/video_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { unsigned char *d; long n; long reads; } mem_file;

static int rd(int64_t off, void *buf, size_t size, void *tok)
{
    mem_file *f = (mem_file *)tok;
    f->reads++;
    if (off < 0 || off + (int64_t)size > f->n) return 1;
    memcpy(buf, f->d + off, size);
    return 0;
}

typedef struct { unsigned fps, frames, last_k, order_ok; unsigned long samples; long sum_abs; unsigned char first[320 * 240], mid[320 * 240]; int w, h; } sink;

static int on_frame(void *u, const uint8_t *pix, unsigned k)
{
    sink *s = (sink *)u;
    if (k != s->frames) s->order_ok = 0;
    if (k == 0) memcpy(s->first, pix, (size_t)s->w * s->h);
    if (k == s->fps) memcpy(s->mid, pix, (size_t)s->w * s->h);         /* 1 second in */
    s->frames++; s->last_k = k;
    return 0;
}

static int on_audio(void *u, const int16_t *pcm, unsigned n)
{
    sink *s = (sink *)u;
    unsigned i;
    for (i = 0; i < n; i++) s->sum_abs += abs(pcm[i]);
    s->samples += n;
    return 0;
}

static mem_file load(const char *path)
{
    mem_file f = { 0, 0, 0 };
    FILE *fp = fopen(path, "rb");
    if (!fp) { printf("missing %s\n", path); exit(1); }
    fseek(fp, 0, SEEK_END); f.n = ftell(fp); fseek(fp, 0, SEEK_SET);
    f.d = malloc((size_t)f.n);
    if (fread(f.d, 1, (size_t)f.n, fp) != (size_t)f.n) exit(1);
    fclose(fp);
    return f;
}

static void run(const char *path, int w, int h, int mode, int fps)
{
    mem_file f = load(path);
    vc_params p;
    vc_info info;
    vc_session *s;
    sink *k = calloc(1, sizeof *k);
    int r, steps = 0, x, y, black_rows = 0, distinct = 0;
    unsigned char seen[256] = { 0 };
    memset(&p, 0, sizeof p);
    k->w = w; k->h = h; k->order_ok = 1; k->fps = (unsigned)fps;
    p.out_w = w; p.out_h = h; p.mode = mode; p.fps = fps;
    p.read = rd; p.read_token = &f; p.frame = on_frame; p.audio = on_audio; p.user = k; p.file_size = f.n;
    p.duration_hint = 2.0;                               /* fragmented MP4 has no duration in the moov */
    s = vc_open(&p, &info);
    CHECK(s != NULL, "open %s: %s", path, info.error);
    if (!s) { free(f.d); free(k); return; }
    CHECK(info.src_w == 640 && info.src_h == 360, "size %dx%d", info.src_w, info.src_h);
    CHECK(info.has_audio && info.has_video, "tracks a=%d v=%d", info.has_audio, info.has_video);
    CHECK(info.duration > 1.9 && info.duration < 2.2, "duration %f", info.duration);
    while ((r = vc_step(s, &info)) == 1) steps++;
    CHECK(r == 0, "step error: %s", info.error);
    printf("  %s %dx%d mode %d %d fps: %u frames, %lu samples, %d steps, %ld reads\n",
           path, w, h, mode, fps, k->frames, k->samples, steps, f.reads);
    CHECK(k->order_ok, "frames out of order");
    CHECK(k->frames >= (unsigned)(2 * fps) - 1 && k->frames <= (unsigned)(2 * fps) + 1, "frames %u for %d fps", k->frames, fps);
    CHECK(k->samples > 2 * 22050 * 9 / 10 && k->samples < 2 * 22050 * 11 / 10, "samples %lu", k->samples);
    CHECK(k->sum_abs / (long)(k->samples ? k->samples : 1) > 500, "audio is silent (avg %ld)", k->sum_abs / (long)(k->samples ? k->samples : 1));
    /* 16:9 into 4:3: black bars at top and bottom, picture in between */
    for (y = 0; y < h; y++) {
        int nz = 0;
        for (x = 0; x < w; x++) if (k->mid[y * w + x]) nz = 1;
        if (!nz) black_rows++;
    }
    CHECK(black_rows >= h / 8 - 1 && black_rows <= h / 4 + 2, "letterbox rows %d of %d", black_rows, h);
    for (x = 0; x < w * h; x++) if (!seen[k->mid[x]]) { seen[k->mid[x]] = 1; distinct++; }
    if (mode == VC_MODE_1BIT) CHECK(distinct == 2, "1-bit uses %d values", distinct);
    else if (mode == VC_MODE_CUBE) { CHECK(distinct > 12, "colour frame has only %d colours", distinct); for (x = 0; x < w * h; x++) CHECK(k->mid[x] < 216, "index %d", k->mid[x]); }
    else CHECK(distinct > 20, "grey frame has only %d levels", distinct);
    CHECK(memcmp(k->first, k->mid, (size_t)w * h) != 0, "picture does not change (testsrc moves)");
    if (getenv("VC_DUMP")) {                             /* look at it: PPM of the 1 s frame */
        char name[64];
        uint8_t pal[256][3];
        FILE *o;
        sprintf(name, "/tmp/vc_%dx%d_m%d.ppm", w, h, mode);
        vc_palette(mode, pal);
        if ((o = fopen(name, "wb")) != NULL) {
            fprintf(o, "P6 %d %d 255\n", w, h);
            for (x = 0; x < w * h; x++) fwrite(pal[k->mid[x]], 1, 3, o);
            fclose(o);
        }
    }
    vc_close(s);
    free(f.d); free(k);
}

/* YUY2 (DirectDraw overlay): 2 bytes per pixel, black bars Y=16, picture varies */
static unsigned yuy_frames;
static int yuy_ok = 1, yuy_var;
static int on_yuy(void *u, const uint8_t *p, unsigned k)
{
    int w = 320, h = 240, x, lo = 255, hi = 0;
    (void)u;
    if (k != yuy_frames) yuy_ok = 0;
    yuy_frames++;
    if (p[0] != 16 || p[1] != 128 || p[3] != 128) yuy_ok = 0;            /* top bar */
    for (x = 0; x < w * 2; x += 2) { int v = p[(h / 2) * w * 2 + x]; if (v < lo) lo = v; if (v > hi) hi = v; }
    if (hi - lo > 40) yuy_var = 1;
    return 0;
}

static void run_yuy2(void)
{
    mem_file f = load("tests/data/yt18.mp4");
    vc_params p;
    vc_info info;
    vc_session *s;
    memset(&p, 0, sizeof p);
    p.out_w = 320; p.out_h = 240; p.mode = VC_MODE_YUY2; p.fps = 12;
    p.read = rd; p.read_token = &f; p.frame = on_yuy; p.file_size = f.n;
    s = vc_open(&p, &info);
    CHECK(s != NULL, "yuy2 open: %s", info.error);
    if (s) { while (vc_step(s, &info) == 1) ; vc_close(s); }
    printf("  YUY2 320x240: %u frames\n", yuy_frames);
    CHECK(yuy_ok && yuy_frames >= 23 && yuy_frames <= 25, "yuy2 frames %u ok %d", yuy_frames, yuy_ok);
    CHECK(yuy_var, "yuy2 picture is flat");
    free(f.d);
}

int main(void)
{
    char id[16], url[2048], title[200];
    uint8_t pal[256][3];

    run("tests/data/yt18.mp4", 160, 120, VC_MODE_CUBE, 12);
    run("tests/data/yt18.mp4", 120, 90, VC_MODE_1BIT, 6);
    run("tests/data/yt18.mp4", 320, 240, VC_MODE_GRAY, 15);
    run("tests/data/yt18.mp4", 240, 180, VC_MODE_CUBE, 10);
    run_yuy2();

    /* High profile with B frames in a fragmented MP4 (PeerTube / HLS style): OpenH264 + our fMP4 reader */
    run("tests/data/high_frag.mp4", 160, 120, VC_MODE_CUBE, 12);
    run("tests/data/high_frag.mp4", 320, 240, VC_MODE_GRAY, 15);
    {   /* Main profile (ordinary MP4, no audio): decoded by OpenH264 */
        mem_file f = load("tests/data/main.mp4");
        vc_params p; vc_info info; vc_session *s; int r;
        sink *k = calloc(1, sizeof *k);
        k->w = 160; k->h = 120; k->order_ok = 1; k->fps = 12;
        memset(&p, 0, sizeof p);
        p.out_w = 160; p.out_h = 120; p.mode = 2; p.fps = 12; p.read = rd; p.read_token = &f; p.file_size = f.n;
        p.frame = on_frame; p.audio = on_audio; p.user = k;
        s = vc_open(&p, &info);
        CHECK(s != NULL, "main profile: %s", info.error);
        while (s && (r = vc_step(s, &info)) == 1) ;
        CHECK(s && r == 0 && k->frames >= 5 && k->order_ok, "main profile: r=%d frames %u", r, k->frames);
        CHECK(info.src_w == 320 && info.src_h == 180, "main size %dx%d", info.src_w, info.src_h);
        printf("  main.mp4 (Main profile): %u frames\n", k->frames);
        vc_close(s);
        free(f.d); free(k);
    }
    {   /* truncated file: error, no crash */
        mem_file f = load("tests/data/yt18.mp4");
        vc_params p; vc_info info; vc_session *s; int r;
        sink k; memset(&k, 0, sizeof k); k.w = 160; k.h = 120;
        memset(&p, 0, sizeof p);
        p.out_w = 160; p.out_h = 120; p.mode = 2; p.fps = 12; p.read = rd; p.read_token = &f; p.file_size = f.n;
        p.frame = on_frame; p.audio = on_audio; p.user = &k;
        s = vc_open(&p, &info);
        CHECK(s != NULL, "open for truncation");
        f.n = f.n * 2 / 3;
        while (s && (r = vc_step(s, &info)) == 1) ;
        CHECK(s && r == -1 && info.error[0], "truncated: r=%d", r);
        vc_close(s);
        free(f.d);
    }
    {   /* fragmented file cut short (download stopped): ends where the data ends, no crash */
        mem_file f = load("tests/data/high_frag.mp4");
        vc_params p; vc_info info; vc_session *s; int r = 1;
        sink *k = calloc(1, sizeof *k);
        k->w = 160; k->h = 120; k->order_ok = 1; k->fps = 12;
        memset(&p, 0, sizeof p);
        p.out_w = 160; p.out_h = 120; p.mode = 2; p.fps = 12; p.read = rd; p.read_token = &f; p.file_size = f.n;
        p.frame = on_frame; p.audio = on_audio; p.user = k;
        s = vc_open(&p, &info);
        CHECK(s != NULL, "open fragmented for truncation: %s", info.error);
        f.n = f.n / 2;
        while (s && (r = vc_step(s, &info)) == 1) ;
        CHECK(s && r >= -1 && k->frames > 0 && k->frames < 24, "fragmented cut: r=%d frames %u", r, k->frames);
        vc_close(s);
        free(f.d); free(k);
    }

    CHECK(vc_palette(VC_MODE_CUBE, pal) == 216 && pal[215][0] == 255 && pal[0][2] == 0, "cube palette");
    CHECK(vc_palette(VC_MODE_1BIT, pal) == 2 && pal[1][1] == 255, "1-bit palette");

    CHECK(yt_video_id("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=10", id) && !strcmp(id, "dQw4w9WgXcQ"), "watch");
    CHECK(yt_video_id("https://youtu.be/dQw4w9WgXcQ?si=x", id) && !strcmp(id, "dQw4w9WgXcQ"), "youtu.be");
    CHECK(yt_video_id("https://m.youtube.com/shorts/abcdefghijk", id) && !strcmp(id, "abcdefghijk"), "shorts");
    CHECK(yt_video_id("dQw4w9WgXcQ", id), "bare id");
    CHECK(yt_video_id("yt:dQw4w9WgXcQ", id), "yt: prefix");
    CHECK(yt_video_id("nzvideo:dQw4w9WgXcQ", id) && !strcmp(id, "dQw4w9WgXcQ"), "nzvideo: link");
    CHECK(!yt_video_id("https://example.com/watch?v=short", id), "bad id");
    CHECK(!yt_video_id("hello world", id), "words");

    {
        static const char inv[] =
            "{\"title\":\"Prova \\u00e8 video\",\"formatStreams\":["
            "{\"url\":\"https://x.googlevideo.com/a?itag=22\",\"itag\":\"22\",\"type\":\"video/mp4; codecs=\\\"avc1.64001F\\\"\"},"
            "{\"url\":\"/latest_version?id=abc&itag=18&local=true\",\"itag\":\"18\",\"type\":\"video/mp4\"}]}";
        CHECK(yt_pick_stream(inv, sizeof inv - 1, "https://inv.example/", url, sizeof url, title, sizeof title), "invidious");
        CHECK(!strcmp(url, "https://inv.example/latest_version?id=abc&itag=18&local=true"), "inv url %s", url);
        CHECK(!strcmp(title, "Prova \xC3\xA8 video"), "title %s", title);
    }
    {
        static const char piped[] =
            "{\"title\":\"T\",\"videoStreams\":["
            "{\"url\":\"https://p.example/v1\",\"format\":\"WEBM\",\"videoOnly\":true,\"codec\":\"vp9\"},"
            "{\"url\":\"https://p.example/v2\",\"format\":\"MPEG_4\",\"videoOnly\":true,\"codec\":\"avc1.4d400c\"},"
            "{\"url\":\"https://p.example/v18\",\"format\":\"MPEG_4\",\"videoOnly\":false,\"codec\":\"avc1.42001E\",\"quality\":\"360p\"}]}";
        CHECK(yt_pick_stream(piped, sizeof piped - 1, "https://api.p.example", url, sizeof url, title, sizeof title), "piped");
        CHECK(!strcmp(url, "https://p.example/v18"), "piped url %s", url);
    }
    {
        static const char none[] = "{\"error\":\"This video is unavailable\"}";
        CHECK(!yt_pick_stream(none, sizeof none - 1, "https://x", url, sizeof url, title, sizeof title), "no stream");
    }

    printf(fails ? "%d FAILURES\n" : "ALL OK\n", fails);
    return fails != 0;
}
