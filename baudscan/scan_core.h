// baudscan core: capture buffer, 8N1 decoder and baud ranking. Portable: the sketch
// includes it, and the same file is built on the laptop to test with synthetic streams.
#pragma once
#include <stdint.h>
#ifdef ARDUINO
#include <avr/pgmspace.h>
#else
#define PROGMEM
#define pgm_read_dword(p) (*(p))
#endif

#define TICKS_PER_SEC  4125000UL          // Timer1 at F_CPU/4, F_CPU = 16.5 MHz
#define NQ             136                // pulses kept (one byte each, plus PASS_A extra for the raw ones)
#define PASS_A         16                 // first pulses are kept raw until the unit is chosen
#define MIN_PULSE      12                 // ticks (< 2.9 us): a glitch, ignored for the bit time
#define TOPK           4
#define ALIGNS         6                  // start pulses tried: 0, 2, ... 2*(ALIGNS-1)

static const uint32_t STD[] PROGMEM = {300, 600, 1200, 2400, 4800, 9600, 14400, 19200,
                                       28800, 38400, 57600, 76800, 115200, 230400};
#define NSTD  (sizeof(STD) / sizeof(STD[0]))

// Pulse widths in line order: pulse 0 is the first LOW run (the start bit of the first character),
// then alternating high/low. Unit = timer ticks >> shift; 255 = "very long".
// Layout of d.b: the first PASS_A pulses are stored raw (ticks>>1, 16 bit) in bytes 0..2*PASS_A-1 and
// the rest as bytes from 2*PASS_A on. Nothing is converted DURING the capture (that pause distorted
// the next pulses at fast rates); scanFinish() shrinks the raw ones into bytes PASS_A..2*PASS_A-1,
// so scanQ() = d.b + PASS_A is one contiguous array of n bytes.
struct Scan {
  union { uint16_t raw[PASS_A]; uint8_t b[NQ + PASS_A]; } d;
  uint8_t  n, shift;
  bool     finished;
  uint32_t minTicks;                      // shortest non-glitch pulse = one bit time
};

struct Stats { uint8_t frames, good, text; };
struct Cand  { uint8_t idx, score, frames, good, text, start; };
typedef void (*EmitFn)(uint8_t c, bool ok);

static inline const uint8_t *scanQ(const Scan &s) { return s.d.b + PASS_A; }

static void scanInit(Scan &s) {
  s.n = 0; s.shift = 0; s.finished = false; s.minTicks = 0xFFFFFFFFUL;
}

// Pick the unit so one bit is 12..23 units. Cheap: called mid-capture, after the first PASS_A pulses.
static void scanPickShift(Scan &s) {
  uint32_t T = (s.minTicks == 0xFFFFFFFFUL) ? 1000 : s.minTicks;
  s.shift = 0;
  while ((T >> s.shift) > 23) s.shift++;
}

static bool scanAdd(Scan &s, uint32_t w) {  // w in ticks; true when the buffer is full
  if (w >= MIN_PULSE && w < s.minTicks) s.minTicks = w;
  if (s.n < PASS_A) {
    uint32_t r = w >> 1;
    s.d.raw[s.n++] = r > 65535 ? 65535 : (uint16_t)r;
    if (s.n == PASS_A) scanPickShift(s);
  } else {
    uint32_t u = w >> s.shift;
    s.d.b[PASS_A + s.n++] = u > 255 ? 255 : (uint8_t)u;
  }
  return s.n >= NQ;
}

// After the capture: convert the raw pulses. Descending, so each byte lands above the raw words
// still to be read (destination 16+i is never below source 2i).
static void scanFinish(Scan &s) {
  if (s.finished) return;
  s.finished = true;
  if (s.n < PASS_A) scanPickShift(s);       // short burst: the unit wasn't chosen yet
  uint8_t m = s.n < PASS_A ? s.n : PASS_A;
  for (uint8_t i = m; i-- > 0; ) {
    uint32_t u = ((uint32_t)s.d.raw[i] << 1) >> s.shift;
    s.d.b[PASS_A + i] = u > 255 ? 255 : (uint8_t)u;
  }
}

static inline bool isText(uint8_t c) {
  return (c >= 0x20 && c < 0x7F) || c == '\r' || c == '\n' || c == '\t';
}

// Bit time in units, x16, for a baud rate.
static uint16_t bitQ4(uint32_t baud, uint8_t shift) {
  uint32_t d = baud << shift;
  return (uint16_t)((TICKS_PER_SEC * 16UL + d / 2) / d);
}

// Decode the pulse list as 8N1 (LSB first) at bit time T16, beginning at pulse `start` (even, so it is a
// low run = a start bit). Frame alignment matters: a stream of digits decodes 'cleanly' (valid stop bits,
// all bytes wrong) when it starts one bit out of step, so scanRank() tries several start pulses.
static void decode(const uint8_t *q, uint8_t n, uint8_t start, uint16_t T16, Stats &st, EmitFn emit) {
  uint8_t level = 0, phase = 0, byte = 0;  // phase: 0 start, 1..8 data, 9 stop, 10 resync
  st.frames = st.good = st.text = 0;
  for (uint8_t i = start; i < n; i++) {
    uint16_t bits = (q[i] == 255) ? 20 : ((uint16_t)q[i] * 16 + T16 / 2) / T16;
    if (bits > 20) bits = 20;              // a long run is just idle
    while (bits--) {
      switch (phase) {
        case 0:  if (!level) { phase = 1; byte = 0; st.frames++; } break;
        case 9:
          if (level) {
            st.good++; if (isText(byte)) st.text++;
            if (emit) emit(byte, true);
            phase = 0;
          } else {
            if (emit) emit(byte, false);
            phase = 10;                    // framing error: wait for idle, then a new start
          }
          break;
        case 10: if (level) phase = 0; break;
        default: byte = (byte >> 1) | (level ? 0x80 : 0); phase++; break;
      }
    }
    level ^= 1;
  }
  if (phase >= 1 && phase <= 9) st.frames--;   // the last frame was cut off: don't count it
}

// Score every standard rate and keep the TOPK best. The shortest pulse is NOT used to pick the
// candidates: on real hardware an interrupt can delay one edge and make a pulse far too short,
// which excluded the right rate. Rates whose bit time doesn't fit the unit scale are skipped.
static uint8_t scanRank(const Scan &s, Cand *top) {
  uint8_t nt = 0;
  for (uint8_t i = 0; i < NSTD; i++) {
    uint32_t b = pgm_read_dword(&STD[i]);
    uint32_t d = b << s.shift;
    uint32_t t16 = (TICKS_PER_SEC * 16UL + d / 2) / d;
    if (t16 < 48 || t16 > 60000) continue;           // < 3 units per bit, or beyond 16 bits
    Cand c;
    c.idx = i; c.score = 0; c.frames = c.good = c.text = c.start = 0;
    for (uint8_t a = 0; a < ALIGNS * 2 && a + 8 < s.n; a += 2) {   // best of a few frame alignments
      Stats st;
      decode(scanQ(s), s.n, a, (uint16_t)t16, st, 0);
      uint8_t sc = st.frames ? (uint8_t)(((uint16_t)st.good * 50 + (uint16_t)st.text * 50) / st.frames) : 0;
      if (sc > c.score || (sc == c.score && st.frames > c.frames)) {
        c.score = sc; c.frames = st.frames; c.good = st.good; c.text = st.text; c.start = a;
      }
    }
    uint8_t pos = nt;                                // insert, best first (score, then frames)
    while (pos > 0 && (top[pos - 1].score < c.score ||
                       (top[pos - 1].score == c.score && top[pos - 1].frames < c.frames))) pos--;
    if (pos >= TOPK) continue;
    uint8_t last = (nt < TOPK) ? nt : TOPK - 1;
    for (uint8_t j = last; j > pos; j--) top[j] = top[j - 1];
    top[pos] = c;
    if (nt < TOPK) nt++;
  }
  return nt;
}

// "Clear winner": enough data (>= 10 decoded frames), a good score, and a margin over every runner-up
// that has real evidence behind it (>= 5 frames: a lone lucky frame scores 100% and proves nothing).
static bool scanClear(const Cand *top, uint8_t nt) {
  if (!nt || top[0].frames < 10 || top[0].score < 70) return false;
  for (uint8_t i = 1; i < nt; i++)
    if (top[i].frames >= 5 && top[i].score + 15 > top[0].score) return false;
  return true;
}
