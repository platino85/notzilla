#!/usr/bin/env python3
"""Generate NotZilla 98 artwork as Win9x-friendly BMP/ICO resources.

Only the 16 VGA colours are used (they belong to the 20 static system
colours), so every bitmap looks identical on 16-colour, 256-colour and
true-colour displays without palette tricks. Magenta (255,0,255) is the
transparency key for toolbar/small icons.

Outputs (in res/):
  toolbar.bmp   10 icons 32x32; row 0 normal, row 1 disabled (embossed grey)
  small.bmp     17 icons 16x16 (page, globe, folder, folder-open, lock, bridge, computer,
                star, wikipedia, frog, 68k, old-net, gnews, reddit, weather, youtube, convert)
  throbber.bmp  4 frames 88x52 on black: T-rex breathing fire on a spinning globe, "N98"
  notzilla.ico  16x16 and 32x32, each 4 bpp and 8 bpp, BMP entries (no PNG)
Usage: python3 -I tools/make_art.py res      (needs Pillow)
"""
import os, struct, sys
from PIL import Image, ImageDraw

K, DR, DG, DY = (0,0,0), (128,0,0), (0,128,0), (128,128,0)
DB, DM, DC, LG = (0,0,128), (128,0,128), (0,128,128), (192,192,192)
GR, R, G, Y = (128,128,128), (255,0,0), (0,255,0), (255,255,0)
B, KEY, C, W = (0,0,255), (255,0,255), (0,255,255), (255,255,255)
VGA16 = [K, DR, DG, DY, DB, DM, DC, LG, GR, R, G, Y, B, KEY, C, W]

def canvas(w, h, bg=KEY):
    im = Image.new("RGB", (w, h), bg)
    return im, ImageDraw.Draw(im)

def octagon(cx, cy, r):
    a = r * 0.41
    return [(cx - a, cy - r), (cx + a, cy - r), (cx + r, cy - a), (cx + r, cy + a),
            (cx + a, cy + r), (cx - a, cy + r), (cx - r, cy + a), (cx - r, cy - a)]

# ---------------------------------------------------------------- pixel font
FONT = {  # 3x5 glyphs, rows top->bottom, bit 2 = left column
    'S': [7,4,7,1,7], 'T': [7,2,2,2,2], 'O': [7,5,5,5,7], 'P': [7,5,7,4,4],
    '6': [7,4,7,5,7], '8': [7,5,7,5,7], 'k': [4,5,6,5,5], 'N': ['1001','1101','1011','1001','1001'],
    '9': [7,5,7,1,7], 'W': [5,5,7,7,5], 'G': [7,4,5,5,7], 'U': [5,5,5,5,7],
    'F': [7,4,6,4,4], '-': [0,0,7,0,0],
}
def text(d, x, y, s, col, scale=1):
    for ch in s:
        rows = FONT[ch]
        if isinstance(rows[0], int): rows = [format(b, "03b") for b in rows]
        for r, bits in enumerate(rows):
            for c, bit in enumerate(bits):
                if bit == "1":
                    d.rectangle([x + c * scale, y + r * scale, x + c * scale + scale - 1, y + r * scale + scale - 1], fill=col)
        x += (len(rows[0]) + 1) * scale

# ---------------------------------------------------------------- toolbar (32x32)
def ic_back(d, flip=False, fill=DC, hi=C):
    pts = [(2,16),(15,3),(15,10),(29,10),(29,22),(15,22),(15,29)]
    if flip: pts = [(31 - x, y) for x, y in pts]
    d.polygon(pts, fill=fill, outline=K)
    if not flip: d.line([(15,11),(28,11)], fill=hi); d.line([(4,16),(14,5)], fill=hi)
    else:        d.line([(3,11),(16,11)], fill=hi); d.line([(27,16),(17,5)], fill=hi)

def ic_fwd(d):
    ic_back(d, True, DG, G)

def ic_stop(d):
    d.polygon(octagon(16, 16, 14), fill=W, outline=K)
    d.polygon(octagon(16, 16, 12), fill=R, outline=DR)
    text(d, 8, 14, "STOP", W)

def ic_reload(d):
    d.arc([4,4,27,27], 200, 330, fill=B, width=4)
    d.polygon([(22,2),(29,11),(19,11)], fill=B, outline=DB)
    d.arc([4,4,27,27], 20, 150, fill=C, width=4)
    d.polygon([(9,29),(2,20),(12,20)], fill=C, outline=DC)
    d.arc([4,4,27,27], 200, 330, fill=DB, width=1)

def ic_home(d):
    d.rectangle([22,3,25,11], fill=DR, outline=K)                     # chimney
    d.polygon([(1,16),(16,2),(31,16)], fill=R, outline=K)            # roof
    d.line([(4,15),(16,4)], fill=Y)
    d.rectangle([5,15,27,29], fill=DY, outline=K)                     # walls
    for y in (18, 22, 26):
        for x in range(6 + (y % 8 == 2) * 2, 27, 5): d.line([(x, y), (x + 3, y)], fill=DR)
    d.rectangle([9,19,15,29], fill=DR, outline=K)                     # door
    d.point((14,24), fill=Y)
    d.rectangle([18,18,24,23], fill=C, outline=K); d.line([(21,18),(21,23)], fill=K)

def ic_ponte(d):
    d.rectangle([0,4,13,15], fill=LG, outline=K)                      # monitor
    d.rectangle([2,6,11,13], fill=DB); d.line([(3,8),(7,8)], fill=G); d.line([(3,10),(9,10)], fill=G)
    d.rectangle([4,16,9,17], fill=GR); d.rectangle([0,18,13,22], fill=LG, outline=K)
    d.line([(2,20),(8,20)], fill=GR)
    d.rectangle([21,2,31,29], fill=LG, outline=K)                     # server
    for y in (5, 9, 13): d.rectangle([23, y, 29, y + 2], fill=GR, outline=K)
    d.point((28,20), fill=G); d.point((28,23), fill=R)
    d.polygon([(19,8),(13,16),(17,16),(12,25),(21,14),(17,14),(22,8)], fill=Y, outline=DY)

def ic_qr(d):
    d.rectangle([0,0,21,21], fill=W, outline=K)
    for x0, y0 in [(2,2),(13,2),(2,13)]:
        d.rectangle([x0, y0, x0 + 6, y0 + 6], outline=K, width=2); d.rectangle([x0 + 2, y0 + 2, x0 + 4, y0 + 4], fill=K)
    for x, y in [(10,3),(10,7),(3,10),(7,10),(10,10),(13,10),(17,10),(10,14),(10,18),(14,13)]:
        d.rectangle([x, y, x + 1, y + 1], fill=K)
    d.rectangle([19,12,30,31], fill=K)                                # phone
    d.rectangle([21,14,28,26], fill=C)
    d.rectangle([22,16,24,18], fill=K); d.rectangle([25,21,27,23], fill=K)
    d.point((24,29), fill=GR)

def ic_fav(d):
    d.polygon([(6,1),(24,1),(24,30),(15,22),(6,30)], fill=Y, outline=DY)
    d.line([(7,2),(7,27)], fill=W)
    d.rectangle([21,0,27,10], fill=R, outline=DR)                     # ribbon
    star = [(15,5),(17,11),(23,11),(18,15),(20,21),(15,17),(10,21),(12,15),(7,11),(13,11)]
    d.polygon(star, fill=R, outline=DR)
    d.point((14,11), fill=Y)

def ic_print(d):
    d.polygon([(9,1),(22,1),(24,3),(24,12),(9,12)], fill=W, outline=K)
    for y in (4, 6, 8): d.line([(12,y),(21,y)], fill=GR)
    d.rectangle([1,11,30,23], fill=LG, outline=K)
    d.line([(2,12),(29,12)], fill=W); d.line([(2,22),(29,22)], fill=GR)
    d.rectangle([24,14,27,15], fill=G)
    d.rectangle([7,19,24,30], fill=W, outline=K)
    for y in (22, 25, 28): d.line([(10,y),(21,y)], fill=K)

def ic_download(d):
    d.polygon([(11,1),(20,1),(20,12),(26,12),(15,23),(5,12),(11,12)], fill=B, outline=DB)
    d.line([(12,2),(12,13)], fill=C); d.line([(7,13),(15,21)], fill=C)
    d.polygon([(0,20),(5,20),(10,25),(21,25),(26,20),(31,20),(31,30),(0,30)], fill=LG, outline=K)
    d.line([(1,29),(30,29)], fill=GR); d.rectangle([24,26,27,27], fill=G)

TOOLBAR = [lambda d: ic_back(d), ic_fwd, ic_stop, ic_reload, ic_home,
           ic_ponte, ic_qr, ic_fav, ic_print, ic_download]
ICON = 32

def disabled(im):
    """Classic Win9x disabled look: grey silhouette with a white 1px emboss."""
    w, h = im.size
    src = im.load()
    out, _ = canvas(w, h)
    o = out.load()
    lum = lambda c: 0.30 * c[0] + 0.59 * c[1] + 0.11 * c[2]
    dark = [[src[x, y] != KEY and lum(src[x, y]) < 160 for x in range(w)] for y in range(h)]
    for y in range(h):
        for x in range(w):
            if dark[y][x] and x + 1 < w and y + 1 < h: o[x + 1, y + 1] = W
    for y in range(h):
        for x in range(w):
            if dark[y][x]: o[x, y] = GR
    return out

def toolbar(path):
    n, s = len(TOOLBAR), ICON
    strip, _ = canvas(n * s, 2 * s)
    for i, fn in enumerate(TOOLBAR):
        im, d = canvas(s, s); fn(d)
        strip.paste(im, (i * s, 0)); strip.paste(disabled(im), (i * s, s))
    save_bmp(strip, path)

# ---------------------------------------------------------------- small
def sm_page(d):
    d.polygon([(3,1),(10,1),(13,4),(13,14),(3,14)], fill=W, outline=DB)
    d.polygon([(10,1),(10,4),(13,4)], fill=LG, outline=DB)
    for y in (6, 8, 10, 12): d.line([(5,y),(11,y)], fill=B)

def sm_globe(d):
    d.ellipse([1,1,14,14], fill=B, outline=DB)
    d.polygon([(4,3),(8,3),(9,6),(6,8),(4,7)], fill=G)
    d.polygon([(9,9),(12,8),(12,11),(10,13)], fill=G)
    d.point((5,4), fill=W)

def sm_folder(d, open_=False):
    d.rectangle([1,3,6,4], fill=DY, outline=K)
    d.rectangle([1,4,14,13], fill=Y, outline=K)
    if open_: d.polygon([(3,7),(15,7),(13,13),(1,13)], fill=DY, outline=K)

def sm_lock(d):
    d.arc([4,1,11,10], 180, 360, fill=K, width=2)
    d.line([(4,5),(4,7)], fill=K, width=2); d.line([(11,5),(11,7)], fill=K, width=2)
    d.rectangle([2,7,13,14], fill=Y, outline=K)
    d.rectangle([7,9,8,12], fill=K)

def sm_bridge(d):
    d.rectangle([0,12,15,14], fill=B)
    d.rectangle([0,6,15,7], fill=DR)
    d.arc([2,6,13,20], 180, 360, fill=K)
    d.rectangle([1,2,2,12], fill=GR); d.rectangle([13,2,14,12], fill=GR)

def sm_computer(d):
    d.rectangle([2,1,13,10], fill=LG, outline=K)
    d.rectangle([4,3,11,8], fill=DC)
    d.rectangle([5,11,10,12], fill=GR)
    d.rectangle([1,13,14,14], fill=LG, outline=K)

def sm_star(d):
    d.polygon([(8,1),(10,6),(15,6),(11,9),(12,14),(8,11),(4,14),(5,9),(1,6),(6,6)], fill=Y, outline=DY)

def sm_wiki(d):
    d.rectangle([0,0,15,15], fill=W, outline=GR)
    d.line([(2,4),(5,12),(8,5),(11,12),(14,4)], fill=K, width=1)
    d.line([(3,4),(6,12)], fill=K); d.line([(9,5),(12,12)], fill=K)
    d.line([(0,4),(4,4)], fill=K); d.line([(6,4),(10,4)], fill=K); d.line([(12,4),(15,4)], fill=K)

def sm_frog(d):
    d.ellipse([1,5,14,14], fill=G, outline=DG)
    d.ellipse([2,1,7,7], fill=G, outline=DG); d.ellipse([8,1,13,7], fill=G, outline=DG)
    d.rectangle([4,3,5,4], fill=K); d.rectangle([10,3,11,4], fill=K)
    d.line([(4,10),(11,10)], fill=DG); d.line([(5,11),(10,11)], fill=R)
    d.line([(0,14),(4,12)], fill=DG); d.line([(15,14),(11,12)], fill=DG)

def sm_68k(d):
    d.rectangle([0,1,15,14], fill=W, outline=K)
    d.rectangle([1,2,14,4], fill=LG)
    text(d, 2, 7, "68k", K)

def sm_oldnet(d):
    d.ellipse([0,5,15,10], outline=B); d.ellipse([5,0,10,15], outline=DB)
    d.line([(2,2),(13,13)], fill=C); d.line([(13,2),(2,13)], fill=C)
    d.ellipse([5,5,10,10], fill=R, outline=DR)

def sm_gnews(d):
    d.rectangle([1,2,14,13], fill=W, outline=B)
    d.rectangle([1,2,14,4], fill=B)
    text(d, 3, 7, "G", B)
    d.line([(8,7),(12,7)], fill=R); d.line([(8,9),(12,9)], fill=G); d.line([(8,11),(12,11)], fill=Y)

def sm_reddit(d):
    d.ellipse([0,0,15,15], fill=R, outline=DR)
    d.ellipse([3,6,12,13], fill=W)
    d.point((5,9), fill=R); d.point((10,9), fill=R)
    d.line([(6,11),(9,11)], fill=K)
    d.line([(8,6),(9,2)], fill=W); d.rectangle([10,1,11,2], fill=W)

def sm_weather(d):
    d.ellipse([1,1,9,9], fill=Y, outline=DY)
    for x, y in [(5,0),(0,5),(10,5),(1,1),(9,1)]: d.point((x, y), fill=Y)
    d.ellipse([4,7,11,14], fill=W, outline=GR); d.ellipse([8,6,15,13], fill=W, outline=GR)
    d.rectangle([6,10,13,13], fill=W); d.line([(6,14),(13,14)], fill=GR)

def sm_youtube(d):
    d.rounded_rectangle([0,2,15,13], 3, fill=R, outline=DR) if hasattr(d, "rounded_rectangle") else d.rectangle([0,2,15,13], fill=R, outline=DR)
    d.polygon([(6,5),(6,10),(10,7)], fill=W)

def sm_convert(d):
    d.arc([1,1,14,14], 200, 340, fill=B, width=2); d.polygon([(11,0),(15,5),(9,5)], fill=B)
    d.arc([1,1,14,14], 20, 160, fill=DC, width=2); d.polygon([(4,15),(0,10),(6,10)], fill=DC)

SMALL = [sm_page, sm_globe, sm_folder, lambda d: sm_folder(d, True), sm_lock, sm_bridge, sm_computer, sm_star,
         sm_wiki, sm_frog, sm_68k, sm_oldnet, sm_gnews, sm_reddit, sm_weather, sm_youtube, sm_convert]

def small(path):
    strip, _ = canvas(16 * len(SMALL), 16)
    for i, fn in enumerate(SMALL):
        im, d = canvas(16, 16); fn(d); strip.paste(im, (i * 16, 0))
    save_bmp(strip, path)

# ---------------------------------------------------------------- dinosaur
def dino(d, ox, oy, s, frame=0, bg=K):
    """Green dinosaur with sunglasses, drawn in a 40x40 box scaled by s."""
    P = lambda pts: [(ox + x * s, oy + y * s) for x, y in pts]
    body = [(8,38),(10,26),(14,20),(16,12),(20,6),(30,4),(37,8),(38,14),(33,17),(26,17),(24,22),(26,30),(30,38)]
    d.polygon(P(body), fill=DG, outline=K if bg != K else G)
    d.polygon(P([(18,8),(22,6),(30,5),(36,9),(30,10),(22,11)]), fill=G)
    for i in range(4):
        d.polygon(P([(14 - i, 21 - i * 5 + 0), (10 - i, 19 - i * 5), (15 - i, 17 - i * 5)]), fill=DY)
    d.rectangle([ox + 21 * s, oy + 8 * s, ox + 33 * s, oy + 10 * s], fill=K)           # sunglasses
    d.line(P([(33,9),(37,10)]), fill=K)
    d.line(P([(30,15),(37,13)]), fill=K)                                                  # mouth
    if s >= 1:
        d.line(P([(32,15),(32,16)]), fill=W); d.line(P([(35,14),(35,15)]), fill=W)       # teeth
        glint = [(23, 8), (26, 8), (29, 8), (32, 8)][frame % 4]
        d.point(P([glint]), fill=W)

TW, TH, TFRAMES = 88, 52, 4

def globe(d, cx, cy, r, frame):
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=B, outline=C)
    # continents slide east->west to suggest rotation; clipped to the disc
    lands = [[(0,-12),(7,-14),(10,-6),(5,-1),(1,-4)], [(3,3),(10,2),(12,9),(6,14),(3,9)],
             [(-14,-8),(-8,-10),(-6,-3),(-11,2),(-15,-2)], [(-9,5),(-3,6),(-2,12),(-7,13)]]
    sh = (frame * 6) % 40
    tmp, td = canvas(2 * r + 1, 2 * r + 1, bg=KEY)
    for land in lands:
        for off in (-40, 0, 40):
            td.polygon([(x + r - sh + off, y + r) for x, y in land], fill=G, outline=DG)
    px = tmp.load()
    for y in range(2 * r + 1):
        for x in range(2 * r + 1):
            if px[x, y] != KEY and (x - r) ** 2 + (y - r) ** 2 < (r - 1) ** 2:
                d.point((cx - r + x, cy - r + y), fill=px[x, y])
    d.arc([cx - r + 4, cy - r, cx + r - 4, cy + r], 90, 270, fill=C)   # meridian
    d.line([(cx - r + 2, cy), (cx + r - 2, cy)], fill=DC)              # equator
    d.point((cx - r // 2, cy - r // 2), fill=W)

def trex(d, ox, oy, frame):
    """Pixel T-rex facing right, open jaws at (ox+33, oy+12)."""
    P = lambda pts: [(ox + x, oy + y) for x, y in pts]
    d.polygon(P([(2,44),(5,34),(9,27),(13,20),(16,12),(20,6),(29,4),(36,7),(37,11),(31,12),(36,14),(35,17),
                 (27,17),(24,21),(26,26),(28,34),(31,44),(25,44),(22,36),(15,36),(12,44)]), fill=DG, outline=G)
    d.polygon(P([(19,8),(23,6),(29,6),(34,9),(28,10),(22,11)]), fill=G)              # snout light
    d.polygon(P([(30,12),(37,11),(36,14)]), fill=K)                                  # open mouth
    d.point(P([(32,11)]), fill=W); d.point(P([(35,14)]), fill=W)                    # teeth
    d.rectangle([ox + 26, oy + 7, ox + 27, oy + 8], fill=Y); d.point(P([(27,7)]), fill=K)   # eye
    d.line(P([(24,22),(29,25),(30,24)]), fill=G)                                     # little arm
    for bx, by in [(9,27),(12,20),(15,13),(19,7)]:                                  # back spikes
        d.polygon(P([(bx, by), (bx - 4, by - 2), (bx + 1, by - 4)]), fill=DY, outline=K)
    step = frame % 2
    d.line(P([(14, 44), (12 + step * 2, 47)]), fill=DG, width=2)
    d.line(P([(28, 44), (30 - step * 2, 47)]), fill=DG, width=2)

def fire(d, x0, y0, x1, frame):
    import math
    L = x1 - x0
    wob = [0, 2, -1, 1][frame]
    d.polygon([(x0, y0), (x0 + L // 3, y0 - 4 - wob), (x1, y0 - 6 + wob), (x1 + 2, y0), (x1, y0 + 6 - wob),
               (x0 + L // 3, y0 + 4 + wob)], fill=R)
    d.polygon([(x0 + 1, y0), (x0 + L // 2, y0 - 3), (x1 - 1, y0 - 3 + wob), (x1, y0), (x1 - 1, y0 + 3), (x0 + L // 2, y0 + 3 - wob)], fill=Y)
    d.line([(x0 + 2, y0), (x1 - 4, y0)], fill=W)
    for k in range(3):                                                               # sparks
        sx = x0 + 4 + ((frame * 7 + k * 9) % (L - 4)); sy = y0 - 7 - ((frame + k) % 3) * 2
        d.point((sx, sy), fill=Y)

def throbber(path):
    strip, d = canvas(TFRAMES * TW, TH, bg=K)
    for f in range(TFRAMES):
        ox = f * TW
        globe(d, ox + 64, 22, 19, f)
        trex(d, ox + 1, 2, f)
        if f: fire(d, ox + 38, 15, ox + 47 + f * 2, f)           # frame 0 = idle, no fire
        text(d, ox + 60, 41, "N98", B, 2); text(d, ox + 59, 40, "N98", W, 2)
    save_bmp(strip, path)

# ---------------------------------------------------------------- icon
def icon_image(size):
    im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    rgb, d = canvas(size, size, bg=KEY)
    if size >= 32:
        dino(d, -6, -4, 1, 0, bg=KEY)
    else:
        d.polygon([(1,15),(3,9),(5,4),(9,2),(14,3),(15,6),(11,7),(9,9),(10,15)], fill=DG, outline=K)
        d.rectangle([7,3,12,4], fill=K)
        d.line([(10,6),(14,5)], fill=K)
    px = rgb.load(); o = im.load()
    for y in range(size):
        for x in range(size):
            if px[x, y] != KEY: o[x, y] = px[x, y] + (255,)
    return im

def ico_entry(size, bpp):
    im = icon_image(size)
    pal = VGA16 if bpp == 4 else VGA16 + [K] * 240
    ncol = 1 << bpp
    px = im.load()
    idx = [[VGA16.index(px[x, y][:3]) if px[x, y][3] else 0 for x in range(size)] for y in range(size)]
    mask = [[px[x, y][3] == 0 for x in range(size)] for y in range(size)]
    hdr = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, bpp, 0, 0, 0, 0, ncol, 0)
    palb = b"".join(struct.pack("BBBB", b, g, r, 0) for (r, g, b) in pal)
    xor = andm = b""
    for y in reversed(range(size)):
        row = idx[y]
        rb = bytes((row[x] << 4) | row[x + 1] for x in range(0, size, 2)) if bpp == 4 else bytes(row)
        xor += rb + b"\0" * ((4 - len(rb) % 4) % 4)
        bits = bytearray()
        for x in range(0, size, 8):
            v = 0
            for k in range(8): v = (v << 1) | (1 if mask[y][x + k] else 0)
            bits.append(v)
        andm += bytes(bits) + b"\0" * ((4 - len(bits) % 4) % 4)
    return (size, ncol if ncol < 256 else 0, bpp), hdr + palb + xor + andm

def write_ico(path):
    entries = [ico_entry(s, b) for s in (32, 16) for b in (4, 8)]
    data = struct.pack("<HHH", 0, 1, len(entries))
    off = 6 + 16 * len(entries); blobs = b""
    for (size, ncol, bpp), blob in entries:
        data += struct.pack("<BBBBHHII", size, size, ncol, 0, 1, bpp, len(blob), off + len(blobs))
        blobs += blob
    open(path, "wb").write(data + blobs)

# ---------------------------------------------------------------- BMP writer
def save_bmp(im, path):
    """8 bpp BMP with the 16-colour VGA palette (readable by LoadImage on Win95+)."""
    w, h = im.size
    px = im.load()
    stride = (w + 3) & ~3
    pal = VGA16 + [K] * 240
    rows = b""
    for y in reversed(range(h)):
        rows += bytes(VGA16.index(px[x, y]) for x in range(w)) + b"\0" * (stride - w)
    info = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 8, 0, len(rows), 2835, 2835, 16, 16)
    palb = b"".join(struct.pack("BBBB", b, g, r, 0) for (r, g, b) in pal[:16])
    off = 14 + 40 + len(palb)
    open(path, "wb").write(struct.pack("<2sIHHI", b"BM", off + len(rows), 0, 0, off) + info + palb + rows)

if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "res"
    os.makedirs(out, exist_ok=True)
    toolbar(os.path.join(out, "toolbar.bmp"))
    small(os.path.join(out, "small.bmp"))
    throbber(os.path.join(out, "throbber.bmp"))
    write_ico(os.path.join(out, "notzilla.ico"))
