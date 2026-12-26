#!/usr/bin/env python3
"""Check the message queue of the firmware (msgq.h) against the Python simulator (matrix_sim.py).

  1. builds and runs the C++ unit tests (sim/msgqtest.cpp)
  2. replays the same random operations (push with/without id, time passing, clear, clear by id) through
     the C++ queue and the simulator and compares the whole queue after every step
  3. compares the urgent decision table (queue? alert? repeats?) for every combination of parameters
Usage: python3 msgq_check.py        (exit code 0 = everything matches)
"""
import os, random, subprocess, sys, math

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import matrix_sim as m

BIN = os.environ.get("MSGQTEST_BIN", "/tmp/msgqtest")
subprocess.run(["g++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-o", BIN, os.path.join(HERE, "msgqtest.cpp")], check=True)
fails = 0

# 1. unit tests
r = subprocess.run([BIN], capture_output=True, text=True)
n_pass, n_fail = r.stdout.count("PASS "), r.stdout.count("FAIL ")
print("%s C++ unit tests: %d passed, %d failed" % ("PASS" if r.returncode == 0 else "FAIL", n_pass, n_fail))
fails += r.returncode != 0
if r.returncode:
    print(r.stdout)

# 2. random scenarios, C++ vs simulator
def scenario(seed, steps=250):
    rng = random.Random(seed)
    ops, counter = [], 0
    for _ in range(steps):
        k = rng.random()
        if k < 0.55:
            counter += 1
            ops.append(("P", rng.choice([0, 0, 5, 10, 30, 60]), rng.choice(["-", "-", "-", "a", "b", "c", "d"]), "m%d" % counter))
        elif k < 0.85:
            ops.append(("A", rng.choice([500, 1000, 2500, 5000, 10000, 30000])))
        elif k < 0.93:
            ops.append(("X", rng.choice(["a", "b", "c", "d", "zz"])))
        else:
            ops.append(("C",))
    return ops

def run_cpp(ops):
    lines = []
    for op in ops:
        if op[0] == "P": lines.append("P %d %s %s" % op[1:])
        elif op[0] == "A": lines.append("A %d" % op[1])
        elif op[0] == "X": lines.append("X %s" % op[1])
        else: lines.append("C")
        lines.append("Q")
    return subprocess.run([BIN, "scenario"], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True).stdout.split("\n")[:-1]

def run_sim(ops):
    core, now_ms, out = m.Core(), 0, []
    core.t_now = 0.0
    for op in ops:
        if op[0] == "P":
            core.push(op[3], op[1] or None, None if op[2] == "-" else op[2])
        elif op[0] == "A":
            now_ms += op[1]; core.t_now = now_ms / 1000.0
        elif op[0] == "X":
            core.clear_messages(op[1])
        else:
            core.clear_messages()
        core.prune(core.t_now)
        out.append("n=%d" % len(core.messages) + "".join(
            " %s|%s|%s" % (x["text"], x["id"] or "", "-" if x["exp"] is None else math.ceil(x["exp"] - core.t_now))
            for x in core.messages))
    return out

total, bad = 0, 0
for seed in range(20):
    ops = scenario(seed)
    cpp, sim = run_cpp(ops), run_sim(ops)
    for i, (a, b) in enumerate(zip(cpp, sim)):
        total += 1
        if a != b:
            bad += 1
            if bad <= 3: print("   seed %d step %d (%r):\n     cpp: %s\n     sim: %s" % (seed, i, ops[i], a, b))
print("%s queue scenarios: %d steps compared (20 seeds), %d mismatches" % ("PASS" if not bad else "FAIL", total, bad))
fails += bool(bad)

# 3. decision table
cpp = subprocess.run([BIN, "plan"], capture_output=True, text=True, check=True).stdout.split("\n")[:-1]
rows, badp, k = [], 0, 0
for urgent in (0, 1):
    for hs in (0, 1):
        for hi in (0, 1):
            for rep in (-1, 0, 1, 3, 5, 9):
                core = m.Core(); core.t_now = 0.0
                core.post_text("x", 30 if hs else None, "id1" if hi else None, bool(urgent), rep)
                queue, alert = int(len(core.messages) > 0), int(len(core.alerts) > 0)
                repeat = core.alerts[0][1] if core.alerts else (0 if not urgent else None)
                want = "%d %d %d %d -> %d %d %d" % (urgent, hs, hi, rep, queue, alert, repeat or 0)
                if cpp[k] != want:
                    badp += 1
                    print("   plan mismatch: cpp '%s' | sim '%s'" % (cpp[k], want))
                k += 1
print("%s urgent decision table: %d combinations, %d mismatches" % ("PASS" if not badp else "FAIL", k, badp))
fails += bool(badp)
sys.exit(1 if fails else 0)
