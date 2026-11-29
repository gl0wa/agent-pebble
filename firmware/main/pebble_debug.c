/*
 * Development helpers behind the USB console:
 *   pebble.bench    - render throughput: full-screen and small-area redraws per second
 *   pebble.selftest - erase/write/read one sector of the `assets` partition above 16 MB
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_flash.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "pebble_platform.h"

#define BENCH_MS 3000

/*
 * Frame-rate benchmark through the normal LVGL task: a timer invalidates an area every
 * millisecond and we count completed refreshes. The result is capped by the display refresh
 * period (LV_DEF_REFR_PERIOD, 15 ms -> ~66 fps).
 */
static lv_area_t s_bench_area;
static volatile uint32_t s_bench_frames;

static void bench_invalidate_cb(lv_timer_t *t)
{
    lv_display_trigger_activity(NULL); /* keep the app from dimming (it stops redraws when dim) */
    lv_obj_invalidate_area(lv_screen_active(), &s_bench_area);
}

static void bench_refr_cb(lv_event_t *e)
{
    s_bench_frames++;
}

static float bench_area(lv_display_t *disp, const lv_area_t *area)
{
    pebble_lvgl_lock();
    lv_display_trigger_activity(disp);
    pebble_lvgl_unlock();
    vTaskDelay(pdMS_TO_TICKS(1500)); /* let the app wake the panel if it was dimmed or off */

    pebble_lvgl_lock();
    s_bench_area = *area;
    s_bench_frames = 0;
    lv_display_add_event_cb(disp, bench_refr_cb, LV_EVENT_REFR_READY, NULL);
    lv_timer_t *t = lv_timer_create(bench_invalidate_cb, 1, NULL);
    int64_t t0 = esp_timer_get_time();
    pebble_lvgl_unlock();

    vTaskDelay(pdMS_TO_TICKS(BENCH_MS));

    pebble_lvgl_lock();
    uint32_t frames = s_bench_frames;
    int64_t dt = esp_timer_get_time() - t0;
    lv_timer_delete(t);
    lv_display_remove_event_cb_with_user_data(disp, bench_refr_cb, NULL);
    pebble_lvgl_unlock();
    return dt > 0 ? frames * 1e6f / dt : 0;
}

char *pebble_debug_bench(void)
{
    lv_display_t *disp = lv_display_get_default();
    if (!disp) {
        return strdup("{\"error\":\"no display\"}");
    }
    int32_t w = lv_display_get_horizontal_resolution(disp);
    int32_t h = lv_display_get_vertical_resolution(disp);
    lv_area_t full = {0, 0, w - 1, h - 1};
    lv_area_t small = {w / 2 - 60, h / 2 - 60, w / 2 + 59, h / 2 + 59};
    float fps_full = bench_area(disp, &full);
    float fps_small = bench_area(disp, &small);
    char *out = malloc(128);
    if (out) {
        snprintf(out, 128, "{\"full_fps\":%.1f,\"small_120px_fps\":%.1f,\"cap_fps\":%d}", fps_full, fps_small,
                 1000 / LV_DEF_REFR_PERIOD);
    }
    return out;
}

char *pebble_debug_flash_selftest(void)
{
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, "assets");
    if (!p) {
        return strdup("{\"error\":\"no assets partition\"}");
    }
    const uint32_t boundary = 16 * 1024 * 1024;
    if (p->address + p->size <= boundary) {
        return strdup("{\"error\":\"assets does not cross 16 MB\"}");
    }
    /* Test the first sector above 16 MB and the last sector of the flash. */
    uint32_t offs[2] = {boundary - p->address, p->size - 4096};
    uint8_t *wr = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL);
    uint8_t *rd = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL);
    bool ok = wr && rd;
    for (int k = 0; ok && k < 2; k++) {
        for (int i = 0; i < 4096; i++) {
            wr[i] = (uint8_t)(i * 7 + k * 13 + (offs[k] >> 12));
        }
        ok = esp_partition_erase_range(p, offs[k], 4096) == ESP_OK &&
             esp_partition_write(p, offs[k], wr, 4096) == ESP_OK &&
             esp_partition_read(p, offs[k], rd, 4096) == ESP_OK && memcmp(wr, rd, 4096) == 0;
        /* Below-boundary alias check: the same data must NOT show up 16 MB lower. */
        if (ok && p->address + offs[k] >= boundary) {
            uint32_t alias = p->address + offs[k] - boundary;
            ok = esp_flash_read(NULL, rd, alias, 4096) == ESP_OK && memcmp(wr, rd, 4096) != 0;
        }
        esp_partition_erase_range(p, offs[k], 4096);
    }
    free(wr);
    free(rd);
    char *out = malloc(128);
    if (out) {
        snprintf(out, 128, "{\"assets_addr\":%" PRIu32 ",\"assets_size\":%" PRIu32 ",\"above_16mb_rw\":%s}",
                 p->address, p->size, ok ? "true" : "false");
    }
    return out;
}
