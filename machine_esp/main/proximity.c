#include "proximity.h"

#include <string.h>
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "proximity_radio.h"
#include "rt_timing.h"

#define TAG_TIMEOUT_US 3000000LL
#define REPORT_PERIOD_US 1000000LL
#define ALL_FAR_LED_GPIO GPIO_NUM_13
#define ANY_NEAR_LED_GPIO GPIO_NUM_14
/* Starting values for bench calibration, not a distance in metres. */
#define NEAR_ENTER_DBM (-50)
#define NEAR_EXIT_DBM (-55)
/* Lower weight damps brief RSSI spikes, at the cost of slower response. */
#define RSSI_FILTER_ALPHA 0.15f

static QueueHandle_t observations;
static QueueHandle_t reports;
static QueueHandle_t near_mailbox;
static uint32_t rx_dropped;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;

void proximity_leds_init(void)
{
    /* Set output latches low before enabling the GPIO outputs. */
    ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, 0));
    ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 0));
    const gpio_config_t led_config = {
        .pin_bit_mask = (1ULL << ALL_FAR_LED_GPIO) | (1ULL << ANY_NEAR_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_config));
}

static void update_leds(bool any_active, bool any_near)
{
    /* Active-high LEDs. Switch the previous indication off first.
     * No active tags means unknown proximity, so both LEDs stay off. */
    if (any_near) {
        ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 1));
    } else {
        ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, any_active));
    }
}

static void receive_beacon(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || !info->src_addr || !info->rx_ctrl || !data ||
        len != PROXIMITY_BEACON_SIZE || memcmp(data, proximity_beacon, len) != 0) {
        return;
    }
    observation_t sample = {
        .rssi = info->rx_ctrl->rssi,
        .received_us = esp_timer_get_time(),
    };
    memcpy(sample.mac, info->src_addr, sizeof(sample.mac));
    /* ESP-NOW calls this from a Wi-Fi task, not an ISR. Copy metadata now;
     * SDK-owned pointers are invalid after return. Never block or print here. */
    if (xQueueSend(observations, &sample, 0) != pdTRUE) {
        portENTER_CRITICAL(&stats_lock);
        ++rx_dropped;  /* Full queue: discard newest observation. */
        portEXIT_CRITICAL(&stats_lock);
    }
}

static void apply_observation(report_t *state, const observation_t *sample)
{
    tag_t *match = NULL;
    tag_t *free_slot = NULL;
    for (int i = 0; i < MAX_TAGS; ++i) {
        tag_t *tag = &state->tags[i];
        if (tag->active && memcmp(tag->mac, sample->mac, sizeof(tag->mac)) == 0) {
            match = tag;
            break;
        }
        if (!tag->active && !free_slot) {
            free_slot = tag;
        }
    }
    if (!match && free_slot) {
        match = free_slot;
        *match = (tag_t){.active = true, .filtered_rssi = sample->rssi,
                         .near = sample->rssi >= NEAR_ENTER_DBM};
        memcpy(match->mac, sample->mac, sizeof(match->mac));
    }
    if (!match) {
        ++state->table_full; /* Keep existing tags; expire before admitting more. */
        return;
    }
    match->rssi = sample->rssi;
    match->filtered_rssi += RSSI_FILTER_ALPHA * (sample->rssi - match->filtered_rssi);
    match->last_seen_us = sample->received_us;
    if (match->filtered_rssi >= NEAR_ENTER_DBM) {
        match->near = true;
    } else if (match->filtered_rssi <= NEAR_EXIT_DBM) {
        match->near = false;
    }
}

static void proximity_task(void *arg)
{
    (void)arg;
    report_t state = {0}; /* Only this task owns tag state and LED outputs. */
    int64_t next_report = esp_timer_get_time() + REPORT_PERIOD_US;
    for (;;) {
        observation_t sample;
        bool received = xQueueReceive(observations, &sample, pdMS_TO_TICKS(100)) == pdTRUE;
        rt_timing_proximity_wake();
        int64_t now = esp_timer_get_time();
        for (int i = 0; i < MAX_TAGS; ++i) {
            if (state.tags[i].active && now - state.tags[i].last_seen_us >= TAG_TIMEOUT_US) {
                rt_timing_tag_expired(now - state.tags[i].last_seen_us);
                state.tags[i].active = false;
            }
        }
        /* Ignore an observation that sat in the queue beyond its lifetime. */
        if (received && now - sample.received_us < TAG_TIMEOUT_US) {
            apply_observation(&state, &sample);
        }

        bool any_active = false;
        bool any_near = false;
        for (int i = 0; i < MAX_TAGS; ++i) {
            if (state.tags[i].active) {
                any_active = true;
                any_near |= state.tags[i].near;
            }
        }
        update_leds(any_active, any_near);
        /* Publish every loop (<=100 ms) so the servo can detect a stalled publisher. */
        const near_status_t status = {.any_near = any_near, .published_us = now};
        rt_timing_proximity_done(any_near); /* Before publishing, so the servo cannot see NEAR first. */
        xQueueOverwrite(near_mailbox, &status);

        if (now >= next_report) {
            portENTER_CRITICAL(&stats_lock);
            state.rx_dropped = rx_dropped;
            portEXIT_CRITICAL(&stats_lock);
            state.time_us = now;
            xQueueOverwrite(reports, &state); /* Latest snapshot wins if console stalls. */
            next_report = now + REPORT_PERIOD_US;
        }
    }
}

void proximity_start(QueueHandle_t observation_queue, QueueHandle_t report_mailbox,
                     QueueHandle_t near_status_mailbox, UBaseType_t priority)
{
    observations = observation_queue;
    reports = report_mailbox;
    near_mailbox = near_status_mailbox;
    ESP_ERROR_CHECK(xTaskCreate(proximity_task, "proximity", 4096, NULL, priority, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}

void proximity_register_receiver(void)
{
    ESP_ERROR_CHECK(esp_now_register_recv_cb(receive_beacon));
}
