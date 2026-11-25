#include "console.h"

#include <Arduino.h>

#include <cctype>
#include <cstring>

#include "pins.h"
#include "relay.h"

namespace console {
namespace {

constexpr size_t kLineMax = 32;
constexpr uint32_t kTestCutMs = 1000;  // coil energised (load cut) per channel
constexpr uint32_t kTestGapMs = 1000;  // coil released before next channel
char g_line[kLineMax];
size_t g_len = 0;
bool g_changed = false;  // relay state changed since last tick(): BLE notify

// Non-blocking relay test: each channel in g_testChs energised then released, in order.
uint8_t g_testChs[relay::kChannelCount > 0 ? relay::kChannelCount : 1];
size_t g_testCount = 0;
size_t g_testIdx = 0;
bool g_testCut = false;  // current channel coil energised
uint32_t g_testAt = 0;

void printStatus() {
  for (uint8_t ch = 1; ch <= relay::kChannelCount; ++ch) {
    const bool on = relay::isPowerOn(ch);
    Serial.printf("CH%u (GPIO%u): %s\n", ch, pins::kRelays[ch - 1],
                  on ? "ON  (coil released, load powered)" : "OFF (coil energised, load cut)");
  }
}

void printHelp() {
  Serial.println(
      "relay console: '<ch> on|off', '<ch>' toggle, 'all on|off', "
      "'test' walk all, 'test <ch>' click one, '?' status");
}

void setPower(uint8_t ch, bool on) {
  if (relay::isPowerOn(ch) != on) g_changed = true;
  relay::setPower(ch, on);
}

void stopTest() {
  if (g_testCount == 0) return;
  if (g_testCut) setPower(g_testChs[g_testIdx], true);
  g_testCount = 0;
  g_testCut = false;
  Serial.println("[test] stopped");
}

void startTest(uint8_t ch) {  // ch 0 = all channels
  stopTest();
  g_testCount = 0;
  for (uint8_t c = 1; c <= relay::kChannelCount; ++c) {
    if (ch == 0 || c == ch) g_testChs[g_testCount++] = c;
  }
  g_testIdx = 0;
  g_testCut = false;
  g_testAt = millis() - kTestGapMs;  // start now
  Serial.printf("[test] %u channel(s), %lu ms cut each\n", static_cast<unsigned>(g_testCount),
                static_cast<unsigned long>(kTestCutMs));
}

void tickTest() {
  if (g_testCount == 0) return;
  const uint32_t now = millis();
  const uint8_t ch = g_testChs[g_testIdx];
  if (!g_testCut) {
    if (now - g_testAt < kTestGapMs) return;
    setPower(ch, false);
    g_testCut = true;
    g_testAt = now;
    Serial.printf("[test] CH%u (GPIO%u) coil energised, load OFF\n", ch, pins::kRelays[ch - 1]);
  } else {
    if (now - g_testAt < kTestCutMs) return;
    setPower(ch, true);
    g_testCut = false;
    g_testAt = now;
    Serial.printf("[test] CH%u (GPIO%u) coil released, load ON\n", ch, pins::kRelays[ch - 1]);
    if (++g_testIdx >= g_testCount) {
      g_testCount = 0;
      Serial.println("[test] done");
    }
  }
}

uint8_t parseChannel(const char* s) {  // 1..kChannelCount, 0 = invalid
  if (s == nullptr || strlen(s) != 1) return 0;
  if (s[0] < '1' || s[0] > static_cast<char>('0' + relay::kChannelCount)) return 0;
  return static_cast<uint8_t>(s[0] - '0');
}

void apply(uint8_t ch, int action) {  // action: 1 on, 0 off, -1 toggle
  const bool next = action < 0 ? !relay::isPowerOn(ch) : action == 1;
  setPower(ch, next);
  Serial.printf("CH%u (GPIO%u) -> %s\n", ch, pins::kRelays[ch - 1], next ? "ON" : "OFF");
}

void handle(char* line) {
  for (char* p = line; *p; ++p) *p = static_cast<char>(tolower(*p));
  char* target = strtok(line, " \t");
  if (target == nullptr) return;
  char* verb = strtok(nullptr, " \t");

  if (strcmp(target, "test") == 0) {
    const uint8_t ch = parseChannel(verb);
    if (verb != nullptr && ch == 0) {
      printHelp();
      return;
    }
    startTest(ch);
    return;
  }
  if (strcmp(target, "?") != 0 && strcmp(target, "s") != 0) stopTest();  // manual cmd wins

  int action = -1;
  if (verb != nullptr) {
    if (strcmp(verb, "on") == 0 || strcmp(verb, "1") == 0) {
      action = 1;
    } else if (strcmp(verb, "off") == 0 || strcmp(verb, "0") == 0) {
      action = 0;
    } else {
      printHelp();
      return;
    }
  }

  if (strcmp(target, "?") == 0 || strcmp(target, "s") == 0) {
    printStatus();
  } else if (strcmp(target, "all") == 0) {
    if (action < 0) {
      printHelp();
      return;
    }
    for (uint8_t ch = 1; ch <= relay::kChannelCount; ++ch) apply(ch, action);
  } else if (const uint8_t ch = parseChannel(target); ch != 0) {
    apply(ch, action);
  } else {
    printHelp();
  }
}

}  // namespace

void begin() {
  if (relay::kChannelCount == 0) return;
  printHelp();
  printStatus();
}

bool tick() {
  if (relay::kChannelCount == 0) return false;
  while (Serial.available() > 0) {
    const int c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (g_len > 0) {
        g_line[g_len] = '\0';
        handle(g_line);
        g_len = 0;
      }
    } else if (g_len < kLineMax - 1) {
      g_line[g_len++] = static_cast<char>(c);
    }
  }
  tickTest();
  const bool changed = g_changed;
  g_changed = false;
  return changed;
}

}  // namespace console
