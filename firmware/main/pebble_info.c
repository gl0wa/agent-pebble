/*
 * Device info JSON shared by the console (pebble.info) and HTTP (GET /info). Never contains secrets.
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "pebble_platform.h"

char *pebble_info_json(bool extended)
{
    const pebble_hal_t *hal = pebble_hal();
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    bool provisioned = pebble_config_provisioned();

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "device", pebble_device_id());
    cJSON_AddStringToObject(o, "board", hal->info.board_id ? hal->info.board_id : "?");
    cJSON_AddStringToObject(o, "fw", hal->info.fw_version ? hal->info.fw_version : "?");
    cJSON_AddStringToObject(o, "wifi", pebble_net_wifi_state());
    char ip[16];
    pebble_net_ip_str(ip, sizeof(ip));
    if (ip[0]) {
        cJSON_AddStringToObject(o, "ip", ip);
    } else {
        cJSON_AddNullToObject(o, "ip");
    }
    cJSON_AddStringToObject(o, "bridge", cfg.bridge);
    cJSON_AddBoolToObject(o, "bridge_connected", pebble_bridge_connected());
    cJSON_AddBoolToObject(o, "provisioned", provisioned);
    memset(&cfg, 0, sizeof(cfg));

    if (extended) {
        const esp_partition_t *running = esp_ota_get_running_partition();
        esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
        esp_ota_get_state_partition(running, &st);
        cJSON_AddStringToObject(o, "partition", running->label);
        cJSON_AddStringToObject(o, "image_state", st == ESP_OTA_IMG_PENDING_VERIFY ? "pending_verify"
                                                  : st == ESP_OTA_IMG_VALID        ? "valid"
                                                                                   : "undefined");
        cJSON_AddNumberToObject(o, "uptime", esp_timer_get_time() / 1000000);
        cJSON_AddNumberToObject(o, "heap", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(o, "heap_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(o, "psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        cJSON_AddNumberToObject(o, "rssi", pebble_net_rssi());
        uint32_t frames, render_ms;
        pebble_lvgl_stats(&frames, &render_ms);
        cJSON_AddNumberToObject(o, "frames", frames);
        cJSON_AddNumberToObject(o, "render_ms", render_ms);
        if (hal->get_power) {
            pebble_power_t p;
            hal->get_power(&p);
            cJSON *pw = cJSON_AddObjectToObject(o, "power");
            cJSON_AddNumberToObject(pw, "batt", p.percent);
            cJSON_AddBoolToObject(pw, "charging", p.charging);
            cJSON_AddBoolToObject(pw, "usb", p.usb_powered);
        }
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
