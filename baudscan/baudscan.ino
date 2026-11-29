// Digispark (ATtiny85) serial baud-rate SCANNER: finds the baud of a device that sends
// ordinary text (power-on banner, a stream of numbers, ...), no 'U' needed.
//
// Wire the device's TX to P0 (GND common, idle-high TTL, 8N1). P0 is polled; when
// traffic starts, up to 136 pulse widths are captured. The shortest pulse is one bit
// time, which leaves only the standard rates within a factor ~2; each is tried as a UART
// decoder over the captured pulses and scored by valid stop bits + printable characters.
// The result is sent to the PC (DigiCDC -> /dev/ttyACM0): the best candidates with what
// they decode to, so you can judge text from gibberish. Power-cycle the device under
// test again to rescan; any byte from the PC repeats the banner.
//
//   *9600  ok 34/36 txt 34  Hello, DUT v1.2 ready|Boot
//    4800  ok 2/18 txt 0    ..?.?..
//
// '*' marks a clear winner (>= 10 frames, score >= 70 and 15 above the runner-up). '|' = line feed,
// '?' = framing error, '.' = unprintable byte. Rates up to 115200 are reliable.
//
// Pins: P0 = RX (internal pull-up), P1 = LED (toggles per scanned burst), P3/P4 = USB.
// Needs the PATCHED DigisparkCDC library (see baudfinder.ino / digisparkcdc-setup.sh).
// Core logic and its laptop test harness: scan_core.h.

#include <DigiCDC.h>
#include "scan_core.h"

#define IN   _BV(0)                       // P0
#define LED  _BV(1)                       // P1
#define BANNER  "baudscan RX=P0 8N1 text\r\n"
// #define STACKDBG   // debug build: paint the stack at start, report the minimum free stack on any PC byte

#ifdef STACKDBG
extern uint8_t __heap_start;
static void paintStack() { for (uint8_t *p = &__heap_start; p < (uint8_t *)SP - 24; p++) *p = 0xAA; }
static uint16_t stackFree() { uint16_t n = 0; for (uint8_t *p = &__heap_start; *p == 0xAA && p < (uint8_t *)RAMEND; p++) n++; return n; }
#endif

static Scan     scan;
static uint16_t ovf;                      // Timer1 overflows (62 us each) since the capture began
static bool     armed;                    // P0 seen high since the last burst

static inline void tick() {
  if (TIFR & _BV(TOV1)) { TIFR = _BV(TOV1); ovf++; }
}

// Timestamp in ticks: an overflow flag with a small TCNT1 means the wrap happened before
// the counter was read; with a large one it happens after.
static inline uint32_t stamp() {
  uint8_t t = TCNT1;
  uint16_t o = ovf;
  if ((TIFR & _BV(TOV1)) && t < 128) o++;
  return ((uint32_t)o << 8) | t;
}

// The start bit (falling edge) of a burst was just seen on P0. Record pulse widths until the
// buffer is full or the line stays silent. Fast rates (>= ~19200) run with IRQs off.
static void capture() {
  scanInit(scan);
  ovf = 0;
  TIFR = _BV(TOV1);
  uint32_t tPrev = stamp();
  uint8_t  lv = 0;                        // current line level: low (the start bit)
  uint16_t lastOvf = 0, gap = 650;        // silence of ~40 ms ends the burst (IRQs on)
  bool irqOff = false;
  for (;;) {
    while ((PINB & IN) == lv) {
      tick();
      if ((uint16_t)(ovf - lastOvf) > gap) goto done;
      if (irqOff && ovf > 460) goto done; // ~28 ms with IRQs off: hand USB its turn
    }
    uint32_t t = stamp();
    lv ^= IN;
    lastOvf = ovf;
    bool full = scanAdd(scan, t - tPrev);
    tPrev = t;
    if (full) break;
    if (scan.n == PASS_A && scan.minTicks <= 227) {   // fast rate: run with IRQs off, short silence limit
      uint32_t g = (14 * scan.minTicks) >> 8;         // 14 bit times, but never below ~0.6 ms: the shortest
      gap = (g < 10 ? 10 : g) + 2;                    // pulse can be a too-short outlier
      irqOff = true;
      cli();
    }
  }
done:
  if (irqOff) sei();
  scanFinish(scan);
}

// DigiCDC's write() returns 0 and DROPS the byte when its 32 B ring is full (host slow to poll): retry
// briefly; give up after ~40 ms so a missing reader can't hang us.
static void put(char c) {
  for (uint8_t i = 0; i < 40; i++) if (SerialUSB.write(c)) return;
}

static uint8_t shown;
static void emitCh(uint8_t c, bool ok) {
  if (shown >= 28) return;
  if (c == '\r' && ok) return;
  shown++;
  char o = !ok ? '?' : c == '\n' ? '|' : c == '\t' ? ' ' : (c >= 0x20 && c < 0x7F) ? (char)c : '.';
  put(o);
}

static void printNum(uint32_t v) {          // no Print::printNumber: its 33 B buffer cost stack we don't have
  char b[11]; uint8_t i = 0;
  do { b[i++] = '0' + v % 10; v /= 10; } while (v);
  while (i) put(b[--i]);
}

static void showResult() {
  if (scan.n < 6 || scan.minTicks == 0xFFFFFFFFUL) {
    SerialUSB.print(F("too short: "));
    printNum(scan.n);
    SerialUSB.print(F(" edges\r\n"));
    return;
  }
  Cand top[TOPK];
  uint8_t nt = scanRank(scan, top);
  printNum(scan.n);
  SerialUSB.print(F(" edges, shortest pulse ~"));
  printNum(TICKS_PER_SEC / scan.minTicks);
  SerialUSB.print(F(" baud\r\n"));
  if (!nt) { SerialUSB.print(F("no standard rate in range\r\n")); return; }
  bool clear = scanClear(top, nt);
  for (uint8_t i = 0; i < nt; i++) {
    put((i == 0 && clear) ? '*' : ' ');
    printNum(pgm_read_dword(&STD[top[i].idx]));
    SerialUSB.print(F("  ok "));
    printNum(top[i].good);
    put('/');
    printNum(top[i].frames);
    SerialUSB.print(F(" txt "));
    printNum(top[i].text);
    SerialUSB.print(F("  "));
    Stats st;
    shown = 0;
    decode(scanQ(scan), scan.n, top[i].start, bitQ4(pgm_read_dword(&STD[top[i].idx]), scan.shift), st, emitCh);
    SerialUSB.print(F("\r\n"));
  }
  if (!clear) SerialUSB.print(F("no clear winner: judge the text\r\n"));
}

void setup() {
  DDRB  &= ~IN;                           // P0 input with pull-up (idle high)
  PORTB |= IN;
  DDRB  |= LED;

  for (uint8_t i = 0; i < 3; i++) {       // 3 rapid flashes: sketch started
    PORTB |= LED;  delay(80);
    PORTB &= ~LED; delay(80);
  }

#ifdef STACKDBG
  paintStack();
#endif
  SerialUSB.begin();

  GTCCR = 0;
  TCCR1 = _BV(CS11) | _BV(CS10);          // Timer1 free-running at CK/4
  OCR1C = 255;

  SerialUSB.print(F(BANNER));
}

void loop() {
  for (uint16_t i = 0; i < 6000; i++) {   // ~2 ms of tight polling between USB services
    if (PINB & IN) {
      armed = true;
    } else if (armed) {                   // P0 just went low: a burst starts
      armed = false;
      capture();
      PINB = LED;
      showResult();
      SerialUSB.delay(200);               // let the report leave before listening again
      return;
    }
  }
  usbPoll();
  if (SerialUSB.peek()) {                 // any byte from the PC: repeat the banner
    SerialUSB.flush();
    SerialUSB.print(F(BANNER));
#ifdef STACKDBG
    SerialUSB.print(F("stack free "));
    SerialUSB.print(stackFree());
    SerialUSB.print(F("\r\n"));
#endif
  }
}
