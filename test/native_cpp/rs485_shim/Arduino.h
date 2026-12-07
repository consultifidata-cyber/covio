// rs485_shim/Arduino.h -- just enough Arduino for analog_rs485.h.
//
// Used ONLY by test_analog_rs485.cpp, which compiles the REAL analog_rs485.h
// against a scripted UART1: the test decides what the module puts on the line
// after each request (a reply, an echo first, a stray byte, an exception,
// nothing) and when those bytes arrive. The include path puts this directory
// first, so `#include <Arduino.h>` lands here.
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <deque>
#include <string>
#include <vector>

#define SERIAL_8N1 0x800001c
#define OUTPUT 0x03
#define LOW 0
#define HIGH 1

// Text output, captured so a test can read what the `ai` console printed.
class Print {
 public:
  void printf(const char* fmt, ...) {
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    text += line;
  }
  void println(const char* s) {
    text += s;
    text += "\n";
  }
  std::string text;
};

extern Print Serial;

// The scripted UART. `write` records the request and lets the test's module
// decide its answer; `deliver(ms)` moves bytes whose time has come into the
// receive buffer, as the UART hardware does while the loop is busy.
struct PendingByte {
  uint32_t at;
  uint8_t b;
};

class FakeUart {
 public:
  void begin(uint32_t b, uint32_t cfg, int rx, int tx) {
    baud = b;
    config = cfg;
    rxPin = rx;
    txPin = tx;
  }
  int available() { return (int)rx.size(); }
  int read() {
    if (rx.empty()) return -1;
    uint8_t b = rx.front();
    rx.pop_front();
    return b;
  }
  size_t write(const uint8_t* p, size_t n) {
    std::vector<uint8_t> req(p, p + n);
    requests.push_back(req);
    deHighDuringWrite.push_back(deLevel == HIGH);
    if (onRequest) onRequest(req);
    return n;
  }
  void flush() {}
  // Bytes the module puts on the line `delayMs` after now.
  void sendLater(uint32_t delayMs, const std::vector<uint8_t>& bytes) {
    for (size_t i = 0; i < bytes.size(); i++) pending.push_back({now + delayMs + (uint32_t)i, bytes[i]});
  }
  void advanceTo(uint32_t ms) {
    now = ms;
    while (!pending.empty() && pending.front().at <= ms) {
      rx.push_back(pending.front().b);
      pending.pop_front();
    }
  }

  uint32_t baud = 0, config = 0;
  int rxPin = -1, txPin = -1;
  int deLevel = LOW;
  uint32_t now = 0;
  std::deque<uint8_t> rx;
  std::deque<PendingByte> pending;
  std::vector<std::vector<uint8_t>> requests;
  std::vector<bool> deHighDuringWrite;
  void (*onRequest)(const std::vector<uint8_t>&) = nullptr;
};

extern FakeUart Serial1;

inline void pinMode(int, int) {}
inline void digitalWrite(int pin, int level) {
  (void)pin;
  Serial1.deLevel = level;
}
