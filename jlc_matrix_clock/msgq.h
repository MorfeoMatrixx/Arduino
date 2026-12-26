// msgq.h - pushed-message queue, message ids and the urgent-alert queue.
// Pure C++ with fixed buffers (no Arduino String: no heap churn) so it also builds on a PC:
// sim/msgqtest.cpp unit-tests it and sim/msgq_check.py compares it with the simulator.
//
// Rules (all new behaviour is opt-in; a push without `id` / `urgent` behaves exactly as before):
//  * a message has optional `secs`: timed (expires after secs) or "until cleared" (secs = 0)
//  * anonymous push (no id): appended; restarts the timers of the ANONYMOUS timed messages (the old rule)
//  * id push: replaces the text of the message with that id in place (no duplicate) or appends it; restarts
//    only ITS OWN timer, so refreshing one status message never keeps the others alive
//  * queue full: an append drops the oldest message (replacing an existing id never drops anything)
//  * urgent push: the text is also shown right away (AlertQ); it is stored in the queue only if it also has
//    `secs` or an `id`, so a doorbell is a one-shot and never stays on the display by accident
#pragma once
#include <stdint.h>
#include <string.h>

constexpr int MQ_MAX = 8;            // queued messages
constexpr int MQ_TEXT = 120;         // characters per message
constexpr int MQ_ID = 16;            // characters per id
constexpr int AQ_MAX = 3;            // pending urgent alerts
constexpr int AQ_REPEAT_DEFAULT = 3, AQ_REPEAT_MAX = 5;

struct MqMsg {
  char text[MQ_TEXT + 1];
  char id[MQ_ID + 1];                // "" = anonymous
  uint32_t durMs, expMs;
  bool timed;
};

struct MsgQueue {
  MqMsg m[MQ_MAX];
  int n = 0;

  // 1..16 characters from [A-Za-z0-9_-]
  static bool validId(const char *id) {
    size_t len = strlen(id);
    if (len < 1 || len > MQ_ID) return false;
    for (size_t i = 0; i < len; i++) {
      char c = id[i];
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
  }

  void prune(uint32_t now) {                                     // drop expired messages (wrap-safe)
    int j = 0;
    for (int i = 0; i < n; i++)
      if (!m[i].timed || (int32_t)(m[i].expMs - now) > 0) {
        if (j != i) m[j] = m[i];
        j++;
      }
    n = j;
  }

  void clear() { n = 0; }

  bool clearId(const char *id) {                                 // true if a message with this id existed
    if (!id || !id[0]) return false;                             // "" would match every anonymous message
    for (int i = 0; i < n; i++)
      if (!strcmp(m[i].id, id)) {
        for (int j = i + 1; j < n; j++) m[j - 1] = m[j];
        n--;
        return true;
      }
    return false;
  }

  // text must be non-empty (the caller folds and trims it); id may be "" or nullptr
  void push(const char *text, const char *id, uint32_t secs, uint32_t now) {
    prune(now);
    bool hasId = id && id[0];
    int slot = -1;
    if (hasId)
      for (int i = 0; i < n; i++)
        if (!strcmp(m[i].id, id)) { slot = i; break; }
    if (slot < 0) {
      if (n == MQ_MAX) {                                         // full: drop the oldest
        for (int j = 1; j < MQ_MAX; j++) m[j - 1] = m[j];
        n--;
      }
      slot = n++;
    }
    MqMsg &q = m[slot];
    strncpy(q.text, text, MQ_TEXT);
    q.text[MQ_TEXT] = 0;
    strncpy(q.id, hasId ? id : "", MQ_ID);
    q.id[MQ_ID] = 0;
    q.timed = secs > 0;
    q.durMs = secs * 1000UL;
    q.expMs = now + q.durMs;
    if (!hasId)                                                  // anonymous push: restart the anonymous timers (old rule)
      for (int i = 0; i < n; i++)
        if (!m[i].id[0] && m[i].timed) m[i].expMs = now + m[i].durMs;
  }

  uint32_t leftSec(int i, uint32_t now) const { return (m[i].expMs - now + 999) / 1000; }   // timed messages only
};

// --- urgent alerts: pending texts waiting to be scrolled `repeat` times each -----------------------------
struct AlertQ {
  char text[AQ_MAX][MQ_TEXT + 1];
  int rep[AQ_MAX];
  int n = 0;

  void push(const char *t, int repeat) {
    if (n == AQ_MAX) {                                           // full: the oldest pending alert is dropped
      for (int j = 1; j < AQ_MAX; j++) { memcpy(text[j - 1], text[j], MQ_TEXT + 1); rep[j - 1] = rep[j]; }
      n--;
    }
    strncpy(text[n], t, MQ_TEXT);
    text[n][MQ_TEXT] = 0;
    rep[n] = repeat;
    n++;
  }

  bool pop(char *out, int &repeat) {                             // oldest first; out needs MQ_TEXT + 1 bytes
    if (!n) return false;
    memcpy(out, text[0], MQ_TEXT + 1);
    repeat = rep[0];
    for (int j = 1; j < n; j++) { memcpy(text[j - 1], text[j], MQ_TEXT + 1); rep[j - 1] = rep[j]; }
    n--;
    return true;
  }

  void clear() { n = 0; }
};

// What a POST /api/text does, from its optional parameters.
struct MqPlan { bool queue, alert; int repeat; };
static inline MqPlan mqPlan(bool urgent, bool hasSecs, bool hasId, int repeatArg) {
  MqPlan p;
  p.alert = urgent;
  p.queue = !urgent || hasSecs || hasId;                         // an urgent message with neither is a one-shot
  p.repeat = !urgent ? 0 : (repeatArg < 1 ? AQ_REPEAT_DEFAULT : (repeatArg > AQ_REPEAT_MAX ? AQ_REPEAT_MAX : repeatArg));
  return p;
}
