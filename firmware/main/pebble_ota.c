/*
 * Signed OTA and image validity (docs/protocol.md "OTA", design review #8-#10).
 *
 * Upload order: stream the exact signed length into the inactive slot while hashing; require that
 * length and the signed digest; esp_ota_end (RSA-PSS-3072 check against the running app's key when
 * signed apps are on); esp_image_verify must report exactly the uploaded length; then the board id and
 * version floor from the verified slot's pebble_app_desc_t; only then esp_ota_set_boot_partition.
 *
 * Validity: a PENDING_VERIFY image is marked valid after 30 s of sustained local health AND a completed
 * v2 bridge session or a local confirmation (USB console). It rolls back at 120 s if it is still not
 * healthy. A healthy but unconfirmed image stays pending: the next reboot returns to the previous slot.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "pebble_http_auth.h"
#include "pebble_platform.h"

#ifndef PEBBLE_FW_SEQ
#error "PEBBLE_FW_SEQ must come from main/CMakeLists.txt"
#endif

#define OTA_CHUNK          8192
#define HEALTHY_FOR_US     (30 * 1000000LL)
#define ROLLBACK_AT_US     (120 * 1000000LL)
#define UI_STALL_US        (3 * 1000000LL)
#define HEAP_MIN_FREE      (10 * 1024)
#define HEAP_MIN_BLOCK     (4 * 1024)
#define DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

static const char *TAG = "ota";

/* The custom app descriptor: the linker places .rodata_custom_desc right after esp_app_desc_t. */
__attribute__((section(".rodata_custom_desc"), used)) const pebble_app_desc_t pebble_app_desc = {
    .magic = {'P', 'B', 'D', 'S'},
    .ver = 1,
    .board_id = PEBBLE_BOARD_ID,
    .seq = PEBBLE_FW_SEQ,
};

_Static_assert(sizeof(pebble_app_desc_t) == 36, "pebble_app_desc_t is a wire format");

static volatile bool s_busy;
static bool s_pending, s_session_ok, s_local_ok, s_unconfirmed_logged;
static const char *s_confirm_how = "";
static int64_t s_healthy_since;
static esp_timer_handle_t s_timer;
static char s_result[48] = "";

bool pebble_ota_busy(void)
{
    return s_busy;
}

/* ------------------------------------------------------------------ validity */

static bool healthy(int64_t now)
{
    int64_t ui = pebble_lvgl_last_loop_us();
    return ui > 0 && now - ui < UI_STALL_US && heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= HEAP_MIN_FREE &&
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= HEAP_MIN_BLOCK;
}

static void mark_valid(void)
{
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    snprintf(s_result, sizeof(s_result), "valid (%s): %s", s_session_ok ? "v2 session" : s_confirm_how,
             esp_err_to_name(e));
    ESP_LOGI(TAG, "image %s", s_result);
    if (e == ESP_OK) {
        s_pending = false;
        pebble_config_raise_seq_floor(pebble_app_desc.seq); /* only after the running app is valid */
        esp_timer_stop(s_timer);
    }
}

static void validity_cb(void *arg)
{
    int64_t now = esp_timer_get_time();
    if (!s_pending) {
        return;
    }
    if (healthy(now)) {
        if (!s_healthy_since) {
            s_healthy_since = now;
        }
    } else {
        s_healthy_since = 0;
    }
    bool sustained = s_healthy_since && now - s_healthy_since >= HEALTHY_FOR_US;
    if (sustained && (s_session_ok || s_local_ok)) {
        mark_valid();
    } else if (!sustained && now >= ROLLBACK_AT_US) {
        ESP_LOGE(TAG, "image still unhealthy after 120 s: rolling back");
        esp_err_t e = esp_ota_mark_app_invalid_rollback_and_reboot(); /* returns only on failure */
        snprintf(s_result, sizeof(s_result), "rollback failed: %s", esp_err_to_name(e));
        ESP_LOGE(TAG, "%s", s_result);
        s_pending = false;
        esp_timer_stop(s_timer);
    } else if (sustained && now >= ROLLBACK_AT_US && !s_unconfirmed_logged) {
        s_unconfirmed_logged = true;
        ESP_LOGW(TAG, "healthy but unconfirmed: needs a v2 bridge session or pebble.confirm (reboot rolls back)");
    }
}

void pebble_ota_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &st);
    ESP_LOGI(TAG, "app %.4s v%" PRIu32 " board %s seq %" PRIu32 ", floor %" PRIu32, pebble_app_desc.magic,
             pebble_app_desc.ver, pebble_app_desc.board_id, pebble_app_desc.seq, pebble_config_seq_floor());
    if (st != ESP_OTA_IMG_PENDING_VERIFY) {
        /* Reconcile the floor after an interrupted write: this image is trusted and running. */
        pebble_config_raise_seq_floor(pebble_app_desc.seq);
        return;
    }
    s_pending = true;
    strcpy(s_result, "pending_verify");
    const esp_timer_create_args_t args = {.callback = validity_cb, .name = "validity"};
    esp_timer_create(&args, &s_timer);
    esp_timer_start_periodic(s_timer, 1000000);
}

void pebble_ota_local_confirm(const char *how)
{
    if (s_pending && !s_local_ok) {
        ESP_LOGI(TAG, "local confirmation (%s)", how);
    }
    s_confirm_how = how;
    s_local_ok = true;
}

void pebble_ota_session_ok(void)
{
    s_session_ok = true;
}

void pebble_ota_json(cJSON *o)
{
    cJSON *j = cJSON_AddObjectToObject(o, "ota");
    cJSON_AddNumberToObject(j, "seq", pebble_app_desc.seq);
    cJSON_AddNumberToObject(j, "floor", pebble_config_seq_floor());
    cJSON_AddStringToObject(j, "board", pebble_app_desc.board_id);
    cJSON_AddBoolToObject(j, "pending", s_pending);
    cJSON_AddBoolToObject(j, "v2_session", s_session_ok);
    cJSON_AddBoolToObject(j, "local_confirm", s_local_ok);
    cJSON_AddStringToObject(j, "validity", s_result);
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT
    cJSON_AddBoolToObject(j, "signed", true);
#else
    cJSON_AddBoolToObject(j, "signed", false);
#endif
}

/* ------------------------------------------------------------------- upload */

static int finish(char *body, size_t n, int status, const char *msg)
{
    if (status == 200) {
        snprintf(body, n, "%s", msg);
    } else {
        ESP_LOGE(TAG, "OTA rejected: %s", msg);
        snprintf(body, n, "{\"ok\":false,\"error\":\"%s\"}", msg);
    }
    pebble_net_set_ps(true);
    pebble_power_hold(false);
    if (status != 200) {
        pebble_ui_ota_end();
    }
    s_busy = false;
    return status;
}

/* Cheap early rejection from the first bytes; the final decision uses the verified slot. */
static const char *early_check(const uint8_t *buf, size_t len)
{
    if (len < DESC_OFFSET + sizeof(pebble_app_desc_t)) {
        return "image too short";
    }
    const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) +
                                                       sizeof(esp_image_segment_header_t));
    const pebble_app_desc_t *p = (const pebble_app_desc_t *)(buf + DESC_OFFSET);
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD ||
        strncmp(d->project_name, esp_app_get_description()->project_name, sizeof(d->project_name)) != 0) {
        return "not an agentpebble app image";
    }
    if (memcmp(p->magic, "PBDS", 4) != 0 || p->ver != 1) {
        return "image has no pebble descriptor";
    }
    if (strncmp(p->board_id, pebble_app_desc.board_id, sizeof(p->board_id)) != 0) {
        return "image is for another board";
    }
    return NULL;
}

static const char *final_check(const esp_partition_t *dst, size_t length, bool allow_downgrade, int *status)
{
    *status = 400;
    esp_partition_pos_t pos = {.offset = dst->address, .size = (uint32_t)length};
    esp_image_metadata_t md = {0};
    if (esp_image_verify(ESP_IMAGE_VERIFY, &pos, &md) != ESP_OK) {
        return "image verification failed";
    }
    if (md.image_len != length) {
        return "verified length differs from the upload";
    }
    pebble_app_desc_t d;
    if (esp_partition_read(dst, DESC_OFFSET, &d, sizeof(d)) != ESP_OK || memcmp(d.magic, "PBDS", 4) != 0 ||
        d.ver != 1) {
        return "image has no pebble descriptor";
    }
    if (strncmp(d.board_id, pebble_app_desc.board_id, sizeof(d.board_id)) != 0) {
        return "image is for another board";
    }
    uint32_t floor = pebble_config_seq_floor();
    if (pebble_app_desc.seq > floor) {
        floor = pebble_app_desc.seq;
    }
    if (d.seq < floor && !allow_downgrade) {
        *status = 409;
        return "version below the floor";
    }
    ESP_LOGI(TAG, "verified image: board %.24s seq %" PRIu32 " (floor %" PRIu32 ")", d.board_id, d.seq, floor);
    return NULL;
}

int pebble_ota_run(size_t length, const char *sha256_hex, bool allow_downgrade, pebble_ota_recv_fn recv, void *ctx,
                   char *body, size_t body_len)
{
    if (s_busy) {
        snprintf(body, body_len, "{\"ok\":false,\"error\":\"OTA already running\"}");
        return 409;
    }
    const esp_partition_t *dst = esp_ota_get_next_update_partition(NULL);
    if (!dst) {
        snprintf(body, body_len, "{\"ok\":false,\"error\":\"no OTA partition\"}");
        return 500;
    }
    if (length < 4096 || length > dst->size) {
        snprintf(body, body_len, "{\"ok\":false,\"error\":\"bad image size\"}");
        return 400;
    }
    uint8_t want[32];
    if (!pebble_unhex(sha256_hex, want, sizeof(want))) {
        snprintf(body, body_len, "{\"ok\":false,\"error\":\"bad digest\"}");
        return 400;
    }
    s_busy = true;
    int64_t t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "OTA %u bytes -> %s", (unsigned)length, dst->label);
    pebble_net_set_ps(false);
    pebble_power_hold(true);
    pebble_ui_ota_begin();

    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    esp_ota_handle_t h = 0;
    const char *err = buf ? NULL : "no memory";
    int status = buf ? 400 : 500;
    size_t got = 0;
    int last_pct = -1;
    while (!err && got < length) {
        size_t want_n = length - got < OTA_CHUNK ? length - got : OTA_CHUNK;
        size_t n = 0;
        /* The first chunk must hold the descriptors in one piece for the early check. */
        size_t need = got == 0 ? (want_n < 512 ? want_n : 512) : 1;
        while (n < need) {
            int r = recv(ctx, buf + n, want_n - n);
            if (r <= 0) {
                err = "receive failed or deadline passed";
                break;
            }
            n += (size_t)r;
        }
        if (err) {
            break;
        }
        if (got == 0) {
            err = early_check(buf, n);
            esp_err_t e = err ? ESP_OK : esp_ota_begin(dst, length, &h);
            if (!err && e != ESP_OK) {
                err = esp_err_to_name(e);
                status = 500;
            }
            if (err) {
                /* Drain the rest (within the deadline) so the client reads our signed answer instead
                 * of a connection reset in the middle of its upload. */
                for (size_t left = length - n; left > 0;) {
                    int r = recv(ctx, buf, left < OTA_CHUNK ? left : OTA_CHUNK);
                    if (r <= 0) {
                        break;
                    }
                    left -= (size_t)r;
                }
                break;
            }
        }
        mbedtls_sha256_update(&sha, buf, n);
        esp_err_t e = esp_ota_write(h, buf, n);
        if (e != ESP_OK) {
            err = esp_err_to_name(e);
            status = 500;
            break;
        }
        got += n;
        int pct = (int)((uint64_t)got * 100 / length);
        if (pct != last_pct) {
            last_pct = pct;
            pebble_ui_ota_progress(pct);
        }
    }
    free(buf);
    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    if (!err && !pebble_ct_eq(digest, want, sizeof(want))) {
        err = "digest mismatch";
    }
    if (err) {
        if (h) {
            esp_ota_abort(h);
        }
        return finish(body, body_len, status, err);
    }
    esp_err_t e = esp_ota_end(h); /* frees the handle even when verification fails */
    if (e != ESP_OK) {
        return finish(body, body_len, 400,
                      e == ESP_ERR_OTA_VALIDATE_FAILED ? "signature or image check failed" : esp_err_to_name(e));
    }
    err = final_check(dst, length, allow_downgrade, &status);
    if (err) {
        return finish(body, body_len, status, err);
    }
    e = esp_ota_set_boot_partition(dst);
    if (e != ESP_OK) {
        return finish(body, body_len, 500, esp_err_to_name(e));
    }
    unsigned ms = (unsigned)((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "OTA ok: %u bytes in %u ms, next boot %s", (unsigned)length, ms, dst->label);
    char ok[112];
    snprintf(ok, sizeof(ok), "{\"ok\":true,\"partition\":\"%s\",\"bytes\":%u,\"ms\":%u}", dst->label,
             (unsigned)length, ms);
    return finish(body, body_len, 200, ok);
}
