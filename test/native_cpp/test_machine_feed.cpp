// test_machine_feed.cpp -- a machine Covio feeds, end to end on the board:
// Covio's answers -> MachineFeed -> the one StationLogic -> light and siren.
//
//   g++ -std=c++11 -Wall -Wextra -I. -I../.. test_machine_feed.cpp -o feed && ./feed
#include <stdio.h>
#include <string.h>

#include "machine_feed.h"
#include "station_io.h"
#include "station_logic.h"

using namespace station;

static int failures = 0;
#define EXPECT(c, what)                              \
  do {                                               \
    bool ok_ = (c);                                  \
    printf("%s  %s\n", ok_ ? "ok  " : "FAIL", what); \
    if (!ok_) failures++;                            \
  } while (0)

static Config g_live, g_scratch;
static const int64_t EPOCH = 1797840000000LL;

// The plant: a mill that cuts every 8.6 s, a camera that reports every 15 s, a
// board that asks every 5 s. `t` is true time in seconds; the board boots at 0.
struct Plant {
  StationLogic logic;
  MachineFeed feed;
  int64_t strokeMs = 0;    // the last stroke Covio has seen (its reading's time)
  int64_t readingMs = 0;   // the camera's newest reading
  int64_t skewMs = 0;      // how far the camera box's clock is from the truth
  bool cut = false;        // a cut since the camera's last reading
  bool running = false, camera = true, internet = true, reader = true;
  const char* tap = "";
  int t = 0;
  int firstSiren = -1, sirenSeconds = 0, alerts = 0;
  Light light = L_OFF;

  explicit Plant(const char* extra = "P=180,S,5,15\nP=240,S,10,20\nP=300,S,15,30\n", int T = 180) : logic(&g_live) {
    logic.boot(false);
    char body[512];
    snprintf(body, sizeof(body),
             "COVIO-STATION 1\nVER=1\nMODE=0\nFEED=2\nJOIN=0\nT=%d\nTS=0\nSPOOL=0\nC=20\nR=180\n"
             "N=3\nQ=3600\nRECOVER=0\nGAP=2\nCORRECT=120\nTZ=330\n%sK=04AAAA01,A,1\nEND=1\n", T, extra);
    Event e = logic.applyConfig(body, &g_scratch);
    if (e.event != EV_CONFIG_APPLIED) {
      printf("FAIL  config refused: %s\n", e.err);
      failures++;
    }
  }
  void resetSiren() { firstSiren = -1; sirenSeconds = 0; }
  void go(int seconds) {
    for (int i = 0; i < seconds; i++) {
      t++;
      if (running && t % 9 == 0) cut = true;
      if (camera && t % 15 == 0) {
        readingMs = EPOCH + skewMs + t * 1000LL;
        if (cut) strokeMs = readingMs;
        cut = false;
      }
      const int64_t ms = t * 1000LL;
      // Covio's answer: ages, and nothing once the newest reading is 90 s old.
      const int64_t heard = EPOCH + t * 1000LL - (readingMs - skewMs);
      if (internet && t % 5 == 0) {
        const bool known = readingMs > 0 && heard < 90000;
        feed.onReply(known ? strokeMs : -1, strokeMs ? readingMs - strokeMs : 0, heard, ms);
      }
      TickInput in = TickInput();
      in.uptimeS = (uint32_t)t;
      in.hasWall = true;
      in.wallMs = EPOCH + t * 1000LL;
      in.tap = tap;
      in.readerUp = reader;
      in.pulses = feed.take(ms, logic.config().gapS, &in.agoS) ? 1 : 0;
      in.inputSuspect = !feed.fresh(ms);
      in.heardAgoS = feed.heardAgoS(ms);
      TickOutput out;
      logic.tick(in, &out);
      tap = "";
      light = out.light;
      for (int k = 0; k < out.eventCount; k++)
        if (out.events[k].event == EV_ALERT_STARTED) alerts++;
      if (out.sounding) {
        if (firstSiren < 0) firstSiren = t;
        sirenSeconds++;
      }
    }
  }
};

int main() {
  {
    Plant p;
    p.running = true;
    p.go(3600);
    EXPECT(p.alerts == 0 && p.light == L_GREEN, "an hour of cutting: green, never an alert");
    const int stopped = (int)((p.strokeMs - EPOCH) / 1000);
    p.running = false;
    p.cut = false;
    p.go(170);
    EXPECT(p.sirenSeconds == 0 && p.light == L_AMBER, "stopped under 3 minutes: amber, silent");
    p.go(200);
    EXPECT(p.firstSiren >= stopped + 180 && p.firstSiren <= stopped + 200,
           "the siren starts 3 minutes after the last stroke, at the next news");
    p.resetSiren();
    p.tap = "04AAAA01";
    p.go(600);
    EXPECT(p.sirenSeconds == 0, "a reason card silences it for this stop");
    p.running = true;
    p.go(200);
    EXPECT(p.light == L_GREEN, "running again: green");
    p.running = false;
    p.go(400);
    EXPECT(p.sirenSeconds > 0 && p.alerts == 2, "the next stop sounds again");
  }
  {
    Plant p;
    p.running = true;
    p.go(600);
    p.running = false;
    p.go(150);
    p.internet = false;
    p.go(600);
    EXPECT(p.sirenSeconds <= 60, "internet lost: the siren follows the last answer for 90 s at most");
    p.resetSiren();
    p.go(600);
    EXPECT(p.sirenSeconds == 0 && p.light == L_AMBER_BLINK, "then the fault light and silence");
  }
  {
    Plant p;
    p.running = true;
    p.go(600);
    p.internet = false;
    p.go(1200);
    EXPECT(p.alerts == 0, "internet lost while running: no alert");
    p.internet = true;
    p.go(60);
    EXPECT(p.alerts == 0 && p.light == L_GREEN, "back online and still running: green, no alert");
  }
  {
    Plant p;
    p.running = true;
    p.go(600);
    p.camera = false;
    p.go(1200);
    EXPECT(p.alerts == 0 && p.light == L_AMBER_BLINK, "the camera is not heard: fault light, no alert");
  }
  {
    Plant p;
    p.strokeMs = EPOCH - 7200000LL;
    p.go(1800);
    EXPECT(p.alerts == 0 && p.light == L_AMBER, "booted beside a machine stopped 2 h ago: silent");
    p.running = true;
    p.go(100);
    p.running = false;
    p.go(300);
    EXPECT(p.alerts == 1, "once it has run, its next stop alerts");
  }
  // Whatever the stop time, a running machine whose link is lost never alerts:
  // the camera, the board's internet, or one after the other.
  {
    int alerts = 0, missed = 0;
    for (int T = 10; T <= 300; T += 10) {
      char steps[64];
      snprintf(steps, sizeof(steps), "P=%d,S,5,15\n", T);
      for (int fault = 0; fault < 4; fault++) {
        Plant p(steps, T);
        p.running = true;
        p.go(607);
        if (fault == 0) p.internet = false;
        if (fault == 1) p.camera = false;
        if (fault == 2) p.camera = p.internet = false;
        if (fault == 3) {
          p.camera = false;
          p.go(88);
          p.internet = false;
        }
        p.go(400);
        p.camera = p.internet = true;
        p.go(120);
        alerts += p.alerts;
        p.running = false;
        p.cut = false;
        p.go(T + 80);
        if (p.sirenSeconds == 0) missed++;
      }
    }
    EXPECT(alerts == 0, "stop times 10-300 s, four kinds of lost link: never a siren while it runs");
    EXPECT(missed == 0, "and each real stop after the link is back does sound");
  }
  // A stop under way when the link goes, and the machine runs again unseen: no
  // later step may begin, and a siren already on ends with the news.
  {
    int lateSteps = 0, longest = 0;
    for (int lost = 60; lost <= 300; lost++) {
      Plant p("P=60,L,0,0\nP=120,S,5,15\nP=240,S,10,20\n", 60);
      p.running = true;
      p.go(600);
      p.running = p.cut = false;
      p.go(lost);
      const int before = p.sirenSeconds;
      p.internet = false;
      p.running = true;
      const int from = p.t;
      int last = from;
      for (int i = 0; i < 300; i++) {
        const int s = p.sirenSeconds;
        p.go(1);
        if (p.sirenSeconds > s) last = p.t;
      }
      if (before == 0 && p.sirenSeconds > 0) lateSteps++;
      if (last - from > longest) longest = last - from;
    }
    EXPECT(lateSteps == 0, "link lost in a stop: a siren step that had not begun never begins");
    printf("      a siren already on went on for at most %d s\n", longest);
    EXPECT(longest <= 35, "and one already on ends within 35 s");
  }
  {
    int wrong = 0;
    for (int64_t skew = -60000; skew <= 60000; skew += 20000) {
      Plant p("P=60,S,5,15\n", 60);
      p.skewMs = skew;
      p.running = true;
      p.go(900);
      if (p.alerts || p.light != L_GREEN) wrong++;
      const int64_t stopped = (p.strokeMs - skew - EPOCH) / 1000;
      p.running = p.cut = false;
      p.go(200);
      if (p.firstSiren < stopped + 60 || p.firstSiren > stopped + 80) wrong++;
    }
    EXPECT(wrong == 0, "a camera box clock a minute off, either way, changes nothing");
  }
  {
    MachineFeed f;
    uint32_t ago = 0;
    EXPECT(!f.fresh(0) && !f.take(0, 45, &ago), "no answer yet: not known");
    f.onReply(EPOCH, 3000, 1000, 10000);
    EXPECT(f.take(12000, 45, &ago) && ago == 6, "a stroke's age: still, on the way, and waiting");
    EXPECT(f.heardAgoS(12000) == 3, "the news is as old as the reading, not the reply");
    f.onReply(EPOCH, 8000, 0, 14000);
    EXPECT(!f.take(14000, 45, &ago), "the same stroke said again is not news");
    f.onReply(EPOCH - 15000, 25000, 0, 16000);
    EXPECT(!f.take(16000, 45, &ago), "an older stroke found by a late reading is not news");
    f.onReply(EPOCH - 9000, 0, 0, 30000);
    EXPECT(f.take(30000, 45, &ago), "a new stroke counts though the box's clock was set back");
    f.onReply(0, 0, 0, 40000);
    EXPECT(f.fresh(40000) && !f.take(40000, 45, &ago), "heard, no stroke known: fresh, no pulse");
    EXPECT(!f.fresh(130000), "90 s after the reading it is not believed");
  }
  {
    // millis() starts again at 49.7 days. The task must go on ticking, and a
    // row's ts must be the board's wrapping seconds, as every other row's is.
    const int64_t wrapUs = 4294967296LL * 1000;
    TickClock clock;
    int64_t us = wrapUs - 100 * 1000000LL;
    clock.begin(stationSeconds(us));
    int ticks = 0, wrongTs = 0;
    for (; us < wrapUs + 100 * 1000000LL; us += 20000) {
      uint32_t second;
      if (!clock.due(stationSeconds(us), false, &second)) continue;
      ticks++;
      if ((uint32_t)((int64_t)second - stationWireOffset(us)) != (uint32_t)(us / 1000) / 1000U)
        wrongTs++;
    }
    EXPECT(ticks >= 199 && ticks <= 200, "the station ticks straight through the 49.7-day wrap");
    // The wrap falls inside a second (4294967.296 s): that one row may be a second out.
    EXPECT(wrongTs <= 1, "and its rows carry the board's own seconds on both sides");
  }
  printf("\n%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
