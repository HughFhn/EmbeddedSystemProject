#include "proximity.h"

#include <string.h>
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_timer.h"
#include "estop.h"
#include "freertos/task.h"
#include "proximity_radio.h"

#define TAG_TIMEOUT_US 3000000LL
#define REPORT_PERIOD_US 1000000LL
#define ALL_FAR_LED_GPIO GPIO_NUM_13
#define ANY_NEAR_LED_GPIO GPIO_NUM_14
#define WARNING_LED_GPIO GPIO_NUM_15
/* NEAR threshold, not a distance in metres. Used whenever the pot can't be
 * trusted; bench-calibrated starting value. */
#define NEAR_ENTER_DEFAULT_DBM (-50)
/* FAR again only this far below the NEAR threshold, to stop flickering. */
#define NEAR_HYSTERESIS_DB 5
/* Yellow warns before the trigger, following the potentiometer threshold. */
#define WARNING_MARGIN_DB 10
/* Threshold pot on GPIO 34. It must be ADC1: ADC2 is unusable while the radio is on. */
#define POT_ADC_CHANNEL ADC_CHANNEL_6
/* 12-bit readings. Every wiring fault lands on a safe value:
 *   below POT_RAW_MIN (wiper or 3.3 V wire off; the wiper's pull-down reads 0 V,
 *   see README) -> default threshold;
 *   at or above POT_RAW_MAX (pot turned fully up, or its GND wire off) -> clamped
 *   to the largest stop zone. */
#define POT_RAW_MIN 100
#define POT_RAW_MAX 3995
#define NEAR_ENTER_LOW_DBM (-30)           /* at POT_RAW_MIN: tag almost touching */
#define NEAR_ENTER_HIGH_DBM (-80)          /* at POT_RAW_MAX: largest stop zone */
/* Lower weight damps brief RSSI spikes, at the cost of slower response. */
#define RSSI_FILTER_ALPHA 0.15f

static QueueHandle_t observations;
static QueueHandle_t reports;
static QueueHandle_t near_mailbox;
static adc_oneshot_unit_handle_t pot_adc;
static uint32_t rx_dropped;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;

void proximity_leds_init(void)
{
    /* Set output latches low before enabling the GPIO outputs. */
    ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, 0));
    ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 0));
    ESP_ERROR_CHECK(gpio_set_level(WARNING_LED_GPIO, 0));
    const gpio_config_t led_config = {
        .pin_bit_mask = (1ULL << ALL_FAR_LED_GPIO) | (1ULL << ANY_NEAR_LED_GPIO) |
                        (1ULL << WARNING_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_config));
}

static void update_leds(bool any_active, bool any_near, bool any_warning)
{
    /* Active-high LEDs. Switch the previous indication off first.
     * No active tags means unknown proximity, so all LEDs stay off.
     * A triggered tag takes priority over a warning from any other tag. */
    if (any_near) {
        ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(WARNING_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 1));
    } else if (any_warning) {
        ESP_ERROR_CHECK(gpio_set_level(ALL_FAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(WARNING_LED_GPIO, 1));
    } else {
        ESP_ERROR_CHECK(gpio_set_level(ANY_NEAR_LED_GPIO, 0));
        ESP_ERROR_CHECK(gpio_set_level(WARNING_LED_GPIO, 0));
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

static void pot_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit, &pot_adc));
    const adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_12, /* 0-3.3 V */
                                            .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(pot_adc, POT_ADC_CHANNEL, &channel));
}

/* Pot position -> NEAR threshold in whole dBm. Fail safe: a failed read or a
 * reading at the 0 V end selects the default; the top end clamps to the
 * largest stop zone. */
static void read_threshold(report_t *state)
{
    int raw;
    if (adc_oneshot_read(pot_adc, POT_ADC_CHANNEL, &raw) != ESP_OK) {
        raw = 0;                        /* treated like a broken wire: default */
    }
    state->pot_ok = raw >= POT_RAW_MIN;
    if (raw > POT_RAW_MAX) {
        raw = POT_RAW_MAX;
    }
    state->near_enter_dbm = !state->pot_ok ? NEAR_ENTER_DEFAULT_DBM
        : NEAR_ENTER_LOW_DBM + (raw - POT_RAW_MIN) * (NEAR_ENTER_HIGH_DBM - NEAR_ENTER_LOW_DBM) /
                                   (POT_RAW_MAX - POT_RAW_MIN);
}

static void apply_observation(report_t *state, const observation_t *sample)
{
    const int enter_dbm = state->near_enter_dbm;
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
                         .near = sample->rssi >= enter_dbm};
        memcpy(match->mac, sample->mac, sizeof(match->mac));
    }
    if (!match) {
        ++state->table_full; /* Keep existing tags; expire before admitting more. */
        return;
    }
    match->rssi = sample->rssi;
    match->filtered_rssi += RSSI_FILTER_ALPHA * (sample->rssi - match->filtered_rssi);
    match->last_seen_us = sample->received_us;
    if (match->filtered_rssi >= enter_dbm) {
        match->near = true;
    } else if (match->filtered_rssi <= enter_dbm - NEAR_HYSTERESIS_DB) {
        match->near = false;
    }
    const int warning_dbm = enter_dbm - WARNING_MARGIN_DB;
    if (match->filtered_rssi >= warning_dbm) {
        match->warning = true;
    } else if (match->filtered_rssi <= warning_dbm - NEAR_HYSTERESIS_DB) {
        match->warning = false;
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
        read_threshold(&state); /* A turn of the pot applies from the next beacon. */
        /* Ignore an observation that sat in the queue beyond its lifetime. */
        if (received && now - sample.received_us < TAG_TIMEOUT_US) {
            apply_observation(&state, &sample);
        }

        bool any_active = false;
        bool any_near = false;
        bool any_warning = false;
        for (int i = 0; i < MAX_TAGS; ++i) {
            if (state.tags[i].active) {
                any_active = true;
                any_near |= state.tags[i].near;
                any_warning |= state.tags[i].warning;
            }
        }
        /* E-stop: all LEDs off (within one loop, <=100 ms) until reset. */
        const bool estop = estop_is_stopped();
        update_leds(any_active && !estop, any_near && !estop, any_warning && !estop);
        /* Publish every loop (<=100 ms) so the servo can detect a stalled publisher. */
        const near_status_t status = {.any_near = any_near, .published_us = now};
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
    pot_init();
    /* Core 1: away from Wi-Fi and MQTT on core 0. */
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(proximity_task, "proximity", 4096, NULL, priority,
                                            NULL, 1) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

void proximity_register_receiver(void)
{
    ESP_ERROR_CHECK(esp_now_register_recv_cb(receive_beacon));
}
