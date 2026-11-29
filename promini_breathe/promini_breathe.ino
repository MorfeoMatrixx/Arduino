// Arduino Pro Mini (ATmega328P, 5 V / 16 MHz): onboard D13 LED "breathes".
// D13 (PB5) is not a PWM pin, so PWM is generated in a Timer1 interrupt.
// D13 LED is active-HIGH on the Pro Mini.

const uint16_t BREATH_MS = 3000;           // one full in+out breath
const uint8_t  STEP_MS   = 10;             // brightness update interval

volatile uint8_t level = 0;                // 0..255

// Timer1 CTC, OCR1A = 255 -> ISR at 62.5 kHz. 7-bit PWM counter -> 488 Hz.
ISR(TIMER1_COMPA_vect) {
  static uint8_t cnt = 0;
  cnt = (cnt + 1) & 0x7F;
  if (cnt < (level >> 1)) PORTB |= _BV(5); else PORTB &= ~_BV(5);
}

// Triangle wave 0..255..0 over BREATH_MS, squared for a perceptual curve.
uint8_t breath(uint16_t t) {
  uint16_t half = BREATH_MS / 2;
  uint32_t tri = (t < half) ? t : (BREATH_MS - t);
  uint32_t lin = tri * 255UL / half;
  return (uint8_t)((lin * lin) / 255UL);
}

void setup() {
  DDRB  |= _BV(5);  PORTB &= ~_BV(5);      // D13 output, off
  noInterrupts();
  TCCR1A = 0;
  TCCR1B = _BV(WGM12) | _BV(CS10);         // CTC, no prescaler
  OCR1A  = 255;
  TIMSK1 = _BV(OCIE1A);
  interrupts();
}

void loop() {
  static uint32_t lastStep = 0;
  uint32_t now = millis();
  if (now - lastStep >= STEP_MS) {
    lastStep = now;
    level = breath(now % BREATH_MS);
  }
}
