/*
 * Device info JSON shared by the console (pebble.info) and HTTP (GET /info). Never contains secrets.
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "pebble_board.h"
#include "pebble_platform.h"

char *pebble_info_json(bool extended)
{
    const pebble_hal_t *hal = pebble_hal();
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    bool provisioned = pebble_config_provisioned();

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "device", pebble_device_id()); /* label, also as "label" (v2) */
    cJSON_AddStringToObject(o, "label", pebble_device_id());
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
    char ssid[PEBBLE_SSID_MAX + 1];
    pebble_net_ssid(ssid, sizeof(ssid));
    if (ssid[0]) {
        cJSON_AddStringToObject(o, "ssid", ssid); /* joined, or being tried */
    }
    cJSON *nets = cJSON_AddArrayToObject(o, "wifi_networks"); /* saved SSIDs, most recent first */
    for (int i = 0; i < PEBBLE_WIFI_MAX && cfg.wifi[i].ssid[0]; i++) {
        cJSON_AddItemToArray(nets, cJSON_CreateString(cfg.wifi[i].ssid));
    }
    memset(&cfg, 0, sizeof(cfg));
    char dev[33];
    pebble_config_ids(dev, NULL);
    cJSON_AddBoolToObject(o, "enrolled", dev[0] != 0);
    if (dev[0]) {
        cJSON_AddStringToObject(o, "device_id", dev); /* sent in clear as the PSK identity anyway */
        cJSON_AddNumberToObject(o, "gen", pebble_config_gen());
    }
    cJSON_AddNumberToObject(o, "tv", 2);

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
        cJSON *hm = cJSON_AddArrayToObject(o, "heap_boot");
        for (int i = 0; i < 4; i++) {
            cJSON_AddItemToArray(hm, cJSON_CreateNumber(pebble_heap_mark(i)));
        }
        cJSON_AddStringToObject(o, "coredump", pebble_crash_coredump_status());
        bool sent;
        const char *crash = pebble_crash_last(&sent);
        if (crash) {
            cJSON *c = cJSON_Parse(crash);
            if (c) {
                cJSON_AddBoolToObject(c, "sent", sent);
                cJSON_AddItemToObject(o, "crash", c);
            }
        }
        pebble_bridge_json(o);
        pebble_ota_json(o);
        pebble_ble_prov_json(o);
        pebble_power_json(o);
        pebble_board_info_json(o);
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}
