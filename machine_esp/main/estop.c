#include "estop.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define ESTOP_GPIO GPIO_NUM_4
#define RESET_GPIO GPIO_NUM_25        /* reset button to GND (internal pull-up) */
#define RESET_POLL_MS 50              /* human button: polling is enough, no ISR */

static const char *TAG = "estop";
static SemaphoreHandle_t estop_sem;   /* Binary semaphore: ISR -> safety task. */
static atomic_bool latched;           /* Set by the ISR; cleared only by the safety task on reset. */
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
    atomic_store(&latched, true); /* Plain store: safe in an ISR. */
    BaseType_t higher_prio_woken = pdFALSE;
    xSemaphoreGiveFromISR(estop_sem, &higher_prio_woken);
    /* Switch straight to the safety task when the ISR returns. */
    portYIELD_FROM_ISR(higher_prio_woken);
}

/* Clear the latch, never while the E-stop is held. Clear first, then check
 * the button again: a press from here on latches in the ISR, and one made
 * just before is still held down, so the second check re-latches it. */
static bool try_reset(void)
{
    if (gpio_get_level(ESTOP_GPIO) == 0) {
        ESP_LOGW(TAG, "Reset ignored: release the E-stop first");
        return false;
    }
    atomic_store(&latched, false);
    if (gpio_get_level(ESTOP_GPIO) == 0) {
        atomic_store(&latched, true);
        return false;
    }
    ESP_LOGI(TAG, "E-stop reset: servo may move");
    return true;
}

/* The ISR latches; this task logs a press outside interrupt context and
 * polls the reset button. A button held at boot was logged by estop_init. */
static void safety_task(void *arg)
{
    (void)arg;
    bool reported = held_at_boot;
    bool reset_was_down = true;   /* a reset button held at boot must be released first */
    for (;;) {
        /* Wakes at once on a press, otherwise every RESET_POLL_MS. A stale give
         * (bounce) after a reset finds the latch clear and logs nothing. */
        if (xSemaphoreTake(estop_sem, pdMS_TO_TICKS(RESET_POLL_MS)) == pdTRUE &&
            !reported && atomic_load(&latched)) {
            reported = true;
            ESP_LOGW(TAG, "E-STOP pressed: servo holding (press reset to clear)");
        }
        /* Act on a new press only, so a stuck reset button can't clear the
         * next E-stop. Bounce gives more edges, but the latch is already clear. */
        const bool reset_down = gpio_get_level(RESET_GPIO) == 0;
        if (reset_down && !reset_was_down && atomic_load(&latched) && try_reset()) {
            reported = false;
        }
        reset_was_down = reset_down;
    }
}

void estop_init(void)
{
    estop_sem = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(estop_sem ? ESP_OK : ESP_ERR_NO_MEM);
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << ESTOP_GPIO) | (1ULL << RESET_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,     /* idle = 1, pressed = 0 */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,       /* E-stop's enabled below; reset is polled */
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
        ESP_LOGW(TAG, "E-STOP held at boot: servo output disabled (release, then press reset)");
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
