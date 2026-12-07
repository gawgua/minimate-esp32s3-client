// Draws one expression from minimate_expr_v6.h into an RGB565 frame, or a blend of two.
//
// Body: 2x3-px cells inside the body SDF, glyphs "# X *" in turn, a top-to-bottom gradient of
//       deep(c1) -> deep(c2). Cells near a face stroke, and the icon corner, stay empty.
// Face: 3x3-px '@' cells where the face SDF <= 0.9, in mix(c1, #231F1C, 0.8); nose and blush
//       in their own colours. Face geometry is in face units scaled by FACE_SCALE.
// Icon: 3x3-px cells in c2, top right.
// The design frame is centred at (150,128); the panel's face area is 320x232.
// tools/preview_expr.py draws the same thing on a PC.
#pragma once

#include <math.h>
#include <stdint.h>

#include "minimate_expr_v6.h"

namespace face {

constexpr int W = 320;
constexpr int H = 232;  // Rows below are the recording bar.
constexpr float OX = 10, OY = -12;
constexpr float CX = 150 + OX, CY = 128 + OY;

// ---- Colour ----
struct Rgb {
  float r, g, b;
};

inline Rgb rgb(uint16_t c) {
  return {((c >> 11) & 31) * 255.0f / 31, ((c >> 5) & 63) * 255.0f / 63, (c & 31) * 255.0f / 31};
}

inline uint16_t pack(Rgb c) {
  auto ch = [](float v, int bits) {
    const int max = (1 << bits) - 1;
    int n = static_cast<int>(v * max / 255.0f + 0.5f);
    return n < 0 ? 0 : n > max ? max : n;
  };
  return (ch(c.r, 5) << 11) | (ch(c.g, 6) << 5) | ch(c.b, 5);
}

inline Rgb mix(Rgb a, Rgb b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

// Saturation x1.25, then value x0.8.
inline Rgb deep(Rgb c) {
  const float r = c.r / 255, g = c.g / 255, b = c.b / 255;
  const float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
  const float s = mx > 0 ? (mx - mn) / mx : 0;
  const float k = s > 0 ? fminf(1, s * 1.25f) / s : 1;
  auto f = [&](float x) { return fmaxf(0, fminf(1, mx - (mx - x) * k)) * 0.8f * 255; };
  return {f(r), f(g), f(b)};
}

// ---- SDF helpers ----
inline float mag(float x, float y) { return sqrtf(x * x + y * y); }

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

inline float sdBox(float x, float y, float hx, float hy, float r) {
  const float qx = fabsf(x) - hx + r, qy = fabsf(y) - hy + r;
  return mag(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - r;
}

inline float smin(float a, float b, float k) {
  const float h = fmaxf(k - fabsf(a - b), 0) / k;
  return fminf(a, b) - h * h * k * 0.25f;
}

inline float sdSeg(float px, float py, float ax, float ay, float bx, float by) {
  const float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
  const float len = bax * bax + bay * bay;
  const float h = len > 0 ? clampf((pax * bax + pay * bay) / len, 0, 1) : 0;
  return mag(pax - bax * h, pay - bay * h);
}

// Distance to y = depth * (1 - (x/w)^2) for |x| <= w, as 8 segments.
inline float sdArc(float px, float py, float w, float depth) {
  float best = 1e9f, x0 = -w, y0 = 0;
  for (int i = 1; i <= 8; ++i) {
    const float u = -w + 2 * w * i / 8, v = depth * (1 - (u / w) * (u / w));
    best = fminf(best, sdSeg(px, py, x0, y0, u, v));
    x0 = u;
    y0 = v;
  }
  return best;
}

// ---- Body, in pixels from the body centre. spin turns rotating shapes (radians) ----
inline float bodySdf(const Expr &e, float x, float y, float spin) {
  const float hx = e.bw / 2.0f, hy = e.bh / 2.0f;
  const float rot = e.rot * PI / 180 + spin;
  switch (e.shape) {
    case SH_ROUND:
      return sdBox(x, y, hx, hy, e.r);
    case SH_CIRCLE:
      return mag(x, y) - fminf(hx, hy);
    case SH_FLOWER:
    case SH_STAR:
    case SH_SCALLOP: {
      const float qx = x / hx, qy = y / hy;
      const float rho = mag(qx, qy), th = atan2f(qy, qx);
      const float c = cosf(e.k * (th - rot));
      const float amp = e.amp100 / 100.0f;
      float rad;
      if (e.shape == SH_FLOWER) {
        rad = (1 + amp * c) / (1 + amp);
      } else if (e.shape == SH_STAR) {
        rad = 1 - amp * powf((1 - c) / 2, fmaxf(e.sh10 / 10.0f, 0.1f));
      } else {
        rad = (1 + 0.06f * fabsf(cosf(e.k * 2 * th))) / 1.06f;
      }
      return (rho - rad) * fminf(hx, hy);
    }
    case SH_POLY: {
      const int k = e.k;
      // Circumradius that fits the height: a vertex up for odd k, flat top and bottom for even.
      const float R = (k & 1) ? 2 * hy / (1 + cosf(PI / k)) : hy / cosf(PI / k);
      const float cy0 = (k & 1) ? R - hy : 0;
      const float sx = (k & 1) ? hx / (R * sinf(2 * PI * (k / 2) / k)) : hx / R;
      const float px = x / fmaxf(sx, 0.3f), py = y - cy0;
      const float a = 2 * PI / k;
      float th = fmodf(atan2f(py, px) - rot, a);
      if (th < 0) th += a;
      th -= a / 2;  // Angle from the nearest edge normal.
      return mag(px, py) * cosf(th) - R * cosf(PI / k);
    }
    case SH_DOME: {
      const float d = (mag(x / hx, (y - hy) / (2 * hy)) - 1) * fminf(hx, 2 * hy);
      return fmaxf(d, y - hy);
    }
    case SH_GHOST: {
      const float top = y < -hy + hx ? mag(x, y + hy - hx) - hx : fabsf(x) - hx;
      const float hem = y - (hy - 9 * fabsf(sinf(x * PI / (e.bw / 3.0f))));
      return fmaxf(top, hem);
    }
    case SH_EGG: {
      const float kx = hx * (1 + 0.14f * clampf(y / hy, -1, 1));
      return (mag(x / kx, y / hy) - 1) * fminf(hx, hy);
    }
    case SH_BLOBS: {
      float d = 1e9f;
      for (int i = 0; i < e.nblobs; ++i) {
        const Blob &b = e.blobs[i];
        const float c = mag(x - b.dx, y - b.dy) - b.r;
        d = i ? smin(d, c, e.sk) : c;
      }
      return d;
    }
  }
  return 1e9f;
}

// ---- Animation: small changes on top of an expression, drawn without redrawing the body ----
struct Anim {
  float blink = 0;   // 0 open .. 1 closed, for dot and ring eyes
  float pupil = 1;   // Dot and ring eye size factor (voice level while listening)
  float talk = -1;   // Mouth opening 0..1 while a reply plays; < 0 when silent
  float bob = 0;     // Face offset in px, down positive
};

// ---- Face, in face units from the face centre ----
const float HW = FACE_HW;  // The table declares it const, not constexpr.

inline float eyeSdf(Eye kind, float size, float x, float y, const Anim &anim) {
  if (kind == E_DOT || kind == E_RING) {
    size *= anim.pupil;
    if (anim.blink > 0.8f) return sdSeg(x, y, -size, 0, size, 0) - HW;  // Shut: a line.
    y /= 1 - anim.blink * 0.85f;  // Closing: squash the eye vertically.
  }
  switch (kind) {
    case E_DOT:
      return mag(x, y) - size;
    case E_RING:
      return fabsf(mag(x, y) - size) - HW;
    case E_HAPPY:
      return sdArc(x, y, size, -size * 0.9f) - HW;
    case E_CLOSED:
      return sdArc(x, y, size, size * 0.6f) - HW;
    case E_LINE:
      return sdSeg(x, y, -size, 0, size, 0) - HW;
    case E_X:
      return fminf(sdSeg(x, y, -size, -size, size, size), sdSeg(x, y, -size, size, size, -size)) -
             HW;
  }
  return 1e9f;
}

inline float mouthSdf(const Expr &e, float x, float y) {
  const float w = e.mw / 2.0f, c = e.mc10 / 10.0f * 3, o = e.mo;
  switch (e.mouth) {
    case M_SMILE:
      return sdArc(x, y, w, c) - HW;
    case M_OPEN: {
      const bool inside = fabsf(x) <= w && y >= 0 && y <= o * (1 - (x / w) * (x / w));
      const float edge = fminf(sdSeg(x, y, -w, 0, w, 0), sdArc(x, y, w, o));
      return inside ? -edge : edge - HW;
    }
    case M_O:
      return fabsf(mag(x, (y - o / 2) / 1.15f) - o * 0.75f) - HW;
    case M_FLAT:
      return sdSeg(x, y, -w, 0, w, 0) - HW;
    case M_ZIGZAG: {
      float d = 1e9f;
      for (int i = 0; i < 6; ++i) {
        d = fminf(d, sdSeg(x, y, -w + 2 * w * i / 6, (i & 1) ? -2 : 2, -w + 2 * w * (i + 1) / 6,
                           (i & 1) ? 2 : -2));
      }
      return d - HW;
    }
    case M_WAVE: {
      float d = 1e9f, x0 = -w, y0 = 0;
      for (int i = 1; i <= 16; ++i) {
        const float u = -w + 2 * w * i / 16, v = 1.8f * sinf(i / 16.0f * 3 * PI);
        d = fminf(d, sdSeg(x, y, x0, y0, u, v));
        x0 = u;
        y0 = v;
      }
      return d - HW;
    }
    case M_DOTS:
      return fminf(mag(x + w * 0.6f, y), fminf(mag(x, y), mag(x - w * 0.6f, y))) - 1.8f;
  }
  return 1e9f;
}

struct FaceSample {
  float stroke, nose, blush;
};

inline FaceSample faceSdf(const Expr &e, const Anim &anim, float x, float y) {
  float d = 1e9f;
  for (int side = -1; side <= 1; side += 2) {
    const bool left = side < 0;
    const Eye kind = left ? e.eyeL : e.eyeR;
    const float size = (left ? e.es10L : e.es10R) / 10.0f;
    const float ex = side * e.edx + e.gx10 / 10.0f * 4, ey = e.ey + e.gy10 / 10.0f * 4;
    d = fminf(d, eyeSdf(kind, size, x - ex, y - ey, anim));
    if (e.brows & (left ? 1 : 2)) {
      const int8_t *brow = left ? e.browL : e.browR;
      const float by = ey - size - 4 + brow[0];
      d = fminf(d, sdSeg(x, y, ex + side * 4, by, ex - side * 4, by - brow[1]) - HW);
    }
  }
  if (anim.talk >= 0) {
    // Talking: an open mouth that follows the loudness of the reply.
    Expr m = e;
    m.mouth = M_OPEN;
    m.mw = e.mw * 4 / 5;
    m.mo = static_cast<uint8_t>(1 + 7 * anim.talk + 0.5f);
    d = fminf(d, mouthSdf(m, x, y - e.my));
  } else {
    d = fminf(d, mouthSdf(e, x, y - e.my));
  }
  const float nose = mag(x, y - (e.ey + 5)) - 1.6f;
  float blush = 1e9f;
  if (e.blush) {
    for (int side = -1; side <= 1; side += 2) {
      blush = fminf(blush, mag((x - side * (e.edx + 2)) / 1.6f, y - (e.ey + 7)) - 2.4f);
    }
  }
  return {d, nose, blush};
}

// ---- Icons, in pixels from the icon centre ----
inline float iconSdf(Icon kind, float x, float y) {
  const float hw = 2.2f;
  switch (kind) {
    case IC_NONE:
      return 1e9f;
    case IC_CHECK:
      return fminf(sdSeg(x, y, -12, 0, -4, 9), sdSeg(x, y, -4, 9, 13, -10)) - hw;
    case IC_CLOCK:
    case IC_CLOCKX:
    case IC_RING: {
      float d = fabsf(mag(x, y) - 14) - hw;
      if (kind == IC_CLOCK) {
        d = fminf(d, fminf(sdSeg(x, y, 0, 0, 0, -9), sdSeg(x, y, 0, 0, 7, 0)) - hw);
      } else if (kind == IC_CLOCKX) {
        d = fminf(d, fminf(sdSeg(x, y, -6, -6, 6, 6), sdSeg(x, y, -6, 6, 6, -6)) - hw);
      } else {
        d = fminf(d, fminf(sdSeg(x, y, 0, -14, 0, -19), sdSeg(x, y, -4, -19, 4, -19)) - hw);
        d = fminf(d, sdSeg(x, y, 0, 0, 5, -6) - hw);
      }
      return d;
    }
    case IC_BELL: {
      const float shell = fmaxf(mag(x, (y + 2) * 0.9f) - 13, y - 9);
      return fminf(fminf(fabsf(shell) - hw, sdSeg(x, y, -16, 9, 16, 9) - hw), mag(x, y - 14) - 3);
    }
    case IC_LIST: {
      float d = 1e9f;
      for (int row = -1; row <= 1; ++row) {
        const float yy = row * 10.0f;
        d = fminf(d, fminf(sdSeg(x, y, -8, yy, 14, yy) - hw, mag(x + 14, y - yy) - 2.6f));
      }
      return d;
    }
    case IC_REPEAT: {
      const float a = atan2f(y, x);
      const bool gap = fabsf(sinf(a)) < 0.35f;
      float d = gap ? 9 : fabsf(mag(x, y) - 12) - hw;
      d = fminf(d, fminf(sdSeg(x, y, 12, -4, 7, -9), sdSeg(x, y, 12, -4, 17, -9)) - hw);
      d = fminf(d, fminf(sdSeg(x, y, -12, 4, -17, 9), sdSeg(x, y, -12, 4, -7, 9)) - hw);
      return d;
    }
    case IC_BULB:
      return fminf(fabsf(mag(x, y + 4) - 11) - hw,
                   fminf(sdSeg(x, y, -5, 10, 5, 10), sdSeg(x, y, -4, 15, 4, 15)) - hw);
    case IC_SLASH:
      return fminf(fabsf(mag(x, y) - 14), sdSeg(x, y, -10, -10, 10, 10)) - hw;
    case IC_Q: {
      const float hook = (y < -2 || x > 0) ? fabsf(mag(x, y + 6) - 8) - hw : 9;
      return fminf(fminf(hook, sdSeg(x, y, 0, 2, 0, 7) - hw), mag(x, y - 14) - 2.6f);
    }
    case IC_SPARK:
      return fminf(fminf(sdSeg(x, y, 0, -16, 0, 16), sdSeg(x, y, -16, 0, 16, 0)) - hw,
                   fminf(sdSeg(x, y, -9, -9, 9, 9), sdSeg(x, y, -9, 9, 9, -9)) - 1.5f);
  }
  return 1e9f;
}

// ---- Blending two expressions: numbers and colours mix, kinds switch at t = 0.5 ----
inline Expr blend(const Expr &a, const Expr &b, float t) {
  if (t <= 0) return a;
  if (t >= 1) return b;
  Expr m = t < 0.5f ? a : b;
  auto lerp = [t](float x, float y) { return x + (y - x) * t; };
  auto lerpi = [&](int x, int y) { return static_cast<int>(lroundf(lerp(x, y))); };
  m.es10L = lerpi(a.es10L, b.es10L);
  m.es10R = lerpi(a.es10R, b.es10R);
  m.edx = lerpi(a.edx, b.edx);
  m.ey = lerpi(a.ey, b.ey);
  m.gx10 = lerpi(a.gx10, b.gx10);
  m.gy10 = lerpi(a.gy10, b.gy10);
  m.fy = lerpi(a.fy, b.fy);
  m.mw = lerpi(a.mw, b.mw);
  m.mc10 = lerpi(a.mc10, b.mc10);
  m.mo = lerpi(a.mo, b.mo);
  m.my = lerpi(a.my, b.my);
  m.c1 = pack(mix(rgb(a.c1), rgb(b.c1), t));
  m.c2 = pack(mix(rgb(a.c2), rgb(b.c2), t));
  m.nose = pack(mix(rgb(a.nose), rgb(b.nose), t));
  return m;
}

// Cell patterns. Body cells are 2x3 px, face and icon cells 3x3 px (solid '@').
constexpr uint8_t GLYPH_ROWS[3][3] = {
    {0b11, 0b11, 0b11},  // '#'
    {0b10, 0b01, 0b10},  // 'X'
    {0b01, 0b11, 0b01},  // '*'
};

inline void fillCell(uint16_t *fb, int x, int y, int w, int h, uint16_t color) {
  for (int dy = 0; dy < h && y + dy < H; ++dy) {
    for (int dx = 0; dx < w && x + dx < W; ++dx) fb[(y + dy) * W + x + dx] = color;
  }
}

// A pastel of the body colour behind everything: c1 mixed 72% toward white.
inline uint16_t background(const Expr &e) { return pack(mix(rgb(e.c1), {255, 255, 255}, 0.72f)); }

// The face stroke colour, also used for the recording bar.
inline uint16_t strokeColor(const Expr &e) { return pack(mix(rgb(e.c1), {0x23, 0x1F, 0x1C}, 0.8f)); }

struct Rect {
  int x0, y0, x1, y1;  // x1, y1 exclusive
};
constexpr Rect FULL = {0, 0, W, H};
const float REACH = 32 * FACE_SCALE;  // Face features stay within this of the face centre.

inline float faceCentreY(const Expr &e, const Anim &anim) { return 128 + e.fy + OY + anim.bob; }

// The part of the frame an animation frame changes: the face and the body cells around it.
// Multiples of 6 keep whole 2x3 body cells and 3x3 face cells.
inline Rect faceRect(const Expr &e) {
  const float fy = 128 + e.fy + OY;
  auto down = [](float v) { return static_cast<int>(v) / 6 * 6; };
  auto up = [](float v) { return (static_cast<int>(v) + 5) / 6 * 6; };
  Rect r = {down(CX - REACH - 6), down(fy - REACH - 9), up(CX + REACH + 6), up(fy + REACH + 9)};
  if (r.x0 < 0) r.x0 = 0;
  if (r.y0 < 0) r.y0 = 0;
  if (r.x1 > W) r.x1 = W;
  if (r.y1 > H) r.y1 = H;
  return r;
}

// Draws a -> b at t (0 = a, 1 = b) into fb (W x H), only inside clip. spin turns rotating shapes.
inline void render(uint16_t *fb, const Expr &a, const Expr &b, float t, float spin,
                   const Anim &anim, Rect clip = FULL) {
  const Expr e = blend(a, b, t);
  const uint16_t bg = background(e);
  for (int y = clip.y0; y < clip.y1; ++y) {
    for (int x = clip.x0; x < clip.x1; ++x) fb[y * W + x] = bg;
  }
  const float faceX = CX, faceY = faceCentreY(e, anim);
  const Rgb top = deep(rgb(e.c1)), bottom = deep(rgb(e.c2));
  const uint16_t stroke = strokeColor(e);
  const uint16_t blush = 0xFC76;
  const bool icon = e.icon != IC_NONE;

  // Face first, on 3x3 cells: draw them and keep each cell's distance to a stroke or the nose,
  // so the body can stay clear of the face without evaluating it again.
  constexpr int G = 36;  // Cells across the face area: 2 * REACH / 3, about 33, plus a margin.
  // Static: about 6 KB together, too much for the UI task's stack.
  static float near[G][G];
  static uint16_t cells[G][G];
  const int gx0 = static_cast<int>(faceX - REACH) / 3 * 3;
  const int gy0 = static_cast<int>(faceY - REACH) / 3 * 3;
  for (int j = 0; j < G; ++j) {
    for (int i = 0; i < G; ++i) {
      const int gx = gx0 + 3 * i, gy = gy0 + 3 * j;
      cells[j][i] = 0;
      near[j][i] = 99;
      if (gx < 0 || gy < 0 || gx + 3 > W || gy + 3 > H) continue;
      const FaceSample f =
          faceSdf(e, anim, (gx + 1.5f - faceX) / FACE_SCALE, (gy + 1.5f - faceY) / FACE_SCALE);
      near[j][i] = fminf(f.stroke, f.nose) * FACE_SCALE;
      if (f.stroke * FACE_SCALE <= 0.9f) {
        cells[j][i] = stroke;
      } else if (f.nose * FACE_SCALE <= 0.9f) {
        cells[j][i] = e.nose;
      } else if (f.blush * FACE_SCALE <= 0.9f) {
        cells[j][i] = blush;
      }
    }
  }
  auto nearFace = [&](float px, float py) {
    const int i = static_cast<int>((px - gx0) / 3), j = static_cast<int>((py - gy0) / 3);
    if (i < 0 || j < 0 || i >= G || j >= G) return 99.0f;
    return near[j][i];
  };

  // Body.
  for (int gy = clip.y0 / 3 * 3; gy + 3 <= clip.y1; gy += 3) {
    if (gy < clip.y0) continue;
    const float py = gy + 1.5f;
    const float tg = clampf((py - (CY + e.oy - 110)) / 220, 0, 1);
    const uint16_t color = pack(mix(top, bottom, tg));
    for (int gx = clip.x0 / 2 * 2; gx + 2 <= clip.x1; gx += 2) {
      if (gx < clip.x0) continue;
      const float px = gx + 1.0f;
      const float da = bodySdf(a, px - CX, py - (CY + a.oy), t < 1 ? spin : 0);
      const float d = t <= 0   ? da
                      : t >= 1 ? bodySdf(b, px - CX, py - (CY + b.oy), spin)
                               : da + (bodySdf(b, px - CX, py - (CY + b.oy), spin) - da) * t;
      if (d > 0) continue;
      if (icon && px > 244 + OX && py < 72 + OY + 12) continue;
      if (nearFace(px, py) < 2.4f + 1.5f) continue;
      const uint8_t *rows = GLYPH_ROWS[(gx / 2 + gy / 3) % 3];
      for (int dy = 0; dy < 3; ++dy) {
        if (rows[dy] & 0b10) fb[(gy + dy) * W + gx] = color;
        if (rows[dy] & 0b01) fb[(gy + dy) * W + gx + 1] = color;
      }
    }
  }

  // Face cells on top, inside the clip.
  for (int j = 0; j < G; ++j) {
    for (int i = 0; i < G; ++i) {
      const int gx = gx0 + 3 * i, gy = gy0 + 3 * j;
      if (!cells[j][i] || gx < clip.x0 || gy < clip.y0 || gx + 3 > clip.x1 || gy + 3 > clip.y1) {
        continue;
      }
      fillCell(fb, gx, gy, 3, 3, cells[j][i]);
    }
  }

  // Icon, top right.
  if (icon && clip.x1 > 240 && clip.y0 < 84) {
    // Deep, not pastel: the light c2 would vanish into the background.
    const uint16_t iconColor = pack(deep(rgb(e.c2)));
    const float ix = 272 + OX - 10, iy = 40 + OY + 8;
    for (int gy = 0; gy < 84; gy += 3) {
      for (int gx = 240; gx + 3 <= W; gx += 3) {
        if (iconSdf(e.icon, gx + 1.5f - ix, gy + 1.5f - iy) <= 0.9f) fillCell(fb, gx, gy, 3, 3, iconColor);
      }
    }
  }
}

}  // namespace face
