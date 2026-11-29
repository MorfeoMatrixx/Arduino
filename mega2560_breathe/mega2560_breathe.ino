// Mega 2560 PRO (ATmega2560, 5 V / 16 MHz): onboard D13 LED "breathes".
// D13 (PB7 / OC0A) is a hardware PWM pin on the Mega, so analogWrite() is used.
// Startup: 3 rapid flashes, then a serial identification line.

const uint8_t  LED       = LED_BUILTIN;    // D13 ("L"), active-HIGH
const uint16_t BREATH_MS = 3000;           // one full in+out breath
const uint8_t  STEP_MS   = 10;             // brightness update interval

// Triangle wave 0..255..0 over BREATH_MS, squared for a perceptual curve.
uint8_t breath(uint16_t t) {
  uint16_t half = BREATH_MS / 2;
  uint32_t tri = (t < half) ? t : (BREATH_MS - t);
  uint32_t lin = tri * 255UL / half;
  return (uint8_t)((lin * lin) / 255UL);
}

void setup() {
  pinMode(LED, OUTPUT);
  for (uint8_t i = 0; i < 3; i++) {        // 3 rapid startup flashes
    digitalWrite(LED, HIGH); delay(80);
    digitalWrite(LED, LOW);  delay(80);
  }
  Serial.begin(115200);
  Serial.println(F("mega2560 up"));
}

void loop() {
  static uint32_t lastStep = 0;
  uint32_t now = millis();
  if (now - lastStep >= STEP_MS) {
    lastStep = now;
    analogWrite(LED, breath(now % BREATH_MS));
  }
}
