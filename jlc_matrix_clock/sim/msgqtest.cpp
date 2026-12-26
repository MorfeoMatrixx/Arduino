// PC-side tests for ../msgq.h (built and run by sim/msgq_check.py; not part of the firmware).
//   msgqtest            -> unit tests
//   msgqtest scenario   -> reads operations on stdin and prints the queue after each 'Q' (compared with the simulator)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../msgq.h"

static int fails = 0;
#define CHECK(name, cond) do { bool ok_ = (cond); printf("%s %s\n", ok_ ? "PASS" : "FAIL", name); fails += !ok_; } while (0)

static int idx(const MsgQueue &q, const char *text) {            // position of a message by text, -1 if absent
  for (int i = 0; i < q.n; i++) if (!strcmp(q.m[i].text, text)) return i;
  return -1;
}

static int scenario() {
  MsgQueue q;
  uint32_t now = 0;
  char line[512];
  while (fgets(line, sizeof line, stdin)) {
    char op = line[0];
    if (op == 'T') now = (uint32_t)strtoul(line + 2, nullptr, 10);
    else if (op == 'A') now += (uint32_t)strtoul(line + 2, nullptr, 10);
    else if (op == 'C') q.clear();
    else if (op == 'X') { char id[64]; sscanf(line + 2, "%63s", id); q.clearId(id); }
    else if (op == 'P') {                                       // P <secs> <id|-> <text>
      unsigned secs; char id[64], text[256];
      if (sscanf(line + 2, "%u %63s %255s", &secs, id, text) == 3) q.push(text, strcmp(id, "-") ? id : "", secs, now);
    } else if (op == 'Q') {
      q.prune(now);
      printf("n=%d", q.n);
      for (int i = 0; i < q.n; i++) {
        if (q.m[i].timed) printf(" %s|%s|%u", q.m[i].text, q.m[i].id, (unsigned)q.leftSec(i, now));
        else printf(" %s|%s|-", q.m[i].text, q.m[i].id);
      }
      printf("\n");
    }
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "scenario")) return scenario();
  if (argc > 1 && !strcmp(argv[1], "plan")) {                    // every combination of the urgent decision table
    int reps[] = {-1, 0, 1, 3, 5, 9};
    for (int urgent = 0; urgent < 2; urgent++)
      for (int hs = 0; hs < 2; hs++)
        for (int hi = 0; hi < 2; hi++)
          for (int r : reps) {
            MqPlan p = mqPlan(urgent, hs, hi, r);
            printf("%d %d %d %d -> %d %d %d\n", urgent, hs, hi, r, p.queue, p.alert, p.repeat);
          }
    return 0;
  }

  // --- anonymous messages: exactly the old behaviour ---
  { MsgQueue q;
    q.push("hello", "", 0, 1000);
    CHECK("anonymous push without secs stays until cleared", q.n == 1 && !q.m[0].timed);
    q.prune(1000 + 86400000UL);
    CHECK("  ... and never expires", q.n == 1);
    q.push("timed", "", 10, 5000);
    CHECK("timed message left = 10 s right after the push", q.leftSec(1, 5000) == 10);
    q.prune(5000 + 9999);
    CHECK("  ... still alive 9.999 s later", idx(q, "timed") >= 0);
    q.prune(5000 + 10000);
    CHECK("  ... gone at exactly 10 s", idx(q, "timed") < 0 && idx(q, "hello") == 0);
  }
  { MsgQueue q;
    q.push("a", "", 10, 0);
    q.push("b", "", 10, 6000);                                   // 6 s later: a would have 4 s left
    CHECK("a new anonymous push restarts the other anonymous timers", q.leftSec(0, 6000) == 10 && q.leftSec(1, 6000) == 10);
  }
  { MsgQueue q;
    q.push("x", "", 5, 0);
    q.push("y", "", 5, 0);
    q.clear();
    CHECK("clear() removes everything", q.n == 0);
  }
  { MsgQueue q;                                                  // overflow
    char t[8];
    for (int i = 0; i < MQ_MAX; i++) { snprintf(t, sizeof t, "m%d", i); q.push(t, "", 0, 0); }
    CHECK("queue holds MQ_MAX messages", q.n == MQ_MAX);
    q.push("new", "", 0, 0);
    CHECK("a 9th push drops the oldest and keeps MQ_MAX", q.n == MQ_MAX && idx(q, "m0") < 0 && idx(q, "m1") == 0 && idx(q, "new") == MQ_MAX - 1);
  }
  { MsgQueue q;                                                  // truncation
    char longt[300]; memset(longt, 'x', 299); longt[299] = 0;
    q.push(longt, "", 0, 0);
    CHECK("text longer than 120 is truncated", strlen(q.m[0].text) == (size_t)MQ_TEXT);
  }

  // --- ids ---
  { MsgQueue q;
    q.push("Puerta abierta", "door", 120, 0);
    q.push("Lavarropas listo", "", 0, 0);
    q.push("Puerta abierta (otra vez)", "door", 120, 60000);
    CHECK("same id replaces in place: no duplicate, position kept", q.n == 2 && !strcmp(q.m[0].text, "Puerta abierta (otra vez)") && !strcmp(q.m[0].id, "door"));
    CHECK("  ... and its own timer restarted", q.leftSec(0, 60000) == 120);
    CHECK("  ... the anonymous message is untouched", !q.m[1].timed && !strcmp(q.m[1].text, "Lavarropas listo"));
  }
  { MsgQueue q;                                                  // independence of the two groups
    q.push("anon", "", 100, 0);
    q.push("door", "door", 100, 0);
    q.push("door2", "door", 100, 50000);                         // id push at 50 s
    CHECK("an id push restarts only its own timer (anonymous keeps counting)", q.leftSec(0, 50000) == 50 && q.leftSec(1, 50000) == 100);
    q.push("anon2", "", 100, 70000);                             // anonymous push at 70 s
    CHECK("an anonymous push does not touch id'd timers", q.leftSec(1, 70000) == 80);
    CHECK("  ... but restarts the anonymous ones", q.leftSec(0, 70000) == 100 && q.leftSec(2, 70000) == 100);
  }
  { MsgQueue q;
    q.push("a", "ida", 0, 0);
    q.push("b", "idb", 0, 0);
    q.push("c", "", 0, 0);
    CHECK("clearId removes just that message", q.clearId("idb") && q.n == 2 && idx(q, "b") < 0 && idx(q, "a") == 0 && idx(q, "c") == 1);
    CHECK("clearId of an unknown id is harmless", !q.clearId("nope") && q.n == 2);
    CHECK("clearId(\"\") / nullptr never match the anonymous messages", !q.clearId("") && !q.clearId(nullptr) && q.n == 2 && idx(q, "c") == 1);
  }
  { MsgQueue q;                                                  // replacing an id when the queue is full drops nothing
    char t[8], id[8];
    for (int i = 0; i < MQ_MAX; i++) { snprintf(t, sizeof t, "m%d", i); snprintf(id, sizeof id, "i%d", i); q.push(t, id, 0, 0); }
    q.push("changed", "i3", 0, 0);
    CHECK("replacing an id in a full queue keeps all MQ_MAX messages", q.n == MQ_MAX && !strcmp(q.m[3].text, "changed") && idx(q, "m0") == 0);
    q.push("overflow", "inew", 0, 0);
    CHECK("appending a new id to a full queue drops the oldest", q.n == MQ_MAX && idx(q, "m0") < 0 && idx(q, "overflow") == MQ_MAX - 1);
  }
  { MsgQueue q;                                                  // a push can turn a timed message into 'until cleared' and back
    q.push("s", "st", 30, 0);
    q.push("s", "st", 0, 1000);
    CHECK("re-pushing an id without secs makes it 'until cleared'", !q.m[0].timed);
    q.push("s", "st", 20, 2000);
    CHECK("  ... and with secs timed again", q.m[0].timed && q.leftSec(0, 2000) == 20);
  }
  CHECK("id validation: accepts a-z A-Z 0-9 _ -", MsgQueue::validId("door_1") && MsgQueue::validId("A-b_9"));
  CHECK("id validation: rejects empty, spaces, symbols, 17 chars",
        !MsgQueue::validId("") && !MsgQueue::validId("a b") && !MsgQueue::validId("a/b") && !MsgQueue::validId("a=b") &&
        !MsgQueue::validId("12345678901234567") && MsgQueue::validId("1234567890123456"));

  // --- millis() wrap-around ---
  { MsgQueue q;
    uint32_t t0 = 4294967295UL - 3000;                           // 3 s before the 32-bit counter wraps
    q.push("w", "", 10, t0);
    q.prune(t0 + 5000);                                          // wrapped: now is small
    CHECK("timed message survives the millis() wrap (5 s of 10)", q.n == 1 && q.leftSec(0, t0 + 5000) == 5);
    q.prune(t0 + 10000);
    CHECK("  ... and expires on time after the wrap", q.n == 0);
  }

  // --- urgent plan (decision table) ---
  { MqPlan p;
    p = mqPlan(false, false, false, 0); CHECK("plan: plain push -> queued, no alert", p.queue && !p.alert);
    p = mqPlan(false, true, false, 0);  CHECK("plan: secs -> queued, no alert", p.queue && !p.alert);
    p = mqPlan(false, false, true, 0);  CHECK("plan: id -> queued, no alert", p.queue && !p.alert);
    p = mqPlan(true, false, false, 0);  CHECK("plan: urgent alone -> alert only (one-shot), 3 repeats", !p.queue && p.alert && p.repeat == 3);
    p = mqPlan(true, true, false, 0);   CHECK("plan: urgent + secs -> alert and queued", p.queue && p.alert);
    p = mqPlan(true, false, true, 0);   CHECK("plan: urgent + id -> alert and queued", p.queue && p.alert);
    p = mqPlan(true, false, false, 1);  CHECK("plan: repeat=1 honoured", p.repeat == 1);
    p = mqPlan(true, false, false, 5);  CHECK("plan: repeat=5 honoured", p.repeat == 5);
    p = mqPlan(true, false, false, 99); CHECK("plan: repeat above 5 clamped to 5", p.repeat == 5);
    p = mqPlan(true, false, false, -2); CHECK("plan: repeat below 1 falls back to the default 3", p.repeat == 3);
    p = mqPlan(false, false, false, 4); CHECK("plan: repeat ignored when not urgent", p.repeat == 0);
  }

  // --- alert queue ---
  { AlertQ a; char out[MQ_TEXT + 1]; int r = 0;
    CHECK("empty alert queue pops nothing", !a.pop(out, r));
    a.push("one", 3); a.push("two", 2);
    CHECK("alerts come out oldest first with their repeat", a.pop(out, r) && !strcmp(out, "one") && r == 3 && a.pop(out, r) && !strcmp(out, "two") && r == 2 && a.n == 0);
    a.push("a", 1); a.push("b", 1); a.push("c", 1); a.push("d", 4);
    CHECK("a 4th pending alert drops the oldest (keeps 3)", a.n == AQ_MAX && a.pop(out, r) && !strcmp(out, "b"));
    a.clear();
    CHECK("alert clear() empties it", a.n == 0);
  }

  printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
  return fails ? 1 : 0;
}
