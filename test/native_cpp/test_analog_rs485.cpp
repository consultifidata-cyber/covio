// ============================================================================
// test_analog_rs485.cpp -- the REAL analog_rs485.h against a scripted module.
//
// What the bench would otherwise be the first to find: the reader never holds
// up the loop, finds the reply behind an echo or a stray byte, believes bytes
// already received before it believes a timeout (a push can hold the loop for
// seconds), tells silence from garbage, keeps its 10 s rhythm, and drives a
// direction pin around the request when the board has one.
//
//   docker run --rm -v "$PWD":/w -w /w/test/native_cpp gcc:13 sh -c
//     "g++ -std=c++14 -Wall -Wextra -Irs485_shim -I../.. test_analog_rs485.cpp -o /tmp/t && /tmp/t"
// ============================================================================
#include <Arduino.h>

#include "analog_rs485.h"

Print Serial;
FakeUart Serial1;

static int failures = 0;
#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                 \
    }                                                             \
  } while (0)

static std::vector<uint8_t> replyFrame(uint8_t addr, uint16_t a, uint16_t b, uint16_t c, uint16_t d) {
  uint16_t regs[4] = {a, b, c, d};
  std::vector<uint8_t> f = {addr, 0x04, 8};
  for (int i = 0; i < 4; i++) {
    f.push_back((uint8_t)(regs[i] >> 8));
    f.push_back((uint8_t)(regs[i] & 0xFF));
  }
  uint16_t crc = ai::crc16(f.data(), f.size());
  f.push_back((uint8_t)(crc & 0xFF));
  f.push_back((uint8_t)(crc >> 8));
  return f;
}

static std::vector<uint8_t> exceptionFrame(uint8_t addr, uint8_t code) {
  std::vector<uint8_t> f = {addr, 0x84, code};
  uint16_t crc = ai::crc16(f.data(), f.size());
  f.push_back((uint8_t)(crc & 0xFF));
  f.push_back((uint8_t)(crc >> 8));
  return f;
}

// ---- the module's behaviour for the next request ---------------------------
enum Mode { ANSWER, ECHO_THEN_ANSWER, GLITCH_THEN_ANSWER, SILENT, GARBAGE, EXCEPTION, LATE };
static Mode g_mode = ANSWER;
static const uint32_t kReplyDelay = 8;  // ms: turnaround + 13 bytes at 19200

static void module(const std::vector<uint8_t>& req) {
  std::vector<uint8_t> reply = replyFrame(1, 9600, 6000, 12000, 0);
  switch (g_mode) {
    case ANSWER: Serial1.sendLater(kReplyDelay, reply); break;
    case ECHO_THEN_ANSWER:
      Serial1.sendLater(0, req);
      Serial1.sendLater(kReplyDelay + 8, reply);
      break;
    case GLITCH_THEN_ANSWER:
      Serial1.sendLater(0, {0x00});
      Serial1.sendLater(kReplyDelay, reply);
      break;
    case SILENT: break;
    case GARBAGE: Serial1.sendLater(kReplyDelay, {0xFF, 0x13, 0x37, 0x00, 0x42, 0x01, 0x04, 0x08}); break;
    case EXCEPTION: Serial1.sendLater(kReplyDelay, exceptionFrame(1, 0x02)); break;
    case LATE: Serial1.sendLater(AI_REPLY_TIMEOUT_MS + 50, reply); break;
  }
}

// Run the loop from `from` to `to` every `step` ms; the first reading wins.
static bool runLoop(AnalogRs485& reader, uint32_t from, uint32_t to, uint32_t step, ai::Reading* out,
                    uint32_t* at = nullptr) {
  for (uint32_t t = from; t <= to; t += step) {
    Serial1.advanceTo(t);
    if (reader.service(t, out)) {
      if (at) *at = t;
      return true;
    }
  }
  return false;
}

static bool isTheReading(const ai::Reading& r) {
  return r.answered && r.address == 1 && r.ua[0] == 9600 && r.ua[1] == 6000 && r.ua[2] == 12000 &&
         r.ua[3] == 0 && r.status[0] == ai::AI_OK && r.status[3] == ai::AI_WIRE_BROKEN;
}

static void fresh(AnalogRs485& reader, int dePin = PIN_RS485_DE) {
  Serial1 = FakeUart();
  Serial1.onRequest = module;
  Serial.text.clear();
  reader.begin(PIN_RS485_RX, PIN_RS485_TX, dePin, AI_BAUD, AI_MODBUS_ADDRESS);
}

static void test_begin_opens_the_port_as_wired() {
  AnalogRs485 reader;
  fresh(reader);
  CHECK(Serial1.baud == 19200 && Serial1.config == SERIAL_8N1);
  CHECK(Serial1.rxPin == PIN_RS485_RX && Serial1.txPin == PIN_RS485_TX);
}

static void test_a_plain_answer_is_read_in_a_few_ms() {
  AnalogRs485 reader;
  fresh(reader);
  g_mode = ANSWER;
  ai::Reading r;
  uint32_t at = 0;
  CHECK(!reader.service(0, &r));  // asks, returns at once
  CHECK(Serial1.requests.size() == 1);
  uint8_t expect[8];
  ai::buildReadInput(1, 0, 4, expect);
  CHECK(Serial1.requests[0] == std::vector<uint8_t>(expect, expect + 8));
  CHECK(runLoop(reader, 1, 1000, 1, &r, &at));
  CHECK(isTheReading(r));
  CHECK(at >= kReplyDelay + 12 && at < 40);  // as soon as the last byte is in
}

static void test_reply_behind_an_echo_or_a_stray_byte() {
  for (Mode m : {ECHO_THEN_ANSWER, GLITCH_THEN_ANSWER}) {
    AnalogRs485 reader;
    fresh(reader);
    g_mode = m;
    ai::Reading r;
    reader.service(0, &r);
    CHECK(runLoop(reader, 1, 1000, 1, &r));
    CHECK(isTheReading(r));
  }
}

static void test_a_slow_loop_is_not_a_silent_module() {
  AnalogRs485 reader;
  fresh(reader);
  g_mode = ANSWER;
  ai::Reading r;
  reader.service(0, &r);
  // A push holds the loop for 4 s; the reply sat in the UART all along.
  Serial1.advanceTo(4000);
  CHECK(reader.service(4000, &r));
  CHECK(isTheReading(r));
}

static void test_silence_garbage_late_and_exception_are_no_answer() {
  struct Case {
    Mode mode;
    uint8_t exc;
    const char* counter;
  } cases[] = {{SILENT, 0, "timeouts=1"}, {GARBAGE, 0, "bad=1"}, {LATE, 0, "timeouts=1"},
               {EXCEPTION, 2, "exceptions=1"}};
  for (const Case& c : cases) {
    AnalogRs485 reader;
    fresh(reader);
    g_mode = c.mode;
    ai::Reading r;
    uint32_t at = 0;
    reader.service(0, &r);
    CHECK(runLoop(reader, 1, 2000, 1, &r, &at));
    CHECK(!r.answered);
    CHECK(r.exceptionCode == c.exc);
    for (int i = 0; i < 4; i++) {
      CHECK(r.ua[i] == ai::kNoValue);
      CHECK(r.status[i] == ai::AI_NO_ANSWER);
    }
    // An exception is an answer and ends the wait at once; the rest wait it out.
    if (c.mode == EXCEPTION) CHECK(at < 40);
    else CHECK(at >= AI_REPLY_TIMEOUT_MS && at < AI_REPLY_TIMEOUT_MS + 5);
    Serial.text.clear();
    reader.printStatus(Serial);
    CHECK(Serial.text.find(c.counter) != std::string::npos);
  }
}

static void test_a_late_reply_is_not_read_as_the_next_one() {
  AnalogRs485 reader;
  fresh(reader);
  g_mode = LATE;  // the first answer comes after the timeout
  ai::Reading r;
  reader.service(0, &r);
  CHECK(runLoop(reader, 1, 2000, 1, &r));
  CHECK(!r.answered);
  // Its bytes are in the UART when the next poll asks; they are emptied first,
  // and the next reading is the module's answer to the NEW request.
  g_mode = SILENT;
  CHECK(!runLoop(reader, 2001, AI_POLL_MS - 1, 10, &r));
  CHECK(runLoop(reader, AI_POLL_MS, AI_POLL_MS + 2000, 1, &r));
  CHECK(!r.answered);
}

static void test_one_request_every_ten_seconds() {
  AnalogRs485 reader;
  fresh(reader);
  g_mode = ANSWER;
  ai::Reading r;
  int readings = 0;
  for (uint32_t t = 0; t <= 60000; t += 5) {
    Serial1.advanceTo(t);
    if (reader.service(t, &r)) {
      readings++;
      CHECK(isTheReading(r));
    }
  }
  CHECK(Serial1.requests.size() == 7);  // t = 0, 10, 20, 30, 40, 50, 60 s
  CHECK(readings == 6);                 // the one asked at 60 s is still on the line
}

static void test_direction_pin_brackets_the_request() {
  AnalogRs485 reader;
  CHECK(PIN_RS485_DE == 21);  // the 8DI-8DO's direction pin (Waveshare demo: setPins(-1,-1,-1,21))
  fresh(reader, PIN_RS485_DE);
  g_mode = ANSWER;
  ai::Reading r;
  CHECK(Serial1.deLevel == LOW);
  reader.service(0, &r);
  CHECK(Serial1.deHighDuringWrite.size() == 1 && Serial1.deHighDuringWrite[0]);
  CHECK(Serial1.deLevel == LOW);  // listening again for the reply
  CHECK(runLoop(reader, 1, 1000, 1, &r));
  CHECK(isTheReading(r));
  // A board with no direction pin (-1) toggles nothing.
  AnalogRs485 plain;
  fresh(plain, -1);
  plain.service(0, &r);
  CHECK(!Serial1.deHighDuringWrite[0]);
}

static void test_console_shows_the_currents() {
  AnalogRs485 reader;
  fresh(reader);
  g_mode = ANSWER;
  ai::Reading r;
  reader.service(0, &r);
  runLoop(reader, 1, 1000, 1, &r);
  Serial.text.clear();
  reader.printStatus(Serial);
  CHECK(Serial.text.find("asks=1 answers=1 timeouts=0 bad=0 exceptions=0") != std::string::npos);
  CHECK(Serial.text.find("CH1   9.600 mA  ok") != std::string::npos);
  CHECK(Serial.text.find("CH4   0.000 mA  wire_broken") != std::string::npos);
}

int main() {
  test_begin_opens_the_port_as_wired();
  test_a_plain_answer_is_read_in_a_few_ms();
  test_reply_behind_an_echo_or_a_stray_byte();
  test_a_slow_loop_is_not_a_silent_module();
  test_silence_garbage_late_and_exception_are_no_answer();
  test_a_late_reply_is_not_read_as_the_next_one();
  test_one_request_every_ten_seconds();
  test_direction_pin_brackets_the_request();
  test_console_shows_the_currents();
  if (failures) {
    std::printf("%d FAILED\n", failures);
    return 1;
  }
  std::printf("test_analog_rs485: all passed\n");
  return 0;
}
