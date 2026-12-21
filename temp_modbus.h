// ============================================================================
// temp_modbus.h — RS485 temperature from a Multispan PTC-1202A-M1 (1.6.5)
// ----------------------------------------------------------------------------
// The 8DI-8DO board's RS485 port (UART1: TX GPIO17, RX GPIO18, driver-enable
// GPIO21 -- Waveshare pin table, images/Arduino/examples/MAIN_ALL/WS_GPIO.h)
// polls the controller's Process Value (register 0, function 0x03) every
// TEMP_POLL_MS. Framing/decoding is in modbus_rtu.h (host-tested).
//
// NEVER BLOCKS THE LOOP. One request goes out, then service() only collects
// whatever bytes have arrived and returns; the reply is judged on a later
// iteration, or given up after TEMP_REPLY_TIMEOUT_MS. Pulse counting is
// hardware PCNT and is not touched by anything here. The single exception is
// the operator-typed `temp scan` command, which is bounded and feeds the
// watchdog.
//
// WIRING (Multispan labels are reversed vs most makers -- match the SIGNS):
//   board RS485 A+  ->  Multispan terminal 15 (B+ / D+)
//   board RS485 B-  ->  Multispan terminal 14 (A- / D-)
// Controller menu PARA -> M.BUS: Addr / bAUd / PrtY must match `set temp`,
// and dAtA must be SInt (signed integer).
//
// OR, via an analog-input Modbus module (`set temp ain ...`, Auto Profile):
//   board RS485 A+ -> module A, B- -> module B; Multispan 4-20 mA out
//   17(+)/16(-) -> module IN1+/IN1-. Polls FC 04 register (channel-1); raw is
//   0.001 mA, scaled to C with the Multispan's rLr/rHr (modbus::decodeAin).
//   With nothing saved in NVS the build's TEMP_DEFAULT_SETTINGS apply.
//
// 1.6.6 PRESSURE (Auto Profile): a WIKA A-10 (0-400 bar, 4-20 mA) on another
// input of the SAME analog module. After each temperature poll the next loop
// iteration reads that channel too (`set pressure <ch> <lo> <hi>`, default
// PRESSURE_DEFAULT_SETTINGS). Only in `ain` mode: it shares the module's
// address / baud / parity. Push payload gets a "pressure" block.
//
// 1.6.7 PEAK PER STROKE (pressure_peak.h). One reading every 5 s cannot see a
// stroke's highest pressure: it climbs steeply in the last seconds before the
// ram lifts. From a counted proximity signal until the next signal (or 60 s)
// the pressure input is read every PRESSURE_FAST_MS instead, the highest
// reading is kept, and the last windows ride in the "pressure" block as
//   "peaks":[[ev_index, peak_ua, peak_off_ms, dur_ms, samples, by_signal],...]
// ev_index is the counting.ev index of the signal that opened the window. The
// temperature keeps its 5 s poll throughout. The main loop holds its pushes
// while the ram may be down (PEAK_PUSH_HOLD_MS): an HTTPS round trip blocks the
// loop, and that hole could fall on the peak.
//
// 1.8.0 ONE BUILD FOR EVERY STATION. Every station board carries this code and
// asks the RS485 port; most have nothing there. Until a module has answered
// once (kept in NVS) or `set temp` was typed, the board says nothing about
// sensors in its pushes and never holds a push for a stroke's pressure. Once
// one has answered, silence is a fault and is reported as before.
//
// OUTPUT. Envelope-level only (push payload "temperature" block, plus
// /api/v1/metrics temperature_c). Queue rows and record schema are unchanged,
// so ADR-001 and every receiver's record validation are unaffected.
// ============================================================================
#pragma once
#include "config.h"
#if TEMP_MODBUS_ENABLE
#include <Arduino.h>
#include "modbus_rtu.h"
#include "pressure_peak.h"   // 1.6.7
#include "store.h"
#if WATCHDOG_ENABLE
#include "esp_task_wdt.h"
#endif

class TempModbus {
public:
  static TempModbus& get() { static TempModbus t; return t; }

  void begin(Store* st) {
    st_ = st;
    String saved = st_->tempModbus();
    seen_ = saved.length() > 0 || st_->sensorModuleSeen();
    modbus::Settings s;
#ifdef TEMP_DEFAULT_SETTINGS
    modbus::parseSettings(TEMP_DEFAULT_SETTINGS, &s);
#endif
    modbus::Settings defaults = s;
    if (saved.length() && !modbus::parseSettings(saved.c_str(), &s)) {
      Serial.printf("[TEMP] saved settings '%s' invalid -- using defaults\n", saved.c_str());
      s = defaults;
    }
    apply_(s);

    modbus::AinChannel pc;
#ifdef PRESSURE_DEFAULT_SETTINGS
    modbus::parseAinChannel(PRESSURE_DEFAULT_SETTINGS, &pc);
#endif
    modbus::AinChannel pdef = pc;
    String psaved = st_->pressureModbus();
    if (psaved.length() && !modbus::parseAinChannel(psaved.c_str(), &pc)) {
      Serial.printf("[PRES] saved settings '%s' invalid -- using defaults\n", psaved.c_str());
      pc = pdef;
    }
    applyPressure_(pc);
  }

  // 1.6.7: the stroke counter's totals, every loop iteration. A new counted
  // signal opens a peak window; a new refused one closes it.
  void strokeSignals(uint32_t counted, uint32_t tooSoon, uint32_t now) {
    if (!sigInit_ || counted < sigCounted_ || tooSoon < sigTooSoon_) {
      // First call, or the counter was reset by a new counting rule.
      sigInit_ = true;
      sigCounted_ = counted;
      sigTooSoon_ = tooSoon;
      peak_.tick(now);
      return;
    }
    if (tooSoon != sigTooSoon_) {
      sigTooSoon_ = tooSoon;
      peak_.onRefused(now);
    }
    if (counted != sigCounted_) {
      sigCounted_ = counted;
      if (pressureActive_()) peak_.onCounted(counted + tooSoon, now);
    }
    peak_.tick(now);
  }

  // True while the ram may be down: the caller must not block the loop.
  bool strokePressing() const { return peak_.pressing(); }

  // Call every loop iteration.
  void service(uint32_t now) {
    if (!cfg_.enabled) return;
    if (!waiting_) {
      // Pressure read right after the temperature reply, once the bus has
      // been quiet for a Modbus inter-frame gap (3.5 chars < 2 ms at 19200).
      if (pPending_) {
        if (now - tDone_ < 5) return;
        pPending_ = false;
        send_(SLOT_PRESSURE, now);
        return;
      }
      if (polled_ && now - tCycle_ < TEMP_POLL_MS) {
        // 1.6.7: between temperature polls, a stroke's pressure is read fast.
        if (peak_.open() && pressureActive_() && now - tDone_ >= 5 && now - tPSent_ >= PRESSURE_FAST_MS)
          send_(SLOT_PRESSURE, now);
        return;
      }
      tCycle_ = now;
      send_(SLOT_TEMP, now);
      return;
    }
    while (Serial1.available() && rxN_ < sizeof(rx_)) rx_[rxN_++] = (uint8_t)Serial1.read();
    uint16_t raw = 0;
    uint8_t ex = 0;
    bool more = false;
    size_t off = modbus::skipEcho(rx_, rxN_, req_, &more);
    replyN_ = rxN_ - off;
    modbus::ReplyResult r = more ? modbus::REPLY_INCOMPLETE
                                 : modbus::parseReadOne(rx_ + off, replyN_, cfg_.addr, &raw, &ex, slotFc_());
    if (r == modbus::REPLY_INCOMPLETE && now - tSent_ < TEMP_REPLY_TIMEOUT_MS) return;
    if (more) replyN_ = 0;   // only (part of) our own echo arrived
    waiting_ = false;
    tDone_ = now;
    if (slot_ == SLOT_PRESSURE) {
      finishPressure_(r, raw, ex, now);
    } else {
      finish_(r, raw, ex, now);
      pPending_ = pressureActive_();
    }
  }

  // Envelope block for the push payload: {"bar":N|null,"status":...}.
  String pressureEnvelopeJson() {
    if (!seen_) return String();
    String j = "{\"bar\":";
    float b;
    j += currentBar(&b) ? String(b, 1) : String("null");
    j += ",\"status\":\"";
    j += pressureStatusStr_();
    j += "\"";
    if (pressureActive_()) {
      j += ",\"ch\":" + String(pc_.channel);
      if (pComm_ == COMM_OK) j += ",\"ma\":" + String(pMa_, 3);
      if (pHave_) j += ",\"age_s\":" + String((millis() - pTGood_) / 1000UL);
      j += ",\"ok\":" + String(pOk_) + ",\"fail\":" + String(pFail_);
      // 1.6.7: the highest reading of each of the last strokes.
      j += ",\"fast\":";
      j += peak_.open() ? "1" : "0";
      j += ",\"peaks\":[";
      bool first = true;
      for (uint8_t i = 0; i < PressurePeakTracker::kLog; i++) {
        const PressurePeak* p = peak_.closed(i);
        if (!p) continue;
        char b[64];
        snprintf(b, sizeof(b), "%s[%lu,%u,%lu,%lu,%u,%d]", first ? "" : ",", (unsigned long)p->index,
                 (unsigned)p->peakUa, (unsigned long)p->peakOffMs, (unsigned long)p->durMs,
                 (unsigned)p->samples, p->bySignal ? 1 : 0);
        j += b;
        first = false;
      }
      j += "]";
    }
    j += "}";
    return j;
  }

  bool currentBar(float* b) {
    if (!pressureActive_() || !pHave_ || pPv_ != modbus::PV_OK) return false;
    if (millis() - pTGood_ > TEMP_STALE_MS) return false;
    if (b) *b = pVal_;
    return true;
  }

  // Envelope block for the push payload.
  String envelopeJson() {
    if (!seen_) return String();
    String j = "{\"c\":";
    float c;
    j += currentC(&c) ? String(c, isAin_() || cfg_.divisor == 10 ? 1 : 0) : String("null");
    j += ",\"status\":\"";
    j += statusStr_();
    j += "\"";
    if (isAin_() && lastComm_ == COMM_OK) j += ",\"ma\":" + String(lastMa_, 3);
    if (haveGood_) j += ",\"age_s\":" + String((millis() - tGood_) / 1000UL);
    j += ",\"ok\":" + String(okCount_) + ",\"fail\":" + String(failCount_);
    j += "}";
    return j;
  }

  // A reading that is valid right now: the controller answered with a real
  // PV recently enough (TEMP_STALE_MS). Anything older reports null.
  bool currentC(float* c) {
    if (!cfg_.enabled || !haveGood_ || pv_ != modbus::PV_OK) return false;
    if (millis() - tGood_ > TEMP_STALE_MS) return false;
    if (c) *c = lastC_;
    return true;
  }

  // Serial console. Returns true if the line was ours.
  bool console(const String& line) {
    if (line == "temp") { printStatus_(); return true; }
    if (line == "pressure help") {
      Serial.println("pressure | set pressure <ch 1-8> <bar at 4mA> <bar at 20mA> | set pressure off");
      Serial.println("     reads another input of the temperature's analog module (needs 'set temp ain ...')");
      return true;
    }
    if (line == "temp help") {
      Serial.println("temp | temp scan [maxaddr] | temp regs | set temp <addr 1-127> <baud> <N|E|O> [1|10] | set temp off");
      Serial.println("     set temp ain <addr 1-247> <baud> <N|E|O> <ch 1-8> <C at 4mA> <C at 20mA>   (analog-input module)");
      Serial.println("     baud: 2400 4800 9600 19200 38400; last field 1 = J/K/PT, 10 = PT.1 input");
      return true;
    }
    if (line == "temp regs") { regs_(); return true; }
    if (line == "pressure") { printPressure_(); return true; }
    if (line.startsWith("set pressure ")) {
      String rest = line.substring(13); rest.trim();
      modbus::AinChannel c = pc_;
      if (!modbus::parseAinChannel(rest.c_str(), &c)) {
        Serial.println("[PRES] REFUSED. usage: set pressure <ch 1-8> <bar at 4mA> <bar at 20mA>  |  set pressure off");
        Serial.println("       e.g. set pressure 3 0 400   (WIKA A-10 0-400 bar on IN3)");
        return true;
      }
      if (c.enabled && isAin_() && c.channel == cfg_.channel) {
        Serial.printf("[PRES] REFUSED: IN%u is the temperature input\n", (unsigned)c.channel);
        return true;
      }
      st_->setPressureModbus(rest);
      applyPressure_(c);
      Serial.println("[PRES] saved and applied (no reboot needed)");
      printPressure_();
      return true;
    }
    if (line.startsWith("temp scan")) {
      String rest = line.substring(9); rest.trim();
      long maxA = rest.length() ? rest.toInt() : 16;
      if (maxA < 1 || maxA > 127) { Serial.println("[TEMP] usage: temp scan [1..127]"); return true; }
      scan_((uint8_t)maxA);
      return true;
    }
    if (line.startsWith("set temp ")) {
      String rest = line.substring(9); rest.trim();
      modbus::Settings s = cfg_;
      if (!modbus::parseSettings(rest.c_str(), &s)) {
        Serial.println("[TEMP] REFUSED. usage: set temp <addr 1-127> <2400|4800|9600|19200|38400> <N|E|O> [1|10]  |  set temp off");
        Serial.println("       or: set temp ain <addr 1-247> <baud> <N|E|O> <ch 1-8> <C at 4mA> <C at 20mA>   e.g. set temp ain 1 19200 N 1 0 1000");
        return true;
      }
      st_->setTempModbus(rest);
      seen_ = true;
      apply_(s);
      Serial.println("[TEMP] saved and applied (no reboot needed)");
      printStatus_();
      return true;
    }
    return false;
  }

private:
  bool seen_ = false;  // 1.8.0: a module has answered, or was set by hand

  void applyPressure_(const modbus::AinChannel& c) {
    pc_ = c;
    pPending_ = false;
    pHave_ = false;
    pComm_ = COMM_NONE;
    if (!pc_.enabled) { Serial.println("[PRES] pressure: off"); return; }
    Serial.printf("[PRES] pressure: ain ch=%u 4mA=%d bar 20mA=%d bar%s\n", (unsigned)pc_.channel,
                  (int)pc_.lo, (int)pc_.hi,
                  !cfg_.enabled || !isAin_() ? " [inactive: needs 'set temp ain ...']" :
                  pc_.channel == cfg_.channel ? " [inactive: same input as temperature]" : "");
  }

  // Pressure is read only when the temperature comes from the analog module
  // (it shares its address / baud) and sits on a different input.
  bool pressureActive_() const {
    return seen_ && pc_.enabled && cfg_.enabled && isAin_() && pc_.channel != cfg_.channel;
  }

  void finishPressure_(modbus::ReplyResult r, uint16_t raw, uint8_t ex, uint32_t now) {
    Comm c = commOf_(r);
    if (c == COMM_EXCEPTION) pEx_ = ex;
    if (c == COMM_OK) {
      pOk_++;
      pRaw_ = raw;
      if (raw <= 30000) peak_.onSample(raw, now);   // 1.6.7: raw is microamps
      float v = 0;
      pPv_ = modbus::decodeAin(raw, pc_.lo, pc_.hi, &v, &pMa_);
      if (pPv_ == modbus::PV_OK) { pVal_ = modbus::clampToSpan(v, pc_.lo, pc_.hi); pTGood_ = now; pHave_ = true; }
    } else {
      pFail_++;
    }
    bool changed = c != pComm_ || (c == COMM_OK && pPv_ != pLoggedPv_);
    pComm_ = c;
    pReplyN_ = replyN_;
    if (changed) {
      pLoggedPv_ = pPv_;
      if (c == COMM_OK && pPv_ == modbus::PV_OK)
        Serial.printf("[PRES] reading OK: %.1f bar (%.3f mA)\n", pVal_, pMa_);
      else if (c == COMM_OK)
        Serial.printf("[PRES] status: %s (%.3f mA)\n", pressureStatusStr_(), pMa_);
      else
        Serial.printf("[PRES] status: %s (reply %u bytes)\n", pressureStatusStr_(), (unsigned)pReplyN_);
    }
  }

  const char* pressureStatusStr_() {
    if (!pressureActive_()) return "off";
    return commStatus_(pComm_, pPv_, pReplyN_);
  }

  void printPressure_() {
    if (!pc_.enabled) { Serial.println("pressure: off  ('set pressure <ch> <bar@4mA> <bar@20mA>' to enable)"); return; }
    float b;
    bool have = currentBar(&b);
    Serial.printf("pressure: ain ch=%u 4mA=%d bar 20mA=%d bar (module addr=%u) status=%s",
                  (unsigned)pc_.channel, (int)pc_.lo, (int)pc_.hi, (unsigned)cfg_.addr, pressureStatusStr_());
    if (have) Serial.printf(" value=%.1f bar", b); else Serial.print(" value=none");
    if (pComm_ == COMM_OK) Serial.printf(" raw=%u current=%.3f mA", (unsigned)pRaw_, pMa_);
    if (pComm_ == COMM_EXCEPTION) Serial.printf(" exception=%u", (unsigned)pEx_);
    Serial.printf(" ok=%lu fail=%lu\n", (unsigned long)pOk_, (unsigned long)pFail_);
    if (!pressureActive_()) Serial.println("      inactive: temperature must be 'set temp ain ...' on a different input");
    if (pComm_ == COMM_OK && pPv_ == modbus::PV_NO_CURRENT)
      Serial.printf("      no current: check the transmitter's 4-20 mA loop to module IN%u+/IN%u- and its 10-30 V supply\n",
                    (unsigned)pc_.channel, (unsigned)pc_.channel);
  }

  void apply_(const modbus::Settings& s) {
    cfg_ = s;
    waiting_ = false;
    polled_ = false;
    pPending_ = false;
    haveGood_ = false;
    lastComm_ = COMM_NONE;
    if (uartUp_) { Serial1.end(); uartUp_ = false; }
    if (!cfg_.enabled) {
      Serial.println("[TEMP] RS485 temperature: off");
      return;
    }
    uint32_t mode = cfg_.parity == 'E' ? SERIAL_8E1 : cfg_.parity == 'O' ? SERIAL_8O1 : SERIAL_8N1;
    Serial1.begin(cfg_.baud, mode, TEMP_RS485_RX, TEMP_RS485_TX);
    bool pinsOk = Serial1.setPins(-1, -1, -1, TEMP_RS485_DE);
    bool modeOk = Serial1.setMode(MODE_RS485_HALF_DUPLEX);   // arduino-esp32 2.0.x SerialMode: DE on RTS pin
    uartUp_ = true;
    Serial.printf("[TEMP] RS485 temperature: %s addr=%u %lu %c (UART1 tx=%d rx=%d de=%d)%s%s\n",
                  modeStr_().c_str(), (unsigned)cfg_.addr, (unsigned long)cfg_.baud, cfg_.parity,
                  TEMP_RS485_TX, TEMP_RS485_RX, TEMP_RS485_DE,
                  pinsOk ? "" : " [setPins FAILED]", modeOk ? "" : " [RS485 mode FAILED]");
  }

  enum Slot : uint8_t { SLOT_TEMP = 0, SLOT_PRESSURE = 1 };

  uint8_t slotFc_() const { return slot_ == SLOT_PRESSURE ? 0x04 : modbus::pollFc(cfg_); }

  void send_(Slot slot, uint32_t now) {
    while (Serial1.available()) Serial1.read();   // drop stray bytes before a new request
    slot_ = slot;
    uint16_t reg = slot == SLOT_PRESSURE ? (uint16_t)(pc_.channel - 1) : modbus::pollReg(cfg_);
    modbus::buildRead(cfg_.addr, reg, 1, req_, slotFc_());
    Serial1.write(req_, sizeof(req_));
    rxN_ = 0;
    replyN_ = 0;
    tSent_ = now;
    if (slot == SLOT_PRESSURE) tPSent_ = now;
    polled_ = true;
    waiting_ = true;
  }

  enum Comm : uint8_t { COMM_NONE, COMM_OK, COMM_TIMEOUT, COMM_BAD_CRC, COMM_EXCEPTION, COMM_WRONG_SLAVE, COMM_MALFORMED };

  static Comm commOf_(modbus::ReplyResult r) {
    switch (r) {
      case modbus::REPLY_OK:          return COMM_OK;
      case modbus::REPLY_INCOMPLETE:  return COMM_TIMEOUT;
      case modbus::REPLY_BAD_CRC:     return COMM_BAD_CRC;
      case modbus::REPLY_EXCEPTION:   return COMM_EXCEPTION;
      case modbus::REPLY_WRONG_SLAVE: return COMM_WRONG_SLAVE;
      default:                        return COMM_MALFORMED;
    }
  }

  static const char* commStatus_(Comm c, modbus::PvStatus pv, size_t replyN) {
    switch (c) {
      case COMM_NONE:        return "starting";
      case COMM_OK:          return modbus::pvStatusName(pv);
      case COMM_TIMEOUT:     return replyN ? "timeout_partial" : "no_reply";
      case COMM_BAD_CRC:     return "bad_crc";
      case COMM_EXCEPTION:   return "modbus_exception";
      case COMM_WRONG_SLAVE: return "wrong_address";
      default:               return "malformed";
    }
  }

  void finish_(modbus::ReplyResult r, uint16_t raw, uint8_t ex, uint32_t now) {
    Comm c = commOf_(r);
    if (c == COMM_EXCEPTION) lastEx_ = ex;
    if (c == COMM_OK) {
      okCount_++;
      if (!seen_) {
        seen_ = true;
        st_->setSensorModuleSeen();
        Serial.println("[TEMP] a sensor module answered: reported from now on");
      }
      lastRaw_ = raw;
      float v = 0;
      pv_ = isAin_() ? modbus::decodeAin(raw, cfg_.lo, cfg_.hi, &v, &lastMa_)
                     : modbus::decodePv(raw, cfg_.divisor, &v);
      if (pv_ == modbus::PV_OK) { lastC_ = v; tGood_ = now; haveGood_ = true; }
    } else {
      failCount_++;
    }
    // Log changes only, so a steady state never floods the console.
    bool changed = c != lastComm_ || (c == COMM_OK && pv_ != lastLoggedPv_);
    lastComm_ = c;
    if (changed) {
      lastLoggedPv_ = pv_;
      if (c == COMM_OK && pv_ == modbus::PV_OK && isAin_())
        Serial.printf("[TEMP] reading OK: %.1f C (%.3f mA)\n", lastC_, lastMa_);
      else if (c == COMM_OK && pv_ == modbus::PV_OK)
        Serial.printf("[TEMP] reading OK: %.1f C\n", lastC_);
      else if (c == COMM_OK && isAin_())
        Serial.printf("[TEMP] status: %s (%.3f mA)\n", statusStr_(), lastMa_);
      else
        Serial.printf("[TEMP] status: %s (reply %u bytes, echo %s)\n", statusStr_(), (unsigned)replyN_,
                      rxN_ > replyN_ ? "yes" : "no");
    }
  }

  const char* statusStr_() {
    if (!cfg_.enabled) return "off";
    return commStatus_(lastComm_, pv_, replyN_);
  }

  void printStatus_() {
    if (!cfg_.enabled) { Serial.println("temp: off  ('set temp <addr> <baud> <N|E|O> [1|10]' to enable)"); return; }
    float c;
    bool have = currentC(&c);
    Serial.printf("temp: %s addr=%u baud=%lu parity=%c status=%s",
                  modeStr_().c_str(), (unsigned)cfg_.addr, (unsigned long)cfg_.baud, cfg_.parity, statusStr_());
    if (have) Serial.printf(" value=%.1f C", c); else Serial.print(" value=none");
    if (lastComm_ == COMM_OK) Serial.printf(" raw=%u", (unsigned)lastRaw_);
    if (lastComm_ == COMM_OK && isAin_()) Serial.printf(" current=%.3f mA", lastMa_);
    if (lastComm_ == COMM_EXCEPTION) Serial.printf(" exception=%u", (unsigned)lastEx_);
    Serial.printf(" ok=%lu fail=%lu\n", (unsigned long)okCount_, (unsigned long)failCount_);
    if (lastComm_ == COMM_TIMEOUT && replyN_ == 0) {
      if (isAin_()) Serial.println("      no reply: check A+ -> module A, B- -> module B, address switch (00 = addr 1, 19200 8N1)");
      else Serial.println("      no reply: check A+ -> Multispan 15 (B+), B- -> 14 (A-), address, baud, parity");
    }
    if (lastComm_ == COMM_OK && pv_ == modbus::PV_NO_CURRENT)
      Serial.println("      no current: check Multispan 17(+)/16(-) -> module IN+/IN-, and Multispan A.OUT = PV");
  }

  bool isAin_() const { return cfg_.kind == modbus::KIND_AIN; }

  String modeStr_() const {
    if (isAin_())
      return "ain ch=" + String(cfg_.channel) + " 4mA=" + String(cfg_.lo) + "C 20mA=" + String(cfg_.hi) + "C";
    return "multispan div=" + String(cfg_.divisor);
  }

  // One bounded, blocking single-register read. Operator commands only.
  modbus::ReplyResult readOnce_(uint8_t a, uint8_t fc, uint16_t reg, uint16_t* raw, uint8_t* ex, size_t* replyBytes) {
#if WATCHDOG_ENABLE
    esp_task_wdt_reset();
#endif
    while (Serial1.available()) Serial1.read();
    uint8_t req[8];
    modbus::buildRead(a, reg, 1, req, fc);
    Serial1.write(req, sizeof(req));
    uint8_t b[16];
    size_t n = 0, off = 0;
    uint32_t t0 = millis();
    modbus::ReplyResult r = modbus::REPLY_INCOMPLETE;
    while (millis() - t0 < TEMP_REPLY_TIMEOUT_MS) {
      while (Serial1.available() && n < sizeof(b)) b[n++] = (uint8_t)Serial1.read();
      bool more = false;
      off = modbus::skipEcho(b, n, req, &more);
      r = more ? modbus::REPLY_INCOMPLETE : modbus::parseReadOne(b + off, n - off, a, raw, ex, fc);
      if (r != modbus::REPLY_INCOMPLETE) break;
      delay(2);
    }
    if (replyBytes) *replyBytes = n >= off ? n - off : 0;
    return r;
  }

  // Dump registers 0..7 (FC 04 and FC 03) at the configured address, to find
  // which register follows the signal. Operator-typed only; bounded.
  void regs_() {
    if (!cfg_.enabled) { Serial.println("[TEMP] off -- 'set temp ...' first"); return; }
    waiting_ = false;
    const uint8_t fcs[2] = {0x04, 0x03};
    for (int f = 0; f < 2; f++) {
      Serial.printf("[TEMP] addr %u FC%02X:", (unsigned)cfg_.addr, (unsigned)fcs[f]);
      for (uint16_t reg = 0; reg < 8; reg++) {
        uint16_t raw = 0; uint8_t ex = 0; size_t nb = 0;
        modbus::ReplyResult r = readOnce_(cfg_.addr, fcs[f], reg, &raw, &ex, &nb);
        if (r == modbus::REPLY_OK) Serial.printf(" r%u=%d", (unsigned)reg, (int)(int16_t)raw);
        else if (r == modbus::REPLY_EXCEPTION) Serial.printf(" r%u=ex%u", (unsigned)reg, (unsigned)ex);
        else Serial.printf(" r%u=--(%u)", (unsigned)reg, (unsigned)nb);
      }
      Serial.println();
    }
    polled_ = false;
    pPending_ = false;
  }

  // Bounded, blocking probe of addresses 1..maxA at the current baud/parity.
  // Operator-typed only. ~TEMP_REPLY_TIMEOUT_MS per address.
  void scan_(uint8_t maxA) {
    if (!cfg_.enabled) { Serial.println("[TEMP] off -- 'set temp ...' first"); return; }
    Serial.printf("[TEMP] scanning addresses 1..%u at %lu %c ...\n", (unsigned)maxA, (unsigned long)cfg_.baud, cfg_.parity);
    waiting_ = false;
    int found = 0;
    for (uint8_t a = 1; a <= maxA; a++) {
#if WATCHDOG_ENABLE
      esp_task_wdt_reset();
#endif
      uint16_t raw = 0;
      uint8_t ex = 0;
      size_t n = 0;
      modbus::ReplyResult r = readOnce_(a, modbus::pollFc(cfg_), modbus::pollReg(cfg_), &raw, &ex, &n);
      if (r == modbus::REPLY_OK || r == modbus::REPLY_EXCEPTION) {
        found++;
        if (r == modbus::REPLY_OK) Serial.printf("  addr %u answered: FC%02X reg%u=%d\n", (unsigned)a,
                                                 (unsigned)modbus::pollFc(cfg_), (unsigned)modbus::pollReg(cfg_), (int)(int16_t)raw);
        else Serial.printf("  addr %u answered with exception %u\n", (unsigned)a, (unsigned)ex);
      } else if (n) {
        Serial.printf("  addr %u: %u bytes, not a valid reply (baud/parity mismatch?)\n", (unsigned)a, (unsigned)n);
      }
    }
    Serial.printf("[TEMP] scan done: %d device(s) answered\n", found);
    polled_ = false;   // poll the configured address straight away
    pPending_ = false;
  }

  Store* st_ = nullptr;
  modbus::Settings cfg_;
  bool uartUp_ = false, waiting_ = false, polled_ = false, haveGood_ = false;
  uint8_t rx_[16];   // fits echo (8) + reply (7)
  uint8_t req_[8] = {0};
  size_t rxN_ = 0, replyN_ = 0;
  uint32_t tSent_ = 0, tGood_ = 0, okCount_ = 0, failCount_ = 0;
  uint16_t lastRaw_ = 0;
  uint8_t lastEx_ = 0;
  float lastC_ = 0, lastMa_ = 0;
  modbus::PvStatus pv_ = modbus::PV_OK, lastLoggedPv_ = modbus::PV_OK;
  Comm lastComm_ = COMM_NONE;
  // 1.6.6 pressure (second input on the same module)
  modbus::AinChannel pc_;
  Slot slot_ = SLOT_TEMP;
  bool pPending_ = false, pHave_ = false;
  uint32_t tCycle_ = 0, tDone_ = 0, pTGood_ = 0, pOk_ = 0, pFail_ = 0;
  uint16_t pRaw_ = 0;
  uint8_t pEx_ = 0;
  size_t pReplyN_ = 0;
  float pVal_ = 0, pMa_ = 0;
  modbus::PvStatus pPv_ = modbus::PV_OK, pLoggedPv_ = modbus::PV_OK;
  Comm pComm_ = COMM_NONE;
  // 1.6.7 peak per stroke
  PressurePeakTracker peak_;
  bool sigInit_ = false;
  uint32_t sigCounted_ = 0, sigTooSoon_ = 0, tPSent_ = 0;
};

#endif  // TEMP_MODBUS_ENABLE
