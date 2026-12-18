/*
 * The device record (docs/protocol.md "USB enrollment"): Wi-Fi, bridge address and the transport v2
 * enrollment (ids, keys, generation) in one versioned struct, stored as a single NVS blob so every
 * change is one atomic write. Pure C + cJSON (no ESP-IDF headers): the host test exercises the rules.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

#define PEBBLE_SSID_MAX   32
#define PEBBLE_PASS_MAX   64
#define PEBBLE_BRIDGE_MAX 63

#define PEBBLE_REC_MAGIC 0x46434250u /* "PBCF" little-endian */
#define PEBBLE_REC_VER   2
#define PEBBLE_GEN_MAX   0xffffffffu

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t size;       /* sizeof(pebble_rec_t) when written */
    uint32_t gen;        /* enrollment generation; 0 = not enrolled */
    uint8_t bridge_id[16];
    uint8_t device_id[16];
    uint8_t k_link[32];  /* TLS PSK */
    uint8_t k_admin[32]; /* HTTP management HMAC */
    char ssid[PEBBLE_SSID_MAX + 1];
    char pass[PEBBLE_PASS_MAX + 1];
    char bridge[PEBBLE_BRIDGE_MAX + 1]; /* "auto" or "host:port" */
    uint8_t reserved[2]; /* v1 tail padding */
    char fallback_ssid[PEBBLE_SSID_MAX + 1];
    char fallback_pass[PEBBLE_PASS_MAX + 1];
} pebble_rec_t;

bool pebble_rec_load(pebble_rec_t *r, size_t bytes);
bool pebble_rec_wifi(const pebble_rec_t *cur, const cJSON *obj, pebble_rec_t *out, const char **err);

typedef void (*pebble_rand_fn)(void *buf, size_t len);

void pebble_rec_init(pebble_rec_t *r);        /* empty, bridge "auto" */
bool pebble_rec_valid(const pebble_rec_t *r); /* magic, version and size as loaded */
bool pebble_rec_bridge_ok(const char *b);

typedef enum {
    PEBBLE_ENROLL_ERR = 0,
    PEBBLE_ENROLL_NEW,  /* `out` is a new record to commit */
    PEBBLE_ENROLL_SAME, /* same generation and identical record: already committed (idempotent) */
} pebble_enroll_res_t;

/* Validates a pebble.enroll object against the current record. On NEW, `out` holds the complete record
 * to commit (device_id generated with `rnd` when absent and not enrolled before). On ERR, *err is a
 * short message and `out` is wiped. */
pebble_enroll_res_t pebble_rec_enroll(const pebble_rec_t *cur, const cJSON *obj, pebble_rand_fn rnd,
                                      pebble_rec_t *out, const char **err);

/* pebble.provision / BLE: Wi-Fi fields and the bridge address only. A `token` is rejected. */
bool pebble_rec_provision(const pebble_rec_t *cur, const cJSON *obj, pebble_rec_t *out, const char **err);
