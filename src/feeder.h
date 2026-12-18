#pragma once

#include <stddef.h>
#include <stdint.h>

// Fish feeders (PROFILE_FISH_FEEDER): one continuous servo per carousel of food dishes.
// The servo swings a hub between two hard stops; a ratchet advances the carousel exactly one
// dish per feed (back stroke: pawls click one tooth, forward stroke: carousel + 1 dish).
// Timed strokes run a little long into the stop, so no sensor and no drift.
// Non-blocking: call tick() from loop(). feeder_id is 1-based (1..count()), 0 = all.
namespace feeder {

enum class Result : uint8_t { kOk, kUnsupported, kBadFeeder, kBusy };

void begin();  // signal pins LOW, no pulses; fed counts from NVS
size_t count();
// Stop PWM and latch servo signals LOW for deep sleep.
void prepareSleep();

// Queue a feed. Feeders are independent: an idle one can be queued while another runs, the
// servos just take turns. kBusy only when every feeder asked for is already running or queued.
Result feed(uint32_t feederId);
// Check a feeder id without starting anything (used by schedules).
Result validate(uint32_t feederId);
// Servos off, queue dropped. kOk even if idle.
Result stop();
// Carousel refilled: fed count back to 0.
Result reset(uint32_t feederId);
// One stroke only, bench tuning from the serial console. kBusy while a feed runs.
Result stroke(uint32_t feederId, bool forward);

bool isBusy();
bool isFeeding(uint32_t feederId);  // running or queued
uint32_t fed(uint32_t feederId);    // feeds since the last reset

// Drive the strokes, save counts. Returns true when a feeder finished or a count changed.
bool tick();

}  // namespace feeder
