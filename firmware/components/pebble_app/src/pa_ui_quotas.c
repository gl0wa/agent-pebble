/*
 * Quotas: one card per provider with up to two window gauges (session + weekly by default),
 * percent used and "resets in". Stale/unavailable data is dimmed and labelled, never hidden.
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"
#include "pa_util.h"

#define Q (g_pa.quotas)

static void list_scrolled(lv_event_t *e)
{
    (void)e;
    pa_fade_list(Q.list);
}

void pa_quotas_create(lv_obj_t *tile)
{
    const pa_layout_t *L = &g_pa.L;
    Q.tile = tile;
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);

    Q.header = pa_label(tile, L->f_small, PA_C_TEXT2);
    lv_obj_set_style_text_letter_space(Q.header, 2, 0);
    lv_obj_align(Q.header, LV_ALIGN_TOP_MID, 0, L->list_top - (L->round ? 34 : 26));
    pa_label_set(Q.header, "QUOTA");

    Q.list = lv_obj_create(tile);
    lv_obj_remove_style_all(Q.list);
    lv_obj_set_size(Q.list, L->list_w, L->h - L->list_top - L->list_bottom);
    lv_obj_align(Q.list, LV_ALIGN_TOP_MID, 0, L->list_top);
    lv_obj_set_flex_flow(Q.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(Q.list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(Q.list, L->round ? 10 : 6, 0);
    lv_obj_set_style_pad_bottom(Q.list, L->round ? 60 : 8, 0);
    lv_obj_set_scroll_dir(Q.list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(Q.list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(Q.list, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(Q.list, list_scrolled, LV_EVENT_SCROLL, NULL);

    int32_t card_h = L->round ? 116 : 80;
    int32_t gd = L->round ? 70 : 48;
    for (int i = 0; i < PA_MAX_QUOTAS; i++) {
        pa_qcard_t *c = &Q.cards[i];
        c->card = pa_box(Q.list);
        lv_obj_set_size(c->card, L->list_w, card_h);
        lv_obj_set_style_radius(c->card, 24, 0);
        pa_bg_color(c->card, lv_color_hex(PA_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);

        c->dot = pa_circle(c->card, L->round ? 12 : 8, lv_color_hex(PA_C_TEXT3));
        lv_obj_set_pos(c->dot, L->round ? 20 : 10, L->round ? 30 : 16);
        c->name = pa_label(c->card, L->f_mid, PA_C_TEXT);
        lv_obj_set_pos(c->name, L->round ? 40 : 24, L->round ? 22 : 8);
        pa_label_oneline(c->name, L->list_w - 2 * gd - (L->round ? 70 : 40));
        c->status = pa_label(c->card, L->f_tiny, PA_C_TEXT2);
        lv_obj_set_pos(c->status, L->round ? 22 : 10, L->round ? 58 : 36);
        pa_label_oneline(c->status, L->list_w - 2 * gd - (L->round ? 52 : 26));

        for (int k = 0; k < 2; k++) {
            lv_obj_t *a = lv_arc_create(c->card);
            lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(a, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_set_size(a, gd, gd);
            lv_obj_set_style_pad_all(a, 0, 0);
            lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
            lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
            lv_obj_set_style_arc_width(a, L->round ? 7 : 5, LV_PART_MAIN);
            lv_obj_set_style_arc_width(a, L->round ? 7 : 5, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(a, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
            lv_arc_set_bg_angles(a, 135, 45);
            lv_arc_set_range(a, 0, 100);
            int32_t x = L->list_w - (2 - k) * (gd + (L->round ? 10 : 6)) - (L->round ? 12 : 4);
            lv_obj_set_pos(a, x, L->round ? 8 : 4);
            c->arc[k] = a;
            c->pct[k] = pa_label(a, L->f_body, PA_C_TEXT);
            lv_obj_align(c->pct[k], LV_ALIGN_CENTER, 0, 1);
            c->cap[k] = pa_label(c->card, L->f_tiny, PA_C_TEXT2);
            int32_t cw = gd + (L->round ? 10 : 6);
            lv_obj_set_size(c->cap[k], cw, lv_font_get_line_height(L->f_tiny));
            lv_obj_set_style_text_align(c->cap[k], LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(c->cap[k], LV_LABEL_LONG_MODE_CLIP);
            int32_t cy = (L->round ? 8 : 4) + gd - (L->round ? 10 : 8);
            lv_obj_set_pos(c->cap[k], x - (cw - gd) / 2, cy);
            c->rst[k] = pa_label(c->card, L->f_tiny, PA_C_TEXT3);
            lv_obj_set_size(c->rst[k], cw, lv_font_get_line_height(L->f_tiny));
            lv_obj_set_style_text_align(c->rst[k], LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(c->rst[k], LV_LABEL_LONG_MODE_CLIP);
            lv_obj_set_pos(c->rst[k], x - (cw - gd) / 2, cy + lv_font_get_line_height(L->f_tiny));
        }
        lv_obj_add_flag(c->card, LV_OBJ_FLAG_HIDDEN);
    }

    Q.empty = pa_label(tile, L->f_body, PA_C_TEXT3);
    lv_obj_align(Q.empty, LV_ALIGN_CENTER, 0, 0);
    pa_label_set(Q.empty, "No quota data");
}

/* Pick the windows to show: session first, then weekly, then whatever is left. */
static int pick_windows(const pa_quota_t *q, int out[2])
{
    int n = 0;
    static const pa_win_kind_t pref[] = {PA_WIN_SESSION, PA_WIN_WEEKLY, PA_WIN_MONTHLY, PA_WIN_OTHER};
    for (int p = 0; p < 4 && n < 2; p++) {
        for (int i = 0; i < q->n_windows && n < 2; i++) {
            if (q->w[i].kind == pref[p]) {
                out[n++] = i;
            }
        }
    }
    return n;
}

static void bind_card(pa_qcard_t *c, const pa_quota_t *q, int64_t now)
{
    lv_obj_remove_flag(c->card, LV_OBJ_FLAG_HIDDEN);
    pa_bg_color(c->dot, pa_provider_color(q->provider), 0);
    pa_label_set(c->name, q->label);

    char st[64];
    uint32_t st_col = PA_C_TEXT3;
    if (q->status == PA_QSTAT_UNAVAILABLE) {
        snprintf(st, sizeof(st), "unavailable");
        st_col = PA_C_TEXT2;
    } else if (!pa_model_live(&g_pa.model)) {
        snprintf(st, sizeof(st), "Updates paused");
        st_col = PA_C_ATT;
    } else if (q->status == PA_QSTAT_STALE) {
        char d[20] = "";
        if (q->checked && now > 0) {
            pa_fmt_duration_short(d, sizeof(d), now - q->checked);
        }
        snprintf(st, sizeof(st), "stale%s%s%s", d[0] ? PA_SEP : "", d, d[0] ? " old" : "");
        st_col = PA_C_ATT;
    } else if (q->checked && now > 0) {
        char d[20];
        pa_fmt_duration_short(d, sizeof(d), now - q->checked);
        snprintf(st, sizeof(st), "updated %s ago", d);
    } else {
        snprintf(st, sizeof(st), "live");
    }
    pa_label_set(c->status, st);
    pa_text_color(c->status, lv_color_hex(st_col), 0);

    int wi[2];
    int n = pick_windows(q, wi);
    bool dim = !pa_model_live(&g_pa.model) || q->status != PA_QSTAT_OK;
    for (int k = 0; k < 2; k++) {
        /* Right-align: with one window, use the right-hand gauge. */
        int src = n == 2 ? k : (n == 1 && k == 1 ? 0 : -1);
        if (src < 0 || q->status == PA_QSTAT_UNAVAILABLE) {
            lv_obj_add_flag(c->arc[k], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(c->cap[k], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(c->rst[k], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        const pa_window_t *w = &q->w[wi[src]];
        lv_obj_remove_flag(c->arc[k], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(c->cap[k], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(c->rst[k], LV_OBJ_FLAG_HIDDEN);
        int used = w->used >= 0 ? w->used : 0;
        lv_arc_set_value(c->arc[k], used);
        lv_obj_set_style_arc_color(c->arc[k], pa_usage_color(q->provider, used), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(c->arc[k], dim ? LV_OPA_40 : LV_OPA_COVER, LV_PART_INDICATOR);
        char pct[8];
        if (w->used >= 0) {
            snprintf(pct, sizeof(pct), "%d", w->used);
        } else {
            snprintf(pct, sizeof(pct), "?");
        }
        pa_label_set(c->pct[k], pct);
        pa_text_color(c->pct[k], lv_color_hex(dim ? PA_C_TEXT2 : PA_C_TEXT), 0);
        char d[20] = "";
        if (pa_model_live(&g_pa.model) && w->resets > 0 && now > 0) {
            pa_fmt_duration(d, sizeof(d), w->resets - now);
        }
        pa_label_set(c->cap[k], w->label[0] ? w->label : (w->kind == PA_WIN_WEEKLY ? "Week" : "Session"));
        pa_label_set(c->rst[k], d); /* time until this window resets */
    }
}

void pa_quotas_refresh(void)
{
    const pa_model_t *m = &g_pa.model;
    int64_t now = pa_snapshot_time();
    for (int i = 0; i < PA_MAX_QUOTAS; i++) {
        if (i < m->n_quotas) {
            bind_card(&Q.cards[i], &m->quotas[i], now);
        } else {
            lv_obj_add_flag(Q.cards[i].card, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_update_layout(Q.list);
    pa_fade_list(Q.list);
    if (m->n_quotas) {
        lv_obj_add_flag(Q.empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(Q.empty, LV_OBJ_FLAG_HIDDEN);
    }
}
