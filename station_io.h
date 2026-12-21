// station_io.h -- the station's outputs: tower light, sounder, onboard beeper.
//
// Two layers, and the split is the point.
//
// OutputGovernor (pure, host-tested in test_station_io.cpp) turns what the
// logic ASKS for into what the pins DO, and enforces its own limits whatever
// it is asked -- a second, independent fence behind station_logic.h's caps:
//
//   * all outputs off until the first refresh, and off at begin();
//   * the sounder never on for more than SOUNDER_MAX_ON_S (600 s) at a
//     stretch, then off for at least SOUNDER_REST_MS before it may sound again;
//   * never more than SOUNDER_WINDOW_MAX_S (1,200 s) of sound in each
//     thirty-minute window (fixed windows counted from begin(), not rolling);
//   * if the station task stops refreshing for HEARTBEAT_MS, everything goes
//     off -- the loop calls failsafe() every pass, so a hung task cannot leave
//     a hooter on (Part 2 §V rule 4; the product success test's last line).
//
// Pca9554Outputs (Arduino only) drives the Waveshare 8DI-8DO's PCA9554 at I2C
// 0x20 (SDA 42, SCL 41): it writes the OFF pattern to the output register
// BEFORE switching the port to outputs, so begin() never glitches a channel on.
//
// ⚠ BENCH VERIFICATION REQUIRED, all of it: which logic level turns a channel
// on (STATION_OUTPUT_ACTIVE_HIGH), the expander's state between power-on and
// begin() (its port powers up as inputs; what the opto/Darlington stage does
// with that is hardware, not firmware), the sounder's current against the
// 500 mA channel limit, and the light's wiring. Nothing here proves any of it.
#pragma once

#include <stdint.h>

#include "station_logic.h"

#ifndef STATION_CH_RED
#define STATION_CH_RED 0  // DO1
#endif
#ifndef STATION_CH_AMBER
#define STATION_CH_AMBER 1  // DO2
#endif
#ifndef STATION_CH_GREEN
#define STATION_CH_GREEN 2  // DO3
#endif
#ifndef STATION_CH_SOUNDER
#define STATION_CH_SOUNDER 3  // DO4
#endif
#ifndef STATION_OUTPUT_ACTIVE_HIGH
#define STATION_OUTPUT_ACTIVE_HIGH 1
#endif

namespace station {

// D-292 (covio): the logic may now ask for the siren continuously until a card
// is tapped, bounded by SIREN_CEILING_S (600 s) of sound per stop. The
// governor stays an independent fence behind it, sized so that the logic's
// own behaviour always fits and a logic gone wrong still cannot sound for ever:
//   * one stretch at most 600 s: the logic's whole per-stop ceiling, at once;
//   * at most 1,200 s in a fixed 30-minute window: two full stops' ceilings
//     back to back (a stop, a short run, a second stop) fit; a stuck "on" is
//     cut to 40% of the time and latches the fault;
//   * rest 500 ms after a stretch: the shortest off a pattern asks for is one
//     second (1 s on / 2 s), and a rest as long as that second would let tick
//     jitter swallow a burst.
static const uint32_t SOUNDER_MAX_ON_S = 600;
static const uint32_t SOUNDER_REST_MS = 500;
static const uint32_t SOUNDER_WINDOW_MS = 30UL * 60UL * 1000UL;
static const uint32_t SOUNDER_WINDOW_MAX_S = 1200;
static const uint32_t HEARTBEAT_MS = 3000;
static const uint32_t BLINK_HALF_MS = 500;

// The reader's own BEEP (YELLOW) and LED (BLUE) control wires: the board pulls
// them to 0 V only for a card IT decoded, so the loud reader beeper and its
// green LED become the board's confirmation (bench, 14 Oct 2026: the reader's
// beeper drowned the onboard one). DO5 and DO6 were spare.
#ifndef STATION_CH_READER_BEEP
#define STATION_CH_READER_BEEP 4  // DO5 <- reader YELLOW
#endif
#ifndef STATION_CH_READER_LED
#define STATION_CH_READER_LED 5  // DO6 <- reader BLUE
#endif

// The reader ALWAYS gives its own short beep and green flash on any read
// (bench, 14 Oct 2026; not switchable from its wires), so the board's answer
// on the reader's beeper waits READER_BEEP_DELAY_MS and is counted, never one
// short beep: accepted = 2 short, person = 3 short, refused = 1 long. Nothing
// extra means the board did not get the card -- tap again.
static const uint32_t READER_BEEP_DELAY_MS = 250;
static const uint32_t READER_BEEP_END_MS = READER_BEEP_DELAY_MS + 600;

// `beep`: 1 accepted, 2 person, 3 refused (station_logic.h's Beep); `t` ms
// since the tap's feedback began.
inline bool readerBeepOn(uint8_t beep, uint32_t t) {
  if (t < READER_BEEP_DELAY_MS) return false;
  t -= READER_BEEP_DELAY_MS;
  if (beep == 3) return t < 500;
  uint32_t shorts = beep == 1 ? 2 : beep == 2 ? 3 : 0;
  return t / 200 < shorts && t % 200 < 100;
}

// Aggregate on purpose: `{red, amber, green, sounder}` leaves the reader
// feedback off, so every fail-safe and governor path stays as it was.
struct OutputState {
  bool red, amber, green, sounder, readerBeep, readerLed;
  uint8_t bits() const {
    uint8_t b = 0;
    if (red) b |= (uint8_t)(1u << STATION_CH_RED);
    if (amber) b |= (uint8_t)(1u << STATION_CH_AMBER);
    if (green) b |= (uint8_t)(1u << STATION_CH_GREEN);
    if (sounder) b |= (uint8_t)(1u << STATION_CH_SOUNDER);
    if (readerBeep) b |= (uint8_t)(1u << STATION_CH_READER_BEEP);
    if (readerLed) b |= (uint8_t)(1u << STATION_CH_READER_LED);
    return b;
  }
};

class OutputGovernor {
 public:
  void begin(uint32_t nowMs) {
    started_ = false;
    lastRefreshMs_ = nowMs;
    sounderOn_ = false;
    sounderSinceMs_ = 0;
    sounderOffAtMs_ = 0;
    windowStartMs_ = nowMs;
    windowSoundMs_ = 0;
    lastAccountMs_ = nowMs;
    faultLatched_ = false;
  }

  // What the logic asks for, at `nowMs`. Returns the pins' state.
  OutputState refresh(Light light, bool sounding, uint32_t nowMs) {
    started_ = true;
    lastRefreshMs_ = nowMs;
    light_ = light;
    wantSound_ = sounding;
    return compute(nowMs);
  }

  // Called by the loop on every pass, independent of the task.
  OutputState failsafe(uint32_t nowMs) { return compute(nowMs); }

  // True once the governor has cut a sounder the logic still asked for.
  bool faultLatched() const { return faultLatched_; }
  uint32_t windowSoundMs() const { return windowSoundMs_; }

 private:
  OutputState compute(uint32_t nowMs) {
    OutputState s = {false, false, false, false, false, false};
    accountSound(nowMs);
    if (!started_ || nowMs - lastRefreshMs_ > HEARTBEAT_MS) {
      setSounder(false, nowMs);
      return s;  // never refreshed, or the task has gone quiet: all off
    }
    bool phase = ((nowMs / BLINK_HALF_MS) & 1u) == 0;
    switch (light_) {
      case L_GREEN:
        s.green = true;
        break;
      case L_AMBER:
        s.amber = true;
        break;
      case L_RED_BLINK:
        s.red = phase;
        break;
      case L_RED:  // D-292: steady; the logic's pattern does the switching
        s.red = true;
        break;
      case L_AMBER_BLINK:
        s.amber = phase;
        break;
      default:
        break;
    }
    bool allowed = wantSound_;
    if (allowed && sounderOn_ && nowMs - sounderSinceMs_ >= SOUNDER_MAX_ON_S * 1000UL) {
      allowed = false;
      faultLatched_ = true;
    }
    if (allowed && !sounderOn_ && sounderOffAtMs_ != 0 && nowMs - sounderOffAtMs_ < SOUNDER_REST_MS)
      allowed = false;
    if (allowed && windowSoundMs_ >= SOUNDER_WINDOW_MAX_S * 1000UL) {
      allowed = false;
      faultLatched_ = true;
    }
    setSounder(allowed, nowMs);
    s.sounder = sounderOn_;
    return s;
  }

  void setSounder(bool on, uint32_t nowMs) {
    if (on && !sounderOn_) {
      sounderOn_ = true;
      sounderSinceMs_ = nowMs;
    } else if (!on && sounderOn_) {
      sounderOn_ = false;
      sounderOffAtMs_ = nowMs ? nowMs : 1;
    }
  }

  void accountSound(uint32_t nowMs) {
    if (nowMs - windowStartMs_ >= SOUNDER_WINDOW_MS) {
      windowStartMs_ = nowMs;
      windowSoundMs_ = 0;
    }
    if (sounderOn_) windowSoundMs_ += nowMs - lastAccountMs_;
    lastAccountMs_ = nowMs;
  }

  bool started_ = false;
  uint32_t lastRefreshMs_ = 0;
  Light light_ = L_OFF;
  bool wantSound_ = false;
  bool sounderOn_ = false;
  uint32_t sounderSinceMs_ = 0;
  uint32_t sounderOffAtMs_ = 0;
  uint32_t windowStartMs_ = 0;
  uint32_t windowSoundMs_ = 0;
  uint32_t lastAccountMs_ = 0;
  bool faultLatched_ = false;
};

// The station's own seconds. millis() starts again every 49.7 days, and a tick
// clock fed from it would wait for the old, larger second and never tick again:
// no siren, no light, no cards until a reboot. So the station counts on the
// 64-bit clock, and only a row's `ts` is put back on the wrapping one, which is
// what every other row of the board carries and what Covio anchors a boot by.
inline uint32_t stationSeconds(int64_t us) { return (uint32_t)(us / 1000000); }
inline int64_t stationWireOffset(int64_t us) {
  return us / 1000000 - (int64_t)((uint32_t)(us / 1000) / 1000U);
}

// Which uptime second the station task ticks, and when.
//
// One tick per uptime second, in order, never two for the same second: that is
// what the logic (and its parity with the platform) assumes. But a tap must not
// wait for the next whole second -- that put up to a second between a card and
// its beep, against a target of 500 ms (S6 §20). So a tap takes the NEXT
// second's tick at once: the station runs at most one second ahead of its
// clock, never further, and a second tap inside that second waits for the
// boundary. Pure and host-tested (test_station_io.cpp).
class TickClock {
 public:
  void begin(uint32_t nowS) { last_ = nowS; }
  // True when a tick is due now; `second` is the uptime second to tick.
  bool due(uint32_t nowS, bool tapWaiting, uint32_t* second) {
    if ((int32_t)(nowS - last_) >= 1) {
      last_ = nowS;
      *second = nowS;
      return true;
    }
    if (tapWaiting && nowS == last_) {
      last_ = nowS + 1;
      *second = last_;
      return true;
    }
    return false;
  }
  uint32_t last() const { return last_; }

 private:
  uint32_t last_ = 0;
};

}  // namespace station

#if defined(ARDUINO)
#include <Wire.h>

namespace station {

// The Waveshare ESP32-S3-POE-ETH-8DI-8DO output expander.
class Pca9554Outputs {
 public:
  static const uint8_t ADDR = 0x20;
  static const uint8_t REG_OUTPUT = 0x01;
  static const uint8_t REG_CONFIG = 0x03;

  // The FIRST thing setup() does in a station build, before the filesystem,
  // the queue or the network. The expander is a separate chip: a watchdog or
  // panic reset restarts the ESP32 but NOT the PCA9554, which keeps whatever
  // it was driving. Without this, a sounder that was on when the CPU reset
  // would stay on through every slow or failing step of boot (a filesystem
  // that will not mount blocks setup() indefinitely). Writes only the output
  // register: if the port is still inputs (a power-on reset), nothing changes.
  // BENCH VERIFICATION REQUIRED (B01, B21, B25).
  static bool earlyOff() {
    Wire.begin(42, 41);
    Wire.beginTransmission(ADDR);
    Wire.write(REG_OUTPUT);
    Wire.write(levels(0));
    return Wire.endTransmission() == 0;
  }

  bool begin() {
    Wire.begin(42, 41);
    // OFF pattern first, THEN make the port outputs: no channel is ever
    // driven on by begin() itself.
    ok_ = write(REG_OUTPUT, levels(0)) && write(REG_CONFIG, 0x00);
    last_ = 0;
    return ok_;
  }

  // Drive the eight channels from the governor's state; false on an I2C
  // failure (reported as a station fault, never fatal).
  bool apply(const OutputState& s) {
    uint8_t bits = s.bits();
    if (bits == last_ && ok_) return true;
    ok_ = write(REG_OUTPUT, levels(bits));
    if (ok_) last_ = bits;
    return ok_;
  }

  void allOff() {
    write(REG_OUTPUT, levels(0));
    last_ = 0;
  }

  bool ok() const { return ok_; }

 private:
  static uint8_t levels(uint8_t onBits) {
#if STATION_OUTPUT_ACTIVE_HIGH
    return onBits;
#else
    return (uint8_t)~onBits;
#endif
  }

  bool write(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
  }

  bool ok_ = false;
  uint8_t last_ = 0;
};

}  // namespace station
#endif
