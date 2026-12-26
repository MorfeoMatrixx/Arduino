#!/usr/bin/env python3
"""Check the display on/off commands of the firmware (dispctl.h) against the simulator (matrix_sim.py):
the C++ unit tests, then the parse of 26 inputs (valid, boundary and garbage) compared line by line,
then the simulator's wake rule (alerts and the button wake an 'off' panel). Exit code 0 = all fine."""
import os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import matrix_sim as m

BIN = os.environ.get("DISPCTLTEST_BIN", "/tmp/dispctltest")
subprocess.run(["g++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-o", BIN, os.path.join(HERE, "dispctltest.cpp")], check=True)
fails = 0
r = subprocess.run([BIN], capture_output=True, text=True)
print("%s C++ unit tests: %d passed, %d failed" % ("PASS" if r.returncode == 0 else "FAIL", r.stdout.count("PASS "), r.stdout.count("FAIL ")))
fails += r.returncode != 0

cpp = subprocess.run([BIN, "parse"], capture_output=True, text=True, check=True).stdout.split("\n")[:-1]
bad = 0
for line in cpp:
    inp, cmd, lv = line.rsplit("|", 2)
    got = m.parse_display_value(inp)
    want = (cmd, None if lv == "-1" else int(lv))
    if got != want:
        bad += 1
        print("   parse mismatch for %r: cpp %s, sim %s" % (inp, want, got))
print("%s parse of %d inputs: C++ == simulator (%d mismatches)" % ("PASS" if not bad else "FAIL", len(cpp), bad))
fails += bool(bad)

# simulator wake rule
c = m.Core(); c.t_now = 0.0
c.display_off = True
checks = [("off, idle -> dark", not c.lit())]
c.alerts.append(("x", 3)); checks.append(("off + pending alert -> lit", c.lit())); c.alerts.clear()
c.state, c.alert_scroll = "SCROLL", True; checks.append(("off + alert on screen -> lit", c.lit())); c.state, c.alert_scroll = "CLOCK", False
checks.append(("off again after the alert -> dark", not c.lit()))
c.press_button(); checks.append(("off + button press -> lit", c.lit())); c.t_now = 9.0; checks.append(("... and dark again after the wake window", not c.lit()))
c.display_off = False; checks.append(("display on -> always lit", c.lit()))
for name, ok in checks:
    print(("PASS " if ok else "FAIL ") + "simulator: " + name)
    fails += not ok
sys.exit(1 if fails else 0)
