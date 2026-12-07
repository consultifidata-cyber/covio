// ============================================================================
// analog_rs485.h -- asks the 4-20 mA module for its four currents, without
// ever holding up the loop.
//
// One request every AI_POLL_MS on the board's RS485 port (UART1). The reply is
// collected across loop iterations: the UART keeps the bytes while the loop is
// busy (a push can take seconds), so a slow loop is never mistaken for a
// silent module -- the bytes already received are parsed before the timeout
// is believed. Counting is untouched: strokes are counted by the PCNT and the
// cycle sampler, never by this loop.
//
// Logic and packing: analog_ai.h. Wiring: deploy/miki-wire/wiring/ANALOG_RS485.md.
// ============================================================================
#pragma once

#include <Arduino.h>

#include "analog_ai.h"
#include "config.h"

class AnalogRs485 {
public:
  void begin(int rxPin, int txPin, int dePin, uint32_t baud, uint8_t address) {
    address_ = address;
    dePin_ = dePin;
    if (dePin_ >= 0) {
      pinMode(dePin_, OUTPUT);
      digitalWrite(dePin_, LOW);  // listen
    }
    Serial1.begin(baud, SERIAL_8N1, rxPin, txPin);
    started_ = true;
    Serial.printf("[AI] RS485 on rx=GPIO%d tx=GPIO%d de=%d, %u baud, module address %u\n", rxPin, txPin,
                  dePin, (unsigned)baud, (unsigned)address);
  }

  // True when a reading (answered or not) is ready in *out.
  bool service(uint32_t now, ai::Reading* out) {
    if (!started_) return false;
    if (!waiting_) {
      if (asked_ && now - askedAt_ < AI_POLL_MS) return false;
      ask_(now);
      return false;
    }
    while (Serial1.available() > 0 && len_ < sizeof(buf_)) buf_[len_++] = (uint8_t)Serial1.read();
    uint16_t regs[ai::kChannels];
    uint8_t exc = 0;
    // The reply is looked for wherever it starts (an echo or a stray byte can
    // come first). Bytes already received are judged before the timeout is
    // believed, so a loop held up by a push never makes a module "silent".
    ai::ParseResult pr = ai::scanReply(buf_, len_, address_, ai::kChannels, regs, &exc);
    if (pr == ai::PARSE_INCOMPLETE && now - askedAt_ < AI_REPLY_TIMEOUT_MS) return false;
    waiting_ = false;
    if (pr == ai::PARSE_OK) {
      answers_++;
      *out = ai::fromRegisters(address_, regs);
    } else {
      if (pr == ai::PARSE_EXCEPTION) exceptions_++;
      else if (len_ > 0) bad_++;      // something came, never a valid answer
      else timeouts_++;               // nothing on the line at all
      *out = ai::noAnswer(address_, exc);
    }
    last_ = *out;
    haveLast_ = true;
    return true;
  }

  void printStatus(Print& p) {
    p.printf("ai: address=%u asks=%lu answers=%lu timeouts=%lu bad=%lu exceptions=%lu\n",
             (unsigned)address_, (unsigned long)asks_, (unsigned long)answers_,
             (unsigned long)timeouts_, (unsigned long)bad_, (unsigned long)exceptions_);
    if (!haveLast_) {
      p.println("ai: no reading yet");
      return;
    }
    for (int i = 0; i < ai::kChannels; i++) {
      if (last_.ua[i] == ai::kNoValue)
        p.printf("ai: CH%d  --        %s\n", i + 1, ai::statusName(last_.status[i]));
      else
        p.printf("ai: CH%d  %2u.%03u mA  %s\n", i + 1, (unsigned)(last_.ua[i] / 1000),
                 (unsigned)(last_.ua[i] % 1000), ai::statusName(last_.status[i]));
    }
    if (last_.exceptionCode) p.printf("ai: module refused with Modbus exception %u\n", last_.exceptionCode);
  }

private:
  void ask_(uint32_t now) {
    while (Serial1.available() > 0) Serial1.read();  // a reply starts at byte 0
    uint8_t req[8];
    ai::buildReadInput(address_, AI_FIRST_REGISTER, ai::kChannels, req);
    if (dePin_ >= 0) digitalWrite(dePin_, HIGH);
    Serial1.write(req, sizeof(req));
    Serial1.flush();  // ~4 ms at 19200 baud: wait until the last bit has left
    if (dePin_ >= 0) digitalWrite(dePin_, LOW);
    len_ = 0;
    asked_ = true;
    waiting_ = true;
    askedAt_ = now;
    asks_++;
  }

  bool started_ = false;
  bool asked_ = false;
  bool waiting_ = false;
  bool haveLast_ = false;
  int dePin_ = -1;
  uint8_t address_ = 1;
  uint32_t askedAt_ = 0;
  uint8_t buf_[48];  // echo (8) + stray bytes + reply (13), with room
  size_t len_ = 0;
  ai::Reading last_;
  uint32_t asks_ = 0, answers_ = 0, timeouts_ = 0, bad_ = 0, exceptions_ = 0;
};
