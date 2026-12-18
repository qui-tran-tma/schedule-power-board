#pragma once

#include <stddef.h>
#include <stdint.h>

// Wall clock from the internet (WIFI_TIME=1 envs only, else kUnsupported). Network name and
// password are saved in NVS. Once per boot, and once after new credentials: join the network,
// ask an NTP server, hand the time to clock_sync, turn Wi-Fi off. Failed attempts retry
// every kRetryMs until one works. Non-blocking: call tick() from loop().
namespace wifi_time {

// Values match powerboard.WifiSync (static_assert in protocol.cpp).
enum class State : uint8_t { kOff, kConnecting, kDone, kFailed };
enum class Result : uint8_t { kOk, kUnsupported, kBadArgs };

constexpr size_t kMaxSsid = 32;
constexpr size_t kMinPassword = 8;
constexpr size_t kMaxPassword = 63;

bool supported();
void begin();  // load the saved network, first attempt starts on the next tick()

// Save a network and sync now. Empty ssid = forget. Safe on the BLE task: only stashes the
// strings, tick() writes the flash and drives Wi-Fi.
Result configure(const char* ssid, const char* password);

State state();
// Saved network name, "" if none. out must hold kMaxSsid + 1.
void ssid(char* out);

// Returns true when the state changed (tell the app).
bool tick();

}  // namespace wifi_time
