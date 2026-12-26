// PC-side tests for ../dispctl.h (built and run by sim/disp_check.py; not part of the firmware).
//   dispctltest         -> unit tests
//   dispctltest parse   -> prints "input|command|level" for a fixed list of inputs (compared with the simulator)
#include <stdio.h>
#include <string.h>
#include "../dispctl.h"

static int fails = 0;
#define CHECK(name, cond) do { bool ok_ = (cond); printf("%s %s\n", ok_ ? "PASS" : "FAIL", name); fails += !ok_; } while (0)

static const char *INPUTS[] = {"auto", "off", "on", "0", "1", "3", "9", "10", "15", "16", "99", "05", "007", "", " 3", "3 ", "-1", "+3",
                               "abc", "AUTO", "Off", "ON", "3.5", "1e1", "off ", "0x5"};
static const char *NAME[] = {"bad", "auto", "off", "on", "level"};

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "parse")) {
    for (const char *s : INPUTS) { int lv = -1; DispCmd c = dispParse(s, lv); printf("%s|%s|%d\n", s, NAME[c], c == DC_LEVEL ? lv : -1); }
    return 0;
  }
  int lv = -1;
  CHECK("0 is a level, not off (the old behaviour of numbers is kept)", dispParse("0", lv) == DC_LEVEL && lv == 0);
  CHECK("15 is the highest level", dispParse("15", lv) == DC_LEVEL && lv == 15);
  CHECK("16 is rejected", dispParse("16", lv) == DC_BAD);
  CHECK("two-digit zero-padded level '05' is level 5", dispParse("05", lv) == DC_LEVEL && lv == 5);
  CHECK("auto / off / on are commands", dispParse("auto", lv) == DC_AUTO && dispParse("off", lv) == DC_OFF && dispParse("on", lv) == DC_ON);
  CHECK("garbage is rejected, not silently level 0 (old toInt() quirk)", dispParse("abc", lv) == DC_BAD && dispParse("", lv) == DC_BAD && dispParse(nullptr, lv) == DC_BAD);
  CHECK("signs, spaces, decimals, hex are rejected", dispParse("-1", lv) == DC_BAD && dispParse("+3", lv) == DC_BAD && dispParse(" 3", lv) == DC_BAD &&
        dispParse("3 ", lv) == DC_BAD && dispParse("3.5", lv) == DC_BAD && dispParse("0x5", lv) == DC_BAD);
  CHECK("commands are case-sensitive", dispParse("OFF", lv) == DC_BAD && dispParse("Auto", lv) == DC_BAD);

  // wake rules: off, except for alerts, the flash and the button's IP scroll
  CHECK("display on: always lit", dispLit(false, false, false, false, false) && dispLit(false, false, true, true, true));
  CHECK("display off: dark when nothing needs to be seen", !dispLit(false, true, false, false, false));
  CHECK("display off: an urgent alert wakes it", dispLit(false, true, true, false, false));
  CHECK("display off: the CLR flash (button) wakes it", dispLit(false, true, false, true, false));
  CHECK("display off: the button's IP scroll keeps it awake", dispLit(false, true, false, false, true));
  for (int m = 0; m < 16; m++) {                          // exhaustive: lit == !off || any wake reason
    bool off = m & 8, a = m & 4, f = m & 2, b = m & 1;
    if (dispLit(false, off, a, f, b) != (!off || a || f || b)) { CHECK("dispLit truth table", false); break; }
    if (m == 15) CHECK("dispLit truth table (all 16 combinations)", true);
    if (dispLit(true, off, a, f, b)) { CHECK("forced off: nothing lights the panel", false); break; }
    if (m == 15) CHECK("forced off: dark for all 16 combinations (alerts, flash and IP scroll do not wake it)", true);
  }
  printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
  return fails ? 1 : 0;
}
