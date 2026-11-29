#pragma once
// ============================================================================
// shiftleds.h - 3 discrete LEDs that light progressively with engine RPM
//
// Wiring (active-low, SHIFTLED_ACTIVE_LOW 1):  3V3 -> resistor -> LED anode,
//                                              LED cathode -> GPIO  (LOW = lit)
// Wiring (active-high, SHIFTLED_ACTIVE_LOW 0): GPIO -> resistor -> LED anode,
//                                              LED cathode -> GND   (HIGH = lit)
// Resistor ~220-330 ohm for a standard LED at 3.3 V.
// ============================================================================
#include <Arduino.h>

// ---------------- Pins - SET THESE (avoid display, CAN, I2C, touch, and on the
// S3 N16R8 also GPIO 35/36/37, which the octal PSRAM uses) ----------------
#define SHIFTLED_PIN_1        4
#define SHIFTLED_PIN_2        5
#define SHIFTLED_PIN_3        6
#define SHIFTLED_PIN_AUX      7
// ---------------- Polarity ----------------
#define SHIFTLED_ACTIVE_LOW   1       // 1 = pin LOW lights the LED, 0 = pin HIGH lights it

// ---------------- Thresholds (RPM) ----------------
#define SHIFTLED_RPM_1        4500    // LED 1 on
#define SHIFTLED_RPM_2        5500    // LED 2 on
#define SHIFTLED_RPM_3        6300    // LED 3 on
#define SHIFTLED_RPM_AUX      6300    // AUX LED on
#define SHIFTLED_HYST_RPM     150     // turns off this far below its threshold (no flicker)
#define SHIFTLED_CUMULATIVE   1       // 1 = LEDs stack (1, then 1+2, then 1+2+3); 0 = only the highest lit

// Flash all three at/above this RPM (shift now). 0 = disabled.
#define SHIFTLED_FLASH_RPM    6600
#define SHIFTLED_FLASH_MS     100     // flash half-period

// ---------------- Safety ----------------
#define SHIFTLED_STALE_MS     500     // no new RPM for this long (CAN lost) -> all LEDs off

class ShiftLeds {
public:
  void begin() {
    for (int i = 0; i < 3; i++) {
      pinMode(_pin[i], OUTPUT);
    }
    allOff();
  }

  // Call whenever a new RPM value is decoded from CAN.
  void setRPM(float rpm) {
    _rpm = rpm;
    _lastRx = millis();
    _fresh = true;
  }

  // Call every loop().
  void update() {
    uint32_t now = millis();
    if (!_fresh || (now - _lastRx) > SHIFTLED_STALE_MS) {
      for (int i = 0; i < 3; i++) _on[i] = false;
      allOff();
      return;
    }

    // Per-LED state with hysteresis
    for (int i = 0; i < 3; i++) {
      if (!_on[i] && _rpm >= _thr[i])                        _on[i] = true;
      else if (_on[i] && _rpm < (_thr[i] - SHIFTLED_HYST_RPM)) _on[i] = false;
    }

    bool out[3];
#if SHIFTLED_CUMULATIVE
    for (int i = 0; i < 3; i++) out[i] = _on[i];
#else
    int top = -1;
    for (int i = 0; i < 3; i++) if (_on[i]) top = i;
    for (int i = 0; i < 3; i++) out[i] = (i == top);
#endif

#if SHIFTLED_FLASH_RPM > 0
    if (_rpm >= SHIFTLED_FLASH_RPM) {
      bool phase = ((now / SHIFTLED_FLASH_MS) & 1) == 0;
      for (int i = 0; i < 3; i++) out[i] = phase;
    }
#endif

    for (int i = 0; i < 3; i++) drive(i, out[i]);
  }

private:
  const uint8_t _pin[4] = {SHIFTLED_PIN_1, SHIFTLED_PIN_2, SHIFTLED_PIN_3, SHIFTLED_PIN_AUX};
  const int     _thr[4] = {SHIFTLED_RPM_1, SHIFTLED_RPM_2, SHIFTLED_RPM_3, SHIFTLED_RPM_AUX};
  bool     _on[4] = {false, false, false, false};
  float    _rpm = 0;
  uint32_t _lastRx = 0;
  bool     _fresh = false;

  void drive(int i, bool lit) {
    digitalWrite(_pin[i], (lit ^ (SHIFTLED_ACTIVE_LOW != 0)) ? HIGH : LOW);
  }

  void allOff() {
    for (int i = 0; i < 3; i++) drive(i, false);
  }
};
