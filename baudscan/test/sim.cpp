// Laptop test harness for scan_core.h: synthetic 8N1 streams (14 baud rates x 3 DUT clock errors, jitter,
// ISR-delayed edges, per-edge processing lag, 25% of bursts missing the start edge) through the SAME
// capture/decode/rank code the Digispark runs. Prints misses and the "clear but wrong" count.
//   g++ -O1 -std=c++11 -Wno-unused-function -I .. sim.cpp -o sim && ./sim
// Rates above 115200 are skipped (the capture loop can't follow them on the ATtiny85).
#include "scan_core.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

static std::string line;
static void emitStr(uint8_t c, bool ok) {
  if (line.size() >= 28) return;
  if (c == '\r' && ok) return;
  line += !ok ? '?' : c == '\n' ? '|' : c == '\t' ? ' ' : (c >= 0x20 && c < 0x7F) ? (char)c : '.';
}
static double rnd() { return rand() / (RAND_MAX + 1.0); }

// edge DETECTION times (ticks) as the capture loop would see them. Models: DUT clock error `err`,
// ~0.5 us polling jitter, USB/Timer0 interrupt latency (only while IRQs are on, i.e. bit > 55 us),
// and the loop's per-edge processing time (a detection can't happen sooner than PROC ticks after
// the previous one).
static const double PROC = 32;           // ~130 cycles of per-edge work
static bool   gNoise = true;
static std::vector<double> edges(const std::string &data, uint32_t baud, double err, double gapProb) {
  double bt = (double)TICKS_PER_SEC / baud * (1.0 + err);
  bool irqOn = bt > 227;
  std::vector<int> bits;
  for (unsigned char ch : data) {
    bits.push_back(0);
    for (int b = 0; b < 8; b++) bits.push_back((ch >> b) & 1);
    bits.push_back(1);
    if (rnd() < gapProb) { int g = 1 + rand() % 30; while (g--) bits.push_back(1); }
  }
  std::vector<double> e; int level = 1; double prev = -1e9;
  for (size_t i = 0; i < bits.size(); i++)
    if (bits[i] != level) {
      level = bits[i];
      double t = i * bt + rnd() * 2.0;                                  // polling jitter
      if (gNoise && irqOn && rnd() < 0.08) t += rnd() * 250.0;         // an ISR / usbPoll held the CPU (<= 60 us)
      if (gNoise) t = std::max(t, prev + PROC);                        // per-edge processing
      prev = t; e.push_back(t);
    }
  return e;
}

struct Out { uint32_t best; uint8_t score, second; uint8_t n; bool clear; std::string text; uint32_t b0; };

static double gDrop = 0.25;              // chance the first falling edge is missed (detection delayed)
static Out run(const std::string &data, uint32_t baud, double err, double gapProb) {
  std::vector<double> e = edges(data, baud, err, gapProb);
  if (rnd() < gDrop && e.size() > 20) { int k = 2 * (1 + rand() % 2); e.erase(e.begin(), e.begin() + k); }   // start at a later falling edge
  Scan s; scanInit(s);
  for (size_t k = 0; k + 1 < e.size(); k++) {
    uint32_t w = (uint32_t)llround(e[k + 1] - e[k]); if (w < 1) w = 1;
    bool irqOff = s.n >= PASS_A && s.minTicks <= 227;
    uint32_t limit = irqOff ? (((uint32_t)std::max<uint32_t>(10, (14 * s.minTicks) >> 8) + 2) << 8) : 650UL << 8;
    if (w > limit) break;                          // silence ends the burst
    if (scanAdd(s, w)) break;
  }
  scanFinish(s);
  Out o{}; o.n = s.n;
  Cand top[TOPK]; uint8_t nt = scanRank(s, top);
  o.b0 = s.minTicks == 0xFFFFFFFFUL ? 0 : TICKS_PER_SEC / s.minTicks;
  if (nt) {
    o.best = pgm_read_dword(&STD[top[0].idx]); o.score = top[0].score;
    o.second = nt > 1 ? top[1].score : 0;
    o.clear = scanClear(top, nt);
    line.clear(); Stats st; decode(scanQ(s), s.n, top[0].start, bitQ4(o.best, s.shift), st, emitStr); o.text = line;
  }
  return o;
}

int main(int argc, char **argv) {
  srand(12345);
  std::vector<std::pair<const char *, std::string>> texts = {
    {"banner",  "Hello, DUT v1.2 ready\r\nBoot OK\r\n"},
    {"numbers", "1023 1024 1025 1026 1027 1028 1029\r\n"},
    {"sensor",  "temp=23.5C hum=48% pres=1013hPa\r\n"},
    {"at",      "AT+GMR\r\nAT version:1.7.4.0\r\nSDK version:3.0.5\r\n"},
    {"short",   "OK\r\n"},
  };
  std::string bin; for (int i = 0; i < 40; i++) bin += (char)(rand() & 0xFF);
  texts.push_back({"binary", bin});
  int total = 0, right = 0, clearRight = 0, clearWrong = 0, unclear = 0;
  bool verbose = argc > 1;
  for (auto &t : texts) {
    int tTot = 0, tRight = 0;
    for (uint32_t i = 0; i < NSTD; i++) {
      uint32_t baud = pgm_read_dword(&STD[i]);
      if (baud > 115200) continue;                 // 230400 is outside the supported range
      for (double err : {-0.03, 0.0, 0.03}) {
        for (int rep = 0; rep < 4; rep++) {
          Out o = run(t.second, baud, err, rep < 2 ? 0.0 : 0.5);   // back-to-back and gappy
          tTot++; total++;
          bool ok = (o.best == baud);
          if (ok) { tRight++; right++; }
          if (std::string(t.first) != "binary" && std::string(t.first) != "short") {
            if (o.clear && ok) clearRight++; else if (o.clear && !ok) { clearWrong++; printf("CLEAR-WRONG %-8s true %6u err %+.0f%% -> best %6u score %3u 2nd %3u edges %3u  \"%s\"\n", t.first, baud, err*100, o.best, o.score, o.second, o.n, o.text.c_str()); } else unclear++;
          }
          if ((!ok || verbose) && std::string(t.first) != "binary" && std::string(t.first) != "short" && (!ok))
            printf("MISS %-8s true %6u err %+.0f%% -> best %6u score %3u 2nd %3u edges %3u b0 %u  \"%s\"\n",
                   t.first, baud, err * 100, o.best, o.score, o.second, o.n, o.b0, o.text.c_str());
        }
      }
    }
    printf("%-8s correct top-1: %d/%d\n", t.first, tRight, tTot);
  }
  printf("TEXT sets: verdict 'clear' and right: %d, 'clear' but WRONG: %d, no clear winner: %d\n", clearRight, clearWrong, unclear);
  return 0;
}
