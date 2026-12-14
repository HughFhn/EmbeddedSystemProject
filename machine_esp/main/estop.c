#include "estop.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define ESTOP_GPIO GPIO_NUM_4
#define RESET_GPIO GPIO_NUM_25
#define RESET_POLL_MS 50              /* human button: polling is enough, no ISR */

static const char *TAG = "estop";
static SemaphoreHandle_t estop_sem;   /* Binary semaphore: ISR -> safety task. */
static atomic_bool stopped;           /* Set by the E-stop ISR, cleared by reset. */

/* Runs on the falling edge of the E-stop input (press pulls it to GND).
 * Stop here, at interrupt time, so every reader sees it as soon as the ISR
 * runs. The semaphore only wakes the safety task to log. */
static void estop_isr(void *arg)
{
    (void)arg;
    atomic_store(&stopped, true); /* Plain store: safe in an ISR. */
    BaseType_t higher_prio_woken = pdFALSE;
    xSemaphoreGiveFromISR(estop_sem, &higher_prio_woken);
    portYIELD_FROM_ISR(higher_prio_woken);
}

/* Logs an E-stop outside interrupt context and polls the reset button. */
static void safety_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(estop_sem, pdMS_TO_TICKS(RESET_POLL_MS)) == pdTRUE) {
            ESP_LOGW(TAG, "E-STOP pressed: servo stopped, LEDs off (press reset)");
        }
        /* Reset is ignored while the E-stop button is still held down. */
        if (atomic_load(&stopped) && gpio_get_level(RESET_GPIO) == 0 &&
            gpio_get_level(ESTOP_GPIO) == 1) {
            atomic_store(&stopped, false);
            ESP_LOGI(TAG, "Reset: running");
        }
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
    /* Attach the handler before enabling the edge. Flag 0, not
     * ESP_INTR_FLAG_IRAM: deferred while the flash cache is disabled. */
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ESTOP_GPIO, estop_isr, NULL));
    ESP_ERROR_CHECK(gpio_set_intr_type(ESTOP_GPIO, GPIO_INTR_NEGEDGE)); /* press = 1 -> 0 */
    ESP_ERROR_CHECK(gpio_intr_enable(ESTOP_GPIO));
    /* A button already held at boot gives no falling edge. Read the level
     * after enabling the edge, so a press in between is caught by one or
     * the other. */
    if (gpio_get_level(ESTOP_GPIO) == 0) {
        atomic_store(&stopped, true);
    }
}

void estop_start(UBaseType_t priority)
{
    /* Core 1: away from Wi-Fi and MQTT on core 0. */
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(safety_task, "safety", 3072, NULL, priority, NULL, 1)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

bool estop_is_stopped(void)
{
    return atomic_load(&stopped);
}
