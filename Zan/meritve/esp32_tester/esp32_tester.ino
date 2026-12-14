#include <Arduino.h>
#include "soc/gpio_reg.h"
#include "soc/soc.h"

const uint8_t pins[8] = {0, 1, 2, 3, 6, 7, 10, 11};
const uint32_t SAMPLE_US = 1000;
const uint32_t MAX_SAMPLES = 65000;
const uint32_t MAX_TIMED_SAMPLES = 40000;
const uint32_t MIN_SAMPLE_US = 10;
const uint32_t MAX_SAMPLE_US = 1000000;

// Testni impulz na povezavi GPIO0 -> PA0: po 2 s, dolg 10 ms.
const uint32_t PULSE_START = 2000;
const uint32_t PULSE_END = 2010;

uint8_t samples[MAX_SAMPLES];
uint32_t sampleTimes[MAX_TIMED_SAMPLES];

void configureInputs(unsigned pull) {
  uint8_t mode = pull == 1 ? INPUT_PULLDOWN : pull == 2 ? INPUT_PULLUP : INPUT;
  for (int ch = 0; ch < 8; ch++) pinMode(pins[ch], mode);
}

uint8_t readInputs() {
  // En posnetek registra za vseh osem vhodov hkrati.
  uint32_t levels = REG_READ(GPIO_IN_REG);
  uint8_t value = 0;
  for (int ch = 0; ch < 8; ch++) {
    value |= ((levels >> pins[ch]) & 1U) << ch;
  }
  return value;
}

void setup() {
  Serial.begin(115200);
  configureInputs(0);
  Serial.println("READY");
}

void capture(uint32_t count, bool testPulse) {
  configureInputs(0);
  uint32_t nextTime = micros();

  for (uint32_t i = 0; i < count; i++) {
    while ((int32_t)(micros() - nextTime) < 0) {
    }

    if (testPulse && i == PULSE_START) {
      digitalWrite(pins[0], HIGH);
      pinMode(pins[0], OUTPUT);
    }
    if (testPulse && i == PULSE_END) {
      // PA0 ima pull-down; ko izhod sprostimo, se signal vrne na 0.
      pinMode(pins[0], INPUT);
    }

    samples[i] = readInputs();
    nextTime += SAMPLE_US;
  }

  Serial.printf("DATA %lu\n", (unsigned long)count);
  Serial.write(samples, count);
  Serial.flush();
}

void captureTimed(uint32_t stepUs, uint32_t count, unsigned pull) {
  if (stepUs < MIN_SAMPLE_US || stepUs > MAX_SAMPLE_US ||
      count < 2 || count > MAX_TIMED_SAMPLES || pull > 2 ||
      (uint64_t)stepUs * count > 600000000ULL) {
    Serial.println("ERR Invalid capture settings");
    return;
  }
  configureInputs(pull);
  uint32_t start = micros();
  uint32_t nextTime = start;
  uint32_t missed = 0;
  uint32_t maxLate = 0;
  for (uint32_t i = 0; i < count; i++) {
    while ((int32_t)(micros() - nextTime) < 0) {
    }
    uint32_t now = micros();
    uint32_t late = now - nextTime;
    if (late > maxLate) maxLate = late;
    if (late >= stepUs) {
      missed += late / stepUs;
      nextTime = now;
    }
    sampleTimes[i] = now - start;
    samples[i] = readInputs();
    nextTime += stepUs;
  }
  Serial.printf("DATA2 %lu %lu %lu %lu %lu\n",
                (unsigned long)count, (unsigned long)stepUs,
                (unsigned long)missed, (unsigned long)maxLate,
                (unsigned long)(sampleTimes[count - 1] + stepUs));
  // Little-endian uint32 casi, nato uint8 stanja.
  Serial.write((const uint8_t *)sampleTimes, count * sizeof(uint32_t));
  Serial.write(samples, count);
  Serial.flush();
}

void handleCommand(const char *command) {
  unsigned long stepUs, count;
  unsigned pull;
  if (sscanf(command, "CAP %lu %lu %u", &stepUs, &count, &pull) == 3) {
    captureTimed(stepUs, count, pull);
  } else {
    Serial.println("ERR Unknown command");
  }
}

void loop() {
  static char command[80];
  static unsigned length = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    if (length == 0 && ch == '?') {
      Serial.printf("LA2 8 %lu %lu %lu ", (unsigned long)MAX_TIMED_SAMPLES,
                    (unsigned long)MIN_SAMPLE_US, (unsigned long)MAX_SAMPLE_US);
      for (int i = 0; i < 8; i++) {
        if (i) Serial.print(',');
        Serial.print(pins[i]);
      }
      Serial.println();
    } else if (length == 0 && ch == '1') {
      capture(65000, false);
    } else if (length == 0 && ch == '2') {
      capture(30000, false);
    } else if (length == 0 && ch == '3') {
      capture(30000, true);
    } else if (ch == '\n') {
      if (length) {
        command[length] = '\0';
        handleCommand(command);
        length = 0;
      }
    } else if (ch != '\r') {
      if (length < sizeof(command) - 1) {
        command[length++] = ch;
      } else {
        length = 0;
        Serial.println("ERR Command too long");
      }
    }
  }
  delay(1);
}
