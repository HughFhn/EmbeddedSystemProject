#include "estop.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rt_timing.h"

#define ESTOP_GPIO GPIO_NUM_4

static const char *TAG = "estop";
static SemaphoreHandle_t estop_sem;   /* Binary semaphore: ISR -> safety task. */
static atomic_bool latched;           /* Set once, never cleared (reboot to recover). */
static bool held_at_boot;             /* Written in estop_init before the safety task exists. */

/* Runs on the falling edge of GPIO4 (press pulls it to GND).
 * Latch here, at interrupt time, so every reader sees the stop as soon as
 * the ISR runs, not when the safety task is next scheduled (or, during
 * startup, created). The semaphore only wakes the safety task to log.
 * Bounce stores true again and gives the semaphore again; both are
 * harmless, so no debounce is needed. */
static void estop_isr(void *arg)
{
    (void)arg;
    rt_timing_estop_isr();
    atomic_store(&latched, true); /* Plain store: safe in an ISR. */
    BaseType_t higher_prio_woken = pdFALSE;
    xSemaphoreGiveFromISR(estop_sem, &higher_prio_woken);
    /* Switch straight to the safety task when the ISR returns. */
    portYIELD_FROM_ISR(higher_prio_woken);
}

/* The ISR has already latched; this task only logs, once, outside
 * interrupt context. A button held at boot was logged by estop_init. */
static void safety_task(void *arg)
{
    (void)arg;
    bool reported = held_at_boot;
    for (;;) {
        if (xSemaphoreTake(estop_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (!reported) {
            reported = true;
            ESP_LOGW(TAG, "E-STOP pressed: servo holding (latched until reboot)");
        }
    }
}

void estop_init(void)
{
    estop_sem = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(estop_sem ? ESP_OK : ESP_ERR_NO_MEM);
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << ESTOP_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,     /* idle = 1, pressed = 0 */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,       /* enabled below, once the handler exists */
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    /* Attach the handler before enabling the edge, so no edge is serviced
     * without it. A press from here on latches in the ISR immediately; the
     * semaphore keeps it for the safety task's log line until that task starts. */
    /* Flag 0, not ESP_INTR_FLAG_IRAM: the interrupt is deferred while the
     * flash cache is disabled (see the README's known limits). */
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ESTOP_GPIO, estop_isr, NULL));
    ESP_ERROR_CHECK(gpio_set_intr_type(ESTOP_GPIO, GPIO_INTR_NEGEDGE)); /* press = 1 -> 0 */
    ESP_ERROR_CHECK(gpio_intr_enable(ESTOP_GPIO));
    /* Check the level only after the edge is armed: a button already held
     * produces no edge, and a press from here on is caught by the ISR.
     * The ISR may also have latched by now; storing true twice is harmless. */
    if (gpio_get_level(ESTOP_GPIO) == 0) {
        atomic_store(&latched, true);
        held_at_boot = true;
        ESP_LOGW(TAG, "E-STOP held at boot: servo output disabled (latched until reboot)");
    }
}

void estop_start(UBaseType_t priority)
{
    ESP_ERROR_CHECK(xTaskCreate(safety_task, "safety", 3072, NULL, priority, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}

bool estop_is_latched(void)
{
    return atomic_load(&latched);
}
