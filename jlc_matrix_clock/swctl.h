// swctl.h - the SPST switch on D6 (pull-up, closed = LOW). Pure C++, tested on a PC by sim/swctltest.cpp.
//
// One switch, two uses, told apart by how long it stays closed:
//   - closed and opened again within SW_SHORT_MS (a flick, or a push button)  -> clear event on RELEASE
//   - kept closed (LOW)                                                       -> the panel is forced dark while it is LOW
// "Forced dark" is a level, not a stored setting: nothing is written to flash, so a switch left closed across a power
// cycle simply boots dark (swInit), and opening it gives the display back to the page / API setting (cfg.displayOff).
// A switch that is already closed at power-on is not a flick: opening it later clears nothing.
#pragma once
#include <stdint.h>

const uint32_t SW_DEBOUNCE_MS = 40;     // same debounce as the old push-button code
const uint32_t SW_SHORT_MS = 1500;      // closed for less than this = a flick = clear on release

struct SwCtl {
  bool level;           // debounced level: true = HIGH (open), false = LOW (closed)
  uint32_t tChange;     // millis() of the last accepted change
  uint32_t tClosed;     // millis() when it was closed
  bool fromBoot;        // closed since power-on: its release is not a clear
  bool forced() const { return !level; }
};

static inline void swInit(SwCtl &s, bool raw, uint32_t now) {
  s.level = raw;
  s.tChange = now;
  s.tClosed = now;
  s.fromBoot = !raw;
}

// Call every loop with the raw pin level. Returns true exactly once per clear event (on release of a short closure).
static inline bool swTick(SwCtl &s, bool raw, uint32_t now) {
  if (raw == s.level || now - s.tChange <= SW_DEBOUNCE_MS) return false;
  s.tChange = now;
  s.level = raw;
  if (!raw) {                           // closed
    s.tClosed = now;
    s.fromBoot = false;
    return false;
  }
  bool wasBoot = s.fromBoot;            // opened
  s.fromBoot = false;
  return !wasBoot && now - s.tClosed < SW_SHORT_MS;
}
