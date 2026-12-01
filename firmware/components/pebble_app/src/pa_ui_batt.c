/*
 * Battery indicator: a small outlined cell with a level fill, a charging bolt and the percentage.
 * Round Home: in the clock row at 12 o'clock (moon, clock, battery). Rect: in the header after the
 * clock. Ambient: only a tiny dim-red cell when the battery is low and not charging.
 *
 * Data: hal->get_power(), polled every PEBBLE_CFG_POWER_POLL_S by the 1 Hz housekeeping timer;
 * widgets are rebound only when the reading changes. Hidden without info.has_battery, without
 * get_power, or while percent is -1.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "pa_ui.h"

#define C_NEUTRAL 0x9BA1AB

void pa_batt_create(pa_batt_t *b, lv_obj_t *parent, pa_batt_size_t size)
{
    const pa_layout_t *L = &g_pa.L;
    memset(b, 0, sizeof(*b));
    int32_t bw, bh, bord;
    switch (size) {
    case PA_BATT_TINY: bw = 14; bh = 7; bord = 1; break;
    case PA_BATT_SMALL: bw = 18; bh = 9; bord = 1; break;
    default: bw = 22; bh = 11; bord = 2; break;
    }
    b->root = pa_box(parent);
    lv_obj_set_size(b->root, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(b->root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b->root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b->root, 0, 0);

    b->body = pa_box(b->root);
    lv_obj_set_size(b->body, bw, bh);
    lv_obj_set_style_radius(b->body, 2, 0);
    lv_obj_set_style_border_width(b->body, bord, 0);
    lv_obj_set_style_border_color(b->body, lv_color_hex(C_NEUTRAL), 0);
    lv_obj_set_style_pad_all(b->body, 1, 0);
    b->inner_w = bw - 2 * bord - 2;
    b->fill = pa_box(b->body);
    lv_obj_set_size(b->fill, b->inner_w, bh - 2 * bord - 2);
    lv_obj_set_style_radius(b->fill, 1, 0);
    lv_obj_set_style_bg_opa(b->fill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b->fill, lv_color_hex(C_NEUTRAL), 0);

    b->nub = pa_box(b->root);
    lv_obj_set_size(b->nub, bord + 1, bh / 2);
    lv_obj_set_style_bg_opa(b->nub, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b->nub, lv_color_hex(C_NEUTRAL), 0);
    lv_obj_set_style_radius(b->nub, 1, 0);

    if (size != PA_BATT_TINY) {
        b->bolt = pa_label(b->root, L->f_tiny, PA_C_OK);
        lv_label_set_text_static(b->bolt, LV_SYMBOL_CHARGE);
        lv_obj_set_style_margin_left(b->bolt, 3, 0);
        b->pct = pa_label(b->root, L->f_tiny, C_NEUTRAL);
        lv_obj_set_style_margin_left(b->pct, 4, 0);
    }
    lv_obj_add_flag(b->root, LV_OBJ_FLAG_HIDDEN);
}

static void tint(lv_obj_t *o, lv_color_t c, bool border)
{
    if (border) {
        if (!lv_color_eq(lv_obj_get_style_border_color(o, 0), c)) {
            lv_obj_set_style_border_color(o, c, 0);
        }
    } else {
        pa_bg_color(o, c, 0);
    }
}

/* Returns whether the battery is shown. */
bool pa_batt_bind(pa_batt_t *b, const pebble_power_t *p, bool known)
{
    bool show = known && p->percent >= 0;
    pa_show(b->root, show);
    if (!show) {
        return false;
    }
    int pct = p->percent > 100 ? 100 : p->percent;
    bool full = p->usb_powered && pct >= 100;
    bool charging = p->charging && !full;
    uint32_t col = C_NEUTRAL, fill = C_NEUTRAL, outline = C_NEUTRAL;
    if (full || charging) {
        fill = PA_C_OK;
    } else if (pct < 10) {
        col = fill = outline = PA_C_ERR;
    } else if (pct < 20) {
        col = fill = outline = PA_C_ATT;
    }
    int32_t w = b->inner_w * pct / 100;
    w = w < 2 ? 2 : w;
    if (lv_obj_get_style_width(b->fill, 0) != w) {
        lv_obj_set_width(b->fill, w);
    }
    tint(b->fill, lv_color_hex(fill), false);
    tint(b->body, lv_color_hex(outline), true);
    tint(b->nub, lv_color_hex(outline), false);
    if (b->pct) {
        char t[8];
        if (full) {
            snprintf(t, sizeof(t), "Full");
        } else {
            snprintf(t, sizeof(t), "%d%%", pct);
        }
        pa_label_set(b->pct, t);
        pa_text_color(b->pct, lv_color_hex(full ? PA_C_OK : col), 0);
        pa_show(b->bolt, charging);
    }
    return true;
}

/* ---- polling ---------------------------------------------------------------------------------- */

static bool battery_present(void)
{
    return g_pa.hal->info.has_battery && g_pa.hal->get_power;
}

static void refresh_all(void)
{
    const pebble_power_t *p = &g_pa.power;
    bool known = g_pa.power_known;
    pa_home_battery(p, known);
    pa_ui_refresh_chrome();
    pa_ambient_battery(p, known);
}

void pa_power_poll(bool force)
{
    uint32_t now = pa_ms();
    if (!force && g_pa.power_polled && now - g_pa.power_ms < PEBBLE_CFG_POWER_POLL_S * 1000u) {
        return;
    }
    g_pa.power_ms = now;
    g_pa.power_polled = true;
    pebble_power_t p = {.percent = -1};
    bool known = battery_present();
    if (known) {
        g_pa.hal->get_power(&p);
    }
    if (known == g_pa.power_known && p.percent == g_pa.power.percent && p.charging == g_pa.power.charging &&
        p.usb_powered == g_pa.power.usb_powered) {
        return; /* unchanged: no redraw */
    }
    bool was_on_battery = pa_ui_on_battery();
    g_pa.power = p;
    g_pa.power_known = known;
    if (was_on_battery != pa_ui_on_battery()) {
        pa_ui_apply_brightness();
    }
    refresh_all();
}
