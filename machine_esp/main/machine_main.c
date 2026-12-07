#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "proximity_radio.h"

#define MAX_TAGS 16
#define RX_QUEUE_DEPTH 64
#define TAG_TIMEOUT_US 3000000LL
#define REPORT_PERIOD_US 1000000LL
#define ALL_FAR_LED_GPIO GPIO_NUM_13
#define ANY_NEAR_LED_GPIO GPIO_NUM_14
/* Starting values for bench calibration, not a distance in metres. */
#define NEAR_ENTER_DBM (-50)
#define NEAR_EXIT_DBM (-55)
/* Lower weight damps brief RSSI spikes, at the cost of slower response. */
#define RSSI_FILTER_ALPHA 0.15f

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
    int64_t last_seen_us;
} tag_t;

typedef struct {
    tag_t tags[MAX_TAGS];
    uint32_t rx_dropped;
    uint32_t table_full;
    int64_t time_us;
} report_t;

static QueueHandle_t observations;
static QueueHandle_t reports;
static uint32_t rx_dropped;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;

static void update_leds(const tag_t tags[MAX_TAGS])
{
    bool any_active = false;
    bool any_near = false;
    for (int i = 0; i < MAX_TAGS; ++i) {
        if (tags[i].active) {
            any_active = true;
            any_near |= tags[i].near;
        }
    }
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

static void proximity_task(void *arg)
{
    (void)arg;
    report_t state = {0}; /* Only this task owns tag state and LED outputs. */
    int64_t next_report = esp_timer_get_time() + REPORT_PERIOD_US;
    for (;;) {
        observation_t sample;
        bool received = xQueueReceive(observations, &sample, pdMS_TO_TICKS(100)) == pdTRUE;
        int64_t now = esp_timer_get_time();
        for (int i = 0; i < MAX_TAGS; ++i) {
            if (state.tags[i].active && now - state.tags[i].last_seen_us >= TAG_TIMEOUT_US) {
                state.tags[i].active = false;
            }
        }
        /* Ignore an observation that sat in the queue beyond its lifetime. */
        if (received && now - sample.received_us < TAG_TIMEOUT_US) {
            tag_t *match = NULL;
            tag_t *free_slot = NULL;
            for (int i = 0; i < MAX_TAGS; ++i) {
                tag_t *tag = &state.tags[i];
                if (tag->active && memcmp(tag->mac, sample.mac, sizeof(tag->mac)) == 0) {
                    match = tag;
                    break;
                }
                if (!tag->active && !free_slot) {
                    free_slot = tag;
                }
            }
            if (!match && free_slot) {
                match = free_slot;
                *match = (tag_t){.active = true, .filtered_rssi = sample.rssi,
                                 .near = sample.rssi >= NEAR_ENTER_DBM};
                memcpy(match->mac, sample.mac, sizeof(match->mac));
            }
            if (match) {
                match->rssi = sample.rssi;
                match->filtered_rssi += RSSI_FILTER_ALPHA * (sample.rssi - match->filtered_rssi);
                match->last_seen_us = sample.received_us;
                if (match->filtered_rssi >= NEAR_ENTER_DBM) {
                    match->near = true;
                } else if (match->filtered_rssi <= NEAR_EXIT_DBM) {
                    match->near = false;
                }
            } else {
                ++state.table_full; /* Keep existing tags; expire before admitting more. */
            }
        }
        update_leds(state.tags);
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

static void console_task(void *arg)
{
    (void)arg;
    report_t report;
    for (;;) {
        if (xQueueReceive(reports, &report, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        int count = 0;
        for (int i = 0; i < MAX_TAGS; ++i) {
            const tag_t *tag = &report.tags[i];
            if (!tag->active) {
                continue;
            }
            ++count;
            ESP_LOGI("machine", "tag=" MACSTR " rssi=%d dBm filtered=%.1f dBm state=%s age=%" PRId64 " ms",
                     MAC2STR(tag->mac), tag->rssi, (double)tag->filtered_rssi,
                     tag->near ? "NEAR" : "FAR", (report.time_us - tag->last_seen_us) / 1000);
        }
        ESP_LOGI("machine", "active_tags=%d/%d rx_dropped=%" PRIu32 " table_full=%" PRIu32,
                 count, MAX_TAGS, report.rx_dropped, report.table_full);
    }
}

void app_main(void)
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
    observations = xQueueCreate(RX_QUEUE_DEPTH, sizeof(observation_t));
    reports = xQueueCreate(1, sizeof(report_t));
    ESP_ERROR_CHECK(observations && reports ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(proximity_task, "proximity", 4096, NULL, 3, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(console_task, "console", 4096, NULL, 1, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
    proximity_radio_init();
    ESP_ERROR_CHECK(esp_now_register_recv_cb(receive_beacon));
    ESP_LOGI("machine", "Listening for up to %d tags on channel %d", MAX_TAGS, PROXIMITY_CHANNEL);
}
