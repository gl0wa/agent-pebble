/*
 * App-level behaviour tests: the real pebble_app + LVGL, headless, on a fake clock, with the sim
 * HAL (in-memory kv, counted sounds/haptics, recorded tx) and a scripted touch pointer.
 * Covers v1.1: settings persistence, clock/quiet hours, ambient power states, hold-to-confirm
 * respond, crash report, subagent navigation. SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal_sim.h"
#include "lvgl.h"
#include "pa_ui.h"
#include "pebble_app.h"
#include "pebble_app_debug.h"

static int s_fail, s_checks;

#define CHECK(c)                                                                  \
    do {                                                                          \
        s_checks++;                                                               \
        if (!(c)) {                                                               \
            s_fail++;                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                         \
    } while (0)

#define NOW "1764400000" /* 07:06:40 UTC */

static uint16_t *s_fb;
static uint32_t s_t;
static struct {
    int32_t x, y;
    uint32_t from, to;
} s_touch;

static uint32_t tick(void) { return sim_clock_get(); }

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    uint32_t t = sim_clock_get();
    data->point.x = s_touch.x;
    data->point.y = s_touch.y;
    data->state = (t >= s_touch.from && t < s_touch.to) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run(uint32_t ms)
{
    for (uint32_t end = s_t + ms; s_t < end;) {
        s_t += 5;
        sim_clock_set(s_t);
        lv_timer_handler();
    }
}

static void rx(const char *json)
{
    pebble_app_on_message(json, strlen(json));
    run(10);
}

/* Boot the app; the kv store is kept across boots unless `wipe`. Connects unless `connect` is false. */
static void boot(const char *board, bool wipe, bool connect)
{
    if (wipe) {
        hal_sim_kv_reset();
    }
    lv_init();
    s_t = 0;
    sim_clock_set(0);
    lv_tick_set_cb(tick);
    const sim_board_t *b = sim_board_find(board);
    const pebble_hal_t *hal = hal_sim_init(b, true, true);
    s_fb = calloc(1, (size_t)b->w * b->h * 2);
    lv_display_t *disp = lv_display_create(b->w, b->h);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_fb, NULL, (uint32_t)b->w * b->h * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    memset(&s_touch, 0, sizeof(s_touch));
    lv_indev_t *ti = lv_indev_create();
    lv_indev_set_type(ti, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(ti, touch_read);
    lv_indev_set_display(ti, disp);
    pebble_app_init(disp, hal);
    if (connect) {
        pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    }
    run(50);
}

static void shutdown(void)
{
    lv_deinit();
    free(s_fb);
    s_fb = NULL;
}

static bool kv_is(const char *key, const char *want)
{
    char v[32];
    return hal_sim_kv_lookup(key, v, sizeof(v)) && strcmp(v, want) == 0;
}

static bool sent(const char *needle)
{
    return strstr(hal_sim_tx_log(), needle) != NULL;
}

/* Press at the centre of option button `i` for `ms`, then let it settle. */
static bool hold_option(int i, uint32_t ms)
{
    int32_t x, y;
    if (!pebble_app_debug_option_center(i, &x, &y)) {
        return false;
    }
    s_touch.x = x;
    s_touch.y = y;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 10 + ms;
    run(ms + 120);
    return true;
}

/* ---- tests -------------------------------------------------------------------------------- */

static void test_settings_persist(void)
{
    hal_sim_kv_reset();
    hal_sim_kv_preset("bright", "55"); /* legacy M1 key */
    boot("round466", false, true);
    CHECK(pebble_app_debug_model()->settings.brightness == 55);
    CHECK(hal_sim_brightness() == 55);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    CHECK(kv_is("utc_offset", "60"));
    rx("{\"t\":\"settings\",\"values\":{\"volume\":45,\"ambient\":true,\"quiet_start\":1320,\"quiet_end\":420,"
       "\"brightness\":70}}");
    CHECK(kv_is("volume", "45") && kv_is("ambient", "1") && kv_is("quiet_start", "1320") && kv_is("brightness", "70"));
    CHECK(hal_sim_volume() == 45);
    CHECK(hal_sim_brightness() == 70);
    uint32_t w = hal_sim_kv_writes();
    rx("{\"t\":\"settings\",\"values\":{\"volume\":45}}"); /* unchanged: no flash write */
    CHECK(hal_sim_kv_writes() == w);
    rx("{\"t\":\"settings\",\"values\":{\"sound\":false}}"); /* partial */
    CHECK(kv_is("sound", "0") && kv_is("volume", "45"));
    CHECK(hal_sim_volume() == 0); /* sound off mutes */
    shutdown();

    boot("round466", false, false); /* reboot: everything comes back from kv */
    const pa_settings_t *s = &pebble_app_debug_model()->settings;
    CHECK(!s->sound && s->volume == 45 && s->ambient && s->quiet_start == 1320 && s->quiet_end == 420);
    CHECK(s->brightness == 70); /* the new key wins over the legacy one */
    CHECK(pebble_app_debug_model()->have_offset && pebble_app_debug_model()->utc_offset_min == 60);
    shutdown();
}

static void test_clock_and_quiet(void)
{
    boot("round466", true, true);
    char clk[8];
    CHECK(!pa_clock_text(clk, sizeof(clk))); /* unknown time: no clock */
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    CHECK(pa_clock_text(clk, sizeof(clk)) && strcmp(clk, "08:06") == 0);
    run(60000);
    CHECK(pa_clock_text(clk, sizeof(clk)) && strcmp(clk, "08:07") == 0);
    CHECK(!g_pa.quiet);

    /* Outside quiet hours: attention cue plays. */
    uint32_t snd = hal_sim_sound_count();
    rx("{\"t\":\"notify\",\"id\":\"n1\",\"level\":\"attention\",\"kind\":\"needs_approval\",\"title\":\"p\",\"text\":\"x\"}");
    CHECK(hal_sim_sound_count() == snd + 1);
    pebble_app_debug_dismiss();

    /* Quiet window 22:00-07:00 and a host at UTC-8 (23:07 local). */
    rx("{\"t\":\"settings\",\"values\":{\"quiet_start\":1320,\"quiet_end\":420,\"brightness\":90}}");
    rx("{\"t\":\"ping\",\"now\":1764400060,\"utc_offset\":-480}");
    CHECK(g_pa.quiet);
    CHECK(hal_sim_brightness() <= PEBBLE_CFG_QUIET_BRIGHTNESS);
    snd = hal_sim_sound_count();
    uint32_t hap = hal_sim_haptic_count();
    hal_sim_tx_log_clear();
    rx("{\"t\":\"notify\",\"id\":\"n2\",\"level\":\"info\",\"kind\":\"completed\",\"title\":\"p\",\"text\":\"done\"}");
    CHECK(!g_pa.ov.shown);     /* info toast: not shown at night */
    CHECK(sent("\"id\":\"n2\"")); /* but acknowledged */
    rx("{\"t\":\"notify\",\"id\":\"n3\",\"level\":\"error\",\"kind\":\"failed\",\"title\":\"p\",\"text\":\"boom\"}");
    CHECK(g_pa.ov.shown);      /* errors still show */
    CHECK(hal_sim_sound_count() == snd && hal_sim_haptic_count() == hap); /* silently */
    CHECK(hal_sim_brightness() <= PEBBLE_CFG_QUIET_BRIGHTNESS);
    pebble_app_debug_dismiss();

    /* Leaving the window (07:00 local) restores brightness. */
    rx("{\"t\":\"ping\",\"now\":1764428400,\"utc_offset\":-480}"); /* 15:00 UTC = 07:00 local */
    CHECK(!g_pa.quiet);
    CHECK(hal_sim_brightness() == 90);
    shutdown();
}

static void test_ambient(void)
{
    boot("round466", true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    rx("{\"t\":\"state\",\"seq\":1,\"tasks\":[{\"id\":\"a\",\"title\":\"A\",\"phase\":\"waiting_input\","
       "\"request\":{\"id\":\"r\",\"kind\":\"question\",\"summary\":\"?\"}}]}");
    rx("{\"t\":\"settings\",\"values\":{\"ambient\":true,\"dim_s\":5,\"off_s\":20,\"pickup_wake\":true}}");
    run(3000);
    CHECK(pebble_app_debug_power() == PA_PWR_ACTIVE);
    run(3000);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT);
    CHECK(hal_sim_brightness() == PEBBLE_CFG_DIM_BRIGHTNESS);
    CHECK(!lv_obj_has_flag(g_pa.amb.root, LV_OBJ_FLAG_HIDDEN));
    CHECK(strcmp(lv_label_get_text(g_pa.amb.clock), "08:06") == 0);
    run(20000);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT); /* someone needs you: never off */

    pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
    run(50);
    CHECK(pebble_app_debug_power() == PA_PWR_ACTIVE);
    CHECK(lv_obj_has_flag(g_pa.amb.root, LV_OBJ_FLAG_HIDDEN));

    /* Nothing pending: ambient, then off. A notification brings the full UI back. */
    rx("{\"t\":\"task\",\"task\":{\"id\":\"a\",\"title\":\"A\",\"phase\":\"completed\"}}");
    run(6000);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT);
    run(16000);
    CHECK(pebble_app_debug_power() == PA_PWR_OFF);
    CHECK(hal_sim_brightness() == 0);
    rx("{\"t\":\"notify\",\"id\":\"n9\",\"level\":\"info\",\"kind\":\"completed\",\"title\":\"p\",\"text\":\"done\"}");
    CHECK(pebble_app_debug_power() == PA_PWR_ACTIVE);

    /* pickup_wake off: the IMU no longer wakes it. */
    rx("{\"t\":\"settings\",\"values\":{\"pickup_wake\":false}}");
    pebble_app_debug_dismiss();
    run(7000);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT);
    pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
    run(50);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT);
    pebble_app_on_button(); /* lock even from ambient mode */
    CHECK(hal_sim_brightness() == 0);
    rx("{\"t\":\"settings\",\"values\":{\"pickup_wake\":true}}");
    pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
    rx("{\"t\":\"notify\",\"id\":\"locked\",\"level\":\"error\",\"kind\":\"failed\",\"title\":\"Test\"}");
    s_touch.from = s_t;
    s_touch.to = s_t + 500;
    run(2000);
    CHECK(hal_sim_brightness() == 0 && g_pa.screen_locked);
    pebble_app_on_button();
    run(50);
    CHECK(pebble_app_debug_power() == PA_PWR_ACTIVE);

    /* ambient off: plain dim */
    rx("{\"t\":\"settings\",\"values\":{\"ambient\":false}}");
    run(6000);
    CHECK(pebble_app_debug_power() == PA_PWR_DIM);
    shutdown();
}

#define TASK_OPTS                                                                                         \
    "{\"t\":\"state\",\"seq\":1,\"tasks\":[{\"id\":\"t_r01\",\"title\":\"Flash\",\"phase\":\"waiting_approval\"," \
    "\"request\":{\"id\":\"r_o1\",\"kind\":\"approval\",\"summary\":\"Run x\",\"detail\":\"x in repo\","     \
    "\"offer\":\"a1b2c3d4e5f60718293a4b5c6d7e8f90\",\"options\":["                                                       \
    "{\"id\":\"accept\",\"label\":\"Approve\"},{\"id\":\"decline\",\"label\":\"Deny\"}]}}]}"

static void test_respond(const char *board)
{
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    rx(TASK_OPTS);
    CHECK(pebble_app_debug_open_detail("t_r01"));
    run(300);
    hal_sim_tx_log_clear();

    /* A tap, and a hold released early, never respond. */
    CHECK(hold_option(0, 80));
    CHECK(!sent("\"respond\""));
    CHECK(hold_option(0, 800));
    CHECK(!sent("\"respond\""));
    CHECK(g_pa.resp.state == PA_RESP_IDLE);
    CHECK(g_pa.detail.open); /* the tap did not bubble to "tap to go back" */

    /* Holding past 1.2 s sends exactly one respond. */
    uint32_t hap = hal_sim_haptic_count();
    CHECK(hold_option(1, 1400));
    CHECK(sent("{\"t\":\"respond\",\"task\":\"t_r01\",\"request\":\"r_o1\",\"option\":\"decline\","
               "\"offer\":\"a1b2c3d4e5f60718293a4b5c6d7e8f90\"}"));
    CHECK(strstr(strstr(hal_sim_tx_log(), "\"respond\"") + 1, "\"respond\"") == NULL);
    CHECK(hal_sim_haptic_count() >= hap + 2); /* tick at press + confirm */
    CHECK(g_pa.resp.state == PA_RESP_PENDING);
    CHECK(lv_obj_has_flag(g_pa.detail.resp.row, LV_OBJ_FLAG_HIDDEN)); /* buttons replaced by the spinner */

    /* Failure: error text, buttons back. */
    rx("{\"t\":\"respond.result\",\"request\":\"r_o1\",\"ok\":false,\"error\":\"Request expired\"}");
    CHECK(g_pa.resp.state == PA_RESP_ERR);
    CHECK(strcmp(lv_label_get_text(g_pa.detail.resp.st_lbl), "Request expired") == 0);
    CHECK(!lv_obj_has_flag(g_pa.detail.resp.row, LV_OBJ_FLAG_HIDDEN));

    /* Retry -> success; the request clears with the next task update. */
    hal_sim_tx_log_clear();
    CHECK(hold_option(0, 1400));
    CHECK(sent("\"option\":\"accept\""));
    rx("{\"t\":\"respond.result\",\"request\":\"r_o1\",\"ok\":true}");
    CHECK(g_pa.resp.state == PA_RESP_OK);
    rx("{\"t\":\"task\",\"task\":{\"id\":\"t_r01\",\"title\":\"Flash\",\"phase\":\"running\"}}");
    CHECK(!lv_obj_has_flag(g_pa.detail.resp.root, LV_OBJ_FLAG_HIDDEN)); /* check stays briefly */
    run(5000);
    CHECK(g_pa.resp.state == PA_RESP_IDLE);
    CHECK(lv_obj_has_flag(g_pa.detail.resp.root, LV_OBJ_FLAG_HIDDEN));

    /* Stale results are ignored; no answer within the timeout is an error. */
    rx("{\"t\":\"respond.result\",\"request\":\"r_zz\",\"ok\":true}");
    CHECK(g_pa.resp.state == PA_RESP_IDLE);
    rx(TASK_OPTS);
    CHECK(hold_option(0, 1400));
    CHECK(g_pa.resp.state == PA_RESP_PENDING);
    run(PEBBLE_CFG_RESPOND_TIMEOUT_MS + 1200);
    CHECK(g_pa.resp.state == PA_RESP_ERR);
    shutdown();

    /* From the notification card; without options the card is read-only. */
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    rx(TASK_OPTS);
    rx("{\"t\":\"notify\",\"id\":\"n_o1\",\"task\":\"t_r01\",\"level\":\"attention\",\"kind\":\"needs_approval\","
       "\"title\":\"p\",\"text\":\"Run x\"}");
    run(400);
    CHECK(g_pa.ov.shown);
    hal_sim_tx_log_clear();
    CHECK(hold_option(0, 1400));
    CHECK(sent("\"option\":\"accept\""));
    CHECK(g_pa.ov.shown); /* tap-to-dismiss did not fire */
    rx("{\"t\":\"respond.result\",\"request\":\"r_o1\",\"ok\":true}");
    run(2000);
    CHECK(!g_pa.ov.shown); /* dismissed after the check */
    CHECK(sent("{\"t\":\"ack\",\"id\":\"n_o1\"}"));
    rx("{\"t\":\"task\",\"task\":{\"id\":\"t_b\",\"title\":\"B\",\"phase\":\"waiting_approval\","
       "\"request\":{\"id\":\"r_b\",\"kind\":\"approval\",\"summary\":\"Run y\"}}}");
    rx("{\"t\":\"notify\",\"id\":\"n_b\",\"task\":\"t_b\",\"level\":\"attention\",\"kind\":\"needs_approval\","
       "\"title\":\"p\",\"text\":\"Run y\"}");
    run(300);
    int32_t x, y;
    CHECK(!pebble_app_debug_option_center(0, &x, &y));
    CHECK(!lv_obj_has_flag(g_pa.ov.ro_hint, LV_OBJ_FLAG_HIDDEN)); /* "Respond on your computer" */
    /* v2: options without a single-use offer stay read-only; the card shows summary and detail. */
    pebble_app_debug_dismiss();
    rx("{\"t\":\"task\",\"task\":{\"id\":\"t_c\",\"title\":\"C\",\"phase\":\"waiting_approval\","
       "\"request\":{\"id\":\"r_c\",\"kind\":\"approval\",\"summary\":\"Edit: src/app.ts\",\"detail\":\"Adds a "
       "retry\",\"options\":[{\"id\":\"accept\",\"label\":\"OK\"}]}}}");
    rx("{\"t\":\"notify\",\"id\":\"n_c\",\"task\":\"t_c\",\"level\":\"attention\",\"kind\":\"needs_approval\","
       "\"title\":\"p\",\"text\":\"toast text\"}");
    run(300);
    CHECK(strcmp(g_pa.ov.cur.id, "n_c") == 0);
    CHECK(!pebble_app_debug_option_center(0, &x, &y));
    CHECK(!lv_obj_has_flag(g_pa.ov.ro_hint, LV_OBJ_FLAG_HIDDEN));
    CHECK(strcmp(lv_label_get_text(g_pa.ov.text), "Edit: src/app.ts") == 0);
    CHECK(!lv_obj_has_flag(g_pa.ov.det, LV_OBJ_FLAG_HIDDEN));
    CHECK(strcmp(lv_label_get_text(g_pa.ov.det), "Adds a retry") == 0);
    shutdown();
}

static void test_crash(void)
{
    boot("round466", true, false);
    hal_sim_set_crash("{\"t\":\"crash\",\"reason\":\"panic\",\"fw\":\"0.1.1\",\"pc\":\"0x42001234\"}");
    pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    const char *log = hal_sim_tx_log();
    const char *nl = strchr(log, '\n');
    CHECK(strncmp(log, "{\"t\":\"hello\"", 12) == 0);
    CHECK(nl && strncmp(nl + 1, "{\"t\":\"crash\"", 12) == 0); /* right after hello */
    pebble_app_on_connection(PEBBLE_CONN_SEARCHING, NULL);
    hal_sim_tx_log_clear();
    pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    CHECK(!sent("\"crash\"")); /* once */
    shutdown();
}

static void test_subagents(void)
{
    boot("round466", true, true);
    rx("{\"t\":\"state\",\"seq\":1,\"tasks\":[{\"id\":\"p\",\"title\":\"Parent\",\"phase\":\"running\",\"children\":3},"
       "{\"id\":\"k1\",\"parent\":\"p\",\"title\":\"Kid one\",\"phase\":\"completed\"},"
       "{\"id\":\"k2\",\"parent\":\"p\",\"title\":\"Kid two\",\"phase\":\"running\",\"progress\":{\"done\":1,\"total\":4}},"
       "{\"id\":\"g1\",\"parent\":\"k2\",\"title\":\"Grandkid\",\"phase\":\"running\"}]}");
    CHECK(pebble_app_debug_open_detail("p"));
    run(300);
    CHECK(strcmp(lv_label_get_text(g_pa.detail.kids_hdr), "3 SUBAGENTS") == 0);
    CHECK(!lv_obj_has_flag(g_pa.detail.kid[1], LV_OBJ_FLAG_HIDDEN));
    CHECK(lv_obj_has_flag(g_pa.detail.kid[2], LV_OBJ_FLAG_HIDDEN));
    CHECK(strcmp(g_pa.detail.kid_id[0], "k2") == 0); /* active first */
    CHECK(strcmp(lv_label_get_text(g_pa.detail.kids_more), "+1 not listed") == 0);
    hal_sim_tx_log_clear();
    int32_t x, y;
    CHECK(pebble_app_debug_child_center(0, &x, &y));
    s_touch.x = x;
    s_touch.y = y;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 80;
    run(300);
    CHECK(pebble_app_debug_detail_task() && strcmp(pebble_app_debug_detail_task(), "k2") == 0);
    CHECK(sent("{\"t\":\"focus\",\"task\":\"k2\"}"));
    CHECK(!lv_obj_has_flag(g_pa.detail.parent, LV_OBJ_FLAG_HIDDEN)); /* "^ Parent" */
    CHECK(pebble_app_debug_child_center(0, &x, &y));                 /* grandchild row */
    pa_detail_back();
    run(50);
    CHECK(strcmp(pebble_app_debug_detail_task(), "p") == 0);
    pa_detail_back();
    run(50);
    CHECK(pebble_app_debug_detail_task() == NULL);
    CHECK(sent("{\"t\":\"focus\",\"task\":null}"));
    shutdown();
}

/* Press at (x, y) for `ms` (moving by dx at half time if dx != 0), then settle. */
static void press_at(int32_t x, int32_t y, uint32_t ms)
{
    s_touch.x = x;
    s_touch.y = y;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 10 + ms;
    run(ms + 120);
}

static void test_request_queue(const char *board)
{
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW "}");
    rx("{\"t\":\"state\",\"seq\":1,\"tasks\":[{\"id\":\"a\",\"title\":\"A\",\"phase\":\"waiting_input\","
       "\"request\":{\"id\":\"q1\",\"kind\":\"question\"}},{\"id\":\"b\",\"title\":\"B\",\"phase\":\"waiting_input\","
       "\"request\":{\"id\":\"q2\",\"kind\":\"question\"}}]}");
    rx("{\"t\":\"notify\",\"id\":\"n1\",\"task\":\"a\",\"kind\":\"needs_input\",\"title\":\"A\"}");
    rx("{\"t\":\"notify\",\"id\":\"n2\",\"task\":\"b\",\"kind\":\"needs_input\",\"title\":\"B\"}");
    run(500);
    CHECK(!lv_obj_has_flag(g_pa.ov.next, LV_OBJ_FLAG_HIDDEN));
    hal_sim_tx_log_clear();
    press_at(g_pa.L.w / 2, g_pa.L.h / 2, 100);
    CHECK(!g_pa.ov.shown && g_pa.detail.open && !strcmp(g_pa.detail.task_id, "a"));
    CHECK(g_pa.model.nq_len == 1 && sent("\"id\":\"n1\"") && !sent("\"id\":\"n2\""));
    pa_detail_back();
    run(500);
    CHECK(g_pa.ov.shown && !strcmp(g_pa.ov.cur.task, "b"));
    CHECK(lv_obj_has_flag(g_pa.ov.next, LV_OBJ_FLAG_HIDDEN));
    rx("{\"t\":\"notify\",\"id\":\"n3\",\"task\":\"a\",\"kind\":\"needs_input\",\"title\":\"A\"}");
    run(300);
    lv_area_t box;
    lv_obj_get_coords(g_pa.ov.next, &box);
    press_at((box.x1 + box.x2) / 2, (box.y1 + box.y2) / 2, 100);
    CHECK(!g_pa.detail.open && g_pa.ov.shown && !strcmp(g_pa.ov.cur.task, "a"));
    CHECK(sent("\"id\":\"n2\""));
    /* A replacement request invalidates the displayed card and a resolved one skips its queued reminder. */
    rx("{\"t\":\"notify\",\"id\":\"n4\",\"task\":\"b\",\"kind\":\"info\",\"title\":\"Still waiting\"}");
    rx("{\"t\":\"task\",\"task\":{\"id\":\"b\",\"title\":\"B\",\"phase\":\"running\"}}");
    rx("{\"t\":\"task\",\"task\":{\"id\":\"a\",\"title\":\"A\",\"phase\":\"waiting_input\","
       "\"request\":{\"id\":\"q3\",\"kind\":\"question\"}}}");
    run(300);
    CHECK(!g_pa.ov.shown && !g_pa.model.nq_len);
    CHECK(sent("\"id\":\"n3\"") && sent("\"id\":\"n4\""));
    rx("{\"t\":\"notify\",\"id\":\"n5\",\"task\":\"a\",\"kind\":\"info\",\"title\":\"Still waiting\"}");
    run(400);
    press_at(g_pa.L.w / 2, g_pa.L.h / 2, 100);
    CHECK(g_pa.detail.open && !strcmp(g_pa.detail.task_id, "a"));
    CHECK(!sent("\"respond\""));
    pa_detail_close();
    rx(TASK_OPTS);
    rx("{\"t\":\"notify\",\"id\":\"hold\",\"task\":\"t_r01\",\"kind\":\"needs_approval\",\"title\":\"A\"}");
    run(400);
    int32_t x = 0, y = 0;
    CHECK(pebble_app_debug_option_center(0, &x, &y));
    s_touch.x = x;
    s_touch.y = y;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 1510;
    run(800);
    CHECK(g_pa.ov.resp.hold == 0);
    rx("{\"t\":\"task\",\"task\":{\"id\":\"t_r01\",\"title\":\"B\",\"phase\":\"waiting_approval\","
       "\"request\":{\"id\":\"replacement\",\"kind\":\"approval\",\"summary\":\"Run y\"}}}");
    run(900);
    CHECK(!g_pa.ov.shown && !sent("\"respond\""));
    shutdown();
}

static void test_request_guidance(void)
{
    boot("round466", true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW "}");
    rx("{\"t\":\"state\",\"seq\":1,\"tasks\":[{\"id\":\"a\",\"title\":\"Choose a chart\","
       "\"phase\":\"waiting_input\",\"request\":{\"id\":\"q\",\"kind\":\"question\","
       "\"summary\":\"Input needed\"}}]}");
    run(500);
    CHECK(strcmp(lv_label_get_text(g_pa.home.sub), "Choose a chart") == 0);
    press_at(233, 190, 100);
    CHECK(g_pa.detail.open && strcmp(g_pa.detail.task_id, "a") == 0);
    CHECK(strcmp(lv_label_get_text(g_pa.detail.ro_hint), "Reply on your computer") == 0);
    pa_detail_close();
    rx("{\"t\":\"notify\",\"id\":\"n\",\"task\":\"a\",\"level\":\"attention\","
       "\"kind\":\"needs_input\",\"title\":\"Garden\",\"text\":\"Input needed\"}");
    run(500);
    CHECK(strcmp(lv_label_get_text(g_pa.ov.text), "Choose a chart") == 0);
    hal_sim_tx_log_clear();
    press_at(233, 230, 100);
    CHECK(!g_pa.ov.shown && g_pa.detail.open && strcmp(g_pa.detail.task_id, "a") == 0);
    CHECK(sent("{\"t\":\"ack\"") && !sent("{\"t\":\"respond\""));
    shutdown();
}

static void test_provisioning(const char *board)
{
    bool round = strcmp(board, "round466") == 0;
    int32_t cx = round ? 233 : 160, cy = round ? 300 : 140;
    boot(board, true, false);
    pebble_app_on_connection(PEBBLE_CONN_NO_WIFI, NULL);
    run(100);

    /* Taps and short holds do nothing; 3 s opens the sheet (never starts by itself). */
    press_at(cx, cy, 80);
    press_at(cx, cy, 2500);
    CHECK(pebble_app_debug_prov_sheet() == 0);
    press_at(cx, cy, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 1);
    CHECK(hal_sim_prov_calls() == 0);
    /* Cancel by tapping outside the button; it also closes by itself after 30 s. */
    press_at(round ? 233 : 300, round ? 440 : 225, 80);
    CHECK(pebble_app_debug_prov_sheet() == 0);
    press_at(cx, cy, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 1);
    run(31000);
    CHECK(pebble_app_debug_prov_sheet() == 0);

    /* A drag during the hold cancels it. */
    s_touch.x = cx;
    s_touch.y = cy;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 3500;
    run(1000);
    s_touch.x = cx + 40;
    run(2700);
    CHECK(pebble_app_debug_prov_sheet() == 0);

    /* Sheet: tap and a short hold on Start do nothing; a 1.2 s hold calls the HAL once. */
    press_at(cx, cy, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 1);
    CHECK(hold_option(0, 100));
    CHECK(hold_option(0, 900));
    CHECK(hal_sim_prov_calls() == 0);
    CHECK(hold_option(0, 1400));
    CHECK(hal_sim_prov_calls() == 1);
    CHECK(pebble_app_debug_prov_sheet() == 2);
    hal_sim_take_prov_request();

    /* Firmware reports provisioning: QR + PIN screen, payload for the ESP app, countdown, stays on. */
    pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, "PROV_pebble-a1b2 123456");
    run(100);
    CHECK(pebble_app_debug_prov_shown());
    CHECK(pebble_app_debug_prov_sheet() == 0);
    CHECK(strcmp(pebble_app_debug_prov_payload(),
                 "{\"ver\":\"v1\",\"name\":\"PROV_pebble-a1b2\",\"pop\":\"123456\",\"transport\":\"ble\"}") == 0);
    CHECK(strcmp(lv_label_get_text(g_pa.prov.pin), "123 456") == 0);
    CHECK(!lv_obj_has_flag(g_pa.prov.qr, LV_OBJ_FLAG_HIDDEN));
    CHECK(strcmp(lv_label_get_text(g_pa.prov.left), "10:00 left") == 0);
    run(62000);
    CHECK(strncmp(lv_label_get_text(g_pa.prov.left), "8:5", 3) == 0); /* 1 Hz tick phase */
    run(400000); /* way past dim_s/off_s */
    CHECK(pebble_app_debug_power() == PA_PWR_ACTIVE);
    /* A detail without a PIN: no QR, never a bogus one. */
    pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, "PROV_pebble-a1b2");
    run(50);
    CHECK(pebble_app_debug_prov_payload()[0] == 0);
    CHECK(lv_obj_has_flag(g_pa.prov.qr, LV_OBJ_FLAG_HIDDEN));
    pebble_app_on_connection(PEBBLE_CONN_SEARCHING, NULL);
    run(50);
    CHECK(!pebble_app_debug_prov_shown());
    shutdown();

    /* Connected Home: only the status area reacts; the rest of Home does not. */
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    press_at(cx, round ? 233 : 150, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 0);
    press_at(round ? 233 : 280, round ? 60 : 15, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 1);
    shutdown();

    /* Without hal->start_provisioning the gesture does nothing. */
    boot(board, true, false);
    hal_sim_set_provisioning_hook(false);
    pebble_app_on_connection(PEBBLE_CONN_NO_WIFI, NULL);
    run(100);
    press_at(cx, cy, 3300);
    CHECK(pebble_app_debug_prov_sheet() == 0);
    shutdown();
}

/* ---- voice (v1.2) ------------------------------------------------------------------------ */

#define HELLO_VOICE                                                                                  \
    "{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60,\"voice\":{\"stt\":true,\"tts\":true," \
    "\"actions\":[\"reply\",\"answer\",\"status\",\"new\"]}}"
#define TASK_RUN "{\"t\":\"task\",\"task\":{\"id\":\"t_v1\",\"title\":\"Tune the buffer\",\"phase\":\"running\"}}"

static void test_recovery(void)
{
    boot("round466", true, true);
    rx(HELLO_VOICE);
    rx(TASK_OPTS);
    CHECK(pebble_app_debug_open_detail("t_r01"));
    run(300);
    CHECK(hold_option(0, 80));
    pebble_app_on_connection(PEBBLE_CONN_NO_WIFI, NULL);
    int64_t frozen = pa_snapshot_time();
    run(2000);
    CHECK(frozen > 0 && pa_snapshot_time() == frozen && pa_now() > frozen);
    CHECK(!hold_option(0, 1500));
    CHECK(!pebble_app_on_ptt(true));
    pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\"}");
    CHECK(!pa_model_live(&g_pa.model) && g_pa.model.n_tasks == 1);
    CHECK(!hold_option(0, 1500));
    CHECK(!pebble_app_on_ptt(true));
    CHECK(!sent("\"respond\""));
    rx(TASK_OPTS);
    CHECK(pa_model_live(&g_pa.model));
    CHECK(hold_option(0, 1400) && sent("\"respond\""));
    shutdown();
}

static bool mic_xy(int which, int32_t *x, int32_t *y)
{
    run(10);
    return pebble_app_debug_mic_center(which, x, y);
}

/* Press the mic, optionally slide to (x + dx, y) halfway, release after `ms`. */
static void talk(int which, uint32_t ms, int32_t dx)
{
    int32_t x, y;
    CHECK(mic_xy(which, &x, &y));
    s_touch.x = x;
    s_touch.y = y;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 10 + ms;
    run(ms / 2);
    CHECK(hal_sim_mic_on() && pebble_app_debug_voice_state() == PA_V_REC);
    s_touch.x = x + dx;
    run(ms / 2 + 120);
    CHECK(!hal_sim_mic_on());
}

static void test_speak(void)
{
    boot("round466", true, true);
    CHECK(!pebble_app_on_speak());
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    hal_sim_set_mic_level(14);
    pebble_app_on_button();
    CHECK(g_pa.screen_locked);
    CHECK(pebble_app_on_speak());
    CHECK(hal_sim_mic_on() && !g_pa.screen_locked);
    run(350);
    hal_sim_set_mic_level(66);
    run(450);
    hal_sim_set_mic_level(16);
    run(400);
    CHECK(hal_sim_mic_on());
    hal_sim_set_mic_level(52);
    run(300);
    hal_sim_set_mic_level(14);
    run(800);
    CHECK(!hal_sim_mic_on() && sent("voice.end") && !sent("voice.confirm"));
    CHECK(pebble_app_debug_voice_state() == PA_V_THINK);
    rx("{\"t\":\"voice.reply\",\"id\":\"v_1\",\"text\":\"All quiet.\"}");
    hal_sim_tx_log_clear();
    CHECK(pebble_app_on_speak());
    run(600);
    CHECK(pebble_app_on_speak());
    CHECK(!hal_sim_mic_on() && sent("voice.end"));
    pa_voice_cancel();
    hal_sim_tx_log_clear();
    CHECK(pebble_app_on_speak());
    run(5800);
    CHECK(!hal_sim_mic_on() && sent("voice.cancel") && !sent("voice.end"));
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    hal_sim_tx_log_clear();
    CHECK(pebble_app_on_speak());
    run(500);
    press_at(233, 245, 100);
    CHECK(!hal_sim_mic_on() && sent("voice.cancel") && !sent("voice.end"));
    CHECK(pebble_app_on_speak());
    pebble_app_on_connection(PEBBLE_CONN_NO_WIFI, NULL);
    CHECK(!hal_sim_mic_on());
    shutdown();
}

static void test_voice(const char *board)
{
    int32_t x, y;
    /* No `voice` in hello: no mic anywhere. */
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    rx(TASK_RUN);
    CHECK(!mic_xy(0, &x, &y));
    CHECK(!pebble_app_on_ptt(true));
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    CHECK(mic_xy(0, &x, &y));
    pebble_app_on_connection(PEBBLE_CONN_SEARCHING, NULL);
    CHECK(!mic_xy(0, &x, &y)); /* not connected */
    shutdown();

    /* Detail: reply flow, hold to confirm. */
    boot(board, true, true);
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    rx(TASK_RUN);
    CHECK(pebble_app_debug_open_detail("t_v1"));
    run(200);
    hal_sim_tx_log_clear();
    talk(1, 1500, 0);
    CHECK(sent("{\"t\":\"voice.start\",\"id\":\"v_1\",\"mode\":\"auto\",\"task\":\"t_v1\"}"));
    CHECK(sent("{\"t\":\"voice.end\",\"id\":\"v_1\"}"));
    CHECK(hal_sim_mic_frames() >= 30);
    CHECK(pebble_app_debug_voice_state() == PA_V_THINK);
    CHECK(g_pa.detail.open); /* the press did not bubble to "tap to go back" */
    rx("{\"t\":\"voice.transcript\",\"id\":\"v_9\",\"text\":\"stale\",\"intent\":\"reply\",\"actions\":[{\"id\":\"send\"}]}");
    CHECK(pebble_app_debug_voice_state() == PA_V_THINK); /* another session's frame */
    rx("{\"t\":\"voice.transcript\",\"id\":\"v_1\",\"text\":\"Ship it\",\"intent\":\"reply\","
       "\"target\":{\"task\":\"t_v1\",\"title\":\"Tune the buffer\"},\"actions\":[{\"id\":\"send\",\"label\":\"Send\"}]}");
    CHECK(pebble_app_debug_voice_state() == PA_V_CARD);
    CHECK(strcmp(lv_label_get_text(g_pa.voice.target), "Reply to Tune the buffer") == 0);
    CHECK(hold_option(0, 600)); /* released early: nothing */
    CHECK(!sent("voice.confirm"));
    CHECK(hold_option(0, 1400));
    CHECK(sent("{\"t\":\"voice.confirm\",\"id\":\"v_1\",\"action\":\"send\"}"));
    CHECK(pebble_app_debug_voice_state() == PA_V_SENDING);
    rx("{\"t\":\"voice.result\",\"id\":\"v_1\",\"ok\":true,\"text\":\"Sent\"}");
    CHECK(pebble_app_debug_voice_state() == PA_V_DONE);
    run(3200);
    CHECK(pebble_app_debug_voice_state() == PA_V_IDLE);
    CHECK(!pebble_app_debug_is_dimmed());

    /* Slide away: cancelled, nothing else happens. */
    hal_sim_tx_log_clear();
    talk(1, 1500, g_pa.L.round ? -150 : -100);
    CHECK(sent("{\"t\":\"voice.cancel\",\"id\":\"v_2\"}"));
    CHECK(!sent("voice.end"));
    CHECK(pebble_app_debug_voice_state() == PA_V_IDLE);
    /* A tap is not a recording. */
    hal_sim_tx_log_clear();
    CHECK(mic_xy(1, &x, &y));
    press_at(x, y, 120);
    CHECK(sent("voice.cancel"));
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    run(7000);
    CHECK(pebble_app_debug_voice_state() == PA_V_IDLE);
    /* No transcript: an error after the timeout, and the session is cancelled. */
    hal_sim_tx_log_clear();
    talk(1, 1000, 0);
    run(16000);
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    CHECK(sent("{\"t\":\"voice.cancel\",\"id\":\"v_4\"}"));
    run(7000);
    talk(1, 1000, 0);
    CHECK(pebble_app_debug_voice_state() == PA_V_THINK);
    rx("{\"t\":\"voice.result\",\"id\":\"v_5\",\"ok\":false,\"error\":\"transcription timed out\"}");
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    run(7000);
    talk(1, 1000, 0);
    rx("{\"t\":\"voice.transcript\",\"id\":\"v_6\",\"text\":\"Ship it\",\"intent\":\"reply\",\"actions\":[]}");
    CHECK(pebble_app_debug_voice_state() == PA_V_REPLY_WAIT);
    rx("{\"t\":\"voice.result\",\"id\":\"v_6\",\"ok\":false,\"error\":\"voice grant required\"}");
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    /* Answer buttons on the task: no mic there. */
    rx("{\"t\":\"task\",\"task\":{\"id\":\"t_v1\",\"phase\":\"waiting_approval\",\"request\":{\"id\":\"r_1\","
       "\"kind\":\"approval\",\"summary\":\"Run x\",\"offer\":\"a1b2c3d4e5f60718293a4b5c6d7e8f90\",\"options\":[{\"id\":\"accept\",\"label\":\"OK\"}]}}}");
    CHECK(!mic_xy(1, &x, &y));
    shutdown();

    /* Home, status question: reply text, then TTS; quiet hours stay silent. */
    boot(board, true, true);
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    hal_sim_tx_log_clear();
    talk(0, 1200, 0);
    CHECK(sent("{\"t\":\"voice.start\",\"id\":\"v_1\",\"mode\":\"auto\"}"));
    rx("{\"t\":\"voice.transcript\",\"id\":\"v_1\",\"text\":\"Anything?\",\"intent\":\"status\",\"actions\":[]}");
    CHECK(pebble_app_debug_voice_state() == PA_V_REPLY_WAIT);
    rx("{\"t\":\"voice.reply\",\"id\":\"v_1\",\"text\":\"All quiet.\"}");
    CHECK(pebble_app_debug_voice_state() == PA_V_REPLY);
    rx("{\"t\":\"audio.start\",\"id\":\"a_1\",\"rate\":16000}");
    CHECK(hal_sim_audio_on() && hal_sim_audio_starts() == 1);
    rx("{\"t\":\"audio.end\",\"id\":\"a_1\"}");
    CHECK(!hal_sim_audio_on() && hal_sim_audio_drops() == 0);
    rx("{\"t\":\"audio.start\",\"id\":\"a_2\",\"rate\":16000}");
    CHECK(hal_sim_audio_on());
    s_touch.x = g_pa.L.w / 2; /* a tap on the reply closes it and stops the speech */
    s_touch.y = 20;
    s_touch.from = s_t + 10;
    s_touch.to = s_t + 80;
    run(300);
    CHECK(pebble_app_debug_voice_state() == PA_V_IDLE && !hal_sim_audio_on() && hal_sim_audio_drops() == 1);
    /* 23:00 local inside 22:00-07:00: text only */
    rx("{\"t\":\"settings\",\"values\":{\"quiet_start\":1320,\"quiet_end\":420}}");
    rx("{\"t\":\"ping\",\"now\":1764453600,\"utc_offset\":0}");
    run(1100);
    rx("{\"t\":\"audio.start\",\"id\":\"a_3\",\"rate\":16000}");
    CHECK(!hal_sim_audio_on() && hal_sim_audio_starts() == 2);
    shutdown();

    /* New task: pick a project, confirm carries it. Hardware PTT works too. */
    boot(board, true, true);
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    hal_sim_tx_log_clear();
    pebble_app_on_button();
    CHECK(g_pa.screen_locked);
    CHECK(pebble_app_on_ptt(true));
    run(1000);
    CHECK(hal_sim_mic_on());
    CHECK(pebble_app_on_ptt(false));
    CHECK(sent("{\"t\":\"voice.end\",\"id\":\"v_1\"}"));
    rx("{\"t\":\"voice.transcript\",\"id\":\"v_1\",\"text\":\"New task: x\",\"intent\":\"new\","
       "\"actions\":[{\"id\":\"create\",\"label\":\"Start\"}],\"projects\":[{\"id\":\"p_1\",\"name\":\"one\"},{\"id\":\"p_2\",\"name\":\"two\"}]}");
    CHECK(strcmp(lv_label_get_text(g_pa.voice.target), "New task in one") == 0);
    CHECK(pebble_app_debug_voice_project_center(1, &x, &y));
    press_at(x, y, 80);
    CHECK(strcmp(lv_label_get_text(g_pa.voice.target), "New task in two") == 0);
    CHECK(pebble_app_debug_voice_state() == PA_V_CARD);
    CHECK(hold_option(0, 1400));
    CHECK(sent("{\"t\":\"voice.confirm\",\"id\":\"v_1\",\"action\":\"create\",\"project\":\"p_2\"}"));
    rx("{\"t\":\"voice.result\",\"id\":\"v_1\",\"ok\":false,\"error\":\"No operate credential\"}");
    CHECK(pebble_app_debug_voice_state() == PA_V_ERR);
    /* Locking interrupts an active recording. BOOT remains available from that lock. */
    run(7000);
    CHECK(pebble_app_on_ptt(true));
    pebble_app_on_button();
    CHECK(!hal_sim_mic_on() && g_pa.screen_locked && sent("voice.cancel"));
    pebble_app_on_ptt(false);
    /* Disconnect while recording: the mic stops. */
    run(7000);
    CHECK(pebble_app_on_ptt(true));
    pebble_app_on_connection(PEBBLE_CONN_SEARCHING, NULL);
    CHECK(!hal_sim_mic_on() && pebble_app_debug_voice_state() == PA_V_ERR);
    shutdown();

    /* A board without a mic shows no mic button. */
    boot(board, true, true);
    hal_sim_set_voice_hooks(false);
    rx(HELLO_VOICE);
    rx("{\"t\":\"state\",\"tasks\":[]}");
    CHECK(!mic_xy(0, &x, &y));
    hal_sim_set_voice_hooks(true);
    shutdown();
}

static lv_color_t batt_color(void)
{
    const pa_batt_t *b = g_pa.L.round ? &g_pa.home.batt : &g_pa.hdr_batt;
    return lv_obj_get_style_text_color(b->pct, 0);
}

static void test_battery(const char *board)
{
    hal_sim_power_reset();
    hal_sim_set_power(85, false, false);
    boot(board, true, true);
    rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
    CHECK(pebble_app_debug_battery_text() && strcmp(pebble_app_debug_battery_text(), "85%") == 0);
    CHECK(!pebble_app_debug_battery_charging());

    CHECK(hal_sim_brightness() == 35);

    /* Polled every 30 s, not faster. */
    hal_sim_set_power(15, false, false);
    run(20000);
    CHECK(strcmp(pebble_app_debug_battery_text(), "85%") == 0);
    run(11000);
    CHECK(strcmp(pebble_app_debug_battery_text(), "15%") == 0);
    CHECK(lv_color_eq(batt_color(), lv_color_hex(PA_C_ATT))); /* amber below 20 % */

    CHECK(pebble_app_debug_power() == PA_PWR_DIM);
    run(31000);
    CHECK(pebble_app_debug_power() == PA_PWR_OFF);
    pebble_app_on_button();
    CHECK(hal_sim_brightness() == 35);

    hal_sim_set_power(7, false, false);
    pebble_app_debug_poll_power();
    CHECK(strcmp(pebble_app_debug_battery_text(), "7%") == 0);
    CHECK(lv_color_eq(batt_color(), lv_color_hex(PA_C_ERR))); /* red below 10 % */

    hal_sim_set_power(42, true, true);
    pebble_app_debug_poll_power();
    CHECK(hal_sim_brightness() == g_pa.model.settings.brightness);
    CHECK(pebble_app_debug_battery_charging());
    CHECK(strcmp(pebble_app_debug_battery_text(), "42%") == 0);

    hal_sim_set_power(100, false, true);
    pebble_app_debug_poll_power();
    CHECK(strcmp(pebble_app_debug_battery_text(), "Full") == 0);
    CHECK(!pebble_app_debug_battery_charging());

    hal_sim_set_power(-1, false, false); /* unknown */
    pebble_app_debug_poll_power();
    CHECK(pebble_app_debug_battery_text() == NULL);
    hal_sim_set_power(60, false, false);
    hal_sim_set_has_battery(false); /* board without a battery */
    pebble_app_debug_poll_power();
    CHECK(pebble_app_debug_battery_text() == NULL);
    hal_sim_set_has_battery(true);
    pebble_app_debug_poll_power();
    CHECK(strcmp(pebble_app_debug_battery_text(), "60%") == 0);

    /* Ambient: only a tiny cell, and only when low and not charging. */
    rx("{\"t\":\"settings\",\"values\":{\"ambient\":true,\"dim_s\":5,\"off_s\":0}}");
    run(6000);
    CHECK(pebble_app_debug_power() == PA_PWR_AMBIENT);
    CHECK(!pebble_app_debug_ambient_battery());
    hal_sim_set_power(12, false, false);
    pebble_app_debug_poll_power();
    CHECK(pebble_app_debug_ambient_battery());
    hal_sim_set_power(12, true, true);
    pebble_app_debug_poll_power();
    CHECK(!pebble_app_debug_ambient_battery());
    shutdown();

    /* The round status-area long-press still opens Wi-Fi setup with the battery in that row. */
    if (strcmp(board, "round466") == 0) {
        hal_sim_set_power(85, false, false);
        boot(board, true, true);
        rx("{\"t\":\"hello\",\"v\":1,\"now\":" NOW ",\"utc_offset\":60}");
        int32_t x = 0, y = 0;
        lv_area_t a;
        lv_obj_get_coords(g_pa.home.batt.root, &a);
        x = (a.x1 + a.x2) / 2;
        y = (a.y1 + a.y2) / 2;
        s_touch.x = x;
        s_touch.y = y;
        s_touch.from = s_t + 10;
        s_touch.to = s_t + 3310;
        run(3500);
        CHECK(pebble_app_debug_prov_sheet() == 1);
        shutdown();
    }
    hal_sim_power_reset();
}

int main(void)
{
    hal_sim_set_power(87, false, true);
    test_settings_persist();
    test_clock_and_quiet();
    test_ambient();
    test_recovery();
    test_respond("round466");
    test_respond("rect320x240");
    test_crash();
    test_subagents();
    test_battery("round466");
    test_battery("rect320x240");
    test_request_guidance();
    test_request_queue("round466");
    test_request_queue("rect320x240");
    test_provisioning("round466");
    test_provisioning("rect320x240");
    test_speak();
    test_voice("round466");
    test_voice("rect320x240");
    printf("%d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
