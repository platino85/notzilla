/*
 * vc_openh264.c - NotZilla Video: thin C wrapper around the OpenH264 decoder
 *
 * Kept apart from video_core.c because the OpenH264 and h264bsd headers
 * define the same enum names (NAL_SEI, ...).
 */
#include "vc_openh264.h"
#include "../vendor/openh264/api/wels/codec_api.h"
#include <string.h>

void *vc_oh_new(void)
{
    ISVCDecoder *d = NULL;
    SDecodingParam dp;
    int quiet = WELS_LOG_QUIET;
    if (WelsCreateDecoder(&d) != 0 || !d) return NULL;
    (*d)->SetOption(d, DECODER_OPTION_TRACE_LEVEL, &quiet);
    memset(&dp, 0, sizeof dp);
    dp.uiTargetDqLayer = 0xFF;
    dp.eEcActiveIdc = ERROR_CON_SLICE_COPY;          /* damaged slices: copy from the last picture */
    dp.sVideoProperty.size = sizeof dp.sVideoProperty;
    dp.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    if ((*d)->Initialize(d, &dp) != 0) { WelsDestroyDecoder(d); return NULL; }
    return d;
}

int vc_oh_decode(void *dv, const uint8_t *au, size_t n, double pts, vc_oh_pic *out)
{
    ISVCDecoder *d = (ISVCDecoder *)dv;
    uint8_t *dst[3] = { NULL, NULL, NULL };
    SBufferInfo bi;
    DECODING_STATE r;
    memset(&bi, 0, sizeof bi);
    memset(out, 0, sizeof *out);
    if (au) {
        bi.uiInBsTimeStamp = (unsigned long long)(pts > 0 ? pts * 1000000.0 : 0);
        r = (*d)->DecodeFrameNoDelay(d, au, (int)n, dst, &bi);
    } else
        r = (*d)->FlushFrame(d, dst, &bi);           /* end of stream: pictures held for reordering */
    out->damaged = r != dsErrorFree;
    if (bi.iBufferStatus != 1 || !dst[0] || !dst[1] || !dst[2]) return 0;
    out->y = dst[0]; out->u = dst[1]; out->v = dst[2];
    out->ys = bi.UsrData.sSystemBuffer.iStride[0];
    out->uvs = bi.UsrData.sSystemBuffer.iStride[1];
    out->w = bi.UsrData.sSystemBuffer.iWidth;
    out->h = bi.UsrData.sSystemBuffer.iHeight;
    out->pts = (double)bi.uiOutYuvTimeStamp / 1000000.0;
    return out->w > 0 && out->h > 0 && out->ys >= out->w;
}

void vc_oh_free(void *dv)
{
    ISVCDecoder *d = (ISVCDecoder *)dv;
    if (!d) return;
    (*d)->Uninitialize(d);
    WelsDestroyDecoder(d);
}
