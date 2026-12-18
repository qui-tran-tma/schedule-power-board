#include "feeder.h"

#include <Arduino.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <array>

#include "config.h"
#include "pins.h"

// Run pulses: 1000 = clockwise, 2000 = anticlockwise (as scroll.cpp). Slow on purpose: the
// stroke ends stalled on a hard stop. Swap FEED_FORWARD_US / FEED_BACK_US if a servo turns
// the wrong way (forward must advance the carousel).
#ifndef FEED_STOP_US
#define FEED_STOP_US 1500  // brake between strokes; idle = no pulses
#endif
#ifndef FEED_FORWARD_US
#define FEED_FORWARD_US 1650
#endif
#ifndef FEED_BACK_US
#define FEED_BACK_US 1350
#endif
// Stroke run times: a little longer than the swing between the stops needs. Too short =
// missed dish, too long = servo stalls longer.
#ifndef FEED_BACK_MS
#define FEED_BACK_MS 900
#endif
#ifndef FEED_FORWARD_MS
#define FEED_FORWARD_MS 900
#endif
#ifndef FEED_PAUSE_MS
#define FEED_PAUSE_MS 300  // brake + settle after each stroke
#endif

namespace feeder {
namespace {

constexpr size_t kCount = config::kFeederCount;
constexpr bool kSupported = kCount > 0;
constexpr size_t kSlots = kSupported ? kCount : 1;  // std::array of 0 is awkward to index
constexpr uint32_t kFreqHz = 50;         // 20 ms servo frame
constexpr uint8_t kResolutionBits = 14;  // ESP32-C3 LEDC max
constexpr float kPeriodUs = 1000000.0f / kFreqHz;
constexpr const char* kNamespace = "feeder";
constexpr const char* kKey = "fed";  // uint32 per feeder

enum class Step : uint8_t { kIdle, kBack, kBackStop, kForward, kForwardStop };

Step g_step = Step::kIdle;
uint32_t g_pending = 0;  // feeders still to run, bit per feeder
size_t g_active = 0;     // feeder being driven
bool g_single = false;   // console: one stroke, not a feed
uint32_t g_stepAtMs = 0;
std::array<uint32_t, kSlots> g_fed{};
bool g_dirty = false;  // g_fed changed: save from tick(), never on the BLE task

// feed/stop/reset run on the NimBLE host task, tick() on the loop task.
SemaphoreHandle_t g_lock = nullptr;

struct Guard {
  Guard() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(g_lock); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

bool validId(uint32_t id) { return id <= kCount; }  // 0 = all

uint32_t maskFor(uint32_t id) { return id == 0 ? (1UL << kCount) - 1 : 1UL << (id - 1); }

void writeUs(size_t i, uint32_t us) {
  const uint32_t duty = static_cast<uint32_t>(us * ((1UL << kResolutionBits) - 1) / kPeriodUs);
  ledcWrite(i, duty);  // LEDC channel = feeder index
}

// Caller holds g_lock.
void enter(Step step) {
  g_step = step;
  g_stepAtMs = millis();
  switch (step) {
    case Step::kBack:
      writeUs(g_active, FEED_BACK_US);
      Serial.printf("[feed] feeder %u back\n", static_cast<unsigned>(g_active + 1));
      break;
    case Step::kForward:
      writeUs(g_active, FEED_FORWARD_US);
      Serial.printf("[feed] feeder %u forward\n", static_cast<unsigned>(g_active + 1));
      break;
    case Step::kBackStop:
    case Step::kForwardStop:
      writeUs(g_active, FEED_STOP_US);
      break;
    case Step::kIdle:
      ledcWrite(g_active, 0);  // no pulses: servo off, no hum, no creep
      break;
  }
}

// Start the next queued feeder. False when the queue is empty. Caller holds g_lock.
bool startNext() {
  for (size_t i = 0; i < kCount; ++i) {
    if (g_pending & (1UL << i)) {
      g_active = i;
      enter(Step::kBack);
      return true;
    }
  }
  return false;
}

}  // namespace

void begin() {
  if (!kSupported) return;
  g_lock = xSemaphoreCreateMutex();
  for (size_t i = 0; i < kCount; ++i) {
    const uint8_t pin = pins::kFeederServos[i];
    gpio_hold_dis(static_cast<gpio_num_t>(pin));
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
    ledcSetup(i, kFreqHz, kResolutionBits);
    ledcWrite(i, 0);  // duty 0 before attach: pin stays LOW
    ledcAttachPin(pin, i);
  }
  Preferences prefs;
  if (prefs.begin(kNamespace, true)) {  // namespace absent on first boot
    if (prefs.getBytesLength(kKey) == sizeof(uint32_t) * kCount) {
      prefs.getBytes(kKey, g_fed.data(), sizeof(uint32_t) * kCount);
    }
    prefs.end();
  }
}

size_t count() { return kCount; }

void prepareSleep() {
  if (!kSupported) return;
  for (size_t i = 0; i < kCount; ++i) {
    const uint8_t pin = pins::kFeederServos[i];
    ledcDetachPin(pin);
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
    gpio_hold_en(static_cast<gpio_num_t>(pin));
  }
}

Result validate(uint32_t feederId) {
  if (!kSupported) return Result::kUnsupported;
  return validId(feederId) ? Result::kOk : Result::kBadFeeder;
}

Result feed(uint32_t feederId) {
  const Result v = validate(feederId);
  if (v != Result::kOk) return v;
  Guard guard;
  if (g_single) return Result::kBusy;  // console stroke running
  // Feeders are independent: one that is idle can be queued while another runs. Only the
  // servos take turns. Busy = every feeder asked for is already running or queued.
  const uint32_t add = maskFor(feederId) & ~g_pending;
  if (add == 0) return Result::kBusy;
  g_pending |= add;
  if (g_step == Step::kIdle) startNext();
  return Result::kOk;
}

Result stroke(uint32_t feederId, bool forward) {
  if (!kSupported) return Result::kUnsupported;
  if (feederId < 1 || feederId > kCount) return Result::kBadFeeder;
  Guard guard;
  if (g_step != Step::kIdle) return Result::kBusy;
  g_single = true;
  g_pending = 0;
  g_active = feederId - 1;
  enter(forward ? Step::kForward : Step::kBack);
  return Result::kOk;
}

Result stop() {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  g_pending = 0;
  g_single = false;
  g_step = Step::kIdle;
  for (size_t i = 0; i < kCount; ++i) ledcWrite(i, 0);
  return Result::kOk;
}

Result reset(uint32_t feederId) {
  const Result v = validate(feederId);
  if (v != Result::kOk) return v;
  Guard guard;
  const uint32_t mask = maskFor(feederId);
  for (size_t i = 0; i < kCount; ++i) {
    if (mask & (1UL << i)) g_fed[i] = 0;
  }
  g_dirty = true;
  return Result::kOk;
}

bool isBusy() {
  if (!kSupported) return false;
  Guard guard;
  return g_step != Step::kIdle;
}

bool isFeeding(uint32_t feederId) {
  if (!kSupported || feederId < 1 || feederId > kCount) return false;
  Guard guard;
  return g_step != Step::kIdle && !g_single && (g_pending & (1UL << (feederId - 1)));
}

uint32_t fed(uint32_t feederId) {
  if (!kSupported || feederId < 1 || feederId > kCount) return 0;
  Guard guard;
  return g_fed[feederId - 1];
}

bool tick() {
  if (!kSupported) return false;
  bool finished = false;
  bool save = false;
  std::array<uint32_t, kSlots> snapshot{};
  {
    Guard guard;
    const uint32_t elapsed = millis() - g_stepAtMs;
    switch (g_step) {
      case Step::kIdle:
        break;
      case Step::kBack:
        if (elapsed >= FEED_BACK_MS) enter(Step::kBackStop);
        break;
      case Step::kBackStop:
        if (elapsed >= FEED_PAUSE_MS) {
          if (g_single) {
            g_single = false;
            enter(Step::kIdle);
          } else {
            enter(Step::kForward);
          }
        }
        break;
      case Step::kForward:
        if (elapsed >= FEED_FORWARD_MS) enter(Step::kForwardStop);
        break;
      case Step::kForwardStop:
        if (elapsed >= FEED_PAUSE_MS) {
          enter(Step::kIdle);
          if (g_single) {
            g_single = false;
          } else {
            g_pending &= ~(1UL << g_active);
            ++g_fed[g_active];
            g_dirty = true;
            finished = true;  // this feeder is done: tell the app now, not when the queue ends
            if (!startNext()) Serial.println("[feed] done");
          }
        }
        break;
    }
    if (g_dirty && g_step == Step::kIdle) {
      g_dirty = false;
      save = true;
      snapshot = g_fed;
    }
  }
  if (save) {  // flash write outside the lock, on the loop task
    Preferences prefs;
    if (prefs.begin(kNamespace, false)) {
      prefs.putBytes(kKey, snapshot.data(), sizeof(uint32_t) * kCount);
      prefs.end();
    }
    finished = true;  // counts changed (feed done or reset): tell the app
  }
  return finished;
}

}  // namespace feeder
