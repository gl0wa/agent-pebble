/*
 * Host test for the firmware's transport v2 HTTP MACs (firmware/main/pebble_http_auth.c) against the
 * vectors shared with the bridge (protocol/vectors/http-v2.json), plus parser edge cases.
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "pebble_http_auth.h"

static int s_fail, s_checks;
#define CHECK(c)                                                                                                 \
    do {                                                                                                         \
        s_checks++;                                                                                              \
        if (!(c)) {                                                                                              \
            s_fail++;                                                                                            \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);                                \
        }                                                                                                        \
    } while (0)
#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)

static const char *js(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    if (b) {
        b[n] = 0;
    }
    fclose(f);
    return b;
}

static void test_vectors(const cJSON *v)
{
    uint8_t key[32];
    CHECK(pebble_unhex(js(v, "k_admin"), key, sizeof(key)));
    const char *bid = js(v, "bridge_id"), *did = js(v, "device_id"), *chal = js(v, "challenge");
    char mac[65];
    CHECK(pebble_http_challenge_mac(key, bid, did, js(v, "client_nonce"), chal, mac));
    CHECK_STR(mac, js(v, "challenge_mac"));

    const cJSON *c;
    cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(v, "cases"))
    {
        size_t blen = strlen(js(c, "body_hex")) / 2;
        uint8_t *body = malloc(blen + 1);
        CHECK(blen == 0 || pebble_unhex(js(c, "body_hex"), body, blen));
        char bsha[65];
        pebble_sha256_hex(body, blen, bsha);
        CHECK_STR(bsha, js(c, "body_sha256"));
        CHECK((size_t)cJSON_GetObjectItemCaseSensitive(c, "length")->valueint == blen);

        char in[PEBBLE_REQ_INPUT_MAX];
        size_t n = pebble_http_request_input(in, sizeof(in), bid, did, chal, js(c, "method"), js(c, "target"), blen,
                                             bsha, js(c, "flags"));
        CHECK(n > 0);
        CHECK_STR(in, js(c, "request_input"));
        CHECK(pebble_hmac_hex(key, in, n, mac));
        CHECK_STR(mac, js(c, "request_mac"));

        char id[33], ch[33], sig[65];
        CHECK(pebble_http_parse_auth(js(c, "authorization"), id, ch, sig));
        CHECK_STR(id, did);
        CHECK_STR(ch, chal);
        CHECK_STR(sig, js(c, "request_mac"));

        char rsha[65];
        pebble_sha256_hex(in, n, rsha);
        CHECK_STR(rsha, js(c, "request_sha256"));
        size_t rlen = strlen(js(c, "response_body_hex")) / 2;
        uint8_t *rb = malloc(rlen + 1);
        CHECK(pebble_unhex(js(c, "response_body_hex"), rb, rlen));
        char rbsha[65];
        pebble_sha256_hex(rb, rlen, rbsha);
        int status = cJSON_GetObjectItemCaseSensitive(c, "status")->valueint;
        CHECK(pebble_http_response_mac(key, rsha, status, rbsha, mac));
        CHECK_STR(mac, js(c, "response_mac"));
        free(body);
        free(rb);
    }
}

static void test_edges(void)
{
    char id[33], ch[33], sig[65];
    const char *good = "Pebble-HMAC id=101112131415161718191a1b1c1d1e1f,challenge=303132333435363738393a3b3c3d3e3f,"
                       "sig=43fc23ed37c2e2f701e56bcdaaf750a1377920c513d000fe519ec3a5c36d3c14";
    CHECK(pebble_http_parse_auth(good, id, ch, sig));
    char bad[256];
    snprintf(bad, sizeof(bad), "%s ", good); /* trailing junk */
    CHECK(!pebble_http_parse_auth(bad, id, ch, sig));
    snprintf(bad, sizeof(bad), "%s", good);
    bad[20] = 'A'; /* upper-case hex is not canonical */
    CHECK(!pebble_http_parse_auth(bad, id, ch, sig));
    CHECK(!pebble_http_parse_auth("Bearer abc", id, ch, sig));
    CHECK(!pebble_http_parse_auth("pebble-hmac id=", id, ch, sig));
    CHECK(!pebble_http_parse_auth(NULL, id, ch, sig));

    CHECK(pebble_http_target_ok("/info"));
    CHECK(pebble_http_target_ok("/provision/ble"));
    CHECK(!pebble_http_target_ok("/info?x=1"));
    CHECK(!pebble_http_target_ok("/Info"));
    CHECK(!pebble_http_target_ok("/%69nfo"));
    CHECK(!pebble_http_target_ok("//info"));
    CHECK(!pebble_http_target_ok("/"));
    CHECK(!pebble_http_target_ok("info"));

    const char *h32 = "000102030405060708090a0b0c0d0e0f";
    const char *h64 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    char in[PEBBLE_REQ_INPUT_MAX];
    CHECK(pebble_http_request_input(in, sizeof(in), h32, h32, h32, "POST", "/info", 0, h64, "-") > 0);
    CHECK(pebble_http_request_input(in, sizeof(in), h32, h32, h32, "GET", "/info", 0, h64, "-") == 0);
    CHECK(pebble_http_request_input(in, sizeof(in), h32, h32, h32, "POST", "/info", 0, h64, "") == 0);
    CHECK(pebble_http_request_input(in, sizeof(in), h32, h32, h32, "POST", "/info", 0, h64, "x") == 0);
    CHECK(pebble_http_request_input(in, sizeof(in), h32, h32, "00", "POST", "/info", 0, h64, "-") == 0);

    uint8_t b[16];
    CHECK(!pebble_unhex("0001", b, 16));
    CHECK(pebble_ct_eq("abc", "abc", 3) && !pebble_ct_eq("abc", "abd", 3));
}

int main(void)
{
    char *raw = slurp(PEBBLE_REPO_ROOT "/protocol/vectors/http-v2.json");
    CHECK(raw != NULL);
    cJSON *v = raw ? cJSON_Parse(raw) : NULL;
    CHECK(v != NULL);
    if (v) {
        test_vectors(v);
    }
    test_edges();
    cJSON_Delete(v);
    free(raw);
    printf("http_auth: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
