# AgentPebble firmware (ESP-IDF >= 5.5). See README.md.
cmake_minimum_required(VERSION 3.16)

# Board selection: one board_<id> component per board, plus sdkconfig.defaults.<id>.
#   idf.py build                                  -> ws_amoled_175c (default)
#   idf.py -B build-<id> -DPEBBLE_BOARD=<id> build -> another board
set(PEBBLE_BOARD "ws_amoled_175c" CACHE STRING "Target board (components/board_<id>)")
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/components/board_${PEBBLE_BOARD}")
    message(FATAL_ERROR "Unknown PEBBLE_BOARD '${PEBBLE_BOARD}'")
endif()

# Core2 uses the original ESP32. The common defaults select ESP32-S3.
if(PEBBLE_BOARD STREQUAL "m5_core2" AND NOT DEFINED IDF_TARGET)
    set(IDF_TARGET "esp32")
endif()

if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.${PEBBLE_BOARD}")
endif()
# Keep the generated sdkconfig inside the build directory, one per build dir / board.
if(NOT DEFINED SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()

# Build only the selected board component.
file(GLOB _pebble_boards RELATIVE "${CMAKE_CURRENT_LIST_DIR}/components" "${CMAKE_CURRENT_LIST_DIR}/components/board_*")
foreach(_b ${_pebble_boards})
    if(NOT _b STREQUAL "board_${PEBBLE_BOARD}")
        list(APPEND EXCLUDE_COMPONENTS ${_b})
    endif()
endforeach()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# One lv_conf.h for device and simulator: LVGL's IDF build defines LV_CONF_INCLUDE_SIMPLE, so
# putting config/ on the include path makes it #include our "lv_conf.h". LV_KCONFIG_IGNORE stops
# LVGL's Kconfig values from silently overriding or zero-filling anything the file does not define.
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/config" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "LV_KCONFIG_IGNORE" APPEND)
idf_build_set_property(PEBBLE_BOARD "${PEBBLE_BOARD}")

if(PEBBLE_BOARD MATCHES "^m5_")
    idf_build_set_property(DEPENDENCIES_LOCK "components/board_${PEBBLE_BOARD}/dependencies.lock")
endif()

project(agentpebble)
