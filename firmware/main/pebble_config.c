/*
 * Device configuration in NVS (namespace "pebble") plus a small key/value store for the app core
 * (namespace "app", short string values; keys are at most 15 bytes, the NVS limit).
 *
 * The saved Wi-Fi networks, the bridge address and the transport v2 enrollment live in ONE versioned
 * blob ("rec2", pebble_enroll.h), so every change, enrollment included, is a single atomic NVS write.
 * The single-network v1 blob ("rec") is still written after it, for an older image after a rollback;
 * when it no longer matches, that image changed it and it is merged back in (pebble_rec_merge). Even
 * older firmware kept separate strings (ssid, pass, bridge, token): they are read once as a fallback
 * when no record exists, and the v1 token is erased after the first successful enrollment.
 *
 * Secrets (Wi-Fi password, keys) are never logged.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "pebble_http_auth.h"
#include "pebble_platform.h"

static const char *TAG = "config";
static const char *NS = "pebble";
static const char *NS_KV = "app";
static const char *KEY_REC = "rec2";
static const char *KEY_REC_V1 = "rec";
static const char *KEY_FLOOR = "seq_floor";

static SemaphoreHandle_t s_lock;
static pebble_rec_t s_rec;

static void load_legacy(nvs_handle_t h)
{
    char ssid[PEBBLE_SSID_MAX + 1] = {0}, pass[PEBBLE_PASS_MAX + 1] = {0};
    size_t n = sizeof(ssid);
    nvs_get_str(h, "ssid", ssid, &n);
    n = sizeof(pass);
    nvs_get_str(h, "pass", pass, &n);
    if (ssid[0]) {
        pebble_rec_wifi_add(&s_rec, ssid, pass);
    }
    memset(pass, 0, sizeof(pass));
    char b[PEBBLE_BRIDGE_MAX + 1];
    n = sizeof(b);
    if (nvs_get_str(h, "bridge", b, &n) == ESP_OK && pebble_rec_bridge_ok(b)) {
        strcpy(s_rec.bridge, b);
    }
}

static void load(nvs_handle_t h)
{
    pebble_rec_t r;
    pebble_rec_v1_t v1;
    size_t n = sizeof(r);
    bool have = nvs_get_blob(h, KEY_REC, &r, &n) == ESP_OK && n == sizeof(r) && pebble_rec_valid(&r);
    n = sizeof(v1);
    bool have_v1 = nvs_get_blob(h, KEY_REC_V1, &v1, &n) == ESP_OK && n == sizeof(v1) && pebble_rec_v1_valid(&v1);
    if (have || have_v1) {
        pebble_rec_merge(have ? &r : NULL, have_v1 ? &v1 : NULL, &s_rec);
    } else {
        load_legacy(h);
    }
    memset(&r, 0, sizeof(r));
    memset(&v1, 0, sizeof(v1));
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
    pebble_rec_init(&s_rec);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        load(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "wifi networks %d, enrolled gen %" PRIu32 " bridge=%s", pebble_rec_wifi_count(&s_rec), s_rec.gen,
             s_rec.bridge);
    return ESP_OK;
}

/* Writes the whole record as one blob; on success it becomes the live config. */
static esp_err_t commit(const pebble_rec_t *r)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) {
        return e;
    }
    e = nvs_set_blob(h, KEY_REC, r, sizeof(*r));
    if (e == ESP_OK) {
        pebble_rec_v1_t v1;
        pebble_rec_to_v1(r, &v1);
        if (nvs_set_blob(h, KEY_REC_V1, &v1, sizeof(v1)) != ESP_OK) {
            ESP_LOGW(TAG, "v1 copy not written");
        }
        memset(&v1, 0, sizeof(v1));
        e = nvs_commit(h);
    }
    nvs_close(h);
    if (e == ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_rec = *r;
        xSemaphoreGive(s_lock);
    }
    return e;
}

void pebble_config_get(pebble_cfg_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(out->wifi, s_rec.wifi, sizeof(out->wifi));
    memcpy(out->bridge, s_rec.bridge, sizeof(out->bridge));
    xSemaphoreGive(s_lock);
}

void pebble_config_record(pebble_rec_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_rec;
    xSemaphoreGive(s_lock);
}

bool pebble_config_provisioned(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_rec.wifi[0].ssid[0] != 0;
    xSemaphoreGive(s_lock);
    return ok;
}

uint32_t pebble_config_gen(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t g = s_rec.gen;
    xSemaphoreGive(s_lock);
    return g;
}

void pebble_config_ids(char device_hex[33], char bridge_hex[33])
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool enrolled = s_rec.gen > 0;
    if (device_hex) {
        enrolled ? pebble_hex(s_rec.device_id, 16, device_hex) : (void)(device_hex[0] = 0);
    }
    if (bridge_hex) {
        enrolled ? pebble_hex(s_rec.bridge_id, 16, bridge_hex) : (void)(bridge_hex[0] = 0);
    }
    xSemaphoreGive(s_lock);
}

esp_err_t pebble_config_provision(const cJSON *obj, const char **err)
{
    pebble_rec_t cur, next;
    pebble_config_record(&cur);
    bool ok = pebble_rec_provision(&cur, obj, &next, err);
    memset(&cur, 0, sizeof(cur));
    if (!ok) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = commit(&next);
    memset(&next, 0, sizeof(next));
    if (e != ESP_OK) {
        *err = "nvs write failed";
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "provisioned (Wi-Fi / bridge address)");
    return ESP_OK;
}

static void rnd(void *buf, size_t len)
{
    esp_fill_random(buf, len);
}

static void erase_v1_token(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_erase_key(h, "token") == ESP_OK) {
            nvs_commit(h);
            ESP_LOGI(TAG, "v1 token erased");
        }
        nvs_close(h);
    }
}

esp_err_t pebble_config_enroll(const cJSON *obj, bool *same, const char **err)
{
    pebble_rec_t cur, next;
    pebble_config_record(&cur);
    pebble_enroll_res_t r = pebble_rec_enroll(&cur, obj, rnd, &next, err);
    memset(&cur, 0, sizeof(cur));
    *same = r == PEBBLE_ENROLL_SAME;
    esp_err_t e = ESP_OK;
    if (r == PEBBLE_ENROLL_ERR) {
        e = ESP_ERR_INVALID_ARG;
    } else if (r == PEBBLE_ENROLL_NEW && commit(&next) != ESP_OK) {
        *err = "nvs write failed";
        e = ESP_FAIL;
    }
    memset(&next, 0, sizeof(next));
    if (e == ESP_OK) {
        erase_v1_token(); /* R1: the v1 bearer is retired once a v2 record is committed */
        ESP_LOGI(TAG, "enrolled, gen %" PRIu32 "%s", pebble_config_gen(), *same ? " (unchanged)" : "");
    }
    return e;
}

esp_err_t pebble_config_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        uint32_t floor = 0;
        nvs_get_u32(h, KEY_FLOOR, &floor);
        nvs_erase_all(h);
        if (floor) {
            nvs_set_u32(h, KEY_FLOOR, floor); /* the OTA version floor survives a factory reset */
        }
        nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pebble_rec_init(&s_rec);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "config erased");
    return ESP_OK;
}

uint32_t pebble_config_seq_floor(void)
{
    uint32_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, KEY_FLOOR, &v);
        nvs_close(h);
    }
    return v;
}

void pebble_config_raise_seq_floor(uint32_t seq)
{
    if (seq <= pebble_config_seq_floor()) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u32(h, KEY_FLOOR, seq) == ESP_OK && nvs_commit(h) == ESP_OK) {
            ESP_LOGI(TAG, "version floor -> %" PRIu32, seq);
        }
        nvs_close(h);
    }
}

/* ---- app key/value store ---- */

static bool reserved_key(const char *key)
{
    return strcmp(key, "device_id") == 0 || strcmp(key, "dev_uid") == 0 || strcmp(key, "enroll_gen") == 0;
}

static bool valid_kv_key(const char *key)
{
    size_t n = key ? strlen(key) : 0;
    return n > 0 && n < NVS_KEY_NAME_MAX_SIZE;
}

bool pebble_kv_set(const char *key, const char *value)
{
    if (!valid_kv_key(key) || !value || reserved_key(key)) {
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
    if (!key || !out || !out_len) {
        return false;
    }
    /* Read-only platform keys for the app core's hello. */
    if (strcmp(key, "device_id") == 0) { /* label, derived from the Wi-Fi MAC */
        return strlcpy(out, pebble_device_id(), out_len) < out_len;
    }
    if (strcmp(key, "dev_uid") == 0) { /* transport v2 device_id (32 hex), empty if not enrolled */
        char id[33];
        pebble_config_ids(id, NULL);
        return id[0] && strlcpy(out, id, out_len) < out_len;
    }
    if (strcmp(key, "enroll_gen") == 0) {
        uint32_t g = pebble_config_gen();
        return g && snprintf(out, out_len, "%" PRIu32, g) < (int)out_len;
    }
    if (!valid_kv_key(key)) {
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
