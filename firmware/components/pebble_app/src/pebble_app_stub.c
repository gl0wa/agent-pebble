/* Temporary stub so firmware and simulator can link before the real app core lands.
 * The UI/app-core work replaces this file. SPDX-License-Identifier: MIT */
#include "pebble_app.h"

static lv_obj_t *s_label;
static const pebble_hal_t *s_hal;

void pebble_app_init(lv_display_t *disp, const pebble_hal_t *hal)
{
    s_hal = hal;
    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    s_label = lv_label_create(scr);
    lv_obj_set_style_text_color(s_label, lv_color_white(), 0);
    lv_label_set_text(s_label, "AgentPebble");
    lv_obj_center(s_label);
}

void pebble_app_on_message(const char *json, size_t len) { (void)json; (void)len; }

void pebble_app_on_connection(pebble_conn_state_t state, const char *detail)
{
    static const char *names[] = {"No Wi-Fi", "Searching", "Connecting", "Connected", "Auth failed", "Updating"};
    if (s_label && (unsigned)state < sizeof(names) / sizeof(names[0])) {
        lv_label_set_text_fmt(s_label, "AgentPebble\n%s%s%s", names[state], detail ? "\n" : "", detail ? detail : "");
    }
}

void pebble_app_on_ota_progress(uint8_t percent) { (void)percent; }
void pebble_app_on_button(void) {}
