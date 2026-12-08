# Wokwi simulation of `machine_esp`

Runs the real machine firmware in the [Wokwi](https://wokwi.com) ESP32 simulator, with a fake tag in place of the ESP-NOW radio. You control the fake tag with a button (on/off) and a dial (signal strength) and watch the LEDs, servo and serial log react, with no hardware.

## How it works

This folder is a separate ESP-IDF project. It compiles every `.c` file in `machine_esp/main/` (except the `*_blink_test.c` files), including `app_main`, unchanged. Nothing in `machine_esp/` is modified.

Only two functions are swapped at link time (`-Wl,--wrap`, see `main/CMakeLists.txt`), in `main/sim_beacons.c`:

| Real function | In the simulator |
|---|---|
| `proximity_radio_init()` | Does nothing. Wi-Fi and ESP-NOW are never started. |
| `esp_now_register_recv_cb(cb)` | Keeps the firmware's real `receive_beacon` callback and starts a `sim_beacons` task. While the fake tag is on, that task calls the callback every 250-300 ms with the real 5-byte beacon and an RSSI read from the dial. |

So the beacon check, queue, RSSI filter, NEAR/FAR hysteresis, 3 s expiry, LEDs, servo hold, E-stop and console output are all the real firmware code.

## Prerequisites

- ESP-IDF (the project is checked against 6.1.1), target `esp32`.
- VS Code with the **Wokwi Simulator** extension. The first time, press `F1` and run **Wokwi: Request a New License**; it opens wokwi.com to sign in and sends the licence back to VS Code. Wokwi for VS Code is free for open-source projects.

## Build

From an ESP-IDF terminal:

```
cd sim/machine_wokwi
idf.py build
```

Rebuild after every change in `machine_esp/main/`. After **adding** a new `.c` file there, run `idf.py reconfigure` first so it is picked up (the source list is a glob).

## Run in VS Code

1. Open the `sim/machine_wokwi` folder itself in VS Code (File > Open Folder, or `code sim/machine_wokwi`). The extension looks for `wokwi.toml` in the workspace root.
2. Press `F1` and run **Wokwi: Start Simulator**. The circuit opens in a tab and the serial log in the terminal panel.
3. To restart (for example, to clear a latched E-stop), stop and start the simulator again. After a rebuild, restart it to load the new firmware.

The first log lines should include:

```
W (...) sim: SIMULATION BUILD: radio not started, fake tag on GPIO 27/34
```

## Controls

| Part | GPIO | What it does |
|---|---|---|
| TAG ON/OFF button (blue) | 27 | Each press switches the fake tag on (beaconing) or off (silent), like powering a real tag up or down. It starts **off**. The log prints `fake tag present` / `fake tag absent`. |
| RSSI dial (potentiometer) | 34 | The fake tag's signal strength, standing in for distance. Linear from -90 dBm (fully left, far) to -30 dBm (fully right, close). Only matters while the tag is on. |
| E-STOP button (red) | 4 | Stops the servo. Latched until the simulation is restarted. |
| Green LED | 13 | On when there is at least one tag and every tag is FAR. |
| Red LED | 14 | On when any tag is NEAR. |
| Servo | 18 | Sweeps 0-180 degrees; holds while a tag is NEAR, for 5 s after the last NEAR, or while the E-stop is latched. |
| Logic analyzer | 18, 13, 14, 4, 25, 26, 23 | Channels D0-D6: servo signal, green LED, red LED, E-stop button, and the timing build's SERVO_TICK, SERVO_HOLD and ESTOP_ISR pins. Used by the headless tests. |

With no tag on, both LEDs are off and the servo sweeps. That is the firmware's normal behaviour: only a NEAR tag, stale proximity data or the E-stop holds the servo.

### Dial positions

NEAR/FAR is decided on a **smoothed** RSSI, not the raw value: `filtered += 0.15 * (raw - filtered)` per beacon. The log shows both (`rssi=` is raw, `filtered=` is smoothed), so after turning the dial `rssi=` changes at once and `filtered=` catches up over a second or two.

| Dial position | RSSI | Effect |
|---|---|---|
| Fully left | -90 dBm | FAR |
| Middle | -60 dBm | FAR |
| Below about 58% | weaker than -55 dBm | a NEAR tag becomes FAR |
| About 58% to 67% | -55 to -50 dBm | no change: the tag keeps its current state (hysteresis) |
| Above about 67% | -50 dBm or stronger | the tag becomes NEAR |
| Fully right | -30 dBm | NEAR |

## Walkthrough

1. **Start.** Log shows `active_tags=0/16`. Both LEDs off, servo sweeping.
2. **Press TAG ON/OFF** with the dial fully left. `fake tag present`, then `state=FAR`. Green LED on, servo keeps sweeping.
3. **Turn the dial fully right.** After about 2 s, `state=NEAR`. Red LED on, servo stops.
4. **Turn the dial fully left.** After about 1 s, `state=FAR`. Green LED on; the servo starts again about 5 s after the tag went FAR (grace period).
5. **Hysteresis.** Set the dial to about 62% (about -53 dBm, check `rssi=` in the log). Coming from FAR it stays FAR; coming from NEAR it stays NEAR.
6. **Tag goes silent while NEAR.** Turn the dial fully right, wait for `state=NEAR`, then press TAG ON/OFF. About 3 s later the tag disappears from the log (`active_tags=0/16`) and both LEDs go out. It counted as NEAR until then, so the servo starts again about 5 s after that, about 8 s after the press.
7. **Press E-STOP.** `E-STOP pressed: servo holding (latched until reboot)`, then `estop=LATCHED` in every report. The servo stays stopped whatever the tag does, until you restart the simulation.

## Reading the log

Once a second the firmware prints one line per active tag and a summary:

```
I (...) machine: tag=02:51:4d:00:00:01 rssi=-30 dBm filtered=-41.2 dBm state=NEAR age=120 ms
I (...) machine: active_tags=1/16 rx_dropped=0 table_full=0 estop=OK
```

`02:51:4d:00:00:01` is the fake tag. `age` is the time since its last beacon; at 3 s it expires. Every 10 s the firmware also prints each task's minimum free stack.

## Headless test (wokwi-cli)

`test.scenario.yaml` runs the walkthrough automatically: it presses the buttons, moves the dial, and checks the serial log and the LED pins at each step (boot with no tag, FAR, hysteresis from both sides, NEAR, back to FAR, expiry while NEAR, E-stop). It does not check the servo; the run writes all seven analyzer channels, including the servo signal, to `build/run.vcd`, which you can open in a VCD viewer such as PulseView or GTKWave.

It needs [`wokwi-cli`](https://github.com/wokwi/wokwi-cli) and a CI token from wokwi.com (Dashboard > CI). Put the token in the repo-root `.env` (git-ignored; see `.env.example`):

```
WOKWI_CLI_TOKEN=wok_...
```

Then:

```
cd sim/machine_wokwi
idf.py build
set -a; . ../../.env; set +a
wokwi-cli . --scenario test.scenario.yaml --timeout 120000 \
  --serial-log-file build/serial.log --vcd-file build/run.vcd
```

Exit code 0 and `Scenario completed successfully` mean every step passed. The simulation runs on Wokwi's servers (the firmware is uploaded), and one run uses under a minute of the monthly CI quota (50 minutes on the free plan at the time of writing).

## Simulated timing (requirement 7)

`timing.scenario.yaml` runs against the timing build (`build_timing/`) and `tools/timing_report.py` turns the capture and log into results. Commands and results: [`docs/timing.md`](../../docs/timing.md).

## Limits

The simulator tests the firmware's logic and timing, not the radio. It does not cover RSSI in a real room, dropped or delayed packets, more than one tag, or Wi-Fi task timing. Tune `NEAR_ENTER_DBM` and `NEAR_EXIT_DBM` in `machine_esp/main/proximity.c` on hardware.
