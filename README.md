# EmbeddedSystemProject
This is a repository for our Embedded Systems end of year project in which we were tasked to build a real time embedded system using ESP32 Firebeetles. It demonstrates the use of ISRs, priority, real-time control and more.

## First milestone: tag proximity, LEDs, servo and E-stop

Two ESP-IDF applications for the original FireBeetle ESP32:

- `tag_esp`: flash the same firmware to every tag. Each broadcasts a five-byte ESP-NOW beacon every 250-300 ms. Its factory Wi-Fi station MAC is its unique ID; no per-tag configuration is needed.
- `machine_esp`: receives all matching tag beacons on channel 1, tracks up to 16 tags independently and prints a snapshot every second over the USB serial console (115200 baud). It also drives a servo that stops for the E-stop (until reset) or any NEAR tag (see [Servo and E-stop](#servo-and-e-stop)).
- `components/proximity_radio`: shared radio setup and beacon format. No router, pairing, credentials or receiver peer list is needed. The tag registers only the broadcast peer.
- `sim/machine_wokwi`: runs the `machine_esp` firmware in the Wokwi simulator, without hardware (see [Try it without hardware](#try-it-without-hardware)).

This is one-way detection: the machine observes tags; tags do not yet know whether a machine heard them. Broadcasts are unencrypted and the project marker filters unrelated traffic; it does not authenticate a tag. The machine's servo stands in for machinery. Original `*_blink_test.c` files remain as bring-up references and are excluded from the build.

### Build and try it

Use an ESP-IDF terminal (checked against the locally installed ESP-IDF 6.1.1), with the original `esp32` target. From the repository root, build and flash the tag, replacing `COMx` with its serial port:

```powershell
cd tag_esp
idf.py build
idf.py -p COMx flash monitor
```

Exit the monitor with Ctrl+] and repeat for each tag. Then build and flash the machine, replacing `COMy` with its port:

```powershell
cd ../machine_esp
idf.py build
idf.py -p COMy flash monitor
```

Power the tags independently or leave them connected to USB. Open only one monitor per serial port. A tag's boot log prints its ID. Machine output will look like this (illustrative, not a hardware measurement):

```text
I (...) machine: tag=aa:bb:cc:dd:ee:01 rssi=-48 dBm filtered=-49.2 dBm state=NEAR age=120 ms
I (...) machine: tag=aa:bb:cc:dd:ee:02 rssi=-78 dBm filtered=-76.4 dBm state=FAR age=85 ms
I (...) machine: active_tags=2/16 rx_dropped=0 table_full=0 estop=OK
```

### Try it without hardware

[`sim/machine_wokwi`](sim/machine_wokwi/README.md) runs the real `machine_esp` firmware, unchanged, on a simulated ESP32 in [Wokwi](https://wokwi.com) (VS Code extension or `wokwi-cli`). Only the ESP-NOW radio is replaced: a fake tag is switched on and off with a button, and a dial sets its RSSI. The LEDs, servo, E-stop and console behave as on the board. A scripted test (`test.scenario.yaml`) checks FAR, NEAR, hysteresis, tag expiry and the E-stop. The simulator does not test real radio behaviour, so tune the RSSI thresholds on hardware. See [its README](sim/machine_wokwi/README.md) for setup and controls.

### Interpreting proximity

Less negative RSSI means a stronger received signal. RSSI is a rough proximity indicator, not a measurement in metres: orientation, people, metal and interference affect it. Each tag has its own exponential moving average: `filtered += 0.15 * (raw - filtered)`. The first sample seeds the filter. NEAR starts at the threshold set by the pot (default -50 dBm) or stronger and changes to FAR 5 dB below it (default -55 dBm) or weaker; between these thresholds the previous state stays in effect to reduce flickering. A newly seen tag below the threshold starts FAR.

The 5 dB gap (hysteresis) and smoothing reduce state changes caused by brief fluctuations. Thresholds apply to the filtered value, not each raw beacon. For example, a tag already NEAR stays NEAR at -52 dBm; a tag already FAR stays FAR at that same value. With roughly four beacons per second, the stronger smoothing can take a few seconds to reflect a sustained change, depending on its size. `RSSI_FILTER_ALPHA` controls the tradeoff: smaller values smooth more but respond more slowly. Persistent radio changes can still change state even when the tag is stationary; verify the thresholds in the actual setup.

### Threshold pot

A potentiometer sets the NEAR threshold from -30 dBm (low end, tag almost touching) to -80 dBm (high end, largest stop zone); FAR is always 5 dB below it. A turn applies within 100 ms. The console's once-per-second summary shows the value in use, e.g. `near_at=-62 dBm (pot)`. Compare it with a tag's `filtered=` value to calibrate.

Wiring: pot outer legs to 3.3 V and GND, wiper to GPIO 34 (ADC1; ADC2 can't be used while the radio is on). Add a 100 kΩ resistor from GPIO 34 to GND: the pin has no internal pull, and this makes a broken wiper wire read 0 V.

Fail-safe: every single broken wire lands on a safe threshold.

| Reading | Cause | Threshold |
|---|---|---|
| Near 0 V | Pot turned fully down, wiper or 3.3 V wire off, or ADC read failed | Default -50/-55 dBm; console shows `(default, pot fault)` |
| Near 3.3 V | Pot turned fully up, or its GND wire off | Clamped to -80 dBm (largest stop zone) |

The default and range are `NEAR_ENTER_DEFAULT_DBM`, `NEAR_ENTER_LOW_DBM` and `NEAR_ENTER_HIGH_DBM` in `machine_esp/main/proximity.c`.

A tag disappears from the active list after 3 seconds without a received beacon; the once-per-second console snapshot then reflects that. Missing means unknown/out of reception, not a measured safe distance. A returning tag starts with a fresh filter.

### Machine LEDs

Wire each external LED with its own series resistor: GPIO -> 330 ohm resistor -> LED anode (+), then LED cathode (-) -> GND. Both LEDs use active-high outputs; use raw GPIO numbers 13 and 14 on the machine board.

| Detected tag state | GPIO 13: all far | GPIO 14: any near |
|---|---|---|
| At least one active tag and every active tag is FAR | On | Off |
| Any active tag is NEAR (even if other tags are FAR) | Off | On |
| No active tags, including startup or after all tags expire | Off | Off |

LEDs use the same filtered RSSI and hysteresis as the console. The proximity task updates them after each observation or timeout check, without waiting for the one-second console report. Expired tags do not participate in the decision. Test with two tags: one near must keep GPIO 14 lit regardless of the other tag; moving both far must select GPIO 13. Power off all tags and check both LEDs go out after expiry. Only the machine firmware needs rebuilding and flashing for LED changes.

### Servo and E-stop

The servo sweeps 0 → 180 → 0 degrees in 5-degree steps every 50 ms. It holds its current angle (the PWM keeps its last pulse) when:

| Cause | Input | Cleared by |
|---|---|---|
| E-stop | Button on GPIO 4 to GND (internal pull-up, falling-edge interrupt). Both LEDs also go off. | Press reset (GPIO 25); ignored while the E-stop is still held down. The board's EN button reboots everything. |
| Presence | Any active tag NEAR | 5 s after no tag is NEAR; the sweep resumes where it stopped |
| Stale status | No NEAR update from `proximity` in 500 ms, or none yet since boot | The next update |

- No active tags means the servo runs; untagged people are not detected.

Machine board pinout (all of it):

| GPIO | FireBeetle label | Connection |
|---:|---|---|
| 4 | DO | E-stop button, other leg to GND (internal pull-up, falling-edge interrupt) |
| 13 | D7 | All-far LED via 330 Ω (see [Machine LEDs](#machine-leds)) |
| 14 | BCLK | Any-near LED via 330 Ω |
| 18 | SCK | Servo signal (50 Hz, 0.5-2.5 ms pulse) |
| 25 | D2 | E-stop reset button, other leg to GND (internal pull-up, polled every 50 ms) |
| 34 | A2 | Threshold pot wiper, 100 kΩ to GND (see [Threshold pot](#threshold-pot)) |
| 3.3 V, GND | 3V3, GND | Pot outer legs |
| 5 V/VCC, GND | | Servo power and ground |
| EN | RST | Board reset button: reboots everything |

Known limits:

- **Brownout:** servo current can reset the board. The boot log then shows `reset reason=9 (brownout)`; use a separate servo supply with a common ground.
- **Flash writes delay the E-stop:** its interrupt is not `ESP_INTR_FLAG_IRAM`. Wi-Fi storage is RAM-only, so these are rare.
- **E-stop held at boot:** only a press (falling edge) stops the servo, so a button already held at power-on is missed until it is released and pressed again.
- **One late step:** an E-stop pressed on the other core between the servo's last check and its PWM write lets one final 5-degree step through.
- **First reading:** a new tag's state comes from its first beacon, so a strong first reading can briefly stop the servo (the safe direction).

### Small FreeRTOS design

The design follows `LECTURE_CONTEXT.md` L5-L10 and L16: bounded buffers, one owner of state, checked startup allocation and logging outside the receive path. It also follows [Espressif's ESP-NOW callback guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_now.html).

| Work | Priority | Trigger | Stack | Responsibility |
|---|---:|---|---:|---|
| Tag `beacon` | 2 | 250 ms plus 0-50 ms random jitter | 3072 bytes | Send a small replaceable sample; jitter reduces recurring tag collisions |
| Machine receive callback | SDK Wi-Fi task | Matching beacon received | SDK-owned | Validate payload, copy MAC/RSSI and receive timestamp, enqueue without waiting |
| Machine E-stop ISR | Interrupt | GPIO 4 falling edge | ISR | Set the atomic stop flag, give a semaphore to `safety` |
| Machine `safety` | 5 | Semaphore from the ISR | 3072 bytes | Log the press once |
| Machine `servo` | 4 | Every 50 ms | 3072 bytes | Sole writer of the servo PWM; checks the E-stop flag and NEAR mailbox each step |
| Machine `proximity` | 3 | Observation or 100 ms receive timeout | 4096 bytes | Sole owner of 16-slot table, filtering, hysteresis, expiry, LED outputs, NEAR mailbox and report snapshots |
| Machine `console` | 1 | Snapshot ready, about once per second | 4096 bytes | Print each active tag, diagnostics and E-stop state; stack margins about every 10 s |

Priorities follow urgency: E-stop, the 50 ms actuator, proximity, then logging; all below the SDK Wi-Fi task. Tasks are unpinned, so a lower-priority task can still run on the other core.

`machine_main.c` only does startup: E-stop first (so its interrupt is armed before the servo starts), then the reset-reason log, outputs, queues, tasks and the radio last.

The receive callback is task context, so it uses `xQueueSend`, not `FromISR`. Its 64-item observation queue discards the newest sample on overflow and counts it in `rx_dropped`. A one-item report mailbox overwrites old snapshots if the console is slow. `table_full` counts observations from additional tags when all 16 slots are occupied; existing tags remain tracked and expired slots can be reused. Both counters are cumulative since boot. There is no per-packet heap allocation, busy-waiting or console work in the callback. Startup failure is reported through `ESP_ERROR_CHECK`; NVS is not automatically erased.

The 100 ms expiry check and 1 s reporting period are intended software intervals, not measured deadline guarantees. Radio losses and CPU scheduling add latency. Stack sizes are starting allocations: the console logs `stack task=<name> min_free=<n> bytes` (lowest since the task started) alongside a console report about every 10 s, but margins are not yet recorded. Still to do from the spec: bidirectional command queues, host commands (including an E-stop reset) and timing/resource evidence.

### Bench checks

1. Boot the machine alone: it should report `active_tags=0/16 ... estop=OK` each second, the servo should sweep and both LEDs stay off.
2. Power one tag: its MAC and RSSI should appear. Move it between near/far positions and observe raw versus filtered readings.
3. Power two or more tags: every distinct MAC should appear in the same snapshots. Move one tag while keeping the others stationary to check independent state.
4. Remove power from one tag: it should disappear after approximately 3-4 seconds while the others continue. Reboot it: the same MAC should return.
5. Close/reopen the machine monitor without resetting the board: latest snapshots should resume. Detection needs no host connection.
6. During normal operation check `rx_dropped=0` and `table_full=0`. With more than 16 tags, check that `table_full` rises and existing slots remain stable. To deliberately test queue overflow, temporarily slow the proximity task, then restore it and confirm drops are counted and fresh samples recover.
7. Bring a tag NEAR (with a second tag FAR): the servo holds. Move it FAR: the sweep resumes about 5 s later from the same angle. Switch off a NEAR tag instead: it resumes about 8 s after the last beacon (3 s expiry + 5 s).
8. Press the E-stop mid-sweep: the servo holds, both LEDs go off and `estop=STOPPED` appears. Press reset while still holding the E-stop: nothing changes. Release the E-stop and press reset: `Reset: running`, `estop=OK`, the LEDs come back and the sweep resumes.

On hardware, record the board revision, firmware revision, number of tags, positions, observed response/expiry times and counters. Compilation does not establish radio coverage, RSSI calibration or timing performance.
