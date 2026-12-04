/*
 * Host test for the firmware device record rules (firmware/main/pebble_enroll.c): pebble.enroll
 * validation, generation ordering, idempotent retransmission, device_id generation, the
 * Wi-Fi-only pebble.provision, the saved-network list, and the v1 record kept for rollbacks. SPDX-License-Identifier: MIT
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

static bool provision(pebble_rec_t *rec, const char *json, const char **err)
{
    cJSON *o = cJSON_Parse(json);
    pebble_rec_t out;
    bool ok = pebble_rec_provision(rec, o, &out, err);
    if (ok) {
        *rec = out;
    }
    cJSON_Delete(o);
    return ok;
}

static bool nets_are(const pebble_rec_t *r, const char *const *ssids, int n)
{
    if (pebble_rec_wifi_count(r) != n) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(r->wifi[i].ssid, ssids[i]) != 0) {
            return false;
        }
    }
    for (int i = n; i < PEBBLE_WIFI_MAX; i++) {
        static const pebble_wifi_t empty;
        if (memcmp(&r->wifi[i], &empty, sizeof(empty)) != 0) {
            return false;
        }
    }
    return true;
}

/* rec holds "lab" (pw); provisioning adds networks most recent first. */
static void test_networks(const pebble_rec_t *start)
{
    pebble_rec_t r = *start;
    const char *err = NULL;
    CHECK(provision(&r, "{\"wifi_ssid\":\"home\",\"wifi_pass\":\"secret\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"home", "lab"}, 2));
    CHECK(strcmp(r.wifi[1].pass, "pw") == 0);
    /* Re-provisioning a saved SSID moves it to the front; a missing password keeps the saved one. */
    CHECK(provision(&r, "{\"wifi_ssid\":\"lab\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"lab", "home"}, 2) && strcmp(r.wifi[0].pass, "pw") == 0);
    /* A new SSID without a password is an open network. */
    CHECK(provision(&r, "{\"wifi_ssid\":\"cafe\"}", &err) && r.wifi[0].pass[0] == 0);
    /* wifi_pass alone changes the most recent network; a shorter password leaves no old bytes. */
    CHECK(provision(&r, "{\"wifi_ssid\":\"home\",\"wifi_pass\":\"x\"}", &err));
    CHECK(strcmp(r.wifi[0].pass, "x") == 0 && memchr(r.wifi[0].pass + 2, 't', sizeof(r.wifi[0].pass) - 2) == NULL);
    CHECK(provision(&r, "{\"wifi_pass\":\"new\"}", &err) && strcmp(r.wifi[0].pass, "new") == 0);
    /* Full: the oldest one is dropped. */
    CHECK(provision(&r, "{\"wifi_ssid\":\"office\",\"wifi_pass\":\"o\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"office", "home", "cafe", "lab"}, 4));
    CHECK(provision(&r, "{\"wifi_ssid\":\"train\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"train", "office", "home", "cafe"}, 4));
    /* Forget: idempotent, keeps the order, and combines with adding. */
    CHECK(provision(&r, "{\"wifi_forget\":\"office\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"train", "home", "cafe"}, 3));
    CHECK(provision(&r, "{\"wifi_forget\":\"nowhere\"}", &err));
    CHECK(provision(&r, "{\"wifi_forget\":\"train\",\"wifi_ssid\":\"lab\",\"wifi_pass\":\"pw\"}", &err));
    CHECK(nets_are(&r, (const char *[]){"lab", "home", "cafe"}, 3));
    CHECK(!provision(&r, "{\"wifi_forget\":1}", &err));
    CHECK(provision(&r, "{\"wifi_forget\":\"lab\"}", &err) && provision(&r, "{\"wifi_forget\":\"home\"}", &err) &&
          provision(&r, "{\"wifi_forget\":\"cafe\"}", &err) && nets_are(&r, NULL, 0));
    CHECK(!provision(&r, "{\"wifi_pass\":\"orphan\"}", &err) && strcmp(err, "wifi_pass needs wifi_ssid") == 0);
    CHECK(pebble_rec_valid(&r));
}

static void test_v1(const pebble_rec_t *start)
{
    pebble_rec_t r = *start, m;
    const char *err = NULL;
    CHECK(provision(&r, "{\"wifi_ssid\":\"home\",\"wifi_pass\":\"secret\"}", &err));
    pebble_rec_v1_t v1;
    pebble_rec_to_v1(&r, &v1);
    CHECK(pebble_rec_v1_valid(&v1) && strcmp(v1.ssid, "home") == 0 && v1.gen == r.gen);
    /* Upgrade from a v1-only store. */
    pebble_rec_merge(NULL, &v1, &m);
    CHECK(pebble_rec_valid(&m) && nets_are(&m, (const char *[]){"home"}, 1) && strcmp(m.wifi[0].pass, "secret") == 0 &&
          m.gen == r.gen && memcmp(m.k_link, r.k_link, 32) == 0);
    /* Matching copy: the current record wins and keeps every network. */
    pebble_rec_merge(&r, &v1, &m);
    CHECK(memcmp(&m, &r, sizeof(m)) == 0);
    /* An older image (after a rollback) re-enrolled and joined another network. */
    v1.gen = r.gen + 1;
    strcpy(v1.ssid, "lab2");
    strcpy(v1.pass, "p");
    pebble_rec_merge(&r, &v1, &m);
    CHECK(m.gen == r.gen + 1 && nets_are(&m, (const char *[]){"lab2", "home", "lab"}, 3));
    CHECK(pebble_rec_valid(&m));
    /* No record at all. */
    pebble_rec_merge(NULL, NULL, &m);
    CHECK(pebble_rec_valid(&m) && m.gen == 0 && nets_are(&m, NULL, 0));
    v1.ver = 2;
    CHECK(!pebble_rec_v1_valid(&v1));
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
    CHECK(rec.gen == 1 && rec.device_id[0] == 0x40 && strcmp(rec.wifi[0].ssid, "lab") == 0);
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
    CHECK(rec.gen == 3 && rec.device_id[0] == 0x10 && strcmp(rec.wifi[0].ssid, "lab") == 0 &&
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
    CHECK(strcmp(out.wifi[0].ssid, "home") == 0 && out.gen == 3 && memcmp(out.k_link, rec.k_link, 32) == 0);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"token\":\"00\"}");
    CHECK(!pebble_rec_provision(&rec, o, &out, &err) && strcmp(err, "use pebble.enroll") == 0);
    cJSON_Delete(o);

    test_networks(&rec);
    test_v1(&rec);

    printf("enroll: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
