/* M5Stack LCD, touch and PMU integration for AgentPebble.
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "pebble_board.h"

#define DRAW_BUF_LINES 32
#define DRAW_BUF_BYTES (BSP_LCD_H_RES * DRAW_BUF_LINES * sizeof(uint16_t))
#define PMU_ADDR 0x34
#define PMU_CHIP_ID_REG 0x03
#define AXP192_CHIP_ID 0x03
#define AXP2101_CHIP_ID 0x4a

#if CONFIG_IDF_TARGET_ESP32S3
#define BOARD_ID "m5_cores3"
#elif CONFIG_BSP_PMU_AXP2101
#define BOARD_ID "m5_core2_v11"
#else
#define BOARD_ID "m5_core2"
#endif

static const char *TAG = "board_m5";
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_touch_handle_t s_touch;
static i2c_master_dev_handle_t s_pmu;
static SemaphoreHandle_t s_flushed;

static esp_err_t pmu_read(uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(s_pmu, &reg, 1, data, len, 50);
}

esp_err_t pebble_board_init(void)
{
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "I2C");
    const i2c_device_config_t pmu = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PMU_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bsp_i2c_get_handle(), &pmu, &s_pmu), TAG, "PMU");
    uint8_t id;
    ESP_RETURN_ON_ERROR(pmu_read(PMU_CHIP_ID_REG, &id, 1), TAG, "PMU ID");
#if CONFIG_IDF_TARGET_ESP32 && CONFIG_BSP_PMU_AXP192
    const uint8_t expected = AXP192_CHIP_ID;
#else
    const uint8_t expected = AXP2101_CHIP_ID;
#endif
    /* Core2 revisions share an I2C address but have different rail registers. */
    ESP_RETURN_ON_FALSE(id == expected, ESP_ERR_NOT_SUPPORTED, TAG, "PMU does not match %s", BOARD_ID);

    ESP_RETURN_ON_ERROR(bsp_display_brightness_init(), TAG, "backlight init");
    const bsp_display_config_t lcd = {.max_transfer_sz = DRAW_BUF_BYTES};
    ESP_RETURN_ON_ERROR(bsp_display_new(&lcd, &s_panel, &s_io), TAG, "LCD");
    ESP_RETURN_ON_ERROR(bsp_display_backlight_off(), TAG, "backlight off");
    ESP_RETURN_ON_ERROR(bsp_touch_new(NULL, &s_touch), TAG, "touch");
    return ESP_OK;
}

static bool flush_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    BaseType_t higher_priority = pdFALSE;
    xSemaphoreGiveFromISR(s_flushed, &higher_priority);
    return higher_priority == pdTRUE;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LCD draw: %s", esp_err_to_name(err));
        xSemaphoreGive(s_flushed);
    }
}

static void flush_wait(lv_display_t *display)
{
    xSemaphoreTake(s_flushed, portMAX_DELAY);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_point_data_t point;
    uint8_t count = 0;
    if (esp_lcd_touch_read_data(s_touch) == ESP_OK &&
        esp_lcd_touch_get_data(s_touch, &point, &count, 1) == ESP_OK && count) {
        data->point.x = point.x;
        data->point.y = point.y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

lv_display_t *pebble_board_lvgl_init(void)
{
    lv_display_t *display = lv_display_create(BSP_LCD_H_RES, BSP_LCD_V_RES);
    void *buffer = heap_caps_malloc(DRAW_BUF_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_flushed = xSemaphoreCreateBinary();
    if (!display || !buffer || !s_flushed) {
        ESP_LOGE(TAG, "could not allocate LCD resources");
        abort();
    }

    const esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = flush_done};
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(s_io, &callbacks, NULL));
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, DRAW_BUF_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_flush_wait_cb(display, flush_wait);

    lv_indev_t *input = lv_indev_create();
    lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(input, display);
    lv_indev_set_read_cb(input, touch_read);
    return display;
}

static void set_brightness(uint8_t percent)
{
    /* AXP192's minimum backlight voltage still glows, so turn off the panel at zero. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(bsp_display_brightness_set(percent));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_disp_on_off(s_panel, percent != 0));
}

static void get_power(pebble_power_t *out)
{
    *out = (pebble_power_t){.percent = -1};
    if (!s_pmu) {
        return;
    }
    uint8_t status[2];
    if (pmu_read(0x00, status, sizeof(status)) != ESP_OK) {
        return;
    }
#if CONFIG_IDF_TARGET_ESP32 && CONFIG_BSP_PMU_AXP192
    out->usb_powered = (status[0] & (1 << 4)) != 0;
    out->charging = (status[1] & (1 << 6)) != 0;
#else
    out->usb_powered = (status[0] & (1 << 5)) != 0;
    out->charging = ((status[1] >> 5) & 0x3) == 1;
    uint8_t percent;
    if ((status[0] & (1 << 3)) && pmu_read(0xa4, &percent, 1) == ESP_OK && percent <= 100) {
        out->percent = (int8_t)percent;
    }
#endif
}

void pebble_board_fill_hal(pebble_hal_t *hal)
{
    hal->info = (pebble_board_info_t){
        .board_id = BOARD_ID,
        .fw_version = esp_app_get_description()->version,
        .width = BSP_LCD_H_RES,
        .height = BSP_LCD_V_RES,
        .shape = PEBBLE_SHAPE_RECT,
        .has_battery = true,
    };
    hal->set_brightness = set_brightness;
    hal->get_power = get_power;
}

void pebble_board_set_button_cb(void (*cb)(void))
{
    /* Touch is the input source for these ports. */
}
