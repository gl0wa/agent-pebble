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

static unsigned kv_num(const char *key, unsigned def, unsigned lo, unsigned hi)
{
    char buf[16];
    if (!g_pa.hal->kv_get || !g_pa.hal->kv_get(key, buf, sizeof(buf))) {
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
    c->bright = (uint8_t)kv_num("bright", PEBBLE_CFG_BRIGHTNESS, 1, 100);
    c->dim = (uint8_t)kv_num("dim", PEBBLE_CFG_DIM_BRIGHTNESS, 0, 100);
    c->dim_after_s = (uint16_t)kv_num("dim_s", PEBBLE_CFG_DIM_AFTER_S, 0, 65535);
    c->off_after_s = (uint16_t)kv_num("off_s", PEBBLE_CFG_OFF_AFTER_S, 0, 65535);
    c->shift_period_s = (uint16_t)kv_num("shift_s", PEBBLE_CFG_SHIFT_PERIOD_S, 0, 65535);
    c->shift_px = (uint8_t)kv_num("shift_px", PEBBLE_CFG_SHIFT_PX, 0, 10);
    c->toast_ms = (uint16_t)kv_num("toast_ms", PEBBLE_CFG_TOAST_MS, 1000, 60000);
    c->recent_s = PEBBLE_CFG_RECENT_S;
    c->status_period_s = PEBBLE_CFG_STATUS_PERIOD_S;
    c->sound = kv_num("sound", 1, 0, 1) != 0;
    c->haptic = kv_num("haptic", 1, 0, 1) != 0;
}

void pebble_app_init(lv_display_t *disp, const pebble_hal_t *hal)
{
    memset(&g_pa, 0, sizeof(g_pa));
    g_pa.hal = hal;
    g_pa.disp = disp;
    pa_model_init(&g_pa.model);
    load_config(&g_pa.cfg);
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
        char buf[PA_TX_BUF];
        pa_send(buf, pa_proto_fmt_hello(buf, sizeof(buf), &g_pa.hal->info, id));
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
    if (g_pa.dimmed || g_pa.off) {
        pa_ui_wake();
        return;
    }
    lv_display_trigger_activity(g_pa.disp);
    if (g_pa.ov.shown) {
        pa_overlay_dismiss(true);
    } else if (g_pa.detail.open) {
        pa_detail_close();
    } else {
        pa_ui_show_page(g_pa.page == PA_PAGE_HOME ? PA_PAGE_TASKS : PA_PAGE_HOME, true);
    }
}

void pebble_app_on_wake(pebble_wake_t reason)
{
    (void)reason;
    if (g_pa.dimmed || g_pa.off) {
        pa_ui_wake();
    } else {
        lv_display_trigger_activity(g_pa.disp);
    }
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
    return g_pa.dimmed || g_pa.off;
}
