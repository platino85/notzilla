/*
 * qr_render.c - Win98 SafeBrowser
 */
#include "qr_render.h"
#include <string.h>

int qr_make(qr_code *qr, const char *text)
{
    static uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    qr->size = 0;
    if (!text || !*text) return 0;
    if (!qrcodegen_encodeText(text, temp, qr->data, qrcodegen_Ecc_MEDIUM,
                              qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                              qrcodegen_Mask_AUTO, true))
        return 0;
    qr->size = qrcodegen_getSize(qr->data);
    return 1;
}

int qr_module(const qr_code *qr, int x, int y)
{
    return qr->size && qrcodegen_getModule(qr->data, x, y);
}

int qr_pixel_size(const qr_code *qr, int module_px)
{
    return qr->size ? (qr->size + 2 * QR_QUIET) * module_px : 0;
}

int qr_fit_module(const qr_code *qr, int max_px)
{
    int m;
    if (!qr->size) return 1;
    m = max_px / (qr->size + 2 * QR_QUIET);
    return m < 1 ? 1 : m;
}

#ifdef _WIN32
void qr_draw(HDC dc, int x, int y, int module_px, const qr_code *qr)
{
    HGDIOBJ old_pen, old_brush;
    int total, row, col;
    if (!qr->size) return;
    total = qr_pixel_size(qr, module_px);

    old_pen   = SelectObject(dc, GetStockObject(NULL_PEN));
    old_brush = SelectObject(dc, GetStockObject(WHITE_BRUSH));
    /* with NULL_PEN, Rectangle() fills right/bottom exclusive: add 1 */
    Rectangle(dc, x, y, x + total + 1, y + total + 1);

    SelectObject(dc, GetStockObject(BLACK_BRUSH));
    x += QR_QUIET * module_px;
    y += QR_QUIET * module_px;
    for (row = 0; row < qr->size; row++) {
        col = 0;
        while (col < qr->size) {
            int start;
            if (!qrcodegen_getModule(qr->data, col, row)) { col++; continue; }
            start = col;
            while (col < qr->size && qrcodegen_getModule(qr->data, col, row)) col++;
            Rectangle(dc, x + start * module_px, y + row * module_px,
                      x + col * module_px + 1, y + (row + 1) * module_px + 1);
        }
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
}
#endif
