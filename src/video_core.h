/*
 * video_core.h - NotZilla Video: portable part of the YouTube player
 *
 * MP4 or fragmented MP4 -> H.264 (Baseline: h264bsd, Main/High: OpenH264)
 * + AAC-LC (PacketVideo, fixed point)
 * -> small 8-bit frames (1-bit dithered / grey / 6x6x6 colour cube) at a
 * fixed frame rate + 22050 Hz mono 16-bit PCM. No Win32 here: the player
 * (video_win.c) supplies the file reader and the frame / audio sinks, and
 * the host tests drive the same code on Linux.
 */
#ifndef SB_VIDEO_CORE_H
#define SB_VIDEO_CORE_H

#include <stddef.h>
#include <stdint.h>

#define VC_AUDIO_RATE 22050

enum { VC_MODE_1BIT = 0, VC_MODE_GRAY = 1, VC_MODE_CUBE = 2,
       VC_MODE_YUY2 = 3 };   /* packed YUY2 (2 bytes/pixel) for a DirectDraw overlay */
#define VC_BPP(mode) ((mode) == VC_MODE_YUY2 ? 2 : 1)

/* read exactly size bytes at offset; 0 = ok (may block until downloaded) */
typedef int  (*vc_read_fn)(int64_t offset, void *buf, size_t size, void *token);
/* one output frame: w*h palette indices, or w*h*2 bytes YUY2 (row 0 = top), frame number k */
typedef int  (*vc_frame_fn)(void *user, const uint8_t *pix, unsigned k);
/* mono PCM at VC_AUDIO_RATE */
typedef int  (*vc_audio_fn)(void *user, const int16_t *pcm, unsigned n);

typedef struct vc_session vc_session;

typedef struct {
    int      out_w, out_h;      /* 120x90 .. 320x240 */
    int      mode;              /* VC_MODE_* */
    int      fps;               /* 6 / 10 / 12 / 15 */
    vc_read_fn  read;  void *read_token;
    vc_frame_fn frame; vc_audio_fn audio; void *user;
    int64_t  file_size;
    double   duration_hint;     /* seconds, from the web page (fragmented MP4 has none), 0 = unknown */
} vc_params;

typedef struct {
    int      src_w, src_h;      /* coded picture (after cropping) */
    double   duration;          /* seconds, 0 if unknown */
    int      has_audio, has_video;
    unsigned frames_out;        /* frames handed to the sink so far */
    double   media_time;        /* how far decoding got, seconds */
    char     error[160];        /* Italian message after a failure */
} vc_info;

/* parse the MP4 header (blocks until the 'moov' box has been read) */
vc_session *vc_open(const vc_params *p, vc_info *info);
/* decode the next sample: 1 = more to do, 0 = finished, -1 = error (info->error) */
int  vc_step(vc_session *s, vc_info *info);
void vc_close(vc_session *s);

/* palette of a mode: 256 RGB triplets (unused entries black); returns colours used */
int  vc_palette(int mode, uint8_t rgb[256][3]);

/* ---- YouTube helpers ---- */
/* video id from a youtube.com / youtu.be / invidious URL or a bare 11-char id; 1 if found */
int  yt_video_id(const char *url, char id[16]);
/* stream URL (itag 18: 360p MP4 H.264 Baseline + AAC) from an Invidious
 * /api/v1/videos/<id> or Piped /streams/<id> JSON answer; relative URLs
 * are made absolute with base (the instance, "https://host"). 1 if found */
/* InnerTube player response (direct, ANDROID_VR client): itag 18 URL */
int  yt_pick_innertube(const char *json, size_t len, char *url, size_t cap,
                       char *title, size_t tcap, char *err, size_t ecap);
void yt_innertube_summary(const char *json, size_t len, char *out, size_t cap);
int  yt_pick_stream(const char *json, size_t len, const char *base,
                    char *url, size_t cap, char *title, size_t tcap);

#endif
