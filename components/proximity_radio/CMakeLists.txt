idf_component_register(SRCS "proximity_radio.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_wifi
                       PRIV_REQUIRES nvs_flash esp_netif esp_event)
