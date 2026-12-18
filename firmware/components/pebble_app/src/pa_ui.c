/* Root UI: tileview navigation, page dots, status pill / rect header, timers, power states
 * (active, dim, ambient, off), quiet hours and burn-in shift.
 * SPDX-License-Identifier: MIT */
#include "pa_ui.h"

#include <stdio.h>
#include <string.h>

#include "pa_proto.h"

PA_EXT_BSS pa_app_t g_pa;

uint32_t pa_ms(void)
{
    return g_pa.hal && g_pa.hal->uptime_ms ? g_pa.hal->uptime_ms() : lv_tick_get();
}

int64_t pa_now(void)
{
    int64_t fb = g_pa.hal && g_pa.hal->epoch_s ? g_pa.hal->epoch_s() : 0;
    return pa_model_now(&g_pa.model, pa_ms(), fb);
}

int64_t pa_snapshot_time(void)
{
    return pa_model_live(&g_pa.model) ? pa_now() : g_pa.model.offline_since;
}

lv_obj_t *pa_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    return o;
}

lv_obj_t *pa_circle(lv_obj_t *parent, int32_t d, lv_color_t c)
{
    lv_obj_t *o = pa_box(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    pa_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

lv_obj_t *pa_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    pa_text_color(l, lv_color_hex(color), 0);
    lv_obj_add_flag(l, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_label_set_text_static(l, "");
    return l;
}

void pa_label_oneline(lv_obj_t *lbl, int32_t w)
{
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(lbl, w, lv_font_get_line_height(lv_obj_get_style_text_font(lbl, 0)));
}

void pa_fade_list(lv_obj_t *list)
{
    const pa_layout_t *L = &g_pa.L;
    if (!L->round) {
        return;
    }
    int32_t R = L->h / 2, d0 = R - 64, d1 = R - 8;
    uint32_t n = lv_obj_get_child_count(list);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        int32_t d = LV_MAX(LV_ABS(a.y1 - L->cy), LV_ABS(a.y2 - L->cy));
        int32_t opa = d <= d0 ? 255 : d >= d1 ? 0 : 255 * (d1 - d) / (d1 - d0);
        lv_obj_set_style_opa(c, (lv_opa_t)opa, 0);
    }
}

void pa_label_set(lv_obj_t *lbl, const char *utf8)
{
    char buf[320]; /* request.detail is up to 280 bytes */
    pa_text_for_font(buf, sizeof(buf), utf8, lv_obj_get_style_text_font(lbl, 0));
    /* Avoid needless invalidation. The label's own text cannot be compared: LONG_MODE_DOTS rewrites
     * it ("Flash firmware to the be..."), so a hash of what was last set lives in user_data. */
    uint32_t h = 2166136261u;
    for (const char *p = buf; *p; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    h |= 1u; /* never 0 (= unset) */
    if ((uint32_t)(uintptr_t)lv_obj_get_user_data(lbl) == h) {
        return;
    }
    lv_obj_set_user_data(lbl, (void *)(uintptr_t)h);
    lv_label_set_text(lbl, buf);
}

/* Style setters that skip no-op writes: every lv_obj_set_style_* invalidates, even when unchanged,
 * and the 1 Hz refreshes would otherwise repaint whatever sits on top of those objects. */
void pa_text_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t part)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(o, part), c)) {
        lv_obj_set_style_text_color(o, c, part);
    }
}

void pa_bg_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t part)
{
    if (!lv_color_eq(lv_obj_get_style_bg_color(o, part), c)) {
        lv_obj_set_style_bg_color(o, c, part);
    }
}

void pa_show(lv_obj_t *o, bool on)
{
    if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        if (on) {
            lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void pa_moon_create(pa_moon_t *mo, lv_obj_t *parent, int32_t d, uint32_t color)
{
    mo->root = pa_circle(parent, d, lv_color_hex(color));
    lv_obj_set_style_clip_corner(mo->root, false, 0);
    mo->cut = pa_circle(mo->root, d * 80 / 100, lv_color_black());
    lv_obj_set_pos(mo->cut, d * 38 / 100, -d * 14 / 100);
    lv_obj_add_flag(mo->cut, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_flag(mo->root, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_flag(mo->root, LV_OBJ_FLAG_HIDDEN);
}

bool pa_clock_text(char *buf, size_t n)
{
    const pa_model_t *m = &g_pa.model;
    int64_t now = pa_now();
    int mnt = m->have_offset ? pa_local_minute(now, m->utc_offset_min) : -1;
    if (mnt < 0) {
        if (n) {
            buf[0] = 0;
        }
        return false;
    }
    snprintf(buf, n, "%02d:%02d", mnt / 60, mnt % 60);
    return true;
}

bool pa_ui_quiet_now(void)
{
    const pa_model_t *m = &g_pa.model;
    if (!m->have_offset) {
        return false;
    }
    return pa_quiet_contains(m->settings.quiet_start, m->settings.quiet_end,
                             pa_local_minute(pa_now(), m->utc_offset_min));
}

void pa_haptic(uint16_t ms)
{
    if (!g_pa.quiet && g_pa.cfg.haptic && g_pa.hal->haptic) {
        g_pa.hal->haptic(ms);
    }
}

void pa_send(const char *json, size_t len)
{
    if (len && g_pa.hal && g_pa.hal->send && g_pa.model.conn == PA_CONN_CONNECTED) {
        g_pa.hal->send(json, len);
    }
}

/* ---- navigation ------------------------------------------------------------------------ */

static void place_dots(void)
{
    const pa_layout_t *L = &g_pa.L;
    for (int i = 0; i < PA_PAGE_COUNT; i++) {
        bool on = i == g_pa.page;
        lv_obj_t *d = g_pa.dots[i];
        int32_t w = on ? 18 : 8;
        lv_obj_set_size(d, w, 8);
        pa_bg_color(d, lv_color_hex(on ? PA_C_TEXT : PA_C_TEXT3), 0);
        int32_t x, y;
        if (L->round) {
            /* Follow the bottom edge of the circle: 9 degrees apart around 6 o'clock. */
            int32_t ang = 90 + (1 - i) * 9;
            x = L->cx + (lv_trigo_cos((int16_t)ang) * L->dots_r >> LV_TRIGO_SHIFT);
            y = L->cy + (lv_trigo_sin((int16_t)ang) * L->dots_r >> LV_TRIGO_SHIFT);
        } else {
            x = L->cx + (i - 1) * 16;
            y = L->h - L->dots_r;
        }
        lv_obj_set_pos(d, x - w / 2, y - 4);
    }
}

static void tv_changed(lv_event_t *e)
{
    (void)e;
    lv_obj_t *t = lv_tileview_get_tile_active(g_pa.tv);
    for (uint8_t i = 0; i < PA_PAGE_COUNT; i++) {
        if (lv_obj_get_index(t) == (int32_t)i) {
            g_pa.page = i;
        }
    }
    place_dots();
    pa_ui_sync();
}

void pa_ui_show_page(uint8_t page, bool anim)
{
    if (page >= PA_PAGE_COUNT) {
        return;
    }
    lv_tileview_set_tile_by_index(g_pa.tv, page, 0, anim ? LV_ANIM_ON : LV_ANIM_OFF);
    g_pa.page = page;
    place_dots();
    pa_ui_refresh_chrome();
}

/* ---- status pill (connection) ----------------------------------------------------------- */

static const char *connection_label(const pa_model_t *m)
{
    static const char *const names[PA_CONN_COUNT] = {"No Wi-Fi", "Searching", "Connecting", "Syncing",
                                                     "Re-pair",  "Updating",  "Wi-Fi setup"};
    return m->have_snapshot ? "Last known" : names[(unsigned)m->conn < PA_CONN_COUNT ? m->conn : 0];
}

static void status_refresh(void)
{
    const pa_model_t *m = &g_pa.model;
    bool show = !pa_model_live(m) && (g_pa.page != PA_PAGE_HOME || g_pa.detail.open) && g_pa.L.round;
    if (!show) {
        lv_obj_add_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
    uint32_t c = m->conn == PA_CONN_AUTH_FAILED ? PA_C_ERR : PA_C_ATT;
    pa_bg_color(g_pa.status_dot, lv_color_hex(c), 0);
    pa_label_set(g_pa.status_lbl, connection_label(m));
    if (g_pa.detail.open && lv_obj_get_index(g_pa.status) < lv_obj_get_index(g_pa.detail.root)) {
        lv_obj_move_foreground(g_pa.status);
    }
}

static void status_create(lv_obj_t *parent)
{
    const pa_layout_t *L = &g_pa.L;
    g_pa.status = pa_box(parent);
    lv_obj_set_size(g_pa.status, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    pa_bg_color(g_pa.status, lv_color_hex(PA_C_SURFACE2), 0);
    lv_obj_set_style_bg_opa(g_pa.status, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g_pa.status, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(g_pa.status, 10, 0);
    lv_obj_set_style_pad_ver(g_pa.status, 4, 0);
    lv_obj_set_style_pad_column(g_pa.status, 6, 0);
    lv_obj_set_flex_flow(g_pa.status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g_pa.status, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(g_pa.status, LV_ALIGN_TOP_MID, 0, L->round ? L->h * 18 / 466 : 4);
    g_pa.status_dot = pa_circle(g_pa.status, 8, lv_color_hex(PA_C_ATT));
    g_pa.status_lbl = pa_label(g_pa.status, L->f_tiny, PA_C_TEXT2);
    lv_obj_add_flag(g_pa.status, LV_OBJ_FLAG_HIDDEN);
}

/* ---- dimming, burn-in shift, periodic work ---------------------------------------------- */

static void set_anim_running(bool on)
{
    if (on) {
        lv_timer_resume(g_pa.anim_timer);
    } else {
        lv_timer_pause(g_pa.anim_timer);
    }
}

bool pa_ui_on_battery(void)
{
    return g_pa.power_known && g_pa.power.percent >= 0 && !g_pa.power.usb_powered && !g_pa.power.charging;
}

void pa_ui_apply_brightness(void)
{
    if (!g_pa.hal || !g_pa.hal->set_brightness) {
        return;
    }
    const pa_config_t *c = &g_pa.cfg;
    uint8_t b = g_pa.model.settings.brightness;
    if (pa_ui_on_battery()) {
        b = LV_MIN(b, 35);
    }
    if (g_pa.pwr == PA_PWR_OFF) {
        b = 0;
    } else if (g_pa.pwr != PA_PWR_ACTIVE) {
        b = LV_MIN(c->dim, b);
    }
    if (g_pa.quiet && b > c->quiet_bright) {
        b = c->quiet_bright; /* quiet hours: the screen stays dim */
    }
    g_pa.hal->set_brightness(b);
}

static void set_power(pa_pwr_t p)
{
    if (p == g_pa.pwr) {
        return;
    }
    pa_pwr_t was = g_pa.pwr;
    g_pa.pwr = p;
    if (was == PA_PWR_AMBIENT) {
        pa_ambient_leave();
    }
    if (p == PA_PWR_AMBIENT) {
        pa_ambient_enter();
    }
    pa_ui_apply_brightness();
    /* Full-UI animations run only while active. Ambient uses the same timer, slowed down, for the
     * attention breathing alone; dim and off draw nothing at all. */
    lv_timer_set_period(g_pa.anim_timer, p == PA_PWR_AMBIENT ? 100 : PEBBLE_CFG_ANIM_PERIOD_MS);
    set_anim_running(p == PA_PWR_ACTIVE || p == PA_PWR_AMBIENT);
}

void pa_ui_lock_screen(bool locked)
{
    g_pa.screen_locked = locked;
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_display(in) == g_pa.disp && lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) {
            lv_indev_reset(in, NULL);
            lv_indev_wait_release(in);
            lv_indev_enable(in, !locked);
        }
    }
    if (locked) {
        pa_voice_cancel();
        set_power(PA_PWR_OFF);
    } else {
        pa_ui_wake();
    }
}

void pa_ui_wake(void)
{
    if (g_pa.screen_locked) {
        return;
    }
    lv_display_trigger_activity(g_pa.disp);
    set_power(PA_PWR_ACTIVE);
}

static void power_policy(void)
{
    const pa_settings_t *s = &g_pa.model.settings;
    uint32_t idle_s = lv_display_get_inactive_time(g_pa.disp) / 1000;
    bool needs_user = g_pa.home.attention > 0 || (g_pa.ov.shown && g_pa.ov.sticky);
    if (g_pa.screen_locked) {
        return;
    }
    uint16_t off_s = s->off_s, dim_s = s->dim_s;
    if (pa_ui_on_battery()) {
        off_s = LV_MIN(off_s, 60);
        dim_s = LV_MIN(dim_s, 20);
    }
    bool off = off_s && idle_s >= off_s && !needs_user;
    bool low = !off && dim_s && idle_s >= dim_s;
    if (pa_prov_keeps_awake() || pa_voice_keeps_awake()) {
        off = low = false; /* the PIN and QR, or a voice session, must stay readable */
    }
    set_power(off ? PA_PWR_OFF : low ? (s->ambient ? PA_PWR_AMBIENT : PA_PWR_DIM) : PA_PWR_ACTIVE);
}

static void quiet_refresh(void)
{
    bool q = pa_ui_quiet_now();
    if (q != g_pa.quiet) {
        g_pa.quiet = q;
        pa_ui_apply_brightness();
        g_pa.model.changed |= PA_CH_CLOCK; /* moon glyphs */
    }
}

void pa_ui_apply_settings(void)
{
    if (g_pa.hal->set_volume) {
        g_pa.hal->set_volume(g_pa.model.settings.sound ? g_pa.model.settings.volume : 0);
    }
    g_pa.quiet = pa_ui_quiet_now();
    pa_ui_apply_brightness();
    power_policy();
}

/* ---- rect header: clock, page title, status ------------------------------------------------ */

static void hdr_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    if (L->round) {
        return;
    }
    g_pa.hdr = pa_box(lv_layer_top());
    lv_obj_set_size(g_pa.hdr, L->w, L->hdr_h);
    pa_bg_color(g_pa.hdr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g_pa.hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(g_pa.hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(g_pa.hdr, 1, 0);
    lv_obj_set_style_border_color(g_pa.hdr, lv_color_hex(PA_C_SURFACE2), 0);
    lv_obj_remove_flag(g_pa.hdr, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    g_pa.hdr_clock = pa_label(g_pa.hdr, L->f_body, PA_C_TEXT);
    lv_obj_align(g_pa.hdr_clock, LV_ALIGN_LEFT_MID, 10, 0);
    pa_moon_create(&g_pa.hdr_moon, g_pa.hdr, 12, PA_C_TEXT2);
    g_pa.hdr_title = pa_label(g_pa.hdr, L->f_tiny, PA_C_TEXT2);
    lv_obj_set_style_text_letter_space(g_pa.hdr_title, 1, 0);
    lv_obj_align(g_pa.hdr_title, LV_ALIGN_CENTER, 0, 0);
    g_pa.hdr_status = pa_label(g_pa.hdr, L->f_tiny, PA_C_TEXT3);
    lv_label_set_long_mode(g_pa.hdr_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(g_pa.hdr_status, 96, 0);
    lv_obj_align(g_pa.hdr_status, LV_ALIGN_RIGHT_MID, -10, 0);
    g_pa.hdr_dot = pa_circle(g_pa.hdr, 8, lv_color_hex(PA_C_OK));
    pa_batt_create(&g_pa.hdr_batt, g_pa.hdr, PA_BATT_SMALL);
    pa_prov_attach_header(g_pa.hdr); /* long-press the status for Wi-Fi setup (Home only) */
}

/* Rect header on Home: battery after the clock (and moon); drops its % or itself if a title needs the room. */
static void hdr_battery(void)
{
    pa_batt_t *b = &g_pa.hdr_batt;
    /* Part of Home's status, like the round face: not on the other pages or in detail. */
    bool home = g_pa.page == PA_PAGE_HOME && !g_pa.detail.open;
    if (!pa_batt_bind(b, &g_pa.power, g_pa.power_known && home)) {
        return;
    }
    lv_obj_t *after = lv_obj_has_flag(g_pa.hdr_moon.root, LV_OBJ_FLAG_HIDDEN) ? g_pa.hdr_clock : g_pa.hdr_moon.root;
    lv_obj_update_layout(g_pa.hdr);
    int32_t x = lv_obj_get_x(after) + lv_obj_get_width(after) + 10;
    int32_t y = (g_pa.L.hdr_h - lv_obj_get_height(b->root)) / 2;
    if (lv_obj_get_style_x(b->root, 0) != x || lv_obj_get_style_y(b->root, 0) != y) {
        lv_obj_set_pos(b->root, x, y);
    }
    /* Widths with and without the %, measured without toggling anything (no extra redraws). */
    int32_t pct_w = lv_obj_get_width(b->pct) + 4;
    int32_t w = lv_obj_get_width(b->root);
    int32_t w_full = lv_obj_has_flag(b->pct, LV_OBJ_FLAG_HIDDEN) ? w + pct_w : w;
    const char *t = lv_label_get_text(g_pa.hdr_title);
    int32_t limit = (t[0] ? lv_obj_get_x(g_pa.hdr_title) : g_pa.L.w) - 8;
    bool with_pct = x + w_full <= limit;
    pa_show(b->pct, with_pct);
    pa_show(b->root, with_pct || x + w_full - pct_w <= limit);
}

static void hdr_refresh(void)
{
    if (!g_pa.hdr) {
        return;
    }
    const pa_model_t *m = &g_pa.model;
    char clk[8];
    pa_clock_text(clk, sizeof(clk));
    pa_label_set(g_pa.hdr_clock, clk);
    lv_obj_update_layout(g_pa.hdr_clock);
    pa_show(g_pa.hdr_moon.root, g_pa.quiet);
    lv_obj_align_to(g_pa.hdr_moon.root, g_pa.hdr_clock, LV_ALIGN_OUT_RIGHT_MID, clk[0] ? 8 : 0, 0);

    const char *title = "";
    if (g_pa.detail.open && !lv_obj_has_flag(g_pa.detail.resp.row, LV_OBJ_FLAG_HIDDEN) &&
        !lv_obj_has_flag(g_pa.detail.resp.root, LV_OBJ_FLAG_HIDDEN)) {
        title = "HOLD TO ANSWER";
    } else if (g_pa.detail.open) {
        title = g_pa.detail.depth ? LV_SYMBOL_LEFT " SUBAGENT" : LV_SYMBOL_LEFT " TASK";
    } else if (g_pa.page == PA_PAGE_TASKS) {
        title = lv_label_get_text(g_pa.tasks.header);
    } else if (g_pa.page == PA_PAGE_QUOTAS) {
        title = "QUOTA";
    }
    pa_label_set(g_pa.hdr_title, title);
    hdr_battery();

    char st[64] = "";
    uint32_t dc = PA_C_OK;
    if (!pa_model_live(m)) {
        snprintf(st, sizeof(st), "%s", connection_label(m));
        dc = m->conn == PA_CONN_AUTH_FAILED ? PA_C_ERR : PA_C_ATT;
    } else if (m->n_envs) {
        int on = 0;
        for (int i = 0; i < m->n_envs; i++) {
            on += m->envs[i].online;
        }
        if (m->n_envs == 1) {
            snprintf(st, sizeof(st), "%s", m->envs[0].name);
        } else {
            snprintf(st, sizeof(st), "%d/%d hosts", on, m->n_envs);
        }
        dc = on == m->n_envs ? PA_C_OK : PA_C_ATT;
    }
    if (g_pa.detail.open && pa_model_live(m)) {
        st[0] = 0; /* detail: the title needs the room; the dot alone says "connected" */
    }
    pa_label_set(g_pa.hdr_status, st);
    pa_bg_color(g_pa.hdr_dot, lv_color_hex(dc), 0);
    lv_obj_update_layout(g_pa.hdr_status);
    lv_obj_align_to(g_pa.hdr_dot, g_pa.hdr_status, LV_ALIGN_OUT_LEFT_MID, st[0] ? -6 : 0, 0);
}

static void burn_in_shift(uint32_t now)
{
    const pa_config_t *c = &g_pa.cfg;
    if (!c->shift_period_s || !c->shift_px || now - g_pa.last_shift_ms < c->shift_period_s * 1000u) {
        return;
    }
    g_pa.last_shift_ms = now;
    /* A slow orbit through 8 offsets so no static pixel stays lit in the same place. */
    static const int8_t dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int8_t dy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    g_pa.shift_idx = (uint8_t)((g_pa.shift_idx + 1) % 8);
    lv_obj_set_style_translate_x(g_pa.root, dx[g_pa.shift_idx] * c->shift_px, 0);
    lv_obj_set_style_translate_y(g_pa.root, dy[g_pa.shift_idx] * c->shift_px, 0);
}

static void send_status(uint32_t now)
{
    const pa_config_t *c = &g_pa.cfg;
    if (!c->status_period_s || g_pa.model.conn != PA_CONN_CONNECTED ||
        now - g_pa.last_status_ms < c->status_period_s * 1000u) {
        return;
    }
    g_pa.last_status_ms = now;
    pa_power_poll(false);
    pebble_power_t pw = g_pa.power;
    if (!g_pa.hal->get_power) {
        pw.percent = -1;
    } else if (!g_pa.power_known) { /* no battery on this board: still report USB/charging as before */
        g_pa.hal->get_power(&pw);
    }
    int rssi = g_pa.hal->wifi_rssi ? g_pa.hal->wifi_rssi() : 0;
    char buf[PA_TX_BUF];
    pa_send(buf, pa_proto_fmt_status(buf, sizeof(buf), pw.percent, pw.charging, rssi, now / 1000));
}

static void sec_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t now = pa_ms();
    quiet_refresh();
    power_policy();
    if (g_pa.pwr != PA_PWR_OFF) {
        burn_in_shift(now);
    }
    pa_power_poll(false);
    send_status(now);
    pa_respond_tick();
    pa_prov_tick();
    pa_voice_tick();
    if (g_pa.pwr == PA_PWR_AMBIENT) {
        pa_ambient_tick();
    } else if (g_pa.pwr != PA_PWR_OFF) {
        hdr_refresh();
        if (!g_pa.detail.open && !g_pa.ov.shown && !pa_prov_covers() && !pa_voice_covers()) {
            pa_home_tick(); /* covered: refreshed on the next sync instead */
        }
        if (g_pa.page == PA_PAGE_TASKS) {
            pa_tasks_tick();
        }
        if (g_pa.page == PA_PAGE_QUOTAS) {
            pa_quotas_refresh();
        }
        if (g_pa.detail.open) {
            pa_detail_refresh();
        }
    }
}

static void anim_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t ms = pa_ms();
    if (g_pa.pwr == PA_PWR_AMBIENT) {
        pa_ambient_anim(ms);
        return;
    }
    /* Home is fully hidden under the detail view and notification cards: don't animate it there. */
    if (pa_voice_covers()) {
        pa_voice_anim(ms); /* everything else is hidden under the voice layer */
        return;
    }
    if (g_pa.page == PA_PAGE_HOME && !g_pa.detail.open && !g_pa.ov.shown && !pa_prov_covers()) {
        pa_home_anim(ms);
    }
    if (g_pa.detail.open) {
        pa_detail_anim(ms);
    }
    pa_overlay_anim(ms);
}

/* ---- model → screens -------------------------------------------------------------------- */

void pa_ui_sync(void)
{
    pa_transitions_t tr;
    uint32_t ch = pa_model_take_changes(&g_pa.model, &tr);
    if (ch & (PA_CH_SETTINGS | PA_CH_CLOCK)) {
        pa_app_persist();
    }
    if (ch & PA_CH_SETTINGS) {
        pa_ui_apply_settings();
    }
    if (ch & PA_CH_CLOCK) {
        quiet_refresh();
        ch |= g_pa.model.changed; /* moon glyphs */
        g_pa.model.changed = 0;
    }
    if (tr.attention || tr.failed || (ch & PA_CH_OTA)) {
        pa_ui_wake();
    }
    if (ch & PA_CH_RESPOND) {
        pa_respond_result();
    }
    pa_home_refresh(ch, &tr);
    if (ch & (PA_CH_TASKS | PA_CH_CLOCK | PA_CH_CONN | PA_CH_RESPOND)) {
        pa_tasks_refresh();
        if (g_pa.detail.open) {
            pa_detail_refresh();
        }
    }
    if (ch & (PA_CH_QUOTAS | PA_CH_CLOCK | PA_CH_CONN)) {
        pa_quotas_refresh();
    }
    if (ch & PA_CH_NOTIFY) {
        pa_overlay_refresh(); /* wakes the screen itself when it shows a card */
    } else if (ch & (PA_CH_TASKS | PA_CH_RESPOND)) {
        pa_overlay_tasks_changed();
    }
    if (ch & (PA_CH_CONN | PA_CH_OTA)) {
        pa_overlay_conn();
    }
    if (ch & PA_CH_CONN) {
        if (g_pa.model.conn == PA_CONN_PROVISIONING) {
            pa_ui_wake();
        }
        pa_prov_refresh();
    }
    if (g_pa.pwr == PA_PWR_AMBIENT) {
        pa_ambient_tick();
    }
    status_refresh();
    hdr_refresh();
    pa_prov_refresh();
    pa_voice_refresh();
}

void pa_ui_refresh_chrome(void)
{
    status_refresh();
    hdr_refresh();
    pa_prov_refresh();
    pa_voice_refresh();
}

static void scr_gesture(lv_event_t *e)
{
    (void)e;
    lv_display_trigger_activity(g_pa.disp);
}

void pa_ui_create(void)
{
    const pa_layout_t *L = &g_pa.L;
    g_pa.scr = lv_display_get_screen_active(g_pa.disp);
    lv_obj_t *scr = g_pa.scr;
    lv_obj_clean(scr);
    pa_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    pa_text_color(scr, lv_color_hex(PA_C_TEXT), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr, scr_gesture, LV_EVENT_PRESSED, NULL);

    g_pa.root = pa_box(scr);
    lv_obj_set_size(g_pa.root, L->w, L->h);

    g_pa.tv = lv_tileview_create(g_pa.root);
    lv_obj_set_size(g_pa.tv, L->w, L->h);
    lv_obj_set_style_bg_opa(g_pa.tv, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(g_pa.tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_t *tiles[PA_PAGE_COUNT];
    for (uint8_t i = 0; i < PA_PAGE_COUNT; i++) {
        lv_dir_t dir = (i == 0 ? LV_DIR_RIGHT : i == PA_PAGE_COUNT - 1 ? LV_DIR_LEFT : LV_DIR_HOR);
        tiles[i] = lv_tileview_add_tile(g_pa.tv, i, 0, dir);
        lv_obj_set_scrollbar_mode(tiles[i], LV_SCROLLBAR_MODE_OFF);
    }
    lv_obj_add_event_cb(g_pa.tv, tv_changed, LV_EVENT_VALUE_CHANGED, NULL);

    pa_home_create(tiles[PA_PAGE_HOME]);
    pa_voice_attach_home(tiles[PA_PAGE_HOME]);
    pa_tasks_create(tiles[PA_PAGE_TASKS]);
    pa_quotas_create(tiles[PA_PAGE_QUOTAS]);

    for (int i = 0; i < PA_PAGE_COUNT; i++) {
        g_pa.dots[i] = pa_box(g_pa.root);
        lv_obj_set_style_radius(g_pa.dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(g_pa.dots[i], LV_OPA_COVER, 0);
    }
    status_create(g_pa.root);
    pa_detail_create(g_pa.root);
    pa_voice_attach_detail(g_pa.detail.root);
    hdr_create();
    pa_overlay_create();
    pa_ambient_create();
    pa_prov_create();
    pa_voice_create();
    place_dots();

    g_pa.anim_timer = lv_timer_create(anim_timer_cb, PEBBLE_CFG_ANIM_PERIOD_MS, NULL);
    g_pa.sec_timer = lv_timer_create(sec_timer_cb, 1000, NULL);
    pa_ui_apply_settings();
    pa_power_poll(true);
    pa_ui_sync();
}
