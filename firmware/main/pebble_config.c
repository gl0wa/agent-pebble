/*
 * Device configuration in NVS (namespace "pebble") plus a small key/value store for the app core
 * (namespace "app", short string values; keys are at most 15 bytes, the NVS limit).
 *
 * Wi-Fi, the bridge address and the transport v2 enrollment live in ONE versioned blob ("rec",
 * pebble_enroll.h), so every change, enrollment included, is a single atomic NVS write. Older
 * firmware kept separate strings (ssid, pass, bridge, token): they are read once as a fallback when no
 * record exists, and the v1 token is erased after the first successful enrollment.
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
static const char *KEY_REC = "rec";
static const char *KEY_FLOOR = "seq_floor";

static SemaphoreHandle_t s_lock;
static pebble_rec_t s_rec;

static void load_legacy(nvs_handle_t h)
{
    size_t n = sizeof(s_rec.ssid);
    nvs_get_str(h, "ssid", s_rec.ssid, &n);
    n = sizeof(s_rec.pass);
    nvs_get_str(h, "pass", s_rec.pass, &n);
    char b[PEBBLE_BRIDGE_MAX + 1];
    n = sizeof(b);
    if (nvs_get_str(h, "bridge", b, &n) == ESP_OK && pebble_rec_bridge_ok(b)) {
        strcpy(s_rec.bridge, b);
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
    pebble_rec_init(&s_rec);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        pebble_rec_t r = {0};
        size_t n = sizeof(r);
        if (nvs_get_blob(h, KEY_REC, &r, &n) == ESP_OK && pebble_rec_load(&r, n)) {
            s_rec = r;
        } else {
            load_legacy(h);
        }
        memset(&r, 0, sizeof(r));
        nvs_close(h);
    }
    ESP_LOGI(TAG, "wifi=%d enrolled gen %" PRIu32 " bridge=%s", s_rec.ssid[0] != 0, s_rec.gen, s_rec.bridge);
    return ESP_OK;
}

/* Writes the whole record as one blob; on success it becomes the live config. */
static esp_err_t commit(pebble_rec_t *r)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) {
        return e;
    }
    /* Keep a single-profile device readable by a rolled-back v1 image. */
    if (!r->fallback_ssid[0]) {
        r->ver = 1;
        r->size = offsetof(pebble_rec_t, fallback_ssid);
    }
    e = nvs_set_blob(h, KEY_REC, r, r->size);
    r->ver = PEBBLE_REC_VER;
    r->size = sizeof(*r);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    if (e == ESP_OK) {
        s_rec = *r;
        /* Retire pre-record credentials only after the new blob is durable. */
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_commit(h);
    }
    nvs_close(h);
    return e;
}

void pebble_config_get(pebble_cfg_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(out->ssid, s_rec.ssid, sizeof(out->ssid));
    memcpy(out->pass, s_rec.pass, sizeof(out->pass));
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
    bool ok = s_rec.ssid[0] != 0;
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

static esp_err_t update_wifi(const cJSON *obj, const char **err, bool profiles)
{
    pebble_rec_t next;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = profiles ? pebble_rec_wifi(&s_rec, obj, &next, err) : pebble_rec_provision(&s_rec, obj, &next, err);
    esp_err_t e = ok ? commit(&next) : ESP_ERR_INVALID_ARG;
    xSemaphoreGive(s_lock);
    memset(&next, 0, sizeof(next));
    if (!ok) {
        return e;
    }
    if (e != ESP_OK) {
        *err = "nvs write failed";
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "provisioned (Wi-Fi / bridge address)");
    return ESP_OK;
}

esp_err_t pebble_config_provision(const cJSON *obj, const char **err)
{
    return update_wifi(obj, err, false);
}

esp_err_t pebble_config_wifi(const cJSON *obj, const char **err)
{
    return update_wifi(obj, err, true);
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
    pebble_rec_t next;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pebble_enroll_res_t r = pebble_rec_enroll(&s_rec, obj, rnd, &next, err);
    *same = r == PEBBLE_ENROLL_SAME;
    esp_err_t e = ESP_OK;
    if (r == PEBBLE_ENROLL_ERR) {
        e = ESP_ERR_INVALID_ARG;
    } else if (r == PEBBLE_ENROLL_NEW && commit(&next) != ESP_OK) {
        *err = "nvs write failed";
        e = ESP_FAIL;
    }
    xSemaphoreGive(s_lock);
    memset(&next, 0, sizeof(next));
    if (e == ESP_OK) {
        erase_v1_token(); /* R1: the v1 bearer is retired once a v2 record is committed */
        ESP_LOGI(TAG, "enrolled, gen %" PRIu32 "%s", pebble_config_gen(), *same ? " (unchanged)" : "");
    }
    return e;
}

esp_err_t pebble_config_forget(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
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
