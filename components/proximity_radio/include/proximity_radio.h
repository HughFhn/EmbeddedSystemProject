#pragma once

#include <stdint.h>
#include "esp_now.h"

/* All boards must use the same channel. No access point is needed. */
#define PROXIMITY_CHANNEL 1
#define PROXIMITY_BEACON_PERIOD_MS 250
#define PROXIMITY_BEACON_SIZE 5

/* Explicit wire bytes: project marker EPT, protocol version 1, tag role 1.
 * Source MAC in the radio header is the tag's unique ID. */
extern const uint8_t proximity_beacon[PROXIMITY_BEACON_SIZE];
extern const uint8_t proximity_broadcast[ESP_NOW_ETH_ALEN];

void proximity_radio_init(void);
