// Pro Micro (ATmega32U4, 5 V / 16 MHz): RX and TX LEDs "breathe" in antiphase.
// Both LEDs are active-LOW and not on PWM pins, so brightness is software PWM.

#ifdef LED_BUILTIN_RX
  const uint8_t LED_RX = LED_BUILTIN_RX;   // PB0, pin 17
#else
  const uint8_t LED_RX = 17;
#endif
#ifdef LED_BUILTIN_TX
  const uint8_t LED_TX = LED_BUILTIN_TX;   // PD5, pin 30
#else
  const uint8_t LED_TX = 30;
#endif

const uint16_t BREATH_MS = 3000;           // one full in+out breath per LED
const uint8_t  STEP_MS   = 10;             // brightness update interval

uint8_t levelRx = 0, levelTx = 0;          // 0..255

// Triangle wave 0..255..0 over BREATH_MS, shifted by phase (0..BREATH_MS-1),
// squared for a perceptual (gamma-ish) curve.
uint8_t breath(uint16_t t, uint16_t phase) {
  uint16_t p = (t + phase) % BREATH_MS;
  uint16_t half = BREATH_MS / 2;
  uint32_t tri = (p < half) ? p : (BREATH_MS - p);   // 0..half
  uint32_t lin = tri * 255UL / half;                 // 0..255
  return (uint8_t)((lin * lin) / 255UL);
}

void setup() {
  pinMode(LED_RX, OUTPUT);
  pinMode(LED_TX, OUTPUT);
  digitalWrite(LED_RX, HIGH);              // off
  digitalWrite(LED_TX, HIGH);
}

void loop() {
  static uint32_t lastStep = 0;
  uint32_t now = millis();
  if (now - lastStep >= STEP_MS) {
    lastStep = now;
    uint16_t t = now % BREATH_MS;
    levelRx = breath(t, 0);
    levelTx = breath(t, BREATH_MS / 2);    // opposite phase -> alternating
  }
  // 8-bit PWM counter, 2 ms period (~488 Hz); LED on while counter < level.
  uint8_t pwm = (uint8_t)(micros() >> 3);
  digitalWrite(LED_RX, pwm < levelRx ? LOW : HIGH);
  digitalWrite(LED_TX, pwm < levelTx ? LOW : HIGH);
}
