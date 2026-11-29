// Pro Micro (ATmega32U4, 5 V / 16 MHz): RX/TX LEDs breathe in antiphase,
// PWM generated in a Timer1 interrupt so Serial printing cannot disturb it.
// Prints "RX:<0-255>,TX:<0-255>" every 10 ms for the IDE Serial Plotter.
// RX LED = PB0 (pin 17), TX LED = PD5 (pin 30); both active-LOW.

const uint16_t BREATH_MS = 3000;           // one full in+out breath per LED
const uint8_t  STEP_MS   = 10;             // brightness update / print interval

volatile uint8_t levelRx = 0, levelTx = 0; // 0..255 (single bytes: atomic)

// Timer1 CTC, OCR1A = 255 -> ISR at 62.5 kHz. 7-bit PWM counter -> 488 Hz.
ISR(TIMER1_COMPA_vect) {
  static uint8_t cnt = 0;
  cnt = (cnt + 1) & 0x7F;
  uint8_t rx = levelRx >> 1, tx = levelTx >> 1;   // 0..127
  if (cnt < rx) PORTB &= ~_BV(0); else PORTB |= _BV(0);   // LOW = on
  if (cnt < tx) PORTD &= ~_BV(5); else PORTD |= _BV(5);
}

// Triangle wave 0..255..0 over BREATH_MS, shifted by phase, squared for a
// perceptual curve.
uint8_t breath(uint16_t t, uint16_t phase) {
  uint16_t p = (t + phase) % BREATH_MS;
  uint16_t half = BREATH_MS / 2;
  uint32_t tri = (p < half) ? p : (BREATH_MS - p);
  uint32_t lin = tri * 255UL / half;
  return (uint8_t)((lin * lin) / 255UL);
}

void setup() {
  DDRB  |= _BV(0);  PORTB |= _BV(0);       // RX LED pin output, off
  DDRD  |= _BV(5);  PORTD |= _BV(5);       // TX LED pin output, off
  Serial.begin(115200);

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
    uint16_t t = now % BREATH_MS;
    uint8_t rx = breath(t, 0);
    uint8_t tx = breath(t, BREATH_MS / 2);
    levelRx = rx;
    levelTx = tx;
    if (Serial && Serial.availableForWrite() >= 20) {
      Serial.print(F("RX:")); Serial.print(rx);
      Serial.print(F(",TX:")); Serial.println(tx);
    }
  }
}
