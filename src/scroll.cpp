#include "scroll.h"

#include <Arduino.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <math.h>

#include "config.h"
#include "pins.h"

// Pulse widths for a 360 deg continuous servo: kStopUs = stop, further from it = faster.
// Tune SCROLL_STOP_US until the servo stands still (or use the trim pot), then measure
// speed: run 10 s each way at the chosen pulses, measure string, divide by 10.
#ifndef SCROLL_STOP_US
#define SCROLL_STOP_US 1500
#endif
#ifndef SCROLL_CW_US
#define SCROLL_CW_US 1000  // clockwise run pulse
#endif
#ifndef SCROLL_CCW_US
#define SCROLL_CCW_US 2000  // counter-clockwise run pulse
#endif
// Default: 30 mm spool x ~55 rpm (SG996R at 5 V, unloaded) ~= 86 mm/s. Calibrate per build.
#ifndef SCROLL_CW_MM_PER_S
#define SCROLL_CW_MM_PER_S 80.0f
#endif
#ifndef SCROLL_CCW_MM_PER_S
#define SCROLL_CCW_MM_PER_S 80.0f
#endif
// Servo power switch (pins::kScrollPower). Level that turns the servo on, and time the servo
// electronics need after power-on before they follow pulses (not counted as travel).
#ifndef SCROLL_POWER_ACTIVE_HIGH
#define SCROLL_POWER_ACTIVE_HIGH 1
#endif
#ifndef SCROLL_POWER_SETTLE_MS
#define SCROLL_POWER_SETTLE_MS 50
#endif
#ifndef SCROLL_MIN_MM
#define SCROLL_MIN_MM 0
#endif
#ifndef SCROLL_MAX_MM
#define SCROLL_MAX_MM 1000
#endif

namespace scroll {
namespace {

#if DEVICE_PROFILE == PROFILE_SCROLL_SERVO
constexpr bool kSupported = true;
#else
constexpr bool kSupported = false;
#endif

constexpr uint8_t kChannel = config::kButtonCount;  // next free LEDC channel after buttons
constexpr uint32_t kFreqHz = 50;
constexpr uint8_t kResolutionBits = 14;
constexpr float kPeriodUs = 1000000.0f / kFreqHz;
constexpr float kCwMmPerMs = SCROLL_CW_MM_PER_S / 1000.0f;
constexpr float kCcwMmPerMs = SCROLL_CCW_MM_PER_S / 1000.0f;
constexpr int32_t kMinMm = SCROLL_MIN_MM;
constexpr int32_t kMaxMm = SCROLL_MAX_MM;
constexpr const char* kNamespace = "scroll";
constexpr const char* kPosKey = "pos_mm";

static_assert(kMinMm < kMaxMm, "SCROLL_MIN_MM must be below SCROLL_MAX_MM");
static_assert(SCROLL_CW_MM_PER_S > 0 && SCROLL_CCW_MM_PER_S > 0, "scroll speed must be > 0");
static_assert(kChannel < 6, "ESP32-C3 has 6 LEDC channels");

// Position at moveStartMs; while moving, live position = startMm +/- speed * elapsed.
float g_startMm = 0.0f;
int32_t g_targetMm = 0;
uint32_t g_moveStartMs = 0;
int8_t g_dir = 0;  // +1 clockwise, -1 counter-clockwise, 0 idle
bool g_dirty = false;  // position changed, save to NVS from tick() (not on the BLE task)

// moveBy/moveTo/stop/zero run on the NimBLE host task, tick() on the loop task.
SemaphoreHandle_t g_lock = nullptr;

struct Guard {
  Guard() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(g_lock); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

void writeUs(float us) {
  const uint32_t duty = static_cast<uint32_t>(us * ((1UL << kResolutionBits) - 1) / kPeriodUs);
  ledcWrite(kChannel, duty);
}

constexpr bool kHasPowerPin = pins::kScrollPower >= 0;

bool g_powered = false;   // servo 5 V currently on
bool g_keepPower = false; // app connected: keep servo powered between moves
bool g_hold = false;      // idle = stop pulse, not no pulses (lid lift sequence running)
bool g_railHold = false;  // keep the 5 V rail on for another servo on it (lid lift handle)

void servoPower(bool on) {
  g_powered = on;
  if (!kHasPowerPin) return;
  digitalWrite(pins::kScrollPower, on == static_cast<bool>(SCROLL_POWER_ACTIVE_HIGH) ? HIGH : LOW);
}

// No pulses: most analog continuous servos stop dead and draw idle current only.
// With a power switch the servo is cut completely, unless the app is connected.
// With hold on, keep sending the stop pulse and keep power: servo stays driven at rest.
void idleOutput() {
  if (g_hold) {
    writeUs(SCROLL_STOP_US);
    servoPower(true);
    return;
  }
  ledcWrite(kChannel, 0);
  servoPower(g_keepPower || g_railHold);
}

// Caller holds the lock.
float livePositionMm(uint32_t now) {
  if (g_dir == 0) return g_startMm;
  const int32_t elapsed = static_cast<int32_t>(now - g_moveStartMs);
  if (elapsed <= 0) return g_startMm;  // power-on settle, not moving yet
  const float rate = g_dir > 0 ? kCwMmPerMs : kCcwMmPerMs;
  return g_startMm + g_dir * rate * static_cast<float>(elapsed);
}

// Caller holds the lock.
void halt(float positionMm) {
  idleOutput();
  g_startMm = positionMm;
  g_targetMm = lroundf(positionMm);
  g_dir = 0;
  g_dirty = true;
}

// Caller holds the lock.
Result start(int32_t targetMm) {
  if (targetMm < kMinMm || targetMm > kMaxMm) return Result::kBadArgs;
  const uint32_t now = millis();
  const float from = livePositionMm(now);
  if (lroundf(from) == targetMm) {
    if (g_dir != 0) halt(from);
    return Result::kOk;
  }
  const bool wasOff = !g_powered;
  g_startMm = from;
  // Servo was unpowered: give its electronics time to start before counting travel.
  g_moveStartMs = now + (wasOff && kHasPowerPin ? SCROLL_POWER_SETTLE_MS : 0);
  g_targetMm = targetMm;
  g_dir = targetMm > from ? 1 : -1;
  servoPower(true);
  writeUs(g_dir > 0 ? SCROLL_CW_US : SCROLL_CCW_US);
  log_i("scroll %.1f -> %d mm", from, static_cast<int>(targetMm));
  return Result::kOk;
}

void save(float positionMm) {
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return;
  prefs.putFloat(kPosKey, positionMm);
  prefs.end();
}

}  // namespace

void begin() {
  if (!kSupported) return;
  g_lock = xSemaphoreCreateMutex();
  gpio_hold_dis(static_cast<gpio_num_t>(pins::kScrollServo));
  if (kHasPowerPin) {
    gpio_hold_dis(static_cast<gpio_num_t>(pins::kScrollPower));
    servoPower(false);  // set the off level first: relay must not click on at boot
    pinMode(pins::kScrollPower, OUTPUT);
  }
  ledcSetup(kChannel, kFreqHz, kResolutionBits);
  ledcAttachPin(pins::kScrollServo, kChannel);
  idleOutput();
  Preferences prefs;
  if (prefs.begin(kNamespace, true)) {
    g_startMm = prefs.getFloat(kPosKey, 0.0f);
    prefs.end();
  }
  g_targetMm = lroundf(g_startMm);
  log_i("scroll servo GPIO%u at %.1f mm, range %d..%d mm", pins::kScrollServo, g_startMm,
        static_cast<int>(kMinMm), static_cast<int>(kMaxMm));
}

void prepareSleep() {
  if (!kSupported) return;
  ledcDetachPin(pins::kScrollServo);
  pinMode(pins::kScrollServo, OUTPUT);
  digitalWrite(pins::kScrollServo, LOW);
  gpio_hold_en(static_cast<gpio_num_t>(pins::kScrollServo));
  if (kHasPowerPin) {
    servoPower(false);
    gpio_hold_en(static_cast<gpio_num_t>(pins::kScrollPower));
  }
}

void keepPowered(bool on) {
  if (!kSupported) return;
  Guard guard;
  if (g_keepPower == on) return;
  g_keepPower = on;
  if (g_dir == 0) servoPower(on);  // a running move keeps power until it ends
  log_i("scroll servo power %s", on ? "held on (connected)" : "released");
}

uint32_t holdRail(bool on) {
  if (!kSupported) return 0;
  Guard guard;
  const bool wasOff = !g_powered;
  g_railHold = on;
  if (g_dir == 0) idleOutput();
  return on && wasOff && kHasPowerPin ? SCROLL_POWER_SETTLE_MS : 0;
}

void setHold(bool on) {
  if (!kSupported) return;
  Guard guard;
  if (g_hold == on) return;
  g_hold = on;
  if (g_dir == 0) idleOutput();
}

bool supported() { return kSupported; }
int32_t minMm() { return kMinMm; }
int32_t maxMm() { return kMaxMm; }

Result moveBy(int32_t deltaMm) {
  if (!kSupported) return Result::kUnsupported;
  if (deltaMm == 0) return Result::kBadArgs;
  Guard guard;
  const int64_t target = static_cast<int64_t>(lroundf(livePositionMm(millis()))) + deltaMm;
  if (target < kMinMm || target > kMaxMm) return Result::kBadArgs;
  return start(static_cast<int32_t>(target));
}

Result moveTo(int32_t positionMm) {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  return start(positionMm);
}

Result stop() {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  if (g_dir != 0) {
    halt(livePositionMm(millis()));
    log_i("scroll stopped at %.1f mm", g_startMm);
  }
  return Result::kOk;
}

Result zero(int32_t positionMm) {
  if (!kSupported) return Result::kUnsupported;
  if (positionMm < kMinMm || positionMm > kMaxMm) return Result::kBadArgs;
  Guard guard;
  if (g_dir != 0) return Result::kBusy;
  halt(static_cast<float>(positionMm));
  log_i("scroll position set to %d mm", static_cast<int>(positionMm));
  return Result::kOk;
}

State state() {
  if (!kSupported) return {0, 0, false};
  Guard guard;
  const int32_t pos = lroundf(livePositionMm(millis()));
  return {pos, g_dir != 0 ? g_targetMm : pos, g_dir != 0};
}

bool isMoving() {
  if (!kSupported) return false;
  Guard guard;
  return g_dir != 0;
}

bool tick() {
  if (!kSupported) return false;
  bool finished = false;
  bool dirty = false;
  float pos = 0.0f;
  {
    Guard guard;
    if (g_dir != 0) {
      const float live = livePositionMm(millis());
      if ((g_dir > 0 && live >= g_targetMm) || (g_dir < 0 && live <= g_targetMm)) {
        halt(static_cast<float>(g_targetMm));
        log_i("scroll done at %d mm", static_cast<int>(g_targetMm));
        finished = true;
      }
    }
    dirty = g_dirty;
    g_dirty = false;
    pos = g_startMm;
  }
  if (dirty) save(pos);  // NVS write outside the lock
  return finished;
}

}  // namespace scroll
