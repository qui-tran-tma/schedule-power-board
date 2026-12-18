#pragma once

#include <stdint.h>

// String spool on a 360 deg continuous servo (SG996R). PROFILE_SCROLL_SERVO only; on other
// profiles every command returns kUnsupported. Non-blocking: call tick() from loop().
//
// No position sensor. Position is dead-reckoned: run time x calibrated speed per direction
// (SCROLL_CW_MM_PER_S / SCROLL_CCW_MM_PER_S). It drifts with load and supply voltage, so
// re-zero at a known point. Position persists in NVS when a move ends.
// mm, positive = clockwise.
namespace scroll {

enum class Result : uint8_t { kOk, kUnsupported, kBadArgs, kBusy };

struct State {
  int32_t positionMm;
  int32_t targetMm;
  bool moving;
};

void begin();
// Stop PWM, latch signal LOW and servo power off for deep sleep.
void prepareSleep();
// Keep servo 5 V on between moves (call with BLE connected state). Off again when false.
void keepPowered(bool on);
// Between moves send the stop pulse instead of no pulses, so the servo stays driven (lid
// lift: string holds the lid while the handle swings). Off = no pulses (default).
void setHold(bool on);
// Keep the servo 5 V rail on (no pulses to this servo) for another servo sharing it.
// Returns ms to wait before that servo responds (rail was off), else 0.
uint32_t holdRail(bool on);
bool supported();
int32_t minMm();
int32_t maxMm();

// Start a move (replaces a running one). Target must be in minMm()..maxMm().
Result moveBy(int32_t deltaMm);
Result moveTo(int32_t positionMm);
// Stop now; position = where it stopped. kOk even if idle.
Result stop();
// Declare the current position (idle only, kBusy while moving).
Result zero(int32_t positionMm);

State state();
bool isMoving();

// Drive the servo. Returns true when a move finished this tick.
bool tick();

}  // namespace scroll
