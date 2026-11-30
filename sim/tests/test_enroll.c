/*
 * Host test for the firmware device record rules (firmware/main/pebble_enroll.c): pebble.enroll
 * validation, generation ordering, idempotent retransmission, device_id generation, and the
 * Wi-Fi-only pebble.provision. SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "pebble_enroll.h"

static int s_fail, s_checks;
#define CHECK(c)                                                                                                 \
    do {                                                                                                         \
        s_checks++;                                                                                              \
        if (!(c)) {                                                                                              \
            s_fail++;                                                                                            \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);                                \
        }                                                                                                        \
    } while (0)

static void fake_rand(void *buf, size_t len)
{
    static uint8_t n = 0x40;
    for (size_t i = 0; i < len; i++) {
        ((uint8_t *)buf)[i] = n++;
    }
}

#define BID  "000102030405060708090a0b0c0d0e0f"
#define DID  "101112131415161718191a1b1c1d1e1f"
#define KL   "2021222324252627282920212223242526272829202122232425262728292021"
#define KA   "3031323334353637383930313233343536373839303132333435363738393031"
#define KL2  "4041424344454647484940414243444546474849404142434445464748494041"

static pebble_enroll_res_t enroll(pebble_rec_t *cur, const char *json, const char **err)
{
    cJSON *o = cJSON_Parse(json);
    pebble_rec_t out;
    pebble_enroll_res_t r = pebble_rec_enroll(cur, o, fake_rand, &out, err);
    if (r == PEBBLE_ENROLL_NEW) {
        *cur = out; /* "commit" */
    }
    cJSON_Delete(o);
    return r;
}

int main(void)
{
    pebble_rec_t rec;
    pebble_rec_init(&rec);
    CHECK(pebble_rec_valid(&rec));
    const char *err = NULL;

    /* First enrollment without a device_id: the device generates one. */
    const char *first = "{\"v\":2,\"gen\":1,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KA
                        "\",\"bridge\":\"auto\",\"wifi_ssid\":\"lab\",\"wifi_pass\":\"pw\"}";
    CHECK(enroll(&rec, first, &err) == PEBBLE_ENROLL_NEW);
    CHECK(rec.gen == 1 && rec.device_id[0] == 0x40 && strcmp(rec.ssid, "lab") == 0);
    uint8_t dev[16];
    memcpy(dev, rec.device_id, 16);
    /* Lost PEBBLE_OK: the same message again is idempotent and keeps the generated id. */
    CHECK(enroll(&rec, first, &err) == PEBBLE_ENROLL_SAME);
    CHECK(memcmp(dev, rec.device_id, 16) == 0);
    /* Same gen, different keys: rejected. */
    CHECK(enroll(&rec, "{\"v\":2,\"gen\":1,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL2 "\",\"k_admin\":\"" KA "\"}",
                 &err) == PEBBLE_ENROLL_ERR);
    /* Higher gen with an explicit device_id; Wi-Fi omitted is kept. */
    CHECK(enroll(&rec, "{\"v\":2,\"gen\":3,\"bridge_id\":\"" BID "\",\"device_id\":\"" DID "\",\"k_link\":\"" KL2
                       "\",\"k_admin\":\"" KA "\",\"bridge\":\"10.0.0.2:8787\"}",
                 &err) == PEBBLE_ENROLL_NEW);
    CHECK(rec.gen == 3 && rec.device_id[0] == 0x10 && strcmp(rec.ssid, "lab") == 0 &&
          strcmp(rec.bridge, "10.0.0.2:8787") == 0);
    /* Lower gen: rejected, record unchanged. */
    CHECK(enroll(&rec, first, &err) == PEBBLE_ENROLL_ERR && rec.gen == 3);
    /* Validation. */
    static const char *const bad[] = {
        "{\"v\":1,\"gen\":4,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\"}",
        "{\"v\":2,\"gen\":4.5,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\"}",
        "{\"v\":2,\"gen\":4,\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\"}",
        "{\"v\":2,\"gen\":4,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KL "\"}",
        "{\"v\":2,\"gen\":4,\"bridge_id\":\"" BID "\",\"k_link\":\"ABCD\",\"k_admin\":\"" KA "\"}",
        "{\"v\":2,\"gen\":4,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\",\"bridge\":\"x\"}",
        "{\"v\":2,\"gen\":4,\"bridge_id\":\"" BID "\",\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\",\"token\":\"t\"}",
        "{\"v\":2,\"gen\":4,\"bridge_id\":\"" BID "\",\"device_id\":\"00000000000000000000000000000000\","
        "\"k_link\":\"" KL "\",\"k_admin\":\"" KA "\"}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(enroll(&rec, bad[i], &err) == PEBBLE_ENROLL_ERR && err && rec.gen == 3);
    }

    /* pebble.provision: Wi-Fi and address only; the enrollment is untouched. */
    pebble_rec_t out;
    cJSON *o = cJSON_Parse("{\"wifi_ssid\":\"home\",\"wifi_pass\":\"secret\"}");
    CHECK(pebble_rec_provision(&rec, o, &out, &err));
    CHECK(strcmp(out.ssid, "home") == 0 && out.gen == 3 && memcmp(out.k_link, rec.k_link, 32) == 0);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"token\":\"00\"}");
    CHECK(!pebble_rec_provision(&rec, o, &out, &err) && strcmp(err, "use pebble.enroll") == 0);
    cJSON_Delete(o);

    printf("enroll: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
