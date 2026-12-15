/*
  Automatic Rain Cover (ESP32)
  ----------------------------
  Parts: ESP32, MG996R servo (hinge), rain sensor, LDR, buzzer

  Behavior:
    - Rain detected (or dark)  -> cover swings DOWN over the cover contents, buzzer 30 s
    - Dry and bright again     -> cover flips UP and opens,         buzzer 30 s
    - Servo moves slowly (smooth sweep) so the big panel doesn't slam
    - A new condition must hold 3 s before the cover moves
    - Buzzer is non-blocking, sensors keep running while it sounds

  Wiring:
    Water sensor  S -> D34, + -> D33, - -> GND
    LDR:  D32 -> LDR -> D35 -> 10k resistor -> GND   (D32 acts as the 3.3V supply)
    Servo signal -> GPIO26 (D26)
    Servo power  -> SEPARATE 5V supply (+), supply (-) tied to ESP32 GND
    Buzzer (+) -> GPIO25, (-) -> GND

  ADD-ONS (new pins only, everything above is unchanged):
    Green LED (online)   -> GPIO27 (D27) -> 220 ohm -> LED -> GND
    Red LED (offline)    -> GPIO13 (D13) -> 220 ohm -> LED -> GND
    16x2 BARE LCD (16 pins, 4-bit mode, no I2C backpack, RW -> GND, D0-D3 empty):
      RS -> D21, E -> D22, D4 -> D23, D5 -> D17, D6 -> D16, D7 -> D4
      VDD -> 5V rail, GND (VSS), K and RW -> GND rail, A -> 220 ohm -> 5V rail
      V0 (contrast) -> middle pin of the 10k pot (pot outer pins -> 5V rail and GND rail)
    4-digit 7-segment    -> NOT USED in this version
    Battery sense        -> OFF by default (power bank). Only for a battery build: define BATTERY_SENSE_ENABLED 1 in secrets.h, then battery (+) -> 100k -> GPIO36 (VP) -> 100k -> GND
    No extra libraries: the LCD driver is built into this sketch.
    LEDs:  green = online (website is answering), red = offline, red blinking = setup mode.
    LCD:   line 1 = ONLINE/OFFLINE + cover, line 2 = readings (or why it is offline).

  Website link (Django on PythonAnywhere):
    Every SYNC_EVERY_MS the ESP32 POSTs its readings to SERVER_URL and the
    server answers with a waiting command: "open", "closed" or "auto".
    open/closed -> manual mode for 10 min, auto -> back to automatic mode.
    The ESP32 only needs normal Wi-Fi with internet (no port forwarding).

  Changing Wi-Fi WITHOUT the Arduino IDE (setup mode):
  The Wi-Fi name, password, server URL and API key are saved inside the ESP32.
  If it cannot join Wi-Fi (for example at a new house), it starts its own network
  called "DryingRack-Setup". Connect your phone to it, the setup page opens
  (or go to 192.168.4.1), choose the new Wi-Fi and type its password, press Save.
  You can also hold the BOOT button for 3 s at any time to open setup mode.
  The same page works at http://dryingrack.local while the rack is on your Wi-Fi.
  For rack owners the page shows ONLY the Wi-Fi fields. The server URL and API key are
  never shown and cannot be changed there (they are asked once, only on a rack that
  has none saved yet). To let the installer change them later, set INSTALLER_PIN in
  secrets.h: then /advanced asks for that PIN first.
  secrets.h is now OPTIONAL: it is only used as the first-time default.

Libraries needed: ESP32Servo (Arduino Library Manager). The rest is built in.
*/

#include <ESP32Servo.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>

// secrets.h is optional now. If it exists its values are the first-time defaults.
#if __has_include("secrets.h")
  #include "secrets.h"   // WIFI_SSID, WIFI_PASSWORD, SERVER_URL, API_KEY
#endif
#ifndef WIFI_SSID
  #define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
  #define WIFI_PASSWORD ""
#endif
#ifndef SERVER_URL
  #define SERVER_URL ""
#endif
#ifndef API_KEY
  #define API_KEY ""
#endif
#ifndef BATTERY_SENSE_ENABLED
  #define BATTERY_SENSE_ENABLED 0   // 0 = powered by a power bank (nothing on pin VP). Set to 1 in secrets.h only if you wire a battery divider to VP.
#endif
#ifndef INSTALLER_PIN
  #define INSTALLER_PIN ""   // optional: set a PIN in secrets.h to allow changing the server / API key from the web page
#endif

// ---------- Setup mode (change Wi-Fi from your phone) ----------
const char* SETUP_AP_NAME = "DryingRack-Setup";   // open network, no password
const int   SETUP_BUTTON_PIN = 0;                 // BOOT button on most ESP32 boards
const unsigned long BUTTON_HOLD_MS         = 3000;    // hold BOOT 3 s to open setup
const unsigned long PORTAL_AFTER_OFFLINE_MS = 30000;  // any connection problem for 30 s -> open setup
const unsigned long PORTAL_MAX_MS          = 600000;  // button-opened setup closes after 10 min

const unsigned long MANUAL_HOLD_MS = 600000;  // manual command holds 10 minutes
const unsigned long SYNC_EVERY_MS  = 5000;    // talk to the website every 5 s

unsigned long lastWebHit = 0;              // last time someone used the settings page

// ---------- Pins ----------
const int RAIN_PIN   = 34;
const int LIGHT_PIN  = 35;  
const int SERVO_PIN  = 26;
const int BUZZER_PIN = 25;
const int LIGHT_POWER_PIN = 32;  // gives the LDR its 3.3V, so no 3V3 pin is needed

// ---------- Settings you can tune ----------
// Water sensor: reading goes UP when wet. (Rain module YL-83: goes DOWN when wet.)
const bool WET_IS_HIGH      = false;   // true = water sensor, false = rain module
const int  RAIN_THRESHOLD   = 2500;    // calibrate: a value between your dry and wet readings
// Powering the sensor only while reading stops its metal traces from corroding.
const bool POWER_SENSOR_FROM_PIN = true;  // true: sensor + wire goes to SENSOR_POWER_PIN
const int  SENSOR_POWER_PIN = 33;         // false: put + on 3V3 instead
const int  LIGHT_DARK_BELOW = 800;   // light reading BELOW this = dark
const int  LIGHT_BRIGHT_ABOVE = 1000; // once dark, it must rise ABOVE this to count as bright again
                                      // (the gap stops the cover flip-flopping near the threshold)
const bool CLOSE_WHEN_DARK  = true;  // protect items from night dew

// Swap these two numbers if your cover moves the wrong way
const int  CLOSED_ANGLE = 130;    // cover flat over the cover contents
const int  OPEN_ANGLE   = 0;  // cover flipped up

const unsigned long MOVE_STEP_MS     = 20;     // 1 degree every 20 ms (slower = gentler)
const unsigned long BUZZ_DURATION_MS = 30000;  // 30 seconds
const unsigned long BEEP_STEP_MS     = 500;
const unsigned long CONFIRM_MS       = 3000;
const unsigned long READ_EVERY_MS    = 500;
const int SAMPLES = 10;

// ---------- NEW add-ons: extra pins only (none of the pins above were changed) ----------
const int LED_ONLINE_PIN  = 27;   // green LED  (D27)
const int LED_OFFLINE_PIN = 13;   // red LED    (D13)
const int LCD_RS_PIN      = 21;   // bare LCD RS (D21)
const int LCD_E_PIN       = 22;   // bare LCD E  (D22)
const int LCD_D4_PIN      = 23;   // bare LCD D4 (D23)
const int LCD_D5_PIN      = 17;   // bare LCD D5 (D17)
const int LCD_D6_PIN      = 16;   // bare LCD D6 (D16)
const int LCD_D7_PIN      = 4;    // bare LCD D7 (D4)
const int SEG_CLK_PIN     = 18;   // TM1637 CLK (D18)
const int SEG_DIO_PIN     = 19;   // TM1637 DIO (D19)
const int BATTERY_PIN     = 36;   // battery divider middle (VP), input only, ADC1 so it works with Wi-Fi

const unsigned long ONLINE_TIMEOUT_MS = 15000;  // no good reply from the website for 15 s = offline
const unsigned long LCD_REFRESH_MS    = 250;
const unsigned long SEG_PAGE_MS       = 3000;   // 7-segment changes page every 3 s
const uint8_t SEG_BRIGHTNESS          = 4;      // 0 (dim) .. 7 (bright)

const float BATTERY_DIVIDER   = 2.0;   // 100k + 100k divider. Change if you use other resistors.
const int   BATTERY_NONE_BELOW_MV = 400;  // pin below this = no battery wired (running from USB)
const int   BATTERY_LOW_PCT   = 20;

enum CoverState { COVER_OPEN, COVER_CLOSED };

Servo cover;
CoverState state  = COVER_OPEN;
CoverState wanted = COVER_OPEN;
unsigned long wantedSince = 0;
unsigned long lastRead = 0;

int currentAngle = OPEN_ANGLE;
int targetAngle  = OPEN_ANGLE;
unsigned long lastStep = 0;

// Why the cover last moved: "rain", "dark", "clear" or "manual". Sent to the website
// so the activity log shows the reason the ESP32 really acted on.
String moveReason = "clear";
String wantedReason = "clear";
bool darkLatched = false;

bool buzzing = false;
bool buzzerLevel = false;
unsigned long buzzStart = 0;
unsigned long lastBeep = 0;

int rainRaw = 0, lightRaw = 0;
bool manual = false;
unsigned long manualUntil = 0;
unsigned long lastWifiTry = 0;
unsigned long lastSync = 0;

// Saved settings (stored in the ESP32's own memory)
Preferences prefs;
WebServer web(80);
DNSServer dns;
String cfgSsid, cfgPass, cfgUrl, cfgKey;
bool portalOn = false, portalManual = false;
unsigned long portalStart = 0, offlineSince = 0, btnDownSince = 0;
String scanOptions;
const char* MDNS_NAME = "dryingrack";   // http://dryingrack.local
bool mdnsOn = false;
int lastSyncCode = 0;
unsigned long lastSyncAt = 0;
bool syncedOnce = false;            // a sync with the website has worked at least once
unsigned long lastSyncOkAt = 0;     // when the website last answered with HTTP 200

// Add-on state
int batteryPct = -1;                // -1 = no battery wired
int batteryMv  = 0;
unsigned long lastBatt = 0, lastDisp = 0;
bool lcdReady = false;              // set when the LCD has been initialised

void loadConfig() {
  prefs.begin("rack", false);
  cfgSsid = prefs.getString("ssid", WIFI_SSID);
  cfgPass = prefs.getString("pass", WIFI_PASSWORD);
  cfgUrl  = prefs.getString("url",  SERVER_URL);
  cfgKey  = prefs.getString("key",  API_KEY);
  prefs.end();
}

void saveConfig() {
  prefs.begin("rack", false);
  prefs.putString("ssid", cfgSsid);
  prefs.putString("pass", cfgPass);
  prefs.putString("url",  cfgUrl);
  prefs.putString("key",  cfgKey);
  prefs.end();
}

String esc(String t) {
  t.replace("&", "&amp;"); t.replace("<", "&lt;"); t.replace(">", "&gt;"); t.replace("\"", "&quot;");
  return t;
}

String pageHead() {
  return F("<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'><title>Drying Rack Setup</title><style>body{font-family:system-ui,sans-serif;background:#0b1a24;color:#e8f1f2;margin:0;padding:16px}main{max-width:460px;margin:0 auto}h1{font-size:1.3rem}label{display:block;margin:12px 0 4px;font-size:.85rem;color:#9fb4bd}input{width:100%;box-sizing:border-box;padding:11px;border-radius:10px;border:1px solid #2a4452;background:#0f2431;color:#e8f1f2;font-size:1rem}button{margin-top:16px;width:100%;padding:13px;border:0;border-radius:10px;background:#2dd4bf;color:#05211d;font-weight:700;font-size:1rem}button.s{background:#1b3646;color:#e8f1f2;margin-top:6px;padding:9px;font-size:.85rem}.card{background:#0f2431;border:1px solid #2a4452;border-radius:12px;padding:12px;margin-top:14px}.row{display:flex;justify-content:space-between;gap:12px;padding:6px 0;border-bottom:1px solid #1b3646;font-size:.9rem}.row>span{color:#9fb4bd}.row>b{text-align:right;word-break:break-all}small{color:#9fb4bd}</style></head><body><main>");
}

String maskKey(const String& k) {
  if (!k.length()) return "(not set)";
  if (k.length() <= 8) return "........";
  return k.substring(0, 4) + "...." + k.substring(k.length() - 4);
}

String row(const String& label, const String& value) {
  return "<div class=row><span>" + label + "</span><b>" + value + "</b></div>";
}

String statusCard() {
  bool on = WiFi.status() == WL_CONNECTED;
  String c = "<div class=card><b>Current status</b>";
  c += row("Wi-Fi", on ? esc(WiFi.SSID()) : String("not connected"));
  if (on) {
    c += row("Signal", String(WiFi.RSSI()) + " dBm");
    c += row("Device IP", WiFi.localIP().toString());
    if (mdnsOn) c += row("Address", String(MDNS_NAME) + ".local");
  }
  String site;
  if (!lastSyncAt) site = "waiting for first sync";
  else if (lastSyncCode == 200) site = "connected (" + String((millis() - lastSyncAt) / 1000) + " s ago)";
  else if (lastSyncCode == 401 || lastSyncCode == 403) site = "not accepted (HTTP " + String(lastSyncCode) + "). Ask the person who set up your rack.";
  else if (lastSyncCode < 0) site = "cannot reach the server";
  else site = "failed (HTTP " + String(lastSyncCode) + ")";
  c += row("Website", site);
  c += "</div>";
  return c;
}

String pageHtml() {
  bool first = !cfgUrl.length() || !cfgKey.length();   // not configured yet: the installer fields are needed once
  String h = pageHead();
  h += "<h1>Drying Rack</h1>" + statusCard();
  h += "<form method=post action=/save><h1 style=margin-top:22px>Wi-Fi</h1>";
  h += "<label>Wi-Fi name</label><input name=ssid list=nets value=\"" + esc(cfgSsid) + "\" required autocapitalize=off autocorrect=off>";
  h += "<datalist id=nets>" + scanOptions + "</datalist>";
  h += "<label>Wi-Fi password</label><input name=pass type=password placeholder=\"" + String(cfgPass.length() ? "leave blank to keep the saved one" : "Wi-Fi password") + "\">";
  if (first) {   // only shown on a rack that has no server or API key yet (first-time setup)
    h += "<div class=card><b>First-time setup</b><small> (installer)</small>";
    h += "<label>PythonAnywhere username</label><input id=pa placeholder=yourname>";
    h += "<button type=button class=s onclick=\"document.getElementById('u').value='https://'+document.getElementById('pa').value.trim()+'.pythonanywhere.com/api/esp/sync/'\">Use PythonAnywhere</button>";
    h += "<label>Server URL</label><input id=u name=url value=\"" + esc(cfgUrl) + "\" required autocapitalize=off autocorrect=off>";
    h += "<label>Device API key</label><input name=key required autocapitalize=off autocorrect=off placeholder=\"paste the key from the website\"></div>";
  }
  h += "<button>Save and restart</button></form>";
  if (!first && String(INSTALLER_PIN).length()) h += "<p><small><a href=/advanced style=color:#2dd4bf>Installer settings</a> (needs the installer PIN)</small></p>";
  h += "<p><small>If this page does not open by itself, go to 192.168.4.1. When the rack is on your Wi-Fi, use http://dryingrack.local or its Device IP.</small></p></main></body></html>";
  return h;
}

String messagePage(const String& text) {
  return pageHead() + "<h1>Drying Rack Setup</h1><p>" + text + "</p></main></body></html>";
}

void handleRoot() { lastWebHit = millis(); web.send(200, "text/html", pageHtml()); }

void handleSave() {
  lastWebHit = millis();
  String s = web.arg("ssid"), p = web.arg("pass"), u = web.arg("url"), k = web.arg("key");
  s.trim(); u.trim(); k.trim();
  bool first = !cfgUrl.length() || !cfgKey.length();
  if (!s.length() || (first && (!u.startsWith("http") || !k.length()))) {
    web.send(400, "text/html", messagePage(first ? "Please enter the Wi-Fi name, a server URL that starts with http:// or https://, and the API key. Go back and try again."
                                                 : "Please enter the Wi-Fi name. Go back and try again."));
    return;
  }
  String oldSsid = cfgSsid, oldPass = cfgPass;
  if (s != cfgSsid) cfgPass = p;          // new network: use the typed password (blank = open network)
  else if (p.length()) cfgPass = p;       // same network: blank keeps the saved password
  cfgSsid = s;
  if (first) { cfgUrl = u; cfgKey = k; }  // server and key can only be set here the first time; a consumer cannot change them
  saveConfig();
  bool wifiChanged = (cfgSsid != oldSsid) || (cfgPass != oldPass);
  if (!wifiChanged && WiFi.status() == WL_CONNECTED) {   // only server/key changed: no restart needed
    lastSync = 0; lastSyncAt = 0;                        // try the new server/key right away
    web.send(200, "text/html", messagePage("Saved. The server and API key are updated, no restart needed. <a href=/ style=color:#2dd4bf>Back to status</a>"));
    return;
  }
  web.send(200, "text/html", messagePage("Saved. The ESP32 is restarting and will join <b>" + esc(s) + "</b>. In about 20 seconds open <b>http://dryingrack.local</b> (or the Device IP shown in the Serial Monitor) to see its status again."));
  delay(1500);
  ESP.restart();
}

void handleAdvanced() {
  lastWebHit = millis();
  if (!String(INSTALLER_PIN).length()) { web.send(403, "text/html", messagePage("Installer settings are turned off on this rack.")); return; }
  String h = pageHead() + "<h1>Installer settings</h1><p><small>For the person who installed the rack. Wrong values stop the rack from reaching the website.</small></p>";
  h += "<form method=post action=/saveadv><label>Installer PIN</label><input name=pin type=password required>";
  h += "<label>Server URL</label><input name=url value=\"" + esc(cfgUrl) + "\" required autocapitalize=off autocorrect=off>";
  h += "<label>Device API key</label><input name=key autocapitalize=off autocorrect=off placeholder=\"leave blank to keep the saved one\">";
  h += "<button>Save</button></form><p><a href=/ style=color:#2dd4bf>Back</a></p></main></body></html>";
  web.send(200, "text/html", h);
}

void handleAdvSave() {
  lastWebHit = millis();
  if (!String(INSTALLER_PIN).length() || web.arg("pin") != String(INSTALLER_PIN)) {
    delay(1500);   // slows down PIN guessing
    web.send(403, "text/html", messagePage("Wrong installer PIN. Nothing was changed."));
    return;
  }
  String u = web.arg("url"), k = web.arg("key"); u.trim(); k.trim();
  if (!u.startsWith("http")) { web.send(400, "text/html", messagePage("The server URL must start with http:// or https://. Go back and try again.")); return; }
  cfgUrl = u;
  if (k.length()) cfgKey = k;
  saveConfig();
  lastSync = 0; lastSyncAt = 0; lastWebHit = 0;   // try the new values right away
  web.send(200, "text/html", messagePage("Saved. <a href=/ style=color:#2dd4bf>Back to status</a>"));
}

void handleNotFound() {   // makes phones open the setup page automatically
  String ip = web.client().localIP().toString();   // works from the setup network and from your home Wi-Fi
  web.sendHeader("Location", "http://" + ip + "/");
  web.send(302, "text/plain", "");
}

void startPortal(bool manual) {
  if (portalOn) return;
  Serial.println("Setup mode: looking for nearby Wi-Fi networks...");
  WiFi.mode(WIFI_AP_STA);
  int n = WiFi.scanNetworks();
  scanOptions = "";
  String seen = "|";
  for (int i = 0; i < n && i < 20; i++) {
    String name = WiFi.SSID(i);
    if (!name.length() || seen.indexOf("|" + name + "|") >= 0) continue;
    seen += name + "|";
    scanOptions += "<option value=\"" + esc(name) + "\">";
  }
  WiFi.scanDelete();
  WiFi.softAP(SETUP_AP_NAME);
  dns.start(53, "*", WiFi.softAPIP());
  portalOn = true; portalManual = manual; portalStart = millis();
  Serial.print("Setup mode ON. Connect your phone to Wi-Fi \"");
  Serial.print(SETUP_AP_NAME);
  Serial.print("\" then open http://");
  Serial.println(WiFi.softAPIP());
}

void stopPortal() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  portalOn = false;
  Serial.println("Setup mode OFF.");
}

bool isOnline();   // defined further down

void updatePortal(unsigned long now) {
  // Hold BOOT for 3 s to open setup mode
  if (digitalRead(SETUP_BUTTON_PIN) == LOW) {
    if (!btnDownSince) btnDownSince = now;
    else if (now - btnDownSince >= BUTTON_HOLD_MS && !portalOn) startPortal(true);
  } else {
    btnDownSince = 0;
  }
  // No Wi-Fi, wrong API key or no server for 30 s -> open setup mode automatically
  if (isOnline() || portalOn) offlineSince = 0;
  else if (!offlineSince) offlineSince = now;
  else if (!portalOn && now - offlineSince >= PORTAL_AFTER_OFFLINE_MS) startPortal(false);

  // The settings page runs all the time (setup network AND your home Wi-Fi)
  web.handleClient();
  if (WiFi.status() == WL_CONNECTED) {
    if (!mdnsOn && MDNS.begin(MDNS_NAME)) {
      MDNS.addService("http", "tcp", 80);
      mdnsOn = true;
      Serial.print("Settings page: http://");
      Serial.print(MDNS_NAME);
      Serial.print(".local  or  http://");
      Serial.println(WiFi.localIP());
    }
  } else if (mdnsOn) {
    MDNS.end();
    mdnsOn = false;
  }
  if (portalOn) {
    dns.processNextRequest();
    if (!portalManual && isOnline()) stopPortal();   // close only when the website answers
    else if (portalManual && now - portalStart >= PORTAL_MAX_MS) stopPortal();
  }
}

int readAveraged(int pin) {
  long sum = 0;
  for (int i = 0; i < SAMPLES; i++) {
    sum += analogRead(pin);
    delay(3);
  } 
  return sum / SAMPLES;
}

int readRain() {
  if (POWER_SENSOR_FROM_PIN) {
    digitalWrite(SENSOR_POWER_PIN, HIGH);
    delay(20);
  }
  int v = readAveraged(RAIN_PIN);
  if (POWER_SENSOR_FROM_PIN) digitalWrite(SENSOR_POWER_PIN, LOW);
  return v;
}

void startBuzzer() {
  buzzing = true;
  buzzStart = millis();
  lastBeep = 0;
  buzzerLevel = false;
}

void updateBuzzer() {
  if (!buzzing) return;
  unsigned long now = millis();
  if (now - buzzStart >= BUZZ_DURATION_MS) {
    buzzing = false;
    digitalWrite(BUZZER_PIN, LOW);
    return;
  }
  if (now - lastBeep >= BEEP_STEP_MS) {
    lastBeep = now;
    buzzerLevel = !buzzerLevel;
    digitalWrite(BUZZER_PIN, buzzerLevel ? HIGH : LOW);
  }
}

// Sweeps to targetAngle in one go: starts gently, speeds up, then slows to a stop.
// Nothing else runs during the sweep (about 3 s), so it cannot be interrupted.
void updateServo() {
  if (currentAngle == targetAngle) return;
  int from = currentAngle;
  int diff = targetAngle - from;
  unsigned long duration = abs(diff) * MOVE_STEP_MS * 3 / 2;
  unsigned long start = millis();
  while (millis() - start < duration) {
    float t = (millis() - start) / (float)duration;                 // 0 .. 1
    float angle = from + diff * (1.0f - cosf(PI * t)) / 2.0f;       // ease in and out
    cover.writeMicroseconds(500 + (int)(angle * 1900.0f / 180.0f)); // same 500-2400 us range as attach()
    updateBuzzer();
    delay(20);                                                      // one servo pulse period
  }
  cover.write(targetAngle);
  currentAngle = targetAngle;
}

void moveCover(CoverState target, bool withBuzzer, const char* reason) {
  state = target;
  moveReason = reason;
  targetAngle = (target == COVER_CLOSED) ? CLOSED_ANGLE : OPEN_ANGLE;
  Serial.println(target == COVER_CLOSED ? ">> CLOSING cover" : ">> OPENING cover");
  if (withBuzzer) startBuzzer();
}

String buildStatusJson() {
  String j = "{";
  j += "\"rain\":" + String(rainRaw) + ",\"light\":" + String(lightRaw) + ",";
  j += "\"cover\":\"" + String(state == COVER_CLOSED ? "closed" : "open") + "\",";
  long left = manual ? (long)(manualUntil - millis()) / 1000 : 0;
  if (left < 0) left = 0;
  j += "\"reason\":\"" + moveReason + "\",";
  j += "\"manual\":" + String(manual ? "true" : "false") + ",\"manualLeft\":" + String(left) + ",";
  j += "\"buzzing\":" + String(buzzing ? "true" : "false") + ",";
  j += "\"rainTh\":" + String(RAIN_THRESHOLD) + ",\"wetHigh\":" + String(WET_IS_HIGH ? "true" : "false") + ",\"darkTh\":" + String(LIGHT_DARK_BELOW) + ",";
  j += "\"battery\":" + String(batteryPct) + ",\"batteryMv\":" + String(batteryMv) + ",";
  j += "\"openA\":" + String(OPEN_ANGLE) + ",\"closedA\":" + String(CLOSED_ANGLE) + "}";
  return j;
}

// A command that came back from the website
void applyCommand(const String& resp) {
  if (resp.indexOf("\"auto\"") >= 0) {
    manual = false;
    Serial.println(">> Website: back to AUTO mode");
  } else if (resp.indexOf("\"closed\"") >= 0 || resp.indexOf("\"open\"") >= 0) {
    CoverState t = (resp.indexOf("\"closed\"") >= 0) ? COVER_CLOSED : COVER_OPEN;
    manual = true;
    manualUntil = millis() + MANUAL_HOLD_MS;
    Serial.println(">> Website: manual command");
    if (t != state) moveCover(t, true, "manual");
  }
}

// Send readings, receive command. Works with https:// (PythonAnywhere) or http:// (local test).
void syncWithServer() {
  if (WiFi.status() != WL_CONNECTED || !cfgUrl.length()) return;
  String url = cfgUrl;
  Serial.println(url);
  WiFiClientSecure secureClient;
  WiFiClient plainClient;
  HTTPClient http;
  bool ok;  
  if (url.startsWith("https")) {
    secureClient.setInsecure();   // skips certificate check; fine for a hobby project
    ok = http.begin(secureClient, url);
  } else {
    ok = http.begin(plainClient, url);
  }
  if (!ok) { lastSyncCode = -1; lastSyncAt = millis(); return; }
  http.setConnectTimeout(3000);   // give up sooner when the server is not there
  http.setTimeout(3000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-API-Key", cfgKey);
  int code = http.POST(buildStatusJson());
  lastSyncCode = code;
  lastSyncAt = millis();
  if (code == 200) {
    syncedOnce = true;
    lastSyncOkAt = millis();
    applyCommand(http.getString());
  } else {
    Serial.printf("Sync failed (HTTP %d: %s)\n", code, http.errorToString(code).c_str());
  }
  http.end();
}

void connectWifi() {
  WiFi.mode(WIFI_STA);
  if (!cfgSsid.length()) {
    Serial.println("No Wi-Fi saved yet.");
    return;
  }
  WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  Serial.print("Connecting to Wi-Fi");
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("\nConnected. Device IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("\nWi-Fi failed. The cover still works automatically (website offline).");
  }
}

// =====================================================================
//  ADD-ONS: online/offline LEDs, bare 16-pin LCD, battery
// =====================================================================

// Online = Wi-Fi is up AND the website answered recently (same idea as the website's own check).
bool isOnline() {
  return WiFi.status() == WL_CONNECTED && syncedOnce && (millis() - lastSyncOkAt) < ONLINE_TIMEOUT_MS;
}

// ---------- Battery ----------
// Li-ion 1S: 4.20 V full, 3.00 V empty. Simple table with straight lines between the points.
int batteryPercentFromMv(int mv) {
  static const int V[] = {3000, 3300, 3600, 3700, 3800, 3900, 4000, 4100, 4200};
  static const int P[] = {   0,    5,   20,   40,   60,   75,   88,   95,  100};
  if (mv <= V[0]) return 0;
  if (mv >= V[8]) return 100;
  for (int i = 1; i < 9; i++) {
    if (mv <= V[i]) return P[i - 1] + (long)(mv - V[i - 1]) * (P[i] - P[i - 1]) / (V[i] - V[i - 1]);
  }
  return 100;
}

void updateBattery(unsigned long now) {
  if (!BATTERY_SENSE_ENABLED) { batteryPct = -1; batteryMv = 0; return; }   // power bank: report "no battery", never read the unconnected pin
  if (lastBatt && now - lastBatt < 2000) return;
  lastBatt = now;
  long sum = 0;
  for (int i = 0; i < 16; i++) sum += analogReadMilliVolts(BATTERY_PIN);
  int pinMv = sum / 16;
  if (pinMv < BATTERY_NONE_BELOW_MV) {            // nothing wired: the 100k to GND holds the pin near 0 V
    batteryPct = -1;
    batteryMv = 0;
    return;
  }
  int mv = (int)(pinMv * BATTERY_DIVIDER);
  batteryMv = batteryMv > 0 ? (batteryMv * 7 + mv * 3) / 10 : mv;   // light smoothing
  batteryPct = batteryPercentFromMv(batteryMv);
}

// ---------- LEDs ----------
// green = online, red = offline, red blinking = setup mode (DryingRack-Setup network is open)
void updateLeds(unsigned long now) {
  bool on = isOnline();
  bool red = on ? false : (portalOn ? ((now / 500) % 2 == 0) : true);
  digitalWrite(LED_ONLINE_PIN, on ? HIGH : LOW);
  digitalWrite(LED_OFFLINE_PIN, red ? HIGH : LOW);
}

// ---------- 16x2 LCD, bare module, 4-bit mode (no I2C backpack, no library needed) ----------
// RW is wired to GND (write only), so the code simply waits long enough after every write.
void lcdPulse() {
  digitalWrite(LCD_E_PIN, LOW);  delayMicroseconds(2);
  digitalWrite(LCD_E_PIN, HIGH); delayMicroseconds(2);
  digitalWrite(LCD_E_PIN, LOW);  delayMicroseconds(60);
}

void lcdNibble(uint8_t n) {
  digitalWrite(LCD_D4_PIN, (n >> 0) & 1);
  digitalWrite(LCD_D5_PIN, (n >> 1) & 1);
  digitalWrite(LCD_D6_PIN, (n >> 2) & 1);
  digitalWrite(LCD_D7_PIN, (n >> 3) & 1);
  lcdPulse();
}

void lcdSendByte(uint8_t b, bool isData) {
  digitalWrite(LCD_RS_PIN, isData ? HIGH : LOW);
  lcdNibble(b >> 4);
  lcdNibble(b & 0x0F);
}

void lcdCommand(uint8_t c) {
  lcdSendByte(c, false);
  delay(2);
}

void lcdInit() {
  pinMode(LCD_RS_PIN, OUTPUT); pinMode(LCD_E_PIN, OUTPUT);
  pinMode(LCD_D4_PIN, OUTPUT); pinMode(LCD_D5_PIN, OUTPUT);
  pinMode(LCD_D6_PIN, OUTPUT); pinMode(LCD_D7_PIN, OUTPUT);
  digitalWrite(LCD_RS_PIN, LOW);
  digitalWrite(LCD_E_PIN, LOW);
  delay(50);                      // wait for the LCD to power up
  lcdNibble(0x3); delay(5);
  lcdNibble(0x3); delay(5);
  lcdNibble(0x3); delay(1);
  lcdNibble(0x2); delay(1);       // switch to 4-bit mode
  lcdCommand(0x28);               // 2 lines, 5x8 font
  lcdCommand(0x0C);               // display on, no cursor
  lcdCommand(0x01); delay(3);     // clear
  lcdCommand(0x06);               // cursor moves right
  lcdReady = true;
}

// Writes one full 16-character line (pads with spaces so old text is erased)
void lcdLine(uint8_t row, const char* text) {
  if (!lcdReady) return;
  lcdSendByte(0x80 | (row ? 0x40 : 0x00), false);
  delayMicroseconds(60);
  bool end = false;
  for (int i = 0; i < 16; i++) {
    char c = ' ';
    if (!end && text[i]) c = text[i]; else end = true;
    lcdSendByte((uint8_t)c, true);
  }
}

// Screens change every 3 s. Each screen is two lines of up to 16 characters.
void updateLcd() {
  if (!lcdReady) return;
  char l1[24], l2[24];
  int mode = portalOn ? 2 : (isOnline() ? 1 : 0);      // 0 = offline, 1 = online, 2 = setup
  static int lastMode = -1;
  static unsigned long modeStart = 0;
  if (mode != lastMode) { lastMode = mode; modeStart = millis(); }   // new mode: start at its first screen
  unsigned long step = (millis() - modeStart) / 3000;

  if (mode == 2) {
    if (step % 3 == 0) {                               // first screen says what is wrong
      const char* why;
      if (isOnline()) why = "     Setup";
      else if (WiFi.status() != WL_CONNECTED) why = " No Connection";
      else if (lastSyncCode == 401 || lastSyncCode == 403) why = " Wrong API Key";
      else why = "   No Server";
      strcpy(l1, "  Drying Rack"); strcpy(l2, why);
    }
    else if (step % 3 == 1) { strcpy(l1, "Connect to");     strcpy(l2, "DryingRack-Setup"); }
    else                    { strcpy(l1, "Then open");      strcpy(l2, "192.168.4.1"); }
  } else if (mode == 1) {
    if (step % 2 == 0) { strcpy(l1, "  Drying Rack"); strcpy(l2, "     Online"); }
    else {
      snprintf(l1, sizeof l1, "L:%-4d  R:%-4d", lightRaw, rainRaw);
      snprintf(l2, sizeof l2, "Cover: %s", (state == COVER_CLOSED) ? "CLOSED" : "OPEN");
    }
  } else {
    if (step % 2 == 0) { strcpy(l1, "  Drying Rack");    strcpy(l2, "    Offline"); }
    else               { strcpy(l1, "Pls Connect the"); strcpy(l2, "Drying Rack"); }
  }

  static char old1[24] = "", old2[24] = "";                  // only talk to the LCD when the text changes
  // Electrical noise can scramble the LCD: restart it every 10 s and write the text again
  static unsigned long lastReset = 0;
  if (currentAngle == targetAngle && millis() - lastReset >= 10000) {   // not while the servo moves
    lastReset = millis();
    lcdInit();
    old1[0] = 0; old2[0] = 0;
  }
  if (strcmp(l1, old1)) { lcdLine(0, l1); strcpy(old1, l1); }
  if (strcmp(l2, old2)) { lcdLine(1, l2); strcpy(old2, l2); }
}

// ---------- 4-digit 7-segment (TM1637, 2-wire) ----------
const uint8_t SEG_DIGIT[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
const uint8_t SEG_r = 0x50, SEG_L = 0x38, SEG_b = 0x7C, SEG_A = 0x77, SEG_dash = 0x40;

void tmDelay() { delayMicroseconds(6); }

void tmStart() {
  digitalWrite(SEG_CLK_PIN, HIGH); digitalWrite(SEG_DIO_PIN, HIGH); tmDelay();
  digitalWrite(SEG_DIO_PIN, LOW);  tmDelay();
  digitalWrite(SEG_CLK_PIN, LOW);  tmDelay();
}

void tmStop() {
  digitalWrite(SEG_CLK_PIN, LOW);  digitalWrite(SEG_DIO_PIN, LOW); tmDelay();
  digitalWrite(SEG_CLK_PIN, HIGH); tmDelay();
  digitalWrite(SEG_DIO_PIN, HIGH); tmDelay();
}

void tmWrite(uint8_t b) {
  for (int i = 0; i < 8; i++) {
    digitalWrite(SEG_CLK_PIN, LOW);
    digitalWrite(SEG_DIO_PIN, (b & 1) ? HIGH : LOW);
    tmDelay();
    digitalWrite(SEG_CLK_PIN, HIGH); tmDelay();
    b >>= 1;
  }
  digitalWrite(SEG_CLK_PIN, LOW);
  pinMode(SEG_DIO_PIN, INPUT_PULLUP);        // let the chip pull DIO low for its ACK
  tmDelay();
  digitalWrite(SEG_CLK_PIN, HIGH); tmDelay();
  digitalWrite(SEG_CLK_PIN, LOW);
  pinMode(SEG_DIO_PIN, OUTPUT);
  digitalWrite(SEG_DIO_PIN, LOW);
}

void tmShow(const uint8_t seg[4]) {
  tmStart(); tmWrite(0x40); tmStop();                          // auto-increment address
  tmStart(); tmWrite(0xC0);                                    // start at digit 1
  for (int i = 0; i < 4; i++) tmWrite(seg[i]);
  tmStop();
  tmStart(); tmWrite(0x88 | (SEG_BRIGHTNESS & 7)); tmStop();   // display on + brightness
}

// letter in digit 1, number (0..999) right-aligned in digits 2..4
void tmLetterNumber(uint8_t letter, int value) {
  if (value < 0) value = 0;
  if (value > 999) value = 999;
  uint8_t seg[4] = { letter, 0, 0, 0 };
  seg[3] = SEG_DIGIT[value % 10];
  if (value >= 10)  seg[2] = SEG_DIGIT[(value / 10) % 10];
  if (value >= 100) seg[1] = SEG_DIGIT[value / 100];
  tmShow(seg);
}

void updateSegment(unsigned long now) {
  static int lastKey = -1;
  if (portalOn) {                                              // "SEtP" while the setup network is open
    if (lastKey != 1000) { const uint8_t s[4] = {0x6D, 0x79, 0x78, 0x73}; tmShow(s); lastKey = 1000; }
    return;
  }
  int pages = (batteryPct >= 0) ? 4 : 3;
  int page = (now / SEG_PAGE_MS) % pages;
  int rainPct  = WET_IS_HIGH ? (rainRaw * 100L / 4095) : ((4095 - rainRaw) * 100L / 4095);
  int lightPct = lightRaw * 100L / 4095;
  int value = 0; uint8_t letter = SEG_r;
  if (page == 0)      { letter = SEG_r; value = rainPct; }
  else if (page == 1) { letter = SEG_L; value = lightPct; }
  else if (page == 2 && batteryPct >= 0) { letter = SEG_b; value = batteryPct; }
  else                { letter = SEG_A; value = currentAngle; }
  int key = page * 1000 + value;
  if (key == lastKey) return;                                  // nothing changed, skip the write
  lastKey = key;
  tmLetterNumber(letter, value);
}

void setupIndicators() {
  pinMode(LED_ONLINE_PIN, OUTPUT);
  pinMode(LED_OFFLINE_PIN, OUTPUT);
  digitalWrite(LED_ONLINE_PIN, HIGH);          // quick lamp test: both on
  digitalWrite(LED_OFFLINE_PIN, HIGH);
  pinMode(BATTERY_PIN, INPUT);
  analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
  lcdInit();
  lcdLine(0, "  Drying Rack");
  lcdLine(1, "  Starting...");
  delay(2000);
  digitalWrite(LED_ONLINE_PIN, LOW);           // red stays on until the website answers
}

// Call from loop(): all of it is quick and non-blocking.
void updateIndicators(unsigned long now) {
  updateLeds(now);
  updateBattery(now);
  if (now - lastDisp >= LCD_REFRESH_MS) {
    lastDisp = now;
    updateLcd();
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  analogReadResolution(12);
  pinMode(SENSOR_POWER_PIN, OUTPUT);
  digitalWrite(SENSOR_POWER_PIN, LOW);
  pinMode(LIGHT_POWER_PIN, OUTPUT);
  digitalWrite(LIGHT_POWER_PIN, HIGH);  // 3.3V supply for the LDR
  analogSetPinAttenuation(RAIN_PIN, ADC_11db);
  analogSetPinAttenuation(LIGHT_PIN, ADC_11db);

  cover.setPeriodHertz(50);
  cover.attach(SERVO_PIN, 500, 2400);
  cover.write(OPEN_ANGLE);   // start open, no buzzer
  pinMode(SETUP_BUTTON_PIN, INPUT_PULLUP);
  setupIndicators();   // NEW: LEDs, LCD, 7-segment, battery (they show "Starting..." while Wi-Fi connects)
  loadConfig();
  web.on("/", HTTP_GET, handleRoot);
  web.on("/save", HTTP_POST, handleSave);
  web.on("/advanced", HTTP_GET, handleAdvanced);
  web.on("/saveadv", HTTP_POST, handleAdvSave);
  web.onNotFound(handleNotFound);
  connectWifi();   // starts the Wi-Fi/TCP stack, so the web server must be started AFTER this
  web.begin();     // settings page stays available on your home Wi-Fi too
  if (WiFi.status() != WL_CONNECTED) startPortal(false);   // can't join Wi-Fi: open setup mode
  Serial.println("Drying rack ready.");
}

// Type a command in the Serial Monitor (115200 baud, "New Line") and press Enter:
//   setup  -> opens the DryingRack-Setup network, no matter what (same as holding BOOT)
//   reset  -> erases the saved Wi-Fi / server / API key, so the values in secrets.h are used again
void handleSerialCommands() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      line.trim();
      line.toLowerCase();
      if (line == "setup") {
        if (portalOn) Serial.println("Setup mode is already ON.");
        else startPortal(true);
      } else if (line == "reset") {
        prefs.begin("rack", false);
        prefs.clear();
        prefs.end();
        Serial.println("Saved settings erased. Restarting with the values from secrets.h ...");
        delay(500);
        ESP.restart();
      } else if (line.length()) {
        Serial.println("Commands: setup (open DryingRack-Setup)  |  reset (erase saved settings)");
      }
      line = "";
    } else if (line.length() < 32) {
      line += ch;
    }
  }
}

void loop() {
  unsigned long now = millis();
  updateBuzzer();
  updateServo();
  updatePortal(now);
  handleSerialCommands();
  updateIndicators(now);   // NEW: LEDs, LCD, 7-segment, battery
  if (cfgSsid.length() && WiFi.status() != WL_CONNECTED && now - lastWifiTry > 30000) {
    lastWifiTry = now;
    WiFi.reconnect();
  }

  // Sync with the website, but not while the servo is mid-move (HTTPS takes ~1 s)
  // After a failure wait 30 s, and pause for 20 s while someone uses the settings page
  unsigned long syncGap = (lastSyncAt && lastSyncCode != 200) ? 30000 : SYNC_EVERY_MS;
  bool pageBusy = lastSyncCode != 200 && lastWebHit && millis() - lastWebHit < 20000;
  if (!pageBusy && currentAngle == targetAngle && now - lastSync >= syncGap) {
    lastSync = now;
    syncWithServer();
  }

  if (currentAngle != targetAngle) return;   // reading sensors takes ~80 ms and would make the servo stutter
  if (now - lastRead < READ_EVERY_MS) return;
  lastRead = now;

  rainRaw  = readRain();
  lightRaw = readAveraged(LIGHT_PIN);
  bool raining = WET_IS_HIGH ? (rainRaw > RAIN_THRESHOLD) : (rainRaw < RAIN_THRESHOLD);
  // Light with hysteresis: dark below 800, bright again only above 1000
  if (darkLatched) darkLatched = lightRaw < LIGHT_BRIGHT_ABOVE;
  else             darkLatched = lightRaw < LIGHT_DARK_BELOW;
  bool dark = darkLatched;

  CoverState target = (raining || (CLOSE_WHEN_DARK && dark)) ? COVER_CLOSED : COVER_OPEN;
  const char* why = raining ? "rain" : ((CLOSE_WHEN_DARK && dark) ? "dark" : "clear");

  if (target != wanted) {
    wanted = target;
    wantedSince = now;
  }
  wantedReason = why;   // keeps the reason from the moment the cover actually moves
  if (manual && (long)(manualUntil - now) <= 0) manual = false;  // manual hold ended
  if (!manual && wanted != state && now - wantedSince >= CONFIRM_MS) {
    moveCover(wanted, true, wantedReason.c_str());
  }

  Serial.printf("Rain:%4d %s | Light:%4d %s | Cover:%s (%d deg)%s\n",
                rainRaw, raining ? "WET" : "dry",
                lightRaw, dark ? "DARK" : "bright",
                state == COVER_CLOSED ? "CLOSED" : "OPEN", currentAngle,
                buzzing ? " | BUZZING" : "");
}
