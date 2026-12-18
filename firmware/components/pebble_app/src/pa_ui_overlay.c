/*
 * Overlays on lv_layer_top(): notifications and the OTA progress screen.
 *
 * Notification: a coloured edge ring (round) or framed card below the header (rect) + icon disc +
 * text. Info/completed toasts auto-dismiss (the ring drains as a countdown); attention and errors
 * stay until tapped (the disc pulses). Dismissing sends `ack`. When the task's request carries
 * `options`, the card shows hold-to-confirm answer buttons (pa_ui_respond.c). During quiet hours,
 * info/completed toasts are acked silently and never shown; the rest show without sound or haptics.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_proto.h"
#include "pa_ui.h"

#define O (g_pa.ov)

static bool answered(const pa_task_t *t)
{
    return g_pa.resp.state == PA_RESP_OK && !strcmp(g_pa.resp.task, t->id) &&
           O.cur.request[0] && !strcmp(g_pa.resp.req, O.cur.request);
}

static const pa_task_t *card_task(void);

static bool opens_request(const pa_task_t *t)
{
    return t && pa_model_live(&g_pa.model) &&
           (O.cur.kind == PA_NK_NEEDS_INPUT || O.cur.kind == PA_NK_NEEDS_APPROVAL ||
            (O.cur.kind == PA_NK_INFO && O.cur.request[0])) &&
           pa_task_needs_user(t) && lv_obj_has_flag(O.resp.root, LV_OBJ_FLAG_HIDDEN);
}

static void on_tap(lv_event_t *e)
{
    const pa_task_t *t = card_task();
    if (lv_event_get_target(e) != O.next && opens_request(t)) {
        O.browsing = g_pa.model.nq_len > 1;
        pa_detail_open(t->id);
    }
    pa_overlay_dismiss(true);
}

void pa_overlay_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    lv_obj_t *top = lv_layer_top();
    int32_t m = LV_MIN(L->w, L->h);
    int32_t y0 = L->round ? 0 : L->hdr_h; /* rect: the header (clock, status) stays visible */

    O.root = pa_box(top);
    lv_obj_set_size(O.root, L->w, L->h - y0);
    lv_obj_set_pos(O.root, 0, y0);
    pa_bg_color(O.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(O.root, LV_OPA_COVER, 0); /* true black: nothing bleeds through */
    lv_obj_add_flag(O.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(O.root, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(O.root, on_tap, LV_EVENT_CLICKED, NULL);

    int32_t tw;
    lv_obj_t *col;
    if (L->round) {
        int32_t rd = m - 8;
        O.ring = lv_arc_create(O.root);
        lv_obj_remove_flag(O.ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(O.ring, rd, rd);
        lv_obj_set_style_pad_all(O.ring, 0, 0);
        lv_obj_set_style_bg_opa(O.ring, LV_OPA_TRANSP, LV_PART_KNOB);
        lv_obj_set_style_pad_all(O.ring, 0, LV_PART_KNOB);
        lv_obj_set_style_arc_opa(O.ring, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_arc_width(O.ring, 6, LV_PART_INDICATOR);
        lv_arc_set_bg_angles(O.ring, 0, 360);
        lv_arc_set_rotation(O.ring, 270);
        lv_arc_set_range(O.ring, 0, 1000);
        lv_obj_center(O.ring);

        col = pa_box(O.root);
        tw = m * 330 / 466;
        lv_obj_set_size(col, tw, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, 8, 0);
        lv_obj_align(col, LV_ALIGN_CENTER, 0, -6);
        O.card = col;
    } else {
        /* Rect: a card with a coloured frame; icon + kind/title on top, text, then answers. */
        O.card = pa_box(O.root);
        lv_obj_set_size(O.card, L->w - 12, L->h - y0 - 8);
        lv_obj_align(O.card, LV_ALIGN_TOP_MID, 0, 4);
        lv_obj_set_style_radius(O.card, 14, 0);
        pa_bg_color(O.card, lv_color_hex(PA_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(O.card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(O.card, 2, 0);
        lv_obj_set_style_pad_all(O.card, 9, 0);
        lv_obj_set_style_pad_row(O.card, 5, 0);
        lv_obj_set_flex_flow(O.card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(O.card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
        col = O.card;
        tw = L->w - 12 - 24;
    }

    int32_t dd = L->round ? 92 : 32;
    /* The pulse ring sits behind the disc (same slot via a wrapper) and breathes by opacity:
     * a ~110 px redraw instead of repainting the full-screen edge ring every frame. */
    lv_obj_t *head = col;
    if (!L->round) {
        head = pa_box(col);
        lv_obj_set_size(head, tw, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(head, 10, 0);
    }
    O.wrap = pa_box(head);
    int32_t pd = dd + (L->round ? 22 : 10);
    lv_obj_set_size(O.wrap, pd, pd);
    O.pulse = pa_box(O.wrap);
    lv_obj_set_size(O.pulse, pd, pd);
    lv_obj_set_style_radius(O.pulse, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(O.pulse, L->round ? 3 : 2, 0);
    lv_obj_set_style_border_opa(O.pulse, LV_OPA_TRANSP, 0);
    O.disc = pa_circle(O.wrap, dd, lv_color_hex(PA_C_OK));
    lv_obj_center(O.disc);
    O.icon = pa_label(O.disc, L->round ? L->f_huge : L->f_body, 0x000000);
    lv_obj_center(O.icon);
    lv_obj_set_style_margin_bottom(O.wrap, L->round ? 2 : 0, 0);

    lv_obj_t *kt = col;
    int32_t kw = tw;
    if (!L->round) {
        kt = pa_box(head);
        kw = tw - pd - 10;
        lv_obj_set_size(kt, kw, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(kt, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(kt, 0, 0);
    }
    O.kind = pa_label(kt, L->round ? L->f_small : L->f_tiny, PA_C_OK);
    lv_obj_set_style_text_letter_space(O.kind, 2, 0);

    O.title = pa_label(kt, L->round ? L->f_body : L->f_small, PA_C_TEXT2);
    pa_label_oneline(O.title, kw);
    lv_obj_set_style_text_align(O.title, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);

    const lv_font_t *xf = L->round ? L->f_mid : L->f_body;
    O.text = pa_label(col, xf, PA_C_TEXT);
    lv_obj_set_width(O.text, tw);
    lv_obj_set_style_text_align(O.text, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(O.text, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_height(O.text, lv_font_get_line_height(xf) * 3, 0);

    /* v2 request.detail under the summary (approval/input cards only). */
    O.det = pa_label(col, L->f_tiny, PA_C_TEXT2);
    lv_obj_set_width(O.det, tw);
    lv_obj_set_style_text_align(O.det, L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_long_mode(O.det, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_add_flag(O.det, LV_OBJ_FLAG_HIDDEN);

    O.ro_hint = pa_label(col, L->f_tiny, PA_C_ATT);
    lv_obj_add_flag(O.ro_hint, LV_OBJ_FLAG_HIDDEN);

    pa_resp_ui_create(&O.resp, col, tw, true);

    O.hint = pa_label(O.root, L->f_tiny, PA_C_TEXT3);
    if (L->round) {
        lv_obj_align(O.hint, LV_ALIGN_BOTTOM_MID, 0, -36);
    } else {
        lv_obj_add_flag(O.hint, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(O.hint, LV_ALIGN_BOTTOM_RIGHT, -18, -16);
    }
    O.next = pa_label(O.root, L->f_tiny, PA_C_TEXT);
    lv_obj_add_flag(O.next, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(O.next, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_bg_color(O.next, lv_color_hex(0x26303B), 0);
    lv_obj_set_style_bg_opa(O.next, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(O.next, 20, 0);
    lv_obj_set_style_pad_hor(O.next, 12, 0);
    lv_obj_set_style_pad_ver(O.next, 9, 0);
    lv_obj_set_ext_click_area(O.next, 5);
    lv_obj_add_event_cb(O.next, on_tap, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(O.root, LV_OBJ_FLAG_HIDDEN);

    /* OTA overlay (above notifications). */
    O.ota = pa_box(top);
    lv_obj_set_size(O.ota, L->w, L->h);
    pa_bg_color(O.ota, lv_color_black(), 0);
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
    case PA_NK_NEEDS_APPROVAL: return "REVIEW REQUEST";
    case PA_NK_NEEDS_INPUT: return "QUESTION";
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
    if (g_pa.quiet) {
        return; /* quiet hours: shown, never heard or felt */
    }
    if (s != PEBBLE_SOUND_NONE && g_pa.model.settings.sound && hal->play_sound) {
        hal->play_sound(s);
    }
    if (buzz) {
        pa_haptic(buzz);
    }
}

static void slide_cb(void *obj, int32_t v)
{
    lv_obj_set_style_translate_y(obj, v, 0);
}

static bool important(const pa_notify_t *n)
{
    return n->level != PA_LEVEL_INFO || n->kind == PA_NK_FAILED || n->kind == PA_NK_NEEDS_APPROVAL ||
           n->kind == PA_NK_NEEDS_INPUT;
}

/* The task behind the card, if it has a pending request. */
static const pa_task_t *card_task(void)
{
    const pa_task_t *t = O.cur.task[0] ? pa_model_find_task(&g_pa.model, O.cur.task) : NULL;
    return t;
}

/* Answer buttons / read-only hint, and the compact layout they need on the round face. */
static void bind_resp(void)
{
    const pa_layout_t *L = &g_pa.L;
    const pa_task_t *t = card_task();
    bool att = O.cur.kind == PA_NK_NEEDS_APPROVAL || O.cur.kind == PA_NK_NEEDS_INPUT;
    bool shown = pa_resp_ui_bind(&O.resp, (t && (att || answered(t))) ? t : NULL);
    bool waiting = att && t && (pa_task_needs_user(t) || t->req_kind != PA_REQ_NONE);
    if (waiting) {
        pa_label_set(O.kind, pa_request_label(t));
        pa_label_set(O.title, t->project[0] ? t->project : O.cur.title);
    }
    bool open = opens_request(t);
    bool next = open && g_pa.model.nq_len > 1;
    pa_show(O.next, next);
    if (next) {
        char label[24];
        snprintf(label, sizeof(label), "Next  +%u", (unsigned)(g_pa.model.nq_len - 1));
        pa_label_set(O.next, label);
        lv_obj_align(O.next, L->round ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_BOTTOM_RIGHT,
                     L->round ? 65 : -16, L->round ? -42 : -12);
    }
    if (open) {
        pa_label_set(O.hint, next ? "Tap to open" : "Tap to open task");
    }
    pa_text_color(O.hint, lv_color_hex(open ? PA_C_TEXT : PA_C_TEXT3), 0);
    if (L->round) {
        lv_obj_align(O.hint, LV_ALIGN_BOTTOM_MID, next ? -51 : 0, next ? -51 : -36);
    } else {
        lv_obj_align(O.hint, next ? LV_ALIGN_BOTTOM_LEFT : LV_ALIGN_BOTTOM_RIGHT, next ? 18 : -18, next ? -21 : -16);
    }
    pa_show(O.ro_hint, waiting && !shown);
    if (waiting && !shown) {
        pa_label_set(O.ro_hint, !pa_model_live(&g_pa.model) ? "Offline - reconnect to reply" :
                     opens_request(t) && pa_voice_can_answer(t) ? "Voice reply available" : pa_request_instruction(t));
    }
    /* With request context (v2), the card shows the redacted summary and detail, not the toast text. */
    const char *prompt = waiting ? pa_request_prompt(t) : "";
    pa_label_set(O.text, prompt[0] ? prompt : waiting && t->title[0] ? t->title : O.cur.text);
    bool det = waiting && t->req_detail[0] && prompt != t->req_detail;
    pa_show(O.det, det);
    pa_label_set(O.det, det ? t->req_detail : "");
    int det_lines = !shown ? 3 : L->round ? 2 : 1; /* rect: the answer row needs the room */
    lv_obj_set_style_max_height(O.det, lv_font_get_line_height(L->f_tiny) * det_lines, 0);
    if (L->round) {
        pa_show(O.wrap, !shown);
        lv_obj_set_style_max_height(O.text, lv_font_get_line_height(L->f_mid) * (shown ? 2 : 3), 0);
        lv_obj_align(O.card, LV_ALIGN_CENTER, 0, shown ? 0 : -6);
    } else {
        const lv_font_t *f = shown ? L->f_small : L->f_body;
        lv_obj_set_style_text_font(O.text, f, 0);
        lv_obj_set_style_max_height(O.text, lv_font_get_line_height(f) * (shown ? 2 : 3), 0);
    }
    pa_show(O.hint, !shown);
}

void pa_overlay_tasks_changed(void)
{
    if (O.shown) {
        pa_overlay_refresh();
    }
}

/* A request handled elsewhere must never turn into a different question under a finger. */
static bool obsolete(const pa_notify_t *n)
{
    if (!n->request[0]) {
        return false;
    }
    const pa_task_t *t = pa_model_find_task(&g_pa.model, n->task);
    if (t && t->req_id[0] && strcmp(t->req_id, n->request)) {
        return true;
    }
    const pa_respond_t *r = &g_pa.resp;
    if ((r->state == PA_RESP_PENDING || r->state == PA_RESP_OK) &&
        !strcmp(r->task, n->task) && !strcmp(r->req, n->request)) {
        return false;
    }
    return !t || !pa_task_needs_user(t) || strcmp(t->req_id, n->request);
}

/* Returns true when a new card was put on screen. */
static bool show_head(void)
{
    pa_model_t *m = &g_pa.model;
    /* Quiet hours: info and completion toasts are acknowledged silently and never shown or woken for;
     * attention and errors still show (without sound). */
    while (m->nq_len && (obsolete(&m->nq[0]) ||
           (g_pa.quiet && !important(&m->nq[0]) && !(O.shown && strcmp(O.cur.id, m->nq[0].id) == 0)))) {
        pa_notify_t n;
        if (pa_model_pop_notify(m, &n) && n.id[0]) {
            char buf[PA_TX_BUF];
            pa_send(buf, pa_proto_fmt_ack(buf, sizeof(buf), n.id));
        }
    }
    if (!m->nq_len) {
        O.browsing = false;
    }
    if (!m->nq_len || O.browsing) {
        if (O.shown) {
            pa_resp_ui_bind(&O.resp, NULL);
            O.shown = false;
            lv_obj_add_flag(O.root, LV_OBJ_FLAG_HIDDEN);
        }
        return false;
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
        bind_resp();
        return false;
    }
    O.cur = *n;
    O.col = pa_level_color(n->level, n->kind);
    pa_bg_color(O.disc, O.col, 0);
    pa_label_set(O.icon, kind_icon(n->kind, n->level));
    pa_label_set(O.kind, kind_text(n->kind, n->level));
    pa_text_color(O.kind, O.col, 0);
    pa_label_set(O.title, n->title);
    pa_label_set(O.text, n->text);
    if (O.ring) {
        lv_obj_set_style_arc_color(O.ring, O.col, LV_PART_INDICATOR);
        lv_arc_set_value(O.ring, 1000);
        lv_obj_set_style_arc_opa(O.ring, LV_OPA_COVER, LV_PART_INDICATOR);
    } else {
        lv_obj_set_style_border_color(O.card, O.col, 0);
    }
    lv_obj_set_style_border_color(O.pulse, O.col, 0);
    lv_obj_set_style_border_opa(O.pulse, LV_OPA_TRANSP, 0);
    bind_resp();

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
    return true;
}

void pa_overlay_refresh(void)
{
    if (show_head()) {
        pa_ui_wake();
    }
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
    const pa_task_t *t = card_task();
    if (t && answered(t) && ms - g_pa.resp.t0 >= 1600) {
        pa_overlay_dismiss(false); /* answered from the card: show the check briefly, then go */
        return;
    }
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
        if (O.ring) {
            lv_arc_set_value(O.ring, (int32_t)(1000u - dt * 1000u / total));
        }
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
