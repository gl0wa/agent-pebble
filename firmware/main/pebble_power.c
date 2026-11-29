/*
 * Power management: while the panel is off, let the CPU scale down and enter automatic light
 * sleep (CONFIG_PEBBLE_LIGHT_SLEEP). Wi-Fi stays in modem sleep, so the bridge WebSocket stays
 * connected and frames still arrive (one DTIM interval of extra latency). While the panel is on, or
 * while something holds power (OTA), PM locks keep the CPU at full speed and awake, so rendering
 * performance is unchanged.
 *
 * SPDX-License-Identifier: MIT
 */
#include "esp_log.h"
#include "esp_timer.h"
#include "pebble_platform.h"
#if CONFIG_PEBBLE_LIGHT_SLEEP
#include "esp_pm.h"
#include "esp_sleep.h"
#endif

static const char *TAG __attribute__((unused)) = "power";
static bool s_panel_on = true;
static int s_holds;
static int64_t s_off_since_us;
static int64_t s_off_total_us;

#if CONFIG_PEBBLE_LIGHT_SLEEP
static esp_pm_lock_handle_t s_cpu_lock, s_awake_lock;
static bool s_locked;

static void apply(void)
{
    bool want = s_panel_on || s_holds > 0;
    if (!s_cpu_lock || want == s_locked) {
        return;
    }
    if (want) {
        esp_pm_lock_acquire(s_cpu_lock);
        esp_pm_lock_acquire(s_awake_lock);
    } else {
        esp_pm_lock_release(s_awake_lock);
        esp_pm_lock_release(s_cpu_lock);
    }
    s_locked = want;
    ESP_LOGI(TAG, "%s", want ? "full speed" : "light sleep allowed");
}
#else
static void apply(void)
{
}
#endif

void pebble_power_init(void)
{
#if CONFIG_PEBBLE_LIGHT_SLEEP
    if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "panel", &s_cpu_lock) != ESP_OK ||
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "panel_ls", &s_awake_lock) != ESP_OK) {
        ESP_LOGW(TAG, "PM locks unavailable");
        s_cpu_lock = NULL;
        return;
    }
    apply(); /* the panel starts on: take the locks before PM can slow anything down */
    esp_pm_config_t cfg = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 80,
        .light_sleep_enable = true,
    };
    esp_err_t err = esp_pm_configure(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure: %s", esp_err_to_name(err));
    }
#endif
}

void pebble_power_panel(bool on)
{
    if (on == s_panel_on) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (on) {
        s_off_total_us += now - s_off_since_us;
    } else {
        s_off_since_us = now;
    }
    s_panel_on = on;
    apply();
}

void pebble_power_hold(bool hold)
{
    s_holds += hold ? 1 : -1;
    if (s_holds < 0) {
        s_holds = 0;
    }
    apply();
}

void pebble_power_json(cJSON *o)
{
    int64_t off = s_off_total_us + (s_panel_on ? 0 : esp_timer_get_time() - s_off_since_us);
    cJSON *p = cJSON_AddObjectToObject(o, "pm");
    cJSON_AddBoolToObject(p, "panel_on", s_panel_on);
    cJSON_AddNumberToObject(p, "panel_off_s", (double)(off / 1000000));
#if CONFIG_PEBBLE_LIGHT_SLEEP
    cJSON_AddBoolToObject(p, "light_sleep", true);
#else
    cJSON_AddBoolToObject(p, "light_sleep", false);
#endif
}
