// ============================================================================
// analog_ai.h -- 4-20 mA inputs read over RS485 (Modbus RTU), record_type 3.
//
// PURE LOGIC, no Arduino: CRC, the request frame, the reply parser, how a
// current is judged, and how one reading is packed into the 36-byte QRow.
// The serial driver is analog_rs485.h; the tests are
// test/native_cpp/test_analog_ai.cpp.
//
// THE MODULE (frozen 7 Dec 2026, wiring in deploy/miki-wire/wiring/
// ANALOG_RS485.md): veawe UIO-4IN-20mA, address switch 00 -> Modbus address 1,
// 19200 8-N-1. Its manual: input registers 30001-30004 (function 04) hold
// AI1..AI4 as int16 in 0.001 mA, so 4 mA reads 4000 and 20 mA reads 20000.
// 30001 is register 0 on the wire (Modicon numbering).
//
// HOW A READING TRAVELS. One record_type 3 row, the SAME 36-byte QRow as
// telemetry and station events, so the queue, its CRC, checkpoints and replay
// are untouched and a reading taken during a Wi-Fi outage is sent later, like
// a stroke:
//
//   totalizer (u64) -> four u16 currents in microamps, channel 1 in the low
//                      16 bits; 0xFFFF = no value (the module did not answer)
//   quality   (u16) -> low byte: 2 bits per channel, the verdict (AiStatus);
//                      high byte: the Modbus exception code, 0 = none
//   rssi_abs  (u16) -> the module's Modbus address
//
// On the wire the row NEVER carries a `totalizer` key, exactly like a station
// row: a receiver that reads counts by (boot_id, ts, totalizer) can never take
// a current for a stroke count.
//
// A VALUE IS NEVER INVENTED. A channel with a broken wire, a current past the
// top of the range, or no answer from the module is sent as that verdict, not
// as 0 -- 0 bar and "the pressure wire is cut" are different facts.
// ============================================================================
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RECORD_TYPE_ANALOG 3

namespace ai {

static const int kChannels = 4;
static const uint16_t kNoValue = 0xFFFF;

// Frozen limits (NAMUR NE 43 style): a live 4-20 mA loop never sits below
// 3.6 mA, so anything under it is an open loop; above 20.5 mA is past the
// transmitter's range.
static const uint16_t kWireBrokenBelowUa = 3600;
static const uint16_t kOverRangeAboveUa = 20500;

enum AiStatus : uint8_t {
  AI_OK = 0,
  AI_WIRE_BROKEN = 1,
  AI_OVER_RANGE = 2,
  AI_NO_ANSWER = 3,
};

inline const char* statusName(uint8_t s) {
  switch (s & 3) {
    case AI_OK: return "ok";
    case AI_WIRE_BROKEN: return "wire_broken";
    case AI_OVER_RANGE: return "over_range";
    default: return "no_answer";
  }
}

// ---- Modbus RTU ------------------------------------------------------------

inline uint16_t crc16(const uint8_t* p, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
  }
  return crc;
}

// Function 04, Read Input Registers. Always 8 bytes.
inline void buildReadInput(uint8_t addr, uint16_t start, uint16_t count, uint8_t out[8]) {
  out[0] = addr;
  out[1] = 0x04;
  out[2] = (uint8_t)(start >> 8);
  out[3] = (uint8_t)(start & 0xFF);
  out[4] = (uint8_t)(count >> 8);
  out[5] = (uint8_t)(count & 0xFF);
  uint16_t c = crc16(out, 6);
  out[6] = (uint8_t)(c & 0xFF);  // CRC goes low byte first
  out[7] = (uint8_t)(c >> 8);
}

enum ParseResult : uint8_t {
  PARSE_OK = 0,
  PARSE_INCOMPLETE,  // keep reading
  PARSE_EXCEPTION,   // the module answered with a Modbus exception
  PARSE_BAD,         // wrong address/function/length or CRC: not a usable answer
};

// Parse a reply to buildReadInput(addr, _, count). Bytes before the reply
// (line noise, an echo) are not skipped: the driver empties the receive buffer
// before it asks, so the reply starts at buf[0].
inline ParseResult parseReadInput(const uint8_t* buf, size_t len, uint8_t addr, uint16_t count,
                                  uint16_t* regs, uint8_t* exceptionCode) {
  if (exceptionCode) *exceptionCode = 0;
  if (len < 5) return PARSE_INCOMPLETE;
  if (buf[0] != addr) return PARSE_BAD;
  if (buf[1] == (0x04 | 0x80)) {
    if (crc16(buf, 3) != (uint16_t)(buf[3] | (buf[4] << 8))) return PARSE_BAD;
    if (exceptionCode) *exceptionCode = buf[2];
    return PARSE_EXCEPTION;
  }
  if (buf[1] != 0x04) return PARSE_BAD;
  if (buf[2] != count * 2) return PARSE_BAD;
  size_t need = 3 + (size_t)count * 2 + 2;
  if (len < need) return PARSE_INCOMPLETE;
  uint16_t got = (uint16_t)(buf[need - 2] | (buf[need - 1] << 8));
  if (crc16(buf, need - 2) != got) return PARSE_BAD;
  for (uint16_t i = 0; i < count; i++) regs[i] = (uint16_t)((buf[3 + i * 2] << 8) | buf[4 + i * 2]);
  return PARSE_OK;
}

// Find the reply anywhere in what the port received. Some RS485 transceivers
// with automatic direction hear their own request (an 8-byte echo), and the
// line can carry a stray byte as it turns round; both arrive AFTER the driver
// emptied the receive buffer, so a reply is looked for at every offset. Only a
// frame whose CRC checks is believed, so an echo (function 04, byte count 0)
// or noise can never pass for an answer. PARSE_INCOMPLETE: nothing usable yet
// -- keep reading until the timeout, then judge by whether any byte came.
inline ParseResult scanReply(const uint8_t* buf, size_t len, uint8_t addr, uint16_t count,
                             uint16_t* regs, uint8_t* exceptionCode) {
  if (exceptionCode) *exceptionCode = 0;
  for (size_t off = 0; off + 5 <= len; off++) {
    if (buf[off] != addr) continue;
    uint8_t exc = 0;
    ParseResult r = parseReadInput(buf + off, len - off, addr, count, regs, &exc);
    if (r == PARSE_OK) return PARSE_OK;
    if (r == PARSE_EXCEPTION) {
      if (exceptionCode) *exceptionCode = exc;
      return PARSE_EXCEPTION;
    }
  }
  return PARSE_INCOMPLETE;
}

// ---- judging and packing a reading ------------------------------------------

// The module's register is int16 in 0.001 mA; a negative reading (offset
// below zero) is an open loop like any other current under 3.6 mA.
inline uint16_t regToUa(uint16_t reg) {
  int16_t v = (int16_t)reg;
  return v < 0 ? 0 : (uint16_t)v;
}

inline uint8_t judge(uint16_t ua) {
  if (ua < kWireBrokenBelowUa) return AI_WIRE_BROKEN;
  if (ua > kOverRangeAboveUa) return AI_OVER_RANGE;
  return AI_OK;
}

struct Reading {
  bool answered;              // the module replied with good registers
  uint8_t address;            // the Modbus address asked
  uint8_t exceptionCode;      // 0 unless the module refused with an exception
  uint16_t ua[kChannels];     // kNoValue when !answered
  uint8_t status[kChannels];  // AiStatus per channel
};

inline Reading fromRegisters(uint8_t address, const uint16_t regs[kChannels]) {
  Reading r;
  r.answered = true;
  r.address = address;
  r.exceptionCode = 0;
  for (int i = 0; i < kChannels; i++) {
    r.ua[i] = regToUa(regs[i]);
    r.status[i] = judge(r.ua[i]);
  }
  return r;
}

inline Reading noAnswer(uint8_t address, uint8_t exceptionCode) {
  Reading r;
  r.answered = false;
  r.address = address;
  r.exceptionCode = exceptionCode;
  for (int i = 0; i < kChannels; i++) {
    r.ua[i] = kNoValue;
    r.status[i] = AI_NO_ANSWER;
  }
  return r;
}

struct Packed {
  uint64_t values;
  uint16_t quality;
  uint16_t aux;
};

inline Packed pack(const Reading& r) {
  Packed p;
  p.values = 0;
  uint8_t st = 0;
  for (int i = 0; i < kChannels; i++) {
    p.values |= (uint64_t)r.ua[i] << (16 * i);
    st |= (uint8_t)((r.status[i] & 3) << (2 * i));
  }
  p.quality = (uint16_t)(st | ((uint16_t)r.exceptionCode << 8));
  p.aux = r.address;
  return p;
}

inline Reading unpack(const Packed& p) {
  Reading r;
  r.address = (uint8_t)(p.aux & 0xFF);
  r.exceptionCode = (uint8_t)(p.quality >> 8);
  r.answered = false;
  for (int i = 0; i < kChannels; i++) {
    r.ua[i] = (uint16_t)(p.values >> (16 * i));
    r.status[i] = (uint8_t)((p.quality >> (2 * i)) & 3);
    if (r.status[i] != AI_NO_ANSWER) r.answered = true;
  }
  return r;
}

// The record's payload keys, after schema_version/record_type/boot_id/seq/ts:
//   "ai_ua":[4012,12000,null,null],"ai_st":["ok","ok","wire_broken","no_answer"],
//   "ai_addr":1,"ai_exc":0
// A value with no answer is JSON null, never 0. Returns the length written, or
// -1 when `cap` is too small (nothing usable is left in `out`).
inline int payloadJson(const Packed& p, char* out, size_t cap) {
  Reading r = unpack(p);
  size_t n = 0;
  int w = snprintf(out, cap, "\"ai_ua\":[");
  if (w < 0 || (size_t)w >= cap) return -1;
  n += (size_t)w;
  for (int i = 0; i < kChannels; i++) {
    if (r.status[i] == AI_NO_ANSWER || r.ua[i] == kNoValue)
      w = snprintf(out + n, cap - n, "%snull", i ? "," : "");
    else
      w = snprintf(out + n, cap - n, "%s%u", i ? "," : "", (unsigned)r.ua[i]);
    if (w < 0 || (size_t)w >= cap - n) return -1;
    n += (size_t)w;
  }
  w = snprintf(out + n, cap - n, "],\"ai_st\":[");
  if (w < 0 || (size_t)w >= cap - n) return -1;
  n += (size_t)w;
  for (int i = 0; i < kChannels; i++) {
    w = snprintf(out + n, cap - n, "%s\"%s\"", i ? "," : "", statusName(r.status[i]));
    if (w < 0 || (size_t)w >= cap - n) return -1;
    n += (size_t)w;
  }
  w = snprintf(out + n, cap - n, "],\"ai_addr\":%u,\"ai_exc\":%u", (unsigned)r.address,
               (unsigned)r.exceptionCode);
  if (w < 0 || (size_t)w >= cap - n) return -1;
  n += (size_t)w;
  return (int)n;
}

}  // namespace ai
