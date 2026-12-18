/*
 * Home "pulse": the pebble character, satellites (one per running agent), quota bezel rings
 * and the glanceable headline.
 *
 * Animation budget (measured with `pebble_shot --bench`): only small objects inside the orb box
 * move (halo opacity, satellites, eyes), so a frame redraws ~13 % of the screen. Everything
 * expensive is pre-rendered once into canvases: the quota bezel (opaque RGB565, re-rendered only
 * when quotas change; being opaque it also lets LVGL skip drawing anything beneath it) and the
 * radial-gradient orb (one ARGB8888 buffer per mood, rendered lazily and kept). Halo rings keep a
 * fixed radius so the software renderer's circle-mask cache stays warm. Nothing allocates per frame.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"
#include "pa_util.h"

#define H (g_pa.home)

static int32_t box_size(void)
{
    return 2 * (g_pa.L.sat_rx + 24);
}

static void center_in_box(lv_obj_t *o, int32_t d, int32_t dx, int32_t dy)
{
    int32_t B = box_size();
    lv_obj_set_size(o, d, d);
    lv_obj_set_pos(o, B / 2 - d / 2 + dx, B / 2 - d / 2 + dy);
}

static void set_opa_if(lv_obj_t *o, lv_opa_t v)
{
    if (lv_obj_get_style_border_opa(o, 0) != v) {
        lv_obj_set_style_border_opa(o, v, 0);
    }
}

static lv_obj_t *ring_obj(lv_obj_t *parent)
{
    lv_obj_t *o = pa_box(parent);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 2, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    return o;
}

static lv_obj_t *plain_arc(lv_obj_t *parent, int32_t d, int32_t w)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(a, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_size(a, d, d);
    lv_obj_set_style_pad_all(a, 0, 0);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, 0);
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(a, 0, LV_PART_KNOB);
    lv_arc_set_range(a, 0, 100);
    return a;
}

/* Place a text object on the text column: centred (round) or right of the orb (rect). */
static void place_text(lv_obj_t *o, int32_t y)
{
    const pa_layout_t *L = &g_pa.L;
    if (L->round) {
        lv_obj_align(o, LV_ALIGN_TOP_MID, 0, y);
    } else {
        lv_obj_align(o, LV_ALIGN_TOP_LEFT, L->orb_cx + L->orb_r + 18, y);
    }
}

static lv_obj_t *text_label(lv_obj_t *parent, const lv_font_t *f, uint32_t color, int32_t y)
{
    const pa_layout_t *L = &g_pa.L;
    lv_obj_t *l = pa_label(parent, f, color);
    pa_label_oneline(l, L->text_w);
    lv_obj_set_style_text_align(l, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    place_text(l, y);
    return l;
}

static const pa_window_t *session_window(const pa_quota_t *q);

/* ---- rect profile: compact task rows + quota bars ------------------------------------------ */

#define ROW_Y0  104
#define ROW_H   26
#define BAR_H   15
#define BARS_Y1 226 /* bottom of the bar block (page dots sit below) */

static void open_request(lv_event_t *e)
{
    const pa_model_t *m = &g_pa.model;
    if (!pa_model_live(m)) {
        return;
    }
    uint8_t *row = lv_event_get_user_data(e);
    if (row) {
        if (*row < m->n_tasks) {
            pa_detail_open(m->tasks[*row].id);
        }
        return;
    }
    if (lv_event_get_target(e) != H.tile) {
        return;
    }
    for (int i = 0; i < m->n_tasks; i++) {
        if (pa_task_needs_user(&m->tasks[i])) {
            pa_detail_open(m->tasks[i].id);
            return;
        }
    }
}

static void create_rect_lists(lv_obj_t *tile)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t w = L->w - 16;
    for (int i = 0; i < PA_HOME_ROWS; i++) {
        lv_obj_t *r = pa_box(tile);
        H.rows[i] = r;
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(r, open_request, LV_EVENT_SHORT_CLICKED, &H.row_task[i]);
        lv_obj_set_size(r, w, ROW_H - 2);
        lv_obj_set_pos(r, 8, ROW_Y0 + i * ROW_H);
        lv_obj_set_style_radius(r, 8, 0);
        pa_bg_color(r, lv_color_hex(PA_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_LEFT, 0);
        H.row_dot[i] = pa_circle(r, 7, lv_color_hex(PA_C_RUN));
        lv_obj_align(H.row_dot[i], LV_ALIGN_LEFT_MID, 9, 0);
        H.row_title[i] = pa_label(r, L->f_small, PA_C_TEXT);
        pa_label_oneline(H.row_title[i], w - 24 - 82);
        lv_obj_align(H.row_title[i], LV_ALIGN_LEFT_MID, 22, 0);
        H.row_meta[i] = pa_label(r, L->f_tiny, PA_C_TEXT2);
        pa_label_oneline(H.row_meta[i], 76);
        lv_obj_set_style_text_align(H.row_meta[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(H.row_meta[i], LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
    }
    H.more = pa_label(tile, L->f_tiny, PA_C_TEXT3);
    for (int i = 0; i < PA_HOME_BARS; i++) {
        H.bar_name[i] = pa_label(tile, L->f_tiny, PA_C_TEXT2);
        pa_label_oneline(H.bar_name[i], 70);
        H.bar[i] = lv_bar_create(tile);
        lv_obj_remove_flag(H.bar[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(H.bar[i], LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_size(H.bar[i], L->w - 16 - 70 - 64, 6);
        pa_bg_color(H.bar[i], lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(H.bar[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(H.bar[i], 3, LV_PART_MAIN);
        lv_obj_set_style_radius(H.bar[i], 3, LV_PART_INDICATOR);
        lv_bar_set_range(H.bar[i], 0, 100);
        H.bar_pct[i] = pa_label(tile, L->f_tiny, PA_C_TEXT);
        pa_label_oneline(H.bar_pct[i], 56);
        lv_obj_set_style_text_align(H.bar_pct[i], LV_TEXT_ALIGN_RIGHT, 0);
    }
}

static int s_rect_rows; /* task rows shown on rect Home */

static int rect_rank(const pa_task_t *t)
{
    if (pa_task_needs_user(t)) {
        return 0;
    }
    if (pa_phase_is_active(t->phase)) {
        return t->phase == PA_PHASE_QUEUED ? 2 : 1;
    }
    return t->phase == PA_PHASE_LIMITED ? 3 : t->phase == PA_PHASE_FAILED ? 4 : 5;
}

static void refresh_rect_lists(int64_t now)
{
    const pa_model_t *m = &g_pa.model;
    const pa_layout_t *L = &g_pa.L;
    /* Quota bars: worst window per provider (session first), bottom-up. */
    int nb = pa_model_live(m) ? LV_MIN((int)m->n_quotas, PA_HOME_BARS) : 0;
    int bars_top = BARS_Y1 - nb * BAR_H;
    for (int i = 0; i < PA_HOME_BARS; i++) {
        bool on = i < nb;
        pa_show(H.bar_name[i], on);
        pa_show(H.bar[i], on);
        pa_show(H.bar_pct[i], on);
        if (!on) {
            continue;
        }
        const pa_quota_t *q = &m->quotas[i];
        const pa_window_t *w = session_window(q);
        int used = (w && w->used >= 0) ? w->used : 0;
        int y = bars_top + i * BAR_H;
        lv_obj_set_pos(H.bar_name[i], 12, y);
        lv_obj_set_pos(H.bar[i], 12 + 70, y + 5);
        lv_obj_set_pos(H.bar_pct[i], L->w - 12 - 56, y);
        pa_label_set(H.bar_name[i], q->label);
        pa_text_color(H.bar_name[i], pa_provider_color(q->provider), 0);
        lv_bar_set_value(H.bar[i], q->status == PA_QSTAT_UNAVAILABLE ? 0 : used, LV_ANIM_OFF);
        pa_bg_color(H.bar[i], pa_usage_color(q->provider, used), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(H.bar[i], q->status == PA_QSTAT_OK ? LV_OPA_COVER : LV_OPA_40, LV_PART_INDICATOR);
        char p[24];
        if (q->status == PA_QSTAT_UNAVAILABLE || !w || w->used < 0) {
            snprintf(p, sizeof(p), "--");
        } else {
            snprintf(p, sizeof(p), "%s %d%%", w->label, w->used);
        }
        pa_label_set(H.bar_pct[i], p);
        pa_text_color(H.bar_pct[i], lv_color_hex(used >= 75 ? (used >= 90 ? PA_C_ERR : PA_C_ATT)
                                                                            : PA_C_TEXT2), 0);
    }

    /* Task rows: top-level tasks, needs-you first, as many as fit above the bars. */
    int fit = LV_MIN(PA_HOME_ROWS, (bars_top - 4 - ROW_Y0) / ROW_H);
    uint8_t idx[PA_MAX_TASKS];
    int n = 0;
    for (int rk = 0; pa_model_live(m) && rk <= 5; rk++) {
        for (int i = 0; i < m->n_tasks; i++) {
            const pa_task_t *t = &m->tasks[i];
            bool child = t->parent[0] && pa_model_task_index(m, t->parent) >= 0;
            if ((!child || rk == 0) && rect_rank(t) == rk) {
                idx[n++] = (uint8_t)i;
            }
        }
    }
    for (int i = 0; i < PA_HOME_ROWS; i++) {
        bool on = i < n && i < fit;
        pa_show(H.rows[i], on);
        if (!on) {
            continue;
        }
        H.row_task[i] = idx[i];
        const pa_task_t *t = &m->tasks[idx[i]];
        bool att = pa_task_needs_user(t);
        lv_color_t pc = pa_phase_color(att ? PA_PHASE_WAITING_APPROVAL : t->phase);
        pa_bg_color(H.row_dot[i], pc, 0);
        lv_obj_set_style_border_width(H.rows[i], att ? 3 : 0, 0);
        lv_obj_set_style_border_color(H.rows[i], pc, 0);
        pa_label_set(H.row_title[i], t->title[0] ? t->title : t->project);
        pa_text_color(H.row_title[i],
                                    lv_color_hex(pa_phase_is_settled(t->phase) ? PA_C_TEXT2 : PA_C_TEXT), 0);
        char mt[32];
        if (att) {
            snprintf(mt, sizeof(mt), "%s", pa_request_label(t));
        } else if (pa_phase_is_active(t->phase) && t->started && now > 0) {
            char d[16];
            pa_fmt_duration(d, sizeof(d), now - t->started);
            snprintf(mt, sizeof(mt), "%s%s", t->children > 0 ? "+sub  " : "", d);
        } else if (t->phase == PA_PHASE_LIMITED && t->limit_reset && now > 0) {
            char d[16];
            pa_fmt_duration_short(d, sizeof(d), t->limit_reset - now);
            snprintf(mt, sizeof(mt), "resets %s", d);
        } else {
            snprintf(mt, sizeof(mt), "%s", pa_phase_label(t->phase));
        }
        pa_label_set(H.row_meta[i], mt);
        pa_text_color(H.row_meta[i], pa_phase_is_active(t->phase) && !att ? lv_color_hex(PA_C_TEXT2) : pc,
                                    0);
    }
    s_rect_rows = n;
    char more[24] = "";
    int shown = LV_MIN(n, fit);
    if (n > shown) {
        snprintf(more, sizeof(more), "+%d more", n - shown);
    }
    pa_label_set(H.more, more);
    lv_obj_align(H.more, LV_ALIGN_TOP_RIGHT, -10, L->sub_y + 1);
    /* the sub line makes room for "+N more" */
    pa_label_oneline(H.sub, L->text_w - (more[0] ? 56 : 0));
}

void pa_home_create(lv_obj_t *tile)
{
    const pa_layout_t *L = &g_pa.L;
    H.tile = tile;
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, open_request, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

    /* Always full-screen at (0,0): a smaller RGB565 canvas rendered garbage after a few seconds
     * in optimised builds (LVGL 9.5, rect layout); the full-screen one is also what round uses. */
    int32_t bw = L->w, bh = L->h;
    /* Rect shows quota bars instead of rings: no bezel canvas (saves w*h*2 bytes). */
    H.bezel_buf = L->round ? lv_draw_buf_create((uint32_t)bw, (uint32_t)bh, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO)
                           : NULL;
    H.bezel = lv_canvas_create(tile);
    lv_obj_add_flag(H.bezel, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    if (H.bezel_buf) {
        lv_canvas_set_draw_buf(H.bezel, H.bezel_buf);
    }
    /* Exact size: the canvas is opaque, so LVGL skips drawing anything under its area. */
    lv_obj_set_size(H.bezel, bw, bh);
    lv_obj_set_pos(H.bezel, 0, 0);
    lv_obj_add_flag(H.bezel, LV_OBJ_FLAG_HIDDEN);

    H.top = text_label(tile, L->f_small, PA_C_TEXT3, L->top_y);
    if (L->round) {
        /* Local time: small and quiet at 12 o'clock, inside the quota rings. */
        /* One centred row: [moon] clock [battery]; hidden parts take no room. */
        H.clock_row = pa_box(tile);
        lv_obj_set_size(H.clock_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(H.clock_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(H.clock_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(H.clock_row, 8, 0);
        lv_obj_align(H.clock_row, LV_ALIGN_TOP_MID, 0, L->h * 36 / 466);
        pa_moon_create(&H.moon, H.clock_row, L->h * 15 / 466, PA_C_TEXT2);
        H.clock = pa_label(H.clock_row, L->f_mid, PA_C_TEXT2);
        lv_obj_set_style_text_letter_space(H.clock, 1, 0);
        pa_batt_create(&H.batt, H.clock_row, PA_BATT_NORMAL);
        lv_obj_set_style_margin_left(H.batt.root, 4, 0);
    } else {
        lv_obj_add_flag(H.top, LV_OBJ_FLAG_HIDDEN); /* the header shows hosts and the clock */
    }

    int32_t B = box_size();
    H.orb_box = pa_box(tile);
    lv_obj_set_size(H.orb_box, B, B);
    lv_obj_set_pos(H.orb_box, L->orb_cx - B / 2, L->orb_cy - B / 2);

    for (int i = 0; i < 2; i++) {
        H.halo[i] = ring_obj(H.orb_box);
        lv_obj_remove_flag(H.halo[i], LV_OBJ_FLAG_HIDDEN);
        center_in_box(H.halo[i], 2 * L->orb_r + (i ? 40 : 16), 0, 0);
    }
    for (int i = 0; i < 2; i++) {
        H.ripple[i] = ring_obj(H.orb_box);
        lv_obj_set_style_border_width(H.ripple[i], 3, 0);
    }
    H.orb = pa_box(H.orb_box);
    lv_obj_set_size(H.orb, 2 * L->orb_r, 2 * L->orb_r);
    lv_obj_center(H.orb);
    H.orb_cv = lv_canvas_create(H.orb);
    lv_obj_add_flag(H.orb_cv, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_pos(H.orb_cv, 0, 0);
    lv_obj_set_size(H.orb_cv, 2 * L->orb_r, 2 * L->orb_r);

    int32_t r = L->orb_r;
    for (int i = 0; i < 2; i++) {
        H.eye[i] = pa_box(H.orb);
        lv_obj_set_style_radius(H.eye[i], LV_RADIUS_CIRCLE, 0);
        pa_bg_color(H.eye[i], lv_color_hex(0x07080A), 0);
        lv_obj_set_style_bg_opa(H.eye[i], 235, 0);

        H.smile[i] = plain_arc(H.orb, r * 36 / 100, LV_MAX(3, r / 13));
        lv_arc_set_bg_angles(H.smile[i], 205, 335);
        lv_obj_set_style_arc_color(H.smile[i], lv_color_hex(0x07080A), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(H.smile[i], LV_OPA_TRANSP, LV_PART_INDICATOR);
        lv_obj_align(H.smile[i], LV_ALIGN_CENTER, (i ? 1 : -1) * r * 30 / 100, 0);
        lv_obj_add_flag(H.smile[i], LV_OBJ_FLAG_HIDDEN);
    }

    for (int i = 0; i < PA_MAX_SATS; i++) {
        H.sats[i] = pa_circle(H.orb_box, 10, lv_color_hex(PA_C_RUN));
        lv_obj_add_flag(H.sats[i], LV_OBJ_FLAG_HIDDEN);
    }

    H.scan = plain_arc(H.orb_box, 2 * r + 28, 3);
    lv_obj_set_style_arc_opa(H.scan, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(H.scan, lv_color_hex(PA_C_TEXT2), LV_PART_INDICATOR);
    lv_arc_set_bg_angles(H.scan, 0, 360);
    lv_arc_set_angles(H.scan, 0, 70);
    lv_obj_center(H.scan);
    lv_obj_add_flag(H.scan, LV_OBJ_FLAG_HIDDEN);

    int32_t bd = L->round ? 38 : 26;
    H.badge = pa_circle(H.orb_box, bd, lv_color_hex(PA_C_ATT));
    lv_obj_set_style_border_width(H.badge, 3, 0);
    lv_obj_set_style_border_color(H.badge, lv_color_black(), 0);
    lv_obj_align(H.badge, LV_ALIGN_CENTER, r * 74 / 100, -r * 74 / 100);
    H.badge_lbl = pa_label(H.badge, L->round ? L->f_body : L->f_small, 0x000000);
    lv_obj_center(H.badge_lbl);
    lv_obj_add_flag(H.badge, LV_OBJ_FLAG_HIDDEN);

    H.head_row = pa_box(tile);
    lv_obj_set_size(H.head_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(H.head_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(H.head_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(H.head_row, L->round ? 10 : 6, 0);
    H.head_num = pa_label(H.head_row, L->f_huge, PA_C_TEXT);
    H.head_word = pa_label(H.head_row, L->f_head, PA_C_TEXT);
    lv_obj_set_style_pad_bottom(H.head_word, L->round ? 5 : 3, 0);
    place_text(H.head_row, L->head_y - (L->round ? 30 : 20));

    H.sub = text_label(tile, L->round ? L->f_body : L->f_small, PA_C_TEXT2, L->sub_y);
    H.third = text_label(tile, L->f_small, PA_C_TEXT3, L->third_y);
    if (L->round) {
        pa_label_oneline(H.third, L->text_w * 84 / 100); /* the circle narrows here */
        place_text(H.third, L->third_y);
    } else {
        lv_obj_add_flag(H.third, LV_OBJ_FLAG_HIDDEN);
        create_rect_lists(tile);
    }

    H.mood = PA_MOOD_IDLE;
    H.flash = PA_MOOD_COUNT;
    H.shown = PA_MOOD_COUNT;
    pa_prov_attach_home(tile); /* long-press for Wi-Fi setup */
}

/* ---- refresh ---------------------------------------------------------------------------- */

static const pa_window_t *session_window(const pa_quota_t *q)
{
    for (int i = 0; i < q->n_windows; i++) {
        if (q->w[i].kind == PA_WIN_SESSION) {
            return &q->w[i];
        }
    }
    return q->n_windows ? &q->w[0] : NULL;
}

static void ring_arc(lv_layer_t *layer, int32_t cx, int32_t cy, int32_t r, int32_t a0, int32_t a1, lv_color_t c,
                     lv_opa_t opa)
{
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = cx;
    d.center.y = cy;
    d.radius = (uint16_t)r;
    d.start_angle = a0;
    d.end_angle = a1;
    d.width = g_pa.L.ring_w;
    d.rounded = 1;
    d.color = c;
    d.opa = opa;
    lv_draw_arc(layer, &d);
}

/* Re-render the bezel canvas. Only called when quotas or the connection change. */
static void refresh_rings(void)
{
    const pa_model_t *m = &g_pa.model;
    const pa_layout_t *L = &g_pa.L;
    if (!L->round) {
        return;
    }
    if (!H.bezel_buf || !pa_model_live(m) || m->n_quotas == 0) {
        lv_obj_add_flag(H.bezel, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_canvas_fill_bg(H.bezel, lv_color_black(), LV_OPA_COVER);
    lv_layer_t layer;
    lv_canvas_init_layer(H.bezel, &layer);
    int32_t cx = L->round ? L->cx : L->orb_cx, cy = L->round ? L->cy : L->orb_cy;
    int32_t a0 = L->ring_start, a1 = L->ring_start + L->ring_sweep;
    for (int i = 0; i < m->n_quotas && i < PA_MAX_RINGS; i++) {
        const pa_quota_t *q = &m->quotas[i];
        const pa_window_t *w = session_window(q);
        int32_t r = L->ring_r - i * L->ring_step;
        int used = (w && w->used >= 0 && q->status != PA_QSTAT_UNAVAILABLE) ? w->used : 0;
        /* A provider-coloured track tint keeps identity visible even at 0%. */
        ring_arc(&layer, cx, cy, r, a0, a1, lv_color_mix(pa_provider_color(q->provider), lv_color_black(), 40),
                 q->status == PA_QSTAT_UNAVAILABLE ? LV_OPA_40 : LV_OPA_COVER);
        if (used > 0) {
            ring_arc(&layer, cx, cy, r, a0, a0 + L->ring_sweep * used / 100, pa_usage_color(q->provider, used),
                     q->status == PA_QSTAT_OK ? LV_OPA_COVER : LV_OPA_40);
        }
    }
    lv_canvas_finish_layer(H.bezel, &layer);
    lv_obj_remove_flag(H.bezel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(H.bezel);
}

/* Orb body for a mood, rendered on first use and cached (one radial gradient per mood, ever). */
static lv_draw_buf_t *orb_buf(pa_mood_t mood)
{
    if (H.orb_buf[mood]) {
        return H.orb_buf[mood];
    }
    int32_t d = 2 * g_pa.L.orb_r;
    lv_draw_buf_t *b = lv_draw_buf_create((uint32_t)d, (uint32_t)d, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    if (!b) {
        return NULL;
    }
    lv_canvas_set_draw_buf(H.orb_cv, b);
    lv_canvas_fill_bg(H.orb_cv, lv_color_black(), LV_OPA_TRANSP);
    lv_layer_t layer;
    lv_canvas_init_layer(H.orb_cv, &layer);
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.radius = LV_RADIUS_CIRCLE;
    rd.bg_color = pa_mood_color(mood);
    rd.bg_grad = *pa_mood_grad(mood);
    lv_area_t a = {0, 0, d - 1, d - 1};
    lv_draw_rect(&layer, &rd, &a);
    lv_canvas_finish_layer(H.orb_cv, &layer);
    H.orb_buf[mood] = b;
    return b;
}

static void refresh_sats(const pa_summary_t *s)
{
    const pa_model_t *m = &g_pa.model;
    uint8_t n = 0;
    for (int i = 0; i < m->n_tasks && n < PA_MAX_SATS; i++) {
        const pa_task_t *t = &m->tasks[i];
        if (pa_phase_is_active(t->phase) && !pa_task_needs_user(t)) {
            pa_strlcpy_utf8(H.sat_provider[n], t->provider, PA_PROVIDER_SZ);
            n++;
        }
    }
    (void)s;
    if (!pa_model_live(m)) {
        n = 0;
    }
    H.n_sats = n;
    for (int i = 0; i < PA_MAX_SATS; i++) {
        if (i < n) {
            pa_bg_color(H.sats[i], pa_provider_color(H.sat_provider[i]), 0);
            lv_obj_remove_flag(H.sats[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(H.sats[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void quota_warning(char *buf, size_t n, uint32_t *color, int64_t now)
{
    const pa_model_t *m = &g_pa.model;
    int worst = -1, wi = -1, wq = -1;
    for (int i = 0; i < m->n_quotas; i++) {
        const pa_quota_t *q = &m->quotas[i];
        if (q->status == PA_QSTAT_UNAVAILABLE) {
            continue;
        }
        for (int k = 0; k < q->n_windows; k++) {
            if (q->w[k].used > worst) {
                worst = q->w[k].used;
                wi = k;
                wq = i;
            }
        }
    }
    buf[0] = 0;
    if (worst < 85 || wq < 0) {
        return;
    }
    const pa_quota_t *q = &m->quotas[wq];
    const pa_window_t *w = &q->w[wi];
    char dur[24] = "";
    if (w->resets > 0 && now > 0) {
        pa_fmt_duration(dur, sizeof(dur), w->resets - now);
    }
    snprintf(buf, n, "%s %s %d%%%s%s", q->label, w->label, worst, dur[0] ? PA_SEP : "", dur);
    *color = worst >= 90 ? PA_C_ERR : PA_C_ATT;
}

static void set_headline(const char *num, const char *word, uint32_t num_color)
{
    const pa_layout_t *L = &g_pa.L;
    if (num && num[0]) {
        lv_obj_remove_flag(H.head_num, LV_OBJ_FLAG_HIDDEN);
        pa_label_set(H.head_num, num);
        pa_text_color(H.head_num, lv_color_hex(num_color), 0);
        lv_obj_set_style_text_font(H.head_word, L->f_head, 0);
        lv_obj_set_style_pad_bottom(H.head_word, L->round ? 5 : 3, 0);
    } else {
        lv_obj_add_flag(H.head_num, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_font(H.head_word, L->f_big, 0);
        lv_obj_set_style_pad_bottom(H.head_word, L->round ? 6 : 4, 0);
    }
    pa_label_set(H.head_word, word);
}

static void set_mood(pa_mood_t mood)
{
    lv_draw_buf_t *b = orb_buf(mood);
    if (b) {
        lv_canvas_set_draw_buf(H.orb_cv, b);
    }
    lv_color_t c = pa_mood_color(mood);
    for (int i = 0; i < 2; i++) {
        lv_obj_set_style_border_color(H.halo[i], c, 0);
        lv_obj_set_style_border_width(H.halo[i], mood == PA_MOOD_ATT ? 3 : 2, 0);
    }
    lv_obj_set_style_arc_color(H.scan, c, LV_PART_INDICATOR);
}

static void start_ripple(uint32_t color)
{
    uint32_t now = pa_ms();
    H.ripple_col = lv_color_hex(color);
    H.ripple_t0[0] = now | 1u;
    H.ripple_t0[1] = (now + 260u) | 1u;
    for (int i = 0; i < 2; i++) {
        lv_obj_set_style_border_color(H.ripple[i], H.ripple_col, 0);
    }
}

static void task_line(char *buf, size_t n, const pa_task_t *t)
{
    if (t->project[0] && t->title[0]) {
        snprintf(buf, n, "%s" PA_SEP "%s", t->project, t->title);
    } else {
        snprintf(buf, n, "%s", t->title[0] ? t->title : t->project);
    }
}

void pa_home_refresh(uint32_t changes, const pa_transitions_t *tr)
{
    const pa_model_t *m = &g_pa.model;
    const pa_layout_t *L = &g_pa.L;
    int64_t now = pa_now();
    pa_summary_t s;
    pa_model_summarize(m, now, g_pa.cfg.recent_s, &s);
    H.attention = pa_model_live(m) ? s.attention : 0;

    if (changes & (PA_CH_QUOTAS | PA_CH_CONN) || changes == 0) {
        refresh_rings();
    }
    refresh_sats(&s);

    char num[8] = "", word[40] = "", sub[160] = "", third[120] = "", top[80] = "";
    uint32_t sub_col = PA_C_TEXT2, third_col = PA_C_TEXT3, top_col = PA_C_TEXT3, num_col = PA_C_TEXT;
    pa_mood_t mood;

    if (!pa_model_live(m)) {
        mood = PA_MOOD_OFF;
        H.flash = PA_MOOD_COUNT;
        const char *status = "Wi-Fi connected";
        const char *title = "Finding bridge";
        const char *hint = "Check the bridge is running";
        const char *action = "Retrying automatically";
        top_col = PA_C_RUN;
        switch (m->conn) {
        case PA_CONN_NO_WIFI:
            status = "Bridge offline";
            top_col = PA_C_ATT;
            title = "No Wi-Fi";
            hint = !strcmp(m->conn_detail, "not provisioned") ? "Join a 2.4 GHz network" : "Check your 2.4 GHz network";
            action = g_pa.hal->start_provisioning ? "Hold 3 s for Bluetooth setup" : "Set up Wi-Fi over USB";
            third_col = PA_C_RUN;
            break;
        case PA_CONN_SEARCHING:
            break;
        case PA_CONN_CONNECTING:
            title = "Connecting";
            hint = "Opening a secure bridge link";
            action = "Keep your computer awake";
            break;
        case PA_CONN_CONNECTED:
            status = "Bridge connected";
            title = "Syncing";
            hint = "Waiting for a fresh update";
            action = "";
            break;
        case PA_CONN_AUTH_FAILED:
            mood = PA_MOOD_ERR;
            status = "Bridge pairing";
            top_col = PA_C_ATT;
            title = !strcmp(m->conn_detail, "pair over USB") ? "Pair over USB" : "Check pairing";
            hint = "Connect by USB to pair";
            action = "pebble enroll --port <port>";
            third_col = PA_C_RUN;
            break;
        case PA_CONN_PROVISIONING:
            status = "";
            title = "Wi-Fi setup";
            hint = "Bluetooth setup running";
            action = "";
            break;
        default:
            status = "";
            title = "Updating";
            hint = action = "";
            break;
        }
        snprintf(word, sizeof(word), "%s", title);
        snprintf(sub, sizeof(sub), "%s", hint);
        snprintf(third, sizeof(third), "%s", action);
        snprintf(top, sizeof(top), "%s%s", status, m->have_snapshot ? PA_SEP "Last known" : "");
    } else if (s.attention) {
        mood = PA_MOOD_ATT;
        const pa_task_t *t = &m->tasks[s.first_attention];
        const char *prompt = pa_request_prompt(t);
        snprintf(word, sizeof(word), "%s", L->round ? pa_request_title(t) : "Tap to open");
        snprintf(sub, sizeof(sub), "%s", prompt[0] ? prompt : t->title[0] ? t->title : t->project);
        sub_col = PA_C_TEXT;
        snprintf(third, sizeof(third), "Tap to open" PA_SEP "%s",
                 t->project[0] ? t->project : t->env);
        third_col = PA_C_ATT;
    } else if (s.running) {
        mood = PA_MOOD_RUN;
        snprintf(num, sizeof(num), "%u", s.running);
        num_col = PA_C_RUN;
        snprintf(word, sizeof(word), "running");
        task_line(sub, sizeof(sub), &m->tasks[s.first_running]);
        if (s.failed) {
            snprintf(third, sizeof(third), "%u failed", s.failed);
            third_col = PA_C_ERR;
        } else if (s.subagents) {
            snprintf(third, sizeof(third), "+%u subagent%s", s.subagents, s.subagents == 1 ? "" : "s");
        } else if (s.completed) {
            snprintf(third, sizeof(third), "%u done recently", s.completed);
        }
    } else if (s.limited) {
        mood = PA_MOOD_LIMIT;
        snprintf(word, sizeof(word), "Limited");
        const pa_task_t *t = &m->tasks[s.first_limited];
        if (t->limit_reset > 0 && now > 0) {
            char d[24];
            pa_fmt_duration(d, sizeof(d), t->limit_reset - now);
            snprintf(sub, sizeof(sub), "Resets in %s", d);
        } else {
            snprintf(sub, sizeof(sub), "Waiting for quota");
        }
        sub_col = PA_C_TEXT;
        task_line(third, sizeof(third), t);
    } else {
        mood = PA_MOOD_IDLE;
        snprintf(word, sizeof(word), "All quiet");
        if (s.completed > 1) {
            snprintf(sub, sizeof(sub), "%u done recently", s.completed);
        } else {
            snprintf(sub, sizeof(sub), "Nothing running");
        }
        if (s.failed) {
            const pa_task_t *t = &m->tasks[s.first_failed];
            snprintf(third, sizeof(third), "Failed: %s", t->title[0] ? t->title : t->project);
            third_col = PA_C_ERR;
        } else if (s.last_completed >= 0) {
            const pa_task_t *t = &m->tasks[s.last_completed];
            char d[24] = "";
            if (t->ended && now > 0) {
                pa_fmt_duration_short(d, sizeof(d), now - t->ended);
            }
            snprintf(third, sizeof(third), "Last: %s%s%s%s", t->title[0] ? t->title : t->project, d[0] ? PA_SEP : "",
                     d, d[0] ? " ago" : "");
        }
    }

    int online = 0;
    for (int i = 0; i < m->n_envs; i++) {
        online += m->envs[i].online;
    }
    bool all_online = online == m->n_envs;
    if (pa_model_live(m) && all_online) {
        quota_warning(top, sizeof(top), &top_col, now);
    }
    if (!top[0] && pa_model_live(m)) {
        top_col = all_online ? PA_C_OK : PA_C_ATT;
        size_t o = snprintf(top, sizeof(top), "%s", all_online ? "Live" : "Bridge online");
        if (!all_online) {
            snprintf(top + o, sizeof(top) - o, PA_SEP "%d/%d hosts", online, m->n_envs);
            if (!online && !s.running && !s.attention && !s.limited) {
                mood = PA_MOOD_OFF;
                snprintf(word, sizeof(word), "Hosts offline");
                snprintf(sub, sizeof(sub), "Check the agent service");
                third[0] = 0;
            }
        }
        for (int i = 0; all_online && i < m->n_envs && o < sizeof(top) - 4; i++) {
            int w = snprintf(top + o, sizeof(top) - o, PA_SEP "%s", m->envs[i].name);
            if (w < 0) {
                break;
            }
            o += (size_t)w;
        }
    }

    if (!L->round) {
        /* The rows below already list the tasks: the line under the headline adds what they don't. */
        if (!s.attention && pa_model_live(m) && (third[0] || s.running)) {
            snprintf(sub, sizeof(sub), "%s", third);
            sub_col = third_col;
        }
        refresh_rect_lists(now);
    } else {
        char clk[8];
        pa_clock_text(clk, sizeof(clk));
        pa_label_set(H.clock, clk);
        pa_show(H.moon.root, g_pa.quiet && clk[0]);
    }

    set_headline(num, word, num_col);
    pa_label_set(H.sub, sub);
    pa_text_color(H.sub, lv_color_hex(sub_col), 0);
    pa_label_set(H.third, third);
    if (!L->round) {
        /* No rows (e.g. No Wi-Fi): the hint line takes their place. */
        pa_show(H.third, s_rect_rows == 0 && third[0]);
        lv_obj_align(H.third, LV_ALIGN_TOP_LEFT, 12, ROW_Y0 + 4);
    }
    pa_text_color(H.third, lv_color_hex(third_col), 0);
    pa_label_set(H.top, top);
    pa_text_color(H.top, lv_color_hex(top_col), 0);

    if (pa_model_live(m) && s.attention) {
        char b[8];
        snprintf(b, sizeof(b), "%u", s.attention > 9 ? 9 : s.attention);
        pa_label_set(H.badge_lbl, b);
        lv_obj_remove_flag(H.badge, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(H.badge, LV_OBJ_FLAG_HIDDEN);
    }

    bool scanning = m->conn == PA_CONN_SEARCHING || m->conn == PA_CONN_CONNECTING ||
                    (m->conn == PA_CONN_CONNECTED && !m->have_state);
    if (scanning) {
        lv_obj_remove_flag(H.scan, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(H.scan, LV_OBJ_FLAG_HIDDEN);
    }

    if (tr && pa_model_live(m)) {
        uint32_t now_ms = pa_ms();
        if (tr->failed) {
            H.flash = PA_MOOD_ERR;
            H.flash_until = now_ms + 2000;
            start_ripple(PA_C_ERR);
        } else if (tr->attention) {
            start_ripple(PA_C_ATT);
        } else if (tr->completed) {
            H.flash = PA_MOOD_OK;
            H.flash_until = now_ms + 2400;
            start_ripple(PA_C_OK);
        }
    }
    H.mood = mood;
    pa_home_anim(pa_ms());
}

void pa_home_tick(void)
{
    pa_home_refresh(PA_CH_CLOCK, NULL);
}

/* ---- animation -------------------------------------------------------------------------- */

static int32_t wave(uint32_t ms, uint32_t period) /* 0..1024, smooth */
{
    int32_t a = (int32_t)((ms % period) * 360u / period);
    return (LV_TRIGO_SIN_MAX - lv_trigo_cos((int16_t)a)) * 512 / LV_TRIGO_SIN_MAX;
}


void pa_home_anim(uint32_t ms)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t r = L->orb_r;
    pa_mood_t mood = H.mood;
    if (H.flash < PA_MOOD_COUNT) {
        if ((int32_t)(ms - H.flash_until) < 0) {
            mood = H.flash;
        } else {
            H.flash = PA_MOOD_COUNT;
        }
    }
    if (mood != H.shown) {
        set_mood(mood);
        H.shown = mood;
    }

    static const uint16_t periods[PA_MOOD_COUNT] = {5600, 2800, 1500, 900, 1800, 4200, 6400};
    int32_t p = wave(ms, periods[mood]);

    /* Breathing halo: an inner ring that swells gently and an outer echo. */
    int32_t inner_opa = mood == PA_MOOD_ATT ? 90 + p * 140 / 1024 : 50 + p * 70 / 1024;
    if (mood == PA_MOOD_OFF) {
        inner_opa /= 2;
    }
    /* Fixed radii (cheap: cached circle masks); the breath travels outward as an opacity wave,
     * the echo ring lagging a quarter period behind the inner one. */
    int32_t p2 = wave(ms + periods[mood] - periods[mood] / 4, periods[mood]);
    int32_t echo_opa = (mood == PA_MOOD_ATT ? 30 + p2 * 110 / 1024 : 12 + p2 * 50 / 1024);
    if (mood == PA_MOOD_OFF) {
        echo_opa /= 2;
    }
    set_opa_if(H.halo[0], (lv_opa_t)inner_opa);
    set_opa_if(H.halo[1], (lv_opa_t)echo_opa);

    /* Ripples (completion / failure / attention). */
    int32_t maxd = (L->round ? L->ring_r - 34 : L->ring_r + 14) * 2;
    if (maxd > box_size()) {
        maxd = box_size();
    }
    for (int i = 0; i < 2; i++) {
        if (!H.ripple_t0[i]) {
            continue;
        }
        int32_t dt = (int32_t)(ms - H.ripple_t0[i]);
        if (dt < 0) {
            continue;
        }
        if (dt >= 1300) {
            H.ripple_t0[i] = 0;
            lv_obj_add_flag(H.ripple[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        int32_t f = dt * 1024 / 1300;
        int32_t e = 1024 - (1024 - f) * (1024 - f) / 1024; /* ease-out */
        lv_obj_remove_flag(H.ripple[i], LV_OBJ_FLAG_HIDDEN);
        center_in_box(H.ripple[i], 2 * r + (maxd - 2 * r) * e / 1024, 0, 0);
        lv_obj_set_style_border_opa(H.ripple[i], (lv_opa_t)(230 * (1024 - f) / 1024), 0);
    }

    /* Eyes: blink every ~4.6 s; look along the orbit while working; flat when asleep/hurt. */
    int32_t ew = r * 17 / 100, eh = r * 36 / 100, ex = r * 30 / 100, ey = -r * 6 / 100;
    int32_t look = 0;
    bool smile = mood == PA_MOOD_OK;
    if (mood == PA_MOOD_ATT) {
        eh = r * 44 / 100;
        ew = r * 19 / 100;
    } else if (mood == PA_MOOD_ERR || mood == PA_MOOD_OFF) {
        eh = LV_MAX(4, r * 8 / 100);
        ew = r * 22 / 100;
        ey = r * 4 / 100;
    } else if (mood == PA_MOOD_LIMIT) {
        eh = r * 22 / 100;
    }
    uint32_t orbit = (ms / 20u) % 360u; /* 7.2 s per revolution */
    if (mood == PA_MOOD_RUN && H.n_sats) {
        look = lv_trigo_cos((int16_t)orbit) * (r * 8 / 100) / LV_TRIGO_SIN_MAX;
    }
    uint32_t bt = ms % 4600u;
    if (bt < 150 && mood != PA_MOOD_ERR && mood != PA_MOOD_OFF) {
        int32_t k = bt < 75 ? (int32_t)bt : (int32_t)(150 - bt);
        eh = LV_MAX(4, eh - (eh - 4) * k / 75);
    }
    for (int i = 0; i < 2; i++) {
        if (smile) {
            lv_obj_add_flag(H.eye[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(H.smile[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_add_flag(H.smile[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(H.eye[i], LV_OBJ_FLAG_HIDDEN);
        /* Only touch the eyes when they change (blink, look, mood): every style write invalidates. */
        if (lv_obj_get_style_width(H.eye[i], 0) != ew || lv_obj_get_style_height(H.eye[i], 0) != eh) {
            lv_obj_set_size(H.eye[i], ew, eh);
        }
        int32_t want_x = (i ? ex : -ex) + look;
        if (lv_obj_get_style_x(H.eye[i], 0) != want_x || lv_obj_get_style_y(H.eye[i], 0) != ey ||
            lv_obj_get_style_align(H.eye[i], 0) != LV_ALIGN_CENTER) {
            lv_obj_align(H.eye[i], LV_ALIGN_CENTER, want_x, ey);
        }
    }

    /* Satellites on a tilted orbit: the near half passes in front of the orb. */
    for (int i = 0; i < H.n_sats; i++) {
        int32_t a = (int32_t)((orbit + (uint32_t)i * 360u / H.n_sats) % 360u);
        int32_t x = lv_trigo_cos((int16_t)a) * L->sat_rx / LV_TRIGO_SIN_MAX;
        int32_t y = lv_trigo_sin((int16_t)a) * L->sat_ry / LV_TRIGO_SIN_MAX - r * 10 / 100;
        bool front = lv_trigo_sin((int16_t)a) >= 0;
        int32_t d = front ? (L->round ? 13 : 9) : (L->round ? 8 : 6);
        int32_t B = box_size();
        if (lv_obj_get_style_width(H.sats[i], 0) != d) {
            lv_obj_set_size(H.sats[i], d, d);
            lv_obj_set_style_bg_opa(H.sats[i], front ? LV_OPA_COVER : 120, 0);
        }
        lv_obj_set_pos(H.sats[i], B / 2 - d / 2 + x, B / 2 - d / 2 + y);
        if (front != H.sat_front[i]) {
            H.sat_front[i] = front;
            if (front) {
                lv_obj_move_foreground(H.sats[i]);
            } else {
                lv_obj_move_to_index(H.sats[i], 0);
            }
        }
    }

    if (!lv_obj_has_flag(H.scan, LV_OBJ_FLAG_HIDDEN)) {
        lv_arc_set_rotation(H.scan, (ms / 6u) % 360u);
    }
}

void pa_home_battery(const pebble_power_t *p, bool known)
{
    if (g_pa.L.round) {
        pa_batt_bind(&H.batt, p, known);
    }
}
