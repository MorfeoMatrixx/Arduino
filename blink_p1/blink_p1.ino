// ATtiny85 @ 8 MHz internal: blink the onboard LED on PB1 (pin 1 = physical pin 6).
// Note: PB1 is also the ISP MISO line, so the LED flickers while uploading — normal.
const uint8_t LED = 1;

void setup() {
  pinMode(LED, OUTPUT);
}

void loop() {
  digitalWrite(LED, HIGH);
  delay(500);
  digitalWrite(LED, LOW);
  delay(500);
}
