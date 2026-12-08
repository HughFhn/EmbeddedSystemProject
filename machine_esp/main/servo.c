#include "servo.h"

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "estop.h"
#include "proximity.h"
#include "rt_timing.h"

#define SERVO_GPIO GPIO_NUM_18
#define SERVO_FREQ_HZ 50                   /* standard hobby servo: 20 ms period */
#define SERVO_RES LEDC_TIMER_16_BIT        /* 0..65535 counts per period */
#define SERVO_MIN_US 500                   /* 0.5 ms pulse = 0 degrees */
#define SERVO_MAX_US 2500                  /* 2.5 ms pulse = 180 degrees */
#define SERVO_PWM_PERIOD_US (1000000 / SERVO_FREQ_HZ)
#define SERVO_MAX_ANGLE 180
#define SWEEP_STEP_DEG 5
#define SWEEP_PERIOD_MS 50
/* Proximity publishes every <=100 ms. Older status means the publisher has
 * stalled, so hold rather than trust an old "not near". */
#define NEAR_STALE_US 500000LL
/* After the last NEAR, keep holding this long. A NEAR tag that goes silent
 * (body shadowing, flat battery) expires after 3 s; without this the servo
 * would restart next to its wearer. */
#define NEAR_GRACE_US 5000000LL

static QueueHandle_t near_mailbox;
/* Last time any tag was NEAR. Starts a full grace period in the past so the
 * servo doesn't hold for 5 s after every boot. Only the servo task uses it. */
static int64_t last_near_us = -NEAR_GRACE_US;

/* Linear map: angle -> pulse width -> fraction of the 20 ms period at
 * SERVO_RES bits (LEDC_TIMER_n_BIT has the value n). */
static uint32_t angle_to_duty(int angle)
{
    uint32_t pulse_us = SERVO_MIN_US +
                        (uint32_t)angle * (SERVO_MAX_US - SERVO_MIN_US) / SERVO_MAX_ANGLE;
    return pulse_us * ((1u << SERVO_RES) - 1) / SERVO_PWM_PERIOD_US;
}

void servo_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = SERVO_RES,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = SERVO_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    const ledc_channel_config_t channel = {
        .gpio_num = SERVO_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        /* E-stop held at boot: send no pulses at all. The servo's position is
         * unknown, so driving it to 0 degrees would move it; with no pulses
         * a hobby servo goes limp instead. */
        .duty = estop_is_latched() ? 0 : angle_to_duty(0),
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

/* Writes nothing if the E-stop latched since must_hold() checked it. This
 * narrows the check-then-write race but cannot close it: the E-stop ISR may
 * run on the other core and latch between this check and the LEDC write.
 * The duty is computed first to keep that gap short. */
static void servo_set_angle(int angle)
{
    const uint32_t duty = angle_to_duty(angle);
    if (estop_is_latched()) {
        return;
    }
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
}

/* Holding means writing nothing: LEDC keeps the last pulse, so the servo
 * keeps its angle. */
static bool must_hold(void)
{
    if (estop_is_latched()) {
        return true;
    }
    near_status_t status;
    if (xQueuePeek(near_mailbox, &status, 0) != pdTRUE) {
        return true; /* Nothing published yet. */
    }
    const int64_t now = esp_timer_get_time();
    if (now - status.published_us > NEAR_STALE_US) {
        return true; /* Fail safe: proximity has stopped publishing. */
    }
    if (status.any_near) {
        last_near_us = now;
        return true;
    }
    return now - last_near_us < NEAR_GRACE_US;
}

static void servo_task(void *arg)
{
    (void)arg;
    int angle = 0;
    int step = SWEEP_STEP_DEG;
    const TickType_t period = pdMS_TO_TICKS(SWEEP_PERIOD_MS);
    TickType_t last_release = xTaskGetTickCount();
    for (;;) {
        /* Fixed 50 ms release. On an overrun, skip the missed releases rather
         * than stepping in a burst. */
        if (xTaskDelayUntil(&last_release, period) == pdFALSE) {
            last_release = xTaskGetTickCount();
        }
        rt_timing_servo_release(SWEEP_PERIOD_MS * 1000);
        const bool hold = must_hold();
        rt_timing_servo_decision(hold);
        if (!hold) {
            /* No need to track whether the write was skipped: a skip means the
             * E-stop latched, and nothing moves the servo again until reboot. */
            angle += step;
            servo_set_angle(angle);
            if (angle >= SERVO_MAX_ANGLE || angle <= 0) {
                step = -step; /* Reverse at each end. Angle and direction survive a hold. */
            }
        }
        rt_timing_servo_done();
    }
}

void servo_start(QueueHandle_t near_status_mailbox, UBaseType_t priority)
{
    near_mailbox = near_status_mailbox;
    ESP_ERROR_CHECK(xTaskCreate(servo_task, "servo", 3072, NULL, priority, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}
