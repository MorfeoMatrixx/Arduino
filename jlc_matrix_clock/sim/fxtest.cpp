// PC-side harness for ../fx.h (see fx_check.py). Not part of the firmware.
#include <stdlib.h>
#include "../fx.h"

static void hex() { for (int x = 0; x < FX_W; x++) printf("%02x", fxBuf[x]); printf("\n"); }
static void ascii() {
  for (int y = 0; y < 8; y++) { for (int x = 0; x < FX_W; x++) putchar(fxOn(x, y) ? '#' : '.'); putchar('\n'); }
}

int main(int argc, char **argv) {
  if (argc < 2) return 1;
  const char *mode = argv[1];
  if (!strcmp(mode, "scene")) {                       // scene NAME t [t...]  -> hex columns
    int id = fxSceneByName(argv[2]);
    fxSceneBegin(id, 12345, 2027);
    for (int i = 3; i < argc; i++) { fxClear(); fxSceneDraw(id, (float)atof(argv[i])); hex(); }
  } else if (!strcmp(mode, "clock")) {                // clock "22:08" ms  -> text at x=5 + garland
    fxClear(); fxText(5, argv[2]); fxGarland((uint32_t)atol(argv[3])); hex();
  } else if (!strcmp(mode, "holiday")) {              // holiday  -> one line per day, 2026-01-01 .. 2028-12-31
    char b[64];
    for (int y = 2026; y <= 2028; y++)
      for (int m = 1; m <= 12; m++) {
        int dim[] = {31, (y % 4 == 0) ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        for (int d = 1; d <= dim[m - 1]; d++) { fxHolidayText(y, m, d, b, sizeof b); printf("%04d-%02d-%02d %s\n", y, m, d, b); }
      }
  } else if (!strcmp(mode, "theme")) {                // theme  -> "YYYY-MM-DD 0|1": is the Auto theme on that day?
    for (int y = 2026; y <= 2028; y++)
      for (int m = 1; m <= 12; m++) {
        int dim[] = {31, (y % 4 == 0) ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        for (int d = 1; d <= dim[m - 1]; d++) printf("%04d-%02d-%02d %d\n", y, m, d, fxThemeAuto(m, d) ? 1 : 0);
      }
  } else if (!strcmp(mode, "countdown")) {            // countdown  -> mon mday h m s value, for every second 23:58:00..00:01:59 around two dates
    int dates[][2] = {{11, 31}, {11, 30}, {0, 1}, {11, 25}};
    for (auto &dm : dates)
      for (int h = 23; h <= 24; h++)
        for (int m = 0; m < 60; m++)
          for (int sec = 0; sec < 60; sec++) {
            int hh = h % 24, mm = m;
            if (h == 23 && m < 58) continue;
            if (h == 24 && m > 1) continue;
            printf("%d %d %d %d %d %d\n", dm[0], dm[1], hh, mm, sec, fxNewYearCountdown(dm[0], dm[1], hh, mm, sec));
          }
  } else if (!strcmp(mode, "anim")) {                 // anim NAME secs  -> ASCII frames, 25 fps, 'FRAME' separators
    int id = fxSceneByName(argv[2]);
    fxSceneBegin(id, 12345, 2027);
    for (float t = 0; t < (float)atof(argv[3]); t += 0.04f) { fxClear(); fxSceneDraw(id, t); printf("FRAME\n"); ascii(); }
  }
  return 0;
}
