/*
 * Host test for the firmware device record rules (firmware/main/pebble_enroll.c): pebble.enroll
 * validation, generation ordering, idempotent retransmission, device_id generation, and the
 * Wi-Fi-only pebble.provision. SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "pebble_enroll.h"
#include "pebble_roam.h"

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

static bool wifi(pebble_rec_t *rec, const char *action, const char *ssid, const char *pass)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "action", action);
    cJSON_AddStringToObject(o, "wifi_ssid", ssid);
    if (pass) {
        cJSON_AddStringToObject(o, "wifi_pass", pass);
    }
    const char *err;
    pebble_rec_t next;
    bool ok = pebble_rec_wifi(rec, o, &next, &err);
    if (ok) {
        *rec = next;
        CHECK(pebble_rec_valid(rec));
    }
    cJSON_Delete(o);
    return ok;
}

int main(void)
{
    CHECK(pebble_rec_bridge_ok("auto+bridge.example:443"));
    CHECK(!pebble_rec_bridge_ok("auto+:443"));
    CHECK(!pebble_rec_bridge_ok("auto+bridge.example:65536"));
    CHECK(!pebble_rec_bridge_ok("auto+bridge.example/path:443"));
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

    pebble_rec_t old = rec;
    old.ver = 1;
    old.size = 272;
    memset(old.fallback_ssid, 1, sizeof(old.fallback_ssid));
    CHECK(!pebble_rec_load(&old, 271));
    CHECK(pebble_rec_load(&old, 272));
    CHECK(!memcmp(&old, &rec, sizeof(rec)));
    CHECK(wifi(&old, "add", "phone", "demo"));
    CHECK(!wifi(&old, "add", "third", "demo"));
    CHECK(!wifi(&old, "remove", "missing", NULL));
    CHECK(!wifi(&old, "add", "phone", NULL));
    CHECK(wifi(&old, "add", "phone", "new"));
    CHECK(!strcmp(old.ssid, "lab") && !strcmp(old.fallback_pass, "new"));
    o = cJSON_Parse("{\"wifi_ssid\":\"phone\"}");
    CHECK(pebble_rec_provision(&old, o, &out, &err));
    CHECK(!strcmp(out.pass, "new") && !strcmp(out.fallback_ssid, "lab") && !strcmp(out.fallback_pass, "pw"));
    cJSON_Delete(o);
    CHECK(wifi(&out, "remove", "lab", NULL) && !out.fallback_ssid[0]);
    CHECK(wifi(&old, "remove", "lab", NULL) && !strcmp(old.ssid, "phone") && !strcmp(old.pass, "new"));
    CHECK(wifi(&old, "remove", "phone", NULL) && !old.ssid[0] && !old.pass[0]);
    CHECK(wifi(&old, "add", "lab", "pw"));
    CHECK(!memcmp(&old, &rec, sizeof(rec)));

    pebble_roam_t roam = {0};
    CHECK(pebble_roam_failed(&roam, true) == 1 && roam.fallback);
    CHECK(pebble_roam_failed(&roam, true) == 1 && !roam.fallback);
    CHECK(pebble_roam_failed(&roam, true) == 1 && roam.fallback);
    CHECK(pebble_roam_failed(&roam, true) == 2 && !roam.fallback);
    for (int i = 0; i < 10; i++) {
        pebble_roam_failed(&roam, false);
    }
    CHECK(roam.backoff_s == 30 && !roam.fallback);

    printf("enroll: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
