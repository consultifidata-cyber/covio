// station_logic.h -- THE MACHINE STATION, AS A PURE MACHINE.
//
// A line-for-line port of the platform's certified reference,
// covio/src/lib/devices/station/station-logic.ts (Machine Station Part 2 §D,
// §K, §V; Part 3 §AD). One call per second, the clock passed in, nothing
// Arduino: it is host-tested in test/native_cpp/test_station_parity.cpp
// against vectors GENERATED from that TypeScript, step by step. A difference
// between this file and those vectors is a difference between the board and
// the product, and the test fails.
//
// What the board knows: card CLASSES (A action, P person, Q quiet, C
// commissioning) and opaque NUMBERS. It never knows what an action means, a
// team, a person's name or an escalation step, and it never takes a sound
// command from the cloud. Sound is bounded HERE (the CAP_* announcements, or
// SIREN_CEILING_S of sound per stop for a body with alert patterns, D-292)
// whatever a config says, and again in the output driver (station_io.h).
//
// ⚠ This is logic. Light and sound here are values. Nothing about the real
// expander's reset state, the sounder's current or the light's wiring is
// proven by this file or its tests -- BENCH VERIFICATION REQUIRED.
#pragma once

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace station {

// ---- event and verdict catalogue (Part 2 §D; protocol.ts) -------------------
enum : uint8_t {
  EV_ARMED = 1,
  EV_ALERT_STARTED = 2,
  EV_SOUND_PLAYED = 3,
  EV_ANNOUNCEMENTS_EXHAUSTED = 4,
  EV_CARD_TAPPED = 5,
  EV_QUIET_STARTED = 6,
  EV_QUIET_ENDED = 7,
  EV_READER_LOST = 8,
  EV_READER_BACK = 9,
  EV_CONFIG_APPLIED = 10,
  EV_CONFIG_REJECTED = 11,
  EV_STATION_FAULT = 12,
  EV_SELF_TEST = 13,
  EV_RUNNING = 14,
};
enum : uint8_t {
  TV_ACTION = 1,
  TV_PERSON = 2,
  TV_QUIET = 3,
  TV_COMMISSIONING = 4,
  TV_UNKNOWN = 5,
  TV_NO_SITUATION = 6,
  TV_ATTENDING = 7,
};

// ---- firmware hard caps (Part 2 §V rule 4) ---------------------------------
static const uint32_t CAP_BURST_S = 10;
static const uint32_t CAP_PER_STOP = 5;
static const uint32_t CAP_SECONDS_PER_STOP = 60;
// D-285: 0 -- the station arms on the first pulse (was 60 s of steady running).
static const uint32_t ARM_AFTER_RUNNING_S = 0;
// D-285: seconds without a pulse before the machine reads stopped, when the
// body carries no GAP; and the GAP and T a body may carry.
static const int64_t DEFAULT_GAP_S = 1;
static const int64_t GAP_MIN_S = 1;
static const int64_t GAP_MAX_S = 60;
static const int64_t MIN_STOP_ALLOWANCE_S = 10;
static const uint32_t SAME_CARD_IGNORE_S = 3;
static const double FULL_SPOOL_SHARE = 0.96;
// covio D-434: a restart that runs for less than this and stops again is the
// same stop -- its start, allowance and alert carry on, so a jog or a failed
// restart never sounds the siren a second time.
static const int64_t RESTART_JOIN_S = 120;
// The JOIN a body may carry instead. A machine that works in strokes pauses
// after every one; joined, those pauses become one long stop and the siren
// sounds on a running press. Such a machine is sent JOIN=0.
static const int64_t JOIN_MAX_S = 3600;
// A body with FEED: Covio tells the station when the machine last worked (its
// camera counts it), a reading and a push late. The least seconds without a
// stroke before the machine reads stopped; the stop is timed from the stroke.
static const int64_t FEED_GAP_S = 45;
// A fed machine's siren needs news this recent: with the link lost it goes quiet
// well before the news stops being believed, in case the machine runs again.
static const uint32_t FEED_SOUND_NEWS_S = 35;
static const uint32_t ANNOUNCEMENT_S = 4;
// D-292: a body with alert patterns (P= lines) plays them until a card is
// tapped, the machine runs again or quiet begins. The siren stops for this stop
// after SIREN_CEILING_S of sound; with the reader down (no card can silence it)
// after SIREN_CEILING_READER_DOWN_S.
static const int64_t SIREN_CEILING_S = 600;
static const int64_t SIREN_CEILING_READER_DOWN_S = 60;
static const int MAX_PATTERNS = 4;
// D-292: a fast pattern would queue a row per burst; the first few say enough.
static const int64_t MAX_SOUND_EVENTS = 5;

static const int MAX_CARDS = 1024;
static const int MAX_WINDOWS = 6;
static const int UID_MAX = 20;  // hex characters

// L_RED (D-292) is steady: a pattern switches it on and off second by second.
enum Light : uint8_t {
  L_OFF = 0,
  L_GREEN = 1,
  L_AMBER = 2,
  L_RED_BLINK = 3,
  L_AMBER_BLINK = 4,
  L_RED = 5
};
enum Beep : uint8_t { B_NONE = 0, B_ACCEPTED = 1, B_PERSON = 2, B_REFUSED = 3 };

struct Card {
  char uid[UID_MAX + 1];
  char cls;  // 'A' 'P' 'Q' 'C'
  uint32_t number;
};

// One alert pattern (D-292): from afterS seconds stopped, the light ('L') or
// the siren ('S') is on for onS seconds of every everyS; everyS 0 is steady /
// continuous, and then onS is 0.
// Covio D-410: forS > 0 ends the pattern forS seconds after it started (a hard
// stop, e.g. six 5 s blasts every 15 s = 90); 0 plays until the alert ends.
// Carried by a separate PD=<index>,<seconds> line, which firmware before this
// ignores (unknown key), so an older board keeps playing until a card.
struct Pattern {
  int64_t afterS;
  char output;
  int64_t onS;
  int64_t everyS;
  int64_t forS;
};

struct Window {
  char startsAt[6];
  char endsAt[6];
};

struct Config {
  uint32_t version;
  int mode;  // 0 off, 1 light, 2 light and sound
  int64_t stopAllowanceS;
  int64_t spoolAllowanceS;
  int64_t spoolPulses;
  int64_t soundDelayS;
  int64_t repeatS;
  int64_t announcements;
  int64_t quietS;
  int64_t recoverS;
  int64_t correctS;
  int64_t tzMinutes;
  int64_t gapS;  // D-285
  int64_t joinS;  // D-434; 0 = every stop is its own
  bool feed;      // Covio says when the machine last worked (machine_feed.h)
  int windowCount;
  Window windows[MAX_WINDOWS];
  int patternCount;  // D-292: 0 = the announcements (C, R, N)
  Pattern patterns[MAX_PATTERNS];  // sorted by afterS, stable
  int cardCount;
  Card cards[MAX_CARDS];  // sorted by uid once parsed (binary search)
};

// One event out. Every optional field carries its own presence flag, exactly
// as the reference's optional keys.
struct Event {
  uint8_t event;
  bool hasUid;
  char uid[UID_MAX + 1];
  bool hasV;
  uint8_t v;
  bool hasN;
  int64_t n;
  bool hasStop;
  int64_t stopTs;
  bool hasSrc;
  uint8_t src;
  bool hasCfg;
  uint32_t cfg;
  bool hasErr;
  char err[24];
  bool hasTotal;
  uint64_t total;
};

static const int MAX_EVENTS = 8;

struct TickInput {
  uint32_t uptimeS;
  bool hasWall;
  int64_t wallMs;
  uint32_t pulses;
  uint64_t total;
  const char* tap;  // nullptr or "" = no tap
  bool readerUp;
  bool inputSuspect;
  bool outputFault;
  uint32_t agoS;  // how long ago the pulses happened; only a fed machine's are late
  uint32_t heardAgoS;  // how old a fed machine's news is; 0 for a sensor
};

struct TickOutput {
  int eventCount;
  Event events[MAX_EVENTS];
  Light light;
  bool sounding;
  Beep beep;
};

// ---- small pure helpers -----------------------------------------------------

// parseClock (model.ts): ^([01][0-9]|2[0-3]):([0-5][0-9])$ -> minute of day, or -1.
inline int parseClock(const char* v) {
  if (strlen(v) != 5 || v[2] != ':') return -1;
  static const int DIGITS[4] = {0, 1, 3, 4};
  for (int k = 0; k < 4; k++)
    if (v[DIGITS[k]] < '0' || v[DIGITS[k]] > '9') return -1;
  int h = (v[0] - '0') * 10 + (v[1] - '0');
  int m = (v[3] - '0') * 10 + (v[4] - '0');
  if (v[0] > '2' || h > 23 || m > 59) return -1;
  return h * 60 + m;
}

inline bool insideWindow(int minute, const char* startsAt, const char* endsAt) {
  int s = parseClock(startsAt), e = parseClock(endsAt);
  if (s < 0 || e < 0 || s == e) return false;
  return s < e ? (minute >= s && minute < e) : (minute >= s || minute < e);
}

inline bool isDigits(const char* p, size_t n) {
  if (n == 0) return false;
  for (size_t i = 0; i < n; i++)
    if (p[i] < '0' || p[i] > '9') return false;
  return true;
}

// /^-?\d{1,9}$/ -> value; false when it does not match.
inline bool parseSmallInt(const char* v, int64_t* out) {
  const char* p = v;
  bool neg = false;
  if (*p == '-') {
    neg = true;
    p++;
  }
  size_t n = strlen(p);
  if (n < 1 || n > 9 || !isDigits(p, n)) return false;
  int64_t x = 0;
  for (size_t i = 0; i < n; i++) x = x * 10 + (p[i] - '0');
  *out = neg ? -x : x;
  return true;
}

inline int cardCmp(const void* a, const void* b) {
  return strcmp(static_cast<const Card*>(a)->uid, static_cast<const Card*>(b)->uid);
}

inline const Card* findCard(const Config& c, const char* uid) {
  Card key;
  strncpy(key.uid, uid, UID_MAX);
  key.uid[UID_MAX] = 0;
  return static_cast<const Card*>(bsearch(&key, c.cards, c.cardCount, sizeof(Card), cardCmp));
}

// ---- parseConfigBody --------------------------------------------------------
//
// The whole body or nothing (MC-051). `err` receives the reference's error
// word. Mirrors the TypeScript exactly, including the order checks are made
// in, a later duplicate key winning, and a duplicate card UID counting once.
inline bool parseConfigBody(const char* body, Config* out, char* err, size_t errLen) {
  static const char* REQUIRED[] = {"VER", "MODE", "T", "TS", "SPOOL", "C",
                                   "R",   "N",    "Q", "RECOVER", "CORRECT", "TZ"};
  const int NREQ = 12;
  struct KV {
    bool seen;
    char value[16];
    bool longValue;
  } kv[12];
  memset(kv, 0, sizeof(kv));
  memset(out, 0, sizeof(*out));
  bool haveEnd = false;
  bool endNaN = false;
  int64_t endValue = 0;
  bool overflowCards = false;
  KV gapKv;
  memset(&gapKv, 0, sizeof(gapKv));
  KV joinKv;
  memset(&joinKv, 0, sizeof(joinKv));
  KV feedKv;
  memset(&feedKv, 0, sizeof(feedKv));
  // D-410 · PD lines, applied to the P lines in the order they were sent.
  int64_t stopFor[MAX_PATTERNS] = {0};
  bool stopSeen[MAX_PATTERNS] = {false};

  const char* p = body;
  int lineNo = 0;
  char line[96];
  auto setErr = [&](const char* e) { snprintf(err, errLen, "%s", e); };
  while (true) {
    const char* nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    bool tooLong = len >= sizeof(line);
    size_t copy = tooLong ? sizeof(line) - 1 : len;
    memcpy(line, p, copy);
    line[copy] = 0;
    if (lineNo == 0) {
      if (tooLong || strcmp(line, "COVIO-STATION 1") != 0) {
        setErr("header");
        return false;
      }
    } else if (len != 0) {
      const char* eq = (const char*)memchr(p, '=', len);
      if (!eq || eq == p) {
        setErr("line");
        return false;
      }
      size_t klen = (size_t)(eq - p);
      const char* v = eq + 1;
      size_t vlen = len - klen - 1;
      char key[16];
      bool keyFits = klen < sizeof(key);
      if (keyFits) {
        memcpy(key, p, klen);
        key[klen] = 0;
      }
      if (keyFits && strcmp(key, "W") == 0) {
        // ^(\d\d:\d\d)-(\d\d:\d\d)$
        if (vlen != 11 || v[2] != ':' || v[5] != '-' || v[8] != ':' || !isDigits(v, 2) ||
            !isDigits(v + 3, 2) || !isDigits(v + 6, 2) || !isDigits(v + 9, 2)) {
          setErr("window");
          return false;
        }
        if (out->windowCount < MAX_WINDOWS) {
          Window& w = out->windows[out->windowCount++];
          memcpy(w.startsAt, v, 5);
          w.startsAt[5] = 0;
          memcpy(w.endsAt, v + 6, 5);
          w.endsAt[5] = 0;
        }
      } else if (keyFits && strcmp(key, "K") == 0) {
        // ^([0-9A-F]{8,20}),([APQC]),(\d{1,6})$
        const char* c1 = (const char*)memchr(v, ',', vlen);
        if (!c1) {
          setErr("card");
          return false;
        }
        size_t ulen = (size_t)(c1 - v);
        bool ok = ulen >= 8 && ulen <= 20;
        for (size_t i = 0; ok && i < ulen; i++)
          ok = (v[i] >= '0' && v[i] <= '9') || (v[i] >= 'A' && v[i] <= 'F');
        size_t rest = vlen - ulen - 1;
        const char* r = c1 + 1;
        ok = ok && rest >= 3 && (r[0] == 'A' || r[0] == 'P' || r[0] == 'Q' || r[0] == 'C') &&
             r[1] == ',';
        size_t nlen = ok ? rest - 2 : 0;
        ok = ok && nlen >= 1 && nlen <= 6 && isDigits(r + 2, nlen);
        if (!ok) {
          setErr("card");
          return false;
        }
        char uid[UID_MAX + 1];
        memcpy(uid, v, ulen);
        uid[ulen] = 0;
        uint32_t number = 0;
        for (size_t i = 0; i < nlen; i++) number = number * 10 + (uint32_t)(r[2 + i] - '0');
        // Map.set: a later line for the same UID replaces the earlier one.
        bool replaced = false;
        for (int i = 0; i < out->cardCount; i++) {
          if (strcmp(out->cards[i].uid, uid) == 0) {
            out->cards[i].cls = r[0];
            out->cards[i].number = number;
            replaced = true;
            break;
          }
        }
        if (!replaced) {
          if (out->cardCount >= MAX_CARDS) {
            overflowCards = true;
          } else {
            Card& cd = out->cards[out->cardCount++];
            strcpy(cd.uid, uid);
            cd.cls = r[0];
            cd.number = number;
          }
        }
      } else if (keyFits && strcmp(key, "P") == 0) {
        // D-292: ^(d{1,5}),([LS]),(d{1,4}),(d{1,4})$, then the shape rule,
        // then the cap -- in that order, at the line, as the reference does.
        const char* c1 = (const char*)memchr(v, ',', vlen);
        size_t alen = c1 ? (size_t)(c1 - v) : 0;
        bool ok = c1 && alen >= 1 && alen <= 5 && isDigits(v, alen);
        size_t rest = ok ? vlen - alen - 1 : 0;
        const char* r = ok ? c1 + 1 : nullptr;
        ok = ok && rest >= 2 && (r[0] == 'L' || r[0] == 'S') && r[1] == ',';
        const char* on = ok ? r + 2 : nullptr;
        size_t onRest = ok ? rest - 2 : 0;
        const char* c3 = ok ? (const char*)memchr(on, ',', onRest) : nullptr;
        size_t olen = c3 ? (size_t)(c3 - on) : 0;
        ok = ok && c3 && olen >= 1 && olen <= 4 && isDigits(on, olen);
        size_t elen = ok ? onRest - olen - 1 : 0;
        ok = ok && elen >= 1 && elen <= 4 && isDigits(c3 + 1, elen);
        if (!ok) {
          setErr("pattern");
          return false;
        }
        Pattern pt;
        pt.afterS = 0;
        for (size_t i = 0; i < alen; i++) pt.afterS = pt.afterS * 10 + (v[i] - '0');
        pt.output = r[0];
        pt.onS = 0;
        for (size_t i = 0; i < olen; i++) pt.onS = pt.onS * 10 + (on[i] - '0');
        pt.everyS = 0;
        for (size_t i = 0; i < elen; i++) pt.everyS = pt.everyS * 10 + (c3[1 + i] - '0');
        pt.forS = 0;
        bool shape = pt.everyS == 0 ? pt.onS == 0 : (pt.onS >= 1 && pt.onS < pt.everyS);
        if (!shape || pt.afterS < MIN_STOP_ALLOWANCE_S) {
          setErr("pattern");
          return false;
        }
        if (out->patternCount >= MAX_PATTERNS) {
          setErr("cap:P");
          return false;
        }
        out->patterns[out->patternCount++] = pt;
      } else if (keyFits && strcmp(key, "PD") == 0) {
        // ^(\d),(\d{1,4})$ — the pattern's index (as sent) and its hard stop, 1..7200 s.
        const char* comma = (const char*)memchr(v, ',', vlen);
        size_t ilen = comma ? (size_t)(comma - v) : 0;
        size_t slen = comma ? vlen - ilen - 1 : 0;
        bool ok = comma && ilen == 1 && isDigits(v, 1) && slen >= 1 && slen <= 4 &&
                  isDigits(comma + 1, slen);
        int idx = ok ? v[0] - '0' : -1;
        int64_t secs = 0;
        for (size_t i = 0; ok && i < slen; i++) secs = secs * 10 + (comma[1 + i] - '0');
        if (!ok || idx >= MAX_PATTERNS || stopSeen[idx] || secs < 1 || secs > 7200) {
          setErr("pattern");
          return false;
        }
        stopSeen[idx] = true;
        stopFor[idx] = secs;
      } else if (keyFits && strcmp(key, "END") == 0) {
        // Number(v): trimmed; "" is 0; anything not a plain integer is NaN here.
        haveEnd = true;
        size_t a = 0, b = vlen;
        while (a < b && (v[a] == ' ' || v[a] == '\t')) a++;
        while (b > a && (v[b - 1] == ' ' || v[b - 1] == '\t')) b--;
        endNaN = false;
        endValue = 0;
        if (b > a) {
          if (!isDigits(v + a, b - a) || b - a > 12)
            endNaN = true;
          else
            for (size_t i = a; i < b; i++) endValue = endValue * 10 + (v[i] - '0');
        }
      } else if (keyFits && strcmp(key, "GAP") == 0) {
        gapKv.seen = true;
        gapKv.longValue = vlen >= sizeof(gapKv.value);
        size_t gn = gapKv.longValue ? sizeof(gapKv.value) - 1 : vlen;
        memcpy(gapKv.value, v, gn);
        gapKv.value[gn] = 0;
      } else if (keyFits && (strcmp(key, "JOIN") == 0 || strcmp(key, "FEED") == 0)) {
        KV& o = key[0] == 'J' ? joinKv : feedKv;
        o.seen = true;
        o.longValue = vlen >= sizeof(o.value);
        size_t on = o.longValue ? sizeof(o.value) - 1 : vlen;
        memcpy(o.value, v, on);
        o.value[on] = 0;
      } else if (keyFits) {
        for (int i = 0; i < NREQ; i++) {
          if (strcmp(key, REQUIRED[i]) == 0) {
            kv[i].seen = true;
            kv[i].longValue = vlen >= sizeof(kv[i].value);
            size_t n = kv[i].longValue ? sizeof(kv[i].value) - 1 : vlen;
            memcpy(kv[i].value, v, n);
            kv[i].value[n] = 0;
          }
        }
      }
    }
    lineNo++;
    if (!nl) break;
    p = nl + 1;
  }
  if (!haveEnd || endNaN || overflowCards || endValue != out->cardCount) {
    setErr("truncated");
    return false;
  }
  int64_t values[12];
  for (int i = 0; i < NREQ; i++) {
    if (!kv[i].seen || kv[i].longValue || !parseSmallInt(kv[i].value, &values[i])) {
      snprintf(err, errLen, "missing:%s", REQUIRED[i]);
      return false;
    }
  }
  // values: 0 VER 1 MODE 2 T 3 TS 4 SPOOL 5 C 6 R 7 N 8 Q 9 RECOVER 10 CORRECT 11 TZ
  if (values[1] != 0 && values[1] != 1 && values[1] != 2) {
    setErr("mode");
    return false;
  }
  if (values[7] < 1 || values[7] > (int64_t)CAP_PER_STOP) {
    setErr("cap:N");
    return false;
  }
  if (values[7] * (int64_t)ANNOUNCEMENT_S > (int64_t)CAP_SECONDS_PER_STOP) {
    setErr("cap:seconds");
    return false;
  }
  if (values[2] < MIN_STOP_ALLOWANCE_S) {
    setErr("range:T");
    return false;
  }
  // GAP is optional (D-285): without it the machine reads stopped after one
  // second, as before.
  int64_t gapS = DEFAULT_GAP_S;
  if (gapKv.seen) {
    if (gapKv.longValue || !parseSmallInt(gapKv.value, &gapS) || gapS < GAP_MIN_S ||
        gapS > GAP_MAX_S) {
      setErr("range:GAP");
      return false;
    }
  }
  int64_t joinS = RESTART_JOIN_S;
  if (joinKv.seen) {
    if (joinKv.longValue || !parseSmallInt(joinKv.value, &joinS) || joinS < 0 ||
        joinS > JOIN_MAX_S) {
      setErr("range:JOIN");
      return false;
    }
  }
  // FEED carries the mode for a machine Covio feeds; MODE beside it stays 0, so
  // a station that does not know FEED is dark.
  if (feedKv.seen) {
    int64_t feed = 0;
    if (feedKv.longValue || !parseSmallInt(feedKv.value, &feed) || (feed != 1 && feed != 2)) {
      setErr("range:FEED");
      return false;
    }
    values[1] = feed;
    if (gapS < FEED_GAP_S) gapS = FEED_GAP_S;
  }
  out->joinS = joinS;
  out->feed = feedKv.seen;
  out->version = (uint32_t)values[0];
  out->mode = (int)values[1];
  out->stopAllowanceS = values[2];
  out->spoolAllowanceS = values[3];
  out->spoolPulses = values[4];
  out->soundDelayS = values[5];
  out->repeatS = values[6];
  out->announcements = values[7];
  out->quietS = values[8];
  out->recoverS = values[9];
  out->correctS = values[10];
  out->tzMinutes = values[11];
  out->gapS = gapS;
  for (int i = 0; i < MAX_PATTERNS; i++) {
    if (!stopSeen[i]) continue;
    if (i >= out->patternCount) {
      setErr("pattern");
      return false;
    }
    out->patterns[i].forS = stopFor[i];
  }
  // [...patterns].sort((a, b) => a.afterS - b.afterS): stable, so an insertion sort.
  for (int i = 1; i < out->patternCount; i++) {
    Pattern k = out->patterns[i];
    int j = i - 1;
    while (j >= 0 && out->patterns[j].afterS > k.afterS) {
      out->patterns[j + 1] = out->patterns[j];
      j--;
    }
    out->patterns[j + 1] = k;
  }
  qsort(out->cards, out->cardCount, sizeof(Card), cardCmp);
  return true;
}

// The version a refused body claimed: /^VER=(\d+)$/m, or 0.
inline uint32_t claimedVersion(const char* body) {
  const char* p = body;
  while (p && *p) {
    const char* nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    if (len > 4 && strncmp(p, "VER=", 4) == 0 && isDigits(p + 4, len - 4)) {
      uint64_t x = 0;
      for (size_t i = 4; i < len; i++) x = x * 10 + (uint64_t)(p[i] - '0');
      return (uint32_t)x;
    }
    p = nl ? nl + 1 : nullptr;
  }
  return 0;
}

// ---- the machine ------------------------------------------------------------

class StationLogic {
 public:
  // A board's config can be large (1,024 cards): it lives where the caller
  // puts it (static storage on the device), never on a task's stack.
  explicit StationLogic(Config* storage) : cfg_(storage) {}

  bool hasConfig() const { return haveConfig_; }
  const Config& config() const { return *cfg_; }
  bool armed() const { return armed_; }
  bool acknowledged() const { return acknowledged_; }
  // covio D-436: pulses since the last spool end, for the runtime to save, and
  // the saved count put back after boot. boot() keeps it.
  int64_t spoolProgress() const { return spoolProgress_; }
  void restoreSpoolProgress(int64_t pulses) { spoolProgress_ = pulses > 0 ? pulses : 0; }

  void boot(bool durableAck) {
    armed_ = false;
    hasRunSince_ = false;
    hasLastPulse_ = false;
    stopOpen_ = false;
    alerting_ = false;
    exhausted_ = false;
    sounds_ = 0;
    soundSeconds_ = 0;
    soundUntil_ = -1;
    acknowledged_ = durableAck;
    hasAckAction_ = false;
    attended_ = false;
    hasFedSteps_ = false;
    hasQuietUntil_ = false;
    quietBy_ = Q_NONE;
    sirenWasOn_ = false;
    hasResumed_ = false;
  }

  // Apply a downloaded body whole, or keep the old config and say why.
  // `scratch` is a second Config the caller owns: the body is parsed into it,
  // and only a body that passes every check replaces the live one.
  Event applyConfig(const char* body, Config* scratch) {
    Event e = blankEvent(EV_CONFIG_REJECTED);
    char err[24];
    if (!parseConfigBody(body, scratch, err, sizeof(err))) {
      e.hasCfg = true;
      e.cfg = claimedVersion(body);
      e.hasErr = true;
      snprintf(e.err, sizeof(e.err), "%s", err);
      return e;
    }
    memcpy(cfg_, scratch, sizeof(Config));
    haveConfig_ = true;
    // The steps may be other ones now; what this stop has passed is not played again.
    fedCarry_ = hasFedSteps_;
    for (int i = 0; i < MAX_PATTERNS; i++) fedBegan_[i] = false;
    e.event = EV_CONFIG_APPLIED;
    e.hasCfg = true;
    e.cfg = cfg_->version;
    return e;
  }

  // Restore a config already validated and applied before (NVS last-known-good).
  void restore(const Config& c) {
    memcpy(cfg_, &c, sizeof(Config));
    haveConfig_ = true;
  }

  void tick(const TickInput& in, TickOutput* out) {
    const int64_t t = in.uptimeS;
    const Config* c = haveConfig_ ? cfg_ : nullptr;
    out->eventCount = 0;
    out->beep = B_NONE;

    // ── pulses: running, arming, recovery ──────────────────────────────────
    const int64_t joinS = c ? c->joinS : RESTART_JOIN_S;
    if (in.pulses > 0) {
      if (stopOpen_ && hasLastPulse_) {
        Event& e = push(out, EV_RUNNING);
        e.hasStop = true;
        e.stopTs = stopSince_;
        // covio D-434: remember the stop whole, before steady running ends it.
        hasResumed_ = true;
        resumed_.at = t;
        resumed_.since = stopSince_;
        resumed_.allowance = stopAllowance_;
        resumed_.infinite = stopInfinite_;
        resumed_.alerting = alerting_;
        resumed_.alertAt = alertAt_;
        resumed_.nextSoundAt = nextSoundAt_;
        resumed_.sounds = sounds_;
        resumed_.soundSeconds = soundSeconds_;
        resumed_.exhausted = exhausted_;
        resumed_.acknowledged = acknowledged_;
        resumed_.hasAckAction = hasAckAction_;
        resumed_.ackAction = ackAction_;
        resumed_.attended = attended_;
        stopOpen_ = false;
        hasRecoveredRunStart_ = true;
        recoveredRunStart_ = t;
      }
      if (hasResumed_ && t - resumed_.at >= joinS) hasResumed_ = false;
      if (!hasRunSince_) {
        hasRunSince_ = true;
        runSince_ = t;
      }
      spoolProgress_ += in.pulses;
      const int64_t at = t - (int64_t)in.agoS;
      if (!hasLastPulse_ || at > lastPulseS_) lastPulseS_ = at;
      hasLastPulse_ = true;
      if (!armed_ && t - runSince_ >= (int64_t)ARM_AFTER_RUNNING_S) {
        armed_ = true;
        push(out, EV_ARMED);
      }
      if (hasRecoveredRunStart_ && c && t - recoveredRunStart_ >= c->recoverS) {
        endStopContext();
      }
    } else if (hasLastPulse_ && !stopOpen_ && t - lastPulseS_ >= (c ? c->gapS : DEFAULT_GAP_S)) {
      hasRunSince_ = false;
      hasRecoveredRunStart_ = false;
      const bool join = hasResumed_ && joinS > 0 && lastPulseS_ - resumed_.at < joinS;
      hasResumed_ = false;
      stopOpen_ = true;
      if (join) {
        // covio D-434: a short restart -- the stop it followed continues, alert and all.
        stopSince_ = resumed_.since;
        stopAllowance_ = resumed_.allowance;
        stopInfinite_ = resumed_.infinite;
        alerting_ = resumed_.alerting;
        alertAt_ = resumed_.alertAt;
        nextSoundAt_ = resumed_.nextSoundAt;
        sounds_ = resumed_.sounds;
        soundSeconds_ = resumed_.soundSeconds;
        exhausted_ = resumed_.exhausted;
        acknowledged_ = resumed_.acknowledged;
        hasAckAction_ = resumed_.hasAckAction;
        ackAction_ = resumed_.ackAction;
        attended_ = resumed_.attended;
      } else {
        const bool spoolSet = c != nullptr && c->spoolAllowanceS > 0 && c->spoolPulses > 0;
        const bool fullSpool =
            spoolSet && (double)spoolProgress_ >= FULL_SPOOL_SHARE * (double)c->spoolPulses;
        // covio D-436: a spool end starts the next spool's count; without a
        // spool there is nothing to count towards.
        if (fullSpool || !spoolSet) spoolProgress_ = 0;
        stopSince_ = lastPulseS_;
        stopInfinite_ = (c == nullptr);
        stopAllowance_ = c ? (fullSpool ? c->spoolAllowanceS : c->stopAllowanceS) : 0;
      }
    }

    // ── quiet ──────────────────────────────────────────────────────────────
    bool windowQuiet = inWindow(in);
    bool cardQuiet = hasQuietUntil_ && t < quietUntil_;
    if (hasQuietUntil_ && t >= quietUntil_) {
      Event& e = push(out, EV_QUIET_ENDED);
      e.hasSrc = true;
      e.src = 1;
      hasQuietUntil_ = false;
      quietBy_ = Q_NONE;
      if (stopOpen_) stopSince_ = t;
    }
    if (windowQuiet && quietBy_ != Q_WINDOW) {
      quietBy_ = Q_WINDOW;
      Event& e = push(out, EV_QUIET_STARTED);
      e.hasSrc = true;
      e.src = 2;
    } else if (!windowQuiet && quietBy_ == Q_WINDOW) {
      quietBy_ = Q_NONE;
      Event& e = push(out, EV_QUIET_ENDED);
      e.hasSrc = true;
      e.src = 2;
      if (stopOpen_) stopSince_ = t;
    }
    bool quiet = windowQuiet || cardQuiet;

    // ── a tap ──────────────────────────────────────────────────────────────
    if (in.tap && in.tap[0]) {
      const char* uid = in.tap;
      bool repeat = hasLastTap_ && strcmp(lastTapUid_, uid) == 0 &&
                    t - lastTapAt_ < (int64_t)SAME_CARD_IGNORE_S;
      hasLastTap_ = true;
      snprintf(lastTapUid_, sizeof(lastTapUid_), "%s", uid);
      lastTapAt_ = t;
      if (!repeat) {
        const Card* card = c ? findCard(*c, uid) : nullptr;
        uint8_t v = TV_UNKNOWN;
        bool hasN = false;
        int64_t n = 0;
        if (!card) {
          out->beep = B_REFUSED;
        } else if (card->cls == 'A') {
          hasN = true;
          n = card->number;
          if (attended_ && hasAckAction_ && ackAction_ != card->number) {
            v = TV_ATTENDING;
            out->beep = B_REFUSED;
          } else {
            v = TV_ACTION;
            out->beep = B_ACCEPTED;
            if (stopOpen_ || stopContextOpen()) {
              acknowledged_ = true;
              hasAckAction_ = true;
              ackAction_ = card->number;
            }
          }
        } else if (card->cls == 'P') {
          if (stopContextOpen()) {
            v = TV_PERSON;
            out->beep = B_PERSON;
            acknowledged_ = true;
            attended_ = true;
          } else {
            v = TV_NO_SITUATION;
            out->beep = B_REFUSED;
          }
        } else if (card->cls == 'Q') {
          v = TV_QUIET;
          hasN = true;
          n = card->number;
          out->beep = B_ACCEPTED;
          hasQuietUntil_ = true;
          quietUntil_ = t + card->number;
          quietBy_ = Q_CARD;
          Event& e = push(out, EV_QUIET_STARTED);
          e.hasSrc = true;
          e.src = 1;
          e.hasN = true;
          e.n = card->number;
        } else {
          v = TV_COMMISSIONING;
          out->beep = B_ACCEPTED;
          push(out, EV_SELF_TEST);
        }
        Event& e = push(out, EV_CARD_TAPPED);
        e.hasUid = true;
        snprintf(e.uid, sizeof(e.uid), "%s", uid);
        e.hasV = true;
        e.v = v;
        e.hasN = hasN;
        e.n = n;
        e.hasCfg = true;
        e.cfg = c ? c->version : 0;
      }
    }

    // ── the alert and the audible gate (Part 2 §K) ─────────────────────────
    const int mode = c ? c->mode : 0;
    const bool fault = in.outputFault;
    if (!alerting_ && stopOpen_ && !stopInfinite_ && !acknowledged_ && !quiet && armed_ &&
        mode > 0 && !fault && !in.inputSuspect &&
        // Silence is not stopped time: a fed machine's stop is as long as its news shows.
        t - (int64_t)in.heardAgoS - stopSince_ >= stopAllowance_) {
      alerting_ = true;
      alertAt_ = t;
      nextSoundAt_ = t + (c ? c->soundDelayS : 0);
      Event& e = push(out, EV_ALERT_STARTED);
      e.hasStop = true;
      e.stopTs = stopSince_;
      e.hasTotal = true;
      e.total = in.total;
    }

    if (c && c->patternCount > 0) {
      patternOutputs(t, *c, in, quiet, out);
      return;
    }

    bool sounding = t <= soundUntil_;
    int64_t maxSounds = c ? c->announcements : 0;
    if (maxSounds > (int64_t)CAP_PER_STOP) maxSounds = CAP_PER_STOP;
    int64_t readerCap = in.readerUp ? (int64_t)CAP_PER_STOP : 1;
    if (maxSounds > readerCap) maxSounds = readerCap;
    bool gate = alerting_ && !acknowledged_ && !quiet && mode == 2 && !fault && !in.inputSuspect &&
                in.heardAgoS <= FEED_SOUND_NEWS_S &&
                !(c && c->windowCount > 0 && !in.hasWall);
    if (gate && !sounding && t - (int64_t)in.heardAgoS >= nextSoundAt_ && sounds_ < maxSounds) {
      int64_t length = ANNOUNCEMENT_S;
      if (length > (int64_t)CAP_BURST_S) length = CAP_BURST_S;
      int64_t left = (int64_t)CAP_SECONDS_PER_STOP - soundSeconds_;
      if (length > left) length = left;
      if (length > 0) {
        sounds_ += 1;
        soundSeconds_ += length;
        soundUntil_ = t + length - 1;
        nextSoundAt_ = t + (c ? c->repeatS : 0);
        sounding = true;
        Event& e = push(out, EV_SOUND_PLAYED);
        e.hasN = true;
        e.n = sounds_;
        if (sounds_ >= maxSounds) {
          exhausted_ = true;
          Event& x = push(out, EV_ANNOUNCEMENTS_EXHAUSTED);
          x.hasN = true;
          x.n = sounds_;
        }
      }
    }
    if (acknowledged_ || quiet || fault) {
      soundUntil_ = -1;
      sounding = false;
    }

    // ── light ──────────────────────────────────────────────────────────────
    Light light;
    if (mode == 0)
      light = L_OFF;
    else if (fault || in.inputSuspect)
      light = L_AMBER_BLINK;
    else if (alerting_ && !acknowledged_ && !quiet)
      light = L_RED_BLINK;
    // Green means pulses are arriving. A board that has not seen one since it
    // booted is UNARMED and shows amber steady (Part 2 §D; rows 54-56).
    else if (stopOpen_ || quiet || acknowledged_ || !hasLastPulse_)
      light = L_AMBER;
    else
      light = L_GREEN;
    out->light = light;
    out->sounding = sounding;
  }

 private:
  enum QuietBy : uint8_t { Q_NONE, Q_CARD, Q_WINDOW };

  static Event blankEvent(uint8_t code) {
    Event e;
    memset(&e, 0, sizeof(e));
    e.event = code;
    return e;
  }

  Event& push(TickOutput* out, uint8_t code) {
    // MAX_EVENTS is above the most one second can produce (running, armed,
    // quiet ended, quiet started, self-test, tap, alert, sound, exhausted is
    // nine only in a combination the rules exclude); the last slot is reused
    // rather than overrun.
    int i = out->eventCount < MAX_EVENTS ? out->eventCount++ : MAX_EVENTS - 1;
    out->events[i] = blankEvent(code);
    return out->events[i];
  }

  // D-292 · patternOutputs (station-logic.ts): each pattern starts afterS into
  // the stop (shifted by the spool allowance like the alert itself) and runs,
  // second by second, until a card, quiet, a fault or running ends the alert.
  // The siren is bounded per stop by SIREN_CEILING_S of sound.
  void patternOutputs(int64_t t, const Config& c, const TickInput& in, bool quiet,
                      TickOutput* out) {
    const bool fault = in.outputFault;
    const bool live = alerting_ && !acknowledged_ && !quiet && stopOpen_ && !fault;
    bool lightOn = false;
    bool sirenOn = false;
    if (live) {
      int64_t elapsed = t - stopSince_;
      int64_t shift = stopAllowance_ - c.stopAllowanceS;
      if (c.feed && (!hasFedSteps_ || fedSince_ != stopSince_)) {
        hasFedSteps_ = true;
        fedSince_ = stopSince_;
        fedCarry_ = false;
        for (int i = 0; i < MAX_PATTERNS; i++) fedBegan_[i] = false;
      }
      const bool carry = fedCarry_;
      for (int i = 0; i < c.patternCount; i++) {
        const Pattern& p = c.patterns[i];
        int64_t start = p.afterS + shift;
        int64_t into = elapsed - start;  // seconds into this step
        if (c.feed) {
          // D-683: a step begins when the news shows the stop is that long, and
          // plays whole from that second.
          if (!fedBegan_[i]) {
            if (in.inputSuspect || into - (int64_t)in.heardAgoS < 0) continue;
            if (carry) {
              // A new file in the middle of a stop: what has passed is not played again.
              fedBeganAt_[i] = stopSince_ + start;
            } else {
              // Steps passed in one stretch of lost news keep their distance.
              if (i > 0 && (!fedBegan_[i - 1] ||
                            t < fedBeganAt_[i - 1] + p.afterS - c.patterns[i - 1].afterS))
                continue;
              fedBeganAt_[i] = t;
            }
            fedBegan_[i] = true;
          }
          into = t - fedBeganAt_[i];
        }
        if (into < 0) continue;
        if (p.forS > 0 && into >= p.forS) continue;  // D-410 hard stop
        bool on = p.everyS == 0 || into % p.everyS < p.onS;
        if (p.output == 'L')
          lightOn = lightOn || on;
        else
          sirenOn = sirenOn || on;
      }
    }
    if (!in.inputSuspect) fedCarry_ = false;
    int64_t ceiling = in.readerUp ? SIREN_CEILING_S : SIREN_CEILING_READER_DOWN_S;
    // G5: with quiet windows configured, sound needs a synced clock.
    bool gate = live && c.mode == 2 && !in.inputSuspect && in.heardAgoS <= FEED_SOUND_NEWS_S &&
                !(c.windowCount > 0 && !in.hasWall);
    bool sounding = false;
    if (gate && sirenOn && !exhausted_) {
      // The reader can go down after more than its ceiling of sound: the siren
      // is spent at once, and says so.
      if (soundSeconds_ < ceiling) {
        sounding = true;
        if (!sirenWasOn_) {
          sounds_ += 1;
          if (sounds_ <= MAX_SOUND_EVENTS) {
            Event& e = push(out, EV_SOUND_PLAYED);
            e.hasN = true;
            e.n = sounds_;
          }
        }
        soundSeconds_ += 1;
      }
      if (soundSeconds_ >= ceiling) {
        exhausted_ = true;
        Event& x = push(out, EV_ANNOUNCEMENTS_EXHAUSTED);
        x.hasN = true;
        x.n = sounds_;
      }
    }
    sirenWasOn_ = sounding;

    Light light;
    if (c.mode == 0)
      light = L_OFF;
    else if (fault || in.inputSuspect)
      light = L_AMBER_BLINK;
    else if (live)
      light = lightOn ? L_RED : L_AMBER;
    else if (stopOpen_ || quiet || acknowledged_ || !hasLastPulse_)
      light = L_AMBER;
    else
      light = L_GREEN;
    out->light = light;
    out->sounding = sounding;
  }

  bool stopContextOpen() const { return alerting_ || acknowledged_; }

  void endStopContext() {
    stopOpen_ = false;
    alerting_ = false;
    exhausted_ = false;
    sounds_ = 0;
    soundSeconds_ = 0;
    acknowledged_ = false;
    hasAckAction_ = false;
    attended_ = false;
    hasRecoveredRunStart_ = false;
    sirenWasOn_ = false;
  }

  bool inWindow(const TickInput& in) const {
    if (!haveConfig_ || cfg_->windowCount == 0 || !in.hasWall) return false;
    double x = (double)in.wallMs / 60000.0 + (double)cfg_->tzMinutes;
    int minute = ((int)floor(fmod(x, 1440.0) + 1440.0)) % 1440;
    for (int i = 0; i < cfg_->windowCount; i++)
      if (insideWindow(minute, cfg_->windows[i].startsAt, cfg_->windows[i].endsAt)) return true;
    return false;
  }

  Config* cfg_;
  bool haveConfig_ = false;
  bool armed_ = false;
  bool hasRunSince_ = false;
  int64_t runSince_ = 0;
  bool hasLastPulse_ = false;
  int64_t lastPulseS_ = 0;
  bool stopOpen_ = false;
  bool stopInfinite_ = false;
  int64_t stopSince_ = 0;
  int64_t stopAllowance_ = 0;
  bool alerting_ = false;
  int64_t alertAt_ = 0;
  int64_t sounds_ = 0;
  int64_t soundSeconds_ = 0;
  int64_t soundUntil_ = -1;
  int64_t nextSoundAt_ = 0;
  bool exhausted_ = false;
  bool acknowledged_ = false;
  bool hasAckAction_ = false;
  uint32_t ackAction_ = 0;
  bool attended_ = false;
  bool hasRecoveredRunStart_ = false;
  int64_t recoveredRunStart_ = 0;
  bool hasQuietUntil_ = false;
  int64_t quietUntil_ = 0;
  QuietBy quietBy_ = Q_NONE;
  bool hasLastTap_ = false;
  char lastTapUid_[UID_MAX + 1] = {0};
  int64_t lastTapAt_ = 0;
  // covio D-436: pulses since the last spool end, counted across stops and
  // kept through a reboot (the runtime saves it to NVS).
  int64_t spoolProgress_ = 0;
  // D-683: for the stop at fedSince_, the second each step of a fed machine began.
  bool hasFedSteps_ = false;
  bool fedCarry_ = false;  // a new file came during the stop
  int64_t fedSince_ = 0;
  bool fedBegan_[MAX_PATTERNS] = {};
  int64_t fedBeganAt_[MAX_PATTERNS] = {};
  bool sirenWasOn_ = false;  // D-292: a new siren burst is a rising edge
  // covio D-434: the stop the machine has just left, for RESTART_JOIN_S of running.
  struct Resumed {
    int64_t at = 0;
    int64_t since = 0;
    int64_t allowance = 0;
    bool infinite = false;
    bool alerting = false;
    int64_t alertAt = 0;
    int64_t nextSoundAt = 0;
    int64_t sounds = 0;
    int64_t soundSeconds = 0;
    bool exhausted = false;
    bool acknowledged = false;
    bool hasAckAction = false;
    uint32_t ackAction = 0;
    bool attended = false;
  };
  bool hasResumed_ = false;
  Resumed resumed_;
};

// Append printf-style output at *o, never past len (C++11: the board's toolchain).
inline void appendf(char* buf, size_t len, size_t* o, const char* fmt, ...) {
  if (*o >= len) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + *o, len - *o, fmt, ap);
  va_end(ap);
  if (n > 0) *o += (size_t)n;
}

// The reference's event text, for the parity test and the console.
inline void eventText(const Event& e, char* buf, size_t len) {
  size_t o = 0;
  buf[0] = 0;
#define put(...) appendf(buf, len, &o, __VA_ARGS__)
  put("e=%u", (unsigned)e.event);
  if (e.hasUid) put(",uid=%s", e.uid);
  if (e.hasV) put(",v=%u", (unsigned)e.v);
  if (e.hasN) put(",n=%lld", (long long)e.n);
  if (e.hasStop) put(",stop=%lld", (long long)e.stopTs);
  if (e.hasSrc) put(",src=%u", (unsigned)e.src);
  if (e.hasCfg) put(",cfg=%lu", (unsigned long)e.cfg);
  if (e.hasErr) put(",err=%s", e.err);
  if (e.hasTotal) put(",total=%llu", (unsigned long long)e.total);
#undef put
}

}  // namespace station
