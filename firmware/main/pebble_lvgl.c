/*
 * LVGL thread and lock. LVGL is built with LV_USE_OS = FreeRTOS, so lv_lock()/lv_unlock() (a
 * recursive mutex that lv_timer_handler also takes) is THE UI lock. Every pebble_app_* call goes
 * through the wrappers below or runs on the LVGL task itself.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "pebble_board.h"
#include "pebble_platform.h"

#define LVGL_TASK_STACK  (12 * 1024)
#define LVGL_TASK_PRIO   4
#define LVGL_TASK_CORE   1
#define DEFAULT_BRIGHTNESS 80

static const char *TAG = "lvgl";

static pebble_conn_state_t s_conn = PEBBLE_CONN_NO_WIFI;
static char s_conn_detail[64];
static bool s_has_detail;
static bool s_ota;
static char s_prov_detail[48]; /* non-empty while BLE provisioning owns the connection screen */
static volatile int s_ota_pct = -1;
static int s_ota_pct_shown = -1;

static void ota_progress_timer_cb(lv_timer_t *t);

/* Render statistics for GET /info: frames rendered and time spent rendering + flushing. */
static volatile uint32_t s_frames;
static volatile int64_t s_loop_us; /* last pass of the LVGL loop (OTA validity health) */
static volatile uint64_t s_render_us;
static int64_t s_render_t0;

static void render_stats_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_RENDER_START) {
        s_render_t0 = esp_timer_get_time();
    } else {
        s_frames++;
        s_render_us += esp_timer_get_time() - s_render_t0;
    }
}

int64_t pebble_lvgl_last_loop_us(void)
{
    return s_loop_us;
}

void pebble_lvgl_stats(uint32_t *frames, uint32_t *render_ms)
{
    *frames = s_frames;
    *render_ms = (uint32_t)(s_render_us / 1000);
}

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void pebble_lvgl_lock(void)
{
    lv_lock();
}

void pebble_lvgl_unlock(void)
{
    lv_unlock();
}

static void on_button(void)
{
    static const char frame[] = "{\"t\":\"log\",\"lvl\":\"I\",\"tag\":\"button\",\"msg\":\"Display lock key\"}";
    pebble_bridge_send(frame, sizeof(frame) - 1);
    pebble_app_on_button();
}

static void on_ptt(bool pressed)
{
    pebble_app_on_ptt(pressed);
}

/* LVGL, the board display glue and the app core are all initialised on the LVGL task, so the
 * UI build-up runs on its (large) stack and every LVGL call stays on one thread. */
static void lvgl_task(void *arg)
{
    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_lock();
    lv_display_t *disp = pebble_board_lvgl_init();
    pebble_board_set_button_cb(on_button);
    pebble_board_set_ptt_cb(on_ptt);
    pebble_app_init(disp, pebble_hal());
    pebble_app_on_connection(s_conn, NULL);
    lv_timer_create(ota_progress_timer_cb, 200, NULL);
    lv_display_add_event_cb(disp, render_stats_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, render_stats_cb, LV_EVENT_RENDER_READY, NULL);
    /* Draw the first frame before lighting the panel (its RAM holds noise after power-up). */
    lv_refr_now(disp);
    lv_unlock();
    pebble_power_on_display(DEFAULT_BRIGHTNESS);
    xTaskNotifyGive((TaskHandle_t)arg);

    for (;;) {
        uint32_t next = lv_timer_handler(); /* takes lv_lock internally */
        s_loop_us = esp_timer_get_time();
        if (next == LV_NO_TIMER_READY || next > 30) {
            next = 30;
        } else if (next < 2) {
            next = 2;
        }
        vTaskDelay(pdMS_TO_TICKS(next));
    }
}

void pebble_lvgl_start(void)
{
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", LVGL_TASK_STACK, xTaskGetCurrentTaskHandle(), LVGL_TASK_PRIO, NULL,
                            LVGL_TASK_CORE);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); /* UI is up; later wrappers may take the lock */
    ESP_LOGI(TAG, "started, internal free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

void pebble_ui_connection(pebble_conn_state_t state, const char *detail)
{
    lv_lock();
    bool same = state == s_conn && ((!detail && !s_has_detail) ||
                                    (detail && s_has_detail && strcmp(detail, s_conn_detail) == 0));
    s_conn = state;
    s_has_detail = detail != NULL;
    strlcpy(s_conn_detail, detail ? detail : "", sizeof(s_conn_detail));
    if (!same && !s_ota && !s_prov_detail[0]) {
        pebble_app_on_connection(state, detail);
    }
    lv_unlock();
}

void pebble_ui_provisioning(const char *detail)
{
    lv_lock();
    strlcpy(s_prov_detail, detail ? detail : "", sizeof(s_prov_detail));
    if (!s_ota) {
        if (s_prov_detail[0]) {
            pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, s_prov_detail);
        } else {
            pebble_app_on_connection(s_conn, s_has_detail ? s_conn_detail : NULL);
        }
    }
    lv_unlock();
}

void pebble_ui_ota_begin(void)
{
    lv_lock();
    s_ota = true;
    s_ota_pct = 0;
    s_ota_pct_shown = 0;
    pebble_app_on_connection(PEBBLE_CONN_UPDATING, NULL);
    pebble_app_on_ota_progress(0);
    lv_unlock();
}

/* Called per received chunk by the OTA handler. It must not wait for the UI lock: during flash
 * writes rendering crawls, and a blocked upload stalls TCP. The LVGL task picks the value up. */
void pebble_ui_ota_progress(uint8_t percent)
{
    s_ota_pct = percent;
}

static void ota_progress_timer_cb(lv_timer_t *t)
{
    int pct = s_ota_pct;
    if (s_ota && pct >= 0 && pct != s_ota_pct_shown) {
        s_ota_pct_shown = pct;
        pebble_app_on_ota_progress((uint8_t)pct);
    }
}

void pebble_ui_ota_end(void)
{
    lv_lock();
    s_ota = false;
    if (s_prov_detail[0]) {
        pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, s_prov_detail);
    } else {
        pebble_app_on_connection(s_conn, s_has_detail ? s_conn_detail : NULL);
    }
    lv_unlock();
}
