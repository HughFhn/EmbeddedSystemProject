#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "proximity_radio.h"

static void beacon_task(void *arg)
{
    (void)arg;
    for (;;) {
        esp_err_t result = esp_now_send(proximity_broadcast, proximity_beacon,
                                       sizeof(proximity_beacon));
        if (result != ESP_OK) {
            ESP_LOGW("tag", "Beacon could not be queued: %s", esp_err_to_name(result));
        }
        /* Small random jitter reduces repeated collisions between tags.
         * No application retries: the next beacon replaces this sample. */
        vTaskDelay(pdMS_TO_TICKS(PROXIMITY_BEACON_PERIOD_MS + esp_random() % 51));
    }
}

void app_main(void)
{
    proximity_radio_init();
    esp_now_peer_info_t peer = {
        .channel = PROXIMITY_CHANNEL,
        .ifidx = WIFI_IF_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, proximity_broadcast, sizeof(peer.peer_addr));
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));
    // Reading MAC of tag
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
    // Startup log
    ESP_LOGI("tag", "Tag " MACSTR " broadcasting on channel %d", MAC2STR(mac),
             PROXIMITY_CHANNEL);
    // Start beacon task with a stack size of 3072 bytes, priority 2
    ESP_ERROR_CHECK(xTaskCreate(beacon_task, "beacon", 3072, NULL, 2, NULL) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
                    // Can only really fail from memory so converts to ESP_ERR_NO_MEM

    // Note: NULL task handle is passed to xTaskCreate, so the task cannot be deleted or joined
}
