#include "relay.h"

#include <Arduino.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <esp_attr.h>

#include <array>
#include <atomic>

#include "pins.h"
#include "power.h"

#ifndef RELAY_ACTIVE_HIGH
#define RELAY_ACTIVE_HIGH 0
#endif

namespace relay {
namespace {

constexpr uint8_t kCoilOn = RELAY_ACTIVE_HIGH ? HIGH : LOW;
constexpr uint8_t kCoilOff = RELAY_ACTIVE_HIGH ? LOW : HIGH;

// RTC memory: survives deep sleep so a wake does not flip loads back on.
RTC_DATA_ATTR std::array<bool, kChannelCount> g_powerOn{};
// Set by setPower() (any task), cleared by tick() on loop(): NVS writes stay off the BLE task.
std::atomic<bool> g_dirty{false};

bool valid(uint8_t channel) { return channel >= 1 && channel <= kChannelCount; }

constexpr char kNvsNs[] = "relay";
constexpr char kNvsKey[] = "on";  // bit i = CH(i+1) powered

uint8_t toMask() {
  uint8_t m = 0;
  for (size_t i = 0; i < kChannelCount; ++i) m |= g_powerOn[i] ? (1u << i) : 0;
  return m;
}

// Default all powered, so a blank NVS behaves like the old boot default.
void loadSaved() {
  const uint8_t allOn = static_cast<uint8_t>((1u << kChannelCount) - 1);
  Preferences prefs;
  uint8_t m = allOn;
  if (prefs.begin(kNvsNs, true)) {
    m = prefs.getUChar(kNvsKey, allOn);
    prefs.end();
  }
  for (size_t i = 0; i < kChannelCount; ++i) g_powerOn[i] = (m >> i) & 1u;
  log_i("relay states restored from NVS: 0x%02x", m);
}

// loop() only (via tick()). A flash write can stall for a page erase; on the NimBLE task that
// delayed the SetRelay reply past the app's 3 s timeout.
void save() {
  Preferences prefs;
  if (!prefs.begin(kNvsNs, false)) {
    log_e("relay NVS open failed");
    return;
  }
  prefs.putUChar(kNvsKey, toMask());
  prefs.end();
}

}  // namespace

void begin() {
  if (kChannelCount == 0) return;
  if (!power::wokeFromSleep()) loadSaved();
  for (size_t i = 0; i < kChannelCount; ++i) {
    const uint8_t level = g_powerOn[i] ? kCoilOff : kCoilOn;
    // Set the output level before enabling the driver / releasing the hold so the coil
    // never pulses at boot.
    digitalWrite(pins::kRelays[i], level);
    pinMode(pins::kRelays[i], OUTPUT);
    digitalWrite(pins::kRelays[i], level);
    gpio_hold_dis(static_cast<gpio_num_t>(pins::kRelays[i]));
  }
}

void prepareSleep() {
  for (size_t i = 0; i < kChannelCount; ++i) {
    gpio_hold_en(static_cast<gpio_num_t>(pins::kRelays[i]));
  }
}

bool setPower(uint8_t channel, bool powerOn) {
  if (!valid(channel)) return false;
  const size_t i = channel - 1;
  digitalWrite(pins::kRelays[i], powerOn ? kCoilOff : kCoilOn);
  const bool changed = g_powerOn[i] != powerOn;
  g_powerOn[i] = powerOn;
  if (changed) g_dirty = true;  // saved by tick(); repeats (schedule re-asserting a state) skip flash
  log_i("relay ch%u -> %s", channel, powerOn ? "ON (COM-NC closed)" : "OFF (COM-NC open)");
  return true;
}

void tick() {
  if (g_dirty.exchange(false)) save();
}

bool isPowerOn(uint8_t channel) { return valid(channel) && g_powerOn[channel - 1]; }

}  // namespace relay
