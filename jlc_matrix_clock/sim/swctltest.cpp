// PC-side tests for ../swctl.h (the D6 switch). Build and run: g++ -std=c++17 -Wall -Wextra -o /tmp/swctltest sim/swctltest.cpp && /tmp/swctltest
#include <stdio.h>
#include "../swctl.h"

static int fails = 0;
#define CHECK(name, cond) do { bool ok_ = (cond); printf("%s %s\n", ok_ ? "PASS" : "FAIL", name); fails += !ok_; } while (0)

// Feed a level held from t0 to t1 (ms) in 1 ms steps; returns the number of clear events.
static int hold(SwCtl &s, bool raw, uint32_t t0, uint32_t t1) {
  int clears = 0;
  for (uint32_t t = t0; t < t1; t++) clears += swTick(s, raw, t);
  return clears;
}

int main() {
  SwCtl s;

  swInit(s, true, 0);
  CHECK("open at boot: not forced", !s.forced());
  CHECK("idle open: no event", hold(s, true, 1, 5000) == 0 && !s.forced());

  CHECK("a flick (closed 200 ms) forces dark while closed and clears once on release",
        hold(s, false, 5000, 5200) == 0 && s.forced() && hold(s, true, 5200, 5400) == 1 && !s.forced());
  CHECK("after the flick no further events", hold(s, true, 5400, 9000) == 0);

  CHECK("closed 1400 ms (just under the limit) still counts as a flick",
        hold(s, false, 10000, 11400) == 0 && hold(s, true, 11400, 11600) == 1);
  CHECK("closed 1600 ms (over the limit) is a hold: dark, no clear on release",
        hold(s, false, 20000, 21600) == 0 && s.forced() && hold(s, true, 21600, 21800) == 0 && !s.forced());
  CHECK("closed for minutes: still forced, no clear", hold(s, false, 30000, 330000) == 0 && s.forced() && hold(s, true, 330000, 330200) == 0);

  // contact bounce: closing and opening chatter for a few ms must give one closure and one clear
  {
    SwCtl b; swInit(b, true, 0);
    int c = 0;
    uint32_t t = 100;
    const bool chatter[] = {false, true, false, true, false, false, true, false};
    for (bool r : chatter) c += swTick(b, r, t += 3);         // 24 ms of chatter while closing
    for (uint32_t u = t; u < t + 300; u++) c += swTick(b, false, u);
    CHECK("bounce on closing: forced, no event yet", c == 0 && b.forced());
    t += 300;
    const bool chat2[] = {true, false, true, false, true, true, true, true};
    for (bool r : chat2) c += swTick(b, r, t += 3);
    for (uint32_t u = t; u < t + 300; u++) c += swTick(b, true, u);
    CHECK("bounce on opening: exactly one clear, not forced", c == 1 && !b.forced());
  }

  // closed at power-on: boots dark (the "off survives a power cycle" case) and its release clears nothing
  swInit(s, false, 0);
  CHECK("closed at boot: forced dark immediately", s.forced());
  CHECK("closed at boot, opened after 300 ms: no clear (not a flick)", hold(s, false, 1, 300) == 0 && hold(s, true, 300, 600) == 0 && !s.forced());
  swInit(s, false, 0);
  CHECK("closed at boot, opened after 5 s: no clear", hold(s, false, 1, 5000) == 0 && hold(s, true, 5000, 5200) == 0);
  CHECK("after that, a normal flick clears again", hold(s, false, 6000, 6200) == 0 && hold(s, true, 6200, 6400) == 1);

  // millis() wrap-around
  {
    SwCtl w; uint32_t t0 = 0xFFFFFF00u;
    swInit(w, true, t0);
    int c = 0;
    for (uint32_t t = t0 + 1; t != t0 + 100; t++) c += swTick(w, true, t);
    for (uint32_t t = t0 + 100; t != t0 + 300; t++) c += swTick(w, false, t);   // closes at 0xFFFFFF64, release after the wrap
    for (uint32_t t = t0 + 300; t != t0 + 500; t++) c += swTick(w, true, t);
    CHECK("millis() wrap while closed: one clear", c == 1);
  }

  printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
  return fails ? 1 : 0;
}
