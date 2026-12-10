# MQTT Cloud Reporting: Plan

## Goal
The machine ESP32 publishes its uptime and downtime over MQTT, and it accepts STOP and RESUME commands. A Grafana dashboard shows availability as a pie chart. There is no database: the device publishes running totals.

This covers spec requirements R3 (two-way queues), R6 (host display and commands), R7 (timing evidence) and the optional cloud reporting.

## Principles
- **Networking never delays control.** MQTT runs in its own low-priority task on core 0, and all of its queue operations are non-blocking.
- **Control works without the network.** The arm behaves the same whether Wi-Fi is up, down or reconnecting.
- **Commands can't override safety.** RESUME clears only a remote STOP. It never clears an E-stop, NEAR or stale-data hold.

## Stop state
The stop state is an enum that holds the reason. `NONE` means the machine is running. The causes are `ESTOP`, `REMOTE`, `STALE` and `NEAR`, in that order of priority. The servo task picks the most serious cause that applies on each cycle.

## Uptime: two timers
- **System timer:** time since boot. It never pauses. This is the **uptime**.
- **Movement timer:** a stopwatch that runs only while the arm is free to move. This is the **run time**.
- **Downtime = uptime − run time.** The two always add up, and no per-cause counters are needed.

## Data flow
- **Servo task → MQTT task:**
  - A status mailbox (current cause, timers, stop count).
  - An event queue, which gets one entry on each stop or resume.
- **MQTT task → servo task:** a command queue, with replies sent back on a reply queue.

## Topics (root `sd/arm1`, configurable)
| Topic | Purpose |
|---|---|
| `/status` | Retained JSON, sent every 1 s: state, cause, uptime, run and down time, availability %, number of stops, time since the last stop |
| `/event` | One message per stop or resume, with a sequence number |
| `/online` | `1` on connect. The last will sets it to `0`. |
| `/cmd` → `/cmd/ack` | `STOP` / `RESUME` in, result out |

## Connectivity
- **One radio.** ESP-NOW and Wi-Fi share the radio, so ESP-NOW uses the hotspot's channel: **2.4 GHz channel 6** (an iPhone hotspot can't change channel). Check before each demo with `nmcli -f SSID,CHAN dev wifi list`.
- **Reconnects** use exponential backoff with jitter.
- **Offline buffer.** Events are held in a ring buffer while offline and replayed on reconnect. Status isn't buffered, because the latest totals replace earlier ones.

## Configuration
The SSID, password, broker URI, credentials and topic root are Kconfig options. They are set in `menuconfig` and stored in the git-ignored `sdkconfig`, so no secrets go in source.

The broker is the ISE cloud broker once its details are provided. Until then, development uses `test.mosquitto.org`, which is public.

## Dashboard
The target is the ISE cloud Grafana, with a local Docker setup (mosquitto and Grafana) as a fallback. It shows:
- a pie chart of run time against downtime
- stat panels for availability, number of stops, time since the last stop, current state and current cause

## Testing
1. Run a broker round trip with `mosquitto_pub` and `mosquitto_sub`.
2. Check that the device comes online and status arrives every second.
3. Check that a tag coming near, the E-stop, and remote STOP and RESUME each produce the right events and acks.
4. Turn the hotspot off and on: control should be unaffected and buffered events should replay in order.
5. Timing evidence: show that the servo's 50 ms deadline is still met during network traffic and reconnects.
