/*
 * Overlays on lv_layer_top(): notifications and the OTA progress screen.
 *
 * Notification: a coloured edge ring + icon disc + text. Info/completed toasts auto-dismiss
 * (the ring drains as a countdown); attention and errors stay until tapped (the ring pulses).
 * Dismissing sends `ack`.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_proto.h"
#include "pa_ui.h"

#define O (g_pa.ov)

static void on_tap(lv_event_t *e)
{
    (void)e;
    pa_overlay_dismiss(true);
}

void pa_overlay_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    lv_obj_t *top = lv_layer_top();
    int32_t m = LV_MIN(L->w, L->h);

    O.root = pa_box(top);
    lv_obj_set_size(O.root, L->w, L->h);
    lv_obj_set_style_bg_color(O.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(O.root, LV_OPA_COVER, 0); /* true black: nothing bleeds through */
    lv_obj_add_flag(O.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(O.root, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(O.root, on_tap, LV_EVENT_CLICKED, NULL);

    int32_t rd = L->round ? m - 8 : m - 16;
    O.ring = lv_arc_create(O.root);
    lv_obj_remove_flag(O.ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(O.ring, rd, rd);
    lv_obj_set_style_pad_all(O.ring, 0, 0);
    lv_obj_set_style_bg_opa(O.ring, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(O.ring, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_opa(O.ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(O.ring, L->round ? 6 : 4, LV_PART_INDICATOR);
    lv_arc_set_bg_angles(O.ring, 0, 360);
    lv_arc_set_rotation(O.ring, 270);
    lv_arc_set_range(O.ring, 0, 1000);
    lv_obj_center(O.ring);
    if (!L->round) {
        /* Rect panels: a coloured frame instead of the edge ring. */
        lv_obj_add_flag(O.ring, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_border_width(O.root, 4, 0);
    }

    lv_obj_t *col = pa_box(O.root);
    int32_t tw = L->round ? m * 330 / 466 : L->w - 40;
    lv_obj_set_size(col, tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, L->round ? 8 : 4, 0);
    lv_obj_align(col, LV_ALIGN_CENTER, 0, L->round ? -6 : 0);

    int32_t dd = L->round ? 92 : 52;
    /* The pulse ring sits behind the disc (same flex slot via a wrapper) and breathes by opacity:
     * a ~110 px redraw instead of repainting the full-screen edge ring every frame. */
    lv_obj_t *wrap = pa_box(col);
    int32_t pd = dd + (L->round ? 22 : 14);
    lv_obj_set_size(wrap, pd, pd);
    O.pulse = pa_box(wrap);
    lv_obj_set_size(O.pulse, pd, pd);
    lv_obj_set_style_radius(O.pulse, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(O.pulse, 3, 0);
    lv_obj_set_style_border_opa(O.pulse, LV_OPA_TRANSP, 0);
    O.disc = pa_circle(wrap, dd, lv_color_hex(PA_C_OK));
    lv_obj_center(O.disc);
    O.icon = pa_label(O.disc, L->round ? L->f_huge : L->f_big, 0x000000);
    lv_obj_center(O.icon);
    lv_obj_set_style_margin_bottom(wrap, L->round ? 2 : 0, 0);

    O.kind = pa_label(col, L->f_small, PA_C_OK);
    lv_obj_set_style_text_letter_space(O.kind, 2, 0);

    O.title = pa_label(col, L->f_body, PA_C_TEXT2);
    pa_label_oneline(O.title, tw);
    lv_obj_set_style_text_align(O.title, LV_TEXT_ALIGN_CENTER, 0);

    O.text = pa_label(col, L->f_mid, PA_C_TEXT);
    lv_obj_set_width(O.text, tw);
    lv_obj_set_style_text_align(O.text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(O.text, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_height(O.text, lv_font_get_line_height(L->f_mid) * 3, 0);

    O.hint = pa_label(O.root, L->f_tiny, PA_C_TEXT3);
    lv_obj_align(O.hint, LV_ALIGN_BOTTOM_MID, 0, L->round ? -36 : -6);
    lv_obj_add_flag(O.root, LV_OBJ_FLAG_HIDDEN);

    /* OTA overlay (above notifications). */
    O.ota = pa_box(top);
    lv_obj_set_size(O.ota, L->w, L->h);
    lv_obj_set_style_bg_color(O.ota, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(O.ota, LV_OPA_COVER, 0);
    lv_obj_add_flag(O.ota, LV_OBJ_FLAG_CLICKABLE); /* swallow touches while updating */
    int32_t od = L->round ? m * 300 / 466 : m - 60;
    O.ota_arc = lv_arc_create(O.ota);
    lv_obj_remove_flag(O.ota_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(O.ota_arc, od, od);
    lv_obj_set_style_pad_all(O.ota_arc, 0, 0);
    lv_obj_set_style_bg_opa(O.ota_arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(O.ota_arc, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(O.ota_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(O.ota_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(O.ota_arc, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_color(O.ota_arc, lv_color_hex(PA_C_RUN), LV_PART_INDICATOR);
    lv_arc_set_bg_angles(O.ota_arc, 0, 360);
    lv_arc_set_rotation(O.ota_arc, 270);
    lv_arc_set_range(O.ota_arc, 0, 100);
    lv_obj_center(O.ota_arc);
    O.ota_pct = pa_label(O.ota, L->f_huge, PA_C_TEXT);
    lv_obj_align(O.ota_pct, LV_ALIGN_CENTER, 0, -10);
    O.ota_lbl = pa_label(O.ota, L->f_small, PA_C_TEXT2);
    lv_obj_align(O.ota_lbl, LV_ALIGN_CENTER, 0, L->round ? 34 : 26);
    lv_obj_add_flag(O.ota, LV_OBJ_FLAG_HIDDEN);
}

static const char *kind_icon(pa_nkind_t k, pa_level_t l)
{
    switch (k) {
    case PA_NK_COMPLETED: return LV_SYMBOL_OK;
    case PA_NK_FAILED: return LV_SYMBOL_CLOSE;
    case PA_NK_NEEDS_APPROVAL: return LV_SYMBOL_WARNING;
    case PA_NK_NEEDS_INPUT: return "?";
    case PA_NK_LIMITED: return LV_SYMBOL_PAUSE;
    default: return l == PA_LEVEL_ERROR ? LV_SYMBOL_CLOSE : LV_SYMBOL_BELL;
    }
}

static const char *kind_text(pa_nkind_t k, pa_level_t l)
{
    switch (k) {
    case PA_NK_COMPLETED: return "DONE";
    case PA_NK_FAILED: return "FAILED";
    case PA_NK_NEEDS_APPROVAL: return "NEEDS APPROVAL";
    case PA_NK_NEEDS_INPUT: return "NEEDS INPUT";
    case PA_NK_LIMITED: return "RATE LIMITED";
    default: return l == PA_LEVEL_ERROR ? "ERROR" : l == PA_LEVEL_ATTENTION ? "ATTENTION" : "INFO";
    }
}

static void cue(const pa_notify_t *n)
{
    const pebble_hal_t *hal = g_pa.hal;
    pebble_sound_t s = PEBBLE_SOUND_NONE;
    uint16_t buzz = 0;
    if (n->kind == PA_NK_COMPLETED) {
        s = PEBBLE_SOUND_DONE;
        buzz = 40;
    } else if (n->level == PA_LEVEL_ERROR || n->kind == PA_NK_FAILED) {
        s = PEBBLE_SOUND_ERROR;
        buzz = 180;
    } else if (n->level == PA_LEVEL_ATTENTION || n->kind == PA_NK_NEEDS_APPROVAL || n->kind == PA_NK_NEEDS_INPUT) {
        s = PEBBLE_SOUND_ATTENTION;
        buzz = 90;
    }
    if (s != PEBBLE_SOUND_NONE && g_pa.cfg.sound && hal->play_sound) {
        hal->play_sound(s);
    }
    if (buzz && g_pa.cfg.haptic && hal->haptic) {
        hal->haptic(buzz);
    }
}

static void slide_cb(void *obj, int32_t v)
{
    lv_obj_set_style_translate_y(obj, v, 0);
}

void pa_overlay_refresh(void)
{
    const pa_model_t *m = &g_pa.model;
    if (m->nq_len == 0) {
        if (O.shown) {
            O.shown = false;
            lv_obj_add_flag(O.root, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    const pa_notify_t *n = &m->nq[0];
    bool same = O.shown && strcmp(O.cur.id, n->id) == 0 && strcmp(O.cur.text, n->text) == 0;
    char hint[48];
    O.sticky = n->level != PA_LEVEL_INFO && n->kind != PA_NK_COMPLETED;
    if (m->nq_len > 1) {
        snprintf(hint, sizeof(hint), "+%u more" PA_SEP "tap to dismiss", (unsigned)(m->nq_len - 1));
    } else {
        snprintf(hint, sizeof(hint), "%s", O.sticky ? "tap to dismiss" : "");
    }
    pa_label_set(O.hint, hint);
    if (same) {
        return;
    }
    O.cur = *n;
    O.col = pa_level_color(n->level, n->kind);
    lv_obj_set_style_bg_color(O.disc, O.col, 0);
    pa_label_set(O.icon, kind_icon(n->kind, n->level));
    pa_label_set(O.kind, kind_text(n->kind, n->level));
    lv_obj_set_style_text_color(O.kind, O.col, 0);
    pa_label_set(O.title, n->title);
    pa_label_set(O.text, n->text);
    lv_obj_set_style_arc_color(O.ring, O.col, LV_PART_INDICATOR);
    lv_obj_set_style_border_color(O.root, O.col, 0);
    lv_obj_set_style_border_color(O.pulse, O.col, 0);
    lv_obj_set_style_border_opa(O.pulse, LV_OPA_TRANSP, 0);
    lv_arc_set_value(O.ring, 1000);
    lv_obj_set_style_arc_opa(O.ring, LV_OPA_COVER, LV_PART_INDICATOR);

    O.shown = true;
    O.shown_at = pa_ms();
    lv_obj_remove_flag(O.root, LV_OBJ_FLAG_HIDDEN);
    /* Entrance: fade the scrim in while the content rises 24 px. */
    lv_obj_fade_in(O.root, 200, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, O.root);
    lv_anim_set_values(&a, 24, 0);
    lv_anim_set_duration(&a, 260);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, slide_cb);
    lv_anim_start(&a);
    cue(n);
}

void pa_overlay_dismiss(bool user)
{
    (void)user;
    if (!O.shown) {
        return;
    }
    pa_notify_t n;
    if (pa_model_pop_notify(&g_pa.model, &n) && n.id[0]) {
        char buf[PA_TX_BUF];
        pa_send(buf, pa_proto_fmt_ack(buf, sizeof(buf), n.id));
    }
    O.shown = false;
    lv_obj_add_flag(O.root, LV_OBJ_FLAG_HIDDEN);
    pa_ui_sync(); /* show the next one, if any */
}

void pa_overlay_anim(uint32_t ms)
{
    if (!O.shown) {
        return;
    }
    uint32_t dt = ms - O.shown_at;
    if (O.sticky) {
        /* Slow pulse: noticeable from across the room, calm up close. */
        int32_t p = (int32_t)(ms % 1600u);
        p = p < 800 ? p : 1600 - p;
        lv_obj_set_style_border_opa(O.pulse, (lv_opa_t)(40 + p * 200 / 800), 0);
    } else {
        uint32_t total = g_pa.cfg.toast_ms;
        if (dt >= total) {
            pa_overlay_dismiss(false);
            return;
        }
        lv_arc_set_value(O.ring, (int32_t)(1000u - dt * 1000u / total));
    }
}

void pa_overlay_conn(void)
{
    const pa_model_t *m = &g_pa.model;
    if (m->conn != PA_CONN_UPDATING) {
        lv_obj_add_flag(O.ota, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(O.ota, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(O.ota);
    lv_arc_set_value(O.ota_arc, m->ota_pct);
    char b[8];
    snprintf(b, sizeof(b), "%u%%", (unsigned)m->ota_pct);
    pa_label_set(O.ota_pct, b);
    pa_label_set(O.ota_lbl, m->conn_detail[0] ? m->conn_detail : "Updating - keep powered");
}
