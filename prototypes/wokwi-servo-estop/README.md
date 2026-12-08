# Wokwi prototype: servo sweep and E-stop

The first prototype of the machine's servo and E-stop, built in the [Wokwi](https://wokwi.com) simulator before the hardware version. It is kept for reference: `machine_esp/` is the real firmware. It is not part of any `idf.py` build.

## What it does

- A servo on GPIO 18 sweeps 0 → 180 → 0 degrees in 5-degree steps every 50 ms.
- A button from GPIO 4 to GND is the E-stop. Pressing it stops the servo where it is, until reset.
- Tasks: `safety` (priority 10) waits for a semaphore from the E-stop ISR and sets the stop flag; `servo` (priority 5) moves the servo unless stopped.

There was no tag detection included with this.

## Files

- `main.c`: the ESP-IDF application.
- `diagram.json`: the Wokwi circuit. ESP32 DevKitC v4, servo signal on GPIO 18 (power from 5V and GND), red E-STOP button between GPIO 4 and GND.

## Run it

Create a new ESP32 ESP-IDF project on wokwi.com, replace its `main.c` and `diagram.json` with these files and start the simulation. Click the E-STOP button to stop the sweep, restart the simulation to recover.

## What changed in the final firmware

| Prototype (`main.c`) | Final firmware (`machine_esp/main/`) | Why |
|---|---|---|
| The safety task sets the stop flag (`main.c:99`) | The ISR sets the latch (`estop.c:25`) | The stop takes effect at interrupt time, not when the task next runs |
| `volatile bool` flag (`main.c:22`) | `atomic_bool` (`estop.c:13`) | `volatile` does not make access between the two cores safe |
| `servo_init()` before `estop_init()` (`main.c:128-129`) | E-stop first, plus a check for a button held at boot (`machine_main.c:54`, `estop.c:73-77`) | A button held at boot gives no edge, so the prototype misses it and drives the servo to 0 degrees |
| Interrupt enabled in `gpio_config` before the handler is added (`main.c:84-88`) | Handler added first, then the edge enabled (`estop.c:67-69`) | No edge can arrive without a handler |
| `vTaskDelay(50 ms)` (`main.c:121`) | `xTaskDelayUntil` (`servo.c:113`) | Fixed 50 ms period without drift |
| Task creation results not checked (`main.c:132-133`) | `ESP_ERROR_CHECK` on every task and semaphore | A startup failure is visible |
| Priorities 10/5, 2048-byte stacks | Priorities 5/4/3/1, 3072/4096-byte stacks | Fits the full task set; the console reports stack margins |
| Servo and E-stop only | Also holds while a tag is NEAR or proximity status is stale (`servo.c:83-101`) | The presence-detection safety feature |
