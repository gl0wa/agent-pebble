/*
 * Wi-Fi setup over Bluetooth (docs/provisioning.md, "BLE provisioning").
 *
 * 1. Starting it: a 3 s long-press on Home's status area (round: the clock / hosts line at the top;
 *    rect: the header's host status), or anywhere on Home while it says "No Wi-Fi". A ring at the
 *    finger fills during the hold; moving more than a few px, lifting or a swipe cancels. It then
 *    opens a confirm sheet whose only action is a hold-to-confirm button (pa_ui_respond, 1.2 s);
 *    that calls hal->start_provisioning(). Without that hook the gesture does nothing at all.
 * 2. While the firmware reports PEBBLE_CONN_PROVISIONING (detail "<adv name> <PIN>"): a full screen
 *    with a QR code for the Espressif "ESP BLE Provisioning" app, the PIN in large digits, the
 *    device name, a one-line how-to and a 10-minute countdown. The screen stays on meanwhile.
 *
 * Cost: the QR is an LVGL I1 canvas (1 bit/px, ~4 KB at 180 px) rendered once per session; the only
 * per-second change is the countdown label.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"
#include "pa_util.h"

#define P (g_pa.prov)

#define LONG_PRESS_MS   3000
#define LP_FEEDBACK_MS  500  /* the ring appears after this, so ordinary taps never show it */
#define LP_SLOP_PX      18
#define SHEET_IDLE_MS   30000
#define SHEET_START_MS  20000
#define PROV_SESSION_S  600  /* firmware stops BLE provisioning after 10 minutes */

/* ---- provisioning screen ------------------------------------------------------------------- */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *f, uint32_t col, int32_t w, lv_text_align_t al)
{
    lv_obj_t *l = pa_label(parent, f, col);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, al, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

static void create_screen(void)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t y0 = L->round ? 0 : L->hdr_h;
    P.root = pa_box(lv_layer_top());
    lv_obj_set_size(P.root, L->w, L->h - y0);
    lv_obj_set_pos(P.root, 0, y0);
    lv_obj_set_style_bg_color(P.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(P.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(P.root, LV_OBJ_FLAG_CLICKABLE); /* swallow touches */
    lv_obj_remove_flag(P.root, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);

    int32_t qs = L->round ? L->h * 180 / 466 : 136; /* QR canvas incl. its quiet zone */
    P.qr_box = pa_box(P.root);
    lv_obj_set_size(P.qr_box, qs + 8, qs + 8);
    lv_obj_set_style_radius(P.qr_box, L->round ? 14 : 10, 0);
    lv_obj_set_style_bg_color(P.qr_box, lv_color_hex(PA_C_QR_LIGHT), 0);
    lv_obj_set_style_bg_opa(P.qr_box, LV_OPA_COVER, 0);
    P.qr = lv_qrcode_create(P.qr_box);
    P.payload[0] = 0; /* a fresh QR canvas holds no code yet: never skip the first update */
    lv_qrcode_set_size(P.qr, qs);
    lv_qrcode_set_dark_color(P.qr, lv_color_black());
    lv_qrcode_set_light_color(P.qr, lv_color_hex(PA_C_QR_LIGHT));
    lv_qrcode_set_quiet_zone(P.qr, true);
    lv_obj_center(P.qr);
    P.noqr = pa_label(P.qr_box, L->f_small, 0x333333);
    lv_obj_center(P.noqr);
    pa_label_set(P.noqr, "No PIN yet");

    int32_t cw = L->round ? L->w * 300 / 466 : L->w - qs - 8 - 26;
    lv_obj_t *col = pa_box(P.root);
    lv_obj_set_size(col, cw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_text_align_t al = L->round ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT;
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, L->round ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START,
                          L->round ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, L->round ? 2 : 3, 0);

    P.title = pa_label(L->round ? P.root : col, L->f_tiny, PA_C_TEXT2);
    lv_obj_set_style_text_letter_space(P.title, L->round ? 2 : 1, 0);
    pa_label_set(P.title, LV_SYMBOL_BLUETOOTH "  WI-FI SETUP");

    lv_obj_t *pin_row = pa_box(col);
    lv_obj_set_size(pin_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    /* round: "PIN 123 456" on one line; rect: the caption above (the column is narrow) */
    lv_obj_set_flex_flow(pin_row, L->round ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(pin_row, LV_FLEX_ALIGN_START, L->round ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          L->round ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(pin_row, 8, 0);
    P.pin_cap = pa_label(pin_row, L->f_tiny, PA_C_TEXT3);
    lv_obj_set_style_pad_bottom(P.pin_cap, L->round ? 9 : 0, 0);
    pa_label_set(P.pin_cap, "PIN");
    P.pin = pa_label(pin_row, L->f_huge, PA_C_TEXT);
    lv_obj_set_style_text_letter_space(P.pin, L->round ? 2 : 1, 0);

    P.name = label(col, L->round ? L->f_small : L->f_tiny, PA_C_RUN, cw, al);
    lv_label_set_long_mode(P.name, LV_LABEL_LONG_MODE_DOTS);
    P.howto = label(col, L->f_tiny, PA_C_TEXT2, cw, al);
    lv_obj_set_style_margin_top(P.howto, L->round ? 4 : 6, 0);
    pa_label_set(P.howto, "Open ESP BLE Provisioning app " LV_SYMBOL_RIGHT " scan");
    P.left = label(col, L->f_tiny, PA_C_TEXT3, cw, al);
    lv_obj_set_style_margin_top(P.left, L->round ? 2 : 6, 0);

    if (L->round) {
        lv_obj_align(P.title, LV_ALIGN_TOP_MID, 0, L->h * 50 / 466);
        lv_obj_align(P.qr_box, LV_ALIGN_TOP_MID, 0, L->h * 74 / 466);
        lv_obj_align(col, LV_ALIGN_TOP_MID, 0, L->h * 74 / 466 + qs + 8 + 4);
    } else {
        lv_obj_align(P.qr_box, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_align(col, LV_ALIGN_LEFT_MID, qs + 8 + 22, 0);
    }
    lv_obj_add_flag(P.root, LV_OBJ_FLAG_HIDDEN);
}

/* "PROV_pebble-a1b2 123456" -> name, PIN (the PIN is the last word, digits only). */
static void parse_detail(const char *d, char *name, size_t nn, char *pin, size_t pn)
{
    name[0] = pin[0] = 0;
    const char *sp = strrchr(d, ' ');
    if (sp && sp[1]) {
        bool digits = true;
        for (const char *c = sp + 1; *c; c++) {
            digits = digits && *c >= '0' && *c <= '9';
        }
        if (digits && strlen(sp + 1) < pn) {
            snprintf(pin, pn, "%s", sp + 1);
            size_t l = (size_t)(sp - d) < nn - 1 ? (size_t)(sp - d) : nn - 1;
            memcpy(name, d, l);
            name[l] = 0;
            return;
        }
    }
    pa_strlcpy_utf8(name, d, nn);
}

static void countdown(void)
{
    int32_t left = PROV_SESSION_S - (int32_t)((pa_ms() - P.t0) / 1000u);
    char b[32];
    if (left > 0) {
        snprintf(b, sizeof(b), "%d:%02d left", (int)(left / 60), (int)(left % 60));
    } else {
        snprintf(b, sizeof(b), "Setup is ending");
    }
    pa_label_set(P.left, b);
}

static void show_screen(void)
{
    const pa_model_t *m = &g_pa.model;
    char name[40], pin[12];
    parse_detail(m->conn_detail, name, sizeof(name), pin, sizeof(pin));
    if (!P.shown) {
        P.shown = true;
        P.t0 = pa_ms();
        lv_obj_remove_flag(P.root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(P.root);
    }
    char nm[48];
    snprintf(nm, sizeof(nm), "%s", name[0] ? name : "PROV_pebble");
    pa_label_set(P.name, nm);
    /* Group the PIN for reading aloud / typing: 123 456. */
    char pp[16] = "------";
    size_t pl = strlen(pin);
    if (pl == 6) {
        snprintf(pp, sizeof(pp), "%.3s %.3s", pin, pin + 3);
    } else if (pl) {
        snprintf(pp, sizeof(pp), "%s", pin);
    }
    pa_label_set(P.pin, pp);

    /* The ESP BLE Provisioning app's QR format. */
    char en[sizeof(name) * 2], payload[sizeof(P.payload)];
    pa_json_escape(en, sizeof(en), name);
    payload[0] = 0;
    if (pin[0] && name[0]) {
        snprintf(payload, sizeof(payload), "{\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}", en,
                 pin);
    }
    if (strcmp(payload, P.payload) != 0) {
        snprintf(P.payload, sizeof(P.payload), "%s", payload);
        bool ok = payload[0] && lv_qrcode_update(P.qr, payload, (uint32_t)strlen(payload)) == LV_RESULT_OK;
        pa_show(P.qr, ok);
        pa_show(P.noqr, !ok);
        if (!ok) {
            P.payload[0] = 0;
        }
    }
    countdown();
}

/* ---- long-press detector + confirm sheet ---------------------------------------------------- */

static void sheet_close(void)
{
    P.sheet_state = PA_PROV_SHEET_NONE;
    pa_show(P.sheet, false);
}

static void on_start(int option)
{
    (void)option;
    P.sheet_state = PA_PROV_SHEET_STARTING;
    P.sheet_t0 = pa_ms();
    pa_resp_ui_message(&P.sheet_resp, true, true, "Starting Bluetooth setup...");
    pa_show(P.sh_cancel, false);
    if (g_pa.hal->start_provisioning) {
        g_pa.hal->start_provisioning(); /* may reboot into the provisioning boot */
    }
}

static void sheet_open(void)
{
    const pa_layout_t *L = &g_pa.L;
    P.sheet_state = PA_PROV_SHEET_ASK;
    P.sheet_t0 = pa_ms();
    static const char *const labels[] = {"Start"};
    static const char *const icons[] = {LV_SYMBOL_BLUETOOTH};
    static const uint32_t cols[] = {PA_C_RUN};
    P.sheet_resp.custom_shown = false;
    pa_resp_ui_custom(&P.sheet_resp, 1, labels, icons, cols);
    pa_show(P.sh_cancel, true);
    pa_show(P.sheet, true);
    lv_obj_move_foreground(P.sheet);
    (void)L;
}

static void on_cancel(lv_event_t *e)
{
    (void)e;
    if (P.sheet_state == PA_PROV_SHEET_ASK) {
        sheet_close();
    }
}

static void create_sheet(void)
{
    const pa_layout_t *L = &g_pa.L;
    int32_t y0 = L->round ? 0 : L->hdr_h;
    P.sheet = pa_box(lv_layer_top());
    lv_obj_set_size(P.sheet, L->w, L->h - y0);
    lv_obj_set_pos(P.sheet, 0, y0);
    lv_obj_set_style_bg_color(P.sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(P.sheet, LV_OPA_COVER, 0);
    lv_obj_add_flag(P.sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(P.sheet, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(P.sheet, on_cancel, LV_EVENT_SHORT_CLICKED, NULL); /* tap outside = cancel */

    int32_t tw = L->round ? L->w * 320 / 466 : L->w - 40;
    lv_obj_t *col = pa_box(P.sheet);
    lv_obj_set_size(col, tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, L->round ? 8 : 4, 0);
    lv_obj_align(col, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *t = pa_label(col, L->round ? L->f_mid : L->f_body, PA_C_TEXT);
    pa_label_set(t, "Set up Wi-Fi?");
    lv_obj_t *x = label(col, L->round ? L->f_small : L->f_tiny, PA_C_TEXT2, tw, LV_TEXT_ALIGN_CENTER);
    pa_label_set(x, "Restarts into Bluetooth setup for 10 minutes. Use the ESP BLE Provisioning app.");
    pa_resp_ui_create(&P.sheet_resp, col, tw, true);
    P.sheet_resp.on_fire = on_start;
    lv_obj_set_style_margin_top(P.sheet_resp.root, L->round ? 6 : 2, 0);

    P.sh_cancel = pa_label(col, L->f_small, PA_C_TEXT2);
    pa_label_set(P.sh_cancel, "Cancel");
    lv_obj_set_style_pad_all(P.sh_cancel, 8, 0); /* a bigger tap target */
    lv_obj_add_flag(P.sh_cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(P.sh_cancel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(P.sh_cancel, on_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(P.sheet, LV_OBJ_FLAG_HIDDEN);
}

static void lp_cancel(void)
{
    P.lp_active = false;
    pa_show(P.lp_ring, false);
}

static void lp_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = {0, 0};
    if (in) {
        lv_indev_get_point(in, &p);
    }
    uint32_t now = pa_ms();
    if (code == LV_EVENT_PRESSED) {
        if (!g_pa.hal->start_provisioning || g_pa.model.conn == PA_CONN_PROVISIONING ||
            P.sheet_state != PA_PROV_SHEET_NONE) {
            return; /* no firmware support: the gesture does nothing */
        }
        P.lp_active = true;
        P.lp_t0 = now;
        P.lp_p0 = p;
    } else if (code == LV_EVENT_PRESSING) {
        if (!P.lp_active) {
            return;
        }
        if (LV_ABS(p.x - P.lp_p0.x) > LP_SLOP_PX || LV_ABS(p.y - P.lp_p0.y) > LP_SLOP_PX) {
            lp_cancel(); /* a swipe or a drag, not a hold */
            return;
        }
        uint32_t dt = now - P.lp_t0;
        if (dt >= LP_FEEDBACK_MS) {
            int32_t d = lv_obj_get_width(P.lp_ring);
            if (lv_obj_has_flag(P.lp_ring, LV_OBJ_FLAG_HIDDEN)) {
                int32_t cx = LV_CLAMP(d / 2, P.lp_p0.x, g_pa.L.w - d / 2);
                int32_t cy = LV_CLAMP(d / 2, P.lp_p0.y, g_pa.L.h - d / 2);
                lv_obj_set_pos(P.lp_ring, cx - d / 2, cy - d / 2);
                lv_arc_set_value(P.lp_ring, 0);
                pa_show(P.lp_ring, true);
                lv_obj_move_foreground(P.lp_ring);
            }
            int32_t v = (int32_t)((dt - LP_FEEDBACK_MS) * 1000u / (LONG_PRESS_MS - LP_FEEDBACK_MS));
            if (lv_arc_get_value(P.lp_ring) != LV_MIN(v, 1000)) {
                lv_arc_set_value(P.lp_ring, LV_MIN(v, 1000));
            }
        }
        lv_display_trigger_activity(g_pa.disp);
        if (dt >= LONG_PRESS_MS) {
            lp_cancel();
            pa_haptic(30);
            if (in) {
                lv_indev_wait_release(in); /* the release must not click the sheet */
            }
            sheet_open();
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_SCROLL_BEGIN) {
        lp_cancel();
    }
}

static lv_obj_t *hit_zone(lv_obj_t *parent)
{
    lv_obj_t *h = pa_box(parent);
    lv_obj_add_flag(h, LV_OBJ_FLAG_CLICKABLE);
    /* keep EVENT/GESTURE bubbling and scroll chaining: swipes still change pages */
    lv_obj_add_event_cb(h, lp_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(h, lp_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(h, lp_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(h, lp_event, LV_EVENT_PRESS_LOST, NULL);
    return h;
}

void pa_prov_attach_home(lv_obj_t *tile)
{
    P.hit = hit_zone(tile);
    pa_prov_refresh();
}

void pa_prov_attach_header(lv_obj_t *hdr)
{
    const pa_layout_t *L = &g_pa.L;
    P.hdr_hit = hit_zone(hdr);
    lv_obj_set_size(P.hdr_hit, L->w / 2, L->hdr_h);
    lv_obj_align(P.hdr_hit, LV_ALIGN_RIGHT_MID, 0, 0);
}

void pa_prov_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    create_screen();
    create_sheet();
    int32_t d = L->round ? 96 : 64;
    P.lp_ring = lv_arc_create(lv_layer_top());
    lv_obj_remove_flag(P.lp_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(P.lp_ring, d, d);
    lv_obj_set_style_pad_all(P.lp_ring, 0, 0);
    lv_obj_set_style_bg_opa(P.lp_ring, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(P.lp_ring, 0, LV_PART_KNOB);
    lv_obj_set_style_arc_width(P.lp_ring, L->round ? 6 : 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(P.lp_ring, L->round ? 6 : 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(P.lp_ring, lv_color_hex(PA_C_SURFACE2), LV_PART_MAIN);
    lv_obj_set_style_arc_color(P.lp_ring, lv_color_hex(PA_C_RUN), LV_PART_INDICATOR);
    lv_arc_set_bg_angles(P.lp_ring, 0, 360);
    lv_arc_set_rotation(P.lp_ring, 270);
    lv_arc_set_range(P.lp_ring, 0, 1000);
    lv_obj_t *ic = pa_label(P.lp_ring, L->f_mid, PA_C_RUN);
    pa_label_set(ic, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(ic);
    lv_obj_add_flag(P.lp_ring, LV_OBJ_FLAG_HIDDEN);
}

static void place(lv_obj_t *o, int32_t x, int32_t y, int32_t w, int32_t h)
{
    /* every geometry write invalidates (the hit zone may span the whole tile): only on change */
    if (lv_obj_get_style_x(o, 0) != x || lv_obj_get_style_y(o, 0) != y || lv_obj_get_style_width(o, 0) != w ||
        lv_obj_get_style_height(o, 0) != h) {
        lv_obj_set_pos(o, x, y);
        lv_obj_set_size(o, w, h);
    }
}

/* Place the Home hit zone: all of Home while it says "No Wi-Fi", else just the status area. */
void pa_prov_refresh(void)
{
    const pa_layout_t *L = &g_pa.L;
    const pa_model_t *m = &g_pa.model;
    if (P.hit) {
        if (m->conn == PA_CONN_NO_WIFI) {
            place(P.hit, 0, 0, L->w, L->h);
            pa_show(P.hit, true);
        } else if (L->round) {
            int32_t w = L->w * 240 / 466, y = L->h * 24 / 466;
            place(P.hit, (L->w - w) / 2, y, w, L->top_y + 26 - y);
            pa_show(P.hit, true);
        } else {
            pa_show(P.hit, false); /* rect: the header's status zone does it */
        }
        lv_obj_t *par = lv_obj_get_parent(P.hit);
        if (lv_obj_get_index(P.hit) != (int32_t)lv_obj_get_child_count(par) - 1) {
            lv_obj_move_foreground(P.hit);
        }
    }
    if (P.hdr_hit) {
        pa_show(P.hdr_hit, g_pa.page == PA_PAGE_HOME && !g_pa.detail.open);
    }
    if (m->conn == PA_CONN_PROVISIONING) {
        sheet_close();
        lp_cancel();
        show_screen();
    } else if (P.shown) {
        P.shown = false;
        P.payload[0] = 0;
        pa_show(P.root, false);
    }
}

void pa_prov_tick(void)
{
    uint32_t dt = pa_ms() - P.sheet_t0;
    if ((P.sheet_state == PA_PROV_SHEET_ASK && dt >= SHEET_IDLE_MS) ||
        (P.sheet_state == PA_PROV_SHEET_STARTING && dt >= SHEET_START_MS)) {
        sheet_close();
    }
    if (P.shown) {
        countdown();
    }
}

bool pa_prov_keeps_awake(void)
{
    return g_pa.model.conn == PA_CONN_PROVISIONING || P.sheet_state != PA_PROV_SHEET_NONE;
}

bool pa_prov_covers(void)
{
    return P.shown || P.sheet_state != PA_PROV_SHEET_NONE;
}
