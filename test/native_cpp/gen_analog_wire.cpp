// gen_analog_wire.cpp -- the 1.7.0 wire contract, from module bytes to JSON.
//
// Starts from the bytes a UIO-4IN-20mA puts on RS485 (a function-04 reply, or
// an exception, or silence), runs them through the SAME path the board runs --
// parseReadInput -> fromRegisters/noAnswer -> pack into the 36-byte row ->
// unpack -> payloadJson, framed exactly as Telemetry::toJson frames a
// record_type 3 row -- and prints one JSON array of records.
//
// Covio keeps the printed array as a fixture
// (src/lib/devices/analog/firmware-1.7.0-records.json) and its parser must
// read every record to the values listed beside it. If this output changes,
// the platform fixture must change with it, in both repositories.
//
//   g++ -std=c++14 -O1 -Wall -I. -I../.. gen_analog_wire.cpp -o gen && ./gen
#include <stdio.h>
#include <string.h>

#include "analog_ai.h"

using namespace ai;

static int g_fail = 0;

// A function-04 reply for 4 registers, CRC appended low byte first.
static size_t reply(uint8_t addr, const uint16_t regs[4], uint8_t out[13]) {
  out[0] = addr;
  out[1] = 0x04;
  out[2] = 8;
  for (int i = 0; i < 4; i++) {
    out[3 + 2 * i] = (uint8_t)(regs[i] >> 8);
    out[4 + 2 * i] = (uint8_t)(regs[i] & 0xFF);
  }
  uint16_t c = crc16(out, 11);
  out[11] = (uint8_t)(c & 0xFF);
  out[12] = (uint8_t)(c >> 8);
  return 13;
}

static size_t exceptionReply(uint8_t addr, uint8_t code, uint8_t out[5]) {
  out[0] = addr;
  out[1] = 0x84;
  out[2] = code;
  uint16_t c = crc16(out, 3);
  out[3] = (uint8_t)(c & 0xFF);
  out[4] = (uint8_t)(c >> 8);
  return 5;
}

// What the board does with one answer (analog_rs485.h + telemetry.h).
static void emit(bool first, uint32_t seq, uint32_t ts, const Reading& reading) {
  // Through the queue row and back, as the board stores it in flash.
  Packed p = pack(reading);
  Packed stored = {p.values, p.quality, p.aux};
  char fields[160];
  if (payloadJson(stored, fields, sizeof(fields)) < 0) {
    fprintf(stderr, "payloadJson overflow at seq %u\n", (unsigned)seq);
    g_fail++;
    fields[0] = 0;
  }
  printf("%s\n  {\"schema_version\":1,\"record_type\":%d,\"boot_id\":7,\"seq\":%u,\"ts\":%u",
         first ? "" : ",", RECORD_TYPE_ANALOG, (unsigned)seq, (unsigned)ts);
  if (fields[0]) printf(",%s", fields);
  printf("}");
}

static Reading fromBytes(const uint8_t* buf, size_t len, uint8_t addr) {
  uint16_t regs[4] = {0, 0, 0, 0};
  uint8_t exc = 0;
  ParseResult r = parseReadInput(buf, len, addr, 4, regs, &exc);
  if (r == PARSE_OK) return fromRegisters(addr, regs);
  if (r == PARSE_EXCEPTION) return noAnswer(addr, exc);
  return noAnswer(addr, 0);
}

int main() {
  uint8_t buf[16];
  printf("[");
  // 1 · all three sensors fine; CH4 unused (no loop -> 0 mA -> wire broken).
  {
    const uint16_t regs[4] = {9600, 6000, 12000, 0};
    emit(true, 101, 1000, fromBytes(buf, reply(1, regs, buf), 1));
  }
  // 2 · the edges: exactly 4 mA, exactly 20 mA, just under the broken line,
  //     just over the range line.
  {
    const uint16_t regs[4] = {4000, 20000, 3599, 20501};
    emit(false, 102, 1010, fromBytes(buf, reply(1, regs, buf), 1));
  }
  // 3 · the module's own exception (illegal data address).
  emit(false, 103, 1020, fromBytes(buf, exceptionReply(1, 0x02, buf), 1));
  // 4 · silence: nothing on the line.
  emit(false, 104, 1030, fromBytes(buf, 0, 1));
  // 5 · a reply with a bad CRC is not believed.
  {
    const uint16_t regs[4] = {9600, 6000, 12000, 0};
    size_t n = reply(1, regs, buf);
    buf[n - 1] ^= 0xFF;
    emit(false, 105, 1040, fromBytes(buf, n, 1));
  }
  // 6 · module at address 5, 0.001 mA resolution kept.
  {
    const uint16_t regs[4] = {4001, 19999, 11234, 15678};
    emit(false, 106, 1050, fromBytes(buf, reply(5, regs, buf), 5));
  }
  printf("\n]\n");
  return g_fail ? 1 : 0;
}
