/* Device record validation; see pebble_enroll.h. SPDX-License-Identifier: MIT */
#include "pebble_enroll.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pebble_http_auth.h"

void pebble_rec_init(pebble_rec_t *r)
{
    memset(r, 0, sizeof(*r));
    r->magic = PEBBLE_REC_MAGIC;
    r->ver = PEBBLE_REC_VER;
    r->size = sizeof(*r);
    strcpy(r->bridge, "auto");
}

_Static_assert(offsetof(pebble_rec_t, fallback_ssid) == 272, "preserve v1 NVS layout");

bool pebble_rec_load(pebble_rec_t *r, size_t bytes)
{
    if (bytes == offsetof(pebble_rec_t, fallback_ssid) && r->ver == 1 && r->size == bytes) {
        memset(r->fallback_ssid, 0, sizeof(r->fallback_ssid));
        memset(r->fallback_pass, 0, sizeof(r->fallback_pass));
        r->ver = PEBBLE_REC_VER;
        r->size = sizeof(*r);
    } else if (bytes != sizeof(*r)) {
        return false;
    }
    return pebble_rec_valid(r);
}

bool pebble_rec_valid(const pebble_rec_t *r)
{
    return r->magic == PEBBLE_REC_MAGIC && r->ver == PEBBLE_REC_VER && r->size == sizeof(*r) &&
           memchr(r->ssid, 0, sizeof(r->ssid)) && memchr(r->pass, 0, sizeof(r->pass)) &&
           memchr(r->fallback_ssid, 0, sizeof(r->fallback_ssid)) &&
           memchr(r->fallback_pass, 0, sizeof(r->fallback_pass)) &&
           (r->fallback_ssid[0] ? r->ssid[0] && strcmp(r->ssid, r->fallback_ssid) != 0 : !r->fallback_pass[0]) &&
           memchr(r->bridge, 0, sizeof(r->bridge)) && pebble_rec_bridge_ok(r->bridge);
}

bool pebble_rec_bridge_ok(const char *b)
{
    if (strcmp(b, "auto") == 0) {
        return true;
    }
    if (strlen(b) > PEBBLE_BRIDGE_MAX) {
        return false;
    }
    if (strncmp(b, "auto+", 5) == 0) {
        b += 5;
    }
    const char *colon = strrchr(b, ':');
    if (!colon || colon == b || !colon[1] || strlen(colon + 1) > 5) {
        return false;
    }
    if (strspn(b, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-:[]") != strlen(b)) {
        return false;
    }
    for (const char *p = colon + 1; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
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

static void swap_profiles(pebble_rec_t *r)
{
    char ssid[sizeof(r->ssid)], pass[sizeof(r->pass)];
    memcpy(ssid, r->ssid, sizeof(ssid));
    memcpy(pass, r->pass, sizeof(pass));
    memcpy(r->ssid, r->fallback_ssid, sizeof(ssid));
    memcpy(r->pass, r->fallback_pass, sizeof(pass));
    memcpy(r->fallback_ssid, ssid, sizeof(ssid));
    memcpy(r->fallback_pass, pass, sizeof(pass));
    memset(pass, 0, sizeof(pass));
}

bool pebble_rec_wifi(const pebble_rec_t *cur, const cJSON *obj, pebble_rec_t *out, const char **err)
{
    bool bad = false;
    const char *action = opt_str(obj, "action", &bad);
    const char *ssid = opt_str(obj, "wifi_ssid", &bad);
    const char *pass = opt_str(obj, "wifi_pass", &bad);
    bool add = action && !strcmp(action, "add");
    memset(out, 0, sizeof(*out));
    if (bad || !action || (!add && strcmp(action, "remove")) || !ssid || !ssid[0] ||
        strlen(ssid) > PEBBLE_SSID_MAX || (add ? !pass || strlen(pass) > PEBBLE_PASS_MAX : pass != NULL)) {
        *err = "invalid Wi-Fi profile command";
        return false;
    }
    bool primary = !strcmp(ssid, cur->ssid);
    bool fallback = !strcmp(ssid, cur->fallback_ssid);
    if (!primary && !fallback && (!add || cur->fallback_ssid[0])) {
        *err = add ? "Wi-Fi profiles full" : "unknown Wi-Fi profile";
        return false;
    }
    *out = *cur;
    if (!add && primary) {
        swap_profiles(out);
    }
    if (add && (primary || !cur->ssid[0])) {
        strcpy(out->ssid, ssid);
        memset(out->pass, 0, sizeof(out->pass));
        strcpy(out->pass, pass);
    } else {
        memset(out->fallback_ssid, 0, sizeof(out->fallback_ssid));
        memset(out->fallback_pass, 0, sizeof(out->fallback_pass));
        if (add) {
            strcpy(out->fallback_ssid, ssid);
            strcpy(out->fallback_pass, pass);
        }
    }
    return true;
}

static bool apply_wifi(pebble_rec_t *out, const cJSON *obj, const char **err)
{
    bool bad = false;
    const char *ssid = opt_str(obj, "wifi_ssid", &bad);
    const char *pass = opt_str(obj, "wifi_pass", &bad);
    const char *bridge = opt_str(obj, "bridge", &bad);
    if (bad) {
        *err = "fields must be strings";
        return false;
    }
    if (ssid && (!ssid[0] || strlen(ssid) > PEBBLE_SSID_MAX)) {
        *err = "wifi_ssid must be 1..32 bytes";
        return false;
    }
    if (pass && strlen(pass) > PEBBLE_PASS_MAX) {
        *err = "wifi_pass must be <= 64 bytes";
        return false;
    }
    if (bridge && !pebble_rec_bridge_ok(bridge)) {
        *err = "bridge must be auto, host:port or auto+host:port";
        return false;
    }
    if (ssid) {
        if (!strcmp(ssid, out->fallback_ssid)) {
            swap_profiles(out);
        }
        memset(out->ssid, 0, sizeof(out->ssid));
        strcpy(out->ssid, ssid);
    }
    if (pass) {
        memset(out->pass, 0, sizeof(out->pass));
        strcpy(out->pass, pass);
    }
    if (bridge) {
        strcpy(out->bridge, bridge);
    }
    return true;
}

bool pebble_rec_provision(const pebble_rec_t *cur, const cJSON *obj, pebble_rec_t *out, const char **err)
{
    *out = *cur;
    if (cJSON_GetObjectItemCaseSensitive(obj, "token")) {
        *err = "use pebble.enroll";
    } else if (apply_wifi(out, obj, err)) {
        return true;
    }
    memset(out, 0, sizeof(*out));
    return false;
}

static bool hex_field(const cJSON *obj, const char *key, uint8_t *dst, size_t n, bool required, bool *present)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    *present = it != NULL;
    if (!it) {
        return !required;
    }
    return cJSON_IsString(it) && pebble_unhex(it->valuestring, dst, n);
}

static bool all_zero(const uint8_t *p, size_t n)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < n; i++) {
        acc |= p[i];
    }
    return acc == 0;
}

static bool rec_equal(const pebble_rec_t *a, const pebble_rec_t *b)
{
    return a->gen == b->gen && memcmp(a->bridge_id, b->bridge_id, 16) == 0 &&
           memcmp(a->device_id, b->device_id, 16) == 0 && pebble_ct_eq(a->k_link, b->k_link, 32) &&
           pebble_ct_eq(a->k_admin, b->k_admin, 32) && strcmp(a->ssid, b->ssid) == 0 &&
           strcmp(a->pass, b->pass) == 0 && strcmp(a->fallback_ssid, b->fallback_ssid) == 0 &&
           strcmp(a->fallback_pass, b->fallback_pass) == 0 && strcmp(a->bridge, b->bridge) == 0;
}

static pebble_enroll_res_t fail(pebble_rec_t *out, const char **err, const char *msg)
{
    memset(out, 0, sizeof(*out));
    *err = msg;
    return PEBBLE_ENROLL_ERR;
}

pebble_enroll_res_t pebble_rec_enroll(const pebble_rec_t *cur, const cJSON *obj, pebble_rand_fn rnd,
                                      pebble_rec_t *out, const char **err)
{
    *out = *cur;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, "v");
    const cJSON *g = cJSON_GetObjectItemCaseSensitive(obj, "gen");
    if (!cJSON_IsNumber(v) || v->valuedouble != 2) {
        return fail(out, err, "v must be 2");
    }
    if (!cJSON_IsNumber(g) || isnan(g->valuedouble) || g->valuedouble < 1 || g->valuedouble > PEBBLE_GEN_MAX ||
        g->valuedouble != floor(g->valuedouble)) {
        return fail(out, err, "gen must be an integer >= 1");
    }
    uint32_t gen = (uint32_t)g->valuedouble;
    if (gen < cur->gen) {
        return fail(out, err, "gen is lower than the enrolled one");
    }
    if (cJSON_GetObjectItemCaseSensitive(obj, "token")) {
        return fail(out, err, "token is not part of v2 enrollment");
    }
    bool has_dev, present;
    if (!hex_field(obj, "bridge_id", out->bridge_id, 16, true, &present) ||
        !hex_field(obj, "device_id", out->device_id, 16, false, &has_dev) ||
        !hex_field(obj, "k_link", out->k_link, 32, true, &present) ||
        !hex_field(obj, "k_admin", out->k_admin, 32, true, &present)) {
        return fail(out, err, "bridge_id, device_id (32 hex), k_link, k_admin (64 hex) required");
    }
    if (pebble_ct_eq(out->k_link, out->k_admin, 32) || all_zero(out->k_link, 32) || all_zero(out->k_admin, 32) ||
        all_zero(out->bridge_id, 16)) {
        return fail(out, err, "keys must be random and independent");
    }
    if (!has_dev && all_zero(cur->device_id, 16)) {
        do {
            rnd(out->device_id, sizeof(out->device_id)); /* first enrollment: the device picks its id */
        } while (all_zero(out->device_id, 16));
    } else if (has_dev && all_zero(out->device_id, 16)) {
        return fail(out, err, "device_id must not be zero");
    }
    if (!apply_wifi(out, obj, err)) {
        memset(out, 0, sizeof(*out));
        return PEBBLE_ENROLL_ERR;
    }
    out->gen = gen;
    if (gen == cur->gen) {
        /* Retransmission after a lost PEBBLE_OK: identical means already done; anything else is a
         * second record claiming the same generation. */
        if (rec_equal(out, cur)) {
            return PEBBLE_ENROLL_SAME;
        }
        return fail(out, err, "gen already enrolled with different data");
    }
    return PEBBLE_ENROLL_NEW;
}
