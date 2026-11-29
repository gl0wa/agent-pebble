/*
 * Minimal AXP2101 driver. Register map from the X-Powers AXP2101 datasheet
 * (status 0x00/0x01, fuel gauge 0xA4, IRQ enable 0x40.., IRQ status 0x48..).
 * Rails are left as configured by the PMU's OTP/factory defaults on purpose:
 * they feed the panel, touch and codecs.
 *
 * SPDX-License-Identifier: MIT
 */
#include "axp2101.h"
#include "esp_check.h"
#include "esp_log.h"

#define AXP_ADDR            0x34
#define REG_STATUS1         0x00
#define REG_STATUS2         0x01
#define REG_CHIP_ID         0x03
#define REG_GAUGE_CTRL      0x18
#define REG_PWROFF_EN       0x22
#define REG_PWRKEY_LEVELS   0x27
#define REG_ADC_EN          0x30
#define REG_ADC_VBAT_H      0x34
#define REG_ADC_VBUS_H      0x38
#define REG_ADC_VSYS_H      0x3A
#define REG_IRQ_EN1         0x41
#define REG_IRQ_STS0        0x48
#define REG_IRQ_STS1        0x49
#define REG_IRQ_STS2        0x4A
#define REG_BAT_PERCENT     0xA4

#define STS1_VBUS_GOOD      (1 << 5)
#define STS1_BAT_PRESENT    (1 << 3)
#define GAUGE_EN            (1 << 3)
#define IRQ1_PKEY_SHORT     (1 << 3)
#define PWROFF_LONGPRESS_EN (1 << 1) /* PWRON held > OFFLEVEL powers off ... */
#define PWROFF_LONGPRESS_RESTART (1 << 0) /* ... or restarts, if this bit is set */
#define ADC_VBAT_VBUS_VSYS  0x0D       /* bits 0 (VBAT), 2 (VBUS), 3 (VSYS) */

static const char *TAG = "axp2101";
static i2c_master_dev_handle_t s_dev;
static uint8_t s_pwroff_reg, s_pwrkey_reg;

void axp2101_pwrkey_regs(uint8_t *pwroff_en, uint8_t *levels)
{
    *pwroff_en = s_pwroff_reg;
    *levels = s_pwrkey_reg;
}

static esp_err_t rd(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 50);
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, 2, 50);
}

esp_err_t axp2101_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");

    uint8_t id = 0, v = 0;
    ESP_RETURN_ON_ERROR(rd(REG_CHIP_ID, &id), TAG, "no PMU at 0x34");
    ESP_LOGI(TAG, "chip id 0x%02x", id);

    /* Fuel gauge on (usually already enabled by OTP). */
    if (rd(REG_GAUGE_CTRL, &v) == ESP_OK && !(v & GAUGE_EN)) {
        wr(REG_GAUGE_CTRL, v | GAUGE_EN);
    }
    /* Latch PWR-key short presses in the IRQ status (the IRQ line is not routed; we poll). */
    if (rd(REG_IRQ_EN1, &v) == ESP_OK) {
        wr(REG_IRQ_EN1, v | IRQ1_PKEY_SHORT);
    }
    /* Long press must keep powering the device off, as on the factory firmware. We never write
     * these registers; just report if the OTP defaults would not power off. */
    if (rd(REG_PWROFF_EN, &v) == ESP_OK) {
        uint8_t lv = 0;
        rd(REG_PWRKEY_LEVELS, &lv);
        static const uint8_t off_s[] = {4, 6, 8, 10};
        bool off = (v & PWROFF_LONGPRESS_EN) && !(v & PWROFF_LONGPRESS_RESTART);
        ESP_LOG_LEVEL(off ? ESP_LOG_INFO : ESP_LOG_WARN, TAG, "PWR key long press %u s: %s (0x22=0x%02x 0x27=0x%02x)",
                      off_s[(lv >> 2) & 3], off ? "power off" : "NOT power off", v, lv);
        s_pwroff_reg = v;
        s_pwrkey_reg = lv;
    }
    if (rd(REG_ADC_EN, &v) == ESP_OK && (v & ADC_VBAT_VBUS_VSYS) != ADC_VBAT_VBUS_VSYS) {
        wr(REG_ADC_EN, v | ADC_VBAT_VBUS_VSYS);
    }
    wr(REG_IRQ_STS0, 0xFF);
    wr(REG_IRQ_STS1, 0xFF);
    wr(REG_IRQ_STS2, 0xFF);
    return ESP_OK;
}

esp_err_t axp2101_read_state(axp2101_state_t *out)
{
    uint8_t s1, s2, pct = 0;
    ESP_RETURN_ON_ERROR(rd(REG_STATUS1, &s1), TAG, "status1");
    ESP_RETURN_ON_ERROR(rd(REG_STATUS2, &s2), TAG, "status2");
    out->battery_present = s1 & STS1_BAT_PRESENT;
    out->vbus_good = s1 & STS1_VBUS_GOOD;
    out->charging = ((s2 >> 5) & 0x3) == 0x1;
    out->charge_done = (s2 & 0x7) == 0x4;
    out->percent = -1;
    if (out->battery_present && rd(REG_BAT_PERCENT, &pct) == ESP_OK && pct <= 100) {
        out->percent = (int8_t)pct;
    }
    return ESP_OK;
}

bool axp2101_take_short_press(void)
{
    uint8_t v = 0;
    if (rd(REG_IRQ_STS1, &v) != ESP_OK || !(v & IRQ1_PKEY_SHORT)) {
        return false;
    }
    wr(REG_IRQ_STS1, IRQ1_PKEY_SHORT); /* write-1-to-clear */
    return true;
}

static int read_mv(uint8_t reg_h, uint8_t mask)
{
    uint8_t h = 0, l = 0;
    if (rd(reg_h, &h) != ESP_OK || rd(reg_h + 1, &l) != ESP_OK) {
        return -1;
    }
    return ((h & mask) << 8) | l;
}

void axp2101_read_mv(int *vbat, int *vbus, int *vsys)
{
    *vbat = read_mv(REG_ADC_VBAT_H, 0x1F);
    *vbus = read_mv(REG_ADC_VBUS_H, 0x3F);
    *vsys = read_mv(REG_ADC_VSYS_H, 0x3F);
}
