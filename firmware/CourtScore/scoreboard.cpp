// scoreboard.cpp - all of the sketch logic lives here (a .cpp avoids the Arduino IDE's
// automatic prototype generation, which trips over some of this code).
#include <Arduino.h>
// =============================================================================
//  CourtScore - multi-sport LED scoreboard
//  Tennis · Pickleball · Softball · Soccer, with narrated scoring and an on-board menu
//
//  Hardware
//    - Seengreat RGB Matrix HUB75 S3 (ESP32-S3-WROOM-1-N16R8)
//    - One 64x32 HUB75 panel, or two chained = 128x32 (set PANEL_CHAIN in scoreboard.cpp)
//    - Speaker on the board's speaker connector
//    - micro-SD card with the voice clips in /voice (see tools/make_voice_clips.py)
//
//  Control
//    - iPhone / Apple Watch over Bluetooth LE (JSON commands, no Wi-Fi needed)
//    - The board's thumb wheel (rocker):
//        Main menu : up/down = choose, press = select
//        In a game : up/down = brightness, press = game menu, hold 1 s = exit to main menu
//        Game menu : up/down = choose, press = select, hold = back to the game
//    - Serial monitor (115200): type the same JSON commands for bench testing
//
//  Arduino IDE settings (Tools menu)
//    Board: "ESP32S3 Dev Module"   Flash Size: 16MB   PSRAM: "OPI PSRAM"
//    USB CDC On Boot: Enabled      Partition Scheme: "16M Flash (3MB APP/9.9MB FATFS)"
//
//  Libraries (Library Manager)
//    ESP32 HUB75 LED MATRIX PANEL DMA Display (mrcodetastic) 3.x  + Adafruit GFX
//    NimBLE-Arduino (h2zero) 2.x       ArduinoJson (bblanchon) 7.x
//    ESP32 Arduino core 3.x (for ESP_I2S)
// =============================================================================
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#include <NimBLEDevice.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <Wire.h>
#include <stdarg.h>
#include <Update.h>
#include "fonts.h"
#include "keys.h"
#include "audio.h"
#include "panel.h"
#include "net.h"
#include "live.h"

// Private build: if team_logos.h (from make_team_logos.py) is in this folder, live scores
// show team logos. Without it (public build) they show colour-coded initials instead.
#if __has_include("team_logos.h")
  #include "team_logos.h"
  #define HAVE_TEAM_LOGOS 1
#else
  #define HAVE_TEAM_LOGOS 0
#endif

#define FW_VERSION "1.3.0"

// ---------------------------------------------------------------- display ----
#define PANEL_W      64
#define PANEL_H      32
// Width comes from the screen profile (panel.h): 64 for one panel, 128 for two chained.
int W = PANEL_W;
constexpr int H = PANEL_H;
bool WIDE = false;                           // true picks the 128x32 layouts
uint8_t variant = VAR_INDOOR;                // which screen this board drives (stored on the board)

// HUB75 pins on the Seengreat board (wiki 214)
constexpr int P_R1 = 5, P_G1 = 4, P_B1 = 6, P_R2 = 15, P_G2 = 7, P_B2 = 17;
constexpr int P_A = 8, P_B = 18, P_C = 10, P_D = 9, P_E = 16, P_LAT = 11, P_OE = 13, P_CLK = 12;
constexpr int I2C_SDA = 1, I2C_SCL = 2;

MatrixPanel_I2S_DMA *dma = nullptr;
uint16_t C_WHITE, C_YELLOW, C_GREEN, C_RED, C_ORANGE, C_BLUE, C_GREY, C_FAINT, C_DIMG, C_DIMR, C_CYAN;

// ---------------------------------------------------------------- BLE --------
#define SERVICE_UUID "7A1E0001-5C3B-4F7A-9E2D-1A2B3C4D5E6F"
#define CMD_UUID     "7A1E0002-5C3B-4F7A-9E2D-1A2B3C4D5E6F"   // phone -> board (write)
#define STATE_UUID   "7A1E0003-5C3B-4F7A-9E2D-1A2B3C4D5E6F"   // board -> phone (notify/read)
#define INFO_UUID    "7A1E0004-5C3B-4F7A-9E2D-1A2B3C4D5E6F"   // board -> phone: Wi-Fi, scan results, firmware
#define OTA_UUID     "7A1E0005-5C3B-4F7A-9E2D-1A2B3C4D5E6F"   // phone -> board: firmware bytes
NimBLECharacteristic *stateChr = nullptr, *infoChr = nullptr;
volatile bool bleConnected = false;
QueueHandle_t cmdQueue;
constexpr int CMD_MAX = 256;

// ---- board identity ----------------------------------------------------------
// Every board runs the same firmware. Its default name comes from the chip's factory
// MAC address (e.g. "CourtScore-3F2A"); a custom name set from the app is stored on
// the board and replaces it. The name is what the app's board picker shows.
constexpr int BOARD_NAME_MAX = 20;
char chipId[5] = "0000";                 // last 4 hex digits of the chip's MAC
char boardName[BOARD_NAME_MAX + 1] = "";       // name being advertised
void bleAdvertise();
void setBoardName(const char *requested);

// ------------------------------------------------------------- settings ------
enum Game : uint8_t { G_TENNIS, G_SOFTBALL, G_SOCCER, G_PICKLE, G_COUNT };
const char *GAME_NAMES[] = { "TENNIS", "SOFTBALL", "SOCCER", "PICKLEBALL" };
const char *GAME_KEYS[]  = { "tennis", "softball", "soccer", "pickleball" };

struct Settings { uint8_t bright = 60, volume = 70; bool muted = false; uint8_t game = G_TENNIS; };
Settings cfg;
Preferences prefs;
constexpr uint8_t SAVE_VERSION = 3;
bool saveDue = false; uint32_t saveAt = 0;

// ---------------------------------------------------------------- undo -------
template <typename T, int N> struct History {
  T buf[N]; int count = 0, head = 0;
  void push(const T &v) { buf[head] = v; head = (head + 1) % N; if (count < N) count++; }
  bool pop(T &out) { if (!count) return false; head = (head + N - 1) % N; count--; out = buf[head]; return true; }
  void clear() { count = 0; }
};

// ---------------------------------------------------------- announcer --------
struct Say {
  char c[audio::MAX_CLIPS][audio::CLIP_LEN]; uint8_t n = 0;
  Say &add(const char *s) { if (n < audio::MAX_CLIPS) strlcpy(c[n++], s, audio::CLIP_LEN); return *this; }
  Say &addf(const char *fmt, ...) {
    char b[audio::CLIP_LEN]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    return add(b);
  }
  Say &num(int v) { return addf("n%d", v); }
  void play() { if (n) audio::sayList(c, n); }
};

// ================================================================ drawing ====
static const Glyph *findGlyph(const Glyph *f, size_t n, char ch) {
  if (ch >= 'a' && ch <= 'z') ch -= 32;
  for (size_t i = 0; i < n; i++) if (f[i].c == ch) return &f[i];
  return nullptr;
}
// 5x7 text, scale k. Returns the x after the last character.
int text5(const char *s, int x, int y, uint16_t col, int k = 1) {
  for (; *s; s++, x += 6 * k) {
    const Glyph *g = findGlyph(FONT5, sizeof(FONT5) / sizeof(Glyph), *s);
    if (!g) continue;
    for (int r = 0; r < 7; r++) for (int c = 0; c < 5; c++)
      if (g->r[r] & (0x10 >> c)) dma->fillRect(x + c * k, y + r * k, k, k, col);
  }
  return x;
}
int w5(const char *s, int k = 1) { int n = strlen(s); return n ? n * 6 * k - k : 0; }

// 5x7 text clipped to columns [clipL, clipR): pixels outside are skipped.
// kx/ky scale separately, so ky=2 gives tall, narrow lettering for badges.
void text5clip(const char *s, int x, int y, uint16_t col, int kx, int ky, int clipL, int clipR) {
  for (; *s; s++, x += 6 * kx) {
    if (x >= clipR) break;
    if (x + 5 * kx <= clipL) continue;
    char ch = *s; if (ch >= 'a' && ch <= 'z') ch -= 32;
    const Glyph *g = nullptr;
    for (size_t i = 0; i < sizeof(FONT5) / sizeof(Glyph); i++) if (FONT5[i].c == ch) { g = &FONT5[i]; break; }
    if (!g) continue;
    for (int r = 0; r < 7; r++) for (int c = 0; c < 5; c++) {
      if (!(g->r[r] & (0x10 >> c))) continue;
      int px = x + c * kx, w = kx;
      if (px < clipL) { w -= clipL - px; px = clipL; }
      if (px + w > clipR) w = clipR - px;
      if (w > 0) dma->fillRect(px, y + r * ky, w, ky, col);
    }
  }
}

// A name in a box `w` wide. If it fits it's drawn normally (centred if asked);
// if not it pauses, scrolls slowly to the end, pauses, and scrolls back.
bool marqueeActive = false;                       // set while drawing; speeds up redraws
void marquee(const char *s, int x, int y, int w, uint16_t col, int k = 1, bool centre = false) {
  int tw = w5(s, k);
  if (tw <= w) { text5(s, centre ? x + (w - tw) / 2 : x, y, col, k); return; }
  marqueeActive = true;
  const uint32_t pauseStart = 2000, pauseEnd = 1200, msPerPx = k == 1 ? 70 : 40;
  uint32_t travel = tw - w, scroll = travel * msPerPx;
  uint32_t t = millis() % (pauseStart + scroll + pauseEnd + scroll);
  uint32_t off;
  if (t < pauseStart) off = 0;
  else if (t < pauseStart + scroll) off = (t - pauseStart) / msPerPx;
  else if (t < pauseStart + scroll + pauseEnd) off = travel;
  else off = travel - (t - pauseStart - scroll - pauseEnd) / msPerPx;
  text5clip(s, x - (int)off, y, col, k, k, x, x + w);
}
void center5(const char *s, int y, uint16_t col, int k = 1) { text5(s, (W - w5(s, k)) / 2, y, col, k); }

// 3x5 digits
int text3(const char *s, int x, int y, uint16_t col) {
  for (; *s; s++, x += 4) {
    const Glyph *g = findGlyph(FONT3, sizeof(FONT3) / sizeof(Glyph), *s);
    if (!g) continue;
    for (int r = 0; r < 5; r++) for (int c = 0; c < 3; c++)
      if (g->r[r] & (0x04 >> c)) dma->drawPixel(x + c, y + r, col);
  }
  return x;
}
void dot5(int x, int y, uint16_t col) {           // 5x5 round indicator light
  static const uint8_t D[5] = { 0x0E, 0x1F, 0x1F, 0x1F, 0x0E };
  for (int r = 0; r < 5; r++) for (int c = 0; c < 5; c++) if (D[r] & (0x10 >> c)) dma->drawPixel(x + c, y + r, col);
}

// Names: up to N letters/digits, upper case
void cleanName(char *dst, const char *src, int maxLen) {
  int j = 0;
  for (int i = 0; src && src[i] && j < maxLen; i++) {
    char ch = toupper(src[i]);
    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) dst[j++] = ch;
  }
  if (!j) dst[j++] = '-';
  dst[j] = 0;
}

// ================================================================= TENNIS ====
struct Tennis {
  char n[2][13]; uint8_t sets[5][2]; uint8_t setCount; uint8_t pts[2];
  uint8_t server; bool tb; bool done; uint8_t bestOf;
};
Tennis tn; History<Tennis, 30> tnHist;

void tnNew(bool keepNames = true) {
  Tennis old = tn;
  memset(&tn, 0, sizeof tn);
  if (keepNames && old.n[0][0]) { memcpy(tn.n, old.n, sizeof tn.n); tn.bestOf = old.bestOf; }
  else { strcpy(tn.n[0], "HOME"); strcpy(tn.n[1], "AWAY"); tn.bestOf = 3; }
  if (tn.bestOf != 5) tn.bestOf = 3;
  tn.setCount = 1; tn.server = 1;
}
void tnNameClip(Say &s, int p) { s.addf("name_%s|%s", tn.n[p], p ? "player_two" : "player_one"); }

void tnLabel(int p, char *out) {
  if (tn.tb) { sprintf(out, "%d", tn.pts[p]); return; }
  int a = tn.pts[p], b = tn.pts[1 - p];
  if (tn.pts[0] >= 3 && tn.pts[1] >= 3) { strcpy(out, a == b ? "40" : (a > b ? "AD" : "")); return; }
  static const char *N[] = { "0", "15", "30", "40" };
  strcpy(out, N[min(a, 3)]);
}

void tnCall(Say &s) {
  int sv = tn.server - 1;
  if (tn.tb) { s.num(tn.pts[sv]).num(tn.pts[1 - sv]); return; }
  int a = tn.pts[0], b = tn.pts[1];
  if (a >= 3 && b >= 3) {
    if (a == b) { s.add("deuce"); return; }
    s.add("advantage"); tnNameClip(s, a > b ? 0 : 1); return;
  }
  static const char *WORD[] = { "love", "fifteen", "thirty", "forty" };
  if (a == b) { s.add(WORD[a]).add("all"); return; }
  s.add(WORD[tn.pts[sv]]).add(WORD[tn.pts[1 - sv]]);       // server's score first
}

void tnGame(int p, Say &s) {
  tn.pts[0] = tn.pts[1] = 0;
  uint8_t *cur = tn.sets[tn.setCount - 1];
  cur[p]++;
  tn.server = 3 - tn.server;
  int g = cur[p], o = cur[1 - p];
  if (tn.tb || (g >= 6 && g - o >= 2)) {
    tn.tb = false;
    int won = 0;
    for (int i = 0; i < tn.setCount; i++) if (tn.sets[i][p] > tn.sets[i][1 - p]) won++;
    if (won >= tn.bestOf / 2 + 1) { tn.done = true; s.add("game_set_match"); tnNameClip(s, p); return; }
    if (tn.setCount < 5) { tn.sets[tn.setCount][0] = tn.sets[tn.setCount][1] = 0; tn.setCount++; }
    s.add("game_and_set"); tnNameClip(s, p); return;
  }
  if (g == 6 && o == 6) { tn.tb = true; s.add("game"); tnNameClip(s, p); s.add("tiebreak"); return; }
  s.add("game"); tnNameClip(s, p);
}

void tnPoint(int p) {
  Say s;
  if (tn.done) { s.add("match_over").play(); return; }
  tnHist.push(tn);
  tn.pts[p]++;
  int o = 1 - p, target = tn.tb ? 7 : 4;
  if (tn.pts[p] >= target && tn.pts[p] - tn.pts[o] >= 2) tnGame(p, s);
  else {
    if (tn.tb && (tn.pts[0] + tn.pts[1]) % 2 == 1) tn.server = 3 - tn.server;
    tnCall(s);
  }
  s.play();
}

void drawTennisCompact();
void drawTennis() {
  if (!WIDE) { drawTennisCompact(); return; }
  for (int p = 0; p < 2; p++) {
    int y = p ? 18 : 0;
    if (!tn.done && tn.server == p + 1) dma->fillRect(0, y + 5, 3, 4, C_YELLOW);
    marquee(tn.n[p], 5, y, 47, C_WHITE, 2);                             // name box x 5..51
    int first = max(0, tn.setCount - 3);
    for (int i = first; i < tn.setCount; i++) {                         // games per set, x 57..92
      bool current = i == tn.setCount - 1 && !tn.done;
      char d[2] = { (char)('0' + tn.sets[i][p] % 10), 0 };
      text5(d, 57 + (i - first) * 13, y, current ? C_GREEN : C_BLUE, 2);
    }
    if (!tn.done) { char l[4]; tnLabel(p, l); text5(l, W - w5(l, 2), y, C_ORANGE, 2); }
    else {
      int won = 0;
      for (int i = 0; i < tn.setCount; i++) if (tn.sets[i][p] > tn.sets[i][1 - p]) won++;
      if (won >= tn.bestOf / 2 + 1) text5("WIN", 104, y + 4, C_YELLOW);
    }
  }
  dma->drawFastHLine(0, 16, W, C_FAINT);
  dma->drawFastVLine(98, 0, H, C_FAINT);
}

// 64x32: same information at 1x text
void drawTennisCompact() {
  for (int p = 0; p < 2; p++) {
    int y = p ? 20 : 4;
    if (!tn.done && tn.server == p + 1) dma->fillRect(0, y + 2, 2, 2, C_YELLOW);
    marquee(tn.n[p], 3, y, 24, C_WHITE);                                // name box x 3..26
    int first = max(0, tn.setCount - 3);
    for (int i = first; i < tn.setCount; i++) {                         // x 29..46
      bool current = i == tn.setCount - 1 && !tn.done;
      char d[2] = { (char)('0' + tn.sets[i][p] % 10), 0 };
      text5(d, 29 + (i - first) * 6, y, current ? C_GREEN : C_BLUE);
    }
    if (!tn.done) { char l[4]; tnLabel(p, l); text5(l, W - w5(l), y, C_ORANGE); }
    else {
      int won = 0;
      for (int i = 0; i < tn.setCount; i++) if (tn.sets[i][p] > tn.sets[i][1 - p]) won++;
      if (won >= tn.bestOf / 2 + 1) text5("WIN", W - w5("WIN"), y, C_YELLOW);
    }
  }
  dma->drawFastHLine(0, 15, W, C_FAINT);
}

// ============================================================= PICKLEBALL ====
// Traditional side-out scoring: only the serving side scores. In doubles each side has
// two servers, and the side that serves first in a game starts on its second server,
// so the first call is "0-0-2". Rally scoring (a point on every rally) is an option.
// Games are played to 11, 15, 21 (or any target set from the app), win by 2.
struct Pickle {
  char n[2][13]; uint8_t score[2], games[2];
  uint8_t gameTo, bestOf; bool doubles, rally;
  uint8_t serving;      // side serving: 0 or 1
  uint8_t serverNum;    // doubles, side-out scoring: 1 or 2
  uint8_t firstServe;   // side that served first this game
  bool done;
};
Pickle pk; History<Pickle, 40> pkHist;

bool pkStarted() { return pk.score[0] || pk.score[1] || pk.games[0] || pk.games[1]; }
bool pkHasServerNum() { return pk.doubles && !pk.rally; }

void pkStartGame(uint8_t side) {
  pk.score[0] = pk.score[1] = 0;
  pk.serving = pk.firstServe = side;
  pk.serverNum = pkHasServerNum() ? 2 : 1;          // first-server rule
}

void pkNew(bool keepNames = true) {
  Pickle old = pk;
  memset(&pk, 0, sizeof pk);
  if (keepNames && old.n[0][0]) {
    memcpy(pk.n, old.n, sizeof pk.n);
    pk.gameTo = old.gameTo; pk.bestOf = old.bestOf; pk.doubles = old.doubles; pk.rally = old.rally;
  } else {
    strcpy(pk.n[0], "HOME"); strcpy(pk.n[1], "AWAY");
    pk.gameTo = 11; pk.bestOf = 1; pk.doubles = true; pk.rally = false;
  }
  if (pk.gameTo < 5 || pk.gameTo > 25) pk.gameTo = 11;
  if (pk.bestOf != 1 && pk.bestOf != 3 && pk.bestOf != 5) pk.bestOf = 1;
  pkStartGame(0);
}

void pkNameClip(Say &s, int p) { s.addf("name_%s|%s", pk.n[p], p ? "team_two" : "team_one"); }

// "4-2-1": serving side's score, receiving side's score, server number
void pkCallText(char *out, size_t n) {
  int sv = pk.serving;
  if (pkHasServerNum()) snprintf(out, n, "%d-%d-%d", pk.score[sv], pk.score[1 - sv], pk.serverNum);
  else snprintf(out, n, "%d-%d", pk.score[sv], pk.score[1 - sv]);
}
void pkCall(Say &s) {
  int sv = pk.serving;
  s.num(pk.score[sv]).num(pk.score[1 - sv]);
  if (pkHasServerNum()) s.num(pk.serverNum);
}

// Side p won the rally.
void pkRally(int p) {
  Say s;
  if (pk.done) { s.add("match_over").play(); return; }
  pkHist.push(pk);
  int o = 1 - p;
  if (!pk.rally && p != pk.serving) {                  // serving side lost the rally: no point
    if (pk.doubles && pk.serverNum == 1) { pk.serverNum = 2; s.add("second_server"); }
    else { pk.serving = p; pk.serverNum = 1; s.add("side_out"); }
    pkCall(s); s.play();
    return;
  }
  pk.score[p]++;
  if (pk.rally && p != pk.serving) { pk.serving = p; pk.serverNum = 1; }
  if (pk.score[p] >= pk.gameTo && pk.score[p] - pk.score[o] >= 2) {
    pk.games[p]++;
    if (pk.games[p] > pk.bestOf / 2) { pk.done = true; s.add("game_and_match"); pkNameClip(s, p); s.play(); return; }
    s.add("game"); pkNameClip(s, p);
    pkStartGame(1 - pk.firstServe);                   // the other side serves first next game
    s.play();
    return;
  }
  pkCall(s);
  int sv = pk.serving;
  if (pk.score[sv] >= pk.gameTo - 1 && pk.score[sv] > pk.score[1 - sv]) s.add("game_point");
  s.play();
}

void pkSetServe(int side) {                           // only before the first point
  if (pkStarted()) return;
  pkStartGame(side);
}

void drawPickleCompact();
void drawPickle() {
  if (!WIDE) { drawPickleCompact(); return; }
  char b[4];
  for (int p = 0; p < 2; p++) {
    int y = p ? 18 : 0;
    bool serving = !pk.done && pk.serving == p;
    if (serving) dma->fillRect(0, y + 5, 3, 4, C_YELLOW);
    marquee(pk.n[p], 5, y, 47, C_WHITE, 2);                            // name box x 5..51
    if (pk.bestOf > 1) { b[0] = '0' + pk.games[p] % 10; b[1] = 0; text5(b, 57, y, C_BLUE, 2); }
    if (serving && pkHasServerNum()) { b[0] = '0' + pk.serverNum; b[1] = 0; text5(b, 74, y + 4, C_YELLOW); }
    if (pk.done) {
      if (pk.games[p] > pk.bestOf / 2) text5("WIN", 104, y + 4, C_YELLOW);
    } else {
      sprintf(b, "%d", pk.score[p]);
      text5(b, W - w5(b, 2), y, C_ORANGE, 2);
    }
  }
  dma->drawFastHLine(0, 16, W, C_FAINT);
  dma->drawFastVLine(100, 0, H, C_FAINT);
}

void drawPickleCompact() {
  char b[4];
  for (int p = 0; p < 2; p++) {
    int y = p ? 20 : 4;
    bool serving = !pk.done && pk.serving == p;
    if (serving) dma->fillRect(0, y + 2, 2, 2, C_YELLOW);
    marquee(pk.n[p], 3, y, 24, C_WHITE);                               // name box x 3..26
    if (pk.bestOf > 1) { b[0] = '0' + pk.games[p] % 10; b[1] = 0; text5(b, 31, y, C_BLUE); }
    if (serving && pkHasServerNum()) { b[0] = '0' + pk.serverNum; b[1] = 0; text3(b, 40, y + 1, C_YELLOW); }
    if (pk.done) { if (pk.games[p] > pk.bestOf / 2) text5("WIN", W - w5("WIN"), y, C_YELLOW); }
    else { sprintf(b, "%d", pk.score[p]); text5(b, W - w5(b), y, C_ORANGE); }
  }
  dma->drawFastHLine(0, 15, W, C_FAINT);
}

// =============================================================== SOFTBALL ====
constexpr int MAX_INN = 12;
struct Softball {
  char t[2][13]; int8_t inn[2][MAX_INN];          // runs per inning, -1 = not yet batted
  uint8_t inning, half, b, s, o, maxInn; bool final;
};
Softball sb; History<Softball, 40> sbHist;

void sbNew(bool keepNames = true) {
  Softball old = sb;
  memset(&sb, 0, sizeof sb);
  memset(sb.inn, -1, sizeof sb.inn);
  if (keepNames && old.t[0][0]) { memcpy(sb.t, old.t, sizeof sb.t); sb.maxInn = old.maxInn; }
  else { strcpy(sb.t[0], "VIS"); strcpy(sb.t[1], "HOM"); sb.maxInn = 5; }
  if (sb.maxInn < 3 || sb.maxInn > 9) sb.maxInn = 5;
  sb.inning = 1; sb.inn[0][0] = 0;
}
int sbTotal(int t) { int s = 0; for (int i = 0; i < MAX_INN; i++) if (sb.inn[t][i] > 0) s += sb.inn[t][i]; return s; }
void sbTeamClip(Say &s, int t) { s.addf("team_%s|%s", sb.t[t], t ? "home_team" : "visitors"); }

void sbFinal(Say &s) {
  sb.final = true;
  int a = sbTotal(0), h = sbTotal(1);
  s.add("ball_game");
  if (a == h) { s.add("tie_game"); return; }
  sbTeamClip(s, a > h ? 0 : 1);
  s.add("win").num(max(a, h)).add("to").num(min(a, h));
}

void sbEndHalf(Say &s) {
  sb.b = sb.s = sb.o = 0;
  int a = sbTotal(0), h = sbTotal(1);
  if (sb.half == 0) {
    if (sb.inning >= sb.maxInn && h > a) { sbFinal(s); return; }       // home already ahead: no bottom half
    sb.half = 1; sb.inn[1][sb.inning - 1] = 0;
    s.add("side_retired").add("bottom_of_the").addf("ord_%d", sb.inning);
    return;
  }
  if ((sb.inning >= sb.maxInn && a != h) || sb.inning >= MAX_INN) { sbFinal(s); return; }
  sb.inning++; sb.half = 0; sb.inn[0][sb.inning - 1] = 0;
  s.add("side_retired").add("top_of_the").addf("ord_%d", sb.inning);
  if (sb.inning > sb.maxInn) s.add("extra_innings");
}

void sbOut(Say &s) {
  sb.b = sb.s = 0; sb.o++;
  if (sb.o == 3) { s.add("three_outs"); sbEndHalf(s); }
  else s.add(sb.o == 1 ? "one_out" : "two_outs");
}

void sbAction(const char *a) {
  Say s;
  if (sb.final) { s.add("game_over").play(); return; }
  sbHist.push(sb);
  if (!strcmp(a, "ball")) {
    sb.b++;
    if (sb.b == 4) { sb.b = sb.s = 0; s.add("ball_four"); }
    else s.addf("ball_%d", sb.b);
  } else if (!strcmp(a, "strike")) {
    sb.s++;
    if (sb.s == 3) { s.add("strike_three"); sbOut(s); }
    else s.addf("strike_%d", sb.s);
  } else if (!strcmp(a, "foul")) {
    if (sb.s < 2) sb.s++;
    s.add("foul_ball");
  } else if (!strcmp(a, "out")) {
    sbOut(s);
  } else if (!strcmp(a, "hit")) {
    sb.b = sb.s = 0; s.add("base_hit");
  } else if (!strcmp(a, "run")) {
    int t = sb.half; sb.inn[t][sb.inning - 1] = max<int8_t>(0, sb.inn[t][sb.inning - 1]) + 1;
    s.add("run_scores");
    if (sb.half == 1 && sb.inning >= sb.maxInn && sbTotal(1) > sbTotal(0)) sbFinal(s);   // walk-off
  } else { sbHist.pop(sb); return; }
  s.play();
}

void drawSoftballCompact();
void drawSoftball() {
  if (!WIDE) { drawSoftballCompact(); return; }
  int start = max(1, (int)sb.inning - 4);
  char b[6];
  for (int k = 0; k < 5; k++) {                                   // inning numbers
    int n = start + k, x = 21 + k * 8;
    sprintf(b, "%d", n);
    text3(b, x + (n >= 10 ? 0 : 2), 1, (n == sb.inning && !sb.final) ? C_YELLOW : C_GREY);
  }
  dma->drawFastHLine(0, 7, 80, C_FAINT);
  for (int t = 0; t < 2; t++) {
    int y = t == 0 ? 10 : 22;
    if (!sb.final && sb.half == t) dma->fillRect(0, y + 3, 2, 2, C_YELLOW);   // batting team
    marquee(sb.t[t], 3, y, 17, C_WHITE);
    for (int k = 0; k < 5; k++) {
      int n = start + k; if (n > MAX_INN) break;
      int v = sb.inn[t][n - 1]; if (v < 0) continue;
      bool cur = n == sb.inning && sb.half == t && !sb.final;
      sprintf(b, "%d", v);
      text3(b, 21 + k * 8 + (v >= 10 ? 0 : 2), y + 1, cur ? C_YELLOW : C_WHITE);
    }
    sprintf(b, "%d", sbTotal(t));
    text5(b, 77 - w5(b), y, C_RED);                                // total runs
  }
  text3("R", 72, 1, C_GREY);
  dma->drawFastVLine(81, 0, H, C_FAINT);
  if (sb.final) text5("FINAL", 89, 0, C_YELLOW);
  else {
    text5(sb.half ? "~" : "^", 86, 0, C_YELLOW);
    sprintf(b, "%d", sb.inning); text5(b, 94, 0, C_YELLOW);
    text5(sb.half ? "BOT" : "TOP", 108, 0, C_GREY);
  }
  auto row = [&](const char *label, int y, int n, int max, uint16_t on, uint16_t off) {
    text5(label, 86, y, C_WHITE);
    for (int i = 0; i < max; i++) dot5(96 + i * 8, y + 1, (i < n && !sb.final) ? on : off);
  };
  row("B", 8, sb.b, 3, C_GREEN, C_DIMG);
  row("S", 16, sb.s, 2, C_RED, C_DIMR);
  row("O", 24, sb.o, 2, C_RED, C_DIMR);
}

// 64x32: teams + total runs on the left, inning and count on the right
// (the inning-by-inning line score needs the second panel)
void drawSoftballCompact() {
  char b[6];
  for (int t = 0; t < 2; t++) {
    int y = t == 0 ? 4 : 20;
    if (!sb.final && sb.half == t) dma->fillRect(0, y + 2, 2, 3, C_YELLOW);   // batting team
    marquee(sb.t[t], 3, y, 17, C_WHITE);
    sprintf(b, "%d", sbTotal(t));
    text5(b, 33 - w5(b), y, C_RED);
  }
  dma->drawFastHLine(0, 15, 35, C_FAINT);
  dma->drawFastVLine(35, 0, H, C_FAINT);
  if (sb.final) { text5("FIN", 41, 0, C_YELLOW); }
  else {
    text5(sb.half ? "~" : "^", 38, 0, C_YELLOW);
    sprintf(b, "%d", sb.inning); text5(b, 45, 0, C_YELLOW);
  }
  auto row = [&](const char *label, int y, int n, int max, uint16_t on, uint16_t off) {
    text5(label, 38, y, C_WHITE);
    for (int i = 0; i < max; i++) dot5(45 + i * 6, y + 1, (i < n && !sb.final) ? on : off);
  };
  row("B", 8, sb.b, 3, C_GREEN, C_DIMG);
  row("S", 16, sb.s, 2, C_RED, C_DIMR);
  row("O", 24, sb.o, 2, C_RED, C_DIMR);
}

// ================================================================= SOCCER ====
struct Soccer {
  char t[2][13]; uint8_t score[2]; uint8_t halfMin, addMin, half;
  bool running, ended, addAnnounced; uint32_t elapsedMs;
};
Soccer sc; History<Soccer, 30> scHist;
uint32_t scRunStart = 0;

void scNew(bool keepNames = true) {
  Soccer old = sc;
  memset(&sc, 0, sizeof sc);
  if (keepNames && old.t[0][0]) { memcpy(sc.t, old.t, sizeof sc.t); sc.halfMin = old.halfMin; sc.addMin = old.addMin; }
  else { strcpy(sc.t[0], "HOM"); strcpy(sc.t[1], "AWY"); sc.halfMin = 45; }
  if (sc.halfMin != 20 && sc.halfMin != 30 && sc.halfMin != 45) sc.halfMin = 45;
  sc.half = 1;
}
uint32_t scElapsed()   { return sc.elapsedMs + (sc.running ? millis() - scRunStart : 0); }
uint32_t scHalfStart() { return (uint32_t)(sc.half - 1) * sc.halfMin * 60000UL; }
uint32_t scRegEnd()    { return (uint32_t)sc.half * sc.halfMin * 60000UL; }
uint32_t scEnd()       { return scRegEnd() + (uint32_t)sc.addMin * 60000UL; }
// after the half length or added time changes, a half that had ended may be live again
void scRecheckEnd() { if (sc.ended && scElapsed() < scEnd()) sc.ended = false; }
void scTeamClip(Say &s, int t) { s.addf("team_%s|%s", sc.t[t], t ? "away_team" : "home_team"); }

void scStart() {
  if (sc.ended || sc.running) return;
  Say s;
  if (scElapsed() == scHalfStart()) s.add("kick_off");
  sc.running = true; scRunStart = millis();
  s.play();
}
void scPause() { if (!sc.running) return; sc.elapsedMs = scElapsed(); sc.running = false; audio::say({ "#beep" }); }
void scNextHalf() {
  if (sc.half != 1) return;
  scPause();
  sc.half = 2; sc.elapsedMs = scHalfStart(); sc.ended = false; sc.addAnnounced = false;
  audio::say({ "second_half" });
}
void scGoal(int t) {
  scHist.push(sc);
  sc.score[t]++;
  Say s; s.add("goal"); scTeamClip(s, t);
  scTeamClip(s, 0); s.num(sc.score[0]); scTeamClip(s, 1); s.num(sc.score[1]);
  s.play();
}
// Called every loop: stoppage-time announcement and the end of each half
bool scTick() {
  if (!sc.running) return false;
  uint32_t e = scElapsed();
  if (!sc.addAnnounced && sc.addMin > 0 && e >= scRegEnd()) {
    sc.addAnnounced = true;
    Say s; s.add("added_time").num(sc.addMin).add(sc.addMin == 1 ? "minute" : "minutes"); s.play();
  }
  if (e >= scEnd()) {
    sc.elapsedMs = scEnd(); sc.running = false; sc.ended = true;
    Say s; s.add("#chime").add(sc.half == 1 ? "half_time" : "full_time");
    scTeamClip(s, 0); s.num(sc.score[0]); scTeamClip(s, 1); s.num(sc.score[1]);
    s.play();
    return true;
  }
  return false;
}

void drawSoccerCompact();
void drawSoccer() {
  if (!WIDE) { drawSoccerCompact(); return; }
  char b[12];
  // team names over the big scores
  const int lx = 14, rx = W - 15;
  marquee(sc.t[0], 0, 1, 29, C_WHITE, 1, true);                        // name boxes over the scores
  marquee(sc.t[1], W - 29, 1, 29, C_WHITE, 1, true);
  sprintf(b, "%d", sc.score[0]); text5(b, lx - w5(b, 2) / 2, 11, C_RED, 2);
  sprintf(b, "%d", sc.score[1]); text5(b, rx - w5(b, 2) / 2, 11, C_RED, 2);

  uint32_t e = scElapsed();
  bool stoppage = e >= scRegEnd();
  const char *label = sc.ended ? (sc.half == 1 ? "HALF TIME" : "FULL TIME") : (sc.half == 1 ? "1ST HALF" : "2ND HALF");
  center5(label, 1, sc.ended ? C_RED : C_GREY);

  uint32_t secs = e / 1000;
  sprintf(b, "%02u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
  uint16_t col = sc.ended ? C_RED : stoppage ? C_ORANGE : sc.running ? C_WHITE : C_YELLOW;
  center5(b, 11, col, 2);

  // status line
  bool blink = (millis() / 500) % 2;
  if (!sc.ended) {
    if (!sc.running && e == scHalfStart()) center5("READY", 25, C_GREEN);
    else if (!sc.running) { if (blink) center5("PAUSED", 25, C_YELLOW); }
    else if (sc.addMin) {
      sprintf(b, "+%u MIN", sc.addMin);
      center5(b, 25, stoppage ? C_ORANGE : C_FAINT);
    }
  }
}

// 64x32: names on top, big scores in the middle, clock along the bottom
void drawSoccerCompact() {
  char b[12];
  marquee(sc.t[0], 0, 0, 23, C_WHITE);                                 // left of the "1H" label
  marquee(sc.t[1], W - 23, 0, 23, C_WHITE);
  const char *label = sc.ended ? (sc.half == 1 ? "HT" : "FT") : (sc.half == 1 ? "1H" : "2H");
  center5(label, 0, sc.ended ? C_RED : C_GREY);
  sprintf(b, "%d", sc.score[0]); text5(b, 14 - w5(b, 2) / 2, 9, C_RED, 2);
  sprintf(b, "%d", sc.score[1]); text5(b, W - 15 - w5(b, 2) / 2, 9, C_RED, 2);
  center5("-", 13, C_GREY);

  uint32_t e = scElapsed(), secs = e / 1000;
  bool stoppage = e >= scRegEnd(), blink = (millis() / 500) % 2;
  bool ready = !sc.running && !sc.ended && e == scHalfStart();
  sprintf(b, "%02u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
  uint16_t col = sc.ended ? C_RED : ready ? C_GREEN : stoppage ? C_ORANGE : sc.running ? C_WHITE : C_YELLOW;
  if (sc.running || sc.ended || ready || blink) center5(b, 25, col);     // paused = blinking clock
  if (sc.addMin && !sc.ended) {                                            // added time, bottom right
    sprintf(b, "+%u", sc.addMin);
    text3(b, W - (int)strlen(b) * 4, 27, stoppage ? C_ORANGE : C_FAINT);
  }
}

// ================================================================= MENUS =====
enum Screen : uint8_t { SCR_SPLASH, SCR_MAIN, SCR_GAME, SCR_GMENU, SCR_ADJ, SCR_INFO, SCR_LIVE, SCR_WIFI, SCR_OTA };
enum Adj : uint8_t { ADJ_BRIGHT, ADJ_VOL };
Screen scr = SCR_SPLASH, adjReturn = SCR_MAIN;
Adj adj = ADJ_BRIGHT;
int mainIdx = 0, gmIdx = 0;
uint32_t lastInput = 0, splashUntil = 0, adjTimeoutMs = 15000;

// live scores screen
int liveIdx = 0;
uint32_t liveFlipAt = 0;
constexpr uint32_t LIVE_PAGE_MS = 6000;           // each game shows for 6 s
constexpr uint32_t LIVE_IDLE_MS = 120000;         // main menu untouched 2 min -> live scores
bool liveIdle = true;                             // "show live scores when idle" (set in the app)

// firmware update over Bluetooth
volatile bool otaActive = false, otaError = false;
volatile uint32_t otaSize = 0, otaGot = 0, otaAcked = 0;
uint8_t otaVariant = VAR_INDOOR;

const char *MAIN_ITEMS[] = { "TENNIS", "SOFTBALL", "SOCCER", "PICKLEBALL", "LIVE", "BRIGHT", "VOLUME", "WIFI", "INFO" };
constexpr int MAIN_COUNT = 9;                        // the games come first, in Game enum order

enum GmAct : uint8_t { GM_RESUME, GM_CLOCK, GM_NEXTHALF, GM_HALFLEN, GM_ADDED, GM_INNINGS, GM_BESTOF,
                       GM_PKTO, GM_PKBEST, GM_PKDBL, GM_PKRALLY, GM_PKSERVE,
                       GM_UNDO, GM_NEW, GM_VOLUME, GM_SOUND, GM_BRIGHT, GM_EXIT };
struct GmItem { GmAct act; char label[12]; };
GmItem gm[18]; int gmCount = 0;

void buildGameMenu() {
  gmCount = 0;
  auto add = [](GmAct a, const char *l) { gm[gmCount].act = a; strlcpy(gm[gmCount].label, l, 12); gmCount++; };
  char b[12];
  add(GM_RESUME, "RESUME");
  if (cfg.game == G_SOCCER) {
    add(GM_CLOCK, sc.running ? "PAUSE CLK" : "START CLK");
    if (sc.half == 1) add(GM_NEXTHALF, "2ND HALF");
    sprintf(b, "HALF %uM", sc.halfMin); add(GM_HALFLEN, b);
    sprintf(b, "ADDED +%u", sc.addMin); add(GM_ADDED, b);
  }
  if (cfg.game == G_SOFTBALL) { sprintf(b, "INNINGS %u", sb.maxInn); add(GM_INNINGS, b); }
  if (cfg.game == G_TENNIS)   { sprintf(b, "BEST OF %u", tn.bestOf); add(GM_BESTOF, b); }
  if (cfg.game == G_PICKLE) {
    sprintf(b, "GAME TO %u", pk.gameTo); add(GM_PKTO, b);
    sprintf(b, "BEST OF %u", pk.bestOf); add(GM_PKBEST, b);
    add(GM_PKDBL, pk.doubles ? "DOUBLES" : "SINGLES");
    add(GM_PKRALLY, pk.rally ? "RALLY" : "SIDE-OUT");
    if (!pkStarted()) { snprintf(b, sizeof b, "SERVE %s", pk.n[pk.serving]); add(GM_PKSERVE, b); }
  }
  add(GM_UNDO, "UNDO");
  add(GM_NEW, "NEW GAME");
  add(GM_VOLUME, "VOLUME");
  add(GM_SOUND, cfg.muted ? "SOUND OFF" : "SOUND ON");
  add(GM_BRIGHT, "BRIGHT");
  add(GM_EXIT, "EXIT");
}

void drawMenu(const char *title, const char *item, int idx, int count) {
  center5(title, 1, C_GREY);
  if (w5(item, 2) <= W - 8) center5(item, 11, C_YELLOW, 2);   // big if it fits
  else center5(item, 14, C_YELLOW);                            // long labels at 1x on a single panel
  text5("^", 0, 9, C_FAINT);
  text5("~", 0, 19, C_FAINT);
  char b[8]; sprintf(b, "%d/%d", idx + 1, count);
  text3(b, W - 1 - (int)strlen(b) * 4, 27, C_FAINT);
  if (scr == SCR_MAIN) {
    if (WIDE) text5("BT", W - 12, 1, bleConnected ? C_BLUE : C_FAINT);
    else dma->fillRect(0, 27, 3, 3, bleConnected ? C_BLUE : C_FAINT);   // Bluetooth dot, bottom left
  }
}

void drawAdjust() {
  bool vol = adj == ADJ_VOL;
  int v = vol ? cfg.volume : cfg.bright;
  center5(vol ? "VOLUME" : "BRIGHTNESS", 1, C_GREY);
  int barW = WIDE ? 100 : W - 8, x0 = (W - barW) / 2;
  dma->drawRect(x0 - 1, 11, barW + 2, 9, C_GREY);
  dma->fillRect(x0, 12, v * barW / 100, 7, vol ? (cfg.muted ? C_DIMR : C_GREEN) : C_YELLOW);
  char b[12];
  if (vol && cfg.muted) strcpy(b, "MUTED"); else sprintf(b, "%d%%", v);
  center5(b, 24, vol && cfg.muted ? C_RED : C_WHITE);
}

// Board name and ID, so you can tell which board is which
void drawInfo() {
  char up[BOARD_NAME_MAX + 1]; int j = 0;
  for (int i = 0; boardName[i] && j < BOARD_NAME_MAX; i++) up[j++] = toupper(boardName[i]);
  up[j] = 0;
  int maxChars = (W + 1) / 6;                                  // what fits at 1x
  if ((int)strlen(up) > maxChars) up[maxChars] = 0;
  center5("BOARD", 1, C_GREY);
  center5(up, 11, C_YELLOW);
  char b[16]; sprintf(b, "ID %s", chipId);
  center5(b, 21, C_WHITE);
  dma->fillRect(0, 27, 3, 3, bleConnected ? C_BLUE : C_FAINT);
  if (WIDE) text5(bleConnected ? "PHONE" : "FREE", W - (bleConnected ? 30 : 24), 25, bleConnected ? C_BLUE : C_FAINT);
}

// ---- team colours, badges and logos (live scores) ----
uint16_t rgb24(uint32_t c) { return dma->color565((c >> 16) & 255, (c >> 8) & 255, c & 255); }
int luma24(uint32_t c) { return (299 * ((c >> 16) & 255) + 587 * ((c >> 8) & 255) + 114 * (c & 255)) / 1000; }

// A team colour that's readable as text on the black panel (dark navy etc. swapped for the
// team's other colour, or white).
uint16_t teamTextColour(const TeamInfo *tm) {
  if (!tm) return C_WHITE;
  uint32_t c = tm->primary;
  if (luma24(c) < 70) c = luma24(tm->secondary) >= 70 ? tm->secondary : 0xFFFFFF;
  return rgb24(c);
}

// 32x32 team mark: the logo in the private build, otherwise the team's initials on its colour.
void drawTeamMark(int x, int y, const TeamInfo *tm, const char *fallbackAbbr) {
#if HAVE_TEAM_LOGOS
  if (tm) {
    const uint16_t *px = findTeamLogo(tm->league, tm->abbr);
    if (px) {
      for (int r = 0; r < 32; r++) for (int c = 0; c < 32; c++) {
        uint16_t v = pgm_read_word(&px[r * 32 + c]);
        if (v) dma->drawPixel(x + c, y + r, v);
      }
      return;
    }
  }
#endif
  uint32_t bg = tm ? tm->primary : 0x3A3A3A, fg = tm ? tm->secondary : 0xFFFFFF;
  if (luma24(bg) < 45 && luma24(fg) > luma24(bg)) { uint32_t t = bg; bg = fg; fg = t; }   // keep it lit
  if (abs(luma24(bg) - luma24(fg)) < 110) fg = luma24(bg) > 140 ? 0x000000 : 0xFFFFFF;   // readable text
  dma->fillRoundRect(x + 1, y + 1, 30, 30, 5, rgb24(bg));
  const char *label = tm ? tm->abbr : fallbackAbbr;
  int n = strlen(label);
  int kx = n <= 2 ? 2 : 1;                                          // tall letters; wide too if 1-2
  int w = n * 6 * kx - kx;
  text5clip(label, x + (32 - w) / 2, y + 9, rgb24(fg), kx, 2, x + 1, x + 31);
}

void centreIn(const char *s, int x, int w, int y, uint16_t col, int k = 1) {
  char b[24]; strlcpy(b, s, sizeof b);
  int maxc = (w + k) / (6 * k); if ((int)strlen(b) > maxc) b[maxc] = 0;
  text5(b, x + (w - w5(b, k)) / 2, y, col, k);
}

// Shortens ESPN status text for a small screen: "12/28 - 1:00 PM EST" -> "1:00PM"
void shortStatus(char *out, size_t n, const live::Game &g) {
  char b[24]; strlcpy(b, g.status, sizeof b);
  char *p = b;
  if (g.state == live::PRE) {
    char *dash = strstr(b, " - "); if (dash) p = dash + 3;
    char *sp = strrchr(p, ' ');                                     // drop the time zone ("EST", "ET")
    if (sp && strlen(sp + 1) <= 4 && sp[strlen(sp) - 1] == 'T') *sp = 0;
    char *am = strstr(p, " PM"); if (!am) am = strstr(p, " AM");
    if (am) memmove(am, am + 1, strlen(am));                        // "1:00 PM" -> "1:00PM"
  }
  strlcpy(out, p, n);
}

void drawLive() {
  if (!net::online()) {
    center5("LIVE SCORES", 1, C_GREY);
    center5(net::state == net::SETUP ? "WIFI SETUP" : "NO WIFI", 12, C_ORANGE);
    center5(WIDE ? "SET UP WIFI IN THE APP" : "SEE APP", 23, C_GREY);
    return;
  }
  live::Game g; int count = 0;
  live::get(0, g, count);
  if (count == 0) {
    center5("LIVE SCORES", 1, C_GREY);
    center5((live::fetching || live::lastFetchMs == 0) ? "LOADING" : "NO GAMES", 12, C_YELLOW);
    if (live::favourites[0]) center5(WIDE ? "FAVOURITES ONLY" : "FAVS ONLY", 23, C_GREY);
    return;
  }
  int idx = ((liveIdx % count) + count) % count;
  live::get(idx, g, count);

  const char *tag = live::LEAGUES[g.league].tag;

  // Two panels, team sports: logo/badge | status, score, league | logo/badge
  if (WIDE && !live::LEAGUES[g.league].tennis) {
    drawTeamMark(0, 0, g.awayTeam, g.awayKey);
    drawTeamMark(W - 32, 0, g.homeTeam, g.homeKey);
    const int cx = 33, cw = W - 66;
    char st[24]; shortStatus(st, sizeof st, g);
    if (g.state == live::PRE) {
      centreIn(tag, cx, cw, 1, C_CYAN);
      centreIn("VS", cx, cw, 10, C_GREY, 2);
      centreIn(st, cx, cw, 25, C_GREY);
    } else {
      centreIn(st, cx, cw, 1, g.state == live::IN ? C_YELLOW : C_RED);
      char sc[16]; snprintf(sc, sizeof sc, "%s-%s", g.awayScore, g.homeScore);
      if (w5(sc, 2) <= cw) centreIn(sc, cx, cw, 10, C_ORANGE, 2);
      else centreIn(sc, cx, cw, 13, C_ORANGE);
      centreIn(tag, cx, cw, 25, C_CYAN);
    }
    return;
  }

  // header: league tag and status; if both don't fit, show the tag briefly, then the status
  char st[24]; shortStatus(st, sizeof st, g);
  uint16_t stCol = g.state == live::IN ? C_YELLOW : g.state == live::POST ? C_RED : C_GREY;
  if (w5(tag) + 6 + w5(st) <= W) {
    text5(tag, 0, 0, C_CYAN);
    text5(st, W - w5(st), 0, stCol);
  } else {
    bool showTag = (int32_t)(liveFlipAt - millis()) > (int32_t)(LIVE_PAGE_MS - 1500);
    if (showTag) center5(tag, 0, C_CYAN);
    else { int maxc = (W + 1) / 6; if ((int)strlen(st) > maxc) st[maxc] = 0; center5(st, 0, stCol); }
  }
  dma->drawFastHLine(0, 8, W, C_FAINT);

  // two rows: away / player 1 on top, home / player 2 below; names in team colour, scrolling if long
  auto row = [&](const char *name, const char *score, const TeamInfo *tm, int y) {
    int sw = w5(score);
    marquee(name, 0, y, W - sw - 4, teamTextColour(tm));
    text5(score, W - sw, y, C_ORANGE);
  };
  row(g.away, g.awayScore, g.awayTeam, 12);
  row(g.home, g.homeScore, g.homeTeam, 23);
  if (WIDE) {                                                       // page counter on wide screens
    char b[8]; sprintf(b, "%d/%d", idx + 1, count);
    text3(b, (W - (int)strlen(b) * 4) / 2, 27, C_FAINT);
  }
}

void drawWifi() {
  using namespace net;
  if (state == ONLINE) {
    center5("WIFI OK", 1, C_GREEN);
    char s[33]; strlcpy(s, ssid, sizeof s); int maxc = (W + 1) / 6; if ((int)strlen(s) > maxc) s[maxc] = 0;
    center5(s, 12, C_WHITE);
    String a = ip();
    text3(a.c_str(), (W - (int)a.length() * 4) / 2, 25, C_GREY);
  } else if (state == SETUP) {
    center5("WIFI SETUP", 1, C_YELLOW);
    if (WIDE) { char b[32]; snprintf(b, sizeof b, "JOIN %s", apName); center5(b, 12, C_WHITE); center5("OR USE THE APP", 23, C_GREY); }
    else { center5("CS-SETUP-", 12, C_WHITE); center5(chipId, 23, C_WHITE); }
  } else {
    center5("WIFI", 1, C_GREY);
    center5(state == CONNECTING ? "CONNECTING" : "NOT SET UP", 12, C_ORANGE);
    center5(WIDE ? "PRESS FOR SETUP HOTSPOT" : "PRESS=SETUP", 23, C_GREY);
  }
}

void drawOta() {
  center5("UPDATING", 1, C_CYAN);
  int barW = W - 8, x0 = 4;
  int pct = otaSize ? (int)((uint64_t)otaGot * 100 / otaSize) : 0;
  dma->drawRect(x0 - 1, 12, barW + 2, 7, C_GREY);
  dma->fillRect(x0, 13, barW * pct / 100, 5, C_CYAN);
  char b[8]; sprintf(b, "%d%%", pct);
  center5(b, 23, C_WHITE);
}

// ============================================================= state/save ====
void applyBrightness() { dma->setBrightness8(map(min<uint8_t>(cfg.bright, PANELS[variant].maxBright), 0, 100, 0, 255)); }
void requestSave() { saveDue = true; saveAt = millis() + 1500; }

void saveAll() {
  prefs.putUChar("ver", SAVE_VERSION);
  prefs.putBytes("cfg", &cfg, sizeof cfg);
  prefs.putBytes("tn", &tn, sizeof tn);
  prefs.putBytes("pk", &pk, sizeof pk);
  prefs.putBytes("sb", &sb, sizeof sb);
  Soccer snap = sc; snap.elapsedMs = scElapsed(); snap.running = false;   // resume paused after power loss
  prefs.putBytes("sc", &snap, sizeof snap);
}
void loadAll() {
  tnNew(false); sbNew(false); scNew(false); pkNew(false);
  if (prefs.getUChar("ver", 0) != SAVE_VERSION) return;
  if (prefs.getBytesLength("cfg") == sizeof cfg) prefs.getBytes("cfg", &cfg, sizeof cfg);
  if (prefs.getBytesLength("tn") == sizeof tn)   prefs.getBytes("tn", &tn, sizeof tn);
  if (prefs.getBytesLength("pk") == sizeof pk)   prefs.getBytes("pk", &pk, sizeof pk);
  if (prefs.getBytesLength("sb") == sizeof sb)   prefs.getBytes("sb", &sb, sizeof sb);
  if (prefs.getBytesLength("sc") == sizeof sc)   prefs.getBytes("sc", &sc, sizeof sc);
  if (cfg.game >= G_COUNT) cfg.game = G_TENNIS;
  cfg.bright = constrain(cfg.bright, 5, 100); cfg.volume = min<uint8_t>(cfg.volume, 100);
}

// JSON state, sent to the phone after every change (and echoed on serial)
void publishState() {
  JsonDocument d;
  static const char *SCR[] = { "splash", "menu", "game", "gamemenu", "adjust", "info", "live", "wifi", "update" };
  d["scr"] = SCR[scr]; d["game"] = GAME_KEYS[cfg.game];
  d["bn"] = boardName; d["id"] = chipId;
  d["bri"] = cfg.bright; d["vol"] = cfg.volume; d["mute"] = cfg.muted;
  if (cfg.game == G_PICKLE) {
    JsonArray n = d["n"].to<JsonArray>(); n.add(pk.n[0]); n.add(pk.n[1]);
    JsonArray ps = d["ps"].to<JsonArray>(); ps.add(pk.score[0]); ps.add(pk.score[1]);
    JsonArray pg = d["pg"].to<JsonArray>(); pg.add(pk.games[0]); pg.add(pk.games[1]);
    char call[12]; pkCallText(call, sizeof call);
    d["pv"] = pk.serving; d["pn"] = pk.serverNum; d["call"] = call;
    d["to"] = pk.gameTo; d["bo"] = pk.bestOf; d["dbl"] = pk.doubles; d["rly"] = pk.rally; d["done"] = pk.done;
  } else if (cfg.game == G_TENNIS) {
    JsonArray n = d["n"].to<JsonArray>(); n.add(tn.n[0]); n.add(tn.n[1]);
    JsonArray s = d["sets"].to<JsonArray>();
    for (int i = 0; i < tn.setCount; i++) { JsonArray a = s.add<JsonArray>(); a.add(tn.sets[i][0]); a.add(tn.sets[i][1]); }
    char l0[4], l1[4]; tnLabel(0, l0); tnLabel(1, l1);
    JsonArray p = d["pts"].to<JsonArray>(); p.add(l0); p.add(l1);
    d["srv"] = tn.server; d["tb"] = tn.tb; d["done"] = tn.done;
  } else if (cfg.game == G_SOFTBALL) {
    JsonArray n = d["n"].to<JsonArray>(); n.add(sb.t[0]); n.add(sb.t[1]);
    JsonArray inn = d["inn"].to<JsonArray>();
    for (int t = 0; t < 2; t++) {
      JsonArray a = inn.add<JsonArray>();
      for (int i = 0; i < MAX_INN && sb.inn[t][i] >= 0; i++) a.add(sb.inn[t][i]);
    }
    d["i"] = sb.inning; d["h"] = sb.half ? "bot" : "top";
    d["b"] = sb.b; d["s"] = sb.s; d["o"] = sb.o; d["fin"] = sb.final; d["max"] = sb.maxInn;
  } else {
    JsonArray n = d["n"].to<JsonArray>(); n.add(sc.t[0]); n.add(sc.t[1]);
    JsonArray s = d["sc"].to<JsonArray>(); s.add(sc.score[0]); s.add(sc.score[1]);
    d["half"] = sc.half; d["len"] = sc.halfMin; d["add"] = sc.addMin;
    d["secs"] = scElapsed() / 1000; d["run"] = sc.running; d["end"] = sc.ended;
  }
  char buf[512]; size_t len = serializeJson(d, buf, sizeof buf);
  Serial.println(buf);
  if (stateChr) { stateChr->setValue((uint8_t *)buf, len); if (bleConnected) stateChr->notify(); }
}

bool dirty = true;
void changed(bool save = true) { dirty = true; if (save) requestSave(); publishState(); }

// Second channel to the phone (INFO): Wi-Fi status, scan results and firmware-update progress.
void sendInfo(const String &json) {
  Serial.println(json);
  if (infoChr) { infoChr->setValue((const uint8_t *)json.c_str(), json.length()); if (bleConnected) infoChr->notify(); }
}
void publishSysInfo() {
  JsonDocument d;
  d["t"] = "sys"; d["fw"] = FW_VERSION; d["var"] = variant; d["vn"] = PANELS[variant].name;
  d["w"] = net::STATE_NAMES[net::state]; d["ssid"] = net::ssid; d["ip"] = net::ip(); d["ap"] = net::apName;
  d["lg"] = live::leagueMask; d["fav"] = live::favourites; d["idle"] = liveIdle;
  String out; serializeJson(d, out);
  sendInfo(out);
}

// ============================================================ navigation =====
void enterGame(uint8_t g, bool announce = true) {
  cfg.game = g; scr = SCR_GAME;
  if (announce) audio::say({ GAME_KEYS[g] });
  changed();
}
void exitToMain() {
  scr = SCR_MAIN; mainIdx = cfg.game;
  audio::say({ "main_menu" });
  changed();
}
void showLive(bool on) {
  if (on) {
    scr = SCR_LIVE; liveIdx = 0; liveFlipAt = millis() + LIVE_PAGE_MS;
    if (millis() - live::lastFetchMs > 60000) live::refreshNow = true;
  } else {
    scr = SCR_MAIN; lastInput = millis();
  }
  changed(false);
}
void openAdjust(Adj a, Screen ret, uint32_t timeoutMs) { adj = a; adjReturn = ret; adjTimeoutMs = timeoutMs; scr = SCR_ADJ; dirty = true; }

void undoCurrent() {
  bool ok = false;
  if (cfg.game == G_TENNIS)   ok = tnHist.pop(tn);
  if (cfg.game == G_PICKLE)   ok = pkHist.pop(pk);
  if (cfg.game == G_SOFTBALL) ok = sbHist.pop(sb);
  if (cfg.game == G_SOCCER)   { Soccer s; if ((ok = scHist.pop(s))) { uint32_t e = scElapsed(); bool r = sc.running; sc = s; sc.elapsedMs = e; sc.running = r; scRunStart = millis(); } }
  audio::say({ ok ? "undo" : "#beep" });
}
void newCurrent() {
  if (cfg.game == G_TENNIS)   { tnHist.push(tn); tnNew(); audio::say({ "new_match" }); }
  if (cfg.game == G_PICKLE)   { pkHist.push(pk); pkNew(); audio::say({ "new_match" }); }
  if (cfg.game == G_SOFTBALL) { sbHist.push(sb); sbNew(); audio::say({ "play_ball" }); }
  if (cfg.game == G_SOCCER)   { scHist.push(sc); scNew(); audio::say({ "new_match" }); }
}

void runGameMenu(GmAct a) {
  switch (a) {
    case GM_RESUME:   scr = SCR_GAME; break;
    case GM_CLOCK:    sc.running ? scPause() : scStart(); scr = SCR_GAME; break;
    case GM_NEXTHALF: scNextHalf(); scr = SCR_GAME; break;
    case GM_HALFLEN:  sc.halfMin = sc.halfMin == 20 ? 30 : sc.halfMin == 30 ? 45 : 20; scRecheckEnd(); audio::say({ "#beep" }); break;
    case GM_ADDED:    sc.addMin = (sc.addMin + 1) % 6; sc.addAnnounced = false; scRecheckEnd(); audio::say({ "#beep" }); break;
    case GM_INNINGS:  sb.maxInn = sb.maxInn == 5 ? 7 : sb.maxInn == 7 ? 9 : 5; audio::say({ "#beep" }); break;
    case GM_BESTOF:   tn.bestOf = tn.bestOf == 3 ? 5 : 3; audio::say({ "#beep" }); break;
    case GM_PKTO: {
      static const uint8_t targets[] = { 7, 9, 11, 15, 19, 21 };
      int i = 0; while (i < 6 && targets[i] <= pk.gameTo) i++;
      pk.gameTo = targets[i % 6]; audio::say({ "#beep" }); break;
    }
    case GM_PKBEST:   pk.bestOf = pk.bestOf == 1 ? 3 : pk.bestOf == 3 ? 5 : 1; audio::say({ "#beep" }); break;
    case GM_PKDBL:    pk.doubles = !pk.doubles; pk.serverNum = (!pkStarted() && pkHasServerNum()) ? 2 : 1; audio::say({ "#beep" }); break;
    case GM_PKRALLY:  pk.rally = !pk.rally; pk.serverNum = (!pkStarted() && pkHasServerNum()) ? 2 : 1; audio::say({ "#beep" }); break;
    case GM_PKSERVE:  pkSetServe(1 - pk.serving); audio::say({ "#beep" }); break;
    case GM_UNDO:     undoCurrent(); scr = SCR_GAME; break;
    case GM_NEW:      newCurrent(); scr = SCR_GAME; break;
    case GM_VOLUME:   openAdjust(ADJ_VOL, SCR_GMENU, 15000); break;
    case GM_SOUND:    cfg.muted = !cfg.muted; audio::setMuted(cfg.muted); if (!cfg.muted) audio::say({ "sound_on" }); break;
    case GM_BRIGHT:   openAdjust(ADJ_BRIGHT, SCR_GMENU, 15000); break;
    case GM_EXIT:     exitToMain(); return;
  }
  buildGameMenu();
  changed();
}

void adjustBy(int dir) {
  if (adj == ADJ_BRIGHT) { cfg.bright = constrain(cfg.bright + dir * 5, 5, 100); applyBrightness(); }
  else {
    cfg.volume = constrain(cfg.volume + dir * 5, 0, 100);
    audio::setVolume(cfg.volume);
    if (cfg.muted && dir > 0) { cfg.muted = false; audio::setMuted(false); }
    audio::say({ "#beep" });
  }
  dirty = true; requestSave();
}

void handleKey(keys::Event e) {
  if (e == keys::NONE) return;
  Serial.printf("key: %s\n", keys::name(e));
  lastInput = millis();
  switch (scr) {
    case SCR_SPLASH: scr = SCR_MAIN; break;
    case SCR_MAIN:
      if (e == keys::UP)   mainIdx = (mainIdx + MAIN_COUNT - 1) % MAIN_COUNT;
      if (e == keys::DOWN) mainIdx = (mainIdx + 1) % MAIN_COUNT;
      if (e == keys::PRESS) {
        const char *item = MAIN_ITEMS[mainIdx];
        if (mainIdx < G_COUNT) { enterGame(mainIdx); return; }
        if (!strcmp(item, "LIVE"))   { showLive(true); return; }
        if (!strcmp(item, "WIFI"))   { scr = SCR_WIFI; break; }
        if (!strcmp(item, "INFO"))   { scr = SCR_INFO; break; }
        openAdjust(!strcmp(item, "BRIGHT") ? ADJ_BRIGHT : ADJ_VOL, SCR_MAIN, 15000);
      }
      break;
    case SCR_GAME:
      if (e == keys::UP || e == keys::DOWN) { openAdjust(ADJ_BRIGHT, SCR_GAME, 2500); adjustBy(e == keys::UP ? 1 : -1); }
      if (e == keys::PRESS) { buildGameMenu(); gmIdx = 0; scr = SCR_GMENU; }
      if (e == keys::HOLD)  { exitToMain(); return; }
      break;
    case SCR_GMENU:
      if (e == keys::UP)   gmIdx = (gmIdx + gmCount - 1) % gmCount;
      if (e == keys::DOWN) gmIdx = (gmIdx + 1) % gmCount;
      if (e == keys::PRESS) { runGameMenu(gm[gmIdx].act); return; }
      if (e == keys::HOLD)  scr = SCR_GAME;
      break;
    case SCR_ADJ:
      if (e == keys::UP)   adjustBy(1);
      if (e == keys::DOWN) adjustBy(-1);
      if (e == keys::PRESS || e == keys::HOLD) { scr = adjReturn; if (scr == SCR_GMENU) buildGameMenu(); }
      break;
    case SCR_INFO:
      scr = SCR_MAIN;                                          // any key goes back
      break;
    case SCR_LIVE:                                             // up/down flip games, press/hold exits
      if (e == keys::UP)   { liveIdx--; liveFlipAt = millis() + LIVE_PAGE_MS * 2; }
      if (e == keys::DOWN) { liveIdx++; liveFlipAt = millis() + LIVE_PAGE_MS * 2; }
      if (e == keys::PRESS || e == keys::HOLD) { showLive(false); return; }
      break;
    case SCR_WIFI:                                             // press starts the setup hotspot
      if (e == keys::PRESS && !net::online()) { net::startAP(); audio::say({ "#beep" }); }
      else scr = SCR_MAIN;
      break;
    case SCR_OTA:
      break;                                                   // keys do nothing during an update
  }
  changed(false);
}

// =========================================================== JSON commands ===
//  Tennis   {"cmd":"point","p":0}                      p = 0 (player 1) or 1
//  Softball {"cmd":"ball"} strike foul out hit run      {"cmd":"innings","n":7}
//  Soccer   {"cmd":"goal","team":0}  {"cmd":"clock","act":"start|pause|toggle"}
//           {"cmd":"nexthalf"}  {"cmd":"halflen","min":30}  {"cmd":"added","min":2}
//  Any game {"cmd":"game","name":"soccer"}  {"cmd":"menu"}  {"cmd":"undo"}  {"cmd":"new"}
//           {"cmd":"names","a":"PAUL","b":"MIKE"}        (current game, or add "game":"tennis")
//           {"cmd":"bright","v":60}  {"cmd":"vol","v":70}  {"cmd":"mute","on":true}  {"cmd":"get"}
//           {"cmd":"bestof","n":5}
//  Pickle   {"cmd":"rally","p":0}  (side 0 or 1 won the rally)   {"cmd":"server","p":1} (who serves first)
//           {"cmd":"pickleconf","to":15,"bestof":3,"doubles":true,"rally":false}
//  Board    {"cmd":"boardname","name":"Court 1"}   ("" = back to CourtScore-<chip ID>)
//  Wi-Fi    {"cmd":"wifi","ssid":"Home","pass":"secret"}  {"cmd":"wifiscan"}  {"cmd":"wififorget"}
//           {"cmd":"wifisetup"} (start the setup hotspot)  {"cmd":"info"} (Wi-Fi + firmware status)
//  Live     {"cmd":"live","on":true}  {"cmd":"liveconf","lg":2047,"fav":"ATL,UGA","idle":true}
//           lg = bit mask of leagues in live.h order (NFL=1, NBA=2, MLB=4 ... WTA=1024, LA LIGA=2048, BUNDESLIGA=4096)
//  Update   {"cmd":"ota_begin","size":1234567,"var":0}  then the .bin bytes on the OTA characteristic,
//           {"cmd":"ota_end"} (or "ota_abort")    var: 0 = indoor screen, 1 = outdoor screen
//  Screen   {"cmd":"variant","v":1}   (switch indoor/outdoor profile; restarts the board)
void ensureGame(uint8_t g) { if (cfg.game != g || scr != SCR_GAME) { cfg.game = g; scr = SCR_GAME; } }

void handleCommand(const char *json) {
  JsonDocument d;
  if (deserializeJson(d, json)) { Serial.printf("bad JSON: %s\n", json); return; }
  const char *cmd = d["cmd"] | "";
  if (otaActive && strncmp(cmd, "ota_", 4) != 0) return;     // ignore everything else mid-update
  lastInput = millis();

  if (!strcmp(cmd, "point"))                    { ensureGame(G_TENNIS); tnPoint(constrain((int)(d["p"] | 0), 0, 1)); }
  else if (!strcmp(cmd, "ball") || !strcmp(cmd, "strike") || !strcmp(cmd, "foul") ||
           !strcmp(cmd, "out")  || !strcmp(cmd, "hit")    || !strcmp(cmd, "run"))
                                                { ensureGame(G_SOFTBALL); sbAction(cmd); }
  else if (!strcmp(cmd, "goal"))                { ensureGame(G_SOCCER); scGoal(constrain((int)(d["team"] | 0), 0, 1)); }
  else if (!strcmp(cmd, "clock")) {
    ensureGame(G_SOCCER);
    const char *a = d["act"] | "toggle";
    if (!strcmp(a, "start")) scStart(); else if (!strcmp(a, "pause")) scPause();
    else sc.running ? scPause() : scStart();
  }
  else if (!strcmp(cmd, "nexthalf"))            { ensureGame(G_SOCCER); scNextHalf(); }
  else if (!strcmp(cmd, "halflen"))             { int m = d["min"] | 45; if (m == 20 || m == 30 || m == 45) sc.halfMin = m; scRecheckEnd(); }
  else if (!strcmp(cmd, "added"))               { sc.addMin = constrain((int)(d["min"] | 0), 0, 15); sc.addAnnounced = false; scRecheckEnd(); }
  else if (!strcmp(cmd, "innings"))             { int n = d["n"] | 5; if (n >= 3 && n <= 9) sb.maxInn = n; }
  else if (!strcmp(cmd, "bestof"))              { int n = d["n"] | 3; tn.bestOf = n == 5 ? 5 : 3; }
  else if (!strcmp(cmd, "rally"))               { ensureGame(G_PICKLE); pkRally(constrain((int)(d["p"] | 0), 0, 1)); }
  else if (!strcmp(cmd, "server"))              { ensureGame(G_PICKLE); pkSetServe(constrain((int)(d["p"] | 0), 0, 1)); }
  else if (!strcmp(cmd, "pickleconf")) {
    if (d["to"].is<int>())      pk.gameTo = constrain(d["to"].as<int>(), 5, 25);
    if (d["bestof"].is<int>())  { int b = d["bestof"].as<int>(); pk.bestOf = (b == 3 || b == 5) ? b : 1; }
    if (d["doubles"].is<bool>()) pk.doubles = d["doubles"].as<bool>();
    if (d["rally"].is<bool>())   pk.rally = d["rally"].as<bool>();
    if (!pkStarted()) pk.serverNum = pkHasServerNum() ? 2 : 1;
  }
  else if (!strcmp(cmd, "game")) {
    const char *n = d["name"] | "";
    for (int g = 0; g < G_COUNT; g++) if (!strcmp(n, GAME_KEYS[g])) { enterGame(g); return; }
  }
  else if (!strcmp(cmd, "menu"))                { exitToMain(); return; }
  else if (!strcmp(cmd, "undo"))                undoCurrent();
  else if (!strcmp(cmd, "new"))                 newCurrent();
  else if (!strcmp(cmd, "names")) {
    uint8_t g = cfg.game;
    const char *gn = d["game"] | "";
    for (int i = 0; i < G_COUNT; i++) if (!strcmp(gn, GAME_KEYS[i])) g = i;
    const char *a = d["a"] | "", *b = d["b"] | "";
    // up to 12 letters; anything that doesn't fit its space on the panel scrolls
    if (g == G_TENNIS)   { if (*a) cleanName(tn.n[0], a, 12); if (*b) cleanName(tn.n[1], b, 12); }
    if (g == G_PICKLE)   { if (*a) cleanName(pk.n[0], a, 12); if (*b) cleanName(pk.n[1], b, 12); }
    if (g == G_SOFTBALL) { if (*a) cleanName(sb.t[0], a, 12); if (*b) cleanName(sb.t[1], b, 12); }
    if (g == G_SOCCER)   { if (*a) cleanName(sc.t[0], a, 12); if (*b) cleanName(sc.t[1], b, 12); }
  }
  else if (!strcmp(cmd, "bright"))              { cfg.bright = constrain((int)(d["v"] | 60), 5, 100); applyBrightness(); }
  else if (!strcmp(cmd, "vol"))                 { cfg.volume = constrain((int)(d["v"] | 70), 0, 100); audio::setVolume(cfg.volume); audio::say({ "#beep" }); }
  else if (!strcmp(cmd, "mute"))                { cfg.muted = d["on"] | true; audio::setMuted(cfg.muted); }
  else if (!strcmp(cmd, "get"))                 { publishState(); return; }
  else if (!strcmp(cmd, "boardname"))           { setBoardName(d["name"] | ""); }   // "" = back to default
  // ---- Wi-Fi ----
  else if (!strcmp(cmd, "wifi"))                { net::setCredentials(d["ssid"] | "", d["pass"] | ""); publishSysInfo(); return; }
  else if (!strcmp(cmd, "wififorget"))          { net::forget(); publishSysInfo(); return; }
  else if (!strcmp(cmd, "wifiscan"))            { net::startScan(); return; }
  else if (!strcmp(cmd, "wifisetup"))           { net::startAP(); scr = SCR_WIFI; }
  else if (!strcmp(cmd, "info"))                { publishSysInfo(); return; }
  // ---- live scores ----
  else if (!strcmp(cmd, "live"))                { showLive(d["on"] | true); return; }
  else if (!strcmp(cmd, "liveconf")) {
    if (d["lg"].is<int>())  { live::leagueMask = (uint16_t)(d["lg"].as<int>() & live::ALL_LEAGUES); prefs.putUShort("lg", live::leagueMask); }
    if (d["fav"].is<const char*>()) { strlcpy(live::favourites, d["fav"].as<const char*>(), sizeof live::favourites); prefs.putString("fav", live::favourites); }
    if (d["idle"].is<bool>()) { liveIdle = d["idle"].as<bool>(); prefs.putBool("idle", liveIdle); }
    live::refreshNow = true;
    publishSysInfo();
    return;
  }
  // ---- firmware update ----
  else if (!strcmp(cmd, "ota_begin")) {
    uint32_t size = d["size"] | 0;
    otaVariant = constrain((int)(d["var"] | (int)variant), 0, VAR_COUNT - 1);
    if (otaActive) Update.abort();
    otaActive = false; otaError = false;
    if (size < 100000 || size > 0x300000) { sendInfo("{\"t\":\"ota\",\"st\":\"err\",\"msg\":\"bad size\"}"); return; }
    live::paused = true;                                       // free Wi-Fi/TLS memory during the update
    if (!Update.begin(size, U_FLASH)) {
      String m = "{\"t\":\"ota\",\"st\":\"err\",\"msg\":\""; m += Update.errorString(); m += "\"}";
      sendInfo(m); live::paused = false; return;
    }
    const char *md5 = d["md5"] | "";
    if (strlen(md5) == 32) Update.setMD5(md5);               // a corrupted transfer is rejected at the end
    otaSize = size; otaGot = otaAcked = 0; otaActive = true;
    scr = SCR_OTA; dirty = true;
    sendInfo("{\"t\":\"ota\",\"st\":\"ready\"}");
    return;
  }
  else if (!strcmp(cmd, "ota_end")) {
    if (!otaActive) return;
    otaActive = false;
    if (otaGot == otaSize && Update.end(true)) {
      prefs.putUChar("var", otaVariant);
      saveAll();
      sendInfo("{\"t\":\"ota\",\"st\":\"done\"}");
      dma->clearScreen(); center5("UPDATED", 4, C_GREEN); center5("RESTART", 18, C_WHITE); dma->flipDMABuffer();
      delay(1500);
      ESP.restart();
    }
    String m = "{\"t\":\"ota\",\"st\":\"err\",\"msg\":\""; m += otaGot == otaSize ? Update.errorString() : "incomplete"; m += "\"}";
    Update.abort(); sendInfo(m);
    live::paused = false; scr = SCR_MAIN; dirty = true;
    return;
  }
  else if (!strcmp(cmd, "ota_abort"))           { if (otaActive) Update.abort(); otaActive = false; live::paused = false; scr = SCR_MAIN; }
  else if (!strcmp(cmd, "variant")) {
    int v = constrain((int)(d["v"] | 0), 0, VAR_COUNT - 1);
    if (v != variant) {
      prefs.putUChar("var", v); saveAll();
      sendInfo("{\"t\":\"sys\",\"st\":\"restarting\"}");
      delay(800); ESP.restart();
    }
    return;
  }
  else { Serial.printf("unknown cmd: %s\n", cmd); return; }
  changed();
}

// ------------------------------------------------------------- BLE glue ------
class CmdCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &info) override {
    char buf[CMD_MAX] = { 0 };
    std::string v = c->getValue();
    strlcpy(buf, v.c_str(), sizeof buf);
    xQueueSend(cmdQueue, buf, 0);                   // handled on the main loop, not the BLE task
  }
};
// Firmware bytes arrive here. Written straight to the spare app slot; the phone waits
// for an "ack" every 4 KB (sent from the main loop), so it never floods the board.
class OtaCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &info) override {
    if (!otaActive || otaError) return;
    std::string v = c->getValue();
    if (Update.write((uint8_t *)v.data(), v.size()) != v.size()) { otaError = true; return; }
    otaGot += v.size();
  }
};

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *s, NimBLEConnInfo &info) override { bleConnected = true; dirty = true; }
  void onDisconnect(NimBLEServer *s, NimBLEConnInfo &info, int reason) override {
    bleConnected = false; dirty = true; NimBLEDevice::startAdvertising();
  }
};

// Letters, digits, spaces and dashes, up to BOARD_NAME_MAX. Empty = the default chip-ID name.
void applyBoardName(const char *requested) {
  char clean[BOARD_NAME_MAX + 1]; int j = 0;
  for (int i = 0; requested && requested[i] && j < BOARD_NAME_MAX; i++) {
    char ch = requested[i];
    if (isalnum((unsigned char)ch) || ch == ' ' || ch == '-') clean[j++] = ch;
  }
  while (j && clean[j - 1] == ' ') j--;                        // trim trailing spaces
  clean[j] = 0;
  if (j) strlcpy(boardName, clean, sizeof boardName);
  else snprintf(boardName, sizeof boardName, "CourtScore-%s", chipId);
}

void setBoardName(const char *requested) {
  applyBoardName(requested);
  char def[BOARD_NAME_MAX + 1]; snprintf(def, sizeof def, "CourtScore-%s", chipId);
  prefs.putString("bname", strcmp(boardName, def) ? boardName : "");   // only custom names are stored
  NimBLEDevice::setDeviceName(boardName);
  bleAdvertise();          // new name is visible to phones scanning now (and after this phone disconnects)
  Serial.printf("board name: %s\n", boardName);
}

// Service UUID in the advertisement, the (up to 20 character) name in the scan response,
// so long names fit. iPhones read both when scanning.
void bleAdvertise() {
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  bool wasOn = adv->isAdvertising();
  if (wasOn) adv->stop();
  NimBLEAdvertisementData advData, scanData;
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  advData.addServiceUUID(NimBLEUUID(SERVICE_UUID));
  scanData.setName(boardName);
  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);
  if (wasOn || !bleConnected) adv->start();     // while a phone is connected the board stays hidden
}

void bleBegin() {
  uint64_t mac = ESP.getEfuseMac();             // factory MAC, unique per chip
  snprintf(chipId, sizeof chipId, "%02X%02X", (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  applyBoardName(prefs.getString("bname", "").c_str());
  Serial.printf("board name: %s (chip %s)\n", boardName, chipId);

  NimBLEDevice::init(boardName);
  NimBLEDevice::setMTU(517);                    // bigger packets: faster firmware updates
  NimBLEServer *server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  NimBLEService *svc = server->createService(SERVICE_UUID);
  NimBLECharacteristic *cmdChr = svc->createCharacteristic(CMD_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  cmdChr->setCallbacks(new CmdCallbacks());
  stateChr = svc->createCharacteristic(STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  infoChr = svc->createCharacteristic(INFO_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  NimBLECharacteristic *otaChr = svc->createCharacteristic(OTA_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  otaChr->setCallbacks(new OtaCallbacks());
  svc->start();
  bleAdvertise();
}

// ================================================================= setup =====
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\nCourtScore starting");

  prefs.begin("court", false);
  loadAll();
  variant = min<uint8_t>(prefs.getUChar("var", VAR_INDOOR), VAR_COUNT - 1);
  const PanelProfile &P = PANELS[variant];
  W = PANEL_W * P.chain; WIDE = W >= 128;
  Serial.printf("CourtScore %s, %s screen, %dx%d\n", FW_VERSION, P.name, W, H);
  live::leagueMask = prefs.getUShort("lg", live::ALL_LEAGUES);
  strlcpy(live::favourites, prefs.getString("fav", "").c_str(), sizeof live::favourites);
  liveIdle = prefs.getBool("idle", true);
  live::wideNames = WIDE;

  // I2C first (codec, wheel expander, RTC), before the panel takes over its pins
  if (!Wire.begin(I2C_SDA, I2C_SCL, 100000)) Serial.println("I2C: Wire.begin failed");
  delay(50);
  uint8_t pca = audio::begin(cfg.volume, cfg.muted);
  keys::begin(pca);
  if (!psramFound()) Serial.println("PSRAM not found: set Tools > PSRAM to \"OPI PSRAM\"");

  HUB75_I2S_CFG::i2s_pins pins = { P_R1, P.swapGreenBlue ? P_B1 : P_G1, P.swapGreenBlue ? P_G1 : P_B1,
                                    P_R2, P.swapGreenBlue ? P_B2 : P_G2, P.swapGreenBlue ? P_G2 : P_B2,
                                    P_A, P_B, P_C, P_D, P_E, P_LAT, P_OE, P_CLK };
  HUB75_I2S_CFG mx(PANEL_W, PANEL_H, P.chain, pins);
  mx.driver = P.driver;
  mx.i2sspeed = P.speed;
  mx.clkphase = P.clkphase;
  mx.latch_blanking = P.latchBlanking;
  mx.min_refresh_rate = P.minRefresh;
  mx.double_buff = true;                            // draw off-screen, then flip: no flicker
  dma = new MatrixPanel_I2S_DMA(mx);
  if (!dma->begin()) Serial.println("panel: DMA start failed");
  applyBrightness();
  C_WHITE  = dma->color565(255, 255, 255); C_YELLOW = dma->color565(255, 212, 0);
  C_GREEN  = dma->color565(34, 255, 85);   C_RED    = dma->color565(255, 42, 42);
  C_ORANGE = dma->color565(255, 106, 0);   C_BLUE   = dma->color565(43, 140, 255);
  C_GREY   = dma->color565(70, 70, 70);    C_FAINT  = dma->color565(38, 38, 38);
  C_DIMG   = dma->color565(18, 61, 28);    C_DIMR   = dma->color565(64, 16, 16);
  C_CYAN   = dma->color565(0, 200, 255);


  cmdQueue = xQueueCreate(8, CMD_MAX);
  bleBegin();

  net::onChange = [] { publishSysInfo(); dirty = true; };
  net::onScan = [](const String &nets) { sendInfo("{\"t\":\"scan\",\"nets\":" + nets + "}"); };
  net::begin(prefs, chipId);
  live::begin();

  splashUntil = millis() + 1800;
  audio::say({ "#chime", "welcome" });
  publishState();
}

// ================================================================== loop =====
void draw() {
  dma->clearScreen();
  switch (scr) {
    case SCR_SPLASH:
      center5("COURTSCORE", 4, C_CYAN, WIDE ? 2 : 1);
      { char b[16]; sprintf(b, "ID %s", chipId); center5(b, WIDE ? 23 : 18, C_GREY); }
      break;
    case SCR_MAIN:  drawMenu("MAIN MENU", MAIN_ITEMS[mainIdx], mainIdx, MAIN_COUNT); break;
    case SCR_GMENU: { char t[20]; sprintf(t, WIDE ? "%s MENU" : "%s", GAME_NAMES[cfg.game]); drawMenu(t, gm[gmIdx].label, gmIdx, gmCount); } break;
    case SCR_ADJ:   drawAdjust(); break;
    case SCR_INFO:  drawInfo(); break;
    case SCR_LIVE:  drawLive(); break;
    case SCR_WIFI:  drawWifi(); break;
    case SCR_OTA:   drawOta(); break;
    case SCR_GAME:
      if (cfg.game == G_TENNIS) drawTennis();
      else if (cfg.game == G_PICKLE) drawPickle();
      else if (cfg.game == G_SOFTBALL) drawSoftball();
      else drawSoccer();
      break;
  }
  dma->flipDMABuffer();
}

void loop() {
  uint32_t now = millis();

  // bluetooth commands
  char cmd[CMD_MAX];
  while (xQueueReceive(cmdQueue, cmd, 0) == pdTRUE) handleCommand(cmd);

  // serial commands (same JSON) for bench testing
  // A command runs on Enter (any line ending) or as soon as its closing } arrives,
  // so it works even with the Serial Monitor set to "No Line Ending".
  static char line[CMD_MAX]; static int len = 0, depth = 0;
  while (Serial.available()) {
    int ch = Serial.read();
    if (ch == 0xE2) { Serial.read(); ch = Serial.read(); ch = (ch == 0x9C || ch == 0x9D) ? '"' : '\''; }  // curly quotes -> straight
    bool run = false;
    if (ch == '\n' || ch == '\r') run = len > 0;
    else if (len < CMD_MAX - 1) {
      if (len == 0 && ch != '{') continue;                     // skip stray characters before a command
      line[len++] = (char)ch;
      if (ch == '{') depth++;
      if (ch == '}' && --depth == 0) run = true;
    }
    if (run) {
      line[len] = 0;
      Serial.printf("> %s\n", line);                          // echo so you can see it arrived
      handleCommand(line);
      len = depth = 0;
    }
  }

  handleKey(keys::poll());
  net::loop();

  // firmware update: acknowledge every 4 KB so the phone sends the next batch
  if (otaActive) {
    if (otaError) {
      Update.abort(); otaActive = false; live::paused = false; scr = SCR_MAIN; dirty = true;
      sendInfo("{\"t\":\"ota\",\"st\":\"err\",\"msg\":\"flash write failed\"}");
    } else if (otaGot - otaAcked >= 4096 || (otaGot == otaSize && otaAcked != otaGot)) {
      otaAcked = otaGot;
      sendInfo("{\"t\":\"ota\",\"st\":\"ack\",\"n\":" + String((uint32_t)otaAcked) + "}");
      dirty = true;
    }
  }

  // live scores: fetch only while they're on screen; flip to the next game every few seconds
  live::active = (scr == SCR_LIVE);
  if (scr == SCR_LIVE && (int32_t)(now - liveFlipAt) >= 0) { liveIdx++; liveFlipAt = now + LIVE_PAGE_MS; dirty = true; }
  if (liveIdle && scr == SCR_MAIN && net::online() && now - lastInput > LIVE_IDLE_MS) showLive(true);

  // screen timeouts
  if (scr == SCR_SPLASH && now > splashUntil) { scr = SCR_MAIN; mainIdx = cfg.game; dirty = true; }
  if (scr == SCR_ADJ && now - lastInput > adjTimeoutMs) { scr = adjReturn; if (scr == SCR_GMENU) buildGameMenu(); changed(false); }
  if (scr == SCR_GMENU && now - lastInput > 15000) { scr = SCR_GAME; changed(false); }

  // soccer clock keeps running even while a menu is open
  if (scTick()) changed();

  static uint32_t lastDraw = 0;
  // redraw on change, 4x a second for clocks/blinks, 25x a second while a name is scrolling
  if (dirty || now - lastDraw > (marqueeActive ? 40u : 250u)) { dirty = false; lastDraw = now; marqueeActive = false; draw(); }

  if (saveDue && (int32_t)(now - saveAt) >= 0) { saveDue = false; saveAll(); }
  delay(2);
}
