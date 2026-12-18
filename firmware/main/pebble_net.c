/*
 * Wi-Fi station with reconnect backoff, SNTP (fallback clock; the bridge also sets the time) and
 * the mDNS hostname pebble-xxxx.local with a _agentpebble-dev._tcp service for the HTTP API.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pebble_roam.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "pebble_platform.h"

#define BIT_IP BIT0
#define BIT_FAILED BIT1
#define BIT_RELOAD BIT2
#define BIT_READY BIT3

static const char *TAG = "net";

static EventGroupHandle_t s_events;
static esp_netif_t *s_netif;
static SemaphoreHandle_t s_driver_lock;
static char s_device_id[16];
static volatile bool s_configured;
static volatile bool s_paused; /* BLE provisioning owns connect/retry */

const char *pebble_device_id(void)
{
    if (!s_device_id[0]) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(s_device_id, sizeof(s_device_id), "pebble-%02x%02x", mac[4], mac[5]);
    }
    return s_device_id;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        xEventGroupSetBits(s_events, BIT_READY);
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) {
        xEventGroupClearBits(s_events, BIT_IP);
        xEventGroupSetBits(s_events, BIT_FAILED);
        pebble_bridge_restart();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(s_events, BIT_FAILED);
        xEventGroupSetBits(s_events, BIT_IP);
        pebble_bridge_restart();
    }
}

static esp_err_t join_profile(bool fallback, bool *has_fallback)
{
    pebble_rec_t cfg;
    pebble_config_record(&cfg);
    *has_fallback = cfg.fallback_ssid[0] != 0;
    const char *ssid = fallback ? cfg.fallback_ssid : cfg.ssid;
    const char *pass = fallback ? cfg.fallback_pass : cfg.pass;
    wifi_config_t wc = {0};
    /* The driver accepts full-width fields without a trailing NUL. */
    memcpy(wc.sta.ssid, ssid, strlen(ssid));
    memcpy(wc.sta.password, pass, strlen(pass));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&cfg, 0, sizeof(cfg));
    memset(&wc, 0, sizeof(wc));
    return err == ESP_OK ? esp_wifi_connect() : err;
}

/* One owner for retries. Keep driver calls and credential copies off the small event-loop stack. */
static void roam_task(void *arg)
{
    xEventGroupWaitBits(s_events, BIT_READY, pdFALSE, pdTRUE, portMAX_DELAY);
    pebble_roam_t state = {0};
    bool has_fallback = false;
    for (;;) {
        xSemaphoreTake(s_driver_lock, portMAX_DELAY);
        if (xEventGroupClearBits(s_events, BIT_RELOAD) & BIT_RELOAD) {
            state = (pebble_roam_t){0};
            xSemaphoreGive(s_driver_lock);
            /* Let a deliberate disconnect finish before consuming events for the next join. */
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (s_paused || !s_configured) {
            xSemaphoreGive(s_driver_lock);
            xEventGroupWaitBits(s_events, BIT_RELOAD, pdFALSE, pdTRUE, portMAX_DELAY);
            continue;
        }
        xEventGroupClearBits(s_events, BIT_FAILED);
        esp_err_t err = join_profile(state.fallback, &has_fallback);
        xSemaphoreGive(s_driver_lock);

        const EventBits_t stop = BIT_FAILED | BIT_RELOAD;
        EventBits_t bits = err == ESP_OK
            ? xEventGroupWaitBits(s_events, BIT_IP | stop, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000))
            : 0;
        if (bits & BIT_IP) {
            state.backoff_s = 0;
            bits = xEventGroupWaitBits(s_events, stop, pdFALSE, pdFALSE, portMAX_DELAY);
        }
        if (bits & BIT_RELOAD) {
            continue;
        }
        /* DHCP failure or IP loss can leave the station associated. */
        xSemaphoreTake(s_driver_lock, portMAX_DELAY);
        if (!s_paused && !(xEventGroupGetBits(s_events) & BIT_RELOAD)) {
            esp_wifi_disconnect();
        }
        xSemaphoreGive(s_driver_lock);
        uint32_t delay = pebble_roam_failed(&state, has_fallback);
        ESP_LOGW(TAG, "Wi-Fi unavailable, retry in %lus", (unsigned long)delay);
        xEventGroupWaitBits(s_events, BIT_RELOAD, pdFALSE, pdTRUE, pdMS_TO_TICKS(delay * 1000));
    }
}

/* Our config (NVS namespace "pebble") is the only credential store. The BLE provisioning manager
 * also writes the credentials into the Wi-Fi driver's NVS; erase that copy (at boot, in case a
 * session crashed, and after every session) so pebble.forget keeps erasing everything. */
void pebble_net_wipe_driver_store(void)
{
    wifi_config_t empty = {0};
    esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    esp_wifi_set_config(WIFI_IF_STA, &empty);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_LOGI(TAG, "erased the Wi-Fi driver's stored credentials");
}

static void mdns_setup(void)
{
    ESP_ERROR_CHECK(mdns_init());
    mdns_hostname_set(pebble_device_id());
    mdns_instance_name_set(pebble_device_id());
    mdns_txt_item_t txt[] = {
        {"board", pebble_hal()->info.board_id},
        {"fw", esp_app_get_description()->version},
        {"path", "/info"},
    };
    mdns_service_add(NULL, "_agentpebble-dev", "_tcp", 80, txt, sizeof(txt) / sizeof(txt[0]));
}

void pebble_net_start(void)
{
    s_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, pebble_device_id());

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    /* Storage is still FLASH here, so get_config shows what the driver loaded from its NVS. */
    wifi_config_t stored = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &stored) == ESP_OK && stored.sta.ssid[0]) {
        pebble_net_wipe_driver_store();
    }
    memset(&stored, 0, sizeof(stored));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_driver_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(s_driver_lock ? ESP_OK : ESP_ERR_NO_MEM);
    pebble_net_reconfigure();
    ESP_ERROR_CHECK(xTaskCreate(roam_task, "wifi_roam", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    mdns_setup();

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    ESP_LOGI(TAG, "started as %s", pebble_device_id());
}

void pebble_net_reconfigure(void)
{
    if (!s_driver_lock) {
        return; /* startup will read the committed config */
    }
    xSemaphoreTake(s_driver_lock, portMAX_DELAY);
    if (!s_paused && s_configured) {
        esp_wifi_disconnect();
    }
    s_configured = pebble_config_provisioned();
    if (!s_configured && !s_paused) {
        wifi_config_t empty = {0};
        esp_wifi_set_config(WIFI_IF_STA, &empty);
    }
    xEventGroupClearBits(s_events, BIT_IP);
    xEventGroupSetBits(s_events, BIT_RELOAD);
    xSemaphoreGive(s_driver_lock);
}

bool pebble_net_wait_ip(uint32_t timeout_ms)
{
    return xEventGroupWaitBits(s_events, BIT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & BIT_IP;
}

bool pebble_net_has_ip(void)
{
    return s_events && (xEventGroupGetBits(s_events) & BIT_IP);
}

void pebble_net_ip_str(char *out, size_t len)
{
    esp_netif_ip_info_t ip = {0};
    out[0] = 0;
    if (pebble_net_has_ip() && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        snprintf(out, len, IPSTR, IP2STR(&ip.ip));
    }
}

const char *pebble_net_wifi_state(void)
{
    if (!s_configured) {
        return "unconfigured";
    }
    return pebble_net_has_ip() ? "connected" : "connecting";
}

int8_t pebble_net_rssi(void)
{
    int rssi = 0;
    if (!pebble_net_has_ip() || esp_wifi_sta_get_rssi(&rssi) != ESP_OK) {
        return 0;
    }
    return (int8_t)rssi;
}

void pebble_net_set_ps(bool power_save)
{
    esp_wifi_set_ps(power_save ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
}

void pebble_net_pause(bool pause)
{
    xSemaphoreTake(s_driver_lock, portMAX_DELAY);
    s_paused = pause;
    xEventGroupSetBits(s_events, BIT_RELOAD);
    xSemaphoreGive(s_driver_lock);
}
