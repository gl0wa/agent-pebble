/* Transport v2 HTTP MACs; see pebble_http_auth.h. SPDX-License-Identifier: MIT */
#include "pebble_http_auth.h"

#include <stdio.h>
#include <string.h>

#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

void pebble_hex(const uint8_t *in, size_t n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = digits[in[i] >> 4];
        out[2 * i + 1] = digits[in[i] & 15];
    }
    out[2 * n] = 0;
}

static int nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

bool pebble_is_lhex(const char *s, size_t n)
{
    if (!s) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (nibble(s[i]) < 0) {
            return false;
        }
    }
    return s[n] == 0;
}

bool pebble_unhex(const char *s, uint8_t *out, size_t n)
{
    if (!pebble_is_lhex(s, 2 * n)) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(nibble(s[2 * i]) << 4 | nibble(s[2 * i + 1]));
    }
    return true;
}

bool pebble_ct_eq(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

void pebble_sha256_hex(const void *data, size_t len, char out[PEBBLE_MAC_HEX + 1])
{
    uint8_t h[32];
    mbedtls_sha256(data, len, h, 0);
    pebble_hex(h, sizeof(h), out);
}

bool pebble_hmac_hex(const uint8_t key[PEBBLE_KEY_LEN], const void *msg, size_t len, char out[PEBBLE_MAC_HEX + 1])
{
    uint8_t mac[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md || mbedtls_md_hmac(md, key, PEBBLE_KEY_LEN, msg, len, mac) != 0) {
        return false;
    }
    pebble_hex(mac, sizeof(mac), out);
    memset(mac, 0, sizeof(mac));
    return true;
}

bool pebble_http_challenge_mac(const uint8_t key[PEBBLE_KEY_LEN], const char *bridge_id, const char *device_id,
                               const char *nonce, const char *challenge, char out[PEBBLE_MAC_HEX + 1])
{
    if (!pebble_is_lhex(bridge_id, PEBBLE_ID_HEX) || !pebble_is_lhex(device_id, PEBBLE_ID_HEX) ||
        !pebble_is_lhex(nonce, PEBBLE_ID_HEX) || !pebble_is_lhex(challenge, PEBBLE_ID_HEX)) {
        return false;
    }
    char in[160];
    int n = snprintf(in, sizeof(in), "pebble/v2/http/challenge\n%s\n%s\n%s\n%s", bridge_id, device_id, nonce,
                     challenge);
    return n > 0 && (size_t)n < sizeof(in) && pebble_hmac_hex(key, in, (size_t)n, out);
}

static bool flags_ok(const char *f)
{
    return f && (strcmp(f, "-") == 0 || strcmp(f, "allow-downgrade") == 0);
}

bool pebble_http_target_ok(const char *t)
{
    size_t n = t ? strlen(t) : 0;
    if (n < 2 || n > 31 || t[0] != '/' || strstr(t, "//")) {
        return false;
    }
    for (size_t i = 1; i < n; i++) {
        if (!((t[i] >= 'a' && t[i] <= 'z') || t[i] == '/')) {
            return false; /* no query, escapes, dots or upper case: one canonical spelling */
        }
    }
    return true;
}

size_t pebble_http_request_input(char *buf, size_t n, const char *bridge_id, const char *device_id,
                                 const char *challenge, const char *method, const char *target, size_t length,
                                 const char *body_sha256, const char *flags)
{
    if (!pebble_is_lhex(bridge_id, PEBBLE_ID_HEX) || !pebble_is_lhex(device_id, PEBBLE_ID_HEX) ||
        !pebble_is_lhex(challenge, PEBBLE_ID_HEX) || !method || strcmp(method, "POST") != 0 ||
        !pebble_http_target_ok(target) || !pebble_is_lhex(body_sha256, PEBBLE_MAC_HEX) || !flags_ok(flags)) {
        return 0;
    }
    int r = snprintf(buf, n, "pebble/v2/http/request\n%s\n%s\n%s\n%s\n%s\n%u\n%s\n%s", bridge_id, device_id,
                     challenge, method, target, (unsigned)length, body_sha256, flags);
    return (r > 0 && (size_t)r < n) ? (size_t)r : 0;
}

bool pebble_http_response_mac(const uint8_t key[PEBBLE_KEY_LEN], const char *request_sha256, int status,
                              const char *body_sha256, char out[PEBBLE_MAC_HEX + 1])
{
    if (!pebble_is_lhex(request_sha256, PEBBLE_MAC_HEX) || !pebble_is_lhex(body_sha256, PEBBLE_MAC_HEX) ||
        status < 100 || status > 599) {
        return false;
    }
    char in[192];
    int n = snprintf(in, sizeof(in), "pebble/v2/http/response\n%s\n%d\n%s", request_sha256, status, body_sha256);
    return n > 0 && (size_t)n < sizeof(in) && pebble_hmac_hex(key, in, (size_t)n, out);
}

static const char *take(const char *p, const char *prefix, char *out, size_t hex_len)
{
    size_t pl = strlen(prefix);
    if (strncmp(p, prefix, pl) != 0) {
        return NULL;
    }
    p += pl;
    for (size_t i = 0; i < hex_len; i++) {
        if (nibble(p[i]) < 0) {
            return NULL;
        }
    }
    memcpy(out, p, hex_len);
    out[hex_len] = 0;
    return p + hex_len;
}

bool pebble_http_parse_auth(const char *hdr, char id[PEBBLE_ID_HEX + 1], char challenge[PEBBLE_ID_HEX + 1],
                            char sig[PEBBLE_MAC_HEX + 1])
{
    const char *p = hdr;
    if (!p || !(p = take(p, "Pebble-HMAC id=", id, PEBBLE_ID_HEX)) ||
        !(p = take(p, ",challenge=", challenge, PEBBLE_ID_HEX)) || !(p = take(p, ",sig=", sig, PEBBLE_MAC_HEX))) {
        return false;
    }
    return *p == 0;
}
