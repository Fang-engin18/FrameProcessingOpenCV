#include <Arduino.h>

// Wire in displayed sector order: left, center, right.
constexpr uint8_t pins[] = {12, 13, 14};
constexpr bool activeHigh = true;
constexpr unsigned long timeoutMs = 1000;
uint8_t mask = 0, count = 0;
bool invalid = false, cr = false;
unsigned long lastValid = 0;

void applyMask(uint8_t bits) {
  for (uint8_t i = 0; i < 3; ++i) {
    bool on = bits & (1u << i);
    digitalWrite(pins[i], on == activeHigh ? HIGH : LOW);
  }
}

void setup() {
  for (uint8_t pin : pins) {
    digitalWrite(pin, activeHigh ? LOW : HIGH);
    pinMode(pin, OUTPUT);
  }
  applyMask(0);
  Serial.begin(115200);
}

void loop() {
  if (millis() - lastValid >= timeoutMs) applyMask(0);
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      if (!invalid && count == 3) {
        applyMask(mask);
        lastValid = millis();
      } else {
        applyMask(0);
      }
      count = mask = 0;
      invalid = cr = false;
    } else if (c == '\r' && !cr && count == 3) {
      cr = true;
    } else if (!cr && count < 3 && (c == '0' || c == '1')) {
      if (c == '1') mask |= 1u << count;
      ++count;
    } else {
      invalid = true;
      applyMask(0);
    }
  }
}
