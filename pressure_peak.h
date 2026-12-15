// ============================================================================
// pressure_peak.h -- the highest pressure of each stroke (firmware 1.6.7)
// ----------------------------------------------------------------------------
// Pure, dependency-free logic (no Arduino.h), host-tested by
// test/native_cpp/test_pressure_peak.cpp -- the cycle_counter.h pattern.
//
// WHY. 1.6.6 reads the pressure once every 5 s. A press stroke (Auto Profile,
// 15 Dec 2026) builds slowly to ~22 bar over 20 s and then climbs steeply in
// the last few seconds before the ram lifts; one reading every 5 s caught that
// climb at 29, 36, 56, 60, 87 and 125 bar on six strokes of the same job. The
// number depended on WHEN the reading fell, not on the press.
//
// THE RULE. A stroke is: the ram goes down (proximity signal) -> pressure
// builds to its peak -> pressure releases and the ram comes up (signal again).
//   · a COUNTED signal closes the open window and opens the next;
//   · a REFUSED signal (too soon after the counted one) closes it;
//   · a window nobody closed ends after kWindowMaxMs.
// Both of a stroke's signals are counted (the time between them runs from 13 s
// to 41 s with the job, so no stroke gap tells them apart; Covio divides by
// two, its D-634). So windows alternate: ram down (pressing), ram up (idle).
// The receiver takes the pressing one by its pressure, and so does
// pressing() here, which says when the caller must not be blocked.
// While a window is open the caller reads the pressure as fast as the bus
// allows and feeds every reading here; the highest is kept with when it was
// seen. Closed windows are kept in a small ring and sent with every push
// (overlapping, keyed by the counter's event index, as counting.ev is), so a
// lost push loses nothing.
//
// A VALUE IS NEVER INVENTED. A window with no reading is reported with
// samples = 0; the receiver shows no peak for that stroke.
// ============================================================================
#pragma once
#include <stdint.h>

/** One closed stroke window. */
struct PressurePeak {
  uint32_t index;      // CycleEvent.index of the counted signal that opened it; 0 = empty slot
  uint16_t peakUa;     // highest current seen, microamps (the module's raw unit)
  uint32_t peakOffMs;  // ms from the opening signal to that reading
  uint32_t durMs;      // ms the window was open
  uint16_t samples;    // readings taken in the window (saturates at 65535)
  bool bySignal;       // true = closed by a signal; false = by the time limit
};

class PressurePeakTracker {
 public:
  static const uint8_t kLog = 12;
  static const uint32_t kWindowMaxMs = 60000;
  static const uint16_t kPressedUa = 400;  // above 4 mA: 10 bar on a 0-400 bar sensor; idle noise is +-2 bar

  /** A counted signal: the ram went down. `index` is the counter's event index. */
  void onCounted(uint32_t index, uint32_t nowMs) {
    if (open_) close_(nowMs, true);
    open_ = true;
    startMs_ = nowMs;
    cur_ = PressurePeak();
    cur_.index = index;
  }

  /** A signal refused as too soon: the ram came back up. */
  void onRefused(uint32_t nowMs) {
    if (open_) close_(nowMs, true);
  }

  /** One good pressure reading, in microamps. Ignored outside a window. */
  void onSample(uint16_t ua, uint32_t nowMs) {
    if (!open_) return;
    if (cur_.samples == 0 || ua > cur_.peakUa) {
      cur_.peakUa = ua;
      cur_.peakOffMs = (uint32_t)(nowMs - startMs_);
    }
    if (cur_.samples != 65535) cur_.samples++;
  }

  /** Call every loop: ends a window nobody closed. */
  void tick(uint32_t nowMs) {
    if (open_ && (uint32_t)(nowMs - startMs_) >= kWindowMaxMs) close_(nowMs, false);
  }

  /** True while a stroke is being watched: read the pressure fast. */
  bool open() const { return open_; }

  /**
   * True while the open window may hold a peak. False only in the window right
   * after one that clearly pressed (its peak above 4 mA is more than twice the
   * window before it, and over kPressedUa): that one is the ram going back up.
   * Unknown counts as pressing.
   */
  bool pressing() const { return open_ && !justPressed_; }

  /** The i-th newest-last closed window, or nullptr. i in [0, kLog). */
  const PressurePeak* closed(uint8_t i) const {
    const PressurePeak& p = log_[(uint8_t)((next_ + i) % kLog)];
    return p.index != 0 ? &p : nullptr;
  }

 private:
  void close_(uint32_t nowMs, bool bySignal) {
    cur_.durMs = (uint32_t)(nowMs - startMs_);
    cur_.bySignal = bySignal;
    if (cur_.index != 0) {
      log_[next_] = cur_;
      next_ = (uint8_t)((next_ + 1) % kLog);
    }
    const uint16_t above = cur_.peakUa > 4000 ? (uint16_t)(cur_.peakUa - 4000) : 0;
    justPressed_ = bySignal && above > kPressedUa && above > 2u * prevAbove_;
    prevAbove_ = above;
    open_ = false;
  }

  bool open_ = false;
  bool justPressed_ = false;
  uint16_t prevAbove_ = 0;
  uint32_t startMs_ = 0;
  PressurePeak cur_ = {};
  PressurePeak log_[kLog] = {};
  uint8_t next_ = 0;
};
