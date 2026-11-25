#pragma once

// Serial (USB CDC) bench console for relays. Non-blocking, call tick() from loop().
//   "1 on" / "1 off" / "1"   set or toggle CH1 (same for 2, 3)
//   "all on" / "all off"     every channel
//   "test"                   walk CH1..CH3: cut load 1 s, restore, 1 s gap
//   "test 2"                 same, one channel. Any set/toggle command stops a test
//   "?"                      print states
// "on" = load powered (coil released, COM-NC closed), "off" = coil energised.
namespace console {

void begin();
// Returns true when a relay state changed (caller notifies the BLE app).
bool tick();

}  // namespace console
