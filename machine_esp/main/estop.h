#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"

/* E-stop button on GPIO4 to GND (internal pull-up, falling-edge interrupt):
 * a press stops the servo and turns the LEDs off. The reset button on GPIO25
 * to GND (polled) starts it again, unless the E-stop is still held down. */

/* Create the semaphore, configure both inputs and enable the E-stop
 * interrupt. Call first at startup. */
void estop_init(void);

/* Create the safety task, which logs E-stop presses and polls reset. */
void estop_start(UBaseType_t priority);

bool estop_is_stopped(void);
