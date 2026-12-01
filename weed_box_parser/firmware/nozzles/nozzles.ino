#include <Arduino.h>

// Wire in displayed sector order: left, center, right.
constexpr uint8_t pins[] = {12, 13, 14, 15, 16, 17};
constexpr bool activeHigh = true;
constexpr unsigned long timeoutMs = 1000;
constexpr size_t outputs = sizeof(pins)/sizeof(pins[0]);
bool desired[outputs] = {};
size_t count = 0;
bool invalid = false, cr = false;
unsigned long lastValid = 0;

void applyMask(bool enabled) {
  for (size_t i = 0; i < outputs; ++i) {
    bool on = enabled && desired[i];
    digitalWrite(pins[i], on == activeHigh ? HIGH : LOW);
  }
}

void setup() {
  for (uint8_t pin : pins) {
    digitalWrite(pin, activeHigh ? LOW : HIGH);
    pinMode(pin, OUTPUT);
  }
  applyMask(0);
  // The CH343 USB-to-UART bridge on COM18 is wired to UART0.
  Serial0.begin(115200);
}

void loop() {
  if (millis() - lastValid >= timeoutMs) applyMask(0);
  while (Serial0.available()) {
    char c = Serial0.read();
    if (c == '\n') {
      if (!invalid && count == outputs) {
        applyMask(true);
        Serial0.print("ACK ");
        for (size_t i = 0; i < outputs; ++i) Serial0.print(desired[i] ? '1' : '0');
        Serial0.println();
        lastValid = millis();
      } else {
        applyMask(0);
      }
      count = 0;
      invalid = cr = false;
    } else if (c == '\r' && !cr && count == outputs) {
      cr = true;
    } else if (!cr && count < outputs && (c == '0' || c == '1')) {
      desired[count] = c == '1';
      ++count;
    } else {
      invalid = true;
      applyMask(0);
    }
  }
}


