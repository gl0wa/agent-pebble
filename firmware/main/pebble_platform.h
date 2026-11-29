/*
 * Internal interfaces between the firmware platform modules in main/.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#include "pebble_app.h"

/* ---- config (NVS) ---- */
#define PEBBLE_SSID_MAX   32
#define PEBBLE_PASS_MAX   64
#define PEBBLE_TOKEN_LEN  64
#define PEBBLE_BRIDGE_MAX 63

typedef struct {
    char ssid[PEBBLE_SSID_MAX + 1];
    char pass[PEBBLE_PASS_MAX + 1];
    char token[PEBBLE_TOKEN_LEN + 1];
    char bridge[PEBBLE_BRIDGE_MAX + 1]; /* "auto" or "host:port" */
} pebble_cfg_t;

esp_err_t pebble_config_init(void);
void pebble_config_get(pebble_cfg_t *out);  /* copy; wipe it after use if it held secrets */
bool pebble_config_provisioned(void);       /* Wi-Fi SSID and token set */
/* Apply a provision JSON object. On error, *err is a short message and nothing is stored. */
esp_err_t pebble_config_provision(const cJSON *obj, const char **err);
esp_err_t pebble_config_forget(void);
bool pebble_config_check_bearer(const char *auth_header); /* constant time */
bool pebble_kv_set(const char *key, const char *value);
bool pebble_kv_get(const char *key, char *out, size_t out_len);

/* ---- LVGL thread ---- */
void pebble_lvgl_start(void);
void pebble_lvgl_lock(void);
void pebble_lvgl_unlock(void);
/* Thread-safe wrappers around the app core (they take the LVGL lock). */
void pebble_ui_connection(pebble_conn_state_t state, const char *detail);
/* While detail ("<adv name> <PIN>") is non-empty, report PEBBLE_CONN_PROVISIONING over the real state;
 * NULL restores the real state. */
void pebble_ui_provisioning(const char *detail);
void pebble_ui_ota_begin(void);
void pebble_ui_ota_progress(uint8_t percent);
void pebble_ui_ota_end(void);
void pebble_lvgl_stats(uint32_t *frames, uint32_t *render_ms); /* totals since boot */ /* restore the previous connection state (on failure) */

/* ---- Wi-Fi, SNTP, mDNS ---- */
void pebble_net_start(void);
void pebble_net_reconfigure(void);        /* after provision / forget */
const char *pebble_device_id(void);       /* "pebble-xxxx" */
bool pebble_net_wait_ip(uint32_t timeout_ms);
bool pebble_net_has_ip(void);
void pebble_net_ip_str(char *out, size_t len);
const char *pebble_net_wifi_state(void);  /* unconfigured|connecting|connected */
int8_t pebble_net_rssi(void);
void pebble_net_set_ps(bool power_save);
void pebble_net_wipe_driver_store(void); /* erase the driver's own NVS copy of credentials */
void pebble_net_pause(bool pause);        /* BLE provisioning drives Wi-Fi: no own retries */

/* ---- bridge WebSocket client ---- */
void pebble_bridge_start(void);
void pebble_bridge_restart(void);         /* drop the connection and re-resolve (config changed) */
bool pebble_bridge_send(const char *json, size_t len);
bool pebble_bridge_connected(void);
bool pebble_bridge_send_bin(const void *data, size_t len); /* voice PCM; any task; false = dropped */
void pebble_bridge_json(cJSON *o);        /* GET /info "ws_bin" counters */

/* ---- BLE Wi-Fi provisioning (pebble_ble_prov.c) ---- */
void pebble_ble_prov_boot(void);          /* after config init: release BT RAM unless this boot provisions */
void pebble_ble_prov_start_if_needed(void); /* after Wi-Fi start */
bool pebble_ble_prov_active(void);
void pebble_ble_prov_json(cJSON *o);      /* GET /info "ble": state, pin while active, heap marks */
/* On demand (HTTP, console): returns "active" if already running, else "rebooting" (it reboots into
 * provisioning, because normal boots give the BLE controller's RAM back to the heap). */
const char *pebble_ble_prov_request(void);
void pebble_ble_prov_start_from_app(void); /* hal->start_provisioning */

/* ---- device HTTP API ---- */
void pebble_http_start(void);

/* ---- crash reports (pebble_crash.c) ---- */
void pebble_crash_init(void);             /* early in app_main: read and clear the RTC record */
const char *pebble_crash_report(void);    /* hal->crash_report */
const char *pebble_crash_last(bool *sent); /* this boot's crash frame or NULL (diagnostics) */
const char *pebble_crash_coredump_status(void);
bool pebble_crash_debug_trigger(const char *kind); /* "panic" | "abort" | "wdt" (debug builds) */

/* ---- power (pebble_power.c) ---- */
void pebble_power_init(void);
void pebble_power_panel(bool on);         /* panel on: full speed, no light sleep */
void pebble_power_hold(bool hold);        /* e.g. during OTA */
void pebble_power_json(cJSON *o);

/* ---- misc ---- */
size_t pebble_heap_mark(int i);           /* internal free at boot stages 0..3 (diagnostics) */
const pebble_hal_t *pebble_hal(void);
char *pebble_info_json(bool extended);    /* malloc'd, caller frees */
void pebble_mark_app_valid(const char *reason);
void pebble_set_time_from_bridge(int64_t now);
void pebble_reboot_later(uint32_t ms);
void pebble_power_on_display(uint8_t default_percent); /* no-op if the app set brightness */
void pebble_console_start(void);
/* Debug console helpers (pebble.bench / pebble.selftest). Return malloc'd JSON. */
char *pebble_debug_bench(void);
char *pebble_debug_flash_selftest(void);
