#include "servo.h"

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "estop.h"
#include "machine_status.h"
#include "proximity.h"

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

static const servo_io_t *io;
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
        .duty = angle_to_duty(0),
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

/* Writes nothing if the E-stop was pressed since must_hold() checked it. This
 * narrows the check-then-write race but cannot close it: the E-stop ISR may
 * run on the other core between this check and the LEDC write.
 * The duty is computed first to keep that gap short. */
static void servo_set_angle(int angle)
{
    const uint32_t duty = angle_to_duty(angle);
    if (estop_is_stopped()) {
        return;
    }
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
}

/* Returns why the servo must hold, or CAUSE_NONE if it may move. Checked
 * most serious first. Holding means writing nothing: LEDC keeps the last
 * pulse, so the servo keeps its angle. */
static stop_cause_t hold_cause(bool remote_stop)
{
    if (estop_is_stopped()) {
        return CAUSE_ESTOP;
    }
    if (remote_stop) {
        return CAUSE_REMOTE;
    }
    near_status_t status;
    if (xQueuePeek(io->near_status, &status, 0) != pdTRUE) {
        return CAUSE_STALE; /* Nothing published yet. */
    }
    int64_t now = esp_timer_get_time();
    if (now - status.published_us > NEAR_STALE_US) {
        return CAUSE_STALE; /* Fail safe: proximity has stopped publishing. */
    }
    if (status.any_near) {
        last_near_us = now;
        return CAUSE_NEAR;
    }
    if (now - last_near_us < NEAR_GRACE_US) {
        return CAUSE_NEAR; /* Still in the 5 s grace period. */
    }
    return CAUSE_NONE;
}

/* Reads host commands without waiting. STOP sets the remote stop, RESUME
 * clears it. RESUME clears nothing else: an E-stop or NEAR tag still holds
 * the servo through hold_cause(). */
static void read_commands(bool *remote_stop)
{
    machine_cmd_t cmd;
    while (xQueueReceive(io->commands, &cmd, 0) == pdTRUE) {
        if (cmd == CMD_STOP) {
            *remote_stop = true;
        } else {
            *remote_stop = false;
        }
    }
}

/* Called every cycle. Acts only when the machine goes from running to
 * stopped or back: pauses or restarts the movement timer and queues one
 * event. A new cause while already stopped only updates st->cause. */
static void update_state(machine_status_t *st, stop_cause_t cause)
{
    bool was_running = (st->cause == CAUSE_NONE);
    bool running = (cause == CAUSE_NONE);
    int64_t now = esp_timer_get_time();
    machine_event_t ev = {.at_us = now};

    if (was_running && !running) {           /* just stopped */
        st->moved_us += now - st->since_us;  /* pause the movement timer */
        st->stops++;
        st->last_stop_us = now;
        ev.resume = false;
        ev.cause = cause;
        xQueueSend(io->events, &ev, 0);      /* never waits; dropped if full */
    } else if (!was_running && running) {    /* just resumed */
        st->since_us = now;                  /* restart the movement timer */
        ev.resume = true;
        ev.cause = st->cause;                /* the stop that just ended */
        xQueueSend(io->events, &ev, 0);
    }
    st->cause = cause;
}

static void servo_task(void *arg)
{
    (void)arg;
    int angle = 0;
    int step = SWEEP_STEP_DEG;
    bool remote_stop = false;
    /* Starts stopped (STALE) until proximity first publishes. */
    machine_status_t st = {.cause = CAUSE_STALE};
    const TickType_t period = pdMS_TO_TICKS(SWEEP_PERIOD_MS);
    TickType_t last_release = xTaskGetTickCount();
    for (;;) {
        /* Fixed 50 ms release. On an overrun, skip the missed releases rather
         * than stepping in a burst. */
        if (xTaskDelayUntil(&last_release, period) == pdFALSE) {
            last_release = xTaskGetTickCount();
        }
        read_commands(&remote_stop);
        const stop_cause_t cause = hold_cause(remote_stop);
        if (cause == CAUSE_NONE) {
            /* A skipped write (E-stop pressed) still advances the angle, so
             * after a reset the next write is at most one extra step on. */
            angle += step;
            servo_set_angle(angle);
            if (angle >= SERVO_MAX_ANGLE || angle <= 0) {
                step = -step; /* Reverse at each end. Angle and direction survive a hold. */
            }
        }
        update_state(&st, cause);
        xQueueOverwrite(io->status, &st);
    }
}

void servo_start(const servo_io_t *servo_io, UBaseType_t priority)
{
    io = servo_io;
    /* Core 1: away from Wi-Fi and MQTT on core 0. */
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(servo_task, "servo", 3072, NULL, priority, NULL, 1)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
