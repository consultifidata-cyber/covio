// ============================================================================
// test_analog_ai.cpp — 4-20 mA over RS485 (analog_ai.h), firmware 1.7.0.
//
// Build/run (Docker, no host compiler on the Windows laptop):
//   docker run --rm -v "$PWD":/w -w /w/test/native_cpp gcc:13 sh -c
//     "g++ -std=c++14 -Wall -Wextra -I../.. test_analog_ai.cpp -o /tmp/t && /tmp/t"
// ============================================================================
#include <cstdio>
#include <cstring>

#include "analog_ai.h"

static int failures = 0;
#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                 \
    }                                                             \
  } while (0)

// A reply as the module would send it: addr, 04, byte count, registers, CRC.
static size_t reply(uint8_t addr, const uint16_t* regs, int n, uint8_t* out) {
  out[0] = addr;
  out[1] = 0x04;
  out[2] = (uint8_t)(n * 2);
  for (int i = 0; i < n; i++) {
    out[3 + i * 2] = (uint8_t)(regs[i] >> 8);
    out[4 + i * 2] = (uint8_t)(regs[i] & 0xFF);
  }
  size_t len = 3 + (size_t)n * 2;
  uint16_t c = ai::crc16(out, len);
  out[len] = (uint8_t)(c & 0xFF);
  out[len + 1] = (uint8_t)(c >> 8);
  return len + 2;
}

static void test_crc_known_frames() {
  // Published Modbus RTU frames.
  const uint8_t a[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A};
  CHECK(ai::crc16(a, sizeof(a)) == 0xCDC5);  // on the wire: C5 CD
  const uint8_t b[] = {0x01, 0x04, 0x00, 0x00, 0x00, 0x01};
  CHECK(ai::crc16(b, sizeof(b)) == 0xCA31);  // on the wire: 31 CA
}

static void test_request_frame() {
  uint8_t req[8];
  ai::buildReadInput(1, 0, 4, req);
  const uint8_t head[] = {0x01, 0x04, 0x00, 0x00, 0x00, 0x04};
  CHECK(std::memcmp(req, head, 6) == 0);
  uint16_t c = ai::crc16(req, 6);
  CHECK(req[6] == (c & 0xFF) && req[7] == (c >> 8));
}

static void test_parse_good_reply() {
  uint16_t regs[4] = {4000, 12000, 20000, 0};
  uint8_t buf[16];
  size_t len = reply(1, regs, 4, buf);
  CHECK(len == 13);
  uint16_t got[4] = {};
  uint8_t exc = 9;
  CHECK(ai::parseReadInput(buf, len, 1, 4, got, &exc) == ai::PARSE_OK);
  CHECK(exc == 0);
  CHECK(got[0] == 4000 && got[1] == 12000 && got[2] == 20000 && got[3] == 0);
}

static void test_parse_partial_then_complete() {
  uint16_t regs[4] = {4000, 12000, 20000, 0};
  uint8_t buf[16];
  size_t len = reply(1, regs, 4, buf);
  uint16_t got[4];
  for (size_t cut = 0; cut < len; cut++)
    CHECK(ai::parseReadInput(buf, cut, 1, 4, got, nullptr) == ai::PARSE_INCOMPLETE);
  CHECK(ai::parseReadInput(buf, len, 1, 4, got, nullptr) == ai::PARSE_OK);
}

static void test_parse_rejects_bad_crc_address_and_length() {
  uint16_t regs[4] = {4000, 12000, 20000, 0};
  uint8_t buf[16];
  size_t len = reply(1, regs, 4, buf);
  uint16_t got[4];
  uint8_t bad[16];
  std::memcpy(bad, buf, len);
  bad[5] ^= 0x01;  // one bit flipped in a value
  CHECK(ai::parseReadInput(bad, len, 1, 4, got, nullptr) == ai::PARSE_BAD);
  CHECK(ai::parseReadInput(buf, len, 2, 4, got, nullptr) == ai::PARSE_BAD);  // another module
  CHECK(ai::parseReadInput(buf, len, 1, 3, got, nullptr) == ai::PARSE_BAD);  // byte count differs
  std::memcpy(bad, buf, len);
  bad[1] = 0x03;  // not the function asked
  CHECK(ai::parseReadInput(bad, len, 1, 4, got, nullptr) == ai::PARSE_BAD);
}

static void test_parse_exception() {
  uint8_t buf[5] = {0x01, 0x84, 0x02, 0, 0};
  uint16_t c = ai::crc16(buf, 3);
  buf[3] = (uint8_t)(c & 0xFF);
  buf[4] = (uint8_t)(c >> 8);
  uint16_t got[4];
  uint8_t exc = 0;
  CHECK(ai::parseReadInput(buf, 5, 1, 4, got, &exc) == ai::PARSE_EXCEPTION);
  CHECK(exc == 2);
}

static void test_judge() {
  CHECK(ai::judge(0) == ai::AI_WIRE_BROKEN);
  CHECK(ai::judge(3599) == ai::AI_WIRE_BROKEN);
  CHECK(ai::judge(3600) == ai::AI_OK);
  CHECK(ai::judge(4000) == ai::AI_OK);
  CHECK(ai::judge(20500) == ai::AI_OK);
  CHECK(ai::judge(20501) == ai::AI_OVER_RANGE);
  CHECK(ai::regToUa((uint16_t)-25) == 0);  // negative register = open loop
}

static void test_pack_roundtrip() {
  uint16_t regs[4] = {4012, 12000, 21000, 100};
  ai::Reading r = ai::fromRegisters(1, regs);
  ai::Packed p = ai::pack(r);
  ai::Reading u = ai::unpack(p);
  CHECK(u.answered);
  CHECK(u.address == 1 && u.exceptionCode == 0);
  CHECK(u.ua[0] == 4012 && u.ua[1] == 12000 && u.ua[2] == 21000 && u.ua[3] == 100);
  CHECK(u.status[0] == ai::AI_OK && u.status[1] == ai::AI_OK);
  CHECK(u.status[2] == ai::AI_OVER_RANGE && u.status[3] == ai::AI_WIRE_BROKEN);

  ai::Reading silent = ai::noAnswer(1, 4);
  ai::Reading v = ai::unpack(ai::pack(silent));
  CHECK(!v.answered);
  CHECK(v.exceptionCode == 4);
  for (int i = 0; i < 4; i++) CHECK(v.ua[i] == ai::kNoValue && v.status[i] == ai::AI_NO_ANSWER);
}

static void test_json_never_sends_a_missing_value_as_zero() {
  uint16_t regs[4] = {4012, 12000, 0, 20000};
  char out[160];
  int n = ai::payloadJson(ai::pack(ai::fromRegisters(1, regs)), out, sizeof(out));
  CHECK(n > 0);
  CHECK(std::strcmp(out,
                    "\"ai_ua\":[4012,12000,0,20000],\"ai_st\":[\"ok\",\"ok\",\"wire_broken\",\"ok\"],"
                    "\"ai_addr\":1,\"ai_exc\":0") == 0);

  n = ai::payloadJson(ai::pack(ai::noAnswer(1, 0)), out, sizeof(out));
  CHECK(n > 0);
  CHECK(std::strcmp(out,
                    "\"ai_ua\":[null,null,null,null],\"ai_st\":[\"no_answer\",\"no_answer\","
                    "\"no_answer\",\"no_answer\"],\"ai_addr\":1,\"ai_exc\":0") == 0);
  CHECK(std::strstr(out, "totalizer") == nullptr);

  char tiny[20];
  CHECK(ai::payloadJson(ai::pack(ai::noAnswer(1, 0)), tiny, sizeof(tiny)) == -1);
}

int main() {
  test_crc_known_frames();
  test_request_frame();
  test_parse_good_reply();
  test_parse_partial_then_complete();
  test_parse_rejects_bad_crc_address_and_length();
  test_parse_exception();
  test_judge();
  test_pack_roundtrip();
  test_json_never_sends_a_missing_value_as_zero();
  if (failures) {
    std::printf("%d FAILED\n", failures);
    return 1;
  }
  std::printf("test_analog_ai: all passed\n");
  return 0;
}
