/*
 * Model + protocol unit tests, plus a deterministic mutation fuzzer over the fixtures.
 * Plain C, no framework. SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "pa_model.h"
#include "pa_proto.h"
#include "pa_util.h"

static int s_fail, s_checks;

#define CHECK(c)                                                                  \
    do {                                                                          \
        s_checks++;                                                               \
        if (!(c)) {                                                               \
            s_fail++;                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                         \
    } while (0)
#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)

static pa_model_t M;

static pa_rx_result_t rx(const char *json)
{
    return pa_proto_handle(&M, json, strlen(json), 1000, NULL);
}

static void test_util(void)
{
    char b[8];
    pa_strlcpy_utf8(b, "h\xC3\xA9llo", 3); /* "hé" needs 4 bytes with NUL */
    CHECK_STR(b, "h");
    pa_strlcpy_utf8(b, "h\xC3\xA9llo", 4);
    CHECK_STR(b, "h\xC3\xA9");
    pa_strlcpy_utf8(b, "a\xFF" "b\tc", sizeof(b));
    CHECK_STR(b, "a?b c");
    pa_strlcpy_utf8(b, "\xE2\x82", sizeof(b)); /* truncated sequence */
    CHECK_STR(b, "?");
    pa_strlcpy_utf8(b, NULL, sizeof(b));
    CHECK_STR(b, "");

    char e[32];
    CHECK(pa_json_escape(e, sizeof(e), "a\"b\\c\n"));
    CHECK_STR(e, "a\\\"b\\\\c\\n");
    CHECK(!pa_json_escape(e, 4, "abcdef"));

    char d[16];
    pa_fmt_duration(d, sizeof(d), 45);
    CHECK_STR(d, "45s");
    pa_fmt_duration(d, sizeof(d), 8040);
    CHECK_STR(d, "2h 14m");
    pa_fmt_duration(d, sizeof(d), -5);
    CHECK_STR(d, "0s");
    pa_fmt_duration(d, sizeof(d), 3 * 86400 + 7200);
    CHECK_STR(d, "3d 2h");
}

static void test_enums(void)
{
    CHECK(pa_proto_phase("running") == PA_PHASE_RUNNING);
    CHECK(pa_proto_phase("teleporting") == PA_PHASE_IDLE);
    CHECK(pa_proto_phase(NULL) == PA_PHASE_IDLE);
    CHECK(pa_proto_nkind("party") == PA_NK_INFO);
    CHECK(pa_proto_level("panic") == PA_LEVEL_INFO);
}

static void test_hello_ping(void)
{
    pa_model_init(&M);
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"bridge\":\"0.1.0\",\"now\":1764400000,\"future\":{\"x\":[1,2]},"
             "\"envs\":[{\"id\":\"mac\",\"name\":\"Laptop\",\"kind\":\"t3\",\"online\":true},"
             "{\"id\":\"box\",\"online\":false}]}") == PA_RX_OK);
    CHECK(M.synced);
    CHECK(pa_model_now(&M, 6000, 0) == 1764400005);
    CHECK(M.n_envs == 2);
    CHECK_STR(M.envs[1].name, "box");
    CHECK(!M.envs[1].online);
    CHECK(rx("{\"t\":\"ping\",\"now\":1764400100}") == PA_RX_OK);
    CHECK(pa_model_now(&M, 1000, 0) == 1764400100);
    CHECK(pa_model_now(&M, 0, 0) == 1764400099); /* uptime moved backwards: still sane */
}

static void test_errors(void)
{
    pa_model_init(&M);
    CHECK(rx("{\"t\":\"teleport\",\"x\":1}") == PA_RX_IGNORED);
    CHECK(rx("{\"x\":1}") == PA_RX_BAD_FRAME);
    CHECK(rx("[1,2,3]") == PA_RX_BAD_FRAME);
    CHECK(rx("{\"t\":\"state\",\"tasks\":[") == PA_RX_BAD_JSON);
    CHECK(rx("") == PA_RX_BAD_JSON);
    CHECK(rx("{\"t\":7}") == PA_RX_BAD_FRAME);
    CHECK(pa_proto_handle(&M, NULL, 0, 0, NULL) == PA_RX_BAD_JSON);
    /* not NUL terminated: length governs */
    const char *two = "{\"t\":\"ping\",\"now\":5}{garbage";
    CHECK(pa_proto_handle(&M, two, 21, 0, NULL) == PA_RX_OK);

    static char big[PA_MAX_FRAME_BYTES + 64];
    memset(big, ' ', sizeof(big));
    memcpy(big, "{\"t\":\"ping\"}", 12);
    CHECK(pa_proto_handle(&M, big, sizeof(big), 0, NULL) == PA_RX_TOO_LARGE);

    char deep[256];
    size_t o = 0;
    o += (size_t)snprintf(deep + o, sizeof(deep) - o, "{\"t\":\"state\",\"x\":");
    for (int i = 0; i < 40; i++) {
        deep[o++] = '[';
    }
    for (int i = 0; i < 40; i++) {
        deep[o++] = ']';
    }
    deep[o++] = '}';
    deep[o] = 0;
    CHECK(rx(deep) == PA_RX_BAD_JSON);
    /* brackets inside strings do not count */
    CHECK(rx("{\"t\":\"notify\",\"id\":\"n1\",\"text\":\"[[[[[[[[[[[[[[[[[[[[[[[[[[[[\"}") == PA_RX_OK);
    CHECK(M.frames_bad >= 6);
}

static void test_state_and_tasks(void)
{
    pa_model_init(&M);
    /* 30 tasks with one unknown phase, unknown fields and an over-long title. */
    char buf[12000];
    size_t o = (size_t)snprintf(buf, sizeof(buf), "{\"t\":\"state\",\"seq\":3,\"wat\":true,\"tasks\":[");
    for (int i = 0; i < 30; i++) {
        o += (size_t)snprintf(buf + o, sizeof(buf) - o,
                              "%s{\"id\":\"t%d\",\"title\":\"%s\",\"phase\":\"%s\",\"provider\":\"claude\","
                              "\"started\":1764400000,\"zzz\":{\"a\":1},\"progress\":{\"done\":2,\"total\":5}}",
                              i ? "," : "", i,
                              i == 0 ? "0123456789012345678901234567890123456789012345678901234567890123456789" : "t",
                              i == 1 ? "hovering" : "running");
    }
    snprintf(buf + o, sizeof(buf) - o, "],\"quotas\":[]}");
    CHECK(rx(buf) == PA_RX_OK);
    CHECK(M.n_tasks == PA_MAX_TASKS);
    CHECK(strlen(M.tasks[0].title) == PA_TITLE_SZ - 1);
    CHECK(M.tasks[1].phase == PA_PHASE_IDLE);
    CHECK(M.tasks[2].prog_total == 5);
    CHECK(M.tasks[2].children == -1);
    CHECK(M.seq == 3);
    CHECK(M.have_state);

    pa_transitions_t tr;
    pa_model_take_changes(&M, &tr);
    CHECK(tr.completed == 0); /* snapshot does not replay transitions */

    CHECK(rx("{\"t\":\"task\",\"seq\":4,\"task\":{\"id\":\"t2\",\"phase\":\"completed\",\"ended\":1764400100}}") ==
          PA_RX_OK);
    uint32_t ch = pa_model_take_changes(&M, &tr);
    CHECK(ch & PA_CH_TASKS);
    CHECK(tr.completed == 1);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t3\",\"phase\":\"waiting_approval\","
             "\"request\":{\"id\":\"r1\",\"kind\":\"approval\",\"summary\":\"Run make\"}}}") == PA_RX_OK);
    pa_model_take_changes(&M, &tr);
    CHECK(tr.attention == 1);
    CHECK(M.tasks[3].req_kind == PA_REQ_APPROVAL && M.tasks[3].req_blocking);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t4\",\"phase\":\"failed\"}}") == PA_RX_OK);
    pa_model_take_changes(&M, &tr);
    CHECK(tr.failed == 1);

    /* Full table: a new task evicts the oldest settled one (t2 completed, t4 failed). */
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"new\",\"phase\":\"running\"}}") == PA_RX_OK);
    CHECK(M.n_tasks == PA_MAX_TASKS);
    CHECK(pa_model_find_task(&M, "new") != NULL);
    CHECK(pa_model_find_task(&M, "t2") == NULL || pa_model_find_task(&M, "t4") == NULL);

    CHECK(rx("{\"t\":\"task.del\",\"seq\":9,\"id\":\"t5\"}") == PA_RX_OK);
    CHECK(M.n_tasks == PA_MAX_TASKS - 1);
    CHECK(pa_model_find_task(&M, "t5") == NULL);
    CHECK(rx("{\"t\":\"task.del\",\"id\":\"nope\"}") == PA_RX_OK);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"title\":\"no id\"}}") == PA_RX_BAD_FRAME);
    CHECK(rx("{\"t\":\"task\",\"task\":\"string\"}") == PA_RX_BAD_FRAME);

    /* Duplicate ids in one snapshot collapse to one. */
    CHECK(rx("{\"t\":\"state\",\"tasks\":[{\"id\":\"a\"},{\"id\":\"a\"},{\"id\":\"b\",\"parent\":\"a\","
             "\"phase\":\"running\"},{\"id\":\"c\",\"phase\":\"running\",\"children\":3}]}") == PA_RX_OK);
    CHECK(M.n_tasks == 3);
    pa_summary_t s;
    pa_model_summarize(&M, 1764400000, 1800, &s);
    CHECK(s.running == 1);     /* c (b is a subagent of a) */
    CHECK(s.running_all == 2);
    CHECK(s.subagents == 1 + 3);
}

static void test_quota(void)
{
    pa_model_init(&M);
    CHECK(rx("{\"t\":\"quota\",\"quota\":{\"provider\":\"claude\",\"label\":\"Claude\",\"status\":\"ok\","
             "\"checked\":1764399900,\"windows\":[{\"kind\":\"session\",\"label\":\"5h\",\"used\":62,"
             "\"resets\":1764410000},{\"kind\":\"weekly\",\"label\":\"Week\",\"used\":131},{\"kind\":\"yearly\"},"
             "{\"kind\":\"other\"},{\"kind\":\"other\"},{\"kind\":\"other\"}]}}") == PA_RX_OK);
    CHECK(M.n_quotas == 1);
    CHECK(M.quotas[0].n_windows == PA_MAX_WINDOWS);
    CHECK(M.quotas[0].w[1].used == 100);
    CHECK(M.quotas[0].w[2].kind == PA_WIN_OTHER);
    CHECK(M.quotas[0].w[2].used == -1);
    CHECK(rx("{\"t\":\"quota\",\"quota\":{\"provider\":\"claude\",\"status\":\"weird\"}}") == PA_RX_OK);
    CHECK(M.n_quotas == 1);
    CHECK(M.quotas[0].status == PA_QSTAT_STALE);
    CHECK_STR(M.quotas[0].label, "claude");
    for (int i = 0; i < 12; i++) {
        char b[96];
        snprintf(b, sizeof(b), "{\"t\":\"quota\",\"quota\":{\"provider\":\"p%d\"}}", i);
        rx(b);
    }
    CHECK(M.n_quotas == PA_MAX_QUOTAS);
}

static void test_notify(void)
{
    pa_model_init(&M);
    CHECK(rx("{\"t\":\"notify\",\"id\":\"n1\",\"level\":\"info\",\"kind\":\"completed\",\"title\":\"p\","
             "\"text\":\"done\"}") == PA_RX_OK);
    CHECK(M.nq_len == 1);
    rx("{\"t\":\"notify\",\"id\":\"n1\",\"level\":\"info\",\"kind\":\"completed\",\"title\":\"p\",\"text\":\"x\"}");
    CHECK(M.nq_len == 1); /* dedupe */
    rx("{\"t\":\"notify\",\"id\":\"n2\",\"kind\":\"completed\",\"title\":\"p\",\"text\":\"x\"}");
    rx("{\"t\":\"notify\",\"id\":\"n3\",\"kind\":\"failed\",\"title\":\"p\",\"text\":\"x\"}");
    CHECK(M.nq_len == 3);
    CHECK_STR(M.nq[1].id, "n3"); /* error jumps ahead of queued info, not ahead of the head */
    CHECK(M.nq[1].level == PA_LEVEL_ERROR);
    rx("{\"t\":\"notify\",\"id\":\"n4\",\"kind\":\"martian\",\"title\":\"p\"}");
    CHECK(M.nq[3].kind == PA_NK_INFO);
    rx("{\"t\":\"notify\",\"id\":\"n5\"}"); /* nothing to show */
    CHECK(M.nq_len == 4);
    for (int i = 0; i < 10; i++) {
        char b[128];
        snprintf(b, sizeof(b), "{\"t\":\"notify\",\"id\":\"m%d\",\"level\":\"attention\",\"title\":\"x\"}", i);
        rx(b);
    }
    CHECK(M.nq_len == PA_NOTIFY_Q);
    CHECK_STR(M.nq[0].id, "n1");
    pa_notify_t n;
    CHECK(pa_model_pop_notify(&M, &n));
    CHECK_STR(n.id, "n1");
    CHECK(M.nq_len == PA_NOTIFY_Q - 1);
}

static void test_encoders(void)
{
    char b[PA_TX_BUF];
    pebble_board_info_t info = {.board_id = "ws_amoled_175c", .fw_version = "0.1.0", .width = 466, .height = 466,
                                .shape = PEBBLE_SHAPE_ROUND};
    size_t n = pa_proto_fmt_hello(b, sizeof(b), &info, "pebble-a1b2", NULL, 0);
    CHECK(n > 0);
    CHECK_STR(b, "{\"t\":\"hello\",\"v\":1,\"device\":\"pebble-a1b2\",\"board\":\"ws_amoled_175c\",\"fw\":\"0.1.0\","
                 "\"w\":466,\"h\":466,\"shape\":\"round\"}");
    /* Transport v2: enrolled identity, generation and transport version. */
    n = pa_proto_fmt_hello(b, sizeof(b), &info, "pebble-a1b2", "00112233445566778899aabbccddeeff", 3);
    CHECK(n > 0);
    CHECK_STR(b, "{\"t\":\"hello\",\"v\":1,\"device\":\"pebble-a1b2\",\"board\":\"ws_amoled_175c\",\"fw\":\"0.1.0\","
                 "\"w\":466,\"h\":466,\"shape\":\"round\",\"device_id\":\"00112233445566778899aabbccddeeff\","
                 "\"gen\":3,\"tv\":2}");
    /* A malformed id never reaches the wire. */
    pa_proto_fmt_hello(b, sizeof(b), &info, "pebble-a1b2", "00112233\"", 3);
    CHECK(strstr(b, "device_id") == NULL);
    pa_proto_fmt_ack(b, sizeof(b), "n_\"81");
    CHECK_STR(b, "{\"t\":\"ack\",\"id\":\"n_\\\"81\"}");
    pa_proto_fmt_focus(b, sizeof(b), NULL);
    CHECK_STR(b, "{\"t\":\"focus\",\"task\":null}");
    pa_proto_fmt_focus(b, sizeof(b), "t_9f2c");
    CHECK_STR(b, "{\"t\":\"focus\",\"task\":\"t_9f2c\"}");
    pa_proto_fmt_pong(b, sizeof(b));
    CHECK_STR(b, "{\"t\":\"pong\"}");
    pa_proto_fmt_status(b, sizeof(b), 87, false, -58, 3600);
    CHECK_STR(b, "{\"t\":\"status\",\"batt\":87,\"charging\":false,\"rssi\":-58,\"uptime\":3600}");
    CHECK(pa_proto_fmt_ack(b, 8, "long-id") == 0);
    /* Every encoder output must itself be valid JSON. */
    pa_proto_fmt_ack(b, sizeof(b), "tab\there\x01");
    cJSON *j = cJSON_Parse(b);
    CHECK(j != NULL);
    cJSON_Delete(j);
}

/* ---- v1.1 -------------------------------------------------------------------------------- */

static void test_v11_clock(void)
{
    pa_model_init(&M);
    CHECK(!M.have_offset);
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"now\":1764400000,\"utc_offset\":60}") == PA_RX_OK);
    CHECK(M.have_offset && M.utc_offset_min == 60);
    CHECK(rx("{\"t\":\"ping\",\"now\":1764400015,\"utc_offset\":-330}") == PA_RX_OK);
    CHECK(M.utc_offset_min == -330);
    CHECK(rx("{\"t\":\"ping\",\"now\":1764400030,\"utc_offset\":5000}") == PA_RX_OK); /* out of range */
    CHECK(M.utc_offset_min == -330);
    CHECK(rx("{\"t\":\"ping\",\"now\":1764400045,\"utc_offset\":\"60\"}") == PA_RX_OK); /* wrong type */
    CHECK(M.utc_offset_min == -330);
    CHECK(rx("{\"t\":\"ping\",\"now\":1764400060}") == PA_RX_OK); /* v1 ping keeps the offset */
    CHECK(M.utc_offset_min == -330);

    /* 1764400000 = 2025-11-29 07:06:40 UTC */
    CHECK(pa_local_minute(1764400000, 0) == 7 * 60 + 6);
    CHECK(pa_local_minute(1764400000, 60) == 8 * 60 + 6);
    CHECK(pa_local_minute(1764400000, -480) == 23 * 60 + 6); /* previous local day */
    CHECK(pa_local_minute(1764400000, 840) == 21 * 60 + 6);
    CHECK(pa_local_minute(0, 60) == -1);

    CHECK(!pa_quiet_contains(600, 600, 600));     /* equal = none */
    CHECK(pa_quiet_contains(1320, 420, 1320));    /* wraps: start inclusive */
    CHECK(pa_quiet_contains(1320, 420, 0));
    CHECK(pa_quiet_contains(1320, 420, 419));
    CHECK(!pa_quiet_contains(1320, 420, 420));    /* end exclusive */
    CHECK(!pa_quiet_contains(1320, 420, 720));
    CHECK(pa_quiet_contains(60, 300, 120));       /* same-day window */
    CHECK(!pa_quiet_contains(60, 300, 30));
    CHECK(!pa_quiet_contains(1320, 420, -1));     /* unknown time */
}

static void test_v11_settings(void)
{
    pa_model_init(&M);
    pa_settings_t d;
    pa_settings_defaults(&d);
    CHECK(M.settings.sound && M.settings.brightness == d.brightness && !M.settings.ambient);
    CHECK(rx("{\"t\":\"settings\",\"values\":{\"sound\":false,\"volume\":60,\"quiet_start\":1320,"
             "\"quiet_end\":480,\"brightness\":80,\"dim_s\":300,\"off_s\":1800,\"ambient\":true,"
             "\"pickup_wake\":true,\"future\":1}}") == PA_RX_OK);
    CHECK(!M.settings.sound && M.settings.volume == 60 && M.settings.quiet_start == 1320 &&
          M.settings.quiet_end == 480 && M.settings.ambient && M.settings.pickup_wake);
    CHECK(M.settings_dirty == (1u << PA_SET_COUNT) - 1);
    CHECK(pa_model_take_changes(&M, NULL) & PA_CH_SETTINGS);
    M.settings_dirty = 0;
    /* Partial update; clamping; wrong types ignored. */
    CHECK(rx("{\"t\":\"settings\",\"values\":{\"volume\":250,\"brightness\":0,\"dim_s\":-5,"
             "\"ambient\":\"yes\",\"quiet_end\":99999}}") == PA_RX_OK);
    CHECK(M.settings.volume == 100 && M.settings.brightness == 1 && M.settings.dim_s == 0);
    CHECK(M.settings.ambient && !M.settings.sound && M.settings.quiet_end == 1439);
    CHECK(M.settings_dirty == (PA_SET_VOLUME | PA_SET_BRIGHTNESS | PA_SET_DIM_S | PA_SET_QUIET_END));
    CHECK(rx("{\"t\":\"settings\",\"values\":{\"sound\":1}}") == PA_RX_OK); /* numbers as bools */
    CHECK(M.settings.sound);
    CHECK(rx("{\"t\":\"settings\"}") == PA_RX_OK);
    CHECK(rx("{\"t\":\"settings\",\"values\":[1,2]}") == PA_RX_OK);

    /* kv round trip */
    char v[16];
    for (int b = 0; b < PA_SET_COUNT; b++) {
        pa_settings_t a = M.settings, c;
        pa_settings_defaults(&c);
        pa_settings_get_str(&a, b, v, sizeof(v));
        CHECK(pa_settings_set_str(&c, b, v));
        char w[16];
        pa_settings_get_str(&c, b, w, sizeof(w));
        CHECK_STR(v, w);
        CHECK(pa_settings_key(b) != NULL);
    }
    CHECK(pa_settings_key(PA_SET_COUNT) == NULL);
    CHECK(!pa_settings_set_str(&d, 1, "abc"));
    CHECK(!pa_settings_set_str(&d, 1, "101"));
    CHECK(!pa_settings_set_str(&d, 1, "5x"));
    CHECK(!pa_settings_set_str(&d, 99, "1"));
}

static void test_v11_respond(void)
{
    pa_model_init(&M);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t1\",\"phase\":\"waiting_approval\",\"request\":{\"id\":\"r_1\","
             "\"kind\":\"approval\",\"summary\":\"Run x\",\"detail\":\"npm test in ~/proj\",\"offer\":\"0123456789abcdef0123456789abcdef\","
             "\"options\":[{\"id\":\"accept\",\"label\":\"Approve\"},"
             "{\"label\":\"no id\"},7,{\"id\":\"decline\"},{\"id\":\"a3\",\"label\":\"Three\"},"
             "{\"id\":\"a4\",\"label\":\"A label that is far too long\"},{\"id\":\"a5\",\"label\":\"Five\"}]}}}") ==
          PA_RX_OK);
    const pa_task_t *t = &M.tasks[0];
    CHECK(t->n_options == 4);
    CHECK_STR(t->options[0].id, "accept");
    CHECK_STR(t->options[0].label, "Approve");
    CHECK_STR(t->options[1].id, "decline");
    CHECK_STR(t->options[1].label, "decline"); /* label falls back to the id */
    CHECK(strlen(t->options[3].label) <= 16);
    CHECK_STR(t->req_detail, "npm test in ~/proj");
    CHECK_STR(t->req_offer, "0123456789abcdef0123456789abcdef");
    /* v2: options without a valid single-use offer are read-only. */
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t6\",\"request\":{\"id\":\"r\",\"kind\":\"approval\","
             "\"options\":[{\"id\":\"ok\",\"label\":\"OK\"}]}}}") == PA_RX_OK);
    CHECK(pa_model_find_task(&M, "t6")->n_options == 0);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t7\",\"request\":{\"id\":\"r\",\"kind\":\"approval\","
             "\"offer\":\"0123456789ABCDEF0123456789abcdef\",\"options\":[{\"id\":\"ok\",\"label\":\"OK\"}]}}}") == PA_RX_OK);
    CHECK(pa_model_find_task(&M, "t7")->n_options == 0);
    CHECK(pa_model_find_task(&M, "t7")->req_offer[0] == 0);
    CHECK(rx("{\"t\":\"task.del\",\"id\":\"t6\"}") == PA_RX_OK);
    CHECK(rx("{\"t\":\"task.del\",\"id\":\"t7\"}") == PA_RX_OK);
    /* Without a request id nothing can be answered. */
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t2\",\"phase\":\"waiting_input\",\"request\":{\"kind\":\"question\",\"offer\":\"0123456789abcdef0123456789abcdef\","
             "\"options\":[{\"id\":\"a\",\"label\":\"A\"}]}}}") == PA_RX_OK);
    CHECK(M.tasks[1].n_options == 0);
    /* Ids that would be truncated are never answerable. */
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t4\",\"request\":{\"id\":\"r\",\"kind\":\"approval\",\"offer\":\"0123456789abcdef0123456789abcdef\",\"options\":["
             "{\"id\":\"an_option_id_longer_than_24_bytes\",\"label\":\"L\"},{\"id\":\"ok\",\"label\":\"OK\"}]}}}") == PA_RX_OK);
    CHECK(M.tasks[2].n_options == 1);
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t5\",\"request\":{\"id\":\"r_request_id_longer_than_24\",\"kind\":\"approval\",\"offer\":\"0123456789abcdef0123456789abcdef\","
             "\"options\":[{\"id\":\"ok\",\"label\":\"OK\"}]}}}") == PA_RX_OK);
    CHECK(M.tasks[3].n_options == 0);
    /* v1 request: read-only */
    CHECK(rx("{\"t\":\"task\",\"task\":{\"id\":\"t3\",\"request\":{\"id\":\"r\",\"kind\":\"approval\"}}}") == PA_RX_OK);
    CHECK(M.tasks[4].n_options == 0);

    pa_model_take_changes(&M, NULL);
    CHECK(rx("{\"t\":\"respond.result\",\"request\":\"r_1\",\"ok\":true}") == PA_RX_OK);
    CHECK(M.resp.ok && M.resp.count == 1);
    CHECK_STR(M.resp.request, "r_1");
    CHECK(pa_model_take_changes(&M, NULL) & PA_CH_RESPOND);
    CHECK(rx("{\"t\":\"respond.result\",\"request\":\"r_1\",\"ok\":false,\"error\":\"expired\"}") == PA_RX_OK);
    CHECK(!M.resp.ok && M.resp.count == 2);
    CHECK_STR(M.resp.error, "expired");
    CHECK(rx("{\"t\":\"respond.result\",\"ok\":true}") == PA_RX_BAD_FRAME);
    CHECK(M.resp.count == 2);

    char b[PA_TX_BUF];
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t_9f2c", "r_1", "accept", "0123456789abcdef0123456789abcdef") > 0);
    CHECK_STR(b, "{\"t\":\"respond\",\"task\":\"t_9f2c\",\"request\":\"r_1\",\"option\":\"accept\","
                 "\"offer\":\"0123456789abcdef0123456789abcdef\"}");
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t_9f2c", "r_1", "accept", NULL) == 0);
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t_9f2c", "r_1", "accept", "abc") == 0);
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t", "r\"x", "o", "0123456789abcdef0123456789abcdef") > 0);
    cJSON *j = cJSON_Parse(b);
    CHECK(j != NULL);
    cJSON_Delete(j);
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t", "", "o", "0123456789abcdef0123456789abcdef") == 0);
    CHECK(pa_proto_fmt_respond(b, sizeof(b), "t", "r", NULL, "0123456789abcdef0123456789abcdef") == 0);
}

/* ---- fixtures ---------------------------------------------------------------------------- */

typedef void (*line_fn)(const char *frame, size_t len, void *ud);

static int for_each_fixture_frame(line_fn fn, void *ud)
{
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/protocol/fixtures", PEBBLE_REPO_ROOT);
    DIR *d = opendir(dir);
    if (!d) {
        return 0;
    }
    int files = 0;
    struct dirent *e;
    static char line[64 * 1024];
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        if (l < 7 || strcmp(e->d_name + l - 6, ".jsonl") != 0) {
            continue;
        }
        char path[1200];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) {
            continue;
        }
        files++;
        while (fgets(line, sizeof(line), f)) {
            cJSON *root = cJSON_Parse(line);
            if (!root) {
                continue;
            }
            const cJSON *fr = cJSON_GetObjectItemCaseSensitive(root, "frame");
            if (cJSON_IsObject(fr)) {
                char *s = cJSON_PrintUnformatted(fr);
                fn(s, strlen(s), ud);
                cJSON_free(s);
            }
            cJSON_Delete(root);
        }
        fclose(f);
    }
    closedir(d);
    return files;
}

static void check_fixture_frame(const char *frame, size_t len, void *ud)
{
    (void)ud;
    pa_rx_result_t r = pa_proto_handle(&M, frame, len, 0, NULL);
    /* Fixtures may include unknown frame types on purpose (IGNORED) but never malformed ones. */
    if (!(r == PA_RX_OK || r == PA_RX_IGNORED)) {
        fprintf(stderr, "fixture frame rejected (%d): %.80s\n", (int)r, frame);
    }
    CHECK(r == PA_RX_OK || r == PA_RX_IGNORED);
}

static void test_v12_voice(void)
{
    pa_model_init(&M);
    /* Capability comes from hello; a hello without it turns voice off again. */
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"voice\":{\"stt\":true,\"tts\":true,\"actions\":[\"reply\",\"status\",\"bogus\",7]}}") == PA_RX_OK);
    CHECK(M.voice.enabled && M.voice.tts);
    CHECK(M.voice.actions == (PA_VI_BIT(PA_VI_REPLY) | PA_VI_BIT(PA_VI_STATUS)));
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"voice\":{\"stt\":false}}") == PA_RX_OK);
    CHECK(!M.voice.enabled); /* no speech-to-text: nothing to talk to */
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"voice\":\"yes\"}") == PA_RX_OK);
    CHECK(!M.voice.enabled);
    CHECK(rx("{\"t\":\"hello\",\"v\":1,\"voice\":{\"actions\":{\"x\":1}}}") == PA_RX_OK);
    CHECK(M.voice.enabled && M.voice.actions == 0);

    uint32_t c = M.voice.count;
    CHECK(rx("{\"t\":\"voice.transcript\",\"id\":\"v_1\",\"text\":\"hello there\",\"intent\":\"new\","
             "\"offer\":\"fedcba9876543210fedcba9876543210\",\"actions\":[{\"id\":\"create\",\"label\":\"Start\"},{\"label\":\"no id\"},{\"id\":\"an_action_id_longer_than_24_bytes\"},"
             "{\"id\":\"b\"},{\"id\":\"c\"},{\"id\":\"d\"},{\"id\":\"e\"}],"
             "\"projects\":[{\"id\":\"p_1\",\"name\":\"one\"},{\"id\":\"p_2\"},3,{\"id\":\"p_3\"},{\"id\":\"p_4\"},{\"id\":\"p_5\"},"
             "{\"id\":\"p_6\"},{\"id\":\"p_7\"}]}") == PA_RX_OK);
    CHECK(M.voice.count == c + 1 && M.voice.last == PA_VF_TRANSCRIPT && M.voice.intent == PA_VI_NEW);
    CHECK_STR(M.voice.text, "hello there");
    CHECK_STR(M.voice.offer, "fedcba9876543210fedcba9876543210");
    CHECK(M.voice.n_actions == 4);
    CHECK_STR(M.voice.actions_v[0].label, "Start");
    CHECK_STR(M.voice.actions_v[1].id, "b");
    CHECK_STR(M.voice.actions_v[1].label, "b");
    CHECK(M.voice.n_projects == 6);
    CHECK_STR(M.voice.projects[1].name, "p_2");
    CHECK(M.changed & PA_CH_VOICE);
    /* 280-byte text cap, never a split UTF-8 sequence. */
    char big[700] = "{\"t\":\"voice.reply\",\"id\":\"v_1\",\"text\":\"";
    for (int i = 0; i < 200; i++) {
        strcat(big, "\xC3\xA9");
    }
    strcat(big, "\"}");
    CHECK(rx(big) == PA_RX_OK);
    CHECK(M.voice.last == PA_VF_REPLY && strlen(M.voice.text) <= 280 && strlen(M.voice.text) % 2 == 0);
    CHECK(rx("{\"t\":\"voice.result\",\"id\":\"v_1\",\"ok\":false,\"error\":\"expired\"}") == PA_RX_OK);
    CHECK(M.voice.last == PA_VF_RESULT && !M.voice.ok);
    CHECK_STR(M.voice.error, "expired");
    CHECK(rx("{\"t\":\"voice.result\",\"ok\":true}") == PA_RX_BAD_FRAME); /* no id */
    CHECK(rx("{\"t\":\"audio.start\",\"id\":\"a_1\",\"rate\":99999999}") == PA_RX_OK);
    CHECK(M.voice.audio_on && M.voice.audio_rate == 48000);
    CHECK(rx("{\"t\":\"audio.start\",\"id\":\"a_2\"}") == PA_RX_OK);
    CHECK(M.voice.audio_rate == 16000);
    CHECK(rx("{\"t\":\"audio.end\",\"id\":\"a_2\"}") == PA_RX_OK);
    CHECK(!M.voice.audio_on && M.voice.audio_count == 3);

    char b[PA_TX_BUF];
    CHECK(pa_proto_fmt_voice_start(b, sizeof(b), "v_1", PA_VI_NONE, NULL));
    CHECK_STR(b, "{\"t\":\"voice.start\",\"id\":\"v_1\",\"mode\":\"auto\"}");
    CHECK(pa_proto_fmt_voice_start(b, sizeof(b), "v_2", PA_VI_REPLY, "t_\"9"));
    CHECK_STR(b, "{\"t\":\"voice.start\",\"id\":\"v_2\",\"mode\":\"reply\",\"task\":\"t_\\\"9\"}");
    CHECK(pa_proto_fmt_voice_end(b, sizeof(b), "v_1", true));
    CHECK_STR(b, "{\"t\":\"voice.cancel\",\"id\":\"v_1\"}");
    CHECK(pa_proto_fmt_voice_confirm(b, sizeof(b), "v_1", "create", "p_2", NULL));
    CHECK_STR(b, "{\"t\":\"voice.confirm\",\"id\":\"v_1\",\"action\":\"create\",\"project\":\"p_2\"}");
    CHECK(pa_proto_fmt_voice_confirm(b, sizeof(b), "v_1", "send", NULL, "0123456789abcdef0123456789abcdef"));
    CHECK_STR(b, "{\"t\":\"voice.confirm\",\"id\":\"v_1\",\"action\":\"send\",\"offer\":\"0123456789abcdef0123456789abcdef\"}");
    CHECK(!pa_proto_fmt_voice_confirm(b, sizeof(b), "v_1", "", NULL, NULL));
    CHECK(!pa_proto_fmt_voice_end(b, sizeof(b), "", false));
}

static void test_fixtures(void)
{
    pa_model_init(&M);
    int n = for_each_fixture_frame(check_fixture_frame, NULL);
    CHECK(n >= 8);
}

/* ---- fuzz ------------------------------------------------------------------------------- */

static uint32_t s_rng = 0x9E3779B9u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

static bool terminated(const char *s, size_t n)
{
    return memchr(s, 0, n) != NULL;
}

static void check_invariants(void)
{
    CHECK(M.n_tasks <= PA_MAX_TASKS);
    CHECK(M.n_quotas <= PA_MAX_QUOTAS);
    CHECK(M.n_envs <= PA_MAX_ENVS);
    CHECK(M.nq_len <= PA_NOTIFY_Q);
    for (int i = 0; i < M.n_tasks; i++) {
        const pa_task_t *t = &M.tasks[i];
        CHECK(terminated(t->id, sizeof(t->id)) && terminated(t->title, sizeof(t->title)) &&
              terminated(t->req_summary, sizeof(t->req_summary)));
        CHECK((unsigned)t->phase < PA_PHASE_COUNT);
        CHECK(t->id[0] != 0);
    }
    for (int i = 0; i < M.n_quotas; i++) {
        CHECK(M.quotas[i].n_windows <= PA_MAX_WINDOWS);
        for (int k = 0; k < M.quotas[i].n_windows; k++) {
            CHECK(M.quotas[i].w[k].used >= -1 && M.quotas[i].w[k].used <= 100);
        }
    }
}

static int s_fuzz_iters;

static void fuzz_frame(const char *frame, size_t len, void *ud)
{
    (void)ud;
    static char buf[20000];
    if (len >= sizeof(buf) / 2) {
        return;
    }
    static const char tokens[] = "{}[]\",:0123456789-.eE\\ntfu\x80\xC3\xFF";
    for (int it = 0; it < 120; it++) {
        memcpy(buf, frame, len);
        size_t n = len;
        int muts = 1 + (int)(rnd() % 6);
        for (int k = 0; k < muts && n > 0; k++) {
            size_t pos = rnd() % n;
            switch (rnd() % 5) {
            case 0: /* flip */
                buf[pos] = (char)(rnd() & 0xFF);
                break;
            case 1: /* token replace */
                buf[pos] = tokens[rnd() % (sizeof(tokens) - 1)];
                break;
            case 2: /* truncate */
                n = pos;
                break;
            case 3: /* duplicate a chunk */
                if (n + 64 < sizeof(buf)) {
                    size_t l = rnd() % 64;
                    if (pos + l > n) {
                        l = n - pos;
                    }
                    memmove(buf + pos + l, buf + pos, n - pos);
                    n += l;
                }
                break;
            default: /* delete */
                memmove(buf + pos, buf + pos + 1, n - pos - 1);
                n--;
                break;
            }
        }
        pa_proto_handle(&M, buf, n, (uint32_t)rnd(), NULL);
        s_fuzz_iters++;
        if ((s_fuzz_iters & 63) == 0) {
            check_invariants();
            pa_transitions_t tr;
            pa_model_take_changes(&M, &tr);
            pa_notify_t nn;
            while (pa_model_pop_notify(&M, &nn)) {
            }
        }
    }
}

static void test_fuzz(void)
{
    pa_model_init(&M);
    for_each_fixture_frame(fuzz_frame, NULL);
    check_invariants();
    /* random garbage, too */
    static const char alphabet[] = "{}[]\":,tasknotify0123 \\";
    char g[512];
    for (int i = 0; i < 20000; i++) {
        size_t n = rnd() % sizeof(g);
        for (size_t k = 0; k < n; k++) {
            g[k] = alphabet[rnd() % (sizeof(alphabet) - 1)];
        }
        pa_proto_handle(&M, g, n, 0, NULL);
    }
    check_invariants();
    printf("fuzz: %d mutated frames + 20000 random inputs\n", s_fuzz_iters);
}

int main(void)
{
    test_util();
    test_enums();
    test_hello_ping();
    test_errors();
    test_state_and_tasks();
    test_quota();
    test_notify();
    test_encoders();
    test_v11_clock();
    test_v11_settings();
    test_v11_respond();
    test_v12_voice();
    test_fixtures();
    test_fuzz();
    printf("%d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
