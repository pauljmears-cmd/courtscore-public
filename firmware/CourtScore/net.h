// net.h - Wi-Fi for CourtScore (live scores need it; scoring never does)
//
//  - Joins the saved network at power-up.
//  - With no saved network, or if the saved one can't be reached for 30 s, it starts an
//    open setup hotspot "CS-Setup-XXXX". Joining it opens a setup page (like hotel Wi-Fi)
//    where you pick your network. The app can also send the network over Bluetooth.
//  - The hotspot turns off once the board is online.
//  - 2.4 GHz networks with a normal password only (no login pages, no enterprise Wi-Fi).
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

namespace net {

enum State : uint8_t { OFF, CONNECTING, ONLINE, SETUP };
static const char *STATE_NAMES[] = { "off", "connecting", "online", "setup" };

static State state = OFF;
static char ssid[33] = "", pass[65] = "", apName[24] = "";
static bool apOn = false, scanning = false;
static uint32_t connectStart = 0, lastRetry = 0;
static Preferences *store = nullptr;
static WebServer web(80);
static DNSServer dns;
static void (*onChange)() = nullptr;           // set by the sketch: republish Wi-Fi status
static void (*onScan)(const String &json) = nullptr;
static String lastScanJson = "[]";

static void changed() { if (onChange) onChange(); }
static bool online() { return state == ONLINE; }
static String ip() { return online() ? WiFi.localIP().toString() : String(""); }

static void connectSaved() {
  if (!ssid[0]) return;
  WiFi.begin(ssid, pass);
  connectStart = lastRetry = millis();
  if (state != SETUP) state = CONNECTING;
  Serial.printf("wifi: connecting to %s\n", ssid);
  changed();
}

// ---- setup page --------------------------------------------------------------
static String htmlEscape(const String &s) {
  String o; for (char c : s) { if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;"; else if (c == '"') o += "&quot;"; else o += c; }
  return o;
}

static void pageRoot() {
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) { WiFi.scanNetworks(true); n = 0; }
  String opts;
  for (int i = 0; i < n && i < 20; i++) {
    String s = WiFi.SSID(i); if (!s.length()) continue;
    opts += "<option>" + htmlEscape(s) + "</option>";
  }
  String page =
    "<!DOCTYPE html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>CourtScore Wi-Fi</title><style>body{font-family:-apple-system,sans-serif;background:#111;color:#eee;"
    "max-width:420px;margin:auto;padding:20px}input,select,button{width:100%;padding:12px;margin:6px 0 14px;"
    "font-size:17px;border-radius:10px;border:1px solid #444;background:#222;color:#eee;box-sizing:border-box}"
    "button{background:#ffb000;color:#111;font-weight:700;border:0}</style></head><body>"
    "<h2>CourtScore Wi-Fi</h2><p>Pick your 2.4 GHz network.</p><form method=post action=/save>"
    "<label>Network</label><select name=pick onchange=\"document.getElementById('s').value=this.value\">"
    "<option value=''>Choose...</option>" + opts + "</select>"
    "<label>or type its name</label><input id=s name=ssid maxlength=32>"
    "<label>Password</label><input name=pass type=password maxlength=64>"
    "<button>Connect</button></form><p><a style=color:#ffb000 href=/>Refresh list</a></p></body></html>";
  web.send(200, "text/html", page);
  WiFi.scanNetworks(true);                                   // fresh list for next time
}

static void setCredentials(const char *s, const char *p);

static void pageSave() {
  String s = web.arg("ssid"); if (!s.length()) s = web.arg("pick");
  String p = web.arg("pass");
  if (!s.length()) { web.send(400, "text/html", "<p>No network chosen. <a href=/>Back</a></p>"); return; }
  web.send(200, "text/html",
    "<meta name=viewport content='width=device-width,initial-scale=1'><body style='font-family:sans-serif;"
    "background:#111;color:#eee;padding:20px'><h2>Connecting...</h2><p>Watch the scoreboard: it shows "
    "<b>WIFI OK</b> when it's online, and this hotspot closes. If it comes back, the password was wrong.</p>");
  delay(300);
  setCredentials(s.c_str(), p.c_str());
}

static void startAP() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apName);                                       // open network, setup only
  dns.start(53, "*", WiFi.softAPIP());                       // every name -> us, so the setup page pops up
  web.on("/", pageRoot);
  web.on("/save", HTTP_POST, pageSave);
  web.onNotFound([] { web.sendHeader("Location", "http://192.168.4.1/"); web.send(302, "text/plain", ""); });
  web.begin();
  apOn = true; state = SETUP;
  WiFi.scanNetworks(true);
  Serial.printf("wifi: setup hotspot %s started\n", apName);
  changed();
}

static void stopAP() {
  if (!apOn) return;
  web.stop(); dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apOn = false;
  Serial.println("wifi: setup hotspot stopped");
}

// ---- public API ----------------------------------------------------------------
static void setCredentials(const char *s, const char *p) {
  strlcpy(ssid, s, sizeof ssid); strlcpy(pass, p ? p : "", sizeof pass);
  store->putString("wssid", ssid); store->putString("wpass", pass);
  WiFi.disconnect(false, false);
  if (state != SETUP) state = CONNECTING;
  connectSaved();
}

static void forget() {
  ssid[0] = pass[0] = 0;
  store->remove("wssid"); store->remove("wpass");
  WiFi.disconnect(false, true);
  state = OFF;
  startAP();
}

static void startScan() {
  if (scanning) return;
  scanning = true;
  WiFi.scanNetworks(true);
}

static void begin(Preferences &p, const char *chipId) {
  store = &p;
  snprintf(apName, sizeof apName, "CS-Setup-%s", chipId);
  strlcpy(ssid, p.getString("wssid", "").c_str(), sizeof ssid);
  strlcpy(pass, p.getString("wpass", "").c_str(), sizeof pass);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);                       // modem sleep: required for Wi-Fi + Bluetooth together
  WiFi.setAutoReconnect(true);
  WiFi.setHostname("courtscore");
  if (ssid[0]) connectSaved(); else startAP();
}

static void loop() {
  if (apOn) { dns.processNextRequest(); web.handleClient(); }
  uint32_t now = millis();
  bool linked = WiFi.status() == WL_CONNECTED;

  if (linked && state != ONLINE) {
    state = ONLINE;
    Serial.printf("wifi: online, %s\n", WiFi.localIP().toString().c_str());
    stopAP();
    changed();
  } else if (!linked && state == ONLINE) {
    state = CONNECTING; connectStart = now;                  // auto-reconnect is on
    changed();
  }
  // saved network unreachable for 30 s: open the setup hotspot as well
  if (state == CONNECTING && now - connectStart > 30000) startAP();
  // in setup mode, keep retrying the saved network every 60 s while nobody is on the hotspot
  if (state == SETUP && ssid[0] && now - lastRetry > 60000 && WiFi.softAPgetStationNum() == 0) connectSaved();

  if (scanning) {
    int n = WiFi.scanComplete();
    if (n >= 0) {
      String j = "[";
      int shown = 0;
      for (int i = 0; i < n && shown < 12; i++) {
        String s = WiFi.SSID(i); if (!s.length()) continue;
        s.replace("\"", "'");
        if (shown++) j += ",";
        j += "{\"s\":\"" + s + "\",\"r\":" + String(WiFi.RSSI(i)) + ",\"l\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN) + "}";
      }
      j += "]";
      lastScanJson = j;
      WiFi.scanDelete();
      scanning = false;
      if (onScan) onScan(j);
    }
  }
}

} // namespace net
