#include "protocol.h"

#include <Arduino.h>
#include <pb_decode.h>
#include <pb_encode.h>
#include <string.h>

#include "button.h"
#include "clock_sync.h"
#include "config.h"
#include "feeder.h"
#include "lidlift.h"
#include "power_board.pb.h"
#include "relay.h"
#include "scheduler.h"
#include "scroll.h"
#include "wifi_time.h"

namespace protocol {
namespace {

static_assert(powerboard_Response_size <= kMaxFrame, "Response can outgrow kMaxFrame");
static_assert(powerboard_Request_size <= kMaxFrame, "Request can outgrow kMaxFrame");
static_assert(config::kRelayCount <= 3, "Status.relays max_count is 3 in power_board.options");
static_assert(config::kProfile == powerboard_Profile_PROFILE_POWER_BOARD ||
                  config::kProfile == powerboard_Profile_PROFILE_BUTTON_TESTER ||
                  config::kProfile == powerboard_Profile_PROFILE_SCHEDULED_BUTTON ||
                  config::kProfile == powerboard_Profile_PROFILE_SCROLL_SERVO ||
                  config::kProfile == powerboard_Profile_PROFILE_FISH_FEEDER,
              "config.h profile ids must match powerboard.Profile");
static_assert(config::kFeederCount <= 2, "Status.feeders max_count is 2 in power_board.options");

void fillStatus(powerboard_Status& s) {
  s.relays_count = relay::kChannelCount;
  for (size_t i = 0; i < relay::kChannelCount; ++i) {
    const uint8_t ch = i + 1;
    s.relays[i].channel = static_cast<powerboard_Channel>(ch);
    s.relays[i].power_on = relay::isPowerOn(ch);
  }
  s.uptime_s = millis() / 1000;
  s.buttons_count = button::count();
  for (size_t i = 0; i < button::count(); ++i) {
    s.buttons[i].button_id = i + 1;
    s.buttons[i].pressing = button::isPressing(i + 1);
  }
  s.unix_s = clock_sync::unixNow();
  s.schedule_mask = scheduler::usedMask();
  s.utc_offset_min = clock_sync::utcOffsetMin();
  if (scroll::supported()) {
    const scroll::State st = scroll::state();
    s.has_scroll = true;
    s.scroll.position_mm = st.positionMm;
    s.scroll.target_mm = st.targetMm;
    s.scroll.moving = st.moving;
  }
  if (lidlift::supported()) {
    const lidlift::State lid = lidlift::state();
    s.has_lid = true;
    s.lid.step = static_cast<powerboard_LidStep>(lid.step);
    s.lid.handle_out = lid.handleOut;
    s.lid.handle_driven = lid.handleDriven;
    s.lid.handle_unknown = lid.handleUnknown;
  }
  s.feeders_count = feeder::count();
  for (size_t i = 0; i < feeder::count(); ++i) {
    s.feeders[i].feeder_id = i + 1;
    s.feeders[i].feeding = feeder::isFeeding(i + 1);
    s.feeders[i].fed = feeder::fed(i + 1);
  }
  s.wifi = static_cast<powerboard_WifiSync>(wifi_time::state());
}

void fillInfo(powerboard_DeviceInfo& info) {
  info.profile = static_cast<powerboard_Profile>(config::kProfile);
  strncpy(info.fw_version, FW_VERSION, sizeof(info.fw_version) - 1);
  info.relay_count = config::kRelayCount;
  info.button_count = config::kButtonCount;
  info.max_schedules = config::kMaxSchedules;
  if (config::kLowPower) {
    info.sleep_interval_s = config::kSleepIntervalS;
    info.awake_window_ms = config::kAdvWindowMs;
    info.idle_disconnect_s = config::kIdleDisconnectS;
  }
  if (scroll::supported()) {
    info.scroll_min_mm = scroll::minMm();
    info.scroll_max_mm = scroll::maxMm();
  }
  info.lid_lift = lidlift::supported();
  info.feeder_count = feeder::count();
  if (feeder::count() > 0) info.feeder_cells = config::kFeederCells;
  info.wifi_time = wifi_time::supported();
  wifi_time::ssid(info.wifi_ssid);
}

powerboard_ErrorCode toError(button::Result r) {
  switch (r) {
    case button::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case button::Result::kBadButton:
      return button::count() == 0 ? powerboard_ErrorCode_ERROR_UNSUPPORTED
                                  : powerboard_ErrorCode_ERROR_BAD_BUTTON;
    case button::Result::kBadArgs:
      return powerboard_ErrorCode_ERROR_BAD_ARGS;
    case button::Result::kBusy:
      return powerboard_ErrorCode_ERROR_BUSY;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

powerboard_ErrorCode toError(scroll::Result r) {
  switch (r) {
    case scroll::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case scroll::Result::kUnsupported:
      return powerboard_ErrorCode_ERROR_UNSUPPORTED;
    case scroll::Result::kBadArgs:
      return powerboard_ErrorCode_ERROR_BAD_ARGS;
    case scroll::Result::kBusy:
      return powerboard_ErrorCode_ERROR_BUSY;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

powerboard_ErrorCode toError(lidlift::Result r) {
  switch (r) {
    case lidlift::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case lidlift::Result::kUnsupported:
      return powerboard_ErrorCode_ERROR_UNSUPPORTED;
    case lidlift::Result::kBadArgs:
      return powerboard_ErrorCode_ERROR_BAD_ARGS;
    case lidlift::Result::kBusy:
      return powerboard_ErrorCode_ERROR_BUSY;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

powerboard_ErrorCode toError(feeder::Result r) {
  switch (r) {
    case feeder::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case feeder::Result::kUnsupported:
      return powerboard_ErrorCode_ERROR_UNSUPPORTED;
    case feeder::Result::kBadFeeder:
      return powerboard_ErrorCode_ERROR_BAD_BUTTON;
    case feeder::Result::kBusy:
      return powerboard_ErrorCode_ERROR_BUSY;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

powerboard_ErrorCode toError(wifi_time::Result r) {
  switch (r) {
    case wifi_time::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case wifi_time::Result::kUnsupported:
      return powerboard_ErrorCode_ERROR_UNSUPPORTED;
    case wifi_time::Result::kBadArgs:
      return powerboard_ErrorCode_ERROR_BAD_ARGS;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

static_assert(static_cast<int>(wifi_time::State::kFailed) == powerboard_WifiSync_WIFI_SYNC_FAILED,
              "wifi_time::State must match powerboard.WifiSync");
static_assert(sizeof(powerboard_DeviceInfo::wifi_ssid) == wifi_time::kMaxSsid + 1 &&
                  sizeof(powerboard_SetWifi::ssid) == wifi_time::kMaxSsid + 1 &&
                  sizeof(powerboard_SetWifi::password) > wifi_time::kMaxPassword,
              "power_board.options sizes must match wifi_time limits");

static_assert(static_cast<int>(lidlift::Step::kSwingIn) == powerboard_LidStep_LID_STEP_HANDLE_IN,
              "lidlift::Step must match powerboard.LidStep");

powerboard_ErrorCode toError(scheduler::Result r) {
  switch (r) {
    case scheduler::Result::kOk:
      return powerboard_ErrorCode_ERROR_NONE;
    case scheduler::Result::kUnsupported:
      return powerboard_ErrorCode_ERROR_UNSUPPORTED;
    case scheduler::Result::kBadSlot:
    case scheduler::Result::kEmpty:
    case scheduler::Result::kBadEntry:
      return powerboard_ErrorCode_ERROR_BAD_SCHEDULE;
    case scheduler::Result::kStorage:
      return powerboard_ErrorCode_ERROR_STORAGE;
  }
  return powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
}

// protobuf -> scheduler entry. False if the action is missing or fields overflow.
bool toEntry(const powerboard_Schedule& in, scheduler::Entry& out) {
  if (in.minute_of_day > 0xFFFF || in.weekdays > 0xFF) return false;
  out.enabled = in.enabled;
  out.minuteOfDay = in.minute_of_day;
  out.weekdays = in.weekdays;
  switch (in.which_action) {
    case powerboard_Schedule_relay_tag:
      out.action = scheduler::ActionType::kRelay;
      out.channel = in.action.relay.channel;
      out.powerOn = in.action.relay.power_on;
      return true;
    case powerboard_Schedule_press_tag: {
      const powerboard_PressButton& p = in.action.press;
      if (p.button_id > 0xFF || p.press_count > 0xFF || p.hold_ms > 0xFFFF || p.gap_ms > 0xFFFF) {
        return false;
      }
      out.action = scheduler::ActionType::kPress;
      out.buttonId = p.button_id;
      out.pressCount = p.press_count;
      out.holdMs = p.hold_ms;
      out.gapMs = p.gap_ms;
      return true;
    }
    case powerboard_Schedule_feed_tag:
      if (in.action.feed.feeder_id > 0xFF) return false;
      out.action = scheduler::ActionType::kFeed;
      out.buttonId = in.action.feed.feeder_id;
      return true;
    default:
      return false;
  }
}

void fromEntry(uint32_t id, const scheduler::Entry& in, powerboard_Schedule& out) {
  out.id = id;
  out.enabled = in.enabled;
  out.minute_of_day = in.minuteOfDay;
  out.weekdays = in.weekdays;
  if (in.action == scheduler::ActionType::kRelay) {
    out.which_action = powerboard_Schedule_relay_tag;
    out.action.relay.channel = static_cast<powerboard_Channel>(in.channel);
    out.action.relay.power_on = in.powerOn;
  } else if (in.action == scheduler::ActionType::kPress) {
    out.which_action = powerboard_Schedule_press_tag;
    out.action.press.button_id = in.buttonId;
    out.action.press.press_count = in.pressCount;
    out.action.press.hold_ms = in.holdMs;
    out.action.press.gap_ms = in.gapMs;
  } else if (in.action == scheduler::ActionType::kFeed) {
    out.which_action = powerboard_Schedule_feed_tag;
    out.action.feed.feeder_id = in.buttonId;
  }
}

// Fills resp.payload for one decoded request; leaves which_payload 0 for "send status".
void dispatch(const powerboard_Request& req, powerboard_Response& resp) {
  switch (req.which_payload) {
    case powerboard_Request_get_info_tag:
      resp.which_payload = powerboard_Response_info_tag;
      fillInfo(resp.payload.info);
      break;

    case powerboard_Request_get_status_tag:
      break;

    case powerboard_Request_set_relay_tag:
      if (relay::kChannelCount == 0) {
        resp.error = powerboard_ErrorCode_ERROR_UNSUPPORTED;
      } else if (!relay::setPower(req.payload.set_relay.channel, req.payload.set_relay.power_on)) {
        resp.error = powerboard_ErrorCode_ERROR_BAD_CHANNEL;
      }
      break;

    case powerboard_Request_press_button_tag: {
      const powerboard_PressButton& p = req.payload.press_button;
      resp.error = toError(button::press(p.button_id, p.press_count, p.hold_ms, p.gap_ms));
      break;
    }

    case powerboard_Request_stop_button_tag:
      resp.error = toError(button::stop(req.payload.stop_button.button_id));
      break;

    case powerboard_Request_set_time_tag:
      if (!clock_sync::set(req.payload.set_time.unix_s, req.payload.set_time.utc_offset_min)) {
        resp.error = powerboard_ErrorCode_ERROR_BAD_ARGS;
      }
      break;

    case powerboard_Request_set_schedule_tag: {
      const powerboard_SetSchedule& s = req.payload.set_schedule;
      scheduler::Entry entry;
      if (config::kMaxSchedules == 0) {
        resp.error = powerboard_ErrorCode_ERROR_UNSUPPORTED;
      } else if (!s.has_schedule || !toEntry(s.schedule, entry)) {
        resp.error = powerboard_ErrorCode_ERROR_BAD_SCHEDULE;
      } else {
        resp.error = toError(scheduler::set(s.schedule.id, entry));
      }
      break;
    }

    case powerboard_Request_delete_schedule_tag:
      resp.error = toError(scheduler::remove(req.payload.delete_schedule.id));
      break;

    case powerboard_Request_get_schedule_tag: {
      const uint32_t id = req.payload.get_schedule.id;
      scheduler::Entry entry;
      resp.error = toError(scheduler::get(id, entry));
      if (resp.error == powerboard_ErrorCode_ERROR_NONE) {
        resp.which_payload = powerboard_Response_schedule_tag;
        fromEntry(id, entry, resp.payload.schedule);
      }
      break;
    }

    case powerboard_Request_move_scroll_tag:
      resp.error = toError(scroll::moveBy(req.payload.move_scroll.delta_mm));
      break;

    case powerboard_Request_scroll_to_tag:
      resp.error = toError(scroll::moveTo(req.payload.scroll_to.position_mm));
      break;

    case powerboard_Request_stop_scroll_tag:
      lidlift::stop();  // StopScroll also aborts a lid lift cycle
      resp.error = toError(scroll::stop());
      break;

    case powerboard_Request_zero_scroll_tag:
      resp.error = lidlift::isRunning()
                       ? powerboard_ErrorCode_ERROR_BUSY
                       : toError(scroll::zero(req.payload.zero_scroll.position_mm));
      break;

    case powerboard_Request_lift_lid_tag:
      resp.error = toError(lidlift::start(req.payload.lift_lid.pull_mm,
                                          req.payload.lift_lid.release_mm));
      break;

    case powerboard_Request_set_lid_handle_tag:
      resp.error = toError(lidlift::setHandle(req.payload.set_lid_handle.out));
      break;

    case powerboard_Request_stop_lid_handle_tag:
      resp.error = toError(lidlift::stopHandle());
      break;

    case powerboard_Request_feed_tag:
      resp.error = toError(feeder::feed(req.payload.feed.feeder_id));
      break;

    case powerboard_Request_stop_feed_tag:
      resp.error = toError(feeder::stop());
      break;

    case powerboard_Request_reset_feeder_tag:
      resp.error = toError(feeder::reset(req.payload.reset_feeder.feeder_id));
      break;

    case powerboard_Request_set_wifi_tag:
      resp.error = toError(wifi_time::configure(req.payload.set_wifi.ssid, req.payload.set_wifi.password));
      break;

    default:
      resp.error = powerboard_ErrorCode_ERROR_UNKNOWN_REQUEST;
      break;
  }
}

size_t encode(powerboard_Response& resp, uint8_t* out, size_t outCap) {
  if (resp.which_payload == 0) {
    // Default payload: current status so the app stays in sync.
    resp.which_payload = powerboard_Response_status_tag;
    fillStatus(resp.payload.status);
  }
  pb_ostream_t os = pb_ostream_from_buffer(out, outCap);
  if (!pb_encode(&os, powerboard_Response_fields, &resp)) {
    log_e("encode failed: %s", PB_GET_ERROR(&os));
    return 0;
  }
  return os.bytes_written;
}

}  // namespace

size_t handle(const uint8_t* in, size_t inLen, uint8_t* out, size_t outCap) {
  powerboard_Request req = powerboard_Request_init_zero;
  powerboard_Response resp = powerboard_Response_init_zero;

  pb_istream_t is = pb_istream_from_buffer(in, inLen);
  if (!pb_decode(&is, powerboard_Request_fields, &req)) {
    log_w("decode failed: %s", PB_GET_ERROR(&is));
    resp.error = powerboard_ErrorCode_ERROR_DECODE;
  } else {
    resp.seq = req.seq;
    dispatch(req, resp);
  }
  return encode(resp, out, outCap);
}

size_t encodeStatus(uint8_t* out, size_t outCap) {
  powerboard_Response resp = powerboard_Response_init_zero;
  return encode(resp, out, outCap);
}

}  // namespace protocol
