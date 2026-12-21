// machine_feed.h -- when did the machine last work, told by Covio.
//
// A machine whose own sensor counts it needs nothing here. A machine counted by
// something else (a camera today) has nothing wired to this board, so Covio's
// answer to each push says when it last worked, and the station hears that as a
// pulse that happened N seconds ago. From there every rule -- the siren steps,
// the light, the cards, quiet time -- is the one code every board runs.
//
// The answer is STATE, never an order: it is said again on every push (5 s), so
// a lost reply is put right by the next one. News older than FEED_STALE_MS,
// counted from the camera's own reading and not from the reply that carried it,
// is "not known": the station shows its fault light and sounds nothing. And
// silence is never stopped time: `heardAgoS` says how old the news is, and the
// logic starts an alert only on a stop the news itself has shown.
//
// Only ages cross the wire, so the board compares no clocks: how long the
// machine had stood still at the newest reading (the camera's clock alone), and
// how long ago that reading reached Covio (Covio's clock alone).
//
// Pure: no Arduino, the clock passed in (test/native_cpp/test_machine_feed.cpp).
#pragma once

#include <stdint.h>

namespace station {

// The same 90 s Covio allows a camera before it stops believing its last reading.
static const int64_t FEED_STALE_MS = 90000;
// Two strokes are at least a reading (15 s) apart; a "new" one closer than this
// to the last is the same stroke seen again through a late reading.
static const int64_t FEED_SAME_STROKE_MS = 5000;

class MachineFeed {
 public:
  // Covio's answer to a push, at `nowMs` of a clock that never wraps.
  //   strokeId  names the last stroke; < 0 Covio does not know, 0 none for hours
  //   stillMs   how long the machine had stood still at the newest reading
  //   heardMs   how old that reading was when Covio answered
  void onReply(int64_t strokeId, int64_t stillMs, int64_t heardMs, int64_t nowMs) {
    known_ = strokeId >= 0 && stillMs >= 0 && heardMs >= 0;
    if (!known_) return;
    strokeId_ = strokeId;
    readingAt_ = nowMs - heardMs;
    strokeAt_ = readingAt_ - stillMs;
  }

  bool fresh(int64_t nowMs) const { return known_ && nowMs - readingAt_ < FEED_STALE_MS; }

  // Seconds since the reading the news rests on.
  uint32_t heardAgoS(int64_t nowMs) const { return known_ ? seconds(nowMs - readingAt_) : 0; }

  // A stroke the station has not been told of. True once per stroke, with its
  // age. The first answer after a boot is news only when the machine is running
  // now (younger than `gapS`): a board that starts beside a stopped machine
  // stays silent until it runs, as one with its own sensor does (MC-023).
  bool take(int64_t nowMs, int64_t gapS, uint32_t* agoS) {
    if (!fresh(nowMs)) return false;
    const bool first = !begun_;
    begun_ = true;
    if (strokeId_ == 0 || strokeId_ == takenId_) return false;
    if (hasTaken_ && strokeAt_ < takenAt_ + FEED_SAME_STROKE_MS) return false;
    takenId_ = strokeId_;
    takenAt_ = strokeAt_;
    hasTaken_ = true;
    const uint32_t ago = seconds(nowMs - strokeAt_);
    if (first && (int64_t)ago >= gapS) return false;
    *agoS = ago;
    return true;
  }

 private:
  static uint32_t seconds(int64_t ms) {
    return ms <= 0 ? 0 : ms / 1000 > 0x7FFFFFFF ? 0x7FFFFFFFUL : (uint32_t)(ms / 1000);
  }
  bool known_ = false;
  bool begun_ = false;
  bool hasTaken_ = false;
  int64_t strokeId_ = 0;
  int64_t readingAt_ = 0;
  int64_t strokeAt_ = 0;
  int64_t takenId_ = 0;
  int64_t takenAt_ = 0;
};

}  // namespace station
