#!/usr/bin/env python3
"""Check the firmware's fx.h against the Python simulator (effects.py / matrix_sim.py).

  * tree + gift frames, clock text + garland: must match the simulator bit for bit
  * holiday text for every day of 2026-2028: must match
  * sleigh / stars / fireworks use random numbers (different generators): rendered to a GIF to eyeball
Usage: python3 fx_check.py [out.gif]
"""
import os, random, subprocess, sys
from datetime import datetime, timedelta

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import effects, matrix_sim as m

BIN = os.environ.get("FXTEST_BIN", "/tmp/fxtest")
subprocess.run(["g++", "-std=c++17", "-O1", "-o", BIN, os.path.join(HERE, "fxtest.cpp")], check=True)
run = lambda *a: subprocess.run([BIN, *map(str, a)], capture_output=True, text=True, check=True).stdout.split("\n")[:-1]
cols = lambda core: "".join("%02x" % sum(core.fb[x][y] << y for y in range(8)) for x in range(40))
now = datetime(2026, 12, 23, 22, 0, tzinfo=m.TZ)
fails = 0

def check(label, got, want):
    global fails
    ok = got == want
    fails += not ok
    print(("PASS " if ok else "FAIL ") + label)
    if not ok:
        print("   cpp:", got, "\n   py :", want)

for scene in ("tree", "gift"):
    ts = [0.0, 0.3, 1.0, 1.7, 3.3, 5.5, 6.9]
    out = run("scene", scene, *ts)
    for t, got in zip(ts, out):
        core = m.Core(); core.clear()
        effects.SCENES[scene](random.Random(1), now).draw(core, t)
        check("%s t=%.1f" % (scene, t), got, cols(core))

for text, t in (("22:08", 0.4), ("22 08", 1.2), ("07:45", 2.9), ("--:--", 4.1)):
    core = m.Core(); core.clear(); core.draw_text(5, text); effects.garland(core, t)
    check("clock %r + garland t=%.1f" % (text, t), run("clock", text, int(t * 1000))[0], cols(core))

cpp = run("holiday")
d, bad = datetime(2026, 1, 1, 12, tzinfo=m.TZ), 0
for line in cpp:
    want = "%s %s" % (d.strftime("%Y-%m-%d"), effects.holiday_text(d))
    if line != want:
        bad += 1
        if bad <= 5: print("   holiday mismatch:", line, "|", want)
    d += timedelta(days=1)
fails += bool(bad)
print(("PASS " if not bad else "FAIL ") + "holiday text, %d days (2026-2028), %d mismatches" % (len(cpp), bad))

tw, d, badw, on_days = run("theme"), datetime(2026, 1, 1, 12, tzinfo=m.TZ), 0, []
for line in tw:
    day, flag = line.split()
    want = int(m.Core().theme_active(d))
    badw += int(flag) != want
    on_days.append(day[5:]) if flag == "1" and day.startswith("2026") else None
    d += timedelta(days=1)
fails += bool(badw)
print(("PASS " if not badw else "FAIL ") + "auto theme window, %d days: C++ == simulator; 2026 on-days: %s .. %s (%d days)" % (len(tw), on_days[0], on_days[-1], len(on_days)))

rows = [list(map(int, l.split())) for l in run("countdown")]
bad = [r for r in rows if r[5] != ((60 - r[4]) if (r[0], r[1], r[2], r[3]) == (11, 31, 23, 59) and r[4] >= 50 else 0)]
shown = [r[5] for r in rows if (r[0], r[1], r[2], r[3]) == (11, 31, 23, 59) and r[5]]
fails += bool(bad) or shown != list(range(10, 0, -1))
print(("PASS " if not bad and shown == list(range(10, 0, -1)) else "FAIL ") +
      "new-year countdown: %d seconds checked around 4 dates, shows %s only on 31 Dec 23:59:50-59" % (len(rows), shown))

if len(sys.argv) > 1:
    from PIL import Image, ImageDraw
    names = ["tree", "sleigh", "gift", "stars", "fireworks"]
    seqs = []
    for n in names:
        frames, cur = [], None
        for line in run("anim", n, 10 if n == "fireworks" else 8):
            if line == "FRAME": cur = []; frames.append(cur)
            else: cur.append(line)
        seqs.append(frames)
    px, imgs = 14, []
    w, h = 40 * px + 8, 8 * px + 8
    for i in range(min(len(s) for s in seqs)):
        sheet = Image.new("RGB", (w, len(names) * (h + 4) - 4), (40, 40, 40))
        for k, s in enumerate(seqs):
            d = ImageDraw.Draw(sheet); oy = k * (h + 4)
            d.rectangle((0, oy, w, oy + h), fill=(5, 5, 5))
            for y, row in enumerate(s[i]):
                for x, ch in enumerate(row):
                    d.ellipse((4 + x * px + 2, oy + 4 + y * px + 2, 4 + (x + 1) * px - 3, oy + 4 + (y + 1) * px - 3),
                              fill=(255, 50, 40) if ch == "#" else (38, 12, 12))
        imgs.append(sheet)
    imgs[0].save(sys.argv[1], save_all=True, append_images=imgs[1:], duration=40, loop=0)
    print("wrote", sys.argv[1], len(imgs), "frames")
sys.exit(1 if fails else 0)
