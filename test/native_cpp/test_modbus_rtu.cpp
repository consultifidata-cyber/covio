// ============================================================================
// test_modbus_rtu.cpp — 1.6.5 RS485 temperature: Modbus RTU framing and the
// Multispan PTC-1202A-M1 PV decoding (modbus_rtu.h). No Arduino dependency.
//
// Build/run:
//   g++ -std=c++14 -Wall -I../.. test_modbus_rtu.cpp -o test_modbus_rtu
//   ./test_modbus_rtu
// ============================================================================
#include <cstdio>
#include <cstring>
#include <cmath>
#include <functional>
#include <string>
#include <vector>
#include "../../modbus_rtu.h"

static std::vector<std::pair<std::string, std::function<bool()>>> g_tests;
#define TEST(name) \
  static bool name(); \
  static bool name##_registered = ([]{ g_tests.push_back({#name, name}); return true; })(); \
  static bool name()

static int g_assertFailures = 0;
#define CHECK(cond) do { \
  if (!(cond)) { \
    printf("    CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    g_assertFailures++; \
    return false; \
  } \
} while (0)

using namespace modbus;

// Reference frames: "01 03 00 00 00 01 84 0A" is the textbook read of
// holding register 0 at address 1 (published in many Modbus references).
TEST(build_read_addr1_reg0_matches_reference) {
  uint8_t f[8];
  buildRead(1, 0, 1, f);
  const uint8_t want[8] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x01, 0x84, 0x0A};
  CHECK(memcmp(f, want, 8) == 0);
  return true;
}

TEST(crc_over_whole_frame_is_zero) {
  for (int a = 1; a <= 127; a++) {
    uint8_t f[8];
    buildRead((uint8_t)a, 0, 1, f);
    CHECK(crc16(f, 8) == 0);   // CRC property: appending the CRC yields 0
  }
  return true;
}

static void makeReply(uint8_t addr, uint16_t v, uint8_t out[7]) {
  out[0] = addr; out[1] = 0x03; out[2] = 2; out[3] = (uint8_t)(v >> 8); out[4] = (uint8_t)v;
  uint16_t c = crc16(out, 5);
  out[5] = (uint8_t)c; out[6] = (uint8_t)(c >> 8);
}

TEST(parse_ok_reply) {
  uint8_t r[7];
  makeReply(1, 253, r);
  uint16_t v = 0;
  CHECK(parseReadOne(r, 7, 1, &v, nullptr) == REPLY_OK);
  CHECK(v == 253);
  return true;
}

TEST(parse_incomplete_until_seven_bytes) {
  uint8_t r[7];
  makeReply(1, 25, r);
  for (size_t n = 0; n < 7; n++) CHECK(parseReadOne(r, n, 1, nullptr, nullptr) == REPLY_INCOMPLETE);
  return true;
}

TEST(parse_bad_crc) {
  uint8_t r[7];
  makeReply(1, 25, r);
  r[4] ^= 0x01;
  CHECK(parseReadOne(r, 7, 1, nullptr, nullptr) == REPLY_BAD_CRC);
  return true;
}

TEST(parse_wrong_slave) {
  uint8_t r[7];
  makeReply(2, 25, r);
  CHECK(parseReadOne(r, 7, 1, nullptr, nullptr) == REPLY_WRONG_SLAVE);
  return true;
}

TEST(parse_exception) {
  uint8_t r[5] = {0x01, 0x83, 0x02, 0, 0};
  uint16_t c = crc16(r, 3);
  r[3] = (uint8_t)c; r[4] = (uint8_t)(c >> 8);
  uint8_t ex = 0;
  CHECK(parseReadOne(r, 5, 1, nullptr, &ex) == REPLY_EXCEPTION);
  CHECK(ex == 2);
  return true;
}

TEST(parse_malformed_byte_count) {
  uint8_t r[7];
  makeReply(1, 25, r);
  r[2] = 4;
  CHECK(parseReadOne(r, 7, 1, nullptr, nullptr) == REPLY_MALFORMED);
  return true;
}

TEST(echo_then_reply_is_skipped) {
  uint8_t req[8];
  buildRead(1, 0, 1, req);
  uint8_t buf[15];
  memcpy(buf, req, 8);
  makeReply(1, 42, buf + 8);
  bool more = true;
  size_t off = skipEcho(buf, 15, req, &more);
  CHECK(!more && off == 8);
  uint16_t v = 0;
  CHECK(parseReadOne(buf + off, 15 - off, 1, &v, nullptr) == REPLY_OK && v == 42);
  return true;
}

TEST(partial_echo_waits) {
  uint8_t req[8];
  buildRead(1, 0, 1, req);
  for (size_t n = 1; n < 8; n++) {
    bool more = false;
    CHECK(skipEcho(req, n, req, &more) == 0 && more);
  }
  bool more = true;
  CHECK(skipEcho(req, 0, req, &more) == 0 && !more);
  return true;
}

TEST(reply_without_echo_is_not_mistaken_for_echo) {
  uint8_t req[8];
  buildRead(1, 0, 1, req);
  uint8_t r[7];
  makeReply(1, 300, r);
  for (size_t n = 3; n <= 7; n++) {
    bool more = true;
    CHECK(skipEcho(r, n, req, &more) == 0 && !more);   // byte 2 differs: 0x02 vs 0x00
  }
  uint8_t e[5] = {0x01, 0x83, 0x02, 0, 0};
  bool more = true;
  CHECK(skipEcho(e, 5, req, &more) == 0 && !more);
  return true;
}

TEST(decode_plain_and_negative) {
  float c = 0;
  CHECK(decodePv(253, 1, &c) == PV_OK && c == 253.0f);
  CHECK(decodePv((uint16_t)(int16_t)-50, 1, &c) == PV_OK && c == -50.0f);
  return true;
}

TEST(decode_pt1_divides_by_ten) {
  float c = 0;
  CHECK(decodePv(2537, 10, &c) == PV_OK && std::fabs(c - 253.7f) < 0.001f);
  CHECK(decodePv((uint16_t)(int16_t)-999, 10, &c) == PV_OK && std::fabs(c + 99.9f) < 0.001f);
  return true;
}

TEST(decode_sentinels_never_become_temperatures) {
  float c = 12345;
  CHECK(decodePv(32100, 1, &c) == PV_NOT_AVAIL);
  CHECK(decodePv(32101, 1, &c) == PV_INIT);
  CHECK(decodePv(32102, 1, &c) == PV_SENSOR_OPEN);
  CHECK(decodePv(32103, 1, &c) == PV_SENSOR_REV);
  CHECK(decodePv(32104, 1, &c) == PV_OVER_RANGE);
  CHECK(decodePv(32105, 1, &c) == PV_UNDER_SLL);
  CHECK(c == 12345);   // untouched
  CHECK(std::string(pvStatusName(PV_SENSOR_OPEN)) == "sensor_open");
  return true;
}

TEST(settings_parse_valid) {
  Settings s;
  CHECK(parseSettings("1 9600 N", &s) && s.enabled && s.addr == 1 && s.baud == 9600 && s.parity == 'N' && s.divisor == 1);
  CHECK(parseSettings("  12 19200 e 10 ", &s) && s.addr == 12 && s.baud == 19200 && s.parity == 'E' && s.divisor == 10);
  CHECK(parseSettings("127 38400 O 1", &s) && s.addr == 127 && s.parity == 'O');
  return true;
}

TEST(settings_off) {
  Settings s;
  s.addr = 5;
  CHECK(parseSettings("off", &s) && !s.enabled && s.addr == 5);
  return true;
}

TEST(settings_reject_invalid_and_leave_untouched) {
  Settings s;
  s.addr = 7; s.baud = 4800;
  const char* bad[] = {"", "0 9600 N", "128 9600 N", "1 9601 N", "1 9600 X", "1 9600 N 5",
                       "1 9600", "a 9600 N", "1 9600 N 1 extra", "1 115200 N", "offx", nullptr};
  for (int i = 0; bad[i]; i++) {
    if (parseSettings(bad[i], &s)) { printf("    accepted: '%s'\n", bad[i]); CHECK(false); }
  }
  CHECK(s.addr == 7 && s.baud == 4800);
  CHECK(!parseSettings(nullptr, &s));
  return true;
}

// ---- 1.6.5 analog-input module (veawe UIO-4IN-20mA) ----------------------
TEST(build_read_input_register_fc04) {
  uint8_t f[8];
  buildRead(1, 0, 1, f, 0x04);
  const uint8_t want[8] = {0x01, 0x04, 0x00, 0x00, 0x00, 0x01, 0x31, 0xCA};  // textbook FC04 frame
  CHECK(memcmp(f, want, 8) == 0);
  return true;
}

TEST(parse_fc04_reply_and_exception) {
  uint8_t r[7] = {0x01, 0x04, 0x02, 0x11, 0xED, 0, 0};   // 0x11ED = 4589
  uint16_t c = crc16(r, 5); r[5] = (uint8_t)c; r[6] = (uint8_t)(c >> 8);
  uint16_t v = 0;
  CHECK(parseReadOne(r, 7, 1, &v, nullptr, 0x04) == REPLY_OK && v == 4589);
  CHECK(parseReadOne(r, 7, 1, &v, nullptr, 0x03) == REPLY_MALFORMED);   // wrong function
  uint8_t e[5] = {0x01, 0x84, 0x02, 0, 0};
  c = crc16(e, 3); e[3] = (uint8_t)c; e[4] = (uint8_t)(c >> 8);
  uint8_t ex = 0;
  CHECK(parseReadOne(e, 5, 1, nullptr, &ex, 0x04) == REPLY_EXCEPTION && ex == 2);
  return true;
}

TEST(decode_ain_scaling) {
  float c = 0, ma = 0;
  CHECK(decodeAin(4000, 0, 1000, &c, &ma) == PV_OK && std::fabs(c) < 0.01f && std::fabs(ma - 4.0f) < 1e-4f);
  CHECK(decodeAin(20000, 0, 1000, &c, &ma) == PV_OK && std::fabs(c - 1000.0f) < 0.01f);
  CHECK(decodeAin(4589, 0, 1000, &c, &ma) == PV_OK && std::fabs(c - 36.8125f) < 0.01f);   // site: 36.8 C
  CHECK(decodeAin(12000, -40, 160, &c, &ma) == PV_OK && std::fabs(c - 60.0f) < 0.01f);
  CHECK(decodeAin(12000, 0, 200, &c, &ma) == PV_OK && std::fabs(c - 100.0f) < 0.01f);
  return true;
}

TEST(decode_ain_fault_currents_never_become_temperatures) {
  float c = 12345, ma = 0;
  CHECK(decodeAin(0, 0, 1000, &c, &ma) == PV_NO_CURRENT && ma == 0.0f);
  CHECK(decodeAin(3599, 0, 1000, &c, &ma) == PV_NO_CURRENT);
  CHECK(decodeAin(21001, 0, 1000, &c, &ma) == PV_OVER_CURRENT);
  CHECK(decodeAin((uint16_t)(int16_t)-5, 0, 1000, &c, &ma) == PV_NO_CURRENT);
  CHECK(c == 12345);
  CHECK(std::string(pvStatusName(PV_NO_CURRENT)) == "no_current");
  return true;
}

TEST(settings_parse_ain) {
  Settings s;
  CHECK(parseSettings("ain 1 19200 N 1 0 1000", &s) && s.enabled && s.kind == KIND_AIN && s.addr == 1 &&
        s.baud == 19200 && s.parity == 'N' && s.channel == 1 && s.lo == 0 && s.hi == 1000);
  CHECK(pollFc(s) == 0x04 && pollReg(s) == 0);
  CHECK(parseSettings(" ain 99 9600 e 4 -40 160 ", &s) && s.addr == 99 && s.parity == 'E' && s.channel == 4 &&
        s.lo == -40 && s.hi == 160 && pollReg(s) == 3);
  CHECK(parseSettings("1 9600 N", &s) && s.kind == KIND_MULTISPAN && pollFc(s) == 0x03 && pollReg(s) == 0);
  return true;
}

TEST(settings_reject_invalid_ain) {
  Settings s;
  s.addr = 7;
  const char* bad[] = {"ain", "ain 1 19200 N 1 0", "ain 0 19200 N 1 0 1000", "ain 1 19201 N 1 0 1000",
                       "ain 1 19200 X 1 0 1000", "ain 1 19200 N 0 0 1000", "ain 1 19200 N 9 0 1000",
                       "ain 1 19200 N 1 100 100", "ain 1 19200 N 1 0 10000", "ain 1 19200 N 1 0 1000 x",
                       "ain 1 19200 N 1 - 1000", nullptr};
  for (int i = 0; bad[i]; i++) {
    if (parseSettings(bad[i], &s)) { printf("    accepted: '%s'\n", bad[i]); CHECK(false); }
  }
  CHECK(s.addr == 7);
  return true;
}


// ---- 1.6.6 pressure channel (WIKA A-10, 0-400 bar, on IN3) ------------------
TEST(pressure_parse_default) {
  AinChannel c;
  CHECK(parseAinChannel("3 0 400", &c));
  CHECK(c.enabled && c.channel == 3 && c.lo == 0 && c.hi == 400);
  return true;
}

TEST(pressure_parse_off_and_rejects) {
  AinChannel c;
  CHECK(parseAinChannel("3 0 400", &c));
  CHECK(parseAinChannel("off", &c));
  CHECK(!c.enabled && c.channel == 3);
  AinChannel keep = c;
  const char* bad[] = {"", "0 0 400", "9 0 400", "3 0", "3 400 400", "3 0 400 x", "3 0 10000", "offx", "3,0,400"};
  for (const char* b : bad) {
    CHECK(!parseAinChannel(b, &c));
    CHECK(c.enabled == keep.enabled && c.channel == keep.channel);
  }
  return true;
}

TEST(pressure_scaling_wika_0_400) {
  float v = -1, ma = 0;
  CHECK(decodeAin(4000, 0, 400, &v, &ma) == PV_OK && std::fabs(v - 0.0f) < 0.01f);
  CHECK(decodeAin(12000, 0, 400, &v, &ma) == PV_OK && std::fabs(v - 200.0f) < 0.01f);
  CHECK(decodeAin(20000, 0, 400, &v, &ma) == PV_OK && std::fabs(v - 400.0f) < 0.01f);
  // As read on site 2026-12-15, line unpressurised: 3.920 mA -> -2 bar -> clamped to 0.
  CHECK(decodeAin(3920, 0, 400, &v, &ma) == PV_OK && std::fabs(v + 2.0f) < 0.01f);
  CHECK(clampToSpan(v, 0, 400) == 0.0f);
  CHECK(clampToSpan(401.5f, 0, 400) == 400.0f);
  CHECK(clampToSpan(123.4f, 0, 400) == 123.4f);
  CHECK(decodeAin(0, 0, 400, &v, &ma) == PV_NO_CURRENT);   // IN2/IN4 today: nothing wired
  return true;
}

TEST(pressure_reads_input_register_2_for_in3) {
  uint8_t f[8];
  buildRead(1, (uint16_t)(3 - 1), 1, f, 0x04);
  CHECK(f[1] == 0x04 && f[2] == 0 && f[3] == 2 && crc16(f, 8) == 0);
  return true;
}

int main() {
  int failed = 0;
  for (auto& t : g_tests) {
    int before = g_assertFailures;
    bool ok = t.second() && g_assertFailures == before;
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", t.first.c_str());
    if (!ok) failed++;
  }
  printf("\n%d/%d passed\n", (int)g_tests.size() - failed, (int)g_tests.size());
  return failed ? 1 : 0;
}
