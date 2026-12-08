idf_component_register(SRCS "machine_main.c" "proximity.c" "servo.c" "estop.c" "console.c"
                       PRIV_REQUIRES proximity_radio esp_timer esp_driver_gpio esp_driver_ledc
                                     esp_hw_support rt_timing
                       INCLUDE_DIRS "")
