// live.h - live sports scores for the panel when nobody is scoring a game
//
// Scores come from ESPN's public scoreboard feed (the same one espn.com uses):
//   https://site.api.espn.com/apis/site/v2/sports/<sport>/<league>/scoreboard
// It's free and needs no key, but it's unofficial: ESPN could change or limit it at
// any time. If a league stops showing up, that's the first thing to check.
//
// A background task refreshes the enabled leagues every 60 s while live mode is on
// and Wi-Fi is connected; the display just rotates through what it last fetched.
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "teams.h"

namespace live {

// teams: which teams.h league its clubs come from ("*" = any soccer league, matched by name)
struct League { const char *tag; const char *path; bool tennis; const char *teams; };
static const League LEAGUES[] = {
  { "NFL",   "football/nfl",                      false, "NFL" },
  { "NBA",   "basketball/nba",                    false, "NBA" },
  { "MLB",   "baseball/mlb",                      false, "MLB" },
  { "NHL",   "hockey/nhl",                        false, "NHL" },
  { "NCAAF", "football/college-football",         false, nullptr },
  { "NCAAB", "basketball/mens-college-basketball",false, nullptr },
  { "EPL",   "soccer/eng.1",                      false, "EPL" },
  { "MLS",   "soccer/usa.1",                      false, "MLS" },
  { "UCL",   "soccer/uefa.champions",             false, "*" },
  { "ATP",   "tennis/atp",                        true,  nullptr },
  { "WTA",   "tennis/wta",                        true,  nullptr },
  // added later; new leagues go at the end so saved choices keep their bits
  { "LIGA",  "soccer/esp.1",                      false, "LALIGA" },
  { "BUND",  "soccer/ger.1",                      false, "BUNDESLIGA" },
};
constexpr int NUM_LEAGUES = sizeof(LEAGUES) / sizeof(League);
constexpr uint16_t ALL_LEAGUES = (1 << NUM_LEAGUES) - 1;

enum GameState : uint8_t { PRE = 0, IN = 1, POST = 2 };
struct Game {
  uint8_t league, state;
  char away[16], home[16];      // names as shown ("Falcons"; scrolls if it doesn't fit)
  char awayKey[12], homeKey[12];// our abbreviation (teams.h) or player surname, for favourites
  const TeamInfo *awayTeam, *homeTeam;   // colours/logo key, nullptr if not in teams.h
  char awayScore[16], homeScore[16];
  char status[24];              // "Q3 5:12", "FINAL", "7:30 PM ET"
};
constexpr int MAX_GAMES = 60;

// ---- settings (set by the sketch) ----
static uint16_t leagueMask = ALL_LEAGUES;
static char favourites[160] = "";           // "NFL:ATL,MLB:ATL,DJOKOVIC" - empty = show everything
static bool wideNames = false;              // true on a 128-wide screen

// ---- results (shared with the display) ----
static Game *games = nullptr;               // in PSRAM when available
static int gameCount = 0;
static volatile bool active = false;        // live screen showing (or idle mode on)
static volatile bool paused = false;        // during firmware updates
static volatile bool refreshNow = false;
static volatile bool fetching = false;
static uint32_t lastFetchMs = 0;
static SemaphoreHandle_t lock = nullptr;

static void upcase(char *dst, const char *src, size_t n) {
  size_t j = 0;
  for (size_t i = 0; src && src[i] && j + 1 < n; i++) {
    char c = src[i];
    if ((unsigned char)c >= 128) continue;                   // drop accents the font can't show
    dst[j++] = toupper(c);
  }
  dst[j] = 0;
}

// "N. Djokovic" -> "DJOKOVIC"
static void surname(char *dst, const char *src, size_t n) {
  const char *p = src ? strrchr(src, ' ') : nullptr;
  upcase(dst, p ? p + 1 : src, n);
}

// Favourites: "NFL:ATL" (one league's team), or just "ATL" / "DJOKOVIC" (any league).
static bool isFavourite(const Game &g) {
  if (!favourites[0]) return true;
  char list[160]; strlcpy(list, favourites, sizeof list);
  char *save = nullptr;
  for (char *t = strtok_r(list, ", ", &save); t; t = strtok_r(nullptr, ", ", &save)) {
    char up[32]; upcase(up, t, sizeof up);
    char *colon = strchr(up, ':');
    if (colon) {
      *colon = 0;
      const char *abbr = colon + 1;
      for (const TeamInfo *tm : { g.awayTeam, g.homeTeam })
        if (tm && !strcmp(tm->league, up) && !strcmp(tm->abbr, abbr)) return true;
    } else if (!strcmp(up, g.awayKey) || !strcmp(up, g.homeKey)) return true;
  }
  return false;
}

// Our team for ESPN's abbreviation + short name in this league (nullptr if unknown)
static const TeamInfo *lookupTeam(const League &L, const char *abbr, const char *shortName) {
  if (!L.teams) return nullptr;
  if (strcmp(L.teams, "*")) return findTeam(L.teams, abbr, shortName);
  for (const char *lg : { "EPL", "LALIGA", "BUNDESLIGA", "MLS" }) {   // Champions League: by name
    const TeamInfo *t = findTeam(lg, "", shortName);
    if (t) return t;
  }
  return nullptr;
}

static uint8_t stateOf(const char *s) {
  if (s && !strcmp(s, "in")) return IN;
  if (s && !strcmp(s, "post")) return POST;
  return PRE;
}

static void setStatus(Game &g, JsonVariantConst type) {
  upcase(g.status, type["shortDetail"] | "", sizeof g.status);
  g.state = stateOf(type["state"] | "pre");
}

// One league's scoreboard, appended to out[]. Returns how many games were added.
static int fetchLeague(int li, Game *out, int room) {
  const League &L = LEAGUES[li];
  char url[128];
  snprintf(url, sizeof url, "https://site.api.espn.com/apis/site/v2/sports/%s/scoreboard", L.path);

  WiFiClientSecure tls;
  tls.setInsecure();                          // public scores: no certificate check needed
  HTTPClient http;
  http.useHTTP10(true);                       // plain stream, so we can parse as it downloads
  http.setTimeout(8000);
  if (!http.begin(tls, url)) return 0;
  int code = http.GET();
  if (code != 200) { Serial.printf("live: %s HTTP %d\n", L.tag, code); http.end(); return 0; }

  // Keep only the few fields we show; the full feed can be hundreds of KB.
  JsonDocument filter;
  JsonObject ev = filter["events"][0].to<JsonObject>();
  ev["status"]["type"]["state"] = true;
  ev["status"]["type"]["shortDetail"] = true;
  JsonObject comp = ev["competitions"][0].to<JsonObject>();
  comp["status"]["type"]["state"] = true;
  comp["status"]["type"]["shortDetail"] = true;
  JsonObject who = comp["competitors"][0].to<JsonObject>();
  who["homeAway"] = true; who["score"] = true; who["winner"] = true;
  who["team"]["abbreviation"] = true; who["team"]["shortDisplayName"] = true;
  who["athlete"]["shortName"] = true; who["athlete"]["displayName"] = true;
  who["linescores"][0]["value"] = true;
  ev["groupings"][0]["competitions"] = filter["events"][0]["competitions"];   // tennis nests matches here

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream(),
                                             DeserializationOption::Filter(filter),
                                             DeserializationOption::NestingLimit(24));
  http.end();
  if (err) { Serial.printf("live: %s parse error %s\n", L.tag, err.c_str()); return 0; }

  int added = 0;
  auto addTeamGame = [&](JsonVariantConst e) {
    if (added >= room) return;
    JsonVariantConst c = e["competitions"][0];
    Game g{}; g.league = li;
    setStatus(g, e["status"]["type"]);
    for (JsonVariantConst t : c["competitors"].as<JsonArrayConst>()) {
      bool home = !strcmp(t["homeAway"] | "", "home");
      const char *abbr = t["team"]["abbreviation"] | "?";
      const char *shortName = t["team"]["shortDisplayName"] | abbr;
      const TeamInfo *tm = lookupTeam(L, abbr, shortName);
      (home ? g.homeTeam : g.awayTeam) = tm;
      upcase(home ? g.home : g.away, shortName, sizeof g.home);      // full short name; scrolls if long
      upcase(home ? g.homeKey : g.awayKey, tm ? tm->abbr : abbr, sizeof g.homeKey);
      if (g.state != PRE) strlcpy(home ? g.homeScore : g.awayScore, t["score"] | "0", sizeof g.homeScore);
    }
    if (isFavourite(g)) out[added++] = g;
  };

  // Tennis: one entry per match, scores are the set games ("6 4 3")
  int tennisLive = 0, tennisOther = 0;
  auto addTennisMatch = [&](JsonVariantConst c) {
    if (added >= room) return;
    Game g{}; g.league = li;
    setStatus(g, c["status"]["type"]);
    if (g.state == IN) { if (tennisLive >= 12) return; tennisLive++; }
    else { if (tennisOther >= 6) return; tennisOther++; }    // a few finals/upcoming, not the whole draw
    int side = 0;
    for (JsonVariantConst t : c["competitors"].as<JsonArrayConst>()) {
      if (side > 1) break;
      const char *nm = t["athlete"]["shortName"] | (t["athlete"]["displayName"] | "?");
      char *name = side ? g.home : g.away;
      surname(name, nm, sizeof g.home);
      surname(side ? g.homeKey : g.awayKey, nm, sizeof g.homeKey);
      char sets[16] = ""; size_t len = 0;
      for (JsonVariantConst s : t["linescores"].as<JsonArrayConst>()) {
        len += snprintf(sets + len, sizeof sets - len, len ? " %d" : "%d", (int)(s["value"] | 0));
        if (len >= sizeof sets - 1) break;
      }
      strlcpy(side ? g.homeScore : g.awayScore, sets, sizeof g.homeScore);
      side++;
    }
    if (side == 2 && isFavourite(g)) out[added++] = g;
  };

  for (JsonVariantConst e : doc["events"].as<JsonArrayConst>()) {
    if (!L.tennis) { addTeamGame(e); continue; }
    for (JsonVariantConst grp : e["groupings"].as<JsonArrayConst>())
      for (JsonVariantConst c : grp["competitions"].as<JsonArrayConst>()) addTennisMatch(c);
    for (JsonVariantConst c : e["competitions"].as<JsonArrayConst>()) addTennisMatch(c);
  }
  Serial.printf("live: %s %d games\n", L.tag, added);
  return added;
}

static void fetchAll() {
  fetching = true;
  Game *tmp = (Game *)heap_caps_malloc(sizeof(Game) * MAX_GAMES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!tmp) tmp = (Game *)malloc(sizeof(Game) * MAX_GAMES);
  if (!tmp) { fetching = false; return; }
  int n = 0;
  for (int li = 0; li < NUM_LEAGUES && n < MAX_GAMES; li++) {
    if (!(leagueMask & (1 << li)) || paused || !active) continue;
    n += fetchLeague(li, tmp + n, MAX_GAMES - n);
  }
  // live games first, then finals, then upcoming
  std::stable_sort(tmp, tmp + n, [](const Game &a, const Game &b) {
    static const uint8_t rank[] = { 2, 0, 1 };                // PRE, IN, POST
    return rank[a.state] < rank[b.state];
  });
  xSemaphoreTake(lock, portMAX_DELAY);
  memcpy(games, tmp, sizeof(Game) * n);
  gameCount = n;
  xSemaphoreGive(lock);
  free(tmp);
  lastFetchMs = millis();
  fetching = false;
}

static void task(void *) {
  for (;;) {
    bool due = refreshNow || lastFetchMs == 0 || millis() - lastFetchMs > 60000;
    if (active && !paused && WiFi.status() == WL_CONNECTED && due) {
      refreshNow = false;
      fetchAll();
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

static void begin() {
  lock = xSemaphoreCreateMutex();
  games = (Game *)heap_caps_malloc(sizeof(Game) * MAX_GAMES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!games) games = (Game *)malloc(sizeof(Game) * MAX_GAMES);
  xTaskCreatePinnedToCore(task, "live", 12288, nullptr, 1, nullptr, 0);
}

// Copy one game out for drawing (safe while a refresh is running).
static bool get(int i, Game &out, int &count) {
  xSemaphoreTake(lock, portMAX_DELAY);
  count = gameCount;
  bool ok = i >= 0 && i < gameCount;
  if (ok) out = games[i];
  xSemaphoreGive(lock);
  return ok;
}

} // namespace live
