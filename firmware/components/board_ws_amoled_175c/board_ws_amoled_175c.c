/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75C: CO5300 466x466 QSPI AMOLED, CST9217 touch, AXP2101 PMU.
 *
 * Hardware bring-up uses the Waveshare BSP (bsp_i2c_init, bsp_display_new, bsp_touch_new). The LVGL
 * glue is our own: two partial draw buffers in internal DMA RAM, an even-alignment rounder (the
 * CO5300 needs even start and even width/height), a blocking flush wait released by the SPI
 * DMA-done ISR, and an interrupt-gated touch read.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "pebble_board.h"
#include "axp2101.h"

#include "bsp/esp32_s3_touch_amoled_1_75c.h"
#include "bsp/touch.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LCD_W           BSP_LCD_H_RES
#define LCD_H           BSP_LCD_V_RES
#define DRAW_BUF_LINES  32 /* even, so chunked areas stay even-aligned */
#define POWER_POLL_MS   1000
#define BUTTON_POLL_MS  100
#define FLUSH_TIMEOUT_MS 200

static const char *TAG = "board";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_touch_handle_t s_tp;
static bool s_pmu_ok;
static volatile bool s_touch_irq;
static SemaphoreHandle_t s_flush_done;
static void (*s_button_cb)(void);

static portMUX_TYPE s_power_lock = portMUX_INITIALIZER_UNLOCKED;
static pebble_power_t s_power = {.percent = -1};

esp_err_t pebble_board_init(void)
{
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "i2c");

    esp_err_t err = axp2101_init(bsp_i2c_get_handle());
    s_pmu_ok = (err == ESP_OK);
    if (!s_pmu_ok) {
        ESP_LOGW(TAG, "PMU not available: %s", esp_err_to_name(err));
    }

    const bsp_display_config_t disp_cfg = {
        .max_transfer_sz = LCD_W * DRAW_BUF_LINES * 2,
    };
    ESP_RETURN_ON_ERROR(bsp_display_new(&disp_cfg, &s_panel, &s_io), TAG, "panel");
    /* Keep the panel dark until LVGL has drawn the first frame (panel RAM holds noise). */
    bsp_display_brightness_set(0);

    const bsp_display_cfg_t touch_cfg = {
        .touch_flags = {.swap_xy = 0, .mirror_x = 1, .mirror_y = 1},
    };
    err = bsp_touch_new(&touch_cfg, &s_tp);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch not available: %s", esp_err_to_name(err));
        s_tp = NULL;
    }
    return ESP_OK;
}

/* ---------------------------------------------------------------- display */

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_done, &woken);
    return woken == pdTRUE;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    /* LVGL renders little-endian RGB565, the panel wants big-endian. */
    lv_draw_sw_rgb565_swap(px, lv_area_get_size(area));
    if (esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px) != ESP_OK) {
        xSemaphoreGive(s_flush_done); /* nothing queued, so no DMA-done callback will come */
    }
}

/* LVGL's default flush wait busy-spins on a flag. Block on the DMA-done semaphore instead, so the
 * CPU is free while the panel transfer runs, and never wait forever on a lost completion. */
static void flush_wait_cb(lv_display_t *disp)
{
    if (xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(FLUSH_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "flush timeout");
    }
}

static void rounder_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

/* ------------------------------------------------------------------ touch */

static void IRAM_ATTR touch_isr(esp_lcd_touch_handle_t tp)
{
    s_touch_irq = true;
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static bool pressed;
    static uint16_t last_x, last_y;

    /* Only talk I2C after an interrupt, or while a finger is down (to see the release). */
    if (s_touch_irq || pressed) {
        s_touch_irq = false;
        esp_lcd_touch_point_data_t pt = {0};
        uint8_t n = 0;
        bool now = esp_lcd_touch_read_data(s_tp) == ESP_OK &&
                   esp_lcd_touch_get_data(s_tp, &pt, &n, 1) == ESP_OK && n > 0;
        if (now) {
            last_x = pt.x;
            last_y = pt.y;
        }
        if (now != pressed) {
            ESP_LOGI(TAG, "touch %s x=%u y=%u", now ? "down" : "up", last_x, last_y);
        }
        pressed = now;
    }
    data->point.x = last_x;
    data->point.y = last_y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* ------------------------------------------------------------------ power */

static void power_poll(void)
{
    axp2101_state_t st;
    if (!s_pmu_ok || axp2101_read_state(&st) != ESP_OK) {
        return;
    }
    pebble_power_t p = {
        .percent = st.percent,
        .charging = st.charging,
        .usb_powered = st.vbus_good,
    };
    taskENTER_CRITICAL(&s_power_lock);
    s_power = p;
    taskEXIT_CRITICAL(&s_power_lock);
}

static void pmu_timer_cb(lv_timer_t *t)
{
    static uint32_t elapsed;
    if (!s_pmu_ok) {
        return;
    }
    if (axp2101_take_short_press()) {
        ESP_LOGI(TAG, "PWR key short press");
        if (s_button_cb) {
            s_button_cb();
        }
    }
    elapsed += BUTTON_POLL_MS;
    if (elapsed >= POWER_POLL_MS) {
        elapsed = 0;
        power_poll();
    }
}

lv_display_t *pebble_board_lvgl_init(void)
{
    lv_display_t *disp = lv_display_create(LCD_W, LCD_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);

    size_t buf_sz = LCD_W * DRAW_BUF_LINES * 2;
    void *b1 = heap_caps_aligned_alloc(64, buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = heap_caps_aligned_alloc(64, buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b1 || !b2) {
        ESP_LOGE(TAG, "no internal DMA RAM for draw buffers");
        abort();
    }
    lv_display_set_buffers(disp, b1, b2, buf_sz, LV_DISPLAY_RENDER_MODE_PARTIAL);
    s_flush_done = xSemaphoreCreateBinary();
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_flush_wait_cb(disp, flush_wait_cb);
    lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = on_color_trans_done};
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(s_io, &cbs, disp));

    if (s_tp) {
        esp_lcd_touch_register_interrupt_callback(s_tp, touch_isr);
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(indev, disp);
        lv_indev_set_read_cb(indev, touch_read_cb);
    }

    power_poll();
    lv_timer_create(pmu_timer_cb, BUTTON_POLL_MS, NULL);
    return disp;
}

/* -------------------------------------------------------------------- HAL */

static void set_brightness(uint8_t percent)
{
    static bool off;
    if (percent > 100) {
        percent = 100;
    }
    if (percent == 0) {
        bsp_display_brightness_set(0);
        esp_lcd_panel_disp_on_off(s_panel, false);
        off = true;
        return;
    }
    if (off) {
        esp_lcd_panel_disp_on_off(s_panel, true);
        off = false;
    }
    bsp_display_brightness_set(percent);
}

static void get_power(pebble_power_t *out)
{
    taskENTER_CRITICAL(&s_power_lock);
    *out = s_power;
    taskEXIT_CRITICAL(&s_power_lock);
}

void pebble_board_fill_hal(pebble_hal_t *hal)
{
    hal->info.board_id = "ws_amoled_175c";
    hal->info.width = LCD_W;
    hal->info.height = LCD_H;
    hal->info.shape = PEBBLE_SHAPE_ROUND;
    hal->info.has_battery = s_pmu_ok;
    /* Speaker (ES8311), mics (ES7210) and IMU (QMI8658) exist but are not driven yet. */
    hal->info.has_haptics = false;
    hal->info.has_speaker = false;
    hal->info.has_mic = false;
    hal->info.has_imu = false;
    hal->set_brightness = set_brightness;
    hal->get_power = s_pmu_ok ? get_power : NULL;
}

void pebble_board_set_button_cb(void (*cb)(void))
{
    s_button_cb = cb;
}
