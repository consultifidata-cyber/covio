// ============================================================================
// test_pressure_peak.cpp -- 1.6.7: the highest pressure of each stroke
// (pressure_peak.h). No Arduino dependency.
//
// Build/run:
//   g++ -std=c++14 -Wall -I../.. test_pressure_peak.cpp -o test_pressure_peak
//   ./test_pressure_peak
// ============================================================================
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include "../../pressure_peak.h"

static std::vector<std::pair<std::string, std::function<bool()>>> g_tests;
#define TEST(name) \
  static bool name(); \
  static bool name##_registered = ([]{ g_tests.push_back({#name, name}); return true; })(); \
  static bool name()

#define CHECK(cond) do { \
  if (!(cond)) { \
    printf("    CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    return false; \
  } \
} while (0)

static uint8_t count(const PressurePeakTracker& t) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < PressurePeakTracker::kLog; i++) if (t.closed(i)) n++;
  return n;
}
static const PressurePeak* newest(const PressurePeakTracker& t) {
  const PressurePeak* last = nullptr;
  for (uint8_t i = 0; i < PressurePeakTracker::kLog; i++) if (t.closed(i)) last = t.closed(i);
  return last;
}

// The stroke measured at Auto Profile on 15 Dec 2026: a slow build, a steep
// climb in the last seconds, the ram up 28.6 s after it went down.
TEST(a_stroke_keeps_its_highest_reading_and_when) {
  PressurePeakTracker t;
  CHECK(!t.open());
  t.onSample(9000, 500);                 // before any stroke: ignored
  t.onCounted(41, 1000);
  CHECK(t.open());
  for (uint32_t ms = 1050; ms < 29600; ms += 50) {
    uint32_t off = ms - 1000;
    uint16_t ua = off < 24000 ? (uint16_t)(4000 + off / 30)          // to ~4.8 mA
                              : (uint16_t)(4800 + (off - 24000) * 2); // steep climb
    if (off > 28000) ua = 4100;                                       // released
    t.onSample(ua, ms);
  }
  t.onRefused(29600);
  CHECK(!t.open());
  const PressurePeak* p = newest(t);
  CHECK(p && p->index == 41);
  CHECK(p->peakUa == 4800 + 4000 * 2);   // the reading at off = 28000
  CHECK(p->peakOffMs == 28000);
  CHECK(p->durMs == 28600);
  CHECK(p->samples == 571);
  CHECK(p->bySignal);
  return true;
}

TEST(a_counted_signal_closes_the_open_window_and_opens_the_next) {
  PressurePeakTracker t;      // stroke gap still 5 s: the ram coming up is counted too
  t.onCounted(1, 0);
  t.onSample(12000, 100);
  t.onCounted(2, 28600);
  CHECK(t.open());
  CHECK(count(t) == 1);
  CHECK(newest(t)->index == 1 && newest(t)->peakUa == 12000 && newest(t)->durMs == 28600);
  t.onSample(4050, 28700);
  t.onCounted(3, 90000);
  CHECK(newest(t)->index == 2 && newest(t)->peakUa == 4050);
  return true;
}

TEST(pushes_are_held_only_while_the_ram_is_down) {
  PressurePeakTracker t;      // both signals counted: down, up, down, up...
  CHECK(!t.pressing());
  uint32_t ms = 0, idx = 0;
  t.onCounted(++idx, ms);     // first window: unknown, so treated as pressing
  CHECK(t.pressing());
  for (int stroke = 0; stroke < 5; stroke++) {
    t.onSample((uint16_t)(5200 + stroke * 900), ms + 20000);   // 30 bar and up
    t.onCounted(++idx, ms += 28600);
    CHECK(t.open() && !t.pressing());                          // ram going up
    t.onSample(4110, ms + 1000);                               // idle noise
    t.onCounted(++idx, ms += 41000);
    CHECK(t.pressing());                                       // ram down again
  }
  return true;
}

TEST(after_an_idle_start_the_first_stroke_is_still_held) {
  PressurePeakTracker t;
  t.onCounted(1, 0);
  t.onSample(4090, 500);
  t.onCounted(2, 30000);
  CHECK(t.pressing());
  t.onSample(9000, 50000);
  t.tick(90000);              // nobody closed it: the next window is unknown
  t.onCounted(3, 200000);
  CHECK(t.pressing());
  return true;
}

TEST(a_window_nobody_closes_ends_at_the_limit) {
  PressurePeakTracker t;
  t.onCounted(7, 1000);
  t.onSample(5000, 2000);
  t.tick(60999);
  CHECK(t.open());
  t.tick(61000);
  CHECK(!t.open());
  const PressurePeak* p = newest(t);
  CHECK(p->index == 7 && !p->bySignal && p->durMs == 60000);
  t.onSample(20000, 61500);              // after it closed: ignored
  CHECK(newest(t)->peakUa == 5000);
  t.onRefused(62000);                    // nothing open: nothing logged
  CHECK(count(t) == 1);
  return true;
}

TEST(a_window_with_no_reading_says_so) {
  PressurePeakTracker t;
  t.onCounted(9, 0);
  t.onRefused(28000);
  const PressurePeak* p = newest(t);
  CHECK(p->index == 9 && p->samples == 0 && p->peakUa == 0);
  return true;
}

TEST(the_first_reading_is_kept_even_at_zero_current) {
  PressurePeakTracker t;
  t.onCounted(3, 100);
  t.onSample(0, 150);
  t.onSample(0, 200);
  t.onRefused(300);
  CHECK(newest(t)->samples == 2 && newest(t)->peakUa == 0 && newest(t)->peakOffMs == 50);
  return true;
}

TEST(the_ring_keeps_the_newest_windows_oldest_first) {
  PressurePeakTracker t;
  for (uint32_t i = 1; i <= 30; i++) {
    t.onCounted(i * 2, i * 100000);
    t.onSample((uint16_t)(4000 + i), i * 100000 + 10);
    t.onRefused(i * 100000 + 28000);
  }
  CHECK(count(t) == PressurePeakTracker::kLog);
  uint32_t prev = 0;
  for (uint8_t i = 0; i < PressurePeakTracker::kLog; i++) {
    CHECK(t.closed(i)->index > prev);
    prev = t.closed(i)->index;
  }
  CHECK(t.closed(0)->index == 19 * 2 && newest(t)->index == 60 && newest(t)->peakUa == 4030);
  return true;
}

TEST(the_clock_wrapping_does_not_break_a_window) {
  PressurePeakTracker t;
  t.onCounted(5, 0xFFFFF000u);
  t.onSample(8000, 0xFFFFFF00u);
  t.onSample(9000, 0x00000100u);         // after the wrap
  t.tick(0x00001000u);
  CHECK(t.open());
  t.onRefused(0x00005000u);
  const PressurePeak* p = newest(t);
  CHECK(p->peakUa == 9000 && p->peakOffMs == 0x1100u && p->durMs == 0x6000u);
  return true;
}

int main() {
  int failed = 0;
  for (auto& t : g_tests) {
    bool ok = t.second();
    printf("%s %s\n", ok ? "PASS" : "FAIL", t.first.c_str());
    if (!ok) failed++;
  }
  printf("%d/%d passed\n", (int)(g_tests.size() - failed), (int)g_tests.size());
  return failed ? 1 : 0;
}
