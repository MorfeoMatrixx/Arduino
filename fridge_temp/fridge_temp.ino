// Fridge temperature monitor: up to two DS18B20 probes on one 1-Wire bus (GPIO5) with an RGB
// status LED. Publishes to:
//   1. Home Assistant's Mosquitto broker (retained state, MQTT Discovery, last-will availability)
//   2. Adafruit IO over MQTT (off-site log, independent of HA)
// Updates over WiFi with ArduinoOTA (hostname fridge-monitor, password OTA_PASS in secrets.h).
// Reconstructed 2026-11-23 from a flash dump of the original firmware (see
// ~/Electronics/MCU_DEV/esp12-recovery/NOTES.md). Board: ESP-12 (ESP8266), 4 MB flash.
//
// Probes: fridge 1 is the probe seen on the first boot with exactly one probe attached; its
// 1-Wire address is stored in EEPROM. Any other probe that shows up is fridge 2, and is only
// expected (and shown on the LED) once it has been seen since boot. To forget the stored address:
//   esptool erase-flash (or write 0xFF to EEPROM byte 0), then reflash with one probe attached.
//
// LED colour = worst state of the expected probes (WiFi problems and read errors win):
//   red              WiFi not connected
//   flashing magenta (fast) an expected probe cannot be read
//   magenta          temp > 12 C (too warm)
//   yellow           10 C < temp <= 12 C (warming up, e.g. door left open)
//   green            2 C <= temp <= 10 C (normal)
//   cyan (blue+green) temp < 2 C (too cold, close to freezing)
//
// Credentials live in secrets.h (not in this file).

#include <ESP8266WiFi.h>
#include <ArduinoOTA.h>
#include <EEPROM.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "Adafruit_MQTT.h"
#include "Adafruit_MQTT_Client.h"
#include "secrets.h"

// ---- Hardware ----
const uint8_t PIN_DS = 5;    // DS18B20 data bus (4.7k pull-up to 3V3); both probes share it
const uint8_t PIN_R  = 15;   // RGB LED, common cathode (a HIGH pin lights its colour)
const uint8_t PIN_G  = 12;
const uint8_t PIN_B  = 13;

// ---- Thresholds (deg C) ----
const float T_COLD_MAX   =  2.0;    // temp <  this -> cyan (too cold)
const float T_GREEN_MAX  = 10.0;    // temp <= this (and >= T_COLD_MAX) -> green (normal)
const float T_YELLOW_MAX = 12.0;    // temp <= this -> yellow; above -> magenta

// Green level mixed into red to make yellow (tuned by eye with mcu-led-tune, 2026-11-23).
const uint8_t YELLOW_G = 45;

// ---- Timing ----
const uint32_t READ_MS        = 5000;    // sensor read / LED refresh
const uint32_t AIO_PUB_MS     = 60000;   // Adafruit IO free tier allows 30 points/min in total
const uint32_t LOCAL_PUB_MS   = 30000;   // Home Assistant broker
const uint32_t LOCAL_RETRY_MS = 30000;   // wait between broker connection attempts
const uint32_t RESCAN_MS      = 60000;   // look again for a missing/new probe

// ---- Probes ----
struct Probe {
  DeviceAddress addr;
  bool onBus;       // address found on the bus at the last scan
  bool expected;    // fridge 1: always. fridge 2: once seen since boot
  bool valid;       // last read succeeded
  float temp;
};
Probe probes[2];
bool haveAddr1 = false;

OneWire oneWire(PIN_DS);
DallasTemperature sensors(&oneWire);

// ---- MQTT ----
WiFiClient wifiAio, wifiLocal;
Adafruit_MQTT_Client mqttAio(&wifiAio, AIO_HOST, AIO_PORT, AIO_USER, AIO_KEY);
Adafruit_MQTT_Client mqttLocal(&wifiLocal, MQTT_HOST, MQTT_PORT, "fridge-monitor", MQTT_USER, MQTT_PASS);
Adafruit_MQTT_Publish aioFeed1(&mqttAio, AIO_FEED);
Adafruit_MQTT_Publish aioFeed2(&mqttAio, AIO_FEED2);

// Topics are built from the MAC in setup(), so the publishers are created there too.
char devId[24];                       // "fridge_<mac>"
char tBase[40], tStatus[48], tRssi[48], tTemp[2][48], tTempStatus[2][56];
Adafruit_MQTT_Publish *pubStatus, *pubRssi, *pubTemp[2], *pubTempStatus[2];
bool discSent[3];                     // fridge 1, fridge 2, rssi: reset on every (re)connect
uint32_t lastLocalTry = 0;
bool localTried = false;

// ---- LED ----
void setLed(uint8_t r, uint8_t g, uint8_t b) {
  analogWrite(PIN_R, r);
  analogWrite(PIN_G, g);
  analogWrite(PIN_B, b);
}

// 0 green, 1 cyan (cold), 2 yellow, 3 magenta (hot), 4 read error: higher = worse
uint8_t severity(const Probe &p) {
  if (!p.valid) return 4;
  if (p.temp <  T_COLD_MAX)   return 1;
  if (p.temp <= T_GREEN_MAX)  return 0;
  if (p.temp <= T_YELLOW_MAX) return 2;
  return 3;
}

void updateLed() {
  if (WiFi.status() != WL_CONNECTED) { setLed(255, 0, 0); return; }          // red
  uint8_t worst = 0;
  for (uint8_t i = 0; i < 2; i++)
    if (probes[i].expected && severity(probes[i]) > worst) worst = severity(probes[i]);
  switch (worst) {
    case 0:  setLed(0, 255, 0); break;                                       // green
    case 1:  setLed(0, 255, 255); break;                                     // cyan (blue+green)
    case 2:  setLed(255, YELLOW_G, 0); break;                                // yellow
    case 3:  setLed(255, 0, 255); break;                                     // magenta
    default:                                                                 // fast flashing magenta
      if ((millis() / 100) % 2) setLed(255, 0, 255); else setLed(0, 0, 0);
  }
}

// ---- Probe discovery and reading ----
void printAddr(const uint8_t *a) {
  for (uint8_t i = 0; i < 8; i++) { if (a[i] < 16) Serial.print('0'); Serial.print(a[i], HEX); }
}

void loadAddr1() {
  EEPROM.begin(16);
  if (EEPROM.read(0) == 0xA5) {
    for (uint8_t i = 0; i < 8; i++) probes[0].addr[i] = EEPROM.read(1 + i);
    haveAddr1 = true;
  }
}

void saveAddr1() {
  EEPROM.write(0, 0xA5);
  for (uint8_t i = 0; i < 8; i++) EEPROM.write(1 + i, probes[0].addr[i]);
  EEPROM.commit();
}

void scanBus() {
  sensors.begin();                             // re-enumerates the bus
  sensors.setResolution(12);
  uint8_t n = sensors.getDeviceCount();
  probes[0].onBus = probes[1].onBus = false;
  DeviceAddress a;
  for (uint8_t i = 0; i < n; i++) {
    if (!sensors.getAddress(a, i)) continue;
    if (!haveAddr1) {                          // learn fridge 1
      memcpy(probes[0].addr, a, 8);
      haveAddr1 = true;
      saveAddr1();
      Serial.print("Learned fridge 1 probe: "); printAddr(a);
      Serial.println(n > 1 ? "  (WARNING: more than one probe on the bus)" : "");
    }
    if (!memcmp(a, probes[0].addr, 8)) {
      probes[0].onBus = true;
    } else if (!probes[1].expected || !memcmp(a, probes[1].addr, 8)) {
      if (!probes[1].expected) { Serial.print("Fridge 2 probe found: "); printAddr(a); Serial.println(); }
      memcpy(probes[1].addr, a, 8);
      probes[1].onBus = probes[1].expected = true;
    }
  }
}

void readTemperatures() {
  for (uint8_t attempt = 0; attempt < 2; attempt++) {   // the first read after boot may fail once
    sensors.requestTemperatures();                       // blocks ~750 ms at 12-bit
    bool allOk = true;
    for (uint8_t i = 0; i < 2; i++) {
      if (!probes[i].expected) continue;
      float t = probes[i].onBus ? sensors.getTempC(probes[i].addr) : DEVICE_DISCONNECTED_C;
      // 85.0 is the DS18B20 power-on default, i.e. a conversion that never ran
      probes[i].valid = (t != DEVICE_DISCONNECTED_C && t != 85.0);
      if (probes[i].valid) probes[i].temp = t; else allOk = false;
    }
    if (allOk) break;
  }
  for (uint8_t i = 0; i < 2; i++) {
    if (!probes[i].expected) continue;
    Serial.print("Fridge "); Serial.print(i + 1); Serial.print(" = ");
    if (probes[i].valid) Serial.println(probes[i].temp, 2); else Serial.println("read failed");
  }
}

// ---- Adafruit IO (connect, publish, disconnect: independent of Home Assistant) ----
bool publishAio() {
  int8_t rc = mqttAio.connect();
  if (rc != 0) {
    Serial.print("Adafruit IO connect failed: ");
    Serial.println(mqttAio.connectErrorString(rc));
    mqttAio.disconnect();
    return false;
  }
  bool ok = true;
  char buf[16];
  if (probes[0].valid) {
    snprintf(buf, sizeof(buf), "%.2f", probes[0].temp);
    ok &= aioFeed1.publish(buf);
  }
  if (probes[1].expected && probes[1].valid) {
    snprintf(buf, sizeof(buf), "%.2f", probes[1].temp);
    ok &= aioFeed2.publish(buf);
  }
  Serial.println(ok ? "Adafruit IO published" : "Adafruit IO publish failed");
  mqttAio.disconnect();
  return ok;
}

// ---- Home Assistant broker ----
void buildTopics() {
  String mac = WiFi.macAddress();
  mac.replace(":", ""); mac.toLowerCase();
  snprintf(devId, sizeof(devId), "fridge_%s", mac.c_str());
  snprintf(tBase, sizeof(tBase), "fridge/%s", mac.c_str());
  snprintf(tStatus, sizeof(tStatus), "%s/status", tBase);
  snprintf(tRssi, sizeof(tRssi), "%s/rssi", tBase);
  pubStatus = new Adafruit_MQTT_Publish(&mqttLocal, tStatus);
  pubRssi = new Adafruit_MQTT_Publish(&mqttLocal, tRssi);
  for (uint8_t i = 0; i < 2; i++) {
    snprintf(tTemp[i], sizeof(tTemp[i]), "%s/t%u", tBase, i + 1);
    snprintf(tTempStatus[i], sizeof(tTempStatus[i]), "%s/t%u/status", tBase, i + 1);
    pubTemp[i] = new Adafruit_MQTT_Publish(&mqttLocal, tTemp[i]);
    pubTempStatus[i] = new Adafruit_MQTT_Publish(&mqttLocal, tTempStatus[i]);
  }
}

// Retained MQTT Discovery config. "~" is the topic base; keys are the short forms HA accepts.
bool publishDiscovery(uint8_t idx) {            // 0, 1 = temperature probes, 2 = WiFi signal
  char topic[96], payload[440];
  int n;
  if (idx < 2) {
    snprintf(topic, sizeof(topic), "homeassistant/sensor/%s/t%u/config", devId, idx + 1);
    n = snprintf(payload, sizeof(payload),
      "{\"name\":\"Fridge %u temperature\",\"uniq_id\":\"%s_t%u\","
      "\"default_entity_id\":\"sensor.fridge_%u_temperature\",\"~\":\"%s\","
      "\"stat_t\":\"~/t%u\",\"avty\":[{\"t\":\"~/status\"},{\"t\":\"~/t%u/status\"}],"
      "\"avty_mode\":\"all\",\"dev_cla\":\"temperature\",\"unit_of_meas\":\"\\u00b0C\","
      "\"stat_cla\":\"measurement\",\"dev\":{\"ids\":[\"%s\"],\"name\":\"Fridge monitor\"}}",
      idx + 1, devId, idx + 1, idx + 1, tBase, idx + 1, idx + 1, devId);
  } else {
    snprintf(topic, sizeof(topic), "homeassistant/sensor/%s/rssi/config", devId);
    n = snprintf(payload, sizeof(payload),
      "{\"name\":\"Fridge monitor WiFi signal\",\"uniq_id\":\"%s_rssi\","
      "\"default_entity_id\":\"sensor.fridge_monitor_wifi_signal\",\"~\":\"%s\","
      "\"stat_t\":\"~/rssi\",\"avty_t\":\"~/status\",\"dev_cla\":\"signal_strength\","
      "\"unit_of_meas\":\"dBm\",\"ent_cat\":\"diagnostic\",\"stat_cla\":\"measurement\","
      "\"dev\":{\"ids\":[\"%s\"],\"name\":\"Fridge monitor\"}}",
      devId, tBase, devId);
  }
  if (n <= 0 || n >= (int)sizeof(payload)) { Serial.println("Discovery payload too long"); return false; }
  Adafruit_MQTT_Publish disc(&mqttLocal, topic);
  return disc.publish(payload, true);
}

bool localConnect() {
  if (mqttLocal.connected()) return true;
  uint32_t now = millis();
  if (localTried && now - lastLocalTry < LOCAL_RETRY_MS) return false;
  localTried = true; lastLocalTry = now;
  mqttLocal.will(tStatus, "offline", 0, 1);     // broker publishes this if we vanish
  int8_t rc = mqttLocal.connect();
  if (rc != 0) {
    Serial.print("Broker connect failed: ");
    Serial.println(mqttLocal.connectErrorString(rc));
    mqttLocal.disconnect();
    return false;
  }
  Serial.println("Broker connected");
  pubStatus->publish("online", true);
  discSent[0] = discSent[1] = discSent[2] = false;
  return true;
}

void publishLocal() {
  if (!localConnect()) return;
  bool ok = true;
  char buf[16];
  for (uint8_t i = 0; i < 2; i++) {
    if (!probes[i].expected) continue;
    if (!discSent[i]) discSent[i] = ok &= publishDiscovery(i);
    ok &= pubTempStatus[i]->publish(probes[i].valid ? "online" : "offline", true);
    if (probes[i].valid) {
      snprintf(buf, sizeof(buf), "%.2f", probes[i].temp);
      ok &= pubTemp[i]->publish(buf, true);
    }
  }
  if (!discSent[2]) discSent[2] = ok &= publishDiscovery(2);
  snprintf(buf, sizeof(buf), "%d", (int)WiFi.RSSI());
  ok &= pubRssi->publish(buf, true);
  if (!ok) {
    Serial.println("Broker publish failed");
    mqttLocal.disconnect();                     // reconnect (and re-send discovery) after the retry delay
  }
}

void setup() {
  analogWriteRange(255);
  pinMode(PIN_R, OUTPUT); pinMode(PIN_G, OUTPUT); pinMode(PIN_B, OUTPUT);
  setLed(0, 0, 0);

  // Startup feedback: 3 rapid white flashes, before any slow init
  for (uint8_t i = 0; i < 3; i++) {
    setLed(255, 255, 255); delay(80);
    setLed(0, 0, 0);       delay(80);
  }

  Serial.begin(9600);
  Serial.println();
  Serial.println("Fridge monitor");

  probes[0].expected = true;
  loadAddr1();
  scanBus();
  Serial.print("DS18B20 devices found: ");
  Serial.println(sensors.getDeviceCount());

  WiFi.persistent(false);                       // don't wear flash with credentials
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connecting to ");
  Serial.println(WIFI_SSID);
  setLed(255, 0, 0);

  wifiAio.setTimeout(3000);                     // connect() timeout, so a dead server stalls the loop briefly
  wifiLocal.setTimeout(3000);
  buildTopics();

  ArduinoOTA.setHostname("fridge-monitor");
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.onStart([]() { setLed(0, 0, 255); });
  ArduinoOTA.begin();
}

void loop() {
  static uint32_t lastRead = 0, lastAio = 0, lastLocal = 0, lastScan = 0, lastDiag = 0;
  static bool first = true, wasUp = false;
  uint32_t now = millis();

  ArduinoOTA.handle();

  bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wasUp) {
    Serial.print("WiFi connected, IP address: ");
    Serial.println(WiFi.localIP());
  } else if (!up && wasUp) {
    Serial.println("WiFi lost");
  }
  wasUp = up;

  if (!up && now - lastDiag >= 5000) {          // 1=no SSID, 4=connect failed, 6=wrong password, 7=disconnected
    lastDiag = now;
    Serial.print("WiFi status = ");
    Serial.println((int)WiFi.status());
  }

  // Look again for a missing or new probe (hot-plugging the second one)
  bool missing = !probes[1].expected;
  for (uint8_t i = 0; i < 2; i++) if (probes[i].expected && !probes[i].onBus) missing = true;
  if (missing && now - lastScan >= RESCAN_MS) {
    lastScan = now;
    scanBus();
  }

  if (first || now - lastRead >= READ_MS) {
    lastRead = now;
    readTemperatures();
  }
  updateLed();

  if (up && (lastLocal == 0 || now - lastLocal >= LOCAL_PUB_MS)) {
    lastLocal = now ? now : 1;
    publishLocal();
  }
  if (up && probes[0].valid && (lastAio == 0 || now - lastAio >= AIO_PUB_MS)) {
    lastAio = now ? now : 1;
    publishAio();
  }
  first = false;
  delay(10);
}
