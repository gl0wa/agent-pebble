/*
 * Device HTTP management API, transport v2 (docs/protocol.md "HTTP management", design review #6/#7).
 *
 *   POST /challenge      {"nonce":"<32 hex>"} -> {"challenge":"<32 hex>","mac":"<challenge_mac>"}
 *   POST /info | /ota | /reboot | /provision/ble   signed requests, signed responses (X-Pebble-MAC)
 *   POST /debug {"op":…}  only with CONFIG_PEBBLE_DEBUG_ENDPOINTS (developer profile)
 *
 * A challenge lives 30 s, is single-use, at most 4 are outstanding and none survive a reboot. A
 * request is admitted only after its HMAC over (ids, challenge, method, target, exact length, body
 * digest, flags) verifies; the challenge is consumed before acting and the body must hash to the
 * signed digest. Targets are a fixed allowlist with no query strings.
 *
 * One server task handles one request per connection (Connection: close), which makes it the single
 * management worker (M3). Every connection gets an absolute deadline enforced in a recv override:
 * 10 s for the headers, then per route (5 s for small bodies, 180 s for an OTA upload), with a 10 s
 * idle limit per read.
 *
 * Limitation: ESP-IDF's header accessor returns the first of duplicate headers; every value we use
 * is covered by the request MAC, and Transfer-/Content-Encoding are rejected.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pebble_http_auth.h"
#include "pebble_platform.h"

#define MAX_CHALLENGES   4
#define CHALLENGE_TTL_US (30 * 1000000LL)
#define HEADER_DL_US     (10 * 1000000LL)
#define SMALL_DL_US      (5 * 1000000LL)
#define OTA_DL_US        (180 * 1000000LL)
#define IDLE_MS          10000
#define SMALL_BODY_MAX   1024
#define MAX_SOCKS        4

static const char *TAG = "http";

typedef struct {
    uint8_t value[16];
    int64_t expires; /* 0 = free slot */
} challenge_t;

typedef struct {
    int fd;
    int64_t deadline;
} sock_dl_t;

/* Touched only by the server task (handlers, open/close hooks and recv run there). */
static challenge_t s_chal[MAX_CHALLENGES];
static sock_dl_t s_socks[MAX_SOCKS];

typedef struct {
    uint8_t k_admin[PEBBLE_KEY_LEN];
    char req_sha[PEBBLE_MAC_HEX + 1];  /* sha256 of the canonical request string */
    char body_sha[PEBBLE_MAC_HEX + 1]; /* signed body digest */
    char flags[16];
    char mac_hdr[PEBBLE_MAC_HEX + 1];  /* must outlive the response send */
    size_t length;
} auth_t;

/* --------------------------------------------------------------- deadlines */

static sock_dl_t *sock_slot(int fd)
{
    for (int i = 0; i < MAX_SOCKS; i++) {
        if (s_socks[i].fd == fd) {
            return &s_socks[i];
        }
    }
    return NULL;
}

static void set_deadline(httpd_req_t *req, int64_t from_now_us)
{
    sock_dl_t *s = sock_slot(httpd_req_to_sockfd(req));
    if (s) {
        s->deadline = esp_timer_get_time() + from_now_us;
    }
}

static int dl_recv(httpd_handle_t hd, int fd, char *buf, size_t len, int flags)
{
    sock_dl_t *s = sock_slot(fd);
    int64_t left = s ? s->deadline - esp_timer_get_time() : 0;
    if (left <= 0) {
        return HTTPD_SOCK_ERR_FAIL; /* absolute deadline passed: drop the connection */
    }
    int64_t ms = left / 1000 < IDLE_MS ? left / 1000 + 1 : IDLE_MS;
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int r = recv(fd, buf, len, flags);
    if (r < 0) {
        return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? HTTPD_SOCK_ERR_TIMEOUT
                                                                           : HTTPD_SOCK_ERR_FAIL;
    }
    return r;
}

static esp_err_t on_open(httpd_handle_t hd, int fd)
{
    sock_dl_t *s = sock_slot(-1);
    if (!s) {
        return ESP_FAIL; /* more sockets than slots: refuse */
    }
    s->fd = fd;
    s->deadline = esp_timer_get_time() + HEADER_DL_US;
    httpd_sess_set_recv_override(hd, fd, dl_recv);
    return ESP_OK;
}

static void on_close(httpd_handle_t hd, int fd)
{
    sock_dl_t *s = sock_slot(fd);
    if (s) {
        s->fd = -1;
    }
    close(fd);
}

/* ------------------------------------------------------------------ replies */

static esp_err_t send_raw(httpd_req_t *req, int status, const char *json)
{
    static const struct {
        int code;
        const char *text;
    } k_status[] = {{200, "200 OK"},           {400, "400 Bad Request"},        {401, "401 Unauthorized"},
                    {403, "403 Forbidden"},    {404, "404 Not Found"},          {409, "409 Conflict"},
                    {413, "413 Payload Too Large"}, {429, "429 Too Many Requests"}, {500, "500 Internal Server Error"},
                    {501, "501 Not Implemented"}};
    const char *st = "500 Internal Server Error";
    for (size_t i = 0; i < sizeof(k_status) / sizeof(k_status[0]); i++) {
        if (k_status[i].code == status) {
            st = k_status[i].text;
        }
    }
    httpd_resp_set_status(req, st);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    esp_err_t r = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
    return r;
}

/* Before authentication: no MAC (the client treats it as a failure). */
static esp_err_t reject(httpd_req_t *req, int status, const char *msg)
{
    ESP_LOGW(TAG, "%s %s: %s", req->uri, status == 401 ? "unauthorized" : "rejected", msg);
    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", msg);
    return send_raw(req, status, body);
}

/* After authentication: X-Pebble-MAC binds the request, status and exact body bytes. */
static esp_err_t send_signed(httpd_req_t *req, auth_t *a, int status, const char *json)
{
    char sha[PEBBLE_MAC_HEX + 1];
    pebble_sha256_hex(json, strlen(json), sha);
    if (!pebble_http_response_mac(a->k_admin, a->req_sha, status, sha, a->mac_hdr)) {
        return send_raw(req, 500, "{\"ok\":false,\"error\":\"mac\"}");
    }
    httpd_resp_set_hdr(req, "X-Pebble-MAC", a->mac_hdr);
    return send_raw(req, status, json);
}

static esp_err_t signed_error(httpd_req_t *req, auth_t *a, int status, const char *msg)
{
    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", msg);
    return send_signed(req, a, status, body);
}

/* ------------------------------------------------------------ request rules */

static bool header(httpd_req_t *req, const char *name, char *out, size_t len)
{
    return httpd_req_get_hdr_value_str(req, name, out, len) == ESP_OK; /* truncation is an error */
}

/* Common framing checks: allowlisted target, no transfer coding, exact canonical Content-Length. */
static const char *framing_error(httpd_req_t *req)
{
    char v[24];
    if (!pebble_http_target_ok(req->uri)) {
        return "bad target";
    }
    if (httpd_req_get_hdr_value_len(req, "Transfer-Encoding") || httpd_req_get_hdr_value_len(req, "Content-Encoding")) {
        return "transfer or content encoding";
    }
    if (!header(req, "Content-Length", v, sizeof(v)) || !v[0] || (v[0] == '0' && v[1]) ||
        strspn(v, "0123456789") != strlen(v) || strlen(v) > 9 || (size_t)atol(v) != req->content_len) {
        return "exact Content-Length required";
    }
    return NULL;
}

static void expire_challenges(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (s_chal[i].expires && s_chal[i].expires <= now) {
            memset(&s_chal[i], 0, sizeof(s_chal[i]));
        }
    }
}

static int find_challenge(const uint8_t c[16])
{
    expire_challenges();
    int hit = -1;
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (s_chal[i].expires && pebble_ct_eq(s_chal[i].value, c, 16)) {
            hit = i;
        }
    }
    return hit;
}

/* Authenticates a signed request from its headers. On failure the reply has been sent. */
static bool authorize(httpd_req_t *req, auth_t *a)
{
    const char *ferr = framing_error(req);
    if (ferr) {
        reject(req, 400, ferr);
        return false;
    }
    char auth[192], id[PEBBLE_ID_HEX + 1], chal_hex[PEBBLE_ID_HEX + 1], sig[PEBBLE_MAC_HEX + 1];
    if (!header(req, "Authorization", auth, sizeof(auth)) || !pebble_http_parse_auth(auth, id, chal_hex, sig) ||
        !header(req, "X-Content-SHA256", a->body_sha, sizeof(a->body_sha)) ||
        !pebble_is_lhex(a->body_sha, PEBBLE_MAC_HEX) || !header(req, "X-Pebble-Flags", a->flags, sizeof(a->flags))) {
        reject(req, 401, "Pebble-HMAC authorization required");
        return false;
    }
    pebble_rec_t rec;
    pebble_config_record(&rec);
    char dev[33], bid[33];
    pebble_hex(rec.device_id, 16, dev);
    pebble_hex(rec.bridge_id, 16, bid);
    memcpy(a->k_admin, rec.k_admin, sizeof(a->k_admin));
    bool enrolled = rec.gen > 0;
    memset(&rec, 0, sizeof(rec));
    if (!enrolled) {
        reject(req, 409, "not enrolled");
        return false;
    }
    uint8_t c[16];
    int slot = pebble_unhex(chal_hex, c, sizeof(c)) ? find_challenge(c) : -1;
    a->length = req->content_len;
    char in[PEBBLE_REQ_INPUT_MAX], mac[PEBBLE_MAC_HEX + 1];
    size_t n = pebble_http_request_input(in, sizeof(in), bid, dev, chal_hex, "POST", req->uri, a->length,
                                         a->body_sha, a->flags);
    bool ok = n && strcmp(id, dev) == 0 && slot >= 0 && pebble_hmac_hex(a->k_admin, in, n, mac) &&
              pebble_ct_eq(mac, sig, PEBBLE_MAC_HEX);
    if (!ok) {
        reject(req, 401, slot < 0 ? "unknown or expired challenge" : "bad signature");
        return false;
    }
    memset(&s_chal[slot], 0, sizeof(s_chal[slot])); /* consumed before acting */
    pebble_sha256_hex(in, n, a->req_sha);
    return true;
}

/* Reads a small signed body (with a deadline) and checks it against the signed digest. */
static bool read_body(httpd_req_t *req, auth_t *a, char *buf, size_t cap)
{
    if (a->length >= cap) {
        signed_error(req, a, 413, "body too large");
        return false;
    }
    set_deadline(req, SMALL_DL_US);
    size_t got = 0;
    while (got < a->length) {
        int r = httpd_req_recv(req, buf + got, a->length - got);
        if (r <= 0) {
            signed_error(req, a, 400, "receive failed");
            return false;
        }
        got += (size_t)r;
    }
    buf[got] = 0;
    char sha[PEBBLE_MAC_HEX + 1];
    pebble_sha256_hex(buf, got, sha);
    if (!pebble_ct_eq(sha, a->body_sha, PEBBLE_MAC_HEX)) {
        signed_error(req, a, 400, "body digest mismatch");
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------- routes */

static esp_err_t challenge_post(httpd_req_t *req)
{
    const char *ferr = framing_error(req);
    if (ferr) {
        return reject(req, 400, ferr);
    }
    if (req->content_len > 128) {
        return reject(req, 413, "body too large");
    }
    char body[129];
    set_deadline(req, SMALL_DL_US);
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) {
            return reject(req, 400, "receive failed");
        }
        got += (size_t)r;
    }
    body[got] = 0;
    cJSON *o = cJSON_ParseWithLength(body, got);
    const cJSON *nonce = cJSON_GetObjectItemCaseSensitive(o, "nonce");
    bool nonce_ok = cJSON_IsString(nonce) && pebble_is_lhex(nonce->valuestring, PEBBLE_ID_HEX);
    char nonce_hex[PEBBLE_ID_HEX + 1] = "";
    if (nonce_ok) {
        strcpy(nonce_hex, nonce->valuestring);
    }
    cJSON_Delete(o);
    if (!nonce_ok) {
        return reject(req, 400, "nonce must be 32 hex");
    }
    pebble_rec_t rec;
    pebble_config_record(&rec);
    if (!rec.gen) {
        memset(&rec, 0, sizeof(rec));
        return reject(req, 409, "not enrolled");
    }
    int slot = -1;
    expire_challenges();
    for (int i = 0; i < MAX_CHALLENGES && slot < 0; i++) {
        if (!s_chal[i].expires) {
            slot = i;
        }
    }
    if (slot < 0) {
        memset(&rec, 0, sizeof(rec));
        return reject(req, 429, "too many outstanding challenges");
    }
    esp_fill_random(s_chal[slot].value, 16);
    s_chal[slot].expires = esp_timer_get_time() + CHALLENGE_TTL_US;
    char dev[33], bid[33], chal[33], mac[PEBBLE_MAC_HEX + 1];
    pebble_hex(rec.device_id, 16, dev);
    pebble_hex(rec.bridge_id, 16, bid);
    pebble_hex(s_chal[slot].value, 16, chal);
    bool ok = pebble_http_challenge_mac(rec.k_admin, bid, dev, nonce_hex, chal, mac);
    memset(&rec, 0, sizeof(rec));
    if (!ok) {
        memset(&s_chal[slot], 0, sizeof(s_chal[slot]));
        return reject(req, 500, "mac");
    }
    char out[160];
    snprintf(out, sizeof(out), "{\"challenge\":\"%s\",\"mac\":\"%s\"}", chal, mac);
    return send_raw(req, 200, out);
}

static esp_err_t info_post(httpd_req_t *req)
{
    auth_t a;
    char body[SMALL_BODY_MAX];
    if (!authorize(req, &a) || !read_body(req, &a, body, sizeof(body))) {
        return ESP_OK;
    }
    char *json = pebble_info_json(true);
    esp_err_t r = json ? send_signed(req, &a, 200, json) : signed_error(req, &a, 500, "no memory");
    free(json);
    memset(&a, 0, sizeof(a));
    return r;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    auth_t a;
    char body[SMALL_BODY_MAX];
    if (!authorize(req, &a) || !read_body(req, &a, body, sizeof(body))) {
        return ESP_OK;
    }
    if (pebble_ota_busy()) {
        return signed_error(req, &a, 409, "OTA running");
    }
    send_signed(req, &a, 200, "{\"ok\":true}");
    memset(&a, 0, sizeof(a));
    ESP_LOGI(TAG, "reboot requested");
    pebble_reboot_later(500);
    return ESP_OK;
}

static esp_err_t ble_prov_post(httpd_req_t *req)
{
    auth_t a;
    char body[SMALL_BODY_MAX];
    if (!authorize(req, &a) || !read_body(req, &a, body, sizeof(body))) {
        return ESP_OK;
    }
    char out[48];
    snprintf(out, sizeof(out), "{\"ok\":true,\"ble\":\"%s\"}", pebble_ble_prov_request());
    esp_err_t r = send_signed(req, &a, 200, out);
    memset(&a, 0, sizeof(a));
    return r;
}

/* One idle period without data, or the absolute deadline (enforced in dl_recv), ends the upload. */
static int ota_recv(void *ctx, uint8_t *buf, size_t len)
{
    int r = httpd_req_recv(ctx, (char *)buf, len);
    return r > 0 ? r : -1;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    auth_t a;
    if (!authorize(req, &a)) {
        return ESP_OK;
    }
    bool downgrade = strcmp(a.flags, "allow-downgrade") == 0;
#if !CONFIG_PEBBLE_ALLOW_DOWNGRADE
    if (downgrade) {
        return signed_error(req, &a, 403, "allow-downgrade needs a developer build");
    }
#endif
    set_deadline(req, OTA_DL_US);
    char body[160];
    int status = pebble_ota_run(a.length, a.body_sha, downgrade, ota_recv, req, body, sizeof(body));
    send_signed(req, &a, status, body);
    memset(&a, 0, sizeof(a));
    if (status == 200) {
        pebble_reboot_later(800);
    }
    return ESP_OK;
}

#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
/* ---------------------------------------------- developer profile: POST /debug */

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static int debug_op(const cJSON *o, char *out, size_t n)
{
    const char *op = jstr(o, "op");
    snprintf(out, n, "{\"ok\":true}");
    if (strcmp(op, "crash") == 0) {
        const char *kind = jstr(o, "kind");
        if (!pebble_crash_debug_trigger(kind[0] ? kind : "panic")) {
            snprintf(out, n, "{\"ok\":false,\"error\":\"kind is panic, abort or wdt\"}");
            return 400;
        }
        return 200;
    }
    if (strcmp(op, "sound") == 0) {
        static const char *const names[] = {"none", "done", "attention", "error"};
        for (int i = 1; i < 4; i++) {
            if (strcmp(jstr(o, "cue"), names[i]) == 0 && pebble_hal()->play_sound) {
                pebble_hal()->play_sound((pebble_sound_t)i);
                return 200;
            }
        }
        snprintf(out, n, "{\"ok\":false,\"error\":\"cue is done, attention or error\"}");
        return 400;
    }
    if (strcmp(op, "wake") == 0) {
        pebble_lvgl_lock();
        pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
        pebble_lvgl_unlock();
        return 200;
    }
    if (strcmp(op, "bench") == 0) {
        char *j = pebble_debug_bench();
        snprintf(out, n, "%s", j ? j : "{}");
        free(j);
        return 200;
    }
    if (strcmp(op, "kv") == 0) {
        const char *key = jstr(o, "key");
        const cJSON *val = cJSON_GetObjectItemCaseSensitive(o, "value");
        char v[48] = "";
        bool ok = cJSON_IsString(val) ? pebble_kv_set(key, val->valuestring) && strlcpy(v, val->valuestring, sizeof(v))
                                      : pebble_kv_get(key, v, sizeof(v));
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "ok", ok);
        cJSON_AddStringToObject(r, "key", key);
        if (ok) {
            cJSON_AddStringToObject(r, "value", v);
        }
        char *s = cJSON_PrintUnformatted(r);
        cJSON_Delete(r);
        snprintf(out, n, "%s", s ? s : "{}");
        cJSON_free(s);
        return ok ? 200 : 404;
    }
    if (strcmp(op, "ptt") == 0) {
        const char *state = jstr(o, "state");
        const cJSON *ms = cJSON_GetObjectItemCaseSensitive(o, "ms");
        bool ok;
        pebble_lvgl_lock();
        ok = pebble_app_on_ptt(state[0] ? strcmp(state, "down") == 0 : true);
        pebble_lvgl_unlock();
        if (!state[0] && ok) {
            int d = cJSON_IsNumber(ms) ? ms->valueint : 0;
            vTaskDelay(pdMS_TO_TICKS(d < 100 ? 100 : d > 31000 ? 31000 : d));
            pebble_lvgl_lock();
            pebble_app_on_ptt(false);
            pebble_lvgl_unlock();
        }
        if (!ok) {
            snprintf(out, n, "{\"ok\":false,\"error\":\"voice not available\"}");
        }
        return ok ? 200 : 409;
    }
    if (strcmp(op, "bridge") == 0) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "bridge", jstr(o, "value"));
        const char *err = "invalid";
        esp_err_t r = pebble_config_provision(p, &err);
        cJSON_Delete(p);
        if (r != ESP_OK) {
            snprintf(out, n, "{\"ok\":false,\"error\":\"%s\"}", err);
            return 400;
        }
        pebble_bridge_restart();
        return 200;
    }
    snprintf(out, n, "{\"ok\":false,\"error\":\"unknown op\"}");
    return 404;
}

static esp_err_t debug_post(httpd_req_t *req)
{
    auth_t a;
    char body[SMALL_BODY_MAX];
    if (!authorize(req, &a) || !read_body(req, &a, body, sizeof(body))) {
        return ESP_OK;
    }
    cJSON *o = cJSON_Parse(body);
    char out[256];
    int status = cJSON_IsObject(o) ? debug_op(o, out, sizeof(out)) : 400;
    if (!cJSON_IsObject(o)) {
        snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"expected a JSON object\"}");
    }
    cJSON_Delete(o);
    esp_err_t r = send_signed(req, &a, status, out);
    memset(&a, 0, sizeof(a));
    return r;
}
#endif

void pebble_http_start(void)
{
    for (int i = 0; i < MAX_SOCKS; i++) {
        s_socks[i].fd = -1;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = IDLE_MS / 1000;
    cfg.send_wait_timeout = 10;
    cfg.max_open_sockets = MAX_SOCKS - 1; /* one spare slot while LRU purge closes the oldest */
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 6;
    cfg.open_fn = on_open;
    cfg.close_fn = on_close;
    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return;
    }
    const httpd_uri_t uris[] = {
        {.uri = "/challenge", .method = HTTP_POST, .handler = challenge_post},
        {.uri = "/info", .method = HTTP_POST, .handler = info_post},
        {.uri = "/ota", .method = HTTP_POST, .handler = ota_post},
        {.uri = "/reboot", .method = HTTP_POST, .handler = reboot_post},
        {.uri = "/provision/ble", .method = HTTP_POST, .handler = ble_prov_post},
#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
        {.uri = "/debug", .method = HTTP_POST, .handler = debug_post},
#endif
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(srv, &uris[i]);
    }
#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
    ESP_LOGW(TAG, "listening on :80 (transport v2 management, DEBUG ENDPOINTS ON)");
#else
    ESP_LOGI(TAG, "listening on :80 (transport v2 management)");
#endif
}
