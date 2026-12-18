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
#include <stdlib.h>
#include <string.h>
#include "pebble_board.h"
#include "pebble_app.h"
#include "axp2101.h"
#include "board_priv.h"

#include "bsp/esp32_s3_touch_amoled_1_75c.h"
#include "bsp/touch.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LCD_W           BSP_LCD_H_RES
#define LCD_H           BSP_LCD_V_RES
#define DRAW_BUF_LINES  32 /* even, so chunked areas stay even-aligned */
#define POWER_POLL_MS   1000
#define BUTTON_POLL_MS  40
#define FLUSH_TIMEOUT_MS 200
#define IMU_POLL_MS     40   /* 25 Hz */
#define KV_REFRESH_MS   2000
#define DEFAULT_VOLUME  60
/* CO5300 over QSPI: a DCS command is sent as opcode 0x02, then the command in bits 15..8. */
#define QSPI_CMD(c)     ((0x02 << 24) | ((c) << 8))
#define DCS_SLPIN       0x10
#define DCS_SLPOUT      0x11
#define DCS_DISPOFF     0x28
#define DCS_DISPON      0x29
#define SLEEP_GAP_MS    120  /* minimum time between SLPOUT and the next SLPIN */

static const char *TAG = "board";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_touch_handle_t s_tp;
static bool s_pmu_ok;
static volatile bool s_touch_irq;
static SemaphoreHandle_t s_flush_done;
static void (*s_button_cb)(void);
static void (*s_ptt_cb)(bool pressed);
static const pebble_hal_t *s_hal;
static bool s_audio_ok, s_imu_ok;
static bool s_pickup_wake = true;
static bool s_panel_asleep;
static int64_t s_slpout_us;

static int audio_volume(void);
static int kv_int(const char *key, int def);
static int s_audio_heap; /* internal RAM taken by the audio init */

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

#if CONFIG_PM_ENABLE
    /* Automatic light sleep (panel off): a touch must wake the CPU. CST9217 INT is active low. */
    if (s_tp) {
        gpio_wakeup_enable(BSP_LCD_TOUCH_INT, GPIO_INTR_LOW_LEVEL);
        esp_sleep_enable_gpio_wakeup();
    }
#endif
    size_t heap0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    err = board_audio_init(bsp_i2c_get_handle(), audio_volume, kv_int);
    s_audio_heap = (int)(heap0 - heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    s_audio_ok = (err == ESP_OK);
    if (!s_audio_ok) {
        ESP_LOGW(TAG, "audio not available: %s", esp_err_to_name(err));
    }
    err = board_imu_init(bsp_i2c_get_handle());
    s_imu_ok = (err == ESP_OK);
    if (!s_imu_ok) {
        ESP_LOGW(TAG, "IMU not available: %s", esp_err_to_name(err));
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

/* BOOT key (GPIO0, active low, external pull-up): hold-to-speak. Two equal samples debounce it.
 * GPIO0 is a strapping pin, which only matters at reset (held low = download mode). */
#define BOOT_KEY_GPIO    GPIO_NUM_0
#define BOOT_KEY_POLL_MS 20

static void boot_key_timer_cb(lv_timer_t *t)
{
    static bool down, last, talking;
    static uint32_t pressed_at;
    bool now = gpio_get_level(BOOT_KEY_GPIO) == 0;
    if (now == last && now != down) {
        down = now;
        ESP_LOGI(TAG, "BOOT key %s", down ? "down" : "up");
        if (down) {
            pressed_at = lv_tick_get();
        } else if (talking) {
            s_ptt_cb(false);
            talking = false;
        } else if (s_button_cb) {
            s_button_cb();
        }
    }
    /* A short lower-key press locks without opening the microphone. */
    if (down && now && !talking && s_ptt_cb && lv_tick_elaps(pressed_at) >= 220) {
        talking = true;
        s_ptt_cb(true);
    }
    last = now;
}

static void boot_key_init(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOOT_KEY_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    if (gpio_config(&io) == ESP_OK) {
        lv_timer_create(boot_key_timer_cb, BOOT_KEY_POLL_MS, NULL);
    }
}

static void pmu_timer_cb(lv_timer_t *t)
{
    static uint32_t elapsed;
    if (!s_pmu_ok) {
        return;
    }
    if (axp2101_take_short_press()) {
        ESP_LOGI(TAG, "PWR key short press");
        if (!pebble_app_on_speak() && s_button_cb) {
            s_button_cb();
        }
    }
    elapsed += BUTTON_POLL_MS;
    if (elapsed >= POWER_POLL_MS) {
        elapsed = 0;
        power_poll();
    }
}

/* ------------------------------------------------------------- settings */

static int kv_int(const char *key, int def)
{
    char buf[16];
    if (!s_hal || !s_hal->kv_get || !s_hal->kv_get(key, buf, sizeof(buf)) || !buf[0]) {
        return def;
    }
    if (strcmp(buf, "true") == 0 || strcmp(buf, "on") == 0) {
        return 1;
    }
    if (strcmp(buf, "false") == 0 || strcmp(buf, "off") == 0) {
        return 0;
    }
    char *end;
    long v = strtol(buf, &end, 10);
    return end == buf ? def : (int)v;
}

static int audio_volume(void)
{
    int v = kv_int("volume", DEFAULT_VOLUME);
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

static void play_sound(pebble_sound_t s)
{
    board_audio_play(s);
}

/* ------------------------------------------------------------------- IMU */

static void imu_timer_cb(lv_timer_t *t)
{
    static uint32_t since_kv = KV_REFRESH_MS;
    since_kv += IMU_POLL_MS;
    if (since_kv >= KV_REFRESH_MS) {
        since_kv = 0;
        s_pickup_wake = kv_int("pickup_wake", 1) != 0;
    }
    if (board_imu_poll(s_pickup_wake)) {
        ESP_LOGI(TAG, "pick-up wake");
        pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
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
    boot_key_init();
    if (s_imu_ok) {
        lv_timer_create(imu_timer_cb, IMU_POLL_MS, NULL);
    }
    return disp;
}

/* -------------------------------------------------------------------- HAL */

static void panel_cmd(uint8_t cmd)
{
    esp_lcd_panel_io_tx_param(s_io, QSPI_CMD(cmd), NULL, 0);
}

/* Panel off = display off + sleep-in (the AMOLED then draws ~nothing; touch stays powered so a tap
 * still wakes the device). The driver's own disp_sleep() enters deep standby, which needs a reset
 * and the 1.2 s init sequence to leave, so plain DCS sleep is used instead (wake in ~10 ms).
 * Called by the app on the LVGL thread. */
static void set_brightness(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (percent == 0) {
        if (!s_panel_asleep) {
            bsp_display_brightness_set(0);
            panel_cmd(DCS_DISPOFF);
            int64_t since = (esp_timer_get_time() - s_slpout_us) / 1000;
            if (since < SLEEP_GAP_MS) {
                vTaskDelay(pdMS_TO_TICKS(SLEEP_GAP_MS - since));
            }
            panel_cmd(DCS_SLPIN);
            s_panel_asleep = true;
            ESP_LOGI(TAG, "panel sleep");
        }
        return;
    }
    if (s_panel_asleep) {
        panel_cmd(DCS_SLPOUT);
        s_slpout_us = esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(10));
        panel_cmd(DCS_DISPON);
        s_panel_asleep = false;
        lv_obj_invalidate(lv_screen_active()); /* the panel RAM may not have kept frames sent while asleep */
        ESP_LOGI(TAG, "panel wake");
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
    hal->info.has_haptics = false;
    hal->info.has_speaker = s_audio_ok;
    hal->info.upper_right_speak_key = true;
    hal->info.has_mic = s_audio_ok && board_audio_has_mic();
    hal->info.has_imu = s_imu_ok;
    hal->set_brightness = set_brightness;
    hal->get_power = s_pmu_ok ? get_power : NULL;
    hal->play_sound = s_audio_ok ? play_sound : NULL;
    hal->mic_capture = hal->info.has_mic ? board_audio_mic : NULL;
    hal->mic_level = hal->info.has_mic ? board_audio_mic_level : NULL;
    hal->audio_stream = s_audio_ok ? board_audio_stream : NULL;
    s_hal = hal; /* kv_get is filled in by the platform afterwards; read it lazily */
}

void pebble_board_audio_rx(const uint8_t *data, size_t len)
{
    if (s_audio_ok) {
        board_audio_rx(data, len);
    }
}

void pebble_board_set_mic_sink(bool (*sink)(const void *pcm, size_t len))
{
    board_audio_set_sink(sink);
}

void pebble_board_set_ptt_cb(void (*cb)(bool pressed))
{
    s_ptt_cb = cb;
}

void pebble_board_set_button_cb(void (*cb)(void))
{
    s_button_cb = cb;
}

void pebble_board_info_json(cJSON *o)
{
    if (s_pmu_ok) {
        int vbat, vbus, vsys;
        axp2101_read_mv(&vbat, &vbus, &vsys);
        uint8_t pwroff, levels;
        axp2101_pwrkey_regs(&pwroff, &levels);
        cJSON *p = cJSON_AddObjectToObject(o, "pmu");
        cJSON_AddNumberToObject(p, "vbat_mv", vbat);
        cJSON_AddNumberToObject(p, "vbus_mv", vbus);
        cJSON_AddNumberToObject(p, "vsys_mv", vsys);
        cJSON_AddNumberToObject(p, "pwroff_en", pwroff);
        cJSON_AddNumberToObject(p, "pwrkey_levels", levels);
    }
    cJSON_AddBoolToObject(o, "panel_asleep", s_panel_asleep);
    cJSON *a = cJSON_AddObjectToObject(o, "audio");
    cJSON_AddBoolToObject(a, "ok", s_audio_ok);
    cJSON_AddNumberToObject(a, "volume", audio_volume());
    cJSON_AddNumberToObject(a, "internal_ram", s_audio_heap);
    if (s_audio_ok) {
        board_audio_json(a);
    }
    board_imu_json(o);
    cJSON_AddBoolToObject(cJSON_GetObjectItem(o, "imu"), "pickup_wake", s_pickup_wake);
}

bool pebble_board_debug_reg(const char *dev, uint8_t reg, int val, uint8_t *out)
{
    return strcmp(dev, "imu") == 0 && board_imu_reg(reg, val, out);
}
