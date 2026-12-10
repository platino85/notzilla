/*
 * video_core.c - NotZilla Video decoding pipeline (portable C99)
 *
 * MP4 demux: minimp4 (CC0), plus our own reader for fragmented MP4
 * (moof/traf/trun: PeerTube, HLS fMP4). H.264 Baseline: h264bsd
 * (Apache 2.0 / MIT); Main/High (CABAC, B frames): OpenH264 (BSD, C++
 * without exceptions, no assembly). AAC-LC: PacketVideo fixed-point
 * decoder from Android (Apache 2.0). No SSE.
 *
 * Output is written at a fixed frame rate: frame k shows the picture whose
 * time interval contains k / fps, so a 30 fps source at 12 fps decodes
 * every picture (H.264 P frames depend on each other) but converts and
 * stores only the ones that are shown.
 */
#include "video_core.h"
#include "json.h"
#include "compat.h"
#include <stdlib.h>
#include <string.h>

#define MINIMP4_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "../vendor/minimp4/minimp4.h"
#pragma GCC diagnostic pop
#include "../vendor/h264bsd/h264bsd_decoder.h"
#include "../vendor/pvaac/pv_c_compat.h"
#include "../vendor/pvaac/pvmp4audiodecoder_api.h"
#include "vc_openh264.h"

#define VC_MAX_SAMPLE (2u * 1024u * 1024u)       /* one coded frame, safety cap */
#define PTS_RING 64
#define FR_TRACKS 8                              /* fragmented MP4: tracks we know about */
#define FR_MAX_BOX (4u * 1024u * 1024u)          /* moov / moof read into memory, cap */

/* one sample, times in seconds */
typedef struct { int64_t off; uint32_t size; int sync; double dts, pts, dur; } vsamp;

/* fragmented MP4: samples of one track, read moof by moof (consumed ones are dropped) */
typedef struct {
    uint32_t id;                              /* track_ID (tkhd) */
    uint32_t def_dur, def_size, def_flags;    /* trex */
    double   next_dts;                        /* in timescale units, when a traf has no tfdt */
    vsamp   *v;
    unsigned base, n, cap;                    /* v[0] is sample number base */
} fr_track;

/* a decoded picture: planes, strides and the visible rectangle */
typedef struct { const uint8_t *y, *u, *v; int ys, uvs, cx, cy, cw, ch; } vpic;

struct vc_session {
    vc_params   p;
    MP4D_demux_t mp4;
    int         mp4_open;
    int         vtr, atr;                 /* track numbers, -1 = none */
    unsigned    vnext, anext;
    unsigned    nal_len;                  /* AVCC length field size */
    storage_t  *dec;                      /* h264bsd (Baseline) */
    void       *oh;                       /* OpenH264 (Main/High), NULL = h264bsd */
    uint8_t    *au;   size_t aucap;       /* Annex B access unit for OpenH264 */
    double      vdur, oh_last;            /* picture duration, last picture shown */
    int         oh_flushed;
    /* fragmented MP4 */
    int         frag, frag_eof;
    int64_t     frag_pos;
    uint8_t    *mbuf; size_t mcap;        /* moov / moof */
    fr_track    ft[FR_TRACKS];
    void       *aac;                      /* PacketVideo decoder memory, NULL = no audio */
    tPVMP4AudioDecoderExternal pv;
    uint8_t    *buf;  size_t cap;         /* coded sample */
    uint8_t    *nal;  size_t ncap;        /* Annex B copy of one NAL */
    uint8_t    *frame;                    /* out_w * out_h */
    unsigned    next_k;
    double      pts_q[PTS_RING], dur_q[PTS_RING];
    unsigned    q_head, q_tail;
    double      last_pts, last_dur;
    int         crop, cx, cy, cw, ch;
    /* audio */
    int16_t     pcm[4096 * 2];            /* 2048 stereo frames + the SBR area the decoder wants */
    int16_t     mono[4096];
    uint32_t    rs_pos, rs_step;          /* 16.16 position / step in source samples */
    int         rs_rate;
    int16_t     rs_prev;
    int         audio_started;
    double      audio_written;            /* seconds sent to the sink */
    int         errors;
};

/* ---------------------------------------------------------------- */
/* Conversion                                                         */
/* ---------------------------------------------------------------- */
static const uint8_t bayer4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static int cube_level(int v, int t)                /* 0..255 -> 0..5, ordered dither */
{
    int lv = v / 51, rem = v - lv * 51;
    if (lv < 5 && rem * 16 > t * 51 + 25) lv++;
    return lv;
}

int vc_palette(int mode, uint8_t rgb[256][3])
{
    int i;
    memset(rgb, 0, 256 * 3);
    if (mode == VC_MODE_1BIT) { rgb[1][0] = rgb[1][1] = rgb[1][2] = 255; return 2; }
    if (mode == VC_MODE_GRAY) { for (i = 0; i < 256; i++) rgb[i][0] = rgb[i][1] = rgb[i][2] = (uint8_t)i; return 256; }
    for (i = 0; i < 216; i++) {                       /* same cube as image.c */
        rgb[i][0] = (uint8_t)((i / 36) * 51); rgb[i][1] = (uint8_t)(((i / 6) % 6) * 51); rgb[i][2] = (uint8_t)((i % 6) * 51);
    }
    return 216;
}

static void convert(vc_session *s, const vpic *pc)
{
    const uint8_t *Y = pc->y, *U = pc->u, *V = pc->v;
    int ow = s->p.out_w, oh = s->p.out_h, dw, dh, ox, oy, x, y;
    int cx = pc->cx, cy = pc->cy, cw = pc->cw, ch = pc->ch, W = pc->ys, UV = pc->uvs;
    /* letterbox: keep the picture's shape inside the 4:3 frame */
    if ((long)cw * oh > (long)ch * ow) { dw = ow; dh = (int)((long)ch * ow / cw); }
    else { dh = oh; dw = (int)((long)cw * oh / ch); }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    ox = (ow - dw) / 2; oy = (oh - dh) / 2;
    if (s->p.mode == VC_MODE_YUY2) {              /* no colour work: the video card does it */
        uint8_t *f = s->frame;
        size_t i, n = (size_t)ow * (size_t)oh / 2;
        ox &= ~1; dw &= ~1;
        for (i = 0; i < n; i++) { f[4 * i] = 16; f[4 * i + 1] = 128; f[4 * i + 2] = 16; f[4 * i + 3] = 128; }
        for (y = 0; y < dh; y++) {
            int sy = cy + (int)((long)y * ch / dh);
            uint8_t *d = f + ((size_t)(oy + y) * (size_t)ow + (size_t)ox) * 2;
            const uint8_t *yr = Y + (size_t)sy * (size_t)W;
            const uint8_t *ur = U + (size_t)(sy >> 1) * (size_t)UV, *vr = V + (size_t)(sy >> 1) * (size_t)UV;
            for (x = 0; x < dw; x += 2) {
                int sx0 = cx + (int)((long)x * cw / dw), sx1 = cx + (int)((long)(x + 1) * cw / dw);
                d[0] = yr[sx0]; d[1] = ur[sx0 >> 1]; d[2] = yr[sx1]; d[3] = vr[sx0 >> 1];
                d += 4;
            }
        }
        return;
    }
    memset(s->frame, 0, (size_t)ow * (size_t)oh);
    for (y = 0; y < dh; y++) {
        int sy = cy + (int)((long)y * ch / dh) ;
        uint8_t *d = s->frame + (size_t)(oy + y) * (size_t)ow + ox;
        const uint8_t *yr = Y + (size_t)sy * (size_t)W;
        const uint8_t *ur = U + (size_t)(sy >> 1) * (size_t)UV, *vr = V + (size_t)(sy >> 1) * (size_t)UV;
        for (x = 0; x < dw; x++) {
            int sx = cx + (int)((long)x * cw / dw);
            int t = bayer4[(oy + y) & 3][(ox + x) & 3];
            int c = (yr[sx] - 16) * 298;
            if (s->p.mode == VC_MODE_GRAY) d[x] = (uint8_t)clamp255((c + 128) >> 8);
            else if (s->p.mode == VC_MODE_1BIT) d[x] = clamp255((c + 128) >> 8) > t * 16 + 8;
            else {
                int u = ur[sx >> 1] - 128, v = vr[sx >> 1] - 128;
                int r = clamp255((c + 409 * v + 128) >> 8);
                int g = clamp255((c - 100 * u - 208 * v + 128) >> 8);
                int b = clamp255((c + 516 * u + 128) >> 8);
                d[x] = (uint8_t)(cube_level(r, t) * 36 + cube_level(g, t) * 6 + cube_level(b, t));
            }
        }
    }
}

/* picture shown from pts for dur seconds: emit the frames that fall inside */
static int emit_picture(vc_session *s, const vpic *pic, double pts, double dur)
{
    int converted = 0;
    double fps = (double)s->p.fps;
    if (dur <= 0) dur = 1.0 / 30;
    while ((double)s->next_k / fps < pts + dur) {
        if (!converted) { convert(s, pic); converted = 1; }
        if (s->p.frame && s->p.frame(s->p.user, s->frame, s->next_k)) return -1;
        s->next_k++;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Samples: minimp4 tables, or our own fragmented-MP4 reader          */
/* ---------------------------------------------------------------- */
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t rd64(const uint8_t *p) { return ((uint64_t)rd32(p) << 32) | rd32(p + 4); }
#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* next child box inside [p, e): type, payload and payload size; NULL at the end */
static const uint8_t *box_next(const uint8_t *p, const uint8_t *e, uint32_t *type, const uint8_t **pay, uint32_t *plen)
{
    uint64_t sz;
    unsigned h = 8;
    if (e - p < 8) return NULL;
    sz = rd32(p); *type = rd32(p + 4);
    if (sz == 1) { if (e - p < 16) return NULL; sz = rd64(p + 8); h = 16; }
    else if (sz == 0) sz = (uint64_t)(e - p);
    if (sz < h || sz > (uint64_t)(e - p)) return NULL;
    *pay = p + h; *plen = (uint32_t)(sz - h);
    return p + sz;
}

static int grow_mbuf(vc_session *s, size_t n)
{
    if (n > s->mcap) {
        uint8_t *nb = (uint8_t *)realloc(s->mbuf, n);
        if (!nb) return 0;
        s->mbuf = nb; s->mcap = n;
    }
    return 1;
}

static int track_slot(vc_session *s, uint32_t id)
{
    int i;
    for (i = 0; i < (int)s->mp4.track_count && i < FR_TRACKS; i++) if (s->ft[i].id == id) return i;
    return -1;
}

static int fr_push(vc_session *s, int tr, const vsamp *v)
{
    fr_track *f = &s->ft[tr];
    unsigned used = tr == s->vtr ? s->vnext : s->anext;
    if (used > f->base + 512) {                         /* drop what has been decoded */
        unsigned drop = used - f->base;
        if (drop > f->n) drop = f->n;
        memmove(f->v, f->v + drop, (f->n - drop) * sizeof *f->v);
        f->n -= drop; f->base += drop;
    }
    if (f->n == f->cap) {
        unsigned nc = f->cap ? f->cap * 2 : 256;
        vsamp *nv;
        if (nc > 262144) return 0;
        nv = (vsamp *)realloc(f->v, nc * sizeof *nv);
        if (!nv) return 0;
        f->v = nv; f->cap = nc;
    }
    f->v[f->n++] = *v;
    return 1;
}

/* one traf of a moof starting at file offset moof */
static void parse_traf(vc_session *s, const uint8_t *p, const uint8_t *e, int64_t moof)
{
    const uint8_t *pay, *q = p;
    uint32_t type, plen, flags;
    int tr = -1;
    fr_track *f = NULL;
    int64_t base = moof, data = -1;
    uint32_t ddur = 0, dsize = 0, dflags = 0;
    double dts = 0, ts = 1;
    int have_dts = 0;
    while ((q = box_next(q, e, &type, &pay, &plen)) != NULL) {
        if (type == FOURCC('t', 'f', 'h', 'd') && plen >= 8) {
            const uint8_t *r = pay + 8;
            flags = rd32(pay) & 0xFFFFFF;
            tr = track_slot(s, rd32(pay + 4));
            if (tr < 0 || (tr != s->vtr && tr != s->atr)) return;            /* a track we don't play */
            f = &s->ft[tr];
            ddur = f->def_dur; dsize = f->def_size; dflags = f->def_flags;
            ts = s->mp4.track[tr].timescale ? (double)s->mp4.track[tr].timescale : 90000.0;
            if ((flags & 0x1) && r + 8 <= pay + plen) { base = (int64_t)rd64(r); r += 8; }
            if (flags & 0x2) r += 4;
            if ((flags & 0x8) && r + 4 <= pay + plen) { ddur = rd32(r); r += 4; }
            if ((flags & 0x10) && r + 4 <= pay + plen) { dsize = rd32(r); r += 4; }
            if ((flags & 0x20) && r + 4 <= pay + plen) { dflags = rd32(r); r += 4; }
        } else if (type == FOURCC('t', 'f', 'd', 't') && f && plen >= 8) {
            dts = (pay[0] == 1 && plen >= 12) ? (double)rd64(pay + 4) : (double)rd32(pay + 4);
            have_dts = 1;
        } else if (type == FOURCC('t', 'r', 'u', 'n') && f && plen >= 8) {
            int ver = pay[0];
            uint32_t n = rd32(pay + 4), i, first = 0;
            const uint8_t *r = pay + 8, *re = pay + plen;
            int has_first = 0;
            flags = rd32(pay) & 0xFFFFFF;
            if (!have_dts) { dts = f->next_dts; have_dts = 1; }
            if (flags & 0x1) { if (r + 4 > re) return; data = base + (int32_t)rd32(r); r += 4; }
            else if (data < 0) data = base;
            if (flags & 0x4) { if (r + 4 > re) return; first = rd32(r); has_first = 1; r += 4; }
            for (i = 0; i < n; i++) {
                vsamp v;
                uint32_t dur = ddur, size = dsize, sf = (i == 0 && has_first) ? first : dflags;
                double cto = 0;
                if (flags & 0x100) { if (r + 4 > re) return; dur = rd32(r); r += 4; }
                if (flags & 0x200) { if (r + 4 > re) return; size = rd32(r); r += 4; }
                if (flags & 0x400) { if (r + 4 > re) return; if (!(i == 0 && has_first)) sf = rd32(r); r += 4; }
                if (flags & 0x800) { if (r + 4 > re) return; cto = ver ? (double)(int32_t)rd32(r) : (double)rd32(r); r += 4; }
                v.off = data; v.size = size; v.sync = !((sf >> 16) & 1);
                v.dts = dts / ts; v.pts = (dts + cto) / ts; v.dur = (double)dur / ts;
                if (!fr_push(s, tr, &v)) return;
                data += size; dts += dur;
            }
            f->next_dts = dts;
        }
    }
}

/* read boxes after the moov until the next moof; 1 = samples added, 0 = end of file */
static int frag_more(vc_session *s)
{
    uint8_t h[16];
    while (!s->frag_eof) {
        uint64_t sz;
        uint32_t type, hl = 8;
        if (s->frag_pos + 8 > s->p.file_size || s->p.read(s->frag_pos, h, 8, s->p.read_token)) break;
        sz = rd32(h); type = rd32(h + 4);
        if (sz == 1) {
            if (s->p.read(s->frag_pos + 8, h + 8, 8, s->p.read_token)) break;
            sz = rd64(h + 8); hl = 16;
        } else if (sz == 0) sz = (uint64_t)(s->p.file_size - s->frag_pos);
        if (sz < hl) break;
        if (type == FOURCC('m', 'o', 'o', 'f')) {
            const uint8_t *q, *pay, *e;
            uint32_t t, plen;
            if (sz > FR_MAX_BOX || !grow_mbuf(s, (size_t)sz) ||
                s->p.read(s->frag_pos, s->mbuf, (size_t)sz, s->p.read_token)) break;
            q = s->mbuf + hl; e = s->mbuf + sz;
            while ((q = box_next(q, e, &t, &pay, &plen)) != NULL)
                if (t == FOURCC('t', 'r', 'a', 'f')) parse_traf(s, pay, pay + plen, s->frag_pos);
            s->frag_pos += (int64_t)sz;
            return 1;
        }
        s->frag_pos += (int64_t)sz;
    }
    s->frag_eof = 1;
    return 0;
}

/* sample idx of track tr; 0 = no such sample (end of the track) */
static int get_sample(vc_session *s, int tr, unsigned idx, vsamp *o)
{
    if (!s->frag) {
        unsigned bytes = 0, dts = 0, pts = 0, dur = 0;
        int sync = 0;
        double ts = s->mp4.track[tr].timescale ? (double)s->mp4.track[tr].timescale : (tr == s->vtr ? 90000.0 : 44100.0);
        if (idx >= s->mp4.track[tr].sample_count) return 0;
        o->off = (int64_t)MP4D_frame_offset(&s->mp4, (unsigned)tr, idx, &bytes, &dts, &pts, &dur, &sync);
        o->size = bytes; o->sync = sync;
        o->dts = (double)dts / ts; o->pts = (double)pts / ts; o->dur = (double)dur / ts;
        return 1;
    } else {
        fr_track *f = &s->ft[tr];
        while (idx >= f->base + f->n) if (!frag_more(s)) return 0;
        if (idx < f->base) return 0;
        *o = f->v[idx - f->base];
        return 1;
    }
}

/* top-level boxes up to the moov: fragmented file? (moov holds an mvex) */
static int probe_layout(vc_session *s, int64_t *moov_end)
{
    int64_t pos = 0;
    uint8_t h[16];
    *moov_end = 0;
    while (pos + 8 <= s->p.file_size && !s->p.read(pos, h, 8, s->p.read_token)) {
        uint64_t sz = rd32(h);
        uint32_t type = rd32(h + 4), hl = 8;
        if (sz == 1) { if (s->p.read(pos + 8, h + 8, 8, s->p.read_token)) return 0; sz = rd64(h + 8); hl = 16; }
        else if (sz == 0) sz = (uint64_t)(s->p.file_size - pos);
        if (sz < hl) return 0;
        if (type == FOURCC('m', 'o', 'o', 'v')) {
            const uint8_t *q, *pay, *e;
            uint32_t t, plen;
            int frag = 0;
            if (sz > FR_MAX_BOX) return 0;                       /* big sample tables: a normal MP4 */
            if (!grow_mbuf(s, (size_t)sz) || s->p.read(pos, s->mbuf, (size_t)sz, s->p.read_token)) return 0;
            e = s->mbuf + sz;
            for (q = s->mbuf + hl; (q = box_next(q, e, &t, &pay, &plen)) != NULL; )
                if (t == FOURCC('m', 'v', 'e', 'x')) frag = 1;
            if (!frag) return 0;
            *moov_end = pos + (int64_t)sz;
            return 1;
        }
        pos += (int64_t)sz;
    }
    return 0;
}

/* fragmented file: track ids (tkhd) and defaults (trex), from the moov still in mbuf */
static void frag_setup(vc_session *s)
{
    const uint8_t *q, *pay, *e = s->mbuf + rd32(s->mbuf), *q2, *p2;
    uint32_t t, plen, t2, l2;
    int k = 0;
    if (rd32(s->mbuf) == 1) e = s->mbuf + rd64(s->mbuf + 8);
    for (q = s->mbuf + (rd32(s->mbuf) == 1 ? 16 : 8); (q = box_next(q, e, &t, &pay, &plen)) != NULL; ) {
        if (t == FOURCC('t', 'r', 'a', 'k') && k < FR_TRACKS) {
            for (q2 = pay; (q2 = box_next(q2, pay + plen, &t2, &p2, &l2)) != NULL; )
                if (t2 == FOURCC('t', 'k', 'h', 'd') && l2 >= 32) s->ft[k].id = p2[0] == 1 ? rd32(p2 + 20) : rd32(p2 + 12);
            k++;
        } else if (t == FOURCC('m', 'v', 'e', 'x')) {
            for (q2 = pay; (q2 = box_next(q2, pay + plen, &t2, &p2, &l2)) != NULL; )
                if (t2 == FOURCC('t', 'r', 'e', 'x') && l2 >= 24) {
                    int i;
                    for (i = 0; i < FR_TRACKS; i++)
                        if (s->ft[i].id == rd32(p2 + 4)) {
                            s->ft[i].def_dur = rd32(p2 + 12); s->ft[i].def_size = rd32(p2 + 16); s->ft[i].def_flags = rd32(p2 + 20);
                        }
                }
        }
    }
}

/* ---------------------------------------------------------------- */
/* OpenH264 (Main / High profile)                                     */
/* ---------------------------------------------------------------- */
static int oh_output(vc_session *s, const vc_oh_pic *op, vc_info *info)
{
    double pts = op->pts, dur = s->vdur > 0 ? s->vdur : 1.0 / 30;
    vpic vp;
    if (s->oh_last >= 0 && pts <= s->oh_last) pts = s->oh_last + dur;       /* keep pictures in order */
    s->oh_last = pts;
    vp.y = op->y; vp.u = op->u; vp.v = op->v; vp.ys = op->ys; vp.uvs = op->uvs;
    vp.cx = vp.cy = 0; vp.cw = op->w; vp.ch = op->h;
    if (!info->src_w) { info->src_w = vp.cw; info->src_h = vp.ch; }
    if (emit_picture(s, &vp, pts, dur)) return -1;
    info->media_time = pts + dur;
    return 0;
}

static int oh_decode(vc_session *s, const uint8_t *au, size_t n, double pts, vc_info *info)
{
    vc_oh_pic op;
    int got = vc_oh_decode(s->oh, au, n, pts, &op);
    if (op.damaged) s->errors++;                           /* concealed by the decoder */
    return got ? oh_output(s, &op, info) : 0;
}

/* end of the stream: the pictures still waiting for reordering */
static void oh_flush(vc_session *s, vc_info *info)
{
    int i;
    vc_oh_pic op;
    if (s->oh_flushed) return;
    s->oh_flushed = 1;
    for (i = 0; i < 64 && vc_oh_decode(s->oh, NULL, 0, 0, &op); i++)
        if (oh_output(s, &op, info)) break;
}

/* length-prefixed NALs of one sample -> Annex B access unit */
static int oh_sample(vc_session *s, const uint8_t *b, unsigned bytes, double pts, vc_info *info)
{
    size_t o = 0;
    unsigned i = 0;
    if ((size_t)bytes * 2 + 64 > s->aucap) {
        size_t nc = (size_t)bytes * 2 + 4096;
        uint8_t *nb = (uint8_t *)realloc(s->au, nc);
        if (!nb) return -1;
        s->au = nb; s->aucap = nc;
    }
    while (i + s->nal_len <= bytes) {
        unsigned n = 0, k;
        for (k = 0; k < s->nal_len; k++) n = (n << 8) | b[i + k];
        i += s->nal_len;
        if (n > bytes - i || o + n + 4 > s->aucap) break;
        s->au[o] = 0; s->au[o + 1] = 0; s->au[o + 2] = 0; s->au[o + 3] = 1;
        memcpy(s->au + o + 4, b + i, n);
        o += n + 4; i += n;
    }
    return o ? oh_decode(s, s->au, o, pts, info) : 0;
}

/* ---------------------------------------------------------------- */
/* Video                                                              */
/* ---------------------------------------------------------------- */
static int feed_nal(vc_session *s, const uint8_t *nal, size_t n, vc_info *info)
{
    uint8_t *p;
    u32 len, rd;
    int stall = 0;
    if (n + 4 > s->ncap) {
        size_t nc = n + 4 + 4096;
        uint8_t *nb = (uint8_t *)realloc(s->nal, nc);
        if (!nb) return -1;
        s->nal = nb; s->ncap = nc;
    }
    s->nal[0] = 0; s->nal[1] = 0; s->nal[2] = 0; s->nal[3] = 1;
    if (n) memcpy(s->nal + 4, nal, n);
    p = s->nal; len = (u32)(n + 4);
    while (len > 0) {
        u32 r = h264bsdDecode(s->dec, p, len, 0, &rd);
        if (r == H264BSD_HDRS_RDY) {
            u32 cf, l, w, t, h;
            h264bsdCroppingParams(s->dec, &cf, &l, &w, &t, &h);
            s->crop = cf != 0; s->cx = (int)l; s->cw = (int)w; s->cy = (int)t; s->ch = (int)h;
            info->src_w = cf ? (int)w : (int)h264bsdPicWidth(s->dec) * 16;
            info->src_h = cf ? (int)h : (int)h264bsdPicHeight(s->dec) * 16;
        } else if (r == H264BSD_PIC_RDY) {
            u32 id, idr, errmb;
            u8 *pic;
            while ((pic = h264bsdNextOutputPicture(s->dec, &id, &idr, &errmb)) != NULL) {
                double pts = s->last_pts + s->last_dur, dur = s->last_dur;
                if (s->q_head != s->q_tail) {
                    pts = s->pts_q[s->q_tail % PTS_RING]; dur = s->dur_q[s->q_tail % PTS_RING];
                    s->q_tail++;
                }
                s->last_pts = pts; s->last_dur = dur;
                {
                    int W = (int)h264bsdPicWidth(s->dec) * 16, H = (int)h264bsdPicHeight(s->dec) * 16;
                    vpic vp;
                    vp.y = pic; vp.u = pic + W * H; vp.v = vp.u + (W / 2) * (H / 2);
                    vp.ys = W; vp.uvs = W / 2;
                    vp.cx = s->crop ? s->cx : 0; vp.cy = s->crop ? s->cy : 0;
                    vp.cw = s->crop ? s->cw : W; vp.ch = s->crop ? s->ch : H;
                    if (vp.cw <= 0 || vp.ch <= 0 || vp.cx + vp.cw > W || vp.cy + vp.ch > H) { vp.cx = vp.cy = 0; vp.cw = W; vp.ch = H; }
                    if (emit_picture(s, &vp, pts, dur)) return -1;
                }
                info->media_time = pts + dur;
            }
        } else if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR || r == H264BSD_MEMALLOC_ERROR) {
            if (r == H264BSD_MEMALLOC_ERROR) {
                snprintf(info->error, sizeof info->error, "memoria insufficiente per decodificare il video");
                return -1;
            }
            s->errors++;                               /* damaged slice: skip it */
            break;
        }
        if (rd == 0 && ((r != H264BSD_PIC_RDY && r != H264BSD_HDRS_RDY) || ++stall > 8)) break;
        if (rd > len) rd = len;
        p += rd; len -= rd;
    }
    return 0;
}

static int read_sample(vc_session *s, int64_t off, unsigned n)
{
    if (n > VC_MAX_SAMPLE) return -1;
    if (n > s->cap) {
        uint8_t *nb = (uint8_t *)realloc(s->buf, n + 1024);
        if (!nb) return -1;
        s->buf = nb; s->cap = n + 1024;
    }
    return s->p.read(off, s->buf, n, s->p.read_token);
}

static int video_sample(vc_session *s, vc_info *info)
{
    unsigned bytes, i = 0;
    vsamp sm;
    if (!get_sample(s, s->vtr, s->vnext, &sm)) { s->vnext++; return 0; }
    s->vnext++;
    bytes = sm.size;
    if (!bytes) return 0;
    if (read_sample(s, sm.off, bytes)) {
        snprintf(info->error, sizeof info->error, "lettura del video interrotta");
        return -1;
    }
    if (sm.dur > 0 && sm.dur < 1.0) s->vdur = sm.dur;
    if (s->oh) return oh_sample(s, s->buf, bytes, sm.pts, info);
    s->pts_q[s->q_head % PTS_RING] = sm.pts;
    s->dur_q[s->q_head % PTS_RING] = sm.dur;
    s->q_head++;
    if (s->q_head - s->q_tail > PTS_RING) s->q_tail = s->q_head - PTS_RING;
    while (i + s->nal_len <= bytes) {
        unsigned n = 0, k;
        for (k = 0; k < s->nal_len; k++) n = (n << 8) | s->buf[i + k];
        i += s->nal_len;
        if (n > bytes - i) break;
        if (n && feed_nal(s, s->buf + i, n, info)) return -1;
        i += n;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Audio                                                              */
/* ---------------------------------------------------------------- */
static int put_silence(vc_session *s, double sec)
{
    unsigned n = (unsigned)(sec * VC_AUDIO_RATE);
    memset(s->mono, 0, sizeof s->mono);
    while (n) {
        unsigned k = n > 4096 ? 4096 : n;
        if (s->p.audio && s->p.audio(s->p.user, s->mono, k)) return -1;
        n -= k;
    }
    s->audio_written += sec;
    return 0;
}

static int audio_sample(vc_session *s, vc_info *info)
{
    unsigned bytes, n = 0, i;
    int left, err, ch, frames;
    unsigned char *in;
    vsamp sm;
    if (!get_sample(s, s->atr, s->anext, &sm)) { s->anext++; return 0; }
    s->anext++;
    bytes = sm.size;
    if (!bytes) return 0;
    if (read_sample(s, sm.off, bytes)) {
        snprintf(info->error, sizeof info->error, "lettura dell'audio interrotta");
        return -1;
    }
    if (!s->audio_started) {                    /* audio that starts late: silence first */
        double t0 = sm.pts;
        s->audio_started = 1;
        if (t0 > 0.01 && t0 < 5.0 && put_silence(s, t0)) return -1;
    }
    in = s->buf; left = (int)bytes;
    s->pv.pInputBuffer = in;
    s->pv.inputBufferCurrentLength = left;
    s->pv.inputBufferMaxLength = 0;
    s->pv.inputBufferUsedLength = 0;
    s->pv.remainderBits = 0;
    s->pv.pOutputBuffer = s->pcm;
    s->pv.pOutputBuffer_plus = &s->pcm[4096];
    s->pv.repositionFlag = false;
    err = PVMP4AudioDecodeFrame(&s->pv, s->aac);
    if (err != MP4AUDEC_SUCCESS) { s->errors++; return 0; }   /* skip a damaged frame */
    ch = s->pv.desiredChannels > 0 ? s->pv.desiredChannels : 1;
    frames = s->pv.frameLength * (s->pv.aacPlusEnabled ? s->pv.aacPlusUpsamplingFactor : 1);
    if (frames <= 0 || frames > 2048) return 0;
    if (s->pv.samplingRate > 0 && s->pv.samplingRate != s->rs_rate) {
        s->rs_rate = s->pv.samplingRate;
        s->rs_step = (uint32_t)(((uint64_t)s->pv.samplingRate << 16) / VC_AUDIO_RATE);
        s->rs_pos = 0;
    }
    if (!s->rs_step) return 0;
    /* mono, then linear resampling to 22050 Hz */
    while ((s->rs_pos >> 16) < (uint32_t)frames) {
        int idx = (int)(s->rs_pos >> 16), fr = (int)(s->rs_pos & 0xFFFF), a, b, m;
        int32_t sa = 0, sb = 0;
        for (i = 0; i < (unsigned)ch; i++) {
            sb += s->pcm[idx * ch + (int)i];
            sa += idx ? s->pcm[(idx - 1) * ch + (int)i] : 0;
        }
        b = (int)(sb / ch);
        a = idx ? (int)(sa / ch) : s->rs_prev;
        m = a + (int)(((int32_t)(b - a) * fr) >> 16);
        s->mono[n++] = (int16_t)m;
        s->rs_pos += s->rs_step;
        if (n == 4096) {
            if (s->p.audio && s->p.audio(s->p.user, s->mono, n)) return -1;
            s->audio_written += (double)n / VC_AUDIO_RATE;
            n = 0;
        }
    }
    {
        int32_t last = 0;
        for (i = 0; i < (unsigned)ch; i++) last += s->pcm[(frames - 1) * ch + (int)i];
        s->rs_prev = (int16_t)(last / ch);
    }
    s->rs_pos -= (uint32_t)frames << 16;
    if (n) {
        if (s->p.audio && s->p.audio(s->p.user, s->mono, n)) return -1;
        s->audio_written += (double)n / VC_AUDIO_RATE;
    }
    return 0;
}

static int audio_setup(vc_session *s, vc_info *info)
{
    const MP4D_track_t *t = &s->mp4.track[s->atr];
    int obj = 2;
    if (!t->dsi || t->dsi_bytes < 2) return 0;
    obj = t->dsi[0] >> 3;
    if (obj != 2 && obj != 5 && obj != 29) return 0;    /* AAC-LC (+SBR/PS signalled) only */
    s->aac = malloc(PVMP4AudioDecoderGetMemRequirements());
    if (!s->aac) return 0;
    memset(&s->pv, 0, sizeof s->pv);
    s->pv.outputFormat = OUTPUTFORMAT_16PCM_INTERLEAVED;
    s->pv.aacPlusEnabled = 0;                 /* plain AAC-LC: half the CPU on a Pentium II */
    s->pv.desiredChannels = 2;
    if (PVMP4AudioDecoderInitLibrary(&s->pv, s->aac)) { free(s->aac); s->aac = NULL; return 0; }
    s->pv.pInputBuffer = (UChar *)t->dsi;     /* AudioSpecificConfig */
    s->pv.inputBufferCurrentLength = (Int)t->dsi_bytes;
    s->pv.inputBufferMaxLength = 0;
    if (PVMP4AudioDecoderConfig(&s->pv, s->aac) != MP4AUDEC_SUCCESS) { free(s->aac); s->aac = NULL; return 0; }
    info->has_audio = 1;
    return 1;
}


/* ---------------------------------------------------------------- */
/* Session                                                            */
/* ---------------------------------------------------------------- */
vc_session *vc_open(const vc_params *p, vc_info *info)
{
    vc_session *s;
    unsigned i;
    memset(info, 0, sizeof *info);
    if (p->out_w < 16 || p->out_h < 16 || p->out_w > 640 || p->out_h > 480 || p->fps < 1 || p->fps > 30) {
        snprintf(info->error, sizeof info->error, "impostazioni del video non valide");
        return NULL;
    }
    s = (vc_session *)calloc(1, sizeof *s);
    if (!s) { snprintf(info->error, sizeof info->error, "memoria insufficiente"); return NULL; }
    s->p = *p;
    s->vtr = s->atr = -1;
    s->frame = (uint8_t *)malloc((size_t)p->out_w * (size_t)p->out_h * VC_BPP(p->mode));
    if (!s->frame) goto nomem;
    s->oh_last = -1;
    {   /* fragmented MP4 (PeerTube, HLS): minimp4 reads only up to the moov, we read the moofs */
        int64_t moov_end = 0;
        s->frag = probe_layout(s, &moov_end);
        if (s->frag) s->frag_pos = moov_end;
        if (MP4D_open(&s->mp4, p->read, p->read_token, s->frag ? moov_end : p->file_size) != 1) s->mp4_open = -1;
        if (s->frag && s->mp4_open == 0) frag_setup(s);
    }
    if (s->mp4_open < 0) {
        snprintf(info->error, sizeof info->error, "il file video non e' un MP4 leggibile");
        vc_close(s);
        return NULL;
    }
    s->mp4_open = 1;
    for (i = 0; i < s->mp4.track_count; i++) {
        const MP4D_track_t *t = &s->mp4.track[i];
        if (t->handler_type == MP4D_HANDLER_TYPE_VIDE && t->object_type_indication == MP4_OBJECT_TYPE_AVC && s->vtr < 0) s->vtr = (int)i;
        if (t->handler_type == MP4D_HANDLER_TYPE_SOUN && t->object_type_indication == MP4_OBJECT_TYPE_AUDIO_ISO_IEC_14496_3 && s->atr < 0) s->atr = (int)i;
    }
    if (s->vtr < 0) {
        snprintf(info->error, sizeof info->error, "nel file non c'e' video H.264");
        vc_close(s);
        return NULL;
    }
    {
        const MP4D_track_t *t = &s->mp4.track[s->vtr];
        int sz = 0, k;
        const void *ps;
        if (t->timescale) info->duration = ((double)t->duration_hi * 4294967296.0 + (double)t->duration_lo) / (double)t->timescale;
        if (info->duration <= 0 && p->duration_hint > 0) info->duration = p->duration_hint;   /* fMP4: not in the moov */
        s->nal_len = (unsigned)t->CodecDescription.avc1.lengthSizeMinusOne + 1;
        if (s->nal_len < 1 || s->nal_len > 4 || s->nal_len == 3) s->nal_len = 4;
        if (t->CodecDescription.avc1.AVCProfileIndication != 66) {
            /* Main / High (CABAC, B frames, 8x8): OpenH264; h264bsd stays for Baseline (YouTube itag 18) */
            size_t o = 0;
            if (!(s->oh = vc_oh_new())) goto nomem;
            s->aucap = 4096;
            if (!(s->au = (uint8_t *)malloc(s->aucap))) goto nomem;
            for (k = 0; (ps = MP4D_read_sps(&s->mp4, (unsigned)s->vtr, k, &sz)) != NULL; k++)
                if (sz > 0 && o + (size_t)sz + 4 <= s->aucap) { memcpy(s->au + o, "\0\0\0\1", 4); memcpy(s->au + o + 4, ps, (size_t)sz); o += (size_t)sz + 4; }
            for (k = 0; (ps = MP4D_read_pps(&s->mp4, (unsigned)s->vtr, k, &sz)) != NULL; k++)
                if (sz > 0 && o + (size_t)sz + 4 <= s->aucap) { memcpy(s->au + o, "\0\0\0\1", 4); memcpy(s->au + o + 4, ps, (size_t)sz); o += (size_t)sz + 4; }
            if (o && oh_decode(s, s->au, o, 0, info)) goto nomem;
        } else {
            s->dec = h264bsdAlloc();
            if (!s->dec || h264bsdInit(s->dec, 1) != 0) goto nomem;
            for (k = 0; (ps = MP4D_read_sps(&s->mp4, (unsigned)s->vtr, k, &sz)) != NULL; k++)
                if (feed_nal(s, (const uint8_t *)ps, (size_t)sz, info)) goto nomem;
            for (k = 0; (ps = MP4D_read_pps(&s->mp4, (unsigned)s->vtr, k, &sz)) != NULL; k++)
                if (feed_nal(s, (const uint8_t *)ps, (size_t)sz, info)) goto nomem;
        }
        info->has_video = 1;
        if (!info->src_w) { info->src_w = (int)t->SampleDescription.video.width; info->src_h = (int)t->SampleDescription.video.height; }
    }
    if (s->atr >= 0 && !audio_setup(s, info)) s->atr = -1;
    s->last_dur = 1.0 / 30;
    s->last_pts = -s->last_dur;
    return s;
nomem:
    snprintf(info->error, sizeof info->error, "memoria insufficiente per il video");
    vc_close(s);
    return NULL;
}

int vc_step(vc_session *s, vc_info *info)
{
    vsamp sv, sa;
    int vdone = s->vtr < 0 || !get_sample(s, s->vtr, s->vnext, &sv);
    int adone = s->atr < 0 || !get_sample(s, s->atr, s->anext, &sa);
    int r;
    if (vdone && adone) {
        if (s->oh) oh_flush(s, info);
        else if (s->vtr >= 0 && s->q_head != s->q_tail) {
            static const uint8_t eos[1] = { 0x0B };     /* end of stream: last picture out */
            feed_nal(s, eos, 1, info);
        }
        info->frames_out = s->next_k;
        return 0;
    }
    if (vdone) r = audio_sample(s, info);
    else if (adone) r = video_sample(s, info);
    else r = sa.dts <= sv.dts ? audio_sample(s, info) : video_sample(s, info);   /* the one further behind first */
    info->frames_out = s->next_k;
    return r < 0 ? -1 : 1;
}

void vc_close(vc_session *s)
{
    if (!s) return;
    if (s->dec) { h264bsdShutdown(s->dec); h264bsdFree(s->dec); }
    vc_oh_free(s->oh);
    {
        int i;
        for (i = 0; i < FR_TRACKS; i++) free(s->ft[i].v);
    }
    free(s->au); free(s->mbuf);
    free(s->aac);
    if (s->mp4_open > 0) MP4D_close(&s->mp4);
    free(s->buf); free(s->nal); free(s->frame);
    free(s);
}

/* ---------------------------------------------------------------- */
/* YouTube helpers                                                    */
/* ---------------------------------------------------------------- */
static int id_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static int take_id(const char *p, char id[16])
{
    int n = 0;
    while (id_char(p[n]) && n < 12) n++;
    if (n != 11) return 0;
    memcpy(id, p, 11); id[11] = 0;
    return 1;
}

int yt_video_id(const char *url, char id[16])
{
    static const char *const marks[] = { "youtu.be/", "/embed/", "/shorts/", "/live/", "/v/", "?v=", "&v=", "/watch/" };
    const char *p;
    size_t i;
    id[0] = 0;
    if (!url) return 0;
    while (*url == ' ') url++;
    if (strlen(url) == 11 && take_id(url, id)) return 1;
    if (!strncmp(url, "yt:", 3) && take_id(url + 3, id)) return 1;
    if (!strncmp(url, "nzvideo:", 8) && take_id(url + 8, id)) return 1;
    if (!strstr(url, "youtu") && !strstr(url, "/watch") && !strstr(url, "invidious") && !strstr(url, "piped")) return 0;
    for (i = 0; i < sizeof marks / sizeof marks[0]; i++)
        if ((p = strstr(url, marks[i])) != NULL && take_id(p + strlen(marks[i]), id)) return 1;
    return 0;
}

static int absolute(const char *u, const char *base, char *out, size_t cap)
{
    if (!strncmp(u, "http://", 7) || !strncmp(u, "https://", 8)) return snprintf(out, cap, "%s", u) > 0;
    if (u[0] == '/' && u[1] == '/') return snprintf(out, cap, "https:%s", u) > 0;
    if (u[0] == '/' && base && *base) {
        size_t n = strlen(base);
        while (n && base[n - 1] == '/') n--;
        return snprintf(out, cap, "%.*s%s", (int)n, base, u) > 0;
    }
    return 0;
}

int yt_pick_stream(const char *json, size_t len, const char *base,
                   char *url, size_t cap, char *title, size_t tcap)
{
    const char *e = json + len, *o = js_ws(json, e), *arr, *el, *v;
    char tmp[2048], buf[64];
    int i, found = 0;
    url[0] = 0;
    if (title && tcap) title[0] = 0;
    if (!o || o >= e || *o != '{') return 0;
    if (title && (v = js_get(o, e, "title")) != NULL) js_str(v, e, title, tcap);
    /* Invidious: formatStreams[] (audio + video together); itag 18 first */
    if ((arr = js_get(o, e, "formatStreams")) != NULL) {
        int pass;
        for (pass = 0; pass < 2 && !found; pass++)
            for (i = 0; (el = js_at(arr, e, i)) != NULL && !found; i++) {
                const char *u = js_get(el, e, "url");
                if (!u) continue;
                buf[0] = 0;
                if ((v = js_get(el, e, "itag")) != NULL) js_scalar(v, e, buf, sizeof buf);
                if (pass == 0 && strcmp(buf, "18")) continue;
                if (pass == 1) {
                    char ty[128] = "";
                    if ((v = js_get(el, e, "type")) != NULL) js_str(v, e, ty, sizeof ty);
                    if (!strstr(ty, "mp4") || !strstr(ty, "avc1.42")) continue;
                }
                if (js_str(u, e, tmp, sizeof tmp) > 0 && absolute(tmp, base, url, cap)) found = 1;
            }
    }
    /* Piped: videoStreams[] with videoOnly == false, MPEG_4 */
    if (!found && (arr = js_get(o, e, "videoStreams")) != NULL) {
        for (i = 0; (el = js_at(arr, e, i)) != NULL && !found; i++) {
            const char *u = js_get(el, e, "url");
            char fmt[32] = "", only[16] = "", codec[64] = "";
            if (!u) continue;
            if ((v = js_get(el, e, "videoOnly")) != NULL) js_scalar(v, e, only, sizeof only);
            if ((v = js_get(el, e, "format")) != NULL) js_str(v, e, fmt, sizeof fmt);
            if ((v = js_get(el, e, "codec")) != NULL) js_str(v, e, codec, sizeof codec);
            if (strcmp(only, "false") || strcmp(fmt, "MPEG_4")) continue;
            if (codec[0] && strncmp(codec, "avc1.42", 7)) continue;
            if (js_str(u, e, tmp, sizeof tmp) > 0 && absolute(tmp, base, url, cap)) found = 1;
        }
    }
    return found;
}

/* YouTube's own player API (InnerTube, ANDROID_VR client): streamingData.formats[]
 * with itag 18 and a plain "url" (no signatureCipher). 1 = found; else err says why. */
/* for NZVIDEO.LOG: which formats a player answer offers (itag:codec, u = plain url, c = ciphered) */
void yt_innertube_summary(const char *json, size_t len, char *out, size_t cap)
{
    static const char *const lists[2] = { "streamingData.formats", "streamingData.adaptiveFormats" };
    const char *e = json + len, *o = js_ws(json, e), *arr, *el, *v;
    size_t n = 0;
    int l, i;
    out[0] = 0;
    if (!o || o >= e || *o != '{') return;
    for (l = 0; l < 2; l++) {
        n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s", l ? " | adattivi:" : "progressivi:");
        arr = js_path(o, e, lists[l]);
        for (i = 0; arr && (el = js_at(arr, e, i)) != NULL && n + 40 < cap; i++) {
            char it[16] = "?", mt[80] = "", *c;
            if ((v = js_get(el, e, "itag")) != NULL) js_scalar(v, e, it, sizeof it);
            if ((v = js_get(el, e, "mimeType")) != NULL) js_str(v, e, mt, sizeof mt);
            c = strstr(mt, "codecs=\""); if (c) { char *q = strchr(c + 8, '"'); if (q) *q = 0; }
            n += (size_t)snprintf(out + n, cap - n, " %s:%.12s/%s", it, c ? c + 8 : mt,
                                  js_get(el, e, "url") ? "u" : (js_get(el, e, "signatureCipher") || js_get(el, e, "cipher")) ? "c" : "-");
        }
        if (n >= cap) { out[cap - 1] = 0; return; }
    }
    if (n + 20 < cap)
        snprintf(out + n, cap - n, " | hls:%s", js_path(o, e, "streamingData.hlsManifestUrl") ? "si" : "no");
}

int yt_pick_innertube(const char *json, size_t len, char *url, size_t cap,
                      char *title, size_t tcap, char *err, size_t ecap)
{
    const char *e = json + len, *o = js_ws(json, e), *v, *arr, *el;
    char st[64] = "", buf[64];
    int i;
    url[0] = 0;
    if (title && tcap) title[0] = 0;
    if (err && ecap) err[0] = 0;
    if (!o || o >= e || *o != '{') { if (err) snprintf(err, ecap, "risposta non JSON"); return 0; }
    if (title && (v = js_path(o, e, "videoDetails.title")) != NULL) js_str(v, e, title, tcap);
    if ((v = js_path(o, e, "playabilityStatus.status")) != NULL) js_str(v, e, st, sizeof st);
    if (st[0] && strcmp(st, "OK")) {
        char why[200] = "";
        if ((v = js_path(o, e, "playabilityStatus.reason")) != NULL) js_str(v, e, why, sizeof why);
        if (err) snprintf(err, ecap, "YouTube: %s%s%s", st, why[0] ? " - " : "", why);
        return 0;
    }
    arr = js_path(o, e, "streamingData.formats");
    for (i = 0; arr && (el = js_at(arr, e, i)) != NULL; i++) {
        const char *u = js_get(el, e, "url");
        buf[0] = 0;
        if ((v = js_get(el, e, "itag")) != NULL) js_scalar(v, e, buf, sizeof buf);
        if (strcmp(buf, "18") || !u) continue;
        if (js_str(u, e, url, cap) > 0 && !strncmp(url, "https://", 8)) return 1;
    }
    if (err) {
        int ciph = 0;
        for (i = 0; arr && (el = js_at(arr, e, i)) != NULL; i++)
            if (js_get(el, e, "signatureCipher") || js_get(el, e, "cipher")) ciph = 1;
        snprintf(err, ecap, ciph ? "YouTube ha dato solo flussi cifrati (servirebbe il JavaScript del lettore)"
                                 : "YouTube non ha dato il flusso 360p MP4 (itag 18) a questo client");
    }
    url[0] = 0;
    return 0;
}
