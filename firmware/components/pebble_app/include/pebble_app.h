/*
 * AgentPebble app core: protocol decoding, state model and LVGL UI.
 *
 * Platform independent: must not include any esp_* or SDL headers. Built both into the
 * ESP-IDF firmware and into the desktop simulator (sim/).
 *
 * Threading: every function here must be called from the LVGL thread (on ESP-IDF, while
 * holding the LVGL lock). Transports should copy incoming frames and hand them over.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stddef.h>
#include "lvgl.h"
#include "pebble_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PEBBLE_CONN_NO_WIFI = 0,      /* Wi-Fi not configured or not connected */
    PEBBLE_CONN_SEARCHING,        /* Wi-Fi up, looking for the bridge (mDNS) */
    PEBBLE_CONN_CONNECTING,       /* bridge found, WebSocket connecting */
    PEBBLE_CONN_CONNECTED,        /* WebSocket open and authenticated */
    PEBBLE_CONN_AUTH_FAILED,      /* bridge rejected our token: re-provision */
    PEBBLE_CONN_UPDATING,         /* OTA in progress */
    PEBBLE_CONN_PROVISIONING,     /* BLE provisioning active; detail = "<adv name> <6-digit PIN>" */
} pebble_conn_state_t;

/* Build the UI on `disp`. `hal` must outlive the app. */
void pebble_app_init(lv_display_t *disp, const pebble_hal_t *hal);

/* One complete text frame received from the bridge. `json` need not be NUL-terminated. */
void pebble_app_on_message(const char *json, size_t len);

/* Transport / connectivity changes. `detail` is a short human string (SSID, host, error) or NULL. */
void pebble_app_on_connection(pebble_conn_state_t state, const char *detail);

/* OTA progress 0..100 while state == PEBBLE_CONN_UPDATING. */
void pebble_app_on_ota_progress(uint8_t percent);

/* Short press to listen until a pause, or press again to finish. False if unavailable. */
bool pebble_app_on_speak(void);

/* Lock button: lock a lit screen or wake a dark one. */
void pebble_app_on_button(void);

typedef enum {
    PEBBLE_WAKE_PICKUP = 0, /* IMU detected the device being picked up / tilted */
    PEBBLE_WAKE_BUTTON,     /* reserved for wake-only buttons */
} pebble_wake_t;

/* Wake the display from dim/ambient/off as if the user touched it (v1.1). */
void pebble_app_on_wake(pebble_wake_t reason);

/* v1.2: a hardware push-to-talk (e.g. a held side button, or a test hook): pressed starts a voice
 * session for the current screen (task detail or Home), released sends it. Returns false if voice
 * is not available now (no `voice` in the bridge hello, no mic, not connected). */
bool pebble_app_on_ptt(bool pressed);

#ifdef __cplusplus
}
#endif
