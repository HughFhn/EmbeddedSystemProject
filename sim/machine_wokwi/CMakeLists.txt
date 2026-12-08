# Wokwi simulation build of machine_esp. Compiles the real machine_esp sources
# and swaps only the ESP-NOW radio for a fake tag (see main/sim_beacons.c).
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(machine_wokwi)
