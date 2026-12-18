/*
 * Responding to a request (protocol v1.1 `respond`): round hold-to-confirm buttons and the
 * pending / success / failure status. One panel lives in task detail, one in the notification card;
 * both render the single global respond state (g_pa.resp).
 *
 * Safety: a tap never responds. A press starts filling the button's ring; only after
 * r->hold_ms (PEBBLE_CFG_HOLD_MS by default) of continuous pressing is `respond` sent. Releasing or sliding off cancels.
 * Buttons do not chain scrolls or gestures, so a hold cannot turn into a swipe or a scroll.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "pa_proto.h"
#include "pa_ui.h"
#include "pa_util.h"

#define R (g_pa.resp)

/* ---- option look: icon + colour from the option id / label ------------------------------------ */

static bool has_word(const char *s, const char *w)
{
    char low[PA_OPT_ID_SZ + PA_OPT_LABEL_SZ];
    size_t i = 0;
    for (; s && s[i] && i < sizeof(low) - 1; i++) {
        low[i] = (char)tolower((unsigned char)s[i]);
    }
    low[i] = 0;
    return strstr(low, w) != NULL;
}

static bool any_word(const char *id, const char *label, const char *const *words)
{
    for (; *words; words++) {
        if (has_word(id, *words) || has_word(label, *words)) {
            return true;
        }
    }
    return false;
}

static const char *option_icon(const char *id, const char *label, int i, uint32_t *col)
{
    static const char *const no[] = {"decline", "deny", "reject", "cancel", "abort", "stop", NULL};
    static const char *const always[] = {"session", "always", "for all", NULL};
    static const char *const yes[] = {"accept", "approve", "allow", "yes", "ok", "run", "continue", NULL};
    static const char *const nums[] = {"1", "2", "3", "4"};
    bool plain_no = strcmp(id, "no") == 0 || strcmp(label, "No") == 0;
    if (plain_no || (any_word(id, label, no) && !any_word(id, label, yes))) {
        *col = PA_C_ERR;
        return LV_SYMBOL_CLOSE;
    }
    if (any_word(id, label, always) && any_word(id, label, yes)) {
        *col = 0x2DD4BF;
        return LV_SYMBOL_LOOP;
    }
    if (any_word(id, label, yes)) {
        *col = PA_C_OK;
        return LV_SYMBOL_OK;
    }
    *col = PA_C_RUN;
    return nums[i & 3];
}

/* ---- state -------------------------------------------------------------------------------------- */

static void set_state(pa_resp_state_t st)
{
    R.state = st;
    R.t0 = pa_ms();
    g_pa.model.changed |= PA_CH_RESPOND; /* re-render both panels on the next sync */
}

bool pa_respond_active_for(const char *req)
{
    return R.state != PA_RESP_IDLE && req && req[0] && strcmp(R.req, req) == 0;
}

static void fire(pa_resp_ui_t *r, int i)
{
    if (r->on_fire) { /* a local action (e.g. start Wi-Fi setup), not a bridge `respond` */
        pa_haptic(40);
        r->on_fire(i);
        return;
    }
    pa_strlcpy_utf8(R.task, r->task, sizeof(R.task));
    pa_strlcpy_utf8(R.req, r->req, sizeof(R.req));
    pa_strlcpy_utf8(R.option, r->opt[i], sizeof(R.option));
    pa_strlcpy_utf8(R.label, r->opt_label[i], sizeof(R.label));
    memcpy(R.offer, r->offer, sizeof(R.offer));
    R.error[0] = 0;
    char buf[PA_TX_BUF];
    size_t n = pa_proto_fmt_respond(buf, sizeof(buf), R.task, R.req, R.option, R.offer);
    if (!pa_model_live(&g_pa.model) || !n || !g_pa.hal->send || !g_pa.hal->send(buf, n)) {
        pa_strlcpy_utf8(R.error, "Not connected", sizeof(R.error));
        set_state(PA_RESP_ERR);
    } else {
        set_state(PA_RESP_PENDING);
    }
    pa_haptic(40);
    pa_ui_sync();
}

void pa_respond_result(void)
{
    const pa_respond_result_t *res = &g_pa.model.resp;
    if (res->count == g_pa.resp_seen) {
        return;
    }
    g_pa.resp_seen = res->count;
    if (R.state != PA_RESP_PENDING || strcmp(res->request, R.req) != 0) {
        return; /* stale or not ours */
    }
    if (res->ok) {
        set_state(PA_RESP_OK);
    } else {
        pa_strlcpy_utf8(R.error, res->error[0] ? res->error : "Failed", sizeof(R.error));
        set_state(PA_RESP_ERR);
    }
}

void pa_respond_tick(void)
{
    uint32_t dt = pa_ms() - R.t0;
    if (R.state == PA_RESP_PENDING && dt >= PEBBLE_CFG_RESPOND_TIMEOUT_MS) {
        pa_strlcpy_utf8(R.error, "No answer from bridge", sizeof(R.error));
        set_state(PA_RESP_ERR);
        pa_ui_sync();
    } else if ((R.state == PA_RESP_OK && dt >= 4000) || (R.state == PA_RESP_ERR && dt >= 20000)) {
        set_state(PA_RESP_IDLE);
        pa_ui_sync();
    }
}

/* ---- hold gesture -------------------------------------------------------------------------------- */

static void ring_set(pa_resp_ui_t *r, int i, int32_t v)
{
    if (lv_arc_get_value(r->ring[i]) != v) {
        lv_arc_set_value(r->ring[i], v);
    }
}

static void btn_event(lv_event_t *e)
{
    pa_resp_ui_t *r = lv_event_get_user_data(e);
    lv_obj_t *t = lv_event_get_current_target(e);
    int i = -1;
    for (int k = 0; k < r->n; k++) {
        if (r->btn[k] == t) {
            i = k;
        }
    }
    if (i < 0) {
        return;
    }
    lv_event_code_t code = lv_event_get_code(e);
    uint32_t now = pa_ms();
    if (code == LV_EVENT_PRESSED) {
        pa_ui_wake();
        if (!r->on_fire && R.state == PA_RESP_PENDING) {
            return;
        }
        r->hold = (int8_t)i;
        r->hold_t0 = now;
        r->fired = false;
        ring_set(r, i, 0);
        pa_haptic(12);
        if (!g_pa.quiet && g_pa.model.settings.sound && g_pa.hal->play_sound && !g_pa.hal->haptic) {
            g_pa.hal->play_sound(PEBBLE_SOUND_TICK);
        }
    } else if (code == LV_EVENT_PRESSING) {
        if (r->hold != i || r->fired) {
            return;
        }
        uint32_t dt = now - r->hold_t0;
        ring_set(r, i, (int32_t)LV_MIN(1000u, dt * 1000u / r->hold_ms));
        lv_display_trigger_activity(g_pa.disp);
        if (dt >= r->hold_ms) {
            r->fired = true;
            fire(r, i);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (r->hold == i && !r->fired) {
            ring_set(r, i, 0); /* released early: cancelled */
        }
        r->hold = -1;
    }
}

/* ---- create / bind ------------------------------------------------------------------------------- */

void pa_resp_ui_create(pa_resp_ui_t *r, lv_obj_t *parent, int32_t w, bool compact)
{
    const pa_layout_t *L = &g_pa.L;
    memset(r, 0, sizeof(*r));
    r->hold = -1;
    r->hold_ms = PEBBLE_CFG_HOLD_MS;
    r->root = pa_box(parent);
    lv_obj_set_size(r->root, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r->root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(r->root, L->round ? 6 : 4, 0);

    /* Status line: spinner / check / cross + text. */
    r->status = pa_box(r->root);
    lv_obj_set_size(r->status, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r->status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->status, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->status, 10, 0);
    lv_obj_set_style_max_width(r->status, w, 0);
    int32_t sd = L->round ? 40 : 28;
    r->spin = lv_spinner_create(r->status);
    lv_obj_remove_flag(r->spin, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(r->spin, sd, sd);
    lv_spinner_set_anim_params(r->spin, 1000, 90);
    lv_obj_set_style_arc_width(r->spin, L->round ? 5 : 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(r->spin, L->round ? 5 : 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(r->spin, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_color(r->spin, lv_color_hex(PA_C_RUN), LV_PART_INDICATOR);
    r->st_icon = pa_circle(r->status, sd, lv_color_hex(PA_C_OK));
    lv_obj_t *ic = pa_label(r->st_icon, L->round ? L->f_mid : L->f_body, 0x000000);
    lv_obj_center(ic);
    r->st_lbl = pa_label(r->status, L->round ? L->f_body : L->f_small, PA_C_TEXT);
    lv_label_set_long_mode(r->st_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_max_width(r->st_lbl, w - sd - 20, 0);
    lv_obj_set_width(r->st_lbl, LV_SIZE_CONTENT);

    r->row = pa_box(r->root);
    lv_obj_set_size(r->row, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r->row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(r->row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->row, L->round ? (compact ? 14 : 22) : 10, 0);
    lv_obj_set_style_pad_row(r->row, L->round ? 10 : 4, 0);

    r->bd = L->round ? (compact ? 76 : 84) : (compact ? 40 : 46);
    r->bd_full = r->bd;
    int32_t ring_w = L->round ? 6 : 4;
    int32_t rd = r->bd + 2 * (ring_w + 3);
    int32_t cell = L->round ? LV_MAX(rd, 100) : LV_MAX(rd, 68);
    r->w = w;
    r->cell = cell;
    for (int i = 0; i < PA_MAX_OPTIONS; i++) {
        lv_obj_t *b = pa_box(r->row);
        r->btn[i] = b;
        lv_obj_set_size(b, cell, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(b, L->round ? 4 : 2, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        /* A hold must stay a hold: no bubbling to "tap to go back", no scroll or swipe chaining. */
        lv_obj_remove_flag(b, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR |
                                  LV_OBJ_FLAG_SCROLL_CHAIN_VER | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        lv_obj_add_event_cb(b, btn_event, LV_EVENT_PRESSED, r);
        lv_obj_add_event_cb(b, btn_event, LV_EVENT_PRESSING, r);
        lv_obj_add_event_cb(b, btn_event, LV_EVENT_RELEASED, r);
        lv_obj_add_event_cb(b, btn_event, LV_EVENT_PRESS_LOST, r);

        lv_obj_t *wrap = pa_box(b);
        lv_obj_set_size(wrap, rd, rd);
        lv_obj_remove_flag(wrap, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *a = lv_arc_create(wrap);
        r->ring[i] = a;
        lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(a, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_set_size(a, rd, rd);
        lv_obj_center(a);
        lv_obj_set_style_pad_all(a, 0, 0);
        lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
        lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
        lv_obj_set_style_arc_width(a, ring_w, LV_PART_MAIN);
        lv_obj_set_style_arc_width(a, ring_w, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(a, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
        lv_arc_set_bg_angles(a, 0, 360);
        lv_arc_set_rotation(a, 270);
        lv_arc_set_range(a, 0, 1000);
        lv_arc_set_value(a, 0);

        r->disc[i] = pa_circle(wrap, r->bd, lv_color_hex(PA_C_SURFACE2));
        lv_obj_center(r->disc[i]);
        lv_obj_set_style_border_width(r->disc[i], 2, 0);
        r->icon[i] = pa_label(r->disc[i], L->round ? L->f_big : L->f_mid, PA_C_TEXT);
        lv_obj_center(r->icon[i]);

        r->lbl[i] = pa_label(b, L->round ? L->f_small : L->f_tiny, PA_C_TEXT);
        lv_obj_set_width(r->lbl[i], cell + (L->round ? 10 : 6));
        lv_obj_set_style_text_align(r->lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(r->lbl[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(r->lbl[i], lv_font_get_line_height(lv_obj_get_style_text_font(r->lbl[i], 0)));
    }

    r->hint = pa_label(r->root, L->f_tiny, PA_C_TEXT3);
    lv_obj_set_style_text_letter_space(r->hint, 1, 0);
    lv_obj_add_flag(r->root, LV_OBJ_FLAG_HIDDEN);
}

static void status(pa_resp_ui_t *r, const char *sym, uint32_t col, const char *text, bool spin)
{
    pa_show(r->status, true);
    pa_show(r->spin, spin);
    pa_show(r->st_icon, !spin);
    if (!spin) {
        pa_bg_color(r->st_icon, lv_color_hex(col), 0);
        pa_label_set(lv_obj_get_child(r->st_icon, 0), sym);
    }
    pa_label_set(r->st_lbl, text);
    pa_text_color(r->st_lbl, lv_color_hex(spin ? PA_C_TEXT2 : col == PA_C_OK ? PA_C_TEXT : col), 0);
}

static void style_button(pa_resp_ui_t *r, int i, const char *icon, uint32_t col, const char *label, bool reset)
{
    lv_color_t c = lv_color_hex(col);
    /* Style writes invalidate even when unchanged: only restyle on a different colour. */
    if (!lv_color_eq(lv_obj_get_style_arc_color(r->ring[i], LV_PART_INDICATOR), c)) {
        pa_bg_color(r->disc[i], lv_color_mix(c, lv_color_black(), 52), 0);
        lv_obj_set_style_border_color(r->disc[i], lv_color_mix(c, lv_color_black(), 110), 0);
        pa_text_color(r->icon[i], c, 0);
        lv_obj_set_style_arc_color(r->ring[i], c, LV_PART_INDICATOR);
    }
    pa_label_set(r->icon[i], icon);
    pa_label_set(r->lbl[i], label);
    if (reset || r->hold != i) {
        ring_set(r, i, 0);
    }
}

/* Four answers on a round face: a 2 x 2 grid of smaller buttons instead of 3 + 1. */
static void layout_for(pa_resp_ui_t *r, uint8_t n)
{
    const pa_layout_t *L = &g_pa.L;
    bool grid = L->round && n == 4;
    int32_t bd = grid ? r->bd_full * 72 / 100 : r->bd_full;
    if (bd == r->bd) {
        return;
    }
    r->bd = bd;
    int32_t ring_w = L->round ? 6 : 4;
    int32_t rd = bd + 2 * (ring_w + 3);
    int32_t gap = lv_obj_get_style_pad_column(r->row, 0);
    lv_obj_set_width(r->row, grid ? 2 * r->cell + gap : r->w);
    for (int i = 0; i < PA_MAX_OPTIONS; i++) {
        lv_obj_set_size(lv_obj_get_parent(r->ring[i]), rd, rd);
        lv_obj_set_size(r->ring[i], rd, rd);
        lv_obj_set_size(r->disc[i], bd, bd);
        lv_obj_set_style_text_font(r->icon[i], grid ? L->f_mid : L->f_big, 0);
    }
}

bool pa_resp_ui_bind(pa_resp_ui_t *r, const pa_task_t *t)
{
    /* Success keeps showing for its task even after the bridge already cleared the request. */
    bool ours_ok = t && R.state == PA_RESP_OK && strcmp(R.task, t->id) == 0 &&
                   (!t->req_id[0] || !strcmp(t->req_id, R.req));
    bool has_opts = pa_model_live(&g_pa.model) && t && t->req_kind != PA_REQ_NONE && t->n_options > 0;
    if (!ours_ok && !has_opts) {
        r->n = 0;
        r->hold = -1;
        pa_show(r->root, false);
        return false;
    }
    pa_show(r->root, true);
    const char *req = ours_ok ? R.req : t->req_id;
    bool req_changed = strcmp(r->req, req) != 0 || strcmp(r->task, t->id) != 0;
    /* A finger already down must never confirm a replacement offer or a relabelled choice. */
    if (r->hold >= 0) {
        int i = r->hold;
        if (req_changed || !has_opts || strcmp(r->offer, t->req_offer) || r->n != t->n_options ||
            i >= t->n_options || strcmp(r->opt[i], t->options[i].id) ||
            strcmp(r->opt_label[i], t->options[i].label)) {
            r->hold = -1;
        }
    }
    pa_strlcpy_utf8(r->task, t->id, sizeof(r->task));
    pa_strlcpy_utf8(r->req, req, sizeof(r->req));
    if (has_opts && !ours_ok) {
        memcpy(r->offer, t->req_offer, sizeof(r->offer)); /* the latest offer for this request */
        r->n = t->n_options;
        for (int i = 0; i < r->n; i++) {
            pa_strlcpy_utf8(r->opt[i], t->options[i].id, sizeof(r->opt[i]));
            pa_strlcpy_utf8(r->opt_label[i], t->options[i].label, sizeof(r->opt_label[i]));
        }
    }
    layout_for(r, r->n);
    bool active = pa_respond_active_for(r->req);
    pa_resp_state_t st = active ? R.state : PA_RESP_IDLE;
    bool buttons = st == PA_RESP_IDLE || st == PA_RESP_ERR;
    pa_show(r->row, buttons && r->n > 0);
    for (int i = 0; i < PA_MAX_OPTIONS; i++) {
        bool on = buttons && i < r->n;
        pa_show(r->btn[i], on);
        if (!on) {
            continue;
        }
        uint32_t col;
        const char *ic = option_icon(r->opt[i], r->opt_label[i], i, &col);
        style_button(r, i, ic, col, r->opt_label[i], req_changed);
    }
    char msg[96];
    switch (st) {
    case PA_RESP_PENDING:
        snprintf(msg, sizeof(msg), "Sending %s...", R.label);
        status(r, "", PA_C_RUN, msg, true);
        pa_label_set(r->hint, "");
        break;
    case PA_RESP_OK:
        snprintf(msg, sizeof(msg), "%s", R.label[0] ? R.label : "Sent");
        status(r, LV_SYMBOL_OK, PA_C_OK, msg, false);
        pa_label_set(r->hint, "");
        break;
    case PA_RESP_ERR:
        status(r, LV_SYMBOL_CLOSE, PA_C_ERR, R.error, false);
        pa_label_set(r->hint, ""); /* the buttons are back: the error says enough */
        break;
    default:
        pa_show(r->status, false);
        pa_label_set(r->hint, r->no_hint ? "" : "Hold a choice to confirm");
        break;
    }
    pa_show(r->hint, lv_label_get_text(r->hint)[0] != 0);
    r->state = st;
    return true;
}

void pa_resp_ui_custom(pa_resp_ui_t *r, uint8_t n, const char *const *labels, const char *const *icons,
                       const uint32_t *colors)
{
    pa_show(r->root, true);
    bool fresh = !r->custom_shown;
    r->custom_shown = true;
    r->n = (uint8_t)LV_MIN(n, PA_MAX_OPTIONS);
    layout_for(r, r->n);
    pa_show(r->row, r->n > 0);
    for (int i = 0; i < PA_MAX_OPTIONS; i++) {
        pa_show(r->btn[i], i < r->n);
        if (i < r->n) {
            pa_strlcpy_utf8(r->opt_label[i], labels[i], sizeof(r->opt_label[i]));
            style_button(r, i, icons[i], colors[i], labels[i], fresh);
        }
    }
    pa_show(r->status, false);
    pa_label_set(r->hint, "HOLD TO CONFIRM");
    pa_show(r->hint, true);
}

void pa_resp_ui_message(pa_resp_ui_t *r, bool spin, bool ok, const char *text)
{
    pa_show(r->root, true);
    r->custom_shown = false;
    r->hold = -1;
    pa_show(r->row, false);
    pa_show(r->hint, false);
    status(r, ok ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE, ok ? PA_C_OK : PA_C_ERR, text, spin);
}
