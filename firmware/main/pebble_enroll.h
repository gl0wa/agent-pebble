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
#define PEBBLE_WIFI_MAX  4 /* saved networks, most recently provisioned first */

typedef struct {
    char ssid[PEBBLE_SSID_MAX + 1]; /* "" = unused slot; used slots come first */
    char pass[PEBBLE_PASS_MAX + 1]; /* "" = open network */
} pebble_wifi_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t size;       /* sizeof(pebble_rec_t) when written */
    uint32_t gen;        /* enrollment generation; 0 = not enrolled */
    uint8_t bridge_id[16];
    uint8_t device_id[16];
    uint8_t k_link[32];  /* TLS PSK */
    uint8_t k_admin[32]; /* HTTP management HMAC */
    pebble_wifi_t wifi[PEBBLE_WIFI_MAX];
    char bridge[PEBBLE_BRIDGE_MAX + 1]; /* "auto" or "host:port" */
} pebble_rec_t;

typedef void (*pebble_rand_fn)(void *buf, size_t len);

void pebble_rec_init(pebble_rec_t *r);        /* empty, bridge "auto" */
bool pebble_rec_valid(const pebble_rec_t *r); /* magic, version and size as loaded */
bool pebble_rec_bridge_ok(const char *b);
int pebble_rec_wifi_count(const pebble_rec_t *r);

/* The v1 layout (one network). It is still written next to the current record so that an older image
 * (after an OTA rollback) keeps its Wi-Fi and enrollment. */
typedef struct {
    uint32_t magic;
    uint16_t ver; /* 1 */
    uint16_t size;
    uint32_t gen;
    uint8_t bridge_id[16];
    uint8_t device_id[16];
    uint8_t k_link[32];
    uint8_t k_admin[32];
    char ssid[PEBBLE_SSID_MAX + 1];
    char pass[PEBBLE_PASS_MAX + 1];
    char bridge[PEBBLE_BRIDGE_MAX + 1];
} pebble_rec_v1_t;

bool pebble_rec_v1_valid(const pebble_rec_v1_t *v1);
void pebble_rec_to_v1(const pebble_rec_t *r, pebble_rec_v1_t *out); /* keeps the most recent network */
/* Combines the stored records (either may be NULL). When the v1 copy no longer matches `rec`, an older
 * image wrote it after a rollback: its enrollment, address and network win, other saved networks stay. */
void pebble_rec_merge(const pebble_rec_t *rec, const pebble_rec_v1_t *v1, pebble_rec_t *out);
/* Saves a network as the most recent one: an existing SSID is updated (a NULL pass keeps its password)
 * and moved to the front; when the list is full the oldest network is dropped. */
void pebble_rec_wifi_add(pebble_rec_t *r, const char *ssid, const char *pass);
bool pebble_rec_wifi_remove(pebble_rec_t *r, const char *ssid); /* false if it was not saved */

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

/* pebble.provision / BLE: Wi-Fi fields and the bridge address only. A `token` is rejected.
 * `wifi_ssid` (+ `wifi_pass`) adds or updates a saved network; `wifi_pass` alone updates the most recent
 * one; `wifi_forget` removes a saved network by SSID (applied first). */
bool pebble_rec_provision(const pebble_rec_t *cur, const cJSON *obj, pebble_rec_t *out, const char **err);
