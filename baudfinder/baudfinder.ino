// Digispark (ATtiny85) serial baud-rate finder with echo.
//
// Listens on P0 (idle-high TTL, 8N1) for the character 'U' (0x55), typed or
// streamed from the remote end. 'U' is 01010101 on the wire, so with
// start/stop bits the line toggles every 1 bit-time: 10 edges, all equal.
// Edges 1..9 are timestamped by polling (V-USB owns the pin-change IRQ), the
// 8 bit-times between them give the baud rate, and the result is sent to the
// PC as a USB CDC serial port (DigiCDC -> /dev/ttyACM0).
//
// Once P0 has a valid lock, P0 is repeated to P2 level by level (a signal
// repeater: any baud, no framing, ~0.5 us delay) until the PC sends any
// non-NUL byte, or 60 s pass with no character on P0. Either one releases the
// lock and re-arms the detector (the timeout also prints the banner). The three
// 'U' frames that made the lock are not echoed.
//
// Pins: P0 = PB0 input (internal pull-up), P1 = PB1 LED (toggles on every
// accepted frame, steady ON while echoing), P2 = PB2 echo output (idle high).
// P3/P4 are USB, P5 is reset.

// Needs the PATCHED DigisparkCDC library (stock one wedges when output is unread):
// run ~/Linux_RPi/EE_Apps_Installation/digisparkcdc-setup.sh (patch: DigiCDC-index-overflow.patch here).
#include <DigiCDC.h>
#include <avr/pgmspace.h>

#define IN      _BV(0)                    // P0
#define LED     _BV(1)                    // P1
#define OUT     _BV(2)                    // P2

#define BANNER  "baudfinder RX=P0 TX=P2 U 8N1\r\n"  // 30 B, keep < 32 (DigiCDC TX buffer)
#define ECHO_TIMEOUT_MS  60000UL          // no character on P0 for this long: leave echo, re-arm

// Timer1 runs at F_CPU/4: 0.242 us per tick at 16.5 MHz, wraps every 62 us.
#define TICKS_PER_SEC  (F_CPU / 4)
#define SPAN_BITS      8                  // edge 1 -> edge 9 = 8 bit-times

const uint32_t STD[] PROGMEM = {300, 600, 1200, 2400, 4800, 9600, 14400, 19200,
                                28800, 38400, 57600, 76800, 115200, 230400};

static uint16_t ovf;                      // Timer1 overflows counted since frame start
static uint32_t ts[10];                   // edge timestamps in ticks, ts[1..9]
static bool     fast;                     // true: interrupts off during capture
static bool     armed;                    // P0 seen high since the last trigger

static uint32_t last;                     // last measured baud
static uint8_t  agree;                    // consecutive frames agreeing within 4%
static uint32_t lastMs;

static inline void tick() {
  if (TIFR & _BV(TOV1)) { TIFR = _BV(TOV1); ovf++; }
}

// Timestamp in ticks. An overflow flag with a small TCNT1 means the wrap
// happened before we read the counter; with a large one it happens after.
static inline uint32_t stamp() {
  uint8_t t = TCNT1;
  uint16_t o = ovf;
  if ((TIFR & _BV(TOV1)) && t < 128) o++;
  return ((uint32_t)o << 8) | t;
}

static inline bool waitFor(uint8_t want, uint16_t limit) {
  while ((PINB & IN) != want) {
    tick();
    if (!--limit) return false;
  }
  return true;
}

// The start bit of a candidate 'U' just began on P0. Returns the edge-1..9
// span in ticks, or 0 if the line doesn't look like a clean 0x55.
static uint32_t capture() {
  uint16_t limit = fast ? 400 : 12000;    // per edge: ~0.25 ms fast, ~7 ms slow
  bool ok = true;
  ovf = 0;
  TIFR = _BV(TOV1);
  if (fast) cli();
  for (uint8_t i = 1; i <= 9 && ok; i++) {
    ok = waitFor((i & 1) ? IN : 0, limit);     // odd edges rise, even edges fall
    if (ok) ts[i] = stamp();
  }
  if (fast) sei();
  if (!ok) return 0;

  uint32_t span = ts[9] - ts[1];
  uint32_t bit = span / SPAN_BITS;
  if (bit == 0) return 0;
  for (uint8_t i = 1; i < 9; i++) {       // every interval within +-25% of the mean
    uint32_t d = ts[i + 1] - ts[i];
    if (d * 4 < bit * 3 || d * 4 > bit * 5) return 0;
  }
  return span;
}

static void report(uint32_t baud) {
  uint32_t best = 0, bestRel = 0xFFFFFFFFUL;
  for (uint8_t i = 0; i < sizeof(STD) / sizeof(STD[0]); i++) {
    uint32_t s = pgm_read_dword(&STD[i]);
    uint32_t d = baud > s ? baud - s : s - baud;
    uint32_t rel = d * 1000UL / s;        // tenths of a percent
    if (rel < bestRel) { bestRel = rel; best = s; }
  }
  SerialUSB.print(F("P0: "));
  if (bestRel <= 40) {                    // within 4% of a standard rate
    SerialUSB.print(best);
    SerialUSB.print(F(" baud ("));
  } else {
    SerialUSB.print(F("nonstd ("));
  }
  SerialUSB.print(baud);
  SerialUSB.print(F(")\r\n"));            // longest line: "P0: 115200 baud (116197)" + CRLF = 26 B
}

// Locked on P0: repeat P0 -> P2 until the PC sends a byte or ECHO_TIMEOUT_MS pass
// with no character on P0 (then the banner is printed).
// Fast rates (bit <= ~110 us): IRQs are off while a character is on the wire (a
// USB IRQ mid-bit would distort it) and back on in the idle gaps, where USB is
// serviced. Slow rates keep IRQs on throughout. A continuous stream or a line
// stuck low starves USB; the 30 ms cap below hands control back briefly.
static void echo(uint32_t bitTicks) {
  bool quick = bitTicks <= 454;
  uint16_t idleLimit = bitTicks * 6;      // ~12 bit-times of high at ~8 cycles per iteration
  PORTB |= LED | OUT;
  SerialUSB.delay(100);                   // let the lock report out before we go quiet
  SerialUSB.print(F("echo P0>P2\r\n"));
  SerialUSB.delay(50);

  uint16_t n = 0;
  unsigned long lastAct = millis();       // last character seen on P0
  bool act = false, timedOut = false;
  for (;;) {
    if (quick) {
      while (PINB & IN) {                 // idle: line high, IRQs on
        if (++n == 6000) {
          n = 0; usbPoll();
          if (SerialUSB.peek()) goto release;
          if (millis() - lastAct > ECHO_TIMEOUT_MS) { timedOut = true; goto release; }
        }
      }
      PORTB &= ~OUT;                      // start bit: mirror at once, then go quiet
      cli();
      uint16_t idle = 0, total = 0;
      while (idle < idleLimit && ++total < 60000) {
        if (PINB & IN) { PORTB |= OUT; idle++; }
        else           { PORTB &= ~OUT; idle = 0; }
      }
      sei();
      lastAct = millis();
      if (total >= 60000) usbPoll();      // stream/stuck line: give USB a turn
    } else {
      if (PINB & IN) PORTB |= OUT; else { PORTB &= ~OUT; act = true; }
      if (++n == 6000) {
        n = 0; usbPoll();
        if (SerialUSB.peek()) goto release;
        if (act) { act = false; lastAct = millis(); }
        else if (millis() - lastAct > ECHO_TIMEOUT_MS) { timedOut = true; goto release; }
      }
    }
  }
release:
  SerialUSB.flush();
  PORTB |= OUT;
  PORTB &= ~LED;
  SerialUSB.print(timedOut ? F(BANNER) : F("released\r\n"));   // timeout restarts the test phase with the banner
  armed = false; fast = false; last = 0; agree = 0;
}

static void handleFrame() {
  uint32_t span = capture();
  if (!span) { fast = false; return; }

  PINB = LED;                             // toggle activity LED
  uint32_t baud = (TICKS_PER_SEC * SPAN_BITS + span / 2) / span;
  fast = (span / SPAN_BITS) <= 454;       // bit <= ~110 us (>= 9600 baud): safe to block IRQs

  uint32_t now = millis();
  if (now - lastMs > 1500) agree = 0;
  lastMs = now;

  uint32_t d = baud > last ? baud - last : last - baud;
  if (last && d * 25 <= last) {
    if (agree < 250) agree++;
  } else {
    agree = 1;
  }
  last = baud;
  if (agree == 3) {
    report(baud);
    echo(span / SPAN_BITS);
  }
}

void setup() {
  DDRB  &= ~IN;                           // P0 input with pull-up (idle high)
  PORTB |= IN;
  DDRB  |= LED | OUT;                     // P1 LED, P2 echo output (idle high)
  PORTB |= OUT;

  for (uint8_t i = 0; i < 3; i++) {       // 3 rapid flashes: sketch started
    PORTB |= LED;  delay(80);
    PORTB &= ~LED; delay(80);
  }

  SerialUSB.begin();

  GTCCR = 0;
  TCCR1 = _BV(CS11) | _BV(CS10);          // Timer1 free-running at CK/4
  OCR1C = 255;

  SerialUSB.print(F(BANNER));
}

void loop() {
  for (uint16_t i = 0; i < 12000; i++) {  // ~5 ms of tight polling between USB services
    if (PINB & IN) {
      armed = true;
    } else if (armed) {                   // P0 just went low: start bit
      armed = false;
      handleFrame();
      break;
    }
  }
  SerialUSB.refresh();
  if (SerialUSB.available()) {            // any byte from the PC: repeat the banner
    while (SerialUSB.available()) SerialUSB.read();
    SerialUSB.print(F(BANNER));
  }
}
