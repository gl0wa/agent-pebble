/* Root UI: tileview navigation, page dots, status pill, timers, dimming and burn-in shift.
 * SPDX-License-Identifier: MIT */
#include "pa_ui.h"

#include <string.h>

#include "pa_proto.h"

pa_app_t g_pa;

uint32_t pa_ms(void)
{
    return g_pa.hal && g_pa.hal->uptime_ms ? g_pa.hal->uptime_ms() : lv_tick_get();
}

int64_t pa_now(void)
{
    int64_t fb = g_pa.hal && g_pa.hal->epoch_s ? g_pa.hal->epoch_s() : 0;
    return pa_model_now(&g_pa.model, pa_ms(), fb);
}

lv_obj_t *pa_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    return o;
}

lv_obj_t *pa_circle(lv_obj_t *parent, int32_t d, lv_color_t c)
{
    lv_obj_t *o = pa_box(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

lv_obj_t *pa_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_add_flag(l, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_label_set_text_static(l, "");
    return l;
}

void pa_label_oneline(lv_obj_t *lbl, int32_t w)
{
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(lbl, w, lv_font_get_line_height(lv_obj_get_style_text_font(lbl, 0)));
}

void pa_fade_list(lv_obj_t *list)
{
    const pa_layout_t *L = &g_pa.L;
    if (!L->round) {
        return;
    }
    int32_t R = L->h / 2, d0 = R - 64, d1 = R - 8;
    uint32_t n = lv_obj_get_child_count(list);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        int32_t d = LV_MAX(LV_ABS(a.y1 - L->cy), LV_ABS(a.y2 - L->cy));
        int32_t opa = d <= d0 ? 255 : d >= d1 ? 0 : 255 * (d1 - d) / (d1 - d0);
        lv_obj_set_style_opa(c, (lv_opa_t)opa, 0);
    }
}

void pa_label_set(lv_obj_t *lbl, const char *utf8)
{
    char buf[200];
    pa_text_for_font(buf, sizeof(buf), utf8, lv_obj_get_style_text_font(lbl, 0));
    const char *cur = lv_label_get_text(lbl);
    if (cur && strcmp(cur, buf) == 0) {
        return; /* avoid needless invalidation */
    }
    lv_label_set_text(lbl, buf);
}

void pa_send(const char *json, size_t len)
{
    if (len && g_pa.hal && g_pa.hal->send && g_pa.model.conn == PA_CONN_CONNECTED) {
        g_pa.hal->send(json, len);
    }
}

/* ---- navigation ------------------------------------------------------------------------ */

static void place_dots(void)
{
    const pa_layout_t *L = &g_pa.L;
    for (int i = 0; i < PA_PAGE_COUNT; i++) {
        bool on = i == g_pa.page;
        lv_obj_t *d = g_pa.dots[i];
        int32_t w = on ? 18 : 8;
        lv_obj_set_size(d, w, 8);
        lv_obj_set_style_bg_color(d, lv_color_hex(on ? PA_C_TEXT : PA_C_TEXT3), 0);
        int32_t x, y;
        if (L->round) {
            /* Follow the bottom edge of the circle: 9 degrees apart around 6 o'clock. */
            int32_t ang = 90 + (1 - i) * 9;
            x = L->cx + (lv_trigo_cos((int16_t)ang) * L->dots_r >> LV_TRIGO_SHIFT);
            y = L->cy + (lv_trigo_sin((int16_t)ang) * L->dots_r >> LV_TRIGO_SHIFT);
        } else {
            x = L->cx + (i - 1) * 16;
            y = L->h - L->dots_r;
        }
        lv_obj_set_pos(d, x - w / 2, y - 4);
    }
}

static void tv_changed(lv_event_t *e)
{
    (void)e;
    lv_obj_t *t = lv_tileview_get_tile_active(g_pa.tv);
    for (uint8_t i = 0; i < PA_PAGE_COUNT; i++) {
        if (lv_obj_get_index(t) == (int32_t)i) {
            g_pa.page = i;
        }
    }
    place_dots();
    pa_ui_sync();
}

void pa_ui_show_page(uint8_t page, bool anim)
{
    if (page >= PA_PAGE_COUNT) {
        return;
    }
    lv_tileview_set_tile_by_index(g_pa.tv, page, 0, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    g_pa.page = page;
    place_dots();
}

/* ---- status pill (connection) ----------------------------------------------------------- */

static void status_refresh(void)
{
    const pa_model_t *m = &g_pa.model;
    static const char *const names[] = {"No Wi-Fi", "Searching", "Connecting", "", "Re-pair", "Updating"};
    bool show = m->conn != PA_CONN_CONNECTED && g_pa.page != PA_PAGE_HOME;
    if (!show) {
        lv_obj_add_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
    uint32_t c = m->conn == PA_CONN_AUTH_FAILED ? PA_C_ERR : PA_C_ATT;
    lv_obj_set_style_bg_color(g_pa.status_dot, lv_color_hex(c), 0);
    pa_label_set(g_pa.status_lbl, names[(unsigned)m->conn < 6 ? m->conn : 0]);
}

static void status_create(lv_obj_t *parent)
{
    const pa_layout_t *L = &g_pa.L;
    g_pa.status = pa_box(parent);
    lv_obj_set_size(g_pa.status, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(g_pa.status, lv_color_hex(PA_C_SURFACE2), 0);
    lv_obj_set_style_bg_opa(g_pa.status, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g_pa.status, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(g_pa.status, 10, 0);
    lv_obj_set_style_pad_ver(g_pa.status, 4, 0);
    lv_obj_set_style_pad_column(g_pa.status, 6, 0);
    lv_obj_set_flex_flow(g_pa.status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g_pa.status, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(g_pa.status, LV_ALIGN_TOP_MID, 0, L->round ? L->h * 18 / 466 : 4);
    g_pa.status_dot = pa_circle(g_pa.status, 8, lv_color_hex(PA_C_ATT));
    g_pa.status_lbl = pa_label(g_pa.status, L->f_tiny, PA_C_TEXT2);
    lv_obj_add_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
}

/* ---- dimming, burn-in shift, periodic work ---------------------------------------------- */

static void set_anim_running(bool on)
{
    if (on) {
        lv_timer_resume(g_pa.anim_timer);
    } else {
        lv_timer_pause(g_pa.anim_timer);
    }
}

static void apply_brightness(void)
{
    if (g_pa.hal && g_pa.hal->set_brightness) {
        g_pa.hal->set_brightness(g_pa.off ? 0 : g_pa.dimmed ? g_pa.cfg.dim : g_pa.cfg.bright);
    }
}

void pa_ui_wake(void)
{
    lv_display_trigger_activity(g_pa.disp);
    if (g_pa.dimmed || g_pa.off) {
        g_pa.dimmed = g_pa.off = false;
        apply_brightness();
        set_anim_running(true);
    }
}

static void power_policy(void)
{
    const pa_config_t *c = &g_pa.cfg;
    uint32_t idle_s = lv_display_get_inactive_time(g_pa.disp) / 1000;
    bool needs_user = g_pa.home.attention > 0 || (g_pa.ov.shown && g_pa.ov.sticky);
    bool off = c->off_after_s && idle_s >= c->off_after_s && !needs_user;
    bool dim = !off && c->dim_after_s && idle_s >= c->dim_after_s;
    if (off != g_pa.off || dim != g_pa.dimmed) {
        g_pa.off = off;
        g_pa.dimmed = dim;
        apply_brightness();
        /* Ambient animations stop while dimmed or off: no redraws, no bus traffic. */
        set_anim_running(!off && !dim);
    }
}

static void burn_in_shift(uint32_t now)
{
    const pa_config_t *c = &g_pa.cfg;
    if (!c->shift_period_s || !c->shift_px || now - g_pa.last_shift_ms < c->shift_period_s * 1000u) {
        return;
    }
    g_pa.last_shift_ms = now;
    /* A slow orbit through 8 offsets so no static pixel stays lit in the same place. */
    static const int8_t dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int8_t dy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    g_pa.shift_idx = (uint8_t)((g_pa.shift_idx + 1) % 8);
    lv_obj_set_style_translate_x(g_pa.root, dx[g_pa.shift_idx] * c->shift_px, 0);
    lv_obj_set_style_translate_y(g_pa.root, dy[g_pa.shift_idx] * c->shift_px, 0);
}

static void send_status(uint32_t now)
{
    const pa_config_t *c = &g_pa.cfg;
    if (!c->status_period_s || g_pa.model.conn != PA_CONN_CONNECTED ||
        now - g_pa.last_status_ms < c->status_period_s * 1000u) {
        return;
    }
    g_pa.last_status_ms = now;
    pebble_power_t pw = {.percent = -1};
    if (g_pa.hal->get_power) {
        g_pa.hal->get_power(&pw);
    }
    int rssi = g_pa.hal->wifi_rssi ? g_pa.hal->wifi_rssi() : 0;
    char buf[PA_TX_BUF];
    pa_send(buf, pa_proto_fmt_status(buf, sizeof(buf), pw.percent, pw.charging, rssi, now / 1000));
}

static void sec_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t now = pa_ms();
    power_policy();
    burn_in_shift(now);
    send_status(now);
    if (!g_pa.off) {
        pa_home_tick();
        if (g_pa.page == PA_PAGE_TASKS) {
            pa_tasks_tick();
        }
        if (g_pa.page == PA_PAGE_QUOTAS) {
            pa_quotas_refresh();
        }
        if (g_pa.detail.open) {
            pa_detail_refresh();
        }
    }
}

static void anim_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t ms = pa_ms();
    /* Home is fully hidden under the detail view and notification cards: don't animate it there. */
    if (g_pa.page == PA_PAGE_HOME && !g_pa.detail.open && !g_pa.ov.shown) {
        pa_home_anim(ms);
    }
    if (g_pa.detail.open) {
        pa_detail_anim(ms);
    }
    pa_overlay_anim(ms);
}

/* ---- model → screens -------------------------------------------------------------------- */

void pa_ui_sync(void)
{
    pa_transitions_t tr;
    uint32_t ch = pa_model_take_changes(&g_pa.model, &tr);
    if (tr.attention || tr.failed || (ch & (PA_CH_NOTIFY | PA_CH_OTA))) {
        pa_ui_wake();
    }
    pa_home_refresh(ch, &tr);
    if (ch & (PA_CH_TASKS | PA_CH_CLOCK | PA_CH_CONN)) {
        pa_tasks_refresh();
        if (g_pa.detail.open) {
            pa_detail_refresh();
        }
    }
    if (ch & (PA_CH_QUOTAS | PA_CH_CLOCK)) {
        pa_quotas_refresh();
    }
    if (ch & PA_CH_NOTIFY) {
        pa_overlay_refresh();
    }
    if (ch & (PA_CH_CONN | PA_CH_OTA)) {
        pa_overlay_conn();
    }
    status_refresh();
}

static void scr_gesture(lv_event_t *e)
{
    (void)e;
    lv_display_trigger_activity(g_pa.disp);
}

void pa_ui_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    g_pa.scr = lv_display_get_screen_active(g_pa.disp);
    lv_obj_t *scr = g_pa.scr;
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(PA_C_TEXT), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr, scr_gesture, LV_EVENT_PRESSED, NULL);

    g_pa.root = pa_box(scr);
    lv_obj_set_size(g_pa.root, L->w, L->h);

    g_pa.tv = lv_tileview_create(g_pa.root);
    lv_obj_set_size(g_pa.tv, L->w, L->h);
    lv_obj_set_style_bg_opa(g_pa.tv, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(g_pa.tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_t *tiles[PA_PAGE_COUNT];
    for (uint8_t i = 0; i < PA_PAGE_COUNT; i++) {
        lv_dir_t dir = (i == 0 ? LV_DIR_RIGHT : i == PA_PAGE_COUNT - 1 ? LV_DIR_LEFT : LV_DIR_HOR);
        tiles[i] = lv_tileview_add_tile(g_pa.tv, i, 0, dir);
        lv_obj_set_scrollbar_mode(tiles[i], LV_SCROLLBAR_MODE_OFF);
    }
    lv_obj_add_event_cb(g_pa.tv, tv_changed, LV_EVENT_VALUE_CHANGED, NULL);

    pa_home_create(tiles[PA_PAGE_HOME]);
    pa_tasks_create(tiles[PA_PAGE_TASKS]);
    pa_quotas_create(tiles[PA_PAGE_QUOTAS]);

    for (int i = 0; i < PA_PAGE_COUNT; i++) {
        g_pa.dots[i] = pa_box(g_pa.root);
        lv_obj_set_style_radius(g_pa.dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(g_pa.dots[i], LV_OPA_COVER, 0);
    }
    status_create(g_pa.root);
    pa_detail_create(g_pa.root);
    pa_overlay_create();
    place_dots();

    g_pa.anim_timer = lv_timer_create(anim_timer_cb, PEBBLE_CFG_ANIM_PERIOD_MS, NULL);
    g_pa.sec_timer = lv_timer_create(sec_timer_cb, 1000, NULL);
    apply_brightness();
    pa_ui_sync();
}
