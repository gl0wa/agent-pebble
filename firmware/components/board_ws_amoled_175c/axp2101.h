/* Minimal AXP2101 PMU access: battery, charger, PWR key. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    bool battery_present;
    bool vbus_good;
    bool charging;
    bool charge_done;
    int8_t percent; /* -1 if no battery */
} axp2101_state_t;

esp_err_t axp2101_init(i2c_master_bus_handle_t bus);
esp_err_t axp2101_read_state(axp2101_state_t *out);
/* Returns true once per short press of the PWR key (latched IRQ status, cleared on read). */
bool axp2101_take_short_press(void);
/* ADC voltages in mV (-1 on error). The AXP2101 has no current ADC. */
void axp2101_read_mv(int *vbat, int *vbus, int *vsys);
/* Raw PWROFF_EN (0x22) and PWRON level (0x27) registers as read at init. */
void axp2101_pwrkey_regs(uint8_t *pwroff_en, uint8_t *levels);
