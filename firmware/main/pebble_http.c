/*
 * Device HTTP API (docs/provisioning.md): GET /info, POST /ota, POST /reboot, POST /provision/ble on port 80.
 * Every endpoint requires "Authorization: Bearer <device token>".
 *
 * POST /ota erases exactly the image size in the next OTA slot up front (64 KB block erases are
 * several times faster than the per-sector erases of OTA_WITH_SEQUENTIAL_WRITES), streams the raw
 * app image into it, validates it (esp_ota_end checks the image and its SHA-256), switches the boot slot and reboots. The new
 * image boots PENDING_VERIFY and is marked valid after the bridge handshake or 60 s healthy.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "pebble_board.h"
#include "pebble_platform.h"

#define OTA_CHUNK 8192
#define AUTH_HDR_MAX 96

static const char *TAG = "http";
static volatile bool s_ota_busy;

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static bool authorized(httpd_req_t *req)
{
    char auth[AUTH_HDR_MAX];
    bool ok = httpd_req_get_hdr_value_str(req, "Authorization", auth, sizeof(auth)) == ESP_OK &&
              pebble_config_check_bearer(auth);
    memset(auth, 0, sizeof(auth));
    if (!ok) {
        ESP_LOGW(TAG, "unauthorized %s", req->uri);
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
        send_json(req, "401 Unauthorized", "{\"ok\":false,\"error\":\"unauthorized\"}");
    }
    return ok;
}

static esp_err_t info_get(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char *json = pebble_info_json(true);
    esp_err_t r = send_json(req, "200 OK", json ? json : "{}");
    free(json);
    return r;
}

/* Development: GET /bench runs the same redraw benchmark as the console's pebble.bench. */
static esp_err_t bench_get(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char *json = pebble_debug_bench();
    esp_err_t r = send_json(req, "200 OK", json ? json : "{}");
    free(json);
    return r;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    send_json(req, "200 OK", "{\"ok\":true}");
    ESP_LOGI(TAG, "reboot requested");
    pebble_reboot_later(500);
    return ESP_OK;
}

/* POST /provision/ble: start BLE provisioning (reboots into it unless it is already running). */
static esp_err_t ble_prov_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char body[48];
    snprintf(body, sizeof(body), "{\"ok\":true,\"ble\":\"%s\"}", pebble_ble_prov_request());
    return send_json(req, "200 OK", body);
}

static esp_err_t ota_fail(httpd_req_t *req, esp_ota_handle_t h, const char *status, const char *msg)
{
    ESP_LOGE(TAG, "OTA failed: %s", msg);
    if (h) {
        esp_ota_abort(h);
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", msg);
    send_json(req, status, body);
    pebble_net_set_ps(true);
    pebble_power_hold(false);
    pebble_ui_ota_end();
    s_ota_busy = false;
    return ESP_OK;
}

/* The app descriptor follows the image header and the first segment header. */
static bool check_app_desc(const uint8_t *buf, size_t len)
{
    size_t off = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
    if (len < off + sizeof(esp_app_desc_t)) {
        return false;
    }
    const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + off);
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return false;
    }
    const esp_app_desc_t *me = esp_app_get_description();
    if (strncmp(d->project_name, me->project_name, sizeof(d->project_name)) != 0) {
        ESP_LOGE(TAG, "image is for project '%.32s'", d->project_name);
        return false;
    }
    ESP_LOGI(TAG, "incoming image %.32s %.32s", d->project_name, d->version);
    return true;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    if (s_ota_busy) {
        return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"OTA already running\"}");
    }
    const esp_partition_t *dst = esp_ota_get_next_update_partition(NULL);
    size_t total = req->content_len;
    if (!dst) {
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"no OTA partition\"}");
    }
    if (total < 1024 || total > dst->size) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad image size\"}");
    }
    s_ota_busy = true;
    int64_t t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "OTA %u bytes -> %s", (unsigned)total, dst->label);
    pebble_net_set_ps(false);
    pebble_power_hold(true);
    pebble_ui_ota_begin();

    uint8_t *buf = malloc(OTA_CHUNK);
    if (!buf) {
        return ota_fail(req, 0, "500 Internal Server Error", "no memory");
    }
    esp_ota_handle_t h = 0;
    size_t got = 0;
    int last_pct = -1;
    int timeouts = 0;
    while (got < total) {
        int n = httpd_req_recv(req, (char *)buf, total - got < OTA_CHUNK ? total - got : OTA_CHUNK);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) {
            continue;
        }
        if (n <= 0) {
            free(buf);
            return ota_fail(req, h, "400 Bad Request", "receive failed");
        }
        timeouts = 0;
        while (got == 0 && n < 512 && (size_t)n < total) { /* need the app descriptor in one piece */
            int m = httpd_req_recv(req, (char *)buf + n, 512 - n);
            if (m == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            if (m <= 0) {
                free(buf);
                return ota_fail(req, h, "400 Bad Request", "receive failed");
            }
            n += m;
        }
        if (got == 0) {
            if (!check_app_desc(buf, n)) {
                free(buf);
                return ota_fail(req, h, "400 Bad Request", "not an agentpebble app image");
            }
            esp_err_t err = esp_ota_begin(dst, total, &h);
            if (err != ESP_OK) {
                free(buf);
                return ota_fail(req, 0, "500 Internal Server Error", esp_err_to_name(err));
            }
        }
        esp_err_t err = esp_ota_write(h, buf, n);
        if (err != ESP_OK) {
            free(buf);
            return ota_fail(req, h, "500 Internal Server Error", esp_err_to_name(err));
        }
        got += n;
        int pct = (int)((uint64_t)got * 100 / total);
        if (pct != last_pct) {
            last_pct = pct;
            pebble_ui_ota_progress(pct);
        }
    }
    free(buf);

    esp_err_t err = esp_ota_end(h);
    if (err != ESP_OK) {
        return ota_fail(req, 0, "400 Bad Request",
                        err == ESP_ERR_OTA_VALIDATE_FAILED ? "image validation failed" : esp_err_to_name(err));
    }
    err = esp_ota_set_boot_partition(dst);
    if (err != ESP_OK) {
        return ota_fail(req, 0, "500 Internal Server Error", esp_err_to_name(err));
    }
    unsigned ms = (unsigned)((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "OTA ok: %u bytes in %u ms, rebooting into %s", (unsigned)total, ms, dst->label);
    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"partition\":\"%s\",\"bytes\":%u,\"ms\":%u}", dst->label,
             (unsigned)total, ms);
    send_json(req, "200 OK", body);
    pebble_reboot_later(800);
    return ESP_OK;
}

#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
/* ---------------------------------------------------- development endpoints */

static bool query(httpd_req_t *req, const char *key, char *out, size_t len)
{
    char q[96];
    return httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, key, out, len) == ESP_OK;
}

/* POST /debug/crash?kind=panic|abort|wdt: crash on purpose to test crash reports. */
static esp_err_t debug_crash_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char kind[12] = "panic";
    query(req, "kind", kind, sizeof(kind));
    if (!pebble_crash_debug_trigger(kind)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"kind is panic, abort or wdt\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* POST /debug/sound?cue=done|attention|error: play a cue through the HAL, as the app would. */
static esp_err_t debug_sound_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    static const char *const names[] = {"none", "done", "attention", "error"};
    char cue[12] = "";
    query(req, "cue", cue, sizeof(cue));
    for (int i = 1; i < 4; i++) {
        if (strcmp(cue, names[i]) == 0) {
            if (!pebble_hal()->play_sound) {
                return send_json(req, "501 Not Implemented", "{\"ok\":false,\"error\":\"no speaker\"}");
            }
            pebble_hal()->play_sound((pebble_sound_t)i);
            return send_json(req, "200 OK", "{\"ok\":true}");
        }
    }
    return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"cue is done, attention or error\"}");
}

/* POST /debug/wake: the same call the IMU makes on a pick-up. */
static esp_err_t debug_wake_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    pebble_lvgl_lock();
    pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
    pebble_lvgl_unlock();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* POST /debug/ptt?ms=N: hold the app's push-to-talk for N ms (voice.start, mic, voice.end), as a
 * finger on the mic button would. Blocks the HTTP server for that long. ?state=down / ?state=up
 * press and release without blocking (to read /info meanwhile). */
static esp_err_t debug_ptt_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char v[12] = "";
    if (query(req, "state", v, sizeof(v)) && v[0]) {
        bool down = strcmp(v, "down") == 0;
        pebble_lvgl_lock();
        bool r = pebble_app_on_ptt(down);
        pebble_lvgl_unlock();
        return send_json(req, r ? "200 OK" : "409 Conflict", r ? "{\"ok\":true}" : "{\"ok\":false}");
    }
    query(req, "ms", v, sizeof(v));
    int ms = atoi(v);
    if (ms < 100 || ms > 31000) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"ms is 100..31000\"}");
    }
    pebble_lvgl_lock();
    bool ok = pebble_app_on_ptt(true);
    pebble_lvgl_unlock();
    if (ok) {
        vTaskDelay(pdMS_TO_TICKS(ms));
        pebble_lvgl_lock();
        pebble_app_on_ptt(false);
        pebble_lvgl_unlock();
    }
    return send_json(req, ok ? "200 OK" : "409 Conflict",
                     ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"voice not available\"}");
}

/* POST /debug/bridge?value=auto|host:port: point the device at another bridge (persisted, like
 * `pebble provision` with only "bridge") and reconnect. For test servers; restore "auto" after. */
static esp_err_t debug_bridge_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char v[PEBBLE_BRIDGE_MAX + 1] = "";
    query(req, "value", v, sizeof(v));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "bridge", v);
    const char *err = NULL;
    esp_err_t r = pebble_config_provision(o, &err);
    cJSON_Delete(o);
    if (r != ESP_OK) {
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", err ? err : "invalid");
        return send_json(req, "400 Bad Request", buf);
    }
    pebble_bridge_restart();
    return send_json(req, "200 OK", "{\"ok\":true}");
}

/* GET /debug/kv?key=k reads one app setting; POST /debug/kv?key=k&value=v writes it. */
static esp_err_t debug_kv(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char key[16] = "", val[48] = "";
    if (!query(req, "key", key, sizeof(key)) || !key[0]) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"key required\"}");
    }
    bool ok;
    if (req->method == HTTP_POST) {
        ok = query(req, "value", val, sizeof(val)) && pebble_kv_set(key, val);
    } else {
        ok = pebble_kv_get(key, val, sizeof(val));
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    cJSON_AddStringToObject(o, "key", key);
    if (ok) {
        cJSON_AddStringToObject(o, "value", val);
    }
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    esp_err_t r = send_json(req, ok ? "200 OK" : "404 Not Found", json ? json : "{}");
    free(json);
    return r;
}

/* POST /debug/reg?dev=imu&reg=0x08[&val=0x03]: raw board register access for bring-up. */
static esp_err_t debug_reg_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    char dev[8] = "", reg[8] = "", val[8] = "";
    query(req, "dev", dev, sizeof(dev));
    query(req, "reg", reg, sizeof(reg));
    int v = query(req, "val", val, sizeof(val)) ? (int)strtol(val, NULL, 0) : -1;
    uint8_t out = 0;
    if (!reg[0] || !pebble_board_debug_reg(dev, (uint8_t)strtol(reg, NULL, 0), v, &out)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false}");
    }
    char body[48];
    snprintf(body, sizeof(body), "{\"ok\":true,\"value\":\"0x%02x\"}", out);
    return send_json(req, "200 OK", body);
}
#endif

void pebble_http_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 10;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 14;
    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return;
    }
    const httpd_uri_t uris[] = {
        {.uri = "/info", .method = HTTP_GET, .handler = info_get},
        {.uri = "/ota", .method = HTTP_POST, .handler = ota_post},
        {.uri = "/reboot", .method = HTTP_POST, .handler = reboot_post},
        {.uri = "/bench", .method = HTTP_GET, .handler = bench_get},
        {.uri = "/provision/ble", .method = HTTP_POST, .handler = ble_prov_post},
#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
        {.uri = "/debug/crash", .method = HTTP_POST, .handler = debug_crash_post},
        {.uri = "/debug/sound", .method = HTTP_POST, .handler = debug_sound_post},
        {.uri = "/debug/wake", .method = HTTP_POST, .handler = debug_wake_post},
        {.uri = "/debug/kv", .method = HTTP_GET, .handler = debug_kv},
        {.uri = "/debug/kv", .method = HTTP_POST, .handler = debug_kv},
        {.uri = "/debug/reg", .method = HTTP_POST, .handler = debug_reg_post},
        {.uri = "/debug/ptt", .method = HTTP_POST, .handler = debug_ptt_post},
        {.uri = "/debug/bridge", .method = HTTP_POST, .handler = debug_bridge_post},
#endif
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(srv, &uris[i]);
    }
    ESP_LOGI(TAG, "listening on :80");
}
