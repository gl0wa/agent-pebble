# Both M5 boards expose the same low-level display/touch API in their BSPs.
idf_component_register(
    SRCS "../board_m5_cores3/board_m5.c"
    INCLUDE_DIRS "include"
    REQUIRES pebble_app lvgl__lvgl json
    PRIV_REQUIRES esp_app_format esp_lcd esp_driver_i2c espressif__esp_lcd_touch espressif__m5stack_core_2
)
