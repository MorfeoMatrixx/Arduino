"""Christmas effects for the 40x8 monochrome matrix (simulator only for now).

Persistent layer (drawn over the clock / scroll):
  * garland  - a "string of lights" chase on the bottom row (only lights pixels that are empty,
               because lowercase descenders use that row)
Scenes (full-screen, one per cycle between the clock and the scroll):
  * tree     - three trees with blinking ornaments and a twinkling star
  * sleigh   - Santa's sleigh pulled by two reindeer (Rudolph's nose blinks), sparkle trail
  * gift     - a gift box with a pulsing bow and sparkle bursts
  * stars    - twinkling sky, a pulsing star of Bethlehem, shooting stars
  * fireworks - rockets and bursts, a finale, then the new year number
Every drawing function works on any object `c` with on(x, y) / is_on(x, y) and the fb column list.
"""
import math
from datetime import date

W, H = 40, 8
ORDER = ["tree", "sleigh", "gift", "stars", "fireworks"]


def rotation(now):
    """Scenes in the automatic rotation today: fireworks only from 1 Jan to 6 Jan."""
    new_year = now.month == 1 and now.day <= 6
    return [n for n in ORDER if n != "fireworks" or new_year]


# --- helpers -------------------------------------------------------------------------------------
def blit(c, sprite, x, y, special=None):
    """Draw an ASCII sprite: '#' on; any other key in `special` maps to a callable(x, y) -> bool."""
    for dy, row in enumerate(sprite):
        for dx, ch in enumerate(row):
            if ch == "#" or (special and ch in special and special[ch](x + dx, y + dy)):
                c.on(x + dx, y + dy)


def garland(c, t, y=H - 1):
    """Marching lights: a dot every 2 px, one third of them dark, the dark ones moving along."""
    step = int(t / 0.35)
    for x in range(0, W, 2):
        if (x // 2) % 3 != step % 3 and not c.is_on(x, y):
            c.on(x, y)


# --- sprites ---------------------------------------------------------------------------------------
TREE = [
    "....*....",
    "...###...",
    "..#o###..",
    "...###...",
    "..##o##..",
    ".#o###o#.",
    "#########",
    "....#....",
]
GIFT = [
    ".##...##.",
    "#..#.#..#",
    ".##.#.##.",
    "#########",
    "####.####",
    "####.####",
    "####.####",
    "#########",
]
STAR_BIG = [
    "...#...",
    "..###..",
    "#######",
    ".#####.",
    "..###..",
    ".##.##.",
    ".#...#.",
]
STAR_SMALL = [
    "...#...",
    "...#...",
    ".#####.",
    "...#...",
    "..#.#..",
]
SLEIGH = [
    "..##...#.....",
    ".####.###....",
    ".####.###...#",
    "#############",
    ".#.........#.",
    "..#########..",
    "#############",
]
REINDEER = [                    # 8 rows; legs (last two rows) alternate between the two frames
    ["....#.#..", "....###..", "....####o", ".#####...", "#######..", "#######..",
     "#.....#..", ".#...#..."],
    ["....#.#..", "....###..", "....####o", ".#####...", "#######..", "#######..",
     ".#...#...", "#.....#.."],
]


# --- scenes ----------------------------------------------------------------------------------------
class TreeScene:
    name, duration = "tree", 8.0

    def __init__(self, rng, now):
        pass

    def draw(self, c, t):
        step = int(t / 0.4)
        for i, x in enumerate((2, 15, 28)):
            blit(c, TREE, x, 0, {
                "o": lambda cx, cy, i=i: (cx + cy + step + i) % 2 == 0,
                "*": lambda cx, cy, i=i: i == 1 or int(t / 0.25 + i) % 2 == 0,
            })


class SleighScene:
    name = "sleigh"
    speed = 14.0
    WIDTH = 38

    def __init__(self, rng, now):
        self.rng, self.sparks, self.next_emit = rng, [], 0.0
        self.duration = (W + self.WIDTH) / self.speed

    def draw(self, c, t):
        x0 = int(-self.WIDTH + t * self.speed)
        bob = 1 if math.sin(t * 4.5) > 0 else 0          # sleigh and team rise and fall a pixel
        leg = int(t / 0.14) % 2
        for x in range(x0 + 13, x0 + 38):                # harness line
            c.on(x, 4 + bob)
        blit(c, SLEIGH, x0, bob)
        blit(c, REINDEER[leg], x0 + 18, bob - 1 if bob else 0)
        blit(c, REINDEER[1 - leg], x0 + 29, bob - 1 if bob else 0,
             {"o": lambda cx, cy: int(t / 0.3) % 2 == 0})  # Rudolph's nose
        while self.next_emit < t:                         # sparkle trail from the back of the sleigh
            self.sparks.append((x0 - 1, 3 + self.rng.randint(0, 3), self.next_emit))
            self.next_emit += 0.07
        self.sparks = [s for s in self.sparks if t - s[2] < 0.8]
        for sx, sy, born in self.sparks:
            age = t - born
            if int(age * 12) % 2 == 0:
                c.on(int(sx - age * 4), int(sy + age * 3))


class GiftScene:
    name, duration = "gift", 7.0

    def __init__(self, rng, now):
        pass

    def draw(self, c, t):
        blit(c, GIFT, 15, 0)
        period = 1.6
        for b in range(int(t / period) + 1):              # a burst every 1.6 s from the bow
            age = t - b * period
            if 0 <= age < 1.1:
                for k in range(8):
                    ang = k * math.pi / 4
                    for tail in (0, 1):
                        r = max(0.0, age * 13 - tail * 1.6)
                        x = int(round(19 + math.cos(ang) * r))
                        y = int(round(1.5 + math.sin(ang) * r * 0.55))
                        if not c.is_on(x, y) and 0 <= x < W and 0 <= y < H and (age * 14) % 2 < 1.6:
                            c.on(x, y)


class StarsScene:
    name, duration = "stars", 8.0

    def __init__(self, rng, now):
        self.stars = []
        while len(self.stars) < 12:                       # twinkle sites, away from the big star
            x, y = rng.randint(0, W - 1), rng.randint(0, H - 1)
            if not 12 <= x <= 26:
                self.stars.append((x, y, rng.uniform(0.6, 1.6), rng.uniform(0, 6.28)))
        self.shots = [(rng.randint(0, 16), 2.0 + 2.6 * k) for k in range(3)]

    def draw(self, c, t):
        big = int(t / 0.5) % 2 == 0
        blit(c, STAR_BIG if big else STAR_SMALL, 16, 0 if big else 1)
        for x, y, f, ph in self.stars:
            v = math.sin(t * f * 3 + ph)
            if v > 0.55:
                c.on(x, y)
                if v > 0.93:                              # brief '+' flare
                    for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                        if 0 <= x + dx < W and 0 <= y + dy < H:
                            c.on(x + dx, y + dy)
        for sx, t0 in self.shots:                         # shooting stars
            age = t - t0
            if 0 <= age < 1.6:
                hx, hy = sx + age * 16, age * 6.5
                for k in range(4):
                    c.on(int(hx - k * 1.0), int(hy - k * 0.4))


class FireworksScene:
    """Rockets rise from the bottom and burst into two-ring sprays that fall under gravity;
    a finale of four bursts is followed by the new-year number."""
    name, duration = "fireworks", 10.0
    RISE = 0.7                                          # seconds from launch to burst
    LIFE = 1.5                                          # seconds a burst stays alive
    TEXT_AT = 7.4

    def __init__(self, rng, now):
        self.year = str(now.year + 1 if now.month == 12 else now.year)
        shows = [(0.2, 10), (0.9, 28), (1.7, 19), (2.5, 6), (3.1, 33), (3.9, 14), (4.6, 26),   # opening
                 (5.4, 6), (5.55, 33), (5.7, 14), (5.85, 26)]                                    # finale
        self.bursts = []
        for t0, x in shows:
            parts = [(k * 2 * math.pi / 12 + rng.uniform(-0.1, 0.1), rng.uniform(9.0, 12.0)) for k in range(12)]
            parts += [(k * 2 * math.pi / 8 + 0.4 + rng.uniform(-0.1, 0.1), rng.uniform(4.0, 6.0)) for k in range(8)]
            self.bursts.append({"t0": t0, "x": x + rng.randint(-2, 2), "peak": rng.randint(1, 3), "parts": parts})

    def draw(self, c, t):
        for b in self.bursts:
            age = t - b["t0"]
            if age < 0:
                continue
            if age < self.RISE:                          # rocket + flickering tail
                y = int(round(7 - (7 - b["peak"]) * (age / self.RISE)))
                c.on(b["x"], y)
                if int(age * 30) % 2 == 0:
                    c.on(b["x"], y + 1)
                continue
            a = age - self.RISE                          # seconds since the burst
            if a < 0.14:                                 # flash
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        c.on(b["x"] + dx, b["peak"] + dy)
            if a < self.LIFE:
                dying = a / self.LIFE > 0.75
                for ang, v in b["parts"]:
                    if dying and int(a * 24) % 2:        # sparks flicker as they die
                        continue
                    for lag in (0.0, 0.07):              # head + a trailing pixel
                        aa = a - lag
                        if aa >= 0:
                            c.on(int(round(b["x"] + math.cos(ang) * v * aa)),
                                 int(round(b["peak"] + math.sin(ang) * v * 0.55 * aa + 3.5 * aa * aa)))
        if t >= self.TEXT_AT:
            tx = (W - (len(self.year) * 6 - 1)) // 2
            if int((t - self.TEXT_AT) / 0.35) % 6 != 5:  # steady, with a short blink
                c.draw_text(tx, self.year)


SCENES = {"tree": TreeScene, "sleigh": SleighScene, "gift": GiftScene, "stars": StarsScene,
          "fireworks": FireworksScene}


# --- holiday text (Argentina) ----------------------------------------------------------------------
def holiday_text(now):
    d, y = now.date(), now.year
    if d == date(y, 12, 24):
        return "Hoy es Nochebuena!"
    if d == date(y, 12, 25):
        return "Feliz Navidad!"
    if d == date(y, 12, 31):
        return "Feliz %d!" % (y + 1)
    if d == date(y, 1, 1):
        return "Feliz %d!" % y
    if d == date(y, 1, 6):
        return "Feliz Dia de Reyes!"
    if d.month == 1 and d.day < 6:
        n = 6 - d.day
        return "Falta 1 dia para Reyes" if n == 1 else "Faltan %d dias para Reyes" % n
    if d.month == 12 and d.day > 25:
        n = (date(y + 1, 1, 1) - d).days
        return "Falta 1 dia para %d" % (y + 1) if n == 1 else "Faltan %d dias para %d" % (n, y + 1)
    xmas = date(y, 12, 25) if d <= date(y, 12, 25) else date(y + 1, 12, 25)
    n = (xmas - d).days
    return "Falta 1 dia para Navidad" if n == 1 else "Faltan %d dias para Navidad" % n
