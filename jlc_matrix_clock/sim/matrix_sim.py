#!/usr/bin/env python3
"""Desktop mockup of the JLC 40x8 MAX7219 matrix clock (D1 mini firmware preview).

Mirrors the planned firmware behaviour:
  CLOCK (10 s, blinking colon)  ->  SCROLL (day date, temp/hum, pushed messages)  ->  CLOCK ...
  * messages pushed from the web page last N seconds, or until cleared when N is empty;
    each new push restarts the timers of every queued message
  * scroll speed (columns/s) is adjustable from the web page
  * the "button" (GPIO in the real clock) clears all messages
  * message ids: a push with `id` replaces the message with that id (no duplicates) and restarts only its own
    timer; POST /api/clear with `id` removes just that message (same rules as the firmware, msgq.h)
  * urgent: POST /api/text with urgent=1 interrupts the display and scrolls the text `repeat` times (default 3);
    it is stored in the queue only if it also has `secs` or an `id`
  * WiFi down -> time source falls back to RTC, weather is dropped from the scroll
  * brightness: manual level 0..15 or auto (ambient-light slider stands in for the LDR)
  * Christmas theme (effects.py): a string of lights on the bottom row,
    a full-screen scene (tree / sleigh / gift / stars / fireworks) between the clock and the scroll, and a
    countdown in the scroll text. Auto = 8 Dec - 6 Jan; selectable from the web page.

Run:    python3 matrix_sim.py            # GUI + web page on http://localhost:8080
        python3 matrix_sim.py --live     # real Open-Meteo weather for Buenos Aires
        python3 matrix_sim.py --dump     # headless: print ASCII frames (for testing)
        python3 matrix_sim.py --date 2026-12-25      # pretend it is another day (theme/countdown)
        python3 matrix_sim.py --frames sleigh 1,2,3  # headless frames of a scene/clock/scroll
"""
import argparse
import json
import math
import os
import random
import re
import threading
import time
import unicodedata
import urllib.request
from datetime import date, datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse
from zoneinfo import ZoneInfo

import effects
from font5x7 import FONT

W, H = 40, 8                 # 5 x MAX7219 8x8
CHAR_W = 6                   # 5 px glyph + 1 px spacer (as in the sketch)
TICK_MS = 20                 # GUI refresh period
SPEED_DEFAULT = 20           # scroll columns/s (= the sketch's wait of 50 ms)
SPEED_MIN, SPEED_MAX = 7, 50
CLOCK_S = 10.0               # clock phase length (count < 20 half-seconds)
MAX_TEXT = 120               # firmware buffer limit per message
MAX_MSGS = 8                 # queued messages (the oldest is dropped when full)
MAX_ALERTS = 3               # pending urgent alerts
REPEAT_DEFAULT, REPEAT_MAX = 3, 5
ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,16}$")
TZ = ZoneInfo("America/Argentina/Buenos_Aires")   # firmware: configTime("<-03>3", ...)
LAT, LON = -34.61, -58.38

DAYS = ["Dom", "Lun", "Mar", "Mie", "Jue", "Vie", "Sab"]        # from the sketch
MONTHS = ["Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Set", "Oct", "Nov", "Dic"]
WEB_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web")
DATE_OVERRIDE = None         # set by --date to preview the theme on another day


def get_now():
    n = datetime.now(TZ)
    if DATE_OVERRIDE:
        n = n.replace(year=DATE_OVERRIDE.year, month=DATE_OVERRIDE.month, day=DATE_OVERRIDE.day)
    return n


def to_ascii(s):
    """The 5x7 GFX font is ASCII only: strip accents, map the rest to '?'."""
    s = s.replace("¿", "?").replace("¡", "!")
    s = unicodedata.normalize("NFKD", s)
    s = "".join(c for c in s if not unicodedata.combining(c))
    return "".join(c if 32 <= ord(c) < 127 else "?" for c in s)


def round_half_up(x):
    """Same as the firmware's (int)lroundf(): halves round away from zero (Python's round()/.0f round to even)."""
    return int(math.copysign(math.floor(abs(x) + 0.5), x))


def parse_display_value(v):
    """POST /api/brightness value: 'auto' | 'off' | 'on' | '0'..'15' (1-2 digits); anything else is bad (dispctl.h)."""
    if v in ("auto", "off", "on"):
        return v, None
    if 1 <= len(v) <= 2 and v.isascii() and v.isdigit() and int(v) <= 15:
        return "level", int(v)
    return "bad", None


def glyph_cols(ch):
    o = ord(ch) if ord(ch) < 256 else 63
    return [FONT[o * 5 + i] for i in range(5)] + [0]


class Core:
    """All clock state + display logic. Time is injected so tests can fast-forward."""

    def __init__(self, token=None):
        self.lock = threading.RLock()
        self.token = token
        self.messages = []          # {"text": str, "id": str|None, "dur": int|None, "exp": float|None}
        self.alerts = []            # pending urgent alerts: (text, repeat)
        self.alert_scroll = False   # the scroll on screen was started by an alert
        self.repeat_left = 1        # scrolls left of the current text, this one included
        self.speed = SPEED_DEFAULT
        self.pos = 0.0
        self.t_last = None
        self.t_now = time.monotonic()
        self.brightness = "auto"    # "auto" or 0..15
        self.ambient = 60           # 0..100, stands in for the LDR
        self.display_off = False    # panel off (alerts and the button still wake it)
        self.wake_until = 0.0       # the button wakes an "off" panel for a while (the clock scrolls its IP)
        self.wifi_ok = True
        self.ssid = "MyHomeWiFi"
        self.weather = None         # {"temp": float, "hum": float}
        self.state = "CLOCK"
        self.t_state = None
        self.cols = []
        self.fb = [[0] * H for _ in range(W)]
        self.theme = {"mode": "auto", "garland": True, "scenes": True}
        self.rng = random.Random()
        self.scene = None
        self.scene_after = "SCROLL"
        self.scene_idx = 0
        self.pending_scene = None

    # --- drawing primitives (column-major framebuffer, like Max72xxPanel) -------------
    def clear(self):
        self.fb = [[0] * H for _ in range(W)]

    def on(self, x, y):
        if 0 <= x < W and 0 <= y < H:
            self.fb[x][y] = 1

    def is_on(self, x, y):
        return 0 <= x < W and 0 <= y < H and bool(self.fb[x][y])

    def theme_active(self, now):
        m = self.theme["mode"]
        if m == "auto":
            return (now.month == 12 and now.day >= 8) or (now.month == 1 and now.day <= 6)
        return m == "on"

    def draw_text(self, x, text):
        for ch in text:
            for i, col in enumerate(glyph_cols(ch)):
                for y in range(8):                  # row 7 carries the descenders of g j p q y ,
                    if col >> y & 1 and 0 <= x + i < W:
                        self.fb[x + i][y] = 1
            x += CHAR_W

    # --- content ----------------------------------------------------------------------
    def lit(self):
        """Is the panel lit? Off means off, except for urgent alerts and the button (dispctl.h: dispLit)."""
        return (not self.display_off) or bool(self.alerts) or (self.state == "SCROLL" and self.alert_scroll) \
            or self.t_now < self.wake_until

    def press_button(self):
        self.clear_messages()
        self.wake_until = self.t_now + 8.0      # stands in for the CLR flash + IP scroll of the real clock

    def level(self):
        return round(self.ambient * 15 / 100) if self.brightness == "auto" else self.brightness

    def scroll_text(self, now):
        parts = [f"{DAYS[(now.weekday() + 1) % 7]} {now.day:02d}-{MONTHS[now.month - 1]}"]
        if self.theme_active(now):
            parts.append(effects.holiday_text(now))
        if self.wifi_ok and self.weather:
            parts.append(f"{round_half_up(self.weather['temp'])}C {round_half_up(self.weather['hum'])}%")
        parts += [m["text"] for m in self.messages]
        return to_ascii("   ".join(parts))

    def draw_clock(self, now, t):
        half = int((t - self.t_state) / 0.5)
        colon = ":" if half % 4 <= 1 else " "           # same blink as the sketch
        txt = f"{now.hour:02d}{colon}{now.minute:02d}"
        self.clear()
        self.draw_text((W - len(txt) * CHAR_W) // 2, txt)
        if self.theme_active(now) and self.theme["garland"]:
            effects.garland(self, t)

    def begin_scroll(self, t, now):
        self.alert_scroll, self.repeat_left = False, 1
        text = self.scroll_text(now)
        self.cols = [c for ch in text for c in glyph_cols(ch)]
        self.state, self.t_state = "SCROLL", t
        self.pos, self.t_last = 0.0, t

    def begin_scene(self, name, after, t, now):
        self.scene = effects.SCENES[name](self.rng, now)
        self.scene_after = after
        self.state, self.t_state = "SCENE", t

    def request_scene(self, name):
        with self.lock:
            self.pending_scene = name

    def draw_scene(self, t, now):
        el, sc = t - self.t_state, self.scene
        if el >= sc.duration:
            self.scene = None
            if self.scene_after == "SCROLL":
                self.begin_scroll(t, now)
            else:
                self.state, self.t_state = "CLOCK", t
            return
        self.clear()
        sc.draw(self, el)

    # --- one display tick ---------------------------------------------------------------
    def tick(self, t, now):
        with self.lock:
            if self.t_state is None:
                self.t_state = t
            self.t_now = t
            self.prune(t)
            xmas = self.theme_active(now)
            if self.alerts and not (self.state == "SCROLL" and self.alert_scroll):   # urgent: interrupt whatever is showing
                self.start_next_alert(t)
            if self.pending_scene:                      # "try it now" from the web page
                self.begin_scene(self.pending_scene, "CLOCK", t, now)
                self.pending_scene = None
            if self.state == "CLOCK":
                if t - self.t_state >= CLOCK_S:
                    if xmas and self.theme["scenes"]:
                        rot = effects.rotation(now)
                        name = rot[self.scene_idx % len(rot)]
                        self.scene_idx += 1
                        self.begin_scene(name, "SCROLL", t, now)
                    else:
                        self.begin_scroll(t, now)
                else:
                    self.draw_clock(now, t)
            if self.state == "SCENE":
                self.draw_scene(t, now)
            if self.state == "SCROLL":
                self.pos += (t - self.t_last) * self.speed
                self.t_last = t
                step = int(self.pos)
                if step >= len(self.cols) + W:
                    if self.repeat_left > 1:                    # same text again
                        self.repeat_left -= 1
                        self.pos, self.t_last = 0.0, t
                    elif self.alert_scroll and self.alerts:     # next pending alert, without showing the clock
                        self.start_next_alert(t)
                    else:
                        self.alert_scroll = False
                        self.state, self.t_state = "CLOCK", t
                        self.draw_clock(now, t)
                else:
                    self.clear()
                    for x in range(W):
                        k = step - W + x            # text enters from the right edge
                        if 0 <= k < len(self.cols):
                            for y in range(8):
                                self.fb[x][y] = self.cols[k] >> y & 1
                    if xmas and self.theme["garland"]:
                        effects.garland(self, t)

    # --- actions shared by web + button -------------------------------------------------
    def prune(self, t):
        self.messages = [m for m in self.messages if m["exp"] is None or m["exp"] > t]

    def push(self, text, secs, id=None):
        """Queue a message (same rules as msgq.h): id -> replace in place, restart only its own timer;
        anonymous -> append, restart the anonymous timers."""
        text = text.strip()[:MAX_TEXT]
        if not text:
            return False
        with self.lock:
            self.prune(self.t_now)
            msg = None
            if id:
                msg = next((m for m in self.messages if m["id"] == id), None)
            if msg is None:
                if len(self.messages) == MAX_MSGS:              # full: drop the oldest
                    self.messages.pop(0)
                msg = {"text": text, "id": id or None, "dur": secs, "exp": None}
                self.messages.append(msg)
            msg["text"], msg["dur"] = text, secs
            msg["exp"] = None if not secs else self.t_now + secs
            if not id:                                          # anonymous push restarts the anonymous timers
                for m in self.messages:
                    if m["id"] is None and m["dur"]:
                        m["exp"] = self.t_now + m["dur"]
        return True

    def alert(self, text, repeat):
        text = text.strip()[:MAX_TEXT]
        if not text:
            return False
        with self.lock:
            if len(self.alerts) == MAX_ALERTS:                  # full: the oldest pending alert is dropped
                self.alerts.pop(0)
            self.alerts.append((text, repeat))
        return True

    def post_text(self, text, secs, id, urgent, repeat_arg):
        """POST /api/text: returns False for empty text."""
        text = text.strip()[:MAX_TEXT]
        if not text:
            return False
        queue = (not urgent) or bool(secs) or bool(id)          # an urgent message with neither is a one-shot
        repeat = REPEAT_DEFAULT if repeat_arg < 1 else min(repeat_arg, REPEAT_MAX)
        if queue:
            self.push(text, secs, id)
        if urgent:
            self.alert(text, repeat)
        return True

    def start_next_alert(self, t):
        text, rep = self.alerts.pop(0)
        self.cols = [c for ch in to_ascii(text) for c in glyph_cols(ch)]
        self.state, self.t_state = "SCROLL", t
        self.pos, self.t_last = 0.0, t
        self.repeat_left, self.alert_scroll = rep, True

    def clear_messages(self, id=None):
        """No id: clear everything (also pending alerts). With id: remove that message; True if it existed."""
        with self.lock:
            if id is None:
                self.messages.clear()
                self.alerts.clear()
                return True
            n = len(self.messages)
            self.messages = [m for m in self.messages if m["id"] != id]
            return len(self.messages) != n

    def status(self, now):
        with self.lock:
            return {
                "time": now.strftime("%H:%M:%S"),
                "time_source": "NTP" if self.wifi_ok else "RTC (sin WiFi)",
                "wifi": self.wifi_ok, "ssid": self.ssid,
                "state": "ALERT" if (self.state == "SCROLL" and self.alert_scroll) else self.state, "brightness": self.brightness,
                "display": "off" if self.display_off else "on", "lit": self.lit(), "speed": self.speed,
                "weather": self.weather,
                "theme": dict(self.theme, active=self.theme_active(now)),
                "scene": self.scene.name if self.scene else None,
                "alerts": len(self.alerts),
                "messages": [{"text": m["text"], "id": m["id"],
                              "left": None if m["exp"] is None else max(0, math.ceil(m["exp"] - self.t_now))}
                             for m in self.messages],
            }


# --- weather ----------------------------------------------------------------------------
def weather_worker(core, live):
    temp, hum = 24.0, 62.0
    while True:
        if live:
            try:
                url = ("https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
                       "&current=temperature_2m,relative_humidity_2m" % (LAT, LON))
                cur = json.load(urllib.request.urlopen(url, timeout=10))["current"]
                temp, hum = cur["temperature_2m"], cur["relative_humidity_2m"]
            except Exception as e:                      # keep the last value, like the firmware will
                print("weather fetch failed:", e)
        else:
            temp += random.uniform(-0.4, 0.4)
            hum = min(95, max(25, hum + random.uniform(-1.5, 1.5)))
        with core.lock:
            core.weather = {"temp": temp, "hum": hum}
        time.sleep(1800 if live else 20)                # firmware: every 30 min


# --- web server (same endpoints as the ESP8266WebServer will expose) --------------------
def make_handler(core):
    class H_(BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            print("web:", self.command, self.path)

        def reply(self, code, body, ctype="application/json"):
            data = body.encode() if isinstance(body, str) else body
            self.send_response(code)
            self.send_header("Content-Type", ctype + "; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def authed(self):
            return not core.token or self.headers.get("X-Token") == core.token

        def do_GET(self):
            path = urlparse(self.path).path
            if path == "/":
                with open(os.path.join(WEB_DIR, "index.html"), "rb") as f:
                    self.reply(200, f.read(), "text/html")
            elif path == "/api/status":
                self.reply(200, json.dumps(core.status(get_now())))
            else:
                self.reply(404, "{}")

        def do_POST(self):
            if not self.authed():
                return self.reply(401, '{"error":"token"}')
            n = int(self.headers.get("Content-Length") or 0)
            form = {k: v[0] for k, v in parse_qs(self.rfile.read(n).decode()).items()}
            path = urlparse(self.path).path
            if path == "/api/text":
                mid = form.get("id", "")
                if mid and not ID_RE.match(mid):
                    return self.reply(400, "{}")
                secs = min(int(form["secs"]), 86400) if form.get("secs", "").isdigit() and int(form["secs"]) > 0 else None
                rep = form.get("repeat", "")
                ok = core.post_text(form.get("text", ""), secs, mid or None, form.get("urgent") == "1",
                                    int(rep) if rep.lstrip("-").isdigit() else 0)
                self.reply(200 if ok else 400, "{}")
            elif path == "/api/clear":
                mid = form.get("id", "")
                if mid and not ID_RE.match(mid):
                    return self.reply(400, "{}")
                core.clear_messages(mid or None)
                self.reply(200, "{}")
            elif path == "/api/brightness":
                cmd, lvl = parse_display_value(form.get("value", ""))
                if cmd == "bad":
                    return self.reply(400, "{}")
                if cmd == "auto":
                    core.brightness, core.display_off = "auto", False
                elif cmd == "level":
                    core.brightness, core.display_off = lvl, False
                else:
                    core.display_off = cmd == "off"
                self.reply(200, "{}")
            elif path == "/api/theme":
                if form.get("mode") in ("auto", "on", "off"):
                    core.theme["mode"] = form["mode"]
                for k in ("garland", "scenes"):
                    if k in form:
                        core.theme[k] = form[k] == "1"
                self.reply(200, "{}")
            elif path == "/api/scene":
                if form.get("name") not in effects.SCENES:
                    return self.reply(400, "{}")
                core.request_scene(form["name"])
                self.reply(200, "{}")
            elif path == "/api/speed":
                v = form.get("value", "")
                if not (v.isdigit() and SPEED_MIN <= int(v) <= SPEED_MAX):
                    return self.reply(400, "{}")
                core.speed = int(v)
                self.reply(200, "{}")
            elif path == "/api/wifi":
                core.ssid = form.get("ssid", core.ssid) or core.ssid   # firmware: save to LittleFS, reconnect
                print("web: would store SSID %r and reconnect" % core.ssid)
                self.reply(200, "{}")
            else:
                self.reply(404, "{}")

    return H_


# --- GUI --------------------------------------------------------------------------------
def run_gui(core, port):
    import tkinter as tk

    px = 22
    root = tk.Tk()
    root.title("JLC Matrix Clock - simulator")
    canvas = tk.Canvas(root, width=W * px + 20, height=H * px + 20, bg="#050505", highlightthickness=0)
    canvas.pack(padx=10, pady=10)
    dots = [[canvas.create_oval(10 + x * px + 2, 10 + y * px + 2, 10 + (x + 1) * px - 2, 10 + (y + 1) * px - 2,
                                fill="#1a0808", outline="") for y in range(H)] for x in range(W)]
    drawn = {}

    ctl = tk.Frame(root)
    ctl.pack(fill="x", padx=10)
    amb = tk.Scale(ctl, from_=0, to=100, orient="horizontal", label="Ambient light (LDR)", length=220,
                   command=lambda v: setattr(core, "ambient", int(v)))
    amb.set(core.ambient)
    amb.pack(side="left")
    tk.Button(ctl, text="Clear msgs  [c]  (GPIO button)", command=core.press_button).pack(side="left", padx=8)
    wifi_var = tk.BooleanVar(value=True)
    tk.Checkbutton(ctl, text="WiFi up  [w]", variable=wifi_var,
                   command=lambda: setattr(core, "wifi_ok", wifi_var.get())).pack(side="left")
    info = tk.Label(root, justify="left", font=("monospace", 10), anchor="w")
    info.pack(fill="x", padx=10, pady=6)
    tk.Label(root, text="Web page: http://localhost:%d" % port, fg="#06c").pack(pady=(0, 8))

    root.bind("<c>", lambda e: core.press_button())
    root.bind("<w>", lambda e: (wifi_var.set(not wifi_var.get()), setattr(core, "wifi_ok", wifi_var.get())))

    def loop():
        now = get_now()
        core.tick(time.monotonic(), now)
        k = 0.15 + 0.85 * core.level() / 15
        on = "#%02x%02x%02x" % (int(255 * k), int(45 * k), int(40 * k))
        lit = core.lit()
        with core.lock:
            for x in range(W):
                for y in range(H):
                    c = on if (core.fb[x][y] and lit) else "#1a0808"
                    if drawn.get((x, y)) != c:
                        canvas.itemconfig(dots[x][y], fill=c)
                        drawn[(x, y)] = c
            s = core.status(now)
        msgs = "; ".join("%s [%s]" % (m["text"], "%ss" % m["left"] if m["left"] is not None else "inf") for m in s["messages"])
        w = "%.1fC %.0f%%" % (s["weather"]["temp"], s["weather"]["hum"]) if s["weather"] else "n/a"
        info.config(text="state=%s%s  time=%s (%s)  level=%d (%s)\nweather=%s\nqueue: %s"
                    % (s["state"], ("/" + s["scene"]) if s["scene"] else "", s["time"], s["time_source"], core.level(), s["brightness"], w, msgs or "-"))
        root.after(TICK_MS, loop)

    loop()
    root.mainloop()


# --- headless test mode ---------------------------------------------------------------------
def run_dump(core):
    def show(t, label):
        print("--- t=%.2fs %s state=%s" % (t, label, core.state))
        for y in range(H):
            print("".join("#" if core.fb[x][y] else "." for x in range(W)))

    now = datetime(2026, 12, 20, 21, 5, 0, tzinfo=TZ)     # a Sunday -> "Dom"
    core.weather = {"temp": 24.3, "hum": 61.0}
    core.t_now = 0.0
    core.push("Hola Mundo ñandú", None)
    core.push("12 segundos", 12)
    t = 0.0
    shots = {0.25: "clock, colon on", 1.25: "clock, colon off"}
    while t < 60:
        core.tick(t, now)
        for st, lbl in list(shots.items()):
            if t >= st:
                show(t, lbl)
                del shots[st]
        if core.state == "SCROLL" and "scroll" not in shots and not hasattr(run_dump, "s"):
            run_dump.s = [t + 1.0, t + 2.5]
        if hasattr(run_dump, "s") and run_dump.s and t >= run_dump.s[0]:
            show(t, "scrolling"); run_dump.s.pop(0)
        t += 0.05
        if int(t * 20) % 20000 == 0 and t > 59:
            break
    print("after one full cycle, queue:", core.messages, "(the 12 s message expired)")


def run_frames(core, name, times, now):
    """Print ASCII frames of a scene / 'clock' / 'scroll' at the given seconds (seeded, repeatable)."""
    core.theme["mode"] = "on"
    core.rng = random.Random(7)
    if name in effects.SCENES:
        core.request_scene(name)
    elif name == "scroll":
        core.theme["scenes"] = False
        core.t_state = -100.0                      # skip the clock phase
    t, todo = 0.0, sorted(times)
    while todo:
        core.tick(t, now)
        if t >= todo[0]:
            print("--- %s t=%.2fs state=%s" % (name, t, core.state))
            for y in range(H):
                print("".join("#" if core.fb[x][y] else "." for x in range(W)))
            todo.pop(0)
        t += 0.05


def render_frames(name, secs, now, step=0.04, px=14):
    """Frames (PIL images, red LEDs) of a scene / 'clock' / 'scroll' - same logic as the live window."""
    from PIL import Image, ImageDraw
    core = Core()
    core.weather = {"temp": 24.3, "hum": 61.0}
    core.theme["mode"] = "on"
    core.rng = random.Random(7)
    if name in effects.SCENES:
        core.request_scene(name)
    elif name == "scroll":
        core.theme["scenes"] = False
        core.t_state = -100.0
    frames, t = [], 0.0
    while t < secs:
        core.tick(t, now)
        img = Image.new("RGB", (W * px + 8, H * px + 8), (5, 5, 5))
        d = ImageDraw.Draw(img)
        for x in range(W):
            for y in range(H):
                col = (255, 50, 40) if core.fb[x][y] else (38, 12, 12)
                d.ellipse((4 + x * px + 2, 4 + y * px + 2, 4 + (x + 1) * px - 3, 4 + (y + 1) * px - 3), fill=col)
        frames.append(img)
        t += step
    return frames


def run_gif(names, out, secs, now):
    """Render one or more effects (stacked, in sync) to a looping GIF. Needs Pillow."""
    from PIL import Image
    seqs = [render_frames(n, secs, now) for n in names]
    w, h = seqs[0][0].size
    frames = []
    for i in range(len(seqs[0])):
        sheet = Image.new("RGB", (w, len(seqs) * (h + 4) - 4), (40, 40, 40))
        for k, sq in enumerate(seqs):
            sheet.paste(sq[i], (0, k * (h + 4)))
        frames.append(sheet)
    frames[0].save(out, save_all=True, append_images=frames[1:], duration=40, loop=0)
    print("wrote", out, len(frames), "frames")


def main():
    global DATE_OVERRIDE
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--live", action="store_true", help="fetch real weather from Open-Meteo")
    ap.add_argument("--token", help="require this X-Token on POST requests")
    ap.add_argument("--dump", action="store_true", help="headless ASCII frames, no GUI/web")
    ap.add_argument("--date", help="pretend today is YYYY-MM-DD (Christmas theme / countdown)")
    ap.add_argument("--frames", nargs=2, metavar=("NAME", "SECONDS"),
                    help="headless frames of tree|sleigh|gift|stars|fireworks|clock|scroll at comma-separated seconds")
    ap.add_argument("--gif", nargs=3, metavar=("NAME", "OUT.gif", "SECONDS"), help="render effect(s) to a GIF; NAME may be a comma list, stacked in sync")
    args = ap.parse_args()
    if args.date:
        DATE_OVERRIDE = date.fromisoformat(args.date)

    core = Core(args.token)
    if args.gif:
        return run_gif(args.gif[0].split(","), args.gif[1], float(args.gif[2]), get_now())
    if args.frames:
        core.weather = {"temp": 24.3, "hum": 61.0}
        return run_frames(core, args.frames[0], [float(x) for x in args.frames[1].split(",")], get_now())
    if args.dump:
        return run_dump(core)
    threading.Thread(target=weather_worker, args=(core, args.live), daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", args.port), make_handler(core))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    print("web page: http://localhost:%d" % args.port)
    run_gui(core, args.port)


if __name__ == "__main__":
    main()
