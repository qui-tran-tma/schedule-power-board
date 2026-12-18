#include "wifi_time.h"

#include <Arduino.h>

#include "config.h"

#if WIFI_TIME

#include <Preferences.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <string.h>
#include <time.h>

#include "clock_sync.h"

namespace wifi_time {
namespace {

constexpr const char* kNamespace = "wifi";
constexpr const char* kSsidKey = "ssid";
constexpr const char* kPassKey = "pass";
constexpr const char* kNtp1 = "pool.ntp.org";
constexpr const char* kNtp2 = "time.google.com";
constexpr uint32_t kJoinTimeoutMs = 20000;
constexpr uint32_t kNtpTimeoutMs = 15000;
constexpr uint32_t kRetryMs = 5UL * 60 * 1000;
constexpr uint32_t kBootDelayMs = 2000;  // let BLE start advertising first

enum class Phase : uint8_t { kIdle, kWait, kJoin, kNtp };

struct Credentials {
  char ssid[kMaxSsid + 1] = "";
  char password[kMaxPassword + 1] = "";
};

Credentials g_saved;    // loop task only
Credentials g_pending;  // written on the BLE task, taken by tick()
bool g_hasPending = false;
char g_ssidCopy[kMaxSsid + 1] = "";  // for ssid(), under g_lock
State g_state = State::kOff;         // under g_lock
Phase g_phase = Phase::kIdle;
uint32_t g_phaseAtMs = 0;
uint32_t g_waitMs = 0;

// configure()/state()/ssid() run on the NimBLE host task, tick() on the loop task.
SemaphoreHandle_t g_lock = nullptr;

struct Guard {
  Guard() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(g_lock); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

// Returns true if the state changed.
bool setState(State s) {
  Guard guard;
  const bool changed = g_state != s;
  g_state = s;
  return changed;
}

void radioOff() {
  sntp_stop();
  WiFi.disconnect(true, false);  // radio off, keep nothing in the Wi-Fi driver's own NVS
  WiFi.mode(WIFI_OFF);
}

void waitThenJoin(uint32_t ms) {
  g_phase = Phase::kWait;
  g_phaseAtMs = millis();
  g_waitMs = ms;
}

void join() {
  log_i("wifi: joining '%s'", g_saved.ssid);
  WiFi.persistent(false);  // credentials live in our own NVS namespace only
  WiFi.mode(WIFI_STA);
  WiFi.begin(g_saved.ssid, g_saved.password[0] != '\0' ? g_saved.password : nullptr);
  g_phase = Phase::kJoin;
  g_phaseAtMs = millis();
}

bool fail(const char* why) {
  log_w("wifi: %s, retry in %lu s", why, static_cast<unsigned long>(kRetryMs / 1000));
  radioOff();
  waitThenJoin(kRetryMs);
  return setState(State::kFailed);
}

void store(const Credentials& c) {
  Preferences prefs;
  if (!prefs.begin(kNamespace, false)) return;
  if (c.ssid[0] == '\0') {
    prefs.clear();
  } else {
    prefs.putString(kSsidKey, c.ssid);
    prefs.putString(kPassKey, c.password);
  }
  prefs.end();
}

}  // namespace

bool supported() { return true; }

void begin() {
  g_lock = xSemaphoreCreateMutex();
  Preferences prefs;
  if (prefs.begin(kNamespace, true)) {  // namespace absent until a network is saved
    prefs.getString(kSsidKey, g_saved.ssid, sizeof(g_saved.ssid));
    prefs.getString(kPassKey, g_saved.password, sizeof(g_saved.password));
    prefs.end();
  }
  strlcpy(g_ssidCopy, g_saved.ssid, sizeof(g_ssidCopy));
  if (g_saved.ssid[0] != '\0') {
    g_state = State::kConnecting;
    waitThenJoin(kBootDelayMs);
  }
}

Result configure(const char* ssid, const char* password) {
  const size_t ssidLen = strlen(ssid);
  const size_t passLen = strlen(password);
  if (ssidLen > kMaxSsid) return Result::kBadArgs;
  if (ssidLen > 0 && passLen != 0 && (passLen < kMinPassword || passLen > kMaxPassword)) {
    return Result::kBadArgs;
  }
  Guard guard;
  strlcpy(g_pending.ssid, ssid, sizeof(g_pending.ssid));
  strlcpy(g_pending.password, ssidLen > 0 ? password : "", sizeof(g_pending.password));
  g_hasPending = true;
  strlcpy(g_ssidCopy, ssid, sizeof(g_ssidCopy));
  g_state = ssidLen > 0 ? State::kConnecting : State::kOff;
  return Result::kOk;
}

State state() {
  Guard guard;
  return g_state;
}

void ssid(char* out) {
  Guard guard;
  strlcpy(out, g_ssidCopy, kMaxSsid + 1);
}

bool tick() {
  bool hasNew = false;
  {
    Guard guard;
    if (g_hasPending) {
      g_saved = g_pending;
      memset(g_pending.password, 0, sizeof(g_pending.password));
      g_hasPending = false;
      hasNew = true;
    }
  }
  if (hasNew) {  // flash write + radio on the loop task
    store(g_saved);
    if (g_phase == Phase::kJoin || g_phase == Phase::kNtp) radioOff();
    if (g_saved.ssid[0] == '\0') {
      log_i("wifi: network forgotten");
      g_phase = Phase::kIdle;
      return true;
    }
    join();
    return true;
  }

  const uint32_t elapsed = millis() - g_phaseAtMs;
  switch (g_phase) {
    case Phase::kIdle:
      return false;

    case Phase::kWait:
      if (elapsed < g_waitMs) return false;
      join();
      return setState(State::kConnecting);

    case Phase::kJoin:
      if (WiFi.status() == WL_CONNECTED) {
        log_i("wifi: joined, asking for the time");
        sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
        configTime(0, 0, kNtp1, kNtp2);  // UTC; clock_sync applies the local offset
        g_phase = Phase::kNtp;
        g_phaseAtMs = millis();
        return false;
      }
      return elapsed >= kJoinTimeoutMs ? fail("could not join the network") : false;

    case Phase::kNtp:
      if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        const bool ok = clock_sync::set(static_cast<uint64_t>(time(nullptr)), clock_sync::utcOffsetMin());
        if (!ok) return fail("time server sent an implausible time");
        radioOff();
        g_phase = Phase::kIdle;  // once per boot: the crystal keeps it from here
        setState(State::kDone);
        return true;
      }
      return elapsed >= kNtpTimeoutMs ? fail("no answer from the time server") : false;
  }
  return false;
}

}  // namespace wifi_time

#else  // !WIFI_TIME: no Wi-Fi stack in this build

namespace wifi_time {

bool supported() { return false; }
void begin() {}
Result configure(const char*, const char*) { return Result::kUnsupported; }
State state() { return State::kOff; }
void ssid(char* out) { out[0] = '\0'; }
bool tick() { return false; }

}  // namespace wifi_time

#endif
