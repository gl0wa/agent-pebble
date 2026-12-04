/*
 * Wi-Fi station with reconnect backoff, SNTP (fallback clock; the bridge also sets the time) and
 * the mDNS hostname pebble-xxxx.local with a _agentpebble-dev._tcp service for the HTTP API.
 *
 * Several networks can be saved (pebble_enroll.h). A connection round scans, then tries the saved
 * networks that are in range from the strongest down, then the others (hidden SSIDs do not show up in a
 * scan); each failure moves on to the next one at once. When the round is exhausted, the next one
 * starts after a backoff (1, 2, 4 … 30 s). After a config change the most recently provisioned network
 * goes first, so that new credentials are tried (and reported) right away. Losing an established link starts a new round, so the device
 * moves to another saved network when it leaves the first one's range. With one saved network there is
 * no scan.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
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
static SemaphoreHandle_t s_lock; /* the round state below: event loop, retry timer and callers */
static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;
static uint32_t s_backoff_s;
static char s_device_id[16];
static volatile bool s_configured;
static volatile bool s_paused; /* BLE provisioning owns connect/retry */
static bool s_scanning;        /* our scan; the provisioning manager runs its own */
static bool s_connecting;      /* esp_wifi_connect() issued for s_order[s_pos - 1] */
static bool s_had_ip;
static bool s_prefer_recent;   /* after a config change: try the network just provisioned first */
static uint8_t s_order[PEBBLE_WIFI_MAX]; /* saved-network indices to try in this round */
static int s_n_order, s_pos;
static char s_ssid[PEBBLE_SSID_MAX + 1]; /* network joined or being tried */

const char *pebble_device_id(void)
{
    if (!s_device_id[0]) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(s_device_id, sizeof(s_device_id), "pebble-%02x%02x", mac[4], mac[5]);
    }
    return s_device_id;
}

static int saved_count(void)
{
    pebble_rec_t r;
    pebble_config_record(&r);
    int n = pebble_rec_wifi_count(&r);
    memset(&r, 0, sizeof(r));
    return n;
}

static void schedule_round(uint32_t delay_ms)
{
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000);
}

static void schedule_retry(void)
{
    s_backoff_s = s_backoff_s ? s_backoff_s * 2 : 1;
    if (s_backoff_s > 30) {
        s_backoff_s = 30;
    }
    schedule_round(s_backoff_s * 1000);
}

/* Puts saved network i into the driver and connects. Called with s_lock held. */
static void connect_to(int i)
{
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, cfg.wifi[i].ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, cfg.wifi[i].pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = cfg.wifi[i].pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    strlcpy(s_ssid, cfg.wifi[i].ssid, sizeof(s_ssid));
    memset(&cfg, 0, sizeof(cfg));
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    s_connecting = err == ESP_OK;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
    }
}

/* Next candidate of the round, or the backoff when none is left. Called with s_lock held. */
static void try_next(void)
{
    if (!s_configured || s_paused) {
        return;
    }
    while (s_pos < s_n_order) {
        int i = s_order[s_pos++];
        if (i < saved_count()) {
            ESP_LOGI(TAG, "trying saved network %d of %d", s_pos, s_n_order);
            connect_to(i);
            if (s_connecting) {
                return;
            }
        }
    }
    s_n_order = s_pos = 0;
    schedule_retry();
}

/* Order: networks seen in the scan (strongest first), then the rest in saved order. With s_lock held. */
static void order_round(const int8_t *rssi, int count)
{
    bool used[PEBBLE_WIFI_MAX] = {0};
    s_n_order = s_pos = 0;
    for (int k = 0; k < count; k++) {
        int best = -1;
        for (int i = 0; i < count; i++) {
            if (!used[i] && (best < 0 || rssi[i] > rssi[best])) {
                best = i;
            }
        }
        used[best] = true;
        s_order[s_n_order++] = best;
    }
}

static void start_round(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int count = saved_count();
    s_configured = count > 0;
    s_connecting = false;
    if (s_configured && !s_paused && !s_had_ip) {
        int8_t rssi[PEBBLE_WIFI_MAX];
        memset(rssi, INT8_MIN, sizeof(rssi));
        if (count > 1 && esp_wifi_scan_start(NULL, false) == ESP_OK) {
            s_scanning = true; /* continues in on_scan_done() */
        } else {
            order_round(rssi, count);
            try_next();
        }
    }
    xSemaphoreGive(s_lock);
}

static void on_scan_done(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_scanning || s_paused) {
        s_scanning = false;
        xSemaphoreGive(s_lock); /* not ours: the provisioning manager reads its own results */
        return;
    }
    s_scanning = false;
    pebble_cfg_t cfg;
    pebble_config_get(&cfg);
    int8_t rssi[PEBBLE_WIFI_MAX];
    memset(rssi, INT8_MIN, sizeof(rssi));
    wifi_ap_record_t ap;
    int seen = 0;
    while (esp_wifi_scan_get_ap_record(&ap) == ESP_OK) { /* one at a time: the event task stack is small */
        for (int i = 0; i < PEBBLE_WIFI_MAX && cfg.wifi[i].ssid[0]; i++) {
            if (strncmp((const char *)ap.ssid, cfg.wifi[i].ssid, sizeof(ap.ssid)) == 0 && ap.rssi > rssi[i]) {
                seen += rssi[i] == INT8_MIN;
                rssi[i] = ap.rssi;
            }
        }
    }
    esp_wifi_clear_ap_list();
    if (s_prefer_recent) {
        rssi[0] = INT8_MAX;
        s_prefer_recent = false;
    }
    int count = 0;
    while (count < PEBBLE_WIFI_MAX && cfg.wifi[count].ssid[0]) {
        count++;
    }
    memset(&cfg, 0, sizeof(cfg));
    ESP_LOGI(TAG, "scan: %d of %d saved networks in range", seen, count);
    order_round(rssi, count);
    try_next();
    xSemaphoreGive(s_lock);
}

static void retry_cb(void *arg)
{
    start_round();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        start_round();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        on_scan_done();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(s_events, BIT_IP);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool lost = s_had_ip, attempt = s_connecting;
        s_had_ip = s_connecting = false;
        if (s_configured && !s_paused) {
            if (lost) {
                ESP_LOGW(TAG, "link lost (reason %d), rescanning", d->reason);
                s_backoff_s = 0;
                schedule_retry();
            } else if (attempt) {
                ESP_LOGW(TAG, "connect failed (reason %d)", d->reason);
                try_next();
            }
        }
        xSemaphoreGive(s_lock);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
        esp_timer_stop(s_retry_timer);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_backoff_s = 0;
        s_had_ip = true;
        s_connecting = false;
        s_n_order = s_pos = 0;
        xSemaphoreGive(s_lock);
        xEventGroupSetBits(s_events, BIT_IP);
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
    s_lock = xSemaphoreCreateMutex();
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
    s_configured = saved_count() > 0;
    ESP_ERROR_CHECK(esp_wifi_start()); /* STA_START starts the first round */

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
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_backoff_s = 0;
    s_n_order = s_pos = 0;
    s_had_ip = s_connecting = false; /* the disconnect below is not a failure */
    if (s_scanning) {
        esp_wifi_scan_stop();
        s_scanning = false;
    }
    s_ssid[0] = 0;
    s_prefer_recent = true;
    xSemaphoreGive(s_lock);
    esp_wifi_disconnect();
    xEventGroupClearBits(s_events, BIT_IP);
    s_configured = saved_count() > 0;
    schedule_round(100); /* after the disconnect has settled */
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

void pebble_net_ssid(char *out, size_t len)
{
    out[0] = 0;
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        strlcpy(out, s_ssid, len);
        xSemaphoreGive(s_lock);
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
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_scanning) {
            esp_wifi_scan_stop();
            s_scanning = false;
        }
        s_connecting = s_had_ip = false;
        xSemaphoreGive(s_lock);
    }
}
