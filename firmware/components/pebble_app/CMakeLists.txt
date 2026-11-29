# Platform-independent AgentPebble app core (model + UI).
# Built by ESP-IDF here, and directly by sim/CMakeLists.txt on the desktop.
file(GLOB_RECURSE PEBBLE_APP_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/src/*.c")

idf_component_register(
    SRCS ${PEBBLE_APP_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES lvgl__lvgl json
)
