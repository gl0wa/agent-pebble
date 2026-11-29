/*
 * BLE Wi-Fi provisioning (docs/provisioning.md, "BLE provisioning") with espressif/network_provisioning:
 * NimBLE GATT transport, security 1 (X25519 + AES-CTR) with a random 6-digit PoP shown on the display.
 * Works with esp_prov.py and Espressif's "ESP BLE Provisioning" phone apps. A custom endpoint
 * "pebble-token" sets the bridge token and address, like pebble.provision.
 *
 * Memory: the BLE controller and NimBLE cost internal RAM that the UI and WebSocket need, so BLE
 * only exists in a provisioning boot. A normal boot releases the BT RAM to the heap at once
 * (esp_bt_mem_release, irreversible until reset); an on-demand request therefore sets an RTC flag
 * and reboots into provisioning. Provisioning starts automatically when no Wi-Fi SSID is stored.
 * It ends on success (credentials stored, Wi-Fi connected) or after 10 minutes; then the manager is
 * de-initialised (NimBLE + controller down) and the BT RAM is released.
 *
 * Secrets (Wi-Fi password, token, PoP) are never logged.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_bt.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "network_provisioning/manager.h"
#include "network_provisioning/scheme_ble.h"
#include "pebble_platform.h"

#define PROV_TIMEOUT_MS    (10 * 60 * 1000)
#define PROV_REQUEST_MAGIC 0x50524f56u /* "PROV" */
#define TOKEN_ENDPOINT     "pebble-token"
#define EV_END             BIT0
#define EV_CRED_RECV       BIT1
#define EV_CRED_FAIL       BIT2
#define EV_CRED_OK         BIT3
#define EV_ALL             (EV_END | EV_CRED_RECV | EV_CRED_FAIL | EV_CRED_OK)

static const char *TAG = "ble_prov";

static RTC_NOINIT_ATTR uint32_t s_request; /* survives esp_restart(), garbage after power-on */
static bool s_this_boot;                   /* this boot provisions; BT RAM not released yet */
static volatile bool s_active;
static EventGroupHandle_t s_ev;
static wifi_sta_config_t s_pending;        /* credentials received, stored once they connect */
static bool s_have_pending;
static bool s_wifi_ok;
static char s_pop[8];                      /* shown on screen; also in the authenticated GET /info */
static uint32_t s_heap[4];                 /* internal free: before, BLE up, minimum, after de-init */
static char s_result[40];                  /* outcome of the last session, for GET /info */

bool pebble_ble_prov_active(void)
{
    return s_active;
}

void pebble_ble_prov_json(cJSON *o)
{
    cJSON *b = cJSON_AddObjectToObject(o, "ble");
    cJSON_AddStringToObject(b, "state", s_active ? "active" : "off");
    if (s_active && s_pop[0]) {
        cJSON_AddStringToObject(b, "pin", s_pop);
    }
    if (s_result[0]) {
        cJSON_AddStringToObject(b, "last", s_result);
    }
    if (s_heap[0]) {
        cJSON *h = cJSON_AddArrayToObject(b, "heap"); /* before, BLE up, min, after */
        for (int i = 0; i < 4; i++) {
            cJSON_AddItemToArray(h, cJSON_CreateNumber(s_heap[i]));
        }
    }
}

static void release_bt_ram(void)
{
    esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BTDM);
    ESP_LOGI(TAG, "BT RAM released (%s), internal free %u", esp_err_to_name(err),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

void pebble_ble_prov_boot(void)
{
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    bool no_wifi = !cfg.ssid[0];
    memset(&cfg, 0, sizeof(cfg));
    bool requested = s_request == PROV_REQUEST_MAGIC;
    s_request = 0;
    s_this_boot = no_wifi || requested;
    s_active = s_this_boot; /* set before the bridge task starts, so it waits */
    if (s_this_boot) {
        ESP_LOGI(TAG, "this boot provisions over BLE (%s)", requested ? "requested" : "no Wi-Fi configured");
    } else {
        release_bt_ram();
    }
}

const char *pebble_ble_prov_request(void)
{
    if (s_active) {
        return "active";
    }
    ESP_LOGI(TAG, "BLE provisioning requested, rebooting into it");
    s_request = PROV_REQUEST_MAGIC;
    pebble_reboot_later(500);
    return "rebooting";
}

/* Save the credentials in our own config once they work (the phone may retry with others). */
static void store_pending(void)
{
    if (!s_have_pending) {
        return;
    }
    /* The driver's fields are not NUL-terminated when full (32-byte SSID, 64-char PSK). */
    char ssid[PEBBLE_SSID_MAX + 1] = {0}, pass[PEBBLE_PASS_MAX + 1] = {0};
    memcpy(ssid, s_pending.ssid, strnlen((const char *)s_pending.ssid, PEBBLE_SSID_MAX));
    memcpy(pass, s_pending.password, strnlen((const char *)s_pending.password, PEBBLE_PASS_MAX));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "wifi_ssid", ssid);
    cJSON_AddStringToObject(o, "wifi_pass", pass);
    memset(pass, 0, sizeof(pass));
    const char *err = "failed";
    if (pebble_config_provision(o, &err) != ESP_OK) {
        ESP_LOGE(TAG, "storing Wi-Fi credentials failed: %s", err);
    }
    for (cJSON *it = o->child; it; it = it->next) {
        memset(it->valuestring, 0, strlen(it->valuestring));
    }
    cJSON_Delete(o);
    memset(&s_pending, 0, sizeof(s_pending));
    s_have_pending = false;
}

/* Runs on the default event loop task, whose stack is small (2.3 KB): only record and signal,
 * the provisioning task does the work (NVS, UI). */
static void on_prov_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case NETWORK_PROV_WIFI_CRED_RECV:
        s_pending = *(const wifi_sta_config_t *)data;
        s_have_pending = true;
        xEventGroupSetBits(s_ev, EV_CRED_RECV);
        break;
    case NETWORK_PROV_WIFI_CRED_FAIL:
        xEventGroupSetBits(s_ev, EV_CRED_FAIL);
        break;
    case NETWORK_PROV_WIFI_CRED_SUCCESS:
        xEventGroupSetBits(s_ev, EV_CRED_OK);
        break;
    case NETWORK_PROV_END:
        xEventGroupSetBits(s_ev, EV_END);
        break;
    default:
        break;
    }
}

/* Wait for the session to end (success, or the deadline), handling progress on the way. */
static void run_session(void)
{
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(PROV_TIMEOUT_MS);
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if ((int32_t)(deadline - now) <= 0) {
            ESP_LOGW(TAG, "timed out after %d min", PROV_TIMEOUT_MS / 60000);
            strlcpy(s_result, "timeout", sizeof(s_result));
            return;
        }
        EventBits_t bits = xEventGroupWaitBits(s_ev, EV_ALL, pdTRUE, pdFALSE, deadline - now);
        if (bits & EV_CRED_RECV) {
            ESP_LOGI(TAG, "Wi-Fi credentials received, connecting");
            pebble_ui_provisioning("Connecting to Wi-Fi");
        }
        if (bits & EV_CRED_FAIL) {
            ESP_LOGW(TAG, "Wi-Fi failed, waiting for new credentials");
            memset(&s_pending, 0, sizeof(s_pending));
            s_have_pending = false;
            network_prov_mgr_reset_wifi_sm_state_on_failure();
            pebble_ui_provisioning("Wi-Fi failed: retry");
        }
        if (bits & EV_CRED_OK) {
            ESP_LOGI(TAG, "Wi-Fi connected");
            store_pending();
            s_wifi_ok = true;
            pebble_ui_provisioning("Wi-Fi connected");
        }
        if (bits & EV_END) {
            strlcpy(s_result, s_wifi_ok ? "wifi connected" : "stopped", sizeof(s_result));
            return;
        }
    }
}

/* Stop our own (re)connects so the manager can set the Wi-Fi config: the driver refuses
 * esp_wifi_set_config() with ESP_ERR_WIFI_STATE while the station is connecting. */
static void quiesce_wifi(void)
{
    pebble_net_pause(true);
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));
}

/* Synchronous manager callback, runs right before it applies the received credentials. */
static void on_prov_sync(void *user, network_prov_cb_event_t event, void *data)
{
    if (event == NETWORK_PROV_SET_WIFI_STA_CONFIG) {
        quiesce_wifi();
    }
}

/* Custom endpoint: JSON {"token":"<64 hex>","bridge":"auto|host:port"}, both optional. Replies
 * {"ok":true,"device":"pebble-xxxx"} or {"ok":false,"error":"…"}. Wi-Fi goes through prov-config. */
static esp_err_t token_handler(uint32_t session_id, const uint8_t *in, ssize_t inlen, uint8_t **out,
                               ssize_t *outlen, void *priv)
{
    const char *err = NULL;
    cJSON *obj = inlen > 0 ? cJSON_ParseWithLength((const char *)in, inlen) : NULL;
    if (!cJSON_IsObject(obj)) {
        err = "expected a JSON object";
    } else if (cJSON_GetObjectItem(obj, "wifi_ssid") || cJSON_GetObjectItem(obj, "wifi_pass")) {
        err = "send Wi-Fi through prov-config";
    } else if (pebble_config_provision(obj, &err) == ESP_OK) {
        err = NULL;
        ESP_LOGI(TAG, "bridge settings received");
    }
    for (cJSON *it = obj ? obj->child : NULL; it; it = it->next) {
        if (cJSON_IsString(it)) {
            memset(it->valuestring, 0, strlen(it->valuestring));
        }
    }
    cJSON_Delete(obj);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", err == NULL);
    if (err) {
        cJSON_AddStringToObject(r, "error", err);
    } else {
        cJSON_AddStringToObject(r, "device", pebble_device_id());
    }
    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    *out = (uint8_t *)s;
    *outlen = strlen(s);
    return ESP_OK;
}

/* Remove the copy of the credentials the manager wrote to the Wi-Fi driver's NVS: our config in
 * namespace "pebble" is the only store, so pebble.forget keeps erasing everything. */
static void wipe_driver_wifi_nvs(void)
{
    wifi_config_t empty = {0};
    esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    esp_wifi_set_config(WIFI_IF_STA, &empty);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
}

#define CHECK_STEP(step, call)                                                     \
    do {                                                                           \
        esp_err_t e_ = (call);                                                     \
        if (e_ != ESP_OK) {                                                        \
            snprintf(s_result, sizeof(s_result), "%s: %s", step, esp_err_to_name(e_)); \
            return e_;                                                             \
        }                                                                          \
    } while (0)

static esp_err_t start_manager(char *pop, char *name, size_t name_len)
{
    network_prov_mgr_config_t cfg = {
        .scheme = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
        .app_event_handler = {.event_cb = on_prov_sync},
        /* 0: retry until success or an auth / AP-not-found failure, which the phone sees */
        .network_prov_wifi_conn_cfg = {.wifi_conn_attempts = 0},
    };
    CHECK_STEP("init", network_prov_mgr_init(cfg));
    static const char *caps[] = {"pebble-token"};
    network_prov_mgr_set_app_info("pebble", "1", caps, 1);
    CHECK_STEP("endpoint", network_prov_mgr_endpoint_create(TOKEN_ENDPOINT));

    snprintf(pop, 7, "%06u", (unsigned)(esp_random() % 1000000));
    snprintf(name, name_len, "PROV_%s", pebble_device_id());
    CHECK_STEP("start", network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_1, pop, name, NULL));
    CHECK_STEP("register", network_prov_mgr_endpoint_register(TOKEN_ENDPOINT, token_handler, NULL));
    return ESP_OK;
}

static void prov_task(void *arg)
{
    char name[24], detail[48];
    s_heap[0] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    quiesce_wifi();
    esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, on_prov_event, NULL);
    esp_err_t err = start_manager(s_pop, name, sizeof(name));
    if (err == ESP_OK) {
        /* Starting dropped the Wi-Fi connection and switched the driver to flash storage. Go back
         * to RAM storage and rejoin the stored network (if any), so the device stays reachable
         * over HTTP while the phone works; the bridge WebSocket waits until we are done. */
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
        pebble_net_pause(false);
        pebble_net_reconfigure();
        s_heap[1] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        ESP_LOGI(TAG, "advertising as %s, internal free %u -> %u", name, (unsigned)s_heap[0], (unsigned)s_heap[1]);
        snprintf(detail, sizeof(detail), "BLE %s PIN %s", name, s_pop);
        pebble_ui_provisioning(detail);
        strlcpy(s_result, "running", sizeof(s_result));
        run_session();
    } else {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
    }
    memset(detail, 0, sizeof(detail));
    network_prov_mgr_deinit(); /* stops NimBLE and the controller; FREE_BTDM releases the BT RAM */
    esp_event_handler_unregister(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, on_prov_event);
    memset(s_pop, 0, sizeof(s_pop));
    memset(&s_pending, 0, sizeof(s_pending));
    s_have_pending = false;
    wipe_driver_wifi_nvs();
    s_heap[2] = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_heap[3] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_active = false;
    pebble_net_pause(false);
    pebble_net_reconfigure(); /* our stored config: the new network, or the old one after a timeout */
    pebble_ui_provisioning(NULL);
    pebble_bridge_restart();
    ESP_LOGI(TAG, "stopped, internal free %u (min %u)", (unsigned)s_heap[3], (unsigned)s_heap[2]);
    vTaskDelete(NULL);
}

void pebble_ble_prov_start_if_needed(void)
{
    if (!s_this_boot) {
        return;
    }
    s_this_boot = false;
    s_ev = xEventGroupCreate();
    if (!s_ev || xTaskCreate(prov_task, "ble_prov", 6144, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the provisioning task");
        s_active = false;
        release_bt_ram();
    }
}
