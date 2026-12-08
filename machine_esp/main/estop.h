#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"

/* E-stop button on GPIO4 to GND (internal pull-up, falling-edge interrupt).
 * Pressing it latches a stop that only a reboot clears. */

/* Create the semaphore, configure the input and enable its interrupt, then
 * read the level. If the button is already held at boot, latch immediately:
 * the falling edge would never arrive. Call first at startup, before
 * servo_init(), so a held E-stop never lets the servo move. */
void estop_init(void);

/* Create the safety task, which logs a press made since estop_init() (the
 * binary semaphore holds at most one). */
void estop_start(UBaseType_t priority);

bool estop_is_latched(void);
