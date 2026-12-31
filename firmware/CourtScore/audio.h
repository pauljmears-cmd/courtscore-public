// audio.h - announcer for the Seengreat RGB Matrix HUB75 S3
//
// Signal path:  micro-SD WAV clip -> ESP32-S3 I2S -> ES8311 codec -> NS4150 amp -> speaker
//
// Clips live on the micro-SD card as /voice/<name>.wav, 16-bit PCM, mono, 22050 Hz
// (generate them with tools/make_voice_clips.py). A missing clip plays a short beep instead,
// so the board still gives audible feedback with no SD card fitted.
//
// A clip name may list fallbacks separated by '|': "name_PAUL|player_one" plays
// /voice/name_PAUL.wav if it exists, otherwise /voice/player_one.wav.
//
// ES8311 register sequence adapted from Espressif's es8311 component (esp-bsp, Apache-2.0),
// via the ICBizLabs MatrixClock project, which runs on this same board.
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <ESP_I2S.h>

namespace audio {

// ---- board pins (Seengreat wiki 214) ----------------------------------------
constexpr int PIN_MCLK = 38, PIN_BCLK = 48, PIN_LRCK = 21, PIN_DOUT = 14, PIN_DIN = 47;
constexpr int PIN_PA_EN = 3;                      // NS4150 speaker amp, active high
constexpr int SD_MISO = 42, SD_CLK = 41, SD_MOSI = 40, SD_CS = 39;
constexpr uint32_t RATE = 22050;

// ---- state -------------------------------------------------------------------
static I2SClass i2s;
static uint8_t codecAddr = 0;
static bool ready = false, sdOk = false;
static volatile bool muted = false;
static volatile bool abortPlay = false;
static uint8_t volumePct = 70;

constexpr int MAX_CLIPS = 10, CLIP_LEN = 32;
struct Request { uint8_t n; char clip[MAX_CLIPS][CLIP_LEN]; };
static QueueHandle_t queue = nullptr;

// ---- I2C helpers -------------------------------------------------------------
static bool wr(uint8_t a, uint8_t r, uint8_t v) {
  Wire.beginTransmission(a); Wire.write(r); Wire.write(v);
  return Wire.endTransmission() == 0;
}
static bool rd(uint8_t a, uint8_t r, uint8_t &v) {
  Wire.beginTransmission(a); Wire.write(r);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)a, 1) != 1) return false;
  v = Wire.read(); return true;
}
static bool upd(uint8_t a, uint8_t r, uint8_t mask, uint8_t val) {
  uint8_t v; if (!rd(a, r, v)) return false;
  return wr(a, r, (uint8_t)((v & ~mask) | (val & mask)));
}

// ES8311 answers chip ID 0x83 0x11 at registers 0xFD/0xFE
static bool isES8311(uint8_t a) {
  uint8_t id1 = 0, id2 = 0;
  return rd(a, 0xFD, id1) && rd(a, 0xFE, id2) && id1 == 0x83 && id2 == 0x11;
}

static bool es8311Init(uint8_t a) {
  bool ok = true;
  ok &= wr(a, 0x00, 0x1F); delay(20);
  ok &= wr(a, 0x00, 0x00);
  ok &= wr(a, 0x00, 0x80);
  ok &= wr(a, 0x01, 0x3F);            // clocks on, MCLK from pin
  ok &= upd(a, 0x06, 0x20, 0x00);     // BCLK not inverted
  ok &= upd(a, 0x02, 0xF8, 0x00);     // pre_div 1, x1
  ok &= wr(a, 0x05, 0x00);            // adc/dac div 1
  ok &= upd(a, 0x03, 0x7F, 0x10);     // adc osr
  ok &= upd(a, 0x04, 0x7F, 0x10);     // dac osr
  ok &= upd(a, 0x07, 0x3F, 0x00);     // lrck_h
  ok &= wr(a, 0x08, 0xFF);            // lrck_l (divide 256)
  ok &= upd(a, 0x06, 0x1F, 0x03);     // bclk_div 4
  ok &= upd(a, 0x00, 0x40, 0x00);     // I2S slave
  ok &= upd(a, 0x09, 0x1C, 0x0C);     // 16-bit I2S in
  ok &= upd(a, 0x0A, 0x1C, 0x0C);     // 16-bit I2S out
  ok &= wr(a, 0x0D, 0x01);            // analog power up
  ok &= wr(a, 0x0E, 0x02);
  ok &= wr(a, 0x12, 0x00);            // DAC power up
  ok &= wr(a, 0x13, 0x10);            // output driver on
  ok &= wr(a, 0x1C, 0x6A);
  ok &= wr(a, 0x37, 0x08);
  ok &= wr(a, 0x45, 0x00);
  ok &= upd(a, 0x31, 0x60, 0x00);     // DAC un-muted (we mute with the amp instead)
  return ok;
}

// 0.5 dB per step; 0xBF = 0 dB. 100 % -> 0 dB, 50 % -> -25 dB, 0 % -> off
static void setVolume(uint8_t pct) {
  if (pct > 100) pct = 100;
  volumePct = pct;
  if (codecAddr) wr(codecAddr, 0x32, pct == 0 ? 0 : (uint8_t)(0xBF - (100 - pct)));
}
static void setMuted(bool m) { muted = m; if (m) abortPlay = true; }

// ---- playback (runs in the audio task) ---------------------------------------
static int16_t frameBuf[512 * 2];

static void writeSilence(uint32_t ms) {
  memset(frameBuf, 0, sizeof(frameBuf));
  uint32_t frames = RATE * ms / 1000;
  while (frames) { uint32_t n = min<uint32_t>(frames, 512); i2s.write((uint8_t*)frameBuf, n * 4); frames -= n; }
}

static void beep(float hz = 880, uint32_t ms = 120) {
  uint32_t frames = RATE * ms / 1000, done = 0;
  float ph = 0, inc = 2 * PI * hz / RATE;
  while (done < frames && !abortPlay) {
    uint32_t n = min<uint32_t>(frames - done, 512);
    for (uint32_t i = 0; i < n; i++) {
      float env = min(1.0f, min((done + i) / 200.0f, (frames - done - i) / 200.0f));
      int16_t s = (int16_t)(sinf(ph) * 9000 * env); ph += inc;
      frameBuf[i * 2] = frameBuf[i * 2 + 1] = s;
    }
    i2s.write((uint8_t*)frameBuf, n * 4); done += n;
  }
}

// Plays /voice/<name>.wav. Returns false if the file is missing or not 16-bit PCM.
static bool playFile(const char *name) {
  if (!sdOk) return false;
  char path[48]; snprintf(path, sizeof(path), "/voice/%s.wav", name);
  File f = SD.open(path);
  if (!f) return false;
  char id[4]; uint32_t sz; uint16_t fmt = 0, ch = 1, bits = 16; uint32_t rate = RATE;
  if (f.read((uint8_t*)id, 4) != 4 || memcmp(id, "RIFF", 4)) { f.close(); return false; }
  f.seek(12);
  uint32_t dataLeft = 0;
  while (f.available()) {                                  // walk the chunks to "fmt " and "data"
    if (f.read((uint8_t*)id, 4) != 4 || f.read((uint8_t*)&sz, 4) != 4) break;
    if (!memcmp(id, "fmt ", 4)) {
      uint8_t b[16]; f.read(b, 16);
      fmt = b[0] | b[1] << 8; ch = b[2] | b[3] << 8;
      rate = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24; bits = b[14] | b[15] << 8;
      if (sz > 16) f.seek(f.position() + sz - 16);
    } else if (!memcmp(id, "data", 4)) { dataLeft = sz; break; }
    else f.seek(f.position() + sz + (sz & 1));
  }
  if (fmt != 1 || bits != 16 || !dataLeft) { f.close(); Serial.printf("audio: %s is not 16-bit PCM\n", path); return false; }
  if (rate != RATE) Serial.printf("audio: %s is %u Hz (expected %u), pitch will be off\n", path, rate, RATE);

  int16_t in[512 * 2];
  while (dataLeft && !abortPlay) {
    uint32_t want = min<uint32_t>(dataLeft, ch == 1 ? 1024 : 2048);
    int got = f.read((uint8_t*)in, want);
    if (got <= 0) break;
    dataLeft -= got;
    uint32_t frames = got / (2 * ch);
    for (uint32_t i = 0; i < frames; i++) {
      frameBuf[i * 2]     = ch == 1 ? in[i] : in[i * 2];
      frameBuf[i * 2 + 1] = ch == 1 ? in[i] : in[i * 2 + 1];
    }
    i2s.write((uint8_t*)frameBuf, frames * 4);
  }
  f.close();
  return true;
}

// "a|b|c": play the first alternative that exists, beep if none do
static void playClip(const char *spec) {
  if (!strcmp(spec, "#beep")) { beep(); return; }
  if (!strcmp(spec, "#chime")) { beep(660, 140); beep(990, 220); return; }
  char buf[CLIP_LEN]; strlcpy(buf, spec, sizeof(buf));
  char *save = nullptr;
  for (char *t = strtok_r(buf, "|", &save); t; t = strtok_r(nullptr, "|", &save))
    if (playFile(t)) return;
  beep();
}

static void task(void *) {
  Request r;
  for (;;) {
    if (xQueueReceive(queue, &r, portMAX_DELAY) != pdTRUE) continue;
    abortPlay = false;
    if (muted) continue;
    digitalWrite(PIN_PA_EN, HIGH);
    writeSilence(30);                                     // let the amp settle (avoids a pop)
    for (uint8_t i = 0; i < r.n && !abortPlay; i++) { playClip(r.clip[i]); writeSilence(70); }
    writeSilence(60);
    if (uxQueueMessagesWaiting(queue) == 0) digitalWrite(PIN_PA_EN, LOW);
  }
}

// ---- public API --------------------------------------------------------------
// Queue an announcement. A newer one interrupts whatever is still playing,
// so rapid taps never build up a backlog of stale calls.
static void say(std::initializer_list<const char*> clips) {
  if (!ready || muted) return;
  Request r{};
  for (const char *c : clips) { if (r.n >= MAX_CLIPS) break; strlcpy(r.clip[r.n++], c, CLIP_LEN); }
  abortPlay = true;
  xQueueOverwrite(queue, &r);
}
static void sayList(const char clips[][CLIP_LEN], uint8_t n) {
  if (!ready || muted) return;
  Request r{}; r.n = min<uint8_t>(n, MAX_CLIPS);
  for (uint8_t i = 0; i < r.n; i++) strlcpy(r.clip[i], clips[i], CLIP_LEN);
  abortPlay = true;
  xQueueOverwrite(queue, &r);
}

// Call after Wire.begin(). Returns the PCA9557 address it saw (or 0), since both
// chips live in the 0x18-0x1F range and are told apart by the ES8311 chip ID.
static uint8_t begin(uint8_t vol, bool mute) {
  pinMode(PIN_PA_EN, OUTPUT); digitalWrite(PIN_PA_EN, LOW);
  uint8_t pca = 0;
  // Full bus scan, printed for troubleshooting. Expected on this board:
  // 0x18-0x1F = ES8311 codec + PCA9557 wheel expander, 0x40 = ES7210 mics, 0x51 = RTC
  for (int attempt = 0; attempt < 3 && !codecAddr && !pca; attempt++) {
    if (attempt) delay(100);
    Serial.print("I2C scan:");
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() != 0) continue;
      Serial.printf(" 0x%02X", a); found++;
      if (a >= 0x18 && a <= 0x1F) { if (!codecAddr && isES8311(a)) codecAddr = a; else if (!pca) pca = a; }
    }
    Serial.println(found ? "" : " nothing answered");
  }
  Serial.printf("audio: ES8311 at 0x%02X, PCA9557 at 0x%02X\n", codecAddr, pca);

  SPI.begin(SD_CLK, SD_MISO, SD_MOSI, SD_CS);
  sdOk = SD.begin(SD_CS, SPI, 20000000);
  Serial.printf("audio: SD card %s\n", sdOk ? "mounted" : "not found (beeps only)");

  muted = mute;
  if (!codecAddr) { Serial.println("audio: no codec, announcer disabled"); return pca; }
  i2s.setPins(PIN_BCLK, PIN_LRCK, PIN_DOUT, PIN_DIN, PIN_MCLK);
  if (!i2s.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.println("audio: I2S start failed"); return pca;
  }
  if (!es8311Init(codecAddr)) { Serial.println("audio: codec init failed"); return pca; }
  setVolume(vol);
  queue = xQueueCreate(1, sizeof(Request));
  xTaskCreatePinnedToCore(task, "announcer", 8192, nullptr, 2, nullptr, 0);
  ready = true;
  return pca;
}

} // namespace audio
