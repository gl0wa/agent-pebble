/*
 * Ambient (always-on) face, used instead of "dim" when the `ambient` setting is on.
 *
 * Burn-in safe: true black with a thin, low-brightness clock and three tiny status glyphs
 * (running count, attention dot, worst quota %). No large static bright areas. The whole face
 * roams 1 px per minute around a small orbit, so nothing stays lit on the same pixels.
 *
 * Redraw budget: the clock and glyphs change at most once per second (in practice once a minute);
 * the only faster animation is the attention dot breathing (opacity, ~10 px wide, 10 Hz timer,
 * updated only when the quantised level changes). Everything else is hidden under an opaque black
 * full-screen object, so LVGL never redraws the full UI beneath it.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"

#define A (g_pa.amb)

#define C_CLOCK 0x8A9099
#define C_DIM   0x5B616B

static void on_press(lv_event_t *e)
{
    (void)e;
    lv_indev_wait_release(lv_indev_active()); /* the touch that wakes must not also click */
    pa_ui_wake();
}

static lv_obj_t *glyph(lv_obj_t *row, lv_obj_t **dot, lv_obj_t **lbl, int32_t d, uint32_t col)
{
    const pa_layout_t *L = &g_pa.L;
    lv_obj_t *g = pa_box(row);
    lv_obj_set_size(g, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(g, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(g, 5, 0);
    *dot = pa_circle(g, d, lv_color_hex(col));
    *lbl = pa_label(g, L->round ? L->f_small : L->f_tiny, C_DIM);
    return g;
}

void pa_ambient_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    A.root = pa_box(lv_layer_top());
    lv_obj_set_size(A.root, L->w, L->h);
    pa_bg_color(A.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(A.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(A.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(A.root, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(A.root, on_press, LV_EVENT_PRESSED, NULL);

    A.face = pa_box(A.root);
    lv_obj_set_size(A.face, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(A.face, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(A.face, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(A.face, L->round ? 10 : 6, 0);

    pa_moon_create(&g_pa.amb_moon, A.face, L->round ? 16 : 12, C_DIM);
    A.moon = g_pa.amb_moon.root;
    A.clock = pa_label(A.face, L->f_huge, C_CLOCK);
    lv_obj_set_style_text_letter_space(A.clock, L->round ? 2 : 1, 0);

    A.row = pa_box(A.face);
    lv_obj_set_size(A.row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(A.row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(A.row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(A.row, L->round ? 18 : 14, 0);
    int32_t d = L->round ? 8 : 6;
    glyph(A.row, &A.att_dot, &A.att_lbl, d + 2, PA_C_ATT);
    glyph(A.row, &A.run_dot, &A.run_lbl, d, 0x2A6FAA);
    glyph(A.row, &A.q_dot, &A.q_lbl, d, C_DIM);
    pa_batt_create(&A.batt, A.row, PA_BATT_TINY); /* low battery only */
    lv_obj_set_style_bg_opa(A.q_dot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(A.q_dot, 2, 0);
    lv_obj_set_style_border_color(A.q_dot, lv_color_hex(C_DIM), 0);
    lv_obj_add_flag(A.root, LV_OBJ_FLAG_HIDDEN);
}

static int worst_quota(void)
{
    const pa_model_t *m = &g_pa.model;
    int worst = -1;
    for (int i = 0; i < m->n_quotas; i++) {
        if (m->quotas[i].status == PA_QSTAT_UNAVAILABLE) {
            continue;
        }
        for (int k = 0; k < m->quotas[i].n_windows; k++) {
            worst = LV_MAX(worst, m->quotas[i].w[k].used);
        }
    }
    return worst;
}

static void place_face(void)
{
    /* A slow orbit: 12 positions on a circle of radius shift_px, one step per minute. */
    static const int8_t ox[12] = {0, 5, 9, 10, 9, 5, 0, -5, -9, -10, -9, -5};
    static const int8_t oy[12] = {-10, -9, -5, 0, 5, 9, 10, 9, 5, 0, -5, -9};
    int32_t r = PEBBLE_CFG_AMBIENT_SHIFT_PX;
    int i = A.shift_i % 12;
    lv_obj_align(A.face, LV_ALIGN_CENTER, ox[i] * r / 10, oy[i] * r / 10);
}

void pa_ambient_tick(void)
{
    if (lv_obj_has_flag(A.root, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    const pa_model_t *m = &g_pa.model;
    char clk[8];
    if (!pa_clock_text(clk, sizeof(clk))) {
        snprintf(clk, sizeof(clk), "--:--");
    }
    if (strcmp(clk, lv_label_get_text(A.clock)) != 0) {
        pa_label_set(A.clock, clk);
        A.shift_i++; /* the minute changed: move the face one step */
        place_face();
    }
    pa_show(A.moon, g_pa.quiet);

    pa_summary_t s;
    pa_model_summarize(m, pa_now(), g_pa.cfg.recent_s, &s);
    bool online = pa_model_live(m);
    char b[16];
    snprintf(b, sizeof(b), "%u", s.attention);
    pa_label_set(A.att_lbl, b);
    pa_show(lv_obj_get_parent(A.att_dot), online && s.attention > 0);
    snprintf(b, sizeof(b), "%u", s.running_all);
    pa_label_set(A.run_lbl, b);
    pa_show(lv_obj_get_parent(A.run_dot), online && s.running_all > 0);
    int q = online ? worst_quota() : -1;
    if (!online) {
        snprintf(b, sizeof(b), "%s", m->conn == PA_CONN_CONNECTED ? "syncing" : "offline");
    } else if (q >= 0) {
        snprintf(b, sizeof(b), "%d%%", q);
    } else {
        b[0] = 0;
    }
    pa_label_set(A.q_lbl, b);
    pa_show(A.q_dot, online);
    uint32_t qc = q >= 90 ? PA_C_ERR : q >= 75 ? PA_C_ATT : C_DIM;
    lv_color_t qcol = q >= 75 ? lv_color_mix(lv_color_hex(qc), lv_color_black(), 170) : lv_color_hex(C_DIM);
    lv_obj_set_style_border_color(A.q_dot, qcol, 0);
    pa_text_color(A.q_lbl, qcol, 0);
    pa_show(lv_obj_get_parent(A.q_dot), b[0] != 0);
}

void pa_ambient_anim(uint32_t ms)
{
    if (lv_obj_has_flag(lv_obj_get_parent(A.att_dot), LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    /* Slow breathing (4 s), quantised to 12 levels: at most a few redraws of a 10 px dot per second. */
    int32_t a = (int32_t)((ms % 4000u) * 360u / 4000u);
    int32_t p = (LV_TRIGO_SIN_MAX - lv_trigo_cos((int16_t)a)) * 6 / LV_TRIGO_SIN_MAX; /* 0..12 */
    if (p != A.breathe_last) {
        A.breathe_last = p;
        lv_obj_set_style_bg_opa(A.att_dot, (lv_opa_t)(70 + p * 15), 0);
    }
}

void pa_ambient_enter(void)
{
    pa_label_set(A.clock, ""); /* forces the next tick to place the face */
    A.breathe_last = -1;
    lv_obj_remove_flag(A.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(A.root);
    pa_ambient_tick();
    place_face();
}

void pa_ambient_leave(void)
{
    lv_obj_add_flag(A.root, LV_OBJ_FLAG_HIDDEN);
}

/* Ambient shows the battery only when it is low and not charging, as a tiny dim-red cell. */
void pa_ambient_battery(const pebble_power_t *p, bool known)
{
    bool low = known && p->percent >= 0 && p->percent < PEBBLE_CFG_AMBIENT_LOW_BATT && !p->charging &&
               !p->usb_powered;
    pa_show(A.batt.root, low);
    if (low) {
        lv_color_t c = lv_color_mix(lv_color_hex(PA_C_ERR), lv_color_black(), 170);
        pa_bg_color(A.batt.fill, c, 0);
        pa_bg_color(A.batt.nub, c, 0);
        if (!lv_color_eq(lv_obj_get_style_border_color(A.batt.body, 0), c)) {
            lv_obj_set_style_border_color(A.batt.body, c, 0);
        }
        int32_t w = LV_MAX(2, A.batt.inner_w * p->percent / 100);
        if (lv_obj_get_style_width(A.batt.fill, 0) != w) {
            lv_obj_set_width(A.batt.fill, w);
        }
    }
}
