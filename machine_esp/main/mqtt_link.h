#pragma once

#include "freertos/FreeRTOS.h"
#include "servo.h"

/* Join Wi-Fi and start the MQTT task (core 0). Call after
 * proximity_radio_init(). Does nothing unless CONFIG_MACHINE_MQTT_ENABLE.
 *
 * The MQTT task never blocks the control tasks: it only peeks the status
 * mailbox, drains the event and reply queues, and pushes commands into the
 * servo's command queue without waiting. io must stay valid. */
void mqtt_link_start(const servo_io_t *io, UBaseType_t priority);
