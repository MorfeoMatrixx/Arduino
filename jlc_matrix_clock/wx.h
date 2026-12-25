// wx.h - weather parsing (no Arduino calls: also built on a PC by sim/wxtest.cpp).
// Primary source: METAR observation from aviationweather.gov (a real station, integer degrees + dewpoint);
// fallback: Open-Meteo forecast model. Humidity from a METAR is derived from the dewpoint (Magnus formula).
#pragma once
#include <ArduinoJson.h>
#include <math.h>
#include <stdint.h>

static inline float wxRhFromDewpoint(float t, float td) {
  float rh = 100.0f * expf(17.625f * td / (243.04f + td)) / expf(17.625f * t / (243.04f + t));
  return rh < 0 ? 0 : (rh > 100 ? 100 : rh);
}

// json = reply of https://aviationweather.gov/api/data/metar?ids=SABE&format=json (an array with 0 or 1 reports).
// nowEpoch = 0 skips the age check (clock not set yet).
static bool wxParseMetar(const char *json, long nowEpoch, long maxAgeS, float &t, float &rh) {
  JsonDocument filter;
  filter[0]["temp"] = true;
  filter[0]["dewp"] = true;
  filter[0]["obsTime"] = true;
  JsonDocument d;
  if (deserializeJson(d, json, DeserializationOption::Filter(filter))) return false;
  JsonObject m = d[0];
  if (m.isNull() || !m["temp"].is<float>() || !m["dewp"].is<float>()) return false;      // empty array: no recent report
  long obs = m["obsTime"] | 0L;
  if (obs && nowEpoch && nowEpoch - obs > maxAgeS) return false;                          // stale report
  float tt = m["temp"], td = m["dewp"];
  if (tt < -60 || tt > 60 || td > tt + 0.5f) return false;                                // implausible
  t = tt;
  rh = wxRhFromDewpoint(tt, td);
  return true;
}

// json = reply of the Open-Meteo "current" query
static bool wxParseOpenMeteo(const char *json, float &t, float &rh) {
  JsonDocument d;
  if (deserializeJson(d, json)) return false;
  float tt = d["current"]["temperature_2m"] | -999.0f;
  float hh = d["current"]["relative_humidity_2m"] | -1.0f;
  if (tt <= -100 || hh < 0) return false;
  t = tt;
  rh = hh;
  return true;
}
