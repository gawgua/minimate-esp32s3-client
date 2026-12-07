// MiniMate expression table v6 — Figma "v6 · Playful · mặt nhỏ"
// Khối to, màu đậm; mặt = tham số bên dưới phóng FACE_SCALE quanh tâm mắt, nét nửa dày FACE_HW px.
// Font Silkscreen Regular siết khoảng cách: cỡ = ô/0.75, letter spacing = -ô/6, ô trống = U+2002 x2.
// Thân : ô 2x3 px, "# X *" (Silkscreen Regular), màu = gradient(deep(c1), deep(c2)); deep = bão hoà x1.25 rồi x0.8.
//        để trống khi sdf thân > 0, trong 2.4 px quanh nét mặt, và vùng x>244,y<72 khi có biểu tượng.
// Mặt  : ô 3x3 px, '@' khi sdf <= 0.9. Màu nét = mix(c1, #231F1C, 0.8); mũi = nose; má = 0xFC76.
// Tâm khối (150,128+oy); tâm mặt (150,128+fy); mắt ±edx, y+ey; mũi y+ey+5; miệng y+my; gx/gy dịch 4 px.
// Chuyển trạng thái: sdf = lerp(sdfA, sdfB, t); số + màu nội suy; kiểu mắt/miệng/biểu tượng đổi ở t = 0.5.
#pragma once
#include <stdint.h>

const float FACE_SCALE = 1.55f, FACE_HW = 1.4f;

enum Shape : uint8_t { SH_ROUND, SH_CIRCLE, SH_FLOWER, SH_STAR, SH_POLY, SH_DOME, SH_GHOST, SH_EGG, SH_BLOBS, SH_SCALLOP };
enum Eye   : uint8_t { E_DOT, E_RING, E_HAPPY, E_CLOSED, E_LINE, E_X };
enum Mouth : uint8_t { M_SMILE, M_OPEN, M_O, M_FLAT, M_ZIGZAG, M_WAVE, M_DOTS };
enum Icon  : uint8_t { IC_NONE, IC_CHECK, IC_CLOCK, IC_CLOCKX, IC_RING, IC_BELL,
                       IC_LIST, IC_REPEAT, IC_BULB, IC_SLASH, IC_Q, IC_SPARK };

struct Blob { int8_t dx, dy; uint8_t r; };            // SH_BLOBS: hợp mềm (smooth-min k = sk) các hình tròn

struct Expr {
  Shape shape; uint8_t bw, bh; int8_t oy;              // khối: rộng, cao, dịch dọc
  uint8_t k, amp100, sh10; int16_t rot; uint8_t r;     // FLOWER/STAR: số múi, biên độ, độ lõm; POLY: số cạnh, bo góc r
  const Blob* blobs; uint8_t nblobs, sk;
  Eye eyeL, eyeR; uint8_t es10L, es10R, edx; int8_t ey, gx10, gy10, fy;
  int8_t browL[2], browR[2];                           // {dy, nghiêng}; {0,0} kèm flag = không có
  uint8_t brows;                                       // bit0 trái, bit1 phải
  Mouth mouth; uint8_t mw; int8_t mc10; uint8_t mo; int8_t my;
  uint8_t blush; Icon icon; uint16_t c1, c2, nose;     // RGB565
};

static const Blob B_EARS[]   = {{0,18,74},{-50,-50,26},{50,-50,26}};
static const Blob B_TRIO[]   = {{-66,6,44},{0,0,58},{66,6,44}};
static const Blob B_BELL[]   = {{0,14,78},{0,-70,20}};
static const Blob B_CLOVER[] = {{-36,-36,46},{36,-36,46},{-36,36,46},{36,36,46},{0,0,44}};

const Expr EXPR[] = {
/* IDLE          */ {SH_ROUND,196,168,0, 0,0,0,0,66, 0,0,0, E_DOT,E_DOT,45,45,22,-6,0,0,0, {0,0},{0,0},0, M_SMILE,12,5,0,10, 1,IC_NONE, 0xF50D, 0xF631, 0xE289},
/* LISTENING     */ {SH_BLOBS,200,200,0, 0,0,0,0,0, B_EARS,3,16, E_DOT,E_DOT,60,60,22,-6,0,-8,14, {0,0},{0,0},0, M_O,12,0,4,13, 0,IC_NONE, 0x2B5F, 0x659F, 0xFC47},
/* PROCESSING    */ {SH_FLOWER,212,198,0, 12,7,0,0,0, 0,0,0, E_DOT,E_DOT,45,45,22,-6,8,-10,0, {0,0},{0,0},0, M_DOTS,12,0,0,12, 0,IC_NONE, 0xFC63, 0xFE47, 0xE289},
/* SPEAKING      */ {SH_BLOBS,244,116,0, 0,0,0,0,0, B_TRIO,3,16, E_HAPPY,E_HAPPY,45,45,22,-6,0,0,0, {0,0},{0,0},0, M_OPEN,14,0,8,9, 1,IC_NONE, 0x0D73, 0x56B9, 0xFBCB},
/* ERROR         */ {SH_STAR,214,214,0, 8,42,10,-90,0, 0,0,0, E_X,E_X,45,45,22,-6,0,0,0, {0,0},{0,0},0, M_ZIGZAG,16,0,0,12, 0,IC_NONE, 0xE205, 0xFB69, 0xFDB5},
/* GREETING      */ {SH_FLOWER,212,206,0, 6,22,0,-90,0, 0,0,0, E_HAPPY,E_HAPPY,45,45,22,-6,0,0,0, {0,0},{0,0},0, M_OPEN,16,0,9,10, 1,IC_SPARK, 0xFAF3, 0xFCCB, 0xFE87},
/* SUCCESS       */ {SH_CIRCLE,186,186,0, 0,0,0,0,0, 0,0,0, E_HAPPY,E_HAPPY,45,45,22,-6,0,0,0, {0,0},{0,0},0, M_SMILE,18,9,0,10, 1,IC_CHECK, 0x25AC, 0x8ECB, 0xFBCB},
/* FOCUS_START   */ {SH_POLY,236,232,24, 3,0,0,-90,24, 0,0,0, E_LINE,E_LINE,45,45,22,-6,0,0,30, {0,0},{0,0},0, M_SMILE,10,3,0,10, 0,IC_CLOCK, 0x0D13, 0x2DED, 0xFBCB},
/* FOCUS_CANCEL  */ {SH_DOME,222,176,0, 0,0,0,0,0, 0,0,0, E_CLOSED,E_CLOSED,45,45,22,-6,0,0,6, {0,0},{0,0},0, M_SMILE,10,3,0,10, 1,IC_CLOCKX, 0x85F5, 0x5CF1, 0xE289},
/* CHECK_FOCUS   */ {SH_POLY,212,196,0, 6,0,0,0,16, 0,0,0, E_RING,E_RING,60,60,22,-6,6,-6,0, {0,0},{0,0},0, M_O,12,0,3,12, 0,IC_RING, 0x13DA, 0x1594, 0xFC47},
/* REMINDER_SET  */ {SH_BLOBS,180,200,0, 0,0,0,0,0, B_BELL,2,14, E_DOT,E_HAPPY,45,45,22,-6,0,0,16, {0,0},{0,0},0, M_SMILE,14,6,0,10, 1,IC_BELL, 0x8AFE, 0xB49F, 0xFC47},
/* REMINDER_LIST */ {SH_SCALLOP,200,168,10, 3,0,0,0,0, 0,0,0, E_DOT,E_DOT,40,40,22,-6,-7,5,18, {0,0},{0,0},0, M_FLAT,10,0,0,10, 0,IC_LIST, 0x5A5F, 0x3D3E, 0xFC47},
/* REPEAT        */ {SH_BLOBS,204,204,0, 0,0,0,0,0, B_CLOVER,5,12, E_RING,E_RING,65,65,22,-6,0,0,0, {0,0},{0,0},0, M_O,12,0,5,14, 0,IC_REPEAT, 0x1CDE, 0x6BFF, 0xFC47},
/* ANSWER        */ {SH_EGG,186,212,0, 0,0,0,0,0, 0,0,0, E_DOT,E_DOT,45,45,22,-6,-6,-8,12, {0,0},{0,0},0, M_OPEN,12,0,6,10, 1,IC_BULB, 0xFDA4, 0x7ED6, 0xE289},
/* UNCLEAR       */ {SH_STAR,226,226,0, 4,52,18,-90,0, 0,0,0, E_DOT,E_DOT,55,35,22,-6,0,0,0, {0,0},{-3,0},2, M_WAVE,16,0,0,12, 0,IC_Q, 0xFD88, 0xFC28, 0xE289},
/* UNSUPPORTED   */ {SH_GHOST,178,204,0, 0,0,0,0,0, 0,0,0, E_DOT,E_DOT,45,45,22,-6,0,5,4, {1,3},{1,3},3, M_SMILE,12,-5,0,10, 0,IC_SLASH, 0xF3D3, 0xE28B, 0xFE98},
};
