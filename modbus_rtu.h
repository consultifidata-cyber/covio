// ============================================================================
// modbus_rtu.h — Modbus RTU framing + Multispan PTC-1202A-M1 value decoding
// ----------------------------------------------------------------------------
// Pure functions, no Arduino / ESP-IDF dependency, so the host test
// (test/native_cpp/test_modbus_rtu.cpp) compiles this header directly.
// The UART / RS485 side lives in temp_modbus.h.
//
// Facts used here (Multispan PTC-1202A-M1 datasheet, Modbus table, page 6):
//   - Read function 0x03 / 0x04, write 0x06 / 0x10.
//   - Process Value (PV) = register 0. Data type "Sign integer" (dAtA=SInt):
//     J / K / PT-100 -> value is degrees C as-is; PT.1 -> value / 10.
//   - PV sentinel values: 32101 initialisation, 32102 sensor open,
//     32103 sensor reverse, 32104 over range, 32105 input below SLL;
//     32100 = parameter not available.
//
// Second source (1.6.5, Auto Profile): an analog-input Modbus module between
// the board and the Multispan, e.g. veawe.io UIO-4IN-20mA. Multispan 4-20 mA
// retransmission out (terminals 17+/16-, menu A.OUT=PV, rLr/rHr = degrees C at
// 4/20 mA) -> module INn. Module: FC 04 input register 3000n = channel n raw,
// int16 in 0.001 mA (4 mA = 4000). Rotary switch 00 = address 1, 19200 8N1.
// ============================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace modbus {

// CRC-16/MODBUS (poly 0xA001 reflected, init 0xFFFF). Transmitted low byte first.
inline uint16_t crc16(const uint8_t* p, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
  }
  return crc;
}

// Build a read request: 0x03 (holding registers, default) or 0x04 (input
// registers). Always 8 bytes.
inline void buildRead(uint8_t addr, uint16_t reg, uint16_t count, uint8_t out[8], uint8_t fc = 0x03) {
  out[0] = addr;
  out[1] = fc;
  out[2] = (uint8_t)(reg >> 8);
  out[3] = (uint8_t)(reg & 0xFF);
  out[4] = (uint8_t)(count >> 8);
  out[5] = (uint8_t)(count & 0xFF);
  uint16_t c = crc16(out, 6);
  out[6] = (uint8_t)(c & 0xFF);
  out[7] = (uint8_t)(c >> 8);
}

// Some RS485 transceivers keep the receiver on while transmitting, so the
// request comes back as an echo ahead of the slave's reply. If the buffer
// starts with (a prefix of) the request just sent, return how many bytes to
// skip (8), or set *waitMore while only part of the echo has arrived.
// A real reply differs from the request by byte 2 (byte count 0x02 vs the
// register's high byte 0x00), so the two cannot be confused past 2 bytes.
inline size_t skipEcho(const uint8_t* b, size_t n, const uint8_t req[8], bool* waitMore) {
  *waitMore = false;
  size_t m = n < 8 ? n : 8;
  if (m == 0) return 0;
  for (size_t i = 0; i < m; i++) if (b[i] != req[i]) return 0;
  if (n < 8) { *waitMore = true; return 0; }
  return 8;
}

enum ReplyResult : uint8_t {
  REPLY_INCOMPLETE = 0,  // not enough bytes yet -- keep waiting
  REPLY_OK,              // *value holds the 16-bit register
  REPLY_EXCEPTION,       // slave answered with an exception; *exCode set
  REPLY_BAD_CRC,
  REPLY_WRONG_SLAVE,     // a frame from another address / garbage on the bus
  REPLY_MALFORMED,
};

// Parse the reply to a single-register read with function fc (0x03 / 0x04).
// OK frame:        addr fc 02 hi lo crcL crcH       (7 bytes)
// Exception frame: addr fc|0x80 code crcL crcH      (5 bytes)
inline ReplyResult parseReadOne(const uint8_t* b, size_t n, uint8_t addr,
                                uint16_t* value, uint8_t* exCode, uint8_t fc = 0x03) {
  if (n < 5) return REPLY_INCOMPLETE;
  if (b[0] != addr) return REPLY_WRONG_SLAVE;
  if (b[1] == (uint8_t)(fc | 0x80)) {
    uint16_t c = crc16(b, 3);
    if (b[3] != (uint8_t)(c & 0xFF) || b[4] != (uint8_t)(c >> 8)) return REPLY_BAD_CRC;
    if (exCode) *exCode = b[2];
    return REPLY_EXCEPTION;
  }
  if (b[1] != fc) return REPLY_MALFORMED;
  if (n < 7) return REPLY_INCOMPLETE;
  if (b[2] != 2) return REPLY_MALFORMED;
  uint16_t c = crc16(b, 5);
  if (b[5] != (uint8_t)(c & 0xFF) || b[6] != (uint8_t)(c >> 8)) return REPLY_BAD_CRC;
  if (value) *value = (uint16_t)((b[3] << 8) | b[4]);
  return REPLY_OK;
}

// ---- Multispan PV decoding --------------------------------------------------
enum PvStatus : uint8_t {
  PV_OK = 0,
  PV_INIT,          // 32101
  PV_SENSOR_OPEN,   // 32102
  PV_SENSOR_REV,    // 32103
  PV_OVER_RANGE,    // 32104
  PV_UNDER_SLL,     // 32105
  PV_NOT_AVAIL,     // 32100
  PV_NO_CURRENT,    // analog module: loop below 3.6 mA (wire open / A.OUT off)
  PV_OVER_CURRENT,  // analog module: loop above 21 mA
};

inline const char* pvStatusName(PvStatus s) {
  switch (s) {
    case PV_OK:          return "ok";
    case PV_INIT:        return "initialising";
    case PV_SENSOR_OPEN: return "sensor_open";
    case PV_SENSOR_REV:  return "sensor_reversed";
    case PV_OVER_RANGE:  return "over_range";
    case PV_UNDER_SLL:   return "under_range";
    case PV_NOT_AVAIL:   return "not_available";
    case PV_NO_CURRENT:  return "no_current";
    case PV_OVER_CURRENT: return "over_current";
  }
  return "unknown";
}

// raw = register 0 as read; divisor = 1 (J/K/PT) or 10 (PT.1).
// On PV_OK, *celsius holds the temperature; otherwise it is untouched.
inline PvStatus decodePv(uint16_t raw, uint16_t divisor, float* celsius) {
  switch (raw) {
    case 32100: return PV_NOT_AVAIL;
    case 32101: return PV_INIT;
    case 32102: return PV_SENSOR_OPEN;
    case 32103: return PV_SENSOR_REV;
    case 32104: return PV_OVER_RANGE;
    case 32105: return PV_UNDER_SLL;
    default: break;
  }
  int16_t v = (int16_t)raw;  // "Sign integer"
  if (celsius) *celsius = (float)v / (float)(divisor ? divisor : 1);
  return PV_OK;
}

// ---- Analog-module decoding (4-20 mA loop) ---------------------------------
// raw = channel register, int16 in 0.001 mA. lo/hi = degrees C at 4 / 20 mA
// (Multispan rLr / rHr). NAMUR NE43-style limits: < 3.6 mA = no current
// (open loop, wrong terminals, A.OUT not on PV), > 21 mA = over range.
// On PV_OK, *celsius holds the temperature; *mA is always set when non-null.
inline PvStatus decodeAin(uint16_t raw, int16_t lo, int16_t hi, float* celsius, float* mA) {
  float ma = (float)(int16_t)raw / 1000.0f;
  if (mA) *mA = ma;
  if (ma < 3.6f) return PV_NO_CURRENT;
  if (ma > 21.0f) return PV_OVER_CURRENT;
  if (celsius) *celsius = (float)lo + ((float)hi - (float)lo) * (ma - 4.0f) / 16.0f;
  return PV_OK;
}

// ---- Settings string, persisted in NVS --------------------------------------
// Multispan direct: "<addr> <baud> <N|E|O> [div]"  e.g. "1 9600 N 1".
// Analog module:    "ain <addr> <baud> <N|E|O> <ch 1-8> <lo> <hi>"
//                   e.g. "ain 1 19200 N 1 0 1000" (IN1, 4 mA = 0 C, 20 mA = 1000 C).
// "off" disables polling.
enum Kind : uint8_t { KIND_MULTISPAN = 0, KIND_AIN = 1 };

struct Settings {
  bool     enabled = true;
  uint8_t  kind    = KIND_MULTISPAN;
  uint8_t  addr    = 1;      // Multispan factory default
  uint32_t baud    = 9600;   // Multispan factory default
  char     parity  = 'N';    // Multispan factory default
  uint16_t divisor = 1;      // 1 = J/K/PT, 10 = PT.1   (Multispan only)
  uint8_t  channel = 1;      // module input 1..8       (ain only)
  int16_t  lo      = 0;      // degrees C at 4 mA       (ain only)
  int16_t  hi      = 1000;   // degrees C at 20 mA      (ain only)
};

// Function code and register to poll for these settings.
inline uint8_t  pollFc(const Settings& s)  { return s.kind == KIND_AIN ? 0x04 : 0x03; }
inline uint16_t pollReg(const Settings& s) { return s.kind == KIND_AIN ? (uint16_t)(s.channel - 1) : 0; }

// Signed decimal integer; advances *ps past it. false on no digits / overflow.
inline bool parseInt_(const char** ps, long* out) {
  const char* s = *ps;
  bool neg = false;
  if (*s == '-') { neg = true; s++; }
  if (*s < '0' || *s > '9') return false;
  long v = 0;
  while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); if (v > 1000000L) return false; s++; }
  *out = neg ? -v : v;
  *ps = s;
  return true;
}

inline bool validBaud(uint32_t b) {
  return b == 2400 || b == 4800 || b == 9600 || b == 19200 || b == 38400;
}

// Parses s into out. Returns false (out untouched) on anything invalid, so a
// typo can never be stored or applied.
inline bool parseSettings(const char* s, Settings* out) {
  if (!s || !out) return false;
  while (*s == ' ') s++;
  if (s[0] == 'o' && s[1] == 'f' && s[2] == 'f' && (s[3] == 0 || s[3] == ' ')) {
    Settings t = *out;
    t.enabled = false;
    *out = t;
    return true;
  }
  if (s[0] == 'a' && s[1] == 'i' && s[2] == 'n' && s[3] == ' ') {
    s += 3;
    long v[6] = {0, 0, 0, 0, 0, 0};   // addr baud (parity) ch lo hi
    char p = 0;
    for (int i = 0; i < 6; i++) {
      if (*s != ' ') return false;
      while (*s == ' ') s++;
      if (i == 2) {
        p = *s;
        if (p == 'n') p = 'N';
        if (p == 'e') p = 'E';
        if (p == 'o') p = 'O';
        if (p != 'N' && p != 'E' && p != 'O') return false;
        s++;
        continue;
      }
      if (!parseInt_(&s, &v[i])) return false;
    }
    while (*s == ' ') s++;
    if (*s != 0) return false;
    if (v[0] < 1 || v[0] > 247) return false;
    if (!validBaud((uint32_t)v[1]) || v[1] < 0) return false;
    if (v[3] < 1 || v[3] > 8) return false;
    if (v[4] < -1999 || v[4] > 9999 || v[5] < -1999 || v[5] > 9999 || v[4] == v[5]) return false;
    Settings t;
    t.enabled = true;
    t.kind    = KIND_AIN;
    t.addr    = (uint8_t)v[0];
    t.baud    = (uint32_t)v[1];
    t.parity  = p;
    t.channel = (uint8_t)v[3];
    t.lo      = (int16_t)v[4];
    t.hi      = (int16_t)v[5];
    *out = t;
    return true;
  }
  unsigned long nums[2] = {0, 0};
  for (int i = 0; i < 2; i++) {
    if (*s < '0' || *s > '9') return false;
    unsigned long v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (unsigned long)(*s - '0'); if (v > 1000000UL) return false; s++; }
    if (*s != ' ') return false;
    while (*s == ' ') s++;
    nums[i] = v;
  }
  char p = *s;
  if (p == 'n') p = 'N';
  if (p == 'e') p = 'E';
  if (p == 'o') p = 'O';
  if (p != 'N' && p != 'E' && p != 'O') return false;
  s++;
  unsigned long div = 1;
  if (*s == ' ') {
    while (*s == ' ') s++;
    if (*s) {
      if (*s < '0' || *s > '9') return false;
      div = 0;
      while (*s >= '0' && *s <= '9') { div = div * 10 + (unsigned long)(*s - '0'); if (div > 1000UL) return false; s++; }
    }
  }
  while (*s == ' ') s++;
  if (*s != 0) return false;
  if (nums[0] < 1 || nums[0] > 127) return false;   // Multispan: slave address 1..127
  if (!validBaud((uint32_t)nums[1])) return false;
  if (div != 1 && div != 10) return false;
  Settings t;
  t.enabled = true;
  t.addr    = (uint8_t)nums[0];
  t.baud    = (uint32_t)nums[1];
  t.parity  = p;
  t.divisor = (uint16_t)div;
  *out = t;
  return true;
}

// ---- 1.6.6: a second input on the same analog module (pressure) -----------
// Auto Profile: WIKA A-10 pressure transmitter (4-20 mA, 0-400 bar) on IN3 of
// the module the temperature is already polled from, so it shares that
// module's address / baud / parity. Settings string:
//   "<ch 1-8> <value at 4mA> <value at 20mA>"   e.g. "3 0 400"
//   "off"
struct AinChannel {
  bool    enabled = false;
  uint8_t channel = 3;
  int16_t lo      = 0;     // engineering units at 4 mA
  int16_t hi      = 400;   // engineering units at 20 mA
};

// Parses s into out. false (out untouched) on anything invalid.
inline bool parseAinChannel(const char* s, AinChannel* out) {
  if (!s || !out) return false;
  while (*s == ' ') s++;
  if (s[0] == 'o' && s[1] == 'f' && s[2] == 'f') {
    const char* t = s + 3;
    while (*t == ' ') t++;
    if (*t != 0) return false;
    AinChannel c = *out;
    c.enabled = false;
    *out = c;
    return true;
  }
  long v[3] = {0, 0, 0};
  for (int i = 0; i < 3; i++) {
    if (i > 0) {
      if (*s != ' ') return false;
      while (*s == ' ') s++;
    }
    if (!parseInt_(&s, &v[i])) return false;
  }
  while (*s == ' ') s++;
  if (*s != 0) return false;
  if (v[0] < 1 || v[0] > 8) return false;
  if (v[1] < -1999 || v[1] > 9999 || v[2] < -1999 || v[2] > 9999 || v[1] == v[2]) return false;
  AinChannel c;
  c.enabled = true;
  c.channel = (uint8_t)v[0];
  c.lo      = (int16_t)v[1];
  c.hi      = (int16_t)v[2];
  *out = c;
  return true;
}

// A transmitter at rest sits a little either side of 4 mA (the A-10 read
// 3.92 mA unpressurised), which scales to a small negative value. Inside the
// valid 3.6..21 mA band the value is held to the configured span, so the
// portal shows 0 bar rather than -2.0 bar; the raw mA is reported alongside.
inline float clampToSpan(float v, int16_t lo, int16_t hi) {
  float mn = lo < hi ? (float)lo : (float)hi;
  float mx = lo < hi ? (float)hi : (float)lo;
  return v < mn ? mn : v > mx ? mx : v;
}

}  // namespace modbus
