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

/* ---- config (NVS): one record blob, see pebble_enroll.h ---- */
#include "pebble_enroll.h"

typedef struct {
    pebble_wifi_t wifi[PEBBLE_WIFI_MAX]; /* most recent first, unused slots empty */
    char bridge[PEBBLE_BRIDGE_MAX + 1];  /* "auto" or "host:port" */
} pebble_cfg_t;

esp_err_t pebble_config_init(void);
void pebble_config_get(pebble_cfg_t *out);       /* Wi-Fi + address; wipe after use */
void pebble_config_record(pebble_rec_t *out);    /* everything incl. keys; wipe after use */
bool pebble_config_provisioned(void);            /* at least one Wi-Fi network saved */
uint32_t pebble_config_gen(void);                /* enrollment generation, 0 = not enrolled */
void pebble_config_ids(char device_hex[33], char bridge_hex[33]); /* "" when not enrolled; either may be NULL */
/* pebble.provision / BLE: Wi-Fi and bridge address only. On error, *err is a short message. */
esp_err_t pebble_config_provision(const cJSON *obj, const char **err);
/* pebble.enroll: validates and commits the complete record in one NVS write. *same = idempotent retry. */
esp_err_t pebble_config_enroll(const cJSON *obj, bool *same, const char **err);
esp_err_t pebble_config_forget(void);
uint32_t pebble_config_seq_floor(void);          /* OTA version floor (NVS) */
void pebble_config_raise_seq_floor(uint32_t seq);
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
void pebble_lvgl_stats(uint32_t *frames, uint32_t *render_ms); /* totals since boot */
int64_t pebble_lvgl_last_loop_us(void);  /* esp_timer time of the UI loop's last pass */

/* ---- Wi-Fi, SNTP, mDNS ---- */
void pebble_net_start(void);
void pebble_net_reconfigure(void);        /* after provision / forget */
const char *pebble_device_id(void);       /* "pebble-xxxx" */
bool pebble_net_wait_ip(uint32_t timeout_ms);
bool pebble_net_has_ip(void);
void pebble_net_ip_str(char *out, size_t len);
const char *pebble_net_wifi_state(void);  /* unconfigured|connecting|connected */
void pebble_net_ssid(char *out, size_t len); /* network joined or being tried, "" if none */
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
void pebble_bridge_json(cJSON *o);        /* /info "ws_bin" counters and transport state */
bool pebble_bridge_v2_session_seen(void); /* a TLS-PSK session with a verified bridge hello happened */

/* ---- BLE Wi-Fi provisioning (pebble_ble_prov.c) ---- */
void pebble_ble_prov_boot(void);          /* after config init: release BT RAM unless this boot provisions */
void pebble_ble_prov_start_if_needed(void); /* after Wi-Fi start */
bool pebble_ble_prov_active(void);
void pebble_ble_prov_json(cJSON *o);      /* GET /info "ble": state, pin while active, heap marks */
/* On demand (HTTP, console): returns "active" if already running, else "rebooting" (it reboots into
 * provisioning, because normal boots give the BLE controller's RAM back to the heap). */
const char *pebble_ble_prov_request(void);
void pebble_ble_prov_start_from_app(void); /* hal->start_provisioning */

/* ---- device HTTP API (transport v2 management) ---- */
void pebble_http_start(void);

/* ---- signed OTA and image validity (pebble_ota.c) ---- */
typedef struct {
    char magic[4];     /* "PBDS" */
    uint32_t ver;      /* 1 */
    char board_id[24]; /* NUL-padded, e.g. "ws_amoled_175c" */
    uint32_t seq;      /* monotonic release sequence */
} pebble_app_desc_t;   /* 36 bytes, little-endian, right after esp_app_desc_t in the image */
extern const pebble_app_desc_t pebble_app_desc;
void pebble_ota_boot(void);               /* start the validity watchdog for a PENDING_VERIFY image */
void pebble_ota_local_confirm(const char *how); /* USB console / enrollment: counts as confirmation */
void pebble_ota_session_ok(void);         /* a v2 bridge session completed */
void pebble_ota_json(cJSON *o);           /* /info "ota" */
bool pebble_ota_busy(void);
/* Streams an upload (see pebble_http.c); returns the HTTP status and a short JSON body. */
typedef int (*pebble_ota_recv_fn)(void *ctx, uint8_t *buf, size_t len); /* >0 bytes, <=0 error/timeout */
int pebble_ota_run(size_t length, const char *sha256_hex, bool allow_downgrade, pebble_ota_recv_fn recv, void *ctx,
                   char *body, size_t body_len);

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
void pebble_set_time_from_bridge(int64_t now);
void pebble_reboot_later(uint32_t ms);
void pebble_power_on_display(uint8_t default_percent); /* no-op if the app set brightness */
void pebble_console_start(void);
/* Debug console helpers (pebble.bench / pebble.selftest). Return malloc'd JSON. */
char *pebble_debug_bench(void);
char *pebble_debug_flash_selftest(void);
