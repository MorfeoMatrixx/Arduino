// PC-side test for ../wx.h (build: g++ -std=c++17 -I ~/Arduino/libraries/ArduinoJson/src sim/wxtest.cpp)
#include <stdio.h>
#include <stdlib.h>
#include "../wx.h"

static int fails = 0;
#define CHECK(name, cond) do { bool ok_ = (cond); printf("%s %s\n", ok_ ? "PASS" : "FAIL", name); fails += !ok_; } while (0)

int main() {
  float t = 0, rh = 0;
  // the real reply captured from aviationweather.gov on 2026-12-24 (trimmed of fields the firmware ignores)
  const char *real = R"([{"icaoId":"SABE","receiptTime":"2026-12-24T23:06:12.000Z","obsTime":1798153200,"reportTime":"2026-12-24T23:00:00.000Z","temp":27,"dewp":23,"wdir":80,"wspd":7,"name":"Buenos Aires/Newbery Arpt, C, AR"}])";
  CHECK("real METAR parses", wxParseMetar(real, 1798153200 + 600, 3 * 3600, t, rh));
  CHECK("  temp 27", t == 27.0f);
  CHECK("  humidity from dewpoint 27/23 is 79 %", lroundf(rh) == 79);
  // hours=3 reply: three reports, newest first. The parser must take the first and still apply the age check to it.
  const char *three = R"([{"obsTime":1798153200,"temp":25,"dewp":22,"icaoId":"SABE","wdir":90},{"obsTime":1798149600,"temp":26,"dewp":23,"icaoId":"SABE"},{"obsTime":1798146000,"temp":27,"dewp":23,"icaoId":"SABE"}])";
  CHECK("3-report reply: newest (first) is used", wxParseMetar(three, 1798153200 + 3600, 3 * 3600, t, rh) && t == 25.0f && lroundf(rh) == 83);       // Magnus 25/22 = 83.45 %
  CHECK("3-report reply: gap case (newest 70 min old) still parses", wxParseMetar(three, 1798153200 + 70 * 60, 3 * 3600, t, rh) && t == 25.0f);
  CHECK("3-report reply: stale newest (4 h) rejected", !wxParseMetar(three, 1798153200 + 4 * 3600, 3 * 3600, t, rh));
  CHECK("stale report (4 h old) is rejected", !wxParseMetar(real, 1798153200 + 4 * 3600, 3 * 3600, t, rh));
  CHECK("clock not set (now=0): age check skipped", wxParseMetar(real, 0, 3 * 3600, t, rh));
  CHECK("empty array (no recent report) rejected", !wxParseMetar("[]", 1798153200, 3 * 3600, t, rh));
  CHECK("empty body rejected", !wxParseMetar("", 1798153200, 3 * 3600, t, rh));
  CHECK("HTML error page rejected", !wxParseMetar("<html>503</html>", 1798153200, 3 * 3600, t, rh));
  CHECK("missing dewpoint rejected", !wxParseMetar(R"([{"temp":27}])", 0, 0, t, rh));
  CHECK("null temperature rejected", !wxParseMetar(R"([{"temp":null,"dewp":20}])", 0, 0, t, rh));
  CHECK("dewpoint above temperature rejected", !wxParseMetar(R"([{"temp":20,"dewp":25}])", 0, 0, t, rh));
  CHECK("freezing values ok", wxParseMetar(R"([{"temp":-5,"dewp":-8,"obsTime":1798153200}])", 1798153200, 3600, t, rh) && t == -5.0f && rh > 0 && rh < 100);
  CHECK("saturated air: dewpoint == temp -> 100 %", wxParseMetar(R"([{"temp":15,"dewp":15}])", 0, 0, t, rh) && lroundf(rh) == 100);
  CHECK("tab check Magnus 30/10 about 29 %", (wxRhFromDewpoint(30, 10) > 28 && wxRhFromDewpoint(30, 10) < 31));
  const char *om = R"({"latitude":-34.6,"current":{"time":"2026-12-24T23:15","interval":900,"temperature_2m":28.1,"relative_humidity_2m":67}})";
  CHECK("Open-Meteo reply parses", wxParseOpenMeteo(om, t, rh) && t == 28.1f && rh == 67.0f);
  CHECK("Open-Meteo without 'current' rejected", !wxParseOpenMeteo(R"({"error":true})", t, rh));
  printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
  return fails ? 1 : 0;
}
