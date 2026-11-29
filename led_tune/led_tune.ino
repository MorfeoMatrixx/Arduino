// RGB LED tuning helper for the ESP-12 freezer module (common cathode LED).
// Send a line "R G B" (each 0-255) at 9600 baud and the LED shows that colour.
// Driven by ~/Electronics/MCU_DEV/tools/mcu-led-tune.sh.

const uint8_t PIN_R = 15;
const uint8_t PIN_G = 12;
const uint8_t PIN_B = 13;
const bool LED_COMMON_ANODE = false;   // same as freezer_temp.ino: a HIGH pin lights its colour

void setLed(uint8_t r, uint8_t g, uint8_t b) {
  if (LED_COMMON_ANODE) { r = 255 - r; g = 255 - g; b = 255 - b; }
  analogWrite(PIN_R, r);
  analogWrite(PIN_G, g);
  analogWrite(PIN_B, b);
}

void setup() {
  analogWriteRange(255);
  pinMode(PIN_R, OUTPUT); pinMode(PIN_G, OUTPUT); pinMode(PIN_B, OUTPUT);
  setLed(0, 0, 0);

  // Startup feedback: 3 rapid white flashes
  for (uint8_t i = 0; i < 3; i++) {
    setLed(255, 255, 255); delay(80);
    setLed(0, 0, 0);       delay(80);
  }

  Serial.begin(9600);
  Serial.println();
  Serial.println("led_tune ready: send 'R G B' (0-255 each)");
}

void loop() {
  if (!Serial.available()) return;
  String line = Serial.readStringUntil('\n');
  int r, g, b;
  if (sscanf(line.c_str(), "%d %d %d", &r, &g, &b) == 3) {
    r = constrain(r, 0, 255); g = constrain(g, 0, 255); b = constrain(b, 0, 255);
    setLed(r, g, b);
    Serial.printf("OK %d %d %d\n", r, g, b);
  } else {
    Serial.println("ERR");
  }
}
