# Timing evidence (requirement 7)

The timing build (`machine_esp/sdkconfig.timing`) enables `components/rt_timing`: timing
pins (GPIO 25 servo release, 26 servo hold, 23 E-stop ISR), `esp_timer` statistics printed
as `RT ...` lines, run-time stats, and a priority-1 load on both cores in alternating 60 s
OFF/ON windows. The normal build is unchanged.

## Results

Assumes a 10 ms tick and priorities safety 5, servo 4, proximity 3, console and load 1.
Simulated: Wokwi, `sim/machine_wokwi/timing.scenario.yaml`; max unless stated.

| ID | Requirement | Bound | Why | Sim off / on load | Measured off / on load |
|---|---|---|---|---|---|
| T1 | Release period min-max | 40-60 ms | 50 ms `xTaskDelayUntil`, tick-aligned | 49.99-50.01 / 49.94-50.06 ms | |
| T1 | Period spread, firmware / pins | <= 10 ms | one tick | 25 / 27 us; 114 / 119 us | |
| T1 | Missed releases | 0 | | 0 / 0 | |
| T2 | NEAR published -> hold | <= 51 ms | read at next release + C_servo | 49.96 / 39.94 ms | |
| T3 | E-stop -> ISR | - | | - / 16 us | |
| T3 | E-stop -> hold decision | <= 51 ms | latched in ISR, seen at next release | - / 30.6 ms | |
| T3 | E-stop -> last servo movement | <= 71 ms | + one 20 ms PWM period | - / none after press | |
| T4 | NEAR cleared -> servo moves | 4950-5051 ms | 5 s from last release that saw NEAR | 4960-4980 / 4960-5000 ms | |
| T5 | Last beacon -> expired | 3000-3111 ms | checked at least every 100 ms + tick | 3000 / 3000 ms | |

Firmware and pin figures agree within 0.1 ms.

Observed response times R, the quantity `R = C + B + Σ ceil(R/T_j) C_j` bounds
(`LECTURE_CONTEXT.md:103`). Servo: release to end of its work; proximity: wake to status
published. Simulated max, off / on load: servo 49 / 49 us of a 50 ms deadline; proximity 61 / 74 us.
CPU: servo and proximity <1%, console 1%.

Simulation limits: no radio, not cycle-accurate, one E-stop per run.

## Commands

Simulated, from `sim/machine_wokwi` with `WOKWI_CLI_TOKEN` set:

```
idf.py -B build_timing -D SDKCONFIG=build_timing/sdkconfig \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;../../machine_esp/sdkconfig.timing" build
wokwi-cli . --elf build_timing/machine_wokwi.elf --scenario timing.scenario.yaml \
  --timeout 180000 --serial-log-file build_timing/timing.log --vcd-file build_timing/timing.vcd
python3 tools/timing_report.py build_timing/timing.vcd build_timing/timing.log --source simulated
```

Measured, from `machine_esp`. The separate `SDKCONFIG` keeps the timing options out of
the normal build's `sdkconfig`:

```
idf.py -B build_timing -D SDKCONFIG=build_timing/sdkconfig \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.timing" build
idf.py -B build_timing -p PORT flash monitor
```

Save the log with `idf.py -B build_timing -p PORT monitor | tee timing.log`, capture GPIO 18, 13, 14, 4, 25, 26, 23 as D0-D6,
export VCD from PulseView, then run `python3 ../sim/machine_wokwi/tools/timing_report.py
CAPTURE.vcd timing.log --source measured`. Without a logic analyser the `RT` lines still give the firmware
figures, but the report tool needs a capture file.
