# Waveshare ESP32-S3-Touch-AMOLED-1.75C board support for AgentPebble.
idf_component_register(
    SRCS "board_ws_amoled_175c.c" "axp2101.c" "board_audio.c" "board_imu.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES pebble_app lvgl__lvgl json
    PRIV_REQUIRES esp_lcd esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_timer esp_psram
                  waveshare__esp32_s3_touch_amoled_1_75c
)
