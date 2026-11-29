/*
 * Transport v2 HTTP management authentication (docs/protocol.md "HTTP management", design review #7).
 * Pure C on mbedTLS (no ESP-IDF headers), so the host unit test (sim/tests/test_http_auth.c) checks it
 * against the shared vectors in protocol/vectors/http-v2.json.
 *
 *   challenge_mac = HMAC(k_admin, "pebble/v2/http/challenge" LF bridge_id LF device_id LF nonce LF challenge)
 *   request       = "pebble/v2/http/request" LF bridge_id LF device_id LF challenge LF method LF target LF
 *                   length LF sha256(body) LF flags
 *   request_mac   = HMAC(k_admin, request)
 *   response_mac  = HMAC(k_admin, "pebble/v2/http/response" LF sha256(request) LF status LF sha256(response body))
 *
 * Every value is lowercase hex; MACs are 64 hex characters.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PEBBLE_ID_HEX   32 /* 16-byte ids, nonces and challenges */
#define PEBBLE_MAC_HEX  64 /* SHA-256 / HMAC-SHA256 */
#define PEBBLE_KEY_LEN  32
#define PEBBLE_REQ_INPUT_MAX 320

/* Hex helpers. pebble_is_lhex: exactly `n` lowercase hex characters and nothing else. */
void pebble_hex(const uint8_t *in, size_t n, char *out); /* out: 2n + 1 */
bool pebble_is_lhex(const char *s, size_t n);
bool pebble_unhex(const char *s, uint8_t *out, size_t n); /* s must be exactly 2n lowercase hex */
/* Constant-time equality of two n-byte buffers. */
bool pebble_ct_eq(const void *a, const void *b, size_t n);

void pebble_sha256_hex(const void *data, size_t len, char out[PEBBLE_MAC_HEX + 1]);
bool pebble_hmac_hex(const uint8_t key[PEBBLE_KEY_LEN], const void *msg, size_t len, char out[PEBBLE_MAC_HEX + 1]);

bool pebble_http_challenge_mac(const uint8_t key[PEBBLE_KEY_LEN], const char *bridge_id, const char *device_id,
                               const char *nonce, const char *challenge, char out[PEBBLE_MAC_HEX + 1]);

/* Builds the canonical request string; returns its length, 0 if an input is not canonical. */
size_t pebble_http_request_input(char *buf, size_t n, const char *bridge_id, const char *device_id,
                                 const char *challenge, const char *method, const char *target, size_t length,
                                 const char *body_sha256, const char *flags);

bool pebble_http_response_mac(const uint8_t key[PEBBLE_KEY_LEN], const char *request_sha256, int status,
                              const char *body_sha256, char out[PEBBLE_MAC_HEX + 1]);

/* Parses exactly "Pebble-HMAC id=<32 hex>,challenge=<32 hex>,sig=<64 hex>". */
bool pebble_http_parse_auth(const char *hdr, char id[PEBBLE_ID_HEX + 1], char challenge[PEBBLE_ID_HEX + 1],
                            char sig[PEBBLE_MAC_HEX + 1]);

/* Allowlisted target grammar: '/' followed by [a-z/], no query, no '..', at most 31 bytes. */
bool pebble_http_target_ok(const char *target);
