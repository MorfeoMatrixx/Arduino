// dispctl.h - display on/off and brightness commands. Pure C++, tested on a PC by sim/dispctltest.cpp.
//
// POST /api/brightness value=...
//   "0".."15"  manual brightness level (and the display on)       -> DC_LEVEL
//   "auto"     LDR brightness (and the display on)                -> DC_AUTO   (refused when the build has no LDR)
//   "off"      panel in MAX7219 shutdown mode: blank, no LED current, the clock keeps running -> DC_OFF
//   "on"       switch back on at the stored level                 -> DC_ON
// Brightness level 0 is NOT off: the MAX7219 intensity register runs from 1/32 to 31/32 duty cycle, so level 0
// still lights every pixel at about 3 % of the maximum. Only the shutdown register really turns the panel off.
#pragma once
#include <string.h>
#include <stddef.h>

enum DispCmd { DC_BAD, DC_AUTO, DC_OFF, DC_ON, DC_LEVEL };

// Anything else is DC_BAD. (The old code accepted any text as level 0, because String::toInt() gives 0 for garbage.)
static inline DispCmd dispParse(const char *v, int &level) {
  if (!v) return DC_BAD;
  if (!strcmp(v, "auto")) return DC_AUTO;
  if (!strcmp(v, "off")) return DC_OFF;
  if (!strcmp(v, "on")) return DC_ON;
  size_t n = strlen(v);
  if (n < 1 || n > 2) return DC_BAD;
  int x = 0;
  for (size_t i = 0; i < n; i++) {
    if (v[i] < '0' || v[i] > '9') return DC_BAD;
    x = x * 10 + (v[i] - '0');
  }
  if (x > 15) return DC_BAD;
  level = x;
  return DC_LEVEL;
}

// Is the panel lit? "Off" means off, except while something that must be seen is on screen: an urgent alert (pending
// or scrolling), the CLR / ERR flash, or the IP scroll that the clear button asked for.
// The D6 switch held closed ("forced") is a hard off: nothing wakes it (swctl.h).
static inline bool dispLit(bool forced, bool off, bool alert, bool flash, bool buttonAnnounce) {
  if (forced) return false;
  return !off || alert || flash || buttonAnnounce;
}
