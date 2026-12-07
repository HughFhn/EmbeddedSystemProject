# EmbeddedSystemProject
This is a repository for our Embedded Systems end of year project in which we were tasked to build a real time embedded system using ESP32 Firebeetles. It demonstrates the use of ISRs, priority, real-time control and more.

## First milestone: tag proximity on the machine console

Two ESP-IDF applications for the original FireBeetle ESP32:

- `tag_esp`: flash the same firmware to every tag. Each broadcasts a five-byte ESP-NOW beacon every 250-300 ms. Its factory Wi-Fi station MAC is its unique ID; no per-tag configuration is needed.
- `machine_esp`: receives all matching tag beacons on channel 1, tracks up to 16 tags independently and prints a snapshot every second over the USB serial console (115200 baud).
- `components/proximity_radio`: shared radio setup and beacon format. No router, pairing, credentials or receiver peer list is needed. The tag registers only the broadcast peer.

This is one-way detection: the machine observes tags; tags do not yet know whether a machine heard them. Broadcasts are unencrypted and the project marker filters unrelated traffic; it does not authenticate a tag. Nothing drives machinery in this milestone. Original `*_blink_test.c` files remain as bring-up references and are excluded from the build.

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
I (...) machine: active_tags=2/16 rx_dropped=0 table_full=0
```

### Interpreting proximity

Less negative RSSI means a stronger received signal. RSSI is a rough proximity indicator, not a measurement in metres: orientation, people, metal and interference affect it. Each tag has its own exponential moving average: `filtered += 0.15 * (raw - filtered)`. The first sample seeds the filter. NEAR starts at -50 dBm or stronger and changes to FAR at -55 dBm or weaker; between these thresholds the previous state stays in effect to reduce flickering. A newly seen tag below -50 dBm starts FAR.

The 5 dB gap (hysteresis) and smoothing reduce state changes caused by brief fluctuations. Thresholds apply to the filtered value, not each raw beacon. For example, a tag already NEAR stays NEAR at -52 dBm; a tag already FAR stays FAR at that same value. With roughly four beacons per second, the stronger smoothing can take a few seconds to reflect a sustained change, depending on its size. `RSSI_FILTER_ALPHA` controls the tradeoff: smaller values smooth more but respond more slowly. Persistent radio changes can still change state even when the tag is stationary; verify the thresholds in the actual setup.

Thresholds are initial bench values in `machine_esp/main/machine_main.c`. Record RSSI in your intended near/far positions and tune `NEAR_ENTER_DBM` and `NEAR_EXIT_DBM` there. A tag disappears from the active list after 3 seconds without a received beacon; the once-per-second console snapshot then reflects that. Missing means unknown/out of reception, not a measured safe distance. A returning tag starts with a fresh filter.

### Machine LEDs

Wire each external LED with its own series resistor: GPIO -> 330 ohm resistor -> LED anode (+), then LED cathode (-) -> GND. Both LEDs use active-high outputs; use raw GPIO numbers 13 and 14 on the machine board.

| Detected tag state | GPIO 13: all far | GPIO 14: any near |
|---|---|---|
| At least one active tag and every active tag is FAR | On | Off |
| Any active tag is NEAR (even if other tags are FAR) | Off | On |
| No active tags, including startup or after all tags expire | Off | Off |

LEDs use the same filtered RSSI and hysteresis as the console. The proximity task updates them after each observation or timeout check, without waiting for the one-second console report. Expired tags do not participate in the decision. Test with two tags: one near must keep GPIO 14 lit regardless of the other tag; moving both far must select GPIO 13. Power off all tags and check both LEDs go out after expiry. Only the machine firmware needs rebuilding and flashing for this change.

### Small FreeRTOS design

The design follows `LECTURE_CONTEXT.md` L5-L10 and L16: bounded buffers, one owner of state, checked startup allocation and logging outside the receive path. It also follows [Espressif's ESP-NOW callback guidance](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_now.html).

| Work | Priority | Trigger | Stack | Responsibility |
|---|---:|---|---:|---|
| Tag `beacon` | 2 | 250 ms plus 0-50 ms random jitter | 3072 bytes | Send a small replaceable sample; jitter reduces recurring tag collisions |
| Machine receive callback | SDK Wi-Fi task | Matching beacon received | SDK-owned | Validate payload, copy MAC/RSSI and receive timestamp, enqueue without waiting |
| Machine `proximity` | 3 | Observation or 100 ms receive timeout | 4096 bytes | Sole owner of 16-slot table, filtering, hysteresis, expiry, LED outputs and report snapshots |
| Machine `console` | 1 | Snapshot ready, about once per second | 4096 bytes | Print each active tag and diagnostics without holding up proximity processing |

The receive callback is task context, so it uses `xQueueSend`, not `FromISR`. Its 64-item observation queue discards the newest sample on overflow and counts it in `rx_dropped`. A one-item report mailbox overwrites old snapshots if the console is slow. `table_full` counts observations from additional tags when all 16 slots are occupied; existing tags remain tracked and expired slots can be reused. Both counters are cumulative since boot. There is no per-packet heap allocation, busy-waiting or console work in the callback. Startup failure is reported through `ESP_ERROR_CHECK`; NVS is not automatically erased.

The 100 ms expiry check and 1 s reporting period are intended software intervals, not measured deadline guarantees. Radio losses and CPU scheduling add latency. Stack sizes are starting allocations and need measurements under load. This first milestone deliberately leaves the full spec's three differently prioritised application tasks, application ISR, bidirectional command queues, actuator control, host commands and timing/resource evidence for later work.

### Bench checks

1. Boot the machine alone: it should report `active_tags=0/16` each second.
2. Power one tag: its MAC and RSSI should appear. Move it between near/far positions and observe raw versus filtered readings.
3. Power two or more tags: every distinct MAC should appear in the same snapshots. Move one tag while keeping the others stationary to check independent state.
4. Remove power from one tag: it should disappear after approximately 3-4 seconds while the others continue. Reboot it: the same MAC should return.
5. Close/reopen the machine monitor without resetting the board: latest snapshots should resume. Detection needs no host connection.
6. During normal operation check `rx_dropped=0` and `table_full=0`. With more than 16 tags, check that `table_full` rises and existing slots remain stable. To deliberately test queue overflow, temporarily slow the proximity task, then restore it and confirm drops are counted and fresh samples recover.

On hardware, record the board revision, firmware revision, number of tags, positions, observed response/expiry times and counters. Compilation does not establish radio coverage, RSSI calibration or timing performance.
