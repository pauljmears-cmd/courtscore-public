// panel.h - indoor and outdoor screen profiles
//
// One firmware drives both CourtScore screens. The only differences are the panel
// settings below, so instead of two separate builds the board stores which screen
// it is ("var" in its settings) and picks the matching profile at power-up.
//
// The iPhone app asks "Indoor or outdoor screen?" when you install firmware and
// sends the answer with the update, and you can change it later in the app's
// Settings. Fill in the OUTDOOR values to match the panel you've been prototyping
// with outdoors (driver chip, clock speed, etc.).
#pragma once
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

struct PanelProfile {
  const char *name;
  uint8_t chain;                          // panels side by side: 1 = 64x32, 2 = 128x32
  HUB75_I2S_CFG::shift_driver driver;     // SHIFTREG, FM6124, FM6126A, ICN2038S, MBI5124, SM5266P, DP3246_SM5368
  HUB75_I2S_CFG::clk_speed speed;         // HZ_8M, HZ_16M, HZ_20M
  bool clkphase;                          // false fixes a picture shifted by one pixel on some panels
  uint8_t latchBlanking;                  // 1-4; raise if you see ghosting
  uint8_t minRefresh;                     // Hz; raise if a phone camera shows flicker
  uint8_t maxBright;                      // % cap (outdoor panels can draw a lot of current)
  bool swapGreenBlue;                     // some panels have the G and B lines swapped
};

enum Variant : uint8_t { VAR_INDOOR = 0, VAR_OUTDOOR = 1, VAR_COUNT };

constexpr PanelProfile PANELS[VAR_COUNT] = {
  // INDOOR: two P4 64x32 panels chained side by side (128x32)
  { "INDOOR",  2, HUB75_I2S_CFG::SHIFTREG, HUB75_I2S_CFG::HZ_8M,  true, 1, 60,  100, false },
  // OUTDOOR: TODO - replace with the settings from your outdoor prototype
  { "OUTDOOR", 1, HUB75_I2S_CFG::FM6126A,  HUB75_I2S_CFG::HZ_8M,  true, 2, 90,  100, false },
};
