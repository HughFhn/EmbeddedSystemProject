#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define MAX_TAGS 16

/* One ESP-NOW beacon, copied out of the receive callback. */
typedef struct {
    uint8_t mac[6];
    int8_t rssi;
    int64_t received_us;
} observation_t;

typedef struct {
    bool active;
    uint8_t mac[6];
    int8_t rssi;
    float filtered_rssi;
    bool near;
    bool warning;               /* approaching the NEAR threshold, with hysteresis */
    int64_t last_seen_us;
} tag_t;

/* Once-per-second snapshot for the console (one-item overwrite mailbox). */
typedef struct {
    tag_t tags[MAX_TAGS];
    uint32_t rx_dropped;
    uint32_t table_full;
    int near_enter_dbm;          /* NEAR threshold in use; FAR is 5 dB below */
    bool pot_ok;                 /* false: pot fault, default threshold in use */    int64_t time_us;
} report_t;

/* Newest-only presence status for the servo (one-item overwrite mailbox).
 * published_us lets the reader detect a stalled publisher. */
typedef struct {
    bool any_near;
    int64_t published_us;
} near_status_t;

/* Drive all three LED outputs low, then enable them. Call first at startup. */
void proximity_leds_init(void);

/* Start the proximity task. It is the sole owner of the tag table and LEDs.
 * observations: queue of observation_t filled by the receive callback.
 * reports:      one-item queue of report_t, overwritten about once per second.
 * near_mailbox: one-item queue of near_status_t, overwritten every loop (<=100 ms). */
void proximity_start(QueueHandle_t observations, QueueHandle_t reports,
                     QueueHandle_t near_mailbox, UBaseType_t priority);

/* Register the ESP-NOW receive callback. Call after proximity_radio_init(). */
void proximity_register_receiver(void);
