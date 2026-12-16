# EmbeddedSystemProject
This is a repository for our Embedded Systems end of year project in which we were tasked to build a real time embedded system using ESP32 Firebeetles. It demonstrates the use of ISRs, priority, real-time control and more.

ESP-IDF code for the original FireBeetle ESP32:

- `tag_esp`: the same firmware on every tag. Each broadcasts a five-byte ESP-NOW beacon every 250-300 ms; its Wi-Fi MAC is its ID, so no per-tag setup is needed.
- `machine_esp`: tracks up to 16 tags on channel 6, lights LEDs by proximity, sweeps a servo that stops for the E-stop, a NEAR tag or a remote STOP, prints a snapshot every second over USB serial (115200 baud), and optionally reports uptime over MQTT (see [MQTT and dashboard](#mqtt-and-dashboard)).
- `components/proximity_radio`: shared radio setup and beacon format. No router or pairing; tags send to the broadcast address.
- `sim/machine_wokwi`: `machine_esp` in the Wokwi simulator (see [Simulator](#simulator)).
- `docs/diagrams`: machine wiring diagram and its Wokwi project.
- `prototypes/wokwi-servo-estop`: the first servo/E-stop prototype, kept for reference and not built.

Detection is one-way: tags don't know whether a machine heard them. Beacons are unencrypted; a project marker filters unrelated traffic but does not authenticate tags. The servo stands in for machinery.

## Build and flash

From an ESP-IDF terminal (checked with ESP-IDF 6.1.1, target `esp32`), flash each tag, then the machine:

```powershell
cd tag_esp
idf.py -p COMx flash monitor   # repeat per tag; exit with Ctrl+]
cd ../machine_esp
idf.py -p COMy flash monitor
```

A tag's boot log prints its ID. Machine output looks like this (illustrative):

```text
I (...) machine: tag=aa:bb:cc:dd:ee:01 rssi=-48 dBm filtered=-49.2 dBm state=NEAR age=120 ms
I (...) machine: tag=aa:bb:cc:dd:ee:02 rssi=-78 dBm filtered=-76.4 dBm state=FAR age=85 ms
I (...) machine: active_tags=2/16 near_at=-50 dBm (pot) rx_dropped=0 table_full=0 estop=OK
```

## Simulator

[`sim/machine_wokwi`](sim/machine_wokwi/README.md) builds the real `machine_esp` sources with the ESP-NOW radio replaced by a fake tag (a button and an RSSI dial). It predates the threshold pot, warning LED and reset button and has not been updated for them: its dial shares GPIO 34 with the pot, and `test.scenario.yaml` still expects the old latching E-stop (`estop=LATCHED`). Treat it as out of date until fixed.

## Proximity and threshold pot

Each tag's RSSI is smoothed (`filtered += 0.15 * (raw - filtered)`, `RSSI_FILTER_ALPHA`). The firmware compares the filtered value to the same threshold in both directions.

- **NEAR** is active at or above the potentiometer threshold and clears below it.
- **Warning** is active at or above its threshold and clears below it. The warning threshold is 10 dB below the NEAR threshold.

A potentiometer on GPIO 34 sets the threshold from -30 dBm (low end) to -80 dBm (high end, largest stop zone). It is read every 100 ms; each tag's state follows at its next beacon. Wire the outer legs to 3.3 V and GND and add 100 kΩ from GPIO 34 to GND, so every single broken wire lands on a safe value:

| Reading | Cause | Threshold |
|---|---|---|
| Near 0 V | Pot fully down, wiper or 3.3 V wire off, or ADC read failed | Default -50 dBm; console shows `(default, pot fault)` |
| Near 3.3 V | Pot fully up, or its GND wire off | -80 dBm |

A tag expires 3 s after its last beacon; missing means unknown, not safe. A returning tag starts with a fresh filter.

## LEDs

Each LED is active-high via its own 330 Ω resistor to GND. Only one is lit at a time:

| Tag state (active tags only) | GPIO 13 all far | GPIO 15 warning | GPIO 14 any near |
|---|---|---|---|
| Any tag NEAR | Off | Off | On |
| None NEAR, any in the warning band | Off | On | Off |
| Tags present, all beyond the warning band | On | Off | Off |
| No tags, or E-stop pressed | Off | Off | Off |

The proximity task updates them after every beacon or 100 ms timeout.

## Servo and E-stop

The servo sweeps 0-180-0 degrees in 5-degree steps every 50 ms, and holds its angle when:

| Cause | Input | Cleared by |
|---|---|---|
| E-stop | Button on GPIO 4 to GND (pull-up, falling-edge interrupt); all LEDs off | Reset button on GPIO 25, ignored while the E-stop is held. EN reboots the board. |
| Presence | Any tag NEAR | 5 s after no tag is NEAR |
| Stale status | No update from `proximity` for 500 ms, or none since boot | The next update |
| Remote STOP | `STOP` on MQTT topic `sd/arm1/cmd` | `RESUME` on the same topic. It clears only the remote STOP, never an E-stop or NEAR |

No tags means the servo runs: untagged people are not detected.

Machine pinout. A wiring diagram and its Wokwi project are in [`docs/diagrams`](docs/diagrams/README.md).

| GPIO | FireBeetle label | Connection |
|---:|---|---|
| 4 | DO | E-stop button to GND |
| 13 | D7 | All-far LED via 330 Ω |
| 14 | BCLK | Any-near LED via 330 Ω |
| 15 | A4 | Warning LED (yellow) via 330 Ω |
| 18 | SCK | Servo signal (50 Hz, 0.5-2.5 ms) |
| 25 | D2 | E-stop reset button to GND (polled every 50 ms) |
| 34 | A2 | Threshold pot wiper, 100 kΩ to GND |
| 3.3 V, GND | 3V3, GND | Pot outer legs |
| 5 V/VCC, GND | | Servo power |

Known limits:

- **Brownout:** servo current can reset the board. The boot log then shows `reset reason=9 (brownout)`; use a separate servo supply with a common ground.
- **Flash writes delay the E-stop:** its interrupt is not `ESP_INTR_FLAG_IRAM`. Wi-Fi storage is RAM-only, so these are rare.
- **Power-on position:** the servo is driven to 0° when it starts, even with the E-stop held. It does not sweep until reset.
- **One late step:** an E-stop pressed on the other core between the servo's last check and its PWM write lets one final 5-degree step through.
- **First reading:** a new tag's state comes from its first beacon, so a strong first reading can briefly stop the servo (the safe direction).

## FreeRTOS design

Follows `LECTURE_CONTEXT.md` L5-L10 and L16 and [Espressif's ESP-NOW callback guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_now.html): bounded queues, one owner per piece of state, no work in the receive callback.

| Work | Priority | Core | Trigger | Stack | Responsibility |
|---|---:|---|---|---:|---|
| Tag `beacon` | 2 | any | 250 ms + 0-50 ms jitter | 3072 | Send the beacon; jitter avoids repeated collisions |
| Receive callback | SDK Wi-Fi task (23) | 0 | Beacon received | SDK | Validate, copy MAC/RSSI/time, enqueue without waiting |
| E-stop ISR | Interrupt | 0 | GPIO 4 falling edge | ISR | Set the atomic stop flag, wake `safety` |
| `safety` | 5 | 1 | ISR semaphore, or 50 ms | 3072 | Log the press, poll the reset button |
| `servo` | 4 | 1 | Every 50 ms | 3072 | Sole PWM writer; owns the stop cause, uptime timers and remote STOP |
| `proximity` | 3 | 1 | Beacon or 100 ms timeout | 4096 | Sole owner of the tag table, pot reading, filtering, expiry, LEDs, NEAR mailbox, reports |
| `mqtt` | 2 | 0 | Every 250 ms | 4096 | Buffer events, publish status/events (only if MQTT is enabled) |
| ESP-MQTT client | 2 | 0 | Network | 6144 | Broker connection; puts `/cmd` commands on the servo's queue without waiting |
| `console` | 1 | any | Report, about once per second | 4096 | Print tags and counters; stack margins every 10 s |

The control tasks are pinned to core 1 and all networking runs on core 0, so Wi-Fi and MQTT never share a core with them.

| Queue | From → to | Depth | When full |
|---|---|---:|---|
| observations | receive callback → proximity | 64 | Newest dropped (`rx_dropped`) |
| near status | proximity → servo | 1 | Overwritten (mailbox) |
| reports | proximity → console | 1 | Overwritten (mailbox) |
| commands | mqtt → servo | 4 | Command dropped and logged |
| status | servo → mqtt | 1 | Overwritten every 50 ms (mailbox) |
| events | servo → mqtt | 16 | Event dropped; the timers stay exact |

`machine_main.c` starts the E-stop first (so it is armed before the servo moves), then outputs, queues, tasks, the radio, and MQTT last. `table_full` counts beacons from a 17th tag. Counters are cumulative since boot. Intervals are intended, not measured. Still to do from the spec: timing and resource evidence.

## MQTT and dashboard

Off by default: with it off the machine runs ESP-NOW only, as before. To enable, run `idf.py menuconfig` in `machine_esp`, open **Machine MQTT**, switch it on and enter the hotspot name and password. These are stored only in the git-ignored `sdkconfig`. The broker defaults to `mqtt://alderaan.software-engineering.ie:1883` (anonymous). The first build downloads the `espressif/mqtt` component, so it needs internet.

Wi-Fi and ESP-NOW share one radio, so the hotspot must be on 2.4 GHz **channel 6**, the same as `PROXIMITY_CHANNEL`. On an iPhone, turn on Maximise Compatibility. The machine only scans channel 6, so a hotspot on another channel is never joined, and tags are never lost to a channel change.

| Topic | Direction | QoS / retain | Payload |
|---|---|---|---|
| `sd/arm1/status` | out | 0, retained, every 1 s | `{"state":"RUNNING","cause":"NONE","stops":2,"moving":1,"total_s":150,"move_s":110,"idle_s":40,"move_pct":73.3,"since_last_stop_s":30}` |
| `sd/arm1/event` | out | 1 | `{"t_s":14.921,"type":"STOP","cause":"ESTOP"}`, one per stop or resume |
| `sd/arm1/online` | out | 1, retained | `1` on connect; last will `0` |
| `sd/arm1/cmd` | in | 1 | `STOP` or `RESUME` |

- `total_s` is the time since boot and never pauses. `move_s` pauses on every stop. `idle_s = total_s - move_s`.
- Causes, most serious first: `ESTOP`, `REMOTE`, `STALE`, `NEAR`. A RESUME event names the stop that just ended.
- While the broker is unreachable, up to 64 events are buffered and sent on reconnect. Control is unaffected.
- The Grafana dashboard `sd-uptime` is at `http://alderaan.software-engineering.ie:3300`.

Watch and command from any computer:

```sh
mosquitto_sub -h alderaan.software-engineering.ie -t 'sd/#' -v
mosquitto_pub -h alderaan.software-engineering.ie -t sd/arm1/cmd -q 1 -m STOP     # or RESUME
```

## Bench checks

1. Machine alone: `active_tags=0/16 ... estop=OK` each second, servo sweeping, all LEDs off.
2. One tag, then several: each MAC appears; moving one changes only its state. Turning the pot moves `near_at=`.
3. Bring a tag closer: green (all far), then yellow (warning), then red (any near) with the servo holding. Move it away: the sweep resumes about 5 s later. Switch a NEAR tag off instead: it expires after about 3 s and the sweep resumes about 5 s after that.
4. E-stop mid-sweep: servo holds, all LEDs off, `estop=STOPPED`. Reset while holding the E-stop does nothing; release it and press reset: `Reset: running`, `estop=OK`.
5. Normal running keeps `rx_dropped=0` and `table_full=0`.
6. With MQTT on: the log shows `MQTT connected`, and `mosquitto_sub` shows a status every second with `total_s` counting up. The E-stop sends `STOP`/`ESTOP`, and reset sends `RESUME`/`ESTOP`. A remote `STOP` holds the servo. `RESUME` restarts it only if nothing else is holding it. Turn the hotspot off: the servo and LEDs behave as normal, `online` goes to `0`, and the buffered events arrive after reconnect.

Compilation does not establish radio range, RSSI calibration or timing; record board, tag count, positions and observed times on hardware.
