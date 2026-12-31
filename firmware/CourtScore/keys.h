// keys.h - the board's 3-way thumb wheel (rocker), read through the PCA9557 I/O expander
//
// The wheel is wired to PCA9557 IO1 (K1), IO3 (K2) and IO2 (K3). Seengreat does not say which
// physical direction is which, so the mapping below is a guess: K1 = up, K2 = press, K3 = down.
// The sketch prints "key: UP / DOWN / PRESS" on the serial monitor; if a direction comes out
// wrong, swap the bit values in KEY_BITS.
#pragma once
#include <Arduino.h>
#include <Wire.h>

namespace keys {

enum Event : uint8_t { NONE, UP, DOWN, PRESS, HOLD };   // HOLD = press held ~1 s

//                          UP        PRESS     DOWN
constexpr uint8_t KEY_BITS[3] = { 1 << 1,   1 << 3,   1 << 2 };
constexpr uint32_t POLL_MS = 15, DEBOUNCE_MS = 25, HOLD_MS = 1000;
constexpr uint32_t REPEAT_DELAY_MS = 450, REPEAT_MS = 120;   // up/down auto-repeat while held

static uint8_t addr = 0, idle = 0xFF, stable = 0xFF, lastRaw = 0xFF;
static uint32_t lastPoll = 0, changeAt = 0, downAt[3] = {0}, lastRep[3] = {0};
static bool holdFired = false;

static bool readInputs(uint8_t &v) {
  Wire.beginTransmission(addr); Wire.write(0x00);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, 1) != 1) return false;
  v = Wire.read(); return true;
}

static bool begin(uint8_t a) {
  addr = a;
  if (!addr) { Serial.println("keys: no PCA9557 found, wheel disabled"); return false; }
  Wire.beginTransmission(addr); Wire.write(0x03); Wire.endTransmission(false);   // read config
  uint8_t cfg = 0xFF;
  if (Wire.requestFrom((int)addr, 1) == 1) cfg = Wire.read();
  Wire.beginTransmission(addr); Wire.write(0x02); Wire.write(0x00); Wire.endTransmission();   // no polarity inversion
  Wire.beginTransmission(addr); Wire.write(0x03); Wire.write(cfg | 0x0E); Wire.endTransmission(); // IO1..3 inputs
  uint8_t v; if (readInputs(v)) idle = stable = lastRaw = v;   // whatever it reads now is "not pressed"
  return true;
}

static bool isDown(uint8_t k) { return ((stable ^ idle) & KEY_BITS[k]) != 0; }

// Call every loop; returns at most one event.
static Event poll() {
  if (!addr) return NONE;
  uint32_t now = millis();
  if (now - lastPoll < POLL_MS) return NONE;
  lastPoll = now;
  uint8_t raw;
  if (!readInputs(raw)) return NONE;
  if (raw != lastRaw) { lastRaw = raw; changeAt = now; return NONE; }
  if (now - changeAt < DEBOUNCE_MS) return NONE;

  if (raw != stable) {
    uint8_t was = stable; stable = raw;
    for (uint8_t k = 0; k < 3; k++) {
      bool before = ((was ^ idle) & KEY_BITS[k]) != 0, after = isDown(k);
      if (!before && after) {                       // pressed
        downAt[k] = lastRep[k] = now;
        if (k == 1) { holdFired = false; continue; }
        return k == 0 ? UP : DOWN;                  // up/down act on press for snappy menus
      }
      if (before && !after && k == 1 && !holdFired) return PRESS;   // press acts on release
    }
    return NONE;
  }
  // held keys
  if (isDown(1) && !holdFired && now - downAt[1] >= HOLD_MS) { holdFired = true; return HOLD; }
  for (uint8_t k : {0, 2}) {
    if (isDown(k) && now - downAt[k] >= REPEAT_DELAY_MS && now - lastRep[k] >= REPEAT_MS) {
      lastRep[k] = now; return k == 0 ? UP : DOWN;
    }
  }
  return NONE;
}

static const char *name(Event e) {
  switch (e) { case UP: return "UP"; case DOWN: return "DOWN"; case PRESS: return "PRESS"; case HOLD: return "HOLD"; default: return "-"; }
}

} // namespace keys
