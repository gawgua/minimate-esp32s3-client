"""Preview of minimate_expr_v6.h as face_render.h draws it on the 320x240 TFT.

Usage: python tools/preview_expr.py minimate_expr_v6.h preview.png

Same math as face_render.h: body = 2x3-px glyph cells inside the body SDF with a
c1->c2 gradient, face = 3x3-px '@' cells inside the face stroke SDF, icon top right.
"""

import math
import re
import sys

import numpy as np
from PIL import Image, ImageDraw

SRC = sys.argv[1]
OUT = sys.argv[2]
W, H = 320, 240
OX, OY = 10, -12  # Design frame centre (150,128) -> centre of the 320x232 face area.
BAR_TOP = 232
FACE_SCALE, FACE_HW = 1.55, 1.4
SHAPES = "SH_ROUND SH_CIRCLE SH_FLOWER SH_STAR SH_POLY SH_DOME SH_GHOST SH_EGG SH_BLOBS SH_SCALLOP".split()
EYES = "E_DOT E_RING E_HAPPY E_CLOSED E_LINE E_X".split()
MOUTHS = "M_SMILE M_OPEN M_O M_FLAT M_ZIGZAG M_WAVE M_DOTS".split()
ICONS = "IC_NONE IC_CHECK IC_CLOCK IC_CLOCKX IC_RING IC_BELL IC_LIST IC_REPEAT IC_BULB IC_SLASH IC_Q IC_SPARK".split()

src = open(SRC, encoding="utf-8").read()
blobs = {
    name: [tuple(map(int, b)) for b in re.findall(r"\{(-?\d+),(-?\d+),(\d+)\}", body)]
    for name, body in re.findall(r"static const Blob (\w+)\[\]\s*=\s*\{(.*?)\};", src)
}


def parse(row):
    row = row.replace("{", " ").replace("}", " ")
    v = [x.strip() for x in row.split(",")]
    i = iter(v)
    n = lambda: next(i)
    e = {}
    e["shape"] = SHAPES.index(n())
    e["bw"], e["bh"], e["oy"] = int(n()), int(n()), int(n())
    e["k"], e["amp"], e["sh"], e["rot"], e["r"] = int(n()), int(n()) / 100, int(n()) / 10, int(n()), int(n())
    b = n()
    e["blobs"] = blobs.get(b, [])
    n()
    e["sk"] = int(n())
    e["eyeL"], e["eyeR"] = EYES.index(n()), EYES.index(n())
    e["esL"], e["esR"], e["edx"] = int(n()) / 10, int(n()) / 10, int(n())
    e["ey"], e["gx"], e["gy"], e["fy"] = int(n()), int(n()) / 10, int(n()) / 10, int(n())
    e["browL"] = (int(n()), int(n()))
    e["browR"] = (int(n()), int(n()))
    e["brows"] = int(n())
    e["mouth"] = MOUTHS.index(n())
    e["mw"], e["mc"], e["mo"], e["my"] = int(n()), int(n()) / 10, int(n()), int(n())
    e["blush"], e["icon"] = int(n()), ICONS.index(n())
    e["c1"], e["c2"], e["nose"] = int(n(), 16), int(n(), 16), int(n(), 16)
    return e


rows = re.findall(r"/\*\s*(\w+)\s*\*/\s*\{(.*)\}\s*,?\s*$", src, re.M)
EXPR = [(name, parse(body)) for name, body in rows]


def rgb(c):
    return ((c >> 11) & 31) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31


def deep(c):
    """Saturation x1.25, then value x0.8."""
    r, g, b = (x / 255 for x in rgb(c))
    mx, mn = max(r, g, b), min(r, g, b)
    s = 0 if mx == 0 else (mx - mn) / mx
    s2 = min(1, s * 1.25)
    # Re-saturate around the max channel, then darken.
    out = [mx - (mx - x) * (s2 / s if s else 1) for x in (r, g, b)]
    return tuple(max(0, min(1, x)) * 0.8 * 255 for x in out)


def mix(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


# ---- SDF helpers (pixel units, origin at the body centre) ----
def sd_box(x, y, hx, hy, r):
    qx, qy = abs(x) - hx + r, abs(y) - hy + r
    return math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - r


def smin(a, b, k):
    h = max(k - abs(a - b), 0) / k
    return min(a, b) - h * h * k * 0.25


def body_sdf(e, x, y, t=0.0):
    s, bw, bh = e["shape"], e["bw"], e["bh"]
    hx, hy = bw / 2, bh / 2
    rot = math.radians(e["rot"]) + t
    if s == 0:  # ROUND
        return sd_box(x, y, hx, hy, e["r"])
    if s == 1:  # CIRCLE
        return math.hypot(x, y) - min(hx, hy)
    if s in (2, 3, 9):  # FLOWER, STAR, SCALLOP: radius varies with angle
        qx, qy = x / hx, y / hy
        rho, th = math.hypot(qx, qy), math.atan2(qy, qx)
        c = math.cos(e["k"] * (th - rot))
        if s == 2:
            rad = (1 + e["amp"] * c) / (1 + e["amp"])
        elif s == 3:
            f = ((1 - c) / 2) ** max(e["sh"], 0.1)
            rad = 1 - e["amp"] * f
        else:
            rad = (1 + 0.06 * abs(math.cos(e["k"] * 2 * th))) / 1.06
        return (rho - rad) * min(hx, hy)
    if s == 4:  # POLY, rounded
        k, r = e["k"], e["r"]
        # Circumradius that fits the height: a vertex up for odd k, flat top and bottom for even.
        R = 2 * hy / (1 + math.cos(math.pi / k)) if k % 2 else hy / math.cos(math.pi / k)
        cy0 = (R - hy) if k % 2 else 0  # Odd polygons sit with the vertex at the top edge.
        sx = hx / (R * math.sin(math.pi * (k // 2) / k * 2) if k % 2 else R)
        px, py = x / max(sx, 0.3), y - cy0
        a = 2 * math.pi / k
        th = (math.atan2(py, px) - rot) % a - a / 2  # Angle from the nearest edge normal.
        apothem = R * math.cos(math.pi / k)
        return math.hypot(px, py) * math.cos(th) - (apothem - r) - r
    if s == 5:  # DOME: half ellipse on a flat base
        ex, ey = x / hx, (y - hy) / (2 * hy)
        d = (math.hypot(ex, ey) - 1) * min(hx, 2 * hy)
        return max(d, y - hy)
    if s == 6:  # GHOST: round top, wavy hem
        top = math.hypot(x, y + hy - hx) - hx if y < -hy + hx else abs(x) - hx
        hem = y - (hy - 9 * abs(math.sin(x * math.pi / (bw / 3))))
        return max(top, hem)
    if s == 7:  # EGG: narrower at the top
        kx = hx * (1 + 0.14 * max(-1, min(1, y / hy)))
        return (math.hypot(x / kx, y / hy) - 1) * min(hx, hy)
    if s == 8:  # BLOBS
        d = 1e9
        for dx, dy, r in e["blobs"]:
            d = smin(d, math.hypot(x - dx, y - dy) - r, e["sk"]) if d < 1e8 else math.hypot(x - dx, y - dy) - r
        return d
    return 1e9


# ---- Face SDF, in face units (before FACE_SCALE), origin at the face centre ----
def sd_seg(px, py, ax, ay, bx, by):
    pax, pay, bax, bay = px - ax, py - ay, bx - ax, by - ay
    h = max(0, min(1, (pax * bax + pay * bay) / (bax * bax + bay * bay or 1)))
    return math.hypot(pax - bax * h, pay - bay * h)


def sd_arc(px, py, w, depth):
    """Distance to the parabola y = depth*(1-(x/w)^2) for |x|<=w, sampled as segments."""
    best, prev = 1e9, None
    for i in range(9):
        u = -w + 2 * w * i / 8
        pt = (u, depth * (1 - (u / w) ** 2))
        if prev:
            best = min(best, sd_seg(px, py, *prev, *pt))
        prev = pt
    return best


def eye_sdf(kind, size, x, y):
    """Signed distance to an eye at the origin. Filled eyes are negative inside."""
    if kind == 0:  # DOT, filled
        return math.hypot(x, y) - size
    if kind == 1:  # RING
        return abs(math.hypot(x, y) - size) - FACE_HW
    if kind == 2:  # HAPPY: ^ arch
        return sd_arc(x, y, size, -size * 0.9) - FACE_HW
    if kind == 3:  # CLOSED: u curve
        return sd_arc(x, y, size, size * 0.6) - FACE_HW
    if kind == 4:  # LINE
        return sd_seg(x, y, -size, 0, size, 0) - FACE_HW
    if kind == 5:  # X
        return min(sd_seg(x, y, -size, -size, size, size), sd_seg(x, y, -size, size, size, -size)) - FACE_HW
    return 1e9


def mouth_sdf(e, x, y):
    w, c, o = e["mw"] / 2, e["mc"] * 3, e["mo"]
    kind = e["mouth"]
    if kind == 0:  # SMILE (c<0 frowns)
        return sd_arc(x, y, w, c) - FACE_HW
    if kind == 1:  # OPEN: flat top, round bottom, filled
        inside = -w <= x <= w and 0 <= y <= o * (1 - (x / w) ** 2)
        edge = min(sd_seg(x, y, -w, 0, w, 0), sd_arc(x, y, w, o))
        return -edge if inside else edge - FACE_HW
    if kind == 2:  # O
        return abs(math.hypot(x / 1.0, (y - o / 2) / 1.15) - o * 0.75) - FACE_HW
    if kind == 3:  # FLAT
        return sd_seg(x, y, -w, 0, w, 0) - FACE_HW
    if kind == 4:  # ZIGZAG
        pts = [(-w + 2 * w * i / 6, (-2 if i % 2 else 2)) for i in range(7)]
        return min(sd_seg(x, y, *pts[i], *pts[i + 1]) for i in range(6)) - FACE_HW
    if kind == 5:  # WAVE
        pts = [(-w + 2 * w * i / 16, 1.8 * math.sin(i / 16 * 3 * math.pi)) for i in range(17)]
        return min(sd_seg(x, y, *pts[i], *pts[i + 1]) for i in range(16)) - FACE_HW
    if kind == 6:  # DOTS
        return min(math.hypot(x - dx, y) for dx in (-w * 0.6, 0, w * 0.6)) - 1.8
    return 1e9


def face_layers(e, x, y):
    """Returns (stroke sdf, nose sdf, blush sdf) at face-unit point (x, y)."""
    d = 1e9
    for side, kind, size, brow in ((-1, e["eyeL"], e["esL"], e["browL"]), (1, e["eyeR"], e["esR"], e["browR"])):
        ex, ey = side * e["edx"] + e["gx"] * 4, e["ey"] + e["gy"] * 4
        d = min(d, eye_sdf(kind, size, x - ex, y - ey))
        bit = 1 if side < 0 else 2
        if e["brows"] & bit:
            by = ey - size - 4 + brow[0]
            inner, outer = ex - side * 4, ex + side * 4
            d = min(d, sd_seg(x, y, outer, by, inner, by - brow[1]) - FACE_HW)
    d = min(d, mouth_sdf(e, x, y - e["my"]))
    nose = math.hypot(x, y - (e["ey"] + 5)) - 1.6
    blush = min(math.hypot((x - s * (e["edx"] + 2)) / 1.6, y - (e["ey"] + 7)) - 2.4 for s in (-1, 1)) if e["blush"] else 1e9
    return d, nose, blush


# ---- Icons (pixels, origin at the icon centre, ~18 px radius) ----
def icon_sdf(kind, x, y):
    s = sd_seg
    hw = 2.2
    if kind == 1:  # CHECK
        return min(s(x, y, -12, 0, -4, 9), s(x, y, -4, 9, 13, -10)) - hw
    if kind in (2, 3, 4):  # CLOCK / CLOCKX / RING(stopwatch)
        d = abs(math.hypot(x, y) - 14) - hw
        if kind == 2:
            d = min(d, s(x, y, 0, 0, 0, -9) - hw, s(x, y, 0, 0, 7, 0) - hw)
        elif kind == 3:
            d = min(d, s(x, y, -6, -6, 6, 6) - hw, s(x, y, -6, 6, 6, -6) - hw)
        else:
            d = min(d, s(x, y, 0, -14, 0, -19) - hw, s(x, y, -4, -19, 4, -19) - hw, s(x, y, 0, 0, 5, -6) - hw)
        return d
    if kind == 5:  # BELL
        body = max(math.hypot(x, (y + 2) * 0.9) - 13, y - 9)
        return min(abs(body) - hw, s(x, y, -16, 9, 16, 9) - hw, math.hypot(x, y - 14) - 3)
    if kind == 6:  # LIST
        return min(min(s(x, y, -8, yy, 14, yy) - hw, math.hypot(x + 14, y - yy) - 2.6) for yy in (-10, 0, 10))
    if kind == 7:  # REPEAT: two arcs chasing each other, each ending in an arrowhead
        a = math.atan2(y, x)
        ring = abs(math.hypot(x, y) - 12) - hw
        gap = abs(math.sin(a)) < 0.35 and x > 0 or abs(math.sin(a)) < 0.35 and x < 0
        arrows = min(s(x, y, 12, -4, 7, -9) - hw, s(x, y, 12, -4, 17, -9) - hw,
                     s(x, y, -12, 4, -17, 9) - hw, s(x, y, -12, 4, -7, 9) - hw)
        return min(9 if gap else ring, arrows)
    if kind == 8:  # BULB
        return min(abs(math.hypot(x, y + 4) - 11) - hw, s(x, y, -5, 10, 5, 10) - hw, s(x, y, -4, 15, 4, 15) - hw)
    if kind == 9:  # SLASH (no sign)
        return min(abs(math.hypot(x, y) - 14) - hw, s(x, y, -10, -10, 10, 10) - hw)
    if kind == 10:  # Q: hook of a question mark, stem and dot
        hook = abs(math.hypot(x, y + 6) - 8) - hw if (y < -2 or x > 0) else 9
        return min(hook, s(x, y, 0, 2, 0, 7) - hw, math.hypot(x, y - 14) - 2.6)
    if kind == 11:  # SPARK
        return min(s(x, y, 0, -16, 0, 16) - hw, s(x, y, -16, 0, 16, 0) - hw, s(x, y, -9, -9, 9, 9) - 1.5, s(x, y, -9, 9, 9, -9) - 1.5)
    return 1e9


GLYPHS = {  # 2x3 body cells: '#', 'X', '*'
    "#": [(0, 0), (1, 0), (0, 1), (1, 1), (0, 2), (1, 2)],
    "X": [(0, 0), (1, 1), (0, 2)],
    "*": [(1, 0), (0, 1), (1, 1), (1, 2)],
}
AT = [(1, 0), (0, 1), (1, 1), (2, 1), (1, 2), (0, 0), (2, 0), (0, 2), (2, 2)][:5] + [(0, 0), (2, 0), (0, 2), (2, 2)]


def background(e):
    """A pastel of the body colour: c1 mixed 72% toward white."""
    return mix(rgb(e["c1"]), (255, 255, 255), 0.72)


def render(e):
    img = np.zeros((H + 8, W, 3), np.uint8)
    img[:, :] = background(e)
    cx, cy = 150 + OX, 128 + OY
    fx, fy = cx, 128 + e["fy"] + OY
    a, b = deep(e["c1"]), deep(e["c2"])
    stroke = mix(rgb(e["c1"]), (0x23, 0x1F, 0x1C), 0.8)
    face = np.full((H, W), 99.0)
    # Face cells first so the body can leave room around the strokes.
    cells = {}
    for gy in range(0, BAR_TOP, 3):
        for gx in range(0, W, 3):
            px, py = gx + 1.5, gy + 1.5
            u, v = (px - fx) / FACE_SCALE, (py - fy) / FACE_SCALE
            if abs(u) > 30 or abs(v) > 30:
                continue
            d, nose, blush = face_layers(e, u, v)
            d *= FACE_SCALE
            if d <= 0.9:
                cells[(gx, gy)] = stroke
            elif nose * FACE_SCALE <= 0.9:
                cells[(gx, gy)] = rgb(e["nose"])
            elif blush * FACE_SCALE <= 0.9:
                cells[(gx, gy)] = rgb(0xFC76)
            face[gy : gy + 3, gx : gx + 3] = min(d, nose * FACE_SCALE)
    icon = e["icon"]
    ix, iy = 272 + OX - 10, 40 + OY + 8
    glyph_cycle = "#X*"
    for gy in range(0, BAR_TOP, 3):
        for gx in range(0, W, 2):
            px, py = gx + 1, gy + 1.5
            if body_sdf(e, px - cx, py - (cy + e["oy"])) > 0:
                continue
            u, v = (px - fx) / FACE_SCALE, (py - fy) / FACE_SCALE
            if abs(u) < 32 and abs(v) < 32:
                d, nose, _ = face_layers(e, u, v)
                if min(d, nose) * FACE_SCALE < 2.4 + 1.5:
                    continue
            if icon and px > 244 + OX and py < 72 + OY + 12:
                continue
            t = max(0, min(1, (py - (cy - 110)) / 220))
            col = mix(a, b, t)
            ch = glyph_cycle[(gx // 2 + gy // 3) % 3]
            for dx, dy in GLYPHS[ch]:
                img[gy + dy, gx + dx] = col
    for (gx, gy), col in cells.items():
        for dx, dy in AT:
            if gy + dy < BAR_TOP:
                img[gy + dy, gx + dx] = col
    if icon:
        for gy in range(0, 80, 3):
            for gx in range(240, W, 3):
                if icon_sdf(icon, gx + 1.5 - ix, gy + 1.5 - iy) <= 0.9:
                    for dx, dy in AT:
                        img[gy + dy, gx + dx] = deep(e["c2"])
    return img


tiles = []
for name, e in EXPR:
    im = Image.fromarray(render(e))
    canvas = Image.new("RGB", (W, H + 30), (30, 30, 30))
    canvas.paste(im, (0, 0))
    ImageDraw.Draw(canvas).text((6, H + 13), name, fill=(230, 230, 230))
    tiles.append(canvas)
cols = 4
sheet = Image.new("RGB", (cols * (W + 8), (len(tiles) + cols - 1) // cols * (H + 38)), (60, 60, 60))
for i, t in enumerate(tiles):
    sheet.paste(t, ((i % cols) * (W + 8), (i // cols) * (H + 38)))
sheet.save(OUT)
print("saved", OUT, len(tiles))
