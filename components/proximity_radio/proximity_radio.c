#include "proximity_radio.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

const uint8_t proximity_beacon[PROXIMITY_BEACON_SIZE] = {'E', 'P', 'T', 1, 1};
const uint8_t proximity_broadcast[ESP_NOW_ETH_ALEN] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};

void proximity_radio_init(void)
{
    /* Fail visibly rather than automatically erasing NVS on an init error. */
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    /* Station interface for DHCP if the board also joins Wi-Fi (machine MQTT). */
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT(); // Sets WiFi driver task stack size of 3072 bytes
    ESP_ERROR_CHECK(esp_wifi_init(&config)); // Creates WiFi driver task
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start()); // Turns radio on
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE)); // Disable power save to avoid missing beacons
    ESP_ERROR_CHECK(esp_wifi_set_channel(PROXIMITY_CHANNEL, WIFI_SECOND_CHAN_NONE)); //
    ESP_ERROR_CHECK(esp_now_init()); // Initializes ESP-NOW
}
