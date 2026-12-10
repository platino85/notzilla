/*
 * ddoverlay.c - NotZilla Video: DirectDraw YUV overlay
 *
 * The video card does the YUV->RGB conversion and the scaling (Riva TNT2,
 * GeForce 2, ATI Rage, Matrox G400, Voodoo 3, ...), so the CPU only decodes
 * H.264. The overlay appears where the window paints the colour key
 * (magenta), so windows on top of the player still cover it.
 *
 * Win98 safety: ddraw.dll is loaded at run time (DirectX 3 or later; Win98
 * SE ships 6.1), only the DirectX 3 interfaces and caps structure are used.
 * Anything missing (no DirectX, no overlay, no YUY2 / UYVY support, stretch
 * factor out of range) makes dd_ov_open() fail and the player keeps using
 * GDI with 256 colours. On Windows 10/11 overlays are usually not offered.
 */
#define DIRECTDRAW_VERSION 0x0300
#include "app.h"
#include <ddraw.h>
#include <string.h>

typedef HRESULT (WINAPI *ddcreate_fn)(GUID *, LPDIRECTDRAW *, IUnknown *);

static HMODULE              dll;
static LPDIRECTDRAW         dd;
static LPDIRECTDRAWSURFACE  prim, ovl;
static HWND                 owner;
static int                  ow, oh, uyvy, shown, key_ok;
static DWORD                key;              /* colour key, in the primary's pixel format */
static DDCAPS_DX3           caps;

static void release(void)
{
    if (ovl) { IDirectDrawSurface_Release(ovl); ovl = NULL; }
    if (prim) { IDirectDrawSurface_Release(prim); prim = NULL; }
    if (dd) { IDirectDraw_Release(dd); dd = NULL; }
    shown = 0;
}

/* magenta in the primary surface's pixel format (palette index 253 in 256 colours) */
static DWORD magenta(void)
{
    DDSURFACEDESC sd;
    DWORD r, b;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    if (IDirectDrawSurface_GetSurfaceDesc(prim, &sd) != DD_OK) return 0;
    if (sd.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8) return 253;   /* static colour: magenta */
    r = sd.ddpfPixelFormat.dwRBitMask;
    b = sd.ddpfPixelFormat.dwBBitMask;
    return r | b;                                                        /* full red + full blue */
}

static int make_overlay(DWORD fourcc)
{
    DDSURFACEDESC sd;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    sd.ddsCaps.dwCaps = DDSCAPS_OVERLAY | DDSCAPS_VIDEOMEMORY;
    sd.dwWidth = (DWORD)ow;
    sd.dwHeight = (DWORD)oh;
    sd.ddpfPixelFormat.dwSize = sizeof sd.ddpfPixelFormat;
    sd.ddpfPixelFormat.dwFlags = DDPF_FOURCC;
    sd.ddpfPixelFormat.dwFourCC = fourcc;
    return IDirectDraw_CreateSurface(dd, &sd, &ovl, NULL) == DD_OK;
}

/* 1 = overlay ready for w x h YUY2 frames shown in window w */
int dd_ov_open(HWND wnd, int w, int h, int disp_w, int disp_h)
{
    ddcreate_fn create;
    DDSURFACEDESC sd;
    DWORD sx;
    dd_ov_close();
    if (!dll) dll = LoadLibraryA("ddraw.dll");
    if (!dll) return 0;
    create = (ddcreate_fn)(void (*)(void))GetProcAddress(dll, "DirectDrawCreate");
    if (!create || create(NULL, &dd, NULL) != DD_OK || !dd) { dd = NULL; return 0; }
    if (IDirectDraw_SetCooperativeLevel(dd, wnd, DDSCL_NORMAL) != DD_OK) { release(); return 0; }
    memset(&caps, 0, sizeof caps);
    caps.dwSize = sizeof caps;
    if (IDirectDraw_GetCaps(dd, (LPDDCAPS)&caps, NULL) != DD_OK || !(caps.dwCaps & DDCAPS_OVERLAY) ||
        caps.dwCurrVisibleOverlays >= caps.dwMaxVisibleOverlays) { release(); return 0; }
    /* our window is disp_w wide for a w-wide frame: the card must stretch that much */
    sx = (DWORD)disp_w * 1000u / (DWORD)w;
    if (disp_w != w && !(caps.dwCaps & DDCAPS_OVERLAYSTRETCH)) { release(); return 0; }
    if (caps.dwMinOverlayStretch && sx < caps.dwMinOverlayStretch) { release(); return 0; }
    if (caps.dwMaxOverlayStretch && sx > caps.dwMaxOverlayStretch) { release(); return 0; }
    (void)disp_h;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    sd.dwFlags = DDSD_CAPS;
    sd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (IDirectDraw_CreateSurface(dd, &sd, &prim, NULL) != DD_OK) { prim = NULL; release(); return 0; }
    ow = w; oh = h;
    uyvy = 0;
    if (!make_overlay(MAKEFOURCC('Y', 'U', 'Y', '2'))) {
        ovl = NULL;
        if (!make_overlay(MAKEFOURCC('U', 'Y', 'V', 'Y'))) { ovl = NULL; release(); return 0; }
        uyvy = 1;                                     /* same data, bytes swapped in pairs */
    }
    key_ok = (caps.dwCKeyCaps & DDCKEYCAPS_DESTOVERLAY) != 0;
    key = magenta();
    owner = wnd;
    return 1;
}

int dd_ov_active(void) { return ovl != NULL; }

COLORREF dd_ov_key_rgb(void) { return RGB(255, 0, 255); }

void dd_ov_hide(void)
{
    if (ovl && prim && shown) IDirectDrawSurface_UpdateOverlay(ovl, NULL, prim, NULL, DDOVER_HIDE, NULL);
    shown = 0;
}

/* where on the screen: client rectangle cr of the owner window */
static int place(const RECT *cr)
{
    RECT src, dst, scr;
    POINT p;
    DDOVERLAYFX fx;
    DWORD flags = DDOVER_SHOW;
    HRESULT hr;
    if (!ovl || !owner || IsIconic(owner)) { dd_ov_hide(); return 0; }
    p.x = cr->left; p.y = cr->top;
    ClientToScreen(owner, &p);
    SetRect(&dst, p.x, p.y, p.x + (cr->right - cr->left), p.y + (cr->bottom - cr->top));
    SetRect(&src, 0, 0, ow, oh);
    SetRect(&scr, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    /* part of the window off the screen: cut the source by the same share */
    if (dst.left < 0) { src.left = (int)((long)-dst.left * ow / (dst.right - dst.left)); dst.left = 0; }
    if (dst.top < 0) { src.top = (int)((long)-dst.top * oh / (dst.bottom - dst.top)); dst.top = 0; }
    if (dst.right > scr.right) { src.right = ow - (int)((long)(dst.right - scr.right) * ow / (dst.right - dst.left)); dst.right = scr.right; }
    if (dst.bottom > scr.bottom) { src.bottom = oh - (int)((long)(dst.bottom - scr.bottom) * oh / (dst.bottom - dst.top)); dst.bottom = scr.bottom; }
    if (dst.right - dst.left < 8 || dst.bottom - dst.top < 8 || src.right <= src.left || src.bottom <= src.top) { dd_ov_hide(); return 0; }
    if ((caps.dwCaps & DDCAPS_ALIGNBOUNDARYDEST) && caps.dwAlignBoundaryDest > 1)
        dst.left = (dst.left + (LONG)caps.dwAlignBoundaryDest - 1) / (LONG)caps.dwAlignBoundaryDest * (LONG)caps.dwAlignBoundaryDest;
    if ((caps.dwCaps & DDCAPS_ALIGNSIZEDEST) && caps.dwAlignSizeDest > 1)
        dst.right = dst.left + (dst.right - dst.left) / (LONG)caps.dwAlignSizeDest * (LONG)caps.dwAlignSizeDest;
    src.left &= ~1; src.right &= ~1;
    memset(&fx, 0, sizeof fx);
    fx.dwSize = sizeof fx;
    if (key_ok) {
        fx.dckDestColorkey.dwColorSpaceLowValue = key;
        fx.dckDestColorkey.dwColorSpaceHighValue = key;
        flags |= DDOVER_KEYDESTOVERRIDE | DDOVER_DDFX;
    }
    hr = IDirectDrawSurface_UpdateOverlay(ovl, &src, prim, &dst, flags, key_ok ? &fx : NULL);
    if (hr == DDERR_SURFACELOST) {
        IDirectDrawSurface_Restore(prim);
        IDirectDrawSurface_Restore(ovl);
        hr = IDirectDrawSurface_UpdateOverlay(ovl, &src, prim, &dst, flags, key_ok ? &fx : NULL);
    }
    shown = hr == DD_OK;
    return shown;
}

/* copy one YUY2 frame (ow * oh * 2 bytes) to the card and show it in cr */
int dd_ov_show(const unsigned char *yuy2, const RECT *cr)
{
    DDSURFACEDESC sd;
    HRESULT hr;
    int y;
    if (!ovl) return 0;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    hr = IDirectDrawSurface_Lock(ovl, NULL, &sd, DDLOCK_WAIT, NULL);
    if (hr == DDERR_SURFACELOST) {
        IDirectDrawSurface_Restore(ovl);
        hr = IDirectDrawSurface_Lock(ovl, NULL, &sd, DDLOCK_WAIT, NULL);
    }
    if (hr != DD_OK || !sd.lpSurface) return 0;
    for (y = 0; y < oh; y++) {
        unsigned char *d = (unsigned char *)sd.lpSurface + (size_t)y * sd.lPitch;
        const unsigned char *s = yuy2 + (size_t)y * (size_t)ow * 2;
        if (!uyvy) memcpy(d, s, (size_t)ow * 2);
        else {
            int x;
            for (x = 0; x < ow * 2; x += 2) { d[x] = s[x + 1]; d[x + 1] = s[x]; }
        }
    }
    IDirectDrawSurface_Unlock(ovl, NULL);
    return place(cr);
}

/* the window moved or was resized: move the overlay with it */
void dd_ov_move(const RECT *cr)
{
    if (ovl && shown) place(cr);
}

void dd_ov_close(void)
{
    dd_ov_hide();
    release();
    owner = NULL;
}
