#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* Configure LEDC on GPIO18 (50 Hz) with the servo at 0 degrees, or with no
 * pulses at all if the E-stop is already latched. Call after estop_init(). */
void servo_init(void);

/* Start the servo task, the only writer of the servo PWM. It sweeps
 * 0 -> 180 -> 0 degrees in 5-degree steps every 50 ms, and holds the
 * current angle while the E-stop is latched, while any tag is NEAR and for
 * 5 s after, or while near_mailbox (one-item queue of near_status_t) is
 * empty or stale. */
void servo_start(QueueHandle_t near_mailbox, UBaseType_t priority);
