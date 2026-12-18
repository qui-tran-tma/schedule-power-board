#include "console.h"

#include <Arduino.h>

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "feeder.h"
#include "lidlift.h"
#include "pins.h"
#include "relay.h"
#include "scroll.h"
#include "wifi_time.h"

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

// ---- Lid lift v2 console (scroll profile with LID_LIFT_V2=1) ----

void printLiftHelp() {
  Serial.println(
      "lid lift console: 'lift <mm> [<release mm>]' pull <mm> (signed), handle out, release (default = pull), handle in, position 0; "
      "'stop' abort; 'handle in|out|stop'; 'handle <ms>' jog (+out/-in, calibrate); 'isin'/'isout' mark handle; 'zero <mm>' set servo 1 position; '?' status");
}

void printLiftStatus() {
  const scroll::State st = scroll::state();
  Serial.printf("lid lift: %s, servo 1 at %ld mm%s (range %ld..%ld)\n", lidlift::stepName(),
                static_cast<long>(st.positionMm), st.moving ? " moving" : "",
                static_cast<long>(scroll::minMm()), static_cast<long>(scroll::maxMm()));
}

bool parseMm(const char* s, int32_t* out) {
  if (s == nullptr || *s == '\0') return false;
  char* end = nullptr;
  const long v = strtol(s, &end, 10);
  if (*end != '\0') return false;
  *out = static_cast<int32_t>(v);
  return true;
}

const char* liftResult(lidlift::Result r) {
  switch (r) {
    case lidlift::Result::kOk: return "ok";
    case lidlift::Result::kUnsupported: return "unsupported";
    case lidlift::Result::kBadArgs: return "bad args (0 or out of range)";
    case lidlift::Result::kBusy: return "busy";
  }
  return "?";
}

void handleLift(char* target, char* arg, char* arg2) {
  int32_t mm = 0;
  int32_t releaseMm = 0;
  if (strcmp(target, "lift") == 0 && parseMm(arg, &mm) &&
      (arg2 == nullptr || (parseMm(arg2, &releaseMm) && releaseMm > 0))) {
    Serial.printf("lift %ld mm: %s\n", static_cast<long>(mm),
                  liftResult(lidlift::start(mm, static_cast<uint32_t>(releaseMm))));
  } else if (strcmp(target, "stop") == 0 || strcmp(target, "s") == 0) {
    lidlift::stop();
    scroll::stop();
    g_changed = true;
    Serial.println("stopped");
  } else if (strcmp(target, "handle") == 0 && arg != nullptr &&
             (strcmp(arg, "in") == 0 || strcmp(arg, "out") == 0)) {
    Serial.printf("handle %s: %s\n", arg,
                  liftResult(lidlift::setHandle(strcmp(arg, "out") == 0)));
  } else if (strcmp(target, "handle") == 0 && arg != nullptr && strcmp(arg, "stop") == 0) {
    Serial.printf("handle stop: %s\n", liftResult(lidlift::stopHandle()));
  } else if (strcmp(target, "handle") == 0 && parseMm(arg, &mm)) {
    Serial.printf("handle jog %ld ms: %s\n", static_cast<long>(mm),
                  liftResult(lidlift::jogHandle(mm)));
  } else if (strcmp(target, "isin") == 0 || strcmp(target, "isout") == 0) {
    Serial.printf("%s: %s\n", target, liftResult(lidlift::markHandle(target[2] == 'o')));
  } else if (strcmp(target, "zero") == 0 && parseMm(arg, &mm)) {
    const bool ok = !lidlift::isRunning() && scroll::zero(mm) == scroll::Result::kOk;
    Serial.printf("zero %ld mm: %s\n", static_cast<long>(mm), ok ? "ok" : "refused");
    g_changed |= ok;
  } else if (strcmp(target, "?") == 0) {
    printLiftStatus();
  } else {
    printLiftHelp();
  }
}

// ---- Fish feeder console (PROFILE_FISH_FEEDER) ----

void printFeedHelp() {
  Serial.println(
      "feeder console: 'feed [n]' feed all or feeder n; 'back <n>' / 'fwd <n>' one stroke (tune "
      "FEED_BACK_MS / FEED_FORWARD_MS); 'stop'; 'reset [n]' refilled; '?' status");
}

void printFeedStatus() {
  for (size_t id = 1; id <= feeder::count(); ++id) {
    Serial.printf("feeder %u (GPIO%u): %s, fed %lu of %lu\n", static_cast<unsigned>(id),
                  pins::kFeederServos[id - 1], feeder::isFeeding(id) ? "feeding" : "idle",
                  static_cast<unsigned long>(feeder::fed(id)),
                  static_cast<unsigned long>(config::kFeederCells - 1));
  }
  if (wifi_time::supported()) {
    static const char* const kNames[] = {"no network saved", "connecting", "time set", "failed, will retry"};
    char ssid[wifi_time::kMaxSsid + 1];
    wifi_time::ssid(ssid);
    Serial.printf("wifi time: %s%s%s (set the network from the app)\n",
                  kNames[static_cast<size_t>(wifi_time::state())], ssid[0] ? ", network " : "", ssid);
  }
}

const char* feedResult(feeder::Result r) {
  switch (r) {
    case feeder::Result::kOk: return "ok";
    case feeder::Result::kUnsupported: return "unsupported";
    case feeder::Result::kBadFeeder: return "no such feeder";
    case feeder::Result::kBusy: return "busy";
  }
  return "?";
}

void handleFeed(char* target, char* arg) {
  int32_t id = 0;
  const bool hasId = parseMm(arg, &id) && id >= 0;
  if (strcmp(target, "feed") == 0 && (arg == nullptr || hasId)) {
    const feeder::Result r = feeder::feed(static_cast<uint32_t>(id));
    Serial.printf("feed: %s\n", feedResult(r));
    g_changed |= r == feeder::Result::kOk;
  } else if ((strcmp(target, "back") == 0 || strcmp(target, "fwd") == 0) && hasId) {
    Serial.printf("%s %ld: %s\n", target, static_cast<long>(id),
                  feedResult(feeder::stroke(static_cast<uint32_t>(id), target[0] == 'f')));
  } else if (strcmp(target, "stop") == 0 || strcmp(target, "s") == 0) {
    feeder::stop();
    g_changed = true;
    Serial.println("stopped");
  } else if (strcmp(target, "reset") == 0 && (arg == nullptr || hasId)) {
    Serial.printf("reset: %s\n", feedResult(feeder::reset(static_cast<uint32_t>(id))));
  } else if (strcmp(target, "?") == 0) {
    printFeedStatus();
  } else {
    printFeedHelp();
  }
}

void handle(char* line) {
  for (char* p = line; *p; ++p) *p = static_cast<char>(tolower(*p));
  char* target = strtok(line, " \t");
  if (target == nullptr) return;
  char* verb = strtok(nullptr, " \t");

  if (feeder::count() > 0) {
    handleFeed(target, verb);
    return;
  }
  if (relay::kChannelCount == 0) {
    handleLift(target, verb, strtok(nullptr, " \t"));
    return;
  }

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

bool enabled() { return relay::kChannelCount > 0 || lidlift::supported() || feeder::count() > 0; }

}  // namespace

void begin() {
  if (feeder::count() > 0) {
    printFeedHelp();
    printFeedStatus();
    return;
  }
  if (lidlift::supported()) {
    printLiftHelp();
    printLiftStatus();
    return;
  }
  if (relay::kChannelCount == 0) return;
  printHelp();
  printStatus();
}

bool tick() {
  if (!enabled()) return false;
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
