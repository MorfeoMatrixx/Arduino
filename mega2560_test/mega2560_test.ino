// ATmega2560 PRO (CH340) first-upload test: startup flashes, then heartbeat + serial.
const uint8_t LED = LED_BUILTIN;  // D13 ("L")

void setup() {
  pinMode(LED, OUTPUT);
  for (uint8_t i = 0; i < 3; i++) {  // 3 rapid startup flashes
    digitalWrite(LED, HIGH); delay(80);
    digitalWrite(LED, LOW);  delay(80);
  }
  Serial.begin(115200);
  Serial.println(F("mega2560 up"));
}

void loop() {
  static uint32_t n = 0;
  digitalWrite(LED, HIGH); delay(100);
  digitalWrite(LED, LOW);  delay(900);
  Serial.print(F("beat "));
  Serial.print(n++);
  Serial.print(F(" t="));
  Serial.println(millis());
}
