#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_system.h"
#include "console.h"
#include "estop.h"
#include "machine_status.h"
#include "mqtt_link.h"
#include "proximity.h"
#include "proximity_radio.h"
#include "servo.h"

#define RX_QUEUE_DEPTH 64

/* Application task priorities (higher number = higher priority). All sit
 * below the SDK Wi-Fi task that runs the ESP-NOW receive callback.
 *  safety    5  E-stop handling never waits behind other application tasks.
 *               (Dual core, unpinned: priority picks who gets a core; it does
 *               not stop lower tasks running on the other core.)
 *  servo     4  The actuator output, released every 50 ms.
 *  proximity 3  Feeds the servo; beacons only arrive every 250-300 ms.
 *  mqtt      2  Uptime reporting and host commands; pinned to core 0 with
 *               the Wi-Fi stack. Below every control task.
 *  console   1  Logging must never delay control. */
#define SAFETY_PRIORITY 5
#define SERVO_PRIORITY 4
#define PROXIMITY_PRIORITY 3
#define MQTT_PRIORITY 2
#define CONSOLE_PRIORITY 1

/* Readable names for the boot log; the numeric value is logged too, so an
 * unlisted or future reason is still identifiable. */
static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:    return "power-on";
    case ESP_RST_EXT:        return "external pin";
    case ESP_RST_SW:         return "software (esp_restart)";
    case ESP_RST_PANIC:      return "panic";
    case ESP_RST_INT_WDT:    return "interrupt watchdog";
    case ESP_RST_TASK_WDT:   return "task watchdog";
    case ESP_RST_WDT:        return "other watchdog";
    case ESP_RST_DEEPSLEEP:  return "deep sleep wake";
    case ESP_RST_BROWNOUT:   return "brownout";
    case ESP_RST_SDIO:       return "SDIO";
    case ESP_RST_USB:        return "USB";
    case ESP_RST_JTAG:       return "JTAG";
    case ESP_RST_EFUSE:      return "eFuse error";
    case ESP_RST_PWR_GLITCH: return "power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lockup";
    default:                 return "unknown";
    }
}

void app_main(void)
{
    /* 1. E-stop first: its interrupt is armed and a held button latches
     *    before the servo output exists, so a held E-stop never moves it. */
    estop_init();

    /* 2. Why did we boot? Servo current can brown out the 5 V rail, and a panic
     * or watchdog reset should be visible, not look like power-on. Logged
     * after estop_init() so the UART write doesn't delay arming the E-stop. */
    const esp_reset_reason_t reason = esp_reset_reason();
    ESP_LOGI("machine", "reset reason=%d (%s)", (int)reason, reset_reason_name(reason));

    /* 3. Outputs to their defined start state. */
    proximity_leds_init();
    servo_init();

    /* 4. All queues before any producer or consumer exists. */
    QueueHandle_t observations = xQueueCreate(RX_QUEUE_DEPTH, sizeof(observation_t));
    QueueHandle_t reports = xQueueCreate(1, sizeof(report_t));
    /* Static: the servo and MQTT tasks keep a pointer to it. */
    static servo_io_t servo_io;
    servo_io.near_status = xQueueCreate(1, sizeof(near_status_t));
    servo_io.commands = xQueueCreate(4, sizeof(machine_cmd_t));    /* host -> servo */
    servo_io.replies = xQueueCreate(4, sizeof(cmd_reply_t));       /* servo -> host */
    servo_io.status = xQueueCreate(1, sizeof(machine_status_t));   /* uptime timers */
    servo_io.events = xQueueCreate(16, sizeof(machine_event_t));   /* stop/resume */
    ESP_ERROR_CHECK(observations && reports && servo_io.near_status && servo_io.commands &&
                    servo_io.replies && servo_io.status && servo_io.events
                    ? ESP_OK : ESP_ERR_NO_MEM);

    /* 5. Tasks. A press since step 1 is already latched by the ISR; the
     *    safety task only logs it. */
    servo_start(&servo_io, SERVO_PRIORITY);
    proximity_start(observations, reports, servo_io.near_status, PROXIMITY_PRIORITY);
    console_start(reports, CONSOLE_PRIORITY);
    estop_start(SAFETY_PRIORITY);

    /* 6. Radio last: the receive callback feeds an existing queue and task. */
    proximity_radio_init();
    proximity_register_receiver();
    ESP_LOGI("machine", "Listening for up to %d tags on channel %d", MAX_TAGS, PROXIMITY_CHANNEL);

    /* 7. Optional uptime reporting: Wi-Fi joins on the same channel. */
    mqtt_link_start(&servo_io, MQTT_PRIORITY);
}
