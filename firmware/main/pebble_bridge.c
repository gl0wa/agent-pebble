/*
 * Bridge WebSocket client (docs/protocol.md): resolve the bridge (mDNS _agentpebble._tcp or a
 * configured host:port), connect to wss://host:port/device over TLS-PSK (transport v2), reassemble
 * large frames and hand them to the app core under the LVGL lock.
 *
 * Transport v2 (docs/research/tls-psk-spike.md): TLS 1.2 only, ECDHE-PSK-CHACHA20-POLY1305 only, no
 * certificate, no resumption. PSK identity = device_id hex, PSK = k_link. esp_websocket_client has no
 * PSK option, so we build our own SSL + WS transports and pass them as ext_transport. Nothing from
 * the bridge reaches the app core until its hello carries the enrolled bridge_id; a mismatch closes
 * the session. Three consecutive failed handshakes with an unchanged config report "re-pair". The app core produces hello, pong,
 * status, ack and focus itself (hal->send); the platform only adds rate-limited `log` frames.
 *
 * One manager task owns the client. Sends from other tasks (the UI, the log hook, the microphone)
 * only enqueue, so the UI never blocks on the network and the WS task never waits for the UI thread
 * to send. Text and binary frames share one FIFO, so voice.start / PCM / voice.end stay in order.
 *
 * Voice (v1.2): binary frames from the bridge are PCM for the current audio stream and go straight
 * to the board's player (pebble_board_audio_rx), which drops them unless a stream is active.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "esp_websocket_client.h"
#include "mbedtls/ssl.h"
#include "mdns.h"
#include "esp_netif.h"
#include "pebble_routes.h"
#include "pebble_http_auth.h"
#include "lvgl.h"
#include "pebble_board.h"
#include "pebble_platform.h"

#define MAX_FRAME          (32 * 1024) /* protocol max is 16 KiB; leave headroom */
#define WS_BUFFER          4096
#define RX_SILENCE_MS      45000
#define TX_QUEUE_LEN       32     /* 16 text frames + ~0.6 s of 40 ms mic frames */
#define TX_BIN_MAX         4096   /* protocol: binary frames <= 4096 bytes */
#define LOG_TOKENS_MAX     5      /* log frames: burst of 5 ... */
#define LOG_TOKEN_EVERY_MS 2000   /* ... then one per 2 s */
#define AUTH_RETRY_S       60
#define AUTH_FAIL_LIMIT    3      /* consecutive failed handshakes before "re-pair" */

#define EV_CONNECTED    BIT0
#define EV_DISCONNECTED BIT1
#define EV_AUTH_FAILED  BIT2
#define EV_RESTART      BIT3
#define EV_TX           BIT4 /* a frame was queued for sending */
#define EV_BAD_BRIDGE   BIT5 /* hello from a bridge other than the enrolled one */

static const char *TAG = "bridge";

typedef struct {
    size_t len;
    bool bin;
    char data[]; /* NUL-terminated (text) */
} tx_msg_t;

static EventGroupHandle_t s_ev;
static QueueHandle_t s_txq;
static esp_websocket_client_handle_t s_client;
static volatile bool s_connected;
static volatile bool s_hello_ok;     /* this session's bridge hello carried the enrolled bridge_id */
static volatile bool s_hs_failed;    /* this session failed in the TLS handshake or WS upgrade */
static bool s_v2_seen;
static char s_bridge_id[33];         /* enrolled bridge_id hex for the current session */
static const int k_suites[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256, 0};
static volatile int64_t s_last_rx_us;
static vprintf_like_t s_orig_vprintf;
static struct {
    uint32_t tx_frames, tx_bytes, tx_drops, rx_frames, rx_bytes;
} s_bin;

/* Frame reassembly (touched only by the WS client task). */
static char *s_rx;
static size_t s_rx_len, s_rx_cap;

static void set_detail(pebble_conn_state_t st, const char *fmt, ...)
{
    char buf[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pebble_ui_connection(st, buf);
}

/* ------------------------------------------------------------------ sending */

static bool enqueue_msg(const void *data, size_t len, bool bin)
{
    if (!s_txq) {
        return false;
    }
    /* Binary (audio) frames in PSRAM: small mallocs default to internal RAM, which is scarce. */
    tx_msg_t *m = bin ? heap_caps_malloc(sizeof(tx_msg_t) + len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                      : malloc(sizeof(tx_msg_t) + len + 1);
    if (!m) {
        return false;
    }
    m->len = len;
    m->bin = bin;
    memcpy(m->data, data, len);
    m->data[len] = 0;
    bool queued = xQueueSend(s_txq, &m, 0) == pdTRUE;
    if (queued && s_ev) {
        xEventGroupSetBits(s_ev, EV_TX);
    }
    if (!queued) {
        free(m);
        return false;
    }
    return true;
}

static bool enqueue(const char *json, size_t len)
{
    return enqueue_msg(json, len, false);
}

bool pebble_bridge_send(const char *json, size_t len)
{
    return s_connected && enqueue(json, len);
}


bool pebble_bridge_send_bin(const void *data, size_t len)
{
    bool ok = s_connected && len <= TX_BIN_MAX && enqueue_msg(data, len, true);
    if (!ok) {
        s_bin.tx_drops++;
    }
    return ok;
}

void pebble_bridge_json(cJSON *o)
{
    cJSON *b = cJSON_AddObjectToObject(o, "ws_bin");
    cJSON_AddNumberToObject(b, "tx_frames", s_bin.tx_frames);
    cJSON_AddNumberToObject(b, "tx_bytes", s_bin.tx_bytes);
    cJSON_AddNumberToObject(b, "tx_drops", s_bin.tx_drops);
    cJSON_AddNumberToObject(b, "rx_frames", s_bin.rx_frames);
    cJSON_AddNumberToObject(b, "rx_bytes", s_bin.rx_bytes);
    cJSON_AddNumberToObject(b, "txq_free", s_txq ? uxQueueSpacesAvailable(s_txq) : 0);
    cJSON_AddStringToObject(o, "transport", "tls-psk");
    cJSON_AddBoolToObject(o, "bridge_verified", s_hello_ok);
}

bool pebble_bridge_v2_session_seen(void)
{
    return s_v2_seen;
}

bool pebble_bridge_connected(void)
{
    return s_connected && s_hello_ok;
}

static void send_json(cJSON *obj)
{
    char *s = cJSON_PrintUnformatted(obj);
    if (s) {
        enqueue(s, strlen(s));
        cJSON_free(s);
    }
    cJSON_Delete(obj);
}

/* ---------------------------------------------------------------- receiving */

/* Platform-level look at a frame before the app sees it: the bridge identity check and the clock.
 * Returns false if the frame must not reach the app core. The app core itself answers ping and
 * sends hello/status/ack/focus through hal->send. */
static bool inspect_frame(const char *json, size_t len)
{
    if (s_hello_ok && len > 1024) {
        return true; /* state frames: nothing for the platform */
    }
    cJSON *o = cJSON_ParseWithLength(json, len);
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "t");
    bool is_hello = cJSON_IsString(t) && strcmp(t->valuestring, "hello") == 0;
    bool pass = s_hello_ok;
    if (is_hello) {
        const cJSON *bid = cJSON_GetObjectItemCaseSensitive(o, "bridge_id");
        bool match = cJSON_IsString(bid) && pebble_is_lhex(bid->valuestring, 32) &&
                     pebble_ct_eq(bid->valuestring, s_bridge_id, 32);
        if (match) {
            if (!s_hello_ok) {
                ESP_LOGI(TAG, "bridge hello verified (transport v2)");
            }
            s_hello_ok = pass = true;
            xEventGroupSetBits(s_ev, EV_CONNECTED);
            s_v2_seen = true;
            pebble_ota_session_ok();
        } else {
            ESP_LOGW(TAG, "hello from a bridge that is not the enrolled one: closing");
            s_hello_ok = pass = false;
            xEventGroupSetBits(s_ev, EV_BAD_BRIDGE);
        }
    }
    const cJSON *now = cJSON_GetObjectItemCaseSensitive(o, "now");
    if (pass && cJSON_IsNumber(now)) {
        pebble_set_time_from_bridge((int64_t)now->valuedouble);
    }
    cJSON_Delete(o);
    return pass;
}

static void deliver(const char *json, size_t len)
{
    s_last_rx_us = esp_timer_get_time();
    if (!inspect_frame(json, len)) {
        return;
    }
    pebble_lvgl_lock();
    pebble_app_on_message(json, len);
    pebble_lvgl_unlock();
}

static bool rx_reserve(size_t need)
{
    if (need > MAX_FRAME) {
        return false;
    }
    if (need <= s_rx_cap) {
        return true;
    }
    size_t cap = need < 4096 ? 4096 : need;
    char *p = heap_caps_realloc(s_rx, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        return false;
    }
    s_rx = p;
    s_rx_cap = cap;
    return true;
}

static void on_data(const esp_websocket_event_data_t *d)
{
    static bool in_msg, in_bin, overflow;

    s_last_rx_us = esp_timer_get_time();
    if (d->op_code == WS_TRANSPORT_OPCODES_BINARY && d->payload_offset == 0) {
        in_bin = true; /* new binary message: PCM for the audio stream */
        in_msg = false;
        s_bin.rx_frames++;
    } else if (d->op_code == WS_TRANSPORT_OPCODES_TEXT && d->payload_offset == 0) {
        in_msg = true; /* new text message */
        in_bin = false;
        overflow = false;
        s_rx_len = 0;
    } else if (d->op_code != WS_TRANSPORT_OPCODES_CONT && d->op_code != WS_TRANSPORT_OPCODES_TEXT &&
               d->op_code != WS_TRANSPORT_OPCODES_BINARY) {
        return; /* ping/pong/close: handled by the client */
    }
    if (in_bin) {
        /* Pieces of any size (and odd lengths) are fine: the player buffers bytes. */
        if (d->data_len > 0 && s_hello_ok) {
            s_bin.rx_bytes += d->data_len;
            pebble_board_audio_rx((const uint8_t *)d->data_ptr, d->data_len);
        }
        if (d->payload_offset + d->data_len >= d->payload_len && d->fin) {
            in_bin = false;
        }
        return;
    }
    if (!in_msg) {
        return;
    }
    if (!overflow && d->data_len > 0) {
        if (rx_reserve(s_rx_len + d->data_len)) {
            memcpy(s_rx + s_rx_len, d->data_ptr, d->data_len);
            s_rx_len += d->data_len;
        } else {
            overflow = true;
        }
    }
    /* A WS frame is delivered in buffer-sized pieces; a message may also span several frames. */
    bool frame_done = d->payload_offset + d->data_len >= d->payload_len;
    if (frame_done && d->fin) {
        in_msg = false;
        if (overflow) {
            ESP_LOGW(TAG, "dropped oversized frame");
        } else if (s_rx_len) {
            deliver(s_rx, s_rx_len);
        }
        s_rx_len = 0;
    }
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_websocket_event_data_t *d = event_data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_connected = true;
        s_last_rx_us = esp_timer_get_time();
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        s_connected = false;
        xEventGroupSetBits(s_ev, EV_DISCONNECTED);
        break;
    case WEBSOCKET_EVENT_ERROR:
        /* A wrong or unknown PSK shows up as a TLS alert or a reset during the handshake; a refused
         * WS upgrade as an HTTP status. A plain TCP connect failure (bridge down) does not count. */
        if (d && !s_connected) {
            const esp_websocket_error_codes_t *e = &d->error_handle;
            bool tls = e->error_type == WEBSOCKET_ERROR_TYPE_TCP_TRANSPORT &&
                       (e->esp_tls_last_esp_err == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED || e->esp_tls_stack_err != 0);
            if (tls || e->esp_ws_handshake_status_code) {
                ESP_LOGW(TAG, "handshake failed (tls 0x%x/-0x%x, http %d)", e->esp_tls_last_esp_err,
                         -e->esp_tls_stack_err, e->esp_ws_handshake_status_code);
                s_hs_failed = true;
            }
        }
        s_connected = false;
        xEventGroupSetBits(s_ev, EV_DISCONNECTED);
        break;
    case WEBSOCKET_EVENT_DATA:
        on_data(d);
        break;
    default:
        break;
    }
}

/* --------------------------------------------------------------- resolving */

typedef struct {
    char host[64];
    uint16_t port;
    bool discovered;
} target_t;

static void discover(const pebble_rec_t *rec, pebble_routes_t *routes)
{
    char enrolled[33];
    pebble_hex(rec->bridge_id, 16, enrolled);
    mdns_result_t *res = NULL;
    if (mdns_query_ptr("_agentpebble", "_tcp", 1600, 8, &res) != ESP_OK || !res) {
        return;
    }
    esp_netif_ip_info_t sta = {0};
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) {
        esp_netif_get_ip_info(netif, &sta);
    }
    for (mdns_result_t *r = res; r; r = r->next) {
        bool foreign = false;
        for (size_t i = 0; i < r->txt_count; i++) {
            if (strcmp(r->txt[i].key, "bridge_id") == 0 &&
                (!r->txt[i].value || strcmp(r->txt[i].value, enrolled) != 0)) {
                foreign = true;
            }
        }
        if (foreign) {
            continue;
        }
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                pebble_route_add(routes, a->addr.u_addr.ip4.addr, r->port, sta.ip.addr, sta.netmask.addr);
            }
        }
    }
    mdns_query_results_free(res);
}

static target_t route_target(const pebble_route_t *route, const char *fixed)
{
    target_t t = {0};
    if (route) {
        esp_ip4_addr_t ip = {.addr = route->ip};
        snprintf(t.host, sizeof(t.host), IPSTR, IP2STR(&ip));
        t.port = route->port;
        t.discovered = true;
    } else {
        const char *colon = strrchr(fixed, ':'); /* validated enrollment record */
        memcpy(t.host, fixed, colon - fixed);
        t.port = atoi(colon + 1);
    }
    return t;
}

/* ------------------------------------------------------------ log forwarding */

static int log_hook(const char *fmt, va_list ap)
{
    va_list copy;
    va_copy(copy, ap);
    int r = s_orig_vprintf(fmt, ap);

    static int64_t last_refill_us;
    static int tokens = LOG_TOKENS_MAX;
    if (s_connected && !xPortInIsrContext() && fmt && (fmt[0] == 'E' || fmt[0] == 'W' || fmt[0] == '\033')) {
        char line[160];
        vsnprintf(line, sizeof(line), fmt, copy);
        /* Format: [color]L (time) tag: msg[color]\n */
        char *p = line;
        if (*p == '\033') {
            p = strchr(p, 'm');
            p = p ? p + 1 : line;
        }
        char lvl = *p;
        int64_t now = esp_timer_get_time();
        if (now - last_refill_us > LOG_TOKEN_EVERY_MS * 1000LL) {
            last_refill_us = now;
            if (tokens < LOG_TOKENS_MAX) {
                tokens++;
            }
        }
        char *tag = strchr(p, ')');
        char *msg = tag ? strstr(tag, ": ") : NULL;
        if ((lvl == 'E' || lvl == 'W') && tag && msg && tokens > 0) {
            tokens--;
            tag += 2;
            *msg = 0;
            msg += 2;
            char *end = strchr(msg, '\033');
            if (!end) {
                end = strchr(msg, '\n');
            }
            if (end) {
                *end = 0;
            }
            cJSON *o = cJSON_CreateObject();
            if (o) {
                char l[2] = {lvl, 0};
                cJSON_AddStringToObject(o, "t", "log");
                cJSON_AddStringToObject(o, "lvl", l);
                cJSON_AddStringToObject(o, "tag", tag);
                cJSON_AddStringToObject(o, "msg", msg);
                send_json(o);
            }
        }
    }
    va_end(copy);
    return r;
}

/* ------------------------------------------------------------- manager task */

static void drain_tx(void)
{
    tx_msg_t *m;
    while (xQueueReceive(s_txq, &m, 0) == pdTRUE) {
        if (s_client && s_connected) {
            int r = m->bin ? esp_websocket_client_send_bin(s_client, m->data, m->len, pdMS_TO_TICKS(2000))
                           : esp_websocket_client_send_text(s_client, m->data, m->len, pdMS_TO_TICKS(2000));
            if (r < 0) {
                ESP_LOGW(TAG, "send failed");
            } else if (m->bin) {
                s_bin.tx_frames++;
                s_bin.tx_bytes += m->len;
            }
        }
        free(m);
    }
}

static void wait_restart_or(uint32_t seconds)
{
    xEventGroupWaitBits(s_ev, EV_RESTART, pdTRUE, pdFALSE, pdMS_TO_TICKS(seconds * 1000));
}

typedef enum { SESSION_OTHER = 0, SESSION_VERIFIED, SESSION_AUTH_FAILED } session_res_t;

/* One connection attempt and session. AUTH_FAILED (TLS/upgrade refused, or a foreign bridge_id)
 * counts toward "re-pair"; VERIFIED means the bridge hello carried the enrolled bridge_id. */
static session_res_t run_session(const target_t *t, const pebble_rec_t *rec)
{
    char uri[128], dev_hex[33];
    snprintf(uri, sizeof(uri), "wss://%s:%u/device", t->host, t->port);
    pebble_hex(rec->device_id, 16, dev_hex);
    pebble_hex(rec->bridge_id, 16, s_bridge_id);
    uint8_t key[32];
    memcpy(key, rec->k_link, sizeof(key));
    psk_hint_key_t psk = {.key = key, .key_size = sizeof(key), .hint = dev_hex};

    esp_transport_handle_t ssl = esp_transport_ssl_init();
    esp_transport_handle_t ws = ssl ? esp_transport_ws_init(ssl) : NULL;
    esp_websocket_client_config_t cfg = {
        .uri = uri,
        .ext_transport = ws, /* no Authorization header: the PSK authenticates both ends */
        .buffer_size = WS_BUFFER,
        .task_stack = 6144, /* TLS 1.2: about 2.9 KB left at peak (spike) */
        .disable_auto_reconnect = true,
        .network_timeout_ms = t->discovered ? 3500 : 10000,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 45,
    };
    xEventGroupClearBits(s_ev, EV_CONNECTED | EV_DISCONNECTED | EV_AUTH_FAILED | EV_BAD_BRIDGE);
    s_hello_ok = false;
    s_hs_failed = false;
    if (ws) {
        esp_transport_ssl_set_psk_key_hint(ssl, &psk);
        esp_transport_ssl_set_tls_version(ssl, ESP_TLS_VER_TLS_1_2);
        esp_transport_ssl_set_ciphersuites_list(ssl, k_suites);
        esp_transport_set_default_port(ws, t->port);
        const esp_transport_ws_config_t wcfg = {.ws_path = "/device", .propagate_control_frames = true};
        esp_transport_ws_set_config(ws, &wcfg);
        s_client = esp_websocket_client_init(&cfg);
    }
    if (s_client) {
        esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event, NULL);
        if (esp_websocket_client_start(s_client) != ESP_OK) {
            xEventGroupSetBits(s_ev, EV_DISCONNECTED);
        }
    }

    int64_t started = esp_timer_get_time();
    bool announced = false;
    for (; s_client;) {
        /* EV_CONNECTED stays set for the whole session, so wait on it only until it has been seen:
         * waiting on a bit that is already set returns at once and turned this loop into a busy spin
         * at priority 5, starving the LVGL task (2-7 s per frame while a bridge was connected). */
        EventBits_t wait = EV_DISCONNECTED | EV_AUTH_FAILED | EV_RESTART | EV_TX | EV_BAD_BRIDGE |
                           (announced ? 0 : EV_CONNECTED);
        EventBits_t b = xEventGroupWaitBits(s_ev, wait, pdFALSE, pdFALSE, pdMS_TO_TICKS(100));
        xEventGroupClearBits(s_ev, EV_TX);
        if (b & (EV_DISCONNECTED | EV_RESTART | EV_AUTH_FAILED | EV_BAD_BRIDGE)) {
            break;
        }
        if (!pebble_net_has_ip() || (!s_hello_ok && esp_timer_get_time() - started > 15000000LL)) {
            break;
        }
        if ((b & EV_CONNECTED) && s_hello_ok && !announced) {
            announced = true;
            ESP_LOGI(TAG, "connected to %s:%u (TLS-PSK)", t->host, t->port);
            set_detail(PEBBLE_CONN_CONNECTED, "%s", t->host);
        }
        drain_tx();
        int64_t now = esp_timer_get_time();
        if (announced && now - s_last_rx_us > RX_SILENCE_MS * 1000LL) {
            ESP_LOGW(TAG, "no frame for %d s, reconnecting", RX_SILENCE_MS / 1000);
            break;
        }
    }
    s_connected = false;
    if (announced) {
        pebble_ui_connection(pebble_net_has_ip() ? PEBBLE_CONN_SEARCHING : PEBBLE_CONN_NO_WIFI, NULL);
    }
    bool failed = s_hs_failed && !announced;
    bool verified = s_hello_ok;
    s_hello_ok = false;
    if (s_client) {
        esp_websocket_client_destroy(s_client);
        s_client = NULL;
    }
    s_connected = s_hello_ok = false;
    /* The client never destroys an ext_transport. */
    if (ws) {
        esp_transport_destroy(ws);
    }
    if (ssl) {
        esp_transport_destroy(ssl);
    }
    memset(key, 0, sizeof(key));
    memset(&psk, 0, sizeof(psk));
    drain_tx(); /* free anything queued for the dead connection */
    if (verified) {
        return SESSION_VERIFIED;
    }
    bool foreign = xEventGroupGetBits(s_ev) & EV_BAD_BRIDGE;
    return (failed || foreign) ? SESSION_AUTH_FAILED : SESSION_OTHER;
}

static void bridge_task(void *arg)
{
    uint32_t backoff = 0, fails = 0, fail_gen = 0;
    for (;;) {
        if (xEventGroupGetBits(s_ev) & EV_RESTART) {
            backoff = 0;
            fails = 0; /* the config changed: count failures afresh */
        }
        xEventGroupClearBits(s_ev, EV_RESTART);
        pebble_rec_t rec;
        pebble_config_record(&rec);
        memset(rec.pass, 0, sizeof(rec.pass));
        memset(rec.fallback_pass, 0, sizeof(rec.fallback_pass));
        if (rec.gen != fail_gen) {
            fails = 0;
            fail_gen = rec.gen;
        }

        if (pebble_ble_prov_active()) { /* BLE provisioning owns Wi-Fi and the RAM; it restarts us */
            memset(&rec, 0, sizeof(rec));
            wait_restart_or(5);
            continue;
        }
        if (!rec.ssid[0]) {
            memset(&rec, 0, sizeof(rec));
            pebble_ui_connection(PEBBLE_CONN_NO_WIFI, "not provisioned");
            wait_restart_or(3600);
            continue;
        }
        if (!rec.gen) {
            memset(&rec, 0, sizeof(rec));
            pebble_ui_connection(PEBBLE_CONN_AUTH_FAILED, "pair over USB");
            wait_restart_or(3600);
            continue;
        }
        if (!pebble_net_has_ip()) {
            pebble_ui_connection(PEBBLE_CONN_NO_WIFI, NULL);
            memset(&rec, 0, sizeof(rec));
            pebble_net_wait_ip(1000);
            continue;
        }

        bool hybrid = strncmp(rec.bridge, "auto+", 5) == 0;
        bool discover_local = hybrid || strcmp(rec.bridge, "auto") == 0;
        const char *fixed = hybrid ? rec.bridge + 5 : discover_local ? NULL : rec.bridge;
        pebble_routes_t routes = {0};
        if (fails < AUTH_FAIL_LIMIT) {
            pebble_ui_connection(PEBBLE_CONN_SEARCHING, discover_local ? "mDNS" : fixed);
        }
        if (discover_local) {
            discover(&rec, &routes);
        }
        session_res_t res = SESSION_OTHER;
        unsigned total = routes.count + (fixed != NULL);
        for (unsigned i = 0; i < total && pebble_net_has_ip(); i++) {
            if (xEventGroupGetBits(s_ev) & EV_RESTART) {
                break;
            }
            /* Give the routed fallback a turn before off-subnet VPN addresses. */
            unsigned fallback = 0;
            while (fallback < routes.count && routes.items[fallback].local) {
                fallback++;
            }
            bool use_fixed = fixed && i == fallback;
            unsigned index = fixed && i > fallback ? i - 1 : i;
            target_t t = route_target(use_fixed ? NULL : &routes.items[index], fixed);
            if (fails < AUTH_FAIL_LIMIT) {
                set_detail(PEBBLE_CONN_CONNECTING, "%s:%u", t.host, t.port);
            }
            res = run_session(&t, &rec);
            if (res == SESSION_VERIFIED) {
                backoff = fails = 0;
                break;
            }
        }
        memset(&rec, 0, sizeof(rec));
        if ((xEventGroupGetBits(s_ev) & EV_RESTART) || !pebble_net_has_ip()) {
            backoff = fails = 0;
            continue;
        }
        if (res != SESSION_AUTH_FAILED) {
            fails = 0;
        }
        pebble_ui_connection(PEBBLE_CONN_SEARCHING, "retrying");
        if (res == SESSION_AUTH_FAILED && ++fails >= AUTH_FAIL_LIMIT) {
            ESP_LOGW(TAG, "%" PRIu32 " failed handshakes in a row: re-pair needed", fails);
            pebble_ui_connection(PEBBLE_CONN_AUTH_FAILED, "re-pair");
            wait_restart_or(AUTH_RETRY_S);
            continue;
        }
        backoff = backoff ? backoff * 2 : 1;
        if (backoff > 30) {
            backoff = 30;
        }
        wait_restart_or(backoff);
    }
}

void pebble_bridge_start(void)
{
    s_ev = xEventGroupCreate();
    s_txq = xQueueCreate(TX_QUEUE_LEN, sizeof(tx_msg_t *));
    s_orig_vprintf = esp_log_set_vprintf(log_hook);
    xTaskCreate(bridge_task, "bridge", 6144, NULL, 5, NULL);
}

void pebble_bridge_restart(void)
{
    if (s_ev) {
        xEventGroupSetBits(s_ev, EV_RESTART);
    }
}
