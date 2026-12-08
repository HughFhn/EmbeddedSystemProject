// CS4447 safety presence detector: servo sweep + E-stop (ESP-IDF + FreeRTOS)
#include <stdio.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/ledc.h"
#include "driver/gpio.h"

// ---------- Pin and PWM settings ----------
#define SERVO_GPIO      18                  // servo signal (PWM) pin
#define ESTOP_GPIO      4                   // E-stop button pin (other leg to GND)

#define SERVO_FREQ_HZ   50                  // standard hobby servo: 50 Hz = 20 ms period
#define SERVO_RES       LEDC_TIMER_16_BIT   // 16-bit duty: 0..65535 counts per period
#define SERVO_MIN_US    500                 // 0.5 ms pulse = 0 degrees
#define SERVO_MAX_US    2500                // 2.5 ms pulse = 180 degrees
#define PERIOD_US       (1000000 / SERVO_FREQ_HZ)   // 20000 us

// ---------- Shared state ----------
static SemaphoreHandle_t estop_sem;         // binary semaphore: ISR -> safety task
static volatile bool stopped = false;       // latched stop flag; volatile because
                                            // two tasks read/write it

// Convert an angle (0-180) to an LEDC duty value (counts out of 2^16).
static uint32_t angle_to_duty(int angle)
{
    // Linear map: angle -> pulse width in microseconds
    uint32_t pulse_us = SERVO_MIN_US + (uint32_t)angle * (SERVO_MAX_US - SERVO_MIN_US) / 180;
    // Pulse width as a fraction of the 20 ms period, scaled to 16 bits
    return pulse_us * ((1 << 16) - 1) / PERIOD_US;
}

// Set up the LEDC peripheral to output the servo PWM on GPIO18.
static void servo_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode      = LEDC_LOW_SPEED_MODE, // only mode available on all ESP32 variants
        .duty_resolution = SERVO_RES,
        .timer_num       = LEDC_TIMER_0,
        .freq_hz         = SERVO_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,       // let the driver pick the source clock
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t channel = {
        .gpio_num   = SERVO_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .timer_sel  = LEDC_TIMER_0,             // channel 0 is clocked by timer 0
        .duty       = angle_to_duty(0),         // start at 0 degrees
        .hpoint     = 0,                        // pulse starts at the beginning of each period
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

// Move the servo to an angle by updating the PWM duty.
static void servo_set_angle(int angle)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, angle_to_duty(angle));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0); // latch the new duty
}

// ---------- E-stop ISR ----------
// Runs on the falling edge of GPIO4 (button pressed pulls it to GND).
// Keep it minimal: just wake the safety task.
static void IRAM_ATTR estop_isr(void *arg)
{
    BaseType_t higher_prio_woken = pdFALSE;
    xSemaphoreGiveFromISR(estop_sem, &higher_prio_woken);
    // If the safety task (higher priority) was unblocked, switch to it
    // immediately when the ISR returns, instead of at the next tick.
    portYIELD_FROM_ISR(higher_prio_woken);
}

// Configure GPIO4 as input with pull-up and a falling-edge interrupt.
static void estop_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << ESTOP_GPIO,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,   // idle = 1, pressed = 0
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,    // interrupt on 1 -> 0 (press)
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));       // per-pin ISR dispatcher
    ESP_ERROR_CHECK(gpio_isr_handler_add(ESTOP_GPIO, estop_isr, NULL));
}

// ---------- Tasks ----------
// High-priority safety task: blocks until the ISR gives the semaphore,
// then latches the stop flag. Nothing clears it (reset to recover).
static void safety_task(void *arg)
{
    while (1) {
        if (xSemaphoreTake(estop_sem, portMAX_DELAY) == pdTRUE) {
            if (!stopped) {
                stopped = true;
                printf("E-STOP pressed: servo stopped (latched)\n");
            }
        }
    }
}

// Servo task: sweeps 0 -> 180 -> 0 degrees, holding still once stopped.
static void servo_task(void *arg)
{
    int angle = 0;
    int step = 5;                             // degrees per update
    while (1) {
        if (!stopped) {
            angle += step;
            if (angle >= 180 || angle <= 0) {
                step = -step;                 // reverse at each end
            }
            servo_set_angle(angle);
        }
        // When stopped we skip the update, so the PWM keeps the last
        // angle and the servo holds position.
        vTaskDelay(pdMS_TO_TICKS(50));        // 50 ms per step; also yields the CPU
    }
}

void app_main(void)
{
    estop_sem = xSemaphoreCreateBinary();     // created empty (taken)
    servo_init();
    estop_init();

    // Safety task gets the higher priority so it pre-empts the servo task.
    xTaskCreate(safety_task, "safety", 2048, NULL, 10, NULL);
    xTaskCreate(servo_task,  "servo",  2048, NULL, 5,  NULL);
}
