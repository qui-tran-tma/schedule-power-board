# schedule-power-board

Firmware for ESP32-C3 Super Mini home devices. Workspace overview + app contract: `../CLAUDE.md`.

## Envs (`platformio.ini`)
| Env | What |
|---|---|
| `c3_supermini` (default) | `PROFILE_POWER_BOARD`: 3 relays + schedules |
| `c3_button_tester` | `PROFILE_BUTTON_TESTER`: servo button, manual presses |
| `c3_rice_button` | `PROFILE_SCHEDULED_BUTTON`: servo button + press schedules |
| `c3_scroll_servo` | `PROFILE_SCROLL_SERVO`: SG996R 360° servo string spool, calibration flags in env |
| `c3_lid_lift_v2` | `PROFILE_SCROLL_SERVO` + `LID_LIFT_V2=1`: spool servo + MG996R handle servo GPIO3, lift cycle from app (`LiftLid`) or serial console. Wiring `docs/lidlift/wiring_v2.svg` |
| `c3_fish_feeder` | `PROFILE_FISH_FEEDER`: 2 SG996R 360° servos GPIO0 + GPIO1, 8-dish food carousels, feed schedules. `FEED_*` tunables in env |
| `c3_toggle_test` | Bench: flip CH1 every 5 s |
| `c3_all_test` | Bench: walk CH1..CH3, 2 s each |
| `c3_servo` | Standalone SG90 button pusher (`src/servo/`), serial commands |
| `c3_servo_sweep` | Servo runs full stroke loop |

## Commands
```bash
pio run                         # build default env
pio run -e <env> -t upload      # flash (upload_port pinned in platformio.ini)
pio device monitor              # serial 115200, native USB CDC
pio test -e <env>               # unit tests (test/ empty for now)
```

## Layout
- `include/config.h` — profile → relay/button/schedule counts, BLE name, `FW_VERSION`. Profile ids = `powerboard.Profile`.
- `include/pins.h` — per-profile pin map (`std::array`, size 0 when absent). Relays CH1..3 = GPIO4/3/1 (sockets left to right), servo GPIO0, LED GPIO8 active-LOW (strapping pin).
- `src/relay.*` — relay driver. Polarity via `RELAY_ACTIVE_HIGH` (1 = active-HIGH module, current board). Loads COM→NC: power on = coil off. States saved in NVS `relay`/`on` (bitmask, written on change from `relay::tick()` in `loop()`, never on the BLE task), restored on cold boot; deep-sleep wake uses RTC copy.
- `src/protocol.*` — transport-agnostic nanopb decode → act → encode. `kMaxFrame = 160`.
- `src/button.*` — servo button pushers, non-blocking `tick()` from `loop()`. Mutex: `press/stop` run on NimBLE task. Hold/gap exclude ~125 ms servo travel. Tune via `BUTTON_HOME_MM`, `BUTTON_DEPTH_MM`, `SPEED_MM_PER_S`.
- `src/scroll.*` — continuous servo spool (scroll profile only, else `kUnsupported`). Dead-reckoned mm, NVS `scroll`/`pos_mm` saved from `tick()` (not BLE task). Mutex vs BLE task. Tune `SCROLL_STOP_US`, `SCROLL_CW/CCW_US`, `SCROLL_CW/CCW_MM_PER_S`, `SCROLL_MIN/MAX_MM`. Idle = no PWM pulses. Servo 5 V via `SCROLL_POWER_PIN` on while BLE connected (`keepPowered()` from `loop()`) or moving, else off (GPIO1, `-1` = none, `SCROLL_POWER_SETTLE_MS` before travel counts). Battery mode like button profiles; `prepareSleep()` latches signal LOW + power off.
- `src/lidlift.*` — lid lift v2 (`LID_LIFT_V2=1`, scroll profile only). Cycle: handle in first (always, full run against its stop), pause, scroll pulls N mm, pause, handle (360° continuous servo, LEDC ch 1, `pins::kHandleServo`, timed run per 90° swing, position dead-reckoned: boot = in, stopped mid-run = unknown) out, pause, scroll releases M mm (`release_mm`, 0 = same as pull), pause, handle in, then position set to 0 (`scroll::zero`). Module mutex (lock order lidlift then scroll): driven from BLE (`LiftLid`, `SetLidHandle`, `StopLidHandle` = servo 2 off + abort, `StopScroll` aborts; `ZeroScroll` busy mid-cycle) and serial console (`lift <mm> [<release mm>]`, `stop`, `handle in|out|stop`, `handle <ms>` jog, `isin`/`isout` mark, `zero <mm>`, `?`). `Status.lid` = step + handle out/running/unknown. Each step prints `[lid s.ms] n/4 ... start/done` on Serial (not log_i, shows at any debug level), `DeviceInfo.lid_lift` = capability. `lidlift::Step` values = `powerboard.LidStep` (static_assert in protocol.cpp). Scroll held with stop pulse + power during a cycle (`scroll::setHold`). App scroll command mid-cycle aborts it; abort leaves the handle where it is. Tune `HANDLE_OUT/IN_US` (run direction, swap if wrong), `HANDLE_OUT/IN_MS` (90° run time), `LIFT_PAUSE_MS`. Handle run keeps the rail on via `scroll::holdRail`.
- `src/feeder.*` — fish feeders (fish feeder profile only, else `kUnsupported`). One continuous servo per carousel, LEDC channel = feeder index, `pins::kFeederServos`. Feed = back stroke (`FEED_BACK_US` for `FEED_BACK_MS`), brake `FEED_PAUSE_MS`, forward stroke (`FEED_FORWARD_US`/`_MS`), brake; strokes end stalled on a hard stop (printed ratchet advances the carousel one dish, CAD `../fish-feeding/docs/cad`). Queue = bitmask, servos run one at a time; `feed()` adds idle feeders to the queue while another runs, `kBusy` only if all asked are already queued. Mutex vs BLE task. `fed` counts in NVS `feeder`/`fed`, saved from `tick()`. Idle = no pulses. Serial console: `feed [n]`, `back <n>`/`fwd <n>` single stroke, `stop`, `reset [n]`, `?`. Schedule action `kFeed` keeps the feeder id in `Entry.buttonId` (NVS `Slot` layout unchanged).
- `src/clock_sync.*` — wall clock from app `SetTime` or `wifi_time`; UTC offset in NVS (`clock` ns).
- `src/wifi_time.*` — clock from NTP (`WIFI_TIME=1` envs only: fish feeder; else stubs, no Wi-Fi stack linked). Network in NVS `wifi`/`ssid`,`pass`. `begin()` loads it; `tick()` state machine: wait 2 s, join (20 s timeout), SNTP (15 s), `clock_sync::set(utc, saved offset)`, radio off. Once per boot + once after `SetWifi`. Fail = retry every 5 min. `configure()` runs on BLE task: only stashes strings under mutex, `tick()` writes flash. `State` = `powerboard.WifiSync`. Never log the password.
- `src/scheduler.*` — schedule slots in NVS (`sched` ns, key `v1`: raw struct blob, bump key if `Slot` layout changes). `tick()` from `loop()`, mutex vs BLE task.
- `src/power.*` — battery mode: deep sleep / timer wake / adv window. RTC_DATA_ATTR state (relay states, clock-set flag, last-fired minutes) + `gpio_hold_en` on outputs. `setup()` reruns every wake. Tune via `SLEEP_INTERVAL_S`, `ADV_WINDOW_MS`, `IDLE_DISCONNECT_S`, `SCHEDULE_LEAD_S` in `config.h`.
- `src/ble_service.*` — NimBLE GATT server, NUS-style UUIDs, peripheral only.
- `src/servo/` — standalone serial servo bench app, excluded from main build by `build_src_filter`. Duplicates servo math of `button.cpp`.
- `proto/` — `power_board.proto` + nanopb `.options`. `.pb.c/.pb.h` generated at build, gitignored.
- `docs/cad/`, `docs/3dlockbox/` — build123d CAD sources + STEP/STL/3MF for printed parts. After every `cad model export ... .3mf`, run `python weld_3mf.py <file.3mf>`: the raw export has unwelded vertices and Bambu Studio slices it near-empty.

## Flashing a battery device
Deep sleep drops USB. To flash: hold BOOT, tap RESET, release BOOT, then upload. Or flash during the 2 min cold-boot window.

## Rules
- Relays first in `setup()`: coils must reach safe de-energised state before anything else.
- Proto is the app contract. Add fields only, never renumber. Change app side in same sitting.
- Any new repeated/string field needs max size in `power_board.options`.
- No blocking work in BLE callbacks; keep `loop()` non-blocking.
- C++17, namespaces per module, `constexpr` over `#define` for constants.
