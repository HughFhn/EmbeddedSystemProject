# ESP32 embedded systems project context

A practical reference for agents and developers building firmware with ESP-IDF and FreeRTOS. It synthesises CS4447 lectures L0–L16 and the FireBeetle wiring supplement. The course hardware examples use the original dual-core FireBeetle ESP32 (DFR0478, ESP-WROOM-32). Apply the principles to other boards after checking their target, pinout, limits and SDK configuration.

## Start here when working in a project

1. Inspect the repository, board revision, ESP-IDF version, target, component dependencies, sdkconfig defaults and existing pin assignments. Preserve the project's established entry points and use its installed SDK headers for exact APIs and units.
2. Write down what the firmware must sense, decide and drive. For each timed activity define its trigger, period or minimum arrival interval, deadline, maximum acceptable jitter, and what happens if data is stale or a deadline is missed. Define the output state at power-on, on reset, and on peripheral or communication failure.
3. Give time-sensitive work a bounded path from input to output. Keep transport, formatted logging, storage, retries and user-interface work outside that path. The device should behave predictably with the host absent.
4. Decide who owns every peripheral and state variable, how tasks communicate, and what happens when each buffer fills. Add measurement hooks before optimising. Use real board observations for timing, memory, electrical and power claims.
5. Keep a small project-specific record of the pin map, task table, queue capacities, timing and RAM budgets, protocol, and measured results. Record why a design choice was made so another developer can change it safely.

### A reusable task layout

| Role | Trigger | Relative priority | Ownership and work |
|---|---|---|---|
| Acquisition or deferred ISR handler | Fixed period, data-ready interrupt, or edge notification | Set from acquisition deadline and burst rate | Own the sensor or capture input and timestamp or validate samples. Publish bounded events. |
| Control | Fixed-rate release or input and timeout events | Set from input-to-output deadline | Own control state and actuator outputs. Process local events and validated commands. Publish status snapshots. |
| Communications and diagnostics | UART or network event, queue arrival, or periodic report | Typically below time-sensitive tasks | Decode commands, forward them to the owning task, send results and telemetry, and manage retries. |
| Supervisor, if needed | Health window or health events | Based on how quickly failures must be detected | Check progress and record faults. Feed the watchdog only when the required work has progressed. |

Select the number of tasks from the project's timing and ownership needs. Acquisition and control can share one task if the combined work is bounded and there is no benefit to splitting them. A slow sensor conversion may justify its own task. Put an explicit receive path in each direction when a host command requires an application-level result.

## L0–L2 · Platform, constraints and tools

- Embedded firmware commonly senses, computes and drives physical outputs within CPU, RAM, flash, power and cost limits. Budget fixed-size data structures and leave headroom for diagnostic and error paths. A fast average does not establish a timing guarantee. A hard deadline is part of correctness, a firm deadline makes late results worthless, and soft deadlines affect quality.
- The course uses a cross-compiled ESP-IDF/FreeRTOS application, typically C. Tasks behave like threads with shared address space and separate stacks. The original course board has two Xtensa LX6 cores, 520 KB nominal on-chip SRAM, 4 MB flash on the course module, RTC memory and a USB-to-serial path. Usable application RAM is lower and configuration-dependent.
- Bring up one known input and output first. A visible LED and UART boot log give independent signs of progress. On Windows, a short local project path outside cloud-synced Desktop/Documents can avoid large build-directory sync churn. Use the ESP-IDF environment and CMake project structure. With the target already checked, typical commands are:
  
  ```text
  idf.py build
  idf.py -p COMx flash monitor
  idf.py size
  idf.py size-components
  idf.py size-files
  ```
  
  Run `idf.py menuconfig` for local settings. Track shareable `sdkconfig.defaults` and keep generated or credential-bearing local config out of Git as appropriate. Record the IDF version and build options used for measurements. Select the target explicitly only where the repository requires it.
- Use UART logs, counters, breakpoints with GDB/JTAG (OpenOCD where available), a logic analyser for digital timing and protocol decode, an oscilloscope for signal quality, a multimeter for voltage/current/continuity, and a signal generator for repeatable inputs. Use host stubs or simulation for pure logic and controlled test inputs. Verify physical timing, wiring, boot and recovery on the target.
- Keep high-rate observability cheap. Maintain counters for inputs, accepted events, timeouts, parse errors and dropped messages, then report periodically from a lower-priority context. Show clear boot/ready/fault states, and ensure outputs start in their defined inactive condition.

Lecture references — L0 pp. 3–5, L1 pp. 6–10 and 16–19, L2 pp. 4–11.

## L3–L4 · MCU registers, boot and memory

- Use the SDK driver as the normal interface. The path is typically driver → HAL → chip-specific low-level registers. A memory-mapped peripheral read/write can have effects such as popping a FIFO, clearing status or starting a transfer. Use vendor register names and inspect the register access type, width, reset value and reserved fields before bypassing a driver.
- Use `volatile` for MMIO accesses. Use atomics, queues, mutexes or critical sections for shared software state. A volatile increment still consists of a read, add and write. Use unsigned masks such as `1u << 31` with an appropriate width. For a register field `[6:4]`, extract it with `(reg & MODE_MASK) >> MODE_SHIFT` and mask an incoming replacement before combining it with the preserved bits.
- Read/modify/write on shared registers can lose updates. Prefer hardware write-one-set/clear aliases where provided, a single owner or a properly protected update. Write only the intended mask to a write-one-to-clear field. Preserve reserved bits according to the reference manual. Prefer explicit masks over compiler-dependent C bit-fields in custom register and wire formats.
- Diagnose a silent peripheral from its clock, reset, pin mux and enable state. The original ESP32 derives CPU and peripheral clocks from the crystal, PLL and dividers. Baud rates and timer frequencies can differ from requested values because of divider granularity. Consult the chip datasheet for voltage and pin limits, the technical reference manual for registers and peripherals, errata for quirks, and the module and board schematics for actual wiring.
- Boot proceeds from ROM and reset strapping to the second-stage bootloader, partition selection, application startup and the scheduler. `app_main()` is an ESP-IDF task entry point that can return after startup. Ordinary user task functions should loop or delete themselves via `vTaskDelete(NULL)`. Read the boot log for reset reason, flash mode, partitions and the point where initialization failed. Keep the matching ELF and map file for each build used in evidence or crash diagnosis. The BIN is the flash image. The ELF holds symbols and debug information.
- The standard ESP32 layout illustrated in class uses bootloader offset 0x1000 and partition table offset 0x8000. Example partitions include NVS, PHY data and the factory app. Inspect the repository's CSV and configured offsets. OTA slots, core dump storage and any file system compete for flash space.

| Region | Purpose and budget impact |
|---|---|
| `.text` and `.rodata` | Executable code and read-only tables/literals, commonly flash-mapped. Use `static const` for lookup tables where flash access is suitable. |
| `.data` | Initialised writable globals/statics. Initial values occupy flash and the live data occupies RAM. |
| `.bss` | Zero-initialised globals/statics. RAM is zeroed on startup. |
| Task stacks and heap | Runtime use. The static size report alone cannot measure dynamic stacks, queues, driver allocations or fragmentation. |
| IRAM/DRAM | Place code and data here for handlers that must run with flash cache disabled. Use `IRAM_ATTR` / `DRAM_ATTR` where justified and verify the full call path and data placement. |
| RTC memory | `RTC_DATA_ATTR` can retain data over deep sleep. `RTC_NOINIT_ATTR` can preserve selected diagnostics over appropriate resets. Check the reset and retention behaviour and validate retained data. |

- Keep a RAM budget for system services, task stacks, queues, DMA buffers, protocol buffers and headroom. Queue payload storage alone is depth × item size. Watch free heap, minimum-ever free heap and largest free block, using equivalent capabilities for comparisons. A healthy total can hide fragmentation.
- ESP-IDF task stack sizes are in bytes, unlike the usual upstream FreeRTOS word convention. Verify the installed port's high-water-mark API units, then measure each stack's minimum remaining margin under peak load, error paths and logging. Use canaries or the stack watchpoint in debug builds where available. Lectures suggest starting with 25–50% stack margin over observed use. Large local arrays, recursion and formatted I/O can dominate stack use.
- Prefer starting with all needed task and buffer resources allocated and checked. Use static tasks/queues, fixed pools or reserved capacity when helpful. Keep variable-size allocation off the critical path. Use the allocation capabilities required by the peripheral for DMA and internal memory.

Lecture references — L3 pp. 3–18, L4 pp. 3–19.

## L5–L8 · Scheduling, interrupts, synchronisation and timing

### Scheduling and release patterns

- ESP-IDF FreeRTOS uses task priorities with larger numbers indicating higher priority. Keep high-priority tasks short between blocks. They should wait on their work source or on the next release. `taskYIELD()` usually cannot help a lower-priority task if the caller remains the highest-priority ready task. A loop with a short arbitrary sleep is usually a candidate for an event wait.
- A periodic task should use the delay-until API available in its SDK, such as `vTaskDelayUntil()` or `xTaskDelayUntil()`, with a persistent release time. Relative `vTaskDelay()` adds execution time to each period. Use `pdMS_TO_TICKS()` for normal conversions and inspect `CONFIG_FREERTOS_HZ`. The lectures illustrate a 100 Hz tick (10 ms). Sub-tick requests can round to zero. A rounded tick wait can still start partway through a tick. Use a timing primitive with suitable precision for a guaranteed peripheral minimum wait or verify readiness with a status bit. Define how to handle an overrun instead of letting catch-up work monopolise the CPU.
- The dual-core scheduler can run tasks of different priorities at the same time. Core affinity can reduce interference and make traces repeatable. A high-priority task on one core may run alongside any task on the other. Pinning both tasks to one core still allows pre-emption. Shared peripherals, locks and flash can introduce cross-core interference. Measure whether a control/comms core split helps using the project's actual task affinities and configuration.
- Priority inversion occurs when a high-priority task waits for a resource held by a lower-priority task that medium-priority work can pre-empt. Prefer single ownership with a service task where appropriate. FreeRTOS mutexes provide priority inheritance. Binary semaphores and queues do not. Keep lock hold times short and account for them in response-time analysis.

### Interrupt design

- For GPIO configure direction, pull and trigger with `gpio_config()`. Install the ISR service once and add per-pin handlers with `gpio_isr_handler_add()`. Create queues, receiving tasks and any state the ISR uses before enabling the source. Stop or mask sources before tearing down their dependencies.
- For a button wired to ground with a pull-up, a falling edge marks a press and a rising edge a release. Mechanical bounce can create many transitions. The lecture's software example waits for roughly 30 ms of quiet and uses both edges to restart the quiet interval. Check the stable input in task context and choose the interval for the hardware. A fixed sampling interval or hardware debounce can suit other designs.
- Use edge triggers for transitions and pulses. A masked edge may be lost or merged. Use level triggering for a device that holds its IRQ until serviced. Clear the source according to the peripheral's rules, or temporarily mask it and defer the clearing work if the task must perform a bus transaction. Test for a stuck or floating source and check its maximum arrival rate.
- ISR order is usually capture only what is needed → acknowledge or mask as required → signal the task. Avoid allocation, standard logging, delays, blocking, mutexes and expensive work. A notification is suitable for a wakeup or a count. A queue preserves per-event payloads such as timestamps. Always handle queue-full explicitly.
- Initialise the wake variable to `pdFALSE`. In regular GPIO ISR context, request a reschedule with `portYIELD_FROM_ISR()` when the selected `...FromISR` call reports a higher-priority task was woken. Only use FreeRTOS APIs documented for the configured interrupt priority. In `ESP_TIMER_ISR` dispatch use `esp_timer_isr_dispatch_need_yield()` for the shared timer dispatcher. A notification can accumulate multiple interrupts before the handler runs. `ulTaskNotifyTake(pdTRUE, ...)` returns and clears the accumulated count. An indexed notification array gives distinct slots, while a task waits on one index at a time.
- For cache-disabled operation, register the ISR with the appropriate IRAM-safe interrupt allocation, and verify all reachable code and data, including const tables and called helpers. Marking the outer handler alone is insufficient. Test during flash writes if the timing requirement spans NVS or OTA activity.

### Choose the smallest correct synchronisation mechanism

| Need | Mechanism | Important boundary |
|---|---|---|
| Wake or count events for one task | Task notification or binary/counting semaphore | Notification is attached to one receiver. Choose count vs coalescing intentionally. ISR gives use the matching `FromISR` call. |
| Pass ordered fixed-size messages | FreeRTOS queue | Copies each item, supports multiple writers/readers. Give one owning task the receive side when the queue represents its event inbox. |
| Track state conditions or wake multiple waiters | Event group | Bits represent conditions, not ordered event counts. ISR bit-setting is deferred through the timer service task. |
| Protect a task-owned shared resource | Mutex | The taker releases it. Use a timeout, check the result, and avoid blocking or logging while holding it. Use one global lock order if nested locks are unavoidable. |
| Protect a simple counter or flag | C11 atomic or bounded critical section | `atomic_fetch_add` for read-modify-write. Relaxed ordering fits independent counters. Use acquire/release when publishing related data and verify any ISR atomic implementation is lock-free and suitable for the target. |
| Protect a very short multi-field update across task/ISR or cores | ESP-IDF spinlock critical section | Use the same `portMUX_TYPE` with matching task and ISR variants. Copy out under lock and process outside. Disabling interrupts on one core alone does not exclude the other. |

Keep working state local or pass it explicitly so functions are testable and re-entrant where necessary. A library using hidden static state can be thread-unsafe or non-re-entrant. Per-task storage alone does not solve recursive or ISR re-entry. Prefer APIs taking caller-owned context.

### Analyse and measure timing

- For each task record period or minimum inter-arrival time `T`, deadline `D`, execution budget `C`, maximum blocking `B` and response time `R`. Response time includes execution, waiting and pre-emption from release to completion. Track event-to-ISR latency and event-to-output response separately. Jitter is the variation in timing across events.
- For independent periodic jobs on a single pre-emptive core with deadlines equal to periods, rate-monotonic priorities put shorter periods higher. Utilisation is `U = Σ(C/T)`. The sufficient rate-monotonic bound is `n × (2^(1/n) − 1)`. An inconclusive utilisation bound calls for response-time analysis. EDF chooses the nearest absolute deadline and can reach `U ≤ 1` under the ideal uniprocessor implicit-deadline model. Use the scheduler the project actually runs.
- For a simple fixed-priority uniprocessor task set with bounded blocking and no release jitter, start with `R = C + B`. Iterate `R_next = C + B + Σ ceil(R/T_j) × C_j` over higher-priority jobs and interfering ISRs until it converges or exceeds the deadline. Include tick, timers, system/radio tasks and interrupts where they interfere. Add overhead and margin. Use a bounded event arrival interval and consider release jitter, cross-core contention and self-suspending I/O separately when those assumptions do not hold.
- For a worked example, `(C,T) = (1,4), (2,6), (3,12)` gives about 83% utilisation. The three-task sufficient RM bound is about 78%. With zero blocking and no other interference, the calculated response times are 1, 3 and 10 ms. For a project, budget margin instead of filling the core. L8 suggests aiming well below 70% as an engineering starting point.
- Toggle a spare GPIO to measure the timed path with a logic analyser. Use `esp_timer_get_time()` for microsecond timestamps. Use cycle counts only with a known clock and same-core measurements. A measured maximum is an observed lower bound on the true worst case. Test heavy logging outside the critical path, worst input patterns, bursts, communication reconnect, flash activity if relevant, and overload of lower-priority work. Capture count, min, mean, max, deadline misses and preferably a histogram. Record timestamps and print them later to reduce measurement overhead.
- Use `vTaskGetRunTimeStats()` or the appropriate runtime stats API when enabled for CPU attribution. Record the measurement window and interpretation on a multicore target. CPU averages complement timing traces and cannot establish a deadline bound.

Lecture references — L5 pp. 3–16, L6 pp. 5–21, L7 pp. 6–21, L8 pp. 3–19.

## L9–L10 · State machines, buffers and inter-task messages

- One task should own each stateful subsystem and its outputs. Give it a typed inbox and process events in order. Other tasks, interrupts and timers submit events. A command should flow through the same owner that handles local inputs. Use an enum for event kind plus a union or small struct for the payload. This is the course's event-driven task pattern.
- Define every state × event combination, including ignore, reject, retry and fault behaviour. Record transition guards, state-entry/exit work, timeout start/cancel rules, and what happens if a queued timeout is stale. Use a table for regular transitions or a switch for more involved guards. Keep transition logic callable on the host. A simple linear flow can stay a straight-line task with bounded waits.
- The door lab moves from closed to opening, open and closing. It uses a timed dwell and reverses if it detects an obstruction during closing. The design must specify what a repeat detection does while the door is open and how the controller observes an important event if its normal queue fills. The lab uses GPIO25/26 for inputs and GPIO27/13 for LEDs, with simulated travel of 2 s and dwell of 3 s. Treat those assignments as example-specific.
- FreeRTOS queues copy fixed-size items. Small payloads can travel inline. For large payloads, use a queue of pointers to fixed-pool objects and define ownership. Transfer ownership only after successful enqueue. On failure the sender still owns the object. After successful transfer the sender must leave it alone and the receiver returns it exactly once.
- Choose capacity based on the largest burst accumulated while the receiver cannot keep up. Store the occupancy high-water mark, drop count and timeout count. Make shared statistics race-safe or give them one owner. A one-item `xQueueOverwrite()` mailbox suits newest-only snapshots. Commands can use a bounded timeout or explicit busy response. Loss of a stop, limit or fault indication needs an explicit, independently tested handling path, for example a latched condition plus a wakeup. Avoid two tasks waiting indefinitely to send to each other's full queues.
- A stream buffer transports bytes and can wake the reader at a trigger level. A message buffer preserves variable-length messages and consumes extra capacity for lengths. Both assume one writer and one reader unless access is externally serialised according to the API. Event bits are good for status such as ready or connected and merge repeat notifications.
- FreeRTOS software timers run callbacks in a shared timer task at tick resolution. One-shots can signal a state timeout. Periodic timers can signal background work. Start/reset/stop send commands to the timer service queue, so handle failures. Keep callbacks short with no blocking, and send an event with zero wait. `esp_timer` offers microsecond resolution with task dispatch by default and optional ISR dispatch. Hardware GPTimer and capture peripherals suit tighter timing.
- A ring buffer avoids moving data. Free-running unsigned head/tail counters can use every slot. The buffer is empty when head equals tail and full when unsigned head minus tail equals capacity. Map the index with a bitmask only for a power-of-two capacity. Add a compile-time check. Choose whether full rejects new data or replaces old data, and match the implementation to that policy.
- The L9 lock-free SPSC example has exactly one producer writing head and one consumer writing tail. Write the sample before publishing head with release ordering, read head with acquire before consuming, and publish tail after consumption. Only the consumer updates tail. A second ISR producer or producer-side overwrite-oldest breaks those assumptions. Use an RTOS queue or an appropriate lock if the producer count or overwrite policy changes. Reproduce the lecture's eight-slot overflow test by sending more than eight events before the consumer drains.
- A static pool supports reuse with predictable capacity. Protect a shared free list's updates with the correct task or ISR critical-section variant. Count allocation failures and the minimum free count. Variable-size logging and command strings still need length bounds. Use flash lookup tables for gamma, sensor conversion or CRC when a little flash saves work, and place a table in internal data RAM if a cache-disabled ISR needs it.

Lecture references — L9 pp. 3–23 and 25, L10 pp. 3–15.

## L11 and wiring supplement · Pin map and physical interfaces

The following mapping is from the DFR0478 wiring supplement (p. 2). Verify against the actual board revision and already assigned pins before implementing.

| FireBeetle label | GPIO | Typical use or restriction |
|---|---|---|
| D0, D1 | 3, 1 | UART RX, TX. Usually shared with the USB serial bridge and console. |
| D2, D3, D4, D7 | 25, 26, 27, 13 | General purpose candidates used in labs. GPIO25/26/27 also have chip-specific alternate functions. |
| D5, D6 | 9, 10 | Flash-related pins on the course module. Avoid. |
| D8, D9 | 5, 2 | Strapping pins. Account for boot levels if used. |
| A0, A1, A2, A3 | 36, 39, 34, 35 | ADC1 input candidates. Input-only without internal pull-up/down. |
| A4 | 15 | ADC2 and boot strapping. Pick ADC1 if using Wi-Fi. |
| SCK, MOSI, MISO | 18, 23, 19 | Common SPI signals. Choose and document each chip select. |
| SDA, SCL | 21, 22 | Common I²C signals. Document the required external pull-ups. |
| BCLK, MCLK, DO, DI, LRCK | 14, 12, 4, 16, 17 | Additional labelled signals. GPIO12 is a strap and can affect flash voltage. |
| IO0, RST | 0, EN | GPIO0 is a boot strap. EN controls reset. |

- GPIO6–11 normally connect to SPI flash on this module, even when headers expose labels. GPIO34–39 are input-only and lack internal pull resistors. GPIO0, 2, 5, 12 and 15 are strapping pins. Avoid loading them into the wrong level at reset. Trace labels on the schematic and distinguish raw GPIO numbers from board labels in code.
- For a bench demo use 3.3 V logic, a common ground, and input pull resistors so disconnected switches have a defined state. Level-shift signals from devices with incompatible voltage levels. Give each LED a series resistor. Calculate `R = (V_drive − V_forward) / I` and check the LED and GPIO current limits. For example, 3.3 V, a ~2.1 V green LED and 270 Ω gives about 4.4 mA using the idealised calculation. The wiring supplement p. 3 shows GPIO25 → button → GND, configured with an internal pull-up, and GPIO26 → 270 Ω → green LED → GND. Page 4 shows GPIO25 in separate active-high and active-low LED examples. The active-high circuit sources current to ground and the active-low circuit sinks current from 3V3.
- Use a rated external driver for loads that exceed GPIO capability. For DC motors, relays and other inductive loads, plan a suitable driver and inductive transient protection. Check the power budget, use an appropriate load supply, and arrange a common reference where required by the circuit. Verify output inactive levels at boot and reset. Measure the actual rail when resets correlate with switching a load.
- Use hardware buses for the timing-sensitive path. When diagnosing an interface, first check power/ground, pin assignment, idle voltage, then waveforms and decoded bytes.

| Bus | Practical design points |
|---|---|
| UART | Asynchronous TX→RX and RX←TX, shared ground for logic-level UART. Match baud and framing. 8N1 uses 1 start, 8 data, no parity, 1 stop, so at 115200 baud the raw payload ceiling is about 11.52 kB/s before higher-level overhead. RS-232 and RS-485 each require their own physical interface. |
| SPI | Synchronous SCLK, MOSI/COPI, MISO/CIPO and a select per peripheral. Match CPOL/CPHA mode, max speed, bit order and chip-select timing. Full-duplex transfers can return dummy bytes while the address is sent. Check the device's register conventions. |
| I²C | Open-drain SDA and SCL pulled up to the correct voltage, shared bus and addressed peripherals. Use the unshifted 7-bit address when required by the driver. Inspect ACKs and repeated starts. Start at a conservative speed and check rise times. |
| 1-Wire | Shared half-duplex data line and ground, with device IDs and part-specific timing. Prefer hardware-assisted timing where needed. |
| CAN/TWAI | ESP32 TWAI needs an external transceiver and appropriate bus wiring and termination. CAN arbitrates by message priority and detects frame errors. |
| Bit-banging | Software-driven pins can suit infrequent, slow transfers with sufficient timing margin. Regular high-rate signals belong on a peripheral. |

For I²C pull-up design, the lecture approximation is `t_r ≈ 0.85 × R × C`. For 4.7 kΩ and 200 pF, this gives about 0.8 µs, above the 300 ns rise-time budget used in the 400 kHz exercise. Lower resistance improves rise time but raises sink current. Check the device's limits at its specified low level and measure the waveform.

Lecture references — L3 pp. 16–18, L11 pp. 4–23, L10 wiring diagrams pp. 2–4.

## L12 · Robust startup, watchdogs, control, power and quality

- Establish output defaults early, initialise drivers and queues, then start tasks or release them with an `INIT_DONE` condition. Keep IRQ registration and startup ordering explicit. On init failure retain a defined output state and expose the fault. The supervisory loop should wait for events and dispatch bounded work.
- The interrupt watchdog detects prolonged interference with running interrupts/ticks. The task watchdog can detect starved idle or other subscribed tasks/users. The RTC watchdog can cover boot-stage stalls. Confirm whether the selected configuration warns, panics or resets on expiry. An idle task can keep running while a worker is stuck waiting on a lock.
- When using a supervisor, require evidence of useful progress from each critical worker within a justified time window. Heartbeats may be event bits, counters or timestamps. For workers that legitimately wait indefinitely when idle, define what healthy idle means. Feed from task context only when the health checks pass. An ISR that continues feeding while workers are hung defeats this design. Include startup, load and legitimate long waits when selecting the timeout.
- Log `esp_reset_reason()` and a boot ID early. Distinguish power-on, brownout, panic, watchdog and deep sleep. Use the matching ELF to decode panic traces. Retain the last fault in appropriate RTC or persistent storage when useful. Handle partial initialisation, sensor timeouts, resets and stale commands consistently. A demonstrator that controls an LED or bench actuator should make fault and stop behaviour visible.
- An open-loop action applies an output directly. Closed-loop control uses measured feedback to reduce error or reject disturbances. Budget sensor conversion time, scheduling jitter, filter delay and actuator update time. Choose on/off control with hysteresis for a two-state actuator. L12 gives an example that switches heat on below 20.5 °C and off above 21.5 °C and retains state within the band.
- For PID, use a defined sample interval and units. P reacts to current error, I accumulates bias, and D reacts to change and can amplify noise. Clamp outputs and use an anti-windup policy. Handle initial derivative state, zero or invalid time steps, saturating actuators, invalid readings and mode resets. Log the error and output when evaluating settling, overshoot and stability.
- Choose sleep against wake latency and control needs. Modem sleep reduces radio duty while the CPU runs. Light sleep retains normal RAM and resumes. Deep sleep restarts the application and only selected RTC state persists. Test wake sources and the first action after wake. Do not select deep sleep for a period when firmware must keep running a control loop. Use `esp_sleep_enable_timer_wakeup()` and `esp_deep_sleep_start()` for the course's timer-wake exercise if appropriate.
- Estimate average current as `Σ(I_mode × time_mode) / cycle_time`. Ideal life in hours is usable capacity (mAh) divided by average board current (mA). L12's 2000 mAh at 3.34 mA is about 600 h, before practical derating. Measure the full board including LEDs, regulators, USB bridges, sensors, radio bursts and reconnects. Record the test supply and measurement conditions.
- Follow the V-model principle of planning a verification step alongside each requirement. Unit-test portable logic on the host, integrate driver ports and RTOS paths on target, then run end-to-end hardware and recovery tests. MISRA-style habits include fixed-width types, readable bounds, explicit error handling, avoiding undefined behaviour and documenting any reliance on implementation details. Include a module's own public header in its C file and prefer a clear function over a clever macro.
- For update-capable designs, secure boot authenticates firmware, flash encryption protects stored data, and signed OTA with rollback can recover from a failed image. These are deployment design topics. Check chip, revision and partition support before using them.

Lecture references — L2 pp. 7–10, L12 pp. 3–29.

## L13 · ADC, signal processing and PWM

- An ideal N-bit ADC has `2^N` codes and an approximate step of full-scale / `2^N`. Resolution and accuracy are different. On this ESP32 prefer ADC1 when Wi-Fi is active. The ADC can be noisy and non-linear near the range endpoints. Choose the smallest attenuation that covers the expected input, keep margin around endpoints, and measure against a known voltage.
- The lecture's one-shot path uses `adc_oneshot_new_unit()`, `adc_oneshot_config_channel()` and `adc_oneshot_read()`. A0/GPIO36 is an ADC1 example. Use the relevant `adc_cali` scheme and check whether your chip has suitable calibration data. When unavailable, keep reported raw counts clearly labelled or calibrate externally. A divider's resistor tolerance, actual rail, source impedance, calibration, noise and quantisation all contribute to the error budget. The lecture compares raw/calibrated/filtered values to a multimeter and tries a 100 nF pin-to-ground capacitor. Check settling and source-impedance effects before choosing the final front end.
- Averaging N independent noise samples reduces random noise by roughly √N at the cost of response delay. Use a running-sum moving average or `y += k(x − y)`. A scaled integer EMA with `k = 1/2^n` can retain fractional changes that a naive right-shift update loses. Prime it from the first valid sample, specify rounding and signed arithmetic, and bound the accumulator to avoid overflow. Unit-test in portable C.
- Sample consistently. Use an analogue anti-alias filter before conversion and sample faster than twice the highest frequency retained, with implementation margin. The lecture's example shows a 9 Hz signal sampled at 10 Hz appearing as 1 Hz. A digital filter cannot undo aliasing after sampling. Record timestamps at acquisition, sample age at use, and min/max measured intervals.
- Use delay-until for tick-scale sampling, `esp_timer` for finer releases, GPTimer or hardware capture for low jitter, and ADC continuous/DMA for higher-rate streams. Use a bounded ping-pong buffer when a producer fills one block while the consumer processes another. Account for acquisition-to-control latency instead of considering just the rate.
- PWM duty is on-time / period. Configure an LEDC timer then channels. The lecture uses `ledc_set_duty()` followed by `ledc_update_duty()`. Frequency and resolution trade off against the clock and divider, so check the SDK's achieved configuration. Use the selected maximum duty safely. Hardware fades free CPU time for simple ramps. Use a gamma lookup table for perceptually smoother visual fades. For servos follow the device's pulse width range and power requirements, with the lecture giving a typical 50 Hz and 1–2 ms example. MCPWM suits motor control features such as dead time and braking. Timing-sensitive LED strips can use RMT or a supported peripheral driver. Check level compatibility for 5 V strips.

Lecture references — L13 pp. 3–22.

## L14 · Sensor and actuator drivers

- Build a driver checklist from the device datasheet covering supply and interface, I²C address or SPI mode and speed, reset and startup sequence, ID register, data-ready and measurement timing, register bit fields, data format, units and compensation. Put source page or section references next to constants and formulae.
- Keep device logic separate from the ESP-IDF bus adapter. A small context with read/write/delay operations lets an I²C, SPI or fake host port reuse the register logic. Return meaningful errors to the caller, keep state caller-owned, and give the device a single owner or explicitly serialised access. Avoid unbounded waits. If a device measures asynchronously, start a conversion, wait for a data-ready event or perform a bounded status check, then read the result.
- With ESP-IDF versions that offer `driver/i2c_master.h`, create a bus and add one device handle per chip. `i2c_master_probe()` checks addressing. `i2c_master_transmit_receive()` can issue a register address and read with a repeated start in one operation. Use explicit timeouts and check return codes. Confirm exact API and dependency support in the project SDK. With SPI, set the correct mode, rate, chip select and transfer size units. Bound local buffer sizes and account for dummy bytes, command bits and DMA requirements.
- Assemble multibyte values with width-safe shifts and masks. Decode signed values after assembling their bits and document scaling in names such as `temp_centi_c`, `pressure_pa` and `voltage_mv`. Preserve unaffected register bits according to the datasheet. Test arithmetic against known vendor vectors, including signed calibration coefficients and boundary cases.
- The lecture's BME280 example uses I²C address 0x76 or 0x77. ID register 0xD0 returns 0x60 for the BME280 and commonly returns 0x58 for the BMP280. BME280 temperature calibration uses little-endian 16-bit values while the raw measurement is a 20-bit value across three bytes. The exercise soft-resets, waits for calibration copy, triggers a forced measurement and checks compensation against a 25.08 °C worked example.
- Troubleshoot no ACK by checking ground, power, pins, pull-ups and address. A valid ACK with the wrong chip ID can mean a different part. A bus that works at 100 kHz but fails at 400 kHz suggests checking wire length and rise time. A device can hold SDA low after a mid-transfer reset. Design a bounded recovery path based on the hardware and test it separately from the control loop.

Lecture references — L14 pp. 3–17.

## L15 · Device-to-host protocol

- Document transport, framing, maximum message size, version, type, direction, payload lengths, field widths and byte order, signedness, units, valid ranges, integrity checks, reply statuses and recovery rules. A USB UART provides a byte stream. One read may contain a partial frame or several frames. A receiver must recover after corruption, a device reboot or a disconnect.
- Newline-delimited JSON or text can work for low-rate debug-friendly links with bounded lines and a strict schema. Binary frames save bytes and suit frequent or raw samples. A bare length prefix can lose synchronisation after a malformed length. For a bounded binary stream, the lecture uses Consistent Overhead Byte Stuffing (COBS) to reserve `0x00` as a delimiter. For example, `11 22 00 33` encodes as `03 11 22 02 33 00` with the delimiter.
- The L15 binary example sends a version byte, type byte, little-endian 16-bit sequence, payload and little-endian CRC over the header and payload. The CRC is CRC-16/CCITT-FALSE with polynomial 0x1021 and initial value 0xFFFF. The check value for ASCII `123456789` is `0x29B1`. Then COBS-encode and append the zero delimiter. CRC detects accidental corruption. Authentication is a separate concern.
- Serialise fields explicitly in C and match layout in the host, for example Python `struct.pack("<BBH", version, type, seq)` and `struct.pack("<Ii", t_ms, value)`. C structs can contain padding or have host-specific layout. Use a golden vector in both implementations. The lecture's sequence-7 telemetry example has timestamp 123456 ms and signed value −2508 in hundredths of a degree. Its full wire bytes are `04 01 01 07 04 40 E2 01 07 34 F6 FF FF AA 22 00`.
- Make the receiver incremental and bounded. On a delimiter, validate length, COBS and CRC before interpreting the message. Reject invalid version, type, lengths, bounds and numeric commands. Count malformed and oversized frames and discard through the next delimiter if needed. Unknown commands in an otherwise valid frame can get a deterministic error status. Append optional fields only if both versions define how to handle them. Bump the protocol version for incompatible changes.
- Frequent telemetry can tolerate sequence gaps. For commands that need delivery confirmation, use a sequence ID, explicit result code and bounded retry with the same sequence. Define whether ACK means accepted or applied, and produce it from the correct stage. A duplicate after loss of an ACK should return the previous result without repeating non-idempotent work. Prefer idempotent commands like “set period to 250 ms”. Define duplicate detection lifetime and reset or session behaviour. Do not ACK an ACK.
- A practical device path is UART driver RX buffer → RX task/parser → owning task command queue. The owner returns application-level status and a single TX task serialises frame writes. Separate instrumentation logs from binary data if sharing a console UART, or reserve a different path for one of them. Only one host process should open a serial port at a time. The lecture uses 115200 baud, 8N1 with `uart_driver_install()`, `uart_read_bytes()` and `uart_write_bytes()`. Read in bounded chunks and keep TX backpressure out of acquisition and control.
- Host-side tests should feed frames one byte at a time, concatenate frames, inject malformed/oversize input, drop or duplicate frames and simulate reset mid-frame. Verify a known good frame after garbage is decoded. Compare firmware and host golden outputs before flashing.

Lecture references — L15 pp. 4–19.

## L16 · Wi-Fi, MQTT and disconnected operation

| Link | Good fit | Design consideration |
|---|---|---|
| USB serial | Tethered bring-up and a simple laptop interface | Explicit framing and reconnect, with exclusive access to the serial port. |
| Wi-Fi | LAN/cloud data, higher throughput | The original FireBeetle radio is 2.4 GHz. Budget association, DHCP, reconnect work and power. |
| Bluetooth LE | A nearby phone, configuration, low-power sensing | Advertising is for small broadcasts. A connected client can read, write or subscribe to characteristics. |
| ESP-NOW | Direct communication between compatible Espressif devices | Plan peer/channel setup, loss and payload semantics. The device-to-device link by itself does not provide a host display. |
| Thread/Zigbee | A low-power mesh | Requires compatible 802.15.4 hardware such as the devices the lecture cites. Check target hardware and SDK. |

- Initialise NVS, `esp_netif`, the default event loop and station interface, then the Wi-Fi driver and event handlers. Start the station and connect on `WIFI_EVENT_STA_START`. Treat `IP_EVENT_STA_GOT_IP` as IP readiness. Track link and broker readiness separately. On disconnect clear readiness, record the reason, then schedule retry outside the event callback. The lecture illustrates backoff of 0.5, 1, 2, 4 seconds up to a 30-second cap with jitter, resetting on success. Use a timer or owning task rather than blocking the event loop.
- The communication task must tolerate the link missing at boot, vanishing mid-message, or remaining down during continued operation. Buffer offline telemetry with a fixed maximum and explicit overflow policy. Oldest-first eviction may suit recent status. Preserve acquisition timestamps and sequence numbers, rate-limit replay, and keep new live data and command results responsive while draining backlog. Publish health counters for reconnects, backlog capacity, message drops and elapsed outage.
- MQTT suits brokered publish/subscribe for continuous telemetry, status and commands. HTTP suits occasional upload, request/response and standard web APIs. Topic naming from L16 is `cs4447/<team>/<device>/<what>`, with examples of telemetry, status and commands. Keep version, units and a source timestamp in the payload. Maintain a boot ID, monotonic sample time or sequence for ordering before SNTP establishes wall-clock time.
- Use MQTT QoS 0 for frequent replaceable telemetry, and consider QoS 1 for messages requiring broker-level delivery, with duplicate-safe application behaviour. QoS 2 has more protocol overhead. Broker delivery acknowledgements and command application are different. Retained status gives new subscribers the most recent state. Avoid retaining one-shot commands unless the design explicitly handles replay. A retained last will can publish offline on unexpected loss. Publish online status on successful connection and consider graceful disconnect behaviour as well.
- Use the ESP-MQTT connected event to subscribe or ensure the subscriptions are restored. Treat event topic and payload as length-delimited. Copy required bytes before returning, check advertised length and reassemble fragmented payloads within a bound if the transport API can split them. Keep callbacks short. Publish with explicit lengths and check failures from the communications path. MQTT already provides message boundaries, so UART framing is unnecessary for normal MQTT payloads.
- Keep secrets out of source, Git and logs. Use unique client IDs and isolate topics/permissions when broker access is shared. Use TLS and verify the broker CA when the design requires an authenticated encrypted link. Plain MQTT commonly uses port 1883 and MQTT over TLS commonly uses 8883. Validate commands on every link and enforce allowed ranges and states in the owning task.
- Measure recovery by disconnecting the AP, restarting the broker, testing bad credentials and reconnecting mid-stream. Record reason codes and retry delay on the installed SDK. Compare timing and deadline misses online, offline and during reconnect and backlog replay. Test duplicates at the application layer.

Lecture references — L16 pp. 3–17.

## Implementation and verification checklist

| Area | Record before implementation | Evidence to collect |
|---|---|---|
| Hardware | Board revision, power source, GPIO and header names, boot levels, signal polarity, interfaces and any level shifting | Photo or pin map, idle and active levels, actual sampling/PWM/bus traces, reset observation |
| Tasks | Owner, priority and rationale, core if pinned, trigger, period or minimum arrival interval, deadline and stack size | Task runtime distribution, stack high-water marks and worst measured response |
| Interrupts | Source, edge/level, debounce or minimum spacing, acknowledgement, dispatch context and overload handling | Event-to-ISR and event-to-output delays, burst and missed-event counts |
| Queues and buffers | Producer, consumer, item type, depth, RAM cost, overflow policy, ownership transfer | High-water marks, drops and recovery after forced overflow |
| Timing | Definition of start and finish, per-task C/T/D/B and analysis assumptions | Timestamp or logic analyser record, sample count, min/avg/max/jitter, deadline-miss count |
| Memory | Flash and static RAM, dynamic stacks/queues, packet buffers, peak heap use and headroom | Size report, stack margins, free-heap low water and largest block |
| Host protocol | Framing, byte order, schema/version, command/reply semantics, bounds and reconnect policy | Host/firmware golden vectors, valid and invalid commands, duplicate and reconnect results |
| Robustness | Startup order, inactive outputs, stale-data policy, timeout and watchdog criteria | Missing sensor, stalled worker, reset reason, host/network outage, safe recovery on the bench |
| Power if relevant | Duty cycle, sleep mode, wake source, latency budget | Board-level active/sleep current, wake trace and a measured-runtime estimate |

A practical implementation order is board bring-up → portable control logic → timestamped acquisition and local output → event/command queues → host transport → failure injection and timing validation. Preserve earlier bench tests as each layer is added. For every measurement save the firmware revision, configuration, test setup, sample duration and observed result. Label simulation, analytical estimates and target measurements as such.

### Applying the same patterns to different projects

| Project shape | Useful lecture patterns |
|---|---|
| Reaction-time or pulse-timing device | Edge IRQ or hardware capture, timestamps, debounce, finite-state logic, histogram of latency and output jitter. |
| Periodic environment or battery monitor | Datasheet-driven sensor layer, fixed sampling interval, filtering, bounded telemetry and sleep/wake measurements if applicable. |
| Bench actuator controller | A single control owner, timer-driven outputs, input validation, hysteresis or feedback, measured end-to-end response and output defaults. |
| Light-based data link | Hardware-timed transmitter and receiver capture, bounded framing and decoder recovery, repeated test patterns and timing measurements under load. |
| High-rate sampling | ADC continuous/DMA, bounded ping-pong buffers and a slower processing task that cannot stall acquisition. |

## Source index

References use PDF page numbers, counted from the first page.

| ID | Topic | Source PDF |
|---|---|---|
| L0 | Course overview | [L0-embedded-overview.pdf](https://chatgpt.com/library?file_id=libfile_66fb2e219d648191b487e6162fa60878&account_id=personal) |
| L1 | Embedded and real-time introduction | [L1-embedded-intro (2).pdf](https://chatgpt.com/library?file_id=libfile_f1fdcdd006388191ba4c143d1cc8042b&account_id=personal) |
| L2 | Tools and debugging | [L2-embedded-tools (2).pdf](https://chatgpt.com/library?file_id=libfile_8961c3cfcc488191b95312680d3d2471&account_id=personal) |
| L3 | Inside the MCU | [L3-MCU (4).pdf](https://chatgpt.com/library?file_id=libfile_a2e020eedeac819196435d1331b311f8&account_id=personal) |
| L4 | Build and boot | [L4-build-and-boot.pdf](https://chatgpt.com/library?file_id=libfile_8e8e6c25355c81919a18662b19bfee26&account_id=personal) |
| L5 | Scheduling | [L5-embedded-scheduling.pdf](https://chatgpt.com/library?file_id=libfile_bf4755da00288191bc6d53173aaef688&account_id=personal) |
| L6 | Interrupts | [L6-embedded-interrupts.pdf](https://chatgpt.com/library?file_id=libfile_5da22f5b51bc819199bf7e18205d6b9f&account_id=personal) |
| L7 | Task synchronisation | [L7-embedded-task-synchronisation (1).pdf](https://chatgpt.com/library?file_id=libfile_349a2513eb648191bda6ee628cc18251&account_id=personal) |
| L8 | Real-time analysis | [L8-embedded-real-time-analysis (2).pdf](https://chatgpt.com/library?file_id=libfile_d23ae5a068908191a1b0609439b8f40c&account_id=personal) |
| L9 | Data structures | [L9-embedded-data-structures.pdf](https://chatgpt.com/library?file_id=libfile_86bca18393fc81918287c3e0d25b8392&account_id=personal) |
| L10 | Inter-task communication | [L10-embedded-inter-task-comms (2).pdf](https://chatgpt.com/library?file_id=libfile_85bfd53d2e6081918a6e04862927150d&account_id=personal) |
| Wiring | FireBeetle wiring diagrams | [L10 wiring diagrams.pdf](https://chatgpt.com/library?file_id=libfile_dab1577b08e48191896445be60ca2946&account_id=personal) |
| L11 | Hardware interfaces | [L11-embedded-hardware-interfaces (1).pdf](https://chatgpt.com/library?file_id=libfile_eacd37e06fe08191bdacfcc9867ed197&account_id=personal) |
| L12 | Robust systems | [L12-embedded-robust-systems.pdf](https://chatgpt.com/library?file_id=libfile_bab33037afd481919d7f340a6bd5309c&account_id=personal) |
| L13 | ADC and PWM | [L13-embedded-adc-pwm.pdf](https://chatgpt.com/library?file_id=libfile_dcd1a0e346748191900ebe818daba297&account_id=personal) |
| L14 | Sensors and drivers | [L14-embedded-sensors-and-drivers.pdf](https://chatgpt.com/library?file_id=libfile_a1dd688c816881919b09285fbe434a81&account_id=personal) |
| L15 | Device-to-host protocol | [L15-embedded-device-host-protocol.pdf](https://chatgpt.com/library?file_id=libfile_04c072f72c78819180c3277c7d92c0f6&account_id=personal) |
| L16 | Wi-Fi and MQTT | [L16-embedded-networking-wifi-mqtt (1).pdf](https://chatgpt.com/library?file_id=libfile_faa8f9a1fe8881919e5bbcf1b0fc4bf2&account_id=personal) |



