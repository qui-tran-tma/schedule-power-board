#pragma once

#include <stdint.h>

// Lid lift v2: two MG996R servos on the scroll profile (LID_LIFT_V2=1).
//   Servo 1 = scroll spool (360 deg continuous, src/scroll.*), pulls the lid string.
//   Servo 2 = handle (360 deg continuous, same MG996R), run for a calibrated time to swing
//             90 deg: in = pointing down, out = horizontal under the lid. No position
//             sensor: position is dead-reckoned (boot = in, stopped mid-run = unknown).
//
// One lift cycle, each step waits for the previous one to finish:
//   0. servo 2 runs the handle in for the full in time (always, against its stop), stop
//   1. servo 1 pulls N mm, stop
//   2. servo 2 swings the handle out (lid rests on it), stop
//   3. servo 1 releases M mm (string slack), stop
//   4. servo 2 swings the handle in: lid drops
//   5. servo 1 position is declared 0 (no movement), ready for the next cycle
//
// Non-blocking: call tick() from loop(). start/stop/setHandle/state are safe from the loop
// (console) and the NimBLE task (LiftLid / SetLidHandle / StopScroll); module mutex.
// Scroll moves from the app (BLE) during a cycle abort it.
namespace lidlift {

enum class Result : uint8_t { kOk, kUnsupported, kBadArgs, kBusy };

// Values match powerboard.LidStep.
enum class Step : uint8_t {
  kIdle = 0,
  kHome = 1,        // 0. handle in first (full run, mechanical stop), then pause
  kPull = 2,        // 1. servo 1 pulling N mm
  kPullStop = 3,    //    stop
  kSwingOut = 4,    // 2. handle swinging out, then stop
  kReturn = 5,      // 3. servo 1 releasing M mm
  kReturnStop = 6,  //    stop
  kSwingIn = 7,     // 4. handle swinging in, lid drops
};

struct State {
  Step step;
  bool handleOut;      // at or running to out
  bool handleDriven;   // servo 2 running now
  bool handleUnknown;  // stopped mid-run / after a jog: position not known
};

bool supported();
void begin();
// Latch the handle signal LOW for deep sleep.
void prepareSleep();

// Start one cycle pulling pullMm (signed, + = clockwise like MoveScroll) from where servo 1 is,
// then releasing releaseMm the other way (0 = same as the pull). Both ends must be in range.
Result start(int32_t pullMm, uint32_t releaseMm = 0);
// Abort: servo 1 stops where it is, handle stays where it is (it may be holding the lid).
void stop();
// Manual handle swing (idle only): true = out, false = in. No-op if already there.
Result setHandle(bool out);
// Bench calibration (idle only): run servo 2 for |ms| (<= 3000), + = out direction.
// Position becomes unknown; mark it with markHandle once it is at in or out.
Result jogHandle(int32_t ms);
// Declare where the handle is now (after a jog or a hand move).
Result markHandle(bool out);
// Stop servo 2 now (pulses off). Aborts a running cycle (servo 1 stops where it is).
Result stopHandle();

bool isRunning();
State state();
// Human-readable step name, for the console.
const char* stepName();

// Advance the cycle. Returns true when a cycle finished or aborted this tick.
bool tick();

}  // namespace lidlift
