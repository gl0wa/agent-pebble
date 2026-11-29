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
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "pebble_platform.h"

#define BIT_IP BIT0

static const char *TAG = "net";

static EventGroupHandle_t s_events;
static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;
static uint32_t s_backoff_s;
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

static void connect_now(void)
{
    if (!s_configured || s_paused) {
        return;
    }
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
    }
}

static void retry_cb(void *arg)
{
    connect_now();
}

static void schedule_retry(void)
{
    s_backoff_s = s_backoff_s ? s_backoff_s * 2 : 1;
    if (s_backoff_s > 30) {
        s_backoff_s = 30;
    }
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, (uint64_t)s_backoff_s * 1000000);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        connect_now();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(s_events, BIT_IP);
        if (s_configured && !s_paused) {
            schedule_retry();
            ESP_LOGW(TAG, "disconnected (reason %d), retry in %lus", d->reason, (unsigned long)s_backoff_s);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
        s_backoff_s = 0;
        xEventGroupSetBits(s_events, BIT_IP);
    }
}

static void apply_config(void)
{
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, cfg.ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, cfg.pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = cfg.pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    s_configured = cfg.ssid[0] != 0;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&cfg, 0, sizeof(cfg));
    memset(&wc, 0, sizeof(wc));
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
    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    apply_config();
    ESP_ERROR_CHECK(esp_wifi_start());

    mdns_setup();

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    ESP_LOGI(TAG, "started as %s", pebble_device_id());
}

void pebble_net_reconfigure(void)
{
    if (!s_retry_timer) {
        return; /* not started yet; pebble_net_start() reads the new config */
    }
    esp_timer_stop(s_retry_timer);
    s_backoff_s = 0;
    bool was_configured = s_configured;
    s_configured = false; /* suppress the retry from the disconnect event */
    if (was_configured) {
        esp_wifi_disconnect();
    }
    xEventGroupClearBits(s_events, BIT_IP);
    apply_config();
    connect_now();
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
    s_paused = pause;
    if (pause && s_retry_timer) {
        esp_timer_stop(s_retry_timer);
    }
}
