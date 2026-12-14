/* Simulation-only stand-in for the ESP-NOW radio.
 *
 * Linked with -Wl,--wrap (see CMakeLists.txt), so the real machine_esp code
 * calls these instead of the radio:
 *   proximity_radio_init()      -> does nothing; Wi-Fi is never started.
 *   esp_now_register_recv_cb()  -> keeps the real receive callback and starts
 *                                  a task that feeds it fake tag beacons.
 *
 * Fake tag controls (Wokwi canvas):
 *   GPIO 27 push button to GND: each press toggles the tag present/absent.
 *                          Starts absent, like a real machine at boot.
 *   GPIO 34 potentiometer: RSSI, linear from -90 dBm (min) to -30 dBm (max).
 */
#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "proximity_radio.h"

#define SIM_PRESENT_GPIO GPIO_NUM_27
#define SIM_RSSI_ADC_CHANNEL ADC_CHANNEL_6 /* GPIO 34 on ESP32 */
#define SIM_RSSI_MIN_DBM (-90)
#define SIM_RSSI_MAX_DBM (-30)
#define SIM_ADC_MAX 4095                    /* 12-bit oneshot reading */
/* Button is polled this often; shorter than any human or scripted press. */
#define SIM_POLL_MS 10
/* Same 250-300 ms spacing as tag_esp. */
#define SIM_PERIOD_MIN_MS PROXIMITY_BEACON_PERIOD_MS
#define SIM_PERIOD_JITTER_MS 50
/* On hardware the callback runs in the Wi-Fi task, above every application
 * task (highest is safety at 5). Keep that ordering. */
#define SIM_PRIORITY 6

static const char *TAG = "sim";
static esp_now_recv_cb_t recv_cb;
static adc_oneshot_unit_handle_t adc;
/* Locally administered address, so it cannot clash with a real board. */
static uint8_t fake_mac[ESP_NOW_ETH_ALEN] = {0x02, 0x51, 0x4d, 0x00, 0x00, 0x01};
static uint8_t own_mac[ESP_NOW_ETH_ALEN];

void __wrap_proximity_radio_init(void)
{
    ESP_LOGW(TAG, "SIMULATION BUILD: radio not started, fake tag on GPIO 27/34");
}

static int8_t read_rssi(void)
{
    int raw = 0;
    ESP_ERROR_CHECK(adc_oneshot_read(adc, SIM_RSSI_ADC_CHANNEL, &raw));
    return (int8_t)(SIM_RSSI_MIN_DBM +
                    raw * (SIM_RSSI_MAX_DBM - SIM_RSSI_MIN_DBM) / SIM_ADC_MAX);
}

static uint32_t next_period_ms(void)
{
    return SIM_PERIOD_MIN_MS + esp_random() % (SIM_PERIOD_JITTER_MS + 1);
}

static void sim_beacons_task(void *arg)
{
    (void)arg;
    bool present = false;
    bool was_pressed = false;
    TickType_t next_beacon = xTaskGetTickCount();
    for (;;) {
        /* Toggle on the press edge. Simulated buttons don't bounce. */
        const bool pressed = gpio_get_level(SIM_PRESENT_GPIO) == 0;
        if (pressed && !was_pressed) {
            present = !present;
            ESP_LOGI(TAG, "fake tag %s", present ? "present" : "absent");
            next_beacon = xTaskGetTickCount(); /* First beacon straight away. */
        }
        was_pressed = pressed;

        if (present && (int32_t)(xTaskGetTickCount() - next_beacon) >= 0) {
            wifi_pkt_rx_ctrl_t rx_ctrl = {0};
            rx_ctrl.rssi = read_rssi();
            const esp_now_recv_info_t info = {
                .src_addr = fake_mac,
                .des_addr = own_mac,
                .rx_ctrl = &rx_ctrl,
            };
            /* Real beacon bytes, so receive_beacon's check is exercised. */
            recv_cb(&info, proximity_beacon, PROXIMITY_BEACON_SIZE);
            next_beacon = xTaskGetTickCount() + pdMS_TO_TICKS(next_period_ms());
        }
        vTaskDelay(pdMS_TO_TICKS(SIM_POLL_MS));
    }
}

esp_err_t __wrap_esp_now_register_recv_cb(esp_now_recv_cb_t cb)
{
    recv_cb = cb;
    for (int i = 0; i < ESP_NOW_ETH_ALEN; ++i) {
        own_mac[i] = proximity_broadcast[i];
    }

    const gpio_config_t present_config = {
        .pin_bit_mask = 1ULL << SIM_PRESENT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* Button pulls to GND when pressed. */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&present_config));

    const adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_config, &adc));
    const adc_oneshot_chan_cfg_t chan_config = {
        .atten = ADC_ATTEN_DB_12, /* Full 0-3.3 V pot range. */
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, SIM_RSSI_ADC_CHANNEL, &chan_config));

    ESP_ERROR_CHECK(xTaskCreate(sim_beacons_task, "sim_beacons", 3072, NULL, SIM_PRIORITY, NULL)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    return ESP_OK;
}
