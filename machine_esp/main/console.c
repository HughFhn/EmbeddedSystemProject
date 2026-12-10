#include "console.h"

#include <inttypes.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/task.h"
#include "estop.h"
#include "proximity.h"

/* Stack margins are reported at most this often. The first report is one
 * full period after the console starts, by which time app_main has long
 * finished creating every task. */
#define STACK_REPORT_PERIOD_MS 10000

static QueueHandle_t reports;

/* Log each task's minimum-ever free stack. In ESP-IDF's FreeRTOS port,
 * uxTaskGetStackHighWaterMark() returns bytes, not words, matching the byte
 * stack sizes passed to xTaskCreate. Tasks are looked up by the names given
 * to xTaskCreate; the lookup is slow but runs only here, every 10 s. Only the
 * console calls this, so the formatted logging stays out of the control tasks. */
static void report_stack_margins(void)
{
    const struct {
        const char *name;
        TaskHandle_t handle;
    } tasks[] = {
        {"safety", xTaskGetHandle("safety")},
        {"servo", xTaskGetHandle("servo")},
        {"proximity", xTaskGetHandle("proximity")},
        {"console", xTaskGetCurrentTaskHandle()},
    };
    for (size_t i = 0; i < sizeof tasks / sizeof tasks[0]; ++i) {
        /* A NULL handle would report the calling task's stack instead. */
        if (tasks[i].handle == NULL) {
            ESP_LOGW("machine", "stack task=%s not started", tasks[i].name);
            continue;
        }
        ESP_LOGI("machine", "stack task=%s min_free=%u bytes", tasks[i].name,
                 (unsigned)uxTaskGetStackHighWaterMark(tasks[i].handle));
    }
}

static void console_task(void *arg)
{
    (void)arg;
    report_t report;
    const TickType_t stack_period = pdMS_TO_TICKS(STACK_REPORT_PERIOD_MS);
    TickType_t last_stack_report = xTaskGetTickCount();
    for (;;) {
        if (xQueueReceive(reports, &report, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        /* Piggybacks on the ~1 s report, so it pauses if proximity stalls. */
        if (xTaskGetTickCount() - last_stack_report >= stack_period) {
            last_stack_report = xTaskGetTickCount();
            report_stack_margins();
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
        ESP_LOGI("machine", "active_tags=%d/%d near_at=%d dBm (%s) rx_dropped=%" PRIu32
                 " table_full=%" PRIu32 " estop=%s",
                 count, MAX_TAGS, report.near_enter_dbm,
                 report.pot_ok ? "pot" : "default, pot fault",
                 report.rx_dropped, report.table_full,
                 estop_is_stopped() ? "STOPPED" : "OK");
    }
}

void console_start(QueueHandle_t report_mailbox, UBaseType_t priority)
{
    reports = report_mailbox;
    ESP_ERROR_CHECK(xTaskCreate(console_task, "console", 4096, NULL, priority, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
}
