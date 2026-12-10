/*
 * qr_render.h - Win98 SafeBrowser
 * QR code generation (Nayuki qrcodegen, vendored) + GDI drawing.
 * The generator part is portable C99 and unit-tested on the host;
 * qr_draw() is compiled only for Win32.
 */
#ifndef SB_QR_RENDER_H
#define SB_QR_RENDER_H

#include <stdint.h>
#include "../vendor/qrcodegen/qrcodegen.h"

#define QR_MAX_VERSION 25          /* 117x117 modules, ~1270 bytes at ECC M */
#define QR_QUIET       4           /* white border, in modules (spec minimum) */

typedef struct {
    int     size;                  /* modules per side, 0 = invalid */
    uint8_t data[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
} qr_code;

/* Encode text (normally a URL). Returns 1 on success, 0 if too long. */
int qr_make(qr_code *qr, const char *text);
int qr_module(const qr_code *qr, int x, int y);       /* 1 = dark */
/* Side in pixels including the quiet zone, for a given module size */
int qr_pixel_size(const qr_code *qr, int module_px);
/* Largest module size so the code fits in max_px (min 1) */
int qr_fit_module(const qr_code *qr, int max_px);

#ifdef _WIN32
#include <windows.h>
/* Draws white quiet zone + dark modules with GDI Rectangle(), one call per
 * horizontal run of dark modules. Restores the DC's pen and brush. */
void qr_draw(HDC dc, int x, int y, int module_px, const qr_code *qr);
#endif

#endif
