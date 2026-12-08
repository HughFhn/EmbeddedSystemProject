# The real firmware sources, taken straight from machine_esp/main (blink tests
# excluded, as in machine_esp). After adding a .c file there, run
# `idf.py reconfigure` here so this glob picks it up.
set(MACHINE_MAIN_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../machine_esp/main")
file(GLOB MACHINE_SRCS "${MACHINE_MAIN_DIR}/*.c")
list(FILTER MACHINE_SRCS EXCLUDE REGEX "_blink_test\\.c$")

idf_component_register(SRCS ${MACHINE_SRCS} "sim_beacons.c"
                       INCLUDE_DIRS "${MACHINE_MAIN_DIR}"
                       PRIV_REQUIRES proximity_radio esp_timer esp_driver_gpio esp_driver_ledc
                                     esp_hw_support esp_adc rt_timing)

# Replace the radio at link time. Calls from other object files to these two
# functions go to __wrap_* in sim_beacons.c instead.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=proximity_radio_init"
    "-Wl,--wrap=esp_now_register_recv_cb")
