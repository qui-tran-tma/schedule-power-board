#include "lidlift.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cstdarg>

#include "config.h"
#include "pins.h"
#include "scroll.h"

#ifndef LID_LIFT_V2
#define LID_LIFT_V2 0
#endif
// Servo 2 = MG996R 360 deg continuous: no angle, only run direction + time. The handle is
// moved by running it for a calibrated time, then cutting pulses (motor off, gears hold).
// Run pulses: swap HANDLE_OUT_US / HANDLE_IN_US if it turns the wrong way.
#ifndef HANDLE_OUT_US
#define HANDLE_OUT_US 1000  // run direction that swings the handle out (down -> horizontal)
#endif
#ifndef HANDLE_IN_US
#define HANDLE_IN_US 2000  // run direction that swings it back in (horizontal -> down)
#endif
// Run time for the 90 deg swing each way. ~55 rpm unloaded at 5 V = ~250 ms per 90 deg.
// "In" is helped by gravity, "out" may carry the lid: tune each on the bench.
#ifndef HANDLE_OUT_MS
#define HANDLE_OUT_MS 250
#endif
#ifndef HANDLE_IN_MS
#define HANDLE_IN_MS 250
#endif
// "Stop" between steps: everything stands still this long before the next step.
#ifndef LIFT_PAUSE_MS
#define LIFT_PAUSE_MS 500
#endif

namespace lidlift {
namespace {

#if DEVICE_PROFILE == PROFILE_SCROLL_SERVO && LID_LIFT_V2
constexpr bool kSupported = true;
#else
constexpr bool kSupported = false;
#endif

constexpr uint8_t kChannel = 1;  // LEDC: scroll servo uses 0 (no buttons on this profile)
constexpr uint32_t kFreqHz = 50;
constexpr uint8_t kResolutionBits = 14;
constexpr float kPeriodUs = 1000000.0f / kFreqHz;
constexpr uint32_t kPauseMs = LIFT_PAUSE_MS;
constexpr int32_t kJogMaxMs = 3000;

static_assert(HANDLE_OUT_US >= 500 && HANDLE_OUT_US <= 2500, "HANDLE_OUT_US out of 500..2500");
static_assert(HANDLE_IN_US >= 500 && HANDLE_IN_US <= 2500, "HANDLE_IN_US out of 500..2500");
static_assert(HANDLE_OUT_MS > 0 && HANDLE_IN_MS > 0, "HANDLE_OUT/IN_MS must be > 0");
static_assert(!kSupported || config::kButtonCount == 0, "LEDC channel 1 clashes with buttons");

// Lock order: lidlift then scroll (scroll never calls back into lidlift).
SemaphoreHandle_t g_lock = nullptr;

struct Guard {
  Guard() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(g_lock); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

Step g_step = Step::kIdle;
uint32_t g_stepMs = 0;
int32_t g_startMm = 0;     // servo 1 position before the pull
int32_t g_pulledMm = 0;    // servo 1 target of the pull
int32_t g_releasedMm = 0;  // servo 1 target of the release
uint32_t g_cycleMs = 0;  // cycle start

// Handle position, dead-reckoned. Boot = in (hangs down). Stopped mid-run = unknown.
enum class Pos : uint8_t { kIn, kOut, kUnknown };
Pos g_handlePos = Pos::kIn;
int8_t g_handleDir = 0;       // running: +1 out, -1 in, 0 stopped (no pulses)
Pos g_handleTarget = Pos::kIn;  // where the running move ends (kUnknown for a jog)
uint32_t g_handleFromMs = 0;  // run time counts from here (after rail power settle)
uint32_t g_handleRunMs = 0;

void writeUs(uint32_t us) {
  ledcWrite(kChannel, static_cast<uint32_t>(us * ((1UL << kResolutionBits) - 1) / kPeriodUs));
}

const char* posName(Pos p) {
  switch (p) {
    case Pos::kIn: return "in (down)";
    case Pos::kOut: return "out (horizontal)";
    case Pos::kUnknown: return "unknown";
  }
  return "?";
}

// Serial console line for every step, whatever CORE_DEBUG_LEVEL is.
void say(const char* fmt, ...) {
  char buf[120];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.printf("[lid %lu.%03lu] %s\n", static_cast<unsigned long>(millis() / 1000),
                static_cast<unsigned long>(millis() % 1000), buf);
}

// Run servo 2 in dir (+1 out, -1 in) for runMs, ending at target. Rail on for the run.
void runHandle(int8_t dir, uint32_t runMs, Pos target) {
  const uint32_t settleMs = scroll::holdRail(true);
  g_handleDir = dir;
  g_handleTarget = target;
  g_handleFromMs = millis() + settleMs;
  g_handleRunMs = runMs;
  g_handlePos = Pos::kUnknown;  // until the run completes
  writeUs(dir > 0 ? HANDLE_OUT_US : HANDLE_IN_US);
}

// Swing to in/out. false = already there, nothing to do.
bool moveHandle(bool out) {
  const Pos target = out ? Pos::kOut : Pos::kIn;
  if (g_handleDir == 0 && g_handlePos == target) return false;
  runHandle(out ? 1 : -1, out ? HANDLE_OUT_MS : HANDLE_IN_MS, target);
  return true;
}

// No pulses: continuous servo motor off. Rail released unless a lift still needs it.
void haltHandle(bool completed) {
  ledcWrite(kChannel, 0);
  if (g_handleDir != 0) g_handlePos = completed ? g_handleTarget : Pos::kUnknown;
  g_handleDir = 0;
  scroll::holdRail(false);
}

// Ends a run whose time is up. true = it ended this call.
bool tickHandle(uint32_t now) {
  if (g_handleDir == 0) return false;
  const int32_t ran = static_cast<int32_t>(now - g_handleFromMs);
  if (ran < static_cast<int32_t>(g_handleRunMs)) return false;
  haltHandle(true);
  return true;
}

float secondsSince(uint32_t ms) { return (millis() - ms) / 1000.0f; }

void enter(Step step, uint32_t now) {
  g_step = step;
  g_stepMs = now;
}

bool beginMove(int32_t targetMm, Step next, uint32_t now) {
  if (scroll::moveTo(targetMm) != scroll::Result::kOk) return false;
  enter(next, now);
  return true;
}

// Ends the cycle. ok = completed, else aborted (servo 1 stopped, handle left as is).
void finish(bool ok, const char* why) {
  if (!ok) scroll::stop();
  scroll::setHold(false);
  const Step at = g_step;
  g_step = Step::kIdle;
  if (ok) {
    say("lift done in %.1f s", secondsSince(g_cycleMs));
  } else {
    say("lift ABORTED in step %u: %s. String stopped at %d mm, handle %s", static_cast<unsigned>(at),
        why, static_cast<int>(scroll::state().positionMm),
        g_handleDir != 0 ? "still running" : posName(g_handlePos));
  }
}

// Servo 1 reached its target? false = still moving. Sets *lost when it stopped elsewhere
// (app StopScroll / MoveScroll during the cycle).
bool arrived(int32_t targetMm, bool* lost) {
  if (scroll::isMoving()) {
    *lost = scroll::state().targetMm != targetMm;
    return false;
  }
  *lost = scroll::state().positionMm != targetMm;
  return !*lost;
}

}  // namespace

bool supported() { return kSupported; }

void begin() {
  if (!kSupported) return;
  g_lock = xSemaphoreCreateMutex();
  // Signal LOW first (pin floats from reset until here), then release the sleep hold, so the
  // pin never floats or pulses while the servo rail may be on.
  pinMode(pins::kHandleServo, OUTPUT);
  digitalWrite(pins::kHandleServo, LOW);
  gpio_hold_dis(static_cast<gpio_num_t>(pins::kHandleServo));
  ledcSetup(kChannel, kFreqHz, kResolutionBits);
  ledcWrite(kChannel, 0);  // duty 0 before attach: pin stays LOW
  ledcAttachPin(pins::kHandleServo, kChannel);
  // No pulses until a move: continuous servo stays off. Handle assumed in (hanging down).
  log_i("lid lift v2: handle GPIO%u out %u us %u ms, in %u us %u ms, pause %u ms",
        pins::kHandleServo, HANDLE_OUT_US, HANDLE_OUT_MS, HANDLE_IN_US, HANDLE_IN_MS,
        static_cast<unsigned>(kPauseMs));
}

void prepareSleep() {
  if (!kSupported) return;
  ledcDetachPin(pins::kHandleServo);
  pinMode(pins::kHandleServo, OUTPUT);
  digitalWrite(pins::kHandleServo, LOW);
  gpio_hold_en(static_cast<gpio_num_t>(pins::kHandleServo));
}

Result start(int32_t pullMm, uint32_t releaseMm) {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  if (g_step != Step::kIdle || g_handleDir != 0 || scroll::isMoving()) return Result::kBusy;
  if (pullMm == 0) return Result::kBadArgs;
  const int32_t from = scroll::state().positionMm;
  const int64_t to = static_cast<int64_t>(from) + pullMm;
  if (to < scroll::minMm() || to > scroll::maxMm()) return Result::kBadArgs;
  const int64_t pullLen = pullMm > 0 ? pullMm : -static_cast<int64_t>(pullMm);
  const int64_t releaseLen = releaseMm != 0 ? releaseMm : pullLen;
  const int64_t released = pullMm > 0 ? to - releaseLen : to + releaseLen;
  if (released < scroll::minMm() || released > scroll::maxMm()) return Result::kBadArgs;

  g_startMm = from;
  g_pulledMm = static_cast<int32_t>(to);
  g_releasedMm = static_cast<int32_t>(released);
  scroll::setHold(true);  // servo 1 powered and driven for the whole cycle
  const uint32_t now = millis();
  g_cycleMs = now;
  say("lift start: pull %d mm, release %d mm", static_cast<int>(pullMm),
      static_cast<int>(releaseLen));
  // Step 0: handle in for the full run time, whatever the dead-reckoned position says. The
  // handle has a mechanical stop at in (quarter wheel), so an extra in is harmless. Servo 1
  // waits: the servos never run together.
  runHandle(-1, HANDLE_IN_MS, Pos::kIn);
  say("0/4 handle in first: start, run %u ms", static_cast<unsigned>(HANDLE_IN_MS));
  enter(Step::kHome, now);
  return Result::kOk;
}

void stop() {
  if (!kSupported) return;
  Guard guard;
  if (g_step == Step::kIdle) return;
  finish(false, "stop");
}

Result setHandle(bool out) {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  if (g_step != Step::kIdle || g_handleDir != 0) return Result::kBusy;
  if (!moveHandle(out)) {
    say("handle %s: already there", posName(out ? Pos::kOut : Pos::kIn));
    return Result::kOk;
  }
  say("handle %s: start, run %u ms", posName(out ? Pos::kOut : Pos::kIn),
      static_cast<unsigned>(g_handleRunMs));
  return Result::kOk;
}

Result jogHandle(int32_t ms) {
  if (!kSupported) return Result::kUnsupported;
  if (ms == 0 || ms > kJogMaxMs || ms < -kJogMaxMs) return Result::kBadArgs;
  Guard guard;
  if (g_step != Step::kIdle || g_handleDir != 0) return Result::kBusy;
  runHandle(ms > 0 ? 1 : -1, static_cast<uint32_t>(ms > 0 ? ms : -ms), Pos::kUnknown);
  say("handle jog %s %ld ms", ms > 0 ? "out" : "in", static_cast<long>(ms > 0 ? ms : -ms));
  return Result::kOk;
}

Result markHandle(bool out) {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  if (g_handleDir != 0) return Result::kBusy;
  g_handlePos = out ? Pos::kOut : Pos::kIn;
  say("handle marked %s", posName(g_handlePos));
  return Result::kOk;
}

bool isRunning() { return kSupported && (g_step != Step::kIdle || g_handleDir != 0); }

Result stopHandle() {
  if (!kSupported) return Result::kUnsupported;
  Guard guard;
  const bool wasRunning = g_handleDir != 0;
  haltHandle(false);
  if (g_step != Step::kIdle) finish(false, "handle stop");
  say("handle stop: servo 2 off, position %s", wasRunning ? "unknown (stopped mid-run)"
                                                            : posName(g_handlePos));
  return Result::kOk;
}

State state() {
  if (!kSupported) return {Step::kIdle, false, false, false};
  Guard guard;
  const Pos shown = g_handleDir != 0 ? g_handleTarget : g_handlePos;
  return {g_step, g_handleDir > 0 || (g_handleDir == 0 && g_handlePos == Pos::kOut),
          g_handleDir != 0, g_handleDir == 0 && shown == Pos::kUnknown};
}

const char* stepName() {
  switch (g_step) {
    case Step::kIdle: return "idle";
    case Step::kHome: return "handle home";
    case Step::kPull: return "1 pull";
    case Step::kPullStop: return "1 stop";
    case Step::kSwingOut: return "2 handle out";
    case Step::kReturn: return "3 return";
    case Step::kReturnStop: return "3 stop";
    case Step::kSwingIn: return "4 handle in";
  }
  return "?";
}

bool tick() {
  if (!kSupported) return false;
  Guard guard;
  const uint32_t now = millis();
  const bool handleDone = tickHandle(now);
  if (handleDone && g_step == Step::kIdle) {
    say("handle %s: done", posName(g_handlePos));
    return true;
  }
  if (g_step == Step::kIdle) return false;
  const uint32_t elapsed = now - g_stepMs;
  bool lost = false;

  switch (g_step) {
    case Step::kIdle:
      return false;

    case Step::kHome:
      if (scroll::isMoving()) break;
      if (handleDone) {
        say("0/4 handle in first: done");
        enter(Step::kHome, now);  // pause counts from the end of the swing
        return false;
      }
      if (g_handleDir != 0 || elapsed < kPauseMs) return false;
      say("1/4 pull the string: start, %d -> %d mm", static_cast<int>(g_startMm),
          static_cast<int>(g_pulledMm));
      if (!beginMove(g_pulledMm, Step::kPull, now)) {
        finish(false, "pull refused");
        return true;
      }
      return false;

    case Step::kPull:
      if (arrived(g_pulledMm, &lost)) {
        say("1/4 pull the string: done at %d mm, %.1f s", static_cast<int>(g_pulledMm),
            secondsSince(g_stepMs));
        enter(Step::kPullStop, now);
      } else if (lost) {
        finish(false, "pull interrupted");
        return true;
      }
      return false;

    case Step::kPullStop:
      if (scroll::isMoving()) break;
      if (elapsed < kPauseMs) return false;
      if (moveHandle(true)) {
        say("2/4 handle out: start, run %u ms", static_cast<unsigned>(HANDLE_OUT_MS));
      } else {
        say("2/4 handle out: already out");
      }
      enter(Step::kSwingOut, now);
      return false;

    case Step::kSwingOut:
      if (scroll::isMoving()) break;
      if (handleDone) {
        say("2/4 handle out: done");
        enter(Step::kSwingOut, now);  // pause counts from the end of the swing
        return false;
      }
      if (g_handleDir != 0 || elapsed < kPauseMs) return false;
      say("3/4 release the string: start, %d -> %d mm", static_cast<int>(g_pulledMm),
          static_cast<int>(g_releasedMm));
      if (!beginMove(g_releasedMm, Step::kReturn, now)) {
        finish(false, "return refused");
        return true;
      }
      return false;

    case Step::kReturn:
      if (arrived(g_releasedMm, &lost)) {
        say("3/4 release the string: done at %d mm, %.1f s", static_cast<int>(g_releasedMm),
            secondsSince(g_stepMs));
        enter(Step::kReturnStop, now);
      } else if (lost) {
        finish(false, "return interrupted");
        return true;
      }
      return false;

    case Step::kReturnStop:
      if (scroll::isMoving()) break;
      if (elapsed < kPauseMs) return false;
      if (moveHandle(false)) {
        say("4/4 handle in: start, run %u ms, lid drops", static_cast<unsigned>(HANDLE_IN_MS));
      } else {
        say("4/4 handle in: already in");
      }
      enter(Step::kSwingIn, now);
      return false;

    case Step::kSwingIn:
      if (scroll::isMoving()) break;
      if (g_handleDir != 0) return false;
      say("4/4 handle in: done");
      // Released string end = new 0, so every cycle starts from the same mark.
      if (scroll::zero(0) != scroll::Result::kOk) {
        finish(false, "set position 0 refused");
        return true;
      }
      say("string position set to 0 mm");
      finish(true, nullptr);
      return true;
  }
  // Servo 1 started moving while it should stand still: someone else commanded it.
  finish(false, "scroll moved by another command");
  return true;
}

}  // namespace lidlift
