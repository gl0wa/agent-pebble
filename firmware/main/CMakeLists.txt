idf_build_get_property(pebble_board PEBBLE_BOARD)

idf_component_register(
    SRCS "app_main.c" "pebble_lvgl.c" "pebble_config.c" "pebble_console.c" "pebble_net.c"
         "pebble_bridge.c" "pebble_http.c" "pebble_info.c" "pebble_debug.c" "pebble_lv_mem.c"
         "pebble_crash.c" "pebble_power.c" "pebble_ble_prov.c" "pebble_ota.c" "pebble_http_auth.c"
         "pebble_enroll.c"
    INCLUDE_DIRS "."
    WHOLE_ARCHIVE  # pebble_lv_mem.c provides hooks that only LVGL (linked later) references
    REQUIRES pebble_app board_${pebble_board} lvgl__lvgl
    PRIV_REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_server app_update esp_partition
                  esp_timer esp_driver_usb_serial_jtag json espressif__mdns
                  espressif__esp_websocket_client esp_psram spi_flash espcoredump esp_pm
                  bt espressif__network_provisioning mbedtls esp-tls tcp_transport bootloader_support
)

# Signed custom app descriptor (pebble_ota.c): board id and release sequence from the top level.
idf_build_get_property(pebble_fw_seq PEBBLE_FW_SEQ)
idf_build_get_property(pebble_board_id PEBBLE_BOARD_ID)
target_compile_definitions(${COMPONENT_LIB} PRIVATE PEBBLE_FW_SEQ=${pebble_fw_seq}u
    PEBBLE_BOARD_ID="${pebble_board_id}")

# Crash reports: pebble_crash.c wraps the panic handler to save PC and backtrace in RTC memory.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")

# Test hook for the rollback path: `idf.py -B build-rb -DPEBBLE_ROLLBACK_TEST=1 build` produces an
# image that aborts 5 s after boot, before it can be marked valid. Never ship it.
if(PEBBLE_ROLLBACK_TEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PEBBLE_ROLLBACK_TEST=1)
endif()
