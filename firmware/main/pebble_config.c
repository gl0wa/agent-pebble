/*
 * Device configuration in NVS (namespace "pebble") plus a small key/value store for the app
 * core (namespace "app", short string values; keys are at most 15 bytes, the NVS limit). Secrets (Wi-Fi password, token) are never logged.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "pebble_platform.h"

static const char *TAG = "config";
static const char *NS = "pebble";
static const char *NS_KV = "app";

static SemaphoreHandle_t s_lock;
static pebble_cfg_t s_cfg;

static void load_str(nvs_handle_t h, const char *key, char *out, size_t len, const char *def)
{
    size_t n = len;
    if (nvs_get_str(h, key, out, &n) != ESP_OK) {
        strlcpy(out, def, len);
    }
}

esp_err_t pebble_config_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS reformat (%s)", esp_err_to_name(err));
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    nvs_handle_t h;
    strlcpy(s_cfg.bridge, "auto", sizeof(s_cfg.bridge));
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "ssid", s_cfg.ssid, sizeof(s_cfg.ssid), "");
        load_str(h, "pass", s_cfg.pass, sizeof(s_cfg.pass), "");
        load_str(h, "token", s_cfg.token, sizeof(s_cfg.token), "");
        load_str(h, "bridge", s_cfg.bridge, sizeof(s_cfg.bridge), "auto");
        nvs_close(h);
    }
    ESP_LOGI(TAG, "provisioned=%d bridge=%s", pebble_config_provisioned(), s_cfg.bridge);
    return ESP_OK;
}

void pebble_config_get(pebble_cfg_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

bool pebble_config_provisioned(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_cfg.ssid[0] && strlen(s_cfg.token) == PEBBLE_TOKEN_LEN;
    xSemaphoreGive(s_lock);
    return ok;
}

static bool valid_token(const char *t)
{
    if (strlen(t) != PEBBLE_TOKEN_LEN) {
        return false;
    }
    for (const char *p = t; *p; p++) {
        if (!isxdigit((unsigned char)*p)) {
            return false;
        }
    }
    return true;
}

static bool valid_bridge(const char *b)
{
    if (strcmp(b, "auto") == 0) {
        return true;
    }
    const char *colon = strrchr(b, ':');
    if (!colon || colon == b || !colon[1] || strlen(b) > PEBBLE_BRIDGE_MAX) {
        return false;
    }
    int port = atoi(colon + 1);
    return port > 0 && port < 65536;
}

/* Returns the string value of `key`, NULL if absent, or sets *bad if present but not a string. */
static const char *opt_str(const cJSON *obj, const char *key, bool *bad)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it) {
        return NULL;
    }
    if (!cJSON_IsString(it)) {
        *bad = true;
        return NULL;
    }
    return it->valuestring;
}

esp_err_t pebble_config_provision(const cJSON *obj, const char **err)
{
    bool bad = false;
    const char *ssid = opt_str(obj, "wifi_ssid", &bad);
    const char *pass = opt_str(obj, "wifi_pass", &bad);
    const char *token = opt_str(obj, "token", &bad);
    const char *bridge = opt_str(obj, "bridge", &bad);
    if (bad) {
        *err = "fields must be strings";
        return ESP_ERR_INVALID_ARG;
    }
    if (ssid && (!ssid[0] || strlen(ssid) > PEBBLE_SSID_MAX)) {
        *err = "wifi_ssid must be 1..32 bytes";
        return ESP_ERR_INVALID_ARG;
    }
    if (pass && strlen(pass) > PEBBLE_PASS_MAX) {
        *err = "wifi_pass must be <= 64 bytes";
        return ESP_ERR_INVALID_ARG;
    }
    if (token && !valid_token(token)) {
        *err = "token must be 64 hex chars";
        return ESP_ERR_INVALID_ARG;
    }
    if (bridge && !valid_bridge(bridge)) {
        *err = "bridge must be auto or host:port";
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        *err = "nvs open failed";
        return ESP_FAIL;
    }
    esp_err_t e = ESP_OK;
    if (ssid) e |= nvs_set_str(h, "ssid", ssid);
    if (pass) e |= nvs_set_str(h, "pass", pass);
    if (token) e |= nvs_set_str(h, "token", token);
    if (bridge) e |= nvs_set_str(h, "bridge", bridge);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e != ESP_OK) {
        *err = "nvs write failed";
        return ESP_FAIL;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ssid) strlcpy(s_cfg.ssid, ssid, sizeof(s_cfg.ssid));
    if (pass) strlcpy(s_cfg.pass, pass, sizeof(s_cfg.pass));
    if (token) strlcpy(s_cfg.token, token, sizeof(s_cfg.token));
    if (bridge) strlcpy(s_cfg.bridge, bridge, sizeof(s_cfg.bridge));
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "provisioned (ssid %s, pass %s, token %s, bridge %s)", ssid ? "set" : "kept",
             pass ? "set" : "kept", token ? "set" : "kept", bridge ? bridge : "kept");
    return ESP_OK;
}

esp_err_t pebble_config_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_cfg, 0, sizeof(s_cfg));
    strlcpy(s_cfg.bridge, "auto", sizeof(s_cfg.bridge));
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "config erased");
    return ESP_OK;
}

bool pebble_config_check_bearer(const char *auth)
{
    static const char prefix[] = "Bearer ";
    if (!auth || strncmp(auth, prefix, sizeof(prefix) - 1) != 0) {
        return false;
    }
    const char *given = auth + sizeof(prefix) - 1;
    if (strlen(given) != PEBBLE_TOKEN_LEN) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool have = strlen(s_cfg.token) == PEBBLE_TOKEN_LEN;
    uint8_t diff = have ? 0 : 1;
    for (int i = 0; i < PEBBLE_TOKEN_LEN; i++) {
        diff |= (uint8_t)(tolower((unsigned char)given[i]) ^ tolower((unsigned char)s_cfg.token[i]));
    }
    xSemaphoreGive(s_lock);
    return diff == 0;
}

static bool valid_kv_key(const char *key)
{
    size_t n = key ? strlen(key) : 0;
    return n > 0 && n < NVS_KEY_NAME_MAX_SIZE;
}

bool pebble_kv_set(const char *key, const char *value)
{
    if (!valid_kv_key(key) || !value || strcmp(key, "device_id") == 0) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NS_KV, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    /* Skip the flash write when nothing changed (settings arrive on every reconnect). */
    char cur[64];
    size_t n = sizeof(cur);
    bool ok = nvs_get_str(h, key, cur, &n) == ESP_OK && strcmp(cur, value) == 0;
    if (!ok) {
        ok = nvs_set_str(h, key, value) == ESP_OK && nvs_commit(h) == ESP_OK;
    }
    nvs_close(h);
    return ok;
}

bool pebble_kv_get(const char *key, char *out, size_t out_len)
{
    if (strcmp(key, "device_id") == 0) { /* read-only, derived from the Wi-Fi MAC */
        return strlcpy(out, pebble_device_id(), out_len) < out_len;
    }
    if (!valid_kv_key(key) || !out || !out_len) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NS_KV, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t n = out_len;
    bool ok = nvs_get_str(h, key, out, &n) == ESP_OK;
    nvs_close(h);
    return ok;
}
