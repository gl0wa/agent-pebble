/*
 * Push-to-talk voice (protocol v1.2, docs/protocol.md "Voice"). Only when the bridge's hello carries
 * `voice` and the HAL has mic_capture.
 *
 * - A mic button on Home (mode auto: status / new task) and in task detail (auto with the task:
 *   reply / answer; hidden while the request has answer buttons).
 * - Press and hold: voice.start, hal->mic_capture(true), a full-screen recording view with a VU ring
 *   (hal->mic_level) and a timer. Release: voice.end. Slide the finger away (or tap shorter than
 *   350 ms): voice.cancel. At 30 s the recording ends by itself.
 * - "Thinking" until voice.transcript. The card then shows what was heard and what will happen
 *   ("Reply to <title>", "Answer question", "New task in <project>" with project choices). Nothing is
 *   sent to an agent without a hold-to-confirm (the pa_ui_respond widget): voice.confirm, then
 *   voice.result. A status question gets voice.reply text instead, plus TTS through
 *   hal->audio_stream (never in quiet hours or with the sound off).
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pebble_app.h"
#include "pa_proto.h"
#include "pa_ui.h"
#include "pa_util.h"

#define V (g_pa.voice)

#define SPEAK_PAUSE_MS  650
#define SPEAK_WAIT_MS   5500
#define SPEAK_COLOR     0x79DCD1
#define REC_MIN_MS      350
#define REC_MAX_MS      30000
#define THINK_MS        15000
#define CARD_IDLE_MS    60000
#define SEND_MS         15000
#define DONE_MS         2500
#define ERR_MS          6000
#define REPLY_MS        20000
#define AUDIO_MAX_MS    25000

enum { MIC_HOME = 0, MIC_DETAIL = 1 };

/* ---- helpers ------------------------------------------------------------------------------- */

static bool can_send(void)
{
    return pa_model_live(&g_pa.model) && g_pa.hal->send;
}

static bool voice_ready(void)
{
    return g_pa.model.voice.enabled && g_pa.hal->mic_capture && can_send();
}

static bool send_end(bool cancel)
{
    char buf[PA_TX_BUF];
    size_t n = pa_proto_fmt_voice_end(buf, sizeof(buf), V.id, cancel);
    return n && can_send() && g_pa.hal->send(buf, n);
}

/* Long text (transcripts are up to 280 bytes; pa_label_set stops at 199). */
static void set_long(lv_obj_t *lbl, const char *prefix, const char *text, const char *suffix)
{
    char raw[PA_VTEXT_SZ + 8], buf[PA_VTEXT_SZ + 8];
    snprintf(raw, sizeof(raw), "%s%s%s", prefix, text, suffix);
    pa_text_for_font(buf, sizeof(buf), raw, lv_obj_get_style_text_font(lbl, 0));
    lv_label_set_text(lbl, buf);
    lv_obj_set_user_data(lbl, NULL); /* pa_label_set must not skip a later identical text */
}

/* A microphone drawn from primitives (the symbol font has none): capsule, U-shaped holder, stem. */
static lv_obj_t *mic_glyph(lv_obj_t *parent, int32_t s, uint32_t col)
{
    lv_obj_t *g = pa_box(parent);
    lv_obj_set_size(g, s, s);
    lv_color_t c = lv_color_hex(col);
    int32_t lw = LV_MAX(2, s / 14);
    lv_obj_t *cap = pa_box(g);
    lv_obj_set_size(cap, s * 34 / 100, s * 52 / 100);
    lv_obj_set_style_radius(cap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(cap, c, 0);
    lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, s * 4 / 100);
    lv_obj_t *u = lv_arc_create(g);
    lv_obj_remove_flag(u, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(u, LV_OBJ_FLAG_EVENT_BUBBLE);
    int32_t ud = s * 60 / 100;
    lv_obj_set_size(u, ud, ud);
    lv_obj_set_style_pad_all(u, 0, 0);
    lv_obj_set_style_bg_opa(u, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(u, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(u, lw, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(u, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(u, lw, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(u, c, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(u, true, LV_PART_INDICATOR);
    lv_arc_set_bg_angles(u, 0, 180);
    lv_arc_set_angles(u, 0, 180);
    lv_obj_align(u, LV_ALIGN_TOP_MID, 0, s * 18 / 100);
    lv_obj_t *stem = pa_box(g);
    lv_obj_set_size(stem, lw, s * 14 / 100);
    lv_obj_set_style_bg_color(stem, c, 0);
    lv_obj_set_style_bg_opa(stem, LV_OPA_COVER, 0);
    lv_obj_align(stem, LV_ALIGN_TOP_MID, 0, s * 78 / 100);
    lv_obj_t *base = pa_box(g);
    lv_obj_set_size(base, s * 30 / 100, lw);
    lv_obj_set_style_radius(base, lw, 0);
    lv_obj_set_style_bg_color(base, c, 0);
    lv_obj_set_style_bg_opa(base, LV_OPA_COVER, 0);
    lv_obj_align(base, LV_ALIGN_TOP_MID, 0, s * 92 / 100);
    return g;
}

static lv_obj_t *centred(lv_obj_t *parent, const lv_font_t *f, uint32_t col, int32_t w)
{
    lv_obj_t *l = pa_label(parent, f, col);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

/* ---- views ----------------------------------------------------------------------------------- */

static void show_root(bool rec)
{
    pa_show(V.rec, rec);
    pa_show(V.card, !rec);
    if (lv_obj_has_flag(V.root, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(V.root, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_move_foreground(V.root);
}

static void hide_root(void)
{
    pa_show(V.root, false);
}

static void set_state(uint8_t st)
{
    V.state = st;
    V.t0 = pa_ms();
}

static void style_zone(bool cancel)
{
    uint32_t col = cancel ? PA_C_TEXT3 : 0x147D78;
    pa_bg_color(V.disc, lv_color_mix(lv_color_hex(col), lv_color_black(), cancel ? 90 : 200), 0);
    lv_obj_set_style_arc_color(V.vu, lv_color_hex(cancel ? PA_C_TEXT3 : SPEAK_COLOR), LV_PART_INDICATOR);
    pa_show(V.icon, !cancel);
    pa_show(V.x_icon, cancel);
    pa_label_set(V.hint, cancel ? "Release to cancel" :
                 V.hands_free ? "Pause or press again to finish\nTap the mic to cancel" :
                 V.ptt_hw ? "Release to send" : "Release to send\nSlide away to cancel");
    pa_text_color(V.hint, lv_color_hex(cancel ? PA_C_ERR : PA_C_TEXT3), 0);
}

static void chip(const char *text, uint32_t col)
{
    pa_show(V.chip, true);
    pa_label_set(V.chip_lbl, text);
    pa_text_color(V.chip_lbl, lv_color_hex(col), 0);
    pa_bg_color(V.chip, lv_color_mix(lv_color_hex(col), lv_color_black(), 60), 0);
}

static void card_reset(void)
{
    pa_show(V.target, false);
    pa_show(V.quote, false);
    pa_show(V.reply, false);
    pa_show(V.projs, false);
    pa_show(V.resp.root, false);
    V.resp.custom_shown = false;
    V.resp.hold = -1;
}

static void close_label(bool cancel)
{
    pa_label_set(V.close, cancel ? "Cancel" : "Close");
    pa_show(V.close, true);
}

static void show_error(const char *msg)
{
    show_root(false);
    card_reset();
    chip("VOICE", PA_C_ERR);
    pa_resp_ui_message(&V.resp, false, false, msg);
    close_label(false);
    set_state(PA_V_ERR);
}

static void show_thinking(void)
{
    show_root(false);
    card_reset();
    chip("LISTENING", PA_C_RUN);
    pa_resp_ui_message(&V.resp, true, true, "Transcribing...");
    close_label(true);
    set_state(PA_V_THINK);
}

static void target_text(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    char b[PA_TITLE_SZ + PA_PROJECT_SZ + 24] = "";
    const char *title = v->target_title[0] ? v->target_title : V.ctx_title;
    switch (V.intent) {
    case PA_VI_REPLY:
        snprintf(b, sizeof(b), "Reply to %s", title[0] ? title : "the task");
        break;
    case PA_VI_ANSWER:
        snprintf(b, sizeof(b), "Answer question%s%s", title[0] ? PA_SEP : "", title);
        break;
    case PA_VI_NEW:
        if (V.proj_sel >= 0 && V.proj_sel < v->n_projects) {
            snprintf(b, sizeof(b), "New task in %s", v->projects[V.proj_sel].name);
        } else {
            snprintf(b, sizeof(b), "New task");
        }
        break;
    default:
        break;
    }
    pa_label_set(V.target, b);
    pa_show(V.target, b[0] != 0);
}

static void style_projects(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    for (int i = 0; i < PA_VOICE_PROJECTS; i++) {
        bool on = V.intent == PA_VI_NEW && i < v->n_projects;
        pa_show(V.proj[i], on);
        if (!on) {
            continue;
        }
        bool sel = i == V.proj_sel;
        pa_label_set(lv_obj_get_child(V.proj[i], 0), v->projects[i].name);
        lv_color_t bc = lv_color_hex(sel ? PA_C_RUN : PA_C_SURFACE2);
        if (!lv_color_eq(lv_obj_get_style_border_color(V.proj[i], 0), bc)) {
            lv_obj_set_style_border_color(V.proj[i], bc, 0);
        }
        pa_bg_color(V.proj[i], sel ? lv_color_mix(lv_color_hex(PA_C_RUN), lv_color_black(), 60)
                                   : lv_color_hex(PA_C_SURFACE2), 0);
        pa_text_color(lv_obj_get_child(V.proj[i], 0), lv_color_hex(sel ? PA_C_TEXT : PA_C_TEXT2), 0);
    }
    pa_show(V.projs, V.intent == PA_VI_NEW && v->n_projects > 0);
}

static void quote_lines(int lines)
{
    const lv_font_t *f = lv_obj_get_style_text_font(V.quote_lbl, 0);
    lv_obj_set_height(V.quote_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(V.quote_lbl, lv_font_get_line_height(f) * lines, 0);
}

/* "debrief" -> "DEBRIEF", "checkin" -> "CHECK-IN"; with a draft kind: "DEBRIEF · REPLY". */
static void mode_label(char *buf, size_t n, const char *mode, const char *kind)
{
    char up[12];
    size_t i = 0;
    for (; mode[i] && i < sizeof(up) - 1; i++) {
        up[i] = (char)(mode[i] >= 'a' && mode[i] <= 'z' ? mode[i] - 32 : mode[i]);
    }
    up[i] = 0;
    const char *shown = strcmp(up, "CHECKIN") == 0 ? "CHECK-IN" : strcmp(up, "CATCHUP") == 0 ? "CATCH-UP" : up;
    if (kind) {
        snprintf(buf, n, "%s" PA_SEP "%s", shown, kind);
    } else {
        snprintf(buf, n, "%s", shown);
    }
}

static void show_transcript(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    show_root(false);
    card_reset();
    V.intent = v->intent;
    static const char *const names[] = {"YOU SAID", "REPLY", "ANSWER", "STATUS", "NEW TASK"};
    static const uint32_t cols[] = {PA_C_TEXT2, PA_C_RUN, PA_C_ATT, 0x2DD4BF, PA_C_OK};
    unsigned ii = (unsigned)V.intent < 5 ? (unsigned)V.intent : 0;
    char mchip[24];
    if (v->mode[0]) { /* PoC conversation: the mode, with the draft's kind for confirm cards */
        mode_label(mchip, sizeof(mchip), v->mode, V.intent == PA_VI_STATUS ? NULL : names[ii]);
        chip(mchip, cols[ii]);
    } else {
        chip(names[ii], cols[ii]);
    }
    set_long(V.quote_lbl, "\"", v->text[0] ? v->text : "...", "\"");
    bool picks = V.intent == PA_VI_NEW && v->n_projects > 1;
    quote_lines(picks ? (g_pa.L.round ? 2 : 1) : V.intent == PA_VI_STATUS ? 2 : g_pa.L.round ? 4 : 3);
    if (picks && !g_pa.L.round) {
        pa_show(V.chip, false); /* 240 px: the target line says "New task in ..." already */
    }
    pa_show(V.quote, true);
    V.proj_sel = (int8_t)(v->n_projects > 0 ? 0 : -1);
    target_text();
    style_projects();
    if (V.intent == PA_VI_STATUS || v->n_actions == 0) {
        pa_resp_ui_message(&V.resp, true, true, "Checking...");
        close_label(false);
        set_state(PA_V_REPLY_WAIT);
        return;
    }
    const char *labels[PA_VOICE_ACTIONS], *icons[PA_VOICE_ACTIONS];
    uint32_t colors[PA_VOICE_ACTIONS];
    static const char *const nums[] = {"1", "2", "3", "4"};
    for (int i = 0; i < v->n_actions; i++) {
        const pa_option_t *a = &v->actions_v[i];
        labels[i] = a->label;
        bool no = strstr(a->id, "cancel") || strstr(a->id, "discard") || strstr(a->id, "decline") ||
                  strstr(a->id, "deny") || strstr(a->id, "reject");
        icons[i] = no ? LV_SYMBOL_CLOSE : i == 0 ? LV_SYMBOL_OK : nums[i];
        colors[i] = no ? PA_C_ERR : i == 0 ? PA_C_OK : PA_C_RUN;
    }
    pa_resp_ui_custom(&V.resp, v->n_actions, labels, icons, colors);
    close_label(true);
    set_state(PA_V_CARD);
}

static void show_reply(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    show_root(false);
    pa_show(V.resp.root, false);
    pa_show(V.projs, false);
    pa_show(V.target, false);
    char mchip[24], label[32];
    mode_label(mchip, sizeof(mchip), v->mode[0] ? v->mode : "status", NULL);
    snprintf(label, sizeof(label), "%s%s", V.audio_on ? LV_SYMBOL_VOLUME_MAX "  " : "", mchip);
    chip(label, 0x2DD4BF);
    set_long(V.reply, "", v->text, "");
    pa_show(V.reply, true);
    close_label(false);
    set_state(PA_V_REPLY);
}

/* ---- session --------------------------------------------------------------------------------- */

static void audio_stop(bool drop)
{
    if (V.audio_on && g_pa.hal->audio_stream) {
        g_pa.hal->audio_stream(false, drop ? 1 : 0);
    }
    V.audio_on = false;
}

/* user: closed by the user (an unanswered session is cancelled at the bridge). */
static void close_ui(bool user)
{
    if (V.state == PA_V_REC) {
        g_pa.hal->mic_capture(false);
        send_end(true);
    } else if (user && (V.state == PA_V_THINK || V.state == PA_V_CARD || V.state == PA_V_REPLY_WAIT)) {
        send_end(true);
    }
    audio_stop(true);
    V.state = PA_V_IDLE;
    hide_root();
    pa_ui_refresh_chrome();
}

void pa_voice_cancel(void)
{
    if (V.state != PA_V_IDLE) {
        close_ui(true);
    }
}

/* The detail task the mic is for, or NULL on Home. */
static const pa_task_t *detail_task(void)
{
    if (!g_pa.detail.open) {
        return NULL;
    }
    int i = pa_model_task_index(&g_pa.model, g_pa.detail.task_id);
    return i >= 0 ? &g_pa.model.tasks[i] : NULL;
}

static bool rec_start(bool hw)
{
    if (V.state == PA_V_REC || !voice_ready()) {
        return false;
    }
    if (V.state != PA_V_IDLE) {
        close_ui(true);
    }
    /* A notification can obscure a different task. Never dictate into that hidden thread. */
    const pa_task_t *t = g_pa.ov.shown ? NULL : detail_task();
    V.seq++;
    snprintf(V.id, sizeof(V.id), "v_%u", (unsigned)V.seq);
    snprintf(V.task, sizeof(V.task), "%s", t ? t->id : "");
    snprintf(V.ctx_title, sizeof(V.ctx_title), "%s", t ? t->title : "");
    char buf[PA_TX_BUF];
    size_t n = pa_proto_fmt_voice_start(buf, sizeof(buf), V.id, PA_VI_NONE, t ? t->id : NULL);
    if (!n || !g_pa.hal->send(buf, n)) {
        show_error("Not connected");
        return false;
    }
    if (!g_pa.hal->mic_capture(true)) {
        send_end(true);
        show_error("Microphone unavailable");
        return false;
    }
    V.ptt_hw = hw;
    V.hands_free = false;
    V.cancel_zone = false;
    V.level = 0;
    V.secs = -1;
    lv_arc_set_value(V.vu, 0);
    lv_obj_set_style_opa(V.halo, LV_OPA_TRANSP, 0);
    char ctx[PA_TITLE_SZ + 16];
    snprintf(ctx, sizeof(ctx), "%s%s", t ? "Reply to " : "", t ? t->title : "Ask, or start a new task");
    pa_label_set(V.ctx, ctx);
    style_zone(false);
    pa_label_set(V.timer, "0:00");
    show_root(true);
    set_state(PA_V_REC);
    V.rec_t0 = V.t0;
    pa_ui_wake();
    pa_haptic(20);
    return true;
}

static void rec_finish(bool cancel)
{
    if (V.state != PA_V_REC) {
        return;
    }
    g_pa.hal->mic_capture(false); /* returns once the last PCM frame is queued */
    uint32_t dt = pa_ms() - V.rec_t0;
    if (cancel || dt < REC_MIN_MS) {
        send_end(true);
        V.state = PA_V_IDLE;
        if (cancel) {
            hide_root();
        } else {
            show_error("Hold to talk");
        }
        pa_haptic(10);
        return;
    }
    if (!send_end(false)) {
        show_error("Not connected");
        return;
    }
    pa_haptic(20);
    show_thinking();
}

static void on_confirm(int option)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    if (V.state != PA_V_CARD || option < 0 || option >= v->n_actions) {
        return;
    }
    const char *proj = V.intent == PA_VI_NEW && V.proj_sel >= 0 ? v->projects[V.proj_sel].id : NULL;
    if (V.intent == PA_VI_NEW && v->n_projects && !proj) {
        return;
    }
    char buf[PA_TX_BUF];
    size_t n = pa_proto_fmt_voice_confirm(buf, sizeof(buf), V.id, v->actions_v[option].id, proj, v->offer);
    if (!n || !can_send() || !g_pa.hal->send(buf, n)) {
        pa_resp_ui_message(&V.resp, false, false, "Not connected");
        set_state(PA_V_ERR);
        close_label(false);
        return;
    }
    pa_show(V.projs, false);
    pa_resp_ui_message(&V.resp, true, true, "Sending...");
    pa_show(V.close, false);
    set_state(PA_V_SENDING);
}

/* ---- events ---------------------------------------------------------------------------------- */

static void mic_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = {0, 0};
    if (in) {
        lv_indev_get_point(in, &p);
    }
    if (code == LV_EVENT_PRESSED) {
        pa_ui_wake();
        if (rec_start(false)) {
            V.p0 = p;
        }
    } else if (code == LV_EVENT_PRESSING) {
        if (V.state != PA_V_REC || V.ptt_hw) {
            return;
        }
        int32_t dx = p.x - V.p0.x, dy = p.y - V.p0.y;
        int32_t lim = g_pa.L.round ? 110 : 70;
        bool zone = dx * dx + dy * dy > lim * lim;
        if (zone != V.cancel_zone) {
            V.cancel_zone = zone;
            style_zone(zone);
            pa_haptic(10);
        }
        lv_display_trigger_activity(g_pa.disp);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (V.state == PA_V_REC && !V.ptt_hw) {
            rec_finish(V.cancel_zone || code == LV_EVENT_PRESS_LOST);
        }
    }
}

static void close_event(lv_event_t *e)
{
    (void)e;
    if (V.state != PA_V_REC && V.state != PA_V_SENDING) {
        close_ui(true);
    }
}

static void card_tap(lv_event_t *e)
{
    (void)e;
    if (V.state == PA_V_REPLY || V.state == PA_V_DONE || V.state == PA_V_ERR) {
        close_ui(true); /* nothing to decide: a tap anywhere closes */
    }
}

static void proj_event(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (V.state == PA_V_CARD && i < g_pa.model.voice.n_projects) {
        V.proj_sel = (int8_t)i;
        style_projects();
        target_text();
    }
}

/* ---- create ---------------------------------------------------------------------------------- */

static lv_obj_t *mic_button(lv_obj_t *parent, int32_t w, int32_t h)
{
    lv_obj_t *b = pa_circle(parent, h, lv_color_hex(0x102525));
    lv_obj_set_width(b, w);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0x284C4A), 0);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    /* A hold must stay a hold: no tap-to-go-back, no swipe or scroll chaining. */
    lv_obj_remove_flag(b, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR |
                              LV_OBJ_FLAG_SCROLL_CHAIN_VER | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(b, mic_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, mic_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(b, mic_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(b, mic_event, LV_EVENT_PRESS_LOST, NULL);
    const int heights[] = {6, 14, 20, 11, 6};
    for (int i = 0; i < 5; i++) {
        lv_obj_t *bar = pa_circle(b, 3, lv_color_hex(SPEAK_COLOR));
        lv_obj_set_height(bar, heights[i]);
        lv_obj_align(bar, LV_ALIGN_CENTER, i * 5 - 10 - (w > h ? 56 : 0), 0);
    }
    if (w > h) {
        lv_obj_t *label = pa_label(b, g_pa.L.f_small, 0xBCE7E3);
        pa_label_set(label, "Hold to speak");
        lv_obj_align(label, LV_ALIGN_CENTER, 16, 0);
    }
    lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    return b;
}

void pa_voice_attach_home(lv_obj_t *tile)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t m = LV_MIN(L->w, L->h);
    if (L->round) {
        V.mic[MIC_HOME] = mic_button(tile, 166, 44);
        lv_obj_align(V.mic[MIC_HOME], LV_ALIGN_TOP_MID, 0, m * 380 / 466);
    } else {
        int32_t d = 38;
        V.mic[MIC_HOME] = mic_button(tile, d, d);
        lv_obj_set_pos(V.mic[MIC_HOME], L->w - d - 8, L->hdr_h + 8);
    }
}

/* In the detail body's column, right above the subagents: it is part of the centred main block,
 * so it never covers the request or the answer buttons. */
void pa_voice_attach_detail(lv_obj_t *root)
{
    const pa_layout_t *L = &g_pa.L;
    pa_detail_t *d = &g_pa.detail;
    (void)root;
    V.mic[MIC_DETAIL] = mic_button(d->body, 166, L->round ? 44 : 38);
    lv_obj_move_to_index(V.mic[MIC_DETAIL], lv_obj_get_index(d->kids_hdr));
    lv_obj_set_style_margin_top(V.mic[MIC_DETAIL], L->round ? 6 : 2, 0);
}

static void cancel_recording(lv_event_t *e)
{
    (void)e;
    if (V.state == PA_V_REC && V.hands_free) {
        rec_finish(true);
    }
}

static void create_rec(void)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t m = LV_MIN(L->w, L->h);
    V.rec = pa_box(V.root);
    lv_obj_set_size(V.rec, L->w, L->h);
    int32_t cy = L->round ? L->h * 245 / 466 : L->h * 128 / 240;
    int32_t dd = L->round ? m * 150 / 466 : 92;
    int32_t vd = dd + (L->round ? 44 : 26);
    int32_t hd = vd + (L->round ? 40 : 22);

    V.halo = pa_circle(V.rec, hd, lv_color_hex(SPEAK_COLOR));
    lv_obj_set_pos(V.halo, L->cx - hd / 2, cy - hd / 2);
    lv_obj_set_style_opa(V.halo, LV_OPA_TRANSP, 0);

    V.vu = lv_arc_create(V.rec);
    lv_obj_remove_flag(V.vu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(V.vu, vd, vd);
    lv_obj_set_pos(V.vu, L->cx - vd / 2, cy - vd / 2);
    lv_obj_set_style_pad_all(V.vu, 0, 0);
    lv_obj_set_style_bg_opa(V.vu, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(V.vu, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(V.vu, L->round ? 10 : 6, LV_PART_MAIN);
    lv_obj_set_style_arc_width(V.vu, L->round ? 10 : 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(V.vu, lv_color_hex(PA_C_TRACK), LV_PART_MAIN);
    lv_arc_set_bg_angles(V.vu, 0, 360);
    lv_arc_set_rotation(V.vu, 270);
    lv_arc_set_range(V.vu, 0, 100);
    lv_arc_set_value(V.vu, 0);

    V.disc = pa_circle(V.rec, dd, lv_color_hex(PA_C_ERR));
    lv_obj_set_pos(V.disc, L->cx - dd / 2, cy - dd / 2);
    lv_obj_add_flag(V.disc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(V.disc, cancel_recording, LV_EVENT_CLICKED, NULL);
    V.icon = mic_glyph(V.disc, dd * 50 / 100, PA_C_TEXT);
    lv_obj_center(V.icon);
    V.x_icon = pa_label(V.disc, L->f_huge, PA_C_TEXT);
    pa_label_set(V.x_icon, LV_SYMBOL_CLOSE);
    lv_obj_center(V.x_icon);
    lv_obj_add_flag(V.x_icon, LV_OBJ_FLAG_HIDDEN);

    int32_t tw = L->round ? m * 300 / 466 : L->w - 24;
    V.timer = centred(V.rec, L->round ? L->f_head : L->f_body, PA_C_TEXT, tw);
    lv_obj_align(V.timer, LV_ALIGN_TOP_MID, 0, L->round ? L->h * 52 / 466 : 6);
    V.ctx = centred(V.rec, L->round ? L->f_small : L->f_tiny, PA_C_TEXT2, tw);
    pa_label_oneline(V.ctx, tw);
    lv_obj_align(V.ctx, LV_ALIGN_TOP_MID, 0, L->round ? L->h * 92 / 466 : 30);
    V.hint = centred(V.rec, L->f_tiny, PA_C_TEXT3, tw);
    lv_obj_align(V.hint, LV_ALIGN_TOP_MID, 0, L->round ? L->h * 372 / 466 : cy + vd / 2 + 4);
}

static void create_card(void)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t m = LV_MIN(L->w, L->h);
    int32_t tw = L->round ? m * 320 / 466 : L->w - 24;
    V.card = pa_box(V.root);
    lv_obj_set_size(V.card, L->w, L->h);
    lv_obj_add_flag(V.card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(V.card, card_tap, LV_EVENT_SHORT_CLICKED, NULL);

    lv_obj_t *col = pa_box(V.card);
    lv_obj_set_size(col, tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, L->round ? 8 : 4, 0);
    lv_obj_align(col, LV_ALIGN_CENTER, 0, 0);

    V.chip = pa_box(col);
    lv_obj_set_size(V.chip, LV_SIZE_CONTENT, L->round ? 28 : 20);
    lv_obj_set_style_radius(V.chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(V.chip, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(V.chip, L->round ? 12 : 8, 0);
    V.chip_lbl = pa_label(V.chip, L->f_tiny, PA_C_TEXT);
    lv_obj_set_style_text_letter_space(V.chip_lbl, 1, 0);
    lv_obj_center(V.chip_lbl);

    V.target = centred(col, L->round ? L->f_body : L->f_small, PA_C_TEXT, tw);
    pa_label_oneline(V.target, tw);

    V.quote = pa_box(col);
    lv_obj_set_size(V.quote, tw, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(V.quote, L->round ? 16 : 10, 0);
    pa_bg_color(V.quote, lv_color_hex(PA_C_SURFACE2), 0);
    lv_obj_set_style_bg_opa(V.quote, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(V.quote, L->round ? 10 : 6, 0);
    V.quote_lbl = centred(V.quote, L->f_small, PA_C_TEXT, tw - (L->round ? 20 : 12));
    lv_label_set_long_mode(V.quote_lbl, LV_LABEL_LONG_MODE_DOTS);

    V.reply = centred(col, L->round ? L->f_body : L->f_small, PA_C_TEXT, tw);
    lv_label_set_long_mode(V.reply, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(V.reply, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(V.reply, lv_font_get_line_height(L->round ? L->f_body : L->f_small) * (L->round ? 6 : 4), 0);

    V.projs = pa_box(col);
    lv_obj_set_size(V.projs, tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(V.projs, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(V.projs, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(V.projs, 6, 0);
    lv_obj_set_style_pad_row(V.projs, 6, 0);
    for (int i = 0; i < PA_VOICE_PROJECTS; i++) {
        lv_obj_t *p = pa_box(V.projs);
        V.proj[i] = p;
        lv_obj_set_size(p, LV_SIZE_CONTENT, L->round ? 32 : 22);
        lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(p, 2, 0);
        lv_obj_set_style_pad_hor(p, L->round ? 12 : 8, 0);
        lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(p, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_set_ext_click_area(p, 4);
        lv_obj_add_event_cb(p, proj_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = pa_label(p, L->round ? L->f_small : L->f_tiny, PA_C_TEXT2);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_max_width(l, tw * 45 / 100, 0);
        lv_obj_set_width(l, LV_SIZE_CONTENT);
        lv_obj_center(l);
    }

    pa_resp_ui_create(&V.resp, col, tw, true);
    V.resp.on_fire = on_confirm;
    V.resp.hold_ms = PEBBLE_CFG_VOICE_HOLD_MS;

    V.close = pa_label(col, L->f_small, PA_C_TEXT2);
    lv_obj_set_style_pad_all(V.close, L->round ? 8 : 4, 0); /* a bigger tap target */
    lv_obj_add_flag(V.close, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(V.close, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(V.close, close_event, LV_EVENT_CLICKED, NULL);
}

void pa_voice_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    V.root = pa_box(lv_layer_top());
    lv_obj_set_size(V.root, L->w, L->h);
    lv_obj_set_style_bg_color(V.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(V.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(V.root, LV_OBJ_FLAG_CLICKABLE); /* swallow touches */
    lv_obj_remove_flag(V.root, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    create_rec();
    create_card();
    lv_obj_add_flag(V.root, LV_OBJ_FLAG_HIDDEN);
}

/* ---- refresh, timers ------------------------------------------------------------------------- */

bool pa_voice_can_answer(const pa_task_t *t)
{
    return t && t->req_kind == PA_REQ_QUESTION && voice_ready() &&
           (g_pa.model.voice.actions & PA_VI_BIT(PA_VI_ANSWER));
}

static void mics_refresh(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    bool ok = voice_ready();
    bool home = ok && (v->actions & (PA_VI_BIT(PA_VI_STATUS) | PA_VI_BIT(PA_VI_NEW)));
    const pa_task_t *t = detail_task();
    bool answers = t && !lv_obj_has_flag(g_pa.detail.resp.root, LV_OBJ_FLAG_HIDDEN);
    bool det = ok && t && !answers && (pa_voice_can_answer(t) ||
               (t->req_kind == PA_REQ_NONE && (v->actions & PA_VI_BIT(PA_VI_REPLY))));
    if (V.mic[MIC_HOME]) {
        bool hidden = lv_obj_has_flag(V.mic[MIC_HOME], LV_OBJ_FLAG_HIDDEN);
        if (hidden == home && g_pa.L.round) {
            const pa_layout_t *l = &g_pa.L;
            lv_obj_set_y(g_pa.home.sub, home ? l->h * 324 / 466 : l->sub_y);
            lv_obj_set_y(g_pa.home.third, home ? l->h * 352 / 466 : l->third_y);
        }
        pa_show(V.mic[MIC_HOME], home);
    }
    if (V.mic[MIC_DETAIL] && det == lv_obj_has_flag(V.mic[MIC_DETAIL], LV_OBJ_FLAG_HIDDEN)) {
        pa_show(V.mic[MIC_DETAIL], det);
        g_pa.detail.centred = false; /* the main block changed height: re-centre it */
        pa_detail_refresh();
    }
}

static void on_frames(void)
{
    const pa_voice_rx_t *v = &g_pa.model.voice;
    if (v->count != V.seen) {
        V.seen = v->count;
        bool ours = V.id[0] && strcmp(v->id, V.id) == 0;
        if (ours && v->last == PA_VF_TRANSCRIPT && (V.state == PA_V_THINK || V.state == PA_V_REC)) {
            if (V.state == PA_V_REC) {
                g_pa.hal->mic_capture(false);
            }
            show_transcript();
        } else if (ours && v->last == PA_VF_REPLY && V.state != PA_V_IDLE && V.state != PA_V_REC) {
            show_reply();
        } else if (ours && v->last == PA_VF_RESULT && !v->ok &&
                   (V.state == PA_V_REC || V.state == PA_V_THINK || V.state == PA_V_REPLY_WAIT)) {
            if (V.state == PA_V_REC) {
                g_pa.hal->mic_capture(false);
            }
            show_error(v->error[0] ? v->error : "Failed");
        } else if (ours && v->last == PA_VF_RESULT && (V.state == PA_V_SENDING || V.state == PA_V_CARD)) {
            card_reset();
            pa_show(V.quote, true);
            if (v->ok) {
                pa_resp_ui_message(&V.resp, false, true, v->text[0] ? v->text : "Done");
                chip("SENT", PA_C_OK);
                set_state(PA_V_DONE);
                pa_haptic(30);
            } else {
                pa_resp_ui_message(&V.resp, false, false, v->error[0] ? v->error : v->text[0] ? v->text : "Failed");
                set_state(PA_V_ERR);
            }
            close_label(false);
        }
    }
    if (v->audio_count != V.audio_seen) {
        V.audio_seen = v->audio_count;
        const pa_settings_t *s = &g_pa.model.settings;
        if (v->audio_on) {
            /* TTS only when sound is allowed; quiet hours and sound off stay text-only. */
            bool allowed = g_pa.hal->audio_stream && !g_pa.quiet && s->sound && s->volume > 0 &&
                           V.state != PA_V_REC;
            if (allowed && !V.audio_on) {
                g_pa.hal->audio_stream(true, v->audio_rate);
                V.audio_on = true;
                V.audio_t0 = pa_ms();
                if (V.state == PA_V_REPLY) {
                    chip(LV_SYMBOL_VOLUME_MAX "  STATUS", 0x2DD4BF);
                }
            }
        } else if (V.audio_on) {
            audio_stop(false); /* the stream ended: play out what is buffered */
            V.t0 = pa_ms();    /* the reply stays a while after it was spoken */
            if (V.state == PA_V_REPLY) {
                chip("STATUS", 0x2DD4BF);
            }
        }
    }
}

void pa_voice_refresh(void)
{
    if (!V.root) {
        return;
    }
    if (V.state != PA_V_IDLE && g_pa.model.conn != PA_CONN_CONNECTED) {
        bool rec = V.state == PA_V_REC;
        if (rec) {
            g_pa.hal->mic_capture(false);
        }
        audio_stop(true);
        if (V.state != PA_V_DONE && V.state != PA_V_ERR) {
            V.state = PA_V_IDLE;
            show_error("Disconnected");
        }
    }
    on_frames();
    mics_refresh();
}

void pa_voice_tick(void)
{
    uint32_t dt = pa_ms() - V.t0;
    switch (V.state) {
    case PA_V_REC:
        if (pa_ms() - V.rec_t0 >= REC_MAX_MS) {
            rec_finish(false);
        }
        break;
    case PA_V_THINK:
    case PA_V_REPLY_WAIT:
        if (dt >= THINK_MS) {
            send_end(true);
            show_error("No answer from bridge");
        }
        break;
    case PA_V_CARD:
        if (dt >= CARD_IDLE_MS && V.resp.hold < 0) {
            close_ui(true);
        }
        break;
    case PA_V_SENDING:
        if (dt >= SEND_MS) {
            pa_resp_ui_message(&V.resp, false, false, "No answer from bridge");
            close_label(false);
            set_state(PA_V_ERR);
        }
        break;
    case PA_V_DONE:
        if (dt >= DONE_MS) {
            close_ui(false);
        }
        break;
    case PA_V_ERR:
        if (dt >= ERR_MS) {
            close_ui(false);
        }
        break;
    case PA_V_REPLY:
        if (!V.audio_on && dt >= REPLY_MS) {
            close_ui(false);
        }
        break;
    default:
        break;
    }
    if (V.audio_on && pa_ms() - V.audio_t0 >= AUDIO_MAX_MS) {
        audio_stop(false);
    }
}

/* Use the smoothed meter only for the tap mode. A held key always waits for release. */
static bool end_of_speech(uint32_t ms, uint8_t level)
{
    uint32_t age = ms - V.rec_t0;
    if (age < 160) {
        return false; /* codec start and switch noise */
    }
    V.noise = LV_MIN(V.noise, level);
    if (level >= LV_MAX(24, V.noise + 12)) {
        if (!V.loud_since) {
            V.loud_since = age;
        }
        if (age - V.loud_since >= 120) {
            V.heard = true;
        }
        V.last_loud = age;
    } else {
        V.loud_since = 0;
    }
    if (!V.heard && age >= SPEAK_WAIT_MS) {
        rec_finish(true);
        show_error("No speech heard");
        return true;
    }
    if (V.heard && age - V.last_loud >= SPEAK_PAUSE_MS) {
        rec_finish(false);
        return true;
    }
    return false;
}

void pa_voice_anim(uint32_t ms)
{
    if (V.state != PA_V_REC) {
        return;
    }
    uint8_t lvl = g_pa.hal->mic_level ? g_pa.hal->mic_level() : 0;
    lvl = lvl > 100 ? 100 : lvl;
    if (V.hands_free && end_of_speech(ms, lvl)) {
        return;
    }
    if (LV_ABS((int)lvl - (int)V.level) >= 3 || (lvl == 0 && V.level)) {
        V.level = lvl;
        lv_arc_set_value(V.vu, V.cancel_zone ? 0 : lvl);
        lv_obj_set_style_opa(V.halo, (lv_opa_t)(V.cancel_zone ? 0 : lvl * 70 / 100), 0);
    }
    int32_t secs = (int32_t)((ms - V.rec_t0) / 1000u);
    if (secs != V.secs) {
        V.secs = secs;
        char b[16];
        snprintf(b, sizeof(b), "%d:%02d", (int)(secs / 60), (int)(secs % 60));
        pa_label_set(V.timer, b);
        pa_text_color(V.timer, lv_color_hex(secs >= REC_MAX_MS / 1000 - 5 ? PA_C_ATT : PA_C_TEXT), 0);
    }
    lv_display_trigger_activity(g_pa.disp);
}

bool pa_voice_keeps_awake(void)
{
    return V.state != PA_V_IDLE;
}

bool pa_voice_covers(void)
{
    return V.root && !lv_obj_has_flag(V.root, LV_OBJ_FLAG_HIDDEN);
}

bool pebble_app_on_speak(void)
{
    if (V.state == PA_V_REC) {
        rec_finish(!V.hands_free || pa_ms() - V.rec_t0 < REC_MIN_MS);
        return true;
    }
    if (!voice_ready()) {
        return false;
    }
    if (V.state == PA_V_SENDING || V.state == PA_V_CARD || pa_prov_covers()) {
        return true;
    }
    if (pebble_app_on_ptt(true)) {
        V.hands_free = true;
        V.heard = false;
        V.loud_since = V.last_loud = 0;
        V.noise = 36;
        style_zone(false);
    }
    return true;
}

bool pa_voice_ptt(bool pressed)
{
    if (pressed) {
        return rec_start(true);
    }
    if (V.state == PA_V_REC && V.ptt_hw && !V.hands_free) {
        rec_finish(false);
    }
    return true;
}
