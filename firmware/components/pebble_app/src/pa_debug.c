/* SPDX-License-Identifier: MIT */
#include "pa_debug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pa_ui.h"
#include "pebble_app_debug.h"

#define TOUCH_LOG_MIN_MS 250 /* at most 4 touch log frames per second */

static void send_log(const char *tag, const char *msg)
{
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "{\"t\":\"log\",\"lvl\":\"I\",\"tag\":\"%s\",\"msg\":\"%s\"}", tag, msg);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        pa_send(buf, (size_t)n);
    }
}

static const char *code_name(lv_event_code_t c)
{
    switch (c) {
    case LV_EVENT_PRESSED: return "down";
    case LV_EVENT_RELEASED: return "up";
    case LV_EVENT_CLICKED: return "click";
    case LV_EVENT_LONG_PRESSED: return "long";
    case LV_EVENT_GESTURE: return "gesture";
    default: return NULL;
    }
}

static void touch_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    const char *name = code_name(code);
    if (!name) {
        return;
    }
    uint32_t now = pa_ms();
    /* Always report releases (pairs with a rate-limited press); throttle the rest. */
    if (code != LV_EVENT_RELEASED && now - g_pa.touch_log_ms < TOUCH_LOG_MIN_MS) {
        return;
    }
    g_pa.touch_log_ms = now;
    lv_indev_t *in = lv_event_get_target(e);
    lv_point_t p = {0, 0};
    lv_indev_get_point(in, &p);
    char msg[64];
    if (code == LV_EVENT_GESTURE) {
        static const char *const dirs[] = {"none", "left", "right", "?", "top", "?", "?", "?", "bottom"};
        lv_dir_t d = lv_indev_get_gesture_dir(in);
        snprintf(msg, sizeof(msg), "%s %s at %d,%d page %u", name, (unsigned)d <= 8 ? dirs[d] : "?", (int)p.x,
                 (int)p.y, (unsigned)g_pa.page);
    } else {
        snprintf(msg, sizeof(msg), "%s at %d,%d page %u", name, (int)p.x, (int)p.y, (unsigned)g_pa.page);
    }
    send_log("touch", msg);
}

#ifdef PEBBLE_APP_DEBUG_FRAMES
static uint32_t s_dbg, s_inv_n;
static lv_area_t s_inv_u;

static void inv_cb(lv_event_t *e)
{
    const lv_area_t *a = lv_event_get_param(e);
    if (!a) {
        return;
    }
    if (s_inv_n++ == 0) {
        s_inv_u = *a;
    } else {
        s_inv_u.x1 = LV_MIN(s_inv_u.x1, a->x1);
        s_inv_u.y1 = LV_MIN(s_inv_u.y1, a->y1);
        s_inv_u.x2 = LV_MAX(s_inv_u.x2, a->x2);
        s_inv_u.y2 = LV_MAX(s_inv_u.y2, a->y2);
    }
}

static void report_cb(lv_timer_t *t)
{
    (void)t;
    if (s_dbg & 1) {
        char msg[96];
        snprintf(msg, sizeof(msg), "inv %u union %d,%d-%d,%d page %u", (unsigned)s_inv_n, (int)s_inv_u.x1,
                 (int)s_inv_u.y1, (int)s_inv_u.x2, (int)s_inv_u.y2, (unsigned)g_pa.page);
        send_log("dbg", msg);
    }
    s_inv_n = 0;
}
#endif

void pa_debug_init(void)
{
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(in, touch_cb, LV_EVENT_ALL, NULL);
        }
    }
#ifdef PEBBLE_APP_DEBUG_FRAMES
    lv_display_add_event_cb(g_pa.disp, inv_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_timer_create(report_cb, 1000, NULL);
#endif
}

bool pa_debug_frame(const char *json, size_t len)
{
#ifdef PEBBLE_APP_DEBUG_FRAMES
    /* {"t":"_dbg","mask":N}: 1 invalidation report, 2 home, 4 tasks, 8 quotas, 16 open detail,
     * 32 close detail, 64 dismiss notifications, 128 wake (counts as user activity). */
    static const char k_dbg[] = "{\"t\":\"_dbg\",\"mask\":";
    if (len <= sizeof(k_dbg) - 1 || len >= 64 || strncmp(json, k_dbg, sizeof(k_dbg) - 1) != 0) {
        return false;
    }
    s_dbg = (uint32_t)strtoul(json + sizeof(k_dbg) - 1, NULL, 10);
    if (s_dbg & 32) {
        pa_detail_close();
    }
    if (s_dbg & 2) {
        pebble_app_debug_show_page(0);
    }
    if (s_dbg & 4) {
        pebble_app_debug_show_page(1);
    }
    if (s_dbg & 8) {
        pebble_app_debug_show_page(2);
    }
    if (s_dbg & 16) {
        pebble_app_debug_open_detail(NULL);
    }
    if (s_dbg & 64) {
        pebble_app_debug_dismiss();
    }
    if (s_dbg & 128) {
        pa_ui_wake();
    }
    return true;
#else
    (void)json;
    (void)len;
    return false;
#endif
}
