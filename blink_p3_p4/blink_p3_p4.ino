// ATtiny85 @ 1 MHz internal (factory fuses): alternate LEDs on PB3 (pin 3) and PB4 (pin 4).
// ATTinyCore pin numbers equal the PB numbers: 3 = physical pin 2, 4 = physical pin 3.
const uint8_t LED_A = 3;
const uint8_t LED_B = 4;

void setup() {
  pinMode(LED_A, OUTPUT);
  pinMode(LED_B, OUTPUT);
}

void loop() {
  digitalWrite(LED_A, HIGH);
  digitalWrite(LED_B, LOW);
  delay(500);
  digitalWrite(LED_A, LOW);
  digitalWrite(LED_B, HIGH);
  delay(500);
}
