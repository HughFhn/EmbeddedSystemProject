idf_component_register(SRCS "mqtt_link.c" "machine_main.c" "proximity.c" "servo.c" "estop.c" "console.c"
                       PRIV_REQUIRES proximity_radio esp_timer esp_driver_gpio esp_driver_ledc esp_adc
                                     esp_hw_support esp_wifi esp_event
                       INCLUDE_DIRS "")
