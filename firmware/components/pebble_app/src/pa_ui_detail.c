/*
 * Task detail: phase, model, elapsed, progress ring, pending request (read-only or with
 * hold-to-confirm options), and the subagent tree of the focused task.
 *
 * The content is one vertical scroll column. On round panels the main block is centred in the
 * circle and the subagent rows hang below it (scroll up to reach them); rows fade towards the edge
 * like the task list. Tapping a subagent opens its detail (pushes it on a small back stack); tap on
 * the background, a horizontal swipe or the button goes back one level. Opening/changing the
 * task sends `focus`, closing sends `focus:null`.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_proto.h"
#include "pa_ui.h"
#include "pa_util.h"

#define D (g_pa.detail)

static void send_focus(const char *id)
{
    char buf[PA_TX_BUF];
    pa_send(buf, pa_proto_fmt_focus(buf, sizeof(buf), id));
}

static void on_click(lv_event_t *e)
{
    (void)e;
    pa_detail_back();
}

static void on_gesture(lv_event_t *e)
{
    (void)e;
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_RIGHT || dir == LV_DIR_LEFT) {
        lv_indev_wait_release(lv_indev_active());
        pa_detail_back();
    }
}

/* Round: fade content near the circle's edge, using the nearest edge so a tall block
 * (the answer buttons) is not dimmed as a whole when only its edge nears the rim. */
static void fade_body(void)
{
    const pa_layout_t *L = &g_pa.L;
    if (!L->round) {
        return;
    }
    int32_t R = L->h / 2, d0 = R - 70, d1 = R - 14;
    uint32_t n = lv_obj_get_child_count(D.body);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(D.body, (int32_t)i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        int32_t h = lv_area_get_height(&a);
        int32_t d = h > 60 ? LV_MAX(a.y1 - L->cy, L->cy - a.y2) + 60
                           : LV_MAX(LV_ABS(a.y1 - L->cy), LV_ABS(a.y2 - L->cy));
        int32_t opa = d <= d0 ? 255 : d >= d1 ? 0 : 255 * (d1 - d) / (d1 - d0);
        if (lv_obj_get_style_opa(c, 0) != opa) {
            lv_obj_set_style_opa(c, (lv_opa_t)opa, 0);
        }
    }
}

static void on_scroll(lv_event_t *e)
{
    (void)e;
    fade_body();
}

static void kid_clicked(lv_event_t *e)
{
    intptr_t i = (intptr_t)lv_event_get_user_data(e);
    if (i >= 0 && i < PA_MAX_KIDS && D.kid_id[i][0]) {
        pa_detail_push(D.kid_id[i]);
    }
}

static lv_obj_t *centred(lv_obj_t *parent, const lv_font_t *f, uint32_t col, int32_t w)
{
    lv_obj_t *l = pa_label(parent, f, col);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, g_pa.L.round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

static lv_obj_t *make_ring(lv_obj_t *parent, int32_t d, int32_t w)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(a, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_size(a, d, d);
    lv_obj_set_style_pad_all(a, 0, 0);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_arc_set_bg_angles(a, 0, 360);
    lv_arc_set_rotation(a, 270);
    lv_arc_set_range(a, 0, 1000);
    return a;
}

static void create_kids(lv_obj_t *parent, int32_t w)
{
    const pa_layout_t *L = &g_pa.L;
    D.kids_hdr = pa_label(parent, L->f_tiny, PA_C_TEXT2);
    lv_obj_set_style_text_letter_space(D.kids_hdr, 2, 0);
    lv_obj_set_style_margin_top(D.kids_hdr, L->round ? 14 : 6, 0);
    int32_t rh = L->round ? 50 : 32;
    for (int i = 0; i < PA_MAX_KIDS; i++) {
        lv_obj_t *r = pa_box(parent);
        D.kid[i] = r;
        lv_obj_set_size(r, w, rh);
        lv_obj_set_style_radius(r, rh / 3, 0);
        pa_bg_color(r, lv_color_hex(PA_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(PA_C_SURFACE2), LV_STATE_PRESSED);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(r, kid_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        D.kid_dot[i] = pa_circle(r, L->round ? 10 : 8, lv_color_hex(PA_C_RUN));
        lv_obj_align(D.kid_dot[i], LV_ALIGN_LEFT_MID, L->round ? 16 : 10, 0);
        int32_t tx = L->round ? 36 : 26, mw = L->round ? 74 : 72;
        D.kid_title[i] = pa_label(r, L->round ? L->f_small : L->f_tiny, PA_C_TEXT);
        pa_label_oneline(D.kid_title[i], w - tx - mw - 8);
        lv_obj_align(D.kid_title[i], LV_ALIGN_LEFT_MID, tx, 0);
        D.kid_meta[i] = pa_label(r, L->f_tiny, PA_C_TEXT2);
        pa_label_oneline(D.kid_meta[i], mw);
        lv_obj_set_style_text_align(D.kid_meta[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(D.kid_meta[i], LV_ALIGN_RIGHT_MID, L->round ? -16 : -10, 0);
        /* progress bar along the bottom edge (child 3) */
        lv_obj_t *bar = pa_box(r);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_height(bar, 3);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, tx, L->round ? -6 : -3);
        lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
    }
    D.kids_more = pa_label(parent, L->f_tiny, PA_C_TEXT3);
}

void pa_detail_create(lv_obj_t *parent)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t m = LV_MIN(L->w, L->h);
    int32_t top = L->round ? 0 : L->hdr_h;
    D.root = pa_box(parent);
    lv_obj_set_size(D.root, L->w, L->h - top);
    lv_obj_set_pos(D.root, 0, top);
    pa_bg_color(D.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(D.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(D.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(D.root, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(D.root, on_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(D.root, on_gesture, LV_EVENT_GESTURE, NULL);

    int32_t tw = L->round ? m * 320 / 466 : L->w - 20;
    if (L->round) {
        D.ring = make_ring(D.root, m - 16, 8);
        lv_obj_center(D.ring);
    }

    D.body = lv_obj_create(D.root);
    lv_obj_remove_style_all(D.body);
    lv_obj_set_size(D.body, L->w, L->h - top);
    lv_obj_add_flag(D.body, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(D.body, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(D.body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(D.body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(D.body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(D.body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(D.body, L->round ? 6 : 4, 0);
    lv_obj_set_style_pad_top(D.body, L->round ? 80 : 6, 0);
    lv_obj_set_style_pad_bottom(D.body, L->round ? L->h / 3 : 10, 0);
    lv_obj_add_event_cb(D.body, on_scroll, LV_EVENT_SCROLL, NULL);

    lv_obj_t *col = D.body;
    int32_t cw = tw;
    if (!L->round) {
        /* rect: hero row = small progress ring with the elapsed time inside + title column */
        D.hero = pa_box(D.body);
        lv_obj_set_size(D.hero, tw, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(D.hero, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(D.hero, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(D.hero, 12, 0);
        D.ring = make_ring(D.hero, 60, 5);
        D.ring_lbl = pa_label(D.ring, L->f_small, PA_C_TEXT);
        lv_obj_center(D.ring_lbl);
        cw = tw - 60 - 12;
        D.col = pa_box(D.hero);
        lv_obj_set_size(D.col, cw, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(D.col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(D.col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(D.col, 2, 0);
        col = D.col;
    }

    D.parent = centred(col, L->f_tiny, PA_C_TEXT3, cw);
    lv_obj_set_height(D.parent, lv_font_get_line_height(L->f_tiny));

    D.chip = pa_box(col);
    lv_obj_set_size(D.chip, LV_SIZE_CONTENT, L->round ? 28 : 20);
    lv_obj_set_style_radius(D.chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(D.chip, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(D.chip, L->round ? 12 : 8, 0);
    D.chip_lbl = pa_label(D.chip, L->f_tiny, PA_C_TEXT);
    lv_obj_set_style_text_letter_space(D.chip_lbl, 1, 0);
    lv_obj_center(D.chip_lbl);

    const lv_font_t *tf = L->round ? L->f_mid : L->f_body;
    D.title = centred(col, tf, PA_C_TEXT, cw);
    lv_label_set_long_mode(D.title, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_height(D.title, lv_font_get_line_height(tf) * 2 + 4, 0);
    lv_obj_set_style_margin_top(D.title, L->round ? 4 : 0, 0);
    D.meta = centred(col, L->round ? L->f_small : L->f_tiny, PA_C_TEXT2, cw);
    pa_label_oneline(D.meta, cw);

    if (L->round) {
        D.elapsed = centred(D.body, L->f_huge, PA_C_TEXT, tw);
        lv_obj_set_style_margin_top(D.elapsed, 6, 0);
        D.elapsed_cap = centred(D.body, L->f_tiny, PA_C_TEXT3, tw);
        lv_obj_set_style_text_letter_space(D.elapsed_cap, 2, 0);
    }
    D.progress = centred(D.body, L->round ? L->f_body : L->f_small, PA_C_TEXT2, tw);

    D.req_box = pa_box(D.body);
    lv_obj_set_size(D.req_box, tw, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(D.req_box, L->round ? 16 : 10, 0);
    pa_bg_color(D.req_box, lv_color_mix(lv_color_hex(PA_C_ATT), lv_color_black(), 40), 0);
    lv_obj_set_style_bg_opa(D.req_box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(D.req_box, L->round ? 10 : 6, 0);
    lv_obj_set_style_margin_top(D.req_box, L->round ? 4 : 0, 0);
    D.req_lbl = pa_label(D.req_box, L->f_small, PA_C_TEXT);
    lv_obj_set_width(D.req_lbl, tw - (L->round ? 20 : 12));
    lv_obj_set_style_text_align(D.req_lbl, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(D.req_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_flex_flow(D.req_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(D.req_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(D.req_box, 3, 0);
    /* v2 request.detail: the redacted context behind the summary (the body scrolls for the rest). */
    D.req_det = pa_label(D.req_box, L->f_tiny, PA_C_TEXT2);
    lv_obj_set_width(D.req_det, tw - (L->round ? 20 : 12));
    lv_obj_set_style_text_align(D.req_det, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(D.req_det, LV_LABEL_LONG_MODE_WRAP);

    D.ro_hint = pa_label(D.body, L->f_small, PA_C_ATT);

    pa_resp_ui_create(&D.resp, D.body, tw, !L->round); /* rect: compact buttons so they fit unscrolled */
    D.resp.no_hint = !L->round;
    lv_obj_move_to_index(D.resp.hint, 1); /* before the choices, even when the second row is offscreen */
    pa_text_color(D.resp.hint, lv_color_hex(PA_C_ATT), 0);
    lv_obj_set_style_margin_top(D.resp.root, L->round ? 6 : 0, 0);

    create_kids(D.body, L->round ? m * 300 / 466 : tw);

    for (int i = 0; i < 3; i++) {
        int32_t d = (L->round ? 14 : 8) - i * (L->round ? 3 : 2);
        D.comet[i] = pa_circle(lv_obj_get_parent(D.ring), d, lv_color_hex(PA_C_RUN));
        lv_obj_add_flag(D.comet[i], LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_set_style_bg_opa(D.comet[i], (lv_opa_t)(255 - i * 80), 0);
        lv_obj_add_flag(D.comet[i], LV_OBJ_FLAG_HIDDEN);
    }

    if (L->round) {
        D.hint = pa_label(D.root, L->f_tiny, PA_C_TEXT3);
        lv_obj_align(D.hint, LV_ALIGN_BOTTOM_MID, 0, -34);
        pa_label_set(D.hint, LV_SYMBOL_LEFT " back");
    }
    lv_obj_add_flag(D.root, LV_OBJ_FLAG_HIDDEN);
}

static void show_task(const char *task_id)
{
    pa_strlcpy_utf8(D.task_id, task_id, sizeof(D.task_id));
    D.centred = false;
    D.resp.hold = -1;
    lv_obj_scroll_to_y(D.body, 0, LV_ANIM_OFF);
    pa_detail_refresh();
    send_focus(D.task_id);
    pa_ui_refresh_chrome();
}

void pa_detail_open(const char *task_id)
{
    D.depth = 0;
    D.open = true;
    lv_obj_remove_flag(D.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(D.root);
    /* Brief entrance: fade in over 180 ms. */
    lv_obj_set_style_opa(D.root, LV_OPA_COVER, 0);
    lv_obj_fade_in(D.root, 180, 0);
    show_task(task_id);
}

void pa_detail_push(const char *task_id)
{
    if (!D.open) {
        pa_detail_open(task_id);
        return;
    }
    if (D.depth < PA_DETAIL_DEPTH) {
        pa_strlcpy_utf8(D.stack[D.depth], D.task_id, PA_ID_SZ);
        D.depth++;
    }
    show_task(task_id);
}

void pa_detail_close(void)
{
    if (!D.open) {
        return;
    }
    D.open = false;
    D.depth = 0;
    lv_obj_add_flag(D.root, LV_OBJ_FLAG_HIDDEN);
    send_focus(NULL);
    pa_ui_refresh_chrome();
    if (g_pa.ov.browsing) {
        g_pa.ov.browsing = false;
        pa_overlay_refresh();
    }
}

void pa_detail_back(void)
{
    while (D.depth > 0) {
        D.depth--;
        if (pa_model_task_index(&g_pa.model, D.stack[D.depth]) >= 0) {
            show_task(D.stack[D.depth]);
            return;
        }
    }
    pa_detail_close();
}

static void kid_meta(char *buf, size_t n, const pa_task_t *k, int64_t now)
{
    if (k->prog_total > 0 && k->prog_done >= 0) {
        snprintf(buf, n, "%d/%d", LV_MIN(k->prog_done, k->prog_total), k->prog_total);
    } else if (pa_phase_is_active(k->phase) && k->started && now > 0) {
        pa_fmt_duration_short(buf, n, now - k->started);
    } else {
        snprintf(buf, n, "%s", pa_phase_label(k->phase));
    }
}

static void refresh_kids(const pa_task_t *t, int64_t now)
{
    const pa_model_t *m = &g_pa.model;
    const pa_layout_t *L = &g_pa.L;
    /* Children in rank order: needs-you, active, then the rest (bridge order within a group). */
    uint8_t idx[PA_MAX_TASKS], n = 0;
    for (int pass = 0; pass < 3; pass++) {
        for (int i = 0; i < m->n_tasks; i++) {
            const pa_task_t *k = &m->tasks[i];
            if (strcmp(k->parent, t->id) != 0 || strcmp(k->id, t->id) == 0) {
                continue;
            }
            int g = pa_task_needs_user(k) ? 0 : pa_phase_is_active(k->phase) ? 1 : 2;
            if (g == pass && n < PA_MAX_TASKS) {
                idx[n++] = (uint8_t)i;
            }
        }
    }
    int total = LV_MAX((int)n, (int)t->children);
    char h[40] = "";
    if (total > 0) {
        snprintf(h, sizeof(h), "%d SUBAGENT%s", total, total == 1 ? "" : "S");
    }
    pa_label_set(D.kids_hdr, h);
    pa_show(D.kids_hdr, total > 0);
    int32_t rw = lv_obj_get_width(D.kid[0]);
    int32_t tx = L->round ? 36 : 26;
    for (int i = 0; i < PA_MAX_KIDS; i++) {
        if (i >= n) {
            D.kid_id[i][0] = 0;
            pa_show(D.kid[i], false);
            continue;
        }
        const pa_task_t *k = &m->tasks[idx[i]];
        pa_strlcpy_utf8(D.kid_id[i], k->id, PA_ID_SZ);
        pa_show(D.kid[i], true);
        bool att = pa_task_needs_user(k);
        lv_color_t pc = pa_phase_color(att ? PA_PHASE_WAITING_APPROVAL : k->phase);
        pa_bg_color(D.kid_dot[i], pc, 0);
        pa_label_set(D.kid_title[i], k->title[0] ? k->title : k->id);
        pa_text_color(D.kid_title[i],
                                    lv_color_hex(pa_phase_is_settled(k->phase) ? PA_C_TEXT2 : PA_C_TEXT), 0);
        char mt[24];
        kid_meta(mt, sizeof(mt), k, now);
        pa_label_set(D.kid_meta[i], mt);
        pa_text_color(D.kid_meta[i], att ? pc : lv_color_hex(PA_C_TEXT2), 0);
        lv_obj_t *bar = lv_obj_get_child(D.kid[i], 3);
        bool det = k->prog_total > 0 && k->prog_done >= 0;
        pa_show(bar, det);
        lv_obj_align(D.kid_title[i], LV_ALIGN_LEFT_MID, tx, det ? -3 : 0);
        if (det) {
            int32_t bw = (rw - tx - (L->round ? 16 : 10)) * LV_MIN(k->prog_done, k->prog_total) / k->prog_total;
            lv_obj_set_width(bar, LV_MAX(3, bw));
            pa_bg_color(bar, pc, 0);
        }
    }
    char more[40] = "";
    if (total > n) {
        snprintf(more, sizeof(more), "+%d not listed", total - n);
    } else if (n > PA_MAX_KIDS) {
        snprintf(more, sizeof(more), "+%d more in Tasks", n - PA_MAX_KIDS);
    }
    pa_label_set(D.kids_more, more);
    pa_show(D.kids_more, more[0] != 0);
}

/* Round: centre the main block (everything above the subagents) in the circle. */
static void centre_body(void)
{
    const pa_layout_t *L = &g_pa.L;
    if (!L->round || D.centred || D.resp.hold >= 0 || lv_obj_get_scroll_y(D.body) != 0) {
        return;
    }
    lv_obj_update_layout(D.body);
    int32_t pad = lv_obj_get_style_pad_top(D.body, 0);
    int32_t end = 0;
    uint32_t n = lv_obj_get_child_count(D.body);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(D.body, (int32_t)i);
        if (c == D.kids_hdr) {
            break;
        }
        if (!lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) && !lv_obj_has_flag(c, LV_OBJ_FLAG_IGNORE_LAYOUT)) {
            end = lv_obj_get_y(c) + lv_obj_get_height(c);
        }
    }
    int32_t main_h = end; /* child y is relative to the content area (after pad_top) */
    int32_t want = LV_MAX(L->h * 64 / 466, (L->h - main_h) / 2);
    if (want != pad) {
        lv_obj_set_style_pad_top(D.body, want, 0);
        lv_obj_update_layout(D.body);
    }
    /* "< back" only when it does not collide with content (subagents, answers or a tall block). */
    pa_show(D.hint, want + main_h < L->h - 64 && lv_obj_has_flag(D.kids_hdr, LV_OBJ_FLAG_HIDDEN) &&
                        lv_obj_has_flag(D.resp.root, LV_OBJ_FLAG_HIDDEN));
    D.centred = true;
}

void pa_detail_refresh(void)
{
    if (!D.open) {
        return;
    }
    const pa_layout_t *L = &g_pa.L;
    const pa_model_t *m = &g_pa.model;
    int idx = pa_model_task_index(m, D.task_id);
    if (idx < 0) {
        pa_detail_back(); /* task deleted: fall back to its parent, or close */
        return;
    }
    const pa_task_t *t = &m->tasks[idx];
    int64_t now = pa_snapshot_time();
    bool att = pa_task_needs_user(t);
    lv_color_t pc = pa_phase_color(att ? PA_PHASE_WAITING_APPROVAL : t->phase);

    /* Parent link for subagents. */
    const pa_task_t *par = t->parent[0] ? &m->tasks[LV_MAX(0, pa_model_task_index(m, t->parent))] : NULL;
    if (par && strcmp(par->id, t->parent) != 0) {
        par = NULL;
    }
    char pl[96] = "";
    if (par) {
        snprintf(pl, sizeof(pl), LV_SYMBOL_UP "  %s", par->title[0] ? par->title : par->id);
    }
    pa_label_set(D.parent, pl);
    pa_show(D.parent, pl[0] != 0);

    const char *chip = att ? pa_request_label(t) : pa_phase_label(t->phase);
    pa_label_set(D.chip_lbl, chip);
    pa_text_color(D.chip_lbl, pc, 0);
    pa_bg_color(D.chip, lv_color_mix(pc, lv_color_black(), 46), 0);

    pa_label_set(D.title, t->title[0] ? t->title : t->id);

    char el[24] = "--";
    const char *cap = "";
    if (t->started && now > 0) {
        int64_t end = (pa_phase_is_settled(t->phase) && t->ended) ? t->ended : now;
        pa_fmt_duration(el, sizeof(el), end - t->started);
        cap = pa_phase_is_settled(t->phase) ? "TOOK" : "ELAPSED";
    }
    if (t->phase == PA_PHASE_LIMITED && t->limit_reset && now > 0) {
        pa_fmt_duration(el, sizeof(el), t->limit_reset - now);
        cap = "RESETS IN";
    }

    uint8_t was = D.resp.state;
    bool resp_shown = pa_resp_ui_bind(&D.resp, t);
    if (D.resp.state != was) {
        D.centred = false; /* the status line came or went: re-centre */
    }
    /* With answer buttons on the round face the big elapsed time makes room; it joins the meta line. */
    bool compact = L->round && (att || resp_shown);
    /* With answers the title takes one line. Only touch the layout when that changes: every write
     * re-lays out the full-screen body and repaints the edge ring under it. */
    bool one_line = resp_shown && pa_request_prompt(t)[0];
    if (D.title_one_line != one_line) {
        D.centred = false;
        D.title_one_line = one_line;
        if (!L->round) {
            /* Make room for the choice labels below the request. */
            pa_show(D.chip, !one_line);
            pa_show(D.ring, !one_line);
            int32_t w = L->w - 20 - (one_line ? 0 : 72);
            lv_obj_set_width(D.col, w);
            lv_obj_set_width(D.title, w);
            lv_obj_set_width(D.meta, w);
        }
        int32_t lh = lv_font_get_line_height(lv_obj_get_style_text_font(D.title, 0));
        lv_obj_set_style_max_height(D.title, lh * (one_line ? 1 : 2) + 4, 0);
        lv_label_set_long_mode(D.title, one_line ? LV_LABEL_LONG_MODE_DOTS : LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_height(D.title, one_line ? lh : LV_SIZE_CONTENT);
    }
    char prov[PA_PROVIDER_SZ], meta[128];
    pa_provider_name(prov, sizeof(prov), t->provider);
    snprintf(meta, sizeof(meta), "%s%s%s%s%s%s%s", t->project, t->project[0] ? PA_SEP : "", prov,
             t->model[0] ? " " : "", t->model, (compact && t->started && now > 0) ? PA_SEP : "",
             (compact && t->started && now > 0) ? el : "");
    pa_label_set(D.meta, meta);
    pa_text_color(D.meta, pa_provider_color(t->provider), 0);

    if (L->round) {
        pa_show(D.elapsed, !compact);
        pa_show(D.elapsed_cap, !compact && cap[0]);
        pa_label_set(D.elapsed, el);
        pa_label_set(D.elapsed_cap, cap);
    } else {
        pa_label_set(D.ring_lbl, el);
    }

    char pr[64] = "";
    bool det = t->prog_total > 0 && t->prog_done >= 0;
    if (det) {
        snprintf(pr, sizeof(pr), "%s%s%d / %d", t->prog_label, t->prog_label[0] ? "  " : "", t->prog_done,
                 t->prog_total);
        lv_arc_set_value(D.ring, (int32_t)(1000L * LV_MIN(t->prog_done, t->prog_total) / t->prog_total));
    } else if (t->prog_label[0]) {
        snprintf(pr, sizeof(pr), "%s", t->prog_label);
    }
    pa_show(D.progress, pr[0] != 0);
    pa_label_set(D.progress, pr);
    if (!det) {
        lv_arc_set_value(D.ring, (pa_phase_is_settled(t->phase) || att) ? 1000 : 0);
    }
    /* The round ring spans the whole screen: re-colouring it repaints everything, so only on change. */
    if (!lv_color_eq(lv_obj_get_style_arc_color(D.ring, LV_PART_INDICATOR), pc)) {
        lv_obj_set_style_arc_color(D.ring, pc, LV_PART_INDICATOR);
    }
    for (int i = 0; i < 3; i++) {
        pa_bg_color(D.comet[i], pc, 0);
    }

    const char *prompt = pa_request_prompt(t);
    pa_show(D.req_box, t->req_kind != PA_REQ_NONE && prompt[0]);
    pa_label_set(D.req_lbl, prompt);
    pa_show(D.req_det, t->req_detail[0] && prompt != t->req_detail);
    pa_label_set(D.req_det, t->req_detail);
    const char *hint = pa_request_instruction(t);
    if (!pa_model_live(m)) {
        hint = "Offline - reconnect to reply";
    } else if (pa_voice_can_answer(t)) {
        hint = g_pa.hal->info.upper_right_speak_key ? "Press the upper-right button" : "Answer by voice";
    }
    pa_label_set(D.ro_hint, hint);
    pa_show(D.ro_hint, (att || t->req_kind != PA_REQ_NONE) && !resp_shown);

    refresh_kids(t, now);
    centre_body();
    fade_body();
}

void pa_detail_anim(uint32_t ms)
{
    if (!D.open) {
        return;
    }
    const pa_task_t *t = pa_model_find_task(&g_pa.model, D.task_id);
    if (!t) {
        return;
    }
    /* Running: a three-dot comet travels along the ring. Moving three small dots redraws a few
     * hundred pixels per frame; animating the ring arc itself would repaint the whole screen. */
    bool comet = pa_phase_is_active(t->phase) && !pa_task_needs_user(t) && !lv_obj_has_flag(D.ring, LV_OBJ_FLAG_HIDDEN);
    const pa_layout_t *L = &g_pa.L;
    int32_t rw = lv_obj_get_width(D.ring);
    int32_t cx = lv_obj_get_x(D.ring) + rw / 2, cy = lv_obj_get_y(D.ring) + lv_obj_get_height(D.ring) / 2;
    int32_t R = rw / 2 - (L->round ? 4 : 2);
    for (int i = 0; i < 3; i++) {
        if (!comet) {
            pa_show(D.comet[i], false);
            continue;
        }
        pa_show(D.comet[i], true);
        int32_t a = (int32_t)(((ms / 8u) + 270u + 360u - (uint32_t)i * 7u) % 360u);
        int32_t d = lv_obj_get_width(D.comet[i]);
        lv_obj_set_pos(D.comet[i], cx + lv_trigo_cos((int16_t)a) * R / LV_TRIGO_SIN_MAX - d / 2,
                       cy + lv_trigo_sin((int16_t)a) * R / LV_TRIGO_SIN_MAX - d / 2);
    }
}
