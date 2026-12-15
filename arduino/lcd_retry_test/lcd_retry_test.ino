// Bare 1602 LCD wiring check: re-initialises the LCD every 2 seconds,
// so touching or pressing a loose wire shows text straight away.
// RS=D21, E=D22, D4=D23, D5=D17, D6=D16, D7=D4  (RW to GND, D0-D3 empty)

const int RS_PIN = 21, E_PIN = 22, D4_PIN = 23, D5_PIN = 17, D6_PIN = 16, D7_PIN = 4;

void pulse() {
  digitalWrite(E_PIN, LOW);  delayMicroseconds(5);
  digitalWrite(E_PIN, HIGH); delayMicroseconds(5);
  digitalWrite(E_PIN, LOW);  delayMicroseconds(100);
}
void nibble(uint8_t n) {
  digitalWrite(D4_PIN, n & 1);
  digitalWrite(D5_PIN, (n >> 1) & 1);
  digitalWrite(D6_PIN, (n >> 2) & 1);
  digitalWrite(D7_PIN, (n >> 3) & 1);
  pulse();
}
void sendByte(uint8_t b, bool data) {
  digitalWrite(RS_PIN, data ? HIGH : LOW);
  nibble(b >> 4);
  nibble(b & 0x0F);
  delayMicroseconds(100);
}
void cmd(uint8_t c) { sendByte(c, false); delay(3); }
void lcdInit() {
  digitalWrite(RS_PIN, LOW);
  digitalWrite(E_PIN, LOW);
  delay(50);
  nibble(0x3); delay(6);
  nibble(0x3); delay(6);
  nibble(0x3); delay(2);
  nibble(0x2); delay(2);
  cmd(0x28);          // 4-bit, 2 lines
  cmd(0x0C);          // display on
  cmd(0x01); delay(3);// clear
  cmd(0x06);
}
void print(uint8_t row, const char* t) {
  cmd(0x80 | (row ? 0x40 : 0x00));
  while (*t) sendByte(*t++, true);
}

void setup() {
  Serial.begin(115200);
  int p[] = {RS_PIN, E_PIN, D4_PIN, D5_PIN, D6_PIN, D7_PIN};
  for (int i = 0; i < 6; i++) pinMode(p[i], OUTPUT);
}

void loop() {
  lcdInit();
  print(0, "LCD works!");
  print(1, "Hello rack");
  Serial.println("LCD init sent");
  delay(2000);
}
