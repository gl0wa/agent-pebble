/*
 * QMI8658 accelerometer (I2C 0x6B on the shared bus) for pick-up-to-wake.
 *
 * The accelerometer runs alone at 31.25 Hz (gyro off). board_imu_poll() is called
 * at 25 Hz from an LVGL timer, so a wake is delivered on the LVGL thread with the lock held.
 *
 * Detection is orientation based, which ignores desk vibrations and typing (they shake the
 * device but do not tilt it):
 *   - `fast` is a short low-pass of the gravity vector (~0.1 s);
 *   - `rest` follows `fast` slowly, but only while the device is still (no jerk for ~1 s);
 *   - a wake fires when the angle between `fast` and `rest` exceeds PICKUP_DEG for PICKUP_N
 *     consecutive samples, at most once per COOLDOWN_MS, after which `rest` is re-based.
 * The register-level any-motion engine (CTRL9 commands) was not used: polling one 6-byte read
 * 25 times a second costs ~1 % of one core and needs no INT1 routing assumptions.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <string.h>
#include "board_priv.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define QMI_ADDR        0x6B
#define REG_WHO_AM_I    0x00
#define REG_CTRL1       0x02
#define REG_CTRL2       0x03
#define REG_CTRL7       0x08
#define REG_AX_L        0x35
#define REG_RESET       0x60
#define WHO_AM_I_VAL    0x05

#define CTRL1_AUTO_INC  0x40       /* little endian, address auto-increment, oscillator on */
#define CTRL2_2G_31HZ   0x08       /* +-2 g, 31.25 Hz ODR */
#define CTRL7_ACC_EN    0x01
#define CTRL7_GYR_EN    0x02
#define REG_TIMESTAMP_L 0x30
#define LSB_PER_G       16384.0f

#define PICKUP_DEG      28.0f
#define PICKUP_N        3          /* ~120 ms above the threshold */
#define STILL_JERK_G    0.04f
#define STILL_N         25         /* ~1 s without jerk before `rest` adapts */
#define COOLDOWN_MS     3000

static const char *TAG = "imu";
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static float s_fast[3], s_rest[3], s_last[3];
static int s_over, s_still, s_samples;
static int64_t s_last_wake_us;
static uint32_t s_wakes;
static float s_angle;

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(s_dev, b, 2, 50);
}

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, 50);
}

/* True if the sample timestamp advances (the sensor is producing data). */
static bool sampling(void)
{
    uint8_t a = 0, b = 0;
    rd(REG_TIMESTAMP_L, &a, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    rd(REG_TIMESTAMP_L, &b, 1);
    return a != b;
}

esp_err_t board_imu_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = QMI_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");
    uint8_t id = 0;
    ESP_RETURN_ON_ERROR(rd(REG_WHO_AM_I, &id, 1), TAG, "no IMU at 0x6B");
    ESP_RETURN_ON_FALSE(id == WHO_AM_I_VAL, ESP_ERR_NOT_FOUND, TAG, "unexpected WHO_AM_I 0x%02x", id);
    wr(REG_RESET, 0xB0);
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_RETURN_ON_ERROR(wr(REG_CTRL1, CTRL1_AUTO_INC), TAG, "ctrl1");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL7, 0x00), TAG, "ctrl7");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL2, CTRL2_2G_31HZ), TAG, "ctrl2");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL7, CTRL7_ACC_EN), TAG, "ctrl7");
    /* On this board the accelerometer alone sometimes does not start after a reset (no samples, the
     * timestamp stays 0). Briefly enabling the gyro as well kicks the sensor engine; then go back. */
    for (int attempt = 0; attempt < 3 && !sampling(); attempt++) {
        ESP_LOGW(TAG, "not sampling, restarting the sensor engine");
        wr(REG_CTRL7, CTRL7_ACC_EN | CTRL7_GYR_EN);
        vTaskDelay(pdMS_TO_TICKS(60));
        wr(REG_CTRL7, CTRL7_ACC_EN);
    }
    s_ok = true;
    ESP_LOGI(TAG, "QMI8658 ready (accel 31 Hz)");
    return ESP_OK;
}

static float norm(const float v[3])
{
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

static float angle_deg(const float a[3], const float b[3])
{
    float na = norm(a), nb = norm(b);
    if (na < 0.2f || nb < 0.2f) {
        return 0;
    }
    float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (na * nb);
    c = c > 1.0f ? 1.0f : c < -1.0f ? -1.0f : c;
    return acosf(c) * 57.29578f;
}

bool board_imu_poll(bool enabled)
{
    uint8_t raw[6];
    if (!s_ok || rd(REG_AX_L, raw, sizeof(raw)) != ESP_OK) {
        return false;
    }
    float a[3];
    for (int i = 0; i < 3; i++) {
        a[i] = (int16_t)(raw[2 * i] | (raw[2 * i + 1] << 8)) / LSB_PER_G;
    }
    if (s_samples++ == 0) {
        memcpy(s_fast, a, sizeof(a));
        memcpy(s_rest, a, sizeof(a));
        memcpy(s_last, a, sizeof(a));
        return false;
    }
    float jerk = fabsf(a[0] - s_last[0]) + fabsf(a[1] - s_last[1]) + fabsf(a[2] - s_last[2]);
    memcpy(s_last, a, sizeof(a));
    for (int i = 0; i < 3; i++) {
        s_fast[i] += (a[i] - s_fast[i]) * 0.5f;
    }
    s_still = jerk < STILL_JERK_G ? s_still + 1 : 0;
    if (s_still >= STILL_N) {
        for (int i = 0; i < 3; i++) {
            s_rest[i] += (s_fast[i] - s_rest[i]) * 0.1f;
        }
    }
    s_angle = angle_deg(s_fast, s_rest);
    s_over = s_angle > PICKUP_DEG ? s_over + 1 : 0;
    if (s_over < PICKUP_N) {
        return false;
    }
    s_over = 0;
    memcpy(s_rest, s_fast, sizeof(s_fast)); /* re-base: the next wake needs a new tilt */
    int64_t now = esp_timer_get_time();
    if (!enabled || now - s_last_wake_us < COOLDOWN_MS * 1000LL) {
        return false;
    }
    s_last_wake_us = now;
    s_wakes++;
    return true;
}

void board_imu_json(cJSON *o)
{
    cJSON *imu = cJSON_AddObjectToObject(o, "imu");
    cJSON_AddBoolToObject(imu, "ok", s_ok);
    if (s_ok) {
        cJSON_AddNumberToObject(imu, "x", lroundf(s_last[0] * 100) / 100.0);
        cJSON_AddNumberToObject(imu, "y", lroundf(s_last[1] * 100) / 100.0);
        cJSON_AddNumberToObject(imu, "z", lroundf(s_last[2] * 100) / 100.0);
        cJSON_AddNumberToObject(imu, "tilt", roundf(s_angle));
        cJSON_AddNumberToObject(imu, "wakes", s_wakes);
    }
}

bool board_imu_reg(uint8_t reg, int val, uint8_t *out)
{
    if (!s_dev) {
        return false;
    }
    if (val >= 0 && wr(reg, (uint8_t)val) != ESP_OK) {
        return false;
    }
    return rd(reg, out, 1) == ESP_OK;
}
