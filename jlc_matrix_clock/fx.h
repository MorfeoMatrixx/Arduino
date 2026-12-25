// fx.h - 40x8 framebuffer, 5x7 text, garland, Christmas scenes and holiday text.
// Pure C++ with no Arduino calls, so it also builds on a PC (sim/fx_check.py compares it with the
// Python simulator). Port of sim/effects.py: the scenes are stateless functions of the elapsed time.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#ifndef ARDUINO
#define PROGMEM
#define pgm_read_byte(p) (*(const uint8_t *)(p))
#endif
#include "font5x7.h"
#include "fx_sprites.h"

constexpr int FX_W = 40, FX_CHAR_W = 6;

// --- framebuffer: one byte per column, bit y = row y (same layout as the simulator) ------------------
static uint8_t fxBuf[FX_W];

static inline void fxClear() { memset(fxBuf, 0, sizeof fxBuf); }
static inline void fxPx(int x, int y) { if ((unsigned)x < (unsigned)FX_W && (unsigned)y < 8u) fxBuf[x] |= (uint8_t)(1u << y); }
static inline bool fxOn(int x, int y) { return (unsigned)x < (unsigned)FX_W && (unsigned)y < 8u && ((fxBuf[x] >> y) & 1); }

// column i (0..4 = glyph, 5 = spacer) of a character
static inline uint8_t fxGlyphCol(char c, int i) {
  if (i >= 5) return 0;
  if (c < 32 || c > 126) c = '?';
  return pgm_read_byte(&FX_FONT[(c - 32) * 5 + i]);
}

static void fxText(int x, const char *s) {
  for (; *s; s++, x += FX_CHAR_W)
    for (int i = 0; i < 5; i++) {
      uint8_t col = fxGlyphCol(*s, i);
      for (int y = 0; y < 8; y++) if ((col >> y) & 1) fxPx(x + i, y);
    }
}

// Marching lights on the bottom row: a dot every 2 px, one third of them dark, the dark ones moving.
// Only empty pixels are lit (descenders of g j p q y , use row 7).
static void fxGarland(uint32_t ms) {
  int step = (int)(ms / 350);
  for (int x = 0; x < FX_W; x += 2)
    if ((x / 2) % 3 != step % 3 && !fxOn(x, 7)) fxPx(x, 7);
}

// sprite: '#' lit; 'o' ornament / nose; '*' tree star.  oRule: -1 ornaments blink in a checkerboard
// (par flips it), 0 = off, 1 = on.
static void fxBlit(const char *const *spr, int rows, int x, int y, int oRule = 0, int par = 0, bool starOn = false) {
  for (int dy = 0; dy < rows; dy++)
    for (const char *p = spr[dy]; *p; p++) {
      int cx = x + (int)(p - spr[dy]), cy = y + dy;
      if (*p == '#') fxPx(cx, cy);
      else if (*p == 'o') { if (oRule < 0 ? (((cx + cy + par) & 1) == 0) : oRule != 0) fxPx(cx, cy); }
      else if (*p == '*') { if (starOn) fxPx(cx, cy); }
    }
}

// --- stateless "randomness": the same (seed, index) always gives the same number -------------------------
static uint32_t fxSeed = 1;
static inline uint32_t fxHash(uint32_t i) {
  uint32_t h = fxSeed ^ (i * 2654435761u);
  h ^= h >> 16; h *= 2246822519u; h ^= h >> 13; h *= 3266489917u; h ^= h >> 16;
  return h;
}
static inline float fxRand(uint32_t i, float lo, float hi) { return lo + (fxHash(i) % 10000) / 10000.0f * (hi - lo); }

// --- scenes ---------------------------------------------------------------------------------------------
enum { SC_TREE, SC_SLEIGH, SC_GIFT, SC_STARS, SC_FIREWORKS, SC_COUNT };
static const char *const FX_SCENE_NAMES[SC_COUNT] = {"tree", "sleigh", "gift", "stars", "fireworks"};
static char fxYear[8] = "2027";                       // shown at the end of the fireworks

constexpr int SLEIGH_W = 38;
constexpr float SLEIGH_SPEED = 14.0f;

static inline float fxSceneDuration(int id) {
  switch (id) {
    case SC_TREE:      return 8.0f;
    case SC_SLEIGH:    return (FX_W + SLEIGH_W) / SLEIGH_SPEED;
    case SC_GIFT:      return 7.0f;
    case SC_STARS:     return 8.0f;
    default:           return 10.0f;
  }
}

static int fxSceneByName(const char *name) {
  for (int i = 0; i < SC_COUNT; i++) if (!strcmp(name, FX_SCENE_NAMES[i])) return i;
  return -1;
}

static void fxSceneBegin(int id, uint32_t seed, int newYear) {
  fxSeed = seed;
  snprintf(fxYear, sizeof fxYear, "%d", newYear);
  (void)id;
}

static void fxTree(float t) {
  static const int xs[3] = {2, 15, 28};
  int step = (int)(t / 0.4f);
  for (int i = 0; i < 3; i++) {
    bool starOn = (i == 1) || (((int)(t / 0.25f + i)) % 2 == 0);
    fxBlit(FX_TREE, 8, xs[i], 0, -1, (step + i) & 1, starOn);
  }
}

static void fxSleigh(float t) {
  int x0 = (int)(-SLEIGH_W + t * SLEIGH_SPEED);
  int bob = sinf(t * 4.5f) > 0 ? 1 : 0;                 // team rises and falls a pixel
  int leg = ((int)(t / 0.14f)) % 2;
  for (int x = x0 + 13; x < x0 + SLEIGH_W; x++) fxPx(x, 4 + bob);          // harness line
  fxBlit(FX_SLEIGH, 7, x0, bob);
  fxBlit(leg ? FX_REINDEER1 : FX_REINDEER0, 8, x0 + 18, 0);
  fxBlit(leg ? FX_REINDEER0 : FX_REINDEER1, 8, x0 + 29, 0, (((int)(t / 0.3f)) % 2 == 0) ? 1 : 0);   // Rudolph's nose
  int i0 = (int)((t - 0.8f) / 0.07f); if (i0 < 0) i0 = 0;                   // sparkle trail: one spark every 70 ms
  for (int i = i0; i <= (int)(t / 0.07f); i++) {
    float born = i * 0.07f, age = t - born;
    if (age < 0 || age >= 0.8f) continue;
    int sx = (int)(-SLEIGH_W + born * SLEIGH_SPEED) - 1, sy = 3 + (int)(fxHash(i) % 4);
    if (((int)(age * 12)) % 2 == 0) fxPx((int)(sx - age * 4), (int)(sy + age * 3));
  }
}

static void fxGift(float t) {
  fxBlit(FX_GIFT, 8, 15, 0);
  const float period = 1.6f;
  for (int b = 0; b <= (int)(t / period); b++) {                            // a burst every 1.6 s from the bow
    float age = t - b * period;
    if (age < 0 || age >= 1.1f) continue;
    for (int k = 0; k < 8; k++) {
      float ang = k * (float)M_PI / 4;
      for (int tail = 0; tail < 2; tail++) {
        float r = age * 13 - tail * 1.6f; if (r < 0) r = 0;
        int x = (int)lrintf(19 + cosf(ang) * r);                                  // round-half-even, like Python's round()
        int y = (int)floorf(1.5f + sinf(ang) * r * 0.55f + 0.501f);               // ties round up (float sinf(pi) is slightly < 0)
        if (!fxOn(x, y) && x >= 0 && x < FX_W && y >= 0 && y < 8 && fmodf(age * 14, 2.0f) < 1.6f) fxPx(x, y);
      }
    }
  }
}

static void fxStars(float t) {
  bool big = ((int)(t / 0.5f)) % 2 == 0;
  if (big) fxBlit(FX_STAR_BIG, 7, 16, 0); else fxBlit(FX_STAR_SMALL, 5, 16, 1);
  for (int i = 0; i < 12; i++) {                                            // twinkles, kept away from the big star
    int x = (int)(fxHash(i * 4) % 25); if (x >= 12) x += 15;
    int y = (int)(fxHash(i * 4 + 1) % 8);
    float f = 0.6f + (fxHash(i * 4 + 2) % 1000) / 1000.0f, ph = (fxHash(i * 4 + 3) % 628) / 100.0f;
    float v = sinf(t * f * 3 + ph);
    if (v > 0.55f) {
      fxPx(x, y);
      if (v > 0.93f) { fxPx(x + 1, y); fxPx(x - 1, y); fxPx(x, y + 1); fxPx(x, y - 1); }
    }
  }
  for (int k = 0; k < 3; k++) {                                             // shooting stars
    float age = t - (2.0f + 2.6f * k);
    if (age < 0 || age >= 1.6f) continue;
    float hx = (int)(fxHash(100 + k) % 17) + age * 16, hy = age * 6.5f;
    for (int j = 0; j < 4; j++) fxPx((int)(hx - j * 1.0f), (int)(hy - j * 0.4f));
  }
}

static void fxFireworks(float t) {
  struct Show { float t0; int x; };
  static const Show SHOWS[11] = {{0.2f, 10}, {0.9f, 28}, {1.7f, 19}, {2.5f, 6}, {3.1f, 33}, {3.9f, 14}, {4.6f, 26},
                                 {5.4f, 6}, {5.55f, 33}, {5.7f, 14}, {5.85f, 26}};
  const float RISE = 0.7f, LIFE = 1.5f, TEXT_AT = 7.4f;
  for (int b = 0; b < 11; b++) {
    float age = t - SHOWS[b].t0;
    if (age < 0) continue;
    int bx = SHOWS[b].x + (int)(fxHash(b * 64) % 5) - 2, peak = 1 + (int)(fxHash(b * 64 + 1) % 3);
    if (age < RISE) {                                                       // rocket + flickering tail
      int y = (int)lroundf(7 - (7 - peak) * (age / RISE));
      fxPx(bx, y);
      if (((int)(age * 30)) % 2 == 0) fxPx(bx, y + 1);
      continue;
    }
    float a = age - RISE;                                                   // seconds since the burst
    if (a < 0.14f) for (int dx = -1; dx <= 1; dx++) for (int dy = -1; dy <= 1; dy++) fxPx(bx + dx, peak + dy);
    if (a >= LIFE) continue;
    if (a / LIFE > 0.75f && ((int)(a * 24)) % 2) continue;                  // sparks flicker as they die
    for (int p = 0; p < 20; p++) {                                          // 12 fast outer + 8 slow inner sparks
      float jit = ((fxHash(b * 64 + 2 + p) % 2000) / 1000.0f - 1.0f) * 0.1f, u = (fxHash(b * 64 + 30 + p) % 1000) / 1000.0f;
      float ang = p < 12 ? p * 2 * (float)M_PI / 12 + jit : (p - 12) * 2 * (float)M_PI / 8 + 0.4f + jit;
      float v = p < 12 ? 9.0f + 3.0f * u : 4.0f + 2.0f * u;
      for (int lag = 0; lag < 2; lag++) {                                   // head + a trailing pixel
        float aa = a - lag * 0.07f;
        if (aa < 0) continue;
        fxPx((int)lroundf(bx + cosf(ang) * v * aa), (int)lroundf(peak + sinf(ang) * v * 0.55f * aa + 3.5f * aa * aa));
      }
    }
  }
  if (t >= TEXT_AT && ((int)((t - TEXT_AT) / 0.35f)) % 6 != 5)
    fxText((FX_W - ((int)strlen(fxYear) * FX_CHAR_W - 1)) / 2, fxYear);
}

static void fxSceneDraw(int id, float t) {
  switch (id) {
    case SC_TREE:   fxTree(t); break;
    case SC_SLEIGH: fxSleigh(t); break;
    case SC_GIFT:   fxGift(t); break;
    case SC_STARS:  fxStars(t); break;
    default:        fxFireworks(t); break;
  }
}

// --- calendar / holiday text (Argentina) ------------------------------------------------------------------
static long fxDays(int y, int m, int d) {                                    // days since 1970-01-01 (Hinnant)
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400), doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + (long)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}

// number shown by the new-year countdown: 10..1 during 23:59:50-23:59:59 on 31 Dec, otherwise 0 (mon is 0-based like struct tm)
static inline int fxNewYearCountdown(int mon, int mday, int hour, int min, int sec) {
  return (mon == 11 && mday == 31 && hour == 23 && min == 59 && sec >= 50) ? 60 - sec : 0;
}

static inline bool fxThemeAuto(int m, int d) { return (m == 12 && d >= 8) || (m == 1 && d <= 6); }    // 8 Dec .. 6 Jan
static inline bool fxNewYearWindow(int m, int d) { return m == 1 && d <= 6; }                // fireworks rotate in only now

static void fxHolidayText(int y, int m, int d, char *out, size_t n) {
  if (m == 12 && d == 24) { snprintf(out, n, "Hoy es Nochebuena!"); return; }
  if (m == 12 && d == 25) { snprintf(out, n, "Feliz Navidad!"); return; }
  if (m == 12 && d == 31) { snprintf(out, n, "Feliz %d!", y + 1); return; }
  if (m == 1 && d == 1)   { snprintf(out, n, "Feliz %d!", y); return; }
  if (m == 1 && d == 6)   { snprintf(out, n, "Feliz Dia de Reyes!"); return; }
  if (m == 1 && d < 6) {
    int k = 6 - d;
    if (k == 1) snprintf(out, n, "Falta 1 dia para Reyes"); else snprintf(out, n, "Faltan %d dias para Reyes", k);
    return;
  }
  if (m == 12 && d > 25) {
    int k = (int)(fxDays(y + 1, 1, 1) - fxDays(y, m, d));
    if (k == 1) snprintf(out, n, "Falta 1 dia para %d", y + 1); else snprintf(out, n, "Faltan %d dias para %d", k, y + 1);
    return;
  }
  int ty = (m < 12 || d <= 25) ? y : y + 1;
  int k = (int)(fxDays(ty, 12, 25) - fxDays(y, m, d));
  if (k == 1) snprintf(out, n, "Falta 1 dia para Navidad"); else snprintf(out, n, "Faltan %d dias para Navidad", k);
}
