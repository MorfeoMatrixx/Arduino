// Arduino Pro Micro (ATmega32U4, 5 V / 16 MHz) — upload test via the Leonardo core.
// Alternates the two onboard LEDs (RX = pin 17, TX = pin 30, both active-LOW) once a second
// and prints a heartbeat over USB serial so the upload can be confirmed from the laptop.
#ifdef LED_BUILTIN_RX
  const uint8_t LED_RX = LED_BUILTIN_RX;
#else
  const uint8_t LED_RX = 17;
#endif
#ifdef LED_BUILTIN_TX
  const uint8_t LED_TX = LED_BUILTIN_TX;
#else
  const uint8_t LED_TX = 30;
#endif

unsigned long n = 0;

void setup() {
  pinMode(LED_RX, OUTPUT);
  pinMode(LED_TX, OUTPUT);
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 3000) { }   // don't hang forever if nobody opens the port
}

void loop() {
  digitalWrite(LED_RX, LOW);  digitalWrite(LED_TX, HIGH);   // RX LED on, TX LED off
  Serial.print(F("promicro heartbeat ")); Serial.print(n++); Serial.println(F("  RX on"));
  delay(500);
  digitalWrite(LED_RX, HIGH); digitalWrite(LED_TX, LOW);    // RX LED off, TX LED on
  Serial.print(F("promicro heartbeat ")); Serial.print(n++); Serial.println(F("  TX on"));
  delay(500);
}
