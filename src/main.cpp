#include <Arduino.h>

#include "ble_service.h"
#include "button.h"
#include "clock_sync.h"
#include "config.h"
#include "console.h"
#include "feeder.h"
#include "lidlift.h"
#include "pins.h"
#include "power.h"
#include "relay.h"
#include "scheduler.h"
#include "scroll.h"
#include "wifi_time.h"

void setup() {
  // Relays first: get coils into a known (de-energised) state before anything else.
  relay::begin();
  // Handle servo signal LOW before scroll::begin() touches the servo 5 V rail: a floating
  // signal makes the MG996R twitch when the rail comes on.
  lidlift::begin();  // lid lift v2 handle servo, signal LOW, no pulses until a lift
  button::begin();  // servos to released position
  feeder::begin();  // fish feeder servo signals LOW, no pulses until a feed
  scroll::begin();  // scroll servo stopped, position from NVS

  Serial.begin(115200);
  if (!power::wokeFromSleep()) delay(200);  // give USB CDC a moment; skip on timer wakes
  log_i("schedule-power-board %s boot, profile %u", FW_VERSION, config::kProfile);

  pinMode(pins::kStatusLed, OUTPUT);
  digitalWrite(pins::kStatusLed, HIGH);  // off
  power::begin();  // releases pin holds from deep sleep

  clock_sync::begin();
  wifi_time::begin();  // saved network: one NTP sync after boot, then Wi-Fi off
  scheduler::begin();
  ble_service::begin();
  console::begin();
}

void loop() {
#if defined(RELAY_TEST_ALL)
  // Bench test: walk CH1..CH3, energise each coil (power OFF) then release it.
  static uint32_t lastStep = 0;
  static uint8_t step = 0;  // even = energise, odd = release
  if (millis() - lastStep >= RELAY_TEST_PERIOD_MS) {
    lastStep = millis();
    const uint8_t ch = step / 2 + 1;
    const bool powerOn = step % 2;
    relay::setPower(ch, powerOn);
    Serial.printf("[test] CH%u (GPIO%u) -> %s\n", ch, pins::kRelays[ch - 1],
                  powerOn ? "coil released, NC closed, load ON" : "coil energised, NC open, load OFF");
    step = (step + 1) % 6;
  }
#elif defined(RELAY_TEST_CHANNEL)
  // Bench test: flip the channel every RELAY_TEST_PERIOD_MS.
  static uint32_t lastToggle = 0;
  if (millis() - lastToggle >= RELAY_TEST_PERIOD_MS) {
    lastToggle = millis();
    const bool next = !relay::isPowerOn(RELAY_TEST_CHANNEL);
    relay::setPower(RELAY_TEST_CHANNEL, next);
    Serial.printf("[test] ch%d power %s\n", RELAY_TEST_CHANNEL, next ? "ON" : "OFF");
  }
#endif

  // Serial relay console; changes are pushed to a connected app.
  bool changed = console::tick();
  // Button pushers: drive servos, tell the app when a press sequence ends.
  changed |= button::tick();
  // Lid lift v2: pull, handle out, release, handle in, position 0 (drives scroll + handle servos).
  // Before scroll::tick(): that one saves the new position before power::tick() may sleep.
  changed |= lidlift::tick();
  // Scroll servo: stop at target, tell the app when a move ends.
  changed |= scroll::tick();
  // Fish feeders: back + forward stroke per feeder, tell the app when a feed ends.
  changed |= feeder::tick();
  // Schedules: fire due entries (needs the app to have set the clock since boot).
  // Wi-Fi time: join, NTP, off. Before the scheduler so a fresh clock is used at once.
  changed |= wifi_time::tick();
  changed |= scheduler::tick();
  relay::tick();
  if (changed) ble_service::notifyStatus();
  ble_service::tick();

  // Status LED: solid when connected; slow blink when advertising (mains only, saves battery).
  static uint32_t last = 0;
  static bool led = false;
  const uint32_t now = millis();
  const bool connected = ble_service::isConnected();
  scroll::keepPowered(connected);  // servo powered for the whole app session (lid lift holds its own)
  if (connected) {
    digitalWrite(pins::kStatusLed, LOW);
  } else if (config::kLowPower) {
    digitalWrite(pins::kStatusLed, HIGH);
  } else if (now - last >= 1000) {
    last = now;
    led = !led;
    digitalWrite(pins::kStatusLed, led ? LOW : HIGH);
  }

  // Battery mode: deep sleep when nothing needs the board awake. Does not return if it sleeps.
  bool pressing = false;
  for (size_t id = 1; id <= button::count(); ++id) pressing |= button::isPressing(id);
  power::tick(connected || pressing || scroll::isMoving() || lidlift::isRunning() || feeder::isBusy());

  delay(20);
}
