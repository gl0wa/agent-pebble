/* Public entry points (pebble_app.h): glue between transports, the model and the UI.
 * SPDX-License-Identifier: MIT */
#include "pebble_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pa_proto.h"
#include "pa_ui.h"
#include "pebble_app_debug.h"
#include "pa_debug.h"

static bool kv_str(const char *key, char *buf, size_t n)
{
    return g_pa.hal->kv_get && g_pa.hal->kv_get(key, buf, n) && buf[0];
}

static unsigned kv_num(const char *key, unsigned def, unsigned lo, unsigned hi)
{
    char buf[16];
    if (!kv_str(key, buf, sizeof(buf))) {
        return def;
    }
    char *end = NULL;
    unsigned long v = strtoul(buf, &end, 10);
    if (end == buf || v < lo || v > hi) {
        return def;
    }
    return (unsigned)v;
}

static void load_config(pa_config_t *c)
{
    c->dim = (uint8_t)kv_num("dim", PEBBLE_CFG_DIM_BRIGHTNESS, 0, 100);
    c->quiet_bright = (uint8_t)kv_num("quiet_bright", PEBBLE_CFG_QUIET_BRIGHTNESS, 1, 100);
    c->shift_period_s = (uint16_t)kv_num("shift_s", PEBBLE_CFG_SHIFT_PERIOD_S, 0, 65535);
    c->shift_px = (uint8_t)kv_num("shift_px", PEBBLE_CFG_SHIFT_PX, 0, 10);
    c->toast_ms = (uint16_t)kv_num("toast_ms", PEBBLE_CFG_TOAST_MS, 1000, 60000);
    c->recent_s = PEBBLE_CFG_RECENT_S;
    c->status_period_s = PEBBLE_CFG_STATUS_PERIOD_S;
    c->haptic = kv_num("haptic", 1, 0, 1) != 0;
}

/* Bridge-controlled settings: persisted values override the compile-time defaults. */
static void load_settings(pa_model_t *m)
{
    char buf[16];
    if (kv_str("bright", buf, sizeof(buf))) { /* legacy key (M1), superseded by "brightness" */
        pa_settings_set_str(&m->settings, 4, buf);
    }
    for (int b = 0; b < PA_SET_COUNT; b++) {
        if (kv_str(pa_settings_key(b), buf, sizeof(buf))) {
            pa_settings_set_str(&m->settings, b, buf);
        }
    }
    if (kv_str("utc_offset", buf, sizeof(buf))) {
        char *end = NULL;
        long v = strtol(buf, &end, 10);
        if (end != buf && !*end) {
            pa_model_set_utc_offset(m, (int)v);
            g_pa.saved_offset = (int16_t)v;
            g_pa.offset_saved = true;
        }
    }
    m->settings_dirty = 0;
}

/* Persist settings received from the bridge and keys that changed (called from pa_ui_sync). */
void pa_app_persist(void)
{
    pa_model_t *m = &g_pa.model;
    const pebble_hal_t *hal = g_pa.hal;
    if (m->settings_dirty && hal->kv_set) {
        for (int b = 0; b < PA_SET_COUNT; b++) {
            if (m->settings_dirty & (1u << b)) {
                char cur[16], v[16];
                pa_settings_get_str(&m->settings, b, v, sizeof(v));
                if (!kv_str(pa_settings_key(b), cur, sizeof(cur)) || strcmp(cur, v) != 0) {
                    hal->kv_set(pa_settings_key(b), v); /* only on change: flash wear */
                }
            }
        }
    }
    m->settings_dirty = 0;
    if (m->have_offset && hal->kv_set && (!g_pa.offset_saved || g_pa.saved_offset != m->utc_offset_min)) {
        char v[16];
        snprintf(v, sizeof(v), "%d", (int)m->utc_offset_min);
        hal->kv_set("utc_offset", v);
        g_pa.saved_offset = m->utc_offset_min;
        g_pa.offset_saved = true;
    }
}

void pebble_app_init(lv_display_t *disp, const pebble_hal_t *hal)
{
    memset(&g_pa, 0, sizeof(g_pa));
    g_pa.hal = hal;
    g_pa.disp = disp;
    pa_model_init(&g_pa.model);
    load_config(&g_pa.cfg);
    load_settings(&g_pa.model);
    bool round = hal->info.shape == PEBBLE_SHAPE_ROUND;
    pa_layout_init(&g_pa.L, lv_display_get_horizontal_resolution(disp), lv_display_get_vertical_resolution(disp),
                   round);
    g_pa.last_shift_ms = g_pa.last_status_ms = pa_ms();
    pa_ui_create();
    pa_debug_init();
}

void pebble_app_on_message(const char *json, size_t len)
{
    if (pa_debug_frame(json, len)) {
        return;
    }
    pa_frame_t kind;
    pa_rx_result_t r = pa_proto_handle(&g_pa.model, json, len, pa_ms(), &kind);
    if (r == PA_RX_OK && kind == PA_FRAME_PING) {
        char buf[PA_TX_BUF];
        pa_send(buf, pa_proto_fmt_pong(buf, sizeof(buf)));
    }
    if (r == PA_RX_TOO_LARGE || r == PA_RX_BAD_JSON || r == PA_RX_BAD_FRAME) {
        LV_LOG_WARN("pebble: dropped frame (%d, %u bytes)", (int)r, (unsigned)len);
    }
    pa_ui_sync();
}

void pebble_app_on_connection(pebble_conn_state_t state, const char *detail)
{
    pa_model_t *m = &g_pa.model;
    bool was_connected = m->conn == PA_CONN_CONNECTED;
    pa_model_set_conn(m, (pa_conn_t)state, detail);
    if (state == PEBBLE_CONN_CONNECTED && !was_connected) {
        char id[32] = "";
        if (!g_pa.hal->kv_get || !g_pa.hal->kv_get("device_id", id, sizeof(id)) || !id[0]) {
            strcpy(id, "pebble");
        }
        /* Transport v2: the enrolled identity (read-only platform keys; absent on v1/sim). */
        char uid[40] = "", gen[12] = "";
        if (g_pa.hal->kv_get) {
            g_pa.hal->kv_get("dev_uid", uid, sizeof(uid));
            g_pa.hal->kv_get("enroll_gen", gen, sizeof(gen));
        }
        char buf[PA_TX_BUF];
        pa_send(buf, pa_proto_fmt_hello(buf, sizeof(buf), &g_pa.hal->info, id, uid, (uint32_t)strtoul(gen, NULL, 10)));
        /* v1.1: report how the previous boot ended, once, right after hello. */
        const char *crash = g_pa.hal->crash_report ? g_pa.hal->crash_report() : NULL;
        if (crash && crash[0]) {
            pa_send(crash, strlen(crash));
        }
        if (g_pa.detail.open) {
            /* Re-assert focus after a reconnect so the bridge resumes rich updates. */
            pa_send(buf, pa_proto_fmt_focus(buf, sizeof(buf), g_pa.detail.task_id));
        }
        g_pa.last_status_ms = pa_ms() - g_pa.cfg.status_period_s * 1000u + 5000u; /* first status soon */
    }
    pa_ui_sync();
}

void pebble_app_on_ota_progress(uint8_t percent)
{
    g_pa.model.ota_pct = percent > 100 ? 100 : percent;
    g_pa.model.changed |= PA_CH_OTA;
    pa_ui_sync();
}

void pebble_app_on_button(void)
{
    if (g_pa.pwr != PA_PWR_ACTIVE) {
        pa_ui_wake();
        return;
    }
    lv_display_trigger_activity(g_pa.disp);
    if (g_pa.ov.shown) {
        pa_overlay_dismiss(true);
    } else if (g_pa.detail.open) {
        pa_detail_back();
    } else {
        pa_ui_show_page(g_pa.page == PA_PAGE_HOME ? PA_PAGE_TASKS : PA_PAGE_HOME, true);
    }
}

void pebble_app_on_wake(pebble_wake_t reason)
{
    if (reason == PEBBLE_WAKE_PICKUP && !g_pa.model.settings.pickup_wake) {
        return; /* the user turned pick-up wake off in the bridge settings */
    }
    pa_ui_wake(); /* from dim, ambient or off back to the full UI; else just counts as activity */
}

bool pebble_app_on_ptt(bool pressed)
{
    if (pressed) {
        /* A hardware key works from a dim or dark screen too: wake, then start listening. */
        if (g_pa.pwr != PA_PWR_ACTIVE) {
            pa_ui_wake();
        }
        lv_display_trigger_activity(g_pa.disp);
    }
    return pa_voice_ptt(pressed);
}

/* ---- debug hooks used by the simulator and tests ---------------------------------------- */

void pebble_app_debug_show_page(int page)
{
    pa_ui_show_page((uint8_t)page, false);
    pa_ui_sync();
}

bool pebble_app_debug_open_detail(const char *task_id)
{
    const pa_model_t *m = &g_pa.model;
    if (!task_id || !task_id[0]) {
        if (!g_pa.tasks.n) {
            return false;
        }
        task_id = m->tasks[g_pa.tasks.order[0]].id;
    }
    if (pa_model_task_index(m, task_id) < 0) {
        return false;
    }
    pa_detail_open(task_id);
    return true;
}

void pebble_app_debug_dismiss(void)
{
    while (g_pa.ov.shown) {
        pa_overlay_dismiss(true);
    }
}

const pa_model_t *pebble_app_debug_model(void)
{
    return &g_pa.model;
}

bool pebble_app_debug_is_dimmed(void)
{
    return g_pa.pwr != PA_PWR_ACTIVE;
}

int pebble_app_debug_power(void)
{
    return (int)g_pa.pwr;
}

bool pebble_app_debug_option_center(int i, int32_t *x, int32_t *y)
{
    pa_resp_ui_t *r = pa_voice_covers()      ? &g_pa.voice.resp
                      : g_pa.prov.sheet_state ? &g_pa.prov.sheet_resp
                      : g_pa.ov.shown        ? &g_pa.ov.resp
                      : g_pa.detail.open     ? &g_pa.detail.resp
                                             : NULL;
    if (!r || i < 0 || i >= r->n || lv_obj_has_flag(r->root, LV_OBJ_FLAG_HIDDEN) ||
        lv_obj_has_flag(r->btn[i], LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    lv_obj_update_layout(r->disc[i]);
    lv_area_t a;
    lv_obj_get_coords(r->disc[i], &a);
    *x = (a.x1 + a.x2) / 2;
    *y = (a.y1 + a.y2) / 2;
    return true;
}

bool pebble_app_debug_child_center(int i, int32_t *x, int32_t *y)
{
    pa_detail_t *d = &g_pa.detail;
    if (!d->open || i < 0 || i >= PA_MAX_KIDS || lv_obj_has_flag(d->kid[i], LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    lv_obj_scroll_to_view_recursive(d->kid[i], LV_ANIM_OFF);
    lv_obj_update_layout(d->kid[i]);
    lv_area_t a;
    lv_obj_get_coords(d->kid[i], &a);
    *x = (a.x1 + a.x2) / 2;
    *y = (a.y1 + a.y2) / 2;
    return true;
}

void pebble_app_debug_poll_power(void)
{
    pa_power_poll(true);
}

const char *pebble_app_debug_battery_text(void)
{
    const pa_batt_t *b = g_pa.L.round ? &g_pa.home.batt : &g_pa.hdr_batt;
    if (lv_obj_has_flag(b->root, LV_OBJ_FLAG_HIDDEN)) {
        return NULL;
    }
    return lv_label_get_text(b->pct);
}

bool pebble_app_debug_battery_charging(void)
{
    const pa_batt_t *b = g_pa.L.round ? &g_pa.home.batt : &g_pa.hdr_batt;
    return !lv_obj_has_flag(b->root, LV_OBJ_FLAG_HIDDEN) && !lv_obj_has_flag(b->bolt, LV_OBJ_FLAG_HIDDEN);
}

bool pebble_app_debug_ambient_battery(void)
{
    return !lv_obj_has_flag(g_pa.amb.batt.root, LV_OBJ_FLAG_HIDDEN);
}

int pebble_app_debug_prov_sheet(void)
{
    return g_pa.prov.sheet_state;
}

bool pebble_app_debug_prov_shown(void)
{
    return g_pa.prov.shown;
}

const char *pebble_app_debug_prov_payload(void)
{
    return g_pa.prov.payload;
}

const char *pebble_app_debug_detail_task(void)
{
    return g_pa.detail.open ? g_pa.detail.task_id : NULL;
}

int pebble_app_debug_voice_state(void)
{
    return g_pa.voice.state;
}

bool pebble_app_debug_mic_center(int which, int32_t *x, int32_t *y)
{
    if (which < 0 || which > 1 || !g_pa.voice.mic[which] || lv_obj_has_flag(g_pa.voice.mic[which], LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    lv_obj_update_layout(g_pa.voice.mic[which]);
    lv_area_t a;
    lv_obj_get_coords(g_pa.voice.mic[which], &a);
    *x = (a.x1 + a.x2) / 2;
    *y = (a.y1 + a.y2) / 2;
    return true;
}

bool pebble_app_debug_voice_project_center(int i, int32_t *x, int32_t *y)
{
    if (i < 0 || i >= PA_VOICE_PROJECTS || !g_pa.voice.proj[i] || lv_obj_has_flag(g_pa.voice.proj[i], LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    lv_obj_update_layout(g_pa.voice.proj[i]);
    lv_area_t a;
    lv_obj_get_coords(g_pa.voice.proj[i], &a);
    *x = (a.x1 + a.x2) / 2;
    *y = (a.y1 + a.y2) / 2;
    return true;
}
