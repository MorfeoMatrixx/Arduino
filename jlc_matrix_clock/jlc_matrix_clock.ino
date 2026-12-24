/*  JLC Matrix Clock - D1 mini (ESP8266) edition
 *  5x MAX7219 8x8 modules (40x8), DS1307 RTC as offline backup, LDR auto-brightness.
 *
 *  Clock 10 s -> scroll "Dom 20-Dic   24C 60%   <pushed messages>" -> clock ...
 *  Time: NTP (Buenos Aires, no DST), RTC used at boot / when there is no WiFi.
 *  Weather: Open-Meteo (no API key), temperature + humidity every 30 min.
 *  Web page (http://clockmatrix.local): push text for N seconds (empty = until cleared),
 *  brightness, scroll speed, WiFi credentials. A push button on D6 clears all messages.
 *
 *  Based on the original Arduino/Bluetooth version by Michalis Vasilakis, mod by JL.COLLADO.
 *  Wiring: see D1-Mini-MatrixClock.md in MCU_DEV.   Mockup of the behaviour: sim/matrix_sim.py
 */
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266mDNS.h>
#include <WiFiClientSecureBearSSL.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <coredecls.h>          // settimeofday_cb
#include <TZ.h>
#include <time.h>
#include <sys/time.h>
#include <SPI.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Max72xxPanel.h>
#include <RTClib.h>
#include "secrets.h"            // WIFI_SSID, WIFI_PASS, WEB_TOKEN
#include "index_html.h"         // generated from web/index.html by web/make_header.py

// --- Hardware ---------------------------------------------------------------------------------
const uint8_t PIN_CS  = D8;     // MAX7219 CS (CLK = D5, DIN = D7 are the hardware SPI pins)
const uint8_t PIN_BTN = D6;     // push button to GND: clears all messages
const uint8_t PIN_LDR = A0;     // D1 mini A0 reads 0..3.3 V as 0..1023
const uint8_t PIN_SDA = D2, PIN_SCL = D1;   // DS1307 (behind a level shifter)
const int HDISP = 5, VDISP = 1;
const int W = 40;
const int CHAR_W = 6;           // 5 px glyph + 1 px spacer

// --- Settings ---------------------------------------------------------------------------------
const char *HOSTNAME   = "clockmatrix";
const char *AP_SSID    = "MatrixClock-Setup";                 // fallback access point
const char *AP_PASS    = "matrixclock";
const char *WEATHER_URL = "https://api.open-meteo.com/v1/forecast?latitude=-34.61&longitude=-58.38"
                          "&current=temperature_2m,relative_humidity_2m";
const uint32_t CLOCK_MS        = 10000;
const uint32_t WEATHER_OK_MS   = 30UL * 60 * 1000;
const uint32_t WEATHER_RETRY_MS = 2UL * 60 * 1000;
const uint32_t WEATHER_STALE_MS = 2UL * 60 * 60 * 1000;
const uint32_t AP_AFTER_MS     = 60000;                       // WiFi down this long -> open the AP
const int SPEED_MIN = 7, SPEED_MAX = 50, SPEED_DEFAULT = 20;  // scroll columns/s (20 = 50 ms/step)
const size_t MSG_MAX = 120;
const int MAX_MSGS = 8;

const char *DAYS[7]    = {"Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"};
const char *MONTHS[12] = {"Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Set", "Oct", "Nov", "Dic"};

// --- State ------------------------------------------------------------------------------------
Max72xxPanel matrix = Max72xxPanel(PIN_CS, HDISP, VDISP);
RTC_DS1307 rtc;
ESP8266WebServer server(80);
bool rtcOk = false;

struct Config {
  String ssid, pass;
  int speed = SPEED_DEFAULT;
  int brightness = -1;          // -1 = auto (LDR), else 0..15
} cfg;
bool cfgDirty = false;
uint32_t cfgDirtyMs = 0;

struct Msg { String text; uint32_t durMs; uint32_t expMs; bool timed; };
Msg msgs[MAX_MSGS];
int nMsgs = 0;

enum State { ST_CLOCK, ST_SCROLL } state = ST_CLOCK;
uint32_t stateStart = 0, lastStep = 0, flashUntil = 0;
int scrollPos = 0;
String scrollText;

bool ntpSynced = false, rtcWritePending = false;
bool apActive = false, wasUp = false, ipNoted = false;
uint32_t downSince = 0;

bool haveWeather = false;
float wTemp = 0, wHum = 0;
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
}

void saveConfig() {
  File f = LittleFS.open("/config.json", "w");
  if (!f) return;
  JsonDocument d;
  d["ssid"] = cfg.ssid;
  d["pass"] = cfg.pass;
  d["speed"] = cfg.speed;
  d["brightness"] = cfg.brightness;
  serializeJson(d, f);
  f.close();
  cfgDirty = false;
}

void markDirty() { cfgDirty = true; cfgDirtyMs = millis(); }   // saved 5 s later: spares the flash

// --- Messages ---------------------------------------------------------------------------------
void pruneMsgs() {
  uint32_t now = millis();
  int j = 0;
  for (int i = 0; i < nMsgs; i++)
    if (!msgs[i].timed || (int32_t)(msgs[i].expMs - now) > 0) {
      if (j != i) msgs[j] = msgs[i];
      j++;
    }
  for (int i = j; i < nMsgs; i++) msgs[i].text = "";
  nMsgs = j;
}

void clearMsgs() {
  for (int i = 0; i < nMsgs; i++) msgs[i].text = "";
  nMsgs = 0;
}

bool pushMsg(String t, uint32_t secs) {
  t = asciiFold(t);
  t.trim();
  if (!t.length()) return false;
  if (t.length() > MSG_MAX) t.remove(MSG_MAX);
  pruneMsgs();
  if (nMsgs == MAX_MSGS) {                         // queue full: drop the oldest
    for (int i = 1; i < MAX_MSGS; i++) msgs[i - 1] = msgs[i];
    nMsgs--;
  }
  msgs[nMsgs++] = {t, secs * 1000UL, 0, secs > 0};
  uint32_t now = millis();
  for (int i = 0; i < nMsgs; i++)                  // a new push restarts every timer
    if (msgs[i].timed) msgs[i].expMs = now + msgs[i].durMs;
  return true;
}

// --- Display ----------------------------------------------------------------------------------
String buildScrollText() {
  pruneMsgs();
  String s;
  if (timeValid()) {
    time_t n = time(nullptr);
    struct tm tm;
    localtime_r(&n, &tm);
    char b[16];
    snprintf(b, sizeof b, "%s %02d-%s", DAYS[tm.tm_wday], tm.tm_mday, MONTHS[tm.tm_mon]);
    s = b;
  }
  if (weatherFresh()) {
    s += "   ";
    s += String((int)lroundf(wTemp)) + "C " + String((int)lroundf(wHum)) + "%";
  }
  for (int i = 0; i < nMsgs; i++) { s += "   "; s += msgs[i].text; }
  if (!ipNoted && wifiUp()) { s += "   IP " + WiFi.localIP().toString(); ipNoted = true; }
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
  matrix.fillScreen(LOW);
  matrix.setCursor((W - 5 * CHAR_W) / 2, 0);
  matrix.print(buf);
  matrix.write();
}

void drawScroll(int i) {
  matrix.fillScreen(LOW);
  int letter = i / CHAR_W;
  int x = (W - 1) - i % CHAR_W;
  int y = (matrix.height() - 8) / 2;
  while (x + CHAR_W - 1 >= 0 && letter >= 0) {
    if (letter < (int)scrollText.length())
      matrix.drawChar(x, y, scrollText[letter], HIGH, LOW, 1);
    letter--;
    x -= CHAR_W;
  }
  matrix.write();
}

void displayTick() {
  uint32_t now = millis();
  if (flashUntil) {                                           // "CLR" feedback after the button
    if ((int32_t)(flashUntil - now) > 0) return;
    flashUntil = 0;
    stateStart = now;
    state = ST_CLOCK;
  }
  if (state == ST_CLOCK) {
    static uint32_t lastDraw = 0;
    if (now - stateStart >= CLOCK_MS) {
      scrollText = buildScrollText();
      scrollPos = 0;
      lastStep = now;
      state = ST_SCROLL;
      stateStart = now;
      drawScroll(0);
    } else if (now - lastDraw >= 100) {
      lastDraw = now;
      drawClock();
    }
  } else {
    uint32_t stepMs = 1000 / cfg.speed;
    if (now - lastStep > 1000) lastStep = now;                // don't fast-forward after a stall
    bool moved = false;
    while (now - lastStep >= stepMs) { lastStep += stepMs; scrollPos++; moved = true; }
    if (scrollPos >= CHAR_W * (int)scrollText.length() + W - 1) {
      state = ST_CLOCK;
      stateStart = now;
      drawClock();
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
  } else {                                                    // same mapping as the original sketch
    ldrAvg += (analogRead(PIN_LDR) - ldrAvg) / 8.0f;
    level = constrain(map((long)ldrAvg, 1023, 0, 0, 15), 0, 15);
  }
  if (level != curLevel) { curLevel = level; matrix.setIntensity(level); }
}

void buttonTick() {
  static bool last = HIGH;
  static uint32_t t = 0;
  bool r = digitalRead(PIN_BTN);
  if (r != last && millis() - t > 40) {
    t = millis();
    last = r;
    if (r == LOW) {
      clearMsgs();
      matrix.fillScreen(LOW);
      matrix.setCursor((W - 3 * CHAR_W) / 2, 0);
      matrix.print("CLR");
      matrix.write();
      flashUntil = millis() + 700;
    }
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
  if (up) {
    if (!wasUp) {
      MDNS.end();
      MDNS.begin(HOSTNAME);
      MDNS.addService("http", "tcp", 80);
      nextWeatherMs = now;                                    // fetch weather right away
      Serial.printf("WiFi up: %s  %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    }
    if (apActive) { WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apActive = false; }
  } else {
    if (wasUp) downSince = now;
    if (!apActive && now - downSince > AP_AFTER_MS) {         // can't reach WiFi: open the setup AP
      WiFi.mode(WIFI_AP_STA);
      WiFi.softAP(AP_SSID, AP_PASS);
      apActive = true;
      Serial.println("AP up: MatrixClock-Setup 192.168.4.1");
    }
  }
  wasUp = up;
}

bool fetchWeather() {
  BearSSL::WiFiClientSecure client;
  client.setInsecure();                                       // public read-only data, no secrets sent
  client.setTimeout(8000);
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, WEATHER_URL)) return false;
  bool ok = false;
  if (http.GET() == HTTP_CODE_OK) {
    String body = http.getString();                           // getString() copes with chunked replies
    JsonDocument d;
    if (!deserializeJson(d, body)) {
      float t = d["current"]["temperature_2m"] | -999.0f;
      float h = d["current"]["relative_humidity_2m"] | -1.0f;
      if (t > -100 && h >= 0) { wTemp = t; wHum = h; haveWeather = true; weatherOkMs = millis(); ok = true; }
    }
  }
  http.end();
  Serial.printf("weather %s: %.1fC %.0f%%\n", ok ? "ok" : "FAILED", wTemp, wHum);
  return ok;
}

void weatherTick() {                                          // only while the clock is showing: a TLS
  if (state != ST_CLOCK || !wifiUp()) return;                 // handshake would stall the scroll
  uint32_t now = millis();
  if ((int32_t)(now - nextWeatherMs) < 0) return;
  nextWeatherMs = now + (fetchWeather() ? WEATHER_OK_MS : WEATHER_RETRY_MS);
}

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
  d["state"] = state == ST_CLOCK ? "CLOCK" : "SCROLL";
  if (cfg.brightness < 0) d["brightness"] = "auto"; else d["brightness"] = cfg.brightness;
  d["speed"] = cfg.speed;
  if (weatherFresh()) {
    d["weather"]["temp"] = wTemp;
    d["weather"]["hum"] = wHum;
  } else {
    d["weather"] = nullptr;
  }
  pruneMsgs();
  JsonArray a = d["messages"].to<JsonArray>();
  uint32_t now = millis();
  for (int i = 0; i < nMsgs; i++) {
    JsonObject m = a.add<JsonObject>();
    m["text"] = msgs[i].text;
    if (msgs[i].timed) m["left"] = (msgs[i].expMs - now + 999) / 1000; else m["left"] = nullptr;
  }
  String out;
  serializeJson(d, out);
  server.send(200, "application/json", out);
}

void handleText() {
  if (!authOk()) return;
  long secs = server.arg("secs").toInt();
  if (secs < 0) secs = 0;
  if (secs > 86400) secs = 86400;
  server.send(pushMsg(server.arg("text"), secs) ? 200 : 400, "application/json", "{}");
}

void handleClear() {
  if (!authOk()) return;
  clearMsgs();
  server.send(200, "application/json", "{}");
}

void handleBrightness() {
  if (!authOk()) return;
  String v = server.arg("value");
  if (v == "auto") cfg.brightness = -1;
  else if (v.length() && v.toInt() >= 0 && v.toInt() <= 15) cfg.brightness = v.toInt();
  else { server.send(400, "application/json", "{}"); return; }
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

void handleWifi() {
  if (!authOk()) return;
  String s = server.arg("ssid");
  if (!s.length()) { server.send(400, "application/json", "{}"); return; }
  cfg.ssid = s;
  cfg.pass = server.arg("pass");
  saveConfig();
  server.send(200, "application/json", "{}");
  delay(200);                                                 // let the reply leave before reconnecting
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
  server.on("/api/wifi", HTTP_POST, handleWifi);
  server.begin();
}

// --- Arduino ----------------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BTN, INPUT_PULLUP);
  LittleFS.begin();
  loadConfig();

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
  stateStart = millis();
}

void loop() {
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
