/*
 * Tasks: a scrollable list, people-needed first, subagents indented under their parent.
 * Rows come from a fixed pool created once; refresh only rebinds text and colours.
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"
#include "pa_util.h"

#define T (g_pa.tasks)
#define INDENT 22

static int rank(const pa_task_t *t)
{
    if (pa_task_needs_user(t)) {
        return 0;
    }
    switch (t->phase) {
    case PA_PHASE_RUNNING:
    case PA_PHASE_STARTING:
        return 1;
    case PA_PHASE_QUEUED:
        return 2;
    case PA_PHASE_LIMITED:
        return 3;
    case PA_PHASE_FAILED:
        return 4;
    case PA_PHASE_COMPLETED:
        return 5;
    default:
        return 6;
    }
}

static void sort_by_rank(uint8_t *idx, int n)
{
    const pa_model_t *m = &g_pa.model;
    for (int i = 1; i < n; i++) { /* stable insertion sort: keeps bridge order within a rank */
        uint8_t v = idx[i];
        int rv = rank(&m->tasks[v]);
        int j = i - 1;
        while (j >= 0 && rank(&m->tasks[idx[j]]) > rv) {
            idx[j + 1] = idx[j];
            j--;
        }
        idx[j + 1] = v;
    }
}

/* List order: ranked top-level tasks, each followed by its ranked children. */
static uint8_t build_order(uint8_t *out, bool *child)
{
    const pa_model_t *m = &g_pa.model;
    uint8_t top[PA_MAX_TASKS], nt = 0, n = 0;
    for (int i = 0; i < m->n_tasks; i++) {
        if (!m->tasks[i].parent[0] || pa_model_task_index(m, m->tasks[i].parent) < 0) {
            top[nt++] = (uint8_t)i;
        }
    }
    sort_by_rank(top, nt);
    for (int k = 0; k < nt; k++) {
        out[n] = top[k];
        child[n++] = false;
        uint8_t kids[PA_MAX_TASKS], nk = 0;
        for (int i = 0; i < m->n_tasks; i++) {
            if (m->tasks[i].parent[0] && strcmp(m->tasks[i].parent, m->tasks[top[k]].id) == 0 && i != top[k]) {
                kids[nk++] = (uint8_t)i;
            }
        }
        sort_by_rank(kids, nk);
        for (int i = 0; i < nk && n < PA_MAX_TASKS; i++) {
            out[n] = kids[i];
            child[n++] = true;
        }
    }
    return n;
}

static void row_clicked(lv_event_t *e)
{
    pa_row_t *row = lv_event_get_user_data(e);
    if (row->task >= 0 && row->task < g_pa.model.n_tasks) {
        pa_detail_open(g_pa.model.tasks[row->task].id);
    }
}

static void fade_rows(void)
{
    pa_fade_list(T.list);
}

static void list_scrolled(lv_event_t *e)
{
    (void)e;
    fade_rows();
}

void pa_tasks_create(lv_obj_t *tile)
{
    const pa_layout_t *L = &g_pa.L;
    T.tile = tile;
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

    T.header = pa_label(tile, L->f_small, PA_C_TEXT2);
    lv_obj_set_style_text_letter_space(T.header, 2, 0);
    lv_obj_align(T.header, LV_ALIGN_TOP_MID, 0, L->list_top - (L->round ? 34 : 26));

    T.list = lv_obj_create(tile);
    lv_obj_remove_style_all(T.list);
    lv_obj_set_size(T.list, L->list_w, L->h - L->list_top - L->list_bottom);
    lv_obj_align(T.list, LV_ALIGN_TOP_MID, 0, L->list_top);
    lv_obj_set_flex_flow(T.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(T.list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(T.list, L->round ? 8 : 6, 0);
    lv_obj_set_style_pad_bottom(T.list, L->round ? 70 : 10, 0);
    lv_obj_set_scroll_dir(T.list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(T.list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(T.list, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(T.list, list_scrolled, LV_EVENT_SCROLL, NULL);

    int32_t chip_h = L->round ? 26 : 20;
    for (int i = 0; i < PA_MAX_TASKS; i++) {
        pa_row_t *r = &T.rows[i];
        r->task = -1;
        r->root = pa_box(T.list);
        lv_obj_add_flag(r->root, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r->root, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_set_size(r->root, L->list_w, L->row_h);
        lv_obj_set_style_radius(r->root, L->row_h / 3, 0);
        pa_bg_color(r->root, lv_color_hex(PA_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(r->root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r->root, lv_color_hex(PA_C_SURFACE2), LV_STATE_PRESSED);
        lv_obj_set_style_border_side(r->root, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_add_event_cb(r->root, row_clicked, LV_EVENT_CLICKED, r);

        r->dot = pa_circle(r->root, L->round ? 10 : 8, lv_color_hex(PA_C_TEXT3));
        lv_obj_align(r->dot, LV_ALIGN_LEFT_MID, L->round ? 14 : 10, 0);

        r->chip = pa_box(r->root);
        lv_obj_set_size(r->chip, LV_SIZE_CONTENT, chip_h);
        lv_obj_set_style_radius(r->chip, chip_h / 2, 0);
        lv_obj_set_style_bg_opa(r->chip, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(r->chip, L->round ? 10 : 6, 0);
        lv_obj_align(r->chip, LV_ALIGN_RIGHT_MID, L->round ? -12 : -8, 0);
        r->chip_lbl = pa_label(r->chip, L->f_tiny, PA_C_TEXT);
        lv_obj_center(r->chip_lbl);

        int32_t tx = L->round ? 34 : 26;
        int32_t tw = L->list_w - tx - (L->round ? 112 : 84);
        r->title = pa_label(r->root, L->f_body, PA_C_TEXT);
        pa_label_oneline(r->title, tw);
        lv_obj_set_pos(r->title, tx, L->round ? 9 : 5);
        r->meta = pa_label(r->root, L->f_tiny, PA_C_TEXT2);
        pa_label_oneline(r->meta, tw);
        lv_obj_set_pos(r->meta, tx, L->round ? 37 : 26);
        lv_obj_add_flag(r->root, LV_OBJ_FLAG_HIDDEN);
    }

    T.empty = pa_label(tile, L->f_body, PA_C_TEXT3);
    lv_obj_align(T.empty, LV_ALIGN_CENTER, 0, 0);
    pa_label_set(T.empty, "No tasks");
}

static void bind_meta(pa_row_t *r, const pa_task_t *t, int64_t now)
{
    if (pa_task_needs_user(t)) {
        const char *prompt = pa_request_prompt(t);
        const char *fallback = pa_model_live(&g_pa.model) && t->n_options ? "Tap to see choices"
                                                                        : pa_request_instruction(t);
        pa_label_set(r->meta, prompt[0] ? prompt : fallback);
        return;
    }
    char d[32] = "", meta[128];
    if (pa_phase_is_active(t->phase)) {
        if (t->started && now > 0) {
            pa_fmt_duration(d, sizeof(d), now - t->started);
        }
    } else if (t->phase == PA_PHASE_LIMITED && t->limit_reset && now > 0) {
        char x[20];
        pa_fmt_duration(x, sizeof(x), t->limit_reset - now);
        snprintf(d, sizeof(d), "resets %s", x);
    } else if (t->ended && now > 0) {
        char x[20];
        pa_fmt_duration_short(x, sizeof(x), now - t->ended);
        snprintf(d, sizeof(d), "%s ago", x);
    }
    char kids[16] = "";
    if (t->children > 0) {
        snprintf(kids, sizeof(kids), PA_SEP "%d sub", t->children);
    }
    const char *proj = t->project[0] ? t->project : t->env;
    snprintf(meta, sizeof(meta), "%s%s%s%s", proj, (proj[0] && d[0]) ? PA_SEP : "", d, kids);
    pa_label_set(r->meta, meta);
}

static void bind_row(pa_row_t *r, int idx, bool child, int64_t now)
{
    const pa_layout_t *L = &g_pa.L;
    const pa_task_t *t = &g_pa.model.tasks[idx];
    r->task = (int8_t)idx;
    r->child = child;
    lv_obj_remove_flag(r->root, LV_OBJ_FLAG_HIDDEN);
    int32_t w = child ? L->list_w - INDENT : L->list_w;
    lv_obj_set_width(r->root, w);
    lv_obj_set_style_translate_x(r->root, child ? INDENT / 2 : 0, 0);
    lv_obj_set_height(r->root, child ? L->row_h - (L->round ? 8 : 4) : L->row_h);
    pa_bg_color(r->root, lv_color_hex(child ? 0x08090B : PA_C_SURFACE), 0);

    bool att = pa_task_needs_user(t);
    lv_color_t pc = pa_phase_color(att ? PA_PHASE_WAITING_APPROVAL : t->phase);
    lv_obj_set_style_border_width(r->root, att ? 4 : 0, 0);
    lv_obj_set_style_border_color(r->root, pc, 0);

    pa_bg_color(r->dot, pa_provider_color(t->provider), 0);
    pa_label_set(r->title, t->title[0] ? t->title : (t->project[0] ? t->project : t->id));
    pa_text_color(r->title, lv_color_hex(pa_phase_is_settled(t->phase) ? PA_C_TEXT2 : PA_C_TEXT), 0);
    lv_obj_set_style_text_font(r->title, child ? L->f_small : L->f_body, 0);
    int32_t tw = L->list_w - (L->round ? 34 : 26) - (L->round ? 112 : 84) - (child ? INDENT : 0);
    lv_obj_set_size(r->title, tw, lv_font_get_line_height(child ? L->f_small : L->f_body));
    lv_obj_set_width(r->meta, tw);
    lv_obj_set_y(r->title, child ? (L->round ? 7 : 4) : (L->round ? 9 : 5));
    lv_obj_set_y(r->meta, child ? (L->round ? 31 : 22) : (L->round ? 37 : 26));

    const char *chip = att ? pa_request_label(t) : pa_phase_label(t->phase);
    pa_label_set(r->chip_lbl, chip);
    pa_text_color(r->chip_lbl, pc, 0);
    pa_bg_color(r->chip, lv_color_mix(pc, lv_color_black(), 46), 0);
    bind_meta(r, t, now);
}

void pa_tasks_refresh(void)
{
    const pa_model_t *m = &g_pa.model;
    bool child[PA_MAX_TASKS];
    T.n = build_order(T.order, child);
    int64_t now = pa_snapshot_time();
    for (int i = 0; i < PA_MAX_TASKS; i++) {
        if (i < T.n) {
            bind_row(&T.rows[i], T.order[i], child[i], now);
        } else {
            T.rows[i].task = -1;
            lv_obj_add_flag(T.rows[i].root, LV_OBJ_FLAG_HIDDEN);
        }
    }
    int active = 0;
    for (int i = 0; i < m->n_tasks; i++) {
        active += !pa_phase_is_settled(m->tasks[i].phase);
    }
    char h[40];
    if (m->n_tasks) {
        if (T.n && pa_task_needs_user(&m->tasks[T.order[0]])) {
            snprintf(h, sizeof(h), "TAP TO OPEN");
        } else {
            snprintf(h, sizeof(h), "TASKS  %d/%d", active, m->n_tasks);
        }
    } else {
        snprintf(h, sizeof(h), "TASKS");
    }
    pa_label_set(T.header, h);
    if (T.n) {
        lv_obj_add_flag(T.empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(T.empty, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_update_layout(T.list);
    fade_rows();
}

void pa_tasks_tick(void)
{
    int64_t now = pa_snapshot_time();
    for (int i = 0; i < T.n; i++) {
        pa_row_t *r = &T.rows[i];
        if (r->task >= 0 && r->task < g_pa.model.n_tasks) {
            bind_meta(r, &g_pa.model.tasks[r->task], now);
        }
    }
}
