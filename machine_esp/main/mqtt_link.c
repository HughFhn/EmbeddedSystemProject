/*
 * Wi-Fi + MQTT uptime reporting (follows the L16 lab pattern).
 *
 *   mqtt task (core 0, low priority)
 *     - every 1 s: peek the servo's status mailbox, publish <root>/status
 *     - drains stop/resume events into a 64-entry ring (kept while offline),
 *       publishes them on <root>/event once connected
 *     - drains command replies, publishes them on <root>/cmd/ack
 *   MQTT event handler: "STOP" / "RESUME" on <root>/cmd -> servo command queue
 *   <root>/online: retained "1", last will "0"
 *
 * Nothing here can delay a stop: every queue operation towards the control
 * tasks is non-blocking, and this all runs on core 0 below them.
 */
#include "mqtt_link.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "machine_status.h"
#include "proximity_radio.h"
#if CONFIG_MACHINE_MQTT_ENABLE
#include "mqtt_client.h"
#endif

#define ROOT CONFIG_MACHINE_TOPIC_ROOT
#define STATUS_PERIOD_MS 1000
#define LOOP_PERIOD_MS 250
#define RING_SIZE 64                 /* stop/resume events held while offline */
#define EVENTS_PER_LOOP 8            /* replay rate limit after a reconnect */
#define BACKOFF_MIN_MS 500
#define BACKOFF_MAX_MS 30000

static const char *TAG = "mqtt";

#if CONFIG_MACHINE_MQTT_ENABLE

static const servo_io_t *io;
static esp_mqtt_client_handle_t client;
static atomic_bool mqtt_up;
static esp_timer_handle_t retry_timer;
static uint32_t backoff_ms = BACKOFF_MIN_MS;

/* ---- Wi-Fi: event driven, retries from a one-shot timer (never block the event loop) ---- */

static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_STA_CONNECTED) {
        /* Belt and braces: the country setting already limits scans to the
         * ESP-NOW channel, so this should never trigger. */
        const wifi_event_sta_connected_t *c = data;
        if (c->channel != PROXIMITY_CHANNEL) {
            ESP_LOGE(TAG, "AP on channel %d, tags on %d: disconnecting", c->channel,
                     PROXIMITY_CHANNEL);
            esp_wifi_disconnect();
        }
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        /* Backoff 0.5, 1, 2 ... 30 s with +/-25% jitter. */
        const uint32_t wait = backoff_ms * 3 / 4 + esp_random() % (backoff_ms / 2 + 1);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), retry in %lu ms", d->reason,
                 (unsigned long)wait);
        esp_timer_start_once(retry_timer, (uint64_t)wait * 1000);
        if (backoff_ms < BACKOFF_MAX_MS) {
            backoff_ms *= 2;
        }
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    const ip_event_got_ip_t *e = data;
    ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&e->ip_info.ip));
    backoff_ms = BACKOFF_MIN_MS;
}

static void wifi_connect(void)
{
    /* The radio is already started by proximity_radio_init(). Restrict it to
     * the ESP-NOW channel: scans then never leave the tags' channel, and an
     * AP on another channel is simply never found. */
    const wifi_country_t one_channel = {
        .cc = "01", .schan = PROXIMITY_CHANNEL, .nchan = 1,
        .policy = WIFI_COUNTRY_POLICY_MANUAL,
    };
    ESP_ERROR_CHECK(esp_wifi_set_country(&one_channel));

    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi,
                                                        NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip,
                                                        NULL, NULL));
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, CONFIG_MACHINE_WIFI_SSID, sizeof cfg.sta.ssid);
    strlcpy((char *)cfg.sta.password, CONFIG_MACHINE_WIFI_PASSWORD, sizeof cfg.sta.password);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;   /* refuse weaker networks */
    cfg.sta.channel = PROXIMITY_CHANNEL;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_connect());                 /* STA already started */
}

/* ---- MQTT ---- */

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    const esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT connected");
        esp_mqtt_client_subscribe(client, ROOT "/cmd", 1);
        esp_mqtt_client_publish(client, ROOT "/online", "1", 0, 1, 1);
        atomic_store(&mqtt_up, true);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT disconnected (the client reconnects by itself)");
        atomic_store(&mqtt_up, false);
        break;
    case MQTT_EVENT_DATA: {
        /* Runs in the MQTT client task. topic/data are not null-terminated:
         * copy, decide, queue without waiting, return. */
        char text[16] = {0};
        const int n = e->data_len < (int)sizeof text - 1 ? e->data_len : (int)sizeof text - 1;
        memcpy(text, e->data, n);
        machine_cmd_t cmd;
        if (strncasecmp(text, "STOP", 4) == 0) {
            cmd = CMD_STOP;
        } else if (strncasecmp(text, "RESUME", 6) == 0) {
            cmd = CMD_RESUME;
        } else {
            esp_mqtt_client_enqueue(client, ROOT "/cmd/ack", "error: use STOP or RESUME", 0, 1, 0, true);
            break;
        }
        if (xQueueSend(io->commands, &cmd, 0) != pdTRUE) {
            esp_mqtt_client_enqueue(client, ROOT "/cmd/ack", "busy", 0, 1, 0, true);
        }
        break;
    }
    default:
        break;
    }
}

static void publish_status(void)
{
    machine_status_t st;
    if (xQueuePeek(io->status, &st, 0) != pdTRUE) {
        return;                                       /* servo task not started yet */
    }
    /* The two timers: system time since boot, and the movement stopwatch. */
    const int64_t now = esp_timer_get_time();
    const double uptime_s = now / 1e6;
    const double run_s = machine_moved_us(&st, now) / 1e6;
    const double since_stop_s = (now - (st.last_stop_us ? st.last_stop_us : 0)) / 1e6;
    char json[256];
    const int n = snprintf(json, sizeof json,
        "{\"state\":\"%s\",\"cause\":\"%s\",\"running\":%d,\"uptime_s\":%.1f,"
        "\"run_s\":%.1f,\"down_s\":%.1f,\"avail_pct\":%.1f,\"stops\":%lu,"
        "\"since_last_stop_s\":%.1f}",
        st.cause == CAUSE_NONE ? "RUNNING" : "STOPPED", stop_cause_name(st.cause),
        st.cause == CAUSE_NONE, uptime_s, run_s, uptime_s - run_s,
        uptime_s > 0 ? 100.0 * run_s / uptime_s : 0.0, (unsigned long)st.stops, since_stop_s);
    /* Retained: a dashboard that opens later gets the latest totals at once. */
    esp_mqtt_client_enqueue(client, ROOT "/status", json, n, 0, 1, false);
}

static bool publish_event(const machine_event_t *ev)
{
    char json[96];
    const int n = snprintf(json, sizeof json,
        "{\"seq\":%lu,\"state\":\"%s\",\"cause\":\"%s\",\"t_s\":%.3f}", (unsigned long)ev->seq,
        ev->cause == CAUSE_NONE ? "RUNNING" : "STOPPED", stop_cause_name(ev->cause),
        ev->at_us / 1e6);
    return esp_mqtt_client_enqueue(client, ROOT "/event", json, n, 1, 0, true) >= 0;
}

static void mqtt_task(void *arg)
{
    (void)arg;
    /* Offline buffer: oldest event overwritten when full (L9 ring, single owner). */
    static machine_event_t ring[RING_SIZE];
    uint32_t head = 0, tail = 0, dropped = 0;
    TickType_t last_status = xTaskGetTickCount();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(LOOP_PERIOD_MS));
        machine_event_t ev;
        while (xQueueReceive(io->events, &ev, 0) == pdTRUE) {
            if (head - tail == RING_SIZE) {
                ++tail;                               /* full: drop the oldest */
                ++dropped;
            }
            ring[head++ % RING_SIZE] = ev;
        }
        if (!atomic_load(&mqtt_up)) {
            continue;                                 /* offline: keep buffering */
        }
        for (int i = 0; i < EVENTS_PER_LOOP && tail != head; ++i) {
            if (!publish_event(&ring[tail % RING_SIZE])) {
                break;                                /* outbox full: retry next loop */
            }
            ++tail;
        }
        cmd_reply_t reply;
        while (xQueueReceive(io->replies, &reply, 0) == pdTRUE) {
            char text[48];
            snprintf(text, sizeof text, "%s %s", reply.cmd == CMD_STOP ? "STOP" : "RESUME",
                     reply.applied ? "ok" : "ignored: not remotely stopped");
            esp_mqtt_client_enqueue(client, ROOT "/cmd/ack", text, 0, 1, 0, true);
        }
        if (xTaskGetTickCount() - last_status >= pdMS_TO_TICKS(STATUS_PERIOD_MS)) {
            last_status = xTaskGetTickCount();
            publish_status();
            if (dropped) {
                ESP_LOGW(TAG, "%lu events dropped while offline", (unsigned long)dropped);
                dropped = 0;
            }
        }
    }
}

void mqtt_link_start(const servo_io_t *servo_io, UBaseType_t priority)
{
    io = servo_io;
    wifi_connect();
    const esp_mqtt_client_config_t cfg = {
        .broker.address.uri = CONFIG_MACHINE_BROKER_URI,
        .credentials.username = CONFIG_MACHINE_MQTT_USERNAME[0] ? CONFIG_MACHINE_MQTT_USERNAME : NULL,
        .credentials.authentication.password =
            CONFIG_MACHINE_MQTT_PASSWORD[0] ? CONFIG_MACHINE_MQTT_PASSWORD : NULL,
        .session.keepalive = 30,
        .session.last_will = {.topic = ROOT "/online", .msg = "0", .qos = 1, .retain = 1},
        /* The client's own network task: also low priority (core set in sdkconfig.defaults). */
        .task.priority = priority,
    };
    client = esp_mqtt_client_init(&cfg);
    ESP_ERROR_CHECK(client ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, on_mqtt, NULL));
    ESP_ERROR_CHECK(esp_mqtt_client_start(client));   /* reconnects by itself */
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(mqtt_task, "mqtt", 4096, NULL, priority, NULL, 0)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "publishing to %s under %s/", CONFIG_MACHINE_BROKER_URI, ROOT);
}

#else

void mqtt_link_start(const servo_io_t *servo_io, UBaseType_t priority)
{
    (void)servo_io;
    (void)priority;
    ESP_LOGI(TAG, "MQTT disabled (idf.py menuconfig -> Machine MQTT)");
}

#endif
