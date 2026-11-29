/*
 * AgentPebble firmware entry point: config, board, UI thread, console, network, bridge, HTTP.
 * SPDX-License-Identifier: MIT
 */
#include <sys/time.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pebble_board.h"
#include "pebble_platform.h"

#define HEALTHY_AFTER_US (60 * 1000 * 1000LL)
#define EPOCH_VALID_MIN  1700000000LL

static const char *TAG = "main";
static pebble_hal_t s_hal;
static esp_timer_handle_t s_health_timer;
static void (*s_board_set_brightness)(uint8_t percent);
static volatile bool s_brightness_set_by_app;

/* The app core owns brightness (idle dimming). The platform only lights the panel once after the
 * first frame, and only if the app has not chosen a level by then. */
static void hal_set_brightness(uint8_t percent)
{
    s_brightness_set_by_app = true;
    if (percent) {
        pebble_power_panel(true); /* full speed before the panel wakes and redraws */
    }
    s_board_set_brightness(percent);
    if (!percent) {
        pebble_power_panel(false);
    }
}

void pebble_power_on_display(uint8_t default_percent)
{
    if (!s_brightness_set_by_app) {
        s_board_set_brightness(default_percent);
    }
}

/* Boards without diagnostics leave this out. */
__attribute__((weak)) void pebble_board_info_json(cJSON *o)
{
}

__attribute__((weak)) bool pebble_board_debug_reg(const char *dev, uint8_t reg, int val, uint8_t *out)
{
    return false;
}

/* Boards without voice audio drop binary frames and have no mic sink. */
__attribute__((weak)) void pebble_board_audio_rx(const uint8_t *data, size_t len)
{
}

__attribute__((weak)) void pebble_board_set_mic_sink(bool (*sink)(const void *pcm, size_t len))
{
}

const pebble_hal_t *pebble_hal(void)
{
    return &s_hal;
}

static int64_t hal_epoch_s(void)
{
    time_t now = time(NULL);
    return now >= EPOCH_VALID_MIN ? (int64_t)now : 0;
}

static uint32_t hal_uptime_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void pebble_set_time_from_bridge(int64_t now)
{
    if (now < EPOCH_VALID_MIN) {
        return;
    }
    int64_t diff = now - (int64_t)time(NULL);
    if (diff > 2 || diff < -2) {
        struct timeval tv = {.tv_sec = (time_t)now};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "clock set from bridge");
    }
}

void pebble_mark_app_valid(const char *reason)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "image %s marked valid (%s)", running->label, reason);
    }
}

static void health_cb(void *arg)
{
    pebble_mark_app_valid("healthy for 60 s");
}

static void reboot_cb(void *arg)
{
    esp_restart();
}

void pebble_reboot_later(uint32_t ms)
{
    static esp_timer_handle_t t;
    if (!t) {
        const esp_timer_create_args_t args = {.callback = reboot_cb, .name = "reboot"};
        esp_timer_create(&args, &t);
    }
    esp_timer_start_once(t, (uint64_t)ms * 1000);
}

static void log_boot_info(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &st);
    ESP_LOGI(TAG, "AgentPebble %s on %s, partition %s @0x%" PRIx32 " (state %d), reset reason %d",
             esp_app_get_description()->version, s_hal.info.board_id, running->label, running->address,
             (int)st, (int)esp_reset_reason());
}

static size_t s_heap_marks[4]; /* internal free: start, after board, after UI, after network */

size_t pebble_heap_mark(int i)
{
    return i >= 0 && i < 4 ? s_heap_marks[i] : 0;
}

void app_main(void)
{
    s_heap_marks[0] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    pebble_crash_init();
    ESP_ERROR_CHECK(pebble_config_init());
    pebble_ble_prov_boot();        /* releases the BT RAM unless this boot provisions over BLE */
    pebble_board_fill_hal(&s_hal); /* static info first, so pebble.info is complete early */
    s_hal.info.fw_version = esp_app_get_description()->version;
    pebble_console_start();        /* answer pebble.* as early as possible */

    ESP_ERROR_CHECK(pebble_board_init());
    pebble_board_fill_hal(&s_hal); /* again: capabilities depend on what initialised */
    s_board_set_brightness = s_hal.set_brightness;
    s_hal.set_brightness = hal_set_brightness;
    s_hal.send = pebble_bridge_send;
    s_hal.epoch_s = hal_epoch_s;
    s_hal.uptime_ms = hal_uptime_ms;
    s_hal.wifi_rssi = pebble_net_rssi;
    s_hal.kv_set = pebble_kv_set;
    s_hal.kv_get = pebble_kv_get;
    s_hal.crash_report = pebble_crash_report;
    s_hal.start_provisioning = pebble_ble_prov_start_from_app;
    pebble_board_set_mic_sink(pebble_bridge_send_bin); /* hal->mic_capture streams to the bridge */
    pebble_power_init();
    log_boot_info();
    s_heap_marks[1] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "internal free before UI %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    pebble_lvgl_start();
    s_heap_marks[2] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    pebble_net_start();
    pebble_http_start();
    pebble_bridge_start();
    s_heap_marks[3] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    pebble_ble_prov_start_if_needed();

    const esp_timer_create_args_t args = {.callback = health_cb, .name = "health"};
    esp_timer_create(&args, &s_health_timer);
    esp_timer_start_once(s_health_timer, HEALTHY_AFTER_US);

#ifdef PEBBLE_ROLLBACK_TEST
    ESP_LOGE(TAG, "rollback test image: aborting in 5 s");
    vTaskDelay(pdMS_TO_TICKS(5000));
    abort();
#endif
    ESP_LOGI(TAG, "free heap: internal %u (min %u), psram %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
