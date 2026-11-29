// Digispark (ATtiny85, micronucleus, 16.5 MHz USB clock): onboard LED on P1
// (PB1, active-HIGH) breathes. PB1 is a hardware PWM pin, so analogWrite works.

const uint8_t  LED = 1;                    // P1 = PB1 (use 0 for older rev with LED on P0)
const uint16_t BREATH_MS = 3000;           // one full in+out breath
const uint8_t  STEP_MS   = 10;

// Triangle wave 0..255..0 over BREATH_MS, squared for a perceptual curve.
uint8_t breath(uint16_t t) {
  uint16_t half = BREATH_MS / 2;
  uint32_t tri = (t < half) ? t : (BREATH_MS - t);
  uint32_t lin = tri * 255UL / half;
  return (uint8_t)((lin * lin) / 255UL);
}

void setup() {
  pinMode(LED, OUTPUT);
}

void loop() {
  analogWrite(LED, breath(millis() % BREATH_MS));
  delay(STEP_MS);
}
