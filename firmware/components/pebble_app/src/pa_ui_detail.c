/*
 * Task detail: phase, model, elapsed, progress ring, pending request and children.
 * Opening sends `focus`, closing sends `focus:null`. Tap, swipe or the button closes it.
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
    pa_detail_close();
}

static void on_gesture(lv_event_t *e)
{
    (void)e;
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_RIGHT || dir == LV_DIR_BOTTOM || dir == LV_DIR_LEFT) {
        lv_indev_wait_release(lv_indev_active());
        pa_detail_close();
    }
}

static lv_obj_t *centred(lv_obj_t *parent, const lv_font_t *f, uint32_t col, int32_t w)
{
    lv_obj_t *l = pa_label(parent, f, col);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

void pa_detail_create(lv_obj_t *parent)
{
    const pa_layout_t *L = &g_pa.L;
    D.root = pa_box(parent);
    lv_obj_set_size(D.root, L->w, L->h);
    lv_obj_set_style_bg_color(D.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(D.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(D.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(D.root, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(D.root, on_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(D.root, on_gesture, LV_EVENT_GESTURE, NULL);

    int32_t m = LV_MIN(L->w, L->h);
    int32_t ring_d = L->round ? m - 16 : m - 24;
    D.ring = lv_arc_create(D.root);
    lv_obj_remove_flag(D.ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(D.ring, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_size(D.ring, ring_d, ring_d);
    lv_obj_set_style_pad_all(D.ring, 0, 0);
    lv_obj_set_style_bg_opa(D.ring, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(D.ring, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(D.ring, L->round ? 8 : 5, LV_PART_MAIN);
    lv_obj_set_style_arc_width(D.ring, L->round ? 8 : 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(D.ring, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_arc_set_bg_angles(D.ring, 0, 360);
    lv_arc_set_rotation(D.ring, 270);
    lv_arc_set_range(D.ring, 0, 1000);
    if (L->round) {
        lv_obj_center(D.ring);
    } else {
        lv_obj_align(D.ring, LV_ALIGN_LEFT_MID, 12, 0);
    }

    for (int i = 0; i < 3; i++) {
        int32_t d = (L->round ? 14 : 9) - i * (L->round ? 3 : 2);
        D.comet[i] = pa_circle(D.root, d, lv_color_hex(PA_C_RUN));
        lv_obj_set_style_bg_opa(D.comet[i], (lv_opa_t)(255 - i * 80), 0);
        lv_obj_add_flag(D.comet[i], LV_OBJ_FLAG_HIDDEN);
    }

    int32_t tw = L->round ? m * 320 / 466 : L->w - ring_d - 36;
    lv_obj_t *col = pa_box(D.root);
    lv_obj_set_size(col, tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, L->round ? 6 : 3, 0);
    if (L->round) {
        lv_obj_align(col, LV_ALIGN_CENTER, 0, 0);
    } else {
        lv_obj_align(col, LV_ALIGN_RIGHT_MID, -10, 0);
    }

    D.chip = pa_box(col);
    lv_obj_set_size(D.chip, LV_SIZE_CONTENT, L->round ? 28 : 20);
    lv_obj_set_style_radius(D.chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(D.chip, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(D.chip, 12, 0);
    D.chip_lbl = pa_label(D.chip, L->f_tiny, PA_C_TEXT);
    lv_obj_set_style_text_letter_space(D.chip_lbl, 1, 0);
    lv_obj_center(D.chip_lbl);

    D.title = centred(col, L->f_mid, PA_C_TEXT, tw);
    lv_label_set_long_mode(D.title, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_height(D.title, lv_font_get_line_height(L->f_mid) * 2 + 4, 0);
    lv_obj_set_style_margin_top(D.title, 4, 0);
    D.meta = centred(col, L->f_small, PA_C_TEXT2, tw);
    pa_label_oneline(D.meta, tw);

    D.elapsed = centred(col, L->f_huge, PA_C_TEXT, tw);
    lv_obj_set_style_margin_top(D.elapsed, L->round ? 6 : 2, 0);
    D.elapsed_cap = centred(col, L->f_tiny, PA_C_TEXT3, tw);
    lv_obj_set_style_text_letter_space(D.elapsed_cap, 2, 0);
    D.progress = centred(col, L->f_body, PA_C_TEXT2, tw);

    D.req_box = pa_box(col);
    lv_obj_set_size(D.req_box, tw, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(D.req_box, 16, 0);
    lv_obj_set_style_bg_color(D.req_box, lv_color_mix(lv_color_hex(PA_C_ATT), lv_color_black(), 40), 0);
    lv_obj_set_style_bg_opa(D.req_box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(D.req_box, L->round ? 10 : 6, 0);
    lv_obj_set_style_margin_top(D.req_box, 4, 0);
    D.req_lbl = centred(D.req_box, L->f_small, PA_C_TEXT, tw - 20);
    lv_label_set_long_mode(D.req_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_height(D.req_lbl, lv_font_get_line_height(L->f_small) * 3, 0);
    lv_obj_center(D.req_lbl);

    D.children = centred(col, L->f_small, PA_C_TEXT2, tw);

    D.hint = pa_label(D.root, L->f_tiny, PA_C_TEXT3);
    lv_obj_align(D.hint, LV_ALIGN_BOTTOM_MID, 0, L->round ? -34 : -4);
    pa_label_set(D.hint, LV_SYMBOL_LEFT " back");

    lv_obj_add_flag(D.root, LV_OBJ_FLAG_HIDDEN);
}

void pa_detail_open(const char *task_id)
{
    pa_strlcpy_utf8(D.task_id, task_id, sizeof(D.task_id));
    D.open = true;
    lv_obj_remove_flag(D.root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(D.root);
    /* Brief scale-free entrance: fade in over 180 ms. */
    lv_obj_set_style_opa(D.root, LV_OPA_COVER, 0);
    lv_obj_fade_in(D.root, 180, 0);
    pa_detail_refresh();
    send_focus(D.task_id);
}

void pa_detail_close(void)
{
    if (!D.open) {
        return;
    }
    D.open = false;
    lv_obj_add_flag(D.root, LV_OBJ_FLAG_HIDDEN);
    send_focus(NULL);
}

static void show(lv_obj_t *o, bool on)
{
    if (on) {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

void pa_detail_refresh(void)
{
    if (!D.open) {
        return;
    }
    const pa_model_t *m = &g_pa.model;
    int idx = pa_model_task_index(m, D.task_id);
    if (idx < 0) {
        pa_detail_close(); /* task deleted */
        return;
    }
    const pa_task_t *t = &m->tasks[idx];
    int64_t now = pa_now();
    bool att = pa_task_needs_user(t);
    lv_color_t pc = pa_phase_color(att ? PA_PHASE_WAITING_APPROVAL : t->phase);

    const char *chip = pa_phase_label(t->phase);
    if (att && !pa_phase_is_attention(t->phase)) {
        chip = t->req_kind == PA_REQ_QUESTION ? "INPUT" : "APPROVE";
    }
    pa_label_set(D.chip_lbl, chip);
    lv_obj_set_style_text_color(D.chip_lbl, pc, 0);
    lv_obj_set_style_bg_color(D.chip, lv_color_mix(pc, lv_color_black(), 46), 0);

    pa_label_set(D.title, t->title[0] ? t->title : t->id);
    char prov[PA_PROVIDER_SZ], meta[128];
    pa_provider_name(prov, sizeof(prov), t->provider);
    snprintf(meta, sizeof(meta), "%s%s%s%s%s", t->project, t->project[0] ? PA_SEP : "", prov, t->model[0] ? " " : "",
             t->model);
    pa_label_set(D.meta, meta);
    lv_obj_set_style_text_color(D.meta, pa_provider_color(t->provider), 0);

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
    pa_label_set(D.elapsed, el);
    pa_label_set(D.elapsed_cap, cap);

    char pr[64] = "";
    if (t->prog_total > 0 && t->prog_done >= 0) {
        snprintf(pr, sizeof(pr), "%s%s%d / %d", t->prog_label, t->prog_label[0] ? "  " : "", t->prog_done,
                 t->prog_total);
        lv_arc_set_value(D.ring, (int32_t)(1000L * LV_MIN(t->prog_done, t->prog_total) / t->prog_total));
    } else if (t->prog_label[0]) {
        snprintf(pr, sizeof(pr), "%s", t->prog_label);
    }
    show(D.progress, pr[0] != 0);
    pa_label_set(D.progress, pr);

    bool det = t->prog_total > 0 && t->prog_done >= 0;
    if (!det) {
        lv_arc_set_value(D.ring, (pa_phase_is_settled(t->phase) || att) ? 1000 : 0);
    }
    /* The ring spans the whole screen: re-colouring it repaints everything, so only on change. */
    if (!lv_color_eq(lv_obj_get_style_arc_color(D.ring, LV_PART_INDICATOR), pc)) {
        lv_obj_set_style_arc_color(D.ring, pc, LV_PART_INDICATOR);
    }
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_bg_color(D.comet[i], pc, 0);
    }

    show(D.req_box, t->req_kind != PA_REQ_NONE && t->req_summary[0]);
    pa_label_set(D.req_lbl, t->req_summary);

    char ch[48] = "";
    if (t->children > 0) {
        snprintf(ch, sizeof(ch), "%d subagent%s", t->children, t->children == 1 ? "" : "s");
    }
    show(D.children, ch[0] != 0);
    pa_label_set(D.children, ch);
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
    bool comet = pa_phase_is_active(t->phase) && !pa_task_needs_user(t);
    const pa_layout_t *L = &g_pa.L;
    lv_area_t rc;
    lv_obj_get_coords(D.ring, &rc);
    int32_t cx = (rc.x1 + rc.x2) / 2, cy = (rc.y1 + rc.y2) / 2;
    int32_t R = lv_area_get_width(&rc) / 2 - (L->round ? 4 : 2);
    for (int i = 0; i < 3; i++) {
        if (!comet) {
            lv_obj_add_flag(D.comet[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(D.comet[i], LV_OBJ_FLAG_HIDDEN);
        int32_t a = (int32_t)(((ms / 8u) + 270u + 360u - (uint32_t)i * 7u) % 360u);
        int32_t d = lv_obj_get_width(D.comet[i]);
        lv_obj_set_pos(D.comet[i], cx + lv_trigo_cos((int16_t)a) * R / LV_TRIGO_SIN_MAX - d / 2,
                       cy + lv_trigo_sin((int16_t)a) * R / LV_TRIGO_SIN_MAX - d / 2);
    }
}
