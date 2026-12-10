#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* Queues the servo task uses. It is the single owner of the machine's
 * running/stopped state and the uptime accounting. */
typedef struct {
    QueueHandle_t near_status;   /* in:  near_status_t mailbox from proximity */
    QueueHandle_t commands;      /* in:  machine_cmd_t from the MQTT task */
    QueueHandle_t replies;       /* out: cmd_reply_t to the MQTT task */
    QueueHandle_t status;        /* out: machine_status_t mailbox, every 50 ms */
    QueueHandle_t events;        /* out: machine_event_t on each stop/resume */
} servo_io_t;

/* Configure LEDC on GPIO18 (50 Hz) with the servo at 0 degrees, or with no
 * pulses at all if the E-stop is already latched. Call after estop_init(). */
void servo_init(void);

/* Start the servo task, the only writer of the servo PWM. It sweeps
 * 0 -> 180 -> 0 degrees in 5-degree steps every 50 ms, and holds the
 * current angle while the E-stop is latched, a remote STOP is active, any
 * tag is NEAR and for 5 s after, or the near status is empty or stale.
 * io must stay valid for the life of the task. */
void servo_start(const servo_io_t *io, UBaseType_t priority);
