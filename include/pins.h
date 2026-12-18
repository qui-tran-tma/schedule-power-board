#pragma once

#include <stdint.h>

#include <array>

#include "config.h"

// ESP32-C3 Super Mini pin map, per profile.
namespace pins {

// Relay inputs, index 0 = CH1. Loads wired COM -> NC.
// Channels follow the strip's sockets left to right: CH1 = left (GPIO4), CH3 = right (GPIO1).
#if DEVICE_PROFILE == PROFILE_POWER_BOARD
constexpr std::array<uint8_t, config::kRelayCount> kRelays = {4, 3, 1};
#else
constexpr std::array<uint8_t, config::kRelayCount> kRelays = {};
#endif

// Servo button pushers (SG90 signal, servo on 5V), index 0 = button_id 1.
#if DEVICE_PROFILE == PROFILE_BUTTON_TESTER || DEVICE_PROFILE == PROFILE_SCHEDULED_BUTTON
constexpr std::array<uint8_t, config::kButtonCount> kButtonServos = {0};
#else
constexpr std::array<uint8_t, config::kButtonCount> kButtonServos = {};
#endif

// Fish feeder servos (SG996R 360 deg continuous, signal pin, servo on 5 V), index 0 = feeder_id 1.
#if DEVICE_PROFILE == PROFILE_FISH_FEEDER
constexpr std::array<uint8_t, config::kFeederCount> kFeederServos = {0, 1};
#else
constexpr std::array<uint8_t, config::kFeederCount> kFeederServos = {};
#endif

// Scroll servo (SG996R 360 deg continuous, signal pin, servo on 5 V). PROFILE_SCROLL_SERVO only.
constexpr uint8_t kScrollServo = 0;
// Optional servo 5 V switch (MOSFET / load switch gate). -1 = none, servo always powered.
#ifndef SCROLL_POWER_PIN
#define SCROLL_POWER_PIN -1
#endif
constexpr int8_t kScrollPower = SCROLL_POWER_PIN;

// Lid lift v2 handle servo (MG996R 180 deg positional, signal pin, same switched 5 V rail as
// the scroll servo). Used only when LID_LIFT_V2=1. GPIO3: free on this profile, not a
// strapping pin (avoid GPIO2/8/9).
#ifndef HANDLE_SERVO_PIN
#define HANDLE_SERVO_PIN 3
#endif
constexpr uint8_t kHandleServo = HANDLE_SERVO_PIN;

constexpr uint8_t kStatusLed = 8;  // onboard blue LED, active-LOW (also a strapping pin)

}  // namespace pins
