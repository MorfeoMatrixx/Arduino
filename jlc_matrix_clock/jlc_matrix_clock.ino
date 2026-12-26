/*  JLC Matrix Clock - D1 mini (ESP8266) edition
 *  5x MAX7219 8x8 modules (40x8), DS1307 RTC as offline backup, LDR auto-brightness.
 *
 *  Clock 10 s -> scroll "Dom 20-Dic   24C 60%   <pushed messages>" -> clock ...
 *  Time: NTP (Buenos Aires, no DST), RTC used at boot / when there is no WiFi.
 *  Weather: Open-Meteo (no API key), temperature + humidity every 30 min.
 *  Web page (http://clockmatrix.local): push text for N seconds (empty = until cleared),
 *  brightness, scroll speed, WiFi credentials. A push button on D6 clears all messages.
 *  Over-the-air updates (ArduinoOTA, password OTA_PASS) with a progress bar on the matrix.
 *
 *  Based on the original Arduino/Bluetooth version by Michalis Vasilakis, mod by JL.COLLADO.
 *  Wiring: see D1-Mini-MatrixClock.md in MCU_DEV.   Mockup of the behaviour: sim/matrix_sim.py
 */
// --- Feature flags ----------------------------------------------------------------------------
// 1 = the part is wired and used; 0 = build without it (its pins are never touched). Defaults are set
// for the first bring-up with only the display wired. Flip them here, or per build with
//   --build-property "compiler.cpp.extra_flags=-DENABLE_LDR=1 -DENABLE_RTC=1"
#ifndef ENABLE_LDR
#define ENABLE_LDR 0            // LDR divider on A0.  0: brightness is manual only, no A0 reads
#endif
#ifndef ENABLE_RTC
#define ENABLE_RTC 0            // DS1307 on D2/D1 (behind a level shifter).  0: no I2C, time from NTP only
#endif

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266mDNS.h>
#include <ArduinoOTA.h>
#include <WiFiClientSecureBearSSL.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <coredecls.h>          // settimeofday_cb
#include <TZ.h>
#include <time.h>
#include <sys/time.h>
#include <SPI.h>
#if ENABLE_RTC
#include <Wire.h>
#endif
#include <Adafruit_GFX.h>
#include <Max72xxPanel.h>
#include "fx.h"                // framebuffer, text, Christmas effects (also built on a PC by sim/fx_check.py)
#include "wx.h"                // weather parsing (also tested on a PC by sim/wxtest.cpp)
#include "msgq.h"              // message queue, ids, urgent alerts (tested on a PC by sim/msgqtest.cpp)
#include "swctl.h"            // the D6 switch: flick = clear, held closed = forced dark (tested on a PC by sim/swctltest.cpp)
#include "dispctl.h"           // brightness / on-off commands and the wake rule (tested on a PC by sim/dispctltest.cpp)
#if ENABLE_RTC
#include <RTClib.h>
#endif
#include "secrets.h"            // WIFI_SSID, WIFI_PASS, WEB_TOKEN
#include "index_html.h"         // generated from web/index.html by web/make_header.py

#ifndef OTA_PASS
#error "secrets.h must define OTA_PASS (see secrets.example.h): OTA without a password is not allowed"
#endif
static_assert(sizeof(OTA_PASS) > 8, "OTA_PASS must be at least 8 characters");

static const char FW_VERSION[] = __DATE__ " " __TIME__;   // shown on the web page: proves which build is running

// --- Hardware ---------------------------------------------------------------------------------
const uint8_t PIN_CS  = D8;     // MAX7219 CS (CLK = D5, DIN = D7 are the hardware SPI pins)
const uint8_t PIN_BTN = D6;     // SPST switch / push button to GND: flick = clear all messages, held closed = display forced dark
const uint8_t PIN_LDR = A0;     // D1 mini A0 reads 0..3.3 V as 0..1023
const uint8_t PIN_SDA = D2, PIN_SCL = D1;   // DS1307 (behind a level shifter)
const int HDISP = 5, VDISP = 1;
const int DEFAULT_BRIGHTNESS = 3;   // fixed level when the build has no LDR
const int W = 40;
const int CHAR_W = 6;           // 5 px glyph + 1 px spacer

// --- Settings ---------------------------------------------------------------------------------
const char *HOSTNAME   = "clockmatrix";
const char *AP_SSID    = "MatrixClock-Setup";                 // fallback access point
const char *AP_PASS    = "matrixclock";
// Weather: a real station observation first (METAR from Aeroparque Jorge Newbery, inside Buenos Aires city), because
// forecast models disagree by up to 4 C here (25-29 C at the same moment). Open-Meteo (ICON model) is the fallback.
// hours=3: the service's default window is 1 h and the hourly report arrives a few minutes late, so without it the
// list is empty for ~10 min every hour (the clock then fell back to Open-Meteo). Newest report first.
const char *WEATHER_METAR_URL = "https://aviationweather.gov/api/data/metar?ids=SABE&format=json&hours=3";
const char *WEATHER_OM_URL    = "https://api.open-meteo.com/v1/forecast?latitude=-34.61&longitude=-58.38"
                                "&current=temperature_2m,relative_humidity_2m&models=icon_seamless";
const long METAR_MAX_AGE_S = 3L * 3600;                       // an older report is ignored (falls back)
const uint32_t CLOCK_MS        = 10000;
const uint32_t WEATHER_OK_MS   = 30UL * 60 * 1000;
const uint32_t WEATHER_RETRY_MS = 2UL * 60 * 1000;
const uint32_t WEATHER_STALE_MS = 2UL * 60 * 60 * 1000;
const uint32_t AP_AFTER_MS     = 60000;                       // WiFi down this long -> open the AP
const uint32_t AP_RETRY_MS     = 5UL * 60 * 1000;             // while the AP is up, retry the real WiFi this often
const uint32_t STA_TRY_MS      = 20000;                       // ... for this long (AP is flaky during a retry)
const int SPEED_MIN = 7, SPEED_MAX = 50, SPEED_DEFAULT = 20;  // scroll columns/s (20 = 50 ms/step)

const char *DAYS[7]    = {"Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"};
const char *MONTHS[12] = {"Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Set", "Oct", "Nov", "Dic"};

// --- State ------------------------------------------------------------------------------------
Max72xxPanel matrix = Max72xxPanel(PIN_CS, HDISP, VDISP);
#if ENABLE_RTC
RTC_DS1307 rtc;
#endif
ESP8266WebServer server(80);
bool rtcOk = false;

struct Config {
  String ssid, pass;
  int speed = SPEED_DEFAULT;
  int brightness = -1;          // -1 = auto (LDR), else 0..15
  bool displayOff = false;      // panel in MAX7219 shutdown (alerts and the button still wake it)
  int themeMode = 0;            // Christmas theme: 0 auto (8 Dec - 6 Jan), 1 always, 2 off
  bool garland = true;          // string of lights on the bottom row
  bool scenes = true;           // full-screen scene between the clock and the scroll
} cfg;
bool cfgDirty = false;
uint32_t cfgDirtyMs = 0;

MsgQueue mq;                                                  // pushed messages (msgq.h)
AlertQ alertQ;                                                // pending urgent alerts
bool alertScroll = false;                                     // the scroll on screen was started by an alert

enum State { ST_CLOCK, ST_SCROLL, ST_SCENE } state = ST_CLOCK;
int sceneId = 0, sceneIdx = 0, pendingScene = -1;             // current scene, rotation counter, "play now" request
bool sceneToScroll = true;                                    // after the scene: scroll (rotation) or clock (preview)
bool xmasActive = false;                                      // theme on right now (see themeRefresh)
uint32_t themeCheckMs = 0;
bool greetPending = false;                                    // 00:00 on 25 Dec / 1 Jan: scroll the greeting 3 times
int scrollRepeat = 1;                                         // scrolls left of the current text, this one included
bool greetNewYear = false;                                    // the pending greeting is the new-year one ("Feliz 2027 !!!")
bool rehearsal = false;                                       // test: run the new-year countdown + greeting now
uint32_t rehearsalStart = 0;
bool countdownShown = false;                                  // the 10..1 countdown is on the matrix right now
uint32_t stateStart = 0, lastStep = 0, flashUntil = 0;
int scrollPos = 0;
String scrollText;

bool ntpSynced = false, rtcWritePending = false;
bool apActive = false, wasUp = false;
bool announcePending = false;                                  // show the IP on the matrix at the next display tick
SwCtl sw;                                                     // the D6 switch (swctl.h)
bool announceWake = false;                                    // ... and that announcement was asked for by the button
bool announceScroll = false;                                  // the scroll on screen is the button's IP announcement
bool panelOn = true;                                          // the MAX7219s are powered (not in shutdown)
uint32_t downSince = 0;
bool staTrying = false;                                       // AP mode: a station connection attempt is running
uint32_t staTryStart = 0, nextStaTry = 0;

bool haveWeather = false;
float wTemp = 0, wHum = 0;
char wSrc[16] = "";                                           // where the current values came from
uint32_t weatherOkMs = 0, nextWeatherMs = 0;

float ldrAvg = 512;
int curLevel = -1;

// --- Helpers ----------------------------------------------------------------------------------
bool timeValid() { return time(nullptr) > 1700000000; }
bool wifiUp()    { return WiFi.status() == WL_CONNECTED; }
bool weatherFresh() { return haveWeather && wifiUp() && (millis() - weatherOkMs) < WEATHER_STALE_MS; }

const char *timeSource() {
  if (ntpSynced) return wifiUp() ? "NTP" : "NTP (sin WiFi)";
  return timeValid() ? "RTC" : "sin hora";
}

// The 5x7 GFX font is ASCII only: fold UTF-8 accents (n~, a', ...) to plain letters.
String asciiFold(const String &in) {
  static const char L1[] PROGMEM = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";  // U+00C0..U+00FF
  String out;
  out.reserve(in.length());
  for (size_t i = 0; i < in.length();) {
    uint8_t c = in[i];
    uint32_t cp;
    int n;
    if (c < 0x80)              { cp = c;        n = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
    else { i++; out += '?'; continue; }
    for (int k = 1; k < n && i + k < in.length(); k++) cp = (cp << 6) | (in[i + k] & 0x3F);
    i += n;
    if (cp >= 32 && cp < 127)       out += (char)cp;
    else if (cp < 32)               out += ' ';
    else if (cp == 0xA1)            out += '!';
    else if (cp == 0xBF)            out += '?';
    else if (cp >= 0xC0 && cp <= 0xFF) out += (char)pgm_read_byte(L1 + cp - 0xC0);
    else                            out += '?';
  }
  return out;
}

// --- Config (LittleFS) ------------------------------------------------------------------------
void loadConfig() {
  cfg.ssid = WIFI_SSID;
  cfg.pass = WIFI_PASS;
  File f = LittleFS.open("/config.json", "r");
  if (!f) return;
  JsonDocument d;
  DeserializationError err = deserializeJson(d, f);
  f.close();
  if (err) return;
  const char *s = d["ssid"] | "";
  if (strlen(s)) { cfg.ssid = s; cfg.pass = (const char *)(d["pass"] | ""); }
  cfg.speed = constrain((int)(d["speed"] | SPEED_DEFAULT), SPEED_MIN, SPEED_MAX);
  cfg.brightness = d["brightness"] | -1;
  cfg.displayOff = d["off"] | false;
  cfg.themeMode = constrain((int)(d["theme"] | 0), 0, 2);
  cfg.garland = d["garland"] | true;
  cfg.scenes = d["scenes"] | true;
}

void saveConfig() {
  File f = LittleFS.open("/config.json", "w");
  if (!f) return;
  JsonDocument d;
  d["ssid"] = cfg.ssid;
  d["pass"] = cfg.pass;
  d["speed"] = cfg.speed;
  d["brightness"] = cfg.brightness;
  d["off"] = cfg.displayOff;
  d["theme"] = cfg.themeMode;
  d["garland"] = cfg.garland;
  d["scenes"] = cfg.scenes;
  serializeJson(d, f);
  f.close();
  cfgDirty = false;
}

void markDirty() { cfgDirty = true; cfgDirtyMs = millis(); }   // saved 5 s later: spares the flash

// --- Messages ---------------------------------------------------------------------------------
// The queue lives in msgq.h. "Clear all" also drops pending alerts.
void clearAll() { mq.clear(); alertQ.clear(); }

// --- Display ----------------------------------------------------------------------------------
// Everything is drawn into fxBuf (fx.h) and sent to the panel by present(): the effects have to read
// pixels back (lights must not cover descenders), which Max72xxPanel does not allow.
static uint8_t lastBuf[FX_W];
static bool lastValid = false;

void presentForce() {
  for (int x = 0; x < FX_W; x++)
    for (int y = 0; y < 8; y++) matrix.drawPixel(x, y, (fxBuf[x] >> y) & 1);
  matrix.write();
  memcpy(lastBuf, fxBuf, FX_W);
  lastValid = true;
}

void present() {                                              // only touches the panel when the picture changed
  if (lastValid && !memcmp(fxBuf, lastBuf, FX_W)) return;
  presentForce();
}

void themeRefresh() {                                         // once a second: is the Christmas theme on?
  uint32_t now = millis();
  if (themeCheckMs && now - themeCheckMs < 1000) return;
  themeCheckMs = now ? now : 1;
  bool a = false;
  if (cfg.themeMode == 1) {
    a = true;
  } else if (cfg.themeMode == 0 && timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    a = fxThemeAuto(tm.tm_mon + 1, tm.tm_mday);
  }
  xmasActive = a;
}

void decorate() { if (xmasActive && cfg.garland) fxGarland(millis()); }

String buildScrollText() {
  mq.prune(millis());
  String s;
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    char b[16];
    snprintf(b, sizeof b, "%s %02d-%s", DAYS[tm.tm_wday], tm.tm_mday, MONTHS[tm.tm_mon]);
    s = b;
    if (xmasActive) {
      char hb[48];
      fxHolidayText(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, hb, sizeof hb);
      s += "   ";
      s += hb;
    }
  }
  if (weatherFresh()) {
    s += "   ";
    s += String((int)lroundf(wTemp)) + "C " + String((int)lroundf(wHum)) + "%";
  }
  for (int i = 0; i < mq.n; i++) { s += "   "; s += mq.m[i].text; }
  if (apActive) s += String("   AP ") + AP_SSID + " 192.168.4.1";
  s.trim();
  return s.length() ? s : String("---");
}

void drawClock() {
  char buf[6];
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    bool on = ((millis() - stateStart) / 500) % 4 <= 1;       // colon: 1 s on, 1 s off
    snprintf(buf, sizeof buf, "%02d%c%02d", tm.tm_hour, on ? ':' : ' ', tm.tm_min);
  } else {
    strcpy(buf, "--:--");
  }
  fxClear();
  fxText((W - 5 * CHAR_W) / 2, buf);
  decorate();
  present();
}

void drawScroll(int i) {                                      // text enters from the right edge, one column per step
  fxClear();
  int n = (int)scrollText.length();
  for (int x = 0; x < W; x++) {
    int k = i - (W - 1) + x;
    if (k < 0) continue;
    int ch = k / CHAR_W;
    if (ch >= n) break;
    fxBuf[x] = fxGlyphCol(scrollText[ch], k % CHAR_W);
  }
  decorate();
  present();
}

void flashText(const char *txt, uint32_t ms) {                // centred message that pauses the normal display
  fxClear();
  fxText((W - (int)strlen(txt) * CHAR_W + 1) / 2, txt);
  presentForce();
  flashUntil = millis() + ms;
}

String ipAnnouncement() {                                       // what the matrix says when asked "where are you?"
  String s;
  if (wifiUp())       s = "IP " + WiFi.localIP().toString();
  else if (apActive)  s = String("AP ") + AP_SSID + " 192.168.4.1";
  else                s = "sin WiFi";
  Serial.println(s);
  return s;
}

void startScroll(uint32_t now) {                              // scrollText must be set
  scrollRepeat = 1;
  alertScroll = false;
  announceScroll = false;
  scrollPos = 0;
  lastStep = now;
  state = ST_SCROLL;
  stateStart = now;
  drawScroll(0);
}

bool startNextAlert(uint32_t now) {                           // scroll the oldest pending urgent alert `repeat` times
  char txt[MQ_TEXT + 1];
  int rep;
  if (!alertQ.pop(txt, rep)) return false;
  scrollText = txt;
  startScroll(now);
  scrollRepeat = rep;
  alertScroll = true;
  return true;
}

void beginScene(int id, bool toScroll, uint32_t now) {
  int year = 2027;
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    year = tm.tm_year + 1900 + (tm.tm_mon == 11 ? 1 : 0);     // fireworks end on the coming new year
  }
  sceneId = id;
  sceneToScroll = toScroll;
  fxSceneBegin(id, ESP.getCycleCount(), year);
  state = ST_SCENE;
  stateStart = now;
}

int nextScene() {                                             // rotation tree, sleigh, gift, stars; fireworks only 1-6 Jan
  bool newYear = false;
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    newYear = fxNewYearWindow(tm.tm_mon + 1, tm.tm_mday);
  }
  for (int tries = 0; tries < 2 * SC_COUNT; tries++) {
    int id = sceneIdx++ % SC_COUNT;
    if (id == SC_FIREWORKS && !newYear) continue;
    return id;
  }
  return SC_TREE;
}

void greetingCheck() {                                        // 5x a second: did the date just turn 25 Dec or 1 Jan?
  static uint32_t last = 0;
  static int lastYday = -1;
  uint32_t now = millis();
  if (last && now - last < 200) return;
  last = now ? now : 1;
  if (!timeValid()) return;
  time_t n = time(nullptr);
  struct tm tm;
  localtime_r(&n, &tm);
  if (lastYday >= 0 && tm.tm_yday != lastYday && xmasActive &&
      ((tm.tm_mon == 11 && tm.tm_mday == 25) || (tm.tm_mon == 0 && tm.tm_mday == 1)))
    greetPending = true;                                      // only a date change seen live: a reboot on the day stays quiet
  lastYday = tm.tm_yday;
}

int newYearCountdown() {                                      // 10..1 during the last 10 s of 31 Dec (or a rehearsal), else 0
  if (rehearsal) {
    int s = 10 - (int)((millis() - rehearsalStart) / 1000);
    if (s >= 1) return s;
    rehearsal = false;                                        // countdown over: midnight greeting, whatever the date
    greetNewYear = true;
    greetPending = true;
    return 0;
  }
  if (!xmasActive || !timeValid()) return 0;
  time_t n = time(nullptr);
  struct tm tm;
  localtime_r(&n, &tm);
  return fxNewYearCountdown(tm.tm_mon, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void panelUpdate() {                                          // "off" = MAX7219 shutdown, except while something must be seen
  bool lit = dispLit(sw.forced(), cfg.displayOff, alertQ.n > 0 || (state == ST_SCROLL && alertScroll), flashUntil != 0,
                     state == ST_SCROLL && announceScroll);
  if (lit == panelOn) return;
  panelOn = lit;
  matrix.shutdown(!lit);                                      // the chip keeps its picture: waking shows the current frame
}

void displayTick() {
  uint32_t now = millis();
  panelUpdate();
  themeRefresh();
  greetingCheck();
  int cd = newYearCountdown();
  if (cd > 0) {                                               // takes over the whole display: one big number per second
    static uint32_t lastDraw = 0;
    if (!countdownShown || now - lastDraw >= 100) {
      lastDraw = now;
      char b[4];
      snprintf(b, sizeof b, "%d", cd);
      fxClear();
      fxText((W - ((int)strlen(b) * CHAR_W - 1)) / 2, b);
      decorate();
      present();
    }
    countdownShown = true;
    return;
  }
  if (countdownShown) {                                       // countdown just ended: the greeting follows within 200 ms
    countdownShown = false;
    state = ST_CLOCK;
    stateStart = now;
  }
  if (flashUntil) {                                           // "CLR" feedback after the button
    if ((int32_t)(flashUntil - now) > 0) return;
    flashUntil = 0;
    stateStart = now;
    state = ST_CLOCK;
  }
  if (greetPending) {                                         // the greeting three times in a row, then the normal cycle
    greetPending = false;
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    char hb[48];
    if (greetNewYear || (tm.tm_mon == 0 && tm.tm_mday == 1))
      snprintf(hb, sizeof hb, "Feliz %d !!!", tm.tm_year + 1900 + (tm.tm_mon == 11 ? 1 : 0));
    else
      fxHolidayText(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, hb, sizeof hb);
    greetNewYear = false;
    scrollText = hb;
    startScroll(now);
    scrollRepeat = 3;
    return;
  }
  if (alertQ.n > 0 && !(state == ST_SCROLL && alertScroll)) {  // urgent message: interrupt whatever is showing now
    startNextAlert(now);
    return;
  }
  if (announcePending) {                                      // IP announcement: one dedicated scroll, then back to the clock
    announcePending = false;
    scrollText = ipAnnouncement();
    startScroll(now);
    announceScroll = announceWake;                            // only the button's announcement lights an "off" panel
    announceWake = false;
    return;
  }
  if (pendingScene >= 0) {                                    // "play this scene now" from the web page
    int id = pendingScene;
    pendingScene = -1;
    beginScene(id, false, now);
  }
  if (state == ST_CLOCK) {
    static uint32_t lastDraw = 0;
    if (now - stateStart >= CLOCK_MS) {
      if (xmasActive && cfg.scenes) {
        beginScene(nextScene(), true, now);
      } else {
        scrollText = buildScrollText();
        startScroll(now);
      }
    } else if (now - lastDraw >= 100) {
      lastDraw = now;
      drawClock();
    }
  } else if (state == ST_SCENE) {
    static uint32_t lastFrame = 0;
    if (now - lastFrame < 25) return;                         // ~40 frames/s
    lastFrame = now;
    float t = (now - stateStart) / 1000.0f;
    if (t >= fxSceneDuration(sceneId)) {
      if (sceneToScroll) {
        scrollText = buildScrollText();
        startScroll(now);
      } else {
        state = ST_CLOCK;
        stateStart = now;
        drawClock();
      }
    } else {
      fxClear();
      fxSceneDraw(sceneId, t);
      present();
    }
  } else {
    uint32_t stepMs = 1000 / cfg.speed;
    if (now - lastStep > 1000) lastStep = now;                // don't fast-forward after a stall
    bool moved = false;
    while (now - lastStep >= stepMs) { lastStep += stepMs; scrollPos++; moved = true; }
    if (scrollPos >= CHAR_W * (int)scrollText.length() + W - 1) {
      if (scrollRepeat > 1) {                                 // same text again (midnight greeting, urgent alert)
        int left = scrollRepeat - 1;
        bool wasAlert = alertScroll;
        startScroll(now);
        scrollRepeat = left;
        alertScroll = wasAlert;
      } else if (alertScroll && startNextAlert(now)) {        // another alert is waiting: no clock in between
      } else {
        alertScroll = false;
        announceScroll = false;
        state = ST_CLOCK;
        stateStart = now;
        drawClock();
      }
    } else if (moved) {
      drawScroll(scrollPos);
    }
  }
}

void brightnessTick() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (now - last < 200) return;
  last = now;
  int level;
  if (cfg.brightness >= 0) {
    level = cfg.brightness;
  } else {
#if ENABLE_LDR
    ldrAvg += (analogRead(PIN_LDR) - ldrAvg) / 8.0f;          // same mapping as the original sketch
    level = constrain(map((long)ldrAvg, 1023, 0, 0, 15), 0, 15);
#else
    level = DEFAULT_BRIGHTNESS;                               // "auto" without a sensor: fixed level
#endif
  }
  if (level != curLevel) { curLevel = level; matrix.setIntensity(level); }
}

void buttonTick() {                                           // swctl.h: a short closure clears on release; closed = forced dark
  if (swTick(sw, digitalRead(PIN_BTN), millis())) {
    clearAll();
    flashText("CLR", 700);
    announcePending = true;                                   // ... then say the IP (shown after the flash)
    announceWake = true;                                      // ... and that wakes an "off" panel until it has finished
  }
}

// --- WiFi / time / weather --------------------------------------------------------------------
void wifiStart() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  downSince = millis();
}

void wifiTick() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (now - last < 1000) return;
  last = now;
  bool up = wifiUp();
  digitalWrite(LED_BUILTIN, up ? LOW : HIGH);                 // blue onboard LED (active low): lit = connected to WiFi
  if (up) {
    if (!wasUp) {
      announcePending = true;                                 // boot connect and every reconnect
      MDNS.end();
      MDNS.begin(HOSTNAME);
      MDNS.addService("http", "tcp", 80);
      MDNS.addService("arduino", "tcp", 8266);                // lets arduino-cli / the IDE list the clock as a network port
      MDNS.addServiceTxt("arduino", "tcp", "tcp_check", "no");
      MDNS.addServiceTxt("arduino", "tcp", "ssh_upload", "no");
      MDNS.addServiceTxt("arduino", "tcp", "board", "ESP8266");
      MDNS.addServiceTxt("arduino", "tcp", "auth_upload", "yes");
      Serial.printf("WiFi up: %s  %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    }
    if (apActive) {
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      WiFi.setAutoReconnect(true);
      apActive = staTrying = false;
    }
  } else {
    if (wasUp) downSince = now;
    if (!apActive && now - downSince > AP_AFTER_MS) {         // can't reach WiFi: open the setup AP
      // AP only: a station that keeps scanning for its network hops off the AP's channel and the AP drops packets
      // (pages arrive cut off). The real WiFi is retried in short bursts below.
      WiFi.setAutoReconnect(false);
      WiFi.disconnect();
      WiFi.mode(WIFI_AP);
      WiFi.softAP(AP_SSID, AP_PASS);
      apActive = true;
      staTrying = false;
      nextStaTry = now + AP_RETRY_MS;
      Serial.println("AP up: MatrixClock-Setup 192.168.4.1 (AP only; WiFi retried every 5 min)");
    } else if (apActive) {
      if (staTrying && now - staTryStart > STA_TRY_MS) {      // attempt failed: back to AP only
        staTrying = false;
        WiFi.disconnect();
        WiFi.mode(WIFI_AP);
        nextStaTry = now + AP_RETRY_MS;
        Serial.println("WiFi retry failed, AP only");
      } else if (!staTrying && (int32_t)(now - nextStaTry) >= 0) {
        if (WiFi.softAPgetStationNum() == 0) {                // never disturb someone who is configuring the clock
          WiFi.mode(WIFI_AP_STA);
          WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
          staTrying = true;
          staTryStart = now;
          Serial.println("WiFi retry...");
        } else {
          nextStaTry = now + 30000;
        }
      }
    }
  }
  wasUp = up;
}

bool httpsGet(const char *url, String &body) {
  BearSSL::WiFiClientSecure client;
  client.setInsecure();                                       // public read-only data, no secrets sent
  client.setTimeout(8000);
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, url)) return false;
  bool ok = http.GET() == HTTP_CODE_OK;
  if (ok) body = http.getString();                            // getString() copes with chunked replies
  http.end();
  return ok;
}

bool fetchWeather() {
  String body;
  float t = 0, h = 0;
  bool ok = false;
  if (httpsGet(WEATHER_METAR_URL, body) && wxParseMetar(body.c_str(), timeValid() ? (long)time(nullptr) : 0, METAR_MAX_AGE_S, t, h)) {
    strcpy(wSrc, "METAR SABE");
    ok = true;
  } else if (httpsGet(WEATHER_OM_URL, body) && wxParseOpenMeteo(body.c_str(), t, h)) {
    strcpy(wSrc, "Open-Meteo");
    ok = true;
  }
  if (ok) { wTemp = t; wHum = h; haveWeather = true; weatherOkMs = millis(); }
  Serial.printf("weather %s: %.1fC %.0f%% (%s)\n", ok ? "ok" : "FAILED", wTemp, wHum, wSrc);
  return ok;
}

void weatherTick() {                                          // only while the clock is showing: a TLS
  if (state != ST_CLOCK || !wifiUp()) return;                 // handshake would stall the scroll
  uint32_t now = millis();
  if ((int32_t)(now - nextWeatherMs) < 0) return;
  nextWeatherMs = now + (fetchWeather() ? WEATHER_OK_MS : WEATHER_RETRY_MS);
}

#if ENABLE_RTC
void rtcInit() {
  Wire.begin(PIN_SDA, PIN_SCL);
  rtcOk = rtc.begin();
  if (rtcOk && rtc.isrunning()) {
    DateTime t = rtc.now();                                   // RTC keeps UTC
    if (t.year() >= 2024) {
      struct timeval tv = {(time_t)t.unixtime(), 0};
      settimeofday(&tv, nullptr);
    }
  }
  Serial.printf("RTC: %s\n", rtcOk ? "found" : "not found");
}

void rtcTick() {
  if (rtcWritePending && rtcOk && timeValid()) {
    rtc.adjust(DateTime((uint32_t)time(nullptr)));
    rtcWritePending = false;
    Serial.println("RTC updated from NTP");
  }
}
#else
void rtcInit() { Serial.println("RTC: disabled in this build (ENABLE_RTC=0)"); }
void rtcTick() {}
#endif

// --- Web --------------------------------------------------------------------------------------
bool authOk() {
  if (!strlen(WEB_TOKEN) || server.header("X-Token") == WEB_TOKEN) return true;
  server.send(401, "application/json", "{\"error\":\"token\"}");
  return false;
}

void handleStatus() {
  JsonDocument d;
  char b[10] = "--:--:--";
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    strftime(b, sizeof b, "%H:%M:%S", &tm);
  }
  d["time"] = b;
  d["time_source"] = timeSource();
  d["wifi"] = wifiUp();
  d["ssid"] = wifiUp() ? WiFi.SSID() : cfg.ssid;
  d["state"] = countdownShown ? "COUNTDOWN" : (state == ST_SCROLL && alertScroll) ? "ALERT" : state == ST_CLOCK ? "CLOCK" : state == ST_SCENE ? "SCENE" : "SCROLL";
  if (cfg.brightness < 0) d["brightness"] = "auto"; else d["brightness"] = cfg.brightness;
  d["display"] = cfg.displayOff ? "off" : "on";
  d["switch"] = sw.forced() ? "closed" : "open";             // D6: closed = display forced dark
  d["lit"] = panelOn;                                            // false only while off and nothing woke it
  d["speed"] = cfg.speed;
  d["fw"] = FW_VERSION;
  d["ldr"] = (bool)ENABLE_LDR;
  d["rtc"] = (bool)ENABLE_RTC;
  d["theme"]["mode"] = cfg.themeMode == 0 ? "auto" : cfg.themeMode == 1 ? "on" : "off";
  d["theme"]["garland"] = cfg.garland;
  d["theme"]["scenes"] = cfg.scenes;
  d["theme"]["active"] = xmasActive;
  if (state == ST_SCENE) d["scene"] = FX_SCENE_NAMES[sceneId]; else d["scene"] = nullptr;
  if (weatherFresh()) {
    d["weather"]["temp"] = wTemp;
    d["weather"]["hum"] = wHum;
    d["weather"]["src"] = wSrc;
  } else {
    d["weather"] = nullptr;
  }
  mq.prune(millis());
  JsonArray a = d["messages"].to<JsonArray>();
  uint32_t now = millis();
  for (int i = 0; i < mq.n; i++) {
    JsonObject m = a.add<JsonObject>();
    m["text"] = mq.m[i].text;
    if (mq.m[i].id[0]) m["id"] = mq.m[i].id; else m["id"] = nullptr;
    if (mq.m[i].timed) m["left"] = mq.leftSec(i, now); else m["left"] = nullptr;
  }
  d["alerts"] = alertQ.n;
  String out;
  serializeJson(d, out);
  server.send(200, "application/json", out);
}

void handleText() {
  if (!authOk()) return;
  String t = asciiFold(server.arg("text"));
  t.trim();
  if (!t.length()) { server.send(400, "application/json", "{}"); return; }
  if (t.length() > MQ_TEXT) t.remove(MQ_TEXT);
  String id = server.arg("id");                               // optional: replaces the message with the same id
  if (id.length() && !MsgQueue::validId(id.c_str())) { server.send(400, "application/json", "{}"); return; }
  long secs = server.arg("secs").toInt();
  if (secs < 0) secs = 0;
  if (secs > 86400) secs = 86400;
  bool urgent = server.arg("urgent") == "1";                  // optional: show right now, `repeat` times (default 3)
  MqPlan p = mqPlan(urgent, secs > 0, id.length() > 0, (int)server.arg("repeat").toInt());
  if (p.queue) mq.push(t.c_str(), id.c_str(), (uint32_t)secs, millis());
  if (p.alert) alertQ.push(t.c_str(), p.repeat);
  server.send(200, "application/json", "{}");
}

void handleClear() {                                          // no id: everything (as before); id: just that message
  if (!authOk()) return;
  String id = server.arg("id");
  if (id.length()) {
    if (!MsgQueue::validId(id.c_str())) { server.send(400, "application/json", "{}"); return; }
    mq.clearId(id.c_str());                                   // an unknown id is harmless
  } else {
    clearAll();
  }
  server.send(200, "application/json", "{}");
}

void handleBrightness() {                                     // value = 0..15 | auto | off | on
  if (!authOk()) return;
  int level = 0;
  switch (dispParse(server.arg("value").c_str(), level)) {
    case DC_AUTO:
      if (!ENABLE_LDR) { server.send(400, "application/json", "{}"); return; }   // no light sensor in this build
      cfg.brightness = -1;
      cfg.displayOff = false;
      break;
    case DC_LEVEL: cfg.brightness = level; cfg.displayOff = false; break;       // 0 is the dimmest level, not off
    case DC_OFF:   cfg.displayOff = true; break;                                  // keeps the stored level for "on"
    case DC_ON:    cfg.displayOff = false; break;
    default: server.send(400, "application/json", "{}"); return;
  }
  markDirty();
  server.send(200, "application/json", "{}");
}

void handleSpeed() {
  if (!authOk()) return;
  int v = server.arg("value").toInt();
  if (v < SPEED_MIN || v > SPEED_MAX) { server.send(400, "application/json", "{}"); return; }
  cfg.speed = v;
  markDirty();
  server.send(200, "application/json", "{}");
}

void handleTheme() {
  if (!authOk()) return;
  String m = server.arg("mode");
  if (m == "auto") cfg.themeMode = 0;
  else if (m == "on") cfg.themeMode = 1;
  else if (m == "off") cfg.themeMode = 2;
  if (server.hasArg("garland")) cfg.garland = server.arg("garland") == "1";
  if (server.hasArg("scenes")) cfg.scenes = server.arg("scenes") == "1";
  themeCheckMs = 0;                                           // re-evaluate right away
  markDirty();
  server.send(200, "application/json", "{}");
}

void handleScene() {                                          // play a scene now (works on any day)
  if (!authOk()) return;
  int id = fxSceneByName(server.arg("name").c_str());
  if (id < 0) { server.send(400, "application/json", "{}"); return; }
  pendingScene = id;
  server.send(200, "application/json", "{}");
}

void handleGreet() {                                          // play the greeting now (for testing; also what midnight does)
  if (!authOk()) return;
  greetPending = true;
  server.send(200, "application/json", "{}");
}

void handleNewYear() {                                        // rehearsal of midnight on 31 Dec: 10..1, then the greeting x3
  if (!authOk()) return;
  rehearsalStart = millis();
  rehearsal = true;
  server.send(200, "application/json", "{}");
}

void handleWifi() {
  if (!authOk()) return;
  String s = server.arg("ssid");
  if (!s.length()) { server.send(400, "application/json", "{}"); return; }
  cfg.ssid = s;
  cfg.pass = server.arg("pass");
  saveConfig();
  server.send(200, "application/json", "{}");
  delay(200);                                                 // let the reply leave before reconnecting
  if (apActive) {                                             // AP-only mode has no station side: bring it up for one attempt
    WiFi.mode(WIFI_AP_STA);
    staTrying = true;
    staTryStart = millis();
  }
  WiFi.disconnect();
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  downSince = millis();
}

void setupWeb() {
  server.collectHeaders("X-Token");
  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", INDEX_HTML); });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/text", HTTP_POST, handleText);
  server.on("/api/clear", HTTP_POST, handleClear);
  server.on("/api/brightness", HTTP_POST, handleBrightness);
  server.on("/api/speed", HTTP_POST, handleSpeed);
  server.on("/api/theme", HTTP_POST, handleTheme);
  server.on("/api/scene", HTTP_POST, handleScene);
  server.on("/api/greet", HTTP_POST, handleGreet);
  server.on("/api/newyear", HTTP_POST, handleNewYear);
  server.on("/api/wifi", HTTP_POST, handleWifi);
  server.begin();
}

// --- OTA --------------------------------------------------------------------------------------
void otaDraw(int pct) {                                       // "OTA" + a progress bar
  fxClear();
  fxText(0, "OTA");
  for (int x = 20; x < 40; x++) { fxPx(x, 1); fxPx(x, 6); }
  for (int y = 1; y < 7; y++) { fxPx(20, y); fxPx(39, y); }
  for (int x = 21; x < 21 + pct * 18 / 100; x++)
    for (int y = 2; y < 6; y++) fxPx(x, y);
  presentForce();
}

void setupOta() {
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.onStart([]() { Serial.println("OTA: start"); otaDraw(0); });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static int last = -1;
    int pct = total ? (int)((uint64_t)done * 100 / total) : 0;
    if (pct != last) { last = pct; otaDraw(pct); }
  });
  ArduinoOTA.onEnd([]() { Serial.println("OTA: done, rebooting"); otaDraw(100); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("OTA error %u\n", (unsigned)e); flashText("ERR", 2000); });
  ArduinoOTA.begin(false);                                    // mDNS is handled in wifiTick()
}

// --- Arduino ----------------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.printf("\nJLC matrix clock, firmware %s\n", FW_VERSION);
  Serial.printf("features: LDR %s, RTC %s\n", ENABLE_LDR ? "on" : "off", ENABLE_RTC ? "on" : "off");
  pinMode(PIN_BTN, INPUT_PULLUP);
  delay(5);                                                   // let the pull-up settle before the boot-time reading
  swInit(sw, digitalRead(PIN_BTN), millis());                 // a switch left closed boots the panel dark
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, HIGH);                            // off until WiFi is up
  LittleFS.begin();
  loadConfig();
  if (!ENABLE_LDR && cfg.brightness < 0) cfg.brightness = DEFAULT_BRIGHTNESS;   // "auto" needs the LDR

  matrix.setIntensity(3);
  matrix.setPosition(0, 4, 0);                                // module order, as in the original
  matrix.setPosition(1, 3, 0);
  matrix.setPosition(2, 2, 0);
  matrix.setPosition(3, 1, 0);
  matrix.setPosition(4, 0, 0);
  matrix.fillScreen(LOW);
  matrix.write();

  rtcInit();                                                  // before the callback: the RTC is not "NTP"
  settimeofday_cb([](bool fromSntp) {
    if (fromSntp) { ntpSynced = true; rtcWritePending = true; }
  });
  configTime(TZ_America_Argentina_Buenos_Aires, "pool.ntp.org", "time.google.com");   // "<-03>3", no DST

  wifiStart();
  setupWeb();
  setupOta();
  stateStart = millis();
}

void loop() {
  ArduinoOTA.handle();                                         // blocks while an update is being received
  server.handleClient();
  MDNS.update();
  wifiTick();
  buttonTick();
  brightnessTick();
  rtcTick();
  weatherTick();
  if (cfgDirty && millis() - cfgDirtyMs > 5000) saveConfig();
  displayTick();
}
