#include "rt_timing.h"

#if CONFIG_RT_TIMING

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* FireBeetle D2, D3 and MOSI. Check they are free on the board. */
#define PIN_SERVO_TICK 25 /* Toggles at each servo release. */
#define PIN_SERVO_HOLD 26 /* The servo's hold decision. */
#define PIN_ESTOP_ISR  23 /* High from the E-stop ISR on. */

static const char *TAG = "rt_timing";

typedef struct {
    uint32_t n;
    int64_t min, max, sum; /* us */
} stat_t;

typedef enum {
    ST_SERVO_PERIOD,   /* release -> next release */
    ST_SERVO_RESPONSE, /* release -> end of its work */
    ST_PROX_RESPONSE,  /* proximity wake -> status published */
    ST_NEAR_TO_HOLD,   /* NEAR published -> first held release */
    ST_ESTOP_TO_HOLD,  /* E-stop ISR -> next servo decision */
    ST_GRACE,          /* NEAR cleared -> servo moves */
    ST_EXPIRY,         /* last beacon -> tag expired */
    ST_COUNT
} stat_id_t;

static const char *const stat_names[ST_COUNT] = {
    "servo_period", "servo_response", "prox_response", "near_to_hold",
    "estop_to_hold", "grace", "expiry",
};
static const char *const window_names[2] = {"base", "load"}; /* load off / on */

/* Guarded by lock: written by the servo task, proximity task and E-stop ISR,
 * read by the console task. */
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static stat_t stats[2][ST_COUNT];
static uint32_t missed_releases[2];
static int64_t release_us; /* 0 until the first release */
static bool prev_hold;
static bool estop_pending, near_rise_pending, near_fall_pending;
static int64_t estop_us, near_rise_us, near_fall_us;

/* Single-owner state, no lock. */
static int tick_level;      /* servo task */
static int64_t prox_wake_us; /* proximity task */
static bool prev_any_near;  /* proximity task */

static atomic_bool load_on;

static void add_locked(stat_id_t id, int64_t us)
{
    stat_t *s = &stats[atomic_load(&load_on)][id];
    if (s->n == 0 || us < s->min) {
        s->min = us;
    }
    if (s->n == 0 || us > s->max) {
        s->max = us;
    }
    s->sum += us;
    ++s->n;
}

static void add(stat_id_t id, int64_t us)
{
    portENTER_CRITICAL(&lock);
    add_locked(id, us);
    portEXIT_CRITICAL(&lock);
}

void rt_timing_init(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_SERVO_TICK) | (1ULL << PIN_SERVO_HOLD) | (1ULL << PIN_ESTOP_ISR),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_set_level(PIN_SERVO_TICK, 0));
    ESP_ERROR_CHECK(gpio_set_level(PIN_SERVO_HOLD, 0));
    ESP_ERROR_CHECK(gpio_set_level(PIN_ESTOP_ISR, 0));
    ESP_ERROR_CHECK(gpio_config(&io));
}

void rt_timing_servo_release(uint32_t period_us)
{
    const int64_t now = esp_timer_get_time();
    tick_level = !tick_level;
    gpio_set_level(PIN_SERVO_TICK, tick_level);
    portENTER_CRITICAL(&lock);
    if (release_us != 0) {
        add_locked(ST_SERVO_PERIOD, now - release_us);
        if (now - release_us > (int64_t)period_us * 3 / 2) {
            ++missed_releases[atomic_load(&load_on)];
        }
    }
    release_us = now;
    portEXIT_CRITICAL(&lock);
}

void rt_timing_servo_decision(bool hold)
{
    const int64_t now = esp_timer_get_time();
    gpio_set_level(PIN_SERVO_HOLD, hold);
    portENTER_CRITICAL(&lock);
    /* Needs hold: the ISR can fire after must_hold() returned false but before
     * this call, and that decision must not count as the E-stop's hold. */
    if (estop_pending && hold) {
        add_locked(ST_ESTOP_TO_HOLD, now - estop_us);
        estop_pending = false;
    }
    if (near_rise_pending) {
        if (hold && !prev_hold) { /* Already holding (grace): nothing to time. */
            add_locked(ST_NEAR_TO_HOLD, now - near_rise_us);
        }
        near_rise_pending = false;
    }
    if (!hold && prev_hold && near_fall_pending) {
        add_locked(ST_GRACE, now - near_fall_us);
        near_fall_pending = false;
    }
    prev_hold = hold;
    portEXIT_CRITICAL(&lock);
}

void rt_timing_servo_done(void)
{
    add(ST_SERVO_RESPONSE, esp_timer_get_time() - release_us);
}

void rt_timing_estop_isr(void)
{
    const int64_t now = esp_timer_get_time();
    gpio_set_level(PIN_ESTOP_ISR, 1);
    portENTER_CRITICAL_ISR(&lock);
    if (!estop_pending) { /* First edge only; bounce adds nothing. */
        estop_us = now;
        estop_pending = true;
    }
    portEXIT_CRITICAL_ISR(&lock);
}

void rt_timing_proximity_wake(void)
{
    prox_wake_us = esp_timer_get_time();
}

void rt_timing_tag_expired(int64_t age_us)
{
    add(ST_EXPIRY, age_us);
}

void rt_timing_proximity_done(bool any_near)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    add_locked(ST_PROX_RESPONSE, now - prox_wake_us);
    if (any_near && !prev_any_near) {
        near_rise_us = now;
        near_rise_pending = true;
        near_fall_pending = false;
    } else if (!any_near && prev_any_near) {
        near_fall_us = now;
        near_fall_pending = true;
    }
    portEXIT_CRITICAL(&lock);
    prev_any_near = any_near;
}

void rt_timing_report(void)
{
    stat_t snap[2][ST_COUNT];
    uint32_t missed[2];
    portENTER_CRITICAL(&lock);
    memcpy(snap, stats, sizeof snap);
    memcpy(missed, missed_releases, sizeof missed);
    portEXIT_CRITICAL(&lock);

    /* Parsed by sim/machine_wokwi/tools/timing_report.py. */
    for (int w = 0; w < 2; ++w) {
        ESP_LOGI(TAG, "RT win=%s stat=missed_releases n=%" PRIu32, window_names[w], missed[w]);
        for (int i = 0; i < ST_COUNT; ++i) {
            const stat_t *s = &snap[w][i];
            if (s->n > 0) {
                ESP_LOGI(TAG, "RT win=%s stat=%s n=%" PRIu32 " min=%" PRId64 " mean=%" PRId64 " max=%" PRId64 " us",
                         window_names[w], stat_names[i], s->n, s->min, s->sum / s->n, s->max);
            }
        }
    }
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS
    static char buf[1536]; /* Too large for the console stack; only the console calls this. */
    vTaskGetRunTimeStats(buf);
    printf("RT runtime stats since boot (task, run time us, %% of total):\n%s", buf);
#endif
}

#if CONFIG_RT_TIMING_LOAD

#define LOAD_WINDOW_US ((int64_t)CONFIG_RT_TIMING_LOAD_WINDOW_S * 1000000)

/* Alternating OFF/ON windows from boot, OFF first. When ON: burn 9 ms, log every
 * 5th burn, yield one tick so the idle task (watchdog) still runs. One task per
 * core, so neither core is left free. */
static void load_task(void *arg)
{
    const int core = (int)(intptr_t)arg;
    uint32_t burns = 0;
    for (;;) {
        const int64_t now = esp_timer_get_time();
        const bool on = (now / LOAD_WINDOW_US) % 2 == 1;
        if (core == 0 && on != atomic_load(&load_on)) {
            atomic_store(&load_on, on);
            ESP_LOGW(TAG, "load %s", on ? "ON" : "OFF");
        }
        if (!on) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        while (esp_timer_get_time() - now < 9000) {
        }
        if (++burns % 5 == 0) {
            ESP_LOGI(TAG, "load core=%d burns=%" PRIu32, core, burns);
        }
        vTaskDelay(1);
    }
}

void rt_timing_load_start(unsigned priority)
{
    ESP_LOGW(TAG, "load OFF");
    for (int core = 0; core < portNUM_PROCESSORS; ++core) {
        ESP_ERROR_CHECK(xTaskCreatePinnedToCore(load_task, core ? "load1" : "load0", 3072,
                                                (void *)(intptr_t)core, priority, NULL, core) == pdPASS
                        ? ESP_OK : ESP_ERR_NO_MEM);
    }
}

#else

void rt_timing_load_start(unsigned priority)
{
    (void)priority;
}

#endif /* CONFIG_RT_TIMING_LOAD */

#endif /* CONFIG_RT_TIMING */
