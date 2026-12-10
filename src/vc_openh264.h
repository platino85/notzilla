/* vc_openh264.h - NotZilla Video: OpenH264 (H.264 Main/High) behind a C interface */
#ifndef SB_VC_OPENH264_H
#define SB_VC_OPENH264_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *y, *u, *v;   /* I420 planes, valid until the next call */
    int ys, uvs, w, h;          /* strides and the visible size (already cropped) */
    double pts;                 /* seconds, as given with the access unit */
    int damaged;                /* the decoder reported an error (concealed) */
} vc_oh_pic;

void *vc_oh_new(void);
/* one Annex B access unit (au = NULL: flush at the end); 1 = a picture in out */
int   vc_oh_decode(void *d, const uint8_t *au, size_t n, double pts, vc_oh_pic *out);
void  vc_oh_free(void *d);

#endif
